// jni_bridge.cpp — Kotlin/JNI surface over GribbleEngine.h (v1: stub engine).
//
// Quiet, no missing info: callbacks are invoked from the C ABI on the calling
// thread; we forward them into Kotlin on that same thread (main in v1). This
// file owns the JNI global refs. It does not render pages.

#include <jni.h>
#include <android/log.h>

#include <cstring>
#include <string>
#include <vector>

#include "GribbleEngine.h"

#define LOG_TAG "gribble-jni"
#define LOGI(...) __android_log_print(ANDROID_LOG_INFO, LOG_TAG, __VA_ARGS__)
#define LOGE(...) __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, __VA_ARGS__)

namespace {

JavaVM *g_vm = nullptr;

JNIEnv *env_for_current_thread()
{
    if (!g_vm)
        return nullptr;
    JNIEnv *env = nullptr;
    jint status = g_vm->GetEnv(reinterpret_cast<void **>(&env), JNI_VERSION_1_6);
    if (status == JNI_OK)
        return env;
    if (status == JNI_EDETACHED) {
        if (g_vm->AttachCurrentThread(&env, nullptr) == JNI_OK)
            return env;
    }
    return nullptr;
}

struct JniBridge {
    jobject listener = nullptr; // global ref to GribbleNative.Listener
    jmethodID on_title = nullptr;
    jmethodID on_url = nullptr;
    jmethodID on_progress = nullptr;
    jmethodID on_finished = nullptr;
    jmethodID on_history = nullptr;
    jmethodID on_favicon = nullptr;
    jmethodID on_tabs = nullptr;
    jmethodID on_stacks = nullptr;
    jmethodID on_page_message = nullptr;
    jclass tab_info_class = nullptr;
    jmethodID tab_info_ctor = nullptr;
    jfieldID tab_id = nullptr;
    jfieldID tab_title = nullptr;
    jfieldID tab_url = nullptr;
    jfieldID tab_can_back = nullptr;
    jfieldID tab_can_forward = nullptr;
    jfieldID tab_loading = nullptr;
    jfieldID tab_private = nullptr;
    jfieldID tab_stack_id = nullptr;
    jclass stack_info_class = nullptr;
    jmethodID stack_info_ctor = nullptr;
    jfieldID stack_id = nullptr;
    jfieldID stack_name = nullptr;
    jfieldID stack_color_index = nullptr;
    jfieldID stack_collapsed = nullptr;
    jfieldID stack_tab_count = nullptr;
    gribble_engine *engine = nullptr;
};

JniBridge *bridge_of(void *user_data)
{
    return static_cast<JniBridge *>(user_data);
}

void cb_title(void *user, int32_t tab_id, const char *title)
{
    auto *b = bridge_of(user);
    JNIEnv *env = env_for_current_thread();
    if (!env || !b->listener || !b->on_title)
        return;
    jstring j = env->NewStringUTF(title ? title : "");
    env->CallVoidMethod(b->listener, b->on_title, tab_id, j);
    env->DeleteLocalRef(j);
}

void cb_url(void *user, int32_t tab_id, const char *url)
{
    auto *b = bridge_of(user);
    JNIEnv *env = env_for_current_thread();
    if (!env || !b->listener || !b->on_url)
        return;
    jstring j = env->NewStringUTF(url ? url : "");
    env->CallVoidMethod(b->listener, b->on_url, tab_id, j);
    env->DeleteLocalRef(j);
}

void cb_progress(void *user, int32_t tab_id, double progress01)
{
    auto *b = bridge_of(user);
    JNIEnv *env = env_for_current_thread();
    if (!env || !b->listener || !b->on_progress)
        return;
    env->CallVoidMethod(b->listener, b->on_progress, tab_id, progress01);
}

void cb_finished(void *user, int32_t tab_id, gribble_load_result result)
{
    auto *b = bridge_of(user);
    JNIEnv *env = env_for_current_thread();
    if (!env || !b->listener || !b->on_finished)
        return;
    env->CallVoidMethod(b->listener, b->on_finished, tab_id, static_cast<jint>(result));
}

void cb_history(void *user, int32_t tab_id, gribble_history_state state)
{
    auto *b = bridge_of(user);
    JNIEnv *env = env_for_current_thread();
    if (!env || !b->listener || !b->on_history)
        return;
    env->CallVoidMethod(b->listener, b->on_history, tab_id,
                        static_cast<jboolean>(state.can_go_back),
                        static_cast<jboolean>(state.can_go_forward));
}

void cb_favicon(void *user, int32_t tab_id, const uint8_t *rgba, int32_t width, int32_t height)
{
    auto *b = bridge_of(user);
    JNIEnv *env = env_for_current_thread();
    if (!env || !b->listener || !b->on_favicon)
        return;
    jbyteArray arr = nullptr;
    if (rgba && width > 0 && height > 0) {
        jsize n = static_cast<jsize>(width) * static_cast<jsize>(height) * 4;
        arr = env->NewByteArray(n);
        if (arr)
            env->SetByteArrayRegion(arr, 0, n, reinterpret_cast<const jbyte *>(rgba));
    }
    env->CallVoidMethod(b->listener, b->on_favicon, tab_id, arr, width, height);
    if (arr)
        env->DeleteLocalRef(arr);
}

void cb_tabs(void *user, const gribble_tab_info *tabs, int32_t count)
{
    auto *b = bridge_of(user);
    JNIEnv *env = env_for_current_thread();
    if (!env || !b->listener || !b->on_tabs || !b->tab_info_class)
        return;

    if (count < 0)
        count = 0;
    jobjectArray arr = env->NewObjectArray(count, b->tab_info_class, nullptr);
    if (!arr)
        return;

    for (jsize i = 0; i < count; ++i) {
        const gribble_tab_info &src = tabs[i];
        jobject obj = env->NewObject(b->tab_info_class, b->tab_info_ctor);
        if (!obj)
            continue;
        env->SetIntField(obj, b->tab_id, src.id);
        jstring title = env->NewStringUTF(src.title);
        jstring url = env->NewStringUTF(src.url);
        env->SetObjectField(obj, b->tab_title, title);
        env->SetObjectField(obj, b->tab_url, url);
        env->SetBooleanField(obj, b->tab_can_back, src.can_go_back);
        env->SetBooleanField(obj, b->tab_can_forward, src.can_go_forward);
        env->SetBooleanField(obj, b->tab_loading, src.is_loading);
        env->SetBooleanField(obj, b->tab_private, src.is_private);
        env->SetIntField(obj, b->tab_stack_id, src.stack_id);
        env->DeleteLocalRef(title);
        env->DeleteLocalRef(url);
        env->SetObjectArrayElement(arr, i, obj);
        env->DeleteLocalRef(obj);
    }
    env->CallVoidMethod(b->listener, b->on_tabs, arr);
    env->DeleteLocalRef(arr);
}

void cb_stacks(void *user, const gribble_stack_info *stacks, int32_t count)
{
    auto *b = bridge_of(user);
    JNIEnv *env = env_for_current_thread();
    if (!env || !b->listener || !b->on_stacks || !b->stack_info_class)
        return;

    if (count < 0)
        count = 0;
    jobjectArray arr = env->NewObjectArray(count, b->stack_info_class, nullptr);
    if (!arr)
        return;

    for (jsize i = 0; i < count; ++i) {
        const gribble_stack_info &src = stacks[i];
        jobject obj = env->NewObject(b->stack_info_class, b->stack_info_ctor);
        if (!obj)
            continue;
        env->SetIntField(obj, b->stack_id, src.id);
        jstring name = env->NewStringUTF(src.name);
        env->SetObjectField(obj, b->stack_name, name);
        env->SetIntField(obj, b->stack_color_index, src.color_index);
        env->SetBooleanField(obj, b->stack_collapsed, src.collapsed);
        env->SetIntField(obj, b->stack_tab_count, src.tab_count);
        env->DeleteLocalRef(name);
        env->SetObjectArrayElement(arr, i, obj);
        env->DeleteLocalRef(obj);
    }
    env->CallVoidMethod(b->listener, b->on_stacks, arr);
    env->DeleteLocalRef(arr);
}

void cb_page_message(void *user, int32_t tab_id, int32_t level, const char *utf8)
{
    auto *b = bridge_of(user);
    JNIEnv *env = env_for_current_thread();
    if (!env || !b->listener || !b->on_page_message)
        return;
    jstring j = env->NewStringUTF(utf8 ? utf8 : "");
    env->CallVoidMethod(b->listener, b->on_page_message, tab_id, level, j);
    env->DeleteLocalRef(j);
}

void release_bridge(JNIEnv *env, JniBridge *b)
{
    if (!b)
        return;
    if (b->listener) {
        env->DeleteGlobalRef(b->listener);
        b->listener = nullptr;
    }
    if (b->tab_info_class) {
        env->DeleteGlobalRef(b->tab_info_class);
        b->tab_info_class = nullptr;
    }
    if (b->stack_info_class) {
        env->DeleteGlobalRef(b->stack_info_class);
        b->stack_info_class = nullptr;
    }
    delete b;
}

} // namespace

