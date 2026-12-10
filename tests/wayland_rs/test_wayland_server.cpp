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

#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace mrs = mir::wayland_rs;

using namespace testing;

namespace
{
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

    /// Run `server` on a new thread, until it is stopped in `TearDown`.
    void start(mrs::WaylandServer& server)
    {
        running.push_back(&server);
        threads.emplace_back(
            [&server]
            {
                server.run(
                    nullptr,
                    std::make_unique<mrs::test::StubNotificationHandler>(),
                    std::make_unique<mrs::WaylandExecutor>(server));
            });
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
