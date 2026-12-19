#include <doctest.h>
#include <libs2/s2_core.h>

#include <cstring>

TEST_CASE("ABI version and version string are exposed")
{
    CHECK(s2_abi_version() == S2_ABI_VERSION);
    REQUIRE(s2_version_string() != nullptr);
    CHECK(std::strlen(s2_version_string()) > 0);
}

TEST_CASE("last error can be cleared")
{
    s2_error error{};
    s2_clear_last_error();
    s2_get_last_error(&error);
    CHECK(error.code == S2_OK);
}

TEST_CASE("invalid allocator is rejected")
{
    s2_allocator allocator{};
    s2_error error{};
    CHECK(s2_set_allocator(&allocator, &error) == S2_ERR_INVALID_ARGUMENT);
    CHECK(error.code == S2_ERR_INVALID_ARGUMENT);
    CHECK(std::strlen(error.message) > 0);
}
