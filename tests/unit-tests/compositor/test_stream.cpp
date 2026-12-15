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
#include "src/server/compositor/submission_providers.h"
#include <mir/compositor/stream.h>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

using namespace testing;
namespace mf = mir::frontend;
namespace mt = mir::test;
namespace mtd = mir::test::doubles;
namespace mc = mir::compositor;
namespace mg = mir::graphics;
namespace geom = mir::geometry;
namespace
{
struct Stream : Test
{
    Stream() :
        buffers{
            std::make_shared<mtd::StubBuffer>(initial_size),
            std::make_shared<mtd::StubBuffer>(initial_size),
            std::make_shared<mtd::StubBuffer>(initial_size)}
    {
    }

    MOCK_METHOD(void, called, (mg::Buffer&), ());

    geom::Size initial_size{44,2};
    std::vector<std::shared_ptr<mg::Buffer>> buffers;
    mc::Stream stream{};
};
}

TEST_F(Stream, tracks_has_buffer)
{
    EXPECT_FALSE(stream.has_submitted_buffer());
    stream.submit_buffer(
            buffers[0],
            buffers[0]->size(),
            {{0, 0}, geom::SizeD{buffers[0]->size()}} );
    EXPECT_TRUE(stream.has_submitted_buffer());
}

TEST_F(Stream, calls_frame_callback_after_scheduling_on_submissions)
{
    int frame_count{0};
    stream.set_frame_posted_callback([&frame_count](auto) { ++frame_count;});
    stream.submit_buffer(
            buffers[0],
            buffers[0]->size(),
            {{0, 0}, geom::SizeD{buffers[0]->size()}} );
    stream.set_frame_posted_callback([](auto) {});
    stream.submit_buffer(
            buffers[0],
            buffers[0]->size(),
            {{0, 0}, geom::SizeD{buffers[0]->size()}} );
    EXPECT_THAT(frame_count, Eq(1));
}

TEST_F(Stream, frame_callback_is_called_without_scheduling_lock)
{
    stream.set_frame_posted_callback(
        [this](auto)
        {
            EXPECT_TRUE(stream.has_submitted_buffer());
        });
    stream.submit_buffer(
            buffers[0],
            buffers[0]->size(),
            {{0, 0}, geom::SizeD{buffers[0]->size()}} );
}

TEST_F(Stream, throws_on_nullptr_submissions)
{
    stream.set_frame_posted_callback([](auto) { FAIL() << "frame-posted should not be called on null buffer"; });
    EXPECT_THROW({
        stream.submit_buffer(
                nullptr,
                buffers[0]->size(),
                {{0, 0}, geom::SizeD{buffers[0]->size()}} );
    }, std::invalid_argument);
    EXPECT_FALSE(stream.has_submitted_buffer());
}

TEST_F(Stream, non_claiming_buffer_does_not_advance_arbiter)
{
    stream.submit_buffer(
        buffers[0],
        buffers[0]->size(),
        {{0, 0}, geom::SizeD{buffers[0]->size()}});

    auto const [first, first_state] = stream.next_submission_for_compositor(this);
    ASSERT_THAT(first_state, Eq(mc::BufferStream::SubmissionState::Latest));
    auto const* provider = dynamic_cast<mc::SubmissionMetadataProvider const*>(first.get());
    ASSERT_THAT(provider, NotNull());
    auto const first_metadata = provider->submission_metadata();
    ASSERT_TRUE(first_metadata.has_value());
    EXPECT_THAT(first_metadata->identity.get(), NotNull());
    EXPECT_THAT(first_metadata->buffer, Eq(buffers[0]));

    stream.submit_buffer(
        buffers[1],
        buffers[1]->size(),
        {{0, 0}, geom::SizeD{buffers[1]->size()}});

    // Reading the buffer without claiming must not mark the compositor as a user
    // of the current submission, so the arbiter does not advance yet.
    auto const [second, second_state] = stream.next_submission_for_compositor(this);
    EXPECT_THAT(second_state, Eq(mc::BufferStream::SubmissionState::NewerBufferAvailable));
    EXPECT_THAT(second->claim_buffer(), Eq(buffers[0]));

    auto const [third, third_state] = stream.next_submission_for_compositor(this);
    EXPECT_THAT(third_state, Eq(mc::BufferStream::SubmissionState::Latest));
    EXPECT_THAT(third->claim_buffer(), Eq(buffers[1]));

    auto const* third_provider = dynamic_cast<mc::SubmissionMetadataProvider const*>(third.get());
    ASSERT_THAT(third_provider, NotNull());
    auto const third_metadata = third_provider->submission_metadata();
    ASSERT_TRUE(third_metadata.has_value());
    EXPECT_THAT(third_metadata->identity.get(), NotNull());
    EXPECT_THAT(third_metadata->identity, Ne(first_metadata->identity));
    EXPECT_THAT(third_metadata->buffer, Eq(buffers[1]));
}

