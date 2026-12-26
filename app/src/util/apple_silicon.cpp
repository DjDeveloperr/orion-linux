#include "util/apple_silicon.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#if defined(__GLIBC__)
#include <malloc.h>
#endif

#if defined(__linux__)
#include <linux/sched.h>
#endif

namespace cirrus::apple_silicon {

namespace {

constexpr const char* kV4l2HardwareCodecRanks =
    "v4l2slh264dec:260,v4l2slh265dec:260,v4l2slvp9dec:260,v4l2slav1dec:260,"
    "v4l2h264dec:258,v4l2h265dec:258,v4l2vp9dec:258,v4l2av1dec:258,"
    "v4l2h264enc:260,v4l2h265enc:260";

bool
path_exists(const char* path) noexcept
{
    struct stat st{};
    return stat(path, &st) == 0;
}

bool
read_file_bytes(const char* path, std::string& out, size_t max_bytes = 4096) noexcept
{
    const int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return false;
    }
    out.clear();
    char buf[512];
    while (out.size() < max_bytes) {
        const size_t want = std::min(sizeof(buf), max_bytes - out.size());
        const ssize_t n = read(fd, buf, want);
        if (n <= 0) {
            break;
        }
        out.append(buf, static_cast<size_t>(n));
    }
    close(fd);
    return !out.empty();
}

bool
read_uint32_file(const std::string& path, uint32_t& out) noexcept
{
    std::string text;
    if (!read_file_bytes(path.c_str(), text, 64)) {
        return false;
    }
    char* end = nullptr;
    const unsigned long val = std::strtoul(text.c_str(), &end, 10);
    if (!end || end == text.c_str()) {
        return false;
    }
    out = static_cast<uint32_t>(val);
    return true;
}

bool
contains_icase(std::string_view hay, std::string_view needle) noexcept
{
    if (needle.empty() || hay.size() < needle.size()) {
        return false;
    }
    auto lower = [](char c) noexcept -> char {
        return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    };
    for (size_t i = 0; i + needle.size() <= hay.size(); ++i) {
        bool match = true;
        for (size_t j = 0; j < needle.size(); ++j) {
            if (lower(hay[i + j]) != lower(needle[j])) {
                match = false;
                break;
            }
        }
        if (match) {
            return true;
        }
    }
    return false;
}

struct SocDescriptor {
    const char* compat;
    Generation gen;
    const char* label;
};

constexpr SocDescriptor kKnownSocs[] = {
    // M1 family
    { "apple,t8103", Generation::M1, "M1" },
    { "apple,t6000", Generation::M1, "M1 Pro" },
    { "apple,t6001", Generation::M1, "M1 Max" },
    { "apple,t6002", Generation::M1, "M1 Ultra" },
    // M2 family
    { "apple,t8112", Generation::M2, "M2" },
    { "apple,t6020", Generation::M2, "M2 Pro" },
    { "apple,t6021", Generation::M2, "M2 Max" },
    { "apple,t6022", Generation::M2, "M2 Ultra" },
    // M3 family
    { "apple,t8122", Generation::M3, "M3" },
    { "apple,t6030", Generation::M3, "M3 Pro" },
    { "apple,t6031", Generation::M3, "M3 Max" },
    { "apple,t6034", Generation::M3, "M3 Max" },
    // M4 family
    { "apple,t8132", Generation::M4, "M4" },
    { "apple,t6040", Generation::M4, "M4 Pro" },
    { "apple,t6041", Generation::M4, "M4 Max" },
    // M5 family
    { "apple,t8142", Generation::M5, "M5" },
    { "apple,t6050", Generation::M5, "M5 Pro" },
    { "apple,t6051", Generation::M5, "M5 Max" },
};

void
probe_cpu_topology(Profile& out) noexcept
{
    const long online = sysconf(_SC_NPROCESSORS_ONLN);
    if (online > 0) {
        out.total_cpus = static_cast<uint32_t>(online);
    }

    DIR* dir = opendir("/sys/devices/system/cpu");
    if (!dir) {
        return;
    }

    std::vector<uint32_t> capacities;
    while (struct dirent* entry = readdir(dir)) {
        const std::string_view name(entry->d_name);
        if (name.size() < 4 || name.substr(0, 3) != "cpu") {
            continue;
        }
        bool digits = true;
        for (size_t i = 3; i < name.size(); ++i) {
            if (name[i] < '0' || name[i] > '9') {
                digits = false;
                break;
            }
        }
        if (!digits) {
            continue;
        }
        uint32_t cap = 0;
        const std::string cap_path =
            std::string("/sys/devices/system/cpu/") + entry->d_name + "/cpu_capacity";
        if (read_uint32_file(cap_path, cap) && cap > 0) {
            capacities.push_back(cap);
        }
    }
    closedir(dir);

    if (!capacities.empty()) {
        classify_cpu_capacities(capacities, out);
    }
}

void
probe_v4l2_media_engine(Profile& out) noexcept
{
    DIR* dir = opendir("/sys/class/video4linux");
    if (!dir) {
        return;
    }
    while (struct dirent* entry = readdir(dir)) {
        const std::string_view name(entry->d_name);
        if (name == "." || name == "..") {
            continue;
        }
        std::string dev_name;
        const std::string path =
            std::string("/sys/class/video4linux/") + entry->d_name + "/name";
        if (!read_file_bytes(path.c_str(), dev_name, 128)) {
            continue;
        }
        if (contains_icase(dev_name, "avd") ||
            (contains_icase(dev_name, "apple") && contains_icase(dev_name, "dec"))) {
            out.has_v4l2_avd = true;
        }
        if (contains_icase(dev_name, "ave") ||
            (contains_icase(dev_name, "apple") && contains_icase(dev_name, "enc"))) {
            out.has_v4l2_ave = true;
        }
    }
    closedir(dir);
}

void
setenv_int_if_unset(const char* name, int value) noexcept
{
    if (value <= 0) {
        return;
    }
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%d", value);
    setenv(name, buf, 0);
}

} // namespace

