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

use crate::ffi::{FdReadyCallback, GlobalFactory, WaylandServerNotificationHandler, WorkCallback};
use crate::protocol_impls;
use crate::wayland_client::{WaylandClient, WaylandClientId};
use calloop::ping::Ping;
use calloop::{
    generic::{FdWrapper, Generic},
    EventLoop, Interest, LoopHandle, Mode, PostAction, RegistrationToken,
};
use cxx::UniquePtr;
use std::cell::RefCell;
use std::error;
use std::option::Option;
use std::os::fd::{AsRawFd, FromRawFd, RawFd};
use std::os::unix::net::UnixStream;
use std::rc::Rc;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{mpsc, Arc, Condvar, Mutex};
use wayland_server::{
    backend::{ClientData, ClientId, DisconnectReason},
    Display, DisplayHandle, ListeningSocket,
};

/// A registration of interest in a file descriptor becoming readable, awaiting
/// insertion into the running event loop.
type PendingFdListener = (RawFd, Box<dyn FdReadyListener>);

/// Where the event loop in [WaylandServer::run] is in its lifecycle.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum LoopState {
    /// `run` has not been entered yet.
    NotStarted,
    /// `run` is setting up or dispatching events.
    Running,
    /// `run` is parked by [WaylandServer::pause] and dispatches nothing until
    /// [WaylandServer::resume] or [WaylandServer::stop] is called.
    Paused,
    /// `run` has returned (or failed); it will not dispatch again.
    Finished,
}

/// Requests made of the event loop from other threads, and the loop's
/// acknowledgement of them.
///
/// The requests are recorded here (rather than only signalled through the
/// event loop) so that a request made before `run` has created its wake-up
/// signal is not lost: `run` checks for requests before each dispatch.
struct LoopControl {
    /// Wakes the event loop to observe a new request. `None` until `run` has
    /// created it, and again after `run` returns.
    wake: Option<Ping>,
    stop_requested: bool,
    pause_requested: bool,
    state: LoopState,
}

/// The wayland server.
pub struct WaylandServer {
    control: Mutex<LoopControl>,
    control_changed: Condvar,
    /// The listening socket bound by [WaylandServer::bind_socket] or
    /// [WaylandServer::bind_socket_auto], taken by [WaylandServer::run].
    listener: Mutex<Option<ListeningSocket>>,
    work_signal: Mutex<Option<Ping>>,
    fd_listener_signal: Mutex<Option<Ping>>,
    pending_fd_listeners: Mutex<Vec<PendingFdListener>>,
    client_signal: Mutex<Option<Ping>>,
    pending_clients: Mutex<Vec<UnixStream>>,
    /// A clone of the running display's handle, populated for the duration of
    /// [WaylandServer::run].
    display_handle: Mutex<Option<DisplayHandle>>,
}

impl WaylandServer {
    /// Create a new wayland server.
    pub fn new() -> Self {
        WaylandServer {
            control: Mutex::new(LoopControl {
                wake: None,
                stop_requested: false,
                pause_requested: false,
                state: LoopState::NotStarted,
            }),
            control_changed: Condvar::new(),
            listener: Mutex::new(None),
            work_signal: Mutex::new(None),
            fd_listener_signal: Mutex::new(None),
            client_signal: Mutex::new(None),
            pending_clients: Mutex::new(Vec::new()),
            pending_fd_listeners: Mutex::new(Vec::new()),
            display_handle: Mutex::new(None),
        }
    }

