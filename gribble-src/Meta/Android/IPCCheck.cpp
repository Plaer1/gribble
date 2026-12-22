#include <AK/Time.h>
#include <LibCore/EventLoop.h>
#include <LibCore/Process.h>
#include <LibCore/System.h>
#include <LibIPC/StartupTransport.h>
#include <LibIPC/Transport.h>
#include <LibMain/Main.h>
#include <Services/WebContent/WebContentClientEndpoint.h>
#include <Services/WebContent/WebContentServerEndpoint.h>

static ErrorOr<void> send_tag(IPC::Transport& transport, u8 tag)
{
    IPC::MessageDataType payload;
    payload.resize(256 * 1024);
    memset(payload.data(), tag, payload.size());
    Vector<IPC::Attachment> attachments;
    TRY(transport.post_message(move(payload), attachments));
    if (!transport.flush_until(MonotonicTime::now() + AK::Duration::from_seconds(15)))
        return Error::from_string_literal("IPC send did not complete");
    return {};
}

static ErrorOr<void> expect_tag(IPC::Transport& transport, u8 tag)
{
    auto deadline = MonotonicTime::now() + AK::Duration::from_seconds(15);
    while (MonotonicTime::now() < deadline) {
        transport.wait_until_readable(deadline);
        bool received = false;
        auto status = transport.read_as_many_messages_as_possible_without_blocking([&](auto&& message) {
            auto bytes = message.bytes.bytes();
            received = bytes.size() == 256 * 1024;
            for (auto byte : bytes)
                received &= byte == tag;
        });
        if (received)
            return {};
        if (status == IPC::Transport::ShouldShutdown::Yes)
            break;
    }
    return Error::from_string_literal("Missing or invalid Gribble IPC payload");
}

static ErrorOr<void> check_renderer(IPC::Transport& transport)
{
    constexpr u64 nonce = 0x47524942424c45;
    auto request = TRY(Messages::WebContentServer::RequestStorageWriteDrain::static_encode(nonce));
    auto reply = TRY(Messages::WebContentClient::DidDrainStorageWrites::static_encode(nonce));
    TRY(request.transfer_message(transport));
    auto deadline = MonotonicTime::now() + AK::Duration::from_seconds(15);
    while (MonotonicTime::now() < deadline) {
        transport.wait_until_readable(deadline);
        bool received = false;
        auto status = transport.read_as_many_messages_as_possible_without_blocking([&](auto&& message) {
            received |= message.bytes.bytes() == reply.data().span();
        });
        if (received)
            return {};
        if (status == IPC::Transport::ShouldShutdown::Yes)
            break;
    }
    return Error::from_string_literal("WebContent did not acknowledge the storage drain");
}

ErrorOr<int> ladybird_main(Main::Arguments arguments)
{
    Core::EventLoop::initialize_for_current_thread();
    if (arguments.argc == 2 && arguments.strings[1] == "--child"sv) {
        auto transport = TRY(IPC::take_over_startup_transport({}));
        TRY(expect_tag(*transport, 0x32));
        TRY(send_tag(*transport, 0x79));
        return 0;
    }
    auto sockets = TRY(Core::System::socketpair(AF_LOCAL, SOCK_STREAM | SOCK_CLOEXEC, 0));
    bool renderer = arguments.argc == 2 && arguments.strings[1] == "--renderer"sv;
    Vector<ByteString> args { renderer ? "--headless" : "--child" };
    Core::ProcessSpawnOptions options;
    options.name = "GribbleIPCCheck"sv;
    options.executable = renderer ? "./bin/ladybird-render" : arguments.argv[0];
    options.die_with_parent = true;
    options.arguments = args;
    options.inherited_handles.append({ "ipc"sv, sockets[1] });
    auto process = TRY(Core::Process::spawn(options));
    sockets[1].close();
    auto transport = TRY(IPC::Transport::adopt_socket(move(sockets[0])));
    if (renderer) {
        TRY(check_renderer(*transport));
        transport->close();
        if (TRY(process.wait_for_termination()) != 0)
            return Error::from_string_literal("WebContent shutdown failed");
        outln("WebContent acknowledged the storage drain and exited cleanly");
        return 0;
    }
    TRY(send_tag(*transport, 0x32));
    TRY(expect_tag(*transport, 0x79));
    if (TRY(process.wait_for_termination()) != 0)
        return Error::from_string_literal("IPC child failed");
    outln("Gribble IPC passed: two processes exchanged 256 KiB each");
    return 0;
}
