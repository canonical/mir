/*
 * Copyright © Canonical Ltd.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 or 3 as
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

#include "src/server/compositor/primary_framebuffer_tracker.h"
#include "src/server/report/null_report_factory.h"

#include <mir/compositor/stream.h>
#include <mir/compositor/submission_identity.h>
#include <mir/scene/basic_surface.h>
#include <mir/test/doubles/fake_display_configuration_observer_registrar.h>
#include <mir/test/doubles/fake_renderable.h>
#include <mir/test/doubles/stub_buffer.h>

#include <gtest/gtest.h>
#include <gmock/gmock.h>

#include <glm/glm.hpp>

#include <functional>
#include <list>
#include <memory>
#include <optional>
#include <string_view>

using namespace testing;
namespace mc = mir::compositor;
namespace mg = mir::graphics;
namespace ms = mir::scene;
namespace mtd = mir::test::doubles;
namespace mr = mir::report;
namespace geom = mir::geometry;

using Tracker = mc::PrimaryFramebufferTracker;

namespace
{
struct RenderableState
{
    geom::Rectangle screen_position{{0, 0}, {10, 10}};
    geom::RectangleD src_bounds{{0, 0}, {10, 10}};
    std::optional<geom::Rectangle> clip_area;
    float alpha{1.0f};
    glm::mat4 transformation{1.0f};
    MirOrientation orientation{mir_orientation_normal};
    MirMirrorMode mirror_mode{mir_mirror_mode_none};
    bool shaped{false};
};

// Stands in for a stream submission, which owns its buffer.
struct FakeSubmission
{
    std::shared_ptr<mg::Buffer> buffer;
};

auto make_submission(
    std::shared_ptr<mg::Buffer> buffer = std::make_shared<mtd::StubBuffer>(geom::Size{10, 10}))
    -> std::shared_ptr<FakeSubmission const>
{
    return std::make_shared<FakeSubmission const>(FakeSubmission{std::move(buffer)});
}

class TrackedRenderable : public mg::Renderable, public mc::SubmissionIdentity
{
public:
    TrackedRenderable(
        std::shared_ptr<FakeSubmission const> submission,
        RenderableState state = {})
        : state{state},
          submission{std::move(submission)}
    {
    }

    auto submission_identity() const -> std::shared_ptr<void const> override { return submission; }
    auto id() const -> ID override { return this; }
    auto buffer() const -> std::shared_ptr<mg::Buffer> override { return submission ? submission->buffer : nullptr; }
    auto screen_position() const -> geom::Rectangle override { return state.screen_position; }
    auto src_bounds() const -> geom::RectangleD override { return state.src_bounds; }
    auto clip_area() const -> std::optional<geom::Rectangle> override { return state.clip_area; }
    auto alpha() const -> float override { return state.alpha; }
    auto transformation() const -> glm::mat4 override { return state.transformation; }
    auto orientation() const -> MirOrientation override { return state.orientation; }
    auto mirror_mode() const -> MirMirrorMode override { return state.mirror_mode; }
    auto shaped() const -> bool override { return state.shaped; }
    auto surface_if_any() const -> std::optional<ms::Surface const*> override { return std::nullopt; }
    auto opaque_region() const -> std::optional<geom::Rectangles> override { return std::nullopt; }

    auto clone() const -> std::shared_ptr<TrackedRenderable>
    {
        return std::make_shared<TrackedRenderable>(submission, state);
    }

    RenderableState state;

private:
    std::shared_ptr<FakeSubmission const> submission;
};

auto make_renderable(std::shared_ptr<FakeSubmission const> submission = make_submission())
    -> std::shared_ptr<TrackedRenderable>
{
    return std::make_shared<TrackedRenderable>(std::move(submission));
}

struct TrackedSurface
{
    std::shared_ptr<mc::Stream> stream{std::make_shared<mc::Stream>()};
    std::shared_ptr<mtd::StubBuffer> buffer{std::make_shared<mtd::StubBuffer>(geom::Size{10, 10})};
    ms::BasicSurface surface{
        "tracker",
        geom::Rectangle{{0, 0}, {10, 10}},
        mir_pointer_unconfined,
        std::list<ms::StreamInfo>{{stream, {}}},
        nullptr,
        mr::null_scene_report(),
        std::make_shared<mtd::FakeDisplayConfigurationObserverRegistrar>()};

    TrackedSurface() { submit(); }
    void submit() const { stream->submit_buffer(buffer, buffer->size(), {{0, 0}, geom::SizeD{buffer->size()}}); }
};

struct StateMutation
{
    std::string_view name;
    std::function<void(RenderableState&)> apply;
};

struct OutputMutation
{
    std::string_view name;
    std::function<void(mc::PrimaryFramebufferTracker::OutputState&)> apply;
};

struct UnprovableRenderable
{
    std::string_view name;
    std::function<std::shared_ptr<mg::Renderable>()> make;
};

struct PrimaryFramebufferTracker : Test
{
    mc::PrimaryFramebufferTracker tracker;
    mc::PrimaryFramebufferTracker::OutputState output{
        geom::Rectangle{{0, 0}, {10, 10}},
        glm::mat2{1.0f},
        mir_output_filter_none};
};

struct PrimaryFramebufferTrackerStateChange : PrimaryFramebufferTracker, WithParamInterface<StateMutation> {};

struct PrimaryFramebufferTrackerOutputChange : PrimaryFramebufferTracker, WithParamInterface<OutputMutation> {};

struct PrimaryFramebufferTrackerUnprovable : PrimaryFramebufferTracker, WithParamInterface<UnprovableRenderable> {};
}

TEST_F(PrimaryFramebufferTracker, empty_list_is_unchanged_only_after_it_is_recorded)
{
    mg::RenderableList const empty_list;

    EXPECT_FALSE(tracker.is_unchanged(Tracker::capture(empty_list, output)));

    tracker.record(Tracker::capture(empty_list, output));

    EXPECT_TRUE(tracker.is_unchanged(Tracker::capture(empty_list, output)));
}

TEST_F(PrimaryFramebufferTracker, reports_unchanged_for_identical_set_in_same_order)
{
    auto const r1 = make_renderable();
    auto const r2 = make_renderable();

    tracker.record(Tracker::capture({r1, r2}, output));

    EXPECT_TRUE(tracker.is_unchanged(Tracker::capture({r1->clone(), r2->clone()}, output)));
}

TEST_F(PrimaryFramebufferTracker, reports_changed_when_order_or_count_changes)
{
    auto const r1 = make_renderable();
    auto const r2 = make_renderable();
    auto const r3 = make_renderable();

    tracker.record(Tracker::capture({r1, r2}, output));

    EXPECT_FALSE(tracker.is_unchanged(Tracker::capture({r2->clone(), r1->clone()}, output)));
    EXPECT_FALSE(tracker.is_unchanged(Tracker::capture({r1->clone()}, output)));
    EXPECT_FALSE(tracker.is_unchanged(Tracker::capture({r1->clone(), r2->clone(), r3->clone()}, output)));
}

TEST_F(PrimaryFramebufferTracker, reports_changed_when_submission_is_replaced)
{
    auto const original = make_renderable();
    tracker.record(Tracker::capture({original}, output));
    ASSERT_TRUE(tracker.is_unchanged(Tracker::capture({original->clone()}, output)));

    EXPECT_FALSE(tracker.is_unchanged(Tracker::capture({make_renderable()}, output)));
}

TEST_F(PrimaryFramebufferTracker, does_not_keep_tracked_buffer_alive_and_reports_changed_when_expired)
{
    std::weak_ptr<mg::Buffer> weak_buf;

    {
        auto const buffer = std::make_shared<mtd::StubBuffer>(geom::Size{10, 10});
        weak_buf = buffer;
        tracker.record(Tracker::capture({make_renderable(make_submission(buffer))}, output));
    }

    EXPECT_TRUE(weak_buf.expired());
    // An expired entry locks to null, so only a null identity could wrongly match it.
    EXPECT_FALSE(tracker.is_unchanged(Tracker::capture({make_renderable(nullptr)}, output)));
}

TEST_P(PrimaryFramebufferTrackerStateChange, reports_changed_when_renderable_state_changes)
{
    auto const original = make_renderable();
    tracker.record(Tracker::capture({original}, output));

    auto const changed = original->clone();
    GetParam().apply(changed->state);

    EXPECT_FALSE(tracker.is_unchanged(Tracker::capture({changed}, output)));
}

INSTANTIATE_TEST_SUITE_P(
    PrimaryFramebufferTracker,
    PrimaryFramebufferTrackerStateChange,
    Values(
        StateMutation{"screen_position", [](RenderableState& s) { s.screen_position = {{1, 2}, {3, 4}}; }},
        StateMutation{"src_bounds", [](RenderableState& s) { s.src_bounds = {{1, 2}, {3, 4}}; }},
        StateMutation{"clip_area", [](RenderableState& s) { s.clip_area = geom::Rectangle{{1, 2}, {3, 4}}; }},
        StateMutation{"alpha", [](RenderableState& s) { s.alpha = 0.5f; }},
        StateMutation{"transformation", [](RenderableState& s) { s.transformation = glm::mat4{2.0f}; }},
        StateMutation{"orientation", [](RenderableState& s) { s.orientation = mir_orientation_inverted; }},
        StateMutation{"mirror_mode", [](RenderableState& s) { s.mirror_mode = mir_mirror_mode_horizontal; }},
        StateMutation{"shaped", [](RenderableState& s) { s.shaped = true; }}),
    [](TestParamInfo<StateMutation> const& info) { return std::string{info.param.name}; });

TEST_P(PrimaryFramebufferTrackerOutputChange, reports_changed_when_output_changes)
{
    auto const original = make_renderable();
    tracker.record(Tracker::capture({original}, output));
    ASSERT_TRUE(tracker.is_unchanged(Tracker::capture({original->clone()}, output)));

    auto changed_output = output;
    GetParam().apply(changed_output);

    EXPECT_FALSE(tracker.is_unchanged(Tracker::capture({original->clone()}, changed_output)));
}

INSTANTIATE_TEST_SUITE_P(
    PrimaryFramebufferTracker,
    PrimaryFramebufferTrackerOutputChange,
    Values(
        OutputMutation{"view_area", [](mc::PrimaryFramebufferTracker::OutputState& o) { o.view_area = {{1, 2}, {3, 4}}; }},
        OutputMutation{"transform", [](mc::PrimaryFramebufferTracker::OutputState& o) { o.transform = glm::mat2{2.0f}; }},
        OutputMutation{"filter", [](mc::PrimaryFramebufferTracker::OutputState& o) { o.filter = mir_output_filter_grayscale; }}),
    [](TestParamInfo<OutputMutation> const& info) { return std::string{info.param.name}; });

TEST_P(PrimaryFramebufferTrackerUnprovable, reports_changed_when_identity_is_unprovable)
{
    auto const valid = make_renderable();
    auto const unprovable = GetParam().make();

    tracker.record(Tracker::capture({valid}, output));
    ASSERT_TRUE(tracker.is_unchanged(Tracker::capture({valid->clone()}, output)));
    EXPECT_FALSE(tracker.is_unchanged(Tracker::capture({unprovable}, output)));

    tracker.record(Tracker::capture({unprovable}, output));
    EXPECT_FALSE(tracker.is_unchanged(Tracker::capture({valid->clone()}, output)));
    EXPECT_FALSE(tracker.is_unchanged(Tracker::capture({unprovable}, output)));
}

INSTANTIATE_TEST_SUITE_P(
    PrimaryFramebufferTracker,
    PrimaryFramebufferTrackerUnprovable,
    Values(
        UnprovableRenderable{"without_identity_interface", []() -> std::shared_ptr<mg::Renderable>
            { return std::make_shared<mtd::FakeRenderable>(geom::Rectangle{{0, 0}, {10, 10}}); }},
        UnprovableRenderable{"with_null_identity", []() -> std::shared_ptr<mg::Renderable>
            { return make_renderable(nullptr); }}),
    [](TestParamInfo<UnprovableRenderable> const& info) { return std::string{info.param.name}; });

TEST_F(PrimaryFramebufferTracker, reset_clears_recorded_state)
{
    auto const r1 = make_renderable();

    tracker.record(Tracker::capture({r1}, output));
    EXPECT_TRUE(tracker.is_unchanged(Tracker::capture({r1->clone()}, output)));

    tracker.reset();
    EXPECT_FALSE(tracker.is_unchanged(Tracker::capture({r1->clone()}, output)));
}

TEST_F(PrimaryFramebufferTracker, tracks_surface_snapshots_across_stream_resubmission)
{
    TrackedSurface tracked_surface;

    auto const first = tracked_surface.surface.generate_renderables(this).first;
    ASSERT_THAT(first, SizeIs(1));
    tracker.record(Tracker::capture(first, output));
    // The renderer claims what it composites; the arbiter only advances a claiming compositor.
    first[0]->buffer();
    EXPECT_TRUE(tracker.is_unchanged(
        Tracker::capture(tracked_surface.surface.generate_renderables(this).first, output)));

    // Resubmitting the same buffer yields a new submission identity.
    tracked_surface.submit();
    EXPECT_FALSE(tracker.is_unchanged(
        Tracker::capture(tracked_surface.surface.generate_renderables(this).first, output)));
}

TEST_F(PrimaryFramebufferTracker, does_not_consume_tracked_submissions)
{
    TrackedSurface tracked_surface;

    auto const first = tracked_surface.surface.generate_renderables(this).first;
    ASSERT_THAT(first, SizeIs(1));
    tracker.record(Tracker::capture(first, output));
    ASSERT_TRUE(tracker.is_unchanged(Tracker::capture(first, output)));

    // An unclaimed submission is offered again rather than advanced past.
    tracked_surface.submit();
    auto const [second, state] = tracked_surface.surface.generate_renderables(this);
    EXPECT_THAT(state, Eq(ms::Surface::RenderableState::NewerBufferAvailable));
    EXPECT_TRUE(tracker.is_unchanged(Tracker::capture(second, output)));
}
