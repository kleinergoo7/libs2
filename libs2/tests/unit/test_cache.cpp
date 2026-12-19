#include <doctest.h>
#include <libs2/s2_cache.h>
#include <libs2/s2_core.h>

#include <algorithm>
#include <string>
#include <thread>
#include <vector>

namespace {

std::vector<uint8_t> filled(size_t size, uint8_t value)
{
    return std::vector<uint8_t>(size, value);
}

struct CacheHandle {
    s2_cache* cache = nullptr;
    ~CacheHandle() { s2_cache_free(cache); }
};

} // namespace

TEST_CASE("cache stores and returns data")
{
    CacheHandle cache;
    s2_error error{};
    REQUIRE(s2_cache_create(1024, &cache.cache, &error) == S2_OK);

    const std::vector<uint8_t> data = {1, 2, 3, 4};
    REQUIRE(s2_cache_put(cache.cache, "a/b.bin", data.data(), data.size(), &error) == S2_OK);
    CHECK(s2_cache_contains(cache.cache, "a/b.bin"));
    CHECK(s2_cache_entry_count(cache.cache) == 1);
    CHECK(s2_cache_total_bytes(cache.cache) == 4);

    s2_buffer out{};
    REQUIRE(s2_cache_get(cache.cache, "a/b.bin", &out, &error) == S2_OK);
    REQUIRE(out.size == data.size());
    CHECK(std::equal(out.data, out.data + out.size, data.begin()));
    s2_buffer_free(&out);

    SUBCASE("missing key")
    {
        s2_buffer missing{};
        CHECK(s2_cache_get(cache.cache, "nope", &missing, &error) == S2_ERR_NOT_FOUND);
        CHECK(missing.data == nullptr);
    }

    SUBCASE("overwrite replaces bytes")
    {
        const std::vector<uint8_t> replacement = {9, 9};
        REQUIRE(s2_cache_put(cache.cache, "a/b.bin", replacement.data(), replacement.size(), &error) == S2_OK);
        CHECK(s2_cache_total_bytes(cache.cache) == 2);
        s2_buffer updated{};
        REQUIRE(s2_cache_get(cache.cache, "a/b.bin", &updated, &error) == S2_OK);
        CHECK(updated.size == 2);
        CHECK(updated.data[0] == 9);
        s2_buffer_free(&updated);
    }

    SUBCASE("remove")
    {
        REQUIRE(s2_cache_remove(cache.cache, "a/b.bin", &error) == S2_OK);
        CHECK(!s2_cache_contains(cache.cache, "a/b.bin"));
        CHECK(s2_cache_remove(cache.cache, "a/b.bin", &error) == S2_ERR_NOT_FOUND);
    }
}

TEST_CASE("cache evicts least recently used entries")
{
    CacheHandle cache;
    s2_error error{};
    REQUIRE(s2_cache_create(100, &cache.cache, &error) == S2_OK);

    auto put = [&](const char* key, size_t size) {
        const std::vector<uint8_t> data = filled(size, 0xAB);
        REQUIRE(s2_cache_put(cache.cache, key, data.data(), data.size(), &error) == S2_OK);
    };

    put("first", 40);
    put("second", 40);
    put("third", 40); // evicts "first" (120 > 100)
    CHECK(!s2_cache_contains(cache.cache, "first"));
    CHECK(s2_cache_contains(cache.cache, "second"));
    CHECK(s2_cache_contains(cache.cache, "third"));
    CHECK(s2_cache_total_bytes(cache.cache) == 80);

    // Touch "second" so "third" becomes the LRU victim.
    s2_buffer touched{};
    REQUIRE(s2_cache_get(cache.cache, "second", &touched, &error) == S2_OK);
    s2_buffer_free(&touched);

    put("fourth", 40); // evicts "third"
    CHECK(s2_cache_contains(cache.cache, "second"));
    CHECK(!s2_cache_contains(cache.cache, "third"));
    CHECK(s2_cache_contains(cache.cache, "fourth"));
}

TEST_CASE("cache rejects oversized entries and invalid arguments")
{
    s2_error error{};
    CacheHandle cache;
    CHECK(s2_cache_create(0, &cache.cache, &error) == S2_ERR_INVALID_ARGUMENT);

    REQUIRE(s2_cache_create(16, &cache.cache, &error) == S2_OK);
    const std::vector<uint8_t> big = filled(64, 0xFF);
    CHECK(s2_cache_put(cache.cache, "big", big.data(), big.size(), &error) == S2_ERR_INVALID_ARGUMENT);
    CHECK(!s2_cache_contains(cache.cache, "big"));
    CHECK(s2_cache_put(cache.cache, nullptr, big.data(), 1, &error) == S2_ERR_INVALID_ARGUMENT);
}

TEST_CASE("cache reference counting keeps it alive")
{
    CacheHandle cache;
    s2_error error{};
    REQUIRE(s2_cache_create(64, &cache.cache, &error) == S2_OK);

    s2_cache_retain(cache.cache);
    s2_cache_free(cache.cache); // one reference remains

    const uint8_t byte = 7;
    REQUIRE(s2_cache_put(cache.cache, "k", &byte, 1, &error) == S2_OK);
    s2_buffer out{};
    REQUIRE(s2_cache_get(cache.cache, "k", &out, &error) == S2_OK);
    CHECK(out.size == 1);
    CHECK(out.data[0] == 7);
    s2_buffer_free(&out);
    // CacheHandle releases the final reference.
}

TEST_CASE("cache is safe under concurrent access")
{
    CacheHandle cache;
    s2_error error{};
    REQUIRE(s2_cache_create(8192, &cache.cache, &error) == S2_OK);

    std::vector<std::thread> threads;
    for (int t = 0; t < 4; ++t) {
        threads.emplace_back([&, t] {
            for (int i = 0; i < 250; ++i) {
                const std::string key = "key" + std::to_string((t * 250 + i) % 16);
                const std::vector<uint8_t> data = filled(32, static_cast<uint8_t>(i));
                s2_error local_error{};
                REQUIRE(s2_cache_put(cache.cache, key.c_str(), data.data(), data.size(), &local_error) == S2_OK);
                s2_buffer out{};
                if (s2_cache_get(cache.cache, key.c_str(), &out, &local_error) == S2_OK) {
                    s2_buffer_free(&out);
                }
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    CHECK(s2_cache_total_bytes(cache.cache) <= 8192);
}
