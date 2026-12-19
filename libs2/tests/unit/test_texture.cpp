#include <doctest.h>
#include <libs2/s2_resource.h>
#include <libs2/s2_texture.h>

#include <cstring>
#include <string>
#include <vector>

namespace {

void append_u16(std::vector<uint8_t>& out, uint16_t v)
{
    out.push_back(static_cast<uint8_t>(v));
    out.push_back(static_cast<uint8_t>(v >> 8));
}

void append_u32(std::vector<uint8_t>& out, uint32_t v)
{
    for (int i = 0; i < 4; ++i) {
        out.push_back(static_cast<uint8_t>(v >> (8 * i)));
    }
}

// Builds a resource with a single DATA block and a trailing byte range.
std::vector<uint8_t> make_resource(const std::vector<uint8_t>& data_block,
                                   const std::vector<uint8_t>& tail)
{
    const uint32_t data_start = 16 + 12;
    std::vector<uint8_t> out;
    append_u32(out, 0); // declared size, patched below
    append_u16(out, 12);
    append_u16(out, 1);
    append_u32(out, 8);
    append_u32(out, 1);
    append_u32(out, S2_BLOCK_DATA);
    append_u32(out, data_start - (16 + 4));
    append_u32(out, static_cast<uint32_t>(data_block.size()));
    out.insert(out.end(), data_block.begin(), data_block.end());
    out.insert(out.end(), tail.begin(), tail.end());

    const uint32_t total = static_cast<uint32_t>(out.size());
    std::memcpy(out.data(), &total, 4);
    return out;
}

std::vector<uint8_t> make_texture_resource(uint16_t width, uint16_t height, uint8_t format,
                                           uint8_t mip_count, const std::vector<uint8_t>& tail,
                                           uint16_t flags = 0)
{
    std::vector<uint8_t> data;
    append_u16(data, 1);     // vtex version
    append_u16(data, flags); // flags
    for (int i = 0; i < 4; ++i) {
        append_u32(data, 0); // reflectivity
    }
    append_u16(data, width);
    append_u16(data, height);
    append_u16(data, 1); // depth
    data.push_back(format);
    data.push_back(mip_count);
    append_u32(data, 0); // picmip
    append_u32(data, 8); // extra data offset
    append_u32(data, 0); // extra data count
    return make_resource(data, tail);
}

struct ResourceHandle {
    s2_resource* resource = nullptr;
    ~ResourceHandle() { s2_resource_release(resource); }
};

struct TextureHandle {
    s2_texture* texture = nullptr;
    ~TextureHandle() { s2_texture_free(texture); }
};

} // namespace

TEST_CASE("texture decodes uncompressed RGBA8")
{
    const std::vector<uint8_t> tail = {
        255, 0,   0,   255, // red
        0,   255, 0,   255, // green
        0,   0,   255, 255, // blue
        255, 255, 255, 255, // white
    };
    const std::vector<uint8_t> resource_bytes = make_texture_resource(2, 2, 4, 1, tail);
    ResourceHandle resource;
    s2_error error{};
    REQUIRE(s2_resource_from_memory(resource_bytes.data(), resource_bytes.size(), "test.vtex_c",
                                    &resource.resource, &error) == S2_OK);

    TextureHandle texture;
    REQUIRE(s2_texture_from_resource(resource.resource, &texture.texture, &error) == S2_OK);
    CHECK(s2_texture_width(texture.texture) == 2);
    CHECK(s2_texture_height(texture.texture) == 2);
    CHECK(s2_texture_mip_count(texture.texture) == 1);
    CHECK(s2_texture_format(texture.texture) == 4);

    s2_buffer pixels{};
    REQUIRE(s2_texture_decode_rgba8(texture.texture, 0, &pixels, &error) == S2_OK);
    REQUIRE(pixels.size == tail.size());
    CHECK(std::memcmp(pixels.data, tail.data(), tail.size()) == 0);
    s2_buffer_free(&pixels);
}

TEST_CASE("texture decodes uncompressed I8 to grayscale")
{
    const std::vector<uint8_t> tail = {10, 200};
    const std::vector<uint8_t> resource_bytes = make_texture_resource(2, 1, 3, 1, tail);
    ResourceHandle resource;
    s2_error error{};
    REQUIRE(s2_resource_from_memory(resource_bytes.data(), resource_bytes.size(), "test.vtex_c",
                                    &resource.resource, &error) == S2_OK);
    TextureHandle texture;
    REQUIRE(s2_texture_from_resource(resource.resource, &texture.texture, &error) == S2_OK);

    s2_buffer pixels{};
    REQUIRE(s2_texture_decode_rgba8(texture.texture, 0, &pixels, &error) == S2_OK);
    REQUIRE(pixels.size == 8);
    CHECK(pixels.data[0] == 10);
    CHECK(pixels.data[3] == 255);
    CHECK(pixels.data[4] == 200);
    s2_buffer_free(&pixels);
}

