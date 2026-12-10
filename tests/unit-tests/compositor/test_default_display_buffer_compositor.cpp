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

#include "src/server/compositor/default_display_buffer_compositor.h"
#include "src/server/report/null_report_factory.h"
#include <mir/compositor/scene.h>
#include <mir/renderer/renderer.h>
#include <mir/geometry/rectangle.h>
#include <mir/graphics/rendering_providers.h>
#include <mir/graphics/transformation.h>
#include <mir/test/doubles/mock_renderer.h>
#include <mir/test/fake_shared.h>
#include <mir/test/doubles/mock_display_sink.h>
#include <mir/test/doubles/fake_renderable.h>
#include <mir/test/doubles/mock_compositor_report.h>
#include <mir/test/doubles/stub_scene_element.h>
#include <mir/test/doubles/stub_output_filter.h>
#include <mir_test_framework/temporary_environment_value.h>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <functional>
#include <optional>
#include <string_view>

namespace mg = mir::graphics;
namespace mc = mir::compositor;
namespace geom = mir::geometry;
namespace ms = mir::scene;
namespace mr = mir::report;

namespace mt = mir::test;
namespace mtd = mir::test::doubles;

using namespace testing;

namespace
{

glm::mat2 const no_transformation(1);

struct StubSceneElement : mc::SceneElement
{
    StubSceneElement(std::shared_ptr<mg::Renderable> const& renderable) :
        renderable_{renderable}
    {
    }

    std::shared_ptr<mir::graphics::Renderable> renderable() const override
    {
        return renderable_;
    }

    auto state() const -> SceneElementState override
    {
        return SceneElementState::Latest;
    }

    void rendered() override
    {
    }

    void occluded() override
    {
    }

private:
    std::shared_ptr<mg::Renderable> const renderable_;
};

auto make_scene_elements(std::initializer_list<std::shared_ptr<mg::Renderable>> list)
    -> mc::SceneElementSequence
{
    mc::SceneElementSequence elements;
    for(auto& entry : list)
        elements.push_back(std::make_shared<StubSceneElement>(entry));
    return elements;
}

struct MockFramebufferProvider : mg::RenderingProvider::FramebufferProvider
{
    MOCK_METHOD(
        std::unique_ptr<mg::Framebuffer>, buffer_to_framebuffer, (std::shared_ptr<mg::Buffer>), (override));
};

struct DefaultDisplayBufferCompositor : public testing::Test
{
    DefaultDisplayBufferCompositor()
     : small(std::make_shared<mtd::FakeRenderable>(geom::Rectangle{{10, 20},{30, 40}})),
       big(std::make_shared<mtd::FakeRenderable>(geom::Rectangle{{5, 10},{100, 200}})),
       fullscreen(std::make_shared<mtd::FakeRenderable>(screen))
    {
        ON_CALL(display_sink, transformation())
            .WillByDefault(Return(no_transformation));
        ON_CALL(display_sink, view_area())
            .WillByDefault(Return(screen));
        ON_CALL(display_sink, overlay(_))
            .WillByDefault(Return(false));
    }

    static auto null_framebuffer_provider() -> std::unique_ptr<mg::RenderingProvider::FramebufferProvider>
    {
        return std::make_unique<testing::NiceMock<MockFramebufferProvider>>();
    }

    testing::NiceMock<mtd::MockRenderer> mock_renderer;
    geom::Rectangle screen{{0, 0}, {1366, 768}};
    testing::NiceMock<mtd::MockDisplaySink> display_sink;
    std::shared_ptr<mtd::FakeRenderable> small;
    std::shared_ptr<mtd::FakeRenderable> big;
    std::shared_ptr<mtd::FakeRenderable> fullscreen;
};

struct MockOutputFilter : mg::OutputFilter
{
    MOCK_METHOD(MirOutputFilter, filter, (), (override));
    MOCK_METHOD(void, filter, (MirOutputFilter new_filter), (override));
};

struct StubFramebuffer : mg::Framebuffer
{
    explicit StubFramebuffer(geom::Size size) : size_{size}
    {
    }

