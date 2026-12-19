#include <doctest.h>
#include <libs2/s2_core.h>
#include <libs2/s2_vpk.h>

#include "synthetic_vpk.h"

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace {

std::vector<uint8_t> bytes(const std::string& text)
{
    return std::vector<uint8_t>(text.begin(), text.end());
}

std::string as_string(const s2_buffer& buffer)
{
    return std::string(reinterpret_cast<const char*>(buffer.data), buffer.size);
}

struct VpkHandle {
    s2_vpk* vpk = nullptr;
    ~VpkHandle() { s2_vpk_close(vpk); }
};

struct ListResult {
    std::vector<std::string> paths;
    std::vector<uint64_t> sizes;
};

void list_callback(const char* path, uint64_t size, void* user)
{
    auto* result = static_cast<ListResult*>(user);
    result->paths.emplace_back(path);
    result->sizes.push_back(size);
}

} // namespace

TEST_CASE("VPK v2 reads chunk archives, embedded data and preload bytes")
{
    test_support::SyntheticVpk package("pak01", 2);
    package.add_file("materials/hello.txt", bytes("hello world"), 0, 0);
    package.add_file("models/thing.vmdl_c", bytes("model-data"), 0, 1);
    package.add_file("embedded/inside.txt", bytes("embedded!"), 0, 0x7fff);
    package.add_file("preload/mixed.bin", bytes("0123456789"), 4, 2);
    const std::filesystem::path dir = package.write();

    VpkHandle handle;
    s2_error error{};
    REQUIRE(s2_vpk_open(dir.c_str(), &handle.vpk, &error) == S2_OK);
    CHECK(s2_vpk_version(handle.vpk) == 2);
    CHECK(s2_vpk_entry_count(handle.vpk) == 4);
    CHECK(s2_vpk_archive_count(handle.vpk) == 3); // archives 0, 1 and 2

    SUBCASE("case-insensitive lookup and read")
    {
        s2_vpk_entry_info info{};
        REQUIRE(s2_vpk_find_entry(handle.vpk, "MATERIALS\\Hello.TXT", &info, &error) == S2_OK);
        CHECK(info.size == 11);
        CHECK(info.preload_size == 0);
        CHECK(info.archive_index == 0);

        s2_buffer buffer{};
        REQUIRE(s2_vpk_read_file(handle.vpk, "materials/hello.txt", &buffer, &error) == S2_OK);
        CHECK(as_string(buffer) == "hello world");
        s2_buffer_free(&buffer);
    }

    SUBCASE("second chunk archive")
    {
        s2_buffer buffer{};
        REQUIRE(s2_vpk_read_file(handle.vpk, "models/thing.vmdl_c", &buffer, &error) == S2_OK);
        CHECK(as_string(buffer) == "model-data");
        s2_buffer_free(&buffer);
    }

    SUBCASE("data stored in the directory file")
    {
        s2_buffer buffer{};
        REQUIRE(s2_vpk_read_file(handle.vpk, "embedded/inside.txt", &buffer, &error) == S2_OK);
        CHECK(as_string(buffer) == "embedded!");
        s2_buffer_free(&buffer);
    }

    SUBCASE("preload bytes are prepended to archive data")
    {
        s2_buffer buffer{};
        REQUIRE(s2_vpk_read_file(handle.vpk, "preload/mixed.bin", &buffer, &error) == S2_OK);
        CHECK(as_string(buffer) == "0123456789");
        s2_buffer_free(&buffer);
    }

    SUBCASE("missing files report not found")
    {
        s2_buffer buffer{};
        CHECK(s2_vpk_read_file(handle.vpk, "nope/missing.txt", &buffer, &error) == S2_ERR_NOT_FOUND);
        CHECK(error.code == S2_ERR_NOT_FOUND);
        CHECK(std::strlen(error.message) > 0);
        CHECK(buffer.data == nullptr);
    }

    SUBCASE("listing filters by prefix")
    {
        ListResult result;
        REQUIRE(s2_vpk_list(handle.vpk, "materials/", list_callback, &result, &error) == S2_OK);
        REQUIRE(result.paths.size() == 1);
        CHECK(result.paths[0] == "materials/hello.txt");
        CHECK(result.sizes[0] == 11);

        ListResult all;
        REQUIRE(s2_vpk_list(handle.vpk, nullptr, list_callback, &all, &error) == S2_OK);
        CHECK(all.paths.size() == 4);
    }
}

TEST_CASE("VPK handles paths longer than the stack buffer")
{
    test_support::SyntheticVpk package("pak01", 2);
    std::string long_path(600, 'a');
    for (size_t i = 50; i < long_path.size(); i += 51) {
        long_path[i] = '/';
    }
    long_path += "/file.txt";
    package.add_file(long_path, bytes("long"), 0, 0);
    const std::filesystem::path dir = package.write();

    VpkHandle handle;
    s2_error error{};
    REQUIRE(s2_vpk_open(dir.c_str(), &handle.vpk, &error) == S2_OK);
    s2_buffer buffer{};
    REQUIRE(s2_vpk_read_file(handle.vpk, long_path.c_str(), &buffer, &error) == S2_OK);
    CHECK(as_string(buffer) == "long");
    s2_buffer_free(&buffer);
}

