/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Array.h>
#include <LibDatabase/Database.h>
#include <LibTest/TestCase.h>
#include <LibWebView/Customization/ExecutionRegistry.h>
#include <LibWebView/Customization/Store.h>
#include <LibWebView/Customization/ValueBroker.h>

using namespace WebView::Customization;

static NonnullRefPtr<Database::Database> create_database()
{
    return MUST(Database::Database::create_memory_backed({ .foreign_keys = Database::Database::ForeignKeys::Yes }));
}

static NonnullOwnPtr<Store> create_store(Database::Database& database)
{
    MUST(Store::migrate_schema(database));
    return MUST(Store::create(database));
}

static Installation script_installation(StringView version = "1"sv, bool enabled = true)
{
    return Installation {
        .id = "value-script"_string,
        .kind = Kind::Script,
        .name = "Value script"_string,
        .version = MUST(String::from_utf8(version)),
        .source = "// stored source"_string,
        .grants = { "GM.getValue"_string, "GM.setValue"_string, "GM.listValues"_string, "GM.deleteValue"_string },
        .dependencies = {},
        .enabled = enabled,
    };
}

static u32 install_script(Store& store, StringView version = "1"sv, bool enabled = true)
{
    auto revision = MUST(store.stage_install(script_installation(version, enabled)));
    auto pending = MUST(store.pending_installation("value-script"sv));
    VERIFY(pending.has_value());
    MUST(store.promote_staged("value-script"sv, revision, {}, pending->installation_incarnation, pending->mutation_generation));
    return revision;
}

static ExecutionContext execution_context()
{
    return { .tab_id = 7, .frame_id = { .namespace_id = 2, .local_id = 11 }, .document_id = { .namespace_id = 3, .local_id = 13 }, .generation = 9 };
}

static CapabilityToken issue_token(ExecutionRegistry& registry, NonnullRefPtr<ExecutionOwner> const& owner, u32 revision, ReadonlySpan<Capability> capabilities)
{
    return MUST(registry.issue(owner, "value-script"_string, revision, execution_context(), capabilities));
}

