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

#include <mir/input/cursor_controller.h>

#include <mir/input/scene.h>
#include <mir/input/surface.h>
#include <mir/graphics/cursor.h>
#include <mir/graphics/cursor_image.h>
#include <mir/scene/observer.h>
#include <mir/scene/null_surface_observer.h>
#include <mir/scene/surface.h>

#include <exception>
#include <experimental/scope>
#include <mutex>
#include <map>

namespace mi = mir::input;
namespace mg = mir::graphics;
namespace ms = mir::scene;
namespace geom = mir::geometry;

namespace
{

struct UpdateCursorOnSurfaceChanges : ms::NullSurfaceObserver
{
    UpdateCursorOnSurfaceChanges(mi::CursorController* cursor_controller)
        : cursor_controller(cursor_controller)
    {
    }

    void attrib_changed(ms::Surface const*, MirWindowAttrib, int) override
    {
        // Attribute changing alone won't trigger a cursor update
    }
    void content_resized_to(ms::Surface const*, geom::Size const&) override
    {
        cursor_controller->update_cursor_image();
    }
    void moved_to(ms::Surface const*, geom::Point const&) override
    {
        cursor_controller->update_cursor_image();
    }
    void hidden_set_to(ms::Surface const*, bool) override
    {
        cursor_controller->update_cursor_image();
    }
    void frame_posted(ms::Surface const*, geom::Rectangle const&) override
    {
        // The first frame posted will trigger a cursor update, since it
        // changes the visibility status of the surface, and can thus affect
        // the cursor.
        if (!first_frame_posted)
        {
            first_frame_posted = true;
            cursor_controller->update_cursor_image();
        }
    }
    void alpha_set_to(ms::Surface const*, float) override
    {
        cursor_controller->update_cursor_image();
    }
    void transformation_set_to(ms::Surface const*, glm::mat4 const&) override
    {
        cursor_controller->update_cursor_image();
    }
    void reception_mode_set_to(ms::Surface const*, mi::InputReceptionMode) override
    {
        cursor_controller->update_cursor_image();
    }
    void cursor_image_set_to(ms::Surface const*, std::weak_ptr<mir::graphics::CursorImage> const&) override
    {
        cursor_controller->update_cursor_image();
    }
    void cursor_image_removed(ms::Surface const*) override
    {
        cursor_controller->update_cursor_image();
    }
    void orientation_set_to(ms::Surface const*, MirOrientation) override
    {
        // No need to update cursor for orientation property change alone.
    }
    void client_surface_close_requested(ms::Surface const*) override
    {
        // No need to update cursor for client close requests
    }

    mi::CursorController* const cursor_controller;
    bool first_frame_posted = false;
};

struct UpdateCursorOnSceneChanges : ms::Observer
{
    UpdateCursorOnSceneChanges(mi::CursorController* cursor_controller)
        : cursor_controller(cursor_controller)
    {
    }

    void add_surface_observer(ms::Surface* surface)
    {
        auto const observer = std::make_shared<UpdateCursorOnSurfaceChanges>(cursor_controller);
        surface->register_interest(observer);

        {
            std::unique_lock lg(surface_observers_guard);
            surface_observers[surface] = observer;
        }
    }

    void surface_added(std::shared_ptr<ms::Surface> const& surface) override
    {
        add_surface_observer(surface.get());
        cursor_controller->update_cursor_image();
    }

    void surface_removed(std::shared_ptr<ms::Surface> const& surface) override
    {
        {
            std::unique_lock lg(surface_observers_guard);
            auto it = surface_observers.find(surface.get());
            if (it != surface_observers.end())
            {
                surface->unregister_interest(*it->second);
                surface_observers.erase(it);
            }
        }
        cursor_controller->update_cursor_image();
    }

    void surfaces_reordered(ms::SurfaceSet const&) override
    {
        cursor_controller->update_cursor_image();
    }

    void scene_changed() override
    {
        cursor_controller->update_cursor_image();
    }

    void surface_exists(std::shared_ptr<ms::Surface> const& surface) override
    {
        add_surface_observer(surface.get());
        cursor_controller->update_cursor_image();
    }

    void end_observation() override
    {
        std::unique_lock lg(surface_observers_guard);
        for (auto &kv : surface_observers)
        {
                if (auto surface = kv.first)
                {
                    surface->unregister_interest(*kv.second);
                }
        }
        surface_observers.clear();
    }

private:
    mi::CursorController* const cursor_controller;

    std::mutex surface_observers_guard;
    std::map<ms::Surface*, std::shared_ptr<ms::SurfaceObserver>> surface_observers;
};

bool is_empty(std::shared_ptr<mg::CursorImage> const& image)
{
    auto const size = image->size();
    return size.width.as_int() == 0 || size.height.as_int() == 0;
}
}

mi::CursorController::CursorController(std::shared_ptr<mi::Scene> const& input_targets,
    std::shared_ptr<mg::Cursor> const& cursor,
    std::shared_ptr<mg::CursorImage> const& default_cursor_image,
    std::shared_ptr<CursorObserver> const& downstream_observer) :
        input_targets(input_targets),
        cursor(cursor),
        default_cursor_image(default_cursor_image),
        cursor_observer{downstream_observer},
        current_cursor(default_cursor_image)
{
    cursor->hide(); // Cursor should be hidden unless there's a pointing device
    // TODO: Add observer could return weak_ptr to eliminate this
    // pattern
    auto strong_observer = std::make_shared<UpdateCursorOnSceneChanges>(this);
    input_targets->add_observer(strong_observer);
    observer = strong_observer;
}

mi::CursorController::~CursorController()
{
    try
    {
        input_targets->remove_observer(observer);
    }
    catch (...)
    {
        std::terminate();
    }
}