void
parse_compatible_blob(std::string_view blob, Profile& out) noexcept
{
    size_t pos = 0;
    while (pos < blob.size()) {
        size_t end = blob.find('\0', pos);
        if (end == std::string_view::npos) {
            end = blob.size();
        }
        const std::string_view token = blob.substr(pos, end - pos);
        pos = end + 1;
        if (token.empty()) {
            continue;
        }

        if (token.find("apple,") != std::string_view::npos) {
            out.is_apple_silicon = true;
            if (out.generation == Generation::None) {
                out.generation = Generation::GenericApple;
            }
            if (out.soc_compatible.empty()) {
                out.soc_compatible = std::string(token);
            }
        }

        for (const auto& soc : kKnownSocs) {
            if (token == soc.compat) {
                out.is_apple_silicon = true;
                out.generation = soc.gen;
                out.soc_compatible = soc.compat;
                out.chip_label = soc.label;
                return;
            }
        }
    }

    if (out.is_apple_silicon && out.chip_label.empty()) {
        out.chip_label = "Apple Silicon";
    }
}

void
classify_cpu_capacities(const std::vector<uint32_t>& capacities, Profile& out) noexcept
{
    if (capacities.empty()) {
        return;
    }

    uint32_t min_cap = capacities[0];
    uint32_t max_cap = capacities[0];
    for (uint32_t cap : capacities) {
        min_cap = std::min(min_cap, cap);
        max_cap = std::max(max_cap, cap);
    }

    if (out.total_cpus == 0) {
        out.total_cpus = static_cast<uint32_t>(capacities.size());
    }

    // Homogeneous CPUs (e.g. desktop x86_64 or uniform ARM64): no P/E split.
    if (max_cap == 0 || (max_cap - min_cap) * 100U < max_cap * 15U) {
        out.p_core_count = static_cast<uint32_t>(capacities.size());
        out.e_core_count = 0;
        out.e_core_max_capacity = 0;
        return;
    }

    // Asymmetric EAS cluster split: anything <= 75% of max capacity is an E-core.
    const uint32_t threshold = (max_cap * 3U) / 4U;
    uint32_t p_count = 0;
    uint32_t e_count = 0;
    uint32_t e_max = 0;
    for (uint32_t cap : capacities) {
        if (cap <= threshold) {
            ++e_count;
            e_max = std::max(e_max, cap);
        } else {
            ++p_count;
        }
    }

    out.p_core_count = p_count;
    out.e_core_count = e_count;
    out.e_core_max_capacity = e_max;
}