    /// Create a `wl_output` global backed by the given per-output binder.
    ///
    /// Unlike the statically-registered globals, `wl_output` globals are
    /// dynamic: Mir advertises one per connected monitor and withdraws it when
    /// the monitor is unplugged. The `binder` captures the C++ state for a
    /// single monitor and is invoked whenever a client binds this global.
    ///
    /// The returned [OutputGlobal] owns the global's lifetime: dropping it
    /// (from C++, via the returned `Box`) removes the global from the display.
    ///
    /// # Errors
    /// Returns an error if called while the server is not running (i.e. outside
    /// of an active [WaylandServer::run]).
    pub fn create_output_global(
        &self,
        binder: UniquePtr<crate::ffi::OutputGlobalBinder>,
    ) -> Result<Box<OutputGlobal>, Box<dyn error::Error>> {
        let handle = self
            .display_handle
            .lock()
            .expect("No recovery from lock poisoning")
            .as_ref()
            .ok_or("create_output_global called while the server was not running")?
            .clone();

        let data = crate::dispatch::OutputGlobalData::new(binder);

        let version =
            <wayland_server::protocol::wl_output::WlOutput as wayland_server::Resource>::interface(
            )
            .version;

        let id = handle.create_global::<
            ServerState,
            wayland_server::protocol::wl_output::WlOutput,
            crate::dispatch::OutputGlobalData,
        >(version, data);

        Ok(Box::new(OutputGlobal { id, handle }))
    }

    /// Bind the listening socket `socket` (e.g. "wayland-0") in
    /// `$XDG_RUNTIME_DIR`.
    ///
    /// This binds immediately, on the calling thread, so that failure is
    /// reported to the caller and clients may connect as soon as this returns
    /// (their connections are accepted once [WaylandServer::run] dispatches).
    pub fn bind_socket(&self, socket: &str) -> Result<(), Box<dyn error::Error>> {
        let listener = ListeningSocket::bind(socket)
            .map_err(|e| format!("Failed to bind Wayland socket \"{}\": {}", socket, e))?;
        self.set_listener(listener);
        Ok(())
    }

    /// Bind the first free listening socket `wayland-0` … `wayland-32` in
    /// `$XDG_RUNTIME_DIR`, returning its name.
    ///
    /// Like `wl_display_add_socket_auto`, a name is considered free if its lock
    /// file can be taken, so stale sockets left by dead servers are reused.
    pub fn bind_socket_auto(&self) -> Result<String, Box<dyn error::Error>> {
        let listener = ListeningSocket::bind_auto("wayland", 0..33)
            .map_err(|e| format!("Failed to bind a Wayland socket: {}", e))?;
        let name = listener
            .socket_name()
            .ok_or("Bound Wayland socket has no name")?
            .to_string_lossy()
            .into_owned();
        self.set_listener(listener);
        Ok(name)
    }

    fn set_listener(&self, listener: ListeningSocket) {
        *self
            .listener
            .lock()
            .expect("No recovery from lock poisoning") = Some(listener);
    }

