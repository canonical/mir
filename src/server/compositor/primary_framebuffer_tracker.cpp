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

#include "primary_framebuffer_tracker.h"
#include <mir/compositor/submission_identity.h>

#include <algorithm>
#include <utility>

namespace mc = mir::compositor;
namespace mg = mir::graphics;

namespace
{
auto submission_identity_of(mg::Renderable const& renderable) -> std::shared_ptr<void const>
{
    auto const identity = dynamic_cast<mc::SubmissionIdentity const*>(&renderable);
    return identity ? identity->submission_identity() : nullptr;
}
}

auto mc::PrimaryFramebufferTracker::capture(
    mg::RenderableList const& renderables,
    OutputState const& output) -> Frame
{
    std::vector<Entry> entries;
    entries.reserve(renderables.size());
    for (auto const& renderable : renderables)
    {
        entries.push_back(Entry{
            submission_identity_of(*renderable),
            RenderableState{
                renderable->screen_position(),
                renderable->src_bounds(),
                renderable->clip_area(),
                renderable->alpha(),
                renderable->transformation(),
                renderable->orientation(),
                renderable->mirror_mode(),
                renderable->shaped()}});
    }
    return Frame{std::move(entries), output};
}

auto mc::PrimaryFramebufferTracker::is_unchanged(Frame const& frame) const -> bool
{
    if (!tracked || tracked->output != frame.output)
    {
        return false;
    }

    return std::ranges::equal(
        tracked->entries,
        frame.entries,
        [](Entry const& recorded, Entry const& current)
        {
            // lock() fails once the submission and its buffer are gone; a live submission's address cannot be reused.
            auto const recorded_identity = recorded.submission.lock();
            auto const current_identity = current.submission.lock();
            return recorded_identity && recorded_identity == current_identity &&
                recorded.state == current.state;
        });
}

void mc::PrimaryFramebufferTracker::record(Frame frame)
{
    tracked = std::move(frame);
}
