#include "util/adaptive_refresh.h"

#include <atomic>
#include <cerrno>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

using namespace dew::adaptive_refresh;

constexpr uint64_t kMs = 1'000'000ULL;

bool
approx_eq(double a, double b, double eps = 0.01)
{
    return std::fabs(a - b) <= eps;
}

std::string
expect_hz(const char* label, double actual, double expected)
{
    if (!approx_eq(actual, expected)) {
        char buf[256];
        std::snprintf(buf, sizeof(buf), "%s: expected %.2fHz, got %.2fHz", label, expected, actual);
        return std::string(buf);
    }
    return {};
}

std::string
test_active_input_native_hz()
{
    const Config cfg{};
    for (double native : {60.0, 120.0, 240.0}) {
        for (bool on_bat : {false, true}) {
            for (bool apple : {false, true}) {
                StateSnapshot s{};
                s.native_hz = native;
                s.since_last_input_ns = 100 * kMs; // inside 1500ms boost window
                s.window_active = true;
                s.on_battery = on_bat;
                s.is_apple_silicon = apple;
                if (auto err = expect_hz("active input", compute_target_hz(s, cfg), native); !err.empty()) {
                    return err;
                }
            }
        }
    }

    // Active trackpad gesture keeps native Hz even long after last discrete input timestamp.
    StateSnapshot gesture{};
    gesture.native_hz = 120.0;
    gesture.since_last_input_ns = 10'000 * kMs;
    gesture.gesture_active = true;
    gesture.window_active = true;
    gesture.on_battery = true;
    gesture.is_apple_silicon = true;
    return expect_hz("active gesture", compute_target_hz(gesture, cfg), 120.0);
}

std::string
test_idle_ac_vs_battery()
{
    const Config cfg{};

    // Desktop AC 240Hz -> 60Hz idle
    {
        StateSnapshot s{};
        s.native_hz = 240.0;
        s.since_last_input_ns = 3000 * kMs;
        s.window_active = true;
        s.on_battery = false;
        s.is_apple_silicon = false;
        if (auto err = expect_hz("desktop 240Hz AC idle", compute_target_hz(s, cfg), 60.0); !err.empty()) {
            return err;
        }
    }

    // Apple Silicon ProMotion 120Hz AC -> 48Hz idle
    {
        StateSnapshot s{};
        s.native_hz = 120.0;
        s.since_last_input_ns = 3000 * kMs;
        s.window_active = true;
        s.on_battery = false;
        s.is_apple_silicon = true;
        if (auto err = expect_hz("Apple Silicon 120Hz AC idle", compute_target_hz(s, cfg), 48.0); !err.empty()) {
            return err;
        }
    }

    // Battery 120Hz -> 30Hz idle
    {
        StateSnapshot s{};
        s.native_hz = 120.0;
        s.since_last_input_ns = 3000 * kMs;
        s.window_active = true;
        s.on_battery = true;
        s.is_apple_silicon = true;
        if (auto err = expect_hz("battery 120Hz idle", compute_target_hz(s, cfg), 30.0); !err.empty()) {
            return err;
        }
    }

    // Low Power Mode on AC -> 30Hz idle
    {
        StateSnapshot s{};
        s.native_hz = 240.0;
        s.since_last_input_ns = 3000 * kMs;
        s.window_active = true;
        s.on_battery = false;
        s.low_power_mode = true;
        if (auto err = expect_hz("low power mode idle", compute_target_hz(s, cfg), 30.0); !err.empty()) {
            return err;
        }
    }

    return {};
}