TEST_CASE(value_broker_checks_owner_capability_context_and_active_revision)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto revision = install_script(*store);
    bool context_current = true;
    ExecutionRegistry registry([&](ExecutionContext const& context) { return context_current && context == execution_context(); });
    auto owner = ExecutionOwner::create();
    auto other_owner = ExecutionOwner::create();
    auto read_grant = Array { Capability::ValueRead };
    auto write_grant = Array { Capability::ValueWrite };
    auto both_grants = Array { Capability::ValueRead, Capability::ValueWrite };
    auto read_token = issue_token(registry, owner, revision, read_grant);
    auto write_token = issue_token(registry, owner, revision, write_grant);
    auto both_token = issue_token(registry, owner, revision, both_grants);
    ValueBroker broker(*store, registry);

    EXPECT(!broker.get(read_token, *owner, "missing"sv).is_error());
    EXPECT(broker.set(read_token, *owner, "key"sv, "blocked"sv).is_error());
    EXPECT(broker.get(write_token, *owner, "key"sv).is_error());
    EXPECT(broker.set(both_token, *other_owner, "key"sv, "wrong owner"sv).is_error());
    auto forged = both_token;
    forged.bytes[0] ^= 0x01;
    EXPECT(broker.set(forged, *owner, "key"sv, "forged"sv).is_error());
    EXPECT(!MUST(store->get_value("value-script"sv, "key"sv)).has_value());

    MUST(broker.set(both_token, *owner, "key"sv, "retained"sv));
    EXPECT_EQ(MUST(broker.get(both_token, *owner, "key"sv))->data, "retained"_string);
    MUST(database->execute_raw("CREATE TRIGGER reject_value_insert BEFORE INSERT ON CustomizationValues BEGIN SELECT RAISE(ABORT, 'value insert rejected'); END;"sv));
    EXPECT(broker.set(both_token, *owner, "new-key"sv, "rejected"sv).is_error());
    EXPECT(!MUST(broker.get(both_token, *owner, "new-key"sv)).has_value());
    EXPECT_EQ(MUST(broker.get(both_token, *owner, "key"sv))->data, "retained"_string);
    MUST(database->execute_raw("DROP TRIGGER reject_value_insert;"sv));
    context_current = false;
    EXPECT(broker.get(both_token, *owner, "key"sv).is_error());
    EXPECT_EQ(MUST(store->get_value("value-script"sv, "key"sv))->data, "retained"_string);
    context_current = true;

    auto newer_revision = MUST(store->stage_install(script_installation("2"sv)));
    auto pending = MUST(store->pending_installation("value-script"sv));
    VERIFY(pending.has_value());
    MUST(store->promote_staged("value-script"sv, newer_revision, revision, pending->installation_incarnation, pending->mutation_generation));
    EXPECT(broker.get(both_token, *owner, "key"sv).is_error());
    EXPECT(broker.set(both_token, *owner, "key"sv, "stale"sv).is_error());
    EXPECT_EQ(MUST(store->get_value("value-script"sv, "key"sv))->data, "retained"_string);

    auto ungranted_installation = script_installation("3"sv);
    ungranted_installation.grants.clear();
    auto ungranted_revision = MUST(store->stage_install(ungranted_installation));
    pending = MUST(store->pending_installation("value-script"sv));
    VERIFY(pending.has_value());
    MUST(store->promote_staged("value-script"sv, ungranted_revision, newer_revision, pending->installation_incarnation, pending->mutation_generation));
    auto overbroad_token = issue_token(registry, owner, ungranted_revision, both_grants);
    EXPECT(broker.get(overbroad_token, *owner, "key"sv).is_error());
    EXPECT(broker.set(overbroad_token, *owner, "key"sv, "no metadata grant"sv).is_error());
    EXPECT(broker.list(overbroad_token, *owner, 0, 10).is_error());
    EXPECT(broker.remove(overbroad_token, *owner, "key"sv).is_error());
    EXPECT_EQ(MUST(store->get_value("value-script"sv, "key"sv))->data, "retained"_string);
}

TEST_CASE(value_broker_enforces_enabled_script_scope_and_store_instance_isolation)
{
    auto first_database = create_database();
    auto first_store = create_store(*first_database);
    auto revision = install_script(*first_store);
    ExecutionRegistry registry([](ExecutionContext const&) { return true; });
    auto owner = ExecutionOwner::create();
    auto grants = Array { Capability::ValueRead, Capability::ValueWrite };
    auto token = issue_token(registry, owner, revision, grants);
    ValueBroker first_broker(*first_store, registry);
    MUST(first_broker.set(token, *owner, "key"sv, "profile one"sv));

    auto second_database = create_database();
    auto second_store = create_store(*second_database);
    auto second_revision = install_script(*second_store);
    ExecutionRegistry second_registry([](ExecutionContext const&) { return true; });
    auto second_owner = ExecutionOwner::create();
    auto second_token = issue_token(second_registry, second_owner, second_revision, grants);
    ValueBroker second_broker(*second_store, second_registry);
    EXPECT(!MUST(second_broker.get(second_token, *second_owner, "key"sv)).has_value());

    auto enabled_snapshot = MUST(first_store->active_revisioned_installation("value-script"sv));
    VERIFY(enabled_snapshot.has_value());
    MUST(first_store->set_enabled("value-script"sv, enabled_snapshot->installation_incarnation, enabled_snapshot->revision, enabled_snapshot->mutation_generation, false));
    EXPECT(first_broker.get(token, *owner, "key"sv).is_error());
    EXPECT(first_broker.set(token, *owner, "key"sv, "disabled write"sv).is_error());
    EXPECT_EQ(MUST(first_store->get_value("value-script"sv, "key"sv))->data, "profile one"_string);

    enabled_snapshot = MUST(first_store->active_revisioned_installation("value-script"sv));
    VERIFY(enabled_snapshot.has_value());
    MUST(first_store->set_enabled("value-script"sv, enabled_snapshot->installation_incarnation, enabled_snapshot->revision, enabled_snapshot->mutation_generation, true));
    auto style = script_installation("1"sv);
    style.kind = Kind::Style;
    style.id = "value-style"_string;
    auto style_revision = MUST(first_store->stage_install(style));
    auto style_pending = MUST(first_store->pending_installation("value-style"sv));
    VERIFY(style_pending.has_value());
    MUST(first_store->promote_staged("value-style"sv, style_revision, {}, style_pending->installation_incarnation, style_pending->mutation_generation));
    auto style_token = MUST(registry.issue(owner, style.id, style_revision, execution_context(), grants));
    EXPECT(first_broker.get(style_token, *owner, "key"sv).is_error());

    enabled_snapshot = MUST(first_store->active_revisioned_installation("value-script"sv));
    VERIFY(enabled_snapshot.has_value());
    MUST(first_store->remove_installation("value-script"sv, enabled_snapshot->installation_incarnation, enabled_snapshot->revision, enabled_snapshot->mutation_generation));
    EXPECT(first_broker.get(token, *owner, "key"sv).is_error());
}

