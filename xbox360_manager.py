"""
360Central Core Engine (`xbox360_manager.py`)
Provides:
- Pure-Python XISO / XGD2 / XGD3 reader & extractor (Xbox 360 & Original Xbox)
- Pure-Python XEX2, XBE, and STFS (CON/LIVE/PIRS) metadata & embedded PNG icon parsers
- Cryptographically chained SVOD/GOD converter (with optional iso2god-rs CLI acceleration)
- Deep Auto-Sort engine (binary magic, recursive nested folder/zip probing & context clues)
- Guide-exact Salvia emulator validator with recursive archive unpacking & cross-drive moves
- Local / USB / HDD & Aurora FTP target abstraction with v4 .txbm migration & persistence
- Original Xbox HddX partition detection & compatibility pack installer
- Safe FAT32 drive formatter (>32GB supported on Windows/Linux/macOS with system-drive lockouts)
- BadBuilder + Apps/Aurora + Apps/Salvia playable drive builder & launch.ini generator
- Non-blocking background AssetPrefetcher (XboxUnity + GitHub Raw CDN / Libretro fuzzy index)
"""

import os
import re
import io
import sys
import stat
import json
import gzip
import time
import shlex
import struct
import shutil
import ftplib
import hashlib
import zipfile
import tarfile
import logging
import plistlib
import platform
import tempfile
import threading
import subprocess
import html as html_lib
import difflib
from pathlib import Path
from urllib.parse import quote, unquote
import requests

import errno
import queue as _queue

logger = logging.getLogger(__name__)

# Ensure frozen macOS/Windows builds have a valid CA bundle for HTTPS requests
try:
    import certifi as _certifi
    if not os.environ.get('REQUESTS_CA_BUNDLE') and os.path.isfile(_certifi.where()):
        os.environ['REQUESTS_CA_BUNDLE'] = _certifi.where()
except Exception:
    pass

FAT32_MAX_FILE_SIZE = 0xFFFFFFFF  # 4,294,967,295 bytes (4 GiB - 1)
FAT32_FS_LABELS = frozenset({'FAT32', 'VFAT', 'MSDOS', 'MS-DOS FAT32', 'MS-DOS', 'FAT', 'FAT16'})


def is_fat32_filesystem(fs_name):
    """Return True if the detected filesystem string represents a FAT/FAT32 volume (4 GiB max file size)."""
    up = str(fs_name or '').strip().upper()
    return up.startswith('FAT32') or 'FAT32' in up or up in FAT32_FS_LABELS

# Apps launched from macOS Finder/Dock inherit a minimal PATH; include Homebrew/local bins.
if platform.system() == 'Darwin':
    _cur_path = os.environ.get('PATH', '')
    _cur_parts = _cur_path.split(os.pathsep) if _cur_path else []
    for _extra_bin in ('/opt/homebrew/bin', '/usr/local/bin'):
        if os.path.isdir(_extra_bin) and _extra_bin not in _cur_parts:
            _cur_parts.append(_extra_bin)
    os.environ['PATH'] = os.pathsep.join(_cur_parts)

# ============ Constants ============

XISO_MAGIC = b'MICROSOFT*XBOX*MEDIA'
XISO_SECTOR_SIZE = 2048
XISO_PROBE_OFFSETS = (
    0x00000000,  # XISO / trimmed ISO
    0x02080000,  # Xbox 360 XGD3
    0x0FD90000,  # Xbox 360 XGD2
    0x18300000,  # Xbox OG Redump full dual-layer
    0x00040000,  # Alternative trimmed offset
)

STFS_MAGICS = (b'CON ', b'LIVE', b'PIRS')

CONTENT_TYPE_MAP = {
    0x00007000: ('god', '00007000', 'Games on Demand'),
    0x000D0000: ('xbla', '000D0000', 'Xbox Live Arcade'),
    0x00000002: ('dlc', '00000002', 'DLC / Add-on'),
    0x000B0000: ('tu', '000B0000', 'Title Update'),
    0x00000001: ('save', '00000001', 'Saved Game'),
    0x00080000: ('demo', '00080000', 'Game Demo'),
    0x00004000: ('installed', '00004000', 'Installed Game'),
    0x00090000: ('video', '00090000', 'Video'),
    0x00030000: ('theme', '00030000', 'Theme'),
    0x00020000: ('gamerpic', '00020000', 'Gamer Picture'),
    0x00009000: ('avatar', '00009000', 'Avatar Item'),
    0x00005000: ('xbox_og', '00005000', 'Xbox Original (GOD)'),
}

CONTENT_TYPE_BY_FOLDER = {
    folder.upper(): (kind, folder.upper(), label)
    for _, (kind, folder, label) in CONTENT_TYPE_MAP.items()
}

GOD_BLOCK_SIZE = 0x1000  # 4096 bytes
GOD_BLOCKS_PER_SUBTABLE = 204
GOD_SUBTABLES_PER_PART = 203
GOD_BLOCKS_PER_PART = GOD_BLOCKS_PER_SUBTABLE * GOD_SUBTABLES_PER_PART  # ~169.6 MB per part

DEFAULT_TXBM_CONFIG = {
    'version': 5,
    'apps_path': 'Apps',
    'dashboard_path': 'Apps/360Central',
    'default_dashboard': '360central',
    'assets_cache_path': 'Apps/360Central/cache/assets',
    'aurora_path': 'Apps/Aurora',
    'salvia_path': 'Apps/Salvia',
    'badupdate_path': 'BadUpdatePayload',
    'emulators_path': 'Emulators',
    'xbox_og_path': 'Games Xbox',
    'xbox360_games_path': 'Games Xbox360',
    'homebrew_path': 'Homebrew',
    'downloads_path': 'Downloads',
    'content_path': 'Content/0000000000000000',
    'roms_path': 'Apps/Salvia/roms',
    'strip_system_update': True,
}


def _migrate_txbm_config(loaded):
    """Upgrade v1/v2/v3/v4 .txbm defaults to v5 (adds Apps/360Central dashboard + shared assets cache
    while preserving Apps/Aurora, Apps/Salvia, Apps/Salvia/roms, Games Xbox, Games Xbox360, etc.)."""
    if not isinstance(loaded, dict):
        return {}
    migrated = dict(loaded)
    ver = int(migrated.get('version') or 1)
    if ver < 3:
        if str(migrated.get('aurora_path', '')).strip('/\\').lower() == 'aurora':
            migrated['aurora_path'] = DEFAULT_TXBM_CONFIG['aurora_path']
        if str(migrated.get('salvia_path', '')).strip('/\\').lower() == 'salvia':
            migrated['salvia_path'] = DEFAULT_TXBM_CONFIG['salvia_path']
        if str(migrated.get('xbox_og_path', '')).replace('\\', '/').strip('/').lower() == 'games/xboxog':
            migrated['xbox_og_path'] = DEFAULT_TXBM_CONFIG['xbox_og_path']
    if ver < 4:
        if str(migrated.get('roms_path', '')).replace('\\', '/').strip('/').lower() in ('', 'roms'):
            migrated['roms_path'] = DEFAULT_TXBM_CONFIG['roms_path']
    if ver < 5:
        migrated.setdefault('dashboard_path', DEFAULT_TXBM_CONFIG['dashboard_path'])
        migrated.setdefault('default_dashboard', 'aurora' if ver >= 3 else DEFAULT_TXBM_CONFIG['default_dashboard'])
        migrated.setdefault('assets_cache_path', DEFAULT_TXBM_CONFIG['assets_cache_path'])
        migrated['version'] = 5
    for k, v in DEFAULT_TXBM_CONFIG.items():
        migrated.setdefault(k, v)
    return migrated

BUILDER_REPOS = {
    'abadavatar': {
        'name': 'ABadAvatar 1.3 (Bibarub fork)',
        'repos': ['bibarub/Xbox360BadUpdate', 'shutterbug2000/ABadAvatar'],
        'asset_hint': 'abadavatar',
        'direct_urls': [
            ('https://github.com/bibarub/Xbox360BadUpdate/releases/download/avatar-v1.3-beta/ABadAvatar_v1.3-beta.zip', 'ABadAvatar_v1.3-beta.zip', 'avatar-v1.3-beta'),
            ('https://github.com/shutterbug2000/ABadAvatar/releases/download/vPB1.0/ABadAvatar-publicbeta1.0.zip', 'ABadAvatar-publicbeta1.0.zip', 'vPB1.0'),
        ],
        'fallback_url': 'https://github.com/bibarub/Xbox360BadUpdate/releases',
    },
    'badupdate': {
        'name': 'Xbox360BadUpdate (Grimdoomer)',
        'repos': ['grimdoomer/Xbox360BadUpdate'],
        'asset_hint': 'usb',
        'direct_urls': [
            ('https://github.com/grimdoomer/Xbox360BadUpdate/releases/download/BadUpdate-v1.3/Xbox360BadUpdate-Retail-USB-v1.3.zip', 'Xbox360BadUpdate-Retail-USB-v1.3.zip', 'BadUpdate-v1.3'),
        ],
        'fallback_url': 'https://github.com/grimdoomer/Xbox360BadUpdate/releases',
    },
    'xeunshackle_max': {
        'name': 'XeUnshackle-Max (Seamless Auto-Boot)',
        'repos': ['klofi/XeUnshackle-Max', 'Byrom90/XeUnshackle'],
        'direct_urls': [
            ('https://github.com/klofi/XeUnshackle-Max/releases/download/v1.0.0/XeUnshackle-Max-v1.0.0.zip', 'XeUnshackle-Max-v1.0.0.zip', 'v1.0.0'),
            ('https://github.com/Byrom90/XeUnshackle/releases/download/v1.03/XeUnshackle-BETA-v1_03.zip', 'XeUnshackle-BETA-v1_03.zip', 'v1.03'),
        ],
        'fallback_url': 'https://github.com/klofi/XeUnshackle-Max/releases',
    },
    'xeunshackle': {
        'name': 'XeUnshackle (Byrom90)',
        'repos': ['Byrom90/XeUnshackle', 'klofi/XeUnshackle-Max'],
        'direct_urls': [
            ('https://github.com/Byrom90/XeUnshackle/releases/download/v1.03/XeUnshackle-BETA-v1_03.zip', 'XeUnshackle-BETA-v1_03.zip', 'v1.03'),
            ('https://github.com/klofi/XeUnshackle-Max/releases/download/v1.0.0/XeUnshackle-Max-v1.0.0.zip', 'XeUnshackle-Max-v1.0.0.zip', 'v1.0.0'),
        ],
        'fallback_url': 'https://github.com/Byrom90/XeUnshackle/releases',
    },
    'freemyxe': {
        'name': 'FreeMyXe (InvoxiPlayGames)',
        'repos': ['InvoxiPlayGames/FreeMyXe', 'FreeMyXe/FreeMyXe'],
        'direct_urls': [
            ('https://github.com/InvoxiPlayGames/FreeMyXe/releases/download/1.2.1/FreeMyXe-1.2.1-xell-b1bb00b.zip', 'FreeMyXe-1.2.1-xell-b1bb00b.zip', '1.2.1'),
        ],
        'fallback_url': 'https://github.com/InvoxiPlayGames/FreeMyXe/releases',
    },
    'aurora': {
        'name': 'Aurora Dashboard (Phoenix)',
        'repos': ['Pdawg-bytes/BadBuilder@v0.10a'],
        'asset_hint': 'aurora',
        'direct_urls': [
            ('https://github.com/Pdawg-bytes/BadBuilder/releases/download/v0.10a/Aurora.rar', 'Aurora.rar', 'v0.10a'),
            ('http://phoenix.xboxunity.net/downloads/Aurora%200.7b.2%20-%20Release%20Package.rar', 'Aurora-0.7b.2.rar', '0.7b.2'),
        ],
        'fallback_url': 'https://consolemods.org/wiki/Xbox_360:Aurora',
    },
    'salvia': {
        'name': 'Salvia 360 (danibiker)',
        'repos': ['danibiker/Salvia'],
        'asset_hint': '360',
        'direct_urls': [
            ('https://github.com/danibiker/Salvia/releases/download/v1.1.2/Salvia-360.zip', 'Salvia-360.zip', 'v1.1.2'),
        ],
        'fallback_url': 'https://github.com/danibiker/Salvia/releases',
    },
    'salvia_direct_boot': {
        'name': 'Salvia 360 Direct-Boot Bridge (360Central)',
        'repos': ['lukegoblin/360Central'],
        'asset_hint': 'salvia-directboot',
        'fallback_url': 'https://github.com/lukegoblin/360Central/releases',
    },
    'xexmenu': {
        'name': 'XeXMenu 1.2',
        'repos': ['Pdawg-bytes/BadBuilder@v0.10a'],
        'asset_hint': 'menudata',
        'direct_urls': [
            ('https://github.com/Pdawg-bytes/BadBuilder/releases/download/v0.10a/MenuData.7z', 'MenuData.7z', 'v0.10a'),
        ],
        'fallback_url': 'https://github.com/Pdawg-bytes/BadBuilder/releases/tag/v0.10a',
    },
    'nandflasher': {
        'name': 'Simple 360 NAND Flasher',
        'repos': ['alex-free/XDK_Projects', 'Pdawg-bytes/BadBuilder@v0.10a'],
        'asset_hint': 'flasher',
        'direct_urls': [
            ('https://github.com/alex-free/XDK_Projects/releases/download/v1.5b/simple-360-nand-flasher-v1.5b-read-only.zip', 'simple-360-nand-flasher-v1.5b-read-only.zip', 'v1.5b'),
            ('https://github.com/Pdawg-bytes/BadBuilder/releases/download/v0.10a/Flasher.7z', 'Flasher.7z', 'v0.10a'),
        ],
        'fallback_url': 'https://github.com/alex-free/XDK_Projects/releases',
    },
}

LIBRETRO_SYSTEM_MAP = {
    'xbox360': ['Microsoft - Xbox 360'],
    'xbox_og': ['Microsoft - Xbox'],
    'ps1': ['Sony - PlayStation'],
    'snes': ['Nintendo - Super Nintendo Entertainment System'],
    'nes': ['Nintendo - Nintendo Entertainment System', 'Nintendo - Family Computer Disk System'],
    'n64': ['Nintendo - Nintendo 64'],
    'gba': ['Nintendo - Game Boy Advance'],
    'gb': ['Nintendo - Game Boy Color', 'Nintendo - Game Boy'],
    'megadrive': ['Sega - Mega Drive - Genesis'],
    'sega_cd': ['Sega - Mega-CD - Sega CD'],
    'sega32x': ['Sega - 32X'],
    'gamegear': ['Sega - Game Gear'],
    'mastersystem': ['Sega - Master System - Mark III', 'Sega - SG-1000'],
    'pce': ['NEC - PC Engine - TurboGrafx 16'],
    'pce_cd': ['NEC - PC Engine CD - TurboGrafx-CD'],
    'pcfx': ['NEC - PC-FX', 'NEC - PC Engine SuperGrafx'],
    'wonderswan': ['Bandai - WonderSwan Color', 'Bandai - WonderSwan'],
    'virtualboy': ['Nintendo - Virtual Boy'],
    'atarilynx': ['Atari - Lynx'],
    'atari2600': ['Atari - 2600'],
    'atari5200': ['Atari - 5200'],
    'atari800': ['Atari - 8-bit', 'Atari - 8-bit Family'],
    'c64': ['Commodore - 64'],
    'amiga500': ['Commodore - Amiga'],
    'amiga1200': ['Commodore - Amiga'],
    'amigacd32': ['Commodore - CD32', 'Commodore - Amiga'],
    'dos': ['DOS'],
    'scummvm': ['ScummVM'],
    'arcade': ['FBNeo - Arcade Games', 'MAME'],
    'fbneo_megadrive': ['Sega - Mega Drive - Genesis', 'FBNeo - Arcade Games'],
    'mame2003': ['MAME', 'FBNeo - Arcade Games'],
    'neo_geo_cd': ['SNK - Neo Geo CD'],
    'msx': ['Microsoft - MSX', 'Microsoft - MSX2'],
    'msx2': ['Microsoft - MSX2', 'Microsoft - MSX'],
    'ngp': ['SNK - Neo Geo Pocket Color', 'SNK - Neo Geo Pocket'],
    'ngp_beetle': ['SNK - Neo Geo Pocket Color', 'SNK - Neo Geo Pocket'],
    'spectrum': ['Sinclair - ZX Spectrum'],
    'x68000': ['Sharp - X68000'],
    '3do': ['The 3DO Company - 3DO'],
    'cannonball': ['Cannonball'],
    'prboom': ['DOOM'],
    'quake': ['Quake'],
}

ARCHIVE_EXTENSIONS = ('.zip', '.7z', '.rar', '.tar.gz', '.tgz', '.gz')
DISC_COMPANION_EXTENSIONS = {
    '.bin', '.cue', '.img', '.sub', '.ccd', '.mdf', '.mds', '.gdi', '.m3u', '.toc', '.nrg', '.chd', '.iso'
}


# ============ Path, Process & Binary Helpers ============

def is_within_dir(path, root, allow_equal=False):
    """Safely check whether `path` resides inside `root` (handles Windows cross-drive ValueError)."""
    try:
        path_abs = os.path.abspath(path)
        root_abs = os.path.abspath(root)
        if os.path.commonpath([root_abs, path_abs]) != root_abs:
            return False
        return True if allow_equal else (path_abs != root_abs)
    except ValueError:
        return False


def _is_ignorable_dotfile(name):
    return name == '.DS_Store' or name.startswith('._')


def prune_empty_dir_ignoring_macos_junk(dir_path):
    """Remove `dir_path` if it is empty or contains only macOS Finder/AppleDouble dotfiles."""
    if not os.path.isdir(dir_path):
        return False
    entries = os.listdir(dir_path)
    if any(not _is_ignorable_dotfile(e) for e in entries):
        return False
    for e in entries:
        fp = os.path.join(dir_path, e)
        try:
            if os.path.isdir(fp):
                shutil.rmtree(fp, ignore_errors=True)
            else:
                os.remove(fp)
        except OSError:
            return False
    try:
        os.rmdir(dir_path)
        return True
    except OSError:
        return False


def _win_no_window_kwargs():
    """Suppress transient console windows when spawning helper CLIs from a windowed Windows .exe."""
    if sys.platform == 'win32':
        return {'creationflags': getattr(subprocess, 'CREATE_NO_WINDOW', 0x08000000)}
    return {}


def _find_bundled_or_path_cli(names, extra_dirs=()):
    """Locate an external tool next to a frozen executable, in extra_dirs, or on PATH."""
    search_dirs = []
    if getattr(sys, 'frozen', False):
        exe_dir = os.path.dirname(os.path.abspath(sys.executable))
        search_dirs.append(exe_dir)
        meipass = getattr(sys, '_MEIPASS', '')
        if meipass and meipass != exe_dir:
            search_dirs.append(meipass)
    for d in extra_dirs:
        if d and os.path.isdir(d) and d not in search_dirs:
            search_dirs.append(d)

    exts = ('.exe', '') if sys.platform == 'win32' else ('',)
    for d in search_dirs:
        for name in names:
            for ext in exts:
                candidate = name if (ext and name.lower().endswith(ext)) else (name + ext)
                full = os.path.join(d, candidate)
                if os.path.isfile(full):
                    return full

    for name in names:
        found = shutil.which(name)
        if found:
            return found
    return None


def find_7z_extractor():
    """Locate an extractor for .7z/.rar archives: `7z` CLI first, then Windows/macOS/BSD `bsdtar`."""
    extra_dirs = ()
    if sys.platform == 'win32':
        extra_dirs = (
            os.path.join(os.environ.get('ProgramFiles', r'C:\Program Files'), '7-Zip'),
            os.path.join(os.environ.get('ProgramFiles(x86)', r'C:\Program Files (x86)'), '7-Zip'),
        )
    seven_z = _find_bundled_or_path_cli(('7z', '7za', '7zz'), extra_dirs=extra_dirs)
    if seven_z:
        return '7z', seven_z
    tar_bin = '/usr/bin/tar' if (platform.system() == 'Darwin' and os.path.isfile('/usr/bin/tar')) else shutil.which('tar')
    if tar_bin:
        try:
            proc = subprocess.run(
                [tar_bin, '--version'], capture_output=True, text=True, timeout=3,
                **_win_no_window_kwargs()
            )
            if 'bsdtar' in (proc.stdout + proc.stderr).lower():
                return 'bsdtar', tar_bin
        except Exception:
            pass
    return None, None


def _run_cancellable_cmd(cmd, cancel_event=None, timeout=3600):
    """Run an external command while honoring `cancel_event` and `timeout`, draining stdout/stderr
    concurrently so child processes producing >4 KB output never deadlock on full OS pipe buffers.
    """
    proc = subprocess.Popen(
        cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True,
        **_win_no_window_kwargs()
    )
    out_chunks = []
    err_chunks = []

    def _drain(stream, sink):
        if stream is None:
            return
        try:
            for chunk in iter(lambda: stream.read(8192), ''):
                sink.append(chunk)
        except Exception:
            pass
        finally:
            try:
                stream.close()
            except Exception:
                pass

    t_out = threading.Thread(target=_drain, args=(proc.stdout, out_chunks), daemon=True)
    t_err = threading.Thread(target=_drain, args=(proc.stderr, err_chunks), daemon=True)
    t_out.start()
    t_err.start()

    deadline = time.monotonic() + timeout if timeout else None
    try:
        while True:
            if cancel_event and cancel_event.is_set():
                proc.terminate()
                try:
                    proc.wait(timeout=3)
                except subprocess.TimeoutExpired:
                    proc.kill()
                    proc.wait()
                t_out.join(timeout=1.0)
                t_err.join(timeout=1.0)
                raise InterruptedError('Cancelled by user')

            ret = proc.poll()
            if ret is not None:
                t_out.join(timeout=2.0)
                t_err.join(timeout=2.0)
                return subprocess.CompletedProcess(cmd, ret, ''.join(out_chunks), ''.join(err_chunks))

            if deadline is not None and time.monotonic() > deadline:
                proc.kill()
                proc.wait()
                t_out.join(timeout=1.0)
                t_err.join(timeout=1.0)
                raise subprocess.TimeoutExpired(cmd, timeout, output=''.join(out_chunks), stderr=''.join(err_chunks))

            time.sleep(0.15)
    except BaseException:
        if proc.poll() is None:
            proc.kill()
            proc.wait()
        t_out.join(timeout=1.0)
        t_err.join(timeout=1.0)
        raise

def sanitize_folder_name(name):
    """Strip OS-illegal filename characters and trailing dots so paths stay valid on FAT32/Windows/macOS."""
    cleaned = re.sub(r'[<>:"/\\|?*\x00-\x1f]', '_', str(name or '')).strip().strip('.')
    return cleaned or 'Unknown'


def format_title_id(val):
    """Normalize an Xbox Title ID or Media ID into an uppercase 8-character hex string."""
    if isinstance(val, int):
        return f'{val:08X}'
    s = re.sub(r'[^0-9A-Fa-f]', '', str(val or ''))
    return s.upper().zfill(8)[:8] if s else '00000000'


def parse_xex2_bytes(data):
    """Parse Xbox 360 XEX2 header to extract Title ID, Media ID, version, and disc info."""
    if not data or len(data) < 32 or data[:4] != b'XEX2':
        return None

    header_count = struct.unpack_from('>I', data, 0x14)[0]
    if header_count > 512 or 0x18 + header_count * 8 > len(data):
        return None

    exec_info_offset = None
    for i in range(header_count):
        key, val = struct.unpack_from('>II', data, 0x18 + i * 8)
        if key == 0x00040006:
            exec_info_offset = val
            break

    if exec_info_offset is None or exec_info_offset + 24 > len(data):
        return {'format': 'xex2', 'title_id': '00000000', 'media_id': '00000000', 'disc_number': 1, 'disc_count': 1}

    media_id, version, base_version, title_id, platform_id, exec_type, disc_num, disc_cnt, save_id = struct.unpack_from(
        '>IIIIBBBB I', data, exec_info_offset
    )

    return {
        'format': 'xex2',
        'title_id': f'{title_id:08X}',
        'media_id': f'{media_id:08X}',
        'version': version,
        'base_version': base_version,
        'platform': platform_id,
        'executable_type': exec_type,
        'disc_number': max(1, disc_num),
        'disc_count': max(1, disc_cnt),
        'savegame_id': f'{save_id:08X}',
    }


def parse_xbe_bytes(data):
    """Parse Original Xbox XBE header & certificate to extract Title ID and Title Name."""
    if not data or len(data) < 0x180 or data[:4] != b'XBEH':
        return None

    base_addr = struct.unpack_from('<I', data, 0x104)[0]
    cert_addr = struct.unpack_from('<I', data, 0x118)[0]
    cert_offset = cert_addr - base_addr

    if cert_offset < 0 or cert_offset + 0x5C > len(data):
        return {'format': 'xbe', 'title_id': '00000000', 'title': ''}

    title_id = struct.unpack_from('<I', data, cert_offset + 8)[0]
    raw_title = data[cert_offset + 12: cert_offset + 12 + 80]
    try:
        title = raw_title.decode('utf-16-le', errors='ignore').split('\x00', 1)[0].strip()
    except Exception:
        title = ''

    return {
        'format': 'xbe',
        'title_id': f'{title_id:08X}',
        'title': title,
    }


def parse_stfs_header(filepath, include_thumbnail=False):
    """Parse an Xbox 360 STFS package (CON / LIVE / PIRS) for GOD, XBLA, DLC, TU, etc."""
    try:
        file_size = os.path.getsize(filepath)
        read_len = 0x9800 if include_thumbnail else 0x5800
        with open(filepath, 'rb') as f:
            data = f.read(read_len)
    except OSError:
        return None

    if len(data) < 0x500 or data[:4] not in STFS_MAGICS:
        return None

    magic = data[:4].decode('ascii')
    content_type_int = struct.unpack_from('>I', data, 0x344)[0]
    media_id = struct.unpack_from('>I', data, 0x354)[0]
    version = struct.unpack_from('>I', data, 0x358)[0]
    base_version = struct.unpack_from('>I', data, 0x35C)[0]
    title_id = struct.unpack_from('>I', data, 0x360)[0]
    platform_id = data[0x364]
    exec_type = data[0x365]
    disc_num = data[0x366]
    disc_cnt = data[0x367]

    display_name = ''
    if len(data) >= 0x511:
        display_name = data[0x411:0x511].decode('utf-16-be', errors='ignore').split('\x00', 1)[0].strip()

    title_name = ''
    if len(data) >= 0x1711:
        title_name = data[0x1691:0x1711].decode('utf-16-be', errors='ignore').split('\x00', 1)[0].strip()

    has_thumbnail = False
    thumbnail_bytes = None
    if len(data) >= 0x1720:
        thumb_size = struct.unpack_from('>I', data, 0x1712)[0]
        if 8 < thumb_size <= 0x4000 and 0x171A + thumb_size <= len(data):
            candidate = data[0x171A:0x171A + thumb_size]
            if candidate[:4] == b'\x89PNG':
                has_thumbnail = True
                if include_thumbnail:
                    thumbnail_bytes = candidate

    kind, folder_code, type_label = CONTENT_TYPE_MAP.get(
        content_type_int,
        ('stfs', f'{content_type_int:08X}', f'STFS ({content_type_int:08X})')
    )

    return {
        'magic': magic,
        'kind': kind,
        'content_type': f'{content_type_int:08X}',
        'content_type_folder': folder_code,
        'content_type_label': type_label,
        'title_id': f'{title_id:08X}',
        'media_id': f'{media_id:08X}',
        'version': version,
        'base_version': base_version,
        'platform': platform_id,
        'executable_type': exec_type,
        'disc_number': max(1, disc_num),
        'disc_count': max(1, disc_cnt),
        'display_name': display_name or title_name or os.path.basename(filepath),
        'title_name': title_name or display_name or os.path.basename(filepath),
        'has_title_name': bool(title_name),
        'size': file_size,
        'has_thumbnail': has_thumbnail,
        'thumbnail_bytes': thumbnail_bytes,
    }


# ============ XISO / XGD2 / XGD3 Reader & Extractor ============

class XISOReader:
    """Pure-Python Xbox Original / Xbox 360 XISO (XDVDFS) reader."""

    def __init__(self, filepath):
        self.filepath = filepath
        self.fp = open(filepath, 'rb')
        try:
            self.file_size = os.path.getsize(filepath)
            self.base_offset = None
            self.root_sector = 0
            self.root_size = 0
            self._detect_partition()
        except Exception:
            self.close()
            raise

    def close(self):
        if self.fp:
            self.fp.close()
            self.fp = None

    def __enter__(self):
        return self

    def __exit__(self, _exc_type, _exc_val, _exc_tb):
        self.close()

    def _detect_partition(self):
        for offset in XISO_PROBE_OFFSETS:
            vol_pos = offset + 32 * XISO_SECTOR_SIZE
            if vol_pos + 36 > self.file_size:
                continue
            self.fp.seek(vol_pos)
            header = self.fp.read(36)
            if len(header) == 36 and header[:20] == XISO_MAGIC:
                self.base_offset = offset
                self.root_sector, self.root_size = struct.unpack_from('<II', header, 20)
                return
        raise ValueError('Not a valid Xbox 360 or Xbox Original XISO/XGD image.')

    def _walk_directory(self, sector, size, prefix='', visited_sectors=None):
        if sector == 0 or size == 0 or size > 16 * 1024 * 1024:
            return []
        if visited_sectors is None:
            visited_sectors = set()
        if sector in visited_sectors:
            return []
        visited_sectors.add(sector)
        dir_offset = self.base_offset + sector * XISO_SECTOR_SIZE
        if dir_offset + size > self.file_size:
            return []

        self.fp.seek(dir_offset)
        buf = self.fp.read(size)
        entries = []
        visited = set()
        stack = [0]

        while stack:
            off = stack.pop()
            if off in visited or off < 0 or off + 14 > len(buf):
                continue
            visited.add(off)

            left_rel, right_rel, entry_sector, entry_size, attrs, name_len = struct.unpack_from(
                '<HHIIBB', buf, off
            )

            if right_rel and right_rel != 0xFFFF:
                stack.append(right_rel * 4)
            if left_rel and left_rel != 0xFFFF:
                stack.append(left_rel * 4)

            if off + 14 + name_len > len(buf):
                continue
            name = buf[off + 14:off + 14 + name_len].decode('latin-1', errors='replace')
            if not name or name in ('.', '..'):
                continue

            full_path = f'{prefix}/{name}' if prefix else name
            if attrs & 0x10:
                entries.extend(self._walk_directory(entry_sector, entry_size, full_path, visited_sectors))
            else:
                entries.append({
                    'path': full_path,
                    'sector': entry_sector,
                    'size': entry_size,
                    'offset': self.base_offset + entry_sector * XISO_SECTOR_SIZE,
                })

        return entries

    def list_files(self):
        return self._walk_directory(self.root_sector, self.root_size)

    def read_file(self, entry, max_bytes=None):
        self.fp.seek(entry['offset'])
        to_read = entry['size'] if max_bytes is None else min(entry['size'], max_bytes)
        return self.fp.read(to_read)

    def inspect(self):
        files = self.list_files()
        by_lower = {f['path'].lower(): f for f in files}
        embedded_content = [
            f for f in files
            if f['path'].lower().startswith('content/0000000000000000/')
        ]

        xex_entry = by_lower.get('default.xex')
        xbe_entry = by_lower.get('default.xbe')

        info = {
            'iso_type': 'unknown',
            'base_offset': self.base_offset,
            'file_count': len(files),
            'total_extracted_size': sum(f['size'] for f in files),
            'has_system_update': any(f['path'].lower().startswith('$systemupdate/') for f in files),
            'embedded_content_count': len(embedded_content),
            'title_id': '00000000',
            'media_id': '00000000',
            'title': Path(self.filepath).stem,
            'disc_number': 1,
            'disc_count': 1,
        }

        if xex_entry:
            xex_meta = parse_xex2_bytes(self.read_file(xex_entry, max_bytes=262144))
            info['iso_type'] = 'xbox360_dlc_disc' if (embedded_content and len(files) - len(embedded_content) < 25) else 'xbox360'
            if xex_meta:
                info.update({
                    'title_id': xex_meta['title_id'],
                    'media_id': xex_meta['media_id'],
                    'version': xex_meta.get('version', 0),
                    'base_version': xex_meta.get('base_version', 0),
                    'platform': xex_meta.get('platform', 0),
                    'executable_type': xex_meta.get('executable_type', 0),
                    'disc_number': xex_meta.get('disc_number', 1),
                    'disc_count': xex_meta.get('disc_count', 1),
                })
        elif xbe_entry:
            xbe_meta = parse_xbe_bytes(self.read_file(xbe_entry, max_bytes=131072))
            info['iso_type'] = 'xbox_og'
            if xbe_meta:
                info['title_id'] = xbe_meta['title_id']
                if xbe_meta.get('title'):
                    info['title'] = xbe_meta['title']
        elif embedded_content:
            info['iso_type'] = 'xbox360_dlc_disc'
            parts = embedded_content[0]['path'].split('/')
            if len(parts) >= 3 and re.fullmatch(r'[0-9A-Fa-f]{8}', parts[2]):
                info['title_id'] = parts[2].upper()

        return info

    def extract_all(self, dest_dir, strip_system_update=True, only_prefix=None, progress_cb=None, cancel_event=None):
        files = self.list_files()
        if only_prefix:
            pref = only_prefix.lower().rstrip('/') + '/'
            files = [f for f in files if f['path'].lower().startswith(pref)]
        elif strip_system_update:
            files = [f for f in files if not f['path'].lower().startswith('$systemupdate/')]

        total_bytes = sum(f['size'] for f in files) or 1
        written_bytes = 0
        extracted_paths = []
        base_abs = os.path.abspath(dest_dir)
        os.makedirs(base_abs, exist_ok=True)

        for entry in files:
            if cancel_event and cancel_event.is_set():
                raise InterruptedError('Cancelled by user')

            rel = entry['path']
            if only_prefix:
                rel = rel[len(only_prefix.rstrip('/')) + 1:]

            parts = [sanitize_folder_name(p) for p in rel.split('/') if p and p not in ('.', '..')]
            if not parts:
                continue

            out_path = os.path.abspath(os.path.join(base_abs, *parts))
            if not is_within_dir(out_path, base_abs, allow_equal=False):
                continue

            os.makedirs(os.path.dirname(out_path), exist_ok=True)
            self.fp.seek(entry['offset'])
            remaining = entry['size']
            with open(out_path, 'wb') as out_f:
                while remaining > 0:
                    if cancel_event and cancel_event.is_set():
                        raise InterruptedError('Cancelled by user')
                    chunk = self.fp.read(min(65536, remaining))
                    if not chunk:
                        break
                    out_f.write(chunk)
                    remaining -= len(chunk)
                    written_bytes += len(chunk)
                    if progress_cb:
                        progress_cb(written_bytes, total_bytes, entry['path'])

            extracted_paths.append(out_path)

        return extracted_paths


# ============ Pure-Python ISO -> GOD Converter (Chained SVOD + Optional iso2god-rs) ============

def find_iso2god_cli():
    """Return path to external `iso2god` / `iso2god-rs` binary next to app or on PATH, or None to use built-in SVOD builder."""
    return _find_bundled_or_path_cli(('iso2god', 'iso2god-rs'))


def _build_god_header(meta, part_count, total_data_bytes, top_hash, total_data_blocks):
    """Build a spec-compliant 0xB000-byte Xbox 360 LIVE/SVOD (GOD) container header."""
    header = bytearray(0xB000)
    header[0x0000:0x0004] = b'LIVE'

    # License Entry 0: Unrestricted full game license (XUID=all 0xFF, bits=0, flags=1)
    struct.pack_into('>QII', header, 0x022C, 0xFFFFFFFFFFFFFFFF, 0, 1)

    # Header size (0x0340) & Metadata fields
    struct.pack_into('>I', header, 0x0340, 0x0000B000)
    struct.pack_into('>I', header, 0x0344, 0x00007000)  # Content Type = Games on Demand
    struct.pack_into('>I', header, 0x0348, 2)           # Metadata Version = 2
    struct.pack_into('>Q', header, 0x034C, total_data_bytes)

    media_id = int(meta.get('media_id', '00000000'), 16)
    title_id = int(meta.get('title_id', '00000000'), 16)
    version = int(meta.get('version', 0))
    base_version = int(meta.get('base_version', 0))
    platform_id = int(meta.get('platform', 0))
    exec_type = int(meta.get('executable_type', 0))
    disc_num = max(1, int(meta.get('disc_number', 1)))
    disc_cnt = max(1, int(meta.get('disc_count', 1)))

    struct.pack_into('>IIIIBBBB', header, 0x0354,
                     media_id, version, base_version, title_id,
                     platform_id, exec_type, disc_num, disc_cnt)

    # SVOD Volume Descriptor (36 bytes at 0x0379)
    header[0x0379] = 0x24  # Descriptor size
    header[0x037A] = 0x01  # Block cache element count
    header[0x037B] = 0x00  # Worker thread processor
    header[0x037C] = 0x00  # Worker thread priority
    header[0x037D:0x0391] = top_hash[:20]
    header[0x0391] = 0x00  # Features / flags
    # Data block count (24-bit little-endian at 0x0392)
    header[0x0392] = total_data_blocks & 0xFF
    header[0x0393] = (total_data_blocks >> 8) & 0xFF
    header[0x0394] = (total_data_blocks >> 16) & 0xFF
    # Data block offset (24-bit little-endian at 0x0395 = 0)
    header[0x0395:0x0398] = b'\x00\x00\x00'

    # Data file count & combined size
    struct.pack_into('>I', header, 0x039D, part_count)
    struct.pack_into('>Q', header, 0x03A1, total_data_bytes)
    struct.pack_into('>I', header, 0x03A9, 1)  # Volume Type = 1 (SVOD)

    # Display Name (UTF-16BE at 0x0411) & Title Name (UTF-16BE at 0x1691, max 0x80 bytes before 0x1712)
    title_str = str(meta.get('title') or meta.get('title_id') or 'Xbox 360 Game')[:63]
    encoded_title = title_str.encode('utf-16-be')
    while len(encoded_title) > 0x7E and title_str:
        title_str = title_str[:-1]
        encoded_title = title_str.encode('utf-16-be')
    header[0x0411:0x0411 + len(encoded_title)] = encoded_title
    header[0x1691:0x1691 + len(encoded_title)] = encoded_title

    # Header SHA-1 integrity hash at 0x032C (covers 0x0344..0xB000)
    header[0x032C:0x0340] = hashlib.sha1(header[0x0344:0xB000]).digest()

    return bytes(header)


def _locate_god_output(output_root, title_id, media_id, existing_entries=None):
    """Find GOD header & .data directory case-insensitively after CLI conversion."""
    existing = set(existing_entries or ())
    tid_dir = None
    if os.path.isdir(output_root):
        for entry in os.listdir(output_root):
            if entry.upper() == title_id.upper() and os.path.isdir(os.path.join(output_root, entry)):
                tid_dir = os.path.join(output_root, entry)
                break
    if not tid_dir:
        return None, None, None

    god_parent = os.path.join(tid_dir, '00007000')
    if not os.path.isdir(god_parent):
        return None, None, None

    candidates = []
    for entry in os.listdir(god_parent):
        full = os.path.join(god_parent, entry)
        if os.path.isfile(full) and os.path.isdir(full + '.data'):
            candidates.append((entry, full, full + '.data'))

    for entry, full, data_d in candidates:
        if entry.upper() == media_id.upper():
            return god_parent, full, data_d
    for entry, full, data_d in candidates:
        if entry not in existing:
            return god_parent, full, data_d
    if candidates:
        return god_parent, candidates[0][1], candidates[0][2]
    return god_parent, os.path.join(god_parent, media_id), os.path.join(god_parent, f'{media_id}.data')


def convert_iso_to_god(iso_path, output_root, title_override='', progress_cb=None, cancel_event=None, use_cli_if_available=True):
    """Convert an Xbox 360 ISO into a GOD package under output_root/<TITLE_ID>/00007000/.

    Uses `iso2god-rs` if installed on PATH, otherwise runs the built-in pure-Python
    chained-hash SVOD builder.
    """
    with XISOReader(iso_path) as reader:
        meta = reader.inspect()
        base_offset = reader.base_offset

    if meta['iso_type'] == 'xbox_og':
        raise ValueError('This ISO is an Original Xbox game, not Xbox 360.')

    if title_override:
        meta['title'] = title_override

    title_id = format_title_id(meta.get('title_id'))
    media_id = format_title_id(meta.get('media_id'))
    if media_id == '00000000':
        media_id = hashlib.md5(os.path.basename(iso_path).encode('utf-8')).hexdigest()[:8].upper()
        meta['media_id'] = media_id

    cli_bin = find_iso2god_cli() if use_cli_if_available else None
    if cli_bin:
        existing_god_parent = os.path.join(output_root, title_id, '00007000')
        existing_entries = set(os.listdir(existing_god_parent)) if os.path.isdir(existing_god_parent) else set()
        try:
            cmd = [cli_bin, iso_path, output_root]
            if title_override:
                cmd.extend(['--game-title', title_override])
            proc = _run_cancellable_cmd(cmd, cancel_event=cancel_event, timeout=3600)
            if proc.returncode == 0:
                god_parent, header_path, data_dir = _locate_god_output(
                    output_root, title_id, media_id, existing_entries=existing_entries
                )
                if header_path and os.path.isfile(header_path):
                    parts = sorted(os.listdir(data_dir)) if (data_dir and os.path.isdir(data_dir)) else []
                    total_size = os.path.getsize(header_path) + sum(
                        os.path.getsize(os.path.join(data_dir, p)) for p in parts
                    )
                    return {
                        'engine': os.path.basename(cli_bin),
                        'title_id': title_id,
                        'media_id': os.path.basename(header_path),
                        'title': meta['title'],
                        'god_dir': god_parent,
                        'header_path': header_path,
                        'data_dir': data_dir,
                        'part_count': len(parts),
                        'total_size': total_size,
                    }
            else:
                logger.warning(
                    f"External iso2god CLI exited {proc.returncode}: {(proc.stderr or proc.stdout).strip()}"
                )
        except InterruptedError:
            raise
        except Exception as e:
            logger.warning(f"External iso2god CLI failed ({e}); falling back to built-in converter.")

    god_parent = os.path.join(output_root, title_id, '00007000')
    os.makedirs(god_parent, exist_ok=True)

    iso_size = os.path.getsize(iso_path)
    game_partition_size = max(0, iso_size - base_offset)
    total_blocks = (game_partition_size + GOD_BLOCK_SIZE - 1) // GOD_BLOCK_SIZE
    if total_blocks == 0:
        raise ValueError('ISO game partition is empty.')

    data_dir = os.path.join(god_parent, f'{media_id}.data')
    header_path = os.path.join(god_parent, media_id)
    if os.path.isdir(data_dir):
        shutil.rmtree(data_dir, ignore_errors=True)
    os.makedirs(data_dir, exist_ok=True)

    part_index = 0
    blocks_processed = 0
    total_written_bytes = 0
    part_records = []  # [(part_path, bytearray_master_table)]

    try:
        with open(iso_path, 'rb') as src:
            src.seek(base_offset)

            while blocks_processed < total_blocks:
                if cancel_event and cancel_event.is_set():
                    raise InterruptedError('Cancelled by user')

                part_path = os.path.join(data_dir, f'Data{part_index:04d}')
                part_blocks_remaining = min(GOD_BLOCKS_PER_PART, total_blocks - blocks_processed)
                master_table = bytearray(GOD_BLOCK_SIZE)
                subtable_index = 0

                with open(part_path, 'wb') as out_f:
                    out_f.write(master_table)  # Placeholder for master hash table at offset 0

                    while part_blocks_remaining > 0:
                        if cancel_event and cancel_event.is_set():
                            raise InterruptedError('Cancelled by user')

                        sub_count = min(GOD_BLOCKS_PER_SUBTABLE, part_blocks_remaining)
                        sub_data = src.read(sub_count * GOD_BLOCK_SIZE)
                        expected_len = sub_count * GOD_BLOCK_SIZE
                        if len(sub_data) < expected_len:
                            sub_data += b'\x00' * (expected_len - len(sub_data))

                        sub_table = bytearray(GOD_BLOCK_SIZE)
                        for b in range(sub_count):
                            blk = sub_data[b * GOD_BLOCK_SIZE:(b + 1) * GOD_BLOCK_SIZE]
                            sub_table[b * 20:(b + 1) * 20] = hashlib.sha1(blk).digest()

                        master_table[subtable_index * 20:(subtable_index + 1) * 20] = hashlib.sha1(sub_table).digest()
                        subtable_index += 1

                        out_f.write(sub_table)
                        out_f.write(sub_data)

                        blocks_processed += sub_count
                        part_blocks_remaining -= sub_count

                        if progress_cb:
                            progress_cb(
                                blocks_processed * GOD_BLOCK_SIZE,
                                total_blocks * GOD_BLOCK_SIZE,
                                f'Data{part_index:04d}'
                            )

                part_records.append((part_path, master_table))
                total_written_bytes += os.path.getsize(part_path)
                part_index += 1

        # Chain master hash tables in reverse: slot 203 (offset 4060) of Data{N} holds SHA1(Data{N+1}.master_table)
        next_master_hash = None
        top_hash = b'\x00' * 20
        for idx in range(len(part_records) - 1, -1, -1):
            p_path, m_table = part_records[idx]
            if next_master_hash is not None:
                m_table[203 * 20:204 * 20] = next_master_hash
            with open(p_path, 'r+b') as pf:
                pf.seek(0)
                pf.write(m_table)
            next_master_hash = hashlib.sha1(m_table).digest()
            if idx == 0:
                top_hash = next_master_hash

        header_bytes = _build_god_header(meta, part_index, total_written_bytes, top_hash, total_blocks)
        with open(header_path, 'wb') as hf:
            hf.write(header_bytes)
    except BaseException:
        shutil.rmtree(data_dir, ignore_errors=True)
        if os.path.isfile(header_path):
            try:
                os.remove(header_path)
            except OSError:
                pass
        raise

    return {
        'engine': 'builtin-python',
        'title_id': title_id,
        'media_id': media_id,
        'title': meta['title'],
        'god_dir': god_parent,
        'header_path': header_path,
        'data_dir': data_dir,
        'part_count': part_index,
        'total_size': total_written_bytes + len(header_bytes),
    }


# ============ Archive Extraction & Smart Post-Download Processor ============

def extract_input_archive(archive_path, work_dir, progress_cb=None, cancel_event=None):
    """Extract .zip, .tar.gz/.tgz, .gz/.iso.gz, or .7z/.rar (via 7z CLI) into work_dir."""
    lower = archive_path.lower()
    os.makedirs(work_dir, exist_ok=True)
    work_abs = os.path.abspath(work_dir)

    if lower.endswith('.zip'):
        extracted = []
        with zipfile.ZipFile(archive_path, 'r') as zf:
            members = [m for m in zf.infolist() if not m.is_dir()]
            total = sum(m.file_size for m in members) or 1
            done = 0
            for m in members:
                if cancel_event and cancel_event.is_set():
                    raise InterruptedError('Cancelled by user')
                raw_parts = [p for p in m.filename.replace('\\', '/').split('/') if p and p not in ('.', '..')]
                if not raw_parts or any(p.lower() == '__macosx' for p in raw_parts) or _is_ignorable_dotfile(raw_parts[-1]):
                    continue
                parts = [sanitize_folder_name(p) for p in raw_parts]
                target = os.path.abspath(os.path.join(work_abs, *parts))
                if not is_within_dir(target, work_abs, allow_equal=False):
                    continue
                os.makedirs(os.path.dirname(target), exist_ok=True)
                with zf.open(m, 'r') as src, open(target, 'wb') as dst:
                    while True:
                        if cancel_event and cancel_event.is_set():
                            raise InterruptedError('Cancelled by user')
                        chunk = src.read(65536)
                        if not chunk:
                            break
                        dst.write(chunk)
                        done += len(chunk)
                        if progress_cb:
                            progress_cb(done, total, m.filename)
                extracted.append(target)
        return extracted

    if lower.endswith(('.tar.gz', '.tgz')):
        extracted = []
        with tarfile.open(archive_path, 'r:gz') as tf:
            members = [m for m in tf.getmembers() if m.isreg()]
            total = sum(m.size for m in members) or 1
            done = 0
            for m in members:
                if cancel_event and cancel_event.is_set():
                    raise InterruptedError('Cancelled by user')
                raw_parts = [p for p in m.name.replace('\\', '/').split('/') if p and p not in ('.', '..')]
                if not raw_parts or any(p.lower() == '__macosx' for p in raw_parts) or _is_ignorable_dotfile(raw_parts[-1]):
                    continue
                parts = [sanitize_folder_name(p) for p in raw_parts]
                target = os.path.abspath(os.path.join(work_abs, *parts))
                if not is_within_dir(target, work_abs, allow_equal=False):
                    continue
                os.makedirs(os.path.dirname(target), exist_ok=True)
                src = tf.extractfile(m)
                if not src:
                    continue
                with src, open(target, 'wb') as dst:
                    while True:
                        if cancel_event and cancel_event.is_set():
                            raise InterruptedError('Cancelled by user')
                        chunk = src.read(65536)
                        if not chunk:
                            break
                        dst.write(chunk)
                        done += len(chunk)
                        if progress_cb:
                            progress_cb(done, total, m.name)
                extracted.append(target)
        return extracted

    if lower.endswith('.gz'):
        out_name = os.path.basename(archive_path)[:-3] or 'extracted.iso'
        out_path = os.path.join(work_abs, sanitize_folder_name(out_name))
        total = os.path.getsize(archive_path) or 1
        with gzip.open(archive_path, 'rb') as src, open(out_path, 'wb') as dst:
            while True:
                if cancel_event and cancel_event.is_set():
                    raise InterruptedError('Cancelled by user')
                chunk = src.read(65536)
                if not chunk:
                    break
                dst.write(chunk)
                if progress_cb:
                    progress_cb(min(total, src.fileobj.tell()), total, out_name)
        if not os.path.splitext(out_path)[1]:
            is_xiso = False
            try:
                with XISOReader(out_path):
                    is_xiso = True
            except Exception:
                pass
            if is_xiso:
                iso_out = out_path + '.iso'
                os.replace(out_path, iso_out)
                out_path = iso_out
        return [out_path]

    if lower.endswith(('.7z', '.rar')):
        ext_kind, ext_bin = find_7z_extractor()
        if not ext_kind:
            raise RuntimeError(
                f'Cannot extract {os.path.basename(archive_path)}: install 7-Zip (`7z` on PATH).'
            )
        if ext_kind == '7z':
            cmd = [ext_bin, 'x', '-y', f'-o{work_abs}', archive_path]
        else:
            cmd = [ext_bin, '-xf', archive_path, '-C', work_abs]
        proc = _run_cancellable_cmd(cmd, cancel_event=cancel_event, timeout=3600)
        if proc.returncode != 0:
            raise RuntimeError(f'{ext_kind} extraction failed: {proc.stderr.strip() or proc.stdout.strip()}')
        work_real = os.path.realpath(work_abs)
        extracted = []
        for root_d, dirs, files in os.walk(work_abs):
            for d in list(dirs):
                if d.lower() == '__macosx':
                    shutil.rmtree(os.path.join(root_d, d), ignore_errors=True)
            dirs[:] = [d for d in dirs if d.lower() != '__macosx']
            for fn in files:
                full = os.path.join(root_d, fn)
                if _is_ignorable_dotfile(fn):
                    try:
                        os.remove(full)
                    except OSError:
                        pass
                    continue
                if os.path.islink(full):
                    try:
                        os.unlink(full)
                    except OSError:
                        pass
                    continue
                if is_within_dir(os.path.realpath(full), work_real, allow_equal=False):
                    extracted.append(full)
        return extracted

    return [archive_path]


def _parse_cue_referenced_files(cue_path):
    """Return list of referenced companion filenames (basenames) from a .cue sheet."""
    refs = []
    try:
        raw = Path(cue_path).read_text(encoding='utf-8', errors='replace')
        for match in re.finditer(r'FILE\s+(?:"([^"]+)"|(\S+))', raw, flags=re.IGNORECASE):
            ref = match.group(1) if match.group(1) is not None else match.group(2)
            base = os.path.basename(ref.replace('\\', '/')).strip()
            if base:
                refs.append(base)
    except OSError:
        pass
    return refs


def _fix_cue_paths(cue_path, rename_map=None):
    """Rewrite any absolute or directory-prefixed paths in a .cue sheet to flat local filenames,
    applying optional `rename_map` (lowercase old basename -> new flat filename)."""
    rmap = {k.lower(): v for k, v in (rename_map or {}).items()}
    try:
        raw = Path(cue_path).read_text(encoding='utf-8', errors='replace')

        def _repl(match):
            ref = match.group(1) if match.group(1) is not None else match.group(2)
            orig_base = os.path.basename(ref.replace('\\', '/'))
            sanitized = sanitize_folder_name(orig_base)
            mapped = rmap.get(orig_base.lower()) or rmap.get(sanitized.lower()) or sanitized
            return f'FILE "{mapped}"'

        fixed = re.sub(
            r'FILE\s+(?:"([^"]+)"|(\S+))',
            _repl,
            raw,
            flags=re.IGNORECASE
        )
        if fixed != raw:
            Path(cue_path).write_text(fixed, encoding='utf-8')
    except OSError:
        pass


def _flatten_files_to_dir(
    valid_files,
    dest_dir,
    source_root,
    archive_stem='',
    move_fn=None,
):
    """Move `valid_files` FLAT directly into `dest_dir` (no game subfolders inside psx/, n64/, etc.).
    Resolves basename collisions (and generic track names like `Track 01.bin`) with clean flat prefixes
    and automatically rewrites any `.cue` FILE references so disc games still boot cleanly.
    """
    os.makedirs(dest_dir, exist_ok=True)
    mover = move_fn or safe_move_file
    clean_stem = sanitize_folder_name(archive_stem) if archive_stem else ''

    # Group files by their source parent folder so each .cue shares a rename_map with its sibling .bin tracks
    groups = {}
    for vf in valid_files:
        groups.setdefault(os.path.dirname(os.path.abspath(vf)), []).append(vf)

    existing_lower = {
        fn.lower() for fn in os.listdir(dest_dir)
        if os.path.isfile(os.path.join(dest_dir, fn))
    }
    generic_track_re = re.compile(r'^(?:track\s*\d+|disc\s*\d+|cd\s*\d+|image|game|rom)\.[a-z0-9]+$', re.I)

    placed_paths = []
    for parent_dir, group_files in groups.items():
        # Determine an informative prefix if needed (parent folder name inside archive or outer archive stem)
        rel_parent = ''
        if source_root:
            try:
                rp = os.path.relpath(parent_dir, source_root).replace('\\', '/')
                if rp not in ('.', ''):
                    rel_parent = sanitize_folder_name(rp.split('/')[-1])
            except ValueError:
                pass
        prefix = rel_parent or clean_stem

        # Place non-.cue files first so we know their final flattened names before rewriting .cue sheets
        non_cues = [f for f in group_files if not f.lower().endswith('.cue')]
        cues = [f for f in group_files if f.lower().endswith('.cue')]
        rename_map = {}

        for vf in non_cues + cues:
            orig_name = os.path.basename(vf)
            san_name = sanitize_folder_name(orig_name)
            candidate_name = san_name

            # Disambiguate generic names like "Track 01.bin" or collisions with already-placed files in dest_dir
            needs_prefix = bool(prefix) and (
                generic_track_re.match(san_name)
                or (candidate_name.lower() in existing_lower and not os.path.abspath(vf) == os.path.abspath(os.path.join(dest_dir, candidate_name)))
            )
            if needs_prefix and not san_name.lower().startswith(prefix.lower()):
                candidate_name = sanitize_folder_name(f'{prefix} - {san_name}')

            if candidate_name.lower() in existing_lower:
                stem, ext = os.path.splitext(candidate_name)
                idx = 2
                while f'{stem} ({idx}){ext}'.lower() in existing_lower:
                    idx += 1
                candidate_name = f'{stem} ({idx}){ext}'

            dest_file = os.path.join(dest_dir, candidate_name)
            mover(vf, dest_file)
            existing_lower.add(candidate_name.lower())
            rename_map[orig_name.lower()] = candidate_name
            rename_map[san_name.lower()] = candidate_name
            placed_paths.append(dest_file)

        for dest_f in placed_paths:
            if dest_f.lower().endswith('.cue') and os.path.basename(dest_f).lower() in {
                rename_map.get(os.path.basename(c).lower(), '').lower() for c in cues
            }:
                _fix_cue_paths(dest_f, rename_map=rename_map)

    return placed_paths


def _copy_ignore_system_update(_src_dir, names):
    return [n for n in names if n.lower() == '$systemupdate']


def safe_move_file(src_path, dest_path, progress_cb=None, cancel_event=None):
    """Move a file safely across volumes (instant os.replace on same FS; chunked atomic copy across drives)."""
    os.makedirs(os.path.dirname(os.path.abspath(dest_path)), exist_ok=True)
    if os.path.abspath(src_path) == os.path.abspath(dest_path):
        return dest_path
    try:
        os.replace(src_path, dest_path)
        return dest_path
    except OSError as exc:
        if exc.errno not in (errno.EXDEV, errno.EACCES, errno.EPERM):
            raise

    total = os.path.getsize(src_path) or 1
    copied = 0
    part_path = dest_path + '.part'
    try:
        with open(src_path, 'rb') as sf, open(part_path, 'wb') as df:
            while True:
                if cancel_event and cancel_event.is_set():
                    raise InterruptedError('Cancelled by user')
                chunk = sf.read(524288)
                if not chunk:
                    break
                df.write(chunk)
                copied += len(chunk)
                if progress_cb:
                    progress_cb(copied, total, os.path.basename(dest_path))
        os.replace(part_path, dest_path)
    except BaseException:
        if os.path.exists(part_path):
            try:
                os.remove(part_path)
            except OSError:
                pass
        raise
    try:
        os.remove(src_path)
    except OSError:
        pass
    return dest_path


def _extract_archive_recursive(
    archive_path,
    work_dir,
    should_unpack_inner_fn=None,
    progress_cb=None,
    cancel_event=None,
    max_depth=3,
    _depth=0,
):
    """Extract an archive and recursively inspect/extract nested folders and nested archives up to max_depth."""
    extracted = extract_input_archive(
        archive_path, work_dir, progress_cb=progress_cb, cancel_event=cancel_event
    )
    if _depth >= max_depth or not should_unpack_inner_fn:
        return extracted

    final_files = []
    for fpath in extracted:
        if cancel_event and cancel_event.is_set():
            raise InterruptedError('Cancelled by user')
        if not os.path.isfile(fpath):
            continue
        low = fpath.lower()
        if low.endswith(ARCHIVE_EXTENSIONS) and should_unpack_inner_fn(fpath, _depth + 1):
            nested_dir = os.path.join(
                os.path.dirname(fpath),
                sanitize_folder_name(Path(fpath).stem) + f'_d{_depth + 1}'
            )
            try:
                inner_files = _extract_archive_recursive(
                    fpath,
                    nested_dir,
                    should_unpack_inner_fn=should_unpack_inner_fn,
                    progress_cb=progress_cb,
                    cancel_event=cancel_event,
                    max_depth=max_depth,
                    _depth=_depth + 1,
                )
                if inner_files:
                    try:
                        os.remove(fpath)
                    except OSError:
                        pass
                    final_files.extend(inner_files)
                else:
                    final_files.append(fpath)
            except InterruptedError:
                raise
            except Exception as exc:
                logger.debug(f'Nested archive inspect failed for {fpath}: {exc}')
                final_files.append(fpath)
        else:
            final_files.append(fpath)
    return final_files


# ---- Deep Auto-Sort Engine (Binary Headers + Recursive Folder/Zip Inspection + Context Clues) ----

_GBA_NINTENDO_LOGO_PREFIX = bytes([0x24, 0xFF, 0xAE, 0x51, 0x69, 0x9A, 0xA2, 0x21])
_GB_NINTENDO_LOGO_PREFIX = bytes([0xCE, 0xED, 0x66, 0x66, 0xCC, 0x0D, 0x00, 0x0B])

_CONTEXT_CONSOLE_PATTERNS = [
    ('xbox360', re.compile(r'\b(?:xbox\s*360|x360|xbox360|xbla)\b', re.I)),
    ('xbox_og', re.compile(r'\b(?:original\s*xbox|xbox\s*original|xbox\s*og|microsoft\s*-\s*xbox(?!\s*360)|xiso)\b', re.I)),
    ('ps1', re.compile(r'\b(?:playstation\s*1|sony\s*-\s*playstation(?!\s*[2345p])|psx|ps1|psone)\b', re.I)),
    ('gba', re.compile(r'\b(?:game\s*boy\s*advance|gameboy\s*advance|gba)\b', re.I)),
    ('gb', re.compile(r'\b(?:game\s*boy\s*color|gameboy\s*color|game\s*boy|gameboy|gbc)\b', re.I)),
    ('snes', re.compile(r'\b(?:super\s*nintendo|super\s*famicom|snes|sfc)\b', re.I)),
    ('n64', re.compile(r'\b(?:nintendo\s*64|n64)\b', re.I)),
    ('nes', re.compile(r'\b(?:nintendo\s*entertainment\s*system|famicom\s*disk|famicom|nes)\b', re.I)),
    ('sega_cd', re.compile(r'\b(?:sega\s*cd|mega[\s-]*cd|megacd)\b', re.I)),
    ('sega32x', re.compile(r'\b(?:sega\s*32x|32x)\b', re.I)),
    ('megadrive', re.compile(r'\b(?:sega\s*genesis|mega\s*drive|megadrive|genesis)\b', re.I)),
    ('gamegear', re.compile(r'\b(?:game\s*gear|gamegear)\b', re.I)),
    ('mastersystem', re.compile(r'\b(?:master\s*system|sg-1000|sg1000)\b', re.I)),
    ('pce_cd', re.compile(r'\b(?:pc\s*engine\s*cd|turbografx[\s-]*cd|pce[\s-]*cd|tg-?cd)\b', re.I)),
    ('pcfx', re.compile(r'\b(?:pc-?fx|supergrafx|super\s*grafx)\b', re.I)),
    ('pce', re.compile(r'\b(?:pc\s*engine|turbografx|tg-?16|pce)\b', re.I)),
    ('neo_geo_cd', re.compile(r'\b(?:neo\s*geo\s*cd|neogeocd|neocd)\b', re.I)),
    ('ngp_beetle', re.compile(r'\b(?:neo\s*geo\s*pocket|neogeo\s*pocket|ngpc|ngp)\b', re.I)),
    ('wonderswan', re.compile(r'\b(?:wonderswan|wonder\s*swan)\b', re.I)),
    ('virtualboy', re.compile(r'\b(?:virtual\s*boy|virtualboy)\b', re.I)),
    ('atarilynx', re.compile(r'\b(?:atari\s*lynx|atarilynx)\b', re.I)),
    ('atari2600', re.compile(r'\b(?:atari\s*2600|atari2600)\b', re.I)),
    ('atari5200', re.compile(r'\b(?:atari\s*5200|atari5200)\b', re.I)),
    ('atari800', re.compile(r'\b(?:atari\s*800|atari\s*8-?bit|atari800)\b', re.I)),
    ('c64', re.compile(r'\b(?:commodore\s*64|c64)\b', re.I)),
    ('amigacd32', re.compile(r'\b(?:amiga\s*cd32|cd32)\b', re.I)),
    ('amiga1200', re.compile(r'\b(?:amiga\s*1200|a1200|amiga\s*aga)\b', re.I)),
    ('amiga500', re.compile(r'\b(?:amiga\s*500|a500|commodore\s*-\s*amiga|amiga)\b', re.I)),
    ('dos', re.compile(r'\b(?:ms-?dos|dosbox|dos\s*games)\b', re.I)),
    ('scummvm', re.compile(r'\b(?:scummvm|scumm)\b', re.I)),
    ('mame2003', re.compile(r'\b(?:mame\s*2003|mame2003|mame)\b', re.I)),
    ('arcade', re.compile(r'\b(?:fbneo|final\s*burn|finalburn|cps1|cps2|cps3|neogeo\s*aes|neogeo\s*mvs|arcade)\b', re.I)),
    ('msx2', re.compile(r'\b(?:msx2\+?|bluemsx|msx)\b', re.I)),
    ('x68000', re.compile(r'\b(?:x68000|sharp\s*x68000)\b', re.I)),
    ('3do', re.compile(r'\b(?:3do|3do\s*company)\b', re.I)),
    ('spectrum', re.compile(r'\b(?:zx\s*spectrum|spectrum)\b', re.I)),
    ('cannonball', re.compile(r'\b(?:cannonball|outrun)\b', re.I)),
    ('prboom', re.compile(r'\b(?:prboom|doom\s*wad)\b', re.I)),
    ('quake', re.compile(r'\b(?:quake\s*1|quake\s*pak)\b', re.I)),
]


def detect_console_from_context(text):
    """Extract ordered candidate consoles from text metadata (IA identifier, title, folder/file names)."""
    if not text:
        return []
    cleaned = re.sub(r'[_./\\-]+', ' ', str(text))
    hits = []
    for ckey, pattern in _CONTEXT_CONSOLE_PATTERNS:
        if pattern.search(cleaned):
            hits.append(ckey)
    return hits


def detect_console_binary_magic(filepath):
    """Inspect file headers/binary magic to identify the console with high confidence."""
    if not os.path.isfile(filepath):
        return None
    lower = filepath.lower()
    try:
        fsize = os.path.getsize(filepath)
        if fsize < 16:
            return None
        with open(filepath, 'rb') as f:
            head = f.read(min(fsize, 65536))
    except OSError:
        return None

    # 1. Xbox 360 / Original Xbox executables & STFS packages
    if head[:4] == b'XEX2':
        return 'xbox360'
    if head[:4] == b'XBEH':
        return 'xbox_og'
    if head[:4] in STFS_MAGICS and fsize >= 0x500:
        stfs = parse_stfs_header(filepath)
        if stfs:
            return 'xbox_og' if stfs['content_type_folder'] == '00005000' else 'xbox360'

    # 2. Xbox 360 / Xbox OG XISO/XGD disc images
    if lower.endswith(('.iso', '.xiso', '.img', '.bin')) and fsize >= 131072:
        try:
            with XISOReader(filepath) as rdr:
                info = rdr.inspect()
                if info['iso_type'] in ('xbox360', 'xbox360_dlc_disc'):
                    return 'xbox360'
                if info['iso_type'] == 'xbox_og':
                    return 'xbox_og'
        except Exception:
            pass

    # 3. Handheld / Cartridge binary headers
    if head[:4] in (b'NES\x1a', b'FDS\x1a'):
        return 'nes'
    if head[:4] in (b'\x80\x37\x12\x40', b'\x37\x80\x40\x12', b'\x40\x12\x37\x80'):
        return 'n64'
    if len(head) >= 0xA0 and head[0x04:0x0C] == _GBA_NINTENDO_LOGO_PREFIX:
        return 'gba'
    if len(head) >= 0x134 and head[0x104:0x10C] == _GB_NINTENDO_LOGO_PREFIX:
        return 'gb'
    if head[:4] == b'LYNX':
        return 'atarilynx'
    if head[:4] in (b'IWAD', b'PWAD'):
        return 'prboom'
    if head[:4] == b'PACK' and lower.endswith('.pak'):
        return 'quake'
    if len(head) >= 0x120:
        sega_hdr = head[0x100:0x110]
        if b'SEGA 32X' in sega_hdr:
            return 'sega32x'
        if b'SEGA MEGA DRIVE' in sega_hdr or b'SEGA GENESIS' in sega_hdr:
            return 'megadrive'
        if b'SEGADISCSYSTEM' in head[:0x100] or b'SEGABOOT' in head[:0x100]:
            return 'sega_cd'

    # 4. Optical disc images (.iso, .bin, .img, .mdf)
    if lower.endswith(('.iso', '.bin', '.img', '.mdf')) and fsize >= 32768:
        # 3DO Opera filesystem signature
        if head[:6] == b'\x01ZZZZZ' or b'\x01ZZZZZ' in head[:0x200]:
            return '3do'
        # Primary Volume Descriptor (sector 16 = 0x8000 for 2048-byte, 0x9318 for 2352-byte Mode2/Raw)
        if b'PLAYSTATION' in head or b'PS-X EXE' in head or b'BOOT = cdrom:' in head:
            return 'ps1'
        if b'SEGADISCSYSTEM' in head or b'SEGABOOT' in head:
            return 'sega_cd'
        if b'PC Engine CD-ROM' in head or b'HUDSON SOFT' in head[:0x4000]:
            return 'pce_cd'
        if b'AMIGA' in head[:0x9800] and (b'CD32' in head[:0x9800] or b'CDTV' in head[:0x9800]):
            return 'amigacd32'
        # Scan up to 1MB for SYSTEM.CNF / PLAYSTATION if sector layout is raw Mode 2
        try:
            with open(filepath, 'rb') as f:
                f.seek(0)
                sample = f.read(min(fsize, 524288))
            if b'PLAYSTATION' in sample or b'BOOT = cdrom:' in sample or b'SYSTEM.CNF;1' in sample:
                return 'ps1'
            if b'SEGADISCSYSTEM' in sample:
                return 'sega_cd'
            if b'IPL.TXT;1' in sample and b'NEO' in sample:
                return 'neo_geo_cd'
        except OSError:
            pass

    return None


def detect_console_deep(
    filepath,
    console_config,
    item_identifier='',
    item_title='',
    archive_filename='',
    cancel_event=None,
    max_depth=3,
):
    """Deeply determine which console a downloaded file belongs to by inspecting:
    1. Binary headers / magic (XISO, STFS, PS1, Sega CD, 3DO, GBA, GB, NES, N64, Genesis, etc.)
    2. Recursive inspection of nested folders and nested archives (up to max_depth)
    3. Extension matching + Internet Archive context clues (identifier, item title, path).
    Returns (console_key_or_None, reason_string).
    """
    ambiguous_archives = {'.zip', '.7z', '.rar', '.gz', '.tar.gz', '.tgz'}

    # Build maps of readable non-archive extensions -> list of supporting consoles
    ext_to_consoles = {}
    for ckey, cfg in console_config.items():
        for ext in cfg.get('readable_extensions', []):
            e = ext.lower()
            if e in ambiguous_archives:
                continue
            ext_to_consoles.setdefault(e, []).append(ckey)

    sorted_exts = sorted(ext_to_consoles.keys(), key=len, reverse=True)

    def _ext_candidates(name_str):
        low = os.path.basename(str(name_str).replace('\\', '/')).lower()
        if low.endswith('.iso.gz'):
            return ['xbox360']
        for ext in sorted_exts:
            if low.endswith(ext):
                return list(ext_to_consoles[ext])
        return []

    context_text = ' '.join(x for x in (item_identifier, item_title, archive_filename, os.path.basename(filepath)) if x)
    context_hits = detect_console_from_context(context_text)

    def _pick_from_candidates(cands, extra_context=''):
        if not cands:
            return None
        if len(cands) == 1:
            return cands[0]
        local_hits = detect_console_from_context(extra_context) + context_hits
        for h in local_hits:
            if h in cands:
                return h
        return None

    # Step 1: Direct binary magic check on the downloaded file itself
    magic_hit = detect_console_binary_magic(filepath)
    if magic_hit:
        return magic_hit, 'binary header'

    # Step 2: Direct unambiguous filename extension check
    direct_cands = _ext_candidates(filepath)
    if len(direct_cands) == 1:
        return direct_cands[0], 'extension'
    if direct_cands:
        picked = _pick_from_candidates(direct_cands)
        if picked:
            return picked, 'extension + context'

    # Step 3: Archive inspection (recursively inspect folders and nested zips/archives)
    lower = filepath.lower()
    if lower.endswith(ARCHIVE_EXTENSIONS):
        # Fast peek inside .zip before extracting
        if lower.endswith('.zip'):
            try:
                with zipfile.ZipFile(filepath, 'r') as zf:
                    members = [
                        m.filename for m in zf.infolist()
                        if not m.is_dir()
                        and not _is_ignorable_dotfile(os.path.basename(m.filename))
                        and '__macosx' not in m.filename.lower().split('/')
                    ]
                if members:
                    inner_context = ' '.join(members[:20])
                    # Look for default.xex / default.xbe inside nested folders
                    basenames_low = {os.path.basename(m).lower() for m in members}
                    if 'default.xex' in basenames_low:
                        return 'xbox360', 'zip contains default.xex'
                    if 'default.xbe' in basenames_low:
                        return 'xbox_og', 'zip contains default.xbe'

                    # Check member extensions across all nested folders inside the zip
                    unique_votes = {}
                    shared_sets = []
                    has_nested_archive = False
                    for m in members:
                        if m.lower().endswith(ARCHIVE_EXTENSIONS):
                            has_nested_archive = True
                        mc = _ext_candidates(m)
                        if len(mc) == 1:
                            unique_votes[mc[0]] = unique_votes.get(mc[0], 0) + 1
                        elif mc:
                            shared_sets.append(mc)

                    if unique_votes:
                        winner = max(unique_votes.items(), key=lambda kv: kv[1])[0]
                        return winner, 'zip contents'

                    # If zip contains a .cue/.bin/.chd/.iso or other shared ext, check context first
                    if shared_sets:
                        common = set(shared_sets[0])
                        for s in shared_sets[1:]:
                            inter = common & set(s)
                            if inter:
                                common = inter
                        picked = _pick_from_candidates(sorted(common), extra_context=inner_context)
                        if picked:
                            return picked, 'zip contents + context'

                    # If it looks like an arcade/zip-based core from context (e.g. MAME/FBNeo/MSX/NGP/Spectrum)
                    # and has no nested archives or disc images, match zip-based core from context
                    if not has_nested_archive and not shared_sets:
                        zip_only_cores = [
                            k for k, c in console_config.items() if c.get('keep_zip_as_rom')
                        ]
                        for h in detect_console_from_context(inner_context) + context_hits:
                            if h in zip_only_cores:
                                return h, 'arcade/zip core context'
            except zipfile.BadZipFile:
                return None, 'corrupt zip'

        # Deep recursive extraction & binary/extension inspection on host staging SSD
        probe_dir = tempfile.mkdtemp(prefix='c360_probe_')
        try:
            def _should_recurse(inner_path, _next_depth):
                return inner_path.lower().endswith(ARCHIVE_EXTENSIONS)

            extracted = _extract_archive_recursive(
                filepath,
                probe_dir,
                should_unpack_inner_fn=_should_recurse,
                cancel_event=cancel_event,
                max_depth=max_depth,
            )
            if extracted:
                inner_paths_text = ' '.join(os.path.relpath(p, probe_dir) for p in extracted[:30])
                # 3a. Binary magic on extracted files (check largest/disc/executable files first)
                prioritized = sorted(
                    extracted,
                    key=lambda p: (
                        0 if os.path.basename(p).lower() in ('default.xex', 'default.xbe') else
                        (1 if p.lower().endswith(('.iso', '.xiso', '.bin', '.img', '.mdf')) else 2),
                        -os.path.getsize(p) if os.path.isfile(p) else 0
                    )
                )
                for ep in prioritized[:25]:
                    if cancel_event and cancel_event.is_set():
                        raise InterruptedError('Cancelled by user')
                    m_hit = detect_console_binary_magic(ep)
                    if m_hit:
                        return m_hit, f'extracted binary header ({os.path.basename(ep)})'

                # 3b. Extension voting across all recursively extracted files
                unique_votes = {}
                shared_sets = []
                for ep in extracted:
                    mc = _ext_candidates(ep)
                    if len(mc) == 1:
                        unique_votes[mc[0]] = unique_votes.get(mc[0], 0) + 1
                    elif mc:
                        shared_sets.append(mc)

                if unique_votes:
                    winner = max(unique_votes.items(), key=lambda kv: kv[1])[0]
                    return winner, 'extracted ROM extension'

                if shared_sets:
                    common = set(shared_sets[0])
                    for s in shared_sets[1:]:
                        inter = common & set(s)
                        if inter:
                            common = inter
                    picked = _pick_from_candidates(sorted(common), extra_context=inner_paths_text)
                    if picked:
                        return picked, 'extracted contents + context'
        except InterruptedError:
            raise
        except Exception as exc:
            logger.debug(f'Deep probe extraction notice for {filepath}: {exc}')
        finally:
            shutil.rmtree(probe_dir, ignore_errors=True)

        # Final context fallback for zip-only arcade/computer ROMsets (e.g. fbneo, mame2003, spectrum, msx, ngp)
        if lower.endswith(('.zip', '.7z')):
            zip_cores = [k for k, c in console_config.items() if c.get('keep_zip_as_rom')]
            for h in context_hits:
                if h in zip_cores:
                    return h, 'context match (zip ROMset)'

    return None, 'unspecified'


def process_downloaded_file(
    downloaded_path,
    console_key,
    console_config,
    dest_dir,
    xbox_content_dir,
    xbox_og_dir,
    xbox360_games_dir=None,
    strip_system_update=True,
    delete_on_invalid=True,
    progress_cb=None,
    cancel_event=None
):
    """Post-process a downloaded file for an emulator folder, Xbox 360 Games (GOD-only), or Xbox OG folder."""
    result = {
        'kept_paths': [],
        'deleted_files': [],
        'converted_god': [],
        'warnings': [],
        'action': 'saved',
    }

    if not os.path.isfile(downloaded_path):
        return result

    god_dest_dir = xbox360_games_dir or xbox_content_dir
    fname = os.path.basename(downloaded_path)
    lower = fname.lower()
    is_archive = lower.endswith(ARCHIVE_EXTENSIONS)

    def _remove_invalid_source():
        if delete_on_invalid and os.path.isfile(downloaded_path):
            try:
                os.remove(downloaded_path)
            except OSError:
                pass

    # ---- CASE 1: XBOX 360 (GOD-ONLY & STFS Content) ----
    if console_key == 'xbox360':
        os.makedirs(god_dest_dir, exist_ok=True)
        os.makedirs(xbox_content_dir, exist_ok=True)
        temp_stage = tempfile.mkdtemp(prefix='c360_dl_')
        try:
            candidates = [downloaded_path]
            if is_archive:
                if progress_cb:
                    progress_cb('Extracting archive', 0, 100, fname)
                candidates = _extract_archive_recursive(
                    downloaded_path, temp_stage,
                    should_unpack_inner_fn=lambda p, _d: p.lower().endswith(ARCHIVE_EXTENSIONS),
                    progress_cb=lambda d, t, n: progress_cb('Extracting archive', d, t, n) if progress_cb else None,
                    cancel_event=cancel_event,
                    max_depth=3,
                )

            god_headers = {c for c in candidates if os.path.isdir(c + '.data') and parse_stfs_header(c)}
            valid_found = False

            for c in candidates:
                if cancel_event and cancel_event.is_set():
                    raise InterruptedError('Cancelled by user')
                if any(c.startswith(gh + '.data' + sep) for gh in god_headers for sep in (os.sep, '/')):
                    continue

                if c.lower().endswith(('.iso', '.xiso')):
                    try:
                        with XISOReader(c) as rdr:
                            iso_info = rdr.inspect()
                    except Exception:
                        iso_info = None

                    if not iso_info or iso_info['iso_type'] == 'unknown':
                        result['deleted_files'].append(os.path.basename(c))
                        continue

                    if iso_info['iso_type'] == 'xbox_og':
                        os.makedirs(xbox_og_dir, exist_ok=True)
                        tid = format_title_id(iso_info['title_id'])
                        game_dir = os.path.join(xbox_og_dir, sanitize_folder_name(f"{iso_info['title']} [{tid}]"))
                        with XISOReader(c) as rdr:
                            rdr.extract_all(
                                game_dir, strip_system_update=strip_system_update,
                                progress_cb=lambda d, t, n: progress_cb('Extracting Xbox OG ISO', d, t, n) if progress_cb else None,
                                cancel_event=cancel_event
                            )
                        result['kept_paths'].append(game_dir)
                        result['warnings'].append(
                            f'"{os.path.basename(c)}" is an Original Xbox ISO — extracted to {game_dir}'
                        )
                        valid_found = True
                        continue

                    if iso_info.get('embedded_content_count', 0) > 0:
                        with XISOReader(c) as rdr:
                            dlc_paths = rdr.extract_all(
                                xbox_content_dir,
                                only_prefix='Content/0000000000000000',
                                progress_cb=lambda d, t, n: progress_cb('Extracting embedded DLC', d, t, n) if progress_cb else None,
                                cancel_event=cancel_event
                            )
                        result['kept_paths'].extend(dlc_paths or [xbox_content_dir])
                        if iso_info['iso_type'] == 'xbox360_dlc_disc':
                            result['action'] = 'extracted'
                        valid_found = True

                    if iso_info['iso_type'] == 'xbox360':
                        if progress_cb:
                            progress_cb('Converting ISO -> GOD', 0, 100, os.path.basename(c))
                        god_res = convert_iso_to_god(
                            c, god_dest_dir,
                            title_override=Path(c).stem,
                            progress_cb=lambda d, t, n: progress_cb('Converting ISO -> GOD', d, t, n) if progress_cb else None,
                            cancel_event=cancel_event
                        )
                        result['kept_paths'].insert(0, god_res['header_path'])
                        result['converted_god'].append(f"{god_res['title']} [{god_res['title_id']}]")
                        result['action'] = 'converted_god'
                        valid_found = True

                elif c in god_headers:
                    stfs = parse_stfs_header(c)
                    target_base_dir = god_dest_dir if stfs['content_type_folder'] == '00007000' else xbox_content_dir
                    dest_folder = os.path.join(target_base_dir, stfs['title_id'], stfs['content_type_folder'])
                    os.makedirs(dest_folder, exist_ok=True)
                    h_name = os.path.basename(c)
                    dest_header = os.path.join(dest_folder, h_name)
                    if os.path.abspath(c) != os.path.abspath(dest_header):
                        shutil.copy2(c, dest_header)
                    if os.path.abspath(c + '.data') != os.path.abspath(dest_header + '.data'):
                        shutil.copytree(c + '.data', dest_header + '.data', dirs_exist_ok=True)
                    result['kept_paths'].append(dest_header)
                    valid_found = True

                else:
                    stfs = parse_stfs_header(c)
                    if stfs:
                        dest_folder = os.path.join(xbox_content_dir, stfs['title_id'], stfs['content_type_folder'])
                        os.makedirs(dest_folder, exist_ok=True)
                        dest_file = os.path.join(dest_folder, os.path.basename(c))
                        if os.path.abspath(c) != os.path.abspath(dest_file):
                            shutil.copy2(c, dest_file)
                        result['kept_paths'].append(dest_file)
                        valid_found = True
                    else:
                        result['deleted_files'].append(os.path.basename(c))

            kept_abs = {os.path.abspath(p) for p in result['kept_paths']}
            if (valid_found or delete_on_invalid) and os.path.isfile(downloaded_path) and os.path.abspath(downloaded_path) not in kept_abs:
                try:
                    os.remove(downloaded_path)
                except OSError:
                    pass

            if not valid_found:
                result['action'] = 'deleted_invalid'
                result['warnings'].append(
                    f'"{fname}" had no valid Xbox 360 ISO, GOD, XBLA, DLC, or TU files — removed ({len(result["deleted_files"])} file(s)).'
                )
            elif result['deleted_files']:
                result['warnings'].append(
                    f'Processed "{fname}" to GOD/Content and removed {len(result["deleted_files"])} extra file(s): '
                    + ', '.join(result['deleted_files'][:5])
                )

            return result
        finally:
            shutil.rmtree(temp_stage, ignore_errors=True)

    # ---- CASE 2: ORIGINAL XBOX (Extracted XISO -> default.xbe folder) ----
    if console_key == 'xbox_og':
        os.makedirs(xbox_og_dir, exist_ok=True)
        temp_stage = tempfile.mkdtemp(prefix='c360_xog_')
        try:
            candidates = [downloaded_path]
            if is_archive:
                if progress_cb:
                    progress_cb('Extracting archive', 0, 100, fname)
                candidates = _extract_archive_recursive(
                    downloaded_path, temp_stage,
                    should_unpack_inner_fn=lambda p, _d: p.lower().endswith(ARCHIVE_EXTENSIONS),
                    progress_cb=lambda d, t, n: progress_cb('Extracting archive', d, t, n) if progress_cb else None,
                    cancel_event=cancel_event,
                    max_depth=3,
                )

            valid_found = False
            xbe_direct = [c for c in candidates if os.path.basename(c).lower() == 'default.xbe']
            if xbe_direct:
                src_xbe = xbe_direct[0]
                with open(src_xbe, 'rb') as f:
                    xbe_meta = parse_xbe_bytes(f.read(131072)) or {}
                tid = xbe_meta.get('title_id', '00000000')
                title = xbe_meta.get('title') or Path(fname).stem
                dest_folder = os.path.join(xbox_og_dir, sanitize_folder_name(f'{title} [{tid}]'))
                if is_archive:
                    src_folder = os.path.dirname(src_xbe)
                    shutil.copytree(
                        src_folder,
                        dest_folder,
                        ignore=_copy_ignore_system_update if strip_system_update else None,
                        dirs_exist_ok=True
                    )
                else:
                    os.makedirs(dest_folder, exist_ok=True)
                    shutil.move(downloaded_path, os.path.join(dest_folder, 'default.xbe'))
                    result['warnings'].append(
                        f'Moved standalone "{fname}" into {dest_folder} (companion game data may be needed separately).'
                    )
                result['kept_paths'].append(dest_folder)
                result['action'] = 'extracted_xog'
                valid_found = True
            else:
                for c in candidates:
                    if cancel_event and cancel_event.is_set():
                        raise InterruptedError('Cancelled by user')
                    if c.lower().endswith(('.iso', '.xiso')):
                        try:
                            with XISOReader(c) as rdr:
                                info = rdr.inspect()
                                if info['iso_type'] == 'xbox_og':
                                    tid = format_title_id(info['title_id'])
                                    dest_folder = os.path.join(
                                        xbox_og_dir,
                                        sanitize_folder_name(f"{info['title']} [{tid}]")
                                    )
                                    rdr.extract_all(
                                        dest_folder, strip_system_update=strip_system_update,
                                        progress_cb=lambda d, t, n: progress_cb('Extracting Xbox OG ISO', d, t, n) if progress_cb else None,
                                        cancel_event=cancel_event
                                    )
                                    result['kept_paths'].append(dest_folder)
                                    result['action'] = 'extracted_xog'
                                    valid_found = True
                                elif info['iso_type'] == 'xbox360':
                                    os.makedirs(god_dest_dir, exist_ok=True)
                                    god_res = convert_iso_to_god(
                                        c, god_dest_dir,
                                        title_override=Path(c).stem,
                                        progress_cb=lambda d, t, n: progress_cb('Converting ISO -> GOD', d, t, n) if progress_cb else None,
                                        cancel_event=cancel_event
                                    )
                                    result['kept_paths'].append(god_res['header_path'])
                                    result['converted_god'].append(f"{god_res['title']} [{god_res['title_id']}]")
                                    result['action'] = 'converted_god'
                                    result['warnings'].append(
                                        f'"{os.path.basename(c)}" is an Xbox 360 ISO — converted to GOD in {god_dest_dir}.'
                                    )
                                    valid_found = True
                                else:
                                    result['deleted_files'].append(os.path.basename(c))
                        except InterruptedError:
                            raise
                        except Exception:
                            result['deleted_files'].append(os.path.basename(c))
                    else:
                        result['deleted_files'].append(os.path.basename(c))

            kept_abs = {os.path.abspath(p) for p in result['kept_paths']}
            if (valid_found or delete_on_invalid) and os.path.isfile(downloaded_path) and os.path.abspath(downloaded_path) not in kept_abs:
                try:
                    os.remove(downloaded_path)
                except OSError:
                    pass

            if not valid_found:
                result['action'] = 'deleted_invalid'
                result['warnings'].append(
                    f'"{fname}" did not contain a valid Original Xbox ISO or default.xbe folder — deleted.'
                )
            return result
        finally:
            shutil.rmtree(temp_stage, ignore_errors=True)

    # ---- CASE 3: EMULATOR / SALVIA ROM FOLDERS (GUIDE-EXACT + RECURSIVE FOLDER/ZIP CHECKER) ----
    if console_key in console_config and console_key not in ('xbox360', 'xbox_og'):
        os.makedirs(dest_dir, exist_ok=True)
        cfg = console_config[console_key]
        readable_exts = [e.lower() for e in cfg.get('readable_extensions', cfg.get('extensions', []))]
        native_archives = {e for e in readable_exts if e in ('.zip', '.7z')}
        playable_exts = [e for e in readable_exts if e not in ('.zip', '.7z')]
        keep_zip_as_rom = bool(cfg.get('keep_zip_as_rom', False))
        keep_multi_file_archive = bool(cfg.get('keep_multi_file_archive', False))

        def _matches_playable(path_or_name):
            bn = os.path.basename(path_or_name).lower()
            return any(bn.endswith(ext) for ext in playable_exts)

        def _move_out(src_f, dst_f):
            return safe_move_file(
                src_f, dst_f,
                progress_cb=lambda d, t, n: progress_cb('Transferring to drive', d, t, n) if progress_cb else None,
                cancel_event=cancel_event,
            )

        # 3A: Arcade / FBNeo / MAME / zip-based ROMset cores
        if keep_zip_as_rom:
            if lower.endswith('.zip') and '.zip' in native_archives:
                try:
                    with zipfile.ZipFile(downloaded_path, 'r') as zf:
                        names = [
                            n for n in zf.namelist()
                            if not n.endswith('/')
                            and not _is_ignorable_dotfile(os.path.basename(n))
                            and '__macosx' not in n.lower().split('/')
                        ]
                    if not names:
                        _remove_invalid_source()
                        result['deleted_files'].append(fname)
                        result['action'] = 'deleted_invalid'
                        result['warnings'].append(f'"{fname}" is an empty archive and was deleted.')
                        return result
                    # Reject zips that clearly contain only media/docs or wrong-console ROMs (not arcade/computer ROMsets)
                    wrong_member_exts = (
                        '.mp3', '.flac', '.ogg', '.wav', '.mp4', '.mkv', '.avi', '.mov',
                        '.pdf', '.epub', '.cbz', '.cbr', '.txt', '.nfo', '.md', '.html', '.htm',
                        '.jpg', '.jpeg', '.png', '.gif', '.bmp', '.webp', '.xml', '.json', '.url',
                        '.z64', '.n64', '.v64', '.gba', '.gb', '.gbc', '.dmg', '.sfc', '.smc', '.nes', '.fds',
                        '.nds', '.3ds', '.cia', '.nsp', '.xci', '.rvz', '.wbfs', '.gcz',
                        '.pbp', '.xbe', '.xex', '.wad', '.pak', '.adf', '.d64', '.a26', '.a52',
                        '.sms', '.gg', '.32x', '.ws', '.wsc', '.vb', '.vboy', '.lnx',
                    )
                    if console_key != 'fbneo_megadrive':
                        wrong_member_exts = wrong_member_exts + ('.md', '.smd', '.gen', '.pce', '.sgx')
                    if all(os.path.basename(n).lower().endswith(wrong_member_exts) for n in names):
                        _remove_invalid_source()
                        result['deleted_files'].append(fname)
                        result['action'] = 'deleted_invalid'
                        result['warnings'].append(
                            f'"{fname}" contained wrong file types for {cfg["name"]} '
                            f'({", ".join(os.path.basename(n) for n in names[:3])}) — deleted.'
                        )
                        return result
                    nested_zips = [n for n in names if n.lower().endswith('.zip')]
                    # Unwrap pack-of-zips (including zips inside folders!)
                    if nested_zips and len(nested_zips) == len(names):
                        temp_stage = tempfile.mkdtemp(prefix='c360_arc_')
                        try:
                            extracted = extract_input_archive(downloaded_path, temp_stage, cancel_event=cancel_event)
                            for f in extracted:
                                if f.lower().endswith('.zip'):
                                    target_f = os.path.join(dest_dir, sanitize_folder_name(os.path.basename(f)))
                                    _move_out(f, target_f)
                                    result['kept_paths'].append(target_f)
                            kept_abs_n = {os.path.abspath(p) for p in result['kept_paths']}
                            if os.path.isfile(downloaded_path) and os.path.abspath(downloaded_path) not in kept_abs_n:
                                try:
                                    os.remove(downloaded_path)
                                except OSError:
                                    pass
                            result['action'] = 'extracted'
                            return result
                        finally:
                            shutil.rmtree(temp_stage, ignore_errors=True)
                    dest_zip = os.path.join(dest_dir, sanitize_folder_name(fname))
                    _move_out(downloaded_path, dest_zip)
                    result['kept_paths'].append(dest_zip)
                    return result
                except zipfile.BadZipFile:
                    _remove_invalid_source()
                    result['deleted_files'].append(fname)
                    result['action'] = 'deleted_invalid'
                    result['warnings'].append(f'"{fname}" is a corrupted zip archive and was deleted.')
                    return result

            if lower.endswith('.7z') and '.7z' in native_archives:
                dest_7z = os.path.join(dest_dir, sanitize_folder_name(fname))
                _move_out(downloaded_path, dest_7z)
                result['kept_paths'].append(dest_7z)
                return result

            if is_archive:
                temp_stage = tempfile.mkdtemp(prefix='c360_arc_')
                try:
                    if progress_cb:
                        progress_cb('Extracting ROM archive', 0, 100, fname)
                    # Unpack outer archive and any non-native inner archives (keep inner .zip ROMsets intact)
                    extracted = _extract_archive_recursive(
                        downloaded_path, temp_stage,
                        should_unpack_inner_fn=lambda p, _d: (
                            p.lower().endswith(ARCHIVE_EXTENSIONS)
                            and not (p.lower().endswith('.zip') and '.zip' in native_archives)
                            and not (p.lower().endswith('.7z') and '.7z' in native_archives)
                        ),
                        progress_cb=lambda d, t, n: progress_cb('Extracting ROM', d, t, n) if progress_cb else None,
                        cancel_event=cancel_event,
                        max_depth=3,
                    )
                    allowed_extracted = list(native_archives) + playable_exts
                    valid_files = [
                        f for f in extracted
                        if any(os.path.basename(f).lower().endswith(ext) for ext in allowed_extracted)
                    ]
                    if valid_files:
                        for vf in valid_files:
                            target_f = os.path.join(dest_dir, sanitize_folder_name(os.path.basename(vf)))
                            _move_out(vf, target_f)
                            if target_f.lower().endswith('.cue'):
                                _fix_cue_paths(target_f)
                            result['kept_paths'].append(target_f)
                        kept_abs_v = {os.path.abspath(p) for p in result['kept_paths']}
                        if os.path.isfile(downloaded_path) and os.path.abspath(downloaded_path) not in kept_abs_v:
                            try:
                                os.remove(downloaded_path)
                            except OSError:
                                pass
                        result['action'] = 'extracted'
                        return result
                    if extracted and '.zip' in native_archives:
                        local_repack = os.path.join(temp_stage, sanitize_folder_name(Path(fname).stem) + '.zip')
                        with zipfile.ZipFile(local_repack, 'w', compression=zipfile.ZIP_DEFLATED) as zout:
                            for ef in extracted:
                                zout.write(ef, os.path.relpath(ef, temp_stage))
                        dest_zip = os.path.join(dest_dir, sanitize_folder_name(Path(fname).stem) + '.zip')
                        _move_out(local_repack, dest_zip)
                        if os.path.abspath(downloaded_path) != os.path.abspath(dest_zip) and os.path.isfile(downloaded_path):
                            try:
                                os.remove(downloaded_path)
                            except OSError:
                                pass
                        result['kept_paths'].append(dest_zip)
                        result['action'] = 'extracted'
                        return result
                    _remove_invalid_source()
                    result['deleted_files'].append(fname)
                    result['action'] = 'deleted_invalid'
                    result['warnings'].append(
                        f'"{fname}" contained no readable {cfg["name"]} files '
                        f'(expected {", ".join(readable_exts)}) — deleted.'
                    )
                    return result
                finally:
                    shutil.rmtree(temp_stage, ignore_errors=True)

            if playable_exts and _matches_playable(fname):
                dest_f = os.path.join(dest_dir, sanitize_folder_name(fname))
                _move_out(downloaded_path, dest_f)
                if dest_f.lower().endswith('.cue'):
                    _fix_cue_paths(dest_f)
                result['kept_paths'].append(dest_f)
                return result

            _remove_invalid_source()
            result['deleted_files'].append(fname)
            result['action'] = 'deleted_invalid'
            result['warnings'].append(
                f'"{fname}" is not a readable {cfg["name"]} file '
                f'(expected {", ".join(readable_exts)}) — deleted.'
            )
            return result

        # 3B: Cores with explicit ROM extensions (validate .zip contents even when .zip is natively readable)
        if lower.endswith('.zip') and '.zip' in native_archives and os.path.getsize(downloaded_path) < FAT32_MAX_FILE_SIZE:
            try:
                with zipfile.ZipFile(downloaded_path, 'r') as zf:
                    members = [
                        n for n in zf.namelist()
                        if not n.endswith('/')
                        and not _is_ignorable_dotfile(os.path.basename(n))
                        and '__macosx' not in n.lower().split('/')
                    ]
                if not members:
                    _remove_invalid_source()
                    result['deleted_files'].append(fname)
                    result['action'] = 'deleted_invalid'
                    result['warnings'].append(f'"{fname}" is an empty zip archive and was deleted.')
                    return result

                has_cue = any(m.lower().endswith('.cue') for m in members)
                has_nested_archive = any(m.lower().endswith(ARCHIVE_EXTENSIONS) for m in members)
                matched_members = [m for m in members if _matches_playable(m)]
                # Keep native .zip intact ONLY if it contains no nested archives/cue sheets AND has clean playable file(s)
                if matched_members and not has_cue and not has_nested_archive:
                    if (len(members) == 1 and len(matched_members) == 1) or keep_multi_file_archive:
                        dest_zip = os.path.join(dest_dir, sanitize_folder_name(fname))
                        _move_out(downloaded_path, dest_zip)
                        result['kept_paths'].append(dest_zip)
                        return result
            except zipfile.BadZipFile:
                _remove_invalid_source()
                result['deleted_files'].append(fname)
                result['action'] = 'deleted_invalid'
                result['warnings'].append(f'"{fname}" is a corrupted zip archive and was deleted.')
                return result

        if is_archive:
            temp_stage = tempfile.mkdtemp(prefix='c360_emu_')
            try:
                if progress_cb:
                    progress_cb('Extracting ROM archive', 0, 100, fname)

                # Recursively walk folders AND unpack nested zips/archives if the console can't read them directly
                def _should_unpack_inner(inner_path, _next_depth):
                    ilow = inner_path.lower()
                    if not ilow.endswith(ARCHIVE_EXTENSIONS):
                        return False
                    # If the console does NOT natively read .zip (e.g. PS1, 3DO, PrBoom, Quake, ScummVM, X68000, NeoCD)
                    # OR the inner file is .7z/.rar/.gz/.tar.gz -> always unpack!
                    if ilow.endswith('.zip') and '.zip' in native_archives and os.path.getsize(inner_path) < FAT32_MAX_FILE_SIZE:
                        # Peek inside inner .zip: keep only if it holds a single clean playable ROM (not another archive/cue)
                        try:
                            with zipfile.ZipFile(inner_path, 'r') as izf:
                                imems = [
                                    n for n in izf.namelist()
                                    if not n.endswith('/')
                                    and not _is_ignorable_dotfile(os.path.basename(n))
                                    and '__macosx' not in n.lower().split('/')
                                ]
                            if len(imems) == 1 and _matches_playable(imems[0]) and not imems[0].lower().endswith('.cue'):
                                return False
                        except Exception:
                            return True
                    return True

                extracted = _extract_archive_recursive(
                    downloaded_path, temp_stage,
                    should_unpack_inner_fn=_should_unpack_inner,
                    progress_cb=lambda d, t, n: progress_cb('Extracting ROM', d, t, n) if progress_cb else None,
                    cancel_event=cancel_event,
                    max_depth=3,
                )

                valid_files = [
                    f for f in extracted
                    if _matches_playable(f)
                    or (f.lower().endswith('.zip') and '.zip' in native_archives and os.path.getsize(f) < FAT32_MAX_FILE_SIZE)
                ]
                invalid_files = [f for f in extracted if f not in valid_files]

                # Keep native .7z intact for cores that natively read .7z (e.g. Amiga) when valid files exist inside
                if (
                    lower.endswith('.7z')
                    and '.7z' in native_archives
                    and os.path.getsize(downloaded_path) < FAT32_MAX_FILE_SIZE
                    and valid_files
                    and not any(f.lower().endswith('.cue') for f in valid_files)
                    and ((not invalid_files and len(valid_files) == 1) or keep_multi_file_archive)
                ):
                    dest_7z = os.path.join(dest_dir, sanitize_folder_name(fname))
                    _move_out(downloaded_path, dest_7z)
                    result['kept_paths'].append(dest_7z)
                    return result

                if valid_files:
                    # Always place extracted Salvia ROMs FLAT directly inside dest_dir (never create extra game subfolders)
                    placed = _flatten_files_to_dir(
                        valid_files,
                        dest_dir,
                        source_root=temp_stage,
                        archive_stem=Path(fname).stem,
                        move_fn=_move_out,
                    )
                    result['kept_paths'].extend(placed)
                    kept_abs_f = {os.path.abspath(p) for p in result['kept_paths']}
                    if os.path.isfile(downloaded_path) and os.path.abspath(downloaded_path) not in kept_abs_f:
                        try:
                            os.remove(downloaded_path)
                        except OSError:
                            pass

                    result['action'] = 'extracted'
                    if invalid_files:
                        result['deleted_files'] = [os.path.basename(x) for x in invalid_files]
                        result['warnings'].append(
                            f'Extracted {len(valid_files)} valid {cfg["name"]} file(s) from "{fname}" '
                            f'and removed {len(invalid_files)} incompatible file(s): '
                            + ', '.join(result['deleted_files'][:5])
                        )
                else:
                    _remove_invalid_source()
                    result['deleted_files'] = [os.path.basename(x) for x in invalid_files] or [fname]
                    result['action'] = 'deleted_invalid'
                    result['warnings'].append(
                        f'"{fname}" contained no readable {cfg["name"]} ROMs '
                        f'(expected {", ".join(readable_exts[:8])}) — deleted.'
                    )
                return result
            finally:
                shutil.rmtree(temp_stage, ignore_errors=True)
        else:
            if not _matches_playable(fname):
                _remove_invalid_source()
                result['deleted_files'].append(fname)
                result['action'] = 'deleted_invalid'
                result['warnings'].append(
                    f'"{fname}" is not a readable {cfg["name"]} ROM '
                    f'(expected {", ".join(readable_exts[:8])}) — deleted.'
                )
                return result

            dest_file = os.path.join(dest_dir, sanitize_folder_name(fname))
            _move_out(downloaded_path, dest_file)
            if dest_file.lower().endswith('.cue'):
                _fix_cue_paths(dest_file)
            result['kept_paths'].append(dest_file)
            return result

    result['kept_paths'].append(downloaded_path)
    return result


# ============ Console Folder Audit & Cleanup (Duplicates, Wrong Files & Stray Subfolders) ============

_DISC_TAG_RE = re.compile(r'\b(?:disc|disk|cd|side)\s*([0-9]+|[a-d])\b', re.IGNORECASE)


def _extract_disc_tag(name):
    """Extract disc/side identifier (e.g. 'disc1', 'disc2') so multi-disc sets are never treated as duplicates."""
    m = _DISC_TAG_RE.search(str(name or ''))
    return f'disc{m.group(1).lower()}' if m else ''


def _score_rom_keeper(filename, ext_lower, size_bytes=0):
    """Rank duplicate candidates for the same game title so cleanup keeps the best playable copy."""
    low = filename.lower()
    score = 0.0
    # Format quality: CHD > uncompressed playable ROM / CUE / ISO > ZIP > 7Z
    if ext_lower == '.chd':
        score += 30
    elif ext_lower in ('.cue', '.iso', '.pbp', '.z64', '.n64', '.sfc', '.smc', '.gba', '.gb', '.gbc', '.nes', '.md', '.gen', '.32x', '.sms', '.gg', '.pce', '.ws', '.wsc'):
        score += 22
    elif ext_lower == '.zip':
        score += 14
    elif ext_lower == '.7z':
        score += 10
    else:
        score += 16

    # Region preference
    if '(usa)' in low or '(u)' in low:
        score += 20
    elif '(usa,' in low or ', usa)' in low:
        score += 18
    elif '(world)' in low or '(w)' in low:
        score += 16
    elif '(europe)' in low or '(e)' in low:
        score += 12
    elif '(en' in low:
        score += 10
    elif '(japan)' in low or '(j)' in low:
        score += 4

    # Prefer verified dumps and newer revisions; penalize betas/demos/bad dumps/hacks
    if '[!]' in low:
        score += 6
    rev_m = re.search(r'\(rev\s*(\d+|[a-z])\)|\(v(\d+(?:\.\d+)?)\)', low)
    if rev_m:
        score += 3
    for bad in ('(beta', '(proto', '(demo', '(sample', '(kiosk', '(pirate', '(unl)', '[b', '[h', '[o', '[t', '[f'):
        if bad in low:
            score -= 25

    # Small tiebreaker for non-empty size
    if size_bytes > 0:
        score += min(2.0, size_bytes / (1024 * 1024 * 500))
    return score


def _validate_file_for_salvia_console(filepath, console_key, console_config):
    """Check whether a single file is valid for `console_key`.
    Returns `(is_valid: bool, reason: str, detected_other_console: str_or_None)`.
    """
    cfg = console_config[console_key]
    fname = os.path.basename(filepath)
    low = fname.lower()
    readable_exts = [e.lower() for e in cfg.get('readable_extensions', cfg.get('extensions', []))]
    native_archives = {e for e in readable_exts if e in ('.zip', '.7z')}
    playable_exts = [e for e in readable_exts if e not in ('.zip', '.7z')]
    keep_zip_as_rom = bool(cfg.get('keep_zip_as_rom', False))

    if low.endswith('.part') or _is_ignorable_dotfile(fname):
        return False, 'Temporary or hidden junk file', None

    # Extension check against the emulator guide
    ext_ok = any(low.endswith(ext) for ext in readable_exts)
    if not ext_ok:
        magic = detect_console_binary_magic(filepath)
        other = magic if (magic and magic != console_key) else None
        if low.endswith(ARCHIVE_EXTENSIONS):
            return False, f'{cfg["name"]} does not read {os.path.splitext(fname)[1]} directly (needs extraction or wrong console)', other
        return False, f'Unsupported extension for {cfg["name"]} (expected {", ".join(readable_exts[:6])})', other

    # Validate contents of .zip archives when core supports .zip
    if low.endswith('.zip') and '.zip' in native_archives:
        try:
            with zipfile.ZipFile(filepath, 'r') as zf:
                members = [
                    n for n in zf.namelist()
                    if not n.endswith('/')
                    and not _is_ignorable_dotfile(os.path.basename(n))
                    and '__macosx' not in n.lower().split('/')
                ]
            if not members:
                return False, 'Empty .zip archive', None
            if not keep_zip_as_rom:
                if not any(any(os.path.basename(m).lower().endswith(pe) for pe in playable_exts) for m in members):
                    # Try to identify what console the inner files actually belong to
                    other = None
                    for m in members[:5]:
                        for ck, ccfg in console_config.items():
                            if ck == console_key:
                                continue
                            non_arch = [e.lower() for e in ccfg.get('readable_extensions', []) if e.lower() not in ('.zip', '.7z')]
                            if any(os.path.basename(m).lower().endswith(e) for e in non_arch):
                                other = ck
                                break
                        if other:
                            break
                    return False, f'Zip contains no readable {cfg["name"]} ROMs', other
        except zipfile.BadZipFile:
            return False, 'Corrupted .zip archive', None
        return True, 'ok', None

    # Check binary header mismatch (e.g., Genesis .bin or Xbox ISO sitting in psx/)
    magic = detect_console_binary_magic(filepath)
    if magic and magic != console_key:
        # Allow gb/gbc overlap inside 'gb', and megadrive inside 'fbneo_megadrive'
        compatible_pairs = {('fbneo_megadrive', 'megadrive'), ('ngp', 'ngp_beetle'), ('msx', 'msx2')}
        if (console_key, magic) not in compatible_pairs and (magic, console_key) not in compatible_pairs:
            return False, f'Binary header matches {console_config.get(magic, {}).get("name", magic)}, not {cfg["name"]}', magic

    return True, 'ok', None


def audit_salvia_console_folder(folder_path, console_key, console_config, protected_child_names=None):
    """Audit a single Salvia console folder for duplicates, wrong/unreadable files, and stray subfolders."""
    skip_dirs = {n.lower() for n in (protected_child_names or ())}
    report = {
        'console': console_key,
        'console_name': console_config[console_key]['name'],
        'folder': folder_path,
        'exists': os.path.isdir(folder_path),
        'valid_games_count': 0,
        'duplicates': [],
        'wrong_files': [],
        'stray_subfolders': [],
        'reclaimable_bytes': 0,
    }
    if not os.path.isdir(folder_path):
        return report

    entries = sorted(os.listdir(folder_path))
    file_entries = []
    cue_claimed_lower = set()
    cue_companions = {}  # cue_abs -> [companion_abs, ...]

    # First pass: inspect subfolders and collect top-level files
    for entry in entries:
        full = os.path.abspath(os.path.join(folder_path, entry))
        if os.path.isdir(full):
            if entry.startswith('.') or entry.lower() in skip_dirs:
                continue
            sub_files = [
                os.path.join(r, fn)
                for r, _, fns in os.walk(full) for fn in fns
                if not _is_ignorable_dotfile(fn)
            ]
            sub_bytes = sum(os.path.getsize(sf) for sf in sub_files if os.path.isfile(sf))
            report['stray_subfolders'].append({
                'name': entry,
                'path': full,
                'file_count': len(sub_files),
                'size': sub_bytes,
                'sample_files': [os.path.basename(sf) for sf in sub_files[:8]],
            })
        elif os.path.isfile(full):
            file_entries.append((entry, full))

    # Map .cue sheets to their companion tracks in the same flat folder so tracks aren't flagged as duplicates
    by_lower_name = {entry.lower(): full for entry, full in file_entries}
    for entry, full in file_entries:
        if entry.lower().endswith('.cue'):
            refs = _parse_cue_referenced_files(full)
            companions = []
            missing_refs = []
            for ref in refs:
                comp_path = by_lower_name.get(ref.lower()) or by_lower_name.get(sanitize_folder_name(ref).lower())
                if comp_path:
                    companions.append(comp_path)
                    cue_claimed_lower.add(os.path.basename(comp_path).lower())
                else:
                    missing_refs.append(ref)
            cue_companions[full] = (companions, missing_refs)

    # Validate each top-level file
    playable_units = []  # [{'key': (norm, disc), 'primary': full, 'paths': [full, ...], 'name': entry, 'ext': ext, 'size': sz, 'score': sc}]
    for entry, full in file_entries:
        if entry.lower() in cue_claimed_lower:
            # Companion track belonging to a .cue sheet — validate it's not wrong console, skip duplicate grouping
            continue
        sz = os.path.getsize(full)
        is_ok, reason, other_con = _validate_file_for_salvia_console(full, console_key, console_config)
        if is_ok and entry.lower().endswith('.cue'):
            comps, missing = cue_companions.get(full, ([], []))
            if missing and not comps:
                is_ok = False
                reason = f'Broken .cue sheet (missing referenced track: {missing[0]})'
        if not is_ok:
            report['wrong_files'].append({
                'name': entry,
                'path': full,
                'size': sz,
                'reason': reason,
                'detected_console': other_con,
            })
            report['reclaimable_bytes'] += sz
            continue

        unit_paths = [full]
        unit_size = sz
        if entry.lower().endswith('.cue'):
            comps, _ = cue_companions.get(full, ([], []))
            for cp in comps:
                unit_paths.append(cp)
                if os.path.isfile(cp):
                    unit_size += os.path.getsize(cp)

        ext_low = os.path.splitext(entry)[1].lower()
        norm_title = _normalize_title_key(entry)
        disc_tag = _extract_disc_tag(entry)
        playable_units.append({
            'group_key': (norm_title, disc_tag) if norm_title else (entry.lower(), ''),
            'name': entry,
            'primary': full,
            'paths': unit_paths,
            'ext': ext_low,
            'size': unit_size,
            'score': _score_rom_keeper(entry, ext_low, unit_size),
        })

    # Group playable units by canonical (title, disc_tag) to detect duplicates
    by_game = {}
    for u in playable_units:
        by_game.setdefault(u['group_key'], []).append(u)

    report['valid_games_count'] = len(by_game)
    for _, group in by_game.items():
        if len(group) <= 1:
            continue
        ranked = sorted(group, key=lambda x: (-x['score'], x['name'].lower()))
        keeper = ranked[0]
        for dup in ranked[1:]:
            report['duplicates'].append({
                'name': dup['name'],
                'path': dup['primary'],
                'paths': dup['paths'],
                'size': dup['size'],
                'keeper': keeper['name'],
            })
            report['reclaimable_bytes'] += dup['size']

    return report


# ============ Local Input Inspector ============

def inspect_local_input(input_path):
    """Inspect a local file or folder (ISO, GOD folder, XBE folder, STFS, archive, or multi-bundle)."""
    if not os.path.exists(input_path):
        raise FileNotFoundError(f'Path does not exist: {input_path}')

    if os.path.isdir(input_path):
        xbox_og_folders = []
        god_folders = []
        god_header_set = set()
        god_data_dirs = []

        for root_d, dirs, files in os.walk(input_path):
            dirs[:] = [d for d in dirs if d.lower() not in ('$systemupdate', '__macosx') and not d.startswith('.')]
            lowers = {f.lower(): os.path.join(root_d, f) for f in files if not _is_ignorable_dotfile(f)}
            if 'default.xbe' in lowers:
                with open(lowers['default.xbe'], 'rb') as f:
                    xbe = parse_xbe_bytes(f.read(131072)) or {}
                xbox_og_folders.append({
                    'input_type': 'xbox_og_folder',
                    'path': input_path,
                    'xbe_root': root_d,
                    'title': xbe.get('title') or os.path.basename(root_d.rstrip('/\\')) or os.path.basename(input_path.rstrip('/\\')),
                    'title_id': xbe.get('title_id', '00000000'),
                })
                dirs[:] = []
                continue

            for fn in sorted(files):
                if _is_ignorable_dotfile(fn):
                    continue
                full = os.path.join(root_d, fn)
                if os.path.isdir(full + '.data'):
                    stfs = parse_stfs_header(full)
                    if stfs:
                        god_header_set.add(os.path.abspath(full))
                        god_data_dirs.append(os.path.abspath(full + '.data'))
                        god_folders.append({
                            'input_type': 'god_folder',
                            'path': input_path,
                            'header_path': full,
                            'data_dir': full + '.data',
                            'title': stfs['title_name'],
                            'title_id': stfs['title_id'],
                            'media_id': stfs['media_id'],
                            'content_type_folder': stfs['content_type_folder'],
                        })

        stfs_items = []
        for root_d, dirs, files in os.walk(input_path):
            dirs[:] = [d for d in dirs if d.lower() not in ('$systemupdate', '__macosx') and not d.startswith('.')]
            root_abs = os.path.abspath(root_d)
            if any(is_within_dir(root_abs, gd, allow_equal=True) for gd in god_data_dirs):
                continue
            for fn in sorted(files):
                if _is_ignorable_dotfile(fn):
                    continue
                full = os.path.join(root_d, fn)
                if os.path.abspath(full) in god_header_set:
                    continue
                stfs = parse_stfs_header(full)
                if stfs:
                    stfs['path'] = full
                    stfs.pop('thumbnail_bytes', None)
                    stfs_items.append(stfs)

        if len(xbox_og_folders) == 1 and not god_folders and not stfs_items:
            return xbox_og_folders[0]
        if len(god_folders) == 1 and not xbox_og_folders and not stfs_items:
            return god_folders[0]
        if stfs_items and not xbox_og_folders and not god_folders:
            return {
                'input_type': 'stfs_batch',
                'path': input_path,
                'title': stfs_items[0]['title_name'],
                'title_id': stfs_items[0]['title_id'],
                'items': stfs_items,
            }

        sub_inputs = []
        for xog in xbox_og_folders:
            sub_inputs.append(xog['xbe_root'])
        for gf in god_folders:
            sub_inputs.append(gf['header_path'])
        for si in stfs_items:
            sub_inputs.append(si['path'])

        if sub_inputs:
            primary = (god_folders or xbox_og_folders or stfs_items)[0]
            return {
                'input_type': 'multi_bundle',
                'path': input_path,
                'title': primary.get('title') or primary.get('title_name') or os.path.basename(input_path.rstrip('/\\')),
                'title_id': primary.get('title_id', '00000000'),
                'sub_inputs': sub_inputs,
                'count': len(sub_inputs),
            }

        return {'input_type': 'unknown_folder', 'path': input_path, 'title': os.path.basename(input_path)}

    lower = input_path.lower()
    if lower.endswith(ARCHIVE_EXTENSIONS):
        return {
            'input_type': 'archive',
            'path': input_path,
            'title': Path(input_path).stem,
            'size': os.path.getsize(input_path),
        }

    if lower.endswith(('.iso', '.xiso')):
        with XISOReader(input_path) as reader:
            info = reader.inspect()
        info['input_type'] = info['iso_type']
        info['path'] = input_path
        info['size'] = os.path.getsize(input_path)
        return info

    stfs = parse_stfs_header(input_path)
    if stfs:
        stfs.pop('thumbnail_bytes', None)
        if os.path.isdir(input_path + '.data'):
            data_dir = input_path + '.data'
            total_sz = os.path.getsize(input_path)
            for r, _, fns in os.walk(data_dir):
                total_sz += sum(os.path.getsize(os.path.join(r, fn)) for fn in fns)
            return {
                'input_type': 'god_folder',
                'path': input_path,
                'header_path': input_path,
                'data_dir': data_dir,
                'title': stfs['title_name'],
                'title_id': stfs['title_id'],
                'media_id': stfs['media_id'],
                'content_type_folder': stfs['content_type_folder'],
                'size': total_sz,
            }
        stfs['input_type'] = f"stfs_{stfs['kind']}"
        stfs['path'] = input_path
        stfs['title'] = stfs['display_name']
        return stfs

    return {
        'input_type': 'unknown_file',
        'path': input_path,
        'title': os.path.basename(input_path),
        'size': os.path.getsize(input_path),
    }


# ============ Storage Backends (Local / USB / HDD & Aurora FTP) ============

def _clear_windows_file_attrs(path):
    """Strip Hidden / System / Read-Only attributes on Windows before overwriting a file.
    macOS automatically sets the FAT32 HIDDEN attribute on dotfiles like `.txbm`, which causes
    Windows `open(path, 'w')` (`CREATE_ALWAYS`) to fail with `[Errno 13] Permission denied`."""
    if os.name != 'nt' or not path or not os.path.exists(path):
        return
    try:
        import ctypes
        FILE_ATTRIBUTE_NORMAL = 0x80
        ctypes.windll.kernel32.SetFileAttributesW(str(path), FILE_ATTRIBUTE_NORMAL)
    except Exception:
        pass
    try:
        os.chmod(path, stat.S_IWRITE | stat.S_IREAD)
    except OSError:
        pass


def _write_drive_text_file(path, text):
    """Safely write a UTF-8 text file onto a local/removable drive, handling Windows
    Hidden/Read-Only FAT32 dotfiles (such as `.txbm` created on macOS)."""
    parent = os.path.dirname(os.path.abspath(path))
    if parent and not os.path.isdir(parent):
        os.makedirs(parent, exist_ok=True)
    if os.path.exists(path):
        _clear_windows_file_attrs(path)
    try:
        with open(path, 'w', encoding='utf-8') as f:
            f.write(text)
        return
    except PermissionError:
        pass

    # Fallback 1: Windows allows OPEN_EXISTING ('r+') on hidden files even if CREATE_ALWAYS ('w') was blocked
    if os.path.isfile(path):
        try:
            with open(path, 'r+', encoding='utf-8') as f:
                f.seek(0)
                f.write(text)
                f.truncate()
            return
        except PermissionError:
            pass

    # Fallback 2: Atomic temp file + remove/replace
    fd, tmp_path = tempfile.mkstemp(prefix='.tmp_c360_', dir=parent)
    try:
        with os.fdopen(fd, 'w', encoding='utf-8') as f:
            f.write(text)
        if os.path.exists(path):
            _clear_windows_file_attrs(path)
            try:
                os.remove(path)
            except OSError:
                pass
        os.replace(tmp_path, path)
    except Exception:
        if os.path.exists(tmp_path):
            try:
                os.remove(tmp_path)
            except OSError:
                pass
        raise


_XBOX_SCAN_CACHE = {}
_XBOX_SCAN_CACHE_LOCK = threading.Lock()


def _scandir_tree_size(root_dir, skip_dotfiles=False, max_depth=3, max_entries=256):
    """Fast bounded recursive directory size + file count using os.scandir() (never stalls on huge folders)."""
    total_size = 0
    file_count = 0
    seen_entries = 0
    stack = [(root_dir, 0)]
    while stack and seen_entries < max_entries:
        cur, depth = stack.pop()
        try:
            with os.scandir(cur) as it:
                for ent in it:
                    seen_entries += 1
                    if seen_entries > max_entries:
                        break
                    name = ent.name
                    if skip_dotfiles and (name.endswith('.part') or _is_ignorable_dotfile(name)):
                        continue
                    try:
                        if ent.is_file(follow_symlinks=False):
                            total_size += ent.stat(follow_symlinks=False).st_size
                            file_count += 1
                        elif ent.is_dir(follow_symlinks=False) and depth < max_depth:
                            stack.append((ent.path, depth + 1))
                    except OSError:
                        continue
        except OSError:
            continue
    return total_size, file_count


def list_cached_asset_filenames(cache_dir):
    """Single os.scandir() pass returning a lowercase set of valid cached asset filenames (>200 bytes)."""
    names = set()
    if not cache_dir or not os.path.isdir(cache_dir):
        return names
    try:
        with os.scandir(cache_dir) as it:
            for ent in it:
                try:
                    if ent.is_file(follow_symlinks=False):
                        sz = ent.stat(follow_symlinks=False).st_size
                        if sz > 100:
                            names.add((ent.name.lower(), sz))
                except OSError:
                    continue
    except OSError:
        pass
    return names


def has_cached_asset_in_index(console_key, asset_key, asset_type, asset_index):
    """O(1) memory check against list_cached_asset_filenames() output (zero disk syscalls)."""
    if not asset_index:
        return False
    safe_key = re.sub(r'[^0-9A-Za-z_-]', '_', str(asset_key))[:64].lower()
    ck = str(console_key or '').lower()
    if asset_type == 'icon':
        fn = f'{format_title_id(asset_key).lower()}_icon.png'
        return fn in asset_index
    base = f'{ck}_{safe_key}_{asset_type.lower()}'
    return (f'{base}.png' in asset_index) or (f'{base}.jpg' in asset_index) or (f'{base}.jpeg' in asset_index)


class LocalTarget:
    """Local folder or plugged-in USB/HDD target with .txbm config persistence."""

    def __init__(self, root_path, txbm_config=None, prefer_disk_txbm=False):
        self.root_path = os.path.abspath(root_path)
        self.txbm_path = os.path.join(self.root_path, '.txbm')
        self.config = dict(DEFAULT_TXBM_CONFIG)
        if prefer_disk_txbm:
            if txbm_config:
                self.config.update({k: v for k, v in txbm_config.items() if v is not None})
            self._load_txbm()
        else:
            self._load_txbm()
            if txbm_config:
                self.config.update({k: v for k, v in txbm_config.items() if v is not None})

    def _load_txbm(self):
        if os.path.isfile(self.txbm_path):
            try:
                with open(self.txbm_path, 'r', encoding='utf-8') as f:
                    loaded = json.load(f)
                    if isinstance(loaded, dict):
                        self.config.update(_migrate_txbm_config(loaded))
            except Exception as e:
                logger.warning(f"Could not read .txbm at {self.txbm_path}: {e}")

    def save_txbm(self):
        if not os.path.isdir(self.root_path):
            os.makedirs(self.root_path, exist_ok=True)
        _write_drive_text_file(self.txbm_path, json.dumps(self.config, indent=2))

    def init_structure(self, salvia_console_folders=None, include_aurora=False):
        dash_base = self.config.get('dashboard_path', 'Apps/360Central')
        assets_cache = self.config.get('assets_cache_path', f'{dash_base}/cache/assets')
        salvia_base = self.config.get('salvia_path', 'Apps/Salvia')
        roms_root = self.config.get('roms_path', 'Apps/Salvia/roms')
        base_dirs = [
            self.config.get('apps_path', 'Apps'),
            dash_base,
            assets_cache,
            salvia_base,
            roms_root,
            self.config.get('badupdate_path', 'BadUpdatePayload'),
            self.config.get('emulators_path', 'Emulators'),
            self.config.get('xbox_og_path', 'Games Xbox'),
            self.config.get('xbox360_games_path', 'Games Xbox360'),
            self.config.get('homebrew_path', 'Homebrew'),
            self.config.get('downloads_path', 'Downloads'),
            self.config.get('content_path', 'Content/0000000000000000'),
            f"{salvia_base}/system",
            f"{salvia_base}/saves",
            f"{salvia_base}/states",
            f"{salvia_base}/cheats",
            f"{salvia_base}/plugins",
        ]
        if include_aurora:
            base_dirs.append(self.config.get('aurora_path', 'Apps/Aurora'))
        for rel in base_dirs:
            os.makedirs(self.resolve(rel), exist_ok=True)
        if salvia_console_folders:
            for folder in salvia_console_folders:
                os.makedirs(self.resolve(roms_root, folder), exist_ok=True)
        if platform.system() == 'Darwin':
            try:
                no_idx = os.path.join(self.root_path, '.metadata_never_index')
                if not os.path.exists(no_idx):
                    with open(no_idx, 'wb'):
                        pass
            except OSError:
                pass
        self.save_txbm()

    def resolve(self, *rel_parts):
        cleaned = []
        for p in rel_parts:
            for seg in str(p).replace('\\', '/').strip('/').split('/'):
                if not seg or seg in ('.', '..'):
                    continue
                if ':' in seg:
                    seg = seg.replace(':', '_')
                cleaned.append(seg)
        candidate = os.path.abspath(os.path.join(self.root_path, *cleaned)) if cleaned else self.root_path
        if not is_within_dir(candidate, self.root_path, allow_equal=True):
            raise ValueError(f'Path escapes target root: {candidate}')
        return candidate

    def free_space_bytes(self):
        try:
            usage = shutil.disk_usage(self.root_path)
            return {'total': usage.total, 'used': usage.used, 'free': usage.free}
        except OSError:
            return {'total': 0, 'used': 0, 'free': 0}

    def check_og_compat_status(self):
        compat_candidates = [self.resolve('Compatibility'), self.resolve('HddX', 'Compatibility')]
        found_compat = next(
            (c for c in compat_candidates if os.path.isdir(c) and any(fn.lower().endswith('.xex') for fn in os.listdir(c))),
            None
        )
        fixer_dir = self.resolve(self.config['homebrew_path'], 'HddCompatPartitionFixer')
        has_fixer = os.path.isdir(fixer_dir) and any(fn.lower().endswith('.xex') for fn in os.listdir(fixer_dir))
        fs_type = detect_volume_filesystem(self.root_path)
        return {
            'target_type': 'local',
            'filesystem': fs_type,
            'hddx_detected': False,
            'compat_files_present': bool(found_compat),
            'compat_path': found_compat or '',
            'fixer_staged': has_fixer,
            'needs_hddx_partition': not bool(found_compat),
            'note': (
                'Original Xbox games require the 256MB HddX partition + hacked Compatibility files on the console\'s internal HDD. '
                'Connect via Aurora FTP to check/populate /HddX/Compatibility directly, or stage the files & HddCompatPartitionFixer here.'
            )
        }

    def copy_file(self, src_path, rel_dest, progress_cb=None, cancel_event=None):
        dest_path = self.resolve(rel_dest)
        os.makedirs(os.path.dirname(dest_path), exist_ok=True)
        total = os.path.getsize(src_path) or 1
        copied = 0
        part_path = dest_path + '.part'
        with open(src_path, 'rb') as src, open(part_path, 'wb') as dst:
            while True:
                if cancel_event and cancel_event.is_set():
                    dst.close()
                    if os.path.exists(part_path):
                        os.remove(part_path)
                    raise InterruptedError('Cancelled by user')
                chunk = src.read(262144)
                if not chunk:
                    break
                dst.write(chunk)
                copied += len(chunk)
                if progress_cb:
                    progress_cb(copied, total, os.path.basename(dest_path))
        os.replace(part_path, dest_path)
        return dest_path

    def copy_directory(self, src_dir, rel_dest_dir, progress_cb=None, cancel_event=None, exclude_dirs=None):
        excluded = {d.lower() for d in (exclude_dirs or ())}
        files = []
        for root_d, dirs, fnames in os.walk(src_dir):
            dirs[:] = [d for d in dirs if d.lower() not in excluded and d.lower() != '__macosx']
            for fn in fnames:
                if _is_ignorable_dotfile(fn):
                    continue
                full = os.path.join(root_d, fn)
                rel = os.path.relpath(full, src_dir).replace('\\', '/')
                files.append((full, rel, os.path.getsize(full)))
        total = sum(x[2] for x in files) or 1
        done = 0
        for full, rel, fsize in files:
            def _sub_cb(c, _t, name, base=done):
                if progress_cb:
                    progress_cb(base + c, total, name)
            self.copy_file(full, f'{rel_dest_dir}/{rel}', progress_cb=_sub_cb, cancel_event=cancel_event)
            done += fsize

    def delete_path(self, rel_path):
        full = os.path.abspath(self.resolve(rel_path))
        base = os.path.abspath(self.root_path)
        if not is_within_dir(full, base, allow_equal=False):
            raise ValueError('Refusing to delete outside target root.')
        if os.path.isdir(full):
            shutil.rmtree(full)
        elif os.path.isfile(full):
            os.remove(full)

        for prune_key in ('content_path', 'xbox360_games_path'):
            prune_rel = self.config.get(prune_key)
            if not prune_rel:
                continue
            prune_root = os.path.abspath(self.resolve(prune_rel))
            if is_within_dir(full, prune_root, allow_equal=False):
                parent = os.path.dirname(full)
                for _ in range(2):
                    if not is_within_dir(parent, prune_root, allow_equal=False):
                        break
                    if not prune_empty_dir_ignoring_macos_junk(parent):
                        break
                    parent = os.path.dirname(parent)

    def scan_xbox_library(self, icon_cache_dir=None):
        """Scan Xbox 360 GOD/XBLA/DLC/TU and Original Xbox games on this target."""
        games = {}

        def ensure_game(tid, title='', platform_key='xbox360', is_base=False, has_real_title=False):
            tid = format_title_id(tid)
            cname = 'Xbox Original' if platform_key == 'xbox_og' else ('XBLA' if platform_key == 'xbla' else 'Xbox 360')
            ckey = 'xbox_og' if platform_key == 'xbox_og' else 'xbox360'
            if tid not in games:
                games[tid] = {
                    'id': f'xbox_{tid}',
                    'title_id': tid,
                    'title': title or f'Title {tid}',
                    'platform': platform_key,
                    'console_key': ckey,
                    'console_name': cname,
                    'formats': [],
                    'has_base_game': False,
                    'has_stfs_icon': False,
                    'discs': [],
                    'dlcs': [],
                    'tus': [],
                    'xblas': [],
                    'other_items': [],
                    'total_size': 0,
                    'paths': [],
                    '_has_base_meta': is_base,
                    '_has_real_title': has_real_title,
                }
            else:
                g = games[tid]
                if is_base and not g['_has_base_meta']:
                    g['platform'] = platform_key
                    g['console_key'] = ckey
                    g['console_name'] = cname
                    g['_has_base_meta'] = True
                if title and ((is_base and has_real_title) or (not g['_has_real_title'] and (has_real_title or g['title'].startswith('Title ')))):
                    g['title'] = title
                    if has_real_title:
                        g['_has_real_title'] = True
            return games[tid]

        content_roots_to_scan = []
        for root_key in ('xbox360_games_path', 'content_path'):
            rel_val = self.config.get(root_key)
            if rel_val is None or rel_val == '__none__':
                continue
            cand_root = self.resolve(rel_val)
            if os.path.isdir(cand_root) and cand_root not in content_roots_to_scan:
                content_roots_to_scan.append(cand_root)
                nested_0 = os.path.join(cand_root, '0000000000000000')
                if os.path.basename(cand_root) != '0000000000000000' and os.path.isdir(nested_0) and nested_0 not in content_roots_to_scan:
                    content_roots_to_scan.append(nested_0)

        for croot in content_roots_to_scan:
            try:
                tid_iter = list(os.scandir(croot))
            except OSError:
                continue
            for tid_de in tid_iter:
                tid_entry = tid_de.name
                try:
                    if not tid_de.is_dir(follow_symlinks=False) or not re.fullmatch(r'[0-9A-Fa-f]{8}', tid_entry):
                        continue
                except OSError:
                    continue
                tid = tid_entry.upper()
                tid_path = tid_de.path
                try:
                    type_iter = list(os.scandir(tid_path))
                except OSError:
                    continue
                for type_de in type_iter:
                    try:
                        if not type_de.is_dir(follow_symlinks=False):
                            continue
                    except OSError:
                        continue
                    type_folder = type_de.name
                    type_path = type_de.path
                    tf_upper = type_folder.upper()
                    _, _, type_label = CONTENT_TYPE_BY_FOLDER.get(tf_upper, ('other', tf_upper, tf_upper))

                    try:
                        item_iter = list(os.scandir(type_path))
                    except OSError:
                        continue
                    # Fast set of subdir names so we know if `<item>.data` exists without extra os.path.isdir()
                    subdir_map = {}
                    for cand_de in item_iter:
                        try:
                            if cand_de.is_dir(follow_symlinks=False):
                                subdir_map[cand_de.name.lower()] = cand_de
                        except OSError:
                            continue

                    for item_de in item_iter:
                        item_name = item_de.name
                        if item_name.startswith('.') or item_name.endswith('.data') or item_name.endswith('.part'):
                            continue
                        try:
                            if not item_de.is_file(follow_symlinks=False):
                                continue
                            st = item_de.stat(follow_symlinks=False)
                        except OSError:
                            continue
                        item_path = item_de.path
                        data_de = subdir_map.get((item_name + '.data').lower())
                        data_dir = data_de.path if data_de else (item_path + '.data')
                        has_data_dir = data_de is not None
                        data_mtime_ns = 0
                        if has_data_dir:
                            try:
                                data_mtime_ns = data_de.stat(follow_symlinks=False).st_mtime_ns
                            except OSError:
                                data_mtime_ns = 0

                        icon_path = os.path.join(icon_cache_dir, f'{tid}_icon.png') if icon_cache_dir else ''
                        icon_already_cached = bool(icon_path and os.path.isfile(icon_path))

                        cache_key = ('stfs', item_path)
                        cache_sig = (st.st_mtime_ns, st.st_size, data_mtime_ns)
                        cached_entry = None
                        with _XBOX_SCAN_CACHE_LOCK:
                            hit = _XBOX_SCAN_CACHE.get(cache_key)
                            if hit and hit[0] == cache_sig:
                                cached_entry = hit[1]

                        if cached_entry is not None:
                            stfs = cached_entry['stfs']
                            item_size = cached_entry['item_size']
                            has_thumb = cached_entry['has_thumb'] or icon_already_cached
                        else:
                            need_thumb = bool(icon_cache_dir) and not icon_already_cached
                            stfs_raw = parse_stfs_header(item_path, include_thumbnail=need_thumb)
                            item_size = st.st_size
                            if has_data_dir:
                                d_sz, _ = _scandir_tree_size(data_dir)
                                item_size += d_sz
                            has_thumb = icon_already_cached
                            if icon_cache_dir and stfs_raw and stfs_raw.get('thumbnail_bytes'):
                                os.makedirs(icon_cache_dir, exist_ok=True)
                                if not icon_already_cached:
                                    try:
                                        with open(icon_path, 'wb') as icf:
                                            icf.write(stfs_raw['thumbnail_bytes'])
                                    except OSError:
                                        pass
                                has_thumb = True
                            # Strip thumbnail_bytes before caching in RAM
                            stfs = {k: v for k, v in stfs_raw.items() if k != 'thumbnail_bytes'} if stfs_raw else None
                            with _XBOX_SCAN_CACHE_LOCK:
                                if len(_XBOX_SCAN_CACHE) > 20000:
                                    _XBOX_SCAN_CACHE.clear()
                                _XBOX_SCAN_CACHE[cache_key] = (cache_sig, {
                                    'stfs': stfs,
                                    'item_size': item_size,
                                    'has_thumb': has_thumb,
                                })

                        rel_item = os.path.relpath(item_path, self.root_path).replace('\\', '/')
                        title_name = stfs['title_name'] if stfs else tid
                        has_real_title = bool(stfs and (stfs.get('has_title_name') or stfs.get('display_name')))
                        display_name = stfs['display_name'] if stfs else item_name
                        plat = 'xbox_og' if tf_upper == '00005000' else ('xbla' if tf_upper == '000D0000' else 'xbox360')
                        is_base_item = tf_upper in ('00007000', '00004000', '00005000', '000D0000')

                        rec = ensure_game(tid, title_name, plat, is_base=is_base_item, has_real_title=has_real_title)
                        rec['total_size'] += item_size
                        if rel_item not in rec['paths']:
                            rec['paths'].append(rel_item)
                        if has_thumb:
                            rec['has_stfs_icon'] = True

                        component = {
                            'name': display_name,
                            'filename': item_name,
                            'rel_path': rel_item,
                            'full_path': item_path,
                            'data_rel_path': (rel_item + '.data') if has_data_dir else '',
                            'data_full_path': data_dir if has_data_dir else '',
                            'size': item_size,
                            'type_folder': tf_upper,
                            'type_label': type_label,
                            'disc_number': stfs['disc_number'] if stfs else 1,
                            'disc_count': stfs['disc_count'] if stfs else 1,
                            'media_id': stfs['media_id'] if stfs else '',
                        }

                        if tf_upper in ('00007000', '00004000', '00005000'):
                            rec['has_base_game'] = True
                            if 'GOD' not in rec['formats']:
                                rec['formats'].append('GOD')
                            rec['discs'].append(component)
                        elif tf_upper == '000D0000':
                            rec['has_base_game'] = True
                            if 'XBLA' not in rec['formats']:
                                rec['formats'].append('XBLA')
                            rec['xblas'].append(component)
                        elif tf_upper == '00000002':
                            rec['dlcs'].append(component)
                        elif tf_upper == '000B0000':
                            rec['tus'].append(component)
                        else:
                            rec['other_items'].append(component)

        xog_root = self.resolve(self.config['xbox_og_path'])
        if os.path.isdir(xog_root):
            try:
                xog_entries = list(os.scandir(xog_root))
            except OSError:
                xog_entries = []
            for ent_de in xog_entries:
                try:
                    if not ent_de.is_dir(follow_symlinks=False):
                        continue
                except OSError:
                    continue
                entry = ent_de.name
                folder = ent_de.path
                xbe_path = None
                game_folder = folder
                try:
                    with os.scandir(folder) as fit:
                        sub_dirs = []
                        for fde in fit:
                            if fde.name.lower() == 'default.xbe' and fde.is_file(follow_symlinks=False):
                                xbe_path = fde.path
                                break
                            if fde.is_dir(follow_symlinks=False):
                                sub_dirs.append(fde.path)
                        if not xbe_path:
                            for sub_p in sub_dirs:
                                try:
                                    with os.scandir(sub_p) as sit:
                                        for sde in sit:
                                            if sde.name.lower() == 'default.xbe' and sde.is_file(follow_symlinks=False):
                                                xbe_path = sde.path
                                                game_folder = sub_p
                                                break
                                except OSError:
                                    continue
                                if xbe_path:
                                    break
                except OSError:
                    continue
                if not xbe_path:
                    continue

                try:
                    xbe_st = os.stat(xbe_path)
                    fld_st = os.stat(game_folder)
                    xog_sig = (xbe_st.st_mtime_ns, xbe_st.st_size, fld_st.st_mtime_ns)
                except OSError:
                    xog_sig = None

                xog_key = ('xog', xbe_path)
                cached_xog = None
                if xog_sig is not None:
                    with _XBOX_SCAN_CACHE_LOCK:
                        hit = _XBOX_SCAN_CACHE.get(xog_key)
                        if hit and hit[0] == xog_sig:
                            cached_xog = hit[1]

                if cached_xog is not None:
                    xbe = cached_xog['xbe']
                    folder_size = cached_xog['folder_size']
                else:
                    try:
                        with open(xbe_path, 'rb') as f:
                            xbe = parse_xbe_bytes(f.read(131072)) or {}
                    except OSError:
                        xbe = {}
                    folder_size, _ = _scandir_tree_size(game_folder)
                    if xog_sig is not None:
                        with _XBOX_SCAN_CACHE_LOCK:
                            if len(_XBOX_SCAN_CACHE) > 20000:
                                _XBOX_SCAN_CACHE.clear()
                            _XBOX_SCAN_CACHE[xog_key] = (xog_sig, {'xbe': xbe, 'folder_size': folder_size})

                tid = xbe.get('title_id', '00000000')
                if tid == '00000000':
                    tid = hashlib.md5(entry.encode('utf-8')).hexdigest()[:8].upper()
                rel_folder = os.path.relpath(game_folder, self.root_path).replace('\\', '/')
                xbe_title = xbe.get('title') or entry
                rec = ensure_game(tid, xbe_title, 'xbox_og', is_base=True, has_real_title=bool(xbe.get('title')))
                rec['has_base_game'] = True
                if 'Xbox OG' not in rec['formats']:
                    rec['formats'].append('Xbox OG')
                rec['total_size'] += folder_size
                rec['paths'].append(rel_folder)
                rec['discs'].append({
                    'name': xbe_title,
                    'filename': 'default.xbe',
                    'rel_path': rel_folder,
                    'full_path': game_folder,
                    'data_rel_path': '',
                    'data_full_path': '',
                    'size': folder_size,
                    'type_folder': 'XBE',
                    'type_label': 'Xbox Original',
                    'disc_number': 1,
                    'disc_count': 1,
                    'media_id': '',
                })

        result = list(games.values())
        for g in result:
            g.pop('_has_base_meta', None)
            g.pop('_has_real_title', None)
            g['dlc_only_warning'] = (not g['has_base_game']) and bool(g['dlcs'] or g['tus'])
        result.sort(key=lambda x: x['title'].lower())
        return result


class FTPTarget:
    """Xbox 360 Aurora / Freestyle / XeXMenu FTP storage target."""

    def __init__(self, host, port=21, username='xboxftp', password='xboxftp', device='Hdd1', passive=True, txbm_config=None):
        self.host = host
        self.port = int(port or 21)
        self.username = username or 'xboxftp'
        self.password = password or 'xboxftp'
        self.device = (device or 'Hdd1').strip('/')
        self.passive = bool(passive)
        self.config = dict(DEFAULT_TXBM_CONFIG)
        if txbm_config:
            self.config.update({k: v for k, v in txbm_config.items() if v is not None})

    def _connect(self):
        ftp = ftplib.FTP()
        ftp.connect(self.host, self.port, timeout=15)
        ftp.login(self.username, self.password)
        ftp.set_pasv(self.passive)
        return ftp

    def _remote_path(self, *rel_parts, device_override=None):
        dev = (device_override if device_override is not None else self.device).strip('/')
        parts = [dev] if dev else []
        for p in rel_parts:
            for seg in str(p).replace('\\', '/').strip('/').split('/'):
                if seg and seg not in ('.', '..'):
                    parts.append(seg)
        return '/' + '/'.join(parts)

    def _ensure_remote_dir(self, ftp, remote_dir):
        parts = [p for p in remote_dir.strip('/').split('/') if p]
        curr = ''
        for p in parts:
            curr += '/' + p
            try:
                ftp.mkd(curr)
            except ftplib.error_perm:
                pass

    def _list_names(self, ftp, remote_dir):
        try:
            ftp.cwd(remote_dir)
            raw = ftp.nlst()
        except Exception:
            return []
        names = []
        for entry in raw:
            base = entry.rstrip('/').split('/')[-1]
            if base and base not in ('.', '..'):
                names.append(base)
        return names

    def test_connection(self):
        ftp = self._connect()
        try:
            welcome = ftp.getwelcome()
            devices = self._list_names(ftp, '/')
            self._load_txbm(ftp)
            return {'connected': True, 'welcome': welcome, 'devices': devices, 'txbm_config': self.config}
        finally:
            try:
                ftp.quit()
            except Exception:
                ftp.close()

    def check_og_compat_status(self):
        ftp = self._connect()
        try:
            devices = self._list_names(ftp, '/')
            hddx_name = next((d for d in devices if d.lower() == 'hddx'), None)
            compat_files = self._list_names(ftp, f'/{hddx_name}/Compatibility') if hddx_name else []
            has_xex = any(f.lower().endswith('.xex') for f in compat_files)

            if not hddx_name:
                note = (
                    'HddX partition was NOT detected on this Xbox 360 internal HDD. '
                    'Stage & run HddCompatPartitionFixer once on the console, reboot, then install hacked Compatibility files.'
                )
            elif not has_xex:
                note = 'HddX partition exists, but /HddX/Compatibility is empty. Install your Compatibility .zip below.'
            else:
                note = f'Ready! Found {len(compat_files)} compatibility file(s) in /{hddx_name}/Compatibility.'

            return {
                'target_type': 'ftp',
                'devices': devices,
                'hddx_detected': bool(hddx_name),
                'hddx_device': hddx_name or 'HddX',
                'compat_files_present': has_xex,
                'compat_files_count': len(compat_files),
                'needs_hddx_partition': not bool(hddx_name),
                'note': note,
            }
        finally:
            try:
                ftp.quit()
            except Exception:
                ftp.close()

    def _load_txbm(self, ftp):
        buf = io.BytesIO()
        try:
            ftp.retrbinary(f'RETR {self._remote_path(".txbm")}', buf.write)
            loaded = json.loads(buf.getvalue().decode('utf-8'))
            if isinstance(loaded, dict):
                self.config.update(_migrate_txbm_config(loaded))
        except Exception:
            pass

    def save_txbm(self):
        ftp = self._connect()
        try:
            self._ensure_remote_dir(ftp, self._remote_path())
            payload = io.BytesIO(json.dumps(self.config, indent=2).encode('utf-8'))
            ftp.storbinary(f'STOR {self._remote_path(".txbm")}', payload)
        finally:
            try:
                ftp.quit()
            except Exception:
                ftp.close()

    def list_names(self, rel_dir=''):
        ftp = self._connect()
        try:
            return self._list_names(ftp, self._remote_path(rel_dir))
        finally:
            try:
                ftp.quit()
            except Exception:
                ftp.close()

    def list_dir(self, rel_dir=''):
        """Return structured entries [{'name', 'is_dir', 'size'}] for a remote FTP folder."""
        ftp = self._connect()
        remote = self._remote_path(rel_dir)
        entries = []
        try:
            lines = []
            try:
                ftp.retrlines(f'LIST {remote}', lines.append)
            except Exception:
                lines = []
            for line in lines:
                parts = line.split(None, 8)
                if len(parts) >= 9:
                    name = parts[8].strip()
                    if not name or name in ('.', '..'):
                        continue
                    is_dir = parts[0].startswith('d')
                    try:
                        size = int(parts[4]) if not is_dir else 0
                    except ValueError:
                        size = 0
                    entries.append({'name': name, 'is_dir': is_dir, 'size': size})
            if not entries:
                for nm in self._list_names(ftp, remote):
                    if nm and nm not in ('.', '..'):
                        sz = 0
                        try:
                            sz = int(ftp.size(f'{remote.rstrip("/")}/{nm}') or 0)
                        except Exception:
                            sz = 1
                        entries.append({'name': nm, 'is_dir': False, 'size': sz})
            return entries
        finally:
            try:
                ftp.quit()
            except Exception:
                ftp.close()

    def read_text_file(self, rel_path):
        ftp = self._connect()
        buf = io.BytesIO()
        try:
            ftp.retrbinary(f'RETR {self._remote_path(rel_path)}', buf.write)
            return buf.getvalue().decode('utf-8', errors='replace')
        except Exception:
            return None
        finally:
            try:
                ftp.quit()
            except Exception:
                ftp.close()

    def write_text_file(self, rel_path, content):
        ftp = self._connect()
        try:
            remote_full = self._remote_path(rel_path)
            remote_dir = os.path.dirname(remote_full).replace('\\', '/')
            if remote_dir and remote_dir != '/':
                self._ensure_remote_dir(ftp, remote_dir)
            payload = io.BytesIO(content.encode('utf-8'))
            ftp.storbinary(f'STOR {remote_full}', payload)
        finally:
            try:
                ftp.quit()
            except Exception:
                ftp.close()

    def copy_file(self, src_path, rel_dest, progress_cb=None, cancel_event=None, device_override=None):
        remote_full = self._remote_path(rel_dest, device_override=device_override)
        remote_dir = os.path.dirname(remote_full).replace('\\', '/')
        total = os.path.getsize(src_path) or 1
        sent = [0]
        aborted = False

        ftp = self._connect()
        try:
            self._ensure_remote_dir(ftp, remote_dir)

            def _cb(chunk):
                if cancel_event and cancel_event.is_set():
                    raise InterruptedError('Cancelled by user')
                sent[0] += len(chunk)
                if progress_cb:
                    progress_cb(sent[0], total, os.path.basename(remote_full))

            with open(src_path, 'rb') as f:
                ftp.storbinary(f'STOR {remote_full}', f, blocksize=65536, callback=_cb)
            return remote_full
        except InterruptedError:
            aborted = True
            raise
        finally:
            if aborted:
                ftp.close()
            else:
                try:
                    ftp.quit()
                except Exception:
                    ftp.close()

    def copy_directory(self, src_dir, rel_dest_dir, progress_cb=None, cancel_event=None, device_override=None, exclude_dirs=None):
        excluded = {d.lower() for d in (exclude_dirs or ())}
        files = []
        for root_d, dirs, fnames in os.walk(src_dir):
            dirs[:] = [d for d in dirs if d.lower() not in excluded and d.lower() != '__macosx']
            for fn in fnames:
                if _is_ignorable_dotfile(fn):
                    continue
                full = os.path.join(root_d, fn)
                rel = os.path.relpath(full, src_dir).replace('\\', '/')
                files.append((full, rel, os.path.getsize(full)))

        total = sum(x[2] for x in files) or 1
        done = 0
        aborted = False
        ftp = self._connect()
        try:
            for full, rel, fsize in files:
                if cancel_event and cancel_event.is_set():
                    raise InterruptedError('Cancelled by user')
                remote_full = self._remote_path(rel_dest_dir, rel, device_override=device_override)
                remote_dir = os.path.dirname(remote_full).replace('\\', '/')
                self._ensure_remote_dir(ftp, remote_dir)
                sent = [0]

                def _cb(chunk, base=done, name=os.path.basename(remote_full)):
                    if cancel_event and cancel_event.is_set():
                        raise InterruptedError('Cancelled by user')
                    sent[0] += len(chunk)
                    if progress_cb:
                        progress_cb(base + sent[0], total, name)

                with open(full, 'rb') as f:
                    ftp.storbinary(f'STOR {remote_full}', f, blocksize=65536, callback=_cb)
                done += fsize
        except InterruptedError:
            aborted = True
            raise
        finally:
            if aborted:
                ftp.close()
            else:
                try:
                    ftp.quit()
                except Exception:
                    ftp.close()

    def _delete_recursive(self, ftp, remote_path):
        try:
            ftp.delete(remote_path)
            return
        except ftplib.error_perm:
            pass
        for name in self._list_names(ftp, remote_path):
            self._delete_recursive(ftp, f'{remote_path.rstrip("/")}/{name}')
        try:
            ftp.rmd(remote_path)
        except Exception:
            pass

    def delete_path(self, rel_path):
        remote_full = self._remote_path(rel_path)
        prune_bases = [
            self._remote_path(self.config[k]).rstrip('/')
            for k in ('content_path', 'xbox360_games_path')
            if self.config.get(k)
        ]
        ftp = self._connect()
        try:
            self._delete_recursive(ftp, remote_full)
            for prune_base in prune_bases:
                if remote_full.startswith(prune_base + '/'):
                    parent = remote_full.rsplit('/', 1)[0]
                    for _ in range(2):
                        if len(parent) <= len(prune_base) or not parent.startswith(prune_base + '/'):
                            break
                        try:
                            if not self._list_names(ftp, parent):
                                ftp.rmd(parent)
                            else:
                                break
                        except Exception:
                            break
                        parent = parent.rsplit('/', 1)[0]
        finally:
            try:
                ftp.quit()
            except Exception:
                ftp.close()

    def scan_xbox_library(self, icon_cache_dir=None):
        """Scan Xbox 360 GOD/XBLA/DLC/TU and Original Xbox titles over FTP (icon_cache_dir kept for target interface parity)."""
        _ = icon_cache_dir
        games = {}

        def ensure_game(tid, title='', platform_key='xbox360', is_base=False):
            tid = format_title_id(tid)
            cname = 'Xbox Original' if platform_key == 'xbox_og' else ('XBLA' if platform_key == 'xbla' else 'Xbox 360')
            ckey = 'xbox_og' if platform_key == 'xbox_og' else 'xbox360'
            if tid not in games:
                games[tid] = {
                    'id': f'xbox_{tid}',
                    'title_id': tid,
                    'title': title or f'Title {tid}',
                    'platform': platform_key,
                    'console_key': ckey,
                    'console_name': cname,
                    'formats': [],
                    'has_base_game': False,
                    'has_stfs_icon': False,
                    'discs': [],
                    'dlcs': [],
                    'tus': [],
                    'xblas': [],
                    'other_items': [],
                    'total_size': 0,
                    'paths': [],
                    '_has_base_meta': is_base,
                }
            else:
                g = games[tid]
                if is_base and not g['_has_base_meta']:
                    g['platform'] = platform_key
                    g['console_key'] = ckey
                    g['console_name'] = cname
                    g['_has_base_meta'] = True
                if title and not title.startswith('Title ') and g['title'].startswith('Title '):
                    g['title'] = title
            return games[tid]

        ftp = self._connect()
        try:
            self._load_txbm(ftp)

            scan_rel_roots = []
            for root_key in ('xbox360_games_path', 'content_path'):
                rv = (self.config.get(root_key) or '').strip('/')
                if rv and rv not in scan_rel_roots:
                    scan_rel_roots.append(rv)

            for rel_root in scan_rel_roots:
                content_base = self._remote_path(rel_root)
                for tid_entry in self._list_names(ftp, content_base):
                    if not re.fullmatch(r'[0-9A-Fa-f]{8}', tid_entry):
                        continue
                    tid = tid_entry.upper()
                    tid_dir = f'{content_base}/{tid_entry}'
                    for tf in self._list_names(ftp, tid_dir):
                        tf_upper = tf.upper()
                        _, _, type_label = CONTENT_TYPE_BY_FOLDER.get(tf_upper, ('other', tf_upper, tf_upper))
                        type_dir = f'{tid_dir}/{tf}'
                        for fn in self._list_names(ftp, type_dir):
                            if fn.startswith('.') or fn.endswith('.data') or fn.endswith('.part'):
                                continue
                            rel_item = f"{rel_root}/{tid_entry}/{tf}/{fn}"
                            plat = 'xbox_og' if tf_upper == '00005000' else ('xbla' if tf_upper == '000D0000' else 'xbox360')
                            is_base_item = tf_upper in ('00007000', '00004000', '00005000', '000D0000')
                            rec = ensure_game(tid, f'Title {tid}', plat, is_base=is_base_item)
                            if rel_item in rec['paths']:
                                continue
                            rec['paths'].append(rel_item)
                            comp = {
                                'name': fn,
                                'filename': fn,
                                'rel_path': rel_item,
                                'data_rel_path': f'{rel_item}.data' if tf_upper in ('00007000', '00004000', '00005000') else '',
                                'size': 0,
                                'type_folder': tf_upper,
                                'type_label': type_label,
                                'disc_number': 1,
                                'disc_count': 1,
                                'media_id': fn if tf_upper in ('00007000', '00004000', '00005000') else '',
                            }
                            if tf_upper in ('00007000', '00004000', '00005000'):
                                rec['has_base_game'] = True
                                if 'GOD' not in rec['formats']:
                                    rec['formats'].append('GOD')
                                rec['discs'].append(comp)
                            elif tf_upper == '000D0000':
                                rec['has_base_game'] = True
                                if 'XBLA' not in rec['formats']:
                                    rec['formats'].append('XBLA')
                                rec['xblas'].append(comp)
                            elif tf_upper == '00000002':
                                rec['dlcs'].append(comp)
                            elif tf_upper == '000B0000':
                                rec['tus'].append(comp)
                            else:
                                rec['other_items'].append(comp)

            xog_base = self._remote_path(self.config['xbox_og_path'])
            for entry in self._list_names(ftp, xog_base):
                tid_match = re.search(r'\[([0-9A-Fa-f]{8})\]', entry)
                tid = tid_match.group(1).upper() if tid_match else hashlib.md5(entry.encode()).hexdigest()[:8].upper()
                rel_folder = f"{self.config['xbox_og_path'].strip('/')}/{entry}"
                rec = ensure_game(tid, entry, 'xbox_og', is_base=True)
                rec['has_base_game'] = True
                if 'Xbox OG' not in rec['formats']:
                    rec['formats'].append('Xbox OG')
                rec['paths'].append(rel_folder)
                rec['discs'].append({
                    'name': entry,
                    'filename': 'default.xbe',
                    'rel_path': rel_folder,
                    'data_rel_path': '',
                    'size': 0,
                    'type_folder': 'XBE',
                    'type_label': 'Xbox Original',
                    'disc_number': 1,
                    'disc_count': 1,
                    'media_id': '',
                })
        finally:
            try:
                ftp.quit()
            except Exception:
                ftp.close()

        result = list(games.values())
        for g in result:
            g.pop('_has_base_meta', None)
            g['dlc_only_warning'] = (not g['has_base_game']) and bool(g['dlcs'] or g['tus'])
        result.sort(key=lambda x: x['title'].lower())
        return result

    def scan_salvia_roms(self, console_config):
        """Scan Salvia ROM directories (including nested folders like fbneo/neocd, fbneo/megadrive, mame2003/roms) on the FTP target."""
        salvia_entries = [
            (ckey, cfg['name'], cfg['folder'].replace('\\', '/').strip('/'))
            for ckey, cfg in console_config.items()
            if cfg.get('group') == 'salvia'
        ]
        nested_children = {}
        for _, _, folder in salvia_entries:
            if '/' in folder:
                parent_f, child_f = folder.split('/', 1)
                nested_children.setdefault(parent_f.lower(), set()).add(child_f.split('/', 1)[0].lower())

        roms_rel = self.config.get('roms_path', 'Apps/Salvia/roms').strip('/')
        roms_base = self._remote_path(roms_rel)
        items = []

        ftp = self._connect()
        try:
            for console_key, display_name, folder in salvia_entries:
                sub_remote = f'{roms_base}/{folder}'
                skip_names = nested_children.get(folder.lower(), set())
                for entry in sorted(self._list_names(ftp, sub_remote), key=str.lower):
                    if entry.endswith('.part') or entry.startswith('.') or entry.lower() in skip_names:
                        continue
                    rel_path = f'{roms_rel}/{folder}/{entry}'
                    item_id = 'rom_' + hashlib.md5(f'ftp://{self.host}/{self.device}/{rel_path}'.encode('utf-8')).hexdigest()[:10]
                    ext = os.path.splitext(entry)[1].lstrip('.').upper()
                    items.append({
                        'id': item_id,
                        'title': os.path.splitext(entry)[0] if ext else entry,
                        'title_id': '',
                        'platform': 'salvia',
                        'console_key': console_key,
                        'console_name': display_name,
                        'formats': [ext] if ext else ['ROM'],
                        'has_base_game': True,
                        'has_stfs_icon': False,
                        'dlc_only_warning': False,
                        'total_size': 0,
                        'asset_key': item_id,
                        'source': 'target',
                        'rel_path': rel_path,
                        'discs': [{
                            'name': entry,
                            'filename': entry,
                            'rel_path': rel_path,
                            'data_rel_path': '',
                            'size': 0,
                            'type_label': display_name,
                        }],
                        'dlcs': [], 'tus': [], 'xblas': [], 'other_items': [],
                    })
        finally:
            try:
                ftp.quit()
            except Exception:
                ftp.close()
        return items


# ============ One-Click GOD-Only & Xbox OG Deployment Pipeline ============

def deploy_input_to_target(input_path, target, strip_system_update=True, title_override='', progress_cb=None, cancel_event=None):
    """GOD-only Xbox 360 + Xbox Original + STFS deployment pipeline (Local/USB or Aurora FTP)."""
    def _emit(stage, done, total, detail=''):
        if progress_cb:
            progress_cb(stage, done, total, detail)

    temp_root = tempfile.mkdtemp(prefix='c360_dep_')
    deployed = []

    try:
        info = inspect_local_input(input_path)
        itype = info['input_type']
        content_base = target.config.get('content_path', 'Content/0000000000000000').strip('/')
        x360_games_base = target.config.get('xbox360_games_path', 'Games Xbox360').strip('/')
        xog_base = target.config.get('xbox_og_path', 'Games Xbox').strip('/')

        if itype == 'archive':
            _emit('Extracting archive', 0, 100, os.path.basename(input_path))
            extract_dir = os.path.join(temp_root, 'extracted')
            extracted_files = extract_input_archive(
                input_path, extract_dir,
                progress_cb=lambda d, t, n: _emit('Extracting archive', d, t, n),
                cancel_event=cancel_event
            )
            if not extracted_files:
                raise RuntimeError('Archive contained no files.')

            dir_info = inspect_local_input(extract_dir)
            if dir_info['input_type'] in ('xbox_og_folder', 'god_folder', 'multi_bundle'):
                # Only apply a single-game title override when the archive contains a single title, not a multi-item bundle
                eff_override = '' if dir_info['input_type'] == 'multi_bundle' else (
                    title_override or (Path(input_path).stem if dir_info['input_type'] == 'xbox_og_folder' else '')
                )
                deployed.extend(deploy_input_to_target(
                    extract_dir, target,
                    strip_system_update=strip_system_update,
                    title_override=eff_override,
                    progress_cb=progress_cb, cancel_event=cancel_event
                ))
                return deployed

            isos = [f for f in extracted_files if f.lower().endswith(('.iso', '.xiso'))]
            if isos:
                for iso_f in isos:
                    deployed.extend(deploy_input_to_target(
                        iso_f, target,
                        strip_system_update=strip_system_update,
                        title_override=title_override,
                        progress_cb=progress_cb, cancel_event=cancel_event
                    ))
                return deployed

            stfs_files = [f for f in extracted_files if parse_stfs_header(f)]
            if stfs_files:
                for sf in stfs_files:
                    deployed.extend(deploy_input_to_target(
                        sf, target,
                        strip_system_update=strip_system_update,
                        title_override=title_override,
                        progress_cb=progress_cb, cancel_event=cancel_event
                    ))
                return deployed

            raise RuntimeError('No Xbox 360 ISO, Original Xbox ISO/XBE, GOD folder, or STFS package found in archive.')

        elif itype == 'multi_bundle':
            for sub_p in info.get('sub_inputs', []):
                deployed.extend(deploy_input_to_target(
                    sub_p, target,
                    strip_system_update=strip_system_update,
                    title_override='',
                    progress_cb=progress_cb, cancel_event=cancel_event
                ))

        elif itype == 'xbox360':
            title_name = title_override or info['title']
            tid = format_title_id(info['title_id'])

            if info.get('embedded_content_count', 0) > 0:
                _emit('Extracting embedded DLC', 0, 100, title_name)
                dlc_stage = os.path.join(temp_root, 'embedded_content')
                with XISOReader(input_path) as reader:
                    reader.extract_all(
                        dlc_stage, only_prefix='Content/0000000000000000',
                        progress_cb=lambda d, t, n: _emit('Extracting embedded DLC', d, t, n),
                        cancel_event=cancel_event
                    )
                target.copy_directory(
                    dlc_stage, content_base,
                    progress_cb=lambda d, t, n: _emit('Transferring embedded DLC', d, t, n),
                    cancel_event=cancel_event
                )
                deployed.append({'type': 'embedded_dlc', 'title_id': tid, 'dest': content_base})

            god_stage = os.path.join(temp_root, 'god_out')
            _emit('Converting ISO -> GOD', 0, 100, title_name)
            god_res = convert_iso_to_god(
                input_path, god_stage, title_override=title_name,
                progress_cb=lambda d, t, n: _emit('Converting ISO -> GOD', d, t, n),
                cancel_event=cancel_event
            )
            rel_dest = f"{x360_games_base}/{god_res['title_id']}/00007000"
            target.copy_directory(
                god_res['god_dir'], rel_dest,
                progress_cb=lambda d, t, n: _emit('Transferring GOD', d, t, n),
                cancel_event=cancel_event
            )
            deployed.append({
                'type': 'xbox360_god',
                'title_id': god_res['title_id'],
                'media_id': god_res['media_id'],
                'title': god_res['title'],
                'dest': rel_dest,
                'engine': god_res['engine'],
            })

        elif itype == 'xbox360_dlc_disc':
            dlc_stage = os.path.join(temp_root, 'dlc_disc')
            _emit('Extracting DLC Disc', 0, 100, info['title'])
            with XISOReader(input_path) as reader:
                reader.extract_all(
                    dlc_stage, only_prefix='Content/0000000000000000',
                    progress_cb=lambda d, t, n: _emit('Extracting DLC Disc', d, t, n),
                    cancel_event=cancel_event
                )
            target.copy_directory(
                dlc_stage, content_base,
                progress_cb=lambda d, t, n: _emit('Transferring DLC Disc', d, t, n),
                cancel_event=cancel_event
            )
            deployed.append({'type': 'xbox360_dlc_disc', 'title_id': info['title_id'], 'title': info['title'], 'dest': content_base})

        elif itype == 'xbox_og':
            title_name = title_override or info['title']
            tid = format_title_id(info['title_id'])
            xog_stage = os.path.join(temp_root, 'xog_out')
            _emit('Extracting Xbox OG ISO', 0, 100, title_name)
            with XISOReader(input_path) as reader:
                reader.extract_all(
                    xog_stage, strip_system_update=strip_system_update,
                    progress_cb=lambda d, t, n: _emit('Extracting Xbox OG ISO', d, t, n),
                    cancel_event=cancel_event
                )
            folder_name = sanitize_folder_name(f'{title_name} [{tid}]')
            rel_dest = f'{xog_base}/{folder_name}'
            target.copy_directory(
                xog_stage, rel_dest,
                progress_cb=lambda d, t, n: _emit('Transferring Xbox OG', d, t, n),
                cancel_event=cancel_event
            )
            deployed.append({'type': 'xbox_og', 'title_id': tid, 'title': title_name, 'dest': rel_dest})

        elif itype == 'god_folder':
            tid = format_title_id(info['title_id'])
            tf = info.get('content_type_folder', '00007000')
            base_dest = x360_games_base if tf.upper() == '00007000' else content_base
            rel_dest = f'{base_dest}/{tid}/{tf}'
            header_name = os.path.basename(info['header_path'])
            target.copy_file(
                info['header_path'], f'{rel_dest}/{header_name}',
                progress_cb=lambda d, t, n: _emit('Transferring GOD Header', d, t, n),
                cancel_event=cancel_event
            )
            target.copy_directory(
                info['data_dir'], f'{rel_dest}/{header_name}.data',
                progress_cb=lambda d, t, n: _emit('Transferring GOD Data', d, t, n),
                cancel_event=cancel_event
            )
            deployed.append({'type': 'god_folder', 'title_id': tid, 'title': info['title'], 'dest': rel_dest})

        elif itype == 'xbox_og_folder':
            tid = format_title_id(info['title_id'])
            title_name = title_override or info['title']
            src_root = info.get('xbe_root') or input_path
            folder_name = sanitize_folder_name(f'{title_name} [{tid}]') if tid != '00000000' else sanitize_folder_name(title_name)
            rel_dest = f'{xog_base}/{folder_name}'
            target.copy_directory(
                src_root, rel_dest,
                progress_cb=lambda d, t, n: _emit('Transferring Xbox OG Folder', d, t, n),
                cancel_event=cancel_event,
                exclude_dirs={'$systemupdate'} if strip_system_update else None,
            )
            deployed.append({'type': 'xbox_og', 'title_id': tid, 'title': title_name, 'dest': rel_dest})

        elif itype == 'stfs_batch':
            for stfs_item in info['items']:
                deployed.extend(deploy_input_to_target(
                    stfs_item['path'], target,
                    strip_system_update=strip_system_update,
                    progress_cb=progress_cb, cancel_event=cancel_event
                ))

        elif itype.startswith('stfs_'):
            tid = format_title_id(info['title_id'])
            tf = info['content_type_folder']
            fname = os.path.basename(input_path)
            base_dest = x360_games_base if tf.upper() == '00007000' else content_base
            rel_dest = f'{base_dest}/{tid}/{tf}/{fname}'
            target.copy_file(
                input_path, rel_dest,
                progress_cb=lambda d, t, n: _emit(f"Transferring {info['content_type_label']}", d, t, n),
                cancel_event=cancel_event
            )
            if os.path.isdir(input_path + '.data'):
                target.copy_directory(
                    input_path + '.data', f'{rel_dest}.data',
                    progress_cb=lambda d, t, n: _emit('Transferring GOD Data', d, t, n),
                    cancel_event=cancel_event
                )
            deployed.append({'type': info['kind'], 'title_id': tid, 'title': info['display_name'], 'dest': rel_dest})

        else:
            raise ValueError(f'Unsupported input for GOD/Xbox deployment: {os.path.basename(input_path)}')

        return deployed
    finally:
        shutil.rmtree(temp_root, ignore_errors=True)


# ============ Library Multi-Asset Fetcher (Zero-Lag Background Queue + GitHub Raw CDN) ============

_ASSET_MISS_CACHE = {}
_ASSET_MISS_LOCK = threading.Lock()
_LIBRETRO_INDEX_CACHE = {}  # (system, sub) -> {'fetched_at': float, 'lookup': dict}
_LIBRETRO_INDEX_LOCK = threading.Lock()
_LIBRETRO_FETCH_LOCKS = {}
_LIBRETRO_INDEX_TTL = 7 * 24 * 3600  # 7 days on disk

_HTTP_HEADERS = {
    'User-Agent': 'Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36',
    'Accept': '*/*',
}

_REGION_ABBREV_MAP = {
    'u': 'USA', 'usa': 'USA',
    'e': 'Europe', 'eu': 'Europe', 'eur': 'Europe',
    'j': 'Japan', 'jp': 'Japan', 'jpn': 'Japan',
    'w': 'World', 'ue': 'USA, Europe', 'ju': 'Japan, USA', 'je': 'Japan, Europe',
    'a': 'Australia', 'au': 'Australia', 'f': 'France', 'g': 'Germany',
    's': 'Spain', 'i': 'Italy', 'k': 'Korea', 'c': 'China',
}

_STOP_TOKENS = {'the', 'a', 'an', 'of', 'and', 'version', 'edition', 'disc', 'disk'}
_ROM_EXT_STRIP_RE = re.compile(
    r'\.(?:zip|7z|rar|gz|iso|xiso|chd|bin|cue|img|mdf|pbp|cbn|sfc|smc|fig|nes|fds|unf|unif|'
    r'z64|n64|v64|gba|gb|gbc|dmg|md|mdx|smd|gen|sgd|68k|32x|gg|sms|bms|sg|pce|sgx|ws|wsc|'
    r'vb|vboy|lnx|lyx|a26|a52|atr|xfd|d64|t64|x64|prg|adf|adz|hdf|lha|dosz|wad|pak|svm|scummvm|m3u)$',
    re.IGNORECASE,
)


def _libretro_github_repo(system):
    """Convert Libretro system name ('Nintendo - Game Boy Advance') to GitHub repo name ('Nintendo_-_Game_Boy_Advance')."""
    return system.replace(' ', '_')


def get_cached_asset_path(console_key, asset_key, asset_type, cache_dir):
    """Instant disk-only cache lookup (zero network I/O)."""
    if not cache_dir:
        return None
    safe_key = re.sub(r'[^0-9A-Za-z_-]', '_', str(asset_key))[:64]
    if asset_type == 'icon':
        icon_file = os.path.join(cache_dir, f'{format_title_id(asset_key)}_icon.png')
        return icon_file if (os.path.isfile(icon_file) and os.path.getsize(icon_file) > 100) else None
    for ext in ('png', 'jpg', 'jpeg'):
        cached = os.path.join(cache_dir, f'{console_key}_{safe_key}_{asset_type}.{ext}')
        if os.path.isfile(cached) and os.path.getsize(cached) > 200:
            return cached
    return None


def clear_asset_miss_cache(cache_dir=None, clear_files=False):
    """Clear in-memory miss cache (and optionally cached image files, keeping system indexes)."""
    with _ASSET_MISS_LOCK:
        _ASSET_MISS_CACHE.clear()
    if clear_files and cache_dir and os.path.isdir(cache_dir):
        for fn in os.listdir(cache_dir):
            if fn.startswith('_libretro_idx_'):
                continue
            if fn.endswith(('.png', '.jpg', '.jpeg')) and not fn.endswith('_icon.png'):
                try:
                    os.remove(os.path.join(cache_dir, fn))
                except OSError:
                    pass


def _strip_rom_extension(title):
    name = str(title or '').strip()
    if name.lower().endswith('.iso.gz'):
        name = name[:-7]
    else:
        name = _ROM_EXT_STRIP_RE.sub('', name)
    return name.strip()


def _clean_libretro_name(title):
    name = _strip_rom_extension(title)
    name = re.sub(r'\s*\[[0-9A-Fa-f]{8}\]\s*', '', name).strip()
    return re.sub(r'[&*/:`<>?\\|"]', '_', name).strip()


def _normalize_title_key(title):
    s = _strip_rom_extension(title)
    s = re.sub(r'\[[^\]]*\]', ' ', s)
    s = re.sub(r'\([^)]*\)', ' ', s)
    s = re.sub(r'([A-Za-z0-9\s]+?),\s*(The|A|An)(?=\s*[-:]|\s*$)', r'\2 \1', s, flags=re.IGNORECASE)
    s = s.replace('&', ' and ').replace("'", '').replace('\u2019', '')
    s = re.sub(r'[^0-9A-Za-z]+', ' ', s).lower().strip()
    s = re.sub(r'^(?:the|a|an)\s+', '', s).strip()
    return re.sub(r'\s+', ' ', s)


def _extract_region_hint(title):
    s = str(title or '')
    m = re.search(r'\(([^)]+)\)', s)
    if not m:
        return ''
    raw = m.group(1).strip().lower()
    if raw in _REGION_ABBREV_MAP:
        return _REGION_ABBREV_MAP[raw]
    for tok in ('usa', 'europe', 'world', 'japan', 'australia', 'france', 'germany', 'spain', 'korea'):
        if tok in raw:
            return tok.capitalize()
    return ''


def _score_region_preference(entry_name, preferred_region=''):
    low = entry_name.lower()
    score = 0.0
    if preferred_region and preferred_region.lower() in low:
        score += 0.06
    if '(usa)' in low:
        score += 0.045
    elif '(usa,' in low or ', usa)' in low:
        score += 0.040
    elif '(world)' in low:
        score += 0.035
    elif '(europe)' in low or '(europe,' in low:
        score += 0.025
    elif '(en' in low:
        score += 0.015
    elif '(japan)' in low:
        score += 0.005

    for penalty_tag in ('(beta', '(proto', '(demo', '(sample', '(kiosk', '(pirate', '(unl)', '(virtual console', '(switch online', '(competition'):
        if penalty_tag in low:
            score -= 0.04
    return score


def _build_libretro_lookup(entries):
    by_exact = {}
    by_norm = {}
    norm_items = []
    for raw_name in entries:
        stem = raw_name[:-4] if raw_name.lower().endswith('.png') else raw_name
        by_exact[stem.lower()] = raw_name
        nk = _normalize_title_key(stem)
        if nk:
            by_norm.setdefault(nk, []).append(raw_name)
            norm_items.append((nk, set(nk.split()), raw_name))
    return {'entries': entries, 'by_exact': by_exact, 'by_norm': by_norm, 'norm_items': norm_items}


def _parse_libretro_dir_html(html_text):
    """Extract decoded .png filenames from thumbnails.libretro.com Apache directory listing HTML."""
    entries = []
    seen = set()
    for href in re.findall(r'href=["\']([^"\']+\.png)["\']', html_text, flags=re.IGNORECASE):
        if href.startswith(('http://', 'https://', '/', '?')):
            continue
        cleaned_href = href[2:] if href.startswith('./') else href
        decoded = unquote(html_lib.unescape(cleaned_href)).strip()
        if decoded and '/' not in decoded and decoded not in seen:
            seen.add(decoded)
            entries.append(decoded)
    return entries


def _fetch_libretro_index_github(system, sub):
    """Fallback: fetch file list from GitHub Git Trees API for libretro-thumbnails/<repo>."""
    repo = _libretro_github_repo(system)
    url = f'https://api.github.com/repos/libretro-thumbnails/{quote(repo)}/git/trees/master?recursive=1'
    try:
        r = requests.get(
            url,
            headers={'Accept': 'application/vnd.github+json', 'User-Agent': '360Central/1.0'},
            timeout=15,
        )
        if r.ok:
            prefix = f'{sub}/'
            entries = []
            for item in (r.json().get('tree') or []):
                p = item.get('path', '')
                if p.startswith(prefix) and p.lower().endswith('.png'):
                    fn = p[len(prefix):]
                    if '/' not in fn:
                        entries.append(fn)
            if entries:
                return entries
    except Exception as e:
        logger.debug(f'GitHub tree index fallback failed for {system}/{sub}: {e}')
    return None


def _get_libretro_index(system, sub, cache_dir):
    key = (system, sub)
    now = time.time()
    with _LIBRETRO_INDEX_LOCK:
        mem = _LIBRETRO_INDEX_CACHE.get(key)
        if mem and (now - mem['fetched_at'] < _LIBRETRO_INDEX_TTL):
            return mem['lookup']
        fetch_lock = _LIBRETRO_FETCH_LOCKS.setdefault(key, threading.Lock())

    with fetch_lock:
        with _LIBRETRO_INDEX_LOCK:
            mem = _LIBRETRO_INDEX_CACHE.get(key)
            if mem and (time.time() - mem['fetched_at'] < _LIBRETRO_INDEX_TTL):
                return mem['lookup']

        idx_hash = hashlib.md5(f'{system}/{sub}'.encode('utf-8')).hexdigest()[:12]
        idx_file = os.path.join(cache_dir, f'_libretro_idx_{idx_hash}.json')

        # Disk cache hit
        if os.path.isfile(idx_file):
            try:
                mtime = os.path.getmtime(idx_file)
                if (time.time() - mtime) < _LIBRETRO_INDEX_TTL:
                    with open(idx_file, 'r', encoding='utf-8') as f:
                        cached_entries = json.load(f)
                    if isinstance(cached_entries, list) and cached_entries:
                        lookup = _build_libretro_lookup(cached_entries)
                        with _LIBRETRO_INDEX_LOCK:
                            _LIBRETRO_INDEX_CACHE[key] = {'fetched_at': mtime, 'lookup': lookup}
                        return lookup
            except Exception:
                pass

        entries = None
        # Source A: thumbnails.libretro.com directory index (fast when not rate-limited)
        for scheme in ('https', 'http'):
            url = f'{scheme}://thumbnails.libretro.com/{quote(system)}/{sub}/'
            try:
                r = requests.get(url, headers=_HTTP_HEADERS, timeout=15)
                if r.ok and r.text:
                    parsed = _parse_libretro_dir_html(r.text)
                    if parsed:
                        entries = parsed
                        break
                elif r.status_code == 404:
                    break
            except Exception as e:
                logger.debug(f'Libretro index ({scheme}) failed for {system}/{sub}: {e}')

        # Source B: GitHub Git Trees API fallback (if thumbnails.libretro.com blocked/timed out)
        if not entries:
            entries = _fetch_libretro_index_github(system, sub)

        if entries:
            try:
                os.makedirs(cache_dir, exist_ok=True)
                with open(idx_file, 'w', encoding='utf-8') as f:
                    json.dump(entries, f)
            except OSError:
                pass
            lookup = _build_libretro_lookup(entries)
            with _LIBRETRO_INDEX_LOCK:
                _LIBRETRO_INDEX_CACHE[key] = {'fetched_at': time.time(), 'lookup': lookup}
            return lookup

        # Cache temporary miss for 10 minutes so we don't stall repeated lookups
        empty_lookup = _build_libretro_lookup([])
        with _LIBRETRO_INDEX_LOCK:
            _LIBRETRO_INDEX_CACHE[key] = {'fetched_at': time.time() - _LIBRETRO_INDEX_TTL + 600, 'lookup': empty_lookup}
        return empty_lookup


def _match_libretro_filename(title_name, lookup):
    """Match a ROM title against a Libretro thumbnail directory index."""
    if not lookup or not lookup['entries']:
        return None

    clean = _clean_libretro_name(title_name)
    pref_region = _extract_region_hint(title_name)

    hit = lookup['by_exact'].get(clean.lower())
    if hit:
        return hit

    q_norm = _normalize_title_key(title_name)
    if not q_norm:
        return None

    norm_hits = lookup['by_norm'].get(q_norm)
    if norm_hits:
        return max(norm_hits, key=lambda fn: _score_region_preference(fn, pref_region))

    alt_norms = []
    if 'version' in q_norm.split():
        alt_norms.append(' '.join(t for t in q_norm.split() if t != 'version'))
    else:
        alt_norms.append(f'{q_norm} version')
    for alt_n in alt_norms:
        norm_hits = lookup['by_norm'].get(alt_n)
        if norm_hits:
            return max(norm_hits, key=lambda fn: _score_region_preference(fn, pref_region))

    q_tokens = set(q_norm.split())
    q_core = {t for t in q_tokens if t not in _STOP_TOKENS} or q_tokens
    q_nums = {t for t in q_tokens if any(ch.isdigit() for ch in t)}

    best_score = 0.0
    best_name = None

    for cand_norm, cand_tokens, raw_name in lookup['norm_items']:
        if not cand_tokens:
            continue
        cand_core = {t for t in cand_tokens if t not in _STOP_TOKENS} or cand_tokens
        shared_core = q_core & cand_core
        if not shared_core:
            continue

        cand_nums = {t for t in cand_tokens if any(ch.isdigit() for ch in t)}
        if q_nums and not (q_nums <= cand_nums):
            continue

        recall = len(shared_core) / max(1, len(q_core))
        precision = len(shared_core) / max(1, len(cand_core))
        seq_ratio = difflib.SequenceMatcher(None, q_norm, cand_norm).ratio()

        if recall == 1.0 and len(q_core) >= 2:
            base_score = 0.55 + 0.25 * precision + 0.20 * seq_ratio
        elif recall >= 0.75:
            base_score = 0.45 * recall + 0.25 * precision + 0.30 * seq_ratio
        else:
            base_score = 0.35 * recall + 0.20 * precision + 0.45 * seq_ratio

        extra_nums = cand_nums - q_nums
        if extra_nums:
            base_score -= 0.08 * len(extra_nums)

        total_score = base_score + _score_region_preference(raw_name, pref_region)
        if total_score > best_score:
            best_score = total_score
            best_name = raw_name

    if best_name and best_score >= 0.72:
        return best_name
    return None


def _get_libretro_systems_for_console(console_key, ext_hint=''):
    systems = LIBRETRO_SYSTEM_MAP.get(console_key)
    if not systems:
        return []
    systems = list(systems) if isinstance(systems, (list, tuple)) else [systems]
    ext_low = str(ext_hint or '').strip().lstrip('.').lower()
    if console_key == 'gb' and ext_low in ('gb', 'dmg'):
        systems = ['Nintendo - Game Boy', 'Nintendo - Game Boy Color']
    elif console_key == 'wonderswan' and ext_low == 'ws':
        systems = ['Bandai - WonderSwan', 'Bandai - WonderSwan Color']
    elif console_key in ('ngp', 'ngp_beetle') and ext_low == 'ngp':
        systems = ['SNK - Neo Geo Pocket', 'SNK - Neo Geo Pocket Color']
    elif console_key == 'msx2' and ext_low == 'mx1':
        systems = ['Microsoft - MSX', 'Microsoft - MSX2']
    return systems


def build_console_asset_stem(title):
    """Canonical ASCII stem shared with Xbox 360 C++ BuildAssetKeyFromTitle()."""
    out = []
    for ch in str(title or ''):
        o = ord(ch)
        if (65 <= o <= 90) or (97 <= o <= 122) or (48 <= o <= 57) or ch in ('-', '_'):
            out.append(ch)
        elif ch == ' ':
            out.append('_')
    return ''.join(out)[:64]


def _mirror_console_cover_alias(saved_path, console_key, title_name, asset_type, cache_dir):
    """Also save a title-keyed copy matching Xbox 360 360Central.xex's ResolveCachedCover()
    when the desktop app caches a ROM under a path-hash asset_key (e.g. rom_8f3a2c1b4d).
    """
    if asset_type != 'boxart' or not saved_path or not title_name or not os.path.isfile(saved_path):
        return
    stem = build_console_asset_stem(title_name)
    if not stem:
        return
    ext = os.path.splitext(saved_path)[1].lower() or '.png'
    alias_path = os.path.join(cache_dir, f'{console_key}_{stem}_boxart{ext}')
    if os.path.normcase(os.path.abspath(alias_path)) == os.path.normcase(os.path.abspath(saved_path)):
        return
    try:
        if not os.path.isfile(alias_path) or os.path.getsize(alias_path) != os.path.getsize(saved_path):
            shutil.copy2(saved_path, alias_path)
    except OSError:
        pass


def fetch_library_asset(console_key, asset_key, asset_type, cache_dir, title_name='', primary_source='xboxunity', ext_hint=''):
    """Fetch & cache cover art, title screen, screenshot, or STFS icon (designed to run in background worker)."""
    os.makedirs(cache_dir, exist_ok=True)
    cached = get_cached_asset_path(console_key, asset_key, asset_type, cache_dir)
    if cached or asset_type == 'icon':
        if cached and title_name:
            _mirror_console_cover_alias(cached, console_key, title_name, asset_type, cache_dir)
        return cached

    safe_key = re.sub(r'[^0-9A-Za-z_-]', '_', str(asset_key))[:64]
    miss_key = (console_key, safe_key, asset_type, primary_source)
    now = time.monotonic()
    with _ASSET_MISS_LOCK:
        expiry = _ASSET_MISS_CACHE.get(miss_key)
        if expiry and now < expiry:
            return None

    network_error = [False]

    def try_xboxunity():
        if console_key not in ('xbox360', 'xbox_og') or asset_type != 'boxart':
            return None
        tid = format_title_id(asset_key)
        if tid == '00000000':
            return None
        try:
            r = requests.get(
                'http://xboxunity.net/Resources/Lib/CoverInfo.php',
                params={'titleid': tid},
                headers=_HTTP_HEADERS,
                timeout=8,
            )
            if r.ok:
                covers = r.json().get('Covers') or []
                if covers:
                    best = next((c for c in covers if str(c.get('Official')) == '1' and c.get('CoverID')), covers[0])
                    cover_id = str(best.get('CoverID') or '').strip()
                    if cover_id:
                        for fname in ('Cover.jpg', 'Site.jpg', 'Thumb.jpg'):
                            img_r = requests.get(
                                f'http://assets.xboxunity.net/web/Covers/{tid}/{cover_id}/{fname}',
                                headers=_HTTP_HEADERS,
                                timeout=10,
                            )
                            if img_r.ok and len(img_r.content) > 500 and (img_r.content[:2] == b'\xff\xd8' or img_r.content[:4] == b'\x89PNG'):
                                ext = 'png' if img_r.content[:4] == b'\x89PNG' else 'jpg'
                                out = os.path.join(cache_dir, f'{console_key}_{safe_key}_{asset_type}.{ext}')
                                with open(out, 'wb') as f:
                                    f.write(img_r.content)
                                return out
        except Exception:
            network_error[0] = True
        return None

    def _download_libretro_png(system, sub, filename_png):
        # Try GitHub raw CDN first (fast, reliable, avoids thumbnails.libretro.com Cloudflare rate-limits),
        # then fall back to thumbnails.libretro.com
        repo = _libretro_github_repo(system)
        urls = [
            f'https://raw.githubusercontent.com/libretro-thumbnails/{quote(repo)}/master/{sub}/{quote(filename_png)}',
            f'https://thumbnails.libretro.com/{quote(system)}/{sub}/{quote(filename_png)}',
        ]
        for url in urls:
            try:
                r = requests.get(url, headers=_HTTP_HEADERS, timeout=8)
                if r.ok and len(r.content) > 500 and (r.content[:4] == b'\x89PNG' or r.content[:2] == b'\xff\xd8'):
                    ext = 'jpg' if r.content[:2] == b'\xff\xd8' else 'png'
                    out = os.path.join(cache_dir, f'{console_key}_{safe_key}_{asset_type}.{ext}')
                    with open(out, 'wb') as f:
                        f.write(r.content)
                    return out
            except Exception:
                network_error[0] = True
                continue
        return None

    def try_libretro():
        systems = _get_libretro_systems_for_console(console_key, ext_hint=ext_hint)
        sub = {'boxart': 'Named_Boxarts', 'title': 'Named_Titles', 'snap': 'Named_Snaps'}.get(asset_type)
        if not systems or not sub or not title_name or title_name.startswith('Title '):
            return None

        clean = _clean_libretro_name(title_name)
        base_no_tags = re.sub(r'\s*(?:\([^)]*\)|\[[^\]]*\])\s*', ' ', clean).strip()
        base_no_tags = re.sub(r'\s+', ' ', base_no_tags).strip()

        # Pass 1: Use cached system directory index + smart fuzzy matcher
        for system in systems:
            lookup = _get_libretro_index(system, sub, cache_dir)
            if lookup and lookup['entries']:
                matched_png = _match_libretro_filename(title_name, lookup)
                if matched_png:
                    saved = _download_libretro_png(system, sub, matched_png)
                    if saved:
                        return saved

        # Pass 2: Direct URL fallback (GitHub raw + thumbnails.libretro.com)
        direct_candidates = [clean]
        if base_no_tags:
            for suffix in (' (USA)', ' (USA, Europe)', ' (World)', ' (Europe)', ' (Japan)', ''):
                cand = f'{base_no_tags}{suffix}'
                if cand not in direct_candidates:
                    direct_candidates.append(cand)

        for system in systems:
            for cand in direct_candidates[:5]:
                saved = _download_libretro_png(system, sub, f'{cand}.png')
                if saved:
                    return saved
        return None

    if asset_type == 'boxart' and console_key in ('xbox360', 'xbox_og'):
        order = (try_xboxunity, try_libretro) if primary_source == 'xboxunity' else (try_libretro, try_xboxunity)
    else:
        order = (try_libretro,)

    for fn in order:
        res = fn()
        if res:
            if title_name:
                _mirror_console_cover_alias(res, console_key, title_name, asset_type, cache_dir)
            return res

    ttl = 60.0 if network_error[0] else 600.0
    with _ASSET_MISS_LOCK:
        _ASSET_MISS_CACHE[miss_key] = time.monotonic() + ttl
    return None


class AssetPrefetcher:
    """Low-concurrency background worker pool that downloads library covers without blocking Flask or the browser."""

    def __init__(self, cache_dir, num_workers=2):
        self.cache_dir = cache_dir
        self._queue = _queue.Queue()
        self._lock = threading.Lock()
        self._inflight = set()     # {(console, asset_key, asset_type)}
        self._ready = {}           # f'{console}:{asset_key}:{asset_type}' -> timestamp
        self._failed = set()       # f'{console}:{asset_key}:{asset_type}'
        self._total_enqueued = 0
        self._completed = 0
        self._generation = 0
        self._started = False
        self._num_workers = max(1, int(num_workers))

    def _ensure_started(self):
        if self._started:
            return
        self._started = True
        for i in range(self._num_workers):
            t = threading.Thread(target=self._worker_loop, name=f'AssetWorker-{i}', daemon=True)
            t.start()

    def reset(self, clear_files=False):
        clear_asset_miss_cache(self.cache_dir, clear_files=clear_files)
        with self._lock:
            self._generation += 1
            self._inflight.clear()
            self._ready.clear()
            self._failed.clear()
            self._total_enqueued = 0
            self._completed = 0
            while not self._queue.empty():
                try:
                    self._queue.get_nowait()
                except _queue.Empty:
                    break

    def enqueue(self, console_key, asset_key, asset_type, title_name='', primary_source='xboxunity', ext_hint=''):
        if asset_type not in ('boxart', 'title', 'snap'):
            return False
        if get_cached_asset_path(console_key, asset_key, asset_type, self.cache_dir):
            return False
        job_id = (console_key, str(asset_key), asset_type)
        key_str = f'{console_key}:{asset_key}:{asset_type}'
        with self._lock:
            if job_id in self._inflight or key_str in self._ready or key_str in self._failed:
                return False
            self._ensure_started()
            self._inflight.add(job_id)
            self._total_enqueued += 1
            gen = self._generation
        self._queue.put((gen, console_key, str(asset_key), asset_type, title_name, primary_source, ext_hint))
        return True

    def enqueue_batch(self, items, primary_source='xboxunity'):
        # Single scandir() pass instead of N*3 individual os.path.isfile() syscalls
        cached_idx = {fn for fn, sz in list_cached_asset_filenames(self.cache_dir) if sz > 200}
        added = 0
        for it in items:
            ck = it.get('console_key', '')
            ak = it.get('asset_key', '')
            at = it.get('asset_type', 'boxart')
            if at not in ('boxart', 'title', 'snap'):
                continue
            if has_cached_asset_in_index(ck, ak, at, cached_idx):
                continue
            job_id = (ck, str(ak), at)
            key_str = f'{ck}:{ak}:{at}'
            with self._lock:
                if job_id in self._inflight or key_str in self._ready or key_str in self._failed:
                    continue
                self._ensure_started()
                self._inflight.add(job_id)
                self._total_enqueued += 1
                gen = self._generation
            self._queue.put((gen, ck, str(ak), at, it.get('title', ''), primary_source, it.get('ext', '')))
            added += 1
        return added

    def status(self):
        with self._lock:
            return {
                'pending': len(self._inflight),
                'total': self._total_enqueued,
                'completed': self._completed,
                'ready': dict(self._ready),
                'failed_count': len(self._failed),
            }

    def _worker_loop(self):
        while True:
            gen, console_key, asset_key, asset_type, title_name, primary_source, ext_hint = self._queue.get()
            job_id = (console_key, asset_key, asset_type)
            key_str = f'{console_key}:{asset_key}:{asset_type}'
            try:
                with self._lock:
                    if gen != self._generation:
                        continue
                res = fetch_library_asset(
                    console_key=console_key,
                    asset_key=asset_key,
                    asset_type=asset_type,
                    cache_dir=self.cache_dir,
                    title_name=title_name,
                    primary_source=primary_source,
                    ext_hint=ext_hint,
                )
                with self._lock:
                    if gen == self._generation:
                        if res:
                            self._ready[key_str] = int(time.time() * 1000)
                        else:
                            self._failed.add(key_str)
            except Exception as e:
                logger.debug(f'AssetPrefetcher worker error for {key_str}: {e}')
                with self._lock:
                    if gen == self._generation:
                        self._failed.add(key_str)
            finally:
                with self._lock:
                    if gen == self._generation:
                        self._inflight.discard(job_id)
                        self._completed += 1
                self._queue.task_done()


# ============ Drive Detection & Safe FAT32 Formatter (>32GB Support) ============

def _darwin_diskutil_info(target_path):
    """Return parsed `diskutil info -plist` dictionary on macOS, or {} on failure."""
    if platform.system() != 'Darwin':
        return {}
    try:
        proc = subprocess.run(
            ['/usr/sbin/diskutil', 'info', '-plist', target_path],
            capture_output=True, timeout=5
        )
        if proc.returncode == 0 and proc.stdout:
            return plistlib.loads(proc.stdout)
    except Exception:
        pass
    return {}


def _darwin_whole_disk_partitions(whole_disk):
    """Return (partition_scheme, user_partition_entries) for a macOS whole disk like `disk4`."""
    if platform.system() != 'Darwin' or not whole_disk:
        return '', []
    try:
        dev_path = whole_disk if whole_disk.startswith('/dev/') else f'/dev/{whole_disk}'
        proc = subprocess.run(
            ['/usr/sbin/diskutil', 'list', '-plist', dev_path],
            capture_output=True, timeout=5
        )
        if proc.returncode != 0 or not proc.stdout:
            return '', []
        data = plistlib.loads(proc.stdout)
        disks = data.get('AllDisksAndPartitions') or []
        if not disks:
            return '', []
        whole = disks[0]
        scheme = str(whole.get('Content', ''))
        parts = whole.get('Partitions') or []
        user_parts = [
            p for p in parts
            if str(p.get('Content', '')).upper() not in ('EFI', 'APPLE_PARTITION_MAP')
        ]
        return scheme, user_parts
    except Exception:
        return '', []


def detect_volume_filesystem(path):
    sys_name = platform.system()
    try:
        if sys_name == 'Windows':
            drive = os.path.splitdrive(os.path.abspath(path))[0]
            if drive:
                import ctypes
                fs_buf = ctypes.create_unicode_buffer(64)
                vol_buf = ctypes.create_unicode_buffer(64)
                if ctypes.windll.kernel32.GetVolumeInformationW(drive + '\\', vol_buf, 64, None, None, None, fs_buf, 64):
                    return fs_buf.value or 'Unknown'
        elif sys_name == 'Linux':
            proc = subprocess.run(['df', '-PT', path], capture_output=True, text=True, timeout=5)
            lines = proc.stdout.strip().splitlines()
            if len(lines) >= 2 and len(lines[1].split()) >= 2:
                return lines[1].split()[1].upper()
        elif sys_name == 'Darwin':
            curr = os.path.abspath(path)
            while curr and curr != '/' and not os.path.ismount(curr):
                parent = os.path.dirname(curr)
                if parent == curr:
                    break
                curr = parent

            info = _darwin_diskutil_info(curr)
            if info:
                vis = str(info.get('FilesystemUserVisibleName') or info.get('FilesystemName') or '').upper()
                fstype = str(info.get('FilesystemType') or '').upper()
                fs_label = 'FAT32' if ('FAT32' in vis or fstype == 'MSDOS') else (vis or fstype)
                if fs_label == 'FAT32':
                    parent_disk = str(info.get('ParentWholeDisk') or '')
                    if parent_disk:
                        p_info = _darwin_diskutil_info(f'/dev/{parent_disk}')
                        if str(p_info.get('Content', '')) == 'GUID_partition_scheme':
                            return 'FAT32 (GPT)'
                if fs_label:
                    return fs_label

            proc = subprocess.run(['/usr/sbin/diskutil', 'info', curr], capture_output=True, text=True, timeout=5)
            pers = re.search(r'File System Personality:\s*(.+)', proc.stdout)
            if pers:
                val = pers.group(1).strip().upper()
                return 'FAT32' if 'FAT32' in val else val
            m = re.search(r'Type \(Bundle\):\s*(.+)', proc.stdout)
            if m:
                return m.group(1).strip().upper()
    except Exception:
        pass
    return 'Unknown'


def is_safe_formattable_drive(drive_path):
    """Block OS system drives, internal drives, disk images, subfolders, and the volume containing 360Central."""
    abs_p = os.path.abspath(drive_path)
    app_dir = os.path.abspath(os.path.dirname(__file__))
    if platform.system() == 'Windows':
        target_drive = os.path.splitdrive(abs_p)[0].upper()
        protected_drives = {
            os.environ.get('SystemDrive', 'C:').upper(),
            os.path.splitdrive(app_dir)[0].upper(),
        }
        if getattr(sys, 'frozen', False):
            protected_drives.add(os.path.splitdrive(os.path.abspath(sys.executable))[0].upper())
        data_env = os.environ.get('C360_DATA_DIR', '').strip()
        if data_env:
            protected_drives.add(os.path.splitdrive(os.path.abspath(data_env))[0].upper())
        protected_drives.discard('')
        if not target_drive or target_drive in protected_drives:
            return False, f'Refusing to format protected drive ({target_drive or abs_p}). Select a secondary USB/HDD drive.'
        return True, target_drive

    if abs_p in ('/', '/home', '/Users', '/System', '/usr', '/var', '/etc', '/boot', '/Volumes'):
        return False, f'Refusing to format system path ({abs_p}).'
    if not os.path.exists(abs_p):
        return False, f'Target path does not exist: {abs_p}'

    try:
        target_dev = os.stat(abs_p).st_dev
        protected_devs = set()
        extra_protected = [
            os.environ.get('C360_DATA_DIR', ''),
            os.path.expanduser('~/Library/Application Support/360Central'),
        ]
        for p in ('/', '/Users', '/System/Volumes/Data', '/home', '/boot', '/var', app_dir, *extra_protected):
            if p and os.path.exists(p):
                protected_devs.add(os.stat(p).st_dev)
        if target_dev in protected_devs:
            return False, 'Refusing to format a path on the OS or 360Central volume.'
    except OSError as e:
        return False, f'Cannot inspect drive device: {e}'

    if not os.path.ismount(abs_p):
        return False, 'Select the root mount point of an external USB/HDD volume (not a subfolder).'
    if is_within_dir(app_dir, abs_p, allow_equal=True):
        return False, 'Refusing to format the volume containing 360Central.'

    if platform.system() == 'Darwin':
        info = _darwin_diskutil_info(abs_p)
        if info:
            if info.get('Internal') is True:
                return False, 'Refusing to format an internal Mac drive.'
            bus = str(info.get('BusProtocol', '')).lower()
            vop = str(info.get('VirtualOrPhysical', '')).lower()
            if 'disk image' in bus or vop == 'virtual':
                return False, 'Refusing to format a virtual disk image (.dmg).'

    return True, abs_p


def list_removable_volumes():
    """Return mounted external/removable USB or HDD volumes safe for 360Central."""
    volumes = []
    sys_name = platform.system()

    if sys_name == 'Darwin':
        if os.path.isdir('/Volumes'):
            for entry in sorted(os.listdir('/Volumes'), key=str.lower):
                if entry.startswith('.'):
                    continue
                vol_path = os.path.join('/Volumes', entry)
                if os.path.islink(vol_path) or not os.path.isdir(vol_path):
                    continue
                safe, _ = is_safe_formattable_drive(vol_path)
                if not safe or not os.access(vol_path, os.W_OK):
                    continue
                try:
                    usage = shutil.disk_usage(vol_path)
                except OSError:
                    continue
                fs = detect_volume_filesystem(vol_path)
                volumes.append({
                    'name': entry,
                    'path': vol_path,
                    'filesystem': fs,
                    'total_bytes': usage.total,
                    'free_bytes': usage.free,
                    'needs_fat32_format': not is_fat32_filesystem(fs),
                    'safe_to_format': True,
                })
        return volumes

    if sys_name == 'Windows':
        try:
            import ctypes
            for code in range(ord('D'), ord('Z') + 1):
                root = f'{chr(code)}:\\'
                dtype = ctypes.windll.kernel32.GetDriveTypeW(root)
                if dtype not in (2, 3):  # DRIVE_REMOVABLE or DRIVE_FIXED
                    continue
                safe, _ = is_safe_formattable_drive(root)
                if not safe:
                    continue
                try:
                    usage = shutil.disk_usage(root)
                except OSError:
                    continue
                fs = detect_volume_filesystem(root)
                volumes.append({
                    'name': root.rstrip('\\'),
                    'path': root,
                    'filesystem': fs,
                    'total_bytes': usage.total,
                    'free_bytes': usage.free,
                    'needs_fat32_format': not is_fat32_filesystem(fs),
                    'safe_to_format': True,
                })
        except Exception:
            pass
        return volumes

    if sys_name == 'Linux':
        user = os.environ.get('USER', '')
        roots = [p for p in (f'/media/{user}', f'/run/media/{user}', '/media', '/mnt') if os.path.isdir(p)]
        seen = set()
        for base_r in roots:
            for entry in sorted(os.listdir(base_r), key=str.lower):
                vol_path = os.path.abspath(os.path.join(base_r, entry))
                if vol_path in seen or not os.path.isdir(vol_path):
                    continue
                seen.add(vol_path)
                safe, _ = is_safe_formattable_drive(vol_path)
                if not safe or not os.access(vol_path, os.W_OK):
                    continue
                try:
                    usage = shutil.disk_usage(vol_path)
                except OSError:
                    continue
                fs = detect_volume_filesystem(vol_path)
                volumes.append({
                    'name': entry,
                    'path': vol_path,
                    'filesystem': fs,
                    'total_bytes': usage.total,
                    'free_bytes': usage.free,
                    'needs_fat32_format': not is_fat32_filesystem(fs),
                    'safe_to_format': True,
                })
        return volumes

    return volumes


def is_windows_admin():
    """Return True when running with Administrator privileges on Windows."""
    if platform.system() != 'Windows':
        return False
    try:
        import ctypes
        return bool(ctypes.windll.shell32.IsUserAnAdmin())
    except Exception:
        return False


def _query_windows_volume_bytes(drive_letter):
    """Query logical volume byte length via IOCTL_DISK_GET_LENGTH_INFO (works even on RAW volumes)."""
    import ctypes
    from ctypes import wintypes

    k32 = ctypes.WinDLL('kernel32', use_last_error=True)
    k32.CreateFileW.argtypes = [
        wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p,
        wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE,
    ]
    k32.CreateFileW.restype = wintypes.HANDLE
    k32.DeviceIoControl.argtypes = [
        wintypes.HANDLE, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD,
        ctypes.c_void_p, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD), ctypes.c_void_p,
    ]
    k32.DeviceIoControl.restype = wintypes.BOOL
    k32.CloseHandle.argtypes = [wintypes.HANDLE]
    k32.CloseHandle.restype = wintypes.BOOL

    invalid_handle = wintypes.HANDLE(-1).value
    handle = k32.CreateFileW(
        f'\\\\.\\{drive_letter}:', 0x80000000, 0x1 | 0x2, None, 3, 0, None,
    )
    if handle in (invalid_handle, 0, None):
        return 0
    try:
        len_buf = ctypes.c_longlong(0)
        bytes_ret = wintypes.DWORD(0)
        if k32.DeviceIoControl(
            handle, 0x0007405C, None, 0,
            ctypes.byref(len_buf), ctypes.sizeof(len_buf), ctypes.byref(bytes_ret), None,
        ):
            return max(0, int(len_buf.value))
        return 0
    finally:
        k32.CloseHandle(handle)


def _wait_windows_drive_ready(drive_letter, timeout_sec=10.0):
    """Wait briefly for Windows to finish remounting a freshly formatted volume."""
    root = f'{drive_letter}:\\'
    deadline = time.monotonic() + timeout_sec
    while time.monotonic() < deadline:
        try:
            if os.path.isdir(root):
                os.listdir(root)
                return True
        except OSError:
            pass
        time.sleep(0.25)
    return os.path.isdir(root)


def _run_windows_format_com(drive_letter, clean_label):
    """Run Windows format.com with /X /Y so removable drives & open handles dismount cleanly."""
    sys_root = os.environ.get('SystemRoot', r'C:\Windows')
    format_exe = os.path.join(sys_root, 'System32', 'format.com')
    if not os.path.isfile(format_exe):
        format_exe = 'format.com'

    # /X forces volume dismount if another process holds handles; /Y suppresses interactive prompts.
    # Also feed stdin answers in case an older Windows build ignores /Y and still prompts.
    cmd = [format_exe, f'{drive_letter}:', '/FS:FAT32', '/Q', f'/V:{clean_label}', '/X', '/Y']
    proc = subprocess.run(
        cmd, input='\nY\nY\n', capture_output=True, text=True, timeout=180, **_win_no_window_kwargs()
    )
    if proc.returncode == 0:
        return True, ''

    raw_out = ' '.join((proc.stderr or proc.stdout or '').split())
    if any(tok in raw_out.lower() for tok in ('invalid parameter', 'invalid switch', '/y')):
        cmd_no_y = [format_exe, f'{drive_letter}:', '/FS:FAT32', '/Q', f'/V:{clean_label}', '/X']
        proc2 = subprocess.run(
            cmd_no_y, input='\nY\nY\n', capture_output=True, text=True, timeout=180, **_win_no_window_kwargs()
        )
        if proc2.returncode == 0:
            return True, ''
        raw_out = ' '.join((proc2.stderr or proc2.stdout or '').split())
    return False, raw_out


def _run_windows_powershell_format(drive_letter, clean_label):
    """Fallback formatter using Windows Storage API (Format-Volume) with forced dismount."""
    ps_cmd = (
        f"Format-Volume -DriveLetter '{drive_letter}' -FileSystem FAT32 "
        f"-NewFileSystemLabel '{clean_label}' -Force -Confirm:$false -ErrorAction Stop | Out-Null"
    )
    try:
        proc = subprocess.run(
            ['powershell', '-NoProfile', '-NonInteractive', '-Command', ps_cmd],
            capture_output=True, text=True, timeout=180, **_win_no_window_kwargs()
        )
    except Exception as exc:
        return False, str(exc)
    if proc.returncode == 0:
        return True, ''
    return False, ' '.join((proc.stderr or proc.stdout or '').split())


def format_drive_fat32(drive_path, label='XBOX360', confirmed=False, progress_cb=None):
    if not confirmed:
        raise ValueError('Format confirmation is required before wiping a drive.')

    safe, target_id = is_safe_formattable_drive(drive_path)
    if not safe:
        raise PermissionError(target_id)

    clean_label = re.sub(r'[^A-Za-z0-9_-]', '', (label or 'XBOX360').upper())[:11] or 'XBOX360'
    sys_name = platform.system()

    def _emit(msg):
        if progress_cb:
            try:
                progress_cb(msg)
            except Exception:
                pass

    if sys_name == 'Windows':
        drive_letter = target_id.rstrip(':\\').upper()
        if not re.fullmatch(r'[A-Z]', drive_letter):
            raise ValueError(f'Invalid Windows drive letter: {target_id}')

        if not is_windows_admin():
            if getattr(sys, 'frozen', False):
                raise PermissionError(
                    'Formatting on Windows requires Administrator privileges. Right-click 360Central.exe and select "Run as administrator" (or choose "Restart as Administrator" from the system tray icon).'
                )
            raise PermissionError(
                'Formatting on Windows requires Administrator privileges. Restart your terminal as Administrator and run `python app.py`.'
            )

        try:
            total_bytes = shutil.disk_usage(drive_letter + ':\\').total
        except OSError:
            total_bytes = _query_windows_volume_bytes(drive_letter)

        if 0 < total_bytes <= 32 * 1024 * 1024 * 1024 or total_bytes == 0:
            _emit(f'Formatting {drive_letter}:\\ as FAT32 (dismounting active handles if needed)...')
            ok, err_fmt = _run_windows_format_com(drive_letter, clean_label)
            if not ok:
                _emit(f'format.com could not lock {drive_letter}:\\ — retrying with Windows Format-Volume...')
                ok, err_ps = _run_windows_powershell_format(drive_letter, clean_label)
                if not ok:
                    _emit(f'Retrying {drive_letter}:\\ with direct FAT32 dismount & formatter...')
                    try:
                        _format_windows_large_fat32(drive_letter, clean_label, progress_cb=_emit)
                        ok = True
                    except Exception as err_direct:
                        detail = str(err_direct) or err_ps or err_fmt
                        raise RuntimeError(
                            f'Windows format failed on {drive_letter}:\\. '
                            f'Close any File Explorer windows, terminals, or apps using {drive_letter}:\\ and retry. '
                            f'Details: {detail}'
                        )
            _emit(f'Waiting for {drive_letter}:\\ to remount...')
            _wait_windows_drive_ready(drive_letter)
            return {'success': True, 'drive': f'{drive_letter}:\\', 'filesystem': 'FAT32', 'label': clean_label}

        fat32_cli = _find_bundled_or_path_cli(('fat32format',))
        if fat32_cli:
            _emit(f'Formatting large drive {drive_letter}:\\ as FAT32 via fat32format...')
            proc = subprocess.run(
                [fat32_cli, '-c64', f'{drive_letter}:'],
                input='Y\n', capture_output=True, text=True, timeout=300, **_win_no_window_kwargs()
            )
            if proc.returncode != 0:
                raise RuntimeError(f'fat32format failed: {proc.stderr.strip() or proc.stdout.strip()}')
            subprocess.run(['cmd', '/c', f'label {drive_letter}: {clean_label}'], capture_output=True, **_win_no_window_kwargs())
            _wait_windows_drive_ready(drive_letter)
            return {'success': True, 'drive': f'{drive_letter}:\\', 'filesystem': 'FAT32', 'label': clean_label}

        _emit(f'Formatting large drive {drive_letter}:\\ as FAT32 (direct 32KB cluster formatter)...')
        _format_windows_large_fat32(drive_letter, clean_label, progress_cb=_emit)
        _emit(f'Waiting for {drive_letter}:\\ to remount...')
        _wait_windows_drive_ready(drive_letter)
        return {'success': True, 'drive': f'{drive_letter}:\\', 'filesystem': 'FAT32', 'label': clean_label}

    elif sys_name == 'Linux':
        proc = subprocess.run(['findmnt', '-n', '-o', 'SOURCE', '--target', target_id], capture_output=True, text=True)
        dev = proc.stdout.strip()
        if not dev or not dev.startswith('/dev/'):
            raise RuntimeError(f'Could not locate block device for {target_id}.')
        mkfs = shutil.which('mkfs.vfat') or shutil.which('mkfs.fat')
        if not mkfs:
            raise RuntimeError('`mkfs.vfat` (dosfstools) is not installed.')
        subprocess.run(['umount', dev], check=False, capture_output=True)
        res = subprocess.run([mkfs, '-F', '32', '-n', clean_label, dev], capture_output=True, text=True, timeout=180)
        if res.returncode != 0:
            raise RuntimeError(f'mkfs.vfat failed (run with sudo): {res.stderr.strip()}')
        os.makedirs(target_id, exist_ok=True)
        subprocess.run(['mount', dev, target_id], check=False, capture_output=True)
        return {'success': True, 'drive': target_id, 'filesystem': 'FAT32', 'label': clean_label}

    elif sys_name == 'Darwin':
        info = _darwin_diskutil_info(target_id)
        parent_disk = str(info.get('ParentWholeDisk') or '')
        cmd = ['/usr/sbin/diskutil', 'eraseVolume', 'MS-DOS', clean_label, target_id]

        if parent_disk and re.fullmatch(r'disk\d+', parent_disk):
            parent_info = _darwin_diskutil_info(f'/dev/{parent_disk}')
            scheme = str(parent_info.get('Content', ''))
            if scheme and scheme != 'FDisk_partition_scheme':
                _, user_parts = _darwin_whole_disk_partitions(parent_disk)
                if len(user_parts) > 1:
                    raise RuntimeError(
                        f'External disk /dev/{parent_disk} uses {scheme} with {len(user_parts)} partitions. '
                        'Back up and repartition as single MBR FAT32 in Disk Utility to avoid wiping other partitions.'
                    )
                cmd = ['/usr/sbin/diskutil', 'eraseDisk', 'MS-DOS', clean_label, 'MBRFormat', f'/dev/{parent_disk}']

        res = subprocess.run(cmd, capture_output=True, text=True, timeout=180)
        if res.returncode != 0:
            err_msg = (res.stderr or res.stdout or '').strip()
            if any(tok in err_msg.lower() for tok in ('permission', 'not privileged', 'authentication', 'ownership')):
                shell_cmd = ' '.join(shlex.quote(arg) for arg in cmd)
                osa = subprocess.run(
                    ['/usr/bin/osascript', '-e', 'on run argv\n  do shell script (item 1 of argv) with administrator privileges\nend run', shell_cmd],
                    capture_output=True, text=True, timeout=180
                )
                if osa.returncode != 0:
                    raise RuntimeError(f'diskutil failed: {osa.stderr.strip() or err_msg}')
            else:
                raise RuntimeError(f'diskutil failed: {err_msg}')

        new_mount = os.path.join('/Volumes', clean_label)
        if not os.path.isdir(new_mount) and os.path.isdir('/Volumes'):
            for vol in os.listdir('/Volumes'):
                if vol.upper() == clean_label.upper():
                    new_mount = os.path.join('/Volumes', vol)
                    break
        resolved_mount = new_mount if os.path.isdir(new_mount) else target_id
        return {'success': True, 'drive': resolved_mount, 'filesystem': 'FAT32', 'label': clean_label}

    raise RuntimeError(f'Unsupported OS for automatic formatting: {sys_name}')


def _format_windows_large_fat32(drive_letter, volume_label='XBOX360', progress_cb=None):
    """Write a clean MBR-compatible FAT32 filesystem directly onto a Windows logical volume."""
    import ctypes
    from ctypes import wintypes

    k32 = ctypes.WinDLL('kernel32', use_last_error=True)
    k32.CreateFileW.argtypes = [
        wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p,
        wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE,
    ]
    k32.CreateFileW.restype = wintypes.HANDLE
    k32.DeviceIoControl.argtypes = [
        wintypes.HANDLE, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD,
        ctypes.c_void_p, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD), ctypes.c_void_p,
    ]
    k32.DeviceIoControl.restype = wintypes.BOOL
    k32.SetFilePointerEx.argtypes = [
        wintypes.HANDLE, ctypes.c_longlong, ctypes.POINTER(ctypes.c_longlong), wintypes.DWORD,
    ]
    k32.SetFilePointerEx.restype = wintypes.BOOL
    k32.WriteFile.argtypes = [
        wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD), ctypes.c_void_p,
    ]
    k32.WriteFile.restype = wintypes.BOOL
    k32.CloseHandle.argtypes = [wintypes.HANDLE]
    k32.CloseHandle.restype = wintypes.BOOL

    GENERIC_READ, GENERIC_WRITE = 0x80000000, 0x40000000
    FILE_SHARE_READ, FILE_SHARE_WRITE, OPEN_EXISTING = 0x1, 0x2, 3
    FSCTL_LOCK_VOLUME, FSCTL_DISMOUNT_VOLUME, FSCTL_UNLOCK_VOLUME = 0x00090018, 0x00090020, 0x0009001C
    IOCTL_DISK_GET_LENGTH_INFO = 0x0007405C
    INVALID_HANDLE_VALUE = wintypes.HANDLE(-1).value

    vol_path = f'\\\\.\\{drive_letter}:'
    handle = k32.CreateFileW(
        vol_path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
        None, OPEN_EXISTING, 0, None,
    )
    if handle in (INVALID_HANDLE_VALUE, 0, None):
        err = ctypes.get_last_error()
        raise RuntimeError(
            f'Could not open {vol_path} (Win32 error {err}). Close Explorer windows on {drive_letter}:\\ and retry as Administrator.'
        )

    try:
        bytes_ret = wintypes.DWORD(0)
        locked = False
        for attempt in range(4):
            if k32.DeviceIoControl(handle, FSCTL_LOCK_VOLUME, None, 0, None, 0, ctypes.byref(bytes_ret), None):
                locked = True
                break
            # Force dismount first to invalidate open Explorer/indexer handles, then retry lock.
            k32.DeviceIoControl(handle, FSCTL_DISMOUNT_VOLUME, None, 0, None, 0, ctypes.byref(bytes_ret), None)
            time.sleep(0.35 * (attempt + 1))

        if not locked:
            err = ctypes.get_last_error()
            raise RuntimeError(
                f'Volume {drive_letter}: is locked by another process (Win32 error {err}). '
                f'Close Explorer windows, terminals, or apps using {drive_letter}:\\ and retry.'
            )
        k32.DeviceIoControl(handle, FSCTL_DISMOUNT_VOLUME, None, 0, None, 0, ctypes.byref(bytes_ret), None)

        len_buf = ctypes.c_longlong(0)
        if not k32.DeviceIoControl(handle, IOCTL_DISK_GET_LENGTH_INFO, None, 0, ctypes.byref(len_buf), 8, ctypes.byref(bytes_ret), None):
            raise RuntimeError('Failed to query partition byte length.')

        bps = 512
        total_sectors = len_buf.value // bps
        if total_sectors < 66600:
            raise RuntimeError('Volume is too small for FAT32.')
        if total_sectors > 0xFFFFFFFF:
            raise RuntimeError('Volume exceeds the 2 TB FAT32 MBR limit. Create a partition <= 2 TB and retry.')

        if total_sectors >= 67108864:      # >= 32 GB: 32KB clusters (optimal for Xbox 360 up to 2TB)
            spc = 64
        elif total_sectors >= 33554432:    # 16-32 GB: 16KB clusters
            spc = 32
        elif total_sectors >= 16777216:    # 8-16 GB: 8KB clusters
            spc = 16
        elif total_sectors >= 532480:      # 260 MB-8 GB: 4KB clusters
            spc = 8
        else:
            spc = 1

        reserved, num_fats = 32, 2
        tmp1 = total_sectors - reserved
        tmp2 = ((256 * spc) + num_fats) // 2
        fat_sectors = (tmp1 + tmp2 - 1) // tmp2

        boot = bytearray(bps)
        boot[0:3] = b'\xEB\x58\x90'
        boot[3:11] = b'MSDOS5.0'
        struct.pack_into('<HBHBHHBHHHII', boot, 11, bps, spc, reserved, num_fats, 0, 0, 0xF8, 0, 63, 255, 0, total_sectors)
        # FAT32 Extended BPB (offsets 36..51): FATSz32(4), ExtFlags(2), FSVer(2), RootClus(4), FSInfo(2), BkBootSec(2); bytes 52..63 remain zero
        struct.pack_into('<IHHIHH', boot, 36, fat_sectors, 0, 0, 2, 1, 6)
        boot[64], boot[66] = 0x80, 0x29
        struct.pack_into('<I', boot, 67, int(time.time()) & 0xFFFFFFFF)
        boot[71:82] = volume_label.ljust(11)[:11].encode('ascii')
        boot[82:90] = b'FAT32   '
        boot[510:512] = b'\x55\xAA'

        fsinfo = bytearray(bps)
        fsinfo[0:4], fsinfo[484:488] = b'RRaA', b'rrAa'
        free_clusters = ((total_sectors - reserved - num_fats * fat_sectors) // spc) - 1
        struct.pack_into('<II', fsinfo, 488, free_clusters, 3)
        fsinfo[510:512] = b'\x55\xAA'

        def _write_at(offset, data_bytes):
            if not k32.SetFilePointerEx(handle, ctypes.c_longlong(offset), None, 0):
                raise RuntimeError(f'SetFilePointerEx failed at {offset} (Win32 error {ctypes.get_last_error()}).')
            written = wintypes.DWORD(0)
            if not k32.WriteFile(handle, data_bytes, len(data_bytes), ctypes.byref(written), None):
                raise RuntimeError(f'WriteFile failed at {offset} (Win32 error {ctypes.get_last_error()}).')

        if progress_cb:
            progress_cb(f'Writing FAT32 boot sectors & allocation tables to {drive_letter}:\\...')

        _write_at(0, bytes(reserved * bps))
        _write_at(0, bytes(boot))
        _write_at(bps, bytes(fsinfo))
        _write_at(6 * bps, bytes(boot))
        _write_at(7 * bps, bytes(fsinfo))

        zero_chunk = bytes(1024 * 1024)
        for fat_idx in range(num_fats):
            fat_off = (reserved + fat_idx * fat_sectors) * bps
            rem, cur = fat_sectors * bps, fat_off
            while rem > 0:
                sz = min(len(zero_chunk), rem)
                _write_at(cur, zero_chunk[:sz])
                cur += sz
                rem -= sz
            fat_head = bytearray(bps)
            struct.pack_into('<III', fat_head, 0, 0x0FFFFFF8, 0x0FFFFFFF, 0x0FFFFFFF)
            _write_at(fat_off, bytes(fat_head))

        root_off = (reserved + num_fats * fat_sectors) * bps
        root_cluster = bytearray(spc * bps)
        root_cluster[0:11] = volume_label.ljust(11)[:11].encode('ascii')
        root_cluster[11] = 0x08
        _write_at(root_off, bytes(root_cluster))

        k32.DeviceIoControl(handle, FSCTL_DISMOUNT_VOLUME, None, 0, None, 0, ctypes.byref(bytes_ret), None)
        k32.DeviceIoControl(handle, FSCTL_UNLOCK_VOLUME, None, 0, None, 0, ctypes.byref(bytes_ret), None)
    finally:
        k32.CloseHandle(handle)


# ============ BadBuilder + Salvia + Aurora Drive Builder ============

_BUILDER_ARCHIVE_EXTS = ('.zip', '.7z', '.rar')


def _pick_release_asset(assets, asset_hint='', require_hint=False):
    archive_assets = [
        a for a in (assets or [])
        if any(str(a.get('name', '')).lower().endswith(ext) for ext in _BUILDER_ARCHIVE_EXTS)
    ]
    if not archive_assets:
        return None
    if asset_hint:
        hint_lo = asset_hint.lower()
        hinted = [a for a in archive_assets if hint_lo in str(a.get('name', '')).lower()]
        if hinted:
            # Prefer .zip among hinted matches when available
            return next((a for a in hinted if str(a.get('name', '')).lower().endswith('.zip')), hinted[0])
        if require_hint:
            return None
    # Prefer .zip when no hint narrows the list
    return next((a for a in archive_assets if str(a.get('name', '')).lower().endswith('.zip')), archive_assets[0])


def _fetch_latest_github_asset(repos, asset_hint='', direct_urls=None, require_hint=False):
    headers = {'Accept': 'application/vnd.github+json', 'User-Agent': '360Central/1.0'}
    last_err = None
    for raw_repo in (repos or ()):
        repo_spec = str(raw_repo or '').strip()
        if not repo_spec:
            continue
        pinned_tag = ''
        if '@' in repo_spec:
            repo_name, pinned_tag = repo_spec.split('@', 1)
        else:
            repo_name = repo_spec

        try:
            releases = []
            if pinned_tag:
                r = requests.get(
                    f'https://api.github.com/repos/{repo_name}/releases/tags/{pinned_tag}',
                    headers=headers,
                    timeout=15,
                )
                r.raise_for_status()
                releases = [r.json()]
            else:
                r = requests.get(
                    f'https://api.github.com/repos/{repo_name}/releases/latest',
                    headers=headers,
                    timeout=15,
                )
                if r.status_code == 200:
                    releases.append(r.json())
                # Also inspect recent releases (includes prereleases like ABadAvatar v1.3-beta / vPB1.0)
                if not releases or not _pick_release_asset(releases[0].get('assets', []), asset_hint=asset_hint, require_hint=require_hint):
                    r_all = requests.get(
                        f'https://api.github.com/repos/{repo_name}/releases?per_page=10',
                        headers=headers,
                        timeout=15,
                    )
                    r_all.raise_for_status()
                    all_data = r_all.json()
                    if isinstance(all_data, list):
                        releases.extend([rel for rel in all_data if isinstance(rel, dict) and not rel.get('draft')])

            for rel in releases:
                chosen = _pick_release_asset(rel.get('assets', []), asset_hint=asset_hint, require_hint=require_hint)
                if chosen and chosen.get('browser_download_url'):
                    return chosen['browser_download_url'], chosen['name'], rel.get('tag_name', '')
            last_err = RuntimeError(f'No matching archive asset in releases of {repo_spec}')
        except Exception as e:
            last_err = e

    # Fallback to curated direct release download URLs (also bypasses GitHub API rate limits)
    for entry in (direct_urls or ()):
        try:
            url, name, tag = entry
            return url, name, tag
        except Exception:
            continue

    raise RuntimeError(f'Release fetch failed: {last_err}')


def _find_xex_files(directory):
    found = []
    for root_d, dirs, files in os.walk(directory):
        dirs[:] = [d for d in dirs if d.lower() != '__macosx']
        for fn in files:
            if _is_ignorable_dotfile(fn) or not fn.lower().endswith('.xex'):
                continue
            found.append(os.path.relpath(os.path.join(root_d, fn), directory).replace('\\', '/'))
    return found


def _unwrap_single_root(directory):
    curr = directory
    for _ in range(3):
        entries = [e for e in os.listdir(curr) if not e.startswith('.') and e.lower() != '__macosx']
        if len(entries) == 1:
            sub = os.path.join(curr, entries[0])
            if os.path.isdir(sub):
                curr = sub
                continue
        break
    return curr


def _find_named_subdirs(directory, target_names):
    want = {n.lower() for n in target_names}
    matches = []
    for root_d, dirs, _ in os.walk(directory):
        for d in dirs:
            if d.lower() in want:
                matches.append((d.lower(), os.path.join(root_d, d)))
    return matches


def _copytree_with_progress(src_dir, dest_dir, ignore_names=None, progress_cb=None, cancel_event=None):
    """Copy a directory tree with live file-count progress and cancellation support."""
    ignore_lower = {n.lower() for n in (ignore_names or ())}
    file_pairs = []
    for root_d, dirs, files in os.walk(src_dir):
        dirs[:] = [d for d in dirs if d.lower() != '__macosx']
        rel_dir = os.path.relpath(root_d, src_dir)
        target_dir = dest_dir if rel_dir == '.' else os.path.join(dest_dir, rel_dir)
        os.makedirs(target_dir, exist_ok=True)
        for fn in files:
            if fn.lower() in ignore_lower or _is_ignorable_dotfile(fn):
                continue
            file_pairs.append((os.path.join(root_d, fn), os.path.join(target_dir, fn), fn))

    total = len(file_pairs)
    last_emit = 0.0
    for idx, (src_f, dst_f, fn) in enumerate(file_pairs, 1):
        if cancel_event and cancel_event.is_set():
            raise InterruptedError('Drive build cancelled by user.')
        shutil.copy2(src_f, dst_f)
        now = time.monotonic()
        if progress_cb and (idx == total or idx == 1 or (now - last_emit) >= 0.2):
            last_emit = now
            progress_cb(idx, total, fn)
    return total


def build_playable_drive(
    drive_root,
    salvia_console_folders,
    format_first=False,
    format_confirmed=False,
    volume_label='XBOX360',
    exploit='abadavatar',
    bootstrap='xeunshackle',
    include_360central=True,
    include_aurora=False,
    include_salvia=True,
    salvia_mode='direct_boot',
    include_xexmenu=True,
    include_nandflasher=False,
    default_boot='360central',
    local_overrides=None,
    download_cache_dir=None,
    consoles_json_path='',
    assets_cache_dir='',
    sync_covers=False,
    preconfig_pc_ip='',
    preconfig_companion_port=36001,
    preconfig_companion_token='',
    progress_cb=None,
    cancel_event=None,
    repo_root='',
):
    """Full BadBuilder + Salvia + Aurora playable drive builder."""
    local_overrides = local_overrides or {}
    drive_abs = os.path.abspath(drive_root)
    steps_log = []
    warnings = []

    planned_steps = []
    if format_first:
        planned_steps.append('format')
    planned_steps.append('structure')
    if exploit in ('abadavatar', 'badupdate'):
        planned_steps.append('exploit')
    if bootstrap in ('xeunshackle_max', 'xeunshackle', 'freemyxe'):
        planned_steps.append('bootstrap')
    if include_360central:
        planned_steps.append('360central')
    if include_aurora:
        planned_steps.append('aurora')
    if include_salvia:
        planned_steps.append('salvia')
    if include_xexmenu:
        planned_steps.append('xexmenu')
    if include_nandflasher:
        planned_steps.append('nandflasher')
    if str(local_overrides.get('custom_homebrew', '')).strip().strip('"').strip("'"):
        planned_steps.append('custom_homebrew')
    if str(local_overrides.get('system_update', '')).strip().strip('"').strip("'"):
        planned_steps.append('system_update')
    if sync_covers and assets_cache_dir and os.path.isdir(assets_cache_dir):
        planned_steps.append('sync_covers')
    planned_steps.append('launch_ini')

    total_phases = max(1, len(planned_steps))
    phase_idx = 0

    def _check_cancel():
        if cancel_event and cancel_event.is_set():
            raise InterruptedError('Drive build cancelled by user.')

    def _emit(stage, detail='', sub_frac=0.0, log_line=None, cancellable=True):
        if not progress_cb:
            return
        clamped = max(0.0, min(1.0, float(sub_frac or 0.0)))
        pct = int(round(((max(0, phase_idx - 1) + clamped) / total_phases) * 100.0))
        pct = max(0, min(100, pct))
        try:
            progress_cb({
                'stage': stage,
                'detail': detail,
                'percent': pct,
                'step_index': phase_idx,
                'total_steps': total_phases,
                'log': log_line,
                'cancellable': cancellable,
            })
        except Exception:
            pass

    def _add_step(msg):
        steps_log.append(msg)
        _emit(msg, '', sub_frac=1.0, log_line=msg)

    def _add_warning(msg):
        warnings.append(msg)
        _emit('Notice', msg, sub_frac=0.95, log_line=f'Warning: {msg}')

    def _begin_phase(stage, detail='', cancellable=True):
        nonlocal phase_idx
        phase_idx = min(total_phases, phase_idx + 1)
        _emit(stage, detail, sub_frac=0.02, log_line=f'[{phase_idx}/{total_phases}] {stage}', cancellable=cancellable)

    _check_cancel()
    if format_first:
        _begin_phase(f'Formatting {drive_abs} as FAT32...', 'Preparing volume and dismounting open handles', cancellable=False)
        fmt_res = format_drive_fat32(
            drive_abs,
            label=volume_label,
            confirmed=format_confirmed,
            progress_cb=lambda msg: _emit(f'Formatting {drive_abs} as FAT32...', msg, sub_frac=0.5, log_line=msg, cancellable=False),
        )
        drive_abs = os.path.abspath(fmt_res['drive'])
        _add_step(f"Formatted {fmt_res['drive']} as FAT32 (label: {fmt_res['label']})")
    elif not os.path.isdir(drive_abs):
        if (
            (sys.platform == 'darwin' and drive_abs.startswith('/Volumes/'))
            or (sys.platform == 'win32' and not os.path.exists(os.path.splitdrive(drive_abs)[0] + '\\'))
            or (sys.platform.startswith('linux') and drive_abs.startswith(('/media/', '/run/media/', '/mnt/')))
        ):
            raise FileNotFoundError(
                f"Target drive '{drive_abs}' is not currently connected. Plug in your USB/HDD drive and try again."
            )

    _check_cancel()
    _begin_phase('Creating Xbox 360 & Salvia folder structure...', f'Initializing {drive_abs}')
    os.makedirs(drive_abs, exist_ok=True)
    cache_root = download_cache_dir or os.path.join(tempfile.gettempdir(), '360central_pkg_cache')
    os.makedirs(cache_root, exist_ok=True)

    target = LocalTarget(drive_abs, txbm_config=dict(DEFAULT_TXBM_CONFIG))
    target.init_structure(salvia_console_folders=salvia_console_folders, include_aurora=bool(include_aurora))
    apps_created = "Apps/360Central, Apps/Aurora, Apps/Salvia" if include_aurora else "Apps/360Central, Apps/Salvia"
    _add_step(
        f"Created {apps_created} (with {len(salvia_console_folders)} roms/<console> folders), "
        f"BadUpdatePayload, Emulators, Games Xbox, Games Xbox360, Homebrew, Downloads & Content + .txbm"
    )

    def _obtain_pkg_zip(pkg_key, override_key=''):
        _check_cancel()
        spec = BUILDER_REPOS[pkg_key]
        local_zip = str(local_overrides.get(override_key or pkg_key, '')).strip().strip('"').strip("'")
        if local_zip:
            if os.path.isfile(local_zip):
                _add_step(f"Installed {spec['name']} from local archive ({os.path.basename(local_zip)})")
                return local_zip
            _add_warning(
                f"{spec['name']}: local override file not found ({local_zip}); attempting auto-download."
            )

        candidates = []
        try:
            _emit(f"Checking latest release for {spec['name']}...", f"Querying GitHub ({', '.join(spec['repos'])})", sub_frac=0.1)
            primary = _fetch_latest_github_asset(
                spec['repos'],
                asset_hint=spec.get('asset_hint', ''),
                direct_urls=spec.get('direct_urls'),
            )
            candidates.append(primary)
        except Exception as fetch_err:
            if spec.get('direct_urls'):
                candidates.extend(spec['direct_urls'])
            else:
                _add_warning(
                    f"{spec['name']}: auto-download unavailable ({fetch_err}). Grab manually from {spec['fallback_url']} and use local zip override."
                )
                return None

        for extra in (spec.get('direct_urls') or ()):
            if extra and all(c[0] != extra[0] for c in candidates):
                candidates.append(extra)

        last_err = None
        for url, asset_name, tag in candidates:
            _check_cancel()
            cached_zip = os.path.join(cache_root, sanitize_folder_name(f"{pkg_key}_{tag}_{asset_name}"))
            if os.path.isfile(cached_zip) and os.path.getsize(cached_zip) > 0:
                _add_step(f"Reused cached {spec['name']} ({tag or asset_name})")
                return cached_zip
            part_zip = cached_zip + '.part'
            _emit(
                f"Downloading {spec['name']}...",
                f"{asset_name} ({tag or 'latest'})",
                sub_frac=0.15,
                log_line=f"Downloading {spec['name']} ({asset_name})...",
            )
            try:
                with requests.get(url, stream=True, timeout=(15, 60), headers={'User-Agent': '360Central/1.0'}) as resp:
                    resp.raise_for_status()
                    total_bytes = int(resp.headers.get('Content-Length') or 0)
                    downloaded = 0
                    last_emit = 0.0
                    with open(part_zip, 'wb') as out_f:
                        for chunk in resp.iter_content(chunk_size=65536):
                            _check_cancel()
                            if not chunk:
                                continue
                            out_f.write(chunk)
                            downloaded += len(chunk)
                            now = time.monotonic()
                            if (now - last_emit) >= 0.2:
                                last_emit = now
                                mb_done = downloaded / (1024 * 1024)
                                if total_bytes > 0:
                                    mb_tot = total_bytes / (1024 * 1024)
                                    dl_frac = min(1.0, downloaded / total_bytes)
                                    _emit(
                                        f"Downloading {spec['name']}...",
                                        f"{mb_done:.1f} MB / {mb_tot:.1f} MB ({int(dl_frac * 100)}%)",
                                        sub_frac=0.15 + dl_frac * 0.45,
                                    )
                                else:
                                    _emit(
                                        f"Downloading {spec['name']}...",
                                        f"{mb_done:.1f} MB downloaded",
                                        sub_frac=0.35,
                                    )
                os.replace(part_zip, cached_zip)
                _add_step(f"Downloaded {spec['name']} ({tag or asset_name})")
                return cached_zip
            except InterruptedError:
                try:
                    if os.path.isfile(part_zip):
                        os.remove(part_zip)
                except OSError:
                    pass
                raise
            except Exception as e:
                last_err = e
                try:
                    if os.path.isfile(part_zip):
                        os.remove(part_zip)
                except OSError:
                    pass
                continue

        _add_warning(
            f"{spec['name']}: auto-download unavailable ({last_err}). Grab manually from {spec['fallback_url']} and use local zip override."
        )
        return None

    def _extract_with_progress(pkg_zip, dest_dir, label):
        last_emit = [0.0]

        def _on_extract(done, total, fname):
            now = time.monotonic()
            if done >= total or (now - last_emit[0]) >= 0.2:
                last_emit[0] = now
                frac = min(1.0, done / max(1, total))
                _emit(
                    f'Extracting {label}...',
                    f'{os.path.basename(fname)} ({int(frac * 100)}%)',
                    sub_frac=0.60 + frac * 0.20,
                )

        extract_input_archive(pkg_zip, dest_dir, progress_cb=_on_extract, cancel_event=cancel_event)

    def _copy_with_progress(src_dir, dest_dir, label, ignore_names=None):
        _copytree_with_progress(
            src_dir,
            dest_dir,
            ignore_names=ignore_names,
            progress_cb=lambda idx, total, fn: _emit(
                f'Copying {label} to drive...',
                f'{idx}/{total} files ({fn})',
                sub_frac=0.80 + (idx / max(1, total)) * 0.19,
            ),
            cancel_event=cancel_event,
        )

    def _install_pkg(pkg_key, dest_subdir, override_key='', unwrap_root=True):
        spec = BUILDER_REPOS[pkg_key]
        pkg_zip = _obtain_pkg_zip(pkg_key, override_key=override_key)
        if not pkg_zip:
            return None
        dest_dir = os.path.join(drive_abs, dest_subdir) if dest_subdir else drive_abs
        os.makedirs(dest_dir, exist_ok=True)
        if not unwrap_root:
            _extract_with_progress(pkg_zip, dest_dir, spec['name'])
            return dest_dir
        stage = tempfile.mkdtemp(prefix=f'c360_pkg_{pkg_key}_')
        try:
            _extract_with_progress(pkg_zip, stage, spec['name'])
            src_dir = _unwrap_single_root(stage)
            _copy_with_progress(src_dir, dest_dir, spec['name'])
            return dest_dir
        finally:
            shutil.rmtree(stage, ignore_errors=True)

    def _install_exploit_pkg(pkg_key):
        spec = BUILDER_REPOS[pkg_key]
        pkg_zip = _obtain_pkg_zip(pkg_key, override_key='exploit')
        if not pkg_zip:
            return
        stage = tempfile.mkdtemp(prefix='c360_exp_')
        try:
            _extract_with_progress(pkg_zip, stage, spec['name'])
            named = _find_named_subdirs(stage, ('content', 'badupdatepayload'))
            content_dirs = [p for n, p in named if n == 'content']
            payload_dirs = [p for n, p in named if n == 'badupdatepayload']

            if content_dirs or payload_dirs:
                if content_dirs:
                    chosen_c = next((p for p in content_dirs if 'rock band blitz' in p.lower()), content_dirs[0])
                    _copy_with_progress(chosen_c, os.path.join(drive_abs, 'Content'), f"{spec['name']} Content")
                if payload_dirs:
                    chosen_p = next((p for p in payload_dirs if 'rock band blitz' in p.lower()), payload_dirs[0])
                    _copy_with_progress(chosen_p, os.path.join(drive_abs, 'BadUpdatePayload'), f"{spec['name']} Payload")
            else:
                unwrapped = _unwrap_single_root(stage)
                dest = drive_abs if pkg_key == 'abadavatar' else os.path.join(drive_abs, 'BadUpdatePayload')
                _copy_with_progress(unwrapped, dest, spec['name'])
        finally:
            shutil.rmtree(stage, ignore_errors=True)

    def _install_bootstrap_pkg(pkg_key):
        spec = BUILDER_REPOS[pkg_key]
        pkg_zip = _obtain_pkg_zip(pkg_key, override_key='bootstrap')
        if not pkg_zip:
            return
        stage = tempfile.mkdtemp(prefix='c360_boot_')
        payload_dest = os.path.join(drive_abs, 'BadUpdatePayload')
        os.makedirs(payload_dest, exist_ok=True)
        try:
            _extract_with_progress(pkg_zip, stage, spec['name'])
            named = _find_named_subdirs(stage, ('badupdatepayload',))
            src_dir = named[0][1] if named else _unwrap_single_root(stage)
            _copy_with_progress(src_dir, payload_dest, spec['name'], ignore_names=('launch.ini',))
            default_xex = os.path.join(payload_dest, 'default.xex')
            if not os.path.isfile(default_xex):
                xexs = _find_xex_files(payload_dest)
                preferred = next(
                    (x for x in xexs if any(k in os.path.basename(x).lower() for k in ('freemyxe', 'xeunshackle', 'default'))),
                    xexs[0] if xexs else None
                )
                if preferred:
                    shutil.copy2(os.path.join(payload_dest, preferred), default_xex)
        finally:
            shutil.rmtree(stage, ignore_errors=True)

    if exploit in ('abadavatar', 'badupdate'):
        _check_cancel()
        _begin_phase(f"Installing exploit ({BUILDER_REPOS[exploit]['name']})...")
        _install_exploit_pkg(exploit)

    if bootstrap in ('xeunshackle_max', 'xeunshackle', 'freemyxe'):
        _check_cancel()
        _begin_phase(f"Installing bootstrap ({BUILDER_REPOS[bootstrap]['name']})...")
        _install_bootstrap_pkg(bootstrap)
        if bootstrap in ('xeunshackle_max', 'xeunshackle'):
            # Write unattended XeUnshackleConfig.txt so ABadAvatar boots straight into
            # 360Central.xex without requiring the user to press < BACK on the dump screen.
            payload_dir = os.path.join(drive_abs, 'BadUpdatePayload')
            os.makedirs(payload_dir, exist_ok=True)
            cfg_path = os.path.join(payload_dir, 'XeUnshackleConfig.txt')
            cfg_text = (
                "AutoStartDelay=1.50\n"
                "PlayVideo=0\n"
                "ShowKeys=0\n"
                "VideoVolume=100\n"
            )
            with open(cfg_path, 'w', encoding='utf-8', newline='\r\n') as cf:
                cf.write(cfg_text)
            _add_step(
                "Configured BadUpdatePayload/XeUnshackleConfig.txt (AutoStartDelay=1.50, PlayVideo=0) "
                "for seamless hands-free boot into 360Central without pressing BACK"
            )

    dash_rel_dir = target.config.get('dashboard_path', 'Apps/360Central').strip('/') or 'Apps/360Central'
    dash_rel_win = dash_rel_dir.replace('/', '\\')
    central_xex_rel = f'{dash_rel_win}\\360Central.xex'
    central_installed = False
    if include_360central:
        _check_cancel()
        _begin_phase('Setting up 360Central Dashboard...')
        dash_override = (
            str(local_overrides.get('dashboard', '')).strip().strip('"').strip("'")
            or str(local_overrides.get('360central', '')).strip().strip('"').strip("'")
        )
        if dash_override and not os.path.isfile(dash_override):
            _add_warning(f'360Central Dashboard override file not found: {dash_override}')
        repo_dir = repo_root or os.path.dirname(os.path.abspath(__file__))
        src_root = _resolve_dashboard_source_root(repo_dir) or repo_dir
        dash_candidates = [
            dash_override,
            os.path.join(cache_root, '360Central-Xbox360-local.zip'),
            os.path.join(repo_dir, 'dist', '360Central-Xbox360.zip'),
            os.path.join(repo_dir, 'cache', 'packages', '360Central-Xbox360-local.zip'),
        ]
        chosen_dash_pkg = next((p for p in dash_candidates if p and os.path.isfile(p)), '')
        dash_dl_err = ''
        if not chosen_dash_pkg:
            # Check if a compiled 360Central-Xbox360.zip asset is published in GitHub Releases
            try:
                _emit(
                    'Downloading 360Central Dashboard...',
                    'Checking latest 360Central release on GitHub',
                    sub_frac=0.15,
                    log_line='Checking lukegoblin/360Central releases for 360Central-Xbox360.zip...',
                )
                dl_pkg, dl_tag = download_latest_dashboard_package(
                    cache_root,
                    cancel_event=cancel_event,
                    progress_cb=lambda msg, frac: _emit(
                        'Downloading 360Central Dashboard...',
                        msg,
                        sub_frac=0.2 + 0.55 * frac,
                        log_line=msg if frac <= 0.1 else None,
                    ),
                )
                if dl_pkg and os.path.isfile(dl_pkg):
                    chosen_dash_pkg = dl_pkg
                    _add_step(f'Downloaded 360Central Dashboard release ({dl_tag or os.path.basename(dl_pkg)})')
            except InterruptedError:
                raise
            except Exception as dl_exc:
                dash_dl_err = str(dl_exc)

        existing_dash_xex = target.resolve(dash_rel_dir, '360Central.xex')
        if not chosen_dash_pkg and os.path.isfile(existing_dash_xex):
            try:
                with open(existing_dash_xex, 'rb') as xf:
                    if xf.read(4) == b'XEX2':
                        central_installed = True
                        _add_step(f'Found existing 360Central Dashboard on drive ({dash_rel_dir}/360Central.xex)')
            except OSError:
                pass

        # Auto-compile 360Central.xex directly during Drive Build when xsdk or XDK is installed
        if not central_installed and not chosen_dash_pkg:
            tc = detect_xdk_toolchain(src_root, pkg_cache_dir=cache_root)
            if tc.get('can_build_locally'):
                tc_label = (
                    f"xsdk ({tc.get('xsdk_root', '')})"
                    if tc.get('toolchain_kind') in ('xsdk', 'xsdk-wsl')
                    else f"XDK ({tc.get('xedk_dir', '')})"
                )
                _emit(
                    'Compiling 360Central.xex for Xbox 360...',
                    f"Using {tc_label}",
                    sub_frac=0.25,
                    log_line=f"Compiling 360Central.xex via local {tc_label}...",
                )
                try:
                    c_res = compile_dashboard_package(
                        repo_root=src_root,
                        cache_root=cache_root,
                        configuration='Release',
                        consoles_json_path=consoles_json_path or os.path.join(src_root, 'shared', 'consoles.json'),
                        log_cb=lambda line: _emit(
                            'Compiling 360Central.xex for Xbox 360...',
                            line[:140],
                            sub_frac=0.55,
                            log_line=line,
                        ),
                        cancel_event=cancel_event,
                    )
                    if c_res.get('package_path') and os.path.isfile(c_res['package_path']):
                        chosen_dash_pkg = c_res['package_path']
                        _add_step(
                            f"Compiled 360Central.xex ({c_res.get('xex_size', 0):,} bytes"
                            + (', + 360CentralPlugin.xex' if c_res.get('plugin_bundled') else '')
                            + ')'
                        )
                except InterruptedError:
                    raise
                except Exception as exc:
                    _add_warning(f'360Central.xex auto-compile failed: {exc}')

        if central_installed:
            pass
        elif chosen_dash_pkg:
            try:
                dres = deploy_dashboard_package(
                    chosen_dash_pkg,
                    target,
                    consoles_json_path=consoles_json_path or os.path.join(src_root, 'shared', 'consoles.json'),
                    set_default_boot=False,
                    backup_launch_ini=False,
                )
                central_installed = True
                _add_step(
                    f"Installed 360Central Dashboard ({dres['files_count']} file(s) -> {dash_rel_dir}/)"
                )
            except Exception as exc:
                _add_warning(f'360Central Dashboard package install failed ({exc}).')
        else:
            os.makedirs(target.resolve(dash_rel_dir), exist_ok=True)
            cjson = consoles_json_path or os.path.join(src_root, 'shared', 'consoles.json')
            if os.path.isfile(cjson):
                shutil.copy2(cjson, target.resolve(dash_rel_dir, 'consoles.json'))
            themes_src = os.path.join(src_root, 'xbox360-dash', 'themes')
            if os.path.isdir(themes_src):
                themes_dst = target.resolve(dash_rel_dir, 'themes')
                os.makedirs(themes_dst, exist_ok=True)
                for tf in os.listdir(themes_src):
                    if tf.endswith('.json'):
                        shutil.copy2(os.path.join(themes_src, tf), os.path.join(themes_dst, tf))
            _add_step(
                f'Prepared {dash_rel_dir}/ config & themes'
            )
            tc_missing = detect_xdk_toolchain(src_root, pkg_cache_dir=cache_root)
            dl_note = f"download: {dash_dl_err}; " if dash_dl_err else ""
            _add_warning(
                f"360Central.xex could not be downloaded or compiled locally ({dl_note}{tc_missing.get('note', 'offline')}). "
                f"Connect to the internet so Drive Builder can auto-download 360Central-Xbox360.zip from GitHub Releases, "
                f"or select a prebuilt 360Central.xex / .zip override."
            )

    aurora_rel_dir = target.config.get('aurora_path', 'Apps/Aurora').strip('/')
    aurora_rel_win = aurora_rel_dir.replace('/', '\\')
    aurora_xex_rel = f'{aurora_rel_win}\\Aurora.xex'
    aurora_installed = False
    if include_aurora:
        _check_cancel()
        _begin_phase('Installing Aurora Dashboard...')
        ad = _install_pkg('aurora', aurora_rel_dir, 'aurora')
        if ad:
            xexs = _find_xex_files(ad)
            preferred = next((x for x in xexs if x.lower().endswith('aurora.xex')), xexs[0] if xexs else None)
            if preferred:
                aurora_xex_rel = f'{aurora_rel_win}\\' + preferred.replace('/', '\\')
                aurora_installed = True
                _add_step(f'Installed Aurora Dashboard ({aurora_xex_rel})')

    salvia_rel_dir = target.config.get('salvia_path', 'Apps/Salvia').strip('/')
    salvia_rel_win = salvia_rel_dir.replace('/', '\\')
    salvia_xex_rel = f'{salvia_rel_win}\\Salvia.xex'
    hidmouse_rel = ''
    salvia_bridge_mode = 'missing'
    salvia_installed = False
    if include_salvia:
        _check_cancel()
        _begin_phase('Installing Salvia 360 Retro Emulators...')
        sd = None
        want_direct_boot = (str(salvia_mode or 'direct_boot').strip().lower() == 'direct_boot')
        explicit_direct_ov = str(local_overrides.get('salvia_direct_boot', '')).strip().strip('"').strip("'")
        if explicit_direct_ov and not os.path.isfile(explicit_direct_ov):
            _add_warning(f'Salvia Direct-Boot override file not found: {explicit_direct_ov}')
        if want_direct_boot:
            # 1. Prefer explicit local Direct-Boot Salvia override or local packaged bridge ZIP
            direct_zip_candidates = [
                explicit_direct_ov,
                os.path.join(cache_root, 'Salvia-DirectBoot-Xbox360-local.zip'),
            ]
            chosen_direct_zip = next((p for p in direct_zip_candidates if p and os.path.isfile(p)), '')
            if chosen_direct_zip:
                stage = tempfile.mkdtemp(prefix='c360_pkg_salvia_db_')
                try:
                    _extract_with_progress(chosen_direct_zip, stage, 'Salvia 360 Direct-Boot')
                    src_dir = _unwrap_single_root(stage)
                    dest_dir = os.path.join(drive_abs, salvia_rel_dir)
                    os.makedirs(dest_dir, exist_ok=True)
                    _copy_with_progress(src_dir, dest_dir, 'Salvia 360 Direct-Boot')
                    sd = dest_dir
                    _add_step(
                        f'Installed Salvia 360 Direct-Boot package ({os.path.basename(chosen_direct_zip)})'
                    )
                finally:
                    shutil.rmtree(stage, ignore_errors=True)
            else:
                # 2. Try local salvia override (could already be a patched Direct-Boot zip) or upstream release
                sd = _install_pkg('salvia', salvia_rel_dir, 'salvia')
        else:
            sd = _install_pkg('salvia', salvia_rel_dir, 'salvia')

        if sd:
            salvia_installed = True
            xexs = _find_xex_files(sd)
            salvia_main = (
                next((x for x in xexs if 'salvia' in os.path.basename(x).lower()), None)
                or next((x for x in xexs if x.lower() == 'default.xex'), None)
                or next((x for x in xexs if os.path.basename(x).lower() == 'default.xex'), None)
            )
            salvia_main_abs = ''
            if salvia_main:
                salvia_xex_rel = f'{salvia_rel_win}\\' + salvia_main.replace('/', '\\')
                salvia_main_abs = os.path.join(sd, salvia_main)
            elif xexs:
                salvia_main_abs = os.path.join(sd, xexs[0])

            hm = next((x for x in xexs if 'hidmouse' in os.path.basename(x).lower()), None)
            if hm:
                hidmouse_rel = f'{salvia_rel_win}\\' + hm.replace('/', '\\')

            roms_rel_dir = target.config.get('roms_path', 'Apps/Salvia/roms').strip('/')
            root_roms = target.resolve(roms_rel_dir)
            os.makedirs(root_roms, exist_ok=True)
            for cand_name in ('Roms', 'roms'):
                nested_roms = os.path.join(sd, cand_name)
                if os.path.isdir(nested_roms):
                    try:
                        same_dir = os.path.samefile(nested_roms, root_roms)
                    except OSError:
                        same_dir = os.path.normcase(os.path.abspath(nested_roms)) == os.path.normcase(os.path.abspath(root_roms))
                    if not same_dir:
                        _copy_with_progress(nested_roms, root_roms, 'Salvia ROM folders')
                        shutil.rmtree(nested_roms, ignore_errors=True)
            for folder in salvia_console_folders:
                os.makedirs(target.resolve(roms_rel_dir, folder), exist_ok=True)

            # Ensure salvia.cfg points cleanly to game:\roms when ROMs live under Apps/Salvia/roms
            salvia_cfg_path = os.path.join(sd, 'salvia.cfg')
            if os.path.isfile(salvia_cfg_path) and roms_rel_dir.lower() == f'{salvia_rel_dir.lower()}/roms':
                try:
                    with open(salvia_cfg_path, 'r', encoding='utf-8', errors='replace') as scf:
                        scfg_text = scf.read()
                    updated_cfg = re.sub(
                        r'(?m)^roms_path\s*=\s*$',
                        'roms_path=game:\\roms',
                        scfg_text,
                    )
                    updated_cfg = re.sub(
                        r'(?m)^path_prefix\s*=\s*$',
                        'path_prefix=game:\\',
                        updated_cfg,
                    )
                    if updated_cfg != scfg_text:
                        _write_drive_text_file(salvia_cfg_path, updated_cfg)
                except OSError:
                    pass

            # Detect native Salvia 360 per-core .xex executables (xbox64.xex, Snes9x2010.xex, pcsxr-360.xex, etc.)
            # which natively support direct ROM boot via XGetLaunchData() with zero menu!
            _native_core_probes = {
                'xbox64.xex', 'snes9x2010.xex', 'snes9x.xex', 'nestopia.xex',
                'pcsxr-360.xex', 'genesis-plus-gx.xex', 'vba-next.xex', 'mgba.xex',
                'gambatte.xex', 'fbneo.xex', 'mame-2003-plus.xex', 'picodrive.xex',
            }
            xex_basenames_lo = {os.path.basename(x).lower() for x in xexs}
            has_native_cores = bool(xex_basenames_lo & _native_core_probes)

            # Inspect installed Salvia.xex for C360_SALVIA_DIRECT_BOOT_V1 marker and write salvia_bridge.json
            has_marker = bool(salvia_main_abs and scan_file_for_marker(salvia_main_abs, SALVIA_DIRECT_BOOT_MARKER))
            bridge_manifest_path = os.path.join(sd, 'salvia_bridge.json')
            existing_direct = False
            if os.path.isfile(bridge_manifest_path):
                try:
                    with open(bridge_manifest_path, 'r', encoding='utf-8') as bf:
                        existing_direct = bool(json.load(bf).get('direct_boot'))
                except Exception:
                    existing_direct = False

            direct_enabled = bool(has_native_cores or has_marker or existing_direct)
            salvia_bridge_mode = 'direct_boot' if direct_enabled else 'stock'
            bridge_payload = {
                'direct_boot': direct_enabled,
                'native_cores': has_native_cores,
                'bridge_version': 2 if has_native_cores else (1 if direct_enabled else 0),
                'protocol': 'salvia_native_cores_v2' if has_native_cores else 'salvia_handoff_v1',
                'signature': SALVIA_DIRECT_BOOT_MARKER.decode('ascii') if has_marker else '',
                'requested_mode': 'direct_boot' if want_direct_boot else 'stock',
            }
            _write_drive_text_file(bridge_manifest_path, json.dumps(bridge_payload, indent=2) + '\n')

            if direct_enabled:
                _add_step(
                    'Configured Apps/Salvia with Direct-Boot enabled (native Salvia core .xex launch — zero-menu ROM boot)'
                    if has_native_cores
                    else 'Configured Apps/Salvia with Direct-Boot Handoff enabled (zero-menu ROM launch + auto-return to 360Central)'
                )
            else:
                _add_step(
                    'Configured Apps/Salvia (Salvia 360) with system/, saves/, states/, cheats/, plugins/, and 40 roms/<console>/ folders'
                )

    xexmenu_xex_rel = 'Homebrew\\XeXMenu\\default.xex'
    if include_xexmenu:
        _check_cancel()
        _begin_phase('Installing XeXMenu 1.2...')
        xex_arc = _obtain_pkg_zip('xexmenu', override_key='xexmenu')
        if xex_arc:
            stage = tempfile.mkdtemp(prefix='c360_pkg_xexmenu_')
            try:
                _extract_with_progress(xex_arc, stage, 'XeXMenu 1.2')
                content_dirs = [p for n, p in _find_named_subdirs(stage, ('content',)) if n == 'content']
                xexs = _find_xex_files(stage)
                if content_dirs:
                    _copy_with_progress(content_dirs[0], os.path.join(drive_abs, 'Content'), 'XeXMenu 1.2 (LIVE)')
                    _add_step('Installed XeXMenu 1.2 LIVE package into Content/0000000000000000/C0DE9999/00080000/')
                if xexs:
                    xex_dest = os.path.join(drive_abs, 'Homebrew', 'XeXMenu')
                    os.makedirs(xex_dest, exist_ok=True)
                    src_dir = _unwrap_single_root(stage)
                    _copy_with_progress(src_dir, xex_dest, 'XeXMenu 1.2')
                    dest_xexs = _find_xex_files(xex_dest)
                    if dest_xexs:
                        xexmenu_xex_rel = 'Homebrew\\XeXMenu\\' + dest_xexs[0].replace('/', '\\')
                    _add_step(f'Installed XeXMenu 1.2 into Homebrew/XeXMenu ({xexmenu_xex_rel})')
                elif not content_dirs:
                    xex_dest = os.path.join(drive_abs, 'Homebrew', 'XeXMenu')
                    os.makedirs(xex_dest, exist_ok=True)
                    _copy_with_progress(_unwrap_single_root(stage), xex_dest, 'XeXMenu 1.2')
                    _add_step('Installed XeXMenu 1.2 into Homebrew/XeXMenu')
            finally:
                shutil.rmtree(stage, ignore_errors=True)

    if include_nandflasher:
        _check_cancel()
        _begin_phase('Installing Simple 360 NAND Flasher...')
        nf_dir = _install_pkg('nandflasher', 'Homebrew/Simple360NANDFlasher', 'nandflasher')
        if nf_dir:
            _add_step('Installed Simple 360 NAND Flasher into Homebrew/Simple360NANDFlasher')

    custom_hb = str(local_overrides.get('custom_homebrew', '')).strip().strip('"').strip("'")
    if custom_hb:
        _check_cancel()
        _begin_phase('Installing custom homebrew package...')
        if os.path.isfile(custom_hb):
            hb_name = sanitize_folder_name(Path(custom_hb).stem)
            _extract_with_progress(custom_hb, target.resolve('Homebrew', hb_name), f'Homebrew/{hb_name}')
            _add_step(f'Installed custom homebrew into Homebrew/{hb_name}')
        else:
            _add_warning(f'Custom homebrew file not found: {custom_hb}')

    sys_upd = str(local_overrides.get('system_update', '')).strip().strip('"').strip("'")
    if sys_upd:
        _check_cancel()
        _begin_phase('Extracting $SystemUpdate package...')
        if os.path.isfile(sys_upd):
            _extract_with_progress(sys_upd, os.path.join(drive_abs, '$SystemUpdate'), '$SystemUpdate')
            _add_step('Extracted 2.0.17559.0 $SystemUpdate to drive root')
        else:
            _add_warning(f'$SystemUpdate file not found: {sys_upd}')

    effective_boot = default_boot if default_boot in ('360central', 'aurora', 'salvia', 'xexmenu') else '360central'
    if effective_boot == '360central' and not central_installed and aurora_installed:
        effective_boot = 'aurora'
    default_xex = {
        '360central': central_xex_rel,
        'aurora': aurora_xex_rel,
        'salvia': salvia_xex_rel,
        'xexmenu': xexmenu_xex_rel,
    }.get(effective_boot, central_xex_rel)
    target.config['default_dashboard'] = effective_boot
    target.save_txbm()

    if preconfig_pc_ip and str(preconfig_pc_ip).strip() not in ('', '0.0.0.0', '127.0.0.1'):
        pc_ip = str(preconfig_pc_ip).strip()
        dash_abs = os.path.join(drive_abs, dash_rel_dir.replace('\\', '/'))
        os.makedirs(dash_abs, exist_ok=True)
        stream_cfg_path = os.path.join(dash_abs, 'stream_config.json')
        stream_cfg_obj = {
            'schema_version': 1,
            'audio_enabled': False,
            'video_enabled': False,
            'audio_surround': True,
            'hdmi_audio_enabled': True,
            'guide_home_branding': True,
            'target_ip': pc_ip,
            'audio_port': 36002,
            'video_port': 36003,
            'video_fps': 30,
            'video_width': 640,
            'video_height': 360,
        }
        if os.path.isfile(stream_cfg_path):
            try:
                with open(stream_cfg_path, 'r', encoding='utf-8') as sf:
                    existing_sc = json.load(sf)
                if isinstance(existing_sc, dict):
                    stream_cfg_obj.update(existing_sc)
                    stream_cfg_obj['target_ip'] = pc_ip
            except Exception:
                pass
        _write_drive_text_file(stream_cfg_path, json.dumps(stream_cfg_obj, indent=2) + '\n')

        dash_cfg_path = os.path.join(dash_abs, 'dashboard.json')
        dash_cfg_obj = {
            'schema_version': 1,
            'dashboard_name': '360Central',
            'theme': '360central-dark',
            'default_view': 'all',
            'layout_mode': 'coverflow',
            'sort_mode': 'title',
            'auto_scrape_covers': True,
            'ftp_enabled': True,
            'ftp_port': 21,
            'ftp_user': 'xboxftp',
            'ftp_pass': 'xboxftp',
            'fan_manual_override': False,
            'fan_target_cpu_c': 75,
            'fan_target_gpu_c': 75,
            'fan_target_edram_c': 75,
            'companion': {
                'enabled': True,
                'host': pc_ip,
                'port': int(preconfig_companion_port or 36001),
                'pair_token': str(preconfig_companion_token or ''),
            },
        }
        if os.path.isfile(dash_cfg_path):
            try:
                with open(dash_cfg_path, 'r', encoding='utf-8') as df:
                    existing_dc = json.load(df)
                if isinstance(existing_dc, dict):
                    dash_cfg_obj.update(existing_dc)
                    comp_d = dash_cfg_obj.get('companion') if isinstance(dash_cfg_obj.get('companion'), dict) else {}
                    comp_d['enabled'] = True
                    comp_d['host'] = pc_ip
                    comp_d['port'] = int(preconfig_companion_port or 36001)
                    if preconfig_companion_token:
                        comp_d['pair_token'] = str(preconfig_companion_token)
                    dash_cfg_obj['companion'] = comp_d
            except Exception:
                pass
        _write_drive_text_file(dash_cfg_path, json.dumps(dash_cfg_obj, indent=2) + '\n')
        _add_step(f'Pre-configured connection to this PC/Mac ({pc_ip}) in Apps/360Central/stream_config.json & dashboard.json')

    if sync_covers and assets_cache_dir and os.path.isdir(assets_cache_dir):
        _check_cancel()
        _begin_phase('Syncing cover art cache to drive...')
        cov_res = sync_covers_to_target(
            target,
            assets_cache_dir,
            progress_cb=lambda idx, total, fn: _emit(
                'Syncing cover art cache to drive...',
                f'{idx}/{total} covers ({fn})',
                sub_frac=idx / max(1, total),
            ),
            cancel_event=cancel_event,
        )
        _add_step(
            f"Synced {cov_res['copied']} cover asset(s) to {cov_res['dest_rel']}/ ({cov_res['skipped']} already up-to-date)"
        )

    _check_cancel()
    _begin_phase('Writing launch.ini configuration...')
    plugin_rel_disk = os.path.join(drive_abs, dash_rel_dir, '360CentralPlugin.xex')
    plugin2_line = (
        f"plugin2 = Usb:\\{dash_rel_win}\\360CentralPlugin.xex"
        if os.path.isfile(plugin_rel_disk)
        else f"; plugin2 = Usb:\\{dash_rel_win}\\360CentralPlugin.xex"
    )
    launch_lines = [
        "[Paths]",
        f"Default = Usb:\\{default_xex}",
        "",
        "[Plugins]",
        f"plugin1 = Usb:\\{hidmouse_rel}" if hidmouse_rel else f"; plugin1 = Usb:\\{salvia_rel_win}\\plugins\\hidmouse.xex",
        plugin2_line,
        "",
        "[Settings]",
        "; Perfected Xbox Live anti-ban protection (livestrong=false enables online covers & LiNK)",
        "liveblock = true",
        "livestrong = false",
        "noupdater = true",
        "signnotice = true",
        "xhttp = true",
        "; Full Aurora / DashLaunch game & content patches",
        "contpatch = true",
        "xblapatch = true",
        "licpatch = true",
        "fakelive = false",
        "pingpatch = true",
        "sockpatch = true",
        "autoswap = true",
        "devlink = false",
        "nxemini = true",
        "fatalfreeze = false",
        "fatalreboot = true",
        "",
    ]
    _write_drive_text_file(os.path.join(drive_abs, 'launch.ini'), '\n'.join(launch_lines))
    _add_step(f'Wrote launch.ini (Default = Usb:\\{default_xex})')

    return {
        'success': True,
        'drive_root': drive_abs,
        'default_boot': effective_boot,
        'central_installed': central_installed,
        'aurora_installed': aurora_installed,
        'salvia_bridge_mode': salvia_bridge_mode,
        'steps': steps_log,
        'warnings': warnings,
    }


def install_xbox_og_compatibility(target, compat_zip_path, fixer_zip_path=''):
    """Deploy hacked Original Xbox compatibility files (to /HddX/Compatibility on FTP or staged locally) and optional HddCompatPartitionFixer."""
    steps = []
    temp_dir = tempfile.mkdtemp(prefix='c360_ogcompat_')
    try:
        cleaned_compat = str(compat_zip_path or '').strip().strip('"').strip("'")
        cleaned_fixer = str(fixer_zip_path or '').strip().strip('"').strip("'")
        if not cleaned_compat and not cleaned_fixer:
            raise ValueError('Provide an Xbox OG Compatibility .zip or HddCompatPartitionFixer .zip.')

        if cleaned_compat:
            if not os.path.isfile(cleaned_compat):
                raise FileNotFoundError(f'Compatibility archive not found: {cleaned_compat}')
            c_dir = os.path.join(temp_dir, 'compat')
            extract_input_archive(cleaned_compat, c_dir)
            inner = os.path.join(c_dir, 'Compatibility')
            src_compat = inner if os.path.isdir(inner) else c_dir

            if isinstance(target, FTPTarget):
                status = target.check_og_compat_status()
                if not status['hddx_detected']:
                    raise RuntimeError(
                        'HddX partition not found on console. Stage and run HddCompatPartitionFixer on the Xbox 360 first, reboot, then retry.'
                    )
                target.copy_directory(src_compat, 'Compatibility', device_override=status['hddx_device'])
                steps.append(f"Installed Xbox OG compatibility files to /{status['hddx_device']}/Compatibility")
            else:
                target.copy_directory(src_compat, 'Compatibility')
                steps.append('Staged Xbox OG compatibility files to Compatibility/ (copy to HddX:\\Compatibility via Aurora File Manager)')

        if cleaned_fixer:
            if not os.path.isfile(cleaned_fixer):
                raise FileNotFoundError(f'Partition fixer archive not found: {cleaned_fixer}')
            f_dir = os.path.join(temp_dir, 'fixer')
            extract_input_archive(cleaned_fixer, f_dir)
            dest_rel = f"{target.config.get('homebrew_path', 'Homebrew').strip('/')}/HddCompatPartitionFixer"
            target.copy_directory(f_dir, dest_rel)
            steps.append(f'Staged HddCompatPartitionFixer in {dest_rel} — launch it once on the 360 to create the 256MB HddX partition')

        return {'success': True, 'steps': steps}
    finally:
        shutil.rmtree(temp_dir, ignore_errors=True)


def clean_system_updates_local(target):
    """Remove leftover $SystemUpdate folders (and macOS ._* / .DS_Store dotfiles) from a local/USB drive."""
    removed = []
    for key in ('xbox_og_path', 'xbox360_games_path', 'homebrew_path', 'emulators_path'):
        rel = target.config.get(key)
        if not rel:
            continue
        base = target.resolve(rel)
        if not os.path.isdir(base):
            continue
        for root_d, dirs, _ in os.walk(base):
            for d in list(dirs):
                if d.lower() == '$systemupdate':
                    full = os.path.join(root_d, d)
                    shutil.rmtree(full, ignore_errors=True)
                    removed.append(os.path.relpath(full, target.root_path).replace('\\', '/'))
                    dirs.remove(d)

    if platform.system() == 'Darwin':
        if os.path.isfile('/usr/sbin/dot_clean'):
            subprocess.run(['/usr/sbin/dot_clean', '-m', target.root_path], check=False, capture_output=True)
        for key in (
            'content_path', 'xbox360_games_path', 'xbox_og_path', 'roms_path',
            'apps_path', 'aurora_path', 'salvia_path', 'badupdate_path',
            'emulators_path', 'homebrew_path', 'downloads_path',
        ):
            rel = target.config.get(key)
            if not rel:
                continue
            base = target.resolve(rel)
            if not os.path.isdir(base):
                continue
            for root_d, _, files in os.walk(base):
                for fn in files:
                    if _is_ignorable_dotfile(fn):
                        full = os.path.join(root_d, fn)
                        try:
                            os.remove(full)
                            removed.append(os.path.relpath(full, target.root_path).replace('\\', '/'))
                        except OSError:
                            pass
    return removed


# ============ 360Central Native Xbox 360 Dashboard (XDK Toolchain & Deploy) ============

def _resolve_dashboard_source_root(repo_root=''):
    """Locate the directory containing xbox360-dash/360CentralDash.vcxproj and build_xex.ps1
    (works both from a source checkout and from a frozen 360Central.exe bundle)."""
    candidates = []
    if repo_root:
        candidates.append(os.path.abspath(repo_root))
    meipass = getattr(sys, '_MEIPASS', '')
    if meipass:
        candidates.append(os.path.abspath(meipass))
    candidates.append(os.path.dirname(os.path.abspath(__file__)))
    if getattr(sys, 'frozen', False):
        candidates.append(os.path.dirname(os.path.abspath(sys.executable)))
    seen = set()
    for cand in candidates:
        norm = os.path.normcase(os.path.abspath(cand))
        if norm in seen:
            continue
        seen.add(norm)
        dash_dir = os.path.join(cand, 'xbox360-dash')
        if (
            os.path.isfile(os.path.join(dash_dir, '360CentralDash.vcxproj'))
            and os.path.isfile(os.path.join(dash_dir, 'scripts', 'build_xex.ps1'))
        ):
            return os.path.abspath(cand)
    return ''


def _detect_xsdk_environment(plat):
    """Detect open-source xenosworks/xsdk installation (native Linux or Windows WSL2)."""
    xsdk_root = ''
    xsdk_toolchain = ''
    mode = ''

    if plat == 'Linux':
        r_cand = os.path.expanduser(os.environ.get('XSDK_ROOT', '~/xsdk').strip() or '~/xsdk')
        t_cand = os.path.expanduser(os.environ.get('XSDK_TOOLCHAIN', '~/xsdk-gcc').strip() or '~/xsdk-gcc')
        if (
            os.path.isfile(os.path.join(r_cand, 'cmake', 'xsdk.cmake'))
            and os.path.isfile(os.path.join(r_cand, 'build', 'libxsdk.a'))
            and os.path.isfile(os.path.join(t_cand, 'bin', 'powerpc-xsdk-elf-g++'))
        ):
            xsdk_root = os.path.abspath(r_cand)
            xsdk_toolchain = os.path.abspath(t_cand)
            mode = 'xsdk'
    elif plat == 'Windows':
        wsl_bin = shutil.which('wsl.exe') or shutil.which('wsl')
        if wsl_bin:
            probe_cmd = (
                'R="${XSDK_ROOT:-$HOME/xsdk}"; '
                'T="${XSDK_TOOLCHAIN:-$HOME/xsdk-gcc}"; '
                'if [ -f "$R/cmake/xsdk.cmake" ] && [ -f "$R/build/libxsdk.a" ] && [ -x "$T/bin/powerpc-xsdk-elf-g++" ]; '
                'then printf "%s|%s" "$R" "$T"; fi'
            )
            try:
                proc = subprocess.run(
                    [wsl_bin, '--exec', 'bash', '-lc', probe_cmd],
                    capture_output=True,
                    text=True,
                    timeout=4,
                    **_win_no_window_kwargs(),
                )
                out = (proc.stdout or '').strip()
                if proc.returncode == 0 and '|' in out:
                    r_val, t_val = out.split('|', 1)
                    if r_val and t_val:
                        xsdk_root = r_val.strip()
                        xsdk_toolchain = t_val.strip()
                        mode = 'xsdk-wsl'
            except Exception:
                pass

    return mode, xsdk_root, xsdk_toolchain


def detect_xdk_toolchain(repo_root, pkg_cache_dir=''):
    """Inspect host OS for open-source xenosworks/xsdk (Linux or Windows WSL2),
    Microsoft Xbox 360 SDK (XDK) + VS2010 MSBuild v4.0,
    and any locally built 360Central-Xbox360.zip dashboard package.

    Never bundles or redistributes proprietary Microsoft SDK files.
    """
    plat = platform.system()
    repo_abs = os.path.abspath(repo_root) if repo_root else ''
    src_root = _resolve_dashboard_source_root(repo_abs)
    dash_dir = os.path.join(src_root, 'xbox360-dash') if src_root else ''
    vcxproj_path = os.path.join(dash_dir, '360CentralDash.vcxproj') if dash_dir else ''
    build_script = os.path.join(dash_dir, 'scripts', 'build_xex.ps1') if dash_dir else ''
    xsdk_build_script = os.path.join(dash_dir, 'scripts', 'build_xsdk.sh') if dash_dir else ''
    cmake_lists = os.path.join(dash_dir, 'CMakeLists.txt') if dash_dir else ''
    has_source = bool(src_root and os.path.isfile(vcxproj_path) and os.path.isfile(build_script))
    has_xsdk_source = bool(src_root and os.path.isfile(cmake_lists) and os.path.isfile(xsdk_build_script))

    xsdk_mode, xsdk_root, xsdk_toolchain = _detect_xsdk_environment(plat)

    xedk_dir = ''
    has_imagexex = False
    msbuild_path = ''
    has_xbox_props = False
    missing = []

    if plat == 'Windows':
        xedk_candidates = []
        env_xedk = os.environ.get('XEDK', '').strip().strip('"')
        if env_xedk:
            xedk_candidates.append(env_xedk)
        xedk_candidates.extend([
            r'C:\Program Files (x86)\Microsoft Xbox 360 SDK',
            r'C:\Program Files\Microsoft Xbox 360 SDK',
        ])
        for cand in xedk_candidates:
            if cand and os.path.isfile(os.path.join(cand, 'include', 'xbox', 'xtl.h')):
                xedk_dir = os.path.abspath(cand)
                break
        if xedk_dir:
            has_imagexex = os.path.isfile(os.path.join(xedk_dir, 'bin', 'win32', 'imagexex.exe'))
            if not has_imagexex:
                missing.append('imagexex.exe inside %XEDK%\\bin\\win32')
        elif not xsdk_mode:
            missing.append('xsdk (WSL2 ~/xsdk + ~/xsdk-gcc) or Microsoft XDK (%XEDK%)')

        for cand in (
            r'C:\Windows\Microsoft.NET\Framework\v4.0.30319\MSBuild.exe',
            r'C:\Windows\Microsoft.NET\Framework64\v4.0.30319\MSBuild.exe',
        ):
            if os.path.isfile(cand):
                msbuild_path = cand
                break
        if not msbuild_path and not xsdk_mode:
            missing.append('.NET 4.0 / VS2010 MSBuild.exe')

        xbox_props = r'C:\Program Files (x86)\MSBuild\Microsoft.Cpp\v4.0\Platforms\Xbox 360\Microsoft.Cpp.Xbox 360.default.props'
        has_xbox_props = os.path.isfile(xbox_props)
        if not has_xbox_props and not xsdk_mode and xedk_dir:
            missing.append('VS2010 Xbox 360 MSBuild platform props (install XDK VS2010 integration)')

        if not has_source:
            missing.append('xbox360-dash/ source tree')
    elif plat == 'Linux':
        if not xsdk_mode:
            missing.append('xenosworks/xsdk at ~/xsdk and ~/xsdk-gcc (see xbox360-dash/BUILD.md)')
        if not has_xsdk_source:
            missing.append('xbox360-dash/CMakeLists.txt')
    else:
        missing.append('Prebuilt 360Central-Xbox360.zip auto-downloads from GitHub Releases on macOS (local compile uses Linux/WSL2 xsdk or Windows XDK)')

    # Look for existing local dashboard package
    pkg_candidates = []
    if pkg_cache_dir:
        pkg_candidates.append(os.path.join(pkg_cache_dir, '360Central-Xbox360-local.zip'))
    if repo_abs:
        pkg_candidates.append(os.path.join(repo_abs, 'dist', '360Central-Xbox360.zip'))
        pkg_candidates.append(os.path.join(repo_abs, 'cache', 'packages', '360Central-Xbox360-local.zip'))

    local_pkg = ''
    local_pkg_size = 0
    local_pkg_mtime = 0.0
    for cand in pkg_candidates:
        if cand and os.path.isfile(cand):
            st = os.stat(cand)
            if st.st_mtime >= local_pkg_mtime:
                local_pkg = os.path.abspath(cand)
                local_pkg_size = st.st_size
                local_pkg_mtime = st.st_mtime

    can_build_xsdk = bool(xsdk_mode and has_xsdk_source)
    can_build_xdk = bool(plat == 'Windows' and xedk_dir and msbuild_path and has_source)
    can_build = can_build_xsdk or can_build_xdk
    toolchain_kind = xsdk_mode if can_build_xsdk else ('xdk' if can_build_xdk else 'none')

    if toolchain_kind == 'xsdk':
        note = f'Ready to compile clean-room 360Central.xex using open-source xsdk ({xsdk_root}).'
    elif toolchain_kind == 'xsdk-wsl':
        note = f'Ready to compile clean-room 360Central.xex using open-source xsdk via WSL2 ({xsdk_root}).'
    elif toolchain_kind == 'xdk':
        note = f'Ready to compile 360Central.xex using XDK at {xedk_dir}.'
        if not has_xbox_props:
            note += ' (Warning: VS2010 Xbox 360 MSBuild props were not found in default Program Files path.)'
    else:
        note = (
            'No local compiler needed — Drive Builder automatically downloads the prebuilt open-source xsdk '
            '360Central-Xbox360.zip from GitHub Releases. To build locally from source, install xenosworks/xsdk '
            '(Linux/WSL2) or VS2010 + XDK (see xbox360-dash/BUILD.md).'
        )

    return {
        'platform': plat,
        'toolchain_kind': toolchain_kind,
        'can_build_locally': can_build,
        'xsdk_root': xsdk_root,
        'xsdk_toolchain': xsdk_toolchain,
        'xedk_dir': xedk_dir,
        'has_imagexex': has_imagexex,
        'msbuild_path': msbuild_path,
        'has_xbox_props': has_xbox_props,
        'has_source': has_source or has_xsdk_source,
        'source_root': src_root,
        'build_script': xsdk_build_script if can_build_xsdk else (build_script if has_source else ''),
        'local_package_path': local_pkg,
        'local_package_size': local_pkg_size,
        'local_package_mtime': local_pkg_mtime,
        'missing_requirements': missing,
        'note': note,
    }


def download_latest_dashboard_package(cache_dir, cancel_event=None, progress_cb=None):
    """Download and cache the latest clean-room xsdk 360Central-Xbox360.zip from GitHub Releases,
    verifying it is a valid ZIP containing an XEX2 360Central.xex binary.
    Falls back to GitHub's zero-rate-limit /releases/latest/download/ redirect if the API is rate-limited.
    """
    os.makedirs(cache_dir, exist_ok=True)
    direct_fallback = [
        (
            'https://github.com/lukegoblin/360Central/releases/latest/download/360Central-Xbox360.zip',
            '360Central-Xbox360.zip',
            'latest',
        ),
        (
            'https://github.com/lukegoblin/360Central/releases/download/0.0.21/360Central-Xbox360.zip',
            '360Central-Xbox360.zip',
            '0.0.21',
        ),
    ]
    d_url, d_name, d_tag = _fetch_latest_github_asset(
        ['lukegoblin/360Central', 'lukegoblin/360Central@0.0.21'],
        asset_hint='360central-xbox360',
        direct_urls=direct_fallback,
        require_hint=True,
    )
    cached_dash = os.path.join(cache_dir, sanitize_folder_name(f'360central_{d_tag}_{d_name}'))

    def _is_valid_dash_zip(zpath):
        if not os.path.isfile(zpath) or os.path.getsize(zpath) < 1024:
            return False
        try:
            with zipfile.ZipFile(zpath, 'r') as zf:
                for info in zf.infolist():
                    if info.filename.lower().endswith('360central.xex'):
                        with zf.open(info, 'r') as xf:
                            if xf.read(4) == b'XEX2':
                                return True
        except Exception:
            return False
        return False

    if d_tag != 'latest' and _is_valid_dash_zip(cached_dash):
        return cached_dash, d_tag

    part_dash = cached_dash + '.part'
    if progress_cb:
        progress_cb(f'Downloading {d_name} ({d_tag or "latest"})...', 0.05)
    try:
        with requests.get(d_url, stream=True, timeout=(15, 60), headers={'User-Agent': '360Central/1.0'}) as resp:
            resp.raise_for_status()
            total = int(resp.headers.get('Content-Length') or 0)
            got = 0
            with open(part_dash, 'wb') as out_f:
                for chunk in resp.iter_content(chunk_size=65536):
                    if cancel_event and cancel_event.is_set():
                        raise InterruptedError('Cancelled by user.')
                    if chunk:
                        out_f.write(chunk)
                        got += len(chunk)
                        if progress_cb and total > 0:
                            progress_cb(f'Downloading {d_name} ({got // 1024:,} KB / {total // 1024:,} KB)', min(0.95, got / total))
        if not _is_valid_dash_zip(part_dash):
            raise ValueError(f'Downloaded {d_name} did not contain a valid XEX2 360Central.xex')
        os.replace(part_dash, cached_dash)
    except BaseException:
        try:
            if os.path.isfile(part_dash):
                os.remove(part_dash)
        except OSError:
            pass
        raise

    if progress_cb:
        progress_cb(f'Downloaded {d_name} ({d_tag or "latest"})', 1.0)
    return cached_dash, d_tag


def _package_compiled_dashboard_zip(
    xex_path,
    out_zip,
    source_root,
    plugin_xex_path='',
    consoles_json_path='',
    dist_copy='',
):
    """Validate compiled 360Central.xex (XEX2) and assemble Apps/360Central/ ZIP in pure Python."""
    if not xex_path or not os.path.isfile(xex_path):
        raise FileNotFoundError(f'Compiled 360Central.xex not found: {xex_path}')
    xex_size = os.path.getsize(xex_path)
    with open(xex_path, 'rb') as xf:
        hdr = xf.read(min(xex_size, 65536))
    if hdr[:4] != b'XEX2':
        raise ValueError(f'Compiled executable has invalid XEX2 header: {xex_path}')
    xex_meta = parse_xex2_bytes(hdr) or {}

    plugin_bundled = False
    if plugin_xex_path and os.path.isfile(plugin_xex_path):
        with open(plugin_xex_path, 'rb') as pf:
            if pf.read(4) == b'XEX2':
                plugin_bundled = True

    cjson = consoles_json_path or os.path.join(source_root, 'shared', 'consoles.json')
    if not os.path.isfile(cjson):
        meipass = getattr(sys, '_MEIPASS', '')
        if meipass and os.path.isfile(os.path.join(meipass, 'shared', 'consoles.json')):
            cjson = os.path.join(meipass, 'shared', 'consoles.json')

    dash_cfg = {
        'schema_version': 1,
        'dashboard_name': '360Central',
        'dashboard_version': '0.0.21',
        'title_id': xex_meta.get('title_id') or '360C0001',
        'built_at_utc': time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime()),
        'theme': '360central-dark',
        'default_view': 'all',
        'layout_mode': 'coverflow',
        'auto_scrape_covers': True,
        'ftp_enabled': True,
        'custom_scan_paths': [],
        'custom_categories': [],
        'salvia_handoff_path': 'Apps/Salvia/salvia_handoff.json',
        'companion': {'enabled': True, 'host': '', 'port': 36001, 'pair_token': ''},
        'storage_scan_roots': ['Usb0:', 'Usb1:', 'Hdd1:'],
    }
    stream_cfg = {
        'schema_version': 1,
        'audio_enabled': False,
        'video_enabled': False,
        'audio_surround': True,
        'hdmi_audio_enabled': True,
        'guide_home_branding': True,
        'target_ip': '',
        'audio_port': 36002,
        'video_port': 36003,
        'video_fps': 30,
        'video_width': 640,
        'video_height': 360,
    }

    out_abs = os.path.abspath(out_zip)
    os.makedirs(os.path.dirname(out_abs), exist_ok=True)
    tmp_zip = out_abs + '.part'
    themes_dir = os.path.join(source_root, 'xbox360-dash', 'themes')
    with zipfile.ZipFile(tmp_zip, 'w', compression=zipfile.ZIP_DEFLATED) as zf:
        zf.write(xex_path, arcname='Apps/360Central/360Central.xex')
        if plugin_bundled:
            zf.write(plugin_xex_path, arcname='Apps/360Central/360CentralPlugin.xex')
        if cjson and os.path.isfile(cjson):
            zf.write(cjson, arcname='Apps/360Central/consoles.json')
        zf.writestr('Apps/360Central/dashboard.json', (json.dumps(dash_cfg, indent=2) + '\n').encode('utf-8'))
        zf.writestr('Apps/360Central/stream_config.json', (json.dumps(stream_cfg, indent=2) + '\n').encode('utf-8'))
        if os.path.isdir(themes_dir):
            for fn in sorted(os.listdir(themes_dir)):
                if fn.lower().endswith('.json'):
                    full_t = os.path.join(themes_dir, fn)
                    if os.path.isfile(full_t):
                        zf.write(full_t, arcname=f'Apps/360Central/themes/{fn}')
    os.replace(tmp_zip, out_abs)

    if dist_copy:
        try:
            dist_abs = os.path.abspath(dist_copy)
            os.makedirs(os.path.dirname(dist_abs), exist_ok=True)
            if os.path.normcase(dist_abs) != os.path.normcase(out_abs):
                shutil.copy2(out_abs, dist_abs)
        except OSError:
            pass

    return {
        'package_path': out_abs,
        'xex_size': xex_size,
        'title_id': xex_meta.get('title_id') or '360C0001',
        'plugin_bundled': plugin_bundled,
    }


def _win_path_to_wsl(path_str):
    abs_p = os.path.abspath(path_str)
    drive, rest = os.path.splitdrive(abs_p)
    if drive and len(drive) >= 1:
        return f"/mnt/{drive[0].lower()}{rest.replace(chr(92), '/')}"
    return abs_p.replace('\\', '/')


def compile_dashboard_package(
    repo_root,
    cache_root,
    configuration='Release',
    xedk_dir='',
    consoles_json_path='',
    log_cb=None,
    cancel_event=None,
):
    """Compile 360Central.xex via open-source xsdk (Linux or Windows WSL2) or local VS2010 + XDK
    and package Apps/360Central/ into cache_root/360Central-Xbox360-local.zip.
    Works from both source checkouts and frozen desktop bundles without needing system Python.
    """
    tc = detect_xdk_toolchain(repo_root, pkg_cache_dir=cache_root)
    if not tc['has_source']:
        raise RuntimeError('xbox360-dash/ source project was not found.')
    if not tc['can_build_locally'] and not xedk_dir:
        raise RuntimeError(tc['note'])

    use_xsdk = (tc.get('toolchain_kind') in ('xsdk', 'xsdk-wsl')) and not xedk_dir

    src_root = tc['source_root']
    work_root = src_root
    meipass = getattr(sys, '_MEIPASS', '')
    in_frozen_meipass = bool(meipass and is_within_dir(src_root, meipass, allow_equal=True))
    if in_frozen_meipass:
        work_root = os.path.join(cache_root, '_dash_build_src')
        for sub in ('xbox360-dash', 'xbox360-plugin', 'shared'):
            src_sub = os.path.join(src_root, sub)
            dst_sub = os.path.join(work_root, sub)
            if os.path.isdir(src_sub):
                shutil.copytree(src_sub, dst_sub, dirs_exist_ok=True)

    if use_xsdk:
        xsdk_root = tc.get('xsdk_root', '')
        xsdk_tc = tc.get('xsdk_toolchain', '')
        if tc.get('toolchain_kind') == 'xsdk-wsl':
            wsl_bin = shutil.which('wsl.exe') or shutil.which('wsl') or 'wsl.exe'
            wsl_script = _win_path_to_wsl(os.path.join(work_root, 'xbox360-dash', 'scripts', 'build_xsdk.sh'))
            wsl_build_dir = _win_path_to_wsl(os.path.join(work_root, 'xbox360-dash', 'build-xsdk'))
            bash_line = (
                f'PATH="{xsdk_tc}/bin:$PATH" bash "{wsl_script}" '
                f'--xsdk-root "{xsdk_root}" --xsdk-toolchain "{xsdk_tc}" '
                f'--build-dir "{wsl_build_dir}" --skip-package'
            )
            cmd = [wsl_bin, '--exec', 'bash', '-lc', bash_line]
        else:
            xsdk_script = os.path.join(work_root, 'xbox360-dash', 'scripts', 'build_xsdk.sh')
            cmd = [
                'bash', xsdk_script,
                '--xsdk-root', xsdk_root,
                '--xsdk-toolchain', xsdk_tc,
                '--build-dir', os.path.join(work_root, 'xbox360-dash', 'build-xsdk'),
                '--skip-package',
            ]
    else:
        if tc['platform'] != 'Windows':
            raise RuntimeError('Local XDK compilation requires Windows with VS2010 + XDK (or Linux/WSL2 xsdk).')
        build_script = os.path.join(work_root, 'xbox360-dash', 'scripts', 'build_xex.ps1')
        cmd = [
            'powershell',
            '-NoProfile',
            '-ExecutionPolicy', 'Bypass',
            '-File', build_script,
            '-Configuration', configuration,
            '-SkipPackage',
        ]
        if xedk_dir:
            cmd.extend(['-XedkDir', xedk_dir])

    proc = subprocess.Popen(
        cmd,
        cwd=work_root,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        encoding='utf-8',
        errors='replace',
        **_win_no_window_kwargs(),
    )
    tail_lines = []
    try:
        if proc.stdout:
            for raw_line in proc.stdout:
                if cancel_event and cancel_event.is_set():
                    proc.terminate()
                    raise InterruptedError('Dashboard compilation cancelled by user.')
                line = raw_line.rstrip('\r\n')
                if not line:
                    continue
                tail_lines.append(line)
                if len(tail_lines) > 60:
                    tail_lines = tail_lines[-60:]
                if log_cb:
                    try:
                        log_cb(line)
                    except Exception:
                        pass
        exit_code = proc.wait()
    finally:
        if proc.poll() is None:
            try:
                proc.kill()
            except Exception:
                pass

    if exit_code != 0:
        err_tail = ' | '.join(tail_lines[-4:]) if tail_lines else f'exit code {exit_code}'
        label = 'xsdk' if use_xsdk else 'XDK'
        raise RuntimeError(f'{label} build failed (exit {exit_code}): {err_tail}')

    if use_xsdk:
        dash_out_dir = os.path.join(work_root, 'xbox360-dash', 'build-xsdk')
        built_xex = os.path.join(dash_out_dir, '360Central.xex')
        if not os.path.isfile(built_xex):
            raise FileNotFoundError(f'xsdk build succeeded but compiled 360Central.xex was not found in {dash_out_dir}')
        built_plug = ''
    else:
        dash_out_dir = os.path.join(work_root, 'xbox360-dash', 'Xbox 360', configuration)
        built_xex = next(
            (p for p in (
                os.path.join(dash_out_dir, '360Central.xex'),
                os.path.join(dash_out_dir, '360CentralDash.xex'),
            ) if os.path.isfile(p)),
            '',
        )
        if not built_xex:
            raise FileNotFoundError(f'Build succeeded but compiled 360Central.xex was not found in {dash_out_dir}')

        plug_cand = os.path.join(work_root, 'xbox360-plugin', 'Xbox 360', configuration, '360CentralPlugin.xex')
        built_plug = plug_cand if os.path.isfile(plug_cand) else ''

    cache_zip = os.path.join(cache_root, '360Central-Xbox360-local.zip')
    dist_copy = '' if in_frozen_meipass else os.path.join(work_root, 'dist', '360Central-Xbox360.zip')
    return _package_compiled_dashboard_zip(
        xex_path=built_xex,
        out_zip=cache_zip,
        source_root=work_root,
        plugin_xex_path=built_plug,
        consoles_json_path=consoles_json_path,
        dist_copy=dist_copy,
    )


def _harden_launch_ini_antiban_text(text):
    """Ensure mandatory Xbox Live anti-ban keys (liveblock, noupdater, signnotice, xhttp)
    are explicitly enabled and livestrong=false so online covers & LiNK work, preserving all other keys.
    """
    required_vals = [
        ('liveblock', 'true'),
        ('livestrong', 'false'),
        ('noupdater', 'true'),
        ('signnotice', 'true'),
        ('xhttp', 'true'),
    ]
    required_map = dict(required_vals)
    lines = (text or '').splitlines()
    out_lines = []
    in_settings = False
    saw_settings = False
    found_keys = set()

    for line in lines:
        stripped = line.strip()
        if stripped.startswith('[') and stripped.endswith(']'):
            if in_settings:
                for k, v in required_vals:
                    if k not in found_keys:
                        out_lines.append(f'{k} = {v}')
                        found_keys.add(k)
            in_settings = (stripped.lower() == '[settings]')
            if in_settings:
                saw_settings = True
            out_lines.append(line)
            continue

        if in_settings and '=' in stripped and not stripped.startswith((';', '#')):
            k_raw = stripped.split('=', 1)[0].strip()
            k_lo = k_raw.lower()
            if k_lo in required_map:
                out_lines.append(f'{k_lo} = {required_map[k_lo]}')
                found_keys.add(k_lo)
                continue

        out_lines.append(line)

    if in_settings:
        for k, v in required_vals:
            if k not in found_keys:
                out_lines.append(f'{k} = {v}')
                found_keys.add(k)

    if not saw_settings:
        if out_lines and out_lines[-1].strip():
            out_lines.append('')
        out_lines.append('[Settings]')
        for k, v in required_vals:
            out_lines.append(f'{k} = {v}')

    return '\n'.join(out_lines) + '\n'


def _rewrite_launch_ini_default_text(existing_text, new_default_value, enforce_antiban=True):
    """Rewrite [Paths] Default = ... inside launch.ini text, preserving all comments,
    plugins ([Plugins]), and custom settings, while enforcing anti-ban LiveBlock/NoUpdater."""
    existing_lines = (existing_text or '').splitlines()
    if not existing_lines:
        lines = [
            '[Paths]',
            f'Default = {new_default_value}',
            '',
            '[Settings]',
            '; Perfected Xbox Live anti-ban protection (livestrong=false enables online covers & LiNK)',
            'liveblock = true',
            'livestrong = false',
            'noupdater = true',
            'signnotice = true',
            'xhttp = true',
            '; Full Aurora / DashLaunch game & content patches',
            'contpatch = true',
            'xblapatch = true',
            'licpatch = true',
            'fakelive = false',
            'pingpatch = true',
            'sockpatch = true',
            'autoswap = true',
            'devlink = false',
            'nxemini = true',
            'fatalfreeze = false',
            'fatalreboot = true',
            '',
        ]
        return '\n'.join(lines)

    out_lines = []
    in_paths = False
    replaced = False
    saw_paths_section = False

    for line in existing_lines:
        stripped = line.strip()
        if stripped.startswith('[') and stripped.endswith(']'):
            if in_paths and not replaced:
                out_lines.append(f'Default = {new_default_value}')
                replaced = True
            in_paths = (stripped.lower() == '[paths]')
            if in_paths:
                saw_paths_section = True
            out_lines.append(line)
            continue

        if in_paths and re.match(r'^default\s*=', stripped, re.IGNORECASE):
            if not replaced:
                out_lines.append(f'Default = {new_default_value}')
                replaced = True
            continue

        out_lines.append(line)

    if in_paths and not replaced:
        out_lines.append(f'Default = {new_default_value}')
        replaced = True

    if not saw_paths_section:
        out_lines = ['[Paths]', f'Default = {new_default_value}', ''] + out_lines

    result_text = '\n'.join(out_lines) + '\n'
    if enforce_antiban:
        result_text = _harden_launch_ini_antiban_text(result_text)
    return result_text


def _extract_launch_ini_default_text(text):
    in_paths = False
    for line in (text or '').splitlines():
        stripped = line.strip()
        if stripped.startswith('[') and stripped.endswith(']'):
            in_paths = (stripped.lower() == '[paths]')
            continue
        if in_paths and re.match(r'^default\s*=', stripped, re.IGNORECASE):
            return stripped.split('=', 1)[1].strip()
    return ''


def _update_launch_ini_default_path(launch_ini_path, new_default_value, backup_if_missing=True):
    """Safely update [Paths] Default = ... inside launch.ini, preserving [Plugins] and [Settings].
    Creates launch.ini.bak once before modifying an existing launch.ini.
    Returns backup path (or empty string if none created).
    """
    backup_path = ''
    existing_text = ''
    if os.path.isfile(launch_ini_path):
        if backup_if_missing:
            cand_bak = launch_ini_path + '.bak'
            if not os.path.exists(cand_bak):
                shutil.copy2(launch_ini_path, cand_bak)
                backup_path = cand_bak
        with open(launch_ini_path, 'r', encoding='utf-8', errors='replace') as f:
            existing_text = f.read()

    new_text = _rewrite_launch_ini_default_text(existing_text, new_default_value)
    _write_drive_text_file(launch_ini_path, new_text)
    return backup_path


def deploy_dashboard_package(
    package_or_xex_path,
    target,
    consoles_json_path='',
    set_default_boot=False,
    backup_launch_ini=True,
):
    """Deploy a compiled 360Central-Xbox360.zip or standalone 360Central.xex into
    Apps/360Central/ on a LocalTarget or FTPTarget without touching games, ROMs, saves,
    or any existing Aurora installation.
    """
    src_path = os.path.abspath(str(package_or_xex_path or '').strip().strip('"').strip("'"))
    if not src_path or not os.path.isfile(src_path):
        raise FileNotFoundError(f'Dashboard package or XEX not found: {src_path}')

    lower = src_path.lower()
    if not lower.endswith(('.zip', '.xex')):
        raise ValueError('Dashboard package must be a .zip archive or a .xex executable.')

    temp_dir = tempfile.mkdtemp(prefix='c360_dash_deploy_')
    steps = []
    try:
        stage_dir = os.path.join(temp_dir, 'stage')
        os.makedirs(stage_dir, exist_ok=True)

        if lower.endswith('.xex'):
            with open(src_path, 'rb') as f:
                hdr = f.read(65536)
            if hdr[:4] != b'XEX2':
                raise ValueError('Selected .xex does not have a valid XEX2 binary header.')
            xex_meta = parse_xex2_bytes(hdr) or {}
            xex_size = os.path.getsize(src_path)
            shutil.copy2(src_path, os.path.join(stage_dir, '360Central.xex'))
            if consoles_json_path and os.path.isfile(consoles_json_path):
                shutil.copy2(consoles_json_path, os.path.join(stage_dir, 'consoles.json'))
            steps.append(f'Validated standalone XEX2 ({xex_size} bytes)')
        else:
            extract_dir = os.path.join(temp_dir, 'extracted')
            extract_input_archive(src_path, extract_dir)

            # Locate 360Central.xex (prefer Apps/360Central/ if present in archive)
            found_xex = ''
            for root_d, _, files in os.walk(extract_dir):
                for fn in files:
                    if fn.lower() == '360central.xex':
                        found_xex = os.path.join(root_d, fn)
                        break
                if found_xex:
                    break
            if not found_xex:
                # Fallback to any .xex in archive
                for root_d, _, files in os.walk(extract_dir):
                    for fn in files:
                        if fn.lower().endswith('.xex'):
                            found_xex = os.path.join(root_d, fn)
                            break
                    if found_xex:
                        break
            if not found_xex:
                raise ValueError('Archive does not contain 360Central.xex (or any .xex executable).')

            with open(found_xex, 'rb') as f:
                hdr = f.read(65536)
            if hdr[:4] != b'XEX2':
                raise ValueError(f'Packaged executable {os.path.basename(found_xex)} does not have a valid XEX2 header.')
            xex_meta = parse_xex2_bytes(hdr) or {}
            xex_size = os.path.getsize(found_xex)

            xex_parent = os.path.dirname(found_xex)
            shutil.copytree(xex_parent, stage_dir, dirs_exist_ok=True)
            if os.path.basename(found_xex).lower() != '360central.xex':
                shutil.copy2(found_xex, os.path.join(stage_dir, '360Central.xex'))
            if consoles_json_path and os.path.isfile(consoles_json_path) and not os.path.isfile(os.path.join(stage_dir, 'consoles.json')):
                shutil.copy2(consoles_json_path, os.path.join(stage_dir, 'consoles.json'))
            steps.append(f'Validated packaged XEX2 ({xex_size} bytes) from {os.path.basename(src_path)}')

        # Count files to deploy
        files_count = 0
        for _, _, fns in os.walk(stage_dir):
            files_count += len(fns)

        dash_rel = target.config.get('dashboard_path', 'Apps/360Central').strip('/') or 'Apps/360Central'
        target.copy_directory(stage_dir, dash_rel)
        steps.append(f'Deployed {files_count} file(s) to {dash_rel}/ (existing games, ROMs, and Aurora untouched)')

        launch_backup = ''
        if set_default_boot:
            if isinstance(target, LocalTarget):
                dash_win_rel = dash_rel.replace('/', '\\')
                launch_ini_path = os.path.join(target.root_path, 'launch.ini')
                launch_backup = _update_launch_ini_default_path(
                    launch_ini_path,
                    f'Usb:\\{dash_win_rel}\\360Central.xex',
                    backup_if_missing=backup_launch_ini,
                )
                target.config['default_dashboard'] = '360central'
                target.config['dashboard_path'] = dash_rel
                target.save_txbm()
                if launch_backup:
                    steps.append(f'Backed up previous launch.ini -> {os.path.basename(launch_backup)}')
                steps.append(f'Updated launch.ini Default = Usb:\\{dash_win_rel}\\360Central.xex and saved .txbm v5')
            else:
                steps.append('Skipped launch.ini update on FTP target (update DashLaunch default path on console or USB)')

        return {
            'success': True,
            'deployed_to': dash_rel,
            'title_id': xex_meta.get('title_id') or '360C0001',
            'xex_size': xex_size,
            'files_count': files_count,
            'set_default_boot': bool(set_default_boot and isinstance(target, LocalTarget)),
            'launch_ini_backup': os.path.basename(launch_backup) if launch_backup else '',
            'steps': steps,
        }
    finally:
        shutil.rmtree(temp_dir, ignore_errors=True)


SALVIA_DIRECT_BOOT_MARKER = b'C360_SALVIA_DIRECT_BOOT_V1'


def scan_file_for_marker(file_path, marker=SALVIA_DIRECT_BOOT_MARKER, max_scan_bytes=24 * 1024 * 1024):
    """Stream a binary file in 64KB chunks looking for an ASCII capability marker."""
    if not file_path or not os.path.isfile(file_path) or not marker:
        return False
    chunk_size = 65536
    overlap = max(len(marker) - 1, 0)
    tail = b''
    scanned = 0
    try:
        with open(file_path, 'rb') as f:
            while scanned < max_scan_bytes:
                chunk = f.read(min(chunk_size, max_scan_bytes - scanned))
                if not chunk:
                    break
                scanned += len(chunk)
                window = tail + chunk
                if marker in window:
                    return True
                tail = window[-overlap:] if overlap else b''
    except OSError:
        return False
    return False


def detect_salvia_bridge_status(target_or_root=None, repo_root='', pkg_cache_dir=''):
    """Inspect a LocalTarget, drive path, or FTPTarget for Salvia 360 Direct-Boot readiness,
    plus detect any locally packaged Salvia-DirectBoot-Xbox360.zip ready for Drive Builder.
    """
    pkg_candidates = []
    if pkg_cache_dir:
        pkg_candidates.append(os.path.join(pkg_cache_dir, 'Salvia-DirectBoot-Xbox360-local.zip'))
    if repo_root:
        repo_abs = os.path.abspath(repo_root)
        pkg_candidates.append(os.path.join(repo_abs, 'dist', 'Salvia-DirectBoot-Xbox360.zip'))
        pkg_candidates.append(os.path.join(repo_abs, 'cache', 'packages', 'Salvia-DirectBoot-Xbox360-local.zip'))

    local_pkg = ''
    local_pkg_size = 0
    for cand in pkg_candidates:
        if cand and os.path.isfile(cand):
            local_pkg = os.path.abspath(cand)
            local_pkg_size = os.path.getsize(cand)
            break

    result = {
        'installed': False,
        'mode': 'missing',
        'bridge_version': 0,
        'xex_path': '',
        'has_binary_marker': False,
        'has_manifest': False,
        'local_direct_boot_pkg': local_pkg,
        'local_direct_boot_pkg_size': local_pkg_size,
        'note': 'Salvia 360 is not installed on the target drive yet.',
    }

    if target_or_root is None:
        return result

    if isinstance(target_or_root, str):
        drive_abs = os.path.abspath(target_or_root)
        salvia_dir = os.path.join(drive_abs, 'Apps', 'Salvia')
        txbm_path = os.path.join(drive_abs, '.txbm')
        if os.path.isfile(txbm_path):
            try:
                with open(txbm_path, 'r', encoding='utf-8') as tf:
                    tx = _migrate_txbm_config(json.load(tf))
                salvia_dir = os.path.join(drive_abs, tx.get('salvia_path', 'Apps/Salvia'))
            except Exception:
                pass
    elif isinstance(target_or_root, LocalTarget):
        salvia_rel = target_or_root.config.get('salvia_path', 'Apps/Salvia').strip('/')
        salvia_dir = target_or_root.resolve(salvia_rel)
    else:
        # FTPTarget or remote target: check salvia_bridge.json and Salvia.xex over FTP if possible
        salvia_rel = target_or_root.config.get('salvia_path', 'Apps/Salvia').strip('/')
        try:
            entries = target_or_root.list_names(salvia_rel)
            names_lo = {n.lower(): n for n in entries}
            _native_core_probes = {
                'xbox64.xex', 'snes9x2010.xex', 'snes9x.xex', 'nestopia.xex',
                'pcsxr-360.xex', 'genesis-plus-gx.xex', 'vba-next.xex', 'mgba.xex',
                'gambatte.xex', 'fbneo.xex', 'mame-2003-plus.xex', 'picodrive.xex',
            }
            has_native_cores = any(k in names_lo for k in _native_core_probes)
            xex_name = next(
                (names_lo[k] for k in ('salvia.xex', 'default.xex') if k in names_lo),
                next((names_lo[k] for k in _native_core_probes if k in names_lo), '')
            )
            if not xex_name:
                return result
            result['installed'] = True
            result['xex_path'] = f'{salvia_rel}/{xex_name}'
            if has_native_cores:
                result['mode'] = 'direct_boot'
                result['bridge_version'] = 2
                result['note'] = 'Salvia 360 native per-core Direct-Boot is active on this console (zero-menu ROM boot).'
                return result
            if 'salvia_bridge.json' in names_lo:
                result['has_manifest'] = True
                raw = target_or_root.read_text_file(f'{salvia_rel}/salvia_bridge.json') or ''
                payload = json.loads(raw) if raw.strip() else {}
                if payload.get('direct_boot'):
                    result['mode'] = 'direct_boot'
                    result['bridge_version'] = int(payload.get('bridge_version', 1) or 1)
                    result['note'] = 'Salvia 360 Direct-Boot Handoff is active on this console.'
                    return result
            result['mode'] = 'stock'
            result['note'] = (
                'Stock Salvia.xex detected on console (opens Salvia menu on launch). '
                'Deploy a Direct-Boot Salvia build for 1-click ROM boot.'
            )
            return result
        except Exception as exc:
            result['note'] = f'Could not inspect FTP target for Salvia status: {exc}'
            return result

    if not os.path.isdir(salvia_dir):
        return result

    _native_core_probes = (
        'xbox64.xex', 'Snes9x2010.xex', 'Snes9x.xex', 'Nestopia.xex',
        'pcsxr-360.xex', 'Genesis-Plus-GX.xex', 'vba-next.xex', 'mgba.xex',
        'Gambatte.xex', 'fbneo.xex', 'mame-2003-plus.xex', 'picodrive.xex',
    )
    has_native_cores = any(
        os.path.isfile(os.path.join(salvia_dir, cn)) or os.path.isfile(os.path.join(salvia_dir, cn.lower()))
        for cn in _native_core_probes
    )

    xex_path = ''
    for cand_name in ('Salvia.xex', 'salvia.xex', 'default.xex', 'Default.xex') + _native_core_probes:
        cand = os.path.join(salvia_dir, cand_name)
        if os.path.isfile(cand):
            xex_path = cand
            break

    if not xex_path:
        return result

    result['installed'] = True
    result['xex_path'] = xex_path

    manifest_direct = False
    manifest_ver = 0
    manifest_path = os.path.join(salvia_dir, 'salvia_bridge.json')
    if os.path.isfile(manifest_path):
        result['has_manifest'] = True
        try:
            with open(manifest_path, 'r', encoding='utf-8') as mf:
                mdata = json.load(mf)
            manifest_direct = bool(mdata.get('direct_boot'))
            manifest_ver = int(mdata.get('bridge_version', 1 if manifest_direct else 0) or 0)
        except Exception:
            manifest_direct = False

    has_marker = scan_file_for_marker(xex_path, SALVIA_DIRECT_BOOT_MARKER)
    result['has_binary_marker'] = has_marker

    if has_native_cores or has_marker or manifest_direct:
        result['mode'] = 'direct_boot'
        result['bridge_version'] = max(manifest_ver, 2 if has_native_cores else 1)
        result['note'] = (
            'Salvia 360 native per-core Direct-Boot ready (zero-menu ROM launch across all installed cores).'
            if has_native_cores
            else 'Salvia 360 Direct-Boot Handoff ready (zero-menu retro boot + auto-return to 360Central).'
        )
    else:
        result['mode'] = 'stock'
        result['note'] = (
            'Stock Salvia.xex detected (graceful menu fallback). '
            'Patch with salvia-bridge/direct_boot.patch or select a Salvia Direct-Boot .zip for 1-click ROM boot.'
        )
    return result


# ============ Phase 3: Non-Destructive "Replace Aurora" Migrator & Cover Sync ============

def _sanitize_fatx_filename(name):
    """Enforce Xbox 360 internal HDD (FATX) 42-character filename limit & safe ASCII characters."""
    cleaned = re.sub(r'[<>:"/\\|?*\x00-\x1f]', '_', str(name or '')).strip()
    if len(cleaned) <= 42:
        return cleaned
    stem, ext = os.path.splitext(cleaned)
    if ext and len(ext) < 10:
        return stem[:42 - len(ext)] + ext
    return cleaned[:42]


def _target_dashlaunch_prefix(target):
    """Map target storage volume to DashLaunch device prefix (Usb: or Hdd:)."""
    if isinstance(target, FTPTarget):
        dev = (target.device or 'Hdd1').strip('/').lower()
        if dev.startswith('hdd'):
            return 'Hdd:'
        if dev.startswith('intmu'):
            return 'IntMu:'
        return 'Usb:'
    return 'Usb:'


def sync_covers_to_target(target, assets_cache_dir, progress_cb=None, cancel_event=None):
    """Copy already-prefetched desktop covers/icons/backdrops from cache/assets/ into
    Apps/360Central/cache/assets/ on either a LocalTarget or FTPTarget so the Xbox 360
    dashboard boots with full boxart immediately.
    """
    dest_rel = target.config.get('assets_cache_path', 'Apps/360Central/cache/assets').strip('/') or 'Apps/360Central/cache/assets'
    if not assets_cache_dir or not os.path.isdir(assets_cache_dir):
        return {
            'success': True,
            'dest_rel': dest_rel,
            'copied': 0,
            'skipped': 0,
            'total_bytes': 0,
            'note': 'No desktop cover assets cached yet. Scan or browse your library on PC/Mac first.',
        }

    image_exts = ('.jpg', '.jpeg', '.png', '.bmp', '.dds', '.webp')
    is_fatx = isinstance(target, FTPTarget) and (target.device or '').strip('/').lower().startswith('hdd')

    files = []
    for fn in sorted(os.listdir(assets_cache_dir)):
        if _is_ignorable_dotfile(fn):
            continue
        if not fn.lower().endswith(image_exts):
            continue
        full = os.path.join(assets_cache_dir, fn)
        if os.path.isfile(full):
            dest_name = _sanitize_fatx_filename(fn) if is_fatx else fn
            files.append((full, dest_name, os.path.getsize(full)))

    copied = 0
    skipped = 0
    total_bytes = 0
    total_files = len(files)
    last_emit = 0.0

    if isinstance(target, LocalTarget):
        dest_abs = target.resolve(dest_rel)
        os.makedirs(dest_abs, exist_ok=True)
        # Also mirror any legacy md5-keyed desktop covers (rom_<md5>) for ROMs currently on this drive
        # into canonical console-readable filenames (<console_key>_<Title_Stem>_boxart.<ext>)
        roms_rel = target.config.get('roms_path', 'Apps/Salvia/roms').strip('/')
        roms_abs = target.resolve(roms_rel) if roms_rel else ''
        if roms_abs and os.path.isdir(roms_abs):
            try:
                for sub_folder in os.listdir(roms_abs):
                    cdir = os.path.join(roms_abs, sub_folder)
                    if not os.path.isdir(cdir) or _is_ignorable_dotfile(sub_folder):
                        continue
                    for rroot, _, rfiles in os.walk(cdir):
                        for rfn in rfiles:
                            if _is_ignorable_dotfile(rfn) or rfn.endswith('.part'):
                                continue
                            full_rom = os.path.join(rroot, rfn)
                            md5_key = 'rom_' + hashlib.md5(full_rom.encode('utf-8')).hexdigest()[:10]
                            title_stem = os.path.splitext(rfn)[0].replace('_', ' ').strip()
                            sub_lo = sub_folder.lower()
                            _folder_alias_map = {
                                'psx': 'ps1', 'megacd': 'sega_cd', 'segacd': 'sega_cd',
                                'fbneo': 'arcade', 'mame': 'arcade', 'mame2003plus': 'arcade',
                                'md': 'genesis', 'megadrive': 'genesis', 'sms': 'master_system',
                                'gg': 'game_gear', 'pce': 'pc_engine', 'ngp': 'neo_geo_pocket',
                                'neocd': 'neo_geo_cd', 'ws': 'wonderswan', 'wsc': 'wonderswan',
                                'a2600': 'atari2600', 'a5200': 'atari5200', 'a7800': 'atari7800',
                            }
                            ckey_cands = [sub_lo]
                            mapped_ck = _folder_alias_map.get(sub_lo)
                            if mapped_ck and mapped_ck not in ckey_cands:
                                ckey_cands.append(mapped_ck)
                            for ckey_cand in ckey_cands:
                                legacy = get_cached_asset_path(ckey_cand, md5_key, 'boxart', assets_cache_dir)
                                if legacy:
                                    _mirror_console_cover_alias(legacy, ckey_cand, title_stem, 'boxart', assets_cache_dir)
            except OSError:
                pass
            # Refresh file list if new canonical aliases were created
            seen_src = {f[0] for f in files}
            for fn in sorted(os.listdir(assets_cache_dir)):
                if _is_ignorable_dotfile(fn) or not fn.lower().endswith(image_exts):
                    continue
                full = os.path.join(assets_cache_dir, fn)
                if os.path.isfile(full) and full not in seen_src:
                    dest_name = _sanitize_fatx_filename(fn) if is_fatx else fn
                    files.append((full, dest_name, os.path.getsize(full)))
            total_files = len(files)

        for idx, (src_full, dest_name, fsize) in enumerate(files, 1):
            if cancel_event and cancel_event.is_set():
                raise InterruptedError('Drive build cancelled by user.')
            dst_full = os.path.join(dest_abs, dest_name)
            if os.path.isfile(dst_full) and os.path.getsize(dst_full) == fsize:
                skipped += 1
            else:
                shutil.copy2(src_full, dst_full)
                copied += 1
                total_bytes += fsize
            now = time.monotonic()
            if progress_cb and (idx == total_files or idx == 1 or (now - last_emit) >= 0.2):
                last_emit = now
                progress_cb(idx, total_files, dest_name)
    else:
        existing_remote = set(n.lower() for n in target.list_names(dest_rel))
        ftp = target._connect()
        try:
            remote_dir = target._remote_path(dest_rel)
            target._ensure_remote_dir(ftp, remote_dir)
            for idx, (src_full, dest_name, fsize) in enumerate(files, 1):
                if cancel_event and cancel_event.is_set():
                    raise InterruptedError('Drive build cancelled by user.')
                if dest_name.lower() in existing_remote:
                    skipped += 1
                else:
                    with open(src_full, 'rb') as f:
                        ftp.storbinary(f'STOR {remote_dir}/{dest_name}', f, blocksize=65536)
                    copied += 1
                    total_bytes += fsize
                now = time.monotonic()
                if progress_cb and (idx == total_files or idx == 1 or (now - last_emit) >= 0.2):
                    last_emit = now
                    progress_cb(idx, total_files, dest_name)
        finally:
            try:
                ftp.quit()
            except Exception:
                ftp.close()

    return {
        'success': True,
        'dest_rel': dest_rel,
        'copied': copied,
        'skipped': skipped,
        'total_bytes': total_bytes,
        'note': f'Synced {copied} cover asset(s) to {dest_rel}/ ({skipped} already present).',
    }


def inspect_aurora_migration(target, repo_root='', pkg_cache_dir='', assets_cache_dir=''):
    """Inspect a LocalTarget (USB/HDD) or FTPTarget (live Xbox 360) before running
    non-destructive "Replace Aurora with 360Central" or "Restore Aurora".
    Confirms zero games, ROMs, saves, or DLC will ever be modified or deleted.
    """
    is_local = isinstance(target, LocalTarget)
    dash_rel = target.config.get('dashboard_path', 'Apps/360Central').strip('/') or 'Apps/360Central'
    aurora_rel = target.config.get('aurora_path', 'Apps/Aurora').strip('/') or 'Apps/Aurora'
    salvia_rel = target.config.get('salvia_path', 'Apps/Salvia').strip('/') or 'Apps/Salvia'

    def _exists_rel(rel_path):
        if is_local:
            return os.path.exists(target.resolve(rel_path))
        parent = os.path.dirname(rel_path.strip('/')).replace('\\', '/')
        base = os.path.basename(rel_path.strip('/'))
        names = target.list_names(parent)
        return any(n.lower() == base.lower() for n in names)

    def _read_rel_text(rel_path):
        if is_local:
            p = target.resolve(rel_path)
            if not os.path.isfile(p):
                return None
            with open(p, 'r', encoding='utf-8', errors='replace') as f:
                return f.read()
        return target.read_text_file(rel_path)

    launch_text = _read_rel_text('launch.ini')
    has_launch_ini = launch_text is not None
    current_default = _extract_launch_ini_default_text(launch_text or '')
    has_backup_bak = _exists_rel('launch.ini.bak') or _exists_rel('launch.ini.aurora.bak')
    backup_name = 'launch.ini.bak' if _exists_rel('launch.ini.bak') else (
        'launch.ini.aurora.bak' if _exists_rel('launch.ini.aurora.bak') else ''
    )

    has_aurora = _exists_rel(f'{aurora_rel}/Aurora.xex') or _exists_rel(aurora_rel)
    has_360central = _exists_rel(f'{dash_rel}/360Central.xex')
    has_salvia = _exists_rel(f'{salvia_rel}/Salvia.xex') or _exists_rel(salvia_rel)
    has_legacy_roms = _exists_rel('Roms') and not _exists_rel(f'{salvia_rel}/roms')
    has_games_360 = _exists_rel(target.config.get('xbox360_games_path', 'Games Xbox360'))
    has_games_og = _exists_rel(target.config.get('xbox_og_path', 'Games Xbox'))
    has_content = _exists_rel('Content')
    has_txbm = _exists_rel('.txbm')

    tc = detect_xdk_toolchain(repo_root, pkg_cache_dir=pkg_cache_dir)
    salvia_st = detect_salvia_bridge_status(target, repo_root=repo_root, pkg_cache_dir=pkg_cache_dir)

    cached_covers = 0
    if assets_cache_dir and os.path.isdir(assets_cache_dir):
        cached_covers = sum(
            1 for fn in os.listdir(assets_cache_dir)
            if not _is_ignorable_dotfile(fn) and fn.lower().endswith(('.jpg', '.jpeg', '.png', '.bmp', '.dds', '.webp'))
        )

    booting_360central = '360central' in current_default.lower()
    booting_aurora = 'aurora' in current_default.lower()

    planned_actions = [
        f"Back up existing launch.ini -> launch.ini.bak" if has_launch_ini else "Create launch.ini pointing to 360Central",
        f"Install/update 360Central Dashboard inside {dash_rel}/",
        f"Update ONLY [Paths] Default = {_target_dashlaunch_prefix(target)}\\{dash_rel.replace('/', chr(92))}\\360Central.xex (preserving all plugins & flags)",
        "Keep Apps/Aurora/ completely intact (1-click Restore Aurora always available)",
        "Upgrade .txbm -> v5" + (" (preserving legacy Roms/ path)" if has_legacy_roms else ""),
    ]
    if cached_covers > 0:
        planned_actions.append(f"Sync up to {cached_covers} PC-prefetched cover(s) into {dash_rel}/cache/assets/")

    return {
        'target_type': 'local' if is_local else 'ftp',
        'target_label': target.root_path if is_local else f'ftp://{target.host}:{target.port}/{target.device}',
        'dashlaunch_prefix': _target_dashlaunch_prefix(target),
        'has_launch_ini': has_launch_ini,
        'current_default_boot': current_default,
        'booting_360central': booting_360central,
        'booting_aurora': booting_aurora,
        'has_launch_backup': has_backup_bak,
        'backup_filename': backup_name,
        'has_aurora': has_aurora,
        'has_360central': has_360central,
        'has_salvia': has_salvia,
        'salvia_bridge_mode': salvia_st.get('mode', 'missing'),
        'has_legacy_roms': has_legacy_roms,
        'has_games_360': has_games_360,
        'has_games_og': has_games_og,
        'has_content': has_content,
        'has_txbm': has_txbm,
        'local_dashboard_pkg': tc.get('local_package_path', ''),
        'cached_desktop_covers': cached_covers,
        'can_replace': True,
        'can_restore_aurora': bool(has_backup_bak or has_aurora),
        'safety_guarantee': 'Non-destructive migration: 0 games, 0 ROMs, 0 saves, 0 DLC, and 0 Aurora files will be deleted.',
        'planned_actions': planned_actions,
    }


def replace_aurora_with_360central(
    target,
    package_or_xex_path='',
    consoles_json_path='',
    assets_cache_dir='',
    sync_covers=True,
    preserve_aurora=True,
    repo_root='',
    pkg_cache_dir='',
):
    """Non-destructive one-click "Replace Aurora with 360Central" migrator for BOTH
    LocalTarget (USB/HDD) and FTPTarget (live Xbox 360 over Aurora FTP).

    Strict safety contract:
      1. Never deletes or modifies games, ROMs, saves, DLC, or Apps/Aurora/.
      2. Backs up launch.ini -> launch.ini.bak before editing.
      3. Installs Apps/360Central/ (360Central.xex, consoles.json, dashboard.json).
      4. Preserves legacy Roms/ path if present and Salvia roms folder is absent.
      5. Updates ONLY [Paths] Default = ... in launch.ini (preserving plugins, liveblock, comments).
      6. Syncs PC-prefetched covers into Apps/360Central/cache/assets/ (when sync_covers=True).
      7. Upgrades .txbm -> v5 cleanly.
    """
    _ = preserve_aurora  # Always preserved non-destructively
    is_local = isinstance(target, LocalTarget)
    steps = []
    warnings = []

    dash_rel = target.config.get('dashboard_path', 'Apps/360Central').strip('/') or 'Apps/360Central'
    dash_win = dash_rel.replace('/', '\\')
    prefix = _target_dashlaunch_prefix(target)
    new_default = f'{prefix}\\{dash_win}\\360Central.xex'

    # 1. Resolve dashboard package (explicit override -> local built cache -> GitHub Release -> already-installed)
    pkg_path = str(package_or_xex_path or '').strip().strip('"').strip("'")
    if not pkg_path:
        tc = detect_xdk_toolchain(repo_root, pkg_cache_dir=pkg_cache_dir)
        pkg_path = tc.get('local_package_path', '')
    if not pkg_path:
        try:
            dl_dir = pkg_cache_dir or os.path.join(tempfile.gettempdir(), '360central_pkg_cache')
            dl_pkg, dl_tag = download_latest_dashboard_package(dl_dir)
            if dl_pkg and os.path.isfile(dl_pkg):
                pkg_path = dl_pkg
                steps.append(f'Downloaded 360Central Dashboard release ({dl_tag or os.path.basename(dl_pkg)})')
        except Exception:
            pass

    already_installed = False
    if is_local:
        already_installed = os.path.isfile(target.resolve(dash_rel, '360Central.xex'))
    else:
        already_installed = any(n.lower() == '360central.xex' for n in target.list_names(dash_rel))

    if pkg_path and os.path.isfile(pkg_path):
        dres = deploy_dashboard_package(
            pkg_path,
            target,
            consoles_json_path=consoles_json_path,
            set_default_boot=False,
            backup_launch_ini=False,
        )
        steps.extend(dres.get('steps', []))
    elif already_installed:
        steps.append(f'Reused existing {dash_rel}/360Central.xex already on target')
    else:
        raise FileNotFoundError(
            'No 360Central-Xbox360.zip or 360Central.xex found to deploy. '
            'Build 360Central.xex with XDK or select a prebuilt package override first.'
        )

    # 2. Preserve legacy custom Roms/ path if present and Apps/Salvia/roms is absent
    salvia_rel = target.config.get('salvia_path', 'Apps/Salvia').strip('/') or 'Apps/Salvia'
    if is_local:
        has_legacy_roms = os.path.isdir(target.resolve('Roms')) and not os.path.isdir(target.resolve(salvia_rel, 'roms'))
    else:
        root_names = [n.lower() for n in target.list_names('')]
        salvia_names = [n.lower() for n in target.list_names(salvia_rel)]
        has_legacy_roms = ('roms' in root_names) and ('roms' not in salvia_names)

    if has_legacy_roms:
        target.config['roms_path'] = 'Roms'
        steps.append('Preserved existing custom Roms/ directory in .txbm v5 (0 ROMs moved)')

    # 3. Back up launch.ini -> launch.ini.bak and update ONLY [Paths] Default = ...
    backup_created = ''
    if is_local:
        launch_ini_path = os.path.join(target.root_path, 'launch.ini')
        bak = _update_launch_ini_default_path(launch_ini_path, new_default, backup_if_missing=True)
        if bak:
            backup_created = os.path.basename(bak)
            steps.append(f'Backed up launch.ini -> {backup_created}')
        steps.append(f'Updated launch.ini Default = {new_default} (plugins & settings preserved)')
    else:
        existing_text = target.read_text_file('launch.ini')
        if existing_text is not None:
            existing_bak = target.read_text_file('launch.ini.bak')
            if existing_bak is None:
                target.write_text_file('launch.ini.bak', existing_text)
                backup_created = 'launch.ini.bak'
                steps.append('Backed up console launch.ini -> launch.ini.bak over FTP')
        new_text = _rewrite_launch_ini_default_text(existing_text or '', new_default)
        target.write_text_file('launch.ini', new_text)
        steps.append(f'Updated console launch.ini Default = {new_default} over FTP (plugins & settings preserved)')

    # 4. Upgrade .txbm -> v5 cleanly
    target.config = _migrate_txbm_config(target.config)
    target.config['version'] = 5
    target.config['dashboard_path'] = dash_rel
    target.config['default_dashboard'] = '360central'
    target.save_txbm()
    steps.append('Upgraded .txbm -> v5 (default_dashboard = 360central; Apps/Aurora preserved untouched)')

    # 5. Sync PC-prefetched covers into Apps/360Central/cache/assets/
    cover_result = {'copied': 0, 'skipped': 0}
    if sync_covers and assets_cache_dir and os.path.isdir(assets_cache_dir):
        cover_result = sync_covers_to_target(target, assets_cache_dir)
        steps.append(cover_result['note'])

    # 6. Check Salvia readiness (advisory note only)
    salvia_st = detect_salvia_bridge_status(target, repo_root=repo_root, pkg_cache_dir=pkg_cache_dir)
    if salvia_st.get('mode') == 'missing':
        warnings.append('Apps/Salvia was not detected on this drive. Install Salvia 360 in Drive Builder to launch retro ROMs.')
    elif salvia_st.get('mode') == 'stock':
        warnings.append('Stock Salvia detected (opens Salvia menu on retro launch). Upgrade with Direct-Boot Salvia for 1-click ROM boot.')

    return {
        'success': True,
        'target_type': 'local' if is_local else 'ftp',
        'new_default_boot': new_default,
        'backup_file': backup_created,
        'covers_synced': cover_result.get('copied', 0),
        'covers_skipped': cover_result.get('skipped', 0),
        'steps': steps,
        'warnings': warnings,
    }


def restore_aurora_dashboard(target):
    """One-click "Restore Aurora" revert for BOTH LocalTarget and FTPTarget.
    Restores launch.ini.bak (or launch.ini.aurora.bak) if present, or safely rewrites
    [Paths] Default back to Apps\\Aurora\\Aurora.xex. Never deletes Apps/360Central/ or any games.
    """
    is_local = isinstance(target, LocalTarget)
    aurora_rel = target.config.get('aurora_path', 'Apps/Aurora').strip('/') or 'Apps/Aurora'
    aurora_win = aurora_rel.replace('/', '\\')
    prefix = _target_dashlaunch_prefix(target)
    aurora_default = f'{prefix}\\{aurora_win}\\Aurora.xex'
    steps = []
    restored_from = ''

    if is_local:
        launch_ini_path = os.path.join(target.root_path, 'launch.ini')
        for cand_name in ('launch.ini.bak', 'launch.ini.aurora.bak'):
            cand_path = os.path.join(target.root_path, cand_name)
            if os.path.isfile(cand_path):
                with open(cand_path, 'r', encoding='utf-8', errors='replace') as bf:
                    bak_text = bf.read()
                _write_drive_text_file(launch_ini_path, bak_text)
                restored_from = cand_name
                steps.append(f'Restored launch.ini directly from {cand_name}')
                break
        if not restored_from:
            _update_launch_ini_default_path(launch_ini_path, aurora_default, backup_if_missing=False)
            steps.append(f'Updated launch.ini Default = {aurora_default}')
    else:
        for cand_name in ('launch.ini.bak', 'launch.ini.aurora.bak'):
            bak_text = target.read_text_file(cand_name)
            if bak_text is not None:
                target.write_text_file('launch.ini', bak_text)
                restored_from = cand_name
                steps.append(f'Restored console launch.ini directly from {cand_name} over FTP')
                break
        if not restored_from:
            cur_text = target.read_text_file('launch.ini') or ''
            target.write_text_file('launch.ini', _rewrite_launch_ini_default_text(cur_text, aurora_default))
            steps.append(f'Updated console launch.ini Default = {aurora_default} over FTP')

    target.config = _migrate_txbm_config(target.config)
    target.config['default_dashboard'] = 'aurora'
    target.save_txbm()
    steps.append('Updated .txbm default_dashboard = aurora (Apps/360Central & all games preserved untouched)')

    return {
        'success': True,
        'target_type': 'local' if is_local else 'ftp',
        'restored_from_backup': restored_from,
        'steps': steps,
    }


# ============ Salvia 360 BIOS Registry, Checker & Installer ============

SALVIA_BIOS_REGISTRY = [
    # PlayStation 1 (PCSX ReARMed -> Apps/Salvia/roms/psx)
    {'filename': 'scph5501.bin', 'console': 'ps1', 'console_name': 'PlayStation 1', 'required': True, 'aliases': ['SCPH5501.BIN', 'psx_bios_usa.bin']},
    {'filename': 'scph5500.bin', 'console': 'ps1', 'console_name': 'PlayStation 1', 'required': False, 'aliases': ['SCPH5500.BIN']},
    {'filename': 'scph5502.bin', 'console': 'ps1', 'console_name': 'PlayStation 1', 'required': False, 'aliases': ['SCPH5502.BIN']},
    {'filename': 'scph1001.bin', 'console': 'ps1', 'console_name': 'PlayStation 1', 'required': False, 'aliases': ['SCPH1001.BIN']},
    # Sega CD (Genesis Plus GX -> Apps/Salvia/roms/megacd)
    {'filename': 'bios_CD_U.bin', 'console': 'sega_cd', 'console_name': 'Sega CD', 'required': True, 'aliases': ['us_scd1_9210.bin', 'us_scd2_9306.bin']},
    {'filename': 'bios_CD_E.bin', 'console': 'sega_cd', 'console_name': 'Sega CD', 'required': False, 'aliases': ['eu_mcd1_9210.bin', 'eu_mcd2_9306.bin']},
    {'filename': 'bios_CD_J.bin', 'console': 'sega_cd', 'console_name': 'Sega CD', 'required': False, 'aliases': ['jp_mcd1_9112.bin']},
    # PC Engine CD (Beetle PCE Fast -> Apps/Salvia/roms/pcecd)
    {'filename': 'syscard3.pce', 'console': 'pce_cd', 'console_name': 'PC Engine CD', 'required': True, 'aliases': ['syscard3u.pce', 'SYSCARD3.PCE']},
    # Game Boy Advance (VBA Next -> Apps/Salvia/roms/gba)
    {'filename': 'gba_bios.bin', 'console': 'gba', 'console_name': 'Game Boy Advance', 'required': False, 'aliases': ['GBA.BIOS', 'gba.bin']},
    # Famicom Disk System (FCEUmm -> Apps/Salvia/roms/nes)
    {'filename': 'disksys.rom', 'console': 'nes', 'console_name': 'Famicom Disk System', 'required': False, 'aliases': ['DISKSYS.ROM']},
    # Arcade / Neo Geo (FBNeo -> Apps/Salvia/system/ + Apps/Salvia/roms/fbneo/ + Apps/Salvia/roms/fbneo/neocd/)
    {'filename': 'neogeo.zip', 'console': 'arcade', 'console_name': 'Arcade / Neo Geo (FBNeo)', 'required': True, 'aliases': ['NEOGEO.ZIP'], 'also_roms_subdirs': ['fbneo', 'fbneo/neocd']},
    {'filename': 'neocdz.zip', 'console': 'neo_geo_cd', 'console_name': 'NeoGeo CD (FBNeo)', 'required': False, 'aliases': ['NEOCDZ.ZIP'], 'also_roms_subdirs': ['fbneo/neocd']},
    # Atari 5200 / 800 / Lynx
    {'filename': '5200.rom', 'console': 'atari5200', 'console_name': 'Atari 5200', 'required': False, 'aliases': ['atari5200.rom']},
    {'filename': 'ATARIXL.ROM', 'console': 'atari800', 'console_name': 'Atari 8-bit', 'required': False, 'aliases': ['atarixl.rom']},
    {'filename': 'ATARIOSA.ROM', 'console': 'atari800', 'console_name': 'Atari 8-bit', 'required': False, 'aliases': ['atariosa.rom']},
    {'filename': 'ATARIOSB.ROM', 'console': 'atari800', 'console_name': 'Atari 8-bit', 'required': False, 'aliases': ['atariosb.rom']},
    {'filename': 'lynxboot.img', 'console': 'atarilynx', 'console_name': 'Atari Lynx', 'required': True, 'aliases': ['LYNXBOOT.IMG']},
    # Amiga 500 / 1200 / CD32 (PUAE)
    {'filename': 'kick34005.A500', 'console': 'amiga500', 'console_name': 'Amiga 500', 'required': False, 'aliases': ['kick13.rom']},
    {'filename': 'kick40068.A1200', 'console': 'amiga1200', 'console_name': 'Amiga 1200', 'required': False, 'aliases': ['kick31.rom']},
    {'filename': 'kick40060.CD32', 'console': 'amigacd32', 'console_name': 'Amiga CD32', 'required': False, 'aliases': []},
    {'filename': 'kick40060.CD32.ext', 'console': 'amigacd32', 'console_name': 'Amiga CD32', 'required': False, 'aliases': []},
    # MSX / MSX2 (BlueMSX)
    {'filename': 'MSX.ROM', 'console': 'msx2', 'console_name': 'MSX / MSX2', 'required': False, 'aliases': ['msx.rom']},
    {'filename': 'MSX2.ROM', 'console': 'msx2', 'console_name': 'MSX / MSX2', 'required': False, 'aliases': ['msx2.rom']},
    {'filename': 'MSX2EXT.ROM', 'console': 'msx2', 'console_name': 'MSX / MSX2', 'required': False, 'aliases': ['msx2ext.rom']},
    {'filename': 'DISK.ROM', 'console': 'msx2', 'console_name': 'MSX / MSX2', 'required': False, 'aliases': ['disk.rom']},
    # PC-FX & Sharp X68000 & 3DO
    {'filename': 'pcfx.rom', 'console': 'pcfx', 'console_name': 'PC-FX', 'required': False, 'aliases': ['PCFX.ROM']},
    {'filename': 'iplrom.dat', 'console': 'x68000', 'console_name': 'Sharp X68000', 'required': False, 'aliases': ['IPLROM.DAT']},
    {'filename': 'cgrom.dat', 'console': 'x68000', 'console_name': 'Sharp X68000', 'required': False, 'aliases': ['CGROM.DAT']},
    {'filename': 'panafz10.bin', 'console': '3do', 'console_name': '3DO', 'required': False, 'aliases': ['panafz1.bin']},
]


def _salvia_bios_lookup_map():
    """Map lowercase filename/alias -> canonical SALVIA_BIOS_REGISTRY entry."""
    mp = {}
    for entry in SALVIA_BIOS_REGISTRY:
        mp[entry['filename'].lower()] = entry
        for alias in entry.get('aliases') or []:
            mp[alias.lower()] = entry
    return mp


def check_salvia_bios_status(target):
    """Scan Apps/Salvia/system/ (and Apps/Salvia/roms/neogeo/) on LocalTarget or FTPTarget
    and return present vs missing status for every canonical Salvia 360 BIOS file.
    """
    salvia_rel = target.config.get('salvia_path', 'Apps/Salvia').strip('/') or 'Apps/Salvia'
    roms_rel = target.config.get('roms_path', f'{salvia_rel}/roms').strip('/') or f'{salvia_rel}/roms'
    system_rel = f'{salvia_rel}/system'

    existing_lower = {}
    if isinstance(target, LocalTarget):
        sys_dir = target.resolve(system_rel)
        if os.path.isdir(sys_dir):
            for fn in os.listdir(sys_dir):
                full = os.path.join(sys_dir, fn)
                if os.path.isfile(full) and os.path.getsize(full) > 0:
                    existing_lower[fn.lower()] = os.path.getsize(full)
        for ng_sub in ('fbneo/neogeo.zip', 'fbneo/neocd/neogeo.zip'):
            ng_zip = target.resolve(f'{roms_rel}/{ng_sub}')
            if os.path.isfile(ng_zip) and os.path.getsize(ng_zip) > 0:
                existing_lower.setdefault('neogeo.zip', os.path.getsize(ng_zip))
    else:
        try:
            for item in target.list_dir(system_rel):
                if not item.get('is_dir') and int(item.get('size', 0)) > 0:
                    existing_lower[str(item['name']).lower()] = int(item.get('size', 0))
        except Exception:
            pass
        for sub_dir in ('fbneo', 'fbneo/neocd'):
            try:
                for item in target.list_dir(f'{roms_rel}/{sub_dir}'):
                    if not item.get('is_dir') and str(item['name']).lower() == 'neogeo.zip' and int(item.get('size', 0)) > 0:
                        existing_lower.setdefault('neogeo.zip', int(item.get('size', 0)))
            except Exception:
                pass

    entries = []
    present_cnt = 0
    req_missing = 0
    for spec in SALVIA_BIOS_REGISTRY:
        fn = spec['filename']
        size = existing_lower.get(fn.lower(), 0)
        present = size > 0
        if present:
            present_cnt += 1
        elif spec.get('required'):
            req_missing += 1
        entries.append({
            'filename': fn,
            'console': spec['console'],
            'console_name': spec['console_name'],
            'required': bool(spec.get('required')),
            'present': present,
            'size': size,
            'dest_rel': f'{system_rel}/{fn}',
        })

    return {
        'system_dir': system_rel,
        'total_count': len(entries),
        'present_count': present_cnt,
        'missing_count': len(entries) - present_cnt,
        'required_missing_count': req_missing,
        'entries': entries,
    }


def install_salvia_bios_file(target, local_file_path, canonical_entry):
    """Install a single verified BIOS file into Apps/Salvia/system/<filename> (plus fbneo/neocd rom dirs if applicable)."""
    salvia_rel = target.config.get('salvia_path', 'Apps/Salvia').strip('/') or 'Apps/Salvia'
    roms_rel = target.config.get('roms_path', f'{salvia_rel}/roms').strip('/') or f'{salvia_rel}/roms'
    canon_name = canonical_entry['filename']
    dest_rel = f'{salvia_rel}/system/{canon_name}'
    target.copy_file(local_file_path, dest_rel)
    installed_paths = [dest_rel]
    extra_subs = list(canonical_entry.get('also_roms_subdirs') or [])
    if canonical_entry.get('also_roms_subdir'):
        extra_subs.append(canonical_entry['also_roms_subdir'])
    for extra_sub in extra_subs:
        extra_rel = f'{roms_rel}/{extra_sub}/{canon_name}'
        target.copy_file(local_file_path, extra_rel)
        installed_paths.append(extra_rel)
    return installed_paths


def install_salvia_bios_from_local(target, source_path, only_missing=True):
    """Extract/scan a user-supplied local BIOS .zip/.7z/.rar or folder and install every matching
    canonical Salvia 360 BIOS file into Apps/Salvia/system/ on LocalTarget or FTPTarget.
    """
    cleaned = str(source_path or '').strip().strip('"').strip("'")
    if not cleaned or not os.path.exists(cleaned):
        raise FileNotFoundError(f'BIOS source not found: {cleaned}')

    lookup = _salvia_bios_lookup_map()
    status_before = check_salvia_bios_status(target)
    already_present = {e['filename'].lower() for e in status_before['entries'] if e['present']}

    temp_dir = None
    scan_root = cleaned
    try:
        if os.path.isfile(cleaned):
            if cleaned.lower().endswith(ARCHIVE_EXTENSIONS):
                temp_dir = tempfile.mkdtemp(prefix='c360_bios_')
                extract_input_archive(cleaned, temp_dir)
                scan_root = temp_dir
            else:
                # Single BIOS file dropped directly
                base_lo = os.path.basename(cleaned).lower()
                spec = lookup.get(base_lo)
                if not spec:
                    raise ValueError(f'Unrecognized Salvia BIOS filename: {os.path.basename(cleaned)}')
                paths = install_salvia_bios_file(target, cleaned, spec)
                return {
                    'success': True,
                    'installed': [spec['filename']],
                    'skipped': [],
                    'paths': paths,
                    'status': check_salvia_bios_status(target),
                }

        installed = []
        skipped = []
        installed_paths = []
        seen_canon = set()
        for root, _, fns in os.walk(scan_root):
            for fn in fns:
                if fn.startswith('.'):
                    continue
                spec = lookup.get(fn.lower())
                if not spec:
                    continue
                canon_lo = spec['filename'].lower()
                if canon_lo in seen_canon:
                    continue
                if only_missing and canon_lo in already_present:
                    skipped.append(spec['filename'])
                    seen_canon.add(canon_lo)
                    continue
                full = os.path.join(root, fn)
                if not os.path.isfile(full) or os.path.getsize(full) <= 0:
                    continue
                paths = install_salvia_bios_file(target, full, spec)
                installed.append(spec['filename'])
                installed_paths.extend(paths)
                seen_canon.add(canon_lo)

        return {
            'success': True,
            'installed': sorted(installed),
            'skipped': sorted(skipped),
            'paths': installed_paths,
            'status': check_salvia_bios_status(target),
        }
    finally:
        if temp_dir:
            shutil.rmtree(temp_dir, ignore_errors=True)

