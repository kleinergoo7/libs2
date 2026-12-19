// Synthetic morph tests: hand-built MRPH block + atlas texture.
#include <doctest.h>
#include <libs2/s2_asset_source.h>
#include <libs2/s2_model.h>
#include <libs2/s2_morph.h>
#include <libs2/s2_resource.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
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

// Minimal RGBA8888 VTex resource (DATA block + streaming tail).
std::vector<uint8_t> make_atlas_texture()
{
    std::vector<uint8_t> data;
    append_u16(data, 1);
    append_u16(data, 0);
    for (int i = 0; i < 4; ++i) {
        append_u32(data, 0);
    }
    append_u16(data, 2);
    append_u16(data, 2);
    append_u16(data, 1);
    data.push_back(4); // RGBA8888
    data.push_back(1); // mips
    append_u32(data, 0);
    append_u32(data, 8);
    append_u32(data, 0);
    const std::vector<uint8_t> tail = {
        255, 255, 0, 255, // pixel 0: red+green
        0,   0,   0, 255,
        0,   0,   0, 255,
        0,   0,   0, 255,
    };
    return make_resource({{S2_BLOCK_DATA, data}, {S2_BLOCK_RED2, {}}}).empty()
               ? std::vector<uint8_t>{}
               : [&] {
                     std::vector<uint8_t> bytes = make_resource({{S2_BLOCK_DATA, data}});
                     bytes.insert(bytes.end(), tail.begin(), tail.end());
                     const uint32_t total_declared = static_cast<uint32_t>(bytes.size());
                     std::memcpy(bytes.data(), &total_declared, 4);
                     return bytes;
                 }();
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

const char* kMrph = R"KV3({
    m_nWidth = 2
    m_nHeight = 2
    m_bundleTypes = ["MORPH_BUNDLE_TYPE_POSITION_SPEED", "MORPH_BUNDLE_TYPE_NORMAL_WRINKLE"]
    m_pTextureAtlas = "textures/atlas.vtex"
    m_FlexControllers = [
        { m_szName = "ctl_a" m_szType = "default" min = 0 max = 1 },
        { m_szName = "ctl_b" m_szType = "default" min = 0 max = 1 }
    ]
    m_FlexRules = [
        {
            m_nFlex = 0
            m_FlexOps = [
                { m_OpCode = "FLEX_OP_FETCH1" m_Data = 0 },
                { m_OpCode = "FLEX_OP_FETCH1" m_Data = 1 },
                { m_OpCode = "FLEX_OP_ADD" m_Data = 0 }
            ]
        },
        {
            m_nFlex = 1
            m_FlexOps = [
                { m_OpCode = "FLEX_OP_FETCH2" m_Data = 0 },
                { m_OpCode = "FLEX_OP_CONST" m_Data = 1056964608 },
                { m_OpCode = "FLEX_OP_MUL" m_Data = 0 }
            ]
        }
    ]
    m_morphDatas = [
        {
            m_name = "smile"
            m_morphRectDatas = [
                {
                    m_nXLeftDst = 0
                    m_nYTopDst = 0
                    m_flUWidthSrc = 0.5
                    m_flVHeightSrc = 0.5
                    m_bundleDatas = [
                        { m_flULeftSrc = 0 m_flVTopSrc = 0 m_ranges = [10, 0, 0, 0] m_offsets = [0, 0, 0, 0] },
                        { m_flULeftSrc = 0 m_flVTopSrc = 0 m_ranges = [0, 10, 0, 0] m_offsets = [0, 0, 0, 0] }
                    ]
                }
            ]
        },
        { m_name = "frown" m_morphRectDatas = [] }
    ]
})KV3";

