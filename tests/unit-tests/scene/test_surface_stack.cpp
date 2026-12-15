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

#include <mir/test/doubles/stub_buffer.h>
#include "src/server/scene/surface_stack.h"
#include "src/server/scene/rendering_tracker.h"
#include <mir/compositor/stream.h>
#include <mir/geometry/rectangle.h>
#include <mir/scene/observer.h>
#include <mir/scene/surface_scene.h>
#include <mir/compositor/scene_element.h>
#include "src/server/report/null_report_factory.h"
#include <mir/scene/basic_surface.h>
#include <mir/test/fake_shared.h>
#include <mir/test/doubles/fake_display_configuration_observer_registrar.h>
#include <mir/test/doubles/stub_buffer_stream.h>
#include <mir/test/doubles/stub_renderable.h>
#include <mir/test/doubles/mock_buffer_stream.h>
#include <mir/test/doubles/explicit_executor.h>
#include <mir/executor.h>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string_view>

namespace mc = mir::compositor;
namespace mg = mir::graphics;
namespace ms = mir::scene;
namespace msh = mir::shell;
namespace mi = mir::input;
namespace geom = mir::geometry;
namespace mt = mir::test;
namespace mtd = mir::test::doubles;
namespace mr = mir::report;
namespace mf = mir::frontend;
namespace mw = mir::wayland;

namespace
{

MATCHER_P(SurfaceWithInputReceptionMode, mode, "")
{
    return arg->reception_mode() == mode;
}

MATCHER_P(SceneElementForStream, stream, "")
{
    return arg->renderable()->id() == stream.get();
}

MATCHER_P(HasSceneElementState, expected, "")
{
    return arg.state() == expected;
}

MATCHER_P(LockedEq, value, "")
{
    return arg.lock() == value;
}

struct MockCallback
{
    MOCK_METHOD(void, call, (), ());
};

struct MockSceneObserver : public ms::Observer
{
    MOCK_METHOD(void, surface_added, (std::shared_ptr<ms::Surface> const&), (override));
    MOCK_METHOD(void, surface_removed, (std::shared_ptr<ms::Surface> const&), (override));
    MOCK_METHOD(void, surfaces_reordered, (ms::SurfaceSet const&), (override));
    MOCK_METHOD(void, scene_changed, (), (override));

    MOCK_METHOD(void, surface_exists, (std::shared_ptr<ms::Surface> const&), (override));
    MOCK_METHOD(void, end_observation, (), (override));
};

struct StubSurface : public ms::BasicSurface
{
    StubSurface(std::shared_ptr<mc::BufferStream> stream, mir::Executor& executor) :
        ms::BasicSurface(
            "stub",
            {{-1, -1}, {2, 2}},
            mir_pointer_unconfined,
            std::list<ms::StreamInfo> { { stream, {}} },
            {},
            mr::null_scene_report(),
            std::make_shared<mtd::FakeDisplayConfigurationObserverRegistrar>()),
        executor{executor}
    {
    }

    void register_interest(std::weak_ptr<ms::SurfaceObserver> const& observer)
    {
        BasicSurface::register_interest(observer, executor);
    }

    void register_interest(std::weak_ptr<ms::SurfaceObserver> const& observer, mir::Executor&)
    {
        register_interest(observer);
    }

    auto generate_renderables(mc::CompositorID id) const
        -> std::pair<mg::RenderableList, ms::Surface::RenderableState> override
    {
        auto generated = BasicSurface::generate_renderables(id);
        generated.second = renderable_state;
        return generated;
    }

    void set_renderable_state(ms::Surface::RenderableState state)
    {
        renderable_state = state;
    }

    mir::Executor& executor;
    ms::Surface::RenderableState renderable_state{ms::Surface::RenderableState::Latest};
};

struct PlainRenderableSurface : StubSurface
{
    using StubSurface::StubSurface;

    auto generate_renderables(mc::CompositorID) const
        -> std::pair<mg::RenderableList, ms::Surface::RenderableState> override
    {
        return {{
            std::make_shared<mtd::StubRenderable>(geom::Rectangle{{0, 0}, {10, 10}})},
            ms::Surface::RenderableState::Latest};
    }
};

struct MockSessionLockObserver : public ms::SessionLockObserver
{
    MOCK_METHOD((void), on_lock, (), (override));
    MOCK_METHOD((void), on_unlock, (), (override));
};

struct SurfaceStack : public ::testing::Test
{
    void SetUp() override
    {
        using namespace testing;

        stub_surface1 = std::make_shared<StubSurface>(stub_buffer_stream1, executor);
        stub_surface2 = std::make_shared<StubSurface>(stub_buffer_stream2, executor);
        stub_surface3 = std::make_shared<StubSurface>(stub_buffer_stream3, executor);
        invisible_stub_surface = std::make_shared<StubSurface>(std::make_shared<mtd::StubBufferStream>(), executor);
        invisible_stub_surface->hide();
    }

    void TearDown() override
    {
        executor.execute();
    }

    std::shared_ptr<mc::BufferStream> stub_buffer_stream1 = std::make_shared<mtd::StubBufferStream>();
    std::shared_ptr<mc::BufferStream> stub_buffer_stream2 = std::make_shared<mtd::StubBufferStream>();
    std::shared_ptr<mc::BufferStream> stub_buffer_stream3 = std::make_shared<mtd::StubBufferStream>();

    std::shared_ptr<ms::Surface> stub_surface1;
    std::shared_ptr<ms::Surface> stub_surface2;
    std::shared_ptr<ms::Surface> stub_surface3;
    std::shared_ptr<ms::Surface> invisible_stub_surface;

    std::shared_ptr<ms::SceneReport> const report = mr::null_scene_report();
    // The surface stack must be a shared pointer so shared_from_this() works
    std::shared_ptr<ms::SurfaceStack> shared_stack = std::make_shared<ms::SurfaceStack>(report);
    ms::SurfaceStack& stack = *shared_stack;
    void const* compositor_id{&stack};
    mtd::ExplicitExecutor executor;
    std::shared_ptr<mtd::FakeDisplayConfigurationObserverRegistrar> const display_config_registrar =
        std::make_shared<mtd::FakeDisplayConfigurationObserverRegistrar>();
};

auto submit_buffer(std::shared_ptr<mc::Stream> const& stream, std::shared_ptr<mg::Buffer> const& buffer)
{
    stream->submit_buffer(buffer, buffer->size(), {{0, 0}, geom::SizeD{buffer->size()}});
}

auto add_visible_surface(
    ms::SurfaceStack& stack,
    std::shared_ptr<mc::Stream> const& stream,
    mir::Executor& executor,
    std::shared_ptr<mg::Buffer> const& buffer = std::make_shared<mtd::StubBuffer>(geom::Size{10, 10}))
    -> std::shared_ptr<StubSurface>
{
    auto const surface = std::make_shared<StubSurface>(stream, executor);
    submit_buffer(stream, buffer);
    stack.add_surface(surface, mi::InputReceptionMode::normal);
    return surface;
}

void record_generation(ms::SurfaceStack& stack, mc::CompositorID cid, mc::CompositionGeneration generation)
{
    for (auto const& element : stack.scene_elements_for(cid))
    {
        // A real compositor draws (and therefore claims) the buffer before
        // recording the generation.
        (void)element->renderable()->buffer();
        element->composited_in(generation);
    }
}

auto last_generation(
    ms::SurfaceStack& stack,
    mc::CompositorID cid,
    std::shared_ptr<mc::BufferStream> const& stream) -> std::optional<mc::CompositionGeneration>
{
    auto const elements = stack.scene_elements_for(cid);
    auto const it = std::ranges::find_if(elements, [&](auto const& element)
        {
            return element->renderable()->id() == stream.get();
        });
    if (it == elements.end())
        return std::nullopt;
    return (*it)->last_composited_in();
}

}

