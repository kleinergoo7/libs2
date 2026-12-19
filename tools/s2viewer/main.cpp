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
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_write.h>

namespace {

// ---------------------------------------------------------------------------
// Small matrix helpers (column major, OpenGL convention)
// ---------------------------------------------------------------------------

using Mat4 = std::array<float, 16>;

Mat4 identity()
{
    return {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
}

Mat4 multiply(const Mat4& a, const Mat4& b)
{
    Mat4 result{};
    result.fill(0);
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            float sum = 0;
            for (int k = 0; k < 4; ++k) {
                sum += a[static_cast<size_t>(k * 4 + row)] * b[static_cast<size_t>(col * 4 + k)];
            }
            result[static_cast<size_t>(col * 4 + row)] = sum;
        }
    }
    return result;
}

Mat4 perspective(float fovy_rad, float aspect, float near_plane, float far_plane)
{
    const float t = 1.0f / std::tan(fovy_rad * 0.5f);
    Mat4 m{};
    m.fill(0);
    m[0] = t / aspect;
    m[5] = t;
    m[10] = (far_plane + near_plane) / (near_plane - far_plane);
    m[11] = -1.0f;
    m[14] = (2.0f * far_plane * near_plane) / (near_plane - far_plane);
    return m;
}

Mat4 look_at(const float eye[3], const float center[3], const float up_in[3])
{
    float f[3] = {center[0] - eye[0], center[1] - eye[1], center[2] - eye[2]};
    const float fl = std::sqrt(f[0] * f[0] + f[1] * f[1] + f[2] * f[2]);
    for (float& v : f) {
        v /= fl;
    }
    float s[3] = {f[1] * up_in[2] - f[2] * up_in[1], f[2] * up_in[0] - f[0] * up_in[2],
                  f[0] * up_in[1] - f[1] * up_in[0]};
    const float sl = std::sqrt(s[0] * s[0] + s[1] * s[1] + s[2] * s[2]);
    for (float& v : s) {
        v /= sl;
    }
    const float u[3] = {s[1] * f[2] - s[2] * f[1], s[2] * f[0] - s[0] * f[2], s[0] * f[1] - s[1] * f[0]};

    Mat4 m = identity();
    m[0] = s[0];  m[1] = u[0];  m[2] = -f[0];
    m[4] = s[1];  m[5] = u[1];  m[6] = -f[1];
    m[8] = s[2];  m[9] = u[2];  m[10] = -f[2];
    m[12] = -(s[0] * eye[0] + s[1] * eye[1] + s[2] * eye[2]);
    m[13] = -(u[0] * eye[0] + u[1] * eye[1] + u[2] * eye[2]);
    m[14] = f[0] * eye[0] + f[1] * eye[1] + f[2] * eye[2];
    return m;
}

// Source 2 is Z-up; rotate to Y-up: (x, y, z) -> (x, z, -y).
void transform_point(const Mat4& m, const float in[3], float out[3])
{
    out[0] = m[0] * in[0] + m[4] * in[1] + m[8] * in[2] + m[12];
    out[1] = m[1] * in[0] + m[5] * in[1] + m[9] * in[2] + m[13];
    out[2] = m[2] * in[0] + m[6] * in[1] + m[10] * in[2] + m[14];
}

Mat4 source_to_y_up()
{
    Mat4 m = identity();
    m[5] = 0;  m[6] = 1;    // y' = z
    m[9] = -1; m[10] = 0;   // z' = -y
    return m;
}

// ---------------------------------------------------------------------------
// OpenGL function loader (core 3.3 entry points not in the legacy headers)
// ---------------------------------------------------------------------------

template <typename T>
T load_gl(const char* name)
{
    const void* proc = reinterpret_cast<const void*>(glXGetProcAddressARB(
        reinterpret_cast<const GLubyte*>(name)));
    if (proc == nullptr) {
        std::fprintf(stderr, "missing OpenGL entry point: %s\n", name);
        std::exit(1);
    }
    return reinterpret_cast<T>(const_cast<void*>(proc));
}

