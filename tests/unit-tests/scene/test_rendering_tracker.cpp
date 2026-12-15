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

#include <mir/scene/surface_observer.h>
#include "src/server/scene/rendering_tracker.h"
#include <mir/test/doubles/mock_surface.h>
#include <mir/test/doubles/stub_buffer.h>

#include <gtest/gtest.h>
#include <gmock/gmock.h>

namespace mtd = mir::test::doubles;
namespace mc = mir::compositor;
namespace mg = mir::graphics;
namespace ms = mir::scene;

namespace
{

struct RenderingTrackerTest : testing::Test
{
    std::shared_ptr<testing::NiceMock<mtd::MockSurface>> const mock_surface{
        std::make_shared<testing::NiceMock<mtd::MockSurface>>()};
    mir::scene::RenderingTracker tracker{mock_surface};
    mc::CompositorID const compositor_id1{&mock_surface};
    mc::CompositorID const compositor_id2{&compositor_id1};
    mc::CompositorID const compositor_id3{&compositor_id2};
};

}

TEST_F(RenderingTrackerTest, occludes_surface_when_occluded_in_single_compositor)
{
    using namespace testing;

    std::set<mc::CompositorID> const compositors{compositor_id1};

    EXPECT_CALL(
        *mock_surface,
        configure(mir_window_attrib_visibility, mir_window_visibility_occluded));

    tracker.active_compositors(compositors);

    tracker.occluded_in(compositor_id1);
}

TEST_F(RenderingTrackerTest, exposes_surface_when_rendered_in_single_compositor)
{
    using namespace testing;

    std::set<mc::CompositorID> const compositors{compositor_id1};

    EXPECT_CALL(
        *mock_surface,
        configure(mir_window_attrib_visibility, mir_window_visibility_exposed));

    tracker.active_compositors(compositors);

    tracker.rendered_in(compositor_id1);
}

TEST_F(RenderingTrackerTest, exposes_surface_when_rendered_in_one_of_many_compositors)
{
    using namespace testing;

    std::set<mc::CompositorID> const compositors{compositor_id1, compositor_id2, compositor_id3};

    EXPECT_CALL(
        *mock_surface,
        configure(mir_window_attrib_visibility, mir_window_visibility_exposed));

    tracker.active_compositors(compositors);

    tracker.occluded_in(compositor_id1);
    tracker.rendered_in(compositor_id2);
}

TEST_F(RenderingTrackerTest, does_not_occlude_surface_when_not_occluded_in_all_compositors)
{
    using namespace testing;

    std::set<mc::CompositorID> const compositors{compositor_id1, compositor_id2, compositor_id3};

    EXPECT_CALL(
        *mock_surface,
        configure(mir_window_attrib_visibility, mir_window_visibility_occluded))
        .Times(0);

    tracker.active_compositors(compositors);

    tracker.occluded_in(compositor_id1);
    tracker.occluded_in(compositor_id2);
}

TEST_F(RenderingTrackerTest, occludes_surface_when_occluded_in_all_compositors)
{
    using namespace testing;

    std::set<mc::CompositorID> const compositors{compositor_id1, compositor_id2, compositor_id3};

    EXPECT_CALL(
        *mock_surface,
        configure(mir_window_attrib_visibility, mir_window_visibility_occluded));

    tracker.active_compositors(compositors);

    tracker.occluded_in(compositor_id1);
    tracker.occluded_in(compositor_id2);
    tracker.occluded_in(compositor_id3);
}

TEST_F(RenderingTrackerTest, occludes_surface_when_occluded_in_remaining_compositors_after_removing_compositor)
{
    using namespace testing;

    std::set<mc::CompositorID> compositors{compositor_id1, compositor_id2, compositor_id3};

    tracker.active_compositors(compositors);

    tracker.occluded_in(compositor_id1);
    tracker.occluded_in(compositor_id2);
    tracker.rendered_in(compositor_id3);

    Mock::VerifyAndClearExpectations(mock_surface.get());

    EXPECT_CALL(
        *mock_surface,
        configure(mir_window_attrib_visibility, mir_window_visibility_occluded));

    compositors.erase(compositor_id3);
    tracker.active_compositors(compositors);
}

TEST_F(RenderingTrackerTest, throws_when_passed_inactive_compositor_id)
{
    EXPECT_THROW({
        tracker.occluded_in(compositor_id1);
    }, std::logic_error);

    EXPECT_THROW({
        tracker.rendered_in(compositor_id2);
    }, std::logic_error);
}

