# 360Central — Implementation & Developer Guide

This document explains how **360Central** is structured, how binary parsing, GOD conversion, deep auto-sorting, FAT32-safe staging, non-blocking cover prefetching, and drive formatting work under the hood, and how to extend the codebase cleanly.

---

## 1. Architecture Overview

360Central is a zero-build, local-first Python/Flask application with a vanilla ES6 single-page dashboard, plus optional standalone native desktop builds for **Windows** (PyInstaller `.exe` + dark Win10/11 Edge WebView2 window + Win32 system tray) and **macOS** (Cocoa + `WKWebView` `.app`/`.dmg`):

```text
360Central/
├── app.py                  # Flask routes, auth, config/history store, download/import workers & REST API
├── xbox360_manager.py      # Binary parsers, XISO reader, SVOD/GOD builder, deep auto-sort, targets, formatter & AssetPrefetcher
├── ai_assistant.py         # Optional OpenAI-compatible / LM Studio tool-calling agent & Auto-Sort tiebreaker (OFF by default)
├── requirements.txt        # flask, internetarchive, requests
├── templates/
│   ├── index.html          # Four-tab workspace (Discover, Library, Import, Drive Builder), side download dock & modals
│   └── login.html          # Internet Archive / Guest auth view
├── static/
│   ├── app.js              # Central360 SPA controller (state, event delegation, polling, background cover hydration)
│   └── style.css           # Responsive, overflow-safe dark CSS design system
├── windows/
│   ├── launcher.py         # Standalone Windows .exe entrypoint (embedded Werkzeug server, native dark Edge WebView2 window, Win32 tray, single-instance restore, portable mode)
│   ├── make_icon.py        # Pure-Python multi-resolution AppIcon.ico generator (16–256 px)
│   ├── version_info.txt    # Windows PE Version Info metadata resource
│   ├── build_exe.ps1       # End-to-end PyInstaller Windows .exe builder (-OneDir, -Zip, -Console, -Python)
│   └── build_exe.bat       # CMD / Explorer wrapper for build_exe.ps1
└── macos/
    ├── 360CentralApp.m     # Cocoa + WKWebView launcher managing the PyInstaller Flask child process
    ├── make_icon.m         # Programmatic CoreGraphics AppIcon.icns generator
    ├── Info.plist          # macOS app bundle metadata & volume/folder usage descriptions
    └── build_dmg.sh        # End-to-end PyInstaller + clang + codesign + DMG build script
```

