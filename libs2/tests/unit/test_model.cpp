// Synthetic model tests: a hand-built compiled resource with one embedded
// mesh. These run without a CS2 installation, unlike the integration tests.
#include <doctest.h>
#include <libs2/s2_model.h>
#include <libs2/s2_resource.h>

#include <array>
#include <cmath>
#include <cstring>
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

// Builds a compiled resource from (block type, payload) pairs.
std::vector<uint8_t> make_resource(const std::vector<std::pair<uint32_t, std::vector<uint8_t>>>& blocks)
{
    const uint32_t directory_start = 16;
    const uint32_t data_start = directory_start + static_cast<uint32_t>(blocks.size()) * 12;

    std::vector<uint8_t> out;
    append_u32(out, 0); // declared size, patched below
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

// One quad: positions (0..1), uv == position.xy, raw joints, weights.
// Stride is 28 bytes: pos(12) uv(8) joints(4) weights(4).
std::vector<uint8_t> make_vertices()
{
    struct Vertex {
        float pos_uv[5];
        uint8_t joints[4];
        uint8_t weights[4];
    };
    const Vertex verts[] = {
        {{0, 0, 0, 0, 0}, {0, 1, 2, 0}, {255, 0, 0, 0}},
        {{1, 0, 0, 1, 0}, {1, 0, 0, 0}, {128, 128, 0, 0}},
        {{1, 1, 0, 1, 1}, {2, 2, 0, 0}, {255, 0, 0, 0}},
        {{0, 1, 0, 0, 1}, {0, 0, 0, 0}, {255, 0, 0, 0}},
    };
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

const char* kCtrlTemplate = R"KV3({
    embedded_meshes = [
        {
            m_Name = "synthetic"
            m_nDataBlock = 2
            m_vertexBuffers = [
                {
                    m_nBlockIndex = %d
                    m_nElementCount = 4
                    m_nElementSizeInBytes = 28
                    m_bMeshoptCompressed = false
                    m_bCompressedZSTD = false
                    m_inputLayoutFields = [
                        { m_pSemanticName = "POSITION" m_nSemanticIndex = 0 m_Format = 6 m_nOffset = 0 },
                        { m_pSemanticName = "TEXCOORD" m_nSemanticIndex = 0 m_Format = 16 m_nOffset = 12 },
                        { m_pSemanticName = "BLENDINDICES" m_nSemanticIndex = 0 m_Format = 30 m_nOffset = 20 },
                        { m_pSemanticName = "BLENDWEIGHT" m_nSemanticIndex = 0 m_Format = 28 m_nOffset = 24 }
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

const char* kMdatTemplate = R"KV3({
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
                    m_nPrimitiveType = %d
                }
            ]
        }
    ]
})KV3";

const char* kData = R"KV3({
    m_refMeshes = ["", "models/ref_mesh.vmesh"]
    m_refLODGroupMasks = [1, 2]
    m_lodGroupSwitchDistances = [0, 100]
    m_refMeshGroupMasks = [1]
    m_meshGroups = ["body_@a", "body_@b"]
    m_nDefaultMeshGroupMask = 1
    m_remappingTableStarts = [0]
    m_remappingTable = [2, 0, 1]
    m_modelSkeleton = {
        m_boneName = ["root", "mid", "leaf"]
        m_nParent = [-1, 0, 1]
        m_bonePosParent = [[0, 0, 0], [1, 0, 0], [0, 1, 0]]
        m_boneRotParent = [[0, 0, 0, 1], [0, 0, 0, 1], [0, 0, 0, 1]]
        m_boneScaleParent = [1, 1, 1]
    }
})KV3";

std::string format_text(const char* templ, int value)
{
    char buffer[4096];
    std::snprintf(buffer, sizeof(buffer), templ, value);
    return buffer;
}

struct ResourceHandle {
    s2_resource* resource = nullptr;
    ~ResourceHandle() { s2_resource_release(resource); }
};

struct ModelHandle {
    s2_model* model = nullptr;
    ~ModelHandle() { s2_model_free(model); }
};

