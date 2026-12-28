/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonParser.h>
#include <AK/LexicalPath.h>
#include <AK/Random.h>
#include <AK/ScopeGuard.h>
#include <LibCore/Directory.h>
#include <LibCore/Environment.h>
#include <LibCore/EventLoop.h>
#include <LibFileSystem/FileSystem.h>
#include <LibCore/StandardPaths.h>
#include <LibGfx/SystemTheme.h>
#include <LibMain/Main.h>
#include <LibURL/Parser.h>
#include <LibWeb/Customization/DocumentScriptRuntime.h>
#include <LibWebCommon/Customization/DocumentScriptDescriptors.h>
#include <LibWebView/Application.h>
#include <LibWebView/Customization/Manager.h>
#include <LibWebView/Customization/Runtime.h>
#include <LibWebView/HeadlessWebView.h>
#include <LibWebView/Utilities.h>
#include <LibWebView/WebContentPage.h>

namespace WebView::Customization {

struct CustomizationRuntimeTestPeer {
    static void const* prepared_script(Runtime const& runtime, String const& id)
    {
        auto found = runtime.m_prepared_scripts.find(id);
        return found == runtime.m_prepared_scripts.end() ? nullptr : found->value.ptr();
    }
    static size_t prepared_count(Runtime const& runtime) { return runtime.m_prepared_scripts.size(); }
    static size_t owner_count(Runtime const& runtime) { return runtime.m_owners.size(); }
    static size_t navigable_order_count(Runtime const& runtime) { return runtime.m_navigable_order.size(); }
    static size_t token_count(Runtime const& runtime) { return runtime.m_tokens.size(); }
    static size_t live_handle_count(Runtime const& runtime) { return runtime.m_registry.live_handle_count(); }
    static void prune(Runtime& runtime) { runtime.prune_registry_if_needed(); }
};

}

namespace {

static URL::URL url(StringView input)
{
    return URL::Parser::basic_parse(input).release_value();
}

class TestApplication final : public WebView::Application {
    WEB_VIEW_APPLICATION(TestApplication)

public:
    explicit TestApplication(Optional<ByteString> binary_path)
        : WebView::Application(move(binary_path))
    {
    }

    virtual void create_platform_options(WebView::BrowserOptions& browser_options, WebView::RequestServerOptions&, WebView::WebContentOptions& web_content_options) override
    {
        browser_options.headless_mode = WebView::HeadlessMode::Test;
        browser_options.allow_popups = WebView::AllowPopups::Yes;
        browser_options.disable_sql_database = WebView::DisableSQLDatabase::Yes;
        web_content_options.is_test_mode = WebView::IsTestMode::Yes;
    }

    virtual bool should_coordinate_browser_process() const override { return false; }