const char* kCtrl = R"KV3({
    embedded_meshes = [
        {
            m_Name = "synthetic"
            m_nDataBlock = 3
            m_vertexBuffers = [
                {
                    m_nBlockIndex = 1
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
                    m_nBlockIndex = 2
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

const char* kMdat = R"KV3({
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

void write_file(const std::filesystem::path& path, const std::vector<uint8_t>& bytes)
{
    std::filesystem::create_directories(path.parent_path());
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    stream.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

struct ResourceHandle {
    s2_resource* resource = nullptr;
    ~ResourceHandle() { s2_resource_release(resource); }
};

struct ModelHandle {
    s2_model* model = nullptr;
    ~ModelHandle() { s2_model_free(model); }
};

struct MorphHandle {
    s2_morph_set* morphs = nullptr;
    ~MorphHandle() { s2_morph_free(morphs); }
};

struct SourceHandle {
    s2_asset_source* source = nullptr;
    ~SourceHandle() { s2_asset_source_free(source); }
};

} // namespace

TEST_CASE("synthetic morph set decodes atlas deltas and evaluates rules")
{
    const std::filesystem::path root = std::filesystem::temp_directory_path() / "libs2_morph_test";
    std::filesystem::remove_all(root);
    write_file(root / "textures/atlas.vtex_c", make_atlas_texture());

    const std::vector<uint8_t> model_bytes = make_resource({
        {S2_BLOCK_MRPH, text_bytes(kMrph)},
        {S2_BLOCK_MVTX, make_vertices()},
        {S2_BLOCK_MIDX, make_indices()},
        {S2_BLOCK_MDAT, text_bytes(kMdat)},
        {S2_BLOCK_CTRL, text_bytes(kCtrl)},
        {S2_BLOCK_DATA, text_bytes("{}")},
    });

    ResourceHandle resource;
    s2_error error{};
    REQUIRE(s2_resource_from_memory(model_bytes.data(), model_bytes.size(), nullptr, &resource.resource,
                                    &error) == S2_OK);
    ModelHandle model;
    REQUIRE(s2_model_from_resource(resource.resource, &model.model, &error) == S2_OK);

    SourceHandle source;
    REQUIRE(s2_asset_source_open_directory(root.c_str(), &source.source, &error) == S2_OK);

    MorphHandle morphs;
    REQUIRE(s2_morph_from_model(model.model, source.source, &morphs.morphs, &error) == S2_OK);
    CHECK(s2_morph_has_atlas(morphs.morphs));

    REQUIRE(s2_morph_controller_count(morphs.morphs) == 2);
    s2_flex_controller_view controller{};
    REQUIRE(s2_morph_controller_at(morphs.morphs, 0, &controller, &error) == S2_OK);
    REQUIRE(controller.name != nullptr);
    CHECK(std::string(controller.name) == "ctl_a");
    CHECK(controller.max_value == doctest::Approx(1.0f));

    REQUIRE(s2_morph_count(morphs.morphs) == 2);
    const char* morph_name = nullptr;
    REQUIRE(s2_morph_name_at(morphs.morphs, 0, &morph_name, &error) == S2_OK);
    REQUIRE(morph_name != nullptr);
    CHECK(std::string(morph_name) == "smile");

    float delta[4] = {};
    REQUIRE(s2_morph_flex_delta(morphs.morphs, 0, 0, S2_MORPH_POSITION_SPEED, delta, &error) == S2_OK);
    CHECK(delta[0] == doctest::Approx(10.0f));
    CHECK(delta[1] == doctest::Approx(0.0f));

    REQUIRE(s2_morph_flex_delta(morphs.morphs, 0, 0, S2_MORPH_NORMAL_WRINKLE, delta, &error) == S2_OK);
    CHECK(delta[0] == doctest::Approx(0.0f));
    CHECK(delta[1] == doctest::Approx(10.0f));

    // Vertex 1 is outside the single covered rect.
    REQUIRE(s2_morph_flex_delta(morphs.morphs, 0, 1, S2_MORPH_POSITION_SPEED, delta, &error) == S2_OK);
    CHECK(delta[0] == doctest::Approx(0.0f));

    // Rules: morph0 = a + b; morph1 = morph0 * 0.5 (Fetch2 + Const + Mul).
    const float values[] = {0.25f, 0.5f};
    float weights[2] = {};
    REQUIRE(s2_morph_evaluate_rules(morphs.morphs, values, 2, weights, 2, &error) == S2_OK);
    CHECK(weights[0] == doctest::Approx(0.75f));
    CHECK(weights[1] == doctest::Approx(0.375f));

    std::filesystem::remove_all(root);
}