std::string
test_media_playing_stays_smooth()
{
    const Config cfg{};

    // Focused idle with audio/video playing on battery must stay >= 60Hz.
    for (double native : {60.0, 120.0, 240.0}) {
        for (bool on_bat : {false, true}) {
            StateSnapshot s{};
            s.native_hz = native;
            s.since_last_input_ns = 10'000 * kMs;
            s.window_active = true;
            s.media_playing = true;
            s.on_battery = on_bat;
            s.is_apple_silicon = true;
            const double hz = compute_target_hz(s, cfg);
            if (hz < 60.0 - 0.01) {
                char buf[256];
                std::snprintf(buf, sizeof(buf), "media playing dropped below 60Hz: %.2fHz (native=%.0f)", hz, native);
                return std::string(buf);
            }
            if (auto err = expect_hz("media playing idle", hz, 60.0); !err.empty()) {
                return err;
            }
        }
    }

    // Native < 60Hz display clamps cleanly to native.
    StateSnapshot slow{};
    slow.native_hz = 48.0;
    slow.since_last_input_ns = 10'000 * kMs;
    slow.window_active = true;
    slow.media_playing = true;
    return expect_hz("48Hz native media", compute_target_hz(slow, cfg), 48.0);
}

std::string
test_unfocused_window()
{
    const Config cfg{};

    // Unfocused, no media, AC -> 20Hz
    {
        StateSnapshot s{};
        s.native_hz = 240.0;
        s.since_last_input_ns = 100 * kMs;
        s.window_active = false;
        s.media_playing = false;
        s.on_battery = false;
        if (auto err = expect_hz("unfocused AC", compute_target_hz(s, cfg), 20.0); !err.empty()) {
            return err;
        }
    }

    // Unfocused, no media, battery -> 15Hz
    {
        StateSnapshot s{};
        s.native_hz = 120.0;
        s.since_last_input_ns = 100 * kMs;
        s.window_active = false;
        s.media_playing = false;
        s.on_battery = true;
        if (auto err = expect_hz("unfocused battery", compute_target_hz(s, cfg), 15.0); !err.empty()) {
            return err;
        }
    }

    // Unfocused, media playing, AC -> 60Hz (tiled video smoothness)
    {
        StateSnapshot s{};
        s.native_hz = 240.0;
        s.window_active = false;
        s.media_playing = true;
        s.on_battery = false;
        if (auto err = expect_hz("unfocused media AC", compute_target_hz(s, cfg), 60.0); !err.empty()) {
            return err;
        }
    }

    // Unfocused, media playing, battery -> 30Hz
    {
        StateSnapshot s{};
        s.native_hz = 120.0;
        s.window_active = false;
        s.media_playing = true;
        s.on_battery = true;
        if (auto err = expect_hz("unfocused media battery", compute_target_hz(s, cfg), 30.0); !err.empty()) {
            return err;
        }
    }

    return {};
}

std::string
test_config_modes_and_overrides()
{
    // DEW_VRR_MODE=off disables all throttling.
    {
        const Config off = parse_config_strings("off", "24", "500");
        if (off.mode != Mode::Off) {
            return "expected Mode::Off";
        }
        StateSnapshot s{};
        s.native_hz = 240.0;
        s.since_last_input_ns = 60'000 * kMs;
        s.window_active = false;
        s.on_battery = true;
        s.low_power_mode = true;
        if (auto err = expect_hz("DEW_VRR_MODE=off", compute_target_hz(s, off), 240.0); !err.empty()) {
            return err;
        }
    }

    // DEW_VRR_MODE=always forces aggressive battery targets even on AC.
    {
        const Config always = parse_config_strings("always", nullptr, nullptr);
        if (always.mode != Mode::Always) {
            return "expected Mode::Always";
        }
        StateSnapshot s{};
        s.native_hz = 240.0;
        s.since_last_input_ns = 5000 * kMs;
        s.window_active = true;
        s.on_battery = false;
        if (auto err = expect_hz("DEW_VRR_MODE=always idle", compute_target_hz(s, always), 30.0); !err.empty()) {
            return err;
        }
    }

    // DEW_IDLE_HZ and DEW_BOOST_MS overrides.
    {
        const Config custom = parse_config_strings("auto", "24", "250");
        if (custom.boost_ns != 250 * kMs) {
            return "DEW_BOOST_MS not parsed properly";
        }
        StateSnapshot s{};
        s.native_hz = 120.0;
        s.since_last_input_ns = 300 * kMs;
        s.window_active = true;
        if (auto err = expect_hz("DEW_IDLE_HZ=24", compute_target_hz(s, custom), 24.0); !err.empty()) {
            return err;
        }
    }

    return {};
}

