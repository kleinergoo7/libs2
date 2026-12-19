// Synthetic animation tests: hand-built ANIM/AGRP segment containers in
// text KV3. No CS2 installation required.
#include <doctest.h>
#include <libs2/s2_animation.h>
#include <libs2/s2_asset_source.h>
#include <filesystem>
#include <fstream>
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

void append_f32(std::vector<uint8_t>& out, float v)
{
    uint8_t bytes[4];
    std::memcpy(bytes, &v, 4);
    out.insert(out.end(), bytes, bytes + 4);
}

// Builds a compiled resource from (block type, payload) pairs.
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

std::vector<uint8_t> text_bytes(const std::string& text)
{
    std::vector<uint8_t> bytes(text.begin(), text.end());
    bytes.push_back(0);
    return bytes;
}

// Quad vertices: pos3 + uv2 (20 byte stride), indices 0,1,2,0,2,3.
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

const char* kCtrl = R"KV3({
    embedded_meshes = [
        {
            m_Name = "synthetic"
            m_nMeshIndex = 0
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
    embedded_animation = { group_data_block = 5 anim_data_block = 4 seqgroup_data_block = 7 }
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

const char* kData = R"KV3({
    m_modelSkeleton = {
        m_boneName = ["root", "child"]
        m_nParent = [-1, 0]
        m_bonePosParent = [[0, 0, 0], [1, 0, 0]]
        m_boneRotParent = [[0, 0, 0, 1], [0, 0, 0, 1]]
        m_boneScaleParent = [1, 1]
    }
})KV3";

const char* kDecodeKey = R"KV3({
    m_decodeKey = {
        m_userArray = []
        m_dataChannelArray = [
            {
                m_szChannelClass = "BoneChannel"
                m_szVariableName = "Position"
                m_szElementNameArray = ["child"]
                m_nElementIndexArray = [0]
            },
            {
                m_szChannelClass = "BoneChannel"
                m_szVariableName = "Scale"
                m_szElementNameArray = ["child"]
                m_nElementIndexArray = [0]
            },
            {
                m_szChannelClass = "MorphChannel"
                m_szVariableName = "data"
                m_szElementNameArray = ["ctl_a"]
                m_nElementIndexArray = [0]
            }
        ]
    }
})KV3";