TEST_CASE("texture decodes a DXT1 block")
{
    // 4x4 block: color0 = red (0xF800), color1 = blue (0x001F), all indices 0.
    const std::vector<uint8_t> tail = {0x00, 0xF8, 0x1F, 0x00, 0, 0, 0, 0};
    const std::vector<uint8_t> resource_bytes = make_texture_resource(4, 4, 1, 1, tail);
    ResourceHandle resource;
    s2_error error{};
    REQUIRE(s2_resource_from_memory(resource_bytes.data(), resource_bytes.size(), "test.vtex_c",
                                    &resource.resource, &error) == S2_OK);
    TextureHandle texture;
    REQUIRE(s2_texture_from_resource(resource.resource, &texture.texture, &error) == S2_OK);

    s2_buffer pixels{};
    REQUIRE(s2_texture_decode_rgba8(texture.texture, 0, &pixels, &error) == S2_OK);
    REQUIRE(pixels.size == 16 * 4);
    CHECK(pixels.data[0] == 255);
    CHECK(pixels.data[1] == 0);
    CHECK(pixels.data[2] == 0);
    CHECK(pixels.data[3] == 255);
    s2_buffer_free(&pixels);
}

TEST_CASE("texture decodes embedded PNG images")
{
    // 2x2 RGBA PNG: red, green / blue, white.
    const uint8_t png[] = {
        0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52,
        0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02, 0x08, 0x06, 0x00, 0x00, 0x00, 0x72, 0xB6, 0x0D,
        0x24, 0x00, 0x00, 0x00, 0x12, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0xF8, 0xCF, 0xC0, 0xF0,
        0x1F, 0x0C, 0x81, 0x34, 0x18, 0x00, 0x00, 0x49, 0xC8, 0x09, 0xF7, 0xF9, 0xAB, 0xB6, 0x0D, 0x00,
        0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82,
    };
    const std::vector<uint8_t> tail(png, png + sizeof(png));
    const std::vector<uint8_t> resource_bytes = make_texture_resource(2, 2, 16, 1, tail);
    ResourceHandle resource;
    s2_error error{};
    REQUIRE(s2_resource_from_memory(resource_bytes.data(), resource_bytes.size(), "png.vtex_c",
                                    &resource.resource, &error) == S2_OK);
    TextureHandle texture;
    REQUIRE(s2_texture_from_resource(resource.resource, &texture.texture, &error) == S2_OK);

    s2_buffer pixels{};
    REQUIRE(s2_texture_decode_rgba8(texture.texture, 0, &pixels, &error) == S2_OK);
    REQUIRE(pixels.size == 16);
    const uint8_t expected[16] = {255, 0,   0, 255, 0, 255, 0, 255,
                                  0,   0, 255, 255, 255, 255, 255, 255};
    CHECK(std::memcmp(pixels.data, expected, sizeof(expected)) == 0);
    s2_buffer_free(&pixels);

    SUBCASE("mip 0 only")
    {
        CHECK(s2_texture_decode_rgba8(texture.texture, 1, &pixels, &error) == S2_ERR_BOUNDS);
    }

    SUBCASE("corrupt image data fails")
    {
        std::vector<uint8_t> corrupt = resource_bytes;
        // Flip a byte in the PNG's IDAT payload (tail starts after the DATA block).
        corrupt[corrupt.size() - 30] ^= 0xFF;
        ResourceHandle bad;
        REQUIRE(s2_resource_from_memory(corrupt.data(), corrupt.size(), nullptr, &bad.resource,
                                        &error) == S2_OK);
        TextureHandle bad_texture;
        REQUIRE(s2_texture_from_resource(bad.resource, &bad_texture.texture, &error) == S2_OK);
        CHECK(s2_texture_decode_rgba8(bad_texture.texture, 0, &pixels, &error) != S2_OK);
    }
}

TEST_CASE("texture rejects malformed input")
{
    s2_error error{};
    ResourceHandle resource;
    TextureHandle texture;

    SUBCASE("unsupported vtex version")
    {
        std::vector<uint8_t> resource_bytes = make_texture_resource(1, 1, 4, 1, {1, 2, 3, 4});
        // The DATA block starts after the 16 byte resource header and one
        // 12 byte block directory entry; its first field is the VTex version.
        resource_bytes[28] = 2;
        REQUIRE(s2_resource_from_memory(resource_bytes.data(), resource_bytes.size(), nullptr,
                                        &resource.resource, &error) == S2_OK);
        CHECK(s2_texture_from_resource(resource.resource, &texture.texture, &error) ==
              S2_ERR_UNSUPPORTED);
    }

    SUBCASE("missing mip data")
    {
        const std::vector<uint8_t> resource_bytes = make_texture_resource(2, 2, 4, 1, {});
        REQUIRE(s2_resource_from_memory(resource_bytes.data(), resource_bytes.size(), nullptr,
                                        &resource.resource, &error) == S2_OK);
        CHECK(s2_texture_from_resource(resource.resource, &texture.texture, &error) == S2_ERR_BOUNDS);
    }

    SUBCASE("unsupported format")
    {
        // ETC2: known block size but no decoder.
        const std::vector<uint8_t> resource_bytes = make_texture_resource(4, 4, 23, 1,
                                                                          std::vector<uint8_t>(8, 0));
        REQUIRE(s2_resource_from_memory(resource_bytes.data(), resource_bytes.size(), nullptr,
                                        &resource.resource, &error) == S2_OK);
        REQUIRE(s2_texture_from_resource(resource.resource, &texture.texture, &error) == S2_OK);
        s2_buffer pixels{};
        CHECK(s2_texture_decode_rgba8(texture.texture, 0, &pixels, &error) == S2_ERR_UNSUPPORTED);
    }
}
