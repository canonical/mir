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

#include <mir/default_server_configuration.h>

#include "key_repeat_dispatcher.h"
#include "keyboard_resync_dispatcher.h"
#include "event_filter_chain_dispatcher.h"
#include "touchspot_controller.h"
#include "null_input_manager.h"
#include "null_input_dispatcher.h"
#include "null_input_targeter.h"
#include "builtin_cursor_images.h"
#include "default_input_device_hub.h"
#include "default_input_manager.h"
#include "surface_input_dispatcher.h"
#include "basic_seat.h"
#include "seat_observer_multiplexer.h"
#include "idle_poking_dispatcher.h"
#include "cursor_hiding_dispatcher.h"

#include <mir/input/touch_visualizer.h>
#include <mir/input/input_probe.h>
#include <mir/input/platform.h>
#include <mir/input/xkb_mapper_registrar.h>
#include <mir/input/vt_filter.h>
#include <mir/input/device.h>
#include <mir/input/input_event_transformer.h>
#include <mir/input/cursor_observer_multiplexer.h>
#include <mir/input/cursor_controller.h>
#include <mir/scene/surface.h>
#include <mir/shell/focus_controller.h>
#include <mir/options/configuration.h>
#include <mir/options/option.h>
#include <mir/dispatch/multiplexing_dispatchable.h>
#include <mir/compositor/scene.h>
#include <mir/emergency_cleanup.h>
#include <mir/executor.h>
#include <mir/main_loop.h>
#include <mir/abnormal_exit.h>
#include <mir/glib_main_loop.h>
#include <mir/log.h>
#include <mir/shared_library.h>
#include <mir/dispatch/action_queue.h>
#include <mir/console_services.h>

#include <mir_toolkit/cursors.h>

namespace mi = mir::input;
namespace mr = mir::report;
namespace ms = mir::scene;
namespace mg = mir::graphics;
namespace msh = mir::shell;
namespace md = mir::dispatch;

namespace
{
// The main loop is the multiplexer's default executor, so it must outlive the multiplexer
class MainLoopCursorObserverMultiplexer : public mi::CursorObserverMultiplexer
{
public:
    explicit MainLoopCursorObserverMultiplexer(std::shared_ptr<mir::MainLoop> const& main_loop) :
        CursorObserverMultiplexer{*main_loop},
        main_loop{main_loop}
    {
    }

private:
    std::shared_ptr<mir::MainLoop> const main_loop;
};
}

std::shared_ptr<mi::CompositeEventFilter>
mir::DefaultServerConfiguration::the_composite_event_filter()
{
    return composite_event_filter(
        [this]()
        {
            return the_event_filter_chain_dispatcher();
        });
}

std::shared_ptr<mi::EventFilterChainDispatcher>
mir::DefaultServerConfiguration::the_event_filter_chain_dispatcher()
{
    return event_filter_chain_dispatcher(
        [this]() -> std::shared_ptr<mi::EventFilterChainDispatcher>
        {
            auto const make_default_filter_list =
                [this]() -> std::vector<std::weak_ptr<mi::EventFilter>>
                {
                    auto const options = the_options();
                    if (!options->get<bool>(options::vt_switching_option_name))
                    {
                        return {};
                    }

                    try
                    {
                        default_filter = std::make_shared<mi::VTFilter>(
                            the_console_services()->create_vt_switcher());
                    }
                    catch (std::exception const& err)
                    {
                        mir::log(
                            mir::logging::Severity::informational,
                            "VT switch key handler",
                            "No VT switching support available: %s",
                            err.what());
                        return {};
                    }
                    return {default_filter};
                };
            return std::make_shared<mi::EventFilterChainDispatcher>(
                make_default_filter_list(),
                the_surface_input_dispatcher());
        });
}

std::shared_ptr<mi::InputEventTransformer> mir::DefaultServerConfiguration::the_input_event_transformer()
{
    return input_event_transformer(
        [this]
        {
            return std::make_shared<input::InputEventTransformer>(the_seat(), the_clock());
        });
}

std::shared_ptr<msh::InputTargeter>
mir::DefaultServerConfiguration::the_input_targeter()
{
    return input_targeter(
        [this]() -> std::shared_ptr<msh::InputTargeter>
        {
            auto const options = the_options();
            if (!options->get<bool>(options::enable_input_opt))
                return std::make_shared<mi::NullInputTargeter>();
            else
                return the_surface_input_dispatcher();
        });
}

std::shared_ptr<mir::ObserverRegistrar<mi::KeyboardObserver>>
mir::DefaultServerConfiguration::the_keyboard_observer_registrar()
{
    return the_surface_input_dispatcher();
}

