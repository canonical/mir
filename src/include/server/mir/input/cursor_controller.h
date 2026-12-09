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

#ifndef MIR_INPUT_CURSOR_CONTROLLER_H_
#define MIR_INPUT_CURSOR_CONTROLLER_H_

#include <mir/input/cursor_observer.h>
#include <mir/frontend/drag_icon_controller.h>
#include <mir/geometry/point.h>
#include <mir/synchronised.h>

#include <functional>
#include <memory>

namespace mir
{
class Executor;

namespace graphics
{
class Cursor;
class CursorImage;
}
namespace scene
{
class Observer;
}

namespace input
{
class Scene;

class CursorController : public CursorObserver, public frontend::DragIconController
{
public:
    /// \param cursor_executor  Serializes updates to \p cursor. These are not made inline because
    ///                         graphics::Cursor::show() and hide() may call back into the controller.
    CursorController(
        std::shared_ptr<Scene> const& input_targets,
        std::shared_ptr<graphics::Cursor> const& cursor,
        std::shared_ptr<graphics::CursorImage> const& default_cursor_image,
        std::shared_ptr<CursorObserver> const& downstream_observer,
        Executor& cursor_executor);
    virtual ~CursorController();

    void cursor_moved_to(float abs_x, float abs_y) override;

    // Trigger an update of the cursor image without cursor motion, e.g.
    // in response to scene changes.
    void update_cursor_image();

    void pointer_usable() override;

    void pointer_unusable() override;

    // Hides (or stops hiding) the cursor independently of whether a pointing device is attached.
    // The cursor is visible only while it is usable and not hidden. Attaching the first pointing
    // device clears the hidden state.
    void set_hidden(bool hide);

    void image_set_to(std::shared_ptr<graphics::CursorImage> new_image) override;

    void set_drag_icon(std::weak_ptr<scene::Surface> icon) override;

private:
    struct State
    {
        auto visible() const -> bool { return usable && !hidden; }

        geometry::Point location{};
        std::shared_ptr<graphics::CursorImage> default_image;
        std::shared_ptr<graphics::CursorImage> image;
        std::weak_ptr<scene::Surface> drag_icon{};
        bool usable{false};
        bool hidden{false};
    };

    std::shared_ptr<Scene> const input_targets;
    std::shared_ptr<graphics::Cursor> const cursor;
    std::shared_ptr<CursorObserver> const cursor_observer;
    Executor& cursor_executor;
    std::weak_ptr<scene::Observer> observer;    // Not mutated after construction
    // Shared with queued cursor updates, which do nothing once the controller is destroyed
    std::shared_ptr<Synchronised<State>> const state;

    void change_visibility(std::function<void(State&)> const& change);
    auto update_image(State& state) -> bool;
    void schedule_cursor_update();
};

}
}

#endif // MIR_INPUT_CURSOR_CONTROLLER_H_