// Builds a synthetic model resource. vertex_block overrides the vertex
// payload (for truncation tests).
std::vector<uint8_t> make_model_resource(int vertex_block_index, int primitive_type,
                                         const std::vector<uint8_t>* vertex_override = nullptr,
                                         const char* data_text = nullptr)
{
    const std::string ctrl = format_text(kCtrlTemplate, vertex_block_index);
    const std::string mdat = format_text(kMdatTemplate, primitive_type);
    std::vector<uint8_t> vertices = vertex_override != nullptr ? *vertex_override : make_vertices();
    return make_resource({
        {S2_BLOCK_MVTX, std::move(vertices)},
        {S2_BLOCK_MIDX, make_indices()},
        {S2_BLOCK_MDAT, text_bytes(mdat.c_str())},
        {S2_BLOCK_CTRL, text_bytes(ctrl.c_str())},
        {S2_BLOCK_DATA, text_bytes(data_text != nullptr ? data_text : kData)},
    });
}

} // namespace

TEST_CASE("model rejects invalid arguments")
{
    s2_error error{};
    s2_model* model = nullptr;
    CHECK(s2_model_from_resource(nullptr, &model, &error) == S2_ERR_INVALID_ARGUMENT);
    CHECK(model == nullptr);
    CHECK(s2_model_mesh_count(nullptr) == 0);
}

