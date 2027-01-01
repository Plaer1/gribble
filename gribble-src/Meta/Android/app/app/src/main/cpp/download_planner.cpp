#include <cstdint>
#include <jni.h>

// AK/Rust/src/slice.rs and LibWebCommon/Rust/src/download_manager_ffi.rs
struct PlannerBytes {
    uint8_t const* data;
    size_t size;
};

extern "C" void download_manager_plan(PlannerBytes, void*, void (*)(void*, PlannerBytes));
extern "C" uint32_t download_manager_retry_backoff_ms(uint32_t, uint8_t);

extern "C" JNIEXPORT jbyteArray JNICALL
Java_org_gribble_browser_downloads_TorrentBridge_nativePlan(JNIEnv* env, jclass, jbyteArray input)
{
    auto size = env->GetArrayLength(input);
    if (size > 8 * 1024 * 1024)
        return nullptr;
    auto* bytes = env->GetByteArrayElements(input, nullptr);
    if (!bytes)
        return nullptr;

    struct Response {
        JNIEnv* env;
        jbyteArray result;
    } response { env, nullptr };
    download_manager_plan({ reinterpret_cast<uint8_t const*>(bytes), static_cast<size_t>(size) }, &response,
        [](void* context, PlannerBytes result) {
            auto& out = *static_cast<Response*>(context);
            auto length = static_cast<jsize>(result.size);
            out.result = out.env->NewByteArray(length);
            if (out.result)
                out.env->SetByteArrayRegion(out.result, 0, length, reinterpret_cast<jbyte const*>(result.data));
        });
    env->ReleaseByteArrayElements(input, bytes, JNI_ABORT);
    return response.result;
}

extern "C" JNIEXPORT jint JNICALL
Java_org_gribble_browser_downloads_TorrentBridge_nativeRetryDelayMs(JNIEnv*, jclass, jint base, jint retries)
{
    return static_cast<jint>(download_manager_retry_backoff_ms(base, retries));
}
