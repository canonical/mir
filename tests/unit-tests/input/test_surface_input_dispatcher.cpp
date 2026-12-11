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

#include "src/server/input/surface_input_dispatcher.h"

#include <mir/events/event_builders.h>
#include <mir/scene/observer.h>
#include <mir/scene/surface_observer.h>
#include <mir/thread_safe_list.h>

#include <mir/test/event_matchers.h>
#include <mir/test/fake_shared.h>
#include <mir/test/doubles/stub_input_scene.h>
#include <mir/test/doubles/mock_surface.h>
#include <mir/test/doubles/explicit_executor.h>

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include <mutex>
#include <algorithm>

namespace ms = mir::scene;
namespace mi = mir::input;
namespace mev = mir::events;
namespace mt = mir::test;
namespace mtd = mt::doubles;
namespace geom = mir::geometry;

using namespace ::testing;

namespace
{

struct MockSurfaceWithGeometry : public mtd::MockSurface
{
    MockSurfaceWithGeometry(geom::Rectangle const& geom)
        : geom(geom)
    {
    }

    bool input_area_contains(geom::Point const& p) const override
    {
        return geom.contains(p);
    }

    geom::Rectangle input_bounds() const override
    {
        return geom;
    }

    geom::Rectangle const geom;
};

struct StubInputScene : public mtd::StubInputScene
{
    std::shared_ptr<mtd::MockSurface> add_surface(geom::Rectangle const& geometry)
    {
        auto surface = std::make_shared<NiceMock<MockSurfaceWithGeometry>>(geometry);
        surfaces.add(surface);

        observer->surface_added(surface);

        return surface;
    }

    void remove_surface(std::shared_ptr<ms::Surface> const& surface)
    {
        surfaces.remove(surface);
        observer->surface_removed(surface);
    }

    std::shared_ptr<mtd::MockSurface> add_surface()
    {
        return add_surface({{0, 0}, {1, 1}});
    }

    auto input_surface_at(geom::Point point) const -> std::shared_ptr<mi::Surface> override
    {
        std::shared_ptr<mi::Surface> result;
        surfaces.for_each([&](auto surface)
            {
                if (surface->input_area_contains(point))
                {
                    result = surface;
                }
            });
        return result;
    }

    void add_observer(std::shared_ptr<ms::Observer> const& new_observer) override
    {
        assert(observer == nullptr);
        observer = new_observer;
	surfaces.for_each([this](std::shared_ptr<ms::Surface> const& surface) {
		observer->surface_exists(surface);
        });
    }

    void remove_observer(std::weak_ptr<ms::Observer> const& /* remove_observer */) override
    {
        assert(observer != nullptr);
        observer->end_observation();
        observer.reset();
    }

    bool screen_is_locked() const override
    {
        return is_locked;
    }

    mir::ThreadSafeList<std::shared_ptr<ms::Surface>> mutable surfaces;

    std::shared_ptr<ms::Observer> observer;
    bool is_locked = false;
};

struct SurfaceInputDispatcher : public testing::Test
{
    SurfaceInputDispatcher()
        : dispatcher(mt::fake_shared(scene))
    {
    }

    void TearDown() override { dispatcher.stop(); }

    StubInputScene scene;
    mi::SurfaceInputDispatcher dispatcher;
};

struct FakeKeyboard
{
    FakeKeyboard(MirInputDeviceId id = 0)
        : id(id)
    {
    }
    mir::EventUPtr press(int scan_code = 7)
    {
        return mev::make_key_event(
            id, std::chrono::nanoseconds(0),
            mir_keyboard_action_down, 0, scan_code, mir_input_event_modifier_alt);
    }
    mir::EventUPtr release(int scan_code = 7)
    {
        return mev::make_key_event(
            id, std::chrono::nanoseconds(0),
            mir_keyboard_action_up, 0, scan_code, mir_input_event_modifier_alt);
    }
    MirInputDeviceId const id;
};

struct FakePointer
{
    FakePointer(MirInputDeviceId id = 0)
        : id(id),
          buttons(0)
    {
    }

