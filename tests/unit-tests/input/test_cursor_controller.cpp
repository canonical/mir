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

#include <mir/input/cursor_controller.h>

#include <mir/test/doubles/mock_cursor_observer.h>
#include <mir/thread_safe_list.h>
#include <mir/input/surface.h>
#include <mir/input/scene.h>
#include <mir/scene/observer.h>
#include <mir/scene/surface_observer.h>
#include <mir/graphics/cursor_image.h>

#include <mir_toolkit/cursors.h>

#include <mir/test/fake_shared.h>
#include <mir/test/doubles/stub_surface.h>
#include <mir/test/doubles/mock_cursor.h>
#include <mir/test/doubles/mock_surface.h>
#include <mir/test/doubles/stub_input_scene.h>

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include <initializer_list>
#include <memory>
#include <mutex>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <future>
#include <thread>

#include <cassert>
#include <unistd.h>

namespace mi = mir::input;
namespace mg = mir::graphics;
namespace ms = mir::scene;
namespace geom = mir::geometry;
namespace mt = mir::test;
namespace mtd = mt::doubles;

using namespace ::testing;

namespace
{

void completes_without_deadlock(std::function<void()> const& action)
{
    // A deadlocked child must not prevent the rest of the test suite from running.
    EXPECT_EXIT(
        {
            alarm(10);
            action();
            _exit(testing::Test::HasFailure() ? EXIT_FAILURE : EXIT_SUCCESS);
        },
        ExitedWithCode(EXIT_SUCCESS),
        "");
}

struct NamedCursorImage : public mg::CursorImage
{
    NamedCursorImage(std::string const& name)
        : cursor_name(name)
    {
    }

    void const* as_argb_8888() const override { return nullptr; }
    geom::Size size() const override { return geom::Size{16, 16}; }
    geom::Displacement hotspot() const override { return geom::Displacement{0, 0}; }

    std::string const cursor_name;
};

struct ZeroSizedCursorImage : public mg::CursorImage
{
    void const* as_argb_8888() const override { return nullptr; }
    geom::Size size() const override { return geom::Size{}; }
    geom::Displacement hotspot() const override { return geom::Displacement{0, 0}; }
};

bool cursor_is_named(std::shared_ptr<mg::CursorImage> const& i, std::string const& name)
{
    auto const image = std::dynamic_pointer_cast<NamedCursorImage const>(i);
    assert(image);

    return image->cursor_name == name;
}

MATCHER(DefaultCursorImage, "")
{
    return cursor_is_named(arg, mir_default_cursor_name);
}

MATCHER_P(CursorNamed, name, "")
{
    return cursor_is_named(arg, name);
}

// TODO: This should only inherit from mi::Surface but to use the Scene observer we need an
// ms::Surface base class.
struct StubInputSurface : public mtd::StubSurface
{
    StubInputSurface(geom::Rectangle const& input_bounds, std::shared_ptr<mg::CursorImage> const& cursor_image)
        : mtd::StubSurface{},
          bounds(input_bounds),
          cursor_image_(cursor_image)
    {
    }

    std::string name() const override
    {
        return std::string();
    }

    geom::Rectangle input_bounds() const override
    {
        // We could return bounds here but lets make sure the cursor controller
        // is only using input_area_contains.
        return geom::Rectangle();
    }

    bool input_area_contains(geom::Point const& point) const override
    {
        return bounds.contains(point);
    }

    mi::InputReceptionMode reception_mode() const override
    {
        return mi::InputReceptionMode::normal;
    }

    std::shared_ptr<mg::CursorImage> cursor_image() const override
    {
        return cursor_image_;
    }

    void set_cursor_image(std::shared_ptr<mg::CursorImage> const& image) override
    {
        cursor_image_ = image;

        {
            std::unique_lock lk(observer_guard);
            for (auto o : observers)
                o->cursor_image_set_to(this, image);
        }
    }

    void register_interest(std::weak_ptr<ms::SurfaceObserver> const& observer, mir::Executor&) override
    {
        register_interest(observer);
    }

    void register_interest(std::weak_ptr<ms::SurfaceObserver> const& observer) override
    {
        std::unique_lock lk(observer_guard);

        observers.push_back(observer.lock());
    }

