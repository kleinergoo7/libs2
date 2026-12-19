// SPDX-License-Identifier: MIT
#include "vpk_internal.h"

#include "core/core_internal.h"

#include <algorithm>
#include <set>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

namespace s2::vpk {

namespace {

constexpr size_t kEntryMetadataSize = 18; // crc32, preload, archive, offset, length, terminator
constexpr size_t kHeaderV1Size = 12;
constexpr size_t kHeaderV2Size = 28;

uint32_t read_u32(const uint8_t* data)
{
    return static_cast<uint32_t>(data[0]) | (static_cast<uint32_t>(data[1]) << 8) |
           (static_cast<uint32_t>(data[2]) << 16) | (static_cast<uint32_t>(data[3]) << 24);
}

uint16_t read_u16(const uint8_t* data)
{
    return static_cast<uint16_t>(static_cast<uint16_t>(data[0]) | (static_cast<uint16_t>(data[1]) << 8));
}

std::string_view read_cstring(const std::vector<uint8_t>& tree, size_t& position)
{
    const size_t start = position;
    while (position < tree.size() && tree[position] != 0) {
        ++position;
    }
    if (position >= tree.size()) {
        fail_parse("VPK directory tree contains an unterminated string");
    }
    const std::string_view value(reinterpret_cast<const char*>(tree.data()) + start, position - start);
    ++position; // skip NUL
    return value;
}

} // namespace

namespace {

// Shared normalization helper: writes into `out` (which must hold
// path.size() bytes) and returns the used length.
size_t normalize_path_impl(std::string_view path, char* out)
{
    size_t length = 0;
    for (char ch : path) {
        const char normalized =
            ch == '\\' ? '/' : static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
        // Collapse duplicate separators and strip a leading slash so that
        // "/materials/x" and "materials//x" both resolve.
        if (normalized == '/' && (length == 0 || out[length - 1] == '/')) {
            continue;
        }
        out[length++] = normalized;
    }
    return length;
}

} // namespace

std::string normalize_path(std::string_view path)
{
    std::string out(path.size(), '\0');
    out.resize(normalize_path_impl(path, out.data()));
    return out;
}

std::string_view normalize_path_into(std::string_view path, char* buffer)
{
    return std::string_view(buffer, normalize_path_impl(path, buffer));
}

Archive::Archive(const std::filesystem::path& path)
{
    fd_ = ::open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd_ < 0) {
        fail(S2_ERR_IO, "cannot open archive '" + path.string() + "': " + std::strerror(errno));
    }
    struct stat st {};
    if (::fstat(fd_, &st) != 0) {
        const int error = errno;
        ::close(fd_);
        fd_ = -1;
        fail(S2_ERR_IO, "cannot stat archive '" + path.string() + "': " + std::strerror(error));
    }
    size_ = static_cast<uint64_t>(st.st_size);
}

Archive::~Archive()
{
    if (fd_ >= 0) {
        ::close(fd_);
    }
}

size_t Archive::read_some(uint64_t offset, void* out, size_t size) const
{
    auto* buffer = static_cast<uint8_t*>(out);
    size_t done = 0;
    while (done < size) {
        const ssize_t result = ::pread(fd_, buffer + done, size - done, static_cast<off_t>(offset + done));
        if (result < 0) {
            if (errno == EINTR) {
                continue;
            }
            fail(S2_ERR_IO, std::string("archive read failed: ") + std::strerror(errno));
        }
        if (result == 0) {
            break;
        }
        done += static_cast<size_t>(result);
    }
    return done;
}

void Archive::read_exact(uint64_t offset, void* out, size_t size) const
{
    const size_t read = read_some(offset, out, size);
    if (read != size) {
        fail_bounds("unexpected end of archive while reading " + std::to_string(size) + " bytes at offset " +
                    std::to_string(offset) + " (read " + std::to_string(read) + ")");
    }
}

