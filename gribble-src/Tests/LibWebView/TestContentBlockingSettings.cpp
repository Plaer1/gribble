/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Array.h>
#include <AK/LexicalPath.h>
#include <AK/NumericLimits.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/StringBuilder.h>
#include <LibCore/Directory.h>
#include <LibCore/ResourceImplementationFile.h>
#include <LibCore/StandardPaths.h>
#include <LibCore/System.h>
#include <LibFileSystem/FileSystem.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/ContentBlockingCatalog.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/ContentBlockingListDiagnostics.h>
#include <LibWebView/Settings.h>
#include <LibWebView/WebContentClient.h>
#include <LibWebCommon/Loader/ContentBlocking.h>
#include <LibWebCommon/Loader/ContentBlockingSourceBundle.h>

TEST_CASE(content_blocker_source_bundle_codec_is_explicit_bounded_and_exact)
{
    using namespace Web::ContentBlocking;

    auto empty = SourceBundleWriter::create(ReadonlySpan<SourceDescriptor> {});
    VERIFY(!empty.is_error());
    auto empty_buffer = empty.release_value().finish();
    VERIFY(!empty_buffer.is_error());
    EXPECT_EQ(empty_buffer.value().size(), 0u);
    auto empty_sources = decode_source_bundle({});
    VERIFY(!empty_sources.is_error());
    EXPECT(empty_sources.value().is_empty());

    Array<SourceDescriptor, 2> descriptors;
    descriptors[0].id[0] = 1;
    descriptors[0].kind = SourceKind::CatalogList;
    descriptors[0].trust_tier = TrustTier::Ordinary;
    descriptors[0].rule_bytes = 14;
    descriptors[1].id[0] = 2;
    descriptors[1].kind = SourceKind::CustomRules;
    descriptors[1].trust_tier = TrustTier::Ordinary;
    descriptors[1].rule_bytes = 16;
    auto writer_result = SourceBundleWriter::create(descriptors);
    VERIFY(!writer_result.is_error());
    auto writer = writer_result.release_value();
    auto first = writer.writable_rules(0);
    auto second = writer.writable_rules(1);
    "||ads.example^"sv.bytes().copy_to(first);
    "@@||ads.example^"sv.bytes().copy_to(second);
    VERIFY(!writer.mark_source_written(0).is_error());
    auto unfinished = writer.finish();
    EXPECT(unfinished.is_error());
    VERIFY(!writer.mark_source_written(1).is_error());
    auto bundle_result = writer.finish();
    VERIFY(!bundle_result.is_error());
    auto bundle = bundle_result.release_value();
    auto decoded = decode_source_bundle(bundle.bytes());
    VERIFY(!decoded.is_error());
    VERIFY(decoded.value().size() == 2u);
    EXPECT(decoded.value()[0].descriptor.id == descriptors[0].id);
    EXPECT_EQ(decoded.value()[0].descriptor.kind, SourceKind::CatalogList);
    EXPECT_EQ(decoded.value()[0].descriptor.trust_tier, TrustTier::Ordinary);
    EXPECT_EQ(StringView { decoded.value()[0].rules }, "||ads.example^"sv);
    EXPECT_EQ(StringView { decoded.value()[1].rules }, "@@||ads.example^"sv);

    auto duplicate = descriptors;
    duplicate[1].id = duplicate[0].id;
    EXPECT(SourceBundleWriter::create(duplicate).is_error());

    Vector<SourceDescriptor> at_limit;
    at_limit.resize(maximum_source_count);
    for (size_t index = 0; index < at_limit.size(); ++index) {
        auto source_number = index + 1;
        for (size_t byte = 0; byte < sizeof(index); ++byte)
            at_limit[index].id[at_limit[index].id.size() - byte - 1] = static_cast<u8>(source_number >> (byte * 8));
        at_limit[index].kind = SourceKind::CustomRules;
        at_limit[index].rule_bytes = 0;
    }
    auto maximum_bundle = SourceBundleWriter::create(at_limit);
    VERIFY(!maximum_bundle.is_error());
    Vector<SourceDescriptor> over_limit;
    over_limit.resize(maximum_source_count + 1);
    EXPECT(SourceBundleWriter::create(over_limit).is_error());

    auto malformed = Core::AnonymousBuffer::create_with_size(bundle.size() + 1);
    VERIFY(!malformed.is_error());
    auto malformed_bytes = Bytes { malformed.value().data<u8>(), malformed.value().size() };
    bundle.bytes().copy_to(malformed_bytes);
    malformed_bytes[malformed_bytes.size() - 1] = 0;
    EXPECT(decode_source_bundle(malformed_bytes).is_error());
}

