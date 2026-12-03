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

#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>

namespace mir
{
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
    CursorController(
        std::shared_ptr<Scene> const& input_targets,
        std::shared_ptr<graphics::Cursor> const& cursor,
        std::shared_ptr<graphics::CursorImage> const& default_cursor_image,
        std::shared_ptr<CursorObserver> const& downstream_observer);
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
    struct Visibility
    {
        void update_usable(bool new_value)
        {
            if (!new_value || !usable)
                hidden = false;
            usable = new_value;
        }

        void update_hidden(bool new_value)
        {
            hidden = new_value;
        }

        bool visible() const
        {
            return usable && !hidden;
        }

        bool usable{};
        bool hidden{};
    };

    enum class VisibilityChange
    {
        pointer_usable,
        pointer_unusable,
        hide,
        show
    };

    // A cursor image change together with the generation it was assigned when applied.
    // Used to drop stale notifications: see notify_image_if_current().
    struct ImageUpdate
    {
        std::shared_ptr<graphics::CursorImage> image;
        uint64_t generation;
    };

    std::shared_ptr<Scene> const input_targets;
    std::shared_ptr<graphics::Cursor> const cursor;
    std::shared_ptr<graphics::CursorImage> default_cursor_image;
    std::shared_ptr<CursorObserver> const cursor_observer;
    std::weak_ptr<scene::Observer> observer;    // Not mutated after construction

    std::mutex cursor_state_guard;
    geometry::Point cursor_location;
    std::shared_ptr<graphics::CursorImage> current_cursor;
    uint64_t image_generation{};
    std::optional<std::shared_ptr<graphics::CursorImage>> pending_image_notification;
    bool notifying_image{false};
    Visibility visibility;
    std::weak_ptr<scene::Surface> drag_icon;

    // Serializes visibility changes so that cursor_observer sees them in order. Must not be taken
    // when updating the cursor image: graphics::Cursor::show() may call update_cursor_image().
    std::mutex visibility_change_guard;

    void update_visibility(VisibilityChange change);
    void apply_to_cursor(bool visible, std::shared_ptr<graphics::CursorImage> image);
    auto update_cursor_image_locked(std::unique_lock<std::mutex>&) -> std::optional<ImageUpdate>;
    auto set_cursor_image_locked(
        std::unique_lock<std::mutex>&,
        std::shared_ptr<graphics::CursorImage> const& image)
        -> std::optional<ImageUpdate>;
    void notify_image_if_current(ImageUpdate const& update);
};

}
}

#endif // MIR_INPUT_CURSOR_CONTROLLER_H_
