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

#include "wayland_rs_server_test.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <wayland-client.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <filesystem>
#include <future>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace mrs = mir::wayland_rs;

using namespace testing;
using namespace std::chrono_literals;

namespace
{
struct ClientCounts
{
    std::atomic<int> added{0};
    std::atomic<int> removed{0};
};

class CountingNotificationHandler : public mrs::WaylandServerNotificationHandler
{
public:
    explicit CountingNotificationHandler(ClientCounts& counts) :
        counts{counts}
    {
    }

    void client_added(rust::Box<mrs::WaylandClient>) override { ++counts.added; }
    void client_removed(rust::Box<mrs::WaylandClientId>) override { ++counts.removed; }

private:
    ClientCounts& counts;
};

/// Keeps the `WaylandClient` of each client the server adds.
class CapturingNotificationHandler : public mrs::WaylandServerNotificationHandler
{
public:
    void client_added(rust::Box<mrs::WaylandClient> client) override
    {
        std::lock_guard lock{mutex};
        clients.push_back(std::move(client));
        changed.notify_all();
    }

    void client_removed(rust::Box<mrs::WaylandClientId>) override
    {
        std::lock_guard lock{mutex};
        ++removed;
        changed.notify_all();
    }

    /// Wait for the first client to be added, and return it.
    auto first_client() -> mrs::WaylandClient const&
    {
        std::unique_lock lock{mutex};
        if (!changed.wait_for(lock, 5s, [this] { return !clients.empty(); }))
            throw std::runtime_error{"No client was added"};
        return *clients.front();
    }

    auto wait_for_removed(int count) -> bool
    {
        std::unique_lock lock{mutex};
        return changed.wait_for(lock, 5s, [&] { return removed >= count; });
    }

private:
    std::mutex mutex;
    std::condition_variable changed;
    std::vector<rust::Box<mrs::WaylandClient>> clients;
    int removed{0};
};

/// A test fixture for exercising the `WaylandServer` lifecycle directly, in a
/// private temporary XDG_RUNTIME_DIR.
class WaylandServerTest : public Test
{
public:
    void SetUp() override
    {
        runtime_dir = mrs::test::make_temp_runtime_dir();
        xdg_runtime_dir.emplace("XDG_RUNTIME_DIR", runtime_dir.c_str());
    }

    void TearDown() override
    {
        for (auto& server : running)
            server->stop();
        for (auto& thread : threads)
            thread.join();
        servers.clear();

        xdg_runtime_dir.reset();
        std::error_code ec;
        std::filesystem::remove_all(runtime_dir, ec);
    }

    auto create_server() -> mrs::WaylandServer&
    {
        servers.push_back(std::make_unique<rust::Box<mrs::WaylandServer>>(mrs::create_wayland_server()));
        return **servers.back();
    }

    /// Run `server` on a new thread, until it is stopped (by `TearDown` if not
    /// before). Returns a future that becomes ready when `run` returns.
    auto start(
        mrs::WaylandServer& server,
        std::unique_ptr<mrs::WaylandServerNotificationHandler> notification_handler =
            std::make_unique<mrs::test::StubNotificationHandler>()) -> std::future<void>
    {
        auto executor_owned = std::make_unique<mrs::WaylandExecutor>(server);
        executor = executor_owned.get();

        std::promise<void> finished;
        auto result = finished.get_future();
        running.push_back(&server);
        threads.emplace_back(
            [&server,
             notification_handler = std::move(notification_handler),
             executor = std::move(executor_owned),
             finished = std::move(finished)]() mutable
            {
                server.run(nullptr, std::move(notification_handler), std::move(executor));
                finished.set_value();
            });
        return result;
    }

    /// Spawn work on the executor of the most recently started server,
    /// returning a future that becomes ready once it has run.
    auto spawn_work() -> std::future<void>
    {
        auto ran = std::make_shared<std::promise<void>>();
        executor->spawn([ran] { ran->set_value(); });
        return ran->get_future();
    }

    auto socket_path(std::string const& name) const -> std::filesystem::path
    {
        return std::filesystem::path{runtime_dir} / name;
    }

    std::string runtime_dir;
    std::optional<mir_test_framework::TemporaryEnvironmentValue> xdg_runtime_dir;
    std::vector<std::unique_ptr<rust::Box<mrs::WaylandServer>>> servers;
    std::vector<mrs::WaylandServer*> running;
    std::vector<std::thread> threads;
    mir::Executor* executor{nullptr};
};

auto const socket_name = "mir-wayland-rs-test-socket";
}

TEST_F(WaylandServerTest, bind_socket_creates_the_socket_immediately)
{
    create_server().bind_socket(socket_name);

    EXPECT_TRUE(std::filesystem::exists(socket_path(socket_name)));
}

TEST_F(WaylandServerTest, client_connecting_before_run_is_served_once_running)
{
    auto& server = create_server();
    server.bind_socket(socket_name);

    auto const display = wl_display_connect(socket_name);
    ASSERT_THAT(display, NotNull());

    start(server);

    EXPECT_THAT(wl_display_roundtrip(display), Ge(0));
    wl_display_disconnect(display);
}

