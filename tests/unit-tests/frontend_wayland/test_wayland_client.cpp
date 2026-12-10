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

// The WlPointerAxis tests below are licensed under GPL version 3.

#include "client.h"
#include "src/server/frontend_wayland/wayland_client.h"
#include "src/server/frontend_wayland/wayland_connector.h"
#include "src/server/frontend_wayland/wl_pointer.h"
#include "src/server/frontend_wayland/wl_surface.h"

#include <mir/events/event_builders.h>
#include <mir/events/input_event.h>
#include <mir/events/pointer_event.h>
#include <mir/raii.h>
#include <mir/scene/session.h>
#include <mir/shell/shell.h>
#include <mir/test/doubles/stub_session.h>
#include <mir/test/doubles/stub_shell.h>
#include <mir_test_framework/stubbed_server_configuration.h>
#include <mir_test_framework/temporary_environment_value.h>

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <rust/cxx.h>
#include <wayland-client.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <future>
#include <memory>
#include <optional>
#include <string_view>
#include <vector>

namespace mf = mir::frontend;
namespace geom = mir::geometry;
namespace mrs = mir::wayland_rs;
namespace ms = mir::scene;
namespace mev = mir::events;
namespace mtd = mir::test::doubles;
namespace mtf = mir_test_framework;

using namespace std::chrono_literals;
using namespace testing;

namespace
{
/// `mf::WaylandClient` only stores the raw client and hands it back from
/// `raw_client()`, so it is fine to back it with a `nullptr`.
auto empty_raw_client() -> mrs::RawWlClient { return rust::Box<mrs::WaylandClient>::from_raw(nullptr); }

auto make_event() -> std::shared_ptr<MirEvent const>
{
    return mev::make_key_event(
        MirInputDeviceId{0},
        std::chrono::nanoseconds{0},
        mir_keyboard_action_down,
        0,
        7,
        mir_input_event_modifier_none);
}

struct MockShell : mtd::StubShell
{
    MOCK_METHOD(void, close_session, (std::shared_ptr<ms::Session> const&), (override));
};

struct WaylandClientTest : Test
{
    std::shared_ptr<NiceMock<MockShell>> const shell = std::make_shared<NiceMock<MockShell>>();
    std::shared_ptr<ms::Session> const session = std::make_shared<mtd::StubSession>();
    mf::WaylandSerialSource const serial_source = std::make_shared<std::atomic<uint32_t>>(0);

    auto make_client(std::shared_ptr<ms::Session> client_session) -> std::unique_ptr<mf::WaylandClient>
    {
        return std::make_unique<mf::WaylandClient>(empty_raw_client(), std::move(client_session), shell, serial_source);
    }

    auto make_client() -> std::unique_ptr<mf::WaylandClient> { return make_client(session); }
};
}

TEST_F(WaylandClientTest, client_session_returns_constructed_session)
{
    auto const client = make_client();
    EXPECT_EQ(client->client_session(), session);
}

TEST_F(WaylandClientTest, is_not_being_destroyed_initially)
{
    auto const client = make_client();
    EXPECT_FALSE(client->is_being_destroyed());
}

TEST_F(WaylandClientTest, output_geometry_scale_defaults_to_one)
{
    auto const client = make_client();
    EXPECT_FLOAT_EQ(client->output_geometry_scale(), 1.0f);
}

TEST_F(WaylandClientTest, output_geometry_scale_returns_set_value)
{
    auto const client = make_client();
    client->set_output_geometry_scale(2.5f);
    EXPECT_FLOAT_EQ(client->output_geometry_scale(), 2.5f);
}

TEST_F(WaylandClientTest, next_serial_increments_shared_source)
{
    auto const client = make_client();
    EXPECT_EQ(client->next_serial(nullptr), 1u);
    EXPECT_EQ(client->next_serial(nullptr), 2u);
    EXPECT_EQ(client->next_serial(nullptr), 3u);
}

TEST_F(WaylandClientTest, serials_are_shared_across_clients)
{
    auto const client_a = make_client();
    auto const client_b = make_client();

    EXPECT_EQ(client_a->next_serial(nullptr), 1u);
    EXPECT_EQ(client_b->next_serial(nullptr), 2u);
    EXPECT_EQ(client_a->next_serial(nullptr), 3u);
}

TEST_F(WaylandClientTest, event_for_returns_event_for_known_serial)
{
    auto const client = make_client();
    auto const event = make_event();

    auto const serial = client->next_serial(event);

    auto const retrieved = client->event_for(serial);
    EXPECT_EQ(*retrieved, event);
}

TEST_F(WaylandClientTest, event_for_returns_null_event_for_serial_recorded_with_null)
{
    auto const client = make_client();

    auto const serial = client->next_serial(nullptr);

    auto const retrieved = client->event_for(serial);
    EXPECT_EQ(*retrieved, nullptr);
}

TEST_F(WaylandClientTest, event_for_returns_nullopt_for_unknown_serial)
{
    auto const client = make_client();
    auto const serial = client->next_serial(make_event());

    EXPECT_FALSE(client->event_for(serial + 1));
}

TEST_F(WaylandClientTest, event_for_evicts_oldest_beyond_capacity)
{
    auto const client = make_client();

    int const capacity = 100;

    auto const first_serial = client->next_serial(make_event());
    for (int i = 1; i < capacity; ++i)
        client->next_serial(make_event());

    // The buffer is now exactly full; the oldest entry is still present.
    ASSERT_TRUE(client->event_for(first_serial));

    // One more issuance pushes the oldest out.
    auto const newest_serial = client->next_serial(make_event());

    EXPECT_FALSE(client->event_for(first_serial));
    EXPECT_TRUE(client->event_for(newest_serial));
}

TEST_F(WaylandClientTest, mark_being_destroyed_flags_and_closes_session)
{
    auto const client = make_client();

    EXPECT_CALL(*shell, close_session(session)).Times(1);

    client->mark_being_destroyed();

    EXPECT_TRUE(client->is_being_destroyed());
}

TEST_F(WaylandClientTest, mark_being_destroyed_is_idempotent)
{
    auto const client = make_client();

    EXPECT_CALL(*shell, close_session(session)).Times(1);

    client->mark_being_destroyed();
    client->mark_being_destroyed();
}

TEST_F(WaylandClientTest, mark_being_destroyed_with_null_session_does_not_close)
{
    auto const client = make_client(nullptr);

    EXPECT_CALL(*shell, close_session(_)).Times(0);

    client->mark_being_destroyed();

    EXPECT_TRUE(client->is_being_destroyed());
}

TEST_F(WaylandClientTest, destructor_closes_session)
{
    auto client = make_client();

    EXPECT_CALL(*shell, close_session(session)).Times(1);

    client.reset();
}

TEST_F(WaylandClientTest, destructor_does_not_close_session_already_marked)
{
    auto client = make_client();

    EXPECT_CALL(*shell, close_session(session)).Times(1);

    client->mark_being_destroyed();
    client.reset();
}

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
    // The configuration cache holds a weak reference to the loop.
    [[maybe_unused]] auto const main_loop = config.the_main_loop();
    auto const connector = std::static_pointer_cast<mf::WaylandConnector>(config.the_wayland_connector());
    auto const running = mir::raii::paired_calls(
        [&] { connector->start(); },
        [&] { connector->stop(); });

    std::unique_ptr<wl_display, decltype(&wl_display_disconnect)> const display{
        wl_display_connect_to_fd(connector->client_socket_fd()), &wl_display_disconnect};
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
}

INSTANTIATE_TEST_SUITE_P(ProtocolVersions, WlPointerAxis, Values(4, 5, 7, 8, 9));
