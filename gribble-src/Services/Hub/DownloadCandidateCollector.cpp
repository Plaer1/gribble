/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/AllOf.h>
#include <AK/AnyOf.h>
#include <AK/Assertions.h>
#include <AK/HashMap.h>
#include <AK/HashTable.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/Math.h>
#include <AK/RefCounted.h>
#include <AK/WeakPtr.h>
#include <AK/Weakable.h>
#include <LibCore/Timer.h>
#include <Hub/DownloadCandidateCollector.h>
#include <Hub/View.h>
#include <LibWebView/CanonicalDocument.h>
#include <LibWebView/CanonicalNavigable.h>
#include <LibWebView/CanonicalTraversable.h>
#include <LibWebView/URL.h>
#include <LibWebView/WebContentPage.h>

namespace Hub {

static constexpr size_t max_pages = 32;
static constexpr size_t max_candidates = 10000;
static constexpr size_t max_page_candidate_bytes = 4 * 1024 * 1024;
static constexpr size_t max_total_candidate_bytes = 4 * 1024 * 1024;
static constexpr size_t max_errors = 16;

struct CandidateDocumentIdentity {
    WeakPtr<WebView::CanonicalNavigable> navigable;
    Web::HTML::CrossProcessId document_id;
    String url;
};

struct DownloadCandidateCollectionState final
    : public RefCounted<DownloadCandidateCollectionState>
    , public Weakable<DownloadCandidateCollectionState> {
    Function<void(JsonValue)> completion;
    JsonArray candidates;
    JsonArray errors;
    HashTable<String> seen_contexts;
    String source_url;
    String page_title;
    URL::URL identity_url;
    WeakPtr<WebView::ViewImplementation> source_view;
    WeakPtr<WebView::CanonicalNavigable> root_navigable;
    Web::HTML::CrossProcessId root_document_id;
    u64 source_view_id { 0 };
    size_t pending { 0 };
    size_t successful_pages { 0 };
    size_t total_candidate_bytes { 0 };
    Vector<RefPtr<WebView::WebContentPage>> request_pages;
    Vector<u64> request_ids;
    bool done { false };
    bool source_invalid { false };
    RefPtr<Core::Timer> timeout_timer;

    void add_error(StringView message)
    {
        if (errors.size() >= max_errors)
            return;
        errors.must_append(MUST(String::from_utf8(message)));
    }

    bool source_is_current() const
    {
        if (!source_view || !source_view->has_traversable() || source_view->view_id() != source_view_id)
            return false;
        if (source_view->url().serialize(URL::ExcludeFragment::Yes) != identity_url.serialize(URL::ExcludeFragment::Yes))
            return false;
        return root_navigable && root_navigable->active_document().id() == root_document_id;
    }

    bool contains_document(Vector<CandidateDocumentIdentity> const& identities, Web::HTML::CrossProcessId id) const
    {
        return any_of(identities, [&](auto const& identity) {
            return identity.document_id == id && identity.navigable && identity.navigable->active_document().id() == id;
        });
    }

    Optional<String> document_url(Vector<CandidateDocumentIdentity> const& identities, Web::HTML::CrossProcessId id) const
    {
        for (auto const& identity : identities) {
            if (identity.document_id == id && identity.navigable && identity.navigable->active_document().id() == id)
                return identity.url;
        }
        return {};
    }

    void cancel_outstanding_requests()
    {
        for (size_t i = 0; i < request_pages.size(); ++i)
            request_pages[i]->cancel_download_candidate_collection(request_ids[i]);
        pending = 0;
    }

    void append(JsonValue result, Vector<CandidateDocumentIdentity> const& identities)
    {
        if (done)
            return;
        if (!result.is_object()) {
            add_error("A frame returned an invalid collection result"sv);
            return;
        }
        auto serialized_page_result = result.serialized();
        if (serialized_page_result.byte_count() > max_page_candidate_bytes) {
            add_error("Per-page candidate data limit reached"sv);
            return;
        }
        auto& object = result.as_object();
        auto ok = object.get_bool("ok"sv);
        auto candidate_count_before = candidates.size();
        if (auto frame_candidates = object.get_array("candidates"sv); frame_candidates.has_value()) {
            size_t page_bytes = 0;
            for (auto const& value : frame_candidates->values()) {
                if (!value.is_object()) {
                    add_error("A frame returned a malformed candidate"sv);
                    continue;
                }

                auto candidate = value.as_object();
                auto maybe_url = candidate.get_string("url"sv);
                auto source_document = candidate.get_object("sourceDocumentId"sv);
                if (!maybe_url.has_value() || !source_document.has_value()) {
                    add_error("A candidate was missing its URL or source document identity"sv);
                    continue;
                }
                // get_string() returns Optional<String const&>; own the URL before candidate.set() can rehash its object.
                String candidate_url = maybe_url.value();
                auto namespace_id = source_document->get_u64("namespaceId"sv);
                auto local_id = source_document->get_u64("localId"sv);
                if (!namespace_id.has_value() || !local_id.has_value()) {
                    add_error("A candidate had an invalid source document identity"sv);
                    continue;
                }
                Web::HTML::CrossProcessId document_id { namespace_id.value(), local_id.value() };
                if (!contains_document(identities, document_id)) {
                    add_error("A candidate did not belong to a captured active document"sv);
                    continue;
                }
                auto trusted_source_url = document_url(identities, document_id);
                auto renderer_source_url = candidate.get_string("sourceUrl"sv);
                if (!trusted_source_url.has_value() || !renderer_source_url.has_value() || renderer_source_url.value() != trusted_source_url.value()) {
                    add_error("A candidate source URL did not match its captured document"sv);
                    continue;
                }

                candidate.set("viewId"sv, source_view_id);
                candidate.set("sourceUrl"sv, trusted_source_url.value());
                JsonObject identity;
                identity.set("viewId"sv, source_view_id);
                identity.set("sourceDocumentId"sv, candidate.get("sourceDocumentId"sv).value());
                if (auto kind = candidate.get_string("kind"sv); kind.has_value())
                    identity.set("kind"sv, kind.value());
                identity.set("url"sv, candidate_url);
                identity.set("sourceUrl"sv, trusted_source_url.value());
                if (auto referrer = candidate.get_string("referrer"sv); referrer.has_value())
                    identity.set("referrer"sv, referrer.value());
                auto identity_key = identity.serialized();
                if (seen_contexts.contains(identity_key))
                    continue;

                if (candidates.size() >= max_candidates) {
                    add_error("Candidate count limit reached while combining frames"sv);
                    break;
                }
                auto serialized = candidate.serialized();
                auto cost = serialized.byte_count();
                if (cost > max_page_candidate_bytes - min(page_bytes, max_page_candidate_bytes)) {
                    add_error("Per-page candidate data limit reached"sv);
                    break;
                }
                if (cost > max_total_candidate_bytes - min(total_candidate_bytes, max_total_candidate_bytes)) {
                    add_error("Combined candidate data limit reached"sv);
                    break;
                }
                page_bytes += cost;
                total_candidate_bytes += cost;
                seen_contexts.set(move(identity_key));
                candidates.must_append(move(candidate));
            }
        }
        if (ok.has_value() && ok.value()) {
            ++successful_pages;
        } else if (candidates.size() > candidate_count_before) {
            // The page reports that some nodes were skipped, but valid candidates remain useful.
            ++successful_pages;
            add_error("A frame returned partial candidate results"sv);
        } else {
            add_error("A frame could not complete candidate collection"sv);
        }
        if (auto frame_errors = object.get_array("errors"sv); frame_errors.has_value()) {
            constexpr size_t max_frame_error_bytes = 256;
            for (auto const& error : frame_errors->values()) {
                if (!error.is_string())
                    continue;
                auto message = error.as_string().bytes_as_string_view();
                auto length = min(message.length(), max_frame_error_bytes);
                while (length > 0 && length < message.length() && (static_cast<u8>(message[length]) & 0xc0) == 0x80)
                    --length;
                add_error(message.substring_view(0, length));
                if (errors.size() >= max_errors)
                    break;
            }
        }
    }

    void finish_if_ready()
    {
        if (done || pending > 0)
            return;
        done = true;
        if (timeout_timer) {
            timeout_timer->stop();
            timeout_timer.clear();
        }
        if (!source_is_current()) {
            source_invalid = true;
            candidates = {};
            add_error("Source page navigated or closed during collection"sv);
        }

        JsonObject result;
        result.set("ok"sv, !source_invalid && successful_pages > 0);
        result.set("candidates"sv, move(candidates));
        result.set("sourceUrl"sv, source_url);
        result.set("pageTitle"sv, page_title);
        if (!errors.is_empty())
            result.set("errors"sv, move(errors));
        auto callback = move(completion);
        if (callback)
            callback(move(result));
    }
};

void DownloadCandidateCollector::collect(View& view, bool selection_only, bool text_links, Function<void(JsonValue)> completion)
{
    auto state = adopt_ref(*new DownloadCandidateCollectionState);
    state->completion = move(completion);
    state->source_view_id = view.view_id();
    state->identity_url = view.url();
    state->source_view = view.make_weak_ptr();
    if (!view.has_traversable()) {
        state->source_invalid = true;
        state->add_error("Source page has no active document"sv);
        state->finish_if_ready();
        return;
    }

    auto& root_navigable = static_cast<WebView::CanonicalNavigable&>(view.traversable());
    state->root_navigable = root_navigable.make_weak_ptr();
    state->root_document_id = root_navigable.active_document().id();
    state->source_url = root_navigable.active_document_url().serialize();
    state->page_title = view.title().to_utf8();

    HashMap<WebView::WebContentPage*, Vector<CandidateDocumentIdentity>> pages;
    Vector<RefPtr<WebView::WebContentPage>> page_order;
    auto root_host = root_navigable.active_document().host();
    view.traversable().for_each_in_inclusive_subtree([&](WebView::CanonicalNavigable& navigable) {
        auto& document = navigable.active_document();
        if (auto host = document.host(); host) {
            CandidateDocumentIdentity identity {
                navigable.make_weak_ptr(),
                document.id(),
                navigable.active_document_url().serialize(),
            };
            if (auto identities = pages.get(host.ptr()); identities.has_value()) {
                identities->append(move(identity));
            } else {
                Vector<CandidateDocumentIdentity> page_identities;
                page_identities.append(move(identity));
                pages.set(host.ptr(), move(page_identities));
                page_order.append(host);
            }
        }
        return IterationDecision::Continue;
    });

    Vector<RefPtr<WebView::WebContentPage>> ordered_pages;
    if (root_host && pages.get(root_host.ptr()).has_value())
        ordered_pages.append(root_host);
    for (auto const& page : page_order) {
        if (page.ptr() != root_host.ptr())
            ordered_pages.append(page);
    }

    static u64 next_request_id = 1;
    size_t requested_pages = 0;
    for (auto const& page_ref : ordered_pages) {
        auto* page = page_ref.ptr();
        if (requested_pages >= max_pages) {
            state->add_error("Frame collection limit reached; remaining live frames were skipped"sv);
            break;
        }
        auto identities_for_page = pages.get(page);
        VERIFY(identities_for_page.has_value());
        if (!page->is_open()) {
            state->add_error("A frame closed before collection began"sv);
            continue;
        }
        auto identities = identities_for_page.value();
        ++state->pending;
        ++requested_pages;
        auto request_id = next_request_id++;
        if (request_id == 0)
            request_id = next_request_id++;
        auto started = page->start_download_candidate_collection(request_id, selection_only, text_links,
            [state, identities = move(identities)](JsonValue result) mutable {
                if (state->done)
                    return;
                if (!state->source_is_current()) {
                    state->source_invalid = true;
                    state->candidates = {};
                    state->add_error("Source page navigated or closed during collection"sv);
                    state->cancel_outstanding_requests();
                    state->finish_if_ready();
                    return;
                }
                if (!all_of(identities, [](auto const& identity) {
                        return identity.navigable && identity.navigable->active_document().id() == identity.document_id;
                    })) {
                    state->add_error("A frame navigated while collection was in progress"sv);
                } else {
                    state->append(move(result), identities);
                }
                VERIFY(state->pending > 0);
                --state->pending;
                state->finish_if_ready();
            });
        if (!started) {
            --state->pending;
            state->add_error("A frame already has the maximum number of collection requests"sv);
        } else {
            state->request_pages.append(*page);
            state->request_ids.append(request_id);
        }
    }
    if (ordered_pages.is_empty())
        state->add_error("No active frame documents were available"sv);
    if (state->pending > 0) {
        auto weak_state = state->make_weak_ptr();
        state->timeout_timer = Core::Timer::create_single_shot(AK::Duration::from_seconds(30), [weak_state] {
            auto state = weak_state.strong_ref();
            if (!state || state->done)
                return;
            state->add_error("Timed out waiting for one or more frame documents"sv);
            state->cancel_outstanding_requests();
            state->finish_if_ready();
        });
        state->timeout_timer->start();
    }
    state->finish_if_ready();
}

}