TEST_CASE("synthetic model decodes one quad mesh")
{
    const std::vector<uint8_t> bytes = make_model_resource(0, 5);
    ResourceHandle resource;
    s2_error error{};
    REQUIRE(s2_resource_from_memory(bytes.data(), bytes.size(), "synthetic.vmdl_c", &resource.resource,
                                    &error) == S2_OK);

    ModelHandle model;
    REQUIRE(s2_model_from_resource(resource.resource, &model.model, &error) == S2_OK);
    REQUIRE(s2_model_mesh_count(model.model) == 1);

    s2_mesh_view mesh{};
    REQUIRE(s2_model_mesh_at(model.model, 0, &mesh, &error) == S2_OK);
    CHECK(mesh.vertex_count == 4);
    CHECK(mesh.index_count == 6);
    REQUIRE(mesh.positions != nullptr);
    REQUIRE(mesh.uvs != nullptr);
    CHECK(mesh.normals == nullptr);
    CHECK(std::string(mesh.material_path) == "materials/synthetic.vmat");

    const float expected_positions[][3] = {{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}};
    for (size_t v = 0; v < 4; ++v) {
        for (int c = 0; c < 3; ++c) {
            CHECK(mesh.positions[v * 3 + c] == doctest::Approx(expected_positions[v][c]));
        }
        CHECK(mesh.uvs[v * 2 + 0] == doctest::Approx(expected_positions[v][0]));
        CHECK(mesh.uvs[v * 2 + 1] == doctest::Approx(expected_positions[v][1]));
    }

    const uint32_t expected_indices[] = {0, 1, 2, 0, 2, 3};
    for (size_t i = 0; i < 6; ++i) {
        CHECK(mesh.indices[i] == expected_indices[i]);
    }

    CHECK(mesh.bounds_min[0] == doctest::Approx(0.0f));
    CHECK(mesh.bounds_min[1] == doctest::Approx(0.0f));
    CHECK(mesh.bounds_max[0] == doctest::Approx(1.0f));
    CHECK(mesh.bounds_max[1] == doctest::Approx(1.0f));
    CHECK(mesh.bounds_max[2] == doctest::Approx(0.0f));
    CHECK(mesh.mesh_index == 0);
    CHECK(mesh.lod_mask == 1);
    CHECK(mesh.mesh_group_mask == 1);

    // Blend data: raw joints [0,1,2,0] remap through [2,0,1] to [2,0,1,2].
    REQUIRE(mesh.blend_count == 4);
    REQUIRE(mesh.blend_indices != nullptr);
    REQUIRE(mesh.blend_weights != nullptr);
    CHECK(mesh.blend_indices[0] == 2);
    CHECK(mesh.blend_indices[1] == 0);
    CHECK(mesh.blend_indices[2] == 1);
    CHECK(mesh.blend_indices[3] == 2);
    CHECK(mesh.blend_weights[0] == doctest::Approx(1.0f));
    CHECK(mesh.blend_weights[4] == doctest::Approx(128.0f / 255.0f));

    SUBCASE("LOD levels, switch distances and selection")
    {
        CHECK(s2_model_lod_level_count(model.model) == 2);
        float distance = 0.0f;
        REQUIRE(s2_model_lod_switch_distance(model.model, 1, &distance, &error) == S2_OK);
        CHECK(distance == doctest::Approx(100.0f));
        CHECK(s2_model_lod_switch_distance(model.model, 5, &distance, &error) == S2_ERR_BOUNDS);

        CHECK(s2_model_select_lod(model.model, 50.0f) == 0);
        CHECK(s2_model_select_lod(model.model, 150.0f) == 1);

        CHECK(s2_model_mesh_count_for_lod(model.model, 0) == 1);
        CHECK(s2_model_mesh_count_for_lod(model.model, 1) == 0);
        CHECK(s2_model_mesh_lod_mask(model.model, 0) == 1);
        CHECK(s2_model_mesh_lod_mask(model.model, 1) == 2);
        CHECK(s2_model_mesh_in_lod(model.model, 0, 0));
        CHECK(!s2_model_mesh_in_lod(model.model, 0, 1));
        CHECK(s2_model_mesh_in_lod(model.model, 7, 3)); // no entry: everywhere
    }

    SUBCASE("mesh groups and referenced meshes")
    {
        CHECK(s2_model_default_mesh_group_mask(model.model) == 1);
        CHECK(s2_model_mesh_group_count(model.model) == 2);
        const char* group_name = nullptr;
        REQUIRE(s2_model_mesh_group_name_at(model.model, 1, &group_name, &error) == S2_OK);
        REQUIRE(group_name != nullptr);
        CHECK(std::string(group_name) == "body_@b");
        CHECK(s2_model_mesh_group_name_at(model.model, 9, &group_name, &error) == S2_ERR_BOUNDS);

        CHECK(s2_model_reference_mesh_count(model.model) == 1);
        int32_t ref_index = -1;
        uint64_t ref_mask = 0;
        const char* ref_name = nullptr;
        REQUIRE(s2_model_reference_mesh_at(model.model, 0, &ref_index, &ref_mask, &ref_name, &error) ==
                S2_OK);
        CHECK(ref_index == 1);
        CHECK(ref_mask == 2);
        REQUIRE(ref_name != nullptr);
        CHECK(std::string(ref_name) == "models/ref_mesh.vmesh");
        CHECK(s2_model_reference_mesh_at(model.model, 4, &ref_index, &ref_mask, &ref_name, &error) ==
              S2_ERR_BOUNDS);
    }

    SUBCASE("skeleton composes the bind pose")
    {
        REQUIRE(s2_model_bone_count(model.model) == 3);
        s2_bone_view bone{};
        REQUIRE(s2_model_bone_at(model.model, 0, &bone, &error) == S2_OK);
        REQUIRE(bone.name != nullptr);
        CHECK(std::string(bone.name) == "root");
        CHECK(bone.parent_index == -1);

        REQUIRE(s2_model_bone_at(model.model, 2, &bone, &error) == S2_OK);
        CHECK(std::string(bone.name) == "leaf");
        CHECK(bone.parent_index == 1);
        // Leaf world position is (1,1,0); inverse bind translation negates it.
        CHECK(bone.inverse_bind_pose[12] == doctest::Approx(-1.0f));
        CHECK(bone.inverse_bind_pose[13] == doctest::Approx(-1.0f));
        CHECK(bone.inverse_bind_pose[14] == doctest::Approx(0.0f));
        CHECK(bone.inverse_bind_pose[0] == doctest::Approx(1.0f));
        CHECK(bone.inverse_bind_pose[5] == doctest::Approx(1.0f));

        CHECK(s2_model_bone_at(model.model, 9, &bone, &error) == S2_ERR_BOUNDS);
    }

    SUBCASE("second access returns the cached mesh")
    {
        s2_mesh_view again{};
        REQUIRE(s2_model_mesh_at(model.model, 0, &again, &error) == S2_OK);
        CHECK(again.positions == mesh.positions);
        CHECK(again.indices == mesh.indices);
    }

    SUBCASE("out of range mesh index")
    {
        s2_mesh_view out_of_range{};
        CHECK(s2_model_mesh_at(model.model, 7, &out_of_range, &error) == S2_ERR_BOUNDS);
    }
}

