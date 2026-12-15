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

#ifndef MIR_COMPOSITOR_SCENE_ELEMENT_H_
#define MIR_COMPOSITOR_SCENE_ELEMENT_H_

#include <mir/compositor/compositor_id.h>

#include <memory>
#include <optional>

namespace mir
{
namespace graphics
{
class Renderable;
}
namespace compositor
{
class Decoration;
class SceneElement
{
public:
    enum class SceneElementState
    {
        Latest,                ///< The element contains the latest available buffer.
        NewerBufferAvailable,  ///< Another buffer was available when the element was generated.
    };

    virtual ~SceneElement() = default;

    virtual std::shared_ptr<graphics::Renderable> renderable() const = 0;
    /// Buffer availability at the time this element was generated.
    virtual auto state() const -> SceneElementState = 0;
    virtual void rendered() = 0;
    virtual void occluded() = 0;

    /// The generation in which this element was last composited for its
    /// compositor, or nullopt if the element does not opt in or cannot prove
    /// it is unchanged.
    virtual auto last_composited_in() const -> std::optional<CompositionGeneration>
    {
        return std::nullopt;
    }
    virtual void composited_in(CompositionGeneration) {}

protected:
    SceneElement() = default;
    SceneElement(SceneElement const&) = delete;
    SceneElement& operator=(SceneElement const&) = delete;
};

}
}

#endif // MIR_COMPOSITOR_SCENE_ELEMENT_H_