// Segment container: u16 decoder index, u16 cardinality, u16 num elements,
// u16 total length, int16 element ids, payload.
std::vector<uint8_t> make_segment(uint16_t decoder_index, const std::vector<int16_t>& elements,
                                  const std::vector<uint8_t>& payload)
{
    std::vector<uint8_t> out;
    append_u16(out, decoder_index);
    append_u16(out, 1);
    append_u16(out, static_cast<uint16_t>(elements.size()));
    append_u16(out, static_cast<uint16_t>(8 + elements.size() * 2 + payload.size()));
    for (int16_t element : elements) {
        append_u16(out, static_cast<uint16_t>(element));
    }
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

std::string blob_literal(const std::vector<uint8_t>& bytes)
{
    std::string result = "#[";
    char hex[4];
    for (size_t i = 0; i < bytes.size(); ++i) {
        if (i > 0) {
            result += " ";
        }
        std::snprintf(hex, sizeof(hex), "%02x", bytes[i]);
        result += hex;
    }
    result += "]";
    return result;
}

std::string make_anim_text()
{
    std::vector<uint8_t> position_payload;
    for (float x : {1.0f, 2.0f, 3.0f}) {
        append_f32(position_payload, x);
        append_f32(position_payload, 0.0f);
        append_f32(position_payload, 0.0f);
    }
    std::vector<uint8_t> scale_payload;
    for (float s : {1.0f, 2.0f, 3.0f}) {
        append_f32(scale_payload, s);
    }
    std::vector<uint8_t> position2_payload;
    for (float x : {3.0f, 4.0f, 5.0f}) {
        append_f32(position2_payload, x);
        append_f32(position2_payload, 0.0f);
        append_f32(position2_payload, 0.0f);
    }
    std::vector<uint8_t> morph_payload;
    for (float v : {0.25f, 0.5f, 0.75f}) {
        append_f32(morph_payload, v);
    }
    const std::string position_container = blob_literal(make_segment(0, {0}, position_payload));
    const std::string position2_container = blob_literal(make_segment(0, {0}, position2_payload));
    const std::string scale_container = blob_literal(make_segment(1, {0}, scale_payload));
    const std::string morph_container = blob_literal(make_segment(1, {0}, morph_payload));
    return std::string(R"KV3({
        m_animArray = [
            {
                m_name = "test"
                fps = 2
                m_flags = { m_bLooping = true m_bDelta = false m_bAnimGraphAdditive = false }
                m_pData = {
                    m_nFrames = 3
                    m_frameblockArray = [
                        { m_nStartFrame = 0 m_nEndFrame = 2 m_segmentIndexArray = [0, 1, 3] }
                    ]
                }
                m_eventArray = [
                    { m_sEventName = "footstep" m_nFrame = 1 m_flCycle = 0.5 m_flDuration = 0.1 m_sOptions = "opt" }
                ]
                m_activityArray = [
                    { m_name = "ACT_FAST" m_nActivity = 42 m_nFlags = 1 m_nWeight = 3 }
                ]
            },
            {
                m_name = "test2"
                fps = 2
                m_flags = { m_bLooping = true m_bDelta = false m_bAnimGraphAdditive = false }
                m_pData = {
                    m_nFrames = 3
                    m_frameblockArray = [
                        { m_nStartFrame = 0 m_nEndFrame = 2 m_segmentIndexArray = [2, 1] }
                    ]
                }
            }
        ]
        m_decoderArray = [
            { m_szName = "CCompressedFullVector3" },
            { m_szName = "CCompressedFullFloat" }
        ]
        m_segmentArray = [
            { m_nLocalChannel = 0 m_container = )KV3") +
           position_container + std::string(R"KV3( },
            { m_nLocalChannel = 1 m_container = )KV3") +
           scale_container + R"KV3( },
            { m_nLocalChannel = 0 m_container = )KV3" +
           position2_container + R"KV3( },
            { m_nLocalChannel = 2 m_container = )KV3" +
           morph_container + R"KV3( }
        ]
    })KV3";
}

struct ResourceHandle {
    s2_resource* resource = nullptr;
    ~ResourceHandle() { s2_resource_release(resource); }
};

struct ModelHandle {
    s2_model* model = nullptr;
    ~ModelHandle() { s2_model_free(model); }
};

struct AnimationHandle {
    s2_animation* animation = nullptr;
    ~AnimationHandle() { s2_animation_free(animation); }
};


const char* kAseq = R"KV3({
    m_localSequenceNameArray = ["test", "test2"]
    m_localBoneNameArray = ["root", "child"]
    m_localBoneMaskArray = [
        { m_sName = "" m_nLocalBoneArray = [] m_flBoneWeightArray = [] },
        { m_sName = "childonly" m_nLocalBoneArray = [1] m_flBoneWeightArray = [0.5] }
    ]
    m_localPoseParamArray = [ { m_sName = "pose0" } ]
    m_localS1SeqDescArray = [
        {
            m_sName = "blend"
            m_nLocalWeightlist = 1
            m_fetch = {
                m_flags = { m_b1D = true m_b2D = false m_b2D_TRI = false }
                m_localReferenceArray = [0, 1]
                m_nLocalPose = [0, -1]
                m_nGroupSize = [2, 1]
                m_poseKeyArray0 = [0, 1]
                m_poseKeyArray1 = [0]
                m_bFixedBlendWeight = false
                m_flFixedBlendWeightVals = [0, 0]
            }
        },
        {
            m_sName = "blend_nomask"
            m_nLocalWeightlist = 0
            m_fetch = {
                m_flags = { m_b1D = true m_b2D = false m_b2D_TRI = false }
                m_localReferenceArray = [0, 1]
                m_nLocalPose = [0, -1]
                m_nGroupSize = [2, 1]
                m_poseKeyArray0 = [0, 1]
                m_poseKeyArray1 = [0]
                m_bFixedBlendWeight = false
                m_flFixedBlendWeightVals = [0, 0]
            }
        }
    ]
})KV3";

