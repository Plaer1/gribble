/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Time.h>
#include <LibCore/EventLoop.h>
#include <LibCore/File.h>
#include <LibFileSystem/FileSystem.h>
#include <LibWebView/BrowserProcess.h>
#include <LibWebView/SessionStoreLock.h>

#include <chrono>
#include <cstring>
#include <thread>

static ErrorOr<void> write_marker(StringView path, StringView marker)
{
    auto file = TRY(Core::File::open(path, Core::File::OpenMode::Write));
    TRY(file->write_until_depleted(marker.bytes()));
    return {};
}

int main(int argc, char** argv)
{
    if (argc < 3)
        return 64;

    auto mode = StringView { argv[1], strlen(argv[1]) };
    auto runtime_directory = StringView { argv[2], strlen(argv[2]) };

    if (mode == "acquire"sv) {
        if (argc != 4)
            return 64;
        auto lock = WebView::SessionStoreLock::acquire(runtime_directory);
        if (lock.is_error())
            return 1;
        if (write_marker(StringView { argv[3], strlen(argv[3]) }, "acquired\n"sv).is_error())
            return 2;
        return 0;
    }

    if (mode == "hold"sv) {
        if (argc != 5)
            return 64;
        auto lock = WebView::SessionStoreLock::acquire(runtime_directory);
        if (lock.is_error())
            return 1;
        if (write_marker(StringView { argv[3], strlen(argv[3]) }, "held\n"sv).is_error())
            return 2;

        auto deadline = AK::MonotonicTime::now() + AK::Duration::from_seconds(30);
        while (!FileSystem::exists(StringView { argv[4], strlen(argv[4]) })) {
            if (AK::MonotonicTime::now() >= deadline)
                return 3;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        return 0;
    }

#if defined(AK_OS_LINUX)
    if (mode == "forward"sv) {
        if (argc != 3)
            return 64;
        (void)Core::EventLoop::initialize_for_current_thread();
        WebView::BrowserProcess process;
        Vector<ByteString> urls { "https://forwarded.example/"sv };
        auto disposition = process.connect(urls, WebView::NewWindow::No, runtime_directory, "lock-test-profile"sv);
        if (disposition.is_error())
            return 1;
        return disposition.value() == WebView::BrowserProcess::ProcessDisposition::ExitProcess ? 0 : 2;
    }
#endif

    return 64;
}
