/*
 * libs2 - independent Source 2 asset loading library
 * Source 2 model and mesh decoding.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef LIBS2_S2_MODEL_H
#define LIBS2_S2_MODEL_H

#include <libs2/s2_core.h>
#include <libs2/s2_resource.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct s2_model s2_model;

/* One draw-call mesh. All pointers are borrowed from the model and stay valid
 * until s2_model_free(). positions/normals are 3 floats per vertex, uvs are 2
 * floats per vertex. normals or uvs may be NULL when absent. */
typedef struct s2_mesh_view {
    const float* positions;
    const float* normals;
    const float* uvs;
    size_t vertex_count;
    const uint32_t* indices;
    size_t index_count;
    float bounds_min[3];
    float bounds_max[3];
    const char* material_path; /* borrowed, may be an empty string */
    int32_t mesh_index;        /* index in the model's mesh tables, or -1 */
    uint64_t lod_mask;         /* bit N set => present in LOD level N (0 = no entry) */
    uint64_t mesh_group_mask;  /* bit N set => belongs to mesh group N */
    const uint16_t* blend_indices; /* blend_count per vertex, remapped to skeleton space */
    const float* blend_weights;    /* blend_count per vertex, sums to ~1 */
    uint32_t blend_count;          /* 0 when the mesh is not skinned */
} s2_mesh_view;

/* One skeleton bone. inverse_bind_pose is a column-major 4x4. */
typedef struct s2_bone_view {
    const char* name; /* borrowed from the model */
    int32_t parent_index;
    float inverse_bind_pose[16];
} s2_bone_view;

/* Parses a compiled model resource. The resource is retained and may be
 * released by the caller afterwards. Mesh buffers are decoded on first use. */
S2_API s2_result s2_model_from_resource(const s2_resource* resource, s2_model** out, s2_error* error);

S2_API void s2_model_free(s2_model* model);

/* Number of draw-call meshes across all embedded meshes (all LODs). */
S2_API size_t s2_model_mesh_count(const s2_model* model);

/* Decodes (or returns the cached) mesh at the given index. */
S2_API s2_result s2_model_mesh_at(const s2_model* model, size_t index, s2_mesh_view* out, s2_error* error);

/* --- Level of detail ---------------------------------------------------- */

/* Total declared LOD levels (including empty ones). Level 0 is the most
 * detailed. Returns 0 when the model declares no LOD data. */
S2_API uint32_t s2_model_lod_level_count(const s2_model* model);

/* Screen-size metric at which `level` becomes active. */
S2_API s2_result s2_model_lod_switch_distance(const s2_model* model, uint32_t level, float* out, s2_error* error);

/* LOD mask of a model mesh index (0 when the model has no entry for it). */
S2_API uint64_t s2_model_mesh_lod_mask(const s2_model* model, int32_t mesh_index);

/* True when the mesh is present in `level`. Meshes without a mask entry are
 * present in every level. */
S2_API bool s2_model_mesh_in_lod(const s2_model* model, int32_t mesh_index, uint32_t level);

/* Number of draw-call meshes present in `level`. */
S2_API size_t s2_model_mesh_count_for_lod(const s2_model* model, uint32_t level);

/* Selects the LOD level for a screen-size metric (100 / on-screen size of a
 * unit sphere): the highest available level whose switch value the metric
 * has reached, never below the lowest populated level. */
S2_API int32_t s2_model_select_lod(const s2_model* model, float metric);

/* --- Mesh groups (body groups) ------------------------------------------ */

S2_API uint64_t s2_model_default_mesh_group_mask(const s2_model* model);
S2_API size_t s2_model_mesh_group_count(const s2_model* model);
S2_API s2_result s2_model_mesh_group_name_at(const s2_model* model, size_t index, const char** out,
                                      s2_error* error);

/* --- Referenced external meshes ------------------------------------------ */

S2_API size_t s2_model_bone_count(const s2_model* model);
S2_API s2_result s2_model_bone_at(const s2_model* model, size_t index, s2_bone_view* out, s2_error* error);

S2_API size_t s2_model_reference_mesh_count(const s2_model* model);
S2_API s2_result s2_model_reference_mesh_at(const s2_model* model, size_t index, int32_t* mesh_index,
                                     uint64_t* lod_mask, const char** name, s2_error* error);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LIBS2_S2_MODEL_H */