    auto size() const -> geom::Size override
    {
        return size_;
    }

private:
    geom::Size const size_;
};

struct DirectPresentationDefaultDisplayBufferCompositor : DefaultDisplayBufferCompositor
{
    DirectPresentationDefaultDisplayBufferCompositor()
    {
        ON_CALL(*output_filter, filter())
            .WillByDefault(Return(mir_output_filter_none));

        construct_compositor();
    }

    void construct_compositor()
    {
        auto provider = std::make_unique<StrictMock<MockFramebufferProvider>>();
        framebuffer_provider = provider.get();
        ON_CALL(*provider, buffer_to_framebuffer(_))
            .WillByDefault([this](auto) { return std::make_unique<StubFramebuffer>(screen.size); });

        compositor = std::make_unique<mc::DefaultDisplayBufferCompositor>(
            display_sink, std::move(provider), mt::fake_shared(mock_renderer), output_filter, report);
    }

    void expect_full_scene_composition(mg::RenderableList const& expected_renderables)
    {
        auto framebuffer = std::make_unique<StubFramebuffer>(screen.size);
        auto const rendered_framebuffer = framebuffer.get();

        EXPECT_CALL(mock_renderer, render(ContainerEq(expected_renderables)))
            .WillOnce(Return(ByMove(std::move(framebuffer))));
        EXPECT_CALL(display_sink, set_next_image(Pointer(Eq(rendered_framebuffer))));
    }

    std::shared_ptr<testing::NiceMock<MockOutputFilter>> const output_filter{
        std::make_shared<testing::NiceMock<MockOutputFilter>>()};
    std::shared_ptr<testing::NiceMock<mtd::MockCompositorReport>> const report{
        std::make_shared<testing::NiceMock<mtd::MockCompositorReport>>()};
    MockFramebufferProvider* framebuffer_provider{nullptr};
    std::unique_ptr<mc::DefaultDisplayBufferCompositor> compositor;
};

struct OverlayEnabledEnvironment
{
    mir_test_framework::TemporaryEnvironmentValue const enable_overlays{"MIR_ENABLE_OVERLAY_COMPOSITION", "1"};
};

struct MixedPresentationDefaultDisplayBufferCompositor :
    OverlayEnabledEnvironment,
    DirectPresentationDefaultDisplayBufferCompositor
{
    void expect_mixed_presentation(
        mg::RenderableList const& scene,
        mg::RenderableList const& composited,
        std::shared_ptr<mg::Renderable> const& direct)
    {
        auto direct_fb = std::make_unique<StubFramebuffer>(direct->screen_position().size);
        auto const direct_fb_ptr = direct_fb.get();
        auto composited_fb = std::make_unique<StubFramebuffer>(screen.size);
        auto const composited_fb_ptr = composited_fb.get();

        EXPECT_CALL(display_sink, plan_presentation(ContainerEq(scene)))
            .WillOnce(Return(mg::LogicalStacking{{mg::CompositingLayer{composited}, mg::DirectLayer{direct}}}));
        EXPECT_CALL(*framebuffer_provider, buffer_to_framebuffer(direct->buffer()))
            .WillOnce(Return(ByMove(std::move(direct_fb))));
        EXPECT_CALL(mock_renderer, render(ContainerEq(composited)))
            .WillOnce(Return(ByMove(std::move(composited_fb))));
        EXPECT_CALL(display_sink, overlay(ElementsAre(
            AllOf(Field(&mg::DisplayElement::screen_positon, Eq(screen)),
                  Field(&mg::DisplayElement::buffer, Pointer(Eq(composited_fb_ptr)))),
            AllOf(Field(&mg::DisplayElement::screen_positon, Eq(direct->screen_position())),
                  Field(&mg::DisplayElement::buffer, Pointer(Eq(direct_fb_ptr)))))))
            .WillOnce(Return(true));
        EXPECT_CALL(display_sink, set_next_image(_)).Times(0);
        EXPECT_CALL(mock_renderer, suspend()).Times(0);
    }

    void activate_overlay(
        std::initializer_list<std::shared_ptr<mg::Renderable>> scene,
        mg::RenderableList const& composited,
        std::shared_ptr<mg::Renderable> const& direct)
    {
        expect_mixed_presentation(scene, composited, direct);
        EXPECT_TRUE(compositor->composite(make_scene_elements(scene), mc::CompositionMode::normal).first);
        Mock::VerifyAndClearExpectations(&display_sink);
        Mock::VerifyAndClearExpectations(&mock_renderer);
        Mock::VerifyAndClearExpectations(framebuffer_provider);
    }
};
}

