// Synthetic map tests: a loose directory tree with hand-built world,
// world-node, entity and instance model resources.
#include <doctest.h>
#include <libs2/s2_asset_source.h>
#include <libs2/s2_map.h>
#include <libs2/s2_model.h>
#include <libs2/s2_resource.h>

#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace {

void append_u16(std::vector<uint8_t>& out, uint16_t v)
{
    out.push_back(static_cast<uint8_t>(v));
    out.push_back(static_cast<uint8_t>(v >> 8));
}

void append_u32(std::vector<uint8_t>& out, uint32_t v)
{
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<uint8_t>(v >> (8 * i)));
    }
}

void append_u64(std::vector<uint8_t>& out, uint64_t v)
{
    for (int i = 0; i < 8; ++i) {
        out.push_back(static_cast<uint8_t>(v >> (8 * i)));
    }
}

std::vector<uint8_t> make_resource(const std::vector<std::pair<uint32_t, std::vector<uint8_t>>>& blocks)
{
    const uint32_t directory_start = 16;
    const uint32_t data_start = directory_start + static_cast<uint32_t>(blocks.size()) * 12;
    std::vector<uint8_t> out;
    append_u32(out, 0);
    append_u16(out, 12);
    append_u16(out, 1);
    append_u32(out, 8);
    append_u32(out, static_cast<uint32_t>(blocks.size()));
    uint32_t offset = data_start;
    for (size_t i = 0; i < blocks.size(); ++i) {
        const uint32_t entry = directory_start + static_cast<uint32_t>(i) * 12;
        append_u32(out, blocks[i].first);
        append_u32(out, offset - (entry + 4));
        append_u32(out, static_cast<uint32_t>(blocks[i].second.size()));
        offset += static_cast<uint32_t>(blocks[i].second.size());
    }
    for (const auto& [type, payload] : blocks) {
        (void)type;
        out.insert(out.end(), payload.begin(), payload.end());
    }
    const uint32_t total = static_cast<uint32_t>(out.size());
    std::memcpy(out.data(), &total, 4);
    return out;
}

std::vector<uint8_t> text_bytes(const char* text)
{
    return std::vector<uint8_t>(text, text + std::strlen(text) + 1);
}

std::vector<uint8_t> make_rerl(const std::string& name)
{
    std::vector<uint8_t> rer;
    append_u32(rer, 8);
    append_u32(rer, 1);
    append_u64(rer, 0xABCDEF);
    append_u32(rer, 8);
    append_u32(rer, 0);
    rer.insert(rer.end(), name.begin(), name.end());
    rer.push_back(0);
    while (rer.size() % 4 != 0) {
        rer.push_back(0);
    }
    return rer;
}

std::vector<uint8_t> make_vertices()
{
    const float verts[][5] = {{0, 0, 0, 0, 0}, {1, 0, 0, 1, 0}, {1, 1, 0, 1, 1}, {0, 1, 0, 0, 1}};
    std::vector<uint8_t> data;
    const auto* bytes = reinterpret_cast<const uint8_t*>(verts);
    data.assign(bytes, bytes + sizeof(verts));
    return data;
}

std::vector<uint8_t> make_indices()
{
    std::vector<uint8_t> data;
    for (uint16_t index : {0, 1, 2, 0, 2, 3}) {
        append_u16(data, index);
    }
    return data;
}

const char* kModelCtrl = R"KV3({
    embedded_meshes = [
        {
            m_Name = "synthetic"
            m_nDataBlock = 2
            m_vertexBuffers = [
                {
                    m_nBlockIndex = 0
                    m_nElementCount = 4
                    m_nElementSizeInBytes = 20
                    m_bMeshoptCompressed = false
                    m_bCompressedZSTD = false
                    m_inputLayoutFields = [
                        { m_pSemanticName = "POSITION" m_nSemanticIndex = 0 m_Format = 6 m_nOffset = 0 },
                        { m_pSemanticName = "TEXCOORD" m_nSemanticIndex = 0 m_Format = 16 m_nOffset = 12 }
                    ]
                }
            ]
            m_indexBuffers = [
                {
                    m_nBlockIndex = 1
                    m_nElementCount = 6
                    m_nElementSizeInBytes = 2
                    m_bMeshoptCompressed = false
                    m_bCompressedZSTD = false
                    m_inputLayoutFields = []
                }
            ]
        }
    ]
})KV3";

