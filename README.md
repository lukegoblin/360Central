# 360Central

![Python](https://img.shields.io/badge/Python-3.10%2B-3776AB?logo=python&logoColor=white)
![Flask](https://img.shields.io/badge/Flask-3.0%2B-000000?logo=flask&logoColor=white)
![C++98/XDK](https://img.shields.io/badge/Xbox%20360-Native%20Dashboard%20%2B%20Plugin-107C10)
![Platform](https://img.shields.io/badge/Platform-Windows%20%7C%20macOS%20%7C%20Linux%20%7C%20Xbox%20360-3fb950)

**360Central** is an all-in-one desktop suite (**Windows**, **macOS**, **Linux**) and **native Xbox 360 replacement dashboard (`360Central.xex`)** for discovering, converting, organizing, and playing **Xbox 360 (GOD / XBLA / DLC / Title Updates)**, **Original Xbox**, and **[Salvia 360](https://github.com/danibiker/Salvia)** retro libraries — complete with **direct-boot retro launching**, **perfected Xbox Live anti-ban protection**, **LAN PC Companion pairing**, and **Xbox 360 → PC/Mac Network Audio (Bluetooth Audio Bridge) & Live Video streaming**.

**AI DISCLOSURE:** This project has been planned and designed by a human being, but has been programmed almost totally by Google's Gemini. No art or video content was produced using AI.

---

## First-Use Quick Start

New to 360Central? Here is everything you need to go from a blank USB drive to playing games in four steps *(an interactive 6-step **Spotlight Walkthrough Tour** highlights each tab and control automatically on first launch — with a **Skip** button — and can be reopened anytime via **`? Quick Start`** in the top bar)*:

1. **Sign In (or Continue as Guest):** Sign in with your free **Internet Archive email & password** to unlock login-restricted game archives, or choose **Guest** for public archives, local imports, and drive setup.
2. **Build Your Playable USB Drive (`Drive Builder`):** Plug in a USB flash drive or external HDD, open **Drive Builder**, click your detected drive pill, and press **Build Playable Drive** (check **Format selected drive to FAT32 first** if it's a blank or non-FAT32 drive). 360Central installs the dashboard, retro emulators, BIOS files, and all folders automatically.
3. **Find or Import Games (`Discover` & `Import`):** Search 42+ consoles in **Discover** (or pick Xbox 360, Original Xbox, or retro ROM files you already own in **Import**), click **Download**, and choose **Auto-Sort**. Xbox 360 ISOs automatically convert to FAT32-safe GOD format, retro ROMs sort into their emulator folders, and native 360 games offer matching Title Updates & DLCs.
4. **Browse Your Library & Wireless Play (`Library` & `Companion & Audio/Video`):** Open **Library** to view all installed games with cover art. To route Xbox 360 sound to your PC/Mac's Bluetooth headphones or queue downloads from your TV, open **Drive Builder → Companion & Audio/Video**.

> **Looking for Advanced settings?** Power-user tools live under **Drive Builder → Advanced** (and manual folder paths, FTP settings, or optional AI configuration live under the **Profile** menu in the top-right corner).

---

## Highlights

### Desktop App (Windows `.exe` / macOS `.dmg` / Python Web App)

| Workspace | What It Does |
|-----------|--------------|
| **Discover & Add-ons Finder** | Search [Internet Archive](https://archive.org) across 42+ systems (**Games**, **Packs**, **Title Updates**, **DLC**, **Compat Packs**, or **All**), inspect remote packs before downloading, and pick **Auto-Sort**, **Downloads**, or a specific console in the floating right-side **Download** dock. Installing a native Xbox 360 game automatically offers the **Full Experience Add-ons** modal to grab matching **XboxUnity Title Updates**, **Compatibility Packs**, and **DLCs**. |
| **FAT32-Safe Deep Processing** | Downloads stage on your host SSD first (preventing FAT32 4 GB `"File too large"` errors on Xbox 360 ISOs and multi-disc packs), inspect binary headers + nested archives for deep Auto-Sort, convert Xbox 360 ISOs to GOD in `Games Xbox360`, extract Xbox OG ISOs to `Games Xbox`, validate every Salvia core against its exact readable extensions, rewrite `.cue` paths, and clean up incompatible files. |
| **Download Queue** | Unified **Queue** workspace with global & per-item **Pause / Resume** (HTTP Range mid-file resume), **Retry**, **Remove**, **Clear Finished**, and post-install **Get TUs / DLC / Compat** quick action. |
| **Zero-Lag Unified Library** | Single searchable viewer for Xbox 360 GOD/XBLA/DLC/TU, Original Xbox, all 40 Salvia ROM folders (including nested `fbneo/neocd`, `fbneo/megadrive`, and `mame2003/roms`), and `Downloads`. Covers, STFS icons, title screens, and gameplay snaps hydrate in a non-blocking background pool (`XboxUnity` + GitHub Raw CDN / Libretro fuzzy index). |
| **Import** | Batch-convert and deploy local Xbox 360 `.iso`/`.iso.gz`/GOD/XBLA/DLC/Title Updates, Original Xbox folders/ISOs, **Salvia retro ROMs** (`.gba`, `.nes`, `.sfc`, `.z64`, `.md`, `.pce`, etc.), and archives (`.zip`, `.7z`, `.rar`) directly to USB/HDD or FTP. |
| **Drive Builder (`Playable Drive`, `Companion & Audio/Video`, `Advanced`)** | Clean 3-tab workspace: **Playable Drive** formats USB/HDD drives to **FAT32** (including >32 GB), deploys **BadBuilder** exploit payloads (**ABadAvatar** / **BadUpdate** + **XeUnshackle-Max** with auto-generated `XeUnshackleConfig.txt` for zero-prompt seamless boot, or classic **XeUnshackle** / **FreeMyXe**), **360Central Dashboard** (`Apps/360Central`), optional **Aurora** (`Apps/Aurora`), **Salvia 360** (`Apps/Salvia` + 40 `roms/` folders), **Salvia 360 BIOS Updater** (1-click Internet Archive search & install for missing emulator BIOS files), **XeXMenu**, hardened `launch.ini`, and v5 `.txbm` (with safe handling when previously mapped external drives are unplugged). **Companion & Audio/Video** hosts the **LAN PC Companion Server** and **Xbox 360 Audio (Bluetooth Bridge) & Video Receiver**. **Advanced** houses **1-Click Local XDK Builder** (Windows), **Salvia Direct-Boot Bridge**, **Aurora Migration**, and **Original Xbox `HddX`** compatibility setup. |
| **Optional AI Assistant** | **OFF by default.** Attach an **LM Studio** (local or LAN/Tailscale), **Ollama**, or OpenAI-compatible model under **Profile → AI Settings** to search/budget-download games, locate Xbox 360 **Title Updates / Compatibility Packs / DLCs** (`find_xbox360_addons`), audit/clean folders, sort `Downloads`/`LargeFiles`, or act as an Auto-Sort tiebreaker. |

### Native Xbox 360 Dashboard (`360Central.xex`) & Resident Plugin (`360CentralPlugin.xex`)

| Feature | Details |
|---------|---------|
| **Native 1280×720 60fps D3D9 UI** | Unified Xbox 360, XBLA, Original Xbox, and 40+ Salvia retro library browser with Grid/List views, 5,000-title LRU cover cache, multi-drive scanner (`Hdd1:`, `Usb0:`, `Usb1:`, `IntMu:`), and custom JSON themes (`xbox360-dash/themes/`). |
| **Salvia Direct-Boot Bridge** | Selecting any retro ROM launches directly into Salvia 360 via `Apps/Salvia/salvia_handoff.json` with zero intermediate emulator menu, returning cleanly to 360Central on exit (`salvia-bridge/`). |
| **Full Aurora / DashLaunch Parity & Live Blocking** | Built-in background **FTP Server**, dual-pane **File Manager**, **SMC Temp/Fan Monitor & Control**, **Title Update / DLC / Multi-Disc / Trainers & Salvia `.cht` Cheats**, **LiNK / XLink Kai System Link**, and an interactive **DashLaunch `launch.ini` Editor** with perfected anti-ban Live Blocking (`liveblock`, `livestrong`, `noupdater`, `signnotice`, `xhttp`, 1-click `[Y]` Harden, boot safety badge) plus `contpatch`, `xblapatch`, `licpatch`, `fakelive`, `pingpatch`, `autoswap`, and `fatalreboot`. |
| **On-Console Game Discovery** | Browse Internet Archive directly from the Xbox 360: lightweight (`<150 MB`) retro ROMs download standalone directly on-console, while heavy Xbox 360 / OG Xbox ISOs and `.7z`/`.rar` packs delegate to your linked PC/Mac Companion for host-side GOD conversion and LAN transfer. |
| **Bluetooth Audio Bridge & Live Video Stream** | Streams low-latency **48 kHz stereo PCM audio** over LAN UDP (`36002`) to 360Central Desktop's WebAudio player so your Windows PC or Mac acts as a **Bluetooth audio receiver** for headphones/AirPods/speakers — **both in Dashboard and in-game** via `360CentralPlugin.xex` (`plugin2`). Optional **live video streaming** over TCP (`36003`) toggles directly from the Xbox 360 Quick Menu. |
| **`"360Central Home"` Guide Branding** | `360CentralPlugin.xex` patches Xbox Guide (`hud.xex`) `"Xbox Home"` / `"Return to Xbox Home"` labels to **`360Central Home`** in memory while `launch.ini` `Default` returns directly to `360Central.xex`. |

---

## Quick Start

### 1. Run Desktop App from Source
* **Python 3.10+** (`tkinter` included on standard Windows/macOS installers; on Debian/Ubuntu run `sudo apt install python3-tk`).
* *(Optional)* [`iso2god-rs`](https://github.com/iliazeus/iso2god-rs) on `PATH` for native Rust ISO → GOD acceleration (pure-Python chained SVOD/GOD converter built in).
* *(Optional)* `7z` (7-Zip) on `PATH` (or next to `360Central.exe`) for `.7z`/`.rar` extraction on Windows/Linux (Windows 10/11 and macOS also detect built-in `bsdtar`).

```bash
git clone https://github.com/lukegoblin/360Central.git
cd 360Central
pip install -r requirements.txt
python app.py
```

Open **`http://127.0.0.1:5000`** in your browser.

> **Windows FAT32 Formatting:** Launch your terminal as **Administrator** (or use the tray menu's **Restart as Administrator**) when formatting drives in **Drive Builder**.

### 2. Windows Executable (`360Central.exe`)
```powershell
.\windows\build_exe.ps1
```
*(Or double-click `windows\build_exe.bat`.)* Creates `.build-venv-win`, installs dependencies + `pywebview` (Edge WebView2) + PyInstaller, generates `windows\AppIcon.ico`, and outputs **`dist\360Central.exe`**.
* **Flags:** `-OneDir`, `-Zip`, `-Console`, `-Python "C:\Path\To\python.exe"`.
* **Runtime options:** `--port <N>`, `--browser`, `--no-browser`, `--portable` (or place `portable.txt` next to `360Central.exe`), `--data-dir <PATH>`, `--download-dir <PATH>`.

### 3. macOS Application (`360Central.dmg` / `.app`)
* Open `dist/360Central.dmg` and drag **360Central** to **Applications** (first launch on ad-hoc builds: right-click → **Open**).
* **Rebuild from source:**
```bash
./macos/build_dmg.sh
```

### 4. Xbox 360 Dashboard & Resident Plugin (`360Central.xex` + `360CentralPlugin.xex`)
> **Legal Hygiene Notice:** No proprietary Microsoft Xbox 360 SDK (XDK) headers, libraries, or binaries are committed to this repository (enforced by `scripts/verify_repo_hygiene.py` and CI). Supply your own local XDK via `%XEDK%`.

* **One-Click Build (Windows Desktop App):** Open **Drive Builder → Advanced → 360Central Xbox 360 Dashboard (XDK Build & Deploy)** and click **Build `360Central.xex`**, then **Deploy to Drive**.
* **Command-Line Build (Windows + VS2010 + XDK):**
```powershell
.\xbox360-dash\scripts\build_xex.ps1
```
Compiles both `360Central.xex` and `360CentralPlugin.xex` and packages `dist\360Central-Xbox360.zip` (plus local Drive Builder cache copy). See [`xbox360-dash/BUILD.md`](xbox360-dash/BUILD.md), [`xbox360-plugin/README.md`](xbox360-plugin/README.md), and [`salvia-bridge/README.md`](salvia-bridge/README.md) for details.

---

## Playable Drive Layout (v5)

Running **Drive Builder** or clicking **Auto-Map All** under **Profile → Paths & Target** binds all paths to this layout (v1–v4 `.txbm` drives migrate automatically to v5):

```text
<DRIVE_ROOT>/
├── .txbm                                # v5 unified Desktop + Xbox 360 dashboard metadata
├── launch.ini                           # Hardened DashLaunch config (Default=360Central.xex,
│                                        #   plugin1=hidmouse.xex, plugin2=360CentralPlugin.xex,
│                                        #   liveblock/livestrong/noupdater/contpatch/xblapatch)
├── Apps/
│   ├── 360Central/
│   │   ├── 360Central.xex               # Native Xbox 360 replacement dashboard
│   │   ├── 360CentralPlugin.xex         # Resident Guide ("360Central Home") + In-Game Audio plugin
│   │   ├── consoles.json                # Shared 40+ console manifest
│   │   ├── dashboard.json               # Dashboard settings & PC Companion config
│   │   ├── stream_config.json           # Hot-reloaded Audio/Video stream & Guide branding config
│   │   ├── covers/                      # Synced cover artwork cache
│   │   ├── console_backup/              # Automatic silent first-boot console & launch.ini snapshot
│   │   └── themes/                      # Custom JSON themes
│   ├── Aurora/                          # Optional Aurora Dashboard (coexists cleanly)
│   └── Salvia/                          # Salvia 360, system/ (BIOS), saves/, states/, cheats/, plugins/
│       ├── salvia_handoff.json          # Direct-boot ROM launch handoff
│       └── roms/                        # All 40 Salvia console folders (nes, snes, n64, psx, gba,
│                                        #   fbneo + neocd/megadrive, mame2003/roms, pce, 3do, dos, etc.)
├── BadUpdatePayload/                    # XeUnshackle-Max (+ XeUnshackleConfig.txt) / XeUnshackle / FreeMyXe
├── Content/
│   └── 0000000000000000/
│       └── <TITLE_ID>/
│           ├── 000D0000/                # Xbox Live Arcade (XBLA)
│           ├── 00000002/                # DLC / Compatibility Packs
│           └── 000B0000/                # Title Updates (TU)
├── Downloads/                           # Default destination for unspecified downloads
├── Emulators/                           # Standalone emulators
├── Games Xbox/                          # Original Xbox extracted titles (default.xbe)
├── Games Xbox360/                       # Xbox 360 Games on Demand (<TITLE_ID>/00007000/)
└── Homebrew/
    ├── XeXMenu/
    ├── Simple360NANDFlasher/
    └── HddCompatPartitionFixer/
```

---

## Using Audio Bluetooth Bridge & Video Streaming

1. Pair your Bluetooth headphones, AirPods, or speakers to your Windows PC or Mac as usual.
2. Open **360Central Desktop → Drive Builder → Companion & Audio/Video → Xbox 360 Audio (Bluetooth Bridge) & Video Receiver** and click **Listen on PC / Bluetooth Output** (or pair via **PC Companion Server** so the receiver auto-starts whenever you toggle streaming on the console).
3. On your Xbox 360, press **Start → Audio (Bluetooth Bridge) & Video Stream...**:
   - Toggle **Network Audio Stream (PC BT Bridge)** to **ON** (press **`[X]`** to send a stereo calibration chime).
   - Optionally toggle **Network Video Stream** to **ON** and click **Show Video Feed** on your PC/Mac.
   - Ensure **Resident Plugin (`plugin2`)** is **Registered** so audio streaming continues in-game and the Xbox Guide displays **`360Central Home`**.

---

## Developer Documentation

* [`IMPLEMENTATION.md`](IMPLEMENTATION.md) — Full architecture guide, binary parsers, GOD converter, v5 `.txbm`, PC Companion & Stream protocols, REST API reference, and extension recipes.
* [`xbox360-dash/BUILD.md`](xbox360-dash/BUILD.md) — Xbox 360 XDK / VS2010 build guide.
* [`xbox360-plugin/README.md`](xbox360-plugin/README.md) — Resident Guide & in-game audio plugin guide.
* [`salvia-bridge/README.md`](salvia-bridge/README.md) — Salvia 360 Direct-Boot bridge patch guide.
* [`shared/companion_api.md`](shared/companion_api.md) & [`shared/stream_protocol.md`](shared/stream_protocol.md) — Wire protocol specs.

---

## Troubleshooting

* **Login rejected on Internet Archive:** Enter the **email address** tied to your archive.org account (not your screenname).
* **Drive Builder can't auto-download a release:** GitHub unauthenticated API rate limits (60 req/hr) can throttle fetches — expand **Optional Local `.zip` Overrides** to supply any archive locally.
* **Windows FAT32 format says access denied:** Close Explorer windows pointing at the drive and restart as Administrator (or use the system tray's **Restart as Administrator** option).
* **No Bluetooth audio on PC/Mac:** Ensure the Xbox 360 and PC/Mac are on the same LAN, Windows Firewall / macOS Firewall allows UDP `36002` (and TCP `36003` for video), and you clicked **Listen on PC / Bluetooth Output** in Drive Builder.
* **Original Xbox games won't boot on 360:** Connect to FTP and click **Check Drive** under **Drive Builder → Advanced → Original Xbox (HddX) Setup** to confirm `/HddX/Compatibility` is installed.

---

## Acknowledgements

360Central builds on the work of the preservation and Xbox 360 homebrew communities:

* [Internet Archive](https://archive.org) & [`internetarchive`](https://github.com/jjjake/internetarchive)
* [TinyXbox360BackupManager](https://github.com/jeanmatthieud/TinyXbox360BackupManager)
* [BadBuilder](https://github.com/Pdawg-bytes/BadBuilder)
* [Salvia 360](https://github.com/danibiker/Salvia)
* [Aurora Dashboard](https://consolemods.org/wiki/Xbox_360:Aurora)
* [Xbox360BadUpdate](https://github.com/grimdoomer/Xbox360BadUpdate), [ABadAvatar](https://github.com/Bibarub/ABadAvatar), [XeUnshackle-Max](https://github.com/klofi/XeUnshackle-Max), [XeUnshackle](https://github.com/Byrom90/XeUnshackle), [FreeMyXe](https://github.com/InvoxiPlayGames/FreeMyXe)
* [iso2god-rs](https://github.com/iliazeus/iso2god-rs), [XboxUnity](https://xboxunity.net), [Libretro Thumbnails](https://thumbnails.libretro.com)

## License

Provided as-is for personal game preservation and backup management. Respect applicable copyright laws and only back up or download software you are legally permitted to possess.
