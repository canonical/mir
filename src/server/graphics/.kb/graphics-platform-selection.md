# Preface

Startup probing and selection of graphics platform DSOs (display, rendering, buffer-allocating renderer) and determinism invariants.

IMPORTANT: Read the `.kb/agents.md` file.


# Laws

## §1 - Deterministic ordering

- [`select_display_modules()`](../platform_probe.cpp) sorts graphics DSOs by `dladdr` pathname (`dli_fname`) in reverse alphabetical order before probing (`x11` precedes `wayland`). Equal support levels go to first seen.
- Rendering selection probes [`libraries_for_path()`](../../../common/sharedlibrary/shared_library_prober.cpp) without pathname sorting; `select_libraries_for_path()` sorts only by descending trailing `.so.<N>` integer, leaving equal-versioned/unversioned DSOs in unspecified order (unstable `std::sort` over `directory_iterator` order).
- [`select_platforms_from_list()`](../platform_probe.cpp) (display; rendering's copy is in [`default_configuration.cpp`](../default_configuration.cpp)) iterates the DSO list, not the user's comma-separated list: manual probe order follows DSO scan order; throws `std::runtime_error` if any requested name is missing.

## §2 - At most one nested platform

- Automatic selection: platforms without `udev::Device` are nested; only the single highest-rated one (`> probe::unsupported`) is kept. Manual list bypasses [`modules_for_device()`](../platform_probe.cpp) and may retain multiple deviceless platforms.

## §3 - Virtual is opt-in

- `mir:virtual` is excluded from normal display selection and appended only if a final reprobe reports a front device with `>= probe::supported`. Manually listed `mir:virtual` still runs in the manual loop for diagnostics: with `--virtual-output`, probe returns `supported` (suppresses warning), loop skips adding (`platform != virtual_platform`), final reprobe appends once; without `--virtual-output`, probe returns empty (logs try-anyway warning, adds nothing in either step).


# Concepts

## Selection pipeline

[`select_display_modules()`](../platform_probe.cpp) enumerates `platform_path` (`std::runtime_error` if empty), erases DSOs lacking `describe_graphics_module`, sorts (§1), then probes manual list or calls [`display_modules_for_device()`](../platform_probe.cpp).

[`modules_for_device()`](../platform_probe.cpp) swallows per-module `std::runtime_error`, keeps first platform claiming each hardware device (`> probe::unsupported`), replaces only on strictly higher `support_level`. Deduplication via [`is_same_device()`](../platform_probe.cpp): exact `udev::Device` `devpath` equality; null device equals nothing. Throws `std::runtime_error` if neither hardware nor nested candidates survive.

## Support levels and type preference

[`probe::Result`](../../../../include/platform/mir/graphics/platform.h) is `uint32_t`. [`modules_for_device()`](../platform_probe.cpp) ignores `unsupported` (0), prunes hardware `<= probe::dummy` (1) only when at least one hardware claim exceeds `dummy` (if all `dummy`, all kept).

[`display_modules_for_device()`](../platform_probe.cpp) passes `TypePreference::prefer_nested`: `best_nested` overrides non-empty hardware only if `>= probe::supported` (128); any `best_nested > unsupported` wins when hardware is empty. [`rendering_modules_for_device()`](../platform_probe.cpp) checks `is_graphics_module` per DSO and passes `prefer_hardware` (any non-empty hardware list, including `dummy`-only, beats `best_nested`).

## Manual selection

Manual display ([`select_display_modules()`](../platform_probe.cpp)): appends devices `>= probe::supported` (skipping `mir:virtual`, §3); if none `>= supported`, logs warning and appends all returned `SupportedDevice` entries.

Manual rendering ([`the_rendering_platforms()`](../default_configuration.cpp)): appends every returned `SupportedDevice` unconditionally (including `< supported` and `unsupported`); `>= probe::supported` only suppresses the warning.

## Platform instantiation and renderer selection

[`the_display_platforms()`](../default_configuration.cpp) and [`the_rendering_platforms()`](../default_configuration.cpp) instantiate in order; if a ctor throws mid-loop, they format into local `error_report` via `mir::report_exception()`, stop remaining entries, and succeed with the created prefix (silently discarding `error_report` unless none succeeded, then throwing `std::runtime_error(error_report)`).

`the_rendering_platforms()` groups platforms by module name in a `std::multimap`, moving `mir:egl-generic` to the end. [`the_buffer_allocator()`](../default_configuration.cpp) narrows to the first `MIR_PIN_COMPOSITING_TO` match (`devnode` for hardware, module name for deviceless; warns and falls back to all if unmatched), then calls [`select_buffer_allocating_renderer()`](../platform_probe.cpp): acquires `GLRenderingProvider` per candidate, scores `suitability_for_display(sink)` across all `DisplaySink`s, filters to candidates with fewest `== probe::unsupported` sinks, picks first maximizing `>= probe::best` sinks.

## Input stack coupling

[`the_display_platforms()`](../default_configuration.cpp) and [`the_rendering_platforms()`](../default_configuration.cpp) append loaded `SharedLibrary` handles to `platform_libraries`, later scanned by [`the_input_manager()`](../../input/default_configuration.cpp) for input platforms (`TODO`).
