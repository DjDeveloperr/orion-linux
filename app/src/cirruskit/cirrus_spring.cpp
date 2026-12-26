#include "cirrus_spring.h"

#include <algorithm>

namespace cirruskit {

bool
Spring::step(float dt_sec)
{
    if (is_settled()) {
        value = target;
        velocity = 0.0f;
        return false;
    }

    // Clamp large frame hiccups so the spring never explodes
    float remaining = std::clamp(dt_sec, 0.0001f, 0.05f);
    constexpr float kMaxSubstep = 1.0f / 240.0f;
    const float inv_mass = 1.0f / std::max(config.mass, 0.05f);

    while (remaining > 0.0f) {
        const float dt = std::min(remaining, kMaxSubstep);
        const float displacement = value - target;
        const float spring_force = -config.stiffness * displacement;
        const float damping_force = -config.damping * velocity;
        const float accel = (spring_force + damping_force) * inv_mass;
        velocity += accel * dt;
        value += velocity * dt;
        remaining -= dt;
    }

    if (is_settled()) {
        value = target;
        velocity = 0.0f;
        return false;
    }
    return true;
}

} // namespace cirruskit
