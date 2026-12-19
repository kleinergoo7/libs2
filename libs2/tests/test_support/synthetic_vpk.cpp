#include "synthetic_vpk.h"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <unistd.h>

namespace test_support {

namespace {

std::atomic<uint32_t> g_counter{0};

void append_u16(std::vector<uint8_t>& out, uint16_t value)
{
    out.push_back(static_cast<uint8_t>(value & 0xFF));
    out.push_back(static_cast<uint8_t>((value >> 8) & 0xFF));
}

void append_u32(std::vector<uint8_t>& out, uint32_t value)
{
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<uint8_t>((value >> (8 * i)) & 0xFF));
    }
}

void append_string(std::vector<uint8_t>& out, const std::string& value)
{
    out.insert(out.end(), value.begin(), value.end());
    out.push_back(0);
}

void write_file(const std::filesystem::path& path, const std::vector<uint8_t>& data)
{
    std::ofstream stream(path, std::ios::binary | std::ios::trunc);
    if (!stream) {
        throw std::runtime_error("cannot write " + path.string());
    }
    stream.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
}

} // namespace

SyntheticVpk::SyntheticVpk(std::string name, uint32_t version)
    : name_(std::move(name)), version_(version)
{
    directory_ = std::filesystem::temp_directory_path() /
                 ("libs2_vpk_test_" + std::to_string(::getpid()) + "_" + std::to_string(g_counter++));
    std::filesystem::create_directories(directory_);
}

SyntheticVpk::~SyntheticVpk()
{
    std::error_code error;
    std::filesystem::remove_all(directory_, error);
}

void SyntheticVpk::add_file(std::string path, std::vector<uint8_t> data, uint16_t preload, uint16_t archive)
{
    Item item;
    item.path = std::move(path);
    item.data = std::move(data);
    item.preload = preload;
    item.archive = archive;
    items_.push_back(std::move(item));
}

