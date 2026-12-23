# Preface

Surface lifecycle, window roles, input translation, clipboard/text-input bridges, capture, and protocol state machines in the Wayland frontend.

IMPORTANT: Read the `.kb/agents.md` file.


# Laws

## §1 - One role per surface

- A `wl_surface` takes at most one role type for its lifetime. [`clear_role()`](../wl_surface.cpp) resets `role` to `null_role` while preserving `previous_role_type`, so [`can_set_role_type()`](../wl_surface.cpp) admits only the original role type. [`WindowWlSurfaceRole`](../window_wl_surface_role.cpp) sets the role from its ctor, where `typeid(*this)` is not the final class yet, so each subclass passes its own `typeid` as `role_type`.
- [`set_role()`](../wl_surface.cpp) throws `std::runtime_error` (not `wayland::ProtocolError`) on role-type mismatch and does not check `has_role()`; callers must guard `has_role()` and `can_set_role<T>()` to raise protocol role errors and avoid overwriting an active same-type role. `xdg_surface` is not a role, so [`XdgSurfaceStable`](../xdg_shell_stable.cpp) checks again in `get_toplevel()`/`get_popup()`.

## §2 - Subsurface order before role commit

- [`complete_commit()`](../wl_surface.cpp) applies `pending_surface_order` (z-order only) before `role->commit()`. Stored on parent outside `WlSurfaceState`, so it applies on parent's next `wl_surface.commit` even if parent is a synchronized subsurface. Reordering alone does not call `invalidate_surface_data()`: a parent commit with no other refresh flag updates Wayland hit-testing (`children`) without pushing stream order to `scene::Surface`. [`remove_subsurface()`](../wl_surface.cpp) erases from `children` without pruning `pending_surface_order`.
- Position/sync differ: [`WlSubsurface::set_position()`](../wl_subcompositor.cpp) writes child's `pending.offset` (applies only after a child commit, and parent apply if synchronized, unlike [`wl_subsurface.set_position`](../../../../wayland-protocols/wayland.xml)). `set_desync()` clears `synchronized_` without flushing `cached_state`; `parent_has_committed()` stops recursion at an intermediate synchronized subsurface lacking `cached_state`; `total_offset()` adds only immediate parent's `offset()`.


# Concepts

## Commit and surface state