std::string make_anim_text_swapped()
{
    std::vector<uint8_t> position_payload;
    for (float x : {1.0f, 2.0f, 3.0f}) {
        append_f32(position_payload, x);
        append_f32(position_payload, 0.0f);
        append_f32(position_payload, 0.0f);
    }
    std::vector<uint8_t> scale_payload;
    for (float scale : {1.0f, 2.0f, 3.0f}) {
        append_f32(scale_payload, scale);
    }
    // Decoder/attribute mismatch: segment 0 uses the float decoder on the
    // Position channel and segment 1 the vector decoder on Scale.
    std::vector<uint8_t> position2_payload;
    for (float x : {3.0f, 4.0f, 5.0f}) {
        append_f32(position2_payload, x);
        append_f32(position2_payload, 0.0f);
        append_f32(position2_payload, 0.0f);
    }
    const std::string position2_container = blob_literal(make_segment(1, {0}, position2_payload));
    const std::string position_container = blob_literal(make_segment(1, {0}, position_payload));
    const std::string scale_container = blob_literal(make_segment(0, {0}, scale_payload));
    return std::string(R"KV3({
        m_animArray = [
            {
                m_name = "test"
                fps = 2
                m_flags = { m_bLooping = true m_bDelta = false m_bAnimGraphAdditive = false }
                m_pData = {
                    m_nFrames = 3
                    m_frameblockArray = [
                        { m_nStartFrame = 0 m_nEndFrame = 2 m_segmentIndexArray = [0, 1] }
                    ]
                }
            },
            {
                m_name = "test2"
                fps = 2
                m_flags = { m_bLooping = true m_bDelta = false m_bAnimGraphAdditive = false }
                m_pData = {
                    m_nFrames = 3
                    m_frameblockArray = [
                        { m_nStartFrame = 0 m_nEndFrame = 2 m_segmentIndexArray = [2, 1] }
                    ]
                }
            }
        ]
        m_decoderArray = [
            { m_szName = "CCompressedFullVector3" },
            { m_szName = "CCompressedFullFloat" }
        ]
        m_segmentArray = [
            { m_nLocalChannel = 0 m_container = )KV3") +
           position_container + std::string(R"KV3( },
            { m_nLocalChannel = 1 m_container = )KV3") +
           scale_container + R"KV3( },
            { m_nLocalChannel = 0 m_container = )KV3" +
           position2_container + R"KV3( }
        ]
    })KV3";
}

bool build_and_sample(const std::vector<uint8_t>& bytes, s2_error& error)
{
    ResourceHandle resource;
    if (s2_resource_from_memory(bytes.data(), bytes.size(), nullptr, &resource.resource, &error) != S2_OK) {
        return false;
    }
    ModelHandle model;
    if (s2_model_from_resource(resource.resource, &model.model, &error) != S2_OK) {
        return false;
    }
    AnimationHandle animation;
    if (s2_animation_from_model(model.model, &animation.animation, &error) != S2_OK) {
        return false;
    }
    std::array<float, 32> world{};
    return s2_animation_sample(animation.animation, 0, 0.0f, world.data(), world.size(), &error) == S2_OK;
}

} // namespace

