/*
 * libs2 - independent Source 2 asset loading library
 * Source 2 animation clips (embedded ANIM data) and pose sampling.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef LIBS2_S2_ANIMATION_H
#define LIBS2_S2_ANIMATION_H

#include <libs2/s2_core.h>
#include <libs2/s2_model.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct s2_animation s2_animation;

/* Builds the animation set embedded in a model (CTRL embedded_animation:
 * ANIM + AGRP decode key). Models without embedded animation yield an
 * empty set. The model is retained. */
s2_result s2_animation_from_model(const s2_model* model, s2_animation** out, s2_error* error);

void s2_animation_free(s2_animation* animation);

size_t s2_animation_clip_count(const s2_animation* animation);
size_t s2_animation_bone_count(const s2_animation* animation);

s2_result s2_animation_clip_info(const s2_animation* animation, size_t index, const char** name, float* fps,
                                 uint32_t* frame_count, float* duration, s2_error* error);

/* Samples clip `index` at `time` seconds and writes bone world matrices
 * (column-major 4x4, bone_count * 16 floats) to `out_world_matrices`.
 * Looping clips wrap; non-looping clips clamp to the last frame. */
s2_result s2_animation_sample(const s2_animation* animation, size_t index, float time,
                              float* out_world_matrices, size_t capacity_floats, s2_error* error);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LIBS2_S2_ANIMATION_H */