std::shared_ptr<mi::SurfaceInputDispatcher>
mir::DefaultServerConfiguration::the_surface_input_dispatcher()
{
    return surface_input_dispatcher(
        [this]()
        {
            struct DispatcherWithCursorObservation
            {
                std::shared_ptr<mi::SurfaceInputDispatcher> const dispatcher;
                // The multiplexer is only weakly cached, so we keep the one we registered with alive
                std::shared_ptr<mi::CursorObserverMultiplexer> const cursor_observer_multiplexer;
            };

            auto const holder = std::make_shared<DispatcherWithCursorObservation>(
                std::make_shared<mi::SurfaceInputDispatcher>(the_input_scene()),
                the_cursor_observer_multiplexer());
            // Synchronous, so that pointer leave/enter is ordered with respect to dispatched pointer events
            holder->cursor_observer_multiplexer->register_early_observer(holder->dispatcher, immediate_executor);
            return std::shared_ptr<mi::SurfaceInputDispatcher>{holder, holder->dispatcher.get()};
        });
}

std::shared_ptr<mir::frontend::PointerInputDispatcher>
mir::DefaultServerConfiguration::the_pointer_input_dispatcher()
{
    return pointer_input_dispatcher([this]{ return the_surface_input_dispatcher(); });
}

std::shared_ptr<mi::InputDispatcher>
mir::DefaultServerConfiguration::the_input_dispatcher()
{
    return input_dispatcher(
        [this]()
        {
            std::chrono::milliseconds const key_repeat_timeout{500};
            std::chrono::milliseconds const key_repeat_delay{50};

            auto const options = the_options();
            // lp:1675357: Disable generation of key repeat events on nested servers
            auto enable_repeat = options->get<bool>(options::enable_key_repeat_opt);

            auto const keyboard_resync_dispatcher =
                std::make_shared<mi::KeyboardResyncDispatcher>(the_cursor_hiding_dispatcher());

            return std::make_shared<mi::KeyRepeatDispatcher>(
                keyboard_resync_dispatcher, the_main_loop(),
                enable_repeat, key_repeat_timeout, key_repeat_delay, false);
        });
}

auto mir::DefaultServerConfiguration::the_cursor_hiding_dispatcher() -> std::shared_ptr<mi::CursorHidingDispatcher>
{
    return cursor_hiding_dispatcher(
        [this]()
        {
            auto const idle_poking_dispatcher = std::make_shared<mi::IdlePokingDispatcher>(
                the_event_filter_chain_dispatcher(),
                the_idle_hub());

            // The focus controller (the shell) depends on the input dispatcher, so look it up on first use
            auto pointer_constrained =
                [this, focus_controller = std::weak_ptr<msh::FocusController>{}]() mutable
                {
                    auto locked = focus_controller.lock();
                    if (!locked)
                    {
                        focus_controller = locked = the_focus_controller();
                    }
                    auto const surface = locked->focused_surface();
                    return surface && surface->confine_pointer_state() != mir_pointer_unconfined;
                };

            auto const cursor_controller = the_cursor_controller();
            auto const dispatcher = std::make_shared<mi::CursorHidingDispatcher>(
                idle_poking_dispatcher,
                [cursor_controller] { cursor_controller->hide(); },
                [cursor_controller] { cursor_controller->show(); },
                std::move(pointer_constrained),
                the_clock(),
                *the_main_loop());
            the_keyboard_observer_registrar()->register_interest(dispatcher, immediate_executor);
            return dispatcher;
        });
}

std::shared_ptr<mi::CursorHidingPolicy> mir::DefaultServerConfiguration::the_cursor_hiding_policy()
{
    return the_cursor_hiding_dispatcher();
}

std::shared_ptr<mi::CursorController> mir::DefaultServerConfiguration::the_cursor_controller()
{
    return cursor_controller(
        [this]()
        {
            return std::make_shared<mi::CursorController>(
                the_input_scene(),
                the_cursor(),
                the_default_cursor_image(),
                the_cursor_observer_multiplexer(),
                linearising_executor);
        });
}

std::shared_ptr<mi::CursorObserverMultiplexer>
mir::DefaultServerConfiguration::the_cursor_observer_multiplexer()
{
    return cursor_observer_multiplexer(
        [this]() -> std::shared_ptr<mi::CursorObserverMultiplexer>
        {
            return wrap_cursor_observer_multiplexer(std::make_shared<MainLoopCursorObserverMultiplexer>(the_main_loop()));
        });
}

std::shared_ptr<mi::CursorObserverMultiplexer>
mir::DefaultServerConfiguration::wrap_cursor_observer_multiplexer(
    std::shared_ptr<mi::CursorObserverMultiplexer> const& wrapped)
{
    return wrapped;
}

std::shared_ptr<mi::TouchVisualizer>
mir::DefaultServerConfiguration::the_touch_visualizer()
{
    return touch_visualizer(
        [this]() -> std::shared_ptr<mi::TouchVisualizer>
        {
            auto visualizer = std::make_shared<mi::TouchspotController>(the_buffer_allocator(),
                the_input_scene());

            // The visualizer is disabled by default and can be enabled statically via
            // the MIR_SERVER_ENABLE_TOUCHSPOTS option. In the USC/unity8/autopilot case
            // it will be toggled at runtime via com.canonical.Unity.Screen DBus interface
            if (the_options()->is_set(options::touchspots_opt))
            {
                visualizer->enable();
            }

            return visualizer;
        });
}

