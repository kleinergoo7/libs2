// SPDX-License-Identifier: MIT
// Source 2 model/mesh decoding. The data layout follows ValveResourceFormat's
// Model.cs, Mesh.cs and VBIB.cs (MIT, ValveResourceFormat contributors).
#include <libs2/s2_model.h>

#include "model_internal.h"

#include "core/core_internal.h"

#include <libs2/s2_kv3.h>

#include <algorithm>
#include <array>
#include <bit>
#include <functional>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <span>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include <meshoptimizer.h>
#include <zstd.h>

namespace {

constexpr uint32_t kMagic = 0x4D443253u; // "S2DM"
constexpr uint32_t kTriangles = 5;

// ---------------------------------------------------------------------------
// KV3 access helpers
// ---------------------------------------------------------------------------

s2_kv3_value kv_root(s2_kv3* document)
{
    s2_kv3_value value{};
    s2_error error{};
    if (s2_kv3_root(document, &value, &error) != S2_OK) {
        s2::fail_parse(std::string("cannot read KV3 root: ") + error.message);
    }
    return value;
}

std::optional<s2_kv3_value> kv_get(s2_kv3* document, s2_kv3_value object, const char* key)
{
    if (object.type != S2_KV3_OBJECT) {
        return std::nullopt;
    }
    s2_kv3_value value{};
    s2_error error{};
    if (s2_kv3_object_get(document, object, key, &value, &error) != S2_OK) {
        return std::nullopt;
    }
    return value;
}

s2_kv3_value kv_require(s2_kv3* document, s2_kv3_value object, const char* key)
{
    auto value = kv_get(document, object, key);
    if (!value) {
        s2::fail_parse(std::string("missing required KV3 member '") + key + "'");
    }
    return *value;
}

std::vector<s2_kv3_value> kv_array(s2_kv3* document, const std::optional<s2_kv3_value>& array)
{
    std::vector<s2_kv3_value> items;
    if (!array || array->type != S2_KV3_ARRAY) {
        return items;
    }
    items.reserve(array->size);
    s2_error error{};
    for (size_t i = 0; i < array->size; ++i) {
        s2_kv3_value item{};
        if (s2_kv3_array_at(document, *array, i, &item, &error) != S2_OK) {
            s2::fail_parse("cannot read KV3 array element");
        }
        items.push_back(item);
    }
    return items;
}

std::string kv_string(s2_kv3_value value)
{
    if (value.type != S2_KV3_STRING || value.string == nullptr) {
        return {};
    }
    return std::string(value.string, value.string_length);
}

int64_t kv_int(s2_kv3_value value)
{
    switch (value.type) {
    case S2_KV3_INT:
        return value.int_value;
    case S2_KV3_UINT:
        return static_cast<int64_t>(value.uint_value);
    case S2_KV3_DOUBLE:
        return static_cast<int64_t>(value.double_value);
    case S2_KV3_BOOL:
        return value.int_value != 0 ? 1 : 0;
    default:
        return 0;
    }
}

bool kv_bool(s2_kv3_value value)
{
    return kv_int(value) != 0;
}

// Reads a semantic name that may be a string or a NUL padded blob.
std::string kv_semantic(s2_kv3* document, s2_kv3_value value)
{
    if (value.type == S2_KV3_STRING) {
        return kv_string(value);
    }
    if (value.type == S2_KV3_BLOB) {
        const uint8_t* bytes = nullptr;
        size_t size = 0;
        s2_error error{};
        if (s2_kv3_blob_data(document, value, &bytes, &size, &error) != S2_OK) {
            s2::fail_parse("cannot read semantic name blob");
        }
        size_t length = 0;
        while (length < size && bytes[length] != 0) {
            ++length;
        }
        return std::string(reinterpret_cast<const char*>(bytes), length);
    }
    return {};
}

// ---------------------------------------------------------------------------
// Model structures
// ---------------------------------------------------------------------------

struct Field {
    std::string semantic;
    int32_t semantic_index = 0;
    uint32_t format = 0;
    uint32_t offset = 0;
};

struct BufferDescriptor {
    int32_t block_index = -1;
    uint32_t element_count = 0;
    uint32_t element_size = 0;
    bool meshopt_compressed = false;
    bool zstd_compressed = false;
    std::vector<Field> fields;
};

struct DrawCall {
    uint32_t vertex_count = 0;
    uint32_t index_count = 0;
    uint32_t base_vertex = 0;
    uint32_t start_index = 0;
    int32_t index_buffer = -1;
    std::vector<int32_t> vertex_buffers;
    std::string material;
    int64_t primitive_type = kTriangles;
    float bounds_min[3] = {0, 0, 0};
    float bounds_max[3] = {0, 0, 0};
};

struct EmbeddedMesh {
    std::string name;
    int32_t mesh_index = -1;
    int32_t data_block = -1;
    std::vector<BufferDescriptor> vertex_buffers;
    std::vector<BufferDescriptor> index_buffers;
    std::vector<DrawCall> draw_calls;

    bool buffers_decoded = false;
    std::vector<std::vector<uint8_t>> decoded_vertex;
    std::vector<std::vector<uint8_t>> decoded_index;
};

struct DecodedMesh {
    std::vector<float> positions;
    std::vector<float> normals;
    std::vector<float> uvs;
    std::vector<uint16_t> blend_indices;
    std::vector<float> blend_weights;
    uint32_t blend_count = 0;
    std::vector<uint32_t> indices;
    float bounds_min[3] = {0, 0, 0};
    float bounds_max[3] = {0, 0, 0};
    std::string material;
    int32_t mesh_index = -1;
    uint64_t lod_mask = 0;
    uint64_t mesh_group_mask = 0;
    bool has_normals = false;
    bool has_uvs = false;
};

struct ModelSlot {
    size_t embedded = 0;
    size_t draw_call = 0;
};

} // namespace

struct s2_model {
    uint32_t magic = kMagic;
    s2_resource* resource = nullptr;

    struct ReferenceMesh {
        int32_t mesh_index = -1;
        uint64_t lod_mask = 0;
        std::string name;
    };

    std::vector<uint64_t> lod_masks;
    std::vector<float> lod_switch_distances;
    std::vector<uint64_t> mesh_group_masks;
    uint64_t default_mesh_group_mask = 0;
    std::vector<std::string> mesh_group_names;
    std::vector<ReferenceMesh> reference_meshes;

    struct Bone {
        std::string name;
        int32_t parent_index = -1;
        float inverse_bind_pose[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    };
    std::vector<Bone> bones;
    std::vector<int32_t> remap_starts;
    std::vector<int32_t> remap_table;

