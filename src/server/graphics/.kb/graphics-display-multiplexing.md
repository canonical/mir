# Preface

Multiplexing multiple platform displays into one `Display`: initial policy, composite output identity, apply/rollback, observer fan-out, and cursor selection.

IMPORTANT: Read the `.kb/agents.md` file.


# Concepts

## Initial policy and fan-out

[`MultiplexingDisplay`](../multiplexing_display.cpp) ctor fetches `configuration()`, runs `initial_configuration_policy->apply_to()` and `confirm()`, then calls `configure()`. [`the_display_configuration_policy()`](../default_configuration.cpp) defaults to [`CloneDisplayConfigurationPolicy`](../default_display_configuration_policy.cpp) (selects opaque pixel format; leaves disconnected/modeless outputs at `mir_power_mode_on`, unlike [`SideBySideDisplayConfigurationPolicy`](../default_display_configuration_policy.cpp) and [`SingleDisplayConfigurationPolicy`](../default_display_configuration_policy.cpp), which set unused outputs to `mir_power_mode_off`).

`register_configuration_change_handler()`, `pause()`, `resume()`: delegate to each component `Display` without deduplication or rollback.

## Composite output identity

[`CompositeDisplayConfiguration`](../multiplexing_display.cpp) synthesizes `DisplayConfigurationOutputId` sequentially from 1, sets `card_id` to 0-based component index, rewrites names via `name_for_output()` as `type-perTypeCount` (`card_id == 0`) or `type-card-perTypeCount` (`card_id != 0`), 1-based per `(card_id, type)`.

## Mutable output iteration

`UserDisplayConfigurationOutput` exposes mutable refs into `CompositeDisplayConfiguration`'s `backing_store` for 13 fields; mutable `for_each_output()` copies only 11 back to component `DisplayConfiguration` (`used`, `top_left`, `current_mode_index`, `current_format`, `power_mode`, `orientation`, `scale`, `form_factor`, `gamma`, `custom_logical_size`, `custom_attribute`), omitting `logical_group_id` and `subpixel_arrangement` (mutations to those two do not reach components or survive `clone()`). Unknown ID lookups throw `std::out_of_range`; `index_for_id()` matches components by pointer identity.

## Apply and rollback

`configure()` and [`apply_if_configuration_preserves_display_buffers()`](../multiplexing_display.cpp) both `dynamic_cast<CompositeDisplayConfiguration const&>(conf)`. `configure()` applies sequentially with no rollback. `apply_if_configuration_preserves_display_buffers()` stops at first component returning `false`, skips reverting it, reverts prior components in reverse order against a pre-apply snapshot, and throws `IncompleteConfigurationApplied` if any revert returns `false`.

## Observer multiplexer

[`DisplayConfigurationObserverMultiplexer`](../display_configuration_observer_multiplexer.cpp) replays `initial_configuration` on both `register_interest()` and `register_early_observer()` if `current_config` is cached. Only `initial_configuration()` and `configuration_applied()` update `current_config`; `initial_configuration()` holds `mutex` across dispatch, whereas `configuration_applied()` updates `current_config` under `mutex` and dispatches unlocked. [`the_display_configuration_observer()`](../default_configuration.cpp) and `the_display_configuration_observer_registrar()` share one cached singleton.

## Cursor selection

[`the_cursor()`](../default_configuration.cpp) picks [`NullCursor`](../null_cursor.h) for `null`, else `Display::create_hardware_cursor()` unless `--cursor=software`, falling back to [`SoftwareCursor`](../software_cursor.cpp). Before `wrap_cursor()`, `the_cursor()` calls `show(the_default_cursor_image())`, seeding `current_cursor_image` (required because `SoftwareCursor::scale()` unconditionally calls `show(current_cursor_image)` and dereferences it).

`MultiplexingDisplay::create_hardware_cursor()` requires every component `Display` to return non-null (catches exceptions or null to return `nullptr` globally). [`MultiplexingCursor`](../multiplexing_hw_cursor.cpp) fans `show()`, `hide()`, `move_to()`, `scale()` to all platform cursors, but delegates `renderable()` and `needs_compositing()` only to `platform_cursors[0]`.

[`SoftwareCursor`](../software_cursor.cpp) throws `std::logic_error` on zero-sized images, uploads to `argb_8888` software buffer, scales logical size and hotspot by `current_scale`, and shifts renderable position by `old_hotspot - new_hotspot` when hotspot or scale changes.
