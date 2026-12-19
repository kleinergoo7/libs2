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
#include <map>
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

struct LocalBone {
    Vec3 position = {0, 0, 0};
    Quat rotation = {0, 0, 0, 1};
    float scale = 1.0f;
};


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
    std::vector<std::string> element_names;
    std::vector<int32_t> element_indices;
};

struct Segment {
    DecoderKind kind = DecoderKind::None;
    std::vector<std::string> data_names; // morph channels: flex name per stored element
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

struct Ag2Track {
    float translation_min[3] = {0, 0, 0};
    float translation_length[3] = {0, 0, 0};
    float scale_min = 1.0f;
    float scale_length = 0.0f;
    Quat constant_rotation = {0, 0, 0, 1};
    bool rotation_static = true;
    bool translation_static = true;
    bool scale_static = true;
};

struct Ag2FloatCurve {
    std::string name;
    std::vector<float> values;
};

struct Ag2SyncEvent {
    std::string id;
    float start_time = 0.0f;
    float duration = 0.0f;
};

struct Ag2Clip {
    std::vector<Ag2Track> tracks;
    std::vector<Ag2FloatCurve> float_curves;
    std::vector<Ag2SyncEvent> sync_events;
    std::vector<LocalBone> root_motion;
    int32_t root_motion_frames = 0;
    std::vector<uint8_t> pose_data;
    std::vector<int32_t> offsets;
    int32_t frame_count = 0;
    float duration = 0.0f;
    bool additive = false;
};

struct ClipEvent {
    std::string name;
    int32_t frame = 0;
    int32_t end_frame = -1;
    float cycle = 0.0f;
    float duration = 0.0f;
    std::string options;
};

struct ClipActivity {
    std::string name;
    int32_t activity = 0;
    int32_t flags = 0;
    int32_t weight = 0;
};

struct Clip {
    std::string name;
    std::vector<ClipEvent> events;
    std::vector<ClipActivity> activities;
    int64_t ag2_index = -1; // >=0: AnimGraph2 clip instead of legacy segments
    float fps = 0.0f;
    int32_t frame_count = 0;
    bool looping = false;
    bool additive = false;
    std::vector<FrameBlock> blocks;
};

Quat quat_conjugate(Quat q)
{
    return {-q[0], -q[1], -q[2], q[3]};
}

Vec3 rotate_vector(const Quat& q_in, const Vec3& v)
{
    Quat q = q_in;
    const float len = std::sqrt(q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3]);
    if (len <= 0.0f) {
        return v;
    }
    for (float& c : q) {
        c /= len;
    }
    const Vec3 u = {q[0], q[1], q[2]};
    const Vec3 t = {2.0f * (u[1] * v[2] - u[2] * v[1]), 2.0f * (u[2] * v[0] - u[0] * v[2]),
                    2.0f * (u[0] * v[1] - u[1] * v[0])};
    return {v[0] + q[3] * t[0] + (u[1] * t[2] - u[2] * t[1]),
            v[1] + q[3] * t[1] + (u[2] * t[0] - u[0] * t[2]),
            v[2] + q[3] * t[2] + (u[0] * t[1] - u[1] * t[0])};
}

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

struct Sequence {
    std::string name;
    std::vector<int32_t> references;
    std::vector<int64_t> resolved_clips; // parallel to references, -1 when unresolved
    int32_t pose_parameter[2] = {-1, -1};
    std::vector<float> keys0;
    std::vector<float> keys1;
    int32_t group_size[2] = {1, 1};
    bool is_1d = false;
    bool is_2d = false;
    bool is_triangle = false;
    bool fixed_weight = false;
    float fixed_value = 0.0f;
    int64_t mask_index = 0;
};

struct BoneMask {
    std::string name;
    std::vector<std::pair<int32_t, float>> weights; // bone index -> weight
};

