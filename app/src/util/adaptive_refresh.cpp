#include "util/adaptive_refresh.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/futex.h>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>
#include <xf86drmMode.h>

namespace dew::adaptive_refresh {

namespace {

static_assert(sizeof(std::atomic<uint32_t>) == sizeof(uint32_t), "futex requires 32-bit atomic");
static_assert(alignof(std::atomic<uint32_t>) == alignof(uint32_t), "futex requires 4-byte aligned atomic");
static_assert(std::atomic<uint32_t>::is_always_lock_free, "wake_seq must be lock-free");

constexpr uint64_t kNsPerSec = 1'000'000'000ULL;
constexpr uint64_t kCrtcProbeIntervalNs = 60'000'000'000ULL;
constexpr uint64_t kMaxPhaseCarryNs = 500'000'000ULL;

struct ThreadPacerState {
    uint64_t last_return_ns = 0;
    uint64_t last_probe_ns = 0;
    double cached_native_hz = 0.0;
    bool real_drm_eperm = false;
};

thread_local ThreadPacerState g_thread_pacer{};

bool
read_small_file_trimmed(const std::string& path, char* buf, size_t cap) noexcept
{
    if (cap < 2) {
        return false;
    }
    const int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    const ssize_t n = read(fd, buf, cap - 1);
    close(fd);
    if (n <= 0) {
        return false;
    }
    size_t len = static_cast<size_t>(n);
    while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r' || buf[len - 1] == ' ' || buf[len - 1] == '\t')) {
        --len;
    }
    buf[len] = '\0';
    return len > 0;
}

bool
starts_with(std::string_view text, std::string_view prefix) noexcept
{
    return text.size() >= prefix.size() && text.substr(0, prefix.size()) == prefix;
}

bool
equals_ignore_case(std::string_view a, std::string_view b) noexcept
{
    if (a.size() != b.size()) {
        return false;
    }
    for (size_t i = 0; i < a.size(); ++i) {
        unsigned char ca = static_cast<unsigned char>(a[i]);
        unsigned char cb = static_cast<unsigned char>(b[i]);
        if (ca >= 'A' && ca <= 'Z') {
            ca = static_cast<unsigned char>(ca - 'A' + 'a');
        }
        if (cb >= 'A' && cb <= 'Z') {
            cb = static_cast<unsigned char>(cb - 'A' + 'a');
        }
        if (ca != cb) {
            return false;
        }
    }
    return true;
}

double
probe_crtc_hz(int fd, drmVBlankPtr vbl) noexcept
{
    if (fd < 0) {
        return 120.0;
    }
    double detected_hz = 0.0;
    drmModeRes* res = drmModeGetResources(fd);
    if (res) {
        uint32_t req_crtc = 0;
        if (vbl) {
            const uint32_t t = static_cast<uint32_t>(vbl->request.type);
            if (t & DRM_VBLANK_HIGH_CRTC_MASK) {
                req_crtc = (t & DRM_VBLANK_HIGH_CRTC_MASK) >> DRM_VBLANK_HIGH_CRTC_SHIFT;
            } else if (t & DRM_VBLANK_SECONDARY) {
                req_crtc = 1;
            }
        }
        auto extract_hz = [](drmModeCrtc* crtc) noexcept -> double {
            if (!crtc || !crtc->mode_valid) {
                return 0.0;
            }
            if (crtc->mode.clock > 0 && crtc->mode.htotal > 0 && crtc->mode.vtotal > 0) {
                return (static_cast<double>(crtc->mode.clock) * 1000.0) /
                    (static_cast<double>(crtc->mode.htotal) * static_cast<double>(crtc->mode.vtotal));
            }
            if (crtc->mode.vrefresh > 0) {
                return static_cast<double>(crtc->mode.vrefresh);
            }
            return 0.0;
        };
        if (static_cast<int>(req_crtc) < res->count_crtcs) {
            drmModeCrtc* crtc = drmModeGetCrtc(fd, res->crtcs[req_crtc]);
            detected_hz = extract_hz(crtc);
            if (crtc) {
                drmModeFreeCrtc(crtc);
            }
        }
        if (detected_hz <= 0.0) {
            for (int i = 0; i < res->count_crtcs; ++i) {
                drmModeCrtc* crtc = drmModeGetCrtc(fd, res->crtcs[i]);
                detected_hz = extract_hz(crtc);
                if (crtc) {
                    drmModeFreeCrtc(crtc);
                }
                if (detected_hz > 0.0) {
                    break;
                }
            }
        }
        drmModeFreeResources(res);
    }
    return (detected_hz >= 30.0 && detected_hz <= 1000.0) ? detected_hz : 120.0;
}

bool
is_eperm_result(int ret) noexcept
{
    return ret == -EPERM || (ret == -1 && errno == EPERM);
}

void
sleep_monotonic_abs(uint64_t deadline_ns) noexcept
{
    struct timespec target_ts{};
    target_ts.tv_sec = static_cast<time_t>(deadline_ns / kNsPerSec);
    target_ts.tv_nsec = static_cast<long>(deadline_ns % kNsPerSec);
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &target_ts, nullptr) == EINTR) {
    }
}

} // namespace