    mir::EventUPtr move_to(geom::Point const& location)
    {
        return mev::make_pointer_event(
            id, std::chrono::nanoseconds(0),
            0, mir_pointer_action_motion, buttons,
            location.x.as_int(), location.y.as_int(),
            0, 0, 0, 0);
    }
    mir::EventUPtr release_button(geom::Point const& location, MirPointerButton button = mir_pointer_button_primary)
    {
        buttons &= ~button;

        return mev::make_pointer_event(
            id, std::chrono::nanoseconds(0),
            0, mir_pointer_action_button_up, buttons,
            location.x.as_int(), location.y.as_int(),
            0, 0, 0, 0);
    }
    mir::EventUPtr press_button(geom::Point const& location, MirPointerButton button = mir_pointer_button_primary)
    {
        buttons |= button;

        return mev::make_pointer_event(
            id, std::chrono::nanoseconds(0),
            0, mir_pointer_action_button_down, buttons,
            location.x.as_int(), location.y.as_int(),
            0, 0, 0, 0);
    }

    MirInputDeviceId const id;
    MirPointerButtons buttons;
};

struct FakeToucher
{
    FakeToucher(MirInputDeviceId id = 0)
        : id(id)
    {
    }

    mir::EventUPtr move_to(geom::Point const& point)
    {
        auto ev = mev::make_touch_event(id, std::chrono::nanoseconds(0), 0,
            {{
                0, mir_touch_action_change,
                       mir_touch_tooltype_finger, geom::PointF{point},
                       touched ? 1.0f : 0.0f,
                       touched ? 1.0f : 0.0f,
                       touched ? 1.0f : 0.0f,
                       touched ? 1.0f : 0.0f}});
        return ev;
    }
    mir::EventUPtr touch_at(geom::Point const& point)
    {
        touched = true;

        auto ev = mev::make_touch_event(id, std::chrono::nanoseconds(0), 0,
            {{0, mir_touch_action_down,
                       mir_touch_tooltype_finger, geom::PointF{point},
                       1.0, 1.0, 1.0, 1.0}});
        return ev;
    }
    mir::EventUPtr touches_at(geom::Point const& point1, geom::Point const& point2)
    {
        touched = true;

        auto ev = mev::make_touch_event(id, std::chrono::nanoseconds(0), 0,
            {{0, mir_touch_action_down,
                       mir_touch_tooltype_finger, geom::PointF{point1},
                       1.0, 1.0, 1.0, 1.0},
             {1, mir_touch_action_down,
                       mir_touch_tooltype_finger, geom::PointF{point2},
                       1.0, 1.0, 1.0, 1.0}});
        return ev;
    }
    mir::EventUPtr release_at(geom::Point const& point)
    {
        touched = false;

        auto ev = mev::make_touch_event(id, std::chrono::nanoseconds(0), 0,
            {{
                0, mir_touch_action_up,
                       mir_touch_tooltype_finger, geom::PointF{point},
                       0.0, 0.0, 0.0, 0.0}});
        return ev;
    }
    mir::EventUPtr releases_at(geom::Point const& point1, geom::Point const& point2)
    {
        touched = false;

        auto ev = mev::make_touch_event(id, std::chrono::nanoseconds(0), 0,
            {{
                0, mir_touch_action_up,
                mir_touch_tooltype_finger, geom::PointF{point1},
                1.0, 1.0, 1.0, 1.0},
             {
                 1, mir_touch_action_up,
                 mir_touch_tooltype_finger, geom::PointF{point2},
                1.0, 1.0, 1.0, 1.0}});
        return ev;
    }
    bool touched = false;
    MirInputDeviceId const id;
};

struct MockKeyboardObserver: mi::KeyboardObserver
{
    MOCK_METHOD(void, keyboard_event, (std::shared_ptr<MirEvent const> const& event), (override));
    MOCK_METHOD(void, keyboard_focus_set, (std::shared_ptr<mi::Surface> const& surface), (override));
};

}

TEST_F(SurfaceInputDispatcher, key_event_not_delivered_to_surface)
{
    auto surface = scene.add_surface();

    FakeKeyboard keyboard;
    auto event = keyboard.press();

    EXPECT_CALL(*surface, consume(_)).Times(0);

    dispatcher.start();

    dispatcher.set_focus(surface);
    dispatcher.dispatch(std::move(event));
}