std::filesystem::path SyntheticVpk::write()
{
    // Archive index -> file contents; offsets of each item's tail.
    std::map<uint16_t, std::vector<uint8_t>> archive_data;
    std::vector<uint32_t> offsets(items_.size(), 0);

    for (size_t i = 0; i < items_.size(); ++i) {
        const Item& item = items_[i];
        if (item.archive == 0x7fff) {
            continue;
        }
        auto& data = archive_data[item.archive];
        offsets[i] = static_cast<uint32_t>(data.size());
        data.insert(data.end(), item.data.begin() + item.preload, item.data.end());
    }

    for (const auto& [index, data] : archive_data) {
        char suffix[16];
        std::snprintf(suffix, sizeof(suffix), "_%03u.vpk", static_cast<unsigned>(index));
        write_file(directory_ / (name_ + suffix), data);
    }

    // Group entries the way the VPK tree requires: extension, directory,
    // filename.
    struct Key {
        std::string extension;
        std::string directory;
        std::string filename;
    };
    std::map<std::tuple<std::string, std::string, std::string>, size_t> grouped;
    std::vector<Key> keys(items_.size());

    for (size_t i = 0; i < items_.size(); ++i) {
        std::string path = items_[i].path;
        std::string directory;
        const size_t slash = path.find_last_of('/');
        if (slash != std::string::npos) {
            directory = path.substr(0, slash);
            path = path.substr(slash + 1);
        } else {
            directory = " "; // root directory as written by Valve's tools
        }
        std::string extension = " ";
        const size_t dot = path.find_last_of('.');
        if (dot != std::string::npos) {
            extension = path.substr(dot + 1);
            path = path.substr(0, dot);
        }
        keys[i] = Key{extension, directory, path};
        grouped.emplace(std::make_tuple(extension, directory, path), i);
    }

    std::vector<uint8_t> tree;
    std::string current_extension;
    std::string current_directory;
    bool first = true;

    for (const auto& [key, index] : grouped) {
        const auto& [extension, directory, filename] = key;
        if (first || extension != current_extension) {
            if (!first) {
                tree.push_back(0); // end of directories
                tree.push_back(0); // end of filenames for the last directory
            }
            append_string(tree, extension);
            current_extension = extension;
            current_directory.clear();
            first = false;
        }
        if (directory != current_directory) {
            if (!current_directory.empty()) {
                tree.push_back(0); // end of filenames
            }
            append_string(tree, directory);
            current_directory = directory;
        }
        append_string(tree, filename);

        const Item& item = items_[index];
        const uint32_t offset =
            item.archive == 0x7fff ? static_cast<uint32_t>(tree.size()) : offsets[index];
        // For embedded entries the offset is patched below: it is relative to
        // the end of the tree, which is not known yet, so store a placeholder.
        append_u32(tree, 0); // crc32
        append_u16(tree, item.preload);
        append_u16(tree, item.archive);
        append_u32(tree, offset);
        append_u32(tree, static_cast<uint32_t>(item.data.size() - item.preload));
        append_u16(tree, 0xFFFF);
        tree.insert(tree.end(), item.data.begin(), item.data.begin() + item.preload);
    }
    if (!first) {
        tree.push_back(0);
        tree.push_back(0);
    }
    tree.push_back(0);

    // Embedded data follows the tree in the directory file.
    std::vector<uint8_t> embedded;
    std::map<std::string, uint32_t> embedded_offsets;
    for (const Item& item : items_) {
        if (item.archive == 0x7fff) {
            embedded_offsets[item.path] = static_cast<uint32_t>(embedded.size());
            embedded.insert(embedded.end(), item.data.begin() + item.preload, item.data.end());
        }
    }

    // Patch embedded entry offsets now that the tree size is final.
    // Re-walk the tree the same way it was written.
    {
        size_t position = 0;
        auto read_string = [&]() -> std::string {
            const size_t start = position;
            while (position < tree.size() && tree[position] != 0) {
                ++position;
            }
            std::string value(reinterpret_cast<const char*>(tree.data()) + start, position - start);
            ++position;
            return value;
        };
        std::string extension = read_string();
        while (!extension.empty()) {
            std::string directory = read_string();
            while (!directory.empty()) {
                std::string filename = read_string();
                while (!filename.empty()) {
                    const size_t entry_start = position;
                    uint32_t offset = 0;
                    std::memcpy(&offset, tree.data() + position + 8, 4);
                    const uint16_t archive = static_cast<uint16_t>(tree[position + 6] | (tree[position + 7] << 8));
                    const uint16_t preload = static_cast<uint16_t>(tree[position + 4] | (tree[position + 5] << 8));
                    if (archive == 0x7fff) {
                        std::string path;
                        if (directory != " ") {
                            path += directory + "/";
                        }
                        path += filename;
                        if (extension != " ") {
                            path += "." + extension;
                        }
                        const uint32_t absolute = embedded_offsets.at(path);
                        std::memcpy(tree.data() + position + 8, &absolute, 4);
                    }
                    (void)entry_start;
                    position += 18 + preload;
                    filename = read_string();
                }
                directory = read_string();
            }
            extension = read_string();
        }
    }

    std::vector<uint8_t> dir_file;
    if (version_ == 1) {
        append_u32(dir_file, 0x55AA1234u);
        append_u32(dir_file, 1);
        append_u32(dir_file, static_cast<uint32_t>(tree.size()));
    } else {
        append_u32(dir_file, 0x55AA1234u);
        append_u32(dir_file, 2);
        append_u32(dir_file, static_cast<uint32_t>(tree.size()));
        append_u32(dir_file, static_cast<uint32_t>(embedded.size()));
        append_u32(dir_file, 0);
        append_u32(dir_file, 0);
        append_u32(dir_file, 0);
    }
    dir_file.insert(dir_file.end(), tree.begin(), tree.end());
    dir_file.insert(dir_file.end(), embedded.begin(), embedded.end());

    const std::filesystem::path dir_path = directory_ / (name_ + "_dir.vpk");
    write_file(dir_path, dir_file);
    return dir_path;
}

} // namespace test_support
