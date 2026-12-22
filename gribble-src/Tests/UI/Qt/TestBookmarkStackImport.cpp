/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Random.h>
#include <AK/ScopeGuard.h>
#include <LibCore/Directory.h>
#include <LibCore/StandardPaths.h>
#include <LibDatabase/Database.h>
#include <LibFileSystem/FileSystem.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <UI/Qt/BookmarkStackImport.h>
#include <LibWebView/TabModelSnapshot.h>
#include <UI/Qt/SessionStore.h>

using namespace WebView;
using Ladybird::BookmarkItem;
using Ladybird::BookmarkStackImport;
using Ladybird::BookmarkStackPlan;
using Ladybird::SessionStore;

static URL::URL parse_url(StringView input)
{
    auto parsed = URL::Parser::basic_parse(input);
    VERIFY(parsed.has_value());
    return parsed.release_value();
}

static BookmarkItem bookmark(StringView id, StringView title, StringView url)
{
    return {
        .id = MUST(String::from_utf8(id)),
        .date_added = {},
        .last_modified = {},
        .data = BookmarkItem::Bookmark {
            .url = parse_url(url),
            .title = MUST(String::from_utf8(title)),
            .favicon_hash = {},
        },
    };
}

static BookmarkItem folder_item(StringView id, StringView title, Vector<BookmarkItem> children)
{
    return {
        .id = MUST(String::from_utf8(id)),
        .date_added = {},
        .last_modified = {},
        .data = BookmarkItem::Folder {
            .title = MUST(String::from_utf8(title)),
            .children = move(children),
        },
    };
}

class TemporarySessionStore {
public:
    TemporarySessionStore()
    {
        m_directory = ByteString::formatted("{}/ladybird-bookmark-stack-import-{}", Core::StandardPaths::tempfile_directory(), generate_random_uuid());
        MUST(Core::Directory::create(m_directory, Core::Directory::CreateDirectories::Yes));
        m_database = MUST(Database::Database::create(m_directory, "Sessions"sv, { .foreign_keys = Database::Database::ForeignKeys::Yes }));
        MUST(SessionStore::migrate_schema(*m_database.value()));
        m_store = MUST(SessionStore::create(*m_database.value()));
        m_window_id = MUST(m_store.value()->window_opened());
    }

    ~TemporarySessionStore()
    {
        m_store.clear();
        m_database.clear();
        MUST(FileSystem::remove(m_directory, FileSystem::RecursionMode::Allowed));
    }

    SessionStore& store() { return *m_store.value(); }
    Database::Database& database() { return *m_database.value(); }
    SessionWindowId window_id() const { return m_window_id; }

private:
    ByteString m_directory;
    Optional<NonnullRefPtr<Database::Database>> m_database;
    Optional<NonnullOwnPtr<SessionStore>> m_store;
    SessionWindowId m_window_id { 0 };
};

static i64 select_i64(Database::Database& database, StringView query)
{
    auto statement = MUST(database.prepare_statement(query));
    i64 value = -1;
    database.execute_statement(statement, [&](auto statement_id) -> ErrorOr<void> {
        value = database.result_column<i64>(statement_id, 0);
        return {};
    });
    return value;
}

static String encode_stack_snapshot(TabModel const& model, SessionStore const& store, SessionWindowId window_id)
{
    auto model_snapshot = MUST(TabModelSnapshot::capture(model, window_id));
    Vector<LogicalTabIdentity> identities;
    identities.ensure_capacity(model_snapshot.tabs.size());
    for (auto const& tab : model_snapshot.tabs) {
        auto identity = MUST(store.logical_tab_identity(tab.record.id));
        VERIFY(identity.has_value());
        identities.append(identity.release_value());
    }
    auto stack_snapshot = MUST(TabModelStackSnapshot::from_snapshot(model_snapshot, identities));
    return MUST(stack_snapshot.encode());
}

