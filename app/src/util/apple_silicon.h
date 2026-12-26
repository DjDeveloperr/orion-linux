#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace cirrus::apple_silicon {

enum class Generation {
    None = 0,
    GenericApple,
    M1,
    M2,
    M3,
    M4,
    M5,
};

struct Profile {
    bool is_apple_silicon = false;
    Generation generation = Generation::None;
    std::string soc_compatible;   // e.g. "apple,t6050"
    std::string chip_label;       // e.g. "M5 Pro"

    bool has_apple_dcp = false;   // Apple Display Coprocessor (ProMotion VRR / XDR / overlays)
    bool has_apple_agx = false;   // Apple AGX TBDR GPU (Asahi / Borealis)
    bool has_v4l2_avd = false;    // Apple Video Decoder (V4L2 stateless HW decode)
    bool has_v4l2_ave = false;    // Apple Video Encoder

    uint32_t page_size_bytes = 4096;
    uint64_t total_ram_mb = 0;

    uint32_t total_cpus = 0;
    uint32_t p_core_count = 0;
    uint32_t e_core_count = 0;
    uint32_t e_core_max_capacity = 0; // Linux EAS capacity scale [0..1024]

    bool is_16k_pages() const noexcept { return page_size_bytes >= 16384U; }
    bool has_asymmetric_cores() const noexcept { return p_core_count > 0 && e_core_count > 0; }
};

struct RuntimeTuningPlan {
    // Allocator
    int malloc_arena_max = 2;
    int malloc_trim_threshold_bytes = 64 * 1024;
    int malloc_mmap_threshold_bytes = 0; // 0 = keep glibc default

    // WebKit / Skia / AGX TBDR
    bool enable_skia_dynamic_msaa = false;
    int skia_gpu_painting_threads = 0; // 0 = leave default
    int skia_cpu_painting_threads = 0;
    std::string layers_tile_size;      // e.g. "512x512"

    // GStreamer / Media Engine
    bool enable_playbin3 = false;
    std::string gst_plugin_feature_rank;

    // JavaScriptCore P-core/E-core & 16K W^X budgeting
    int jsc_dfg_threads = 0;
    int jsc_ftl_threads = 0;
    int jsc_wasm_threads = 0;
    int jsc_gc_markers = 0;
    bool jsc_wasm_fast_memory = false;
    bool jsc_wasm_simd = false;
    bool jsc_baseline_jit_code_sharing = false;

    // Linux EAS uclamp ceiling for background housekeeping threads (0 = don't clamp)
    uint32_t background_uclamp_max = 0;
};

// Pure-function parsers (directly unit-testable on any architecture).
void parse_compatible_blob(std::string_view nul_separated_blob, Profile& out) noexcept;
void classify_cpu_capacities(const std::vector<uint32_t>& capacities, Profile& out) noexcept;
RuntimeTuningPlan compute_tuning_plan(const Profile& profile) noexcept;
std::string format_summary(const Profile& profile);
std::string format_compact_badge(const Profile& profile);

// Cached runtime hardware profile for the current Linux host.
const Profile& detect_profile() noexcept;

// Applies allocator + env-level WebKit/JSC/GStreamer/AGX tuning early in main()
// (uses setenv(..., overwrite=0) so user/benchmark overrides always win).
void apply_process_tuning(const Profile& profile) noexcept;

// Hints the Linux Energy-Aware Scheduler (uclamp_max) to prefer Apple Silicon E-cores
// for the calling background thread without hard-pinning affinity. Safe no-op elsewhere.
bool apply_background_thread_qos(const Profile& profile) noexcept;

} // namespace cirrus::apple_silicon