TEST_F(DefaultDisplayBufferCompositor, composite_returns_false_when_scene_elements_are_empty_and_this_is_first_composite)
{

    mc::DefaultDisplayBufferCompositor compositor(
        display_sink,
        null_framebuffer_provider(),
        mt::fake_shared(mock_renderer),
        std::make_shared<mtd::StubOutputFilter>(),
        mr::null_compositor_report());
    EXPECT_FALSE(compositor.composite(make_scene_elements({}), mc::CompositionMode::normal).first);
}

TEST_F(DefaultDisplayBufferCompositor, composite_returns_true_when_scene_elements_is_not_empty_and_this_is_first_composite)
{

    mc::DefaultDisplayBufferCompositor compositor(
        display_sink,
        null_framebuffer_provider(),
        mt::fake_shared(mock_renderer),
        std::make_shared<mtd::StubOutputFilter>(),
        mr::null_compositor_report());
    EXPECT_TRUE(compositor.composite(make_scene_elements({big}), mc::CompositionMode::normal).first);
}

TEST_F(DefaultDisplayBufferCompositor, renderer_is_suspended_when_we_have_composited_twice_in_a_row_with_the_same_elements)
{

    mc::DefaultDisplayBufferCompositor compositor(
        display_sink,
        null_framebuffer_provider(),
        mt::fake_shared(mock_renderer),
        std::make_shared<mtd::StubOutputFilter>(),
        mr::null_compositor_report());
    compositor.composite(make_scene_elements({big}), mc::CompositionMode::normal);
    compositor.composite(make_scene_elements({}), mc::CompositionMode::normal);

    EXPECT_CALL(display_sink, overlay(_))
        .WillOnce(Return(true));
    EXPECT_CALL(mock_renderer, suspend())
        .Times(1);
    compositor.composite(make_scene_elements({}), mc::CompositionMode::normal);
}

TEST_F(DefaultDisplayBufferCompositor, all_expected_reports_are_received_during_composite)
{
    auto report = std::make_shared<mtd::MockCompositorReport>();

    Sequence seq;
    EXPECT_CALL(*report, began_frame(_))
        .InSequence(seq);
    EXPECT_CALL(*report, renderables_in_frame(_,_))
        .InSequence(seq);
    EXPECT_CALL(*report, rendered_frame(_))
        .InSequence(seq);
    EXPECT_CALL(*report, finished_frame(_))
        .InSequence(seq);

    mc::DefaultDisplayBufferCompositor compositor(
        display_sink,
        null_framebuffer_provider(),
        mt::fake_shared(mock_renderer),
        std::make_shared<mtd::StubOutputFilter>(),
        report);
    compositor.composite(make_scene_elements({big}), mc::CompositionMode::normal);
}

TEST_F(DefaultDisplayBufferCompositor, elements_provided_to_composite_are_rendered_in_order)
{
    EXPECT_CALL(mock_renderer, render(ContainerEq(mg::RenderableList{big, small})))
        .Times(1);

    mc::DefaultDisplayBufferCompositor compositor(
        display_sink,
        null_framebuffer_provider(),
        mt::fake_shared(mock_renderer),
        std::make_shared<mtd::StubOutputFilter>(),
        mr::null_compositor_report());

    compositor.composite(make_scene_elements({
        big,
        small
    }), mc::CompositionMode::normal);
}

