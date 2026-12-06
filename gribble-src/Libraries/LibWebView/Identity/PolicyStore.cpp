/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/ByteBuffer.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/LexicalPath.h>
#include <AK/ScopeGuard.h>
#include <AK/StringBuilder.h>
#include <LibCore/Directory.h>
#include <LibCore/File.h>
#include <LibCore/System.h>
#include <LibWebView/Identity/PolicyStore.h>

namespace WebView {

static constexpr size_t maximum_identity_remote_source_bytes = 8 * 1024;

static ErrorOr<void> write_identity_file_atomically(StringView path, StringView contents)
{
#if defined(AK_OS_WINDOWS)
    (void)path;
    (void)contents;
    return Error::from_string_literal("Atomic identity file replacement is unavailable on this platform");
#else
    auto directory = LexicalPath { path }.parent();
    TRY(Core::Directory::create(directory, Core::Directory::CreateDirectories::Yes));

    StringBuilder template_builder;
    template_builder.append(path);
    template_builder.append(".tmp.XXXXXX"sv);
    auto template_text = TRY(template_builder.to_string());
    auto template_length = template_text.bytes().size();
    int temporary_fd = -1;
    auto mutable_template = TRY(ByteString::create_and_overwrite(template_length + 1, [&](Bytes bytes) -> ErrorOr<void> {
        memcpy(bytes.data(), template_text.bytes().data(), template_length);
        bytes[template_length] = '\0';
        temporary_fd = TRY(Core::System::mkstemp(Span<char> { reinterpret_cast<char*>(bytes.data()), bytes.size() }));
        return {};
    }));
    auto temporary_path = StringView { mutable_template.bytes().data(), template_length };
    ArmedScopeGuard remove_temporary = [&] {
        if (temporary_fd >= 0)
            (void)Core::System::close(temporary_fd);
        (void)Core::System::unlink(temporary_path);
    };
    auto file = TRY(Core::File::adopt_fd(temporary_fd, Core::File::OpenMode::Write));
    temporary_fd = -1;
    TRY(file->write_until_depleted(contents.bytes()));
    file->close();
    TRY(Core::System::rename(temporary_path, path));
    remove_temporary.disarm();
    return {};
#endif
}

ErrorOr<IdentityRemoteSourceSettings> read_identity_remote_source_settings(StringView path)
{
    IdentityRemoteSourceSettings defaults;
    if (path.is_empty())
        return Error::from_string_literal("Identity remote source path is empty");
    auto existing = Core::File::open(path, Core::File::OpenMode::Read | Core::File::OpenMode::Nonblocking);
    if (existing.is_error()) {
        if (existing.error().is_errno() && existing.error().code() == ENOENT)
            return defaults;
        return existing.release_error();
    }
    auto stat = TRY(existing.value()->stat());
    if (!S_ISREG(stat.st_mode))
        return Error::from_string_literal("Identity remote source settings must be a regular file");
    if (stat.st_size < 0 || static_cast<size_t>(stat.st_size) > maximum_identity_remote_source_bytes)
        return Error::from_string_literal("Identity remote source settings exceed the size limit");
    auto contents = TRY(ByteBuffer::create_uninitialized(maximum_identity_remote_source_bytes + 1));
    size_t offset = 0;
    while (offset < contents.size()) {
        auto chunk = TRY(existing.value()->read_some(contents.bytes().slice(offset)));
        if (chunk.is_empty())
            break;
        offset += chunk.size();
    }
    if (offset > maximum_identity_remote_source_bytes)
        return Error::from_string_literal("Identity remote source settings exceed the size limit");
    auto parsed = TRY(JsonValue::from_string(StringView { ReadonlyBytes { contents.data(), offset } }));
    if (!parsed.is_object())
        return Error::from_string_literal("Identity remote source settings must be an object");
    auto const& object = parsed.as_object();
    auto version = object.get_integer<u32>("version"sv);
    auto endpoint = object.get_string("endpoint"sv);
    auto format = object.get_string("format"sv);
    auto automatic = object.get_bool("automaticRefresh"sv);
    auto generation = object.get_integer<u64>("generation"sv);
    if (version != 1u || !endpoint.has_value() || !format.has_value() || !automatic.has_value() || !generation.has_value() || *generation == 0 || *generation > IdentityRemoteSourceSettings::maximum_generation || endpoint->bytes().size() > 4096 || (*automatic && endpoint->is_empty()))
        return Error::from_string_literal("Identity remote source settings have invalid fields");
    if (*format == "native-policy"sv)
        defaults.format = IdentityRemotePolicyFormat::NativePolicy;
    else if (*format == "ray-preferences"sv)
        defaults.format = IdentityRemotePolicyFormat::RayPreferences;
    else
        return Error::from_string_literal("Identity remote source format is unsupported");
    bool unknown_field = false;
    object.for_each_member([&](String const& key, JsonValue const&) {
        if (key != "version"sv && key != "endpoint"sv && key != "format"sv && key != "automaticRefresh"sv && key != "generation"sv)
            unknown_field = true;
    });
    if (unknown_field)
        return Error::from_string_literal("Identity remote source settings contain an unknown field");
    defaults.endpoint = endpoint.release_value();
    defaults.automatic_refresh = *automatic;
    defaults.generation = *generation;
    return defaults;
}

ErrorOr<void> write_identity_remote_source_settings(StringView path, IdentityRemoteSourceSettings const& settings)
{
    if (path.is_empty() || settings.endpoint.bytes().size() > 4096 || settings.generation == 0 || settings.generation > IdentityRemoteSourceSettings::maximum_generation || (settings.automatic_refresh && settings.endpoint.is_empty()))
        return Error::from_string_literal("Identity remote source settings are invalid");
    JsonObject object;
    object.set("version"sv, 1);
    object.set("endpoint"sv, settings.endpoint);
    object.set("format"sv, settings.format == IdentityRemotePolicyFormat::NativePolicy ? "native-policy"sv : "ray-preferences"sv);
    object.set("automaticRefresh"sv, settings.automatic_refresh);
    object.set("generation"sv, settings.generation);
    auto serialized = object.serialized();
    if (serialized.bytes().size() > maximum_identity_remote_source_bytes)
        return Error::from_string_literal("Identity remote source settings exceed the size limit");
    return write_identity_file_atomically(path, serialized.bytes_as_string_view());
}

ErrorOr<IdentityPolicyStore> IdentityPolicyStore::create_profile_file(ByteString path, IdentityPolicyConfiguration initial_configuration)
{
    if (path.is_empty())
        return Error::from_string_literal("Identity policy path must be supplied by the profile owner");
    auto encoded_initial = TRY(IdentityPolicyConfigurationCodec::encode(initial_configuration));
    (void)encoded_initial;

    auto existing = Core::File::open(path, Core::File::OpenMode::Read);
    if (existing.is_error()) {
        if (existing.error().is_errno() && existing.error().code() == ENOENT)
            return IdentityPolicyStore(IdentityPolicyStoreMode::ProfileFile, move(path), move(initial_configuration));
        return existing.release_error();
    }
    auto stat = TRY(existing.value()->stat());
    if (stat.st_size < 0 || static_cast<size_t>(stat.st_size) > IdentityPolicyConfigurationCodec::maximum_document_bytes)
        return Error::from_string_literal("Stored identity policy exceeds the size limit");
    auto contents = TRY(ByteBuffer::create_uninitialized(IdentityPolicyConfigurationCodec::maximum_document_bytes + 1));
    size_t offset = 0;
    while (offset < contents.size()) {
        auto chunk = TRY(existing.value()->read_some(contents.bytes().slice(offset)));
        if (chunk.is_empty())
            break;
        offset += chunk.size();
    }
    if (offset > IdentityPolicyConfigurationCodec::maximum_document_bytes)
        return Error::from_string_literal("Stored identity policy exceeds the size limit");
    auto loaded = TRY(IdentityPolicyConfigurationCodec::decode(StringView { ReadonlyBytes { contents.data(), offset } }));
    return IdentityPolicyStore(IdentityPolicyStoreMode::ProfileFile, move(path), move(loaded));
}

ErrorOr<IdentityPolicyStore> IdentityPolicyStore::create_private_memory(IdentityPolicyConfiguration initial_configuration)
{
    (void)TRY(IdentityPolicyConfigurationCodec::encode(initial_configuration));
    return IdentityPolicyStore(IdentityPolicyStoreMode::PrivateMemory, {}, move(initial_configuration));
}

ErrorOr<void> IdentityPolicyStore::replace_from_json(StringView serialized)
{
    auto candidate = TRY(IdentityPolicyConfigurationCodec::decode(serialized));
    return replace(move(candidate));
}

ErrorOr<void> IdentityPolicyStore::replace(IdentityPolicyConfiguration candidate)
{
    if (candidate.revision <= m_configuration.revision)
        return Error::from_string_literal("Identity policy revision must increase");
    auto serialized = TRY(IdentityPolicyConfigurationCodec::encode(candidate));
    if (m_mode == IdentityPolicyStoreMode::ProfileFile)
        TRY(write_profile_file(serialized.bytes_as_string_view()));
    m_configuration = move(candidate);
    return {};
}

ErrorOr<void> IdentityPolicyStore::write_profile_file(StringView contents)
{
    return write_identity_file_atomically(m_path.view(), contents);
}

}
