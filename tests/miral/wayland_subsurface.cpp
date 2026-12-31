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

#include <miral/test_server.h>

#include <miral/internal_client.h>

#include <mir/test/signal.h>

#include <wayland-client.h>

#include <chrono>
#include <functional>
#include <string_view>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

using namespace testing;

namespace mir::wayland
{
extern struct wl_interface const wl_compositor_interface_data;
extern struct wl_interface const wl_surface_interface_data;
extern struct wl_interface const wl_subcompositor_interface_data;
extern struct wl_interface const wl_subsurface_interface_data;
}

namespace
{
auto constexpr client_completion_timeout = std::chrono::seconds{6};

/// Request opcodes, from the wayland protocol definition.
enum : uint32_t
{
    compositor_create_surface = 0,
    subcompositor_get_subsurface = 1,
    subsurface_destroy = 0,
    subsurface_place_above = 2,
    subsurface_place_below = 3,
};

/// Adapts a callable into the pair of callbacks miral::InternalClientLauncher expects.
class WaylandClient
{
public:
    void operator()(struct wl_display* display) { code(display); }

    void operator()(std::weak_ptr<mir::scene::Session> const&) {}

    std::function<void(struct wl_display*)> code{[](auto) {}};
};

/// A parent surface and the means to give it subsurfaces.
struct SubsurfaceClient
{
    void connect(wl_display* display)
    {
        this->display = display;
        auto* const registry = wl_display_get_registry(display);
        wl_registry_add_listener(registry, &registry_listener, this);
        wl_display_roundtrip(display);
    }

    auto create_surface() -> wl_proxy*
    {
        return wl_proxy_marshal_constructor(
            compositor, compositor_create_surface, &mir::wayland::wl_surface_interface_data, nullptr);
    }

    auto create_subsurface(wl_proxy* surface, wl_proxy* parent) -> wl_proxy*
    {
        return wl_proxy_marshal_constructor(
            subcompositor,
            subcompositor_get_subsurface,
            &mir::wayland::wl_subsurface_interface_data,
            nullptr,
            surface,
            parent);
    }

    static void destroy_subsurface(wl_proxy* subsurface)
    {
        wl_proxy_marshal(subsurface, subsurface_destroy);
        wl_proxy_destroy(subsurface);
    }

    static void commit(wl_proxy* surface)
    {
        wl_surface_commit(reinterpret_cast<wl_surface*>(surface));
    }

    static void new_global(void* data, wl_registry* registry, uint32_t id, char const* interface, uint32_t)
    {
        auto* const self = static_cast<SubsurfaceClient*>(data);

        auto bind = [&](wl_interface const& iface, wl_proxy*& out)
        {
            if (std::string_view(interface) == std::string_view(iface.name))
                out = static_cast<wl_proxy*>(wl_registry_bind(registry, id, &iface, 1));
        };

        bind(mir::wayland::wl_compositor_interface_data, self->compositor);
        bind(mir::wayland::wl_subcompositor_interface_data, self->subcompositor);
    }

    static void global_remove(void*, wl_registry*, uint32_t) {}

    static wl_registry_listener constexpr registry_listener{&new_global, &global_remove};

    wl_display* display{nullptr};
    wl_proxy* compositor{nullptr};
    wl_proxy* subcompositor{nullptr};
};

wl_registry_listener constexpr SubsurfaceClient::registry_listener;

struct WaylandSubsurface : miral::TestServer
{
    WaylandSubsurface()
    {
        start_server_in_setup = false;
        add_server_init(launcher);
    }

    void run(std::function<void(SubsurfaceClient&)>&& scenario)
    {
        mir::test::Signal done;

        client.code = [&](wl_display* display)
        {
            SubsurfaceClient subsurface_client;
            subsurface_client.connect(display);
            scenario(subsurface_client);
            done.raise();
        };

        launcher.launch(client);
        EXPECT_TRUE(done.wait_for(client_completion_timeout));
    }

private:
    miral::InternalClientLauncher launcher;
    WaylandClient client;
};
}

// A reorder is held back until the parent commits, so a subsurface destroyed in between
// must also be dropped from the pending order. Regression test for
// https://github.com/canonical/mir/issues/5457
TEST_F(WaylandSubsurface, parent_commit_after_destroying_a_reordered_subsurface_is_safe)
{
    start_server();

    for (auto const request : {subsurface_place_above, subsurface_place_below})
    {
        int result{-1};

        run([&](SubsurfaceClient& client)
            {
                auto* const parent = client.create_surface();
                auto* const subsurface = client.create_subsurface(client.create_surface(), parent);

                wl_proxy_marshal(subsurface, request, parent);
                client.destroy_subsurface(subsurface);
                client.commit(parent);

                result = wl_display_roundtrip(client.display);
            });

        EXPECT_THAT(result, Ge(0));
    }
}

TEST_F(WaylandSubsurface, destroying_a_reordered_subsurface_keeps_its_siblings_usable)
{
    start_server();

    int result{-1};

    run([&](SubsurfaceClient& client)
        {
            auto* const parent = client.create_surface();
            auto* const first = client.create_subsurface(client.create_surface(), parent);
            auto* const second = client.create_subsurface(client.create_surface(), parent);

            wl_proxy_marshal(second, subsurface_place_below, parent);
            client.destroy_subsurface(first);
            client.commit(parent);

            wl_proxy_marshal(second, subsurface_place_above, parent);
            client.commit(parent);

            result = wl_display_roundtrip(client.display);
        });

    EXPECT_THAT(result, Ge(0));
}