TEST_CASE(explicit_crash_recovery_reopens_original_grouped_window)
{
    for (auto policy : { Ladybird::SessionLaunchPolicy::None, Ladybird::SessionLaunchPolicy::PinnedOnly }) {
        TemporarySessionStore fixture;
        auto window = fixture.window_id();
        auto url = parse_url("https://same.test/"sv);
        TabModel model;
        Vector<SessionTabId> ids;
        for (int i = 0; i < 3; ++i) {
            auto id = MUST(fixture.store().tab_opened({ .window_id = window, .initial_url = url, .insertion_index = {} }));
            ids.append(id);
            MUST(model.insert_tab({ .id = id, .window_id = window, .url = url, .pinned = i == 0 }));
        }
        MUST(fixture.store().tab_pinned_changed(ids[0], true));
        MUST(model.create_stack_with_tabs({ .id = { 77 }, .window_id = window, .name = "Research"_string, .color = "#00bbff"_string, .collapsed = true }, { ids[1], ids[2] }));
        MUST(fixture.store().save_tab_model_stack_snapshot(window, encode_stack_snapshot(model, fixture.store(), window)));
        auto reopened = MUST(SessionStore::create(fixture.database(), policy));
        auto recovered = MUST(reopened->reopen_closed_window(window));
        ASSERT(recovered.has_value());
        EXPECT_EQ(recovered->window_id, window);
        auto encoded = MUST(reopened->load_tab_model_stack_snapshot(window));
        ASSERT(encoded.has_value());
        auto snapshot = MUST(TabModelStackSnapshot::decode(encoded->bytes_as_string_view()));
        auto order = MUST(snapshot.ordered_tab_ids());
        EXPECT_EQ(order.size(), policy == Ladybird::SessionLaunchPolicy::None ? 3uz : 2uz);
        ASSERT(order.size() == recovered->tabs.size());
        for (size_t i = 0; i < order.size(); ++i)
            EXPECT_EQ(order[i], recovered->tabs[i].tab_id);
        ASSERT(snapshot.stacks.size() == 1);
        EXPECT_EQ(snapshot.stacks.first().name, "Research"sv);
        EXPECT_EQ(snapshot.stacks.first().color, "#00bbff"sv);
        EXPECT(snapshot.stacks.first().collapsed);
        ASSERT(snapshot.stacks.first().children.size() == 2);
        EXPECT_EQ(snapshot.stacks.first().children[0], ModelItemId::tab(ids[1]));
        EXPECT_EQ(snapshot.stacks.first().children[1], ModelItemId::tab(ids[2]));
        EXPECT(!MUST(reopened->reopen_closed_window(window)).has_value());
    }
}