TEST_CASE("animation rejects decoder and attribute mismatches")
{
    const std::vector<uint8_t> bytes = make_resource({
        {S2_BLOCK_MVTX, make_vertices()},
        {S2_BLOCK_MIDX, make_indices()},
        {S2_BLOCK_MDAT, text_bytes(kMdat)},
        {S2_BLOCK_CTRL, text_bytes(kCtrl)},
        {S2_BLOCK_ANIM, text_bytes(make_anim_text_swapped())},
        {S2_BLOCK_AGRAPH, text_bytes(kDecodeKey)},
        {S2_BLOCK_DATA, text_bytes(kData)},
        {S2_BLOCK_ASEQ, text_bytes(kAseq)},
    });
    s2_error error{};
    CHECK(!build_and_sample(bytes, error));
    CHECK(error.code == S2_ERR_PARSE);
}

TEST_CASE("animation sampling rejects cyclic MDAT skeleton parents")
{
    const char* mdat_cyclic = R"KV3({
        m_skeleton = {
            m_bones = [
                { m_boneName = "a" m_parentName = "b" m_invBindPose = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0] },
                { m_boneName = "b" m_parentName = "a" m_invBindPose = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0] }
            ]
        }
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
    const std::vector<uint8_t> bytes = make_resource({
        {S2_BLOCK_MVTX, make_vertices()},
        {S2_BLOCK_MIDX, make_indices()},
        {S2_BLOCK_MDAT, text_bytes(mdat_cyclic)},
        {S2_BLOCK_CTRL, text_bytes(kCtrl)},
        {S2_BLOCK_ANIM, text_bytes(make_anim_text())},
        {S2_BLOCK_AGRAPH, text_bytes(kDecodeKey)},
        {S2_BLOCK_DATA, text_bytes("{}")},
        {S2_BLOCK_ASEQ, text_bytes(kAseq)},
    });
    s2_error error{};
    CHECK(!build_and_sample(bytes, error));
    CHECK(error.code == S2_ERR_PARSE);
}

