/*
 * Copyright © Canonical Ltd.
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License version 2 or 3 as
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

#include <mir_test_framework/input_recording_test_harness.h>
#include <mir_test_framework/executable_path.h>

#include <mir/events/event.h>
#include <mir/events/input_event.h>
#include <mir/events/keyboard_event.h>
#include <mir/events/pointer_event.h>
#include <mir/events/touch_event.h>
#include <mir/event_printer.h>
#include <mir/fd.h>
#include <mir/input/device_capability.h>
#include <mir/input/input_device.h>
#include <mir/input/input_device_info.h>
#include <mir/input/pointer_settings.h>
#include <mir/input/touchpad_settings.h>
#include <mir/test/event_matchers.h>

#include <dlfcn.h>
#include <fcntl.h>
#include <linux/input.h>
#include <unistd.h>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <optional>
#include <sstream>
#include <string>
#include <tuple>

namespace mtf = mir_test_framework;
namespace mi = mir::input;

using namespace testing;

namespace
{
auto const keyboard = "thinkpad-keyboard";
auto const trackpoint = "thinkpad-trackpoint";
auto const touchpad = "thinkpad-touchpad";

// Originate from thinkpad-trackpoint-motion.evemu: 10 reports of REL_X=3, REL_Y=-2
int const motion_reports = 10;
float const motion_dx = 3;
float const motion_dy = -2;

auto key_events(mtf::InputRecordingTestHarness::Events const& events) -> std::vector<MirKeyboardEvent const*>
{
    std::vector<MirKeyboardEvent const*> result;
    for (auto const& event : events)
    {
        if (event->type() == mir_event_type_input && event->to_input()->input_type() == mir_input_event_type_key)
        {
            result.push_back(event->to_input()->to_keyboard());
        }
    }
    return result;
}

auto pointer_events(mtf::InputRecordingTestHarness::Events const& events, MirPointerAction action)
    -> std::vector<MirPointerEvent const*>
{
    std::vector<MirPointerEvent const*> result;
    for (auto const& event : events)
    {
        if (event->type() == mir_event_type_input &&
            event->to_input()->input_type() == mir_input_event_type_pointer &&
            event->to_input()->to_pointer()->action() == action)
        {
            result.push_back(event->to_input()->to_pointer());
        }
    }
    return result;
}

MATCHER_P(KeyDown, scan_code, "key down with scan code " + PrintToString(scan_code))
{
    return arg->action() == mir_keyboard_action_down && arg->scan_code() == scan_code;
}

MATCHER_P(KeyUp, scan_code, "key up with scan code " + PrintToString(scan_code))
{
    return arg->action() == mir_keyboard_action_up && arg->scan_code() == scan_code;
}

using mir::operator<<;

auto operator<<(std::ostream& out, std::optional<mir::geometry::PointF> const& point) -> std::ostream&
{
    return point ? out << *point : out << "nullopt";
}

template<typename Tag>
auto operator<<(std::ostream& out, mir::events::ScrollAxis<Tag> const& axis) -> std::ostream&
{
    return out << "{precise=" << axis.precise << ", discrete=" << axis.discrete
               << ", value120=" << axis.value120 << ", stop=" << std::boolalpha << axis.stop << "}";
}

/// Formats in this namespace, as gmock's printers won't find the mir::operator<< overloads for toolkit enums
template<typename T>
auto to_string(T const& value) -> std::string
{
    std::ostringstream out;
    out << value;
    return out.str();
}

auto near(float lhs, float rhs) -> bool
{
    return std::abs(lhs - rhs) <= 1e-3f;
}

auto near(mir::geometry::PointF lhs, mir::geometry::PointF rhs) -> bool
{
    return near(lhs.x.as_value(), rhs.x.as_value()) && near(lhs.y.as_value(), rhs.y.as_value());
}

auto near(std::optional<mir::geometry::PointF> const& lhs, std::optional<mir::geometry::PointF> const& rhs) -> bool
{
    return lhs && rhs ? near(*lhs, *rhs) : lhs.has_value() == rhs.has_value();
}

template<typename Tag>
auto near(mir::events::ScrollAxis<Tag> const& lhs, mir::events::ScrollAxis<Tag> const& rhs) -> bool
{
    return near(lhs.precise.as_value(), rhs.precise.as_value()) &&
        lhs.discrete == rhs.discrete &&
        lhs.value120 == rhs.value120 &&
        lhs.stop == rhs.stop;
}

/// Reports to the listener which field of the events differs, if it does
template<typename T>
auto same(MatchResultListener* listener, std::string const& field, T const& lhs, T const& rhs, bool matches) -> bool
{
    if (!matches)
    {
        *listener << field << " differs: " << to_string(lhs) << " vs " << to_string(rhs);
    }
    return matches;
}

template<typename T>
auto same(MatchResultListener* listener, std::string const& field, T const& lhs, T const& rhs) -> bool
{
    return same(listener, field, lhs, rhs, lhs == rhs);
}

template<typename T>
auto same_near(MatchResultListener* listener, std::string const& field, T const& lhs, T const& rhs) -> bool
{
    return same(listener, field, lhs, rhs, near(lhs, rhs));
}

auto equivalent(MirKeyboardEvent const& lhs, MirKeyboardEvent const& rhs, MatchResultListener* listener) -> bool
{
    return same(listener, "keyboard action", lhs.action(), rhs.action()) &&
        same(listener, "scan code", lhs.scan_code(), rhs.scan_code());
}

auto equivalent(MirPointerEvent const& lhs, MirPointerEvent const& rhs, MatchResultListener* listener) -> bool
{
    return same(listener, "pointer action", lhs.action(), rhs.action()) &&
        same(listener, "buttons", lhs.buttons(), rhs.buttons()) &&
        same(listener, "axis source", lhs.axis_source(), rhs.axis_source()) &&
        same_near(listener, "position", lhs.position(), rhs.position()) &&
        same_near(listener, "motion dx", lhs.motion().dx.as_value(), rhs.motion().dx.as_value()) &&
        same_near(listener, "motion dy", lhs.motion().dy.as_value(), rhs.motion().dy.as_value()) &&
        same_near(listener, "h_scroll", lhs.h_scroll(), rhs.h_scroll()) &&
        same_near(listener, "v_scroll", lhs.v_scroll(), rhs.v_scroll());
}

auto equivalent(MirTouchEvent const& lhs, MirTouchEvent const& rhs, MatchResultListener* listener) -> bool
{
    if (!same(listener, "touch pointer count", lhs.pointer_count(), rhs.pointer_count()))
    {
        return false;
    }
    for (std::size_t i = 0; i != lhs.pointer_count(); ++i)
    {
        auto const touch = "touch " + std::to_string(i) + " ";
        if (!same(listener, touch + "id", lhs.id(i), rhs.id(i)) ||
            !same(listener, touch + "action", lhs.action(i), rhs.action(i)) ||
            !same(listener, touch + "tool type", lhs.tool_type(i), rhs.tool_type(i)) ||
            !same_near(listener, touch + "position", lhs.position(i), rhs.position(i)))
        {
            return false;
        }
    }
    return true;
}

/// Ignores details (timestamps, device ids) that legitimately differ between platforms
auto equivalent(MirEvent const& lhs, MirEvent const& rhs, MatchResultListener* listener) -> bool
{
    if (!same(listener, "event type", lhs.type(), rhs.type()) || lhs.type() != mir_event_type_input)
    {
        return lhs.type() == rhs.type();
    }

    auto const& lhs_input = *lhs.to_input();
    auto const& rhs_input = *rhs.to_input();
    if (!same(listener, "input event type", lhs_input.input_type(), rhs_input.input_type()))
    {
        return false;
    }

    switch (lhs_input.input_type())
    {
    case mir_input_event_type_key:
        return equivalent(*lhs_input.to_keyboard(), *rhs_input.to_keyboard(), listener);
    case mir_input_event_type_pointer:
        return equivalent(*lhs_input.to_pointer(), *rhs_input.to_pointer(), listener);
    case mir_input_event_type_touch:
        return equivalent(*lhs_input.to_touch(), *rhs_input.to_touch(), listener);
    default:
        return true;
    }
}

MATCHER(IsEquivalentEvent, "")
{
    auto const& lhs = *std::get<0>(arg);
    auto const& rhs = *std::get<1>(arg);
    if (equivalent(lhs, rhs, result_listener))
    {
        return true;
    }
    *result_listener << "\n  actual:   " << to_string(lhs) << "\n  expected: " << to_string(rhs);
    return false;
}

bool module_available(std::string const& module_name)
{
    try
    {
        return std::filesystem::exists(mtf::server_input_platform(module_name));
    }
    catch (std::runtime_error const&)
    {
        return false;
    }
}

struct EvdevRecordings : TestWithParam<std::string>
{
    void SetUp() override
    {
        if (!module_available(GetParam()))
        {
            GTEST_SKIP() << GetParam() << " was not built";
        }
        platform.emplace(GetParam());
    }

    auto start_with(std::string const& device) -> std::shared_ptr<mi::InputDevice>
    {
        platform->add_device(device);
        platform->start();
        auto const devices = platform->wait_for_devices(1);
        return devices.empty() ? nullptr : devices.front();
    }

    std::optional<mtf::InputRecordingTestHarness> platform;
};
}

TEST_P(EvdevRecordings, devices_are_registered_before_they_produce_input)
{
    platform->add_device(keyboard);
    platform->add_device(trackpoint);
    platform->add_device(touchpad);
    platform->start();

    auto const devices = platform->wait_for_devices(3);

    std::vector<mi::InputDeviceInfo> infos;
    for (auto const& device : devices)
    {
        infos.push_back(device->get_device_info());
    }
    EXPECT_THAT(infos, UnorderedElementsAre(
        Field(&mi::InputDeviceInfo::name, Eq("AT Translated Set 2 keyboard")),
        Field(&mi::InputDeviceInfo::name, Eq("TPPS/2 Elan TrackPoint")),
        Field(&mi::InputDeviceInfo::name, Eq("SYNA801A:00 06CB:CEC6 Touchpad"))));
}

TEST_P(EvdevRecordings, devices_report_their_capabilities)
{
    platform->add_device(keyboard);
    platform->add_device(trackpoint);
    platform->add_device(touchpad);
    platform->start();

    auto const devices = platform->wait_for_devices(3);
    ASSERT_THAT(devices, SizeIs(3));
    for (auto const& device : devices)
    {
        auto const info = device->get_device_info();
        SCOPED_TRACE(info.name);
        if (info.name == "AT Translated Set 2 keyboard")
        {
            EXPECT_TRUE(contains(info.capabilities, mi::DeviceCapability::keyboard));
            EXPECT_TRUE(contains(info.capabilities, mi::DeviceCapability::alpha_numeric));
            EXPECT_FALSE(contains(info.capabilities, mi::DeviceCapability::pointer));
        }
        else if (info.name == "TPPS/2 Elan TrackPoint")
        {
            EXPECT_TRUE(contains(info.capabilities, mi::DeviceCapability::pointer));
            EXPECT_FALSE(contains(info.capabilities, mi::DeviceCapability::touchpad));
            EXPECT_FALSE(contains(info.capabilities, mi::DeviceCapability::keyboard));
        }
        else if (info.name == "SYNA801A:00 06CB:CEC6 Touchpad")
        {
            EXPECT_TRUE(contains(info.capabilities, mi::DeviceCapability::pointer));
            EXPECT_FALSE(contains(info.capabilities, mi::DeviceCapability::keyboard));
        }
        else
        {
            ADD_FAILURE() << "Unexpected input device: " << info.name;
        }
    }
}

TEST_P(EvdevRecordings, touchpad_reports_touchpad_capability)
{
    auto const device = start_with(touchpad);
    ASSERT_THAT(device, NotNull());

    auto const capabilities = device->get_device_info().capabilities;
    EXPECT_TRUE(contains(capabilities, mi::DeviceCapability::touchpad));
    EXPECT_TRUE(contains(capabilities, mi::DeviceCapability::pointer));
    EXPECT_FALSE(contains(capabilities, mi::DeviceCapability::touchscreen));
}

TEST_P(EvdevRecordings, only_touchpads_have_touchpad_settings)
{
    platform->add_device(trackpoint);
    platform->add_device(touchpad);
    platform->start();

    auto const devices = platform->wait_for_devices(2);
    ASSERT_THAT(devices, SizeIs(2));
    platform->run_on_input_thread(
        [&]
        {
            for (auto const& device : devices)
            {
                auto const info = device->get_device_info();
                SCOPED_TRACE(info.name);
                EXPECT_THAT(
                    device->get_touchpad_settings().has_value(),
                    Eq(contains(info.capabilities, mi::DeviceCapability::touchpad)));
            }
        });
}

TEST_P(EvdevRecordings, touchpad_reports_libinput_default_settings)
{
    auto const device = start_with(touchpad);
    ASSERT_THAT(device, NotNull());

    platform->run_on_input_thread(
        [&]
        {
            auto const settings = device->get_touchpad_settings();
            ASSERT_TRUE(settings.has_value());
            EXPECT_THAT(settings->click_mode, Eq(mir_touchpad_click_mode_area_to_click));
            EXPECT_THAT(settings->scroll_mode, Eq(mir_touchpad_scroll_mode_two_finger_scroll));
            EXPECT_FALSE(settings->tap_to_click);
            EXPECT_FALSE(settings->disable_with_mouse);
        });
}

TEST_P(EvdevRecordings, touchpad_settings_are_applied)
{
    auto const device = start_with(touchpad);
    ASSERT_THAT(device, NotNull());

    platform->run_on_input_thread(
        [&]
        {
            mi::TouchpadSettings requested;
            requested.click_mode = mir_touchpad_click_mode_finger_count;
            requested.scroll_mode = mir_touchpad_scroll_mode_edge_scroll;
            requested.tap_to_click = true;
            requested.disable_while_typing = false;
            requested.disable_with_mouse = true;
            requested.middle_mouse_button_emulation = false;
            device->apply_settings(requested);

            auto const settings = device->get_touchpad_settings();
            ASSERT_TRUE(settings.has_value());
            EXPECT_THAT(settings->click_mode, Eq(requested.click_mode));
            EXPECT_THAT(settings->scroll_mode, Eq(requested.scroll_mode));
            EXPECT_THAT(settings->tap_to_click, Eq(requested.tap_to_click));
            EXPECT_THAT(settings->disable_while_typing, Eq(requested.disable_while_typing));
            EXPECT_THAT(settings->disable_with_mouse, Eq(requested.disable_with_mouse));
            EXPECT_THAT(settings->middle_mouse_button_emulation, Eq(requested.middle_mouse_button_emulation));
        });
}

TEST_P(EvdevRecordings, unsupported_touchpad_modes_fall_back_to_the_defaults)
{
    auto const device = start_with(touchpad);
    ASSERT_THAT(device, NotNull());

    platform->run_on_input_thread(
        [&]
        {
            mi::TouchpadSettings requested;
            requested.click_mode = mir_touchpad_click_mode_finger_count;
            requested.scroll_mode = mir_touchpad_scroll_mode_edge_scroll;
            device->apply_settings(requested);

            // This touchpad has no buttons for button-down scrolling, and libinput has no circular scrolling
            requested.scroll_mode = mir_touchpad_scroll_mode_button_down_scroll;
            device->apply_settings(requested);
            EXPECT_THAT(device->get_touchpad_settings()->scroll_mode, Eq(mir_touchpad_scroll_mode_two_finger_scroll));

            requested.scroll_mode = mir_touchpad_scroll_mode_edge_scroll;
            device->apply_settings(requested);
            requested.scroll_mode = mir_touchpad_scroll_mode_circular_scroll;
            device->apply_settings(requested);
            EXPECT_THAT(device->get_touchpad_settings()->scroll_mode, Eq(mir_touchpad_scroll_mode_two_finger_scroll));
        });
}

TEST_P(EvdevRecordings, touchpad_motion_is_in_the_recorded_direction)
{
    ASSERT_THAT(start_with(touchpad), NotNull());

    platform->play("thinkpad-touchpad-motion");
    platform->wait_for_events(
        [](auto const& events) { return pointer_events(events, mir_pointer_action_motion).size() >= 5; });

    auto const motion = pointer_events(platform->settled_events(), mir_pointer_action_motion);
    ASSERT_THAT(motion, Not(IsEmpty()));
    for (auto const* event : motion)
    {
        EXPECT_THAT(event->motion().dx.as_value(), Gt(0));
        EXPECT_THAT(event->motion().dy.as_value(), Lt(0));
        EXPECT_THAT(event->buttons(), Eq(0u));
    }
}

TEST_P(EvdevRecordings, touchpad_two_finger_scroll_reports_finger_scroll)
{
    ASSERT_THAT(start_with(touchpad), NotNull());

    platform->play("thinkpad-touchpad-two-finger-scroll");
    platform->wait_for_events(
        [](auto const& events)
        {
            auto const motion = pointer_events(events, mir_pointer_action_motion);
            return std::ranges::any_of(motion, [](auto const* event) { return event->v_scroll().stop; });
        });

    auto const motion = pointer_events(platform->settled_events(), mir_pointer_action_motion);
    EXPECT_TRUE(std::ranges::any_of(motion, [](auto const* event) { return event->v_scroll().stop; }));
    ASSERT_THAT(motion, Not(IsEmpty()));
    float total_v_scroll = 0;
    for (auto const* event : motion)
    {
        EXPECT_THAT(event->axis_source(), Eq(mir_pointer_axis_source_finger));
        EXPECT_THAT(event->h_scroll().precise.as_value(), FloatEq(0));
        EXPECT_THAT(event->v_scroll().precise.as_value(), Ge(0));
        total_v_scroll += event->v_scroll().precise.as_value();
    }
    EXPECT_THAT(total_v_scroll, Gt(0));
}

TEST_P(EvdevRecordings, scroll_scale_is_per_device)
{
    platform->add_device(trackpoint);
    platform->add_device(touchpad);
    platform->start();

    auto const devices = platform->wait_for_devices(2);
    ASSERT_THAT(devices, SizeIs(2));
    auto const is_touchpad = [](auto const& device)
        { return contains(device->get_device_info().capabilities, mi::DeviceCapability::touchpad); };
    auto const touchpad_device = *std::ranges::find_if(devices, is_touchpad);
    auto const trackpoint_device = *std::ranges::find_if_not(devices, is_touchpad);

    platform->run_on_input_thread(
        [&]
        {
            mi::PointerSettings touchpad_settings;
            touchpad_settings.horizontal_scroll_scale = 2.0;
            touchpad_settings.vertical_scroll_scale = 3.0;
            touchpad_device->apply_settings(touchpad_settings);

            mi::PointerSettings trackpoint_settings;
            trackpoint_settings.horizontal_scroll_scale = -1.0;
            trackpoint_settings.vertical_scroll_scale = 0.5;
            trackpoint_device->apply_settings(trackpoint_settings);

            auto const touchpad_readback = touchpad_device->get_pointer_settings();
            auto const trackpoint_readback = trackpoint_device->get_pointer_settings();
            ASSERT_TRUE(touchpad_readback.has_value());
            ASSERT_TRUE(trackpoint_readback.has_value());
            EXPECT_THAT(touchpad_readback->horizontal_scroll_scale, DoubleEq(2.0));
            EXPECT_THAT(touchpad_readback->vertical_scroll_scale, DoubleEq(3.0));
            EXPECT_THAT(trackpoint_readback->horizontal_scroll_scale, DoubleEq(-1.0));
            EXPECT_THAT(trackpoint_readback->vertical_scroll_scale, DoubleEq(0.5));
        });
}

TEST_P(EvdevRecordings, scroll_scale_of_another_device_does_not_affect_scrolling)
{
    platform->add_device(trackpoint);
    platform->add_device(touchpad);
    platform->start();

    auto const devices = platform->wait_for_devices(2);
    ASSERT_THAT(devices, SizeIs(2));
    auto const is_touchpad = [](auto const& device)
        { return contains(device->get_device_info().capabilities, mi::DeviceCapability::touchpad); };
    auto const trackpoint_device = *std::ranges::find_if_not(devices, is_touchpad);

    // The touchpad keeps its default scale, so would scroll backwards if it used the trackpoint's
    platform->run_on_input_thread(
        [&]
        {
            mi::PointerSettings inverted;
            inverted.vertical_scroll_scale = -1.0;
            trackpoint_device->apply_settings(inverted);
        });

    platform->play("thinkpad-touchpad-two-finger-scroll");
    platform->wait_for_events(
        [](auto const& events)
        {
            auto const motion = pointer_events(events, mir_pointer_action_motion);
            return std::ranges::any_of(motion, [](auto const* event) { return event->v_scroll().stop; });
        });

    auto const motion = pointer_events(platform->settled_events(), mir_pointer_action_motion);
    ASSERT_THAT(motion, Not(IsEmpty()));
    float total_v_scroll = 0;
    for (auto const* event : motion)
    {
        EXPECT_THAT(event->v_scroll().precise.as_value(), Ge(0));
        total_v_scroll += event->v_scroll().precise.as_value();
    }
    EXPECT_THAT(total_v_scroll, Gt(0));
}

TEST_P(EvdevRecordings, touchpad_tap_produces_primary_click_when_tap_to_click_is_enabled)
{
    auto const device = start_with(touchpad);
    ASSERT_THAT(device, NotNull());

    platform->run_on_input_thread(
        [&]
        {
            mi::TouchpadSettings settings;
            settings.tap_to_click = true;
            device->apply_settings(settings);
        });

    platform->play("thinkpad-touchpad-tap");
    platform->wait_for_events(
        [](auto const& events) { return !pointer_events(events, mir_pointer_action_button_up).empty(); });
    auto const events = platform->settled_events();

    auto const downs = pointer_events(events, mir_pointer_action_button_down);
    auto const ups = pointer_events(events, mir_pointer_action_button_up);
    ASSERT_THAT(downs.size(), Eq(1u));
    ASSERT_THAT(ups.size(), Eq(1u));
    EXPECT_THAT(downs.front()->buttons(), Eq(mir_pointer_button_primary));
    EXPECT_THAT(ups.front()->buttons(), Eq(0u));
}

TEST_P(EvdevRecordings, typing_hello_produces_key_down_and_up_for_each_letter)
{
    ASSERT_THAT(start_with(keyboard), NotNull());

    platform->play("thinkpad-keyboard-hello");
    platform->wait_for_events([](auto const& events) { return key_events(events).size() >= 10; });

    EXPECT_THAT(key_events(platform->settled_events()), ElementsAre(
        KeyDown(KEY_H), KeyUp(KEY_H),
        KeyDown(KEY_E), KeyUp(KEY_E),
        KeyDown(KEY_L), KeyUp(KEY_L),
        KeyDown(KEY_L), KeyUp(KEY_L),
        KeyDown(KEY_O), KeyUp(KEY_O)));
}

TEST_P(EvdevRecordings, clicking_produces_primary_button_down_then_up)
{
    ASSERT_THAT(start_with(trackpoint), NotNull());

    platform->play("thinkpad-trackpoint-click");
    platform->wait_for_events(
        [](auto const& events) { return !pointer_events(events, mir_pointer_action_button_up).empty(); });
    auto const events = platform->settled_events();

    auto const downs = pointer_events(events, mir_pointer_action_button_down);
    auto const ups = pointer_events(events, mir_pointer_action_button_up);
    ASSERT_THAT(downs.size(), Eq(1u));
    ASSERT_THAT(ups.size(), Eq(1u));
    EXPECT_THAT(downs.front()->buttons(), Eq(mir_pointer_button_primary));
    EXPECT_THAT(ups.front()->buttons(), Eq(0u));
    EXPECT_THAT(pointer_events(events, mir_pointer_action_motion), IsEmpty());
}

TEST_P(EvdevRecordings, motion_with_default_acceleration_is_in_the_recorded_direction)
{
    ASSERT_THAT(start_with(trackpoint), NotNull());

    platform->play("thinkpad-trackpoint-motion");
    platform->wait_for_events(
        [](auto const& events) { return pointer_events(events, mir_pointer_action_motion).size() >= motion_reports; });

    auto const motion = pointer_events(platform->settled_events(), mir_pointer_action_motion);
    ASSERT_THAT(motion.size(), Eq(motion_reports));
    for (auto const* event : motion)
    {
        EXPECT_THAT(event->motion().dx.as_value(), Gt(0));
        EXPECT_THAT(event->motion().dy.as_value(), Lt(0));
        // The direction is preserved, even if the magnitude is accelerated
        EXPECT_THAT(event->motion().dy.as_value() / event->motion().dx.as_value(), FloatNear(motion_dy / motion_dx, 1e-3));
        EXPECT_THAT(event->buttons(), Eq(0u));
    }
}

TEST_P(EvdevRecordings, motion_with_flat_acceleration_reports_the_recorded_deltas)
{
    auto const device = start_with(trackpoint);
    ASSERT_THAT(device, NotNull());

    platform->run_on_input_thread(
        [&]
        {
            mi::PointerSettings flat;
            flat.acceleration = mir_pointer_acceleration_none;
            flat.cursor_acceleration_bias = 0;
            device->apply_settings(flat);
        });

    platform->play("thinkpad-trackpoint-motion");
    platform->wait_for_events(
        [](auto const& events) { return pointer_events(events, mir_pointer_action_motion).size() >= motion_reports; });

    auto const motion = pointer_events(platform->settled_events(), mir_pointer_action_motion);
    ASSERT_THAT(motion.size(), Eq(motion_reports));
    // libinput's flat profile applies a constant factor that isn't exactly 1 (eg: trackpoint range normalisation)
    float const tolerance = 0.01;
    for (auto const* event : motion)
    {
        EXPECT_THAT(event->motion().dx.as_value(), FloatNear(motion_dx, motion_dx * tolerance));
        EXPECT_THAT(event->motion().dy.as_value(), FloatNear(motion_dy, -motion_dy * tolerance));
        // Unlike adaptive acceleration, the first (slow) report is scaled the same as the rest
        EXPECT_THAT(event->motion().dx.as_value(), FloatEq(motion.front()->motion().dx.as_value()));
        EXPECT_THAT(event->motion().dy.as_value(), FloatEq(motion.front()->motion().dy.as_value()));
    }
}

namespace
{
auto is_replaced(std::shared_ptr<mi::InputDevice> const& original)
{
    return [original](mtf::InputRecordingTestHarness::Devices const& devices)
        { return devices.size() == 1 && devices.front() != original; };
}

auto const typing_hello = ElementsAre(
    KeyDown(KEY_H), KeyUp(KEY_H),
    KeyDown(KEY_E), KeyUp(KEY_E),
    KeyDown(KEY_L), KeyUp(KEY_L),
    KeyDown(KEY_L), KeyUp(KEY_L),
    KeyDown(KEY_O), KeyUp(KEY_O));
}

// A VT switch away (and back) both stops (and restarts) the platform and has logind pause (and resume) its devices.
// The platform is stopped and started on the input thread, while device notifications arrive from the console
// services, so these can happen in either order.

// Regression test for https://github.com/canonical/mir/issues/5576
TEST_P(EvdevRecordings, input_resumes_after_vt_switch_when_the_platform_stops_before_devices_are_suspended)
{
    auto const original = start_with(keyboard);
    ASSERT_THAT(original, NotNull());

    platform->stop();
    platform->suspend_devices();
    platform->start();
    platform->resume_devices();

    ASSERT_THAT(platform->wait_for_devices(is_replaced(original)), ElementsAre(Ne(original)));

    platform->play("thinkpad-keyboard-hello");
    platform->wait_for_events([](auto const& events) { return key_events(events).size() >= 10; });

    EXPECT_THAT(key_events(platform->settled_events()), typing_hello);
}

// Regression test for https://github.com/canonical/mir/issues/5576
TEST_P(EvdevRecordings, input_resumes_after_vt_switch_when_devices_are_suspended_before_the_platform_stops)
{
    auto const original = start_with(keyboard);
    ASSERT_THAT(original, NotNull());

    platform->suspend_devices();
    // Let the platform handle the suspension before it is stopped
    platform->run_on_input_thread([] {});
    platform->run_on_input_thread([] {});
    platform->stop();
    platform->start();
    platform->resume_devices();

    ASSERT_THAT(platform->wait_for_devices(is_replaced(original)), ElementsAre(Ne(original)));

    platform->play("thinkpad-keyboard-hello");
    platform->wait_for_events([](auto const& events) { return key_events(events).size() >= 10; });

    EXPECT_THAT(key_events(platform->settled_events()), typing_hello);
}

// If the server fails to pause, devices are resumed without the platform being restarted
TEST_P(EvdevRecordings, input_resumes_when_devices_are_resumed_without_restarting_the_platform)
{
    auto const original = start_with(keyboard);
    ASSERT_THAT(original, NotNull());

    platform->suspend_devices();
    platform->run_on_input_thread([] {});
    platform->run_on_input_thread([] {});
    platform->resume_devices();

    ASSERT_THAT(platform->wait_for_devices(is_replaced(original)), ElementsAre(Ne(original)));

    platform->play("thinkpad-keyboard-hello");
    platform->wait_for_events([](auto const& events) { return key_events(events).size() >= 10; });

    EXPECT_THAT(key_events(platform->settled_events()), typing_hello);
}

INSTANTIATE_TEST_SUITE_P(, EvdevRecordings, Values("input-evdev", "input-evdev-rs"));

TEST(EvdevPlatformParity, platforms_produce_the_same_events_from_the_same_recordings)
{
    std::vector<std::string> const modules{"input-evdev", "input-evdev-rs"};
    for (auto const& module : modules)
    {
        if (!module_available(module))
        {
            GTEST_SKIP() << module << " was not built";
        }
    }

    for (auto const& [device, recording] : {
        std::pair{keyboard, "thinkpad-keyboard-hello"},
        std::pair{trackpoint, "thinkpad-trackpoint-click"},
        std::pair{trackpoint, "thinkpad-trackpoint-motion"},
        std::pair{touchpad, "thinkpad-touchpad-motion"},
        std::pair{touchpad, "thinkpad-touchpad-two-finger-scroll"}})
    {
        SCOPED_TRACE(recording);
        std::vector<mtf::InputRecordingTestHarness::Events> platform_events;
        for (auto const& module : modules)
        {
            mtf::InputRecordingTestHarness platform{module};
            platform.add_device(device);
            platform.start();
            auto const devices = platform.wait_for_devices(1);
            ASSERT_THAT(devices.size(), Eq(1u)) << module;

            // Adaptive acceleration isn't reproducible to the last digit, so compare unaccelerated motion
            platform.run_on_input_thread(
                [&]
                {
                    if (devices.front()->get_pointer_settings())
                    {
                        mi::PointerSettings flat;
                        flat.acceleration = mir_pointer_acceleration_none;
                        devices.front()->apply_settings(flat);
                    }
                });

            platform.play(recording);
            platform.wait_for_events(1);
            platform_events.push_back(platform.settled_events());
        }
        EXPECT_THAT(platform_events[0], Not(IsEmpty()));
        EXPECT_THAT(platform_events[1], Pointwise(IsEquivalentEvent(), platform_events[0]));
    }
}
