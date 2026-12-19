// SPDX-License-Identifier: MIT
#include <libs2/s2_asset_source.h>

#include "core/core_internal.h"
#include <libs2/s2_vpk.h>

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <filesystem>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <functional>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <thread>
#include <vector>

namespace {

constexpr uint32_t kMagic = 0x53524153u; // "S2AS"

struct Impl {
    enum class Kind { Vpk, Directory };

    Kind kind = Kind::Vpk;
    s2_vpk* vpk = nullptr;      // owned, Vpk kind only
    std::string base_directory; // Directory kind only

    mutable std::mutex cache_mutex;
    s2_cache* cache = nullptr; // retained, guarded by cache_mutex

    ~Impl()
    {
        s2_vpk_close(vpk);
        s2_cache_free(cache);
    }

    [[nodiscard]] s2_cache* current_cache() const
    {
        std::lock_guard lock(cache_mutex);
        return cache;
    }
};

bool ends_with_compiled(const std::string& path)
{
    return path.size() >= 2 && path.compare(path.size() - 2, 2, "_c") == 0;
}

// Normalizes separators and rejects absolute paths and ".." components so a
// directory-backed source can never escape its root.
std::string normalize_path(const char* path)
{
    if (path == nullptr || path[0] == '\0') {
        s2::fail(S2_ERR_INVALID_ARGUMENT, "asset path must not be empty");
    }
    std::string result(path);
    for (char& c : result) {
        if (c == '\\') {
            c = '/';
        }
    }
    if (!result.empty() && result.front() == '/') {
        s2::fail(S2_ERR_INVALID_ARGUMENT, "asset path must be relative: " + result);
    }
    size_t segment_start = 0;
    while (segment_start <= result.size()) {
        const size_t slash = result.find('/', segment_start);
        const size_t segment_end = slash == std::string::npos ? result.size() : slash;
        if (result.compare(segment_start, segment_end - segment_start, "..") == 0) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "asset path must not contain '..': " + result);
        }
        if (slash == std::string::npos) {
            break;
        }
        segment_start = slash + 1;
    }
    return result;
}

bool vpk_entry_exists(const Impl& impl, const std::string& path)
{
    s2_vpk_entry_info info{};
    s2_error error{};
    return s2_vpk_find_entry(impl.vpk, path.c_str(), &info, &error) == S2_OK;
}

bool directory_file_exists(const Impl& impl, const std::string& path)
{
    std::ifstream stream(impl.base_directory + "/" + path, std::ios::binary | std::ios::ate);
    return stream.good();
}

bool impl_exists(const Impl& impl, const std::string& path)
{
    return impl.kind == Impl::Kind::Vpk ? vpk_entry_exists(impl, path) : directory_file_exists(impl, path);
}

std::string impl_resolve(const Impl& impl, const std::string& path)
{
    if (impl_exists(impl, path)) {
        return path;
    }
    if (!ends_with_compiled(path)) {
        const std::string compiled = path + "_c";
        if (impl_exists(impl, compiled)) {
            return compiled;
        }
    }
    s2::fail(S2_ERR_NOT_FOUND, "asset not found: " + path);
}

s2_buffer read_directory_file(const Impl& impl, const std::string& resolved)
{
    const std::string full = impl.base_directory + "/" + resolved;
    std::ifstream stream(full, std::ios::binary | std::ios::ate);
    if (!stream) {
        s2::fail(S2_ERR_IO, "cannot open asset file: " + full);
    }
    const std::streampos end = stream.tellg();
    if (end < 0) {
        s2::fail(S2_ERR_IO, "cannot size asset file: " + full);
    }
    s2_buffer buffer = s2::alloc_buffer(static_cast<size_t>(end));
    stream.seekg(0);
    if (buffer.size > 0 && !stream.read(reinterpret_cast<char*>(buffer.data),
                                        static_cast<std::streamsize>(buffer.size))) {
        s2::free_buffer(&buffer);
        s2::fail(S2_ERR_IO, "failed reading asset file: " + full);
    }
    return buffer;
}

