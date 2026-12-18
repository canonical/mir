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
#include <filesystem>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace mrs = mir::wayland_rs;

using namespace testing;
using namespace std::chrono_literals;

namespace
{
class RemovedClientCounter : public mrs::WaylandServerNotificationHandler
{
public:
    explicit RemovedClientCounter(std::atomic<int>& removed) :
        removed{removed}
    {
    }

    void client_added(rust::Box<mrs::WaylandClient>) override {}
    void client_removed(rust::Box<mrs::WaylandClientId>) override { ++removed; }

private:
    std::atomic<int>& removed;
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
        if (!prepared_executor)
            prepare_executor(server);

        auto executor_owned = std::move(prepared_executor);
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

    /// Create the executor that the next `start(server)` runs with, so that
    /// work can be queued before `run` is entered.
    auto prepare_executor(mrs::WaylandServer& server) -> mir::Executor&
    {
        prepared_executor = std::make_unique<mrs::WaylandExecutor>(server);
        executor = prepared_executor.get();
        return *executor;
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
    std::unique_ptr<mrs::WaylandExecutor> prepared_executor;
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

TEST_F(WaylandServerTest, run_throws_if_no_socket_is_bound)
{
    auto& server = create_server();

    EXPECT_THROW(
        server.run(
            nullptr,
            std::make_unique<mrs::test::StubNotificationHandler>(),
            std::make_unique<mrs::WaylandExecutor>(server)),
        rust::Error);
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
    server.bind_socket_auto();
    auto const work_ran = std::make_shared<std::atomic<bool>>(false);
    prepare_executor(server).spawn([work_ran] { *work_ran = true; });
    server.stop();

    auto const finished = start(server);

    ASSERT_THAT(finished.wait_for(5s), Eq(std::future_status::ready));
    EXPECT_FALSE(*work_ran);
}

TEST_F(WaylandServerTest, pause_defers_work_until_resume)
{
    auto& server = create_server();
    server.bind_socket_auto();
    start(server);
    ASSERT_THAT(spawn_work().wait_for(5s), Eq(std::future_status::ready));

    server.pause();
    auto const work = spawn_work();

    EXPECT_THAT(work.wait_for(100ms), Eq(std::future_status::timeout));

    server.resume();

    EXPECT_THAT(work.wait_for(5s), Eq(std::future_status::ready));
}

TEST_F(WaylandServerTest, resume_releases_a_pause_waiting_on_a_busy_loop)
{
    auto& server = create_server();
    server.bind_socket_auto();
    start(server);
    auto const entered = std::make_shared<std::promise<void>>();
    auto const release = std::make_shared<std::promise<void>>();
    executor->spawn(
        [entered, released = release->get_future().share()]
        {
            entered->set_value();
            released.wait();
        });
    EXPECT_THAT(entered->get_future().wait_for(5s), Eq(std::future_status::ready));

    auto const paused = std::async(std::launch::async, [&] { server.pause(); });
    // Let pause() start waiting before resume(). The test passes either way,
    // but this ordering is the one that used to strand pause().
    std::this_thread::sleep_for(100ms);
    server.resume();
    release->set_value();

    EXPECT_THAT(paused.wait_for(5s), Eq(std::future_status::ready));
    server.stop(); // Releases a stranded pause() so that a failure can't hang the test
}

TEST_F(WaylandServerTest, stop_while_paused_makes_run_return)
{
    auto& server = create_server();
    server.bind_socket_auto();
    auto const finished = start(server);
    ASSERT_THAT(spawn_work().wait_for(5s), Eq(std::future_status::ready));
    server.pause();

    server.stop();

    EXPECT_THAT(finished.wait_for(5s), Eq(std::future_status::ready));
}

TEST_F(WaylandServerTest, pause_returns_once_run_has_returned)
{
    auto& server = create_server();
    server.bind_socket_auto();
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
        server->bind_socket_auto();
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
    std::atomic<int> removed_clients{0};
    auto& server = create_server();
    server.bind_socket(socket_name);
    auto const finished = start(server, std::make_unique<RemovedClientCounter>(removed_clients));
    auto const display = wl_display_connect(socket_name);
    ASSERT_THAT(display, NotNull());
    ASSERT_THAT(wl_display_roundtrip(display), Ge(0));

    server.stop();
    ASSERT_THAT(finished.wait_for(5s), Eq(std::future_status::ready));

    EXPECT_THAT(removed_clients.load(), Eq(1));
    EXPECT_THAT(wl_display_roundtrip(display), Eq(-1));
    wl_display_disconnect(display);
}
