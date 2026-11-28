/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/RefPtr.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibTest/TestCase.h>
#include <LibWeb/Identity/RuntimeIdentity.h>
#include <LibWebCommon/HTML/Scripting/EnvironmentId.h>

using namespace Web;
using namespace Web::Identity;

static RefPtr<SharedDocumentIdentity const> identity(StringView user_agent)
{
    DocumentIdentity data;
    data.mode = DocumentIdentityMode::Resolved;
    data.user_agent = MUST(String::from_utf8(user_agent.bytes()));
    return adopt_ref(*new SharedDocumentIdentity(move(data)));
}

TEST_CASE(environment_identity_cache_retains_live_entries_and_removes_exact_environment)
{
    EnvironmentIdentityCache cache;
    auto stable_identity = identity("UA/1"sv);
    Vector<String> environment_ids;

    // More than the old fixed capacity must not evict an environment that is still live.
    for (size_t i = 0; i < 5000; ++i) {
        auto id = HTML::EnvironmentId::generate();
        environment_ids.append(id.to_string());
        cache.set(id.to_string(), stable_identity);
    }

    auto first = cache.get(environment_ids.first());
    EXPECT(first.has_value());
    EXPECT(first->ptr() == stable_identity.ptr());
    auto last = cache.get(environment_ids.last());
    EXPECT(last.has_value());
    EXPECT(last->ptr() == stable_identity.ptr());

    // Finalization removes only its own key; unrelated live environments remain cached.
    cache.remove(environment_ids[2500]);
    EXPECT(!cache.get(environment_ids[2500]).has_value());
    EXPECT(cache.get(environment_ids[2499]).has_value());
    EXPECT(cache.get(environment_ids[2501]).has_value());
}

TEST_CASE(environment_identity_cache_can_retain_a_native_resolution)
{
    EnvironmentIdentityCache cache;
    auto environment_id = HTML::EnvironmentId::generate();
    cache.set(environment_id.to_string(), nullptr);

    auto cached_native_identity = cache.get(environment_id.to_string());
    EXPECT(cached_native_identity.has_value());
    EXPECT(!*cached_native_identity);

    cache.remove(environment_id.to_string());
    EXPECT(!cache.get(environment_id.to_string()).has_value());
}
