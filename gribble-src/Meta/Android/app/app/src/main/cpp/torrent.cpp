#include <LibTorrent/TorrentEngine.h>
#include <cstring>
#include <jni.h>
#include <memory>
#include <new>

extern "C" JNIEXPORT jlong JNICALL
Java_org_gribble_browser_downloads_TorrentBridge_nativeCreate(JNIEnv*, jclass)
{
    return reinterpret_cast<jlong>(gribble_torrent_create());
}

extern "C" JNIEXPORT void JNICALL
Java_org_gribble_browser_downloads_TorrentBridge_nativeDestroy(JNIEnv*, jclass, jlong handle)
{
    gribble_torrent_destroy(reinterpret_cast<GribbleTorrentEngine*>(handle));
}

extern "C" JNIEXPORT jbyteArray JNICALL
Java_org_gribble_browser_downloads_TorrentBridge_nativeRequest(JNIEnv* env, jclass, jlong handle, jbyteArray input)
{
    // JSON uses ordinary UTF-8, not modified JNI UTF-8. Preserve non-BMP filenames.
    auto length = env->GetArrayLength(input);
    if (!handle || length > 8 * 1024 * 1024)
        return nullptr;
    std::unique_ptr<char[]> request(new (std::nothrow) char[length + 1]);
    if (!request)
        return nullptr;
    env->GetByteArrayRegion(input, 0, length, reinterpret_cast<jbyte*>(request.get()));
    if (env->ExceptionCheck() || memchr(request.get(), 0, length))
        return nullptr;
    request[length] = 0;
    auto* engine = reinterpret_cast<GribbleTorrentEngine*>(handle);
    std::unique_ptr<char, decltype(&gribble_torrent_free)> response(
        gribble_torrent_request(engine, request.get()), gribble_torrent_free);
    if (!response)
        return nullptr;
    auto size = strlen(response.get());
    if (size > 16 * 1024 * 1024)
        return nullptr;
    auto result = env->NewByteArray(static_cast<jsize>(size));
    if (result)
        env->SetByteArrayRegion(result, 0, static_cast<jsize>(size), reinterpret_cast<jbyte const*>(response.get()));
    return result;
}
