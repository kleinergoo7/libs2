// SPDX-License-Identifier: MIT
#include "core_internal.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <new>

#ifndef LIBS2_VERSION
#define LIBS2_VERSION "0.1.0"
#endif

namespace {

thread_local s2_error g_last_error{};

constexpr size_t kBufferHeaderSize = 64;
constexpr uint64_t kBufferMagic = 0x534232425546ll;  // "S2BUF"

struct BufferHeader {
    uint64_t magic;
    s2_allocator allocator;
    size_t size;
    size_t align;
};

static_assert(sizeof(BufferHeader) <= kBufferHeaderSize);

void* default_alloc(void*, size_t size, size_t align)
{
    if (align <= alignof(std::max_align_t)) {
        return std::malloc(size);
    }
    void* ptr = nullptr;
    if (posix_memalign(&ptr, align, size) != 0) {
        return nullptr;
    }
    return ptr;
}

void* default_realloc(void*, void* ptr, size_t, size_t new_size, size_t)
{
    return std::realloc(ptr, new_size);
}

void default_free(void*, void* ptr, size_t, size_t)
{
    std::free(ptr);
}

struct AllocatorState {
    std::mutex mutex;
    s2_allocator allocator{default_alloc, default_realloc, default_free, nullptr};
};

AllocatorState& allocator_state()
{
    static AllocatorState state;
    return state;
}

s2_allocator current_allocator()
{
    auto& state = allocator_state();
    std::lock_guard lock(state.mutex);
    return state.allocator;
}

} // namespace

namespace s2 {

void fill_error(s2_error* out, s2_result code, std::string_view message) noexcept
{
    g_last_error.code = code;
    size_t length = message.size();
    if (length >= sizeof(g_last_error.message)) {
        length = sizeof(g_last_error.message) - 1;
    }
    if (length > 0) {
        std::memcpy(g_last_error.message, message.data(), length);
    }
    g_last_error.message[length] = '\0';

    if (out != nullptr) {
        *out = g_last_error;
    }
}

void clear_last_error() noexcept
{
    g_last_error = s2_error{};
}

s2_buffer alloc_buffer(size_t size)
{
    s2_buffer buffer{nullptr, 0};
    if (size == 0) {
        return buffer;
    }

    const s2_allocator allocator = current_allocator();
    constexpr size_t kAlign = alignof(std::max_align_t);
    const size_t total = kBufferHeaderSize + size;
    auto* base = static_cast<uint8_t*>(allocator.alloc(allocator.user, total, kAlign));
    if (base == nullptr) {
        throw Error(S2_ERR_OUT_OF_MEMORY, "failed to allocate buffer");
    }

    auto* header = reinterpret_cast<BufferHeader*>(base);
    header->magic = kBufferMagic;
    header->allocator = allocator;
    header->size = size;
    header->align = kAlign;

    buffer.data = base + kBufferHeaderSize;
    buffer.size = size;
    return buffer;
}

void free_buffer(s2_buffer* buffer) noexcept
{
    if (buffer == nullptr || buffer->data == nullptr) {
        return;
    }
    auto* header = reinterpret_cast<BufferHeader*>(buffer->data - kBufferHeaderSize);
    if (header->magic == kBufferMagic) {
        const s2_allocator allocator = header->allocator;
        const size_t size = header->size;
        const size_t align = header->align;
        header->magic = 0;
        allocator.free_fn(allocator.user, header, kBufferHeaderSize + size, align);
    }
    buffer->data = nullptr;
    buffer->size = 0;
}

} // namespace s2

extern "C" {

uint32_t s2_abi_version(void)
{
    return S2_ABI_VERSION;
}

const char* s2_version_string(void)
{
    return LIBS2_VERSION;
}

s2_result s2_set_allocator(const s2_allocator* allocator, s2_error* error)
{
    return s2::guard(error, [&] {
        if (allocator == nullptr) {
            auto& state = allocator_state();
            std::lock_guard lock(state.mutex);
            state.allocator = s2_allocator{default_alloc, default_realloc, default_free, nullptr};
            return;
        }
        if (allocator->alloc == nullptr || allocator->realloc == nullptr || allocator->free_fn == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "allocator callbacks must all be set");
        }
        auto& state = allocator_state();
        std::lock_guard lock(state.mutex);
        state.allocator = *allocator;
    });
}

void s2_get_last_error(s2_error* error)
{
    if (error == nullptr) {
        return;
    }
    *error = g_last_error;
}

void s2_clear_last_error(void)
{
    s2::clear_last_error();
}

void s2_buffer_free(s2_buffer* buffer)
{
    s2::free_buffer(buffer);
}

} // extern "C"
