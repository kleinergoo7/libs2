/*
 * libs2 - independent Source 2 asset loading library
 * Source 2 animation clips (embedded ANIM data) and pose sampling.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef LIBS2_S2_ANIMATION_H
#define LIBS2_S2_ANIMATION_H

#include <libs2/s2_asset_source.h>
#include <libs2/s2_core.h>
#include <libs2/s2_model.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct s2_animation s2_animation;

/* Builds the animation set embedded in a model (CTRL embedded_animation:
 * ANIM + AGRP decode key). Models without embedded animation yield an
 * empty set. The model is retained. */
S2_API s2_result s2_animation_from_model(const s2_model* model, s2_animation** out, s2_error* error);

/* Builds an animation set holding one AnimGraph2 (vnmclip_c) clip loaded
 * from the asset source, posed on the given model's skeleton (tracks map
 * to bones by order, as in ValveResourceFormat's ClipAnimation). */
S2_API s2_result s2_animation_from_ag2_clip(s2_asset_source* source, const char* clip_path, const s2_model* model,
                                     s2_animation** out, s2_error* error);

S2_API void s2_animation_free(s2_animation* animation);

S2_API size_t s2_animation_clip_count(const s2_animation* animation);
S2_API size_t s2_animation_bone_count(const s2_animation* animation);

S2_API s2_result s2_animation_clip_info(const s2_animation* animation, size_t index, const char** name, float* fps,
                                 uint32_t* frame_count, float* duration, s2_error* error);

/* Sequence (ASEQ) metadata. Flags: */
#define S2_SEQ_1D 0x1u
#define S2_SEQ_2D 0x2u
#define S2_SEQ_TRIANGLE 0x4u
#define S2_SEQ_FIXED 0x8u

typedef struct s2_sequence_view {
    const char* name;            /* borrowed, never NULL */
    const char* bone_mask_name;  /* borrowed, may be empty */
    uint32_t reference_count;
    int32_t pose_parameter[2];
    uint32_t flags;
} s2_sequence_view;

S2_API size_t s2_animation_sequence_count(const s2_animation* animation);
S2_API s2_result s2_animation_sequence_view_at(const s2_animation* animation, size_t index, s2_sequence_view* out,
                                        s2_error* error);

/* Samples clip `index` at `time` seconds and writes bone world matrices
 * (column-major 4x4, bone_count * 16 floats) to `out_world_matrices`.
 * Looping clips wrap; non-looping clips clamp to the last frame. */
S2_API s2_result s2_animation_sample(const s2_animation* animation, size_t index, float time,
                              float* out_world_matrices, size_t capacity_floats, s2_error* error);

/* Root motion of an AnimGraph2 clip. Frame count is 0 when the clip
 * carries none; at() returns the interpolated transform; delta() returns
 * the motion between two times with the translation expressed in the
 * start rotation's space (ValveResourceFormat GetDelta semantics, loop
 * aware). Rotation is an xyzw quaternion. */
S2_API s2_result s2_animation_root_motion_frame_count(const s2_animation* animation, size_t clip_index,
                                               uint32_t* out, s2_error* error);
S2_API s2_result s2_animation_root_motion_at(const s2_animation* animation, size_t clip_index, float time,
                                      float out_position[3], float out_rotation[4], s2_error* error);
S2_API s2_result s2_animation_root_motion_delta(const s2_animation* animation, size_t clip_index,
                                         float from_time, float to_time, float out_position[3],
                                         float out_rotation[4], s2_error* error);

/* Flex/morph channel values written by a clip at `time`: one callback per
 * named element (element names come from the AGRP decode key). */
typedef void (*s2_animation_morph_value_callback)(const char* element_name, float value, void* user);
S2_API s2_result s2_animation_sample_morph_values(const s2_animation* animation, size_t clip_index, float time,
                                           s2_animation_morph_value_callback callback, void* user,
                                           s2_error* error);

/* Clip metadata. Legacy (ANIM) clips carry events and activities;
 * AnimGraph2 clips carry float curves and sync events. Accessors return 0 or
 * S2_ERR_NOT_FOUND for the other kind. */
typedef struct s2_animation_event_view {
    const char* name; /* borrowed */
    int32_t frame;
    int32_t end_frame; /* -1 when the event has no window */
    float cycle;
    float duration;
    const char* options; /* borrowed, may be empty */
} s2_animation_event_view;

S2_API size_t s2_animation_event_count(const s2_animation* animation, size_t clip_index);
S2_API s2_result s2_animation_event_at(const s2_animation* animation, size_t clip_index,
                                      size_t event_index, s2_animation_event_view* out, s2_error* error);

typedef struct s2_animation_activity_view {
    const char* name; /* borrowed */
    int32_t activity;
    int32_t flags;
    int32_t weight;
} s2_animation_activity_view;

S2_API size_t s2_animation_activity_count(const s2_animation* animation, size_t clip_index);
S2_API s2_result s2_animation_activity_at(const s2_animation* animation, size_t clip_index,
                                         size_t activity_index, s2_animation_activity_view* out,
                                         s2_error* error);

typedef struct s2_float_curve_view {
    const char* name;     /* borrowed */
    const float* values;  /* borrowed, one per frame */
    size_t value_count;
} s2_float_curve_view;

S2_API size_t s2_animation_float_curve_count(const s2_animation* animation, size_t clip_index);
S2_API s2_result s2_animation_float_curve_at(const s2_animation* animation, size_t clip_index,
                                            size_t curve_index, s2_float_curve_view* out,
                                            s2_error* error);

typedef struct s2_sync_event_view {
    const char* id; /* borrowed */
    float start_time;
    float duration;
} s2_sync_event_view;

S2_API size_t s2_animation_sync_event_count(const s2_animation* animation, size_t clip_index);
S2_API s2_result s2_animation_sync_event_at(const s2_animation* animation, size_t clip_index,
                                           size_t event_index, s2_sync_event_view* out,
                                           s2_error* error);

/* Samples a sequence: blends its referenced clips by fetch weights at the
 * given pose parameters, then applies its bone mask over the bind pose. */
S2_API s2_result s2_animation_sample_sequence(const s2_animation* animation, size_t index, float time, float pose0,
                                       float pose1, float* out_world_matrices, size_t capacity_floats,
                                       s2_error* error);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LIBS2_S2_ANIMATION_H */
