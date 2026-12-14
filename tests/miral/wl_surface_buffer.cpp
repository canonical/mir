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

#include <miral/test_server.h>

#include <miral/internal_client.h>
#include <miral/minimal_window_manager.h>
#include <miral/window_info.h>
#include <miral/window_manager_tools.h>

#include <mir/test/signal.h>

#include <wayland-client.h>

#include <sys/mman.h>
#include <unistd.h>

#include <condition_variable>
#include <chrono>
#include <optional>
#include <string_view>
#include <mutex>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

using namespace testing;

auto constexpr client_completion_timeout = std::chrono::seconds{6};

namespace mir::wayland
{
extern struct wl_interface const wl_compositor_interface_data;
extern struct wl_interface const wl_surface_interface_data;
extern struct wl_interface const wl_shm_interface_data;
extern struct wl_interface const xdg_wm_base_interface_data;
extern struct wl_interface const xdg_surface_interface_data;
extern struct wl_interface const xdg_toplevel_interface_data;
}

namespace
{
/// Request opcodes, from the xdg-shell protocol definition.
enum : uint32_t
{
    xdg_wm_base_get_xdg_surface = 2,
    xdg_surface_get_toplevel = 1,
    xdg_surface_ack_configure = 4,
};

/// Adapts a callable into the pair of callbacks miral::InternalClientLauncher expects.
class WaylandClient
{
public:
    void operator()(struct wl_display* display) { code(display); }

    void operator()(std::weak_ptr<mir::scene::Session> const&) {}

    std::function<void(struct wl_display*)> code{[](auto) {}};
};

/// Maps a single xdg_toplevel with a buffer attached, then lets a test send further
/// requests on its wl_surface.
struct SurfaceClient
{
    void operator()(wl_display* display_)
    {
        display = display_;

        auto* const registry = wl_display_get_registry(display);
        wl_registry_add_listener(registry, &registry_listener, this);
        wl_display_roundtrip(display);

        ASSERT_THAT(compositor, NotNull());
        ASSERT_THAT(shm, NotNull());
        ASSERT_THAT(wm_base, NotNull());

        auto* const surface_proxy = wl_proxy_marshal_constructor(
            reinterpret_cast<wl_proxy*>(compositor), 0, &mir::wayland::wl_surface_interface_data, nullptr);
        surface = reinterpret_cast<wl_surface*>(surface_proxy);

        auto* const xdg_surface = wl_proxy_marshal_constructor(
            wm_base, xdg_wm_base_get_xdg_surface, &mir::wayland::xdg_surface_interface_data, nullptr, surface_proxy);

        wl_proxy_marshal_constructor(
            xdg_surface, xdg_surface_get_toplevel, &mir::wayland::xdg_toplevel_interface_data);

        wl_proxy_add_listener(xdg_surface, xdg_surface_listener, this);

        // This client runs inside the server, so it must never block waiting for events:
        // round-trips let the configure arrive (and be acked by the listener) without
        // stalling the compositor.
        wl_surface_commit(surface);
        wl_display_roundtrip(display);
        ASSERT_TRUE(configured);

        // Mir only creates the scene surface (and so the window the test inspects) once
        // the toplevel has content attached.
        attach_buffer();
    }

    /// `wl_surface.attach(NULL)`: "the following wl_surface.commit will remove the surface content".
    void detach_buffer()
    {
        wl_surface_attach(surface, nullptr, 0, 0);
        wl_surface_commit(surface);
        wl_display_roundtrip(display);
    }

    void set_buffer_scale(int32_t scale)
    {
        wl_surface_set_buffer_scale(surface, scale);
        wl_surface_commit(surface);
        wl_display_roundtrip(display);
    }

    static void new_global(void* data, wl_registry* registry, uint32_t id, char const* interface, uint32_t version)
    {
        auto* const self = static_cast<SurfaceClient*>(data);

        auto bind = [&](wl_interface const& iface, auto& out)
        {
            if (std::string_view(interface) == std::string_view(iface.name))
                out = static_cast<std::remove_reference_t<decltype(out)>>(
                    wl_registry_bind(registry, id, &iface, version));
        };

        bind(mir::wayland::wl_compositor_interface_data, self->compositor);
        bind(mir::wayland::wl_shm_interface_data, self->shm);
        bind(mir::wayland::xdg_wm_base_interface_data, self->wm_base);
    }

    static void global_remove(void*, wl_registry*, uint32_t) {}

    static void handle_configure(void* data, wl_proxy* xdg_surface, uint32_t serial)
    {
        wl_proxy_marshal(xdg_surface, xdg_surface_ack_configure, serial);
        static_cast<SurfaceClient*>(data)->configured = true;
    }