    std::vector<EmbeddedMesh> embedded;
    std::vector<ModelSlot> slots;
    mutable std::mutex mutex;
    mutable std::unordered_map<size_t, std::unique_ptr<DecodedMesh>> cache;
};

namespace {


// ---------------------------------------------------------------------------
// Buffer decompression
// ---------------------------------------------------------------------------

std::vector<uint8_t> decode_buffer(const BufferDescriptor& descriptor, const s2_resource* resource,
                                   bool is_vertex)
{
    if (descriptor.block_index < 0) {
        s2::fail_parse("model buffer has no block index");
    }
    s2_block_view block{};
    s2_error error{};
    if (s2_resource_block_at(resource, static_cast<uint32_t>(descriptor.block_index), &block, &error) != S2_OK) {
        s2::fail_bounds("model buffer block index is out of range");
    }

    const uint64_t decompressed_size =
        static_cast<uint64_t>(descriptor.element_count) * descriptor.element_size;
    if (decompressed_size > (1ull << 30)) {
        s2::fail_parse("model buffer is too large");
    }

    std::span<const uint8_t> source(block.data, block.size);
    std::vector<uint8_t> intermediate;

    if (descriptor.zstd_compressed) {
        intermediate.resize(static_cast<size_t>(decompressed_size));
        const size_t written = ZSTD_decompress(intermediate.data(), intermediate.size(),
                                              source.data(), source.size());
        if (ZSTD_isError(written)) {
            s2::fail_parse(std::string("failed to decompress model buffer: ") + ZSTD_getErrorName(written));
        }
        intermediate.resize(written);
        source = intermediate;
    }

    if (!descriptor.meshopt_compressed) {
        if (source.size() != decompressed_size) {
            s2::fail_parse("model buffer size does not match its descriptor");
        }
        return std::vector<uint8_t>(source.begin(), source.end());
    }

    std::vector<uint8_t> output(static_cast<size_t>(decompressed_size));
    const int result =
        is_vertex ? meshopt_decodeVertexBuffer(output.data(), descriptor.element_count,
                                               descriptor.element_size, source.data(), source.size())
                  : meshopt_decodeIndexBuffer(output.data(), descriptor.element_count,
                                              descriptor.element_size, source.data(), source.size());
    if (result != 0) {
        s2::fail_parse("failed to decode meshopt compressed model buffer");
    }
    return output;
}

// ---------------------------------------------------------------------------
// Vertex attribute decoding
// ---------------------------------------------------------------------------

struct VertexStream {
    const uint8_t* data = nullptr;
    size_t count = 0;
    size_t stride = 0;
};

float read_half(const uint8_t* pointer)
{
    uint16_t value = 0;
    std::memcpy(&value, pointer, 2);
    return s2::half_to_float(value);
}

float read_float(const uint8_t* pointer)
{
    float value = 0;
    std::memcpy(&value, pointer, 4);
    return value;
}

void read_vec3(const VertexStream& stream, uint32_t offset, uint32_t format, std::vector<float>& out)
{
    out.assign(stream.count * 3, 0.0f);
    for (size_t i = 0; i < stream.count; ++i) {
        const uint8_t* p = stream.data + i * stream.stride + offset;
        float* dst = out.data() + i * 3;
        switch (format) {
        case 6: // R32G32B32_FLOAT
            std::memcpy(dst, p, 12);
            break;
        case 2: // R32G32B32A32_FLOAT
            std::memcpy(dst, p, 12);
            break;
        case 10: // R16G16B16A16_FLOAT
            dst[0] = read_half(p);
            dst[1] = read_half(p + 2);
            dst[2] = read_half(p + 4);
            break;
        default:
            s2::fail(S2_ERR_UNSUPPORTED, "unsupported vertex format " + std::to_string(format));
        }
    }
}

void read_uv(const VertexStream& stream, uint32_t offset, uint32_t format, std::vector<float>& out)
{
    out.assign(stream.count * 2, 0.0f);
    for (size_t i = 0; i < stream.count; ++i) {
        const uint8_t* p = stream.data + i * stream.stride + offset;
        float* dst = out.data() + i * 2;
        switch (format) {
        case 16: // R32G32_FLOAT
            std::memcpy(dst, p, 8);
            break;
        case 34: // R16G16_FLOAT
            dst[0] = read_half(p);
            dst[1] = read_half(p + 2);
            break;
        case 35: { // R16G16_UNORM
            uint16_t u = 0, v = 0;
            std::memcpy(&u, p, 2);
            std::memcpy(&v, p + 2, 2);
            dst[0] = static_cast<float>(u) / 65535.0f;
            dst[1] = static_cast<float>(v) / 65535.0f;
            break;
        }
        case 36: { // R16G16_UINT
            uint16_t u = 0, v = 0;
            std::memcpy(&u, p, 2);
            std::memcpy(&v, p + 2, 2);
            dst[0] = static_cast<float>(u);
            dst[1] = static_cast<float>(v);
            break;
        }
        case 37: { // R16G16_SNORM
            int16_t u = 0, v = 0;
            std::memcpy(&u, p, 2);
            std::memcpy(&v, p + 2, 2);
            dst[0] = static_cast<float>(u) / 32767.0f;
            dst[1] = static_cast<float>(v) / 32767.0f;
            break;
        }
        case 38: { // R16G16_SINT
            int16_t u = 0, v = 0;
            std::memcpy(&u, p, 2);
            std::memcpy(&v, p + 2, 2);
            dst[0] = static_cast<float>(u);
            dst[1] = static_cast<float>(v);
            break;
        }
        case 6: // R32G32B32_FLOAT
            dst[0] = read_float(p);
            dst[1] = read_float(p + 4);
            break;
        case 28: // R8G8B8A8_UNORM
            dst[0] = static_cast<float>(p[0]) / 255.0f;
            dst[1] = static_cast<float>(p[1]) / 255.0f;
            break;
        default:
            s2::fail(S2_ERR_UNSUPPORTED, "unsupported UV format " + std::to_string(format));
        }
    }
}

// Version 1 compressed normal (R8G8B8A8_UNORM), ported from VRF VBIB.cs.
void decompress_normal_v1(float x, float y, float out[3])
{
    x -= 128.0f;
    y -= 128.0f;
    const float z_sign_bit = x < 0 ? 1.0f : 0.0f;
    const float t_sign_bit = y < 0 ? 1.0f : 0.0f;
    const float z_sign = -((2 * z_sign_bit) - 1);
    const float t_sign = -((2 * t_sign_bit) - 1);
    x = (x * z_sign) - z_sign_bit;
    y = (y * t_sign) - t_sign_bit;
    x -= 64;
    y -= 64;
    const float x_sign_bit = x < 0 ? 1.0f : 0.0f;
    const float y_sign_bit = y < 0 ? 1.0f : 0.0f;
    const float x_sign = -((2 * x_sign_bit) - 1);
    const float y_sign = -((2 * y_sign_bit) - 1);
    x = ((x * x_sign) - x_sign_bit) / 63.0f;
    y = ((y * y_sign) - y_sign_bit) / 63.0f;
    const float z = 1.0f - x - y;
    const float inverse_length = 1.0f / std::sqrt((x * x) + (y * y) + (z * z));
    out[0] = x * inverse_length * x_sign;
    out[1] = y * inverse_length * y_sign;
    out[2] = z * inverse_length * z_sign;
}

// Version 2 compressed normal (R32_UINT), ported from VRF VBIB.cs.
void decompress_normal_v2(uint32_t packed, float out[3])
{
    const float x_bits = static_cast<float>((packed >> 12) & 0x3FF);
    const float y_bits = static_cast<float>((packed >> 22) & 0x3FF);

    float nx = (x_bits / 1023.0f) * 2.0f - 1.0f;
    float ny = (y_bits / 1023.0f) * 2.0f - 1.0f;
    const float nz = 1.0f - std::fabs(nx) - std::fabs(ny);

    const float negative_z = std::clamp(-nz, 0.0f, 1.0f);
    const float x_positive = nx >= 0.0f ? 1.0f : 0.0f;
    const float y_positive = ny >= 0.0f ? 1.0f : 0.0f;
    nx += negative_z * (1.0f - x_positive) + (-negative_z) * x_positive;
    ny += negative_z * (1.0f - y_positive) + (-negative_z) * y_positive;

    const float length = std::sqrt(nx * nx + ny * ny + nz * nz);
    const float inverse = length > 0.0f ? 1.0f / length : 0.0f;
    out[0] = nx * inverse;
    out[1] = ny * inverse;
    out[2] = nz * inverse;
}

void read_normals(const VertexStream& stream, uint32_t offset, uint32_t format, std::vector<float>& out)
{
    out.assign(stream.count * 3, 0.0f);
    for (size_t i = 0; i < stream.count; ++i) {
        const uint8_t* p = stream.data + i * stream.stride + offset;
        float* dst = out.data() + i * 3;
        switch (format) {
        case 6: // R32G32B32_FLOAT
            std::memcpy(dst, p, 12);
            break;
        case 42: { // R32_UINT packed normal
            uint32_t packed = 0;
            std::memcpy(&packed, p, 4);
            decompress_normal_v2(packed, dst);
            break;
        }
        case 28: // R8G8B8A8_UNORM version 1
            decompress_normal_v1(static_cast<float>(p[0]), static_cast<float>(p[1]), dst);
            break;
        default:
            s2::fail(S2_ERR_UNSUPPORTED, "unsupported normal format " + std::to_string(format));
        }
    }
}

// ---------------------------------------------------------------------------
// Model parsing
// ---------------------------------------------------------------------------

std::vector<BufferDescriptor> parse_buffer_descriptors(s2_kv3* document, s2_kv3_value array)
{
    std::vector<BufferDescriptor> descriptors;
    for (s2_kv3_value item : kv_array(document, array)) {
        BufferDescriptor descriptor;
        descriptor.block_index = static_cast<int32_t>(kv_int(kv_require(document, item, "m_nBlockIndex")));
        descriptor.element_count =
            static_cast<uint32_t>(kv_int(kv_require(document, item, "m_nElementCount")));
        descriptor.element_size =
            static_cast<uint32_t>(kv_int(kv_require(document, item, "m_nElementSizeInBytes")));
        if (auto compressed = kv_get(document, item, "m_bMeshoptCompressed")) {
            descriptor.meshopt_compressed = kv_bool(*compressed);
        }
        if (auto compressed = kv_get(document, item, "m_bCompressedZSTD")) {
            descriptor.zstd_compressed = kv_bool(*compressed);
        }
        if (descriptor.element_size == 0 || descriptor.element_count == 0) {
            s2::fail_parse("model buffer descriptor has zero size");
        }

        const auto fields = kv_get(document, item, "m_inputLayoutFields");
        for (s2_kv3_value field_value : kv_array(document, fields)) {
            Field field;
            field.semantic = kv_semantic(document, kv_require(document, field_value, "m_pSemanticName"));
            field.semantic_index =
                static_cast<int32_t>(kv_int(kv_require(document, field_value, "m_nSemanticIndex")));
            field.format = static_cast<uint32_t>(kv_int(kv_require(document, field_value, "m_Format")));
            field.offset = static_cast<uint32_t>(kv_int(kv_require(document, field_value, "m_nOffset")));
            descriptor.fields.push_back(std::move(field));
        }
        descriptors.push_back(std::move(descriptor));
    }
    return descriptors;
}

std::vector<float> read_floats_array(s2_kv3* document, const std::optional<s2_kv3_value>& value)
{
    std::vector<float> result;
    for (s2_kv3_value item : kv_array(document, value)) {
        switch (item.type) {
        case S2_KV3_DOUBLE:
            result.push_back(static_cast<float>(item.double_value));
            break;
        case S2_KV3_INT:
            result.push_back(static_cast<float>(item.int_value));
            break;
        case S2_KV3_UINT:
            result.push_back(static_cast<float>(item.uint_value));
            break;
        default:
            result.push_back(0.0f);
            break;
        }
    }
    return result;
}

int64_t parse_primitive_type(s2_kv3_value value)
{
    if (value.type == S2_KV3_STRING) {
        return kv_string(value) == "RENDER_PRIM_TRIANGLES" ? kTriangles : -1;
    }
    return kv_int(value);
}

std::vector<uint64_t> read_u64_array(s2_kv3* document, const std::optional<s2_kv3_value>& value)
{
    std::vector<uint64_t> result;
    for (s2_kv3_value item : kv_array(document, value)) {
        result.push_back(static_cast<uint64_t>(kv_int(item)));
    }
    return result;
}

using Mat4Array = std::array<float, 16>;

Mat4Array mat_identity()
{
    return {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
}

Mat4Array mat_multiply(const Mat4Array& a, const Mat4Array& b)
{
    Mat4Array result{};
    result.fill(0);
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            float sum = 0;
            for (int k = 0; k < 4; ++k) {
                sum += a[static_cast<size_t>(k * 4 + row)] * b[static_cast<size_t>(col * 4 + k)];
            }
            result[static_cast<size_t>(col * 4 + row)] = sum;
        }
    }
    return result;
}

// Local bone matrix T * R(quat xyzw) * S, column-major.
Mat4Array mat_from_pos_quat_scale(const float pos[3], const float quat_in[4], const float scale_in[3])
{
    float x = quat_in[0], y = quat_in[1], z = quat_in[2], w = quat_in[3];
    const float len = std::sqrt(x * x + y * y + z * z + w * w);
    if (len <= 0.0f) {
        x = 0; y = 0; z = 0; w = 1;
    } else {
        x /= len; y /= len; z /= len; w /= len;
    }
    const float xx = x * x, yy = y * y, zz = z * z;
    const float xy = x * y, xz = x * z, yz = y * z;
    const float wx = w * x, wy = w * y, wz = w * z;

    Mat4Array m = mat_identity();
    // Column-major: scale applies per column (col0 *= sx, col1 *= sy, col2 *= sz).
    m[0] = (1.0f - 2.0f * (yy + zz)) * scale_in[0];
    m[1] = (2.0f * (xy + wz)) * scale_in[0];
    m[2] = (2.0f * (xz - wy)) * scale_in[0];
    m[4] = (2.0f * (xy - wz)) * scale_in[1];
    m[5] = (1.0f - 2.0f * (xx + zz)) * scale_in[1];
    m[6] = (2.0f * (yz + wx)) * scale_in[1];
    m[8] = (2.0f * (xz + wy)) * scale_in[2];
    m[9] = (2.0f * (yz - wx)) * scale_in[2];
    m[10] = (1.0f - 2.0f * (xx + yy)) * scale_in[2];
    m[12] = pos[0];
    m[13] = pos[1];
    m[14] = pos[2];
    return m;
}

Mat4Array mat_invert_affine(const Mat4Array& m)
{
    const float a = m[0], b = m[4], c = m[8];
    const float d = m[1], e = m[5], f = m[9];
    const float g = m[2], h = m[6], i = m[10];
    const float det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    if (std::fabs(det) < 1e-12f) {
        return mat_identity();
    }
    const float inv_det = 1.0f / det;
    Mat4Array r = mat_identity();
    r[0] = (e * i - f * h) * inv_det;
    r[4] = (c * h - b * i) * inv_det;
    r[8] = (b * f - c * e) * inv_det;
    r[1] = (f * g - d * i) * inv_det;
    r[5] = (a * i - c * g) * inv_det;
    r[9] = (c * d - a * f) * inv_det;
    r[2] = (d * h - e * g) * inv_det;
    r[6] = (b * g - a * h) * inv_det;
    r[10] = (a * e - b * d) * inv_det;
    const float tx = m[12], ty = m[13], tz = m[14];
    r[12] = -(r[0] * tx + r[4] * ty + r[8] * tz);
    r[13] = -(r[1] * tx + r[5] * ty + r[9] * tz);
    r[14] = -(r[2] * tx + r[6] * ty + r[10] * tz);
    return r;
}

std::array<float, 3> read_vec3_kv(s2_kv3* document, const std::optional<s2_kv3_value>& value, size_t index)
{
    std::array<float, 3> result = {0, 0, 0};
    const auto items = kv_array(document, value);
    if (index >= items.size()) {
        return result;
    }
    const std::vector<float> components = read_floats_array(document, items[index]);
    for (size_t c = 0; c < components.size() && c < 3; ++c) {
        result[c] = components[c];
    }
    return result;
}

std::array<float, 4> read_vec4_kv(s2_kv3* document, const std::optional<s2_kv3_value>& value, size_t index)
{
    std::array<float, 4> result = {0, 0, 0, 1};
    const auto items = kv_array(document, value);
    if (index >= items.size()) {
        return result;
    }
    const std::vector<float> components = read_floats_array(document, items[index]);
    for (size_t c = 0; c < components.size() && c < 4; ++c) {
        result[c] = components[c];
    }
    return result;
}

float read_scalar_kv(s2_kv3* document, const std::optional<s2_kv3_value>& value, size_t index, float fallback)
{
    const auto items = kv_array(document, value);
    if (index >= items.size()) {
        return fallback;
    }
    const auto& item = items[index];
    switch (item.type) {
    case S2_KV3_DOUBLE:
        return static_cast<float>(item.double_value);
    case S2_KV3_INT:
        return static_cast<float>(item.int_value);
    case S2_KV3_UINT:
        return static_cast<float>(item.uint_value);
    case S2_KV3_BOOL:
        return item.int_value != 0 ? 1.0f : 0.0f;
    case S2_KV3_ARRAY: {
        const std::vector<float> components = read_floats_array(document, item);
        return components.empty() ? fallback : components[0];
    }
    default:
        return fallback;
    }
}

// Parses the DATA m_modelSkeleton parallel arrays and composes the bind
// pose down the hierarchy to derive inverse bind matrices.
void parse_model_skeleton(s2_model& model, s2_kv3* document, const s2_kv3_value& root)
{
    const auto skeleton = kv_get(document, root, "m_modelSkeleton");
    if (!skeleton || skeleton->type != S2_KV3_OBJECT) {
        return;
    }
    const auto names = kv_array(document, kv_get(document, *skeleton, "m_boneName"));
    if (names.empty()) {
        return;
    }
    const auto parents = kv_array(document, kv_get(document, *skeleton, "m_nParent"));
    const auto positions = kv_get(document, *skeleton, "m_bonePosParent");
    const auto rotations = kv_get(document, *skeleton, "m_boneRotParent");
    const auto scales = kv_get(document, *skeleton, "m_boneScaleParent");

    std::vector<Mat4Array> worlds(names.size());
    std::vector<char> computed(names.size(), 0);
    std::vector<char> visiting(names.size(), 0);
    const std::function<Mat4Array(size_t)> world_of = [&](size_t index) -> Mat4Array {
        if (computed[index]) {
            return worlds[index];
        }
        if (visiting[index]) {
            s2::fail_parse("cyclic bone parent chain in model skeleton");
        }
        visiting[index] = 1;
        const std::array<float, 3> pos = read_vec3_kv(document, positions, index);
        const std::array<float, 4> quat = read_vec4_kv(document, rotations, index);
        float scale_components[3] = {1, 1, 1};
        if (scales) {
            const auto scale_items = kv_array(document, scales);
            if (index < scale_items.size() && scale_items[index].type == S2_KV3_ARRAY) {
                const auto comps = read_floats_array(document, scale_items[index]);
                for (size_t c = 0; c < comps.size() && c < 3; ++c) {
                    scale_components[c] = comps[c];
                }
            } else {
                const float uniform = read_scalar_kv(document, scales, index, 1.0f);
                scale_components[0] = scale_components[1] = scale_components[2] = uniform;
            }
        }
        Mat4Array local = mat_from_pos_quat_scale(pos.data(), quat.data(), scale_components);
        int32_t parent = -1;
        if (index < parents.size()) {
            parent = static_cast<int32_t>(kv_int(parents[index]));
        }
        Mat4Array world = local;
        if (parent >= 0 && static_cast<size_t>(parent) < names.size() &&
            static_cast<size_t>(parent) != index) {
            world = mat_multiply(world_of(static_cast<size_t>(parent)), local);
        }
        worlds[index] = world;
        computed[index] = 1;
        visiting[index] = 0;
        return world;
    };

    model.bones.clear();
    for (size_t i = 0; i < names.size(); ++i) {
        s2_model::Bone bone;
        bone.name = kv_string(names[i]);
        bone.parent_index =
            i < parents.size() ? static_cast<int32_t>(kv_int(parents[i])) : -1;
        const Mat4Array inv = mat_invert_affine(world_of(i));
        std::memcpy(bone.inverse_bind_pose, inv.data(), sizeof(inv));
        model.bones.push_back(std::move(bone));
    }
}

// Reads LOD masks, switch distances, mesh-group tables and referenced
// meshes from the model's DATA block. Models without a DATA block simply
// declare none of this.
void parse_model_info(s2_model& model)
{
    s2_kv3* document = nullptr;
    s2_error error{};
    const s2_result result = s2_resource_data_kv3(model.resource, &document, &error);
    if (result == S2_ERR_NOT_FOUND) {
        return;
    }
    if (result != S2_OK) {
        s2::fail(result, std::string("cannot parse model DATA block: ") + error.message);
    }
    struct DocumentGuard {
        s2_kv3* document;
        ~DocumentGuard() { s2_kv3_free(document); }
    } guard{document};

    const s2_kv3_value root = kv_root(document);
    if (root.type != S2_KV3_OBJECT) {
        return;
    }

    model.lod_masks = read_u64_array(document, kv_get(document, root, "m_refLODGroupMasks"));
    model.lod_switch_distances =
        read_floats_array(document, kv_get(document, root, "m_lodGroupSwitchDistances"));
    model.mesh_group_masks = read_u64_array(document, kv_get(document, root, "m_refMeshGroupMasks"));
    if (auto value = kv_get(document, root, "m_nDefaultMeshGroupMask")) {
        model.default_mesh_group_mask = static_cast<uint64_t>(kv_int(*value));
    }
    for (s2_kv3_value item : kv_array(document, kv_get(document, root, "m_meshGroups"))) {
        model.mesh_group_names.push_back(kv_string(item));
    }
    const auto ref_meshes = kv_array(document, kv_get(document, root, "m_refMeshes"));
    for (size_t i = 0; i < ref_meshes.size(); ++i) {
        std::string name = kv_string(ref_meshes[i]);
        if (name.empty()) {
            continue; // slot filled by an embedded mesh
        }
        s2_model::ReferenceMesh reference;
        reference.mesh_index = static_cast<int32_t>(i);
        reference.lod_mask = i < model.lod_masks.size() ? model.lod_masks[i] : 0;
        reference.name = std::move(name);
        model.reference_meshes.push_back(std::move(reference));
    }

    parse_model_skeleton(model, document, root);

    for (s2_kv3_value item : kv_array(document, kv_get(document, root, "m_remappingTableStarts"))) {
        model.remap_starts.push_back(static_cast<int32_t>(kv_int(item)));
    }
    for (s2_kv3_value item : kv_array(document, kv_get(document, root, "m_remappingTable"))) {
        model.remap_table.push_back(static_cast<int32_t>(kv_int(item)));
    }
}

void parse_embedded_meshes(s2_model& model)
{
    s2_error error{};
    s2_block_view ctrl{};
    if (s2_resource_find_block(model.resource, S2_BLOCK_CTRL, &ctrl, &error) != S2_OK) {
        s2::fail_parse("model has no CTRL block");
    }

    s2_kv3* document = nullptr;
    if (s2_kv3_parse_auto(ctrl.data, ctrl.size, &document, &error) != S2_OK) {
        s2::fail_parse(std::string("cannot parse CTRL block: ") + error.message);
    }
    struct DocumentGuard {
        s2_kv3* document;
        ~DocumentGuard() { s2_kv3_free(document); }
    } guard{document};

    s2_kv3_value root = kv_root(document);
    const auto embedded = kv_get(document, root, "embedded_meshes");
    int32_t embedded_position = 0;
    for (s2_kv3_value mesh_value : kv_array(document, embedded)) {
        EmbeddedMesh mesh;
        mesh.mesh_index = embedded_position++;
        if (auto value = kv_get(document, mesh_value, "m_nMeshIndex")) {
            mesh.mesh_index = static_cast<int32_t>(kv_int(*value));
        }
        mesh.name = kv_string(kv_require(document, mesh_value, "m_Name"));
        mesh.data_block = static_cast<int32_t>(kv_int(kv_require(document, mesh_value, "m_nDataBlock")));
        mesh.vertex_buffers =
            parse_buffer_descriptors(document, kv_require(document, mesh_value, "m_vertexBuffers"));
        mesh.index_buffers =
            parse_buffer_descriptors(document, kv_require(document, mesh_value, "m_indexBuffers"));

        // Draw calls live in the MDAT block of this embedded mesh.
        s2_block_view mdat{};
        if (s2_resource_block_at(model.resource, static_cast<uint32_t>(mesh.data_block), &mdat, &error) !=
            S2_OK) {
            s2::fail_bounds("model embedded mesh data block is out of range");
        }
        s2_kv3* mdat_document = nullptr;
        if (s2_kv3_parse_auto(mdat.data, mdat.size, &mdat_document, &error) != S2_OK) {
            s2::fail_parse(std::string("cannot parse MDAT block: ") + error.message);
        }
        DocumentGuard mdat_guard{mdat_document};
        s2_kv3_value mdat_root = kv_root(mdat_document);

        if (model.bones.empty()) {
            if (const auto skeleton = kv_get(mdat_document, mdat_root, "m_skeleton")) {
                const auto bones = kv_array(mdat_document, kv_get(mdat_document, *skeleton, "m_bones"));
                std::vector<std::string> names;
                names.reserve(bones.size());
                for (const s2_kv3_value& bone_value : bones) {
                    auto name = kv_get(mdat_document, bone_value, "m_boneName");
                    names.push_back(name ? kv_string(*name) : std::string());
                }
                for (size_t bi = 0; bi < bones.size(); ++bi) {
                    s2_model::Bone bone;
                    bone.name = names[bi];
                    bone.parent_index = -1;
                    if (auto parent = kv_get(mdat_document, bones[bi], "m_parentName")) {
                        const std::string parent_name = kv_string(*parent);
                        for (size_t pi = 0; pi < names.size(); ++pi) {
                            if (names[pi] == parent_name && !parent_name.empty()) {
                                bone.parent_index = static_cast<int32_t>(pi);
                                break;
                            }
                        }
                    }
                    if (auto inv = kv_get(mdat_document, bones[bi], "m_invBindPose")) {
                        const std::vector<float> flat = read_floats_array(mdat_document, inv);
                        Mat4Array converted = mat_identity();
                        if (flat.size() >= 12) {
                            // Row-major 3x4 (or 4x4) -> column-major 4x4.
                            for (int row = 0; row < 3; ++row) {
                                for (int col = 0; col < 4; ++col) {
                                    converted[static_cast<size_t>(col * 4 + row)] =
                                        flat[static_cast<size_t>(row * 4 + col)];
                                }
                            }
                            if (flat.size() >= 16) {
                                for (int col = 0; col < 4; ++col) {
                                    converted[static_cast<size_t>(col * 4 + 3)] =
                                        flat[static_cast<size_t>(3 * 4 + col)];
                                }
                            }
                        }
                        std::memcpy(bone.inverse_bind_pose, converted.data(), sizeof(converted));
                    }
                    model.bones.push_back(std::move(bone));
                }
            }
        }

        for (s2_kv3_value scene_object : kv_array(mdat_document, kv_get(mdat_document, mdat_root, "m_sceneObjects"))) {
            const std::vector<float> bounds_min =
                read_floats_array(mdat_document, kv_get(mdat_document, scene_object, "m_vMinBounds"));
            const std::vector<float> bounds_max =
                read_floats_array(mdat_document, kv_get(mdat_document, scene_object, "m_vMaxBounds"));

            for (s2_kv3_value draw_value :
                 kv_array(mdat_document, kv_get(mdat_document, scene_object, "m_drawCalls"))) {
                DrawCall draw;
                if (auto value = kv_get(mdat_document, draw_value, "m_nVertexCount")) {
                    draw.vertex_count = static_cast<uint32_t>(kv_int(*value));
                }
                if (auto value = kv_get(mdat_document, draw_value, "m_nIndexCount")) {
                    draw.index_count = static_cast<uint32_t>(kv_int(*value));
                }
                if (auto value = kv_get(mdat_document, draw_value, "m_nBaseVertex")) {
                    draw.base_vertex = static_cast<uint32_t>(kv_int(*value));
                }
                if (auto value = kv_get(mdat_document, draw_value, "m_nStartIndex")) {
                    draw.start_index = static_cast<uint32_t>(kv_int(*value));
                }
                if (auto index_buffer = kv_get(mdat_document, draw_value, "m_indexBuffer")) {
                    if (auto value = kv_get(mdat_document, *index_buffer, "m_hBuffer")) {
                        draw.index_buffer = static_cast<int32_t>(kv_int(*value));
                    }
                }
                for (s2_kv3_value vertex_buffer :
                     kv_array(mdat_document, kv_get(mdat_document, draw_value, "m_vertexBuffers"))) {
                    if (auto value = kv_get(mdat_document, vertex_buffer, "m_hBuffer")) {
                        draw.vertex_buffers.push_back(static_cast<int32_t>(kv_int(*value)));
                    }
                }
                if (auto value = kv_get(mdat_document, draw_value, "m_material")) {
                    draw.material = kv_string(*value);
                }
                if (auto value = kv_get(mdat_document, draw_value, "m_nPrimitiveType")) {
                    draw.primitive_type = parse_primitive_type(*value);
                }
                if (bounds_min.size() == 3 && bounds_max.size() == 3) {
                    for (int i = 0; i < 3; ++i) {
                        draw.bounds_min[i] = bounds_min[static_cast<size_t>(i)];
                        draw.bounds_max[i] = bounds_max[static_cast<size_t>(i)];
                    }
                }
                mesh.draw_calls.push_back(std::move(draw));
            }
        }

        model.embedded.push_back(std::move(mesh));
    }

    for (size_t embedded_index = 0; embedded_index < model.embedded.size(); ++embedded_index) {
        const EmbeddedMesh& mesh = model.embedded[embedded_index];
        for (size_t draw_index = 0; draw_index < mesh.draw_calls.size(); ++draw_index) {
            if (mesh.draw_calls[draw_index].primitive_type != kTriangles) {
                continue;
            }
            model.slots.push_back(ModelSlot{embedded_index, draw_index});
        }
    }
}

void decode_embedded_buffers(s2_model& model, EmbeddedMesh& mesh)
{
    if (mesh.buffers_decoded) {
        return;
    }
    mesh.decoded_vertex.reserve(mesh.vertex_buffers.size());
    for (const BufferDescriptor& descriptor : mesh.vertex_buffers) {
        mesh.decoded_vertex.push_back(decode_buffer(descriptor, model.resource, true));
    }
    mesh.decoded_index.reserve(mesh.index_buffers.size());
    for (const BufferDescriptor& descriptor : mesh.index_buffers) {
        mesh.decoded_index.push_back(decode_buffer(descriptor, model.resource, false));
    }
    mesh.buffers_decoded = true;
}


// Blend indices. Always expands to 4 joints per vertex.
void read_blend_indices(const VertexStream& stream, uint32_t offset, uint32_t format,
                        std::vector<uint16_t>& out)
{
    out.assign(stream.count * 4, 0);
    auto clamp_index = [](int64_t value) -> uint16_t {
        if (value < 0) {
            return 0;
        }
        return static_cast<uint16_t>(std::min<int64_t>(value, 65535));
    };
    for (size_t i = 0; i < stream.count; ++i) {
        const uint8_t* ptr = stream.data + i * stream.stride + offset;
        uint16_t* dst = out.data() + i * 4;
        switch (format) {
        case 38: { // R16G16_SINT: two joints, duplicated like VRF
            int16_t a = 0, b = 0;
            std::memcpy(&a, ptr, 2);
            std::memcpy(&b, ptr + 2, 2);
            dst[0] = clamp_index(a);
            dst[1] = clamp_index(b);
            dst[2] = clamp_index(b);
            dst[3] = clamp_index(b);
            break;
        }
        case 30: // R8G8B8A8_UINT
            for (int c = 0; c < 4; ++c) {
                dst[c] = ptr[c];
            }
            break;
        case 14: // R16G16B16A16_SINT
            for (int c = 0; c < 4; ++c) {
                int16_t v = 0;
                std::memcpy(&v, ptr + c * 2, 2);
                dst[c] = clamp_index(v);
            }
            break;
        case 12: // R16G16B16A16_UINT
            for (int c = 0; c < 4; ++c) {
                uint16_t v = 0;
                std::memcpy(&v, ptr + c * 2, 2);
                dst[c] = v;
            }
            break;
        case 4: // R32G32B32A32_SINT
            for (int c = 0; c < 4; ++c) {
                int32_t v = 0;
                std::memcpy(&v, ptr + c * 4, 4);
                dst[c] = clamp_index(v);
            }
            break;
        default:
            s2::fail(S2_ERR_UNSUPPORTED, "unsupported BLENDINDICES format " + std::to_string(format));
        }
    }
}

// Raw blend weight components (count varies by format).
void read_blend_weight_components(const VertexStream& stream, uint32_t offset, uint32_t format,
                                  std::vector<float>& out, size_t& components)
{
    switch (format) {
    case 28: // R8G8B8A8_UNORM
        components = 4;
        break;
    case 35: // R16G16_UNORM
        components = 2;
        break;
    case 11: // R16G16B16A16_UNORM
        components = 8;
        break;
    default:
        s2::fail(S2_ERR_UNSUPPORTED, "unsupported blend weight format " + std::to_string(format));
    }
    out.assign(stream.count * components, 0.0f);
    for (size_t i = 0; i < stream.count; ++i) {
        const uint8_t* ptr = stream.data + i * stream.stride + offset;
        float* dst = out.data() + i * components;
        if (format == 28) {
            for (size_t c = 0; c < 4; ++c) {
                dst[c] = static_cast<float>(ptr[c]) / 255.0f;
            }
        } else {
            for (size_t c = 0; c < components; ++c) {
                uint16_t v = 0;
                std::memcpy(&v, ptr + c * 2, 2);
                dst[c] = static_cast<float>(v) / 65535.0f;
            }
        }
    }
}

void build_mesh(s2_model& model, const ModelSlot& slot, DecodedMesh& out)
{
    EmbeddedMesh& mesh = model.embedded[slot.embedded];
    decode_embedded_buffers(model, mesh);
    const DrawCall& draw = mesh.draw_calls[slot.draw_call];

    out.material = draw.material;
    out.mesh_index = mesh.mesh_index;
    const auto mask_at = [](const std::vector<uint64_t>& masks, int32_t mesh_index) -> uint64_t {
        if (mesh_index < 0 || static_cast<size_t>(mesh_index) >= masks.size()) {
            return 0;
        }
        return masks[static_cast<size_t>(mesh_index)];
    };
    out.lod_mask = mask_at(model.lod_masks, mesh.mesh_index);
    out.mesh_group_mask = mask_at(model.mesh_group_masks, mesh.mesh_index);

    // Merge attributes from all vertex buffers used by the draw call.
    size_t vertex_count = 0;
    for (int32_t buffer_index : draw.vertex_buffers) {
        if (buffer_index < 0 || static_cast<size_t>(buffer_index) >= mesh.vertex_buffers.size()) {
            s2::fail_bounds("draw call references an invalid vertex buffer");
        }
        vertex_count = std::max<size_t>(vertex_count, mesh.vertex_buffers[static_cast<size_t>(buffer_index)].element_count);
    }
    if (vertex_count == 0) {
        s2::fail_parse("draw call has no vertex buffers");
    }

    bool has_position = false;
    bool has_blend_indices = false;
    bool has_blend_weights = false;
    std::vector<uint16_t> raw_blend_indices;
    std::vector<float> raw_blend_weights;
    size_t weight_components = 0;
    for (int32_t buffer_index : draw.vertex_buffers) {
        if (buffer_index < 0 || static_cast<size_t>(buffer_index) >= mesh.vertex_buffers.size()) {
            s2::fail_bounds("draw call references an invalid vertex buffer");
        }
        const BufferDescriptor& descriptor = mesh.vertex_buffers[static_cast<size_t>(buffer_index)];
        const std::vector<uint8_t>& data = mesh.decoded_vertex[static_cast<size_t>(buffer_index)];
        if (data.size() < static_cast<size_t>(descriptor.element_count) * descriptor.element_size) {
            s2::fail_bounds("decoded vertex buffer is smaller than its descriptor");
        }
        const VertexStream stream{data.data(), descriptor.element_count, descriptor.element_size};

        for (const Field& field : descriptor.fields) {
            if (field.semantic == "POSITION" && !has_position) {
                read_vec3(stream, field.offset, field.format, out.positions);
                has_position = true;
            } else if (field.semantic == "NORMAL" && !out.has_normals) {
                read_normals(stream, field.offset, field.format, out.normals);
                out.has_normals = true;
            } else if (field.semantic == "TEXCOORD" && field.semantic_index == 0 && !out.has_uvs) {
                read_uv(stream, field.offset, field.format, out.uvs);
                out.has_uvs = true;
            } else if (field.semantic == "BLENDINDICES" && !has_blend_indices) {
                read_blend_indices(stream, field.offset, field.format, raw_blend_indices);
                has_blend_indices = true;
            } else if ((field.semantic == "BLENDWEIGHT" || field.semantic == "BLENDWEIGHTS") &&
                       !has_blend_weights) {
                read_blend_weight_components(stream, field.offset, field.format, raw_blend_weights,
                                             weight_components);
                has_blend_weights = true;
            }
        }
    }
    if (!has_position) {
        s2::fail(S2_ERR_UNSUPPORTED, "draw call has no supported POSITION attribute");
    }
    out.positions.resize(vertex_count * 3);

    if (has_blend_indices) {
        out.blend_count = 4;
        // Remap mesh-local joints to model skeleton indices when the model
        // declares a remap slice for this mesh; unknown joints clamp to 0.
        int32_t remap_start = -1;
        int32_t remap_length = 0;
        const int32_t mesh_index = mesh.mesh_index;
        if (mesh_index >= 0 && static_cast<size_t>(mesh_index) < model.remap_starts.size()) {
            remap_start = model.remap_starts[static_cast<size_t>(mesh_index)];
            const int32_t next = mesh_index + 1 < static_cast<int32_t>(model.remap_starts.size())
                                     ? model.remap_starts[static_cast<size_t>(mesh_index) + 1]
                                     : static_cast<int32_t>(model.remap_table.size());
            remap_length = next - remap_start;
        }
        out.blend_indices.resize(vertex_count * 4);
        for (size_t i = 0; i < vertex_count * 4; ++i) {
            const int64_t raw = raw_blend_indices.empty() ? 0 : raw_blend_indices[i];
            int64_t mapped = raw;
            if (remap_start >= 0) {
                mapped = (raw < remap_length && remap_start + raw < static_cast<int64_t>(model.remap_table.size()))
                             ? model.remap_table[static_cast<size_t>(remap_start + raw)]
                             : 0;
            }
            out.blend_indices[i] = static_cast<uint16_t>(std::clamp<int64_t>(mapped, 0, 65535));
        }

        out.blend_weights.assign(vertex_count * 4, 0.0f);
        if (has_blend_weights) {
            for (size_t v = 0; v < vertex_count; ++v) {
                for (size_t c = 0; c < 4 && c < weight_components; ++c) {
                    out.blend_weights[v * 4 + c] = raw_blend_weights[v * weight_components + c];
                }
            }
        } else {
            for (size_t v = 0; v < vertex_count; ++v) {
                out.blend_weights[v * 4] = 1.0f;
            }
        }
        // Zero-weight vertices fall back to full weight on joint slot 0.
        for (size_t v = 0; v < vertex_count; ++v) {
            float sum = 0;
            for (int c = 0; c < 4; ++c) {
                sum += out.blend_weights[v * 4 + c];
            }
            if (sum <= 0.0f) {
                out.blend_weights[v * 4] = 1.0f;
            }
        }
    }

    // Indices.
    if (draw.index_buffer >= 0) {
        if (static_cast<size_t>(draw.index_buffer) >= mesh.index_buffers.size()) {
            s2::fail_bounds("draw call references an invalid index buffer");
        }
        const BufferDescriptor& descriptor = mesh.index_buffers[static_cast<size_t>(draw.index_buffer)];
        const std::vector<uint8_t>& data = mesh.decoded_index[static_cast<size_t>(draw.index_buffer)];
        if (descriptor.element_size != 2 && descriptor.element_size != 4) {
            s2::fail(S2_ERR_UNSUPPORTED, "unsupported index buffer element size");
        }
        if (static_cast<uint64_t>(draw.start_index) + draw.index_count > descriptor.element_count) {
            s2::fail_bounds("draw call index range is outside the index buffer");
        }
        out.indices.resize(draw.index_count);
        for (uint32_t i = 0; i < draw.index_count; ++i) {
            const size_t position = static_cast<size_t>(draw.start_index + i) * descriptor.element_size;
            uint32_t index = 0;
            if (descriptor.element_size == 2) {
                uint16_t value = 0;
                std::memcpy(&value, data.data() + position, 2);
                index = value;
            } else {
                std::memcpy(&index, data.data() + position, 4);
            }
            out.indices[i] = draw.base_vertex + index;
        }
    } else {
        // Non-indexed draw.
        out.indices.resize(draw.vertex_count);
        for (uint32_t i = 0; i < draw.vertex_count; ++i) {
            out.indices[i] = draw.base_vertex + i;
        }
    }

    // Bounds over the referenced vertices.
    float minimum[3] = {std::numeric_limits<float>::max(), std::numeric_limits<float>::max(),
                        std::numeric_limits<float>::max()};
    float maximum[3] = {-std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(),
                        -std::numeric_limits<float>::max()};
    for (uint32_t index : out.indices) {
        if (static_cast<size_t>(index) >= vertex_count) {
            s2::fail_bounds("draw call index references a vertex outside the buffer");
        }
        const float* position = out.positions.data() + static_cast<size_t>(index) * 3;
        for (int c = 0; c < 3; ++c) {
            minimum[c] = std::min(minimum[c], position[c]);
            maximum[c] = std::max(maximum[c], position[c]);
        }
    }
    if (out.indices.empty()) {
        for (int c = 0; c < 3; ++c) {
            minimum[c] = maximum[c] = 0.0f;
        }
    }
    for (int c = 0; c < 3; ++c) {
        out.bounds_min[c] = minimum[c];
        out.bounds_max[c] = maximum[c];
    }
}

} // namespace

