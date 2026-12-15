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

#include "src/server/compositor/primary_framebuffer_tracker.h"
#include "src/server/compositor/non_claiming_buffer_provider.h"
#include "src/server/report/null_report_factory.h"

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

struct PrimaryFramebufferTrackerTest : testing::Test
{
    mc::PrimaryFramebufferTracker tracker;

    std::shared_ptr<MutableRenderable> a = std::make_shared<MutableRenderable>(geom::Rectangle{{0, 0}, {1920, 1080}});
    std::shared_ptr<MutableRenderable> b = std::make_shared<MutableRenderable>(geom::Rectangle{{100, 100}, {640, 480}});
    std::shared_ptr<MutableRenderable> c = std::make_shared<MutableRenderable>(geom::Rectangle{{200, 200}, {320, 240}});
    std::shared_ptr<MutableRenderable> d = std::make_shared<MutableRenderable>(geom::Rectangle{{300, 300}, {160, 120}});
};

}

TEST_F(PrimaryFramebufferTrackerTest, reports_changed_before_first_record_and_after_reset)
{
    mg::RenderableList const elements{a, b};

    auto const frame = mc::PrimaryFramebufferTracker::capture(elements);
    EXPECT_FALSE(tracker.is_unchanged(frame));

    tracker.record(frame);
    EXPECT_TRUE(tracker.is_unchanged(mc::PrimaryFramebufferTracker::capture(elements)));

    tracker.reset();
    EXPECT_FALSE(tracker.is_unchanged(mc::PrimaryFramebufferTracker::capture(elements)));
}

TEST_F(PrimaryFramebufferTrackerTest, detects_change_in_any_composited_element)
{
    mg::RenderableList const elements{a, b, c};

    tracker.record(mc::PrimaryFramebufferTracker::capture(elements));
    a->set_buffer(std::make_shared<mtd::StubBuffer>());
    EXPECT_FALSE(tracker.is_unchanged(mc::PrimaryFramebufferTracker::capture(elements)));

    tracker.record(mc::PrimaryFramebufferTracker::capture(elements));
    b->set_buffer(std::make_shared<mtd::StubBuffer>());
    EXPECT_FALSE(tracker.is_unchanged(mc::PrimaryFramebufferTracker::capture(elements)));

    tracker.record(mc::PrimaryFramebufferTracker::capture(elements));
    c->set_buffer(std::make_shared<mtd::StubBuffer>());
    EXPECT_FALSE(tracker.is_unchanged(mc::PrimaryFramebufferTracker::capture(elements)));
}

TEST_F(PrimaryFramebufferTrackerTest, detects_composited_element_added_removed_or_reordered)
{
    tracker.record(mc::PrimaryFramebufferTracker::capture(mg::RenderableList{a, b, c}));

    // Reordered composited elements
    EXPECT_FALSE(tracker.is_unchanged(
        mc::PrimaryFramebufferTracker::capture(mg::RenderableList{b, a, c})));

    // Removed composited element
    EXPECT_FALSE(tracker.is_unchanged(
        mc::PrimaryFramebufferTracker::capture(mg::RenderableList{a, c})));

    // Added composited element
    EXPECT_FALSE(tracker.is_unchanged(
        mc::PrimaryFramebufferTracker::capture(mg::RenderableList{a, b, c, d})));
}