    void unregister_interest(ms::SurfaceObserver const& observer) override
    {
        auto it = std::find_if(observers.begin(), observers.end(), [&observer](auto item)
            {
                return item.get() == &observer;
            });
        observers.erase(it);
    }

    void post_frame()
    {
        for (auto observer : observers)
        {
            observer->frame_posted(this, {});
        }
    }

    void set_cursor_image_without_notifications(std::shared_ptr<mg::CursorImage> const& image)
    {
        cursor_image_ = image;
    }

    std::optional<mir::geometry::Rectangle> clip_area() const override
    {
        return std::optional<mir::geometry::Rectangle>();
    }

    void set_clip_area(std::optional<mir::geometry::Rectangle> const& /*area*/) override
    {
    }

    geom::Rectangle const bounds;
    std::shared_ptr<mg::CursorImage> cursor_image_;

    std::mutex observer_guard;
    std::vector<std::shared_ptr<ms::SurfaceObserver>> observers;
};

struct StubScene : public mtd::StubInputScene
{
    StubScene(std::initializer_list<std::shared_ptr<ms::Surface>> const& targets)
        : targets(targets.begin(), targets.end())
    {
    }

    auto input_surface_at(geom::Point point) const -> std::shared_ptr<mi::Surface> override
    {
        std::shared_ptr<mi::Surface> result;
        for (auto target : targets)
        {
            if (target->input_area_contains(point))
            {
                result = target;
            }
        }
        return result;
    }

    void add_observer(std::shared_ptr<ms::Observer> const& observer) override
    {
        observers.add(observer);

        for (auto target : targets)
        {
            observers.for_each([&target](std::shared_ptr<ms::Observer> const& observer)
            {
                observer->surface_exists(target);
            });
        }
    }

    void remove_observer(std::weak_ptr<ms::Observer> const& observer) override
    {
        auto o = observer.lock();
        assert(o);

        observers.remove(o);
    }

    void add_surface(std::shared_ptr<StubInputSurface> const& surface)
    {
        targets.push_back(surface);
        observers.for_each([&surface](std::shared_ptr<ms::Observer> const& observer)
        {
            observer->surface_added(surface);
        });
    }

    // TODO: Should be mi::Surface. See comment on StubInputSurface.
    std::vector<std::shared_ptr<ms::Surface>> targets;

    mir::ThreadSafeList<std::shared_ptr<ms::Observer>> observers;
};

struct TestCursorController : public testing::Test
{
    TestCursorController()
        : cursor_observer{std::make_shared<testing::NiceMock<mtd::MockCursorObserver>>()},
          default_cursor_image(std::make_shared<NamedCursorImage>(mir_default_cursor_name))
    {
    }
    geom::Rectangle const rect_0_0_1_1{{0, 0}, {1, 1}};
    geom::Rectangle const rect_1_1_1_1{{1, 1}, {1, 1}};
    std::string const cursor_name_1 = "test-cursor-1";
    std::string const cursor_name_2 = "test-cursor-2";

    testing::NiceMock<mtd::MockCursor> cursor;
    std::shared_ptr<mtd::MockCursorObserver> const cursor_observer;
    std::shared_ptr<mg::CursorImage> const default_cursor_image;

    geom::Point const initial_cursor_position{0, 0};
    geom::Point const another_cursor_position{123, 456};
};
}

TEST_F(TestCursorController, cursor_is_initially_hidden)
{
    StubScene targets({});

    EXPECT_CALL(cursor, hide()).Times(1);

    mi::CursorController controller{ mt::fake_shared(targets), mt::fake_shared(cursor), default_cursor_image, cursor_observer};
}

TEST_F(TestCursorController, forwards_pointer_usable)
{
    StubScene targets({});
    mi::CursorController controller{ mt::fake_shared(targets), mt::fake_shared(cursor), default_cursor_image, cursor_observer};

    EXPECT_CALL(*cursor_observer, pointer_usable());

    controller.pointer_usable();
}

TEST_F(TestCursorController, doesnt_forward_pointer_usable_if_state_unchanged)
{
    StubScene targets({});
    mi::CursorController controller{ mt::fake_shared(targets), mt::fake_shared(cursor), default_cursor_image, cursor_observer};

    EXPECT_CALL(*cursor_observer, pointer_usable()).Times(1);

    controller.pointer_usable();
    controller.pointer_usable();
}

