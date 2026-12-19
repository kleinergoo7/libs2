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
} s2_mesh_view;

/* Parses a compiled model resource. The resource is retained and may be
 * released by the caller afterwards. Mesh buffers are decoded on first use. */
s2_result s2_model_from_resource(const s2_resource* resource, s2_model** out, s2_error* error);

void s2_model_free(s2_model* model);

/* Number of draw-call meshes across all embedded meshes (all LODs). */
size_t s2_model_mesh_count(const s2_model* model);

/* Decodes (or returns the cached) mesh at the given index. */
s2_result s2_model_mesh_at(const s2_model* model, size_t index, s2_mesh_view* out, s2_error* error);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LIBS2_S2_MODEL_H */
