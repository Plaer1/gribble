cmake_minimum_required(VERSION 3.22)
project(gribble_filter LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
get_filename_component(android_root "${CMAKE_CURRENT_SOURCE_DIR}/../../../../.." ABSOLUTE)
set(blocker "${android_root}/app/app/build/blocker/aarch64-linux-android/release/liblibweb_content_blocker_rust.a")
add_custom_target(build_filter
    COMMAND bash "${android_root}/build-blocker.sh"
    BYPRODUCTS "${blocker}" VERBATIM)
add_library(gribble-filter SHARED filter.cpp runtime.cpp)
add_dependencies(gribble-filter build_filter)
target_link_options(gribble-filter PRIVATE "-Wl,--exclude-libs,ALL" "-Wl,-z,max-page-size=16384")
target_link_libraries(gribble-filter PRIVATE "${blocker}" log dl m)

set(appearance "${android_root}/app/app/build/blocker/aarch64-linux-android/release/libgribble_appearance.a")
add_custom_target(build_appearance
    COMMAND bash "${android_root}/build-appearance.sh"
    BYPRODUCTS "${appearance}" VERBATIM)
add_library(gribble-appearance SHARED appearance.cpp download_planner.cpp runtime.cpp)
add_dependencies(gribble-appearance build_appearance)
target_link_options(gribble-appearance PRIVATE "-Wl,--gc-sections" "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/appearance.map" "-Wl,--exclude-libs,ALL" "-Wl,-z,max-page-size=16384")
target_link_libraries(gribble-appearance PRIVATE "${appearance}" log dl m)

include("${android_root}/torrent-deps.cmake")
set(libraries "${android_root}/../../Libraries")
add_library(gribble-torrent SHARED torrent.cpp "${libraries}/LibTorrent/TorrentEngine.cpp")
target_include_directories(gribble-torrent PRIVATE "${libraries}")
target_compile_options(gribble-torrent PRIVATE -fexceptions -frtti)
target_link_options(gribble-torrent PRIVATE "-Wl,--gc-sections" "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/torrent.map" "-Wl,--exclude-libs,ALL" "-Wl,-z,max-page-size=16384")
target_link_libraries(gribble-torrent PRIVATE Gribble::TorrentDeps log dl m)
