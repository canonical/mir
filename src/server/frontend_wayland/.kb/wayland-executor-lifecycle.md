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
- [`enqueue()`](../wayland_executor.cpp) checks atomic `ExecutionState` (`Running`/`TerminationRequested`/`Stopped`) first and rejects work from any thread once not `Running`. While `Running`, work spawned on this executor's own `State::wayland_thread` runs inline; other work is queued using double-checked locking on `ExecutionState`.
- `State::wayland_thread` identifies the thread `State::on_notify()` last ran on (0 until its first run). It is per executor, so the dispatch thread of another event loop queues work like any other thread, and is updated on every wakeup as `WaylandConnector` `stop()`/`start()` (server pause/resume) replaces the dispatch thread.
- `this_thread_id()` hands out process-unique thread identifiers. Do not substitute `std::thread::id`, which can be reused after the dispatch thread exits.
- `WaylandExecutor` ctor writes `eventfd` so that the first loop dispatch runs `State::on_notify()` and records the thread.
- [`WaylandExecutor::spawn()`](../wayland_executor.cpp) writes `1` to `notify_fd` (`EFD_SEMAPHORE`) unconditionally after `enqueue()`, even on inline execution or post-termination drop. `State::on_notify()` reads one semaphore unit (`eventfd_read`) per wakeup while draining all of `workqueue`, leaving surplus counts that cause benign empty wakeups.
- `State::on_notify()` catches all exceptions (`catch (...)`) from queued items and logs at `critical`; inline `spawn()` on the Wayland thread propagates exceptions to the caller (skipping `eventfd_write`).

## Termination and destruction

- [`~WaylandExecutor()`](../wayland_executor.cpp) moves `state` into a cleanup functor and calls `enqueue_termination()`: if `Running`, pushes to queue front, sets `TerminationRequested`.
- `EventLoopDestroyedHandler::on_destroyed()` calls `drain()` first: if `TerminationRequested`, runs only `workqueue.front()` (removes `wl_event_source`, releases executor's moved `state`), sets `Stopped`, and discards remaining functors (`workqueue.clear()`). Still holding the queue lock, `on_destroyed()` removes `source` only if `work_queue.use_count() != 1` (1 means the termination functor already removed it, avoiding double-free).
- `State::on_notify()` calls `remove_destruction_handler_for_loop()` once `state != Running`.

## Platform details

- `EventLoopDestroyedHandler`: Standard Layout for `wl_container_of` (`static_assert`).
- `notify_fd`: `eventfd(0, EFD_CLOEXEC | EFD_SEMAPHORE | EFD_NONBLOCK)`.
