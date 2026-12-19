// SPDX-License-Identifier: MIT
// Unit tests for viewer camera math.
#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest.h>

#include "camera.h"
#include "math.h"

using namespace viewer;

namespace {
Bounds unit_bounds()
{
    return Bounds{{-1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, 1.0f}};
}
} // namespace

TEST_CASE("camera orbit drag rotates and clamps pitch")
{
    Camera camera;
    camera.set_bounds(unit_bounds());
    camera.reset();
    const float yaw0 = camera.yaw();
    camera.orbit_drag(50.0f, 0.0f);
    CHECK(camera.yaw() == doctest::Approx(yaw0 + 0.5f));
    camera.orbit_drag(0.0f, 100000.0f);
    CHECK(camera.pitch() <= 1.46f);
    camera.orbit_drag(0.0f, -100000.0f);
    CHECK(camera.pitch() >= -1.46f);
}

TEST_CASE("camera zoom clamps around the model radius")
{
    Camera camera;
    camera.set_bounds(unit_bounds());
    camera.reset();
    const float start = camera.distance();
    camera.zoom(0.5f);
    CHECK(camera.distance() == doctest::Approx(start * 0.5f));
    for (int i = 0; i < 100; ++i) {
        camera.zoom(0.5f);
    }
    CHECK(camera.distance() > 0.0f);
    const float radius = length(Vec3{2.0f, 2.0f, 2.0f}) * 0.5f;
    CHECK(camera.distance() >= radius * 0.02f - 1e-4f);
}

TEST_CASE("camera focus recentres on bounds")
{
    Camera camera;
    camera.set_bounds(unit_bounds());
    camera.reset();
    const Bounds far{{10.0f, 20.0f, 30.0f}, {12.0f, 22.0f, 32.0f}};
    camera.focus(far);
    const Vec3 center = camera.target();
    CHECK(center.x == doctest::Approx(11.0f));
    CHECK(center.y == doctest::Approx(21.0f));
    CHECK(center.z == doctest::Approx(31.0f));
}

TEST_CASE("projection and view matrices have expected entries")
{
    Camera camera;
    camera.set_bounds(unit_bounds());
    camera.reset();
    const Mat4 projection = camera.projection(16.0f / 9.0f);
    CHECK(projection[11] == doctest::Approx(-1.0f));
    CHECK(projection[0] > 0.0f);
    CHECK(projection[5] > projection[0]); // aspect > 1 shrinks x

    const Mat4 view = camera.view();
    // Camera looks at its target: transforming the target lands on -z.
    const Vec3 target_in_view = transform_point(view, camera.target());
    CHECK(target_in_view.x == doctest::Approx(0.0f).epsilon(1e-4));
    CHECK(target_in_view.y == doctest::Approx(0.0f).epsilon(1e-4));
    CHECK(target_in_view.z < 0.0f);
}

TEST_CASE("screen centre ray points at the target")
{
    Camera camera;
    camera.set_bounds(unit_bounds());
    camera.reset();
    const Ray ray = camera.ray_from_screen(640.0f, 400.0f, 1280.0f, 800.0f);
    const Vec3 to_target = normalize(camera.target() - camera.eye());
    CHECK(dot(ray.direction, to_target) == doctest::Approx(1.0f).epsilon(1e-3));
}

TEST_CASE("ray AABB intersection")
{
    Ray ray;
    ray.origin = {0.0f, 0.0f, 10.0f};
    ray.direction = {0.0f, 0.0f, -1.0f};
    CHECK(ray_aabb(ray, {-1, -1, -1}, {1, 1, 1}) == doctest::Approx(9.0f));

    ray.origin = {10.0f, 0.0f, 0.0f};
    CHECK(ray_aabb(ray, {-1, -1, -1}, {1, 1, 1}) < 0.0f); // parallel miss

    ray.origin = {0.0f, 0.0f, 10.0f};
    ray.direction = {0.0f, 0.0f, 1.0f};
    CHECK(ray_aabb(ray, {-1, -1, -1}, {1, 1, 1}) < 0.0f); // behind
}

TEST_CASE("fly mode toggles and preserves the viewed point")
{
    Camera camera;
    camera.set_bounds(unit_bounds());
    camera.reset();
    const Vec3 before = camera.target();
    camera.toggle_mode();
    CHECK(camera.mode() == Camera::Mode::Fly);
    const Vec3 after = camera.target();
    CHECK(length(after - before) < 1e-3f);
    camera.toggle_mode();
    CHECK(camera.mode() == Camera::Mode::Orbit);
}

TEST_CASE("leaving fly mode preserves the eye position")
{
    Camera camera;
    camera.set_bounds(unit_bounds());
    camera.reset();
    camera.toggle_mode();
    camera.fly_look(120.0f, -40.0f);
    camera.fly_move({0.5f, 0.0f, -0.5f}, 1.5f);
    const Vec3 eye_before = camera.eye();
    camera.toggle_mode();
    CHECK(camera.mode() == Camera::Mode::Orbit);
    CHECK(length(camera.eye() - eye_before) < 1e-3f);
}

TEST_CASE("source to y-up maps Source Z to world up")
{
    const Mat4 m = source_to_y_up();
    const Vec3 up = transform_point(m, {0.0f, 0.0f, 1.0f});
    CHECK(up.x == doctest::Approx(0.0f));
    CHECK(up.y == doctest::Approx(1.0f));
    CHECK(up.z == doctest::Approx(0.0f));
    const Vec3 forward = transform_point(m, {1.0f, 0.0f, 0.0f});
    CHECK(forward.x == doctest::Approx(1.0f));
    const Vec3 left = transform_point(m, {0.0f, 1.0f, 0.0f});
    CHECK(left.z == doctest::Approx(-1.0f));
    // Right-handed, so the mapping is a rotation and not a mirror.
    CHECK(dot(cross(forward, left), up) == doctest::Approx(1.0f));
}

TEST_CASE("frustum culling keeps visible boxes and drops others")
{
    Camera camera;
    camera.set_bounds(unit_bounds());
    camera.reset();
    const Mat4 view_projection = multiply(camera.projection(1.0f), camera.view());
    const Frustum frustum = Frustum::from_view_projection(view_projection);

    CHECK(frustum.contains_aabb({-1.0f, -1.0f, -1.0f}, {1.0f, 1.0f, 1.0f}));
    // Far behind the camera.
    CHECK(!frustum.contains_aabb({-1.0f, -1.0f, 1000.0f}, {1.0f, 1.0f, 1002.0f}));
    // Far to the side.
    CHECK(!frustum.contains_aabb({5000.0f, -1.0f, -1.0f}, {5002.0f, 1.0f, 1.0f}));
    // Straddling the frustum boundary is still drawn.
    CHECK(frustum.contains_aabb({-1000.0f, -1.0f, -1.0f}, {0.5f, 1.0f, 1.0f}));
}
