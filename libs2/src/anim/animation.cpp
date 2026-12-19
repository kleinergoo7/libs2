// SPDX-License-Identifier: MIT
// Legacy (AG1) embedded animation decoding. The segment/container/channel
// layout follows ValveResourceFormat's ModelAnimation implementation (MIT,
// ValveResourceFormat contributors): AnimationSegmentTable, the
// CCompressed* segment decoders, and SequenceAnimation frame decoding.
#include <libs2/s2_animation.h>

#include "core/core_internal.h"
#include "mesh/model_internal.h"
#include <libs2/s2_kv3.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace {

constexpr uint32_t kMagic = 0x4D494253u; // "S2MB"

// ---------------------------------------------------------------------------
// Small KV3 helpers over the public C API
// ---------------------------------------------------------------------------

struct KvDocument {
    s2_kv3* document = nullptr;
    ~KvDocument() { s2_kv3_free(document); }
    KvDocument(const KvDocument&) = delete;
    KvDocument& operator=(const KvDocument&) = delete;
    KvDocument() = default;
};

s2_kv3_value kv_root(s2_kv3* document)
{
    s2_kv3_value value{};
    s2_error error{};
    if (s2_kv3_root(document, &value, &error) != S2_OK) {
        s2::fail_parse(std::string("cannot read animation KV3 root: ") + error.message);
    }
    return value;
}

std::optional<s2_kv3_value> kv_get(s2_kv3* document, const s2_kv3_value& object, const char* key)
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
            s2::fail_parse("cannot read animation KV3 array element");
        }
        items.push_back(item);
    }
    return items;
}

std::string kv_string(const s2_kv3_value& value)
{
    if (value.type != S2_KV3_STRING || value.string == nullptr) {
        return {};
    }
    return std::string(value.string, value.string_length);
}

int64_t kv_int(const s2_kv3_value& value)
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

float kv_float(const s2_kv3_value& value)
{
    switch (value.type) {
    case S2_KV3_DOUBLE:
        return static_cast<float>(value.double_value);
    case S2_KV3_INT:
        return static_cast<float>(value.int_value);
    case S2_KV3_UINT:
        return static_cast<float>(value.uint_value);
    default:
        return 0.0f;
    }
}

bool kv_bool(const s2_kv3_value& value)
{
    if (value.type == S2_KV3_BOOL) {
        return value.int_value != 0;
    }
    return kv_int(value) != 0;
}

std::vector<uint8_t> kv_blob(s2_kv3* document, const s2_kv3_value& value)
{
    const uint8_t* data = nullptr;
    size_t size = 0;
    s2_error error{};
    if (value.type != S2_KV3_BLOB ||
        s2_kv3_blob_data(document, value, &data, &size, &error) != S2_OK) {
        s2::fail_parse("expected a binary blob in animation data");
    }
    return std::vector<uint8_t>(data, data + size);
}

std::string lower_ascii(std::string value)
{
    for (char& c : value) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return value;
}

// ---------------------------------------------------------------------------
// Matrix helpers (column-major)
// ---------------------------------------------------------------------------

using Mat4 = std::array<float, 16>;
using Vec3 = std::array<float, 3>;
using Quat = std::array<float, 4>; // xyzw

