// SPDX-License-Identifier: MIT
#include <Libs2Adapter/MeshConverter.h>

namespace Libs2Adapter
{
    ConvertedMesh ConvertMesh(const s2_mesh_view& view)
    {
        ConvertedMesh result;
        result.m_boundsMin = AZ::Vector3(view.bounds_min[0], view.bounds_min[1], view.bounds_min[2]);
        result.m_boundsMax = AZ::Vector3(view.bounds_max[0], view.bounds_max[1], view.bounds_max[2]);

        size_t vertex_count = view.vertex_count;
        if (view.positions != nullptr)
        {
            result.m_positions.reserve(vertex_count);
            for (size_t i = 0; i < vertex_count; ++i)
            {
                result.m_positions.emplace_back(
                    view.positions[i * 3 + 0], view.positions[i * 3 + 1], view.positions[i * 3 + 2]);
            }
        }
        if (view.normals != nullptr)
        {
            result.m_normals.reserve(vertex_count);
            for (size_t i = 0; i < vertex_count; ++i)
            {
                result.m_normals.emplace_back(
                    view.normals[i * 3 + 0], view.normals[i * 3 + 1], view.normals[i * 3 + 2]);
            }
        }
        if (view.uvs != nullptr)
        {
            result.m_uvs.reserve(vertex_count);
            for (size_t i = 0; i < vertex_count; ++i)
            {
                result.m_uvs.emplace_back(view.uvs[i * 2 + 0], view.uvs[i * 2 + 1]);
            }
        }
        if (view.indices != nullptr)
        {
            result.m_indices.assign(view.indices, view.indices + view.index_count);
        }
        result.m_blendCount = view.blend_count;
        if (view.blend_count > 0 && view.blend_indices != nullptr)
        {
            const size_t total = vertex_count * view.blend_count;
            result.m_blendIndices.assign(view.blend_indices, view.blend_indices + total);
        }
        if (view.blend_count > 0 && view.blend_weights != nullptr)
        {
            const size_t total = vertex_count * view.blend_count;
            result.m_blendWeights.assign(view.blend_weights, view.blend_weights + total);
        }
        return result;
    }

    AZ::Matrix4x4 ConvertTransform3x4(const float transform[12])
    {
        AZ::Matrix4x4 result;
        for (int row = 0; row < 3; ++row)
        {
            for (int col = 0; col < 4; ++col)
            {
                result.SetElement(row, col, transform[row * 4 + col]);
            }
        }
        result.SetElement(3, 0, 0.0f);
        result.SetElement(3, 1, 0.0f);
        result.SetElement(3, 2, 0.0f);
        result.SetElement(3, 3, 1.0f);
        return result;
    }

    AZ::Matrix4x4 ConvertMatrix16(const float column_major[16])
    {
        AZ::Matrix4x4 result;
        for (int row = 0; row < 4; ++row)
        {
            for (int col = 0; col < 4; ++col)
            {
                result.SetElement(row, col, column_major[col * 4 + row]);
            }
        }
        return result;
    }

    ConvertedBone ConvertBone(const s2_bone_view& bone)
    {
        ConvertedBone result;
        result.m_inverseBindPose = ConvertMatrix16(bone.inverse_bind_pose);
        result.m_inverseBindTranslation =
            AZ::Vector3(bone.inverse_bind_pose[12], bone.inverse_bind_pose[13], bone.inverse_bind_pose[14]);
        return result;
    }
} // namespace Libs2Adapter