TEST_F(Stream, same_buffer_resubmission_gets_new_identity)
{
    stream.submit_buffer(
        buffers[0],
        buffers[0]->size(),
        {{0, 0}, geom::SizeD{buffers[0]->size()}});

    auto const [first, first_state] = stream.next_submission_for_compositor(this);
    ASSERT_THAT(first_state, Eq(mc::BufferStream::SubmissionState::Latest));
    auto const* first_provider = dynamic_cast<mc::SubmissionMetadataProvider const*>(first.get());
    ASSERT_THAT(first_provider, NotNull());
    auto const first_metadata = first_provider->submission_metadata();
    ASSERT_TRUE(first_metadata.has_value());
    EXPECT_THAT(first_metadata->buffer, Eq(buffers[0]));

    // Claim the current submission so the arbiter advances to the next one.
    EXPECT_THAT(first->claim_buffer(), Eq(buffers[0]));

    stream.submit_buffer(
        buffers[0],
        buffers[0]->size(),
        {{0, 0}, geom::SizeD{buffers[0]->size()}});

    auto const [second, second_state] = stream.next_submission_for_compositor(this);
    ASSERT_THAT(second_state, Eq(mc::BufferStream::SubmissionState::Latest));
    auto const* second_provider = dynamic_cast<mc::SubmissionMetadataProvider const*>(second.get());
    ASSERT_THAT(second_provider, NotNull());
    auto const second_metadata = second_provider->submission_metadata();
    ASSERT_TRUE(second_metadata.has_value());
    EXPECT_THAT(second_metadata->buffer, Eq(buffers[0]));
    EXPECT_THAT(second_metadata->identity, Ne(first_metadata->identity));
}

TEST_F(Stream, all_consumers_share_submission_identity)
{
    stream.submit_buffer(
        buffers[0],
        buffers[0]->size(),
        {{0, 0}, geom::SizeD{buffers[0]->size()}});

    auto const [first, first_state] = stream.next_submission_for_compositor(this);
    ASSERT_THAT(first_state, Eq(mc::BufferStream::SubmissionState::Latest));
    auto const [second, second_state] = stream.next_submission_for_compositor(&stream);
    ASSERT_THAT(second_state, Eq(mc::BufferStream::SubmissionState::NewerBufferAvailable));

    auto const* first_provider = dynamic_cast<mc::SubmissionMetadataProvider const*>(first.get());
    auto const* second_provider = dynamic_cast<mc::SubmissionMetadataProvider const*>(second.get());
    ASSERT_THAT(first_provider, NotNull());
    ASSERT_THAT(second_provider, NotNull());
    auto const first_metadata = first_provider->submission_metadata();
    auto const second_metadata = second_provider->submission_metadata();
    ASSERT_TRUE(first_metadata.has_value());
    ASSERT_TRUE(second_metadata.has_value());
    EXPECT_THAT(second_metadata->identity, Eq(first_metadata->identity));
    EXPECT_THAT(second_metadata->buffer, Eq(buffers[0]));
}
