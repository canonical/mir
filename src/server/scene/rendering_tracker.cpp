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

#include "rendering_tracker.h"
#include <mir/scene/surface.h>

#include <algorithm>
#include <iterator>
#include <stdexcept>
#include <boost/throw_exception.hpp>

namespace ms = mir::scene;
namespace mc = mir::compositor;
namespace mg = mir::graphics;

ms::RenderingTracker::RenderingTracker(
    std::weak_ptr<ms::Surface> const& weak_surface)
    : weak_surface{weak_surface}
{
}

void ms::RenderingTracker::rendered_in(mc::CompositorID cid)
{
    std::lock_guard lock{guard};

    ensure_is_active_compositor(cid);

    occlusions.erase(cid);

    configure_visibility(mir_window_visibility_exposed);
}

void ms::RenderingTracker::occluded_in(mc::CompositorID cid)
{
    std::lock_guard lock{guard};

    ensure_is_active_compositor(cid);

    occlusions.insert(cid);

    if (occluded_in_all_active_compositors())
        configure_visibility(mir_window_visibility_occluded);
}

void ms::RenderingTracker::active_compositors(std::set<mc::CompositorID> const& cids)
{
    std::lock_guard lock{guard};

    auto const previously_active = std::exchange(active_compositors_, cids);
    std::erase_if(compositions, [&](auto const& entry)
        {
            auto const cid = entry.first.first;
            return !cids.contains(cid) || !previously_active.contains(cid);
        });
    remove_occlusions_for_inactive_compositors();

    if (occluded_in_all_active_compositors())
        configure_visibility(mir_window_visibility_occluded);
}

void ms::RenderingTracker::composited_in(
    mc::CompositorID cid,
    mg::Renderable::ID stream,
    mc::CompositionGeneration generation,
    CompositionKey key,
    std::shared_ptr<mg::Buffer> const& buffer)
{
    std::lock_guard lock{guard};
    compositions[{cid, stream}] = CompositionRecord{
        generation,
        key.submission,
        key.surface_version,
        key.order_epoch,
        buffer};
}

auto ms::RenderingTracker::last_composited_in(
    mc::CompositorID cid,
    mg::Renderable::ID stream,
    CompositionKey key,
    std::shared_ptr<mg::Buffer> const& buffer) const -> std::optional<mc::CompositionGeneration>
{
    std::lock_guard lock{guard};

    auto const it = compositions.find({cid, stream});
    if (it == compositions.end())
        return std::nullopt;

    auto const& record = it->second;
    if (record.surface_version != key.surface_version ||
        record.order_epoch != key.order_epoch)
        return std::nullopt;

    auto const recorded_submission = record.submission.lock();
    if (!recorded_submission || !key.submission ||
        recorded_submission != key.submission ||
        recorded_submission.owner_before(key.submission) ||
        key.submission.owner_before(recorded_submission))
        return std::nullopt;

    auto const recorded_buffer = record.buffer.lock();
    if (!recorded_buffer || recorded_buffer != buffer ||
        recorded_buffer.owner_before(buffer) || buffer.owner_before(recorded_buffer))
        return std::nullopt;

    return record.generation;
}

bool ms::RenderingTracker::is_exposed_in(mc::CompositorID cid) const
{
    std::lock_guard lock{guard};

    ensure_is_active_compositor(cid);

    if (occlusions.size() == 0)
        return true;

    return occlusions.find(cid) == occlusions.end();
}

bool ms::RenderingTracker::occluded_in_all_active_compositors()
{
    return occlusions == active_compositors_;
}

void ms::RenderingTracker::configure_visibility(MirWindowVisibility visibility)
{
    if (auto const surface = weak_surface.lock())
        surface->configure(mir_window_attrib_visibility, visibility);
}

void ms::RenderingTracker::remove_occlusions_for_inactive_compositors()
{
    std::set<mc::CompositorID> new_occlusions;

    std::set_intersection(
        active_compositors_.begin(), active_compositors_.end(),
        occlusions.begin(), occlusions.end(),
        std::inserter(new_occlusions, new_occlusions.begin()));

    occlusions = std::move(new_occlusions);
}

void ms::RenderingTracker::ensure_is_active_compositor(compositor::CompositorID cid) const
{
    if (active_compositors_.find(cid) == active_compositors_.end())
        BOOST_THROW_EXCEPTION(std::logic_error("No active compositor with supplied id"));
}
