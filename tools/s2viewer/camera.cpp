// SPDX-License-Identifier: MIT
#include "camera.h"

#include <algorithm>

namespace viewer {

namespace {
constexpr float kFovRadians = 0.785398f; // 45 degrees
constexpr float kMinPitch = -1.45f;
constexpr float kMaxPitch = 1.45f;
constexpr float kMinDistanceFactor = 0.02f;
constexpr float kMaxDistanceFactor = 200.0f;
} // namespace

void Camera::set_bounds(const Bounds& bounds)
{
    m_target = bounds.center();
    m_radius = std::max(bounds.radius(), 0.01f);
    m_distance = std::clamp(m_distance, m_radius * kMinDistanceFactor, m_radius * kMaxDistanceFactor);
}

void Camera::reset()
{
    m_yaw = 0.35f;
    m_pitch = 0.22f;
    m_distance = m_radius * 2.1f;
    m_fly_position = m_target + Vec3{0.0f, 0.0f, m_radius * 2.0f};
    m_fly_forward = normalize(m_target - m_fly_position);
    m_fly_up = {0.0f, 1.0f, 0.0f};
}

void Camera::toggle_mode()
{
    if (m_mode == Mode::Orbit) {
        m_fly_position = eye();
        const Vec3 to_target = m_target - m_fly_position;
        m_distance = std::max(length(to_target), 0.01f);
        m_fly_forward = normalize(to_target);
        m_mode = Mode::Fly;
    } else {
        // Reconstruct orbit angles from the current eye so the view does not
        // jump when leaving fly mode.
        m_target = m_fly_position + m_fly_forward * m_distance;
        const Vec3 back = m_fly_position - m_target;
        m_distance = std::max(length(back), 0.01f);
        m_pitch = std::asin(std::clamp(back.y / m_distance, -1.0f, 1.0f));
        m_yaw = std::atan2(back.x, back.z);
        m_mode = Mode::Orbit;
    }
}

void Camera::orbit_drag(float dx, float dy)
{
    m_yaw += dx * 0.01f;
    m_pitch = std::clamp(m_pitch + dy * 0.01f, kMinPitch, kMaxPitch);
}

void Camera::zoom(float factor)
{
    if (m_mode == Mode::Orbit) {
        m_distance = std::clamp(m_distance * factor, m_radius * kMinDistanceFactor,
                                m_radius * kMaxDistanceFactor);
    } else {
        m_fly_position = m_fly_position + m_fly_forward * (m_radius * 0.2f * (factor - 1.0f) * -10.0f);
    }
}

void Camera::fly_move(const Vec3& forward_right_up, float amount)
{
    m_fly_position = m_fly_position + forward_right_up * amount;
}

void Camera::fly_look(float dx, float dy)
{
    m_yaw += dx * 0.005f;
    m_pitch = std::clamp(m_pitch - dy * 0.005f, kMinPitch, kMaxPitch);
    m_fly_forward = {std::cos(m_pitch) * std::sin(m_yaw), std::sin(m_pitch),
                    std::cos(m_pitch) * std::cos(m_yaw)};
}

void Camera::focus(const Bounds& bounds)
{
    m_target = bounds.center();
    m_radius = std::max(bounds.radius(), 0.01f);
    m_distance = m_radius * 2.1f;
}

Vec3 Camera::eye() const
{
    if (m_mode == Mode::Fly) {
        return m_fly_position;
    }
    return m_target + Vec3{m_distance * std::cos(m_pitch) * std::sin(m_yaw),
                           m_distance * std::sin(m_pitch),
                           m_distance * std::cos(m_pitch) * std::cos(m_yaw)};
}

Vec3 Camera::target() const
{
    return m_mode == Mode::Fly ? m_fly_position + m_fly_forward * m_distance : m_target;
}

Mat4 Camera::view() const
{
    return look_at(eye(), target(), {0.0f, 1.0f, 0.0f});
}

Mat4 Camera::projection(float aspect) const
{
    const float near_plane = std::max(0.01f, m_distance * 0.01f);
    return perspective(kFovRadians, aspect, near_plane, m_distance * 20.0f + m_radius * 10.0f);
}

Ray Camera::ray_from_screen(float x, float y, float width, float height) const
{
    // NDC in [-1, 1], y flipped (screen y grows downwards).
    const float ndc_x = (2.0f * x / std::max(width, 1.0f)) - 1.0f;
    const float ndc_y = 1.0f - (2.0f * y / std::max(height, 1.0f));
    const float tan_half = std::tan(kFovRadians * 0.5f);
    const float aspect = width / std::max(height, 1.0f);

    const Vec3 forward = normalize(target() - eye());
    const Vec3 right = normalize(cross(forward, {0.0f, 1.0f, 0.0f}));
    const Vec3 up = cross(right, forward);

    Ray ray;
    ray.origin = eye();
    ray.direction = normalize(forward + right * (ndc_x * tan_half * aspect) + up * (ndc_y * tan_half));
    return ray;
}

float ray_aabb(const Ray& ray, const Vec3& box_min, const Vec3& box_max)
{
    float t_min = 0.0f;
    float t_max = 1e30f;
    const float origin[3] = {ray.origin.x, ray.origin.y, ray.origin.z};
    const float direction[3] = {ray.direction.x, ray.direction.y, ray.direction.z};
    const float low[3] = {box_min.x, box_min.y, box_min.z};
    const float high[3] = {box_max.x, box_max.y, box_max.z};

    for (int axis = 0; axis < 3; ++axis) {
        if (std::fabs(direction[axis]) < 1e-8f) {
            if (origin[axis] < low[axis] || origin[axis] > high[axis]) {
                return -1.0f;
            }
            continue;
        }
        const float inv = 1.0f / direction[axis];
        float t1 = (low[axis] - origin[axis]) * inv;
        float t2 = (high[axis] - origin[axis]) * inv;
        if (t1 > t2) {
            std::swap(t1, t2);
        }
        t_min = std::max(t_min, t1);
        t_max = std::min(t_max, t2);
        if (t_min > t_max) {
            return -1.0f;
        }
    }
    return t_min;
}

Frustum Frustum::from_view_projection(const Mat4& m)
{
    // Rows of a column-major matrix.
    const float row0[4] = {m[0], m[4], m[8], m[12]};
    const float row1[4] = {m[1], m[5], m[9], m[13]};
    const float row2[4] = {m[2], m[6], m[10], m[14]};
    const float row3[4] = {m[3], m[7], m[11], m[15]};

    Frustum frustum{};
    for (int i = 0; i < 4; ++i) {
        frustum.planes[0][i] = row3[i] + row0[i]; // left
        frustum.planes[1][i] = row3[i] - row0[i]; // right
        frustum.planes[2][i] = row3[i] + row1[i]; // bottom
        frustum.planes[3][i] = row3[i] - row1[i]; // top
        frustum.planes[4][i] = row3[i] + row2[i]; // near
        frustum.planes[5][i] = row3[i] - row2[i]; // far
    }
    return frustum;
}

bool Frustum::contains_aabb(const Vec3& box_min, const Vec3& box_max) const
{
    for (const auto& plane : planes) {
        // The positive vertex is the corner farthest along the plane normal.
        const float px = plane[0] >= 0.0f ? box_max.x : box_min.x;
        const float py = plane[1] >= 0.0f ? box_max.y : box_min.y;
        const float pz = plane[2] >= 0.0f ? box_max.z : box_min.z;
        if (plane[0] * px + plane[1] * py + plane[2] * pz + plane[3] < 0.0f) {
            return false;
        }
    }
    return true;
}

} // namespace viewer
