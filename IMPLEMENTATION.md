# 360Central — Implementation & Developer Guide

This document explains how **360Central** is structured across the **Desktop App** (Python/Flask + vanilla ES6 SPA + native Windows/macOS wrappers), the **Native Xbox 360 Replacement Dashboard (`360Central.xex`)**, the **Resident System Plugin (`360CentralPlugin.xex`)**, the **Salvia 360 Direct-Boot Bridge**, and the **LAN PC Companion / Network Audio-Video Streaming** subsystems.

---

## 1. Repository Architecture

```text
360Central/
├── app.py                        # Flask REST API, auth, queue, AI runner, Companion, Stream & OBS routes
├── xbox360_manager.py            # Binary parsers, XISO/GOD builder, deep auto-sort, FAT32 formatter,
│                                 #   v5 .txbm, Drive Builder, Salvia BIOS Updater, Add-on matcher & AssetPrefetcher
├── ai_assistant.py               # Optional LM Studio / Ollama / OpenAI-compatible 15-tool agent (OFF by default)
├── companion_server.py           # Cross-platform LAN PC Companion (UDP 36000 + PIN/token + LAN HTTP 36001 + OBS scope)
├── stream_receiver.py            # PC-offloaded Xbox 360 Audio (UDP 36002 C360A1 reorder/PLC) & Video (TCP 36003
│                                 #   C360V1 tile decoder + Xbox360VideoEncoder 720p Lanczos/UnsharpMask JPEG thread)
├── requirements.txt              # flask, internetarchive, requests, Pillow>=10.0
├── shared/
│   ├── consoles.json             # Single source of truth for all 40+ console IDs, folders & extensions
│   ├── txbm_schema.json          # Unified v5 .txbm schema shared by Desktop and Xbox 360 Dashboard
│   ├── companion_api.md          # PC Companion LAN discovery, pairing & remote-queue wire spec
│   └── stream_protocol.md        # C360A1 UDP PCM audio, C360L1 loading, C360P1 pad & C360V1 TCP chunked tile spec
├── templates/
│   ├── index.html                # Multi-tab workspace (Discover, Queue, Library, Import, Drive Builder,
│   │                             #   Stream & Link, AI Chat) + Spotlight Walkthrough Tour
│   └── login.html                # Internet Archive / Guest auth view with horizontal 360Central logo
├── static/
│   ├── app.js                    # Central360 SPA controller (Spotlight Tour, Fetch-Canvas MJPEG, WebAudio, polling)
│   ├── c360_audio_worklet.js     # Shared AudioWorkletProcessor (Catmull-Rom resampler, DC blocker, adaptive jitter + PLL)
│   ├── style.css                 # Responsive dark CSS design system
│   ├── app_icon.png              # 500x500 Xbox 360 orb app icon (favicon + source for .icns / .ico)
│   └── app_logo.png              # Horizontal orb + "360 Central" wordmark logo (header, login, desktop splash)
├── xbox360-dash/                 # Native C++98 / xsdk / VS2010 Xbox 360 Dashboard (360Central.xex)
│   ├── CMakeLists.txt            # Open-source xenosworks/xsdk CMake build (Dashboard + Resident Plugin)
│   ├── 360CentralDash.sln        # VS2010 solution (360CentralDash + 360CentralPlugin)
│   ├── 360CentralDash.vcxproj    # Xbox 360 XDK project (25 translation units, zero XDK files committed)
│   ├── xex.xml                   # XEX2 TitleID (360C0001) & privileges manifest
│   ├── BUILD.md                  # Local XDK / xsdk / VS2010 build guide
│   ├── scripts/
│   │   ├── build_xex.ps1         # Automated MSBuild compiler for Dashboard + Plugin -> ZIP
│   │   ├── build_xsdk.sh         # Automated open-source xenosworks/xsdk compiler -> ZIP
│   │   └── package_dash.py       # Pure-stdlib XEX2 validator & Apps/360Central/ release packager
│   ├── themes/                   # Built-in JSON themes (360central-dark, aurora-blue, retro-crt, etc.)
│   └── src/
│       ├── main.cpp              # 60fps D3D9 loop, silent first-boot console backup, overlays, services, video capture
│       ├── core/                 # config.{h,cpp} (v5 .txbm, JSON, C360_PRIu64), library_db.{h,cpp}
│       ├── parsers/              # library_scanner, stfs_parser, xex_xbe_parser
│       ├── launcher/             # launcher (XEX/XBE/GOD), multi_disc, salvia_handoff
│       ├── services/             # asset_loader, companion_client, direct_download (<150MB),
│       │                         #   file_manager, ftp_server, launch_ini (Live Blocking + patches),
│       │                         #   smc_hardware, stream_bridge, system_link, title_updates, trainers_cheats
│       └── ui/                   # bitmap_font, dashboard_ui (16 overlays), input, texture_cache (LRU), theme_engine
├── xbox360-plugin/               # Resident DashLaunch plugin (360CentralPlugin.xex on plugin2)
│   ├── 360CentralPlugin.vcxproj  # Release & Debug Xbox 360 DLL/XEX project
│   ├── plugin_xex.xml            # System plugin XEX privileges
│   ├── README.md                 # Plugin installation & architecture docs
│   └── src/
│       ├── plugin_main.cpp       # XDK variant: hud.xex patcher + XAudio hardware bus tap
│       └── plugin_xsdk.c         # Clean-room xsdk variant (zero FPU/VMX/libc, <1 MB BSS at 0x91580000):
│                                 #   5.1/stereo audio + 30fps timebase pipelined tile capture + Guide branding
├── salvia-bridge/                # Open-source Salvia 360 Direct-Boot bridge patch & handoff helper
│   ├── direct_boot.patch         # Patch for Salvia 360 direct ROM launch via salvia_handoff.json
│   ├── README.md                 # Integration instructions
│   └── src/                      # salvia_direct_boot.{h,cpp}
├── scripts/
│   └── verify_repo_hygiene.py    # CI gate: zero XDK files, JSON schemas, themes & .vcxproj sync
├── windows/                      # Standalone Windows .exe (launcher.py, make_icon.py, Edge WebView2, tray, build_exe.ps1)
├── macos/                        # Native macOS .app/.dmg (360CentralApp.m, make_icon.m, WKWebView, build_dmg.sh)
└── .github/workflows/
    ├── ci.yml                    # C++98 -Werror compile (25 dash units + plugin), py_compile & hygiene gate
    └── release.yml               # Unified Windows (.exe) + macOS (.dmg) + Xbox 360 / Salvia Bridge release
```