TEST_F(SurfaceStack, owns_surface_from_add_to_remove)
{
    using namespace testing;

    auto const use_count = stub_surface1.use_count();

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);

    EXPECT_THAT(stub_surface1.use_count(), Gt(use_count));

    stack.remove_surface(stub_surface1);

    EXPECT_THAT(stub_surface1.use_count(), Eq(use_count));
}

TEST_F(SurfaceStack, stacking_order)
{
    using namespace testing;

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface2, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface3, mi::InputReceptionMode::normal);

    EXPECT_THAT(
        stack.scene_elements_for(compositor_id),
        ElementsAre(
            SceneElementForStream(stub_buffer_stream1),
            SceneElementForStream(stub_buffer_stream2),
            SceneElementForStream(stub_buffer_stream3)));
}

TEST_F(SurfaceStack, scene_elements_are_latest_when_all_surfaces_are_latest)
{
    using namespace testing;

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface2, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface3, mi::InputReceptionMode::normal);

    EXPECT_THAT(
        stack.scene_elements_for(compositor_id),
        Each(Pointee(HasSceneElementState(mc::SceneElement::SceneElementState::Latest))));
}

TEST_F(SurfaceStack, scene_elements_indicate_which_surface_has_newer_buffers)
{
    using namespace testing;

    std::static_pointer_cast<StubSurface>(stub_surface2)->set_renderable_state(
        ms::Surface::RenderableState::NewerBufferAvailable);
    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface2, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface3, mi::InputReceptionMode::normal);

    EXPECT_THAT(
        stack.scene_elements_for(compositor_id),
        ElementsAre(
            Pointee(HasSceneElementState(mc::SceneElement::SceneElementState::Latest)),
            Pointee(HasSceneElementState(mc::SceneElement::SceneElementState::NewerBufferAvailable)),
            Pointee(HasSceneElementState(mc::SceneElement::SceneElementState::Latest))));
}

TEST_F(SurfaceStack, scene_elements_for_ignores_hidden_surfaces_with_newer_buffers)
{
    using namespace testing;

    std::static_pointer_cast<StubSurface>(invisible_stub_surface)->set_renderable_state(
        ms::Surface::RenderableState::NewerBufferAvailable);
    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_surface(invisible_stub_surface, mi::InputReceptionMode::normal);

    EXPECT_THAT(
        stack.scene_elements_for(compositor_id),
        ElementsAre(Pointee(HasSceneElementState(mc::SceneElement::SceneElementState::Latest))));
}

TEST_F(SurfaceStack, stacking_order_with_multiple_buffer_streams)
{
    using namespace testing;
    auto stub_stream0 = std::make_shared<mtd::StubBufferStream>();
    auto stub_stream1 = std::make_shared<mtd::StubBufferStream>();
    auto stub_stream2 = std::make_shared<mtd::StubBufferStream>();
    std::list<ms::StreamInfo> streams = {
        { stub_buffer_stream1, {0,0}},
        { stub_stream0, {2,2}},
        { stub_stream1, {2,3}},
    };
    stub_surface1->set_streams(streams);

    streams = {
        { stub_stream2, {2,4}},
        { stub_buffer_stream3, {0,0}}
    };
    stub_surface3->set_streams(streams);

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface2, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface3, mi::InputReceptionMode::normal);

    EXPECT_THAT(
        stack.scene_elements_for(compositor_id),
        ElementsAre(
            SceneElementForStream(stub_buffer_stream1),
            SceneElementForStream(stub_stream0),
            SceneElementForStream(stub_stream1),
            SceneElementForStream(stub_buffer_stream2),
            SceneElementForStream(stub_stream2),
            SceneElementForStream(stub_buffer_stream3)
        ));
}

TEST_F(SurfaceStack, scene_snapshot_omits_invisible_surfaces)
{
    using namespace testing;

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_surface(invisible_stub_surface, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface2, mi::InputReceptionMode::normal);

    EXPECT_THAT(
        stack.scene_elements_for(compositor_id),
        ElementsAre(
            SceneElementForStream(stub_buffer_stream1),
            SceneElementForStream(stub_buffer_stream2)));
}

TEST_F(SurfaceStack, surfaces_are_emitted_by_layer)
{
    using namespace testing;

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface3, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface2, mi::InputReceptionMode::normal);

    EXPECT_THAT(
        stack.scene_elements_for(compositor_id),
        ElementsAre(
            SceneElementForStream(stub_buffer_stream1),
            SceneElementForStream(stub_buffer_stream3),
            SceneElementForStream(stub_buffer_stream2)));
}


TEST_F(SurfaceStack, input_registrar_is_notified_of_input_monitor_scene)
{
    using namespace ::testing;

    MockSceneObserver observer;

    stack.add_observer(mt::fake_shared(observer));

    Sequence seq;
    EXPECT_CALL(observer, surface_added(SurfaceWithInputReceptionMode(mi::InputReceptionMode::receives_all_input)))
        .InSequence(seq);
    EXPECT_CALL(observer, surface_removed(_))
        .InSequence(seq);

    stack.add_surface(stub_surface1, mi::InputReceptionMode::receives_all_input);
    stack.remove_surface(stub_surface1);
}

TEST_F(SurfaceStack, raise_to_top_alters_render_ordering)
{
    using namespace ::testing;

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface2, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface3, mi::InputReceptionMode::normal);

    EXPECT_THAT(
        stack.scene_elements_for(compositor_id),
        ElementsAre(
            SceneElementForStream(stub_buffer_stream1),
            SceneElementForStream(stub_buffer_stream2),
            SceneElementForStream(stub_buffer_stream3)));

    stack.raise(stub_surface1);

    EXPECT_THAT(
        stack.scene_elements_for(compositor_id),
        ElementsAre(
            SceneElementForStream(stub_buffer_stream2),
            SceneElementForStream(stub_buffer_stream3),
            SceneElementForStream(stub_buffer_stream1)));
}

TEST_F(SurfaceStack, raise_throw_behavior)
{
    using namespace ::testing;

    std::shared_ptr<ms::BasicSurface> null_surface{nullptr};
    EXPECT_THROW({
            stack.raise(null_surface);
    }, std::runtime_error);
}

TEST_F(SurfaceStack, generate_elementelements)
{
    using namespace testing;

    size_t num_surfaces{3};

    std::vector<std::shared_ptr<ms::Surface>> surfaces;
    for(auto i = 0u; i < num_surfaces; i++)
    {
        auto const surface = std::make_shared<ms::BasicSurface>(
            std::string("stub"),
            geom::Rectangle{geom::Point{3 * i, 4 * i},geom::Size{1 * i, 2 * i}},
            mir_pointer_unconfined,
            std::list<ms::StreamInfo> { { std::make_shared<mtd::StubBufferStream>(), {}} },
            std::shared_ptr<mg::CursorImage>(),
            report,
            display_config_registrar);

        surfaces.emplace_back(surface);
        stack.add_surface(surface, mi::InputReceptionMode::normal);
    }

    auto const elements = stack.scene_elements_for(compositor_id);

    ASSERT_THAT(elements.size(), Eq(num_surfaces));

    auto surface_it = surfaces.begin();
    for(auto& element : elements)
    {
        EXPECT_THAT(element->renderable()->screen_position().top_left, Eq((*surface_it++)->top_left()));
    }

    for(auto& surface : surfaces)
        stack.remove_surface(surface);
}

TEST_F(SurfaceStack, scene_observer_notified_of_add_and_remove)
{
    using namespace ::testing;

    MockSceneObserver observer;

    InSequence seq;
    EXPECT_CALL(observer, surface_added(stub_surface1)).Times(1);
    EXPECT_CALL(observer, surface_removed(stub_surface1))
        .Times(1);

    stack.add_observer(mt::fake_shared(observer));

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.remove_surface(stub_surface1);
}