TEST_CASE(undo_window_close_preserves_grouped_tabs_and_identities)
{
    TemporarySessionStore persisted;
    auto transient = SessionStore::create();
    for (auto* store : { &persisted.store(), transient.ptr() }) {
        auto source = store->is_persistent() ? persisted.window_id() : MUST(store->window_opened());
        auto other = MUST(store->window_opened());
        auto url = parse_url("https://same.test/"sv);
        auto other_tab = MUST(store->tab_opened({ .window_id = other, .initial_url = url, .insertion_index = {} }));
        TabModel model;
        Vector<SessionTabId> ids;
        Vector<LogicalTabIdentity> identities;
        for (int i = 0; i < 3; ++i) {
            auto id = MUST(store->tab_opened({ .window_id = source, .initial_url = url, .insertion_index = {} }));
            ids.append(id);
            identities.append(MUST(store->logical_tab_identity(id)).release_value());
            MUST(model.insert_tab({ .id = id, .window_id = source, .url = url, .pinned = i == 0 }));
        }
        MUST(store->tab_pinned_changed(ids[0], true));
        MUST(model.create_stack_with_tabs({ .id = { 77 }, .window_id = source, .name = " "_string, .color = "#00bbff"_string, .collapsed = true }, { ids[1], ids[2] }));
        MUST(model.create_stack({ .id = { 78 }, .window_id = source, .parent_stack = StackId { 77 }, .name = "Nested"_string, .collapsed = true }));
        MUST(model.move_items({ ModelItemId::tab(ids[2]) }, source, StackId { 78 }, 0));
        MUST(model.set_display_title_override(ids[2], " "_string));
        MUST(model.restore_stack_last_active({ 78 }, ids[2]));
        auto encoded_stack = encode_stack_snapshot(model, *store, source);
        auto snapshot = MUST(TabModelStackSnapshot::decode(encoded_stack.bytes_as_string_view()));
        snapshot.tiling = TabModelStackSnapshotTiling {
            .focused_tab = ids[2],
            .nodes = {
                { .axis = TabModelStackSnapshotTileAxis::Horizontal, .ratio_basis_points = 3850, .first_child = 1, .second_child = 2 },
                { .tab = ids[0] },
                { .tab = ids[2] },
            },
        };
        auto expected_snapshot = MUST(snapshot.encode());
        MUST(store->save_tab_model_stack_snapshot(source, expected_snapshot));

        MUST(store->window_closing({ .window_id = source, .active_tab_index = 2, .closed_at = UnixDateTime::now() }));
        EXPECT(!MUST(store->load_tab_model_stack_snapshot(source)).has_value());
        EXPECT(MUST(store->reserve_closed_unit(source)).has_value());
        EXPECT(!MUST(store->reopen_closed_window(source)).has_value());
        store->cancel_closed_unit_restore(source);

        if (store->is_persistent()) {
            MUST(persisted.database().execute_raw("CREATE TRIGGER FailReopen BEFORE UPDATE OF kind ON Sessions BEGIN SELECT RAISE(ABORT, 'reopen failure'); END;"sv));
            EXPECT(store->reopen_closed_window(source).is_error());
            EXPECT(store->has_closed_units());
            MUST(persisted.database().execute_raw("DROP TRIGGER FailReopen;"sv));
        }

        auto reopened = MUST(store->reopen_closed_window(source));
        VERIFY(reopened.has_value());
        EXPECT_EQ(reopened->window_id, source);
        EXPECT_EQ(reopened->active_tab_index, 2);
        VERIFY(reopened->tabs.size() == ids.size());
        EXPECT(reopened->tabs.first().pinned);
        for (size_t i = 0; i < ids.size(); ++i) {
            EXPECT_EQ(reopened->tabs[i].tab_id, ids[i]);
            EXPECT_EQ(MUST(store->logical_tab_identity(ids[i])).value(), identities[i]);
        }
        EXPECT_EQ(MUST(store->load_tab_model_stack_snapshot(source)).value(), expected_snapshot);
        EXPECT(MUST(store->logical_tab_identity(other_tab)).has_value());
        EXPECT(!MUST(store->reopen_closed_window(source)).has_value());

        MUST(store->window_closing({ .window_id = source, .active_tab_index = 2, .closed_at = UnixDateTime::now() }));
        Optional<NonnullOwnPtr<SessionStore>> restarted;
        if (store->is_persistent()) {
            store->mark_clean_exit();
            restarted = MUST(SessionStore::create(persisted.database(), Ladybird::SessionLaunchPolicy::None));
            store = restarted->ptr();
        }
        auto repeated = MUST(store->reopen_closed_window(source));
        VERIFY(repeated.has_value());
        EXPECT_EQ(repeated->active_tab_index, 2);
        EXPECT_EQ(MUST(store->load_tab_model_stack_snapshot(source)).value(), expected_snapshot);
    }
}

