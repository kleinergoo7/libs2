// Tests for the optional C++ wrappers (libs2.hpp).
#include <doctest.h>
#include <libs2/libs2.hpp>

#include "synthetic_vpk.h"

#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

namespace {

std::vector<uint8_t> bytes(const std::string& text)
{
    return std::vector<uint8_t>(text.begin(), text.end());
}

} // namespace

TEST_CASE("C++ VPK wrapper reads entries and throws on errors")
{
    test_support::SyntheticVpk package("pak01", 2);
    package.add_file("materials/thing.vmat_c", bytes("material-bytes"), 0, 0);
    package.add_file("models/a.vmdl_c", bytes("model-bytes"), 0, 1);
    const std::filesystem::path dir = package.write();

    s2::Vpk vpk = s2::Vpk::open(dir.c_str());
    CHECK(vpk.version() == 2);
    CHECK(vpk.entry_count() == 2);
    CHECK(vpk.contains("MATERIALS/THING.VMAT_C"));
    CHECK(!vpk.contains("missing/nope.bin"));

    s2::Buffer buffer = vpk.read("materials/thing.vmat_c");
    CHECK(buffer.as_string() == "material-bytes");
    CHECK(buffer.span().size() == buffer.size());

    const std::vector<std::string> listed = vpk.list("materials/");
    REQUIRE(listed.size() == 1);
    CHECK(listed[0] == "materials/thing.vmat_c");

    CHECK_THROWS_AS(vpk.read("missing/nope.bin"), s2::Exception);
    try
    {
        vpk.read("missing/nope.bin");
    }
    catch (const s2::Exception& error)
    {
        CHECK(error.code() == S2_ERR_NOT_FOUND);
        CHECK(std::string(error.what()).find("not found") != std::string::npos);
    }
}

TEST_CASE("C++ KV3 wrapper navigates values")
{
    s2::Kv3 document = s2::Kv3::parse_text(
        "{ a = 1 b = [1, 2] c = { d = resource:\"x/y.vmat_c\" } e = \"text\" f = 1.5 }");
    const s2::Kv3Value root = document.root();
    CHECK(root.type() == S2_KV3_OBJECT);
    CHECK(root.size() == 5);

    CHECK(root.get("a").as_uint() == 1);
    CHECK(root.get("f").as_double() == doctest::Approx(1.5));
    CHECK(root.get("e").as_string() == "text");
    CHECK(root.has("b"));
    CHECK(!root.has("zzz"));

    const s2::Kv3Value array = root.get("b");
    CHECK(array.type() == S2_KV3_ARRAY);
    CHECK(array.size() == 2);
    CHECK(array.at(1).second.as_uint() == 2);
    CHECK(array.children().size() == 2);

    const s2::Kv3Value resource = root.get("c").get("d");
    CHECK(resource.as_string() == "x/y.vmat_c");
    CHECK(resource.flag() == S2_KV3_FLAG_RESOURCE);

    CHECK_THROWS_AS(root.get("missing"), s2::Exception);
}

TEST_CASE("C++ asset source and cache wrappers compose")
{
    const std::filesystem::path root = std::filesystem::temp_directory_path() / "libs2_cpp_wrapper_test";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root / "cfg");
    std::filesystem::create_directories(root / "materials");
    std::ofstream(root / "cfg/value.txt", std::ios::binary) << "hello-wrapper";
    std::ofstream(root / "materials/example.vmat_c", std::ios::binary) << "compiled";

    s2::AssetSource source = s2::AssetSource::open_directory(root.c_str());
    CHECK(source.exists("cfg/value.txt"));
    CHECK(source.resolve("cfg/value.txt") == "cfg/value.txt");
    CHECK(source.resolve("materials/example.vmat") == "materials/example.vmat_c");

    s2::Cache cache = s2::Cache::create(1024);
    source.set_cache(cache);

    s2::Buffer first = source.read("cfg/value.txt");
    CHECK(first.as_string() == "hello-wrapper");
    CHECK(cache.contains("cfg/value.txt"));
    CHECK(cache.entry_count() == 1);
    CHECK(cache.total_bytes() == 13);

    std::ofstream(root / "cfg/value.txt", std::ios::binary | std::ios::trunc) << "changed!";
    s2::Buffer cached = source.read("cfg/value.txt");
    CHECK(cached.as_string() == "hello-wrapper"); // cache hit

    source.clear_cache();
    s2::Buffer fresh = source.read("cfg/value.txt");
    CHECK(fresh.as_string() == "changed!");

    CHECK_THROWS_AS(source.read("cfg/missing.txt"), s2::Exception);

    std::filesystem::remove_all(root);
}

TEST_CASE("C++ resolve grows its buffer for long paths")
{
    const std::filesystem::path root = std::filesystem::temp_directory_path() / "libs2_cpp_long_test";
    std::filesystem::remove_all(root);
    std::string relative;
    for (int i = 0; i < 10; ++i) {
        relative += "a_very_long_directory_name_" + std::to_string(i) + "/";
    }
    relative += "asset.vmat_c";
    std::filesystem::create_directories((root / relative).parent_path());
    std::ofstream(root / relative, std::ios::binary) << "x";

    s2::AssetSource source = s2::AssetSource::open_directory(root.c_str());
    std::string logical = relative;
    logical.resize(logical.size() - 2); // drop "_c"
    const std::string resolved = source.resolve(logical.c_str());
    CHECK(resolved == relative);
    CHECK(resolved.size() > 256);

    std::filesystem::remove_all(root);
}

TEST_CASE("C++ async wrapper delivers through std::function")
{
    test_support::SyntheticVpk package("pak01", 2);
    package.add_file("data/async.txt", bytes("async-wrapper"), 0, 0);
    const std::filesystem::path dir = package.write();

    s2::AssetSource source = s2::AssetSource::open_vpk(dir.c_str());

    std::mutex mutex;
    std::condition_variable condition;
    bool done = false;
    std::string contents;
    s2_result status = S2_ERR_UNKNOWN;

    source.read_async("data/async.txt", [&](s2::Buffer buffer, s2_result result) {
        std::lock_guard lock(mutex);
        status = result;
        if (result == S2_OK)
        {
            contents = buffer.as_string();
        }
        done = true;
        condition.notify_all();
    });

    std::unique_lock lock(mutex);
    REQUIRE(condition.wait_for(lock, std::chrono::seconds(10), [&] { return done; }));
    CHECK(status == S2_OK);
    CHECK(contents == "async-wrapper");
}
