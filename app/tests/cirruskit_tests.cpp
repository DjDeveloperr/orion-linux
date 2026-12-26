#include "cirruskit/cirrus_spring.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>

using namespace cirruskit;

namespace {

int g_failures = 0;

void
expect_true(bool cond, const char* msg)
{
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        ++g_failures;
    }
}

void
test_spring_convergence_presets()
{
    const SpringConfig presets[] = {kSpringSnappy, kSpringSmooth, kSpringBouncy};
    for (const auto& cfg : presets) {
        Spring s{};
        s.snap(0.0f);
        s.set_target(1.0f, cfg);

        int steps = 0;
        bool running = true;
        while (running && steps < 600) {
            running = s.step(1.0f / 120.0f);
            ++steps;
        }
        expect_true(!running, "spring should settle cleanly within 5s");
        expect_true(std::fabs(s.value - 1.0f) < 1e-4f, "spring should converge exactly to target");
        expect_true(std::fabs(s.velocity) < 1e-4f, "settled spring velocity must be zero");
    }
}

void
test_spring_refresh_rate_invariance()
{
    // Verify 60Hz, 120Hz ProMotion, and 240Hz displays produce matching trajectories
    Spring s60{}, s120{}, s240{};
    s60.set_target(1.0f, kSpringSmooth);
    s120.set_target(1.0f, kSpringSmooth);
    s240.set_target(1.0f, kSpringSmooth);

    for (int i = 0; i < 12; ++i) s60.step(1.0f / 60.0f);
    for (int i = 0; i < 24; ++i) s120.step(1.0f / 120.0f);
    for (int i = 0; i < 48; ++i) s240.step(1.0f / 240.0f);

    expect_true(std::fabs(s60.value - s120.value) < 0.005f, "60Hz and 120Hz spring trajectories match");
    expect_true(std::fabs(s120.value - s240.value) < 0.002f, "120Hz and 240Hz spring trajectories match");
}

void
test_spring_velocity_retargeting()
{
    Spring s{};
    s.snap(0.0f);
    s.set_target(1.0f, kSpringSnappy);
    for (int i = 0; i < 10; ++i) s.step(1.0f / 120.0f);
    const float mid_vel = s.velocity;
    expect_true(mid_vel > 0.5f, "spring accelerates toward target");

    // Retarget mid-flight: velocity must be preserved smoothly (no discontinuity)
    s.set_target(0.0f);
    expect_true(std::fabs(s.velocity - mid_vel) < 1e-6f, "retargeting preserves velocity");

    int steps = 0;
    while (s.step(1.0f / 120.0f) && steps < 600) ++steps;
    expect_true(std::fabs(s.value) < 1e-4f, "retargeted spring settles back to 0");
}

} // namespace

int
main()
{
    test_spring_convergence_presets();
    test_spring_refresh_rate_invariance();
    test_spring_velocity_retargeting();

    if (g_failures == 0) {
        std::printf("cirruskit_tests: ALL PASSED\n");
        return EXIT_SUCCESS;
    }
    std::fprintf(stderr, "cirruskit_tests: %d failure(s)\n", g_failures);
    return EXIT_FAILURE;
}