TEST_CASE(stack_snapshot_save_drains_pending_native_order_before_identity_validation)
{
    TemporarySessionStore fixture;
    auto first = MUST(fixture.store().tab_opened({ .window_id = fixture.window_id(), .initial_url = parse_url("https://first.test/"sv), .insertion_index = 0 }));
    auto second = MUST(fixture.store().tab_opened({ .window_id = fixture.window_id(), .initial_url = parse_url("https://second.test/"sv), .insertion_index = 1 }));
    auto third = MUST(fixture.store().tab_opened({ .window_id = fixture.window_id(), .initial_url = parse_url("https://third.test/"sv), .insertion_index = 2 }));

    TabModel model;
    MUST(model.insert_tabs({
        { .id = first, .window_id = fixture.window_id(), .url = parse_url("https://first.test/"sv) },
        { .id = second, .window_id = fixture.window_id(), .url = parse_url("https://second.test/"sv) },
        { .id = third, .window_id = fixture.window_id(), .url = parse_url("https://third.test/"sv) },
    }));
    MUST(model.reorder(ModelItemId::tab(third), 0));
    fixture.store().tab_order_changed({ .window_id = fixture.window_id(), .ordered_tabs = { third, first, second } });

    // The native row order has not been flushed yet; snapshot save must provide the barrier.
    EXPECT_EQ(select_i64(fixture.database(), MUST(String::formatted("SELECT tab_ordinal FROM SessionTabs WHERE id = {};", third))), 2);
    auto snapshot = encode_stack_snapshot(model, fixture.store(), fixture.window_id());
    MUST(fixture.store().save_tab_model_stack_snapshot(fixture.window_id(), snapshot));

    EXPECT_EQ(select_i64(fixture.database(), MUST(String::formatted("SELECT tab_ordinal FROM SessionTabs WHERE id = {};", third))), 0);
    EXPECT_EQ(select_i64(fixture.database(), MUST(String::formatted("SELECT tab_ordinal FROM SessionTabs WHERE id = {};", first))), 1);
    EXPECT_EQ(select_i64(fixture.database(), MUST(String::formatted("SELECT tab_ordinal FROM SessionTabs WHERE id = {};", second))), 2);
    auto persisted_snapshot = MUST(fixture.store().load_tab_model_stack_snapshot(fixture.window_id()));
    ASSERT(persisted_snapshot.has_value());
    auto decoded = MUST(TabModelStackSnapshot::decode(persisted_snapshot->bytes_as_string_view()));
    auto persisted_order = MUST(decoded.ordered_tab_ids());
    ASSERT(persisted_order.size() == 3uz);
    EXPECT_EQ(persisted_order[0], third);
    EXPECT_EQ(persisted_order[1], first);
    EXPECT_EQ(persisted_order[2], second);
}