Mat4 mat_identity()
{
    return {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
}

Mat4 mat_multiply(const Mat4& a, const Mat4& b)
{
    Mat4 result{};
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

Mat4 mat_invert_affine(const Mat4& m)
{
    const float a = m[0], b = m[4], c = m[8];
    const float d = m[1], e = m[5], f = m[9];
    const float g = m[2], h = m[6], i = m[10];
    const float det = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
    if (std::fabs(det) < 1e-12f) {
        return mat_identity();
    }
    const float inv_det = 1.0f / det;
    Mat4 r = mat_identity();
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

Mat4 mat_from_pos_quat_scale(const Vec3& pos, const Quat& quat_in, float scale)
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
    Mat4 m = mat_identity();
    m[0] = (1.0f - 2.0f * (yy + zz)) * scale;
    m[1] = (2.0f * (xy + wz)) * scale;
    m[2] = (2.0f * (xz - wy)) * scale;
    m[4] = (2.0f * (xy - wz)) * scale;
    m[5] = (1.0f - 2.0f * (xx + zz)) * scale;
    m[6] = (2.0f * (yz + wx)) * scale;
    m[8] = (2.0f * (xz + wy)) * scale;
    m[9] = (2.0f * (yz - wx)) * scale;
    m[10] = (1.0f - 2.0f * (xx + yy)) * scale;
    m[12] = pos[0];
    m[13] = pos[1];
    m[14] = pos[2];
    return m;
}

Quat quat_from_rotation_columns(const Mat4& m)
{
    // m is column-major rotation (assumed uniform-scale-free).
    const float m00 = m[0], m10 = m[1], m20 = m[2];
    const float m01 = m[4], m11 = m[5], m21 = m[6];
    const float m02 = m[8], m12 = m[9], m22 = m[10];
    const float trace = m00 + m11 + m22;
    Quat q{};
    if (trace > 0.0f) {
        const float s = std::sqrt(trace + 1.0f) * 2.0f;
        q = {(m21 - m12) / s, (m02 - m20) / s, (m10 - m01) / s, 0.25f * s};
    } else if (m00 > m11 && m00 > m22) {
        const float s = std::sqrt(1.0f + m00 - m11 - m22) * 2.0f;
        q = {0.25f * s, (m01 + m10) / s, (m02 + m20) / s, (m21 - m12) / s};
    } else if (m11 > m22) {
        const float s = std::sqrt(1.0f + m11 - m00 - m22) * 2.0f;
        q = {(m01 + m10) / s, 0.25f * s, (m12 + m21) / s, (m02 - m20) / s};
    } else {
        const float s = std::sqrt(1.0f + m22 - m00 - m11) * 2.0f;
        q = {(m02 + m20) / s, (m12 + m21) / s, 0.25f * s, (m10 - m01) / s};
    }
    const float len = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (len > 0.0f) {
        for (float& v : q) {
            v /= len;
        }
    }
    return q;
}

Quat quat_slerp(Quat a, Quat b, float t)
{
    auto normalize = [](Quat q) {
        const float len = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
        if (len <= 0.0f) {
            return Quat{0, 0, 0, 1};
        }
        for (float& v : q) {
            v /= len;
        }
        return q;
    };
    a = normalize(a);
    b = normalize(b);
    float dot = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3];
    if (dot < 0.0f) {
        for (float& v : b) {
            v = -v;
        }
        dot = -dot;
    }
    if (dot > 0.9995f) {
        Quat result{};
        for (int i = 0; i < 4; ++i) {
            result[static_cast<size_t>(i)] = a[static_cast<size_t>(i)] + t * (b[static_cast<size_t>(i)] - a[static_cast<size_t>(i)]);
        }
        return normalize(result);
    }
    const float theta = std::acos(std::clamp(dot, -1.0f, 1.0f));
    const float sin_theta = std::sin(theta);
    const float wa = std::sin((1.0f - t) * theta) / sin_theta;
    const float wb = std::sin(t * theta) / sin_theta;
    Quat result{};
    for (int i = 0; i < 4; ++i) {
        result[static_cast<size_t>(i)] = wa * a[static_cast<size_t>(i)] + wb * b[static_cast<size_t>(i)];
    }
    return result;
}

Quat quat_multiply(const Quat& a, const Quat& b)
{
    // Hamilton product a*b (apply b first, then a), xyzw.
    Quat result{
        a[3] * b[0] + a[0] * b[3] + a[1] * b[2] - a[2] * b[1],
        a[3] * b[1] - a[0] * b[2] + a[1] * b[3] + a[2] * b[0],
        a[3] * b[2] + a[0] * b[1] - a[1] * b[0] + a[2] * b[3],
        a[3] * b[3] - a[0] * b[0] - a[1] * b[1] - a[2] * b[2],
    };
    const float len = std::sqrt(result[0] * result[0] + result[1] * result[1] + result[2] * result[2] +
                                result[3] * result[3]);
    if (len > 0.0f) {
        for (float& v : result) {
            v /= len;
        }
    }
    return result;
}

// ---------------------------------------------------------------------------
// Animation structures
// ---------------------------------------------------------------------------

enum class Attribute : int32_t { Unknown = 0, Position = 1, Angle = 2, Scale = 3, Data = 4, User = 5 };

enum class DecoderKind {
    None,
    StaticFloat,
    FullFloat,
    StaticVector3,
    StaticFullVector3,
    DeltaVector3,
    AnimVector3,
    FullVector3,
    StaticQuaternion,
    AnimQuaternion,
    FullQuaternion,
    StaticBool,
    FullBool,
};

struct BoneBind {
    std::string name;
    int32_t parent = -1;
    Vec3 position = {0, 0, 0};
    Quat rotation = {0, 0, 0, 1};
    float scale = 1.0f;
};

struct Channel {
    Attribute attribute = Attribute::Unknown;
    std::vector<int32_t> remap; // per bone: element index or -1 (bone channels only)
};

struct Segment {
    DecoderKind kind = DecoderKind::None;
    Attribute attribute = Attribute::Unknown;
    std::vector<int32_t> wanted; // per entry: position in segment data
    std::vector<int32_t> remap;  // per entry: bone index
    std::vector<uint8_t> data;
    int32_t element_count = 1;
    bool enabled = false;
};

struct FrameBlock {
    int32_t start = 0;
    int32_t end = 0;
    std::vector<int64_t> segments;
};

struct Clip {
    std::string name;
    float fps = 0.0f;
    int32_t frame_count = 0;
    bool looping = false;
    bool additive = false;
    std::vector<FrameBlock> blocks;
};

struct LocalBone {
    Vec3 position = {0, 0, 0};
    Quat rotation = {0, 0, 0, 1};
    float scale = 1.0f;
};

DecoderKind decoder_kind_for(const std::string& name)
{
    if (name == "CCompressedStaticFloat") return DecoderKind::StaticFloat;
    if (name == "CCompressedFullFloat") return DecoderKind::FullFloat;
    if (name == "CCompressedStaticVector3") return DecoderKind::StaticVector3;
    if (name == "CCompressedStaticFullVector3") return DecoderKind::StaticFullVector3;
    if (name == "CCompressedDeltaVector3") return DecoderKind::DeltaVector3;
    if (name == "CCompressedAnimVector3") return DecoderKind::AnimVector3;
    if (name == "CCompressedFullVector3") return DecoderKind::FullVector3;
    if (name == "CCompressedStaticQuaternion") return DecoderKind::StaticQuaternion;
    if (name == "CCompressedAnimQuaternion") return DecoderKind::AnimQuaternion;
    if (name == "CCompressedFullQuaternion") return DecoderKind::FullQuaternion;
    if (name == "CCompressedStaticBool") return DecoderKind::StaticBool;
    if (name == "CCompressedFullBool") return DecoderKind::FullBool;
    return DecoderKind::None;
}

float read_half_at(const uint8_t* data, size_t byte_offset)
{
    uint16_t value = 0;
    std::memcpy(&value, data + byte_offset, 2);
    return s2::half_to_float(value);
}

float read_float_at(const uint8_t* data, size_t byte_offset)
{
    float value = 0;
    std::memcpy(&value, data + byte_offset, 4);
    return value;
}

Quat read_compressed_quaternion(const uint8_t* bytes)
{
    constexpr uint32_t kValueMask = 0x3FFF;
    constexpr uint32_t kOffsetFlag = 0x4000;
    constexpr uint32_t kSignFlag = 0x8000;
    constexpr float kScale = 0.70710677f / 16384.0f;

    uint16_t words[3] = {};
    std::memcpy(words, bytes, 6);
    const uint32_t w1 = words[0], w2 = words[1], w3 = words[2];
    const float i1 = static_cast<float>(w1 & kValueMask);
    const float i2 = static_cast<float>(w2 & kValueMask);
    const float i3 = static_cast<float>(w3 & kValueMask);
    const float x = (w1 & kOffsetFlag) == 0 ? kScale * (i1 - 16384.0f) : kScale * i1;
    const float y = (w2 & kOffsetFlag) == 0 ? kScale * (i2 - 16384.0f) : kScale * i2;
    const float z = (w3 & kOffsetFlag) == 0 ? kScale * (i3 - 16384.0f) : kScale * i3;
    float w = std::sqrt(std::max(0.0f, 1.0f - (x * x) - (y * y) - (z * z)));
    if ((w3 & kSignFlag) != 0) {
        w = -w;
    }
    if ((w1 & kSignFlag) != 0) {
        return (w2 & kSignFlag) != 0 ? Quat{y, z, w, x} : Quat{z, w, x, y};
    }
    return (w2 & kSignFlag) != 0 ? Quat{w, x, y, z} : Quat{x, y, z, w};
}

void segment_set_vec3(LocalBone& bone, Attribute attribute, const Vec3& value)
{
    if (attribute != Attribute::Position) {
        s2::fail_parse("Vector3 animation segment targets a non-position channel");
    }
    bone.position = value;
}

void segment_set_quat(LocalBone& bone, Attribute attribute, const Quat& value)
{
    if (attribute != Attribute::Angle) {
        s2::fail_parse("quaternion animation segment targets a non-angle channel");
    }
    bone.rotation = value;
}

void segment_set_float(LocalBone& bone, Attribute attribute, float value)
{
    switch (attribute) {
    case Attribute::Scale:
        bone.scale = value;
        break;
    case Attribute::Data:
    case Attribute::User:
        break; // flex/user channels are not materialized into poses
    default:
        s2::fail_parse("float animation segment targets a non-scalar channel");
    }
}

Vec3 segment_vec3_at(const Segment& segment, size_t element, bool half_precision)
{
    const size_t stride = half_precision ? 6 : 12;
    const size_t base = element * stride;
    if (base + stride > segment.data.size()) {
        s2::fail_bounds("animation segment data is truncated");
    }
    if (half_precision) {
        return {read_half_at(segment.data.data(), base), read_half_at(segment.data.data(), base + 2),
                read_half_at(segment.data.data(), base + 4)};
    }
    return {read_float_at(segment.data.data(), base), read_float_at(segment.data.data(), base + 4),
            read_float_at(segment.data.data(), base + 8)};
}

void decode_segment(const Segment& segment, int32_t frame_relative, std::vector<LocalBone>& bones)
{
    if (!segment.enabled) {
        return;
    }
    const size_t frame = static_cast<size_t>(frame_relative);
    for (size_t i = 0; i < segment.remap.size(); ++i) {
        const int32_t bone_index = segment.remap[i];
        if (bone_index < 0 || static_cast<size_t>(bone_index) >= bones.size()) {
            continue;
        }
        LocalBone& bone = bones[static_cast<size_t>(bone_index)];
        const size_t element = static_cast<size_t>(segment.wanted[i]);
        const size_t count = static_cast<size_t>(std::max<int32_t>(segment.element_count, 1));

        switch (segment.kind) {
        case DecoderKind::StaticFloat: {
            if ((element + 1) * 4 > segment.data.size()) s2::fail_bounds("animation segment data is truncated");
            segment_set_float(bone, segment.attribute, read_float_at(segment.data.data(), element * 4));
            break;
        }
        case DecoderKind::FullFloat: {
            const size_t idx = frame * count + element;
            if ((idx + 1) * 4 > segment.data.size()) s2::fail_bounds("animation segment data is truncated");
            segment_set_float(bone, segment.attribute, read_float_at(segment.data.data(), idx * 4));
            break;
        }
        case DecoderKind::StaticBool:
        case DecoderKind::FullBool: {
            const size_t idx = segment.kind == DecoderKind::StaticBool ? element : frame * count + element;
            if (idx >= segment.data.size()) s2::fail_bounds("animation segment data is truncated");
            segment_set_float(bone, segment.attribute, segment.data[idx] != 0 ? 1.0f : 0.0f);
            break;
        }
        case DecoderKind::StaticVector3:
            segment_set_vec3(bone, segment.attribute, segment_vec3_at(segment, element, true));
            break;
        case DecoderKind::StaticFullVector3:
            segment_set_vec3(bone, segment.attribute, segment_vec3_at(segment, element, false));
            break;
        case DecoderKind::AnimVector3:
            segment_set_vec3(bone, segment.attribute, segment_vec3_at(segment, frame * count + element, true));
            break;
        case DecoderKind::FullVector3:
            segment_set_vec3(bone, segment.attribute, segment_vec3_at(segment, frame * count + element, false));
            break;
        case DecoderKind::DeltaVector3: {
            const Vec3 base_value = segment_vec3_at(segment, element, false);
            const size_t delta_base = count * 12;
            const size_t delta_index = delta_base + (frame * count + element) * 6;
            if (delta_index + 6 > segment.data.size()) s2::fail_bounds("animation segment data is truncated");
            const Vec3 delta = {read_half_at(segment.data.data(), delta_index),
                                read_half_at(segment.data.data(), delta_index + 2),
                                read_half_at(segment.data.data(), delta_index + 4)};
            segment_set_vec3(bone, segment.attribute,
                             {base_value[0] + delta[0], base_value[1] + delta[1], base_value[2] + delta[2]});
            break;
        }
        case DecoderKind::StaticQuaternion: {
            const size_t offset = element * 6;
            if (offset + 6 > segment.data.size()) s2::fail_bounds("animation segment data is truncated");
            segment_set_quat(bone, segment.attribute, read_compressed_quaternion(segment.data.data() + offset));
            break;
        }
        case DecoderKind::AnimQuaternion: {
            const size_t offset = (frame * count + element) * 6;
            if (offset + 6 > segment.data.size()) s2::fail_bounds("animation segment data is truncated");
            segment_set_quat(bone, segment.attribute, read_compressed_quaternion(segment.data.data() + offset));
            break;
        }
        case DecoderKind::FullQuaternion: {
            const size_t idx = frame * count + element;
            if ((idx + 1) * 16 > segment.data.size()) s2::fail_bounds("animation segment data is truncated");
            segment_set_quat(bone, segment.attribute,
                             {read_float_at(segment.data.data(), idx * 16), read_float_at(segment.data.data(), idx * 16 + 4),
                              read_float_at(segment.data.data(), idx * 16 + 8), read_float_at(segment.data.data(), idx * 16 + 12)});
            break;
        }
        case DecoderKind::None:
            break;
        }
    }
}

} // namespace

