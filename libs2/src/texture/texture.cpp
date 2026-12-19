// SPDX-License-Identifier: MIT
// Texture header and mip handling follow ValveResourceFormat's Texture.cs
// (MIT, ValveResourceFormat contributors).
#include <libs2/s2_texture.h>

#include "core/core_internal.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <vector>

#define BCDEC_IMPLEMENTATION
#include <bcdec.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_WEBP
#include <stb_image.h>

#include <lz4.h>
#include <zstd.h>

namespace {

constexpr uint32_t kMagic = 0x58543253u; // "S2TX"

enum class Format : uint8_t {
    Unknown = 0,
    Dxt1 = 1,
    Dxt5 = 2,
    I8 = 3,
    Rgba8888 = 4,
    R16 = 5,
    Rg1616 = 6,
    Rgba16161616 = 7,
    R16F = 8,
    Rg1616F = 9,
    Rgba16161616F = 10,
    R32F = 11,
    Rg3232F = 12,
    Rgb323232F = 13,
    Rgba32323232F = 14,
    JpegRgba8888 = 15,
    PngRgba8888 = 16,
    JpegDxt5 = 17,
    PngDxt5 = 18,
    Bc6h = 19,
    Bc7 = 20,
    Ati2n = 21,
    Ia88 = 22,
    Etc2 = 23,
    Etc2Eac = 24,
    R11Eac = 25,
    Rg11Eac = 26,
    Ati1n = 27,
    Bgra8888 = 28,
    WebpRgba8888 = 29,
    WebpDxt5 = 30,
    R32Uint = 31,
    A8 = 32,
    R8Unorm = 33,
};

enum VTexFlags : uint16_t {
    kFlagCube = 1u << 4,
    kFlagVolume = 1u << 5,
    kFlagArray = 1u << 6,
};

struct FormatInfo {
    bool block_compressed = false;
    uint32_t bytes_per_pixel_or_block = 0;
    bool supported = false;
};

// Formats whose tail is a complete PNG/JPEG/WebP image rather than mips.
bool is_raw_image(Format format)
{
    return format == Format::JpegRgba8888 || format == Format::PngRgba8888 ||
           format == Format::JpegDxt5 || format == Format::PngDxt5 ||
           format == Format::WebpRgba8888 || format == Format::WebpDxt5;
}

FormatInfo format_info(Format format)
{
    switch (format) {
    case Format::Dxt1:
        return {true, 8, true};
    case Format::Dxt5:
        return {true, 16, true};
    case Format::Bc6h:
        return {true, 16, true};
    case Format::Bc7:
        return {true, 16, true};
    case Format::Ati1n:
        return {true, 8, true};
    case Format::Ati2n:
        return {true, 16, true};
    case Format::Etc2:
        return {true, 8, false};
    case Format::Etc2Eac:
        return {true, 16, false};
    case Format::R11Eac:
        return {true, 8, false};
    case Format::Rg11Eac:
        return {true, 16, false};
    case Format::I8:
        return {false, 1, true};
    case Format::Rgba8888:
        return {false, 4, true};
    case Format::R16:
        return {false, 2, true};
    case Format::Rg1616:
        return {false, 4, true};
    case Format::Rgba16161616:
        return {false, 8, true};
    case Format::R16F:
        return {false, 2, true};
    case Format::Rg1616F:
        return {false, 4, true};
    case Format::Rgba16161616F:
        return {false, 8, true};
    case Format::R32F:
        return {false, 4, true};
    case Format::Rg3232F:
        return {false, 8, true};
    case Format::Rgb323232F:
        return {false, 12, true};
    case Format::Rgba32323232F:
        return {false, 16, true};
    case Format::Ia88:
        return {false, 2, true};
    case Format::Bgra8888:
        return {false, 4, true};
    case Format::R32Uint:
        return {false, 4, true};
    case Format::A8:
        return {false, 1, true};
    case Format::R8Unorm:
        return {false, 1, true};
    case Format::JpegRgba8888:
    case Format::PngRgba8888:
    case Format::JpegDxt5:
    case Format::PngDxt5:
    case Format::WebpRgba8888:
    case Format::WebpDxt5:
        // The tail is a whole image; dimensions come from the image itself.
        return {false, 4, true};
    default:
        return {false, 0, false};
    }
}

uint32_t mip_level_size(uint32_t size, uint32_t mip)
{
    return std::max(1u, size >> mip);
}

uint32_t read_u16(const uint8_t* data)
{
    uint16_t v = 0;
    std::memcpy(&v, data, 2);
    return v;
}

uint32_t read_u32(const uint8_t* data)
{
    uint32_t v = 0;
    std::memcpy(&v, data, 4);
    return v;
}


uint8_t to_unorm8(float value)
{
    if (!(value > 0.0f)) {
        return 0;
    }
    if (value >= 1.0f) {
        return 255;
    }
    return static_cast<uint8_t>(value * 255.0f + 0.5f);
}

struct Header {
    uint16_t flags = 0;
    uint16_t width = 0;
    uint16_t height = 0;
    uint16_t depth = 0;
    Format format = Format::Unknown;
    uint8_t mip_count = 0;
};

struct Texture {
    Header header;
    uint32_t compression_method = 0; // 0 none, 1 lz4, 2 zstd
    std::vector<int32_t> compressed_mip_sizes;
    std::vector<uint8_t> mip_tail;

