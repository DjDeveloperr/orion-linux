#pragma once

#include <atomic>
#include <cstdint>
#include <xf86drm.h>

namespace dew::adaptive_refresh {

enum class Mode {
    Auto,
    Always,
    Off,
};

struct Config {
    Mode mode = Mode::Auto;
    uint64_t boost_ns = 1'500'000'000ULL;
    double idle_hz_override = 0.0;
    double active_media_min_hz = 60.0;
    double idle_ac_hz = 60.0;
    double idle_apple_silicon_ac_hz = 48.0;
    double idle_battery_hz = 30.0;
    double unfocused_ac_hz = 20.0;
    double unfocused_battery_hz = 15.0;
    double unfocused_media_ac_hz = 60.0;
    double unfocused_media_battery_hz = 30.0;
};

struct StateSnapshot {
    double native_hz = 120.0;
    uint64_t since_last_input_ns = 0;
    bool gesture_active = false;
    bool window_active = true;
    bool media_playing = false;
    bool on_battery = false;
    bool low_power_mode = false;
    bool is_apple_silicon = false;
};

uint64_t monotonic_now_ns() noexcept;
bool is_apple_silicon_linux() noexcept;

// Inspects a Linux /sys/class/power_supply-compatible directory and returns true
// only when a system battery (not a Bluetooth/HID Device peripheral) is discharging
// and no mains AC supply is online.
bool detect_on_battery_in_dir(const char* power_supply_dir) noexcept;

Config parse_config_strings(
    const char* mode_str,
    const char* idle_hz_str,
    const char* boost_ms_str) noexcept;

Config load_config_from_env() noexcept;

// Pure state-machine calculation of target refresh rate in Hz (always <= native_hz).
double compute_target_hz(const StateSnapshot& state, const Config& config) noexcept;

class Controller {
public:
    using DrmWaitVBlankFn = int (*)(int, drmVBlankPtr);

    explicit Controller(Config config = Config{}, bool apple_silicon = false) noexcept;

    void set_config(const Config& config) noexcept;
    Config config() const noexcept;

    void notify_input(uint64_t now_ns = 0) noexcept;
    void set_gesture_active(bool active) noexcept;
    void set_window_active(bool active) noexcept;
    void set_media_playing(bool playing) noexcept;
    void set_low_power_mode(bool enabled) noexcept;
    void set_is_apple_silicon(bool apple_silicon) noexcept;

    // -1 = auto sysfs detection (cached 30s), 0 = force AC, 1 = force battery.
    void set_on_battery_override(int override_val) noexcept;

    bool is_on_battery(uint64_t now_ns) noexcept;
    StateSnapshot snapshot(double native_hz, uint64_t now_ns) noexcept;
    double current_target_hz(double native_hz, uint64_t now_ns = 0) noexcept;

    uint32_t wake_sequence() const noexcept;
    void wake_waiters() noexcept;

    // Interruptible sleep until CLOCK_MONOTONIC deadline_ns, returning true if woken
    // early due to wake_sequence() advancing beyond observed_wake_seq.
    bool wait_until_or_wakeup(uint64_t deadline_ns, uint32_t observed_wake_seq) noexcept;

    // Adaptive VRR vblank wait. When forced_native_hz > 0.0, skips libdrm CRTC probing
    // (used by unit tests).
    int drm_wait_vblank(
        int fd,
        drmVBlankPtr vbl,
        DrmWaitVBlankFn real_fn,
        double forced_native_hz = 0.0) noexcept;

    static void reset_thread_pacer_state() noexcept;

private:
    static constexpr uint64_t kBatteryPollIntervalNs = 30'000'000'000ULL;

    // Atomically stored config fields for lock-free reads from the VBlankMonitor thread.
    std::atomic<int> mode_{static_cast<int>(Mode::Auto)};
    std::atomic<uint64_t> boost_ns_{1'500'000'000ULL};
    std::atomic<double> idle_hz_override_{0.0};
    std::atomic<double> active_media_min_hz_{60.0};
    std::atomic<double> idle_ac_hz_{60.0};
    std::atomic<double> idle_apple_silicon_ac_hz_{48.0};
    std::atomic<double> idle_battery_hz_{30.0};
    std::atomic<double> unfocused_ac_hz_{20.0};
    std::atomic<double> unfocused_battery_hz_{15.0};
    std::atomic<double> unfocused_media_ac_hz_{60.0};
    std::atomic<double> unfocused_media_battery_hz_{30.0};

    std::atomic<uint64_t> last_input_ns_{0};
    std::atomic<bool> gesture_active_{false};
    std::atomic<bool> window_active_{true};
    std::atomic<bool> media_playing_{false};
    std::atomic<bool> low_power_mode_{false};
    std::atomic<bool> is_apple_silicon_{false};

    std::atomic<int> battery_override_{-1};
    std::atomic<uint64_t> last_battery_probe_ns_{0};
    std::atomic<bool> cached_on_battery_{false};

    alignas(4) std::atomic<uint32_t> wake_seq_{0};
    std::atomic<uint32_t> sleeping_waiters_{0};
};

Controller& global_controller() noexcept;

void notify_input() noexcept;
void set_gesture_active(bool active) noexcept;
void set_window_active(bool active) noexcept;
void set_media_playing(bool playing) noexcept;
void set_low_power_mode(bool enabled) noexcept;
int drm_wait_vblank(int fd, drmVBlankPtr vbl, Controller::DrmWaitVBlankFn real_fn) noexcept;

} // namespace dew::adaptive_refresh
