/*
 * libs2 - independent Source 2 asset loading library
 * VPK archive access (VPK version 1 and 2).
 *
 * All read functions are thread-safe: they use position-independent reads on
 * the archive files. A handle must not be closed while another thread is using
 * it.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef LIBS2_S2_VPK_H
#define LIBS2_S2_VPK_H

#include <libs2/s2_core.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct s2_vpk s2_vpk;

typedef struct s2_vpk_entry_info {
    uint64_t size;          /* total file size (preload + archive data) */
    uint32_t crc32;
    uint16_t archive_index; /* 0x7fff means the directory file itself */
    uint32_t offset;
    uint32_t length;
    uint32_t preload_size;
} s2_vpk_entry_info;

/* Opens a VPK directory file, for example ".../csgo/pak01_dir.vpk".
 * Chunk archives are opened lazily on first use. */
S2_API s2_result s2_vpk_open(const char* dir_vpk_path, s2_vpk** out, s2_error* error);

/* Closes the archive and all lazily opened chunk files. No other thread may
 * be inside a call on this handle at the same time. */
S2_API void s2_vpk_close(s2_vpk* vpk);

S2_API uint32_t s2_vpk_version(const s2_vpk* vpk);
S2_API size_t s2_vpk_entry_count(const s2_vpk* vpk);

/* Number of distinct chunk archives referenced by the directory file. */
S2_API uint32_t s2_vpk_archive_count(const s2_vpk* vpk);

/* Looks up an entry. Paths are case-insensitive and accept '/' or '\\'. */
S2_API s2_result s2_vpk_find_entry(const s2_vpk* vpk, const char* path, s2_vpk_entry_info* out, s2_error* error);

/* Reads a whole file into memory. The caller owns `out` and must release it
 * with s2_buffer_free(). */
S2_API s2_result s2_vpk_read_file(const s2_vpk* vpk, const char* path, s2_buffer* out, s2_error* error);

/* Enumerates entries whose path starts with `prefix` (case-insensitive).
 * Pass an empty string or NULL to enumerate everything. The callback runs on
 * the calling thread. */
typedef void (*s2_vpk_list_callback)(const char* path, uint64_t size, void* user);
S2_API s2_result s2_vpk_list(const s2_vpk* vpk, const char* prefix, s2_vpk_list_callback callback, void* user,
                      s2_error* error);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LIBS2_S2_VPK_H */
