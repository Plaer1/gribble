/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/NeverDestroyed.h>
#include <LibGfx/Font/PathFontProvider.h>
#include <LibGfx/Font/SystemFontMatcher.h>
#include <harfbuzz/hb.h>

namespace Gfx::SystemFontMatcher {

// The exec-launched Hub has no Android runtime to initialize Minikin's default
// font collection. Keep a coverage index without retaining the font mappings.
struct InstalledFace {
    SystemFontFile file;
    String family;
    u16 weight;
    u16 width;
    u8 slope;
    hb_set_t* coverage;
};

static Vector<InstalledFace> const& installed_faces()
{
    static NeverDestroyed<Vector<InstalledFace>> faces = [] {
        HashTable<String> loaded;
        Vector<InstalledFace> result;
        PathFontProvider::for_each_typeface_in_uri("file:///system/fonts"sv, loaded, [&](String const& path, u32 index, FontFileFormat format, NonnullRefPtr<Typeface> face) {
            auto name = face->family().view().to_utf8();
            if (name.is_error() || name.value().is_empty())
                return;
            auto* coverage = hb_set_create();
            hb_face_collect_unicodes(face->harfbuzz_typeface(), coverage);
            result.append({ { path, index, format }, name.release_value(), face->weight(), face->width(), face->slope(), coverage });
        });
        return result;
    }();
    return *faces;
}

static StringView android_family(StringView name)
{
    if (name == "sans-serif"sv || name == "system-ui"sv)
        return "Roboto"sv;
    if (name == "serif"sv)
        return "Noto Serif"sv;
    if (name == "monospace"sv)
        return "Droid Sans Mono"sv;
    return name;
}

static InstalledFace const* best_face(StringView family, u16 weight, u16 width, u8 slope, Optional<u32> code_point = {}, bool prefer_color_emoji = false)
{
    auto requested = android_family(family);
    InstalledFace const* best = nullptr;
    int best_score = 0;
    for (auto const& face : installed_faces()) {
        auto name = face.family.bytes_as_string_view();
        auto exact = name.equals_ignoring_ascii_case(requested);
        if (!code_point.has_value() && !exact)
            continue;
        if (code_point.has_value() && !hb_set_has(face.coverage, *code_point))
            continue;
        int score = abs(face.weight - weight) + 100 * abs(face.width - width) + (face.slope == slope ? 0 : 1000);
        if (!exact)
            score += name == "Roboto"sv ? 2000 : 4000;
        if (code_point.has_value() && (name == "Noto Color Emoji"sv) != prefer_color_emoji)
            score += 10000;
        if (!best || score < best_score) {
            best = &face;
            best_score = score;
        }
    }
    return best;
}

Optional<SystemFontMatch> match_family_style(StringView family, u16 weight, u16 width, u8 slope)
{
    if (auto* face = best_face(family, weight, width, slope))
        return SystemFontMatch { face->file };
    return {};
}

Optional<SystemFontMatch> match_code_point(u32 code_point, StringView base_family, u16 weight, u16 width, u8 slope, bool prefer_color_emoji)
{
    if (auto* face = best_face(base_family, weight, width, slope, code_point, prefer_color_emoji))
        return SystemFontMatch { face->file };
    return {};
}

bool code_point_match_depends_on_base_family()
{
    return true;
}

Optional<Utf16FlyString> resolve_family(StringView family, u16 weight, u8 slope)
{
    if (auto* face = best_face(family, weight, 5, slope))
        return Utf16FlyString::from_utf8(face->family.bytes_as_string_view());
    return {};
}

}