std::unique_ptr<VpkFile> VpkFile::open(const std::filesystem::path& dir_path)
{
    auto file = std::unique_ptr<VpkFile>(new VpkFile());
    file->dir_path_ = dir_path;
    file->dir_archive_ = std::make_unique<Archive>(dir_path);

    uint8_t header[kHeaderV2Size] = {};
    if (file->dir_archive_->size() < kHeaderV1Size) {
        fail_parse("VPK file is too small to contain a header");
    }
    file->dir_archive_->read_exact(0, header, kHeaderV1Size);

    if (read_u32(header) != kMagic) {
        fail_parse("not a VPK file (bad magic)");
    }
    file->version_ = read_u32(header + 4);
    file->tree_size_ = read_u32(header + 8);

    if (file->version_ == 1) {
        file->header_size_ = static_cast<uint32_t>(kHeaderV1Size);
    } else if (file->version_ == 2) {
        if (file->dir_archive_->size() < kHeaderV2Size) {
            fail_parse("VPK version 2 header is truncated");
        }
        file->dir_archive_->read_exact(0, header, kHeaderV2Size);
        file->header_size_ = static_cast<uint32_t>(kHeaderV2Size);
    } else {
        fail(S2_ERR_UNSUPPORTED, "unsupported VPK version " + std::to_string(file->version_));
    }

    if (file->tree_size_ > file->dir_archive_->size() - file->header_size_) {
        fail_parse("VPK directory tree is larger than the file");
    }

    std::vector<uint8_t> tree(file->tree_size_);
    file->dir_archive_->read_exact(file->header_size_, tree.data(), tree.size());
    file->parse_tree(tree);

    file->embedded_data_offset_ = static_cast<uint64_t>(file->header_size_) + file->tree_size_;

    // Derive the chunk base name: "pak01_dir.vpk" -> "pak01", "foo.vpk" -> "foo".
    std::string filename = dir_path.filename().string();
    std::string lower = filename;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    constexpr std::string_view dir_suffix = "_dir.vpk";
    constexpr std::string_view vpk_suffix = ".vpk";
    if (lower.size() >= dir_suffix.size() && lower.ends_with(dir_suffix)) {
        filename.resize(filename.size() - dir_suffix.size());
    } else if (lower.size() >= vpk_suffix.size() && lower.ends_with(vpk_suffix)) {
        filename.resize(filename.size() - vpk_suffix.size());
    }
    file->chunk_base_ = dir_path.parent_path() / filename;

    return file;
}

VpkFile::~VpkFile() = default;

void VpkFile::parse_tree(const std::vector<uint8_t>& tree)
{
    size_t position = 0;
    while (true) {
        const std::string_view type = read_cstring(tree, position);
        if (type.empty()) {
            break;
        }
        while (true) {
            const std::string_view directory = read_cstring(tree, position);
            if (directory.empty()) {
                break;
            }
            while (true) {
                const std::string_view filename = read_cstring(tree, position);
                if (filename.empty()) {
                    break;
                }
                if (tree.size() - position < kEntryMetadataSize) {
                    fail_parse("VPK directory tree ends in the middle of an entry");
                }
                const uint8_t* metadata = tree.data() + position;
                position += kEntryMetadataSize;

                Entry entry;
                entry.crc32 = read_u32(metadata);
                const uint16_t preload_size = read_u16(metadata + 4);
                entry.archive_index = read_u16(metadata + 6);
                entry.offset = read_u32(metadata + 8);
                entry.length = read_u32(metadata + 12);
                const uint16_t terminator = read_u16(metadata + 16);
                if (terminator != 0xFFFF) {
                    fail_parse("VPK entry has an invalid terminator");
                }

                std::string full;
                // Root directory is stored as "" or " ".
                if (!(directory.size() == 1 && directory[0] == ' ')) {
                    full.append(directory);
                    full.push_back('/');
                }
                full.append(filename);
                // No extension is stored as a single space.
                if (!(type.size() == 1 && type[0] == ' ')) {
                    full.push_back('.');
                    full.append(type);
                }

                entry.original_path = full;
                entry.path = normalize_path(full);

                if (preload_size > 0) {
                    if (tree.size() - position < preload_size) {
                        fail_parse("VPK directory tree ends in the middle of preload data");
                    }
                    entry.preload.assign(tree.begin() + static_cast<ptrdiff_t>(position),
                                         tree.begin() + static_cast<ptrdiff_t>(position + preload_size));
                    position += preload_size;
                }

                // Keep the first entry for a path; duplicates are not expected
                // in Source 2 packages.
                entries_.try_emplace(entry.path, std::move(entry));
            }
        }
    }

    std::set<uint16_t> archives;
    for (const auto& [path, entry] : entries_) {
        (void)path;
        if (entry.archive_index != kDirectoryArchiveIndex) {
            archives.insert(entry.archive_index);
        }
    }
    archive_count_ = static_cast<uint32_t>(archives.size());
}