TEST_F(DefaultDisplayBufferCompositor, viewport_is_rotated_when_display_sink_view_area_is_rotated)
{   // Regression test for LP: #1643488

    glm::mat2 const rotate_left( 0, 1,  // transposed
                                -1, 0);

    geom::Rectangle const rotated_screen{
        screen.top_left,
        {screen.size.height.as_int(), screen.size.width.as_int()}};

    ON_CALL(display_sink, view_area())
        .WillByDefault(Return(rotated_screen));

    mc::DefaultDisplayBufferCompositor compositor(
        display_sink,
        null_framebuffer_provider(),
        mt::fake_shared(mock_renderer),
        std::make_shared<mtd::StubOutputFilter>(),
        mr::null_compositor_report());

    Sequence render_seq;
    EXPECT_CALL(display_sink, transformation())
        .WillOnce(Return(rotate_left));
    EXPECT_CALL(mock_renderer, set_output_transform(rotate_left))
        .InSequence(render_seq);
    EXPECT_CALL(mock_renderer, set_viewport(rotated_screen))
        .InSequence(render_seq);

    compositor.composite(make_scene_elements({big}), mc::CompositionMode::normal);
}

TEST_F(DefaultDisplayBufferCompositor, renderer_is_suspended_when_we_have_composited_many_times_in_a_row_with_the_same_elements)
{
    mc::DefaultDisplayBufferCompositor compositor(
        display_sink,
        null_framebuffer_provider(),
        mt::fake_shared(mock_renderer),
        std::make_shared<mtd::StubOutputFilter>(),
        mr::null_compositor_report());

    compositor.composite(make_scene_elements({big}), mc::CompositionMode::normal);
    compositor.composite(make_scene_elements({}), mc::CompositionMode::normal);

    EXPECT_CALL(display_sink, overlay(_))
        .WillRepeatedly(Return(true));
    EXPECT_CALL(mock_renderer, suspend())
        .Times(1);

    compositor.composite(make_scene_elements({}), mc::CompositionMode::normal);

    EXPECT_CALL(mock_renderer, suspend())
        .Times(1);
    compositor.composite(make_scene_elements({}), mc::CompositionMode::normal);

    fullscreen->set_buffer({});  // Avoid GMock complaining about false leaks
}

TEST_F(DefaultDisplayBufferCompositor, occluded_surfaces_are_not_rendered)
{

    auto window0 = std::make_shared<mtd::FakeRenderable>(geom::Rectangle{{99,99},{2,2}});
    auto window1 = std::make_shared<mtd::FakeRenderable>(geom::Rectangle{{10,10},{20,20}});
    auto window2 = std::make_shared<mtd::FakeRenderable>(geom::Rectangle{{0,0},{100,100}});
    auto window3 = std::make_shared<mtd::FakeRenderable>(geom::Rectangle{{0,0},{100,100}});

    mg::RenderableList const visible{window0, window3};

    EXPECT_CALL(mock_renderer, render(ContainerEq(visible)));

    mc::DefaultDisplayBufferCompositor compositor(
        display_sink,
        null_framebuffer_provider(),
        mt::fake_shared(mock_renderer),
        std::make_shared<mtd::StubOutputFilter>(),
        mr::null_compositor_report());
    compositor.composite(make_scene_elements({
        window0, //not occluded
        window1, //occluded
        window2, //occluded
        window3  //not occluded
    }), mc::CompositionMode::normal);
}

namespace
{
struct MockSceneElement : mc::SceneElement
{
    MockSceneElement(std::shared_ptr<mg::Renderable> const& renderable)
    {
        ON_CALL(*this, renderable())
            .WillByDefault(testing::Return(renderable));
    }

    MOCK_METHOD(std::shared_ptr<mir::graphics::Renderable>, renderable, (), (const, override));
    MOCK_METHOD(SceneElementState, state, (), (const, override));
    MOCK_METHOD(void, rendered, (), (override));
    MOCK_METHOD(void, occluded, (), (override));
};
}

