// GribbleEngineStub.cpp
//
// v1 engine facade used by the mobile UIs before LibWebView is linked.
// It owns a tiny in-process tab model, paints nothing into a surface, and
// fires the same callbacks the real engine will. UI code must not depend on
// stub-only behavior beyond "loads a URL string and reports title/url".
//
// Quiet, no missing info: this is a stub. It does not render web pages.

#include "GribbleEngine.h"

#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace {

struct Tab {
    int32_t id { 0 };
    std::string title {};
    std::string url {};
    bool can_go_back { false };
    bool can_go_forward { false };
    bool is_loading { false };
    bool is_private { false };
    double progress { 0.0 };
    int32_t width_css { 390 };
    int32_t height_css { 844 };
    double dpr { 2.0 };
    std::string find_query {};
    bool find_case_sensitive { false };
    int32_t stack_id { 0 }; /* 0 = no stack; see GribbleEngine.h "tab stacks" */
};

struct Stack {
    int32_t id { 0 };
    std::string name {};
    int32_t color_index { 0 }; /* 1-based Open Clank accent; 0 = unset */
    bool collapsed { false };
};

// Normalize color_index per GribbleEngine.h: < 0 -> 0 (unset);
// > 5 wraps into 1..5 as ((color_index - 1) % 5) + 1.
static int32_t normalize_color_index(int32_t color_index)
{
    if (color_index < 0)
        return 0;
    if (color_index == 0)
        return 0;
    return ((color_index - 1) % 5) + 1;
}

static void fill_tab_info(gribble_tab_info &info, Tab const &t)
{
    info = gribble_tab_info {};
    info.id = t.id;
    std::strncpy(info.title, t.title.c_str(), sizeof(info.title) - 1);
    std::strncpy(info.url, t.url.c_str(), sizeof(info.url) - 1);
    info.can_go_back = t.can_go_back;
    info.can_go_forward = t.can_go_forward;
    info.is_loading = t.is_loading;
    info.is_private = t.is_private;
    info.stack_id = t.stack_id;
}

static void fill_stack_info(gribble_stack_info &info, Stack const &s, int32_t tab_count)
{
    info = gribble_stack_info {};
    info.id = s.id;
    std::strncpy(info.name, s.name.c_str(), sizeof(info.name) - 1);
    info.color_index = s.color_index;
    info.collapsed = s.collapsed;
    info.tab_count = tab_count;
}

struct EngineImpl {
    gribble_engine_callbacks callbacks {};
    std::mutex mutex;
    std::vector<std::unique_ptr<Tab>> tabs;
    std::vector<Stack> stacks;
    int32_t next_tab_id { 1 };
    int32_t next_stack_id { 1 };
    int32_t selected_tab_id { 0 };
    std::atomic<bool> auto_pump { false };
    std::atomic<bool> destroyed { false };
    bool desktop_mode { false };
    bool content_blocking { true };
    std::string product { "GribbleMobile" };

    void emit_title(Tab const& tab)
    {
        if (callbacks.on_title_changed)
            callbacks.on_title_changed(callbacks.user_data, tab.id, tab.title.c_str());
    }
    void emit_url(Tab const& tab)
    {
        if (callbacks.on_url_changed)
            callbacks.on_url_changed(callbacks.user_data, tab.id, tab.url.c_str());
    }
    void emit_progress(Tab const& tab)
    {
        if (callbacks.on_load_progress)
            callbacks.on_load_progress(callbacks.user_data, tab.id, tab.progress);
    }
    void emit_finished(Tab const& tab, gribble_load_result result)
    {
        if (callbacks.on_load_finished)
            callbacks.on_load_finished(callbacks.user_data, tab.id, result);
    }
    void emit_history(Tab const& tab)
    {
        if (callbacks.on_history_changed) {
            gribble_history_state s { tab.can_go_back, tab.can_go_forward };
            callbacks.on_history_changed(callbacks.user_data, tab.id, s);
        }
    }
    void emit_tabs()
    {
        if (!callbacks.on_tabs_changed)
            return;
        std::vector<gribble_tab_info> snap;
        snap.reserve(tabs.size());
        for (auto const& t : tabs) {
            gribble_tab_info info {};
            fill_tab_info(info, *t);
            snap.push_back(info);
        }
        callbacks.on_tabs_changed(callbacks.user_data, snap.data(), (int32_t)snap.size());
    }
    void emit_stacks()
    {
        if (!callbacks.on_stacks_changed)
            return;
        std::vector<gribble_stack_info> snap;
        snap.reserve(stacks.size());
        for (auto const& s : stacks) {
            gribble_stack_info info {};
            fill_stack_info(info, s, tab_count_in_stack(s.id));
            snap.push_back(info);
        }
        callbacks.on_stacks_changed(callbacks.user_data, snap.data(), (int32_t)snap.size());
    }