using PFNGLGENVERTEXARRAYS = void (*)(GLsizei, GLuint*);
using PFNGLBINDVERTEXARRAY = void (*)(GLuint);
using PFNGLDELETEVERTEXARRAYS = void (*)(GLsizei, const GLuint*);
using PFNGLGENBUFFERSPROC = void (*)(GLsizei, GLuint*);
using PFNGLBINDBUFFERPROC = void (*)(GLenum, GLuint);
using PFNGLBUFFERDATAPROC = void (*)(GLenum, GLsizeiptr, const void*, GLenum);
using PFNGLDELETEBUFFERSPROC = void (*)(GLsizei, const GLuint*);
using PFNGLCREATESHADERPROC = GLuint (*)(GLenum);
using PFNGLSHADERSOURCEPROC = void (*)(GLuint, GLsizei, const GLchar* const*, const GLint*);
using PFNGLCOMPILESHADERPROC = void (*)(GLuint);
using PFNGLGETSHADERIVPROC = void (*)(GLuint, GLenum, GLint*);
using PFNGLGETSHADERINFOLOGPROC = void (*)(GLuint, GLsizei, GLsizei*, GLchar*);
using PFNGLDELETESHADERPROC = void (*)(GLuint);
using PFNGLCREATEPROGRAMPROC = GLuint (*)();
using PFNGLATTACHSHADERPROC = void (*)(GLuint, GLuint);
using PFNGLLINKPROGRAMPROC = void (*)(GLuint);
using PFNGLGETPROGRAMIVPROC = void (*)(GLuint, GLenum, GLint*);
using PFNGLGETPROGRAMINFOLOGPROC = void (*)(GLuint, GLsizei, GLsizei*, GLchar*);
using PFNGLUSEPROGRAMPROC = void (*)(GLuint);
using PFNGLDELETEPROGRAMPROC = void (*)(GLuint);
using PFNGLGETUNIFORMLOCATIONPROC = GLint (*)(GLuint, const GLchar*);
using PFNGLUNIFORMMATRIX4FVPROC = void (*)(GLint, GLsizei, GLboolean, const GLfloat*);
using PFNGLVERTEXATTRIBPOINTERPROC = void (*)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void*);
using PFNGLENABLEVERTEXATTRIBARRAYPROC = void (*)(GLuint);
using PFNGLACTIVETEXTUREPROC = void (*)(GLenum);
using PFNGLGENTEXTURESPROC = void (*)(GLsizei, GLuint*);
using PFNGLDELETETEXTURESPROC = void (*)(GLsizei, const GLuint*);
using PFNGLGENERATEMIPMAPPROC = void (*)(GLenum);
using PFNGLUNIFORM1IPROC = void (*)(GLint, GLint);
using PFNGLUNIFORM3FPROC = void (*)(GLint, GLfloat, GLfloat, GLfloat);