TEST_CASE("synthetic animation samples position and scale channels")
{
    const std::vector<uint8_t> bytes = make_resource({
        {S2_BLOCK_MVTX, make_vertices()},
        {S2_BLOCK_MIDX, make_indices()},
        {S2_BLOCK_MDAT, text_bytes(kMdat)},
        {S2_BLOCK_CTRL, text_bytes(kCtrl)},
        {S2_BLOCK_ANIM, text_bytes(make_anim_text())},
        {S2_BLOCK_AGRAPH, text_bytes(kDecodeKey)},
        {S2_BLOCK_DATA, text_bytes(kData)},
        {S2_BLOCK_ASEQ, text_bytes(kAseq)},
    });

    ResourceHandle resource;
    s2_error error{};
    REQUIRE(s2_resource_from_memory(bytes.data(), bytes.size(), "synthetic.vmdl_c", &resource.resource,
                                    &error) == S2_OK);
    ModelHandle model;
    REQUIRE(s2_model_from_resource(resource.resource, &model.model, &error) == S2_OK);

    AnimationHandle animation;
    REQUIRE(s2_animation_from_model(model.model, &animation.animation, &error) == S2_OK);
    REQUIRE(s2_animation_clip_count(animation.animation) == 2);

    {
        struct MorphCapture {
            std::vector<std::pair<std::string, float>> values;
        } capture;
        const auto callback = [](const char* name, float value, void* user) {
            static_cast<MorphCapture*>(user)->values.emplace_back(name != nullptr ? name : "", value);
        };
        REQUIRE(s2_animation_sample_morph_values(animation.animation, 0, 0.0f, callback, &capture,
                                                 &error) == S2_OK);
        REQUIRE(capture.values.size() == 1);
        CHECK(capture.values[0].first == "ctl_a");
        CHECK(capture.values[0].second == doctest::Approx(0.25f));

        capture.values.clear();
        REQUIRE(s2_animation_sample_morph_values(animation.animation, 0, 0.25f, callback, &capture,
                                                 &error) == S2_OK);
        REQUIRE(capture.values.size() == 1);
        CHECK(capture.values[0].second == doctest::Approx(0.375f)); // halfway 0.25 -> 0.5
    }

    {
        REQUIRE(s2_animation_event_count(animation.animation, 0) == 1);
        s2_animation_event_view event{};
        REQUIRE(s2_animation_event_at(animation.animation, 0, 0, &event, &error) == S2_OK);
        REQUIRE(event.name != nullptr);
        CHECK(std::string(event.name) == "footstep");
        CHECK(event.frame == 1);
        CHECK(event.cycle == doctest::Approx(0.5f));
        REQUIRE(event.options != nullptr);
        CHECK(std::string(event.options) == "opt");

        REQUIRE(s2_animation_activity_count(animation.animation, 0) == 1);
        s2_animation_activity_view activity{};
        REQUIRE(s2_animation_activity_at(animation.animation, 0, 0, &activity, &error) == S2_OK);
        REQUIRE(activity.name != nullptr);
        CHECK(std::string(activity.name) == "ACT_FAST");
        CHECK(activity.activity == 42);
        CHECK(activity.weight == 3);
        CHECK(s2_animation_event_at(animation.animation, 0, 9, &event, &error) == S2_ERR_BOUNDS);
    }
    CHECK(s2_animation_bone_count(animation.animation) == 2);

    const char* name = nullptr;
    float fps = 0.0f;
    uint32_t frames = 0;
    float duration = 0.0f;
    REQUIRE(s2_animation_clip_info(animation.animation, 0, &name, &fps, &frames, &duration, &error) == S2_OK);
    REQUIRE(name != nullptr);
    CHECK(std::string(name) == "test");
    CHECK(fps == doctest::Approx(2.0f));
    CHECK(frames == 3);
    CHECK(duration == doctest::Approx(1.0f));

    std::array<float, 32> world{};

    SUBCASE("first frame")
    {
        REQUIRE(s2_animation_sample(animation.animation, 0, 0.0f, world.data(), world.size(), &error) == S2_OK);
        CHECK(world[12] == doctest::Approx(0.0f));        // root at origin
        CHECK(world[16 + 12] == doctest::Approx(1.0f));   // child local x = 1
        CHECK(world[16 + 0] == doctest::Approx(1.0f));    // child scale 1
    }

    SUBCASE("middle frame")
    {
        REQUIRE(s2_animation_sample(animation.animation, 0, 0.5f, world.data(), world.size(), &error) == S2_OK);
        CHECK(world[16 + 12] == doctest::Approx(2.0f));
        CHECK(world[16 + 0] == doctest::Approx(2.0f));
    }

    SUBCASE("interpolated halfway between frames")
    {
        REQUIRE(s2_animation_sample(animation.animation, 0, 0.25f, world.data(), world.size(), &error) == S2_OK);
        CHECK(world[16 + 12] == doctest::Approx(1.5f));
        CHECK(world[16 + 0] == doctest::Approx(1.5f));
    }

    SUBCASE("looping wraps at duration")
    {
        REQUIRE(s2_animation_sample(animation.animation, 0, 1.0f, world.data(), world.size(), &error) == S2_OK);
        CHECK(world[16 + 12] == doctest::Approx(1.0f));
    }

    SUBCASE("undersized output is rejected")
    {
        CHECK(s2_animation_sample(animation.animation, 0, 0.0f, world.data(), 8, &error) == S2_ERR_BOUNDS);
        CHECK(s2_animation_sample(animation.animation, 9, 0.0f, world.data(), world.size(), &error) ==
              S2_ERR_BOUNDS);
    }
}

