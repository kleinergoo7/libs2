/*
 * libs2 - independent Source 2 asset loading library
 * Compiled resource containers ("*_c" files).
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef LIBS2_S2_RESOURCE_H
#define LIBS2_S2_RESOURCE_H

#include <libs2/s2_core.h>
#include <libs2/s2_kv3.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct s2_resource s2_resource;

/* FourCC block types, stored little endian. */
#define S2_BLOCK_RERL 0x4C524552u /* 'RERL' */
#define S2_BLOCK_RED2 0x32444552u /* 'RED2' */
#define S2_BLOCK_DATA 0x41544144u /* 'DATA' */
#define S2_BLOCK_VBIB 0x42494256u /* 'VBIB' */
#define S2_BLOCK_MDAT 0x5441444Du /* 'MDAT' */
#define S2_BLOCK_MVTX 0x5854564Du /* 'MVTX' */
#define S2_BLOCK_MIDX 0x5844494Du /* 'MIDX' */
#define S2_BLOCK_ANIM 0x4D494E41u /* 'ANIM' */
#define S2_BLOCK_ASEQ 0x51455341u /* 'ASEQ' */
#define S2_BLOCK_AGRAPH 0x50524741u /* 'AGRP' */
#define S2_BLOCK_CTRL 0x4C525443u /* 'CTRL' */
#define S2_BLOCK_INSG 0x47534E49u /* 'INSG' */
#define S2_BLOCK_PHYS 0x53594850u /* 'PHYS' */
#define S2_BLOCK_MRPH 0x4850524Du /* 'MRPH' */

/* A borrowed view of one block. Valid while the resource is alive. */
typedef struct s2_block_view {
    uint32_t type;
    uint64_t offset; /* offset of the block within the resource data */
    const uint8_t* data;
    size_t size;
} s2_block_view;

/* Parses a compiled resource from memory. The data is copied, so the caller
 * may release its buffer afterwards. `name` is optional and used in errors. */
S2_API s2_result s2_resource_from_memory(const void* data, size_t size, const char* name, s2_resource** out,
                                  s2_error* error);

/* Resources are reference counted. s2_model_from_resource() retains the
 * resource it is given; s2_resource_retain() lets other owners do the same. */
S2_API void s2_resource_retain(s2_resource* resource);
S2_API void s2_resource_release(s2_resource* resource);

/* Header version (always 12 for supported files) and resource file version. */
S2_API uint16_t s2_resource_header_version(const s2_resource* resource);
S2_API uint16_t s2_resource_file_version(const s2_resource* resource);

/* Size declared in the header. For textures this excludes the streaming mip
 * data that follows it, so it can be smaller than the input. */
S2_API uint32_t s2_resource_declared_size(const s2_resource* resource);

/* Total number of bytes held by the resource (declared size plus any
 * streaming tail that was part of the input). */
S2_API size_t s2_resource_data_size(const s2_resource* resource);

/* Borrowed view of an arbitrary byte range of the resource data. */
S2_API s2_result s2_resource_slice(const s2_resource* resource, uint64_t offset, size_t size, s2_slice* out,
                            s2_error* error);

S2_API uint32_t s2_resource_block_count(const s2_resource* resource);
S2_API s2_result s2_resource_block_at(const s2_resource* resource, uint32_t index, s2_block_view* out,
                               s2_error* error);
S2_API s2_result s2_resource_find_block(const s2_resource* resource, uint32_t type, s2_block_view* out,
                                 s2_error* error);

/* External resource references from the RERL block. */
typedef struct s2_external_ref {
    uint64_t id;
    const char* name; /* owned by the resource */
} s2_external_ref;

S2_API size_t s2_resource_external_ref_count(const s2_resource* resource);
S2_API s2_result s2_resource_external_ref_at(const s2_resource* resource, size_t index, s2_external_ref* out,
                                      s2_error* error);

/* Parses the DATA block as KV3 when it is one. Returns S2_ERR_UNSUPPORTED when
 * the DATA block is not KV3 (for example for textures). */
S2_API s2_result s2_resource_data_kv3(const s2_resource* resource, s2_kv3** out, s2_error* error);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LIBS2_S2_RESOURCE_H */