struct s2_animation {
    uint32_t magic = kMagic;
    s2_model* model = nullptr;
    std::vector<BoneBind> bones;
    std::vector<Segment> segments;
    std::vector<Clip> clips;
    std::vector<Ag2Clip> ag2_clips;
    std::vector<Sequence> sequences;
    std::vector<BoneMask> bone_masks;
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

Ag2Clip parse_ag2_clip(s2_kv3* document, const s2_kv3_value& root)
{
    Ag2Clip ag2;
    if (const auto value = kv_get(document, root, "m_nNumFrames")) {
        ag2.frame_count = static_cast<int32_t>(kv_int(*value));
    }
    if (const auto value = kv_get(document, root, "m_flDuration")) {
        ag2.duration = kv_float(*value);
    }
    if (const auto value = kv_get(document, root, "m_bIsAdditive")) {
        ag2.additive = kv_bool(*value);
    }
    if (const auto value = kv_get(document, root, "m_compressedPoseData")) {
        ag2.pose_data = kv_blob(document, *value);
    }
    for (s2_kv3_value item : kv_array(document, kv_get(document, root, "m_compressedPoseOffsets"))) {
        ag2.offsets.push_back(static_cast<int32_t>(kv_int(item)));
    }
    if (const auto root_motion = kv_get(document, root, "m_rootMotion")) {
        if (const auto frames = kv_get(document, *root_motion, "m_nNumFrames")) {
            ag2.root_motion_frames = static_cast<int32_t>(kv_int(*frames));
        }
        for (s2_kv3_value transform : kv_array(document, kv_get(document, *root_motion, "m_transforms"))) {
            std::vector<float> values;
            for (s2_kv3_value component : kv_array(document, transform)) {
                values.push_back(kv_float(component));
            }
            LocalBone bone;
            if (values.size() >= 4) {
                bone.position = {values[0], values[1], values[2]};
                bone.scale = values[3];
            }
            if (values.size() >= 8) {
                bone.rotation = {values[4], values[5], values[6], values[7]};
            }
            ag2.root_motion.push_back(bone);
        }
    }
    const auto read_range = [&](const s2_kv3_value& object, const char* key, float& start, float& length) {
        if (const auto range = kv_get(document, object, key)) {
            if (const auto v = kv_get(document, *range, "m_flRangeStart")) start = kv_float(*v);
            if (const auto v = kv_get(document, *range, "m_flRangeLength")) length = kv_float(*v);
        }
    };
    for (s2_kv3_value setting : kv_array(document, kv_get(document, root, "m_trackCompressionSettings"))) {
        Ag2Track track;
        read_range(setting, "m_translationRangeX", track.translation_min[0], track.translation_length[0]);
        read_range(setting, "m_translationRangeY", track.translation_min[1], track.translation_length[1]);
        read_range(setting, "m_translationRangeZ", track.translation_min[2], track.translation_length[2]);
        read_range(setting, "m_scaleRange", track.scale_min, track.scale_length);
        if (const auto rotation = kv_get(document, setting, "m_constantRotation")) {
            const auto components = [&] {
                std::vector<float> values;
                for (s2_kv3_value item : kv_array(document, rotation)) {
                    values.push_back(kv_float(item));
                }
                return values;
            }();
            for (size_t c = 0; c < components.size() && c < 4; ++c) {
                track.constant_rotation[c] = components[c];
            }
        }
        if (const auto v = kv_get(document, setting, "m_bIsRotationStatic")) track.rotation_static = kv_bool(*v);
        if (const auto v = kv_get(document, setting, "m_bIsTranslationStatic")) track.translation_static = kv_bool(*v);
        if (const auto v = kv_get(document, setting, "m_bIsScaleStatic")) track.scale_static = kv_bool(*v);
        ag2.tracks.push_back(track);
    }

    const auto curve_ids = kv_array(document, kv_get(document, root, "m_floatCurveIDs"));
    if (!curve_ids.empty()) {
        const auto curve_defs = kv_array(document, kv_get(document, root, "m_floatCurveDefs"));
        std::vector<int32_t> curve_data;
        for (s2_kv3_value item : kv_array(document, kv_get(document, root, "m_compressedFloatCurveData"))) {
            curve_data.push_back(static_cast<int32_t>(kv_int(item)));
        }
        std::vector<int32_t> curve_offsets;
        for (s2_kv3_value item : kv_array(document, kv_get(document, root, "m_compressedFloatCurveOffsets"))) {
            curve_offsets.push_back(static_cast<int32_t>(kv_int(item)));
        }
        const size_t frame_count = static_cast<size_t>(std::max<int32_t>(ag2.frame_count, 0));
        int32_t dynamic_rank = 0;
        for (size_t c = 0; c < curve_ids.size(); ++c) {
            Ag2FloatCurve curve;
            curve.name = kv_string(curve_ids[c]);
            float range_start = 0.0f;
            float range_length = 0.0f;
            bool is_static = false;
            if (c < curve_defs.size()) {
                if (const auto range = kv_get(document, curve_defs[c], "m_range")) {
                    if (const auto v = kv_get(document, *range, "m_flRangeStart")) range_start = kv_float(*v);
                    if (const auto v = kv_get(document, *range, "m_flRangeLength")) range_length = kv_float(*v);
                }
                if (const auto v = kv_get(document, curve_defs[c], "m_bIsStatic")) is_static = kv_bool(*v);
            }
            curve.values.assign(frame_count, range_start);
            if (!is_static) {
                const size_t decodable = std::min(frame_count, curve_offsets.size());
                for (size_t f = 0; f < decodable; ++f) {
                    const int64_t sample_index = static_cast<int64_t>(curve_offsets[f]) + dynamic_rank;
                    if (sample_index < 0 || sample_index >= static_cast<int64_t>(curve_data.size())) {
                        continue;
                    }
                    const float unorm = static_cast<float>(static_cast<uint16_t>(curve_data[static_cast<size_t>(sample_index)])) / 65535.0f;
                    curve.values[f] = unorm * range_length + range_start;
                }
                ++dynamic_rank;
            }
            ag2.float_curves.push_back(std::move(curve));
        }
    }

    if (const auto sync = kv_get(document, root, "m_syncTrack")) {
        for (s2_kv3_value event : kv_array(document, kv_get(document, *sync, "m_syncEvents"))) {
            Ag2SyncEvent parsed;
            if (const auto v = kv_get(document, event, "m_ID")) parsed.id = kv_string(*v);
            if (const auto v = kv_get(document, event, "m_startTime")) {
                if (const auto x = kv_get(document, *v, "m_flValue")) parsed.start_time = kv_float(*x);
            }
            if (const auto v = kv_get(document, event, "m_duration")) {
                if (const auto x = kv_get(document, *v, "m_flValue")) parsed.duration = kv_float(*x);
            }
            ag2.sync_events.push_back(std::move(parsed));
        }
    }
    return ag2;
}

extern "C" {




s2_result s2_animation_from_ag2_clip(s2_asset_source* source, const char* clip_path, const s2_model* model,
                                     s2_animation** out, s2_error* error)
{
    return s2::guard(error, [&] {
        if (source == nullptr || clip_path == nullptr || model == nullptr || out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "from_ag2_clip requires a source, path, model, and output");
        }
        *out = nullptr;
        s2_buffer buffer{};
        if (s2_asset_source_read(source, clip_path, &buffer, error) != S2_OK) {
            s2::fail(error->code, std::string("cannot read AnimGraph2 clip: ") + error->message);
        }
        s2_resource* resource = nullptr;
        const s2_result result = s2_resource_from_memory(buffer.data, buffer.size, clip_path, &resource, error);
        s2_buffer_free(&buffer);
        if (result != S2_OK) {
            s2::fail(result, std::string("cannot parse AnimGraph2 clip: ") + error->message);
        }
        struct ResourceGuard {
            s2_resource* resource;
            ~ResourceGuard() { s2_resource_release(resource); }
        } resource_guard{resource};

        auto animation = std::make_unique<s2_animation>();
        animation->model = const_cast<s2_model*>(model);
        animation->bones = snapshot_bones(model);

        KvDocument clip_doc;
        if (s2_resource_data_kv3(resource, &clip_doc.document, error) != S2_OK) {
            s2::fail_parse("AnimGraph2 clip DATA is not KV3");
        }
        Ag2Clip ag2 = parse_ag2_clip(clip_doc.document, kv_root(clip_doc.document));
        if (ag2.offsets.size() < static_cast<size_t>(std::max<int32_t>(ag2.frame_count, 0))) {
            s2::fail_parse("AnimGraph2 pose offsets are fewer than the frame count");
        }

        Clip clip;
        clip.ag2_index = 0;
        {
            std::string path = clip_path;
            const size_t slash = path.find_last_of("/\\");
            if (slash != std::string::npos) {
                path = path.substr(slash + 1);
            }
            const auto strip_suffix = [&](const char* suffix) {
                const std::string value = suffix;
                if (path.size() > value.size() && path.compare(path.size() - value.size(), value.size(), value) == 0) {
                    path.resize(path.size() - value.size());
                }
            };
            strip_suffix("_c");
            strip_suffix(".vnmclip");
            strip_suffix(".vnmclip_c");
            clip.name = path;
        }
        clip.frame_count = ag2.frame_count;
        clip.fps = ag2.frame_count > 1 && ag2.duration > 0.0f
                       ? static_cast<float>(ag2.frame_count - 1) / ag2.duration
                       : 1.0f;
        clip.looping = true;
        clip.additive = ag2.additive;
        animation->ag2_clips.push_back(std::move(ag2));
        animation->clips.push_back(std::move(clip));
        *out = animation.release();
    });
}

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
                const auto names =
                    kv_array(group_doc.document, kv_get(group_doc.document, channel_value, "m_szElementNameArray"));
                const auto indices =
                    kv_array(group_doc.document, kv_get(group_doc.document, channel_value, "m_nElementIndexArray"));
                for (size_t i = 0; i < names.size() && i < indices.size(); ++i) {
                    channel.element_names.push_back(kv_string(names[i]));
                    channel.element_indices.push_back(static_cast<int32_t>(kv_int(indices[i])));
                }
                const bool bone_channel = channel.attribute == Attribute::Position ||
                                          channel.attribute == Attribute::Angle ||
                                          channel.attribute == Attribute::Scale;
                if (bone_channel) {
                    channel.remap.assign(animation->bones.size(), -1);
                    for (size_t i = 0; i < channel.element_names.size(); ++i) {
                        const auto it = bone_indices.find(lower_ascii(channel.element_names[i]));
                        if (it != bone_indices.end()) {
                            channel.remap[static_cast<size_t>(it->second)] = channel.element_indices[i];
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
            if (segment.attribute == Attribute::Data) {
                segment.data_names.resize(elements.size());
                for (size_t position = 0; position < elements.size(); ++position) {
                    for (size_t i = 0; i < channel.element_indices.size(); ++i) {
                        if (channel.element_indices[i] == elements[position]) {
                            segment.data_names[position] = channel.element_names[i];
                            break;
                        }
                    }
                }
            }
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
            for (s2_kv3_value event_value : kv_array(anim, kv_get(anim, anim_value, "m_eventArray"))) {
                ClipEvent event;
                if (const auto v = kv_get(anim, event_value, "m_sEventName")) event.name = kv_string(*v);
                if (const auto v = kv_get(anim, event_value, "m_nFrame")) event.frame = static_cast<int32_t>(kv_int(*v));
                if (const auto v = kv_get(anim, event_value, "m_nEndFrame")) event.end_frame = static_cast<int32_t>(kv_int(*v));
                if (const auto v = kv_get(anim, event_value, "m_flCycle")) event.cycle = kv_float(*v);
                if (const auto v = kv_get(anim, event_value, "m_flDuration")) event.duration = kv_float(*v);
                if (const auto v = kv_get(anim, event_value, "m_sOptions")) event.options = kv_string(*v);
                clip.events.push_back(std::move(event));
            }
            for (s2_kv3_value activity_value : kv_array(anim, kv_get(anim, anim_value, "m_activityArray"))) {
                ClipActivity activity;
                if (const auto v = kv_get(anim, activity_value, "m_name")) activity.name = kv_string(*v);
                if (const auto v = kv_get(anim, activity_value, "m_nActivity")) activity.activity = static_cast<int32_t>(kv_int(*v));
                if (const auto v = kv_get(anim, activity_value, "m_nFlags")) activity.flags = static_cast<int32_t>(kv_int(*v));
                if (const auto v = kv_get(anim, activity_value, "m_nWeight")) activity.weight = static_cast<int32_t>(kv_int(*v));
                clip.activities.push_back(std::move(activity));
            }
            animation->clips.push_back(std::move(clip));
        }

        // Sequences (ASEQ), when the model carries a sequence group.
        const int64_t seqgroup_block = get_index("seqgroup_data_block");
        if (seqgroup_block > 0) {
            KvDocument seq_doc;
            const s2_kv3_value seq_root =
                parse_block_kv(resource, static_cast<uint32_t>(seqgroup_block), seq_doc);
            s2_kv3* seq = seq_doc.document;

            std::vector<std::string> seq_bone_names;
            for (s2_kv3_value item : kv_array(seq, kv_get(seq, seq_root, "m_localBoneNameArray"))) {
                seq_bone_names.push_back(kv_string(item));
            }
            std::unordered_map<std::string, int32_t> bone_by_name;
            for (size_t i = 0; i < animation->bones.size(); ++i) {
                bone_by_name.try_emplace(lower_ascii(animation->bones[i].name), static_cast<int32_t>(i));
            }
            for (s2_kv3_value mask_value : kv_array(seq, kv_get(seq, seq_root, "m_localBoneMaskArray"))) {
                BoneMask mask;
                if (const auto name = kv_get(seq, mask_value, "m_sName")) {
                    mask.name = kv_string(*name);
                }
                const auto bone_indices = kv_array(seq, kv_get(seq, mask_value, "m_nLocalBoneArray"));
                const auto bone_weights = kv_array(seq, kv_get(seq, mask_value, "m_flBoneWeightArray"));
                for (size_t i = 0; i < bone_indices.size(); ++i) {
                    const int64_t name_index = kv_int(bone_indices[i]);
                    if (name_index < 0 || static_cast<size_t>(name_index) >= seq_bone_names.size()) {
                        continue;
                    }
                    const auto it = bone_by_name.find(lower_ascii(seq_bone_names[static_cast<size_t>(name_index)]));
                    if (it == bone_by_name.end()) {
                        continue;
                    }
                    const float weight = i < bone_weights.size() ? kv_float(bone_weights[i]) : 1.0f;
                    mask.weights.emplace_back(it->second, weight);
                }
                animation->bone_masks.push_back(std::move(mask));
            }

            for (s2_kv3_value desc : kv_array(seq, kv_get(seq, seq_root, "m_localS1SeqDescArray"))) {
                Sequence sequence;
                if (const auto name = kv_get(seq, desc, "m_sName")) {
                    sequence.name = kv_string(*name);
                }
                if (const auto value = kv_get(seq, desc, "m_nLocalWeightlist")) {
                    sequence.mask_index = kv_int(*value);
                }
                if (const auto fetch = kv_get(seq, desc, "m_fetch")) {
                    for (s2_kv3_value ref : kv_array(seq, kv_get(seq, *fetch, "m_localReferenceArray"))) {
                        sequence.references.push_back(static_cast<int32_t>(kv_int(ref)));
                    }
                    const auto poses = kv_array(seq, kv_get(seq, *fetch, "m_nLocalPose"));
                    for (size_t i = 0; i < poses.size() && i < 2; ++i) {
                        sequence.pose_parameter[i] = static_cast<int32_t>(kv_int(poses[i]));
                    }
                    const auto groups = kv_array(seq, kv_get(seq, *fetch, "m_nGroupSize"));
                    for (size_t i = 0; i < groups.size() && i < 2; ++i) {
                        sequence.group_size[i] = static_cast<int32_t>(kv_int(groups[i]));
                    }
                    for (s2_kv3_value key : kv_array(seq, kv_get(seq, *fetch, "m_poseKeyArray0"))) {
                        sequence.keys0.push_back(kv_float(key));
                    }
                    for (s2_kv3_value key : kv_array(seq, kv_get(seq, *fetch, "m_poseKeyArray1"))) {
                        sequence.keys1.push_back(kv_float(key));
                    }
                    if (const auto flags = kv_get(seq, *fetch, "m_flags")) {
                        if (const auto v = kv_get(seq, *flags, "m_b1D")) sequence.is_1d = kv_bool(*v);
                        if (const auto v = kv_get(seq, *flags, "m_b2D")) sequence.is_2d = kv_bool(*v);
                        if (const auto v = kv_get(seq, *flags, "m_b2D_TRI")) sequence.is_triangle = kv_bool(*v);
                        if (sequence.is_triangle) {
                            sequence.is_2d = true;
                        }
                    }
                    if (const auto v = kv_get(seq, *fetch, "m_bFixedBlendWeight")) {
                        sequence.fixed_weight = kv_bool(*v);
                    }
                    const auto fixed_vals = kv_array(seq, kv_get(seq, *fetch, "m_flFixedBlendWeightVals"));
                    if (!fixed_vals.empty()) {
                        sequence.fixed_value = kv_float(fixed_vals[0]);
                    }
                }
                animation->sequences.push_back(std::move(sequence));
            }

        {
            std::unordered_map<std::string, int64_t> clip_by_name;
            for (size_t i = 0; i < animation->clips.size(); ++i) {
                clip_by_name.try_emplace(lower_ascii(animation->clips[i].name), static_cast<int64_t>(i));
            }
            std::vector<std::string> seq_names;
            for (s2_kv3_value item : kv_array(seq, kv_get(seq, seq_root, "m_localSequenceNameArray"))) {
                seq_names.push_back(kv_string(item));
            }
            for (Sequence& sequence : animation->sequences) {
                sequence.resolved_clips.assign(sequence.references.size(), -1);
                for (size_t i = 0; i < sequence.references.size(); ++i) {
                    const int32_t name_index = sequence.references[i];
                    if (name_index < 0 || static_cast<size_t>(name_index) >= seq_names.size()) {
                        continue;
                    }
                    const auto it = clip_by_name.find(lower_ascii(seq_names[static_cast<size_t>(name_index)]));
                    if (it != clip_by_name.end()) {
                        sequence.resolved_clips[i] = it->second;
                    }
                }
            }
        }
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


Quat decode_ag2_quaternion(const uint16_t words[3])
{
    constexpr float kMin = -0.70710677f;
    constexpr float kMult = 1.4142135f / 32767.0f;
    const float x = static_cast<float>(words[0] & 0x7FFF) * kMult + kMin;
    const float y = static_cast<float>(words[1] & 0x7FFF) * kMult + kMin;
    const float z = static_cast<float>(words[2]) * kMult + kMin;
    float w = std::sqrt(std::max(0.0f, 1.0f - (x * x + y * y + z * z)));
    const Quat values = {x, y, z, w};
    static const int32_t kShuffles[4][4] = {{3, 0, 1, 2}, {0, 3, 1, 2}, {0, 1, 3, 2}, {0, 1, 2, 3}};
    const int32_t largest = static_cast<int32_t>(((words[0] >> 14) & 0x2) | (words[1] >> 15));
    Quat result{};
    for (int i = 0; i < 4; ++i) {
        result[static_cast<size_t>(i)] = values[static_cast<size_t>(kShuffles[largest][i])];
    }
    (void)w;
    return result;
}

void decode_ag2_frame(const Ag2Clip& ag2, int32_t frame,
                      std::vector<LocalBone>& bones)
{
    if (frame < 0 || static_cast<size_t>(frame) >= ag2.offsets.size()) {
        s2::fail_bounds("AnimGraph2 frame index out of range");
    }
    const size_t total_words = ag2.pose_data.size() / 2;
    size_t cursor = static_cast<size_t>(ag2.offsets[static_cast<size_t>(frame)]);
    auto take_word = [&]() -> uint16_t {
        if (cursor >= total_words) {
            s2::fail_bounds("AnimGraph2 pose data is truncated");
        }
        uint16_t word = 0;
        std::memcpy(&word, ag2.pose_data.data() + cursor * 2, 2);
        ++cursor;
        return word;
    };
    const size_t track_count = std::min(ag2.tracks.size(), bones.size());
    for (size_t i = 0; i < track_count; ++i) {
        const Ag2Track& track = ag2.tracks[i];
        LocalBone& bone = bones[i];
        bone.position = {track.translation_min[0], track.translation_min[1], track.translation_min[2]};
        bone.scale = track.scale_min;
        bone.rotation = track.constant_rotation;
        if (!track.rotation_static) {
            const uint16_t quat_words[3] = {take_word(), take_word(), take_word()};
            bone.rotation = decode_ag2_quaternion(quat_words);
        }
        if (!track.translation_static) {
            for (int c = 0; c < 3; ++c) {
                const float normalized = static_cast<float>(take_word()) / 65535.0f;
                bone.position[static_cast<size_t>(c)] =
                    normalized * track.translation_length[c] + track.translation_min[c];
            }
        }
        if (!track.scale_static) {
            const float normalized = static_cast<float>(take_word()) / 65535.0f;
            bone.scale = normalized * track.scale_length + track.scale_min;
        }
    }
}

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
    if (clip.ag2_index >= 0) {
        decode_ag2_frame(animation->ag2_clips[static_cast<size_t>(clip.ag2_index)], frame, bones);
        return bones;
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

struct CycleSample {
    int32_t frame0 = 0;
    int32_t frame1 = 0;
    float frac = 0.0f;
};

CycleSample cycle_sample(const Clip& clip, float time)
{
    CycleSample sample;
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
        sample.frame0 = static_cast<int32_t>(std::floor(position));
        sample.frac = position - static_cast<float>(sample.frame0);
        sample.frame1 = std::min(sample.frame0 + 1, clip.frame_count - 1);
        if (sample.frame0 >= clip.frame_count - 1) {
            sample.frame0 = clip.frame_count - 1;
            sample.frame1 = sample.frame0;
            sample.frac = 0.0f;
        }
    }
    return sample;
}

std::vector<LocalBone> sample_clip_locals(const s2_animation* handle, const Clip& clip, float time)
{
    const CycleSample timing = cycle_sample(clip, time);
    const int32_t frame0 = timing.frame0;
    const int32_t frame1 = timing.frame1;
    const float frac = timing.frac;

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
            // Legacy additive scales are authored around 1; AnimGraph2
            // additive scales are authored around 0 (delta as-is).
            composed.scale =
                clip.ag2_index >= 0 ? bind.scale + sampled[i].scale : bind.scale + (sampled[i].scale - 1.0f);
            sampled[i] = composed;
        }
    }
    return sampled;
}

// Reads the float-ish value of a decoder at `element` for one frame.
bool decode_data_element(const Segment& segment, size_t frame, size_t position, float& out)
{
    const size_t element = position;
    const size_t count = static_cast<size_t>(std::max<int32_t>(segment.element_count, 1));
    const size_t frame_count = static_cast<size_t>(std::max(frame, size_t{0}));
    switch (segment.kind) {
    case DecoderKind::StaticFloat:
        if ((element + 1) * 4 > segment.data.size()) return false;
        out = read_float_at(segment.data.data(), element * 4);
        return true;
    case DecoderKind::FullFloat: {
        const size_t idx = frame_count * count + element;
        if ((idx + 1) * 4 > segment.data.size()) return false;
        out = read_float_at(segment.data.data(), idx * 4);
        return true;
    }
    case DecoderKind::StaticBool:
        if (element >= segment.data.size()) return false;
        out = segment.data[element] != 0 ? 1.0f : 0.0f;
        return true;
    case DecoderKind::FullBool: {
        const size_t idx = frame_count * count + element;
        if (idx >= segment.data.size()) return false;
        out = segment.data[idx] != 0 ? 1.0f : 0.0f;
        return true;
    }
    default:
        return false;
    }
}

void decode_data_frame(const s2_animation* handle, const Clip& clip, int32_t frame,
                       std::map<std::string, float>& out)
{
    for (const FrameBlock& block : clip.blocks) {
        if (frame < block.start || frame > block.end) {
            continue;
        }
        for (int64_t segment_index : block.segments) {
            if (segment_index < 0 || static_cast<size_t>(segment_index) >= handle->segments.size()) {
                continue;
            }
            const Segment& segment = handle->segments[static_cast<size_t>(segment_index)];
            if (segment.attribute != Attribute::Data) {
                continue;
            }
            for (size_t position = 0; position < segment.data_names.size(); ++position) {
                float value = 0.0f;
                if (segment.data_names[position].empty()) {
                    continue;
                }
                if (decode_data_element(segment, static_cast<size_t>(frame - block.start), position, value)) {
                    out[segment.data_names[position]] = value;
                }
            }
        }
    }
}

std::map<std::string, float> sample_data_values(const s2_animation* handle, const Clip& clip, float time)
{
    const CycleSample timing = cycle_sample(clip, time);
    std::map<std::string, float> first;
    std::map<std::string, float> second;
    decode_data_frame(handle, clip, timing.frame0, first);
    if (timing.frame1 != timing.frame0 && timing.frac > 0.0f) {
        decode_data_frame(handle, clip, timing.frame1, second);
        for (auto& [key, value] : first) {
            const auto it = second.find(key);
            if (it != second.end()) {
                value += timing.frac * (it->second - value);
            }
        }
        for (const auto& [key, value] : second) {
            if (!first.contains(key)) {
                first[key] = value * timing.frac;
            }
        }
    }
    return first;
}

void compose_worlds(const s2_animation* handle, const std::vector<LocalBone>& sampled, float* out)
{
    const size_t bone_count = handle->bones.size();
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
        std::memcpy(out + i * 16, world.data(), sizeof(Mat4));
    }
}

float clip_duration(const Clip& clip)
{
    return clip.frame_count > 1 && clip.fps > 0.0f ? static_cast<float>(clip.frame_count - 1) / clip.fps : 0.0f;
}

// Wraps a time into [0, duration] (keeping the exact endpoint) or clamps it.
float normalize_clip_time(const Clip& clip, float time, bool wrap)
{
    const float duration = clip_duration(clip);
    if (duration <= 0.0f) {
        return 0.0f;
    }
    if (time >= 0.0f && time <= duration) {
        return time;
    }
    if (!wrap) {
        return std::clamp(time, 0.0f, duration);
    }
    float t = std::fmod(time, duration);
    if (t < 0.0f) {
        t += duration;
    }
    return t;
}

LocalBone root_transform_at(const Ag2Clip& ag2, const Clip& clip, float time)
{
    if (ag2.root_motion.size() <= 1) {
        return ag2.root_motion.empty() ? LocalBone{} : ag2.root_motion[0];
    }
    // Percentage-based like ValveResourceFormat's FrameTime lookup: the root
    // track may have a different sample count than the pose tracks.
    const float duration = clip_duration(clip);
    const float fraction = duration > 0.0f ? std::clamp(time / duration, 0.0f, 1.0f) : 0.0f;
    const float position = fraction * static_cast<float>(ag2.root_motion.size() - 1);
    const size_t index = static_cast<size_t>(position);
    const size_t next = std::min(index + 1, ag2.root_motion.size() - 1);
    const float frac = position - static_cast<float>(index);
    LocalBone result;
    const LocalBone& a = ag2.root_motion[index];
    const LocalBone& b = ag2.root_motion[next];
    for (int c = 0; c < 3; ++c) {
        result.position[static_cast<size_t>(c)] =
            a.position[static_cast<size_t>(c)] +
            frac * (b.position[static_cast<size_t>(c)] - a.position[static_cast<size_t>(c)]);
    }
    result.rotation = quat_slerp(a.rotation, b.rotation, frac);
    result.scale = a.scale + frac * (b.scale - a.scale);
    return result;
}

LocalBone root_delta_no_scale(const LocalBone& from, const LocalBone& to)
{
    const Quat inverse = quat_conjugate(from.rotation);
    LocalBone delta;
    const Vec3 translation = {to.position[0] - from.position[0], to.position[1] - from.position[1],
                              to.position[2] - from.position[2]};
    delta.position = rotate_vector(inverse, translation);
    delta.rotation = quat_multiply(inverse, to.rotation);
    delta.scale = 1.0f;
    return delta;
}

// Applies `first` then `second`.
LocalBone compose_root(const LocalBone& first, const LocalBone& second)
{
    LocalBone result;
    const Vec3 rotated = rotate_vector(second.rotation, first.position);
    for (int c = 0; c < 3; ++c) {
        result.position[static_cast<size_t>(c)] = second.position[static_cast<size_t>(c)] + rotated[static_cast<size_t>(c)];
    }
    result.rotation = quat_multiply(second.rotation, first.rotation);
    result.scale = 1.0f;
    return result;
}


// Weight of `index` among blend keys at `value` (ValveResourceFormat
// AnimationFetch.KeyWeight): bracketing keys split weight linearly,
// nearest key past either end takes all.
float fetch_key_weight(const std::vector<float>& keys, float value, int32_t index)
{
    if (index < 0 || static_cast<size_t>(index) >= keys.size()) {
        return 0.0f;
    }
    int32_t lower = -1;
    int32_t upper = -1;
    for (size_t i = 0; i < keys.size(); ++i) {
        if (keys[i] <= value && (lower < 0 || keys[i] > keys[static_cast<size_t>(lower)])) {
            lower = static_cast<int32_t>(i);
        }
        if (keys[i] >= value && (upper < 0 || keys[i] < keys[static_cast<size_t>(upper)])) {
            upper = static_cast<int32_t>(i);
        }
    }
    if (lower < 0 || upper < 0 || upper == lower) {
        const int32_t only = lower >= 0 ? lower : upper;
        return only == index ? 1.0f : 0.0f;
    }
    if (index != lower && index != upper) {
        return 0.0f;
    }
    const float span = keys[static_cast<size_t>(upper)] - keys[static_cast<size_t>(lower)];
    const float t = span != 0.0f ? (value - keys[static_cast<size_t>(lower)]) / span : 0.0f;
    return index == lower ? 1.0f - t : t;
}

float fetch_triangle_corner_weight(int32_t index, int32_t width, int32_t height, int32_t cell_x, int32_t cell_y,
                                   float u, float v)
{
    const auto grid_index = [](int32_t w, int32_t h, int32_t x, int32_t y) -> int32_t {
        const int32_t cx = std::clamp(x, 0, w - 1);
        const int32_t cy = std::clamp(y, 0, h - 1);
        return cx + cy * w;
    };
    const int32_t bottom_left = grid_index(width, height, cell_x, cell_y);
    const int32_t bottom_right = grid_index(width, height, cell_x + 1, cell_y);
    const int32_t top_left = grid_index(width, height, cell_x, cell_y + 1);
    const int32_t top_right = grid_index(width, height, cell_x + 1, cell_y + 1);

    int32_t corner0 = 0, corner1 = 0, corner2 = 0;
    float weight0 = 0.0f, weight1 = 0.0f;
    const bool odd_cell = ((cell_x + cell_y) & 1) != 0;
    if (odd_cell && u + v <= 1.0f) {
        corner0 = top_left; corner1 = bottom_left; corner2 = bottom_right;
        weight0 = v; weight1 = 1.0f - u - v;
    } else if (odd_cell) {
        corner0 = bottom_right; corner1 = top_right; corner2 = top_left;
        weight0 = 1.0f - v; weight1 = u + v - 1.0f;
    } else if (u <= v) {
        corner0 = top_right; corner1 = top_left; corner2 = bottom_left;
        weight0 = u; weight1 = v - u;
    } else {
        corner0 = bottom_left; corner1 = bottom_right; corner2 = top_right;
        weight0 = 1.0f - u; weight1 = u - v;
    }
    if (weight1 < 0.001f) {
        weight1 = 0.0f;
    }
    const float weight2 = std::max(0.0f, 1.0f - weight0 - weight1);
    float total = 0.0f;
    if (corner0 == index) total += weight0;
    if (corner1 == index) total += weight1;
    if (corner2 == index) total += weight2;
    return total;
}

float fetch_triangle_weight(const std::vector<float>& row_keys, const std::vector<float>& column_keys,
                            float row_value, float column_value, int32_t index)
{
    const int32_t width = static_cast<int32_t>(row_keys.size());
    const int32_t height = static_cast<int32_t>(column_keys.size());
    if (width <= 0 || height <= 0) {
        return 0.0f;
    }
    int32_t cell_x = 0;
    int32_t cell_y = 0;
    float u = 0.0f, v = 0.0f;
    float closest = 1000.0f;
    const int32_t cell_rows = std::max(height - 1, 1);
    for (int32_t x = 0; x < width - 1; ++x) {
        const float row_span = row_keys[static_cast<size_t>(x) + 1] - row_keys[static_cast<size_t>(x)];
        const float cell_u = row_span != 0.0f ? (row_value - row_keys[static_cast<size_t>(x)]) / row_span : 0.0f;
        for (int32_t y = 0; y < cell_rows; ++y) {
            const float column_span =
                y + 1 < height ? column_keys[static_cast<size_t>(y) + 1] - column_keys[static_cast<size_t>(y)] : 0.0f;
            const float cell_v = column_span != 0.0f
                                     ? (column_value - column_keys[static_cast<size_t>(y)]) / column_span
                                     : 0.0f;
            if (cell_u <= 1.0f && cell_v <= 1.0f) {
                return fetch_triangle_corner_weight(index, width, height, x, y, std::max(cell_u, 0.0f),
                                                    std::max(cell_v, 0.0f));
            }
            const float offset_u = cell_u - 0.5f;
            const float offset_v = cell_v - 0.5f;
            const float distance = offset_v * offset_v + offset_u * offset_u;
            if (distance < closest) {
                closest = distance;
                cell_x = x;
                cell_y = y;
                u = std::clamp(cell_u, 0.0f, 1.0f);
                v = std::clamp(cell_v, 0.0f, 1.0f);
            }
        }
    }
    return fetch_triangle_corner_weight(index, width, height, cell_x, cell_y, u, v);
}

float fetch_weight(const Sequence& sequence, int32_t index, float pose0, float pose1)
{
    if (sequence.is_2d) {
        const int32_t rows = sequence.group_size[0];
        const int32_t columns = sequence.group_size[1];
        if (rows <= 0 || columns <= 0) {
            return 0.0f;
        }
        std::vector<float> row_keys(static_cast<size_t>(rows), 0.0f);
        for (int32_t r = 0; r < rows; ++r) {
            if (static_cast<size_t>(r) < sequence.keys0.size()) {
                row_keys[static_cast<size_t>(r)] = sequence.keys0[static_cast<size_t>(r)];
            }
        }
        std::vector<float> column_keys(static_cast<size_t>(columns), 0.0f);
        for (int32_t c = 0; c < columns; ++c) {
            const size_t source = static_cast<size_t>(rows * c);
            if (source < sequence.keys1.size()) {
                column_keys[static_cast<size_t>(c)] = sequence.keys1[source];
            }
        }
        if (sequence.is_triangle) {
            return fetch_triangle_weight(row_keys, column_keys, pose0, pose1, index);
        }
        return fetch_key_weight(row_keys, pose0, index % rows) *
               fetch_key_weight(column_keys, pose1, index / rows);
    }
    const float value = sequence.fixed_weight ? sequence.fixed_value : pose0;
    return fetch_key_weight(sequence.keys0, value, index);
}

LocalBone bind_local(const s2_animation* handle, size_t bone)
{
    LocalBone local;
    local.position = handle->bones[bone].position;
    local.rotation = handle->bones[bone].rotation;
    local.scale = handle->bones[bone].scale;
    return local;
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
        const std::vector<LocalBone> sampled = sample_clip_locals(handle, clip, time);
        compose_worlds(handle, sampled, out_world_matrices);
    });
}

