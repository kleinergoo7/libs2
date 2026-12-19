/*
 * libs2 - independent Source 2 asset loading library
 * KeyValues3 (KV3) text and binary parsing.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef LIBS2_S2_KV3_H
#define LIBS2_S2_KV3_H

#include <libs2/s2_core.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct s2_kv3 s2_kv3;

typedef enum s2_kv3_type {
    S2_KV3_NULL = 0,
    S2_KV3_BOOL = 1,
    S2_KV3_INT = 2,
    S2_KV3_UINT = 3,
    S2_KV3_DOUBLE = 4,
    S2_KV3_STRING = 5,
    S2_KV3_BLOB = 6,
    S2_KV3_ARRAY = 7,
    S2_KV3_OBJECT = 8
} s2_kv3_type;

/* Flags attached to a value in the document. */
typedef enum s2_kv3_flag {
    S2_KV3_FLAG_NONE = 0,
    S2_KV3_FLAG_RESOURCE = 1,
    S2_KV3_FLAG_RESOURCE_NAME = 2,
    S2_KV3_FLAG_PANORAMA = 3,
    S2_KV3_FLAG_SOUNDEVENT = 4,
    S2_KV3_FLAG_SUBCLASS = 5,
    S2_KV3_FLAG_ENTITY_NAME = 6,
    S2_KV3_FLAG_LOCALIZE = 7
} s2_kv3_flag;

/* A borrowed view of a value. It is valid while the owning s2_kv3 document is
 * alive and must not be freed. `impl` is internal. */
typedef struct s2_kv3_value {
    s2_kv3_type type;
    uint32_t flag;
    int64_t int_value;
    uint64_t uint_value;
    double double_value;
    const char* string; /* NUL terminated for S2_KV3_STRING, else NULL */
    size_t string_length;
    size_t size;    /* element count for arrays/objects, byte count for blobs */
    const void* impl;
} s2_kv3_value;

/* Parses text KV3, with or without the "<!-- kv3 ... -->" header. */
S2_API s2_result s2_kv3_parse_text(const char* text, size_t length, s2_kv3** out, s2_error* error);

/* Parses binary KV3 (versions 1-5 are recognized, version 5 is supported). */
S2_API s2_result s2_kv3_parse_binary(const void* data, size_t size, s2_kv3** out, s2_error* error);

/* Detects and parses either text or binary KV3. */
S2_API s2_result s2_kv3_parse_auto(const void* data, size_t size, s2_kv3** out, s2_error* error);

S2_API void s2_kv3_free(s2_kv3* document);

/* Returns the root value of the document. */
S2_API s2_result s2_kv3_root(const s2_kv3* document, s2_kv3_value* out, s2_error* error);

/* Object access by key (last assignment wins) or by index. */
S2_API s2_result s2_kv3_object_get(const s2_kv3* document, s2_kv3_value object, const char* key, s2_kv3_value* out,
                            s2_error* error);
S2_API s2_result s2_kv3_object_at(const s2_kv3* document, s2_kv3_value object, size_t index, const char** key,
                           s2_kv3_value* out, s2_error* error);

/* Array element access. */
S2_API s2_result s2_kv3_array_at(const s2_kv3* document, s2_kv3_value array, size_t index, s2_kv3_value* out,
                          s2_error* error);

/* Borrowed blob bytes. */
S2_API s2_result s2_kv3_blob_data(const s2_kv3* document, s2_kv3_value blob, const uint8_t** data, size_t* size,
                           s2_error* error);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LIBS2_S2_KV3_H */
