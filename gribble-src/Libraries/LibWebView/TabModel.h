/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/Badge.h>
#include <AK/HashMap.h>
#include <AK/Optional.h>
#include <AK/RefCounted.h>
#include <AK/RefPtr.h>
#include <AK/Time.h>
#include <AK/Variant.h>
#include <AK/Vector.h>
#include <LibURL/URL.h>
#include <LibWebView/Export.h>
#include <LibWebView/SessionIds.h>

namespace WebView {


struct StackId {
    i64 value { 0 };
    bool operator==(StackId const&) const = default;
};

struct ModelItemId {
    enum class Kind : u8 { Tab,
        Stack };
    Kind kind { Kind::Tab };
    i64 value { 0 };

    static ModelItemId tab(SessionTabId id) { return { Kind::Tab, id }; }
    static ModelItemId stack(StackId id) { return { Kind::Stack, id.value }; }
    bool operator==(ModelItemId const&) const = default;
};

enum class TabLifecycle : u8 { Dormant,
    Loading,
    Live,
    Hibernating,
    Hibernated,
    Failed };

struct TabModelRecord {
    SessionTabId id { 0 };
    SessionWindowId window_id { 0 };
    Optional<StackId> parent_stack {};
    String title {};
    URL::URL url {};
    bool pinned { false };
    bool keep_awake { false };
    bool muted { false };
    TabLifecycle lifecycle { TabLifecycle::Dormant };
    u64 generation { 0 };
    UnixDateTime last_active {};
    // A user-facing tab label, distinct from the document title. Empty means use title.
    Optional<String> display_title_override {};
};

struct TabModelStack {
    StackId id {};
    SessionWindowId window_id { 0 };
    Optional<StackId> parent_stack {};
    String name {};
    String color {};
    bool collapsed { false };
    bool keep_awake { false };
    Optional<SessionTabId> last_active_tab {};
    size_t descendant_count { 0 };
    bool pinned { false };
};

struct TabModelDelta {
    u64 revision { 0 };
    Vector<ModelItemId> inserted;
    Vector<ModelItemId> removed;
    Vector<ModelItemId> moved;
    Vector<ModelItemId> updated;
};

struct TabModelChildPage {
    Vector<ModelItemId> items;
    bool has_more { false };
};

struct TabLifecycleCounts {
    size_t logical_tab_count { 0 };
    size_t dormant_tab_count { 0 };
    size_t loading_tab_count { 0 };
    size_t live_tab_count { 0 };
    size_t hibernating_tab_count { 0 };
    size_t hibernated_tab_count { 0 };
    size_t failed_tab_count { 0 };
    size_t stack_count { 0 };
};

class WEBVIEW_API TabModel {
public:
    using ChangeCallback = Function<void(TabModelDelta const&)>;
    using ChangeObserverId = u64;

    TabModel() = default;
    TabModel(TabModel const&) = delete;
    TabModel& operator=(TabModel const&) = delete;
    TabModel(TabModel&&) = default;
    TabModel& operator=(TabModel&&) = default;
    void set_change_callback(ChangeCallback callback);
    ErrorOr<ChangeObserverId> add_change_observer(ChangeCallback);
    void remove_change_observer(ChangeObserverId);

