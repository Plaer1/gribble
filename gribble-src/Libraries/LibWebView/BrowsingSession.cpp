/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Format.h>
#include <AK/NumericLimits.h>
#include <AK/Random.h>
#include <LibCore/Resource.h>
#include <LibDatabase/Database.h>
#include <LibFetch/Fetch/Engine/FetchExecutor.h>
#include <LibWebView/Application.h>
#include <LibWebView/BlobURLStore.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/CookieJar.h>
#include <LibWebView/Customization/Manager.h>
#include <LibWebView/Customization/UserCSSCompilerDispatcher.h>
#include <LibWebView/DashboardStore.h>
#include <LibWebView/FaviconStore.h>
#include <LibWebView/FetchController.h>
#include <LibWebView/FileSystemStore.h>
#include <LibWebView/HSTSStore.h>
#include <LibWebView/HistoryStore.h>
#include <LibWebView/Identity/Service.h>
#include <LibWebView/IndexedDBRegistry.h>
#include <LibWebView/IndexedDBStore.h>
#include <LibWebView/PermissionManager.h>
#include <LibWebView/RequestServerManager.h>
#include <LibWebView/ServiceWorkerCacheStore.h>
#include <LibWebView/ServiceWorkerRegistry.h>
#include <LibWebView/ServiceWorkerStore.h>
#include <LibWebView/StorageJar.h>