TEST_CASE(value_broker_pages_are_bounded_and_removal_is_idempotent)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto revision = install_script(*store);
    ExecutionRegistry registry([](ExecutionContext const&) { return true; });
    auto owner = ExecutionOwner::create();
    auto grants = Array { Capability::ValueRead, Capability::ValueWrite };
    auto token = issue_token(registry, owner, revision, grants);
    ValueBroker broker(*store, registry);

    StringBuilder one_megabyte;
    one_megabyte.append_repeated('x', 1024 * 1024);
    auto data = MUST(one_megabyte.to_string());
    for (size_t i = 0; i < 5; ++i)
        MUST(broker.set(token, *owner, MUST(String::formatted("key-{}", i)), data));

    auto page = MUST(broker.list(token, *owner, 0, 5));
    EXPECT_EQ(page.keys.size(), 5u);
    EXPECT_EQ(page.next_offset, 5u);
    EXPECT(!page.has_more);
    EXPECT_EQ(page.keys[0], "key-0"sv);
    EXPECT(broker.list(token, *owner, 0, 101).is_error());

    MUST(broker.remove(token, *owner, "key-0"sv));
    MUST(broker.remove(token, *owner, "key-0"sv));
    EXPECT(!MUST(broker.get(token, *owner, "key-0"sv)).has_value());
}

TEST_CASE(value_broker_bulk_operations_require_exact_bulk_grants)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto installation = script_installation();
    installation.grants = { "GM.setValues"_string, "GM.deleteValues"_string };
    auto revision = MUST(store->stage_install(installation));
    auto pending = MUST(store->pending_installation(installation.id));
    VERIFY(pending.has_value());
    MUST(store->promote_staged(installation.id, revision, {}, pending->installation_incarnation, pending->mutation_generation));

    ExecutionRegistry registry([](ExecutionContext const&) { return true; });
    auto owner = ExecutionOwner::create();
    auto grants = Array { Capability::ValueWrite };
    auto token = issue_token(registry, owner, revision, grants);
    ValueBroker broker(*store, registry);

    Vector<ValueMutation> set_values {
        { .key = "first"_string, .data = "1"_string },
        { .key = "second"_string, .data = "2"_string },
    };
    EXPECT(broker.set(token, *owner, "single"sv, "0"sv).is_error());
    auto changed = MUST(broker.set_many(token, *owner, set_values));
    EXPECT_EQ(changed.size(), 2u);
    EXPECT_EQ(MUST(store->get_value(installation.id, "first"sv))->data, "1"sv);

    Vector<ValueMutation> deletions {
        { .key = "first"_string, .data = {} },
    };
    MUST(broker.remove_many(token, *owner, deletions));
    EXPECT(!MUST(store->get_value(installation.id, "first"sv)).has_value());
    EXPECT(broker.remove(token, *owner, "second"sv).is_error());
    EXPECT(broker.set_many(token, *owner, Vector<ValueMutation> { { .key = "bad"_string, .data = {} } }).is_error());
    EXPECT(broker.remove_many(token, *owner, Vector<ValueMutation> { { .key = "bad"_string, .data = "1"_string } }).is_error());
}

