include(${CMAKE_CURRENT_LIST_DIR}/../base-triplets/arm64-android.cmake)
include(${CMAKE_CURRENT_LIST_DIR}/release.cmake)
set(VCPKG_BUILD_TYPE release)
set(VCPKG_LIBRARY_LINKAGE dynamic)
