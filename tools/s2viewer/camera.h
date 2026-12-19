// SPDX-License-Identifier: MIT
// Orbit and fly cameras with picking rays.
#pragma once

#include "math.h"

namespace viewer {

struct Bounds {
    Vec3 min{0.0f, 0.0f, 0.0f};
    Vec3 max{0.0f, 0.0f, 0.0f};

    Vec3 center() const { return (min + max) * 0.5f; }
    float radius() const { return length(max - min) * 0.5f; }
};

struct Ray {
    Vec3 origin;
    Vec3 direction;
};

class Camera {
public:
    enum class Mode { Orbit, Fly };

    void set_bounds(const Bounds& bounds);
    void reset();

    Mode mode() const { return m_mode; }
    void toggle_mode();
    void set_mode(Mode mode) { m_mode = mode; }

    void orbit_drag(float dx, float dy);
    void zoom(float factor);
    void fly_move(const Vec3& forward_right_up, float amount);
    void fly_look(float dx, float dy);
    void focus(const Bounds& bounds);

    Vec3 eye() const;
    Vec3 target() const;
    Mat4 view() const;
    Mat4 projection(float aspect) const;
    Ray ray_from_screen(float x, float y, float width, float height) const;

    float yaw() const { return m_yaw; }
    float pitch() const { return m_pitch; }
    float distance() const { return m_distance; }

private:
    Mode m_mode = Mode::Orbit;
    Vec3 m_target{0.0f, 0.0f, 0.0f};
    float m_radius = 1.0f;
    float m_yaw = 0.35f;
    float m_pitch = 0.22f;
    float m_distance = 2.0f;
    Vec3 m_fly_position{0.0f, 0.0f, 3.0f};
    Vec3 m_fly_forward{0.0f, 0.0f, -1.0f};
    Vec3 m_fly_up{0.0f, 1.0f, 0.0f};
};

// CPU picking: ray against an axis-aligned box, returning the entry
// distance or a negative value on a miss.
float ray_aabb(const Ray& ray, const Vec3& box_min, const Vec3& box_max);

// View frustum planes (a, b, c, d with the inside being >= 0).
struct Frustum {
    float planes[6][4];

    static Frustum from_view_projection(const Mat4& view_projection);
    bool contains_aabb(const Vec3& box_min, const Vec3& box_max) const;
};

} // namespace viewer
