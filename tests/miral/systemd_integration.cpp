/*
 * Copyright © Canonical Ltd.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 3,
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

#include "gmock/gmock.h"
#include <glib.h>
#include <miral/systemd_integration.h>
#include <miral/test_display_server.h>
#include <mir/server.h>
#include <mir/test/spin_wait.h>
#include <mir_test_framework/temporary_environment_value.h>

#include <exception>
#include <functional>
#include <future>
#include <memory>
#include <thread>

#include <gio/gio.h>
#include <gmock/gmock.h>
#include <gtest/gtest.h>

using namespace std::chrono_literals;
using namespace testing;

namespace mtf = mir_test_framework;

namespace
{
class FakeSystemd
{
public:
    FakeSystemd(std::string const& session_bus_address) :
        service_thread{std::bind_front(&FakeSystemd::service_main, this), session_bus_address}
    {
        // Wait for the service thread to start up, and report any errors
        service_startup.get_future().get();
    }

    auto environment() -> std::vector<std::string>
    {
        std::lock_guard lock{mutex};
        return environment_;
    }

private:
    void service_main(std::stop_token stop_token, std::string const session_bus_address)
    {
        // Use a separate GLib main loop for this thread that will
        // stop on request.
        g_autoptr(GMainContext) main_context{g_main_context_new()};
        g_autoptr(GMainContextPusher) pusher{g_main_context_pusher_new(main_context)};
        g_autoptr(GMainLoop) main_loop{g_main_loop_new(main_context, false)};
        std::stop_callback stop_callback{stop_token, [&main_loop] { g_main_loop_quit(main_loop); }};

        // Connect to the test session bus
        g_autoptr(GError) error = nullptr;
        g_autoptr(GDBusConnection) session_bus{g_dbus_connection_new_for_address_sync(
            session_bus_address.c_str(),
            static_cast<GDBusConnectionFlags>(
                G_DBUS_CONNECTION_FLAGS_AUTHENTICATION_CLIENT | G_DBUS_CONNECTION_FLAGS_MESSAGE_BUS_CONNECTION),
            nullptr,
            nullptr,
            &error)};
        if (!session_bus)
        {
            service_startup.set_exception(std::make_exception_ptr(std::runtime_error{error->message}));
            return;
        }

        // Register a service on the D-Bus connection
        g_autoptr(GDBusNodeInfo) info{g_dbus_node_info_new_for_xml(
            "<node>"
            "  <interface name='org.freedesktop.systemd1.Manager'>"
            "    <method name='SetEnvironment'>"
            "      <arg type='as' direction='in'/>"
            "    </method>"
            "  </interface>"
            "</node>",
            &error)};
        if (!info)
        {
            service_startup.set_exception(std::make_exception_ptr(std::runtime_error{error->message}));
            return;
        }
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
        GDBusInterfaceVTable iface_vtable = {
            .method_call = &FakeSystemd::method_call,
        };
#pragma GCC diagnostic pop
        auto object_id = g_dbus_connection_register_object(
            session_bus,
            "/org/freedesktop/systemd1",
            g_dbus_node_info_lookup_interface(info, "org.freedesktop.systemd1.Manager"),
            &iface_vtable,
            this,
            nullptr,
            &error);
        if (object_id == 0)
        {
            service_startup.set_exception(std::make_exception_ptr(std::runtime_error{error->message}));
            return;
        }
        auto name_owner_id = g_bus_own_name_on_connection(
            session_bus,
            "org.freedesktop.systemd1",
            G_BUS_NAME_OWNER_FLAGS_DO_NOT_QUEUE,
            [](GDBusConnection*, char const*, void* user_data)
            {
                auto self = static_cast<FakeSystemd*>(user_data);
                self->service_startup.set_value();
            },
            [](GDBusConnection*, char const*, void* user_data)
            {
                auto self = static_cast<FakeSystemd*>(user_data);
                self->service_startup.set_exception(
                    std::make_exception_ptr(std::runtime_error{"Could not acquire D-Bus name"}));
            },
            this,
            nullptr);

        // Run the main loop
        g_main_loop_run(main_loop);

        g_bus_unown_name(name_owner_id);
        g_dbus_connection_unregister_object(session_bus, object_id);
    }

    static void method_call(
        [[maybe_unused]] GDBusConnection* connection,
        [[maybe_unused]] char const* sender,
        [[maybe_unused]] char const* object_path,
        [[maybe_unused]] char const* interface,
        [[maybe_unused]] char const* method_name,
        GVariant* parameters,
        GDBusMethodInvocation* invocation,
        void* user_data)
    {
        auto self = static_cast<FakeSystemd*>(user_data);

        g_autofree char const** env = nullptr;
        g_variant_get(parameters, "(^a&s)", &env);
        std::lock_guard lock{self->mutex};
        for (int i = 0; env[i] != nullptr; i++)
        {
            self->environment_.push_back(env[i]);
        }
        g_dbus_method_invocation_return_value(invocation, nullptr);
    }

    std::promise<void> service_startup;
    std::jthread service_thread;

    std::mutex mutex;
    std::vector<std::string> environment_;
};

struct SystemdIntegration : Test
{
    SystemdIntegration() : test_bus{g_test_dbus_new(G_TEST_DBUS_NONE), &g_object_unref} {}

    void SetUp() override
    {
        {
            // GTestDBus clobbers XDG_RUNTIME_DIR, so preserve it
            mtf::TemporaryEnvironmentValue xdg_runtime_dir{"XDG_RUNTIME_DIR", ""};
            g_test_dbus_up(test_bus.get());
        }
        sysd = std::make_unique<FakeSystemd>(g_test_dbus_get_bus_address(test_bus.get()));
        Test::SetUp();
    }

    void TearDown() override
    {
        Test::TearDown();
        if (server)
        {
            server->stop_server();
        }
        sysd.reset();
        {
            // GTestDBus clobbers XDG_RUNTIME_DIR, so preserve it
            mtf::TemporaryEnvironmentValue xdg_runtime_dir{"XDG_RUNTIME_DIR", ""};
            g_test_dbus_down(test_bus.get());
        }
    }

    std::unique_ptr<GTestDBus, decltype(&g_object_unref)> test_bus;
    std::unique_ptr<FakeSystemd> sysd;
    std::unique_ptr<miral::TestDisplayServer> server;
};
}

TEST_F(SystemdIntegration, environment_not_published_without_command_line_option)
{
    server = std::make_unique<miral::TestDisplayServer>();
    miral::SystemdIntegration integration;
    server->add_server_init(integration);
    server->start_server();

    std::this_thread::sleep_for(100ms);
    auto const env = sysd->environment();
    EXPECT_THAT(env, IsEmpty());
}

TEST_F(SystemdIntegration, environment_published_with_command_line_option)
{
    int const argc = 2;
    static char const* argv[argc] = {"argv0", "--systemd=1"};
    server = std::make_unique<miral::TestDisplayServer>(argc, argv);

    miral::SystemdIntegration integration;
    server->add_server_init(integration);
    server->start_server();

    // TODO: If we had a fake of the sd_notify server side,
    // it'd make sense to wait on that instead.
    mir::test::spin_wait_for_condition_or_timeout([&] { return !sysd->environment().empty(); }, 100ms);
    auto const env = sysd->environment();
    EXPECT_THAT(env, Not(IsEmpty()));
    EXPECT_THAT(env, Contains(testing::StartsWith("WAYLAND_DISPLAY=wayland-")));
}