### Runtime Files (Auto-Generated, Git-Ignored)
*(Source mode: project root; Windows `.exe`: `%LOCALAPPDATA%\360Central` unless `--portable`/`portable.txt`; macOS `.app`: `~/Library/Application Support/360Central`.)*

| File / Folder | Purpose |
|---------------|---------|
| `config.json` | Persists `download_folders` (system paths + all 40 Salvia console paths), `target` settings (Local/USB or FTP, v5 `.txbm`, `cover_source`, `auto_extract_validate`, `auto_sort_all_consoles`), `stream_settings` (`obs_enabled`, `pc_upscale_720p`), and AI settings. |
| `companion_state.json` | Persists opt-in LAN Companion toggle, 6-digit pairing PIN, ports (`36000`/`36001`), and paired console bearer tokens. |
| `download_history.json` | Newest-first ring buffer (max 500 entries) of downloads, destinations, and conversion notes. |
| `.secret_key` | Persisted 256-bit Flask session key. |
| `cache/assets/` | Cached covers, title screens, gameplay snaps, STFS PNG icons, and 7-day `_libretro_idx_*.json` indexes. |
| `cache/packages/` | Cached GitHub/local Drive Builder release zips (`360Central-Xbox360-local.zip`, Salvia, Aurora, BadBuilder). |
| `cache/staging/` | Ephemeral host-SSD staging directories for >4 GB FAT32-safe ISO/GOD conversion and archive extraction. |
| `logs/backend.log` | Rotating desktop launcher log file. |

---

## 2. Core Desktop Engine (`xbox360_manager.py`)