TEST_CASE("synthetic skeleton composes rotation and non-uniform scale")
{
    // Child bone: 90 degrees about Z, scale (2,3,4), parent at origin.
    // World = T(1,0,0) * Rz90 * S(2,3,4); the inverse bind pose must undo
    // columns scaled per-axis. Row-scaling bugs change inv[1]/inv[4].
    const char* data = R"KV3({
        m_modelSkeleton = {
            m_boneName = ["root", "child"]
            m_nParent = [-1, 0]
            m_bonePosParent = [[0, 0, 0], [1, 0, 0]]
            m_boneRotParent = [[0, 0, 0, 1], [0, 0, 0.70710678, 0.70710678]]
            m_boneScaleParent = [1, 1]
        }
        m_remappingTableStarts = [0]
        m_remappingTable = [0, 1, 1, 1]
    })KV3";
    const char* scaled_data = R"KV3({
        m_modelSkeleton = {
            m_boneName = ["root", "child"]
            m_nParent = [-1, 0]
            m_bonePosParent = [[0, 0, 0], [1, 0, 0]]
            m_boneRotParent = [[0, 0, 0, 1], [0, 0, 0.70710678, 0.70710678]]
            m_boneScaleParent = [[1, 1, 1], [2, 3, 4]]
        }
    })KV3";

    const auto load_bones = [&](const char* text) {
        ResourceHandle resource;
        s2_error error{};
        const std::vector<uint8_t> bytes = make_model_resource(0, 5, nullptr, text);
        REQUIRE(s2_resource_from_memory(bytes.data(), bytes.size(), nullptr, &resource.resource,
                                        &error) == S2_OK);
        ModelHandle model;
        REQUIRE(s2_model_from_resource(resource.resource, &model.model, &error) == S2_OK);
        REQUIRE(s2_model_bone_count(model.model) == 2);
        s2_bone_view bone{};
        REQUIRE(s2_model_bone_at(model.model, 1, &bone, &error) == S2_OK);
        return std::array<float, 16>{bone.inverse_bind_pose[0], bone.inverse_bind_pose[1], bone.inverse_bind_pose[2], bone.inverse_bind_pose[3],
                                     bone.inverse_bind_pose[4], bone.inverse_bind_pose[5], bone.inverse_bind_pose[6], bone.inverse_bind_pose[7],
                                     bone.inverse_bind_pose[8], bone.inverse_bind_pose[9], bone.inverse_bind_pose[10], bone.inverse_bind_pose[11],
                                     bone.inverse_bind_pose[12], bone.inverse_bind_pose[13], bone.inverse_bind_pose[14], bone.inverse_bind_pose[15]};
    };

    SUBCASE("uniform scale")
    {
        const std::array<float, 16> inv = load_bones(data);
        // Rz90 inverse = Rz-90; translation (1,0,0) -> (0,1,0) after inverse rotation.
        CHECK(inv[1] == doctest::Approx(-1.0f));
        CHECK(inv[4] == doctest::Approx(1.0f));
        CHECK(inv[13] == doctest::Approx(1.0f));
    }

    SUBCASE("non-uniform scale")
    {
        const std::array<float, 16> inv = load_bones(scaled_data);
        // A^-1 rows: [0, 1/2, 0], [-1/3, 0, 0], [0, 0, 1/4]; flat column-major:
        CHECK(inv[1] == doctest::Approx(-1.0f / 3.0f)); // col0,row1
        CHECK(inv[4] == doctest::Approx(0.5f));          // col1,row0
        CHECK(inv[10] == doctest::Approx(0.25f));        // col2,row2
        CHECK(inv[13] == doctest::Approx(1.0f / 3.0f));  // inv translation y
        CHECK(inv[12] == doctest::Approx(0.0f));
    }

    SUBCASE("cyclic parents are rejected")
    {
        const char* cyclic = R"KV3({
            m_modelSkeleton = {
                m_boneName = ["a", "b"]
                m_nParent = [1, 0]
                m_bonePosParent = [[0, 0, 0], [0, 0, 0]]
                m_boneRotParent = [[0, 0, 0, 1], [0, 0, 0, 1]]
                m_boneScaleParent = [1, 1]
            }
        })KV3";
        ResourceHandle resource;
        s2_error error{};
        const std::vector<uint8_t> bytes = make_model_resource(0, 5, nullptr, cyclic);
        REQUIRE(s2_resource_from_memory(bytes.data(), bytes.size(), nullptr, &resource.resource,
                                        &error) == S2_OK);
        ModelHandle model;
        CHECK(s2_model_from_resource(resource.resource, &model.model, &error) == S2_ERR_PARSE);
    }
}