TEST_CASE(value_broker_bulk_write_database_failure_does_not_commit_partial_values)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto installation = script_installation();
    installation.grants = { "GM_setValues"_string };
    auto revision = MUST(store->stage_install(installation));
    auto pending = MUST(store->pending_installation(installation.id));
    VERIFY(pending.has_value());
    MUST(store->promote_staged(installation.id, revision, {}, pending->installation_incarnation, pending->mutation_generation));
    MUST(store->set_value(installation.id, "retained"sv, "\"before\""sv));

    ExecutionRegistry registry([](ExecutionContext const&) { return true; });
    auto owner = ExecutionOwner::create();
    auto token = issue_token(registry, owner, revision, Array { Capability::ValueWrite });
    ValueBroker broker(*store, registry);

    // Fail the second INSERT after the transaction has already attempted an earlier
    // mutation. The broker must return failure and leave the entire prior snapshot intact.
    MUST(database->execute_raw(R"#(
        CREATE TRIGGER reject_broker_bulk_value BEFORE INSERT ON CustomizationValues
        WHEN NEW.key = 'reject'
        BEGIN SELECT RAISE(ABORT, 'blocked broker bulk write'); END;
    )#"sv));
    Vector<ValueMutation> mutations {
        { .key = "first"_string, .data = "\"new\""_string },
        { .key = "reject"_string, .data = "true"_string },
    };
    auto result = broker.set_many(token, *owner, mutations);
    EXPECT(result.is_error());
    EXPECT(!MUST(store->get_value(installation.id, "first"sv)).has_value());
    EXPECT(!MUST(store->get_value(installation.id, "reject"sv)).has_value());
    EXPECT_EQ(MUST(store->get_value(installation.id, "retained"sv))->data, "\"before\""sv);

    MUST(database->execute_raw("DROP TRIGGER reject_broker_bulk_value;"sv));
    auto committed = MUST(broker.set_many(token, *owner, mutations));
    EXPECT_EQ(committed.size(), 2u);
    EXPECT_EQ(MUST(store->get_value(installation.id, "first"sv))->data, "\"new\""sv);
    EXPECT_EQ(MUST(store->get_value(installation.id, "reject"sv))->data, "true"sv);
}

TEST_CASE(value_broker_checks_the_exact_metadata_operation_grant)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto installation = script_installation();
    installation.grants = { "GM.getValue"_string };
    auto revision = MUST(store->stage_install(installation));
    auto pending = MUST(store->pending_installation("value-script"sv));
    VERIFY(pending.has_value());
    MUST(store->promote_staged("value-script"sv, revision, {}, pending->installation_incarnation, pending->mutation_generation));

    ExecutionRegistry registry([](ExecutionContext const&) { return true; });
    auto owner = ExecutionOwner::create();
    auto overbroad_capabilities = Array { Capability::ValueRead, Capability::ValueWrite };
    auto token = issue_token(registry, owner, revision, overbroad_capabilities);
    ValueBroker broker(*store, registry);

    EXPECT(!broker.get(token, *owner, "missing"sv).is_error());
    EXPECT(broker.list(token, *owner, 0, 10).is_error());
    EXPECT(broker.set(token, *owner, "key"sv, "no set grant"sv).is_error());
    EXPECT(broker.remove(token, *owner, "key"sv).is_error());

    installation.grants = { "GM.listValues"_string };
    auto list_revision = MUST(store->stage_install(installation));
    pending = MUST(store->pending_installation("value-script"sv));
    VERIFY(pending.has_value());
    MUST(store->promote_staged("value-script"sv, list_revision, revision, pending->installation_incarnation, pending->mutation_generation));
    auto list_token = issue_token(registry, owner, list_revision, Array { Capability::ValueRead });
    EXPECT(!broker.list(list_token, *owner, 0, 10).is_error());
    EXPECT(broker.get(list_token, *owner, "missing"sv).is_error());
}