struct s2_animation {
    uint32_t magic = kMagic;
    s2_model* model = nullptr;
    std::vector<BoneBind> bones;
    std::vector<Segment> segments;
    std::vector<Clip> clips;
};

namespace {

s2_animation* check_handle(const s2_animation* animation)
{
    if (animation == nullptr || animation->magic != kMagic) {
        s2::fail(S2_ERR_INVALID_ARGUMENT, "invalid s2_animation handle");
    }
    return const_cast<s2_animation*>(animation);
}

std::vector<BoneBind> snapshot_bones(const s2_model* model)
{
    const size_t count = s2_model_bone_count(model);
    std::vector<Mat4> inv_binds(count);
    std::vector<BoneBind> bones(count);
    s2_error error{};
    for (size_t i = 0; i < count; ++i) {
        s2_bone_view view{};
        if (s2_model_bone_at(model, i, &view, &error) != S2_OK) {
            s2::fail_parse("cannot read model bone");
        }
        bones[i].name = view.name != nullptr ? view.name : "";
        bones[i].parent = view.parent_index;
        std::memcpy(inv_binds[i].data(), view.inverse_bind_pose, sizeof(Mat4));
    }
    std::vector<Mat4> worlds(count);
    for (size_t i = 0; i < count; ++i) {
        worlds[i] = mat_invert_affine(inv_binds[i]);
    }
    for (size_t i = 0; i < count; ++i) {
        Mat4 local = worlds[i];
        const int32_t parent = bones[i].parent;
        if (parent >= 0 && static_cast<size_t>(parent) < count) {
            local = mat_multiply(mat_invert_affine(worlds[static_cast<size_t>(parent)]), worlds[i]);
        }
        bones[i].position = {local[12], local[13], local[14]};
        const float scale_x = std::sqrt(local[0] * local[0] + local[1] * local[1] + local[2] * local[2]);
        const float scale_y = std::sqrt(local[4] * local[4] + local[5] * local[5] + local[6] * local[6]);
        const float scale_z = std::sqrt(local[8] * local[8] + local[9] * local[9] + local[10] * local[10]);
        bones[i].scale = scale_x > 0.0f ? scale_x : 1.0f;
        Mat4 rotation = local;
        if (scale_x > 0) { rotation[0] /= scale_x; rotation[1] /= scale_x; rotation[2] /= scale_x; }
        if (scale_y > 0) { rotation[4] /= scale_y; rotation[5] /= scale_y; rotation[6] /= scale_y; }
        if (scale_z > 0) { rotation[8] /= scale_z; rotation[9] /= scale_z; rotation[10] /= scale_z; }
        bones[i].rotation = quat_from_rotation_columns(rotation);
    }
    return bones;
}

s2_kv3_value parse_block_kv(s2_resource* resource, uint32_t block_index, KvDocument& holder)
{
    s2_block_view block{};
    s2_error error{};
    if (s2_resource_block_at(resource, block_index, &block, &error) != S2_OK) {
        s2::fail_bounds("animation block index is out of range");
    }
    if (s2_kv3_parse_auto(block.data, block.size, &holder.document, &error) != S2_OK) {
        s2::fail_parse(std::string("cannot parse animation block: ") + error.message);
    }
    return kv_root(holder.document);
}

Attribute channel_attribute(s2_kv3* document, const s2_kv3_value& channel)
{
    const auto var_name = kv_get(document, channel, "m_szVariableName");
    const auto class_name = kv_get(document, channel, "m_szChannelClass");
    const std::string variable = var_name ? kv_string(*var_name) : "";
    const std::string klass = class_name ? kv_string(*class_name) : "";
    if (klass == "MorphChannel") {
        return Attribute::Data;
    }
    if (klass == "UserChannel") {
        return Attribute::User;
    }
    if (variable == "Position") return Attribute::Position;
    if (variable == "Angle") return Attribute::Angle;
    if (variable == "Scale") return Attribute::Scale;
    if (variable == "data") return Attribute::Data;
    return Attribute::Unknown;
}

} // namespace