namespace {

s2_model* check_handle(const s2_model* model)
{
    if (model == nullptr || model->magic != kMagic) {
        s2::fail(S2_ERR_INVALID_ARGUMENT, "invalid s2_model handle");
    }
    return const_cast<s2_model*>(model);
}

} // namespace

namespace s2::model_internal {

s2_resource* resource_of(s2_model* model)
{
    return check_handle(model)->resource;
}

} // namespace s2::model_internal

namespace {

} // namespace

extern "C" {

s2_result s2_model_from_resource(const s2_resource* resource, s2_model** out, s2_error* error)
{
    return s2::guard(error, [&] {
        if (resource == nullptr || out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "s2_model_from_resource requires a resource and output");
        }
        *out = nullptr;
        auto model = std::make_unique<s2_model>();
        model->resource = const_cast<s2_resource*>(resource);
        parse_model_info(*model);
        parse_embedded_meshes(*model);
        // Only retain once parsing succeeded.
        s2_resource_retain(model->resource);
        *out = model.release();
    });
}

void s2_model_free(s2_model* model)
{
    if (model == nullptr || model->magic != kMagic) {
        return;
    }
    model->magic = 0;
    if (model->resource != nullptr) {
        s2_resource_release(model->resource);
    }
    delete model;
}

size_t s2_model_mesh_count(const s2_model* model)
{
    try {
        return check_handle(model)->slots.size();
    } catch (...) {
        return 0;
    }
}

