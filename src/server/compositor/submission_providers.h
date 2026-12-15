/*
 * Copyright © Canonical Ltd.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 2 or 3,
 * as published by the Free Software Foundation.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef MIR_COMPOSITOR_SUBMISSION_PROVIDERS_H_
#define MIR_COMPOSITOR_SUBMISSION_PROVIDERS_H_

#include <memory>
#include <optional>

namespace mir
{
namespace graphics
{
class Buffer;
}
namespace compositor
{

/// Identity and buffer of a submission, read without claiming the buffer.
struct SubmissionMetadata
{
    std::shared_ptr<void const> identity;
    std::shared_ptr<graphics::Buffer> buffer;
};

/// Private access to the identity and buffer held by a submission.
///
/// The identity is the arbiter's inner submission object, which is distinct
/// for each submitted buffer even when the same buffer object is resubmitted.
/// Unlike BufferStream::Submission::claim_buffer(), reading the buffer through
/// this interface must not mark the submission as consumed.
class SubmissionMetadataProvider
{
public:
    virtual ~SubmissionMetadataProvider() = default;
    virtual auto submission_metadata() const -> std::optional<SubmissionMetadata> = 0;
};

}
}

#endif /* MIR_COMPOSITOR_SUBMISSION_PROVIDERS_H_ */