extern "C" {

s2_result s2_animation_from_model(const s2_model* model, s2_animation** out, s2_error* error)
{
    return s2::guard(error, [&] {
        if (model == nullptr || out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "s2_animation_from_model requires a model and output");
        }
        *out = nullptr;
        auto animation = std::make_unique<s2_animation>();
        animation->model = const_cast<s2_model*>(model);
        animation->bones = snapshot_bones(model);

        s2_resource* resource = s2::model_internal::resource_of(animation->model);
        s2_block_view ctrl_block{};
        if (s2_resource_find_block(resource, S2_BLOCK_CTRL, &ctrl_block, error) != S2_OK) {
            *out = animation.release();
            return;
        }
        KvDocument ctrl_doc;
        if (s2_kv3_parse_auto(ctrl_block.data, ctrl_block.size, &ctrl_doc.document, error) != S2_OK) {
            s2::fail_parse("cannot parse CTRL block");
        }
        const s2_kv3_value ctrl_root = kv_root(ctrl_doc.document);
        const auto embedded = kv_get(ctrl_doc.document, ctrl_root, "embedded_animation");
        if (!embedded) {
            *out = animation.release();
            return;
        }
        auto get_index = [&](const char* key) -> int64_t {
            const auto value = kv_get(ctrl_doc.document, *embedded, key);
            return value ? kv_int(*value) : -1;
        };
        const int64_t group_block = get_index("group_data_block");
        const int64_t anim_block = get_index("anim_data_block");
        if (group_block < 0 || anim_block < 0) {
            *out = animation.release();
            return;
        }

        KvDocument group_doc;
        const s2_kv3_value group_root =
            parse_block_kv(resource, static_cast<uint32_t>(group_block), group_doc);
        const auto decode_key = kv_get(group_doc.document, group_root, "m_decodeKey");
        if (!decode_key) {
            s2::fail_parse("animation group has no decode key");
        }

        KvDocument anim_doc;
        const s2_kv3_value anim_root =
            parse_block_kv(resource, static_cast<uint32_t>(anim_block), anim_doc);
        s2_kv3* anim = anim_doc.document;

        // Decode key channels.
        std::vector<Channel> channels;
        {
            std::unordered_map<std::string, int32_t> bone_indices;
            for (size_t i = 0; i < animation->bones.size(); ++i) {
                bone_indices.try_emplace(lower_ascii(animation->bones[i].name), static_cast<int32_t>(i));
            }
            for (s2_kv3_value channel_value :
                 kv_array(group_doc.document, kv_get(group_doc.document, *decode_key, "m_dataChannelArray"))) {
                Channel channel;
                channel.attribute = channel_attribute(group_doc.document, channel_value);
                const bool bone_channel = channel.attribute == Attribute::Position ||
                                          channel.attribute == Attribute::Angle ||
                                          channel.attribute == Attribute::Scale;
                if (bone_channel) {
                    channel.remap.assign(animation->bones.size(), -1);
                    const auto names =
                        kv_array(group_doc.document, kv_get(group_doc.document, channel_value, "m_szElementNameArray"));
                    const auto indices =
                        kv_array(group_doc.document, kv_get(group_doc.document, channel_value, "m_nElementIndexArray"));
                    for (size_t i = 0; i < names.size() && i < indices.size(); ++i) {
                        const auto it = bone_indices.find(lower_ascii(kv_string(names[i])));
                        if (it != bone_indices.end()) {
                            channel.remap[static_cast<size_t>(it->second)] =
                                static_cast<int32_t>(kv_int(indices[i]));
                        }
                    }
                }
                channels.push_back(std::move(channel));
            }
        }

        // Decoder names.
        std::vector<std::string> decoder_names;
        for (s2_kv3_value decoder : kv_array(anim, kv_get(anim, anim_root, "m_decoderArray"))) {
            auto name = kv_get(anim, decoder, "m_szName");
            decoder_names.push_back(name ? kv_string(*name) : std::string());
        }

        // Segments.
        for (s2_kv3_value segment_value : kv_array(anim, kv_get(anim, anim_root, "m_segmentArray"))) {
            Segment segment;
            const auto container_value = kv_get(anim, segment_value, "m_container");
            if (!container_value) {
                s2::fail_parse("animation segment has no container");
            }
            const std::vector<uint8_t> container = kv_blob(anim, *container_value);
            if (container.size() < 8) {
                s2::fail_parse("animation segment container is too small");
            }
            auto read_u16 = [&](size_t offset) -> uint16_t {
                uint16_t value = 0;
                std::memcpy(&value, container.data() + offset, 2);
                return value;
            };
            const int32_t decoder_index = read_u16(0);
            const int32_t num_elements = read_u16(4);
            if (decoder_index < 0 || static_cast<size_t>(decoder_index) >= decoder_names.size()) {
                s2::fail_parse("animation segment decoder index is out of range");
            }
            if (num_elements < 0 || 8 + static_cast<size_t>(num_elements) * 2 > container.size()) {
                s2::fail_parse("animation segment element list is truncated");
            }
            const auto channel_value = kv_get(anim, segment_value, "m_nLocalChannel");
            const int64_t channel_index = channel_value ? kv_int(*channel_value) : -1;
            if (channel_index < 0 || static_cast<size_t>(channel_index) >= channels.size()) {
                s2::fail_parse("animation segment channel index is out of range");
            }
            const Channel& channel = channels[static_cast<size_t>(channel_index)];
            segment.kind = decoder_kind_for(decoder_names[static_cast<size_t>(decoder_index)]);
            segment.attribute = channel.attribute;
            segment.element_count = num_elements;

            std::vector<int32_t> elements(static_cast<size_t>(num_elements));
            for (int32_t i = 0; i < num_elements; ++i) {
                int16_t element = 0;
                std::memcpy(&element, container.data() + 8 + static_cast<size_t>(i) * 2, 2);
                elements[static_cast<size_t>(i)] = element;
            }
            // BuildSegmentRemap: pair channel bones with stored positions.
            int32_t max_element = -1;
            for (int32_t element : elements) {
                max_element = std::max(max_element, element);
            }
            std::vector<int32_t> positions(static_cast<size_t>(max_element + 1), -1);
            for (int32_t i = num_elements - 1; i >= 0; --i) {
                if (elements[static_cast<size_t>(i)] >= 0) {
                    positions[static_cast<size_t>(elements[static_cast<size_t>(i)])] = i;
                }
            }
            for (size_t bone = 0; bone < channel.remap.size(); ++bone) {
                const int32_t element = channel.remap[bone];
                if (element >= 0 && static_cast<size_t>(element) < positions.size() &&
                    positions[static_cast<size_t>(element)] >= 0) {
                    segment.wanted.push_back(positions[static_cast<size_t>(element)]);
                    segment.remap.push_back(static_cast<int32_t>(bone));
                }
            }
            const size_t data_start = 8 + static_cast<size_t>(num_elements) * 2;
            segment.data.assign(container.begin() + static_cast<ptrdiff_t>(data_start), container.end());
            if (segment.kind == DecoderKind::None) {
                s2::fail(S2_ERR_UNSUPPORTED, "unhandled animation segment decoder");
            }
            segment.enabled = segment.attribute == Attribute::Position ||
                              segment.attribute == Attribute::Angle || segment.attribute == Attribute::Scale;
            animation->segments.push_back(std::move(segment));
        }

        // Clips.
        for (s2_kv3_value anim_value : kv_array(anim, kv_get(anim, anim_root, "m_animArray"))) {
            Clip clip;
            if (auto name = kv_get(anim, anim_value, "m_name")) {
                clip.name = kv_string(*name);
            }
            if (auto fps = kv_get(anim, anim_value, "fps")) {
                clip.fps = kv_float(*fps);
            }
            if (auto flags = kv_get(anim, anim_value, "m_flags")) {
                if (auto value = kv_get(anim, *flags, "m_bLooping")) clip.looping = kv_bool(*value);
                const auto delta_value = kv_get(anim, *flags, "m_bDelta");
                const bool delta = delta_value.has_value() && kv_bool(*delta_value);
                const auto additive_value = kv_get(anim, *flags, "m_bAnimGraphAdditive");
                const bool additive = additive_value.has_value() && kv_bool(*additive_value);
                clip.additive = delta || additive;
            }
            const auto pdata = kv_get(anim, anim_value, "m_pData");
            const s2_kv3_value& desc = pdata ? *pdata : anim_value;
            if (auto frames = kv_get(anim, desc, "m_nFrames")) {
                clip.frame_count = static_cast<int32_t>(kv_int(*frames));
            }
            for (s2_kv3_value block_value : kv_array(anim, kv_get(anim, desc, "m_frameblockArray"))) {
                FrameBlock block;
                if (auto value = kv_get(anim, block_value, "m_nStartFrame")) block.start = static_cast<int32_t>(kv_int(*value));
                if (auto value = kv_get(anim, block_value, "m_nEndFrame")) block.end = static_cast<int32_t>(kv_int(*value));
                for (s2_kv3_value seg : kv_array(anim, kv_get(anim, block_value, "m_segmentIndexArray"))) {
                    block.segments.push_back(kv_int(seg));
                }
                clip.blocks.push_back(std::move(block));
            }
            animation->clips.push_back(std::move(clip));
        }

        *out = animation.release();
    });
}

