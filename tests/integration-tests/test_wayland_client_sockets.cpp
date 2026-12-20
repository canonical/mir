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

#include "src/server/frontend_wayland/wayland_connector.h"

#include <mir/fd.h>
#include <mir/frontend/session_authorizer.h>
#include <mir/frontend/session_credentials.h>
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
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <sys/socket.h>
#include <vector>

namespace mf = mir::frontend;
namespace mtf = mir_test_framework;

using namespace std::chrono_literals;
using namespace testing;

namespace
{
struct MockSessionAuthorizer : mf::SessionAuthorizer
{
    MOCK_METHOD(bool, connection_is_allowed, (mf::SessionCredentials const&), (override));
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
        constexpr auto inspection_extension = "test_client_socket_inspection";
        config->add_wayland_extension(
            inspection_extension,
            [this](wl_display* display, auto const& run_on_mainloop) -> std::shared_ptr<void>
            {
                server_display = display;
                run_on_wayland_mainloop = run_on_mainloop;
                return {};
            });
        config->set_wayland_extension_policy(inspection_extension, [](auto const&, auto) { return true; });
        connector = std::static_pointer_cast<mf::WaylandConnector>(config->the_wayland_connector());
    }

    void start_connector()
    {
        connector->start();
        started = true;
    }

    void destroy_connector()
    {
        if (connector)
        {
            if (started)
                connector->stop();
            started = false;
            run_on_wayland_mainloop = {};
            connector.reset();
        }

        config.reset();
        main_loop.reset();
    }

    void TearDown() override
    {
        destroy_connector();

        if (!runtime_dir.empty())
            std::filesystem::remove_all(runtime_dir);
    }

    std::filesystem::path runtime_dir;
    std::optional<mtf::TemporaryEnvironmentValue> runtime;
    std::optional<mtf::TemporaryEnvironmentValue> display;
    // Configuration caches the main loop weakly, while observers borrow its executor.
    std::shared_ptr<mir::MainLoop> main_loop;
    std::unique_ptr<AuthorizedServerConfiguration> config;
    std::shared_ptr<mf::WaylandConnector> connector;
    bool started = false;
    wl_display* server_display = nullptr;
    std::function<void(std::function<void()>&&)> run_on_wayland_mainloop;
};
}

TEST_F(WaylandClientSockets, both_overloads_return_close_on_exec_sockets)
{
    ASSERT_NE(server_display, nullptr);
    ASSERT_TRUE(run_on_wayland_mainloop);
    EXPECT_CALL(*config->authorizer, connection_is_allowed(_)).Times(2).WillRepeatedly(Return(true));
    start_connector();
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
    run_on_wayland_mainloop(
        [checked, display = server_display]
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

TEST_F(WaylandClientSockets, closing_an_unstarted_connector_closes_queued_socket)
{
    mir::Fd const peer{connector->client_socket_fd()};
    ASSERT_NE(peer, mir::Fd::invalid);

    // No dispatch thread was started, so the client creation work is still queued.
    destroy_connector();

    char byte{};
    EXPECT_EQ(recv(peer, &byte, sizeof byte, MSG_DONTWAIT), 0);
}
