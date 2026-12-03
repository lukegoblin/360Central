# 360Central

![Python](https://img.shields.io/badge/Python-3.10%2B-3776AB?logo=python&logoColor=white)
![Flask](https://img.shields.io/badge/Flask-3.0%2B-000000?logo=flask&logoColor=white)
![Platform](https://img.shields.io/badge/Platform-Windows%20%7C%20Linux%20%7C%20macOS-3fb950)
![Xbox 360](https://img.shields.io/badge/Xbox%20360-Aurora%20%2B%20Salvia-107C10)

**360Central** is an all-in-one local web application for discovering, converting, organizing, and deploying **Xbox 360 (GOD)**, **Original Xbox**, and **[Salvia 360](https://github.com/danibiker/Salvia)** retro game libraries onto a playable USB drive, external HDD, or an [Aurora Dashboard](https://consolemods.org/wiki/Xbox_360:Aurora) console over FTP.

---

## Highlights

| Workspace | What It Does |
|-----------|--------------|
| **Discover & Side-Docked Download** | Search [Internet Archive](https://archive.org) across 42 systems (Games, Packs, or All), lazy-load and filter huge romsets, and click the floating right-side **Download** button to pick **Auto-Sort**, **Downloads**, or any specific console right before downloading. |
| **FAT32-Safe Deep Processing** | Downloads stage on your host SSD first (preventing FAT32 4 GB `"File too large"` errors on Xbox 360 ISOs and multi-disc PS1 packs), inspect binary headers + nested folders/zips for deep Auto-Sort, convert Xbox 360 ISOs to GOD in `Games Xbox360`, extract Xbox OG ISOs to `Games Xbox`, validate every Salvia core against its exact readable extensions, fix `.cue` paths, and clean up incompatible files with a summary popup. |
| **Download Queue** | Dedicated **Queue** workspace (accessible from the **360Central** title dropdown or header pill) showing every active, queued, paused, completed, and failed download with global & per-item **Pause / Resume** (HTTP Range mid-file resume), **Retry**, **Remove**, and **Clear Finished** controls. |
| **Zero-Lag Unified Library** | Single searchable viewer for installed Xbox 360 GOD/XBLA/DLC/TU, Original Xbox, Salvia ROMs (including nested cores like `fbneo/neocd`, `fbneo/megadrive`, and `mame2003/roms`), and `Downloads`. Covers, STFS icons, title screens, and gameplay snaps download in a non-blocking background worker pool (`XboxUnity` + GitHub Raw CDN / Libretro fuzzy index) with a **Reload Covers** button. |
| **Import** | Batch-convert and deploy local `.iso`, `.iso.gz`, `.zip`, `.7z`, GOD folders, Original Xbox folders, XBLA, DLC, disc-embedded DLC, and Title Updates to USB/HDD or Aurora FTP. |
| **Drive Builder** | Format a secondary USB/HDD to **FAT32** (including >32 GB drives), install **BadBuilder**-style exploit payloads (**ABadAvatar 1.3** / **BadUpdate** + **XeUnshackle** / **FreeMyXe**), **Aurora** (`Apps/Aurora`), **Salvia 360** (`Apps/Salvia` + all 40 `roms/<console>` folders), **XeXMenu**, `launch.ini`, v4 `.txbm`, and **Original Xbox `HddX`** compatibility files. |
| **Optional AI Assistant** | **OFF by default.** Attach an **LM Studio** (local or LAN/Tailscale), **Ollama**, or OpenAI-compatible model under **Profile → AI Settings**, flip the lever ON, and switch to the quiet **Ask AI** tab inside Discover to search/budget-download games (e.g. *"find 100GB of popular N64 games and add them to my library"*), sort your `Downloads` & `LargeFiles` folders into your library, or act as an Auto-Sort tiebreaker. |

---

## Quick Start

### 1. Prerequisites
* **Python 3.10+** (`tkinter` included in standard Windows/macOS installers; on Debian/Ubuntu run `sudo apt install python3-tk`).
* *(Optional)* [`iso2god-rs`](https://github.com/iliazeus/iso2god-rs) on `PATH` for native Rust ISO → GOD acceleration (360Central includes a built-in pure-Python chained SVOD/GOD converter when absent).
* *(Optional)* `7z` (7-Zip) on `PATH` (or in `C:\Program Files\7-Zip` / next to `360Central.exe`) for `.7z` and `.rar` extraction on Windows/Linux (Windows 10/11 and macOS also detect built-in `bsdtar`; `.zip` and `.gz`/`.iso.gz` work natively everywhere).

### 2. Install & Run
```bash
git clone https://github.com/lukegoblin/GameScraper.git 360Central
cd 360Central
pip install -r requirements.txt
python app.py
```

Open **`http://127.0.0.1:5000`** in your browser.

> **Windows Drive Formatting Note:** If you plan to use the **FAT32 Format** option in **Drive Builder**, launch your terminal as **Administrator** before running `python app.py`.

### 3. Windows Executable (`.exe`)
* **Build `360Central.exe` from source (PowerShell or Command Prompt):**
```powershell
.\windows\build_exe.ps1
```
*(Or double-click `windows\build_exe.bat`.)*

This automatically creates a local `.build-venv-win` virtual environment, installs dependencies + `pywebview` (Microsoft Edge WebView2 host) + PyInstaller, generates `windows\AppIcon.ico`, and outputs a standalone **`dist\360Central.exe`**.

* **Optional build flags:**
  * `.\windows\build_exe.ps1 -OneDir` — builds a faster-starting folder bundle (`dist\360Central\360Central.exe` + `_internal\`) instead of a single-file `.exe`.
  * `.\windows\build_exe.ps1 -Zip` — also packages the output into `dist\360Central-win64.zip` (combinable with `-OneDir`).
  * `.\windows\build_exe.ps1 -Console` — keeps a console window attached for debugging.
  * `.\windows\build_exe.ps1 -Python "C:\Path\To\python.exe"` — selects a specific Python 3.10+ interpreter.
* **Running `360Central.exe`:**
  * Double-click `360Central.exe` to open a **native dark Windows desktop window** (embedded Microsoft Edge WebView2 with the 360Central title-bar/taskbar icon, `#0d1117` dark title bar, splash screen, and system tray icon — no browser tabs or URL bar). Falls back to your default browser automatically if WebView2 Runtime is unavailable or if `--browser` is passed.
  * App data and caches live in `%LOCALAPPDATA%\360Central`, default downloads in `%USERPROFILE%\Downloads\360Central`, and backend logs in `%LOCALAPPDATA%\360Central\logs\backend.log`.
  * **Portable mode:** Pass `--portable` or place an empty `portable.txt` file next to `360Central.exe` to store `data/`, `downloads/`, and logs alongside the executable.
  * **CLI options:** `--port <N>`, `--browser` (open in default browser instead of app window), `--no-browser` (start in tray only), `--portable`, `--data-dir <PATH>`, `--download-dir <PATH>`.
  * **FAT32 Drive Formatting:** Right-click `360Central.exe` → **Run as administrator**, or right-click the **360Central** system tray icon → **Restart as Administrator (FAT32 Format)**.
  * Native Windows Explorer file/folder pickers work without Tkinter, optional external CLIs (`iso2god.exe`, `7z.exe`, `fat32format.exe`) are detected both on `PATH` and next to `360Central.exe`, and closing the window while downloads are active minimizes cleanly to the tray.

### 4. macOS Application (`.dmg` / `.app`)
* **Install from DMG:** Open `dist/360Central.dmg` and drag **360Central** to **Applications**.
  * *First-launch Gatekeeper note (unsigned / ad-hoc build):* If macOS warns that the developer cannot be verified, right-click **360Central.app** in Applications → **Open** (or go to **System Settings → Privacy & Security → Open Anyway**).
  * App data and caches live in `~/Library/Application Support/360Central`, default downloads in `~/Downloads/360Central`, and backend logs in `~/Library/Logs/360Central/backend.log`.
  * `.7z` and `.rar` extraction uses macOS's built-in `bsdtar` (`tar`), native Finder file/folder dialogs work without Tkinter, external USB/HDD drives appear automatically as clickable pills, and **Drive Builder** formats USB drives to Xbox 360-compatible **MBR + FAT32**.
* **Rebuild the macOS `.app` and `.dmg` from source:**
```bash
./macos/build_dmg.sh
```
This creates `dist/360Central.app` and `dist/360Central.dmg` (requires Xcode Command Line Tools for `clang` and internet access on first run to install PyInstaller + dependencies into `.build-venv`).

---

## Playable Drive Layout (v4)

Running **Drive Builder** or clicking **Auto-Map All** under **Profile → Paths & Target** creates and binds all 51 paths to this exact layout (older v1/v2/v3 `.txbm` drives migrate automatically):

```text
<DRIVE_ROOT>/
├── .txbm                         # v4 target path & format metadata
├── launch.ini                    # DashLaunch / XeUnshackle boot config (Usb:\Apps\Aurora\Aurora.xex + hidmouse.xex)
├── Apps/
│   ├── Aurora/                   # Aurora Dashboard
│   └── Salvia/                   # Salvia 360 executable, system/, saves/, states/, cheats/, plugins/
│       └── roms/                 # All 40 Salvia console folders:
│                                 #   3do/, amiga500/, amiga1200/, amigacd32/, atari800/, atari2600/,
│                                 #   atari5200/, atarilynx/, c64/, cannonball/, dos/,
│                                 #   fbneo/ (plus neocd/ & megadrive/), gb/, gba/, Genesis/, gg/,
│                                 #   mame2003/roms/, megacd/, msx/, msx2/, n64/, nes/, ngp/,
│                                 #   ngp-beetle/, pce/, pcecd/, pcfx/, prboom/, psx/, quake/,
│                                 #   scummvm/, sega32x/, sms/, snes/, spectrum/, virtualboy/,
│                                 #   wonderswan/, x68000/
├── BadUpdatePayload/             # XeUnshackle / FreeMyXe / BadUpdate payload
├── Content/
│   └── 0000000000000000/
│       └── <TITLE_ID>/
│           ├── 000D0000/         # Xbox Live Arcade (XBLA)
│           ├── 00000002/         # DLC / Add-ons
│           └── 000B0000/         # Title Updates (TU)
├── Downloads/                    # Default destination for "All Consoles" & unspecified files
├── Emulators/                    # Standalone emulators
├── Games Xbox/                   # Original Xbox extracted titles (default.xbe)
├── Games Xbox360/                # Xbox 360 Games on Demand (GOD: <TITLE_ID>/00007000/)
└── Homebrew/
    ├── XeXMenu/
    ├── Simple360NANDFlasher/
    └── HddCompatPartitionFixer/  # Staged when internal HDD needs 256MB HddX partition
```

---

## Usage Guide

1. **Sign In or Continue as Guest:** Use your **Internet Archive email & password** to unlock login-restricted ROM archives, or pick **Guest** for public items and local drive tools.
2. **Configure Paths (`Profile Icon → Paths & Target`):**
   * Connect to a **Local / USB / HDD** path or an **Aurora FTP** console (`Hdd1`, `Usb0`, etc.).
   * Click **Auto-Map All** on a plugged-in drive to create and bind `Apps/Aurora`, `Apps/Salvia/roms/*`, `Games Xbox360`, `Games Xbox`, `Content/0000000000000000`, `BadUpdatePayload`, `Emulators`, `Homebrew`, and `Downloads` in one step.
   * Toggle **Auto-extract, convert 360 to GOD & delete invalid files**, **Auto-sort "All Consoles" downloads**, and your preferred cover source (**XboxUnity** or **Libretro**).
3. **Discover & Download:** Search broadly or by console, check any files you want, and press the floating **Download** button on the right side of the screen. In the destination popup, choose **Auto-Sort (Smart Detect)**, **Save Directly to Downloads**, or any specific console. Large files stage safely on your host SSD before converting or extracting onto FAT32 drives.
4. **Browse Library:** Open **Library** to view all installed Xbox 360, Original Xbox, Salvia, and Downloads items instantly. Missing boxart hydrates smoothly in the background; click **Reload Covers** to clear cached artwork and re-fetch, or click any card to inspect its files, STFS icon, Title Screen, and Gameplay Snap.
5. **Original Xbox (`HddX`) Compatibility:** In **Drive Builder → Original Xbox (HddX) Setup**, click **Check Drive** to detect whether the 256 MB `HddX` partition and `/HddX/Compatibility` files exist on your console, deploy hacked compatibility `.zip` packs, or stage `HddCompatPartitionFixer` in `Homebrew/`.

---

## Developer Documentation

See [`IMPLEMENTATION.md`](IMPLEMENTATION.md) for the full architecture guide, binary parsers, deep auto-sort rules, FAT32 staging pipeline, non-blocking cover prefetcher, REST API reference, and extension recipes.

---

## Troubleshooting

* **Login rejected on Internet Archive:** Enter the **email address** tied to your archive.org account (not your screenname).
* **Drive Builder can't auto-download a release:** GitHub API rate limits (60 req/hr unauthenticated) can throttle fetches—expand **Optional Local `.zip` Overrides** to supply any archive locally.
* **Windows FAT32 format says access denied:** Close Windows Explorer windows pointing at the drive and either restart `python app.py` from an **Administrator** terminal, or (when using `360Central.exe`) right-click the **360Central** tray icon → **Restart as Administrator (FAT32 Format)**.
* **Emulated game covers didn't appear after an offline session:** Click **Reload Covers** in the Library tab to clear the cache and re-run the background cover prefetcher.
* **Original Xbox games won't boot on 360:** Connect to Aurora FTP and click **Check Drive** under **Original Xbox (HddX) Setup** to confirm `/HddX/Compatibility` is present.

---

## Acknowledgements

360Central builds on the work of the preservation and Xbox 360 homebrew communities:

* [Internet Archive](https://archive.org) & [`internetarchive`](https://github.com/jjjake/internetarchive)
* [TinyXbox360BackupManager](https://github.com/jeanmatthieud/TinyXbox360BackupManager)
* [BadBuilder](https://github.com/Pdawg-bytes/BadBuilder)
* [Salvia 360](https://github.com/danibiker/Salvia)
* [Aurora Dashboard](https://consolemods.org/wiki/Xbox_360:Aurora)
* [Xbox360BadUpdate](https://github.com/grimdoomer/Xbox360BadUpdate), [ABadAvatar](https://github.com/Bibarub/ABadAvatar), [XeUnshackle](https://github.com/Byrom90/XeUnshackle), [FreeMyXe](https://github.com/InvoxiPlayGames/FreeMyXe)
* [iso2god-rs](https://github.com/iliazeus/iso2god-rs), [XboxUnity](https://xboxunity.net), [Libretro Thumbnails](https://thumbnails.libretro.com)

## License

Provided as-is for personal game preservation and backup management. Respect applicable copyright laws and only back up or download software you are legally permitted to possess.
