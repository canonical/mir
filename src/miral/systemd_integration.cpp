/*
 * Copyright © Canonical Ltd.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 or 3 as
 * published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include <miral/systemd_integration.h>

#include <mir/log.h>
#include <mir/main_loop.h>
#include <mir/options/option.h>
#include <mir/server.h>

#include <gio/gio.h>
#include <systemd/sd-daemon.h>

miral::SystemdIntegration::SystemdIntegration()
{
}

miral::SystemdIntegration::~SystemdIntegration() = default;

void miral::SystemdIntegration::operator()(mir::Server& server) const
{
    static char const* const option = "systemd";
    server.add_configuration_option(option, "perform initialisation appropriate for running as a systemd service", false);

    server.add_init_callback([&]
    {
        if (server.get_options()->is_set(option))
        {
            server.the_main_loop()->enqueue(this, [this, &server]
            {
                notify_started(server);
            });
        }
    });
}

void miral::SystemdIntegration::notify_started(mir::Server& server) const
{
    std::unique_ptr<GDBusConnection, decltype(&g_object_unref)> session_bus{g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr), &g_object_unref};
    if (session_bus)
    {
        static char const* const dest = "org.freedesktop.systemd1";
        static char const* const object_path = "/org/freedesktop/systemd1";
        static char const* const interface_name = "org.freedesktop.systemd1.Manager";
        static char const* const method_name = "SetEnvironment";
        GVariantBuilder builder{};

        g_variant_builder_init(&builder, G_VARIANT_TYPE("as"));
        std::vector<std::string> env;
        if (auto const wayland_display = server.wayland_display())
        {
            auto entry = "WAYLAND_DISPLAY=" + wayland_display.value();
            g_variant_builder_add(&builder, "s", entry.c_str());
        }
        if (auto const x11_display = server.x11_display())
        {
            auto entry = "DISPLAY=" + x11_display.value();
            g_variant_builder_add(&builder, "s", entry.c_str());
        }

        GError *error = nullptr;
        if (auto result = g_dbus_connection_call_sync(session_bus.get(),
                                                      dest,
                                                      object_path,
                                                      interface_name,
                                                      method_name,
                                                      g_variant_new("(@as)", g_variant_builder_end(&builder)),
                                                      nullptr,
                                                      G_DBUS_CALL_FLAGS_NONE,
                                                      -1,
                                                      nullptr,
                                                      &error))
        {
            g_variant_unref(result);
        }

        if (error)
        {
            mir::log_info("Dbus error=%s, dest=%s, object_path=%s, interface_name=%s, method_name=%s",
                          error->message, dest, object_path, interface_name, method_name);
            g_error_free(error);
        }
    }

    // Notify that the compositor has started after the environment
    // has been pushed to the user session.
    sd_notify(true, "READY=1\nSTATUS=Display server running...\n");
}
