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

#ifndef MIR_SCENE_RENDERING_TRACKER_H_
#define MIR_SCENE_RENDERING_TRACKER_H_

#include <mir/compositor/compositor_id.h>
#include <mir/graphics/buffer.h>
#include <mir/graphics/renderable.h>

#include "compositor/submission_providers.h"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <mutex>
#include <utility>

#include <mir_toolkit/common.h>

namespace mir
{
namespace scene
{

class Surface;

/// Private interface implemented by renderables that carry the composition
/// version captured atomically with their surface snapshot and the metadata of
/// the submission they were generated from.
class CompositionMetadataProvider
{
public:
    virtual ~CompositionMetadataProvider() = default;
    virtual auto composition_version() const -> std::optional<std::uint64_t> = 0;
    virtual auto submission_metadata() const -> std::optional<compositor::SubmissionMetadata> = 0;
};

/// Private per-surface composition version side table.
///
/// Keeping the counter out of BasicSurface avoids changing the installed
/// Surface/BasicSurface ABI. Surfaces must register before any setter can run
/// and unregister before they are destroyed so pointer reuse cannot inherit an
/// old version.
auto composition_version_for(Surface const* surface) -> std::optional<std::uint64_t>;

/// State captured when a scene element was generated. A composition record
/// matches only when the submission identity, surface version, and order epoch
/// are unchanged.
struct CompositionKey
{
    std::shared_ptr<void const> submission;
    std::uint64_t surface_version;
    std::uint64_t order_epoch;

    auto operator==(CompositionKey const& other) const -> bool
    {
        return submission && other.submission &&
            submission == other.submission &&
            !submission.owner_before(other.submission) &&
            !other.submission.owner_before(submission) &&
            surface_version == other.surface_version &&
            order_epoch == other.order_epoch;
    }
};

class RenderingTracker
{
public:
    RenderingTracker(std::weak_ptr<Surface> const& weak_surface);

    void rendered_in(compositor::CompositorID cid);
    void occluded_in(compositor::CompositorID cid);
    void active_compositors(std::set<compositor::CompositorID> const& cids);
    bool is_exposed_in(compositor::CompositorID cid) const;

    void composited_in(
        compositor::CompositorID cid,
        graphics::Renderable::ID stream,
        compositor::CompositionGeneration generation,
        CompositionKey key,
        std::shared_ptr<graphics::Buffer> const& buffer);
    auto last_composited_in(
        compositor::CompositorID cid,
        graphics::Renderable::ID stream,
        CompositionKey key,
        std::shared_ptr<graphics::Buffer> const& buffer) const
        -> std::optional<compositor::CompositionGeneration>;

private:
    struct CompositionRecord
    {
        compositor::CompositionGeneration generation;
        std::weak_ptr<void const> submission;
        std::uint64_t surface_version;
        std::uint64_t order_epoch;
        std::weak_ptr<graphics::Buffer> buffer;
    };

    bool occluded_in_all_active_compositors();
    void configure_visibility(MirWindowVisibility visibility);
    void remove_occlusions_for_inactive_compositors();
    void ensure_is_active_compositor(compositor::CompositorID cid) const;

    std::weak_ptr<Surface> const weak_surface;
    std::set<compositor::CompositorID> occlusions;
    std::set<compositor::CompositorID> active_compositors_;
    std::map<std::pair<compositor::CompositorID, graphics::Renderable::ID>, CompositionRecord> compositions;
    std::mutex mutable guard;
};

}
}

#endif
