/*
 * Copyright (c) 2024, Andrew Kaster <andrew@ladybird.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/HashMap.h>
#include <AK/HashTable.h>
#include <AK/Utf16FlyString.h>
#include <LibGfx/Font/FontCatalog.h>
#include <LibGfx/Font/FontDatabase.h>
#include <LibGfx/Font/Typeface.h>

namespace Gfx {

inline constexpr StringView bundled_comic_clank_families[] = { "Comic Clank"sv, "Comic Clank Dyslexic"sv, "Comic Clank Dyslexic Mono"sv, "Comic Clank Mono"sv, "Comic Clank Serif"sv, "Comic Clank Serif Dyslexic"sv, "Comic Clank Serif Dyslexic Mono"sv, "Comic Clank Serif Mono"sv, "Comic Clank Slab"sv, "Comic Clank Slab Serif"sv };
inline constexpr StringView bundled_comic_clank_styles[] = { "Regular"sv, "Italic"sv, "Light"sv, "LightItalic"sv, "Medium"sv, "MediumItalic"sv, "SemiBold"sv, "SemiBoldItalic"sv, "Bold"sv, "BoldItalic"sv };

class PathFontProvider final : public SystemFontProvider {
    AK_MAKE_NONCOPYABLE(PathFontProvider);
    AK_MAKE_NONMOVABLE(PathFontProvider);

public:
    AK_ALLOC_WITH_KMALLOC;

    PathFontProvider();
    virtual ~PathFontProvider() override;

    void load_all_fonts_from_uri(StringView);
    static void for_each_typeface_in_uri(StringView, HashTable<String>& loaded_paths, Function<void(String const& path, u32 ttc_index, FontFileFormat, NonnullRefPtr<Typeface>)>);

    virtual RefPtr<Gfx::Font> get_font(Utf16FlyString const& family, float point_size, unsigned weight, unsigned width, unsigned slope, Optional<FontVariationSettings> const& font_variation_settings = {}, Optional<Gfx::ShapeFeatures> const& shape_features = {}) override;
    virtual void for_each_typeface_with_family_name(Utf16FlyString const& family_name, Function<void(Typeface const&)>) override;

private:
    void ensure_bundled_family(Utf16FlyString const&);
    HashMap<Utf16FlyString, Vector<NonnullRefPtr<Typeface>>, AK::ASCIICaseInsensitiveUtf16FlyStringTraits> m_typeface_by_family;

    // Tracks files we've already loaded, to avoid mmap'ing the same .ttf/.otf/.ttc
    // multiple times when overlapping font directories are walked (fontconfig commonly
    // returns nested entries like /usr/share/fonts and /usr/share/fonts/truetype).
    HashTable<String> m_loaded_paths;
};

}
