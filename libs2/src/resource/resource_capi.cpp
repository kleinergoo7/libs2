// SPDX-License-Identifier: MIT
#include <libs2/s2_resource.h>

#include "core/core_internal.h"
#include "kv3/kv3_internal.h"
#include "resource_internal.h"

#include <atomic>
#include <cstring>
#include <memory>

namespace s2 {
constexpr uint32_t kMagicResource = 0x53523253u; // "S2RS"
}

struct s2_resource {
    uint32_t magic = s2::kMagicResource;
    std::atomic<uint32_t> references{1};
    std::unique_ptr<s2::resource::Resource> impl;
};

namespace s2::resource {

Resource& get(s2_resource* handle)
{
    if (handle == nullptr || handle->magic != s2::kMagicResource || handle->impl == nullptr) {
        fail(S2_ERR_INVALID_ARGUMENT, "invalid s2_resource handle");
    }
    return *handle->impl;
}

} // namespace s2::resource

namespace {

s2_resource* check_handle(const s2_resource* resource)
{
    if (resource == nullptr || resource->magic != s2::kMagicResource) {
        s2::fail(S2_ERR_INVALID_ARGUMENT, "invalid s2_resource handle");
    }
    return const_cast<s2_resource*>(resource);
}

void fill_block(const s2::resource::Block& block, const s2::resource::Resource& resource, s2_block_view& out)
{
    const auto data = resource.block_data(block);
    out.type = block.type;
    out.offset = block.offset;
    out.data = data.data();
    out.size = data.size();
}

} // namespace

extern "C" {

s2_result s2_resource_from_memory(const void* data, size_t size, const char* name, s2_resource** out,
                                  s2_error* error)
{
    return s2::guard(error, [&] {
        if (data == nullptr || out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "s2_resource_from_memory requires data and an output handle");
        }
        *out = nullptr;
        std::vector<uint8_t> bytes(static_cast<const uint8_t*>(data),
                                   static_cast<const uint8_t*>(data) + size);
        auto handle = std::make_unique<s2_resource>();
        handle->impl = s2::resource::Resource::parse(std::move(bytes), name != nullptr ? name : "");
        *out = handle.release();
    });
}

void s2_resource_retain(s2_resource* resource)
{
    if (resource == nullptr || resource->magic != s2::kMagicResource) {
        return;
    }
    resource->references.fetch_add(1, std::memory_order_relaxed);
}

void s2_resource_release(s2_resource* resource)
{
    if (resource == nullptr || resource->magic != s2::kMagicResource) {
        return;
    }
    if (resource->references.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        resource->magic = 0;
        delete resource;
    }
}

uint16_t s2_resource_header_version(const s2_resource* resource)
{
    try {
        return s2::resource::get(check_handle(resource)).header_version();
    } catch (...) {
        return 0;
    }
}

uint16_t s2_resource_file_version(const s2_resource* resource)
{
    try {
        return s2::resource::get(check_handle(resource)).file_version();
    } catch (...) {
        return 0;
    }
}

uint32_t s2_resource_declared_size(const s2_resource* resource)
{
    try {
        return s2::resource::get(check_handle(resource)).declared_size();
    } catch (...) {
        return 0;
    }
}

size_t s2_resource_data_size(const s2_resource* resource)
{
    try {
        return s2::resource::get(check_handle(resource)).data_size();
    } catch (...) {
        return 0;
    }
}

s2_result s2_resource_slice(const s2_resource* resource, uint64_t offset, size_t size, s2_slice* out,
                            s2_error* error)
{
    return s2::guard(error, [&] {
        auto& impl = s2::resource::get(check_handle(resource));
        if (out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "s2_resource_slice requires an output slice");
        }
        if (offset > impl.data_size() || size > impl.data_size() - offset) {
            s2::fail(S2_ERR_BOUNDS, "resource slice is outside the data");
        }
        out->data = impl.raw_data().data() + offset;
        out->size = size;
    });
}