TEST_F(RenderingTrackerTest, composited_in_tracks_generation_per_stream_and_compositor)
{
    using namespace testing;

    void const* const stream1 = &tracker;
    void const* const stream2 = &compositor_id1;
    auto const buffer = std::make_shared<mtd::StubBuffer>();
    auto const submission = std::make_shared<int>(1);
    auto const other_submission = std::make_shared<int>(2);
    ms::CompositionKey const key{submission, 5, 0};
    tracker.composited_in(compositor_id1, stream1, 7, key, buffer);
    tracker.composited_in(compositor_id1, stream2, 9, key, buffer);
    tracker.composited_in(compositor_id2, stream1, 9, key, buffer);

    EXPECT_THAT(tracker.last_composited_in(compositor_id1, stream1, key, buffer), Optional(Eq(7)));
    EXPECT_THAT(tracker.last_composited_in(compositor_id1, stream2, key, buffer), Optional(Eq(9)));
    EXPECT_THAT(tracker.last_composited_in(compositor_id2, stream1, key, buffer), Optional(Eq(9)));
    EXPECT_THAT(tracker.last_composited_in(compositor_id1, stream1, ms::CompositionKey{other_submission, 5, 0}, buffer), Eq(std::nullopt));
    EXPECT_THAT(tracker.last_composited_in(compositor_id1, stream1, ms::CompositionKey{nullptr, 5, 0}, buffer), Eq(std::nullopt));
    EXPECT_THAT(tracker.last_composited_in(compositor_id1, stream1, ms::CompositionKey{submission, 6, 0}, buffer), Eq(std::nullopt));
    EXPECT_THAT(tracker.last_composited_in(compositor_id1, stream1, ms::CompositionKey{submission, 5, 1}, buffer), Eq(std::nullopt));
    EXPECT_THAT(tracker.last_composited_in(compositor_id2, stream2, key, buffer), Eq(std::nullopt));
}

TEST_F(RenderingTrackerTest, active_compositors_prunes_inactive_and_reused_ids)
{
    using namespace testing;

    void const* const stream = &tracker;
    auto const buffer = std::make_shared<mtd::StubBuffer>();
    auto const submission = std::make_shared<int>(1);
    ms::CompositionKey const key{submission, 5, 0};
    tracker.active_compositors({compositor_id1});
    tracker.composited_in(compositor_id1, stream, 7, key, buffer);
    tracker.composited_in(compositor_id2, stream, 9, key, buffer);

    tracker.active_compositors({compositor_id1, compositor_id2});
    EXPECT_THAT(tracker.last_composited_in(compositor_id1, stream, key, buffer), Optional(Eq(7)));
    EXPECT_THAT(tracker.last_composited_in(compositor_id2, stream, key, buffer), Eq(std::nullopt));

    tracker.active_compositors({compositor_id1});
    EXPECT_THAT(tracker.last_composited_in(compositor_id1, stream, key, buffer), Optional(Eq(7)));

    tracker.active_compositors({});
    tracker.active_compositors({compositor_id1});
    EXPECT_THAT(tracker.last_composited_in(compositor_id1, stream, key, buffer), Eq(std::nullopt));
}

TEST_F(RenderingTrackerTest, different_or_expired_buffer_invalidates_generation)
{
    using namespace testing;

    void const* const stream = &tracker;
    auto buffer = std::make_shared<mtd::StubBuffer>();
    auto const other_buffer = std::make_shared<mtd::StubBuffer>();
    auto const submission = std::make_shared<int>(1);
    ms::CompositionKey const key{submission, 5, 0};
    tracker.composited_in(compositor_id1, stream, 7, key, buffer);

    EXPECT_THAT(tracker.last_composited_in(compositor_id1, stream, key, buffer), Optional(Eq(7)));
    EXPECT_THAT(tracker.last_composited_in(compositor_id1, stream, key, other_buffer), Eq(std::nullopt));

    std::weak_ptr<mg::Buffer> const weak_buffer = buffer;
    buffer.reset();
    ASSERT_TRUE(weak_buffer.expired());
    EXPECT_THAT(tracker.last_composited_in(compositor_id1, stream, key, buffer), Eq(std::nullopt));
}

TEST_F(RenderingTrackerTest, expired_submission_identity_invalidates_generation)
{
    using namespace testing;

    void const* const stream = &tracker;
    auto const buffer = std::make_shared<mtd::StubBuffer>();
    std::weak_ptr<void const> weak_submission;
    {
        auto const submission = std::make_shared<int>(1);
        weak_submission = submission;
        ms::CompositionKey const key{submission, 5, 0};
        tracker.composited_in(compositor_id1, stream, 7, key, buffer);
        EXPECT_THAT(tracker.last_composited_in(compositor_id1, stream, key, buffer), Optional(Eq(7)));
    }

    // The record holds only a weak reference to the submission identity.
    ASSERT_TRUE(weak_submission.expired());

    auto const other_submission = std::make_shared<int>(2);
    ms::CompositionKey const other_key{other_submission, 5, 0};
    EXPECT_THAT(tracker.last_composited_in(compositor_id1, stream, other_key, buffer), Eq(std::nullopt));
}
