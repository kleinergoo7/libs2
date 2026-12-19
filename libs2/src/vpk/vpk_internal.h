// SPDX-License-Identifier: MIT
#pragma once

#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace s2::vpk {

constexpr uint32_t kMagic = 0x55AA1234u;
constexpr uint16_t kDirectoryArchiveIndex = 0x7FFFu;
constexpr size_t kDefaultMaxOpenArchives = 64;

// One file inside a VPK.
struct Entry {
    std::string path;          // normalized lookup path (lowercase, '/')
    std::string original_path; // path as stored in the archive
    uint32_t crc32 = 0;
    uint16_t archive_index = 0;
    uint32_t offset = 0;
    uint32_t length = 0;
    std::vector<uint8_t> preload;
};

// A read-only archive file accessed with pread(), so reads from multiple
// threads do not share a file position.
class Archive {
public:
    explicit Archive(const std::filesystem::path& path);
    ~Archive();

    Archive(const Archive&) = delete;
    Archive& operator=(const Archive&) = delete;

    [[nodiscard]] uint64_t size() const { return size_; }
    void read_exact(uint64_t offset, void* out, size_t size) const;
    size_t read_some(uint64_t offset, void* out, size_t size) const;

private:
    int fd_ = -1;
    uint64_t size_ = 0;
};

// Lowercases and converts backslashes to forward slashes.
std::string normalize_path(std::string_view path);

// Same, into a caller buffer (must hold path.size() bytes). Returns a view.
std::string_view normalize_path_into(std::string_view path, char* buffer);

// Heterogeneous lookup so queries do not allocate.
struct PathHash {
    using is_transparent = void;
    size_t operator()(std::string_view value) const noexcept
    {
        return std::hash<std::string_view>{}(value);
    }
};

struct PathEqual {
    using is_transparent = void;
    bool operator()(std::string_view a, std::string_view b) const noexcept { return a == b; }
};

class VpkFile {
public:
    // Opens a VPK directory file. Throws s2::Error on failure.
    static std::unique_ptr<VpkFile> open(const std::filesystem::path& dir_path);
    ~VpkFile();

    VpkFile(const VpkFile&) = delete;
    VpkFile& operator=(const VpkFile&) = delete;

    // Returns the entry for a path, or nullptr. Path matching is
    // case-insensitive.
    [[nodiscard]] const Entry* find(std::string_view path) const;

    // Entries whose path starts with `prefix`, sorted by path.
    [[nodiscard]] std::vector<const Entry*> list(std::string_view prefix) const;

    // Reads the full contents of an entry.
    [[nodiscard]] std::vector<uint8_t> read(const Entry& entry) const;
    [[nodiscard]] std::vector<uint8_t> read_file(std::string_view path) const;

    [[nodiscard]] uint32_t version() const { return version_; }
    [[nodiscard]] size_t entry_count() const { return entries_.size(); }
    // Distinct chunk archives (excluding data embedded in the directory file).
    [[nodiscard]] uint32_t archive_count() const { return archive_count_; }

private:
    VpkFile() = default;

    struct ArchiveSlot {
        std::shared_ptr<Archive> archive;
        uint64_t last_use = 0;
    };

    std::shared_ptr<Archive> archive_for(uint16_t index) const;
    std::filesystem::path chunk_path(uint16_t index) const;
    void parse_tree(const std::vector<uint8_t>& tree);

    std::filesystem::path dir_path_;
    std::filesystem::path chunk_base_;
    uint32_t version_ = 0;
    uint32_t header_size_ = 0;
    uint32_t tree_size_ = 0;
    uint64_t embedded_data_offset_ = 0;

    std::unique_ptr<Archive> dir_archive_;
    std::unordered_map<std::string, Entry, PathHash, PathEqual> entries_;

    mutable std::mutex archives_mutex_;
    mutable std::unordered_map<uint16_t, ArchiveSlot> archives_;
    mutable uint64_t archive_use_counter_ = 0;
    size_t max_open_archives_ = kDefaultMaxOpenArchives;
    uint32_t archive_count_ = 0;
};

} // namespace s2::vpk
