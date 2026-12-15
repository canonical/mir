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

#include "primary_framebuffer_tracker.h"
#include "non_claiming_buffer_provider.h"

#include <mir/graphics/buffer.h>

#include <algorithm>
#include <utility>

namespace mc = mir::compositor;
namespace mg = mir::graphics;

auto mc::PrimaryFramebufferTracker::snapshot(mg::Renderable const& renderable) -> RenderableSnapshot
{
    // Do not fall back to renderable.buffer(): that claims/consumes the buffer.
    // Renderables that cannot expose their buffer without claiming are treated
    // as having no provable buffer, which is_unchanged() reports as changed.
    auto const provider = dynamic_cast<mc::NonClaimingBufferProvider const*>(&renderable);
    auto const buffer = provider ? provider->peek_buffer() : nullptr;
    return RenderableSnapshot{
        .buffer = buffer,
        .state = {
            .screen_position = renderable.screen_position(),
            .src_bounds = renderable.src_bounds(),
            .clip_area = renderable.clip_area(),
            .alpha = renderable.alpha(),
            .transformation = renderable.transformation(),
            .orientation = renderable.orientation(),
            .mirror_mode = renderable.mirror_mode(),
            .shaped = renderable.shaped(),
        }};
}

auto mc::PrimaryFramebufferTracker::capture(
    std::span<std::shared_ptr<mg::Renderable> const> composited) -> Frame
{
    std::vector<RenderableSnapshot> snapshots;
    snapshots.reserve(composited.size());
    for (auto const& renderable : composited)
        snapshots.push_back(renderable ? snapshot(*renderable) : RenderableSnapshot{});

    return Frame{std::move(snapshots)};
}

auto mc::PrimaryFramebufferTracker::is_unchanged(Frame const& frame) const -> bool
{
    auto const same_snapshot = [](RenderableSnapshot const& recorded, RenderableSnapshot const& current)
    {
        if (recorded.buffer.expired() || current.buffer.expired())
            return false;
        auto const recorded_buffer = recorded.buffer.lock();
        auto const current_buffer = current.buffer.lock();
        // A live buffer's address cannot be reused, and owner equality rejects
        // a different buffer that happens to share the same address.
        return recorded_buffer && current_buffer &&
            recorded_buffer == current_buffer &&
            !recorded.buffer.owner_before(current.buffer) &&
            !current.buffer.owner_before(recorded.buffer) &&
            recorded.state == current.state;
    };

    return tracked.has_value() &&
        std::equal(
            tracked->composited.begin(), tracked->composited.end(),
            frame.composited.begin(), frame.composited.end(),
            same_snapshot);
}

void mc::PrimaryFramebufferTracker::record(Frame frame)
{
    tracked = std::move(frame);
}
