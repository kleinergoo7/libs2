// Test-only writer for small synthetic VPK files. It is deliberately simple
// and lives in the tests so the library itself only ever reads VPKs.
#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace test_support {

class SyntheticVpk {
public:
    SyntheticVpk(std::string name, uint32_t version);
    ~SyntheticVpk();

    SyntheticVpk(const SyntheticVpk&) = delete;
    SyntheticVpk& operator=(const SyntheticVpk&) = delete;

    // preload bytes are stored in the directory tree, the rest in the
    // chunk archive. archive == 0x7fff stores the data in the directory file.
    void add_file(std::string path, std::vector<uint8_t> data, uint16_t preload = 0,
                  uint16_t archive = 0);

    // Writes all files and returns the path of the directory VPK.
    std::filesystem::path write();

    [[nodiscard]] const std::filesystem::path& directory() const { return directory_; }

private:
    struct Item {
        std::string path;
        std::vector<uint8_t> data;
        uint16_t preload = 0;
        uint16_t archive = 0;
    };

    std::filesystem::path directory_;
    std::string name_;
    uint32_t version_;
    std::vector<Item> items_;
};

} // namespace test_support