    void attach_buffer()
    {
        auto const stride = width * 4;
        auto const size = stride * height;

        auto const fd = memfd_create("mir-test-buffer", MFD_CLOEXEC);
        ASSERT_THAT(fd, Ge(0));
        ASSERT_THAT(ftruncate(fd, size), Eq(0));

        auto* const pool = wl_shm_create_pool(shm, fd, size);
        auto* const buffer = wl_shm_pool_create_buffer(pool, 0, width, height, stride, WL_SHM_FORMAT_ARGB8888);
        wl_shm_pool_destroy(pool);
        close(fd);

        wl_surface_attach(surface, buffer, 0, 0);
        wl_surface_damage(surface, 0, 0, width, height);
        wl_surface_commit(surface);
        wl_display_roundtrip(display);
    }

    static wl_registry_listener constexpr registry_listener{&new_global, &global_remove};

    /// xdg_surface has a single event, `configure`.
    static inline void (*xdg_surface_listener[])(){reinterpret_cast<void (*)()>(&handle_configure)};

    static int constexpr width = 100;
    static int constexpr height = 100;

    wl_display* display{nullptr};
    wl_compositor* compositor{nullptr};
    wl_shm* shm{nullptr};
    wl_proxy* wm_base{nullptr};
    wl_surface* surface{nullptr};
    bool configured{false};
};

wl_registry_listener constexpr SurfaceClient::registry_listener;

/// Lets the test wait for the client's window to appear, since it is created
/// asynchronously on the server thread.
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
        if (!cv.wait_for(lock, std::chrono::seconds{5}, [this] { return window_; }))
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
    RecordingPolicy(miral::WindowManagerTools const& tools, std::shared_ptr<WindowRecord> record)
        : MinimalWindowManager{tools}, record{std::move(record)}
    {
    }

    void advise_new_window(miral::WindowInfo const& window_info) override
    {
        MinimalWindowManager::advise_new_window(window_info);
        record->record(window_info.window());
    }

    std::shared_ptr<WindowRecord> const record;
};

struct WlSurfaceBuffer : miral::TestServer
{
    WlSurfaceBuffer()
    {
        start_server_in_setup = false;
        add_server_init(launcher);
    }

    auto build_window_manager_policy(miral::WindowManagerTools const& tools)
        -> std::unique_ptr<miral::WindowManagementPolicy> override
    {
        return std::make_unique<RecordingPolicy>(tools, record);
    }

    /// Maps a toplevel, runs `scenario` on its wl_surface, and returns the state the window
    /// is left in.
    ///
    /// The state is sampled while the client is still connected, because the client's
    /// windows are destroyed as soon as it goes away. Nullopt means no window appeared;
    /// returning it lets the caller assert on the test thread, as gtest assertions on the
    /// client and server threads are unreliable.
    auto window_state_after(std::function<void(SurfaceClient&)>&& scenario) -> std::optional<MirWindowState>
    {
        mir::test::Signal done;
        std::optional<MirWindowState> state;
        SurfaceClient surface_client;

        client.code = [&](wl_display* display)
        {
            surface_client(display);

            if (auto const window = record->wait_for_window())
            {
                scenario(surface_client);
                invoke_tools([&](miral::WindowManagerTools& tools) { state = tools.info_for(*window).state(); });
            }

            done.raise();
        };

        launcher.launch(client);
        EXPECT_TRUE(done.wait_for(client_completion_timeout));

        return state;
    }

private:
    std::shared_ptr<WindowRecord> const record{std::make_shared<WindowRecord>()};
    miral::InternalClientLauncher launcher;
    WaylandClient client;
};
}

TEST_F(WlSurfaceBuffer, mapped_toplevel_is_not_hidden)
{
    start_server();

    EXPECT_THAT(window_state_after([](auto&) {}), Optional(Ne(mir_window_state_hidden)));
}

TEST_F(WlSurfaceBuffer, detaching_the_buffer_hides_the_window)
{
    start_server();

    EXPECT_THAT(
        window_state_after([](SurfaceClient& client) { client.detach_buffer(); }),
        Optional(Eq(mir_window_state_hidden)));
}

// A scale change makes Mir submit the surface's current buffer again, as its logical size
// changes. A buffer the client has detached must not come back that way: the window would be
// mapped again, showing content the client has removed.
TEST_F(WlSurfaceBuffer, changing_the_scale_after_detaching_the_buffer_leaves_the_window_hidden)
{
    start_server();

    auto const state = window_state_after(
        [](SurfaceClient& client)
        {
            client.detach_buffer();
            client.set_buffer_scale(2);
        });

    EXPECT_THAT(state, Optional(Eq(mir_window_state_hidden)));
}