TEST_F(PrimaryFramebufferTrackerTest, detects_renderable_property_changes)
{
    mg::RenderableList const elements{a, b};

    auto const expect_dirty = [&]
    {
        auto const next = mc::PrimaryFramebufferTracker::capture(elements);
        EXPECT_FALSE(tracker.is_unchanged(next));
        tracker.record(next);
    };

    tracker.record(mc::PrimaryFramebufferTracker::capture(elements));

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

TEST_F(PrimaryFramebufferTrackerTest, handles_empty_scene)
{
    tracker.record(mc::PrimaryFramebufferTracker::capture(mg::RenderableList{}));
    EXPECT_TRUE(tracker.is_unchanged(mc::PrimaryFramebufferTracker::capture(mg::RenderableList{})));
}

TEST_F(PrimaryFramebufferTrackerTest, capture_does_not_claim_buffer_on_surface_snapshot)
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
    tracker.record(mc::PrimaryFramebufferTracker::capture(renderables1));
    EXPECT_TRUE(tracker.is_unchanged(mc::PrimaryFramebufferTracker::capture(renderables1)));

    stream->submit_buffer(b2, b2->size(), {{0, 0}, geom::SizeD{b2->size()}});
    auto [submission2, submission_state2] = stream->next_submission_for_compositor(&c1);
    EXPECT_EQ(submission_state2, mc::BufferStream::SubmissionState::NewerBufferAvailable);
    auto const provider = dynamic_cast<mc::NonClaimingBufferProvider const*>(submission2.get());
    ASSERT_NE(provider, nullptr);
    ASSERT_NE(provider->peek_buffer(), nullptr);
    EXPECT_EQ(provider->peek_buffer()->id(), b1->id());
}

TEST_F(PrimaryFramebufferTrackerTest, renderable_without_non_claiming_provider_is_never_reported_unchanged)
{
    // FakeRenderable::buffer() returns a valid buffer, but it is not a
    // NonClaimingBufferProvider, so the tracker must not fall back to it.
    auto const plain = std::make_shared<mtd::FakeRenderable>(geom::Rectangle{{0, 0}, {100, 100}});
    mg::RenderableList const elements{plain};

    tracker.record(mc::PrimaryFramebufferTracker::capture(elements));
    EXPECT_FALSE(tracker.is_unchanged(mc::PrimaryFramebufferTracker::capture(elements)));
}

TEST_F(PrimaryFramebufferTrackerTest, missing_buffer_is_never_reported_unchanged)
{
    // A renderable with no buffer must not compare equal to another renderable
    // with no buffer: an empty weak pointer would otherwise be a false positive.
    a->set_buffer(nullptr);
    mg::RenderableList const elements{a};

    tracker.record(mc::PrimaryFramebufferTracker::capture(elements));
    EXPECT_FALSE(tracker.is_unchanged(mc::PrimaryFramebufferTracker::capture(elements)));
}

TEST_F(PrimaryFramebufferTrackerTest, does_not_keep_recorded_buffer_alive)
{
    auto buffer = std::make_shared<mtd::StubBuffer>(geom::Size{100, 100});
    a->set_buffer(buffer);
    mg::RenderableList const elements{a};

    auto const owners_before = buffer.use_count();
    tracker.record(mc::PrimaryFramebufferTracker::capture(elements));
    EXPECT_EQ(buffer.use_count(), owners_before);
    EXPECT_TRUE(tracker.is_unchanged(mc::PrimaryFramebufferTracker::capture(elements)));

    // Dropping the last owner expires the tracked buffer.
    a->set_buffer(nullptr);
    buffer.reset();
    EXPECT_FALSE(tracker.is_unchanged(mc::PrimaryFramebufferTracker::capture(elements)));
}

TEST_F(PrimaryFramebufferTrackerTest, detects_expired_buffer_and_same_buffer_id_reuse)
{
    auto const id = mg::BufferID{42};
    auto first = std::make_shared<mtd::StubBuffer>(id);
    a->set_buffer(first);
    mg::RenderableList const elements{a};

    tracker.record(mc::PrimaryFramebufferTracker::capture(elements));
    EXPECT_TRUE(tracker.is_unchanged(mc::PrimaryFramebufferTracker::capture(elements)));

    // The original buffer is destroyed; a new buffer reuses the same BufferID.
    a->set_buffer(nullptr);
    first.reset();
    auto second = std::make_shared<mtd::StubBuffer>(id);
    a->set_buffer(second);

    EXPECT_FALSE(tracker.is_unchanged(mc::PrimaryFramebufferTracker::capture(elements)));
}

TEST_F(PrimaryFramebufferTrackerTest, null_renderable_is_never_reported_unchanged)
{
    mg::RenderableList const elements{a, nullptr};

    tracker.record(mc::PrimaryFramebufferTracker::capture(elements));
    EXPECT_FALSE(tracker.is_unchanged(mc::PrimaryFramebufferTracker::capture(elements)));
}
