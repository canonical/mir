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

#include "range_damage_tracker.h"

#include <mir/compositor/non_claiming_buffer_provider.h>
#include <mir/graphics/buffer.h>

#include <algorithm>
#include <utility>

namespace mc = mir::compositor;
namespace mg = mir::graphics;

auto mc::RangeDamageTracker::snapshot(mg::Renderable const& renderable) -> RenderableSnapshot
{
    // Do not fall back to renderable.buffer(): that claims/consumes the buffer.
    // Renderables that cannot expose their buffer without claiming are treated
    // as having no provable buffer, which is_unchanged() reports as changed.
    auto const provider = dynamic_cast<mc::NonClaimingBufferProvider const*>(&renderable);
    auto const buffer = provider ? provider->peek_buffer() : nullptr;
    return RenderableSnapshot{
        .buffer_id = buffer ? std::optional{buffer->id()} : std::nullopt,
        .screen_position = renderable.screen_position(),
        .src_bounds = renderable.src_bounds(),
        .clip_area = renderable.clip_area(),
        .alpha = renderable.alpha(),
        .transformation = renderable.transformation(),
        .orientation = renderable.orientation(),
        .mirror_mode = renderable.mirror_mode(),
        .shaped = renderable.shaped(),
    };
}

auto mc::RangeDamageTracker::capture(
    std::span<std::shared_ptr<mg::Renderable> const> composited,
    OutputState const& output) -> Frame
{
    std::vector<RenderableSnapshot> snapshots;
    snapshots.reserve(composited.size());
    for (auto const& renderable : composited)
        snapshots.push_back(snapshot(*renderable));

    return Frame{
        std::move(snapshots),
        output};
}

auto mc::RangeDamageTracker::is_unchanged(Frame const& frame) const -> bool
{
    auto const same_snapshot = [](RenderableSnapshot const& recorded, RenderableSnapshot const& current)
    {
        // A missing/unprovable buffer never compares equal to another missing
        // buffer: std::nullopt == std::nullopt would otherwise report a change
        // from "no buffer" to "no buffer" as unchanged.
        if (!recorded.buffer_id.has_value() || !current.buffer_id.has_value())
            return false;
        return recorded == current;
    };

    return tracked.has_value() &&
        tracked->output == frame.output &&
        std::equal(
            tracked->composited.begin(), tracked->composited.end(),
            frame.composited.begin(), frame.composited.end(),
            same_snapshot);
}

void mc::RangeDamageTracker::record(Frame frame)
{
    tracked = std::move(frame);
}