size_t s2_animation_sequence_count(const s2_animation* animation)
{
    try {
        return check_handle(animation)->sequences.size();
    } catch (...) {
        return 0;
    }
}

s2_result s2_animation_sequence_view_at(const s2_animation* animation, size_t index, s2_sequence_view* out,
                                        s2_error* error)
{
    return s2::guard(error, [&] {
        const s2_animation* handle = check_handle(animation);
        if (out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "sequence view requires an output struct");
        }
        if (index >= handle->sequences.size()) {
            s2::fail(S2_ERR_BOUNDS, "sequence index out of range");
        }
        const Sequence& sequence = handle->sequences[index];
        out->name = sequence.name.c_str();
        out->bone_mask_name = "";
        if (sequence.mask_index > 0 &&
            static_cast<size_t>(sequence.mask_index) < handle->bone_masks.size()) {
            out->bone_mask_name = handle->bone_masks[static_cast<size_t>(sequence.mask_index)].name.c_str();
        }
        out->reference_count = static_cast<uint32_t>(sequence.references.size());
        out->pose_parameter[0] = sequence.pose_parameter[0];
        out->pose_parameter[1] = sequence.pose_parameter[1];
        out->flags = 0;
        if (sequence.is_1d) out->flags |= S2_SEQ_1D;
        if (sequence.is_2d) out->flags |= S2_SEQ_2D;
        if (sequence.is_triangle) out->flags |= S2_SEQ_TRIANGLE;
        if (sequence.fixed_weight) out->flags |= S2_SEQ_FIXED;
    });
}

