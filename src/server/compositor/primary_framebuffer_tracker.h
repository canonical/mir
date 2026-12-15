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

#ifndef MIR_COMPOSITOR_PRIMARY_FRAMEBUFFER_TRACKER_H_
#define MIR_COMPOSITOR_PRIMARY_FRAMEBUFFER_TRACKER_H_

#include <mir/geometry/rectangle.h>
#include <mir/graphics/renderable.h>
#include <mir_toolkit/common.h>

#include <glm/glm.hpp>

#include <memory>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace mir::compositor
{

/**
 * Tracks whether the primary (composited) framebuffer inputs have changed
 * between frames by comparing the composited renderables.
 */
class PrimaryFramebufferTracker
{
    struct RenderableState
    {
        geometry::Rectangle screen_position{};
        geometry::RectangleD src_bounds{};
        std::optional<geometry::Rectangle> clip_area;
        float alpha{0.0f};
        glm::mat4 transformation{1.0f};
        MirOrientation orientation{mir_orientation_normal};
        MirMirrorMode mirror_mode{mir_mirror_mode_none};
        bool shaped{false};

        auto operator==(RenderableState const&) const -> bool = default;
    };

    struct RenderableSnapshot
    {
        std::weak_ptr<graphics::Buffer> buffer;
        RenderableState state;
    };

public:
    class Frame
    {
    private:
        friend class PrimaryFramebufferTracker;
        explicit Frame(std::vector<RenderableSnapshot> composited)
            : composited{std::move(composited)}
        {
        }

        std::vector<RenderableSnapshot> composited;
    };

    /**
     * Capture the primary framebuffer inputs for later comparison.
     */
    static auto capture(
        std::span<std::shared_ptr<graphics::Renderable> const> composited) -> Frame;

    auto is_unchanged(Frame const& frame) const -> bool;
    void record(Frame frame);
    void reset() { tracked.reset(); }

private:
    static auto snapshot(graphics::Renderable const& renderable) -> RenderableSnapshot;

    std::optional<Frame> tracked;
};

}

#endif /* MIR_COMPOSITOR_PRIMARY_FRAMEBUFFER_TRACKER_H_ */
