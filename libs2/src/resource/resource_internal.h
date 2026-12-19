// SPDX-License-Identifier: MIT
#pragma once

#include <libs2/s2_resource.h>

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace s2::resource {

constexpr uint16_t kKnownHeaderVersion = 12;

struct Block {
    uint32_t type = 0;
    uint64_t offset = 0;
    uint64_t size = 0;
};

struct ExternalReference {
    uint64_t id = 0;
    std::string name;
};

class Resource {
public:
    // Throws s2::Error on malformed input.
    static std::unique_ptr<Resource> parse(std::vector<uint8_t> data, std::string name);

    [[nodiscard]] uint32_t declared_size() const { return declared_size_; }
    [[nodiscard]] uint16_t header_version() const { return header_version_; }
    [[nodiscard]] uint16_t file_version() const { return file_version_; }
    [[nodiscard]] size_t data_size() const { return data_.size(); }
    [[nodiscard]] std::span<const uint8_t> raw_data() const { return data_; }

    [[nodiscard]] const std::vector<Block>& blocks() const { return blocks_; }
    [[nodiscard]] const Block* find_block(uint32_t type) const;
    [[nodiscard]] std::span<const uint8_t> block_data(const Block& block) const;

    [[nodiscard]] const std::vector<ExternalReference>& external_references() const
    {
        return external_references_;
    }

    [[nodiscard]] const std::string& name() const { return name_; }

private:
    void parse_external_references(const Block& block);

    std::vector<uint8_t> data_;
    std::string name_;
    uint32_t declared_size_ = 0;
    uint16_t header_version_ = 0;
    uint16_t file_version_ = 0;
    std::vector<Block> blocks_;
    std::vector<ExternalReference> external_references_;
};

// Accessor used by other modules through the C handle.
Resource& get(s2_resource* handle);

} // namespace s2::resource