struct GlFunctions {
    PFNGLGENVERTEXARRAYS gen_vertex_arrays = nullptr;
    PFNGLBINDVERTEXARRAY bind_vertex_array = nullptr;
    PFNGLDELETEVERTEXARRAYS delete_vertex_arrays = nullptr;
    PFNGLGENBUFFERSPROC gen_buffers = nullptr;
    PFNGLBINDBUFFERPROC bind_buffer = nullptr;
    PFNGLBUFFERDATAPROC buffer_data = nullptr;
    PFNGLDELETEBUFFERSPROC delete_buffers = nullptr;
    PFNGLCREATESHADERPROC create_shader = nullptr;
    PFNGLSHADERSOURCEPROC shader_source = nullptr;
    PFNGLCOMPILESHADERPROC compile_shader = nullptr;
    PFNGLGETSHADERIVPROC get_shader_iv = nullptr;
    PFNGLGETSHADERINFOLOGPROC get_shader_info_log = nullptr;
    PFNGLDELETESHADERPROC delete_shader = nullptr;
    PFNGLCREATEPROGRAMPROC create_program = nullptr;
    PFNGLATTACHSHADERPROC attach_shader = nullptr;
    PFNGLLINKPROGRAMPROC link_program = nullptr;
    PFNGLGETPROGRAMIVPROC get_program_iv = nullptr;
    PFNGLGETPROGRAMINFOLOGPROC get_program_info_log = nullptr;
    PFNGLUSEPROGRAMPROC use_program = nullptr;
    PFNGLDELETEPROGRAMPROC delete_program = nullptr;
    PFNGLGETUNIFORMLOCATIONPROC get_uniform_location = nullptr;
    PFNGLUNIFORMMATRIX4FVPROC uniform_matrix4fv = nullptr;
    PFNGLVERTEXATTRIBPOINTERPROC vertex_attrib_pointer = nullptr;
    PFNGLENABLEVERTEXATTRIBARRAYPROC enable_vertex_attrib_array = nullptr;
    PFNGLACTIVETEXTUREPROC active_texture = nullptr;
    PFNGLGENTEXTURESPROC gen_textures = nullptr;
    PFNGLDELETETEXTURESPROC delete_textures = nullptr;
    PFNGLGENERATEMIPMAPPROC generate_mipmap = nullptr;
    PFNGLUNIFORM1IPROC uniform1i = nullptr;
    PFNGLUNIFORM3FPROC uniform3f = nullptr;

    void load()
    {
        gen_vertex_arrays = load_gl<PFNGLGENVERTEXARRAYS>("glGenVertexArrays");
        bind_vertex_array = load_gl<PFNGLBINDVERTEXARRAY>("glBindVertexArray");
        delete_vertex_arrays = load_gl<PFNGLDELETEVERTEXARRAYS>("glDeleteVertexArrays");
        gen_buffers = load_gl<PFNGLGENBUFFERSPROC>("glGenBuffers");
        bind_buffer = load_gl<PFNGLBINDBUFFERPROC>("glBindBuffer");
        buffer_data = load_gl<PFNGLBUFFERDATAPROC>("glBufferData");
        delete_buffers = load_gl<PFNGLDELETEBUFFERSPROC>("glDeleteBuffers");
        create_shader = load_gl<PFNGLCREATESHADERPROC>("glCreateShader");
        shader_source = load_gl<PFNGLSHADERSOURCEPROC>("glShaderSource");
        compile_shader = load_gl<PFNGLCOMPILESHADERPROC>("glCompileShader");
        get_shader_iv = load_gl<PFNGLGETSHADERIVPROC>("glGetShaderiv");
        get_shader_info_log = load_gl<PFNGLGETSHADERINFOLOGPROC>("glGetShaderInfoLog");
        delete_shader = load_gl<PFNGLDELETESHADERPROC>("glDeleteShader");
        create_program = load_gl<PFNGLCREATEPROGRAMPROC>("glCreateProgram");
        attach_shader = load_gl<PFNGLATTACHSHADERPROC>("glAttachShader");
        link_program = load_gl<PFNGLLINKPROGRAMPROC>("glLinkProgram");
        get_program_iv = load_gl<PFNGLGETPROGRAMIVPROC>("glGetProgramiv");
        get_program_info_log = load_gl<PFNGLGETPROGRAMINFOLOGPROC>("glGetProgramInfoLog");
        use_program = load_gl<PFNGLUSEPROGRAMPROC>("glUseProgram");
        delete_program = load_gl<PFNGLDELETEPROGRAMPROC>("glDeleteProgram");
        get_uniform_location = load_gl<PFNGLGETUNIFORMLOCATIONPROC>("glGetUniformLocation");
        uniform_matrix4fv = load_gl<PFNGLUNIFORMMATRIX4FVPROC>("glUniformMatrix4fv");
        vertex_attrib_pointer = load_gl<PFNGLVERTEXATTRIBPOINTERPROC>("glVertexAttribPointer");
        enable_vertex_attrib_array = load_gl<PFNGLENABLEVERTEXATTRIBARRAYPROC>("glEnableVertexAttribArray");
        active_texture = load_gl<PFNGLACTIVETEXTUREPROC>("glActiveTexture");
        gen_textures = load_gl<PFNGLGENTEXTURESPROC>("glGenTextures");
        delete_textures = load_gl<PFNGLDELETETEXTURESPROC>("glDeleteTextures");
        generate_mipmap = load_gl<PFNGLGENERATEMIPMAPPROC>("glGenerateMipmap");
        uniform1i = load_gl<PFNGLUNIFORM1IPROC>("glUniform1i");
        uniform3f = load_gl<PFNGLUNIFORM3FPROC>("glUniform3f");
    }
};

