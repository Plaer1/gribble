// Host smoke test for the mobile engine C ABI (stub today, LibWebView later).
// Builds on macOS / Linux; no iOS SDK required.
//
// Quiet, no missing info: this only checks the C API contract the Swift/Kotlin
// shells rely on. It does not render pages.

#include "GribbleEngine.h"

#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

static std::string g_title;
static std::string g_url;
static std::vector<gribble_tab_info> g_tabs;
static std::vector<gribble_stack_info> g_stacks;
static int g_stacks_changed_count = 0;

static void on_title(void *, int32_t, char const *title)
{
    g_title = title ? title : "";
}

static void on_url(void *, int32_t, char const *url)
{
    g_url = url ? url : "";
}

static void on_tabs(void *, gribble_tab_info const *tabs, int32_t count)
{
    g_tabs.clear();
    if (!tabs || count <= 0)
        return;
    for (int32_t i = 0; i < count; ++i)
        g_tabs.push_back(tabs[i]);
}

static void on_stacks(void *, gribble_stack_info const *stacks, int32_t count)
{
    ++g_stacks_changed_count;
    g_stacks.clear();
    if (!stacks || count <= 0)
        return;
    for (int32_t i = 0; i < count; ++i)
        g_stacks.push_back(stacks[i]);
}

static gribble_tab_info const *tab_by_id(int32_t id)
{
    for (auto const& t : g_tabs) {
        if (t.id == id)
            return &t;
    }
    return nullptr;
}

static gribble_stack_info const *stack_by_id(int32_t id)
{
    for (auto const& s : g_stacks) {
        if (s.id == id)
            return &s;
    }
    return nullptr;
}