void s2_animation_free(s2_animation* animation)
{
    if (animation == nullptr || animation->magic != kMagic) {
        return;
    }
    animation->magic = 0;
    delete animation;
}

size_t s2_animation_clip_count(const s2_animation* animation)
{
    try {
        return check_handle(animation)->clips.size();
    } catch (...) {
        return 0;
    }
}

size_t s2_animation_bone_count(const s2_animation* animation)
{
    try {
        return check_handle(animation)->bones.size();
    } catch (...) {
        return 0;
    }
}

s2_result s2_animation_clip_info(const s2_animation* animation, size_t index, const char** name, float* fps,
                                 uint32_t* frame_count, float* duration, s2_error* error)
{
    return s2::guard(error, [&] {
        const s2_animation* handle = check_handle(animation);
        if (index >= handle->clips.size()) {
            s2::fail(S2_ERR_BOUNDS, "animation clip index out of range");
        }
        const Clip& clip = handle->clips[index];
        if (name != nullptr) {
            *name = clip.name.c_str();
        }
        if (fps != nullptr) {
            *fps = clip.fps;
        }
        if (frame_count != nullptr) {
            *frame_count = static_cast<uint32_t>(std::max<int32_t>(clip.frame_count, 0));
        }
        if (duration != nullptr) {
            *duration = clip.frame_count > 1 && clip.fps > 0.0f
                            ? static_cast<float>(clip.frame_count - 1) / clip.fps
                            : 0.0f;
        }
    });
}

