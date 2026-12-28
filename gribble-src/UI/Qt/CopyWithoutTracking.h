/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <QStringList>
#include <QUrl>

namespace Ladybird {

inline bool is_web_address_for_copy(QString const& text)
{
    return text.startsWith(u"https://", Qt::CaseInsensitive) || text.startsWith(u"http://", Qt::CaseInsensitive);
}

inline QString url_without_tracking(QString const& text)
{
    if (!is_web_address_for_copy(text))
        return text;

    auto query = text.indexOf('?');
    auto fragment = text.indexOf('#');
    if (query < 0 || (fragment >= 0 && fragment < query))
        return text;
    if (fragment < 0)
        fragment = text.size();

    // Decode names only. Re-serializing the URL can change escapes, '+' and duplicate keys.
    auto fields = QStringView(text).sliced(query + 1, fragment - query - 1).split('&');
    QStringList kept;
    for (auto field : fields) {
        auto equals = field.indexOf('=');
        auto name = equals < 0 ? field : field.left(equals);
        auto key = QUrl::fromPercentEncoding(name.toUtf8()).toLower();
        if (key == u"sig" || key == u"signature" || key == u"oauth_signature" || key.endsWith(u"-signature")
            || key == u"hmac" || key == u"access_token" || key == u"token" || key == u"key-pair-id")
            return text;
        if (key.startsWith(u"utm_") || key == u"fbclid" || key == u"gclid" || key == u"dclid"
            || key == u"msclkid" || key == u"gbraid" || key == u"wbraid" || key == u"ttclid"
            || key == u"mc_cid" || key == u"mc_eid" || key == u"igshid" || key == u"srsltid")
            continue;
        kept.append(field.toString());
    }
    if (kept.size() == fields.size())
        return text;
    auto result = text.left(query);
    if (!kept.isEmpty())
        result += '?' + kept.join('&');
    return result + text.mid(fragment);
}

}
