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

#include "add_virtual_device.h"

#include <mir/executor.h>
#include <mir/input/cursor_observer.h>
#include <mir/input/cursor_observer_multiplexer.h>
#include <mir/input/event_builder.h>
#include <mir/input/input_device_hub.h>
#include <mir/input/input_device_registry.h>
#include <mir/input/input_sink.h>
#include <mir/server.h>
#include <mir/test/signal.h>

#include <miral/hide_cursor.h>
#include <miral/live_config_ini_file.h>
#include <miral/test_server.h>

#include <linux/input-event-codes.h>
#include <xkbcommon/xkbcommon-keysyms.h>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <sstream>
#include <stdexcept>

using namespace testing;
using namespace std::chrono_literals;

namespace mi = mir::input;
namespace mg = mir::graphics;

namespace
{
struct VisibilityObserver : mi::CursorObserver
{
    void cursor_moved_to(float, float) override {}
    void pointer_usable() override { usable.raise(); }
    void pointer_unusable() override { unusable.raise(); }
    void image_set_to(std::shared_ptr<mg::CursorImage>) override {}

    mir::test::Signal usable;
    mir::test::Signal unusable;
};

struct TestHideCursor : miral::TestServer
{
    TestHideCursor()
    {
        start_server_in_setup = false;
    }

    void start_server_with(miral::HideCursor const& hide_cursor)
    {
        add_server_init(
            [this, hide_cursor](mir::Server& server)
            {
                server.add_init_callback(
                    [&server, this]
                    {
                        input_device_registry = server.the_input_device_registry();
                        input_device_hub = server.the_input_device_hub();
                        cursor_observers = server.the_cursor_observer_multiplexer();
                    });
                hide_cursor(server);
            });
        start_server();
    }

    // Waits until the cursor is visible, then starts watching for it to be hidden
    void wait_for_visible_cursor()
    {
        add_device(mi::DeviceCapability::pointer);
        cursor_observers.lock()->register_interest(observer, mir::immediate_executor);
        ASSERT_TRUE(observer->usable.wait_for(2s));
        observer->unusable.reset();
    }

    auto add_device(mi::DeviceCapability capability) -> std::shared_ptr<mi::VirtualInputDevice>
    {
        return miral::test::add_test_device(input_device_registry.lock(), input_device_hub.lock(), capability);
    }

    void touch_down(std::shared_ptr<mi::VirtualInputDevice> const& touchscreen)
    {
        touchscreen->if_started_then(
            [](mi::InputSink* sink, mi::EventBuilder* builder)
            {
                sink->handle_input(builder->touch_event(
                    std::nullopt,
                    {{0, mir_touch_action_down, mir_touch_tooltype_finger, {10.0f, 10.0f}, 1.0f, 1.0f, 1.0f, 0.0f}}));
            });
    }

    void key_down(std::shared_ptr<mi::VirtualInputDevice> const& keyboard)
    {
        keyboard->if_started_then(
            [](mi::InputSink* sink, mi::EventBuilder* builder)
            {
                sink->handle_input(builder->key_event(std::nullopt, mir_keyboard_action_down, XKB_KEY_a, KEY_A));
            });
    }

    std::weak_ptr<mi::InputDeviceRegistry> input_device_registry;
    std::weak_ptr<mi::InputDeviceHub> input_device_hub;
    std::weak_ptr<mi::CursorObserverMultiplexer> cursor_observers;
    std::shared_ptr<VisibilityObserver> const observer{std::make_shared<VisibilityObserver>()};
};
}

TEST_F(TestHideCursor, touch_hides_cursor_when_enabled)
{
    start_server_with(miral::HideCursor{}.on_touch(true));
    wait_for_visible_cursor();

    touch_down(add_device(mi::DeviceCapability::touchscreen));

    EXPECT_TRUE(observer->unusable.wait_for(2s));
}

TEST_F(TestHideCursor, key_press_hides_cursor_when_enabled)
{
    start_server_with(miral::HideCursor{}.on_keyboard(true));
    wait_for_visible_cursor();

    key_down(add_device(mi::DeviceCapability::keyboard));

    EXPECT_TRUE(observer->unusable.wait_for(2s));
}

TEST_F(TestHideCursor, touch_does_not_hide_cursor_by_default)
{
    start_server_with(miral::HideCursor{});
    wait_for_visible_cursor();

    touch_down(add_device(mi::DeviceCapability::touchscreen));

    EXPECT_FALSE(observer->unusable.wait_for(200ms));
}

TEST_F(TestHideCursor, live_config_enables_touch_trigger)
{
    miral::live_config::IniFile config;
    miral::HideCursor hide_cursor{config};
    std::istringstream in{"cursor_hide_on_touch=true\n"};
    config.load_file(in, "test.config");

    start_server_with(hide_cursor);
    wait_for_visible_cursor();

    touch_down(add_device(mi::DeviceCapability::touchscreen));

    EXPECT_TRUE(observer->unusable.wait_for(2s));
}

TEST_F(TestHideCursor, live_config_inactivity_timeout_hides_cursor)
{
    miral::live_config::IniFile config;
    miral::HideCursor hide_cursor{config};
    std::istringstream in{"cursor_inactivity_timeout_ms=50\n"};
    config.load_file(in, "test.config");

    start_server_with(hide_cursor);
    wait_for_visible_cursor();

    EXPECT_TRUE(observer->unusable.wait_for(2s));
}

TEST(HideCursor, rejects_invalid_values)
{
    miral::HideCursor hide_cursor;

    EXPECT_THROW(hide_cursor.inactivity_timeout(0ms), std::invalid_argument);
    EXPECT_THROW(hide_cursor.inactivity_timeout(-1ms), std::invalid_argument);
    EXPECT_THROW(hide_cursor.reveal_threshold(-1.0f), std::invalid_argument);
    EXPECT_NO_THROW(hide_cursor.inactivity_timeout(std::nullopt));
    EXPECT_NO_THROW(hide_cursor.reveal_threshold(0.0f));
}
