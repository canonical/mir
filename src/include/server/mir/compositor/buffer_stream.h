/*
 * Copyright © Canonical Ltd.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 or 3,
 * as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef MIR_COMPOSITOR_BUFFER_STREAM_H_
#define MIR_COMPOSITOR_BUFFER_STREAM_H_

#include <mir/geometry/size.h>
#include <mir/geometry/rectangle.h>
#include <mir/frontend/buffer_stream.h>
#include <mir/graphics/drm_formats.h>
#include <mir_toolkit/common.h>
#include <mir/graphics/buffer_id.h>

#include <memory>

namespace mir
{
namespace graphics
{
class Buffer;
}

namespace compositor
{

class BufferStream : public frontend::BufferStream
{
public:
    class Submission;

    enum class SubmissionState
    {
        Latest,                     ///< This submission contains the most recent buffer
        NewerBufferAvailable,       ///< There is another buffer available after this one; another composition is required.
    };

    virtual ~BufferStream() = default;

    virtual auto next_submission_for_compositor(void const* user_id) -> std::pair<std::shared_ptr<Submission>, SubmissionState> = 0;
    virtual auto has_submitted_buffer() const -> bool = 0;

    class Submission
    {
    public:
        virtual ~Submission() = default;
        /**
         * Mark this Submission as used, consuming this frame
         */
        virtual auto claim_buffer() -> std::shared_ptr<graphics::Buffer> = 0;

        /**
         * Logical (destination) size of this buffer
         */
        virtual auto size() const -> geometry::Size = 0;

        /**
         * Sample region of the source buffer
         */
        virtual auto source_rect() const -> geometry::RectangleD = 0;

        /**
         * Pixel format
         */
        virtual auto pixel_format() const -> graphics::DRMFormat = 0;

        /**
         * Opaque identity of this submission, shared by all consumers.
         * A new identity is created for each submit_buffer(), even when the same
         * buffer is reused. The identity keeps the submitted buffer alive, so a
         * live identity proves the buffer has not been recycled; holders that
         * must not extend buffer lifetime keep weak references.
         * Reading the identity does not claim or consume the frame.
         * Returns null when no identity is available; callers must assume the frame
         * may have changed.
         */
        virtual auto submission_identity() const -> std::shared_ptr<void const> = 0;
    };
};

}
}

#endif /* MIR_COMPOSITOR_BUFFER_STREAM_H_ */
