/* GribbleEngine.h
 *
 * C ABI between the mobile UIs (Swift / Kotlin-JNI) and the browser engine.
 * Stable, boring, no C++ types. UI never includes LibWebView headers.
 *
 * Quiet, no missing info: every function documents ownership and threading.
 * All functions are called on the UI thread unless noted. Engine callbacks are
 * invoked on the UI thread (the engine marshals internally).
 */
#ifndef GRIBBLE_ENGINE_H
#define GRIBBLE_ENGINE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32)
#  define GRIBBLE_API __declspec(dllexport)
#else
#  define GRIBBLE_API __attribute__((visibility("default")))
#endif

/* ---- opaque handles ---- */

typedef struct gribble_engine gribble_engine; /* a browser instance */
typedef struct gribble_tab gribble_tab;       /* a tab; owned by engine */

/* ---- enums ---- */

typedef enum gribble_load_result {
    GRIBBLE_LOAD_OK = 0,
    GRIBBLE_LOAD_FAILED_BAD_URL = 1,
    GRIBBLE_LOAD_FAILED_NETWORK = 2,
    GRIBBLE_LOAD_FAILED_ENGINE = 3,
    GRIBBLE_LOAD_CANCELLED = 4
} gribble_load_result;

typedef enum gribble_tab_event {
    GRIBBLE_TAB_ADDED = 0,
    GRIBBLE_TAB_REMOVED = 1,
    GRIBBLE_TAB_SELECTED = 2,
    GRIBBLE_TAB_TITLE_CHANGED = 3,
    GRIBBLE_TAB_URL_CHANGED = 4
} gribble_tab_event;

/* ---- value structs (POD, copied by value) ---- */

typedef struct gribble_tab_info {
    int32_t id;
    char title[256];   /* UTF-8, NUL-terminated, truncated if needed */
    char url[1024];    /* UTF-8 absolute URL */
    bool can_go_back;
    bool can_go_forward;
    bool is_loading;
    bool is_private;
    /* Tab stacks (mobile-simplified; see "tab stacks" below).
     * 0 = no stack. Positive = stack id from gribble_engine_create_stack.
     * Appended after the v1 fields: existing field order is unchanged, but
     * sizeof(gribble_tab_info) grew. Callers must be rebuilt against this
     * header (static link from source; there is no stable shared-object ABI).
     * Zero-initialize the struct before filling; padding is undefined. */
    int32_t stack_id;
} gribble_tab_info;

/* Snapshot of one tab stack. Copied by value. Zero-initialize before filling
 * from the engine; padding bytes are undefined and must not be compared. */
typedef struct gribble_stack_info {
    int32_t id;           /* positive stack id; 0 is never returned here */
    char name[128];       /* UTF-8, NUL-terminated, truncated if needed
                           * (byte truncation may split a UTF-8 sequence;
                           * same rule as gribble_tab_info.title). */
    int32_t color_index;  /* 1-based into the Open Clank accent palette
                           * (see "tab stacks" below). 0 = unset. */
    bool collapsed;       /* true = collapsed in the UI */
    int32_t tab_count;    /* tabs currently assigned to this stack */
} gribble_stack_info;

typedef struct gribble_history_state {
    bool can_go_back;
    bool can_go_forward;
} gribble_history_state;

/* ---- callbacks into the UI ---- */

typedef struct gribble_engine_callbacks {
    void *user_data;

    void (*on_title_changed)(void *user_data, int32_t tab_id, const char *title_utf8);
    void (*on_url_changed)(void *user_data, int32_t tab_id, const char *url_utf8);
    void (*on_load_progress)(void *user_data, int32_t tab_id, double progress01);
    void (*on_load_finished)(void *user_data, int32_t tab_id, gribble_load_result result);
    void (*on_history_changed)(void *user_data, int32_t tab_id, gribble_history_state state);
    void (*on_favicon_changed)(void *user_data, int32_t tab_id,
                               const uint8_t *rgba, int32_t width, int32_t height);
    /* Tab list snapshot after any structural change. `tabs` is only valid
     * during the callback. Each gribble_tab_info carries its stack_id. */
    void (*on_tabs_changed)(void *user_data, const gribble_tab_info *tabs, int32_t count);
    /* Diagnostics for v1 (JS console, process death). */
    void (*on_page_message)(void *user_data, int32_t tab_id, int32_t level, const char *utf8);
    /* Stack list snapshot after any stack change (create, rename, collapse,
     * close, or tab assign/ungroup). `stacks` is only valid during the
     * callback. Appended after the v1 fields: sizeof(gribble_engine_callbacks)
     * grew; rebuild callers against this header. NULL-tolerant: the engine
     * never calls a NULL function pointer. The callbacks struct is copied at
     * gribble_engine_create; later mutation of the caller's struct is ignored. */
    void (*on_stacks_changed)(void *user_data, const gribble_stack_info *stacks, int32_t count);
} gribble_engine_callbacks;

