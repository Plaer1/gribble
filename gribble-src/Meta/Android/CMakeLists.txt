# Shell-only integration check, excluded from both the APK and default build.
add_executable(AndroidIPCCheck EXCLUDE_FROM_ALL IPCCheck.cpp)
# Link the aggregate Rust archive before its transitive URL dependency, as WebContent does.
target_link_libraries(AndroidIPCCheck PRIVATE LibWebCommon libwebcommon_rust LibMain LibIPC LibCore)
set_target_properties(AndroidIPCCheck PROPERTIES OUTPUT_NAME ladybird-ipc-check)
