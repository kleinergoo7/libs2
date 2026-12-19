// KV3 tests against real CS2 files. Skipped when the game is not installed.
#include <doctest.h>
#include <libs2/s2_kv3.h>
#include <libs2/s2_vpk.h>

#include <cstdlib>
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

struct Kv3Handle {
    s2_kv3* document = nullptr;
    ~Kv3Handle() { s2_kv3_free(document); }
};

} // namespace

TEST_CASE("CS2 text KV3 files parse")
{
    const std::filesystem::path pak = cs2_root() / "game/csgo/pak01_dir.vpk";
    if (!std::filesystem::exists(pak)) {
        MESSAGE("CS2 not installed, skipping");
        return;
    }

    VpkHandle vpk;
    s2_error error{};
    REQUIRE(s2_vpk_open(pak.c_str(), &vpk.vpk, &error) == S2_OK);

    s2_buffer buffer{};
    REQUIRE(s2_vpk_read_file(vpk.vpk, "cfg/survival/survival_config.kv3", &buffer, &error) == S2_OK);

    Kv3Handle document;
    REQUIRE(s2_kv3_parse_auto(buffer.data, buffer.size, &document.document, &error) == S2_OK);

    s2_kv3_value root{};
    REQUIRE(s2_kv3_root(document.document, &root, &error) == S2_OK);
    CHECK(root.type == S2_KV3_OBJECT);

    s2_buffer_free(&buffer);
}
