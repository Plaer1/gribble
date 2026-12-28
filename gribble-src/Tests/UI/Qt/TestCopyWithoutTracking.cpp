/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <UI/Qt/CopyWithoutTracking.h>

using Ladybird::url_without_tracking;

TEST_CASE(clean_copy_preserves_non_tracking_fields_verbatim)
{
    EXPECT(url_without_tracking(QStringLiteral("https://e.test/a%2fb?UTM_CAMPAIGN=s&k=a+b%20c&&k=1=2&%67clid=3&ref=r#?fbclid=x"))
        == QStringLiteral("https://e.test/a%2fb?k=a+b%20c&&k=1=2&ref=r#?fbclid=x"));
    EXPECT(url_without_tracking(QStringLiteral("HTTP://e.test/?fbclid&mc_eid=123#top")) == QStringLiteral("HTTP://e.test/#top"));
}

TEST_CASE(clean_copy_leaves_signed_and_non_web_addresses_intact)
{
    for (auto const& text : { QStringLiteral("https://e.test/?gclid=1&X-Amz-Signature=a%2F+b"),
             QStringLiteral("https://e.test/?%73ig=1&fbclid=2"),
             QStringLiteral("https://e.test/?utm_term=1&access_token="),
             QStringLiteral("https://e.test/#?utm_source=x"),
             QStringLiteral("mailto:e@test?utm_source=x"),
             QStringLiteral("https://e.test/?ref=utm_source&source=feed&time=3") }) {
        EXPECT(url_without_tracking(text) == text);
    }
}