TEST_F(SurfaceStack, multiple_observers)
{
    using namespace ::testing;

    MockSceneObserver observer1, observer2;

    InSequence seq;
    EXPECT_CALL(observer1, surface_added(stub_surface1)).Times(1);
    EXPECT_CALL(observer2, surface_added(stub_surface1)).Times(1);

    stack.add_observer(mt::fake_shared(observer1));
    stack.add_observer(mt::fake_shared(observer2));

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
}

TEST_F(SurfaceStack, remove_scene_observer)
{
    using namespace ::testing;

    MockSceneObserver observer;

    InSequence seq;
    EXPECT_CALL(observer, surface_added(stub_surface1)).Times(1);
    // We remove the scene observer before removing the surface, and thus
    // expect to NOT see the surface_removed call
    EXPECT_CALL(observer, end_observation()).Times(1);
    EXPECT_CALL(observer, surface_removed(stub_surface1))
        .Times(0);

    stack.add_observer(mt::fake_shared(observer));

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.remove_observer(mt::fake_shared(observer));

    stack.remove_surface(stub_surface1);
}

// Many clients of the scene observer wish to install surface observers to monitor surface
// notifications. We offer them a surface_exists event for existing surfaces to give them
// a chance to do this.
TEST_F(SurfaceStack, scene_observer_informed_of_existing_surfaces)
{
    using namespace ::testing;

    MockSceneObserver observer;

    InSequence seq;
    EXPECT_CALL(observer, surface_exists(stub_surface2)).Times(1);
    EXPECT_CALL(observer, surface_exists(stub_surface1)).Times(1);

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface2, mi::InputReceptionMode::normal);

    stack.add_observer(mt::fake_shared(observer));
}

TEST_F(SurfaceStack, scene_observer_can_query_scene_within_surface_exists_notification)
{
    using namespace ::testing;

    MockSceneObserver observer;

    auto const scene_query = [&](auto...){
        EXPECT_THAT(stack.input_surface_at({}).get(), Eq(stub_surface1.get()));
    };
    EXPECT_CALL(observer, surface_exists(stub_surface1)).Times(1)
        .WillOnce(scene_query);

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_observer(mt::fake_shared(observer));
}

TEST_F(SurfaceStack, scene_observer_can_async_query_scene_within_surface_exists_notification)
{
    using namespace ::testing;

    MockSceneObserver observer;

    auto const scene_query = [&](auto...){
        EXPECT_THAT(stack.input_surface_at({}).get(), Eq(stub_surface1.get()));
    };

    auto const async_scene_query = [&](auto...){
        std::async(std::launch::async, scene_query).wait();
    };

    EXPECT_CALL(observer, surface_exists(stub_surface1)).Times(1)
        .WillOnce(async_scene_query);

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_observer(mt::fake_shared(observer));
}


TEST_F(SurfaceStack, scene_observer_can_remove_surface_from_scene_within_surface_exists_notification)
{
    using namespace ::testing;

    MockSceneObserver observer;

    auto const surface_removal = [&](auto...){
        stack.remove_surface(stub_surface1);
    };
    EXPECT_CALL(observer, surface_exists(stub_surface1)).Times(1)
        .WillOnce(surface_removal);

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_observer(mt::fake_shared(observer));
}

TEST_F(SurfaceStack, surfaces_reordered)
{
    using namespace ::testing;

    MockSceneObserver observer;

    EXPECT_CALL(observer, surface_added(_)).Times(AnyNumber());
    EXPECT_CALL(observer, surface_removed(_)).Times(AnyNumber());

    EXPECT_CALL(
        observer,
        surfaces_reordered(UnorderedElementsAre(LockedEq(stub_surface1))))
        .Times(1);

    stack.add_observer(mt::fake_shared(observer));

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface2, mi::InputReceptionMode::normal);
    stack.raise(stub_surface1);
}

TEST_F(SurfaceStack, surface_stacking_order)
{
    using namespace ::testing;

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface2, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface3, mi::InputReceptionMode::normal);
    stack.raise(stub_surface2);

    EXPECT_THAT(
        stack.stacking_order_of({stub_surface2, stub_surface3}),
        ElementsAre(LockedEq(stub_surface3), LockedEq(stub_surface2)));
}

TEST_F(SurfaceStack, scene_elements_hold_snapshot_of_positioning_info)
{
    size_t num_surfaces{3};

    std::vector<std::shared_ptr<ms::Surface>> surfaces;
    for(auto i = 0u; i < num_surfaces; i++)
    {
        auto const surface = std::make_shared<ms::BasicSurface>(
            std::string("stub"),
            geom::Rectangle{geom::Point{3 * i, 4 * i},geom::Size{1 * i, 2 * i}},
            mir_pointer_unconfined,
            std::list<ms::StreamInfo> { { std::make_shared<mtd::StubBufferStream>(), {}} },
            std::shared_ptr<mg::CursorImage>(),
            report,
            display_config_registrar);

        surfaces.emplace_back(surface);
        stack.add_surface(surface, mi::InputReceptionMode::normal);
    }

    auto const elements = stack.scene_elements_for(compositor_id);

    auto const changed_position = geom::Point{43,44};
    for(auto const& surface : surfaces)
        surface->move_to(changed_position);

    //check that the renderables are not at changed_pos
    for(auto& element : elements)
        EXPECT_THAT(changed_position, testing::Ne(element->renderable()->screen_position().top_left));
}

TEST_F(SurfaceStack, generates_scene_elements_that_delay_buffer_acquisition)
{
    using namespace testing;

    auto mock_stream = std::make_shared<NiceMock<mtd::MockBufferStream>>();

    auto const surface = std::make_shared<ms::BasicSurface>(
        std::string("stub"),
        geom::Rectangle{geom::Point{3, 4},geom::Size{1, 2}},
        mir_pointer_unconfined,
        std::list<ms::StreamInfo> { { mock_stream, {}} },
        std::shared_ptr<mg::CursorImage>(),
        report,
        display_config_registrar);
        stack.add_surface(surface, mi::InputReceptionMode::normal);

    auto const elements = stack.scene_elements_for(compositor_id);

    Mock::VerifyAndClearExpectations(mock_stream.get());
    ASSERT_THAT(elements.size(), Eq(1u));
    elements.front()->renderable()->buffer();
}

TEST_F(SurfaceStack, generates_scene_elements_that_allow_only_one_buffer_acquisition)
{
    using namespace testing;

    auto mock_stream = std::make_shared<NiceMock<mtd::MockBufferStream>>();

    auto const surface = std::make_shared<ms::BasicSurface>(
        std::string("stub"),
        geom::Rectangle{geom::Point{3, 4},geom::Size{1, 2}},
        mir_pointer_unconfined,
        std::list<ms::StreamInfo> { { mock_stream, {}} },
        std::shared_ptr<mg::CursorImage>(),
        report,
        display_config_registrar);
        stack.add_surface(surface, mi::InputReceptionMode::normal);

    auto const elements = stack.scene_elements_for(compositor_id);
    ASSERT_THAT(elements.size(), Eq(1u));
    elements.front()->renderable()->buffer();
    elements.front()->renderable()->buffer();
    elements.front()->renderable()->buffer();
}

namespace
{
struct MockConfigureSurface : StubSurface
{
    MockConfigureSurface(mir::Executor& executor) :
        StubSurface{std::make_shared<mtd::StubBufferStream>(), executor}
    {
    }

    MOCK_METHOD(int, configure, (MirWindowAttrib, int), (override));
};
}

TEST_F(SurfaceStack, occludes_not_rendered_surface)
{
    using namespace testing;

    mc::CompositorID const compositor_id2{&compositor_id};

    stack.register_compositor(compositor_id);
    stack.register_compositor(compositor_id2);

    auto const mock_surface = std::make_shared<MockConfigureSurface>(executor);
    mock_surface->show();

    stack.add_surface(mock_surface, mi::InputReceptionMode::normal);

    auto const elements = stack.scene_elements_for(compositor_id);
    ASSERT_THAT(elements.size(), Eq(1u));
    auto const elements2 = stack.scene_elements_for(compositor_id2);
    ASSERT_THAT(elements2.size(), Eq(1u));

    EXPECT_CALL(*mock_surface, configure(mir_window_attrib_visibility, mir_window_visibility_occluded));

    elements.back()->occluded();
    elements2.back()->occluded();
}

