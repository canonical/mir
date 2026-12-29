/*
 * Copyright © Canonical Ltd.
 *
 * This program is free software: you can redistribute it and/or modify it
 * under the terms of the GNU General Public License version 3,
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

#ifndef MIR_FRONTEND_WL_TOUCH_H
#define MIR_FRONTEND_WL_TOUCH_H

#include "wayland_wrapper.h"
#include <mir/wayland/weak.h>
#include <mir/geometry/point.h>

#include <unordered_map>
#include <functional>
#include <chrono>

struct MirTouchEvent;

namespace mir
{
class Executor;
namespace time
{
class Clock;
}
namespace wayland
{
class Client;
}

namespace frontend
{
class WlSurface;
class WlDataDevice;

class WlTouch : public wayland::Touch
{
public:
    WlTouch(wl_resource* new_resource, std::shared_ptr<time::Clock> const& clock);

    ~WlTouch();

    /// Convert the Mir event into Wayland events and send them to the client. root_surface is the one that received
    /// the Mir event, but the final Wayland event may be sent to a subsurface.
    void event(std::shared_ptr<MirTouchEvent const> const& event, WlSurface& root_surface);

    void start_dispatch_to_data_device(WlDataDevice* wl_data_device);
    void stop_dispatch_to_data_device();

private:
    struct TouchedSurface
    {
        wayland::Weak<WlSurface> surface;
        wayland::DestroyListenerId destroy_listener_id;
    };

    std::shared_ptr<time::Clock> const clock;

    /// Maps touch IDs to the surfaces the touch is on
    std::unordered_map<int32_t, TouchedSurface> touch_id_to_surface;
    bool needs_frame{false};
    wayland::Weak<WlDataDevice> wl_data_device;

    void down(
        uint32_t serial,
        std::chrono::milliseconds const& ms,
        int32_t touch_id,
        WlSurface& root_surface,
        geometry::PointF root_position);
    void motion(
        std::chrono::milliseconds const& ms,
        int32_t touch_id,
        geometry::PointF root_position);
    void up(uint32_t serial, std::chrono::milliseconds const& ms, int32_t touch_id);
    void maybe_frame();
};

}
}

#endif // MIR_FRONTEND_WL_TOUCH_H
