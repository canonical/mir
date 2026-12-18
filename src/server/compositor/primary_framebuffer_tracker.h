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

#ifndef MIR_COMPOSITOR_PRIMARY_FRAMEBUFFER_TRACKER_H_
#define MIR_COMPOSITOR_PRIMARY_FRAMEBUFFER_TRACKER_H_

#include <mir/geometry/rectangle.h>
#include <mir/graphics/renderable.h>
#include <mir_toolkit/common.h>

#include <glm/glm.hpp>

#include <memory>
#include <optional>
#include <vector>

namespace mir::compositor
{

class PrimaryFramebufferTracker
{
public:
    /**
     * Capture the primary framebuffer inputs for later comparison.
     */
    static auto capture(graphics::RenderableList const& renderables) -> PrimaryFramebufferTracker;

    /**
     * True only when both captures have the same ordered inputs, each backed by
     * the same live submission and equal drawing values.
     */
    auto matches(PrimaryFramebufferTracker const& other) const -> bool;

private:
    struct RenderableState
    {
        geometry::Rectangle screen_position;
        geometry::RectangleD src_bounds;
        std::optional<geometry::Rectangle> clip_area;
        float alpha;
        glm::mat4 transformation;
        MirOrientation orientation;
        MirMirrorMode mirror_mode;
        bool shaped;

        auto operator==(RenderableState const&) const -> bool = default;
    };

    struct Entry
    {
        std::weak_ptr<void const> submission;
        RenderableState state;
    };

    explicit PrimaryFramebufferTracker(std::vector<Entry> entries);

    std::vector<Entry> entries;
};

}

#endif /* MIR_COMPOSITOR_PRIMARY_FRAMEBUFFER_TRACKER_H_ */