TEST_F(SurfaceStack, exposes_rendered_surface)
{
    using namespace testing;

    mc::CompositorID const compositor_id2{&compositor_id};

    stack.register_compositor(compositor_id);
    stack.register_compositor(compositor_id2);

    auto const mock_surface = std::make_shared<MockConfigureSurface>(executor);
    stack.add_surface(mock_surface, mi::InputReceptionMode::normal);

    auto const elements = stack.scene_elements_for(compositor_id);
    ASSERT_THAT(elements.size(), Eq(1u));
    auto const elements2 = stack.scene_elements_for(compositor_id2);
    ASSERT_THAT(elements2.size(), Eq(1u));

    EXPECT_CALL(*mock_surface, configure(mir_window_attrib_visibility, mir_window_visibility_exposed));

    elements.back()->occluded();
    elements2.back()->rendered();
}

TEST_F(SurfaceStack, occludes_surface_when_unregistering_all_compositors_that_rendered_it)
{
    using namespace testing;

    mc::CompositorID const compositor_id2{&compositor_id};
    mc::CompositorID const compositor_id3{&compositor_id2};

    stack.register_compositor(compositor_id);
    stack.register_compositor(compositor_id2);
    stack.register_compositor(compositor_id3);

    auto const mock_surface = std::make_shared<MockConfigureSurface>(executor);
    stack.add_surface(mock_surface, mi::InputReceptionMode::normal);

    auto const elements = stack.scene_elements_for(compositor_id);
    ASSERT_THAT(elements.size(), Eq(1u));
    auto const elements2 = stack.scene_elements_for(compositor_id2);
    ASSERT_THAT(elements2.size(), Eq(1u));
    auto const elements3 = stack.scene_elements_for(compositor_id3);
    ASSERT_THAT(elements3.size(), Eq(1u));

    EXPECT_CALL(*mock_surface, configure(mir_window_attrib_visibility, mir_window_visibility_exposed))
        .Times(2);

    elements.back()->occluded();
    elements2.back()->rendered();
    elements3.back()->rendered();
    executor.execute();

    Mock::VerifyAndClearExpectations(mock_surface.get());

    EXPECT_CALL(*mock_surface, configure(mir_window_attrib_visibility, mir_window_visibility_occluded));

    stack.unregister_compositor(compositor_id2);
    stack.unregister_compositor(compositor_id3);
}

TEST_F(SurfaceStack, observer_can_trigger_state_change_within_notification)
{
    using namespace ::testing;

    MockSceneObserver observer;

    auto const state_changer = [&]{
        stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    };

    //Make sure another thread can also change state
    auto const async_state_changer = [&]{
        std::async(std::launch::async, state_changer).wait();
    };

    EXPECT_CALL(observer, surface_added(stub_surface1)).Times(3)
        .WillOnce(state_changer)
        .WillOnce(async_state_changer)
        .WillOnce(Return());

    stack.add_observer(mt::fake_shared(observer));

    state_changer();
}

TEST_F(SurfaceStack, observer_can_remove_itself_within_notification)
{
    using namespace testing;

    MockSceneObserver observer1;
    MockSceneObserver observer2;
    MockSceneObserver observer3;

    auto const remove_observer = [&]{
        stack.remove_observer(mt::fake_shared(observer2));
    };

    //Both of these observers should still get their notifications
    //regardless of the removal of observer2
    EXPECT_CALL(observer1, surface_added(stub_surface1)).Times(2);
    EXPECT_CALL(observer3, surface_added(stub_surface1)).Times(2);

    InSequence seq;
    EXPECT_CALL(observer2, surface_added(stub_surface1)).Times(1)
         .WillOnce(remove_observer);
    EXPECT_CALL(observer2, end_observation()).Times(1);

    stack.add_observer(mt::fake_shared(observer1));
    stack.add_observer(mt::fake_shared(observer2));
    stack.add_observer(mt::fake_shared(observer3));

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
}

TEST_F(SurfaceStack, scene_observer_notified_of_add_and_remove_input_visualization)
{
    using namespace ::testing;

    MockSceneObserver observer;
    mtd::StubRenderable r;

    InSequence seq;
    EXPECT_CALL(observer, scene_changed()).Times(2);

    stack.add_observer(mt::fake_shared(observer));

    stack.add_input_visualization(mt::fake_shared(r));
    stack.remove_input_visualization(mt::fake_shared(r));
}

TEST_F(SurfaceStack, overlays_do_not_interfere_with_finding_input_surface)
{
    using namespace ::testing;

    mtd::StubRenderable r;

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface2, mi::InputReceptionMode::normal);

    // Configure surface1 and surface2 to appear in input enumeration.
    stub_surface1->configure(mir_window_attrib_visibility, MirWindowVisibility::mir_window_visibility_exposed);
    stub_surface2->configure(mir_window_attrib_visibility, MirWindowVisibility::mir_window_visibility_exposed);

    stack.add_input_visualization(mt::fake_shared(r));

    EXPECT_THAT(stack.input_surface_at({}).get(), Eq(stub_surface2.get()));
}

TEST_F(SurfaceStack, overlays_do_not_interfere_with_surface_at)
{
    using namespace ::testing;

    mtd::StubRenderable r{{{-1, -1}, {2, 2}}};

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_input_visualization(mt::fake_shared(r));

    EXPECT_THAT(stack.surface_at({}).get(), Eq(stub_surface1.get()));
    EXPECT_THAT(stack.input_surface_at({}).get(), Eq(stub_surface1.get()));
}

TEST_F(SurfaceStack, overlays_appear_at_top_of_renderlist)
{
    using namespace ::testing;

    mtd::StubRenderable r;

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_input_visualization(mt::fake_shared(r));
    stack.add_surface(stub_surface2, mi::InputReceptionMode::normal);

    auto const elements = stack.scene_elements_for(compositor_id);
    EXPECT_THAT(
        elements,
        ElementsAre(
            SceneElementForStream(stub_buffer_stream1),
            SceneElementForStream(stub_buffer_stream2),
            SceneElementForStream(mt::fake_shared(r))));
    elements.back()->composited_in(5);
    EXPECT_THAT(elements.back()->last_composited_in(), Eq(std::nullopt));
}

TEST_F(SurfaceStack, removed_overlays_are_removed)
{
    using namespace ::testing;

    mtd::StubRenderable r;

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_input_visualization(mt::fake_shared(r));
    stack.add_surface(stub_surface2, mi::InputReceptionMode::normal);

    EXPECT_THAT(
        stack.scene_elements_for(compositor_id),
        ElementsAre(
            SceneElementForStream(stub_buffer_stream1),
            SceneElementForStream(stub_buffer_stream2),
            SceneElementForStream(mt::fake_shared(r))));

    stack.remove_input_visualization(mt::fake_shared(r));

    EXPECT_THAT(
        stack.scene_elements_for(compositor_id),
        ElementsAre(
            SceneElementForStream(stub_buffer_stream1),
            SceneElementForStream(stub_buffer_stream2)));
}

TEST_F(SurfaceStack, scene_observers_notified_of_generic_scene_change)
{
    MockSceneObserver o1, o2;

    EXPECT_CALL(o1, scene_changed()).Times(1);
    EXPECT_CALL(o2, scene_changed()).Times(1);

    stack.add_observer(mt::fake_shared(o1));
    stack.add_observer(mt::fake_shared(o2));

    stack.emit_scene_changed();
}

TEST_F(SurfaceStack, input_surface_at_finds_top_surface)
{
    using namespace ::testing;

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface2, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface3, mi::InputReceptionMode::normal);

    EXPECT_THAT(stack.input_surface_at({}).get(), Eq(stub_surface3.get()));
}

using namespace ::testing;

