// s2viewer - standalone OpenGL viewer for Source 2 models.
//
// Loads a compiled model directly from a VPK through libs2 (model -> material
// -> texture, all in memory), renders it with a simple lit shader, and can
// write a screenshot for automated validation.
//
// SPDX-License-Identifier: MIT
#include <libs2/s2_animation.h>
#include <libs2/s2_map.h>
#include <libs2/s2_morph.h>
#include <libs2/s2_asset_source.h>
#include <libs2/s2_material.h>
#include <libs2/s2_model.h>
#include <libs2/s2_resource.h>
#include <libs2/s2_texture.h>

#include <GL/gl.h>
#include <GL/glx.h>
#include <X11/Xlib.h>
#include <X11/keysym.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <chrono>
#include <cstring>
#include <sys/select.h>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

#include "camera.h"
#include "gl_loader.h"
#include "ui.h"

namespace {

using viewer::Camera;
using viewer::GlFunctions;
using viewer::Ui;

// ---------------------------------------------------------------------------
// Matrix helpers (shared with the camera library where possible)
// ---------------------------------------------------------------------------

using Mat4 = std::array<float, 16>;
using viewer::identity;
using viewer::multiply;
using viewer::source_to_y_up;

void transform_point(const Mat4& m, const float in[3], float out[3])
{
    const viewer::Vec3 p = viewer::transform_point(m, {in[0], in[1], in[2]});
    out[0] = p.x;
    out[1] = p.y;
    out[2] = p.z;
}

// ---------------------------------------------------------------------------
// Asset loading
// ---------------------------------------------------------------------------

// Uploaded textures keyed by "path#mip": many materials share the same
// textures, and uploading them once saves both time and VRAM.
using TextureCache = std::map<std::string, GLuint>;

struct MaterialTextures {
    GLuint albedo = 0;
    GLuint normal = 0;
    GLuint roughness = 0;
    GLuint metalness = 0;
    bool is_effect = false;
};

struct GpuMesh {
    GLuint vao = 0;
    GLuint vbo = 0;
    GLuint ebo = 0;
    MaterialTextures textures;
    size_t index_count = 0;
    std::string material;
    Mat4 model_matrix = identity();
    uint64_t lod_mask = 0;
    uint64_t group_mask = 0;
    bool skinned = false;
    float bounds_min[3] = {0, 0, 0};
    float bounds_max[3] = {0, 0, 0};
};

struct WorldBounds {
    viewer::Vec3 min{1e30f, 1e30f, 1e30f};
    viewer::Vec3 max{-1e30f, -1e30f, -1e30f};
};

// Mesh bounds are stored in source space; transform the eight corners by the
// mesh's model matrix to get a world-space AABB.
WorldBounds mesh_world_bounds(const GpuMesh& mesh)
{
    WorldBounds bounds;
    for (int corner = 0; corner < 8; ++corner) {
        const viewer::Vec3 p{
            (corner & 1) != 0 ? mesh.bounds_max[0] : mesh.bounds_min[0],
            (corner & 2) != 0 ? mesh.bounds_max[1] : mesh.bounds_min[1],
            (corner & 4) != 0 ? mesh.bounds_max[2] : mesh.bounds_min[2],
        };
        const viewer::Vec3 transformed = viewer::transform_point(mesh.model_matrix, p);
        bounds.min.x = std::min(bounds.min.x, transformed.x);
        bounds.min.y = std::min(bounds.min.y, transformed.y);
        bounds.min.z = std::min(bounds.min.z, transformed.z);
        bounds.max.x = std::max(bounds.max.x, transformed.x);
        bounds.max.y = std::max(bounds.max.y, transformed.y);
        bounds.max.z = std::max(bounds.max.z, transformed.z);
    }
    return bounds;
}

struct Scene {
    std::vector<GpuMesh> meshes;
    float center[3] = {0, 0, 0};
    float radius = 1.0f;
};

const char* kVertexShader = R"GLSL(
#version 330 core
layout(location = 0) in vec3 position;
layout(location = 1) in vec3 normal;
layout(location = 2) in vec2 uv;
layout(location = 3) in vec4 joints;
layout(location = 4) in vec4 weights;
layout(location = 5) in vec4 tangent;
uniform mat4 uBones[256];
uniform mat4 model;
uniform vec3 uRootOffset;
uniform mat4 view;
uniform mat4 projection;
out vec3 v_world_pos;
out vec3 v_normal;
out vec3 v_tangent;
out float v_handedness;
out vec2 v_uv;
void main()
{
    mat4 skin = weights.x * uBones[int(joints.x + 0.5)]
              + weights.y * uBones[int(joints.y + 0.5)]
              + weights.z * uBones[int(joints.z + 0.5)]
              + weights.w * uBones[int(joints.w + 0.5)];
    vec4 world = model * (skin * vec4(position, 1.0) + vec4(uRootOffset, 0.0));
    v_world_pos = world.xyz;
    mat3 m = mat3(model) * mat3(skin);
    v_normal = m * normal;
    v_tangent = m * tangent.xyz;
    v_handedness = tangent.w;
    v_uv = uv;
    gl_Position = projection * view * world;
}
)GLSL";

const char* kFragmentShader = R"GLSL(
#version 330 core
in vec3 v_world_pos;
in vec3 v_normal;
in vec3 v_tangent;
in float v_handedness;
in vec2 v_uv;
uniform sampler2D albedo;
uniform sampler2D normal_map;
uniform sampler2D roughness_map;
uniform sampler2D metalness_map;
uniform vec3 light_dir;
uniform vec3 camera_pos;
uniform float uTextureEnabled;
uniform float uNormalEnabled;
out vec4 color;
void main()
{
    vec3 n = normalize(v_normal);
    vec3 t = v_tangent - n * dot(n, v_tangent);
    t = length(t) > 1e-5 ? normalize(t) : normalize(cross(n, vec3(0.0, 1.0, 0.0)));
    vec3 b = cross(n, t) * v_handedness;
    vec3 sampled = uTextureEnabled > 0.5 ? texture(albedo, v_uv).rgb : vec3(0.6);
    vec3 nm = uNormalEnabled > 0.5 ? texture(normal_map, v_uv).xyz * 2.0 - 1.0 : vec3(0.0, 0.0, 1.0);
    vec3 N = normalize(t * nm.x + b * nm.y + n * nm.z);
    float rough = clamp(texture(roughness_map, v_uv).r, 0.05, 1.0);
    float metal = texture(metalness_map, v_uv).r;
    vec3 V = normalize(camera_pos - v_world_pos);
    vec3 L = normalize(light_dir);
    vec3 H = normalize(L + V);
    float ndl = max(dot(N, L), 0.0);
    float spec = pow(max(dot(N, H), 0.0), mix(96.0, 8.0, rough));
    vec3 diffuse_color = sampled * (1.0 - metal);
    vec3 spec_color = mix(vec3(0.04), sampled, metal);
    vec3 L2 = normalize(vec3(-L.x, 0.35, -L.z));
    float ndl2 = max(dot(N, L2), 0.0);
    vec3 linear = diffuse_color * (0.32 + 0.55 * ndl + 0.13 * ndl2)
                + spec_color * spec * (0.6 - 0.45 * rough)
                + sampled * 0.04;
    color = vec4(pow(linear, vec3(1.0 / 2.2)), 1.0);
}
)GLSL";

const char* kLineVertexShader = R"GLSL(
#version 330 core
layout(location = 0) in vec3 position;
uniform mat4 mvp;
void main()
{
    gl_Position = mvp * vec4(position, 1.0);
}
)GLSL";

const char* kLineFragmentShader = R"GLSL(
#version 330 core
uniform vec4 line_color;
out vec4 color;
void main()
{
    color = line_color;
}
)GLSL";


s2_resource* load_resource(const std::vector<s2_asset_source*>& sources, const char* path, const char* what)
{
    s2_error error{};
    for (s2_asset_source* source : sources) {
        if (source == nullptr) {
            continue;
        }
        s2_buffer buffer{};
        if (s2_asset_source_read(source, path, &buffer, &error) != S2_OK) {
            continue;
        }
        s2_resource* resource = nullptr;
        const s2_result result = s2_resource_from_memory(buffer.data, buffer.size, path, &resource, &error);
        s2_buffer_free(&buffer);
        if (result == S2_OK) {
            return resource;
        }
    }
    std::fprintf(stderr, "cannot load %s '%s': %s\n", what, path, error.message);
    return nullptr;
}

GLuint make_solid_texture(const GlFunctions& gl, uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    GLuint id = 0;
    gl.gen_textures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    const uint8_t pixel[4] = {r, g, b, a};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixel);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    return id;
}

#ifndef GL_SRGB8_ALPHA8
#define GL_SRGB8_ALPHA8 0x8C43
#endif

