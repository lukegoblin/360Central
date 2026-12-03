# 360Central Dashboard — Master Architecture & Implementation Plan

> **Status:** Planning / Living Document (keep in repository until all phases are completed)
> **Scope:** Native Xbox 360 Dashboard (`360Central.xex`) with Salvia 360 direct-handoff backend, full Aurora feature parity, hybrid standalone + Windows/macOS PC Companion bridge, one-click XDK build/deploy, and non-destructive "Replace Aurora" migration — all inside the single `360Central` monorepo.

---

## Table of Contents
1. [Executive Vision & Core Decisions](#1-executive-vision--core-decisions)
2. [Monorepo Structure & Shared Contracts](#2-monorepo-structure--shared-contracts)
3. [On-Drive Layout & `.txbm` v5 Specification](#3-on-drive-layout--txbm-v5-specification)
4. [Complete Aurora Feature Parity Map](#4-complete-aurora-feature-parity-map)
5. [Salvia 360 Direct Handoff Launcher Architecture](#5-salvia-360-direct-handoff-launcher-architecture)
6. [Hybrid Standalone vs. Windows/macOS PC Companion Bridge](#6-hybrid-standalone-vs-windowsmacos-pc-companion-bridge)
7. [Official XDK (VS2010) One-Click Build & Deploy Pipeline](#7-official-xdk-vs2010-one-click-build--deploy-pipeline)
8. [Drive Builder Default & Non-Destructive "Replace Aurora" Flow](#8-drive-builder-default--non-destructive-replace-aurora-flow)
9. [Detailed Phased Roadmap (Phases 0–6)](#9-detailed-phased-roadmap-phases-06)
10. [Testing Matrix, Risks & Mitigations](#10-testing-matrix-risks--mitigations)

---

## 1. Executive Vision & Core Decisions

**Goal:** Give Xbox 360 (RGH / JTAG / BadUpdate / ABadAvatar) users **one unified native dashboard** (`360Central.xex`) that replaces Aurora as the default boot experience — displaying Xbox 360 GOD, XBLA, XEX, Original Xbox, Homebrew, and all **40 Salvia 360 retro consoles** inside a single fast 60fps controller interface, while connecting seamlessly to the existing **360Central Windows/macOS desktop app** for heavy downloads, ISO→GOD conversion, and AI Chat.

### Locked-In Architectural Decisions
| Area | Decision | Rationale |
|------|----------|-----------|
| **Repository** | **Single Monorepo (`360Central`)** | Keeps `.txbm` layout, all 40 console mappings, cover cache paths, Companion API schemas, and GitHub release versioning 100% synchronized. |
| **Console Toolchain** | **Official Microsoft Xbox 360 SDK (XDK / VS2010)** | Full D3D9, XAM (`XamLoaderLaunchTitleEx` / `XLaunchNewImage`), SMC fan/temp control, STFS/GOD mounting, and proven retail-kernel stability. **Zero proprietary SDK files are ever committed to Git.** |
| **Desktop Build Integration** | **One-click Build & Deploy button in Desktop App + DIY Build Docs + Prebuilt Releases** | Windows users with VS2010 + `%XEDK%` can compile & push `360Central.xex` with a single click; macOS & non-SDK Windows users install the prebuilt release (or use a local/remote build override). |
| **Retro Emulation Backend** | **Direct Handoff Launcher into Salvia 360** | 360Central owns the unified library UI and boots Salvia straight into the selected core + ROM (zero double-menus, automatic return to 360Central on exit), inheriting all 40 tuned libretro cores, CRT shaders, save states, cheats, and RetroAchievements. |
| **Heavy Downloads & AI** | **Hybrid Standalone + Windows/macOS PC Companion** | Lightweight tasks run 100% standalone on the Xbox 360. Heavy downloads requiring ISO→GOD conversion, `.7z` extraction, FAT32 staging, or AI Chat are gated on-console until paired with a Windows or macOS machine running 360Central on LAN. |
| **Drive Builder & Migration** | **Default to 360Central + Non-Destructive "Replace Aurora"** | New exploit drives default to `360Central` (Aurora stays selectable). Existing Aurora drives can be upgraded in one click without touching games, ROMs, saves, DLC, or `Content`. |

---

## 2. Monorepo Structure & Shared Contracts

```text
360Central/
├── DASHBOARD_PLAN.md                 # This master planning & progress document
├── IMPLEMENTATION.md                 # Desktop engine architecture doc
├── README.md
│
├── shared/                           # Single source of truth shared by Python desktop & C++ console app
│   ├── consoles.json                 # Canonical 42-system manifest (keys, names, Salvia folders, libretro cores, readable_extensions)
│   ├── txbm_schema.json              # v5 .txbm layout contract (backwards-compatible with v1–v4)
│   └── companion_api.md              # LAN discovery, pairing PIN, and JSON/SSE Companion API contract
│
├── app.py                            # Desktop Flask backend + new PC Companion LAN API + XDK build endpoints
├── xbox360_manager.py                # Binary parsers, GOD converter, Drive Builder, Replace-Aurora migrator
├── ai_assistant.py                   # Streaming AI agent + precision game finder (accessible from Xbox Companion UI too!)
├── templates/ & static/              # Desktop WebView SPA (adds "360 Dashboard" builder/migrator & Companion pairing UI)
├── windows/ & macos/                 # Native Windows (.exe) and macOS (.dmg) desktop wrappers
│
├── xbox360-dash/                     # Native Xbox 360 C++ Dashboard (XDK / VS2010)
│   ├── BUILD.md                      # Step-by-step DIY XDK/VS2010 setup & build guide (Windows + macOS VM/Wine notes)
│   ├── 360CentralDash.sln            # Visual Studio 2010 solution (Xbox 360 + optional Win32 UI preview config)
│   ├── 360CentralDash.vcxproj        # Xbox 360 XDK project (reads $(XEDK) env var; zero SDK files stored in repo)
│   ├── xex.xml                       # ImageXex config (Title ID, privileges, media/region flags, heap/stack sizing)
│   ├── scripts/
│   │   ├── build_xex.ps1             # Invoked by CLI or Desktop App "Build .xex" button (auto-detects VS2010 + %XEDK%)
│   │   └── package_dash.py           # Bundles 360Central.xex + fonts + shaders + default theme into 360Central-Xbox360.zip
│   ├── assets/                       # Fonts, SVG-baked PNG icons, default Dark theme textures, HLSL shaders
│   ├── third_party/                  # Clean open-source libs only (sqlite3, cJSON/nlohmann, stb_image, mbedTLS)
│   └── src/
│       ├── main.cpp                  # Entrypoint, D3D9 device init, main 60fps loop, graceful exit/relaunch
│       ├── core/                     # Config (.txbm v5), SQLite library DB, threading, logging, drive mount (Hdd1/Usb0/HddX)
│       ├── parsers/                  # Native C++ Big-Endian XEX2, XBE, STFS/GOD, and Salvia ROM scanners
│       ├── launcher/                 # XamLoaderLaunchTitleEx (GOD/XBLA), XLaunchNewImage (XEX/OG/Homebrew), Salvia Handoff
│       ├── ui/                       # 60fps D3D9 GPU UI engine (Grid, Coverflow, Filters, Modals, On-Screen Keyboard, Themes)
│       ├── services/
│       │   ├── ftp_server.cpp        # Built-in RFC 959 FTP server (compatible with 360Central PC/Mac FTPTarget)
│       │   ├── file_manager.cpp      # Dual-pane storage browser (copy/move/rename/delete/launch)
│       │   ├── smc_hardware.cpp      # CPU/GPU/eDRAM/Case temps, target temp curve, manual fan speed control
│       │   ├── title_updates.cpp     # XboxUnity Title Updates & Content/DLC manager
│       │   ├── asset_loader.cpp      # Async LRU D3D9 texture cache (reads PC-prefetched covers + on-console scraper)
│       │   ├── launch_ini.cpp        # DashLaunch launch.ini parser & safe editor
│       │   ├── companion_client.cpp  # UDP LAN discovery, PIN pairing, remote Discover/AI Chat/Queue controller
│       │   └── direct_download.cpp   # Lightweight standalone retro ROM downloader (with heavy-file PC gate)
│       └── win32_preview/            # Optional Win32 D3D9 shim for rapid UI layout prototyping on PC before Xbox deploy
│
└── salvia-bridge/                    # Minimal open-source patch/fork helper for danibiker/Salvia direct-boot handoff
    ├── README.md                     # How direct handoff works & upstream PR notes
    └── direct_boot.patch             # Reads salvia_handoff.json / launch data, boots core+ROM directly, returns to 360Central on exit
```

### Legal & Repository Hygiene Rules
- `.gitignore` explicitly blocks any XDK directories, `.lib`/`.h` copied from `%XEDK%`, and intermediate `obj/`/`pdb/`/`xex` build outputs.
- `xbox360-dash/` contains **100% original or permissively licensed open-source C++ code** only.
- Compiled `360Central-Xbox360.zip` (`Apps/360Central/360Central.xex` + assets) is attached to GitHub Releases alongside `360Central.exe` and `360Central.dmg`.

---

## 3. On-Drive Layout & `.txbm` v5 Specification

The console dashboard and desktop app share the exact same drive layout. Upgrading `.txbm` from **v4 → v5** is 100% additive and backwards-compatible:

```text
<DRIVE_ROOT>/
├── .txbm                             # v5 JSON metadata (auto-migrated cleanly from v1/v2/v3/v4)
├── launch.ini                        # Default = Usb:\Apps\360Central\360Central.xex (or Hdd:\...)
├── launch.ini.bak                    # Automatic backup created before any "Replace Aurora" swap
├── Apps/
│   ├── 360Central/                   # NEW: Native Xbox 360 Dashboard
│   │   ├── 360Central.xex            # Main dashboard executable
│   │   ├── dashboard.json            # Console-local settings (theme, fan target, FTP creds, paired PC info)
│   │   ├── library.db                # SQLite indexed library (instant cold boot even with 5,000+ ROMs)
│   │   ├── themes/                   # Built-in Dark + optional community skins
│   │   └── cache/
│   │       └── assets/               # Shared cover/icon/backdrop cache (syncable from PC/Mac 360Central!)
│   ├── Salvia/                       # Pre-installed Salvia 360 backend (direct-handoff enabled)
│   │   ├── Salvia.xex
│   │   ├── salvia_handoff.json       # Ephemeral handoff file written by 360Central before launching a ROM
│   │   └── roms/<40 console folders>/
│   └── Aurora/                       # Optional: preserved untouched during "Replace Aurora" as a fallback
├── BadUpdatePayload/                 # Exploit payload (ABadAvatar / BadUpdate + XeUnshackle / FreeMyXe)
├── Content/0000000000000000/         # XBLA (000D0000), DLC (00000002), Title Updates (000B0000)
├── Games Xbox360/                    # Xbox 360 GOD packages (<TITLE_ID>/00007000/)
├── Games Xbox/                       # Original Xbox extracted games (default.xbe)
├── Emulators/                        # Standalone emulators
├── Homebrew/                         # XeXMenu, Simple 360 NAND Flasher, HddCompatPartitionFixer
└── Downloads/                        # Unsorted / staging downloads
```

### `.txbm` v5 Additions (additive over v4)
```json
{
  "version": 5,
  "dashboard_path": "Apps/360Central",
  "default_dashboard": "360central",
  "assets_cache_path": "Apps/360Central/cache/assets",
  "aurora_path": "Apps/Aurora",
  "salvia_path": "Apps/Salvia",
  "roms_path": "Apps/Salvia/roms",
  "apps_path": "Apps",
  "badupdate_path": "BadUpdatePayload",
  "emulators_path": "Emulators",
  "xbox_og_path": "Games Xbox",
  "xbox360_games_path": "Games Xbox360",
  "homebrew_path": "Homebrew",
  "downloads_path": "Downloads",
  "content_path": "Content/0000000000000000",
  "strip_system_update": true
}
```

---

## 4. Complete Aurora Feature Parity Map

Every core feature Xbox 360 users rely on in Aurora, mapped to our native implementation and target phase:

| Aurora Capability | 360Central Dashboard Implementation | Xbox 360 / XDK Technical Notes | Target Phase |
|---|---|---|---|
| **Coverflow / Grid Game Browser** | 60fps D3D9 Grid + Coverflow views showing **Xbox 360 + XBLA + OG Xbox + Homebrew + all 40 Salvia retro consoles** in one place | Virtualized texture streaming with strict ~128 MB texture budget (out of 512 MB RAM); DXT1/DXT5 or resized PNG thumbnails | Phase 1 |
| **Sorting, Filtering, Search & Favorites** | Instant SQLite filters by Console/Emulator, Genre, Favorites, Recently Played, Playtime, Letter Jump, and On-Screen Keyboard search | SQLite FTS/indexed queries in `library.db` so even 10,000 ROMs filter in `<15ms` | Phase 1 |
| **Content Path Scanning** | Zero-config auto-scan from `.txbm` v5 across `Hdd1:`, `Usb0:`, `Usb1:`, `Usb2:`, `IntMu:` + custom user scan paths | Background scanner thread updates SQLite incrementally without blocking 60fps UI | Phase 1 |
| **Launch Xbox 360 GOD / XBLA / XEX / OG Xbox** | Native title launcher with per-game details sheet | GOD/XBLA via STFS mount + `XamLoaderLaunchTitleEx`; loose `.xex`, Homebrew & OG Xbox (`default.xbe`) via `XLaunchNewImage` | Phase 1 |
| **Unified Retro ROM Launching** | **360Central Exclusive:** Direct handoff into Salvia 360 core + ROM, returning straight to 360Central on exit | Writes `salvia_handoff.json` + calls `XLaunchNewImage(Salvia.xex)` (see Section 5) | Phase 2 |
| **Built-in FTP Server** | Always-on background FTP daemon (`xboxftp` / configurable user/pass/port) exposing `Hdd1`, `Usb0`, `Usb1`, `HddX`, `Flash` (RO) | Directly compatible with existing `FTPTarget` in `xbox360_manager.py` | Phase 3 |
| **Built-in File Manager** | Dual-pane controller file browser (Copy, Move, Delete, Rename, New Folder, Launch `.xex`, View properties, Free space) | Async copy worker with progress bar & cancel button | Phase 3 |
| **Hardware Telemetry & Fan Control** | Live CPU / GPU / eDRAM / Case temps, RAM readout, IP address, target-temp curve, and manual fan % override | SMC commands via `HalSendSMCMessage` (safe bounds enforced so fan can't be set to 0%) | Phase 3 |
| **DashLaunch (`launch.ini`) Editor** | View & edit `Default` boot target, plugins (`plugin1`–`plugin5`, e.g. `hidmouse.xex`), network/liveblock flags | Preserves comments & unknown keys; always backs up `launch.ini` before writing | Phase 3 |
| **Boxart, Icons, Backdrops & Synopses** | Reads covers already prefetched by Desktop 360Central (`Apps/360Central/cache/assets`) + on-console XboxUnity & Libretro fallback | Eliminates slow on-console scraping when drives are built/synced with PC/Mac | Phase 4 |
| **Title Updates & DLC Manager** | Per-game Title Updates tab: scan installed TUs (`000B0000`), download latest from XboxUnity, toggle active TU, list installed DLC (`00000002`) | Matches by `TitleID` + `MediaID` parsed from XEX2/STFS headers | Phase 4 |
| **Multi-Disc Auto-Swap** | Automatic disc switching for multi-disc Xbox 360 games + `.m3u`/multi-disc awareness for PS1/Sega CD | Integrates with DashLaunch disc-swap hook / plugin (`swap.xex` / `DiscSwap`) | Phase 4 |
| **Themes / Skins & Layout Customization** | Theme JSON + asset folders under `Apps/360Central/themes/` (Default 360Central Dark, Compact Grid, Coverflow, Retro Blades-inspired) | Data-driven theme tokens (colors, card aspect, background blur, font sizes) | Phase 4 |
| **On-Console Discover, Queue & AI Chat** | **360Central Exclusive:** Browse Internet Archive & talk to AI Chat right from the TV via LAN PC Companion (or direct-download light ROMs standalone) | Heavy conversions gated cleanly when PC Companion isn't connected (see Section 6) | Phase 5 |
| **Trainers & Cheats** | Load Xbox 360 trainers + toggle Salvia RetroArch cheat files from game details | Optional plugin/trainer hook + Salvia `.cht` file toggle | Phase 6 |
| **LiNK / System Link** | System Link lobby integration (investigate XboxUnity Nova/LiNK compatibility vs. XLink Kai companion relay) | Note: Unity's LiNK protocol is tied to Aurora's proprietary `Nova` module; Phase 6 evaluates clean protocol/XLink Kai support | Phase 6 |

---

## 5. Salvia 360 Direct Handoff Launcher Architecture

Instead of forcing users to open Salvia as a separate dashboard and hunt through a second menu, **360Central Dashboard** handles all browsing/filtering/covers and hands off directly to Salvia's libretro engine when a retro game is launched.

### Seamless Boot & Return Flow
```mermaid
sequenceDiagram
    participant User as Xbox 360 Controller
    participant Dash as 360Central.xex
    participant Disk as Storage (Usb0:/Hdd1:)
    participant Salvia as Salvia.xex (Direct-Boot Enabled)

    User->>Dash: Select "Super Mario 64 (USA).z64" (N64) → Press A
    Dash->>Disk: Write Apps/Salvia/salvia_handoff.json<br/>{rom, core: "mupen64plus", return_xex: "Usb:\Apps\360Central\360Central.xex"}
    Dash->>Salvia: XLaunchNewImage("Usb:\Apps\Salvia\Salvia.xex", 0)
    Salvia->>Disk: Detect & consume salvia_handoff.json on startup
    Salvia->>User: Boot straight into Super Mario 64 (CRT shaders, saves, RetroAchievements active)
    User->>Salvia: Open Quick Menu → Quit Game
    Salvia->>Dash: XLaunchNewImage(return_xex, 0)
    Dash->>User: Resume right on Super Mario 64 card in 360Central!
```

### Handoff Payload Contract (`Apps/Salvia/salvia_handoff.json`)
```json
{
  "version": 1,
  "console_key": "n64",
  "rom_path": "Usb:\\Apps\\Salvia\\roms\\n64\\Super Mario 64 (USA).z64",
  "return_xex": "Usb:\\Apps\\360Central\\360Central.xex",
  "return_item_id": "salvia:n64:Super Mario 64 (USA).z64",
  "auto_resume_state": false,
  "created_unix": 1796337000
}
```

### Design Safeguards
- **Single-use consumption:** Salvia deletes/renames `salvia_handoff.json` immediately on load (or checks a boot-failure counter) so a crashing ROM can **never** cause an infinite boot loop — pressing Xbox Guide or rebooting always lands safely back in 360Central.
- **Zero breakage for stock Salvia:** If a user drops in an unpatched upstream `Salvia.xex`, 360Central still launches Salvia cleanly (just opening Salvia's menu instead of auto-booting the ROM) and notes in Settings that the direct-boot Salvia build enables one-click launch.
- **Open-source patch (`salvia-bridge/direct_boot.patch`):** Small, maintainable patch against `danibiker/Salvia` (and candidate upstream PR!) so we keep benefiting from upstream core updates.

---

## 6. Hybrid Standalone vs. Windows/macOS PC Companion Bridge

### Capability Gating Matrix (Standalone Xbox 360 vs. Paired PC/Mac)

| Operation | Standalone on Xbox 360 | Paired with Windows/macOS 360Central |
|---|---|---|
| Browse & launch full installed library | Allowed (100% offline) | Allowed + live sync |
| Download XboxUnity Covers & Title Updates | Allowed | Allowed (faster PC prefetch + push) |
| Download **lightweight retro ROMs** (e.g. NES, SNES, N64, GBA, Genesis, GB/GBC — `< 150 MB`, direct playable or zip-core ROM, no conversion) | Allowed (via bundled mbedTLS) | Allowed (faster + auto-sorted) |
| Download **Xbox 360 ISOs** (requires SVOD/GOD conversion) | **Gated** — *"Connect a Windows or macOS PC running 360Central to download & convert Xbox 360 games"* | **Unlocked** — PC downloads, converts to GOD, and pushes over LAN/FTP |
| Download **Original Xbox ISOs** (requires XISO extraction) | **Gated** — *"Requires PC/Mac Companion"* | **Unlocked** — PC extracts & pushes to `Games Xbox` |
| Download **large/compressed archives** (`>= 150 MB`, `.7z`, `.rar`, multi-disc PS1/3DO packs needing extraction/repacking) | **Gated** — *"Requires PC/Mac Companion"* | **Unlocked** — PC stages, validates, fixes `.cue`, and pushes |
| **AI Chat** (`find_specific_games`, `collect_games_by_budget`, library cleanup/sort) | **Gated** — *"Connect PC/Mac running 360Central + AI model"* | **Unlocked** — Xbox UI sends prompt over LAN; PC streams response & executes downloads straight to Xbox! |
| **Can Save to Wishlist while offline?** | **Yes!** Selecting a gated heavy game on Xbox saves it to `pending_pc_queue.json` so the moment a Windows/macOS PC connects, it offers **"Download & Convert N Queued Games Now?"** | Auto-syncs and starts processing! |

### Cross-Platform LAN Discovery & Pairing (Windows + macOS)
1. **Desktop side (`app.py`):**
   - Optional **"Console Companion Server"** toggle (listens on LAN `0.0.0.0:<port>` with a 6-digit pairing PIN / bearer token — works identically on Windows and macOS, binding standard sockets with zero OS-specific dependencies!).
   - Responds to UDP discovery broadcast on port `36000` (`360CENTRAL_DISCOVER_V1`) with `{name, os, host_ip, http_port, ai_enabled, version}` (plus manual IP entry fallback if router blocks broadcast).
   - Auto-configures `FTPTarget` to the paired Xbox 360's IP so finished GOD/ROM conversions push straight onto the console's `Hdd1:` / `Usb0:`!
2. **Companion REST Endpoints (added to `app.py`):**
   - `POST /api/companion/pair` — exchange 6-digit PIN for persistent device token
   - `GET /api/companion/status` — PC capabilities (`os`, `ai_enabled`, `ai_model`, `active_queue_count`, `xbox_ftp_connected`)
   - `POST /api/companion/discover/search` — proxies Internet Archive search + pack browsing (`archive-contents`)
   - `POST /api/companion/queue/add` — enqueues heavy downloads on PC with target set to paired Xbox 360 FTP
   - `GET /api/companion/queue` & `POST /api/companion/queue/pause|resume` — live queue status on TV
   - `POST /api/companion/ai/run` & `GET /api/companion/ai/status/<run_id>` — full AI Chat & `find_specific_games` right from the Xbox 360!
   - `POST /api/companion/sync-wishlist` — pulls `pending_pc_queue.json` from the Xbox 360

---

## 7. Official XDK (VS2010) One-Click Build & Deploy Pipeline

### A. Windows One-Click Compile inside 360Central Desktop App
Users with the official Xbox 360 SDK (XDK + Visual Studio 2010) installed locally get a **"Build `360Central.xex`"** button inside **Drive Builder** (under a collapsible **"360Central Dashboard Source Build (XDK)"** panel):
1. **Auto-Detection (`detect_xdk_toolchain()` in `xbox360_manager.py`):**
   - Checks `%XEDK%` (and common install paths `C:\Program Files (x86)\Microsoft Xbox 360 SDK`).
   - Checks Visual Studio 2010 / MSBuild v4.0 (`%VS100COMNTOOLS%`, `C:\Windows\Microsoft.NET\Framework\v4.0.30319\MSBuild.exe`, `C:\Program Files (x86)\Microsoft Visual Studio 10.0`).
   - Verifies `imagexex.exe` and `cl.exe` (PowerPC Xenon cross-compiler) are present.
2. **One-Click Build (`POST /api/dashboard/build`):**
   - Runs `xbox360-dash/scripts/build_xex.ps1 -Configuration Release` in a background job, streaming live compiler logs to the Desktop UI.
   - Verifies the compiled `360Central.xex` header using our existing `parse_xex2_bytes()`.
   - Packages `360Central.xex` + `assets/` + default `themes/` into `cache/packages/360Central-Xbox360-local.zip`.
   - Optionally deploys immediately onto the selected USB/HDD drive (or over FTP to a connected Xbox 360)!
3. **DIY Build Support (`xbox360-dash/BUILD.md`):**
   - Full standalone CLI & Visual Studio 2010 instructions so any developer/user can customize themes, tweak C++ code, run `.\xbox360-dash\scripts\build_xex.ps1`, and deploy their custom `.xex`.

### B. macOS Support (Seamless Install + Optional Build)
Because Microsoft's Xbox 360 XDK compiler binaries (`cl.exe`, `link.exe`, `imagexex.exe`, MSBuild) are Windows-only PE executables:
1. **Default macOS (and non-SDK Windows) Experience — Zero SDK Required:**
   - 360Central automatically downloads the prebuilt `360Central-Xbox360.zip` from this repo's GitHub Releases (or accepts a local `.zip`/`.xex` override) and installs/deploys it to USB/HDD or over FTP with one click — identical UX to Windows!
2. **Optional macOS Source Build:**
   - Supports configuring either a **Windows Build Host on LAN** (a Windows PC running 360Central with XDK) or a **Wine/CrossOver/VM command hook** so macOS developers can still trigger builds from the UI if desired.

---

## 8. Drive Builder Default & Non-Destructive "Replace Aurora" Flow

### 1. Drive Builder Defaults (Updated UI in `templates/index.html` & `xbox360_manager.py`)
- **Default Boot (`launch.ini`) dropdown:**
  1. **360Central Dashboard (Recommended — Default)** → `Apps\360Central\360Central.xex`
  2. Aurora Dashboard → `Apps\Aurora\Aurora.xex`
  3. Salvia 360 → `Apps\Salvia\Salvia.xex`
  4. XeXMenu → `Homebrew\XeXMenu\default.xex`
- **Install checkboxes:**
  - `[x] 360Central Dashboard (Apps/360Central)` *(checked by default)*
  - `[x] Salvia 360 Backend (Apps/Salvia + 40 ROM folders)` *(checked by default — required for retro launching)*
  - `[ ] Aurora Dashboard (Apps/Aurora)` *(unchecked by default, still one-click selectable for users who want both!)*

### 2. One-Click "Replace Aurora with 360Central" Migrator (Windows & macOS)
Available in **Drive Builder** (and **Paths & Target**) for **both plugged-in USB/HDD drives AND live consoles over Aurora FTP**:

**Strict Non-Destructive Safety Contract:**
1. **Inspects the target drive/console first:**
   - Detects existing `launch.ini`, `Apps/Aurora/`, `Apps/Salvia/` (or legacy `Roms/`), `Games Xbox360/`, `Games Xbox/`, `Content/`, and `.txbm`.
   - Displays a clear preview of what will be added/updated and explicitly confirms **0 games, 0 ROMs, 0 saves, and 0 DLC will be modified or deleted**.
2. **Backs up `launch.ini` → `launch.ini.bak`** before making any edit.
3. **Installs `Apps/360Central/`** (`360Central.xex`, default theme, assets, and initial `dashboard.json`).
4. **Ensures Salvia 360 backend is present** (if `Apps/Salvia/` is missing, installs it without moving or overwriting existing ROMs; if user already has ROMs in a custom folder like `Hdd1:\Roms` or `Usb0:\Roms`, preserves that path in `.txbm` / `dashboard.json`!).
5. **Updates ONLY `Default = ...` in `launch.ini`** (preserving all existing plugins, `liveblock`, `livestrong`, `noupdater`, `pingpatch`, `contpatch`, and comments!).
6. **Preserves `Apps/Aurora/` by default** (so users can always launch Aurora from File Manager / Homebrew or revert in one click via **"Restore Aurora"** if they ever want to!).
7. **Syncs already-prefetched covers** from desktop `cache/assets/` to `Apps/360Central/cache/assets/` so the very first boot on Xbox 360 already has full boxart!
8. **Upgrades `.txbm` → v5** safely (using our Windows Hidden/Read-Only-safe `_write_drive_text_file`).

---

## 9. Detailed Phased Roadmap (Phases 0–6)

Each phase ends with a concrete, testable milestone so the project delivers real value early and never gets stuck in "eternal rewrite" limbo.

---

### Phase 0 — Monorepo Foundation, Shared Schemas & XDK Build Harness
**Goal:** Establish shared data contracts and prove a clean "Hello 360Central" `.xex` compiles with one click from the desktop app and boots on Xbox 360 / Xenia.

- **Deliverables:**
  1. Extract `CONSOLE_CONFIG` (all 42 systems + Salvia core IDs + extensions) into `shared/consoles.json` and load it from `app.py` (zero duplication between Python & C++).
  2. Upgrade `.txbm` migration in `xbox360_manager.py` from v4 → v5 (backwards-compatible).
  3. Scaffold `xbox360-dash/` (`360CentralDash.sln`, `360CentralDash.vcxproj`, `xex.xml`, `BUILD.md`, `.gitignore` XDK lockouts, minimal D3D9 boot screen showing `360Central Dashboard v0.1`, drive mount status, and controller input test).
  4. Implement `xbox360-dash/scripts/build_xex.ps1`, `package_dash.py`, and desktop `detect_xdk_toolchain()` + `/api/dashboard/build` endpoint + UI button in **Drive Builder**.
- **Definition of Done:**
  - Clicking **Build `360Central.xex`** on a Windows PC with VS2010 + `%XEDK%` compiles a valid retail-signed/patched `.xex` (verified by `parse_xex2_bytes()`).
  - The compiled `.xex` boots cleanly on Xbox 360 hardware (and Xenia) at 60fps and exits cleanly back to dashboard.

---

### Phase 1 — Native Xbox 360 Core Dashboard & Unified Library (MVP)
**Goal:** A fast, good-looking 60fps controller dashboard that scans and launches Xbox 360 GOD, XBLA, XEX, Original Xbox, and Homebrew, and displays all 40 Salvia retro consoles in the same library.

- **Deliverables:**
  1. **Storage & Config Engine (`core/`):** Mount all retail/USB partitions (`Hdd1:`, `Usb0:`–`Usb2:`, `HddX:`, `IntMu:`), read `.txbm` v5 + `dashboard.json`, initialize SQLite `library.db`.
  2. **Native C++ Binary Scanners (`parsers/`):**
     - Big-Endian `STFS` (`CON`/`LIVE`/`PIRS`) parser (Title ID, Media ID, Content Type `00007000`/`000D0000`/`00000002`/`000B0000`, UTF-16BE title, embedded PNG icon).
     - `XEX2` header parser (Title ID, Media ID, disc number/count) & `XBE` parser (Original Xbox `default.xbe`).
     - Salvia ROM scanner using `shared/consoles.json` across all 40 folders (incremental background scan so boot is instant).
  3. **60fps D3D9 GPU UI (`ui/`):**
     - Clean dark GitHub/360Central aesthetic matching the desktop app (Grid + Coverflow toggle).
     - Top/side system filter bar (`All`, `Xbox 360`, `XBLA`, `Xbox OG`, `Retro`, individual consoles, `Favorites`, `Recent`, `Homebrew`).
     - Game detail sheet (cover, icon, console badge, size, path, Play / Favorite / Manage).
     - Virtualized async texture cache (`stb_image` → D3D9 textures, strict RAM budget so 5,000+ games never OOM).
     - Controller navigation (`LB`/`RB` tabs, `LT`/`RT` letter jump, `Y` search OSK, `X` game details, `Back` quick menu, `A` launch).
  4. **Native Title Launcher (`launcher/`):**
     - Launch Xbox 360 GOD & XBLA (`XamLoaderLaunchTitleEx` / STFS content launch).
     - Launch loose `.xex`, Homebrew, and Original Xbox `default.xbe` (`XLaunchNewImage`).
- **Definition of Done:**
  - Boots into unified library in `< 2 seconds` from `library.db` cache.
  - Launches Xbox 360 GOD, XBLA, Original Xbox, and Homebrew titles reliably on real Xbox 360 hardware.

---

### Phase 2 — Salvia 360 Direct Handoff Backend
**Goal:** Selecting any retro game in 360Central launches straight into gameplay with zero double-menus and returns straight to 360Central on exit.

- **Deliverables:**
  1. Create `salvia-bridge/direct_boot.patch` against `danibiker/Salvia`:
     - On startup, inspect `Apps/Salvia/salvia_handoff.json`.
     - If present, immediately consume/remove it (crash-loop safe), map `console_key` to the configured libretro core, and launch `rom_path` directly without rendering Salvia's main menu.
     - On Quit/Exit from the game, call `XLaunchNewImage(return_xex, 0)` to return directly to 360Central Dashboard (passing `return_item_id` so focus restores on the game you just played!).
  2. Integrate Salvia handoff writer into `xbox360-dash/src/launcher/salvia_handoff.cpp`.
  3. Add graceful fallback when unpatched stock Salvia is detected.
  4. Bundle the direct-boot Salvia package option in Drive Builder.
- **Definition of Done:**
  - Press **A** on an N64, SNES, GBA, or PS1 game inside 360Central → gameplay starts directly with shaders, saves, and RetroAchievements working → Quit game returns straight to 360Central Dashboard.

---

### Phase 3 — Essential Aurora Parity & "Replace Aurora" Desktop Integration
**Goal:** Replace Aurora as a true daily driver — both on the console and inside the Windows/macOS Drive Builder.

- **Deliverables:**
  1. **Built-in FTP Server (`services/ftp_server.cpp`):** Background TCP thread supporting passive & active transfers across `Hdd1`, `Usb0`, `Usb1`, `HddX`; verified end-to-end with 360Central PC/Mac `FTPTarget` (library scan, GOD upload, ROM upload, delete).
  2. **Built-in File Manager (`services/file_manager.cpp`):** Dual-pane browser with copy, move, rename, delete, mkdir, launch `.xex`, and per-drive free space.
  3. **SMC Hardware Monitor & Fan Control (`services/smc_hardware.cpp`):** Live CPU/GPU/eDRAM/Case temps displayed in status bar & System Menu, configurable target temperatures, manual fan override (enforced safe minimum).
  4. **DashLaunch `launch.ini` Editor (`services/launch_ini.cpp`):** Edit default boot app, plugins (`hidmouse.xex`), and network flags safely with automatic `.bak` backup.
  5. **Desktop Drive Builder + Non-Destructive "Replace Aurora" (`app.py`, `xbox360_manager.py`, `templates/index.html`, `static/app.js`):**
     - Set **360Central Dashboard** as the default boot option in Drive Builder (Aurora still selectable).
     - Add **"Replace Aurora with 360Central"** (plus one-click **"Restore Aurora"**) for both Local USB/HDD and Aurora FTP targets, preserving all existing games, ROMs, saves, DLC, and optional `Apps/Aurora/` backup.
     - Add **"Sync Covers to Drive"** to copy PC-prefetched boxart into `Apps/360Central/cache/assets/`.
- **Definition of Done:**
  - An existing Aurora USB/HDD or FTP console migrates to 360Central in one click with zero data loss, boots straight into 360Central, and connects back to Desktop 360Central over FTP.

---

### Phase 4 — Full Aurora Parity (Title Updates, Multi-Disc, On-Console Scraper & Themes)
**Goal:** Close every remaining everyday gap with Aurora so users never need to boot back into Aurora.

- **Deliverables:**
  1. **Title Updates & DLC Manager (`services/title_updates.cpp`):**
     - Query XboxUnity TU API by `TitleID` / `MediaID`, download & install TUs into `Content/0000000000000000/<TID>/000B0000/`, enable/disable individual TUs, and inspect installed DLC (`00000002`).
  2. **Multi-Disc Auto-Swap:**
     - Group multi-disc Xbox 360 titles into a single library card with disc selector + DashLaunch swap integration; handle PS1/Sega CD `.m3u` multi-disc smoothly via Salvia.
  3. **On-Console Asset Scraper (`services/asset_loader.cpp`):**
     - When a cover isn't already in `Apps/360Central/cache/assets/`, asynchronously fetch from XboxUnity (Xbox 360/OG) or Libretro Thumbnails (retro) and cache to disk.
  4. **Themes & Custom Layouts:**
     - JSON-driven theme engine under `Apps/360Central/themes/` shipping with **360Central Dark (Default)**, **Coverflow Classic**, and **Blades-Inspired** layouts, plus custom user scan paths & categories.
- **Definition of Done:**
  - Title Updates download & apply from the console UI, multi-disc games swap cleanly, covers populate automatically on-console, and switching themes works live without rebooting.

---

### Phase 5 — Windows & macOS PC Companion Bridge (On-Console Discover, AI Chat & Heavy Download Gating)
**Goal:** Bring 360Central Desktop's signature features (Internet Archive Discover, ROM Pack Browsing, AI Chat, and heavy ISO→GOD conversion) onto the TV while respecting Xbox 360 hardware limits.

- **Deliverables:**
  1. **Desktop Companion Server (`app.py` — Windows & macOS):**
     - Opt-in LAN Companion mode with UDP discovery responder (`port 36000`), 6-digit PIN pairing, bearer-token auth, and `/api/companion/*` REST endpoints.
     - Automatic FTP push of completed GOD/Xbox OG/Salvia downloads directly to the paired Xbox 360, plus wishlist sync (`pending_pc_queue.json`).
  2. **Console Companion Client (`services/companion_client.cpp`):**
     - Auto-discovers Windows/macOS 360Central hosts on LAN (plus manual IP entry), pairs via 6-digit PIN, and shows live connection badge (`PC Connected · Windows/macOS`).
  3. **On-Console Discover, Queue & AI Chat UI:**
     - **Discover screen:** Search Internet Archive, filter by console, open `.zip` ROM packs remotely.
     - **Heavy-file gate:** When **no PC Companion is connected**, attempting to download an Xbox 360 ISO, Original Xbox ISO, `.7z`/`.rar`, or `>= 150 MB` file clearly explains that a Windows/macOS PC running 360Central is required for conversion, and offers **"Save to PC Wishlist"** so it auto-starts the next time a PC pairs.
     - **AI Chat screen:** Send prompts via controller OSK (or quick presets like *"Get me 20 popular N64 games"*, *"Sort Downloads"*, *"Clean duplicates"*), watch progress & reply on TV, and monitor the live **Download Queue** pushing games directly onto the console!
- **Definition of Done:**
  - Pair a Windows PC or Mac running 360Central over Wi-Fi/Ethernet → search Internet Archive or run an AI Chat request from the Xbox 360 controller → PC downloads, converts Xbox 360 ISO to GOD, transfers over FTP, and the new game appears ready to play in the Xbox 360 library automatically.

---

### Phase 6 — Standalone Lightweight Downloader, Trainers, LiNK & Unified Releases
**Goal:** Final polish, advanced power-user parity, and unified release automation.

- **Deliverables:**
  1. **Standalone Lightweight Retro Downloader (`services/direct_download.cpp`):**
     - Bundle lightweight TLS (`mbedTLS` / `BearSSL` configured for Xenon RAM budget) so small retro ROMs (`< 150 MB`, directly playable formats) can download straight from Internet Archive onto `Apps/Salvia/roms/<console>/` even without a PC attached — while keeping heavy conversions strictly gated to the PC Companion.
  2. **Trainers & Cheats:**
     - Xbox 360 trainer loader integration + Salvia `.cht` cheat browser in game details.
  3. **LiNK / System Link:**
     - Research & implement System Link tunneling support (evaluate XboxUnity Nova/LiNK compatibility and/or XLink Kai LAN relay integration).
  4. **Unified GitHub Release Packaging:**
     - Ship `360Central.exe` (Windows), `360Central.dmg` (macOS), and `360Central-Xbox360.zip` (`Apps/360Central/` + direct-boot Salvia bridge) under unified version tags so Drive Builder always pulls the matching release automatically.
- **Definition of Done:**
  - Full standalone + PC-paired hardware stress test passed across RGH and ABadAvatar/BadUpdate consoles, zero memory leaks over multi-hour sessions, and v1.0 unified release published.

---

## 10. Testing Matrix, Risks & Mitigations

### Testing Strategy
| Layer | Where to Test | What It Validates |
|---|---|---|
| **UI Layout, SQLite, JSON, Companion API** | Win32 D3D9 preview build + Xenia Canary | Rapid second-by-second UI iteration, theme rendering, cover layout, SQLite speed on 5,000+ synthetic ROMs |
| **XEX2 Binary & Packaging** | `xbox360_manager.py` (`parse_xex2_bytes`) + pytest | Valid XEX2 header, `.txbm` v5 migration, non-destructive Replace-Aurora dry-run & real USB tests |
| **Real Hardware Validation (Required per Phase)** | Retail RGH / ABadAvatar Xbox 360 (`Hdd1` + FAT32 `Usb0`) | `XamLoaderLaunchTitleEx`, `XLaunchNewImage`, Salvia handoff + return, SMC temps/fan, FTP throughput, RAM ceiling, multi-disc swap |

### Key Technical Risks & Mitigations
1. **512 MB Shared RAM Exhaustion (Texture OOM):**
   - *Mitigation:* Hard cap GPU texture cache (~96–128 MB LRU), downscale oversized covers to `256×350` (cards) / `1280×720` (single active backdrop), unload off-screen textures aggressively, and pre-resize covers when syncing from Desktop 360Central.
2. **FAT32 Path & 42-Character FATX Filename Limits (`Hdd1:`):**
   - *Mitigation:* Remember Xbox 360 internal `Hdd1:` (FATX) enforces a **42-character filename limit** (unlike USB FAT32's 255 chars!). Sanitize/truncate cached asset filenames and downloaded ROM filenames when targeting `Hdd1:` and keep ROM display titles in SQLite `library.db`.
3. **Modern TLS (TLS 1.2/1.3) Memory & CPU Cost on Xbox 360:**
   - *Mitigation:* Heavy Internet Archive downloads & AI Chat route through the Windows/macOS PC Companion over plain/token-auth LAN HTTP; standalone console downloads use a minimal `mbedTLS` cipher suite strictly for small retro files and XboxUnity assets.
4. **Salvia Boot-Loop Safety:**
   - *Mitigation:* Delete `salvia_handoff.json` before loading the libretro core so any broken ROM falls cleanly back to 360Central on reboot.
5. **XDK Legal Cleanliness in Open-Source Repo:**
   - *Mitigation:* Strict `.gitignore` + CI check verifying zero proprietary Microsoft SDK headers/libraries exist in the repository; only original C++ source and open-source third-party code are committed.

---

## Master Progress Tracker

- [x] **Phase 0:** Shared `consoles.json`, `.txbm` v5, `xbox360-dash/` XDK scaffold, & Desktop one-click XDK build button
- [x] **Phase 1:** Native 60fps D3D9 UI, unified library scanner (Xbox 360 / XBLA / OG / Homebrew / 40 Salvia systems), & native title launching
- [ ] **Phase 2:** Salvia 360 Direct Handoff patch & seamless zero-double-menu retro launching
- [ ] **Phase 3:** Built-in FTP server, File Manager, SMC temps/fan control, `launch.ini` editor, & Desktop Default Drive Builder / non-destructive "Replace Aurora"
- [ ] **Phase 4:** Title Updates & DLC manager, Multi-Disc auto-swap, on-console cover scraper, & themes
- [ ] **Phase 5:** Windows/macOS PC Companion LAN bridge, on-console Discover & AI Chat UI, heavy-download gating & offline PC wishlist
- [ ] **Phase 6:** Standalone lightweight retro downloader, trainers/cheats, LiNK/System Link, hardware soak test & unified release
