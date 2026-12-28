#include <jni.h>
#include <cstdlib>
#include <mutex>
#include <string_view>
#include <string>

// AK/Rust/src/slice.rs (repr C) and LibFetch/Rust/src/content_blocker.rs.
struct Span {
    const char* data;
    size_t size;
};
extern "C" void* rust_content_blocker_create_with_resource_pack_debug_and_tags(Span, Span, bool, unsigned char);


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
    "||hotjar.com^\n||clarity.ms^\n||quantserve.com^\n||facebook.com/tr^\n"
    "||googletagservices.com^\n||googletagmanager.com/gtag/js\n||adservice.google.com^\n"
    "||adsystem.com^\n||criteo.net^\n||pubmatic.com^\n||rubiconproject.com^\n"
    "||openx.net^\n||casalemedia.com^\n||adsafeprotected.com^\n||doubleverify.com^\n"
    "||moatads.com^\n||adform.net^\n||indexww.com^\n||media.net^$third-party\n"
    "||smartadserver.com^\n||bidswitch.net^\n||adnxs-simple.com^\n||teads.tv^\n"
    "##.adsbygoogle\n##.ad-container\n##.ad-banner\n##.ad-slot\n##.ad-wrapper\n"
    "##[id^=\"div-gpt-ad-\"]\n##iframe[src*=\"doubleclick.net/\"]\n"
    "fandom.com##.top-ads-container\nfandom.com##.gpt-ad\nfandom.com##.ad-slot-placeholder\n";

extern "C" JNIEXPORT jstring JNICALL
Java_org_gribble_browser_engine_GribbleFilter_starterRules(JNIEnv* env, jobject)
{
    return env->NewStringUTF(starter_rules.data());
}

extern "C" JNIEXPORT jboolean JNICALL
Java_org_gribble_browser_engine_GribbleFilter_replaceRules(JNIEnv* env, jobject, jbyteArray extra, jboolean starter, jint tags, jbyteArray resources)
{
    Bytes bytes(env, extra);
    if (!bytes.ptr) return false;
    std::string combined(starter ? starter_rules : std::string_view{});
    Span input = bytes;
    combined.append(input.data, input.size);
    Bytes pack(env, resources);
    if (!pack.ptr) return false;
    if (tags < 0 || tags > 7) return false;
    auto* next = rust_content_blocker_create_with_resource_pack_debug_and_tags(
        {combined.data(),combined.size()}, pack, false, tags);
    if (!next) return false;
    std::lock_guard guard(lock);
    if (engine) rust_content_blocker_free(engine);
    engine = next;
    return true;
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

// Mirror the repr(C) results in LibFetch/Rust/src/content_blocker.rs.
struct Decision {
    unsigned char valid, block, important, matched, exception, redirect, rewrite;
    OwnedString resource, rewritten_url, filter, exception_rule;
};
struct PageResources {
    OwnedString procedural, script, pre_execution;
    unsigned char incomplete, generichide;
};
extern "C" Decision rust_content_blocker_check(const void*, Span, Span, Span, Span);
extern "C" void rust_content_blocker_free_decision(Decision);
extern "C" PageResources rust_content_blocker_page_resources(const void*, Span);
extern "C" void rust_content_blocker_free_page_resources(PageResources);

static jbyteArray copy_result(JNIEnv* env, OwnedString value)
{
    auto length = value.length <= 2 * 1024 * 1024 ? static_cast<jsize>(value.length) : 0;
    auto result = env->NewByteArray(length);
    if (result && length)
        env->SetByteArrayRegion(result, 0, length, reinterpret_cast<jbyte*>(value.data));
    return result;
}

// null allows the request. An empty array blocks it without a replacement.
extern "C" JNIEXPORT jbyteArray JNICALL
Java_org_gribble_browser_engine_GribbleFilter_decide(JNIEnv* env, jobject, jbyteArray url,
    jbyteArray source, jbyteArray type, jbyteArray method)
{
    Bytes u(env, url), s(env, source), t(env, type), m(env, method);
    std::lock_guard guard(lock);
    if (!engine || !u.ptr || !s.ptr || !t.ptr || !m.ptr) return nullptr;
    auto result = rust_content_blocker_check(engine, u, s, t, m);
    auto output = result.valid && result.block ? copy_result(env, result.resource) : nullptr;
    rust_content_blocker_free_decision(result);
    return output;
}

extern "C" JNIEXPORT jobjectArray JNICALL
Java_org_gribble_browser_engine_GribbleFilter_pageResources(JNIEnv* env, jobject, jbyteArray url)
{
    Bytes u(env, url);
    std::lock_guard guard(lock);
    if (!engine || !u.ptr) return nullptr;
    auto result = rust_content_blocker_page_resources(engine, u);
    auto bytes = env->FindClass("[B");
    auto output = bytes ? env->NewObjectArray(2, bytes, nullptr) : nullptr;
    if (output) {
        env->SetObjectArrayElement(output, 0, copy_result(env, result.script));
        if (!env->ExceptionCheck())
            env->SetObjectArrayElement(output, 1, copy_result(env, result.procedural));
    }
    rust_content_blocker_free_page_resources(result);
    return output;
}