TEST_CASE("synthetic model rejects malformed descriptions")
{
    s2_error error{};

    SUBCASE("missing CTRL block")
    {
        const std::vector<uint8_t> bytes = make_resource({
            {S2_BLOCK_MVTX, make_vertices()},
            {S2_BLOCK_MIDX, make_indices()},
            {S2_BLOCK_MDAT, text_bytes(format_text(kMdatTemplate, 5).c_str())},
        });
        ResourceHandle resource;
        REQUIRE(s2_resource_from_memory(bytes.data(), bytes.size(), nullptr, &resource.resource,
                                        &error) == S2_OK);
        ModelHandle model;
        CHECK(s2_model_from_resource(resource.resource, &model.model, &error) == S2_ERR_PARSE);
    }

    SUBCASE("non-triangle draw calls are excluded")
    {
        const std::vector<uint8_t> bytes = make_model_resource(0, 0);
        ResourceHandle resource;
        REQUIRE(s2_resource_from_memory(bytes.data(), bytes.size(), nullptr, &resource.resource,
                                        &error) == S2_OK);
        ModelHandle model;
        REQUIRE(s2_model_from_resource(resource.resource, &model.model, &error) == S2_OK);
        CHECK(s2_model_mesh_count(model.model) == 0);
    }

    SUBCASE("vertex block index out of range")
    {
        const std::vector<uint8_t> bytes = make_model_resource(9, 5);
        ResourceHandle resource;
        REQUIRE(s2_resource_from_memory(bytes.data(), bytes.size(), nullptr, &resource.resource,
                                        &error) == S2_OK);
        ModelHandle model;
        REQUIRE(s2_model_from_resource(resource.resource, &model.model, &error) == S2_OK);
        s2_mesh_view mesh{};
        CHECK(s2_model_mesh_at(model.model, 0, &mesh, &error) == S2_ERR_BOUNDS);
    }

    SUBCASE("truncated vertex data")
    {
        std::vector<uint8_t> truncated = make_vertices();
        truncated.resize(40); // descriptor promises 4 * 28 bytes
        const std::vector<uint8_t> bytes = make_model_resource(0, 5, &truncated);
        ResourceHandle resource;
        REQUIRE(s2_resource_from_memory(bytes.data(), bytes.size(), nullptr, &resource.resource,
                                        &error) == S2_OK);
        ModelHandle model;
        REQUIRE(s2_model_from_resource(resource.resource, &model.model, &error) == S2_OK);
        s2_mesh_view mesh{};
        CHECK(s2_model_mesh_at(model.model, 0, &mesh, &error) == S2_ERR_PARSE);
    }
}