namespace WebView {

static u64 s_next_id { 1 };

BrowsingSession::BrowsingSession(IsPrivate is_private, u64 session_id)
    : service_worker_registry(make<ServiceWorkerRegistry>(*this))
    , m_id(s_next_id++)
    , m_is_private(is_private)
    , m_session_id(session_id)
    , m_content_blocking_log_action_nonce(AK::generate_random_uuid())
    , m_temporary_dynamic_blocking_rule_nonce(AK::generate_random_uuid())
{
    VERIFY(m_session_id > 0);
}

bool BrowsingSession::may_start_download() const
{
    // A reset can replace the session before the old windows finish closing.
    return m_is_private == IsPrivate::No || Application::private_session_if_open().ptr() == this;
}

void BrowsingSession::remove_browsing_owner()
{
    VERIFY(m_browsing_owners);
    if (--m_browsing_owners || m_is_private == IsPrivate::No || !Application::is_initialized())
        return;

    m_browsing_has_ended = true;
    Application::the().private_browsing_did_end(*this);
}

BrowsingSession::~BrowsingSession()
{
    if (on_destroy) {
        auto callback = move(on_destroy);
        callback(*this);
    }

    // A private session can be destroyed while the browser is live; its queued compiler jobs must be settled before
    // the session's Manager/Runtime members are destroyed. During Application teardown the dispatcher has already
    // been shut down and makes this a no-op without touching the dead process manager or event loop.
    Customization::UserCSSCompilerDispatcher::the().cancel_session(m_session_id);
    if (m_is_private == IsPrivate::Yes && Application::is_initialized()) {
        RequestServerManager::the().retire_session(*this);
        if (!m_browsing_has_ended)
            Application::the().private_browsing_did_end(*this);
    }
    if (fetch_executor)
        fetch_executor->shutdown();
    IndexedDBRegistry::the().remove_session(m_id);
}

ErrorOr<String> BrowsingSession::content_blocking_log_action_handle(u64 sequence) const
{
    if (sequence == 0)
        return Error::from_string_literal("Content-blocking log entry sequence must be positive");
    return String::formatted("{}:{}:{}:{}", m_session_id, m_content_blocking_log_capture_epoch, sequence, m_content_blocking_log_action_nonce);
}

Optional<ContentBlockingLogEntry> BrowsingSession::content_blocking_log_entry_for_action_handle(StringView handle) const
{
    if (handle.is_empty() || handle.bytes().size() > 100)
        return {};

    auto parse_canonical_u64 = [](StringView text) -> Optional<u64> {
        if (text.is_empty() || text.bytes().size() > 20 || (text.bytes().size() > 1 && text[0] == '0'))
            return {};
        for (auto character : text.bytes()) {
            if (character < '0' || character > '9')
                return {};
        }
        return text.to_number<u64>();
    };

    auto first_separator = handle.find(':');
    if (!first_separator.has_value())
        return {};
    auto second_separator = handle.find(':', first_separator.value() + 1);
    if (!second_separator.has_value())
        return {};
    auto third_separator = handle.find(':', second_separator.value() + 1);
    if (!third_separator.has_value() || handle.find(':', third_separator.value() + 1).has_value())
        return {};

    auto session_id = parse_canonical_u64(handle.substring_view(0, first_separator.value()));
    auto epoch = parse_canonical_u64(handle.substring_view(first_separator.value() + 1, second_separator.value() - first_separator.value() - 1));
    auto sequence = parse_canonical_u64(handle.substring_view(second_separator.value() + 1, third_separator.value() - second_separator.value() - 1));
    auto nonce = handle.substring_view(third_separator.value() + 1);
    if (!session_id.has_value() || !epoch.has_value() || !sequence.has_value()
        || session_id.value() != m_session_id || epoch.value() != m_content_blocking_log_capture_epoch
        || nonce != m_content_blocking_log_action_nonce.bytes_as_string_view())
        return {};
    return m_content_blocking_log.entry_for_sequence(sequence.value());
}

static ErrorOr<Web::DynamicBlockingRule> canonical_dynamic_blocking_rule(StringView source, StringView destination, StringView type, Web::DynamicBlockingAction action)
{
    Web::DynamicContentBlockingRules canonicalizer;
    TRY(canonicalizer.set_rule(source, destination, type, action));
    auto serialized = canonicalizer.export_rules();
    auto line = serialized.bytes_as_string_view();
    auto source_end = line.find(' ');
    VERIFY(source_end.has_value());
    auto destination_end = line.find(' ', source_end.value() + 1);
    VERIFY(destination_end.has_value());
    auto type_end = line.find(' ', destination_end.value() + 1);
    VERIFY(type_end.has_value());

    return Web::DynamicBlockingRule {
        .source_host = TRY(String::from_utf8(line.substring_view(0, source_end.value()))),
        .destination_host = TRY(String::from_utf8(line.substring_view(source_end.value() + 1, destination_end.value() - source_end.value() - 1))),
        .type = TRY(String::from_utf8(line.substring_view(destination_end.value() + 1, type_end.value() - destination_end.value() - 1))),
        .action = action,
    };
}

ErrorOr<String> BrowsingSession::effective_dynamic_blocking_rules(StringView permanent_rules) const
{
    Web::DynamicContentBlockingRules rules;
    auto imported = TRY(rules.replace_rules(permanent_rules));
    if (!imported.diagnostics.is_empty())
        return Error::from_string_literal("Permanent dynamic rules could not be parsed");

    for (auto const& temporary : m_temporary_dynamic_blocking_rules)
        TRY(rules.set_rule(temporary.rule.source_host, temporary.rule.destination_host, temporary.rule.type, temporary.rule.action));

    return rules.export_rules();
}

ErrorOr<BrowsingSession::PreparedTemporaryDynamicBlockingRuleChange> BrowsingSession::prepare_temporary_dynamic_blocking_rule(StringView source, StringView destination, StringView type, Web::DynamicBlockingAction action, StringView permanent_rules) const
{
    if (action != Web::DynamicBlockingAction::Block && action != Web::DynamicBlockingAction::Allow && action != Web::DynamicBlockingAction::Noop)
        return Error::from_string_literal("Unknown temporary dynamic rule action");

    Web::DynamicContentBlockingRules effective;
    auto imported = TRY(effective.replace_rules(permanent_rules));
    if (!imported.diagnostics.is_empty())
        return Error::from_string_literal("Permanent dynamic rules could not be parsed");

    auto canonical_rule = TRY(canonical_dynamic_blocking_rule(source, destination, type, action));

    PreparedTemporaryDynamicBlockingRuleChange prepared;
    prepared.session_id = m_session_id;
    prepared.next_id = m_next_temporary_dynamic_blocking_rule_id;
    prepared.expected_revision = m_temporary_dynamic_blocking_rule_revision;
    prepared.expected_policy_revision = m_content_blocking_policy_revision;
    for (auto const& temporary : m_temporary_dynamic_blocking_rules) {
        auto const& rule = temporary.rule;
        if (rule.source_host == canonical_rule.source_host && rule.destination_host == canonical_rule.destination_host && rule.type == canonical_rule.type) {
            prepared.replaced_temporary_cell = true;
            if (rule.action == action) {
                prepared.action_handle = temporary.handle;
                prepared.did_change = false;
                prepared.rules = m_temporary_dynamic_blocking_rules;
                prepared.effective_rules = TRY(effective_dynamic_blocking_rules(permanent_rules));
                return prepared;
            }
            continue;
        }
        TRY(prepared.rules.try_append(temporary));
        TRY(effective.set_rule(rule.source_host, rule.destination_host, rule.type, rule.action));
    }

    if (prepared.next_id == NumericLimits<u64>::max())
        return Error::from_string_literal("Temporary dynamic rule handle space exhausted");
    ++prepared.next_id;

    auto permanent_rule_count = effective.rule_count();
    TRY(effective.set_rule(canonical_rule.source_host, canonical_rule.destination_host, canonical_rule.type, action));
    prepared.overrides_permanent_cell = effective.rule_count() == permanent_rule_count;

    auto handle = TRY(String::formatted("{}:{}:{}", m_session_id, prepared.next_id, m_temporary_dynamic_blocking_rule_nonce));
    prepared.action_handle = handle;
    prepared.did_change = true;
    TRY(prepared.rules.try_append({
        .handle = move(handle),
        .rule = {
            .source_host = canonical_rule.source_host,
            .destination_host = canonical_rule.destination_host,
            .type = canonical_rule.type,
            .action = action,
        },
    }));
    prepared.effective_rules = effective.export_rules();
    if (prepared.expected_revision == NumericLimits<u64>::max())
        return Error::from_string_literal("Temporary dynamic rule revision exhausted");
    return prepared;
}

ErrorOr<BrowsingSession::PreparedTemporaryDynamicBlockingRuleChange> BrowsingSession::prepare_revert_temporary_dynamic_blocking_rule(StringView handle, StringView permanent_rules) const
{
    if (handle.is_empty() || handle.bytes().size() > 128)
        return Error::from_string_literal("Temporary dynamic rule handle is invalid");

    auto first_separator = handle.find(':');
    if (!first_separator.has_value())
        return Error::from_string_literal("Temporary dynamic rule handle is invalid");
    auto second_separator = handle.find(':', first_separator.value() + 1);
    if (!second_separator.has_value() || handle.find(':', second_separator.value() + 1).has_value())
        return Error::from_string_literal("Temporary dynamic rule handle is invalid");

    auto parse_canonical_u64 = [](StringView text) -> Optional<u64> {
        if (text.is_empty() || text.bytes().size() > 20 || (text.bytes().size() > 1 && text[0] == '0'))
            return {};
        for (auto character : text.bytes()) {
            if (character < '0' || character > '9')
                return {};
        }
        return text.to_number<u64>();
    };

    auto session_id = parse_canonical_u64(handle.substring_view(0, first_separator.value()));
    auto id = parse_canonical_u64(handle.substring_view(first_separator.value() + 1, second_separator.value() - first_separator.value() - 1));
    auto nonce = handle.substring_view(second_separator.value() + 1);
    if (!session_id.has_value() || !id.has_value() || session_id.value() != m_session_id || nonce != m_temporary_dynamic_blocking_rule_nonce.bytes_as_string_view())
        return Error::from_string_literal("Temporary dynamic rule handle is stale or belongs to another session");

    auto found = m_temporary_dynamic_blocking_rules.find_if([&](auto const& rule) { return rule.handle == handle; });
    if (found == m_temporary_dynamic_blocking_rules.end())
        return Error::from_string_literal("Temporary dynamic rule no longer exists");

    PreparedTemporaryDynamicBlockingRuleChange prepared;
    prepared.session_id = m_session_id;
    prepared.next_id = m_next_temporary_dynamic_blocking_rule_id;
    prepared.expected_revision = m_temporary_dynamic_blocking_rule_revision;
    prepared.expected_policy_revision = m_content_blocking_policy_revision;
    prepared.action_handle = found->handle;
    prepared.did_change = true;
    for (auto const& temporary : m_temporary_dynamic_blocking_rules) {
        if (temporary.handle != handle)
            TRY(prepared.rules.try_append(temporary));
    }

    Web::DynamicContentBlockingRules effective;
    auto imported = TRY(effective.replace_rules(permanent_rules));
    if (!imported.diagnostics.is_empty())
        return Error::from_string_literal("Permanent dynamic rules could not be parsed");
    for (auto const& temporary : prepared.rules)
        TRY(effective.set_rule(temporary.rule.source_host, temporary.rule.destination_host, temporary.rule.type, temporary.rule.action));
    prepared.effective_rules = effective.export_rules();
    if (prepared.expected_revision == NumericLimits<u64>::max())
        return Error::from_string_literal("Temporary dynamic rule revision exhausted");
    return prepared;
}

ErrorOr<void> BrowsingSession::commit_temporary_dynamic_blocking_rule_change(PreparedTemporaryDynamicBlockingRuleChange&& prepared, Core::AnonymousBuffer effective_rules_buffer, u64 policy_revision)
{
    if (prepared.session_id != m_session_id)
        return Error::from_string_literal("Temporary dynamic rule change belongs to another session");
    if (prepared.expected_revision != m_temporary_dynamic_blocking_rule_revision || prepared.expected_policy_revision != m_content_blocking_policy_revision)
        return Error::from_string_literal("Temporary dynamic rule change is stale");
    if (!prepared.did_change)
        return {};
    if (prepared.next_id < m_next_temporary_dynamic_blocking_rule_id)
        return Error::from_string_literal("Temporary dynamic rule change is stale");
    if (policy_revision <= m_content_blocking_policy_revision)
        return Error::from_string_literal("Temporary dynamic rule policy revision is stale");
    if (!prepared.rules.is_empty() && !effective_rules_buffer.is_valid())
        return Error::from_string_literal("Temporary dynamic rule policy buffer is unavailable");
    m_temporary_dynamic_blocking_rules = move(prepared.rules);
    m_next_temporary_dynamic_blocking_rule_id = prepared.next_id;
    ++m_temporary_dynamic_blocking_rule_revision;
    if (m_temporary_dynamic_blocking_rules.is_empty())
        m_effective_dynamic_blocking_rules_buffer.clear();
    else
        m_effective_dynamic_blocking_rules_buffer = move(effective_rules_buffer);
    set_content_blocking_policy_revision(policy_revision);
    return {};
}

void BrowsingSession::commit_effective_dynamic_blocking_rules_buffer(Optional<Core::AnonymousBuffer> buffer, u64 policy_revision)
{
    m_effective_dynamic_blocking_rules_buffer = move(buffer);
    set_content_blocking_policy_revision(policy_revision);
}

Identity::IdentityService& BrowsingSession::identity_service()
{
    VERIFY(m_identity_service);
    return *m_identity_service;
}

Identity::IdentityService const& BrowsingSession::identity_service() const
{
    VERIFY(m_identity_service);
    return *m_identity_service;
}

void BrowsingSession::set_identity_service(NonnullOwnPtr<Identity::IdentityService> service)
{
    VERIFY(!m_identity_service);
    m_identity_service = service.release_nonnull<Identity::IdentityService>();
}

ErrorOr<void> BrowsingSession::set_content_blocking_log_enabled(bool enabled)
{
    if (m_content_blocking_log.enabled() == enabled)
        return {};
    if (m_content_blocking_log_capture_epoch == NumericLimits<u64>::max())
        return Error::from_string_literal("Content-blocking log capture epoch exhausted");

    ++m_content_blocking_log_capture_epoch;
    m_content_blocking_log.set_enabled(enabled);
    return {};
}

void BrowsingSession::add_reported_blocked_decision_count(u64 delta)
{
    if (delta > NumericLimits<u64>::max() - m_reported_blocked_decision_count)
        m_reported_blocked_decision_count = NumericLimits<u64>::max();
    else
        m_reported_blocked_decision_count += delta;
}

ErrorOr<void> BrowsingSession::clear_content_blocking_log()
{
    if (m_content_blocking_log_capture_epoch == NumericLimits<u64>::max() || m_content_blocking_statistics_epoch == NumericLimits<u64>::max())
        return Error::from_string_literal("Content-blocking log or statistics epoch exhausted");

    ++m_content_blocking_log_capture_epoch;
    ++m_content_blocking_statistics_epoch;
    m_reported_blocked_decision_count = 0;
    m_content_blocking_log.clear();
    return {};
}

NonnullRefPtr<BrowsingSession> BrowsingSession::create(IsPrivate is_private)
{
    static u64 next_session_id = 0;
    VERIFY(next_session_id < NumericLimits<u64>::max());
    auto session = adopt_ref(*new BrowsingSession(is_private, ++next_session_id));

    if (is_private == IsPrivate::Yes) {
        session->cookie_jar = CookieJar::create(IsPrivate::Yes);
        session->storage_jar = StorageJar::create();
        session->blob_url_store = make<BlobURLStore>();
        if (auto store = FileSystemStore::create_temporary(); store.is_error())
            warnln("Unable to create a file system store for a private session: {}", store.error());
        else
            session->file_system_store = store.release_value();
        session->hsts_store = HSTSStore::create();
    }

    return session;
}

ErrorOr<Customization::Manager*> BrowsingSession::ensure_customization_manager(ByteString const& profile_data_directory)
{
    if (m_customization_manager)
        return m_customization_manager.ptr();

    auto database = m_is_private == IsPrivate::Yes
        ? TRY(Database::Database::create_memory_backed({ .foreign_keys = Database::Database::ForeignKeys::Yes }))
        : TRY(Database::Database::create(profile_data_directory, "Customization"sv, { .foreign_keys = Database::Database::ForeignKeys::Yes }));
    m_customization_manager = TRY(Customization::Manager::create(move(database)));

    auto install_example = [&](StringView uri, auto install) -> ErrorOr<void> {
        auto resource = TRY(Core::Resource::load_from_uri(uri));
        if (!resource->is_file() || resource->data().size() > Customization::Manager::maximum_source_bytes)
            return Error::from_string_literal("Invalid bundled customization resource");
        auto source = TRY(String::from_utf8(resource->data()));
        return ((*m_customization_manager).*install)(source);
    };
    if (auto result = install_example("resource://ladybird/userscripts/youtube-windowed-fullscreen.user.js"sv, &Customization::Manager::install_bundled_youtube_windowed_userscript_once); result.is_error())
        warnln("Unable to install bundled YouTube fullscreen script: {}", result.error());
    if (auto result = install_example("resource://ladybird/userscripts/github-repository-file-list.user.js"sv, &Customization::Manager::install_bundled_github_repository_file_list_userscript_once); result.is_error())
        warnln("Unable to install bundled GitHub repository file list script: {}", result.error());
    if (auto result = install_example("resource://ladybird/userscripts/comic-clankify-everything.user.css"sv, &Customization::Manager::install_bundled_comic_clank_style_once); result.is_error())
        warnln("Unable to install bundled Comic Clankify style: {}", result.error());
    return m_customization_manager.ptr();
}

}
