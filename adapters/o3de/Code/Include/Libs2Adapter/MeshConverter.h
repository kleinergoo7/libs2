/*
 * libs2 - independent Source 2 asset loading library
 * O3DE adapter: conversion of libs2 data views to AZ math types.
 *
 * SPDX-License-Identifier: MIT
 */
#pragma once

#include <AzCore/Math/Matrix4x4.h>
#include <AzCore/Math/Vector2.h>
#include <AzCore/Math/Vector3.h>
#include <libs2/s2_animation.h>
#include <libs2/s2_map.h>
#include <libs2/s2_model.h>

#include <cstdint>
#include <vector>

namespace Libs2Adapter
{
    //! Engine-side mesh data converted from an libs2 mesh view.
    struct ConvertedMesh
    {
        std::vector<AZ::Vector3> m_positions;
        std::vector<AZ::Vector3> m_normals;
        std::vector<AZ::Vector2> m_uvs;
        std::vector<AZ::u32> m_indices;
        //! Blend joints (4 per vertex, skeleton space) and weights.
        std::vector<AZ::u16> m_blendIndices;
        std::vector<float> m_blendWeights;
        AZ::u32 m_blendCount = 0;
        AZ::Vector3 m_boundsMin = AZ::Vector3::CreateZero();
        AZ::Vector3 m_boundsMax = AZ::Vector3::CreateZero();
    };

    //! Converts one libs2 mesh view. Pointers in `view` are borrowed from
    //! the owning s2_model/s2_map and must outlive the call.
    ConvertedMesh ConvertMesh(const s2_mesh_view& view);

    //! Converts a row-major 3x4 instance transform (libs2 map API) to AZ.
    AZ::Matrix4x4 ConvertTransform3x4(const float transform[12]);

    //! Converts a column-major 4x4 (libs2 bone matrices) to AZ.
    AZ::Matrix4x4 ConvertMatrix16(const float column_major[16]);

    //! Converts one libs2 bone view.
    struct ConvertedBone
    {
        AZ::Vector3 m_inverseBindTranslation = AZ::Vector3::CreateZero();
        AZ::Matrix4x4 m_inverseBindPose;
    };

    ConvertedBone ConvertBone(const s2_bone_view& bone);
} // namespace Libs2Adapter