    virtual Optional<WebView::ViewImplementation&> open_blank_new_tab(Web::HTML::ActivateTab, WebView::ViewImplementation const*) const override { return {}; }
};

struct IssuedScript {
    String installation_id;
    u32 revision { 0 };
    String token;
};

static String script_source(StringView name)
{
    return MUST(String::formatted(
        "// ==UserScript==\n// @name {}\n// @namespace snapshot-issue-test\n// @version 1\n// @match https://snapshot-issue.example/*\n// @grant GM.setValue\n// ==/UserScript==\nvoid 0;\n",
        name));
}

static void install_script(WebView::Customization::Manager& manager, StringView name)
{
    auto review = MUST(manager.stage_source({}, WebView::Customization::Kind::Script, script_source(name)));
    MUST(manager.promote(review.review_key, review.added_grants, false));
}

static String issue_report(ReadonlySpan<Web::Customization::WireDocumentScriptSnapshotIssue> issues, bool discarded = false)
{
    JsonArray issue_array;
    for (auto const& issue : issues) {
        JsonObject record;
        record.set("id"sv, issue.installation_id);
        record.set("revision"sv, issue.revision);
        record.set("code"sv, issue.code);
        issue_array.must_append(move(record));
    }
    JsonObject root;
    root.set("version"sv, 1);
    root.set("discarded"sv, discarded);
    root.set("issues"sv, move(issue_array));
    return root.serialized();
}

static Vector<IssuedScript> issued_scripts(WebView::Customization::DocumentScriptSnapshotPayload const& snapshot)
{
    auto descriptors = MUST(Web::Customization::parse_wire_document_script_descriptors(snapshot.descriptors_json.bytes_as_string_view()));
    Vector<IssuedScript> result;
    for (auto const& descriptor : descriptors) {
        auto gm = MUST(JsonParser::parse(descriptor.gm.bytes_as_string_view()));
        VERIFY(gm.is_object());
        auto token = gm.as_object().get_string("token"sv);
        if (!token.has_value()) {
            // Tokenless descriptors are valid only when the token key is absent and the browser
            // approved no grants. A malformed token value on a granted descriptor still fails.
            VERIFY(!gm.as_object().has("token"sv));
            auto data = gm.as_object().get_object("data"sv);
            VERIFY(data.has_value());
            auto grants = data->get_array("grants"sv);
            VERIFY(grants.has_value());
            VERIFY(grants->is_empty());
            continue;
        }
        VERIFY(!token->is_empty());
        result.append({ descriptor.installation_id, descriptor.revision, *token });
    }
    return result;
}

static void set_value(WebView::Customization::Runtime& runtime, WebView::WebContentPage& page, IssuedScript const& script, u64 request_id, StringView serialized_value)
{
    JsonObject payload;
    payload.set("key"sv, "snapshot-issue-probe"sv);
    payload.set("value"sv, serialized_value);
    runtime.handle_gm_request(page, script.token, request_id, "setValue"_string, payload.serialized());
}

static Optional<WebView::Customization::Value> stored_value(WebView::Customization::Manager& manager, IssuedScript const& script)
{
    return MUST(manager.store().get_value(script.installation_id, "snapshot-issue-probe"sv));
}

static void report(WebView::Customization::Runtime& runtime, WebView::WebContentPage& page,
    Web::HTML::CrossProcessId navigable_id, Utf16String const& navigation_id,
    Web::HTML::CrossProcessId document_id,
    ReadonlySpan<Web::Customization::WireDocumentScriptSnapshotIssue> issues,
    bool discarded = false)
{
    auto encoded = issue_report(issues, discarded);
    runtime.report_document_script_snapshot_issues(page, navigable_id, navigation_id, document_id, encoded.bytes_as_string_view());
}

static String execution_report(u32 stage, StringView installation_id, u32 revision, StringView code)
{
    Vector<Web::Customization::DocumentScriptDiagnostic> diagnostics;
    if (!code.is_empty()) {
        diagnostics.append({
            .installation_id = MUST(String::from_utf8(installation_id)),
            .revision = revision,
            .stage = static_cast<Web::Customization::DocumentScriptRunStage>(stage),
            .code = MUST(String::from_utf8(code)),
        });
    }
    return MUST(Web::Customization::serialize_document_script_execution_diagnostics(
        static_cast<Web::Customization::DocumentScriptRunStage>(stage), diagnostics));
}

static Web::HTML::CrossProcessId changed_document_id(Web::HTML::CrossProcessId id)
{
    ++id.local_id;
    return id;
}

}