auto mi::CursorController::set_cursor_image_locked(std::unique_lock<std::mutex>& lock,
    std::shared_ptr<mg::CursorImage> const& image)
    -> std::optional<ImageUpdate>
{
    if (current_cursor == image)
    {
        return std::nullopt;
    }

    current_cursor = image;
    auto const generation = ++image_generation;
    auto const visible = visibility.visible();

    lock.unlock();

    apply_to_cursor(visible, image);

    if (image && !is_empty(image))
        return ImageUpdate{image, generation};

    return ImageUpdate{std::shared_ptr<mg::CursorImage>{}, generation};
}

auto mi::CursorController::update_cursor_image_locked(std::unique_lock<std::mutex>& lock)
    -> std::optional<ImageUpdate>
{
    if (auto const surface = input_targets->input_surface_at(cursor_location))
    {
        return set_cursor_image_locked(lock, surface->cursor_image());
    }

    return set_cursor_image_locked(lock, default_cursor_image);
}

void mi::CursorController::notify_image_if_current(ImageUpdate const& update)
{
    std::unique_lock lock{cursor_state_guard};
    if (update.generation != image_generation)
        return;

    pending_image_notification = update.image;
    if (notifying_image)
        return;

    notifying_image = true;
    // Observers may re-enter the controller. Drain updates outside the lock, with only one
    // notifier at a time, so an older callback cannot finish after a newer callback.
    auto reset_notifier = std::experimental::scope_exit([this, &lock]
        {
            if (!lock.owns_lock())
                lock.lock();
            notifying_image = false;
        });
    while (pending_image_notification)
    {
        auto image = std::move(*pending_image_notification);
        pending_image_notification.reset();
        lock.unlock();
        cursor_observer->image_set_to(image);
        lock.lock();
    }
    notifying_image = false;
    reset_notifier.release();
}

void mi::CursorController::update_cursor_image()
{
    std::optional<ImageUpdate> update;
    {
        std::unique_lock lock{cursor_state_guard};
        update = update_cursor_image_locked(lock);
    }

    if (update)
        notify_image_if_current(*update);
}

void mi::CursorController::cursor_moved_to(float abs_x, float abs_y)
{
    auto const new_location = geom::Point{geom::X{abs_x}, geom::Y{abs_y}};

    std::shared_ptr<ms::Surface> di;
    std::optional<ImageUpdate> update;
    {
        std::unique_lock lock{cursor_state_guard};

        cursor_location = new_location;

        di = drag_icon.lock();
        update = update_cursor_image_locked(lock);
    }

    if (update)
        notify_image_if_current(*update);

    cursor->move_to(new_location);
    if (di)
    {
        di->move_to(new_location);
    }
    cursor_observer->cursor_moved_to(abs_x, abs_y);
}

void mir::input::CursorController::pointer_usable()
{
    update_visibility(VisibilityChange::pointer_usable);
}

void mir::input::CursorController::pointer_unusable()
{
    update_visibility(VisibilityChange::pointer_unusable);
}

void mir::input::CursorController::set_hidden(bool hide)
{
    update_visibility(hide ? VisibilityChange::hide : VisibilityChange::show);
}

void mir::input::CursorController::update_visibility(VisibilityChange change)
{
    std::lock_guard lock{visibility_change_guard};

    bool was_visible;
    bool is_visible;
    std::shared_ptr<mg::CursorImage> image;
    std::shared_ptr<ms::Surface> di;

    {
        std::lock_guard state_lock{cursor_state_guard};
        was_visible = visibility.visible();

        switch (change)
        {
        case VisibilityChange::pointer_usable:
            visibility.update_usable(true);
            break;
        case VisibilityChange::pointer_unusable:
            visibility.update_usable(false);
            break;
        case VisibilityChange::hide:
            visibility.update_hidden(true);
            break;
        case VisibilityChange::show:
            visibility.update_hidden(false);
            break;
        }

        is_visible = visibility.visible();
        image = current_cursor;
        di = drag_icon.lock();
    }

    if (is_visible)
    {
        if (!was_visible)
        {
            cursor_observer->pointer_usable();
            apply_to_cursor(true, image);
            if (di)
            {
                di->show();
            }
        }
    }
    else
    {
        apply_to_cursor(false, image);
        if (di)
        {
            di->hide();
        }
        if (was_visible)
        {
            cursor_observer->pointer_unusable();
        }
    }
}

// Called without holding cursor_state_guard, so the visibility or image may change while
// graphics::Cursor is being updated. Re-check afterwards and re-apply until it is consistent.
void mir::input::CursorController::apply_to_cursor(bool visible, std::shared_ptr<mg::CursorImage> image)
{
    for (;;)
    {
        if (visible && image && !is_empty(image))
            cursor->show(image);
        else
            cursor->hide();

        std::lock_guard lock{cursor_state_guard};
        if (visibility.visible() == visible && current_cursor == image)
            return;

        visible = visibility.visible();
        image = current_cursor;
    }
}

void mir::input::CursorController::image_set_to(std::shared_ptr<mg::CursorImage> new_image)
{
    std::optional<ImageUpdate> update;
    {
        std::unique_lock lock{cursor_state_guard};
        default_cursor_image = new_image;
        update = update_cursor_image_locked(lock);
    }

    if (update)
        notify_image_if_current(*update);
}

void mir::input::CursorController::set_drag_icon(std::weak_ptr<scene::Surface> icon)
{
    std::shared_ptr<ms::Surface> di;

    {
        std::lock_guard lock{cursor_state_guard};
        drag_icon = std::move(icon);

        di = drag_icon.lock();
    }

    if (di)
    {
        di->move_to(cursor_location);
    }
}
