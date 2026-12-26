cmake_minimum_required (VERSION 3.24)

if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE "Release" CACHE STRING "Choose the build type." FORCE)
endif()

project(superbuild)
include(Manifest.cmake)

# Allow running unit tests with ctest from the build root
enable_testing()

if(FLATPAK_HOST)
    include(cmake/flatpak.cmake)
else()
    add_subdirectory(app)
endif()