TEST_CASE(content_blocker_snapshot_tracker_correlates_revisions_and_bounds_retries)
{
    WebView::ContentBlockerSnapshotTracker tracker;
    auto first = tracker.begin(4, false, true);
    VERIFY(first.has_value());
    EXPECT_EQ(first->request_id, 1u);
    EXPECT(!tracker.begin(5, true, true).has_value());

    auto superseded = tracker.acknowledge(first->request_id, first->policy_revision, true, 4, false, false, 12);
    EXPECT_EQ(superseded, WebView::ContentBlockerSnapshotTracker::Acknowledgement::Superseded);
    auto latest = tracker.begin(5, true, false);
    VERIFY(latest.has_value());
    EXPECT_EQ(latest->request_id, 2u);
    EXPECT_EQ(tracker.acknowledge(first->request_id, first->policy_revision, true, 4, false, false, 12), WebView::ContentBlockerSnapshotTracker::Acknowledgement::Stale);
    EXPECT_EQ(tracker.acknowledge(latest->request_id, latest->policy_revision, true, 5, true, false, 13), WebView::ContentBlockerSnapshotTracker::Acknowledgement::Applied);
    EXPECT_EQ(tracker.applied_engine_generation(), 13u);

    auto rejected = tracker.begin(6, true, true);
    VERIFY(rejected.has_value());
    EXPECT_EQ(tracker.acknowledge(rejected->request_id, rejected->policy_revision, false, 5, true, true, 13), WebView::ContentBlockerSnapshotTracker::Acknowledgement::Failed);
    EXPECT(tracker.reserve_retry());
    EXPECT(tracker.reserve_retry());
    EXPECT(tracker.reserve_retry());
    EXPECT(!tracker.reserve_retry());

    auto timeout = tracker.begin(6, true, true);
    VERIFY(timeout.has_value());
    EXPECT(tracker.expire(timeout->request_id));
    auto replacement = tracker.begin(7, false, true);
    VERIFY(replacement.has_value());
    EXPECT_EQ(tracker.acknowledge(timeout->request_id, timeout->policy_revision, true, 6, true, true, 14), WebView::ContentBlockerSnapshotTracker::Acknowledgement::Stale);
    EXPECT(tracker.has_pending_request());
    EXPECT(tracker.expire(replacement->request_id));
}

TEST_CASE(content_blocker_snapshot_tracker_correlates_social_embed_tags)
{
    WebView::ContentBlockerSnapshotTracker tracker;
    constexpr u8 facebook = static_cast<u8>(WebView::ContentBlockerSocialEmbedTag::Facebook);
    auto pending = tracker.begin(2, false, facebook, true);
    VERIFY(pending.has_value());

    // A success acknowledgement for the right revision but wrong tag set is not current.
    EXPECT_EQ(tracker.acknowledge(pending->request_id, 2, true, 2, false, false, 3, 0), WebView::ContentBlockerSnapshotAcknowledgement::Failed);
    EXPECT_EQ(tracker.sync_state(2, false, facebook), WebView::ContentBlockerSnapshotSyncState::Updating);

    auto retry = tracker.begin(2, false, facebook, true);
    VERIFY(retry.has_value());
    EXPECT_EQ(tracker.acknowledge(retry->request_id, 2, true, 2, false, false, 4, facebook), WebView::ContentBlockerSnapshotAcknowledgement::Applied);
    EXPECT_EQ(tracker.sync_state(2, false, facebook), WebView::ContentBlockerSnapshotSyncState::Current);
}

TEST_CASE(content_blocker_snapshot_sync_state_is_per_client_and_degraded_only_after_retry_exhaustion)
{
    WebView::ContentBlockerSnapshotTracker regular_session_client;
    WebView::ContentBlockerSnapshotTracker private_session_client;
    EXPECT_EQ(regular_session_client.sync_state(3, true), WebView::ContentBlockerSnapshotSyncState::Updating);

    auto first = regular_session_client.begin(3, true, true);
    VERIFY(first.has_value());
    EXPECT_EQ(regular_session_client.sync_state(3, true), WebView::ContentBlockerSnapshotSyncState::Updating);
    EXPECT_EQ(regular_session_client.acknowledge(first->request_id, first->policy_revision, false, 2, false, false, 9), WebView::ContentBlockerSnapshotAcknowledgement::Failed);
    EXPECT_EQ(regular_session_client.sync_state(3, true), WebView::ContentBlockerSnapshotSyncState::Updating);
    EXPECT_EQ(regular_session_client.procedural_cosmetic_status(3), WebView::ContentBlockerProceduralCosmeticStatus::Updating);
    EXPECT(regular_session_client.reserve_retry());
    EXPECT(regular_session_client.reserve_retry());
    EXPECT(regular_session_client.reserve_retry());
    EXPECT(!regular_session_client.reserve_retry());
    EXPECT_EQ(regular_session_client.sync_state(3, true), WebView::ContentBlockerSnapshotSyncState::Degraded);
    EXPECT_EQ(regular_session_client.procedural_cosmetic_status(3), WebView::ContentBlockerProceduralCosmeticStatus::Unknown);

    auto private_snapshot = private_session_client.begin(3, true, true);
    VERIFY(private_snapshot.has_value());
    EXPECT_EQ(private_session_client.acknowledge(private_snapshot->request_id, private_snapshot->policy_revision, true, 3, true, false, 4), WebView::ContentBlockerSnapshotAcknowledgement::Applied);
    EXPECT_EQ(private_session_client.sync_state(3, true), WebView::ContentBlockerSnapshotSyncState::Current);
    EXPECT_EQ(private_session_client.procedural_cosmetic_status(3), WebView::ContentBlockerProceduralCosmeticStatus::Available);
    EXPECT_EQ(regular_session_client.sync_state(3, true), WebView::ContentBlockerSnapshotSyncState::Degraded);

    auto updated = regular_session_client.begin(4, true, true);
    VERIFY(updated.has_value());
    EXPECT_EQ(regular_session_client.sync_state(4, true), WebView::ContentBlockerSnapshotSyncState::Updating);
    EXPECT_EQ(regular_session_client.acknowledge(updated->request_id, updated->policy_revision, true, 4, true, true, 10), WebView::ContentBlockerSnapshotAcknowledgement::Applied);
    EXPECT_EQ(regular_session_client.sync_state(4, true), WebView::ContentBlockerSnapshotSyncState::Current);
    EXPECT_EQ(regular_session_client.procedural_cosmetic_status(4), WebView::ContentBlockerProceduralCosmeticStatus::Unavailable);
    EXPECT_EQ(private_session_client.procedural_cosmetic_status(3), WebView::ContentBlockerProceduralCosmeticStatus::Available);
}

