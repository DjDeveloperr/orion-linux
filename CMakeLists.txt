cmake_minimum_required (VERSION 3.24)

project(superbuild)
include(Manifest.cmake)

# Allow running unit tests with ctest from the build root
enable_testing()

if(FLATPAK_HOST)
    include(cmake/flatpak.cmake)
else()
    add_subdirectory(app)
endif()