s2_result s2_animation_sample_sequence(const s2_animation* animation, size_t index, float time, float pose0,
                                       float pose1, float* out_world_matrices, size_t capacity_floats,
                                       s2_error* error)
{
    return s2::guard(error, [&] {
        const s2_animation* handle = check_handle(animation);
        if (out_world_matrices == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "sequence sample requires an output buffer");
        }
        if (index >= handle->sequences.size()) {
            s2::fail(S2_ERR_BOUNDS, "sequence index out of range");
        }
        const size_t bone_count = handle->bones.size();
        if (capacity_floats < bone_count * 16) {
            s2::fail(S2_ERR_BOUNDS, "sequence output buffer is too small");
        }
        const Sequence& sequence = handle->sequences[index];

        std::vector<LocalBone> blended(bone_count);
        float running = 0.0f;
        for (size_t ref = 0; ref < sequence.references.size(); ++ref) {
            const float weight = fetch_weight(sequence, static_cast<int32_t>(ref), pose0, pose1);
            if (weight <= 0.0f) {
                continue;
            }
            const int64_t clip_index = ref < sequence.resolved_clips.size() ? sequence.resolved_clips[ref] : -1;
            if (clip_index < 0) {
                continue;
            }
            const std::vector<LocalBone> locals =
                sample_clip_locals(handle, handle->clips[static_cast<size_t>(clip_index)], time);
            if (running <= 0.0f) {
                blended = locals;
                running = weight;
                continue;
            }
            const float t = weight / (running + weight);
            for (size_t i = 0; i < bone_count; ++i) {
                for (int c = 0; c < 3; ++c) {
                    blended[i].position[static_cast<size_t>(c)] +=
                        t * (locals[i].position[static_cast<size_t>(c)] - blended[i].position[static_cast<size_t>(c)]);
                }
                blended[i].rotation = quat_slerp(blended[i].rotation, locals[i].rotation, t);
                blended[i].scale += t * (locals[i].scale - blended[i].scale);
            }
            running += weight;
        }
        if (running <= 0.0f) {
            for (size_t i = 0; i < bone_count; ++i) {
                blended[i] = bind_local(handle, i);
            }
        }

        if (sequence.mask_index > 0 &&
            static_cast<size_t>(sequence.mask_index) < handle->bone_masks.size()) {
            const BoneMask& mask = handle->bone_masks[static_cast<size_t>(sequence.mask_index)];
            std::vector<float> mask_weights(bone_count, 0.0f);
            for (const auto& [bone_index, weight] : mask.weights) {
                if (bone_index >= 0 && static_cast<size_t>(bone_index) < bone_count) {
                    mask_weights[static_cast<size_t>(bone_index)] = weight;
                }
            }
            for (size_t i = 0; i < bone_count; ++i) {
                const float w = mask_weights[i];
                if (w <= 0.0f) {
                    blended[i] = bind_local(handle, i);
                    continue;
                }
                const LocalBone bind = bind_local(handle, i);
                for (int c = 0; c < 3; ++c) {
                    blended[i].position[static_cast<size_t>(c)] =
                        bind.position[static_cast<size_t>(c)] +
                        w * (blended[i].position[static_cast<size_t>(c)] - bind.position[static_cast<size_t>(c)]);
                }
                blended[i].rotation = quat_slerp(bind.rotation, blended[i].rotation, w);
                blended[i].scale = bind.scale + w * (blended[i].scale - bind.scale);
            }
        }

        compose_worlds(handle, blended, out_world_matrices);
    });
}