TEST_CASE(procedural_cosmetic_status_requires_an_accepted_current_revision)
{
    WebView::ContentBlockerSnapshotTracker tracker;
    EXPECT_EQ(tracker.procedural_cosmetic_status(10), WebView::ContentBlockerProceduralCosmeticStatus::Unknown);

    auto incomplete = tracker.begin(10, false, true);
    VERIFY(incomplete.has_value());
    EXPECT_EQ(tracker.procedural_cosmetic_status(10), WebView::ContentBlockerProceduralCosmeticStatus::Updating);
    EXPECT_EQ(tracker.acknowledge(incomplete->request_id, 10, true, 10, false, true, 20), WebView::ContentBlockerSnapshotAcknowledgement::Applied);
    EXPECT_EQ(tracker.procedural_cosmetic_status(10), WebView::ContentBlockerProceduralCosmeticStatus::Unavailable);

    auto rejected = tracker.begin(11, false, true);
    VERIFY(rejected.has_value());
    EXPECT_EQ(tracker.acknowledge(rejected->request_id, 11, false, 10, false, false, 20), WebView::ContentBlockerSnapshotAcknowledgement::Failed);
    EXPECT_EQ(tracker.procedural_cosmetic_status(11), WebView::ContentBlockerProceduralCosmeticStatus::Updating);
    EXPECT_EQ(tracker.procedural_cosmetic_status(10), WebView::ContentBlockerProceduralCosmeticStatus::Unavailable);

    auto current = tracker.begin(11, false, true);
    VERIFY(current.has_value());
    EXPECT_EQ(tracker.acknowledge(rejected->request_id, 11, true, 11, false, false, 21), WebView::ContentBlockerSnapshotAcknowledgement::Stale);
    EXPECT_EQ(tracker.procedural_cosmetic_status(11), WebView::ContentBlockerProceduralCosmeticStatus::Updating);
    EXPECT_EQ(tracker.acknowledge(current->request_id, 11, true, 11, false, false, 21), WebView::ContentBlockerSnapshotAcknowledgement::Applied);
    EXPECT_EQ(tracker.procedural_cosmetic_status(11), WebView::ContentBlockerProceduralCosmeticStatus::Available);
}

TEST_CASE(local_content_blocker_import_preflight_uses_combined_snapshot_boundaries)
{
    constexpr auto limit = WebView::maximum_combined_content_blocker_list_size;
    EXPECT(WebView::combined_content_blocker_list_size_with_import_is_within_limit(ReadonlySpan<size_t> {}, 0, 1));
    EXPECT(WebView::combined_content_blocker_list_size_with_import_is_within_limit(ReadonlySpan<size_t> {}, 2, 1));

    // Existing path + imported path + custom rules each contribute the same
    // newline accounting as Application::load_content_blocker_lists().
    Array<size_t, 1> exact_fit { limit - 4 };
    ReadonlySpan<size_t> exact_fit_span { exact_fit };
    EXPECT(WebView::combined_content_blocker_list_size_with_import_is_within_limit(exact_fit_span, 0, 1));
    Array<size_t, 1> one_byte_over { limit - 3 };
    ReadonlySpan<size_t> one_byte_over_span { one_byte_over };
    EXPECT(!WebView::combined_content_blocker_list_size_with_import_is_within_limit(one_byte_over_span, 0, 1));

    Array<size_t, 2> overflow { NumericLimits<size_t>::max(), 1 };
    ReadonlySpan<size_t> overflow_span { overflow };
    EXPECT(!WebView::combined_content_blocker_list_size_with_import_is_within_limit(overflow_span, 0, 1));
}

static ByteString settings_path()
{
    return LexicalPath::join(Core::StandardPaths::tempfile_directory(), ByteString::formatted("test-content-blocking-settings-{}.json", Core::System::getpid())).string();
}

