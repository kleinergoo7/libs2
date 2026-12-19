#include <doctest.h>
#include <libs2/s2_asset_source.h>
#include <libs2/s2_cache.h>
#include <libs2/s2_core.h>

#include "synthetic_vpk.h"

#include <condition_variable>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <stdexcept>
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

struct SourceHandle {
    s2_asset_source* source = nullptr;
    ~SourceHandle() { s2_asset_source_free(source); }
};

void write_loose(const std::filesystem::path& root, const std::string& relative, const std::string& contents)
{
    const std::filesystem::path path = root / relative;
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary) << contents;
}

struct AsyncResult {
    std::mutex mutex;
    std::condition_variable condition;
    bool done = false;
    int completions = 0;
    s2_result result = S2_ERR_UNKNOWN;
    std::string contents;
};

void async_callback(s2_buffer buffer, s2_result result, void* user)
{
    auto* state = static_cast<AsyncResult*>(user);
    {
        std::lock_guard lock(state->mutex);
        state->result = result;
        if (result == S2_OK && buffer.data != nullptr) {
            state->contents.assign(reinterpret_cast<const char*>(buffer.data), buffer.size);
        }
        state->done = true;
        state->completions += 1;
        // Notify while holding the lock: once the waiter observes the last
        // completion it may destroy the state, so the notify must be ordered
        // before it can proceed.
        state->condition.notify_all();
    }
    s2_buffer_free(&buffer);
}

void throwing_callback(s2_buffer /*buffer*/, s2_result /*result*/, void* /*user*/)
{
    throw std::runtime_error("callback failure");
}

struct CacheHandle {
    s2_cache* cache = nullptr;
    ~CacheHandle() { s2_cache_free(cache); }
};

bool wait_result(AsyncResult& state)
{
    std::unique_lock lock(state.mutex);
    return state.condition.wait_for(lock, std::chrono::seconds(10), [&] { return state.done; });
}

} // namespace

TEST_CASE("loose directory asset source resolves and reads files")
{
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "libs2_loose_test";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    write_loose(root, "materials/example.vmat_c", "compiled-material");
    write_loose(root, "cfg/plain.kv3", "plain-text");
    write_loose(root, "models/thing.vmdl_c", "model-bytes");

    SourceHandle source;
    s2_error error{};
    REQUIRE(s2_asset_source_open_directory(root.c_str(), &source.source, &error) == S2_OK);

    SUBCASE("logical path resolves to the compiled file")
    {
        char resolved[256];
        REQUIRE(s2_asset_source_resolve(source.source, "materials/example.vmat", resolved,
                                        sizeof(resolved), &error) == S2_OK);
        CHECK(std::string(resolved) == "materials/example.vmat_c");
        CHECK(s2_asset_source_exists(source.source, "materials/example.vmat"));
    }

    SUBCASE("exact paths read back")
    {
        s2_buffer buffer{};
        REQUIRE(s2_asset_source_read(source.source, "cfg/plain.kv3", &buffer, &error) == S2_OK);
        CHECK(as_string(buffer) == "plain-text");
        s2_buffer_free(&buffer);

        REQUIRE(s2_asset_source_read(source.source, "models\\thing.vmdl_c", &buffer, &error) == S2_OK);
        CHECK(as_string(buffer) == "model-bytes");
        s2_buffer_free(&buffer);
    }

    SUBCASE("missing and escaping paths fail")
    {
        s2_buffer buffer{};
        CHECK(s2_asset_source_read(source.source, "nope/missing.bin", &buffer, &error) == S2_ERR_NOT_FOUND);
        CHECK(s2_asset_source_read(source.source, "../outside.txt", &buffer, &error) ==
              S2_ERR_INVALID_ARGUMENT);
        CHECK(s2_asset_source_read(source.source, "/absolute/path.txt", &buffer, &error) ==
              S2_ERR_INVALID_ARGUMENT);
        CHECK(!s2_asset_source_exists(source.source, "../outside.txt"));
    }

    SUBCASE("non-directory path is rejected")
    {
        SourceHandle bad;
        CHECK(s2_asset_source_open_directory((root / "cfg/plain.kv3").c_str(), &bad.source,
                                             &error) == S2_ERR_IO);
    }

    std::filesystem::remove_all(root);
}