    [[nodiscard]] bool raw_image() const { return is_raw_image(header.format); }

    [[nodiscard]] uint32_t slices(uint32_t mip) const
    {
        uint32_t depth = (header.flags & kFlagVolume) != 0 ? mip_level_size(header.depth, mip)
                                                            : std::max<uint32_t>(header.depth, 1);
        if (depth == 0) {
            if ((header.flags & (kFlagCube | kFlagArray)) != 0) {
                s2::fail_parse("texture has no slices");
            }
            depth = 1;
        }
        if ((header.flags & kFlagCube) != 0) {
            depth *= 6;
        }
        return depth;
    }

    [[nodiscard]] uint32_t mip_width(uint32_t mip) const { return mip_level_size(header.width, mip); }
    [[nodiscard]] uint32_t mip_height(uint32_t mip) const { return mip_level_size(header.height, mip); }

    [[nodiscard]] uint64_t mip_size(uint32_t mip) const
    {
        const FormatInfo info = format_info(header.format);
        if (info.bytes_per_pixel_or_block == 0) {
            s2::fail(S2_ERR_UNSUPPORTED, "unsupported texture format " +
                                             std::to_string(static_cast<uint32_t>(header.format)));
        }
        uint32_t width = mip_width(mip);
        uint32_t height = mip_height(mip);
        uint32_t depth = (header.flags & kFlagVolume) != 0 ? mip_level_size(header.depth, mip)
                                                            : std::max<uint32_t>(header.depth, 1);
        if (depth == 0) {
            depth = 1;
        }
        if ((header.flags & kFlagCube) != 0) {
            depth *= 6;
        }

        uint64_t total = 0;
        if (info.block_compressed) {
            const uint32_t block_width = std::max(4u, (width + 3) / 4 * 4);
            const uint32_t block_height = std::max(4u, (height + 3) / 4 * 4);
            const uint32_t block_depth = depth > 1 ? std::max(4u, (depth + 3) / 4 * 4) : depth;
            // For 2D arrays each slice is padded independently, so use the
            // per-slice block count times the slice count.
            if ((header.flags & kFlagVolume) == 0 && depth > 1) {
                total = static_cast<uint64_t>(block_width / 4) * (block_height / 4) *
                        info.bytes_per_pixel_or_block * depth;
            } else {
                total = (static_cast<uint64_t>(block_width) * block_height / 16) * block_depth *
                        info.bytes_per_pixel_or_block;
            }
        } else {
            total = static_cast<uint64_t>(width) * height * depth * info.bytes_per_pixel_or_block;
        }
        if (total > (1ull << 30)) {
            s2::fail_parse("texture mip level is too large");
        }
        return total;
    }