TEST_F(SurfaceStack, surface_at_returns_top_surface_under_cursor)
{
    geom::Point const cursor_over_all {100, 100};
    geom::Point const cursor_over_12  {200, 100};
    geom::Point const cursor_over_1   {600, 600};
    geom::Point const cursor_over_none{999, 999};

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface2, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface3, mi::InputReceptionMode::normal);

    stub_surface1->resize({900, 900});
    stub_surface2->resize({500, 200});
    stub_surface3->resize({200, 500});

    EXPECT_THAT(stack.surface_at(cursor_over_all),  Eq(stub_surface3));
    EXPECT_THAT(stack.surface_at(cursor_over_12),   Eq(stub_surface2));
    EXPECT_THAT(stack.surface_at(cursor_over_1),    Eq(stub_surface1));
    EXPECT_THAT(stack.surface_at(cursor_over_none).get(), IsNull());
}

TEST_F(SurfaceStack, input_surface_at_returns_top_surface_under_cursor)
{
    geom::Point const cursor_over_all {100, 100};
    geom::Point const cursor_over_12  {200, 100};
    geom::Point const cursor_over_1   {600, 600};
    geom::Point const cursor_over_none{999, 999};

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface2, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface3, mi::InputReceptionMode::normal);

    stub_surface1->resize({900, 900});
    stub_surface2->resize({500, 200});
    stub_surface3->resize({200, 500});

    EXPECT_THAT(stack.surface_at(cursor_over_all),  Eq(stub_surface3));
    EXPECT_THAT(stack.surface_at(cursor_over_12),   Eq(stub_surface2));
    EXPECT_THAT(stack.surface_at(cursor_over_1),    Eq(stub_surface1));
    EXPECT_THAT(stack.surface_at(cursor_over_none).get(), IsNull());
}

TEST_F(SurfaceStack, surface_at_returns_top_visible_surface_under_cursor)
{
    geom::Point const cursor_over_all {100, 100};
    geom::Point const cursor_over_12  {200, 100};
    geom::Point const cursor_over_1   {600, 600};
    geom::Point const cursor_over_none{999, 999};

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface2, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface3, mi::InputReceptionMode::normal);
    stack.add_surface(invisible_stub_surface, mi::InputReceptionMode::normal);

    stub_surface1->resize({900, 900});
    stub_surface2->resize({500, 200});
    stub_surface3->resize({200, 500});
    invisible_stub_surface->resize({999, 999});

    EXPECT_THAT(stack.surface_at(cursor_over_all),  Eq(stub_surface3));
    EXPECT_THAT(stack.surface_at(cursor_over_12),   Eq(stub_surface2));
    EXPECT_THAT(stack.surface_at(cursor_over_1),    Eq(stub_surface1));
    EXPECT_THAT(stack.surface_at(cursor_over_none).get(), IsNull());
}

TEST_F(SurfaceStack, input_surface_at_returns_top_visible_surface_under_cursor)
{
    geom::Point const cursor_over_all {100, 100};
    geom::Point const cursor_over_12  {200, 100};
    geom::Point const cursor_over_1   {600, 600};
    geom::Point const cursor_over_none{999, 999};

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface2, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface3, mi::InputReceptionMode::normal);
    stack.add_surface(invisible_stub_surface, mi::InputReceptionMode::normal);

    stub_surface1->resize({900, 900});
    stub_surface2->resize({500, 200});
    stub_surface3->resize({200, 500});
    invisible_stub_surface->resize({999, 999});

    EXPECT_THAT(stack.surface_at(cursor_over_all),  Eq(stub_surface3));
    EXPECT_THAT(stack.surface_at(cursor_over_12),   Eq(stub_surface2));
    EXPECT_THAT(stack.surface_at(cursor_over_1),    Eq(stub_surface1));
    EXPECT_THAT(stack.surface_at(cursor_over_none).get(), IsNull());
}

TEST_F(SurfaceStack, raise_surfaces_to_top)
{
    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface2, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface3, mi::InputReceptionMode::normal);

    NiceMock<MockSceneObserver> observer;
    stack.add_observer(mt::fake_shared(observer));

    EXPECT_CALL(
        observer,
        surfaces_reordered(UnorderedElementsAre(LockedEq(stub_surface1), LockedEq(stub_surface3))))
        .Times(1);

    stack.raise({stub_surface1, stub_surface3});
    EXPECT_THAT(
        stack.scene_elements_for(compositor_id),
        ElementsAre(
            SceneElementForStream(stub_buffer_stream2),
            SceneElementForStream(stub_buffer_stream1),
            SceneElementForStream(stub_buffer_stream3)));

    Mock::VerifyAndClearExpectations(&observer);
    EXPECT_CALL(
        observer,
        surfaces_reordered(UnorderedElementsAre(LockedEq(stub_surface2), LockedEq(stub_surface3))))
        .Times(1);

    stack.raise({stub_surface2, stub_surface3});
    EXPECT_THAT(
        stack.scene_elements_for(compositor_id),
        ElementsAre(
            SceneElementForStream(stub_buffer_stream1),
            SceneElementForStream(stub_buffer_stream2),
            SceneElementForStream(stub_buffer_stream3)));

    Mock::VerifyAndClearExpectations(&observer);
    EXPECT_CALL(observer, surfaces_reordered(_)).Times(0);

    stack.raise({stub_surface2, stub_surface1, stub_surface3});
    EXPECT_THAT(
        stack.scene_elements_for(compositor_id),
        ElementsAre(
            SceneElementForStream(stub_buffer_stream1),
            SceneElementForStream(stub_buffer_stream2),
            SceneElementForStream(stub_buffer_stream3)));
}

TEST_F(SurfaceStack, new_surface_is_placed_under_old_according_to_depth_layer)
{
    stub_surface1->set_depth_layer(mir_depth_layer_application);
    stub_surface2->set_depth_layer(mir_depth_layer_below);

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface2, mi::InputReceptionMode::normal);

    EXPECT_THAT(
        stack.scene_elements_for(compositor_id),
        ElementsAre(
            SceneElementForStream(stub_buffer_stream2),
            SceneElementForStream(stub_buffer_stream1)));
}

TEST_F(SurfaceStack, raise_does_not_reorder_surfaces_when_depth_layers_are_different)
{
    stub_surface1->set_depth_layer(mir_depth_layer_below);
    stub_surface2->set_depth_layer(mir_depth_layer_application);
    stub_surface3->set_depth_layer(mir_depth_layer_above);

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface2, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface3, mi::InputReceptionMode::normal);

    NiceMock<MockSceneObserver> observer;
    stack.add_observer(mt::fake_shared(observer));

    EXPECT_CALL(observer, surfaces_reordered(_)).Times(0);

    stack.raise({stub_surface1, stub_surface3});
    EXPECT_THAT(
        stack.scene_elements_for(compositor_id),
        ElementsAre(
            SceneElementForStream(stub_buffer_stream1),
            SceneElementForStream(stub_buffer_stream2),
            SceneElementForStream(stub_buffer_stream3)));
}

TEST_F(SurfaceStack, changing_depth_layer_causes_reorder)
{
    NiceMock<MockSceneObserver> observer;
    stack.add_observer(mt::fake_shared(observer));

    EXPECT_CALL(observer, surfaces_reordered(_)).Times(0);

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface2, mi::InputReceptionMode::normal);
    executor.execute();

    EXPECT_THAT(
        stack.scene_elements_for(compositor_id),
        ElementsAre(
            SceneElementForStream(stub_buffer_stream1),
            SceneElementForStream(stub_buffer_stream2)));

    Mock::VerifyAndClearExpectations(&observer);
    EXPECT_CALL(
        observer,
        surfaces_reordered(UnorderedElementsAre(LockedEq(stub_surface1))))
        .Times(1);

    stub_surface1->set_depth_layer(mir_depth_layer_above);
    executor.execute();

    EXPECT_THAT(
        stack.scene_elements_for(compositor_id),
        ElementsAre(
            SceneElementForStream(stub_buffer_stream2),
            SceneElementForStream(stub_buffer_stream1)));
}