TEST_F(SurfaceInputDispatcher, key_event_delivered_to_keyboard_observer)
{
    auto surface = scene.add_surface();
    mtd::ExplicitExecutor executor;

    FakeKeyboard keyboard;
    auto event = keyboard.press();

    auto const kb_observer = std::make_shared<MockKeyboardObserver>();
    EXPECT_CALL(*kb_observer, keyboard_event(mt::MirKeyboardEventMatches(event.get())));

    dispatcher.start();
    dispatcher.register_interest(kb_observer, executor);
    dispatcher.dispatch(std::move(event));
    executor.execute();
}

TEST_F(SurfaceInputDispatcher, keyboard_focus_delivered_to_keyboard_observer)
{
    auto surface = scene.add_surface();
    mtd::ExplicitExecutor executor;

    auto const kb_observer = std::make_shared<MockKeyboardObserver>();
    EXPECT_CALL(*kb_observer, keyboard_focus_set(Eq(surface)));

    dispatcher.start();
    dispatcher.register_interest(kb_observer, executor);
    dispatcher.set_focus(surface);
    executor.execute();
}

TEST_F(SurfaceInputDispatcher, keyboard_focus_clear_delivered_to_keyboard_observer)
{
    auto surface = scene.add_surface();
    mtd::ExplicitExecutor executor;

    auto const kb_observer = std::make_shared<NiceMock<MockKeyboardObserver>>();

    dispatcher.start();
    dispatcher.register_interest(kb_observer, executor);
    dispatcher.set_focus(surface);
    executor.execute();

    EXPECT_CALL(*kb_observer, keyboard_focus_set(Eq(nullptr)));
    dispatcher.set_focus(nullptr);
    executor.execute();
}

TEST_F(SurfaceInputDispatcher, keyboard_focus_clear_delivered_to_keyboard_observer_when_screen_is_locked)
{
    auto surface = scene.add_surface();
    mtd::ExplicitExecutor executor;

    auto const kb_observer = std::make_shared<NiceMock<MockKeyboardObserver>>();

    dispatcher.start();
    dispatcher.register_interest(kb_observer, executor);
    dispatcher.set_focus(surface);
    executor.execute();

    EXPECT_CALL(*kb_observer, keyboard_focus_set(Eq(nullptr)));
    scene.is_locked = true;
    scene.observer->scene_changed();
    executor.execute();
}

TEST_F(SurfaceInputDispatcher, keyboard_focus_not_set_when_screen_is_locked)
{
    auto surface = scene.add_surface();
    mtd::ExplicitExecutor executor;

    auto const kb_observer = std::make_shared<NiceMock<MockKeyboardObserver>>();

    dispatcher.start();
    dispatcher.register_interest(kb_observer, executor);
    executor.execute();

    scene.is_locked = true;
    scene.observer->scene_changed();
    executor.execute();

    EXPECT_CALL(*kb_observer, keyboard_focus_set(_)).Times(0);
    dispatcher.set_focus(surface);
    executor.execute();
}

TEST_F(SurfaceInputDispatcher, keyboard_focus_can_be_set_after_screen_is_unlocked)
{
    auto surface = scene.add_surface();
    mtd::ExplicitExecutor executor;

    auto const kb_observer = std::make_shared<NiceMock<MockKeyboardObserver>>();

    dispatcher.start();
    dispatcher.register_interest(kb_observer, executor);
    executor.execute();

    scene.is_locked = true;
    scene.observer->scene_changed();
    executor.execute();

    scene.is_locked = false;
    scene.observer->scene_changed();
    executor.execute();

    EXPECT_CALL(*kb_observer, keyboard_focus_set(Eq(surface)));
    dispatcher.set_focus(surface);
    executor.execute();
}

TEST_F(SurfaceInputDispatcher, pointer_motion_delivered_to_client_under_pointer)
{
    auto surface = scene.add_surface({{0, 0}, {5, 5}});

    FakePointer pointer;
    auto ev_1 = pointer.move_to({1, 0});
    auto ev_2 = pointer.move_to({5, 0});

    InSequence seq;
    EXPECT_CALL(*surface, consume(mt::PointerEnterEvent())).Times(1);
    EXPECT_CALL(*surface, consume(mt::PointerLeaveEvent())).Times(1);

    dispatcher.start();

    EXPECT_TRUE(dispatcher.dispatch(pointer.move_to({1, 0})));
    EXPECT_TRUE(dispatcher.dispatch(pointer.move_to({5, 0})));
}