    void validate_tail() const
    {
        if (raw_image()) {
            if (mip_tail.empty()) {
                s2::fail_bounds("raw image texture has no image data");
            }
            return;
        }
        uint64_t offset = 0;
        for (uint32_t level = header.mip_count; level-- > 0;) {
            uint64_t size = mip_size(level);
            if (level < compressed_mip_sizes.size()) {
                size = std::min<uint64_t>(size, static_cast<uint32_t>(compressed_mip_sizes[level]));
            }
            if (size > mip_tail.size() - offset) {
                s2::fail_bounds("texture mip data is truncated");
            }
            offset += size;
        }
    }

    [[nodiscard]] uint64_t mip_offset(uint32_t mip) const
    {
        // The tail stores the smallest mip first.
        uint64_t offset = 0;
        for (uint32_t level = header.mip_count; level-- > mip + 1;) {
            uint64_t size = mip_size(level);
            if (level < compressed_mip_sizes.size()) {
                size = std::min<uint64_t>(size, static_cast<uint32_t>(compressed_mip_sizes[level]));
            }
            offset += size;
        }
        if (offset > mip_tail.size()) {
            s2::fail_bounds("texture mip data is truncated");
        }
        return offset;
    }
};

void decode_block_slice(const uint8_t* source, uint32_t width, uint32_t height, Format format,
                        uint8_t* destination)
{
    const FormatInfo info = format_info(format);
    const uint32_t blocks_x = (width + 3) / 4;
    const uint32_t blocks_y = (height + 3) / 4;
    const size_t source_block = info.bytes_per_pixel_or_block;

    alignas(16) uint8_t decoded[16 * 16]; // 4x4 pixels, up to RGBA float (16 bytes/px)
    size_t decoded_pixel_size = 4;

    for (uint32_t by = 0; by < blocks_y; ++by) {
        for (uint32_t bx = 0; bx < blocks_x; ++bx) {
            const uint8_t* block = source + (static_cast<size_t>(by) * blocks_x + bx) * source_block;

            switch (format) {
            case Format::Bc7:
                bcdec_bc7(block, decoded, 16);
                decoded_pixel_size = 4;
                break;
            case Format::Dxt1:
                bcdec_bc1(block, decoded, 16);
                decoded_pixel_size = 4;
                break;
            case Format::Dxt5:
                bcdec_bc3(block, decoded, 16);
                decoded_pixel_size = 4;
                break;
            case Format::Bc6h:
                bcdec_bc6h_float(block, decoded, 16, 0);
                decoded_pixel_size = 12; // 3 floats
                break;
            case Format::Ati1n:
                bcdec_bc4(block, decoded, 4);
                decoded_pixel_size = 1;
                break;
            case Format::Ati2n:
                bcdec_bc5(block, decoded, 8);
                decoded_pixel_size = 2;
                break;
            default:
                s2::fail(S2_ERR_UNSUPPORTED, "block decoder not implemented for this format");
            }

            for (uint32_t py = 0; py < 4; ++py) {
                const uint32_t y = by * 4 + py;
                if (y >= height) {
                    break;
                }
                for (uint32_t px = 0; px < 4; ++px) {
                    const uint32_t x = bx * 4 + px;
                    if (x >= width) {
                        break;
                    }
                    const uint8_t* pixel = decoded + (py * 4 + px) * decoded_pixel_size;
                    uint8_t* out = destination + (static_cast<size_t>(y) * width + x) * 4;
                    if (format == Format::Bc6h) {
                        float rgb[3];
                        std::memcpy(rgb, pixel, sizeof(rgb));
                        out[0] = to_unorm8(rgb[0]);
                        out[1] = to_unorm8(rgb[1]);
                        out[2] = to_unorm8(rgb[2]);
                        out[3] = 255;
                    } else if (format == Format::Ati1n) {
                        out[0] = out[1] = out[2] = pixel[0];
                        out[3] = 255;
                    } else if (format == Format::Ati2n) {
                        out[0] = pixel[0];
                        out[1] = pixel[1];
                        out[2] = 0;
                        out[3] = 255;
                    } else {
                        std::memcpy(out, pixel, 4);
                    }
                }
            }
        }
    }
}

void decode_uncompressed(const uint8_t* source, size_t pixels, Format format, uint8_t* destination)
{
    for (size_t i = 0; i < pixels; ++i) {
        uint8_t* out = destination + i * 4;
        switch (format) {
        case Format::Rgba8888:
            out[0] = source[i * 4 + 0];
            out[1] = source[i * 4 + 1];
            out[2] = source[i * 4 + 2];
            out[3] = source[i * 4 + 3];
            break;
        case Format::Bgra8888:
            out[0] = source[i * 4 + 2];
            out[1] = source[i * 4 + 1];
            out[2] = source[i * 4 + 0];
            out[3] = source[i * 4 + 3];
            break;
        case Format::I8:
            out[0] = out[1] = out[2] = source[i];
            out[3] = 255;
            break;
        case Format::Ia88:
            out[0] = out[1] = out[2] = source[i * 2];
            out[3] = source[i * 2 + 1];
            break;
        case Format::A8:
            out[0] = out[1] = out[2] = 255;
            out[3] = source[i];
            break;
        case Format::R8Unorm:
            out[0] = source[i];
            out[1] = out[2] = 0;
            out[3] = 255;
            break;
        case Format::R16: {
            const uint16_t v = static_cast<uint16_t>(read_u16(source + i * 2));
            out[0] = out[1] = out[2] = static_cast<uint8_t>(v >> 8);
            out[3] = 255;
            break;
        }
        case Format::Rg1616:
            out[0] = static_cast<uint8_t>(read_u16(source + i * 4) >> 8);
            out[1] = static_cast<uint8_t>(read_u16(source + i * 4 + 2) >> 8);
            out[2] = 0;
            out[3] = 255;
            break;
        case Format::Rgba16161616:
            for (int c = 0; c < 4; ++c) {
                out[c] = static_cast<uint8_t>(read_u16(source + i * 8 + c * 2) >> 8);
            }
            break;
        case Format::R16F:
            out[0] = out[1] = out[2] = to_unorm8(s2::half_to_float(read_u16(source + i * 2)));
            out[3] = 255;
            break;
        case Format::Rg1616F:
            out[0] = to_unorm8(s2::half_to_float(read_u16(source + i * 4)));
            out[1] = to_unorm8(s2::half_to_float(read_u16(source + i * 4 + 2)));
            out[2] = 0;
            out[3] = 255;
            break;
        case Format::Rgba16161616F:
            for (int c = 0; c < 4; ++c) {
                out[c] = to_unorm8(s2::half_to_float(read_u16(source + i * 8 + c * 2)));
            }
            break;
        case Format::R32F: {
            float v = 0;
            std::memcpy(&v, source + i * 4, 4);
            out[0] = out[1] = out[2] = to_unorm8(v);
            out[3] = 255;
            break;
        }
        case Format::Rg3232F: {
            float r = 0, g = 0;
            std::memcpy(&r, source + i * 8, 4);
            std::memcpy(&g, source + i * 8 + 4, 4);
            out[0] = to_unorm8(r);
            out[1] = to_unorm8(g);
            out[2] = 0;
            out[3] = 255;
            break;
        }
        case Format::Rgb323232F: {
            float rgb[3];
            std::memcpy(rgb, source + i * 12, 12);
            out[0] = to_unorm8(rgb[0]);
            out[1] = to_unorm8(rgb[1]);
            out[2] = to_unorm8(rgb[2]);
            out[3] = 255;
            break;
        }
        case Format::Rgba32323232F: {
            float rgba[4];
            std::memcpy(rgba, source + i * 16, 16);
            out[0] = to_unorm8(rgba[0]);
            out[1] = to_unorm8(rgba[1]);
            out[2] = to_unorm8(rgba[2]);
            out[3] = to_unorm8(rgba[3]);
            break;
        }
        case Format::R32Uint: {
            const uint32_t v = read_u32(source + i * 4);
            out[0] = static_cast<uint8_t>(v);
            out[1] = static_cast<uint8_t>(v >> 8);
            out[2] = static_cast<uint8_t>(v >> 16);
            out[3] = 255;
            break;
        }
        default:
            s2::fail(S2_ERR_UNSUPPORTED, "uncompressed texture format not implemented");
        }
    }
}

} // namespace

