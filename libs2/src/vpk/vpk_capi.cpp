// SPDX-License-Identifier: MIT
#include <libs2/s2_vpk.h>

#include "core/core_internal.h"
#include "vpk_internal.h"

#include <new>

struct s2_vpk {
    uint32_t magic = s2::kMagicVpk;
    std::unique_ptr<s2::vpk::VpkFile> file;
};

namespace {

s2_vpk* check_handle(const s2_vpk* vpk)
{
    if (vpk == nullptr || vpk->magic != s2::kMagicVpk) {
        s2::fail(S2_ERR_INVALID_ARGUMENT, "invalid s2_vpk handle");
    }
    return const_cast<s2_vpk*>(vpk);
}

} // namespace

extern "C" {

s2_result s2_vpk_open(const char* dir_vpk_path, s2_vpk** out, s2_error* error)
{
    return s2::guard(error, [&] {
        if (dir_vpk_path == nullptr || out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "s2_vpk_open requires a path and an output handle");
        }
        *out = nullptr;
        auto handle = std::make_unique<s2_vpk>();
        handle->file = s2::vpk::VpkFile::open(std::filesystem::path(dir_vpk_path));
        *out = handle.release();
    });
}

void s2_vpk_close(s2_vpk* vpk)
{
    if (vpk == nullptr) {
        return;
    }
    if (vpk->magic != s2::kMagicVpk) {
        return;
    }
    vpk->magic = 0;
    delete vpk;
}

uint32_t s2_vpk_version(const s2_vpk* vpk)
{
    try {
        return check_handle(vpk)->file->version();
    } catch (...) {
        return 0;
    }
}

uint32_t s2_vpk_archive_count(const s2_vpk* vpk)
{
    try {
        return check_handle(vpk)->file->archive_count();
    } catch (...) {
        return 0;
    }
}

size_t s2_vpk_entry_count(const s2_vpk* vpk)
{
    try {
        return check_handle(vpk)->file->entry_count();
    } catch (...) {
        return 0;
    }
}

s2_result s2_vpk_find_entry(const s2_vpk* vpk, const char* path, s2_vpk_entry_info* out, s2_error* error)
{
    return s2::guard(error, [&] {
        s2_vpk* handle = check_handle(vpk);
        if (path == nullptr || out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "s2_vpk_find_entry requires a path and an output struct");
        }
        const auto* entry = handle->file->find(path);
        if (entry == nullptr) {
            s2::fail(S2_ERR_NOT_FOUND, "file not found in VPK: " + std::string(path));
        }
        out->size = entry->preload.size() + entry->length;
        out->crc32 = entry->crc32;
        out->archive_index = entry->archive_index;
        out->offset = entry->offset;
        out->length = entry->length;
        out->preload_size = static_cast<uint32_t>(entry->preload.size());
    });
}

s2_result s2_vpk_read_file(const s2_vpk* vpk, const char* path, s2_buffer* out, s2_error* error)
{
    return s2::guard(error, [&] {
        s2_vpk* handle = check_handle(vpk);
        if (path == nullptr || out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "s2_vpk_read_file requires a path and an output buffer");
        }
        *out = s2_buffer{};
        std::vector<uint8_t> contents = handle->file->read_file(path);
        s2_buffer buffer = s2::alloc_buffer(contents.size());
        if (!contents.empty()) {
            std::memcpy(buffer.data, contents.data(), contents.size());
        }
        *out = buffer;
    });
}

s2_result s2_vpk_list(const s2_vpk* vpk, const char* prefix, s2_vpk_list_callback callback, void* user,
                      s2_error* error)
{
    return s2::guard(error, [&] {
        s2_vpk* handle = check_handle(vpk);
        if (callback == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "s2_vpk_list requires a callback");
        }
        const std::vector<const s2::vpk::Entry*> entries = handle->file->list(prefix == nullptr ? "" : prefix);
        for (const auto* entry : entries) {
            callback(entry->original_path.c_str(), entry->preload.size() + entry->length, user);
        }
    });
}

} // extern "C"