TEST_CASE(checked_local_content_blocker_list_add_persists_and_reopens)
{
#if defined(AK_OS_WINDOWS)
    return;
#else
    if (FileSystem::exists(settings_path()))
        MUST(FileSystem::remove(settings_path(), FileSystem::RecursionMode::Disallowed));
    auto settings = WebView::Settings::create(settings_path());
    auto identifier = settings.generate_content_blocker_list_identifier();
    StringBuilder overlong_name;
    for (size_t i = 0; i <= WebView::maximum_content_blocker_list_name_size; ++i)
        overlong_name.append('n');
    auto rejected_identifier = settings.generate_content_blocker_list_identifier();
    EXPECT(settings.add_content_blocker_list_checked(rejected_identifier, MUST(overlong_name.to_string())).is_error());
    EXPECT(!settings.content_blocker_list(rejected_identifier).has_value());
    MUST(settings.add_content_blocker_list_checked(identifier, "Imported rules"_string));
    EXPECT(settings.content_blocker_list(identifier).has_value());

    auto reopened = WebView::Settings::create(settings_path());
    auto persisted = reopened.content_blocker_list(identifier);
    VERIFY(persisted.has_value());
    EXPECT_EQ(persisted->name, "Imported rules"sv);
    EXPECT(!persisted->built_in);
    MUST(FileSystem::remove(settings_path(), FileSystem::RecursionMode::Disallowed));
#endif
}

TEST_CASE(checked_local_content_blocker_list_add_rolls_back_on_settings_write_failure)
{
    auto parent_path = LexicalPath::join(Core::StandardPaths::tempfile_directory(), ByteString::formatted("test-content-blocking-settings-parent-{}", Core::System::getpid())).string();
    if (FileSystem::exists(parent_path))
        MUST(FileSystem::remove(parent_path, FileSystem::RecursionMode::Disallowed));
    auto parent_file = MUST(Core::File::open(parent_path, Core::File::OpenMode::Write));
    MUST(parent_file->write_until_depleted("not a directory"sv.bytes()));
    parent_file->close();

    auto settings_file_path = LexicalPath::join(parent_path, "settings.json"sv).string();
    auto settings = WebView::Settings::create(settings_file_path);
    auto identifier = settings.generate_content_blocker_list_identifier();
    EXPECT(settings.add_content_blocker_list_checked(identifier, "Must roll back"_string).is_error());
    EXPECT(!settings.content_blocker_list(identifier).has_value());
    MUST(FileSystem::remove(parent_path, FileSystem::RecursionMode::Disallowed));
}

TEST_CASE(content_blocker_modifier_diagnostics_recognize_supported_tokens_without_validating_lines)
{
    auto diagnostics = WebView::analyze_content_blocking_list_options(
        "! @@||comment.example^$elemhide\n[Adblock Plus 2.0]\n@@||supported.example^$generichide\nnot a filter$elemhide\n@@||mixed.example^$generichide,shide\n||negative.example^$~ehide\n@@||ordinary.example^$my-generichide\nexample.com##[data-test$=elemhide]\n"sv.bytes());

    EXPECT(diagnostics.analysis_complete);
    EXPECT_EQ(diagnostics.hide_exception_modifier_lines, 4u);

    StringBuilder long_line;
    for (size_t i = 0; i < 16 * 1024 + 1; ++i)
        long_line.append('x');
    long_line.append("\n@@||not-scanned.example^$elemhide"sv);
    auto bounded = WebView::analyze_content_blocking_list_options(long_line.string_view().bytes());
    EXPECT(!bounded.analysis_complete);
    EXPECT_EQ(bounded.hide_exception_modifier_lines, 0u);
}

TEST_CASE(content_blocker_compatibility_diagnostics_report_only_recognized_unsupported_pattern_sightings)
{
    auto diagnostics = WebView::analyze_content_blocking_list_options(
        "! example.test##^comment\n"
        "example.test##^script\n"
        "example.test##.ad:has(:xpath(//div))\n"
        "example.test##.ad:has-text(/track.*/)\n"
        "example.test##+js(trusted-set-constant, foo, true)\n"
        "||ordinary.example^$script\n"
        "ordinary.example##[data-test$=xpath]\n"sv.bytes());

    EXPECT(diagnostics.analysis_complete);
    EXPECT_EQ(diagnostics.unsupported_pattern_lines, 4u);
    EXPECT_EQ(diagnostics.unsupported_html_filter_lines, 1u);
    EXPECT_EQ(diagnostics.unsupported_xpath_lines, 1u);
    EXPECT_EQ(diagnostics.unsupported_slash_procedural_lines, 1u);
    EXPECT_EQ(diagnostics.unsupported_trusted_scriptlet_lines, 1u);
    // The supported exception tokens are counted separately and must not be described as unsupported.
    EXPECT_EQ(diagnostics.hide_exception_modifier_lines, 0u);

    auto mixed = WebView::analyze_content_blocking_list_options(
        "@@||supported.example^$generichide\n"
        "bad text $not-a-filter\n"
        "! example.test##^comment\n"sv.bytes());
    EXPECT_EQ(mixed.unsupported_pattern_lines, 0u);
}

