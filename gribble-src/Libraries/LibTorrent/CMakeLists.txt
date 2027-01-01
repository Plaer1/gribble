# The engine uses exceptions internally and exposes only a C ABI to the Hub.
find_package(Threads REQUIRED)
find_package(LibtorrentRasterbar 2.1 CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
add_library(GribbleTorrent STATIC TorrentEngine.cpp)
target_compile_features(GribbleTorrent PRIVATE cxx_std_20)
if(MSVC)
    # Both cl and clang-cl use MSVC-style options.
    target_compile_options(GribbleTorrent PRIVATE /EHsc /GR)
else()
    target_compile_options(GribbleTorrent PRIVATE -fexceptions -frtti)
endif()
target_link_libraries(GribbleTorrent PRIVATE LibtorrentRasterbar::torrent-rasterbar nlohmann_json::nlohmann_json Threads::Threads)
