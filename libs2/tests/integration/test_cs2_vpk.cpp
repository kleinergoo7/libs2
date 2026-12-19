// Tests against the real Counter-Strike 2 installation. They are skipped when
// the game is not installed. No game assets are ever committed to the repo.
#include <doctest.h>
#include <libs2/s2_vpk.h>

#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

namespace {

std::filesystem::path cs2_root()
{
    if (const char* env = std::getenv("LIBS2_CS2_DIR")) {
        return env;
    }
    return "/mnt/shared/hdd/SteamLibrary/steamapps/common/Counter-Strike Global Offensive";
}

struct VpkHandle {
    s2_vpk* vpk = nullptr;
    ~VpkHandle() { s2_vpk_close(vpk); }
};

} // namespace

TEST_CASE("CS2 pak01 directory opens and serves real assets")
{
    const std::filesystem::path pak = cs2_root() / "game/csgo/pak01_dir.vpk";
    if (!std::filesystem::exists(pak)) {
        MESSAGE("CS2 not installed at " << pak << ", skipping");
        return;
    }

    VpkHandle handle;
    s2_error error{};
    REQUIRE(s2_vpk_open(pak.c_str(), &handle.vpk, &error) == S2_OK);
    CHECK(s2_vpk_version(handle.vpk) == 2);
    CHECK(s2_vpk_entry_count(handle.vpk) > 100000);
    CHECK(s2_vpk_archive_count(handle.vpk) > 500);

    SUBCASE("a real model reads back with the recorded size")
    {
        const char* path = "weapons/models/ak47/weapon_rif_ak47.vmdl_c";
        s2_vpk_entry_info info{};
        REQUIRE(s2_vpk_find_entry(handle.vpk, path, &info, &error) == S2_OK);
        CHECK(info.size > 1000);

        s2_buffer buffer{};
        REQUIRE(s2_vpk_read_file(handle.vpk, path, &buffer, &error) == S2_OK);
        CHECK(buffer.size == info.size);
        s2_buffer_free(&buffer);
    }

    SUBCASE("a real texture reads back with the recorded size")
    {
        const char* path =
            "items/assets/paintkits/community/community_34/ak47_t_bus_albedo_texture_tga_856aaf50.vtex_c";
        s2_vpk_entry_info info{};
        REQUIRE(s2_vpk_find_entry(handle.vpk, path, &info, &error) == S2_OK);

        s2_buffer buffer{};
        REQUIRE(s2_vpk_read_file(handle.vpk, path, &buffer, &error) == S2_OK);
        CHECK(buffer.size == info.size);
        s2_buffer_free(&buffer);
    }

    SUBCASE("listing a real directory yields entries")
    {
        struct Counter {
            size_t count = 0;
        } counter;
        REQUIRE(s2_vpk_list(handle.vpk, "weapons/models/ak47/",
                            [](const char*, uint64_t, void* user) {
                                static_cast<Counter*>(user)->count++;
                            },
                            &counter, &error) == S2_OK);
        CHECK(counter.count > 0);
    }
}