TEST_CASE(content_blocker_replace_diagnostics_report_option_token_sightings_only)
{
    auto diagnostics = WebView::analyze_content_blocking_list_options(
        "||one.example^$replace=/foo/bar/\n"
        "||two.example^$script,replace=/a/b/\n"
        "@@||three.example^$~replace=/x/y/\n"
        "||replacement.example^$replace=/^key=(.*)$/key=$1/\n"
        "/foo$/$replace=/x/y/\n"
        "/foo\\/bar$/$replace=/x/y/\n"
        "||escaped-dollar.example^\\$replace=/not-an-option/\n"
        "||escaped.example^$other=foo\\,replace=/not-an-option/\n"
        "||negative.example^$notreplace=/not-an-option/\n"
        "||bare.example^$replace\n"
        "example.test##.ad[data-value$=replace=/cosmetic-text/]\n"sv.bytes());

    EXPECT(diagnostics.analysis_complete);
    EXPECT_EQ(diagnostics.unsupported_pattern_lines, 5u);
    EXPECT_EQ(diagnostics.replace_modifier_sighting_lines, 5u);
}

TEST_CASE(content_blocker_remove_node_text_diagnostics_report_token_sightings_only)
{
    auto diagnostics = WebView::analyze_content_blocking_list_options(
        "example.com##+js(remove-node-text, script, document.write)\n"
        "example.com##+js(rmnt.js, script, /document\\.write/)\n"
        "example.com##+js(other-scriptlet, script, remove-node-text)\n"
        "bad text +js(remove-node-text, script, document.write)\n"
        "! example.com##+js(rmnt.js, script, ignored)\n"sv.bytes());

    EXPECT(diagnostics.analysis_complete);
    // The scanner reports line sightings only, including malformed lines; it does not claim
    // these entries were accepted by the filter parser or applied at runtime.
    EXPECT_EQ(diagnostics.remove_node_text_scriptlet_lines, 3u);
}

TEST_CASE(packaged_catalogs_reach_settings_without_duplicate_easylist_or_lost_choices)
{
    Core::ResourceImplementation::install(make<Core::ResourceImplementationFile>(MUST(String::from_utf8(TEST_RESOURCE_ROOT ""sv))));
    if (FileSystem::exists(settings_path()))
        MUST(FileSystem::remove(settings_path(), FileSystem::RecursionMode::Disallowed));

    String added_identifier;
    size_t initial_size = 0;
    Vector<String> default_subscription_ids;
    String turtlecute_identifier;
    {
        auto settings = WebView::Settings::create(settings_path());
        EXPECT(settings.content_blocker_enabled());
        EXPECT(settings.filter_list_updates_enabled());
        EXPECT(settings.automatic_filter_list_updates_allowed());
        EXPECT(settings.content_blocker_lists().size() > 70u);
        initial_size = settings.content_blocker_lists().size();
        auto easylist = settings.content_blocker_list("easyList"sv);
        VERIFY(easylist.has_value());
        EXPECT(easylist->catalog_sources.contains_slow("Ladybird"_string));
        EXPECT(easylist->catalog_sources.contains_slow("Brave"_string));
        EXPECT(easylist->catalog_sources.contains_slow("uBlock Origin"_string));
        EXPECT(easylist->enabled);
        EXPECT(!easylist->mirrors.is_empty());
        auto easyprivacy = settings.content_blocker_list("easyPrivacy"sv);
        VERIFY(easyprivacy.has_value());
        // Keep the legacy ID row for compatibility; the selected packaged subscription
        // is identified by its catalog title because it uses a different ID/URL.

        HashTable<String> selected_subscription_titles;
        size_t enabled_easyprivacy_builtin_count = 0;
        for (auto const& list : settings.content_blocker_lists()) {
            if (!list.built_in || !list.enabled)
                continue;
            if (list.name == "EasyPrivacy"sv)
                ++enabled_easyprivacy_builtin_count;
            selected_subscription_titles.set(list.name);
            default_subscription_ids.append(list.identifier);
        }
        EXPECT_EQ(enabled_easyprivacy_builtin_count, 1u);
        // Every referenced source's shipped defaults start enabled, so the exact set is
        // whatever the catalogs mark as default. Assert the known core lists are among them.
        Vector<String> expected_subscription_titles {
            "EasyList"_string,
            "EasyPrivacy"_string,
            "uBlock filters – Ads"_string,
            "uBlock filters – Badware risks"_string,
            "uBlock filters – Privacy"_string,
            "uBlock filters – Unbreak"_string,
            "uBlock filters – Quick fixes"_string,
        };
        EXPECT(selected_subscription_titles.size() >= expected_subscription_titles.size());
        for (auto const& title : expected_subscription_titles)
            EXPECT(selected_subscription_titles.contains(title));

        size_t easylist_count = 0;
        for (auto const& list : settings.content_blocker_lists()) {
            if (list.url == easylist->url || list.mirrors.contains_slow(*easylist->url))
                ++easylist_count;
            if (added_identifier.is_empty() && list.identifier.bytes_as_string_view().starts_with("catalog-"sv))
                added_identifier = list.identifier;
        }
        EXPECT_EQ(easylist_count, 1u);
        EXPECT(!added_identifier.is_empty());
        auto turtlecute = settings.content_blocker_list("turtleCuteHostList"sv);
        VERIFY(turtlecute.has_value() && turtlecute->url.has_value());
        turtlecute_identifier = turtlecute->identifier;
        EXPECT_EQ(turtlecute->url->serialize(), "https://adblock.turtlecute.org/d3host.adblock"sv);
        EXPECT(turtlecute->catalog_sources.contains_slow("TurtleCute"_string));
        EXPECT(turtlecute->enabled);
        settings.set_content_blocker_enabled(false);
        settings.set_filter_list_updates_enabled(false);
        for (auto const& identifier : default_subscription_ids)
            settings.set_content_blocker_list_enabled(identifier, false);
        settings.set_content_blocker_list_enabled(added_identifier, true);
        // An explicit opt-in for TurtleCute must survive the blanket opt-out above.
        settings.set_content_blocker_list_enabled(turtlecute->identifier, true);
    }
    {
        auto reloaded = WebView::Settings::create(settings_path());
        EXPECT_EQ(reloaded.content_blocker_lists().size(), initial_size);
        EXPECT(!reloaded.content_blocker_enabled());
        EXPECT(!reloaded.filter_list_updates_enabled());
        EXPECT(!reloaded.automatic_filter_list_updates_allowed());
        EXPECT(!reloaded.content_blocker_list("easyList"sv)->enabled);
        EXPECT(!reloaded.content_blocker_list("easyPrivacy"sv)->enabled);
        for (auto const& identifier : default_subscription_ids) {
            // TurtleCute is enabled by default and re-opted-in below, so it is exempt from this sweep.
            if (identifier == turtlecute_identifier)
                continue;
            EXPECT(!reloaded.content_blocker_list(identifier)->enabled);
        }
        EXPECT(reloaded.content_blocker_list(added_identifier)->enabled);
        EXPECT(reloaded.content_blocker_list("turtleCuteHostList"sv)->enabled);
        auto custom_id = reloaded.add_content_blocker_list("Personal list"_string, URL::Parser::basic_parse("https://custom.example/rules.txt"sv));
        EXPECT(reloaded.content_blocker_list(custom_id).has_value());
        EXPECT(!reloaded.content_blocker_list(custom_id)->built_in);
    }
    MUST(FileSystem::remove(settings_path(), FileSystem::RecursionMode::Disallowed));
}