TEST_F(TestCursorController, starts_in_unusable_state)
{
    StubScene targets({});
    mi::CursorController controller{ mt::fake_shared(targets), mt::fake_shared(cursor), default_cursor_image, cursor_observer};

    EXPECT_CALL(*cursor_observer, pointer_unusable()).Times(0);

    // This should not trigger, as the pointer is already unusable
    controller.pointer_unusable();
}

TEST_F(TestCursorController, forwards_pointer_unusable)
{
    StubScene targets({});
    mi::CursorController controller{ mt::fake_shared(targets), mt::fake_shared(cursor), default_cursor_image, cursor_observer};

    EXPECT_CALL(*cursor_observer, pointer_unusable());

    controller.pointer_usable();
    controller.pointer_unusable();
}

TEST_F(TestCursorController, doesnt_forward_pointer_unusable_if_state_unchanged)
{
    StubScene targets({});
    mi::CursorController controller{ mt::fake_shared(targets), mt::fake_shared(cursor), default_cursor_image, cursor_observer};

    EXPECT_CALL(*cursor_observer, pointer_unusable()).Times(1);

    // Controller starts in pointer_unusable state, so need to first transition to pointer_usable
    controller.pointer_usable();

    // Change state, trigger notification
    controller.pointer_unusable();
    // No state change, no notification triggered
    controller.pointer_unusable();
}

TEST_F(TestCursorController, cursor_is_shown_when_pointing_becomes_usable)
{
    StubScene targets({});
    EXPECT_CALL(cursor, hide()).Times(1);
    mi::CursorController controller{ mt::fake_shared(targets), mt::fake_shared(cursor), default_cursor_image, cursor_observer};
    Mock::VerifyAndClearExpectations(&cursor);

    EXPECT_CALL(cursor, show(_)).Times(1);
    controller.pointer_usable();
}

TEST_F(TestCursorController, cursor_is_hidden_when_pointing_becomes_unusable)
{
    StubScene targets({});
    EXPECT_CALL(cursor, hide()).Times(1);
    mi::CursorController controller{ mt::fake_shared(targets), mt::fake_shared(cursor), default_cursor_image, cursor_observer};
    EXPECT_CALL(cursor, show(_)).Times(1);
    controller.pointer_usable();
    Mock::VerifyAndClearExpectations(&cursor);

    EXPECT_CALL(cursor, hide()).Times(1);
    controller.pointer_unusable();
}

TEST_F(TestCursorController, changed_cursor_image_is_not_shown_until_pointing_becomes_usable)
{
    StubInputSurface surface{rect_0_0_1_1,
                             std::make_shared<NamedCursorImage>(cursor_name_1)};
    StubScene targets({mt::fake_shared(surface)});

    EXPECT_CALL(cursor, hide()).Times(AnyNumber());
    mi::CursorController controller{ mt::fake_shared(targets), mt::fake_shared(cursor), default_cursor_image, cursor_observer};

    surface.set_cursor_image_without_notifications(
        std::make_shared<NamedCursorImage>(cursor_name_2));
    surface.post_frame();
    Mock::VerifyAndClearExpectations(&cursor);

    EXPECT_CALL(cursor, show(CursorNamed(cursor_name_2))).Times(1);
    controller.pointer_usable();
}

namespace
{
// We wrap mi::CursorController to simplify the setup expected by the majority of tests
struct TestController : mi::CursorController
{
    TestController(
        mi::Scene& targets,
        mtd::MockCursor& cursor,
        std::shared_ptr<mg::CursorImage> const& default_cursor_image,
        std::shared_ptr<mtd::MockCursorObserver> const& cursor_observer) :
        CursorController(
            (EXPECT_CALL(cursor, hide()).Times(AnyNumber()), mt::fake_shared(targets)),
            mt::fake_shared(cursor),
            default_cursor_image,
            cursor_observer)
    {
        EXPECT_CALL(cursor, show(_)).Times(AnyNumber());
        pointer_usable();
        Mock::VerifyAndClearExpectations(&cursor);
    }
};
}