TEST_CASE("synthetic sequence blends clips and applies bone mask")
{
    const std::vector<uint8_t> bytes = make_resource({
        {S2_BLOCK_MVTX, make_vertices()},
        {S2_BLOCK_MIDX, make_indices()},
        {S2_BLOCK_MDAT, text_bytes(kMdat)},
        {S2_BLOCK_CTRL, text_bytes(kCtrl)},
        {S2_BLOCK_ANIM, text_bytes(make_anim_text())},
        {S2_BLOCK_AGRAPH, text_bytes(kDecodeKey)},
        {S2_BLOCK_DATA, text_bytes(kData)},
        {S2_BLOCK_ASEQ, text_bytes(kAseq)},
    });
    ResourceHandle resource;
    s2_error error{};
    REQUIRE(s2_resource_from_memory(bytes.data(), bytes.size(), nullptr, &resource.resource, &error) == S2_OK);
    ModelHandle model;
    REQUIRE(s2_model_from_resource(resource.resource, &model.model, &error) == S2_OK);
    AnimationHandle animation;
    REQUIRE(s2_animation_from_model(model.model, &animation.animation, &error) == S2_OK);

    REQUIRE(s2_animation_sequence_count(animation.animation) == 2);
    s2_sequence_view view{};
    REQUIRE(s2_animation_sequence_view_at(animation.animation, 0, &view, &error) == S2_OK);
    REQUIRE(view.name != nullptr);
    CHECK(std::string(view.name) == "blend");
    CHECK(view.reference_count == 2);
    CHECK((view.flags & S2_SEQ_1D) != 0);
    CHECK(view.pose_parameter[0] == 0);
    REQUIRE(view.bone_mask_name != nullptr);
    CHECK(std::string(view.bone_mask_name) == "childonly");

    std::array<float, 32> world{};

    SUBCASE("midpoint blend without mask")
    {
        REQUIRE(s2_animation_sample_sequence(animation.animation, 1, 0.0f, 0.5f, 0.0f, world.data(),
                                             world.size(), &error) == S2_OK);
        // test frame0 x=1, test2 frame0 x=3, midpoint = 2.
        CHECK(world[16 + 12] == doctest::Approx(2.0f));
    }

    SUBCASE("midpoint blend with 0.5 bone mask over bind x=1")
    {
        REQUIRE(s2_animation_sample_sequence(animation.animation, 0, 0.0f, 0.5f, 0.0f, world.data(),
                                             world.size(), &error) == S2_OK);
        CHECK(world[16 + 12] == doctest::Approx(1.5f));
        CHECK(world[12] == doctest::Approx(0.0f));
    }

    SUBCASE("endpoint selects first clip")
    {
        REQUIRE(s2_animation_sample_sequence(animation.animation, 1, 0.0f, 0.0f, 0.0f, world.data(),
                                             world.size(), &error) == S2_OK);
        CHECK(world[16 + 12] == doctest::Approx(1.0f));
    }
}