TEST_F(DefaultDisplayBufferCompositor, marks_rendered_scene_elements)
{

    auto element0_rendered = std::make_shared<NiceMock<MockSceneElement>>(
        std::make_shared<mtd::FakeRenderable>(geom::Rectangle{{99,99},{2,2}}));
    auto element1_rendered = std::make_shared<NiceMock<MockSceneElement>>(
        std::make_shared<mtd::FakeRenderable>(geom::Rectangle{{0,0},{100,100}}));

    EXPECT_CALL(*element0_rendered, rendered());
    EXPECT_CALL(*element1_rendered, rendered());

    mc::DefaultDisplayBufferCompositor compositor(
        display_sink,
        null_framebuffer_provider(),
        mt::fake_shared(mock_renderer),
        std::make_shared<mtd::StubOutputFilter>(),
        mr::null_compositor_report());

    compositor.composite({element0_rendered, element1_rendered}, mc::CompositionMode::normal);
}

TEST_F(DefaultDisplayBufferCompositor, marks_occluded_scene_elements)
{

    auto element0_occluded = std::make_shared<NiceMock<MockSceneElement>>(
        std::make_shared<mtd::FakeRenderable>(geom::Rectangle{{10,10},{20,20}}));
    auto element1_rendered = std::make_shared<NiceMock<MockSceneElement>>(
        std::make_shared<mtd::FakeRenderable>(geom::Rectangle{{0,0},{100,100}}));
    auto element2_occluded = std::make_shared<NiceMock<MockSceneElement>>(
        std::make_shared<mtd::FakeRenderable>(geom::Rectangle{{10000,10000},{20,20}}));

    EXPECT_CALL(*element0_occluded, occluded());
    EXPECT_CALL(*element1_rendered, rendered());
    EXPECT_CALL(*element2_occluded, occluded());

    mc::DefaultDisplayBufferCompositor compositor(
        display_sink,
        null_framebuffer_provider(),
        mt::fake_shared(mock_renderer),
        std::make_shared<mtd::StubOutputFilter>(),
        mr::null_compositor_report());

    compositor.composite({element0_occluded, element1_rendered, element2_occluded}, mc::CompositionMode::normal);
}

TEST_F(DefaultDisplayBufferCompositor, content_status_only_counts_visible_elements)
{
    using State = mc::SceneElement::SceneElementState;
    auto const pending = State::NewerBufferAvailable;
    auto const latest = State::Latest;
    auto lower = std::make_shared<mtd::StubSceneElement>(
        std::make_shared<mtd::FakeRenderable>(geom::Rectangle{{10, 10}, {20, 20}}), pending);
    auto upper = std::make_shared<mtd::StubSceneElement>(
        std::make_shared<mtd::FakeRenderable>(geom::Rectangle{{0, 0}, {100, 100}}), latest);
    auto offscreen = std::make_shared<mtd::StubSceneElement>(
        std::make_shared<mtd::FakeRenderable>(geom::Rectangle{{10000, 10000}, {20, 20}}), pending);
    auto visible_pending = std::make_shared<mtd::StubSceneElement>(
        std::make_shared<mtd::FakeRenderable>(geom::Rectangle{{200, 200}, {20, 20}}), pending);

    mc::DefaultDisplayBufferCompositor compositor(
        display_sink, null_framebuffer_provider(), mt::fake_shared(mock_renderer),
        std::make_shared<mtd::StubOutputFilter>(), mr::null_compositor_report());

    EXPECT_EQ(compositor.composite({}, mc::CompositionMode::normal).second, mc::ContentStatus::LatestContentComposited);
    EXPECT_EQ(
        compositor.composite({lower, upper, offscreen}, mc::CompositionMode::normal).second,
        mc::ContentStatus::LatestContentComposited);
    EXPECT_EQ(
        compositor.composite({lower, upper, visible_pending}, mc::CompositionMode::normal).second,
        mc::ContentStatus::HasPendingContent);
    EXPECT_EQ(
        compositor.composite({visible_pending, upper}, mc::CompositionMode::recovery).second,
        mc::ContentStatus::HasPendingContent);
}