TEST_F(SurfaceInputDispatcher, pointer_delivered_only_to_top_surface)
{
    auto surface = scene.add_surface({{0, 0}, {5, 5}});
    auto top_surface = scene.add_surface({{0, 0}, {5, 5}});

    FakePointer pointer;

    InSequence seq;
    EXPECT_CALL(*top_surface, consume(mt::PointerEnterEvent())).Times(1);
    EXPECT_CALL(*surface, consume(mt::PointerEnterEvent())).Times(1);

    dispatcher.start();

    EXPECT_TRUE(dispatcher.dispatch(pointer.move_to({1, 0})));
    scene.remove_surface(top_surface);
    EXPECT_TRUE(dispatcher.dispatch(pointer.move_to({1, 0})));
}

TEST_F(SurfaceInputDispatcher, pointer_may_move_between_adjacent_surfaces)
{
    auto surface = scene.add_surface({{0, 0}, {5, 5}});
    auto another_surface = scene.add_surface({{5, 5}, {5, 5}});

    FakePointer pointer;
    auto ev_1 = pointer.move_to({6, 6});
    auto ev_2 = pointer.move_to({7, 7});

    InSequence seq;
    EXPECT_CALL(*surface, consume(mt::PointerEnterEvent())).Times(1);
    EXPECT_CALL(*surface, consume(mt::PointerLeaveEvent())).Times(1);
    EXPECT_CALL(*another_surface, consume(mt::PointerEnterEvent())).Times(1);
    EXPECT_CALL(*another_surface, consume(mt::PointerLeaveEvent())).Times(1);

    dispatcher.start();

    EXPECT_TRUE(dispatcher.dispatch(pointer.move_to({1, 1})));
    EXPECT_TRUE(dispatcher.dispatch(pointer.move_to({6, 6})));
    EXPECT_TRUE(dispatcher.dispatch(pointer.move_to({11, 11})));
}

// We test that a client will receive pointer events following a button down
// until the pointer comes up.
TEST_F(SurfaceInputDispatcher, gestures_persist_over_button_down)
{
    auto surface = scene.add_surface({{0, 0}, {5, 5}});
    auto another_surface = scene.add_surface({{5, 5}, {5, 5}});

    FakePointer pointer;
    auto ev_1 = pointer.press_button({0, 0});
    auto ev_2 = pointer.move_to({6, 6});
    auto ev_3 = pointer.release_button({6, 6});

    InSequence seq;
    EXPECT_CALL(*surface, consume(mt::PointerEnterEvent())).Times(1);
    EXPECT_CALL(*surface, consume(mt::ButtonDownEvent(0,0))).Times(1);
    EXPECT_CALL(*surface, consume(mt::PointerEventWithPosition(6, 6))).Times(1);
    EXPECT_CALL(*surface, consume(mt::ButtonUpEvent(6,6))).Times(1);
    EXPECT_CALL(*surface, consume(mt::PointerLeaveEvent())).Times(1);
    EXPECT_CALL(*another_surface, consume(mt::PointerEnterEvent())).Times(1);

    dispatcher.start();

    EXPECT_TRUE(dispatcher.dispatch(std::move(ev_1)));
    EXPECT_TRUE(dispatcher.dispatch(std::move(ev_2)));
    EXPECT_TRUE(dispatcher.dispatch(std::move(ev_3)));
}

