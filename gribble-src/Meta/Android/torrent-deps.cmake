# The Android Gradle plugin already owns the NDK toolchain. Consume only the
# cross-built packages here, without pointing CMake at a second toolchain.
if(NOT ANDROID OR NOT ANDROID_ABI STREQUAL "arm64-v8a")
    message(FATAL_ERROR "The Android torrent dependencies require arm64-v8a")
endif()
if(NOT GRIBBLE_TORRENT_DEPS)
    set(GRIBBLE_TORRENT_DEPS "${CMAKE_CURRENT_LIST_DIR}/../../Build/torrent-deps/installed/arm64-android")
endif()
if(NOT EXISTS "${GRIBBLE_TORRENT_DEPS}/gribble-torrent-licenses/THIRD-PARTY-TORRENT.txt")
    message(FATAL_ERROR "Run Meta/Android/build-torrent-deps.sh before configuring the Android browser")
endif()

function(gribble_import_torrent_deps)
    list(PREPEND CMAKE_FIND_ROOT_PATH "${GRIBBLE_TORRENT_DEPS}")
    list(PREPEND CMAKE_PREFIX_PATH "${GRIBBLE_TORRENT_DEPS}")
    set(OPENSSL_ROOT_DIR "${GRIBBLE_TORRENT_DEPS}")
    set(OPENSSL_USE_STATIC_LIBS ON)
    set(Boost_INCLUDE_DIR "${GRIBBLE_TORRENT_DEPS}/include")
    find_package(LibtorrentRasterbar 2.1 CONFIG REQUIRED)
    find_package(nlohmann_json CONFIG REQUIRED)
    # Both Android variants consume the release archive. Its headers must not
    # enable debug-only libtorrent assertions, which change the ABI.
    get_target_property(definitions LibtorrentRasterbar::torrent-rasterbar INTERFACE_COMPILE_DEFINITIONS)
    list(FILTER definitions EXCLUDE REGEX "TORRENT_USE_ASSERTS")
    set_property(TARGET LibtorrentRasterbar::torrent-rasterbar PROPERTY INTERFACE_COMPILE_DEFINITIONS "${definitions}")
    add_library(Gribble::TorrentDeps INTERFACE IMPORTED)
    target_link_libraries(Gribble::TorrentDeps INTERFACE
        LibtorrentRasterbar::torrent-rasterbar nlohmann_json::nlohmann_json)
endfunction()

gribble_import_torrent_deps()