TEST_F(SurfaceStack, changing_depth_layer_does_not_cause_reorder_when_it_shouldnt)
{
    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface2, mi::InputReceptionMode::normal);

    EXPECT_THAT(
        stack.scene_elements_for(compositor_id),
        ElementsAre(
            SceneElementForStream(stub_buffer_stream1),
            SceneElementForStream(stub_buffer_stream2)));

    stub_surface1->set_depth_layer(mir_depth_layer_below);

    EXPECT_THAT(
        stack.scene_elements_for(compositor_id),
        ElementsAre(
            SceneElementForStream(stub_buffer_stream1),
            SceneElementForStream(stub_buffer_stream2)));
}

TEST_F(SurfaceStack, raising_surface_set_respects_depth_layers)
{
    stub_surface1->set_depth_layer(mir_depth_layer_application);
    stub_surface2->set_depth_layer(mir_depth_layer_above);
    stub_surface3->set_depth_layer(mir_depth_layer_above);

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface2, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface3, mi::InputReceptionMode::normal);

    EXPECT_THAT(
        stack.scene_elements_for(compositor_id),
        ElementsAre(
            SceneElementForStream(stub_buffer_stream1),
            SceneElementForStream(stub_buffer_stream2),
            SceneElementForStream(stub_buffer_stream3)));

    NiceMock<MockSceneObserver> observer;
    stack.add_observer(mt::fake_shared(observer));

    EXPECT_CALL(
        observer,
        surfaces_reordered(UnorderedElementsAre(LockedEq(stub_surface1), LockedEq(stub_surface2))))
        .Times(1);

    stack.raise({stub_surface1, stub_surface2});

    EXPECT_THAT(
        stack.scene_elements_for(compositor_id),
        ElementsAre(
            SceneElementForStream(stub_buffer_stream1),
            SceneElementForStream(stub_buffer_stream3),
            SceneElementForStream(stub_buffer_stream2)));
}

TEST_F(SurfaceStack, all_depth_layers_are_handled)
{
    std::vector<MirDepthLayer> depth_layers_in_order{
        mir_depth_layer_background,
        mir_depth_layer_below,
        mir_depth_layer_application,
        mir_depth_layer_always_on_top,
        mir_depth_layer_above,
        mir_depth_layer_overlay,
    };

    std::vector<std::string> depth_layer_names;

    for (auto layer : depth_layers_in_order)
    {
        switch (layer)
        {
        case mir_depth_layer_background:
            depth_layer_names.push_back("mir_depth_layer_background");
            break;
        case mir_depth_layer_below:
            depth_layer_names.push_back("mir_depth_layer_below");
            break;
        case mir_depth_layer_application:
            depth_layer_names.push_back("mir_depth_layer_application");
            break;
        case mir_depth_layer_always_on_top:
            depth_layer_names.push_back("mir_depth_layer_always_on_top");
            break;
        case mir_depth_layer_above:
            depth_layer_names.push_back("mir_depth_layer_above");
            break;
        case mir_depth_layer_overlay:
            depth_layer_names.push_back("mir_depth_layer_overlay");
            break;
        // NOTE: when adding a depth layer, be sure to add it to depth_layers_in_order
        // (This switch mostly exists for that reminder)
        }
    }

    stub_surface1->set_depth_layer(depth_layers_in_order[0]);
    stub_surface2->set_depth_layer(depth_layers_in_order[0]);

    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface2, mi::InputReceptionMode::normal);

    executor.execute();

    for (auto i = 1u; i < depth_layers_in_order.size(); i++)
    {
        stub_surface1->set_depth_layer(depth_layers_in_order[i]);
        executor.execute();
        stack.raise(stub_surface2);

        EXPECT_THAT(
            stack.scene_elements_for(compositor_id),
            ElementsAre(
                SceneElementForStream(stub_buffer_stream2),
                SceneElementForStream(stub_buffer_stream1)))
            << depth_layer_names[i] << " not kept on top of " << depth_layer_names[i - 1];

        stub_surface2->set_depth_layer(depth_layers_in_order[i]);
        executor.execute();

        EXPECT_THAT(
            stack.scene_elements_for(compositor_id),
            ElementsAre(
                SceneElementForStream(stub_buffer_stream1),
                SceneElementForStream(stub_buffer_stream2)))
            << "A surface at " << depth_layer_names[i] << " could not be raised over another on the same layer";
    }
}

TEST_F(SurfaceStack, screen_can_be_locked)
{
    NiceMock<MockSceneObserver> observer;
    stack.add_observer(mt::fake_shared(observer));
    EXPECT_THAT(stack.screen_is_locked(), Eq(false));
    EXPECT_CALL(observer, scene_changed());

    stack.lock();
    EXPECT_THAT(stack.screen_is_locked(), Eq(true));
    Mock::VerifyAndClearExpectations(&observer);
    stack.unlock();
}

TEST_F(SurfaceStack, screen_can_be_unlocked)
{
    stack.lock();
    EXPECT_THAT(stack.screen_is_locked(), Eq(true));

    NiceMock<MockSceneObserver> observer;
    stack.add_observer(mt::fake_shared(observer));
    EXPECT_CALL(observer, scene_changed());

    stack.unlock();
    EXPECT_THAT(stack.screen_is_locked(), Eq(false));
    Mock::VerifyAndClearExpectations(&observer);
}

TEST_F(SurfaceStack, when_screen_is_locked_surface_ignores_surface)
{
    geom::Point const cursor_position{100, 100};
    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stub_surface1->resize({200, 200});
    EXPECT_THAT(stack.surface_at(cursor_position), Eq(stub_surface1));

    stack.lock();
    EXPECT_THAT(stack.surface_at(cursor_position).get(), IsNull());
    stack.unlock();
}

TEST_F(SurfaceStack, surfaces_that_are_sent_to_back_appear_at_the_front_of_the_list)
{
    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface2, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface3, mi::InputReceptionMode::normal);

    NiceMock<MockSceneObserver> observer;
    stack.add_observer(mt::fake_shared(observer));

    EXPECT_CALL(
        observer,
        surfaces_reordered(UnorderedElementsAre(LockedEq(stub_surface2), LockedEq(stub_surface3))))
        .Times(1);

    stack.send_to_back({stub_surface2, stub_surface3});
    EXPECT_THAT(
        stack.scene_elements_for(compositor_id),
        ElementsAre(
            SceneElementForStream(stub_buffer_stream2),
            SceneElementForStream(stub_buffer_stream3),
            SceneElementForStream(stub_buffer_stream1)));

    Mock::VerifyAndClearExpectations(&observer);
}

TEST_F(SurfaceStack, single_surfaces_can_be_swapped)
{
    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface2, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface3, mi::InputReceptionMode::normal);

    NiceMock<MockSceneObserver> observer;
    stack.add_observer(mt::fake_shared(observer));

    EXPECT_CALL(
        observer,
        surfaces_reordered(UnorderedElementsAre(LockedEq(stub_surface1))))
        .Times(1);

    EXPECT_CALL(
        observer,
        surfaces_reordered(UnorderedElementsAre(LockedEq(stub_surface2))))
        .Times(1);

    stack.swap_z_order({stub_surface1}, {stub_surface2});
    EXPECT_THAT(
        stack.scene_elements_for(compositor_id),
        ElementsAre(
            SceneElementForStream(stub_buffer_stream2),
            SceneElementForStream(stub_buffer_stream1),
            SceneElementForStream(stub_buffer_stream3)));

    Mock::VerifyAndClearExpectations(&observer);
}