s2_result s2_animation_root_motion_frame_count(const s2_animation* animation, size_t clip_index,
                                               uint32_t* out, s2_error* error)
{
    return s2::guard(error, [&] {
        const s2_animation* handle = check_handle(animation);
        if (out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "root motion query requires an output value");
        }
        if (clip_index >= handle->clips.size()) {
            s2::fail(S2_ERR_BOUNDS, "animation clip index out of range");
        }
        const Clip& clip = handle->clips[clip_index];
        *out = clip.ag2_index >= 0
                    ? static_cast<uint32_t>(handle->ag2_clips[static_cast<size_t>(clip.ag2_index)].root_motion.size())
                    : 0u;
    });
}

s2_result s2_animation_root_motion_at(const s2_animation* animation, size_t clip_index, float time,
                                      float out_position[3], float out_rotation[4], s2_error* error)
{
    return s2::guard(error, [&] {
        const s2_animation* handle = check_handle(animation);
        if (out_position == nullptr || out_rotation == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "root motion sample requires output arrays");
        }
        if (clip_index >= handle->clips.size()) {
            s2::fail(S2_ERR_BOUNDS, "animation clip index out of range");
        }
        const Clip& clip = handle->clips[clip_index];
        LocalBone bone;
        if (clip.ag2_index >= 0) {
            bone = root_transform_at(handle->ag2_clips[static_cast<size_t>(clip.ag2_index)], clip,
                                     normalize_clip_time(clip, time, clip.looping));
        }
        for (int c = 0; c < 3; ++c) {
            out_position[c] = bone.position[static_cast<size_t>(c)];
        }
        for (int c = 0; c < 4; ++c) {
            out_rotation[c] = bone.rotation[static_cast<size_t>(c)];
        }
    });
}

