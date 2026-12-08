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

#include <set>
#include <string>

namespace mrs = mir::wayland_rs;

using namespace testing;

namespace
{
class GlobalsTest : public mrs::test::RunningWaylandServerTest
{
public:
    /// The interfaces of the globals the server advertises to a new client.
    auto advertised_interfaces() -> std::set<std::string>
    {
        auto const display = wl_display_connect(socket.c_str());
        if (!display)
            throw std::runtime_error{"Failed to connect to the Wayland server"};

        std::set<std::string> interfaces;
        static wl_registry_listener const listener{
            [](void* data, wl_registry*, uint32_t, char const* interface, uint32_t)
            {
                static_cast<std::set<std::string>*>(data)->insert(interface);
            },
            [](void*, wl_registry*, uint32_t) {}};

        auto const registry = wl_display_get_registry(display);
        wl_registry_add_listener(registry, &listener, &interfaces);
        auto const result = wl_display_roundtrip(display);
        wl_registry_destroy(registry);
        wl_display_disconnect(display);

        if (result < 0)
            throw std::runtime_error{"Roundtrip with the Wayland server failed"};
        return interfaces;
    }
};
}

// The server is run without a GlobalFactory, so has nothing to bind its
// globals to.
TEST_F(GlobalsTest, without_a_global_factory_only_natively_implemented_globals_are_advertised)
{
    EXPECT_THAT(advertised_interfaces(), ElementsAre("wl_fixes"));
}
