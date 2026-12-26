include_guard(GLOBAL)
include(CheckCXXCompilerFlag)

set(CIRRUS_APPLE_SILICON "AUTO" CACHE STRING
    "Apple Silicon ARM64 Linux ISA tuning mode: AUTO, ON, or OFF")
set_property(CACHE CIRRUS_APPLE_SILICON PROPERTY STRINGS AUTO ON OFF)

set(CIRRUS_ARM64_COMPILE_FLAGS "")
set(CIRRUS_ARM64_LINK_FLAGS "")
set(CIRRUS_APPLE_SILICON_DETECTED OFF)
set(CIRRUS_APPLE_SILICON_GEN "")

if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$" AND CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    set(_cirrus_dt_compat "")
    if(EXISTS "/proc/device-tree/compatible")
        # /proc/device-tree/compatible is NUL-separated; file(READ ...) truncates at the first NUL.
        file(STRINGS "/proc/device-tree/compatible" _cirrus_dt_compat_list ENCODING UTF-8)
        string(JOIN " " _cirrus_dt_compat ${_cirrus_dt_compat_list})
    endif()

    if(CIRRUS_APPLE_SILICON STREQUAL "ON")
        set(CIRRUS_APPLE_SILICON_DETECTED ON)
    elseif(CIRRUS_APPLE_SILICON STREQUAL "AUTO")
        if(_cirrus_dt_compat MATCHES "apple," OR EXISTS "/sys/bus/platform/drivers/apple-dcp")
            set(CIRRUS_APPLE_SILICON_DETECTED ON)
        endif()
    endif()

    set(_cirrus_march_candidates "")
    set(_cirrus_mtune_candidates "")

    if(CIRRUS_APPLE_SILICON_DETECTED)
        if(_cirrus_dt_compat MATCHES "apple,(t8142|t6050|t6051)")
            set(CIRRUS_APPLE_SILICON_GEN "M5")
            list(APPEND _cirrus_march_candidates
                "-march=armv8.6-a+fp16+rcpc+dotprod+crypto+bf16+i8mm"
                "-march=armv8.5-a+fp16+rcpc+dotprod+crypto")
            list(APPEND _cirrus_mtune_candidates
                "-mtune=apple-m4" "-mtune=apple-m3" "-mtune=apple-m2" "-mtune=apple-m1")
        elseif(_cirrus_dt_compat MATCHES "apple,(t8132|t6040|t6041)")
            set(CIRRUS_APPLE_SILICON_GEN "M4")
            list(APPEND _cirrus_march_candidates
                "-march=armv8.6-a+fp16+rcpc+dotprod+crypto+bf16+i8mm"
                "-march=armv8.5-a+fp16+rcpc+dotprod+crypto")
            list(APPEND _cirrus_mtune_candidates
                "-mtune=apple-m4" "-mtune=apple-m3" "-mtune=apple-m2" "-mtune=apple-m1")
        elseif(_cirrus_dt_compat MATCHES "apple,(t8122|t6030|t6031|t6034)")
            set(CIRRUS_APPLE_SILICON_GEN "M3")
            list(APPEND _cirrus_march_candidates
                "-march=armv8.6-a+fp16+rcpc+dotprod+crypto+bf16+i8mm"
                "-march=armv8.5-a+fp16+rcpc+dotprod+crypto")
            list(APPEND _cirrus_mtune_candidates
                "-mtune=apple-m3" "-mtune=apple-m2" "-mtune=apple-m1")
        elseif(_cirrus_dt_compat MATCHES "apple,(t8112|t6020|t6021|t6022)")
            set(CIRRUS_APPLE_SILICON_GEN "M2")
            list(APPEND _cirrus_march_candidates
                "-march=armv8.5-a+fp16+rcpc+dotprod+crypto+bf16+i8mm"
                "-march=armv8.5-a+fp16+rcpc+dotprod+crypto")
            list(APPEND _cirrus_mtune_candidates
                "-mtune=apple-m2" "-mtune=apple-m1")
        else()
            set(CIRRUS_APPLE_SILICON_GEN "M1+")
            list(APPEND _cirrus_march_candidates
                "-march=armv8.5-a+fp16+rcpc+dotprod+crypto")
            list(APPEND _cirrus_mtune_candidates
                "-mtune=apple-m1")
        endif()
    else()
        list(APPEND _cirrus_march_candidates
            "-march=armv8.2-a+fp16+rcpc+dotprod+crypto")
    endif()

    set(_cirrus_selected_march "")
    foreach(_flag IN LISTS _cirrus_march_candidates)
        string(REGEX REPLACE "[^A-Za-z0-9_]" "_" _var "CIRRUS_HAS_${_flag}")
        check_cxx_compiler_flag("${_flag}" "${_var}")
        if(${_var})
            set(_cirrus_selected_march "${_flag}")
            break()
        endif()
    endforeach()

    set(_cirrus_selected_mtune "")
    foreach(_flag IN LISTS _cirrus_mtune_candidates)
        string(REGEX REPLACE "[^A-Za-z0-9_]" "_" _var "CIRRUS_HAS_${_flag}")
        check_cxx_compiler_flag("${_flag}" "${_var}")
        if(${_var})
            set(_cirrus_selected_mtune "${_flag}")
            break()
        endif()
    endforeach()

    if(_cirrus_selected_march)
        list(APPEND CIRRUS_ARM64_COMPILE_FLAGS "${_cirrus_selected_march}")
    endif()
    if(_cirrus_selected_mtune)
        list(APPEND CIRRUS_ARM64_COMPILE_FLAGS "${_cirrus_selected_mtune}")
    endif()

    if(CIRRUS_APPLE_SILICON_DETECTED)
        # Align ELF LOAD segments cleanly for 16 KiB Apple Silicon Linux pages.
        list(APPEND CIRRUS_ARM64_LINK_FLAGS "-Wl,-z,max-page-size=16384")
        message(STATUS "Cirrus Apple Silicon Linux tuning (${CIRRUS_APPLE_SILICON_GEN}): compile=[${CIRRUS_ARM64_COMPILE_FLAGS}] link=[${CIRRUS_ARM64_LINK_FLAGS}]")
    elseif(CIRRUS_ARM64_COMPILE_FLAGS)
        message(STATUS "Cirrus ARM64 Linux tuning: compile=[${CIRRUS_ARM64_COMPILE_FLAGS}]")
    endif()
endif()

function(cirrus_apply_arm64_tuning target_name)
    if(NOT TARGET "${target_name}")
        return()
    endif()
    get_target_property(_type "${target_name}" TYPE)
    if(_type STREQUAL "INTERFACE_LIBRARY")
        return()
    endif()
    foreach(_flag IN LISTS CIRRUS_ARM64_COMPILE_FLAGS)
        target_compile_options("${target_name}" PRIVATE $<$<CONFIG:Release>:${_flag}>)
    endforeach()
    if(_type STREQUAL "EXECUTABLE" OR _type STREQUAL "SHARED_LIBRARY" OR _type STREQUAL "MODULE_LIBRARY")
        foreach(_lflag IN LISTS CIRRUS_ARM64_LINK_FLAGS)
            target_link_options("${target_name}" PRIVATE $<$<CONFIG:Release>:${_lflag}>)
        endforeach()
    endif()
    if(CIRRUS_APPLE_SILICON_DETECTED)
        target_compile_definitions("${target_name}" PRIVATE CIRRUS_APPLE_SILICON_BUILD=1)
    endif()
endfunction()
