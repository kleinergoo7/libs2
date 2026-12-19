// SPDX-License-Identifier: MIT
// Source 2 model/mesh decoding. The data layout follows ValveResourceFormat's
// Model.cs, Mesh.cs and VBIB.cs (MIT, ValveResourceFormat contributors).
#include <libs2/s2_model.h>

#include "core/core_internal.h"

#include <libs2/s2_kv3.h>

#include <algorithm>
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
    std::vector<uint32_t> indices;
    float bounds_min[3] = {0, 0, 0};
    float bounds_max[3] = {0, 0, 0};
    std::string material;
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
    for (s2_kv3_value mesh_value : kv_array(document, embedded)) {
        EmbeddedMesh mesh;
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

void build_mesh(s2_model& model, const ModelSlot& slot, DecodedMesh& out)
{
    EmbeddedMesh& mesh = model.embedded[slot.embedded];
    decode_embedded_buffers(model, mesh);
    const DrawCall& draw = mesh.draw_calls[slot.draw_call];

    out.material = draw.material;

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
            }
        }
    }
    if (!has_position) {
        s2::fail(S2_ERR_UNSUPPORTED, "draw call has no supported POSITION attribute");
    }
    out.positions.resize(vertex_count * 3);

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
    });
}

} // extern "C"