    ErrorOr<void> insert_tab(TabModelRecord);
    ErrorOr<void> insert_tabs(Vector<TabModelRecord>);
    ErrorOr<void> insert_tree(Vector<Variant<TabModelStack, TabModelRecord>>);
    ErrorOr<void> create_stack(TabModelStack);
    ErrorOr<void> create_stack_with_tabs(TabModelStack, Vector<SessionTabId> ordered_tab_ids);
    ErrorOr<void> create_stack_with_dragged_tab(TabModelStack, SessionTabId target_tab_id, Vector<SessionTabId> dragged_tab_ids);
    ErrorOr<void> set_tab_metadata(SessionTabId, String title, URL::URL);
    ErrorOr<void> set_display_title_override(SessionTabId, Optional<String>);
    ErrorOr<void> set_muted(SessionTabId, bool);
    ErrorOr<void> set_pinned(SessionTabId, bool);
    ErrorOr<void> set_item_pinned(ModelItemId, bool, Optional<size_t> position = {});
    bool is_pinned(ModelItemId) const;
    ErrorOr<void> set_keep_awake(ModelItemId, bool);
    ErrorOr<void> restore_window_state(SessionWindowId, Optional<SessionTabId> selected, Optional<SessionTabId> active);
    ErrorOr<void> restore_stack_last_active(StackId, Optional<SessionTabId>);
    ErrorOr<void> move_items(Vector<ModelItemId> const&, SessionWindowId, Optional<StackId>, size_t index, bool include_pinned = false);
    ErrorOr<void> reorder(ModelItemId, size_t index);
    ErrorOr<void> rename_stack(StackId, String name, String color);
    ErrorOr<void> set_collapsed(StackId, bool);
    ErrorOr<bool> set_collapsed_for_window(SessionWindowId, bool);
    ErrorOr<void> ungroup_stack(StackId);
    ErrorOr<Vector<TabModelRecord>> close_snapshot(Vector<SessionTabId> const&);
    ErrorOr<void> select_tab(SessionTabId);
    ErrorOr<void> activate_tab(SessionTabId);
    ErrorOr<void> update_lifecycle(SessionTabId, TabLifecycle, u64 expected_generation, u64 new_generation);

    TabModelRecord const* tab(SessionTabId) const;
    TabModelStack const* stack(StackId) const;
    Vector<ModelItemId> children(SessionWindowId, Optional<StackId> = {}) const;
    TabModelChildPage children_page(SessionWindowId, Optional<StackId>, size_t offset, size_t limit) const;
    size_t child_count(SessionWindowId, Optional<StackId> = {}) const;
    ErrorOr<Optional<SessionTabId>> preferred_descendant(StackId, size_t traversal_limit) const;
    Optional<SessionTabId> selected_tab(SessionWindowId) const;
    Optional<SessionTabId> active_tab(SessionWindowId) const;
    size_t tab_count() const { return m_tabs.size(); }
    size_t stack_count() const { return m_stacks.size(); }
    TabLifecycleCounts lifecycle_counts() const;
    u64 revision() const { return m_revision; }
    size_t descendant_count(StackId) const;

private:
    struct ChangeObserverEntry : RefCounted<ChangeObserverEntry> {
        explicit ChangeObserverEntry(ChangeCallback callback)
            : callback(move(callback))
        {
        }
        ChangeCallback callback;
    };

    bool parent_is_valid(SessionWindowId, Optional<StackId>, Optional<StackId> ignored = {}) const;
    bool is_descendant_stack(StackId candidate, StackId ancestor) const;
    Vector<StackId> ancestors(Optional<StackId>) const;
    Vector<ModelItemId>& mutable_children(SessionWindowId, Optional<StackId>);
    void adjust_ancestor_counts(Optional<StackId>, i64 delta);
    void set_subtree_window(ModelItemId, SessionWindowId);
    void repair_last_active(SessionTabId);
    void notify_change(TabModelDelta&&);
    static Error invalid_input();

    HashMap<SessionTabId, TabModelRecord> m_tabs;
    HashMap<i64, TabModelStack> m_stacks;
    HashMap<SessionWindowId, Vector<ModelItemId>> m_windows;
    HashMap<i64, Vector<ModelItemId>> m_children_by_stack;
    HashMap<SessionWindowId, SessionTabId> m_selected_tabs;
    HashMap<SessionWindowId, SessionTabId> m_active_tabs;
    u64 m_revision { 0 };
    RefPtr<ChangeObserverEntry> m_on_change;
    HashMap<ChangeObserverId, NonnullRefPtr<ChangeObserverEntry>> m_change_observers;
    Vector<ChangeObserverId> m_change_observer_order;
    Vector<TabModelDelta> m_pending_deltas;
    size_t m_next_pending_delta_index { 0 };
    ChangeObserverId m_next_change_observer_id { 1 };
    bool m_is_dispatching_changes { false };
};

}

namespace AK {

template<>
struct Traits<WebView::StackId> : public DefaultTraits<WebView::StackId> {
    static unsigned hash(WebView::StackId const& id)
    {
        return Traits<i64>::hash(id.value);
    }
};

}