    /// Run the wayland server.
    ///
    /// This function will block the current thread until [WaylandServer::stop]
    /// is called. While it runs, [WaylandServer::pause] and
    /// [WaylandServer::resume] suspend and resume event dispatch without
    /// tearing anything down.
    ///
    /// Clients are accepted on the socket bound by [WaylandServer::bind_socket]
    /// or [WaylandServer::bind_socket_auto], if any.
    pub fn run(
        &self,
        factory: UniquePtr<GlobalFactory>,
        notification_handler: UniquePtr<WaylandServerNotificationHandler>,
        work_callback: UniquePtr<WorkCallback>,
    ) -> Result<(), Box<dyn error::Error>> {
        // Whatever happens, tell waiters when `run` is over so that `pause`
        // never waits for a loop that will not park.
        struct FinishOnDrop<'a>(&'a WaylandServer);
        impl Drop for FinishOnDrop<'_> {
            fn drop(&mut self) {
                let mut control = self
                    .0
                    .control
                    .lock()
                    .expect("No recovery from lock poisoning");
                control.wake = None;
                control.state = LoopState::Finished;
                self.0.control_changed.notify_all();
            }
        }
        let _finish = FinishOnDrop(self);
        self.set_loop_state(LoopState::Running);

        let display = Rc::new(RefCell::new(Display::<ServerState>::new()?));
        let mut event_loop: EventLoop<'_, ServerState> = EventLoop::try_new()?;
        let loop_handle = event_loop.handle();
        let (disconnect_tx, disconnect_rx) = mpsc::channel::<(ClientId, DisconnectReason)>();
        let mut state = ServerState {
            handle: display.borrow().handle(),
            notification_handler,
            work_callback,
            disconnect_rx,
        };

        // Publish a clone of the display handle so that C++ can create and
        // destroy dynamic globals (e.g. per-monitor `wl_output`s) while the
        // server is running. Cleared again before `run` returns.
        *self
            .display_handle
            .lock()
            .expect("No recovery from lock poisoning") = Some(state.handle.clone());

        // This ensures that the display handle will be dropped when this method returns.
        struct ClearDisplayHandleOnDrop<'a>(&'a WaylandServer);
        impl Drop for ClearDisplayHandleOnDrop<'_> {
            fn drop(&mut self) {
                *self
                    .0
                    .display_handle
                    .lock()
                    .expect("No recovery from lock poisoning") = None;
            }
        }
        let _clear_display_handle = ClearDisplayHandleOnDrop(self);

        // First, add the listener (if one was bound) to the event loop.
        let listener = self
            .listener
            .lock()
            .expect("No recovery from lock poisoning")
            .take();
        if let Some(listener) = listener {
            let listener_disconnect_tx = disconnect_tx.clone();
            loop_handle.insert_source(
                Generic::new(listener, Interest::READ, Mode::Level),
                move |_, listener, state: &mut ServerState| {
                    if let Ok(Some(stream)) = listener.accept() {
                        // Insert the client into the display. This registers the
                        // client's socket with the Display's internal backend.
                        WaylandServer::insert_stream_client(state, &listener_disconnect_tx, stream);
                    }
                    Ok(PostAction::Continue)
                },
            )?;
        }

        let display_fd = display.borrow_mut().backend().poll_fd().as_raw_fd();
        let dispatch_display = display.clone();
        loop_handle.insert_source(
            // SAFETY: the poll fd is owned by `display`, which outlives the
            // event loop (it is declared before it and also kept alive by the
            // clone this source owns).
            Generic::new(
                unsafe { FdWrapper::new(display_fd) },
                Interest::READ,
                Mode::Level,
            ),
            move |_, _, state: &mut ServerState| {
                // This function processes requests from all connected clients
                if let Err(e) = dispatch_display.borrow_mut().dispatch_clients(state) {
                    log::error!("Error dispatching wayland clients: {}", e);
                }
                Ok(PostAction::Continue)
            },
        )?;

        // Add a wake signal so that `stop` and `pause` can interrupt a dispatch
        // that is blocked waiting for events.
        let (wake_pinger, wake_ping_source) = calloop::ping::make_ping()?;

        loop_handle
            .insert_source(wake_ping_source, |_, _, _: &mut ServerState| {})
            .map_err(|_| "Failed to insert wake eventfd into event loop")?;

        // Any request made before this point is recorded in `control` and is
        // seen by `wait_while_paused` before the first dispatch.
        self.control
            .lock()
            .expect("No recovery from lock poisoning")
            .wake = Some(wake_pinger);

        // Add a work signal so that C++ can ask (from any thread) for its
        // pending work to be drained on the event loop thread. The ping
        // coalesces multiple requests into a single wake; when it fires we ask
        // the C++ side to run all the work it currently has queued.
        let (work_pinger, work_ping_source) = calloop::ping::make_ping()?;

        *self
            .work_signal
            .lock()
            .expect("No recovery from lock poisoning") = Some(work_pinger);

        loop_handle
            .insert_source(work_ping_source, |_, _, state: &mut ServerState| {
                state.work_callback.pin_mut().execute();
            })
            .map_err(|_| "Failed to insert work signal into event loop")?;

        // Add a client-injection signal so that C++ can ask (from any thread) for
        // a pre-connected socket fd to be adopted as a Wayland client (used for
        // MirAL internal clients and the WLCS test harness).
        let (client_pinger, client_ping_source) = calloop::ping::make_ping()?;

        *self
            .client_signal
            .lock()
            .expect("No recovery from lock poisoning") = Some(client_pinger);

        let client_disconnect_tx = disconnect_tx.clone();
        let client_queue = &self.pending_clients;
        loop_handle
            .insert_source(client_ping_source, move |_, _, state: &mut ServerState| {
                WaylandServer::drain_pending_clients(client_queue, &client_disconnect_tx, state);
            })
            .map_err(|_| "Failed to insert client signal into event loop")?;

        // Add an fd-listener signal so that C++ can ask (from any thread) for the
        // file descriptors it registered to be inserted into the event loop. The
        // ping coalesces multiple requests into a single wake; when it fires we
        // drain the queue of pending registrations and insert a source for each.
        let (fd_listener_pinger, fd_listener_ping_source) = calloop::ping::make_ping()?;

        *self
            .fd_listener_signal
            .lock()
            .expect("No recovery from lock poisoning") = Some(fd_listener_pinger);

        // The ping only wakes the loop; the queue is drained after each dispatch
        // below. The callback must not capture `loop_handle`: the loop owns its
        // callbacks, so that would form a reference cycle that leaks the loop
        // and everything it owns.
        loop_handle
            .insert_source(fd_listener_ping_source, |_, _, _: &mut ServerState| {})
            .map_err(|_| "Failed to insert fd listener signal into event loop")?;

        WaylandServer::register_globals(&state, Arc::new(Mutex::new(factory)));
        protocol_impls::register_globals(&state);

        let result = (|| -> Result<(), Box<dyn error::Error>> {
            if !self.wait_while_paused() {
                return Ok(());
            }

            // Drain any work the C++ side queued before the work signal was ready.
            // Such a signal would have been dropped (the queue is owned by C++ and
            // outlives `run`), so run that work now that the loop is starting. Work
            // queued from here on raises its own signal and is handled by the loop.
            state.work_callback.pin_mut().execute();

            // Likewise, register any fd listeners queued before the fd-listener
            // signal was ready; their signal would have been dropped. Registrations
            // queued from here on raise their own signal and are handled by the loop.
            Self::drain_pending_fd_listeners(&loop_handle, &self.pending_fd_listeners);

            // Likewise, adopt any clients injected before the client signal was
            // ready; their signal would have been dropped. Injections queued from
            // here on raise their own signal and are handled by the loop.
            Self::drain_pending_clients(&self.pending_clients, &disconnect_tx, &mut state);

            while self.wait_while_paused() {
                // 1. Dispatch events
                // The event loop borrows `server` temporarily to run the callbacks
                event_loop
                    .dispatch(None, &mut state)
                    .map_err(|_| "Failed to dispatch event loop")?;

                // 2. Register any fd listeners queued since the last dispatch
                Self::drain_pending_fd_listeners(&loop_handle, &self.pending_fd_listeners);

                // 3. Process any pending disconnects
                Self::notify_disconnects(&mut state);

                // 4. Flush clients
                // Because `event_loop.dispatch` only borrowed `server`, we get it back here.
                state
                    .handle
                    .flush_clients()
                    .map_err(|_| "Failed to flush clients")?;
            }
            Ok(())
        })();

        // Disconnect any remaining clients, so that their objects (and the C++
        // state those own) are destroyed now rather than leaked: objects may
        // hold handles to the display, which would otherwise keep it alive.
        let mut clients = Vec::new();
        state
            .handle
            .backend_handle()
            .with_all_clients(|id| clients.push(id));
        for client in clients {
            state
                .handle
                .backend_handle()
                .kill_client(client, DisconnectReason::ConnectionClosed);
        }
        if let Err(e) = display.borrow_mut().dispatch_clients(&mut state) {
            log::error!("Error cleaning up wayland clients: {}", e);
        }
        Self::notify_disconnects(&mut state);

        result
    }

    /// Report clients that have disconnected since the last call to C++.
    fn notify_disconnects(state: &mut ServerState) {
        while let Ok((client_id, _reason)) = state.disconnect_rx.try_recv() {
            state
                .notification_handler
                .pin_mut()
                .client_removed(Box::new(WaylandClientId::new(client_id)));
        }
    }

    fn set_loop_state(&self, state: LoopState) {
        self.control
            .lock()
            .expect("No recovery from lock poisoning")
            .state = state;
        self.control_changed.notify_all();
    }

    /// Called by the event loop before each dispatch: parks the loop while a
    /// pause is requested, and returns whether the loop should keep running.
    fn wait_while_paused(&self) -> bool {
        let mut control = self
            .control
            .lock()
            .expect("No recovery from lock poisoning");
        while control.pause_requested && !control.stop_requested {
            if control.state != LoopState::Paused {
                control.state = LoopState::Paused;
                self.control_changed.notify_all();
            }
            control = self
                .control_changed
                .wait(control)
                .expect("No recovery from lock poisoning");
        }
        if control.state == LoopState::Paused {
            control.state = LoopState::Running;
            self.control_changed.notify_all();
        }
        !control.stop_requested
    }

    /// Stops the wayland server: [WaylandServer::run] returns as soon as it
    /// has finished any dispatch in progress.
    ///
    /// This may be called from any thread, including before `run` has been
    /// entered (in which case `run` returns without dispatching).
    pub fn stop(&self) {
        let mut control = self
            .control
            .lock()
            .expect("No way to recover from lock poisoning");
        control.stop_requested = true;
        if let Some(wake) = control.wake.as_ref() {
            wake.ping();
        }
        self.control_changed.notify_all();
    }

    /// Suspend event dispatch, blocking until the event loop has finished any
    /// dispatch in progress (or [WaylandServer::run] has returned).
    ///
    /// Must only be called once `run` has been (or is about to be) called on
    /// another thread. Requests that arrive while paused (work, clients, fd
    /// listeners) are queued and handled after [WaylandServer::resume].
    pub fn pause(&self) {
        let mut control = self
            .control
            .lock()
            .expect("No way to recover from lock poisoning");
        control.pause_requested = true;
        if let Some(wake) = control.wake.as_ref() {
            wake.ping();
        }
        while !matches!(control.state, LoopState::Paused | LoopState::Finished) {
            control = self
                .control_changed
                .wait(control)
                .expect("No way to recover from lock poisoning");
        }
    }

    /// Resume event dispatch suspended by [WaylandServer::pause].
    pub fn resume(&self) {
        let mut control = self
            .control
            .lock()
            .expect("No way to recover from lock poisoning");
        control.pause_requested = false;
        self.control_changed.notify_all();
    }

    /// Signal the event loop to drain any work the C++ side has queued.
    ///
    /// The work itself is owned by the C++ side. When the event loop processes
    /// this signal it calls back into C++ via `WorkCallback::execute()`, on the
    /// event-loop thread, which runs all of the C++ work currently pending.
    ///
    /// This may be called from any thread. Signals coalesce, so the C++ side
    /// need only call this while it has no signal already outstanding.
    ///
    /// Returns `true` if the signal was delivered, or `false` if the server is
    /// not currently running (i.e. `run` has not been called yet) and the
    /// signal was dropped. The caller is responsible for re-signalling later in
    /// the latter case.
    pub fn drain_queue(&self) -> bool {
        match self
            .work_signal
            .lock()
            .expect("No way to recover from lock poisoning")
            .as_ref()
        {
            Some(pinger) => {
                pinger.ping();
                true
            }
            None => false,
        }
    }

    /// Register interest in a file descriptor becoming ready for reading.
    ///
    /// This is a **one-shot** registration: when `fd` first becomes readable the
    /// event loop calls back into C++ via `FdReadyCallback::ready()`, on the
    /// event-loop thread, and then stops watching the descriptor (the listener
    /// is dropped). To be notified again, register the descriptor afresh from
    /// within (or after) `ready()`.
    ///
    /// The descriptor is only borrowed; ownership (and closing) remains the
    /// responsibility of the C++ caller, which must keep it valid until the
    /// notification fires (or the registration is otherwise dropped).
    ///
    /// This may be called from any thread, and either before or while the
    /// server is running. Registrations queued before the server starts are
    /// applied when `run` begins; registrations made while it is running wake
    /// the loop so they are applied promptly.
    pub fn register_fd_ready_listener(&self, fd: i32, callback: UniquePtr<FdReadyCallback>) {
        self.enqueue_fd_listener(fd, Box::new(CxxFdReadyListener(callback)));
    }

    /// Queue an fd listener and, if the server is running, wake the loop so the
    /// registration is applied. Split out from `register_fd_ready_listener` so
    /// the queueing behaviour can be exercised without a C++ callback.
    fn enqueue_fd_listener(&self, fd: RawFd, listener: Box<dyn FdReadyListener>) {
        self.pending_fd_listeners
            .lock()
            .expect("No recovery from lock poisoning")
            .push((fd, listener));

        if let Some(signal) = self
            .fd_listener_signal
            .lock()
            .expect("No recovery from lock poisoning")
            .as_ref()
        {
            signal.ping();
        }
    }

    /// Insert a one-shot source into `handle` that invokes `listener` the first
    /// time `fd` becomes readable, then removes itself from the loop.
    ///
    /// The descriptor is borrowed for the lifetime of the registration; calloop
    /// never closes it.
    fn register_fd_ready_source<'l, S>(
        handle: &LoopHandle<'l, S>,
        fd: RawFd,
        mut listener: Box<dyn FdReadyListener>,
    ) -> Result<RegistrationToken, Box<dyn error::Error>> {
        if fd < 0 {
            return Err("Invalid file descriptor".into());
        }

        // SAFETY: The fd is owned by the C++ caller, which is responsible for
        // keeping it valid until the notification fires. `FdWrapper` only
        // borrows the descriptor.
        let source = Generic::new(unsafe { FdWrapper::new(fd) }, Interest::READ, Mode::Level);
        handle
            .insert_source(source, move |_, _, _: &mut S| {
                listener.ready();
                // One-shot: stop watching the descriptor after the first
                // notification. This drops the source (and the listener).
                Ok(PostAction::Remove)
            })
            .map_err(|_| "Failed to insert fd ready source into event loop".into())
    }

    /// Drain `queue` of pending fd registrations, inserting a source for each
    /// into `handle`. Runs on the event-loop thread.
    fn drain_pending_fd_listeners<'l, S>(
        handle: &LoopHandle<'l, S>,
        queue: &Mutex<Vec<PendingFdListener>>,
    ) {
        let pending: Vec<PendingFdListener> = {
            let mut queue = queue.lock().expect("No recovery from lock poisoning");
            std::mem::take(&mut *queue)
        };

        for (fd, listener) in pending {
            if let Err(e) = Self::register_fd_ready_source(handle, fd, listener) {
                log::error!("Failed to register fd ready listener: {}", e);
            }
        }
    }

    /// Adopt a pre-connected socket `fd` as a Wayland client.
    ///
    /// This is how Mir injects clients that connect over a socket pair rather
    /// than the listening socket: MirAL internal clients and the WLCS test harness.
    /// The server end of the pair is handed here; ownership of `fd` is transferred
    /// to the server, which closes it when the client disconnects.
    ///
    /// This may be called from any thread, and either before or while the server
    /// is running. Injections queued before the server starts are applied when
    /// `run` begins; injections made while it is running wake the loop so they
    /// are applied promptly. Injections coalesce onto a single wake.
    pub fn insert_client(&self, fd: i32) {
        let fd: RawFd = fd;
        if fd < 0 {
            log::error!("insert_client called with invalid fd {}", fd);
            return;
        }

        // SAFETY: `fd` is the server end of a socket pair whose ownership was
        // transferred to us by the C++ caller; nothing else touches it, so we may
        // take ownership here. Wrapping it in a `UnixStream` immediately upholds
        // the ownership transfer in all lifecycle paths: if the server is dropped
        // (or `run` never starts) before the queue is drained, the fd is closed
        // by RAII rather than leaked.
        let stream = unsafe { UnixStream::from_raw_fd(fd) };

        self.pending_clients
            .lock()
            .expect("No recovery from lock poisoning")
            .push(stream);

        if let Some(signal) = self
            .client_signal
            .lock()
            .expect("No recovery from lock poisoning")
            .as_ref()
        {
            signal.ping();
        }
    }

    /// Adopt `stream` as a Wayland client: register it with the display's
    /// backend and notify C++ of the new client. Shared by the listening-socket
    /// accept path and the injected-fd path so both behave identically. Runs on
    /// the event-loop thread.
    fn insert_stream_client(
        state: &mut ServerState,
        disconnect_tx: &mpsc::Sender<(ClientId, DisconnectReason)>,
        stream: UnixStream,
    ) {
        let disconnect_tx = disconnect_tx.clone();
        let client_state = ClientState {
            on_disconnect: Box::new(move |client_id, reason| {
                log::info!("Client disconnected: {:?}, reason: {:?}", client_id, reason);
                let _ = disconnect_tx.send((client_id, reason));
            }),
            socket_fd: stream.as_raw_fd(),
            disconnected: AtomicBool::new(false),
        };

        match state.handle.insert_client(stream, Arc::new(client_state)) {
            Err(e) => log::error!("Failed to add client: {}", e),
            Ok(client) => {
                let wayland_client = WaylandClient::new(client.clone(), state.handle.clone());
                state
                    .notification_handler
                    .pin_mut()
                    .client_added(Box::new(wayland_client));
            }
        }
    }

    /// Drain `queue` of pending injected client fds, adopting a client for each.
    /// Runs on the event-loop thread.
    fn drain_pending_clients(
        queue: &Mutex<Vec<UnixStream>>,
        disconnect_tx: &mpsc::Sender<(ClientId, DisconnectReason)>,
        state: &mut ServerState,
    ) {
        let pending: Vec<UnixStream> = {
            let mut queue = queue.lock().expect("No recovery from lock poisoning");
            std::mem::take(&mut *queue)
        };
        for stream in pending {
            Self::insert_stream_client(state, disconnect_tx, stream);
        }
    }
}

