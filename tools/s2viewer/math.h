// SPDX-License-Identifier: MIT
// Small vector/matrix helpers for the viewer (column-major matrices).
#pragma once

#include <array>
#include <cmath>
#include <cstddef>

namespace viewer {

struct Vec3 {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

inline Vec3 operator+(const Vec3& a, const Vec3& b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator-(const Vec3& a, const Vec3& b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator*(const Vec3& a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 cross(const Vec3& a, const Vec3& b)
{
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline float length(const Vec3& v) { return std::sqrt(dot(v, v)); }
inline Vec3 normalize(const Vec3& v)
{
    const float l = length(v);
    return l > 0.0f ? Vec3{v.x / l, v.y / l, v.z / l} : Vec3{0.0f, 0.0f, 0.0f};
}

using Mat4 = std::array<float, 16>;

inline Mat4 identity()
{
    return {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
}

inline Mat4 multiply(const Mat4& a, const Mat4& b)
{
    Mat4 result{};
    result.fill(0.0f);
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) {
                sum += a[static_cast<size_t>(k * 4 + row)] * b[static_cast<size_t>(col * 4 + k)];
            }
            result[static_cast<size_t>(col * 4 + row)] = sum;
        }
    }
    return result;
}

inline Mat4 perspective(float fovy_radians, float aspect, float near_plane, float far_plane)
{
    const float t = 1.0f / std::tan(fovy_radians * 0.5f);
    Mat4 m{};
    m.fill(0.0f);
    m[0] = t / aspect;
    m[5] = t;
    m[10] = (far_plane + near_plane) / (near_plane - far_plane);
    m[11] = -1.0f;
    m[14] = (2.0f * far_plane * near_plane) / (near_plane - far_plane);
    return m;
}

inline Mat4 look_at(const Vec3& eye, const Vec3& center, const Vec3& up_in)
{
    const Vec3 f = normalize(center - eye);
    const Vec3 s = normalize(cross(f, up_in));
    const Vec3 u = cross(s, f);
    Mat4 m = identity();
    m[0] = s.x;  m[1] = u.x;  m[2] = -f.x;
    m[4] = s.y;  m[5] = u.y;  m[6] = -f.y;
    m[8] = s.z;  m[9] = u.z;  m[10] = -f.z;
    m[12] = -dot(s, eye);
    m[13] = -dot(u, eye);
    m[14] = dot(f, eye);
    return m;
}

inline Vec3 transform_point(const Mat4& m, const Vec3& p)
{
    return {m[0] * p.x + m[4] * p.y + m[8] * p.z + m[12],
            m[1] * p.x + m[5] * p.y + m[9] * p.z + m[13],
            m[2] * p.x + m[6] * p.y + m[10] * p.z + m[14]};
}

// Source 2 is Z-up; rotate to Y-up: (x, y, z) -> (x, z, -y).
inline Mat4 source_to_y_up()
{
    Mat4 m = identity();
    m[5] = 0.0f;
    m[6] = -1.0f;
    m[9] = 1.0f;
    m[10] = 0.0f;
    return m;
}

// Row-major 3x4 (Source instance transform) to column-major 4x4.
inline Mat4 from_transform_3x4(const float transform[12])
{
    Mat4 m = identity();
    for (int row = 0; row < 3; ++row) {
        for (int col = 0; col < 4; ++col) {
            m[static_cast<size_t>(col * 4 + row)] = transform[row * 4 + col];
        }
    }
    return m;
}

// Inverse of an affine 4x4 (rotation/scale + translation).
inline Mat4 invert_affine(const Mat4& m)
{
    const float a = m[0], b = m[4], c = m[8];
    const float d = m[1], e = m[5], f = m[9];
    const float g = m[2], hh = m[6], i = m[10];
    const float det = a * (e * i - f * hh) - b * (d * i - f * g) + c * (d * hh - e * g);
    if (std::fabs(det) < 1e-12f) {
        return identity();
    }
    const float inv_det = 1.0f / det;
    Mat4 r = identity();
    r[0] = (e * i - f * hh) * inv_det;
    r[4] = (c * hh - b * i) * inv_det;
    r[8] = (b * f - c * e) * inv_det;
    r[1] = (f * g - d * i) * inv_det;
    r[5] = (a * i - c * g) * inv_det;
    r[9] = (c * d - a * f) * inv_det;
    r[2] = (d * hh - e * g) * inv_det;
    r[6] = (b * g - a * hh) * inv_det;
    r[10] = (a * e - b * d) * inv_det;
    const float tx = m[12], ty = m[13], tz = m[14];
    r[12] = -(r[0] * tx + r[4] * ty + r[8] * tz);
    r[13] = -(r[1] * tx + r[5] * ty + r[9] * tz);
    r[14] = -(r[2] * tx + r[6] * ty + r[10] * tz);
    return r;
}

inline Mat4 translation(const Vec3& t)
{
    Mat4 m = identity();
    m[12] = t.x;
    m[13] = t.y;
    m[14] = t.z;
    return m;
}

} // namespace viewer