s2_result s2_model_mesh_at(const s2_model* model, size_t index, s2_mesh_view* out, s2_error* error)
{
    return s2::guard(error, [&] {
        s2_model* handle = check_handle(model);
        if (out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "s2_model_mesh_at requires an output view");
        }
        if (index >= handle->slots.size()) {
            s2::fail(S2_ERR_BOUNDS, "model mesh index out of range");
        }

        std::lock_guard lock(handle->mutex);
        auto& entry = handle->cache[index];
        if (!entry) {
            auto decoded = std::make_unique<DecodedMesh>();
            build_mesh(*handle, handle->slots[index], *decoded);
            entry = std::move(decoded);
        }

        const DecodedMesh& mesh = *entry;
        out->positions = mesh.positions.data();
        out->normals = mesh.has_normals ? mesh.normals.data() : nullptr;
        out->uvs = mesh.has_uvs ? mesh.uvs.data() : nullptr;
        out->vertex_count = mesh.positions.size() / 3;
        out->indices = mesh.indices.data();
        out->index_count = mesh.indices.size();
        for (int c = 0; c < 3; ++c) {
            out->bounds_min[c] = mesh.bounds_min[c];
            out->bounds_max[c] = mesh.bounds_max[c];
        }
        out->material_path = mesh.material.c_str();
        out->mesh_index = mesh.mesh_index;
        out->lod_mask = mesh.lod_mask;
        out->mesh_group_mask = mesh.mesh_group_mask;
        out->blend_indices = mesh.blend_count > 0 ? mesh.blend_indices.data() : nullptr;
        out->blend_weights = mesh.blend_count > 0 ? mesh.blend_weights.data() : nullptr;
        out->blend_count = mesh.blend_count;
    });
}
uint32_t s2_model_lod_level_count(const s2_model* model)
{
    try {
        const s2_model* handle = check_handle(model);
        uint64_t combined = 0;
        for (uint64_t mask : handle->lod_masks) {
            combined |= mask;
        }
        const uint32_t from_mask =
            static_cast<uint32_t>(std::bit_width(combined));
        return std::max(from_mask, static_cast<uint32_t>(handle->lod_switch_distances.size()));
    } catch (...) {
        return 0;
    }
}

