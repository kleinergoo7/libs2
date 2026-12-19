// Material and dependency-resolution tests against real CS2 assets.
#include <doctest.h>
#include <libs2/s2_asset_source.h>
#include <libs2/s2_material.h>
#include <libs2/s2_model.h>
#include <libs2/s2_resource.h>
#include <libs2/s2_texture.h>

#include <cstdlib>
#include <filesystem>
#include <string>

namespace {

std::filesystem::path cs2_root()
{
    if (const char* env = std::getenv("LIBS2_CS2_DIR")) {
        return env;
    }
    return "/mnt/shared/hdd/SteamLibrary/steamapps/common/Counter-Strike Global Offensive";
}

struct SourceHandle {
    s2_asset_source* source = nullptr;
    ~SourceHandle() { s2_asset_source_free(source); }
};

struct ResourceHandle {
    s2_resource* resource = nullptr;
    ~ResourceHandle() { s2_resource_release(resource); }
};

struct MaterialHandle {
    s2_material* material = nullptr;
    ~MaterialHandle() { s2_material_free(material); }
};

struct TextureHandle {
    s2_texture* texture = nullptr;
    ~TextureHandle() { s2_texture_free(texture); }
};

struct ModelHandle {
    s2_model* model = nullptr;
    ~ModelHandle() { s2_model_free(model); }
};

s2_resource* load_resource(s2_asset_source* source, const char* path, s2_error& error)
{
    s2_buffer buffer{};
    REQUIRE(s2_asset_source_read(source, path, &buffer, &error) == S2_OK);
    s2_resource* resource = nullptr;
    const s2_result result = s2_resource_from_memory(buffer.data, buffer.size, path, &resource, &error);
    s2_buffer_free(&buffer);
    REQUIRE(result == S2_OK);
    return resource;
}

} // namespace

TEST_CASE("AK-47 material exposes shader and g_tColor texture")
{
    const std::filesystem::path pak = cs2_root() / "game/csgo/pak01_dir.vpk";
    if (!std::filesystem::exists(pak)) {
        MESSAGE("CS2 not installed, skipping");
        return;
    }

    SourceHandle source;
    s2_error error{};
    REQUIRE(s2_asset_source_open_vpk(pak.c_str(), &source.source, &error) == S2_OK);

    auto open = [&](const char* logical) {
        char resolved[512];
        REQUIRE(s2_asset_source_resolve(source.source, logical, resolved, sizeof(resolved), &error) == S2_OK);
        return std::string(resolved);
    };

    const std::string material_path = open("materials/models/weapons/v_models/rif_ak47/ak47.vmat");
    CHECK(material_path == "materials/models/weapons/v_models/rif_ak47/ak47.vmat_c");

    ResourceHandle material_resource;
    material_resource.resource = load_resource(source.source, "materials/models/weapons/v_models/rif_ak47/ak47.vmat", error);

    MaterialHandle material;
    REQUIRE(s2_material_from_resource(material_resource.resource, &material.material, &error) == S2_OK);
    CHECK(std::string(s2_material_shader_name(material.material)) == "csgo_weapon.vfx");
    CHECK(s2_material_texture_param_count(material.material) >= 10);

    const char* color_path = nullptr;
    REQUIRE(s2_material_find_texture_param(material.material, "g_tColor", &color_path, &error) == S2_OK);
    REQUIRE(color_path != nullptr);
    CHECK(std::string(color_path).find("ak47_color") != std::string::npos);

    // The logical texture path resolves and decodes through the chain.
    const std::string texture_path = open(color_path);
    CHECK(texture_path.size() > 7);
    CHECK(texture_path.substr(texture_path.size() - 7) == ".vtex_c");

    ResourceHandle texture_resource;
    texture_resource.resource = load_resource(source.source, color_path, error);
    TextureHandle texture;
    REQUIRE(s2_texture_from_resource(texture_resource.resource, &texture.texture, &error) == S2_OK);
    CHECK(s2_texture_width(texture.texture) > 0);
    CHECK(s2_texture_height(texture.texture) > 0);

    s2_buffer pixels{};
    REQUIRE(s2_texture_decode_rgba8(texture.texture, 0, &pixels, &error) == S2_OK);
    CHECK(pixels.size == static_cast<size_t>(s2_texture_width(texture.texture)) *
                             s2_texture_height(texture.texture) * 4);
    s2_buffer_free(&pixels);
}

TEST_CASE("AK-47 model materials resolve to decodable textures")
{
    const std::filesystem::path pak = cs2_root() / "game/csgo/pak01_dir.vpk";
    if (!std::filesystem::exists(pak)) {
        MESSAGE("CS2 not installed, skipping");
        return;
    }

    SourceHandle source;
    s2_error error{};
    REQUIRE(s2_asset_source_open_vpk(pak.c_str(), &source.source, &error) == S2_OK);

    ResourceHandle model_resource;
    model_resource.resource = load_resource(source.source, "weapons/models/ak47/weapon_rif_ak47.vmdl", error);

    ModelHandle model;
    REQUIRE(s2_model_from_resource(model_resource.resource, &model.model, &error) == S2_OK);

    const size_t mesh_count = s2_model_mesh_count(model.model);
    REQUIRE(mesh_count > 0);

    bool any_texture_decoded = false;
    for (size_t i = 0; i < mesh_count; ++i) {
        s2_mesh_view mesh{};
        REQUIRE(s2_model_mesh_at(model.model, i, &mesh, &error) == S2_OK);
        if (mesh.material_path == nullptr || mesh.material_path[0] == '\0') {
            continue;
        }
        MESSAGE("mesh " << i << " material " << std::string(mesh.material_path));
        CHECK(s2_asset_source_exists(source.source, mesh.material_path));

        ResourceHandle material_resource;
        material_resource.resource = load_resource(source.source, mesh.material_path, error);
        MaterialHandle material;
        if (s2_material_from_resource(material_resource.resource, &material.material, &error) != S2_OK) {
            MESSAGE("material " << mesh.material_path << " unsupported: " << error.message);
            continue;
        }

        const char* color_path = nullptr;
        if (s2_material_find_texture_param(material.material, "g_tColor", &color_path, &error) != S2_OK ||
            color_path == nullptr) {
            continue;
        }
        ResourceHandle texture_resource;
        texture_resource.resource = load_resource(source.source, color_path, error);
        TextureHandle texture;
        REQUIRE(s2_texture_from_resource(texture_resource.resource, &texture.texture, &error) == S2_OK);
        s2_buffer pixels{};
        if (s2_texture_decode_rgba8(texture.texture, 0, &pixels, &error) == S2_OK) {
            any_texture_decoded = true;
            s2_buffer_free(&pixels);
        }
    }
    CHECK(any_texture_decoded);
}