/* ---- lifecycle ---- */

/* Create a browser engine instance. `user_agent_product` may be NULL.
 * Returns NULL on failure. */
GRIBBLE_API gribble_engine *gribble_engine_create(const gribble_engine_callbacks *callbacks,
                                                  const char *user_agent_product);

/* Destroy the engine. Invalidates every gribble_tab. Safe with NULL. */
GRIBBLE_API void gribble_engine_destroy(gribble_engine *engine);

/* Pump the engine's UI-side work. Call from the platform run loop
 * (CADisplayLink / Choreographer / QTimer) at ~60Hz, or call
 * `gribble_engine_set_auto_pump` before create. */
GRIBBLE_API void gribble_engine_pump(gribble_engine *engine);

GRIBBLE_API void gribble_engine_set_auto_pump(gribble_engine *engine, bool enabled);

/* ---- tabs ---- */

GRIBBLE_API gribble_tab *gribble_engine_new_tab(gribble_engine *engine, const char *url_utf8_or_null);
GRIBBLE_API bool gribble_engine_close_tab(gribble_engine *engine, int32_t tab_id);
GRIBBLE_API bool gribble_engine_select_tab(gribble_engine *engine, int32_t tab_id);
GRIBBLE_API int32_t gribble_engine_tab_count(gribble_engine *engine);
/* Copy up to max_tabs into out; returns number written. */
GRIBBLE_API int32_t gribble_engine_list_tabs(gribble_engine *engine, gribble_tab_info *out, int32_t max_tabs);

/* ---- tab stacks (mobile-simplified) ----
 *
 * Named stacks so phone/tablet UIs can group the tab list into sections.
 * Simplified from desktop LibWebView::TabModel: no nested parent stacks, no
 * window tiling, no pinned/keep-awake/last-active. Desktop's rename / collapse
 * / ungroup / move-into map onto the functions below.
 *
 * Ids: stack ids are positive int32 allocated from 1 upward, like tab ids.
 * 0 means "no stack" everywhere (gribble_tab_info.stack_id, and the stack_id
 * argument of gribble_engine_assign_tab_to_stack /
 * gribble_engine_new_tab_in_stack).
 *
 * color_index: 1-based into the Open Clank accent palette
 * (UI/Qt/OpenClankAccents.h `open_clank_accents`, 5 entries):
 *   1 = gold  #f6be48
 *   2 = cyan  #62c7e8
 *   3 = green #a8de53
 *   4 = coral #ff776e
 *   5 = pink  #ed6ab0
 * The C ABI carries only the index; the UI maps it to a color. 0 = unset: the
 * UI should then derive a palette slot from the stack id the way desktop
 * `open_clank_stack_color` does, i.e. ((stack_id - 1) % 5) + 1.
 * gribble_engine_create_stack normalizes the index: values < 0 become 0,
 * values > 5 wrap into 1..5 as ((color_index - 1) % 5) + 1.
 *
 * Empty stacks are allowed (a stack with tab_count 0 stays until closed).
 * Every function below returns false / 0 on a NULL engine, an unknown stack
 * id, or an unknown tab id (as documented per function).
 */

/* Create a stack. `name_utf8_or_null` may be NULL or empty (empty name is
 * stored; the UI shows a placeholder). `color_index` is normalized as above.
 * Returns the new stack id (positive), or 0 on failure. Fires
 * on_stacks_changed. */
GRIBBLE_API int32_t gribble_engine_create_stack(gribble_engine *engine,
                                                const char *name_utf8_or_null,
                                                int32_t color_index);

/* Rename a stack. `name_utf8` may be empty; NULL is treated as empty.
 * Returns false if the stack does not exist. Fires on_stacks_changed. */
GRIBBLE_API bool gribble_engine_rename_stack(gribble_engine *engine, int32_t stack_id,
                                             const char *name_utf8);