RuntimeTuningPlan
compute_tuning_plan(const Profile& profile) noexcept
{
    RuntimeTuningPlan plan{};

    // 1. Allocator: keep glibc arenas bounded on all multi-threaded GTK4 hosts,
    //    and align trim/mmap thresholds cleanly to 16 KiB pages on Apple Silicon Linux.
    plan.malloc_arena_max = 2;
    if (profile.is_16k_pages()) {
        plan.malloc_trim_threshold_bytes = 128 * 1024; // 8 x 16 KiB pages
        plan.malloc_mmap_threshold_bytes = 128 * 1024; // return large buffers via munmap()
    } else {
        plan.malloc_trim_threshold_bytes = 64 * 1024;
        plan.malloc_mmap_threshold_bytes = 0;
    }

    if (profile.is_apple_silicon) {
        // 2. Apple AGX TBDR GPU + Skia:
        //    Dynamic MSAA resolves in on-chip TBDR tile memory with minimal LPDDR5X bandwidth.
        //    512x512 RGBA8 tiles = 1 MiB = exact 64 x 16 KiB pages for Retina HiDPI.
        plan.enable_skia_dynamic_msaa = true;
        plan.skia_gpu_painting_threads = 2;
        const uint32_t cpu_paint_basis =
            profile.e_core_count > 0 ? profile.e_core_count : std::max<uint32_t>(2U, profile.total_cpus / 2U);
        plan.skia_cpu_painting_threads = static_cast<int>(std::clamp<uint32_t>(cpu_paint_basis, 2U, 4U));
        plan.layers_tile_size = "512x512";

        // 3. Apple Media Engine (V4L2 stateless/stateful HW decode/encode) + Playbin3:
        plan.enable_playbin3 = true;
        plan.gst_plugin_feature_rank = kV4l2HardwareCodecRanks;

        // 4. JavaScriptCore P-core/E-core compiler & GC thread budgeting + 16 KiB W^X sharing:
        const uint32_t p_basis =
            profile.p_core_count > 0 ? profile.p_core_count : std::max<uint32_t>(4U, profile.total_cpus / 2U);
        const int compiler_threads = static_cast<int>(std::clamp<uint32_t>(p_basis / 2U, 2U, 4U));
        plan.jsc_dfg_threads = compiler_threads;
        plan.jsc_ftl_threads = compiler_threads;
        plan.jsc_wasm_threads = compiler_threads;
        plan.jsc_gc_markers = compiler_threads;
        plan.jsc_wasm_fast_memory = true;
        plan.jsc_wasm_simd = true;
        plan.jsc_baseline_jit_code_sharing = true;

        // 5. Linux EAS uclamp ceiling to steer background maintenance threads to E-cores:
        if (profile.has_asymmetric_cores() && profile.e_core_max_capacity > 0) {
            plan.background_uclamp_max = std::clamp<uint32_t>(profile.e_core_max_capacity, 256U, 512U);
        } else {
            plan.background_uclamp_max = 384U;
        }
    }
#if defined(__aarch64__)
    else {
        // Generic non-Apple ARM64 Linux: still prioritize V4L2 HW decoders & Wasm SIMD/FastMem.
        plan.enable_playbin3 = true;
        plan.gst_plugin_feature_rank = kV4l2HardwareCodecRanks;
        plan.jsc_wasm_fast_memory = true;
        plan.jsc_wasm_simd = true;
        plan.jsc_baseline_jit_code_sharing = true;
        if (profile.has_asymmetric_cores() && profile.e_core_max_capacity > 0) {
            plan.background_uclamp_max = std::clamp<uint32_t>(profile.e_core_max_capacity, 256U, 512U);
        }
    }
#endif

    return plan;
}

