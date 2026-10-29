/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/ByteBuffer.h>
#include <AK/LexicalPath.h>
#include <AK/ScopeGuard.h>
#include <AK/StringBuilder.h>
#include <LibCore/Directory.h>
#include <LibCore/File.h>
#include <LibCore/System.h>
#include <LibWebView/Identity/PolicyStore.h>

namespace WebView {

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
#if defined(AK_OS_WINDOWS)
    (void)contents;
    return Error::from_string_literal("Atomic identity policy replacement is unavailable on this platform");
#else
    auto directory = LexicalPath { m_path }.parent();
    TRY(Core::Directory::create(directory, Core::Directory::CreateDirectories::Yes));

    StringBuilder template_builder;
    template_builder.append(m_path);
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
    // Same-directory POSIX rename atomically replaces the destination and
    // never falls back to copying into (and potentially truncating) it.
    TRY(Core::System::rename(temporary_path, m_path.view()));
    remove_temporary.disarm();
    return {};
#endif
}

}