TEST_CASE("asynchronous reads complete on the worker pool")
{
    test_support::SyntheticVpk package("pak01", 2);
    package.add_file("materials/async_test.vmat_c", bytes("async-material-bytes"), 0, 0);
    package.add_file("plain/text.txt", bytes("hello async"), 0, 0);
    const std::filesystem::path dir = package.write();

    SourceHandle source;
    s2_error error{};
    REQUIRE(s2_asset_source_open_vpk(dir.c_str(), &source.source, &error) == S2_OK);

    SUBCASE("compiled path resolves asynchronously")
    {
        AsyncResult state;
        REQUIRE(s2_asset_source_read_async(source.source, "materials/async_test.vmat", async_callback,
                                           &state, &error) == S2_OK);
        REQUIRE(wait_result(state));
        CHECK(state.result == S2_OK);
        CHECK(state.contents == "async-material-bytes");
    }

    SUBCASE("missing asset reports through the callback")
    {
        AsyncResult state;
        REQUIRE(s2_asset_source_read_async(source.source, "missing/file.bin", async_callback, &state,
                                           &error) == S2_OK);
        REQUIRE(wait_result(state));
        CHECK(state.result == S2_ERR_NOT_FOUND);
        CHECK(state.contents.empty());
    }

    SUBCASE("source may be released while reads are in flight")
    {
        AsyncResult state;
        // Queue several reads, then free the handle before they finish.
        for (int i = 0; i < 4; ++i) {
            REQUIRE(s2_asset_source_read_async(source.source, "plain/text.txt", async_callback, &state,
                                               &error) == S2_OK);
        }
        s2_asset_source_free(source.source);
        source.source = nullptr;
        // Wait for every queued read so no callback can touch `state`
        // after this subcase (and the test-case rerun) destroys it.
        const bool finished = [&] {
            std::unique_lock lock(state.mutex);
            return state.condition.wait_for(lock, std::chrono::seconds(10),
                                            [&] { return state.completions == 4; });
        }();
        CHECK(finished);
        CHECK(state.contents == "hello async");
    }

    SUBCASE("throwing callback does not kill the worker pool")
    {
        REQUIRE(s2_asset_source_read_async(source.source, "plain/text.txt", throwing_callback, nullptr,
                                           &error) == S2_OK);
        AsyncResult state;
        REQUIRE(s2_asset_source_read_async(source.source, "plain/text.txt", async_callback, &state,
                                           &error) == S2_OK);
        REQUIRE(wait_result(state));
        CHECK(state.result == S2_OK);
        CHECK(state.contents == "hello async");
    }

    SUBCASE("null callback is rejected")
    {
        CHECK(s2_asset_source_read_async(source.source, "plain/text.txt", nullptr, nullptr, &error) ==
              S2_ERR_INVALID_ARGUMENT);
    }
}

TEST_CASE("asset source cache is populated by reads")
{
    const std::filesystem::path root = std::filesystem::temp_directory_path() / "libs2_cache_wiring_test";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    write_loose(root, "cfg/cached.txt", "version-one");

    SourceHandle source;
    s2_error error{};
    REQUIRE(s2_asset_source_open_directory(root.c_str(), &source.source, &error) == S2_OK);

    CacheHandle cache;
    REQUIRE(s2_cache_create(1024, &cache.cache, &error) == S2_OK);
    REQUIRE(s2_asset_source_set_cache(source.source, cache.cache, &error) == S2_OK);

    s2_buffer buffer{};
    REQUIRE(s2_asset_source_read(source.source, "cfg/cached.txt", &buffer, &error) == S2_OK);
    CHECK(as_string(buffer) == "version-one");
    s2_buffer_free(&buffer);

    // Rewriting the file must not change cached reads.
    write_loose(root, "cfg/cached.txt", "version-two-is-longer");
    REQUIRE(s2_asset_source_read(source.source, "cfg/cached.txt", &buffer, &error) == S2_OK);
    CHECK(as_string(buffer) == "version-one");
    s2_buffer_free(&buffer);

    SUBCASE("clearing the cache reads fresh bytes")
    {
        REQUIRE(s2_asset_source_set_cache(source.source, nullptr, &error) == S2_OK);
        REQUIRE(s2_asset_source_read(source.source, "cfg/cached.txt", &buffer, &error) == S2_OK);
        CHECK(as_string(buffer) == "version-two-is-longer");
        s2_buffer_free(&buffer);
    }

    SUBCASE("async reads populate the cache")
    {
        AsyncResult state;
        REQUIRE(s2_asset_source_read_async(source.source, "cfg/cached.txt", async_callback, &state,
                                           &error) == S2_OK);
        REQUIRE(wait_result(state));
        CHECK(state.result == S2_OK);
        CHECK(state.contents == "version-one");
    }

    SUBCASE("cache survives releasing the caller reference")
    {
        // The source retained the cache; freeing our reference must be safe
        // and reads keep working until the source itself is freed.
        s2_cache* raw = cache.cache;
        cache.cache = nullptr;
        s2_cache_free(raw);
        REQUIRE(s2_asset_source_read(source.source, "cfg/cached.txt", &buffer, &error) == S2_OK);
        CHECK(as_string(buffer) == "version-one");
        s2_buffer_free(&buffer);
    }

    std::filesystem::remove_all(root);
}

TEST_CASE("asset source cache bypasses oversized entries")
{
    const std::filesystem::path root = std::filesystem::temp_directory_path() / "libs2_cache_big_test";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    const std::string big(128, 'x');
    write_loose(root, "big.bin", big);

    SourceHandle source;
    s2_error error{};
    REQUIRE(s2_asset_source_open_directory(root.c_str(), &source.source, &error) == S2_OK);

    CacheHandle cache;
    REQUIRE(s2_cache_create(16, &cache.cache, &error) == S2_OK);
    REQUIRE(s2_asset_source_set_cache(source.source, cache.cache, &error) == S2_OK);

    s2_buffer buffer{};
    REQUIRE(s2_asset_source_read(source.source, "big.bin", &buffer, &error) == S2_OK);
    CHECK(as_string(buffer) == big);
    s2_buffer_free(&buffer);
    CHECK(s2_cache_entry_count(cache.cache) == 0);

    std::filesystem::remove_all(root);
}