std::string
test_sysfs_battery_detection()
{
    std::error_code ec;
    const std::filesystem::path root =
        std::filesystem::temp_directory_path(ec) / ("dew_vrr_bat_test_" + std::to_string(getpid()));
    std::filesystem::remove_all(root, ec);

    auto write_file = [](const std::filesystem::path& p, const char* content) {
        std::error_code inner_ec;
        std::filesystem::create_directories(p.parent_path(), inner_ec);
        std::ofstream f(p);
        f << content << "\n";
    };

    // Case 1: Desktop with Bluetooth Apple Magic Trackpad battery (scope=Device, hid- prefix)
    {
        const auto dir = root / "desktop_hid";
        write_file(dir / "hid-9c:58:3c-battery" / "type", "Battery");
        write_file(dir / "hid-9c:58:3c-battery" / "scope", "Device");
        write_file(dir / "hid-9c:58:3c-battery" / "status", "Discharging");
        write_file(dir / "mouse_bat" / "type", "Battery");
        write_file(dir / "mouse_bat" / "scope", "Device");
        write_file(dir / "mouse_bat" / "status", "Discharging");

        if (detect_on_battery_in_dir(dir.c_str())) {
            std::filesystem::remove_all(root, ec);
            return "desktop HID peripheral battery falsely detected as system battery";
        }
    }

    // Case 2: Apple Silicon MacBook unplugged (macsmc-battery Discharging, macsmc-ac online=0)
    {
        const auto dir = root / "macbook_battery";
        write_file(dir / "macsmc-battery" / "type", "Battery");
        write_file(dir / "macsmc-battery" / "scope", "System");
        write_file(dir / "macsmc-battery" / "status", "Discharging");
        write_file(dir / "macsmc-ac" / "type", "Mains");
        write_file(dir / "macsmc-ac" / "online", "0");

        if (!detect_on_battery_in_dir(dir.c_str())) {
            std::filesystem::remove_all(root, ec);
            return "unplugged MacBook not detected as on battery";
        }
    }

    // Case 3: Apple Silicon MacBook plugged in (macsmc-ac online=1)
    {
        const auto dir = root / "macbook_ac";
        write_file(dir / "macsmc-battery" / "type", "Battery");
        write_file(dir / "macsmc-battery" / "scope", "System");
        write_file(dir / "macsmc-battery" / "status", "Not charging");
        write_file(dir / "macsmc-ac" / "type", "Mains");
        write_file(dir / "macsmc-ac" / "online", "1");

        if (detect_on_battery_in_dir(dir.c_str())) {
            std::filesystem::remove_all(root, ec);
            return "plugged-in MacBook falsely detected as on battery";
        }
    }

    std::filesystem::remove_all(root, ec);
    return {};
}

std::atomic<int> g_mock_drm_calls{0};

int
mock_drm_eperm(int /*fd*/, drmVBlankPtr /*vbl*/)
{
    g_mock_drm_calls.fetch_add(1, std::memory_order_relaxed);
    errno = EPERM;
    return -EPERM;
}

int
mock_drm_success_instant(int /*fd*/, drmVBlankPtr /*vbl*/)
{
    g_mock_drm_calls.fetch_add(1, std::memory_order_relaxed);
    return 0;
}