uint32_t s2_resource_block_count(const s2_resource* resource){
    try {
        return static_cast<uint32_t>(s2::resource::get(check_handle(resource)).blocks().size());
    } catch (...) {
        return 0;
    }
}

s2_result s2_resource_block_at(const s2_resource* resource, uint32_t index, s2_block_view* out,
                               s2_error* error)
{
    return s2::guard(error, [&] {
        auto& impl = s2::resource::get(check_handle(resource));
        if (out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "s2_resource_block_at requires an output block");
        }
        if (index >= impl.blocks().size()) {
            s2::fail(S2_ERR_BOUNDS, "resource block index out of range");
        }
        fill_block(impl.blocks()[index], impl, *out);
    });
}

s2_result s2_resource_find_block(const s2_resource* resource, uint32_t type, s2_block_view* out,
                                 s2_error* error)
{
    return s2::guard(error, [&] {
        auto& impl = s2::resource::get(check_handle(resource));
        if (out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "s2_resource_find_block requires an output block");
        }
        const auto* block = impl.find_block(type);
        if (block == nullptr) {
            s2::fail(S2_ERR_NOT_FOUND, "resource has no block of the requested type");
        }
        fill_block(*block, impl, *out);
    });
}

size_t s2_resource_external_ref_count(const s2_resource* resource)
{
    try {
        return s2::resource::get(check_handle(resource)).external_references().size();
    } catch (...) {
        return 0;
    }
}

s2_result s2_resource_external_ref_at(const s2_resource* resource, size_t index, s2_external_ref* out,
                                      s2_error* error)
{
    return s2::guard(error, [&] {
        auto& impl = s2::resource::get(check_handle(resource));
        if (out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "s2_resource_external_ref_at requires an output struct");
        }
        if (index >= impl.external_references().size()) {
            s2::fail(S2_ERR_BOUNDS, "external reference index out of range");
        }
        const auto& reference = impl.external_references()[index];
        out->id = reference.id;
        out->name = reference.name.c_str();
    });
}

s2_result s2_resource_data_kv3(const s2_resource* resource, s2_kv3** out, s2_error* error)
{
    return s2::guard(error, [&] {
        auto& impl = s2::resource::get(check_handle(resource));
        if (out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "s2_resource_data_kv3 requires an output handle");
        }
        *out = nullptr;
        const auto* data_block = impl.find_block(S2_BLOCK_DATA);
        if (data_block == nullptr) {
            s2::fail(S2_ERR_NOT_FOUND, "resource has no DATA block");
        }
        const auto data = impl.block_data(*data_block);
        if (!s2::kv3::is_text(data.data(), data.size())) {
            const uint32_t magic = data.size() >= 4 ? (uint32_t(data[0]) | (uint32_t(data[1]) << 8) |
                                                      (uint32_t(data[2]) << 16) | (uint32_t(data[3]) << 24))
                                                   : 0;
            if ((magic & 0xFFFFFF00u) != 0x4B563300u && magic != 0x03564B56u) {
                s2::fail(S2_ERR_UNSUPPORTED, "resource DATA block is not KV3");
            }
        }
        if (s2::kv3::is_text(data.data(), data.size())) {
            s2_kv3* document = nullptr;
            s2_error kv3_error{};
            const s2_result result = s2_kv3_parse_text(
                reinterpret_cast<const char*>(data.data()), data.size(), &document, &kv3_error);
            if (result != S2_OK) {
                s2::fail(result, kv3_error.message);
            }
            *out = document;
        } else {
            s2_kv3* document = nullptr;
            s2_error kv3_error{};
            const s2_result result = s2_kv3_parse_binary(data.data(), data.size(), &document, &kv3_error);
            if (result != S2_OK) {
                s2::fail(result, kv3_error.message);
            }
            *out = document;
        }    });
}

} // extern "C"