    Tab *find(int32_t id)
    {
        for (auto const& t : tabs) {
            if (t->id == id)
                return t.get();
        }
        return nullptr;
    }

    Stack *find_stack(int32_t id)
    {
        if (id <= 0)
            return nullptr;
        for (auto& s : stacks) {
            if (s.id == id)
                return &s;
        }
        return nullptr;
    }

    int32_t tab_count_in_stack(int32_t stack_id) const
    {
        int32_t n = 0;
        for (auto const& t : tabs) {
            if (t->stack_id == stack_id)
                ++n;
        }
        return n;
    }

    // Stub "navigation": synthesizes a short load so UIs can show progress.
    void start_load(Tab &tab, std::string url)
    {
        tab.url = std::move(url);
        tab.is_loading = true;
        tab.progress = 0.05;
        tab.title = "Loading…";
        emit_tabs();
        emit_url(tab);
        emit_progress(tab);
        emit_title(tab);

        // Synchronous completion keeps the stub deterministic for UI tests.
        tab.progress = 1.0;
        tab.is_loading = false;
        if (tab.url.empty()) {
            emit_finished(tab, GRIBBLE_LOAD_FAILED_BAD_URL);
            return;
        }
        // Crude title from the last path segment / host.
        std::string title = tab.url;
        auto scheme = title.find("://");
        if (scheme != std::string::npos) {
            auto host_start = scheme + 3;
            auto path = title.find('/', host_start);
            title = (path == std::string::npos) ? title.substr(host_start)
                                                : title.substr(host_start, path - host_start);
        }
        if (title.empty())
            title = "New tab";
        tab.title = title;
        emit_progress(tab);
        emit_title(tab);
        emit_history(tab);
        emit_finished(tab, GRIBBLE_LOAD_OK);
        emit_tabs();
    }
};

// gribble_engine is the public opaque type; alias to impl.
static_assert(sizeof(EngineImpl) > 0, "impl");

} // namespace

// The public opaque pointer is the impl object itself.
struct gribble_engine : EngineImpl {};

static Tab *tab_of(gribble_engine *engine, int32_t id)
{
    return engine ? engine->find(id) : nullptr;
}

