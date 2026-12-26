#include "util/apple_silicon.h"

#include <cassert>
#include <cstdio>
#include <string>
#include <vector>

namespace {

void
test_parse_compatible_socs()
{
    using namespace cirrus::apple_silicon;

    {
        // M5 Pro (J714s / t6050) NUL-separated device-tree compatible blob
        const std::string blob = std::string("apple,j714s\0apple,t6050\0apple,arm-platform\0", 43);
        Profile p{};
        parse_compatible_blob(blob, p);
        assert(p.is_apple_silicon);
        assert(p.generation == Generation::M5);
        assert(p.soc_compatible == "apple,t6050");
        assert(p.chip_label == "M5 Pro");
    }

    {
        // M1 Max (t6001)
        const std::string blob = std::string("apple,j316c\0apple,t6001\0", 24);
        Profile p{};
        parse_compatible_blob(blob, p);
        assert(p.is_apple_silicon);
        assert(p.generation == Generation::M1);
        assert(p.chip_label == "M1 Max");
    }

    {
        // Non-Apple ARM64 board
        const std::string blob = std::string("qcom,sc8280xp\0arm,armv8\0", 24);
        Profile p{};
        parse_compatible_blob(blob, p);
        assert(!p.is_apple_silicon);
        assert(p.generation == Generation::None);
    }
}

void
test_classify_asymmetric_cores()
{
    using namespace cirrus::apple_silicon;

    // 10 P-cores (1024) + 4 E-cores (364) like M5 Pro / M4 Pro
    {
        std::vector<uint32_t> caps = {
            364, 364, 364, 364,
            1024, 1024, 1024, 1024, 1024, 1024, 1024, 1024, 1024, 1024
        };
        Profile p{};
        classify_cpu_capacities(caps, p);
        assert(p.has_asymmetric_cores());
        assert(p.p_core_count == 10);
        assert(p.e_core_count == 4);
        assert(p.e_core_max_capacity == 364);
    }

    // Homogeneous x86_64 or server ARM64
    {
        std::vector<uint32_t> caps = { 1024, 1024, 1024, 1024, 1024, 1024, 1024, 1024 };
        Profile p{};
        classify_cpu_capacities(caps, p);
        assert(!p.has_asymmetric_cores());
        assert(p.p_core_count == 8);
        assert(p.e_core_count == 0);
        assert(p.e_core_max_capacity == 0);
    }
}

void
test_tuning_plan_apple_silicon()
{
    using namespace cirrus::apple_silicon;

    Profile p{};
    p.is_apple_silicon = true;
    p.generation = Generation::M5;
    p.soc_compatible = "apple,t6050";
    p.chip_label = "M5 Pro";
    p.has_apple_dcp = true;
    p.has_apple_agx = true;
    p.has_v4l2_avd = true;
    p.page_size_bytes = 16384;
    p.total_ram_mb = 24576;
    p.total_cpus = 14;
    p.p_core_count = 10;
    p.e_core_count = 4;
    p.e_core_max_capacity = 364;

    const RuntimeTuningPlan plan = compute_tuning_plan(p);
    assert(plan.malloc_arena_max == 2);
    assert(plan.malloc_trim_threshold_bytes == 128 * 1024);
    assert(plan.malloc_mmap_threshold_bytes == 128 * 1024);
    assert(plan.enable_skia_dynamic_msaa);
    assert(plan.skia_gpu_painting_threads == 2);
    assert(plan.skia_cpu_painting_threads == 4);
    assert(plan.layers_tile_size == "512x512");
    assert(plan.enable_playbin3);
    assert(plan.gst_plugin_feature_rank.find("v4l2slh265dec:260") != std::string::npos);
    assert(plan.gst_plugin_feature_rank.find("v4l2slav1dec:260") != std::string::npos);
    assert(plan.jsc_dfg_threads == 4);
    assert(plan.jsc_ftl_threads == 4);
    assert(plan.jsc_wasm_threads == 4);
    assert(plan.jsc_gc_markers == 4);
    assert(plan.jsc_wasm_fast_memory);
    assert(plan.jsc_wasm_simd);
    assert(plan.jsc_baseline_jit_code_sharing);
    assert(plan.background_uclamp_max == 364);

    const std::string summary = format_summary(p);
    assert(summary.find("M5 Pro") != std::string::npos);
    assert(summary.find("16 KiB pages") != std::string::npos);
    assert(summary.find("10P+4E cores") != std::string::npos);
    assert(summary.find("AVD V4L2 HW decode") != std::string::npos);

    const std::string badge = format_compact_badge(p);
    assert(badge.find("Apple M5 Pro") != std::string::npos);
    assert(badge.find("16K pages") != std::string::npos);
}

void
test_tuning_plan_x86_default()
{
    using namespace cirrus::apple_silicon;

    Profile p{};
    p.is_apple_silicon = false;
    p.page_size_bytes = 4096;
    p.total_cpus = 16;
    p.p_core_count = 16;

    const RuntimeTuningPlan plan = compute_tuning_plan(p);
    assert(plan.malloc_arena_max == 2);
    assert(plan.malloc_trim_threshold_bytes == 64 * 1024);
    assert(plan.malloc_mmap_threshold_bytes == 0);
    assert(!plan.enable_skia_dynamic_msaa);
    assert(plan.background_uclamp_max == 0);
    assert(format_summary(p).empty());
    assert(format_compact_badge(p).empty());
}

} // namespace

int
main()
{
    test_parse_compatible_socs();
    test_classify_asymmetric_cores();
    test_tuning_plan_apple_silicon();
    test_tuning_plan_x86_default();
    std::printf("apple_silicon_tests: all checks passed\n");
    return 0;
}