TEST_F(SurfaceStack, multiple_surfaces_can_be_swapped)
{
    stack.add_surface(stub_surface1, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface2, mi::InputReceptionMode::normal);
    stack.add_surface(stub_surface3, mi::InputReceptionMode::normal);

    NiceMock<MockSceneObserver> observer;
    stack.add_observer(mt::fake_shared(observer));

    EXPECT_CALL(
        observer,
        surfaces_reordered(UnorderedElementsAre(LockedEq(stub_surface1), LockedEq(stub_surface2))))
        .Times(1);

    EXPECT_CALL(
        observer,
        surfaces_reordered(UnorderedElementsAre(LockedEq(stub_surface3))))
        .Times(1);

    stack.swap_z_order({stub_surface1, stub_surface2}, {stub_surface3});
    EXPECT_THAT(
        stack.scene_elements_for(compositor_id),
        ElementsAre(
            SceneElementForStream(stub_buffer_stream3),
            SceneElementForStream(stub_buffer_stream1),
            SceneElementForStream(stub_buffer_stream2)));

    Mock::VerifyAndClearExpectations(&observer);
}

namespace
{

struct SingleSurfaceScene : public ::testing::Test
{
    void SetUp() override
    {
        capture_surface = std::make_shared<StubSurface>(capture_buffer_stream, executor);
        hidden_surface = std::make_shared<StubSurface>(hidden_buffer_stream, executor);
        hidden_surface->hide();
    }

    void TearDown() override
    {
        executor.execute();
    }

    std::shared_ptr<mc::BufferStream> capture_buffer_stream = std::make_shared<mtd::StubBufferStream>();
    std::shared_ptr<mc::BufferStream> hidden_buffer_stream = std::make_shared<mtd::StubBufferStream>();

    std::shared_ptr<ms::Surface> capture_surface;
    std::shared_ptr<ms::Surface> hidden_surface;

    mc::CompositorID const compositor_id{this};
    mtd::ExplicitExecutor executor;
    std::shared_ptr<mtd::FakeDisplayConfigurationObserverRegistrar> const display_config_registrar =
        std::make_shared<mtd::FakeDisplayConfigurationObserverRegistrar>();
};

}

TEST_F(SingleSurfaceScene, scene_elements_for)
{
    auto const scene = ms::create_surface_scene(capture_surface);
    EXPECT_THAT(
        scene->scene_elements_for(compositor_id),
        ElementsAre(
            SceneElementForStream(capture_buffer_stream)));
}

TEST_F(SingleSurfaceScene, scene_elements_for_hidden)
{
    auto const scene = ms::create_surface_scene(hidden_surface);
    EXPECT_THAT(
        scene->scene_elements_for(compositor_id),
        ElementsAre(
            SceneElementForStream(hidden_buffer_stream)));
}

TEST_F(SingleSurfaceScene, scene_element_reports_newer_buffers)
{
    std::static_pointer_cast<StubSurface>(capture_surface)->set_renderable_state(
        ms::Surface::RenderableState::NewerBufferAvailable);
    auto const scene = ms::create_surface_scene(capture_surface);
    EXPECT_THAT(
        scene->scene_elements_for(compositor_id),
        ElementsAre(Pointee(HasSceneElementState(mc::SceneElement::SceneElementState::NewerBufferAvailable))));
}

TEST_F(SingleSurfaceScene, scene_observer_informed_of_existing_surface)
{
    MockSceneObserver observer;

    EXPECT_CALL(observer, surface_exists(capture_surface)).Times(1);

    auto const scene = ms::create_surface_scene(capture_surface);
    scene->add_observer(mt::fake_shared(observer));
}

TEST_F(SingleSurfaceScene, exposes_rendered_surface)
{
    mc::CompositorID const compositor_id2{&compositor_id};

    auto const mock_surface = std::make_shared<MockConfigureSurface>(executor);
    auto const scene = ms::create_surface_scene(mock_surface);

    scene->register_compositor(compositor_id);
    scene->register_compositor(compositor_id2);

    auto const elements = scene->scene_elements_for(compositor_id);
    ASSERT_THAT(elements.size(), Eq(1u));
    auto const elements2 = scene->scene_elements_for(compositor_id2);
    ASSERT_THAT(elements2.size(), Eq(1u));

    EXPECT_CALL(*mock_surface, configure(mir_window_attrib_visibility, mir_window_visibility_exposed));

    elements.back()->occluded();
    elements2.back()->rendered();
}

TEST_F(SingleSurfaceScene, occludes_surface_when_unregistering_all_compositors_that_rendered_it)
{
    mc::CompositorID const compositor_id2{&compositor_id};
    mc::CompositorID const compositor_id3{&compositor_id2};

    auto const mock_surface = std::make_shared<MockConfigureSurface>(executor);
    auto const scene = ms::create_surface_scene(mock_surface);

    scene->register_compositor(compositor_id);
    scene->register_compositor(compositor_id2);
    scene->register_compositor(compositor_id3);

    auto const elements = scene->scene_elements_for(compositor_id);
    ASSERT_THAT(elements.size(), Eq(1u));
    auto const elements2 = scene->scene_elements_for(compositor_id2);
    ASSERT_THAT(elements2.size(), Eq(1u));
    auto const elements3 = scene->scene_elements_for(compositor_id3);
    ASSERT_THAT(elements3.size(), Eq(1u));

    EXPECT_CALL(*mock_surface, configure(mir_window_attrib_visibility, mir_window_visibility_exposed))
        .Times(2);

    elements.back()->occluded();
    elements2.back()->rendered();
    elements3.back()->rendered();
    executor.execute();

    Mock::VerifyAndClearExpectations(mock_surface.get());

    EXPECT_CALL(*mock_surface, configure(mir_window_attrib_visibility, mir_window_visibility_occluded));

    scene->unregister_compositor(compositor_id2);
    scene->unregister_compositor(compositor_id3);
}

TEST_F(SingleSurfaceScene, scene_elements_do_not_record_composition_generation)
{
    using namespace testing;

    auto const stream = std::make_shared<mc::Stream>();
    auto const buffer = std::make_shared<mtd::StubBuffer>(geom::Size{10, 10});
    stream->submit_buffer(buffer, buffer->size(), {{0, 0}, geom::SizeD{buffer->size()}});
    auto const surface = std::make_shared<StubSurface>(stream, executor);
    auto const scene = ms::create_surface_scene(surface);

    auto const elements = scene->scene_elements_for(compositor_id);
    ASSERT_THAT(elements, SizeIs(1));
    elements[0]->composited_in(5);
    EXPECT_THAT(elements[0]->last_composited_in(), Eq(std::nullopt));
}


TEST_F(SurfaceStack, composited_in_is_reported_by_next_scene_elements)
{
    using namespace testing;

    mc::CompositorID const compositor_id2{&compositor_id};
    auto const stream = std::make_shared<mc::Stream>();
    add_visible_surface(stack, stream, executor);

    ASSERT_THAT(stack.scene_elements_for(compositor_id), SizeIs(1));
    EXPECT_THAT(last_generation(stack, compositor_id, stream), Eq(std::nullopt));

    record_generation(stack, compositor_id, 5);
    EXPECT_THAT(last_generation(stack, compositor_id, stream), Optional(Eq(5)));
    EXPECT_THAT(last_generation(stack, compositor_id2, stream), Eq(std::nullopt));

    record_generation(stack, compositor_id2, 7);
    EXPECT_THAT(last_generation(stack, compositor_id, stream), Optional(Eq(5)));
    EXPECT_THAT(last_generation(stack, compositor_id2, stream), Optional(Eq(7)));
}

TEST_F(SurfaceStack, resubmission_invalidates_generation)
{
    using namespace testing;

    auto const stream = std::make_shared<mc::Stream>();
    auto const buffer = std::make_shared<mtd::StubBuffer>(geom::Size{10, 10});
    add_visible_surface(stack, stream, executor, buffer);

    auto const elements = stack.scene_elements_for(compositor_id);
    ASSERT_THAT(elements, SizeIs(1));
    ASSERT_THAT(elements[0]->renderable()->buffer(), Eq(std::static_pointer_cast<mg::Buffer>(buffer)));
    elements[0]->composited_in(5);
    ASSERT_THAT(last_generation(stack, compositor_id, stream), Optional(Eq(5)));

    // Same buffer object resubmitted, including the pool-reuse (ABA) case where
    // the object is rewritten and submitted again.
    buffer->written_pixels = {std::byte{0xAA}, std::byte{0xBB}};
    submit_buffer(stream, buffer);

    EXPECT_THAT(last_generation(stack, compositor_id, stream), Eq(std::nullopt));
}


