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

#ifndef MIR_SCENE_SURFACE_SCENE_ELEMENT_H
#define MIR_SCENE_SURFACE_SCENE_ELEMENT_H

#include <mir/compositor/compositor_id.h>
#include <mir/compositor/scene.h>
#include <mir/compositor/scene_element.h>
#include <mir/graphics/renderable.h>
#include <mir/scene/surface.h>

#include "rendering_tracker.h"

#include <cstdint>
#include <memory>
#include <optional>

namespace mir
{
namespace graphics
{
class Renderable;
}
namespace scene
{
class RenderingTracker;

class SurfaceSceneElement : public compositor::SceneElement
{
public:
    SurfaceSceneElement(
        std::string,
        std::shared_ptr<graphics::Renderable> const& renderable,
        std::shared_ptr<RenderingTracker> const& tracker,
        compositor::CompositorID id,
        SceneElementState state)
        : renderable_{renderable},
          tracker{tracker},
          cid{id},
          state_{state}
    {
    }

    SurfaceSceneElement(
        std::shared_ptr<graphics::Renderable> const& renderable,
        std::shared_ptr<RenderingTracker> const& tracker,
        compositor::CompositorID id,
        SceneElementState state,
        std::uint64_t order_epoch)
        : renderable_{renderable},
          tracker{tracker},
          cid{id},
          state_{state},
          order_epoch_{order_epoch}
    {
    }

    auto state() const -> SceneElementState override
    {
        return state_;
    }

    std::shared_ptr<graphics::Renderable> renderable() const override
    {
        return renderable_;
    }

    void rendered() override
    {
        tracker->rendered_in(cid);
    }

    void occluded() override
    {
        tracker->occluded_in(cid);
    }

    auto last_composited_in() const
        -> std::optional<compositor::CompositionGeneration> override
    {
        if (auto const identity = composition_identity())
        {
            return tracker->last_composited_in(
                cid, renderable_->id(), identity->key, identity->buffer);
        }
        return std::nullopt;
    }

    void composited_in(compositor::CompositionGeneration generation) override
    {
        if (auto const identity = composition_identity())
        {
            tracker->composited_in(
                cid, renderable_->id(), generation, identity->key, identity->buffer);
        }
    }

private:
    struct CompositionIdentity
    {
        CompositionKey key;
        std::shared_ptr<graphics::Buffer> buffer;
    };

    auto composition_identity() const -> std::optional<CompositionIdentity>
    {
        if (!order_epoch_ || state_ != SceneElementState::Latest)
            return std::nullopt;

        auto const* provider =
            dynamic_cast<CompositionMetadataProvider const*>(renderable_.get());
        if (!provider)
            return std::nullopt;

        auto const version = provider->composition_version();
        auto const metadata = provider->submission_metadata();
        if (!version || !metadata || !metadata->identity || !metadata->buffer)
            return std::nullopt;

        return CompositionIdentity{
            CompositionKey{metadata->identity, *version, *order_epoch_},
            metadata->buffer};
    }

    std::shared_ptr<graphics::Renderable> const renderable_;
    std::shared_ptr<RenderingTracker> const tracker;
    compositor::CompositorID const cid;
    SceneElementState const state_;
    std::optional<std::uint64_t> const order_epoch_;
};

inline void append_surface_scene_elements(
    compositor::SceneElementSequence& elements,
    std::shared_ptr<Surface> const& surface,
    std::shared_ptr<RenderingTracker> const& tracker,
    compositor::CompositorID id,
    std::uint64_t order_epoch)
{
    auto [renderables, surface_state] = surface->generate_renderables(id);
    auto const state = surface_state == Surface::RenderableState::Latest ?
        compositor::SceneElement::SceneElementState::Latest :
        compositor::SceneElement::SceneElementState::NewerBufferAvailable;

    for (auto& renderable : renderables)
    {
        elements.emplace_back(
            std::make_shared<SurfaceSceneElement>(
                renderable,
                tracker,
                id,
                state,
                order_epoch));
    }
}

}
}

#endif /* MIR_SCENE_SURFACE_SCENE_ELEMENT_H */