const char* kModelMdat = R"KV3({
    m_sceneObjects = [
        {
            m_vMinBounds = [0, 0, 0]
            m_vMaxBounds = [1, 1, 0]
            m_drawCalls = [
                {
                    m_nVertexCount = 4
                    m_nIndexCount = 6
                    m_nBaseVertex = 0
                    m_nStartIndex = 0
                    m_indexBuffer = { m_hBuffer = 0 }
                    m_vertexBuffers = [ { m_hBuffer = 0 } ]
                    m_material = "materials/synthetic.vmat"
                    m_nPrimitiveType = 5
                }
            ]
        }
    ]
})KV3";

std::vector<uint8_t> make_rerl2(const std::string& first, const std::string& second)
{
    std::vector<uint8_t> rer;
    append_u32(rer, 8);
    append_u32(rer, 2);
    append_u64(rer, 0xABCDE);
    append_u32(rer, 24); // strings start at 40; field at 16
    append_u32(rer, 0);
    append_u64(rer, 0x12345);
    append_u32(rer, static_cast<uint32_t>(40 + first.size() + 1 - 32));
    append_u32(rer, 0);
    rer.insert(rer.end(), first.begin(), first.end());
    rer.push_back(0);
    rer.insert(rer.end(), second.begin(), second.end());
    rer.push_back(0);
    while (rer.size() % 4 != 0) {
        rer.push_back(0);
    }
    return rer;
}

void write_file(const std::filesystem::path& path, const std::vector<uint8_t>& bytes)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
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

void write_synthetic_map(const std::filesystem::path& root)
{

    const std::string world_kv = R"KV3({
        m_worldNodes = [
            {
                m_worldNodePrefix = "maps\\test\\nodes\\n0"
                m_vMinBounds = [0, 0, 0]
                m_vMaxBounds = [10, 10, 10]
            }
        ]
    })KV3";
    const std::string node_kv = R"KV3({
        m_sceneObjects = [
            {
                m_renderableModel = "maps/test/instance.vmdl"
                m_vTransform = [[1, 0, 0, 5], [0, 1, 0, 0], [0, 0, 1, 0]]
            },
            {
                m_renderableModel = "maps/test/missing.vmdl"
                m_vTransform = [[1, 0, 0, 0], [0, 1, 0, 0], [0, 0, 1, 0]]
            }
        ]
    })KV3";
    const std::string vents_kv = R"KV3({
        m_entityKeyValues = [
            {
                m_connections = []
                keyValues3Data = { values = { classname = "worldspawn" targetname = "testmap" origin = [0, 0, 0] angles = [0, 0, 0] } }
            },
            {
                m_connections = [
                    {
                        m_outputName = "OnPressed"
                        m_targetName = "door_1"
                        m_inputName = "Open"
                        m_overrideParam = "2"
                        m_flDelay = 0.5
                        m_nTimesToFire = 1
                        m_targetType = 3
                    }
                ]
                keyValues3Data = { values = { classname = "info_player_counterterrorist" origin = [1, 2, 3] angles = [0, 90, 0] } }
            }
        ]
    })KV3";

    write_file(root / "maps/test/world.vwrld_c",
               make_resource({
                   {S2_BLOCK_RERL,
                    make_rerl2("maps/test/entities/default_ents.vents",
                               "maps/test/entities/extra_ents.vents")},
                   {S2_BLOCK_DATA, text_bytes(world_kv.c_str())},
               }));
    write_file(root / "maps/test/entities/extra_ents.vents_c",
               make_resource({{S2_BLOCK_DATA,
                               text_bytes("{ m_entityKeyValues = [ { m_connections = [] "
                                          "keyValues3Data = { values = { classname = \"light\" "
                                          "origin = [4, 5, 6] angles = [0, 0, 0] } } } ] }")}}));
    write_file(root / "maps/test/nodes/n0.vwnod_c",
               make_resource({{S2_BLOCK_DATA, text_bytes(node_kv.c_str())}}));
    write_file(root / "maps/test/entities/default_ents.vents_c",
               make_resource({{S2_BLOCK_DATA, text_bytes(vents_kv.c_str())}}));
    write_file(root / "maps/test/instance.vmdl_c",
               make_resource({
                   {S2_BLOCK_MVTX, make_vertices()},
                   {S2_BLOCK_MIDX, make_indices()},
                   {S2_BLOCK_MDAT, text_bytes(kModelMdat)},
                   {S2_BLOCK_CTRL, text_bytes(kModelCtrl)},
               }));

}