/// Notified when a registered file descriptor becomes ready for reading.
pub trait FdReadyListener: Send {
    /// Called on the event-loop thread the first time the descriptor is
    /// readable. The registration is one-shot, so this fires at most once.
    fn ready(&mut self);
}

/// Adapts the C++ `FdReadyCallback` to the internal `FdReadyListener` trait.
struct CxxFdReadyListener(UniquePtr<FdReadyCallback>);

// SAFETY: The wrapped C++ callback is moved onto the pending-listener queue and
// from there to the event-loop thread, where it is exclusively used and
// eventually dropped. It is never shared, and our `FdReadyCallback`
// implementations have no thread affinity, so transferring ownership across
// threads is sound.
unsafe impl Send for CxxFdReadyListener {}

impl FdReadyListener for CxxFdReadyListener {
    fn ready(&mut self) {
        if let Some(callback) = self.0.as_mut() {
            callback.ready();
        }
    }
}

/// Create a new wayland server.
pub fn create_wayland_server() -> Box<WaylandServer> {
    Box::new(WaylandServer::new())
}

/// An RAII handle owning the lifetime of a dynamically-created `wl_output`
/// global (see [WaylandServer::create_output_global]).
///
/// Dropping it withdraws the global from the display. It is handed to C++ as a
/// `Box<OutputGlobal>`; when C++ drops that box the global is removed.
pub struct OutputGlobal {
    id: wayland_server::backend::GlobalId,
    handle: DisplayHandle,
}

