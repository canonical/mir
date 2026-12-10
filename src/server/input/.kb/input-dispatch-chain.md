# Preface

This file describes how input events flow from platform devices through the dispatcher chain to the scene. It explains the invariants that each dispatcher enforces. Read it before changing event routing, key repeat, filters, or input timestamps.

IMPORTANT: Read the `.kb/agents.md` file.


# Laws

## §1 - Fixed chain order

In the default configuration, events enter at `KeyRepeatDispatcher` and pass through `KeyboardResyncDispatcher` → `IdlePokingDispatcher` → `EventFilterChainDispatcher` → `SurfaceInputDispatcher`. Each wrapper forwards to its `next_dispatcher`.

## §2 - Device removal reaches key repeat

`KeyRepeatDispatcher` must be registered with the device hub, or removed devices keep repeating keys forever (lp:1675357).


# Concepts

## Chain construction

[`the_input_dispatcher()`](../default_configuration.cpp) builds the chain inside-out: `IdlePokingDispatcher` wraps the event filter chain, `KeyboardResyncDispatcher` wraps that, and `KeyRepeatDispatcher` wraps the resync dispatcher. `EventFilterChainDispatcher` wraps `the_surface_input_dispatcher()`.

`start()` and `stop()` forward down the chain. [`EventFilterChainDispatcher`](../event_filter_chain_dispatcher.cpp) also implements `CompositeEventFilter`. Filters are held as `weak_ptr` references, and expired entries reached before a consuming filter are pruned during `handle()`. A filter that returns `true` consumes the event and ends traversal. Filters run under `filter_guard`, a non-recursive mutex, so a filter must not call `append()` or `prepend()`.

Synthesized repeat events enter at `KeyboardResyncDispatcher`, and the resync event enters at `IdlePokingDispatcher`.

## Key repeat

[`KeyRepeatDispatcher`](../key_repeat_dispatcher.cpp) uses a 500 ms timeout before the first repeat and a 50 ms delay between repeats (set in [`default_configuration.cpp`](../default_configuration.cpp)).

- Meta or modifier keys (`is_meta_key`) never auto-repeat. Pressing one cancels any pending repeat for that device.
- Repeat state is per device in `repeat_state_by_device`. `set_alarm_for_device()` swaps the alarm under `repeat_state_mutex` and resets the old alarm outside the lock.
- `remove_device()` erases the device's state (the alarm destructor cancels it) and clears `touch_button_device` if it matches.
- The device named `"mtk-tpd"` is hardcoded as the touch-button device. The system checks it only when `disable_repeat_on_touchscreen` is true, which the default configuration passes as `false`.
- [`the_default_input_device_hub()`](../default_configuration.cpp) calls `set_input_device_hub()` when `the_input_dispatcher()` is a `KeyRepeatDispatcher`, so removals reach the dispatcher (lp:1675357).

## Idle poking and keyboard resync

[`IdlePokingDispatcher`](../idle_poking_dispatcher.cpp) forwards the event first, then calls `idle_hub->poke()` for key, pointer, and touch events (not resync events).

[`KeyboardResyncDispatcher`](../keyboard_resync_dispatcher.cpp) forwards `start()`, then dispatches a `MirKeyboardResyncEvent` down the chain.

## Filters and options

The VT filter is installed unless the `vt-switching` option is false (it defaults to true). If the VT switcher cannot be created, the chain starts with no filters.

Touchspots are disabled by default. The `enable-touchspots` option (`MIR_SERVER_ENABLE_TOUCHSPOTS` in the environment) enables them at startup; `TouchVisualizer::enable()`/`disable()` can toggle them at runtime.

## Timestamp calibration

[`DefaultEventBuilder::calibrate_timestamp()`](../default_event_builder.cpp) trusts a source timestamp only if it is not in the future and within the last 10 s of `clock->now()` (assuming `CLOCK_MONOTONIC`). Otherwise it substitutes `now`.

## Input manager threading

[`DefaultInputManager`](../default_input_manager.cpp) runs platform `start()` and `stop()` on the `"Mir/Input Reader"` `ThreadedDispatcher` through an `ActionQueue`. Entry transitions use a CAS state machine (`stopped`/`starting`/`started`/`stopping`) with `on_unwind` guards; the final transitions to `stopped` are plain atomic stores. The guards check state because of the GCC bug 62258 `uncaught_exception()` workaround.
