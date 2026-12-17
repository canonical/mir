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

#include "add_virtual_device.h"

#include <miral/internal_client.h>
#include <miral/minimal_window_manager.h>
#include <miral/test_server.h>
#include <miral/wayland_extensions.h>
#include <miral/window_info.h>
#include <miral/window_manager_tools.h>
#include <miral/window_specification.h>

#include <mir/input/event_builder.h>
#include <mir/input/cursor_observer_multiplexer.h>
#include <mir/input/input_device_hub.h>
#include <mir/input/input_device_registry.h>
#include <mir/input/input_sink.h>
#include <mir/server.h>
#include <mir/test/signal.h>

#include <wayland-client.h>

#include <linux/input-event-codes.h>
#include <poll.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <condition_variable>
#include <cstdlib>
#include <string_view>
#include <mutex>
#include <thread>
#include <vector>

#include <gmock/gmock.h>

using namespace testing;
using namespace std::chrono_literals;
using namespace mir::geometry;

namespace mir::wayland
{
extern struct wl_interface const xdg_wm_base_interface_data;
extern struct wl_interface const xdg_surface_interface_data;
extern struct wl_interface const xdg_toplevel_interface_data;
}

namespace
{
wl_message const virtual_pointer_requests[] = {
    {"motion", "uff", nullptr},
    {"motion_absolute", "uuuuu", nullptr},
    {"button", "uuu", nullptr},
    {"axis", "uuf", nullptr},
    {"frame", "", nullptr},
    {"axis_source", "u", nullptr},
    {"axis_stop", "uu", nullptr},
    {"axis_discrete", "uufi", nullptr},
    {"destroy", "", nullptr}};

wl_interface const virtual_pointer_interface{
    "zwlr_virtual_pointer_v1", 2, 9, virtual_pointer_requests, 0, nullptr};

wl_interface const* const virtual_pointer_manager_create_types[] = {
    &wl_seat_interface, &virtual_pointer_interface};
wl_interface const* const virtual_pointer_manager_create_with_output_types[] = {
    &wl_seat_interface, &wl_output_interface, &virtual_pointer_interface};

wl_message const virtual_pointer_manager_requests[] = {
    {"create_virtual_pointer", "?on", virtual_pointer_manager_create_types},
    {"destroy", "", nullptr},
    {"create_virtual_pointer_with_output", "2?oon", virtual_pointer_manager_create_with_output_types}};

wl_interface const virtual_pointer_manager_interface{
    "zwlr_virtual_pointer_manager_v1", 2, 3, virtual_pointer_manager_requests, 0, nullptr};

/// The stub display used by the headless test server.
Rectangle const output{{0, 0}, {1600, 1600}};

/// A restored window small enough that it cannot cover `pointer_outside_restored`.
Rectangle const restored_geometry{{100, 100}, {100, 100}};

/// Well away from `restored_geometry`, but inside the (fullscreen) output.
PointF const pointer_outside_restored{1200, 1200};

/// Inside `restored_geometry`, and so covered by the window in both states.
PointF const pointer_inside_restored{150, 150};

auto const event_timeout = 5s;

/// Request opcodes, from the xdg-shell protocol definition.
enum : uint32_t
{
    xdg_wm_base_get_xdg_surface = 2,
    xdg_surface_get_toplevel = 1,
    xdg_surface_ack_configure = 4,
    xdg_toplevel_set_fullscreen = 11,
    xdg_toplevel_unset_fullscreen = 12,
};

// Helper to avoid the need for C-style casts when adding a listener
auto wl_proxy_add_listener(struct wl_proxy *proxy, auto* impl, void *data)
{
    return wl_proxy_add_listener(
        proxy,
        reinterpret_cast<void(**)(void)>(const_cast<std::remove_const_t<std::remove_pointer_t<decltype(impl)>>*>(impl)),
        data);
}

enum class PointerEvent
{
    enter,
    leave
};

auto operator<<(std::ostream& out, PointerEvent event) -> std::ostream&
{
    return out << (event == PointerEvent::enter ? "enter" : "leave");
}

/// The latest wl_pointer enter/leave event the client saw
class PointerEventCache
{
public:
    void record(PointerEvent e)
    {
        event = e;
    }

