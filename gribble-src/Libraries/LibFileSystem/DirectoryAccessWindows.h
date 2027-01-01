/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/CharacterTypes.h>
#include <AK/Windows.h>
#include <LibCore/Handle.h>
#include <LibFileSystem/FileSystem.h>

namespace FileSystem {

inline bool is_absolute_directory_path(StringView directory)
{
    // LexicalPath only recognizes POSIX roots. Allow fully qualified drive and UNC paths.
    auto is_separator = [](char ch) { return ch == '/' || ch == '\\'; };
    bool drive_path = directory.length() >= 3 && is_ascii_alpha(directory[0]) && directory[1] == ':' && is_separator(directory[2]);
    bool unc_path = directory.length() >= 2 && is_separator(directory[0]) && is_separator(directory[1]);
    return drive_path || unc_path;
}

inline ErrorOr<void> check_directory_write_access(StringView directory)
{
    if (!is_absolute_directory_path(directory) || !is_directory(directory))
        return Error::from_errno(ENOTDIR);
    auto path = TRY(to_wide_string(directory));
    auto handle = Core::Handle::adopt(CreateFileW(path.data(), FILE_ADD_FILE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr));
    if (!handle.is_valid())
        return Error::from_windows_error();
    return {};
}

}