TEST_F(SurfaceInputDispatcher, pointer_gestures_may_transfer_over_buttons)
{
    auto surface = scene.add_surface({{0, 0}, {5, 5}});
    auto another_surface = scene.add_surface({{5, 5}, {5, 5}});

    FakePointer pointer;
    auto ev_1 = pointer.press_button({0, 0}, mir_pointer_button_primary);
    auto ev_2 = pointer.press_button({0, 0}, mir_pointer_button_secondary);
    auto ev_3 = pointer.release_button({0, 0}, mir_pointer_button_primary);
    auto ev_4 = pointer.move_to({6, 6});
    auto ev_5 = pointer.release_button({6, 6}, mir_pointer_button_secondary);

    InSequence seq;
    EXPECT_CALL(*surface, consume(mt::PointerEnterEvent())).Times(1);
    EXPECT_CALL(*surface, consume(mt::ButtonDownEvent(0,0))).Times(1);
    EXPECT_CALL(*surface, consume(mt::ButtonDownEvent(0,0))).Times(1);
    EXPECT_CALL(*surface, consume(mt::ButtonUpEvent(0,0))).Times(1);
    EXPECT_CALL(*surface, consume(mt::PointerEventWithPosition(6, 6))).Times(1);
    EXPECT_CALL(*surface, consume(mt::ButtonUpEvent(6,6))).Times(1);
    EXPECT_CALL(*surface, consume(mt::PointerLeaveEvent())).Times(1);
    EXPECT_CALL(*another_surface, consume(mt::PointerEnterEvent())).Times(1);

    dispatcher.start();

    EXPECT_TRUE(dispatcher.dispatch(std::move(ev_1)));
    EXPECT_TRUE(dispatcher.dispatch(std::move(ev_2)));
    EXPECT_TRUE(dispatcher.dispatch(std::move(ev_3)));
    EXPECT_TRUE(dispatcher.dispatch(std::move(ev_4)));
    EXPECT_TRUE(dispatcher.dispatch(std::move(ev_5)));
}

TEST_F(SurfaceInputDispatcher, pointer_gesture_target_may_vanish_and_the_situation_remains_hunky_dorey)
{
    auto surface = scene.add_surface({{0, 0}, {5, 5}});
    auto another_surface = scene.add_surface({{5, 5}, {5, 5}});

    FakePointer pointer;
    auto ev_1 = pointer.press_button({0, 0});
    auto ev_2 = pointer.release_button({0, 0});
    auto ev_3 = pointer.move_to({6, 6});

    InSequence seq;
    EXPECT_CALL(*surface, consume(mt::PointerEnterEvent())).Times(1);
    EXPECT_CALL(*surface, consume(mt::ButtonDownEvent(0,0))).Times(1);
    EXPECT_CALL(*another_surface, consume(mt::PointerEnterEvent())).Times(1);

    dispatcher.start();

    EXPECT_TRUE(dispatcher.dispatch(std::move(ev_1)));
    scene.remove_surface(surface);
    EXPECT_FALSE(dispatcher.dispatch(std::move(ev_2)));
    EXPECT_TRUE(dispatcher.dispatch(std::move(ev_3)));
}

TEST_F(SurfaceInputDispatcher, pointer_events_are_not_delivered_while_pointer_unusable)
{
    auto surface = scene.add_surface({{0, 0}, {5, 5}});

    FakePointer pointer;

    dispatcher.start();
    EXPECT_TRUE(dispatcher.dispatch(pointer.move_to({1, 1})));
    EXPECT_CALL(*surface, consume(mt::PointerLeaveEvent())).Times(1);
    dispatcher.pointer_unusable();
    Mock::VerifyAndClearExpectations(surface.get());

    EXPECT_CALL(*surface, consume(_)).Times(0);

    EXPECT_FALSE(dispatcher.dispatch(pointer.move_to({2, 2})));
    EXPECT_FALSE(dispatcher.dispatch(pointer.press_button({2, 2})));
    EXPECT_FALSE(dispatcher.dispatch(pointer.release_button({2, 2})));
}