// Loads one material texture parameter; returns `fallback` when absent or
// undecodable. Albedo uploads as sRGB, data textures stay linear.
GLuint make_param_texture(const GlFunctions& gl, const std::vector<s2_asset_source*>& sources,
                          TextureCache& cache, s2_material* material, const char* parameter, bool srgb,
                          uint32_t mip_level, GLuint fallback)
{
    const char* path = nullptr;
    s2_error error{};
    if (material == nullptr ||
        s2_material_find_texture_param(material, parameter, &path, &error) != S2_OK || path == nullptr ||
        path[0] == '\0') {
        return fallback;
    }
    const std::string cache_key = std::string(path) + "#" + std::to_string(mip_level);
    if (const auto cached = cache.find(cache_key); cached != cache.end()) {
        return cached->second;
    }
    s2_resource* texture_resource = load_resource(sources, path, "texture");
    if (texture_resource == nullptr) {
        return fallback;
    }
    GLuint texture_id = 0;
    s2_texture* texture = nullptr;
    if (s2_texture_from_resource(texture_resource, &texture, &error) == S2_OK) {
        const uint32_t mip_count = s2_texture_mip_count(texture);
        const uint32_t mip = mip_count > 0 ? std::min(mip_level, mip_count - 1) : 0;
        s2_buffer pixels{};
        uint32_t width = 0;
        uint32_t height = 0;
        if (s2_texture_decode_rgba8_ex(texture, mip, &pixels, &width, &height, &error) == S2_OK) {
            gl.gen_textures(1, &texture_id);
            glBindTexture(GL_TEXTURE_2D, texture_id);
            glTexImage2D(GL_TEXTURE_2D, 0, srgb ? GL_SRGB8_ALPHA8 : GL_RGBA8,
                         static_cast<GLsizei>(width), static_cast<GLsizei>(height), 0, GL_RGBA,
                         GL_UNSIGNED_BYTE, pixels.data);
            gl.generate_mipmap(GL_TEXTURE_2D);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            s2_buffer_free(&pixels);
        } else {
            std::fprintf(stderr, "warning: cannot decode texture '%s': %s\n", path, error.message);
        }
        s2_texture_free(texture);
    }
    s2_resource_release(texture_resource);
    if (texture_id == 0) {
        return fallback;
    }
    cache.emplace(cache_key, texture_id);
    return texture_id;
}

MaterialTextures make_material_textures(const GlFunctions& gl, const std::vector<s2_asset_source*>& sources,
                                        TextureCache& cache, const char* material_path,
                                        uint32_t mip_level = 0)
{
    MaterialTextures result;
    result.albedo = make_solid_texture(gl, 128, 128, 128, 255);
    result.normal = make_solid_texture(gl, 128, 128, 255, 255);
    result.roughness = make_solid_texture(gl, 180, 180, 180, 255);
    result.metalness = make_solid_texture(gl, 0, 0, 0, 255);

    if (material_path == nullptr || material_path[0] == '\0') {
        return result;
    }
    s2_resource* material_resource = load_resource(sources, material_path, "material");
    if (material_resource == nullptr) {
        return result;
    }
    s2_material* material = nullptr;
    s2_error error{};
    if (s2_material_from_resource(material_resource, &material, &error) == S2_OK) {
        const char* shader = s2_material_shader_name(material);
        result.is_effect = shader != nullptr && std::strstr(shader, "effects") != nullptr;
        result.albedo = make_param_texture(gl, sources, cache, material, "g_tColor", true, mip_level, result.albedo);
        result.normal = make_param_texture(gl, sources, cache, material, "g_tNormal", false, mip_level, result.normal);
        result.roughness =
            make_param_texture(gl, sources, cache, material, "g_tRoughness", false, mip_level, result.roughness);
        result.metalness =
            make_param_texture(gl, sources, cache, material, "g_tMetalness", false, mip_level, result.metalness);
        s2_material_free(material);
    } else {
        std::fprintf(stderr, "warning: material '%s' not usable: %s\n", material_path, error.message);
    }
    s2_resource_release(material_resource);
    return result;
}

GLuint compile_program_from(const GlFunctions& gl, const char* vertex_source, const char* fragment_source)
{
    auto compile = [&](GLenum type, const char* source, const char* name) -> GLuint {
        GLuint shader = gl.create_shader(type);
        gl.shader_source(shader, 1, &source, nullptr);
        gl.compile_shader(shader);
        GLint status = 0;
        gl.get_shader_iv(shader, GL_COMPILE_STATUS, &status);
        if (status == GL_FALSE) {
            char log[2048];
            GLsizei length = 0;
            gl.get_shader_info_log(shader, sizeof(log), &length, log);
            std::fprintf(stderr, "%s shader failed:\n%s\n", name, log);
            std::exit(1);
        }
        return shader;
    };

    GLuint vertex = compile(GL_VERTEX_SHADER, vertex_source, "vertex");
    GLuint fragment = compile(GL_FRAGMENT_SHADER, fragment_source, "fragment");
    GLuint program = gl.create_program();
    gl.attach_shader(program, vertex);
    gl.attach_shader(program, fragment);
    gl.link_program(program);
    GLint status = 0;
    gl.get_program_iv(program, GL_LINK_STATUS, &status);
    if (status == GL_FALSE) {
        char log[2048];
        GLsizei length = 0;
        gl.get_program_info_log(program, sizeof(log), &length, log);
        std::fprintf(stderr, "program link failed:\n%s\n", log);
        std::exit(1);
    }
    gl.delete_shader(vertex);
    gl.delete_shader(fragment);
    return program;
}

GLuint compile_program(const GlFunctions& gl)
{
    return compile_program_from(gl, kVertexShader, kFragmentShader);
}

bool write_screenshot(GLuint program, int width, int height, const char* path)
{
    std::vector<uint8_t> pixels(static_cast<size_t>(width) * static_cast<size_t>(height) * 3);
    glReadPixels(0, 0, width, height, GL_RGB, GL_UNSIGNED_BYTE, pixels.data());
    // Flip vertically (OpenGL reads bottom-up).
    std::vector<uint8_t> flipped(pixels.size());
    const size_t row = static_cast<size_t>(width) * 3;
    for (int y = 0; y < height; ++y) {
        std::memcpy(flipped.data() + static_cast<size_t>(y) * row,
                    pixels.data() + static_cast<size_t>(height - 1 - y) * row, row);
    }
    // Coverage check distinguishes a blank frame from a rendered one.
    size_t non_background = 0;
    for (size_t i = 0; i + 2 < flipped.size(); i += 3) {
        const uint8_t r = flipped[i];
        const uint8_t g = flipped[i + 1];
        const uint8_t b = flipped[i + 2];
        if (!(r >= 30 && r <= 34 && g >= 32 && g <= 36 && b >= 38 && b <= 42)) {
            ++non_background;
        }
    }
    std::printf("screenshot: %zu/%zu pixels are not background\n", non_background,
                static_cast<size_t>(width) * static_cast<size_t>(height));
    if (stbi_write_png(path, width, height, 3, flipped.data(), static_cast<int>(row)) == 0) {
        std::fprintf(stderr, "failed to write screenshot '%s'\n", path);
        return false;
    }
    std::printf("wrote %s\n", path);
    (void)program;
    return non_background > 0;
}

} // namespace