TEST_CASE("synthetic map loads world nodes, instances and entities")
{
    const std::filesystem::path root = std::filesystem::temp_directory_path() / "libs2_map_test";
    std::filesystem::remove_all(root);
    write_synthetic_map(root);

    SourceHandle source;
    s2_error error{};
    REQUIRE(s2_asset_source_open_directory(root.c_str(), &source.source, &error) == S2_OK);

    MapHandle map;
    REQUIRE(s2_map_open(source.source, "maps/test/world.vwrld", &map.map, &error) == S2_OK);

    float bounds_min[3] = {};
    float bounds_max[3] = {};
    REQUIRE(s2_map_bounds(map.map, bounds_min, bounds_max, &error) == S2_OK);
    CHECK(bounds_min[0] == doctest::Approx(0.0f));
    CHECK(bounds_max[0] == doctest::Approx(10.0f));
    CHECK(bounds_max[2] == doctest::Approx(10.0f));

    REQUIRE(s2_map_instance_count(map.map) == 2);
    CHECK(s2_map_entity_lump_found(map.map));

    // The second instance's model does not exist: loading is reported
    // per-instance instead of failing the whole map.
    size_t instance_meshes = 99;
    REQUIRE(s2_map_instance_mesh_count(map.map, 0, &instance_meshes, &error) == S2_OK);
    CHECK(instance_meshes == 1);
    CHECK(s2_map_instance_mesh_count(map.map, 1, &instance_meshes, &error) == S2_ERR_NOT_FOUND);
    const char* model_path = nullptr;
    float transform[12] = {};
    REQUIRE(s2_map_instance_at(map.map, 0, &model_path, transform, &error) == S2_OK);
    REQUIRE(model_path != nullptr);
    CHECK(std::string(model_path) == "maps/test/instance.vmdl");
    CHECK(transform[3] == doctest::Approx(5.0f));
    CHECK(transform[0] == doctest::Approx(1.0f));

    REQUIRE(s2_map_mesh_count(map.map) == 1);
    s2_mesh_view mesh{};
    uint32_t instance_index = 99;
    REQUIRE(s2_map_mesh_at(map.map, 0, &mesh, &instance_index, &error) == S2_OK);
    CHECK(instance_index == 0);
    CHECK(mesh.vertex_count == 4);
    CHECK(mesh.positions != nullptr);
    CHECK(mesh.positions[0] == doctest::Approx(0.0f));

    REQUIRE(s2_map_entity_count(map.map) == 3);
    s2_entity_view entity{};
    REQUIRE(s2_map_entity_at(map.map, 0, &entity, &error) == S2_OK);
    REQUIRE(entity.classname != nullptr);
    CHECK(std::string(entity.classname) == "worldspawn");
    REQUIRE(entity.targetname != nullptr);
    CHECK(std::string(entity.targetname) == "testmap");
    CHECK(entity.connection_count == 0);

    REQUIRE(s2_map_entity_at(map.map, 1, &entity, &error) == S2_OK);
    CHECK(std::string(entity.classname) == "info_player_counterterrorist");
    CHECK(entity.origin[0] == doctest::Approx(1.0f));
    CHECK(entity.origin[1] == doctest::Approx(2.0f));
    CHECK(entity.origin[2] == doctest::Approx(3.0f));
    CHECK(entity.angles[1] == doctest::Approx(90.0f));
    CHECK(entity.connection_count == 1);
    CHECK(std::string(entity.targetname).empty());

    s2_entity_connection_view connection{};
    REQUIRE(s2_map_entity_connection_at(map.map, 1, 0, &connection, &error) == S2_OK);
    REQUIRE(connection.output_name != nullptr);
    CHECK(std::string(connection.output_name) == "OnPressed");
    REQUIRE(connection.target_name != nullptr);
    CHECK(std::string(connection.target_name) == "door_1");
    REQUIRE(connection.input_name != nullptr);
    CHECK(std::string(connection.input_name) == "Open");
    REQUIRE(connection.override_param != nullptr);
    CHECK(std::string(connection.override_param) == "2");
    CHECK(connection.delay == doctest::Approx(0.5f));
    CHECK(connection.times_to_fire == 1);
    CHECK(connection.target_type == 3);
    CHECK(s2_map_entity_connection_at(map.map, 1, 1, &connection, &error) == S2_ERR_BOUNDS);
    CHECK(s2_map_entity_connection_at(map.map, 0, 0, &connection, &error) == S2_ERR_BOUNDS);

    REQUIRE(s2_map_entity_at(map.map, 2, &entity, &error) == S2_OK);
    CHECK(std::string(entity.classname) == "light");
    CHECK(entity.origin[0] == doctest::Approx(4.0f));

    CHECK(s2_map_entity_at(map.map, 5, &entity, &error) == S2_ERR_BOUNDS);

    std::filesystem::remove_all(root);
}