s2_buffer backend_read(const Impl& impl, const std::string& resolved)
{
    if (impl.kind == Impl::Kind::Directory) {
        return read_directory_file(impl, resolved);
    }
    s2_buffer buffer{};
    s2_error error{};
    const s2_result result = s2_vpk_read_file(impl.vpk, resolved.c_str(), &buffer, &error);
    if (result != S2_OK) {
        s2::fail(result, error.message);
    }
    return buffer;
}

s2_buffer impl_read(const Impl& impl, const std::string& resolved)
{
    if (s2_cache* cache = impl.current_cache(); cache != nullptr) {
        s2_buffer cached{};
        s2_error cache_error{};
        if (s2_cache_get(cache, resolved.c_str(), &cached, &cache_error) == S2_OK) {
            return cached;
        }
        s2_buffer fresh = backend_read(impl, resolved);
        s2_error put_error{};
        (void)s2_cache_put(cache, resolved.c_str(), fresh.data, fresh.size, &put_error);
        return fresh;
    }
    return backend_read(impl, resolved);
}

// Shared worker pool for asynchronous reads. Lives until process exit.
struct WorkerPool {
    std::mutex mutex;
    std::condition_variable condition;
    std::queue<std::function<void()>> tasks;
    std::vector<std::thread> workers;
    bool stopping = false;

    WorkerPool()
    {
        const unsigned count = std::clamp(std::thread::hardware_concurrency(), 2u, 8u);
        for (unsigned i = 0; i < count; ++i) {
            workers.emplace_back([this] { run(); });
        }
    }

    WorkerPool(const WorkerPool&) = delete;
    WorkerPool& operator=(const WorkerPool&) = delete;

    ~WorkerPool()
    {
        {
            std::lock_guard lock(mutex);
            stopping = true;
        }
        condition.notify_all();
        for (std::thread& worker : workers) {
            worker.join();
        }
    }

    void run()
    {
        while (true) {
            std::function<void()> task;
            {
                std::unique_lock lock(mutex);
                condition.wait(lock, [this] { return stopping || !tasks.empty(); });
                if (tasks.empty()) {
                    return; // stopping and drained
                }
                task = std::move(tasks.front());
                tasks.pop();
            }
            task();
        }
    }

    void submit(std::function<void()> task)
    {
        {
            std::lock_guard lock(mutex);
            tasks.push(std::move(task));
        }
        condition.notify_one();
    }
};

WorkerPool& worker_pool()
{
    static WorkerPool pool;
    return pool;
}

} // namespace

struct s2_asset_source {
    uint32_t magic = kMagic;
    std::atomic<uint32_t> references{1};
    std::shared_ptr<Impl> impl;
};

namespace {

s2_asset_source* check_handle(const s2_asset_source* source)
{
    if (source == nullptr || source->magic != kMagic || !source->impl) {
        s2::fail(S2_ERR_INVALID_ARGUMENT, "invalid s2_asset_source handle");
    }
    return const_cast<s2_asset_source*>(source);
}

} // namespace

extern "C" {

s2_result s2_asset_source_open_vpk(const char* dir_vpk_path, s2_asset_source** out, s2_error* error)
{
    return s2::guard(error, [&] {
        if (dir_vpk_path == nullptr || out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "s2_asset_source_open_vpk requires a path and output");
        }
        *out = nullptr;
        auto source = std::make_unique<s2_asset_source>();
        source->impl = std::make_shared<Impl>();
        source->impl->kind = Impl::Kind::Vpk;
        const s2_result result = s2_vpk_open(dir_vpk_path, &source->impl->vpk, error);
        if (result != S2_OK) {
            s2::fail(result, error != nullptr ? error->message : "cannot open VPK");
        }
        *out = source.release();
    });
}