TEST_F(TestCursorController, moves_cursor)
{
    StubScene targets({});

    TestController controller{targets, cursor, default_cursor_image, cursor_observer};

    InSequence seq;
    EXPECT_CALL(cursor, move_to(geom::Point{geom::X{1.0f}, geom::Y{1.0f}}));
    EXPECT_CALL(cursor, move_to(geom::Point{geom::X{0.0f}, geom::Y{0.0f}}));

    controller.cursor_moved_to(1.0f, 1.0f);
    controller.cursor_moved_to(0.0f, 0.0f);
}

TEST_F(TestCursorController, updates_cursor_image_when_entering_surface)
{
    auto cursor_image = std::make_shared<NamedCursorImage>(cursor_name_1);
    StubInputSurface surface{rect_1_1_1_1, cursor_image};
    StubScene targets({mt::fake_shared(surface)});

    TestController controller{targets, cursor, default_cursor_image, cursor_observer};

    // The controller should update the Cursor and also notify observers
    EXPECT_CALL(cursor, move_to(_)).Times(AtLeast(1));
    EXPECT_CALL(cursor, show(CursorNamed(cursor_name_1))).Times(1);
    EXPECT_CALL(*cursor_observer, image_set_to(Eq(cursor_image)));

    controller.cursor_moved_to(1.0f, 1.0f);
}

TEST_F(TestCursorController, surface_with_no_cursor_image_hides_cursor)
{
    StubInputSurface surface{rect_1_1_1_1,
        nullptr};
    StubScene targets({mt::fake_shared(surface)});

    TestController controller{targets, cursor, default_cursor_image, cursor_observer};

    EXPECT_CALL(cursor, move_to(_)).Times(AtLeast(1));
    EXPECT_CALL(cursor, hide()).Times(1);
    EXPECT_CALL(*cursor_observer, image_set_to(IsNull()));

    controller.cursor_moved_to(1.0f, 1.0f);
}

TEST_F(TestCursorController, takes_cursor_image_from_topmost_surface)
{
    StubInputSurface surface_1{rect_1_1_1_1, std::make_shared<NamedCursorImage>(cursor_name_1)};
    StubInputSurface surface_2{rect_1_1_1_1, std::make_shared<NamedCursorImage>(cursor_name_2)};
    StubScene targets({mt::fake_shared(surface_1), mt::fake_shared(surface_2)});

    TestController controller{targets, cursor, default_cursor_image, cursor_observer};

    EXPECT_CALL(cursor, move_to(_)).Times(AtLeast(1));
    EXPECT_CALL(cursor, show(CursorNamed(cursor_name_2))).Times(1);
    EXPECT_CALL(*cursor_observer, image_set_to(CursorNamed(cursor_name_2))).Times(1);

    controller.cursor_moved_to(1.0f, 1.0f);
}

TEST_F(TestCursorController, restores_cursor_when_leaving_surface)
{
    StubInputSurface surface{rect_1_1_1_1,
        std::make_shared<NamedCursorImage>(cursor_name_1)};
    StubScene targets({mt::fake_shared(surface)});

    TestController controller{targets, cursor, default_cursor_image, cursor_observer};

    EXPECT_CALL(cursor, move_to(_)).Times(AtLeast(1));

    {
        InSequence seq;
        EXPECT_CALL(cursor, show(CursorNamed(cursor_name_1))).Times(1);
        EXPECT_CALL(cursor, show(DefaultCursorImage())).Times(1);
    }
    {
        InSequence seq;
        EXPECT_CALL(*cursor_observer, image_set_to(CursorNamed(cursor_name_1)));
        EXPECT_CALL(*cursor_observer, image_set_to(DefaultCursorImage()));
    }

    controller.cursor_moved_to(1.0f, 1.0f);
    controller.cursor_moved_to(2.0f, 2.0f);
}

TEST_F(TestCursorController, change_in_cursor_request_triggers_image_update_without_cursor_motion)
{
    StubInputSurface surface{rect_1_1_1_1,
        std::make_shared<NamedCursorImage>(cursor_name_1)};
    StubScene targets({mt::fake_shared(surface)});

    TestController controller{targets, cursor, default_cursor_image, cursor_observer};

    EXPECT_CALL(cursor, move_to(_)).Times(AtLeast(1));
    {
        InSequence seq;
        EXPECT_CALL(cursor, show(CursorNamed(cursor_name_1))).Times(1);
        EXPECT_CALL(cursor, show(CursorNamed(cursor_name_2))).Times(1);
    }
    {
        InSequence seq;
        EXPECT_CALL(*cursor_observer, image_set_to(CursorNamed(cursor_name_1))).Times(1);
        EXPECT_CALL(*cursor_observer, image_set_to(CursorNamed(cursor_name_2))).Times(1);
    }

    controller.cursor_moved_to(1.0f, 1.0f);
    surface.set_cursor_image(std::make_shared<NamedCursorImage>(cursor_name_2));
}

