# Salvia 360 Direct-Handoff Bridge (`salvia-bridge/`)

This directory holds the **Direct Handoff Launcher** specification and Phase 2 minimal patches for [Salvia 360](https://github.com/superrsonic/Salvia) (the 40-console RetroArch/libretro backend used by 360Central).

Instead of embedding 40 libretro cores directly into `360Central.xex`, `360Central.xex` writes a tiny handoff file and launches `Salvia.xex` via `XLaunchNewImage()`. Salvia immediately boots the requested core + ROM and returns to `360Central.xex` on exit.

## Handoff File Path

`Apps/Salvia/salvia_handoff.json` on the same mounted volume as Salvia (e.g. `Usb0:\Apps\Salvia\salvia_handoff.json` or `Hdd1:\Apps\Salvia\salvia_handoff.json`).

## Handoff Schema (`v1`)

```json
{
  "version": 1,
  "console_key": "snes",
  "core": "snes9x_libretro_x360.xex",
  "rom_path": "Usb0:\\Apps\\Salvia\\roms\\snes\\Super Metroid (USA).sfc",
  "return_xex": "Usb0:\\Apps\\360Central\\360Central.xex",
  "timestamp_utc": 1735689600,
  "auto_consume": true
}
```

### Field Notes
- `console_key`: Canonical key from `shared/consoles.json` (e.g., `nes`, `snes`, `n64`, `gba`, `ps1`, `arcade`).
- `core`: Optional explicit libretro core `.xex` filename inside `Apps/Salvia/cores/`. If omitted or empty, Salvia resolves its default core for `console_key`.
- `rom_path`: Full Xbox 360 device path to the ROM file.
- `return_xex`: Full Xbox 360 device path back to `360Central.xex`.
- `auto_consume`: When `true` (default), Salvia **deletes `salvia_handoff.json` before loading the ROM** to prevent an infinite crash loop if a corrupt ROM crashes the emulator.

## Lifecycle Flow

1. User presses **A** on a retro title inside `360Central.xex`.
2. `360Central.xex` writes `Apps/Salvia/salvia_handoff.json` atomically.
3. `360Central.xex` calls `XLaunchNewImage("Usb0:\\Apps\\Salvia\\Salvia.xex", 0)`.
4. On boot, patched `Salvia.xex` checks for `salvia_handoff.json`:
   - If absent: boots Salvia's normal UI.
   - If present: parses JSON, deletes `salvia_handoff.json` immediately (`auto_consume`), loads the core + `rom_path`, and skips Salvia's menu.
5. When the user exits the game (`Quit RetroArch` / exit combo), Salvia calls `XLaunchNewImage(return_xex, 0)` so the console returns seamlessly to `360Central.xex`.

## Fallback Mode (Unpatched Stock Salvia)

If a user has stock/unpatched `Salvia.xex`, `360Central.xex` still writes `salvia_handoff.json` (harmlessly ignored) and launches `Salvia.xex`, which opens Salvia's built-in menu normally.

## Implementation Timeline
- **Phase 0 (Current):** Contract documented here; `shared/consoles.json` defines every console's `salvia_dir` and supported extensions.
- **Phase 2:** Add `salvia-handoff.patch` and build notes for patching Salvia's startup and exit handlers, plus automated packaging into Drive Builder.