### Runtime Files (auto-generated, git-ignored)
*(In source mode these live in the project root; in the Windows `.exe` they default to `%LOCALAPPDATA%\360Central` unless `--portable` / `portable.txt` is used; in the macOS `.app` they live in `~/Library/Application Support/360Central`.)*
| File / Folder | Purpose |
|---------------|---------|
| `config.json` | Persists `download_folders` (`all`, `apps`, `aurora`, `salvia`, `roms_root`, `badupdate`, `emulators`, `homebrew`, `xbox360`, `xbox360_content`, `xbox_og`, and all 40 Salvia console paths) and `target` settings (Local/USB or FTP, v4 `.txbm`, `cover_source`, `auto_extract_validate`, `auto_sort_all_consoles`). |
| `download_history.json` | Newest-first ring buffer (max 500 entries) of download attempts, destinations, and auto-sort/conversion notes. |
| `.secret_key` | Persisted 256-bit Flask session key so login survives debug reloads. |
| `cache/assets/` | Cached boxart, title screens, gameplay snaps, extracted STFS PNG icons, and 7-day `_libretro_idx_*.json` system indexes. |
| `cache/packages/` | Cached GitHub release zips for the Playable Drive Builder. |
| `cache/staging/` | Ephemeral host-SSD staging directories used during downloads, deep auto-sort probing, and >4 GB FAT32 conversion/extraction. |
| `logs/backend.log` | Rotating desktop launcher log file (Windows `.exe` under `%LOCALAPPDATA%\360Central\logs\`; macOS `.app` under `~/Library/Logs/360Central/`). |
| `instance.json` | Active PID/port lockfile used by the Windows launcher for single-instance handoff. |

---

## 2. Core Engine (`xbox360_manager.py`)

### 2.1 Binary Format Parsers
* **`XISOReader` (XDVDFS):** Probes five standard partition offsets (`0x00000000` trimmed XISO, `0x02080000` XGD3, `0x0FD90000` XGD2, `0x18300000` Xbox OG Redump, `0x00040000` alt) for the `MICROSOFT*XBOX*MEDIA` magic at `offset + 32 * 2048`. Walks directory trees iteratively with cycle detection and path-traversal protection (`is_within_dir`).
* **`parse_xex2_bytes`:** Reads the `XEX2` optional header table for key `0x00040006` (Execution Info) to extract `title_id`, `media_id`, `version`, `base_version`, `platform`, `executable_type`, `disc_number`, and `disc_count`.
* **`parse_xbe_bytes`:** Reads `XBEH` base/certificate virtual addresses to extract Original Xbox `title_id` and UTF-16LE game title.
* **`parse_stfs_header`:** Reads `CON `, `LIVE`, and `PIRS` containers to extract content type (`00007000` GOD, `000D0000` XBLA, `00000002` DLC, `000B0000` Title Update, `00005000` Xbox OG GOD), Title ID, Media ID, UTF-16BE display/title names, and optional embedded PNG thumbnail (`0x1712` length + `0x171A` payload).

### 2.2 Chained SVOD / GOD Converter (`convert_iso_to_god`)
Xbox 360 base games convert to **Games on Demand (GOD)** under `Games Xbox360/<TITLE_ID>/00007000/` (while XBLA, DLC, and Title Updates remain in `Content/0000000000000000/<TITLE_ID>/`):
1. Uses external `iso2god` / `iso2god-rs` on `PATH` when available (`_locate_god_output`).
2. Otherwise runs the built-in pure-Python SVOD builder:
   * Streams the game partition in `0x1000`-byte (4 KB) blocks, grouping up to 204 blocks per sub-hash table and up to 203 sub-hash tables per `DataXXXX` part (`~169.6 MB` per part, always FAT32-safe).
   * **Reverse Master Hash Chaining:** Chains `SHA1(Data{N+1}.master_table)` into slot 203 (bytes `4060..4080`) of `Data{N}` back to `Data0000`, using `SHA1(Data0000.master_table)` as the SVOD root hash.
   * Writes the `0xB000`-byte `LIVE` container header (`_build_god_header`) with an unrestricted full license at `0x022C`, 24-bit LE block count at `0x0392`, part count at `0x039D`, UTF-16BE titles, and header SHA-1 at `0x032C`.

### 2.3 Deep Auto-Sort & Recursive Archive Extraction
* **`detect_console_binary_magic` & `detect_console_deep`:** Identifies downloaded files before routing by checking:
  1. Binary headers/magic (`XEX2`, `XBEH`, `STFS`, `XISO`, `NES`/`FDS`, `N64` byte-orders, `GBA`/`GB` Nintendo logos, `LYNX`, `IWAD`/`PWAD`, `PACK`, `SEGA 32X`/`SEGA MEGA DRIVE`/`SEGA GENESIS`, `SEGADISCSYSTEM`, `3DO` Opera FS, `PLAYSTATION`/`SYSTEM.CNF`, `PC Engine CD-ROM`, `Amiga CD32`, `NeoGeo CD`).
  2. Recursive inspection of nested folders and nested archives (`.zip`, `.7z`, `.rar`, `.gz`, `.tar.gz`, `.tgz` up to depth 3 via `_extract_archive_recursive`).
  3. Extension voting + Internet Archive item title/identifier context clues (`detect_console_from_context`) to disambiguate shared extensions like `.zip`, `.bin`, `.cue`, `.iso`, and `.chd`.
* **`process_downloaded_file`:**
  * **`xbox360`:** Recursively extracts nested archives, converts Xbox 360 ISOs to GOD in `Games Xbox360`, extracts embedded disc DLC into `Content/0000000000000000`, routes STFS packages by type folder, and re-routes accidental Original Xbox ISOs into `Games Xbox`.
  * **`xbox_og`:** Recursively extracts archives/ISOs into `Games Xbox/<Title> [<TitleID>]/default.xbe` (stripping `$SystemUpdate`).
  * **Salvia Emulators (40 folders):** Validates strictly against each core's `readable_extensions`. Preserves `.zip` ROMsets for zip-based cores (`fbneo`, `fbneo/megadrive`, `mame2003/roms`, `msx`, `ngp`, `spectrum`) while unwrapping pack-of-zips, preserves multi-file bundles for `dos` and `amiga*`, recursively unpacks nested zips/folders when a core cannot read `.zip` directly (`3do`, `cannonball`, `fbneo/neocd`, `prboom`, `psx`, `quake`, `scummvm`, `x68000`), rewrites `.cue` `FILE` lines (`_fix_cue_paths`), moves files across drives with `safe_move_file`, and deletes incompatible files with a user-facing popup warning.

### 2.4 Storage Targets & v4 `.txbm` Migration (`LocalTarget` & `FTPTarget`)
Both target classes implement the same interface (`copy_file`, `copy_directory`, `delete_path`, `scan_xbox_library`, `check_og_compat_status`, `save_txbm`) and run `_migrate_txbm_config` on load to seamlessly upgrade v1/v2/v3 `.txbm` files to v4:
* `apps_path`: `Apps`, `aurora_path`: `Apps/Aurora`, `salvia_path`: `Apps/Salvia`, `roms_path`: `Apps/Salvia/roms`
* `badupdate_path`: `BadUpdatePayload`, `emulators_path`: `Emulators`, `homebrew_path`: `Homebrew`, `downloads_path`: `Downloads`
* `xbox360_games_path`: `Games Xbox360`, `xbox_og_path`: `Games Xbox`, `content_path`: `Content/0000000000000000`

### 2.5 Non-Blocking Library Asset Prefetcher (`AssetPrefetcher`)
* `get_cached_asset_path()` performs instant disk-only cache lookups so HTTP requests to `/api/library/asset/...` never block the browser or Flask threads.
* `AssetPrefetcher` maintains a 2-worker daemon thread pool that deduplicates requests and fetches covers asynchronously:
  * **Xbox 360 / Xbox OG:** XboxUnity `TitleList.php` + `Cover.php` with Libretro fallback.
  * **All Emulated Systems:** Caches each system's live directory listing (`_libretro_idx_*.json`, 7-day disk TTL) from `thumbnails.libretro.com` with GitHub Git Trees API fallback, runs 3-tier fuzzy matching (`_match_libretro_filename`: exact stem → canonical normalized title → token/SequenceMatcher with sequel-number protection and USA/World/Europe region scoring), and downloads PNGs from `raw.githubusercontent.com/libretro-thumbnails/...` first (with `thumbnails.libretro.com` fallback).

### 2.6 Drive Formatter & Playable Drive Builder
* **Safety Lockout (`is_safe_formattable_drive`):** Blocks OS system drives, internal macOS drives, virtual `.dmg` images, non-root subfolders, and whichever volume hosts 360Central (including `sys.executable` and `C360_DATA_DIR` in frozen desktop builds).
* **Large FAT32 (`format_drive_fat32`):** Uses native `format` (≤32 GB), `fat32format` CLI, or Win32 volume IOCTLs (`_format_windows_large_fat32`, 32 KB clusters) on Windows; `mkfs.vfat` on Linux; `diskutil eraseDisk MS-DOS ... MBRFormat` on macOS.
* **BadBuilder + Apps/Aurora + Apps/Salvia (`build_playable_drive`):** Unwraps single-folder release zips into `Apps/Aurora` and `Apps/Salvia`, merges any bundled `Roms/` directory into `Apps/Salvia/roms/`, creates all 40 Salvia console folders, locates `hidmouse.xex` under `Apps/Salvia`, and writes `launch.ini`.

---

## 3. Backend (`app.py`) & Concurrency Model

* **Thread Safety:** `config_lock` guards `CONFIG` + `config.json`; `history_lock` guards `DOWNLOAD_HISTORY` + `download_history.json`; `tasks_lock` and `deploy_jobs_lock` guard bounded job stores (`MAX_TRACKED_TASKS = 50`).
* **FAT32-Safe Download Staging (`_download_worker`):** Any download targeting a FAT32 drive (`_is_fat32_volume`), FTP, Auto-Sort, an archive, or an Xbox ISO stages in `cache/staging` on the host SSD first before converting/extracting and moving onto the target drive via `safe_move_file`. Oversized non-Xbox >4 GB archives extract onto FAT32; un-splittable >4 GB raw files save to `downloads/LargeFiles` on the host with a warning.
* **Nested ROM Folder Isolation (`api_unified_library`):** Adds every top-level drive directory and all 40 Salvia console paths (including nested `fbneo/neocd`, `fbneo/megadrive`, and `mame2003/roms`) to `protected_dirs` so nested folders are never double-scanned.
* **Native Pickers:** Uses Win32 `IFileOpenDialog` COM (in a dedicated STA thread, with PowerShell `System.Windows.Forms` fallback) on Windows (defaulting to This PC / `shell:MyComputerFolder` for drive pickers), AppleScript (`osascript`) on macOS (defaulting to `/Volumes` for drive pickers), and subprocess `tkinter` on Linux so GUI main-thread constraints never crash Flask worker threads and frozen `.exe`/`.app` builds never depend on Tkinter.
* **Windows Desktop Packaging (`windows/`):** `windows/launcher.py` sets an explicit `AppUserModelID` (`360Central.Desktop.App`), opens a native dark-themed Windows 10/11 window (`DWMWA_USE_IMMERSIVE_DARK_MODE` + `#0d1117` caption + `AppIcon.ico` title-bar/taskbar icons) embedding **Microsoft Edge WebView2** via `pywebview` (matching macOS `WKWebView` with splash screen, error screen, persistent `webview2` storage, and external-link interception), runs Flask inside Werkzeug's threaded `make_server`, redirects `stdout`/`stderr` safely to a rotating log file when built with `--windowed`, restores/focuses the existing window on duplicate launches via `instance.json` + `WM_RESTORE_WINDOW`, and hosts a zero-dependency Win32 `Shell_NotifyIconW` system tray menu (minimizing to tray when closed during active transfers, with one-click UAC elevation via `ShellExecuteW(..., "runas", ...)`). All Windows helper CLI calls (`7z`, `bsdtar`, `iso2god`, `format`, `fat32format`) pass `CREATE_NO_WINDOW` and also check next to `360Central.exe` (`_find_bundled_or_path_cli`).

### REST API Summary

| Group | Endpoint | Method | Notes |
|-------|----------|--------|-------|
| Health / Drives | `/api/health`, `/api/drives` | GET | Backend readiness probe (used by Windows/macOS launchers) & removable volume detection |
| Auth | `/login`, `/auth`, `/auth/guest`, `/logout` | GET/POST | IA `get_auth_config` + `xauthn` fallback, cookies scoped to `.archive.org` |
| Discover | `/api/search`, `/api/item/<id>/files`, `/api/console-config` | POST/GET | Solr search (`all`, `games`, `packs`) & lazy-loaded filtered item file list |
| Download Queue | `/api/download`, `/api/queue`, `/api/queue/pause`, `/api/queue/resume`, `/api/queue/<id>/pause`, `/api/queue/<id>/resume`, `/api/queue/<id>/retry`, `/api/queue/<id>` (DELETE), `/api/queue/clear-finished`, `/api/queue/clear-all` | GET/POST/DELETE | Unified pausable/resumable (HTTP Range) download queue with per-item remove/retry, host-SSD FAT32 staging & deep auto-sort |
| Library | `/api/library`, `/api/library/delete` | GET/POST | Unified Xbox 360 + Xbox OG + Salvia ROM + Downloads catalog & validated deletion |
| Library Assets | `/api/library/asset/<con>/<key>/<type>`, `/api/library/assets/prefetch`, `/api/library/assets/status`, `/api/library/refresh-assets` | GET/POST | Instant non-blocking cached asset serving, batch background prefetch, status polling & cache reset |
| History | `/api/download-history`, `/api/download-history/<id>` | GET/DELETE | Persistent download history |
| Paths / Target | `/api/download-folders`, `/api/download-folders/<key>`, `/api/paths/map-drive`, `/api/target/config`, `/api/target/connect` | GET/POST | Per-console & system paths, 1-click Auto-Map All (51 paths), Local/USB & Aurora FTP config |
| Import | `/api/import/inspect`, `/api/import/deploy`, `/api/import/status/<id>`, `/api/import/cancel/<id>` | POST/GET | Local file/folder inspection & background GOD/OG/STFS deployment |
| Drive Builder | `/api/drive/inspect`, `/api/drive/build`, `/api/drive/clean-system-updates` | POST | Drive FS inspection, FAT32 format + BadBuilder + `Apps/Aurora` + `Apps/Salvia` |
| Xbox OG | `/api/og/compat-status`, `/api/og/compat-install` | GET/POST | `HddX` partition detection & compatibility pack installer |
| AI Assistant | `/api/ai/settings`, `/api/ai/models`, `/api/ai/run`, `/api/ai/status/<id>`, `/api/ai/cancel/<id>` | GET/POST | Optional LM Studio / OpenAI-compatible settings (OFF by default), model discovery & background tool-calling runs |
| Unsorted Sorter & Audit | `/api/unsorted/inspect`, `/api/unsorted/sort`, `/api/library/audit`, `/api/library/cleanup` | GET/POST | Sort `Downloads`/`LargeFiles` flat into console folders; audit & clean duplicates, wrong files & stray subfolders |
| Pickers | `/api/browse-folder`, `/api/browse-files` | POST | Native OS folder/file dialogs |

---

## 4. Frontend Architecture (`static/app.js` & `templates/index.html`)

* **Single Controller (`Central360`):** Manages view switching (`discover`, `library`, `import`, `builder`), modal lifecycles, event delegation, and polling loops.
* **Side-Docked Download + Destination Picker:** `#floatingDownloadDock` stays pinned to the right edge in Discover and opens `#downloadConfirmModal`, where users pick **Auto-Sort**, **Downloads**, or any specific console before starting `/api/download`. Changing `#consoleFilter`, starting a new search, or starting a download clears stale `selectedItems` cleanly.
* **Zero-Lag Cover Hydration:** Opening **Library** renders cards immediately (`enqueue=0` cached/placeholder URLs), sends one batch `/api/library/assets/prefetch` for uncached items, polls `/api/library/assets/status` every 1.2 s while pending, and swaps each `<img>` in place as covers complete.

---

## 5. Extending 360Central

* **Adding a New Salvia Emulator Core:**
  1. Add an entry to `CONSOLE_CONFIG` in `app.py` with `'group': 'salvia'`, `readable_extensions`, `extensions`, `search_terms`, `folder`, and optional `keep_zip_as_rom` / `keep_multi_file_archive`.
  2. Add its space-separated Libretro system name(s) to `LIBRETRO_SYSTEM_MAP` in `xbox360_manager.py` (and optional regex to `_CONTEXT_CONSOLE_PATTERNS`).
  Everything else (search dropdown, Download Destination modal, Auto-Map All, Drive Builder `Apps/Salvia/roms/` creation, deep Auto-Sort, recursive validation, and Library scanning/covers) picks it up automatically.
* **Adding a New Drive Builder Package:** Add an entry to `BUILDER_REPOS` in `xbox360_manager.py`, wire an `_install_pkg` call in `build_playable_drive()`, and add a checkbox + optional local zip override in `templates/index.html` and `runDriveBuilder()` in `static/app.js`.