TEST_F(SurfaceInputDispatcher, pointer_unusable_releases_pressed_buttons_before_leave)
{
    auto surface = scene.add_surface({{0, 0}, {5, 5}});
    FakePointer pointer;
    dispatcher.start();
    EXPECT_TRUE(dispatcher.dispatch(pointer.press_button({1, 1})));
    EXPECT_TRUE(dispatcher.dispatch(pointer.press_button({1, 1}, mir_pointer_button_secondary)));
    Mock::VerifyAndClearExpectations(surface.get());

    {
        InSequence sequence;
        EXPECT_CALL(*surface, consume(mt::ButtonUpEvent(1, 1)))
            .WillOnce([](auto const& event)
                {
                    auto const* input = mir_event_get_input_event(event.get());
                    auto const* pointer_event = mir_input_event_get_pointer_event(input);
                    EXPECT_EQ(mir_pointer_event_buttons(pointer_event), 0);
                });
        EXPECT_CALL(*surface, consume(mt::PointerLeaveEvent())).Times(1);
    }

    dispatcher.pointer_unusable();
    Mock::VerifyAndClearExpectations(surface.get());
    EXPECT_CALL(*surface, consume(_)).Times(0);
    EXPECT_FALSE(dispatcher.dispatch(pointer.release_button({1, 1})));
    EXPECT_FALSE(dispatcher.dispatch(pointer.release_button({1, 1}, mir_pointer_button_secondary)));
    Mock::VerifyAndClearExpectations(surface.get());

    {
        InSequence sequence;
        EXPECT_CALL(*surface, consume(mt::PointerEnterEvent())).Times(1);
        EXPECT_CALL(*surface, consume(mt::ButtonDownEvent(1, 1))).Times(1);
    }
    dispatcher.pointer_usable();
    EXPECT_TRUE(dispatcher.dispatch(pointer.press_button({1, 1})));
}

TEST_F(SurfaceInputDispatcher, pointer_usable_does_not_restore_cancelled_buttons)
{
    auto surface = scene.add_surface({{0, 0}, {5, 5}});
    FakePointer pointer;
    dispatcher.start();
    EXPECT_TRUE(dispatcher.dispatch(pointer.press_button({1, 1})));
    dispatcher.pointer_unusable();

    EXPECT_CALL(*surface, consume(mt::PointerEnterEvent()))
        .WillOnce([](auto const& event)
            {
                auto const* pointer_event = mir_input_event_get_pointer_event(mir_event_get_input_event(event.get()));
                EXPECT_EQ(mir_pointer_event_buttons(pointer_event), 0);
            });
    dispatcher.pointer_usable();
}

TEST_F(SurfaceInputDispatcher, hidden_pointer_motion_does_not_restore_cancelled_drag_buttons)
{
    auto surface = scene.add_surface({{0, 0}, {5, 5}});
    FakePointer pointer;
    dispatcher.start();
    EXPECT_TRUE(dispatcher.dispatch(pointer.press_button({1, 1})));
    dispatcher.disable_dispatch_to_gesture_owner([] {});
    dispatcher.pointer_unusable();
    EXPECT_FALSE(dispatcher.dispatch(pointer.move_to({2, 2})));

    EXPECT_CALL(*surface, consume(mt::PointerEnterEvent()))
        .WillOnce([](auto const& event)
            {
                auto const* pointer_event = mir_input_event_get_pointer_event(mir_event_get_input_event(event.get()));
                EXPECT_EQ(mir_pointer_event_buttons(pointer_event), 0);
            });
    dispatcher.pointer_usable();
}

TEST_F(SurfaceInputDispatcher, pointer_unusable_releases_buttons_on_gesture_owner_after_target_changes)
{
    auto origin = scene.add_surface({{0, 0}, {5, 5}});
    FakePointer pointer;
    dispatcher.start();
    EXPECT_TRUE(dispatcher.dispatch(pointer.press_button({1, 1})));
    auto target = scene.add_surface({{0, 0}, {5, 5}});

    auto surface_observer = std::dynamic_pointer_cast<ms::SurfaceObserver>(scene.observer);
    ASSERT_THAT(surface_observer, NotNull());
    surface_observer->content_resized_to(nullptr, {5, 5});
    Mock::VerifyAndClearExpectations(origin.get());
    Mock::VerifyAndClearExpectations(target.get());

    EXPECT_CALL(*origin, consume(mt::ButtonUpEvent(1, 1))).Times(1);
    EXPECT_CALL(*target, consume(mt::ButtonUpEvent(1, 1))).Times(0);
    EXPECT_CALL(*target, consume(mt::PointerLeaveEvent())).Times(1);

    dispatcher.pointer_unusable();
}