s2_result s2_animation_root_motion_delta(const s2_animation* animation, size_t clip_index,
                                         float from_time, float to_time, float out_position[3],
                                         float out_rotation[4], s2_error* error)
{
    return s2::guard(error, [&] {
        const s2_animation* handle = check_handle(animation);
        if (out_position == nullptr || out_rotation == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "root motion delta requires output arrays");
        }
        if (clip_index >= handle->clips.size()) {
            s2::fail(S2_ERR_BOUNDS, "animation clip index out of range");
        }
        const Clip& clip = handle->clips[clip_index];
        LocalBone delta;
        if (clip.ag2_index >= 0) {
            const Ag2Clip& ag2 = handle->ag2_clips[static_cast<size_t>(clip.ag2_index)];
            if (ag2.root_motion.size() > 1) {
                const float duration = clip_duration(clip);
                const float from = normalize_clip_time(clip, from_time, false);
                const float to = normalize_clip_time(clip, to_time, false);
                if (from <= to) {
                    delta = root_delta_no_scale(root_transform_at(ag2, clip, from), root_transform_at(ag2, clip, to));
                } else {
                    const LocalBone pre = root_delta_no_scale(root_transform_at(ag2, clip, from),
                                                              root_transform_at(ag2, clip, duration));
                    const LocalBone post = root_delta_no_scale(root_transform_at(ag2, clip, 0.0f),
                                                               root_transform_at(ag2, clip, to));
                    delta = compose_root(pre, post);
                }
            }
        }
        for (int c = 0; c < 3; ++c) {
            out_position[c] = delta.position[static_cast<size_t>(c)];
        }
        for (int c = 0; c < 4; ++c) {
            out_rotation[c] = delta.rotation[static_cast<size_t>(c)];
        }
    });
}

