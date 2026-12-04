# Preface

Lifetime, ordering, threading, and client-tracking invariants of [`WaylandConnector`](../wayland_connector.cpp) (`wl_display` owner, global publisher, client acceptor).

IMPORTANT: Read the `.kb/agents.md` file.


# Laws

## §1 - Global publication order

- `allocator->bind_display(display, executor)` runs in [`WaylandConnector`](../wayland_connector.cpp)'s member initializer list before `wl_display_set_global_filter()`, extension builders, or globals.
- `WaylandExtensions::run_builders()` runs before `WlCompositor` and `WlSeat` (GTK3 expects extension builders before seat).
- Built-in globals split around `extensions->init()`: `WlCompositor`, `WlSubcompositor`, `WlFixes`, `WlSeat`, `OutputManager`, `WlDataDeviceManager` precede it; `WlShm`, `WpViewporter`, and conditional `LinuxDRMSyncobjManager` (iff any `RenderingPlatform` supplies `DRMRenderingProvider`) follow it.

## §2 - Filter and member destruction order

- `extension_filter` is declared before `display` so it outlives `wl_display` (`wl_global_remove` invokes the global filter during display teardown).
- Reverse member destruction: `extensions` → `executor` → built-in globals → `display` (`cleanup_display` calls `wl_display_flush_clients()` then `wl_display_destroy()`).

## §3 - Construction and teardown run off the dispatch thread

- Construction and teardown call Wayland APIs (`wl_display_create`, `wl_display_destroy_clients`, `wl_event_source_remove`, `wl_display_destroy`) on the constructing/destroying thread, not `dispatch_thread`.


# Concepts

## Construction, sockets, and teardown

- [`WaylandConnector`](../wayland_connector.cpp) ctor creates `wl_display`, [`WaylandExecutor`](../wayland_executor.cpp), globals, client-created listener ([`WlClient::setup_new_client_handler()`](../wl_client.cpp)), `pause_source`, and listening socket on the constructing thread. `WAYLAND_DISPLAY` selects `wl_display_add_socket` (`std::system_error` on failure) vs `wl_display_add_socket_auto` (`MIR_FATAL_ERROR` on null); `arw_socket` runs `chmod` `0666` on `$XDG_RUNTIME_DIR/<wayland_display>`.
- `start()` runs `wl_display_run()` on `dispatch_thread`; `stop()` signals `pause_signal` (`wl_display_terminate()` on loop) and joins `dispatch_thread`.
- [`~WaylandConnector()`](../wayland_connector.cpp) calls `wl_display_destroy_clients()` on the destroying thread before halting `dispatch_thread`. If `dispatch_thread` is joinable, runs `allocator->unbind_display()` on the Wayland thread via `std::promise` before `stop()` (else calls it directly); then removes `pause_source`.
- `client_socket_fd()` creates an `AF_LOCAL` `SOCK_STREAM` `socketpair` (no `SOCK_CLOEXEC`) and defers `wl_client_create` onto `executor` (failures logged, not propagated; `TODO`). The `connect_handler` overload stores the callback in `connect_handlers` (Wayland loop only), consumed when `WlClient` opens the session.
- `on_surface_created(client, id, callback)` runs `callback` immediately if `WlSurface::from(resource)` exists, else queues in `WlCompositor::surface_callbacks` keyed by `(wl_client*, id)` until `create_surface`.
- Global filter resolves `Session` via `get_session(client)` (`WlClient::from(client).client_session()`, `MIR_FATAL_ERROR` if missing/expired in `client_map`) and delegates to `extension_filter`.

## Client backends and serials

- Two `Client` backends: libwayland [`WlClient`](../wl_client.cpp) (wired by `WaylandConnector`) and `wayland_rs` [`WaylandClient`](../wayland_client.cpp) + [`WaylandClientNotifier`](../wayland_client_notifier.cpp). Both record `serial → std::shared_ptr<MirEvent const>` in a deque capped at 100 (`push_front`/`pop_back`).
- [`WlClient`](../wl_client.cpp): registers `wl_display_add_client_created_listener` (`ConstructionCtx`, Standard Layout), destroys unauthorized clients via `wl_client_destroy(client)`, passes non-owning `Fd{IntOwnedFd{wl_client_get_fd(client)}}` to `shell->open_session()`, draws serials from `wl_display_next_serial(display)`. Retains self-`shared_ptr` (`owned_self`) until the `wl_client` destroy listener resets it (`is_being_destroyed() == !owned_self`); closes Mir session in `~WlClient()` only when the last external `shared_ptr<WlClient>` drops.
- [`WaylandClientNotifier`](../wayland_client_notifier.cpp): callbacks run on the Wayland event-loop thread; gives each [`WaylandClient`](../wayland_client.cpp) a shared `std::atomic<uint32_t>` serial counter (`++(*serial_source)`), passes owning `::dup(socket_fd)` to `shell->open_session()`, kills unauthorized or failed-`dup()` clients via `wl_display` error 3 (`implementation`) on object id 1. On `client_removed`, `mark_being_destroyed()` closes the Mir session immediately even if `shared_ptr<WaylandClient>` outlives the client.
