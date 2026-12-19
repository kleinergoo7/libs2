// Texture decoding against real CS2 files. Skipped when the game is not
// installed; no game assets are committed.
#include <doctest.h>
#include <libs2/s2_resource.h>
#include <libs2/s2_texture.h>
#include <libs2/s2_vpk.h>

#include <cstdlib>
#include <filesystem>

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

struct ResourceHandle {
    s2_resource* resource = nullptr;
    ~ResourceHandle() { s2_resource_release(resource); }
};

struct TextureHandle {
    s2_texture* texture = nullptr;
    ~TextureHandle() { s2_texture_free(texture); }
};

} // namespace

TEST_CASE("CS2 4K BC7 texture decodes")
{
    const std::filesystem::path pak = cs2_root() / "game/csgo/pak01_dir.vpk";
    if (!std::filesystem::exists(pak)) {
        MESSAGE("CS2 not installed, skipping");
        return;
    }

    VpkHandle vpk;
    s2_error error{};
    REQUIRE(s2_vpk_open(pak.c_str(), &vpk.vpk, &error) == S2_OK);

    const char* path =
        "items/assets/paintkits/community/community_34/ak47_t_bus_albedo_texture_tga_856aaf50.vtex_c";
    s2_vpk_entry_info info{};
    if (s2_vpk_find_entry(vpk.vpk, path, &info, &error) != S2_OK) {
        MESSAGE("asset not present in this CS2 build, skipping");
        return;
    }

    s2_buffer file{};
    REQUIRE(s2_vpk_read_file(vpk.vpk, path, &file, &error) == S2_OK);

    ResourceHandle resource;
    REQUIRE(s2_resource_from_memory(file.data, file.size, path, &resource.resource, &error) == S2_OK);
    s2_buffer_free(&file);

    TextureHandle texture;
    REQUIRE(s2_texture_from_resource(resource.resource, &texture.texture, &error) == S2_OK);
    CHECK(s2_texture_width(texture.texture) == 4096);
    CHECK(s2_texture_height(texture.texture) == 4096);
    CHECK(s2_texture_mip_count(texture.texture) >= 1);
    CHECK(s2_texture_format(texture.texture) == 20); // BC7

    s2_buffer pixels{};
    REQUIRE(s2_texture_decode_rgba8(texture.texture, 0, &pixels, &error) == S2_OK);
    REQUIRE(pixels.size == 4096ull * 4096ull * 4ull);

    // The image must not be a single uniform colour.
    bool varies = false;
    for (size_t i = 4; i < pixels.size && !varies; i += 4) {
        varies = pixels.data[i] != pixels.data[0] || pixels.data[i + 1] != pixels.data[1] ||
                 pixels.data[i + 2] != pixels.data[2];
    }
    CHECK(varies);
    s2_buffer_free(&pixels);
}

TEST_CASE("CS2 embedded PNG texture decodes")
{
    const std::filesystem::path pak = cs2_root() / "game/csgo/pak01_dir.vpk";
    if (!std::filesystem::exists(pak)) {
        MESSAGE("CS2 not installed, skipping");
        return;
    }
    VpkHandle vpk;
    s2_error error{};
    REQUIRE(s2_vpk_open(pak.c_str(), &vpk.vpk, &error) == S2_OK);

    const char* path = "panorama/images/backgrounds/noise_bg_grid_png.vtex_c";
    s2_vpk_entry_info info{};
    if (s2_vpk_find_entry(vpk.vpk, path, &info, &error) != S2_OK) {
        MESSAGE("asset not present in this CS2 build, skipping");
        return;
    }
    s2_buffer file{};
    REQUIRE(s2_vpk_read_file(vpk.vpk, path, &file, &error) == S2_OK);
    ResourceHandle resource;
    REQUIRE(s2_resource_from_memory(file.data, file.size, path, &resource.resource, &error) == S2_OK);
    s2_buffer_free(&file);

    TextureHandle texture;
    REQUIRE(s2_texture_from_resource(resource.resource, &texture.texture, &error) == S2_OK);
    CHECK(s2_texture_format(texture.texture) == 16); // PNG_RGBA8888

    s2_buffer pixels{};
    REQUIRE(s2_texture_decode_rgba8(texture.texture, 0, &pixels, &error) == S2_OK);
    CHECK(pixels.size > 0);
    CHECK(pixels.size % 4 == 0);
    // The image is not uniform.
    bool varies = false;
    for (size_t i = 4; i < pixels.size && !varies; i += 4) {
        varies = pixels.data[i] != pixels.data[0] || pixels.data[i + 1] != pixels.data[1] ||
                 pixels.data[i + 2] != pixels.data[2];
    }
    CHECK(varies);
    s2_buffer_free(&pixels);
}