TEST_CASE("empty synthetic world reports missing bounds")
{
    const std::filesystem::path root = std::filesystem::temp_directory_path() / "libs2_map_empty_test";
    std::filesystem::remove_all(root);
    write_file(root / "maps/empty/world.vwrld_c",
               make_resource({
                   {S2_BLOCK_RERL, make_rerl("maps/empty/entities/default_ents.vents")},
                   {S2_BLOCK_DATA, text_bytes("{ m_worldNodes = [] }")},
               }));
    write_file(root / "maps/empty/entities/default_ents.vents_c",
               make_resource({{S2_BLOCK_DATA, text_bytes("{ m_entityKeyValues = [] }")}}));

    SourceHandle source;
    s2_error error{};
    REQUIRE(s2_asset_source_open_directory(root.c_str(), &source.source, &error) == S2_OK);
    MapHandle map;
    REQUIRE(s2_map_open(source.source, "maps/empty/world.vwrld", &map.map, &error) == S2_OK);
    CHECK(s2_map_entity_lump_found(map.map));
    CHECK(s2_map_entity_count(map.map) == 0);
    CHECK(s2_map_instance_count(map.map) == 0);
    float bounds_min[3] = {};
    float bounds_max[3] = {};
    CHECK(s2_map_bounds(map.map, bounds_min, bounds_max, &error) == S2_ERR_NOT_FOUND);

    std::filesystem::remove_all(root);
}

TEST_CASE("synthetic map lazy loading is thread-safe")
{
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "libs2_map_concurrency_test";
    std::filesystem::remove_all(root);
    write_synthetic_map(root);

    SourceHandle source;
    s2_error error{};
    REQUIRE(s2_asset_source_open_directory(root.c_str(), &source.source, &error) == S2_OK);
    MapHandle map;
    REQUIRE(s2_map_open(source.source, "maps/test/world.vwrld", &map.map, &error) == S2_OK);

    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&] {
            for (int i = 0; i < 100; ++i) {
                s2_error local_error{};
                size_t count = 0;
                REQUIRE(s2_map_instance_mesh_count(map.map, 0, &count, &local_error) == S2_OK);
                CHECK(count == 1);
                CHECK(s2_map_instance_mesh_count(map.map, 1, &count, &local_error) == S2_ERR_NOT_FOUND);
                s2_mesh_view mesh{};
                uint32_t instance_index = 0;
                REQUIRE(s2_map_mesh_at(map.map, 0, &mesh, &instance_index, &local_error) == S2_OK);
                CHECK(instance_index == 0);
                CHECK(mesh.vertex_count == 4);
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }

    std::filesystem::remove_all(root);
}