/* Collapse or expand a stack (UI presentation; membership is unchanged).
 * Returns false if the stack does not exist. Fires on_stacks_changed. */
GRIBBLE_API bool gribble_engine_set_stack_collapsed(gribble_engine *engine, int32_t stack_id,
                                                    bool collapsed);

/* Close a stack.
 *   ungroup_tabs = true:  every tab in the stack becomes unstacked
 *                         (stack_id = 0) and stays open; the stack is deleted.
 *                         This is desktop ungroup_stack + delete empty.
 *   ungroup_tabs = false: every tab in the stack is closed, then the stack is
 *                         deleted (close the whole group). Selection moves as
 *                         gribble_engine_close_tab does when needed.
 * Returns false if the stack does not exist. Fires on_tabs_changed and
 * on_stacks_changed. */
GRIBBLE_API bool gribble_engine_close_stack(gribble_engine *engine, int32_t stack_id,
                                            bool ungroup_tabs);

/* Move a tab into a stack. stack_id 0 clears membership (tab becomes
 * unstacked). Returns false if the tab does not exist or the non-zero
 * stack_id does not. Assigning a tab to the stack it is already in is a
 * successful no-op (callbacks still fire). Fires on_tabs_changed and
 * on_stacks_changed. */
GRIBBLE_API bool gribble_engine_assign_tab_to_stack(gribble_engine *engine, int32_t tab_id,
                                                    int32_t stack_id);

/* Copy up to max_stacks into out (creation order); returns number written. */
GRIBBLE_API int32_t gribble_engine_list_stacks(gribble_engine *engine,
                                               gribble_stack_info *out, int32_t max_stacks);

/* Create a new tab already inside `stack_id`. stack_id 0 = unstacked
 * (same as gribble_engine_new_tab). Returns NULL if the engine is NULL or a
 * non-zero stack_id is unknown. `url_utf8_or_null` behaves like
 * gribble_engine_new_tab. Fires on_tabs_changed (and on_stacks_changed when
 * stack_id is non-zero). */
GRIBBLE_API gribble_tab *gribble_engine_new_tab_in_stack(gribble_engine *engine, int32_t stack_id,
                                                         const char *url_utf8_or_null);

/* ---- navigation (tab_id addresses a live tab) ---- */

GRIBBLE_API bool gribble_tab_load(gribble_engine *engine, int32_t tab_id, const char *url_utf8);
GRIBBLE_API bool gribble_tab_reload(gribble_engine *engine, int32_t tab_id);
GRIBBLE_API bool gribble_tab_stop(gribble_engine *engine, int32_t tab_id);
GRIBBLE_API bool gribble_tab_back(gribble_engine *engine, int32_t tab_id);
GRIBBLE_API bool gribble_tab_forward(gribble_engine *engine, int32_t tab_id);

/* ---- find ---- */

GRIBBLE_API bool gribble_tab_find(gribble_engine *engine, int32_t tab_id, const char *query_utf8);
GRIBBLE_API bool gribble_tab_find_next(gribble_engine *engine, int32_t tab_id);
GRIBBLE_API bool gribble_tab_find_clear(gribble_engine *engine, int32_t tab_id);

/* Navigate to the previous match. False if no engine/tab/query. */
GRIBBLE_API bool gribble_tab_find_prev(gribble_engine *engine, int32_t tab_id);

/* Case-sensitive find. Returns false if engine/tab missing. */
GRIBBLE_API bool gribble_tab_set_find_case_sensitive(gribble_engine *engine, int32_t tab_id, bool case_sensitive);
GRIBBLE_API bool gribble_tab_find_case_sensitive(gribble_engine *engine, int32_t tab_id); /* query current flag */

/* ---- appearance / content ---- */

GRIBBLE_API void gribble_engine_set_desktop_mode(gribble_engine *engine, bool desktop);
GRIBBLE_API void gribble_engine_set_content_blocking(gribble_engine *engine, bool enabled);
GRIBBLE_API bool gribble_engine_content_blocking_enabled(gribble_engine *engine);

/* ---- viewport (CSS pixels) ---- */

GRIBBLE_API void gribble_tab_set_viewport(gribble_engine *engine, int32_t tab_id,
                                          int32_t width_css, int32_t height_css,
                                          double device_pixel_ratio);

/* ---- version ---- */

GRIBBLE_API const char *gribble_engine_version(void); /* static string */

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* GRIBBLE_ENGINE_H */