TEST_F(SurfaceInputDispatcher, pointer_usable_sends_enter_to_surface_under_last_pointer_position)
{
    auto surface = scene.add_surface({{0, 0}, {5, 5}});
    auto another_surface = scene.add_surface({{5, 5}, {5, 5}});

    FakePointer pointer;

    dispatcher.start();
    EXPECT_TRUE(dispatcher.dispatch(pointer.move_to({1, 1})));
    dispatcher.pointer_unusable();
    EXPECT_FALSE(dispatcher.dispatch(pointer.move_to({6, 6})));
    Mock::VerifyAndClearExpectations(surface.get());

    EXPECT_CALL(*surface, consume(_)).Times(0);
    EXPECT_CALL(*another_surface, consume(mt::PointerEnterEvent())).Times(1);

    dispatcher.pointer_usable();
}

TEST_F(SurfaceInputDispatcher, pointer_unusable_cancels_drag_without_drop)
{
    auto surface = scene.add_surface({{0, 0}, {5, 5}});
    auto other_surface = scene.add_surface({{5, 0}, {5, 5}});
    FakePointer pointer;
    int ended_gestures{};

    dispatcher.start();
    EXPECT_TRUE(dispatcher.dispatch(pointer.press_button({1, 1})));
    // Calling back into the dispatcher checks the callback runs without the dispatcher's lock held
    dispatcher.disable_dispatch_to_gesture_owner([&]
        {
            ++ended_gestures;
            dispatcher.set_focus(nullptr);
        });
    EXPECT_TRUE(dispatcher.dispatch(pointer.move_to({6, 1})));
    Mock::VerifyAndClearExpectations(surface.get());
    Mock::VerifyAndClearExpectations(other_surface.get());

    EXPECT_CALL(*surface, consume(_)).Times(0);
    EXPECT_CALL(*other_surface, consume(mt::ButtonUpEvent(1, 1))).Times(0);
    EXPECT_CALL(*other_surface, consume(mt::PointerLeaveEvent())).Times(1);

    dispatcher.pointer_unusable();

    EXPECT_EQ(ended_gestures, 1);
}

TEST_F(SurfaceInputDispatcher, pointer_unusable_clears_drag_end_callback)
{
    auto surface = scene.add_surface({{0, 0}, {5, 5}});
    FakePointer pointer;
    int ended_gestures{};

    dispatcher.start();
    EXPECT_TRUE(dispatcher.dispatch(pointer.press_button({1, 1})));
    dispatcher.disable_dispatch_to_gesture_owner([&] { ++ended_gestures; });
    dispatcher.pointer_unusable();
    dispatcher.pointer_usable();

    FakePointer replacement_pointer;
    dispatcher.dispatch(replacement_pointer.move_to({20, 20}));
    dispatcher.dispatch(replacement_pointer.press_button({20, 20}));
    dispatcher.dispatch(replacement_pointer.release_button({20, 20}));

    EXPECT_EQ(ended_gestures, 1);
}

TEST_F(SurfaceInputDispatcher, touch_delivered_to_surface)
{
    auto surface = scene.add_surface({{1, 1}, {1, 1}});

    InSequence seq;
    EXPECT_CALL(*surface, consume(mt::TouchEvent(1,1))).Times(1);
    EXPECT_CALL(*surface, consume(mt::TouchUpEvent(1,1))).Times(1);

    dispatcher.start();

    FakeToucher toucher;
    EXPECT_TRUE(dispatcher.dispatch(toucher.touch_at({1,1})));
    EXPECT_TRUE(dispatcher.dispatch(toucher.release_at({1,1})));
}

TEST_F(SurfaceInputDispatcher, touch_delivered_only_to_top_surface)
{
    auto bottom_surface = scene.add_surface({{1, 1}, {3, 3}});
    auto surface = scene.add_surface({{1, 1}, {3, 3}});

    InSequence seq;
    EXPECT_CALL(*surface, consume(mt::TouchEvent(1,1))).Times(1);
    EXPECT_CALL(*surface, consume(mt::TouchUpEvent(1,1))).Times(1);
    EXPECT_CALL(*bottom_surface, consume(mt::TouchEvent(1,1))).Times(0);
    EXPECT_CALL(*bottom_surface, consume(mt::TouchUpEvent(1,1))).Times(0);

    dispatcher.start();

    FakeToucher toucher;
    EXPECT_TRUE(dispatcher.dispatch(toucher.touch_at({1,1})));
    EXPECT_TRUE(dispatcher.dispatch(toucher.release_at({1,1})));
}