extern "C" {

gribble_engine *gribble_engine_create(const gribble_engine_callbacks *callbacks,
                                      const char *user_agent_product)
{
    auto *engine = new gribble_engine();
    if (callbacks)
        engine->callbacks = *callbacks;
    if (user_agent_product && *user_agent_product)
        engine->product = user_agent_product;
    engine->emit_tabs();
    engine->emit_stacks();
    return engine;
}

void gribble_engine_destroy(gribble_engine *engine)
{
    if (!engine)
        return;
    engine->destroyed = true;
    delete engine;
}

void gribble_engine_pump(gribble_engine *engine)
{
    (void)engine;
    // Stub has no async work. Real engine will service IPC / compositor here.
}

void gribble_engine_set_auto_pump(gribble_engine *engine, bool enabled)
{
    if (engine)
        engine->auto_pump = enabled;
}

gribble_tab *gribble_engine_new_tab(gribble_engine *engine, const char *url_utf8_or_null)
{
    return gribble_engine_new_tab_in_stack(engine, 0, url_utf8_or_null);
}

gribble_tab *gribble_engine_new_tab_in_stack(gribble_engine *engine, int32_t stack_id,
                                            const char *url_utf8_or_null)
{
    if (!engine)
        return nullptr;
    if (stack_id != 0 && !engine->find_stack(stack_id))
        return nullptr;
    auto tab = std::make_unique<Tab>();
    tab->id = engine->next_tab_id++;
    tab->url = url_utf8_or_null ? url_utf8_or_null : "";
    tab->stack_id = stack_id;
    Tab *raw = tab.get();
    engine->tabs.push_back(std::move(tab));
    engine->selected_tab_id = raw->id;
    engine->emit_tabs();
    if (stack_id != 0)
        engine->emit_stacks();
    if (!raw->url.empty())
        engine->start_load(*raw, raw->url);
    else {
        raw->title = "New tab";
        engine->emit_title(*raw);
        engine->emit_tabs();
    }
    return reinterpret_cast<gribble_tab *>(raw);
}

bool gribble_engine_close_tab(gribble_engine *engine, int32_t tab_id)
{
    if (!engine)
        return false;
    auto &tabs = engine->tabs;
    for (size_t i = 0; i < tabs.size(); ++i) {
        if (tabs[i]->id == tab_id) {
            int32_t stack_id = tabs[i]->stack_id;
            tabs.erase(tabs.begin() + (long)i);
            if (engine->selected_tab_id == tab_id && !tabs.empty())
                engine->selected_tab_id = tabs.front()->id;
            engine->emit_tabs();
            if (stack_id != 0)
                engine->emit_stacks();
            return true;
        }
    }
    return false;
}

bool gribble_engine_select_tab(gribble_engine *engine, int32_t tab_id)
{
    if (!engine)
        return false;
    if (!engine->find(tab_id))
        return false;
    engine->selected_tab_id = tab_id;
    engine->emit_tabs();
    return true;
}

int32_t gribble_engine_tab_count(gribble_engine *engine)
{
    return engine ? (int32_t)engine->tabs.size() : 0;
}

int32_t gribble_engine_list_tabs(gribble_engine *engine, gribble_tab_info *out, int32_t max_tabs)
{
    if (!engine || !out || max_tabs <= 0)
        return 0;
    int32_t n = 0;
    for (auto const& t : engine->tabs) {
        if (n >= max_tabs)
            break;
        fill_tab_info(out[n], *t);
        ++n;
    }
    return n;
}

int32_t gribble_engine_create_stack(gribble_engine *engine,
                                    const char *name_utf8_or_null,
                                    int32_t color_index)
{
    if (!engine)
        return 0;
    Stack s;
    s.id = engine->next_stack_id++;
    s.name = name_utf8_or_null ? name_utf8_or_null : "";
    s.color_index = normalize_color_index(color_index);
    s.collapsed = false;
    engine->stacks.push_back(std::move(s));
    engine->emit_stacks();
    return engine->stacks.back().id;
}

bool gribble_engine_rename_stack(gribble_engine *engine, int32_t stack_id, const char *name_utf8)
{
    if (!engine)
        return false;
    auto *s = engine->find_stack(stack_id);
    if (!s)
        return false;
    s->name = name_utf8 ? name_utf8 : "";
    engine->emit_stacks();
    return true;
}

bool gribble_engine_set_stack_collapsed(gribble_engine *engine, int32_t stack_id, bool collapsed)
{
    if (!engine)
        return false;
    auto *s = engine->find_stack(stack_id);
    if (!s)
        return false;
    s->collapsed = collapsed;
    engine->emit_stacks();
    return true;
}

bool gribble_engine_close_stack(gribble_engine *engine, int32_t stack_id, bool ungroup_tabs)
{
    if (!engine)
        return false;
    auto &stacks = engine->stacks;
    size_t si = 0;
    bool found = false;
    for (; si < stacks.size(); ++si) {
        if (stacks[si].id == stack_id) {
            found = true;
            break;
        }
    }
    if (!found)
        return false;

    auto &tabs = engine->tabs;
    if (ungroup_tabs) {
        for (auto& t : tabs) {
            if (t->stack_id == stack_id)
                t->stack_id = 0;
        }
    } else {
        for (size_t i = tabs.size(); i-- > 0;) {
            if (tabs[i]->stack_id != stack_id)
                continue;
            int32_t tab_id = tabs[i]->id;
            tabs.erase(tabs.begin() + (long)i);
            if (engine->selected_tab_id == tab_id) {
                if (!tabs.empty())
                    engine->selected_tab_id = tabs.front()->id;
                else
                    engine->selected_tab_id = 0;
            }
        }
    }
    stacks.erase(stacks.begin() + (long)si);
    engine->emit_tabs();
    engine->emit_stacks();
    return true;
}

bool gribble_engine_assign_tab_to_stack(gribble_engine *engine, int32_t tab_id, int32_t stack_id)
{
    if (!engine)
        return false;
    auto *tab = engine->find(tab_id);
    if (!tab)
        return false;
    if (stack_id != 0 && !engine->find_stack(stack_id))
        return false;
    tab->stack_id = stack_id;
    engine->emit_tabs();
    engine->emit_stacks();
    return true;
}

int32_t gribble_engine_list_stacks(gribble_engine *engine,
                                   gribble_stack_info *out, int32_t max_stacks)
{
    if (!engine || !out || max_stacks <= 0)
        return 0;
    int32_t n = 0;
    for (auto const& s : engine->stacks) {
        if (n >= max_stacks)
            break;
        fill_stack_info(out[n], s, engine->tab_count_in_stack(s.id));
        ++n;
    }
    return n;
}

bool gribble_tab_load(gribble_engine *engine, int32_t tab_id, const char *url_utf8)
{
    if (!engine || !url_utf8)
        return false;
    auto *tab = tab_of(engine, tab_id);
    if (!tab)
        return false;
    engine->start_load(*tab, url_utf8);
    return true;
}

bool gribble_tab_reload(gribble_engine *engine, int32_t tab_id)
{
    if (!engine)
        return false;
    auto *tab = tab_of(engine, tab_id);
    if (!tab)
        return false;
    engine->start_load(*tab, tab->url);
    return true;
}

bool gribble_tab_stop(gribble_engine *engine, int32_t tab_id)
{
    if (!engine)
        return false;
    auto *tab = tab_of(engine, tab_id);
    if (!tab || !tab->is_loading)
        return false;
    tab->is_loading = false;
    engine->emit_finished(*tab, GRIBBLE_LOAD_CANCELLED);
    engine->emit_tabs();
    return true;
}

bool gribble_tab_back(gribble_engine *engine, int32_t tab_id)
{
    if (!engine)
        return false;
    auto *tab = tab_of(engine, tab_id);
    if (!tab || !tab->can_go_back)
        return false;
    tab->can_go_forward = true;
    tab->can_go_back = false;
    engine->emit_history(*tab);
    engine->emit_tabs();
    return true;
}

bool gribble_tab_forward(gribble_engine *engine, int32_t tab_id)
{
    if (!engine)
        return false;
    auto *tab = tab_of(engine, tab_id);
    if (!tab || !tab->can_go_forward)
        return false;
    tab->can_go_back = true;
    tab->can_go_forward = false;
    engine->emit_history(*tab);
    engine->emit_tabs();
    return true;
}

bool gribble_tab_find(gribble_engine *engine, int32_t tab_id, const char *query_utf8)
{
    if (!engine)
        return false;
    auto *tab = tab_of(engine, tab_id);
    if (!tab)
        return false;
    tab->find_query = query_utf8 ? query_utf8 : "";
    return true;
}

bool gribble_tab_find_next(gribble_engine *engine, int32_t tab_id)
{
    return engine != nullptr && tab_of(engine, tab_id) != nullptr;
}

bool gribble_tab_find_clear(gribble_engine *engine, int32_t tab_id)
{
    if (!engine)
        return false;
    auto *tab = tab_of(engine, tab_id);
    if (!tab)
        return false;
    tab->find_query.clear();
    return true;
}

// find_prev: false if no engine/tab/query (GribbleEngine.h). The stub stores
// the query but paints nothing and therefore has no matches to step through;
// with a query set both find_next and find_prev are no-ops that report success.
// "Wraps the other direction" only differs from find_next when a page has
// real matches, which the stub never does.
bool gribble_tab_find_prev(gribble_engine *engine, int32_t tab_id)
{
    if (!engine)
        return false;
    auto *tab = tab_of(engine, tab_id);
    if (!tab)
        return false;
    return !tab->find_query.empty();
}

bool gribble_tab_set_find_case_sensitive(gribble_engine *engine, int32_t tab_id, bool case_sensitive)
{
    if (!engine)
        return false;
    auto *tab = tab_of(engine, tab_id);
    if (!tab)
        return false;
    tab->find_case_sensitive = case_sensitive;
    return true;
}

// Returns the tab's flag; false when engine/tab is missing (indistinguishable
// from "flag is false" — callers that care check the tab exists first).
bool gribble_tab_find_case_sensitive(gribble_engine *engine, int32_t tab_id)
{
    if (!engine)
        return false;
    auto *tab = tab_of(engine, tab_id);
    if (!tab)
        return false;
    return tab->find_case_sensitive;
}

void gribble_engine_set_desktop_mode(gribble_engine *engine, bool desktop)
{
    if (engine)
        engine->desktop_mode = desktop;
}

void gribble_engine_set_content_blocking(gribble_engine *engine, bool enabled)
{
    if (engine)
        engine->content_blocking = enabled;
}

bool gribble_engine_content_blocking_enabled(gribble_engine *engine)
{
    return engine ? engine->content_blocking : true;
}

void gribble_tab_set_viewport(gribble_engine *engine, int32_t tab_id,
                              int32_t width_css, int32_t height_css,
                              double device_pixel_ratio)
{
    if (!engine)
        return;
    auto *tab = tab_of(engine, tab_id);
    if (!tab)
        return;
    tab->width_css = width_css;
    tab->height_css = height_css;
    tab->dpr = device_pixel_ratio;
}

const char *gribble_engine_version(void)
{
    return "gribble-mobile-stub/0.1.0";
}

} // extern "C"
