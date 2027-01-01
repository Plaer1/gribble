/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Base64.h>
#include <AK/Checked.h>
#include <AK/Hex.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonParser.h>
#include <AK/JsonValue.h>
#include <AK/LexicalPath.h>
#include <AK/QuickSort.h>
#include <AK/Random.h>
#include <AK/ScopeGuard.h>
#include <AK/StringBuilder.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Promise.h>
#include <LibCore/Timer.h>
#include <LibCrypto/Hash/Hash.h>
#include <LibUserCSSCompilerClient/CompilerIdentity.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/Customization/DocumentScriptDescriptors.h>
#include <LibWeb/Customization/DocumentUserStyles.h>
#include <LibWebCommon/Customization/UserCSSMetadata.h>
#include <LibWebCommon/Customization/UserCSSResourcePolicy.h>
#include <LibWebCommon/Customization/UserCSSSections.h>
#include <LibWebCommon/Customization/UserCSSVariables.h>
#include <LibWebCommon/Customization/URLMatcher.h>
#include <LibWebCommon/Loader/ContentBlocking.h>
#include <LibWebCommon/Loader/DownloadFilename.h>
#include <LibWebView/Application.h>
#include <LibWebView/CanonicalNavigable.h>
#include <LibWebView/CanonicalTraversable.h>
#include <LibWebView/Customization/DependencyBatch.h>
#include <LibWebView/Customization/DependencyPlan.h>
#include <LibWebView/Customization/Manager.h>
#include <LibWebView/Customization/NetworkFetch.h>
#include <LibWebView/Customization/Runtime.h>
#include <LibWebView/Customization/UserscriptMetadata.h>
#include <LibWebView/Customization/ValueBroker.h>
#include <LibWebView/FileDownloader.h>
#include <LibWebView/ViewImplementation.h>
#include <LibWebView/WebContentClient.h>
#include <LibWebView/WebContentPage.h>

namespace WebView::Customization {

ErrorOr<size_t> estimate_dependency_snapshot_payload_size(ReadonlySpan<DependencySnapshotEntrySize> entries, size_t metadata_bytes)
{
    constexpr size_t json_escape_factor = 6;
    constexpr size_t max_payload = Runtime::maximum_script_gm_payload_bytes;
    size_t estimate = 2048;
    auto add_bounded = [&](size_t bytes) -> bool {
        if (bytes > max_payload - min(estimate, max_payload))
            return false;
        estimate += bytes;
        return true;
    };
    auto add_escaped = [&](size_t bytes) -> bool {
        if (bytes > max_payload / json_escape_factor)
            return false;
        return add_bounded(bytes * json_escape_factor);
    };
    // Metadata-derived strings are represented in both scriptInfo and scriptMetaStr,
    // and the approved grant/resource records repeat selected fields in `data`.
    // Four worst-case escaped copies covers those representations with margin.
    for (size_t copy = 0; copy < 4; ++copy) {
        if (!add_escaped(metadata_bytes))
            return Error::from_string_literal("Userscript GM metadata exceeds the bounded snapshot budget");
    }
    for (auto const& entry : entries) {
        if (entry.is_resource) {
            // Base64 uses only JSON-safe ASCII, so its body bytes need no escape multiplier.
            if (!add_bounded(entry.encoded_body_bytes)
                || !add_escaped(entry.url_bytes) || !add_escaped(entry.resource_name_bytes)
                || !add_escaped(256) || !add_bounded(512))
                return Error::from_string_literal("Userscript resource metadata exceeds the bounded snapshot budget");
        } else {
            if (!add_escaped(entry.encoded_body_bytes) || !add_bounded(64))
                return Error::from_string_literal("Userscript dependency payload exceeds the bounded snapshot budget");
        }
    }
    return estimate;
}

Optional<StringView> user_script_clipboard_mime_type(StringView mime_type)
{
    if (mime_type == "text/plain"sv)
        return "text/plain"sv;
    if (mime_type == "text/html"sv)
        return "text/html"sv;
    return {};
}

static constexpr size_t maximum_menu_name_bytes = 256;
static constexpr size_t maximum_menu_id_bytes = 64;
static constexpr size_t registry_prune_threshold = ExecutionRegistry::maximum_live_handles - 512;
static constexpr size_t maximum_document_script_snapshot_issues = 256;
static constexpr size_t maximum_execution_diagnostic_display_name_bytes = 256;
static constexpr size_t maximum_source_download_bytes = 2 * 1024 * 1024;
static constexpr size_t maximum_bulk_value_data_bytes = 4 * 1024 * 1024;
static constexpr size_t maximum_bulk_value_encoded_bytes = 6 * 1024 * 1024;

struct Runtime::PreparedScript : public RefCounted<PreparedScript> {
    String incarnation;
    u32 revision { 0 };
    size_t source_bytes { 0 };
    Metadata metadata;
    String header_text;
    Optional<Web::Customization::URLMatcher> matcher;
    bool cache_matcher { false };
};

RefPtr<Runtime::PreparedScript> Runtime::prepare_script(RevisionedInstallation const& revisioned)
{
    auto const& installation = revisioned.installation;
    if (auto existing = m_prepared_scripts.get(installation.id); existing.has_value()) {
        if ((*existing)->revision == revisioned.revision && (*existing)->incarnation == revisioned.installation_incarnation)
            return *existing;
        m_prepared_scripts.remove(installation.id);
    }

    auto parsed = parse_userscript_metadata(installation.source);
    if (!parsed.metadata.has_value() || !parsed.metadata_comment_range.has_value())
        return {};
    auto prepared = adopt_ref(*new PreparedScript);
    prepared->incarnation = revisioned.installation_incarnation;
    prepared->revision = revisioned.revision;
    prepared->source_bytes = installation.source.bytes().size();
    prepared->metadata = parsed.metadata.release_value();
    auto range = *parsed.metadata_comment_range;
    prepared->header_text = MUST(String::from_utf8(installation.source.bytes_as_string_view().substring_view(range.start, range.end - range.start)));

    // Retain bounded metadata, never script bodies or per-document grants and decisions.
    // Snapshots walk the same ordered set. Keep the first entries when full to avoid
    // evicting and recompiling the entire set on every navigation beyond the cap.
    if (m_prepared_scripts.size() < 32 && prepared->header_text.bytes().size() <= 16 * KiB
        && prepared->metadata.raw_directives.size() <= 128 && installation.id.bytes().size() <= 256
        && prepared->incarnation.bytes().size() <= 256) {
        // ECMAScript program size is opaque. Keep its source metadata but compile it per snapshot.
        auto regex_pattern = [](String const& pattern) { return pattern.starts_with('/'); };
        prepared->cache_matcher = !prepared->metadata.includes.first_matching(regex_pattern).has_value()
            && !prepared->metadata.excludes.first_matching(regex_pattern).has_value();
        m_prepared_scripts.set(installation.id, prepared);
    }
    return prepared;
}

struct Runtime::XhrRequest : public RefCounted<XhrRequest> {
    NonnullRefPtr<WebContentPage> page;
    String token;
    u64 request_id { 0 };
    String installation_id;
    Vector<String> connects;
    Optional<URL::URL> self_url;
    ByteString method;
    URL::URL url;
    NonnullRefPtr<HTTP::HeaderList> headers { HTTP::HeaderList::create() };
    ByteBuffer body;
    bool anonymous { false };
    size_t redirects { 0 };
    u64 last_progress_report { 0 };
    bool response_headers_received { false };
    bool response_is_redirect { false };
    Optional<u64> buffered_progress_loaded;
    Optional<u64> buffered_progress_total;
    RefPtr<NetworkFetch> fetch;
    RefPtr<Core::Timer> timeout_timer;
    bool finished { false };

    explicit XhrRequest(NonnullRefPtr<WebContentPage> page)
        : page(move(page))
    {
    }
};

struct DependencyFetchState : public RefCounted<DependencyFetchState> {
    Vector<ByteString> values;
    Vector<NonnullRefPtr<NetworkFetch>> fetches;
};

struct Runtime::DownloadRequest : public RefCounted<DownloadRequest> {
    NonnullRefPtr<WebContentPage> page;
    String token;
    u64 request_id { 0 };

    bool canceled { false };

    explicit DownloadRequest(NonnullRefPtr<WebContentPage> page)
        : page(move(page))
    {
    }
};

static String open_tab_handle_key(StringView token, u64 handle_id)
{
    return MUST(String::formatted("{}:{}", token, handle_id));
}

class Runtime::DownloadWatcher final : public FileDownloaderObserver {
public:
    AK_ALLOC_WITH_KMALLOC;

    explicit DownloadWatcher(Runtime& runtime)
        : m_runtime(runtime)
    {
    }

    virtual void download_updated(FileDownloader::Download const& download) override
    {
        switch (download.status) {
        case FileDownloader::DownloadStatus::Completed:
            m_runtime.download_finished(download.id, true, {});
            break;
        case FileDownloader::DownloadStatus::Failed:
            m_runtime.download_finished(download.id, false, download.error.value_or("Download failed"_string));
            break;
        case FileDownloader::DownloadStatus::Canceled:
            m_runtime.download_finished(download.id, false, "Download was canceled"_string);
            break;
        default:
            break;
        }
    }