TEST_F(TestCursorController, change_in_scene_triggers_image_update)
{
    // Here we also demonstrate that the cursor begins at 0,0.
    StubInputSurface surface{rect_0_0_1_1,
        std::make_shared<NamedCursorImage>(cursor_name_1)};
    StubScene targets({});

    TestController controller{targets, cursor, default_cursor_image, cursor_observer};

    EXPECT_CALL(cursor, show(CursorNamed(cursor_name_1))).Times(1);
    EXPECT_CALL(*cursor_observer, image_set_to(CursorNamed(cursor_name_1))).Times(1);

    targets.add_surface(mt::fake_shared(surface));
}

TEST_F(TestCursorController, cursor_image_not_reset_needlessly)
{
    auto image = std::make_shared<NamedCursorImage>(cursor_name_1);

    // Here we also demonstrate that the cursor begins at 0,0.
    StubInputSurface surface1{rect_0_0_1_1, image};
    StubInputSurface surface2{rect_0_0_1_1, image};
    StubScene targets({});

    TestController controller{targets, cursor, default_cursor_image, cursor_observer};

    EXPECT_CALL(cursor, show(CursorNamed(cursor_name_1))).Times(1);
    EXPECT_CALL(*cursor_observer, image_set_to(CursorNamed(cursor_name_1))).Times(1);

    targets.add_surface(mt::fake_shared(surface1));
    targets.add_surface(mt::fake_shared(surface2));
}

TEST_F(TestCursorController, updates_cursor_image_when_surface_posts_first_frame)
{
    StubInputSurface surface{rect_0_0_1_1,
        std::make_shared<NamedCursorImage>(cursor_name_1)};
    StubScene targets({mt::fake_shared(surface)});

    TestController controller{targets, cursor, default_cursor_image, cursor_observer};

    surface.set_cursor_image_without_notifications(
        std::make_shared<NamedCursorImage>(cursor_name_2));

    // First post should lead to cursor update
    EXPECT_CALL(cursor, show(CursorNamed(cursor_name_2))).Times(1);
    EXPECT_CALL(*cursor_observer, image_set_to(CursorNamed(cursor_name_2))).Times(1);
    surface.post_frame();
    Mock::VerifyAndClearExpectations(&cursor);
    Mock::VerifyAndClearExpectations(cursor_observer.get());

    // Second post should have no effect
    EXPECT_CALL(cursor, show(_)).Times(0);
    EXPECT_CALL(*cursor_observer, image_set_to(_)).Times(0);
    surface.post_frame();
}

TEST_F(TestCursorController, zero_sized_image_hides_cursor)
{
    auto image = std::make_shared<ZeroSizedCursorImage>();

    // Here we also demonstrate that the cursor begins at 0,0.
    StubInputSurface surface{rect_0_0_1_1, image};
    StubScene targets({});

    TestController controller{targets, cursor, default_cursor_image, cursor_observer};

    EXPECT_CALL(cursor, hide()).Times(1);
    EXPECT_CALL(*cursor_observer, image_set_to(IsNull())).Times(1);

    targets.add_surface(mt::fake_shared(surface));
}

TEST_F(TestCursorController, forwards_cursor_moved_to)
{
    StubScene targets{};

    TestController controller{targets, cursor, default_cursor_image, cursor_observer};

    float const abs_x = 2.3, abs_y = 3.0;
    EXPECT_CALL(*cursor_observer, cursor_moved_to(abs_x, abs_y));

    controller.cursor_moved_to(abs_x, abs_y);
}

