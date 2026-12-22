#include <jni.h>
#include <cstdint>

extern "C" void gribble_appearance(const uint8_t*, size_t, void*, void (*)(void*, const uint8_t*, size_t));

struct Response {
    JNIEnv* env;
    jbyteArray data;
};

extern "C" JNIEXPORT jbyteArray JNICALL
Java_org_gribble_browser_engine_AppearancePolicy_process(JNIEnv* env, jobject, jbyteArray input)
{
    auto size = env->GetArrayLength(input);
    auto bytes = env->GetByteArrayElements(input, nullptr);
    if (!bytes) return nullptr;
    Response output {env, nullptr};
    gribble_appearance(reinterpret_cast<const uint8_t*>(bytes), size, &output, [](void* context, const uint8_t* result, size_t length) {
        auto& out = *static_cast<Response*>(context);
        out.data = out.env->NewByteArray(length);
        if (out.data)
            out.env->SetByteArrayRegion(out.data, 0, length, reinterpret_cast<const jbyte*>(result));
    });
    env->ReleaseByteArrayElements(input, bytes, JNI_ABORT);
    return output.data;
}

extern "C" bool gribble_dashboard_valid(const uint8_t*, size_t);

extern "C" JNIEXPORT jboolean JNICALL
Java_org_gribble_browser_engine_AppearancePolicy_validDashboard(JNIEnv* env, jobject, jbyteArray input)
{
    auto length = env->GetArrayLength(input);
    if (length > 65536) return JNI_FALSE;
    auto* bytes = env->GetByteArrayElements(input, nullptr);
    if (!bytes) return JNI_FALSE;
    auto valid = gribble_dashboard_valid(reinterpret_cast<const uint8_t*>(bytes), length);
    env->ReleaseByteArrayElements(input, bytes, JNI_ABORT);
    return valid ? JNI_TRUE : JNI_FALSE;
}
