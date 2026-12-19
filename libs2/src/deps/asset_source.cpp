// SPDX-License-Identifier: MIT
#include <libs2/s2_asset_source.h>

#include "core/core_internal.h"
#include <libs2/s2_vpk.h>

#include <cstring>
#include <memory>
#include <string>

namespace {

constexpr uint32_t kMagic = 0x53524153u; // "S2AS"

bool ends_with_compiled(const std::string& path)
{
    return path.size() >= 2 && path.compare(path.size() - 2, 2, "_c") == 0;
}

std::string check_and_normalize(const s2_asset_source* source, const char* path);

} // namespace

struct s2_asset_source {
    uint32_t magic = kMagic;
    s2_vpk* vpk = nullptr;
};

namespace {

s2_asset_source* check_handle(const s2_asset_source* source)
{
    if (source == nullptr || source->magic != kMagic) {
        s2::fail(S2_ERR_INVALID_ARGUMENT, "invalid s2_asset_source handle");
    }
    return const_cast<s2_asset_source*>(source);
}

bool entry_exists(const s2_asset_source* source, const std::string& path)
{
    s2_vpk_entry_info info{};
    s2_error error{};
    return s2_vpk_find_entry(source->vpk, path.c_str(), &info, &error) == S2_OK;
}

std::string resolve_or_fail(const s2_asset_source* source, const std::string& path)
{
    if (entry_exists(source, path)) {
        return path;
    }
    if (!ends_with_compiled(path)) {
        const std::string compiled = path + "_c";
        if (entry_exists(source, compiled)) {
            return compiled;
        }
    }
    s2::fail(S2_ERR_NOT_FOUND, "asset not found: " + path);
}

std::string check_and_normalize(const s2_asset_source* source, const char* path)
{
    (void)check_handle(source);
    if (path == nullptr || path[0] == '\0') {
        s2::fail(S2_ERR_INVALID_ARGUMENT, "asset path must not be empty");
    }
    std::string result(path);
    for (char& c : result) {
        if (c == '\\') {
            c = '/';
        }
    }
    return result;
}

void write_resolved(const std::string& resolved, char* buffer, size_t capacity)
{
    if (resolved.size() + 1 > capacity) {
        s2::fail(S2_ERR_BOUNDS, "asset path buffer is too small");
    }
    std::memcpy(buffer, resolved.c_str(), resolved.size() + 1);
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
        const s2_result result = s2_vpk_open(dir_vpk_path, &source->vpk, error);
        if (result != S2_OK) {
            s2::fail(result, error != nullptr ? error->message : "cannot open VPK");
        }
        *out = source.release();
    });
}

void s2_asset_source_free(s2_asset_source* source)
{
    if (source == nullptr || source->magic != kMagic) {
        return;
    }
    source->magic = 0;
    s2_vpk_close(source->vpk);
    delete source;
}

bool s2_asset_source_exists(const s2_asset_source* source, const char* path)
{
    try {
        const std::string normalized = check_and_normalize(source, path);
        return entry_exists(source, normalized) ||
               (!ends_with_compiled(normalized) && entry_exists(source, normalized + "_c"));
    } catch (...) {
        return false;
    }
}

s2_result s2_asset_source_resolve(const s2_asset_source* source, const char* path, char* buffer,
                                  size_t capacity, s2_error* error)
{
    return s2::guard(error, [&] {
        check_handle(source);
        if (buffer == nullptr || capacity == 0) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "resolve requires an output buffer");
        }
        buffer[0] = '\0';
        const std::string normalized = check_and_normalize(source, path);
        write_resolved(resolve_or_fail(source, normalized), buffer, capacity);
    });
}

s2_result s2_asset_source_read(const s2_asset_source* source, const char* path, s2_buffer* out,
                               s2_error* error)
{
    return s2::guard(error, [&] {
        check_handle(source);
        if (out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "read requires an output buffer");
        }
        *out = s2_buffer{};
        const std::string normalized = check_and_normalize(source, path);
        const std::string resolved = resolve_or_fail(source, normalized);
        const s2_result result = s2_vpk_read_file(source->vpk, resolved.c_str(), out, error);
        if (result != S2_OK) {
            s2::fail(result, error != nullptr ? error->message : "asset read failed");
        }
    });
}

} // extern "C"