s2_result s2_model_lod_switch_distance(const s2_model* model, uint32_t level, float* out, s2_error* error)
{
    return s2::guard(error, [&] {
        const s2_model* handle = check_handle(model);
        if (out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "switch distance requires an output value");
        }
        if (level >= handle->lod_switch_distances.size()) {
            s2::fail(S2_ERR_BOUNDS, "LOD level has no switch distance");
        }
        *out = handle->lod_switch_distances[level];
    });
}

uint64_t s2_model_mesh_lod_mask(const s2_model* model, int32_t mesh_index)
{
    try {
        const s2_model* handle = check_handle(model);
        if (mesh_index < 0 || static_cast<size_t>(mesh_index) >= handle->lod_masks.size()) {
            return 0;
        }
        return handle->lod_masks[static_cast<size_t>(mesh_index)];
    } catch (...) {
        return 0;
    }
}

bool s2_model_mesh_in_lod(const s2_model* model, int32_t mesh_index, uint32_t level)
{
    try {
        const s2_model* handle = check_handle(model);
        if (mesh_index < 0 || static_cast<size_t>(mesh_index) >= handle->lod_masks.size()) {
            return true; // no entry: present in every level
        }
        if (level >= 64) {
            return false;
        }
        return (handle->lod_masks[static_cast<size_t>(mesh_index)] & (1ull << level)) != 0;
    } catch (...) {
        return false;
    }
}