s2_result s2_animation_sample_morph_values(const s2_animation* animation, size_t clip_index, float time,
                                           s2_animation_morph_value_callback callback, void* user,
                                           s2_error* error)
{
    return s2::guard(error, [&] {
        const s2_animation* handle = check_handle(animation);
        if (callback == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "morph value sampling requires a callback");
        }
        if (clip_index >= handle->clips.size()) {
            s2::fail(S2_ERR_BOUNDS, "animation clip index out of range");
        }
        for (const auto& [name, value] : sample_data_values(handle, handle->clips[clip_index], time)) {
            callback(name.c_str(), value, user);
        }
    });
}

namespace {

const Clip& clip_at(const s2_animation* handle, size_t clip_index)
{
    if (clip_index >= handle->clips.size()) {
        s2::fail(S2_ERR_BOUNDS, "animation clip index out of range");
    }
    return handle->clips[clip_index];
}

const Ag2Clip* ag2_at(const s2_animation* handle, const Clip& clip)
{
    return clip.ag2_index >= 0 ? &handle->ag2_clips[static_cast<size_t>(clip.ag2_index)] : nullptr;
}

} // namespace

size_t s2_animation_event_count(const s2_animation* animation, size_t clip_index)
{
    try {
        const s2_animation* handle = check_handle(animation);
        return clip_at(handle, clip_index).events.size();
    } catch (...) {
        return 0;
    }
}

