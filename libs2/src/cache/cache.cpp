// SPDX-License-Identifier: MIT
#include <libs2/s2_cache.h>

#include "core/core_internal.h"

#include <atomic>
#include <cstring>
#include <list>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

constexpr uint32_t kMagic = 0x53434353u; // "SCCS"

struct Entry {
    std::vector<uint8_t> bytes;
    std::list<std::string>::iterator lru_position;
};

struct CacheImpl {
    size_t capacity_bytes = 0;
    size_t total_bytes = 0;
    std::list<std::string> lru; // front = most recently used
    std::unordered_map<std::string, Entry> entries;
    mutable std::mutex mutex;
};

} // namespace

struct s2_cache {
    uint32_t magic = kMagic;
    std::atomic<uint32_t> references{1};
    CacheImpl impl;
};

namespace {

s2_cache* check_handle(const s2_cache* cache)
{
    if (cache == nullptr || cache->magic != kMagic) {
        s2::fail(S2_ERR_INVALID_ARGUMENT, "invalid s2_cache handle");
    }
    return const_cast<s2_cache*>(cache);
}

void touch(CacheImpl& impl, std::unordered_map<std::string, Entry>::iterator it)
{
    impl.lru.splice(impl.lru.begin(), impl.lru, it->second.lru_position);
}

void evict_to_fit(CacheImpl& impl)
{
    while (impl.total_bytes > impl.capacity_bytes && !impl.lru.empty()) {
        const std::string victim = impl.lru.back();
        impl.lru.pop_back();
        auto it = impl.entries.find(victim);
        if (it != impl.entries.end()) {
            impl.total_bytes -= it->second.bytes.size();
            impl.entries.erase(it);
        }
    }
}

} // namespace

extern "C" {

s2_result s2_cache_create(size_t capacity_bytes, s2_cache** out, s2_error* error)
{
    return s2::guard(error, [&] {
        if (out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "s2_cache_create requires an output handle");
        }
        if (capacity_bytes == 0) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "cache capacity must be greater than zero");
        }
        *out = nullptr;
        auto cache = std::make_unique<s2_cache>();
        cache->impl.capacity_bytes = capacity_bytes;
        *out = cache.release();
    });
}

void s2_cache_retain(s2_cache* cache)
{
    if (cache == nullptr || cache->magic != kMagic) {
        return;
    }
    cache->references.fetch_add(1, std::memory_order_relaxed);
}

void s2_cache_free(s2_cache* cache)
{
    if (cache == nullptr || cache->magic != kMagic) {
        return;
    }
    if (cache->references.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        cache->magic = 0;
        delete cache;
    }
}

s2_result s2_cache_put(s2_cache* cache, const char* key, const void* data, size_t size, s2_error* error)
{
    return s2::guard(error, [&] {
        s2_cache* handle = check_handle(cache);
        if (key == nullptr || key[0] == '\0' || (data == nullptr && size > 0)) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "cache put requires a key and data");
        }
        if (size > handle->impl.capacity_bytes) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "cache entry is larger than the cache capacity");
        }
        std::vector<uint8_t> copy;
        if (size > 0) {
            copy.assign(static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + size);
        }
        std::lock_guard lock(handle->impl.mutex);
        CacheImpl& impl = handle->impl;

        auto existing = impl.entries.find(key);
        if (existing != impl.entries.end()) {
            const size_t old_size = existing->second.bytes.size();
            existing->second.bytes = std::move(copy);
            impl.total_bytes = impl.total_bytes - old_size + size;
            touch(impl, existing);
        } else {
            Entry entry;
            entry.bytes = std::move(copy);
            impl.lru.push_front(key);
            entry.lru_position = impl.lru.begin();
            impl.entries.emplace(key, std::move(entry));
            impl.total_bytes += size;
        }
        evict_to_fit(impl);
    });
}

s2_result s2_cache_get(const s2_cache* cache, const char* key, s2_buffer* out, s2_error* error)
{
    return s2::guard(error, [&] {
        s2_cache* handle = check_handle(cache);
        if (key == nullptr || out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "cache get requires a key and output buffer");
        }
        *out = s2_buffer{};
        std::lock_guard lock(handle->impl.mutex);
        CacheImpl& impl = handle->impl;
        auto it = impl.entries.find(key);
        if (it == impl.entries.end()) {
            s2::fail(S2_ERR_NOT_FOUND, std::string("cache miss: ") + key);
        }
        touch(impl, it);
        s2_buffer buffer = s2::alloc_buffer(it->second.bytes.size());
        if (!it->second.bytes.empty()) {
            std::memcpy(buffer.data, it->second.bytes.data(), it->second.bytes.size());
        }
        *out = buffer;
    });
}

bool s2_cache_contains(const s2_cache* cache, const char* key)
{
    try {
        const s2_cache* handle = check_handle(cache);
        if (key == nullptr) {
            return false;
        }
        std::lock_guard lock(handle->impl.mutex);
        return handle->impl.entries.contains(key);
    } catch (...) {
        return false;
    }
}

s2_result s2_cache_remove(s2_cache* cache, const char* key, s2_error* error)
{
    return s2::guard(error, [&] {
        s2_cache* handle = check_handle(cache);
        if (key == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "cache remove requires a key");
        }
        std::lock_guard lock(handle->impl.mutex);
        CacheImpl& impl = handle->impl;
        auto it = impl.entries.find(key);
        if (it == impl.entries.end()) {
            s2::fail(S2_ERR_NOT_FOUND, std::string("cache has no entry: ") + key);
        }
        impl.lru.erase(it->second.lru_position);
        impl.total_bytes -= it->second.bytes.size();
        impl.entries.erase(it);
    });
}

size_t s2_cache_entry_count(const s2_cache* cache)
{
    try {
        const s2_cache* handle = check_handle(cache);
        std::lock_guard lock(handle->impl.mutex);
        return handle->impl.entries.size();
    } catch (...) {
        return 0;
    }
}

size_t s2_cache_total_bytes(const s2_cache* cache)
{
    try {
        const s2_cache* handle = check_handle(cache);
        std::lock_guard lock(handle->impl.mutex);
        return handle->impl.total_bytes;
    } catch (...) {
        return 0;
    }
}

} // extern "C"