    virtual void download_removed(u64 id, IsPrivate) override
    {
        m_runtime.download_finished(id, false, "Download was removed"_string);
    }

private:
    Runtime& m_runtime;
};

static String token_to_hex(CapabilityToken const& token)
{
    return MUST(String::from_byte_string(encode_hex(token.bytes.span())));
}

static Optional<CapabilityToken> token_from_hex(StringView hex)
{
    if (hex.length() != 64)
        return {};
    auto decoded = decode_hex(hex);
    if (decoded.is_error() || decoded.value().size() != 32)
        return {};
    CapabilityToken token;
    decoded.value().bytes().copy_to(token.bytes.span());
    return token;
}

Vector<Capability> capabilities_for_grants(ReadonlySpan<String> grants)
{
    struct Mapping {
        StringView grant;
        Capability capability;
    };
    static constexpr Mapping mappings[] = {
        { "GM_getValue"sv, Capability::ValueRead },
        { "GM.getValue"sv, Capability::ValueRead },
        { "GM_listValues"sv, Capability::ValueRead },
        { "GM.listValues"sv, Capability::ValueRead },
        { "GM_getValues"sv, Capability::ValueRead },
        { "GM.getValues"sv, Capability::ValueRead },
        { "GM_addValueChangeListener"sv, Capability::ValueRead },
        { "GM.addValueChangeListener"sv, Capability::ValueRead },
        { "GM_removeValueChangeListener"sv, Capability::ValueRead },
        { "GM.removeValueChangeListener"sv, Capability::ValueRead },
        { "GM_setValue"sv, Capability::ValueWrite },
        { "GM.setValue"sv, Capability::ValueWrite },
        { "GM_setValues"sv, Capability::ValueWrite },
        { "GM.setValues"sv, Capability::ValueWrite },
        { "GM_deleteValue"sv, Capability::ValueWrite },
        { "GM.deleteValue"sv, Capability::ValueWrite },
        { "GM_deleteValues"sv, Capability::ValueWrite },
        { "GM.deleteValues"sv, Capability::ValueWrite },
        { "GM_addStyle"sv, Capability::AddStyle },
        { "GM.addStyle"sv, Capability::AddStyle },
        { "GM_addElement"sv, Capability::AddStyle },
        { "GM.addElement"sv, Capability::AddStyle },
        { "GM_registerMenuCommand"sv, Capability::Menu },
        { "GM.registerMenuCommand"sv, Capability::Menu },
        { "GM_unregisterMenuCommand"sv, Capability::Menu },
        { "GM.unregisterMenuCommand"sv, Capability::Menu },
        { "GM_openInTab"sv, Capability::OpenTab },
        { "GM.openInTab"sv, Capability::OpenTab },
        { "GM_setClipboard"sv, Capability::Clipboard },
        { "GM.setClipboard"sv, Capability::Clipboard },
        { "GM_notification"sv, Capability::Notification },
        { "GM.notification"sv, Capability::Notification },
        { "GM_xmlhttpRequest"sv, Capability::Network },
        { "GM.xmlHttpRequest"sv, Capability::Network },
        { "GM.xmlhttpRequest"sv, Capability::Network },
        { "GM_download"sv, Capability::Download },
        { "GM.download"sv, Capability::Download },
        { "GM_getResourceText"sv, Capability::Resources },
        { "GM.getResourceText"sv, Capability::Resources },
        { "GM_getResourceURL"sv, Capability::Resources },
        { "GM.getResourceUrl"sv, Capability::Resources },
        { "GM.getResourceURL"sv, Capability::Resources },
        { "GM_getTab"sv, Capability::TabStorage },
        { "GM_saveTab"sv, Capability::TabStorage },
        { "GM.getTab"sv, Capability::TabStorage },
        { "GM.saveTab"sv, Capability::TabStorage },
        { "GM_getTabs"sv, Capability::TabStorage },
        { "GM.getTabs"sv, Capability::TabStorage },
    };
    Vector<Capability> capabilities;
    for (auto const& grant : grants) {
        for (auto const& mapping : mappings) {
            if (grant == mapping.grant && !capabilities.contains_slow(mapping.capability))
                capabilities.append(mapping.capability);
        }
    }
    // Writers can always read back what they wrote.
    return capabilities;
}

static bool has_any_grant(ReadonlySpan<String> grants, ReadonlySpan<StringView> required)
{
    for (auto const& grant : grants) {
        for (auto name : required) {
            if (grant == name)
                return true;
        }
    }
    return false;
}

bool connect_allows(ReadonlySpan<String> connects, URL::URL const& target, Optional<URL::URL> const& self_url)
{
    if (target.scheme() != "http"sv && target.scheme() != "https"sv)
        return false;
    auto host = ByteString(target.serialized_host()).to_lowercase();
    if (host.is_empty())
        return false;
    // The page's own host is always reachable, matching Tampermonkey's implicit "self".
    if (self_url.has_value() && self_url->serialized_host().equals_ignoring_ascii_case(host))
        return true;
    for (auto const& entry : connects) {
        auto pattern = entry.bytes_as_string_view().trim_whitespace();
        if (pattern == "*"sv)
            return true;
        if (pattern.equals_ignoring_ascii_case("self"sv))
            continue;
        if (pattern.equals_ignoring_ascii_case("localhost"sv) && (host == "localhost"sv || host == "127.0.0.1"sv || host == "[::1]"sv))
            return true;
        auto pattern_lower = ByteString(pattern).to_lowercase();
        if (pattern_lower.starts_with("*."sv))
            pattern_lower = pattern_lower.substring(2);
        if (host == pattern_lower)
            return true;
        if (host.length() > pattern_lower.length() + 1 && host.ends_with(pattern_lower) && host[host.length() - pattern_lower.length() - 1] == '.')
            return true;
    }
    return false;
}

Optional<URL::URL> install_page_for_navigation(URL::URL const& url)
{
    if (url.scheme() != "http"sv && url.scheme() != "https"sv && url.scheme() != "file"sv)
        return {};
    auto path = url.serialize_path();
    if (!path.ends_with(".user.js"sv, CaseSensitivity::CaseInsensitive) && !path.ends_with(".user.css"sv, CaseSensitivity::CaseInsensitive))
        return {};
    if (url.scheme() == "file"sv)
        return {};
    auto encoded = URL::percent_encode(url.serialize(), URL::PercentEncodeSet::Component);
    return URL::Parser::basic_parse(ByteString::formatted("about:customization?install={}", encoded));
}

Runtime::Runtime(Manager& manager, BrowsingSession& session)
    : m_manager(manager)
    , m_session(session.make_weak_ptr())
    , m_is_private(session.is_private())
    , m_registry([this](ExecutionContext const& context) {
        return is_context_current(context);
    })
{
}

bool Runtime::is_context_current(ExecutionContext const& context) const
{
    auto* session = m_session.ptr();
    if (!session)
        return false;

    for (auto const& entry : m_tokens) {
        auto const& record = entry.value;
        if (!(record.context == context))
            continue;

        auto const& page = *record.page;
        auto tab_id = tab_storage_numeric_id(page.view());
        if (!page.is_open() || &page.view().session() != session || !tab_id.has_value() || context.tab_id != *tab_id)
            return false;
        if (context.frame_id != record.navigable_id || !page.view().has_traversable())
            return false;

        auto navigable = page.view().traversable().find(context.frame_id);
        if (!navigable.has_value())
            return false;
        auto const& active_document = navigable->active_document();
        return active_document.id() == context.document_id && active_document.host().ptr() == &page;
    }
    return false;
}

Optional<Runtime::TabStorageEntry::Identity> Runtime::tab_storage_identity(ViewImplementation const& view) const
{
    using Identity = TabStorageEntry::Identity;
    if (auto logical_identity = view.logical_tab_identity(); logical_identity.has_value()) {
        if (!logical_identity->is_valid())
            return {};
        return Identity { .kind = Identity::Kind::LogicalTab, .logical_tab = *logical_identity };
    }
    return Identity { .kind = Identity::Kind::UntrackedView, .view_id = view.view_id() };
}

Optional<i64> Runtime::tab_storage_numeric_id(ViewImplementation const& view) const
{
    constexpr u64 maximum_safe_javascript_tab_id = 9007199254740991ULL;
    if (auto logical_identity = view.logical_tab_identity(); logical_identity.has_value()) {
        if (!logical_identity->is_valid() || static_cast<u64>(logical_identity->tab_id) > maximum_safe_javascript_tab_id)
            return {};
        return logical_identity->tab_id;
    }
    if (view.view_id() >= maximum_safe_javascript_tab_id)
        return {};
    return static_cast<i64>(view.view_id() + 1);
}

bool Runtime::is_token_current(StringView token_hex)
{
    auto record = m_tokens.get(token_hex);
    if (!record.has_value() || !is_context_current(record->context))
        return false;
    auto active = m_manager.store().active_revisioned_installation(record->installation_id);
    return !active.is_error()
        && active.value().has_value()
        && active.value()->is_active
        && active.value()->installation.enabled
        && active.value()->installation.kind == Kind::Script
        && active.value()->revision == record->revision;
}

Runtime::~Runtime()
{
    for (auto& xhr : m_xhrs) {
        if (xhr.value->fetch)
            xhr.value->fetch->cancel();
        if (xhr.value->timeout_timer)
            xhr.value->timeout_timer->stop();
    }
    Vector<u64> download_ids;
    for (auto const& download : m_downloads)
        download_ids.append(download.key);
    if (Application::is_initialized()) {
        for (auto id : download_ids)
            Application::the().file_downloader().cancel_download(id);
    }
    Vector<String> handle_keys;
    for (auto const& handle : m_open_tab_handles)
        handle_keys.append(handle.key);
    for (auto const& key : handle_keys) {
        auto handle = m_open_tab_handles.take(key);
        if (!handle.has_value())
            continue;
        if (auto view = ViewImplementation::find_view_by_id(handle->target_view_id); view.has_value())
            view->remove_close_listener(handle->close_listener_id);
    }
    Vector<u64> tab_view_ids;
    for (auto const& listener : m_tab_storage_close_listener_ids)
        tab_view_ids.append(listener.key);
    for (auto view_id : tab_view_ids) {
        if (auto view = ViewImplementation::find_view_by_id(view_id); view.has_value())
            view->remove_close_listener(*m_tab_storage_close_listener_ids.get(view_id));
    }
    Vector<u64> execution_view_ids;
    for (auto const& listener : m_execution_status_close_listener_ids)
        execution_view_ids.append(listener.key);
    for (auto view_id : execution_view_ids) {
        if (auto view = ViewImplementation::find_view_by_id(view_id); view.has_value())
            view->remove_close_listener(*m_execution_status_close_listener_ids.get(view_id));
    }
    m_tab_storage.clear();
    m_tab_storage_close_listener_ids.clear();
    m_document_script_execution_statuses.clear();
    m_execution_status_close_listener_ids.clear();
    m_tab_storage_bytes = 0;
}

ExecutionOwner& Runtime::owner_for(WebContentClient const& client)
{
    auto child_id = client.child_id();
    auto it = m_owners.find(child_id);
    if (it != m_owners.end())
        return *it->value;
    auto owner = ExecutionOwner::create();
    m_owners.set(child_id, owner);
    return *m_owners.get(child_id).value();
}

void Runtime::revoke_token(String const& token_hex)
{
    auto record = m_tokens.take(token_hex);
    if (!record.has_value())
        return;
    m_registry.revoke(record->token);
    discard_open_tab_handles(token_hex);
    Vector<String> xhr_keys;
    for (auto const& xhr : m_xhrs) {
        if (xhr.value->token == token_hex)
            xhr_keys.append(xhr.key);
    }
    for (auto const& key : xhr_keys) {
        auto xhr = m_xhrs.take(key);
        if (!xhr.has_value())
            continue;
        xhr.value()->finished = true;
        if (xhr.value()->fetch)
            xhr.value()->fetch->cancel();
        if (xhr.value()->timeout_timer)
            xhr.value()->timeout_timer->stop();
    }
    Vector<u64> download_ids;
    for (auto const& download : m_downloads) {
        if (download.value->token == token_hex)
            download_ids.append(download.key);
    }
    for (auto id : download_ids)
        Application::the().file_downloader().cancel_download(id);
}

void Runtime::discard_open_tab_handles(StringView token_hex)
{
    Vector<String> keys;
    for (auto const& handle : m_open_tab_handles) {
        if (handle.value.token == token_hex)
            keys.append(handle.key);
    }
    for (auto const& key : keys) {
        auto handle = m_open_tab_handles.take(key);
        if (!handle.has_value())
            continue;
        if (auto view = ViewImplementation::find_view_by_id(handle->target_view_id); view.has_value())
            view->remove_close_listener(handle->close_listener_id);
    }
}

void Runtime::opened_tab_closed(u64 view_id)
{
    Vector<String> keys;
    for (auto const& handle : m_open_tab_handles) {
        if (handle.value.target_view_id == view_id)
            keys.append(handle.key);
    }
    for (auto const& key : keys) {
        auto handle = m_open_tab_handles.take(key);
        if (!handle.has_value() || !is_token_current(handle->token))
            continue;
        JsonObject message;
        message.set("type"sv, "tab-closed"sv);
        message.set("handleId"sv, handle->handle_id);
        handle->opener_page->async_customization_gm_dispatch(handle->token, {}, message.serialized());
    }
}

void Runtime::clear_tab_storage_for_untracked_view(u64 view_id)
{
    m_tab_storage.remove_all_matching([&](auto const& entry) {
        if (entry.identity.kind != TabStorageEntry::Identity::Kind::UntrackedView || entry.identity.view_id != view_id)
            return false;
        m_tab_storage_bytes -= entry.serialized_tab.bytes().size();
        return true;
    });
    m_tab_storage_close_listener_ids.remove(view_id);
}

void Runtime::forget_logical_tab_identity(LogicalTabIdentity const& identity)
{
    if (!identity.is_valid())
        return;
    m_tab_storage.remove_all_matching([&](auto const& entry) {
        if (entry.identity.kind != TabStorageEntry::Identity::Kind::LogicalTab || !(entry.identity.logical_tab == identity))
            return false;
        m_tab_storage_bytes -= entry.serialized_tab.bytes().size();
        return true;
    });
}

void Runtime::clear_tab_storage_for_installation(StringView installation_id)
{
    m_tab_storage.remove_all_matching([&](auto const& entry) {
        if (entry.installation_id != installation_id)
            return false;
        m_tab_storage_bytes -= entry.serialized_tab.bytes().size();
        return true;
    });
    Vector<u64> empty_listener_views;
    for (auto const& listener : m_tab_storage_close_listener_ids) {
        bool still_has_data = m_tab_storage.find_if([&](auto const& entry) {
            return entry.identity.kind == TabStorageEntry::Identity::Kind::UntrackedView && entry.identity.view_id == listener.key;
        }) != m_tab_storage.end();
        if (!still_has_data)
            empty_listener_views.append(listener.key);
    }
    for (auto view_id : empty_listener_views) {
        auto listener_id = m_tab_storage_close_listener_ids.take(view_id);
        if (listener_id.has_value()) {
            if (auto view = ViewImplementation::find_view_by_id(view_id); view.has_value())
                view->remove_close_listener(*listener_id);
        }
    }
}

void Runtime::ensure_tab_storage_close_listener(WebContentPage& page)
{
    auto view_id = page.view().view_id();
    auto identity = tab_storage_identity(page.view());
    if (!identity.has_value() || identity->kind != TabStorageEntry::Identity::Kind::UntrackedView)
        return;
    if (m_tab_storage_close_listener_ids.contains(view_id))
        return;
    auto listener_id = page.view().add_close_listener([this, view_id] {
        clear_tab_storage_for_untracked_view(view_id);
    });
    m_tab_storage_close_listener_ids.set(view_id, listener_id);
}

void Runtime::clear_execution_statuses_for_view(u64 view_id)
{
    m_document_script_execution_statuses.remove_all_matching([&](auto const& status) { return status.view_id == view_id; });
    m_document_user_style_activity_statuses.remove_all_matching([&](auto const& status) { return status.view_id == view_id; });
    m_incomplete_site_activity_views.remove(view_id);
    m_execution_status_close_listener_ids.remove(view_id);
}

void Runtime::ensure_execution_status_close_listener(WebContentPage& page)
{
    auto view_id = page.view().view_id();
    if (m_execution_status_close_listener_ids.contains(view_id))
        return;
    auto listener_id = page.view().add_close_listener([this, view_id] {
        clear_execution_statuses_for_view(view_id);
    });
    m_execution_status_close_listener_ids.set(view_id, listener_id);
}

void Runtime::revoke_navigable(WebContentClient const& client, Web::HTML::CrossProcessId navigable_id)
{
    auto owner = m_owners.get(client.child_id());
    Vector<String> tokens;
    for (auto const& entry : m_tokens) {
        if (owner.has_value()
            && entry.value.owner.ptr() == owner.value()
            && entry.value.navigable_id == navigable_id)
            tokens.append(entry.key);
    }
    for (auto const& token : tokens)
        revoke_token(token);
    m_navigable_order.remove_all_matching([&](auto const& key) {
        return owner.has_value() && key.owner.ptr() == owner.value() && key.navigable_id == navigable_id;
    });
}

void Runtime::web_content_client_disconnected(WebContentClient& client)
{
    auto owner = m_owners.get(client.child_id());
    if (!owner.has_value())
        return;

    NonnullRefPtr<ExecutionOwner> owner_ref = *owner.value();
    Vector<String> tokens;
    for (auto const& entry : m_tokens) {
        if (entry.value.owner.ptr() == owner_ref.ptr())
            tokens.append(entry.key);
    }
    for (auto const& token : tokens)
        revoke_token(token);

    m_navigable_order.remove_all_matching([&](auto const& key) {
        return key.owner.ptr() == owner_ref.ptr();
    });

    Vector<Web::PageId> page_ids;
    client.for_each_page([&](WebContentPage& page) {
        page_ids.append(page.id());
        return IterationDecision::Continue;
    });
    m_document_script_snapshot_statuses.remove_all_matching([&](auto const& status) {
        return page_ids.contains_slow(status.page_id);
    });
    m_document_script_execution_statuses.remove_all_matching([&](auto const& status) {
        return page_ids.contains_slow(status.page_id);
    });
    m_document_user_style_activity_statuses.remove_all_matching([&](auto const& status) {
        return page_ids.contains_slow(status.page_id);
    });

    m_document_script_snapshot_issues.clear();
    for (auto const& status : m_document_script_snapshot_statuses) {
        for (auto const& issue : status.issues) {
            if (m_document_script_snapshot_issues.size() >= 128)
                break;
            m_document_script_snapshot_issues.append(issue);
        }
        if (m_document_script_snapshot_issues.size() >= 128)
            break;
    }

    // Drop the map's owning reference only after tokens and LRU keys have stopped retaining it.
    if (auto current_owner = m_owners.get(client.child_id()); current_owner.has_value() && current_owner.value() == owner_ref.ptr())
        m_owners.remove(client.child_id());
}

void Runtime::document_did_commit(Web::HTML::CrossProcessId navigable_id, Web::HTML::CrossProcessId displaced_document_id)
{
    Vector<String> tokens;
    for (auto const& entry : m_tokens) {
        if (entry.value.context.frame_id == navigable_id && entry.value.context.document_id == displaced_document_id)
            tokens.append(entry.key);
    }
    for (auto const& token : tokens)
        revoke_token(token);

    // Population can issue the destination document's token before commit. Remove only the displaced
    // document's LRU entry so the new entry, including one under the same owner, remains eligible.
    m_navigable_order.remove_all_matching([&](auto const& key) {
        return key.navigable_id == navigable_id
            && key.document_id.has_value()
            && key.document_id.value() == displaced_document_id;
    });
    m_document_script_snapshot_statuses.remove_all_matching([&](auto const& status) {
        return status.navigable_id == navigable_id && status.document_id == displaced_document_id;
    });
    m_document_script_execution_statuses.remove_all_matching([&](auto const& status) {
        return status.navigable_id == navigable_id && status.document_id == displaced_document_id;
    });
    m_document_user_style_activity_statuses.remove_all_matching([&](auto const& status) {
        return status.navigable_id == navigable_id && status.document_id == displaced_document_id;
    });
    m_document_script_snapshot_issues.clear();
    for (auto const& status : m_document_script_snapshot_statuses) {
        for (auto const& issue : status.issues) {
            if (m_document_script_snapshot_issues.size() >= 128)
                return;
            m_document_script_snapshot_issues.append(issue);
        }
    }
}

void Runtime::navigation_population_failed(WebContentPage& host, Web::HTML::CrossProcessId navigable_id, Utf16String const& navigation_id)
{
    Vector<String> tokens;
    for (auto const& entry : m_tokens) {
        if (entry.value.page.ptr() == &host && entry.value.navigable_id == navigable_id && entry.value.navigation_id == navigation_id)
            tokens.append(entry.key);
    }
    for (auto const& token : tokens)
        revoke_token(token);

    m_document_script_snapshot_statuses.remove_all_matching([&](auto const& status) {
        return status.page_id == host.id() && status.view_id == host.view().view_id()
            && status.navigable_id == navigable_id && status.navigation_id == navigation_id;
    });
    m_document_script_execution_statuses.remove_all_matching([&](auto const& status) {
        return status.page_id == host.id() && status.view_id == host.view().view_id()
            && status.navigable_id == navigable_id && status.navigation_id == navigation_id;
    });
    m_document_user_style_activity_statuses.remove_all_matching([&](auto const& status) {
        return status.page_id == host.id() && status.view_id == host.view().view_id()
            && status.navigable_id == navigable_id && status.navigation_id == navigation_id;
    });
    m_document_script_snapshot_issues.clear();
    for (auto const& status : m_document_script_snapshot_statuses) {
        for (auto const& issue : status.issues) {
            if (m_document_script_snapshot_issues.size() >= 128)
                return;
            m_document_script_snapshot_issues.append(issue);
        }
    }
}

void Runtime::prune_registry_if_needed()
{
    // Do not use is_context_current() here: a destination token may be issued before its commit
    // while another frame populates. Retire only tokens whose page or navigable is demonstrably gone.
    Vector<String> closed;
    for (auto const& entry : m_tokens) {
        auto const& page = *entry.value.page;
        if (!page.is_open()) {
            closed.append(entry.key);
            continue;
        }
        bool navigable_is_gone = !page.view().has_traversable()
            || !page.view().traversable().find(entry.value.navigable_id).has_value();
        if (navigable_is_gone)
            closed.append(entry.key);
    }
    for (auto const& token : closed)
        revoke_token(token);
    m_navigable_order.remove_all_matching([&](auto const& key) {
        for (auto const& entry : m_tokens) {
            if (key.owner.ptr() == entry.value.owner.ptr()
                && key.navigable_id == entry.value.navigable_id
                && (!key.document_id.has_value() || key.document_id.value() == entry.value.context.document_id))
                return false;
        }
        return true;
    });
    while (m_registry.live_handle_count() > registry_prune_threshold && !m_navigable_order.is_empty()) {
        auto oldest = m_navigable_order.take_first();
        Vector<String> tokens;
        for (auto const& entry : m_tokens) {
            if (entry.value.owner.ptr() == oldest.owner.ptr()
                && entry.value.navigable_id == oldest.navigable_id
                && (!oldest.document_id.has_value() || oldest.document_id.value() == entry.value.context.document_id))
                tokens.append(entry.key);
        }
        for (auto const& token : tokens)
            revoke_token(token);
    }
}

static StringView run_at_name(RunAt run_at)
{
    switch (run_at) {
    case RunAt::DocumentStart:
        return "document-start"sv;
    case RunAt::DocumentEnd:
        return "document-end"sv;
    case RunAt::Idle:
        return "document-idle"sv;
    }
    return "document-end"sv;
}

static JsonArray string_array(ReadonlySpan<String> values)
{
    JsonArray array;
    for (auto const& value : values)
        array.must_append(value);
    return array;
}

String Runtime::installation_incarnation(StringView installation_id)
{
    if (auto existing = m_installation_incarnations.get(installation_id); existing.has_value())
        return *existing;
    auto incarnation = generate_random_uuid();
    m_installation_incarnations.set(MUST(String::from_utf8(installation_id)), incarnation);
    return incarnation;
}

DocumentScriptSnapshotPayload Runtime::document_script_snapshot(WebContentPage& host, Web::HTML::CrossProcessId navigable_id, Utf16String const& navigation_id, Optional<Web::HTML::CrossProcessId> document_id, Optional<URL::URL> const& destination_url, bool destination_document_available, bool destination_is_browser_owned)
{
    revoke_navigable(host.client(), navigable_id);
    prune_registry_if_needed();

    Vector<Web::Customization::WireDocumentScriptDescriptor> descriptors;
    Vector<String> descriptor_display_names;
    Vector<String> descriptor_installation_incarnations;
    Vector<Web::Customization::WireDocumentScriptValueSet> value_sets;
    DocumentScriptSnapshotPayload snapshot;
    size_t value_blob_estimate = 8;
    size_t value_entry_count = 0;
    size_t total_source_bytes = 0;
    size_t total_dependency_encoded_bytes = 0;
    size_t total_gm_payload_estimate = 0;
    auto& store = m_manager.store();

    // One ordered catalog for both injectors. Each side still reads and verifies its active revision.
    auto candidates = store.injection_candidates();
    host.async_set_customization_user_styles(user_style_set(candidates));

    auto remember_status = [&] {
        if (!document_id.has_value())
            return;
        m_document_script_snapshot_statuses.remove_all_matching([&](auto const& status) {
            return status.page_id == host.id() && status.view_id == host.view().view_id() && status.navigable_id == navigable_id;
        });
        SnapshotStatus status {
            .page_id = host.id(),
            .view_id = host.view().view_id(),
            .navigable_id = navigable_id,
            .navigation_id = navigation_id,
            .document_id = *document_id,
            .issues = snapshot.issues,
        };
        for (auto const& descriptor : descriptors) {
            status.expected_installation_ids.append(descriptor.installation_id);
            status.expected_revisions.append(descriptor.revision);
        }
        for (auto const& issue : snapshot.issues) {
            if (issue.installation_id.is_empty() || status.expected_installation_ids.contains([&](auto const& existing) { return existing == issue.installation_id; }))
                continue;
            status.expected_installation_ids.append(issue.installation_id);
            status.expected_revisions.append(issue.revision);
        }
        ExecutionReportStatus execution_status {
            .page_id = host.id(),
            .view_id = host.view().view_id(),
            .navigable_id = navigable_id,
            .navigation_id = navigation_id,
            .document_id = *document_id,
            .document_url = destination_url.value_or(host.view().url()),
        };
        for (size_t index = 0; index < descriptors.size(); ++index) {
            auto const& descriptor = descriptors[index];
            execution_status.expected_installation_ids.append(descriptor.installation_id);
            execution_status.expected_installation_incarnations.append(descriptor_installation_incarnations[index]);
            execution_status.expected_revisions.append(descriptor.revision);
            execution_status.expected_stage_indices.append(static_cast<u8>(descriptor.stage));
            execution_status.expected_display_names.append(descriptor_display_names[index]);
        }
        m_document_script_execution_statuses.remove_all_matching([&](auto const& existing) {
            return existing.page_id == execution_status.page_id && existing.view_id == execution_status.view_id
                && existing.navigable_id == execution_status.navigable_id && existing.document_id == execution_status.document_id;
        });
        if (m_document_script_execution_statuses.size() >= 256) {
            m_incomplete_site_activity_views.set(m_document_script_execution_statuses.first().view_id);
            m_document_script_execution_statuses.take_first();
        }
        m_document_script_execution_statuses.append(move(execution_status));
        ensure_execution_status_close_listener(host);
        if (m_document_script_snapshot_statuses.size() >= 256)
            m_document_script_snapshot_statuses.take_first();
        m_document_script_snapshot_statuses.append(move(status));
        m_document_script_snapshot_issues.clear();
        for (auto const& record : m_document_script_snapshot_statuses) {
            for (auto const& issue : record.issues) {
                if (m_document_script_snapshot_issues.size() >= 128)
                    return;
                m_document_script_snapshot_issues.append(issue);
            }
        }
    };

    if (!destination_document_available) {
        remember_status();
        return {};
    }

    auto const& settings = Application::settings();
    bool global_site_allowed = !settings.customization_site_has_disabled_hosts(CustomizationSiteKind::Userscripts);
    if (destination_is_browser_owned && destination_url.has_value()) {
        auto destination_host = Web::content_blocking_site(*destination_url);
        global_site_allowed = destination_host.has_value()
            ? settings.customization_site_enabled_for_host(CustomizationSiteKind::Userscripts, *destination_host)
            : !settings.customization_site_has_disabled_hosts(CustomizationSiteKind::Userscripts);
    }
    if (!global_site_allowed) {
        snapshot.issues.append({ {}, 0, "site-script-gate-unresolved-or-disabled"_string });
        remember_status();
        return {};
    }

    if (candidates.is_error()) {
        warnln("Customization: unable to list installations for snapshot: {}", candidates.error());
        snapshot.issues.append({ {}, 0, "installation-list-failed"_string });
        remember_status();
        return {};
    }
    for (auto const& summary : candidates.value()) {
        if (summary.kind != Kind::Script)
            continue;
        auto skip = [&](StringView reason) {
            dbgln("Customization: not running '{}' ({}): {}", summary.name, summary.id, reason);
            if (snapshot.issues.size() < maximum_document_script_snapshot_issues) {
                snapshot.issues.append({
                    .installation_id = summary.id,
                    .revision = summary.revision,
                    .code = MUST(String::from_utf8(reason)),
                });
            }
        };
        if (descriptors.size() >= 256u) {
            skip("document script count limit reached"sv);
            continue;
        }
        // The catalog identifies the current enabled revision. A cached matcher for
        // that exact revision can reject a browser-verified URL without reading the
        // script body. Positive matches still pass the current revision and grants
        // through the regular checks below.
        if (destination_is_browser_owned && destination_url.has_value()) {
            if (auto cached = m_prepared_scripts.get(summary.id); cached.has_value()) {
                auto const& prepared = **cached;
                if (prepared.revision == summary.revision && prepared.incarnation == summary.incarnation
                    && prepared.matcher.has_value() && prepared.source_bytes <= Manager::maximum_source_bytes
                    && total_source_bytes + prepared.source_bytes <= 16 * MiB) {
                    auto matches = prepared.matcher->matches(*destination_url);
                    if (!matches.is_error() && !matches.value())
                        continue;
                }
            }
        }

        auto active = store.active_revisioned_installation(summary.id);
        if (active.is_error() || !active.value().has_value() || !active.value()->is_active) {
            skip("active revision unavailable"sv);
            continue;
        }
        auto const& revisioned = *active.value();
        auto const& installation = revisioned.installation;
        if (installation.kind != Kind::Script || !installation.enabled || revisioned.revision != summary.revision || revisioned.installation_incarnation != summary.incarnation)
            continue;

        auto source_bytes = installation.source.bytes().size();
        if (source_bytes > Manager::maximum_source_bytes || total_source_bytes + source_bytes > 16 * 1024 * 1024) {
            skip("source byte limit"sv);
            continue;
        }

        auto prepared = prepare_script(revisioned);
        if (!prepared) {
            skip("metadata is invalid"sv);
            continue;
        }
        auto const& metadata = prepared->metadata;

        if (destination_is_browser_owned && destination_url.has_value()) {
            Optional<Web::Customization::URLMatcher> temporary_matcher;
            auto& matcher = prepared->cache_matcher ? prepared->matcher : temporary_matcher;
            if (!matcher.has_value()) {
                auto compiled = Web::Customization::URLMatcher::create({
                    .matches = metadata.matches,
                    .includes = metadata.includes,
                    .excludes = metadata.excludes,
                    .exclude_matches = metadata.exclude_matches,
                    .noframes = metadata.noframes,
                });
                if (compiled.is_error()) {
                    skip("metadata URL patterns invalid"sv);
                    continue;
                }
                matcher.emplace(compiled.release_value());
            }
            auto matches = matcher->matches(*destination_url);
            if (matches.is_error()) {
                skip("verified destination could not be matched safely"sv);
                continue;
            }
            if (!matches.value())
                continue;

            auto disabled = m_manager.is_site_disabled(installation.id, *destination_url);
            if (disabled.is_error()) {
                skip("site-policy-check-failed"sv);
                continue;
            }
            if (disabled.value())
                continue;
        } else {
            // A renderer-reported URL is not an authority for site policy. Preserve
            // unrestricted legacy installs, but omit restricted installs on paths
            // without a native one-hop request/response binding.
            auto disabled_sites = m_manager.disabled_sites(installation.id);
            if (disabled_sites.is_error()) {
                skip("site-policy-check-failed"sv);
                continue;
            }
            if (!disabled_sites.value().is_empty()) {
                skip("destination-unverified"sv);
                continue;
            }
        }

        Web::Customization::WireDocumentScriptRunStage stage = Web::Customization::WireDocumentScriptRunStage::End;
        if (metadata.run_at == RunAt::DocumentStart)
            stage = Web::Customization::WireDocumentScriptRunStage::Start;
        else if (metadata.run_at == RunAt::Idle)
            stage = Web::Customization::WireDocumentScriptRunStage::Idle;

        // Approved grants are those stored with the promoted revision, never the raw source.
        auto const& grants = installation.grants;

        if (metadata.require_urls.size() + metadata.resources.size() > DependencyBatch::maximum_dependencies) {
            skip("dependency-count-limit"sv);
            continue;
        }

        // Preflight only the cached encoded lengths first. This avoids decoding or retaining
        // a fan-out of individually valid 8 MiB entries before discovering that the final
        // per-script or document payload cannot fit. Store runs this callback and the later
        // body reads in one transaction, so same-length cache replacements cannot mix.
        Vector<String> dependency_urls;
        dependency_urls.ensure_capacity(metadata.require_urls.size() + metadata.resources.size());
        for (auto const& require_url : metadata.require_urls)
            dependency_urls.append(require_url.serialize());
        for (auto const& resource : metadata.resources)
            dependency_urls.append(resource.url.serialize());

        size_t script_dependency_encoded_bytes = 0;
        auto const& script_metadata_text = prepared->header_text;
        Optional<size_t> script_gm_payload_estimate;
        auto dependency_snapshot = store.cached_dependencies_for_snapshot(dependency_urls, [&](ReadonlySpan<size_t> body_sizes) -> ErrorOr<bool> {
            Vector<DependencySnapshotEntrySize> dependency_sizes;
            dependency_sizes.ensure_capacity(body_sizes.size());
            for (size_t index = 0; index < body_sizes.size(); ++index) {
                auto bytes = body_sizes[index];
                if (bytes > 16 * MiB - min(script_dependency_encoded_bytes, 16 * MiB))
                    return false;
                script_dependency_encoded_bytes += bytes;
                if (index < metadata.require_urls.size()) {
                    dependency_sizes.append({ .encoded_body_bytes = bytes, .is_resource = false });
                } else {
                    auto const& resource = metadata.resources[index - metadata.require_urls.size()];
                    dependency_sizes.append({
                        .encoded_body_bytes = bytes,
                        .url_bytes = resource.url.serialize().bytes().size(),
                        .resource_name_bytes = resource.name.bytes().size(),
                        .is_resource = true,
                    });
                }
            }
            auto estimate = estimate_dependency_snapshot_payload_size(dependency_sizes, script_metadata_text.bytes().size());
            if (estimate.is_error()
                || estimate.value() > Runtime::maximum_document_gm_payload_estimate_bytes - min(total_gm_payload_estimate, Runtime::maximum_document_gm_payload_estimate_bytes)
                || script_dependency_encoded_bytes > 16 * MiB - min(total_dependency_encoded_bytes, 16 * MiB))
                return false;
            script_gm_payload_estimate = estimate.release_value();
            return true;
        });
        if (dependency_snapshot.is_error()) {
            skip("cached dependency changed or could not be read consistently"sv);
            continue;
        }
        if (dependency_snapshot.value().status == CachedDependencySnapshotStatus::Missing) {
            skip("a @require/@resource dependency has not been downloaded; reinstall or check for updates"sv);
            continue;
        }
        if (dependency_snapshot.value().status == CachedDependencySnapshotStatus::PreflightRejected) {
            skip("dependency-payload-limit"sv);
            continue;
        }
        VERIFY(script_gm_payload_estimate.has_value());

        JsonArray require_sources;
        JsonObject resources;
        bool dependency_missing = false;
        auto const& cached_dependencies = dependency_snapshot.value().dependencies;
        for (size_t dependency_index = 0; dependency_index < metadata.require_urls.size(); ++dependency_index) {
            auto decoded = decode_base64(cached_dependencies[dependency_index].body_base64);
            if (decoded.is_error()) {
                dependency_missing = true;
                break;
            }
            auto text = String::from_utf8(StringView { decoded.value().bytes() });
            if (text.is_error()) {
                dependency_missing = true;
                break;
            }
            require_sources.must_append(text.release_value());
        }
        if (!dependency_missing) {
            for (size_t resource_index = 0; resource_index < metadata.resources.size(); ++resource_index) {
                auto const& resource = metadata.resources[resource_index];
                auto const& cached = cached_dependencies[metadata.require_urls.size() + resource_index];
                JsonObject entry;
                entry.set("url"sv, resource.url.serialize());
                entry.set("contentType"sv, cached.content_type);
                entry.set("body"sv, cached.body_base64);
                resources.set(resource.name, move(entry));
            }
        }
        if (dependency_missing) {
            skip("cached dependency changed or was invalid during snapshot"sv);
            continue;
        }

        bool needs_values = has_any_grant(grants, Array {
                "GM_getValue"sv, "GM.getValue"sv,
                "GM_listValues"sv, "GM.listValues"sv,
                "GM_getValues"sv, "GM.getValues"sv,
                "GM_addValueChangeListener"sv, "GM.addValueChangeListener"sv,
                "GM_removeValueChangeListener"sv, "GM.removeValueChangeListener"sv,
                "GM_setValue"sv, "GM.setValue"sv,
                "GM_setValues"sv, "GM.setValues"sv,
                "GM_deleteValue"sv, "GM.deleteValue"sv,
                "GM_deleteValues"sv, "GM.deleteValues"sv,
            });
        Optional<Web::Customization::WireDocumentScriptValueSet> value_set;
        size_t value_set_bytes = 0;
        if (needs_values) {
            auto stored = store.values_for_snapshot(installation.id, Web::Customization::maximum_document_script_value_bytes_per_installation);
            if (stored.is_error()) {
                skip("stored-value-snapshot-unavailable"sv);
                continue;
            }
            value_set.emplace(Web::Customization::WireDocumentScriptValueSet {
                .installation_id = installation.id,
                .revision = revisioned.revision,
                .values = {},
            });
            value_set_bytes = 4 + 12 + installation.id.bytes().size();
            for (auto const& value : stored.value()) {
                value_set->values.append({ value.key, value.data });
                value_set_bytes += 8 + value.key.bytes().size() + value.data.bytes().size();
            }
            if (value_set->values.size() > Web::Customization::maximum_document_script_values_per_document - min(value_entry_count, Web::Customization::maximum_document_script_values_per_document)) {
                skip("stored-value-document-entry-limit"sv);
                continue;
            }
            if (value_set_bytes > Web::Customization::maximum_document_script_value_blob_bytes
                || value_blob_estimate > Web::Customization::maximum_document_script_value_blob_bytes - value_set_bytes) {
                skip("stored-value-document-sidecar-limit"sv);
                continue;
            }
        }

        String token_hex;
        String value_change_origin_id;
        auto install_incarnation = installation_incarnation(installation.id);
        Optional<String> authenticated_document_host;
        if (destination_is_browser_owned && destination_url.has_value())
            authenticated_document_host = Web::content_blocking_site(*destination_url);
        auto capabilities = capabilities_for_grants(grants);
        if (!capabilities.is_empty() && document_id.has_value()) {
            auto& owner = owner_for(host.client());
            auto tab_id = tab_storage_numeric_id(host.view());
            if (!tab_id.has_value()) {
                skip("browser tab identity is invalid"sv);
                continue;
            }
            ExecutionContext context {
                .tab_id = *tab_id,
                .frame_id = navigable_id,
                .document_id = *document_id,
                .generation = 0,
            };
            auto issued = m_registry.issue(owner, installation.id, revisioned.revision, context, capabilities);
            if (issued.is_error()) {
                skip("capability token could not be issued"sv);
                continue;
            }
            // A granted userscript can retain brokered work in the UI process after the WebContent child stops.
            // Conservatively exclude this logical tab from the initial root-only hibernation set as soon as its
            // exact document token is admitted, before the descriptor can reach the renderer.
            host.traversable().top_level_traversable().note_hibernation_unsafe_activity();
            token_hex = token_to_hex(issued.value());
            value_change_origin_id = generate_random_uuid();
            m_tokens.set(token_hex, TokenRecord {
                                        .installation_id = installation.id,
                                        .script_name = installation.name,
                                        .revision = revisioned.revision,
                                        .installation_incarnation = install_incarnation,
                                        .authenticated_document_host = authenticated_document_host,
                                        .value_change_origin_id = value_change_origin_id,
                                        .owner = owner,
                                        .page = host,
                                        .navigable_id = navigable_id,
                                        .navigation_id = navigation_id,
                                        .context = context,
                                        .token = issued.value(),
                                        .grants = grants,
                                        .connects = metadata.connects,
                                        .menu_commands = {},
                                    });
        }

        JsonObject script_info;
        script_info.set("name"sv, installation.name);
        script_info.set("namespace"sv, metadata.name_space.value_or(String {}));
        script_info.set("version"sv, installation.version);
        script_info.set("description"sv, metadata.description.value_or(String {}));
        script_info.set("author"sv, metadata.author.value_or(String {}));
        script_info.set("grant"sv, string_array(grants));
        script_info.set("matches"sv, string_array(metadata.matches));
        script_info.set("includes"sv, string_array(metadata.includes));
        script_info.set("excludes"sv, string_array(metadata.excludes));
        script_info.set("excludeMatches"sv, string_array(metadata.exclude_matches));
        script_info.set("connects"sv, string_array(metadata.connects));
        script_info.set("runAt"sv, run_at_name(metadata.run_at));
        script_info.set("noframes"sv, metadata.noframes);
        script_info.set("uuid"sv, installation.id);
        JsonArray resource_info;
        for (auto const& resource : metadata.resources) {
            JsonObject entry;
            entry.set("name"sv, resource.name);
            entry.set("url"sv, resource.url.serialize());
            resource_info.must_append(move(entry));
        }
        script_info.set("resources"sv, move(resource_info));
        JsonObject info;
        info.set("script"sv, move(script_info));
        info.set("scriptMetaStr"sv, script_metadata_text);
        info.set("scriptHandler"sv, "Ladybird"sv);
        info.set("version"sv, "1.0"sv);
        info.set("injectInto"sv, "content"sv);
        info.set("isIncognito"sv, m_is_private == IsPrivate::Yes);

        JsonObject data;
        data.set("installationId"sv, installation.id);
        data.set("revision"sv, revisioned.revision);
        data.set("installationIncarnation"sv, install_incarnation);
        data.set("grants"sv, string_array(grants));
        if (!value_change_origin_id.is_empty())
            data.set("valueChangeOriginId"sv, value_change_origin_id);
        data.set("resources"sv, move(resources));
        data.set("info"sv, move(info));

        JsonObject gm;
        if (!token_hex.is_empty())
            gm.set("token"sv, token_hex);
        gm.set("requires"sv, move(require_sources));
        gm.set("data"sv, move(data));

        total_source_bytes += source_bytes;
        total_dependency_encoded_bytes += script_dependency_encoded_bytes;
        total_gm_payload_estimate += script_gm_payload_estimate.value();
        descriptors.append({
            .installation_id = installation.id,
            .revision = revisioned.revision,
            .source = installation.source,
            .patterns = {
                .matches = metadata.matches,
                .includes = metadata.includes,
                .excludes = metadata.excludes,
                .exclude_matches = metadata.exclude_matches,
                .noframes = metadata.noframes,
            },
            .stage = stage,
            .order = installation.order,
            .needs_values = needs_values,
            .gm = gm.serialized(),
        });
        descriptor_display_names.append(installation.name.bytes().size() <= maximum_execution_diagnostic_display_name_bytes ? installation.name : String {});
        descriptor_installation_incarnations.append(revisioned.installation_incarnation);
        if (value_set.has_value()) {
            value_entry_count += value_set->values.size();
            value_sets.append(value_set.release_value());
            value_blob_estimate += value_set_bytes;
        }
    }

    if (descriptors.is_empty())
    {
        // Keep a valid, empty wire snapshot so WebContent still binds this document to the
        // browser-issued navigation ID. Styles need that identity even when no script matched.
        auto encoded = Web::Customization::serialize_wire_document_script_descriptors(descriptors);
        if (!encoded.is_error())
            snapshot.descriptors_json = encoded.release_value();
        remember_status();
        return snapshot;
    }

    auto encoded = Web::Customization::serialize_wire_document_script_descriptors(descriptors);
    if (encoded.is_error()) {
        warnln("Customization: unable to encode document script snapshot: {}", encoded.error());
        revoke_navigable(host.client(), navigable_id);
        for (auto const& descriptor : descriptors) {
            if (snapshot.issues.size() >= maximum_document_script_snapshot_issues)
                break;
            snapshot.issues.append({ descriptor.installation_id, descriptor.revision, "descriptor-snapshot-encoding-failed"_string });
        }
        remember_status();
        return snapshot;
    }
    auto encoded_values = Web::Customization::serialize_wire_document_script_values(value_sets, descriptors);
    if (encoded_values.is_error()) {
        warnln("Customization: unable to encode document script value sidecar: {}", encoded_values.error());
        revoke_navigable(host.client(), navigable_id);
        for (auto const& descriptor : descriptors) {
            if (snapshot.issues.size() < maximum_document_script_snapshot_issues)
                snapshot.issues.append({ descriptor.installation_id, descriptor.revision, descriptor.needs_values ? "stored-value-sidecar-encoding-failed"_string : "document-snapshot-revoked-after-sidecar-failure"_string });
        }
        remember_status();
        return snapshot;
    }
    if (encoded.value().bytes().size() + encoded_values.value().size() > 60 * MiB) {
        warnln("Customization: combined document script payload exceeds its envelope budget");
        revoke_navigable(host.client(), navigable_id);
        for (auto const& descriptor : descriptors) {
            if (snapshot.issues.size() >= maximum_document_script_snapshot_issues)
                break;
            snapshot.issues.append({ descriptor.installation_id, descriptor.revision, "document-snapshot-envelope-limit"_string });
        }
        remember_status();
        return snapshot;
    }
    if (document_id.has_value()) {
        Optional<NonnullRefPtr<ExecutionOwner>> token_owner;
        for (auto const& entry : m_tokens) {
            if (entry.value.page.ptr() == &host
                && entry.value.navigable_id == navigable_id
                && entry.value.context.document_id == document_id.value()
                && entry.value.navigation_id == navigation_id) {
                token_owner = entry.value.owner;
                break;
            }
        }
        if (token_owner.has_value())
            m_navigable_order.append(NavigableKey { .owner = *token_owner, .navigable_id = navigable_id, .document_id = document_id });
    }
    snapshot.descriptors_json = encoded.release_value();
    snapshot.stored_values = encoded_values.release_value();
    remember_status();
    return snapshot;
}

void Runtime::report_document_script_snapshot_issues(WebContentPage& host, Web::HTML::CrossProcessId navigable_id, Utf16String const& navigation_id, Web::HTML::CrossProcessId document_id, StringView encoded_issues)
{
    if (!host.is_open())
        return;
    auto record = m_document_script_snapshot_statuses.find_if([&](auto const& status) {
        return status.page_id == host.id() && status.view_id == host.view().view_id()
            && status.navigable_id == navigable_id && status.navigation_id == navigation_id
            && status.document_id == document_id;
    });
    DocumentScriptSnapshotIdentity report_identity {
        .page_id = host.id(),
        .view_id = host.view().view_id(),
        .navigable_id = navigable_id,
        .navigation_id = navigation_id,
        .document_id = document_id,
    };
    bool has_status = record != m_document_script_snapshot_statuses.end();
    DocumentScriptSnapshotIdentity expected_identity = report_identity;
    if (has_status) {
        expected_identity = {
            .page_id = record->page_id,
            .view_id = record->view_id,
            .navigable_id = record->navigable_id,
            .navigation_id = record->navigation_id,
            .document_id = record->document_id,
        };
    }
    Vector<String> no_expected_ids;
    Vector<u32> no_expected_revisions;
    auto validated = validate_document_script_snapshot_issue_report(encoded_issues, report_identity, expected_identity,
        has_status ? record->expected_installation_ids : no_expected_ids,
        has_status ? record->expected_revisions : no_expected_revisions,
        has_status);
    if (validated.is_error())
        return;
    auto report = validated.release_value();
    Vector<Web::Customization::WireDocumentScriptSnapshotIssue> issues = move(report.issues);

    // Keep a bounded copy of the diagnostics from this terminal report, but retire the
    // status immediately. Status records are admission-time correlation data, not a
    // long-lived source of truth for active script capabilities.
    Vector<Web::Customization::WireDocumentScriptSnapshotIssue> terminal_issues;
    if (has_status) {
        terminal_issues = record->issues;
        append_unique_document_script_snapshot_issues(terminal_issues, issues);
        m_document_script_snapshot_statuses.remove_all_matching([&](auto const& status) {
            return status.page_id == host.id() && status.view_id == host.view().view_id()
                && status.navigable_id == navigable_id && status.navigation_id == navigation_id && status.document_id == document_id;
        });
    }

    // A snapshot that was accepted by the renderer but omitted one of its value
    // records must not leave that document's unused GM capability live.
    Vector<String> tokens_to_revoke;
    for (auto const& token : m_tokens) {
        auto const& token_record = token.value;
        if (token_record.page.ptr() != &host)
            continue;
        DocumentScriptSnapshotTokenIdentity token_identity {
            .snapshot = {
                .page_id = host.id(),
                .view_id = host.view().view_id(),
                .navigable_id = token_record.navigable_id,
                .navigation_id = token_record.navigation_id,
                .document_id = token_record.context.document_id,
            },
            .installation_id = token_record.installation_id,
            .revision = token_record.revision,
        };
        if (report.snapshot_was_discarded && token_identity.snapshot == report_identity) {
            tokens_to_revoke.append(token.key);
            continue;
        }
        for (auto const& issue : issues) {
            if (document_script_snapshot_issue_matches_token(report_identity, issue, token_identity)) {
                tokens_to_revoke.append(token.key);
                break;
            }
        }
    }
    for (auto const& token : tokens_to_revoke)
        revoke_token(token);

    m_document_script_snapshot_issues.clear();
    for (auto const& status : m_document_script_snapshot_statuses) {
        for (auto const& issue : status.issues) {
            if (m_document_script_snapshot_issues.size() >= 128)
                return;
            m_document_script_snapshot_issues.append(issue);
        }
    }
    append_unique_document_script_snapshot_issues(m_document_script_snapshot_issues, terminal_issues);
}

void Runtime::report_document_script_execution_diagnostics(WebContentPage& host, Web::HTML::CrossProcessId navigable_id, Utf16String const& navigation_id, Web::HTML::CrossProcessId document_id, StringView encoded_diagnostics)
{
    constexpr size_t maximum_report_bytes = 64 * 1024;
    constexpr size_t maximum_report_issues = maximum_document_script_snapshot_issues;
    if (!host.is_open() || &host.view().session() != m_session.ptr() || host.view().is_private() != m_is_private
        || encoded_diagnostics.bytes().size() > maximum_report_bytes)
        return;

    auto navigable = host.hosted_navigable(navigable_id);
    if (!navigable.has_value() || !host.hosts_active_document_of(*navigable)
        || navigable->active_document().id() != document_id)
        return;

    auto status = m_document_script_execution_statuses.find_if([&](auto const& entry) {
        return entry.page_id == host.id() && entry.view_id == host.view().view_id()
            && entry.navigable_id == navigable_id && entry.navigation_id == navigation_id && entry.document_id == document_id;
    });
    if (status == m_document_script_execution_statuses.end())
        return;

    auto parsed = JsonParser::parse(encoded_diagnostics);
    if (parsed.is_error() || !parsed.value().is_object())
        return;
    auto const& root = parsed.value().as_object();
    if (root.size() != 3 || root.get_u32("version"sv) != 1u)
        return;
    auto stage = root.get_u32("stage"sv);
    auto issues = root.get_array("issues"sv);
    if (!stage.has_value() || *stage > 2 || !issues.has_value() || issues->size() > maximum_report_issues)
        return;
    // Empty stage messages are deliberately not terminal; a later valid diagnostic for the same
    // stage must remain visible if reports are retried or delivered out of order.
    if (issues->is_empty())
        return;
    u8 stage_bit = static_cast<u8>(1u << *stage);
    if (status->reported_stage_mask & stage_bit)
        return;

    auto stage_name = *stage == 0 ? "start"sv : *stage == 1 ? "end"sv : "idle"sv;
    Vector<DocumentScriptExecutionDiagnostic> validated;
    validated.ensure_capacity(issues->size());
    HashTable<String> seen;
    for (auto const& value : issues->values()) {
        if (!value.is_object())
            return;
        auto const& object = value.as_object();
        auto id = object.get_string("id"sv);
        auto revision = object.get_u32("revision"sv);
        auto code = object.get_string("code"sv);
        if (object.size() != 3 || !id.has_value() || id->is_empty() || id->bytes().size() > 128
            || !revision.has_value() || !code.has_value() || code->bytes().size() > 96)
            return;
        for (auto ch : id->bytes()) {
            if (!(is_ascii_alphanumeric(ch) || ch == '-' || ch == '_'))
                return;
        }
        bool allowed_code = *code == "script-not-matched"sv || *code == "script-ran"sv
            || *code == "document-became-inactive"sv || *code == "world-creation-failed"sv
            || *code == "gm-api-install-failed"sv || *code == "require-threw"sv
            || *code == "world-run-refused"sv || *code == "script-threw"sv;
        if (!allowed_code)
            return;
        bool expected = false;
        for (size_t index = 0; index < status->expected_installation_ids.size(); ++index) {
            if (status->expected_installation_ids[index] == *id && status->expected_revisions[index] == *revision) {
                expected = true;
                break;
            }
        }
        if (!expected)
            return;
        auto key = MUST(String::formatted("{}:{}", *id, *revision));
        if (seen.contains(key))
            return;
        seen.set(move(key));
        String display_name;
        for (size_t index = 0; index < status->expected_installation_ids.size(); ++index) {
            if (status->expected_installation_ids[index] == *id && status->expected_revisions[index] == *revision) {
                display_name = status->expected_display_names[index];
                break;
            }
        }
        validated.append({ *id, move(display_name), *revision, MUST(String::from_utf8(stage_name)), *code });
    }

    status->reported_stage_mask |= stage_bit;
    status->activity_revision = m_next_site_activity_revision++;
    for (auto& diagnostic : validated) {
        auto existing = status->diagnostics.find_if([&](auto const& item) {
            return item.installation_id == diagnostic.installation_id && item.revision == diagnostic.revision && item.stage == diagnostic.stage;
        });
        if (existing == status->diagnostics.end())
            status->diagnostics.append(move(diagnostic));
    }
    publish_site_activity_for_view(status->view_id);
}

SiteCustomizationActivitySnapshot Runtime::site_activity_for_view(u64 view_id) const
{
    SiteCustomizationActivitySnapshot snapshot;
    snapshot.complete = !m_incomplete_site_activity_views.contains(view_id);
    auto view = ViewImplementation::find_view_by_id(view_id);
    if (!view.has_value() || !view->has_traversable()) {
        snapshot.complete = false;
        return snapshot;
    }

    struct ActiveDocumentIdentity {
        Web::PageId page_id;
        Web::HTML::CrossProcessId navigable_id;
        Web::HTML::CrossProcessId document_id;
    };
    Vector<ActiveDocumentIdentity> active_documents;
    view->traversable().for_each_hosting_page([&](WebContentPage& page) {
        page.for_each_navigable_with_a_hosted_active_document([&](CanonicalNavigable const& navigable) {
            active_documents.append({ page.id(), navigable.id(), navigable.active_document().id() });
            return IterationDecision::Continue;
        });
    });
    auto is_current_document = [&](Web::PageId page_id, Web::HTML::CrossProcessId navigable_id, Web::HTML::CrossProcessId document_id) {
        return active_documents.find_if([&](auto const& active) {
            return active.page_id == page_id && active.navigable_id == navigable_id && active.document_id == document_id;
        }) != active_documents.end();
    };
    for (auto const& status : m_document_script_execution_statuses) {
        if (status.view_id != view_id || !is_current_document(status.page_id, status.navigable_id, status.document_id))
            continue;
        snapshot.script_activity_known = true;
        snapshot.revision = max(snapshot.revision, status.activity_revision);
        for (size_t index = 0; index < status.expected_installation_ids.size(); ++index) {
            auto const& id = status.expected_installation_ids[index];
            auto const& incarnation = status.expected_installation_incarnations[index];
            auto revision = status.expected_revisions[index];
            auto stage_index = status.expected_stage_indices[index];
            String state = "pending"_string;
            auto stage_bit = static_cast<u8>(1u << stage_index);
            if (status.reported_stage_mask & stage_bit) {
                state = "not-matched"_string;
                for (auto const& diagnostic : status.diagnostics) {
                    if (diagnostic.installation_id != id || diagnostic.revision != revision)
                        continue;
                    if (diagnostic.stage == (stage_index == 0 ? "start"sv : stage_index == 1 ? "end"sv : "idle"sv)) {
                        if (diagnostic.code == "script-ran"sv)
                            state = "ran"_string;
                        else if (diagnostic.code != "script-not-matched"sv)
                            state = "failed"_string;
                        break;
                    }
                }
            }
            snapshot.scripts.append({ id, incarnation, revision, status.document_url, move(state) });
        }
    }
    for (auto const& status : m_document_user_style_activity_statuses) {
        if (status.view_id != view_id || !is_current_document(status.page_id, status.navigable_id, status.document_id))
            continue;
        snapshot.style_activity_known = true;
        snapshot.revision = max(snapshot.revision, status.activity_revision);
        for (auto const& style : status.applied_styles)
            snapshot.styles.append({ style.installation_id, style.installation_incarnation, style.revision, status.document_url });
    }
    return snapshot;
}

void Runtime::report_document_user_style_activity(WebContentPage& host, Web::HTML::CrossProcessId navigable_id, Utf16String const& navigation_id, Web::HTML::CrossProcessId document_id, StringView encoded_activity)
{
    constexpr size_t maximum_report_bytes = 64 * 1024;
    constexpr size_t maximum_report_styles = 256;
    if (!host.is_open() || &host.view().session() != m_session.ptr() || host.view().is_private() != m_is_private
        || encoded_activity.bytes().size() > maximum_report_bytes)
        return;
    auto navigable = host.hosted_navigable(navigable_id);
    if (!navigable.has_value() || !host.hosts_active_document_of(*navigable)
        || navigable->active_document().id() != document_id)
        return;
    // The renderer must report against the navigation identity the browser issued for this
    // exact document. This status exists even for CSS-only pages with no matching scripts.
    auto expected_document = m_document_script_execution_statuses.find_if([&](auto const& status) {
        return status.page_id == host.id() && status.view_id == host.view().view_id()
            && status.navigable_id == navigable_id && status.navigation_id == navigation_id && status.document_id == document_id;
    });
    if (expected_document == m_document_script_execution_statuses.end())
        return;

    auto parsed = JsonParser::parse(encoded_activity);
    if (parsed.is_error() || !parsed.value().is_object())
        return;
    auto const& root = parsed.value().as_object();
    auto styles = root.get_array("styles"sv);
    if (root.size() != 2 || root.get_u32("version"sv) != 1u || !styles.has_value() || styles->size() > maximum_report_styles)
        return;

    auto const& document_url = navigable->active_document_url();
    auto site = Web::content_blocking_site(document_url);
    Vector<CurrentDocumentStyleActivity> validated;
    validated.ensure_capacity(styles->size());
    HashTable<String> seen;
    for (auto const& value : styles->values()) {
        if (!value.is_object())
            return;
        auto const& object = value.as_object();
        auto id = object.get_string("id"sv);
        auto incarnation = object.get_string("incarnation"sv);
        auto revision = object.get_u32("revision"sv);
        if (object.size() != 3 || !id.has_value() || id->is_empty() || id->bytes().size() > 128
            || !incarnation.has_value() || incarnation->is_empty() || incarnation->bytes().size() > 128
            || !revision.has_value() || *revision == 0)
            return;
        for (auto ch : id->bytes()) {
            if (!(is_ascii_alphanumeric(ch) || ch == '-' || ch == '_'))
                return;
        }
        auto key = MUST(String::formatted("{}:{}:{}", *id, *incarnation, *revision));
        if (seen.contains(key))
            return;
        seen.set(move(key));
        auto active = m_manager.store().active_revisioned_installation(*id);
        if (active.is_error() || !active.value().has_value())
            continue;
        auto const& current = *active.value();
        if (!current.is_active || current.installation.kind != Kind::Style || !current.installation.enabled
            || current.installation_incarnation != *incarnation || current.revision != *revision)
            continue;
        bool browser_issued = m_current_style_set_identities.find_if([&](auto const& issued) {
            return issued.installation_id == *id && issued.installation_incarnation == *incarnation && issued.revision == *revision;
        }) != m_current_style_set_identities.end();
        if (!browser_issued)
            continue;
        auto preview = m_manager.preview_user_style_sections(*id, *incarnation, *revision, document_url);
        if (preview.is_error() || preview.value().matching_ranges == 0)
            continue;
        auto globally_enabled = site.has_value() && Application::settings().customization_site_enabled_for_host(CustomizationSiteKind::UserStyles, *site);
        auto individually_disabled = m_manager.is_site_disabled(*id, document_url);
        if (!globally_enabled || individually_disabled.is_error() || individually_disabled.value())
            continue;
        validated.append({ *id, *incarnation, *revision, document_url });
    }

    m_document_user_style_activity_statuses.remove_all_matching([&](auto const& status) {
        return status.page_id == host.id() && status.view_id == host.view().view_id()
            && status.navigable_id == navigable_id && status.document_id == document_id;
    });
    if (m_document_user_style_activity_statuses.size() >= 256) {
        m_incomplete_site_activity_views.set(m_document_user_style_activity_statuses.first().view_id);
        m_document_user_style_activity_statuses.take_first();
    }
    m_document_user_style_activity_statuses.append({ host.id(), host.view().view_id(), navigable_id, navigation_id, document_id, document_url, move(validated), m_next_site_activity_revision++ });
    publish_site_activity_for_view(host.view().view_id());
}

void Runtime::navigation_started_for_site_activity(u64 view_id)
{
    m_document_script_execution_statuses.remove_all_matching([&](auto const& status) { return status.view_id == view_id; });
    m_document_user_style_activity_statuses.remove_all_matching([&](auto const& status) { return status.view_id == view_id; });
    if (auto view = ViewImplementation::find_view_by_id(view_id); view.has_value())
        view->publish_site_customization_activity(0, 0, false);
}

void Runtime::publish_site_activity_for_session()
{
    Vector<u64> view_ids;
    ViewImplementation::for_each_view([&](ViewImplementation& view) {
        if (&view.session() == m_session.ptr())
            view_ids.append(view.view_id());
        return IterationDecision::Continue;
    });
    for (auto view_id : view_ids)
        publish_site_activity_for_view(view_id);
}

void Runtime::publish_site_activity_for_view(u64 view_id)
{
    auto view = ViewImplementation::find_view_by_id(view_id);
    if (!view.has_value() || &view->session() != m_session.ptr())
        return;
    auto activity = site_activity_for_view(view_id);
    u32 script_count = 0;
    u32 style_count = 0;
    {
        HashTable<String> counted_scripts;
        HashTable<String> counted_styles;
        for (auto const& script : activity.scripts) {
            auto document_site = Web::content_blocking_site(script.document_url);
            bool document_scripts_enabled = document_site.has_value() && Application::settings().customization_site_enabled_for_host(CustomizationSiteKind::Userscripts, *document_site);
            if (script.state != "ran"sv || !document_scripts_enabled)
                continue;
            auto active = m_manager.active(script.installation_id);
            if (active.is_error() || !active.value().has_value() || !active.value()->is_active || !active.value()->installation.enabled
                || active.value()->installation_incarnation != script.installation_incarnation || active.value()->revision != script.revision)
                continue;
            auto disabled = m_manager.is_site_disabled(script.installation_id, script.document_url);
            if (disabled.is_error() || disabled.value())
                continue;
            auto key = MUST(String::formatted("{}:{}:{}", script.installation_id, script.installation_incarnation, script.revision));
            if (counted_scripts.set(move(key)) == AK::HashSetResult::InsertedNewEntry)
                ++script_count;
        }
        for (auto const& style : activity.styles) {
            auto document_site = Web::content_blocking_site(style.document_url);
            bool document_styles_enabled = document_site.has_value() && Application::settings().customization_site_enabled_for_host(CustomizationSiteKind::UserStyles, *document_site);
            if (!document_styles_enabled)
                continue;
            auto active = m_manager.active(style.installation_id);
            if (active.is_error() || !active.value().has_value() || !active.value()->is_active || !active.value()->installation.enabled
                || active.value()->installation_incarnation != style.installation_incarnation || active.value()->revision != style.revision)
                continue;
            auto disabled = m_manager.is_site_disabled(style.installation_id, style.document_url);
            if (disabled.is_error() || disabled.value())
                continue;
            auto key = MUST(String::formatted("{}:{}:{}", style.installation_id, style.installation_incarnation, style.revision));
            if (counted_styles.set(move(key)) == AK::HashSetResult::InsertedNewEntry)
                ++style_count;
        }
    }
    bool complete = activity.complete && activity.script_activity_known && activity.style_activity_known;
    view->publish_site_customization_activity(script_count, style_count, complete);
}

Vector<DocumentScriptExecutionDiagnostic> Runtime::document_script_execution_diagnostics() const
{
    constexpr size_t maximum_visible_diagnostics = 128;
    Vector<DocumentScriptExecutionDiagnostic> result;
    for (auto const& status : m_document_script_execution_statuses) {
        for (auto const& diagnostic : status.diagnostics) {
            if (diagnostic.code == "script-ran"sv || diagnostic.code == "script-not-matched"sv)
                continue;
            bool already_present = result.find_if([&](auto const& existing) {
                return existing.installation_id == diagnostic.installation_id && existing.revision == diagnostic.revision
                    && existing.stage == diagnostic.stage && existing.code == diagnostic.code;
            }) != result.end();
            if (!already_present && result.size() < maximum_visible_diagnostics)
                result.append(diagnostic);
        }
    }
    return result;
}

void Runtime::for_each_session_page(Function<void(WebContentPage&)> const& callback)
{
    auto* session = m_session.ptr();
    if (!session)
        return;
    ViewImplementation::for_each_view([&](ViewImplementation& view) {
        if (&view.session() != session || !view.has_traversable())
            return IterationDecision::Continue;
        view.traversable().for_each_hosting_page([&](WebContentPage& page) {
            if (page.is_open())
                callback(page);
        });
        return IterationDecision::Continue;
    });
}

void Runtime::send_response(WebContentPage& page, String const& token, u64 request_id, ErrorOr<JsonValue> result)
{
    JsonObject message;
    message.set("type"sv, "response"sv);
    message.set("requestId"sv, request_id);
    if (result.is_error()) {
        message.set("ok"sv, false);
        message.set("error"sv, MUST(String::formatted("{}", result.error())));
    } else {
        message.set("ok"sv, true);
        message.set("result"sv, result.release_value());
    }
    page.async_customization_gm_dispatch(token, {}, message.serialized());
}

static Optional<Capability> capability_for_operation(StringView operation)
{
    if (operation == "setValue"sv || operation == "deleteValue"sv || operation == "setValues"sv || operation == "deleteValues"sv)
        return Capability::ValueWrite;
    if (operation == "registerMenu"sv || operation == "unregisterMenu"sv)
        return Capability::Menu;
    if (operation == "openInTab"sv || operation == "closeTab"sv)
        return Capability::OpenTab;
    if (operation == "setClipboard"sv)
        return Capability::Clipboard;
    if (operation == "xhr"sv || operation == "xhrAbort"sv)
        return Capability::Network;
    if (operation == "download"sv || operation == "downloadAbort"sv)
        return Capability::Download;
    if (operation == "getTab"sv || operation == "saveTab"sv || operation == "getTabs"sv)
        return Capability::TabStorage;
    return {};
}

static bool is_forbidden_request_header(StringView name)
{
    static constexpr StringView forbidden[] = {
        "host"sv, "content-length"sv, "connection"sv, "transfer-encoding"sv, "upgrade"sv, "keep-alive"sv,
        "te"sv, "trailer"sv, "expect"sv, "proxy-authorization"sv, "proxy-connection"sv
    };
    for (auto header : forbidden) {
        if (name.equals_ignoring_ascii_case(header))
            return true;
    }
    return name.starts_with("proxy-"sv, CaseSensitivity::CaseInsensitive);
}

static bool is_valid_header_text(StringView text)
{
    for (auto byte : text.bytes()) {
        if (byte == '\r' || byte == '\n' || byte == 0)
            return false;
    }
    return true;
}

void Runtime::handle_gm_request(WebContentPage& page, String const& token_hex, u64 request_id, String const& operation, String const& payload_text)
{
    NonnullRefPtr protected_page = page;
    auto fail = [&](StringView message) {
        send_response(page, token_hex, request_id, Error::from_string_view(message));
    };

    auto token = token_from_hex(token_hex);
    auto capability = capability_for_operation(operation);
    if (!token.has_value() || !capability.has_value()) {
        fail("Unknown GM operation or capability"sv);
        return;
    }
    auto owner = m_owners.get(page.client().child_id());
    if (!owner.has_value()) {
        fail("This renderer holds no customization capabilities"sv);
        return;
    }
    auto authorization = m_registry.validate(*token, *owner.value(), *capability);
    auto record_it = m_tokens.find(token_hex);
    if (record_it != m_tokens.end() && !is_token_current(token_hex)) {
        revoke_token(token_hex);
        record_it = m_tokens.end();
    }
    if (authorization.is_error()
        || record_it == m_tokens.end()
        || record_it->value.owner.ptr() != owner.value()
        || record_it->value.page->id() != page.id()) {
        fail("The GM capability is not granted, was revoked, or belongs to another document"sv);
        return;
    }
    auto& record = record_it->value;

    if (m_value_restore_barriers.contains(record.installation_id)) {
        fail("This userscript is being restored; retry the GM operation after the restore completes"sv);
        return;
    }

    // Re-read the installation: a disabled, removed or updated script loses its capabilities at once.
    auto active = m_manager.store().active_revisioned_installation(record.installation_id);
    if (active.is_error() || !active.value().has_value() || !active.value()->installation.enabled || active.value()->revision != record.revision) {
        revoke_token(token_hex);
        fail("The userscript is no longer enabled at this revision"sv);
        return;
    }
    auto const& grants = active.value()->installation.grants;

    if (operation == "setValues"sv || operation == "deleteValues"sv) {
        auto required_grants = operation == "setValues"sv
            ? Array { "GM_setValues"sv, "GM.setValues"sv }
            : Array { "GM_deleteValues"sv, "GM.deleteValues"sv };
        if (!has_any_grant(grants, required_grants)) {
            fail("The userscript has no grant for this bulk value operation"sv);
            return;
        }
    }

    bool is_tab_storage_operation = operation == "getTab"sv || operation == "saveTab"sv || operation == "getTabs"sv;
    if (is_tab_storage_operation) {
        auto required_grants = operation == "getTab"sv
            ? Array { "GM_getTab"sv, "GM.getTab"sv }
            : operation == "saveTab"sv
                ? Array { "GM_saveTab"sv, "GM.saveTab"sv }
                : Array { "GM_getTabs"sv, "GM.getTabs"sv };
        if (!has_any_grant(grants, required_grants)) {
            fail("The userscript has no grant for this tab storage operation"sv);
            return;
        }
        if (payload_text.bytes().size() > maximum_tab_storage_request_bytes) {
            fail("GM tab storage request exceeds its encoded size limit"sv);
            return;
        }
    } else if (payload_text.bytes().size() > maximum_gm_request_payload_bytes) {
        fail("GM request payload exceeds its encoded size limit"sv);
        return;
    }

    auto parsed_payload = JsonValue::from_string(payload_text);
    if (parsed_payload.is_error() || !parsed_payload.value().is_object()) {
        fail("GM request payload must be a JSON object"sv);
        return;
    }
    auto const& payload = parsed_payload.value().as_object();

    if (operation == "getTabs"sv) {
        auto current_identity = tab_storage_identity(record.page->view());
        auto current_tab_id = tab_storage_numeric_id(record.page->view());
        constexpr u64 maximum_safe_javascript_tab_id = 9007199254740991ULL;
        if (!current_identity.has_value() || !current_tab_id.has_value() || record.context.tab_id <= 0 || *current_tab_id != record.context.tab_id) {
            fail("The current browser tab identity is unavailable"sv);
            return;
        }

        auto public_key_for_identity = [&](TabStorageEntry::Identity const& identity) -> Optional<String> {
            if (identity.kind == TabStorageEntry::Identity::Kind::LogicalTab) {
                if (!identity.logical_tab.is_valid() || static_cast<u64>(identity.logical_tab.tab_id) > maximum_safe_javascript_tab_id)
                    return {};
                return String::number(identity.logical_tab.tab_id);
            }
            if (identity.view_id >= maximum_safe_javascript_tab_id)
                return {};
            return String::number(identity.view_id + 1);
        };

        JsonObject tabs;
        Checked<size_t> estimated_response_bytes = 512;
        size_t matching_entries = 0;
        HashTable<String> public_keys;

        // Validate and size the entire snapshot before constructing it. Each stored tab object is
        // already bounded, but parsing then serializing it may change its spelling; the explicit
        // encoded-size estimate keeps both the temporary pass and IPC response comfortably bounded.
        for (auto const& entry : m_tab_storage) {
            if (entry.installation_id != record.installation_id)
                continue;
            auto public_key = public_key_for_identity(entry.identity);
            if (!public_key.has_value() || matching_entries >= maximum_tab_storage_entries || public_keys.contains(*public_key)) {
                fail("GM_getTabs encountered an unsafe tab identity or entry count"sv);
                return;
            }
            public_keys.set(*public_key);
            ++matching_entries;
            auto parsed = JsonValue::from_string(entry.serialized_tab);
            if (parsed.is_error() || !parsed.value().is_object()) {
                fail("Stored tab data is invalid"sv);
                return;
            }
            auto serialized = parsed.value().serialized();
            Checked<size_t> next_size = estimated_response_bytes;
            next_size += serialized.bytes().size();
            next_size += 64; // key, object punctuation, and per-entry JSON envelope allowance
            if (next_size.has_overflow() || next_size.value() > maximum_script_gm_payload_bytes) {
                fail("GM_getTabs response exceeds its encoded size limit"sv);
                return;
            }
            estimated_response_bytes = next_size;
        }

        for (auto const& entry : m_tab_storage) {
            if (entry.installation_id != record.installation_id)
                continue;
            auto parsed = JsonValue::from_string(entry.serialized_tab);
            VERIFY(!parsed.is_error() && parsed.value().is_object());
            auto key = public_key_for_identity(entry.identity);
            VERIFY(key.has_value());
            tabs.set(*key, parsed.release_value());
        }
        send_response(page, token_hex, request_id, JsonValue { move(tabs) });
        return;
    }

    if (operation == "getTab"sv || operation == "saveTab"sv) {
        auto identity = tab_storage_identity(record.page->view());
        auto tab_id = tab_storage_numeric_id(record.page->view());
        if (!identity.has_value() || !tab_id.has_value() || record.context.tab_id <= 0 || *tab_id != record.context.tab_id) {
            fail("The current browser tab identity is unavailable"sv);
            return;
        }

        auto entry = m_tab_storage.find_if([&](auto const& candidate) {
            return candidate.identity == *identity && candidate.installation_id == record.installation_id;
        });

        if (operation == "getTab"sv) {
            JsonValue tab_value;
            if (entry != m_tab_storage.end()) {
                ensure_tab_storage_close_listener(*record.page);
                auto parsed = JsonValue::from_string(entry->serialized_tab);
                if (parsed.is_error() || !parsed.value().is_object()) {
                    fail("Stored tab data is invalid"sv);
                    return;
                }
                tab_value = parsed.release_value();
            } else {
                JsonObject tab;
                tab.set("storage"sv, JsonObject {});
                tab_value = JsonValue { move(tab) };
            }
            send_response(page, token_hex, request_id, move(tab_value));
            return;
        }

        auto tab_value = payload.get("tab"sv);
        if (!tab_value.has_value() || !tab_value->is_object()) {
            fail("GM_saveTab requires a JSON object"sv);
            return;
        }
        auto serialized = tab_value->serialized();
        auto serialized_bytes = serialized.bytes().size();
        if (serialized_bytes > maximum_tab_storage_entry_bytes) {
            fail("GM_saveTab data exceeds the per-tab limit"sv);
            return;
        }
        auto old_bytes = entry == m_tab_storage.end() ? 0 : entry->serialized_tab.bytes().size();
        if (m_tab_storage_bytes - old_bytes + serialized_bytes > maximum_tab_storage_total_bytes
            || (entry == m_tab_storage.end() && m_tab_storage.size() >= maximum_tab_storage_entries)) {
            fail("GM_saveTab data exceeds the session storage limit"sv);
            return;
        }
        ensure_tab_storage_close_listener(*record.page);
        if (entry == m_tab_storage.end()) {
            m_tab_storage.append({ *identity, record.installation_id, move(serialized) });
        } else {
            entry->serialized_tab = move(serialized);
        }
        m_tab_storage_bytes = m_tab_storage_bytes - old_bytes + serialized_bytes;
        send_response(page, token_hex, request_id, JsonValue {});
        return;
    }

    if (operation == "setValue"sv || operation == "deleteValue"sv) {
        auto key = payload.get_string("key"sv);
        if (!key.has_value() || key->is_empty()) {
            fail("GM value key must be a non-empty string"sv);
            return;
        }
        ValueBroker broker(m_manager.store(), m_registry);
        JsonValue broadcast_value;
        if (operation == "setValue"sv) {
            auto value = payload.get_string("value"sv);
            if (!value.has_value()) {
                fail("GM value must be serialized"sv);
                return;
            }
            auto result = broker.set(*token, *owner.value(), *key, *value);
            if (result.is_error()) {
                send_response(page, token_hex, request_id, result.release_error());
                return;
            }
            broadcast_value = JsonValue { *value };
        } else {
            auto result = broker.remove(*token, *owner.value(), *key);
            if (result.is_error()) {
                send_response(page, token_hex, request_id, result.release_error());
                return;
            }
        }
        send_response(page, token_hex, request_id, JsonValue {});

        JsonObject change;
        change.set("type"sv, "value-changed"sv);
        change.set("key"sv, *key);
        change.set("value"sv, move(broadcast_value));
        change.set("revision"sv, record.revision);
        change.set("installationIncarnation"sv, record.installation_incarnation);
        change.set("originId"sv, record.value_change_origin_id);
        change.set("originRequestId"sv, request_id);
        auto serialized = change.serialized();
        auto installation_id = record.installation_id;
        for_each_session_page([&](WebContentPage& target) {
            target.async_customization_gm_dispatch({}, installation_id, serialized);
        });
        return;
    }

    if (operation == "setValues"sv || operation == "deleteValues"sv) {
        auto encoded_entries = payload.get_array("entries"sv);
        if (!encoded_entries.has_value() || encoded_entries->size() > Store::maximum_value_mutation_count) {
            fail("GM bulk value entries are missing or exceed the entry limit"sv);
            return;
        }
        size_t encoded_value_bytes = 0;
        for (auto const& encoded_entry : encoded_entries->values()) {
            if (!encoded_entry.is_object()) {
                fail("GM bulk value entry must be an object"sv);
                return;
            }
            auto const& entry = encoded_entry.as_object();
            auto key = entry.get_string("key"sv);
            if (!key.has_value() || key->is_empty() || key->bytes().size() > 1024) {
                fail("GM bulk value key is invalid or too large"sv);
                return;
            }
            if (operation == "setValues"sv) {
                auto encoded_value = entry.get_string("dataBase64"sv);
                if (!encoded_value.has_value() || encoded_value->bytes().size() > ((1024 * 1024 + 2) / 3) * 4) {
                    fail("GM bulk value data is missing or exceeds the per-value limit"sv);
                    return;
                }
                Checked<size_t> next_bytes = encoded_value_bytes;
                next_bytes += encoded_value->bytes().size();
                if (next_bytes.has_overflow() || next_bytes.value() > maximum_bulk_value_encoded_bytes) {
                    fail("GM bulk value encoded data exceeds the aggregate limit"sv);
                    return;
                }
                encoded_value_bytes = next_bytes.value();
            }
        }
        Vector<ValueMutation> mutations;
        mutations.ensure_capacity(encoded_entries->size());
        size_t decoded_value_bytes = 0;
        for (auto const& encoded_entry : encoded_entries->values()) {
            auto const& entry = encoded_entry.as_object();
            auto key = entry.get_string("key"sv);
            VERIFY(key.has_value());
            if (operation == "setValues"sv) {
                auto encoded_value = entry.get_string("dataBase64"sv);
                VERIFY(encoded_value.has_value());
                auto decoded = decode_base64(*encoded_value);
                if (decoded.is_error() || decoded.value().bytes().size() > 1024 * 1024) {
                    fail("GM bulk value data is not valid bounded base64"sv);
                    return;
                }
                Checked<size_t> next_decoded_bytes = decoded_value_bytes;
                next_decoded_bytes += decoded.value().bytes().size();
                if (next_decoded_bytes.has_overflow() || next_decoded_bytes.value() > maximum_bulk_value_data_bytes) {
                    fail("GM bulk value data exceeds the aggregate limit"sv);
                    return;
                }
                decoded_value_bytes = next_decoded_bytes.value();
                auto data = String::from_utf8(StringView { decoded.value().bytes() });
                if (data.is_error()) {
                    fail("GM bulk value data is not valid UTF-8"sv);
                    return;
                }
                mutations.append({ .key = *key, .data = data.release_value() });
            } else {
                mutations.append({ .key = *key, .data = {} });
            }
        }

        ValueBroker broker(m_manager.store(), m_registry);
        auto result = operation == "setValues"sv
            ? broker.set_many(*token, *owner.value(), mutations)
            : broker.remove_many(*token, *owner.value(), mutations);
        if (result.is_error()) {
            send_response(page, token_hex, request_id, result.release_error());
            return;
        }
        auto changed_keys = result.release_value();
        JsonArray changes;
        for (auto const& key : changed_keys) {
            JsonValue broadcast_value;
            if (operation == "setValues"sv) {
                auto entry = mutations.find_if([&](auto const& mutation) { return mutation.key == key; });
                VERIFY(entry != mutations.end() && entry->data.has_value());
                broadcast_value = JsonValue { *entry->data };
            }
            JsonObject change;
            change.set("key"sv, key);
            change.set("value"sv, move(broadcast_value));
            changes.must_append(JsonValue { move(change) });
        }
        JsonObject change;
        change.set("type"sv, "value-changed-batch"sv);
        change.set("changes"sv, move(changes));
        change.set("revision"sv, record.revision);
        change.set("installationIncarnation"sv, record.installation_incarnation);
        change.set("originId"sv, record.value_change_origin_id);
        change.set("originRequestId"sv, request_id);
        auto serialized = change.serialized();
        auto installation_id = record.installation_id;
        send_response(page, token_hex, request_id, JsonValue {});
        for_each_session_page([&](WebContentPage& target) {
            target.async_customization_gm_dispatch({}, installation_id, serialized);
        });
        return;
    }

    if (operation == "registerMenu"sv || operation == "unregisterMenu"sv) {
        if (!has_any_grant(grants, Array { "GM_registerMenuCommand"sv, "GM.registerMenuCommand"sv })) {
            fail("GM_registerMenuCommand is not granted"sv);
            return;
        }
        auto id = payload.get_string("id"sv);
        if (!id.has_value() || id->is_empty() || id->bytes().size() > maximum_menu_id_bytes) {
            fail("Menu command id is invalid"sv);
            return;
        }
        record.menu_commands.remove_all_matching([&](auto const& command) { return command.id == *id; });
        if (operation == "registerMenu"sv) {
            auto name = payload.get_string("name"sv);
            if (!name.has_value() || name->is_empty() || name->bytes().size() > maximum_menu_name_bytes) {
                fail("Menu command name is invalid"sv);
                return;
            }
            if (record.menu_commands.size() >= maximum_menu_commands_per_token) {
                fail("Too many menu commands"sv);
                return;
            }
            record.menu_commands.append({ *id, *name });
        }
        send_response(page, token_hex, request_id, JsonValue {});
        return;
    }

    if (operation == "setClipboard"sv) {
        if (!has_any_grant(grants, Array { "GM_setClipboard"sv, "GM.setClipboard"sv })) {
            fail("GM_setClipboard is not granted"sv);
            return;
        }
        auto data = payload.get_string("data"sv);
        if (!data.has_value() || data->bytes().size() > 4 * 1024 * 1024) {
            fail("Clipboard data is missing or too large"sv);
            return;
        }
        auto mime_type_value = payload.get_string("mimeType"sv);
        auto mime_type = user_script_clipboard_mime_type(mime_type_value.has_value() ? mime_type_value->bytes_as_string_view() : "text/plain"sv);
        if (!mime_type.has_value()) {
            fail("Clipboard format must be text/plain or text/html"sv);
            return;
        }
        if (*mime_type == "text/plain"sv) {
            Application::the().set_clipboard_text(*data);
        } else {
            Web::Clipboard::SystemClipboardItem item;
            item.system_clipboard_representations.append({ .name = "text/html"_string, .data = data->to_byte_string() });
            Application::the().insert_clipboard_item(move(item));
        }
        send_response(page, token_hex, request_id, JsonValue {});
        return;
    }

    if (operation == "closeTab"sv) {
        if (!has_any_grant(grants, Array { "GM_openInTab"sv, "GM.openInTab"sv })) {
            fail("GM_openInTab is not granted"sv);
            return;
        }
        auto handle_id = payload.get_u64("handleId"sv);
        if (!handle_id.has_value() || *handle_id == 0) {
            fail("GM_openInTab handle is invalid"sv);
            return;
        }
        auto key = open_tab_handle_key(token_hex, *handle_id);
        auto handle = m_open_tab_handles.get(key);
        if (!handle.has_value()) {
            fail("GM_openInTab handle is unknown or no longer open"sv);
            return;
        }
        auto target = ViewImplementation::find_view_by_id(handle->target_view_id);
        if (!target.has_value() || &target->session() != m_session.ptr() || target->is_private() != m_is_private) {
            fail("GM_openInTab target is no longer available in this session"sv);
            return;
        }
        // A managed tab closes through the frontend, just as tabs.remove() does. Its
        // renderer can still be switching processes when the handle requests closure.
        if (target->needs_beforeunload_check()) {
            target->request_close();
        } else {
            auto weak_target = target->make_weak_ptr();
            target->prepare_for_close_without_prompting()();
            if (weak_target && weak_target->on_close)
                weak_target->on_close();
        }
        send_response(page, token_hex, request_id, JsonValue {});
        return;
    }

    if (operation == "openInTab"sv) {
        if (!has_any_grant(grants, Array { "GM_openInTab"sv, "GM.openInTab"sv })) {
            fail("GM_openInTab is not granted"sv);
            return;
        }
        auto url_text = payload.get_string("url"sv);
        auto url = url_text.has_value() ? URL::Parser::basic_parse(*url_text) : Optional<URL::URL> {};
        if (!url.has_value() || !url->username().is_empty() || !url->password().is_empty() || (url->scheme() != "http"sv && url->scheme() != "https"sv)) {
            fail("GM_openInTab only opens credential-free HTTP(S) URLs"sv);
            return;
        }
        if (request_id == 0 || m_open_tab_handles.size() >= maximum_open_tab_handles) {
            fail("Too many open GM tabs"sv);
            return;
        }
        auto handle_key = open_tab_handle_key(token_hex, request_id);
        if (m_open_tab_handles.contains(handle_key)) {
            fail("GM_openInTab handle id was reused"sv);
            return;
        }
        auto active_tab = payload.get_bool("active"sv).value_or(true);
        size_t token_handle_count = 0;
        for (auto const& handle : m_open_tab_handles) {
            if (handle.value.token == token_hex)
                ++token_handle_count;
        }
        if (token_handle_count >= maximum_open_tab_handles_per_token) {
            fail("Too many open GM tabs for this script"sv);
            return;
        }
        auto opened_view = page.view().open_url_in_new_tab_with_handle(*url, active_tab ? Web::HTML::ActivateTab::Yes : Web::HTML::ActivateTab::No);
        if (!opened_view.has_value() || &opened_view->session() != m_session.ptr() || opened_view->is_private() != m_is_private || opened_view->view_id() == page.view().view_id()) {
            fail("The browser could not open a managed tab in this session"sv);
            return;
        }
        auto target_view_id = opened_view->view_id();
        auto close_listener_id = opened_view->add_close_listener([this, target_view_id] {
            opened_tab_closed(target_view_id);
        });
        m_open_tab_handles.set(handle_key, OpenTabHandle {
                                               .token = token_hex,
                                               .handle_id = request_id,
                                               .target_view_id = target_view_id,
                                               .close_listener_id = close_listener_id,
                                               .opener_page = protected_page,
                                           });
        send_response(page, token_hex, request_id, JsonValue {});
        return;
    }

    if (operation == "xhrAbort"sv) {
        auto target = payload.get_u64("requestId"sv);
        if (target.has_value()) {
            auto key = MUST(String::formatted("{}:{}", token_hex, *target));
            if (auto xhr = m_xhrs.get(key); xhr.has_value())
                finish_xhr(*xhr.value(), "abort"sv, {});
        }
        send_response(page, token_hex, request_id, JsonValue {});
        return;
    }

    if (operation == "xhr"sv) {
        if (!has_any_grant(grants, Array { "GM_xmlhttpRequest"sv, "GM.xmlHttpRequest"sv, "GM.xmlhttpRequest"sv })) {
            fail("GM_xmlhttpRequest is not granted"sv);
            return;
        }
        if (m_xhrs.size() >= maximum_concurrent_xhrs) {
            fail("Too many concurrent GM_xmlhttpRequest calls"sv);
            return;
        }
        auto url_text = payload.get_string("url"sv);
        auto method = payload.get_string("method"sv).value_or("GET"_string);
        auto url = url_text.has_value() ? URL::Parser::basic_parse(*url_text) : Optional<URL::URL> {};
        if (!url.has_value() || method.is_empty() || method.bytes().size() > 16 || !is_valid_header_text(method)) {
            fail("GM_xmlhttpRequest needs a valid URL and method"sv);
            return;
        }
        auto xhr = adopt_ref(*new XhrRequest(page));
        xhr->token = token_hex;
        xhr->request_id = request_id;
        xhr->installation_id = record.installation_id;
        xhr->connects = record.connects;
        xhr->self_url = page.view().url();
        xhr->method = method.to_byte_string();
        xhr->url = url.release_value();
        xhr->anonymous = payload.get_bool("anonymous"sv).value_or(false);
        if (!connect_allows(xhr->connects, xhr->url, xhr->self_url)) {
            fail("The destination is not listed in the script's @connect metadata"sv);
            return;
        }
        if (auto headers = payload.get_object("headers"sv); headers.has_value()) {
            bool valid = true;
            headers->for_each_member([&](String const& name, JsonValue const& value) {
                if (!value.is_string() || name.is_empty() || !is_valid_header_text(name) || !is_valid_header_text(value.as_string()) || is_forbidden_request_header(name)) {
                    valid = false;
                    return;
                }
                xhr->headers->set(HTTP::Header::isomorphic_encode(name, value.as_string()));
            });
            if (!valid) {
                fail("GM_xmlhttpRequest headers contain a forbidden or malformed header"sv);
                return;
            }
        }
        if (auto body = payload.get_string("body"sv); body.has_value()) {
            auto decoded = decode_base64(*body);
            if (decoded.is_error() || decoded.value().size() > maximum_xhr_response_bytes) {
                fail("GM_xmlhttpRequest body is malformed or too large"sv);
                return;
            }
            xhr->body = decoded.release_value();
        }
        auto key = MUST(String::formatted("{}:{}", token_hex, request_id));
        m_xhrs.set(key, xhr);

        if (auto timeout = payload.get_double_with_precision_loss("timeout"sv); timeout.has_value() && *timeout > 0) {
            auto milliseconds = static_cast<int>(min(*timeout, 600'000.0));
            xhr->timeout_timer = Core::Timer::create_single_shot(AK::Duration::from_milliseconds(milliseconds), [this, key] {
                if (auto pending = m_xhrs.get(key); pending.has_value())
                    finish_xhr(*pending.value(), "timeout"sv, "Request timed out"_string);
            });
            xhr->timeout_timer->start();
        }

        JsonObject loadstart;
        loadstart.set("type"sv, "xhr"sv);
        loadstart.set("requestId"sv, request_id);
        loadstart.set("event"sv, "loadstart"sv);
        loadstart.set("readyState"sv, 1);
        page.async_customization_gm_dispatch(token_hex, {}, loadstart.serialized());
        start_xhr_hop(xhr);
        return;
    }

    if (operation == "downloadAbort"sv) {
        for (auto const& pending : m_pending_download_choosers) {
            if (!pending->canceled && pending->token == token_hex && pending->request_id == payload.get_u64("requestId"sv).value_or(0)) {
                pending->canceled = true;
                send_response(page, token_hex, pending->request_id, Error::from_string_literal("Download was canceled"));
            }
        }
        Vector<u64> download_ids;
        for (auto const& download : m_downloads) {
            if (download.value->token == token_hex && download.value->request_id == payload.get_u64("requestId"sv).value_or(0))
                download_ids.append(download.key);
        }
        for (auto id : download_ids)
            Application::the().file_downloader().cancel_download(id);
        send_response(page, token_hex, request_id, JsonValue {});
        return;
    }

    if (operation == "download"sv) {
        if (!has_any_grant(grants, Array { "GM_download"sv, "GM.download"sv })) {
            fail("GM_download is not granted"sv);
            return;
        }
        auto url_text = payload.get_string("url"sv);
        auto url = url_text.has_value() ? URL::Parser::basic_parse(*url_text) : Optional<URL::URL> {};
        if (!url.has_value()
            || !url->username().is_empty()
            || !url->password().is_empty()
            || !connect_allows(record.connects, *url, page.view().url())) {
            fail("GM_download destination is invalid or not listed in @connect"sv);
            return;
        }
        auto requested_name = payload.get_string("name"sv).value_or(String {}).to_byte_string();
        if (requested_name.is_empty())
            requested_name = LexicalPath::basename(url->serialize_path());
        auto filename = Web::sanitize_suggested_download_filename(LexicalPath::basename(requested_name));
        if (filename.is_empty())
            filename = "download"_string;
        auto session = m_session.strong_ref();
        if (!session || !session->may_start_download()) {
            fail("The browsing session has ended"sv);
            return;
        }
        if (!m_download_watcher)
            m_download_watcher = make<DownloadWatcher>(*this);
        auto redirect_policy = [connects = record.connects, source_url = Optional<URL::URL> { page.view().url() }](URL::URL const& target) {
            return target.username().is_empty() && target.password().is_empty() && connect_allows(connects, target, source_url);
        };
        auto download = adopt_ref(*new DownloadRequest(page));
        download->token = token_hex;
        download->request_id = request_id;
        auto start = [download, url = url.release_value(), redirect_policy = move(redirect_policy)](Runtime& runtime, BrowsingSession& session, LexicalPath const& destination) mutable {
            // A userscript never gains overwrite permission or sees a native path.
            Application::the().file_downloader().download_file(session, url, destination, FileDownloader::MayReplaceDestination::No, move(redirect_policy), [&runtime, download](u64 id) {
                runtime.m_downloads.set(id, download);
            });
        };
        if (!Application::the().should_prompt_for_download(m_is_private)) {
            auto destination = Application::the().default_path_for_downloaded_file(filename.to_byte_string(), m_is_private);
            if (destination.is_error()) {
                fail("The download folder is unavailable"sv);
                return;
            }
            start(*this, *session, destination.value());
            return;
        }

        if (m_pending_download_choosers.size() >= 8) {
            fail("Too many pending download dialogs"sv);
            return;
        }
        m_pending_download_choosers.append(download);
        // A dialog can outlive the private session, document or script grant.
        auto take_pending = [weak_session = m_session, download]() -> Runtime* {
            auto session = weak_session.strong_ref();
            if (!session || !session->may_start_download())
                return nullptr;
            auto* manager = session->customization_manager_if_initialized();
            auto* runtime = manager ? manager->runtime_if_exists() : nullptr;
            if (!runtime || !runtime->m_pending_download_choosers.remove_first_matching([&](auto const& entry) { return entry.ptr() == download.ptr(); }))
                return nullptr;
            if (download->canceled || !download->page->is_open() || !runtime->is_token_current(download->token))
                return nullptr;
            auto const& record = runtime->m_tokens.find(download->token)->value;
            if (record.page.ptr() != download->page.ptr() || runtime->m_registry.validate(record.token, *record.owner, Capability::Download).is_error())
                return nullptr;
            return runtime;
        };
        auto chooser = Application::the().path_for_downloaded_file(filename.to_byte_string(), session.ptr());
        chooser->when_resolved([take_pending, start = move(start)](auto const& destination) mutable {
            if (auto* runtime = take_pending()) {
                if (auto session = runtime->m_session.strong_ref())
                    start(*runtime, *session, destination);
            }
        });
        chooser->when_rejected([take_pending, download](Error const&) {
            if (auto* runtime = take_pending())
                runtime->send_response(*download->page, download->token, download->request_id, Error::from_string_literal("Download was canceled"));
        });
        return;
    }

    fail("Unsupported GM operation"sv);
}

ErrorOr<void> Runtime::remove_value_from_manager(StringView installation_id, u32 expected_revision, StringView key)
{
    if (installation_id.is_empty() || key.is_empty())
        return Error::from_string_literal("Invalid stored-value deletion request");

    TRY(m_manager.store().remove_value_for_active_script(installation_id, expected_revision, key));

    // A manager deletion is a remote commit to every running script world in this session.
    // A fresh origin prevents any world from mistaking it for its own pending write; the
    // ScriptWorld reconciliation path updates the committed baseline without erasing a
    // different same-key optimistic write still in flight.
    JsonObject change;
    change.set("type"sv, "value-changed"sv);
    change.set("key"sv, key);
    change.set("value"sv, JsonValue {});
    change.set("revision"sv, expected_revision);
    change.set("installationIncarnation"sv, installation_incarnation(installation_id));
    change.set("originId"sv, generate_random_uuid());
    auto serialized = change.serialized();
    auto id = MUST(String::from_utf8(installation_id));
    for_each_session_page([&](WebContentPage& page) {
        page.async_customization_gm_dispatch({}, id, serialized);
    });
    return {};
}

void Runtime::download_finished(u64 download_id, bool succeeded, Optional<String> error)
{
    auto download = m_downloads.take(download_id);
    if (!download.has_value())
        return;
    if (!is_token_current(download.value()->token)) {
        revoke_token(download.value()->token);
        return;
    }
    JsonObject message;
    message.set("type"sv, "download"sv);
    message.set("requestId"sv, download.value()->request_id);
    message.set("event"sv, succeeded ? "load"sv : "error"sv);
    if (error.has_value())
        message.set("error"sv, *error);
    if (m_tokens.contains(download.value()->token))
        download.value()->page->async_customization_gm_dispatch(download.value()->token, {}, message.serialized());
}

void Runtime::start_xhr_hop(NonnullRefPtr<XhrRequest> xhr)
{
    xhr->last_progress_report = 0;
    xhr->response_headers_received = false;
    xhr->response_is_redirect = false;
    xhr->buffered_progress_loaded.clear();
    xhr->buffered_progress_total.clear();

    NetworkFetch::Request request;
    request.is_private = m_is_private;
    request.method = xhr->method;
    request.url = xhr->url;
    request.headers = HTTP::HeaderList::create(xhr->headers->headers());
    request.body = MUST(ByteBuffer::copy(xhr->body.bytes()));
    request.body_limit = maximum_xhr_response_bytes;
    request.include_credentials = !xhr->anonymous;

    auto key = MUST(String::formatted("{}:{}", xhr->token, xhr->request_id));
    auto dispatch_progress = [this, key](u64 loaded, Optional<u64> total) {
        auto pending = m_xhrs.get(key);
        if (!pending.has_value() || pending.value()->finished)
            return;
        auto& xhr = *pending.value();
        if (!is_token_current(xhr.token)) {
            revoke_token(xhr.token);
            return;
        }
        if (loaded - xhr.last_progress_report < 64 * 1024 && (!total.has_value() || loaded != *total))
            return;
        xhr.last_progress_report = loaded;
        JsonObject progress;
        progress.set("type"sv, "xhr"sv);
        progress.set("requestId"sv, xhr.request_id);
        progress.set("event"sv, "progress"sv);
        progress.set("readyState"sv, 3);
        progress.set("loaded"sv, loaded);
        progress.set("total"sv, total.value_or(0));
        xhr.page->async_customization_gm_dispatch(xhr.token, {}, progress.serialized());
    };
    auto fetch = NetworkFetch::start(move(request),
        [this, key, dispatch_progress](u64 loaded, Optional<u64> total) {
            auto pending = m_xhrs.get(key);
            if (!pending.has_value() || pending.value()->finished)
                return;
            auto& xhr = *pending.value();
            if (!is_token_current(xhr.token)) {
                revoke_token(xhr.token);
                return;
            }
            if (xhr.response_is_redirect)
                return;
            if (!xhr.response_headers_received) {
                // Some RequestServer transports deliver a body chunk before the headers callback
                // reaches this Runtime. Buffer only the latest scalar progress sample so it can
                // be delivered after the readyState-2 event; body bytes remain NetworkFetch-owned.
                xhr.buffered_progress_loaded = loaded;
                xhr.buffered_progress_total = total;
                return;
            }
            dispatch_progress(loaded, total);
        },
        [this, key](NetworkFetchResult result) {
            auto pending = m_xhrs.get(key);
            if (!pending.has_value() || pending.value()->finished)
                return;
            NonnullRefPtr xhr = *pending.value();
            if (!is_token_current(xhr->token)) {
                revoke_token(xhr->token);
                return;
            }
            if (result.error.has_value()) {
                finish_xhr(*xhr, "error"sv, result.error);
                return;
            }
            if (result.is_redirect()) {
                auto location = result.headers->get("Location"sv);
                auto next = location.has_value() ? xhr->url.complete_url(*location) : Optional<URL::URL> {};
                if (!next.has_value() || ++xhr->redirects > maximum_redirects) {
                    finish_xhr(*xhr, "error"sv, "Redirect without a valid location or too many redirects"_string);
                    return;
                }
                // Every redirect target must satisfy @connect again; a script cannot escape its allowlist.
                if (!connect_allows(xhr->connects, *next, xhr->self_url)) {
                    finish_xhr(*xhr, "error"sv, "Redirect target is not listed in @connect"_string);
                    return;
                }
                auto status = *result.status;
                if (status == 303 || ((status == 301 || status == 302) && xhr->method == "POST"sv)) {
                    xhr->method = "GET"sv;
                    xhr->body.clear();
                }
                xhr->url = next.release_value();
                Core::deferred_invoke([this, xhr] {
                    if (!xhr->finished)
                        start_xhr_hop(xhr);
                });
                return;
            }

            auto serialized_response_headers = serialize_xhr_response_headers(*result.headers);
            if (serialized_response_headers.is_error()) {
                finish_xhr(*xhr, "error"sv, "Response headers exceeded the GM XHR size limit"_string);
                return;
            }

            JsonObject load;
            load.set("type"sv, "xhr"sv);
            load.set("requestId"sv, xhr->request_id);
            load.set("event"sv, "load"sv);
            load.set("readyState"sv, 4);
            load.set("status"sv, result.status.value_or(0));
            load.set("statusText"sv, result.reason_phrase);
            load.set("finalUrl"sv, xhr->url.serialize());
            load.set("responseHeaders"sv, serialized_response_headers.release_value());
            load.set("contentType"sv, result.headers->get("Content-Type"sv).map([](auto const& value) { return MUST(String::from_byte_string(value)); }).value_or(String {}));
            load.set("loaded"sv, result.body.size());
            load.set("total"sv, result.body.size());
            load.set("body"sv, MUST(encode_base64(result.body.bytes())));
            xhr->finished = true;
            if (xhr->timeout_timer)
                xhr->timeout_timer->stop();
            m_xhrs.remove(key);
            xhr->page->async_customization_gm_dispatch(xhr->token, {}, load.serialized());
        },
        [this, key, dispatch_progress](Optional<u32> status, String const& reason_phrase, HTTP::HeaderList const& headers) {
            auto pending = m_xhrs.get(key);
            if (!pending.has_value() || pending.value()->finished)
                return;
            auto& xhr = *pending.value();
            if (!is_token_current(xhr.token)) {
                revoke_token(xhr.token);
                return;
            }

            // Native XHR hides intermediate redirect responses. Do not publish state 2 until
            // headers belong to the final response that passed this hop's @connect validation.
            if (!status.has_value())
                return;
            switch (*status) {
            case 301:
            case 302:
            case 303:
            case 307:
            case 308:
                xhr.response_headers_received = true;
                xhr.response_is_redirect = true;
                xhr.buffered_progress_loaded.clear();
                xhr.buffered_progress_total.clear();
                return;
            default:
                break;
            }

            if (xhr.response_headers_received)
                return;
            xhr.response_headers_received = true;

            auto serialized_response_headers = serialize_xhr_response_headers(headers);
            if (serialized_response_headers.is_error()) {
                finish_xhr(xhr, "error"sv, "Response headers exceeded the GM XHR size limit"_string);
                return;
            }

            JsonObject headers_received;
            headers_received.set("type"sv, "xhr"sv);
            headers_received.set("requestId"sv, xhr.request_id);
            headers_received.set("event"sv, "headers"sv);
            headers_received.set("readyState"sv, 2);
            headers_received.set("status"sv, *status);
            headers_received.set("statusText"sv, reason_phrase);
            headers_received.set("finalUrl"sv, xhr.url.serialize());
            headers_received.set("responseHeaders"sv, serialized_response_headers.release_value());
            headers_received.set("loaded"sv, 0);
            if (auto content_length = headers.get("Content-Length"sv); content_length.has_value())
                headers_received.set("total"sv, content_length->to_number<u64>().value_or(0));
            xhr.page->async_customization_gm_dispatch(xhr.token, {}, headers_received.serialized());

            if (xhr.buffered_progress_loaded.has_value()) {
                auto loaded = xhr.buffered_progress_loaded.release_value();
                auto total = xhr.buffered_progress_total;
                xhr.buffered_progress_total.clear();
                dispatch_progress(loaded, total);
            }
        });
    if (fetch.is_error()) {
        finish_xhr(*xhr, "error"sv, MUST(String::formatted("{}", fetch.error())));
        return;
    }
    xhr->fetch = fetch.release_value();
}

void Runtime::finish_xhr(XhrRequest& xhr, StringView event, Optional<String> error)
{
    if (xhr.finished)
        return;
    if (!is_token_current(xhr.token)) {
        revoke_token(xhr.token);
        return;
    }
    xhr.finished = true;
    NonnullRefPtr protected_xhr = xhr;
    if (xhr.fetch)
        xhr.fetch->cancel();
    if (xhr.timeout_timer)
        xhr.timeout_timer->stop();
    m_xhrs.remove(MUST(String::formatted("{}:{}", xhr.token, xhr.request_id)));
    JsonObject message;
    message.set("type"sv, "xhr"sv);
    message.set("requestId"sv, xhr.request_id);
    message.set("event"sv, event);
    message.set("readyState"sv, 4);
    message.set("status"sv, 0);
    message.set("finalUrl"sv, xhr.url.serialize());
    if (error.has_value())
        message.set("error"sv, *error);
    xhr.page->async_customization_gm_dispatch(xhr.token, {}, message.serialized());
}

void Runtime::installation_changed(StringView installation_id)
{
    m_prepared_scripts.remove(installation_id);
    // Tear down every running instance and capability of the installation; the next population of a
    // matching document receives the new state. Owned DOM nodes are removed by the renderer.
    Optional<String> prior_incarnation;
    if (auto current = m_installation_incarnations.get(installation_id); current.has_value())
        prior_incarnation = *current;

    m_registry.revoke_installation(installation_id);
    Vector<String> tokens;
    for (auto const& entry : m_tokens) {
        if (entry.value.installation_id == installation_id)
            tokens.append(entry.key);
    }
    for (auto const& token : tokens)
        revoke_token(token);

    auto active_installation = m_manager.store().active_revisioned_installation(installation_id);
    auto installation = MUST(String::from_utf8(installation_id));
    Optional<String> current_incarnation;
    if (!active_installation.is_error() && !active_installation.value().has_value()) {
        clear_tab_storage_for_installation(installation_id);
        m_installation_incarnations.remove(installation);
    } else {
        // `notify_changed` is used only for install/update/enable/disable/rollback/removal,
        // not value writes or ordering moves. A fresh incarnation prevents delayed messages
        // from an earlier promoted state reaching a later document with the same ID/revision.
        current_incarnation = generate_random_uuid();
        m_installation_incarnations.set(installation, *current_incarnation);
    }

    JsonObject barrier;
    if (prior_incarnation.has_value()) {
        barrier.set("type"sv, "revoke"sv);
        barrier.set("installationIncarnation"sv, *prior_incarnation);
    } else {
        barrier.set("type"sv, "installation-incarnation"sv);
    }
    // Empty means the installation is removed. Receivers retain this bounded gate so a
    // delayed snapshot from before removal cannot revive a same-ID installation.
    barrier.set("currentInstallationIncarnation"sv, current_incarnation.value_or(String {}));
    auto payload = barrier.serialized();
    for_each_session_page([&](WebContentPage& page) {
        page.async_customization_gm_dispatch({}, installation, payload);
    });
    broadcast_user_styles_if_changed();
    publish_site_activity_for_session();
}

ErrorOr<void> Runtime::promote_staged_and_replace_values(StringView installation_id, u32 expected_staged_revision, Optional<u32> expected_active_revision, StringView expected_installation_incarnation, i64 expected_mutation_generation, bool allow_overwrite_local_edits, ReadonlySpan<Value> values)
{
    auto id = TRY(String::from_utf8(installation_id));
    if (m_value_restore_barriers.contains(id))
        return Error::from_string_literal("A stored-value restore is already in progress for this userscript");

    m_value_restore_barriers.set(id);
    ScopeGuard clear_barrier { [&] { m_value_restore_barriers.remove(id); } };

    TRY(m_manager.store().promote_staged_and_replace_values(id, expected_staged_revision, expected_active_revision, expected_installation_incarnation, expected_mutation_generation, allow_overwrite_local_edits, values));
    // The synchronous Store transaction committed the source and full value set. Revoke old
    // capabilities and cancel token-owned operations before returning success to the UI.
    installation_changed(id);
    return {};
}

void Runtime::site_override_changed(StringView installation_id, URL::URL const& url, bool disabled)
{
    auto host = Web::content_blocking_site(url);
    if (!host.has_value())
        return;

    if (disabled) {
        Vector<String> tokens_to_revoke;
        for (auto const& entry : m_tokens) {
            auto const& token = entry.value;
            if (token.installation_id != installation_id)
                continue;
            // A token without authenticated host provenance came from an unverified
            // population path. Conservatively revoke it when any host is excluded.
            if (!token.authenticated_document_host.has_value() || *token.authenticated_document_host == *host)
                tokens_to_revoke.append(entry.key);
        }

        for (auto const& token_hex : tokens_to_revoke) {
            auto token = m_tokens.get(token_hex);
            if (!token.has_value())
                continue;
            auto page = token->page;
            auto incarnation = token->installation_incarnation;
            JsonObject revoke;
            revoke.set("type"sv, "revoke"sv);
            revoke.set("installationIncarnation"sv, move(incarnation));
            page->async_customization_gm_dispatch(token_hex, MUST(String::from_utf8(installation_id)), revoke.serialized());
            revoke_token(token_hex);
        }
    }

    // UserCSS is a preference-only feature, so its existing live style-set channel
    // applies the host change immediately. Existing JavaScript side effects cannot
    // be undone; userscripts omitted from a future snapshot require a reload.
    broadcast_user_styles_if_changed();
    publish_site_activity_for_session();
}

void Runtime::customization_site_settings_changed()
{
    auto const& settings = Application::settings();
    Vector<String> tokens_to_revoke;
    for (auto const& entry : m_tokens) {
        auto const& token = entry.value;
        bool enabled = token.authenticated_document_host.has_value()
            ? settings.customization_site_enabled_for_host(CustomizationSiteKind::Userscripts, *token.authenticated_document_host)
            : !settings.customization_site_has_disabled_hosts(CustomizationSiteKind::Userscripts);
        if (!enabled)
            tokens_to_revoke.append(entry.key);
    }

    for (auto const& token_hex : tokens_to_revoke) {
        auto token = m_tokens.get(token_hex);
        if (!token.has_value())
            continue;
        auto page = token->page;
        auto installation_id = token->installation_id;
        JsonObject revoke;
        revoke.set("type"sv, "revoke"sv);
        revoke.set("installationIncarnation"sv, token->installation_incarnation);
        page->async_customization_gm_dispatch(token_hex, move(installation_id), revoke.serialized());
        revoke_token(token_hex);
    }

    // The browser-owned style set applies/removes the merged site policy in open documents.
    broadcast_user_styles_if_changed();
    publish_site_activity_for_session();
}

void Runtime::broadcast_user_styles_if_changed()
{
    auto set = user_style_set();
    if (m_last_broadcast_style_set.has_value() && *m_last_broadcast_style_set == set)
        return;
    m_last_broadcast_style_set = set;
    for_each_session_page([&](WebContentPage& page) {
        page.async_set_customization_user_styles(set);
    });
}

Vector<MenuCommandInfo> Runtime::menu_commands()
{
    Vector<MenuCommandInfo> commands;
    Vector<String> stale_tokens;
    for (auto const& entry : m_tokens) {
        auto const& record = entry.value;
        if (!is_token_current(entry.key)) {
            stale_tokens.append(entry.key);
            continue;
        }
        for (auto const& command : record.menu_commands) {
            commands.append({
                .token = entry.key,
                .installation_id = record.installation_id,
                .script_name = record.script_name,
                .command_id = command.id,
                .name = command.name,
                .page_url = record.page->view().url().serialize(),
                .page_title = record.page->view().title().to_utf8(),
            });
        }
    }
    for (auto const& token : stale_tokens)
        revoke_token(token);
    return commands;
}

bool MenuCommandDisplayBudget::try_add(size_t label_bytes)
{
    if (m_row_count >= maximum_rows || label_bytes > maximum_label_bytes - m_retained_label_bytes) {
        ++m_omitted_count;
        return false;
    }
    ++m_row_count;
    m_retained_label_bytes += label_bytes;
    return true;
}

String MenuCommandDisplayBudget::bounded_script_name(StringView script_name)
{
    constexpr size_t maximum_display_bytes = 128;
    constexpr size_t ellipsis_bytes = 3;
    auto bytes = script_name;
    if (bytes.length() <= maximum_display_bytes)
        return MUST(String::from_utf8(bytes));

    auto prefix_length = maximum_display_bytes - ellipsis_bytes;
    while (prefix_length > 0 && (static_cast<u8>(bytes[prefix_length]) & 0xc0) == 0x80)
        --prefix_length;
    StringBuilder builder;
    builder.append(bytes.substring_view(0, prefix_length));
    builder.append("…"sv);
    return MUST(builder.to_string());
}

Vector<MenuCommandInfo> Runtime::menu_commands_for_page(WebContentPage const& page, size_t* omitted_count)
{
    struct Candidate {
        String token;
        TokenRecord const* record { nullptr };
    };

    Vector<Candidate> records;
    records.ensure_capacity(min(m_tokens.size(), ExecutionRegistry::maximum_live_handles));
    for (auto const& entry : m_tokens) {
        auto const& record = entry.value;
        if (record.page.ptr() == &page)
            records.append({ entry.key, &record });
    }
    // m_tokens is a hash map. Sort its bounded (at most registry capacity) page-local records
    // before selecting rows so the visible subset is stable rather than hash-iteration order.
    quick_sort(records, [](auto const& left, auto const& right) {
        if (left.record->installation_id != right.record->installation_id)
            return left.record->installation_id < right.record->installation_id;
        if (left.record->revision != right.record->revision)
            return left.record->revision < right.record->revision;
        return left.token < right.token;
    });

    Vector<MenuCommandInfo> commands;
    Vector<String> stale_tokens;
    MenuCommandDisplayBudget budget;
    for (auto const& candidate : records) {
        auto const& record = *candidate.record;
        if (!is_token_current(candidate.token)) {
            stale_tokens.append(candidate.token);
            continue;
        }
        auto display_script_name = MenuCommandDisplayBudget::bounded_script_name(record.script_name.bytes_as_string_view());
        for (auto const& command : record.menu_commands) {
            size_t label_bytes = display_script_name.bytes().size() + command.name.bytes().size() + 2;
            if (!budget.try_add(label_bytes))
                continue;
            commands.append({
                .token = candidate.token,
                .installation_id = {},
                .script_name = display_script_name,
                .command_id = command.id,
                .name = command.name,
                .page_url = {},
                .page_title = {},
            });
        }
    }
    for (auto const& token : stale_tokens)
        revoke_token(token);
    if (omitted_count)
        *omitted_count = budget.omitted_count();
    return commands;
}

ErrorOr<void> Runtime::invoke_menu_command(StringView token, StringView command_id)
{
    auto record = m_tokens.get(token);
    if (!record.has_value() || !is_token_current(token)) {
        if (record.has_value())
            revoke_token(MUST(String::from_utf8(token)));
        return Error::from_string_literal("The menu command's page is no longer available");
    }
    bool found = false;
    for (auto const& command : record->menu_commands) {
        if (command.id == command_id)
            found = true;
    }
    if (!found)
        return Error::from_string_literal("The menu command is no longer registered");
    JsonObject message;
    message.set("type"sv, "menu"sv);
    message.set("id"sv, command_id);
    record->page->async_customization_gm_dispatch(MUST(String::from_utf8(token)), {}, message.serialized());
    return {};
}

ErrorOr<Vector<String>> Runtime::missing_dependencies(StringView source)
{
    auto parsed = parse_userscript_metadata(source);
    if (!parsed.metadata.has_value())
        return Error::from_string_literal("Userscript metadata is invalid");
    Vector<String> missing;
    auto check = [&](URL::URL const& url) -> ErrorOr<void> {
        auto serialized = url.serialize();
        if (!TRY(m_manager.store().cached_dependency(serialized)).has_value())
            missing.append(serialized);
        return {};
    };
    for (auto const& url : parsed.metadata->require_urls)
        TRY(check(url));
    for (auto const& resource : parsed.metadata->resources)
        TRY(check(resource.url));
    return missing;
}

void Runtime::fetch_dependencies(String source, bool refresh, DependencyCompletion completion)
{
    auto parsed = parse_userscript_metadata(source);
    if (!parsed.metadata.has_value()) {
        completion(Error::from_string_literal("Userscript metadata is invalid"));
        return;
    }
    auto plan = build_dependency_plan(*parsed.metadata);
    if (!plan.valid) {
        completion(Error::from_string_literal("The @require/@resource list is invalid"));
        return;
    }
    size_t reused_cached_count = 0;
    if (!refresh) {
        plan.dependencies.remove_all_matching([&](PlannedDependency const& dependency) {
            auto cached = m_manager.store().cached_dependency(dependency.url.serialize());
            if (cached.is_error() || !cached.value().has_value())
                return false;
            ++reused_cached_count;
            return true;
        });
    }
    if (plan.dependencies.is_empty()) {
        completion(DependencyFetchSummary { .downloaded_count = 0, .reused_cached_count = reused_cached_count });
        return;
    }

    auto is_private = m_is_private;
    auto content_types = adopt_ref(*new DependencyFetchState);
    auto batch = DependencyBatch::create(plan, [is_private, content_types](URL::URL url, size_t body_limit, DependencyBatch::FetchCallback callback) {
        NetworkFetch::Request request;
        request.is_private = is_private;
        request.url = url;
        request.body_limit = body_limit;
        auto fetch = NetworkFetch::start(move(request), {}, [content_types, callback = move(callback)](NetworkFetchResult result) mutable {
            if (result.error.has_value() || !result.status.has_value()) {
                callback({});
                return;
            }
            DependencyFetchResponse response;
            response.response_url = result.url;
            response.status_code = static_cast<u16>(*result.status);
            if (result.is_redirect()) {
                if (auto location = result.headers->get("Location"sv); location.has_value())
                    response.redirect_location = result.url.complete_url(*location);
            } else {
                response.body = move(result.body);
                content_types->values.append(result.headers->get("Content-Type"sv).value_or("application/octet-stream"sv));
            }
            callback(move(response));
        });
        if (fetch.is_error()) {
            callback({});
            return;
        }
        content_types->fetches.append(fetch.release_value());
    });
    if (batch.is_error()) {
        completion(batch.release_error());
        return;
    }
    auto batch_ref = batch.release_value();
    auto weak_session = m_session;
    auto* expected_manager = &m_manager;
    auto started = batch_ref->start([weak_session, expected_manager, batch_ref, content_types, plan, reused_cached_count, completion = move(completion)](Optional<CompletedDependencyBatch> completed, String error) mutable {
        (void)batch_ref;
        if (!completed.has_value()) {
            completion(Error::from_string_view(error.is_empty() ? "A dependency could not be downloaded"sv : error.bytes_as_string_view()));
            return;
        }
        auto* session = weak_session.ptr();
        auto* manager = session ? session->customization_manager_if_initialized() : nullptr;
        if (manager != expected_manager) {
            completion(Error::from_string_literal("Customization session ended before dependencies were saved"));
            return;
        }
        size_t index = 0;
        for (auto const& dependency : completed->dependencies) {
            // Cache under the declared URL so the snapshot can look bodies up from metadata.
            auto declared = index < plan.dependencies.size() ? plan.dependencies[index].url.serialize() : dependency.final_url.serialize();
            auto content_type = index < content_types->values.size() ? content_types->values[index] : ByteString { "application/octet-stream"sv };
            auto stored = manager->store().set_cached_dependency(declared, content_type, dependency.body.bytes());
            if (stored.is_error()) {
                completion(stored.release_error());
                return;
            }
            ++index;
        }
        completion(DependencyFetchSummary {
            .downloaded_count = completed->dependencies.size(),
            .reused_cached_count = reused_cached_count,
        });
    });
    if (started.is_error())
        completion(started.release_error());
}

String Runtime::source_digest(StringView source)
{
    return MUST(String::from_byte_string(encode_hex(Crypto::Hash::digest(Crypto::Hash::HashKind::SHA256, source.bytes()).bytes())));
}

void Runtime::check_for_update(StringView installation_id, Function<void(ErrorOr<UpdateCheckResult>)> completion)
{
    auto active = m_manager.store().active_revisioned_installation(installation_id);
    if (active.is_error() || !active.value().has_value()) {
        completion(Error::from_string_literal("The customization is not installed"));
        return;
    }
    auto checked_revision = active.value()->revision;
    auto checked_source_digest = source_digest(active.value()->installation.source.bytes_as_string_view());
    auto checked_incarnation = active.value()->installation_incarnation;
    auto checked_mutation_generation = active.value()->mutation_generation;
    auto installation = active.value()->installation;
    Optional<URL::URL> check_url;
    if (installation.kind == Kind::Script) {
        auto parsed = parse_userscript_metadata(installation.source);
        if (parsed.metadata.has_value())
            check_url = parsed.metadata->download_url.has_value() ? parsed.metadata->download_url : parsed.metadata->update_url;
    } else {
        auto parsed = Web::Customization::parse_usercss_metadata(installation.source);
        if (parsed.metadata.has_value())
            check_url = parsed.metadata->update_url;
    }
    if (!check_url.has_value()) {
        if (auto provenance = JsonValue::from_string(installation.provenance_json); !provenance.is_error() && provenance.value().is_object()) {
            if (auto install_url = provenance.value().as_object().get_string("installUrl"sv); install_url.has_value())
                check_url = URL::Parser::basic_parse(*install_url);
        }
    }
    if (!check_url.has_value()) {
        completion(Error::from_string_literal("No @downloadURL, @updateURL or install URL is known for this customization"));
        return;
    }
    auto url = check_url.release_value();
    fetch_customization_source(m_is_private, url, maximum_source_download_bytes, [installation = move(installation), checked_revision, checked_source_digest = move(checked_source_digest), checked_incarnation = move(checked_incarnation), checked_mutation_generation, url, completion = move(completion)](ErrorOr<NetworkFetchResult> result) mutable {
        if (result.is_error()) {
            completion(result.release_error());
            return;
        }
        auto source = String::from_utf8(StringView { result.value().body.bytes() });
        if (source.is_error()) {
            completion(Error::from_string_literal("The update source is not valid UTF-8"));
            return;
        }
        Optional<String> remote_version;
        if (installation.kind == Kind::Script) {
            auto parsed = parse_userscript_metadata(source.value());
            if (parsed.metadata.has_value())
                remote_version = parsed.metadata->version;
        } else {
            auto parsed = Web::Customization::parse_usercss_metadata(source.value());
            if (parsed.metadata.has_value())
                remote_version = parsed.metadata->version;
        }
        if (!remote_version.has_value()) {
            completion(Error::from_string_literal("The update source has no valid metadata version"));
            return;
        }
        UpdateCheckResult update;
        update.installed_version = installation.version;
        update.installed_revision = checked_revision;
        update.installed_source_digest = move(checked_source_digest);
        update.installed_incarnation = move(checked_incarnation);
        update.installed_mutation_generation = checked_mutation_generation;
        update.remote_version = *remote_version;
        update.source_url = url.serialize();
        // NB: Versions are compared component-wise numerically, as the reference managers do.
        auto compare = [](StringView a, StringView b) {
            auto left = a.split_view('.');
            auto right = b.split_view('.');
            for (size_t i = 0; i < max(left.size(), right.size()); ++i) {
                auto l = i < left.size() ? left[i].to_number<u64>().value_or(0) : 0;
                auto r = i < right.size() ? right[i].to_number<u64>().value_or(0) : 0;
                if (l != r)
                    return l < r ? -1 : 1;
            }
            return 0;
        };
        update.has_update = compare(installation.version, *remote_version) < 0;
        if (update.has_update)
            update.source = source.release_value();
        completion(move(update));
    });
}

static StringView variable_type_name(Web::Customization::UserCSSVariableType type)
{
    switch (type) {
    case Web::Customization::UserCSSVariableType::Text:
        return "text"sv;
    case Web::Customization::UserCSSVariableType::Color:
        return "color"sv;
    case Web::Customization::UserCSSVariableType::Checkbox:
        return "checkbox"sv;
    case Web::Customization::UserCSSVariableType::Select:
        return "select"sv;
    case Web::Customization::UserCSSVariableType::Image:
        return "image"sv;
    case Web::Customization::UserCSSVariableType::Number:
        return "number"sv;
    case Web::Customization::UserCSSVariableType::Range:
        return "range"sv;
    }
    return "text"sv;
}

static ErrorOr<Vector<Web::Customization::UserCSSVariableOverride>> parse_overrides(StringView json)
{
    Vector<Web::Customization::UserCSSVariableOverride> overrides;
    auto parsed = TRY(JsonValue::from_string(json));
    if (!parsed.is_object())
        return overrides;
    parsed.as_object().for_each_member([&](String const& name, JsonValue const& value) {
        if (value.is_string())
            overrides.append({ name, value.as_string() });
    });
    return overrides;
}

ErrorOr<Vector<StyleVariableInfo>> Runtime::style_variables(StringView installation_id)
{
    auto active = TRY(m_manager.store().active_revisioned_installation(installation_id));
    if (!active.has_value() || active->installation.kind != Kind::Style)
        return Error::from_string_literal("Not an installed user style");
    auto parsed = Web::Customization::parse_usercss_metadata(active->installation.source);
    if (!parsed.metadata.has_value())
        return Error::from_string_literal("UserCSS metadata is invalid");
    auto overrides = TRY(parse_overrides(TRY(m_manager.style_variable_overrides(installation_id))));
    Vector<StyleVariableInfo> variables;
    for (auto const& variable : parsed.metadata->variables) {
        StyleVariableInfo info;
        info.name = variable.name;
        info.label = variable.label;
        info.type = MUST(String::from_utf8(variable_type_name(variable.type)));
        info.default_value = variable.default_value;
        info.current_value = variable.default_value;
        for (auto const& override_value : overrides) {
            if (override_value.name == variable.name)
                info.current_value = override_value.value;
        }
        for (auto const& option : variable.options) {
            info.option_names.append(option.name);
            info.option_labels.append(option.label);
        }
        info.minimum = variable.minimum;
        info.maximum = variable.maximum;
        info.step = variable.step;
        info.unit = variable.unit;
        variables.append(move(info));
    }
    return variables;
}

String Runtime::user_style_set()
{
    return user_style_set(m_manager.store().injection_candidates());
}

String Runtime::user_style_set(ErrorOr<Vector<InjectionCandidate>> const& candidates)
{
    m_style_set_issues.clear();
    m_current_style_set_identities.clear();
    JsonArray styles;
    size_t aggregate_disabled_host_bytes = 0;
    constexpr size_t maximum_disabled_host_wire_bytes = 4 * 1024 * 1024;
    auto issue = [&](InjectionCandidate const& summary, StringView reason) {
        if (m_style_set_issues.size() < 64)
            m_style_set_issues.append(MUST(String::formatted("{}: {}", summary.name, reason)));
    };

    if (candidates.is_error()) {
        m_style_set_issues.append("Unable to read enabled installations; styles omitted"_string);
        return R"({"version":1,"styles":[]})"_string;
    }
    for (auto const& summary : candidates.value()) {
        if (summary.kind != Kind::Style)
            continue;
        auto active = m_manager.store().active_revisioned_installation(summary.id);
        if (active.is_error() || !active.value().has_value() || !active.value()->is_active)
            continue;
        auto const& installation = active.value()->installation;
        if (!installation.enabled || installation.kind != Kind::Style || active.value()->revision != summary.revision || active.value()->installation_incarnation != summary.incarnation)
            continue;
        auto source = installation.source.bytes_as_string_view();
        auto disabled_hosts = m_manager.disabled_sites(summary.id);
        if (disabled_hosts.is_error()) {
            issue(summary, "site override policy is unavailable; style omitted"sv);
            continue;
        }
        if (disabled_hosts.value().size() > 512) {
            issue(summary, "site override list exceeds its limit; style omitted"sv);
            continue;
        }
        auto const& globally_disabled_hosts = Application::settings().customization_site_disabled_hosts(CustomizationSiteKind::UserStyles);
        HashTable<String> effective_disabled_host_set;
        for (auto const& host : disabled_hosts.value())
            effective_disabled_host_set.set(host);
        for (auto const& host : globally_disabled_hosts)
            effective_disabled_host_set.set(host);
        if (effective_disabled_host_set.size() > 512) {
            issue(summary, "combined site policy exceeds its host limit; style omitted"sv);
            continue;
        }
        size_t style_disabled_host_bytes = 0;
        bool host_limits_exceeded = false;
        for (auto const& host : effective_disabled_host_set) {
            auto host_bytes = host.bytes().size();
            if (host_bytes > 128 || host_bytes > (maximum_disabled_host_wire_bytes / 6)) {
                host_limits_exceeded = true;
                break;
            }
            auto wire_bytes = host_bytes * 6 + 16;
            if (wire_bytes > maximum_disabled_host_wire_bytes - min(style_disabled_host_bytes, maximum_disabled_host_wire_bytes)) {
                host_limits_exceeded = true;
                break;
            }
            style_disabled_host_bytes += wire_bytes;
        }
        if (host_limits_exceeded || style_disabled_host_bytes > maximum_disabled_host_wire_bytes - min(aggregate_disabled_host_bytes, maximum_disabled_host_wire_bytes)) {
            issue(summary, "site override aggregate exceeds its limit; style omitted"sv);
            continue;
        }
        aggregate_disabled_host_bytes += style_disabled_host_bytes;
        auto parsed = Web::Customization::parse_usercss_metadata(source);
        Optional<Web::Customization::SourceRange> metadata_range;
        JsonArray variable_bindings;
        String body_text;
        bool body_is_preprocessed = false;
        if (parsed.metadata.has_value()) {
            if (!parsed.is_valid()) {
                issue(summary, "metadata is invalid"sv);
                continue;
            }
            if (parsed.metadata->preprocessor == Web::Customization::UserCSSPreprocessor::Uso) {
                auto overrides = parse_overrides(m_manager.style_variable_overrides(summary.id).value_or("{}"_string));
                if (overrides.is_error()) {
                    issue(summary, "USO variable values are invalid; style omitted"sv);
                    continue;
                }
                auto cooked = Web::Customization::preprocess_usercss_uso(source, overrides.value());
                if (cooked.is_error()) {
                    issue(summary, "USO preprocessing failed its bounded substitution or final policy; style omitted"sv);
                    continue;
                }
                body_text = cooked.release_value();
                body_is_preprocessed = true;
            } else {
                metadata_range = parsed.metadata->metadata_comment_range;
                auto overrides = parse_overrides(m_manager.style_variable_overrides(summary.id).value_or("{}"_string));
                auto resolved = overrides.is_error() ? ErrorOr<Web::Customization::UserCSSResolvedVariables> { overrides.release_error() } : Web::Customization::resolve_usercss_variable_values(parsed.metadata->variables, overrides.value());
                if (resolved.is_error()) {
                    issue(summary, "variable values are invalid"sv);
                    continue;
                }
                for (auto const& variable : resolved.value().variables) {
                    JsonObject binding;
                    binding.set("name"sv, MUST(String::formatted("--{}", variable.name)));
                    binding.set("value"sv, variable.value);
                    binding.set("allowSafePngUrl"sv, variable.allows_safe_png_url);
                    variable_bindings.must_append(move(binding));
                }
            }
        }

        if (parsed.metadata.has_value()
            && (parsed.metadata->preprocessor == Web::Customization::UserCSSPreprocessor::Less || parsed.metadata->preprocessor == Web::Customization::UserCSSPreprocessor::Stylus)) {
            auto compiler_identity = parsed.metadata->preprocessor == Web::Customization::UserCSSPreprocessor::Stylus
                ? UserCSSCompiler::stylus_compiler_identity
                : UserCSSCompiler::compiler_identity;
            auto override_record = m_manager.style_variable_overrides(installation.id);
            if (override_record.is_error()) {
                issue(summary, "Compiled style variable values could not be read; style omitted"sv);
                continue;
            }
            auto variables_digest = compiled_style_variables_digest(source, override_record.value());
            if (variables_digest.is_error()) {
                issue(summary, "Compiled style variable values are invalid; style omitted"sv);
                continue;
            }
            auto source_hash = source_digest(source);
            auto compiled = m_manager.store().compiled_style_css(installation.id, active.value()->installation_incarnation, active.value()->revision, compiler_identity, source_hash, variables_digest.value());
            if (compiled.is_error() || !compiled.value().has_value()) {
                issue(summary, "Compiled output is missing or stale; explicitly recompile this style in the manager"sv);
                continue;
            }
            body_text = compiled.release_value().release_value();
        } else if (!body_is_preprocessed) {
            StringBuilder body;
            if (metadata_range.has_value()) {
                body.append(source.substring_view(0, metadata_range->start));
                body.append(source.substring_view(metadata_range->end));
            } else {
                body.append(source);
            }
            body_text = body.to_string_without_validation();
        }
        auto sections = Web::Customization::UserCSSSectionSet::parse(body_text);
        if (sections.is_error() || !sections.value().is_valid()) {
            issue(summary, "@-moz-document sections are invalid"sv);
            continue;
        }

        JsonObject record;
        record.set("id"sv, installation.id);
        record.set("installationIncarnation"sv, active.value()->installation_incarnation);
        record.set("revision"sv, active.value()->revision);
        record.set("order"sv, installation.order);
        record.set("source"sv, body_text);
        record.set("variables"sv, move(variable_bindings));
        JsonArray disabled_host_values;
        for (auto const& host : effective_disabled_host_set)
            disabled_host_values.must_append(host);
        record.set("disabledHosts"sv, move(disabled_host_values));
        styles.must_append(move(record));
        m_current_style_set_identities.append({ installation.id, active.value()->installation_incarnation, active.value()->revision, {} });
    }
    JsonObject root;
    root.set("version"sv, 1);
    root.set("styles"sv, move(styles));
    return root.serialized();
}

}
