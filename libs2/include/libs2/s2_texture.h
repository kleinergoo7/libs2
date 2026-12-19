/*
 * libs2 - independent Source 2 asset loading library
 * Source 2 texture (VTex) decoding.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef LIBS2_S2_TEXTURE_H
#define LIBS2_S2_TEXTURE_H

#include <libs2/s2_core.h>
#include <libs2/s2_resource.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct s2_texture s2_texture;

/* Parses the texture header from a compiled texture resource. The texture
 * keeps its own copy of the mip data, so the resource may be released
 * afterwards. */
S2_API s2_result s2_texture_from_resource(const s2_resource* resource, s2_texture** out, s2_error* error);

S2_API void s2_texture_free(s2_texture* texture);

S2_API uint32_t s2_texture_width(const s2_texture* texture);
S2_API uint32_t s2_texture_height(const s2_texture* texture);
S2_API uint32_t s2_texture_depth(const s2_texture* texture);
S2_API uint32_t s2_texture_mip_count(const s2_texture* texture);
/* Numeric VTex format (see docs/formats.md). */
S2_API uint32_t s2_texture_format(const s2_texture* texture);

/* Decodes one mip level to tightly packed RGBA8. The caller owns `out` and
 * must release it with s2_buffer_free(). For cube maps and texture arrays the
 * slices (or faces) are concatenated. Returns S2_ERR_UNSUPPORTED for formats
 * that are not implemented yet. */
S2_API s2_result s2_texture_decode_rgba8(const s2_texture* texture, uint32_t mip, s2_buffer* out,
                                  s2_error* error);

/* Same as s2_texture_decode_rgba8() but also reports the decoded image
 * dimensions. For raw-image formats (PNG/JPEG/WebP carried) these come from
 * the image itself and can differ from the texture header. Optional outputs
 * may be NULL. */
S2_API s2_result s2_texture_decode_rgba8_ex(const s2_texture* texture, uint32_t mip, s2_buffer* out,
                                    uint32_t* out_width, uint32_t* out_height, s2_error* error);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LIBS2_S2_TEXTURE_H */