    auto last_event() const
    {
        return event.load();
    }

    /// Ignore everything recorded so far, so a test can assert on one transition in isolation.
    void reset()
    {
        event = std::nullopt;
    }

private:

    std::atomic<std::optional<PointerEvent>> event;
};

/// A single xdg_toplevel with a wl_pointer, driven from the test thread by posting tasks onto
/// the client's own thread: all Wayland calls (requests and dispatch) happen there, so there
/// is no need to make libwayland calls from two threads.
struct PointerClient
{
    PointerEventCache event_cache;
    mir::test::Signal ready;
    std::atomic<uint32_t> button_serial{};
    std::atomic<int> button_presses{};
    std::atomic<bool> drag_cancelled{};
    std::atomic<bool> drag_dropped{};
    std::atomic<bool> drag_entered{};
    std::atomic<bool> drag_performed{};
    std::atomic<bool> virtual_pointer_available{};

    operator std::function<void(wl_display*)>()
    {
        return [this](wl_display* display) { run_client(display); };
    }

    void set_fullscreen()
    {
        run_on_client_thread([this] { wl_proxy_marshal(toplevel, xdg_toplevel_set_fullscreen, nullptr); });
    }

    void unset_fullscreen()
    {
        run_on_client_thread([this] { wl_proxy_marshal(toplevel, xdg_toplevel_unset_fullscreen); });
    }

    void roundtrip()
    {
        run_on_client_thread([] {});
    }

    void create_virtual_pointer()
    {
        run_on_client_thread([this]
            {
                virtual_pointer = wl_proxy_marshal_constructor(
                    reinterpret_cast<wl_proxy*>(virtual_pointer_manager),
                    0,
                    &virtual_pointer_interface,
                    nullptr);
            });
    }

    void virtual_pointer_motion_absolute()
    {
        run_on_client_thread([this]
            {
                wl_proxy_marshal(virtual_pointer, 1, 0u, 150u, 150u, 1600u, 1600u);
                wl_proxy_marshal(virtual_pointer, 4);
            });
    }

    void virtual_pointer_button_press()
    {
        run_on_client_thread([this]
            {
                wl_proxy_marshal(
                    virtual_pointer, 2, 0u, static_cast<uint32_t>(BTN_LEFT), WL_POINTER_BUTTON_STATE_PRESSED);
                wl_proxy_marshal(virtual_pointer, 4);
            });
    }