uint64_t
monotonic_now_ns() noexcept
{
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * kNsPerSec + static_cast<uint64_t>(ts.tv_nsec);
}

bool
is_apple_silicon_linux() noexcept
{
    struct stat st{};
    if (stat("/sys/bus/platform/drivers/apple-dcp", &st) == 0) {
        return true;
    }
    const int fd = open("/proc/device-tree/compatible", O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    char buf[512];
    const ssize_t n = read(fd, buf, sizeof(buf));
    close(fd);
    if (n <= 0) {
        return false;
    }
    return std::string_view(buf, static_cast<size_t>(n)).find("apple,") != std::string_view::npos;
}

bool
detect_on_battery_in_dir(const char* power_supply_dir) noexcept
{
    if (!power_supply_dir || !power_supply_dir[0]) {
        return false;
    }
    DIR* dir = opendir(power_supply_dir);
    if (!dir) {
        return false;
    }

    bool found_system_battery = false;
    bool any_battery_discharging = false;
    bool any_mains_online = false;

    while (struct dirent* entry = readdir(dir)) {
        const std::string_view name(entry->d_name);
        if (name == "." || name == "..") {
            continue;
        }
        // Skip peripheral HID / Logitech / Bluetooth batteries even if scope is missing.
        if (starts_with(name, "hid-") || starts_with(name, "hidpp_battery_")) {
            continue;
        }

        const std::string base = std::string(power_supply_dir) + "/" + entry->d_name;

        char buf[64];
        if (read_small_file_trimmed(base + "/scope", buf, sizeof(buf))) {
            if (equals_ignore_case(buf, "Device")) {
                continue;
            }
        }

        if (!read_small_file_trimmed(base + "/type", buf, sizeof(buf))) {
            continue;
        }

        if (equals_ignore_case(buf, "Battery")) {
            found_system_battery = true;
            if (read_small_file_trimmed(base + "/status", buf, sizeof(buf))) {
                if (equals_ignore_case(buf, "Discharging")) {
                    any_battery_discharging = true;
                }
            }
        } else if (equals_ignore_case(buf, "Mains") ||
                   equals_ignore_case(buf, "USB") ||
                   equals_ignore_case(buf, "USB_PD") ||
                   equals_ignore_case(buf, "USB_C") ||
                   equals_ignore_case(buf, "USB_DCP") ||
                   equals_ignore_case(buf, "USB_CDP")) {
            if (read_small_file_trimmed(base + "/online", buf, sizeof(buf))) {
                if (std::string_view(buf) == "1") {
                    any_mains_online = true;
                }
            }
        }
    }

    closedir(dir);
    return found_system_battery && any_battery_discharging && !any_mains_online;
}

Config
parse_config_strings(
    const char* mode_str,
    const char* idle_hz_str,
    const char* boost_ms_str) noexcept
{
    Config cfg{};

    if (mode_str && mode_str[0]) {
        const std::string_view m(mode_str);
        if (equals_ignore_case(m, "off") || m == "0" || equals_ignore_case(m, "false") || equals_ignore_case(m, "disabled")) {
            cfg.mode = Mode::Off;
        } else if (equals_ignore_case(m, "always") || equals_ignore_case(m, "force") || equals_ignore_case(m, "aggressive")) {
            cfg.mode = Mode::Always;
        } else {
            cfg.mode = Mode::Auto;
        }
    }

    if (idle_hz_str && idle_hz_str[0]) {
        char* end = nullptr;
        const double val = std::strtod(idle_hz_str, &end);
        if (end && end != idle_hz_str && std::isfinite(val) && val >= 10.0 && val <= 1000.0) {
            cfg.idle_hz_override = val;
        }
    }

    if (boost_ms_str && boost_ms_str[0]) {
        char* end = nullptr;
        const long long val = std::strtoll(boost_ms_str, &end, 10);
        if (end && end != boost_ms_str && val >= 50 && val <= 60'000) {
            cfg.boost_ns = static_cast<uint64_t>(val) * 1'000'000ULL;
        }
    }

    return cfg;
}

Config
load_config_from_env() noexcept
{
    auto env_or = [](const char* primary, const char* fallback) noexcept -> const char* {
        if (const char* v = std::getenv(primary); v && v[0]) {
            return v;
        }
        return std::getenv(fallback);
    };
    return parse_config_strings(
        env_or("CIRRUS_VRR_MODE", "DEW_VRR_MODE"),
        env_or("CIRRUS_IDLE_HZ", "DEW_IDLE_HZ"),
        env_or("CIRRUS_BOOST_MS", "DEW_BOOST_MS"));
}

double
compute_target_hz(const StateSnapshot& state, const Config& config) noexcept
{
    const double native_hz = (std::isfinite(state.native_hz) && state.native_hz >= 10.0 && state.native_hz <= 1000.0)
        ? state.native_hz
        : 120.0;

    if (config.mode == Mode::Off) {
        return native_hz;
    }

    const bool aggressive = state.on_battery || state.low_power_mode || config.mode == Mode::Always;
    double target_hz = native_hz;

    if (!state.window_active) {
        if (state.media_playing) {
            target_hz = aggressive ? config.unfocused_media_battery_hz : config.unfocused_media_ac_hz;
        } else {
            target_hz = aggressive ? config.unfocused_battery_hz : config.unfocused_ac_hz;
        }
    } else if (state.gesture_active || state.since_last_input_ns < config.boost_ns) {
        // Active interaction boost window: full native hardware refresh rate (120Hz/240Hz).
        return native_hz;
    } else if (state.media_playing) {
        // Never chop active video/media below 60Hz (clamped to native on <60Hz panels).
        target_hz = config.active_media_min_hz;
    } else if (config.idle_hz_override > 0.0) {
        target_hz = config.idle_hz_override;
    } else if (aggressive) {
        target_hz = config.idle_battery_hz;
    } else if (state.is_apple_silicon) {
        target_hz = config.idle_apple_silicon_ac_hz;
    } else {
        target_hz = config.idle_ac_hz;
    }

    target_hz = std::clamp(target_hz, 10.0, native_hz);
    return target_hz;
}

Controller::Controller(Config config, bool apple_silicon) noexcept
{
    set_config(config);
    is_apple_silicon_.store(apple_silicon, std::memory_order_relaxed);
    // Start in an active input boost window so cold-start rendering runs at native Hz.
    last_input_ns_.store(monotonic_now_ns(), std::memory_order_release);
}

void
Controller::set_config(const Config& config) noexcept
{
    mode_.store(static_cast<int>(config.mode), std::memory_order_relaxed);
    boost_ns_.store(config.boost_ns, std::memory_order_relaxed);
    idle_hz_override_.store(config.idle_hz_override, std::memory_order_relaxed);
    active_media_min_hz_.store(config.active_media_min_hz, std::memory_order_relaxed);
    idle_ac_hz_.store(config.idle_ac_hz, std::memory_order_relaxed);
    idle_apple_silicon_ac_hz_.store(config.idle_apple_silicon_ac_hz, std::memory_order_relaxed);
    idle_battery_hz_.store(config.idle_battery_hz, std::memory_order_relaxed);
    unfocused_ac_hz_.store(config.unfocused_ac_hz, std::memory_order_relaxed);
    unfocused_battery_hz_.store(config.unfocused_battery_hz, std::memory_order_relaxed);
    unfocused_media_ac_hz_.store(config.unfocused_media_ac_hz, std::memory_order_relaxed);
    unfocused_media_battery_hz_.store(config.unfocused_media_battery_hz, std::memory_order_relaxed);
    wake_waiters();
}

Config
Controller::config() const noexcept
{
    Config cfg{};
    cfg.mode = static_cast<Mode>(mode_.load(std::memory_order_relaxed));
    cfg.boost_ns = boost_ns_.load(std::memory_order_relaxed);
    cfg.idle_hz_override = idle_hz_override_.load(std::memory_order_relaxed);
    cfg.active_media_min_hz = active_media_min_hz_.load(std::memory_order_relaxed);
    cfg.idle_ac_hz = idle_ac_hz_.load(std::memory_order_relaxed);
    cfg.idle_apple_silicon_ac_hz = idle_apple_silicon_ac_hz_.load(std::memory_order_relaxed);
    cfg.idle_battery_hz = idle_battery_hz_.load(std::memory_order_relaxed);
    cfg.unfocused_ac_hz = unfocused_ac_hz_.load(std::memory_order_relaxed);
    cfg.unfocused_battery_hz = unfocused_battery_hz_.load(std::memory_order_relaxed);
    cfg.unfocused_media_ac_hz = unfocused_media_ac_hz_.load(std::memory_order_relaxed);
    cfg.unfocused_media_battery_hz = unfocused_media_battery_hz_.load(std::memory_order_relaxed);
    return cfg;
}

void
Controller::wake_waiters() noexcept
{
    // seq_cst store-load barrier paired with wait_until_or_wakeup() guarantees
    // zero lost wakeups on both x86-64 and ARM64 (Apple Silicon).
    wake_seq_.fetch_add(1, std::memory_order_seq_cst);
    if (sleeping_waiters_.load(std::memory_order_seq_cst) > 0) {
        syscall(
            SYS_futex,
            reinterpret_cast<uint32_t*>(&wake_seq_),
            FUTEX_WAKE_PRIVATE,
            INT_MAX,
            nullptr,
            nullptr,
            0);
    }
}

void
Controller::notify_input(uint64_t now_ns) noexcept
{
    const uint64_t ts = (now_ns != 0) ? now_ns : monotonic_now_ns();
    last_input_ns_.store(ts, std::memory_order_release);
    wake_waiters();
}

void
Controller::set_gesture_active(bool active) noexcept
{
    const bool prev = gesture_active_.exchange(active, std::memory_order_acq_rel);
    if (active) {
        last_input_ns_.store(monotonic_now_ns(), std::memory_order_release);
    }
    if (active || prev != active) {
        wake_waiters();
    }
}

void
Controller::set_window_active(bool active) noexcept
{
    const bool prev = window_active_.exchange(active, std::memory_order_acq_rel);
    if (active && !prev) {
        last_input_ns_.store(monotonic_now_ns(), std::memory_order_release);
        wake_waiters();
    } else if (prev != active) {
        wake_waiters();
    }
}

void
Controller::set_media_playing(bool playing) noexcept
{
    const bool prev = media_playing_.exchange(playing, std::memory_order_acq_rel);
    if (prev != playing) {
        wake_waiters();
    }
}

void
Controller::set_low_power_mode(bool enabled) noexcept
{
    const bool prev = low_power_mode_.exchange(enabled, std::memory_order_acq_rel);
    if (prev != enabled) {
        wake_waiters();
    }
}

void
Controller::set_is_apple_silicon(bool apple_silicon) noexcept
{
    is_apple_silicon_.store(apple_silicon, std::memory_order_relaxed);
}

void
Controller::set_on_battery_override(int override_val) noexcept
{
    battery_override_.store(override_val, std::memory_order_release);
    wake_waiters();
}

bool
Controller::is_on_battery(uint64_t now_ns) noexcept
{
    const int ov = battery_override_.load(std::memory_order_acquire);
    if (ov >= 0) {
        return ov != 0;
    }

    const uint64_t last_probe = last_battery_probe_ns_.load(std::memory_order_acquire);
    if (last_probe == 0 || now_ns > last_probe + kBatteryPollIntervalNs) {
        uint64_t expected = last_probe;
        if (last_battery_probe_ns_.compare_exchange_strong(
                expected, now_ns, std::memory_order_acq_rel, std::memory_order_relaxed)) {
            const bool on_bat = detect_on_battery_in_dir("/sys/class/power_supply");
            cached_on_battery_.store(on_bat, std::memory_order_release);
            return on_bat;
        }
    }
    return cached_on_battery_.load(std::memory_order_acquire);
}

StateSnapshot
Controller::snapshot(double native_hz, uint64_t now_ns) noexcept
{
    StateSnapshot s{};
    s.native_hz = native_hz;
    const uint64_t last_in = last_input_ns_.load(std::memory_order_acquire);
    s.since_last_input_ns = (now_ns >= last_in) ? (now_ns - last_in) : 0ULL;
    s.gesture_active = gesture_active_.load(std::memory_order_acquire);
    s.window_active = window_active_.load(std::memory_order_acquire);
    s.media_playing = media_playing_.load(std::memory_order_acquire);
    s.low_power_mode = low_power_mode_.load(std::memory_order_acquire);
    s.is_apple_silicon = is_apple_silicon_.load(std::memory_order_relaxed);
    s.on_battery = is_on_battery(now_ns);
    return s;
}

double
Controller::current_target_hz(double native_hz, uint64_t now_ns) noexcept
{
    const uint64_t ts = (now_ns != 0) ? now_ns : monotonic_now_ns();
    return compute_target_hz(snapshot(native_hz, ts), config());
}

uint32_t
Controller::wake_sequence() const noexcept
{
    return wake_seq_.load(std::memory_order_acquire);
}

bool
Controller::wait_until_or_wakeup(uint64_t deadline_ns, uint32_t observed_wake_seq) noexcept
{
    uint64_t now_ns = monotonic_now_ns();
    if (now_ns >= deadline_ns) {
        return false;
    }

    sleeping_waiters_.fetch_add(1, std::memory_order_seq_cst);
    bool woken_early = false;

    while (true) {
        if (wake_seq_.load(std::memory_order_seq_cst) != observed_wake_seq) {
            woken_early = true;
            break;
        }
        now_ns = monotonic_now_ns();
        if (now_ns >= deadline_ns) {
            break;
        }

        struct timespec target_ts{};
        target_ts.tv_sec = static_cast<time_t>(deadline_ns / kNsPerSec);
        target_ts.tv_nsec = static_cast<long>(deadline_ns % kNsPerSec);

        const long rc = syscall(
            SYS_futex,
            reinterpret_cast<uint32_t*>(&wake_seq_),
            FUTEX_WAIT_BITSET_PRIVATE,
            observed_wake_seq,
            &target_ts,
            nullptr,
            static_cast<uint32_t>(FUTEX_BITSET_MATCH_ANY));

        if (rc == 0) {
            if (wake_seq_.load(std::memory_order_acquire) != observed_wake_seq) {
                woken_early = true;
                break;
            }
            // Spurious wake: re-check deadline.
        } else {
            const int err = errno;
            if (err == EAGAIN) {
                woken_early = true;
                break;
            }
            if (err == ETIMEDOUT) {
                break;
            }
            if (err == EINTR) {
                continue;
            }
            break;
        }
    }

    sleeping_waiters_.fetch_sub(1, std::memory_order_release);
    return woken_early;
}

void
Controller::reset_thread_pacer_state() noexcept
{
    g_thread_pacer = ThreadPacerState{};
}

int
Controller::drm_wait_vblank(
    int fd,
    drmVBlankPtr vbl,
    DrmWaitVBlankFn real_fn,
    double forced_native_hz) noexcept
{
    if (!vbl) {
        return real_fn ? real_fn(fd, vbl) : -EINVAL;
    }

    const uint32_t req_type = static_cast<uint32_t>(vbl->request.type);
    const uint32_t seq = vbl->request.sequence;

    // Probe calls (sequence == 0) or non-standard event/absolute requests bypass throttling.
    if (seq == 0 || (req_type & DRM_VBLANK_EVENT) != 0 || (req_type & DRM_VBLANK_RELATIVE) == 0) {
        const int ret = real_fn ? real_fn(fd, vbl) : -EPERM;
        if (ret == 0) {
            return 0;
        }
        if (seq == 0 && is_eperm_result(ret)) {
            g_thread_pacer.real_drm_eperm = true;
            return 0;
        }
        return ret;
    }

    ThreadPacerState& state = g_thread_pacer;
    uint64_t now_ns = monotonic_now_ns();

    if (forced_native_hz > 0.0) {
        state.cached_native_hz = std::clamp(forced_native_hz, 10.0, 1000.0);
        state.last_probe_ns = now_ns;
    } else if (state.cached_native_hz <= 0.0 || now_ns - state.last_probe_ns > kCrtcProbeIntervalNs) {
        state.cached_native_hz = probe_crtc_hz(fd, vbl);
        state.last_probe_ns = now_ns;
    }

    const double native_hz = state.cached_native_hz;
    const uint64_t native_period_ns =
        std::max<uint64_t>(1'000'000ULL, static_cast<uint64_t>(std::llround(1e9 / native_hz)));

    // Anchor this frame interval to the previous tick unless we have been stopped/stalled.
    const uint64_t base_ns =
        (state.last_return_ns > 0 && now_ns >= state.last_return_ns && now_ns - state.last_return_ns <= kMaxPhaseCarryNs)
            ? state.last_return_ns
            : now_ns;

    bool woke_from_idle = false;

    while (true) {
        const uint32_t observed_seq = wake_sequence();
        now_ns = monotonic_now_ns();

        const double target_hz = current_target_hz(native_hz, now_ns);
        const bool is_throttled = (target_hz + 0.5 < native_hz);
        const uint64_t target_period_ns =
            std::max<uint64_t>(native_period_ns, static_cast<uint64_t>(std::llround(1e9 / target_hz))) *
            static_cast<uint64_t>(seq);
        const uint64_t deadline_ns = base_ns + target_period_ns;

        if (!state.real_drm_eperm) {
            if (!is_throttled) {
                // If we were sleeping in an idle/unfocused wait and user input woke us up after
                // at least one native frame has already elapsed, return immediately (<1ms latency)
                // so WebKit commits right away and triggers a VRR ramp-up without stalling on a
                // parked low-Hz scanout.
                if (woke_from_idle && now_ns >= base_ns + native_period_ns * static_cast<uint64_t>(seq)) {
                    state.last_return_ns = now_ns;
                    return 0;
                }

                const int ret = real_fn ? real_fn(fd, vbl) : -EPERM;
                if (ret == 0) {
                    state.last_return_ns = monotonic_now_ns();
                    return 0;
                }
                if (is_eperm_result(ret)) {
                    state.real_drm_eperm = true;
                    continue;
                }
                return ret;
            }

            // Throttled path on real DRM (AMD/Intel/Asahi DCP ProMotion VRR):
            // Sleep interruptibly until half a native vblank before the target deadline, then
            // call real_fn to snap phase-locked onto the next hardware vblank.
            const uint64_t lead_ns = native_period_ns / 2;
            const uint64_t sleep_until_ns = (deadline_ns > lead_ns) ? (deadline_ns - lead_ns) : deadline_ns;

            if (now_ns < sleep_until_ns) {
                if (wait_until_or_wakeup(sleep_until_ns, observed_seq)) {
                    woke_from_idle = true;
                    continue;
                }
            }

            const int ret = real_fn ? real_fn(fd, vbl) : -EPERM;
            if (ret == 0) {
                state.last_return_ns = monotonic_now_ns();
                return 0;
            }
            if (is_eperm_result(ret)) {
                state.real_drm_eperm = true;
                continue;
            }
            return ret;
        }

        // Software CRTC pacing path (NVIDIA non-DRM-master EPERM fallback):
        if (now_ns >= deadline_ns) {
            if (!woke_from_idle && now_ns - deadline_ns < target_period_ns) {
                state.last_return_ns = deadline_ns;
            } else {
                state.last_return_ns = now_ns;
            }
            return 0;
        }

        if (!is_throttled) {
            // Already at full native refresh rate: sleep directly with zero futex overhead.
            sleep_monotonic_abs(deadline_ns);
            state.last_return_ns = deadline_ns;
            return 0;
        }

        if (wait_until_or_wakeup(deadline_ns, observed_seq)) {
            woke_from_idle = true;
            continue;
        }

        state.last_return_ns = deadline_ns;
        return 0;
    }
}

Controller&
global_controller() noexcept
{
    static Controller instance(load_config_from_env(), is_apple_silicon_linux());
    return instance;
}

void
notify_input() noexcept
{
    global_controller().notify_input();
}

void
set_gesture_active(bool active) noexcept
{
    global_controller().set_gesture_active(active);
}

void
set_window_active(bool active) noexcept
{
    global_controller().set_window_active(active);
}

void
set_media_playing(bool playing) noexcept
{
    global_controller().set_media_playing(playing);
}

void
set_low_power_mode(bool enabled) noexcept
{
    global_controller().set_low_power_mode(enabled);
}

int
drm_wait_vblank(int fd, drmVBlankPtr vbl, Controller::DrmWaitVBlankFn real_fn) noexcept
{
    return global_controller().drm_wait_vblank(fd, vbl, real_fn);
}

} // namespace dew::adaptive_refresh
