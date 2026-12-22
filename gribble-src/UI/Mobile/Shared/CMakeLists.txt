# Mobile shared native code
# Builds as `gribble_engine` (static) for iOS and Android. v1 links the stub;
# later swap GribbleEngineStub.cpp for a LibWebView-backed implementation
# without changing the C ABI.

cmake_minimum_required(VERSION 3.22)
project(gribble_mobile_engine LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)

add_library(gribble_engine STATIC
    GribbleEngineStub.cpp
)

target_include_directories(gribble_engine PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

set_target_properties(gribble_engine PROPERTIES
    POSITION_INDEPENDENT_CODE ON
)

# Android links log; iOS has os_log via libc.
if(ANDROID)
    find_library(log-lib log)
    target_link_libraries(gribble_engine PUBLIC ${log-lib})
endif()