const Entry* VpkFile::find(std::string_view path) const
{
    // Avoid an allocation for typical paths; fall back for long ones.
    char scratch[512];
    std::string owned;
    std::string_view normalized;
    if (path.size() <= sizeof(scratch)) {
        normalized = normalize_path_into(path, scratch);
    } else {
        owned = normalize_path(path);
        normalized = owned;
    }
    const auto it = entries_.find(normalized);
    return it == entries_.end() ? nullptr : &it->second;
}

std::vector<const Entry*> VpkFile::list(std::string_view prefix) const
{
    const std::string normalized = normalize_path(prefix);
    std::vector<const Entry*> result;
    for (const auto& [key, entry] : entries_) {
        if (normalized.empty() || key.starts_with(normalized)) {
            result.push_back(&entry);
        }
    }
    std::sort(result.begin(), result.end(),
              [](const Entry* a, const Entry* b) { return a->path < b->path; });
    return result;
}

std::filesystem::path VpkFile::chunk_path(uint16_t index) const
{
    char suffix[16];
    std::snprintf(suffix, sizeof(suffix), "_%03u.vpk", static_cast<unsigned>(index));
    return std::filesystem::path(chunk_base_.string() + suffix);
}

std::shared_ptr<Archive> VpkFile::archive_for(uint16_t index) const
{
    std::lock_guard lock(archives_mutex_);
    const auto it = archives_.find(index);
    if (it != archives_.end()) {
        it->second.last_use = ++archive_use_counter_;
        return it->second.archive;
    }

    if (archives_.size() >= max_open_archives_) {
        auto oldest = archives_.begin();
        for (auto candidate = archives_.begin(); candidate != archives_.end(); ++candidate) {
            if (candidate->second.last_use < oldest->second.last_use) {
                oldest = candidate;
            }
        }
        archives_.erase(oldest);
    }

    auto archive = std::make_shared<Archive>(chunk_path(index));
    archives_.emplace(index, ArchiveSlot{archive, ++archive_use_counter_});
    return archive;
}

std::vector<uint8_t> VpkFile::read(const Entry& entry) const
{
    const size_t total = entry.preload.size() + static_cast<size_t>(entry.length);
    std::vector<uint8_t> result(total);

    if (!entry.preload.empty()) {
        std::memcpy(result.data(), entry.preload.data(), entry.preload.size());
    }
    if (entry.length == 0) {
        return result;
    }

    uint8_t* destination = result.data() + entry.preload.size();
    if (entry.archive_index == kDirectoryArchiveIndex) {
        const uint64_t absolute = embedded_data_offset_ + entry.offset;
        if (absolute + entry.length > dir_archive_->size()) {
            fail_bounds("VPK entry points outside the directory file");
        }
        dir_archive_->read_exact(absolute, destination, entry.length);
    } else {
        const auto archive = archive_for(entry.archive_index);
        if (static_cast<uint64_t>(entry.offset) + entry.length > archive->size()) {
            fail_bounds("VPK entry points outside archive " + std::to_string(entry.archive_index));
        }
        archive->read_exact(entry.offset, destination, entry.length);
    }
    return result;
}

std::vector<uint8_t> VpkFile::read_file(std::string_view path) const
{
    const Entry* entry = find(path);
    if (entry == nullptr) {
        fail(S2_ERR_NOT_FOUND, "file not found in VPK: " + std::string(path));
    }
    return read(*entry);
}

} // namespace s2::vpk
