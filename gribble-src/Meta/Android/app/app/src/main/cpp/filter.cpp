#include <jni.h>
#include <cstdlib>
#include <mutex>
#include <string_view>
#include <string>

// AK/Rust/src/slice.rs (repr C) and LibFetch/ContentBlocker/Rust/src/lib.rs.
struct Span {
    const char* data;
    size_t size;
};
extern "C" void* rust_content_blocker_create_with_resource_pack_debug_and_tags(Span, Span, bool, unsigned char);
extern "C" bool rust_content_blocker_matches_with_method(const void*, Span, Span, Span, Span);


class Bytes {
public:
    Bytes(JNIEnv* env, jbyteArray array)
        : env(env), array(array), ptr(env->GetByteArrayElements(array, nullptr)) {}
    ~Bytes() { if (ptr) env->ReleaseByteArrayElements(array, ptr, JNI_ABORT); }
    operator Span() const { return { reinterpret_cast<const char*>(ptr), static_cast<size_t>(env->GetArrayLength(array)) }; }
    Bytes(const Bytes&) = delete;
    JNIEnv* env;
    jbyteArray array;
    jbyte* ptr;
};

// WebView delivers requests on multiple threads. Swap the complete matcher
// under the same lock that protects its internal regex cache.
extern "C" void rust_content_blocker_free(void*);
static std::mutex lock;
static void* engine = nullptr;

static constexpr std::string_view starter_rules =
    "||doubleclick.net^\n||googlesyndication.com^\n||googleadservices.com^\n"
    "||google-analytics.com^\n||adnxs.com^\n||adsrvr.org^\n||scorecardresearch.com^\n"
    "||amazon-adsystem.com^\n||taboola.com^\n||outbrain.com^\n||criteo.com^\n"
    "||hotjar.com^\n||clarity.ms^\n||quantserve.com^\n||facebook.com/tr^\n";

extern "C" JNIEXPORT jstring JNICALL
Java_org_gribble_browser_engine_GribbleFilter_starterRules(JNIEnv* env, jobject)
{
    return env->NewStringUTF(starter_rules.data());
}

extern "C" JNIEXPORT jboolean JNICALL
Java_org_gribble_browser_engine_GribbleFilter_replaceRules(JNIEnv* env, jobject, jbyteArray extra, jboolean starter, jint tags)
{
    Bytes bytes(env, extra);
    if (!bytes.ptr) return false;
    std::string combined(starter ? starter_rules : std::string_view{});
    Span input = bytes;
    combined.append(input.data, input.size);
    static constexpr std::string_view empty_pack = R"({"version":1,"resources":[]})";
    if (tags < 0 || tags > 7) return false;
    auto* next = rust_content_blocker_create_with_resource_pack_debug_and_tags(
        {combined.data(),combined.size()}, {empty_pack.data(),empty_pack.size()}, false, tags);
    if (!next) return false;
    std::lock_guard guard(lock);
    if (engine) rust_content_blocker_free(engine);
    engine = next;
    return true;
}

extern "C" JNIEXPORT jboolean JNICALL
Java_org_gribble_browser_engine_GribbleFilter_matches(JNIEnv* env, jobject, jbyteArray url,
    jbyteArray source, jbyteArray type, jbyteArray method)
{
    std::lock_guard guard(lock);
    Bytes u(env, url), s(env, source), t(env, type), m(env, method);
    return engine && u.ptr && s.ptr && t.ptr && m.ptr
        && rust_content_blocker_matches_with_method(engine, u, s, t, m);
}


struct OwnedString {
    char* data;
    size_t length;
};
extern "C" OwnedString rust_content_blocker_cosmetic_css(const void*, Span, Span, Span, bool);
extern "C" void rust_content_blocker_free_string(char*, size_t);

extern "C" JNIEXPORT jbyteArray JNICALL
Java_org_gribble_browser_engine_GribbleFilter_cosmeticCss(JNIEnv* env, jobject, jbyteArray url,
    jbyteArray classes, jbyteArray ids, jboolean ignore_generic)
{
    Bytes u(env,url), c(env,classes), i(env,ids);
    if (!u.ptr || !c.ptr || !i.ptr) return nullptr;
    OwnedString css;
    {
        std::lock_guard guard(lock);
        if (!engine) return nullptr;
        css = rust_content_blocker_cosmetic_css(engine,u,c,i,ignore_generic);
    }
    jbyteArray output = nullptr;
    if (css.length <= 2 * 1024 * 1024) {
        output = env->NewByteArray(static_cast<jsize>(css.length));
        if (output && css.length)
            env->SetByteArrayRegion(output,0,static_cast<jsize>(css.length),reinterpret_cast<jbyte*>(css.data));
    }
    rust_content_blocker_free_string(css.data,css.length);
    return output;
}
