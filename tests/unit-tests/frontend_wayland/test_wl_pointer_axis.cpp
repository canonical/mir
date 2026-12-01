/*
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

#include "src/server/frontend_wayland/wayland_connector.h"
#include "src/server/frontend_wayland/wl_pointer.h"
#include "src/server/frontend_wayland/wl_surface.h"

#include <mir/events/event_builders.h>
#include <mir/events/input_event.h>
#include <mir/events/pointer_event.h>
#include <mir_test_framework/stubbed_server_configuration.h>
#include <mir_test_framework/temporary_environment_value.h>

#include <gmock/gmock.h>
#include <wayland-client.h>

#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <string_view>
#include <vector>

namespace mf = mir::frontend;
namespace geom = mir::geometry;
namespace mtf = mir_test_framework;

using namespace std::chrono_literals;
using namespace testing;

namespace
{
class WlPointerAxis : public TestWithParam<uint32_t>
{
public:
    void SetUp() override
    {
        char path[] = "/tmp/mir-axis-XXXXXX";
        auto const directory = mkdtemp(path);
        ASSERT_NE(directory, nullptr);
        runtime_dir = directory;
    }

    void TearDown() override
    {
        if (!runtime_dir.empty())
            std::filesystem::remove_all(runtime_dir);
    }

    auto client_fd(std::shared_ptr<mf::WaylandConnector> const& connector) -> int
    {
        connector->start();
        return connector->client_socket_fd();
    }

    auto send_scroll(
        mf::WaylandConnector& connector,
        uint32_t pointer_id, uint32_t surface_id,
        MirPointerAxisSource source, mir::events::ScrollAxisV scroll) -> bool
    {
        auto done = std::make_shared<std::promise<bool>>();
        auto result = done->get_future();
        connector.run_on_wayland_display(
            [done, pointer_id, surface_id, source, scroll](wl_display* display)
            {
                auto const clients = wl_display_get_client_list(display);
                if (wl_list_empty(clients))
                {
                    done->set_value(false);
                    return;
                }
                auto const client = wl_client_from_link(clients->next);
                auto const pointer = static_cast<mf::WlPointer*>(
                    mir::wayland::Pointer::from(wl_client_get_object(client, pointer_id)));
                auto const surface = static_cast<mf::WlSurface*>(
                    mir::wayland::Surface::from(wl_client_get_object(client, surface_id)));
                if (!pointer || !surface)
                {
                    done->set_value(false);
                    return;
                }

                std::shared_ptr<MirEvent> event = mir::events::make_pointer_event(
                    MirInputDeviceId{1}, 100ms, 0, mir_pointer_action_motion, 0,
                    geom::PointF{}, {}, source, {}, scroll);
                auto const pointer_event = event->to_input()->to_pointer();
                pointer_event->set_local_position(geom::PointF{});
                pointer->event({event, pointer_event}, *surface);
                done->set_value(true);
            });
        return result.wait_for(5s) == std::future_status::ready && result.get();
    }

    std::filesystem::path runtime_dir;
    wl_seat* seat{};
    wl_compositor* compositor{};
    std::vector<std::pair<std::string_view, int>> events;

    static constexpr wl_registry_listener registry_listener{
        [](void* data, wl_registry* registry, uint32_t name, char const* interface, uint32_t)
        {
            auto& self = *static_cast<WlPointerAxis*>(data);
            if (std::string_view{interface} == wl_seat_interface.name)
                self.seat = static_cast<wl_seat*>(wl_registry_bind(registry, name, &wl_seat_interface, self.GetParam()));
            if (std::string_view{interface} == wl_compositor_interface.name)
                self.compositor = static_cast<wl_compositor*>(wl_registry_bind(registry, name, &wl_compositor_interface, 1));
        },
        [](void*, wl_registry*, uint32_t) {}};

    static constexpr wl_pointer_listener pointer_listener{
        .enter = [](void*, wl_pointer*, uint32_t, wl_surface*, wl_fixed_t, wl_fixed_t) {},
        .leave = [](void*, wl_pointer*, uint32_t, wl_surface*) {},
        .motion = [](void*, wl_pointer*, uint32_t, wl_fixed_t, wl_fixed_t) {},
        .button = [](void*, wl_pointer*, uint32_t, uint32_t, uint32_t, uint32_t) {},
        .axis = [](void* data, wl_pointer*, uint32_t, uint32_t axis, wl_fixed_t value)
        {
            EXPECT_EQ(axis, WL_POINTER_AXIS_VERTICAL_SCROLL);
            static_cast<WlPointerAxis*>(data)->events.emplace_back("axis", wl_fixed_to_int(value));
        },
        .frame = [](void* data, wl_pointer*)
        {
            static_cast<WlPointerAxis*>(data)->events.emplace_back("frame", 0);
        },
        .axis_source = [](void* data, wl_pointer*, uint32_t source)
        {
            static_cast<WlPointerAxis*>(data)->events.emplace_back("source", source);
        },
        .axis_stop = [](void* data, wl_pointer*, uint32_t, uint32_t axis)
        {
            static_cast<WlPointerAxis*>(data)->events.emplace_back("stop", axis);
        },
        .axis_discrete = [](void* data, wl_pointer*, uint32_t axis, int32_t value)
        {
            EXPECT_EQ(axis, WL_POINTER_AXIS_VERTICAL_SCROLL);
            static_cast<WlPointerAxis*>(data)->events.emplace_back("discrete", value);
        },
        .axis_value120 = [](void* data, wl_pointer*, uint32_t axis, int32_t value)
        {
            EXPECT_EQ(axis, WL_POINTER_AXIS_VERTICAL_SCROLL);
            static_cast<WlPointerAxis*>(data)->events.emplace_back("value120", value);
        },
        .axis_relative_direction = [](void*, wl_pointer*, uint32_t, uint32_t) {}};
};
}

TEST_P(WlPointerAxis, preserves_scroll_information_at_each_pointer_version)
{
    mtf::TemporaryEnvironmentValue const runtime{"XDG_RUNTIME_DIR", runtime_dir.c_str()};
    mtf::TemporaryEnvironmentValue const display_name{"WAYLAND_DISPLAY", "wayland-test"};
    mtf::StubbedServerConfiguration config;
    auto const main_loop = config.the_main_loop();
    auto const connector = std::static_pointer_cast<mf::WaylandConnector>(config.the_wayland_connector());

    std::unique_ptr<wl_display, decltype(&wl_display_disconnect)> const display{
        wl_display_connect_to_fd(client_fd(connector)), &wl_display_disconnect};
    ASSERT_NE(display, nullptr);
    std::unique_ptr<wl_registry, decltype(&wl_registry_destroy)> const registry{
        wl_display_get_registry(display.get()), &wl_registry_destroy};
    ASSERT_EQ(wl_registry_add_listener(registry.get(), &registry_listener, this), 0);
    ASSERT_GE(wl_display_roundtrip(display.get()), 0);
    ASSERT_NE(seat, nullptr);
    ASSERT_NE(compositor, nullptr);
    std::unique_ptr<wl_seat, decltype(&wl_seat_destroy)> const seat_guard{seat, &wl_seat_destroy};
    std::unique_ptr<wl_compositor, decltype(&wl_compositor_destroy)> const compositor_guard{
        compositor, &wl_compositor_destroy};
    std::unique_ptr<wl_pointer, decltype(&wl_pointer_destroy)> const pointer{
        wl_seat_get_pointer(seat), &wl_pointer_destroy};
    std::unique_ptr<wl_surface, decltype(&wl_surface_destroy)> const surface{
        wl_compositor_create_surface(compositor), &wl_surface_destroy};
    ASSERT_EQ(wl_pointer_add_listener(pointer.get(), &pointer_listener, this), 0);
    ASSERT_GE(wl_display_roundtrip(display.get()), 0);

    auto const pointer_id = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(pointer.get()));
    auto const surface_id = wl_proxy_get_id(reinterpret_cast<wl_proxy*>(surface.get()));
    using Event = std::pair<std::string_view, int>;
    auto const version = GetParam();
    auto const check_scroll = [&](MirPointerAxisSource source, mir::events::ScrollAxisV scroll,
                                  std::vector<Event> const& expected)
    {
        ASSERT_TRUE(send_scroll(*connector, pointer_id, surface_id, source, scroll));
        ASSERT_GE(wl_display_roundtrip(display.get()), 0);
        EXPECT_THAT(events, ElementsAreArray(expected));
        events.clear();
    };

    for (auto const value120 : {0, 30})
    {
        std::vector<Event> expected;
        if (version >= 8)
            expected.emplace_back("value120", value120 == 0 ? -240 : value120);
        else if (version >= 5)
            expected.emplace_back("discrete", -2);
        expected.emplace_back("axis", -4);
        if (version >= 5)
        {
            expected.emplace_back("source", WL_POINTER_AXIS_SOURCE_WHEEL);
            expected.emplace_back("frame", 0);
        }
        check_scroll(mir_pointer_axis_source_wheel, {geom::DeltaYF{-4}, geom::DeltaY{-2},
                     geom::DeltaY{value120}, false}, expected);
    }

    std::vector<Event> discrete_only;
    if (version >= 5)
    {
        discrete_only = {{version >= 8 ? "value120" : "discrete", version >= 8 ? -120 : -1},
                         {"axis", 0}, {"source", WL_POINTER_AXIS_SOURCE_WHEEL}, {"frame", 0}};
    }
    check_scroll(mir_pointer_axis_source_wheel, {{}, geom::DeltaY{-1}, {}, false}, discrete_only);

    std::vector<Event> continuous{{"axis", 3}};
    if (version >= 5)
    {
        continuous.emplace_back("stop", WL_POINTER_AXIS_VERTICAL_SCROLL);
        continuous.emplace_back("source", WL_POINTER_AXIS_SOURCE_FINGER);
        continuous.emplace_back("frame", 0);
    }
    check_scroll(mir_pointer_axis_source_finger, {geom::DeltaYF{3}, {}, {}, true}, continuous);
    connector->stop();
}

INSTANTIATE_TEST_SUITE_P(ProtocolVersions, WlPointerAxis, Values(4, 5, 7, 8, 9));