// ---------------------------------------------------------------------------
// Asset loading
// ---------------------------------------------------------------------------

struct GpuMesh {
    GLuint vao = 0;
    GLuint vbo = 0;
    GLuint ebo = 0;
    GLuint texture = 0;
    size_t index_count = 0;
    std::string material;
    Mat4 model_matrix = identity();
};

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
uniform mat4 uBones[256];
uniform mat4 model;
uniform vec3 uRootOffset;
uniform mat4 view;
uniform mat4 projection;
out vec3 world_normal;
out vec2 frag_uv;
void main()
{
    mat4 skin = weights.x * uBones[int(joints.x + 0.5)]
              + weights.y * uBones[int(joints.y + 0.5)]
              + weights.z * uBones[int(joints.z + 0.5)]
              + weights.w * uBones[int(joints.w + 0.5)];
    vec4 world = model * (skin * vec4(position, 1.0) + vec4(uRootOffset, 0.0));
    world_normal = mat3(model) * mat3(skin) * normal;
    frag_uv = uv;
    gl_Position = projection * view * world;
}
)GLSL";

const char* kFragmentShader = R"GLSL(
#version 330 core
in vec3 world_normal;
in vec2 frag_uv;
uniform sampler2D albedo;
uniform vec3 light_dir;
out vec4 color;
void main()
{
    vec3 base = texture(albedo, frag_uv).rgb;
    vec3 n = normalize(world_normal);
    float diffuse = max(dot(n, normalize(light_dir)), 0.0);
    vec3 lit = base * (0.25 + 0.75 * diffuse);
    color = vec4(lit, 1.0);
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

GLuint make_texture(const GlFunctions& gl, const std::vector<s2_asset_source*>& sources,
                    const char* material_path, uint32_t mip_level = 0)
{
    GLuint texture_id = 0;
    gl.gen_textures(1, &texture_id);
    glBindTexture(GL_TEXTURE_2D, texture_id);

    auto set_fallback = [&] {
        const uint8_t grey[4] = {128, 128, 128, 255};
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, grey);
    };

    if (material_path == nullptr || material_path[0] == '\0') {
        set_fallback();
        return texture_id;
    }

    s2_resource* material_resource = load_resource(sources, material_path, "material");
    if (material_resource == nullptr) {
        set_fallback();
        return texture_id;
    }

    s2_error error{};
    s2_material* material = nullptr;
    bool have_color = false;
    const char* color_path = nullptr;
    if (s2_material_from_resource(material_resource, &material, &error) == S2_OK) {
        have_color = s2_material_find_texture_param(material, "g_tColor", &color_path, &error) == S2_OK;
    } else {
        std::fprintf(stderr, "warning: material '%s' not usable: %s\n", material_path, error.message);
    }

    if (have_color && color_path != nullptr && color_path[0] != '\0') {
        s2_resource* texture_resource = load_resource(sources, color_path, "texture");
        if (texture_resource != nullptr) {
            s2_texture* texture = nullptr;
            if (s2_texture_from_resource(texture_resource, &texture, &error) == S2_OK) {
                const uint32_t mip_count = s2_texture_mip_count(texture);
                const uint32_t mip = mip_count > 0 ? std::min(mip_level, mip_count - 1) : 0;
                s2_buffer pixels{};
                if (s2_texture_decode_rgba8(texture, mip, &pixels, &error) == S2_OK) {
                    const GLsizei mip_width =
                        static_cast<GLsizei>(std::max(1u, s2_texture_width(texture) >> mip));
                    const GLsizei mip_height =
                        static_cast<GLsizei>(std::max(1u, s2_texture_height(texture) >> mip));
                    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, mip_width, mip_height, 0, GL_RGBA,
                                 GL_UNSIGNED_BYTE, pixels.data);
                    gl.generate_mipmap(GL_TEXTURE_2D);
                    s2_buffer_free(&pixels);
                } else {
                    std::fprintf(stderr, "warning: cannot decode texture '%s': %s\n", color_path, error.message);
                    set_fallback();
                }
                s2_texture_free(texture);
            } else {
                set_fallback();
            }
            s2_resource_release(texture_resource);
        } else {
            set_fallback();
        }
    } else {
        set_fallback();
    }

    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

    s2_material_free(material);
    s2_resource_release(material_resource);
    return texture_id;
}