int main(int argc, char** argv)
{
    const char* env_dir = std::getenv("LIBS2_CS2_DIR");
    std::string vpk_path = env_dir != nullptr
                               ? std::string(env_dir) + "/game/csgo/pak01_dir.vpk"
                               : "/mnt/shared/hdd/SteamLibrary/steamapps/common/Counter-Strike Global "
                                 "Offensive/game/csgo/pak01_dir.vpk";
    std::string model_path = "weapons/models/ak47/weapon_rif_ak47.vmdl";
    const char* screenshot = nullptr;
    bool wireframe = false;
    int pose_bone = -1;
    float pose_angle_deg = 0.0f;
    std::string clip_name;
    float clip_time = 0.0f;
    bool clip_requested = false;
    bool root_motion = false;
    std::string sequence_name;
    float pose0 = 0.0f;
    float pose1 = 0.0f;
    bool sequence_requested = false;
    std::string ag2_path;
    std::vector<std::pair<std::string, float>> flex_specs;
    std::string map_name;
    bool list_clips = false;
    bool list_sequences = false;
    int64_t map_limit = -1;
    int width = 1280;
    int height = 800;
    int mip_override = -1;
    bool hud_override = false;

    const std::string usage =
        std::string("usage: ") + argv[0] +
        " [--vpk pak01_dir.vpk] [--screenshot out.png] [--width W] [--height H] [--mip N] [--hud] "
        "[--wireframe] [--pose-bone N --pose-angle DEG] [--clip NAME --time SEC] "
        "[--ag2 PATH --flex NAME=WEIGHT] [--sequence NAME --pose P0 --pose1 P1] "
        "[--root-motion] [--list-clips] [--list-sequences] "
        "[model | --map NAME [--map-limit N]]\n";

    const auto parse_dimension = [](const char* text, const char* what) -> int {
        char* end = nullptr;
        const long value = std::strtol(text, &end, 10);
        if (end == text || *end != '\0' || value <= 0 || value > 16384) {
            std::fprintf(stderr, "invalid %s '%s'\n", what, text);
            return -1;
        }
        return static_cast<int>(value);
    };

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--vpk" && i + 1 < argc) {
            vpk_path = argv[++i];
        } else if (arg == "--screenshot" && i + 1 < argc) {
            screenshot = argv[++i];
        } else if (arg == "--wireframe") {
            wireframe = true;
        } else if (arg == "--root-motion") {
            root_motion = true;
        } else if (arg == "--pose-bone" && i + 1 < argc) {
            pose_bone = std::atoi(argv[++i]);
        } else if (arg == "--pose-angle" && i + 1 < argc) {
            pose_angle_deg = static_cast<float>(std::atof(argv[++i]));
        } else if (arg == "--clip" && i + 1 < argc) {
            clip_name = argv[++i];
            clip_requested = true;
        } else if (arg == "--time" && i + 1 < argc) {
            clip_time = static_cast<float>(std::atof(argv[++i]));
            clip_requested = true;
        } else if (arg == "--sequence" && i + 1 < argc) {
            sequence_name = argv[++i];
            sequence_requested = true;
        } else if (arg == "--pose" && i + 1 < argc) {
            pose0 = static_cast<float>(std::atof(argv[++i]));
        } else if (arg == "--pose1" && i + 1 < argc) {
            pose1 = static_cast<float>(std::atof(argv[++i]));
        } else if (arg == "--ag2" && i + 1 < argc) {
            ag2_path = argv[++i];
        } else if (arg == "--flex" && i + 1 < argc) {
            const std::string spec = argv[++i];
            const size_t eq = spec.find('=');
            if (eq != std::string::npos) {
                flex_specs.emplace_back(spec.substr(0, eq), static_cast<float>(std::atof(spec.c_str() + eq + 1)));
            }
        } else if (arg == "--list-clips") {
            list_clips = true;
        } else if (arg == "--list-sequences") {
            list_sequences = true;
        } else if (arg == "--map" && i + 1 < argc) {
            map_name = argv[++i];
        } else if (arg == "--map-limit" && i + 1 < argc) {
            map_limit = std::atoll(argv[++i]);
        } else if (arg == "--width" && i + 1 < argc) {
            width = parse_dimension(argv[++i], "width");
            if (width < 0) {
                return 2;
            }
        } else if (arg == "--height" && i + 1 < argc) {
            height = parse_dimension(argv[++i], "height");
            if (height < 0) {
                return 2;
            }
        } else if (arg == "--mip" && i + 1 < argc) {
            char* end = nullptr;
            const char* text = argv[++i];
            const long value = std::strtol(text, &end, 10);
            if (end == text || *end != '\0' || value < 0 || value > 15) {
                std::fprintf(stderr, "invalid mip level '%s'\n", text);
                return 2;
            }
            mip_override = static_cast<int>(value);
        } else if (arg == "--hud") {
            hud_override = true;
        } else if (arg == "--help") {
            std::fputs(usage.c_str(), stdout);
            return 0;
        } else if (!arg.empty() && arg[0] != '-') {
            model_path = arg;
        } else {
            std::fputs(usage.c_str(), stderr);
            return 2;
        }
    }

    s2_error error{};
    s2_asset_source* source = nullptr;
    if (s2_asset_source_open_vpk(vpk_path.c_str(), &source, &error) != S2_OK) {
        std::fprintf(stderr, "cannot open VPK '%s': %s\n", vpk_path.c_str(), error.message);
        return 1;
    }

    s2_model* model = nullptr;
    s2_map* map = nullptr;
    s2_asset_source* map_source = nullptr;
    std::vector<s2_asset_source*> texture_sources{source};
    uint32_t texture_mip = mip_override >= 0 ? static_cast<uint32_t>(mip_override) : 0;

    bool textures_enabled = true;
    bool normal_mapping_enabled = true;
    bool show_grid = true;
    uint32_t lod_level = 0;
    uint32_t lod_level_count = 1;
    uint64_t group_mask = 0;
    bool show_skeleton = false;
    bool show_entities = false;
    bool show_hud = screenshot == nullptr || hud_override;
    bool show_help = false;

    struct PreparedMesh {
        s2_mesh_view view{};
        Mat4 matrix = identity();
    };
    std::vector<PreparedMesh> prepared;

    s2_morph_set* morph_set = nullptr;
    auto cleanup = [&] {
        s2_morph_free(morph_set);
        s2_model_free(model);
        s2_map_free(map);
        s2_asset_source_free(map_source);
        s2_asset_source_free(source);
    };

    if (!map_name.empty()) {
        const std::filesystem::path map_vpk =
            std::filesystem::path(vpk_path).parent_path() / "maps" / (map_name + ".vpk");
        if (s2_asset_source_open_vpk(map_vpk.c_str(), &map_source, &error) != S2_OK) {
            std::fprintf(stderr, "cannot open map VPK '%s': %s\n", map_vpk.c_str(), error.message);
            cleanup();
            return 1;
        }
        const std::string world_path = "maps/" + map_name + "/world.vwrld";
        if (s2_map_open(map_source, world_path.c_str(), &map, &error) != S2_OK) {
            std::fprintf(stderr, "cannot open map '%s': %s\n", world_path.c_str(), error.message);
            cleanup();
            return 1;
        }
        texture_sources = {map_source, source};
        if (mip_override < 0) {
            texture_mip = 3; // world textures are large; mip 3 keeps map loading cheap
        }
        std::printf("map '%s': %zu instances, %zu entities\n", map_name.c_str(),
                    s2_map_instance_count(map), s2_map_entity_count(map));
        size_t mesh_base = 0;
        for (size_t inst = 0; inst < s2_map_instance_count(map); ++inst) {
            if (map_limit >= 0 && static_cast<int64_t>(inst) >= map_limit) {
                break;
            }
            size_t instance_meshes = 0;
            if (s2_map_instance_mesh_count(map, inst, &instance_meshes, &error) != S2_OK) {
                std::fprintf(stderr, "instance %zu: %s\n", inst, error.message);
                continue;
            }
            const char* instance_path = nullptr;
            float transform[12] = {};
            if (s2_map_instance_at(map, inst, &instance_path, transform, &error) != S2_OK) {
                std::fprintf(stderr, "instance %zu: %s\n", inst, error.message);
                mesh_base += instance_meshes;
                continue;
            }
            const Mat4 instance_mat = viewer::from_transform_3x4(transform);
            for (size_t j = 0; j < instance_meshes; ++j) {
                s2_mesh_view view{};
                uint32_t instance_index = 0;
                if (s2_map_mesh_at(map, mesh_base + j, &view, &instance_index, &error) != S2_OK) {
                    continue;
                }
                PreparedMesh item;
                item.view = view;
                item.matrix = multiply(source_to_y_up(), instance_mat);
                prepared.push_back(item);
            }
            mesh_base += instance_meshes;
        }
        std::printf("rendering %zu map meshes\n", prepared.size());
    } else {
        s2_resource* model_resource = load_resource(texture_sources, model_path.c_str(), "model");
        if (model_resource == nullptr) {
            cleanup();
            return 1;
        }
        if (s2_model_from_resource(model_resource, &model, &error) != S2_OK) {
            std::fprintf(stderr, "cannot parse model: %s\n", error.message);
            s2_resource_release(model_resource);
            cleanup();
            return 1;
        }
        s2_resource_release(model_resource);

        const size_t mesh_count = s2_model_mesh_count(model);
        std::printf("model '%s': %zu meshes\n", model_path.c_str(), mesh_count);
        group_mask = s2_model_default_mesh_group_mask(model);
        lod_level_count = s2_model_lod_level_count(model);
        for (size_t i = 0; i < mesh_count; ++i) {
            PreparedMesh item;
            if (s2_model_mesh_at(model, i, &item.view, &error) == S2_OK) {
                item.matrix = source_to_y_up();
                prepared.push_back(item);
            }
        }
    }

    // Bounds over prepared vertices in Y-up space.
    float overall_min[3] = {1e30f, 1e30f, 1e30f};
    float overall_max[3] = {-1e30f, -1e30f, -1e30f};
    for (const PreparedMesh& item : prepared) {
        for (size_t v = 0; v < item.view.vertex_count; ++v) {
            float transformed[3] = {};
            transform_point(item.matrix, item.view.positions + v * 3, transformed);
            for (int c = 0; c < 3; ++c) {
                overall_min[c] = std::min(overall_min[c], transformed[c]);
                overall_max[c] = std::max(overall_max[c], transformed[c]);
            }
        }
    }

    std::printf("bounds min (%g, %g, %g) max (%g, %g, %g)\n", overall_min[0], overall_min[1],
                overall_min[2], overall_max[0], overall_max[1], overall_max[2]);

    // Window.
    Display* display = XOpenDisplay(nullptr);
    if (display == nullptr) {
        std::fprintf(stderr, "cannot open X display\n");
        cleanup();
        return 1;
    }

    // Window. Pick the GLX visual first: the window and the context must use
    // the same visual, and MSAA is only a preference.
    const int screen = DefaultScreen(display);
    static int msaa_attribs[] = {GLX_RGBA,       GLX_DOUBLEBUFFER, GLX_DEPTH_SIZE,   24,
                                 GLX_RED_SIZE,   8,                GLX_GREEN_SIZE,   8,
                                 GLX_BLUE_SIZE,  8,                GLX_SAMPLE_BUFFERS, 1,
                                 GLX_SAMPLES,    4,                None};
    static int plain_attribs[] = {GLX_RGBA,      GLX_DOUBLEBUFFER, GLX_DEPTH_SIZE,   24,
                                  GLX_RED_SIZE,  8,                GLX_GREEN_SIZE,   8,
                                  GLX_BLUE_SIZE, 8,                None};
    XVisualInfo* visual = glXChooseVisual(display, screen, msaa_attribs);
    if (visual == nullptr) {
        visual = glXChooseVisual(display, screen, plain_attribs);
    }
    if (visual == nullptr) {
        std::fprintf(stderr, "no suitable GLX visual\n");
        XCloseDisplay(display);
        cleanup();
        return 1;
    }

    XSetWindowAttributes window_attrs{};
    window_attrs.event_mask = ExposureMask | KeyPressMask | ButtonPressMask | ButtonReleaseMask |
                              PointerMotionMask | StructureNotifyMask;
    const Colormap colormap = XCreateColormap(display, RootWindow(display, visual->screen),
                                             visual->visual, AllocNone);
    window_attrs.colormap = colormap;
    window_attrs.background_pixel = BlackPixel(display, visual->screen);
    Window window = XCreateWindow(display, RootWindow(display, visual->screen), 0, 0,
                                  static_cast<unsigned int>(width),
                                  static_cast<unsigned int>(height), 1, visual->depth, InputOutput,
                                  visual->visual, CWEventMask | CWColormap | CWBackPixel,
                                  &window_attrs);
    XMapWindow(display, window);
    XStoreName(display, window, "s2viewer");

    GLXContext context = glXCreateContext(display, visual, nullptr, GL_TRUE);
    XFree(visual);
    glXMakeCurrent(display, window, context);

    GlFunctions gl;
    gl.load();
    Ui ui;
    ui.init(gl);
    GLuint program = compile_program(gl);
    GLuint line_program = compile_program_from(gl, kLineVertexShader, kLineFragmentShader);
    const GLint loc_line_mvp = gl.get_uniform_location(line_program, "mvp");
    const GLint loc_line_color = gl.get_uniform_location(line_program, "line_color");



    std::vector<std::pair<size_t, float>> active_flexes;
    if (!flex_specs.empty() && model != nullptr) {
        if (s2_morph_from_model(model, source, &morph_set, &error) == S2_OK) {
            for (const auto& [flex_name, flex_weight] : flex_specs) {
                size_t morph_index = static_cast<size_t>(-1);
                for (size_t mi = 0; mi < s2_morph_count(morph_set); ++mi) {
                    const char* morph_name = nullptr;
                    if (s2_morph_name_at(morph_set, mi, &morph_name, &error) == S2_OK && morph_name != nullptr &&
                        flex_name == morph_name) {
                        morph_index = mi;
                        break;
                    }
                }
                if (morph_index == static_cast<size_t>(-1)) {
                    std::fprintf(stderr, "warning: morph '%s' not found\n", flex_name.c_str());
                } else {
                    active_flexes.emplace_back(morph_index, flex_weight);
                    std::printf("flex %s = %.3f\n", flex_name.c_str(), flex_weight);
                }
            }
        } else {
            std::fprintf(stderr, "morph load failed: %s\n", error.message);
        }
    }

    std::map<std::string, MaterialTextures> material_cache;
    TextureCache texture_cache;
    Scene scene;
    for (int c = 0; c < 3; ++c) {
        scene.center[c] = (overall_min[c] + overall_max[c]) * 0.5f;
    }
    scene.radius = 0.5f * std::sqrt((overall_max[0] - overall_min[0]) * (overall_max[0] - overall_min[0]) +
                                    (overall_max[1] - overall_min[1]) * (overall_max[1] - overall_min[1]) +
                                    (overall_max[2] - overall_min[2]) * (overall_max[2] - overall_min[2]));
    if (scene.radius <= 0) {
        scene.radius = 1.0f;
    }

    for (size_t pi = 0; pi < prepared.size(); ++pi) {
        const size_t i = pi;
        const s2_mesh_view& view = prepared[pi].view;
        GpuMesh gpu;
        gpu.model_matrix = prepared[pi].matrix;
        gpu.index_count = view.index_count;
        gpu.material = view.material_path != nullptr ? view.material_path : "";
        gpu.lod_mask = view.lod_mask;
        gpu.group_mask = view.mesh_group_mask;
        gpu.skinned = view.blend_count > 0;
        // Maps don't expose a LOD count; derive it from the mesh masks.
        uint32_t lod_bits = 0;
        for (uint64_t mask = view.lod_mask; mask != 0; mask >>= 1) {
            ++lod_bits;
        }
        lod_level_count = std::max(lod_level_count, lod_bits);
        for (int c = 0; c < 3; ++c) {
            gpu.bounds_min[c] = view.bounds_min[c];
            gpu.bounds_max[c] = view.bounds_max[c];
        }

        // Per-vertex tangents accumulated from triangles (needed for
        // normal mapping; the mesh API exposes normals and UVs only).
        std::vector<viewer::Vec3> tangent_sum(view.vertex_count, viewer::Vec3{0, 0, 0});
        std::vector<viewer::Vec3> bitangent_sum(view.vertex_count, viewer::Vec3{0, 0, 0});
        for (size_t k = 0; k + 2 < view.index_count; k += 3) {
            const uint32_t i0 = view.indices[k];
            const uint32_t i1 = view.indices[k + 1];
            const uint32_t i2 = view.indices[k + 2];
            if (i0 >= view.vertex_count || i1 >= view.vertex_count || i2 >= view.vertex_count) {
                continue;
            }
            const viewer::Vec3 p0{view.positions[i0 * 3 + 0], view.positions[i0 * 3 + 1], view.positions[i0 * 3 + 2]};
            const viewer::Vec3 p1{view.positions[i1 * 3 + 0], view.positions[i1 * 3 + 1], view.positions[i1 * 3 + 2]};
            const viewer::Vec3 p2{view.positions[i2 * 3 + 0], view.positions[i2 * 3 + 1], view.positions[i2 * 3 + 2]};
            if (view.uvs == nullptr) {
                continue;
            }
            const float u0 = view.uvs[i0 * 2], v0 = view.uvs[i0 * 2 + 1];
            const float u1 = view.uvs[i1 * 2], v1 = view.uvs[i1 * 2 + 1];
            const float u2 = view.uvs[i2 * 2], v2 = view.uvs[i2 * 2 + 1];
            const viewer::Vec3 e1 = p1 - p0;
            const viewer::Vec3 e2 = p2 - p0;
            const float du1 = u1 - u0, dv1 = v1 - v0;
            const float du2 = u2 - u0, dv2 = v2 - v0;
            const float determinant = du1 * dv2 - du2 * dv1;
            if (std::fabs(determinant) < 1e-8f) {
                continue;
            }
            const float r = 1.0f / determinant;
            const viewer::Vec3 tangent = (e1 * dv2 - e2 * dv1) * r;
            const viewer::Vec3 bitangent = (e2 * du1 - e1 * du2) * r;
            for (uint32_t index : {i0, i1, i2}) {
                tangent_sum[index] = tangent_sum[index] + tangent;
                bitangent_sum[index] = bitangent_sum[index] + bitangent;
            }
        }

        std::vector<float> interleaved;
        interleaved.reserve(view.vertex_count * 20);
        for (size_t v = 0; v < view.vertex_count; ++v) {
            float px = view.positions[v * 3 + 0];
            float py = view.positions[v * 3 + 1];
            float pz = view.positions[v * 3 + 2];
            for (const auto& [morph_index, morph_weight] : active_flexes) {
                float delta[4] = {};
                if (s2_morph_flex_delta(morph_set, morph_index, v, S2_MORPH_POSITION_SPEED, delta, &error) == S2_OK) {
                    px += delta[0] * morph_weight;
                    py += delta[1] * morph_weight;
                    pz += delta[2] * morph_weight;
                }
            }
            interleaved.push_back(px);
            interleaved.push_back(py);
            interleaved.push_back(pz);
            if (view.normals != nullptr) {
                interleaved.push_back(view.normals[v * 3 + 0]);
                interleaved.push_back(view.normals[v * 3 + 1]);
                interleaved.push_back(view.normals[v * 3 + 2]);
            } else {
                interleaved.push_back(0.0f);
                interleaved.push_back(0.0f);
                interleaved.push_back(1.0f);
            }
            if (view.uvs != nullptr) {
                interleaved.push_back(view.uvs[v * 2 + 0]);
                interleaved.push_back(view.uvs[v * 2 + 1]);
            } else {
                interleaved.push_back(0.0f);
                interleaved.push_back(0.0f);
            }
            if (view.blend_count > 0 && view.blend_indices != nullptr) {
                for (uint32_t c = 0; c < 4; ++c) {
                    interleaved.push_back(static_cast<float>(view.blend_indices[v * view.blend_count + c]));
                }
            } else {
                interleaved.push_back(0.0f);
                interleaved.push_back(0.0f);
                interleaved.push_back(0.0f);
                interleaved.push_back(0.0f);
            }
            if (view.blend_count > 0 && view.blend_weights != nullptr) {
                for (uint32_t c = 0; c < 4; ++c) {
                    interleaved.push_back(view.blend_weights[v * view.blend_count + c]);
                }
            } else {
                interleaved.push_back(1.0f);
                interleaved.push_back(0.0f);
                interleaved.push_back(0.0f);
                interleaved.push_back(0.0f);
            }
            viewer::Vec3 n = viewer::Vec3{0, 0, 1};
            if (view.normals != nullptr) {
                n = viewer::Vec3{view.normals[v * 3 + 0], view.normals[v * 3 + 1], view.normals[v * 3 + 2]};
            }
            viewer::Vec3 t = tangent_sum[v] - n * viewer::dot(n, tangent_sum[v]);
            if (viewer::length(t) < 1e-6f) {
                const viewer::Vec3 helper = std::fabs(n.z) > 0.9f ? viewer::Vec3{1, 0, 0} : viewer::Vec3{0, 0, 1};
                t = viewer::cross(helper, n);
            }
            t = viewer::normalize(t);
            const float handedness = viewer::dot(viewer::cross(n, t), bitangent_sum[v]) < 0.0f ? -1.0f : 1.0f;
            interleaved.push_back(t.x);
            interleaved.push_back(t.y);
            interleaved.push_back(t.z);
            interleaved.push_back(handedness);
        }

        gl.gen_vertex_arrays(1, &gpu.vao);
        gl.bind_vertex_array(gpu.vao);
        gl.gen_buffers(1, &gpu.vbo);
        gl.bind_buffer(GL_ARRAY_BUFFER, gpu.vbo);
        gl.buffer_data(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(interleaved.size() * sizeof(float)),
                       interleaved.data(), GL_STATIC_DRAW);
        gl.gen_buffers(1, &gpu.ebo);
        gl.bind_buffer(GL_ELEMENT_ARRAY_BUFFER, gpu.ebo);
        gl.buffer_data(GL_ELEMENT_ARRAY_BUFFER,
                       static_cast<GLsizeiptr>(view.index_count * sizeof(uint32_t)), view.indices, GL_STATIC_DRAW);

        const GLsizei stride = static_cast<GLsizei>(sizeof(float) * 20);
        gl.vertex_attrib_pointer(0, 3, GL_FLOAT, GL_FALSE, stride, nullptr);
        gl.enable_vertex_attrib_array(0);
        gl.vertex_attrib_pointer(1, 3, GL_FLOAT, GL_FALSE, stride,
                                 reinterpret_cast<const void*>(sizeof(float) * 3));
        gl.enable_vertex_attrib_array(1);
        gl.vertex_attrib_pointer(2, 2, GL_FLOAT, GL_FALSE, stride,
                                 reinterpret_cast<const void*>(sizeof(float) * 6));
        gl.enable_vertex_attrib_array(2);
        gl.vertex_attrib_pointer(3, 4, GL_FLOAT, GL_FALSE, stride,
                                 reinterpret_cast<const void*>(sizeof(float) * 8));
        gl.enable_vertex_attrib_array(3);
        gl.vertex_attrib_pointer(4, 4, GL_FLOAT, GL_FALSE, stride,
                                 reinterpret_cast<const void*>(sizeof(float) * 12));
        gl.enable_vertex_attrib_array(4);
        gl.vertex_attrib_pointer(5, 4, GL_FLOAT, GL_FALSE, stride,
                                 reinterpret_cast<const void*>(sizeof(float) * 16));
        gl.enable_vertex_attrib_array(5);
        gl.bind_vertex_array(0);

        auto [it, inserted] = material_cache.try_emplace(gpu.material, MaterialTextures{});
        if (inserted) {
            it->second = make_material_textures(gl, texture_sources, texture_cache, gpu.material.c_str(),
                                               texture_mip);
        }
        gpu.textures = it->second;
        scene.meshes.push_back(gpu);
        std::printf("mesh %zu: %zu vertices, %zu indices, material '%s'\n", i, view.vertex_count,
                    view.index_count, gpu.material.c_str());
    }

    // Ground grid: lines on the model's lowest Y plane, sized to the scene.
    GLuint grid_vao = 0;
    GLuint grid_vbo = 0;
    GLsizei grid_vertex_count = 0;
    {
        float step = 1.0f;
        while (step * 40.0f < scene.radius * 4.0f) {
            step *= 10.0f;
        }
        while (step * 40.0f > scene.radius * 40.0f) {
            step *= 0.1f;
        }
        const float extent = step * 10.0f;
        const float y = overall_min[1];
        std::vector<float> vertices;
        for (int i = -10; i <= 10; ++i) {
            const float offset = static_cast<float>(i) * step;
            vertices.insert(vertices.end(), {-extent, y, offset, extent, y, offset});
            vertices.insert(vertices.end(), {offset, y, -extent, offset, y, extent});
        }
        grid_vertex_count = static_cast<GLsizei>(vertices.size() / 3);
        gl.gen_vertex_arrays(1, &grid_vao);
        gl.bind_vertex_array(grid_vao);
        gl.gen_buffers(1, &grid_vbo);
        gl.bind_buffer(GL_ARRAY_BUFFER, grid_vbo);
        gl.buffer_data(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(vertices.size() * sizeof(float)),
                       vertices.data(), GL_STATIC_DRAW);
        gl.vertex_attrib_pointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), nullptr);
        gl.enable_vertex_attrib_array(0);
        gl.bind_vertex_array(0);
    }

    // Reusable dynamic line buffer for overlays (skeleton, entity markers).
    GLuint overlay_vao = 0;
    GLuint overlay_vbo = 0;
    gl.gen_vertex_arrays(1, &overlay_vao);
    gl.bind_vertex_array(overlay_vao);
    gl.gen_buffers(1, &overlay_vbo);
    gl.bind_buffer(GL_ARRAY_BUFFER, overlay_vbo);
    gl.vertex_attrib_pointer(0, 3, GL_FLOAT, GL_FALSE, 3 * sizeof(float), nullptr);
    gl.enable_vertex_attrib_array(0);
    gl.bind_vertex_array(0);

    glEnable(GL_DEPTH_TEST);
    glEnable(GL_MULTISAMPLE);
    glClearColor(32.0f / 255.0f, 34.0f / 255.0f, 40.0f / 255.0f, 1.0f);
    if (wireframe) {
        glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
    }

    const GLint loc_model = gl.get_uniform_location(program, "model");
    const GLint loc_view = gl.get_uniform_location(program, "view");
    const GLint loc_projection = gl.get_uniform_location(program, "projection");
    const GLint loc_albedo = gl.get_uniform_location(program, "albedo");
    const GLint loc_normal_map = gl.get_uniform_location(program, "normal_map");
    const GLint loc_roughness_map = gl.get_uniform_location(program, "roughness_map");
    const GLint loc_metalness_map = gl.get_uniform_location(program, "metalness_map");
    const GLint loc_camera_pos = gl.get_uniform_location(program, "camera_pos");
    const GLint loc_texture_enabled = gl.get_uniform_location(program, "uTextureEnabled");
    const GLint loc_normal_enabled = gl.get_uniform_location(program, "uNormalEnabled");
    const GLint loc_light = gl.get_uniform_location(program, "light_dir");
    const GLint loc_bones = gl.get_uniform_location(program, "uBones[0]");
    const GLint loc_root = gl.get_uniform_location(program, "uRootOffset");

    // Bind pose is the identity skin; --pose-bone rotates one bone about the
    // source Y axis through the origin so skinning is visibly exercised.
    const size_t bone_count = s2_model_bone_count(model);
    std::vector<Mat4> bone_skin(bone_count, identity());
    std::vector<Mat4> bone_world(bone_count, identity());
    std::vector<int32_t> bone_parents(bone_count, -1);
    for (size_t bi = 0; bi < bone_count; ++bi) {
        s2_bone_view bone_view{};
        if (s2_model_bone_at(model, bi, &bone_view, &error) == S2_OK) {
            bone_parents[bi] = bone_view.parent_index;
            Mat4 inv_bind{};
            std::memcpy(inv_bind.data(), bone_view.inverse_bind_pose, sizeof(Mat4));
            bone_world[bi] = viewer::invert_affine(inv_bind);
        }
    }
    if (bone_skin.empty()) {
        bone_skin.push_back(identity()); // unskinned geometry samples bone 0
    }
    if (bone_world.empty()) {
        bone_world.push_back(identity());
    }
    if (bone_count > 256) {
        std::fprintf(stderr, "warning: model has %zu bones; only the first 256 are skinned\n", bone_count);
    }
    float root_offset[3] = {0, 0, 0};

    struct Playback {
        s2_animation* animation = nullptr;
        bool active = false;
        bool sequence_mode = false;
        size_t index = 0;
        std::string label;
        float time = 0.0f;
        float speed = 1.0f;
        bool playing = true;
        float pose0 = 0.0f;
        float pose1 = 0.0f;
    } playback;
    playback.time = clip_time;
    playback.pose0 = pose0;
    playback.pose1 = pose1;

    std::vector<std::string> clip_names;
    std::vector<std::string> sequence_names;
    if ((clip_requested || sequence_requested || !ag2_path.empty() || list_clips || list_sequences) &&
        model != nullptr) {
        const s2_result animation_result =
            !ag2_path.empty()
                ? s2_animation_from_ag2_clip(source, ag2_path.c_str(), model, &playback.animation, &error)
                : s2_animation_from_model(model, &playback.animation, &error);
        if (animation_result == S2_OK) {
            const size_t animation_bones = s2_animation_bone_count(playback.animation);
            if (animation_bones != bone_count) {
                std::fprintf(stderr,
                             "warning: animation has %zu bones but the model has %zu; the pose may be wrong\n",
                             animation_bones, bone_count);
            }
            for (size_t ci = 0; ci < s2_animation_clip_count(playback.animation); ++ci) {
                const char* name = nullptr;
                if (s2_animation_clip_info(playback.animation, ci, &name, nullptr, nullptr, nullptr, &error) == S2_OK &&
                    name != nullptr) {
                    clip_names.emplace_back(name);
                }
            }
            for (size_t si = 0; si < s2_animation_sequence_count(playback.animation); ++si) {
                s2_sequence_view sequence_view{};
                if (s2_animation_sequence_view_at(playback.animation, si, &sequence_view, &error) == S2_OK &&
                    sequence_view.name != nullptr) {
                    sequence_names.emplace_back(sequence_view.name);
                }
            }
            playback.active = true;
            playback.sequence_mode = sequence_requested;
            if (playback.sequence_mode) {
                const auto it = std::find(sequence_names.begin(), sequence_names.end(), sequence_name);
                if (it == sequence_names.end()) {
                    std::fprintf(stderr, "warning: sequence '%s' not found; using the first\n",
                                 sequence_name.c_str());
                } else {
                    playback.index = static_cast<size_t>(it - sequence_names.begin());
                }
                if (!sequence_names.empty()) {
                    playback.label = sequence_names[playback.index];
                }
            } else {
                const auto it = std::find(clip_names.begin(), clip_names.end(), clip_name);
                if (!clip_name.empty() && it == clip_names.end()) {
                    std::fprintf(stderr, "warning: clip '%s' not found; using the first\n", clip_name.c_str());
                } else if (it != clip_names.end()) {
                    playback.index = static_cast<size_t>(it - clip_names.begin());
                }
                if (!clip_names.empty()) {
                    playback.label = clip_names[playback.index];
                }
            }
            std::printf("animation: %zu clips, %zu sequences%s%s\n", clip_names.size(),
                        sequence_names.size(), playback.label.empty() ? "" : ", selected '",
                        playback.label.empty() ? "" : (playback.label + "'").c_str());
        } else {
            std::fprintf(stderr, "animation load failed: %s\n", error.message);
        }
    }

    if (list_clips) {
        for (const std::string& name : clip_names) {
            std::printf("%s\n", name.c_str());
        }
        s2_animation_free(playback.animation);
        cleanup();
        return 0;
    }
    if (list_sequences) {
        for (const std::string& name : sequence_names) {
            std::printf("%s\n", name.c_str());
        }
        s2_animation_free(playback.animation);
        cleanup();
        return 0;
    }

    // Samples the active animation at its current time into the skinning
    // matrices (and root-motion offset).
    auto sample_to_skin = [&] {
        if (!playback.active) {
            return;
        }
        std::vector<float> world(bone_count * 16);
        const s2_result result =
            playback.sequence_mode
                ? s2_animation_sample_sequence(playback.animation, playback.index, playback.time,
                                               playback.pose0, playback.pose1, world.data(), world.size(),
                                               &error)
                : s2_animation_sample(playback.animation, playback.index, playback.time, world.data(),
                                      world.size(), &error);
        if (result != S2_OK) {
            return;
        }
        for (size_t bi = 0; bi < bone_count; ++bi) {
            s2_bone_view bone_view{};
            s2_model_bone_at(model, bi, &bone_view, &error);
            Mat4 world_mat{};
            std::memcpy(world_mat.data(), world.data() + bi * 16, sizeof(Mat4));
            Mat4 inv_bind{};
            std::memcpy(inv_bind.data(), bone_view.inverse_bind_pose, sizeof(Mat4));
            bone_skin[bi] = multiply(world_mat, inv_bind);
            bone_world[bi] = world_mat;
        }
        if (!playback.sequence_mode && root_motion) {
            float position[3] = {0, 0, 0};
            float rotation[4] = {0, 0, 0, 1};
            if (s2_animation_root_motion_delta(playback.animation, playback.index, 0.0f, playback.time,
                                              position, rotation, &error) == S2_OK) {
                for (int c = 0; c < 3; ++c) {
                    root_offset[c] = position[c];
                }
            }
        }
    };

    if (playback.active) {
        sample_to_skin();
    } else if (pose_bone >= 0 && static_cast<size_t>(pose_bone) < bone_count) {
        const float angle = pose_angle_deg * 3.14159265f / 180.0f;
        const float c = std::cos(angle);
        const float sn = std::sin(angle);
        Mat4 rotation = identity();
        rotation[0] = c;
        rotation[2] = -sn;
        rotation[8] = sn;
        rotation[10] = c;
        bone_skin[static_cast<size_t>(pose_bone)] = rotation;
        std::printf("posing bone %d by %.1f degrees\n", pose_bone, pose_angle_deg);
    }

    gl.use_program(program);
    gl.uniform1i(loc_albedo, 0);
    gl.uniform1i(loc_normal_map, 1);
    gl.uniform1i(loc_roughness_map, 2);
    gl.uniform1i(loc_metalness_map, 3);
    const float light_dir[3] = {0.4f, 0.8f, 0.6f};
    gl.uniform3f(loc_light, light_dir[0], light_dir[1], light_dir[2]);

    Camera camera;
    camera.set_bounds(viewer::Bounds{
        {overall_min[0], overall_min[1], overall_min[2]},
        {overall_max[0], overall_max[1], overall_max[2]},
    });
    camera.reset();
    int current_width = width;
    int current_height = height;
    bool dragging = false;
    bool moved_since_press = false;
    int last_x = 0;
    int last_y = 0;
    int press_x = 0;
    int press_y = 0;
    int selected_mesh = -1;

    // CPU picking: cast the cursor ray against world-space mesh bounds and
    // keep the nearest visible hit.
    auto pick_mesh = [&](int x, int y) {
        const viewer::Ray ray = camera.ray_from_screen(
            static_cast<float>(x), static_cast<float>(y), static_cast<float>(current_width),
            static_cast<float>(current_height));
        float best_distance = 1e30f;
        int picked = -1;
        for (size_t i = 0; i < scene.meshes.size(); ++i) {
            const GpuMesh& mesh = scene.meshes[i];
            const bool lod_ok = mesh.lod_mask == 0 || ((mesh.lod_mask >> lod_level) & 1ull) != 0;
            const bool group_ok =
                mesh.group_mask == 0 || group_mask == 0 || (mesh.group_mask & group_mask) != 0;
            if (!lod_ok || !group_ok) {
                continue;
            }
            if (map != nullptr && mesh.textures.is_effect) {
                continue;
            }
            const WorldBounds world = mesh_world_bounds(mesh);
            const float distance = viewer::ray_aabb(ray, world.min, world.max);
            if (distance >= 0.0f && distance < best_distance) {
                best_distance = distance;
                picked = static_cast<int>(i);
            }
        }
        return picked;
    };

    auto render_frame = [&](bool swap_buffers = true) {
        sample_to_skin();
        glViewport(0, 0, current_width, current_height);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

        const float aspect = current_height > 0
                                 ? static_cast<float>(current_width) / static_cast<float>(current_height)
                                 : 1.0f;
        const Mat4 projection = camera.projection(aspect);
        const Mat4 view = camera.view();
        gl.use_program(program);
        if (loc_root >= 0) {
            gl.uniform3f(loc_root, root_offset[0], root_offset[1], root_offset[2]);
        }
        if (loc_bones >= 0 && !bone_skin.empty()) {
            const GLsizei upload =
                static_cast<GLsizei>(std::min<size_t>(bone_skin.size(), 256));
            gl.uniform_matrix4fv(loc_bones, upload, GL_FALSE, bone_skin.data()->data());
        }

        gl.uniform_matrix4fv(loc_view, 1, GL_FALSE, view.data());
        gl.uniform_matrix4fv(loc_projection, 1, GL_FALSE, projection.data());
        if (loc_camera_pos >= 0) {
            const viewer::Vec3 eye = camera.eye();
            gl.uniform3f(loc_camera_pos, eye.x, eye.y, eye.z);
        }
        if (loc_texture_enabled >= 0) {
            gl.uniform1f(loc_texture_enabled, textures_enabled ? 1.0f : 0.0f);
        }
        if (loc_normal_enabled >= 0) {
            gl.uniform1f(loc_normal_enabled, normal_mapping_enabled ? 1.0f : 0.0f);
        }

        gl.active_texture(GL_TEXTURE0);
        const viewer::Frustum frustum =
            viewer::Frustum::from_view_projection(viewer::multiply(projection, view));
        for (const GpuMesh& mesh : scene.meshes) {
            const bool lod_ok = mesh.lod_mask == 0 || ((mesh.lod_mask >> lod_level) & 1ull) != 0;
            // A zero group mask means "not configured" (maps don't expose a
            // default), so it must not filter anything out.
            const bool group_ok =
                mesh.group_mask == 0 || group_mask == 0 || (mesh.group_mask & group_mask) != 0;
            if (!lod_ok || !group_ok) {
                continue;
            }
            // Effect materials (smoke, lightshafts) are additive or
            // translucent; as opaque geometry they just hide the map.
            if (map != nullptr && mesh.textures.is_effect) {
                continue;
            }
            const WorldBounds world = mesh_world_bounds(mesh);
            // Skinned meshes are culled against their bind pose, which can be
            // far from the animated pose; keep them always.
            if (!mesh.skinned && !frustum.contains_aabb(world.min, world.max)) {
                continue;
            }
            gl.uniform_matrix4fv(loc_model, 1, GL_FALSE, mesh.model_matrix.data());
            glBindTexture(GL_TEXTURE_2D, mesh.textures.albedo);
            gl.active_texture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, mesh.textures.normal);
            gl.active_texture(GL_TEXTURE2);
            glBindTexture(GL_TEXTURE_2D, mesh.textures.roughness);
            gl.active_texture(GL_TEXTURE3);
            glBindTexture(GL_TEXTURE_2D, mesh.textures.metalness);
            gl.active_texture(GL_TEXTURE0);
            gl.bind_vertex_array(mesh.vao);
            glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(mesh.index_count), GL_UNSIGNED_INT, nullptr);
        }
        gl.bind_vertex_array(0);

        if (show_grid) {
            gl.use_program(line_program);
            const Mat4 mvp = viewer::multiply(projection, view);
            gl.uniform_matrix4fv(loc_line_mvp, 1, GL_FALSE, mvp.data());
            gl.uniform4f(loc_line_color, 0.28f, 0.30f, 0.34f, 1.0f);
            gl.bind_vertex_array(grid_vao);
            gl.draw_arrays(GL_LINES, 0, grid_vertex_count);
            gl.bind_vertex_array(0);
            gl.use_program(program);
        }

        const auto draw_overlay_lines = [&](const std::vector<float>& vertices, float r, float g, float b,
                                            bool source_space = true) {
            if (vertices.empty()) {
                return;
            }
            gl.use_program(line_program);
            const Mat4 overlay_model = source_space ? source_to_y_up() : identity();
            const Mat4 mvp = viewer::multiply(viewer::multiply(projection, view), overlay_model);
            gl.uniform_matrix4fv(loc_line_mvp, 1, GL_FALSE, mvp.data());
            gl.uniform4f(loc_line_color, r, g, b, 1.0f);
            gl.bind_vertex_array(overlay_vao);
            gl.bind_buffer(GL_ARRAY_BUFFER, overlay_vbo);
            gl.buffer_data(GL_ARRAY_BUFFER, static_cast<GLsizeiptr>(vertices.size() * sizeof(float)),
                           vertices.data(), GL_DYNAMIC_DRAW);
            gl.draw_arrays(GL_LINES, 0, static_cast<GLsizei>(vertices.size() / 3));
            gl.bind_vertex_array(0);
            gl.use_program(program);
        };

        if (show_skeleton && model != nullptr) {
            std::vector<float> lines;
            for (size_t bi = 0; bi < bone_world.size(); ++bi) {
                const int32_t parent = bone_parents[bi];
                if (parent < 0 || static_cast<size_t>(parent) >= bone_world.size()) {
                    continue;
                }
                const Mat4& bone_mat = bone_world[bi];
                const Mat4& parent_mat = bone_world[static_cast<size_t>(parent)];
                lines.insert(lines.end(), {parent_mat[12], parent_mat[13], parent_mat[14],
                                           bone_mat[12], bone_mat[13], bone_mat[14]});
            }
            draw_overlay_lines(lines, 1.0f, 0.55f, 0.1f);
        }
        if (show_entities && map != nullptr) {
            std::vector<float> lines;
            const float cross_size = std::max(scene.radius * 0.004f, 0.5f);
            for (size_t ei = 0; ei < s2_map_entity_count(map); ++ei) {
                s2_entity_view entity{};
                if (s2_map_entity_at(map, ei, &entity, &error) != S2_OK) {
                    continue;
                }
                const float x = entity.origin[0];
                const float y = entity.origin[1];
                const float z = entity.origin[2];
                lines.insert(lines.end(), {x - cross_size, y, z, x + cross_size, y, z});
                lines.insert(lines.end(), {x, y - cross_size, z, x, y + cross_size, z});
                lines.insert(lines.end(), {x, y, z - cross_size, x, y, z + cross_size});
            }
            draw_overlay_lines(lines, 0.2f, 0.8f, 1.0f);
        }
        if (selected_mesh >= 0 && static_cast<size_t>(selected_mesh) < scene.meshes.size()) {
            const WorldBounds world = mesh_world_bounds(scene.meshes[static_cast<size_t>(selected_mesh)]);
            const viewer::Vec3 corners[8] = {
                {world.min.x, world.min.y, world.min.z}, {world.max.x, world.min.y, world.min.z},
                {world.min.x, world.max.y, world.min.z}, {world.max.x, world.max.y, world.min.z},
                {world.min.x, world.min.y, world.max.z}, {world.max.x, world.min.y, world.max.z},
                {world.min.x, world.max.y, world.max.z}, {world.max.x, world.max.y, world.max.z},
            };
            static const int edges[12][2] = {{0, 1}, {1, 3}, {3, 2}, {2, 0}, {4, 5}, {5, 7},
                                             {7, 6}, {6, 4}, {0, 4}, {1, 5}, {2, 6}, {3, 7}};
            std::vector<float> lines;
            for (const auto& edge : edges) {
                const viewer::Vec3& a = corners[edge[0]];
                const viewer::Vec3& b = corners[edge[1]];
                lines.insert(lines.end(), {a.x, a.y, a.z, b.x, b.y, b.z});
            }
            draw_overlay_lines(lines, 1.0f, 0.85f, 0.2f, false);
        }
        if (show_hud) {
            ui.begin(current_width, current_height);
            std::string asset_label = map != nullptr ? "map " + map_name : model_path;
            const size_t slash = asset_label.find_last_of('/');
            if (slash != std::string::npos) {
                asset_label = asset_label.substr(slash + 1);
            }
            char status[512];
            if (playback.active) {
                std::snprintf(status, sizeof(status),
                              "%s  |  %s %s  %.2fs  %.2fx  |  lod %u  group 0x%llx",
                              asset_label.c_str(), playback.sequence_mode ? "seq" : "clip",
                              playback.label.c_str(), playback.time, playback.speed, lod_level,
                              static_cast<unsigned long long>(group_mask));
            } else {
                std::snprintf(status, sizeof(status), "%s  |  lod %u  group 0x%llx",
                              asset_label.c_str(), lod_level,
                              static_cast<unsigned long long>(group_mask));
            }
            const float hud_width = std::min(780.0f, static_cast<float>(current_width) - 16.0f);
            ui.panel(8, 8, hud_width, 34, 0.03f, 0.04f, 0.05f, 0.7f);
            ui.text(14, 15, status, 0.92f, 0.93f, 0.95f, 1.6f);

            const char* help_lines[] = {
                "h: toggle help",
                "mouse drag: orbit / look",
                "click: pick mesh",
                "wheel: zoom",
                "f: fly / orbit camera",
                "space: play / pause",
                "n / p: next / previous clip",
                "[ / ]: playback speed",
                ", / .: step one frame",
                "w: wireframe",
                "t: textures    m: normal maps",
                "d: grid    b: skeleton    e: entities",
                "l / L: LOD down / up",
                "g: mesh group mask",
                "q / esc: quit",
            };
            const int help_count = static_cast<int>(sizeof(help_lines) / sizeof(help_lines[0]));
            if (show_help) {
                const float help_width = std::min(400.0f, static_cast<float>(current_width) - 16.0f);
                ui.panel(8, 50, help_width, static_cast<float>(help_count) * 20.0f + 14.0f, 0.03f, 0.04f,
                         0.05f, 0.85f);
                for (int line = 0; line < help_count; ++line) {
                    ui.text(16, 58 + static_cast<float>(line) * 20.0f, help_lines[line], 0.85f, 0.87f,
                            0.9f, 1.4f);
                }
            } else {
                ui.text(14, 52, "h: help", 0.6f, 0.62f, 0.66f, 1.4f);
            }
            ui.end();
        }
        if (swap_buffers) {
            glXSwapBuffers(display, window);
        }
    };

    if (screenshot != nullptr) {
        render_frame(false);
        const bool ok = write_screenshot(program, current_width, current_height, screenshot);
        glXSwapBuffers(display, window);
        glXMakeCurrent(display, None, nullptr);
        glXDestroyContext(display, context);
        XDestroyWindow(display, window);
        XFreeColormap(display, colormap);
        XCloseDisplay(display);
        cleanup();
        return ok ? 0 : 1;
    }

    bool running = true;
    auto last_tick = std::chrono::steady_clock::now();
    while (running) {
        if (XPending(display) == 0) {
            if (playback.active && playback.playing) {
                const auto now = std::chrono::steady_clock::now();
                const float dt = std::chrono::duration<float>(now - last_tick).count();
                last_tick = now;
                playback.time += dt * playback.speed;
                render_frame();
                continue;
            }
            last_tick = std::chrono::steady_clock::now();
            fd_set read_fds;
            FD_ZERO(&read_fds);
            FD_SET(ConnectionNumber(display), &read_fds);
            timeval timeout{0, 16000}; // ~60 Hz responsiveness without busy waiting
            (void)select(ConnectionNumber(display) + 1, &read_fds, nullptr, nullptr, &timeout);
            continue;
        }
        XEvent event;
        XNextEvent(display, &event);
        switch (event.type) {
        case Expose:
            render_frame();
            break;
        case ConfigureNotify:
            current_width = std::max(1, event.xconfigure.width);
            current_height = std::max(1, event.xconfigure.height);
            render_frame();
            break;
        case ButtonPress:
            if (event.xbutton.button == Button1) {
                dragging = true;
                moved_since_press = false;
                last_x = event.xbutton.x;
                last_y = event.xbutton.y;
                press_x = event.xbutton.x;
                press_y = event.xbutton.y;
            } else if (event.xbutton.button == Button4) {
                camera.zoom(0.9f);
                render_frame();
            } else if (event.xbutton.button == Button5) {
                camera.zoom(1.1f);
                render_frame();
            }
            break;
        case ButtonRelease:
            if (event.xbutton.button == Button1 && dragging) {
                dragging = false;
                if (!moved_since_press) {
                    selected_mesh = pick_mesh(event.xbutton.x, event.xbutton.y);
                    if (selected_mesh >= 0) {
                        std::printf("picked mesh %d: %s\n", selected_mesh,
                                    scene.meshes[static_cast<size_t>(selected_mesh)].material.c_str());
                    } else {
                        std::printf("picked nothing\n");
                    }
                    render_frame();
                }
            }
            break;
        case MotionNotify:
            if (dragging) {
                const auto apply_motion = [&](const XMotionEvent& motion) {
                    if (std::abs(motion.x - press_x) + std::abs(motion.y - press_y) > 4) {
                        moved_since_press = true;
                    }
                    if (camera.mode() == Camera::Mode::Fly) {
                        camera.fly_look(static_cast<float>(motion.x - last_x),
                                        static_cast<float>(motion.y - last_y));
                    } else {
                        camera.orbit_drag(static_cast<float>(motion.x - last_x),
                                          static_cast<float>(motion.y - last_y));
                    }
                    last_x = motion.x;
                    last_y = motion.y;
                };
                apply_motion(event.xmotion);
                // Coalesce queued motion events: a swap per event caps
                // consumption at the refresh rate, so a fast drag builds a
                // backlog and the view trails the cursor. Apply every queued
                // delta, then draw one frame.
                while (XPending(display) > 0) {
                    XEvent next;
                    XPeekEvent(display, &next);
                    if (next.type != MotionNotify) {
                        break;
                    }
                    XNextEvent(display, &next);
                    apply_motion(next.xmotion);
                }
                render_frame();
            }
            break;
        case KeyPress: {
            const KeySym key = XLookupKeysym(&event.xkey, 0);
            if (key == XK_Escape || key == XK_q) {
                running = false;
            } else if (key == XK_space && playback.active) {
                playback.playing = !playback.playing;
                std::printf("%s playback\n", playback.playing ? "resumed" : "paused");
            } else if ((key == XK_n || key == XK_p) && playback.active) {
                const std::vector<std::string>& names =
                    playback.sequence_mode ? sequence_names : clip_names;
                if (!names.empty()) {
                    const int64_t count = static_cast<int64_t>(names.size());
                    int64_t next = static_cast<int64_t>(playback.index) + (key == XK_n ? 1 : -1);
                    next = ((next % count) + count) % count;
                    playback.index = static_cast<size_t>(next);
                    playback.label = names[playback.index];
                    playback.time = 0.0f;
                    std::printf("clip: %s\n", playback.label.c_str());
                }
            } else if (key == XK_bracketleft || key == XK_bracketright) {
                playback.speed = std::clamp(playback.speed * (key == XK_bracketright ? 1.5f : 1.0f / 1.5f),
                                           0.1f, 10.0f);
                std::printf("speed: %.2fx\n", playback.speed);
            } else if ((key == XK_comma || key == XK_period) && playback.active) {
                playback.playing = false;
                playback.time = std::max(0.0f, playback.time + (key == XK_period ? 1.0f : -1.0f) / 30.0f);
                std::printf("time: %.3fs\n", playback.time);
            } else if (key == XK_f) {
                camera.toggle_mode();
                std::printf("camera: %s\n", camera.mode() == Camera::Mode::Fly ? "fly" : "orbit");
            } else if (key == XK_w) {
                wireframe = !wireframe;
                glPolygonMode(GL_FRONT_AND_BACK, wireframe ? GL_LINE : GL_FILL);
            } else if (key == XK_t) {
                textures_enabled = !textures_enabled;
            } else if (key == XK_m) {
                normal_mapping_enabled = !normal_mapping_enabled;
            } else if (key == XK_d) {
                show_grid = !show_grid;
            } else if (key == XK_b) {
                show_skeleton = !show_skeleton;
            } else if (key == XK_e) {
                show_entities = !show_entities;
            } else if (key == XK_l || key == XK_L) {
                if (lod_level_count > 1) {
                    if (key == XK_l) {
                        lod_level = (lod_level + 1) % lod_level_count;
                    } else {
                        lod_level = (lod_level + lod_level_count - 1) % lod_level_count;
                    }
                    std::printf("LOD level: %u\n", lod_level);
                }
            } else if (key == XK_h) {
                show_help = !show_help;
            } else if (key == XK_g) {
                if (group_mask == 0) {
                    group_mask = 1;
                } else {
                    const uint64_t next = group_mask << 1;
                    group_mask = next == 0 ? 1 : next;
                }
                std::printf("mesh group mask: 0x%llx\n", static_cast<unsigned long long>(group_mask));
            }
            render_frame();
            break;
        }
        default:
            break;
        }
    }

    glXMakeCurrent(display, None, nullptr);
    glXDestroyContext(display, context);
    XDestroyWindow(display, window);
    XFreeColormap(display, colormap);
    XCloseDisplay(display);
    cleanup();
    return 0;
}
