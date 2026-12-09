cmake_minimum_required(VERSION 3.25)

# -----------------------------------------------------------------------------
# openPR06 inside the com.mobilerpgpack.phone Android app, which builds every engine it carries with CMake and
# add_subdirectory()s this one. openPR06's own build is Meson (meson.build, BUILDING.md); this file only serves
# the app: android/Android.cmake.
# -----------------------------------------------------------------------------
project(openPR06_android LANGUAGES C CXX)

if(NOT ANDROID)
    message(FATAL_ERROR "openPR06's CMake build is the Android app's only: build openPR06 itself with Meson (BUILDING.md).")
endif()

include("${CMAKE_CURRENT_SOURCE_DIR}/android/Android.cmake")