s2_result s2_asset_source_open_directory(const char* directory_path, s2_asset_source** out, s2_error* error)
{
    return s2::guard(error, [&] {
        if (directory_path == nullptr || out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "s2_asset_source_open_directory requires a path and output");
        }
        *out = nullptr;
        auto source = std::make_unique<s2_asset_source>();
        source->impl = std::make_shared<Impl>();
        source->impl->kind = Impl::Kind::Directory;
        source->impl->base_directory = directory_path;
        if (!std::filesystem::is_directory(source->impl->base_directory)) {
            s2::fail(S2_ERR_IO, std::string("not a directory: ") + directory_path);
        }
        *out = source.release();
    });
}

void s2_asset_source_retain(s2_asset_source* source)
{
    if (source == nullptr || source->magic != kMagic) {
        return;
    }
    source->references.fetch_add(1, std::memory_order_relaxed);
}

void s2_asset_source_free(s2_asset_source* source)
{
    if (source == nullptr || source->magic != kMagic) {
        return;
    }
    if (source->references.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        source->magic = 0;
        delete source; // in-flight async reads hold their own Impl reference
    }
}

s2_result s2_asset_source_set_cache(s2_asset_source* source, s2_cache* cache, s2_error* error)
{
    return s2::guard(error, [&] {
        s2_asset_source* handle = check_handle(source);
        std::lock_guard lock(handle->impl->cache_mutex);
        if (handle->impl->cache == cache) {
            return;
        }
        s2_cache_retain(cache);
        s2_cache* previous = handle->impl->cache;
        handle->impl->cache = cache;
        s2_cache_free(previous);
    });
}

bool s2_asset_source_exists(const s2_asset_source* source, const char* path)
{
    try {
        const s2_asset_source* handle = check_handle(source);
        const std::string normalized = normalize_path(path);
        return impl_exists(*handle->impl, normalized) ||
               (!ends_with_compiled(normalized) && impl_exists(*handle->impl, normalized + "_c"));
    } catch (...) {
        return false;
    }
}

s2_result s2_asset_source_resolve(const s2_asset_source* source, const char* path, char* buffer,
                                  size_t capacity, s2_error* error)
{
    return s2::guard(error, [&] {
        const s2_asset_source* handle = check_handle(source);
        if (buffer == nullptr || capacity == 0) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "resolve requires an output buffer");
        }
        buffer[0] = '\0';
        const std::string resolved = impl_resolve(*handle->impl, normalize_path(path));
        if (resolved.size() + 1 > capacity) {
            s2::fail(S2_ERR_BOUNDS, "asset path buffer is too small");
        }
        std::memcpy(buffer, resolved.c_str(), resolved.size() + 1);
    });
}

s2_result s2_asset_source_read(const s2_asset_source* source, const char* path, s2_buffer* out,
                               s2_error* error)
{
    return s2::guard(error, [&] {
        const s2_asset_source* handle = check_handle(source);
        if (out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "read requires an output buffer");
        }
        *out = s2_buffer{};
        *out = impl_read(*handle->impl, impl_resolve(*handle->impl, normalize_path(path)));
    });
}

s2_result s2_asset_source_read_async(const s2_asset_source* source, const char* path,
                                     s2_asset_read_callback callback, void* user, s2_error* error)
{
    return s2::guard(error, [&] {
        const s2_asset_source* handle = check_handle(source);
        if (callback == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "async read requires a callback");
        }
        const std::string normalized = normalize_path(path);
        std::shared_ptr<Impl> impl = handle->impl;
        worker_pool().submit([impl = std::move(impl), normalized, callback, user] {
            s2_buffer buffer{};
            s2_result result = S2_OK;
            try {
                buffer = impl_read(*impl, impl_resolve(*impl, normalized));
            } catch (const s2::Error& caught) {
                result = caught.code();
                buffer = s2_buffer{};
            } catch (...) {
                result = S2_ERR_UNKNOWN;
                buffer = s2_buffer{};
            }
            try {
                callback(buffer, result, user);
            } catch (...) {
                // A throwing callback must not kill the worker. Ownership
                // is ambiguous here, so release the buffer conservatively:
                // callbacks are documented as not throwing.
                s2::free_buffer(&buffer);
            }
        });
    });
}

} // extern "C"