TEST_CASE(dynamic_content_blocking_rules_validate_atomically_and_persist)
{
    auto path = settings_path();
    if (FileSystem::exists(path))
        MUST(FileSystem::remove(path, FileSystem::RecursionMode::Disallowed));

    auto settings = WebView::Settings::create(path);
    EXPECT(settings.dynamic_content_blocking_rules().is_empty());
    auto valid_rules = "example.com * image allow\n"_string;
    MUST(settings.set_dynamic_content_blocking_rules(valid_rules));
    EXPECT_EQ(settings.dynamic_content_blocking_rules(), valid_rules);

    auto rejected = settings.set_dynamic_content_blocking_rules("bad*hostname * image block\n"_string);
    EXPECT(rejected.is_error());
    EXPECT_EQ(settings.dynamic_content_blocking_rules(), valid_rules);

    StringBuilder oversized_rules;
    oversized_rules.append_repeated(' ', 1024 * 1024 + 1);
    EXPECT(settings.set_dynamic_content_blocking_rules(MUST(oversized_rules.to_string())).is_error());
    EXPECT_EQ(settings.dynamic_content_blocking_rules(), valid_rules);

    auto reloaded = WebView::Settings::create(path);
    EXPECT_EQ(reloaded.dynamic_content_blocking_rules(), valid_rules);
    MUST(FileSystem::remove(path, FileSystem::RecursionMode::Disallowed));
}

TEST_CASE(reviewed_social_embed_tags_are_opt_in_and_persist_as_exact_allowlist)
{
    auto path = settings_path();
    if (FileSystem::exists(path))
        MUST(FileSystem::remove(path, FileSystem::RecursionMode::Disallowed));

    constexpr u8 facebook = static_cast<u8>(WebView::ContentBlockerSocialEmbedTag::Facebook);
    constexpr u8 twitter = static_cast<u8>(WebView::ContentBlockerSocialEmbedTag::Twitter);
    {
        auto settings = WebView::Settings::create(path);
        EXPECT_EQ(settings.content_blocker_social_embed_tag_mask(), 0);
        settings.set_content_blocker_social_embed_tag_enabled(WebView::ContentBlockerSocialEmbedTag::Facebook, true);
        settings.set_content_blocker_social_embed_tag_enabled(WebView::ContentBlockerSocialEmbedTag::Twitter, true);
        EXPECT_EQ(settings.content_blocker_social_embed_tag_mask(), static_cast<u8>(facebook | twitter));
    }
    {
        auto settings = WebView::Settings::create(path);
        EXPECT_EQ(settings.content_blocker_social_embed_tag_mask(), static_cast<u8>(facebook | twitter));
        settings.set_content_blocker_social_embed_tag_enabled(WebView::ContentBlockerSocialEmbedTag::Facebook, false);
        EXPECT_EQ(settings.content_blocker_social_embed_tag_mask(), twitter);
    }
    auto reloaded = WebView::Settings::create(path);
    EXPECT_EQ(reloaded.content_blocker_social_embed_tag_mask(), twitter);
    MUST(FileSystem::remove(path, FileSystem::RecursionMode::Disallowed));
}

