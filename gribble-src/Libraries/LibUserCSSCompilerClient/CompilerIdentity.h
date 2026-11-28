/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/StringView.h>
#include <AK/Optional.h>
#include <AK/Types.h>

namespace UserCSSCompiler {

enum class CompilerKind : u8 {
    Less,
    Stylus,
};

inline constexpr StringView expected_compiler_bundle_digest = "4283b275378371c38b8dc1cc1d2d683947b441aa875e1d9716e922e2cff34977"sv;
inline constexpr StringView compiler_identity = "less-4.9.1+bundle-sha256-4283b275378371c38b8dc1cc1d2d683947b441aa875e1d9716e922e2cff34977+wrapper-1"sv;
inline constexpr StringView expected_stylus_bundle_digest = "e2261016c059df91ef678176d14a4948b70f077c51698bbed98ccc8b9a42d89e"sv;
inline constexpr StringView stylus_compiler_identity = "stylus-0.64.0+bundle-sha256-e2261016c059df91ef678176d14a4948b70f077c51698bbed98ccc8b9a42d89e+wrapper-1"sv;

inline constexpr StringView compiler_identity_for_kind(CompilerKind kind)
{
    switch (kind) {
    case CompilerKind::Less:
        return compiler_identity;
    case CompilerKind::Stylus:
        return stylus_compiler_identity;
    }
    VERIFY_NOT_REACHED();
}

inline constexpr StringView compiler_bundle_digest_for_kind(CompilerKind kind)
{
    switch (kind) {
    case CompilerKind::Less:
        return expected_compiler_bundle_digest;
    case CompilerKind::Stylus:
        return expected_stylus_bundle_digest;
    }
    VERIFY_NOT_REACHED();
}

inline constexpr StringView compiler_kind_name(CompilerKind kind)
{
    switch (kind) {
    case CompilerKind::Less:
        return "less"sv;
    case CompilerKind::Stylus:
        return "stylus"sv;
    }
    VERIFY_NOT_REACHED();
}

inline Optional<CompilerKind> compiler_kind_from_name(StringView name)
{
    if (name == "less"sv)
        return CompilerKind::Less;
    if (name == "stylus"sv)
        return CompilerKind::Stylus;
    return {};
}

}