size_t s2_model_mesh_count_for_lod(const s2_model* model, uint32_t level)
{
    try {
        const s2_model* handle = check_handle(model);
        size_t count = 0;
        for (const ModelSlot& slot : handle->slots) {
            if (s2_model_mesh_in_lod(handle, handle->embedded[slot.embedded].mesh_index, level)) {
                ++count;
            }
        }
        return count;
    } catch (...) {
        return 0;
    }
}

int32_t s2_model_select_lod(const s2_model* model, float metric)
{
    try {
        const s2_model* handle = check_handle(model);
        uint64_t combined = 0;
        for (uint64_t mask : handle->lod_masks) {
            combined |= mask;
        }
        if (combined == 0) {
            return 0;
        }
        int32_t target = std::countr_zero(combined);
        for (uint32_t level = 0; level < 64; ++level) {
            if ((combined & (1ull << level)) == 0) {
                continue;
            }
            if (level < handle->lod_switch_distances.size() &&
                handle->lod_switch_distances[level] <= metric) {
                target = static_cast<int32_t>(level);
            }
        }
        return target;
    } catch (...) {
        return 0;
    }
}

uint64_t s2_model_default_mesh_group_mask(const s2_model* model)
{
    try {
        return check_handle(model)->default_mesh_group_mask;
    } catch (...) {
        return 0;
    }
}

