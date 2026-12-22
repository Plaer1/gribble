# SPDX-License-Identifier: BSD-2-Clause

cmake_minimum_required(VERSION 3.25)
project(GribbleTemporalUpscalingSmoke LANGUAGES CXX)

find_package(Vulkan REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
find_program(GLSLANG_VALIDATOR NAMES glslangValidator REQUIRED)

set(FSR2_SDK_ROOT "" CACHE PATH "Path to the pinned AMD FSR 2 SDK checkout")
if (NOT EXISTS "${FSR2_SDK_ROOT}/src/ffx-fsr2-api/ffx_fsr2.h")
    message(FATAL_ERROR "Set FSR2_SDK_ROOT to the pinned AMD FSR 2 SDK checkout")
endif()

set(sdk_archive "${CMAKE_CURRENT_BINARY_DIR}/libfsr2-gribble.a")
add_custom_command(
    OUTPUT "${sdk_archive}"
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/build-fsr2-vulkan.py"
        "${FSR2_SDK_ROOT}" "${sdk_archive}" --cxx "${CMAKE_CXX_COMPILER}"
    DEPENDS build-fsr2-vulkan.py
    VERBATIM
)
add_custom_target(fsr2_sdk DEPENDS "${sdk_archive}")

set(scene_binary "${CMAKE_CURRENT_BINARY_DIR}/scene.spv")
add_custom_command(
    OUTPUT "${scene_binary}"
    COMMAND "${GLSLANG_VALIDATOR}" -V --target-env vulkan1.1
        "${CMAKE_CURRENT_SOURCE_DIR}/scene.comp" -o "${scene_binary}"
    DEPENDS scene.comp
    VERBATIM
)

set(compositor_sources "${CMAKE_CURRENT_SOURCE_DIR}/../../../Services/Compositor")
add_executable(Fsr2VulkanSmoke Fsr2VulkanSmoke.cpp "${compositor_sources}/Fsr2Vulkan.cpp" "${scene_binary}")
add_dependencies(Fsr2VulkanSmoke fsr2_sdk)
target_compile_features(Fsr2VulkanSmoke PRIVATE cxx_std_23)
target_compile_definitions(Fsr2VulkanSmoke PRIVATE FFX_GCC)
target_include_directories(Fsr2VulkanSmoke PRIVATE "${compositor_sources}")
target_include_directories(Fsr2VulkanSmoke SYSTEM PRIVATE "${FSR2_SDK_ROOT}/src/ffx-fsr2-api")
target_link_libraries(Fsr2VulkanSmoke PRIVATE "${sdk_archive}" Vulkan::Vulkan)
set(NGX_SDK_ROOT "" CACHE PATH "Optional path to the pinned NVIDIA DLSS SDK")
if (NGX_SDK_ROOT)
    set(ngx_archive "${NGX_SDK_ROOT}/lib/Linux_x86_64/libnvsdk_ngx.a")
    if (NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64)$"
        OR NOT EXISTS "${ngx_archive}" OR NOT EXISTS "${NGX_SDK_ROOT}/include/nvsdk_ngx_helpers_vk.h")
        message(FATAL_ERROR "The DLSS smoke test needs the pinned Linux x86_64 NGX SDK")
    endif()
    target_sources(Fsr2VulkanSmoke PRIVATE "${compositor_sources}/DlssUpscaler.cpp" "${compositor_sources}/DlssUpscalerVulkan.cpp")
    target_compile_definitions(Fsr2VulkanSmoke PRIVATE USE_NGX_VULKAN)
    target_include_directories(Fsr2VulkanSmoke PRIVATE "${compositor_sources}/..")
    target_include_directories(Fsr2VulkanSmoke SYSTEM PRIVATE "${NGX_SDK_ROOT}/include")
    target_link_libraries(Fsr2VulkanSmoke PRIVATE "${ngx_archive}" "${CMAKE_DL_LIBS}")
endif()

enable_testing()
add_test(NAME Fsr2VulkanSmoke COMMAND Fsr2VulkanSmoke "${scene_binary}")