struct s2_texture {
    uint32_t magic = kMagic;
    Texture texture;
};

const Texture& check_handle(const s2_texture* texture)
{
    if (texture == nullptr || texture->magic != kMagic) {
        s2::fail(S2_ERR_INVALID_ARGUMENT, "invalid s2_texture handle");
    }
    return const_cast<s2_texture*>(texture)->texture;
}

extern "C" {
s2_result s2_texture_from_resource(const s2_resource* resource, s2_texture** out, s2_error* error)
{
    return s2::guard(error, [&] {
        if (resource == nullptr || out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "s2_texture_from_resource requires a resource and output");
        }
        *out = nullptr;

        s2_block_view block{};
        s2_error local_error{};
        const s2_result block_result = s2_resource_find_block(resource, S2_BLOCK_DATA, &block, &local_error);
        if (block_result != S2_OK) {
            s2::fail(block_result, "texture resource has no DATA block");
        }
        if (block.size < 4 + 16 + 6 + 2 + 4 + 8) {
            s2::fail_parse("texture DATA block is too small");
        }

        auto handle = std::make_unique<s2_texture>();
        Texture& texture = handle->texture;

        const uint8_t* data = block.data;
        size_t position = 0;
        const uint16_t version = static_cast<uint16_t>(read_u16(data + position));
        position += 2;
        if (version != 1) {
            s2::fail(S2_ERR_UNSUPPORTED, "unsupported VTex version " + std::to_string(version));
        }
        texture.header.flags = static_cast<uint16_t>(read_u16(data + position));
        position += 2;
        position += 16; // reflectivity
        texture.header.width = static_cast<uint16_t>(read_u16(data + position));
        position += 2;
        texture.header.height = static_cast<uint16_t>(read_u16(data + position));
        position += 2;
        texture.header.depth = static_cast<uint16_t>(read_u16(data + position));
        position += 2;
        texture.header.format = static_cast<Format>(data[position]);
        position += 1;
        texture.header.mip_count = data[position];
        position += 1;
        position += 4; // picmip

        const uint32_t extra_data_offset = read_u32(data + position);
        const uint32_t extra_data_count = read_u32(data + position + 4);
        const size_t extra_offset_field = position;
        position += 8;

        for (uint32_t i = 0; i < extra_data_count; ++i) {
            const size_t entry = extra_offset_field + extra_data_offset + static_cast<size_t>(i) * 12;
            if (entry + 12 > block.size) {
                s2::fail_parse("texture extra data entry is outside the DATA block");
            }
            const uint32_t type = read_u32(data + entry);
            const uint32_t relative = read_u32(data + entry + 4);
            const uint32_t size = read_u32(data + entry + 8);
            const size_t absolute = entry + 4 + relative;
            if (absolute > block.size || size > block.size - absolute) {
                s2::fail_parse("texture extra data payload is outside the DATA block");
            }

            if (type == 4) { // COMPRESSED_MIP_SIZE
                if (size < 12) {
                    s2::fail_parse("texture compressed mip table is too small");
                }
                const uint8_t* payload = data + absolute;
                texture.compression_method = read_u32(payload);
                const uint32_t mips_offset = read_u32(payload + 4);
                const uint32_t mips = read_u32(payload + 8);
                if (texture.compression_method > 2) {
                    s2::fail(S2_ERR_UNSUPPORTED,
                             "unsupported mip compression method " +
                                 std::to_string(texture.compression_method));
                }
                const size_t mips_position = absolute + 4 + mips_offset;
                if (mips > texture.header.mip_count) {
                    s2::fail_parse("texture compressed mip count exceeds the mip count");
                }
                if (mips_position > block.size || static_cast<size_t>(mips) * 4 > block.size - mips_position) {
                    s2::fail_parse("texture compressed mip sizes are outside the DATA block");
                }
                texture.compressed_mip_sizes.resize(mips);
                for (uint32_t m = 0; m < mips; ++m) {
                    int32_t value = 0;
                    std::memcpy(&value, data + mips_position + static_cast<size_t>(m) * 4, 4);
                    if (value < 0) {
                        s2::fail_parse("texture compressed mip size is negative");
                    }
                    texture.compressed_mip_sizes[m] = value;
                }
            }
        }

        // Everything after the DATA block is streaming mip data.
        const uint64_t tail_start = block.offset + block.size;
        const size_t total_size = s2_resource_data_size(resource);
        if (tail_start > total_size) {
            s2::fail_parse("texture mip data starts outside the resource");
        }
        if (texture.header.mip_count > 0 && tail_start < total_size) {
            s2_slice tail{};
            const s2_result slice_result =
                s2_resource_slice(resource, tail_start, total_size - tail_start, &tail, &local_error);
            if (slice_result != S2_OK) {
                s2::fail(slice_result, "cannot access texture mip data");
            }
            texture.mip_tail.assign(tail.data, tail.data + tail.size);
        }

        // Validate that all mips fit in the streaming tail.
        texture.validate_tail();

        *out = handle.release();
    });
}

