/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Assertions.h>
#include <AK/Optional.h>
#include <AK/StringView.h>
#include <AK/Types.h>

namespace WebView {

// This is deliberately a reviewed, fixed allowlist. Subscription-provided tag names are
// never activated merely because they appear in filter text.
enum class ContentBlockerSocialEmbedTag : u8 {
    Facebook = 1 << 0,
    Twitter = 1 << 1,
    LinkedIn = 1 << 2,
};

inline constexpr u8 all_content_blocker_social_embed_tags_mask =
    static_cast<u8>(ContentBlockerSocialEmbedTag::Facebook)
    | static_cast<u8>(ContentBlockerSocialEmbedTag::Twitter)
    | static_cast<u8>(ContentBlockerSocialEmbedTag::LinkedIn);

inline StringView content_blocker_social_embed_tag_name(ContentBlockerSocialEmbedTag tag)
{
    switch (tag) {
    case ContentBlockerSocialEmbedTag::Facebook:
        return StringView { "fb-embeds", sizeof("fb-embeds") - 1 };
    case ContentBlockerSocialEmbedTag::Twitter:
        return StringView { "twitter-embeds", sizeof("twitter-embeds") - 1 };
    case ContentBlockerSocialEmbedTag::LinkedIn:
        return StringView { "linked-in-embeds", sizeof("linked-in-embeds") - 1 };
    }
    VERIFY_NOT_REACHED();
}

inline Optional<ContentBlockerSocialEmbedTag> parse_content_blocker_social_embed_tag(StringView name)
{
    if (name == StringView { "fb-embeds", sizeof("fb-embeds") - 1 })
        return ContentBlockerSocialEmbedTag::Facebook;
    if (name == StringView { "twitter-embeds", sizeof("twitter-embeds") - 1 })
        return ContentBlockerSocialEmbedTag::Twitter;
    if (name == StringView { "linked-in-embeds", sizeof("linked-in-embeds") - 1 })
        return ContentBlockerSocialEmbedTag::LinkedIn;
    return {};
}

}