### 2.1 Binary Format Parsers & GOD Converter
* **`XISOReader` (XDVDFS):** Probes five partition offsets (`0x00000000`, `0x02080000` XGD3, `0x0FD90000` XGD2, `0x18300000` Xbox OG Redump, `0x00040000`) for `MICROSOFT*XBOX*MEDIA`, walking directory trees iteratively with cycle and path-traversal protection (`is_within_dir`).
* **`parse_xex2_bytes` / `parse_xbe_bytes` / `parse_stfs_header`:** Extracts `title_id`, `media_id`, disc number/count, content type (`00007000` GOD, `000D0000` XBLA, `00000002` DLC/Compat, `000B0000` Title Update, `00005000` OG GOD), UTF-16 display titles, and embedded STFS PNG icons.
* **Chained SVOD/GOD Converter (`convert_iso_to_god`):** Uses external `iso2god`/`iso2god-rs` when present; otherwise runs a pure-Python SVOD builder emitting FAT32-safe `~169.6 MB` `DataXXXX` parts with reverse SHA-1 master hash chaining and a `0xB000` `LIVE` header.

### 2.2 Deep Auto-Sort, Add-ons Matcher & Salvia BIOS Updater
* **`detect_console_binary_magic` & `detect_console_deep`:** Checks binary headers (`XEX2`, `XBEH`, `STFS`, `XISO`, console ROM headers), recursively unpacks nested archives (`.zip`, `.7z`, `.rar`, `.gz`, `.tar.gz`, depth ≤ 3), and scores extensions + Internet Archive context to route every file accurately across Xbox 360, Original Xbox, and all 40 Salvia cores (rewriting `.cue` `FILE` paths and cleaning incompatible files).
* **Xbox 360 Add-ons Matcher (`fetch_xbox360_addons_for_game` / `install_xboxunity_title_update`):** Resolves Title IDs and searches **XboxUnity** (Title Updates with direct `Download.php` install to `Content/0000000000000000/<TID>/000B0000/`) plus **Internet Archive** (Compatibility Packs, DLCs, and archived TUs). Wired into Discover search filters, the post-install **Full Experience Add-ons** modal, and the AI `find_xbox360_addons` tool.
* **Salvia 360 BIOS Updater (`inspect_salvia_bios_status` / `update_salvia_bios_files`):** Inspects `Apps/Salvia/system/` against the full table of required/recommended BIOS filenames (PS1, Sega CD, PC Engine CD, Neo Geo, GBA, Atari, Amiga, MSX, 3DO, etc.), searches Internet Archive using verified keyword queries, extracts matching BIOS files cleanly into `Apps/Salvia/system/`, and reports installed vs. missing status directly inside the Drive Builder card.

### 2.3 Storage Targets, v5 `.txbm`, Unmounted Drive Guard & Playable Drive Builder
* **`LocalTarget` & `FTPTarget`:** Share a uniform interface and auto-migrate v1–v4 `.txbm` files to **v5** (`shared/txbm_schema.json`), adding `dashboard_path` (`Apps/360Central`), `default_dashboard`, `salvia_handoff_path`, and `covers_path`.
* **Unmounted External Drive Protection (`_is_unmounted_external_path` / `_ensure_mounted_dir`):** Detects unplugged macOS `/Volumes/<Drive>` (and removable Linux/Windows) mounts before touching the filesystem, returning friendly `"Target drive is not connected"` responses and `target_connected: false` instead of `[Errno 13] Permission denied`.
* **Batch Local Importer (`/api/import/{inspect,deploy}`):** Supports Xbox 360 ISOs/GOD/XBLA/DLC/Title Updates, Original Xbox ISOs/folders, and **Salvia retro ROMs** (matched directly against `shared/consoles.json` extensions), plus `.zip`/`.7z`/`.rar` packs.
* **Drive Formatter (`is_safe_formattable_drive` / `format_drive_fat32`):** Protects OS/host volumes and supports >32 GB FAT32 via Win32 IOCTLs/`fat32format` (Windows), `diskutil ... MBRFormat` (macOS), and `mkfs.vfat` (Linux).
* **Seamless ABadAvatar Boot & Hardened `launch.ini` (`build_playable_drive`):** Defaults Post-Exploit Bootstrap to **`xeunshackle_max`** (`klofi/XeUnshackle-Max` with `Byrom90/XeUnshackle` fallback) and writes `BadUpdatePayload/XeUnshackleConfig.txt` (`AutoStartDelay=1.50`, `PlayVideo=0`, `ShowKeys=0`, `VideoVolume=100`) so consoles launch straight into `360Central.xex` with zero `< BACK` prompt. Sets `Default = Usb:\Apps\360Central\360Central.xex` (or chosen dash), `plugin1` (`hidmouse.xex`), auto-registers `plugin2 = Usb:\Apps\360Central\360CentralPlugin.xex` when present, enables full Xbox Live anti-ban protection (`liveblock`, `livestrong`, `noupdater`, `signnotice`, `xhttp`), and enables Aurora/DashLaunch content/XBLA patches (`contpatch`, `xblapatch`, `licpatch`, `fakelive`, `pingpatch`, `autoswap`, `fatalreboot`).