TEST_F(SurfaceStack, submit_while_compositing_race_is_detected)
{
    using namespace testing;

    auto const stream = std::make_shared<mc::Stream>();
    auto const buffer1 = std::make_shared<mtd::StubBuffer>(geom::Size{10, 10});
    add_visible_surface(stack, stream, executor, buffer1);

    auto const elements = stack.scene_elements_for(compositor_id);
    ASSERT_THAT(elements, SizeIs(1));
    // The compositor draws and claims the first submission.
    ASSERT_THAT(elements[0]->renderable()->buffer(), Eq(std::static_pointer_cast<mg::Buffer>(buffer1)));

    // A client submits while the compositor is rendering the element.
    submit_buffer(stream, std::make_shared<mtd::StubBuffer>(geom::Size{10, 10}));
    elements[0]->composited_in(5);

    EXPECT_THAT(last_generation(stack, compositor_id, stream), Eq(std::nullopt));
}

TEST_F(SurfaceStack, newer_buffer_available_is_not_recorded)
{
    using namespace testing;

    auto const stream = std::make_shared<mc::Stream>();
    auto const surface = add_visible_surface(stack, stream, executor);
    surface->set_renderable_state(ms::Surface::RenderableState::NewerBufferAvailable);

    auto const elements = stack.scene_elements_for(compositor_id);
    ASSERT_THAT(elements, SizeIs(1));
    ASSERT_THAT(elements[0]->state(), Eq(mc::SceneElement::SceneElementState::NewerBufferAvailable));
    elements[0]->composited_in(5);

    surface->set_renderable_state(ms::Surface::RenderableState::Latest);

    EXPECT_THAT(last_generation(stack, compositor_id, stream), Eq(std::nullopt));
}

TEST_F(SurfaceStack, new_frame_on_one_stream_does_not_invalidate_other_stream)
{
    using namespace testing;

    auto const parent_stream = std::make_shared<mc::Stream>();
    auto const video_stream = std::make_shared<mc::Stream>();
    auto const surface = std::make_shared<StubSurface>(parent_stream, executor);
    surface->set_streams({{parent_stream, {}}, {video_stream, {}}});
    submit_buffer(parent_stream, std::make_shared<mtd::StubBuffer>(geom::Size{10, 10}));
    submit_buffer(video_stream, std::make_shared<mtd::StubBuffer>(geom::Size{10, 10}));
    stack.add_surface(surface, mi::InputReceptionMode::normal);

    record_generation(stack, compositor_id, 5);
    ASSERT_THAT(last_generation(stack, compositor_id, parent_stream), Optional(Eq(5)));
    ASSERT_THAT(last_generation(stack, compositor_id, video_stream), Optional(Eq(5)));

    submit_buffer(video_stream, std::make_shared<mtd::StubBuffer>(geom::Size{10, 10}));

    EXPECT_THAT(last_generation(stack, compositor_id, parent_stream), Optional(Eq(5)));
    EXPECT_THAT(last_generation(stack, compositor_id, video_stream), Eq(std::nullopt));
}

TEST_F(SurfaceStack, property_change_between_scene_query_and_composited_in_invalidates_generation)
{
    using namespace testing;

    auto const stream = std::make_shared<mc::Stream>();
    auto const surface = add_visible_surface(stack, stream, executor);

    auto const elements = stack.scene_elements_for(compositor_id);
    ASSERT_THAT(elements, SizeIs(1));

    // The property changes after the element captured the surface version but before
    // the compositor records the generation.
    surface->move_to({10, 20});
    elements[0]->composited_in(5);

    EXPECT_THAT(last_generation(stack, compositor_id, stream), Eq(std::nullopt));
}


TEST_F(SurfaceStack, renderable_without_private_providers_is_not_tracked)
{
    using namespace testing;

    auto const stream = std::make_shared<mc::Stream>();
    auto const surface = std::make_shared<PlainRenderableSurface>(stream, executor);
    submit_buffer(stream, std::make_shared<mtd::StubBuffer>(geom::Size{10, 10}));
    stack.add_surface(surface, mi::InputReceptionMode::normal);

    auto const elements = stack.scene_elements_for(compositor_id);
    ASSERT_THAT(elements, SizeIs(1));

    elements[0]->composited_in(5);
    EXPECT_THAT(elements[0]->last_composited_in(), Eq(std::nullopt));
}

TEST_F(SurfaceStack, reorder_during_draw_cannot_match_new_order)
{
    using namespace testing;

    auto const stream1 = std::make_shared<mc::Stream>();
    auto const stream2 = std::make_shared<mc::Stream>();
    auto const surface1 = add_visible_surface(stack, stream1, executor);
    auto const surface2 = add_visible_surface(stack, stream2, executor);

    auto const old_elements = stack.scene_elements_for(compositor_id);
    ASSERT_THAT(old_elements, SizeIs(2));

    // Reorder while the old draw is still in flight, then let the old draw record.
    stack.raise(surface1);
    old_elements[0]->composited_in(5);
    old_elements[1]->composited_in(5);

    // The new order must not match the old draw's records.
    EXPECT_THAT(last_generation(stack, compositor_id, stream1), Eq(std::nullopt));
    EXPECT_THAT(last_generation(stack, compositor_id, stream2), Eq(std::nullopt));

    // A fresh draw in the new order can be recorded and matched.
    record_generation(stack, compositor_id, 6);
    EXPECT_THAT(last_generation(stack, compositor_id, stream1), Optional(Eq(6)));
    EXPECT_THAT(last_generation(stack, compositor_id, stream2), Optional(Eq(6)));
}


namespace
{
struct Reorder
{
    std::string_view name;
    std::function<void(ms::SurfaceStack&, std::shared_ptr<ms::Surface> const&, std::shared_ptr<ms::Surface> const&)> apply;
};

class SurfaceStackReorder : public SurfaceStack, public testing::WithParamInterface<Reorder>
{
};

TEST_P(SurfaceStackReorder, reorder_invalidates_generation)
{
    using namespace testing;

    auto const stream1 = std::make_shared<mc::Stream>();
    auto const stream2 = std::make_shared<mc::Stream>();
    auto const surface1 = add_visible_surface(stack, stream1, executor);
    auto const surface2 = add_visible_surface(stack, stream2, executor);

    record_generation(stack, compositor_id, 5);
    ASSERT_THAT(last_generation(stack, compositor_id, stream1), Optional(Eq(5)));
    ASSERT_THAT(last_generation(stack, compositor_id, stream2), Optional(Eq(5)));

    GetParam().apply(stack, surface1, surface2);

    // At least one reordered surface must be invalidated so the compositor cannot
    // reuse a framebuffer with the old stacking order.
    EXPECT_TRUE(
        !last_generation(stack, compositor_id, stream1) ||
        !last_generation(stack, compositor_id, stream2));
}

INSTANTIATE_TEST_SUITE_P(
    SurfaceStackReorders,
    SurfaceStackReorder,
    testing::Values(
        Reorder{"raise", [](ms::SurfaceStack& stack, auto const& surface1, auto const&) { stack.raise(surface1); }},
        Reorder{"swap_z_order", [](ms::SurfaceStack& stack, auto const& surface1, auto const& surface2) { stack.swap_z_order({surface1}, {surface2}); }},
        Reorder{"send_to_back", [](ms::SurfaceStack& stack, auto const&, auto const& surface2) { stack.send_to_back({surface2}); }}),
    [](testing::TestParamInfo<Reorder> const& info) { return std::string{info.param.name}; });
}