    void start_drag()
    {
        run_on_client_thread([this]
            {
                auto* source = wl_data_device_manager_create_data_source(data_device_manager);
                wl_data_source_add_listener(source, &data_source_listener, this);
                wl_data_source_offer(source, "text/plain");
                wl_data_source_set_actions(source, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
                wl_data_device_start_drag(data_device, source, surface, nullptr, button_serial.load());
            });
    }

    void stop()
    {
        {
            std::lock_guard lock{mutex};
            running = false;
        }
        cv.notify_one();
    }

private:

    void run_client(wl_display* display)
    {
        this->display = display;

        auto* const registry = wl_display_get_registry(display);
        wl_registry_add_listener(registry, &registry_listener, this);
        wl_display_roundtrip(display);

        if (!compositor || !shm || !seat || !wm_base || !data_device_manager)
        {
            ADD_FAILURE() << "required Wayland globals are missing";
            ready.raise();
            return;
        }

        pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(pointer, &pointer_listener, this);
        data_device = wl_data_device_manager_get_data_device(data_device_manager, seat);
        wl_data_device_add_listener(data_device, &data_device_listener, this);

        surface = wl_compositor_create_surface(compositor);

        xdg_surface = wl_proxy_marshal_constructor(
            wm_base, xdg_wm_base_get_xdg_surface, &mir::wayland::xdg_surface_interface_data, nullptr, surface);
        wl_proxy_add_listener(xdg_surface, &xdg_surface_listener, this);

        toplevel = wl_proxy_marshal_constructor(
            xdg_surface, xdg_surface_get_toplevel, &mir::wayland::xdg_toplevel_interface_data);
        wl_proxy_add_listener(toplevel, &xdg_toplevel_listener, this);

        create_pool();

        wl_surface_commit(surface);
        wl_display_roundtrip(display);

        // Mir only creates the scene surface (and so the window) once content is attached.
        attach_buffer();
        wl_display_roundtrip(display);

        ready.raise();
        dispatch_until_stopped();
    }

    /// Runs `task` on the client thread, returning once it (and the resulting round-trip)
    /// has completed.
    void run_on_client_thread(std::function<void()>&& task)
    {
        auto const done = std::make_shared<mir::test::Signal>();
        {
            std::lock_guard lock{mutex};
            tasks.push_back(
                [this, done, task = std::move(task)]
                {
                    task();
                    wl_display_roundtrip(display);

                    wl_display_flush(display);

                    pollfd fd{wl_display_get_fd(display), POLLIN, 0};
                    if (poll(&fd, 1, 10) > 0)
                        wl_display_dispatch(display);
                    else
                        wl_display_dispatch_pending(display);
                    done->raise();
                });
        }
        cv.notify_one();
        EXPECT_TRUE(done->wait_for(event_timeout));
    }

    void dispatch_until_stopped()
    {
        while (true)
        {
            std::vector<std::function<void()>> pending;
            {
                std::unique_lock lock{mutex};
                cv.wait_for(lock, 10ms, [this]() { return !tasks.empty() || !running; });
                if (!running)
                    return;
                pending.swap(tasks);
            }

            for (auto const& task : pending)
                task();
        }
    }

    void create_pool()
    {
        auto const size = mir::geometry::area(output.size).as_value() * 4;
        auto const fd = memfd_create("mir-test-buffer", MFD_CLOEXEC);
        EXPECT_THAT(fd, Ge(0));
        EXPECT_THAT(ftruncate(fd, size), Eq(0));
        pool = wl_shm_create_pool(shm, fd, size);
        close(fd);
    }

    /// The input region follows the committed buffer, so every configure needs a matching commit.
    void attach_buffer()
    {
        auto const stride = width * 4;
        auto* const buffer = wl_shm_pool_create_buffer(pool, 0, width, height, stride, WL_SHM_FORMAT_ARGB8888);
        wl_buffer_add_listener(buffer, &buffer_listener, this);
        wl_surface_attach(surface, buffer, 0, 0);
        wl_surface_damage(surface, 0, 0, width, height);
        wl_surface_commit(surface);
    }

    static void new_global(void* data, wl_registry* registry, uint32_t id, char const* interface, uint32_t version)
    {
        auto* const self = static_cast<PointerClient*>(data);

        if (std::string_view(interface) == wl_compositor_interface.name)
            self->compositor = static_cast<wl_compositor*>(wl_registry_bind(registry, id, &wl_compositor_interface, 1));
        else if (std::string_view(interface) == wl_shm_interface.name)
            self->shm = static_cast<wl_shm*>(wl_registry_bind(registry, id, &wl_shm_interface, 1));
        else if (std::string_view(interface) == wl_seat_interface.name)
            self->seat =
                static_cast<wl_seat*>(wl_registry_bind(registry, id, &wl_seat_interface, std::min(version, 5u)));
        else if (std::string_view(interface) == wl_data_device_manager_interface.name)
            self->data_device_manager = static_cast<wl_data_device_manager*>(
                wl_registry_bind(registry, id, &wl_data_device_manager_interface, std::min(version, 3u)));
        else if (std::string_view(interface) == virtual_pointer_manager_interface.name)
        {
            self->virtual_pointer_manager = static_cast<wl_proxy*>(
                wl_registry_bind(registry, id, &virtual_pointer_manager_interface, std::min(version, 2u)));
            self->virtual_pointer_available = true;
        }
        else if (std::string_view(interface) == mir::wayland::xdg_wm_base_interface_data.name)
            self->wm_base =
                static_cast<wl_proxy*>(wl_registry_bind(registry, id, &mir::wayland::xdg_wm_base_interface_data, 1));
    }

    static void global_remove(void*, wl_registry*, uint32_t) {}

    static void handle_buffer_release(void*, wl_buffer* buffer)
    {
        wl_buffer_destroy(buffer);
    }

    static void handle_xdg_surface_configure(void* data, wl_proxy* xdg_surface, uint32_t serial)
    {
        auto* const self = static_cast<PointerClient*>(data);
        wl_proxy_marshal(xdg_surface, xdg_surface_ack_configure, serial);
        if (self->surface)
            self->attach_buffer();
    }

    static void handle_toplevel_configure(void* data, wl_proxy*, int32_t width, int32_t height, wl_array*)
    {
        auto* const self = static_cast<PointerClient*>(data);
        if (width > 0 && height > 0)
        {
            self->width = width;
            self->height = height;
        }
    }

    static void handle_toplevel_close(void*, wl_proxy*) {}

    static void handle_enter(void* data, wl_pointer*, uint32_t, wl_surface*, wl_fixed_t /*x*/, wl_fixed_t /*y*/)
    {
        static_cast<PointerClient*>(data)->event_cache.record(PointerEvent::enter);
    }

    static void handle_move(void* /*data*/, wl_pointer*, uint32_t, wl_fixed_t /*x*/, wl_fixed_t /*y*/)
    {
    }

    static void handle_leave(void* data, wl_pointer*, uint32_t, wl_surface*)
    {
        static_cast<PointerClient*>(data)->event_cache.record(PointerEvent::leave);
    }

    static void handle_button(void* data, wl_pointer*, uint32_t serial, uint32_t, uint32_t, uint32_t state)
    {
        auto* const self = static_cast<PointerClient*>(data);
        if (state == WL_POINTER_BUTTON_STATE_PRESSED)
        {
            self->button_serial = serial;
            ++self->button_presses;
        }
    }

    static void handle_cancelled(void* data, wl_data_source*)
    {
        static_cast<PointerClient*>(data)->drag_cancelled = true;
    }

    static void handle_drop_performed(void* data, wl_data_source*)
    {
        static_cast<PointerClient*>(data)->drag_performed = true;
    }

    static void handle_drag_enter(
        void* data, wl_data_device*, uint32_t serial, wl_surface*, wl_fixed_t, wl_fixed_t, wl_data_offer* offer)
    {
        if (offer)
        {
            wl_data_offer_accept(offer, serial, "text/plain");
            wl_data_offer_set_actions(
                offer, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
        }
        static_cast<PointerClient*>(data)->drag_entered = true;
    }

    static void handle_drop(void* data, wl_data_device*)
    {
        static_cast<PointerClient*>(data)->drag_dropped = true;
    }

    static wl_registry_listener constexpr registry_listener{&new_global, &global_remove};

    static wl_buffer_listener constexpr buffer_listener{&handle_buffer_release};

    static inline struct
    {
        void (*configure)(void *data, wl_proxy *xdg_surface, uint32_t serial);
    } constexpr xdg_surface_listener{ .configure = &handle_xdg_surface_configure};

    static inline struct
    {
        void (*configure)(void *data, wl_proxy *xdg_toplevel, int32_t width, int32_t height, wl_array *states);
        void (*close)(void *data, wl_proxy *xdg_toplevel);
    } constexpr xdg_toplevel_listener{ .configure = &handle_toplevel_configure, .close = &handle_toplevel_close };

    /// Only the events up to wl_pointer version 5 can arrive, as that is the version bound above.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
    static inline wl_pointer_listener const pointer_listener{
        .enter = &handle_enter,
        .leave = &handle_leave,
        .motion = &handle_move,
        .button = &handle_button,
        .axis = [](void*, wl_pointer*, uint32_t, uint32_t, wl_fixed_t) {},
        .frame = [](void*, wl_pointer*) {},
        .axis_source = [](void*, wl_pointer*, uint32_t) {},
        .axis_stop = [](void*, wl_pointer*, uint32_t, uint32_t) {},
        .axis_discrete = [](void*, wl_pointer*, uint32_t, int32_t) {},
        .axis_value120 = [](void*, wl_pointer*, uint32_t, int32_t) {},
        .axis_relative_direction = [](void*, wl_pointer*, uint32_t, uint32_t) {}};
#pragma GCC diagnostic pop

    static inline wl_data_source_listener const data_source_listener{
        .target = [](void*, wl_data_source*, char const*) {},
        .send = [](void*, wl_data_source*, char const*, int32_t fd) { close(fd); },
        .cancelled = &handle_cancelled,
        .dnd_drop_performed = &handle_drop_performed,
        .dnd_finished = [](void*, wl_data_source*) {},
        .action = [](void*, wl_data_source*, uint32_t) {}};

    static inline wl_data_device_listener const data_device_listener{
        .data_offer = [](void*, wl_data_device*, wl_data_offer* offer)
            {
                static wl_data_offer_listener const listener{
                    .offer = [](void*, wl_data_offer*, char const*) {},
                    .source_actions = [](void*, wl_data_offer*, uint32_t) {},
                    .action = [](void*, wl_data_offer*, uint32_t) {}};
                wl_data_offer_add_listener(offer, &listener, nullptr);
            },
        .enter = &handle_drag_enter,
        .leave = [](void*, wl_data_device*) {},
        .motion = [](void*, wl_data_device*, uint32_t, wl_fixed_t, wl_fixed_t) {},
        .drop = &handle_drop,
        .selection = [](void*, wl_data_device*, wl_data_offer*) {}};

    wl_display* display{nullptr};
    wl_compositor* compositor{nullptr};
    wl_shm* shm{nullptr};
    wl_shm_pool* pool{nullptr};
    wl_seat* seat{nullptr};
    wl_pointer* pointer{nullptr};
    wl_data_device_manager* data_device_manager{nullptr};
    wl_data_device* data_device{nullptr};
    wl_proxy* virtual_pointer_manager{nullptr};
    wl_proxy* virtual_pointer{nullptr};
    wl_surface* surface{nullptr};
    wl_proxy* wm_base{nullptr};
    wl_proxy* xdg_surface{nullptr};
    wl_proxy* toplevel{nullptr};
    int width{restored_geometry.size.width.as_int()};
    int height{restored_geometry.size.height.as_int()};

    std::mutex mutex;
    std::condition_variable cv;
    std::vector<std::function<void()>> tasks;
    bool running{true};
};

wl_registry_listener constexpr PointerClient::registry_listener;

/// Lets the test wait for the client's window, which appears asynchronously on the server thread.
struct WindowRecord
{
    void record(miral::Window const& window)
    {
        std::lock_guard lock{mutex};
        window_ = window;
        cv.notify_all();
    }

    auto wait_for_window() -> std::optional<miral::Window>
    {
        std::unique_lock lock{mutex};
        if (!cv.wait_for(lock, event_timeout, [this] { return !!window_; }))
            return std::nullopt;
        return window_;
    }

private:
    std::mutex mutex;
    std::condition_variable cv;
    miral::Window window_;
};

struct RecordingPolicy : miral::MinimalWindowManager
{
    RecordingPolicy(miral::WindowManagerTools const& tools, std::shared_ptr<WindowRecord> record) :
        MinimalWindowManager{tools}, record{std::move(record)}
    {
    }

    void advise_new_window(miral::WindowInfo const& window_info) override
    {
        MinimalWindowManager::advise_new_window(window_info);
        record->record(window_info.window());
    }

    std::shared_ptr<WindowRecord> const record;
};
}

/// Fullscreening (or restoring) a window changes what is under the pointer without the pointer
/// moving: the client must be told, or it is left believing the pointer is somewhere it isn't.
struct PointerFullscreen : miral::TestServer
{
    PointerFullscreen()
    {
        start_server_in_setup = false;

        add_server_init(
            [this](mir::Server& server)
            {
                server.add_init_callback(
                    [&server, this]
                    {
                        input_device_registry = server.the_input_device_registry();
                        input_device_hub = server.the_input_device_hub();
                        cursor_observers = server.the_cursor_observer_multiplexer();
                    });
            });

        add_server_init(launcher);
    }

