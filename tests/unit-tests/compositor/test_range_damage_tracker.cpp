/*
 * Copyright © Canonical Ltd.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 or 3,
 * as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License along with
 * this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#include "src/server/compositor/range_damage_tracker.h"
#include "src/server/report/null_report_factory.h"

#include <mir/compositor/non_claiming_buffer_provider.h>
#include <mir/compositor/stream.h>
#include <mir/scene/basic_surface.h>
#include <mir/test/doubles/fake_display_configuration_observer_registrar.h>
#include <mir/test/doubles/fake_renderable.h>
#include <mir/test/doubles/stub_buffer.h>

#include <gtest/gtest.h>

#include <memory>
#include <list>

namespace mc = mir::compositor;
namespace geom = mir::geometry;
namespace mg = mir::graphics;
namespace mr = mir::report;
namespace ms = mir::scene;
namespace mtd = mir::test::doubles;

namespace
{

class MutableRenderable : public mtd::FakeRenderable, public mc::NonClaimingBufferProvider
{
public:
    explicit MutableRenderable(geom::Rectangle area)
        : FakeRenderable{area},
          area_{area},
          src_bounds_{{0, 0}, buffer()->size()},
          alpha_{1.0f},
          transform_{1.0f},
          orientation_{mir_orientation_normal},
          mirror_mode_{mir_mirror_mode_none},
          shaped_{false}
    {
    }

    auto peek_buffer() const -> std::shared_ptr<mg::Buffer> override
    {
        return mtd::FakeRenderable::buffer();
    }

    auto screen_position() const -> geom::Rectangle override { return area_; }
    auto src_bounds() const -> geom::RectangleD override { return src_bounds_; }
    auto clip_area() const -> std::optional<geom::Rectangle> override { return clip_area_; }
    auto alpha() const -> float override { return alpha_; }
    auto transformation() const -> glm::mat4 override { return transform_; }
    auto orientation() const -> MirOrientation override { return orientation_; }
    auto mirror_mode() const -> MirMirrorMode override { return mirror_mode_; }
    auto shaped() const -> bool override { return shaped_; }

    geom::Rectangle area_;
    geom::RectangleD src_bounds_;
    std::optional<geom::Rectangle> clip_area_;
    float alpha_;
    glm::mat4 transform_;
    MirOrientation orientation_;
    MirMirrorMode mirror_mode_;
    bool shaped_;
};

struct RangeDamageTrackerTest : testing::Test
{
    mc::RangeDamageTracker tracker;
    mc::RangeDamageTracker::OutputState const default_output{
        .view_area = {{0, 0}, {1920, 1080}},
        .transform = glm::mat2{1},
        .filter = mir_output_filter_none,
    };

    std::shared_ptr<MutableRenderable> a = std::make_shared<MutableRenderable>(geom::Rectangle{{0, 0}, {1920, 1080}});
    std::shared_ptr<MutableRenderable> b = std::make_shared<MutableRenderable>(geom::Rectangle{{100, 100}, {640, 480}});
    std::shared_ptr<MutableRenderable> c = std::make_shared<MutableRenderable>(geom::Rectangle{{200, 200}, {320, 240}});
    std::shared_ptr<MutableRenderable> d = std::make_shared<MutableRenderable>(geom::Rectangle{{300, 300}, {160, 120}});
};

}

TEST_F(RangeDamageTrackerTest, reports_changed_before_first_record_and_after_reset)
{
    mg::RenderableList const elements{a, b};

    auto const frame = mc::RangeDamageTracker::capture(elements, default_output);
    EXPECT_FALSE(tracker.is_unchanged(frame));

    tracker.record(frame);
    EXPECT_TRUE(tracker.is_unchanged(mc::RangeDamageTracker::capture(elements, default_output)));

    tracker.reset();
    EXPECT_FALSE(tracker.is_unchanged(mc::RangeDamageTracker::capture(elements, default_output)));
}

TEST_F(RangeDamageTrackerTest, detects_change_in_any_composited_element)
{
    mg::RenderableList const elements{a, b, c};

    tracker.record(mc::RangeDamageTracker::capture(elements, default_output));
    a->set_buffer(std::make_shared<mtd::StubBuffer>());
    EXPECT_FALSE(tracker.is_unchanged(mc::RangeDamageTracker::capture(elements, default_output)));

    tracker.record(mc::RangeDamageTracker::capture(elements, default_output));
    b->set_buffer(std::make_shared<mtd::StubBuffer>());
    EXPECT_FALSE(tracker.is_unchanged(mc::RangeDamageTracker::capture(elements, default_output)));

    tracker.record(mc::RangeDamageTracker::capture(elements, default_output));
    c->set_buffer(std::make_shared<mtd::StubBuffer>());
    EXPECT_FALSE(tracker.is_unchanged(mc::RangeDamageTracker::capture(elements, default_output)));
}

TEST_F(RangeDamageTrackerTest, detects_composited_element_added_removed_or_reordered)
{
    tracker.record(mc::RangeDamageTracker::capture(mg::RenderableList{a, b, c}, default_output));

    // Reordered composited elements
    EXPECT_FALSE(tracker.is_unchanged(
        mc::RangeDamageTracker::capture(mg::RenderableList{b, a, c}, default_output)));

    // Removed composited element
    EXPECT_FALSE(tracker.is_unchanged(
        mc::RangeDamageTracker::capture(mg::RenderableList{a, c}, default_output)));

    // Added composited element
    EXPECT_FALSE(tracker.is_unchanged(
        mc::RangeDamageTracker::capture(mg::RenderableList{a, b, c, d}, default_output)));
}

TEST_F(RangeDamageTrackerTest, detects_renderable_property_changes)
{
    mg::RenderableList const elements{a, b};

    auto const expect_dirty = [&]
    {
        auto const next = mc::RangeDamageTracker::capture(elements, default_output);
        EXPECT_FALSE(tracker.is_unchanged(next));
        tracker.record(next);
    };

    tracker.record(mc::RangeDamageTracker::capture(elements, default_output));

    a->area_ = {{10, 0}, {1920, 1080}};
    expect_dirty();

    a->src_bounds_ = {{1, 1}, {100, 100}};
    expect_dirty();

    a->clip_area_ = geom::Rectangle{{0, 0}, {500, 500}};
    expect_dirty();

    a->alpha_ = 0.8f;
    expect_dirty();

    a->transform_ = glm::mat4{2.0f};
    expect_dirty();

    a->orientation_ = mir_orientation_left;
    expect_dirty();

    a->mirror_mode_ = mir_mirror_mode_horizontal;
    expect_dirty();

    a->shaped_ = true;
    expect_dirty();
}

TEST_F(RangeDamageTrackerTest, detects_output_state_changes)
{
    mg::RenderableList const elements{a, b};

    tracker.record(mc::RangeDamageTracker::capture(elements, default_output));

    auto changed_area = default_output;
    changed_area.view_area = {{0, 0}, {1280, 720}};
    EXPECT_FALSE(tracker.is_unchanged(mc::RangeDamageTracker::capture(elements, changed_area)));

    auto changed_transform = default_output;
    changed_transform.transform = glm::mat2{0, -1, 1, 0};
    EXPECT_FALSE(tracker.is_unchanged(mc::RangeDamageTracker::capture(elements, changed_transform)));

    auto changed_filter = default_output;
    changed_filter.filter = mir_output_filter_grayscale;
    EXPECT_FALSE(tracker.is_unchanged(mc::RangeDamageTracker::capture(elements, changed_filter)));
}

TEST_F(RangeDamageTrackerTest, handles_empty_scene)
{
    tracker.record(mc::RangeDamageTracker::capture(mg::RenderableList{}, default_output));
    EXPECT_TRUE(tracker.is_unchanged(mc::RangeDamageTracker::capture(mg::RenderableList{}, default_output)));
}

TEST_F(RangeDamageTrackerTest, capture_does_not_claim_buffer_on_surface_snapshot)
{
    auto stream = std::make_shared<mc::Stream>();
    ms::BasicSurface surface{
        "test",
        {{0, 0}, {100, 100}},
        mir_pointer_unconfined,
        std::list<ms::StreamInfo>{{stream, {}}},
        nullptr,
        mr::null_scene_report(),
        std::make_shared<mtd::FakeDisplayConfigurationObserverRegistrar>()};

    auto const b1 = std::make_shared<mtd::StubBuffer>(geom::Size{100, 100});
    auto const b2 = std::make_shared<mtd::StubBuffer>(geom::Size{100, 100});
    int c1 = 0;

    stream->submit_buffer(b1, b1->size(), {{0, 0}, geom::SizeD{b1->size()}});
    auto [renderables1, renderable_state1] = surface.generate_renderables(&c1);
    ASSERT_EQ(renderables1.size(), 1u);
    ASSERT_EQ(renderable_state1, ms::Surface::RenderableState::Latest);

    // Capturing the snapshot must peek without claiming b1 on MultiMonitorArbiter.
    tracker.record(mc::RangeDamageTracker::capture(renderables1, default_output));
    EXPECT_TRUE(tracker.is_unchanged(mc::RangeDamageTracker::capture(renderables1, default_output)));

    stream->submit_buffer(b2, b2->size(), {{0, 0}, geom::SizeD{b2->size()}});
    auto [submission2, submission_state2] = stream->next_submission_for_compositor(&c1);
    EXPECT_EQ(submission_state2, mc::BufferStream::SubmissionState::NewerBufferAvailable);
    ASSERT_NE(submission2->peek_buffer(), nullptr);
    EXPECT_EQ(submission2->peek_buffer()->id(), b1->id());
}

TEST_F(RangeDamageTrackerTest, renderable_without_non_claiming_provider_is_never_reported_unchanged)
{
    // FakeRenderable::buffer() returns a valid buffer, but it is not a
    // NonClaimingBufferProvider, so the tracker must not fall back to it.
    auto const plain = std::make_shared<mtd::FakeRenderable>(geom::Rectangle{{0, 0}, {100, 100}});
    mg::RenderableList const elements{plain};

    tracker.record(mc::RangeDamageTracker::capture(elements, default_output));
    EXPECT_FALSE(tracker.is_unchanged(mc::RangeDamageTracker::capture(elements, default_output)));
}

TEST_F(RangeDamageTrackerTest, missing_buffer_is_never_reported_unchanged)
{
    // A renderable with no buffer must not compare equal to another renderable
    // with no buffer: std::nullopt == std::nullopt would otherwise be a false positive.
    a->set_buffer(nullptr);
    mg::RenderableList const elements{a};

    tracker.record(mc::RangeDamageTracker::capture(elements, default_output));
    EXPECT_FALSE(tracker.is_unchanged(mc::RangeDamageTracker::capture(elements, default_output)));
}