- `WlSurfaceState::buffer` is `std::optional<wayland::Weak<ResourceLifetimeTracker>>` with three states: `nullopt` (no `attach` in this commit; keeps `current_buffer`), empty `Weak` (`attach(NULL)` or `wl_buffer` destroyed pre-commit; clears `buffer_size_` and `current_buffer` and flushes `frame_callbacks`), and live `Weak` (dispatches to SHM, [`ExtForeignBufferV1`](../ext_foreign_buffer_v1.h), or hardware buffer via `GraphicBufferAllocator`, submitting when `current_buffer != nullptr`).
- [`commit()`](../wl_surface.cpp) drops `pending.offset`/`pending.input_shape` equal to applied `offset_`/`input_shape` (ignoring unapplied `WlSubsurface::cached_state`); `WlSurfaceState::update_from()` merges neither `opaque_region` nor `surface_spec` on cached subsurface commits.
- Commit with `state.buffer == nullopt` and non-empty `state.frame_callbacks` captures callbacks into `heartbeat_quirk_frame_callbacks` via [`FrameExecutor`](../frame_executor.cpp) (even if `needs_buffer_submission` resubmits `current_buffer`), batching behind a one-shot 16 ms `MainLoop` alarm posting back to `wayland_executor` (Firefox heartbeat, issue #1967). Explicit null attach flushes `this->frame_callbacks` immediately and unmaps window roles via `apply_mapped_state()`.

## Explicit synchronization

- `linux-drm-syncobj-v1`: an acquire syncpoint defers `complete_commit()` via `wl_event_loop_add_fd` on the acquire eventfd. Deferral does not snapshot `this->pending`: `handle_buffer_ready` consumes `surf->pending` on signal, folding post-commit uncommitted state into the fenced commit. A second commit pre-signal removes `buffer_ready_source` and immediately signals the superseded `release` point; [`~WlSurface()`](../wl_surface.cpp) does not remove a live `buffer_ready_source`.
- Error precedence when `timeline_set()`: [`claim_timeline()`](../linux_drm_syncobj.cpp) checks `no_acquire_point` then `no_release_point` even without a buffer (unlike [`linux-drm-syncobj-v1`](../../../../wayland-protocols/linux-drm-syncobj-v1.xml)'s `no_buffer`). Only with both points set does `WlSurface::commit()` raise `no_buffer` (missing/null buffer), then `unsupported_buffer` (`ExtForeignBufferV1` only; `ShmBuffer` accepted; `no_surface`/`conflicting_points` unchecked). Neither point set bypasses timeline validation.

## Shells and window roles

- [`WindowWlSurfaceRole`](../window_wl_surface_role.cpp) creates `scene::Surface` lazily on first commit (eagerly on `set_fullscreen()`/`add_state_now()`/`remove_state_now()`), latches `surface_ready` once `buffer_size()` is non-empty, and keeps explicit window width/height sticky once set. Destroying `wl_surface` before its role calls `destroy_role()` (destroying role resource, or warning-only in [`LayerSurfaceV1`](../layer_shell_v1.cpp) for Squeekboard) instead of raising `defunct_role_object`.
- [`LayerSurfaceV1`](../layer_shell_v1.cpp) folds anchored margins into window padding + surface offset, propagating that offset to child [`XdgPopupStable`](../xdg_shell_stable.cpp) `aux_rect`s.
- [`SessionLockV1`](../session_lock_v1.cpp) calls `SessionLockManagerV1::try_lock()` (calling `scene::SessionLock::lock()`) and sends `locked` synchronously in its ctor; client disconnect clears `active_lock` without unlocking `scene::SessionLock`; `SessionLockV1::destroy()` inverts `is_active_lock()` when checking `invalid_destroy`.
- [`ForeignToplevelManagerV1`](../foreign_toplevel_manager_v1.cpp) and [`ExtForeignToplevelListV1`](../foreign_toplevel_list_v1.cpp) expose only `normal`/`utility`/`freestyle` surfaces from live sessions on `application`/`always_on_top` depth layers (`mir_depth_layer_holds_toplevels`) with focus enabled (excluding `dialog`, ignoring mapped state); `wlr` runs `ForeignSceneObserver` resource mutations on the scene caller thread (breaks wayland-executor-lifecycle.md§1), `ext` marshals onto `wayland_executor`. [`DesktopFileManager`](../desktop_file_manager.cpp) resolves Snap and Flatpak desktop IDs from `SessionCredentials` (`aa_getpeercon`/`aa_gettaskcon`, `.flatpak-info`) before falling back to client `app_id`.
- [`IdleInhibitorV1`](../idle_inhibit_v1.cpp) holds `IdleHub::WakeLock` while `exposed && !hidden` (`IdleInhibitorV1::scene_surface` is never assigned, so `visibility_observer` stays registered until `scene::Surface` destruction).

## Input shape, pointer, and seat

- Explicitly empty input region pushes a zero-size rectangle into the accumulator (Mir treats an empty vector as default surface bounds).
- [`WlPointer`](../wl_pointer.cpp) preserves `current_buttons` across `leave`/`enter`, pinning subsurface hit-testing in `enter_or_motion()` while any button is pressed (`leave()` still runs on `mir_pointer_action_leave`, DnD takeover, or surface destruction, and never clears `enter_serial`); on `enter`, button events precede `wl_pointer.enter`.
- `set_cursor` requires `serial == enter_serial`, allows re-assigning cursor role (`Error::role` on non-cursor roles); re-setting the same cursor surface applies new `cursor_hotspot` on next cursor `wl_surface.commit`. `BufferCursorImage` copies mapped SHM buffer immediately via `memcpy`.
- `axis_value120` suppresses `axis_discrete` only when `value120 != 0` on v8+ (v8+ still sends deprecated `discrete` when `value120 == 0 && discrete != 0`). If either is sent, a non-value120 `axis` event is also sent (even value 0) for timestamp; `axis_source` follows only if supported, non-`none`, and some axis event was sent.
- [`WlSeat`](../wl_seat.cpp) hardcodes `pointer | keyboard | touch` capabilities (`TODO`). `ListenerList` is keyed by `void*` client and `shared_ptr`-held so lists outlive `WlSeat` when client device resources are destroyed later (`for_each` iterates the vector directly without copying). [`WaylandInputDispatcher`](../wayland_input_dispatcher.cpp) routes pointer, touch, and `miroil::dispatch_input_event()` key events per scene surface; normal keyboard events go through `WlSeat::KeyboardObserver` and [`KeyboardHelper`](../keyboard_helper.cpp) (ignores `mir_keyboard_action_repeat`, suppresses unchanged post-`enter` `modifiers`).
- `ConsumedKeyTracker` keys by scancode across devices: once an input trigger consumes a key-down, matching repeats and key-ups are consumed; any unconsumed key-up still forwards to clients even if `handled` is set on release.

## Clipboard, drag-and-drop, and text input

- [`WlDataDevice`](../wl_data_device.cpp) and [`PrimarySelectionDeviceV1`](../primary_selection_v1.cpp) gate selection offers on `WlSeat::FocusListener` keyboard focus; [`DataControlDeviceV1`](../data_control_v1.cpp) observes both clipboards unfocused (suppresses self-echo via `our_source`/`our_primary_source`, registers observers without `wayland_executor`). `WlDataDevice::start_drag()` redirects `PointerEventDispatcher` away from `WlPointer` for drag lifetime and creates an overlay `DragIconSurface`.
- [`TextInputV1`](../text_input_v1.cpp), [`TextInputV2`](../text_input_v2.cpp), [`TextInputV3`](../text_input_v3.cpp), [`InputMethodV1`](../input_method_v1.cpp), [`InputMethodV2`](../input_method_v2.cpp) bridge via `scene::TextInputHub`, each capping `commit`/`done` serial-to-`TextInputStateSerial` history at 10. `TextInputV3` synthesizes key events for `InputMethodV1` keysyms via per-instance `VirtualInputDevice`; `InputPanelSurfaceV1` toggles `mir_window_state_hidden`/`attached` and updates `exclusive_rect` from `get_input_region()[0]` (or `input_bounds()` if empty); `InputMethodGrabKeyboardV2` prepends an `EventFilter` onto `CompositeEventFilter` consuming all key and keyboard-resync events.

## Screencopy, capture, and foreign buffers

- [`WlrScreencopyManagerV1`](../wlr_screencopy_v1.cpp) matches damage `Area`s by `FrameParams::operator==` (excluding `overlay_cursor`), lazily creates scene change notifier on first `copy_with_damage`, clears `areas` when `areas.size() > 100`, never sends `Flags::y_invert` (renderer inverts during `set_output_transform`), requires exact-size/stride SHM `argb8888`, raises `already_used` on second `copy`/`copy_with_damage`.
- [`ExtImageCopyCaptureSessionV1`](../ext_image_capture_v1.cpp) supports output, `ext_foreign_toplevel_handle_v1`, and pointer-cursor sources, enforces one active frame (`duplicate_frame`), requires SHM `argb8888` matching `buffer_size` (`failed(buffer_constraints)`, not protocol error). [`ExtForeignBufferSessionV1`](../ext_foreign_buffer_v1.cpp) uses zero-copy `acquire_content()` for any single-renderable toplevel source (dropping `src_bounds()`/`screen_position()`; output/cursor backends return `nullptr`) before falling back to a 4-buffer `argb8888` software-compositing pool.

## Decorations and dialogs

- [`XdgDecorationUnstableV1`](../xdg_decoration_unstable_v1.cpp) shares `ToplevelsWithDecorations` across manager bindings (rebinding cannot bypass `already_constructed` or lose retained mode). Entries outlive decoration objects across all versions (only `unconfigured_buffer` attach/has_buffer checks gate on `< v2`); committing while `!live` clears retained mode; initial `configure` sent only on `set_mode`/`unset_mode`; orphaned destruction only logs (issue #3452).
- [`ServerDecorationManager`](../server_decoration_manager.cpp) tracks duplicates per manager binding, sends initial `mode` from `DecorationStrategy` on construction, echoes client `request_mode` without re-consulting `DecorationStrategy`.
- [`XdgDialogV1`](../xdg_dialog_v1.cpp) tracks `ToplevelsWithDialogs` per manager binding; `set_modal` records `pending_type` and `modal_applied_by_us`, `unset_modal` restores prior type only while `modal_applied_by_us` and `pending_type == dialog`.

## Activation

- [`XdgActivationV1`](../xdg_activation_v1.cpp) calls `TokenAuthority::revoke_all_tokens()` on key-down and `unfocused()` (alongside `TokenAuthority`'s 3 s `MainLoop` expiry); `focused(session)` revokes only `pending_tokens` not from the newly focused session (leaving externally issued tokens valid). Because `WlSeat::KeyboardObserver` registers before `XdgActivationV1::KeyboardObserver`, a keyboard [`InputTriggerRegistry`](../input_trigger_registry.cpp) key-down issues an `ActionGroup` token that `XdgActivationV1` immediately revokes on the same key-down.
- Non-focused sessions get a bogus token (`SessionListener::focused_session` unguarded across threads; `pending_tokens` mutex-guarded). `activate()` revokes synchronously and enqueues `shell->raise_surface()` on `MainLoop` (token data may be null for externally issued tokens; queued lambda captures raw `surface`/`client`/`seat` pointers).

## Viewporter and output

- [`WpViewporter`](../wp_viewporter.cpp) mutates `Viewport` state immediately (not double-buffered in `WlSurfaceState`). `set_source(-1,-1,-1,-1)` unsets cropping only; `set_destination(-1,-1)` unsets scaling only; `associate_viewport` rejects surfaces with a current or pending viewport. `resolve_viewport()` multiplies by `scale` without buffer transform (cropping, `out_of_buffer`, and inferred logical size can be wrong for non-identity transforms).
- [`XdgOutputManagerV1`](../xdg_output_v1.cpp) snapshots `geometry_scale` per client at creation, computes logical position/size as `extents * scale`, sends `name` once on v2+ (never `description`), `xdg_output.done` on `< v3`, `wl_output.done` on v3+ only if bound `wl_output` is v2+. [`OutputGlobal::bind()`](../output_manager.cpp) invokes `output_config_changed` across all existing listeners on that output while sending `wl_output.done` only on the newly bound instance.
- [`OutputManager::handle_configuration_change()`](../output_manager.cpp) keys `OutputGlobal`s by `DisplayConfigurationOutputId` and ensures every global corresponds to a valid, `used` output.
