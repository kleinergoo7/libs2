// Resource tests against real CS2 files. Skipped when the game is not
// installed, and no game assets are committed.
#include <doctest.h>
#include <libs2/s2_kv3.h>
#include <libs2/s2_resource.h>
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

struct ResourceHandle {
    s2_resource* resource = nullptr;
    ResourceHandle() = default;
    ResourceHandle(ResourceHandle&& other) noexcept : resource(other.resource) { other.resource = nullptr; }
    ResourceHandle& operator=(ResourceHandle&& other) noexcept
    {
        if (this != &other) {
            s2_resource_release(resource);
            resource = other.resource;
            other.resource = nullptr;
        }
        return *this;
    }
    ResourceHandle(const ResourceHandle&) = delete;
    ResourceHandle& operator=(const ResourceHandle&) = delete;
    ~ResourceHandle() { s2_resource_release(resource); }
};

struct Kv3Handle {
    s2_kv3* document = nullptr;
    ~Kv3Handle() { s2_kv3_free(document); }
};

ResourceHandle load(VpkHandle& vpk, const char* path, s2_error& error)
{
    ResourceHandle resource;
    s2_buffer buffer{};
    REQUIRE(s2_vpk_read_file(vpk.vpk, path, &buffer, &error) == S2_OK);
    const s2_result result =
        s2_resource_from_memory(buffer.data, buffer.size, path, &resource.resource, &error);
    s2_buffer_free(&buffer);
    REQUIRE(result == S2_OK);
    return resource;
}

bool has_path(VpkHandle& vpk, const char* path)
{
    s2_vpk_entry_info info{};
    s2_error error{};
    return s2_vpk_find_entry(vpk.vpk, path, &info, &error) == S2_OK;
}

} // namespace

TEST_CASE("CS2 model resource parses with its blocks")
{
    const std::filesystem::path pak = cs2_root() / "game/csgo/pak01_dir.vpk";
    if (!std::filesystem::exists(pak)) {
        MESSAGE("CS2 not installed, skipping");
        return;
    }

    VpkHandle vpk;
    s2_error error{};
    REQUIRE(s2_vpk_open(pak.c_str(), &vpk.vpk, &error) == S2_OK);

    const char* path = "weapons/models/ak47/weapon_rif_ak47.vmdl_c";
    if (!has_path(vpk, path)) {
        MESSAGE("asset not present in this CS2 build, skipping");
        return;
    }

    ResourceHandle resource = load(vpk, path, error);
    CHECK(s2_resource_header_version(resource.resource) == 12);
    CHECK(s2_resource_block_count(resource.resource) == 16);

    s2_block_view block{};
    REQUIRE(s2_resource_find_block(resource.resource, S2_BLOCK_MVTX, &block, &error) == S2_OK);
    CHECK(block.size > 0);
    REQUIRE(s2_resource_find_block(resource.resource, S2_BLOCK_MIDX, &block, &error) == S2_OK);
    CHECK(block.size > 0);
    REQUIRE(s2_resource_find_block(resource.resource, S2_BLOCK_MDAT, &block, &error) == S2_OK);
    CHECK(block.size > 0);

    CHECK(s2_resource_external_ref_count(resource.resource) > 0);

    Kv3Handle data;
    REQUIRE(s2_resource_data_kv3(resource.resource, &data.document, &error) == S2_OK);
    s2_kv3_value root{};
    REQUIRE(s2_kv3_root(data.document, &root, &error) == S2_OK);
    CHECK(root.type == S2_KV3_OBJECT);
}

TEST_CASE("CS2 material resource parses as binary KV3 v5")
{
    const std::filesystem::path pak = cs2_root() / "game/csgo/pak01_dir.vpk";
    if (!std::filesystem::exists(pak)) {
        MESSAGE("CS2 not installed, skipping");
        return;
    }

    VpkHandle vpk;
    s2_error error{};
    REQUIRE(s2_vpk_open(pak.c_str(), &vpk.vpk, &error) == S2_OK);

    const char* path = "materials/models/weapons/customization/paints/vmats/aq_ak47_cartel.vmat_c";
    if (!has_path(vpk, path)) {
        MESSAGE("asset not present in this CS2 build, skipping");
        return;
    }

    ResourceHandle resource = load(vpk, path, error);
    CHECK(s2_resource_header_version(resource.resource) == 12);

    s2_block_view block{};
    REQUIRE(s2_resource_find_block(resource.resource, S2_BLOCK_INSG, &block, &error) == S2_OK);

    Kv3Handle data;
    REQUIRE(s2_resource_data_kv3(resource.resource, &data.document, &error) == S2_OK);
    s2_kv3_value root{};
    REQUIRE(s2_kv3_root(data.document, &root, &error) == S2_OK);
    CHECK(root.type == S2_KV3_OBJECT);
    CHECK(root.size > 0);
}

TEST_CASE("CS2 texture resource DATA is not KV3")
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
    if (!has_path(vpk, path)) {
        MESSAGE("asset not present in this CS2 build, skipping");
        return;
    }

    ResourceHandle resource = load(vpk, path, error);
    CHECK(s2_resource_header_version(resource.resource) == 12);
    // Declared size excludes the streaming mip tail.
    CHECK(s2_resource_declared_size(resource.resource) < s2_resource_data_size(resource.resource));

    Kv3Handle data;
    CHECK(s2_resource_data_kv3(resource.resource, &data.document, &error) == S2_ERR_UNSUPPORTED);
}
