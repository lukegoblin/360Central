# Salvia 360 Direct-Handoff Bridge (`salvia-bridge/`)

This directory implements the **Direct Handoff Launcher** bridge for [Salvia 360 (`danibiker/Salvia`)](https://github.com/danibiker/Salvia) — the 40-console libretro backend used by 360Central Dashboard (`360Central.xex`).

Instead of duplicating 40 libretro cores inside `360Central.xex`, `360Central.xex` writes an atomic handoff file and launches `Salvia.xex` via `XLaunchNewImage()`. Patched Salvia boots straight into gameplay (with CRT shaders, saves, cheats, and RetroAchievements intact) and returns directly to `360Central.xex` on Quit Game — restoring focus onto the exact game card you just played.

---

## Directory Contents

| File | Purpose |
|---|---|
| `direct_boot.patch` | Unified diff against `danibiker/Salvia` adding the Direct-Boot handoff module and startup/exit lifecycle hooks. |
| `src/salvia_direct_boot.h` & `.cpp` | Standalone C++98 / VS2010 / Xbox 360 XDK reference implementation (unit-tested directly on host and mirrored byte-for-byte in `direct_boot.patch`). |
| `scripts/package_salvia_bridge.py` | Validates a compiled patched `Salvia.xex` (XEX2 header + `C360_SALVIA_DIRECT_BOOT_V1` marker), embeds `salvia_bridge.json`, and builds `Salvia-DirectBoot-Xbox360.zip` for Drive Builder. |

---

## Handoff Contract (`v1`)

### 1. Outbound Handoff: `Apps/Salvia/salvia_handoff.json`
Written atomically (`*.tmp` → rename) by `360Central.xex` (`xbox360-dash/src/launcher/salvia_handoff.cpp`) before calling `XLaunchNewImage("Usb0:\\Apps\\Salvia\\Salvia.xex", 0)`.

```json
{
  "version": 1,
  "console_key": "n64",
  "salvia_folder": "n64",
  "core": "mupen64plus_next_libretro",
  "rom_path": "Usb0:\\Apps\\Salvia\\roms\\n64\\Super Mario 64 (USA).z64",
  "return_xex": "Usb0:\\Apps\\360Central\\360Central.xex",
  "return_item_id": "salvia:n64:Super Mario 64 (USA).z64",
  "auto_resume_state": false,
  "auto_consume": true,
  "created_unix": 1796337000,
  "timestamp_utc": 1796337000
}
```

### 2. Return State: `Apps/360Central/salvia_return.json`
Written atomically by patched `Salvia.xex` right before calling `XLaunchNewImage(return_xex, 0)` on Quit Game (or core load error). `360Central.xex` consumes and deletes this file on boot to restore selection focus directly onto `return_item_id` and show a session toast.

```json
{
  "version": 1,
  "return_item_id": "salvia:n64:Super Mario 64 (USA).z64",
  "console_key": "n64",
  "rom_path": "Usb0:\\Apps\\Salvia\\roms\\n64\\Super Mario 64 (USA).z64",
  "exit_reason": "user_quit",
  "play_seconds": 742,
  "direct_boot_version": 1,
  "returned_unix": 1796337742
}
```

### 3. Capability Manifest & Binary Marker
- **Binary marker:** Patched `Salvia.xex` anchors `"C360_SALVIA_DIRECT_BOOT_V1"` in `.rdata`.
- **Manifest file:** `Apps/Salvia/salvia_bridge.json`:
  ```json
  {
    "direct_boot": true,
    "bridge_version": 1,
    "protocol": "salvia_handoff_v1",
    "signature": "C360_SALVIA_DIRECT_BOOT_V1"
  }
  ```

---

## Crash-Loop Safety & Stock Salvia Fallback

1. **Zero boot-loop guarantee:** When `auto_consume` is `true` (default), patched Salvia **deletes `salvia_handoff.json` before loading the libretro core or ROM**. If a bad ROM crashes the console, rebooting returns straight to `360Central.xex`.
2. **Startup stale-handoff cleanup:** On every boot, `360Central.xex` also cleans up any leftover `Apps/Salvia/salvia_handoff.json`.
3. **Graceful stock fallback:** If an unpatched upstream `Salvia.xex` is installed:
   - `360Central.xex` detects `Stock Salvia (Menu Mode)` (missing binary marker + manifest).
   - Pressing **A** on a retro ROM still launches `Salvia.xex` cleanly into Salvia's built-in menu (never blocking gameplay).
   - The Detail Sheet and Quick Menu clearly note that installing the Direct-Boot Salvia build enables zero-menu 1-click ROM launching.

---

## Patching & Packaging `danibiker/Salvia`

1. Clone `https://github.com/danibiker/Salvia` on a Windows PC with VS2010 + Xbox 360 SDK (`%XEDK%`).
2. Apply the Direct-Boot patch cleanly to your Salvia checkout:
   ```bash
   git apply /path/to/360Central/salvia-bridge/direct_boot.patch
   ```
   This adds `src/salvia_direct_boot.h`, `src/salvia_direct_boot.cpp`, and `src/salvia_direct_boot_hooks.inl` with zero conflicts across upstream revisions.
3. Add `src/salvia_direct_boot.h` and `src/salvia_direct_boot.cpp` to your Salvia VS2010 project, `#include "salvia_direct_boot_hooks.inl"` in Salvia's main entrypoint, and call the two lifecycle hooks:
   - **Startup (before rendering Salvia's menu):** `Salvia_TryDirectBootFrom360Central(salvia_root_dir, load_core_and_rom_cb)`
   - **Quit Game / Exit handler (after flushing SRAM saves):** `Salvia_OnGameExitTo360Central("user_quit")`
4. Build `Salvia.xex` (`Release | Xbox 360`), then package it for 360Central Drive Builder:
   ```bash
   python3 salvia-bridge/scripts/package_salvia_bridge.py \
     --xex path/to/Salvia.xex \
     --base-zip path/to/upstream-Salvia-360.zip
   ```
   This validates the XEX2 header + `C360_SALVIA_DIRECT_BOOT_V1` marker and writes:
   - `dist/Salvia-DirectBoot-Xbox360.zip`
   - `cache/packages/Salvia-DirectBoot-Xbox360-local.zip` (auto-detected by Drive Builder!)

## Upstream PR Notes
`salvia_direct_boot.h/.cpp` has zero external dependencies (C++98/VS2010-clean), does not alter Salvia's normal menu flow when `salvia_handoff.json` is absent, and is designed so it can be contributed cleanly upstream to `danibiker/Salvia`.
