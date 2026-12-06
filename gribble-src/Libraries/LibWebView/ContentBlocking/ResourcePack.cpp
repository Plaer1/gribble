/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <LibWebView/ContentBlocking/ResourcePack.h>

namespace WebView::ContentBlocking {

static constexpr size_t maximum_resource_pack_bytes = 16 * MiB;

static ErrorOr<JsonArray> resources_of(ReadonlyBytes pack)
{
    auto value = TRY(JsonValue::from_string(StringView { pack }));
    if (!value.is_object())
        return Error::from_string_literal("Resource pack is not an object");
    auto const& object = value.as_object();
    if (object.size() != 2 || object.get_u64("version"sv) != 1u)
        return Error::from_string_literal("Resource pack has an unsupported version or extra fields");
    auto resources = object.get_array("resources"sv);
    if (!resources.has_value())
        return Error::from_string_literal("Resource pack has no resources array");
    return JsonArray { resources.value() };
}

ErrorOr<ByteBuffer> merge_resource_packs(ReadonlyBytes redirect_pack, ReadonlyBytes scriptlet_pack)
{
    if (redirect_pack.size() + scriptlet_pack.size() > maximum_resource_pack_bytes)
        return Error::from_string_literal("Combined resource packs exceed 16 MiB");

    auto resources = TRY(resources_of(redirect_pack));
    auto scriptlets = TRY(resources_of(scriptlet_pack));
    for (auto const& scriptlet : scriptlets.values())
        TRY(resources.append(scriptlet));

    JsonObject merged;
    merged.set("version"sv, 1);
    merged.set("resources"sv, move(resources));
    auto serialized = merged.serialized();
    if (serialized.bytes().size() > maximum_resource_pack_bytes)
        return Error::from_string_literal("Combined resource packs exceed 16 MiB");
    return ByteBuffer::copy(serialized.bytes());
}

}