void s2_texture_free(s2_texture* texture)
{
    if (texture == nullptr || texture->magic != kMagic) {
        return;
    }
    texture->magic = 0;
    delete texture;
}

uint32_t s2_texture_width(const s2_texture* texture)
{
    try {
        return check_handle(texture).header.width;
    } catch (...) {
        return 0;
    }
}

uint32_t s2_texture_height(const s2_texture* texture)
{
    try {
        return check_handle(texture).header.height;
    } catch (...) {
        return 0;
    }
}

uint32_t s2_texture_depth(const s2_texture* texture)
{
    try {
        return check_handle(texture).header.depth;
    } catch (...) {
        return 0;
    }
}

uint32_t s2_texture_mip_count(const s2_texture* texture)
{
    try {
        return check_handle(texture).header.mip_count;
    } catch (...) {
        return 0;
    }
}

uint32_t s2_texture_format(const s2_texture* texture)
{
    try {
        return static_cast<uint32_t>(check_handle(texture).header.format);
    } catch (...) {
        return 0;
    }
}

s2_result s2_texture_decode_rgba8_ex(const s2_texture* texture, uint32_t mip, s2_buffer* out,
                                    uint32_t* out_width, uint32_t* out_height, s2_error* error)
{
    return s2::guard(error, [&] {
        const Texture& impl = check_handle(texture);
        if (out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "s2_texture_decode_rgba8 requires an output buffer");
        }
        *out = s2_buffer{};
        if (out_width != nullptr) {
            *out_width = 0;
        }
        if (out_height != nullptr) {
            *out_height = 0;
        }

        if (impl.raw_image()) {
            if (mip != 0) {
                s2::fail(S2_ERR_BOUNDS, "raw image textures only have mip 0");
            }
            if (impl.mip_tail.size() > static_cast<size_t>(INT32_MAX)) {
                s2::fail(S2_ERR_UNSUPPORTED, "embedded texture image is too large");
            }
            int width = 0;
            int height = 0;
            int channels = 0;
            stbi_uc* decoded = stbi_load_from_memory(impl.mip_tail.data(),
                                                    static_cast<int>(impl.mip_tail.size()), &width,
                                                    &height, &channels, 4);
            if (decoded == nullptr) {
                s2::fail_parse(std::string("cannot decode embedded texture image: ") +
                               (stbi_failure_reason() != nullptr ? stbi_failure_reason() : "unknown"));
            }
            const size_t byte_count = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
            s2_buffer output = s2::alloc_buffer(byte_count);
            std::memcpy(output.data, decoded, byte_count);
            stbi_image_free(decoded);
            if (out_width != nullptr) {
                *out_width = static_cast<uint32_t>(width);
            }
            if (out_height != nullptr) {
                *out_height = static_cast<uint32_t>(height);
            }
            *out = output;
            return;
        }

        if (mip >= impl.header.mip_count) {
            s2::fail(S2_ERR_BOUNDS, "texture mip index out of range");
        }

        const FormatInfo info = format_info(impl.header.format);
        if (!info.supported) {
            s2::fail(S2_ERR_UNSUPPORTED,
                     "texture format " + std::to_string(static_cast<uint32_t>(impl.header.format)) +
                         " is not supported yet");
        }

        const uint64_t raw_size = impl.mip_size(mip);
        const uint64_t offset = impl.mip_offset(mip);
        const bool compressed = impl.compression_method != 0 && mip < impl.compressed_mip_sizes.size() &&
                                static_cast<uint64_t>(impl.compressed_mip_sizes[mip]) < raw_size;
        const uint64_t stored_size =
            compressed ? static_cast<uint64_t>(impl.compressed_mip_sizes[mip]) : raw_size;
        if (offset > impl.mip_tail.size() || stored_size > impl.mip_tail.size() - offset) {
            s2::fail_bounds("texture mip data is truncated");
        }

        // Only compressed mips need an intermediate buffer.
        const uint8_t* source = impl.mip_tail.data() + offset;
        std::vector<uint8_t> decompressed;
        if (compressed) {
            decompressed.resize(static_cast<size_t>(raw_size));
            const int32_t compressed_size = impl.compressed_mip_sizes[mip];
            if (impl.compression_method == 1) {
                const int written = LZ4_decompress_safe(reinterpret_cast<const char*>(source),
                                                       reinterpret_cast<char*>(decompressed.data()),
                                                       compressed_size, static_cast<int>(raw_size));
                if (written < 0 || static_cast<uint64_t>(written) != raw_size) {
                    s2::fail_parse("failed to decompress LZ4 texture mip");
                }
            } else if (impl.compression_method == 2) {
                const size_t written = ZSTD_decompress(decompressed.data(), decompressed.size(), source,
                                                      static_cast<size_t>(compressed_size));
                if (ZSTD_isError(written) || written != raw_size) {
                    s2::fail_parse("failed to decompress Zstd texture mip");
                }
            } else {
                s2::fail(S2_ERR_UNSUPPORTED, "unsupported mip compression");
            }
            source = decompressed.data();
        }

        const uint32_t width = impl.mip_width(mip);
        const uint32_t height = impl.mip_height(mip);
        const uint32_t slices = impl.slices(mip);

        const uint64_t slice_pixels = static_cast<uint64_t>(width) * height;
        const uint64_t output_size = slice_pixels * slices * 4;

        const uint64_t block_slice_size = info.block_compressed
                                              ? static_cast<uint64_t>((width + 3) / 4) * ((height + 3) / 4) *
                                                    info.bytes_per_pixel_or_block
                                              : slice_pixels * info.bytes_per_pixel_or_block;
        if (block_slice_size * slices > raw_size) {
            s2::fail_bounds("texture mip data is smaller than its dimensions require");
        }

        // Decode straight into the returned buffer; free it if decoding throws.
        s2_buffer output = s2::alloc_buffer(static_cast<size_t>(output_size));
        try {
            for (uint32_t slice = 0; slice < slices; ++slice) {
                const uint8_t* source_slice = source + block_slice_size * slice;
                uint8_t* destination = output.data + slice_pixels * 4 * slice;
                if (info.block_compressed) {
                    decode_block_slice(source_slice, width, height, impl.header.format, destination);
                } else {
                    decode_uncompressed(source_slice, static_cast<size_t>(slice_pixels), impl.header.format,
                                        destination);
                }
            }
        } catch (...) {
            s2::free_buffer(&output);
            throw;
        }
        if (out_width != nullptr) {
            *out_width = width;
        }
        if (out_height != nullptr) {
            *out_height = height;
        }
        *out = output;
    });
}

s2_result s2_texture_decode_rgba8(const s2_texture* texture, uint32_t mip, s2_buffer* out,
                                  s2_error* error)
{
    return s2_texture_decode_rgba8_ex(texture, mip, out, nullptr, nullptr, error);
}

} // extern "C"
