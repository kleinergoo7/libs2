/*
 * libs2 - independent Source 2 asset loading library
 * Core C ABI: versioning, error handling, memory and buffers.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef LIBS2_S2_CORE_H
#define LIBS2_S2_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Symbol visibility for shared-library builds. */
#if defined(_WIN32) && defined(LIBS2_SHARED)
#  if defined(LIBS2_EXPORTS)
#    define S2_API __declspec(dllexport)
#  else
#    define S2_API __declspec(dllimport)
#  endif
#elif defined(__GNUC__) && defined(LIBS2_SHARED)
#  define S2_API __attribute__((visibility("default")))
#else
#  define S2_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ABI version of the headers in this build. Check it before crossing a
 * shared-library boundary built at a different time. */
#define S2_ABI_VERSION 1u

typedef enum s2_result {
    S2_OK = 0,
    S2_ERR_UNKNOWN = -1,
    S2_ERR_INVALID_ARGUMENT = -2,
    S2_ERR_IO = -3,
    S2_ERR_NOT_FOUND = -4,
    S2_ERR_OUT_OF_MEMORY = -5,
    S2_ERR_PARSE = -6,
    S2_ERR_UNSUPPORTED = -7,
    S2_ERR_BOUNDS = -8,
    S2_ERR_THREAD = -9
} s2_result;

/* Filled in by functions that can fail. `message` is always NUL terminated. */
typedef struct s2_error {
    s2_result code;
    char message[512];
} s2_error;

/* An owned byte buffer returned by the library. Release with
 * s2_buffer_free(). Never free `data` directly. */
typedef struct s2_buffer {
    uint8_t* data;
    size_t size;
} s2_buffer;

/* A borrowed byte range. Valid only while the owning handle is alive. */
typedef struct s2_slice {
    const uint8_t* data;
    size_t size;
} s2_slice;

/*
 * Optional allocator hook. When installed it is used for buffers that the
 * library hands back to the caller (s2_buffer). All callbacks must be set.
 * Passing NULL to s2_set_allocator restores the default (malloc/free).
 */
typedef struct s2_allocator {
    void* (*alloc)(void* user, size_t size, size_t align);
    void* (*realloc)(void* user, void* ptr, size_t old_size, size_t new_size, size_t align);
    void (*free_fn)(void* user, void* ptr, size_t size, size_t align);
    void* user;
} s2_allocator;

/* Returns S2_ABI_VERSION of this build. */
S2_API uint32_t s2_abi_version(void);

/* Returns a static version string such as "0.1.0". */
S2_API const char* s2_version_string(void);

/* Installs or clears the allocator used for caller-owned buffers.
 * The allocator is copied. It must remain valid while any s2_buffer
 * allocated through it is still alive. */
S2_API s2_result s2_set_allocator(const s2_allocator* allocator, s2_error* error);

/* Copies the error recorded on the calling thread by the last failing call. */
S2_API void s2_get_last_error(s2_error* error);

/* Clears the error recorded on the calling thread. */
S2_API void s2_clear_last_error(void);

/* Frees a buffer returned by the library and zeroes it. */
S2_API void s2_buffer_free(s2_buffer* buffer);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* LIBS2_S2_CORE_H */
