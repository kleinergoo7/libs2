// SPDX-License-Identifier: MIT
// Compiled resource container reader. Layout follows ValveResourceFormat's
// Resource.cs (MIT, ValveResourceFormat contributors).
#include "resource_internal.h"

#include "core/core_internal.h"

#include <cstring>

namespace s2::resource {

namespace {

uint32_t read_u32(const uint8_t* data)
{
    uint32_t value = 0;
    std::memcpy(&value, data, 4);
    return value;
}

uint16_t read_u16(const uint8_t* data)
{
    uint16_t value = 0;
    std::memcpy(&value, data, 2);
    return value;
}

uint64_t read_u64(const uint8_t* data)
{
    uint64_t value = 0;
    std::memcpy(&value, data, 8);
    return value;
}

} // namespace

std::unique_ptr<Resource> Resource::parse(std::vector<uint8_t> data, std::string name)
{
    auto resource = std::unique_ptr<Resource>(new Resource());
    resource->data_ = std::move(data);
    resource->name_ = std::move(name);

    const std::vector<uint8_t>& bytes = resource->data_;
    const auto where = [&] { return resource->name_.empty() ? std::string() : " in '" + resource->name_ + "'"; };

    if (bytes.size() < 16) {
        fail_parse("resource is too small to contain a header" + where());
    }

    resource->declared_size_ = read_u32(bytes.data());
    resource->header_version_ = read_u16(bytes.data() + 4);
    resource->file_version_ = read_u16(bytes.data() + 6);
    const uint32_t block_offset = read_u32(bytes.data() + 8);
    const uint32_t block_count = read_u32(bytes.data() + 12);

    if (resource->header_version_ != kKnownHeaderVersion) {
        fail(S2_ERR_UNSUPPORTED, "unsupported resource header version " +
                                    std::to_string(resource->header_version_) + where());
    }
    if (resource->declared_size_ > bytes.size()) {
        fail_parse("resource declares " + std::to_string(resource->declared_size_) +
                   " bytes but only " + std::to_string(bytes.size()) + " were provided" + where());
    }
    if (block_offset < 8) {
        fail_parse("resource block offset is invalid" + where());
    }

    // The block directory starts 8 bytes after the prefix fields, offset by
    // blockOffset (which is relative to the end of the first 8 bytes).
    const uint64_t directory = 8ull + block_offset;
    if (directory > bytes.size()) {
        fail_parse("resource block directory is outside the file" + where());
    }
    if (static_cast<uint64_t>(block_count) * 12ull > bytes.size() - directory) {
        fail_parse("resource block count exceeds the file" + where());
    }

    resource->blocks_.reserve(block_count);
    for (uint32_t i = 0; i < block_count; ++i) {
        const uint64_t entry = directory + static_cast<uint64_t>(i) * 12;
        const uint32_t type = read_u32(bytes.data() + entry);
        const uint32_t relative = read_u32(bytes.data() + entry + 4);
        const uint32_t size = read_u32(bytes.data() + entry + 8);
        const uint64_t offset = entry + 4 + relative;
        if (offset > bytes.size() || size > bytes.size() - offset) {
            fail_parse("resource block " + std::to_string(i) + " is outside the file" + where());
        }
        resource->blocks_.push_back(Block{type, offset, size});
    }

    if (const Block* external = resource->find_block(S2_BLOCK_RERL)) {
        resource->parse_external_references(*external);
    }

    return resource;
}

const Block* Resource::find_block(uint32_t type) const
{
    for (const Block& block : blocks_) {
        if (block.type == type) {
            return &block;
        }
    }
    return nullptr;
}

std::span<const uint8_t> Resource::block_data(const Block& block) const
{
    return std::span<const uint8_t>(data_.data() + block.offset, static_cast<size_t>(block.size));
}

void Resource::parse_external_references(const Block& block)
{
    const auto data = block_data(block);
    const auto where = [&] { return name_.empty() ? std::string() : " in '" + name_ + "'"; };

    if (data.size() < 8) {
        fail_parse("RERL block is too small" + where());
    }
    const uint32_t offset = read_u32(data.data());
    const uint32_t count = read_u32(data.data() + 4);
    if (count == 0) {
        return;
    }

    // Entries are 16 bytes each: id, string offset, padding. Offsets are
    // relative to the field holding them.
    const uint64_t entries = offset;
    if (entries > data.size() || static_cast<uint64_t>(count) * 16ull > data.size() - entries) {
        fail_parse("RERL entry list is outside the block" + where());
    }

    external_references_.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        const uint64_t entry = entries + static_cast<uint64_t>(i) * 16;
        ExternalReference reference;
        reference.id = read_u64(data.data() + entry);
        const int32_t string_offset = static_cast<int32_t>(read_u32(data.data() + entry + 8));
        if (string_offset != 0) {
            const int64_t string_position = static_cast<int64_t>(entry) + 8 + string_offset;
            if (string_position < 0 || static_cast<uint64_t>(string_position) >= data.size()) {
                fail_parse("RERL string offset is outside the block" + where());
            }
            const char* start = reinterpret_cast<const char*>(data.data() + string_position);
            const size_t max_length = data.size() - static_cast<size_t>(string_position);
            const size_t length = strnlen(start, max_length);
            if (length == max_length) {
                fail_parse("RERL string is not terminated" + where());
            }
            reference.name.assign(start, length);
        }
        external_references_.push_back(std::move(reference));
    }
}

} // namespace s2::resource