int main()
{
    char const *version = gribble_engine_version();
    assert(version != nullptr);
    std::printf("version: %s\n", version);

    gribble_engine_callbacks cb {};
    cb.user_data = nullptr;
    cb.on_title_changed = on_title;
    cb.on_url_changed = on_url;
    cb.on_tabs_changed = on_tabs;
    cb.on_stacks_changed = on_stacks;

    gribble_engine *engine = gribble_engine_create(&cb, "GribbleHostSmoke/0.1.0");
    assert(engine != nullptr);
    assert(g_stacks_changed_count == 1);
    assert(g_stacks.empty());

    // ---- v1 behaviors: tabs, load, list, close ----

    gribble_tab *tab = gribble_engine_new_tab(engine, "https://example.com/");
    assert(tab != nullptr);
    assert(gribble_engine_tab_count(engine) == 1);
    assert(!g_tabs.empty());
    assert(g_tabs[0].id != 0);
    assert(g_tabs[0].stack_id == 0);

    int32_t tab_id = g_tabs[0].id;
    assert(gribble_tab_load(engine, tab_id, "https://example.org/"));
    assert(gribble_engine_select_tab(engine, tab_id));
    gribble_tab_set_viewport(engine, tab_id, 390, 844, 2.0);

    gribble_engine_set_content_blocking(engine, true);
    assert(gribble_engine_content_blocking_enabled(engine));
    gribble_engine_set_desktop_mode(engine, true);
    gribble_engine_set_desktop_mode(engine, false);

    gribble_tab_info listed[4] {};
    int32_t n = gribble_engine_list_tabs(engine, listed, 4);
    assert(n == 1);
    assert(std::strcmp(listed[0].url, "https://example.org/") == 0
        || std::strlen(listed[0].url) > 0);
    assert(listed[0].stack_id == 0);

    // ---- tab stacks: create two stacks ----

    int32_t work = gribble_engine_create_stack(engine, "Work", 1);
    int32_t play = gribble_engine_create_stack(engine, "Play", 2);
    assert(work > 0);
    assert(play > 0);
    assert(work != play);
    assert(g_stacks_changed_count == 3);

    // NULL name + 0 color_index -> empty name, unset color (0).
    int32_t bare = gribble_engine_create_stack(engine, nullptr, 0);
    assert(bare > 0);
    // color_index > 5 wraps into 1..5: 7 -> ((7-1)%5)+1 = 2.
    int32_t wrapped = gribble_engine_create_stack(engine, "Wrapped", 7);
    assert(wrapped > 0);

    gribble_stack_info stacks[8] {};
    n = gribble_engine_list_stacks(engine, stacks, 8);
    assert(n == 4);
    assert(g_stacks_changed_count == 5);
    gribble_stack_info const *s = stack_by_id(bare);
    assert(s != nullptr);
    assert(std::strcmp(s->name, "") == 0);
    assert(s->color_index == 0);
    assert(s->collapsed == false);
    assert(s->tab_count == 0);
    s = stack_by_id(wrapped);
    assert(s != nullptr);
    assert(s->color_index == 2);
    s = stack_by_id(work);
    assert(s != nullptr);
    assert(std::strcmp(s->name, "Work") == 0);
    assert(s->color_index == 1);

    // new_tab_in_stack: one tab starts in Work, one unstacked then assigned to Play.
    gribble_tab *work_tab = gribble_engine_new_tab_in_stack(engine, work, "https://work.example/");
    assert(work_tab != nullptr);
    gribble_tab *play_tab = gribble_engine_new_tab(engine, "https://play.example/");
    assert(play_tab != nullptr);
    assert(gribble_engine_tab_count(engine) == 3);

    // list_tabs carries stack_id.
    n = gribble_engine_list_tabs(engine, listed, 4);
    assert(n == 3);
    {
        gribble_tab_info const *ti = nullptr;
        for (int32_t i = 0; i < n; ++i) {
            if (std::strcmp(listed[i].url, "https://work.example/") == 0)
                ti = &listed[i];
        }
        assert(ti != nullptr);
        assert(ti->stack_id == work);
        for (int32_t i = 0; i < n; ++i) {
            if (std::strcmp(listed[i].url, "https://play.example/") == 0)
                ti = &listed[i];
        }
        assert(ti != nullptr);
        assert(ti->stack_id == 0);
        for (int32_t i = 0; i < n; ++i) {
            if (std::strcmp(listed[i].url, "https://example.org/") == 0)
                ti = &listed[i];
        }
        assert(ti != nullptr);
        assert(ti->stack_id == 0);
    }

    // assign play_tab -> Play; list_stacks tab_count follows.
    int32_t play_tab_id = 0;
    {
        gribble_tab_info const *ti = nullptr;
        for (int32_t i = 0; i < n; ++i) {
            if (std::strcmp(listed[i].url, "https://play.example/") == 0)
                ti = &listed[i];
        }
        assert(ti != nullptr);
        play_tab_id = ti->id;
    }
    assert(gribble_engine_assign_tab_to_stack(engine, play_tab_id, play));
    assert(g_stacks_changed_count > 5);
    n = gribble_engine_list_stacks(engine, stacks, 8);
    assert(n == 4);
    s = stack_by_id(play);
    assert(s != nullptr);
    assert(s->tab_count == 1);
    s = stack_by_id(work);
    assert(s != nullptr);
    assert(s->tab_count == 1);
    {
        gribble_tab_info const *ti = tab_by_id(play_tab_id);
        assert(ti != nullptr);
        assert(ti->stack_id == play);
    }

    // rename + collapse.
    assert(gribble_engine_rename_stack(engine, work, "Deep Work"));
    assert(gribble_engine_set_stack_collapsed(engine, work, true));
    n = gribble_engine_list_stacks(engine, stacks, 8);
    assert(n == 4);
    s = stack_by_id(work);
    assert(s != nullptr);
    assert(std::strcmp(s->name, "Deep Work") == 0);
    assert(s->collapsed == true);

    // Unknown ids: false / 0.
    assert(!gribble_engine_rename_stack(engine, 9999, "Nope"));
    assert(!gribble_engine_set_stack_collapsed(engine, 9999, true));
    assert(!gribble_engine_assign_tab_to_stack(engine, 9999, play));
    assert(!gribble_engine_assign_tab_to_stack(engine, play_tab_id, 9999));
    assert(gribble_engine_new_tab_in_stack(engine, 9999, nullptr) == nullptr);
    assert(!gribble_engine_close_stack(engine, 9999, true));

    // assign clear (stack_id 0): membership goes away, stack stays (empty allowed).
    assert(gribble_engine_assign_tab_to_stack(engine, play_tab_id, 0));
    n = gribble_engine_list_stacks(engine, stacks, 8);
    assert(n == 4);
    s = stack_by_id(play);
    assert(s != nullptr);
    assert(s->tab_count == 0);
    {
        gribble_tab_info const *ti = tab_by_id(play_tab_id);
        assert(ti != nullptr);
        assert(ti->stack_id == 0);
    }

    // assign back so close_stack(false) has a tab to close with the group.
    assert(gribble_engine_assign_tab_to_stack(engine, play_tab_id, play));
    int32_t work_tab_id = 0;
    n = gribble_engine_list_tabs(engine, listed, 4);
    assert(n == 3);
    for (int32_t i = 0; i < n; ++i) {
        if (std::strcmp(listed[i].url, "https://work.example/") == 0)
            work_tab_id = listed[i].id;
    }
    assert(work_tab_id != 0);

    // close_stack(ungroup=true): Play's tab survives unstacked; Play is deleted.
    assert(gribble_engine_close_stack(engine, play, true));
    n = gribble_engine_list_stacks(engine, stacks, 8);
    assert(n == 3);
    assert(stack_by_id(play) == nullptr);
    {
        gribble_tab_info const *ti = tab_by_id(play_tab_id);
        assert(ti != nullptr);
        assert(ti->stack_id == 0);
    }
    assert(gribble_engine_tab_count(engine) == 3);

    // close_stack(ungroup=false): Work's tab is closed with the stack.
    assert(gribble_engine_close_stack(engine, work, false));
    n = gribble_engine_list_stacks(engine, stacks, 8);
    assert(n == 2);
    assert(stack_by_id(work) == nullptr);
    assert(tab_by_id(work_tab_id) == nullptr);
    assert(gribble_engine_tab_count(engine) == 2);
    assert(gribble_engine_close_tab(engine, work_tab_id) == false);

    // new_tab_in_stack with stack_id 0 == new_tab (unstacked).
    gribble_tab *plain = gribble_engine_new_tab_in_stack(engine, 0, nullptr);
    assert(plain != nullptr);
    assert(gribble_engine_tab_count(engine) == 3);
    n = gribble_engine_list_tabs(engine, listed, 4);
    assert(n == 3);
    assert(listed[n - 1].stack_id == 0);

    // ---- find: prev + match-case (additive ABI) ----

    assert(gribble_tab_find(engine, tab_id, "needle"));
    assert(gribble_tab_find_prev(engine, tab_id));

    // find_prev: false if no engine/tab/query.
    assert(!gribble_tab_find_prev(nullptr, tab_id));
    assert(!gribble_tab_find_prev(engine, 9999));
    assert(gribble_tab_find_clear(engine, tab_id));
    assert(!gribble_tab_find_prev(engine, tab_id));
    assert(gribble_tab_find(engine, tab_id, "needle"));
    assert(gribble_tab_find_prev(engine, tab_id));

    // Match-case flag: defaults off; set/query round-trips; missing engine/tab -> false.
    assert(!gribble_tab_find_case_sensitive(engine, tab_id));
    assert(gribble_tab_set_find_case_sensitive(engine, tab_id, true));
    assert(gribble_tab_find_case_sensitive(engine, tab_id));
    assert(gribble_tab_set_find_case_sensitive(engine, tab_id, false));
    assert(!gribble_tab_find_case_sensitive(engine, tab_id));
    assert(!gribble_tab_set_find_case_sensitive(engine, 9999, true));
    assert(!gribble_tab_find_case_sensitive(engine, 9999));
    assert(!gribble_tab_set_find_case_sensitive(nullptr, tab_id, true));
    assert(!gribble_tab_find_case_sensitive(nullptr, tab_id));

    // ---- destroy is clean ----

    assert(gribble_engine_close_tab(engine, tab_id));
    assert(gribble_engine_close_tab(engine, play_tab_id));
    assert(gribble_engine_tab_count(engine) == 1);
    assert(gribble_engine_close_tab(engine, listed[n - 1].id));
    assert(gribble_engine_tab_count(engine) == 0);

    gribble_engine_destroy(engine);
    gribble_engine_destroy(nullptr);

    std::puts("gribble_engine_host_smoke: OK");
    return 0;
}