std::string
test_input_wakeup_latency_eperm()
{
    Config cfg{};
    cfg.unfocused_battery_hz = 15.0; // 66.67ms idle period
    Controller ctrl(cfg, true);
    ctrl.set_on_battery_override(1);
    ctrl.set_window_active(false); // immediately unfocused -> 15Hz (66.7ms)

    std::atomic<bool> waiter_started{false};
    std::atomic<uint64_t> waiter_return_ns{0};
    std::atomic<int> waiter_ret{-1};

    std::thread waiter([&] {
        Controller::reset_thread_pacer_state();
        drmVBlank vbl{};
        vbl.request.type = DRM_VBLANK_RELATIVE;
        vbl.request.sequence = 0;
        // Probe call learns EPERM and must return 0 immediately.
        const int probe_ret = ctrl.drm_wait_vblank(-1, &vbl, mock_drm_eperm, 120.0);
        if (probe_ret != 0) {
            waiter_ret.store(probe_ret, std::memory_order_release);
            return;
        }

        vbl.request.sequence = 1;
        waiter_started.store(true, std::memory_order_release);
        const int ret = ctrl.drm_wait_vblank(-1, &vbl, mock_drm_eperm, 120.0);
        waiter_return_ns.store(monotonic_now_ns(), std::memory_order_release);
        waiter_ret.store(ret, std::memory_order_release);
    });

    while (!waiter_started.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    // Let the waiter enter its 66.7ms idle sleep and pass one 120Hz frame (8.33ms).
    std::this_thread::sleep_for(std::chrono::milliseconds(14));

    const uint64_t wake_trigger_ns = monotonic_now_ns();
    ctrl.set_window_active(true);
    ctrl.notify_input();

    waiter.join();

    if (waiter_ret.load() != 0) {
        return "EPERM drm_wait_vblank returned non-zero";
    }

    const uint64_t ret_ns = waiter_return_ns.load();
    const double wakeup_ms = (ret_ns > wake_trigger_ns)
        ? static_cast<double>(ret_ns - wake_trigger_ns) / 1e6
        : 0.0;

    if (wakeup_ms >= 10.0) {
        char buf[256];
        std::snprintf(buf, sizeof(buf), "EPERM input wakeup too slow: %.2fms (expected < 10ms)", wakeup_ms);
        return std::string(buf);
    }

    return {};
}

std::string
test_input_wakeup_latency_real_drm()
{
    Config cfg{};
    cfg.unfocused_battery_hz = 15.0; // 66.67ms idle period
    Controller ctrl(cfg, true);
    ctrl.set_on_battery_override(1);
    ctrl.set_window_active(false);

    g_mock_drm_calls.store(0, std::memory_order_relaxed);
    std::atomic<bool> waiter_started{false};
    std::atomic<uint64_t> waiter_return_ns{0};
    std::atomic<int> waiter_ret{-1};

    std::thread waiter([&] {
        Controller::reset_thread_pacer_state();
        drmVBlank vbl{};
        vbl.request.type = DRM_VBLANK_RELATIVE;
        vbl.request.sequence = 1;
        waiter_started.store(true, std::memory_order_release);
        const int ret = ctrl.drm_wait_vblank(-1, &vbl, mock_drm_success_instant, 120.0);
        waiter_return_ns.store(monotonic_now_ns(), std::memory_order_release);
        waiter_ret.store(ret, std::memory_order_release);
    });

    while (!waiter_started.load(std::memory_order_acquire)) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    // Sleep 14ms so the thread is parked inside the ~62ms pre-ioctl futex wait (> 1 native 120Hz frame).
    std::this_thread::sleep_for(std::chrono::milliseconds(14));

    const uint64_t wake_trigger_ns = monotonic_now_ns();
    ctrl.set_window_active(true);
    ctrl.notify_input();

    waiter.join();

    if (waiter_ret.load() != 0) {
        return "real-DRM drm_wait_vblank returned non-zero";
    }

    const uint64_t ret_ns = waiter_return_ns.load();
    const double wakeup_ms = (ret_ns > wake_trigger_ns)
        ? static_cast<double>(ret_ns - wake_trigger_ns) / 1e6
        : 0.0;

    if (wakeup_ms >= 10.0) {
        char buf[256];
        std::snprintf(buf, sizeof(buf), "real-DRM input wakeup too slow: %.2fms (expected < 10ms)", wakeup_ms);
        return std::string(buf);
    }

    return {};
}

std::string
test_real_drm_active_passthrough_and_idle_pacing()
{
    Config cfg{};
    cfg.boost_ns = 1500 * kMs;
    cfg.idle_battery_hz = 30.0; // 33.33ms
    Controller ctrl(cfg, true);
    ctrl.set_on_battery_override(1);
    ctrl.set_window_active(true);
    ctrl.notify_input();

    Controller::reset_thread_pacer_state();
    g_mock_drm_calls.store(0, std::memory_order_relaxed);

    drmVBlank vbl{};
    vbl.request.type = DRM_VBLANK_RELATIVE;
    vbl.request.sequence = 1;

    // Active input: must pass straight through to real_fn with virtually zero added delay.
    const uint64_t t0 = monotonic_now_ns();
    const int r1 = ctrl.drm_wait_vblank(-1, &vbl, mock_drm_success_instant, 120.0);
    const uint64_t t1 = monotonic_now_ns();
    if (r1 != 0 || g_mock_drm_calls.load() != 1) {
        return "active passthrough did not call real_fn directly";
    }
    if ((t1 - t0) > 5 * kMs) {
        return "active passthrough added unexpected delay";
    }

    // Now force idle state (input timestamp 5s in the past) and verify ~29ms pre-ioctl sleep at 30Hz on 120Hz native.
    const uint64_t now = monotonic_now_ns();
    ctrl.notify_input(now > 5000 * kMs ? now - 5000 * kMs : 1);

    const uint64_t t2 = monotonic_now_ns();
    const int r2 = ctrl.drm_wait_vblank(-1, &vbl, mock_drm_success_instant, 120.0);
    const uint64_t t3 = monotonic_now_ns();
    if (r2 != 0 || g_mock_drm_calls.load() != 2) {
        return "idle real-DRM tick did not invoke real_fn";
    }
    const double elapsed_ms = static_cast<double>(t3 - t2) / 1e6;
    // Target is 33.33ms minus half of 8.33ms (~29.17ms). Allow wide CI scheduling tolerance [20ms, 55ms].
    if (elapsed_ms < 20.0 || elapsed_ms > 55.0) {
        char buf[256];
        std::snprintf(buf, sizeof(buf), "idle real-DRM pacing outside expected window: %.2fms", elapsed_ms);
        return std::string(buf);
    }

    return {};
}

struct TestCase {
    const char* name;
    std::function<std::string()> run;
};

} // namespace

int
main()
{
    const std::vector<TestCase> tests = {
        {"active_input_native_hz", test_active_input_native_hz},
        {"idle_ac_vs_battery", test_idle_ac_vs_battery},
        {"media_playing_stays_smooth", test_media_playing_stays_smooth},
        {"unfocused_window", test_unfocused_window},
        {"config_modes_and_overrides", test_config_modes_and_overrides},
        {"sysfs_battery_detection", test_sysfs_battery_detection},
        {"input_wakeup_latency_eperm", test_input_wakeup_latency_eperm},
        {"input_wakeup_latency_real_drm", test_input_wakeup_latency_real_drm},
        {"real_drm_active_passthrough_and_idle_pacing", test_real_drm_active_passthrough_and_idle_pacing},
    };

    int failed = 0;
    for (const auto& t : tests) {
        const std::string err = t.run();
        if (err.empty()) {
            std::printf("[PASS] %s\n", t.name);
        } else {
            std::printf("[FAIL] %s: %s\n", t.name, err.c_str());
            ++failed;
        }
    }

    std::printf("%zu passed, %d failed\n", tests.size() - static_cast<size_t>(failed), failed);
    return failed == 0 ? 0 : 1;
}