std::shared_ptr<mg::CursorImage>
mir::DefaultServerConfiguration::the_default_cursor_image()
{
    return default_cursor_image(
        [this]()
        {
            return the_cursor_images()->image(mir_default_cursor_name, mi::default_cursor_size);
        });
}

std::shared_ptr<mi::CursorImages>
mir::DefaultServerConfiguration::the_cursor_images()
{
    return cursor_images(
        []() -> std::shared_ptr<mi::CursorImages>
        {
            return std::make_shared<mi::BuiltinCursorImages>();
        });
}

std::shared_ptr<mi::InputManager>
mir::DefaultServerConfiguration::the_input_manager()
{
    if (input_manager)
        return input_manager;

    return input_manager = [this]() -> std::shared_ptr<mi::InputManager>
    {
        auto const options = the_options();
        bool input_opt = options->get<bool>(options::enable_input_opt);

        if (!input_opt)
        {
            return std::make_shared<mi::NullInputManager>();
        }
        else
        {
            auto const emergency_cleanup = the_emergency_cleanup();
            auto const device_registry = the_input_device_registry();
            auto const input_report = the_input_report();

            auto platform = probe_input_platforms(
                *options,
                emergency_cleanup,
                device_registry,
                the_console_services(),
                input_report,
                the_platform_libaries(),
                *the_shared_library_prober_report());

            return std::make_shared<mi::DefaultInputManager>(the_input_reading_multiplexer(), std::move(platform));
        }
    }();
}

std::shared_ptr<mir::dispatch::MultiplexingDispatchable>
mir::DefaultServerConfiguration::the_input_reading_multiplexer()
{
    return input_reading_multiplexer(
        []() -> std::shared_ptr<mir::dispatch::MultiplexingDispatchable>
        {
            return std::make_shared<mir::dispatch::MultiplexingDispatchable>();
        }
    );
}

std::shared_ptr<mi::Seat> mir::DefaultServerConfiguration::the_seat()
{
    return seat(
        [this]()
        {
            return std::make_shared<mi::BasicSeat>(
                    the_input_dispatcher(),
                    the_touch_visualizer(),
                    the_cursor_controller(),
                    the_display_configuration_observer_registrar(),
                    the_key_mapper(),
                    the_clock(),
                    the_seat_observer());
        });
}

std::shared_ptr<mi::InputDeviceRegistry> mir::DefaultServerConfiguration::the_input_device_registry()
{
    return the_default_input_device_hub();
}

std::shared_ptr<mi::InputDeviceHub> mir::DefaultServerConfiguration::the_input_device_hub()
{
    return input_device_hub(
        [this]()
        {
            return std::make_shared<mi::ExternalInputDeviceHub>(the_default_input_device_hub(),
               the_main_loop());
        });
}

std::shared_ptr<mi::DefaultInputDeviceHub> mir::DefaultServerConfiguration::the_default_input_device_hub()
{
   return default_input_device_hub(
       [this]()
       {
           auto input_dispatcher = the_input_dispatcher();
           auto key_repeater = std::dynamic_pointer_cast<mi::KeyRepeatDispatcher>(input_dispatcher);
           auto hub = std::make_shared<mi::DefaultInputDeviceHub>(
               the_input_event_transformer(),
               the_input_reading_multiplexer(),
               the_clock(),
               the_key_mapper(),
               the_server_status_listener(),
               the_led_observer_registrar());

           // lp:1675357: KeyRepeatDispatcher must be informed about removed input devices, otherwise
           // pressed keys get repeated indefinitely
           if (key_repeater)
               key_repeater->set_input_device_hub(hub);
           hub->add_observer(the_cursor_hiding_dispatcher());
           return hub;
       });
}

std::shared_ptr<mi::KeyMapper> mir::DefaultServerConfiguration::the_key_mapper()
{
    return xkb_mapper_registrar(
       [default_executor=the_main_loop()]()
       {
           return std::make_shared<mi::receiver::XKBMapperRegistrar>(*default_executor);
       });
}

std::shared_ptr<mi::LedObserverRegistrar> mir::DefaultServerConfiguration::the_led_observer_registrar()
{
    return xkb_mapper_registrar(
        [default_executor=the_main_loop()]()
        {
            return std::make_shared<mi::receiver::XKBMapperRegistrar>(*default_executor);
        });
}

std::shared_ptr<mi::SeatObserver> mir::DefaultServerConfiguration::the_seat_observer()
{
    return seat_observer_multiplexer(
        [default_executor = the_main_loop()]()
        {
            return std::make_shared<mi::SeatObserverMultiplexer>(default_executor);
        });
}

std::shared_ptr<mir::ObserverRegistrar<mi::SeatObserver>>
mir::DefaultServerConfiguration::the_seat_observer_registrar()
{
    return seat_observer_multiplexer(
        [default_executor = the_main_loop()]()
        {
            return std::make_shared<mi::SeatObserverMultiplexer>(default_executor);
        });
}