TEST_CASE(nested_import_preserves_existing_live_pinned_and_duplicate_metadata)
{
    TemporarySessionStore fixture;
    TabModel model;
    auto existing_id = MUST(fixture.store().tab_opened({ .window_id = fixture.window_id(), .initial_url = parse_url("https://existing.test/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::Yes }));
    MUST(model.insert_tab({ .id = existing_id, .window_id = fixture.window_id(), .title = "Existing"_string, .url = parse_url("https://existing.test/"sv), .pinned = true, .lifecycle = TabLifecycle::Live, .generation = 2 }));
    MUST(fixture.store().tab_pinned_changed(existing_id, true));
    fixture.store().active_tab_changed(existing_id);
    MUST(model.restore_window_state(fixture.window_id(), existing_id, existing_id));

    auto second_window = MUST(fixture.store().window_opened());
    MUST(model.create_stack({ .id = { 1 }, .window_id = second_window, .name = "Other window"_string }));
    size_t observed_deltas = 0;
    model.set_change_callback([&](auto const&) { ++observed_deltas; });

    BookmarkItem::Folder source {
        .title = "Imported root"_string,
        .children = {
            bookmark("first"sv, "First"sv, "https://same.test/"sv),
            folder_item("empty"sv, "Empty"sv, {}),
            folder_item("nested"sv, "Nested"sv, {
                                                    bookmark("second"sv, "Second"sv, "https://same.test/"sv),
                                                    bookmark("third"sv, "Third"sv, "https://third.test/"sv),
                                                }),
        },
    };
    auto result = MUST(BookmarkStackImport::import_folder(model, fixture.store(), fixture.window_id(), source, BookmarkStackPlan::OpenMode::Foreground, {}, true));

    EXPECT_EQ(observed_deltas, 1uz);
    EXPECT_EQ(result.root_stack_id, StackId { 2 });
    EXPECT_EQ(result.created_tab_ids.size(), 3uz);
    EXPECT_EQ(result.activation_candidate, result.created_tab_ids[0]);
    EXPECT_EQ(model.tab_count(), 4uz);
    EXPECT_EQ(model.stack_count(), 4uz);
    EXPECT_EQ(model.stack(result.root_stack_id)->color, "#62c7e8"_string);
    EXPECT(model.stack({ 1 })->color.is_empty());
    EXPECT_EQ(model.tab(existing_id)->lifecycle, TabLifecycle::Live);
    EXPECT(model.tab(existing_id)->pinned);
    EXPECT_EQ(model.active_tab(fixture.window_id()), existing_id);
    EXPECT_EQ(model.selected_tab(fixture.window_id()), existing_id);

    auto children = model.children(fixture.window_id(), result.root_stack_id);
    ASSERT(children.size() == 3uz);
    EXPECT_EQ(children[0], ModelItemId::tab(result.created_tab_ids[0]));
    EXPECT_EQ(children[1].kind, ModelItemId::Kind::Stack);
    EXPECT_EQ(model.descendant_count(StackId { children[1].value }), 0uz);
    EXPECT_EQ(children[2].kind, ModelItemId::Kind::Stack);
    auto nested_children = model.children(fixture.window_id(), StackId { children[2].value });
    ASSERT(nested_children.size() == 2uz);
    EXPECT_EQ(nested_children[0], ModelItemId::tab(result.created_tab_ids[1]));
    EXPECT_EQ(nested_children[1], ModelItemId::tab(result.created_tab_ids[2]));
    EXPECT_EQ(model.tab(result.created_tab_ids[0])->url, model.tab(result.created_tab_ids[1])->url);
    EXPECT_EQ(model.lifecycle_counts().dormant_tab_count, 3uz);
    EXPECT_EQ(model.lifecycle_counts().live_tab_count, 1uz);

    auto snapshot = MUST(fixture.store().load_tab_model_stack_snapshot(fixture.window_id()));
    ASSERT(snapshot.has_value());
    auto restored_snapshot = MUST(TabModelStackSnapshot::decode(snapshot->bytes_as_string_view()));
    EXPECT_EQ(restored_snapshot.tabs.size(), 4uz);
    EXPECT_EQ(restored_snapshot.stacks.size(), 3uz);
    EXPECT_EQ(model.stack({ 3 })->color, "#a8de53"_string);
    EXPECT_EQ(model.stack({ 4 })->color, "#ff776e"_string);
    for (auto const& restored : restored_snapshot.stacks)
        EXPECT_EQ(restored.color, model.stack(restored.id)->color);
}

TEST_CASE(three_thousand_tabs_publish_one_delta_without_activation)
{
    TemporarySessionStore fixture;
    TabModel model;
    size_t observed_deltas = 0;
    model.set_change_callback([&](auto const&) { ++observed_deltas; });
    BookmarkItem::Folder source { .title = "Large"_string, .children = {} };
    source.children.ensure_capacity(3000);
    for (size_t i = 0; i < 3000; ++i) {
        auto id = MUST(String::formatted("bookmark-{}", i));
        source.children.append(bookmark(id.bytes_as_string_view(), "Repeated"sv, "https://bulk.test/repeated"sv));
    }

    auto result = MUST(BookmarkStackImport::import_folder(model, fixture.store(), fixture.window_id(), source, BookmarkStackPlan::OpenMode::Background));
    EXPECT_EQ(result.created_tab_ids.size(), 3000uz);
    EXPECT(!result.activation_candidate.has_value());
    EXPECT_EQ(observed_deltas, 1uz);
    EXPECT_EQ(model.tab_count(), 3000uz);
    EXPECT_EQ(model.stack_count(), 1uz);
    EXPECT_EQ(model.lifecycle_counts().dormant_tab_count, 3000uz);
    EXPECT(!model.active_tab(fixture.window_id()).has_value());
    EXPECT(!model.selected_tab(fixture.window_id()).has_value());
}

TEST_CASE(database_failure_leaves_model_unchanged_and_retry_commits)
{
    TemporarySessionStore fixture;
    TabModel model;
    auto existing_url = parse_url("https://saved.test/"sv);
    auto existing_id = MUST(fixture.store().tab_opened({ .window_id = fixture.window_id(), .initial_url = existing_url, .insertion_index = {}, .is_active = SessionStore::IsActive::Yes }));
    MUST(model.insert_tab({ .id = existing_id, .window_id = fixture.window_id(), .title = "Saved"_string, .url = existing_url, .pinned = true }));
    MUST(fixture.store().tab_pinned_changed(existing_id, true));
    fixture.store().active_tab_changed(existing_id);
    MUST(model.restore_window_state(fixture.window_id(), existing_id, existing_id));
    auto original_snapshot = encode_stack_snapshot(model, fixture.store(), fixture.window_id());
    MUST(fixture.store().save_tab_model_stack_snapshot(fixture.window_id(), original_snapshot));

    size_t observed_deltas = 0;
    model.set_change_callback([&](auto const&) { ++observed_deltas; });
    BookmarkItem::Folder source {
        .title = "Retry"_string,
        .children = {
            bookmark("one"sv, "One"sv, "https://retry.test/one"sv),
            bookmark("two"sv, "Two"sv, "https://retry.test/two"sv),
            bookmark("three"sv, "Three"sv, "https://retry.test/three"sv),
        },
    };
    auto original_revision = model.revision();
    MUST(fixture.database().execute_raw("CREATE TRIGGER FailImport BEFORE INSERT ON SessionTabs WHEN NEW.tab_ordinal = 2 BEGIN SELECT RAISE(ABORT, 'import failure'); END;"sv));

    auto failed = BookmarkStackImport::import_folder(model, fixture.store(), fixture.window_id(), source, BookmarkStackPlan::OpenMode::Foreground);
    EXPECT(failed.is_error());
    EXPECT_EQ(model.revision(), original_revision);
    EXPECT_EQ(model.tab_count(), 1uz);
    EXPECT_EQ(model.stack_count(), 0uz);
    EXPECT_EQ(observed_deltas, 0uz);
    EXPECT_EQ(select_i64(fixture.database(), "SELECT COUNT(*) FROM SessionTabs;"sv), 1);
    EXPECT_EQ(MUST(fixture.store().load_tab_model_stack_snapshot(fixture.window_id())).value(), original_snapshot);

    MUST(fixture.database().execute_raw("DROP TRIGGER FailImport;"sv));
    auto committed = MUST(BookmarkStackImport::import_folder(model, fixture.store(), fixture.window_id(), source, BookmarkStackPlan::OpenMode::Foreground));
    EXPECT_EQ(committed.created_tab_ids.size(), 3uz);
    EXPECT_EQ(observed_deltas, 1uz);
    EXPECT_EQ(select_i64(fixture.database(), "SELECT COUNT(*) FROM SessionTabs;"sv), 4);
}

TEST_CASE(import_defers_full_snapshot_validation_but_refuses_invalid_existing_model_before_publication)
{
    TemporarySessionStore fixture;
    TabModel model;
    auto valid_url = parse_url("https://existing.test/"sv);
    auto existing_id = MUST(fixture.store().tab_opened({ .window_id = fixture.window_id(), .initial_url = valid_url, .insertion_index = {}, .is_active = SessionStore::IsActive::Yes }));
    MUST(model.insert_tab({ .id = existing_id, .window_id = fixture.window_id(), .title = "Existing"_string, .url = valid_url }));
    MUST(model.restore_window_state(fixture.window_id(), existing_id, existing_id));
    auto last_good_snapshot = encode_stack_snapshot(model, fixture.store(), fixture.window_id());
    MUST(fixture.store().save_tab_model_stack_snapshot(fixture.window_id(), last_good_snapshot));

    MUST(model.set_tab_metadata(existing_id, "Invalid in-memory URL"_string, URL::URL {}));
    auto invalid_model_revision = model.revision();
    EXPECT(TabModelSnapshot::capture(model, fixture.window_id()).is_error());

    size_t observed_deltas = 0;
    model.set_change_callback([&](auto const&) { ++observed_deltas; });
    BookmarkItem::Folder source { .title = "Would append"_string, .children = { bookmark("new"sv, "New"sv, "https://new.test/"sv) } };
    auto refused = BookmarkStackImport::import_folder(model, fixture.store(), fixture.window_id(), source, BookmarkStackPlan::OpenMode::Background);
    EXPECT(refused.is_error());
    EXPECT_EQ(model.revision(), invalid_model_revision);
    EXPECT_EQ(observed_deltas, 0uz);
    EXPECT_EQ(model.tab_count(), 1uz);
    EXPECT_EQ(model.stack_count(), 0uz);
    EXPECT_EQ(select_i64(fixture.database(), "SELECT COUNT(*) FROM SessionTabs;"sv), 1);
    auto persisted_after_refusal = MUST(fixture.store().load_tab_model_stack_snapshot(fixture.window_id()));
    ASSERT(persisted_after_refusal.has_value());
    EXPECT_EQ(persisted_after_refusal.value(), last_good_snapshot);

    MUST(model.set_tab_metadata(existing_id, "Existing"_string, valid_url));
    observed_deltas = 0;
    auto committed = MUST(BookmarkStackImport::import_folder(model, fixture.store(), fixture.window_id(), source, BookmarkStackPlan::OpenMode::Background));
    EXPECT_EQ(committed.created_tab_ids.size(), 1uz);
    EXPECT_EQ(observed_deltas, 1uz);
    EXPECT_EQ(model.tab_count(), 2uz);
    EXPECT_EQ(model.stack_count(), 1uz);
    EXPECT_EQ(select_i64(fixture.database(), "SELECT COUNT(*) FROM SessionTabs;"sv), 2);
    auto repaired_snapshot = MUST(fixture.store().load_tab_model_stack_snapshot(fixture.window_id()));
    ASSERT(repaired_snapshot.has_value());
    EXPECT(!TabModelStackSnapshot::decode(repaired_snapshot->bytes_as_string_view()).is_error());
}

TEST_CASE(cancellation_foreign_window_and_invalid_urls_do_not_publish_partial_imports)
{
    TemporarySessionStore fixture;
    TabModel model;
    BookmarkItem::Folder source {
        .title = "Filtered"_string,
        .children = {
            bookmark("unsafe"sv, "Unsafe"sv, "javascript:alert(1)"sv),
        },
    };
    size_t observed_deltas = 0;
    model.set_change_callback([&](auto const&) { ++observed_deltas; });

    auto cancelled = BookmarkStackImport::import_folder(model, fixture.store(), fixture.window_id(), source, BookmarkStackPlan::OpenMode::Background, [] { return true; });
    EXPECT(cancelled.is_error());
    EXPECT_EQ(model.revision(), 0u);
    EXPECT_EQ(observed_deltas, 0uz);

    auto foreign_window = BookmarkStackImport::import_folder(model, fixture.store(), fixture.window_id() + 100, source, BookmarkStackPlan::OpenMode::Background);
    EXPECT(foreign_window.is_error());
    EXPECT_EQ(model.stack_count(), 0uz);

    auto filtered = MUST(BookmarkStackImport::import_folder(model, fixture.store(), fixture.window_id(), source, BookmarkStackPlan::OpenMode::Foreground));
    EXPECT_EQ(filtered.skipped_invalid_urls, 1uz);
    EXPECT(!filtered.activation_candidate.has_value());
    EXPECT(filtered.created_tab_ids.is_empty());
    EXPECT_EQ(model.tab_count(), 0uz);
    EXPECT_EQ(model.stack_count(), 1uz);
    EXPECT_EQ(observed_deltas, 1uz);
}

TEST_CASE(stale_saved_topology_is_rejected_instead_of_overwritten)
{
    TemporarySessionStore fixture;
    TabModel model;
    auto url = parse_url("https://existing.test/"sv);
    auto existing_id = MUST(fixture.store().tab_opened({ .window_id = fixture.window_id(), .initial_url = url, .insertion_index = {}, .is_active = SessionStore::IsActive::Yes }));
    MUST(model.insert_tab({ .id = existing_id, .window_id = fixture.window_id(), .title = "Existing"_string, .url = url }));
    MUST(model.restore_window_state(fixture.window_id(), existing_id, existing_id));
    auto encoded_saved_snapshot = encode_stack_snapshot(model, fixture.store(), fixture.window_id());
    MUST(fixture.store().save_tab_model_stack_snapshot(fixture.window_id(), encoded_saved_snapshot));

    MUST(model.create_stack({ .id = { 77 }, .window_id = fixture.window_id(), .name = "Not persisted"_string }));
    MUST(model.move_items({ ModelItemId::tab(existing_id) }, fixture.window_id(), StackId { 77 }, 0));
    size_t observed_deltas = 0;
    model.set_change_callback([&](auto const&) { ++observed_deltas; });
    auto revision = model.revision();
    BookmarkItem::Folder source { .title = "Would append"_string, .children = { bookmark("new"sv, "New"sv, "https://new.test/"sv) } };

    auto imported = BookmarkStackImport::import_folder(model, fixture.store(), fixture.window_id(), source, BookmarkStackPlan::OpenMode::Background);
    EXPECT(imported.is_error());
    EXPECT_EQ(model.revision(), revision);
    EXPECT_EQ(observed_deltas, 0uz);
    EXPECT_EQ(model.tab_count(), 1uz);
    EXPECT_EQ(model.stack_count(), 1uz);
    auto loaded_snapshot = MUST(fixture.store().load_tab_model_stack_snapshot(fixture.window_id()));
    ASSERT(loaded_snapshot.has_value());
    EXPECT_EQ(loaded_snapshot.value(), encoded_saved_snapshot);
}

TEST_CASE(cancellation_callback_model_mutation_aborts_before_store_commit)
{
    TemporarySessionStore fixture;
    TabModel model;
    size_t observed_deltas = 0;
    model.set_change_callback([&](auto const&) { ++observed_deltas; });
    BookmarkItem::Folder empty_folder { .title = "Empty"_string, .children = {} };
    size_t cancellation_checks = 0;
    auto imported = BookmarkStackImport::import_folder(model, fixture.store(), fixture.window_id(), empty_folder, BookmarkStackPlan::OpenMode::Foreground, [&] {
        // Planning checks cancellation first, then the importer checks once after planning. The next poll is inside
        // SessionStore's snapshot builder and models a host callback that mutates the model while returning false.
        if (++cancellation_checks == 3)
            MUST(model.create_stack({ .id = { 1 }, .window_id = fixture.window_id(), .name = "Callback mutation"_string }));
        return false;
    });

    EXPECT(imported.is_error());
    EXPECT_EQ(cancellation_checks, 3uz);
    EXPECT_EQ(model.tab_count(), 0uz);
    EXPECT_EQ(model.stack_count(), 1uz);
    EXPECT_EQ(observed_deltas, 1uz); // The caller mutation remains; the importer publishes no delta.
    EXPECT_EQ(select_i64(fixture.database(), "SELECT COUNT(*) FROM SessionTabs;"sv), 0);
    EXPECT(!MUST(fixture.store().load_tab_model_stack_snapshot(fixture.window_id())).has_value());
}

TEST_CASE(allocated_tab_id_collision_in_another_window_aborts_before_store_commit)
{
    TemporarySessionStore fixture;
    auto other_window_id = MUST(fixture.store().window_opened());
    auto colliding_tab_id = select_i64(fixture.database(), "SELECT COALESCE(MAX(id), 0) FROM SessionTabs;"sv) + 1;
    TabModel model;
    MUST(model.insert_tab({ .id = colliding_tab_id, .window_id = other_window_id, .title = "Untracked other-window tab"_string, .url = parse_url("https://other-window.test/"sv) }));
    size_t observed_deltas = 0;
    model.set_change_callback([&](auto const&) { ++observed_deltas; });
    BookmarkItem::Folder source { .title = "Import"_string, .children = { bookmark("new"sv, "New"sv, "https://new.test/"sv) } };

    auto imported = BookmarkStackImport::import_folder(model, fixture.store(), fixture.window_id(), source, BookmarkStackPlan::OpenMode::Background);
    EXPECT(imported.is_error());
    EXPECT_EQ(model.tab_count(), 1uz);
    EXPECT_EQ(model.stack_count(), 0uz);
    EXPECT_EQ(observed_deltas, 0uz);
    EXPECT_EQ(select_i64(fixture.database(), "SELECT COUNT(*) FROM SessionTabs;"sv), 0);
    EXPECT(!MUST(fixture.store().load_tab_model_stack_snapshot(fixture.window_id())).has_value());
}