size_t s2_model_mesh_group_count(const s2_model* model)
{
    try {
        return check_handle(model)->mesh_group_names.size();
    } catch (...) {
        return 0;
    }
}

s2_result s2_model_mesh_group_name_at(const s2_model* model, size_t index, const char** out,
                                      s2_error* error)
{
    return s2::guard(error, [&] {
        const s2_model* handle = check_handle(model);
        if (out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "mesh group name requires an output pointer");
        }
        if (index >= handle->mesh_group_names.size()) {
            s2::fail(S2_ERR_BOUNDS, "mesh group index out of range");
        }
        *out = handle->mesh_group_names[index].c_str();
    });
}

size_t s2_model_reference_mesh_count(const s2_model* model)
{
    try {
        return check_handle(model)->reference_meshes.size();
    } catch (...) {
        return 0;
    }
}

s2_result s2_model_reference_mesh_at(const s2_model* model, size_t index, int32_t* mesh_index,
                                     uint64_t* lod_mask, const char** name, s2_error* error)
{
    return s2::guard(error, [&] {
        const s2_model* handle = check_handle(model);
        if (mesh_index == nullptr || lod_mask == nullptr || name == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "reference mesh requires all output pointers");
        }
        if (index >= handle->reference_meshes.size()) {
            s2::fail(S2_ERR_BOUNDS, "reference mesh index out of range");
        }
        const auto& reference = handle->reference_meshes[index];
        *mesh_index = reference.mesh_index;
        *lod_mask = reference.lod_mask;
        *name = reference.name.c_str();
    });
}

size_t s2_model_bone_count(const s2_model* model)
{
    try {
        return check_handle(model)->bones.size();
    } catch (...) {
        return 0;
    }
}

s2_result s2_model_bone_at(const s2_model* model, size_t index, s2_bone_view* out, s2_error* error)
{
    return s2::guard(error, [&] {
        const s2_model* handle = check_handle(model);
        if (out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "bone access requires an output view");
        }
        if (index >= handle->bones.size()) {
            s2::fail(S2_ERR_BOUNDS, "bone index out of range");
        }
        const auto& bone = handle->bones[index];
        out->name = bone.name.c_str();
        out->parent_index = bone.parent_index;
        std::memcpy(out->inverse_bind_pose, bone.inverse_bind_pose, sizeof(out->inverse_bind_pose));
    });
}

} // extern "C"
