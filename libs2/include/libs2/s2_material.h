/*
 * libs2 - independent Source 2 asset loading library
 * Source 2 material (VMAT) parameter data.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef LIBS2_S2_MATERIAL_H
#define LIBS2_S2_MATERIAL_H

#include <libs2/s2_core.h>
#include <libs2/s2_resource.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct s2_material s2_material;

/* Parses a compiled material resource. The resource is retained by the
 * material and may be released by the caller afterwards. */
S2_API s2_result s2_material_from_resource(const s2_resource* resource, s2_material** out, s2_error* error);

S2_API void s2_material_free(s2_material* material);

/* Shader name, for example "csgo_weapon.vfx". Borrowed, never NULL. */
S2_API const char* s2_material_shader_name(const s2_material* material);

/* Texture parameters (name, resource path without the trailing "_c"). */
S2_API size_t s2_material_texture_param_count(const s2_material* material);
S2_API s2_result s2_material_texture_param_at(const s2_material* material, size_t index, const char** name,
                                       const char** path, s2_error* error);

/* Finds a texture parameter by name, for example "g_tColor". */
S2_API s2_result s2_material_find_texture_param(const s2_material* material, const char* name, const char** path,
                                         s2_error* error);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LIBS2_S2_MATERIAL_H */