    auto build_window_manager_policy(miral::WindowManagerTools const& tools)
        -> std::unique_ptr<miral::WindowManagementPolicy> override
    {
        return std::make_unique<RecordingPolicy>(tools, record);
    }

    void TearDown() override
    {
        pointer_client.stop();
        miral::TestServer::TearDown();
    }

    /// Starts the server, launches the client, waits for its window and places it at
    /// `restored_geometry`.
    void start_server_and_client(bool add_pointer_device = true)
    {
        start_server();

        launcher.launch(pointer_client, [](auto){});
        ASSERT_TRUE(pointer_client.ready.wait_for(event_timeout));

        window = record->wait_for_window();
        ASSERT_TRUE(window);

        invoke_tools(
            [this](miral::WindowManagerTools& tools)
            {
                miral::WindowSpecification spec;
                spec.top_left() = restored_geometry.top_left;
                spec.size() = restored_geometry.size;
                tools.modify_window(tools.info_for(*window), spec);
            });

        if (add_pointer_device)
        {
            pointer_device = miral::test::add_test_device(
                input_device_registry.lock(), input_device_hub.lock(), mir::input::DeviceCapability::pointer);
        }
    }

    void move_pointer_to(PointF position, MirPointerButtons buttons = 0)
    {
        pointer_device->if_started_then(
            [position, buttons](auto* sink, auto* builder)
            {
                sink->handle_input(builder->pointer_event(
                    std::nullopt,
                    mir_pointer_action_motion,
                    buttons,
                    position,
                    DisplacementF{0, 0},
                    mir_pointer_axis_source_none,
                    {},
                    {}));
            });

        pointer_client.roundtrip();
    }

