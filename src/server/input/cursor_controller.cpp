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

#include <mir/executor.h>
#include <mir/input/scene.h>
#include <mir/input/surface.h>
#include <mir/graphics/cursor.h>
#include <mir/graphics/cursor_image.h>
#include <mir/scene/observer.h>
#include <mir/scene/null_surface_observer.h>
#include <mir/scene/surface.h>

#include <exception>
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
    std::shared_ptr<CursorObserver> const& downstream_observer,
    Executor& cursor_executor) :
        input_targets(input_targets),
        cursor(cursor),
        cursor_observer{downstream_observer},
        cursor_executor{cursor_executor},
        state{std::make_shared<Synchronised<State>>(
            State{.default_image = default_cursor_image, .image = default_cursor_image})}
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

// Returns whether the image changed
auto mi::CursorController::update_image(State& state) -> bool
{
    auto const surface = input_targets->input_surface_at(state.location);
    auto const image = surface ? surface->cursor_image() : state.default_image;

    if (image == state.image)
        return false;

    state.image = image;
    cursor_observer->image_set_to(image && !is_empty(image) ? image : nullptr);
    return true;
}

void mi::CursorController::update_cursor_image()
{
    auto const image_changed = update_image(*state->lock());

    if (image_changed)
        schedule_cursor_update();
}

void mi::CursorController::cursor_moved_to(float abs_x, float abs_y)
{
    auto const new_location = geom::Point{geom::X{abs_x}, geom::Y{abs_y}};

    bool image_changed{false};
    std::shared_ptr<ms::Surface> di;
    {
        auto const locked = state->lock();
        locked->location = new_location;
        image_changed = update_image(*locked);
        di = locked->drag_icon.lock();
    }

    if (image_changed)
        schedule_cursor_update();

    cursor->move_to(new_location);
    if (di)
    {
        di->move_to(new_location);
    }
    cursor_observer->cursor_moved_to(abs_x, abs_y);
}

void mir::input::CursorController::pointer_usable()
{
    change_visibility([](State& state)
        {
            if (!state.usable)
                state.hidden = false;
            state.usable = true;
        });
}

void mir::input::CursorController::pointer_unusable()
{
    change_visibility([](State& state) { state.usable = false; });
}

void mir::input::CursorController::hide()
{
    change_visibility([](State& state) { state.hidden = true; });
}

void mir::input::CursorController::show()
{
    change_visibility([](State& state) { state.hidden = false; });
}

void mi::CursorController::change_visibility(std::function<void(State&)> const& change)
{
    {
        auto const locked = state->lock();
        auto const was_visible = locked->visible();
        change(*locked);

        if (locked->visible() == was_visible)
            return;

        // Notified while locked, so observers see visibility changes in the order they are made
        if (locked->visible())
            cursor_observer->pointer_usable();
        else
            cursor_observer->pointer_unusable();
    }

    schedule_cursor_update();
}

// Each queued update applies the latest state, so a stale update cannot undo a newer one
void mi::CursorController::schedule_cursor_update()
{
    cursor_executor.spawn([weak_state = std::weak_ptr{state}, cursor = cursor]
        {
            auto const shared_state = weak_state.lock();
            if (!shared_state)
                return;

            State const current = *shared_state->lock();

            if (current.visible() && current.image && !is_empty(current.image))
                cursor->show(current.image);
            else
                cursor->hide();

            if (auto const drag_icon = current.drag_icon.lock())
            {
                if (current.visible())
                    drag_icon->show();
                else
                    drag_icon->hide();
            }
        });
}

void mir::input::CursorController::image_set_to(std::shared_ptr<mg::CursorImage> new_image)
{
    bool image_changed{false};
    {
        auto const locked = state->lock();
        locked->default_image = new_image;
        image_changed = update_image(*locked);
    }

    if (image_changed)
        schedule_cursor_update();
}

void mir::input::CursorController::set_drag_icon(std::weak_ptr<scene::Surface> icon)
{
    std::shared_ptr<ms::Surface> di;
    geom::Point location;
    {
        auto const locked = state->lock();
        locked->drag_icon = std::move(icon);
        di = locked->drag_icon.lock();
        location = locked->location;
    }

    if (di)
    {
        di->move_to(location);
    }
}