TEST_F(TestCursorController, set_hidden_updates_cursor_and_pointer_visibility)
{
    StubScene targets{};
    TestController controller{targets, cursor, default_cursor_image, cursor_observer};

    {
        InSequence sequence;
        EXPECT_CALL(cursor, hide()).Times(AtLeast(1));
        EXPECT_CALL(*cursor_observer, pointer_unusable()).Times(1);
        EXPECT_CALL(*cursor_observer, pointer_usable()).Times(1);
        EXPECT_CALL(cursor, show(_)).Times(1);
    }
    controller.set_hidden(true);
    controller.set_hidden(false);
}

TEST_F(TestCursorController, cursor_image_change_is_not_shown_while_hidden)
{
    StubInputSurface surface{rect_1_1_1_1, std::make_shared<NamedCursorImage>(cursor_name_1)};
    StubScene targets({mt::fake_shared(surface)});
    TestController controller{targets, cursor, default_cursor_image, cursor_observer};
    controller.set_hidden(true);

    EXPECT_CALL(cursor, show(_)).Times(0);

    controller.cursor_moved_to(1.0f, 1.0f);
}

TEST_F(TestCursorController, cursor_stays_hidden_when_hidden_during_image_update)
{
    completes_without_deadlock([&]
    {
        StubScene targets{};
        TestController controller{targets, cursor, default_cursor_image, cursor_observer};
        auto image = std::make_shared<NamedCursorImage>(cursor_name_1);
        auto newer_image = std::make_shared<NamedCursorImage>(cursor_name_2);

        std::promise<void> show_started;
        std::promise<void> release_show;
        auto release_show_future = release_show.get_future().share();
        std::atomic<bool> shown{true};
        std::atomic<bool> first_show{true};

        EXPECT_CALL(cursor, show(_)).WillRepeatedly([&](auto const&)
            {
                if (first_show.exchange(false))
                {
                    show_started.set_value();
                    release_show_future.wait();
                }
                shown = true;
            });
        EXPECT_CALL(cursor, hide()).WillRepeatedly([&] { shown = false; });
        EXPECT_CALL(*cursor_observer, image_set_to(Eq(image))).Times(0);
        EXPECT_CALL(*cursor_observer, image_set_to(Eq(newer_image))).Times(1);

        std::thread image_update{[&] { controller.image_set_to(image); }};
        if (show_started.get_future().wait_for(std::chrono::seconds{1}) != std::future_status::ready)
        {
            release_show.set_value();
            image_update.join();
            FAIL() << "Cursor image update did not attempt to show the cursor";
        }

        controller.image_set_to(newer_image);
        controller.set_hidden(true);

        release_show.set_value();
        image_update.join();

        EXPECT_FALSE(shown);
        Mock::VerifyAndClearExpectations(&cursor);
        Mock::VerifyAndClearExpectations(cursor_observer.get());
    });
}

TEST_F(TestCursorController, image_notifications_remain_ordered_when_an_observer_is_slow)
{
    completes_without_deadlock([&]
    {
        StubScene targets{};
        TestController controller{targets, cursor, default_cursor_image, cursor_observer};
        auto const first = std::make_shared<NamedCursorImage>(cursor_name_1);
        auto const second = std::make_shared<NamedCursorImage>(cursor_name_2);
        std::promise<void> first_started;
        std::promise<void> release_first;
        auto release = release_first.get_future().share();
        std::mutex received_guard;
        std::vector<std::shared_ptr<mg::CursorImage>> received;

        EXPECT_CALL(*cursor_observer, image_set_to(_)).Times(2).WillRepeatedly([&](auto image)
            {
                if (image == first)
                {
                    first_started.set_value();
                    release.wait();
                }
                std::lock_guard lock{received_guard};
                received.push_back(image);
            });

        std::thread first_update{[&] { controller.image_set_to(first); }};
        auto const status = first_started.get_future().wait_for(std::chrono::seconds{2});
        if (status == std::future_status::ready)
            controller.image_set_to(second);
        release_first.set_value();
        first_update.join();

        ASSERT_EQ(status, std::future_status::ready);
        EXPECT_THAT(received, ElementsAre(first, second));
        Mock::VerifyAndClearExpectations(cursor_observer.get());
    });
}

