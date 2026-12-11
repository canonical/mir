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

#ifndef MIR_COMPOSITOR_SUBMISSION_IDENTITY_H_
#define MIR_COMPOSITOR_SUBMISSION_IDENTITY_H_

#include <memory>

namespace mir::compositor
{
class SubmissionIdentity
{
public:
    virtual ~SubmissionIdentity() = default;

    /**
     * Implemented by renderables to forward the identity of the submission they display.
     * The returned identity is the same object the submission reports from
     * BufferStream::Submission::submission_identity(), so all consumers of a submission share it.
     * A Renderable may return a non-null identity only if its buffer() always returns that submission's buffer.
     */
    virtual auto submission_identity() const -> std::shared_ptr<void const> = 0;

protected:
    SubmissionIdentity() = default;
    SubmissionIdentity(SubmissionIdentity const&) = delete;
    SubmissionIdentity& operator=(SubmissionIdentity const&) = delete;
};
}

#endif /* MIR_COMPOSITOR_SUBMISSION_IDENTITY_H_ */
