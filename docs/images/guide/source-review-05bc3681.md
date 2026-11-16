# Graphics image source review: 05bc3681

Reviewed 2026-11-15. Audio topic `05bc368136f26c9a8ad0f34ccc7e5d7e11b979ff` is rebased onto main
`a0be15b318936245b80bbf57286826af9c549152`. Retain the canonical Graphics image captured on `ca70a6b8`:
its caption, captured-source revision and image hash continue to identify the actual capture.

Four of the 63 compiler-recorded UI inputs changed since that capture:

- `vk_api.h` adds the transition-autosave option enum; callback layout remains the audio topic's API 24.
- `vk_internal.h` adds a page-table diagnostics declaration, without changing menu drawing.
- `vk_menu.h` adds the default-on transition-autosave value and accessor.
- `vk_menu.cpp` adds Debug-only autosave controls, warning and quick-menu dispatch. The rebase preserves those
  controls alongside the audio selector's forced-override guard and periodic output refresh, before text-input dispatch.

The recorded Graphics rows, defaults, labels, help, dimensions and drawing are unchanged. No new Graphics capture
is required for these changes. The previously inspected Audio pair also remains a valid illustration of this feature's
visible delta: the added Output device row, renamed Speaker layout and moved Microphone. Its before/after captions
must continue to name main `3dec7681` and topic `ca70a6b8`, rather than imply a new capture from this rebase.

The original [capture review](source-review-ca70a6b8.md) records synthetic software-rendered conditions and the
three separately fingerprinted fixture stand-ins. Reviewed-source hashes advance; captured-source and fixture
provenance do not. Live playback validation and rendered website checks are separate evidence. External Launcher
source status is unchanged.