extern "C" {

JNIEXPORT jint JNICALL JNI_OnLoad(JavaVM *vm, void *)
{
    g_vm = vm;
    return JNI_VERSION_1_6;
}

JNIEXPORT jlong JNICALL
Java_org_gribble_browser_engine_GribbleNative_create(JNIEnv *env, jclass, jobject listener, jstring user_agent)
{
    if (!listener) {
        LOGE("create: null listener");
        return 0;
    }

    auto *b = new JniBridge();
    b->listener = env->NewGlobalRef(listener);

    jclass listener_class = env->GetObjectClass(listener);
    b->on_title = env->GetMethodID(listener_class, "onTitleChanged", "(ILjava/lang/String;)V");
    b->on_url = env->GetMethodID(listener_class, "onUrlChanged", "(ILjava/lang/String;)V");
    b->on_progress = env->GetMethodID(listener_class, "onLoadProgress", "(ID)V");
    b->on_finished = env->GetMethodID(listener_class, "onLoadFinished", "(II)V");
    b->on_history = env->GetMethodID(listener_class, "onHistoryChanged", "(IZZ)V");
    b->on_favicon = env->GetMethodID(listener_class, "onFaviconChanged", "(I[BII)V");
    b->on_tabs = env->GetMethodID(listener_class, "onTabsChanged",
                                  "([Lorg/gribble/browser/engine/GribbleNative$TabInfo;)V");
    b->on_stacks = env->GetMethodID(listener_class, "onStacksChanged",
                                    "([Lorg/gribble/browser/engine/GribbleNative$StackInfo;)V");
    b->on_page_message = env->GetMethodID(listener_class, "onPageMessage", "(IILjava/lang/String;)V");
    env->DeleteLocalRef(listener_class);

    jclass local_tab = env->FindClass("org/gribble/browser/engine/GribbleNative$TabInfo");
    if (!local_tab) {
        LOGE("create: TabInfo class not found");
        release_bridge(env, b);
        return 0;
    }
    b->tab_info_class = static_cast<jclass>(env->NewGlobalRef(local_tab));
    b->tab_info_ctor = env->GetMethodID(local_tab, "<init>", "()V");
    b->tab_id = env->GetFieldID(local_tab, "id", "I");
    b->tab_title = env->GetFieldID(local_tab, "title", "Ljava/lang/String;");
    b->tab_url = env->GetFieldID(local_tab, "url", "Ljava/lang/String;");
    b->tab_can_back = env->GetFieldID(local_tab, "canGoBack", "Z");
    b->tab_can_forward = env->GetFieldID(local_tab, "canGoForward", "Z");
    b->tab_loading = env->GetFieldID(local_tab, "isLoading", "Z");
    b->tab_private = env->GetFieldID(local_tab, "isPrivate", "Z");
    b->tab_stack_id = env->GetFieldID(local_tab, "stackId", "I");
    env->DeleteLocalRef(local_tab);

    jclass local_stack = env->FindClass("org/gribble/browser/engine/GribbleNative$StackInfo");
    if (!local_stack) {
        LOGE("create: StackInfo class not found");
        release_bridge(env, b);
        return 0;
    }
    b->stack_info_class = static_cast<jclass>(env->NewGlobalRef(local_stack));
    b->stack_info_ctor = env->GetMethodID(local_stack, "<init>", "()V");
    b->stack_id = env->GetFieldID(local_stack, "id", "I");
    b->stack_name = env->GetFieldID(local_stack, "name", "Ljava/lang/String;");
    b->stack_color_index = env->GetFieldID(local_stack, "colorIndex", "I");
    b->stack_collapsed = env->GetFieldID(local_stack, "collapsed", "Z");
    b->stack_tab_count = env->GetFieldID(local_stack, "tabCount", "I");
    env->DeleteLocalRef(local_stack);

    const char *ua = user_agent ? env->GetStringUTFChars(user_agent, nullptr) : nullptr;

    gribble_engine_callbacks cb {};
    cb.user_data = b;
    cb.on_title_changed = cb_title;
    cb.on_url_changed = cb_url;
    cb.on_load_progress = cb_progress;
    cb.on_load_finished = cb_finished;
    cb.on_history_changed = cb_history;
    cb.on_favicon_changed = cb_favicon;
    cb.on_tabs_changed = cb_tabs;
    cb.on_stacks_changed = cb_stacks;
    cb.on_page_message = cb_page_message;

    b->engine = gribble_engine_create(&cb, ua);
    if (ua)
        env->ReleaseStringUTFChars(user_agent, ua);

    if (!b->engine) {
        LOGE("create: gribble_engine_create returned null");
        release_bridge(env, b);
        return 0;
    }

    LOGI("gribble engine created (%s)", gribble_engine_version());
    return reinterpret_cast<jlong>(b);
}

JNIEXPORT void JNICALL
Java_org_gribble_browser_engine_GribbleNative_destroy(JNIEnv *env, jclass, jlong handle)
{
    auto *b = reinterpret_cast<JniBridge *>(handle);
    if (!b)
        return;
    if (b->engine) {
        gribble_engine_destroy(b->engine);
        b->engine = nullptr;
    }
    release_bridge(env, b);
}

JNIEXPORT void JNICALL
Java_org_gribble_browser_engine_GribbleNative_pump(JNIEnv *, jclass, jlong handle)
{
    auto *b = reinterpret_cast<JniBridge *>(handle);
    if (b && b->engine)
        gribble_engine_pump(b->engine);
}

JNIEXPORT void JNICALL
Java_org_gribble_browser_engine_GribbleNative_setAutoPump(JNIEnv *, jclass, jlong handle, jboolean enabled)
{
    auto *b = reinterpret_cast<JniBridge *>(handle);
    if (b && b->engine)
        gribble_engine_set_auto_pump(b->engine, enabled == JNI_TRUE);
}

JNIEXPORT jboolean JNICALL
Java_org_gribble_browser_engine_GribbleNative_newTab(JNIEnv *env, jclass, jlong handle, jstring url)
{
    auto *b = reinterpret_cast<JniBridge *>(handle);
    if (!b || !b->engine)
        return JNI_FALSE;
    const char *u = url ? env->GetStringUTFChars(url, nullptr) : nullptr;
    gribble_tab *tab = gribble_engine_new_tab(b->engine, u);
    if (u)
        env->ReleaseStringUTFChars(url, u);
    return tab ? JNI_TRUE : JNI_FALSE;
}

// ---- tab stacks (see GribbleEngine.h "tab stacks") ----

JNIEXPORT jboolean JNICALL
Java_org_gribble_browser_engine_GribbleNative_newTabInStack(JNIEnv *env, jclass, jlong handle,
                                                            jint stack_id, jstring url)
{
    auto *b = reinterpret_cast<JniBridge *>(handle);
    if (!b || !b->engine)
        return JNI_FALSE;
    const char *u = url ? env->GetStringUTFChars(url, nullptr) : nullptr;
    gribble_tab *tab = gribble_engine_new_tab_in_stack(b->engine, stack_id, u);
    if (u)
        env->ReleaseStringUTFChars(url, u);
    return tab ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jint JNICALL
Java_org_gribble_browser_engine_GribbleNative_createStack(JNIEnv *env, jclass, jlong handle,
                                                          jstring name, jint color_index)
{
    auto *b = reinterpret_cast<JniBridge *>(handle);
    if (!b || !b->engine)
        return 0;
    const char *n = name ? env->GetStringUTFChars(name, nullptr) : nullptr;
    int32_t id = gribble_engine_create_stack(b->engine, n, color_index);
    if (n)
        env->ReleaseStringUTFChars(name, n);
    return id;
}

JNIEXPORT jboolean JNICALL
Java_org_gribble_browser_engine_GribbleNative_renameStack(JNIEnv *env, jclass, jlong handle,
                                                          jint stack_id, jstring name)
{
    auto *b = reinterpret_cast<JniBridge *>(handle);
    if (!b || !b->engine)
        return JNI_FALSE;
    const char *n = name ? env->GetStringUTFChars(name, nullptr) : nullptr;
    bool ok = gribble_engine_rename_stack(b->engine, stack_id, n);
    if (n)
        env->ReleaseStringUTFChars(name, n);
    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_org_gribble_browser_engine_GribbleNative_setStackCollapsed(JNIEnv *, jclass, jlong handle,
                                                                jint stack_id, jboolean collapsed)
{
    auto *b = reinterpret_cast<JniBridge *>(handle);
    return (b && b->engine
            && gribble_engine_set_stack_collapsed(b->engine, stack_id, collapsed == JNI_TRUE))
        ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_org_gribble_browser_engine_GribbleNative_closeStack(JNIEnv *, jclass, jlong handle,
                                                         jint stack_id, jboolean ungroup)
{
    auto *b = reinterpret_cast<JniBridge *>(handle);
    return (b && b->engine
            && gribble_engine_close_stack(b->engine, stack_id, ungroup == JNI_TRUE))
        ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_org_gribble_browser_engine_GribbleNative_assignTabToStack(JNIEnv *, jclass, jlong handle,
                                                               jint tab_id, jint stack_id)
{
    auto *b = reinterpret_cast<JniBridge *>(handle);
    return (b && b->engine && gribble_engine_assign_tab_to_stack(b->engine, tab_id, stack_id))
        ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jobjectArray JNICALL
Java_org_gribble_browser_engine_GribbleNative_listStacks(JNIEnv *env, jclass, jlong handle)
{
    auto *b = reinterpret_cast<JniBridge *>(handle);
    if (!b || !b->engine || !b->stack_info_class)
        return nullptr;

    // Zero-initialize before fill; padding is undefined per GribbleEngine.h.
    constexpr int32_t kMaxStacks = 64;
    gribble_stack_info buf[kMaxStacks] {};
    int32_t n = gribble_engine_list_stacks(b->engine, buf, kMaxStacks);
    if (n < 0)
        n = 0;

    jobjectArray arr = env->NewObjectArray(n, b->stack_info_class, nullptr);
    if (!arr)
        return nullptr;
    for (jsize i = 0; i < n; ++i) {
        const gribble_stack_info &src = buf[i];
        jobject obj = env->NewObject(b->stack_info_class, b->stack_info_ctor);
        if (!obj)
            continue;
        env->SetIntField(obj, b->stack_id, src.id);
        jstring name = env->NewStringUTF(src.name);
        env->SetObjectField(obj, b->stack_name, name);
        env->SetIntField(obj, b->stack_color_index, src.color_index);
        env->SetBooleanField(obj, b->stack_collapsed, src.collapsed);
        env->SetIntField(obj, b->stack_tab_count, src.tab_count);
        env->DeleteLocalRef(name);
        env->SetObjectArrayElement(arr, i, obj);
        env->DeleteLocalRef(obj);
    }
    return arr;
}

JNIEXPORT jboolean JNICALL
Java_org_gribble_browser_engine_GribbleNative_closeTab(JNIEnv *, jclass, jlong handle, jint tab_id)
{
    auto *b = reinterpret_cast<JniBridge *>(handle);
    return (b && b->engine && gribble_engine_close_tab(b->engine, tab_id)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_org_gribble_browser_engine_GribbleNative_selectTab(JNIEnv *, jclass, jlong handle, jint tab_id)
{
    auto *b = reinterpret_cast<JniBridge *>(handle);
    return (b && b->engine && gribble_engine_select_tab(b->engine, tab_id)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jint JNICALL
Java_org_gribble_browser_engine_GribbleNative_tabCount(JNIEnv *, jclass, jlong handle)
{
    auto *b = reinterpret_cast<JniBridge *>(handle);
    return b && b->engine ? gribble_engine_tab_count(b->engine) : 0;
}

static bool load_impl(JNIEnv *env, jlong handle, jint tab_id, jstring url, bool (fn)(gribble_engine *, int32_t, const char *))
{
    auto *b = reinterpret_cast<JniBridge *>(handle);
    if (!b || !b->engine)
        return false;
    const char *u = url ? env->GetStringUTFChars(url, nullptr) : nullptr;
    bool ok = fn(b->engine, tab_id, u);
    if (u)
        env->ReleaseStringUTFChars(url, u);
    return ok;
}

JNIEXPORT jboolean JNICALL
Java_org_gribble_browser_engine_GribbleNative_load(JNIEnv *env, jclass, jlong handle, jint tab_id, jstring url)
{
    return load_impl(env, handle, tab_id, url, gribble_tab_load) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_org_gribble_browser_engine_GribbleNative_reload(JNIEnv *, jclass, jlong handle, jint tab_id)
{
    auto *b = reinterpret_cast<JniBridge *>(handle);
    return (b && b->engine && gribble_tab_reload(b->engine, tab_id)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_org_gribble_browser_engine_GribbleNative_stop(JNIEnv *, jclass, jlong handle, jint tab_id)
{
    auto *b = reinterpret_cast<JniBridge *>(handle);
    return (b && b->engine && gribble_tab_stop(b->engine, tab_id)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_org_gribble_browser_engine_GribbleNative_back(JNIEnv *, jclass, jlong handle, jint tab_id)
{
    auto *b = reinterpret_cast<JniBridge *>(handle);
    return (b && b->engine && gribble_tab_back(b->engine, tab_id)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_org_gribble_browser_engine_GribbleNative_forward(JNIEnv *, jclass, jlong handle, jint tab_id)
{
    auto *b = reinterpret_cast<JniBridge *>(handle);
    return (b && b->engine && gribble_tab_forward(b->engine, tab_id)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_org_gribble_browser_engine_GribbleNative_find(JNIEnv *env, jclass, jlong handle, jint tab_id, jstring query)
{
    return load_impl(env, handle, tab_id, query, gribble_tab_find) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_org_gribble_browser_engine_GribbleNative_findNext(JNIEnv *, jclass, jlong handle, jint tab_id)
{
    auto *b = reinterpret_cast<JniBridge *>(handle);
    return (b && b->engine && gribble_tab_find_next(b->engine, tab_id)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_org_gribble_browser_engine_GribbleNative_findPrev(JNIEnv *, jclass, jlong handle, jint tab_id)
{
    auto *b = reinterpret_cast<JniBridge *>(handle);
    return (b && b->engine && gribble_tab_find_prev(b->engine, tab_id)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL
Java_org_gribble_browser_engine_GribbleNative_findClear(JNIEnv *, jclass, jlong handle, jint tab_id)
{
    auto *b = reinterpret_cast<JniBridge *>(handle);
    return (b && b->engine && gribble_tab_find_clear(b->engine, tab_id)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_org_gribble_browser_engine_GribbleNative_setDesktopMode(JNIEnv *, jclass, jlong handle, jboolean desktop)
{
    auto *b = reinterpret_cast<JniBridge *>(handle);
    if (b && b->engine)
        gribble_engine_set_desktop_mode(b->engine, desktop == JNI_TRUE);
}

JNIEXPORT void JNICALL
Java_org_gribble_browser_engine_GribbleNative_setContentBlocking(JNIEnv *, jclass, jlong handle, jboolean enabled)
{
    auto *b = reinterpret_cast<JniBridge *>(handle);
    if (b && b->engine)
        gribble_engine_set_content_blocking(b->engine, enabled == JNI_TRUE);
}

JNIEXPORT jboolean JNICALL
Java_org_gribble_browser_engine_GribbleNative_contentBlockingEnabled(JNIEnv *, jclass, jlong handle)
{
    auto *b = reinterpret_cast<JniBridge *>(handle);
    return (b && b->engine && gribble_engine_content_blocking_enabled(b->engine)) ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL
Java_org_gribble_browser_engine_GribbleNative_setViewport(JNIEnv *, jclass, jlong handle, jint tab_id,
                                                         jint width_css, jint height_css, jdouble dpr)
{
    auto *b = reinterpret_cast<JniBridge *>(handle);
    if (b && b->engine)
        gribble_tab_set_viewport(b->engine, tab_id, width_css, height_css, dpr);
}

JNIEXPORT jstring JNICALL
Java_org_gribble_browser_engine_GribbleNative_version(JNIEnv *env, jclass)
{
    return env->NewStringUTF(gribble_engine_version());
}

} // extern "C"