std::string
format_summary(const Profile& profile)
{
    if (!profile.is_apple_silicon) {
        return {};
    }

    std::string s = "Apple Silicon Linux (";
    s += profile.chip_label.empty() ? "Apple Silicon" : profile.chip_label;
    if (!profile.soc_compatible.empty()) {
        s += ", ";
        s += profile.soc_compatible;
    }
    s += ")";

    char buf[64];
    std::snprintf(buf, sizeof(buf), " | %u KiB pages", profile.page_size_bytes / 1024U);
    s += buf;

    if (profile.has_asymmetric_cores()) {
        std::snprintf(buf, sizeof(buf), " | %uP+%uE cores", profile.p_core_count, profile.e_core_count);
        s += buf;
    } else if (profile.total_cpus > 0) {
        std::snprintf(buf, sizeof(buf), " | %u cores", profile.total_cpus);
        s += buf;
    }

    if (profile.total_ram_mb > 0) {
        std::snprintf(buf, sizeof(buf), " | %.0f GiB UMA", static_cast<double>(profile.total_ram_mb) / 1024.0);
        s += buf;
    }

    if (profile.has_apple_dcp) {
        s += " | DCP ProMotion/XDR";
    }
    if (profile.has_apple_agx) {
        s += " | AGX TBDR DMA-BUF";
    }
    if (profile.has_v4l2_avd) {
        s += " | AVD V4L2 HW decode";
    }
    return s;
}

std::string
format_compact_badge(const Profile& profile)
{
    if (!profile.is_apple_silicon) {
        return {};
    }
    std::string s = profile.chip_label.empty() ? "Apple Silicon" : ("Apple " + profile.chip_label);
    char buf[64];
    std::snprintf(buf, sizeof(buf), " · %uK pages", profile.page_size_bytes / 1024U);
    s += buf;
    if (profile.has_asymmetric_cores()) {
        std::snprintf(buf, sizeof(buf), " · %uP+%uE", profile.p_core_count, profile.e_core_count);
        s += buf;
    }
    s += " · UMA DMA-BUF";
    return s;
}

const Profile&
detect_profile() noexcept
{
    static const Profile s_profile = []() noexcept -> Profile {
        Profile p{};

        const long page_sz = sysconf(_SC_PAGESIZE);
        if (page_sz > 0) {
            p.page_size_bytes = static_cast<uint32_t>(page_sz);
        }

        const long phys_pages = sysconf(_SC_PHYS_PAGES);
        if (phys_pages > 0 && page_sz > 0) {
            p.total_ram_mb = (static_cast<uint64_t>(phys_pages) * static_cast<uint64_t>(page_sz)) / (1024ULL * 1024ULL);
        }

        std::string dt_compat;
        if (read_file_bytes("/proc/device-tree/compatible", dt_compat, 1024)) {
            parse_compatible_blob(dt_compat, p);
        }

        if (path_exists("/sys/bus/platform/drivers/apple-dcp")) {
            p.has_apple_dcp = true;
            p.is_apple_silicon = true;
            if (p.generation == Generation::None) {
                p.generation = Generation::GenericApple;
            }
            if (p.chip_label.empty()) {
                p.chip_label = "Apple Silicon";
            }
        }

        if (path_exists("/sys/bus/platform/drivers/asahi") ||
            path_exists("/sys/module/asahi") ||
            path_exists("/sys/module/apple_agx") ||
            path_exists("/sys/bus/platform/drivers/apple-agx")) {
            p.has_apple_agx = true;
            p.is_apple_silicon = true;
        } else if (p.is_apple_silicon) {
            // Every Apple Silicon Linux system uses AGX UMA graphics.
            p.has_apple_agx = true;
        }

        probe_cpu_topology(p);
        probe_v4l2_media_engine(p);

        return p;
    }();
    return s_profile;
}