ErrorOr<int> ladybird_main(Main::Arguments arguments)
{
    auto config_directory = ByteString::formatted("{}/Ladybird-TestCustomizationSnapshotIssue-{}", Core::StandardPaths::tempfile_directory(), generate_random_uuid());
    TRY(Core::Directory::create(config_directory, Core::Directory::CreateDirectories::Yes));
    auto cleanup_config_directory = ScopeGuard([&] {
        MUST(FileSystem::remove(config_directory, FileSystem::RecursionMode::Allowed));
    });
    TRY(Core::Environment::set("XDG_CONFIG_HOME"sv, config_directory, Core::Environment::Overwrite::Yes));

#if defined(LADYBIRD_BINARY_PATH)
    auto app = TRY(TestApplication::create(arguments, LADYBIRD_BINARY_PATH));
#else
    auto app = TRY(TestApplication::create(arguments, OptionalNone {}));
#endif

    auto theme_path = LexicalPath::join(WebView::s_ladybird_resource_root, "themes"sv, "Default.ini"sv);
    auto theme = TRY(Gfx::load_system_theme(theme_path.string()));
    auto view = WebView::HeadlessWebView::create(move(theme), { 800, 600 });
    size_t load_count = 0;
    view->on_load_finish = [&](auto const&) { ++load_count; };
    Core::EventLoop::current().spin_until([&] { return load_count >= 1; });

    auto manager = TRY(view->session().ensure_customization_manager(WebView::Application::profile().paths().data));
    install_script(*manager, "<img src=x> Issue A"sv);
    install_script(*manager, "Issue B"sv);

    auto& navigable = view->traversable();
    auto& active_document = navigable.active_document();
    auto page = active_document.host();
    VERIFY(page);
    auto document_id = active_document.id();
    auto navigable_id = navigable.id();
    auto first_navigation_id = Utf16String::from_utf8("snapshot-issue-nav-a"sv);
    auto& runtime = manager->runtime(view->session());

    auto summaries = MUST(manager->list(0, 10));
    auto find_installation = [&](StringView name) -> String const& {
        auto found = summaries.find_if([&](auto const& summary) { return summary.name == name; });
        VERIFY(found != summaries.end());
        return found->id;
    };
    auto installation_a = find_installation("<img src=x> Issue A"sv);
    auto installation_b = find_installation("Issue B"sv);
    auto find_script = [](ReadonlySpan<IssuedScript> scripts, StringView name) -> IssuedScript const& {
        for (auto const& script : scripts) {
            if (script.installation_id == name)
                return script;
        }
        VERIFY_NOT_REACHED();
    };

    // Before a restriction, both installations receive independent capabilities. Once any
    // site override exists, the runtime fails closed because the navigation URL is renderer-claimed;
    // the restricted installation is omitted even on a sibling host until destination provenance is trusted.
    auto site_navigation_id = Utf16String::from_utf8("snapshot-site-nav"sv);
    auto site_url_with_port = url("https://snapshot-issue.example:8443/redirect-target"sv);
    auto site_snapshot = runtime.document_script_snapshot(*page, navigable_id, site_navigation_id, document_id, site_url_with_port);
    auto site_scripts = issued_scripts(site_snapshot);
    VERIFY(site_scripts.size() == 2);
    auto site_a = find_script(site_scripts, installation_a);
    auto site_b = find_script(site_scripts, installation_b);
    set_value(runtime, *page, site_a, 101, "\"before-site-deny-a\""sv);
    set_value(runtime, *page, site_b, 102, "\"before-site-deny-b\""sv);

    MUST(manager->set_site_disabled(installation_a, site_url_with_port, true));
    set_value(runtime, *page, site_a, 103, "\"must-not-overwrite-after-deny\""sv);
    set_value(runtime, *page, site_b, 104, "\"sibling-installation-remains-live\""sv);
    VERIFY(stored_value(*manager, site_a)->data == "\"before-site-deny-a\""sv);
    VERIFY(stored_value(*manager, site_b)->data == "\"sibling-installation-remains-live\""sv);

    auto other_port_snapshot = runtime.document_script_snapshot(*page, navigable_id, site_navigation_id, document_id, url("https://snapshot-issue.example:9443/next"sv));
    auto other_port_scripts = issued_scripts(other_port_snapshot);
    VERIFY(other_port_scripts.size() == 1);
    VERIFY(other_port_scripts[0].installation_id == installation_b);
    VERIFY(other_port_snapshot.issues.contains([&](auto const& issue) {
        return issue.installation_id == installation_a && issue.code == "destination-unverified"sv;
    }));

    auto subdomain_snapshot = runtime.document_script_snapshot(*page, navigable_id, site_navigation_id, document_id, url("https://child.snapshot-issue.example/next"sv));
    auto subdomain_scripts = issued_scripts(subdomain_snapshot);
    VERIFY(subdomain_scripts.size() == 1);
    VERIFY(subdomain_scripts[0].installation_id == installation_b);
    VERIFY(subdomain_snapshot.issues.contains([&](auto const& issue) {
        return issue.installation_id == installation_a && issue.code == "destination-unverified"sv;
    }));
    MUST(manager->set_site_disabled(installation_a, site_url_with_port, false));

    auto before_no_document_snapshot = runtime.document_script_snapshot(*page, navigable_id, site_navigation_id, document_id, site_url_with_port);
    auto before_no_document_scripts = issued_scripts(before_no_document_snapshot);
    VERIFY(before_no_document_scripts.size() == 2);
    auto const& before_no_document_b = find_script(before_no_document_scripts, installation_b);
    set_value(runtime, *page, before_no_document_b, 105, "\"before-no-document\""sv);

    auto no_document_snapshot = runtime.document_script_snapshot(*page, navigable_id, site_navigation_id, {}, {}, false);
    VERIFY(no_document_snapshot.descriptors_json.is_empty());
    VERIFY(no_document_snapshot.stored_values.is_empty());
    VERIFY(no_document_snapshot.issues.is_empty());
    set_value(runtime, *page, before_no_document_b, 106, "\"must-not-land-after-no-document\""sv);
    VERIFY(stored_value(*manager, before_no_document_b)->data == "\"before-no-document\""sv);

    auto first_snapshot = runtime.document_script_snapshot(*page, navigable_id, first_navigation_id, document_id);
    auto first_scripts = issued_scripts(first_snapshot);
    VERIFY(first_scripts.size() == 2);
    auto const& first_a = find_script(first_scripts, installation_a);
    auto const& first_b = find_script(first_scripts, installation_b);
    VERIFY(first_a.token != site_a.token);

    auto empty_execution_report = execution_report(0, {}, 0, {});
    runtime.report_document_script_execution_diagnostics(*page, navigable_id, first_navigation_id, document_id, empty_execution_report.bytes_as_string_view());
    VERIFY(runtime.document_script_execution_diagnostics().is_empty());

    auto first_execution_report = execution_report(0, first_a.installation_id, first_a.revision, "script-threw"sv);
    runtime.report_document_script_execution_diagnostics(*page, navigable_id, first_navigation_id, document_id, first_execution_report.bytes_as_string_view());
    auto execution_diagnostics = runtime.document_script_execution_diagnostics();
    VERIFY(execution_diagnostics.size() == 1);
    VERIFY(execution_diagnostics[0].installation_id == first_a.installation_id);
    VERIFY(execution_diagnostics[0].display_name == "<img src=x> Issue A"sv);
    VERIFY(execution_diagnostics[0].revision == first_a.revision);
    VERIFY(execution_diagnostics[0].stage == "start"sv);
    VERIFY(execution_diagnostics[0].code == "script-threw"sv);

    // Duplicate, stale-identity and unauthorized install reports cannot overwrite or add status.
    auto duplicate_execution_report = execution_report(0, first_a.installation_id, first_a.revision, "require-threw"sv);
    runtime.report_document_script_execution_diagnostics(*page, navigable_id, first_navigation_id, document_id, duplicate_execution_report.bytes_as_string_view());
    auto stale_execution_report = execution_report(1, first_b.installation_id, first_b.revision, "require-threw"sv);
    runtime.report_document_script_execution_diagnostics(*page, navigable_id, Utf16String::from_utf8("stale-execution-nav"sv), document_id, stale_execution_report.bytes_as_string_view());
    runtime.report_document_script_execution_diagnostics(*page, navigable_id, first_navigation_id, changed_document_id(document_id), stale_execution_report.bytes_as_string_view());
    auto unauthorized_execution_report = execution_report(1, "unknown-installation"sv, 1, "script-threw"sv);
    runtime.report_document_script_execution_diagnostics(*page, navigable_id, first_navigation_id, document_id, unauthorized_execution_report.bytes_as_string_view());
    auto stale_revision_report = execution_report(1, first_a.installation_id, first_a.revision - 1, "script-threw"sv);
    runtime.report_document_script_execution_diagnostics(*page, navigable_id, first_navigation_id, document_id, stale_revision_report.bytes_as_string_view());
    execution_diagnostics = runtime.document_script_execution_diagnostics();
    VERIFY(execution_diagnostics.size() == 1);
    VERIFY(execution_diagnostics[0].code == "script-threw"sv);

    set_value(runtime, *page, first_a, 1, "\"initial-a\""sv);
    set_value(runtime, *page, first_b, 2, "\"initial-b\""sv);
    VERIFY(stored_value(*manager, first_a)->data == "\"initial-a\""sv);
    VERIFY(stored_value(*manager, first_b)->data == "\"initial-b\""sv);

    // A wrong navigation/document tuple is accepted only as a bounded claim about its own
    // tuple; it cannot match either live token.
    Vector<Web::Customization::WireDocumentScriptSnapshotIssue> issue_a;
    issue_a.append(Web::Customization::WireDocumentScriptSnapshotIssue { .installation_id = first_a.installation_id, .revision = first_a.revision, .code = "sidecar-omission"_string });
    auto wrong_navigation_id = Utf16String::from_utf8("stale-navigation"sv);
    report(runtime, *page, navigable_id, wrong_navigation_id, document_id, issue_a);
    set_value(runtime, *page, first_a, 3, "\"wrong-navigation-preserved\""sv);
    VERIFY(stored_value(*manager, first_a)->data == "\"wrong-navigation-preserved\""sv);

    report(runtime, *page, navigable_id, first_navigation_id, changed_document_id(document_id), issue_a);
    set_value(runtime, *page, first_b, 4, "\"wrong-document-preserved\""sv);
    VERIFY(stored_value(*manager, first_b)->data == "\"wrong-document-preserved\""sv);

    // A success acknowledgement retires correlation status but leaves both issued tokens live.
    report(runtime, *page, navigable_id, first_navigation_id, document_id, ReadonlySpan<Web::Customization::WireDocumentScriptSnapshotIssue> {});
    set_value(runtime, *page, first_b, 5, "\"success-ack-kept-token\""sv);
    VERIFY(stored_value(*manager, first_b)->data == "\"success-ack-kept-token\""sv);

    // A delayed per-install omission is still safe after status retirement: it can revoke only
    // the exact browser-issued token tuple, not the sibling script's token.
    report(runtime, *page, navigable_id, first_navigation_id, document_id, issue_a);
    report(runtime, *page, navigable_id, first_navigation_id, document_id, issue_a);
    set_value(runtime, *page, first_a, 6, "\"revoked-write-must-not-land\""sv);
    VERIFY(stored_value(*manager, first_a)->data == "\"wrong-navigation-preserved\""sv);
    set_value(runtime, *page, first_b, 7, "\"sibling-token-still-live\""sv);
    VERIFY(stored_value(*manager, first_b)->data == "\"sibling-token-still-live\""sv);

    // Issue a newer token set for the same active document. Delayed stale or discarded reports
    // for the earlier navigation must not revoke tokens whose navigation identity is newer.
    auto second_navigation_id = Utf16String::from_utf8("snapshot-issue-nav-b"sv);
    auto second_snapshot = runtime.document_script_snapshot(*page, navigable_id, second_navigation_id, document_id);
    auto second_scripts = issued_scripts(second_snapshot);
    VERIFY(second_scripts.size() == 2);
    auto const& second_a = find_script(second_scripts, installation_a);
    auto const& second_b = find_script(second_scripts, installation_b);
    VERIFY(second_a.token != first_a.token);
    VERIFY(second_b.token != first_b.token);
    report(runtime, *page, navigable_id, first_navigation_id, document_id, issue_a);
    report(runtime, *page, navigable_id, first_navigation_id, document_id, ReadonlySpan<Web::Customization::WireDocumentScriptSnapshotIssue> {}, true);
    set_value(runtime, *page, second_a, 8, "\"newer-a-survives-stale-report\""sv);
    set_value(runtime, *page, second_b, 9, "\"newer-b-survives-stale-report\""sv);
    VERIFY(stored_value(*manager, second_a)->data == "\"newer-a-survives-stale-report\""sv);
    VERIFY(stored_value(*manager, second_b)->data == "\"newer-b-survives-stale-report\""sv);

    runtime.document_did_commit(navigable_id, document_id);
    VERIFY(runtime.document_script_execution_diagnostics().is_empty());

    auto failed_navigation_id = Utf16String::from_utf8("snapshot-execution-failed-nav"sv);
    auto failed_snapshot = runtime.document_script_snapshot(*page, navigable_id, failed_navigation_id, document_id);
    auto failed_scripts = issued_scripts(failed_snapshot);
    VERIFY(failed_scripts.size() == 2);
    auto failed_report = execution_report(1, failed_scripts[0].installation_id, failed_scripts[0].revision, "require-threw"sv);
    runtime.report_document_script_execution_diagnostics(*page, navigable_id, failed_navigation_id, document_id, failed_report.bytes_as_string_view());
    VERIFY(!runtime.document_script_execution_diagnostics().is_empty());
    runtime.navigation_population_failed(*page, navigable_id, failed_navigation_id);
    VERIFY(runtime.document_script_execution_diagnostics().is_empty());

    // A report routed with a normal-session host cannot populate a private session's manager.
    auto private_theme = TRY(Gfx::load_system_theme(theme_path.string()));
    auto private_view = WebView::HeadlessWebView::create(move(private_theme), { 800, 600 }, WebView::IsPrivate::Yes);
    size_t private_load_count = 0;
    private_view->on_load_finish = [&](auto const&) { ++private_load_count; };
    Core::EventLoop::current().spin_until([&] { return private_load_count >= 1; });
    private_load_count = 0;
    private_view->load(private_view->traversable().prepare_navigation(url("data:text/html,retirement"sv)), WebView::WebContentPage::UserAgent {});
    Core::EventLoop::current().spin_until([&] { return private_load_count >= 1; });
    auto private_manager = TRY(private_view->session().ensure_customization_manager(WebView::Application::profile().paths().data));
    auto& private_runtime = private_manager->runtime(private_view->session());
    auto cross_session_report = execution_report(0, first_a.installation_id, first_a.revision, "script-threw"sv);
    private_runtime.report_document_script_execution_diagnostics(*page, navigable_id, second_navigation_id, document_id, cross_session_report.bytes_as_string_view());
    VERIFY(private_runtime.document_script_execution_diagnostics().is_empty());

    // GM_setClipboard MIME tests use this headless TestApplication's in-memory SystemClipboardItem;
    // they do not touch the user's operating-system clipboard.
    auto clipboard_source = R"~~~(// ==UserScript==
// @name Clipboard format probe
// @namespace snapshot-issue-test
// @version 1
// @match https://snapshot-issue.example/*
// @grant GM.setClipboard
// ==/UserScript==
void 0;
)~~~"_string;
    auto clipboard_review = MUST(manager->stage_source({}, WebView::Customization::Kind::Script, clipboard_source));
    MUST(manager->promote(clipboard_review.review_key, clipboard_review.added_grants, false));
    auto clipboard_summaries = MUST(manager->list(0, 10));
    auto clipboard_summary = clipboard_summaries.find_if([](auto const& summary) { return summary.name == "Clipboard format probe"sv; });
    VERIFY(clipboard_summary != clipboard_summaries.end());
    auto clipboard_navigation_id = Utf16String::from_utf8("clipboard-format-navigation"sv);
    auto clipboard_snapshot = runtime.document_script_snapshot(*page, navigable_id, clipboard_navigation_id, document_id, url("https://snapshot-issue.example/clipboard"sv));
    auto clipboard_scripts = issued_scripts(clipboard_snapshot);
    auto const& clipboard_script = find_script(clipboard_scripts, clipboard_summary->id);
    auto verify_clipboard_item = [&](u64 request_id, StringView mime_type, StringView data) {
        JsonObject payload;
        payload.set("data"sv, data);
        payload.set("mimeType"sv, mime_type);
        runtime.handle_gm_request(*page, clipboard_script.token, request_id, "setClipboard"_string, payload.serialized());

        auto item = WebView::Application::the().clipboard_item();
        VERIFY(item.system_clipboard_representations.size() == 1);
        auto const& representation = item.system_clipboard_representations[0];
        VERIFY(representation.name == mime_type);
        auto const* clipboard_bytes = representation.data.get_pointer<ByteString>();
        VERIFY(clipboard_bytes);
        VERIFY(*clipboard_bytes == data);
    };
    verify_clipboard_item(1, "text/html"sv, "<b>stored HTML</b>"sv);
    verify_clipboard_item(2, "text/plain"sv, "stored plain text"sv);

    // Exercise actual Runtime owner/order bookkeeping in the existing headless session fixture.
    // Grant-none snapshots must not allocate owner metadata. A pending document token must survive
    // the next registry prune while its navigable remains in the canonical tree.
    auto retire_grant_none_source = R"~~~(// ==UserScript==
