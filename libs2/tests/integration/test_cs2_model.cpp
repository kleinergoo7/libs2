// Model decoding against the real CS2 AK-47. Skipped when CS2 is absent.
#include <doctest.h>
#include <libs2/s2_model.h>
#include <libs2/s2_resource.h>
#include <libs2/s2_vpk.h>

#include <cmath>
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

struct VpkHandle {
    s2_vpk* vpk = nullptr;
    ~VpkHandle() { s2_vpk_close(vpk); }
};

struct ResourceHandle {
    s2_resource* resource = nullptr;
    ~ResourceHandle() { s2_resource_release(resource); }
};

struct ModelHandle {
    s2_model* model = nullptr;
    ~ModelHandle() { s2_model_free(model); }
};

} // namespace

TEST_CASE("CS2 AK-47 model decodes into meshes")
{
    const std::filesystem::path pak = cs2_root() / "game/csgo/pak01_dir.vpk";
    if (!std::filesystem::exists(pak)) {
        MESSAGE("CS2 not installed, skipping");
        return;
    }

    VpkHandle vpk;
    s2_error error{};
    REQUIRE(s2_vpk_open(pak.c_str(), &vpk.vpk, &error) == S2_OK);

    const char* path = "weapons/models/ak47/weapon_rif_ak47.vmdl_c";
    s2_vpk_entry_info info{};
    if (s2_vpk_find_entry(vpk.vpk, path, &info, &error) != S2_OK) {
        MESSAGE("asset not present in this CS2 build, skipping");
        return;
    }

    s2_buffer file{};
    REQUIRE(s2_vpk_read_file(vpk.vpk, path, &file, &error) == S2_OK);

    ResourceHandle resource;
    REQUIRE(s2_resource_from_memory(file.data, file.size, path, &resource.resource, &error) == S2_OK);
    s2_buffer_free(&file);

    ModelHandle model;
    REQUIRE(s2_model_from_resource(resource.resource, &model.model, &error) == S2_OK);
    // The resource is retained by the model; releasing our handle must be safe.
    s2_resource_release(resource.resource);
    resource.resource = nullptr;

    const size_t mesh_count = s2_model_mesh_count(model.model);
    MESSAGE("AK-47 has " << mesh_count << " draw-call meshes");
    REQUIRE(mesh_count > 0);

    size_t total_vertices = 0;
    size_t total_indices = 0;
    for (size_t i = 0; i < mesh_count; ++i) {
        s2_mesh_view mesh{};
        REQUIRE(s2_model_mesh_at(model.model, i, &mesh, &error) == S2_OK);
        CHECK(mesh.vertex_count > 0);
        CHECK(mesh.index_count > 0);
        CHECK(mesh.index_count % 3 == 0);
        CHECK(mesh.positions != nullptr);
        CHECK(mesh.material_path != nullptr);

        for (size_t v = 0; v < mesh.vertex_count; ++v) {
            CHECK(std::isfinite(mesh.positions[v * 3 + 0]));
            CHECK(std::isfinite(mesh.positions[v * 3 + 1]));
            CHECK(std::isfinite(mesh.positions[v * 3 + 2]));
        }
        for (size_t k = 0; k < mesh.index_count; ++k) {
            REQUIRE(mesh.indices[k] < mesh.vertex_count);
        }
        CHECK(mesh.bounds_min[0] <= mesh.bounds_max[0]);
        CHECK(mesh.bounds_min[1] <= mesh.bounds_max[1]);
        CHECK(mesh.bounds_min[2] <= mesh.bounds_max[2]);

        const std::string material = mesh.material_path != nullptr ? mesh.material_path : "";
        CHECK(!material.empty());
        MESSAGE("mesh " << i << ": " << mesh.vertex_count << " vertices, " << mesh.index_count
                        << " indices, material " << material);
        total_vertices += mesh.vertex_count;
        total_indices += mesh.index_count;

        // A second request must return the cached result unchanged.
        s2_mesh_view again{};
        REQUIRE(s2_model_mesh_at(model.model, i, &again, &error) == S2_OK);
        CHECK(again.positions == mesh.positions);
        CHECK(again.index_count == mesh.index_count);
    }
    CHECK(total_vertices > 0);
    CHECK(total_indices > 0);
}