TEST_CASE(dynamic_content_blocking_rules_keep_memory_when_persistence_fails)
{
    auto path = settings_path();
    if (FileSystem::exists(path))
        MUST(FileSystem::remove(path, FileSystem::RecursionMode::Allowed));

    auto settings = WebView::Settings::create(path);
    auto valid_rules = "example.com * image allow\n"_string;
    MUST(settings.set_dynamic_content_blocking_rules(valid_rules));

    MUST(FileSystem::remove(path, FileSystem::RecursionMode::Disallowed));
    {
        auto path_is_directory = MUST(Core::Directory::create(path, Core::Directory::CreateDirectories::Yes));
        EXPECT(path_is_directory.fd() >= 0);
        auto failed_write = settings.set_dynamic_content_blocking_rules("example.com * image block\n"_string);
        EXPECT(failed_write.is_error());
        EXPECT_EQ(settings.dynamic_content_blocking_rules(), valid_rules);
    }
    MUST(FileSystem::remove(path, FileSystem::RecursionMode::Allowed));
}

TEST_CASE(remerging_catalog_metadata_preserves_existing_identifier_and_enabled_state)
{
    auto settings = WebView::Settings::create(settings_path());
    auto catalog = MUST(WebView::ContentBlockingCatalog::from_upstream_json("[]"sv, R"({"easylist":{
        "content":"filters", "title":"Alternate title",
        "contentURL":["https://easylist.to/easylist/easylist.txt", "https://new-mirror.example/easylist.txt"]
    }})"sv));
    settings.set_content_blocker_list_enabled("easyList"sv, true);
    auto size_before = settings.content_blocker_lists().size();
    settings.merge_content_blocking_catalog(catalog);
    settings.merge_content_blocking_catalog(catalog);
    EXPECT_EQ(settings.content_blocker_lists().size(), size_before);
    EXPECT(settings.content_blocker_list("easyList"sv)->enabled);
    EXPECT_EQ(settings.content_blocker_list("easyList"sv)->name, "EasyList"sv);
    if (FileSystem::exists(settings_path()))
        MUST(FileSystem::remove(settings_path(), FileSystem::RecursionMode::Disallowed));
}

TEST_CASE(customization_site_gates_are_separate_and_persisted)
{
    auto path = settings_path();
    if (FileSystem::exists(path))
        MUST(FileSystem::remove(path, FileSystem::RecursionMode::Disallowed));
    auto parsed_url = URL::Parser::basic_parse("https://Example.com/path"sv);
    VERIFY(parsed_url.has_value());
    auto url = parsed_url.release_value();
    {
        auto settings = WebView::Settings::create(path);
        auto tabs = settings.tab_settings();
        tabs.inline_address_editing = true;
        settings.set_tab_settings(move(tabs));
        MUST(settings.set_customization_site_enabled_for_site(WebView::IsPrivate::No, WebView::CustomizationSiteKind::Userscripts, url, false));
        auto matching_host = Web::content_blocking_site(url);
        VERIFY(matching_host.has_value());
        EXPECT(!settings.customization_site_enabled_for_host(WebView::CustomizationSiteKind::Userscripts, *matching_host));
        EXPECT(settings.customization_site_enabled_for_host(WebView::CustomizationSiteKind::UserStyles, *matching_host));
        EXPECT(settings.customization_site_enabled_for_host(WebView::CustomizationSiteKind::Userscripts, "unrelated.example"sv));
        MUST(settings.set_customization_site_enabled_for_site(WebView::IsPrivate::No, WebView::CustomizationSiteKind::UserStyles, url, false));
        EXPECT(settings.set_customization_site_enabled_for_site(WebView::IsPrivate::Yes, WebView::CustomizationSiteKind::Userscripts, url, true).is_error());
        EXPECT(!settings.customization_site_enabled_for_host(WebView::CustomizationSiteKind::Userscripts, "example.com"sv));
    }
    auto reopened = WebView::Settings::create(path);
    EXPECT(reopened.tab_settings().inline_address_editing);
    EXPECT(!reopened.customization_site_enabled_for_host(WebView::CustomizationSiteKind::Userscripts, "example.com"sv));
    EXPECT(!reopened.customization_site_enabled_for_host(WebView::CustomizationSiteKind::UserStyles, "example.com"sv));
    EXPECT(reopened.customization_site_enabled_for_host(WebView::CustomizationSiteKind::Userscripts, "other.example"sv));
    MUST(FileSystem::remove(path, FileSystem::RecursionMode::Disallowed));
}