namespace {

std::vector<LocalBone> decode_frame(const s2_animation* animation, const Clip& clip, int32_t frame, bool seed_identity)
{
    std::vector<LocalBone> bones(animation->bones.size());
    for (size_t i = 0; i < bones.size(); ++i) {
        if (seed_identity) {
            bones[i] = LocalBone{};
        } else {
            bones[i].position = animation->bones[i].position;
            bones[i].rotation = animation->bones[i].rotation;
            bones[i].scale = animation->bones[i].scale;
        }
    }
    for (const FrameBlock& block : clip.blocks) {
        if (frame < block.start || frame > block.end) {
            continue;
        }
        for (int64_t segment_index : block.segments) {
            if (segment_index < 0 || static_cast<size_t>(segment_index) >= animation->segments.size()) {
                s2::fail_bounds("animation frame block references a missing segment");
            }
            decode_segment(animation->segments[static_cast<size_t>(segment_index)],
                           frame - block.start, bones);
        }
    }
    return bones;
}

} // namespace

s2_result s2_animation_sample(const s2_animation* animation, size_t index, float time,
                              float* out_world_matrices, size_t capacity_floats, s2_error* error)
{
    return s2::guard(error, [&] {
        const s2_animation* handle = check_handle(animation);
        if (out_world_matrices == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "animation sample requires an output buffer");
        }
        if (index >= handle->clips.size()) {
            s2::fail(S2_ERR_BOUNDS, "animation clip index out of range");
        }
        const size_t bone_count = handle->bones.size();
        if (capacity_floats < bone_count * 16) {
            s2::fail(S2_ERR_BOUNDS, "animation output buffer is too small");
        }
        const Clip& clip = handle->clips[index];

        int32_t frame0 = 0;
        int32_t frame1 = 0;
        float frac = 0.0f;
        if (clip.frame_count > 1 && clip.fps > 0.0f) {
            const float duration = static_cast<float>(clip.frame_count - 1) / clip.fps;
            float t = time;
            if (clip.looping) {
                t = std::fmod(t, duration);
                if (t < 0.0f) {
                    t += duration;
                }
            } else {
                t = std::clamp(t, 0.0f, duration);
            }
            const float position = t * clip.fps;
            frame0 = static_cast<int32_t>(std::floor(position));
            frac = position - static_cast<float>(frame0);
            frame1 = std::min(frame0 + 1, clip.frame_count - 1);
            if (frame0 >= clip.frame_count - 1) {
                frame0 = clip.frame_count - 1;
                frame1 = frame0;
                frac = 0.0f;
            }
        }

        std::vector<LocalBone> sampled = decode_frame(handle, clip, frame0, clip.additive);
        if (frame1 != frame0 || frac > 0.0f) {
            const std::vector<LocalBone> next = decode_frame(handle, clip, frame1, clip.additive);
            for (size_t i = 0; i < sampled.size(); ++i) {
                for (int c = 0; c < 3; ++c) {
                    sampled[i].position[static_cast<size_t>(c)] +=
                        frac * (next[i].position[static_cast<size_t>(c)] - sampled[i].position[static_cast<size_t>(c)]);
                }
                sampled[i].rotation = quat_slerp(sampled[i].rotation, next[i].rotation, frac);
                sampled[i].scale += frac * (next[i].scale - sampled[i].scale);
            }
        }

        if (clip.additive) {
            for (size_t i = 0; i < sampled.size(); ++i) {
                const BoneBind& bind = handle->bones[i];
                LocalBone composed;
                composed.position = {bind.position[0] + sampled[i].position[0],
                                     bind.position[1] + sampled[i].position[1],
                                     bind.position[2] + sampled[i].position[2]};
                composed.rotation = quat_multiply(bind.rotation, sampled[i].rotation);
                composed.scale = bind.scale + (sampled[i].scale - 1.0f);
                sampled[i] = composed;
            }
        }

        std::vector<Mat4> worlds(bone_count);
        std::vector<char> computed(bone_count, 0);
        std::vector<char> visiting(bone_count, 0);
        const std::function<Mat4(size_t)> world_of = [&](size_t i) -> Mat4 {
            if (computed[i]) {
                return worlds[i];
            }
            if (visiting[i]) {
                s2::fail_parse("cyclic bone parent chain during animation sampling");
            }
            visiting[i] = 1;
            const LocalBone& local_bone = sampled[i];
            Mat4 local = mat_from_pos_quat_scale(local_bone.position, local_bone.rotation, local_bone.scale);
            Mat4 world = local;
            const int32_t parent = handle->bones[i].parent;
            if (parent >= 0 && static_cast<size_t>(parent) < bone_count && static_cast<size_t>(parent) != i) {
                world = mat_multiply(world_of(static_cast<size_t>(parent)), local);
            }
            worlds[i] = world;
            computed[i] = 1;
            visiting[i] = 0;
            return world;
        };
        for (size_t i = 0; i < bone_count; ++i) {
            const Mat4 world = world_of(i);
            std::memcpy(out_world_matrices + i * 16, world.data(), sizeof(Mat4));
        }
    });
}

} // extern "C"
