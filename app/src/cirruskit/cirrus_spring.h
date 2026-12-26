#pragma once

#include <gtk/gtk.h>

#include <cmath>
#include <cstdint>

namespace cirruskit {

struct SpringConfig {
    float stiffness = 380.0f;
    float damping = 30.0f;
    float mass = 1.0f;
};

// Apple HIG-inspired critically-damped / lightly-underdamped spring presets
inline constexpr SpringConfig kSpringSnappy{480.0f, 36.0f, 1.0f};
inline constexpr SpringConfig kSpringSmooth{320.0f, 31.0f, 1.0f};
inline constexpr SpringConfig kSpringBouncy{400.0f, 25.0f, 1.0f};

struct Spring {
    float value = 0.0f;
    float velocity = 0.0f;
    float target = 0.0f;
    SpringConfig config = kSpringSnappy;

    void snap(float v) {
        value = v;
        target = v;
        velocity = 0.0f;
    }

    void set_target(float t, SpringConfig cfg) {
        target = t;
        config = cfg;
    }

    void set_target(float t) {
        target = t;
    }

    bool is_settled(float pos_eps = 0.001f, float vel_eps = 0.002f) const {
        return std::fabs(value - target) <= pos_eps && std::fabs(velocity) <= vel_eps;
    }

    // Advances the spring by dt_sec using sub-stepped semi-implicit Euler so
    // trajectories are identical across 60Hz, 120Hz ProMotion, and 240Hz displays.
    // Returns true if still animating, false once settled.
    bool step(float dt_sec);
};

} // namespace cirruskit
