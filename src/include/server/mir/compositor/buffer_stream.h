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
         * Return the buffer without marking this Submission as claimed/consumed.
         * Returns nullptr if unavailable without claiming.
         */
        virtual auto peek_buffer() const -> std::shared_ptr<graphics::Buffer> { return nullptr; }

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
    };
};

}
}

#endif /* MIR_COMPOSITOR_BUFFER_STREAM_H_ */