void
apply_process_tuning(const Profile& profile) noexcept
{
    const RuntimeTuningPlan plan = compute_tuning_plan(profile);

    // 1. Allocator discipline (propagates MALLOC_ARENA_MAX to child WebKit processes too).
    setenv_int_if_unset("MALLOC_ARENA_MAX", plan.malloc_arena_max);
#if defined(__GLIBC__)
    if (plan.malloc_arena_max > 0) {
        mallopt(M_ARENA_MAX, plan.malloc_arena_max);
    }
    if (plan.malloc_trim_threshold_bytes > 0) {
        mallopt(M_TRIM_THRESHOLD, plan.malloc_trim_threshold_bytes);
    }
    if (plan.malloc_mmap_threshold_bytes > 0) {
        mallopt(M_MMAP_THRESHOLD, plan.malloc_mmap_threshold_bytes);
    }
#endif

    // 2. WebKit Skia / AGX TBDR GPU & Retina tile alignment (never override user env).
    if (plan.enable_skia_dynamic_msaa) {
        setenv("WEBKIT_SKIA_ENABLE_DYNAMIC_MSAA", "1", 0);
    }
    setenv_int_if_unset("WEBKIT_SKIA_GPU_PAINTING_THREADS", plan.skia_gpu_painting_threads);
    setenv_int_if_unset("WEBKIT_SKIA_CPU_PAINTING_THREADS", plan.skia_cpu_painting_threads);
    if (!plan.layers_tile_size.empty()) {
        setenv("WEBKIT_LAYERS_TILE_SIZE", plan.layers_tile_size.c_str(), 0);
    }

    // 3. GStreamer Media Engine (V4L2 stateless/stateful HW decode) + Playbin3.
    if (plan.enable_playbin3) {
        setenv("WEBKIT_GST_USE_PLAYBIN3", "1", 0);
    }
    if (!plan.gst_plugin_feature_rank.empty()) {
        setenv("GST_PLUGIN_FEATURE_RANK", plan.gst_plugin_feature_rank.c_str(), 0);
    }

    // 4. JavaScriptCore P-core/E-core compiler & GC thread budget + Wasm/NEON/16K code sharing.
    setenv_int_if_unset("JSC_numberOfDFGCompilerThreads", plan.jsc_dfg_threads);
    setenv_int_if_unset("JSC_numberOfFTLCompilerThreads", plan.jsc_ftl_threads);
    setenv_int_if_unset("JSC_numberOfWasmCompilerThreads", plan.jsc_wasm_threads);
    setenv_int_if_unset("JSC_numberOfGCMarkers", plan.jsc_gc_markers);
    if (plan.jsc_wasm_fast_memory) {
        setenv("JSC_useWasmFastMemory", "1", 0);
    }
    if (plan.jsc_wasm_simd) {
        setenv("JSC_useWasmSIMD", "1", 0);
        setenv("JSC_useWasmRelaxedSIMD", "1", 0);
    }
    if (plan.jsc_baseline_jit_code_sharing) {
        setenv("JSC_useBaselineJITCodeSharing", "1", 0);
    }
}

bool
apply_background_thread_qos(const Profile& profile) noexcept
{
#if defined(__linux__) && defined(SYS_sched_setattr) && defined(SYS_sched_getattr)
    const RuntimeTuningPlan plan = compute_tuning_plan(profile);
    if (plan.background_uclamp_max == 0) {
        return false;
    }

    // ABI-stable struct matching Linux kernel's struct sched_attr (v5.3+ uclamp fields).
    struct KernelSchedAttr {
        uint32_t size;
        uint32_t sched_policy;
        uint64_t sched_flags;
        int32_t sched_nice;
        uint32_t sched_priority;
        uint64_t sched_runtime;
        uint64_t sched_deadline;
        uint64_t sched_period;
        uint32_t sched_util_min;
        uint32_t sched_util_max;
    };

    constexpr uint64_t kSchedFlagKeepAll = 0x08ULL;
    constexpr uint64_t kSchedFlagUtilClampMax = 0x40ULL;

    KernelSchedAttr attr{};
    attr.size = sizeof(KernelSchedAttr);
    if (syscall(SYS_sched_getattr, 0, &attr, sizeof(attr), 0) != 0) {
        return false;
    }
    attr.size = sizeof(KernelSchedAttr);
    attr.sched_flags |= kSchedFlagKeepAll | kSchedFlagUtilClampMax;
    attr.sched_util_max = plan.background_uclamp_max;
    return syscall(SYS_sched_setattr, 0, &attr, 0) == 0;
#else
    (void)profile;
    return false;
#endif
}

} // namespace cirrus::apple_silicon