TEST_CASE(customization_site_gate_write_failure_does_not_publish_memory_state)
{
    auto parent_path = LexicalPath::join(Core::StandardPaths::tempfile_directory(), ByteString::formatted("test-customization-settings-parent-{}", Core::System::getpid())).string();
    if (FileSystem::exists(parent_path))
        MUST(FileSystem::remove(parent_path, FileSystem::RecursionMode::Disallowed));
    auto parent_file = MUST(Core::File::open(parent_path, Core::File::OpenMode::Write));
    MUST(parent_file->write_until_depleted("not a directory"sv.bytes()));
    parent_file->close();

    auto path = LexicalPath::join(parent_path, "settings.json"sv).string();
    auto settings = WebView::Settings::create(path);
    struct Observer final : WebView::SettingsObserver {
        explicit Observer(WebView::Settings& settings)
            : WebView::SettingsObserver(settings)
        {
        }
        void customization_site_settings_changed() override { ++change_count; }
        size_t change_count { 0 };
    } observer { settings };
    size_t persist_count = 0;
    settings.on_persist = [&](JsonValue const&) { ++persist_count; };
    auto parsed_url = URL::Parser::basic_parse("https://example.com/"sv);
    VERIFY(parsed_url.has_value());
    auto url = parsed_url.release_value();
    EXPECT(settings.set_customization_site_enabled_for_site(WebView::IsPrivate::No, WebView::CustomizationSiteKind::Userscripts, url, false).is_error());
    EXPECT_EQ(persist_count, 0u);
    EXPECT_EQ(observer.change_count, 0u);
    EXPECT(settings.customization_site_enabled_for_host(WebView::CustomizationSiteKind::Userscripts, "example.com"sv));
    MUST(FileSystem::remove(parent_path, FileSystem::RecursionMode::Disallowed));
}

TEST_CASE(customization_site_settings_notify_ui_mirror_only_after_success)
{
    struct Observer final : WebView::SettingsObserver {
        explicit Observer(WebView::Settings& settings)
            : WebView::SettingsObserver(settings)
        {
        }
        void customization_site_settings_changed() override { ++change_count; }
        size_t change_count { 0 };
    };

    auto settings = WebView::Settings::create_from_json(JsonValue { JsonObject {} });
    Observer observer { settings };
    size_t persist_count = 0;
    settings.on_persist = [&](JsonValue const&) { ++persist_count; };
    auto url = URL::Parser::basic_parse("https://mirror.example/path"sv);
    VERIFY(url.has_value());

    auto private_change = settings.set_customization_site_enabled_for_site(WebView::IsPrivate::Yes, WebView::CustomizationSiteKind::Userscripts, url.value(), false);
    EXPECT(private_change.is_error());
    EXPECT_EQ(persist_count, 0u);
    EXPECT_EQ(observer.change_count, 0u);

    MUST(settings.set_customization_site_enabled_for_site(WebView::IsPrivate::No, WebView::CustomizationSiteKind::Userscripts, url.value(), false));
    EXPECT_EQ(persist_count, 1u);
    EXPECT_EQ(observer.change_count, 1u);

    MUST(settings.set_customization_site_enabled_for_site(WebView::IsPrivate::No, WebView::CustomizationSiteKind::Userscripts, url.value(), false));
    EXPECT_EQ(persist_count, 1u);
    EXPECT_EQ(observer.change_count, 1u);
}

TEST_CASE(customization_site_settings_preserve_unknown_extension_fields)
{
    JsonArray disabled_sites;
    disabled_sites.must_append("example.com"sv);
    JsonObject customization_sites;
    customization_sites.set("disabledScriptSites"sv, move(disabled_sites));
    customization_sites.set("futurePolicy"sv, "preserve-me"sv);
    JsonObject root;
    root.set("customizationSites"sv, move(customization_sites));

    auto settings = WebView::Settings::create_from_json(JsonValue { move(root) });
    auto url = URL::Parser::basic_parse("https://other.example/"sv);
    VERIFY(url.has_value());
    MUST(settings.set_customization_site_enabled_for_site(WebView::IsPrivate::No, WebView::CustomizationSiteKind::UserStyles, url.value(), false));

    auto serialized = settings.serialize_json();
    auto sites = serialized.as_object().get_object("customizationSites"sv);
    VERIFY(sites.has_value());
    EXPECT_EQ(sites->get_string("futurePolicy"sv).value_or(String {}), "preserve-me"sv);
    EXPECT(!settings.customization_site_enabled_for_host(WebView::CustomizationSiteKind::Userscripts, "example.com"sv));
    EXPECT(!settings.customization_site_enabled_for_host(WebView::CustomizationSiteKind::UserStyles, "other.example"sv));
}
