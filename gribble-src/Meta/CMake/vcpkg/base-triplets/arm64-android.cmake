# Android arm64 base triplet for Gribble / Ladybird.
#
# Cross-compiles vcpkg ports for Android (arm64-v8a) using the NDK.
# Keep version pins in sync with:
#   - install-mobile-deps.sh (ANDROID_NDK_VERSION, ANDROID_PLATFORM)
#   - Meta/Android/build-android.sh
#
# Prerequisites on the host:
#   ANDROID_NDK_HOME (or ANDROID_NDK_ROOT / ANDROID_SDK_ROOT/ndk/<ver>)
#   and a matching NDK from sdkmanager.

set(VCPKG_TARGET_ARCHITECTURE arm64)
set(VCPKG_CRT_LINKAGE static)
set(VCPKG_LIBRARY_LINKAGE dynamic)

# Tells vcpkg to drive CMake with the NDK toolchain (android.toolchain.cmake).
set(VCPKG_CMAKE_SYSTEM_NAME Android)

# API level. vcpkg maps this to CMAKE_SYSTEM_VERSION. Skia's overlay port passes it
# as ndk_api. 35 = Android 15; raise together with install-mobile-deps.sh.
set(VCPKG_ANDROID_API 35)

# STL: shared libc++ matches how the NDK ships the runtime in an APK
# (package libc++_shared.so alongside the app). See check_for_dependencies.cmake
# which already strips a host libc++ from Skia's interface libs on Android.
set(VCPKG_ANDROID_STL_TYPE c++_shared)

# Force the NDK ABI / API. Without ANDROID_ABI the NDK toolchain defaults to
# armeabi-v7a (observed 2026-12-17 as --target=armv7-…-androideabi21).
# Must be CACHE: the NDK android.toolchain.cmake reads them as cache vars.
set(ANDROID_ABI arm64-v8a CACHE STRING "" FORCE)
set(ANDROID_PLATFORM android-35 CACHE STRING "" FORCE)
set(ANDROID_STL ${VCPKG_ANDROID_STL_TYPE} CACHE STRING "" FORCE)
set(ANDROID_ARM_NEON ON CACHE BOOL "" FORCE)
set(CMAKE_SYSTEM_PROCESSOR aarch64 CACHE STRING "" FORCE)
set(CMAKE_ANDROID_ARCH_ABI arm64-v8a CACHE STRING "" FORCE)

# Resolve the NDK. Prefer an explicit VCPKG_ANDROID_NDK_PATH, then env.
if (NOT DEFINED VCPKG_ANDROID_NDK_PATH OR VCPKG_ANDROID_NDK_PATH STREQUAL "")
    if (DEFINED ENV{ANDROID_NDK_HOME} AND NOT "$ENV{ANDROID_NDK_HOME}" STREQUAL "")
        set(VCPKG_ANDROID_NDK_PATH "$ENV{ANDROID_NDK_HOME}")
    elseif (DEFINED ENV{ANDROID_NDK_ROOT} AND NOT "$ENV{ANDROID_NDK_ROOT}" STREQUAL "")
        set(VCPKG_ANDROID_NDK_PATH "$ENV{ANDROID_NDK_ROOT}")
    elseif (DEFINED ENV{ANDROID_SDK_ROOT} AND NOT "$ENV{ANDROID_SDK_ROOT}" STREQUAL "")
        # Fall back to the pinned side-by-side NDK under the SDK.
        set(_ladybird_ndk_fallback "$ENV{ANDROID_SDK_ROOT}/ndk/27.2.12479018")
        if (EXISTS "${_ladybird_ndk_fallback}")
            set(VCPKG_ANDROID_NDK_PATH "${_ladybird_ndk_fallback}")
        endif()
    endif()
endif()

# Chainload the NDK toolchain so every port sees ANDROID_ABI/PLATFORM above.
if (DEFINED VCPKG_ANDROID_NDK_PATH AND NOT VCPKG_ANDROID_NDK_PATH STREQUAL "")
    set(VCPKG_CHAINLOAD_TOOLCHAIN_FILE "${VCPKG_ANDROID_NDK_PATH}/build/cmake/android.toolchain.cmake")
    set(ANDROID_NDK "${VCPKG_ANDROID_NDK_PATH}")
endif()

if (NOT DEFINED VCPKG_ANDROID_NDK_PATH OR VCPKG_ANDROID_NDK_PATH STREQUAL "")
    message(FATAL_ERROR
        "arm64-android triplet: Android NDK not found. "
        "Set ANDROID_NDK_HOME (or VCPKG_ANDROID_NDK_PATH) to an NDK r26+ install. "
        "See install-mobile-deps.sh step 7.")
endif()

include(${CMAKE_CURRENT_LIST_DIR}/base.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/../user-variables.cmake OPTIONAL)
include(${_VCPKG_INSTALLED_DIR}/../build-vcpkg-variables.cmake OPTIONAL)
include(${CMAKE_CURRENT_LIST_DIR}/serialize-tool-acquisition.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/jobserver.cmake)

# Belt-and-suspenders: every port's cmake_configure also sees the ABI.
list(APPEND VCPKG_CMAKE_CONFIGURE_OPTIONS
    "-DANDROID_ABI=arm64-v8a"
    "-DANDROID_PLATFORM=android-35"
    "-DANDROID_STL=c++_shared"
)
