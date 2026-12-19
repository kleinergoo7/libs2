/*
 * libs2 - independent Source 2 asset loading library
 * Source 2 map (world) loading: world nodes, merged geometry instances,
 * and entities.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef LIBS2_S2_MAP_H
#define LIBS2_S2_MAP_H

#include <libs2/s2_asset_source.h>
#include <libs2/s2_core.h>
#include <libs2/s2_model.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct s2_map s2_map;

/* Opens a compiled world resource (for example "maps/de_dust2/world.vwrld")
 * from an asset source, resolves its world nodes and entity lump, and
 * loads the referenced instance models. The source is retained. */
S2_API s2_result s2_map_open(s2_asset_source* source, const char* world_path, s2_map** out, s2_error* error);

S2_API void s2_map_free(s2_map* map);

/* Overall world bounds in source coordinates. */
S2_API s2_result s2_map_bounds(const s2_map* map, float min_out[3], float max_out[3], s2_error* error);

/* Geometry instances (scene objects) placed in the world. */
S2_API size_t s2_map_instance_count(const s2_map* map);
S2_API s2_result s2_map_instance_at(const s2_map* map, size_t index, const char** model_path,
                             float transform_out[12], s2_error* error);

/* Mesh count of one instance, loading its model on demand. Instances
 * whose models fail to load report the stored load error here. */
S2_API s2_result s2_map_instance_mesh_count(const s2_map* map, size_t instance, size_t* out, s2_error* error);

/* Draw-call meshes flattened across all instances, decoded like model
 * meshes. `instance_index` receives the owning instance. Instances whose
 * models fail to load contribute zero meshes. */
S2_API size_t s2_map_mesh_count(const s2_map* map);
S2_API s2_result s2_map_mesh_at(const s2_map* map, size_t index, s2_mesh_view* out, uint32_t* instance_index,
                         s2_error* error);

/* Entities from the map's entity lump. */
typedef struct s2_entity_view {
    const char* classname;  /* borrowed, never NULL */
    const char* targetname; /* borrowed, may be empty */
    float origin[3];
    float angles[3];
    uint32_t connection_count;
} s2_entity_view;

S2_API bool s2_map_entity_lump_found(const s2_map* map);
S2_API size_t s2_map_entity_count(const s2_map* map);
S2_API s2_result s2_map_entity_at(const s2_map* map, size_t index, s2_entity_view* out, s2_error* error);

/* Entity I/O connections (one output firing one input on a target). */
typedef struct s2_entity_connection_view {
    const char* output_name;   /* borrowed, never NULL */
    const char* target_name;   /* borrowed, never NULL */
    const char* input_name;    /* borrowed, never NULL */
    const char* override_param; /* borrowed, may be empty */
    float delay;
    int32_t times_to_fire;
    uint32_t target_type;
} s2_entity_connection_view;

S2_API s2_result s2_map_entity_connection_at(const s2_map* map, size_t entity_index,
                                      size_t connection_index, s2_entity_connection_view* out,
                                      s2_error* error);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LIBS2_S2_MAP_H */