impl Drop for OutputGlobal {
    fn drop(&mut self) {
        self.handle.remove_global::<ServerState>(self.id.clone());
    }
}

/// The state of the wayland server.
pub struct ServerState {
    pub handle: DisplayHandle,
    notification_handler: UniquePtr<WaylandServerNotificationHandler>,
    work_callback: UniquePtr<WorkCallback>,
    disconnect_rx: mpsc::Receiver<(ClientId, DisconnectReason)>,
}

/// The state of a wayland client.
pub struct ClientState {
    on_disconnect: Box<dyn Fn(ClientId, DisconnectReason) + Send + Sync>,
    socket_fd: std::os::fd::RawFd,
    disconnected: AtomicBool,
}

impl ClientState {
    /// Retrieve the socket file descriptor for this client's connection.
    pub fn fd(&self) -> i32 {
        self.socket_fd
    }

    /// Whether the client has been disconnected.
    ///
    /// This is set before the backend destroys the client's objects, so their
    /// destructors can tell they are being torn down with the client.
    pub fn is_disconnected(&self) -> bool {
        self.disconnected.load(Ordering::Acquire)
    }
}

impl ClientData for ClientState {
    fn initialized(&self, _client_id: ClientId) {}

    fn disconnected(&self, client_id: ClientId, reason: DisconnectReason) {
        self.disconnected.store(true, Ordering::Release);
        (self.on_disconnect)(client_id, reason);
    }
}
