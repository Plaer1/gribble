/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/StdLibExtras.h>
#include <AK/StringView.h>

namespace WebView::ForkMetadata {

// Keep fork-owned support routing and the base used to identify this integration in one place.
inline constexpr StringView issue_repository = "Plaer1/gribble"sv;
inline constexpr StringView product_name = "Gribble"sv;
inline constexpr StringView upstream_base = "37fc28c05f7a8be4227bf9c1efd570abe183ff44"sv;

}