TEST_F(TestCursorController, image_observer_may_reenter_with_a_new_image)
{
    completes_without_deadlock([&]
    {
        StubScene targets{};
        TestController controller{targets, cursor, default_cursor_image, cursor_observer};
        auto const first = std::make_shared<NamedCursorImage>(cursor_name_1);
        auto const second = std::make_shared<NamedCursorImage>(cursor_name_2);
        std::vector<std::shared_ptr<mg::CursorImage>> received;
        bool in_callback{false};

        EXPECT_CALL(*cursor_observer, image_set_to(_)).Times(2).WillRepeatedly([&](auto image)
            {
                EXPECT_FALSE(in_callback);
                in_callback = true;
                if (image == first)
                    controller.image_set_to(second);
                received.push_back(image);
                in_callback = false;
            });

        controller.image_set_to(first);
        EXPECT_THAT(received, ElementsAre(first, second));
        Mock::VerifyAndClearExpectations(cursor_observer.get());
    });
}

// The software cursor emits scene_changed() from show() and hide(), which re-enters the controller
TEST_F(TestCursorController, cursor_may_reenter_controller_from_show_and_hide)
{
    completes_without_deadlock([&]
    {
        StubScene targets{};
        TestController controller{targets, cursor, default_cursor_image, cursor_observer};
        auto image = std::make_shared<NamedCursorImage>(cursor_name_1);

        ON_CALL(cursor, show(_)).WillByDefault([&](auto const&) { controller.update_cursor_image(); });
        ON_CALL(cursor, hide()).WillByDefault([&] { controller.update_cursor_image(); });

        controller.image_set_to(image);
        controller.set_hidden(true);
        controller.set_hidden(false);
        controller.pointer_unusable();
        controller.pointer_usable();
    });
}

TEST_F(TestCursorController, first_pointing_device_shows_a_previously_hidden_cursor)
{
    StubScene targets{};
    TestController controller{targets, cursor, default_cursor_image, cursor_observer};
    controller.pointer_unusable();
    controller.set_hidden(true);

    EXPECT_CALL(cursor, show(_)).Times(1);
    EXPECT_CALL(*cursor_observer, pointer_usable()).Times(1);

    controller.pointer_usable();
}

struct TestCursorControllerDragIcon : public TestCursorController
{
    NiceMock<mtd::MockCursor> cursor;
    StubScene targets{};
    TestController controller{targets, cursor, default_cursor_image, cursor_observer};
};

TEST_F(TestCursorControllerDragIcon, when_drag_icon_is_set_it_is_moved_to_cursor_location)
{
    {
        auto const drag_icon = std::make_shared<testing::NiceMock<mtd::MockSurface>>();

        EXPECT_CALL(*drag_icon, move_to(initial_cursor_position)).Times(1);

        controller.set_drag_icon(drag_icon);
    }

    controller.cursor_moved_to(another_cursor_position.x.as_int(), another_cursor_position.y.as_int());

    {
        auto const drag_icon = std::make_shared<testing::NiceMock<mtd::MockSurface>>();

        EXPECT_CALL(*drag_icon, move_to(another_cursor_position)).Times(1);

        controller.set_drag_icon(drag_icon);
    }
}

TEST_F(TestCursorControllerDragIcon, given_drag_icon_is_set_when_cursor_moves_it_moves)
{
    auto const drag_icon = std::make_shared<testing::NiceMock<mtd::MockSurface>>();
    controller.set_drag_icon(drag_icon);

    EXPECT_CALL(*drag_icon, move_to(another_cursor_position)).Times(1);
    controller.cursor_moved_to(another_cursor_position.x.as_int(), another_cursor_position.y.as_int());
}

TEST_F(TestCursorControllerDragIcon, given_drag_icon_is_set_when_cursor_hidden_it_hides)
{
    auto const drag_icon = std::make_shared<testing::NiceMock<mtd::MockSurface>>();
    controller.set_drag_icon(drag_icon);

    EXPECT_CALL(*drag_icon, hide()).Times(1);
    controller.pointer_unusable();
}

TEST_F(TestCursorControllerDragIcon, given_drag_icon_is_set_when_cursor_unhidden_it_shows)
{
    auto const drag_icon = std::make_shared<testing::NiceMock<mtd::MockSurface>>();
    controller.pointer_unusable();
    controller.set_drag_icon(drag_icon);

    EXPECT_CALL(*drag_icon, show()).Times(1);
    controller.pointer_usable();
}