### 2.4 Non-Blocking Cover Prefetcher (`AssetPrefetcher`)
* Instant disk-only lookups for `/api/library/asset/...` backed by a 2-worker daemon thread pool querying XboxUnity and Libretro (`raw.githubusercontent.com/libretro-thumbnails/...` with 7-day cached indexes and 3-tier sequel-safe fuzzy matching).

---

## 3. Native Xbox 360 Dashboard (`xbox360-dash/`) & Resident Plugin (`xbox360-plugin/`)

All Xbox 360 C++ code strictly adheres to **C++98 / VS2010 XDK** (verified in CI with `clang++ -std=c++98 -Wall -Wextra -Werror -pthread` and using `C360_SNPRINTF` + `C360_PRIu64` for VS2010 `%I64u` compatibility).

* **Library & UI (`src/core/`, `src/parsers/`, `src/ui/`):** Scans `Hdd1:`, `Usb0:`, `Usb1:`, and `IntMu:` in a background thread, parses GOD/STFS/XEX/XBE/ROMs against `shared/consoles.json`, manages a bounded LRU D3D9 texture cache tested to 5,000 ROMs + 5,000 covers, and renders 16 interactive overlays (`OVERLAY_QUICK_MENU`, `OVERLAY_FILE_MANAGER`, `OVERLAY_DASHLAUNCH`, `OVERLAY_SMC_FTP`, `OVERLAY_DISCOVER`, `OVERLAY_QUEUE`, `OVERLAY_THEMES`, `OVERLAY_STREAMING`, `OVERLAY_SYSTEM_LINK`, etc.).
* **Salvia Direct-Boot (`src/launcher/salvia_handoff.cpp` & `salvia-bridge/`):** Writes `Apps/Salvia/salvia_handoff.json` with core key, ROM path, and return XEX path, launches `Salvia.xex`, and displays session play-time toast upon returning.
* **System Services (`src/services/`):**
  * `ftp_server.cpp` — Built-in passive/active FTP server (`PASV`/`PORT`/`RETR`/`STOR`/`SIZE`/`DELE`/`MKD`/`RMD`) with Drive root mounting.
  * `launch_ini.cpp` — Full INI parser/writer with `EvaluateLiveSafety()` anti-ban auditor, 1-click `[Y]` Harden, and `plugin1..plugin5` management.
  * `smc_hardware.cpp` — Xbox 360 SMC temperature telemetry and safe manual/target fan control (`>=45%` safe floor).
  * `companion_client.cpp` & `direct_download.cpp` — UDP broadcast PC discovery (`36000`), PIN pairing, heavy-file gating (`>=150 MB`, Xbox 360/OG ISOs, `.7z`/`.rar` → PC Companion; lightweight retro ROMs → standalone on-console HTTP download).
  * `stream_bridge.cpp` — Sends `C360A1` UDP 48 kHz 5.1/stereo `s16le` PCM packets (with real-time paced stereo test chime), resolves EDRAM render targets via `device->Resolve(D3DRESOLVE_RENDERTARGET0, ...)` into `D3DFMT_LIN_A8R8G8B8`, enables `TCP_NODELAY` with coalesced header sends for `C360V1` video frames (default `640×360 @ 30 fps`), and provides `PatchUtf16GuideHomeBuffer` (UTF-16BE & UTF-16LE).
* **Resident Plugin (`xbox360-plugin/src/plugin_xsdk.c` & `plugin_main.cpp`):** Loaded via DashLaunch `plugin2`. The clean-room `plugin_xsdk.c` build (strictly zero FPU/VMX/libc, `< 1 MB` BSS at `0x91580000`) intercepts XAudio (`XAudioSubmitRenderDriverFrame` via bounded spin-try lock + 32-slot 170 ms ring buffer + linear headroom preservation & `c360_soft_clip_s16`), captures Xenos 2D macro-tiled frontbuffers on Core 2 HW Thread 5 using an exact 49.875 MHz 30 fps timebase pacer, deferred macro-tile `dcbf` cache eviction + `dcbt` prefetch, and pipelined 128 KB `C360_VIDEO_FLAG_MORE_TILES` TCP chunks, sends `0xFE` / `C360L1` Game Loading transitions across title launches, and patches `hud.xex` Guide labels to **`360Central Home`**.