TEST_F(WaylandServerTest, bind_socket_throws_if_the_socket_is_in_use)
{
    create_server().bind_socket(socket_name);

    EXPECT_THROW(create_server().bind_socket(socket_name), rust::Error);
}

TEST_F(WaylandServerTest, bind_socket_auto_binds_a_wayland_socket)
{
    auto const name = std::string{create_server().bind_socket_auto()};

    EXPECT_THAT(name, MatchesRegex("wayland-[0-9]+"));
    EXPECT_TRUE(std::filesystem::exists(socket_path(name)));
}

TEST_F(WaylandServerTest, bind_socket_auto_skips_sockets_in_use)
{
    auto const first = std::string{create_server().bind_socket_auto()};
    auto const second = std::string{create_server().bind_socket_auto()};

    EXPECT_THAT(second, Ne(first));
}

TEST_F(WaylandServerTest, stop_before_run_makes_run_return_without_dispatching)
{
    auto& server = create_server();
    server.stop();

    auto const finished = start(server);

    EXPECT_THAT(finished.wait_for(5s), Eq(std::future_status::ready));
}

TEST_F(WaylandServerTest, pause_defers_work_until_resume)
{
    auto& server = create_server();
    start(server);
    ASSERT_THAT(spawn_work().wait_for(5s), Eq(std::future_status::ready));

    server.pause();
    auto const work = spawn_work();

    EXPECT_THAT(work.wait_for(100ms), Eq(std::future_status::timeout));

    server.resume();

    EXPECT_THAT(work.wait_for(5s), Eq(std::future_status::ready));
}

TEST_F(WaylandServerTest, stop_while_paused_makes_run_return)
{
    auto& server = create_server();
    auto const finished = start(server);
    ASSERT_THAT(spawn_work().wait_for(5s), Eq(std::future_status::ready));
    server.pause();

    server.stop();

    EXPECT_THAT(finished.wait_for(5s), Eq(std::future_status::ready));
}

TEST_F(WaylandServerTest, pause_returns_once_run_has_returned)
{
    auto& server = create_server();
    auto const finished = start(server);
    server.stop();
    ASSERT_THAT(finished.wait_for(5s), Eq(std::future_status::ready));

    auto const paused = std::async(std::launch::async, [&] { server.pause(); });

    EXPECT_THAT(paused.wait_for(5s), Eq(std::future_status::ready));
}

TEST_F(WaylandServerTest, client_connection_survives_pause_and_resume)
{
    auto& server = create_server();
    server.bind_socket(socket_name);
    start(server);
    auto const display = wl_display_connect(socket_name);
    ASSERT_THAT(display, NotNull());
    ASSERT_THAT(wl_display_roundtrip(display), Ge(0));

    server.pause();
    server.resume();

    EXPECT_THAT(wl_display_roundtrip(display), Ge(0));
    wl_display_disconnect(display);
}

TEST_F(WaylandServerTest, running_and_stopping_a_server_does_not_leak_file_descriptors)
{
    auto const open_fds = []
    {
        return std::distance(
            std::filesystem::directory_iterator{"/proc/self/fd"},
            std::filesystem::directory_iterator{});
    };

    auto const run_and_stop_server = [&]
    {
        auto server = mrs::create_wayland_server();
        std::thread thread{
            [&]
            {
                server->run(
                    nullptr,
                    std::make_unique<mrs::test::StubNotificationHandler>(),
                    std::make_unique<mrs::WaylandExecutor>(*server));
            }};
        server->stop();
        thread.join();
    };

    // The first run may allocate fds that are reused afterwards.
    run_and_stop_server();
    auto const fds_before = open_fds();

    for (int i = 0; i != 10; ++i)
        run_and_stop_server();

    EXPECT_THAT(open_fds(), Eq(fds_before));
}

TEST_F(WaylandServerTest, stopping_the_server_disconnects_remaining_clients)
{
    ClientCounts counts;
    auto& server = create_server();
    server.bind_socket(socket_name);
    auto const finished = start(server, std::make_unique<CountingNotificationHandler>(counts));
    auto const display = wl_display_connect(socket_name);
    ASSERT_THAT(display, NotNull());
    ASSERT_THAT(wl_display_roundtrip(display), Ge(0));

    server.stop();
    ASSERT_THAT(finished.wait_for(5s), Eq(std::future_status::ready));

    EXPECT_THAT(counts.removed.load(), Eq(1));
    EXPECT_THAT(wl_display_roundtrip(display), Eq(-1));
    wl_display_disconnect(display);
}

TEST_F(WaylandServerTest, client_is_disconnected_once_its_connection_closes)
{
    auto handler_owned = std::make_unique<CapturingNotificationHandler>();
    auto& handler = *handler_owned;
    auto& server = create_server();
    server.bind_socket(socket_name);
    start(server, std::move(handler_owned));
    auto const display = wl_display_connect(socket_name);
    ASSERT_THAT(display, NotNull());
    ASSERT_THAT(wl_display_roundtrip(display), Ge(0));
    auto const& client = handler.first_client();

    EXPECT_FALSE(client.is_disconnected());

    wl_display_disconnect(display);
    ASSERT_TRUE(handler.wait_for_removed(1));

    EXPECT_TRUE(client.is_disconnected());
}