TEST_F(DirectPresentationDefaultDisplayBufferCompositor, eligible_output_is_overlaid)
{
    EXPECT_CALL(*output_filter, filter()).Times(1);
    EXPECT_CALL(display_sink, transformation()).WillOnce(Return(no_transformation));
    EXPECT_CALL(*framebuffer_provider, buffer_to_framebuffer(fullscreen->buffer()));
    EXPECT_CALL(display_sink, overlay(ElementsAre(_))).WillOnce(Return(true));
    EXPECT_CALL(mock_renderer, suspend());
    EXPECT_CALL(mock_renderer, render(_)).Times(0);
    EXPECT_CALL(display_sink, set_next_image(_)).Times(0);

    EXPECT_TRUE(compositor->composite(make_scene_elements({fullscreen}), mc::CompositionMode::normal).first);
}

TEST_F(DirectPresentationDefaultDisplayBufferCompositor, bypass_reports_pending_content)
{
    EXPECT_CALL(*framebuffer_provider, buffer_to_framebuffer(fullscreen->buffer()));
    EXPECT_CALL(display_sink, overlay(ElementsAre(_))).WillOnce(Return(true));
    auto element = std::make_shared<mtd::StubSceneElement>(
        fullscreen, mc::SceneElement::SceneElementState::NewerBufferAvailable);

    auto const [composited, status] = compositor->composite({element}, mc::CompositionMode::normal);
    EXPECT_TRUE(composited);
    EXPECT_EQ(status, mc::ContentStatus::HasPendingContent);
}

TEST_F(DirectPresentationDefaultDisplayBufferCompositor, disabled_overlay_composition_skips_planning_and_composites_full_scene)
{
    mir_test_framework::TemporaryEnvironmentValue const disabled{"MIR_ENABLE_OVERLAY_COMPOSITION", nullptr};
    construct_compositor();

    EXPECT_CALL(display_sink, plan_presentation(_)).Times(0);
    EXPECT_CALL(display_sink, overlay(_)).Times(0);
    expect_full_scene_composition({fullscreen, small});

    EXPECT_TRUE(compositor->composite(make_scene_elements({fullscreen, small}), mc::CompositionMode::normal).first);
}

TEST_F(MixedPresentationDefaultDisplayBufferCompositor, accepted_mixed_presentation_composites_only_the_compositing_layer)
{
    expect_mixed_presentation({fullscreen, small}, {fullscreen}, small);

    EXPECT_CALL(*report, renderables_in_frame(compositor.get(), ElementsAre(fullscreen, small)));
    EXPECT_CALL(*report, rendered_frame(compositor.get()));

    EXPECT_TRUE(compositor->composite(make_scene_elements({fullscreen, small}), mc::CompositionMode::normal).first);
}

TEST_F(MixedPresentationDefaultDisplayBufferCompositor, direct_layer_import_failure_composites_full_scene_once)
{
    EXPECT_CALL(display_sink, plan_presentation(ElementsAre(fullscreen, small)))
        .WillOnce(Return(mg::LogicalStacking{{mg::CompositingLayer{{fullscreen}}, mg::DirectLayer{small}}}));
    EXPECT_CALL(*framebuffer_provider, buffer_to_framebuffer(small->buffer()))
        .WillOnce(Return(ByMove(std::unique_ptr<mg::Framebuffer>{})));
    EXPECT_CALL(display_sink, overlay(_)).Times(0);
    expect_full_scene_composition({fullscreen, small});

    EXPECT_TRUE(compositor->composite(make_scene_elements({fullscreen, small}), mc::CompositionMode::normal).first);
}