---

## 4. LAN PC Companion, PC-Offloaded Stream Receiver & OBS Studio Integration

* **`companion_server.py` (`CompanionManager`):** Opt-in UDP `36000` discovery responder (`360CENTRAL_DISCOVER_V1`), cryptographic 6-digit PIN rotation, persistent per-console bearer tokens, and dedicated threaded Werkzeug LAN HTTP listener (`0.0.0.0:36001`) scoped strictly to `/api/companion/*` and `/obs/*` (`_make_lan_scoped_wsgi`) so the Desktop WebView stays bound to `127.0.0.1` while serving stable permanent OBS URLs across restarts.
* **`stream_receiver.py` (`StreamReceiverManager` & `Xbox360VideoEncoder`):**
  * **Audio (UDP `36002`, `C360A1`):** Receives 48 kHz Stereo/5.1 PCM with a 10 ms sequence-ordered UDP jitter/reorder buffer (`audio_reordered`), 1–2 packet fade-out Packet Loss Concealment (`audio_plc_concealed`), frozen-loop emulator exit beep suppression, RMS VU meter, real-time 20 ms wall-clock paced WAV streaming (`iter_audio_wav_stream`), and coalesced `<HHI` framed chunks (`iter_audio_framed_chunks`) feeding the shared [`static/c360_audio_worklet.js`](static/c360_audio_worklet.js) `c360-pcm-player` processor (4-point Catmull-Rom cubic Hermite resampler, 12 Hz per-channel DC blocker, adaptive 50–90 ms jitter buffer, and `±0.35%` clock-drift PLL).
  * **Video (TCP `36003`, `C360V1`):** Assembles single- or multi-chunk `CODEC_TILE_565` deltas (`VIDEO_FLAG_MORE_TILES`) into a flat RGB565 bytearray canvas (`_VideoCanvasDecoder`) with zero per-tile PIL object churn, then hands snapshots via a single-slot mailbox to the dedicated `Xbox360VideoEncoder` thread for C-native `BGR;16` decoding, bicubic half-tile restoration, optional Lanczos/Bicubic `1280×720` upscaling + `UnsharpMask`, and Pillow JPEG encoding (with pure-Python BMP fallback if Pillow is absent). Uniform `1280×720` JPEG standby probes and `C360L1`/`0xFE` Game Loading screens prevent OBS Media Source resolution/codec resets.
  * **Desktop & OBS Renderers (`static/app.js` & `/obs/stream`):** Stream multipart `/api/stream/video.mjpg` and `/obs/video.mjpg` via `Fetch → createImageBitmap → <canvas>` with 4 s stall watchdogs (`bmp.close()` memory hygiene) and zero-flicker rendering.

---

## 5. Backend (`app.py`) & REST API Summary

* **Concurrency:** `config_lock`, `history_lock`, `tasks_lock`, and `deploy_jobs_lock` guard shared state; `cancel_all_background_work()` cleanly shuts down downloads, AI runs, Companion listeners, and `STREAM_RX` on desktop exit.
* **AI Assistant (`ai_assistant.py`):** Streams reasoning + tool calls via SSE (`/api/ai/stream/<id>`) with 15 registered tools (`list_supported_consoles`, `search_archive`, `inspect_archive_files`, `browse_archive_pack`, `find_specific_games`, `find_xbox360_addons`, `collect_games_by_budget`, `queue_downloads`, `get_queue_status`, `get_library_summary`, `inspect_unsorted_folders`, `sort_unsorted_folders`, `delete_unsorted_files`, `audit_console_folder`, `cleanup_console_folder`).

