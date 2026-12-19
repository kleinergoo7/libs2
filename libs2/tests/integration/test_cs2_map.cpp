// Map loading against the real de_dust2. Skipped without CS2.
#include <doctest.h>
#include <libs2/s2_asset_source.h>
#include <libs2/s2_map.h>

#include <cmath>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <vector>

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

struct MapHandle {
    s2_map* map = nullptr;
    ~MapHandle() { s2_map_free(map); }
};

} // namespace

TEST_CASE("de_dust2 loads instances, meshes and entities")
{
    const std::filesystem::path pak = cs2_root() / "game/csgo/maps/de_dust2.vpk";
    if (!std::filesystem::exists(pak)) {
        MESSAGE("CS2 not installed, skipping");
        return;
    }

    SourceHandle source;
    s2_error error{};
    REQUIRE(s2_asset_source_open_vpk(pak.c_str(), &source.source, &error) == S2_OK);

    MapHandle map;
    REQUIRE(s2_map_open(source.source, "maps/de_dust2/world.vwrld", &map.map, &error) == S2_OK);

    const size_t instances = s2_map_instance_count(map.map);
    MESSAGE("dust2 instances: " << instances);
    CHECK(instances > 0);

    const size_t entities = s2_map_entity_count(map.map);
    MESSAGE("dust2 entities: " << entities);
    CHECK(entities >= 400);

    float bounds_min[3] = {};
    float bounds_max[3] = {};
    REQUIRE(s2_map_bounds(map.map, bounds_min, bounds_max, &error) == S2_OK);
    CHECK(bounds_min[0] == doctest::Approx(-4736.0f).epsilon(0.01));
    CHECK(bounds_min[1] == doctest::Approx(-2496.0f).epsilon(0.01));
    CHECK(bounds_max[0] == doctest::Approx(3584.0f).epsilon(0.01));
    CHECK(bounds_max[1] == doctest::Approx(4608.0f).epsilon(0.01));

    size_t total_connections = 0;
    bool connection_fields_ok = true;
    bool worldspawn_found = false;
    for (size_t i = 0; i < entities; ++i) {
        s2_entity_view entity{};
        REQUIRE(s2_map_entity_at(map.map, i, &entity, &error) == S2_OK);
        REQUIRE(entity.classname != nullptr);
        if (std::string(entity.classname) == "worldspawn") {
            worldspawn_found = true;
        }
        for (int c = 0; c < 3; ++c) {
            CHECK(std::isfinite(entity.origin[c]));
        }
        for (size_t k = 0; k < entity.connection_count; ++k) {
            s2_entity_connection_view connection{};
            REQUIRE(s2_map_entity_connection_at(map.map, i, k, &connection, &error) == S2_OK);
            connection_fields_ok = connection_fields_ok && connection.output_name != nullptr &&
                                   connection.target_name != nullptr && connection.input_name != nullptr;
            ++total_connections;
        }
    }
    CHECK(worldspawn_found);
    MESSAGE("dust2 entity connections: " << total_connections);
    CHECK(total_connections > 0);
    CHECK(connection_fields_ok);

    const size_t meshes = s2_map_mesh_count(map.map);
    MESSAGE("dust2 draw-call meshes: " << meshes);
    CHECK(meshes > 0);

    s2_mesh_view mesh{};
    uint32_t instance_index = 0;
    REQUIRE(s2_map_mesh_at(map.map, 0, &mesh, &instance_index, &error) == S2_OK);
    CHECK(mesh.vertex_count > 0);
    CHECK(mesh.index_count > 0);
    REQUIRE(mesh.positions != nullptr);
    for (size_t v = 0; v < mesh.vertex_count; ++v) {
        CHECK(std::isfinite(mesh.positions[v * 3 + 0]));
        CHECK(std::isfinite(mesh.positions[v * 3 + 1]));
        CHECK(std::isfinite(mesh.positions[v * 3 + 2]));
    }
}
