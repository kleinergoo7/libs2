#include <doctest.h>
#include <Libs2Adapter/MeshConverter.h>

#include <array>
#include <vector>

TEST_CASE("O3DE adapter converts mesh views")
{
    const float positions[] = {0, 0, 0, 1, 0, 0, 0, 1, 0};
    const float normals[] = {0, 0, 1, 0, 0, 1, 0, 0, 1};
    const float uvs[] = {0, 0, 1, 0, 0, 1};
    const uint32_t indices[] = {0, 1, 2};
    const uint16_t joints[] = {0, 1, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0};
    const float weights[] = {1, 0, 0, 0, 0.5f, 0.5f, 0, 0, 1, 0, 0, 0};

    s2_mesh_view view{};
    view.positions = positions;
    view.normals = normals;
    view.uvs = uvs;
    view.vertex_count = 3;
    view.indices = indices;
    view.index_count = 3;
    view.bounds_min[0] = 0;
    view.bounds_max[1] = 1;
    view.blend_indices = joints;
    view.blend_weights = weights;
    view.blend_count = 4;

    const Libs2Adapter::ConvertedMesh converted = Libs2Adapter::ConvertMesh(view);
    REQUIRE(converted.m_positions.size() == 3);
    CHECK(converted.m_positions[1].GetX() == doctest::Approx(1.0f));
    CHECK(converted.m_positions[2].GetY() == doctest::Approx(1.0f));
    REQUIRE(converted.m_uvs.size() == 3);
    CHECK(converted.m_uvs[1].GetX() == doctest::Approx(1.0f));
    REQUIRE(converted.m_indices.size() == 3);
    CHECK(converted.m_indices[2] == 2);
    CHECK(converted.m_boundsMax.GetY() == doctest::Approx(1.0f));
    CHECK(converted.m_blendCount == 4);
    REQUIRE(converted.m_blendIndices.size() == 12);
    CHECK(converted.m_blendIndices[1] == 1);
    REQUIRE(converted.m_blendWeights.size() == 12);
    CHECK(converted.m_blendWeights[4] == doctest::Approx(0.5f));
}

TEST_CASE("O3DE adapter converts transforms and bone matrices")
{
    const float transform[12] = {1, 0, 0, 5, 0, 1, 0, 0, 0, 0, 1, 0};
    const AZ::Matrix4x4 converted = Libs2Adapter::ConvertTransform3x4(transform);
    CHECK(converted.GetElement(0, 3) == doctest::Approx(5.0f));
    CHECK(converted.GetElement(1, 1) == doctest::Approx(1.0f));
    CHECK(converted.GetElement(3, 3) == doctest::Approx(1.0f));

    s2_bone_view bone{};
    bone.inverse_bind_pose[0] = 2.0f;
    bone.inverse_bind_pose[5] = 3.0f;
    bone.inverse_bind_pose[12] = -1.0f;
    const Libs2Adapter::ConvertedBone converted_bone = Libs2Adapter::ConvertBone(bone);
    CHECK(converted_bone.m_inverseBindPose.GetElement(0, 0) == doctest::Approx(2.0f));
    CHECK(converted_bone.m_inverseBindPose.GetElement(1, 1) == doctest::Approx(3.0f));
    CHECK(converted_bone.m_inverseBindTranslation.GetX() == doctest::Approx(-1.0f));
}