    void pointer_button(bool pressed)
    {
        pointer_device->if_started_then(
            [pressed](auto* sink, auto* builder)
            {
                sink->handle_input(builder->pointer_event(
                    std::nullopt, pressed ? mir_pointer_action_button_down : mir_pointer_action_button_up,
                    pressed ? mir_pointer_button_primary : 0,
                    pointer_inside_restored, DisplacementF{0, 0}, mir_pointer_axis_source_none, {}, {}));
            });
        pointer_client.roundtrip();
    }

    template<typename Predicate>
    bool wait_for_client(Predicate predicate)
    {
        auto const deadline = std::chrono::steady_clock::now() + event_timeout;
        do
        {
            pointer_client.roundtrip();
            if (predicate())
                return true;
            std::this_thread::sleep_for(10ms);
        } while (std::chrono::steady_clock::now() < deadline);
        return false;
    }

    PointerClient pointer_client;

protected:
    std::shared_ptr<WindowRecord> const record{std::make_shared<WindowRecord>()};
    miral::InternalClientLauncher launcher;
    std::optional<miral::Window> window;
    std::shared_ptr<mir::input::VirtualInputDevice> pointer_device;
    std::weak_ptr<mir::input::InputDeviceRegistry> input_device_registry;
    std::weak_ptr<mir::input::InputDeviceHub> input_device_hub;
    std::weak_ptr<mir::input::CursorObserverMultiplexer> cursor_observers;
};

struct InputDisabledPointerFullscreen : PointerFullscreen
{
    InputDisabledPointerFullscreen()
    {
        setenv("MIR_SERVER_ENABLE_INPUT", "0", 1);
        wayland_extensions.enable(miral::WaylandExtensions::zwlr_virtual_pointer_manager_v1);
        add_server_init(wayland_extensions);
    }

