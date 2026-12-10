# Preface

Lifetime and threading invariants of [`WaylandExecutor`](../wayland_executor.cpp) (`mir::Executor` marshaling work onto a Wayland event loop).

IMPORTANT: Read the `.kb/agents.md` file.


# Laws

## §1 - Wayland thread affinity

- Each running [`WaylandConnector`](../wayland_connector.cpp) has its own dispatch thread and [`WaylandExecutor`](../wayland_executor.cpp). Multiple compositors in one process (for example, via separate [`MirRunner`](../../../miral/runner.cpp) instances) therefore have separate Wayland dispatch threads. While dispatching, touch Wayland objects only on their own `wl_event_loop` thread; marshal work from non-Wayland threads via that loop's [`WaylandExecutor::spawn()`](../wayland_executor.cpp). Exception: connector construction/teardown (wayland-connector-lifecycle.md§3).

## §2 - Shared queue ownership

- Keep `State` `shared_ptr`-owned by both executor and loop destruction handler; never reduce to a single owner.


# Concepts

## Queue and state

- [`State`](../wayland_executor.cpp) holds the work queue, `shared_ptr`-shared between [`WaylandExecutor`](../wayland_executor.h) and `EventLoopDestroyedHandler`; `wl_event_source` stores raw `State*`.
- [`enqueue()`](../wayland_executor.cpp) checks `State::on_wayland_thread` first (runs inline if `true`), else double-checked locking on atomic `ExecutionState` (`Running`/`TerminationRequested`/`Stopped`) rejects off-thread work once not `Running`.
- `State::on_wayland_thread` is a `static thread_local` flag that marks the current thread as a Wayland thread without identifying which event loop it dispatches. `enqueue_termination()` and `drain()` clear it on the calling thread.
- `State` ctor queues an initial item setting `on_wayland_thread = true`; `WaylandExecutor` ctor writes `eventfd` because `State` ctor cannot notify the loop.
- [`WaylandExecutor::spawn()`](../wayland_executor.cpp) writes `1` to `notify_fd` (`EFD_SEMAPHORE`) unconditionally after `enqueue()`, even on inline execution or post-termination drop. `State::on_notify()` reads one semaphore unit (`eventfd_read`) per wakeup while draining all of `workqueue`, leaving surplus counts that cause benign empty wakeups.
- `State::on_notify()` catches all exceptions (`catch (...)`) from queued items and logs at `critical`; inline `spawn()` on the Wayland thread propagates exceptions to the caller (skipping `eventfd_write`).

## Termination and destruction

- [`~WaylandExecutor()`](../wayland_executor.cpp) moves `state` into a cleanup functor and calls `enqueue_termination()`: if `Running`, pushes to queue front, clears `on_wayland_thread` on the destroying thread, sets `TerminationRequested`.
- `EventLoopDestroyedHandler::on_destroyed()` calls `drain()` first: if `TerminationRequested`, runs only `workqueue.front()` (removes `wl_event_source`, releases executor's moved `state`), clears `on_wayland_thread`, sets `Stopped`, and discards remaining functors (`workqueue.clear()`). Still holding the queue lock, `on_destroyed()` removes `source` only if `work_queue.use_count() != 1` (1 means the termination functor already removed it, avoiding double-free).
- `State::on_notify()` calls `remove_destruction_handler_for_loop()` once `state != Running`.

## Platform details

- `EventLoopDestroyedHandler`: Standard Layout for `wl_container_of` (`static_assert`).
- `notify_fd`: `eventfd(0, EFD_CLOEXEC | EFD_SEMAPHORE | EFD_NONBLOCK)`.
