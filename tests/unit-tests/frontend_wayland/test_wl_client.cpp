/*
 * Copyright © Canonical Ltd.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 or 3,
 * as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "src/server/frontend_wayland/wl_client.h"
#include "src/server/frontend_wayland/wayland_connector.h"

#include <mir/display_server.h>
#include <mir/fd.h>
#include <mir/frontend/session_authorizer.h>
#include <mir/frontend/session_credentials.h>
#include <mir/main_loop.h>
#include <mir/scene/session.h>
#include <mir/shell/shell.h>
#include <mir/test/doubles/stub_shell.h>
#include <mir/test/doubles/stub_session.h>
#include <mir_test_framework/stubbed_server_configuration.h>
#include <mir_test_framework/temporary_environment_value.h>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <wayland-server-core.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fcntl.h>
#include <future>
#include <poll.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>

#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

namespace mf = mir::frontend;
namespace ms = mir::scene;
namespace mtd = mir::test::doubles;
namespace mtf = mir_test_framework;
using namespace std::chrono_literals;

using namespace testing;

namespace
{
struct MockShell : mtd::StubShell
{
    MOCK_METHOD((std::shared_ptr<ms::Session>), open_session, (mf::SessionCredentials&&, mir::Fd, std::string const&), (override));
};

struct MockSessionAuthorizer : mf::SessionAuthorizer
{
    MOCK_METHOD(bool, connection_is_allowed, (mf::SessionCredentials const&), (override));
};
}

TEST(WlClient, rejected_connection_invokes_rejection_callback)
{
    auto const display = std::unique_ptr<wl_display, decltype(&wl_display_destroy)>{
        wl_display_create(), &wl_display_destroy};
    ASSERT_THAT(display.get(), NotNull());

    auto const shell = std::make_shared<NiceMock<MockShell>>();
    auto const authorizer = std::make_shared<NiceMock<MockSessionAuthorizer>>();

    int rejected_fd = -1;
    bool client_created = false;
    mf::WlClient::setup_new_client_handler(
        display.get(),
        shell,
        authorizer,
        [&client_created](mf::WlClient&) { client_created = true; },
        [&rejected_fd](int fd) { rejected_fd = fd; });

    int sockets[2]{-1, -1};
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM, 0, sockets), 0);

    EXPECT_CALL(*authorizer, connection_is_allowed(_))
        .WillOnce(Return(false));

    mir::Fd const peer{sockets[1]};
    EXPECT_CALL(*shell, open_session(_, _, _)).Times(0);
    auto const client = wl_client_create(display.get(), sockets[0]);

    EXPECT_EQ(rejected_fd, sockets[0]);
    EXPECT_FALSE(client_created);

    if (!client)
        close(sockets[0]);
    ASSERT_NE(client, nullptr);
    auto const clients = wl_display_get_client_list(display.get());
    EXPECT_FALSE(wl_list_empty(clients));
    ASSERT_EQ(wl_event_loop_dispatch(wl_display_get_event_loop(display.get()), 0), 0);
    EXPECT_TRUE(wl_list_empty(clients));

    char byte{};
    EXPECT_EQ(recv(peer, &byte, sizeof byte, MSG_DONTWAIT), 0);
}

TEST(WlClient, accepted_connection_opens_one_session)
{
    auto const display = std::unique_ptr<wl_display, decltype(&wl_display_destroy)>{
        wl_display_create(), &wl_display_destroy};
    ASSERT_NE(display, nullptr);

    auto const shell = std::make_shared<NiceMock<MockShell>>();
    auto const authorizer = std::make_shared<NiceMock<MockSessionAuthorizer>>();
    std::shared_ptr<ms::Session> const session = std::make_shared<mtd::StubSession>();
    MockFunction<void(std::shared_ptr<ms::Session> const&)> created;
    MockFunction<void(int)> rejected;

    EXPECT_CALL(*authorizer, connection_is_allowed(_)).WillOnce(Return(true));
    EXPECT_CALL(*shell, open_session(_, _, _)).WillOnce(Return(session));
    EXPECT_CALL(created, Call(session));
    EXPECT_CALL(rejected, Call(_)).Times(0);
    mf::WlClient::setup_new_client_handler(
        display.get(), shell, authorizer,
        [&created](mf::WlClient& client) { created.Call(client.client_session()); },
        rejected.AsStdFunction());

    int sockets[2];
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets), 0);
    mir::Fd const peer{sockets[1]};
    auto const client = wl_client_create(display.get(), sockets[0]);
    if (!client)
        close(sockets[0]);
    ASSERT_NE(client, nullptr);
    EXPECT_EQ(fcntl(wl_client_get_fd(client), F_GETFD), FD_CLOEXEC);
    wl_client_destroy(client);
}

TEST(WlClient, session_open_exception_rejects_client_without_interrupting_wayland_creation)
{
    auto const display = std::unique_ptr<wl_display, decltype(&wl_display_destroy)>{
        wl_display_create(), &wl_display_destroy};
    ASSERT_NE(display, nullptr);

    auto const shell = std::make_shared<NiceMock<MockShell>>();
    auto const authorizer = std::make_shared<StrictMock<MockSessionAuthorizer>>();
    MockFunction<void(mf::WlClient&)> created;
    MockFunction<void(int)> rejected;
    EXPECT_CALL(*authorizer, connection_is_allowed(_)).WillOnce(Return(true));
    EXPECT_CALL(*shell, open_session(_, _, _)).WillOnce(Throw(std::runtime_error{"Session setup failed"}));
    EXPECT_CALL(created, Call(_)).Times(0);
    mf::WlClient::setup_new_client_handler(
        display.get(), shell, authorizer, created.AsStdFunction(), rejected.AsStdFunction());

    int sockets[2];
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets), 0);
    mir::Fd const peer{sockets[1]};
    EXPECT_CALL(rejected, Call(sockets[0]));
    wl_client* client = nullptr;
    ASSERT_NO_THROW(client = wl_client_create(display.get(), sockets[0]));
    if (!client)
        close(sockets[0]);
    ASSERT_NE(client, nullptr);
    EXPECT_FALSE(mf::WlClient::has_session(client));
    EXPECT_EQ(fcntl(sockets[0], F_GETFD), FD_CLOEXEC);

    ASSERT_EQ(wl_event_loop_dispatch(wl_display_get_event_loop(display.get()), 0), 0);
    EXPECT_TRUE(wl_list_empty(wl_display_get_client_list(display.get())));
    char byte{};
    EXPECT_EQ(recv(peer, &byte, sizeof byte, MSG_DONTWAIT), 0);
}

TEST(WlClient, shutdown_cancels_pending_rejection_cleanup)
{
    auto const display = std::unique_ptr<wl_display, decltype(&wl_display_destroy)>{
        wl_display_create(), &wl_display_destroy};
    ASSERT_NE(display, nullptr);

    auto const shell = std::make_shared<NiceMock<MockShell>>();
    auto const authorizer = std::make_shared<StrictMock<MockSessionAuthorizer>>();
    MockFunction<void(mf::WlClient&)> created;
    MockFunction<void(int)> rejected;
    EXPECT_CALL(*authorizer, connection_is_allowed(_)).WillOnce(Return(false));
    EXPECT_CALL(*shell, open_session(_, _, _)).Times(0);
    EXPECT_CALL(created, Call(_)).Times(0);
    EXPECT_CALL(rejected, Call(_));
    mf::WlClient::setup_new_client_handler(
        display.get(), shell, authorizer, created.AsStdFunction(), rejected.AsStdFunction());

    int sockets[2];
    ASSERT_EQ(::socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sockets), 0);
    mir::Fd const peer{sockets[1]};
    auto const client = wl_client_create(display.get(), sockets[0]);
    if (!client)
        close(sockets[0]);
    ASSERT_NE(client, nullptr);

    auto const clients = wl_display_get_client_list(display.get());
    ASSERT_FALSE(wl_list_empty(clients));
    wl_display_destroy_clients(display.get());
    EXPECT_TRUE(wl_list_empty(clients));
    ASSERT_EQ(wl_event_loop_dispatch(wl_display_get_event_loop(display.get()), 0), 0);
    char byte{};
    EXPECT_EQ(recv(peer, &byte, sizeof byte, MSG_DONTWAIT), 0);
}

namespace
{
using ConnectionHandler = std::function<void(std::shared_ptr<ms::Session> const&)>;

class MockConnector : public mf::Connector
{
public:
    MOCK_METHOD(void, start, (), (override));
    MOCK_METHOD(void, stop, (), (override));
    MOCK_METHOD(int, client_socket_fd, (), (const, override));
    MOCK_METHOD(int, client_socket_fd, (ConnectionHandler const&), (const, override));
    MOCK_METHOD(std::optional<std::string>, socket_name, (), (const, override));
};

class ShutdownServerConfiguration : public mtf::StubbedServerConfiguration
{
public:
    auto the_wayland_connector() -> std::shared_ptr<mf::Connector> override { return wayland; }
    auto the_xwayland_connector() -> std::shared_ptr<mf::Connector> override { return xwayland; }

    std::shared_ptr<MockConnector> const wayland = std::make_shared<StrictMock<MockConnector>>();
    std::shared_ptr<MockConnector> const xwayland = std::make_shared<StrictMock<MockConnector>>();
};

class AuthorizedServerConfiguration : public mtf::StubbedServerConfiguration
{
public:
    auto the_session_authorizer() -> std::shared_ptr<mf::SessionAuthorizer> override { return authorizer; }

    std::shared_ptr<MockSessionAuthorizer> const authorizer = std::make_shared<StrictMock<MockSessionAuthorizer>>();
};

class WaylandClientSockets : public Test
{
public:
    void SetUp() override
    {
        char path[] = "/tmp/mir-connection-XXXXXX";
        auto const directory = mkdtemp(path);
        ASSERT_NE(directory, nullptr);
        runtime_dir = directory;
        runtime.emplace("XDG_RUNTIME_DIR", runtime_dir.c_str());
        display.emplace("WAYLAND_DISPLAY", "wayland-test");
        config = std::make_unique<AuthorizedServerConfiguration>();
        main_loop = config->the_main_loop();
        connector = std::static_pointer_cast<mf::WaylandConnector>(config->the_wayland_connector());
        connector->start();
    }

    void TearDown() override
    {
        if (connector)
        {
            connector->stop();
            connector.reset();
        }

        if (!runtime_dir.empty())
            std::filesystem::remove_all(runtime_dir);
    }

    std::filesystem::path runtime_dir;
    std::optional<mtf::TemporaryEnvironmentValue> runtime;
    std::optional<mtf::TemporaryEnvironmentValue> display;
    std::unique_ptr<AuthorizedServerConfiguration> config;
    std::shared_ptr<mir::MainLoop> main_loop;
    std::shared_ptr<mf::WaylandConnector> connector;
};
}

TEST(DisplayServerShutdown, stops_connectors_in_reverse_order_when_main_loop_throws)
{
    ShutdownServerConfiguration config;
    auto const loop = config.the_main_loop();
    mir::DisplayServer server{config};

    InSequence sequence;
    EXPECT_CALL(*config.wayland, start());
    EXPECT_CALL(*config.xwayland, start());
    EXPECT_CALL(*config.xwayland, stop());
    EXPECT_CALL(*config.wayland, stop());

    struct MainLoopFailure : std::runtime_error
    {
        MainLoopFailure() : std::runtime_error{"Main loop failure"} {}
    };
    loop->spawn([] { throw MainLoopFailure{}; });
    EXPECT_THROW(server.run(), MainLoopFailure);
}

TEST_F(WaylandClientSockets, both_overloads_return_close_on_exec_sockets)
{
    EXPECT_CALL(*config->authorizer, connection_is_allowed(_)).Times(2).WillRepeatedly(Return(true));
    auto const calls = std::make_shared<std::atomic<int>>(0);
    mir::Fd const plain{connector->client_socket_fd()};
    mir::Fd const with_handler{connector->client_socket_fd(
        [calls](auto const& session)
        {
            EXPECT_NE(session, nullptr);
            ++*calls;
        })};
    EXPECT_EQ(fcntl(plain, F_GETFD), FD_CLOEXEC);
    EXPECT_EQ(fcntl(with_handler, F_GETFD), FD_CLOEXEC);

    auto checked = std::make_shared<std::promise<std::vector<int>>>();
    auto result = checked->get_future();
    connector->run_on_wayland_display(
        [checked](wl_display* display)
        {
            std::vector<int> flags;
            wl_client* client;
            wl_client_for_each(client, wl_display_get_client_list(display))
                flags.push_back(fcntl(wl_client_get_fd(client), F_GETFD));
            checked->set_value(std::move(flags));
        });
    ASSERT_EQ(result.wait_for(5s), std::future_status::ready);
    EXPECT_THAT(result.get(), ElementsAre(FD_CLOEXEC, FD_CLOEXEC));
    EXPECT_EQ(calls->load(), 1);
}

TEST_F(WaylandClientSockets, rejection_releases_the_connection_handler)
{
    EXPECT_CALL(*config->authorizer, connection_is_allowed(_)).WillOnce(Return(false));
    auto capture = std::make_shared<int>(0);
    std::weak_ptr<int> const weak = capture;
    mir::Fd const peer{connector->client_socket_fd(
        [capture](auto const&) { ADD_FAILURE() << "Rejected client called its connection handler"; })};
    capture.reset();
    auto checked = std::make_shared<std::promise<void>>();
    auto done = checked->get_future();
    connector->run_on_wayland_display([checked](wl_display*) { checked->set_value(); });
    ASSERT_EQ(done.wait_for(5s), std::future_status::ready);
    EXPECT_TRUE(weak.expired());
}

TEST_F(WaylandClientSockets, authorizer_exception_releases_handler_and_closes_server_endpoint)
{
    EXPECT_CALL(*config->authorizer, connection_is_allowed(_))
        .WillOnce(Throw(std::runtime_error{"Authorization failed"}));
    auto capture = std::make_shared<int>(0);
    std::weak_ptr<int> const weak = capture;
    mir::Fd const peer{connector->client_socket_fd(
        [capture](auto const&) { ADD_FAILURE() << "Failed client called its connection handler"; })};
    capture.reset();

    pollfd event{.fd = peer, .events = POLLIN, .revents = 0};
    ASSERT_EQ(poll(&event, 1, 5000), 1);
    char byte{};
    EXPECT_EQ(recv(peer, &byte, sizeof byte, MSG_DONTWAIT), 0);
    EXPECT_TRUE(weak.expired());
}

TEST_F(WaylandClientSockets, stops_dispatch_before_destroying_clients_during_unwind)
{
    struct DestructionProbe
    {
        wl_listener listener{};
        mf::WaylandConnector* connector{};
        int calls{};
        std::atomic<bool> dispatched_during_destruction{false};
    } probe;

    auto running_connector = std::move(connector);
    probe.connector = running_connector.get();
    probe.listener.notify = [](wl_listener* listener, void*)
    {
        DestructionProbe* probe;
        probe = wl_container_of(listener, probe, listener);
        ++probe->calls;
        // Work queued here can run only if client destruction starts before the dispatch thread stops.
        probe->connector->run_on_wayland_display(
            [probe](wl_display*) { probe->dispatched_during_destruction = true; });
    };

    EXPECT_CALL(*config->authorizer, connection_is_allowed(_)).WillOnce(Return(true));
    mir::Fd const peer{running_connector->client_socket_fd()};
    auto const ready = std::make_shared<std::promise<bool>>();
    auto ready_result = ready->get_future();
    running_connector->run_on_wayland_display(
        [&probe, ready](wl_display* display)
        {
            auto const clients = wl_display_get_client_list(display);
            auto const found = !wl_list_empty(clients);
            if (found)
                wl_client_add_destroy_listener(wl_client_from_link(clients->next), &probe.listener);
            ready->set_value(found);
        });
    ASSERT_EQ(ready_result.wait_for(5s), std::future_status::ready);
    ASSERT_TRUE(ready_result.get());

    auto const unwind = [&]
    {
        auto const destroy_on_unwind = std::move(running_connector);
        throw std::runtime_error{"Server stopped exceptionally"};
    };
    EXPECT_THROW(unwind(), std::runtime_error);
    EXPECT_EQ(probe.calls, 1);
    EXPECT_FALSE(probe.dispatched_during_destruction);
    char byte{};
    EXPECT_EQ(recv(peer, &byte, sizeof byte, MSG_DONTWAIT), 0);
}

TEST_F(WaylandClientSockets, socket_can_be_transferred_explicitly_across_exec)
{
    EXPECT_CALL(*config->authorizer, connection_is_allowed(_)).WillOnce(Return(true));
    mir::Fd const socket{connector->client_socket_fd()};
    ASSERT_GT(socket, STDIN_FILENO);

    posix_spawn_file_actions_t actions;
    ASSERT_EQ(posix_spawn_file_actions_init(&actions), 0);
    auto const destroy_actions = [](posix_spawn_file_actions_t* actions)
    {
        posix_spawn_file_actions_destroy(actions);
    };
    auto const cleanup = std::unique_ptr<posix_spawn_file_actions_t, decltype(destroy_actions)>{
        &actions, destroy_actions};
    ASSERT_EQ(posix_spawn_file_actions_adddup2(&actions, socket, STDIN_FILENO), 0);

    auto command = std::string{"test -S /proc/self/fd/0 && test ! -S \"/proc/self/fd/"} +
        std::to_string(socket) + "\"";
    char shell[] = "/bin/sh";
    char flag[] = "-c";
    char* args[]{shell, flag, command.data(), nullptr};
    pid_t child;
    ASSERT_EQ(posix_spawn(&child, shell, &actions, nullptr, args, environ), 0);
    int status{};
    ASSERT_EQ(waitpid(child, &status, 0), child);
    ASSERT_TRUE(WIFEXITED(status));
    EXPECT_EQ(WEXITSTATUS(status), 0);
}