GLuint compile_program(const GlFunctions& gl)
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

    GLuint vertex = compile(GL_VERTEX_SHADER, kVertexShader, "vertex");
    GLuint fragment = compile(GL_FRAGMENT_SHADER, kFragmentShader, "fragment");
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
    int64_t map_limit = -1;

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
        } else if (arg == "--map" && i + 1 < argc) {
            map_name = argv[++i];
        } else if (arg == "--map-limit" && i + 1 < argc) {
            map_limit = std::atoll(argv[++i]);
        } else if (!arg.empty() && arg[0] != '-') {
            model_path = arg;
        } else {
            std::fprintf(stderr,
                         "usage: %s [--vpk pak01_dir.vpk] [--screenshot out.png] [--wireframe] "
                         "[--pose-bone N --pose-angle DEG] [--clip NAME --time SEC] "
                         "[--sequence NAME --pose P0 --pose1 P1] [--root-motion] "
                         "[model | --map NAME [--map-limit N]]\n",
                         argv[0]);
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
    uint32_t texture_mip = 0;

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
        texture_mip = 3;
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
            s2_map_instance_at(map, inst, &instance_path, transform, &error);
            Mat4 instance_mat = identity();
            for (int row = 0; row < 3; ++row) {
                for (int col = 0; col < 4; ++col) {
                    instance_mat[static_cast<size_t>(col * 4 + row)] = transform[row * 4 + col];
                }
            }
            for (size_t j = 0; j < instance_meshes; ++j) {
                s2_mesh_view view{};
                uint32_t instance_index = 0;
                if (s2_map_mesh_at(map, mesh_base + j, &view, &instance_index, &error) != S2_OK) {
                    continue;
                }
                const bool lod_ok = view.lod_mask == 0 || (view.lod_mask & 1ull) != 0;
                if (!lod_ok) {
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

        const uint64_t default_group_mask = s2_model_default_mesh_group_mask(model);
        std::vector<size_t> selected;
        for (size_t i = 0; i < mesh_count; ++i) {
            s2_mesh_view view{};
            if (s2_model_mesh_at(model, i, &view, &error) != S2_OK) {
                continue;
            }
            const bool lod_ok = s2_model_mesh_in_lod(model, view.mesh_index, 0);
            const bool group_ok =
                view.mesh_group_mask == 0 || (view.mesh_group_mask & default_group_mask) != 0;
            if (lod_ok && group_ok) {
                selected.push_back(i);
            }
        }
        if (selected.empty()) {
            for (size_t i = 0; i < mesh_count; ++i) {
                selected.push_back(i);
            }
        }
        std::printf("rendering %zu of %zu meshes (LOD 0, default mesh groups)\n", selected.size(),
                    mesh_count);
        for (size_t i : selected) {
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

    const int width = 1280;
    const int height = 800;
    XSetWindowAttributes window_attrs{};
    window_attrs.event_mask = ExposureMask | KeyPressMask | ButtonPressMask | ButtonReleaseMask |
                              PointerMotionMask | StructureNotifyMask;
    Window window = XCreateSimpleWindow(display, DefaultRootWindow(display), 0, 0, width, height, 1,
                                        BlackPixel(display, DefaultScreen(display)),
                                        WhitePixel(display, DefaultScreen(display)));
    XSelectInput(display, window, window_attrs.event_mask);
    XMapWindow(display, window);
    XStoreName(display, window, "s2viewer");

    static int visual_attribs[] = {GLX_RGBA, GLX_DOUBLEBUFFER, GLX_DEPTH_SIZE, 24, GLX_RED_SIZE, 8,
                                   GLX_GREEN_SIZE, 8, GLX_BLUE_SIZE, 8, None};
    XVisualInfo* visual = glXChooseVisual(display, DefaultScreen(display), visual_attribs);
    if (visual == nullptr) {
        std::fprintf(stderr, "no suitable GLX visual\n");
        XCloseDisplay(display);
        cleanup();
        return 1;
    }
    GLXContext context = glXCreateContext(display, visual, nullptr, GL_TRUE);
    XFree(visual);
    glXMakeCurrent(display, window, context);

    GlFunctions gl;
    gl.load();
    GLuint program = compile_program(gl);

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

    std::map<std::string, GLuint> texture_cache;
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

        std::vector<float> interleaved;
        interleaved.reserve(view.vertex_count * 16);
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

        const GLsizei stride = static_cast<GLsizei>(sizeof(float) * 16);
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
        gl.bind_vertex_array(0);

        auto [it, inserted] = texture_cache.try_emplace(gpu.material, 0);
        if (inserted) {
            it->second = make_texture(gl, texture_sources, gpu.material.c_str(), texture_mip);
        }
        gpu.texture = it->second;
        scene.meshes.push_back(gpu);
        std::printf("mesh %zu: %zu vertices, %zu indices, material '%s'\n", i, view.vertex_count,
                    view.index_count, gpu.material.c_str());
    }

    glEnable(GL_DEPTH_TEST);
    glClearColor(32.0f / 255.0f, 34.0f / 255.0f, 40.0f / 255.0f, 1.0f);
    if (wireframe) {
        glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
    }

    const GLint loc_model = gl.get_uniform_location(program, "model");
    const GLint loc_view = gl.get_uniform_location(program, "view");
    const GLint loc_projection = gl.get_uniform_location(program, "projection");
    const GLint loc_albedo = gl.get_uniform_location(program, "albedo");
    const GLint loc_light = gl.get_uniform_location(program, "light_dir");
    const GLint loc_bones = gl.get_uniform_location(program, "uBones[0]");
    const GLint loc_root = gl.get_uniform_location(program, "uRootOffset");

    // Bind pose is the identity skin; --pose-bone rotates one bone about the
    // source Y axis through the origin so skinning is visibly exercised.
    const size_t bone_count = s2_model_bone_count(model);
    std::vector<Mat4> bone_skin(bone_count, identity());
    if (bone_skin.empty()) {
        bone_skin.push_back(identity()); // unskinned geometry samples bone 0
    }
    if (bone_count > 256) {
        std::fprintf(stderr, "warning: model has %zu bones; only the first 256 are skinned\n", bone_count);
    }
    float root_offset[3] = {0, 0, 0};
    bool clip_sampled = false;
    auto apply_root_motion = [&](s2_animation* animation_handle, size_t clip_index) {
        if (!root_motion || animation_handle == nullptr) {
            return;
        }
        float position[3] = {0, 0, 0};
        float rotation[4] = {0, 0, 0, 1};
        s2_error rm_error{};
        if (s2_animation_root_motion_delta(animation_handle, clip_index, 0.0f, clip_time, position,
                                          rotation, &rm_error) == S2_OK) {
            for (int c = 0; c < 3; ++c) {
                root_offset[c] = position[c];
            }
            std::printf("root motion: (%.3f, %.3f, %.3f)\n", position[0], position[1], position[2]);
        }
    };
    if ((clip_requested || sequence_requested || !ag2_path.empty()) && model != nullptr) {
        s2_animation* animation = nullptr;
        const s2_result animation_result =
            !ag2_path.empty() ? s2_animation_from_ag2_clip(source, ag2_path.c_str(), model, &animation, &error)
                              : s2_animation_from_model(model, &animation, &error);
        if (animation_result == S2_OK) {
            bool sampling_handled = false;
            if (sequence_requested) {
                sampling_handled = true;
                size_t seq_index = static_cast<size_t>(-1);
                for (size_t si = 0; si < s2_animation_sequence_count(animation); ++si) {
                    s2_sequence_view sequence_view{};
                    if (s2_animation_sequence_view_at(animation, si, &sequence_view, &error) == S2_OK &&
                        sequence_view.name != nullptr && sequence_name == sequence_view.name) {
                        seq_index = si;
                        break;
                    }
                }
                if (seq_index == static_cast<size_t>(-1)) {
                    std::fprintf(stderr, "warning: sequence '%s' not found\n", sequence_name.c_str());
                } else {
                    std::vector<float> world(bone_count * 16);
                    if (s2_animation_sample_sequence(animation, seq_index, clip_time, pose0, pose1,
                                                     world.data(), world.size(), &error) == S2_OK) {
                        std::printf("sampling sequence '%s' at %.3fs pose=(%.3f, %.3f)\n",
                                    sequence_name.c_str(), clip_time, pose0, pose1);
                        for (size_t bi = 0; bi < bone_count; ++bi) {
                            s2_bone_view bone_view{};
                            s2_model_bone_at(model, bi, &bone_view, &error);
                            Mat4 world_mat{};
                            std::memcpy(world_mat.data(), world.data() + bi * 16, sizeof(Mat4));
                            Mat4 inv_bind{};
                            std::memcpy(inv_bind.data(), bone_view.inverse_bind_pose, sizeof(Mat4));
                            bone_skin[bi] = multiply(world_mat, inv_bind);
                        }
                        clip_sampled = true;
                    } else {
                        std::fprintf(stderr, "sequence sample failed: %s\n", error.message);
                    }
                }
            }
            if (!clip_sampled && !sampling_handled) {
            size_t clip_index = static_cast<size_t>(-1);
            std::string resolved_clip_name;
            const size_t clip_count = s2_animation_clip_count(animation);
            for (size_t ci = 0; ci < clip_count; ++ci) {
                const char* name = nullptr;
                if (s2_animation_clip_info(animation, ci, &name, nullptr, nullptr, nullptr, &error) == S2_OK &&
                    name != nullptr && (clip_name.empty() || clip_name == name)) {
                    clip_index = ci;
                    resolved_clip_name = name;
                    break;
                }
            }
            if (clip_index != static_cast<size_t>(-1)) {
                std::vector<float> world(bone_count * 16);
                if (s2_animation_sample(animation, clip_index, clip_time, world.data(), world.size(),
                                        &error) == S2_OK) {
                    std::printf("sampling clip '%s' at %.3fs\n", resolved_clip_name.c_str(), clip_time);
                    for (size_t bi = 0; bi < bone_count; ++bi) {
                        s2_bone_view bone_view{};
                        s2_model_bone_at(model, bi, &bone_view, &error);
                        Mat4 world_mat{};
                        std::memcpy(world_mat.data(), world.data() + bi * 16, sizeof(Mat4));
                        Mat4 inv_bind{};
                        std::memcpy(inv_bind.data(), bone_view.inverse_bind_pose, sizeof(Mat4));
                        bone_skin[bi] = multiply(world_mat, inv_bind);
                    }
                    clip_sampled = true;
                    apply_root_motion(animation, clip_index);
                } else {
                    std::fprintf(stderr, "clip sample failed: %s\n", error.message);
                }
            }
            if (clip_index == static_cast<size_t>(-1)) {
                std::fprintf(stderr, "warning: clip '%s' not found; rendering bind pose\n",
                             clip_name.c_str());
            }
            }
            s2_animation_free(animation);
        } else {
            std::fprintf(stderr, "animation load failed: %s\n", error.message);
        }
    }
    if (!clip_sampled && pose_bone >= 0 && static_cast<size_t>(pose_bone) < bone_count) {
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
    const float light_dir[3] = {0.4f, 0.8f, 0.6f};
    gl.uniform3f(loc_light, light_dir[0], light_dir[1], light_dir[2]);

    float yaw = 0.35f;
    float pitch = 0.22f;
    float distance = scene.radius * 2.1f;
    int current_width = width;
    int current_height = height;
    bool dragging = false;
    int last_x = 0;
    int last_y = 0;

    auto render_frame = [&](bool swap_buffers = true) {
        glViewport(0, 0, current_width, current_height);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

        const float aspect = current_height > 0
                                 ? static_cast<float>(current_width) / static_cast<float>(current_height)
                                 : 1.0f;
        const Mat4 projection = perspective(0.785398f, aspect, std::max(0.01f, distance * 0.01f),
                                            distance * 20.0f + scene.radius * 10.0f);
        const float eye[3] = {
            scene.center[0] + distance * std::cos(pitch) * std::sin(yaw),
            scene.center[1] + distance * std::sin(pitch),
            scene.center[2] + distance * std::cos(pitch) * std::cos(yaw),
        };
        const float up[3] = {0.0f, 1.0f, 0.0f};
        const Mat4 view = look_at(eye, scene.center, up);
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

        gl.active_texture(GL_TEXTURE0);
        for (const GpuMesh& mesh : scene.meshes) {
            gl.uniform_matrix4fv(loc_model, 1, GL_FALSE, mesh.model_matrix.data());
            glBindTexture(GL_TEXTURE_2D, mesh.texture);
            gl.bind_vertex_array(mesh.vao);
            glDrawElements(GL_TRIANGLES, static_cast<GLsizei>(mesh.index_count), GL_UNSIGNED_INT, nullptr);
        }
        gl.bind_vertex_array(0);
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
            XCloseDisplay(display);
        cleanup();
        return ok ? 0 : 1;
    }

    bool running = true;
    while (running) {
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
                last_x = event.xbutton.x;
                last_y = event.xbutton.y;
            } else if (event.xbutton.button == Button4) {
                distance *= 0.9f;
                render_frame();
            } else if (event.xbutton.button == Button5) {
                distance *= 1.1f;
                render_frame();
            }
            break;
        case ButtonRelease:
            if (event.xbutton.button == Button1) {
                dragging = false;
            }
            break;
        case MotionNotify:
            if (dragging) {
                yaw += static_cast<float>(event.xmotion.x - last_x) * 0.01f;
                pitch += static_cast<float>(event.xmotion.y - last_y) * 0.01f;
                pitch = std::clamp(pitch, -1.4f, 1.4f);
                last_x = event.xmotion.x;
                last_y = event.xmotion.y;
                render_frame();
            }
            break;
        case KeyPress: {
            const KeySym key = XLookupKeysym(&event.xkey, 0);
            if (key == XK_Escape || key == XK_q) {
                running = false;
            }
            break;
        }
        default:
            break;
        }
    }

    glXMakeCurrent(display, None, nullptr);
    glXDestroyContext(display, context);
    XDestroyWindow(display, window);
    XCloseDisplay(display);
    cleanup();
    return 0;
}
