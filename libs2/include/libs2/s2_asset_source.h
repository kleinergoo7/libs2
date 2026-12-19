/*
 * libs2 - independent Source 2 asset loading library
 * Asset sources and dependency path resolution.
 *
 * An asset source resolves logical resource paths (as stored in RERL blocks
 * and material parameters, without the trailing "_c") to bytes in an
 * underlying store: a VPK directory or a loose directory tree. Reads are
 * thread-safe.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef LIBS2_S2_ASSET_SOURCE_H
#define LIBS2_S2_ASSET_SOURCE_H

#include <libs2/s2_cache.h>
#include <libs2/s2_core.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct s2_asset_source s2_asset_source;

/* Opens a VPK directory file as an asset source. */
S2_API s2_result s2_asset_source_open_vpk(const char* dir_vpk_path, s2_asset_source** out, s2_error* error);

/* Opens a loose directory tree as an asset source. Paths are resolved
 * relative to the directory; ".." components are rejected. */
S2_API s2_result s2_asset_source_open_directory(const char* directory_path, s2_asset_source** out,
                                         s2_error* error);

/* Asset sources are reference counted. Owners such as s2_map retain the
 * source they are given; s2_asset_source_free() releases one reference. */
S2_API void s2_asset_source_retain(s2_asset_source* source);
S2_API void s2_asset_source_free(s2_asset_source* source);

/* Installs an optional read cache (retained by the source; NULL clears it).
 * Resolved paths are the cache keys. Reads that miss populate the cache on
 * a best-effort basis. Safe to call concurrently with reads. */
S2_API s2_result s2_asset_source_set_cache(s2_asset_source* source, s2_cache* cache, s2_error* error);

/* True when `path` resolves in the source. `path` may omit the trailing "_c"
 * of compiled resources. */
S2_API bool s2_asset_source_exists(const s2_asset_source* source, const char* path);

/* Resolves a logical path to the actual path in the source by writing it to
 * `buffer` (NUL terminated). Returns S2_ERR_NOT_FOUND when nothing matches. */
S2_API s2_result s2_asset_source_resolve(const s2_asset_source* source, const char* path, char* buffer,
                                  size_t capacity, s2_error* error);

/* Reads a whole file. The path is resolved as in s2_asset_source_resolve().
 * The caller owns the buffer and releases it with s2_buffer_free(). */
S2_API s2_result s2_asset_source_read(const s2_asset_source* source, const char* path, s2_buffer* out,
                               s2_error* error);

/* Callback for asynchronous reads. Invoked on a worker thread with ownership
 * of `buffer`; the callback must release it with s2_buffer_free(). On failure
 * `result` is an error code and `buffer` is empty. */
typedef void (*s2_asset_read_callback)(s2_buffer buffer, s2_result result, void* user);

/* Schedules an asynchronous read on the shared worker pool. The source handle
 * may be released immediately; in-flight reads keep it alive internally. */
S2_API s2_result s2_asset_source_read_async(const s2_asset_source* source, const char* path,
                                     s2_asset_read_callback callback, void* user, s2_error* error);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LIBS2_S2_ASSET_SOURCE_H */
