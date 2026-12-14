# Local patches to minigamepad.h

All marked with `MacroEngine patch` in the source. Found while testing a DualSense on macOS.

1. `mg_gamepads_free`: the release loop followed `cur->prev` after `mg_gamepad_release` had moved the pad
   to the free list, so it never terminated when a pad was connected (app hung on quit). Now re-reads
   `list.cur` each iteration. Affects every platform.
2. macOS `device_added`: `gamepad->src.device` was never set, so the value callback rejected every
   event (pad "connected" but no input).
3. macOS button/axis lookup: SDL mappings use 0-based button indices (HID usage 1 = b0) and axis
   indices in usage order X..Rz = a0..a5; upstream indexed by raw usage (off by one for buttons,
   always "unknown" for axes, falling back to a generic layout that swaps triggers and right stick on
   PlayStation pads). Mapped triggers now start at -1 (released) instead of 0 (half pressed).
4. macOS shutdown: unregister callbacks, unschedule and close the HID manager before releasing it.

- 7 Dec 2026: `#include <windows.h>` before `<xinput.h>` in the Windows section; MSVC stops with "No Target Architecture" otherwise (MinGW didn't mind).