TEST_F(SurfaceInputDispatcher, gestures_persist_over_touch_down)
{
    auto left_surface = scene.add_surface({{0, 0}, {1, 1}});
    auto right_surface = scene.add_surface({{1, 1}, {1, 1}});

    InSequence seq;
    EXPECT_CALL(*left_surface, consume(mt::TouchEvent(0, 0))).Times(1);
    EXPECT_CALL(*left_surface, consume(mt::TouchMovementEvent())).Times(1);
    EXPECT_CALL(*left_surface, consume(mt::TouchUpEvent(2, 2))).Times(1);
    EXPECT_CALL(*right_surface, consume(_)).Times(0);

    dispatcher.start();

    FakeToucher toucher;
    EXPECT_TRUE(dispatcher.dispatch(toucher.touch_at({0, 0})));
    EXPECT_TRUE(dispatcher.dispatch(toucher.move_to({2, 2})));
    EXPECT_TRUE(dispatcher.dispatch(toucher.release_at({2, 2})));
}

TEST_F(SurfaceInputDispatcher, touch_target_switches_on_finger_down)
{   // Regression test for LP: #1480654

    auto left_surface = scene.add_surface({{0, 0}, {1, 1}});
    auto right_surface = scene.add_surface({{5, 5}, {1, 1}});

    InSequence seq;

    EXPECT_CALL(*left_surface, consume(_)).Times(1);
    // Note: No TouchUpEvent expected
    EXPECT_CALL(*right_surface, consume(_)).Times(1);

    dispatcher.start();

    FakeToucher toucher;
    EXPECT_TRUE(dispatcher.dispatch(toucher.touch_at({0, 0})));
    // Note: No touch release event produced
    EXPECT_TRUE(dispatcher.dispatch(toucher.touch_at({5, 5})));
}

TEST_F(SurfaceInputDispatcher, touch_target_switches_on_fingers_down)
{
    auto left_surface = scene.add_surface({{0, 0}, {1, 1}});
    auto right_surface = scene.add_surface({{5, 5}, {2, 2}});

    InSequence seq;

    EXPECT_CALL(*left_surface, consume(_)).Times(1);
    // Note: No TouchUpEvent expected
    EXPECT_CALL(*right_surface, consume(_)).Times(1);

    dispatcher.start();

    FakeToucher toucher;
    EXPECT_TRUE(dispatcher.dispatch(toucher.touch_at({0, 0})));
    // Note: No touch release event produced
    EXPECT_TRUE(dispatcher.dispatch(toucher.touches_at({5, 5}, {6, 6})));
}

TEST_F(SurfaceInputDispatcher, touch_gestures_terminated_by_release_all_touches)
{
    auto right_surface = scene.add_surface({{5, 5}, {2, 2}});

    InSequence seq;

    EXPECT_CALL(*right_surface, consume(_)).Times(2);

    dispatcher.start();

    FakeToucher toucher;
    EXPECT_TRUE(dispatcher.dispatch(toucher.touches_at({5, 5}, {6, 6})));
    EXPECT_TRUE(dispatcher.dispatch(toucher.releases_at({5, 5}, {6, 6})));
    EXPECT_FALSE(dispatcher.dispatch(toucher.move_to({5, 6})));
}

TEST_F(SurfaceInputDispatcher, touch_gesture_target_may_vanish_but_things_continue_to_function_as_intended)
{
    auto surface_1 = scene.add_surface({{0, 0}, {1, 1}});
    auto surface_2 = scene.add_surface({{0, 0}, {1, 1}});

    InSequence seq;
    EXPECT_CALL(*surface_2, consume(mt::TouchEvent(0, 0))).Times(1);
    EXPECT_CALL(*surface_1, consume(mt::TouchEvent(0, 0))).Times(1);

    dispatcher.start();

    FakeToucher toucher;
    EXPECT_TRUE(dispatcher.dispatch(toucher.touch_at({0, 0})));
    scene.remove_surface(surface_2);
    EXPECT_FALSE(dispatcher.dispatch(toucher.release_at({0, 0})));
    EXPECT_TRUE(dispatcher.dispatch(toucher.touch_at({0, 0})));
}