s2_result s2_animation_event_at(const s2_animation* animation, size_t clip_index, size_t event_index,
                                s2_animation_event_view* out, s2_error* error)
{
    return s2::guard(error, [&] {
        const s2_animation* handle = check_handle(animation);
        if (out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "event access requires an output view");
        }
        const Clip& clip = clip_at(handle, clip_index);
        if (event_index >= clip.events.size()) {
            s2::fail(S2_ERR_BOUNDS, "animation event index out of range");
        }
        const ClipEvent& event = clip.events[event_index];
        out->name = event.name.c_str();
        out->frame = event.frame;
        out->end_frame = event.end_frame;
        out->cycle = event.cycle;
        out->duration = event.duration;
        out->options = event.options.c_str();
    });
}

size_t s2_animation_activity_count(const s2_animation* animation, size_t clip_index)
{
    try {
        const s2_animation* handle = check_handle(animation);
        return clip_at(handle, clip_index).activities.size();
    } catch (...) {
        return 0;
    }
}

s2_result s2_animation_activity_at(const s2_animation* animation, size_t clip_index,
                                   size_t activity_index, s2_animation_activity_view* out,
                                   s2_error* error)
{
    return s2::guard(error, [&] {
        const s2_animation* handle = check_handle(animation);
        if (out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "activity access requires an output view");
        }
        const Clip& clip = clip_at(handle, clip_index);
        if (activity_index >= clip.activities.size()) {
            s2::fail(S2_ERR_BOUNDS, "animation activity index out of range");
        }
        const ClipActivity& activity = clip.activities[activity_index];
        out->name = activity.name.c_str();
        out->activity = activity.activity;
        out->flags = activity.flags;
        out->weight = activity.weight;
    });
}

size_t s2_animation_float_curve_count(const s2_animation* animation, size_t clip_index)
{
    try {
        const s2_animation* handle = check_handle(animation);
        const Ag2Clip* ag2 = ag2_at(handle, clip_at(handle, clip_index));
        return ag2 != nullptr ? ag2->float_curves.size() : 0;
    } catch (...) {
        return 0;
    }
}

s2_result s2_animation_float_curve_at(const s2_animation* animation, size_t clip_index,
                                      size_t curve_index, s2_float_curve_view* out, s2_error* error)
{
    return s2::guard(error, [&] {
        const s2_animation* handle = check_handle(animation);
        if (out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "float curve access requires an output view");
        }
        const Ag2Clip* ag2 = ag2_at(handle, clip_at(handle, clip_index));
        if (ag2 == nullptr || curve_index >= ag2->float_curves.size()) {
            s2::fail(S2_ERR_BOUNDS, "float curve index out of range");
        }
        const Ag2FloatCurve& curve = ag2->float_curves[curve_index];
        out->name = curve.name.c_str();
        out->values = curve.values.data();
        out->value_count = curve.values.size();
    });
}

size_t s2_animation_sync_event_count(const s2_animation* animation, size_t clip_index)
{
    try {
        const s2_animation* handle = check_handle(animation);
        const Ag2Clip* ag2 = ag2_at(handle, clip_at(handle, clip_index));
        return ag2 != nullptr ? ag2->sync_events.size() : 0;
    } catch (...) {
        return 0;
    }
}

s2_result s2_animation_sync_event_at(const s2_animation* animation, size_t clip_index,
                                     size_t event_index, s2_sync_event_view* out, s2_error* error)
{
    return s2::guard(error, [&] {
        const s2_animation* handle = check_handle(animation);
        if (out == nullptr) {
            s2::fail(S2_ERR_INVALID_ARGUMENT, "sync event access requires an output view");
        }
        const Ag2Clip* ag2 = ag2_at(handle, clip_at(handle, clip_index));
        if (ag2 == nullptr || event_index >= ag2->sync_events.size()) {
            s2::fail(S2_ERR_BOUNDS, "sync event index out of range");
        }
        const Ag2SyncEvent& event = ag2->sync_events[event_index];
        out->id = event.id.c_str();
        out->start_time = event.start_time;
        out->duration = event.duration;
    });
}

} // extern "C"