    void TearDown() override
    {
        PointerFullscreen::TearDown();
        unsetenv("MIR_SERVER_ENABLE_INPUT");
    }
    miral::WaylandExtensions wayland_extensions;
};

TEST_F(InputDisabledPointerFullscreen, virtual_pointer_press_establishes_drag_grab)
{
    start_server_and_client(false);
    ASSERT_TRUE(pointer_client.virtual_pointer_available.load());
    pointer_client.create_virtual_pointer();
    pointer_client.virtual_pointer_motion_absolute();
    pointer_client.virtual_pointer_button_press();
    ASSERT_TRUE(wait_for_client([this] { return pointer_client.button_presses == 1; }));

    pointer_client.start_drag();
    pointer_client.virtual_pointer_motion_absolute();
    ASSERT_TRUE(wait_for_client([this] { return pointer_client.drag_entered.load(); }));
    EXPECT_EQ(pointer_client.drag_cancelled.load(), false);
}

TEST_F(PointerFullscreen, cursor_enters_surface_when_fullscreen_grows_under_the_pointer)
{
    start_server_and_client();
    move_pointer_to(pointer_outside_restored);
    EXPECT_THAT(pointer_client.event_cache.last_event(), Ne(PointerEvent::enter));

    pointer_client.set_fullscreen();

    EXPECT_THAT(pointer_client.event_cache.last_event(), Eq(PointerEvent::enter));
}

TEST_F(PointerFullscreen, cursor_leaves_surface_when_restore_moves_it_away_from_the_pointer)
{
    start_server_and_client();

    move_pointer_to(pointer_outside_restored);
    pointer_client.set_fullscreen();
    ASSERT_THAT(pointer_client.event_cache.last_event(), Eq(PointerEvent::enter));

    pointer_client.event_cache.reset();
    pointer_client.unset_fullscreen();

    EXPECT_THAT(pointer_client.event_cache.last_event(), Eq(PointerEvent::leave));
}

TEST_F(PointerFullscreen, cursor_stays_in_surface_when_fullscreening_under_the_pointer)
{
    start_server_and_client();

    move_pointer_to(pointer_inside_restored);

    ASSERT_THAT(pointer_client.event_cache.last_event(), Eq(PointerEvent::enter));

    pointer_client.set_fullscreen();

    // The surface is under the pointer both before and after, so the client must not be told it left.
    EXPECT_THAT(pointer_client.event_cache.last_event(), Eq(PointerEvent::enter));
}

TEST_F(PointerFullscreen, cursor_stays_in_surface_when_restoring_under_the_pointer)
{
    start_server_and_client();

    move_pointer_to(pointer_inside_restored);
    pointer_client.set_fullscreen();
    ASSERT_THAT(pointer_client.event_cache.last_event(), Eq(PointerEvent::enter));

    pointer_client.unset_fullscreen();

    EXPECT_THAT(pointer_client.event_cache.last_event(), Eq(PointerEvent::enter));
}

TEST_F(PointerFullscreen, pointer_becoming_unusable_cancels_drag_and_next_press_is_delivered)
{
    start_server_and_client();
    move_pointer_to(pointer_inside_restored);
    pointer_button(true);
    ASSERT_TRUE(wait_for_client([this] { return pointer_client.button_presses == 1; }));
    pointer_client.start_drag();
    input_device_registry.lock()->remove_device(pointer_device);
    auto const observers = cursor_observers.lock();
    ASSERT_TRUE(observers);
    // BasicWindowManager keeps a virtual pointer attached, so simulate the last-pointer notification.
    observers->pointer_unusable();
    ASSERT_TRUE(wait_for_client([this] { return pointer_client.drag_cancelled.load(); }));
    EXPECT_FALSE(pointer_client.drag_dropped);
    pointer_client.roundtrip();

    pointer_device = miral::test::add_test_device(
        input_device_registry.lock(), input_device_hub.lock(), mir::input::DeviceCapability::pointer);
    pointer_client.event_cache.reset();
    observers->pointer_usable();
    ASSERT_TRUE(wait_for_client([this] { return pointer_client.event_cache.last_event() == PointerEvent::enter; }));
    EXPECT_EQ(pointer_client.button_presses, 1);
    move_pointer_to(pointer_inside_restored);
    pointer_button(true);
    EXPECT_TRUE(wait_for_client([this] { return pointer_client.button_presses == 2; }));
}

TEST_F(PointerFullscreen, releasing_pointer_drops_drag_and_next_press_is_delivered)
{
    start_server_and_client();
    move_pointer_to(pointer_inside_restored);
    pointer_button(true);
    ASSERT_TRUE(wait_for_client([this] { return pointer_client.button_presses == 1; }));
    pointer_client.start_drag();
    move_pointer_to(pointer_inside_restored, mir_pointer_button_primary);
    ASSERT_TRUE(wait_for_client([this] { return pointer_client.drag_entered.load(); }));
    pointer_client.roundtrip();
    pointer_button(false);
    ASSERT_TRUE(wait_for_client([this] { return pointer_client.drag_dropped.load(); }));
    ASSERT_TRUE(wait_for_client([this] { return pointer_client.drag_performed.load(); }));
    EXPECT_FALSE(pointer_client.drag_cancelled);
    pointer_client.roundtrip();
    pointer_button(true);
    EXPECT_TRUE(wait_for_client([this] { return pointer_client.button_presses == 2; }));
}
