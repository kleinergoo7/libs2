/*
 * libs2 - independent Source 2 asset loading library
 * Morph (flex) sets: controllers, rules, and atlas-decoded deltas.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef LIBS2_S2_MORPH_H
#define LIBS2_S2_MORPH_H

#include <libs2/s2_asset_source.h>
#include <libs2/s2_core.h>
#include <libs2/s2_model.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct s2_morph_set s2_morph_set;

/* Morph bundle types. */
#define S2_MORPH_POSITION_SPEED 1u
#define S2_MORPH_NORMAL_WRINKLE 2u

/* Builds the morph set for a model: the first embedded MRPH block, or an
 * external morph set referenced from MDAT when a source is given. The
 * model is retained. When `source` is non-null the delta atlas texture
 * named by the morph set is loaded and decoded; without a source only
 * controllers/rules are available (s2_morph_has_atlas() == false). */
S2_API s2_result s2_morph_from_model(const s2_model* model, s2_asset_source* source, s2_morph_set** out,
                              s2_error* error);

S2_API void s2_morph_free(s2_morph_set* morphs);

/* Flex controllers. */
typedef struct s2_flex_controller_view {
    const char* name; /* borrowed */
    const char* type; /* borrowed */
    float min_value;
    float max_value;
} s2_flex_controller_view;

S2_API size_t s2_morph_controller_count(const s2_morph_set* morphs);
S2_API s2_result s2_morph_controller_at(const s2_morph_set* morphs, size_t index, s2_flex_controller_view* out,
                                 s2_error* error);

/* Morph targets (flexes with delta data). */
S2_API size_t s2_morph_count(const s2_morph_set* morphs);
S2_API s2_result s2_morph_name_at(const s2_morph_set* morphs, size_t index, const char** out, s2_error* error);
S2_API bool s2_morph_has_atlas(const s2_morph_set* morphs);

/* Decodes the delta for one vertex of one morph. Covers
 * S2_MORPH_POSITION_SPEED (xyz delta + speed) and
 * S2_MORPH_NORMAL_WRINKLE (xyz delta + wrinkle). Uncovered vertices
 * return zeroes. */
S2_API s2_result s2_morph_flex_delta(const s2_morph_set* morphs, size_t morph_index, size_t vertex_index,
                              uint32_t bundle_type, float out_delta[4], s2_error* error);

/* Evaluates flex rules against controller values, writing one weight per
 * morph target (in morph order). Fetch2 ops read weights computed by
 * earlier rules in the same call. */
S2_API s2_result s2_morph_evaluate_rules(const s2_morph_set* morphs, const float* controller_values,
                                  size_t controller_count, float* out_morph_weights, size_t capacity,
                                  s2_error* error);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LIBS2_S2_MORPH_H */