| Group | Endpoints | Methods | Notes |
|-------|-----------|---------|-------|
| Health / Drives | `/api/health`, `/api/drives` | GET | Launcher readiness & removable drive detection |
| Auth | `/login`, `/auth`, `/auth/guest`, `/logout` | GET/POST | IA `get_auth_config` + `xauthn` fallback |
| Discover & Add-ons | `/api/search`, `/api/item/<id>/files`, `/api/console-config`, `/api/addons/search`, `/api/addons/install-tu` | GET/POST | IA search (`games`, `packs`, `tu`, `dlc`, `compat`, `all`), pack browser & XboxUnity TU installer |
| Download Queue | `/api/download`, `/api/queue`, `/api/queue/pause`, `/api/queue/resume`, `/api/queue/<id>/{pause,resume,retry}`, `/api/queue/<id>` (DELETE), `/api/queue/clear-{finished,all}` | GET/POST/DELETE | Pausable/resumable (HTTP Range) queue with host-SSD FAT32 staging |
| Library & Assets | `/api/library`, `/api/library/delete`, `/api/library/asset/<con>/<key>/<type>`, `/api/library/assets/{prefetch,status}`, `/api/library/refresh-assets`, `/api/library/{audit,cleanup}` | GET/POST | Unified library catalog, non-blocking cover hydration & folder audit/cleanup |
| Paths / Target / Import | `/api/download-folders`, `/api/paths/map-drive`, `/api/target/{config,connect}`, `/api/import/{inspect,deploy,status/<id>,cancel/<id>}` | GET/POST | v5 `.txbm` Auto-Map All, Local/FTP targets & batch importer |
| Drive Builder & BIOS | `/api/drive/{inspect,build,clean-system-updates}`, `/api/salvia/bios-{status,updater,updater/status,import-local}`, `/api/og/compat-{status,install}` | GET/POST | FAT32 format, BadBuilder, 360Central/Aurora/Salvia deploy, Salvia BIOS Updater & `HddX` compat |
| Dashboard XDK & Salvia Bridge | `/api/dashboard/{toolchain,build,build/<id>,deploy,migration-inspect}`, `/api/salvia/{bridge-status,export-patch}` | GET/POST | Local XDK 1-click build/deploy, Aurora migration & Salvia Direct-Boot bridge |
| PC Companion (LAN) | `/api/companion/server/{config,toggle}`, `/api/companion/{pair,status,discover/search,queue,queue/add,queue/pause,queue/resume,ai/run,ai/status/<id>,addons-for-game,sync-wishlist,stream/config}` | GET/POST | UDP discovery, PIN pairing, console remote search/queue/AI/add-ons & stream auto-start |
| Audio/Video Stream | `/api/stream/{status,toggle,settings,obs/toggle,audio.pcm,video.mjpg}` | GET/POST | Receiver control, PC 720p upscale toggle, OBS toggle, framed PCM & multipart MJPEG |
| OBS Studio Sources | `/obs/{stream,audio_worklet.js,video.mjpg,audio.wav,audio.pcm}` | GET | Browser Source (`Fetch→Canvas` + AudioWorklet) & Media Sources (localhost & LAN `36001`) |
| AI Assistant | `/api/ai/{settings,models,run,stream/<id>,status/<id>,cancel/<id>}` | GET/POST | Optional SSE-streaming tool-calling agent |
| History & Pickers | `/api/download-history`, `/api/download-history/<id>`, `/api/browse-{folder,files}` | GET/POST/DELETE | Persistent history & native Win32/AppleScript/Tk pickers |

---

## 6. Verification, CI & Extending 360Central

* **CI Gate (`.github/workflows/ci.yml`):** Verifies repo hygiene/manifests via `scripts/verify_repo_hygiene.py`, compiles all Python modules with `py_compile`, compiles all 25 C++98 dashboard units (`-std=c++98 -Wall -Wextra -Werror -pthread`), and builds both `360Central.xex` and `360CentralPlugin.xex` via clean-room `xenosworks/xsdk` + `build_xsdk.sh`.
* **Adding a New Salvia Emulator Core:** Add the core to `shared/consoles.json` (plus Libretro mapping in `LIBRETRO_SYSTEM_MAP` in `xbox360_manager.py`). Both the Desktop app (`app.py`) and native Xbox 360 Dashboard (`xbox360-dash`) consume `shared/consoles.json` directly.
* **Adding a New Xbox 360 Dashboard Source File:** Add it to `xbox360-dash/360CentralDash.vcxproj` and `.github/workflows/ci.yml`; `scripts/verify_repo_hygiene.py` enforces `.vcxproj` sync automatically.
