/*
 * libs2 - independent Source 2 asset loading library
 * Runtime byte cache with LRU eviction.
 *
 * Thread-safe. Keys are asset paths; values are opaque byte strings (for
 * example raw VPK file contents) copied in and out.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef LIBS2_S2_CACHE_H
#define LIBS2_S2_CACHE_H

#include <libs2/s2_core.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct s2_cache s2_cache;

/* Creates a cache holding at most `capacity_bytes` of payload. */
S2_API s2_result s2_cache_create(size_t capacity_bytes, s2_cache** out, s2_error* error);

/* Caches are reference counted. s2_asset_source_set_cache() retains the
 * cache it is given; s2_cache_free() releases one reference and destroys
 * the cache when the last one goes away. */
S2_API void s2_cache_retain(s2_cache* cache);
S2_API void s2_cache_free(s2_cache* cache);

/* Stores a copy of `data` under `key`, replacing any previous entry and
 * marking it most-recently-used. Evicts least-recently-used entries until
 * the total fits the capacity. Fails if the single entry exceeds capacity. */
S2_API s2_result s2_cache_put(s2_cache* cache, const char* key, const void* data, size_t size, s2_error* error);

/* Copies the entry for `key` into `out` (caller frees with s2_buffer_free())
 * and marks it most-recently-used. */
S2_API s2_result s2_cache_get(const s2_cache* cache, const char* key, s2_buffer* out, s2_error* error);

S2_API bool s2_cache_contains(const s2_cache* cache, const char* key);
S2_API s2_result s2_cache_remove(s2_cache* cache, const char* key, s2_error* error);

S2_API size_t s2_cache_entry_count(const s2_cache* cache);
S2_API size_t s2_cache_total_bytes(const s2_cache* cache);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LIBS2_S2_CACHE_H */