TEST_F(MixedPresentationDefaultDisplayBufferCompositor, rejected_mixed_presentation_composites_every_renderable)
{
    EXPECT_CALL(display_sink, plan_presentation(ElementsAre(fullscreen, small)))
        .WillOnce(Return(mg::LogicalStacking{{mg::CompositingLayer{{fullscreen}}, mg::DirectLayer{small}}}));
    EXPECT_CALL(*framebuffer_provider, buffer_to_framebuffer(small->buffer()))
        .WillOnce(Return(ByMove(std::make_unique<StubFramebuffer>(small->screen_position().size))));
    EXPECT_CALL(mock_renderer, render(ElementsAre(fullscreen)))
        .WillOnce(Return(ByMove(std::make_unique<StubFramebuffer>(screen.size))));
    EXPECT_CALL(display_sink, overlay(_)).WillOnce(Return(false));
    expect_full_scene_composition({fullscreen, small});

    EXPECT_TRUE(compositor->composite(make_scene_elements({fullscreen, small}), mc::CompositionMode::normal).first);
}

TEST_F(MixedPresentationDefaultDisplayBufferCompositor, active_overlay_falls_back_to_full_scene_composition_when_plan_disappears)
{
    activate_overlay({fullscreen, small}, {fullscreen}, small);

    EXPECT_CALL(display_sink, plan_presentation(ElementsAre(fullscreen, small))).WillOnce(Return(std::nullopt));
    EXPECT_CALL(display_sink, overlay(_)).Times(0);
    expect_full_scene_composition({fullscreen, small});

    EXPECT_TRUE(compositor->composite(make_scene_elements({fullscreen, small}), mc::CompositionMode::normal).first);
}

TEST_F(MixedPresentationDefaultDisplayBufferCompositor, eligible_output_is_composited_in_recovery_mode)
{
    EXPECT_CALL(display_sink, plan_presentation(_)).Times(0);
    EXPECT_CALL(display_sink, overlay(_)).Times(0);
    EXPECT_CALL(mock_renderer, suspend()).Times(0);
    EXPECT_CALL(mock_renderer, set_output_transform(no_transformation));
    EXPECT_CALL(mock_renderer, set_viewport(screen));
    EXPECT_CALL(mock_renderer, set_output_filter(mir_output_filter_none));
    expect_full_scene_composition({fullscreen});

    EXPECT_TRUE(compositor->composite(make_scene_elements({fullscreen}), mc::CompositionMode::recovery).first);
}

TEST_F(MixedPresentationDefaultDisplayBufferCompositor, single_non_fullscreen_renderable_skips_bypass_for_mixed_presentation)
{
    expect_mixed_presentation({small}, {}, small);

    EXPECT_TRUE(compositor->composite(make_scene_elements({small}), mc::CompositionMode::normal).first);
}

TEST_F(MixedPresentationDefaultDisplayBufferCompositor, single_fullscreen_renderable_bypasses_before_overlay_attempt)
{
    EXPECT_CALL(*framebuffer_provider, buffer_to_framebuffer(fullscreen->buffer()));
    EXPECT_CALL(display_sink, overlay(ElementsAre(_))).WillOnce(Return(true));
    EXPECT_CALL(display_sink, plan_presentation(_)).Times(0);
    EXPECT_CALL(mock_renderer, render(_)).Times(0);
    EXPECT_CALL(display_sink, set_next_image(_)).Times(0);
    EXPECT_CALL(mock_renderer, suspend());

    EXPECT_TRUE(compositor->composite(make_scene_elements({fullscreen}), mc::CompositionMode::normal).first);
}

namespace
{
struct OutputState
{
    MirOutputFilter filter;
    glm::mat2 transform;
};

struct IneligibleDefaultDisplayBufferCompositor :
    MixedPresentationDefaultDisplayBufferCompositor,
    testing::WithParamInterface<OutputState>
{
};
}

