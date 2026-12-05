# 360Central Xbox 360 Dashboard — Build & Developer Guide (`xbox360-dash/`)

This directory contains the native C++ Xbox 360 dashboard (`360Central.xex`) built with the official Microsoft Xbox 360 SDK (**XDK**) and **Visual Studio 2010**.

> **Legal / Repository Hygiene Notice:** No proprietary Microsoft XDK headers, libraries, or binaries are stored in this repository. Only original C++ source code, project files, and open-source build scripts are committed. You must supply your own local XDK installation via `%XEDK%`.

---

## Prerequisites (Windows — Local XDK Build)

1. **Visual Studio 2010** (with Visual C++ 2010 & `.NET Framework 4.0` MSBuild at `C:\Windows\Microsoft.NET\Framework\v4.0.30319\MSBuild.exe`).
2. **Microsoft Xbox 360 SDK (XDK)** installed with the `XEDK` environment variable set (typically `C:\Program Files (x86)\Microsoft Xbox 360 SDK`).
   - Required tools under `%XEDK%`:
     - `%XEDK%\bin\win32\imagexex.exe`
     - `%XEDK%\include\xbox\xtl.h`
     - Xbox 360 MSBuild platform extensions registered with VS2010.
3. **Python 3.10+** (used by `scripts/package_dash.py` to validate the XEX2 header and assemble `360Central-Xbox360.zip`).

---

## Option 1: One-Click Build from 360Central Desktop App (Windows)

1. Open **360Central** on Windows and navigate to **Drive Builder → Advanced**.
2. Open **360Central Xbox 360 Dashboard (XDK Build & Deploy)**.
3. Confirm the toolchain badge reads **XDK Ready** (shows detected `%XEDK%` & `MSBuild.exe`).
4. Click **Build `360Central.xex`** to compile and package `cache/packages/360Central-Xbox360-local.zip`.
5. Click **Deploy to Drive** to install `Apps/360Central/` onto your USB/HDD (or active FTP target) without touching existing games or ROMs.

---

## Option 2: Command-Line Build (PowerShell)

```powershell
# Release build (default) + package into dist\360Central-Xbox360.zip
.\xbox360-dash\scripts\build_xex.ps1

# Debug build
.\xbox360-dash\scripts\build_xex.ps1 -Configuration Debug

# Custom XEDK path override
.\xbox360-dash\scripts\build_xex.ps1 -XedkDir "C:\Program Files (x86)\Microsoft Xbox 360 SDK"
```

---

## Option 3: Visual Studio 2010 IDE

1. Open `xbox360-dash\360CentralDash.sln` in Visual Studio 2010 (includes both `360CentralDash` and the optional resident `360CentralPlugin` Guide/Bluetooth-audio plugin).
2. Select **`Release | Xbox 360`** (or **`Debug | Xbox 360`**).
3. Build Solution (`F7`). Outputs are written to `xbox360-dash\Xbox 360\Release\360Central.xex` and `xbox360-plugin\Xbox 360\Release\360CentralPlugin.xex`.
4. Package for deployment:
   ```powershell
   python xbox360-dash\scripts\package_dash.py `
     --xex "xbox360-dash\Xbox 360\Release\360Central.xex" `
     --plugin-xex "xbox360-plugin\Xbox 360\Release\360CentralPlugin.xex"
   ```

---

## macOS Notes

Microsoft's Xbox 360 XDK compiler (`cl.exe` / `link.exe` / `imagexex.exe` / MSBuild) is Windows-only:
- **Recommended for macOS users:** Install the prebuilt `360Central-Xbox360.zip` release directly inside **360Central** on macOS (zero SDK needed).
- **For macOS developers building from source:** Build `360Central.xex` inside a Windows VM (Parallels / VMware Fusion / UTM) or on a Windows PC on your LAN, then select the resulting `.zip`/`.xex` in Drive Builder's local override picker.

---

## Dashboard Quick Controls (Hardware & Xenia)

- **LB / RB:** Switch category filters (All, Xbox 360, XBLA, OG Xbox, Salvia Retro, Favorites, Recent).
- **A Button:** Launch game (direct-boots Salvia ROMs via `salvia_handoff.json`; multi-disc picker for multi-disc titles).
- **Y Button:** Open Game Details (Title Updates, DLC, Trainers/Cheats, Multi-Disc, LiNK System Link).
- **Start:** Open Quick Menu (Library Rescan, Cover Scraper, File Manager, Built-in FTP & SMC Fan Control, DashLaunch & Live Blocking Editor, Themes, PC Companion / Discover, Audio Bluetooth Bridge & Video Stream).
- **Back:** Toggle Grid / List view or return from overlays.