// @name Retirement grant none
// @namespace snapshot-issue-test
// @version 1
// @match https://snapshot-issue.example/*
// @grant none
// ==/UserScript==
void 0;
)~~~"_string;
    auto grant_none_review = MUST(private_manager->stage_source({}, WebView::Customization::Kind::Script, retire_grant_none_source));
    MUST(private_manager->promote(grant_none_review.review_key, grant_none_review.added_grants, false));
    auto& private_traversable = private_view->traversable();
    auto& private_document = private_traversable.active_document();
    auto private_page = private_document.host();
    VERIFY(private_page);
    auto& retirement_runtime = private_manager->runtime(private_view->session());
    VERIFY(WebView::Customization::CustomizationRuntimeTestPeer::owner_count(retirement_runtime) == 0);
    VERIFY(WebView::Customization::CustomizationRuntimeTestPeer::navigable_order_count(retirement_runtime) == 0);
    VERIFY(WebView::Customization::CustomizationRuntimeTestPeer::token_count(retirement_runtime) == 0);
    auto grant_none_navigation_id = Utf16String::from_utf8("retirement-grant-none"sv);
    auto grant_none_snapshot = retirement_runtime.document_script_snapshot(*private_page, private_traversable.id(), grant_none_navigation_id,
        private_document.id(), url("https://snapshot-issue.example/retirement"sv));
    auto grant_none_descriptors = MUST(Web::Customization::parse_wire_document_script_descriptors(grant_none_snapshot.descriptors_json.bytes_as_string_view()));
    VERIFY(grant_none_descriptors.find_if([&](auto const& descriptor) { return descriptor.installation_id == grant_none_review.installation_id; }) != grant_none_descriptors.end());
    VERIFY(WebView::Customization::CustomizationRuntimeTestPeer::owner_count(retirement_runtime) == 0);
    VERIFY(WebView::Customization::CustomizationRuntimeTestPeer::navigable_order_count(retirement_runtime) == 0);
    VERIFY(WebView::Customization::CustomizationRuntimeTestPeer::token_count(retirement_runtime) == 0);

    auto grant_review = MUST(private_manager->stage_source({}, WebView::Customization::Kind::Script, script_source("Retirement grant"sv)));
    MUST(private_manager->promote(grant_review.review_key, grant_review.added_grants, false));
    auto granted_navigation_id = Utf16String::from_utf8("retirement-granted"sv);
    auto granted_snapshot = retirement_runtime.document_script_snapshot(*private_page, private_traversable.id(), granted_navigation_id,
        private_document.id(), url("https://snapshot-issue.example/retirement"sv));
    auto granted_descriptors = MUST(Web::Customization::parse_wire_document_script_descriptors(granted_snapshot.descriptors_json.bytes_as_string_view()));
    VERIFY(granted_descriptors.find_if([&](auto const& descriptor) { return descriptor.installation_id == grant_none_review.installation_id; }) != granted_descriptors.end());
    VERIFY(granted_descriptors.find_if([&](auto const& descriptor) { return descriptor.installation_id == grant_review.installation_id; }) != granted_descriptors.end());
    VERIFY(WebView::Customization::CustomizationRuntimeTestPeer::owner_count(retirement_runtime) == 1);
    VERIFY(WebView::Customization::CustomizationRuntimeTestPeer::navigable_order_count(retirement_runtime) == 1);
    VERIFY(WebView::Customization::CustomizationRuntimeTestPeer::token_count(retirement_runtime) == 1);

    auto pending_document_id = changed_document_id(private_document.id());
    auto pending_navigation_id = Utf16String::from_utf8("retirement-pending-destination"sv);
    auto pending_snapshot = retirement_runtime.document_script_snapshot(*private_page, private_traversable.id(), pending_navigation_id,
        pending_document_id, url("https://snapshot-issue.example/pending"sv));
    auto pending_descriptors = MUST(Web::Customization::parse_wire_document_script_descriptors(pending_snapshot.descriptors_json.bytes_as_string_view()));
    VERIFY(pending_descriptors.find_if([&](auto const& descriptor) { return descriptor.installation_id == grant_none_review.installation_id; }) != pending_descriptors.end());
    VERIFY(pending_descriptors.find_if([&](auto const& descriptor) { return descriptor.installation_id == grant_review.installation_id; }) != pending_descriptors.end());
    WebView::Customization::CustomizationRuntimeTestPeer::prune(retirement_runtime);
    VERIFY(WebView::Customization::CustomizationRuntimeTestPeer::owner_count(retirement_runtime) == 1);
    VERIFY(WebView::Customization::CustomizationRuntimeTestPeer::navigable_order_count(retirement_runtime) == 1);
    VERIFY(WebView::Customization::CustomizationRuntimeTestPeer::token_count(retirement_runtime) == 1);
    VERIFY(WebView::Customization::CustomizationRuntimeTestPeer::live_handle_count(retirement_runtime) == 1);

    // The normal navigation path reuses preparation while still matching the destination and issuing new tokens.
    using CachePeer = WebView::Customization::CustomizationRuntimeTestPeer;
    auto warm_entry = CachePeer::prepared_script(retirement_runtime, grant_none_review.installation_id);
    VERIFY(warm_entry);
    auto trusted_snapshot = [&](StringView destination) {
        auto snapshot = retirement_runtime.document_script_snapshot(*private_page, private_traversable.id(),
            Utf16String::from_utf8("warm-preparation"sv), private_document.id(), url(destination), true, true);
        return MUST(Web::Customization::parse_wire_document_script_descriptors(snapshot.descriptors_json.bytes_as_string_view()));
    };
    VERIFY(trusted_snapshot("https://unmatched.example/"sv).is_empty());
    VERIFY(CachePeer::prepared_script(retirement_runtime, grant_none_review.installation_id) == warm_entry);
    VERIFY(trusted_snapshot("https://snapshot-issue.example/match"sv).size() == 2);
    auto old = MUST(private_manager->active(grant_none_review.installation_id)).release_value();
    auto replacement = MUST(private_manager->stage_source(grant_none_review.installation_id, WebView::Customization::Kind::Script,
        MUST(retire_grant_none_source.replace("snapshot-issue.example"sv, "replacement.example"sv, ReplaceMode::All)), false, 0, true, {},
        old.installation_incarnation.bytes_as_string_view(), old.mutation_generation));
    MUST(private_manager->promote(replacement.review_key, replacement.added_grants, false));
    VERIFY(trusted_snapshot("https://snapshot-issue.example/match"sv).size() == 1);
    auto changed = trusted_snapshot("https://replacement.example/match"sv);
    VERIFY(changed.size() == 1 && changed.first().installation_id == grant_none_review.installation_id);
    VERIFY(changed.first().revision != old.revision);

    for (size_t i = 0; i < 32; ++i)
        install_script(*private_manager, MUST(String::formatted("Cache capacity {}", i)));
    VERIFY(trusted_snapshot("https://snapshot-issue.example/match"sv).size() == 33);
    VERIFY(CachePeer::prepared_count(retirement_runtime) == 32);

    private_page->client().did_lose_process(true);
    VERIFY(WebView::Customization::CustomizationRuntimeTestPeer::owner_count(retirement_runtime) == 0);
    VERIFY(WebView::Customization::CustomizationRuntimeTestPeer::navigable_order_count(retirement_runtime) == 0);
    VERIFY(WebView::Customization::CustomizationRuntimeTestPeer::token_count(retirement_runtime) == 0);
    VERIFY(WebView::Customization::CustomizationRuntimeTestPeer::live_handle_count(retirement_runtime) == 0);

    return 0;
}