TEST_CASE("VPK v1 directory files are supported")
{
    test_support::SyntheticVpk package("pak01", 1);
    package.add_file("a/one.txt", bytes("one"), 0, 0);
    package.add_file("a/two.txt", bytes("two"), 0, 0);
    const std::filesystem::path dir = package.write();

    VpkHandle handle;
    s2_error error{};
    REQUIRE(s2_vpk_open(dir.c_str(), &handle.vpk, &error) == S2_OK);
    CHECK(s2_vpk_version(handle.vpk) == 1);
    CHECK(s2_vpk_entry_count(handle.vpk) == 2);

    s2_buffer buffer{};
    REQUIRE(s2_vpk_read_file(handle.vpk, "a/two.txt", &buffer, &error) == S2_OK);
    CHECK(as_string(buffer) == "two");
    s2_buffer_free(&buffer);
}

TEST_CASE("VPK rejects malformed input without crashing")
{
    s2_error error{};
    VpkHandle handle;

    SUBCASE("missing file")
    {
        CHECK(s2_vpk_open("/nonexistent/pak01_dir.vpk", &handle.vpk, &error) == S2_ERR_IO);
        CHECK(handle.vpk == nullptr);
    }

    SUBCASE("not a VPK")
    {
        test_support::SyntheticVpk package("pak01", 2);
        const auto dir = package.directory() / "pak01_dir.vpk";
        std::ofstream(dir, std::ios::binary) << "definitely not a vpk";
        CHECK(s2_vpk_open(dir.c_str(), &handle.vpk, &error) == S2_ERR_PARSE);
    }

    SUBCASE("truncated tree")
    {
        test_support::SyntheticVpk package("pak01", 2);
        package.add_file("long/path/file.txt", bytes("data"), 0, 0);
        const auto dir = package.write();
        std::filesystem::resize_file(dir, 20);
        CHECK(s2_vpk_open(dir.c_str(), &handle.vpk, &error) == S2_ERR_PARSE);
    }

    SUBCASE("bad terminator")
    {
        test_support::SyntheticVpk package("pak01", 2);
        package.add_file("a/b.txt", bytes("data"), 0, 0);
        const auto dir = package.write();
        std::vector<uint8_t> contents;
        {
            std::ifstream stream(dir, std::ios::binary);
            contents.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
        }
        // The terminator is the last two bytes of the 18-byte metadata record,
        // immediately before the first file's data (there is no preload).
        REQUIRE(contents.size() >= 40);
        // Find the 0xffff terminator and corrupt it.
        bool patched = false;
        for (size_t i = 0; i + 1 < contents.size(); ++i) {
            if (contents[i] == 0xFF && contents[i + 1] == 0xFF) {
                contents[i] = 0x00;
                patched = true;
                break;
            }
        }
        REQUIRE(patched);
        std::ofstream(dir, std::ios::binary | std::ios::trunc)
            .write(reinterpret_cast<const char*>(contents.data()), static_cast<std::streamsize>(contents.size()));
        CHECK(s2_vpk_open(dir.c_str(), &handle.vpk, &error) == S2_ERR_PARSE);
    }

    SUBCASE("entry points outside the chunk archive")
    {
        test_support::SyntheticVpk package("pak01", 2);
        package.add_file("a/big.bin", std::vector<uint8_t>(4096, 0xAB), 0, 0);
        const auto dir = package.write();
        std::filesystem::resize_file(package.directory() / "pak01_000.vpk", 64);

        REQUIRE(s2_vpk_open(dir.c_str(), &handle.vpk, &error) == S2_OK);
        s2_buffer buffer{};
        CHECK(s2_vpk_read_file(handle.vpk, "a/big.bin", &buffer, &error) == S2_ERR_BOUNDS);
        CHECK(buffer.data == nullptr);
    }
}

namespace {
struct CountingAllocator {
    int allocations = 0;
    int frees = 0;
};

void* counting_alloc(void* user, size_t size, size_t align)
{
    auto* state = static_cast<CountingAllocator*>(user);
    state->allocations++;
    const size_t rounded = ((size + align - 1) / align) * align;
    return std::aligned_alloc(align, rounded);
}

void* counting_realloc(void* user, void* ptr, size_t, size_t new_size, size_t align)
{
    (void)user;
    (void)align;
    return std::realloc(ptr, new_size);
}

void counting_free(void* user, void* ptr, size_t, size_t)
{
    auto* state = static_cast<CountingAllocator*>(user);
    state->frees++;
    std::free(ptr);
}
} // namespace

TEST_CASE("VPK buffers honour the installed allocator")
{
    test_support::SyntheticVpk package("pak01", 2);
    package.add_file("a/file.txt", bytes("payload"), 0, 0);
    const auto dir = package.write();

    CountingAllocator state;
    s2_allocator allocator{counting_alloc, counting_realloc, counting_free, &state};
    s2_error error{};
    REQUIRE(s2_set_allocator(&allocator, &error) == S2_OK);

    VpkHandle handle;
    REQUIRE(s2_vpk_open(dir.c_str(), &handle.vpk, &error) == S2_OK);

    s2_buffer buffer{};
    REQUIRE(s2_vpk_read_file(handle.vpk, "a/file.txt", &buffer, &error) == S2_OK);
    CHECK(state.allocations == 1);
    s2_buffer_free(&buffer);
    CHECK(state.frees == 1);

    REQUIRE(s2_set_allocator(nullptr, &error) == S2_OK);
}