TEST_CASE("synthetic AnimGraph2 clip decodes quantized tracks")
{
    // Two tracks: root fully static, child dynamic translation+scale.
    // Frame stride is 4 ushorts (3 translation + 1 scale).
    std::vector<uint8_t> pose_words;
    const uint16_t words[] = {0, 0, 0, 1, 2, 0, 0, 2};
    for (uint16_t word : words) {
        append_u16(pose_words, word);
    }
    const std::string pose_blob = blob_literal(pose_words);
    const std::string clip_text = std::string(R"KV3({
        m_skeleton = "test_skeleton"
        m_nNumFrames = 2
        m_flDuration = 10
        m_bIsAdditive = false
        m_trackCompressionSettings = [
            {
                m_translationRangeX = { m_flRangeStart = 0 m_flRangeLength = 0 }
                m_translationRangeY = { m_flRangeStart = 0 m_flRangeLength = 0 }
                m_translationRangeZ = { m_flRangeStart = 0 m_flRangeLength = 0 }
                m_scaleRange = { m_flRangeStart = 1 m_flRangeLength = 0 }
                m_constantRotation = [0, 0, 0, 1]
                m_bIsRotationStatic = true
                m_bIsTranslationStatic = true
                m_bIsScaleStatic = true
            },
            {
                m_translationRangeX = { m_flRangeStart = 0 m_flRangeLength = 65535 }
                m_translationRangeY = { m_flRangeStart = 0 m_flRangeLength = 0 }
                m_translationRangeZ = { m_flRangeStart = 0 m_flRangeLength = 0 }
                m_scaleRange = { m_flRangeStart = 0 m_flRangeLength = 65535 }
                m_constantRotation = [0, 0, 0, 1]
                m_bIsRotationStatic = true
                m_bIsTranslationStatic = false
                m_bIsScaleStatic = false
            }
        ]
        m_compressedPoseData = )KV3") + pose_blob + R"KV3(
        m_compressedPoseOffsets = [0, 4, 8]
        m_floatCurveIDs = ["curve_a"]
        m_floatCurveDefs = [
            { m_range = { m_flRangeStart = 0 m_flRangeLength = 1 } m_bIsStatic = false }
        ]
        m_compressedFloatCurveData = [32768]
        m_compressedFloatCurveOffsets = [0]
        m_syncTrack = {
            m_syncEvents = [
                { m_ID = "walk" m_startTime = { m_flValue = 0.25 } m_duration = { m_flValue = 0.5 } }
            ]
            m_nStartEventOffset = 0
        }
        m_rootMotion = {
            m_nNumFrames = 2
            m_transforms = [
                [0, 0, 0, 1, 0, 0, 0, 1],
                [10, 0, 0, 1, 0, 0, 1, 0]
            ]
        }
    })KV3";

    const std::filesystem::path root = std::filesystem::temp_directory_path() / "libs2_ag2_test";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root / "clips");
    {
        std::ofstream stream(root / "clips/test.vnmclip_c", std::ios::binary);
        const std::vector<uint8_t> bytes =
            make_resource({{S2_BLOCK_DATA, text_bytes(clip_text.c_str())}});
        stream.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }
    {
        // Same pose tracks but three pose frames over the same duration, and
        // only two root-motion samples: root lookup must go by percentage.
        std::string mismatch = clip_text;
        const std::string old_frames = "m_nNumFrames = 2";
        mismatch.replace(mismatch.find(old_frames), old_frames.size(), "m_nNumFrames = 3");
        mismatch.replace(mismatch.find("[10, 0, 0, 1, 0, 0, 1, 0]"), std::strlen("[10, 0, 0, 1, 0, 0, 1, 0]"),
                         "[10, 0, 0, 1, 0, 0, 0, 1]");
        std::ofstream stream(root / "clips/mismatch.vnmclip_c", std::ios::binary);
        const std::vector<uint8_t> bytes =
            make_resource({{S2_BLOCK_DATA, text_bytes(mismatch.c_str())}});
        stream.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    }

    const std::vector<uint8_t> model_bytes = make_resource({
        {S2_BLOCK_MVTX, make_vertices()},
        {S2_BLOCK_MIDX, make_indices()},
        {S2_BLOCK_MDAT, text_bytes(kMdat)},
        {S2_BLOCK_CTRL, text_bytes(kCtrl)},
        {S2_BLOCK_DATA, text_bytes(kData)},
    });
    ResourceHandle resource;
    s2_error error{};
    REQUIRE(s2_resource_from_memory(model_bytes.data(), model_bytes.size(), nullptr, &resource.resource,
                                    &error) == S2_OK);
    ModelHandle model;
    REQUIRE(s2_model_from_resource(resource.resource, &model.model, &error) == S2_OK);

    s2_asset_source* source = nullptr;
    REQUIRE(s2_asset_source_open_directory(root.c_str(), &source, &error) == S2_OK);

    AnimationHandle animation;
    REQUIRE(s2_animation_from_ag2_clip(source, "clips/test.vnmclip", model.model, &animation.animation,
                                       &error) == S2_OK);
    REQUIRE(s2_animation_clip_count(animation.animation) == 1);
    const char* name = nullptr;
    float fps = 0.0f;
    uint32_t frames = 0;
    float duration = 0.0f;
    REQUIRE(s2_animation_clip_info(animation.animation, 0, &name, &fps, &frames, &duration, &error) == S2_OK);
    REQUIRE(name != nullptr);
    CHECK(std::string(name) == "test");
    CHECK(frames == 2);
    CHECK(duration == doctest::Approx(10.0f));
    CHECK(fps == doctest::Approx(0.1f));

    std::array<float, 32> world{};
    REQUIRE(s2_animation_sample(animation.animation, 0, 0.0f, world.data(), world.size(), &error) == S2_OK);
    CHECK(world[16 + 12] == doctest::Approx(0.0f));
    CHECK(world[16 + 0] == doctest::Approx(1.0f));

    // t=5s at derived fps 0.1 is halfway between frame 0 and frame 1.
    REQUIRE(s2_animation_sample(animation.animation, 0, 5.0f, world.data(), world.size(), &error) == S2_OK);
    CHECK(world[16 + 12] == doctest::Approx(1.0f));
    CHECK(world[16 + 0] == doctest::Approx(1.5f));

    SUBCASE("float curves and sync events")
    {
        REQUIRE(s2_animation_float_curve_count(animation.animation, 0) == 1);
        s2_float_curve_view curve{};
        REQUIRE(s2_animation_float_curve_at(animation.animation, 0, 0, &curve, &error) == S2_OK);
        REQUIRE(curve.name != nullptr);
        CHECK(std::string(curve.name) == "curve_a");
        REQUIRE(curve.value_count == 2);
        CHECK(curve.values[0] == doctest::Approx(32768.0f / 65535.0f));
        CHECK(curve.values[1] == doctest::Approx(0.0f));

        REQUIRE(s2_animation_sync_event_count(animation.animation, 0) == 1);
        s2_sync_event_view sync{};
        REQUIRE(s2_animation_sync_event_at(animation.animation, 0, 0, &sync, &error) == S2_OK);
        REQUIRE(sync.id != nullptr);
        CHECK(std::string(sync.id) == "walk");
        CHECK(sync.start_time == doctest::Approx(0.25f));
        CHECK(sync.duration == doctest::Approx(0.5f));
    }

    SUBCASE("root motion samples and deltas")
    {
        uint32_t root_frames = 0;
        REQUIRE(s2_animation_root_motion_frame_count(animation.animation, 0, &root_frames, &error) == S2_OK);
        CHECK(root_frames == 2);

        float position[3] = {};
        float rotation[4] = {};
        REQUIRE(s2_animation_root_motion_at(animation.animation, 0, 5.0f, position, rotation, &error) == S2_OK);
        CHECK(position[0] == doctest::Approx(5.0f));
        CHECK(rotation[3] == doctest::Approx(std::cos(0.785398f)));

        REQUIRE(s2_animation_root_motion_delta(animation.animation, 0, 0.0f, 10.0f, position, rotation,
                                               &error) == S2_OK);
        CHECK(position[0] == doctest::Approx(10.0f));
        CHECK(position[1] == doctest::Approx(0.0f));

        // From 90 degrees at x=5 to 180 degrees at x=10: the translation is
        // expressed in the start rotation's space, so +x becomes -y.
        REQUIRE(s2_animation_root_motion_delta(animation.animation, 0, 5.0f, 10.0f, position, rotation,
                                               &error) == S2_OK);
        CHECK(std::fabs(position[0]) < 1e-4f);
        CHECK(position[1] == doctest::Approx(-5.0f));
    }

    SUBCASE("root lookup is percentage based when sample counts differ")
    {
        AnimationHandle mismatch;
        REQUIRE(s2_animation_from_ag2_clip(source, "clips/mismatch.vnmclip", model.model,
                                           &mismatch.animation, &error) == S2_OK);
        float position[3] = {};
        float rotation[4] = {};
        REQUIRE(s2_animation_root_motion_at(mismatch.animation, 0, 5.0f, position, rotation, &error) == S2_OK);
        // Halfway in time over 2 root samples = halfway in the root track.
        // The old time*fps mapping (3 pose frames -> fps 0.2) clamped to the
        // last root sample and returned 10.
        CHECK(position[0] == doctest::Approx(5.0f));
    }

    s2_asset_source_free(source);
    std::filesystem::remove_all(root);
}