TEST_P(IneligibleDefaultDisplayBufferCompositor, ineligible_output_skips_bypass_for_single_fullscreen_renderable)
{
    auto const& [filter, transform] = GetParam();

    ON_CALL(*output_filter, filter()).WillByDefault(Return(filter));

    EXPECT_CALL(*output_filter, filter()).Times(1);
    EXPECT_CALL(display_sink, transformation()).WillOnce(Return(transform));
    EXPECT_CALL(*framebuffer_provider, buffer_to_framebuffer(_)).Times(0);
    EXPECT_CALL(display_sink, plan_presentation(_)).Times(0);
    EXPECT_CALL(display_sink, overlay(_)).Times(0);
    EXPECT_CALL(mock_renderer, suspend()).Times(0);

    InSequence seq;
    EXPECT_CALL(mock_renderer, set_output_transform(transform));
    EXPECT_CALL(mock_renderer, set_viewport(screen));
    EXPECT_CALL(mock_renderer, set_output_filter(filter));
    expect_full_scene_composition({fullscreen});

    EXPECT_TRUE(compositor->composite(make_scene_elements({fullscreen}), mc::CompositionMode::normal).first);
}

INSTANTIATE_TEST_SUITE_P(
    OutputStates,
    IneligibleDefaultDisplayBufferCompositor,
    testing::Values(
        OutputState{mir_output_filter_grayscale, no_transformation},
        OutputState{mir_output_filter_invert, no_transformation},
        OutputState{mir_output_filter_none, mg::transformation(mir_orientation_left)},
        OutputState{mir_output_filter_none, mg::transformation(mir_orientation_inverted)},
        OutputState{mir_output_filter_none, mg::transformation(mir_orientation_right)},
        OutputState{mir_output_filter_none, mg::transformation(mir_mirror_mode_horizontal)},
        OutputState{mir_output_filter_none, mg::transformation(mir_mirror_mode_vertical)}));

namespace
{
struct UnusablePlanCase
{
    std::string_view name;
    std::function<std::optional<mg::LogicalStacking>(
        std::shared_ptr<mg::Renderable> const& fullscreen,
        std::shared_ptr<mg::Renderable> const& small)> make_plan;
};

class UnusableLogicalPlanDefaultDisplayBufferCompositor :
    public MixedPresentationDefaultDisplayBufferCompositor,
    public testing::WithParamInterface<UnusablePlanCase>
{
};
}

TEST_P(UnusableLogicalPlanDefaultDisplayBufferCompositor, unusable_logical_plan_composites_full_scene_without_importing)
{
    auto const plan = GetParam().make_plan(fullscreen, small);

    EXPECT_CALL(display_sink, plan_presentation(ElementsAre(fullscreen, small)))
        .WillOnce(Return(plan));
    EXPECT_CALL(*framebuffer_provider, buffer_to_framebuffer(_)).Times(0);
    EXPECT_CALL(display_sink, overlay(_)).Times(0);
    expect_full_scene_composition({fullscreen, small});

    EXPECT_TRUE(compositor->composite(make_scene_elements({fullscreen, small}), mc::CompositionMode::normal).first);
}

INSTANTIATE_TEST_SUITE_P(
    UnusablePlans,
    UnusableLogicalPlanDefaultDisplayBufferCompositor,
    testing::Values(
        UnusablePlanCase{
            .name = "missing_plan",
            .make_plan = [](auto const&, auto const&) -> std::optional<mg::LogicalStacking>
            {
                return std::nullopt;
            }},
        UnusablePlanCase{
            .name = "single_compositing_layer",
            .make_plan = [](auto const& fullscreen, auto const&)
            {
                return mg::LogicalStacking{{mg::CompositingLayer{{fullscreen}}}};
            }},
        UnusablePlanCase{
            .name = "reversed_layers",
            .make_plan = [](auto const& fullscreen, auto const& small)
            {
                return mg::LogicalStacking{{mg::DirectLayer{small}, mg::CompositingLayer{{fullscreen}}}};
            }},
        UnusablePlanCase{
            .name = "null_direct_layer",
            .make_plan = [](auto const& fullscreen, auto const&)
            {
                return mg::LogicalStacking{{mg::CompositingLayer{{fullscreen}}, mg::DirectLayer{nullptr}}};
            }}),
    [](testing::TestParamInfo<UnusablePlanCase> const& info) { return std::string{info.param.name}; });
