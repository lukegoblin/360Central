"""
360Central — Flask Backend & REST API (`app.py`)
Coordinates Internet Archive discovery, host-staged FAT32-safe downloading, deep auto-sorting,
GOD/Xbox OG/Salvia processing, unified library scanning, non-blocking cover prefetching,
local import deployment, and BadBuilder + Apps/Aurora + Apps/Salvia drive building.
"""

from flask import (
    Flask, render_template, request, jsonify,
    session, redirect, url_for, send_file, Response, stream_with_context
)
from internetarchive import get_session
import requests
import os
import re
import sys
import html
import time
import uuid
import json
import socket
import shutil
import hashlib
import tempfile
import threading
import subprocess
import logging
from concurrent.futures import ThreadPoolExecutor
from datetime import datetime
from urllib.parse import quote, unquote

import zipfile
import xbox360_manager as x360
import ai_assistant as ai_mod
import companion_server as comp_mod
import stream_receiver as stream_mod

logging.basicConfig(level=logging.INFO)
logger = logging.getLogger(__name__)

IS_FROZEN = bool(getattr(sys, 'frozen', False))
IS_MACOS_APP = (sys.platform == 'darwin') and (IS_FROZEN or os.environ.get('C360_MACOS_APP') == '1')
IS_WINDOWS_APP = (sys.platform == 'win32') and (IS_FROZEN or os.environ.get('C360_WINDOWS_APP') == '1')
IS_DESKTOP_APP = IS_FROZEN or IS_MACOS_APP or IS_WINDOWS_APP
BASE_DIR = os.path.dirname(os.path.abspath(__file__))
RESOURCE_DIR = getattr(sys, '_MEIPASS', BASE_DIR)


def _default_user_data_dir():
    if sys.platform == 'darwin':
        return os.path.expanduser('~/Library/Application Support/360Central')
    if sys.platform == 'win32':
        local_app_data = os.environ.get('LOCALAPPDATA', '').strip()
        if local_app_data:
            return os.path.join(local_app_data, '360Central')
        return os.path.join(os.path.expanduser('~'), 'AppData', 'Local', '360Central')
    return os.path.expanduser('~/.360central')


def _resolve_data_dir():
    env_dir = os.environ.get('C360_DATA_DIR', '').strip()
    if env_dir:
        return os.path.abspath(os.path.expanduser(env_dir))
    if IS_DESKTOP_APP:
        return _default_user_data_dir()
    if os.access(BASE_DIR, os.W_OK):
        return BASE_DIR
    return _default_user_data_dir()


def _resolve_download_dir(data_dir):
    env_dl = os.environ.get('C360_DOWNLOAD_DIR', '').strip()
    if env_dl:
        return os.path.abspath(os.path.expanduser(env_dl))
    if IS_MACOS_APP or IS_WINDOWS_APP:
        return os.path.join(os.path.expanduser('~'), 'Downloads', '360Central')
    return os.path.join(data_dir, 'downloads')


DATA_DIR = _resolve_data_dir()
BASE_DOWNLOAD_DIR = _resolve_download_dir(DATA_DIR)
CACHE_DIR = os.path.join(DATA_DIR, 'cache')
ASSETS_CACHE_DIR = os.path.join(CACHE_DIR, 'assets')
PKG_CACHE_DIR = os.path.join(CACHE_DIR, 'packages')
CONFIG_FILE = os.path.join(DATA_DIR, 'config.json')
HISTORY_FILE = os.path.join(DATA_DIR, 'download_history.json')
LIBRARY_CACHE_FILE = os.path.join(CACHE_DIR, 'library_snapshot.json')
SECRET_KEY_FILE = os.path.join(DATA_DIR, '.secret_key')

for d in (DATA_DIR, BASE_DOWNLOAD_DIR, ASSETS_CACHE_DIR, PKG_CACHE_DIR):
    os.makedirs(d, exist_ok=True)

ASSET_PREFETCHER = x360.AssetPrefetcher(ASSETS_CACHE_DIR, num_workers=4)


def get_or_create_secret_key():
    env_key = os.environ.get('FLASK_SECRET_KEY')
    if env_key:
        return env_key
    try:
        if os.path.exists(SECRET_KEY_FILE):
            with open(SECRET_KEY_FILE, 'r', encoding='utf-8') as f:
                key = f.read().strip()
                if key:
                    return key
        key = os.urandom(32).hex()
        with open(SECRET_KEY_FILE, 'w', encoding='utf-8') as f:
            f.write(key)
        return key
    except IOError:
        return os.urandom(32).hex()


app = Flask(
    __name__,
    template_folder=os.path.join(RESOURCE_DIR, 'templates'),
    static_folder=os.path.join(RESOURCE_DIR, 'static'),
)
app.secret_key = get_or_create_secret_key()


@app.errorhandler(Exception)
def _handle_api_exception(exc):
    """Ensure /api/* routes always return JSON errors rather than HTML error pages."""
    from werkzeug.exceptions import HTTPException
    if request.path.startswith('/api/'):
        if isinstance(exc, HTTPException):
            return jsonify({'error': exc.description or exc.name}), exc.code
        logger.exception('Unhandled exception in API route %s', request.path)
        return jsonify({'error': f'{type(exc).__name__}: {exc}'}), 500
    if isinstance(exc, HTTPException):
        return exc
    raise exc


# ============ Console Configuration (loaded from shared/consoles.json) ============

def _load_shared_console_config():
    """Load canonical 42-system console configuration from `shared/consoles.json`
    (shared between 360Central Desktop and 360Central Xbox 360 Dashboard)."""
    candidates = [
        os.path.join(RESOURCE_DIR, 'shared', 'consoles.json'),
        os.path.join(BASE_DIR, 'shared', 'consoles.json'),
    ]
    for path in candidates:
        if os.path.isfile(path):
            with open(path, 'r', encoding='utf-8') as f:
                data = json.load(f)
                consoles = data.get('consoles') if isinstance(data, dict) else None
                if isinstance(consoles, dict) and consoles:
                    return consoles
    raise FileNotFoundError(f'Missing shared console manifest (checked: {candidates})')


CONSOLE_CONFIG = _load_shared_console_config()

# Ensures every parent and nested folder in Apps/Salvia/roms is created on build/map
SALVIA_CONSOLE_FOLDERS = sorted({
    *{cfg['folder'] for cfg in CONSOLE_CONFIG.values() if cfg.get('group') == 'salvia'},
    'fbneo', 'mame2003',
})

SPECIAL_FOLDER_KEYS = {
    'all', 'apps', 'dashboard', 'aurora', 'salvia', 'badupdate',
    'emulators', 'roms_root', 'homebrew', 'xbox360_content',
}

PACK_KEYWORDS = (
    'megathread', 'game pack', 'rom collection', 'complete pack',
    'romset', 'rom set', 'full collection', 'no-intro', 'redump',
    'tosec', '1g1r', 'full set', 'complete library', 'all games',
    'htgdb', 'champion collection'
)

METADATA_SUFFIXES = (
    '_meta.xml', '_files.xml', '_meta.sqlite', '_reviews.xml',
    '_archive.torrent', '.torrent', '.sqlite'
)

ALL_GAME_EXTENSIONS = sorted(
    {ext.lower() for cfg in CONSOLE_CONFIG.values() for ext in cfg['extensions']},
    key=len,
    reverse=True
)


def _build_unique_extension_map():
    """Build map of extensions that unambiguously belong to a single console (excludes archives & shared extensions)."""
    counts = {}
    owners = {}
    ambiguous_archives = {'.zip', '.7z', '.rar', '.gz', '.tar.gz', '.tgz'}
    for ckey, cfg in CONSOLE_CONFIG.items():
        for ext in cfg.get('readable_extensions', []):
            e = ext.lower()
            if e in ambiguous_archives:
                continue
            counts[e] = counts.get(e, 0) + 1
            owners[e] = ckey
    unique = {e: owners[e] for e, cnt in counts.items() if cnt == 1}
    unique['.iso.gz'] = 'xbox360'
    return unique


UNIQUE_CONSOLE_EXTENSIONS = _build_unique_extension_map()


def detect_single_console_for_file(filename):
    """Return a console key ONLY when the file extension maps unambiguously to a single console."""
    lower = (filename or '').lower()
    if lower.endswith('.iso.gz'):
        return 'xbox360'
    for ext in sorted(UNIQUE_CONSOLE_EXTENSIONS.keys(), key=len, reverse=True):
        if lower.endswith(ext):
            return UNIQUE_CONSOLE_EXTENSIONS[ext]
    return None


def infer_console_from_ext(console_key, ext_hint=''):
    """Resolve generic 'all'/'other'/'unspecified' library keys to a concrete console when ext_hint is unique."""
    if console_key in ('all', 'other', 'unspecified') and ext_hint:
        clean_ext = str(ext_hint).strip().lstrip('.').lower()
        inferred = detect_single_console_for_file(f'game.{clean_ext}') if clean_ext else None
        if inferred:
            return inferred
    return console_key


# ============ Configuration & History Persistence ============

config_lock = threading.Lock()
history_lock = threading.Lock()
MAX_HISTORY_ENTRIES = 500
MAX_TRACKED_TASKS = 50

DEFAULT_TARGET_SETTINGS = {
    'target_type': 'local',  # 'local' | 'ftp'
    'local_path': '',
    'ftp': {
        'host': '192.168.1.100',
        'port': 21,
        'username': 'xboxftp',
        'password': 'xboxftp',
        'device': 'Hdd1',
        'passive': True,
    },
    'txbm': dict(x360.DEFAULT_TXBM_CONFIG),
    'cover_source': 'xboxunity',
    'auto_extract_validate': True,
    'auto_sort_all_consoles': True,
}


def safe_int(val, default=0):
    try:
        return int(val)
    except (TypeError, ValueError):
        return default


def clean_user_path(val):
    cleaned = str(val or '').strip().strip('"').strip("'")
    if not cleaned:
        return ''
    expanded = os.path.expandvars(os.path.expanduser(cleaned))
    return os.path.abspath(expanded)


def _atomic_write_json(filepath, data):
    parent = os.path.dirname(os.path.abspath(filepath))
    os.makedirs(parent, exist_ok=True)
    fd, tmp_path = tempfile.mkstemp(prefix='.tmp_', suffix='.json', dir=parent)
    try:
        with os.fdopen(fd, 'w', encoding='utf-8') as f:
            json.dump(data, f, indent=2)
        os.replace(tmp_path, filepath)
    except Exception:
        if os.path.exists(tmp_path):
            try:
                os.remove(tmp_path)
            except OSError:
                pass
        raise


def _merge_target_defaults(raw):
    merged = {
        'target_type': DEFAULT_TARGET_SETTINGS['target_type'],
        'local_path': DEFAULT_TARGET_SETTINGS['local_path'],
        'ftp': dict(DEFAULT_TARGET_SETTINGS['ftp']),
        'txbm': dict(DEFAULT_TARGET_SETTINGS['txbm']),
        'cover_source': DEFAULT_TARGET_SETTINGS['cover_source'],
        'auto_extract_validate': DEFAULT_TARGET_SETTINGS['auto_extract_validate'],
        'auto_sort_all_consoles': DEFAULT_TARGET_SETTINGS['auto_sort_all_consoles'],
    }
    if isinstance(raw, dict):
        if raw.get('target_type') in ('local', 'ftp'):
            merged['target_type'] = raw['target_type']
        if isinstance(raw.get('local_path'), str):
            merged['local_path'] = raw['local_path']
        if isinstance(raw.get('ftp'), dict):
            merged['ftp'].update(raw['ftp'])
        if isinstance(raw.get('txbm'), dict):
            merged['txbm'].update(x360._migrate_txbm_config(raw['txbm']))
        if raw.get('cover_source') in ('xboxunity', 'libretro'):
            merged['cover_source'] = raw['cover_source']
        if 'auto_extract_validate' in raw:
            merged['auto_extract_validate'] = bool(raw['auto_extract_validate'])
        if 'auto_sort_all_consoles' in raw:
            merged['auto_sort_all_consoles'] = bool(raw['auto_sort_all_consoles'])
    return merged


def _merge_stream_settings(raw):
    merged = {
        'obs_enabled': False,
        'pc_upscale_720p': True,
    }
    if isinstance(raw, dict):
        if 'obs_enabled' in raw:
            merged['obs_enabled'] = bool(raw['obs_enabled'])
        if 'pc_upscale_720p' in raw:
            merged['pc_upscale_720p'] = bool(raw['pc_upscale_720p'])
    return merged


def load_config():
    if os.path.exists(CONFIG_FILE):
        try:
            with open(CONFIG_FILE, 'r', encoding='utf-8') as f:
                data = json.load(f)
                if isinstance(data, dict):
                    data.setdefault('download_folders', {})
                    data['target'] = _merge_target_defaults(data.get('target') or data.get('xbox360_manager'))
                    data['ai'] = ai_mod.merge_ai_settings(data.get('ai'))
                    data['stream_settings'] = _merge_stream_settings(data.get('stream_settings'))
                    return data
        except (json.JSONDecodeError, IOError) as e:
            logger.warning(f"Failed to load config.json: {e}")
    return {
        'download_folders': {},
        'target': _merge_target_defaults(None),
        'ai': ai_mod.merge_ai_settings(None),
        'stream_settings': _merge_stream_settings(None),
    }


def _save_config_unlocked(config):
    try:
        _atomic_write_json(CONFIG_FILE, config)
    except (IOError, OSError) as e:
        logger.error(f"Failed to save config: {e}")


CONFIG = load_config()


def get_download_folder(key):
    with config_lock:
        return CONFIG.get('download_folders', {}).get(key, '')


def _ensure_mounted_dir(path):
    """Create directory only if it does not sit on an unplugged external volume."""
    if not path:
        return
    if _is_unmounted_external_path(path):
        raise FileNotFoundError(
            f"Target drive '{path}' is not currently connected. "
            f"Plug in your USB/HDD drive or select another target."
        )
    os.makedirs(path, exist_ok=True)


def set_download_folder(key, folder_path):
    cleaned = clean_user_path(folder_path)
    if cleaned:
        _ensure_mounted_dir(cleaned)
    with config_lock:
        folders = CONFIG.setdefault('download_folders', {})
        if cleaned:
            folders[key] = cleaned
        else:
            folders.pop(key, None)
        _save_config_unlocked(CONFIG)
    return cleaned


def get_all_download_folders():
    with config_lock:
        return dict(CONFIG.get('download_folders', {}))


def get_target_settings():
    with config_lock:
        return _merge_target_defaults(CONFIG.get('target'))


def update_target_settings(patch):
    with config_lock:
        current = _merge_target_defaults(CONFIG.get('target'))
        if isinstance(patch, dict):
            if patch.get('target_type') in ('local', 'ftp'):
                current['target_type'] = patch['target_type']
            if 'local_path' in patch and isinstance(patch['local_path'], str):
                current['local_path'] = clean_user_path(patch['local_path'])
            if isinstance(patch.get('ftp'), dict):
                current['ftp'].update(patch['ftp'])
                current['ftp']['port'] = safe_int(current['ftp'].get('port', 21), 21)
                current['ftp']['passive'] = bool(current['ftp'].get('passive', True))
            if isinstance(patch.get('txbm'), dict):
                current['txbm'].update(patch['txbm'])
            if patch.get('cover_source') in ('xboxunity', 'libretro'):
                current['cover_source'] = patch['cover_source']
            if 'auto_extract_validate' in patch:
                current['auto_extract_validate'] = bool(patch['auto_extract_validate'])
            if 'auto_sort_all_consoles' in patch:
                current['auto_sort_all_consoles'] = bool(patch['auto_sort_all_consoles'])
        CONFIG['target'] = current
        _save_config_unlocked(CONFIG)
    if 'invalidate_library_cache' in globals():
        invalidate_library_cache()
    return current


def get_stream_settings():
    with config_lock:
        return _merge_stream_settings(CONFIG.get('stream_settings'))


def update_stream_settings(patch):
    with config_lock:
        current = _merge_stream_settings(CONFIG.get('stream_settings'))
        if isinstance(patch, dict):
            current = _merge_stream_settings({**current, **patch})
        CONFIG['stream_settings'] = current
        _save_config_unlocked(CONFIG)
        return current


def get_ai_settings():
    """Return current AI Assistant configuration (toggled OFF by default)."""
    with config_lock:
        return ai_mod.merge_ai_settings(CONFIG.get('ai'))


def update_ai_settings(patch):
    """Persist AI Assistant configuration updates into config.json."""
    with config_lock:
        current = ai_mod.merge_ai_settings(CONFIG.get('ai'))
        if isinstance(patch, dict):
            current = ai_mod.merge_ai_settings({**current, **patch})
        CONFIG['ai'] = current
        _save_config_unlocked(CONFIG)
        return current


def get_large_files_dir():
    """Return host directory where oversized (>=4 GB) raw files are saved when FAT32 cannot hold them."""
    return os.path.join(BASE_DOWNLOAD_DIR, 'LargeFiles')


def map_all_paths_to_drive(drive_root):
    """Create the full drive layout and map Apps/Aurora, Apps/Salvia, Apps/Salvia/roms/<consoleid>,
    BadUpdatePayload, Emulators, Games Xbox, Games Xbox360, Homebrew, Downloads, and Content onto a USB/HDD."""
    drive_abs = clean_user_path(drive_root)
    if not drive_abs:
        raise ValueError('Drive root path is required.')

    strip_su = get_target_settings().get('txbm', {}).get('strip_system_update', True)
    v4_txbm = {**x360.DEFAULT_TXBM_CONFIG, 'strip_system_update': bool(strip_su)}
    target = x360.LocalTarget(drive_abs, txbm_config=v4_txbm)
    has_aurora_dir = os.path.isdir(target.resolve(v4_txbm.get('aurora_path', 'Apps/Aurora')))
    target.init_structure(salvia_console_folders=SALVIA_CONSOLE_FOLDERS, include_aurora=has_aurora_dir)

    roms_rel = target.config['roms_path']  # Apps/Salvia/roms
    new_folders = {
        'all': target.resolve(target.config['downloads_path']),            # <DRIVE>/Downloads
        'apps': target.resolve(target.config['apps_path']),                # <DRIVE>/Apps
        'dashboard': target.resolve(target.config['dashboard_path']),      # <DRIVE>/Apps/360Central
        'aurora': target.resolve(target.config['aurora_path']),            # <DRIVE>/Apps/Aurora
        'salvia': target.resolve(target.config['salvia_path']),            # <DRIVE>/Apps/Salvia
        'badupdate': target.resolve(target.config['badupdate_path']),      # <DRIVE>/BadUpdatePayload
        'emulators': target.resolve(target.config['emulators_path']),      # <DRIVE>/Emulators
        'roms_root': target.resolve(roms_rel),                             # <DRIVE>/Apps/Salvia/roms
        'homebrew': target.resolve(target.config['homebrew_path']),        # <DRIVE>/Homebrew
        'xbox360': target.resolve(target.config['xbox360_games_path']),    # <DRIVE>/Games Xbox360
        'xbox360_content': target.resolve(target.config['content_path']),  # <DRIVE>/Content/0000000000000000
        'xbox_og': target.resolve(target.config['xbox_og_path']),          # <DRIVE>/Games Xbox
    }
    for key, cfg in CONSOLE_CONFIG.items():
        if cfg.get('group') == 'salvia':
            new_folders[key] = target.resolve(roms_rel, cfg['folder'])

    with config_lock:
        CONFIG['download_folders'] = dict(new_folders)
        t_cfg = _merge_target_defaults(CONFIG.get('target'))
        t_cfg['target_type'] = 'local'
        t_cfg['local_path'] = drive_abs
        t_cfg['txbm'] = dict(target.config)
        CONFIG['target'] = t_cfg
        _save_config_unlocked(CONFIG)

    return new_folders, t_cfg


def _is_unmounted_external_path(path):
    """Return True if path points to an unplugged external volume (e.g. /Volumes/NO NAME on macOS)."""
    if not path:
        return False
    norm = os.path.normpath(path)
    if sys.platform == 'darwin':
        if norm.startswith('/Volumes/'):
            parts = norm.split('/')
            # parts: ['', 'Volumes', '<VolName>', ...]
            if len(parts) >= 3 and parts[2]:
                vol_root = os.path.join('/Volumes', parts[2])
                try:
                    return not os.path.isdir(vol_root)
                except OSError:
                    return True
    elif sys.platform == 'win32':
        drive, _ = os.path.splitdrive(norm)
        if drive and len(drive) == 2 and drive[1] == ':':
            return not os.path.exists(drive + '\\')
    elif sys.platform.startswith('linux'):
        for prefix in ('/media/', '/run/media/', '/mnt/'):
            if norm.startswith(prefix):
                parts = norm[len(prefix):].split('/')
                depth = 2 if prefix == '/run/media/' else 1
                if len(parts) >= depth and all(parts[:depth]):
                    mount_root = os.path.join(prefix, *parts[:depth])
                    try:
                        return not os.path.isdir(mount_root)
                    except OSError:
                        return True
    return False


def build_active_target(override=None, create_if_missing=True):
    """Instantiate either LocalTarget or FTPTarget based on persisted (or overridden) target settings."""
    settings = get_target_settings()
    if isinstance(override, dict):
        settings = _merge_target_defaults({**settings, **override})

    if settings['target_type'] == 'ftp':
        ftp_cfg = settings['ftp']
        host = str(ftp_cfg.get('host', '')).strip()
        if not host:
            raise ValueError('FTP host IP address is required.')
        return x360.FTPTarget(
            host=host,
            port=safe_int(ftp_cfg.get('port', 21), 21),
            username=ftp_cfg.get('username', 'xboxftp'),
            password=ftp_cfg.get('password', 'xboxftp'),
            device=ftp_cfg.get('device', 'Hdd1'),
            passive=ftp_cfg.get('passive', True),
            txbm_config=settings['txbm'],
        )

    local_path = settings.get('local_path', '').strip() or BASE_DOWNLOAD_DIR
    if _is_unmounted_external_path(local_path):
        if not create_if_missing:
            return None
        raise FileNotFoundError(
            f"Target drive '{local_path}' is not currently connected. "
            f"Plug in your USB/HDD drive or select another target."
        )
    if create_if_missing:
        os.makedirs(local_path, exist_ok=True)
    elif not os.path.isdir(local_path):
        return None
    return x360.LocalTarget(local_path, txbm_config=settings['txbm'])


def get_xbox360_games_dir():
    custom = get_download_folder('xbox360')
    if custom:
        return custom
    settings = get_target_settings()
    if settings['target_type'] == 'local' and settings.get('local_path'):
        return x360.LocalTarget(settings['local_path'], settings['txbm']).resolve(
            settings['txbm'].get('xbox360_games_path', 'Games Xbox360')
        )
    return os.path.join(BASE_DOWNLOAD_DIR, 'Games Xbox360')


def get_xbox_content_dir():
    custom = get_download_folder('xbox360_content')
    if custom:
        return custom
    settings = get_target_settings()
    if settings['target_type'] == 'local' and settings.get('local_path'):
        return x360.LocalTarget(settings['local_path'], settings['txbm']).resolve(
            settings['txbm'].get('content_path', 'Content/0000000000000000')
        )
    return os.path.join(BASE_DOWNLOAD_DIR, 'Content', '0000000000000000')


def get_xbox_og_dir():
    custom = get_download_folder('xbox_og')
    if custom:
        return custom
    settings = get_target_settings()
    if settings['target_type'] == 'local' and settings.get('local_path'):
        return x360.LocalTarget(settings['local_path'], settings['txbm']).resolve(
            settings['txbm'].get('xbox_og_path', 'Games Xbox')
        )
    return os.path.join(BASE_DOWNLOAD_DIR, 'Games Xbox')


def get_unspecified_downloads_dir():
    """Default destination for All Consoles / unspecified files (e.g. .zip): <DRIVE>/Downloads."""
    custom = get_download_folder('all')
    if custom:
        return custom
    settings = get_target_settings()
    if settings['target_type'] == 'local' and settings.get('local_path'):
        return x360.LocalTarget(settings['local_path'], settings['txbm']).resolve(
            settings['txbm'].get('downloads_path', 'Downloads')
        )
    return os.path.join(BASE_DOWNLOAD_DIR, 'Downloads')


def resolve_console_download_dir(console, search_console='', filename='', auto_sort_all=True):
    """Determine destination directory for a download.
    When downloading from a specific console search, always honor that search_console.
    When downloading from an 'All Consoles' search:
      - If auto_sort_all is True and the extension uniquely belongs to a single console, route there.
      - Otherwise (unspecified / .zip / shared extensions, or auto_sort_all is False), send to <DRIVE>/Downloads.
    """
    if search_console and search_console != 'all' and search_console in CONSOLE_CONFIG:
        console = search_console
    elif search_console == 'all':
        if auto_sort_all:
            single = detect_single_console_for_file(filename)
            if single:
                console = single
            else:
                return get_unspecified_downloads_dir(), 'unspecified'
        else:
            return get_unspecified_downloads_dir(), 'all'

    if console == 'xbox360':
        return get_xbox360_games_dir(), 'xbox360'
    if console == 'xbox_og':
        return get_xbox_og_dir(), 'xbox_og'

    custom = get_download_folder(console)
    if custom:
        return custom, console

    if console in CONSOLE_CONFIG and CONSOLE_CONFIG[console].get('group') == 'salvia':
        roms_root = get_download_folder('roms_root')
        if roms_root:
            return os.path.join(roms_root, CONSOLE_CONFIG[console]['folder']), console
        settings = get_target_settings()
        if settings['target_type'] == 'local' and settings.get('local_path'):
            return x360.LocalTarget(settings['local_path'], settings['txbm']).resolve(
                settings['txbm'].get('roms_path', 'Apps/Salvia/roms'),
                CONSOLE_CONFIG[console]['folder']
            ), console
        return os.path.join(BASE_DOWNLOAD_DIR, 'Apps', 'Salvia', 'roms', CONSOLE_CONFIG[console]['folder']), console

    return get_unspecified_downloads_dir(), 'unspecified'


# ============ Download History ============

def load_history():
    if os.path.exists(HISTORY_FILE):
        try:
            with open(HISTORY_FILE, 'r', encoding='utf-8') as f:
                data = json.load(f)
                if isinstance(data, list):
                    return data[:MAX_HISTORY_ENTRIES]
        except (json.JSONDecodeError, IOError):
            pass
    return []


def _save_history_unlocked(entries):
    try:
        _atomic_write_json(HISTORY_FILE, entries)
    except (IOError, OSError) as e:
        logger.error(f"Failed to save download history: {e}")


DOWNLOAD_HISTORY = load_history()


def record_history_entry(identifier, filename, console, status, destination='', size=0, error='', note=''):
    console_name = (
        'Downloads (All Consoles)' if console == 'all'
        else ('Downloads (Unspecified)' if console == 'unspecified'
              else CONSOLE_CONFIG.get(console, {}).get('name', 'Other'))
    )
    entry = {
        'id': uuid.uuid4().hex[:10],
        'identifier': identifier,
        'filename': filename,
        'saved_name': os.path.basename(destination) if destination else os.path.basename(filename.replace('\\', '/')),
        'console': console,
        'console_name': console_name,
        'destination': destination,
        'size': safe_int(size, 0),
        'status': status,
        'error': error,
        'note': note,
        'timestamp': datetime.now().isoformat(),
        'archive_url': f"https://archive.org/details/{quote(identifier)}" if identifier else '',
    }
    with history_lock:
        DOWNLOAD_HISTORY.insert(0, entry)
        del DOWNLOAD_HISTORY[MAX_HISTORY_ENTRIES:]
        _save_history_unlocked(DOWNLOAD_HISTORY)
    if status == 'completed':
        invalidate_library_cache()
    return entry


def get_history_entries(status_filter='all', query=''):
    q = (query or '').strip().lower()
    st = (status_filter or 'all').strip().lower()
    with history_lock:
        snapshot = [dict(e) for e in DOWNLOAD_HISTORY]

    total = len(snapshot)
    results = []
    for entry in snapshot:
        if st != 'all' and entry.get('status') != st:
            continue
        if q:
            haystack = ' '.join(
                str(entry.get(k, '')) for k in ('filename', 'saved_name', 'identifier', 'console_name', 'destination')
            ).lower()
            if q not in haystack:
                continue
        results.append(entry)
    return results, total


def clear_history_entries():
    with history_lock:
        DOWNLOAD_HISTORY.clear()
        _save_history_unlocked(DOWNLOAD_HISTORY)


def delete_history_entry(entry_id):
    with history_lock:
        before = len(DOWNLOAD_HISTORY)
        DOWNLOAD_HISTORY[:] = [e for e in DOWNLOAD_HISTORY if e.get('id') != entry_id]
        removed = len(DOWNLOAD_HISTORY) < before
        if removed:
            _save_history_unlocked(DOWNLOAD_HISTORY)
    return removed


# ============ Internet Archive Helpers ============

def authenticate_ia(email, password):
    try:
        from internetarchive.config import get_auth_config
        from internetarchive.exceptions import AuthenticationError
        try:
            return get_auth_config(email, password)
        except AuthenticationError as exc:
            raise ValueError('Invalid Internet Archive email or password.') from exc
    except ImportError:
        pass

    resp = requests.post(
        'https://archive.org/services/xauthn/',
        params={'op': 'login'},
        data={'email': email, 'password': password},
        headers={'User-Agent': '360Central/1.0'},
        timeout=20,
    )
    resp.raise_for_status()
    payload = resp.json()
    if not payload.get('success'):
        raise ValueError('Invalid Internet Archive email or password.')

    values = payload.get('values', {})
    return {
        's3': values.get('s3', {}),
        'cookies': values.get('cookies', {}),
        'general': {'screenname': values.get('screenname') or email},
    }


def build_ia_session(auth_config=None):
    cfg = {'general': {'user_agent_suffix': '360Central/1.0'}}
    if isinstance(auth_config, dict):
        if auth_config.get('s3'):
            cfg['s3'] = auth_config['s3']
        if auth_config.get('cookies'):
            cfg['cookies'] = auth_config['cookies']
        screenname = auth_config.get('general', {}).get('screenname')
        if screenname:
            cfg['general']['screenname'] = screenname

    ia_sess = get_session(config=cfg)
    if isinstance(auth_config, dict) and isinstance(auth_config.get('cookies'), dict):
        for k, v in auth_config['cookies'].items():
            if v:
                ia_sess.cookies.set(k, str(v), domain='.archive.org')
    return ia_sess


def get_current_ia_session():
    return build_ia_session(session.get('ia_auth_config'))


def normalize_str(val, default=''):
    if val is None:
        return default
    if isinstance(val, list):
        return ', '.join(str(v) for v in val if v is not None) or default
    return str(val)


def strip_html(text):
    return re.sub(r'\s+', ' ', re.sub(r'<[^>]+>', ' ', text)).strip() if text else ''


_XBOX360_STFS_TU_RE = re.compile(r'(^|/)tu[0-9a-f_]{6,}|(^|/)000b0000/', re.IGNORECASE)
_XBOX360_STFS_DLC_RE = re.compile(r'(^|/)00000002/|(^|/)[0-9a-f]{32,42}$', re.IGNORECASE)


def _is_xbox360_stfs_addon_filename(filename):
    norm = str(filename or '').replace('\\', '/').strip('/')
    if not norm:
        return False
    base = norm.rsplit('/', 1)[-1]
    if '.' in base:
        ext = os.path.splitext(base)[1].lower()
        if ext in ('.xcp', '.stfs', '.pirs', '.live', '.con', '.tu'):
            return True
        if not base.lower().startswith('tu_'):
            return False
    return bool(_XBOX360_STFS_TU_RE.search(norm) or _XBOX360_STFS_DLC_RE.search(norm))


def match_file_extension(filename, console='all'):
    lower = filename.lower()
    if any(lower.endswith(s) for s in METADATA_SUFFIXES):
        return '', []

    if console != 'all' and console in CONSOLE_CONFIG:
        exts = sorted(CONSOLE_CONFIG[console]['extensions'], key=len, reverse=True)
        for ext in exts:
            if lower.endswith(ext.lower()):
                return ext.lstrip('.'), [console]
        if console == 'xbox360' and _is_xbox360_stfs_addon_filename(filename):
            return 'stfs', ['xbox360']
        return '', []

    for ext in ALL_GAME_EXTENSIONS:
        if lower.endswith(ext):
            matched_consoles = [k for k, c in CONSOLE_CONFIG.items() if ext in {e.lower() for e in c['extensions']}]
            return ext.lstrip('.'), matched_consoles
    if _is_xbox360_stfs_addon_filename(filename):
        return 'stfs', ['xbox360']
    return '', []


def resolve_download_path(download_dir, archive_filename, avoid_overwrite=False):
    base_abs = os.path.abspath(download_dir)
    normalized = archive_filename.replace('\\', '/').strip('/')
    parts = [x360.sanitize_folder_name(p) for p in normalized.split('/') if p and p not in ('.', '..')]
    rel_path = parts[-1] if parts else 'downloaded_file'
    candidate = os.path.abspath(os.path.join(base_abs, rel_path))
    if not x360.is_within_dir(candidate, base_abs, allow_equal=False):
        raise ValueError(f"Unsafe target path: {archive_filename}")
    if avoid_overwrite and os.path.exists(candidate):
        stem, ext = os.path.splitext(rel_path)
        if len(parts) > 1:
            prefixed = f"{parts[-2]}_{rel_path}"
            cand2 = os.path.abspath(os.path.join(base_abs, prefixed))
            if x360.is_within_dir(cand2, base_abs, allow_equal=False) and not os.path.exists(cand2):
                return cand2
            stem, ext = os.path.splitext(prefixed)
        counter = 1
        while True:
            alt = os.path.abspath(os.path.join(base_abs, f"{stem}_{counter}{ext}"))
            if x360.is_within_dir(alt, base_abs, allow_equal=False) and not os.path.exists(alt):
                return alt
            counter += 1
    return candidate


def _sanitize_solr_term(term):
    safe = re.sub(r'[+\-!(){}\[\]^~?:\\"/]', ' ', str(term or '')).strip()
    tokens = [tok.lower() if tok in ('AND', 'OR', 'NOT') else tok for tok in safe.split()]
    return ' '.join(tokens).strip()


def build_solr_query(
    query,
    console='all',
    search_type='all',
    keywords=None,
    keyword_mode='any',
    exclude_keywords=None,
):
    parts = []
    clean_query = _sanitize_solr_term(query)
    if clean_query:
        parts.append(f'({clean_query})')

    if isinstance(keywords, str):
        keywords = [k.strip() for k in re.split(r'[,;]+', keywords) if k.strip()]
    if isinstance(keywords, list):
        clean_kws = [_sanitize_solr_term(k) for k in keywords if _sanitize_solr_term(k)]
        if clean_kws:
            joiner = ' AND ' if str(keyword_mode or 'any').lower() == 'all' else ' OR '
            kw_terms = [f'"{k}"' if ' ' in k else k for k in clean_kws[:12]]
            parts.append('(' + joiner.join(kw_terms) + ')')

    if console != 'all' and console in CONSOLE_CONFIG:
        terms = CONSOLE_CONFIG[console]['search_terms']
        parts.append('(' + ' OR '.join(f'"{t}"' for t in terms) + ')')

    if search_type == 'packs':
        pack_clause = ' OR '.join(f'"{t}"' for t in (
            'no-intro', 'redump', 'romset', 'rom set', 'megathread',
            'game pack', 'rom collection', 'complete', 'tosec', '1g1r', 'full set'
        ))
        parts.append(f'({pack_clause})')
    elif search_type == 'games':
        exclude_clause = ' OR '.join(f'"{t}"' for t in (
            'no-intro', 'redump', 'romset', 'rom set', 'megathread',
            'tosec', '1g1r', 'full set', 'complete set', 'rom collection'
        ))
        parts.append(f'-title:({exclude_clause})')
    elif search_type == 'dlc':
        dlc_clause = ' OR '.join(f'"{t}"' for t in (
            'dlc', 'downloadable content', 'map pack', 'expansion',
            'season pass', 'add-on', 'addon', 'content pack', '00000002'
        ))
        parts.append(f'({dlc_clause})')
    elif search_type == 'compat':
        compat_clause = ' OR '.join(f'"{t}"' for t in (
            'compatibility pack', 'compat pack', 'hd texture', 'hd content',
            'install disc', 'content pack', 'data pack', 'disc 2', 'multiplayer update'
        ))
        parts.append(f'({compat_clause})')
    elif search_type == 'tu':
        tu_clause = ' OR '.join(f'"{t}"' for t in (
            'title update', 'title updates', '000b0000', 'tu update', 'xbox 360 update'
        ))
        parts.append(f'({tu_clause})')
    elif search_type == 'addons':
        addon_clause = ' OR '.join(f'"{t}"' for t in (
            'dlc', 'compatibility pack', 'title update', 'content pack',
            'map pack', 'expansion', 'hd texture', '00000002', '000b0000'
        ))
        parts.append(f'({addon_clause})')

    if isinstance(exclude_keywords, str):
        exclude_keywords = [k.strip() for k in re.split(r'[,;]+', exclude_keywords) if k.strip()]
    if isinstance(exclude_keywords, list):
        clean_ex = [_sanitize_solr_term(k) for k in exclude_keywords if _sanitize_solr_term(k)]
        if clean_ex:
            ex_terms = [f'"{k}"' if ' ' in k else k for k in clean_ex[:12]]
            parts.append('-title:(' + ' OR '.join(ex_terms) + ')')

    positive_parts = [p for p in parts if not p.startswith('-title:')]
    if not positive_parts:
        return None
    parts.append('mediatype:(software OR data)')
    return ' AND '.join(parts)


def run_ia_search(
    query,
    console='all',
    search_type='all',
    page=1,
    limit=25,
    ia_session=None,
    keywords=None,
    keyword_mode='any',
    exclude_keywords=None,
    sort_by='downloads',
):
    solr_query = build_solr_query(
        query,
        console=console,
        search_type=search_type,
        keywords=keywords,
        keyword_mode=keyword_mode,
        exclude_keywords=exclude_keywords,
    )
    if not solr_query:
        return {'error': 'Enter a search term, keyword, or pick a console.'}, 400

    page = max(1, safe_int(page, 1))
    limit = min(50, max(1, safe_int(limit, 25)))

    params = {
        'q': solr_query,
        'fl[]': [
            'identifier', 'title', 'creator', 'description',
            'mediatype', 'item_size', 'downloads', 'files_count', 'date', 'collection'
        ],
        'rows': limit,
        'page': page,
        'output': 'json',
    }
    sort_key = str(sort_by or 'downloads').strip().lower()
    if sort_key == 'date':
        params['sort[]'] = 'date desc'
    elif sort_key != 'relevance':
        params['sort[]'] = 'downloads desc'

    ia_session = ia_session or get_current_ia_session()
    resp = ia_session.get('https://archive.org/advancedsearch.php', params=params, timeout=30)
    resp.raise_for_status()
    response_obj = resp.json().get('response', {})
    total = safe_int(response_obj.get('numFound', 0))
    docs = response_obj.get('docs', [])

    items = []
    for doc in docs:
        identifier = doc.get('identifier', '')
        if not identifier:
            continue
        title = normalize_str(doc.get('title'), identifier)
        creator = normalize_str(doc.get('creator'), 'Unknown')
        raw_desc = strip_html(normalize_str(doc.get('description'), ''))
        description = raw_desc[:200] + ('...' if len(raw_desc) > 200 else '')
        raw_fc = doc.get('files_count')
        file_count = safe_int(raw_fc, -1) if raw_fc is not None else -1
        haystack = f"{identifier} {title} {raw_desc}".lower()
        is_pack = any(kw in haystack for kw in PACK_KEYWORDS) or file_count >= 25

        items.append({
            'identifier': identifier,
            'title': title,
            'creator': creator,
            'description': description,
            'file_count': file_count,
            'size': safe_int(doc.get('item_size', 0)),
            'downloads': safe_int(doc.get('downloads', 0)),
            'date': normalize_str(doc.get('date'), '')[:10],
            'is_pack': is_pack,
            'archive_url': f"https://archive.org/details/{quote(identifier)}",
        })

    if search_type == 'all':
        items.sort(key=lambda x: (not x['is_pack'], -x['downloads']))

    return {
        'query': query,
        'console': console,
        'search_type': search_type,
        'total': total,
        'page': page,
        'limit': limit,
        'items': items,
    }, 200


# ============ Authentication Routes ============

@app.route('/login')
def login():
    if session.get('ia_username'):
        return redirect(url_for('index'))
    return render_template('login.html', error=None)


@app.route('/auth', methods=['POST'])
def auth():
    wants_json = request.is_json or 'application/json' in request.headers.get('Accept', '')
    data = (request.get_json(silent=True) or {}) if request.is_json else request.form
    email = (data.get('username') or data.get('email') or '').strip()
    password = (data.get('password') or '').strip()

    if not email or not password:
        msg = 'Internet Archive email and password are required.'
        if wants_json:
            return jsonify({'error': msg}), 400
        return render_template('login.html', error=msg), 400

    try:
        auth_cfg = authenticate_ia(email, password)
        screenname = auth_cfg.get('general', {}).get('screenname') or email
        session['ia_username'] = screenname
        session['ia_email'] = email
        session['ia_auth_config'] = auth_cfg
        session['ia_guest'] = False
        session['ia_authenticated'] = True
        if wants_json:
            return jsonify({'success': True, 'username': screenname})
        return redirect(url_for('index'))
    except ValueError as e:
        if wants_json:
            return jsonify({'error': str(e)}), 401
        return render_template('login.html', error=str(e)), 401
    except requests.exceptions.RequestException as e:
        msg = f'Could not reach archive.org: {e}'
        if wants_json:
            return jsonify({'error': msg}), 502
        return render_template('login.html', error=msg), 502
    except Exception as e:
        msg = f'Authentication failed: {e}'
        if wants_json:
            return jsonify({'error': msg}), 500
        return render_template('login.html', error=msg), 500


@app.route('/auth/guest', methods=['POST'])
def auth_guest():
    session.clear()
    session['ia_username'] = 'Guest'
    session['ia_auth_config'] = None
    session['ia_guest'] = True
    session['ia_authenticated'] = False
    return redirect(url_for('index'))


@app.route('/logout')
def logout():
    session.clear()
    return redirect(url_for('login'))


@app.route('/')
def index():
    username = session.get('ia_username')
    if not username:
        return redirect(url_for('login'))
    return render_template(
        'index.html',
        username=username,
        is_guest=session.get('ia_guest', False),
        consoles=CONSOLE_CONFIG
    )


def require_session():
    return None if session.get('ia_username') else (jsonify({'error': 'Not authenticated'}), 401)


# ============ Search & Item Endpoints ============

@app.route('/api/search', methods=['POST'])
def search():
    auth_err = require_session()
    if auth_err:
        return auth_err
    data = request.get_json(silent=True) or {}
    try:
        result, status = run_ia_search(
            query=data.get('query', ''),
            console=data.get('console', 'all'),
            search_type=data.get('search_type', 'all'),
            page=data.get('page', 1),
            limit=data.get('limit', 25)
        )
        return jsonify(result), status
    except Exception as e:
        logger.exception("Search error")
        return jsonify({'error': str(e)}), 500


@app.route('/api/item/<identifier>/files')
def get_item_files(identifier):
    auth_err = require_session()
    if auth_err:
        return auth_err

    console = request.args.get('console', 'all')
    filter_q = request.args.get('q', '').strip().lower()
    game_only = request.args.get('game_only', 'true').lower() != 'false'
    max_files = min(2000, max(50, safe_int(request.args.get('limit', 500), 500)))

    try:
        ia_session = get_current_ia_session()
        item = ia_session.get_item(identifier)

        if not getattr(item, 'exists', True):
            return jsonify({'error': f'Item "{identifier}" was not found.'}), 404
        item_meta = getattr(item, 'item_metadata', {}) or {}
        if item_meta.get('is_dark'):
            return jsonify({'error': 'This item was removed (dark) on Internet Archive.'}), 410

        raw_files = item.files if isinstance(item.files, list) else []
        meta = getattr(item, 'metadata', {}) or {}
        restricted = bool(meta.get('access-restricted-item')) or any(
            str(f.get('private', '')).lower() == 'true' for f in raw_files
        )

        matched_files = []
        for f in raw_files:
            name = f.get('name', '')
            if not name:
                continue
            source = f.get('source', '')
            lower_name = name.lower()
            if game_only and (source == 'metadata' or any(lower_name.endswith(s) for s in METADATA_SUFFIXES)):
                continue

            ext, matched_consoles = match_file_extension(name, console=console)
            is_game = bool(matched_consoles)
            if game_only and not is_game:
                continue
            if filter_q and filter_q not in lower_name:
                continue
            if not ext and '.' in name:
                ext = name.rsplit('.', 1)[-1].lower()

            matched_files.append({
                'name': name,
                'size': safe_int(f.get('size', 0)),
                'extension': ext,
                'browsable': is_browsable_ia_archive(name),
            })

        matched_files.sort(key=lambda x: x['name'].lower())
        return jsonify({
            'identifier': identifier,
            'title': normalize_str(meta.get('title'), identifier),
            'restricted': restricted,
            'total_item_files': len(raw_files),
            'matched_count': len(matched_files),
            'truncated': len(matched_files) > max_files,
            'files': matched_files[:max_files],
        })
    except Exception as e:
        logger.exception(f"Error fetching files for {identifier}")
        return jsonify({'error': str(e)}), 500


# ============ Remote Internet Archive Pack ("View Contents") Browsing ============

BROWSABLE_ARCHIVE_EXTS = ('.tar.gz', '.tgz', '.zip', '.7z', '.rar', '.tar')
_ia_archive_cache = {}          # (identifier, archive_filename) -> {'ts': float, 'entries': list, 'supported': bool, 'error': str}
_ia_archive_cache_lock = threading.Lock()
_IA_ARCHIVE_CACHE_TTL = 900     # 15 minutes
_IA_ARCHIVE_CACHE_MAX = 40


def is_browsable_ia_archive(filename):
    low = str(filename or '').strip().lower()
    return any(low.endswith(ext) for ext in BROWSABLE_ARCHIVE_EXTS)


def split_ia_archive_member_path(filename):
    """If `filename` addresses a file inside an IA archive (e.g. 'roms/n64.zip/USA/Mario.z64'),
    return `(archive_path, inner_path)`. Otherwise return `(None, normalized_filename)`."""
    norm = str(filename or '').replace('\\', '/').strip('/')
    if '/' not in norm:
        return None, norm
    parts = norm.split('/')
    for idx in range(len(parts) - 1):
        seg_low = parts[idx].lower()
        if any(seg_low.endswith(ext) for ext in BROWSABLE_ARCHIVE_EXTS):
            archive_path = '/'.join(parts[:idx + 1])
            inner_path = '/'.join(parts[idx + 1:])
            if inner_path:
                return archive_path, inner_path
    return None, norm


def build_ia_download_url(identifier, filename):
    """Construct the canonical Internet Archive download URL for either a top-level file
    or an individual file inside a browsable ROM pack archive."""
    archive_path, inner_path = split_ia_archive_member_path(filename)
    if archive_path and inner_path:
        return (
            f"https://archive.org/download/{quote(identifier)}/"
            f"{quote(archive_path, safe='/')}/{quote(inner_path, safe='')}"
        )
    return f"https://archive.org/download/{quote(identifier)}/{quote(str(filename or '').strip('/'), safe='/')}"


def _parse_ia_size_cell(raw):
    s = str(raw or '').strip().replace(',', '')
    if not s:
        return 0
    if s.isdigit():
        return int(s)
    m = re.match(r'^(\d+(?:\.\d+)?)\s*([KMGTP]?)(?:i?B)?$', s, flags=re.IGNORECASE)
    if not m:
        return 0
    val = float(m.group(1))
    unit = m.group(2).upper()
    mult = {'': 1, 'K': 1024, 'M': 1024 ** 2, 'G': 1024 ** 3, 'T': 1024 ** 4, 'P': 1024 ** 5}.get(unit, 1)
    return int(val * mult)


def fetch_ia_archive_entries(identifier, archive_filename, ia_session=None, timeout=25):
    """Fetch and parse Internet Archive's remote 'View Contents' listing for an archive file
    (e.g. a `.zip` ROM pack) without downloading the archive itself. Results are cached briefly."""
    ident = str(identifier or '').strip()
    archive = str(archive_filename or '').replace('\\', '/').strip('/')
    if not ident or not archive:
        return {'supported': False, 'entries': [], 'error': 'Identifier and archive filename are required.'}
    if not is_browsable_ia_archive(archive):
        return {'supported': False, 'entries': [], 'error': f'"{archive}" is not a browsable archive type.'}

    cache_key = (ident, archive)
    now = time.monotonic()
    with _ia_archive_cache_lock:
        cached = _ia_archive_cache.get(cache_key)
        if cached and (now - cached['ts']) < _IA_ARCHIVE_CACHE_TTL:
            return {
                'supported': cached['supported'],
                'entries': list(cached['entries']),
                'error': cached.get('error', ''),
                'restricted': cached.get('restricted', False),
            }

    sess = ia_session or get_current_ia_session()
    view_url = f"https://archive.org/download/{quote(ident)}/{quote(archive, safe='/')}/"
    try:
        resp = sess.get(view_url, timeout=timeout, allow_redirects=True)
    except Exception as exc:
        return {'supported': False, 'entries': [], 'error': f'Could not reach Internet Archive: {exc}'}

    if resp.status_code in (401, 403):
        return {
            'supported': False,
            'restricted': True,
            'entries': [],
            'error': 'Login-restricted archive: sign in with an Internet Archive account to browse its contents.',
        }
    if resp.status_code != 200 or 'text/html' not in (resp.headers.get('Content-Type') or '').lower():
        res_obj = {
            'supported': False,
            'entries': [],
            'error': 'Internet Archive does not support remote browsing for this archive (select the archive itself to download & extract).',
        }
        with _ia_archive_cache_lock:
            if len(_ia_archive_cache) >= _IA_ARCHIVE_CACHE_MAX:
                _ia_archive_cache.pop(next(iter(_ia_archive_cache)), None)
            _ia_archive_cache[cache_key] = {'ts': now, **res_obj}
        return res_obj

    body = resp.text or ''
    entries = []
    seen_inner = set()
    quoted_archive_marker = f"/{quote(archive, safe='/')}/"
    raw_archive_marker = f"/{archive}/"

    for row in re.findall(r'<tr[^>]*>.*?</tr>', body, flags=re.DOTALL | re.IGNORECASE):
        link_m = re.search(r'<a\s+[^>]*href="([^"]+)"[^>]*>(.*?)</a>', row, flags=re.DOTALL | re.IGNORECASE)
        if not link_m:
            continue
        href = html.unescape(link_m.group(1)).strip()
        label = html.unescape(re.sub(r'<[^>]+>', '', link_m.group(2))).strip()
        if not href or '/download/' not in href:
            continue

        inner_path = ''
        if quoted_archive_marker in href:
            raw_after = href.split(quoted_archive_marker, 1)[1].split('?', 1)[0].split('#', 1)[0]
            inner_path = unquote(raw_after).strip('/')
        elif raw_archive_marker in href:
            raw_after = href.split(raw_archive_marker, 1)[1].split('?', 1)[0].split('#', 1)[0]
            inner_path = unquote(raw_after).strip('/')
        elif label and not label.endswith('/'):
            inner_path = label.replace('\\', '/').strip('/')

        if not inner_path or inner_path.endswith('/'):
            continue
        inner_low = inner_path.lower()
        if inner_low.startswith('__macosx/') or '/__macosx/' in inner_low or inner_low.endswith('/.ds_store') or inner_low == '.ds_store':
            continue
        if inner_path in seen_inner:
            continue
        seen_inner.add(inner_path)

        size_m = re.search(r'<td[^>]*id=["\']?size["\']?[^>]*>([^<]*)', row, flags=re.IGNORECASE)
        size_bytes = _parse_ia_size_cell(size_m.group(1)) if size_m else 0
        entries.append({
            'inner_path': inner_path,
            'download_filename': f"{archive}/{inner_path}",
            'display_name': os.path.basename(inner_path) or inner_path,
            'size': size_bytes,
        })

    supported = len(entries) > 0
    err_msg = '' if supported else 'No browsable files found inside this archive on Internet Archive.'
    res_obj = {'supported': supported, 'entries': entries, 'error': err_msg, 'restricted': False}
    with _ia_archive_cache_lock:
        if len(_ia_archive_cache) >= _IA_ARCHIVE_CACHE_MAX:
            _ia_archive_cache.pop(next(iter(_ia_archive_cache)), None)
        _ia_archive_cache[cache_key] = {'ts': now, **res_obj}
    return {'supported': supported, 'entries': list(entries), 'error': err_msg, 'restricted': False}


_TITLE_STOP_WORDS = frozenset({'the', 'of', 'a', 'an', 'and', 'for', 'in', 'to', 'on'})
_ROMAN_NUMERAL_MAP = {
    'ii': '2', 'iii': '3', 'iv': '4', 'vi': '6',
    'vii': '7', 'viii': '8', 'ix': '9', 'xi': '11', 'xii': '12',
}
_GENERIC_PACK_META_KWS = frozenset({
    'usa', 'us', 'europe', 'eu', 'japan', 'jp', 'world', 'en', 'english',
    'no-intro', 'nointro', 'redump', '1g1r', 'romset', 'roms', 'rom',
    'popular', 'best', 'top', 'games', 'game', 'pack', 'collection', 'set', 'all',
})
_SEQUEL_DISTINGUISHER_TOKENS = frozenset({
    '2', '3', '4', '5', '6', '7', '8', '9', '10', '64', 'dx', 'ds', '3d',
    'advance', 'turbo', 'remix', 'gaiden', 'zero', 'returns', 'tooie',
    'party', 'kart', 'tennis', 'golf', 'dr', 'paper', 'world', 'land',
    'assets', 'hack', 'hacked', 'randomizer', 'amped', 'anywhere', 'recompiled',
    'starship', 'redux', 'remake', 'demake', 'mod', 'patch', 'emulator', 'emulador',
})
_PACK_ZIP_HINTS = (
    'romset', 'rom set', 'pack', 'collection', 'no-intro', 'nointro',
    'redump', '1g1r', 'full set', 'complete', 'all games', 'best set',
    'games', 'roms', 'usa', 'champion', 'htgdb', 'tosec',
)
_SKIP_PACK_ARCHIVE_TERMS = (
    'hacked', 'romhack', 'rom hack', 'emulador', 'emulator', 'openemu',
    'flycast', '.app.', 'recompiled', 'decompiled', 'proto', 'assets',
    'soundtrack', 'manual', 'magazine', 'boxart', 'covers', 'bios',
)


def _normalize_match_text(text):
    """Normalize a title or filename stem: fold Unicode accents (Pokémon -> pokemon), collapse apostrophes,
    strip punctuation, and normalize Roman numerals."""
    import unicodedata
    s = unicodedata.normalize('NFKD', str(text or '')).encode('ascii', 'ignore').decode('ascii').lower()
    s = re.sub(r"['’`]", '', s)
    s = re.sub(r'[^a-z0-9]+', ' ', s).strip()
    if not s:
        return ''
    tokens = [_ROMAN_NUMERAL_MAP.get(tok, tok) for tok in s.split()]
    return ' '.join(tokens)


def _strip_tags_for_title_match(filename):
    """Extract the clean game title from a ROM filename (strip folder, extension, and (...) / [...] tags)."""
    base = os.path.basename(str(filename or '').replace('\\', '/'))
    stem = x360._strip_rom_extension(base)
    # Remove trailing/embedded region, revision, disc, and dump tags
    cleaned = re.sub(r'\s*[\(\[][^\)\]]*[\)\]]', ' ', stem)
    return cleaned.strip() or stem


def _score_rom_quality(filename, prefer_region='USA', console=''):
    """Score a candidate ROM filename for region preference, clean retail dump, and optimal format."""
    low = os.path.basename(str(filename or '').replace('\\', '/')).lower()
    pref = str(prefer_region or 'USA').strip().lower()
    score = 0

    is_usa = any(t in low for t in ('(usa)', '(u)', '(usa,', ', usa)', '(na)', '(na,', ', na)', '(north america)'))
    is_world = '(world)' in low
    is_eur = any(t in low for t in ('(europe)', '(e)', '(europe,', ', europe)', '(uk)'))
    is_en = '(en' in low or ',en' in low
    is_jp = any(t in low for t in ('(japan)', '(j)', '(japan,'))

    if pref in ('usa', 'us'):
        if is_usa:
            score += 75
        elif is_world:
            score += 60
        elif is_eur:
            score += 42
        elif is_en:
            score += 28
        elif is_jp:
            score += 5
    elif pref in ('europe', 'eu', 'pal'):
        if is_eur:
            score += 75
        elif is_world:
            score += 60
        elif is_usa:
            score += 45
        elif is_en:
            score += 30
        elif is_jp:
            score += 5
    elif pref in ('japan', 'jp'):
        if is_jp:
            score += 75
        elif is_world:
            score += 55
        elif is_usa:
            score += 35
    else:
        if is_world:
            score += 70
        elif is_usa:
            score += 65
        elif is_eur:
            score += 45
        elif is_en:
            score += 28

    # Prefer slightly newer official revisions
    if any(r in low for r in ('(rev 2)', ', rev 2)', '(rev b)', '(v1.2)')):
        score += 6
    elif any(r in low for r in ('(rev 1)', ', rev 1)', '(rev a)', '(v1.1)')):
        score += 4

    # Format preference per console
    if console == 'ps1':
        if low.endswith('.chd'):
            score += 24
        elif low.endswith('.pbp'):
            score += 14
        elif low.endswith(('.cue', '.bin', '.iso')):
            score += 8
    elif console == 'n64':
        if low.endswith('.z64'):
            score += 14
        elif low.endswith('.n64'):
            score += 10
        elif low.endswith('.zip'):
            score += 5
    elif console == 'xbox360':
        if low.endswith('.iso'):
            score += 12
        elif low.endswith('.iso.gz'):
            score += 8

    # Penalize non-retail / broken / unwanted variants heavily so betas/demos/pirates never win over retail dumps
    for bad in ('(beta', '(proto', '(demo', '(sample', '(kiosk', '(test', '(competition', '(virtual console', '(switch online'):
        if bad in low:
            score -= 180
    for worse in ('(pirate', '(unl)', '(aftermarket', '[b', '[h', '[t', '[o', '[f', 'trainer', 'bios', 'soundtrack', 'ost', 'assets for', 'tag anywhere', 'amped up', 'randomizer', 'romhack', 'hacked'):
        if worse in low:
            score -= 220
    if 'shindou' in low or 'not for resale' in low:
        score -= 18
    return score


def _score_title_match(requested_title, filename, prefer_region='USA', console=''):
    """Score how accurately `filename` matches `requested_title`. Returns None if not a match."""
    req_norm = _normalize_match_text(requested_title)
    if not req_norm:
        return None
    req_all = req_norm.split()
    req_sig = [w for w in req_all if w not in _TITLE_STOP_WORDS] or req_all

    cand_clean = _strip_tags_for_title_match(filename)
    cand_norm = _normalize_match_text(cand_clean)
    if not cand_norm:
        return None
    cand_all = cand_norm.split()
    cand_sig = [w for w in cand_all if w not in _TITLE_STOP_WORDS] or cand_all
    cand_set = set(cand_all)
    req_set = set(req_sig)

    title_score = None
    if req_sig == cand_sig or (req_set == set(cand_sig) and len(req_sig) == len(cand_sig)):
        title_score = 220
    elif all((w in cand_set) or (len(w) >= 5 and w in cand_norm) for w in req_sig):
        extra = [w for w in cand_sig if w not in req_set]
        # Reject mismatched sequel/spinoff words not present in the requested title
        # (e.g. "Resident Evil" must not match "Resident Evil 2", "Mario" must not match "Mario Party")
        bad_extra = [w for w in extra if w in _SEQUEL_DISTINGUISHER_TOKENS]
        if bad_extra:
            return None
        # Allow "Legend of Zelda" prefix when user just typed "Ocarina of Time" / "Majora's Mask"
        title_score = 150 - (len(extra) * 11)
        if req_norm in cand_norm:
            title_score += 20
        if title_score < 60:
            return None
    else:
        # Allow minor typos via fuzzy ratio only when token counts are close and numbers match
        req_nums = {w for w in req_sig if w.isdigit()}
        cand_nums = {w for w in cand_sig if w.isdigit()}
        if req_nums == cand_nums and abs(len(req_sig) - len(cand_sig)) <= 1:
            import difflib
            ratio = difflib.SequenceMatcher(None, ' '.join(req_sig), ' '.join(cand_sig)).ratio()
            if ratio >= 0.87:
                title_score = int(ratio * 155)
    if title_score is None:
        return None

    quality = _score_rom_quality(filename, prefer_region=prefer_region, console=console)
    if quality < -50:
        return None
    return title_score + quality


def _dedupe_best_one_per_game(file_dicts, prefer_region='USA', console='', key_field='inner_path'):
    """Collapse regional/revision duplicates of the same game into the single cleanest version (1G1R)."""
    best_by_key = {}
    for entry in file_dicts:
        fname = entry.get(key_field) or entry.get('name') or ''
        base = os.path.basename(str(fname).replace('\\', '/'))
        nk = x360._normalize_title_key(base)
        disc = x360._extract_disc_tag(base)
        dedup_k = (nk, disc) if nk else (base.lower(), '')
        q = _score_rom_quality(base, prefer_region=prefer_region, console=console)
        prev = best_by_key.get(dedup_k)
        if prev is None or q > prev[0]:
            best_by_key[dedup_k] = (q, entry)
    return [pair[1] for pair in best_by_key.values()]


def _keyword_matches_filename(kw, name_low, norm_name=None, norm_tokens=None):
    """Punctuation-tolerant title/keyword matcher so e.g. 'Zelda: Ocarina of Time' matches
    'Legend of Zelda, The - Ocarina of Time (USA).z64' and '007 GoldenEye' matches '007 - GoldenEye (USA).zip'."""
    kw_low = str(kw or '').strip().lower()
    if not kw_low:
        return True
    if kw_low in name_low:
        return True
    if norm_name is None:
        norm_name = _normalize_match_text(name_low)
    norm_kw = _normalize_match_text(kw_low)
    if not norm_kw:
        return False
    if norm_kw in norm_name:
        return True
    kw_words = norm_kw.split()
    if len(kw_words) >= 2:
        sig_words = [w for w in kw_words if w not in _TITLE_STOP_WORDS] or kw_words
        if norm_tokens is None:
            norm_tokens = set(norm_name.split())
        if all((w in norm_tokens) or (len(w) >= 4 and w in norm_name) for w in sig_words):
            return True
    return False


def _any_keyword_matches(keywords, name_low):
    if not keywords:
        return True
    norm_name = _normalize_match_text(name_low)
    norm_tokens = set(norm_name.split())
    return any(_keyword_matches_filename(kw, name_low, norm_name, norm_tokens) for kw in keywords)


def filter_ia_archive_entries(
    entries,
    console='all',
    filter_q='',
    keywords=None,
    exclude_keywords=None,
    game_only=True,
    limit=500,
    page=1,
    one_per_game=False,
    prefer_region='USA',
):
    """Filter parsed inner-archive entries by console extension, query, keywords, and exclusions with pagination."""
    q_low = str(filter_q or '').strip().lower()
    kws_low = [str(k).strip().lower() for k in (keywords or []) if str(k).strip()]
    ex_low = [str(k).strip().lower() for k in (exclude_keywords or []) if str(k).strip()]
    page = max(1, safe_int(page, 1))
    limit = max(1, safe_int(limit, 500))

    matched = []
    for entry in entries:
        inner = entry['inner_path']
        inner_low = inner.lower()
        if game_only and any(inner_low.endswith(s) for s in METADATA_SUFFIXES):
            continue
        ext, matched_cons = match_file_extension(inner, console=console)
        if game_only and not matched_cons:
            continue
        if q_low and not _keyword_matches_filename(q_low, inner_low):
            continue
        if kws_low and not _any_keyword_matches(kws_low, inner_low):
            continue
        if ex_low and any(ex in inner_low for ex in ex_low):
            continue
        if not ext and '.' in inner:
            ext = inner.rsplit('.', 1)[-1].lower()
        matched.append({
            'name': entry['download_filename'],
            'inner_path': inner,
            'display_name': entry['display_name'],
            'size': entry['size'],
            'extension': ext,
        })

    if one_per_game and matched:
        matched = _dedupe_best_one_per_game(matched, prefer_region=prefer_region, console=console, key_field='inner_path')

    matched.sort(key=lambda x: x['inner_path'].lower())
    total_matched = len(matched)
    total_pages = max(1, (total_matched + limit - 1) // limit)
    eff_page = min(page, total_pages)
    start = (eff_page - 1) * limit
    end = start + limit
    page_slice = matched[start:end]
    return {
        'total_entries': len(entries),
        'matched_count': total_matched,
        'page': eff_page,
        'total_pages': total_pages,
        'has_more': end < total_matched,
        'showing_range': f"{start + 1}-{start + len(page_slice)}" if page_slice else '0-0',
        'truncated': total_matched > len(page_slice),
        'files': page_slice,
    }


@app.route('/api/item/<identifier>/archive-contents')
def get_item_archive_contents(identifier):
    """Browse individual files inside a ROM pack archive (e.g. .zip) hosted on Internet Archive."""
    auth_err = require_session()
    if auth_err:
        return auth_err

    archive = str(request.args.get('archive') or '').strip()
    if not archive:
        return jsonify({'error': 'archive parameter is required.'}), 400
    console = request.args.get('console', 'all')
    filter_q = request.args.get('q', '').strip()
    game_only = request.args.get('game_only', 'true').lower() != 'false'
    limit = min(2000, max(50, safe_int(request.args.get('limit', 500), 500)))

    try:
        ia_session = get_current_ia_session()
        raw = fetch_ia_archive_entries(identifier, archive, ia_session=ia_session)
        if not raw.get('supported'):
            status_code = 403 if raw.get('restricted') else 200
            return jsonify({
                'identifier': identifier,
                'archive': archive,
                'supported': False,
                'restricted': bool(raw.get('restricted')),
                'error': raw.get('error') or 'Archive cannot be browsed remotely.',
                'total_entries': 0,
                'matched_count': 0,
                'truncated': False,
                'files': [],
            }), status_code

        filtered = filter_ia_archive_entries(
            raw['entries'],
            console=console,
            filter_q=filter_q,
            game_only=game_only,
            limit=limit,
        )
        return jsonify({
            'identifier': identifier,
            'archive': archive,
            'supported': True,
            'restricted': False,
            **filtered,
        })
    except Exception as e:
        logger.exception(f"Error browsing archive contents for {identifier}/{archive}")
        return jsonify({'error': str(e)}), 500


# ============ Unified Pausable Download Queue Engine (FAT32-Safe, GOD-Only, FTP-Aware & Validate) ============

DOWNLOAD_QUEUE = []            # Ordered list of queue item dicts (newest batches appended to tail)
queue_lock = threading.Lock()
queue_wake_event = threading.Event()
queue_paused = False           # Global queue pause state
_queue_worker_started = False
_active_item_cancel_event = None
_active_item_id = None
MAX_QUEUE_ITEMS = 500


def _prune_job_store(store, cancel_store):
    if len(store) <= MAX_TRACKED_TASKS:
        return
    done_ids = [tid for tid, t in store.items() if t.get('status') in ('completed', 'cancelled', 'error')]
    for tid in done_ids[:len(store) - MAX_TRACKED_TASKS]:
        store.pop(tid, None)
        cancel_store.pop(tid, None)


def _prune_queue_unlocked():
    """Keep DOWNLOAD_QUEUE bounded by trimming oldest finished items once over MAX_QUEUE_ITEMS."""
    if len(DOWNLOAD_QUEUE) <= MAX_QUEUE_ITEMS:
        return
    overflow = len(DOWNLOAD_QUEUE) - MAX_QUEUE_ITEMS
    kept = []
    removed = 0
    for it in DOWNLOAD_QUEUE:
        if removed < overflow and it['status'] in ('completed', 'cancelled', 'error'):
            removed += 1
            continue
        kept.append(it)
    DOWNLOAD_QUEUE[:] = kept


def _cleanup_item_resume_files(item):
    """Delete any preserved .part / staging directory for a paused or removed queue item."""
    rdir = item.pop('_resume_stage_dir', None)
    item.pop('_resume_part_path', None)
    if rdir and os.path.isdir(rdir):
        shutil.rmtree(rdir, ignore_errors=True)


def _serialize_queue_item(item):
    """Return a JSON-safe snapshot of a queue item (never exposing auth_config or internal paths)."""
    con_key = item.get('resolved_console') or item.get('console') or 'auto'
    con_name = (
        'Auto-Sort' if con_key == 'auto'
        else ('Downloads' if con_key in ('all', 'unspecified', 'downloads')
              else CONSOLE_CONFIG.get(con_key, {}).get('name', con_key))
    )
    archive_src, _ = split_ia_archive_member_path(item['filename'])
    return {
        'id': item['id'],
        'batch_id': item['batch_id'],
        'identifier': item['identifier'],
        'filename': item['filename'],
        'display_name': os.path.basename(item['filename'].replace('\\', '/')),
        'archive_source': os.path.basename(archive_src) if archive_src else '',
        'item_title': item.get('item_title', ''),
        'console': con_key,
        'console_name': con_name,
        'target_mode': item.get('target_mode', ''),
        'status': item['status'],
        'stage': item['stage'],
        'bytes_done': item['bytes_done'],
        'bytes_total': item['bytes_total'],
        'destination': item.get('destination', ''),
        'downloaded': list(item.get('downloaded', [])),
        'warnings': list(item.get('warnings', [])),
        'converted_god': list(item.get('converted_god', [])),
        'addon_offer': item.get('addon_offer'),
        'error': item.get('error', ''),
        'note': item.get('note', ''),
        'added_at': item.get('added_at', ''),
        'completed_at': item.get('completed_at'),
    }


def get_queue_snapshot():
    """Return full queue status & item list for the Queue tab and AI assistant."""
    with queue_lock:
        counts = {'active': 0, 'queued': 0, 'paused': 0, 'completed': 0, 'error': 0, 'cancelled': 0, 'total': len(DOWNLOAD_QUEUE)}
        items = []
        for it in DOWNLOAD_QUEUE:
            st = it['status']
            if st in ('downloading', 'processing'):
                counts['active'] += 1
            elif st in counts:
                counts[st] += 1
            items.append(_serialize_queue_item(it))
        return {
            'paused': queue_paused,
            'counts': counts,
            'items': items,
        }


def _ensure_queue_worker_started_unlocked():
    global _queue_worker_started
    if not _queue_worker_started:
        _queue_worker_started = True
        threading.Thread(target=_queue_worker_loop, name='DownloadQueueWorker', daemon=True).start()


def _start_download_task(downloads, auth_config=None, auto_sort_all=None):
    """Enqueue one or more downloads into the unified pausable queue; shared by /api/download and AI Assistant."""
    if auto_sort_all is None:
        auto_sort_all = get_target_settings().get('auto_sort_all_consoles', True)
    batch_id = uuid.uuid4().hex[:12]
    now_iso = datetime.now().isoformat()

    with queue_lock:
        for dl in downloads:
            if not isinstance(dl, dict):
                continue
            ident = str(dl.get('identifier', '')).strip()
            fname = str(dl.get('filename', '')).strip()
            if not ident or not fname:
                continue
            item = {
                'id': f'q_{uuid.uuid4().hex[:10]}',
                'batch_id': batch_id,
                'identifier': ident,
                'filename': fname,
                'item_title': str(dl.get('item_title', '')).strip(),
                'console': str(dl.get('console', 'other')).strip() or 'other',
                'search_console': str(dl.get('search_console', '')).strip(),
                'target_mode': str(dl.get('target_mode', '')).strip(),
                'auto_sort_all': bool(auto_sort_all),
                'resolved_console': '',
                'status': 'queued',
                'stage': 'Queued',
                'bytes_done': 0,
                'bytes_total': safe_int(dl.get('size', 0)),
                'expected_size': safe_int(dl.get('size', 0)),
                'destination': '',
                'downloaded': [],
                'warnings': [],
                'converted_god': [],
                'error': '',
                'note': '',
                'added_at': now_iso,
                'completed_at': None,
                '_auth_config': auth_config,
                '_pause_requested': False,
                '_cancel_requested': False,
                '_remove_requested': False,
                '_resume_stage_dir': None,
                '_resume_part_path': None,
            }
            DOWNLOAD_QUEUE.append(item)
        _prune_queue_unlocked()
        _ensure_queue_worker_started_unlocked()
        queue_wake_event.set()
    return batch_id


def _is_fat32_volume(path):
    """Walk up to the nearest existing ancestor directory so nonexistent subfolders on FAT32 USB drives are still detected."""
    check_p = os.path.abspath(path or BASE_DOWNLOAD_DIR)
    while check_p and not os.path.exists(check_p):
        parent = os.path.dirname(check_p)
        if parent == check_p:
            break
        check_p = parent
    return x360.is_fat32_filesystem(x360.detect_volume_filesystem(check_p))


def _create_staging_dir():
    """Create a temporary staging directory on the host SSD under cache/staging."""
    staging_parent = os.path.join(CACHE_DIR, 'staging')
    os.makedirs(staging_parent, exist_ok=True)
    return tempfile.mkdtemp(prefix='c360_stage_', dir=staging_parent)


def _queue_worker_loop():
    """Single background worker loop processing DOWNLOAD_QUEUE items sequentially with Pause/Resume/Remove support."""
    global _active_item_cancel_event, _active_item_id
    rate_limit_delay = 1.0

    while True:
        next_item = None
        cancel_ev = None
        with queue_lock:
            if not queue_paused:
                for it in DOWNLOAD_QUEUE:
                    if it['status'] == 'queued':
                        it['status'] = 'downloading'
                        it['stage'] = 'Starting...'
                        it['_pause_requested'] = False
                        it['_cancel_requested'] = False
                        cancel_ev = threading.Event()
                        _active_item_cancel_event = cancel_ev
                        _active_item_id = it['id']
                        next_item = it
                        break
            if next_item is None:
                queue_wake_event.clear()

        if next_item is None:
            queue_wake_event.wait(timeout=1.0)
            continue

        try:
            _run_single_queue_item(next_item, cancel_ev)
        finally:
            with queue_lock:
                _active_item_cancel_event = None
                _active_item_id = None
                if next_item.get('_remove_requested'):
                    _cleanup_item_resume_files(next_item)
                    if next_item in DOWNLOAD_QUEUE:
                        DOWNLOAD_QUEUE.remove(next_item)
                has_more = (not queue_paused) and any(x['status'] == 'queued' for x in DOWNLOAD_QUEUE)

        if has_more:
            time.sleep(rate_limit_delay)


def _run_single_queue_item(item, cancel_event):
    """Download, stage, auto-sort, convert/validate, and install a single queue item (supports mid-download HTTP Range pause/resume)."""
    settings = get_target_settings()
    auto_process = settings.get('auto_extract_validate', True)
    strip_su = settings.get('txbm', {}).get('strip_system_update', True)
    is_ftp_target = settings.get('target_type') == 'ftp'
    chunk_size = 131072

    identifier = item['identifier']
    filename = item['filename']
    item_title = item.get('item_title', '')
    console = item['console']
    search_console = item['search_console']
    target_mode = item.get('target_mode', '')
    auto_sort_all = item.get('auto_sort_all', True)
    ia_session = build_ia_session(item.get('_auth_config'))

    if target_mode == 'auto':
        search_console = 'all'
        console = 'auto'
        item_auto_sort = True
    elif target_mode == 'downloads':
        search_console = 'all'
        console = 'all'
        item_auto_sort = False
    elif target_mode in CONSOLE_CONFIG:
        search_console = target_mode
        console = target_mode
        item_auto_sort = False
    else:
        item_auto_sort = auto_sort_all

    part_path = None
    temp_stage_dir = None
    final_path = ''
    bytes_written = 0
    resolved_console = console
    keep_resume_stage = False

    def _should_pause():
        with queue_lock:
            return bool(queue_paused or item.get('_pause_requested'))

    def _should_cancel():
        with queue_lock:
            return bool(cancel_event.is_set() or item.get('_cancel_requested') or item.get('_remove_requested'))

    try:
        needs_deep_autosort = ((search_console == 'all' and item_auto_sort) or console == 'auto')
        download_dir, resolved_console = resolve_console_download_dir(
            console, search_console, filename=filename, auto_sort_all=item_auto_sort
        )
        with queue_lock:
            item['resolved_console'] = resolved_console

        dest_is_fat32 = (not is_ftp_target) and _is_fat32_volume(download_dir)
        is_archive_dl = filename.lower().endswith(x360.ARCHIVE_EXTENSIONS)
        is_xbox_dl = resolved_console in ('xbox360', 'xbox_og')

        stage_on_host = (
            is_ftp_target
            or needs_deep_autosort
            or dest_is_fat32
            or (auto_process and (is_archive_dl or is_xbox_dl))
        )

        # Resume from preserved staging .part file if this item was previously paused mid-download
        existing_stage = item.get('_resume_stage_dir')
        existing_part = item.get('_resume_part_path')
        if existing_part and os.path.isfile(existing_part):
            temp_stage_dir = existing_stage
            part_path = existing_part
            final_path = part_path[:-5] if part_path.endswith('.part') else part_path
            bytes_written = os.path.getsize(part_path)
            with queue_lock:
                item['bytes_done'] = bytes_written
                item['stage'] = 'Resuming download'
        else:
            if stage_on_host:
                temp_stage_dir = _create_staging_dir()
                active_dl_dir = temp_stage_dir
            else:
                _ensure_mounted_dir(download_dir)
                active_dl_dir = download_dir
            final_path = resolve_download_path(active_dl_dir, filename, avoid_overwrite=(not auto_process and not stage_on_host))
            part_path = final_path + '.part'
            with queue_lock:
                item['bytes_done'] = 0
                item['stage'] = 'Downloading'

        url = build_ia_download_url(identifier, filename)
        req_headers = {'Range': f'bytes={bytes_written}-'} if bytes_written > 0 else {}

        with ia_session.get(url, stream=True, timeout=(15, 180), allow_redirects=True, headers=req_headers) as resp:
            if resp.status_code in (401, 403):
                raise PermissionError("HTTP 403 — sign in with an Internet Archive account to download this item.")
            if resp.status_code == 416 and bytes_written > 0:
                # Server says existing .part is already complete
                pass
            else:
                resp.raise_for_status()
                if bytes_written > 0 and resp.status_code == 206:
                    cr = resp.headers.get('Content-Range', '')
                    total_bytes = safe_int(cr.split('/')[-1], 0) if '/' in cr else (bytes_written + safe_int(resp.headers.get('Content-Length', 0)))
                    open_mode = 'ab'
                else:
                    bytes_written = 0
                    total_bytes = safe_int(resp.headers.get('Content-Length', 0)) or safe_int(item.get('expected_size', 0))
                    open_mode = 'wb'

                with queue_lock:
                    item['bytes_total'] = total_bytes
                    item['bytes_done'] = bytes_written
                    item['stage'] = 'Downloading'

                if not temp_stage_dir and total_bytes >= x360.FAT32_MAX_FILE_SIZE:
                    temp_stage_dir = _create_staging_dir()
                    final_path = resolve_download_path(temp_stage_dir, filename, avoid_overwrite=False)
                    part_path = final_path + '.part'
                    open_mode = 'wb'
                    bytes_written = 0

                with open(part_path, open_mode) as out_f:
                    for chunk in resp.iter_content(chunk_size=chunk_size):
                        if _should_cancel():
                            raise InterruptedError('Cancelled by user')
                        if _should_pause():
                            keep_resume_stage = True
                            with queue_lock:
                                item['status'] = 'paused'
                                item['stage'] = 'Paused'
                                item['bytes_done'] = bytes_written
                                item['_resume_stage_dir'] = temp_stage_dir
                                item['_resume_part_path'] = part_path
                            return
                        if chunk:
                            out_f.write(chunk)
                            bytes_written += len(chunk)
                            with queue_lock:
                                item['bytes_done'] = bytes_written

        # Download bytes finished — clear resume pointers and enter processing phase
        with queue_lock:
            item['_resume_stage_dir'] = None
            item['_resume_part_path'] = None
            item['status'] = 'processing'
            item['stage'] = 'Processing'

        os.replace(part_path, final_path)
        part_path = None

        def _proc_cb(stage, done, total, detail=''):
            with queue_lock:
                item['stage'] = f'{stage}: {detail}' if detail else stage
                item['bytes_done'] = done
                item['bytes_total'] = total

        auto_sort_reason = ''
        if needs_deep_autosort:
            _proc_cb('Auto-sorting', 0, 100, os.path.basename(final_path))
            detected_key, auto_sort_reason = x360.detect_console_deep(
                final_path,
                CONSOLE_CONFIG,
                item_identifier=identifier,
                item_title=item_title,
                archive_filename=filename,
                cancel_event=cancel_event,
                max_depth=3,
            )
            if not detected_key:
                ai_cfg = get_ai_settings()
                if ai_cfg.get('enabled') and ai_cfg.get('auto_sort_fallback') and ai_cfg.get('model'):
                    _proc_cb('AI Auto-sorting', 0, 100, os.path.basename(final_path))
                    zip_members = []
                    if final_path.lower().endswith('.zip'):
                        try:
                            with zipfile.ZipFile(final_path, 'r') as zf:
                                zip_members = [n for n in zf.namelist() if not n.endswith('/')][:15]
                        except Exception:
                            pass
                    detected_key, auto_sort_reason = ai_mod.classify_console_with_ai(
                        ai_cfg,
                        filename=filename,
                        console_config=CONSOLE_CONFIG,
                        member_names=zip_members,
                        item_title=item_title,
                        item_identifier=identifier,
                    )
            if detected_key and detected_key in CONSOLE_CONFIG:
                resolved_console = detected_key
                download_dir, resolved_console = resolve_console_download_dir(
                    detected_key, detected_key, filename=filename, auto_sort_all=False
                )
            else:
                resolved_console = 'unspecified'
                download_dir = get_unspecified_downloads_dir()
            with queue_lock:
                item['resolved_console'] = resolved_console

        dest_is_fat32 = (not is_ftp_target) and _is_fat32_volume(download_dir)
        if (
            dest_is_fat32
            and resolved_console in ('unspecified', 'all')
            and os.path.getsize(final_path) >= x360.FAT32_MAX_FILE_SIZE
        ):
            magic_console = x360.detect_console_binary_magic(final_path)
            if magic_console in ('xbox360', 'xbox_og'):
                resolved_console = magic_console
                download_dir, resolved_console = resolve_console_download_dir(
                    magic_console, magic_console, filename=filename, auto_sort_all=False
                )
                auto_sort_reason = 'FAT32 >4GB Xbox ISO auto-convert'
                with queue_lock:
                    item['resolved_console'] = resolved_console

        push_to_ftp = is_ftp_target and auto_process and resolved_console in ('xbox360', 'xbox_og')
        push_salvia_ftp = (
            is_ftp_target
            and resolved_console in CONSOLE_CONFIG
            and CONSOLE_CONFIG[resolved_console].get('group') == 'salvia'
            and not get_download_folder(resolved_console)
            and not get_download_folder('roms_root')
        )
        push_unspecified_ftp = (
            is_ftp_target
            and resolved_console in ('unspecified', 'all')
            and not get_download_folder('all')
        )

        effective_paths = []
        history_status = 'completed'
        history_note = ''

        if push_to_ftp:
            ftp_target = build_active_target(settings)
            deployed = x360.deploy_input_to_target(
                final_path, ftp_target,
                strip_system_update=strip_su,
                progress_cb=_proc_cb,
                cancel_event=cancel_event
            )
            effective_paths = [f"ftp://{ftp_target.host}/{ftp_target.device}/{d['dest']}" for d in deployed]
            god_titles = [f"{d.get('title', '')} [{d.get('title_id', '')}]" for d in deployed if d.get('type') == 'xbox360_god']
            if god_titles:
                with queue_lock:
                    item['converted_god'].extend(god_titles)
                history_note = 'Converted to GOD & uploaded via FTP: ' + ', '.join(god_titles)
            else:
                history_note = f'Uploaded {len(deployed)} item(s) via FTP'

        elif push_salvia_ftp:
            ftp_target = build_active_target(settings)
            roms_rel = ftp_target.config.get('roms_path', 'Apps/Salvia/roms').strip('/')
            salvia_rel_dir = f"{roms_rel}/{CONSOLE_CONFIG[resolved_console]['folder']}"
            if auto_process:
                proc = x360.process_downloaded_file(
                    final_path, resolved_console, CONSOLE_CONFIG, temp_stage_dir,
                    xbox_content_dir=temp_stage_dir, xbox_og_dir=temp_stage_dir, xbox360_games_dir=temp_stage_dir,
                    strip_system_update=strip_su, progress_cb=_proc_cb, cancel_event=cancel_event,
                )
                with queue_lock:
                    if proc['warnings']:
                        item['warnings'].extend(proc['warnings'])
                if proc['action'] == 'deleted_invalid':
                    effective_paths = []
                    history_status = 'error'
                    history_note = '; '.join(proc['warnings'])
                else:
                    uploaded = []
                    for kp in (proc['kept_paths'] or []):
                        flat_name = x360.sanitize_folder_name(os.path.basename(kp))
                        remote_rel = f'{salvia_rel_dir}/{flat_name}'
                        if os.path.isdir(kp):
                            ftp_target.copy_directory(kp, remote_rel, progress_cb=lambda d, t, n: _proc_cb('Uploading ROMs', d, t, n), cancel_event=cancel_event)
                        elif os.path.isfile(kp):
                            ftp_target.copy_file(kp, remote_rel, progress_cb=lambda d, t, n: _proc_cb('Uploading ROM', d, t, n), cancel_event=cancel_event)
                        uploaded.append(f"ftp://{ftp_target.host}/{ftp_target.device}/{remote_rel}")
                    effective_paths = uploaded
                    history_note = f'Uploaded {len(uploaded)} ROM file(s) via FTP'
            else:
                remote_rel = f'{salvia_rel_dir}/{os.path.basename(final_path)}'
                ftp_target.copy_file(final_path, remote_rel, progress_cb=lambda d, t, n: _proc_cb('Uploading ROM', d, t, n), cancel_event=cancel_event)
                effective_paths = [f"ftp://{ftp_target.host}/{ftp_target.device}/{remote_rel}"]
                history_note = 'Uploaded ROM via FTP'

        elif push_unspecified_ftp:
            ftp_target = build_active_target(settings)
            dl_rel = ftp_target.config.get('downloads_path', 'Downloads').strip('/')
            remote_rel = f'{dl_rel}/{os.path.basename(final_path)}'
            ftp_target.copy_file(final_path, remote_rel, progress_cb=lambda d, t, n: _proc_cb('Uploading to Downloads', d, t, n), cancel_event=cancel_event)
            effective_paths = [f"ftp://{ftp_target.host}/{ftp_target.device}/{remote_rel}"]
            history_note = 'Uploaded to Downloads (unspecified console)'

        elif auto_process and resolved_console in CONSOLE_CONFIG:
            os.makedirs(download_dir, exist_ok=True)
            proc = x360.process_downloaded_file(
                final_path, resolved_console, CONSOLE_CONFIG, download_dir,
                xbox_content_dir=get_xbox_content_dir(),
                xbox_og_dir=get_xbox_og_dir(),
                xbox360_games_dir=get_xbox360_games_dir(),
                strip_system_update=strip_su,
                progress_cb=_proc_cb,
                cancel_event=cancel_event,
            )
            with queue_lock:
                if proc['warnings']:
                    item['warnings'].extend(proc['warnings'])
                if proc['converted_god']:
                    item['converted_god'].extend(proc['converted_god'])

            if proc['action'] == 'deleted_invalid':
                effective_paths = []
                history_status = 'error'
                history_note = '; '.join(proc['warnings'])
            else:
                effective_paths = proc['kept_paths'] or []
                if proc['converted_god']:
                    history_note = 'Converted to GOD: ' + ', '.join(proc['converted_god'])
                elif proc['action'] == 'extracted':
                    history_note = f'Extracted {len(effective_paths)} file(s)'
                elif proc['action'] == 'extracted_xog':
                    history_note = 'Extracted Xbox Original game folder'
                if needs_deep_autosort and resolved_console in CONSOLE_CONFIG:
                    sort_tag = f"Auto-sorted to {CONSOLE_CONFIG[resolved_console]['name']} ({auto_sort_reason})"
                    history_note = f"{sort_tag} — {history_note}" if history_note else sort_tag

        else:
            os.makedirs(download_dir, exist_ok=True)
            fsize = os.path.getsize(final_path) if os.path.isfile(final_path) else 0
            if dest_is_fat32 and fsize >= x360.FAT32_MAX_FILE_SIZE:
                if final_path.lower().endswith(x360.ARCHIVE_EXTENSIONS):
                    _proc_cb('Extracting >4GB archive for FAT32', 0, 100, os.path.basename(final_path))
                    ext_stage = tempfile.mkdtemp(prefix='c360_fat32_', dir=temp_stage_dir)
                    extracted = x360._extract_archive_recursive(
                        final_path, ext_stage,
                        should_unpack_inner_fn=lambda p, _d: os.path.getsize(p) >= x360.FAT32_MAX_FILE_SIZE and p.lower().endswith(x360.ARCHIVE_EXTENSIONS),
                        progress_cb=lambda d, t, n: _proc_cb('Extracting archive', d, t, n),
                        cancel_event=cancel_event,
                        max_depth=2,
                    )
                    out_sub = os.path.join(download_dir, x360.sanitize_folder_name(os.path.splitext(os.path.basename(final_path))[0]))
                    os.makedirs(out_sub, exist_ok=True)
                    oversized = []
                    for ef in extracted:
                        if os.path.getsize(ef) >= x360.FAT32_MAX_FILE_SIZE:
                            m_con = x360.detect_console_binary_magic(ef)
                            if m_con in ('xbox360', 'xbox_og'):
                                proc2 = x360.process_downloaded_file(
                                    ef, m_con, CONSOLE_CONFIG,
                                    get_xbox360_games_dir() if m_con == 'xbox360' else get_xbox_og_dir(),
                                    xbox_content_dir=get_xbox_content_dir(),
                                    xbox_og_dir=get_xbox_og_dir(),
                                    xbox360_games_dir=get_xbox360_games_dir(),
                                    strip_system_update=strip_su,
                                    progress_cb=_proc_cb,
                                    cancel_event=cancel_event,
                                )
                                effective_paths.extend(proc2['kept_paths'])
                                with queue_lock:
                                    item['converted_god'].extend(proc2['converted_god'])
                            else:
                                host_dir = get_large_files_dir()
                                os.makedirs(host_dir, exist_ok=True)
                                hp = resolve_download_path(host_dir, os.path.basename(ef), avoid_overwrite=True)
                                x360.safe_move_file(ef, hp, cancel_event=cancel_event)
                                oversized.append(hp)
                                effective_paths.append(hp)
                        else:
                            rel_p = os.path.relpath(ef, ext_stage).replace('\\', '/')
                            dst_p = os.path.join(out_sub, *[x360.sanitize_folder_name(p) for p in rel_p.split('/') if p and p not in ('.', '..')])
                            x360.safe_move_file(ef, dst_p, progress_cb=lambda d, t, n: _proc_cb('Transferring to drive', d, t, n), cancel_event=cancel_event)
                            effective_paths.append(dst_p)
                    if oversized:
                        with queue_lock:
                            item['warnings'].append(
                                f'FAT32 drives cannot store single files >= 4 GB; saved {len(oversized)} oversized file(s) to {get_large_files_dir()}.'
                            )
                    history_note = f'Extracted >4GB archive into {len(effective_paths)} FAT32-safe file(s)'
                else:
                    host_dir = get_large_files_dir()
                    os.makedirs(host_dir, exist_ok=True)
                    hp = resolve_download_path(host_dir, os.path.basename(final_path), avoid_overwrite=True)
                    x360.safe_move_file(final_path, hp, cancel_event=cancel_event)
                    effective_paths = [hp]
                    warn_msg = (
                        f'"{os.path.basename(final_path)}" is >= 4 GB and cannot be copied raw onto a FAT32 drive. '
                        f'Saved to your computer at {hp} instead.'
                    )
                    with queue_lock:
                        item['warnings'].append(warn_msg)
                    history_note = f'Saved >4GB file to host ({hp})'
            elif temp_stage_dir and os.path.isfile(final_path):
                dest_target = resolve_download_path(download_dir, filename, avoid_overwrite=True)
                x360.safe_move_file(final_path, dest_target, progress_cb=lambda d, t, n: _proc_cb('Transferring to drive', d, t, n), cancel_event=cancel_event)
                effective_paths = [dest_target]
                history_note = 'Saved to Downloads (unspecified console)' if resolved_console == 'unspecified' else 'Saved to Downloads'
            else:
                effective_paths = [final_path]
                history_note = 'Saved to Downloads (unspecified console)' if resolved_console == 'unspecified' else 'Saved to Downloads'

        addon_offer = None
        if history_status == 'completed' and resolved_console == 'xbox360':
            fn_lo = filename.lower()
            is_already_addon = any(k in fn_lo for k in ('dlc', 'title update', '000b0000', '00000002', 'compat', 'compatibility pack'))
            if not is_already_addon:
                offer_title = item_title or os.path.splitext(os.path.basename(filename))[0]
                offer_tid = ''
                if item.get('converted_god'):
                    m_god = re.match(r'^(.*?)\s*\[([0-9A-Fa-f]{8})\]\s*$', str(item['converted_god'][0]).strip())
                    if m_god:
                        if m_god.group(1).strip():
                            offer_title = m_god.group(1).strip()
                        offer_tid = m_god.group(2).upper()
                addon_offer = {
                    'title_name': offer_title,
                    'title_id': offer_tid,
                    'media_id': '',
                }

        with queue_lock:
            item['downloaded'] = list(effective_paths)
            item['destination'] = effective_paths[0] if effective_paths else ''
            item['status'] = history_status
            item['stage'] = 'Failed' if history_status == 'error' else 'Completed'
            item['note'] = history_note if history_status == 'completed' else ''
            item['error'] = history_note if history_status == 'error' else ''
            item['addon_offer'] = addon_offer
            item['completed_at'] = datetime.now().isoformat()

        record_history_entry(
            identifier=identifier,
            filename=filename,
            console=resolved_console,
            status=history_status,
            destination=effective_paths[0] if effective_paths else '',
            size=bytes_written,
            error=history_note if history_status == 'error' else '',
            note=history_note if history_status == 'completed' else ''
        )

    except InterruptedError:
        if part_path and os.path.exists(part_path):
            try:
                os.remove(part_path)
            except OSError:
                pass
        if auto_process and resolved_console in ('xbox360', 'xbox_og') and final_path and os.path.isfile(final_path):
            try:
                os.remove(final_path)
            except OSError:
                pass
        with queue_lock:
            item['status'] = 'cancelled'
            item['stage'] = 'Cancelled'
            item['error'] = 'Cancelled'
            item['completed_at'] = datetime.now().isoformat()
        record_history_entry(identifier, filename, resolved_console, 'cancelled', final_path, bytes_written, 'Cancelled')
    except Exception as e:
        logger.exception(f"Download error for {identifier}/{filename}")
        if part_path and os.path.exists(part_path):
            try:
                os.remove(part_path)
            except OSError:
                pass
        with queue_lock:
            item['status'] = 'error'
            item['stage'] = 'Failed'
            item['error'] = str(e)
            item['completed_at'] = datetime.now().isoformat()
        record_history_entry(identifier, filename, resolved_console, 'error', final_path, bytes_written, str(e))
    finally:
        if temp_stage_dir and not keep_resume_stage:
            shutil.rmtree(temp_stage_dir, ignore_errors=True)


# ---- Download & Queue REST API Endpoints ----

@app.route('/api/download', methods=['POST'])
def download_files():
    auth_err = require_session()
    if auth_err:
        return auth_err

    data = request.get_json(silent=True) or {}
    downloads = data.get('downloads', [])
    if not isinstance(downloads, list) or not downloads:
        return jsonify({'error': 'No files selected'}), 400

    task_id = _start_download_task(
        downloads=downloads,
        auth_config=session.get('ia_auth_config'),
        auto_sort_all=data.get('auto_sort_all'),
    )
    return jsonify({'task_id': task_id, 'queued_count': len(downloads), 'status': 'started'})


@app.route('/api/download-status/<task_id>')
def download_status(task_id):
    """Backwards-compatible batch status view derived live from DOWNLOAD_QUEUE."""
    auth_err = require_session()
    if auth_err:
        return auth_err
    with queue_lock:
        batch_items = [it for it in DOWNLOAD_QUEUE if it['batch_id'] == task_id]
        if not batch_items:
            return jsonify({'error': 'Task not found'}), 404
        done_items = [it for it in batch_items if it['status'] in ('completed', 'error', 'cancelled')]
        active_item = next((it for it in batch_items if it['status'] in ('downloading', 'processing')), None)
        paused_items = [it for it in batch_items if it['status'] == 'paused']
        queued_items = [it for it in batch_items if it['status'] == 'queued']

        if active_item:
            status = 'running'
        elif queue_paused and (paused_items or queued_items):
            status = 'paused'
        elif queued_items:
            status = 'running'
        elif paused_items:
            status = 'paused'
        elif all(it['status'] == 'cancelled' for it in batch_items):
            status = 'cancelled'
        else:
            status = 'completed'

        downloaded = []
        warnings = []
        converted_god = []
        errors = []
        for it in batch_items:
            downloaded.extend(it.get('downloaded', []))
            warnings.extend(it.get('warnings', []))
            converted_god.extend(it.get('converted_god', []))
            if it['status'] == 'error' and it.get('error'):
                errors.append({'identifier': it['identifier'], 'filename': it['filename'], 'error': it['error']})

        return jsonify({
            'id': task_id,
            'status': status,
            'paused': queue_paused or (status == 'paused'),
            'progress': len(done_items),
            'total': len(batch_items),
            'current_file': os.path.basename(active_item['filename'].replace('\\', '/')) if active_item else '',
            'stage': active_item['stage'] if active_item else ('Paused' if status == 'paused' else ('Completed' if status == 'completed' else 'Queued')),
            'current_bytes': active_item['bytes_done'] if active_item else 0,
            'current_total_bytes': active_item['bytes_total'] if active_item else 0,
            'downloaded': downloaded,
            'warnings': warnings,
            'converted_god': converted_god,
            'errors': errors,
        })


@app.route('/api/download-cancel/<task_id>', methods=['POST'])
def cancel_download(task_id):
    auth_err = require_session()
    if auth_err:
        return auth_err
    with queue_lock:
        matched = [it for it in DOWNLOAD_QUEUE if it['batch_id'] == task_id]
        if not matched:
            return jsonify({'error': 'Task not found'}), 404
        for it in matched:
            if it['status'] in ('downloading', 'processing'):
                it['_cancel_requested'] = True
                if _active_item_id == it['id'] and _active_item_cancel_event:
                    _active_item_cancel_event.set()
            elif it['status'] in ('queued', 'paused'):
                _cleanup_item_resume_files(it)
                it['status'] = 'cancelled'
                it['stage'] = 'Cancelled'
                it['completed_at'] = datetime.now().isoformat()
    return jsonify({'success': True})


@app.route('/api/queue', methods=['GET'])
def api_get_queue():
    auth_err = require_session()
    if auth_err:
        return auth_err
    return jsonify(get_queue_snapshot())


@app.route('/api/queue/pause', methods=['POST'])
def api_queue_pause():
    global queue_paused
    auth_err = require_session()
    if auth_err:
        return auth_err
    with queue_lock:
        queue_paused = True
        for it in DOWNLOAD_QUEUE:
            if it['status'] == 'downloading':
                it['_pause_requested'] = True
    return jsonify({'success': True, 'paused': True, **get_queue_snapshot()})


@app.route('/api/queue/resume', methods=['POST'])
def api_queue_resume():
    global queue_paused
    auth_err = require_session()
    if auth_err:
        return auth_err
    with queue_lock:
        queue_paused = False
        for it in DOWNLOAD_QUEUE:
            if it['status'] == 'paused':
                it['status'] = 'queued'
                it['stage'] = 'Queued'
                it['_pause_requested'] = False
            elif it['status'] == 'downloading':
                it['_pause_requested'] = False
        _ensure_queue_worker_started_unlocked()
        queue_wake_event.set()
    return jsonify({'success': True, 'paused': False, **get_queue_snapshot()})


@app.route('/api/queue/<item_id>/pause', methods=['POST'])
def api_queue_item_pause(item_id):
    auth_err = require_session()
    if auth_err:
        return auth_err
    with queue_lock:
        it = next((x for x in DOWNLOAD_QUEUE if x['id'] == item_id), None)
        if not it:
            return jsonify({'error': 'Queue item not found'}), 404
        if it['status'] == 'queued':
            it['status'] = 'paused'
            it['stage'] = 'Paused'
        elif it['status'] == 'downloading':
            it['_pause_requested'] = True
            it['stage'] = 'Pausing...'
    return jsonify({'success': True, **get_queue_snapshot()})


@app.route('/api/queue/<item_id>/resume', methods=['POST'])
def api_queue_item_resume(item_id):
    global queue_paused
    auth_err = require_session()
    if auth_err:
        return auth_err
    with queue_lock:
        it = next((x for x in DOWNLOAD_QUEUE if x['id'] == item_id), None)
        if not it:
            return jsonify({'error': 'Queue item not found'}), 404
        if it['status'] == 'paused':
            it['status'] = 'queued'
            it['stage'] = 'Queued'
            it['_pause_requested'] = False
            if queue_paused:
                queue_paused = False
            _ensure_queue_worker_started_unlocked()
            queue_wake_event.set()
    return jsonify({'success': True, **get_queue_snapshot()})


@app.route('/api/queue/<item_id>/retry', methods=['POST'])
def api_queue_item_retry(item_id):
    global queue_paused
    auth_err = require_session()
    if auth_err:
        return auth_err
    with queue_lock:
        it = next((x for x in DOWNLOAD_QUEUE if x['id'] == item_id), None)
        if not it:
            return jsonify({'error': 'Queue item not found'}), 404
        if it['status'] in ('error', 'cancelled'):
            _cleanup_item_resume_files(it)
            it['status'] = 'queued'
            it['stage'] = 'Queued'
            it['bytes_done'] = 0
            it['bytes_total'] = 0
            it['error'] = ''
            it['warnings'] = []
            it['completed_at'] = None
            it['_cancel_requested'] = False
            it['_pause_requested'] = False
            if queue_paused:
                queue_paused = False
            _ensure_queue_worker_started_unlocked()
            queue_wake_event.set()
    return jsonify({'success': True, **get_queue_snapshot()})


@app.route('/api/queue/<item_id>', methods=['DELETE'])
def api_queue_item_remove(item_id):
    auth_err = require_session()
    if auth_err:
        return auth_err
    with queue_lock:
        it = next((x for x in DOWNLOAD_QUEUE if x['id'] == item_id), None)
        if not it:
            return jsonify({'error': 'Queue item not found'}), 404
        if it['status'] in ('downloading', 'processing'):
            it['_cancel_requested'] = True
            it['_remove_requested'] = True
            it['stage'] = 'Removing...'
            if _active_item_id == it['id'] and _active_item_cancel_event:
                _active_item_cancel_event.set()
        else:
            _cleanup_item_resume_files(it)
            DOWNLOAD_QUEUE.remove(it)
    return jsonify({'success': True, **get_queue_snapshot()})


@app.route('/api/queue/clear-finished', methods=['POST'])
def api_queue_clear_finished():
    auth_err = require_session()
    if auth_err:
        return auth_err
    with queue_lock:
        DOWNLOAD_QUEUE[:] = [
            it for it in DOWNLOAD_QUEUE
            if it['status'] not in ('completed', 'error', 'cancelled')
        ]
    return jsonify({'success': True, **get_queue_snapshot()})


@app.route('/api/queue/clear-all', methods=['POST'])
def api_queue_clear_all():
    global queue_paused
    auth_err = require_session()
    if auth_err:
        return auth_err
    with queue_lock:
        queue_paused = False
        kept = []
        for it in DOWNLOAD_QUEUE:
            if it['status'] in ('downloading', 'processing'):
                it['_cancel_requested'] = True
                it['_remove_requested'] = True
                it['stage'] = 'Removing...'
                if _active_item_id == it['id'] and _active_item_cancel_event:
                    _active_item_cancel_event.set()
                kept.append(it)
            else:
                _cleanup_item_resume_files(it)
        DOWNLOAD_QUEUE[:] = kept
    return jsonify({'success': True, **get_queue_snapshot()})


# ============ Unified Installed Library API (Cached + Single-Flight Background Scanner) ============

_ROM_SUBDIR_STAT_CACHE = {}
_ROM_SUBDIR_STAT_LOCK = threading.Lock()

_LIBRARY_CACHE_LOCK = threading.Lock()
_LIBRARY_SCAN_DONE = threading.Event()
_LIBRARY_SCAN_DONE.set()
_LIBRARY_CACHE = {
    'snapshot': None,        # {'items': [...], 'count': N, 'target': {...}}
    'loaded_disk': False,
    'scanned_at': 0.0,
    'elapsed_ms': 0,
    'dirty': True,
    'scanning': False,
    'needs_rescan': False,
    'stage': '',
    'found_count': 0,
    'version': 0,
    'last_error': '',
}
_LIBRARY_FRESH_TTL_SEC = 12.0


def _load_persisted_library_cache_unlocked():
    if _LIBRARY_CACHE['loaded_disk']:
        return
    _LIBRARY_CACHE['loaded_disk'] = True
    if not os.path.isfile(LIBRARY_CACHE_FILE):
        return
    try:
        with open(LIBRARY_CACHE_FILE, 'r', encoding='utf-8') as f:
            cached = json.load(f)
        if isinstance(cached, dict) and isinstance(cached.get('items'), list):
            _LIBRARY_CACHE['snapshot'] = {
                'items': cached['items'],
                'count': len(cached['items']),
                'target': cached.get('target') or {'connected': False, 'target_type': 'local', 'space': None, 'error': ''},
            }
            _LIBRARY_CACHE['version'] = max(_LIBRARY_CACHE['version'], 1)
    except Exception:
        pass


def _save_persisted_library_cache(snapshot):
    try:
        _atomic_write_json(LIBRARY_CACHE_FILE, snapshot)
    except Exception:
        pass


def invalidate_library_cache(trigger_rescan=False):
    """Mark the cached library snapshot stale (zero-cost); optionally kick off a single-flight background refresh."""
    with _LIBRARY_CACHE_LOCK:
        _LIBRARY_CACHE['dirty'] = True
        if _LIBRARY_CACHE['scanning']:
            _LIBRARY_CACHE['needs_rescan'] = True
    if trigger_rescan:
        _start_background_library_scan(force=True)


def _collect_library_snapshot(progress_cb=None, partial_cb=None):
    """Scan Xbox 360 GOD/XBLA/DLC/TU, Original Xbox, Salvia ROMs, and Downloads into one unified list.
    Optimized with os.scandir(), O(1) protected-dir prefix checks, mtime-cached subdir sizes, O(1) cover index,
    and live incremental batch streaming so giant libraries show games immediately without stalling.
    """
    items = []
    settings = get_target_settings()
    target_info = {'connected': False, 'target_type': settings['target_type'], 'space': None, 'error': ''}
    xbox_seen_tids = set()
    scanned_content_dirs = set()
    scanned_xog_dirs = set()

    # Build O(1) cover-cache index up front (<2ms) so every streamed batch immediately knows cached covers
    cached_asset_idx = {fn for fn, sz in x360.list_cached_asset_filenames(ASSETS_CACHE_DIR) if sz > 200}

    def _annotate_cover(it):
        ext0 = (it.get('formats') or [''])[0]
        eff_ck = infer_console_from_ext(it.get('console_key', ''), ext0)
        it['has_cached_cover'] = x360.has_cached_asset_in_index(eff_ck, it.get('asset_key', ''), 'boxart', cached_asset_idx)
        return it

    last_published_idx = [0]
    last_published_ts = [time.monotonic()]

    def _emit(stage, force_partial=False):
        if progress_cb:
            try:
                progress_cb(stage, len(items))
            except Exception:
                pass
        if partial_cb and len(items) > last_published_idx[0]:
            now_m = time.monotonic()
            delta = len(items) - last_published_idx[0]
            if force_partial or delta >= 60 or (now_m - last_published_ts[0]) >= 0.35:
                batch = items[last_published_idx[0]:]
                last_published_idx[0] = len(items)
                last_published_ts[0] = now_m
                try:
                    partial_cb(batch, stage, dict(target_info))
                except Exception:
                    pass

    _emit('Scanning Xbox 360 & Original Xbox titles...')
    try:
        target = build_active_target(settings, create_if_missing=False)
        if target is None:
            target_info['connected'] = False
            target_info['error'] = f"Target drive '{settings.get('local_path', '')}' is not connected."
            xbox_games = []
        else:
            xbox_games = target.scan_xbox_library(icon_cache_dir=ASSETS_CACHE_DIR)
            target_info['connected'] = True
            if isinstance(target, x360.LocalTarget):
                target_info['path'] = target.root_path
                target_info['space'] = target.free_space_bytes()
                scanned_content_dirs.add(os.path.abspath(target.resolve(target.config['content_path'])))
                if target.config.get('xbox360_games_path'):
                    scanned_content_dirs.add(os.path.abspath(target.resolve(target.config['xbox360_games_path'])))
                scanned_xog_dirs.add(os.path.abspath(target.resolve(target.config['xbox_og_path'])))
            else:
                target_info['path'] = f"ftp://{target.host}:{target.port}/{target.device}"

        for g in xbox_games:
            xbox_seen_tids.add(g['title_id'])
            g['source'] = 'target'
            g['asset_key'] = g['title_id']
            items.append(_annotate_cover(g))
        if items:
            _emit('Loaded Xbox 360 & Original Xbox titles', force_partial=True)

        if target is not None and isinstance(target, x360.FTPTarget):
            _emit('Scanning FTP Salvia ROM folders...')
            try:
                for fg in target.scan_salvia_roms(CONSOLE_CONFIG):
                    items.append(_annotate_cover(fg))
                _emit('Loaded FTP Salvia ROMs', force_partial=True)
            except Exception as ftp_rom_err:
                logger.warning(f"FTP Salvia ROM scan notice: {ftp_rom_err}")
    except Exception as e:
        target_info['error'] = str(e)

    # Scan custom xbox360 / xbox360_content / xbox_og folders ONLY if they point somewhere outside the active target
    for custom_key in ('xbox360', 'xbox360_content'):
        custom_x360 = get_download_folder(custom_key)
        if custom_x360 and os.path.isdir(custom_x360) and os.path.abspath(custom_x360) not in scanned_content_dirs:
            scanned_content_dirs.add(os.path.abspath(custom_x360))
            alt_target = x360.LocalTarget(custom_x360, txbm_config={
                **x360.DEFAULT_TXBM_CONFIG, 'xbox360_games_path': '', 'content_path': '__none__', 'xbox_og_path': '__none__'
            })
            for g in alt_target.scan_xbox_library(icon_cache_dir=ASSETS_CACHE_DIR):
                if g['title_id'] not in xbox_seen_tids:
                    xbox_seen_tids.add(g['title_id'])
                    g['source'] = 'local_folder'
                    g['asset_key'] = g['title_id']
                    items.append(_annotate_cover(g))

    custom_xog = get_download_folder('xbox_og')
    if custom_xog and os.path.isdir(custom_xog) and os.path.abspath(custom_xog) not in scanned_xog_dirs:
        alt_og = x360.LocalTarget(custom_xog, txbm_config={
            **x360.DEFAULT_TXBM_CONFIG, 'xbox360_games_path': '__none__', 'content_path': '__none__', 'xbox_og_path': ''
        })
        for g in alt_og.scan_xbox_library(icon_cache_dir=ASSETS_CACHE_DIR):
            if g['title_id'] not in xbox_seen_tids:
                xbox_seen_tids.add(g['title_id'])
                g['source'] = 'local_folder'
                g['asset_key'] = g['title_id']
                items.append(_annotate_cover(g))

    # Pre-normalize protected system directories for fast O(1)/prefix checks (avoids O(N*M) commonpath syscalls)
    all_dl_folders = get_all_download_folders()
    roms_root_dir = all_dl_folders.get('roms_root') or ''
    protected_dirs_raw = set(scanned_content_dirs) | set(scanned_xog_dirs)
    for v in all_dl_folders.values():
        if v:
            protected_dirs_raw.add(os.path.abspath(v))
    for root_base in [settings.get('local_path') if settings['target_type'] == 'local' else '', BASE_DOWNLOAD_DIR]:
        if root_base:
            for sub in (
                'Apps', os.path.join('Apps', 'Aurora'), os.path.join('Apps', 'Salvia'),
                os.path.join('Apps', 'Salvia', 'roms'),
                'BadUpdatePayload', 'Emulators', 'Games Xbox', 'Games Xbox360',
                'Homebrew', 'Downloads', 'Content', 'Games', 'Aurora', 'Salvia', 'Roms',
            ):
                protected_dirs_raw.add(os.path.abspath(os.path.join(root_base, sub)))
            roms_base = os.path.join(root_base, settings['txbm'].get('roms_path', 'Apps/Salvia/roms'))
            for rf in SALVIA_CONSOLE_FOLDERS:
                protected_dirs_raw.add(os.path.abspath(os.path.join(roms_base, rf)))
    if roms_root_dir:
        for rf in SALVIA_CONSOLE_FOLDERS:
            protected_dirs_raw.add(os.path.abspath(os.path.join(roms_root_dir, rf)))

    norm_case = os.path.normcase
    sep = os.sep
    protected_exact = {norm_case(os.path.normpath(p)) for p in protected_dirs_raw}
    protected_list_norm = tuple(protected_exact)

    def _is_protected_dir(abs_dir_norm):
        if abs_dir_norm in protected_exact:
            return True
        prefix = abs_dir_norm + sep
        for p in protected_list_norm:
            if p.startswith(prefix):
                return True
        return False

    global_seen_paths = set()
    bios_skip_stems = {
        'neogeo', 'neocdz', 'neocd', 'pgm', 'skns', 'qsound', 'qsound_hle',
        'ym2608', 'decocass', 'isgsm', 'midssio', 'namcoc69', 'namcoc70', 'namcoc75',
        'gba_bios', 'gb_bios', 'gbc_bios', 'sgb_bios', 'bios_cd_u', 'bios_cd_e', 'bios_cd_j',
        'syscard1', 'syscard2', 'syscard3', 'gexpress', 'lynxboot', 'disksys', 'panafz10',
    }

    # Scan Salvia ROM folders, Downloads, and Other directories via fast os.scandir()
    def scan_rom_console(console_key, display_name, default_folder=None, extra_dirs=None):
        dirs = []
        is_salvia_con = bool(default_folder and console_key in CONSOLE_CONFIG and CONSOLE_CONFIG[console_key].get('group') == 'salvia')
        candidates = [
            all_dl_folders.get(console_key, ''),
            os.path.join(roms_root_dir, default_folder) if (roms_root_dir and is_salvia_con) else '',
            os.path.join(settings['local_path'], settings['txbm'].get('roms_path', 'Apps/Salvia/roms'), default_folder)
            if (settings['target_type'] == 'local' and settings.get('local_path') and default_folder)
            else '',
            os.path.join(BASE_DOWNLOAD_DIR, 'Apps', 'Salvia', 'roms', default_folder)
            if is_salvia_con
            else (os.path.join(BASE_DOWNLOAD_DIR, default_folder) if default_folder else ''),
        ]
        if extra_dirs:
            candidates.extend(extra_dirs)
        seen_c = set()
        for candidate in candidates:
            if candidate:
                abs_c = os.path.abspath(candidate)
                key_c = norm_case(abs_c)
                if key_c not in seen_c:
                    seen_c.add(key_c)
                    dirs.append(abs_c)

        for folder_path in dirs:
            if not os.path.isdir(folder_path):
                continue
            try:
                with os.scandir(folder_path) as it_entries:
                    entries_list = list(it_entries)
            except OSError as e:
                logger.warning(f"Cannot scan ROM folder {folder_path}: {e}")
                continue
            if not entries_list:
                continue

            _emit(f'Scanning {display_name}...')
            entries_list.sort(key=lambda e: e.name)
            for de in entries_list:
                entry = de.name
                if entry.endswith('.part') or entry.startswith('.') or entry.startswith('@'):
                    continue
                full = os.path.abspath(de.path)
                full_key = norm_case(full)
                if full_key in global_seen_paths:
                    continue

                try:
                    is_dir = de.is_dir(follow_symlinks=False)
                except OSError:
                    continue

                if is_dir:
                    if _is_protected_dir(norm_case(os.path.normpath(full))):
                        continue
                    global_seen_paths.add(full_key)
                    try:
                        dir_mtime = de.stat(follow_symlinks=False).st_mtime_ns
                    except OSError:
                        dir_mtime = 0
                    cached_sub = None
                    with _ROM_SUBDIR_STAT_LOCK:
                        hit = _ROM_SUBDIR_STAT_CACHE.get(full_key)
                        if hit and hit[0] == dir_mtime:
                            cached_sub = hit[1]
                    if cached_sub is not None:
                        fsize, fcount = cached_sub
                    else:
                        fsize, fcount = x360._scandir_tree_size(full, skip_dotfiles=True)
                        with _ROM_SUBDIR_STAT_LOCK:
                            if len(_ROM_SUBDIR_STAT_CACHE) > 25000:
                                _ROM_SUBDIR_STAT_CACHE.clear()
                            _ROM_SUBDIR_STAT_CACHE[full_key] = (dir_mtime, (fsize, fcount))
                    if fcount == 0:
                        continue
                    item_id = 'rom_' + hashlib.md5(full.encode('utf-8')).hexdigest()[:10]
                    items.append(_annotate_cover({
                        'id': item_id,
                        'title': entry,
                        'title_id': '',
                        'platform': 'salvia',
                        'console_key': console_key,
                        'console_name': display_name,
                        'formats': ['DISC'],
                        'has_base_game': True,
                        'has_stfs_icon': False,
                        'dlc_only_warning': False,
                        'total_size': fsize,
                        'asset_key': item_id,
                        'source': 'local_rom',
                        'full_path': full,
                        'folder': folder_path,
                        'discs': [{
                            'name': f'{entry} ({fcount} files)',
                            'filename': entry,
                            'rel_path': full,
                            'full_path': full,
                            'data_rel_path': '',
                            'data_full_path': '',
                            'size': fsize,
                            'type_label': f'{display_name} Disc Set',
                        }],
                        'dlcs': [], 'tus': [], 'xblas': [], 'other_items': [],
                    }))
                    _emit(f'Scanning {display_name}...')
                    continue

                try:
                    if not de.is_file(follow_symlinks=False):
                        continue
                    fsize = de.stat(follow_symlinks=False).st_size
                except OSError:
                    continue

                stem, ext_raw = os.path.splitext(entry)
                if stem.lower() in bios_skip_stems or stem.lower().startswith('scph'):
                    continue

                global_seen_paths.add(full_key)
                ext = ext_raw.lstrip('.').upper()
                item_id = 'rom_' + hashlib.md5(full.encode('utf-8')).hexdigest()[:10]
                items.append(_annotate_cover({
                    'id': item_id,
                    'title': stem,
                    'title_id': '',
                    'platform': 'salvia',
                    'console_key': console_key,
                    'console_name': display_name,
                    'formats': [ext] if ext else ['ROM'],
                    'has_base_game': True,
                    'has_stfs_icon': False,
                    'dlc_only_warning': False,
                    'total_size': fsize,
                    'asset_key': item_id,
                    'source': 'local_rom',
                    'full_path': full,
                    'folder': folder_path,
                    'discs': [{
                        'name': entry,
                        'filename': entry,
                        'rel_path': full,
                        'full_path': full,
                        'data_rel_path': '',
                        'data_full_path': '',
                        'size': fsize,
                        'type_label': display_name,
                    }],
                    'dlcs': [], 'tus': [], 'xblas': [], 'other_items': [],
                }))
                if (len(items) - last_published_idx[0]) >= 60:
                    _emit(f'Scanning {display_name}...')

    for ckey, cfg in CONSOLE_CONFIG.items():
        if cfg.get('group') == 'salvia':
            scan_rom_console(ckey, cfg['name'], cfg['folder'])
            _emit(f'Scanned {cfg["name"]}', force_partial=True)

    dl_unspec = get_unspecified_downloads_dir()
    if dl_unspec and os.path.isdir(dl_unspec):
        scan_rom_console('all', 'Downloads', None, extra_dirs=[dl_unspec])
    scan_rom_console('other', 'Other', 'other')

    items.sort(key=lambda x: (0 if x['platform'] in ('xbox360', 'xbla', 'xbox_og') else 1, x['title'].lower()))
    return {'items': items, 'count': len(items), 'target': target_info}


def _library_scan_worker():
    while True:
        t0 = time.monotonic()
        try:
            def _on_prog(stage, found_count):
                with _LIBRARY_CACHE_LOCK:
                    _LIBRARY_CACHE['stage'] = stage
                    _LIBRARY_CACHE['found_count'] = max(_LIBRARY_CACHE['found_count'], found_count)

            def _on_partial(new_batch, stage, tinfo):
                if not new_batch:
                    return
                with _LIBRARY_CACHE_LOCK:
                    cur_snap = _LIBRARY_CACHE['snapshot']
                    existing_items = list(cur_snap['items']) if (cur_snap and cur_snap.get('items')) else []
                    by_id = {it['id']: idx for idx, it in enumerate(existing_items) if it and it.get('id')}
                    added_or_updated = False
                    for it in new_batch:
                        iid = it.get('id')
                        if not iid:
                            continue
                        if iid in by_id:
                            existing_items[by_id[iid]] = it
                        else:
                            by_id[iid] = len(existing_items)
                            existing_items.append(it)
                            added_or_updated = True
                    if added_or_updated or cur_snap is None:
                        _LIBRARY_CACHE['snapshot'] = {
                            'items': existing_items,
                            'count': len(existing_items),
                            'target': tinfo or (cur_snap.get('target') if cur_snap else {}),
                        }
                        _LIBRARY_CACHE['version'] += 1
                    _LIBRARY_CACHE['stage'] = stage
                    _LIBRARY_CACHE['found_count'] = max(_LIBRARY_CACHE['found_count'], len(existing_items))

            snap = _collect_library_snapshot(progress_cb=_on_prog, partial_cb=_on_partial)
            elapsed_ms = int((time.monotonic() - t0) * 1000)
            _save_persisted_library_cache(snap)
            with _LIBRARY_CACHE_LOCK:
                _LIBRARY_CACHE['snapshot'] = snap
                _LIBRARY_CACHE['scanned_at'] = time.monotonic()
                _LIBRARY_CACHE['elapsed_ms'] = elapsed_ms
                _LIBRARY_CACHE['dirty'] = False
                _LIBRARY_CACHE['last_error'] = ''
                _LIBRARY_CACHE['version'] += 1
                _LIBRARY_CACHE['found_count'] = snap['count']
                _LIBRARY_CACHE['stage'] = 'Ready'
                rerun = _LIBRARY_CACHE['needs_rescan']
                _LIBRARY_CACHE['needs_rescan'] = False
                if not rerun:
                    _LIBRARY_CACHE['scanning'] = False
                    _LIBRARY_SCAN_DONE.set()
                    return
        except Exception as exc:
            logger.exception('Background library scan failed')
            with _LIBRARY_CACHE_LOCK:
                _LIBRARY_CACHE['last_error'] = str(exc)
                _LIBRARY_CACHE['scanning'] = False
                _LIBRARY_CACHE['needs_rescan'] = False
                _LIBRARY_SCAN_DONE.set()
                return


def _start_background_library_scan(force=False):
    """Start at most ONE background scan thread (single-flight); concurrent callers share the active scan."""
    with _LIBRARY_CACHE_LOCK:
        _load_persisted_library_cache_unlocked()
        if _LIBRARY_CACHE['scanning']:
            if force:
                _LIBRARY_CACHE['needs_rescan'] = True
            return False
        now = time.monotonic()
        is_fresh = (
            _LIBRARY_CACHE['snapshot'] is not None
            and not _LIBRARY_CACHE['dirty']
            and (now - _LIBRARY_CACHE['scanned_at']) < _LIBRARY_FRESH_TTL_SEC
        )
        if is_fresh and not force:
            return False
        _LIBRARY_CACHE['scanning'] = True
        _LIBRARY_CACHE['needs_rescan'] = False
        _LIBRARY_CACHE['stage'] = 'Starting library scan...'
        _LIBRARY_SCAN_DONE.clear()

    t = threading.Thread(target=_library_scan_worker, name='LibraryScanner', daemon=True)
    t.start()
    return True


def _get_library_snapshot_cached(force_refresh=False, wait_sync=False, initial_wait_sec=1.2):
    """Return cached library snapshot immediately without blocking UI; refreshes asynchronously if stale."""
    with _LIBRARY_CACHE_LOCK:
        _load_persisted_library_cache_unlocked()
        has_snap = _LIBRARY_CACHE['snapshot'] is not None
        now = time.monotonic()
        stale = (
            force_refresh
            or not has_snap
            or _LIBRARY_CACHE['dirty']
            or (now - _LIBRARY_CACHE['scanned_at']) >= _LIBRARY_FRESH_TTL_SEC
        )

    if stale:
        _start_background_library_scan(force=force_refresh)

    if wait_sync:
        _LIBRARY_SCAN_DONE.wait(timeout=60.0)
    elif not has_snap:
        # On very first boot with no persisted cache yet, wait briefly so small libraries finish in 1 round-trip
        _LIBRARY_SCAN_DONE.wait(timeout=initial_wait_sec)

    with _LIBRARY_CACHE_LOCK:
        snap = _LIBRARY_CACHE['snapshot']
        if snap is None:
            snap = {
                'items': [],
                'count': 0,
                'target': {'connected': False, 'target_type': get_target_settings()['target_type'], 'space': None, 'error': ''},
            }
        return {
            'items': snap['items'],
            'count': snap['count'],
            'target': snap['target'],
            'scanning': _LIBRARY_CACHE['scanning'],
            'scan_stage': _LIBRARY_CACHE['stage'],
            'scan_found': _LIBRARY_CACHE['found_count'],
            'scan_version': _LIBRARY_CACHE['version'],
            'scan_elapsed_ms': _LIBRARY_CACHE['elapsed_ms'],
            'cached': not wait_sync and _LIBRARY_CACHE['scanning'],
        }


@app.route('/api/library/status', methods=['GET'])
def api_unified_library_status():
    """Ultra-lightweight (<1ms) library scan status endpoint for non-blocking background progress."""
    auth_err = require_session()
    if auth_err:
        return auth_err
    with _LIBRARY_CACHE_LOCK:
        _load_persisted_library_cache_unlocked()
        snap = _LIBRARY_CACHE['snapshot']
        return jsonify({
            'scanning': _LIBRARY_CACHE['scanning'],
            'stage': _LIBRARY_CACHE['stage'],
            'found_count': _LIBRARY_CACHE['found_count'],
            'count': snap['count'] if snap else 0,
            'scan_version': _LIBRARY_CACHE['version'],
            'scan_elapsed_ms': _LIBRARY_CACHE['elapsed_ms'],
            'dirty': _LIBRARY_CACHE['dirty'],
            'error': _LIBRARY_CACHE['last_error'],
        })


@app.route('/api/library', methods=['GET'])
def api_unified_library():
    """Return ONE unified library instantly from cache while refreshing asynchronously in the background."""
    auth_err = require_session()
    if auth_err:
        return auth_err
    force_refresh = request.args.get('refresh', '0') in ('1', 'true', 'yes')
    wait_sync = request.args.get('wait', '0') in ('1', 'true', 'yes')
    return jsonify(_get_library_snapshot_cached(force_refresh=force_refresh, wait_sync=wait_sync))


@app.route('/api/library/asset/<console_key>/<asset_key>/<asset_type>')
def api_library_asset(console_key, asset_key, asset_type):
    """Instant, non-blocking asset endpoint: serves cached files immediately; enqueues missing assets in background."""
    auth_err = require_session()
    if auth_err:
        return auth_err
    if asset_type not in ('boxart', 'title', 'snap', 'icon'):
        return jsonify({'error': 'Invalid asset type'}), 400

    title_name = request.args.get('title', '')
    ext_hint = request.args.get('ext', '').strip().lstrip('.').lower()
    eff_console = infer_console_from_ext(console_key, ext_hint)

    cached = x360.get_cached_asset_path(eff_console, asset_key, asset_type, ASSETS_CACHE_DIR)
    if cached and os.path.isfile(cached):
        return send_file(cached)

    # Enqueue background fetch without blocking this HTTP request!
    if asset_type != 'icon' and request.args.get('enqueue', '1') != '0':
        settings = get_target_settings()
        ASSET_PREFETCHER.enqueue(
            console_key=eff_console,
            asset_key=asset_key,
            asset_type=asset_type,
            title_name=title_name,
            primary_source=settings.get('cover_source', 'xboxunity'),
            ext_hint=ext_hint,
        )

    if asset_type != 'boxart':
        return ('', 404)

    label = html.escape(CONSOLE_CONFIG.get(eff_console, {}).get('name', 'GAME').upper()[:16])
    sub = html.escape(re.sub(r'[^0-9A-Za-z ._\'-]', '', title_name or asset_key)[:22])
    accent = '#238636' if eff_console in ('xbox360', 'xbox_og') else '#1f6feb'
    svg = (
        '<svg xmlns="http://www.w3.org/2000/svg" width="220" height="300" viewBox="0 0 220 300">'
        '<rect width="220" height="300" rx="10" fill="#161b22"/>'
        '<rect x="8" y="8" width="204" height="284" rx="6" fill="none" stroke="#30363d" stroke-width="2"/>'
        f'<rect x="8" y="8" width="204" height="32" rx="6" fill="{accent}"/>'
        f'<text x="110" y="29" fill="#ffffff" font-family="sans-serif" font-size="12" font-weight="bold" text-anchor="middle">{label}</text>'
        f'<text x="110" y="155" fill="#c9d1d9" font-family="sans-serif" font-size="12" text-anchor="middle">{sub}</text>'
        '<text x="110" y="180" fill="#6e7681" font-family="sans-serif" font-size="10" text-anchor="middle">Cover Pending</text>'
        '</svg>'
    )
    return Response(svg, mimetype='image/svg+xml', headers={'Cache-Control': 'no-store'})


@app.route('/api/library/assets/prefetch', methods=['POST'])
def api_library_assets_prefetch():
    auth_err = require_session()
    if auth_err:
        return auth_err
    data = request.get_json(silent=True) or {}
    req_items = data.get('items', [])
    if not isinstance(req_items, list):
        return jsonify({'error': 'items list required'}), 400
    settings = get_target_settings()
    primary = settings.get('cover_source', 'xboxunity')
    normalized = []
    for it in req_items[:1200]:
        if not isinstance(it, dict):
            continue
        ext_h = str(it.get('ext', '')).strip().lstrip('.').lower()
        ck = infer_console_from_ext(str(it.get('console_key', '')).strip(), ext_h)
        normalized.append({
            'console_key': ck,
            'asset_key': str(it.get('asset_key', '')).strip(),
            'asset_type': str(it.get('asset_type', 'boxart')).strip(),
            'title': str(it.get('title', '')).strip(),
            'ext': ext_h,
        })
    enqueued = ASSET_PREFETCHER.enqueue_batch(normalized, primary_source=primary)
    st = ASSET_PREFETCHER.status()
    st['enqueued'] = enqueued
    return jsonify(st)


@app.route('/api/library/assets/status', methods=['GET'])
def api_library_assets_status():
    auth_err = require_session()
    if auth_err:
        return auth_err
    return jsonify(ASSET_PREFETCHER.status())


@app.route('/api/library/refresh-assets', methods=['POST'])
def api_library_refresh_assets():
    auth_err = require_session()
    if auth_err:
        return auth_err
    data = request.get_json(silent=True) or {}
    ASSET_PREFETCHER.reset(clear_files=bool(data.get('clear_files', False)))
    return jsonify({'success': True})


@app.route('/api/library/delete', methods=['POST'])
def api_library_delete():
    auth_err = require_session()
    if auth_err:
        return auth_err

    data = request.get_json(silent=True) or {}
    source = data.get('source', 'target')
    paths = data.get('paths', [])
    if isinstance(paths, str):
        paths = [paths]
    if not paths:
        return jsonify({'error': 'No paths specified'}), 400

    try:
        deleted = []
        if source == 'target':
            target = build_active_target()
            for p in paths:
                if p:
                    target.delete_path(p)
                    deleted.append(p)
        else:
            allowed_roots = [os.path.abspath(BASE_DOWNLOAD_DIR)]
            for v in get_all_download_folders().values():
                if v:
                    allowed_roots.append(os.path.abspath(v))
            settings = get_target_settings()
            if settings.get('local_path'):
                allowed_roots.append(os.path.abspath(settings['local_path']))

            for p in paths:
                abs_p = os.path.abspath(p)
                matched_roots = [
                    ar for ar in allowed_roots
                    if os.path.exists(ar) and x360.is_within_dir(abs_p, ar, allow_equal=False)
                ]
                if not matched_roots:
                    raise ValueError(f'Refusing to delete path outside configured folders: {p}')
                if os.path.isdir(abs_p):
                    shutil.rmtree(abs_p)
                elif os.path.isfile(abs_p):
                    os.remove(abs_p)
                deleted.append(abs_p)

                best_root = max(matched_roots, key=len)
                parent = os.path.dirname(abs_p)
                for _ in range(2):
                    if not x360.is_within_dir(parent, best_root, allow_equal=False):
                        break
                    if not x360.prune_empty_dir_ignoring_macos_junk(parent):
                        break
                    parent = os.path.dirname(parent)

        invalidate_library_cache(trigger_rescan=True)
        return jsonify({'success': True, 'deleted': deleted})
    except Exception as e:
        return jsonify({'error': str(e)}), 400


# ============ Download History API ============

@app.route('/api/download-history', methods=['GET'])
def api_get_download_history():
    auth_err = require_session()
    if auth_err:
        return auth_err
    entries, total = get_history_entries(request.args.get('status', 'all'), request.args.get('q', ''))
    return jsonify({'history': entries, 'total': total})


@app.route('/api/download-history', methods=['DELETE'])
def api_clear_download_history():
    auth_err = require_session()
    if auth_err:
        return auth_err
    clear_history_entries()
    return jsonify({'success': True})


@app.route('/api/download-history/<entry_id>', methods=['DELETE'])
def api_delete_history_entry(entry_id):
    auth_err = require_session()
    if auth_err:
        return auth_err
    if not delete_history_entry(entry_id):
        return jsonify({'error': 'Not found'}), 404
    return jsonify({'success': True})


# ============ Paths, Target Config & Drive Mapping APIs ============

@app.route('/favicon.ico')
def favicon():
    for candidate in (
        os.path.join(RESOURCE_DIR, 'windows', 'AppIcon.ico'),
        os.path.join(BASE_DIR, 'windows', 'AppIcon.ico'),
    ):
        if os.path.isfile(candidate):
            return send_file(candidate, mimetype='image/x-icon')
    for png_cand in (
        os.path.join(RESOURCE_DIR, 'static', 'app_icon.png'),
        os.path.join(BASE_DIR, 'static', 'app_icon.png'),
    ):
        if os.path.isfile(png_cand):
            return send_file(png_cand, mimetype='image/png')
    svg_path = os.path.join(RESOURCE_DIR, 'static', 'favicon.svg')
    if os.path.isfile(svg_path):
        return send_file(svg_path, mimetype='image/svg+xml')
    return '', 204


@app.route('/api/health', methods=['GET'])
def api_health():
    return jsonify({
        'ok': True,
        'app': '360Central',
        'macos_app': IS_MACOS_APP,
        'windows_app': IS_WINDOWS_APP,
        'desktop_app': IS_DESKTOP_APP,
        'data_dir': DATA_DIR,
        'download_dir': BASE_DOWNLOAD_DIR,
    })


@app.route('/api/drives', methods=['GET'])
def api_drives():
    auth_err = require_session()
    if auth_err:
        return auth_err
    return jsonify({'drives': x360.list_removable_volumes()})


@app.route('/api/console-config')
def get_console_config():
    return jsonify({'consoles': CONSOLE_CONFIG})


@app.route('/api/download-folders', methods=['GET'])
def get_download_folders():
    auth_err = require_session()
    if auth_err:
        return auth_err
    t_cfg = get_target_settings()
    lp = str(t_cfg.get('local_path') or '').strip()
    t_connected = (
        t_cfg.get('target_type') == 'ftp'
        or (bool(lp) and not _is_unmounted_external_path(lp) and os.path.isdir(lp))
    )
    return jsonify({
        'folders': get_all_download_folders(),
        'target': t_cfg,
        'target_connected': t_connected,
        'macos_app': IS_MACOS_APP,
        'windows_app': IS_WINDOWS_APP,
        'desktop_app': IS_DESKTOP_APP,
        'default_download_dir': BASE_DOWNLOAD_DIR,
        'capabilities': {
            'iso2god_cli': bool(x360.find_iso2god_cli()),
            'seven_zip': bool(x360.find_7z_extractor()[0]),
        }
    })


@app.route('/api/download-folders/<key>', methods=['POST'])
def set_download_folder_api(key):
    auth_err = require_session()
    if auth_err:
        return auth_err
    if key not in SPECIAL_FOLDER_KEYS and key not in CONSOLE_CONFIG:
        return jsonify({'error': f'Unknown folder key: {key}'}), 400

    data = request.get_json(silent=True) or {}
    try:
        saved = set_download_folder(key, str(data.get('folder') or ''))
        return jsonify({'success': True, 'folder': saved})
    except (FileNotFoundError, ValueError) as e:
        return jsonify({'error': str(e)}), 400
    except Exception as e:
        return jsonify({'error': f'Failed to set folder: {e}'}), 500


@app.route('/api/paths/map-drive', methods=['POST'])
def api_map_drive_paths():
    auth_err = require_session()
    if auth_err:
        return auth_err
    data = request.get_json(silent=True) or {}
    drive_root = str(data.get('drive_root') or '').strip()
    if not drive_root:
        return jsonify({'error': 'Select a drive root path first.'}), 400
    try:
        folders, target_cfg = map_all_paths_to_drive(drive_root)
        invalidate_library_cache()
        return jsonify({'success': True, 'folders': folders, 'target': target_cfg})
    except Exception as e:
        return jsonify({'error': str(e)}), 400


@app.route('/api/target/config', methods=['POST'])
def api_save_target_config():
    auth_err = require_session()
    if auth_err:
        return auth_err
    data = request.get_json(silent=True) or {}
    updated = update_target_settings(data)
    if data.get('write_txbm'):
        try:
            build_active_target(updated).save_txbm()
        except Exception as e:
            return jsonify({'success': True, 'target': updated, 'txbm_warning': str(e)})
    return jsonify({'success': True, 'target': updated})


@app.route('/api/target/connect', methods=['POST'])
def api_connect_target():
    auth_err = require_session()
    if auth_err:
        return auth_err
    data = request.get_json(silent=True) or {}
    settings = update_target_settings(data)
    try:
        if settings['target_type'] == 'ftp':
            target = build_active_target(settings)
            info = target.test_connection()
            update_target_settings({'txbm': info.get('txbm_config', settings['txbm'])})
            return jsonify({
                'connected': True,
                'target_type': 'ftp',
                'welcome': info.get('welcome', ''),
                'devices': info.get('devices', []),
                'txbm': target.config,
            })
        local_path = settings.get('local_path', '').strip() or BASE_DOWNLOAD_DIR
        _ensure_mounted_dir(local_path)
        target = x360.LocalTarget(local_path, txbm_config=settings['txbm'], prefer_disk_txbm=True)
        space = target.free_space_bytes()
        has_txbm = os.path.isfile(target.txbm_path)
        update_target_settings({'txbm': target.config})
        return jsonify({
            'connected': True,
            'target_type': 'local',
            'path': target.root_path,
            'has_txbm': has_txbm,
            'space': space,
            'txbm': target.config,
        })
    except Exception as e:
        return jsonify({'connected': False, 'error': str(e)}), 400


def _collect_arp_lan_ips(own_ip=''):
    """Collect candidate IPv4 addresses from the local ARP neighbor cache (Windows & macOS)."""
    found = []
    seen = set()
    try:
        out = subprocess.check_output(['arp', '-a'], timeout=2.0, stderr=subprocess.DEVNULL).decode('utf-8', 'ignore')
        for m in re.finditer(r'\b((?:\d{1,3}\.){3}\d{1,3})\b', out):
            ip = m.group(1)
            if ip in seen or ip == own_ip:
                continue
            parts = ip.split('.')
            if len(parts) != 4:
                continue
            try:
                nums = [int(p) for p in parts]
            except ValueError:
                continue
            if any(n < 0 or n > 255 for n in nums):
                continue
            # Keep RFC1918 private LAN unicast hosts (skip broadcast/multicast/loopback)
            if nums[0] in (127, 224, 239, 255) or nums[3] in (0, 255):
                continue
            if nums[0] == 10 or (nums[0] == 192 and nums[1] == 168) or (nums[0] == 172 and 16 <= nums[1] <= 31):
                seen.add(ip)
                found.append(ip)
    except Exception:
        pass
    return found


def _probe_xbox_ftp_endpoint(ip, port, timeout_s=0.35):
    """Fast TCP probe + FTP banner read to detect 360Central / Aurora / XeXMenu / Xbox 360 on LAN."""
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    sock.settimeout(timeout_s)
    try:
        if sock.connect_ex((ip, int(port))) != 0:
            return None
        banner = ''
        try:
            sock.settimeout(0.45)
            raw = sock.recv(512)
            banner = raw.decode('utf-8', 'ignore').strip().splitlines()[0] if raw else ''
        except OSError:
            banner = ''
        lo = banner.lower()
        is_xbox_banner = any(tok in lo for tok in ('360central', 'aurora', 'xbox', 'xexmenu', 'freestyle', 'fsd', 'ftpd'))
        score = 100 if '360central' in lo else (90 if 'aurora' in lo else (80 if is_xbox_banner else 35))
        label = 'Xbox 360 (360Central)' if '360central' in lo else (
            'Xbox 360 (Aurora)' if 'aurora' in lo else (
                'Xbox 360 (FTP)' if is_xbox_banner else 'LAN FTP Host'
            )
        )
        return {
            'ip': ip,
            'port': int(port),
            'banner': banner[:120],
            'label': label,
            'is_xbox': is_xbox_banner,
            'score': score,
            'source': 'ftp_scan',
        }
    except OSError:
        return None
    finally:
        try:
            sock.close()
        except OSError:
            pass


@app.route('/api/target/discover', methods=['POST'])
def api_target_discover():
    """Auto-Find Xbox 360 consoles on the local network (paired consoles + active streams + fast parallel LAN FTP scan)."""
    auth_err = require_session()
    if auth_err:
        return auth_err

    own_ip = comp_mod.detect_lan_ipv4()
    results_by_ip = {}

    # 1. Instant hits from paired Companion consoles & active audio/video streams
    try:
        for c in COMPANION_MGR.get_paired_consoles():
            cip = str(c.get('console_ip') or '').strip()
            if cip and cip not in ('127.0.0.1', '0.0.0.0'):
                results_by_ip[cip] = {
                    'ip': cip,
                    'port': int(c.get('ftp_port') or 21),
                    'banner': f"Paired Companion ({c.get('console_name') or 'Xbox 360'})",
                    'label': c.get('console_name') or 'Xbox 360 (Paired)',
                    'is_xbox': True,
                    'score': 120,
                    'source': 'companion_paired',
                }
    except Exception:
        pass

    try:
        st = STREAM_RX.get_status()
        for src_ip in (st.get('audio_source_ip'), st.get('video_source_ip')):
            sip = str(src_ip or '').strip()
            if sip and sip not in ('127.0.0.1', '0.0.0.0') and sip not in results_by_ip:
                results_by_ip[sip] = {
                    'ip': sip,
                    'port': 21,
                    'banner': 'Active Xbox 360 Audio/Video Stream',
                    'label': 'Xbox 360 (Live Stream)',
                    'is_xbox': True,
                    'score': 115,
                    'source': 'stream_active',
                }
    except Exception:
        pass

    # 2. Build candidate IP list: saved FTP host + ARP neighbors + local /24 subnet
    candidates = []
    seen_c = set()

    def _add_cand(ip_val):
        s = str(ip_val or '').strip()
        if not s or s == own_ip or s in seen_c or s.startswith('127.') or s == '0.0.0.0':
            return
        seen_c.add(s)
        candidates.append(s)

    t_cfg = get_target_settings()
    _add_cand((t_cfg.get('ftp') or {}).get('host'))
    for cip in list(results_by_ip.keys()):
        _add_cand(cip)
    for aip in _collect_arp_lan_ips(own_ip=own_ip):
        _add_cand(aip)

    if own_ip and not own_ip.startswith('127.') and own_ip.count('.') == 3:
        prefix = own_ip.rsplit('.', 1)[0]
        for host_num in range(1, 255):
            _add_cand(f'{prefix}.{host_num}')

    # 3. Parallel fast TCP probe on ports 21 & 2121 (finishes in ~1-2 seconds on a /24 LAN)
    probe_tasks = []
    for ip in candidates:
        probe_tasks.append((ip, 21))
        probe_tasks.append((ip, 2121))

    with ThreadPoolExecutor(max_workers=64) as pool:
        futs = [pool.submit(_probe_xbox_ftp_endpoint, ip, port, 0.28) for ip, port in probe_tasks]
        for fut in futs:
            try:
                hit = fut.result(timeout=2.5)
            except Exception:
                hit = None
            if not hit:
                continue
            hip = hit['ip']
            prev = results_by_ip.get(hip)
            if not prev or hit['score'] > prev['score'] or (prev.get('source') == 'companion_paired' and hit['is_xbox']):
                if prev and prev.get('source') == 'companion_paired':
                    hit['score'] = max(hit['score'], 125)
                    hit['source'] = 'companion_and_ftp'
                results_by_ip[hip] = hit

    devices = sorted(results_by_ip.values(), key=lambda d: (-int(d.get('score', 0)), d.get('ip', '')))
    return jsonify({
        'ok': True,
        'host_ip': own_ip,
        'scanned_hosts': len(candidates),
        'devices': devices,
    })


# ============ Local Import / GOD Conversion Queue ============

deploy_jobs = {}
deploy_cancel_events = {}
deploy_jobs_lock = threading.Lock()


@app.route('/api/import/inspect', methods=['POST'])
def api_import_inspect():
    auth_err = require_session()
    if auth_err:
        return auth_err
    data = request.get_json(silent=True) or {}
    paths = data.get('paths', [])
    if isinstance(paths, str):
        paths = [paths]

    results = []
    for p in paths:
        cleaned = clean_user_path(p)
        if not cleaned:
            continue
        try:
            info = x360.inspect_local_input(cleaned)
            if info.get('input_type') == 'unknown_file' and os.path.isfile(cleaned):
                det_key, det_reason = x360.detect_console_deep(cleaned, CONSOLE_CONFIG)
                if det_key and det_key in CONSOLE_CONFIG and CONSOLE_CONFIG[det_key].get('group') == 'salvia':
                    info['input_type'] = 'salvia_rom'
                    info['console_key'] = det_key
                    info['console_name'] = CONSOLE_CONFIG[det_key]['name']
                    info['detect_reason'] = det_reason
            results.append({'ok': True, 'info': info})
        except Exception as e:
            results.append({'ok': False, 'path': cleaned, 'error': str(e)})
    return jsonify({'items': results})


@app.route('/api/import/deploy', methods=['POST'])
def api_import_deploy():
    auth_err = require_session()
    if auth_err:
        return auth_err

    data = request.get_json(silent=True) or {}
    items = data.get('items', [])
    if not isinstance(items, list) or not items:
        return jsonify({'error': 'Queue at least one file or folder first.'}), 400

    settings = get_target_settings()
    try:
        target = build_active_target(settings)
    except Exception as e:
        return jsonify({'error': str(e)}), 400

    strip_su = settings.get('txbm', {}).get('strip_system_update', True)
    job_id = uuid.uuid4().hex[:12]
    job = {
        'id': job_id,
        'status': 'running',
        'progress': 0,
        'total': len(items),
        'current_item': '',
        'stage': 'Starting...',
        'stage_bytes': 0,
        'stage_total': 0,
        'deployed': [],
        'errors': [],
    }
    ev = threading.Event()
    with deploy_jobs_lock:
        _prune_job_store(deploy_jobs, deploy_cancel_events)
        deploy_jobs[job_id] = job
        deploy_cancel_events[job_id] = ev

    def _worker():
        cancelled = False
        for idx, item in enumerate(items):
            if ev.is_set():
                cancelled = True
                break
            path = clean_user_path(item.get('path', '') if isinstance(item, dict) else item)
            title_override = str(item.get('title', '') if isinstance(item, dict) else '').strip()

            with deploy_jobs_lock:
                job['current_item'] = os.path.basename(path)
                job['stage'] = 'Inspecting...'
                job['stage_bytes'] = 0
                job['stage_total'] = 0

            def _cb(stage, done, total, detail=''):
                with deploy_jobs_lock:
                    job['stage'] = f'{stage}: {detail}' if detail else stage
                    job['stage_bytes'] = done
                    job['stage_total'] = total

            try:
                inspected = x360.inspect_local_input(path)
                handled_salvia = False
                if inspected.get('input_type') in ('unknown_file', 'archive') and os.path.isfile(path):
                    det_key, _ = x360.detect_console_deep(path, CONSOLE_CONFIG, cancel_event=ev)
                    if det_key and det_key in CONSOLE_CONFIG and CONSOLE_CONFIG[det_key].get('group') == 'salvia':
                        handled_salvia = True
                        roms_rel = target.config.get('roms_path', 'Apps/Salvia/roms').strip('/') or 'Apps/Salvia/roms'
                        con_folder = CONSOLE_CONFIG[det_key]['folder']
                        fname = x360.sanitize_folder_name(os.path.basename(path))
                        dest_rel = f"{roms_rel}/{con_folder}/{fname}"
                        _cb(f"Installing {CONSOLE_CONFIG[det_key]['name']} ROM", 0, os.path.getsize(path), fname)
                        target.copy_file(path, dest_rel, progress_cb=lambda d, t, n: _cb('Copying ROM', d, t, n), cancel_event=ev)
                        res = [{'type': 'salvia_rom', 'console': det_key, 'title': title_override or fname, 'dest': dest_rel}]
                if not handled_salvia:
                    res = x360.deploy_input_to_target(
                        path, target, strip_system_update=bool(strip_su),
                        title_override=title_override, progress_cb=_cb, cancel_event=ev
                    )
                with deploy_jobs_lock:
                    job['deployed'].extend(res)
                    job['progress'] = idx + 1
            except InterruptedError:
                cancelled = True
                break
            except Exception as e:
                logger.exception(f"Import deploy failed for {path}")
                with deploy_jobs_lock:
                    job['errors'].append({'path': path, 'error': str(e)})
                    job['progress'] = idx + 1

        with deploy_jobs_lock:
            job['status'] = 'cancelled' if cancelled else 'completed'
            job['stage'] = 'Cancelled' if cancelled else 'Completed'
            job['current_item'] = ''
        if job['deployed']:
            invalidate_library_cache()

    threading.Thread(target=_worker, daemon=True).start()
    return jsonify({'job_id': job_id, 'status': 'started'})


@app.route('/api/import/status/<job_id>')
def api_import_status(job_id):
    auth_err = require_session()
    if auth_err:
        return auth_err
    with deploy_jobs_lock:
        job = deploy_jobs.get(job_id)
        if not job:
            return jsonify({'error': 'Job not found'}), 404
        return jsonify(dict(job))


@app.route('/api/import/cancel/<job_id>', methods=['POST'])
def api_import_cancel(job_id):
    auth_err = require_session()
    if auth_err:
        return auth_err
    with deploy_jobs_lock:
        ev = deploy_cancel_events.get(job_id)
        job = deploy_jobs.get(job_id)
        if not ev or not job:
            return jsonify({'error': 'Job not found'}), 404
        if job['status'] == 'running':
            ev.set()
            job['status'] = 'cancelling'
    return jsonify({'success': True})


# ============ Drive Builder, Formatter & Original Xbox HddX Compatibility ============

drive_build_jobs = {}
drive_build_lock = threading.Lock()
drive_build_cancel_events = {}


def _serialize_drive_build_job(job):
    started_mono = job.get('_started_mono', 0.0)
    finished_mono = job.get('_finished_mono')
    if started_mono:
        end_t = finished_mono if finished_mono is not None else time.monotonic()
        elapsed_sec = max(0, int(round(end_t - started_mono)))
    else:
        elapsed_sec = 0
    return {
        'job_id': job['id'],
        'id': job['id'],
        'status': job['status'],
        'drive_path': job.get('drive_path', ''),
        'stage': job.get('stage', ''),
        'detail': job.get('detail', ''),
        'percent': job.get('percent', 0),
        'cancellable': bool(job.get('cancellable', True)),
        'started_at': job.get('started_at'),
        'completed_at': job.get('completed_at'),
        'elapsed_sec': elapsed_sec,
        'logs': list(job.get('logs') or []),
        'result': job.get('result'),
        'error': job.get('error', ''),
    }


@app.route('/api/drive/inspect', methods=['POST'])
def api_drive_inspect():
    auth_err = require_session()
    if auth_err:
        return auth_err
    data = request.get_json(silent=True) or {}
    drive_path = clean_user_path(data.get('drive_path', ''))
    if not drive_path or not os.path.isdir(drive_path):
        return jsonify({'error': 'Select an existing USB/HDD drive or folder.'}), 400

    safe, target_info = x360.is_safe_formattable_drive(drive_path)
    try:
        usage = shutil.disk_usage(drive_path)
    except OSError as exc:
        return jsonify({'error': f'Drive is not readable or has no media inserted: {exc}'}), 400
    fs = x360.detect_volume_filesystem(drive_path)
    return jsonify({
        'path': os.path.abspath(drive_path),
        'safe_to_format': safe,
        'safety_note': '' if safe else target_info,
        'filesystem': fs,
        'needs_fat32_format': not x360.is_fat32_filesystem(fs),
        'total_bytes': usage.total,
        'free_bytes': usage.free,
        'is_windows': sys.platform == 'win32',
        'is_admin': x360.is_windows_admin(),
        'is_frozen': IS_FROZEN,
    })


@app.route('/api/drive/build/active', methods=['GET'])
def api_drive_build_active():
    auth_err = require_session()
    if auth_err:
        return auth_err
    with drive_build_lock:
        active = next(
            (j for j in drive_build_jobs.values() if j.get('status') in ('running', 'cancelling')),
            None,
        )
        if not active:
            return jsonify({'active': False, 'job': None})
        return jsonify({'active': True, 'job': _serialize_drive_build_job(active)})


@app.route('/api/drive/build/<job_id>', methods=['GET'])
def api_drive_build_status(job_id):
    auth_err = require_session()
    if auth_err:
        return auth_err
    with drive_build_lock:
        job = drive_build_jobs.get(job_id)
        if not job:
            return jsonify({'error': 'Drive build job not found.'}), 404
        return jsonify(_serialize_drive_build_job(job))


@app.route('/api/drive/build/<job_id>/cancel', methods=['POST'])
def api_drive_build_cancel(job_id):
    auth_err = require_session()
    if auth_err:
        return auth_err
    with drive_build_lock:
        job = drive_build_jobs.get(job_id)
        if not job:
            return jsonify({'error': 'Drive build job not found.'}), 404
        if job.get('status') not in ('running', 'cancelling'):
            return jsonify({'success': True, 'status': job.get('status')})
        ev = drive_build_cancel_events.get(job_id)
        if ev:
            ev.set()
        job['status'] = 'cancelling'
        if not job.get('cancellable', True):
            job['detail'] = 'Waiting for active format step to finish before cancelling...'
        else:
            job['detail'] = 'Cancelling drive build...'
        job['logs'].append('Cancellation requested by user...')
    return jsonify({'success': True, 'status': 'cancelling'})


@app.route('/api/drive/build', methods=['POST'])
def api_drive_build():
    auth_err = require_session()
    if auth_err:
        return auth_err
    data = request.get_json(silent=True) or {}
    drive_path = clean_user_path(data.get('drive_path', ''))
    if not drive_path:
        return jsonify({'error': 'Select a USB drive or external HDD first.'}), 400

    format_first = bool(data.get('format_first', False))
    format_confirmed = bool(data.get('format_confirmed', False))

    # Immediate pre-flight validation so errors fail instantaneously before spawning a job
    if format_first:
        if not format_confirmed:
            return jsonify({'error': 'Format confirmation is required before wiping a drive.'}), 400
        safe, target_info = x360.is_safe_formattable_drive(drive_path)
        if not safe:
            return jsonify({'error': target_info}), 400
        if sys.platform == 'win32' and not x360.is_windows_admin():
            if IS_FROZEN:
                return jsonify({
                    'error': 'Formatting on Windows requires Administrator privileges. Right-click 360Central.exe and select "Run as administrator" (or choose "Restart as Administrator" from the system tray icon).'
                }), 403
            return jsonify({
                'error': 'Formatting on Windows requires Administrator privileges. Restart your terminal as Administrator and run `python app.py`.'
            }), 403

    raw_overrides = data.get('local_overrides') or {}
    cleaned_overrides = {
        k: clean_user_path(v) for k, v in raw_overrides.items()
    } if isinstance(raw_overrides, dict) else {}

    include_salvia = bool(data.get('include_salvia', True))
    include_salvia_bios = bool(data.get('include_salvia_bios', True)) and include_salvia
    bios_query = str(data.get('bios_query') or '').strip()
    auto_map_paths = bool(data.get('auto_map_paths', True))
    ia_sess = get_current_ia_session() if include_salvia_bios else None

    preconfig_pc = bool(data.get('preconfig_pc', True))
    preconfig_pc_ip = ''
    preconfig_token = ''
    if preconfig_pc:
        # Auto-enable & start PC Companion Bridge + Stream Receiver when pre-configuration is included!
        try:
            COMPANION_MGR.set_enabled(True, flask_app=app)
            if not STREAM_RX.is_running():
                STREAM_RX.start()
            preconfig_token = COMPANION_MGR.create_or_get_preconfig_token()
            preconfig_pc_ip = comp_mod.detect_lan_ipv4()
        except Exception:
            preconfig_pc_ip = comp_mod.detect_lan_ipv4()

    build_kwargs = dict(
        drive_root=drive_path,
        salvia_console_folders=SALVIA_CONSOLE_FOLDERS,
        format_first=format_first,
        format_confirmed=format_confirmed,
        volume_label=str(data.get('volume_label', 'XBOX360')),
        exploit=str(data.get('exploit', 'abadavatar')),
        bootstrap=str(data.get('bootstrap', 'xeunshackle_max')),
        include_360central=bool(data.get('include_360central', True)),
        include_aurora=bool(data.get('include_aurora', False)),
        include_salvia=include_salvia,
        salvia_mode=str(data.get('salvia_mode', 'direct_boot')),
        include_xexmenu=bool(data.get('include_xexmenu', True)),
        include_nandflasher=bool(data.get('include_nandflasher', False)),
        default_boot=str(data.get('default_boot', '360central')),
        local_overrides=cleaned_overrides,
        download_cache_dir=PKG_CACHE_DIR,
        consoles_json_path=_resolve_shared_consoles_json_path(),
        assets_cache_dir=ASSETS_CACHE_DIR,
        sync_covers=bool(data.get('sync_covers', False)),
        preconfig_pc_ip=preconfig_pc_ip,
        preconfig_companion_port=int(COMPANION_MGR.http_port or 36001),
        preconfig_companion_token=preconfig_token,
        repo_root=BASE_DIR,
    )

    with drive_build_lock:
        active = next(
            (j for j in drive_build_jobs.values() if j.get('status') in ('running', 'cancelling')),
            None,
        )
        if active:
            payload = _serialize_drive_build_job(active)
            payload['reused'] = True
            return jsonify(payload), 202

        # Keep bounded history of finished jobs
        if len(drive_build_jobs) > 20:
            finished_ids = [jid for jid, j in drive_build_jobs.items() if j.get('status') not in ('running', 'cancelling')]
            for old_id in finished_ids[:-10]:
                drive_build_jobs.pop(old_id, None)
                drive_build_cancel_events.pop(old_id, None)

        job_id = uuid.uuid4().hex[:12]
        cancel_ev = threading.Event()
        now_mono = time.monotonic()
        job = {
            'id': job_id,
            'status': 'running',
            'drive_path': drive_path,
            'stage': 'Starting Drive Builder...',
            'detail': f'Target: {drive_path}',
            'percent': 1,
            'cancellable': not format_first,
            'started_at': datetime.now().isoformat(),
            'completed_at': None,
            '_started_mono': now_mono,
            '_finished_mono': None,
            'logs': [f'Starting playable drive build for {drive_path}...'],
            'result': None,
            'error': '',
        }
        drive_build_jobs[job_id] = job
        drive_build_cancel_events[job_id] = cancel_ev

    def _update_job(stage=None, detail=None, percent=None, log_line=None, cancellable=None):
        with drive_build_lock:
            j = drive_build_jobs.get(job_id)
            if not j:
                return
            if stage is not None:
                j['stage'] = stage
            if detail is not None:
                j['detail'] = detail
            if percent is not None:
                j['percent'] = max(0, min(100, int(percent)))
            if cancellable is not None:
                j['cancellable'] = bool(cancellable)
            if log_line:
                if not j['logs'] or j['logs'][-1] != log_line:
                    j['logs'].append(str(log_line))
                    if len(j['logs']) > 250:
                        j['logs'] = j['logs'][-250:]

    def _worker():
        core_weight = 78 if include_salvia_bios else 96
        try:
            def _on_core_progress(evt):
                if not isinstance(evt, dict):
                    return
                raw_pct = int(evt.get('percent', 0) or 0)
                scaled_pct = max(1, min(core_weight, int(round((raw_pct / 100.0) * core_weight))))
                _update_job(
                    stage=evt.get('stage'),
                    detail=evt.get('detail', ''),
                    percent=scaled_pct,
                    log_line=evt.get('log'),
                    cancellable=evt.get('cancellable', True),
                )

            res = x360.build_playable_drive(
                progress_cb=_on_core_progress,
                cancel_event=cancel_ev,
                **build_kwargs,
            )

            if cancel_ev.is_set():
                raise InterruptedError('Drive build cancelled by user.')

            if include_salvia_bios:
                bios_target = x360.LocalTarget(res['drive_root'])
                local_bios_override = cleaned_overrides.get('salvia_bios', '')
                if local_bios_override and os.path.exists(local_bios_override):
                    _update_job(
                        stage='Installing Salvia 360 BIOS pack...',
                        detail=os.path.basename(local_bios_override),
                        percent=85,
                        log_line=f'Importing local Salvia BIOS pack ({os.path.basename(local_bios_override)})...',
                        cancellable=True,
                    )
                    try:
                        bres = x360.install_salvia_bios_from_local(bios_target, local_bios_override, only_missing=True)
                        inst = bres.get('installed') or []
                        bst = bres.get('status') or {}
                        step_msg = (
                            f"Salvia BIOS Updater (local pack): installed {len(inst)} BIOS file(s) "
                            f"({bst.get('present_count', 0)}/{bst.get('total_count', 0)} ready)"
                        )
                        res['steps'].append(step_msg)
                        res['bios_status'] = bst
                        _update_job(stage='Salvia BIOS import complete', detail=step_msg, percent=95, log_line=step_msg)
                    except Exception as bexc:
                        warn_msg = f'Salvia local BIOS import skipped: {bexc}'
                        res.setdefault('warnings', []).append(warn_msg)
                        _update_job(log_line=f'Warning: {warn_msg}')
                else:
                    _update_job(
                        stage='Running Salvia 360 BIOS Updater...',
                        detail='Searching Internet Archive for missing emulator BIOS files',
                        percent=80,
                        log_line='Starting Salvia 360 BIOS Updater (Internet Archive)...',
                        cancellable=True,
                    )
                    try:
                        def _on_bios_progress(stage_txt, detail_txt='', frac=0.0, log_msg=None):
                            pct = 80 + int(round(max(0.0, min(1.0, float(frac or 0.0))) * 16))
                            _update_job(
                                stage='Salvia 360 BIOS Updater',
                                detail=stage_txt + (f' — {detail_txt}' if detail_txt else ''),
                                percent=pct,
                                log_line=log_msg,
                                cancellable=True,
                            )

                        run_salvia_bios_updater_job(
                            bios_target,
                            ia_sess,
                            custom_query=bios_query,
                            overwrite=False,
                            cancel_event=cancel_ev,
                            progress_cb=_on_bios_progress,
                        )
                        if cancel_ev.is_set():
                            raise InterruptedError('Drive build cancelled by user.')
                        with bios_updater_lock:
                            bst = dict(bios_updater_state.get('status') or {})
                            inst = list(bios_updater_state.get('installed') or [])
                            berr = str(bios_updater_state.get('error') or '')
                        if berr:
                            warn_msg = f'Salvia BIOS Updater warning: {berr}'
                            res.setdefault('warnings', []).append(warn_msg)
                            _update_job(log_line=f'Warning: {warn_msg}')
                        else:
                            step_msg = (
                                f"Salvia BIOS Updater (Internet Archive): installed {len(inst)} BIOS file(s) "
                                f"({bst.get('present_count', 0)}/{bst.get('total_count', 0)} ready)"
                            )
                            res['steps'].append(step_msg)
                            _update_job(stage='Salvia BIOS Updater complete', detail=step_msg, percent=96, log_line=step_msg)
                        res['bios_status'] = bst
                    except InterruptedError:
                        raise
                    except Exception as bexc:
                        warn_msg = f'Salvia BIOS Updater skipped: {bexc}'
                        res.setdefault('warnings', []).append(warn_msg)
                        _update_job(log_line=f'Warning: {warn_msg}')

            if cancel_ev.is_set():
                raise InterruptedError('Drive build cancelled by user.')

            if auto_map_paths:
                _update_job(
                    stage='Mapping 360Central paths...',
                    detail=res['drive_root'],
                    percent=98,
                    log_line=f"Auto-mapping 360Central download & library paths to {res['drive_root']}...",
                )
                map_all_paths_to_drive(res['drive_root'])
                res['steps'].append('Auto-mapped all 360Central download & library paths to this drive')

            with drive_build_lock:
                j = drive_build_jobs.get(job_id)
                if j:
                    j['status'] = 'completed'
                    j['stage'] = 'Playable drive ready!'
                    j['detail'] = res['drive_root']
                    j['percent'] = 100
                    j['cancellable'] = False
                    j['completed_at'] = datetime.now().isoformat()
                    j['_finished_mono'] = time.monotonic()
                    j['result'] = res
                    j['logs'].append(f"Build completed successfully: {res['drive_root']}")
        except InterruptedError as exc:
            logger.info("Drive build job %s cancelled: %s", job_id, exc)
            with drive_build_lock:
                j = drive_build_jobs.get(job_id)
                if j:
                    j['status'] = 'cancelled'
                    j['stage'] = 'Drive build cancelled'
                    j['detail'] = str(exc)
                    j['cancellable'] = False
                    j['completed_at'] = datetime.now().isoformat()
                    j['_finished_mono'] = time.monotonic()
                    j['error'] = str(exc)
                    j['logs'].append('Drive build cancelled.')
        except Exception as e:
            logger.exception("Drive build failed")
            with drive_build_lock:
                j = drive_build_jobs.get(job_id)
                if j:
                    j['status'] = 'error'
                    j['stage'] = 'Drive build failed'
                    j['detail'] = str(e)
                    j['cancellable'] = False
                    j['completed_at'] = datetime.now().isoformat()
                    j['_finished_mono'] = time.monotonic()
                    j['error'] = str(e)
                    j['logs'].append(f'ERROR: {e}')

    threading.Thread(target=_worker, name=f'DriveBuilder-{job_id}', daemon=True).start()
    with drive_build_lock:
        payload = _serialize_drive_build_job(drive_build_jobs[job_id])
    return jsonify(payload), 202


@app.route('/api/og/compat-status', methods=['GET'])
def api_og_compat_status():
    auth_err = require_session()
    if auth_err:
        return auth_err
    try:
        return jsonify(build_active_target().check_og_compat_status())
    except Exception as e:
        return jsonify({'error': str(e)}), 400


@app.route('/api/og/compat-install', methods=['POST'])
def api_og_compat_install():
    auth_err = require_session()
    if auth_err:
        return auth_err
    data = request.get_json(silent=True) or {}
    try:
        res = x360.install_xbox_og_compatibility(
            build_active_target(),
            compat_zip_path=clean_user_path(data.get('compat_zip', '')),
            fixer_zip_path=clean_user_path(data.get('fixer_zip', '')),
        )
        return jsonify(res)
    except Exception as e:
        return jsonify({'error': str(e)}), 400


@app.route('/api/drive/clean-system-updates', methods=['POST'])
def api_clean_system_updates():
    auth_err = require_session()
    if auth_err:
        return auth_err
    try:
        target = build_active_target()
        if not isinstance(target, x360.LocalTarget):
            return jsonify({'error': '$SystemUpdate cleanup runs on Local/USB/HDD targets.'}), 400
        removed = x360.clean_system_updates_local(target)
        return jsonify({'success': True, 'removed': removed, 'count': len(removed)})
    except Exception as e:
        return jsonify({'error': str(e)}), 400


# ============ 360Central Xbox 360 Dashboard (XDK Build & Deploy) ============

dash_build_jobs = {}
dash_build_lock = threading.Lock()


def _resolve_shared_consoles_json_path():
    for cand in (
        os.path.join(RESOURCE_DIR, 'shared', 'consoles.json'),
        os.path.join(BASE_DIR, 'shared', 'consoles.json'),
    ):
        if os.path.isfile(cand):
            return cand
    return ''


@app.route('/api/dashboard/toolchain', methods=['GET'])
def api_dashboard_toolchain():
    auth_err = require_session()
    if auth_err:
        return auth_err
    return jsonify(x360.detect_xdk_toolchain(BASE_DIR, pkg_cache_dir=PKG_CACHE_DIR))


@app.route('/api/salvia/bridge-status', methods=['GET'])
def api_salvia_bridge_status():
    auth_err = require_session()
    if auth_err:
        return auth_err
    drive_path = clean_user_path(request.args.get('drive_path', ''))
    try:
        disconnected_path = ''
        if drive_path:
            if os.path.isdir(drive_path):
                target_ref = drive_path
            else:
                target_ref = None
                disconnected_path = drive_path
        else:
            target_ref = build_active_target(create_if_missing=False)
            if target_ref is None:
                settings = get_target_settings()
                disconnected_path = settings.get('local_path', '').strip()

        status = x360.detect_salvia_bridge_status(
            target_ref,
            repo_root=BASE_DIR,
            pkg_cache_dir=PKG_CACHE_DIR,
        )
        if target_ref is None:
            status['mode'] = 'disconnected'
            status['drive_connected'] = False
            status['target_path'] = disconnected_path
            status['note'] = (
                f"Target drive '{disconnected_path}' is not connected. Plug in your USB/HDD drive or select a connected drive in Drive Builder."
                if disconnected_path
                else 'No USB/HDD drive connected. Plug in a drive or connect via FTP to inspect Salvia Direct-Boot status.'
            )
        else:
            status['drive_connected'] = True
        return jsonify(status)
    except Exception as e:
        return jsonify({'error': str(e)}), 400


# ============ Salvia 360 One-Button BIOS Updater (Keyword Search on IA + Local Pack Import) ============

bios_updater_lock = threading.Lock()
bios_updater_state = {
    'running': False,
    'stage': 'Idle',
    'installed': [],
    'already_present': [],
    'still_missing': [],
    'searched_items': [],
    'log': [],
    'error': '',
    'status': None,
}

DEFAULT_BIOS_IA_IDENTIFIERS = [
    'retroarch_bios',
    'system_20220722_1130',
    'retroarch_bios_pack',
    'retroarch-system',
    '2019-07-21-retro-arch-libretro-bios',
    'RetroarchSystemFiles',
]

DEFAULT_BIOS_IA_QUERIES = [
    'retroarch bios',
    'libretro bios',
    'retroarch system',
]


def _resolve_bios_target(drive_path='', create_if_missing=True):
    dp = clean_user_path(drive_path)
    if dp:
        if _is_unmounted_external_path(dp) or not os.path.isdir(dp):
            if not create_if_missing:
                return None
            raise FileNotFoundError(
                f"Target drive '{dp}' is not currently connected. Plug in your USB/HDD drive first."
            )
        return x360.LocalTarget(dp)
    return build_active_target(create_if_missing=create_if_missing)


def _download_single_bios_url(ia_sess, url, dest_local_path, max_bytes=32 * 1024 * 1024, cancel_event=None):
    with ia_sess.get(url, stream=True, timeout=(15, 45), allow_redirects=True) as resp:
        if resp.status_code != 200:
            return False
        cl = safe_int(resp.headers.get('Content-Length'), 0)
        if cl > max_bytes:
            return False
        written = 0
        with open(dest_local_path, 'wb') as f:
            for chunk in resp.iter_content(chunk_size=65536):
                if cancel_event and cancel_event.is_set():
                    raise InterruptedError('Cancelled by user.')
                if not chunk:
                    continue
                written += len(chunk)
                if written > max_bytes:
                    return False
                f.write(chunk)
        return written > 0


def _fetch_ia_item_files(ia_sess, ident):
    """Fetch an Internet Archive item's file list quickly with explicit timeouts."""
    try:
        meta_url = f'https://archive.org/metadata/{quote(ident)}'
        resp = ia_sess.get(meta_url, timeout=(15, 25))
        if resp.status_code == 200:
            data = resp.json()
            files = data.get('files') if isinstance(data, dict) else None
            if isinstance(files, list):
                return files
    except Exception:
        pass
    try:
        ia_item = ia_sess.get_item(ident, request_kwargs={'timeout': (15, 25)})
    except TypeError:
        ia_item = ia_sess.get_item(ident)
    return ia_item.files if isinstance(getattr(ia_item, 'files', None), list) else []


def run_salvia_bios_updater_job(
    target,
    ia_sess,
    custom_query='',
    overwrite=False,
    max_ia_items=10,
    cancel_event=None,
    progress_cb=None,
):
    """Inspect verified public Internet Archive BIOS collections (plus keyword search fallback),
    browse loose files and remote .zip packs, and install ONLY missing canonical Salvia 360 BIOS files
    into Apps/Salvia/system/.
    """
    lookup = x360._salvia_bios_lookup_map()
    before = x360.check_salvia_bios_status(target)
    already_present = [] if overwrite else [e['filename'] for e in before['entries'] if e['present']]
    missing_canon = {
        e['filename'].lower(): next(s for s in x360.SALVIA_BIOS_REGISTRY if s['filename'] == e['filename'])
        for e in before['entries']
        if overwrite or not e['present']
    }

    def _check_cancel():
        if cancel_event and cancel_event.is_set():
            raise InterruptedError('Cancelled by user.')

    def _emit_prog(stage_txt, detail_txt='', frac=0.0, log_msg=None):
        if progress_cb:
            try:
                progress_cb(stage_txt, detail_txt, frac, log_msg)
            except Exception:
                pass

    def _upd(**kwargs):
        with bios_updater_lock:
            for k, v in kwargs.items():
                bios_updater_state[k] = v

    def _log(msg):
        with bios_updater_lock:
            bios_updater_state['log'].append(msg)
            if len(bios_updater_state['log']) > 80:
                bios_updater_state['log'] = bios_updater_state['log'][-80:]
        _emit_prog(bios_updater_state.get('stage') or 'Salvia BIOS Updater', '', 0.0, log_msg=msg)

    _upd(
        running=True,
        stage='Checking installed BIOS files...',
        installed=[],
        already_present=list(already_present),
        still_missing=sorted([s['filename'] for s in missing_canon.values()]),
        searched_items=[],
        log=[],
        error='',
        status=before,
    )

    if not missing_canon:
        _log(f'All {before["total_count"]} canonical Salvia BIOS files are already installed!')
        _upd(running=False, stage='Up to date', status=before)
        _emit_prog('All Salvia BIOS files already present', '', 1.0)
        return

    bios_cache_dir = os.path.join(PKG_CACHE_DIR, 'salvia_bios')
    os.makedirs(bios_cache_dir, exist_ok=True)

    installed_list = []
    searched_ids = []
    temp_dir = tempfile.mkdtemp(prefix='c360_bios_upd_')
    total_missing_start = max(1, len(missing_canon))

    def _progress_frac():
        done = total_missing_start - len(missing_canon)
        return max(0.05, min(0.98, done / total_missing_start))

    try:
        # Step 0: Reuse any previously cached BIOS files instantly
        for canon_lo in list(missing_canon.keys()):
            _check_cancel()
            spec = missing_canon[canon_lo]
            cached_path = os.path.join(bios_cache_dir, spec['filename'])
            if os.path.isfile(cached_path) and os.path.getsize(cached_path) > 0:
                x360.install_salvia_bios_file(target, cached_path, spec)
                missing_canon.pop(canon_lo, None)
                installed_list.append(spec['filename'])
                _log(f'Installed {spec["filename"]} ({spec["console_name"]}) from local BIOS cache')
                _upd(installed=list(installed_list), still_missing=sorted([s['filename'] for s in missing_canon.values()]))

        def _process_ia_identifier(ident):
            if not missing_canon:
                return
            _check_cancel()
            searched_ids.append(ident)
            stage_msg = f'Inspecting {ident} ({len(missing_canon)} BIOS remaining)...'
            _upd(stage=stage_msg, searched_items=list(searched_ids))
            _emit_prog(stage_msg, f'{len(installed_list)}/{total_missing_start} installed', _progress_frac(), log_msg=stage_msg)
            try:
                raw_files = _fetch_ia_item_files(ia_sess, ident)
            except Exception as exc:
                _log(f'Could not inspect {ident}: {exc}')
                return

            zip_candidates = []
            # Pass 1: Loose BIOS files directly inside the Internet Archive item
            for fobj in raw_files:
                _check_cancel()
                if not missing_canon:
                    break
                fname = str(fobj.get('name') or '')
                if not fname or fobj.get('source') == 'metadata':
                    continue
                base_lo = os.path.basename(fname.replace('\\', '/')).lower()
                spec = lookup.get(base_lo)
                if spec and spec['filename'].lower() in missing_canon:
                    sz = safe_int(fobj.get('size'), 0)
                    if sz > 32 * 1024 * 1024:
                        continue
                    url = build_ia_download_url(ident, fname)
                    local_tmp = os.path.join(temp_dir, spec['filename'])
                    dl_stage = f'Downloading {spec["filename"]} from {ident}...'
                    _upd(stage=dl_stage)
                    _emit_prog(dl_stage, f'{len(installed_list)}/{total_missing_start} installed', _progress_frac())
                    try:
                        if _download_single_bios_url(ia_sess, url, local_tmp, cancel_event=cancel_event):
                            x360.install_salvia_bios_file(target, local_tmp, spec)
                            try:
                                shutil.copy2(local_tmp, os.path.join(bios_cache_dir, spec['filename']))
                            except OSError:
                                pass
                            missing_canon.pop(spec['filename'].lower(), None)
                            installed_list.append(spec['filename'])
                            _log(f'Installed {spec["filename"]} ({spec["console_name"]}) from {ident}')
                            _upd(installed=list(installed_list), still_missing=sorted([s['filename'] for s in missing_canon.values()]))
                    except InterruptedError:
                        raise
                    except Exception as exc:
                        _log(f'Failed downloading {spec["filename"]} from {ident}: {exc}')
                elif base_lo.endswith('.zip'):
                    sz = safe_int(fobj.get('size'), 0)
                    if 1024 <= sz <= 512 * 1024 * 1024:
                        zip_candidates.append(fname)

            if not missing_canon or not zip_candidates:
                return

            # Prioritize BIOS/system zips over unrelated archives
            def _zip_priority(zn):
                lo = zn.lower()
                if any(k in lo for k in ('bios', 'system', 'retroarch')):
                    return (0, len(zn))
                return (1, len(zn))

            zip_candidates.sort(key=_zip_priority)

            # Pass 2: Remotely browse .zip packs inside the IA item and pull ONLY missing BIOS files
            for zname in zip_candidates[:10]:
                _check_cancel()
                if not missing_canon:
                    break
                scan_stage = f'Scanning remote ZIP {os.path.basename(zname)} in {ident}...'
                _upd(stage=scan_stage)
                _emit_prog(scan_stage, f'{len(missing_canon)} BIOS remaining', _progress_frac())
                try:
                    zinfo = fetch_ia_archive_entries(ident, zname, ia_session=ia_sess)
                except Exception:
                    continue
                if not zinfo.get('supported'):
                    continue
                for entry in (zinfo.get('entries') or []):
                    _check_cancel()
                    if not missing_canon:
                        break
                    inner = str(entry.get('inner_path') or entry.get('name') or '')
                    if not inner or inner.endswith('/'):
                        continue
                    base_lo = os.path.basename(inner.replace('\\', '/')).lower()
                    spec = lookup.get(base_lo)
                    if not spec or spec['filename'].lower() not in missing_canon:
                        continue
                    url = build_ia_download_url(ident, f'{zname}/{inner}')
                    local_tmp = os.path.join(temp_dir, spec['filename'])
                    ext_stage = f'Extracting {spec["filename"]} from {os.path.basename(zname)}...'
                    _upd(stage=ext_stage)
                    _emit_prog(ext_stage, f'{len(installed_list)}/{total_missing_start} installed', _progress_frac())
                    try:
                        if _download_single_bios_url(ia_sess, url, local_tmp, cancel_event=cancel_event):
                            x360.install_salvia_bios_file(target, local_tmp, spec)
                            try:
                                shutil.copy2(local_tmp, os.path.join(bios_cache_dir, spec['filename']))
                            except OSError:
                                pass
                            missing_canon.pop(spec['filename'].lower(), None)
                            installed_list.append(spec['filename'])
                            _log(f'Installed {spec["filename"]} ({spec["console_name"]}) from {ident}/{os.path.basename(zname)}')
                            _upd(installed=list(installed_list), still_missing=sorted([s['filename'] for s in missing_canon.values()]))
                    except InterruptedError:
                        raise
                    except Exception as exc:
                        _log(f'Skipped {spec["filename"]} in {zname}: {exc}')

        seen_ids = set()
        cq = str(custom_query or '').strip()

        # Step 1: If user supplied a custom query, search that first
        if cq and missing_canon:
            stage_msg = f'Searching Internet Archive: "{cq}"...'
            _upd(stage=stage_msg)
            _emit_prog(stage_msg, '', 0.05, log_msg=stage_msg)
            try:
                res, code = run_ia_search(query=cq, console='all', search_type='all', page=1, limit=6, ia_session=ia_sess)
                if code == 200 and isinstance(res, dict):
                    for it in (res.get('items') or []):
                        if not missing_canon:
                            break
                        ident = str(it.get('identifier') or '').strip()
                        if not ident or ident in seen_ids:
                            continue
                        seen_ids.add(ident)
                        _process_ia_identifier(ident)
            except InterruptedError:
                raise
            except Exception as exc:
                _log(f'Custom search "{cq}" skipped: {exc}')

        # Step 2: Check curated, verified public RetroArch BIOS packs (covers 29/29 loose files cleanly)
        for curated_id in DEFAULT_BIOS_IA_IDENTIFIERS:
            if not missing_canon:
                break
            if curated_id in seen_ids:
                continue
            seen_ids.add(curated_id)
            _process_ia_identifier(curated_id)

        # Step 3: Fallback targeted BIOS-title keyword search only if anything is still missing
        if missing_canon:
            extra_items = []
            for q in DEFAULT_BIOS_IA_QUERIES:
                _check_cancel()
                if len(extra_items) >= max_ia_items:
                    break
                stage_msg = f'Searching Internet Archive: "{q}"...'
                _upd(stage=stage_msg)
                _emit_prog(stage_msg, f'{len(missing_canon)} BIOS remaining', _progress_frac(), log_msg=stage_msg)
                try:
                    res, code = run_ia_search(query=q, console='all', search_type='all', page=1, limit=8, ia_session=ia_sess)
                    if code == 200 and isinstance(res, dict):
                        for it in (res.get('items') or []):
                            ident = str(it.get('identifier') or '').strip()
                            sz = safe_int(it.get('size'), 0)
                            # Skip giant multi-100GB ROM megasets during BIOS fallback search
                            if not ident or ident in seen_ids or sz > 20 * 1024 * 1024 * 1024:
                                continue
                            seen_ids.add(ident)
                            extra_items.append(ident)
                            if len(extra_items) >= max_ia_items:
                                break
                except InterruptedError:
                    raise
                except Exception as exc:
                    _log(f'Search "{q}" skipped: {exc}')

            for ident in extra_items:
                if not missing_canon:
                    break
                _process_ia_identifier(ident)

        after = x360.check_salvia_bios_status(target)
        _upd(
            running=False,
            stage=f'Finished — installed {len(installed_list)} BIOS file(s) ({after["present_count"]}/{after["total_count"]} ready)',
            installed=sorted(installed_list),
            still_missing=sorted([s['filename'] for s in missing_canon.values()]),
            status=after,
        )
        _emit_prog(f'Installed {len(installed_list)} BIOS file(s) ({after["present_count"]}/{after["total_count"]} ready)', '', 1.0)
    except InterruptedError:
        _upd(running=False, stage='Cancelled', error='', status=x360.check_salvia_bios_status(target))
        raise
    except Exception as exc:
        logger.exception('Salvia BIOS Updater error')
        _upd(running=False, stage='Failed', error=str(exc), status=x360.check_salvia_bios_status(target))
    finally:
        shutil.rmtree(temp_dir, ignore_errors=True)


@app.route('/api/salvia/bios-status', methods=['GET'])
def api_salvia_bios_status():
    auth_err = require_session()
    if auth_err:
        return auth_err
    try:
        target = _resolve_bios_target(request.args.get('drive_path', ''), create_if_missing=False)
        if target is None:
            return jsonify({
                'ok': True,
                'drive_connected': False,
                'present_count': 0,
                'total_count': len(x360.SALVIA_BIOS_REGISTRY),
                'missing': [b['filename'] for b in x360.SALVIA_BIOS_REGISTRY],
                'note': 'No USB/HDD drive connected. Plug in your drive or select a target in Drive Builder.',
            })
        return jsonify({'ok': True, 'drive_connected': True, **x360.check_salvia_bios_status(target)})
    except Exception as exc:
        return jsonify({'ok': False, 'error': str(exc)}), 400


@app.route('/api/salvia/bios-updater', methods=['POST'])
def api_salvia_bios_updater():
    auth_err = require_session()
    if auth_err:
        return auth_err
    data = request.get_json(silent=True) or {}
    drive_path = data.get('drive_path', '')
    custom_query = str(data.get('query') or '').strip()
    overwrite = bool(data.get('overwrite', False))
    try:
        target = _resolve_bios_target(drive_path)
    except Exception as exc:
        return jsonify({'ok': False, 'error': str(exc)}), 400

    with bios_updater_lock:
        if bios_updater_state['running']:
            return jsonify({'ok': False, 'error': 'BIOS Updater is already running.'}), 409
        bios_updater_state['running'] = True
        bios_updater_state['stage'] = 'Starting BIOS Updater...'

    ia_sess = get_current_ia_session()
    threading.Thread(
        target=run_salvia_bios_updater_job,
        args=(target, ia_sess, custom_query, overwrite),
        name='SalviaBiosUpdater',
        daemon=True,
    ).start()
    return jsonify({'ok': True, 'started': True})


@app.route('/api/salvia/bios-updater/status', methods=['GET'])
def api_salvia_bios_updater_status():
    auth_err = require_session()
    if auth_err:
        return auth_err
    with bios_updater_lock:
        return jsonify({'ok': True, **dict(bios_updater_state)})


@app.route('/api/salvia/bios-import-local', methods=['POST'])
def api_salvia_bios_import_local():
    auth_err = require_session()
    if auth_err:
        return auth_err
    data = request.get_json(silent=True) or {}
    source_path = clean_user_path(data.get('source_path', ''))
    drive_path = data.get('drive_path', '')
    only_missing = bool(data.get('only_missing', True))
    if not source_path:
        return jsonify({'ok': False, 'error': 'Select a local BIOS .zip archive or folder first.'}), 400
    try:
        target = _resolve_bios_target(drive_path)
        res = x360.install_salvia_bios_from_local(target, source_path, only_missing=only_missing)
        return jsonify({'ok': True, **res})
    except Exception as exc:
        return jsonify({'ok': False, 'error': str(exc)}), 400


@app.route('/api/dashboard/build', methods=['POST'])
def api_dashboard_build():
    auth_err = require_session()
    if auth_err:
        return auth_err

    data = request.get_json(silent=True) or {}
    configuration = str(data.get('configuration') or 'Release').strip()
    if configuration not in ('Release', 'Debug'):
        configuration = 'Release'
    xedk_override = clean_user_path(data.get('xedk_dir', ''))

    tc = x360.detect_xdk_toolchain(BASE_DIR, pkg_cache_dir=PKG_CACHE_DIR)
    if not tc['can_build_locally'] and tc['platform'] != 'Windows':
        return jsonify({
            'error': 'Local compilation requires either xenosworks/xsdk (Linux/WSL) or Visual Studio 2010 + Xbox 360 SDK (Windows).',
            'toolchain': tc,
        }), 400
    if not tc['has_source']:
        return jsonify({
            'error': 'xbox360-dash/ source project was not found next to the app. Clone the 360Central repo to compile locally, or deploy a prebuilt package.',
            'toolchain': tc,
        }), 400
    if not tc['can_build_locally'] and not xedk_override:
        return jsonify({
            'error': tc['note'],
            'toolchain': tc,
        }), 400

    with dash_build_lock:
        active = next((j for j in dash_build_jobs.values() if j['status'] == 'running'), None)
        if active:
            return jsonify({'job_id': active['id'], 'status': 'running', 'reused': True})

        job_id = uuid.uuid4().hex[:12]
        job = {
            'id': job_id,
            'status': 'running',
            'configuration': configuration,
            'started_at': datetime.now().isoformat(),
            'completed_at': None,
            'exit_code': None,
            'package_path': '',
            'error': '',
            'logs': [f'Starting 360Central.xex build ({configuration})...'],
        }
        if len(dash_build_jobs) >= 20:
            oldest = list(dash_build_jobs.keys())[0]
            dash_build_jobs.pop(oldest, None)
        dash_build_jobs[job_id] = job

    def _run_build():
        def _on_line(line):
            with dash_build_lock:
                job['logs'].append(line)
                if len(job['logs']) > 400:
                    job['logs'] = job['logs'][-400:]

        try:
            res = x360.compile_dashboard_package(
                repo_root=BASE_DIR,
                cache_root=PKG_CACHE_DIR,
                configuration=configuration,
                xedk_dir=xedk_override,
                consoles_json_path=_resolve_shared_consoles_json_path(),
                log_cb=_on_line,
            )
            with dash_build_lock:
                job['exit_code'] = 0
                job['completed_at'] = datetime.now().isoformat()
                job['status'] = 'completed'
                job['package_path'] = res.get('package_path', '')
                job['logs'].append(
                    f"Build & packaging succeeded ({res.get('xex_size', 0):,} bytes -> {res.get('package_path', '')})."
                )
        except Exception as exc:
            logger.exception('XDK dashboard build failed')
            with dash_build_lock:
                job['exit_code'] = 1
                job['completed_at'] = datetime.now().isoformat()
                job['status'] = 'error'
                job['error'] = str(exc)
                job['logs'].append(f'ERROR: {exc}')

    threading.Thread(target=_run_build, daemon=True).start()
    return jsonify({'job_id': job_id, 'status': 'started'})


@app.route('/api/dashboard/build/<job_id>', methods=['GET'])
def api_dashboard_build_status(job_id):
    auth_err = require_session()
    if auth_err:
        return auth_err
    with dash_build_lock:
        job = dash_build_jobs.get(job_id)
        if not job:
            return jsonify({'error': 'Dashboard build job not found'}), 404
        return jsonify({
            'id': job['id'],
            'status': job['status'],
            'configuration': job['configuration'],
            'started_at': job['started_at'],
            'completed_at': job['completed_at'],
            'exit_code': job['exit_code'],
            'package_path': job['package_path'],
            'error': job['error'],
            'logs': list(job['logs']),
        })


@app.route('/api/dashboard/deploy', methods=['POST'])
def api_dashboard_deploy():
    auth_err = require_session()
    if auth_err:
        return auth_err

    data = request.get_json(silent=True) or {}
    pkg_path = clean_user_path(data.get('package_path', ''))
    if not pkg_path:
        tc = x360.detect_xdk_toolchain(BASE_DIR, pkg_cache_dir=PKG_CACHE_DIR)
        pkg_path = tc.get('local_package_path', '')
    if not pkg_path:
        try:
            dl_pkg, _ = x360.download_latest_dashboard_package(PKG_CACHE_DIR)
            pkg_path = dl_pkg or ''
        except Exception as dl_err:
            return jsonify({
                'error': f'Could not auto-download 360Central-Xbox360.zip ({dl_err}). Check internet access or pick a local .zip / .xex file.'
            }), 400
    if not pkg_path:
        return jsonify({
            'error': 'No 360Central-Xbox360.zip available. Check internet access or select a local .zip / .xex file.'
        }), 400

    drive_root = clean_user_path(data.get('drive_root', ''))
    set_default_boot = bool(data.get('set_default_boot', False))
    backup_launch_ini = bool(data.get('backup_launch_ini', True))

    try:
        if drive_root:
            if not os.path.isdir(drive_root):
                return jsonify({'error': f'Target drive/folder does not exist: {drive_root}'}), 400
            target = x360.LocalTarget(drive_root, prefer_disk_txbm=True)
        else:
            target = build_active_target()

        res = x360.deploy_dashboard_package(
            package_or_xex_path=pkg_path,
            target=target,
            consoles_json_path=_resolve_shared_consoles_json_path(),
            set_default_boot=set_default_boot,
            backup_launch_ini=backup_launch_ini,
        )
        return jsonify(res)
    except Exception as e:
        logger.exception('Dashboard deploy failed')
        return jsonify({'error': str(e)}), 400


def _resolve_migration_target(drive_root=''):
    cleaned = clean_user_path(drive_root)
    if cleaned:
        if not os.path.isdir(cleaned):
            raise FileNotFoundError(f'Target drive/folder does not exist: {cleaned}')
        return x360.LocalTarget(cleaned, prefer_disk_txbm=True)
    return build_active_target()


@app.route('/api/dashboard/migration-inspect', methods=['GET'])
def api_dashboard_migration_inspect():
    auth_err = require_session()
    if auth_err:
        return auth_err
    drive_root = request.args.get('drive_root', '')
    try:
        target = _resolve_migration_target(drive_root)
        return jsonify(x360.inspect_aurora_migration(
            target,
            repo_root=BASE_DIR,
            pkg_cache_dir=PKG_CACHE_DIR,
            assets_cache_dir=ASSETS_CACHE_DIR,
        ))
    except Exception as e:
        return jsonify({'error': str(e)}), 400


@app.route('/api/dashboard/replace-aurora', methods=['POST'])
def api_dashboard_replace_aurora():
    auth_err = require_session()
    if auth_err:
        return auth_err
    data = request.get_json(silent=True) or {}
    try:
        target = _resolve_migration_target(data.get('drive_root', ''))
        res = x360.replace_aurora_with_360central(
            target=target,
            package_or_xex_path=clean_user_path(data.get('package_path', '')),
            consoles_json_path=_resolve_shared_consoles_json_path(),
            assets_cache_dir=ASSETS_CACHE_DIR,
            sync_covers=bool(data.get('sync_covers', False)),
            preserve_aurora=True,
            repo_root=BASE_DIR,
            pkg_cache_dir=PKG_CACHE_DIR,
        )
        return jsonify(res)
    except Exception as e:
        logger.exception('Replace Aurora migration failed')
        return jsonify({'error': str(e)}), 400


@app.route('/api/dashboard/restore-aurora', methods=['POST'])
def api_dashboard_restore_aurora():
    auth_err = require_session()
    if auth_err:
        return auth_err
    data = request.get_json(silent=True) or {}
    try:
        target = _resolve_migration_target(data.get('drive_root', ''))
        return jsonify(x360.restore_aurora_dashboard(target))
    except Exception as e:
        logger.exception('Restore Aurora failed')
        return jsonify({'error': str(e)}), 400


@app.route('/api/dashboard/sync-covers', methods=['POST'])
def api_dashboard_sync_covers():
    auth_err = require_session()
    if auth_err:
        return auth_err
    data = request.get_json(silent=True) or {}
    try:
        target = _resolve_migration_target(data.get('drive_root', ''))
        return jsonify(x360.sync_covers_to_target(target, ASSETS_CACHE_DIR))
    except Exception as e:
        logger.exception('Cover sync failed')
        return jsonify({'error': str(e)}), 400


# ============ Phase 5: Windows & macOS PC Companion LAN Bridge ============

def _companion_status_summary():
    ai_cfg = get_ai_settings()
    return {
        'ai_enabled': bool(ai_cfg.get('enabled') and ai_cfg.get('model')),
        'ai_model': str(ai_cfg.get('model') or ''),
    }


COMPANION_MGR = comp_mod.CompanionManager(
    state_file=os.path.join(DATA_DIR, 'companion.json'),
    app_version='0.0.20-beta',
    status_provider=_companion_status_summary,
)

STREAM_RX = stream_mod.StreamReceiverManager()
_OBS_STREAM_LOCK = threading.Lock()
_BOOT_STREAM_SETTINGS = get_stream_settings()
_OBS_STREAM_ENABLED = bool(_BOOT_STREAM_SETTINGS.get('obs_enabled', False))
STREAM_RX.set_settings(pc_upscale_720p=bool(_BOOT_STREAM_SETTINGS.get('pc_upscale_720p', True)))


def _get_obs_urls():
    """Return permanent, restart-proof OBS Browser Source & Media Source URLs."""
    req_base = ''
    try:
        req_base = (request.host_url or '').rstrip('/')
    except RuntimeError:
        req_base = ''
    if not req_base:
        req_base = 'http://127.0.0.1:5000'
    comp_port = int(getattr(COMPANION_MGR, 'http_port', comp_mod.DEFAULT_HTTP_PORT) or comp_mod.DEFAULT_HTTP_PORT)
    lan_ip = comp_mod.detect_lan_ipv4()
    if COMPANION_MGR.is_enabled() and COMPANION_MGR.is_http_running():
        local_base = f'http://127.0.0.1:{comp_port}'
        lan_base = f'http://{lan_ip}:{comp_port}'
    else:
        local_base = req_base
        lan_base = req_base
    return {
        'browser_source': f'{local_base}/obs/stream',
        'video_mjpg': f'{local_base}/obs/video.mjpg',
        'audio_wav': f'{local_base}/obs/audio.wav',
        'lan_browser_source': f'{lan_base}/obs/stream',
        'lan_video_mjpg': f'{lan_base}/obs/video.mjpg',
        'lan_audio_wav': f'{lan_base}/obs/audio.wav',
    }


def _obs_access_allowed():
    with _OBS_STREAM_LOCK:
        if _OBS_STREAM_ENABLED:
            return True
    # Also allow local loopback OBS previews if receiver is already running
    remote = str(request.remote_addr or '')
    return remote in ('127.0.0.1', '::1', 'localhost') and STREAM_RX.is_running()


def _extract_bearer_token():
    auth_hdr = str(request.headers.get('Authorization') or '').strip()
    if auth_hdr.lower().startswith('bearer '):
        return auth_hdr[7:].strip()
    return str(request.headers.get('X-360Central-Token') or '').strip()


def _require_companion_auth():
    tok = _extract_bearer_token()
    console_rec = COMPANION_MGR.validate_token(tok)
    if not console_rec:
        return None, (jsonify({'error': 'Companion authentication required. Pair with 6-digit PIN first.'}), 401)
    return console_rec, None


def _auto_configure_ftp_for_paired_console(console_rec):
    """When an Xbox 360 pairs with its FTP coordinates, configure FTPTarget so completed
    ISO->GOD / Xbox OG / Salvia downloads push straight to the console over LAN.
    """
    ip = str(console_rec.get('console_ip') or '').strip()
    if not ip:
        return False
    update_target_settings({
        'target_type': 'ftp',
        'ftp': {
            'host': ip,
            'port': safe_int(console_rec.get('ftp_port'), 21),
            'username': str(console_rec.get('ftp_user') or 'xboxftp'),
            'password': str(console_rec.get('ftp_pass') or 'xboxftp'),
            'device': str(console_rec.get('ftp_device') or 'Hdd1').strip('/') or 'Hdd1',
        },
    })
    return True


def _run_companion_ai_job(prompt, history=None, auth_config=None):
    ai_cfg = get_ai_settings()
    if not ai_cfg.get('enabled') or not ai_cfg.get('model'):
        raise ValueError('AI Assistant is disabled or no model is selected on the paired PC/Mac.')

    run_id = uuid.uuid4().hex[:12]
    run_obj = {
        'id': run_id,
        'status': 'running',
        'stage': 'Connecting to AI model...',
        'prompt': prompt,
        'reply': '',
        'reasoning': '',
        'steps': [],
        'download_task_ids': [],
        'sorted_count': 0,
        'library_changed': False,
        'error': '',
        'started_at': datetime.now().isoformat(),
        '_seq': 0,
    }
    ev = threading.Event()
    with ai_runs_lock:
        _prune_job_store(ai_runs, ai_cancel_events)
        ai_runs[run_id] = run_obj
        ai_cancel_events[run_id] = ev
        ai_runs_cond.notify_all()

    def _worker():
        def _on_event(kind, message, detail=None):
            with ai_runs_lock:
                run_obj['stage'] = message
                if kind == 'tool_done' and isinstance(detail, dict):
                    run_obj['steps'].append(detail)
                elif kind == 'stream' and isinstance(detail, dict):
                    if 'content' in detail:
                        run_obj['reply'] = detail['content']
                    if 'reasoning' in detail:
                        run_obj['reasoning'] = detail['reasoning']
                run_obj['_seq'] += 1
                ai_runs_cond.notify_all()

        try:
            handlers = _build_ai_tool_handlers(auth_config)
            with ai_plans_lock:
                plans_ref = dict(ai_plans)
            result = ai_mod.run_ai_agent(
                user_prompt=prompt,
                ai_settings=ai_cfg,
                tool_handlers=handlers,
                history_messages=history or [],
                shared_plans=plans_ref,
                on_event=_on_event,
                cancel_event=ev,
            )
            with ai_runs_lock:
                run_obj['status'] = 'completed'
                run_obj['stage'] = 'Completed'
                run_obj['reply'] = result['reply']
                run_obj['reasoning'] = result.get('reasoning', run_obj.get('reasoning', ''))
                run_obj['steps'] = result['steps']
                run_obj['download_task_ids'] = result['download_task_ids']
                run_obj['sorted_count'] = result['sorted_count']
                run_obj['library_changed'] = result['library_changed']
                run_obj['_seq'] += 1
                ai_runs_cond.notify_all()
        except InterruptedError:
            with ai_runs_lock:
                run_obj['status'] = 'cancelled'
                run_obj['stage'] = 'Cancelled'
                run_obj['_seq'] += 1
                ai_runs_cond.notify_all()
        except Exception as exc:
            logger.exception('Companion AI run failed')
            with ai_runs_lock:
                run_obj['status'] = 'error'
                run_obj['stage'] = 'Error'
                run_obj['error'] = str(exc)
                run_obj['_seq'] += 1
                ai_runs_cond.notify_all()

    threading.Thread(target=_worker, daemon=True).start()
    return run_id


# ---- Desktop Local UI Companion Server Controls (Session Auth) ----

@app.route('/api/companion/discover', methods=['GET'])
def api_companion_discover():
    """Unauthenticated safe LAN discovery info endpoint (TCP fallback when routers block UDP 36000)."""
    if not COMPANION_MGR.is_enabled():
        return jsonify({'error': 'Companion Server is disabled on PC'}), 403
    return jsonify(COMPANION_MGR.build_discovery_payload())


@app.route('/api/companion/server/config', methods=['GET'])
def api_companion_server_config():
    auth_err = require_session()
    if auth_err:
        return auth_err
    cfg = COMPANION_MGR.get_server_config()
    ai_cfg = get_ai_settings()
    cfg['ai_enabled'] = bool(ai_cfg.get('enabled') and ai_cfg.get('model'))
    cfg['ai_model'] = str(ai_cfg.get('model') or '')
    return jsonify(cfg)


@app.route('/api/companion/server/toggle', methods=['POST'])
def api_companion_server_toggle():
    auth_err = require_session()
    if auth_err:
        return auth_err
    data = request.get_json(silent=True) or {}
    action = str(data.get('action') or 'toggle').strip().lower()

    if action == 'regenerate_pin':
        pin = COMPANION_MGR.regenerate_pin()
        cfg = COMPANION_MGR.get_server_config()
        cfg['pin'] = pin
        return jsonify(cfg)

    if action == 'unpair':
        token_id = str(data.get('token_id') or '').strip()
        COMPANION_MGR.unpair_console(token_id)
        return jsonify(COMPANION_MGR.get_server_config())

    enabled = bool(data.get('enabled', not COMPANION_MGR.is_enabled()))
    http_port = data.get('http_port')
    udp_port = data.get('udp_port')
    cfg = COMPANION_MGR.set_enabled(
        enabled=enabled,
        flask_app=app,
        http_port=http_port,
        udp_port=udp_port,
    )
    return jsonify(cfg)


# ---- Xbox 360 LAN Companion REST Endpoints (PIN / Bearer Token Auth) ----

@app.route('/api/companion/pair', methods=['POST'])
def api_companion_pair():
    data = request.get_json(silent=True) or {}
    pin = str(data.get('pin') or '').strip()
    console_ip = str(data.get('console_ip') or request.remote_addr or '').strip()
    paired, err = COMPANION_MGR.pair_console(
        pin=pin,
        console_name=data.get('console_name', 'Xbox 360'),
        console_ip=console_ip,
        ftp_port=safe_int(data.get('ftp_port'), 21),
        ftp_user=data.get('ftp_user', 'xboxftp'),
        ftp_pass=data.get('ftp_pass', 'xboxftp'),
        ftp_device=data.get('ftp_device', 'Hdd1'),
    )
    if err or not paired:
        return jsonify({'ok': False, 'error': err or 'Pairing failed'}), 401

    ftp_configured = False
    if data.get('auto_configure_ftp', True):
        try:
            ftp_configured = _auto_configure_ftp_for_paired_console(paired['console'])
        except Exception as ftp_err:
            logger.warning(f'Auto-FTP config skipped during companion pair: {ftp_err}')

    ai_cfg = get_ai_settings()
    return jsonify({
        'ok': True,
        'token': paired['token'],
        'host_name': socket.gethostname() or '360Central-PC',
        'os': comp_mod.friendly_os_name(),
        'version': COMPANION_MGR.app_version,
        'ai_enabled': bool(ai_cfg.get('enabled') and ai_cfg.get('model')),
        'ai_model': str(ai_cfg.get('model') or ''),
        'ftp_auto_configured': ftp_configured,
    })


@app.route('/api/companion/status', methods=['GET'])
def api_companion_status():
    console_rec, err_resp = _require_companion_auth()
    if err_resp:
        return err_resp

    ai_cfg = get_ai_settings()
    qsnap = get_queue_snapshot()
    tset = get_target_settings()
    ftp_connected = bool(
        tset.get('target_type') == 'ftp'
        and (tset.get('ftp') or {}).get('host')
    )
    return jsonify({
        'ok': True,
        'host_name': socket.gethostname() or '360Central-PC',
        'os': comp_mod.friendly_os_name(),
        'version': COMPANION_MGR.app_version,
        'ai_enabled': bool(ai_cfg.get('enabled') and ai_cfg.get('model')),
        'ai_model': str(ai_cfg.get('model') or ''),
        'active_queue_count': qsnap['counts']['active'],
        'queued_count': qsnap['counts']['queued'],
        'queue_paused': qsnap['paused'],
        'xbox_ftp_connected': ftp_connected,
        'target_mode': tset.get('target_type', 'local'),
        'target_device': (tset.get('ftp') or {}).get('device', 'Hdd1'),
        'console_name': console_rec.get('console_name', 'Xbox 360'),
        'stream_audio_port': STREAM_RX.get_status()['audio_port'],
        'stream_video_port': STREAM_RX.get_status()['video_port'],
        'stream_rx_running': STREAM_RX.is_running(),
    })


@app.route('/api/companion/discover/search', methods=['POST'])
def api_companion_discover_search():
    _, err_resp = _require_companion_auth()
    if err_resp:
        return err_resp

    data = request.get_json(silent=True) or {}
    mode = str(data.get('mode') or 'search').strip().lower()
    console = str(data.get('console') or 'all').strip()
    query = str(data.get('query') or '').strip()
    limit = min(100, max(5, safe_int(data.get('limit'), 25)))

    try:
        if mode == 'archive':
            identifier = str(data.get('identifier') or '').strip()
            archive = str(data.get('archive') or '').strip()
            if not identifier or not archive:
                return jsonify({'error': 'identifier and archive are required.'}), 400
            raw = fetch_ia_archive_entries(identifier, archive)
            if not raw.get('supported'):
                return jsonify({'supported': False, 'error': raw.get('error', 'Archive unavailable'), 'files': []}), 200
            filtered = filter_ia_archive_entries(raw['entries'], console=console, filter_q=query, game_only=True, limit=limit)
            return jsonify({'mode': 'archive', 'identifier': identifier, 'archive': archive, 'supported': True, **filtered})

        if mode == 'files':
            identifier = str(data.get('identifier') or '').strip()
            if not identifier:
                return jsonify({'error': 'identifier is required.'}), 400
            ia_sess = get_current_ia_session()
            item = ia_sess.get_item(identifier)
            raw_files = item.files if isinstance(getattr(item, 'files', None), list) else []
            out_files = []
            q_lo = query.lower()
            for f in raw_files:
                name = str(f.get('name') or '')
                if not name:
                    continue
                if f.get('source') == 'metadata' or any(name.lower().endswith(s) for s in METADATA_SUFFIXES):
                    continue
                ext, matched_consoles = match_file_extension(name, console=console)
                if not matched_consoles:
                    continue
                if q_lo and q_lo not in name.lower():
                    continue
                sz = safe_int(f.get('size'), 0)
                out_files.append({
                    'name': name,
                    'size': sz,
                    'console': matched_consoles[0],
                    'is_archive_pack': name.lower().endswith('.zip') and sz >= 5 * 1024 * 1024,
                })
                if len(out_files) >= limit:
                    break
            return jsonify({'mode': 'files', 'identifier': identifier, 'files': out_files})

        # Default: Internet Archive search
        result, status = run_ia_search(
            query=query,
            console=console,
            search_type=str(data.get('search_type') or 'all'),
            page=safe_int(data.get('page'), 1),
            limit=limit,
        )
        return jsonify({'mode': 'search', **result}), status
    except Exception as exc:
        logger.exception('Companion discover error')
        return jsonify({'error': str(exc)}), 500


@app.route('/api/companion/queue/add', methods=['POST'])
def api_companion_queue_add():
    console_rec, err_resp = _require_companion_auth()
    if err_resp:
        return err_resp

    data = request.get_json(silent=True) or {}
    items = data.get('items') if isinstance(data.get('items'), list) else []
    if not items and data.get('identifier') and data.get('filename'):
        items = [{
            'identifier': data['identifier'],
            'filename': data['filename'],
            'console': data.get('console', 'auto'),
            'item_title': data.get('item_title', ''),
        }]
    if not items:
        return jsonify({'error': 'No download items provided.'}), 400

    # Ensure paired console FTP is targeted if requested
    if data.get('target_paired_console', True) and console_rec.get('console_ip'):
        try:
            _auto_configure_ftp_for_paired_console(console_rec)
        except Exception:
            pass

    downloads = []
    for it in items:
        if not isinstance(it, dict):
            continue
        ident = str(it.get('identifier') or '').strip()
        fname = str(it.get('filename') or '').strip()
        if not ident or not fname:
            continue
        downloads.append({
            'identifier': ident,
            'filename': fname,
            'console': str(it.get('console') or 'auto').strip(),
            'item_title': str(it.get('item_title') or it.get('title') or '').strip(),
        })
    if not downloads:
        return jsonify({'error': 'No valid download items provided.'}), 400

    batch_id = _start_download_task(downloads, auth_config=None)
    return jsonify({
        'ok': True,
        'batch_id': batch_id,
        'queued_count': len(downloads),
        **get_queue_snapshot(),
    })


@app.route('/api/companion/queue', methods=['GET'])
def api_companion_queue():
    _, err_resp = _require_companion_auth()
    if err_resp:
        return err_resp
    return jsonify({'ok': True, **get_queue_snapshot()})


@app.route('/api/companion/queue/pause', methods=['POST'])
def api_companion_queue_pause():
    global queue_paused
    _, err_resp = _require_companion_auth()
    if err_resp:
        return err_resp
    with queue_lock:
        queue_paused = True
        for it in DOWNLOAD_QUEUE:
            if it['status'] == 'downloading':
                it['_pause_requested'] = True
    return jsonify({'ok': True, 'paused': True, **get_queue_snapshot()})


@app.route('/api/companion/queue/resume', methods=['POST'])
def api_companion_queue_resume():
    global queue_paused
    _, err_resp = _require_companion_auth()
    if err_resp:
        return err_resp
    with queue_lock:
        queue_paused = False
        for it in DOWNLOAD_QUEUE:
            if it['status'] == 'paused':
                it['status'] = 'queued'
                it['stage'] = 'Queued'
                it['_pause_requested'] = False
            elif it['status'] == 'downloading':
                it['_pause_requested'] = False
        _ensure_queue_worker_started_unlocked()
        queue_wake_event.set()
    return jsonify({'ok': True, 'paused': False, **get_queue_snapshot()})


@app.route('/api/companion/ai/run', methods=['POST'])
def api_companion_ai_run():
    _, err_resp = _require_companion_auth()
    if err_resp:
        return err_resp
    data = request.get_json(silent=True) or {}
    prompt = str(data.get('prompt') or '').strip()
    history = data.get('history') if isinstance(data.get('history'), list) else []
    if not prompt:
        return jsonify({'error': 'Prompt is required.'}), 400
    try:
        run_id = _run_companion_ai_job(prompt, history=history)
        return jsonify({'ok': True, 'run_id': run_id, 'status': 'started'})
    except Exception as exc:
        return jsonify({'ok': False, 'error': str(exc)}), 400


@app.route('/api/companion/ai/status/<run_id>', methods=['GET'])
def api_companion_ai_status(run_id):
    _, err_resp = _require_companion_auth()
    if err_resp:
        return err_resp
    with ai_runs_lock:
        run_obj = ai_runs.get(run_id)
        if not run_obj:
            return jsonify({'error': 'AI run not found'}), 404
        ser = _serialize_ai_run_unlocked(run_obj)
        ser['download_batches'] = len(run_obj.get('download_task_ids') or [])
        return jsonify({'ok': True, **ser})


@app.route('/api/companion/sync-wishlist', methods=['POST'])
def api_companion_sync_wishlist():
    """Sync offline pending_pc_queue.json items from Xbox 360 (either pushed in JSON body
    or pulled over FTP from Apps/360Central/pending_pc_queue.json) and optionally auto-enqueue.
    Accessible by paired Xbox 360 Bearer token OR local Desktop UI session.
    """
    tok = _extract_bearer_token()
    console_rec = COMPANION_MGR.validate_token(tok) if tok else None
    if not console_rec:
        auth_err = require_session()
        if auth_err:
            return auth_err

    data = request.get_json(silent=True) or {}
    items = data.get('items') if isinstance(data.get('items'), list) else []
    auto_start = bool(data.get('auto_start', True))
    pulled_from_target = False

    if not items and data.get('pull_from_target', True):
        try:
            target = build_active_target()
            dash_rel = target.config.get('dashboard_path', 'Apps/360Central').strip('/') or 'Apps/360Central'
            wl_rel = f'{dash_rel}/pending_pc_queue.json'
            raw_text = None
            if isinstance(target, x360.LocalTarget):
                p = target.resolve(wl_rel)
                if os.path.isfile(p):
                    with open(p, 'r', encoding='utf-8', errors='replace') as wf:
                        raw_text = wf.read()
            else:
                raw_text = target.read_text_file(wl_rel)
            if raw_text:
                parsed = json.loads(raw_text)
                if isinstance(parsed, dict) and isinstance(parsed.get('items'), list):
                    items = parsed['items']
                    pulled_from_target = True
        except Exception as exc:
            logger.warning(f'Wishlist pull from target skipped: {exc}')

    normalized = []
    for it in items:
        if not isinstance(it, dict):
            continue
        ident = str(it.get('identifier') or '').strip()
        fname = str(it.get('filename') or '').strip()
        if not ident or not fname:
            continue
        normalized.append({
            'identifier': ident,
            'filename': fname,
            'console': str(it.get('console') or 'auto').strip(),
            'item_title': str(it.get('title') or it.get('item_title') or '').strip(),
        })

    batch_id = ''
    if auto_start and normalized:
        batch_id = _start_download_task(normalized, auth_config=None)

    return jsonify({
        'ok': True,
        'synced_count': len(normalized),
        'pulled_from_target': pulled_from_target,
        'auto_started': bool(batch_id),
        'batch_id': batch_id,
        'items': normalized,
    })


# ============ Xbox 360 Full Experience Add-ons (Title Updates, Compat Packs & DLCs) ============

def _clean_xbox360_game_query(raw_title):
    t = str(raw_title or '').strip()
    t = re.sub(r'\.[a-zA-Z0-9]{2,4}$', '', t)
    t = re.sub(r'\[[^\]]*\]', ' ', t)
    t = re.sub(r'\((usa|eur|europe|japan|world|en|fr|de|es|it|disc\s*\d+|rev\s*\d+|region\s*free|rf|pal|ntsc)[^)]*\)', ' ', t, flags=re.IGNORECASE)
    t = re.sub(r'\b(disc\s*\d+|xbox\s*360|x360|god|xex|iso|redump)\b', ' ', t, flags=re.IGNORECASE)
    t = re.sub(r'[_\-]+', ' ', t)
    return re.sub(r'\s+', ' ', t).strip()


def fetch_xboxunity_title_updates(title_id, media_id='', timeout=12):
    """Query XboxUnity TitleUpdateInfo API for verified Xbox 360 Title Updates."""
    tid = re.sub(r'[^0-9A-Fa-f]', '', str(title_id or '')).upper()
    if len(tid) != 8:
        return []
    mid = re.sub(r'[^0-9A-Fa-f]', '', str(media_id or '')).upper()
    url = f'http://xboxunity.net/Resources/Lib/TitleUpdateInfo.php?titleid={tid}'
    try:
        resp = requests.get(url, headers={'User-Agent': '360Central/1.0'}, timeout=timeout)
        if resp.status_code != 200:
            return []
        data = resp.json()
    except Exception:
        return []

    raw_list = data.get('Updates') if isinstance(data, dict) else (data if isinstance(data, list) else [])
    if not isinstance(raw_list, list):
        return []

    out = []
    for rec in raw_list:
        if not isinstance(rec, dict):
            continue
        tuid = str(rec.get('TitleUpdateID') or rec.get('Id') or '').strip()
        if not tuid:
            continue
        r_mid = str(rec.get('MediaID') or '').strip().upper()
        ver = str(rec.get('Version') or '').strip()
        fname = str(rec.get('FileName') or f'tu{tuid}_00000000').strip()
        dname = str(rec.get('DisplayName') or f'Title Update {ver or tuid}').strip()
        size_b = safe_int(rec.get('Size') or rec.get('FileSize'), 0)
        out.append({
            'source': 'xboxunity',
            'title_id': tid,
            'media_id': r_mid,
            'media_id_match': bool(mid and r_mid and mid == r_mid),
            'tuid': tuid,
            'version': ver,
            'filename': fname,
            'display_name': dname,
            'size': size_b,
            'download_url': f'http://xboxunity.net/Resources/Lib/TitleUpdate.php?tuid={tuid}',
        })
    out.sort(key=lambda u: (not u['media_id_match'], -safe_int(u.get('version'), 0), -safe_int(u.get('tuid'), 0)))
    return out


def install_xboxunity_title_update(title_id, tuid, filename='', download_url='', target=None):
    """Download a verified XboxUnity Title Update and install to Content/0000000000000000/<TID>/000B0000/."""
    tid = re.sub(r'[^0-9A-Fa-f]', '', str(title_id or '')).upper()
    tuid_clean = re.sub(r'[^0-9]', '', str(tuid or ''))
    if len(tid) != 8 or not tuid_clean:
        raise ValueError('Valid 8-hex title_id and numeric tuid are required.')

    url = download_url or f'http://xboxunity.net/Resources/Lib/TitleUpdate.php?tuid={tuid_clean}'
    safe_name = x360.sanitize_folder_name(filename or f'tu{tuid_clean}_00000000')
    target = target or build_active_target()

    tmp_dir = _create_staging_dir()
    try:
        local_tmp = os.path.join(tmp_dir, safe_name)
        total = 0
        with requests.get(url, headers={'User-Agent': '360Central/1.0'}, stream=True, timeout=(15, 120)) as resp:
            resp.raise_for_status()
            with open(local_tmp, 'wb') as f:
                for chunk in resp.iter_content(chunk_size=65536):
                    if chunk:
                        f.write(chunk)
                        total += len(chunk)
        if total < 256:
            raise ValueError('Downloaded Title Update appears empty or invalid.')

        content_rel = target.config.get('content_path', 'Content/0000000000000000').strip('/')
        dest_rel = f'{content_rel}/{tid}/000B0000/{safe_name}'
        target.copy_file(local_tmp, dest_rel)
        invalidate_library_cache()
        return {
            'ok': True,
            'title_id': tid,
            'tuid': tuid_clean,
            'filename': safe_name,
            'size': total,
            'destination': dest_rel,
        }
    finally:
        shutil.rmtree(tmp_dir, ignore_errors=True)


def fetch_xbox360_addons_for_game(
    title_name,
    title_id='',
    media_id='',
    addon_types=None,
    ia_session=None,
    limit_per_type=8,
):
    """Discover Xbox 360 Title Updates (XboxUnity + IA), Compatibility Packs, and DLCs for a native game."""
    clean_title = _clean_xbox360_game_query(title_name)
    tid = re.sub(r'[^0-9A-Fa-f]', '', str(title_id or '')).upper()
    mid = re.sub(r'[^0-9A-Fa-f]', '', str(media_id or '')).upper()

    # Auto-resolve Title ID from installed Xbox 360 library if caller only provided game name
    if len(tid) != 8 and clean_title:
        try:
            lib = _collect_library_snapshot()
            q_lo = clean_title.lower()
            for item in (lib.get('items') or []):
                if item.get('console_key') != 'xbox360':
                    continue
                it_tid = str(item.get('title_id') or '').strip().upper()
                it_name = str(item.get('title') or '').lower()
                if len(it_tid) == 8 and (q_lo in it_name or it_name in q_lo):
                    tid = it_tid
                    if not mid and item.get('media_id'):
                        mid = str(item.get('media_id')).upper()
                    break
        except Exception:
            pass

    wanted = set(addon_types or ['tu', 'compat', 'dlc'])
    result = {
        'title_name': clean_title or str(title_name or ''),
        'title_id': tid,
        'media_id': mid,
        'title_updates': [],
        'compat_packs': [],
        'dlcs': [],
        'ia_title_updates': [],
    }

    if 'tu' in wanted and len(tid) == 8:
        result['title_updates'] = fetch_xboxunity_title_updates(tid, media_id=mid)

    if clean_title:
        ia_sess = ia_session or get_current_ia_session()
        for kind_key, target_field in (('compat', 'compat_packs'), ('dlc', 'dlcs'), ('tu', 'ia_title_updates')):
            if kind_key not in wanted:
                continue
            try:
                res, status = run_ia_search(
                    query=clean_title,
                    console='xbox360',
                    search_type=kind_key,
                    page=1,
                    limit=limit_per_type,
                    ia_session=ia_sess,
                )
                if status == 200 and isinstance(res, dict):
                    result[target_field] = res.get('items', [])
            except Exception as exc:
                logger.warning(f'Xbox 360 {kind_key} addon lookup failed for {clean_title}: {exc}')

    return result


@app.route('/api/xbox360/addons-for-game', methods=['POST'])
def api_xbox360_addons_for_game():
    auth_err = require_session()
    if auth_err:
        return auth_err
    data = request.get_json(silent=True) or {}
    title_name = str(data.get('title_name') or data.get('title') or '').strip()
    title_id = str(data.get('title_id') or '').strip()
    media_id = str(data.get('media_id') or '').strip()
    addon_types = data.get('addon_types') if isinstance(data.get('addon_types'), list) else None
    if not title_name and not title_id:
        return jsonify({'error': 'title_name or title_id is required.'}), 400
    payload = fetch_xbox360_addons_for_game(
        title_name=title_name,
        title_id=title_id,
        media_id=media_id,
        addon_types=addon_types,
    )
    return jsonify({'ok': True, **payload})


@app.route('/api/xbox360/install-unity-tu', methods=['POST'])
def api_xbox360_install_unity_tu():
    auth_err = require_session()
    if auth_err:
        return auth_err
    data = request.get_json(silent=True) or {}
    try:
        res = install_xboxunity_title_update(
            title_id=data.get('title_id', ''),
            tuid=data.get('tuid', ''),
            filename=data.get('filename', ''),
            download_url=data.get('download_url', ''),
        )
        return jsonify(res)
    except Exception as exc:
        return jsonify({'ok': False, 'error': str(exc)}), 400


@app.route('/api/companion/addons-for-game', methods=['POST'])
def api_companion_addons_for_game():
    _, err_resp = _require_companion_auth()
    if err_resp:
        return err_resp
    data = request.get_json(silent=True) or {}
    title_name = str(data.get('title_name') or data.get('title') or '').strip()
    title_id = str(data.get('title_id') or '').strip()
    media_id = str(data.get('media_id') or '').strip()
    addon_types = data.get('addon_types') if isinstance(data.get('addon_types'), list) else None
    if not title_name and not title_id:
        return jsonify({'error': 'title_name or title_id is required.'}), 400
    payload = fetch_xbox360_addons_for_game(
        title_name=title_name,
        title_id=title_id,
        media_id=media_id,
        addon_types=addon_types,
    )
    return jsonify({'ok': True, **payload})


# ============ Xbox 360 Live Network Audio (Bluetooth Bridge) & Video Stream Receiver ============

@app.route('/api/stream/status', methods=['GET'])
def api_stream_status():
    auth_err = require_session()
    if auth_err:
        return auth_err
    st = STREAM_RX.get_status()
    st['host_ip'] = comp_mod.detect_lan_ipv4()
    st['pad_udp_port'] = stream_mod.DEFAULT_PAD_UDP_PORT
    paired_ip = ''
    try:
        consoles = COMPANION_MGR.get_paired_consoles()
        if consoles and consoles[0].get('console_ip'):
            paired_ip = consoles[0]['console_ip']
    except Exception:
        pass
    if not paired_ip:
        t_cfg = get_target_settings()
        ftp_host = (t_cfg.get('ftp') or {}).get('host') or t_cfg.get('ftp_host')
        if ftp_host:
            paired_ip = str(ftp_host).strip()
    st['paired_xbox_ip'] = paired_ip or st.get('audio_source_ip') or st.get('video_source_ip') or ''
    with _OBS_STREAM_LOCK:
        st['obs_enabled'] = _OBS_STREAM_ENABLED
    st['obs_urls'] = _get_obs_urls()
    return jsonify({'ok': True, **st})


@app.route('/api/stream/settings', methods=['GET', 'POST'])
def api_stream_settings():
    """Get or update desktop-offloaded streaming settings (720p HD upscaling/sharpening)."""
    auth_err = require_session()
    if auth_err:
        return auth_err
    if request.method == 'POST':
        data = request.get_json(silent=True) or {}
        if 'pc_upscale_720p' in data:
            want_up = bool(data.get('pc_upscale_720p'))
            update_stream_settings({'pc_upscale_720p': want_up})
            STREAM_RX.set_settings(pc_upscale_720p=want_up)
    st = STREAM_RX.get_status()
    return jsonify({'ok': True, **STREAM_RX.get_settings(), 'video_pc_encoder': st.get('video_pc_encoder', '')})


@app.route('/api/stream/obs/toggle', methods=['POST'])
def api_stream_obs_toggle():
    """Enable/disable OBS & streaming software source endpoints (Video + Audio + Combined Browser Source)."""
    global _OBS_STREAM_ENABLED
    auth_err = require_session()
    if auth_err:
        return auth_err
    data = request.get_json(silent=True) or {}
    with _OBS_STREAM_LOCK:
        want = bool(data.get('enabled', not _OBS_STREAM_ENABLED))
        _OBS_STREAM_ENABLED = want
    update_stream_settings({'obs_enabled': want})
    if want and not STREAM_RX.is_running():
        STREAM_RX.start()
    elif not want and bool(data.get('stop_receiver_if_idle', False)):
        STREAM_RX.stop()
    st = STREAM_RX.get_status()
    st['host_ip'] = comp_mod.detect_lan_ipv4()
    st['obs_enabled'] = want
    st['obs_urls'] = _get_obs_urls()
    return jsonify({'ok': True, **st})


@app.route('/obs/audio_worklet.js', methods=['GET'])
def obs_audio_worklet_js():
    """Serve the shared studio AudioWorkletProcessor module for OBS Browser Source (localhost & LAN)."""
    for cand in (
        os.path.join(RESOURCE_DIR, 'static', 'c360_audio_worklet.js'),
        os.path.join(BASE_DIR, 'static', 'c360_audio_worklet.js'),
    ):
        if os.path.isfile(cand):
            with open(cand, 'r', encoding='utf-8') as f:
                js_body = f.read()
            return Response(
                js_body,
                mimetype='application/javascript',
                headers={'Cache-Control': 'no-store, no-cache', 'Access-Control-Allow-Origin': '*'},
            )
    return jsonify({'error': 'Worklet missing'}), 404


@app.route('/obs/stream', methods=['GET'])
def obs_browser_source_page():
    """Borderless 16:9 OBS Studio Browser Source combining live Fetch-Canvas video + studio 48kHz audio."""
    if not _obs_access_allowed():
        return Response(
            '<html><head><meta http-equiv="refresh" content="3"></head>'
            '<body style="margin:0;background:#0d1117;color:#c9d1d9;font-family:sans-serif;display:flex;align-items:center;justify-content:center;height:100vh;">'
            '<div>Enable <b>OBS Studio</b> in 360Central Desktop App &rarr; Stream &amp; Link (auto-connecting...).</div></body></html>',
            status=403,
            mimetype='text/html',
        )
    if not STREAM_RX.is_running():
        STREAM_RX.start()
    want_video = str(request.args.get('video', '1')).lower() not in ('0', 'false', 'off', 'no')
    want_audio = str(request.args.get('audio', '1')).lower() not in ('0', 'false', 'off', 'no')
    html = f"""<!doctype html>
<html>
<head>
<meta charset="utf-8">
<title>360Central OBS Stream Source</title>
<style>
  html, body {{ margin: 0; padding: 0; width: 100%; height: 100%; background: #000; overflow: hidden; }}
  #vidCanvas, #vidImg {{ width: 100vw; height: 100vh; object-fit: contain; display: none; background: #000; }}
</style>
</head>
<body>
  <canvas id="vidCanvas" width="1280" height="720"></canvas>
  <img id="vidImg" alt="Xbox 360 Live">
  <script>
  (function() {{
    const wantVideo = {'true' if want_video else 'false'};
    const wantAudio = {'true' if want_audio else 'false'};
    if (wantVideo) {{
      const canvas = document.getElementById('vidCanvas');
      const fallbackImg = document.getElementById('vidImg');
      if (canvas && typeof createImageBitmap === 'function' && canvas.getContext) {{
        canvas.style.display = 'block';
        const ctx2d = canvas.getContext('2d', {{ alpha: false }});
        let pendingBitmap = null;
        let rafScheduled = false;
        let activeVideo = true;
        function drawLoop() {{
          rafScheduled = false;
          const bmp = pendingBitmap;
          pendingBitmap = null;
          if (!bmp) return;
          if (canvas.width !== bmp.width || canvas.height !== bmp.height) {{
            canvas.width = bmp.width;
            canvas.height = bmp.height;
          }}
          ctx2d.imageSmoothingEnabled = true;
          ctx2d.imageSmoothingQuality = 'high';
          ctx2d.drawImage(bmp, 0, 0, canvas.width, canvas.height);
          try {{ bmp.close(); }} catch (_) {{}}
        }}
        function concatU8(a, b) {{
          const out = new Uint8Array(a.length + b.length);
          out.set(a, 0);
          out.set(b, a.length);
          return out;
        }}
        function findHeaderEnd(buf, start) {{
          for (let i = start; i + 3 < buf.length; i++) {{
            if (buf[i] === 13 && buf[i + 1] === 10 && buf[i + 2] === 13 && buf[i + 3] === 10) return i;
          }}
          return -1;
        }}
        async function runMjpegVideo() {{
          while (activeVideo) {{
            const ac = new AbortController();
            let lastRxAt = Date.now();
            const watchdog = setInterval(() => {{
              if (Date.now() - lastRxAt > 4000) {{
                try {{ ac.abort(); }} catch (_) {{}}
              }}
            }}, 1000);
            try {{
              const resp = await fetch('/obs/video.mjpg?t=' + Date.now(), {{ signal: ac.signal, cache: 'no-store' }});
              if (!resp.ok || !resp.body) throw new Error('video unavailable');
              const reader = resp.body.getReader();
              let buf = new Uint8Array(0);
              const dec = new TextDecoder('ascii');
              while (activeVideo) {{
                const {{ value, done }} = await reader.read();
                if (done || !value) break;
                lastRxAt = Date.now();
                buf = concatU8(buf, value);
                while (true) {{
                  const hdrEnd = findHeaderEnd(buf, 0);
                  if (hdrEnd < 0) {{
                    if (buf.length > 65536) buf = buf.slice(buf.length - 4096);
                    break;
                  }}
                  const hdrText = dec.decode(buf.subarray(0, hdrEnd));
                  const mLen = /Content-Length:\\s*(\\d+)/i.exec(hdrText);
                  if (!mLen) {{
                    buf = buf.slice(hdrEnd + 4);
                    continue;
                  }}
                  const frameLen = parseInt(mLen[1], 10);
                  if (!frameLen || frameLen > 4194304) {{
                    buf = buf.slice(hdrEnd + 4);
                    continue;
                  }}
                  const mimeMatch = /Content-Type:\\s*([^\\r\\n;]+)/i.exec(hdrText);
                  const mime = mimeMatch ? mimeMatch[1].trim() : 'image/jpeg';
                  const bodyStart = hdrEnd + 4;
                  const bodyEnd = bodyStart + frameLen;
                  if (buf.length < bodyEnd) break;
                  const frameBytes = buf.slice(bodyStart, bodyEnd);
                  buf = buf.slice(bodyEnd + (buf[bodyEnd] === 13 && buf[bodyEnd + 1] === 10 ? 2 : 0));
                  try {{
                    const bmp = await createImageBitmap(new Blob([frameBytes], {{ type: mime }}));
                    if (pendingBitmap) {{ try {{ pendingBitmap.close(); }} catch (_) {{}} }}
                    pendingBitmap = bmp;
                    if (!rafScheduled) {{
                      rafScheduled = true;
                      requestAnimationFrame(drawLoop);
                    }}
                  }} catch (_) {{}}
                }}
              }}
            }} catch (_) {{
              await new Promise(r => setTimeout(r, 800));
            }} finally {{
              clearInterval(watchdog);
            }}
          }}
        }}
        runMjpegVideo();
      }} else if (fallbackImg) {{
        fallbackImg.style.display = 'block';
        fallbackImg.onerror = function() {{ setTimeout(() => {{ fallbackImg.src = '/obs/video.mjpg?t=' + Date.now(); }}, 1500); }};
        fallbackImg.src = '/obs/video.mjpg';
      }}
    }}
    if (wantAudio) {{
      let active = true;
      async function runAudio() {{
        while (active) {{
          let ctx = null;
          let workletNode = null;
          let resumeGuard = null;
          let tryResume = null;
          let audioAc = null;
          let audioWatchdog = null;
          try {{
            const AC = window.AudioContext || window.webkitAudioContext;
            try {{ ctx = new AC({{ sampleRate: 48000, latencyHint: 'interactive' }}); }} catch (_) {{ ctx = new AC(); }}
            tryResume = () => {{ if (ctx && ctx.state === 'suspended') ctx.resume().catch(() => {{}}); }};
            tryResume();
            ctx.addEventListener('statechange', tryResume);
            document.addEventListener('visibilitychange', tryResume);
            resumeGuard = setInterval(tryResume, 2000);
            try {{
              if (ctx.destination && ctx.destination.maxChannelCount >= 6) {{
                ctx.destination.channelCount = 6;
                ctx.destination.channelCountMode = 'explicit';
                ctx.destination.channelInterpretation = 'discrete';
              }}
            }} catch (_) {{}}
            const hwCh = (ctx.destination && ctx.destination.channelCount >= 6) ? 6 : 2;
            if (ctx.audioWorklet && typeof AudioWorkletNode !== 'undefined') {{
              try {{
                await ctx.audioWorklet.addModule('/obs/audio_worklet.js?v=' + Date.now());
                workletNode = new AudioWorkletNode(ctx, 'c360-pcm-player', {{
                  numberOfInputs: 0, numberOfOutputs: 1, outputChannelCount: [hwCh], processorOptions: {{ channels: hwCh }}
                }});
                workletNode.connect(ctx.destination);
              }} catch (_) {{ workletNode = null; }}
            }}
            audioAc = new AbortController();
            let lastAudioRxAt = Date.now();
            audioWatchdog = setInterval(() => {{
              if (Date.now() - lastAudioRxAt > 5000) {{
                try {{ audioAc.abort(); }} catch (_) {{}}
              }}
            }}, 1000);
            const resp = await fetch('/obs/audio.pcm?framed=1&t=' + Date.now(), {{ signal: audioAc.signal, cache: 'no-store' }});
            if (!resp.ok || !resp.body) throw new Error('stream unavailable');
            const reader = resp.body.getReader();
            let nextTime = ctx.currentTime + 0.055;
            let carry = new Uint8Array(0);
            while (active) {{
              const {{ value, done }} = await reader.read();
              if (done || !value) break;
              lastAudioRxAt = Date.now();
              const merged = new Uint8Array(carry.length + value.length);
              merged.set(carry, 0);
              merged.set(value, carry.length);
              let off = 0;
              const dv = new DataView(merged.buffer, merged.byteOffset, merged.byteLength);
              while (off + 8 <= merged.byteLength) {{
                const sr = Math.max(8000, dv.getUint16(off, true) * 10);
                const srcCh = dv.getUint16(off + 2, true);
                const plen = dv.getUint32(off + 4, true);
                if (plen === 0) {{ off += 8; continue; }}
                if (plen > 65536) {{ off = merged.byteLength; break; }}
                if (off + 8 + plen > merged.byteLength) break;
                const chSafe = srcCh || 2;
                const frames = Math.floor(plen / (chSafe * 2));
                if (frames > 0) {{
                  const outCh = workletNode ? hwCh : ((chSafe === 6 && hwCh >= 6) ? 6 : 2);
                  const planes = Array.from({{ length: outCh }}, () => new Float32Array(frames));
                  const base = off + 8;
                  if (chSafe === 6 && outCh === 6) {{
                    for (let c = 0; c < 6; c++) {{
                      const chArr = planes[c];
                      for (let i = 0; i < frames; i++) chArr[i] = dv.getInt16(base + (i * 6 + c) * 2, true) / 32768.0;
                    }}
                  }} else if (chSafe === 6) {{
                    const oL = planes[0], oR = planes[1];
                    const softClip = (x) => {{ const ax = x < 0 ? -x : x; if (ax <= 0.85) return x; const y = 0.85 + 0.15 * Math.tanh((ax - 0.85) / 0.15); return x < 0 ? -y : y; }};
                    for (let i = 0; i < frames; i++) {{
                      const b = base + i * 12;
                      const fl = dv.getInt16(b, true) / 32768.0, fr = dv.getInt16(b + 2, true) / 32768.0;
                      const fc = dv.getInt16(b + 4, true) / 32768.0, lfe = dv.getInt16(b + 6, true) / 32768.0;
                      const bl = dv.getInt16(b + 8, true) / 32768.0, br = dv.getInt16(b + 10, true) / 32768.0;
                      oL[i] = softClip(fl + fc * 0.707 + lfe * 0.35 + bl * 0.78 - br * 0.14);
                      oR[i] = softClip(fr + fc * 0.707 + lfe * 0.35 + br * 0.78 - bl * 0.14);
                    }}
                  }} else {{
                    const oL = planes[0], oR = planes[1];
                    for (let i = 0; i < frames; i++) {{
                      const s0 = dv.getInt16(base + (i * chSafe) * 2, true) / 32768.0;
                      const s1 = chSafe >= 2 ? dv.getInt16(base + (i * chSafe + 1) * 2, true) / 32768.0 : s0;
                      oL[i] = s0; oR[i] = s1;
                    }}
                  }}
                  if (workletNode) {{
                    workletNode.port.postMessage({{ planes, sr, frames }}, planes.map(p => p.buffer));
                  }} else {{
                    const buf = ctx.createBuffer(outCh, frames, sr);
                    for (let c = 0; c < outCh; c++) buf.copyToChannel(planes[c], c);
                    const now = ctx.currentTime;
                    if (nextTime < now + 0.004 || nextTime > now + 0.30) nextTime = now + 0.055;
                    const leadErr = nextTime - now - 0.055;
                    const rate = Math.max(0.996, Math.min(1.004, 1.0 + leadErr * 0.15));
                    const src = ctx.createBufferSource();
                    src.buffer = buf;
                    src.playbackRate.value = rate;
                    src.connect(ctx.destination);
                    src.start(nextTime);
                    nextTime += buf.duration / rate;
                  }}
                }}
                off += 8 + plen;
              }}
              carry = merged.slice(off);
            }}
          }} catch (_) {{
            await new Promise(r => setTimeout(r, 1500));
          }} finally {{
            if (audioWatchdog) clearInterval(audioWatchdog);
            if (resumeGuard) clearInterval(resumeGuard);
            if (tryResume) {{
              try {{ document.removeEventListener('visibilitychange', tryResume); }} catch (_) {{}}
            }}
            try {{ if (workletNode) workletNode.disconnect(); }} catch (_) {{}}
            try {{ if (ctx) ctx.close(); }} catch (_) {{}}
          }}
        }}
      }}
      runAudio();
    }}
  }})();
  </script>
</body>
</html>"""
    return Response(html, mimetype='text/html', headers={'Cache-Control': 'no-store, no-cache'})


@app.route('/obs/video.mjpg', methods=['GET'])
def obs_video_mjpg():
    """Live MJPEG/MBMP video stream for OBS Studio Media Source, Browser Source, or VLC."""
    if not _obs_access_allowed():
        return jsonify({'error': 'OBS Source is disabled in 360Central Desktop App'}), 403
    if not STREAM_RX.is_running():
        STREAM_RX.start()
    return Response(
        stream_with_context(STREAM_RX.iter_video_mjpeg_frames(include_standby=True)),
        mimetype='multipart/x-mixed-replace; boundary=c360frame',
        headers={'Cache-Control': 'no-store, no-cache', 'Access-Control-Allow-Origin': '*'},
    )


@app.route('/obs/audio.wav', methods=['GET'])
def obs_audio_wav():
    """Continuous 48kHz 16-bit Stereo or 5.1 Surround WAV HTTP stream for OBS Studio Media Source / FFmpeg / VLC."""
    if not _obs_access_allowed():
        return jsonify({'error': 'OBS Source is disabled in 360Central Desktop App'}), 403
    if not STREAM_RX.is_running():
        STREAM_RX.start()
    req_ch = request.args.get('channels', type=int)
    if req_ch not in (1, 2, 6):
        req_ch = None
    return Response(
        stream_with_context(STREAM_RX.iter_audio_wav_stream(target_channels=req_ch)),
        mimetype='audio/wav',
        headers={'Cache-Control': 'no-store, no-cache', 'Access-Control-Allow-Origin': '*'},
    )


@app.route('/obs/audio.pcm', methods=['GET'])
def obs_audio_pcm():
    """Live 48kHz 16-bit PCM stream (supports ?framed=1 for dynamic Stereo/5.1 Surround switching)."""
    if not _obs_access_allowed():
        return jsonify({'error': 'OBS Source is disabled in 360Central Desktop App'}), 403
    if not STREAM_RX.is_running():
        STREAM_RX.start()
    st = STREAM_RX.get_status()
    framed = str(request.args.get('framed', '0')).lower() in ('1', 'true', 'yes')
    gen = STREAM_RX.iter_audio_framed_chunks() if framed else STREAM_RX.iter_audio_pcm_chunks(target_channels=2)
    return Response(
        stream_with_context(gen),
        mimetype='application/octet-stream',
        headers={
            'Cache-Control': 'no-store, no-cache',
            'Access-Control-Allow-Origin': '*',
            'X-Audio-Sample-Rate': str(st['audio_sample_rate']),
            'X-Audio-Channels': str(st['audio_channels']),
            'X-Audio-Framed': '1' if framed else '0',
        },
    )


@app.route('/api/stream/controller/input', methods=['POST'])
def api_stream_controller_input():
    """Relay PC/Mac Bluetooth Gamepad API input to the Xbox 360 dashboard over UDP (port 36012)."""
    auth_err = require_session()
    if auth_err:
        return auth_err
    data = request.get_json(silent=True) or {}
    target_ip = str(data.get('target_ip') or '').strip()
    if not target_ip:
        try:
            consoles = COMPANION_MGR.get_paired_consoles()
            if consoles and consoles[0].get('console_ip'):
                target_ip = consoles[0]['console_ip']
        except Exception:
            pass
    if not target_ip:
        t_cfg = get_target_settings()
        target_ip = str((t_cfg.get('ftp') or {}).get('host') or t_cfg.get('ftp_host') or '').strip()
    if not target_ip:
        return jsonify({'ok': False, 'error': 'Enter your Xbox 360 LAN IP address first.'}), 400

    ok = stream_mod.send_remote_pad_packet(
        target_ip=target_ip,
        buttons=safe_int(data.get('buttons'), 0),
        lt=safe_int(data.get('lt'), 0),
        rt=safe_int(data.get('rt'), 0),
        lx=safe_int(data.get('lx'), 0),
        ly=safe_int(data.get('ly'), 0),
        active=bool(data.get('active', True)),
        port=safe_int(data.get('port'), stream_mod.DEFAULT_PAD_UDP_PORT),
    )
    return jsonify({'ok': ok, 'target_ip': target_ip})


@app.route('/api/stream/toggle', methods=['POST'])
def api_stream_toggle():
    auth_err = require_session()
    if auth_err:
        return auth_err
    data = request.get_json(silent=True) or {}
    want = bool(data.get('enabled', not STREAM_RX.is_running()))
    if want:
        st = STREAM_RX.start(
            audio_port=safe_int(data.get('audio_port'), stream_mod.DEFAULT_AUDIO_UDP_PORT),
            video_port=safe_int(data.get('video_port'), stream_mod.DEFAULT_VIDEO_TCP_PORT),
        )
    else:
        st = STREAM_RX.stop()
    st['host_ip'] = comp_mod.detect_lan_ipv4()
    return jsonify({'ok': True, **st})


@app.route('/api/stream/audio.pcm', methods=['GET'])
def api_stream_audio_pcm():
    """Live 48 kHz 16-bit Stereo / 5.1 Surround PCM stream for Desktop WebAudio playback."""
    auth_err = require_session()
    if auth_err:
        return auth_err
    if not STREAM_RX.is_running():
        STREAM_RX.start()
    st = STREAM_RX.get_status()
    framed = str(request.args.get('framed', '0')).lower() in ('1', 'true', 'yes')
    gen = STREAM_RX.iter_audio_framed_chunks() if framed else STREAM_RX.iter_audio_pcm_chunks(target_channels=2)
    return Response(
        stream_with_context(gen),
        mimetype='application/octet-stream',
        headers={
            'Cache-Control': 'no-store, no-cache',
            'X-Audio-Sample-Rate': str(st['audio_sample_rate']),
            'X-Audio-Channels': str(st['audio_channels']),
            'X-Audio-Framed': '1' if framed else '0',
        },
    )


@app.route('/api/stream/video.mjpg', methods=['GET'])
def api_stream_video_mjpg():
    """Live MJPEG/MBMP multipart video stream from paired Xbox 360."""
    auth_err = require_session()
    if auth_err:
        return auth_err
    if not STREAM_RX.is_running():
        STREAM_RX.start()
    return Response(
        stream_with_context(STREAM_RX.iter_video_mjpeg_frames()),
        mimetype='multipart/x-mixed-replace; boundary=c360frame',
        headers={'Cache-Control': 'no-store, no-cache'},
    )


@app.route('/api/companion/asset/boxart', methods=['GET'])
def api_companion_asset_boxart():
    """Serves XboxUnity / Libretro boxart over plain LAN HTTP to a paired Xbox 360 console,
    using the exact same fuzzy matcher & cover cache as the Windows/macOS desktop app.
    """
    token = _extract_bearer_token() or str(request.args.get('token') or '').strip()
    if not COMPANION_MGR.is_enabled():
        return jsonify({'error': 'Companion Server is disabled on PC'}), 403
    if not token or not COMPANION_MGR.validate_token(token):
        return jsonify({'error': 'Unauthorized companion token'}), 401

    console_key = re.sub(r'[^a-z0-9_-]', '', str(request.args.get('console') or '').strip().lower())[:32]
    title_name = str(request.args.get('title') or '').strip()
    title_id = re.sub(r'[^0-9A-F]', '', str(request.args.get('title_id') or '').strip().upper())[:8]
    if not console_key:
        return jsonify({'error': 'console parameter required'}), 400

    asset_key = title_id if (title_id and title_id != '00000000' and console_key in ('xbox360', 'xbox_og')) else (
        x360.build_console_asset_stem(title_name) or 'title'
    )
    asset_path = x360.fetch_library_asset(
        console_key=console_key,
        asset_key=asset_key,
        asset_type='boxart',
        cache_dir=ASSETS_CACHE_DIR,
        title_name=title_name,
    )
    if asset_path and os.path.isfile(asset_path) and x360.is_within_dir(asset_path, ASSETS_CACHE_DIR):
        return send_file(asset_path)
    return jsonify({'error': 'Boxart not found'}), 404


@app.route('/api/companion/stream/config', methods=['POST'])
def api_companion_stream_config():
    """Called by paired Xbox 360 when toggling Audio/Video streaming in the Dashboard menu.
    Auto-starts the PC/Mac UDP+TCP stream receiver and returns target LAN IP & ports.
    """
    _, err_resp = _require_companion_auth()
    if err_resp:
        return err_resp
    data = request.get_json(silent=True) or {}
    audio_on = bool(data.get('audio_enabled', False))
    video_on = bool(data.get('video_enabled', False))
    if (audio_on or video_on) and not STREAM_RX.is_running():
        STREAM_RX.start()
    st = STREAM_RX.get_status()
    return jsonify({
        'ok': True,
        'host_ip': comp_mod.detect_lan_ipv4(),
        'audio_port': st['audio_port'],
        'video_port': st['video_port'],
        'running': st['running'],
    })


# ============ AI Assistant (LM Studio / OpenAI-Compatible) & Unsorted Sorter ============

ai_runs = {}
ai_cancel_events = {}
ai_runs_lock = threading.Lock()
ai_runs_cond = threading.Condition(ai_runs_lock)
ai_plans = {}          # Persisted across multi-turn AI follow-ups (bounded to 30 entries)
ai_plans_lock = threading.Lock()

AI_CONSOLE_ALIASES = {
    'xbox 360': 'xbox360', 'x360': 'xbox360', '360': 'xbox360',
    'original xbox': 'xbox_og', 'xbox original': 'xbox_og', 'xbox og': 'xbox_og', 'og xbox': 'xbox_og', 'xbox': 'xbox_og',
    'playstation': 'ps1', 'playstation 1': 'ps1', 'psx': 'ps1', 'psone': 'ps1',
    'super nintendo': 'snes', 'super famicom': 'snes', 'sfc': 'snes',
    'famicom': 'nes', 'nintendo': 'nes',
    'nintendo 64': 'n64',
    'game boy advance': 'gba', 'gameboy advance': 'gba',
    'game boy': 'gb', 'gameboy': 'gb', 'game boy color': 'gb', 'gbc': 'gb',
    'genesis': 'megadrive', 'sega genesis': 'megadrive', 'mega drive': 'megadrive',
    'sega cd': 'sega_cd', 'megacd': 'sega_cd', 'mega cd': 'sega_cd',
    '32x': 'sega32x', 'sega 32x': 'sega32x',
    'game gear': 'gamegear', 'gg': 'gamegear',
    'master system': 'mastersystem', 'sms': 'mastersystem', 'sg-1000': 'mastersystem',
    'pc engine': 'pce', 'turbografx': 'pce', 'turbografx-16': 'pce', 'tg16': 'pce',
    'pc engine cd': 'pce_cd', 'pcecd': 'pce_cd', 'turbografx cd': 'pce_cd',
    'pc-fx': 'pcfx', 'supergrafx': 'pcfx',
    'fbneo': 'arcade', 'finalburn neo': 'arcade', 'cps1': 'arcade', 'cps2': 'arcade', 'cps3': 'arcade',
    'mame': 'mame2003', 'mame 2003': 'mame2003',
    'neogeo cd': 'neo_geo_cd', 'neo geo cd': 'neo_geo_cd', 'neocd': 'neo_geo_cd',
    'neogeo pocket': 'ngp_beetle', 'neo geo pocket': 'ngp_beetle', 'ngpc': 'ngp_beetle',
    'amiga': 'amiga500', 'amiga 500': 'amiga500', 'amiga 1200': 'amiga1200', 'amiga cd32': 'amigacd32', 'cd32': 'amigacd32',
    'commodore 64': 'c64', 'ms-dos': 'dos', 'dosbox': 'dos',
    'doom': 'prboom', 'zx spectrum': 'spectrum',
    'virtual boy': 'virtualboy', 'wonder swan': 'wonderswan',
    'atari lynx': 'atarilynx', 'lynx': 'atarilynx',
    'atari 2600': 'atari2600', 'atari 5200': 'atari5200', 'atari 800': 'atari800', 'atari 8-bit': 'atari800',
}


def resolve_ai_console_key(raw_key):
    """Normalize natural-language console names/aliases from an LLM into exact CONSOLE_CONFIG keys."""
    s = str(raw_key or '').strip().lower()
    if not s or s == 'all':
        return 'all'
    if s in CONSOLE_CONFIG:
        return s
    if s in AI_CONSOLE_ALIASES:
        return AI_CONSOLE_ALIASES[s]
    norm = re.sub(r'[_-]+', ' ', s).strip()
    if norm in AI_CONSOLE_ALIASES:
        return AI_CONSOLE_ALIASES[norm]
    for k, cfg in CONSOLE_CONFIG.items():
        if cfg['name'].lower() == norm or cfg['folder'].lower() == s:
            return k
    return s


def _format_bytes_human(num):
    val = float(num or 0)
    for unit in ('B', 'KB', 'MB', 'GB', 'TB'):
        if val < 1024.0 or unit == 'TB':
            return f'{val:.2f} {unit}' if unit in ('GB', 'TB') else f'{val:.1f} {unit}'
        val /= 1024.0
    return '0 B'


def _list_unsorted_folder_entries():
    """Inspect Downloads, LargeFiles ('too large'), and Other directories for unsorted files."""
    folder_defs = [
        ('downloads', 'Downloads', get_unspecified_downloads_dir()),
        ('large_files', 'LargeFiles (Too Large)', get_large_files_dir()),
        ('other', 'Other', os.path.join(BASE_DOWNLOAD_DIR, 'other')),
    ]
    protected = set()
    settings = get_target_settings()
    for root_base in (settings.get('local_path') if settings['target_type'] == 'local' else '', BASE_DOWNLOAD_DIR):
        if root_base:
            for sub in ('Apps', 'BadUpdatePayload', 'Emulators', 'Games Xbox', 'Games Xbox360', 'Homebrew', 'Content', 'Roms'):
                protected.add(os.path.abspath(os.path.join(root_base, sub)))

    summary = {'folders': {}, 'total_files': 0, 'total_bytes': 0}
    seen = set()

    for fkey, label, fdir in folder_defs:
        entries = []
        folder_bytes = 0
        if fdir and os.path.isdir(fdir):
            for name in sorted(os.listdir(fdir)):
                if name.endswith('.part') or name.startswith('.') or x360._is_ignorable_dotfile(name):
                    continue
                full = os.path.abspath(os.path.join(fdir, name))
                if full in seen or full in protected:
                    continue
                if os.path.isdir(full) and any(x360.is_within_dir(p, full, allow_equal=True) for p in protected):
                    continue
                seen.add(full)
                if os.path.isfile(full):
                    sz = os.path.getsize(full)
                    folder_bytes += sz
                    entries.append({
                        'name': name,
                        'path': full,
                        'kind': 'file',
                        'size': sz,
                        'size_human': _format_bytes_human(sz),
                        'folder_key': fkey,
                    })
                elif os.path.isdir(full):
                    sub_files = [
                        os.path.join(r, fn)
                        for r, _, fns in os.walk(full) for fn in fns
                        if not fn.endswith('.part') and not x360._is_ignorable_dotfile(fn)
                    ]
                    if not sub_files:
                        continue
                    sz = sum(os.path.getsize(sf) for sf in sub_files)
                    folder_bytes += sz
                    entries.append({
                        'name': name,
                        'path': full,
                        'kind': 'dir',
                        'file_count': len(sub_files),
                        'size': sz,
                        'size_human': _format_bytes_human(sz),
                        'folder_key': fkey,
                    })
        summary['folders'][fkey] = {
            'label': label,
            'path': fdir,
            'count': len(entries),
            'size': folder_bytes,
            'size_human': _format_bytes_human(folder_bytes),
            'entries': entries,
        }
        summary['total_files'] += len(entries)
        summary['total_bytes'] += folder_bytes

    summary['total_size_human'] = _format_bytes_human(summary['total_bytes'])
    return summary


def _sort_unsorted_folders_core(
    folders=None,
    dry_run=False,
    use_ai_tiebreaker=True,
    filename_filter='',
    cancel_event=None,
    progress_cb=None,
):
    """Sort and install files from Downloads / LargeFiles / Other into the user's active library target."""
    wanted = list(folders) if folders else ['downloads', 'large_files']
    q_filter = (filename_filter or '').strip().lower()
    snapshot = _list_unsorted_folder_entries()
    settings = get_target_settings()
    ai_cfg = get_ai_settings()
    strip_su = settings.get('txbm', {}).get('strip_system_update', True)
    is_ftp_target = settings.get('target_type') == 'ftp'

    queue_entries = []
    for fkey in wanted:
        f_info = snapshot['folders'].get(fkey)
        if not f_info:
            continue
        for ent in f_info['entries']:
            if q_filter and q_filter not in ent['name'].lower():
                continue
            queue_entries.append(ent)

    sorted_items = []
    skipped_items = []
    error_items = []

    for idx, ent in enumerate(queue_entries):
        if cancel_event and cancel_event.is_set():
            raise InterruptedError('Cancelled by user')

        fpath = ent['path']
        fname = ent['name']
        if progress_cb:
            progress_cb(f"Inspecting ({idx + 1}/{len(queue_entries)}): {fname}")

        try:
            # Handle directory entries (e.g. extracted Xbox OG / GOD / disc set folders sitting in Downloads/LargeFiles)
            if ent['kind'] == 'dir':
                local_info = x360.inspect_local_input(fpath)
                itype = local_info.get('input_type', '')
                if itype in ('xbox_og_folder', 'god_folder', 'stfs_batch', 'multi_bundle'):
                    if dry_run:
                        sorted_items.append({
                            'file': fname,
                            'from': ent['folder_key'],
                            'console': 'xbox_og' if itype == 'xbox_og_folder' else 'xbox360',
                            'reason': f'detected {itype}',
                            'action': 'would_deploy',
                        })
                        continue
                    target = build_active_target(settings)
                    deployed = x360.deploy_input_to_target(
                        fpath, target, strip_system_update=strip_su, cancel_event=cancel_event
                    )
                    shutil.rmtree(fpath, ignore_errors=True)
                    sorted_items.append({
                        'file': fname,
                        'from': ent['folder_key'],
                        'console': 'xbox_og' if itype == 'xbox_og_folder' else 'xbox360',
                        'reason': f'deployed {itype}',
                        'deployed_count': len(deployed),
                    })
                    continue

                # Check if directory holds a Salvia disc set (.cue/.bin/.iso/.chd)
                sub_files = [
                    os.path.join(r, fn)
                    for r, _, fns in os.walk(fpath) for fn in fns
                    if not fn.endswith('.part') and not x360._is_ignorable_dotfile(fn)
                ]
                detected_key, reason = None, 'unspecified'
                for sf in sorted(sub_files, key=lambda p: -os.path.getsize(p))[:6]:
                    detected_key, reason = x360.detect_console_deep(
                        sf, CONSOLE_CONFIG, item_title=fname, archive_filename=os.path.basename(sf),
                        cancel_event=cancel_event, max_depth=2
                    )
                    if detected_key:
                        break
                if not detected_key and use_ai_tiebreaker and ai_cfg.get('enabled') and ai_cfg.get('model'):
                    detected_key, reason = ai_mod.classify_console_with_ai(
                        ai_cfg, filename=fname, console_config=CONSOLE_CONFIG,
                        member_names=[os.path.basename(s) for s in sub_files[:15]],
                        item_title=fname,
                    )
                if not detected_key or detected_key not in CONSOLE_CONFIG:
                    skipped_items.append({'file': fname, 'from': ent['folder_key'], 'reason': 'Could not determine console'})
                    continue
                if dry_run:
                    sorted_items.append({
                        'file': fname, 'from': ent['folder_key'],
                        'console': detected_key, 'console_name': CONSOLE_CONFIG[detected_key]['name'],
                        'reason': reason, 'action': 'would_move',
                    })
                    continue
                # Flatten valid playable files directly into the Salvia console folder (never nest a game subfolder inside psx/ or n64/)
                placed_flat = []
                if detected_key in ('xbox360', 'xbox_og'):
                    for sf in sub_files:
                        if sf.lower().endswith(('.iso', '.xiso', '.zip', '.7z', '.rar', '.gz')):
                            if is_ftp_target:
                                ftp_target = build_active_target(settings)
                                dep = x360.deploy_input_to_target(sf, ftp_target, strip_system_update=strip_su, cancel_event=cancel_event)
                                placed_flat.extend(f"ftp://{ftp_target.host}/{ftp_target.device}/{d['dest']}" for d in dep)
                            else:
                                proc_sf = x360.process_downloaded_file(
                                    sf, detected_key, CONSOLE_CONFIG,
                                    get_xbox360_games_dir() if detected_key == 'xbox360' else get_xbox_og_dir(),
                                    xbox_content_dir=get_xbox_content_dir(),
                                    xbox_og_dir=get_xbox_og_dir(),
                                    xbox360_games_dir=get_xbox360_games_dir(),
                                    strip_system_update=strip_su,
                                    delete_on_invalid=False,
                                    cancel_event=cancel_event,
                                )
                                placed_flat.extend(proc_sf['kept_paths'])
                else:
                    cfg_det = CONSOLE_CONFIG[detected_key]
                    readable_det = [e.lower() for e in cfg_det.get('readable_extensions', cfg_det.get('extensions', []))]
                    valid_direct = [sf for sf in sub_files if any(os.path.basename(sf).lower().endswith(e) for e in readable_det)]
                    archive_subs = [sf for sf in sub_files if sf not in valid_direct and sf.lower().endswith(x360.ARCHIVE_EXTENSIONS)]

                    if is_ftp_target:
                        stage_flat = _create_staging_dir()
                        try:
                            if valid_direct:
                                x360._flatten_files_to_dir(valid_direct, stage_flat, source_root=fpath, archive_stem=fname)
                            for af in archive_subs:
                                x360.process_downloaded_file(
                                    af, detected_key, CONSOLE_CONFIG, stage_flat,
                                    xbox_content_dir=stage_flat, xbox_og_dir=stage_flat, xbox360_games_dir=stage_flat,
                                    strip_system_update=strip_su, delete_on_invalid=False, cancel_event=cancel_event,
                                )
                            ftp_target = build_active_target(settings)
                            roms_rel = ftp_target.config.get('roms_path', 'Apps/Salvia/roms').strip('/')
                            salvia_rel = f"{roms_rel}/{cfg_det['folder']}"
                            for fn_flat in sorted(os.listdir(stage_flat)):
                                fp_flat = os.path.join(stage_flat, fn_flat)
                                if os.path.isfile(fp_flat):
                                    ftp_target.copy_file(fp_flat, f'{salvia_rel}/{fn_flat}', cancel_event=cancel_event)
                                    placed_flat.append(f"ftp://{ftp_target.host}/{ftp_target.device}/{salvia_rel}/{fn_flat}")
                        finally:
                            shutil.rmtree(stage_flat, ignore_errors=True)
                    else:
                        dest_dir, _ = resolve_console_download_dir(detected_key, detected_key, filename=fname, auto_sort_all=False)
                        os.makedirs(dest_dir, exist_ok=True)
                        if valid_direct:
                            placed_flat.extend(x360._flatten_files_to_dir(
                                valid_direct, dest_dir, source_root=fpath, archive_stem=fname,
                                move_fn=lambda s, d: x360.safe_move_file(s, d, cancel_event=cancel_event),
                            ))
                        for af in archive_subs:
                            proc_af = x360.process_downloaded_file(
                                af, detected_key, CONSOLE_CONFIG, dest_dir,
                                xbox_content_dir=get_xbox_content_dir(),
                                xbox_og_dir=get_xbox_og_dir(),
                                xbox360_games_dir=get_xbox360_games_dir(),
                                strip_system_update=strip_su,
                                delete_on_invalid=False,
                                cancel_event=cancel_event,
                            )
                            placed_flat.extend(proc_af['kept_paths'])

                if placed_flat:
                    shutil.rmtree(fpath, ignore_errors=True)
                    sorted_items.append({
                        'file': fname, 'from': ent['folder_key'],
                        'console': detected_key, 'console_name': CONSOLE_CONFIG[detected_key]['name'],
                        'reason': reason, 'destination': placed_flat[0], 'files_placed': len(placed_flat),
                    })
                else:
                    skipped_items.append({'file': fname, 'from': ent['folder_key'], 'reason': f'No readable {CONSOLE_CONFIG[detected_key]["name"]} files inside folder'})
                continue

            # Regular file entry
            detected_key, reason = x360.detect_console_deep(
                fpath, CONSOLE_CONFIG, item_title=os.path.splitext(fname)[0], archive_filename=fname,
                cancel_event=cancel_event, max_depth=3,
            )
            if not detected_key and use_ai_tiebreaker and ai_cfg.get('enabled') and ai_cfg.get('model'):
                zip_members = []
                if fpath.lower().endswith('.zip'):
                    try:
                        with zipfile.ZipFile(fpath, 'r') as zf:
                            zip_members = [n for n in zf.namelist() if not n.endswith('/')][:15]
                    except Exception:
                        pass
                detected_key, reason = ai_mod.classify_console_with_ai(
                    ai_cfg, filename=fname, console_config=CONSOLE_CONFIG,
                    member_names=zip_members, item_title=os.path.splitext(fname)[0],
                )

            if not detected_key or detected_key not in CONSOLE_CONFIG:
                skipped_items.append({'file': fname, 'from': ent['folder_key'], 'reason': 'Could not determine console'})
                continue

            if dry_run:
                sorted_items.append({
                    'file': fname, 'from': ent['folder_key'],
                    'console': detected_key, 'console_name': CONSOLE_CONFIG[detected_key]['name'],
                    'reason': reason, 'action': 'would_sort',
                })
                continue

            if progress_cb:
                progress_cb(f"Installing {fname} -> {CONSOLE_CONFIG[detected_key]['name']}...")

            if is_ftp_target and detected_key in ('xbox360', 'xbox_og'):
                ftp_target = build_active_target(settings)
                deployed = x360.deploy_input_to_target(
                    fpath, ftp_target, strip_system_update=strip_su, cancel_event=cancel_event
                )
                if os.path.isfile(fpath):
                    try:
                        os.remove(fpath)
                    except OSError:
                        pass
                sorted_items.append({
                    'file': fname, 'from': ent['folder_key'],
                    'console': detected_key, 'console_name': CONSOLE_CONFIG[detected_key]['name'],
                    'reason': reason,
                    'destination': f"ftp://{ftp_target.host}/{ftp_target.device}/{deployed[0]['dest']}" if deployed else '',
                })
            elif is_ftp_target and CONSOLE_CONFIG[detected_key].get('group') == 'salvia' and not get_download_folder(detected_key) and not get_download_folder('roms_root'):
                stage_tmp = _create_staging_dir()
                try:
                    staged_copy = os.path.join(stage_tmp, x360.sanitize_folder_name(fname))
                    shutil.copy2(fpath, staged_copy)
                    proc = x360.process_downloaded_file(
                        staged_copy, detected_key, CONSOLE_CONFIG, stage_tmp,
                        xbox_content_dir=stage_tmp, xbox_og_dir=stage_tmp, xbox360_games_dir=stage_tmp,
                        strip_system_update=strip_su, cancel_event=cancel_event,
                    )
                    if proc['action'] == 'deleted_invalid':
                        skipped_items.append({'file': fname, 'from': ent['folder_key'], 'reason': '; '.join(proc['warnings'])})
                    else:
                        ftp_target = build_active_target(settings)
                        roms_rel = ftp_target.config.get('roms_path', 'Apps/Salvia/roms').strip('/')
                        salvia_rel = f"{roms_rel}/{CONSOLE_CONFIG[detected_key]['folder']}"
                        for kp in (proc['kept_paths'] or []):
                            flat_name = x360.sanitize_folder_name(os.path.basename(kp))
                            if os.path.isfile(kp):
                                ftp_target.copy_file(kp, f'{salvia_rel}/{flat_name}', cancel_event=cancel_event)
                        try:
                            os.remove(fpath)
                        except OSError:
                            pass
                        sorted_items.append({
                            'file': fname, 'from': ent['folder_key'],
                            'console': detected_key, 'console_name': CONSOLE_CONFIG[detected_key]['name'],
                            'reason': reason, 'destination': f"ftp://{ftp_target.host}/{ftp_target.device}/{salvia_rel}",
                        })
                finally:
                    shutil.rmtree(stage_tmp, ignore_errors=True)
            else:
                dest_dir, _ = resolve_console_download_dir(detected_key, detected_key, filename=fname, auto_sort_all=False)
                os.makedirs(dest_dir, exist_ok=True)
                # Process safely with delete_on_invalid=False so a misclassified file in Downloads/LargeFiles is NEVER lost
                proc = x360.process_downloaded_file(
                    fpath,
                    detected_key,
                    CONSOLE_CONFIG,
                    dest_dir,
                    xbox_content_dir=get_xbox_content_dir(),
                    xbox_og_dir=get_xbox_og_dir(),
                    xbox360_games_dir=get_xbox360_games_dir(),
                    strip_system_update=strip_su,
                    delete_on_invalid=False,
                    cancel_event=cancel_event,
                )
                if proc['action'] == 'deleted_invalid':
                    skipped_items.append({
                        'file': fname, 'from': ent['folder_key'],
                        'reason': '; '.join(proc['warnings']) or f'Not valid for {CONSOLE_CONFIG[detected_key]["name"]}',
                    })
                else:
                    sorted_items.append({
                        'file': fname, 'from': ent['folder_key'],
                        'console': detected_key, 'console_name': CONSOLE_CONFIG[detected_key]['name'],
                        'reason': reason,
                        'destination': proc['kept_paths'][0] if proc['kept_paths'] else dest_dir,
                        'converted_god': proc['converted_god'],
                    })
        except InterruptedError:
            raise
        except Exception as exc:
            error_items.append({'file': fname, 'from': ent['folder_key'], 'error': str(exc)})

    return {
        'dry_run': bool(dry_run),
        'folders_checked': wanted,
        'sorted_count': len(sorted_items),
        'skipped_count': len(skipped_items),
        'error_count': len(error_items),
        'sorted': sorted_items[:60],
        'skipped': skipped_items[:40],
        'errors': error_items[:20],
    }


def _get_protected_child_names_map():
    """Return map of parent Salvia folder (lowercase) -> set of intentional child core folder names (e.g. fbneo -> {'neocd', 'megadrive'})."""
    children = {}
    for cfg in CONSOLE_CONFIG.values():
        if cfg.get('group') == 'salvia':
            rel = cfg['folder'].replace('\\', '/').strip('/')
            if '/' in rel:
                parent_f, child_f = rel.split('/', 1)
                children.setdefault(parent_f.lower(), set()).add(child_f.split('/', 1)[0].lower())
    return children


def _audit_console_folders_core(console='all'):
    """Audit one Salvia console folder or all Salvia folders for duplicates, wrong files, and stray subfolders."""
    target_con = resolve_ai_console_key(console or 'all')
    if target_con != 'all' and target_con not in CONSOLE_CONFIG:
        return {'error': f'Unknown console key "{console}". Call list_supported_consoles for valid keys.'}
    if target_con in ('xbox360', 'xbox_og'):
        return {
            'console': target_con,
            'folders_audited': 1,
            'total_duplicates': 0,
            'total_wrong_files': 0,
            'total_stray_subfolders': 0,
            'note': 'Xbox 360 (Games Xbox360) and Original Xbox (Games Xbox) intentionally use TitleID/game folders rather than flat ROM files.',
            'reports': [],
        }

    keys_to_audit = (
        [k for k, c in CONSOLE_CONFIG.items() if c.get('group') == 'salvia']
        if target_con == 'all'
        else [target_con]
    )
    protected_children = _get_protected_child_names_map()

    reports = []
    tot_dups = 0
    tot_wrong = 0
    tot_sub = 0
    tot_reclaim = 0

    for ck in keys_to_audit:
        folder_dir, _ = resolve_console_download_dir(ck, ck, auto_sort_all=False)
        if not os.path.isdir(folder_dir):
            continue
        rel_folder = CONSOLE_CONFIG[ck]['folder'].replace('\\', '/').strip('/').lower()
        rep = x360.audit_salvia_console_folder(
            folder_dir,
            ck,
            CONSOLE_CONFIG,
            protected_child_names=protected_children.get(rel_folder),
        )
        tot_dups += len(rep['duplicates'])
        tot_wrong += len(rep['wrong_files'])
        tot_sub += len(rep['stray_subfolders'])
        tot_reclaim += rep['reclaimable_bytes']
        # Include folder in summary if it has issues OR if user specifically audited this one console
        if target_con != 'all' or rep['duplicates'] or rep['wrong_files'] or rep['stray_subfolders']:
            reports.append({
                'console': ck,
                'console_name': rep['console_name'],
                'folder': rep['folder'],
                'valid_games_count': rep['valid_games_count'],
                'duplicates': [
                    {'name': d['name'], 'keeper': d['keeper'], 'size_human': _format_bytes_human(d['size'])}
                    for d in rep['duplicates'][:30]
                ],
                'wrong_files': [
                    {'name': w['name'], 'reason': w['reason'], 'detected_console': w['detected_console'], 'size_human': _format_bytes_human(w['size'])}
                    for w in rep['wrong_files'][:30]
                ],
                'stray_subfolders': [
                    {'name': s['name'], 'file_count': s['file_count'], 'sample_files': s['sample_files'], 'size_human': _format_bytes_human(s['size'])}
                    for s in rep['stray_subfolders'][:20]
                ],
            })

    return {
        'console': target_con,
        'folders_audited': len(keys_to_audit),
        'folders_with_issues': len([r for r in reports if r['duplicates'] or r['wrong_files'] or r['stray_subfolders']]),
        'total_duplicates': tot_dups,
        'total_wrong_files': tot_wrong,
        'total_stray_subfolders': tot_sub,
        'reclaimable_bytes': tot_reclaim,
        'reclaimable_human': _format_bytes_human(tot_reclaim),
        'reports': reports[:30],
    }


def _cleanup_console_folders_core(
    console='all',
    remove_duplicates=True,
    remove_wrong_files=True,
    relocate_misplaced=True,
    flatten_subfolders=True,
    dry_run=False,
    cancel_event=None,
    progress_cb=None,
):
    """Clean up duplicates, wrong/misplaced files, and stray subfolders in one or all Salvia console folders."""
    target_con = resolve_ai_console_key(console or 'all')
    if target_con != 'all' and target_con not in CONSOLE_CONFIG:
        return {'error': f'Unknown console key "{console}". Call list_supported_consoles for valid keys.'}
    if target_con in ('xbox360', 'xbox_og'):
        return {'error': f'{CONSOLE_CONFIG[target_con]["name"]} uses structured game folders; run folder cleanup on Salvia ROM consoles.'}

    keys_to_clean = (
        [k for k, c in CONSOLE_CONFIG.items() if c.get('group') == 'salvia']
        if target_con == 'all'
        else [target_con]
    )
    protected_children = _get_protected_child_names_map()
    settings = get_target_settings()
    strip_su = settings.get('txbm', {}).get('strip_system_update', True)

    dups_removed = []
    wrong_removed = []
    relocated = []
    extracted_in_place = []
    flattened_subs = []
    errors = []
    freed_bytes = 0

    for ck in keys_to_clean:
        if cancel_event and cancel_event.is_set():
            raise InterruptedError('Cancelled by user')

        folder_dir, _ = resolve_console_download_dir(ck, ck, auto_sort_all=False)
        if not os.path.isdir(folder_dir):
            continue
        rel_folder = CONSOLE_CONFIG[ck]['folder'].replace('\\', '/').strip('/').lower()
        skip_names = protected_children.get(rel_folder)

        rep = x360.audit_salvia_console_folder(folder_dir, ck, CONSOLE_CONFIG, protected_child_names=skip_names)
        if not (rep['stray_subfolders'] or rep['wrong_files'] or rep['duplicates']):
            continue

        if progress_cb:
            progress_cb(f"Cleaning {CONSOLE_CONFIG[ck]['name']} folder...")

        # Step 1: Flatten stray game subfolders inside this Salvia console folder
        if flatten_subfolders and rep['stray_subfolders']:
            cfg_ck = CONSOLE_CONFIG[ck]
            readable_ck = [e.lower() for e in cfg_ck.get('readable_extensions', cfg_ck.get('extensions', []))]
            for sub in rep['stray_subfolders']:
                sub_path = sub['path']
                if dry_run:
                    flattened_subs.append({'console': ck, 'folder': sub['name'], 'action': 'would_flatten'})
                    continue
                try:
                    sub_files = [
                        os.path.join(r, fn)
                        for r, _, fns in os.walk(sub_path) for fn in fns
                        if not fn.endswith('.part') and not x360._is_ignorable_dotfile(fn)
                    ]
                    valid_direct = [sf for sf in sub_files if any(os.path.basename(sf).lower().endswith(e) for e in readable_ck)]
                    archives_in_sub = [sf for sf in sub_files if sf not in valid_direct and sf.lower().endswith(x360.ARCHIVE_EXTENSIONS)]

                    moved_count = 0
                    if valid_direct:
                        placed = x360._flatten_files_to_dir(
                            valid_direct, folder_dir, source_root=sub_path, archive_stem=sub['name'],
                            move_fn=lambda s, d: x360.safe_move_file(s, d, cancel_event=cancel_event),
                        )
                        moved_count += len(placed)
                    for af in archives_in_sub:
                        proc_af = x360.process_downloaded_file(
                            af, ck, CONSOLE_CONFIG, folder_dir,
                            xbox_content_dir=get_xbox_content_dir(),
                            xbox_og_dir=get_xbox_og_dir(),
                            xbox360_games_dir=get_xbox360_games_dir(),
                            strip_system_update=strip_su,
                            delete_on_invalid=False,
                            cancel_event=cancel_event,
                        )
                        moved_count += len(proc_af['kept_paths'])

                    # Remove the stray subfolder if we flattened files out or it only contained junk
                    remaining = [
                        os.path.join(r, fn)
                        for r, _, fns in os.walk(sub_path) for fn in fns
                        if not x360._is_ignorable_dotfile(fn)
                    ]
                    rem_bytes = sum(os.path.getsize(rf) for rf in remaining if os.path.isfile(rf))
                    if remove_wrong_files or not remaining:
                        shutil.rmtree(sub_path, ignore_errors=True)
                        freed_bytes += rem_bytes
                    flattened_subs.append({
                        'console': ck, 'folder': sub['name'],
                        'files_flattened': moved_count, 'junk_removed': len(remaining) if remove_wrong_files else 0,
                    })
                except Exception as exc:
                    errors.append({'console': ck, 'item': sub['name'], 'error': str(exc)})

            # Re-audit now that flattened files are sitting at the top level!
            if not dry_run:
                rep = x360.audit_salvia_console_folder(folder_dir, ck, CONSOLE_CONFIG, protected_child_names=skip_names)

        # Step 2: Handle wrong/unreadable files (extract if archive for THIS core, relocate if other console, or delete)
        for wf in rep['wrong_files']:
            wpath = wf['path']
            wname = wf['name']
            if not os.path.isfile(wpath):
                continue
            try:
                # 2a. If it's an archive (e.g. .zip inside psx/) check if it actually contains playable files for THIS core
                if wname.lower().endswith(x360.ARCHIVE_EXTENSIONS):
                    det_k, det_reason = x360.detect_console_deep(
                        wpath, CONSOLE_CONFIG, item_title=os.path.splitext(wname)[0], archive_filename=wname,
                        cancel_event=cancel_event, max_depth=3,
                    )
                    if det_k == ck:
                        if dry_run:
                            extracted_in_place.append({'console': ck, 'file': wname, 'action': 'would_extract_flat'})
                            continue
                        proc_in = x360.process_downloaded_file(
                            wpath, ck, CONSOLE_CONFIG, folder_dir,
                            xbox_content_dir=get_xbox_content_dir(),
                            xbox_og_dir=get_xbox_og_dir(),
                            xbox360_games_dir=get_xbox360_games_dir(),
                            strip_system_update=strip_su,
                            delete_on_invalid=False,
                            cancel_event=cancel_event,
                        )
                        if proc_in['kept_paths']:
                            extracted_in_place.append({'console': ck, 'file': wname, 'extracted_count': len(proc_in['kept_paths'])})
                            continue
                    elif relocate_misplaced and det_k and det_k in CONSOLE_CONFIG and det_k != ck:
                        if dry_run:
                            relocated.append({'from': ck, 'to': det_k, 'file': wname, 'reason': det_reason, 'action': 'would_relocate'})
                            continue
                        target_dir, _ = resolve_console_download_dir(det_k, det_k, filename=wname, auto_sort_all=False)
                        os.makedirs(target_dir, exist_ok=True)
                        proc_mv = x360.process_downloaded_file(
                            wpath, det_k, CONSOLE_CONFIG, target_dir,
                            xbox_content_dir=get_xbox_content_dir(),
                            xbox_og_dir=get_xbox_og_dir(),
                            xbox360_games_dir=get_xbox360_games_dir(),
                            strip_system_update=strip_su,
                            delete_on_invalid=False,
                            cancel_event=cancel_event,
                        )
                        if proc_mv['kept_paths']:
                            relocated.append({'from': ck, 'to': det_k, 'file': wname, 'reason': det_reason})
                            continue

                # 2b. Relocate misplaced non-archive game belonging to a different console
                if relocate_misplaced:
                    other_con = wf.get('detected_console')
                    if not other_con:
                        other_con, _ = x360.detect_console_deep(
                            wpath, CONSOLE_CONFIG, item_title=os.path.splitext(wname)[0], archive_filename=wname,
                            cancel_event=cancel_event, max_depth=2,
                        )
                    if other_con and other_con in CONSOLE_CONFIG and other_con != ck:
                        if dry_run:
                            relocated.append({'from': ck, 'to': other_con, 'file': wname, 'action': 'would_relocate'})
                            continue
                        target_dir, _ = resolve_console_download_dir(other_con, other_con, filename=wname, auto_sort_all=False)
                        os.makedirs(target_dir, exist_ok=True)
                        proc_mv = x360.process_downloaded_file(
                            wpath, other_con, CONSOLE_CONFIG, target_dir,
                            xbox_content_dir=get_xbox_content_dir(),
                            xbox_og_dir=get_xbox_og_dir(),
                            xbox360_games_dir=get_xbox360_games_dir(),
                            strip_system_update=strip_su,
                            delete_on_invalid=False,
                            cancel_event=cancel_event,
                        )
                        if proc_mv['kept_paths']:
                            relocated.append({'from': ck, 'to': other_con, 'file': wname})
                            continue

                # 2c. Remove truly invalid / unreadable / junk file
                if remove_wrong_files:
                    if dry_run:
                        wrong_removed.append({'console': ck, 'file': wname, 'reason': wf['reason'], 'action': 'would_delete'})
                        freed_bytes += wf['size']
                    else:
                        sz = os.path.getsize(wpath)
                        os.remove(wpath)
                        freed_bytes += sz
                        wrong_removed.append({'console': ck, 'file': wname, 'reason': wf['reason'], 'size_human': _format_bytes_human(sz)})
            except Exception as exc:
                errors.append({'console': ck, 'item': wname, 'error': str(exc)})

        # Step 3: Re-audit and remove duplicate copies (keeping best format/region keeper)
        if remove_duplicates:
            if not dry_run and extracted_in_place:
                rep = x360.audit_salvia_console_folder(folder_dir, ck, CONSOLE_CONFIG, protected_child_names=skip_names)
            # Track files belonging to keepers so we never touch a shared track
            keeper_names_low = {d['keeper'].lower() for d in rep['duplicates']}
            for dup in rep['duplicates']:
                if dry_run:
                    dups_removed.append({'console': ck, 'file': dup['name'], 'kept': dup['keeper'], 'size_human': _format_bytes_human(dup['size'])})
                    freed_bytes += dup['size']
                    continue
                try:
                    removed_sz = 0
                    for dp in dup['paths']:
                        if os.path.basename(dp).lower() in keeper_names_low:
                            continue
                        if os.path.isfile(dp):
                            removed_sz += os.path.getsize(dp)
                            os.remove(dp)
                    freed_bytes += removed_sz
                    dups_removed.append({'console': ck, 'file': dup['name'], 'kept': dup['keeper'], 'size_human': _format_bytes_human(removed_sz)})
                except Exception as exc:
                    errors.append({'console': ck, 'item': dup['name'], 'error': str(exc)})

    return {
        'dry_run': bool(dry_run),
        'console': target_con,
        'duplicates_removed': len(dups_removed),
        'wrong_removed': len(wrong_removed),
        'relocated': len(relocated),
        'extracted_in_place': len(extracted_in_place),
        'subfolders_flattened': len(flattened_subs),
        'error_count': len(errors),
        'freed_bytes': freed_bytes,
        'freed_human': _format_bytes_human(freed_bytes),
        'details': {
            'duplicates': dups_removed[:40],
            'wrong_files': wrong_removed[:40],
            'relocated': relocated[:30],
            'extracted': extracted_in_place[:20],
            'flattened': flattened_subs[:20],
            'errors': errors[:20],
        },
    }


# ---- Pre-Download Filename & Type Guard (prevents AI from queuing wrong consoles or junk archives) ----

_JUNK_FILE_EXTENSIONS = (
    '.mp3', '.flac', '.ogg', '.wav', '.m4a', '.aac', '.wma',
    '.mp4', '.mkv', '.avi', '.mov', '.wmv', '.webm',
    '.pdf', '.epub', '.cbz', '.cbr', '.djvu', '.doc', '.docx',
    '.jpg', '.jpeg', '.png', '.gif', '.bmp', '.webp', '.tif', '.tiff', '.svg',
    '.txt', '.nfo', '.md', '.rtf', '.html', '.htm', '.css', '.js', '.url',
    '.xml', '.json', '.sqlite', '.torrent', '.sfv', '.md5', '.sha1', '.sha256', '.par2',
    '.dmg', '.pkg', '.apk', '.msi', '.deb', '.rpm', '.appimage',
)

_UNSUPPORTED_SYSTEM_EXTENSIONS = (
    '.nds', '.dsi', '.3ds', '.3dsx', '.cia', '.nsp', '.xci', '.nsz', '.xcz',
    '.rvz', '.wbfs', '.gcz', '.wad.wad', '.cso', '.vpk', '.pkg', '.ps3', '.wux', '.wud',
)

_FOREIGN_CONSOLE_TAG_RE = re.compile(
    r'(?:\(|\[|\b)(?:ps2|ps3|ps4|ps5|psp|ps\s*vita|vita|gamecube|ngc|wii\s*u|wii|nds|nintendo\s*ds|'
    r'3ds|nintendo\s*3ds|switch|dreamcast|saturn|pc\s*game|windows|mac\s*os|android|ios)(?:\)|\]|\b)',
    re.IGNORECASE,
)

_NON_GAME_FILENAME_RE = re.compile(
    r'\b(?:soundtrack|ost|manual|magazine|artbook|strategy\s*guide|box\s*art|boxart|'
    r'cover\s*art|screenshots?|commercials?|trailer|bios|firmware|cheats?\s*pack)\b',
    re.IGNORECASE,
)


def _check_file_compatibility_pre_download(filename, target_console, pack_title=''):
    """Validate a candidate filename & extension BEFORE downloading for `target_console`.
    Returns `(is_compatible: bool, reason: str)`.
    """
    fname = os.path.basename(str(filename or '').replace('\\', '/')).strip()
    low = fname.lower()
    if not low:
        return False, 'Empty filename'

    if any(low.endswith(s) for s in METADATA_SUFFIXES) or any(low.endswith(e) for e in _JUNK_FILE_EXTENSIONS):
        return False, 'Non-game media/document/metadata file'

    if any(low.endswith(e) for e in _UNSUPPORTED_SYSTEM_EXTENSIONS):
        return False, 'Unsupported console format (not playable on Xbox 360 or Salvia)'

    if target_console and target_console != 'all' and target_console in CONSOLE_CONFIG:
        cfg = CONSOLE_CONFIG[target_console]
        readable = [e.lower() for e in cfg.get('readable_extensions', cfg.get('extensions', []))]
        allowed_outer = set(readable) | {'.zip', '.7z', '.rar', '.gz'}
        if not any(low.endswith(ext) for ext in allowed_outer):
            return False, f'Extension not valid for {cfg["name"]} (expected {", ".join(readable[:6])})'

        # Check double extensions inside archives (e.g. "Game.v64.zip", "Game.gba.zip", "Game.nds.zip")
        for arch_ext in ('.zip', '.7z', '.rar', '.gz'):
            if low.endswith(arch_ext):
                inner_stem = low[:-len(arch_ext)]
                if '.' in inner_stem:
                    inner_ext = '.' + inner_stem.rsplit('.', 1)[-1]
                    if inner_ext == '.v64' and target_console == 'n64':
                        return False, 'Contains .v64 ROM (N64 core only reads .z64/.n64)'
                    if inner_ext in _UNSUPPORTED_SYSTEM_EXTENSIONS or inner_ext in _JUNK_FILE_EXTENSIONS:
                        return False, f'Archive wraps unsupported {inner_ext} file'
                    # Check if inner_ext uniquely belongs to a DIFFERENT console
                    owner = UNIQUE_CONSOLE_EXTENSIONS.get(inner_ext)
                    if owner and owner != target_console:
                        return False, f'Archive wraps a {CONSOLE_CONFIG[owner]["name"]} ({inner_ext}) file, not {cfg["name"]}'
                break

        # Check foreign console tags in filename (e.g. "(PS2)" or "(GBA)" when targeting N64)
        if _FOREIGN_CONSOLE_TAG_RE.search(fname):
            return False, 'Filename indicates a console not supported by this target'
        ctx_hits = x360.detect_console_from_context(fname)
        compatible_siblings = {
            ('fbneo_megadrive', 'megadrive'), ('megadrive', 'fbneo_megadrive'),
            ('arcade', 'mame2003'), ('mame2003', 'arcade'),
            ('msx', 'msx2'), ('msx2', 'msx'),
            ('ngp', 'ngp_beetle'), ('ngp_beetle', 'ngp'),
            ('pce', 'pce_cd'), ('pce', 'pcfx'),
            ('amiga500', 'amiga1200'), ('amiga1200', 'amiga500'), ('amiga500', 'amigacd32'),
        }
        if ctx_hits and target_console not in ctx_hits:
            if not any((target_console, h) in compatible_siblings for h in ctx_hits):
                other_name = CONSOLE_CONFIG.get(ctx_hits[0], {}).get('name', ctx_hits[0])
                return False, f'Filename appears to be for {other_name}, not {cfg["name"]}'

    if _NON_GAME_FILENAME_RE.search(fname) and not (pack_title and 'soundtrack' in pack_title.lower() and False):
        return False, 'Appears to be a soundtrack, manual, BIOS, or non-game extra'

    return True, 'ok'


def _delete_unsorted_files_core(filenames, folders=None):
    """Safely delete specific unwanted/wrong-type files strictly inside Downloads, LargeFiles, or Other."""
    wanted_folders = list(folders) if folders else ['downloads', 'large_files']
    target_names = {os.path.basename(str(fn).replace('\\', '/')).strip().lower() for fn in (filenames or []) if str(fn).strip()}
    if not target_names:
        return {'error': 'Provide at least one filename to delete.'}

    folder_map = {
        'downloads': get_unspecified_downloads_dir(),
        'large_files': get_large_files_dir(),
        'other': os.path.join(BASE_DOWNLOAD_DIR, 'other'),
    }
    deleted = []
    not_found = []
    freed = 0
    matched_names = set()

    for fkey in wanted_folders:
        fdir = folder_map.get(fkey)
        if not fdir or not os.path.isdir(fdir):
            continue
        fdir_abs = os.path.abspath(fdir)
        for entry in list(os.listdir(fdir_abs)):
            if entry.lower() not in target_names:
                continue
            full = os.path.abspath(os.path.join(fdir_abs, entry))
            if not x360.is_within_dir(full, fdir_abs, allow_equal=False):
                continue
            try:
                if os.path.isfile(full):
                    sz = os.path.getsize(full)
                    os.remove(full)
                elif os.path.isdir(full):
                    sz = sum(os.path.getsize(os.path.join(r, fn)) for r, _, fns in os.walk(full) for fn in fns)
                    shutil.rmtree(full)
                else:
                    continue
                freed += sz
                matched_names.add(entry.lower())
                deleted.append({'name': entry, 'folder': fkey, 'size_human': _format_bytes_human(sz)})
            except OSError:
                continue

    for req in target_names:
        if req not in matched_names:
            not_found.append(req)

    return {
        'deleted_count': len(deleted),
        'freed_bytes': freed,
        'freed_human': _format_bytes_human(freed),
        'deleted': deleted,
        'not_found': not_found,
    }


def _build_ai_tool_handlers(auth_config):
    """Create the tool-handler dictionary wired to 360Central's live search, library, download, sort, and folder-cleanup APIs."""
    ia_session = build_ia_session(auth_config)

    _NON_GAME_PACK_TERMS = (
        'soundtrack', ' ost ', '(ost)', 'manual', 'magazines', 'magazine',
        'strategy guide', 'box art', 'boxart', 'cover art', 'screenshots',
        'commercials', 'videos', 'trailer', 'firmware', 'bios pack',
    )

    def _h_list_consoles(_args, _ctx):
        return {
            'consoles': [
                {
                    'key': k,
                    'name': cfg['name'],
                    'group': cfg['group'],
                    'folder': cfg['folder'],
                    'readable_extensions': cfg.get('readable_extensions', cfg.get('extensions', [])),
                }
                for k, cfg in CONSOLE_CONFIG.items()
            ]
        }

    def _h_library_summary(args, _ctx):
        snap = _collect_library_snapshot()
        con_filter = resolve_ai_console_key(args.get('console') or 'all')
        q = str(args.get('query') or '').strip().lower()
        by_console = {}
        matched = []
        total_bytes = 0
        for it in snap['items']:
            ck = it.get('console_key', 'other')
            by_console[ck] = by_console.get(ck, 0) + 1
            total_bytes += safe_int(it.get('total_size', 0))
            if con_filter != 'all' and ck != con_filter:
                continue
            if q and q not in it.get('title', '').lower() and q not in it.get('title_id', '').lower():
                continue
            matched.append({
                'title': it.get('title', ''),
                'console': ck,
                'size_human': _format_bytes_human(it.get('total_size', 0)),
            })
        t_info = snap.get('target') or {}
        space = t_info.get('space') or {}
        return {
            'total_items': snap['count'],
            'total_size_human': _format_bytes_human(total_bytes),
            'by_console': by_console,
            'target_path': t_info.get('path', ''),
            'free_space_human': _format_bytes_human(space.get('free', 0)) if space.get('free') else 'unknown',
            'matching_count': len(matched),
            'sample_titles': matched[:40],
        }

    def _h_search_archive(args, _ctx):
        query = str(args.get('query') or '').strip()
        keywords = args.get('keywords')
        keyword_mode = str(args.get('keyword_mode') or 'any').strip().lower()
        exclude_keywords = args.get('exclude_keywords')
        sort_by = str(args.get('sort_by') or 'downloads').strip().lower()
        console = resolve_ai_console_key(args.get('console') or 'all')
        if console != 'all' and console not in CONSOLE_CONFIG:
            return {'error': f'Unknown console key "{console}". Call list_supported_consoles first.'}
        search_type = str(args.get('search_type') or 'all').strip().lower()
        if search_type not in ('all', 'games', 'packs', 'dlc', 'compat', 'tu', 'addons'):
            search_type = 'all'
        page = max(1, safe_int(args.get('page', 1), 1))
        limit = min(25, max(1, safe_int(args.get('limit', 15), 15)))
        res, status = run_ia_search(
            query,
            console=console,
            search_type=search_type,
            page=page,
            limit=limit,
            ia_session=ia_session,
            keywords=keywords,
            keyword_mode=keyword_mode,
            exclude_keywords=exclude_keywords,
            sort_by=sort_by,
        )
        if status != 200:
            return res
        q_and_kws = f"{query} {' '.join(keywords) if isinstance(keywords, list) else (keywords or '')}".lower()
        wants_non_game = any(t in q_and_kws for t in ('soundtrack', 'ost', 'manual', 'magazine', 'guide', 'artbook'))
        compact = []
        for it in res.get('items', []):
            if not wants_non_game:
                t_low = f" {it.get('title', '').lower()} {it.get('description', '').lower()} "
                if any(ng in t_low for ng in _NON_GAME_PACK_TERMS):
                    continue
            compact.append({
                'identifier': it['identifier'],
                'title': it['title'],
                'description': it.get('description', ''),
                'creator': it.get('creator', ''),
                'size': it['size'],
                'size_human': _format_bytes_human(it['size']),
                'downloads': it['downloads'],
                'file_count': it['file_count'],
                'is_pack': it['is_pack'],
            })
        return {'total': res.get('total', 0), 'page': page, 'sort_by': sort_by, 'items': compact}

    def _h_inspect_files(args, _ctx):
        identifier = str(args.get('identifier') or '').strip()
        if not identifier:
            return {'error': 'identifier is required'}
        console = resolve_ai_console_key(args.get('console') or 'all')
        filter_q = str(args.get('filter_q') or '').strip().lower()
        raw_kws = args.get('keywords') or []
        if isinstance(raw_kws, str):
            raw_kws = [k.strip() for k in re.split(r'[,;]+', raw_kws) if k.strip()]
        kws_low = [str(k).strip().lower() for k in raw_kws if str(k).strip()]
        raw_ex = args.get('exclude_keywords') or []
        if isinstance(raw_ex, str):
            raw_ex = [k.strip() for k in re.split(r'[,;]+', raw_ex) if k.strip()]
        ex_low = [str(k).strip().lower() for k in raw_ex if str(k).strip()]
        browse_packs = bool(args.get('browse_packs', False))
        prefer_region = str(args.get('prefer_region') or 'USA').strip()
        one_per_game = bool(args.get('one_per_game', bool(kws_low)))
        limit = min(100, max(1, safe_int(args.get('limit', 40), 40)))

        item = ia_session.get_item(identifier)
        if not getattr(item, 'exists', True):
            return {'error': f'Item "{identifier}" not found on Internet Archive.'}
        raw_files = item.files if isinstance(item.files, list) else []
        meta = getattr(item, 'metadata', {}) or {}
        title = normalize_str(meta.get('title'), identifier)
        desc = strip_html(normalize_str(meta.get('description'), ''))[:220]
        restricted = bool(meta.get('access-restricted-item')) or any(
            str(f.get('private', '')).lower() == 'true' for f in raw_files
        )
        matched = []
        browsable_packs = []
        total_bytes = 0
        for f in raw_files:
            name = f.get('name', '')
            if not name or f.get('source') == 'metadata' or any(name.lower().endswith(s) for s in METADATA_SUFFIXES):
                continue
            ext, matched_cons = match_file_extension(name, console=console)
            if not matched_cons:
                continue
            sz = safe_int(f.get('size', 0))
            can_browse = is_browsable_ia_archive(name)
            if can_browse:
                browsable_packs.append({'archive': name, 'size': sz, 'size_human': _format_bytes_human(sz)})
            name_low = name.lower()
            if filter_q and not _keyword_matches_filename(filter_q, name_low):
                continue
            if kws_low and not _any_keyword_matches(kws_low, name_low):
                continue
            if ex_low and any(ex in name_low for ex in ex_low):
                continue
            total_bytes += sz
            base_name = os.path.basename(name.replace('\\', '/'))
            is_compat, compat_note = _check_file_compatibility_pre_download(name, console, pack_title=title)
            entry_obj = {
                'name': name,
                'display_title': x360._strip_rom_extension(base_name),
                'size': sz,
                'size_human': _format_bytes_human(sz),
                'ext': ext,
                'browsable_pack': can_browse,
                'compatible': is_compat,
            }
            if not is_compat and compat_note:
                entry_obj['compatibility_note'] = compat_note
            matched.append(entry_obj)

        if one_per_game and matched:
            matched = _dedupe_best_one_per_game(matched, prefer_region=prefer_region, console=console, key_field='name')

        # Auto-peek inside large browsable packs if explicitly requested OR if a game filter had 0 top-level matches
        inner_matches = []
        browsable_packs.sort(key=lambda x: -x['size'])
        should_peek = browse_packs or ((filter_q or kws_low) and len(matched) == 0 and len(browsable_packs) > 0)
        if should_peek and browsable_packs:
            packs_to_peek = [p for p in browsable_packs if p['size'] >= 5 * 1024 * 1024][:2] or browsable_packs[:1]
            for pk in packs_to_peek:
                raw_inner = fetch_ia_archive_entries(identifier, pk['archive'], ia_session=ia_session)
                if not raw_inner.get('supported'):
                    continue
                filt = filter_ia_archive_entries(
                    raw_inner['entries'],
                    console=console,
                    filter_q=filter_q,
                    keywords=kws_low,
                    exclude_keywords=ex_low,
                    game_only=True,
                    limit=limit,
                    one_per_game=one_per_game,
                    prefer_region=prefer_region,
                )
                for inf in filt['files']:
                    is_compat, compat_note = _check_file_compatibility_pre_download(inf['name'], console, pack_title=title)
                    in_obj = {
                        'name': inf['name'],
                        'display_title': x360._strip_rom_extension(inf['display_name']),
                        'inside_archive': pk['archive'],
                        'size': inf['size'],
                        'size_human': _format_bytes_human(inf['size']),
                        'ext': inf['extension'],
                        'compatible': is_compat,
                    }
                    if not is_compat and compat_note:
                        in_obj['compatibility_note'] = compat_note
                    inner_matches.append(in_obj)

        matched.sort(key=lambda x: (not x['compatible'], -_score_rom_quality(x['name'], prefer_region, console), x['name'].lower()))
        inner_matches.sort(key=lambda x: (not x['compatible'], -_score_rom_quality(x['name'], prefer_region, console), x['name'].lower()))
        combined_files = (inner_matches + matched)[:limit] if (should_peek and inner_matches and len(matched) == 0) else matched[:limit]
        con_readable = CONSOLE_CONFIG[console].get('readable_extensions', []) if console in CONSOLE_CONFIG else []
        out = {
            'identifier': identifier,
            'pack_title': title,
            'description': desc,
            'restricted': restricted,
            'console': console,
            'console_readable_extensions': con_readable,
            'total_item_files': len(raw_files),
            'matched_count': len(matched) if len(matched) > 0 else len(inner_matches),
            'compatible_count': sum(1 for x in (matched or inner_matches) if x['compatible']),
            'total_size_human': _format_bytes_human(total_bytes),
            'browsable_packs': browsable_packs[:10],
            'files': combined_files,
        }
        if inner_matches:
            out['inner_pack_matches'] = len(inner_matches)
            if len(matched) > 0:
                out['inner_pack_files'] = inner_matches[:limit]
        return out

    def _h_browse_archive_pack(args, _ctx):
        identifier = str(args.get('identifier') or '').strip()
        archive = str(args.get('archive') or '').strip()
        if not identifier or not archive:
            return {'error': 'Both identifier and archive filename are required.'}
        console = resolve_ai_console_key(args.get('console') or 'all')
        filter_q = str(args.get('filter_q') or '').strip().lower()
        raw_kws = args.get('keywords') or []
        if isinstance(raw_kws, str):
            raw_kws = [k.strip() for k in re.split(r'[,;]+', raw_kws) if k.strip()]
        kws_low = [str(k).strip().lower() for k in raw_kws if str(k).strip()]
        raw_ex = args.get('exclude_keywords') or []
        if isinstance(raw_ex, str):
            raw_ex = [k.strip() for k in re.split(r'[,;]+', raw_ex) if k.strip()]
        ex_low = [str(k).strip().lower() for k in raw_ex if str(k).strip()]
        page = max(1, safe_int(args.get('page', 1), 1))
        compact = bool(args.get('compact', False))
        prefer_region = str(args.get('prefer_region') or 'USA').strip()
        one_per_game = bool(args.get('one_per_game', compact or bool(kws_low)))
        default_limit = 250 if compact else 60
        max_limit = 300 if compact else 150
        limit = min(max_limit, max(1, safe_int(args.get('limit', default_limit), default_limit)))

        raw = fetch_ia_archive_entries(identifier, archive, ia_session=ia_session)
        if not raw.get('supported'):
            return {
                'identifier': identifier,
                'archive': archive,
                'supported': False,
                'restricted': bool(raw.get('restricted')),
                'error': raw.get('error') or 'Archive contents cannot be browsed remotely on Internet Archive.',
                'total_entries': 0,
                'matched_count': 0,
                'page': 1,
                'total_pages': 1,
                'has_more': False,
                'files': [],
            }

        filt = filter_ia_archive_entries(
            raw['entries'],
            console=console,
            filter_q=filter_q,
            keywords=kws_low,
            exclude_keywords=ex_low,
            game_only=True,
            limit=limit,
            page=page,
            one_per_game=one_per_game,
            prefer_region=prefer_region,
        )
        con_readable = CONSOLE_CONFIG[console].get('readable_extensions', []) if console in CONSOLE_CONFIG else []
        archive_prefix = f"{archive.strip('/')}/"

        if compact:
            compact_lines = []
            compat_count = 0
            total_matched_bytes = 0
            for inf in filt['files']:
                is_compat, _ = _check_file_compatibility_pre_download(inf['name'], console, pack_title=archive)
                if is_compat:
                    compat_count += 1
                total_matched_bytes += inf['size']
                sz_str = _format_bytes_human(inf['size']) if inf['size'] > 0 else '?'
                tag = '' if is_compat else ' [incompatible]'
                compact_lines.append(f"{inf['inner_path']} [{sz_str}]{tag}")
            return {
                'identifier': identifier,
                'archive': archive,
                'archive_prefix': archive_prefix,
                'supported': True,
                'compact': True,
                'console': console,
                'console_readable_extensions': con_readable,
                'total_entries': filt['total_entries'],
                'matched_count': filt['matched_count'],
                'compatible_count': compat_count,
                'page': filt['page'],
                'total_pages': filt['total_pages'],
                'has_more': filt['has_more'],
                'showing_range': filt['showing_range'],
                'shown_size_human': _format_bytes_human(total_matched_bytes),
                'usage_note': f'Prefix any inner path below with "{archive_prefix}" when passing `filename` to `queue_downloads`.',
                'files': compact_lines,
            }

        enriched = []
        total_matched_bytes = 0
        for inf in filt['files']:
            is_compat, compat_note = _check_file_compatibility_pre_download(inf['name'], console, pack_title=archive)
            total_matched_bytes += inf['size']
            entry_obj = {
                'name': inf['name'],
                'inner_path': inf['inner_path'],
                'display_title': x360._strip_rom_extension(inf['display_name']),
                'size': inf['size'],
                'size_human': _format_bytes_human(inf['size']),
                'ext': inf['extension'],
                'compatible': is_compat,
            }
            if not is_compat and compat_note:
                entry_obj['compatibility_note'] = compat_note
            enriched.append(entry_obj)
        enriched.sort(key=lambda x: (not x['compatible'], x['inner_path'].lower()))
        return {
            'identifier': identifier,
            'archive': archive,
            'archive_prefix': archive_prefix,
            'supported': True,
            'compact': False,
            'console': console,
            'console_readable_extensions': con_readable,
            'total_entries': filt['total_entries'],
            'matched_count': filt['matched_count'],
            'compatible_count': sum(1 for x in enriched if x['compatible']),
            'page': filt['page'],
            'total_pages': filt['total_pages'],
            'has_more': filt['has_more'],
            'showing_range': filt['showing_range'],
            'truncated': filt['truncated'],
            'shown_size_human': _format_bytes_human(total_matched_bytes),
            'files': enriched,
        }

    def _h_find_specific_games(args, run_ctx):
        """Precision game finder: locates ONLY the exact requested titles across Internet Archive ROM packs
        (including opening browsable `.zip` packs via IA View Contents) and targeted individual-item fallback,
        picks the single cleanest region/format copy per title (plus companion discs), skips already-installed
        titles, stashes the plan under `plan_id`, and optionally queues downloads immediately."""
        console = resolve_ai_console_key(args.get('console') or '')
        if console not in CONSOLE_CONFIG:
            return {'error': f'Unknown console key "{console}". Valid examples: n64, ps1, gba, snes, nes, xbox360, xbox_og.'}

        raw_titles = args.get('titles') or []
        if isinstance(raw_titles, str):
            raw_titles = [t.strip() for t in re.split(r'[\n,;]+', raw_titles) if t.strip()]
        req_titles = []
        seen_req = set()
        for t in raw_titles:
            clean_t = str(t or '').strip()
            nt = _normalize_match_text(clean_t)
            if clean_t and nt and nt not in seen_req:
                seen_req.add(nt)
                req_titles.append(clean_t)
        req_titles = req_titles[:60]
        if not req_titles:
            return {'error': 'Provide a non-empty list of specific game `titles` to find.'}

        prefer_region = str(args.get('prefer_region') or 'USA').strip()
        skip_installed = bool(args.get('skip_installed', True))
        auto_queue = bool(args.get('auto_queue', False))
        cancel_ev = run_ctx.get('cancel_event')
        is_guest = not bool(auth_config)

        # Phase 0: Check already-installed games for this console
        already_installed = []
        pending_titles = []
        installed_titles = []
        if skip_installed:
            snap = _collect_library_snapshot()
            for it in snap['items']:
                if it.get('console_key') == console:
                    installed_titles.append(it.get('title', '') or it.get('filename', ''))
        for req_t in req_titles:
            found_inst = None
            for inst_t in installed_titles:
                if _score_title_match(req_t, inst_t, prefer_region=prefer_region, console=console) is not None:
                    found_inst = inst_t
                    break
            if found_inst:
                already_installed.append({'requested': req_t, 'installed_title': found_inst})
            else:
                pending_titles.append(req_t)

        # Best match state per requested title: title -> (score, candidate_dict, companion_list)
        best_matches = {}
        HIGH_CONF_SCORE = 230
        scanned_items = set()
        packs_checked = 0
        skipped_restricted = 0

        def _is_multi_game_pack_zip(fname, sz):
            low = str(fname or '').lower()
            if not low.endswith('.zip'):
                return False
            if any(bad in low for bad in _SKIP_PACK_ARCHIVE_TERMS):
                return False
            if sz >= 120 * 1024 * 1024:
                return True
            base_low = os.path.basename(low.replace('\\', '/'))
            con_terms = [t.lower() for t in CONSOLE_CONFIG.get(console, {}).get('search_terms', [])]
            con_folder = CONSOLE_CONFIG.get(console, {}).get('folder', '').lower()
            if sz >= 25 * 1024 * 1024 and (
                any(h in base_low for h in _PACK_ZIP_HINTS)
                or any(ct in base_low for ct in con_terms)
                or (con_folder and base_low in (f'{con_folder}.zip', f'{console}.zip'))
            ):
                return True
            return False

        def _extract_item_candidates(ident, pack_title):
            """Yield playable candidate dicts from an IA item (top-level files + browsable multi-game `.zip` packs)."""
            nonlocal skipped_restricted
            ia_item = ia_session.get_item(ident)
            if not getattr(ia_item, 'exists', True):
                return [], False
            meta = getattr(ia_item, 'metadata', {}) or {}
            raw_files = ia_item.files if isinstance(ia_item.files, list) else []
            restricted = bool(meta.get('access-restricted-item')) or any(
                str(f.get('private', '')).lower() == 'true' for f in raw_files
            )
            if restricted and is_guest:
                skipped_restricted += 1
                return [], True

            resolved_title = normalize_str(meta.get('title'), pack_title or ident)
            top_playable = []
            pack_zips = []
            con_terms = [t.lower() for t in CONSOLE_CONFIG.get(console, {}).get('search_terms', [])]
            con_name_low = CONSOLE_CONFIG.get(console, {}).get('name', '').lower()
            con_folder = CONSOLE_CONFIG.get(console, {}).get('folder', '').lower()

            for f in raw_files:
                name = f.get('name', '')
                if not name or f.get('source') == 'metadata' or any(name.lower().endswith(s) for s in METADATA_SUFFIXES):
                    continue
                _, mcons = match_file_extension(name, console=console)
                if not mcons:
                    continue
                is_ok, _ = _check_file_compatibility_pre_download(name, console, pack_title=resolved_title)
                if not is_ok:
                    continue
                sz = safe_int(f.get('size', 0))
                if sz <= 0:
                    continue
                if _is_multi_game_pack_zip(name, sz):
                    n_low = name.lower()
                    # Prefer zips whose filename explicitly names the target console (for multi-console megasets)
                    matches_con_name = (
                        con_name_low in n_low
                        or any(ct in n_low for ct in con_terms)
                        or (con_folder and (f'{con_folder}.zip' in n_low or f'/{con_folder}/' in n_low))
                    )
                    pack_zips.append((matches_con_name, sz, name))
                top_playable.append({
                    'identifier': ident,
                    'filename': name,
                    'item_title': resolved_title,
                    'size': sz,
                    'inside_archive': '',
                })

            # Open multi-game .zip packs remotely:
            # - If item has few outer files (<=12), open top 3 large pack zips
            # - If item is a multi-console megaset (>12 files), ONLY open zips whose name specifically matches `console`!
            zips_to_open = []
            if pack_zips:
                pack_zips.sort(key=lambda x: (not x[0], -x[1]))
                if len(top_playable) <= 12:
                    zips_to_open = [z[2] for z in pack_zips[:3]]
                else:
                    zips_to_open = [z[2] for z in pack_zips if z[0]][:2]

            inner_candidates = []
            for pk_name in zips_to_open:
                if cancel_ev and cancel_ev.is_set():
                    raise InterruptedError('Cancelled by user')
                if run_ctx.get('emit'):
                    run_ctx['emit']('tool', f"Browsing pack {os.path.basename(pk_name)}...")
                raw_in = fetch_ia_archive_entries(ident, pk_name, ia_session=ia_session)
                if not raw_in.get('supported') or len(raw_in.get('entries', [])) <= 2:
                    continue
                for entry in raw_in['entries']:
                    dl_fn = entry['download_filename']
                    _, mcons = match_file_extension(entry['inner_path'], console=console)
                    if not mcons:
                        continue
                    ok_in, _ = _check_file_compatibility_pre_download(dl_fn, console, pack_title=resolved_title)
                    if not ok_in or entry['size'] <= 0:
                        continue
                    inner_candidates.append({
                        'identifier': ident,
                        'filename': dl_fn,
                        'item_title': resolved_title,
                        'size': entry['size'],
                        'inside_archive': pk_name,
                    })

            if inner_candidates and len(top_playable) <= 12:
                return inner_candidates, False
            return (inner_candidates + top_playable) if inner_candidates else top_playable, False

        def _match_candidates_against_titles(candidates, target_titles):
            if not candidates or not target_titles:
                return
            # Pre-group by normalized title key to collect multi-disc companions (e.g. PS1 Disc 1/2/3)
            by_norm_title = {}
            for cand in candidates:
                bn = os.path.basename(cand['filename'].replace('\\', '/'))
                nk = x360._normalize_title_key(bn)
                if nk:
                    by_norm_title.setdefault(nk, []).append(cand)

            for req_t in target_titles:
                cur = best_matches.get(req_t)
                cur_score = cur[0] if cur else -9999
                if cur_score >= HIGH_CONF_SCORE:
                    continue
                for cand in candidates:
                    sc = _score_title_match(req_t, cand['filename'], prefer_region=prefer_region, console=console)
                    if sc is None or sc <= cur_score:
                        continue
                    # Attach multi-disc companions from the same item/pack if this is Disc 1 / Disc N
                    bn = os.path.basename(cand['filename'].replace('\\', '/'))
                    disc_tag = x360._extract_disc_tag(bn)
                    companions = []
                    if disc_tag:
                        nk = x360._normalize_title_key(bn)
                        seen_discs = {disc_tag}
                        for peer in by_norm_title.get(nk, []):
                            p_bn = os.path.basename(peer['filename'].replace('\\', '/'))
                            p_disc = x360._extract_disc_tag(p_bn)
                            if p_disc and p_disc not in seen_discs:
                                # Match same region / extension family
                                if os.path.splitext(p_bn.lower())[1] == os.path.splitext(bn.lower())[1]:
                                    seen_discs.add(p_disc)
                                    companions.append(peer)
                    cur_score = sc
                    best_matches[req_t] = (sc, cand, companions)

        # Phase A: Sweep top console-specific ROM packs first (fast & finds most cartridge/1G1R games in seconds)
        if pending_titles:
            pack_candidates = []
            seen_pack_ids = set()
            con_terms = [t.lower() for t in CONSOLE_CONFIG.get(console, {}).get('search_terms', [])]
            primary_con_term = con_terms[0] if con_terms else console
            for stype, q_hint, sort_m, lim in [
                ('all', f'{primary_con_term} romset', 'downloads', 12),
                ('packs', f'{primary_con_term} 1g1r', 'relevance', 10),
                ('packs', '', 'downloads', 10),
            ]:
                if cancel_ev and cancel_ev.is_set():
                    raise InterruptedError('Cancelled by user')
                res, status = run_ia_search(q_hint, console=console, search_type=stype, sort_by=sort_m, page=1, limit=lim, ia_session=ia_session)
                if status == 200:
                    for it in res.get('items', []):
                        t_low = f" {it.get('title', '').lower()} {it.get('description', '').lower()} "
                        if any(ng in t_low for ng in _NON_GAME_PACK_TERMS):
                            continue
                        if any(bad in t_low for bad in _SKIP_PACK_ARCHIVE_TERMS):
                            continue
                        if it['identifier'] not in seen_pack_ids:
                            seen_pack_ids.add(it['identifier'])
                            pack_candidates.append(it)

            # Prioritize single-console packs whose title explicitly mentions this console
            def _pack_rank(doc):
                tl = doc.get('title', '').lower()
                is_console_specific = any(ct in tl for ct in con_terms)
                is_1g1r_or_romset = any(k in tl for k in ('1g1r', 'romset', 'no-intro', 'redump', 'usa', 'collection'))
                return (not is_console_specific, not is_1g1r_or_romset, -int(doc.get('downloads') or 0))

            pack_candidates.sort(key=_pack_rank)

            for item_doc in pack_candidates:
                if cancel_ev and cancel_ev.is_set():
                    raise InterruptedError('Cancelled by user')
                remaining_need = [t for t in pending_titles if (t not in best_matches or best_matches[t][0] < HIGH_CONF_SCORE)]
                if not remaining_need or packs_checked >= 6:
                    break
                ident = item_doc['identifier']
                if ident in scanned_items:
                    continue
                scanned_items.add(ident)
                if run_ctx.get('emit'):
                    found_so_far = len(best_matches)
                    run_ctx['emit']('tool', f"Scanning pack ({found_so_far}/{len(pending_titles)} found): {item_doc['title'][:48]}...")
                try:
                    cands, was_restricted = _extract_item_candidates(ident, item_doc['title'])
                    if was_restricted or not cands:
                        continue
                    packs_checked += 1
                    _match_candidates_against_titles(cands, remaining_need)
                except InterruptedError:
                    raise
                except Exception as exc:
                    logger.debug(f'find_specific_games skipped pack {ident}: {exc}')

        # Phase B: Targeted individual search for any titles still not found in packs
        # Match every discovered item against ALL remaining missing titles so a single newly discovered pack solves multiple games!
        still_missing = [t for t in pending_titles if t not in best_matches]
        for req_t in still_missing[:16]:
            if req_t in best_matches:
                continue
            if cancel_ev and cancel_ev.is_set():
                raise InterruptedError('Cancelled by user')
            if run_ctx.get('emit'):
                run_ctx['emit']('tool', f"Searching specifically for \"{req_t}\" ({len(best_matches)}/{len(pending_titles)} found)...")
            try:
                res, status = run_ia_search(req_t, console=console, search_type='all', sort_by='relevance', page=1, limit=6, ia_session=ia_session)
                if status != 200:
                    continue
                checked_for_title = 0
                for item_doc in res.get('items', []):
                    if checked_for_title >= 3 or (req_t in best_matches and best_matches[req_t][0] >= HIGH_CONF_SCORE):
                        break
                    t_low = f" {item_doc.get('title', '').lower()} {item_doc.get('description', '').lower()} "
                    if any(ng in t_low for ng in _NON_GAME_PACK_TERMS) or any(bad in t_low for bad in _SKIP_PACK_ARCHIVE_TERMS):
                        continue
                    ident = item_doc['identifier']
                    if ident in scanned_items:
                        continue
                    scanned_items.add(ident)
                    cands, was_restricted = _extract_item_candidates(ident, item_doc['title'])
                    if was_restricted or not cands:
                        continue
                    checked_for_title += 1
                    all_still_need = [t for t in pending_titles if (t not in best_matches or best_matches[t][0] < HIGH_CONF_SCORE)]
                    _match_candidates_against_titles(cands, all_still_need)
            except InterruptedError:
                raise
            except Exception as exc:
                logger.debug(f'find_specific_games fallback search failed for {req_t}: {exc}')

        # Assemble final exact download list (deduplicated so no file is queued twice)
        selected = []
        matched_report = []
        not_found = []
        seen_dl_keys = set()
        total_bytes = 0

        for req_t in pending_titles:
            hit = best_matches.get(req_t)
            if not hit:
                not_found.append(req_t)
                continue
            _, primary, companions = hit
            all_files_for_title = [primary] + list(companions)
            added_names = []
            title_bytes = 0
            for cand in all_files_for_title:
                dl_key = (cand['identifier'], cand['filename'])
                if dl_key in seen_dl_keys:
                    continue
                seen_dl_keys.add(dl_key)
                selected.append({
                    'identifier': cand['identifier'],
                    'filename': cand['filename'],
                    'item_title': cand['item_title'],
                    'console': console,
                    'search_console': console,
                    'target_mode': console,
                    'size': cand['size'],
                })
                total_bytes += cand['size']
                title_bytes += cand['size']
                added_names.append(os.path.basename(cand['filename'].replace('\\', '/')))
            if added_names:
                matched_report.append({
                    'requested': req_t,
                    'display_title': x360._strip_rom_extension(added_names[0]),
                    'files_count': len(added_names),
                    'identifier': primary['identifier'],
                    'pack_title': primary['item_title'],
                    'inside_archive': primary.get('inside_archive', ''),
                    'size_human': _format_bytes_human(title_bytes),
                })

        plan_id = f'plan_{uuid.uuid4().hex[:8]}'
        plan_obj = {'console': console, 'items': selected, 'total_bytes': total_bytes}
        with ai_plans_lock:
            if len(ai_plans) >= 30:
                ai_plans.pop(next(iter(ai_plans)), None)
            ai_plans[plan_id] = plan_obj
        run_ctx['plans'][plan_id] = plan_obj

        resp_obj = {
            'plan_id': plan_id,
            'console': console,
            'console_name': CONSOLE_CONFIG[console]['name'],
            'requested_count': len(req_titles),
            'matched_count': len(matched_report),
            'total_files': len(selected),
            'total_bytes': total_bytes,
            'total_size_human': _format_bytes_human(total_bytes),
            'already_installed_count': len(already_installed),
            'already_installed': already_installed,
            'not_found': not_found,
            'skipped_restricted_guest': skipped_restricted,
            'matched': matched_report,
        }

        if auto_queue and selected:
            dl_payload = [dict(it) for it in selected]
            task_id = _start_download_task(dl_payload, auth_config=auth_config, auto_sort_all=False)
            run_ctx['download_task_ids'].append(task_id)
            resp_obj['task_id'] = task_id
            resp_obj['queued'] = True
        else:
            resp_obj['queued'] = False

        return resp_obj

    def _h_collect_by_budget(args, run_ctx):
        console = resolve_ai_console_key(args.get('console') or '')
        if console not in CONSOLE_CONFIG:
            return {'error': f'Unknown console key "{console}". Valid examples: n64, ps1, gba, snes, nes, xbox360, xbox_og.'}
        max_gb = float(args.get('max_total_gb') or 10.0)
        max_gb = max(0.05, min(2000.0, max_gb))
        budget_bytes = int(max_gb * (1024 ** 3))
        max_files = min(1000, max(1, safe_int(args.get('max_files', 400), 400)))
        query = str(args.get('query') or '').strip()
        raw_kws = args.get('keywords') or []
        if isinstance(raw_kws, str):
            raw_kws = [k.strip() for k in re.split(r'[,;]+', raw_kws) if k.strip()]
        keywords_list = [str(k).strip() for k in raw_kws if str(k).strip()]
        raw_ex = args.get('exclude_keywords') or []
        if isinstance(raw_ex, str):
            raw_ex = [k.strip() for k in re.split(r'[,;]+', raw_ex) if k.strip()]
        ex_list = [str(k).strip().lower() for k in raw_ex if str(k).strip()]
        skip_installed = bool(args.get('skip_installed', True))
        auto_queue = bool(args.get('auto_queue', False))
        cancel_ev = run_ctx.get('cancel_event')

        installed_norms = set()
        if skip_installed:
            snap = _collect_library_snapshot()
            for it in snap['items']:
                if it.get('console_key') == console:
                    t = it.get('title', '')
                    nk = x360._normalize_title_key(t)
                    if nk:
                        installed_norms.add((nk, x360._extract_disc_tag(t)))

        candidate_items = []
        seen_ids = set()
        if keywords_list:
            search_passes = [
                (query, keywords_list, 'all', 20),
                ('', [], 'packs', 10),
            ]
        elif query:
            search_passes = [(query, [], 'all', 20)]
        else:
            search_passes = [('', [], 'packs', 12), ('', [], 'games', 15)]

        for q_str, kws_pass, stype, lim in search_passes:
            if cancel_ev and cancel_ev.is_set():
                raise InterruptedError('Cancelled by user')
            res, status = run_ia_search(
                q_str, console=console, search_type=stype, page=1, limit=lim,
                ia_session=ia_session, keywords=kws_pass, exclude_keywords=ex_list,
            )
            if status == 200:
                for it in res.get('items', []):
                    title_low = f" {it.get('title', '').lower()} {it.get('description', '').lower()} "
                    if any(ng in title_low for ng in _NON_GAME_PACK_TERMS):
                        continue
                    if it['identifier'] not in seen_ids:
                        seen_ids.add(it['identifier'])
                        candidate_items.append(it)

        selected = []
        selected_norms = set(installed_norms)
        packs_used = []
        packs_used_set = set()
        total_bytes = 0
        items_inspected = 0
        skipped_restricted = 0
        is_guest = not bool(auth_config)
        kws_low = [k.lower() for k in keywords_list]
        # Specific title/franchise keywords (excluding generic pack/region words) strictly filter collected files
        strict_title_kws = [
            k for k in kws_low
            if re.sub(r'[^a-z0-9-]+', '', k) not in _GENERIC_PACK_META_KWS
        ]
        if not strict_title_kws and query:
            q_clean = re.sub(r'[^a-z0-9-]+', '', query.lower())
            if q_clean and q_clean not in _GENERIC_PACK_META_KWS:
                strict_title_kws = [query.lower()]

        def _file_priority(fn):
            low = fn.lower()
            score = 0
            if kws_low and _any_keyword_matches(kws_low, low):
                score += 65
            if '(usa)' in low or '(u)' in low:
                score += 50
            elif '(usa,' in low or '(world)' in low:
                score += 45
            elif '(europe)' in low or '(e)' in low:
                score += 30
            elif '(en' in low:
                score += 20
            elif '(japan)' in low or '(j)' in low:
                score += 5
            for bad in ('(beta', '(proto', '(demo', '(sample', '(kiosk', '(pirate', '(unl)', '[b', '[h', '[t', 'bios', 'program', 'test'):
                if bad in low:
                    score -= 60
            return -score

        for item_doc in candidate_items:
            if cancel_ev and cancel_ev.is_set():
                raise InterruptedError('Cancelled by user')
            if total_bytes >= budget_bytes or len(selected) >= max_files or items_inspected >= 14:
                break

            ident = item_doc['identifier']
            if run_ctx.get('emit'):
                run_ctx['emit']('tool', f"Scanning IA archive: {item_doc['title'][:60]}...")
            try:
                ia_item = ia_session.get_item(ident)
                if not getattr(ia_item, 'exists', True):
                    continue
                meta = getattr(ia_item, 'metadata', {}) or {}
                raw_files = ia_item.files if isinstance(ia_item.files, list) else []
                restricted = bool(meta.get('access-restricted-item')) or any(
                    str(f.get('private', '')).lower() == 'true' for f in raw_files
                )
                if restricted and is_guest:
                    skipped_restricted += 1
                    continue
                items_inspected += 1

                playable = []
                pack_archives = []
                for f in raw_files:
                    name = f.get('name', '')
                    if not name or f.get('source') == 'metadata' or any(name.lower().endswith(s) for s in METADATA_SUFFIXES):
                        continue
                    _, mcons = match_file_extension(name, console=console)
                    if not mcons:
                        continue
                    is_ok, _ = _check_file_compatibility_pre_download(name, console, pack_title=item_doc['title'])
                    if not is_ok:
                        continue
                    name_low = name.lower()
                    if ex_list and any(ex in name_low for ex in ex_list):
                        continue
                    sz = safe_int(f.get('size', 0))
                    if sz <= 0:
                        continue
                    if is_browsable_ia_archive(name):
                        pack_archives.append((name, sz))
                    playable.append((name, sz))

                # If an item bundles games inside a few large .zip ROM packs (e.g. a 4GB n64.zip),
                # open the pack remotely via IA View Contents so we select individual games cleanly.
                opened_any_pack = False
                if pack_archives and len(playable) <= 8:
                    expanded_inner = []
                    for pk_name, pk_sz in sorted(pack_archives, key=lambda x: -x[1])[:3]:
                        if pk_sz < 100 * 1024 * 1024 and not (kws_low or query) and pk_sz <= budget_bytes:
                            continue
                        if run_ctx.get('emit'):
                            run_ctx['emit']('tool', f"Opening ROM pack {os.path.basename(pk_name)}...")
                        raw_in = fetch_ia_archive_entries(ident, pk_name, ia_session=ia_session)
                        if not raw_in.get('supported') or len(raw_in.get('entries', [])) <= 2:
                            continue
                        opened_any_pack = True
                        filt_in = filter_ia_archive_entries(
                            raw_in['entries'],
                            console=console,
                            filter_q='',
                            keywords=strict_title_kws if strict_title_kws else (kws_low if kws_low else None),
                            exclude_keywords=ex_list,
                            game_only=True,
                            limit=600,
                        )
                        entries_to_use = filt_in['files']
                        if not entries_to_use and not strict_title_kws:
                            entries_to_use = filter_ia_archive_entries(
                                raw_in['entries'], console=console, exclude_keywords=ex_list, game_only=True, limit=600
                            )['files']
                        for inf in entries_to_use:
                            ok_in, _ = _check_file_compatibility_pre_download(inf['name'], console, pack_title=item_doc['title'])
                            if ok_in and inf['size'] > 0:
                                expanded_inner.append((inf['name'], inf['size']))
                    if expanded_inner or (opened_any_pack and strict_title_kws):
                        playable = expanded_inner

                if strict_title_kws:
                    playable = [
                        pair for pair in playable
                        if _any_keyword_matches(strict_title_kws, os.path.basename(pair[0].replace('\\', '/')).lower())
                    ]

                playable.sort(key=lambda pair: (_file_priority(pair[0]), pair[0].lower()))

                for fname, sz in playable:
                    if total_bytes >= budget_bytes or len(selected) >= max_files:
                        break
                    if total_bytes > 0 and (total_bytes + sz) > int(budget_bytes * 1.05):
                        continue
                    base_fn = os.path.basename(fname.replace('\\', '/'))
                    nk = x360._normalize_title_key(base_fn)
                    disc_t = x360._extract_disc_tag(base_fn)
                    dedup_key = (nk, disc_t) if nk else (base_fn.lower(), '')
                    if dedup_key in selected_norms:
                        continue
                    selected_norms.add(dedup_key)
                    if ident not in packs_used_set:
                        packs_used_set.add(ident)
                        packs_used.append({'identifier': ident, 'title': item_doc['title']})
                    selected.append({
                        'identifier': ident,
                        'filename': fname,
                        'item_title': item_doc['title'],
                        'console': console,
                        'search_console': console,
                        'target_mode': console,
                        'size': sz,
                    })
                    total_bytes += sz
            except InterruptedError:
                raise
            except Exception as exc:
                logger.debug(f'AI collector skipped {ident}: {exc}')
                continue

        plan_id = f'plan_{uuid.uuid4().hex[:8]}'
        plan_obj = {
            'console': console,
            'items': selected,
            'total_bytes': total_bytes,
        }
        with ai_plans_lock:
            if len(ai_plans) >= 30:
                oldest = next(iter(ai_plans))
                ai_plans.pop(oldest, None)
            ai_plans[plan_id] = plan_obj
        run_ctx['plans'][plan_id] = plan_obj

        resp_obj = {
            'plan_id': plan_id,
            'console': console,
            'console_name': CONSOLE_CONFIG[console]['name'],
            'requested_gb': round(max_gb, 2),
            'selected_count': len(selected),
            'total_bytes': total_bytes,
            'total_gb': round(total_bytes / (1024 ** 3), 2),
            'total_size_human': _format_bytes_human(total_bytes),
            'archives_scanned': items_inspected,
            'packs_used': packs_used[:12],
            'skipped_restricted_guest': skipped_restricted,
            'sample_files': [
                {'title': x360._strip_rom_extension(os.path.basename(x['filename'])), 'pack_title': x['item_title']}
                for x in selected[:25]
            ],
        }

        if auto_queue and selected:
            dl_payload = [dict(it) for it in selected]
            task_id = _start_download_task(dl_payload, auth_config=auth_config, auto_sort_all=False)
            run_ctx['download_task_ids'].append(task_id)
            resp_obj['task_id'] = task_id
            resp_obj['queued'] = True
        else:
            resp_obj['queued'] = False

        return resp_obj

    def _h_queue_downloads(args, run_ctx):
        plan_id = str(args.get('plan_id') or '').strip()
        raw_tm = str(args.get('target_mode') or 'auto').strip().lower()
        target_mode = raw_tm if raw_tm in ('auto', 'downloads') else resolve_ai_console_key(raw_tm)
        dl_list = []

        plan = run_ctx['plans'].get(plan_id)
        if not plan and plan_id:
            with ai_plans_lock:
                plan = ai_plans.get(plan_id)
        if plan:
            eff_mode = target_mode if target_mode in CONSOLE_CONFIG or target_mode in ('auto', 'downloads') else plan['console']
            for it in plan['items']:
                dl_list.append({
                    'identifier': it['identifier'],
                    'filename': it['filename'],
                    'item_title': it.get('item_title', ''),
                    'size': safe_int(it.get('size', 0)),
                    'console': eff_mode if eff_mode in CONSOLE_CONFIG else it.get('console', 'auto'),
                    'search_console': 'all' if eff_mode in ('auto', 'downloads') else eff_mode,
                    'target_mode': eff_mode,
                })
        rejected = []
        if not plan:
            raw_items = args.get('items') or []
            if not isinstance(raw_items, list) or not raw_items:
                return {'error': 'Provide either a valid plan_id or a non-empty items list.'}
            check_con = target_mode if target_mode in CONSOLE_CONFIG else 'all'
            for it in raw_items:
                if not isinstance(it, dict) or not it.get('identifier') or not it.get('filename'):
                    continue
                fn_str = str(it['filename']).strip()
                it_title = str(it.get('item_title') or '').strip()
                is_ok, bad_reason = _check_file_compatibility_pre_download(fn_str, check_con, pack_title=it_title)
                if not is_ok:
                    rejected.append({'filename': fn_str, 'reason': bad_reason})
                    continue
                dl_list.append({
                    'identifier': str(it['identifier']).strip(),
                    'filename': fn_str,
                    'item_title': it_title,
                    'size': safe_int(it.get('size', 0)),
                    'console': target_mode if target_mode in CONSOLE_CONFIG else 'auto',
                    'search_console': 'all' if target_mode in ('auto', 'downloads') else target_mode,
                    'target_mode': target_mode,
                })

        if not dl_list:
            if rejected:
                return {
                    'error': 'All requested files failed pre-download type/console compatibility checks and were blocked.',
                    'rejected': rejected[:20],
                }
            return {'error': 'No valid files to queue.'}

        task_id = _start_download_task(
            dl_list,
            auth_config=auth_config,
            auto_sort_all=(target_mode == 'auto'),
        )
        run_ctx['download_task_ids'].append(task_id)
        out = {'queued': True, 'task_id': task_id, 'count': len(dl_list), 'target_mode': target_mode}
        if rejected:
            out['rejected_count'] = len(rejected)
            out['rejected'] = rejected[:20]
        return out

    def _h_inspect_unsorted(_args, _ctx):
        snap = _list_unsorted_folder_entries()
        compact_folders = {}
        for k, v in snap['folders'].items():
            compact_folders[k] = {
                'label': v['label'],
                'path': v['path'],
                'count': v['count'],
                'size_human': v['size_human'],
                'sample_files': [
                    {'name': e['name'], 'title': x360._strip_rom_extension(e['name']), 'size': e['size_human'], 'kind': e['kind']}
                    for e in v['entries'][:30]
                ],
            }
        return {
            'total_files': snap['total_files'],
            'total_size_human': snap['total_size_human'],
            'folders': compact_folders,
        }

    def _h_sort_unsorted(args, run_ctx):
        res = _sort_unsorted_folders_core(
            folders=args.get('folders'),
            dry_run=bool(args.get('dry_run', False)),
            use_ai_tiebreaker=bool(args.get('use_ai_tiebreaker', True)),
            filename_filter=str(args.get('filename_filter') or ''),
            cancel_event=run_ctx.get('cancel_event'),
            progress_cb=lambda msg: run_ctx['emit']('tool', msg) if run_ctx.get('emit') else None,
        )
        if not res['dry_run'] and res['sorted_count'] > 0:
            run_ctx['sorted_count'] += res['sorted_count']
            run_ctx['library_changed'] = True
        return res

    def _h_audit_folder(args, _ctx):
        return _audit_console_folders_core(console=args.get('console') or 'all')

    def _h_cleanup_folder(args, run_ctx):
        res = _cleanup_console_folders_core(
            console=args.get('console') or 'all',
            remove_duplicates=bool(args.get('remove_duplicates', True)),
            remove_wrong_files=bool(args.get('remove_wrong_files', True)),
            relocate_misplaced=bool(args.get('relocate_misplaced', True)),
            flatten_subfolders=bool(args.get('flatten_subfolders', True)),
            dry_run=bool(args.get('dry_run', False)),
            cancel_event=run_ctx.get('cancel_event'),
            progress_cb=lambda msg: run_ctx['emit']('tool', msg) if run_ctx.get('emit') else None,
        )
        if not res.get('dry_run') and (
            res.get('duplicates_removed', 0) > 0
            or res.get('wrong_removed', 0) > 0
            or res.get('relocated', 0) > 0
            or res.get('subfolders_flattened', 0) > 0
            or res.get('extracted_in_place', 0) > 0
        ):
            run_ctx['library_changed'] = True
        return res

    def _h_delete_unsorted(args, run_ctx):
        res = _delete_unsorted_files_core(
            filenames=args.get('filenames') or [],
            folders=args.get('folders'),
        )
        if res.get('deleted_count', 0) > 0:
            run_ctx['library_changed'] = True
        return res

    def _h_find_xbox360_addons(args, run_ctx):
        game_title = str(args.get('game_title') or '').strip()
        title_id = str(args.get('title_id') or '').strip()
        addon_types = args.get('addon_types') if isinstance(args.get('addon_types'), list) else ['tu', 'compat', 'dlc']
        install_latest_tu = bool(args.get('install_latest_tu', False))
        if not game_title and not title_id:
            return {'error': 'game_title or title_id is required.'}

        payload = fetch_xbox360_addons_for_game(
            title_name=game_title,
            title_id=title_id,
            addon_types=addon_types,
            ia_session=ia_session,
            limit_per_type=8,
        )
        installed_tu = None
        if install_latest_tu and payload.get('title_updates'):
            top_tu = payload['title_updates'][0]
            try:
                installed_tu = install_xboxunity_title_update(
                    title_id=top_tu['title_id'],
                    tuid=top_tu['tuid'],
                    filename=top_tu['filename'],
                    download_url=top_tu.get('download_url', ''),
                )
                run_ctx['library_changed'] = True
            except Exception as exc:
                installed_tu = {'ok': False, 'error': str(exc)}

        return {
            'title_name': payload['title_name'],
            'title_id': payload['title_id'],
            'xboxunity_title_updates': payload['title_updates'][:8],
            'installed_tu': installed_tu,
            'compat_packs': [
                {'identifier': it['identifier'], 'title': it['title'], 'size': it.get('size', 0)}
                for it in payload['compat_packs'][:8]
            ],
            'dlcs': [
                {'identifier': it['identifier'], 'title': it['title'], 'size': it.get('size', 0)}
                for it in payload['dlcs'][:8]
            ],
            'ia_title_updates': [
                {'identifier': it['identifier'], 'title': it['title'], 'size': it.get('size', 0)}
                for it in payload['ia_title_updates'][:8]
            ],
        }

    def _h_queue_status(_args, _ctx):
        snap = get_queue_snapshot()
        return {
            'paused': snap['paused'],
            'counts': snap['counts'],
            'items': [
                {
                    'id': it['id'],
                    'file': it['display_name'],
                    'console': it['console_name'],
                    'status': it['status'],
                    'stage': it['stage'],
                    'error': it['error'],
                    'warnings': it['warnings'],
                }
                for it in snap['items'][:40]
            ],
        }

    return {
        'list_supported_consoles': _h_list_consoles,
        'get_library_summary': _h_library_summary,
        'search_archive': _h_search_archive,
        'inspect_archive_files': _h_inspect_files,
        'browse_archive_pack': _h_browse_archive_pack,
        'find_specific_games': _h_find_specific_games,
        'collect_games_by_budget': _h_collect_by_budget,
        'queue_downloads': _h_queue_downloads,
        'inspect_unsorted_folders': _h_inspect_unsorted,
        'sort_unsorted_folders': _h_sort_unsorted,
        'audit_console_folder': _h_audit_folder,
        'cleanup_console_folder': _h_cleanup_folder,
        'delete_unsorted_files': _h_delete_unsorted,
        'find_xbox360_addons': _h_find_xbox360_addons,
        'get_queue_status': _h_queue_status,
    }


@app.route('/api/ai/settings', methods=['GET'])
def api_get_ai_settings():
    auth_err = require_session()
    if auth_err:
        return auth_err
    return jsonify({'ai': get_ai_settings()})


@app.route('/api/ai/settings', methods=['POST'])
def api_save_ai_settings():
    auth_err = require_session()
    if auth_err:
        return auth_err
    data = request.get_json(silent=True) or {}
    updated = update_ai_settings(data)
    return jsonify({'success': True, 'ai': updated})


@app.route('/api/ai/models', methods=['POST'])
def api_list_ai_models():
    auth_err = require_session()
    if auth_err:
        return auth_err
    data = request.get_json(silent=True) or {}
    current = get_ai_settings()
    base_url = str(data.get('base_url') or current['base_url']).strip()
    api_key = str(data.get('api_key') if 'api_key' in data else current['api_key']).strip()
    try:
        res = ai_mod.list_available_models(base_url, api_key=api_key, timeout=15)
        return jsonify(res)
    except Exception as e:
        return jsonify({'connected': False, 'error': str(e), 'models': []}), 400


def _serialize_ai_run_unlocked(run_obj):
    return {
        'id': run_obj['id'],
        'status': run_obj['status'],
        'stage': run_obj['stage'],
        'prompt': run_obj['prompt'],
        'reply': run_obj['reply'],
        'reasoning': run_obj.get('reasoning', ''),
        'steps': list(run_obj['steps']),
        'download_task_ids': list(run_obj['download_task_ids']),
        'sorted_count': run_obj['sorted_count'],
        'library_changed': run_obj['library_changed'],
        'error': run_obj['error'],
        'started_at': run_obj['started_at'],
    }


@app.route('/api/ai/run', methods=['POST'])
def api_ai_run():
    auth_err = require_session()
    if auth_err:
        return auth_err
    ai_cfg = get_ai_settings()
    if not ai_cfg.get('enabled'):
        return jsonify({'error': 'AI Assistant is turned off. Enable it under Profile → AI Settings.'}), 400
    if not ai_cfg.get('model'):
        return jsonify({'error': 'Select an AI model under Profile → AI Settings first.'}), 400

    data = request.get_json(silent=True) or {}
    prompt = str(data.get('prompt') or '').strip()
    history = data.get('history') if isinstance(data.get('history'), list) else []
    if not prompt:
        return jsonify({'error': 'Enter a prompt for the AI Assistant.'}), 400

    auth_config = session.get('ia_auth_config')
    run_id = uuid.uuid4().hex[:12]
    run_obj = {
        'id': run_id,
        'status': 'running',
        'stage': 'Connecting to AI model...',
        'prompt': prompt,
        'reply': '',
        'reasoning': '',
        'steps': [],
        'download_task_ids': [],
        'sorted_count': 0,
        'library_changed': False,
        'error': '',
        'started_at': datetime.now().isoformat(),
        '_seq': 0,
    }
    ev = threading.Event()
    with ai_runs_lock:
        _prune_job_store(ai_runs, ai_cancel_events)
        ai_runs[run_id] = run_obj
        ai_cancel_events[run_id] = ev
        ai_runs_cond.notify_all()

    def _worker():
        def _on_event(kind, message, detail=None):
            with ai_runs_lock:
                run_obj['stage'] = message
                if kind == 'tool_done' and isinstance(detail, dict):
                    run_obj['steps'].append(detail)
                elif kind == 'stream' and isinstance(detail, dict):
                    if 'content' in detail:
                        run_obj['reply'] = detail['content']
                    if 'reasoning' in detail:
                        run_obj['reasoning'] = detail['reasoning']
                run_obj['_seq'] += 1
                ai_runs_cond.notify_all()

        try:
            handlers = _build_ai_tool_handlers(auth_config)
            with ai_plans_lock:
                plans_ref = dict(ai_plans)
            result = ai_mod.run_ai_agent(
                user_prompt=prompt,
                ai_settings=ai_cfg,
                tool_handlers=handlers,
                history_messages=history,
                shared_plans=plans_ref,
                on_event=_on_event,
                cancel_event=ev,
            )
            with ai_runs_lock:
                run_obj['status'] = 'completed'
                run_obj['stage'] = 'Completed'
                run_obj['reply'] = result['reply']
                run_obj['reasoning'] = result.get('reasoning', run_obj.get('reasoning', ''))
                run_obj['steps'] = result['steps']
                run_obj['download_task_ids'] = result['download_task_ids']
                run_obj['sorted_count'] = result['sorted_count']
                run_obj['library_changed'] = result['library_changed']
                run_obj['_seq'] += 1
                ai_runs_cond.notify_all()
        except InterruptedError:
            with ai_runs_lock:
                run_obj['status'] = 'cancelled'
                run_obj['stage'] = 'Cancelled'
                if not run_obj['reply']:
                    run_obj['reply'] = 'AI request cancelled.'
                run_obj['_seq'] += 1
                ai_runs_cond.notify_all()
        except Exception as exc:
            logger.exception('AI agent run failed')
            with ai_runs_lock:
                run_obj['status'] = 'error'
                run_obj['stage'] = 'Error'
                run_obj['error'] = str(exc)
                run_obj['_seq'] += 1
                ai_runs_cond.notify_all()

    threading.Thread(target=_worker, daemon=True).start()
    return jsonify({'run_id': run_id, 'status': 'started'})


@app.route('/api/ai/status/<run_id>', methods=['GET'])
def api_ai_status(run_id):
    auth_err = require_session()
    if auth_err:
        return auth_err
    with ai_runs_lock:
        run_obj = ai_runs.get(run_id)
        if not run_obj:
            return jsonify({'error': 'AI run not found'}), 404
        return jsonify(_serialize_ai_run_unlocked(run_obj))


@app.route('/api/ai/stream/<run_id>', methods=['GET'])
def api_ai_stream(run_id):
    """Stream live AI tokens, reasoning thoughts, tool steps, and completion over Server-Sent Events (SSE)."""
    auth_err = require_session()
    if auth_err:
        return auth_err
    with ai_runs_lock:
        if run_id not in ai_runs:
            return jsonify({'error': 'AI run not found'}), 404

    def _event_stream():
        last_seq = -1
        while True:
            with ai_runs_lock:
                run_obj = ai_runs.get(run_id)
                if not run_obj:
                    yield f"data: {json.dumps({'status': 'error', 'error': 'AI run not found'})}\n\n"
                    return
                if run_obj['_seq'] == last_seq and run_obj['status'] in ('running', 'cancelling'):
                    ai_runs_cond.wait(timeout=15.0)
                    run_obj = ai_runs.get(run_id)
                    if not run_obj:
                        return
                    if run_obj['_seq'] == last_seq and run_obj['status'] in ('running', 'cancelling'):
                        yield ": keepalive\n\n"
                        continue
                last_seq = run_obj['_seq']
                snap = _serialize_ai_run_unlocked(run_obj)
            yield f"data: {json.dumps(snap, ensure_ascii=False)}\n\n"
            if snap['status'] not in ('running', 'cancelling'):
                return

    return Response(
        _event_stream(),
        mimetype='text/event-stream',
        headers={
            'Cache-Control': 'no-cache',
            'X-Accel-Buffering': 'no',
            'Connection': 'keep-alive',
        },
    )


@app.route('/api/ai/cancel/<run_id>', methods=['POST'])
def api_ai_cancel(run_id):
    auth_err = require_session()
    if auth_err:
        return auth_err
    with ai_runs_lock:
        ev = ai_cancel_events.get(run_id)
        run_obj = ai_runs.get(run_id)
        if not ev or not run_obj:
            return jsonify({'error': 'AI run not found'}), 404
        if run_obj['status'] == 'running':
            ev.set()
            run_obj['status'] = 'cancelling'
            run_obj['_seq'] += 1
            ai_runs_cond.notify_all()
    return jsonify({'success': True})


@app.route('/api/unsorted/inspect', methods=['GET'])
def api_unsorted_inspect():
    auth_err = require_session()
    if auth_err:
        return auth_err
    return jsonify(_list_unsorted_folder_entries())


@app.route('/api/unsorted/sort', methods=['POST'])
def api_unsorted_sort():
    auth_err = require_session()
    if auth_err:
        return auth_err
    data = request.get_json(silent=True) or {}
    try:
        res = _sort_unsorted_folders_core(
            folders=data.get('folders'),
            dry_run=bool(data.get('dry_run', False)),
            use_ai_tiebreaker=bool(data.get('use_ai_tiebreaker', True)),
            filename_filter=str(data.get('filename_filter') or ''),
        )
        return jsonify(res)
    except Exception as e:
        return jsonify({'error': str(e)}), 400


@app.route('/api/library/audit', methods=['POST'])
def api_library_audit():
    auth_err = require_session()
    if auth_err:
        return auth_err
    data = request.get_json(silent=True) or {}
    return jsonify(_audit_console_folders_core(console=data.get('console') or 'all'))


@app.route('/api/library/cleanup', methods=['POST'])
def api_library_cleanup():
    auth_err = require_session()
    if auth_err:
        return auth_err
    data = request.get_json(silent=True) or {}
    try:
        res = _cleanup_console_folders_core(
            console=data.get('console') or 'all',
            remove_duplicates=bool(data.get('remove_duplicates', True)),
            remove_wrong_files=bool(data.get('remove_wrong_files', True)),
            relocate_misplaced=bool(data.get('relocate_misplaced', True)),
            flatten_subfolders=bool(data.get('flatten_subfolders', True)),
            dry_run=bool(data.get('dry_run', False)),
        )
        if not bool(data.get('dry_run', False)):
            invalidate_library_cache(trigger_rescan=True)
        return jsonify(res)
    except Exception as e:
        return jsonify({'error': str(e)}), 400


# ============ Unified Native OS Picker Helper ============

def _run_macos_picker(mode, initial_dir, prefer_volumes=False):
    if prefer_volumes and (not initial_dir or not os.path.isdir(initial_dir)) and os.path.isdir('/Volumes'):
        initial_dir = '/Volumes'
    elif not initial_dir or not os.path.isdir(initial_dir):
        initial_dir = BASE_DOWNLOAD_DIR

    if mode == 'directory':
        script = (
            'on run argv\n'
            '  set initDir to POSIX file (item 1 of argv)\n'
            '  activate\n'
            '  set p to choose folder with prompt "Select Folder or Drive" default location initDir\n'
            '  return POSIX path of p\n'
            'end run'
        )
    elif mode == 'zip':
        script = (
            'on run argv\n'
            '  set initDir to POSIX file (item 1 of argv)\n'
            '  activate\n'
            '  set p to choose file with prompt "Select Archive (.zip)" of type {"zip", "public.zip-archive", "com.pkware.zip-archive"} default location initDir\n'
            '  return POSIX path of p\n'
            'end run'
        )
    else:
        script = (
            'on run argv\n'
            '  set initDir to POSIX file (item 1 of argv)\n'
            '  activate\n'
            '  set ps to choose file with prompt "Select Xbox 360 / OG ISOs, Archives, XBLA, DLC, or TUs" default location initDir with multiple selections allowed\n'
            '  set outText to ""\n'
            '  repeat with f in ps\n'
            '    set outText to outText & (POSIX path of f) & linefeed\n'
            '  end repeat\n'
            '  return outText\n'
            'end run'
        )

    try:
        proc = subprocess.run(
            ['/usr/bin/osascript', '-e', script, initial_dir],
            capture_output=True, text=True, timeout=180
        )
        if proc.returncode != 0:
            err_low = (proc.stderr or '').lower()
            if '-128' in err_low or 'user canceled' in err_low:
                return True, [], ''
            raise RuntimeError(proc.stderr.strip() or 'AppleScript picker error')
        lines = []
        for ln in proc.stdout.splitlines():
            s = ln.strip()
            if not s:
                continue
            lines.append(os.path.abspath(s.rstrip('/')) if s != '/' else '/')
        return True, lines, ''
    except subprocess.TimeoutExpired:
        return True, [], ''
    except Exception as e:
        logger.warning(f"macOS native picker unavailable: {e}")
        return False, [], 'Native dialog unavailable. Paste the full path manually.'


def _run_tk_picker(mode, initial_dir):
    if IS_FROZEN:
        return False, [], 'Native dialog unavailable. Paste the full path manually.'
    if not initial_dir or not os.path.isdir(initial_dir):
        initial_dir = BASE_DOWNLOAD_DIR

    scripts = {
        'directory': (
            "import sys, json, tkinter as tk\n"
            "from tkinter import filedialog\n"
            "r = tk.Tk(); r.withdraw(); r.attributes('-topmost', True)\n"
            "p = filedialog.askdirectory(title='Select Folder or Drive', initialdir=sys.argv[1])\n"
            "r.destroy(); print(json.dumps([p] if p else []))\n"
        ),
        'zip': (
            "import sys, json, tkinter as tk\n"
            "from tkinter import filedialog\n"
            "r = tk.Tk(); r.withdraw(); r.attributes('-topmost', True)\n"
            "p = filedialog.askopenfilename(title='Select Archive (.zip)', initialdir=sys.argv[1], "
            "filetypes=[('Zip Archives', '*.zip'), ('All Files', '*.*')])\n"
            "r.destroy(); print(json.dumps([p] if p else []))\n"
        ),
        'files': (
            "import sys, json, tkinter as tk\n"
            "from tkinter import filedialog\n"
            "r = tk.Tk(); r.withdraw(); r.attributes('-topmost', True)\n"
            "ps = filedialog.askopenfilenames(title='Select Xbox 360 / OG ISOs, Archives, XBLA, DLC, or TUs', initialdir=sys.argv[1], "
            "filetypes=[('Xbox / Archives', '*.iso *.xiso *.gz *.zip *.7z *.rar'), ('All Files (STFS/DLC/XBLA)', '*.*')])\n"
            "r.destroy(); print(json.dumps(list(ps)))\n"
        ),
    }

    script = scripts.get(mode, scripts['files'])
    try:
        proc = subprocess.run([sys.executable, '-c', script, initial_dir], capture_output=True, text=True, timeout=120)
        if proc.returncode != 0:
            raise RuntimeError(proc.stderr.strip() or 'Dialog error')
        return True, json.loads(proc.stdout.strip() or '[]'), ''
    except subprocess.TimeoutExpired:
        return True, [], ''
    except Exception as e:
        logger.warning(f"Native picker unavailable: {e}")
        return False, [], 'Native dialog unavailable. Paste the full path manually.'


def _run_windows_com_picker(mode, initial_dir, prefer_volumes=False):
    """Run the modern Windows Vista+ IFileOpenDialog via ctypes COM on a clean STA thread."""
    import ctypes
    from ctypes import wintypes

    class GUID(ctypes.Structure):
        _fields_ = [
            ('Data1', wintypes.DWORD),
            ('Data2', wintypes.WORD),
            ('Data3', wintypes.WORD),
            ('Data4', ctypes.c_ubyte * 8),
        ]

        @classmethod
        def from_string(cls, s):
            import uuid as _uuid
            u = _uuid.UUID(s)
            b = u.bytes_le
            g = cls()
            ctypes.memmove(ctypes.byref(g), b, 16)
            return g

    class COMDLG_FILTERSPEC(ctypes.Structure):
        _fields_ = [
            ('pszName', wintypes.LPCWSTR),
            ('pszSpec', wintypes.LPCWSTR),
        ]

    CLSID_FileOpenDialog = GUID.from_string('{DC1C5A9C-E88A-4DDE-A5A1-60F82A20AEF7}')
    IID_IFileOpenDialog = GUID.from_string('{D57C7288-D4AD-4768-BE02-9D969532D960}')
    IID_IShellItem = GUID.from_string('{43826D1E-E718-42EE-BC55-A1E261C37BFE}')

    COINIT_APARTMENTTHREADED = 0x2
    COINIT_DISABLE_OLE1DDE = 0x4
    CLSCTX_INPROC_SERVER = 0x1
    FOS_PICKFOLDERS = 0x00000020
    FOS_FORCEFILESYSTEM = 0x00000040
    FOS_ALLOWMULTISELECT = 0x00000200
    FOS_PATHMUSTEXIST = 0x00000800
    FOS_FILEMUSTEXIST = 0x00001000
    SIGDN_FILESYSPATH = 0x80058000
    HRESULT_CANCELLED = -2147023673  # 0x800704C7

    ole32 = ctypes.windll.ole32
    shell32 = ctypes.windll.shell32
    user32 = ctypes.windll.user32

    ole32.CoInitializeEx.argtypes = [ctypes.c_void_p, wintypes.DWORD]
    ole32.CoInitializeEx.restype = ctypes.c_long
    ole32.CoUninitialize.argtypes = []
    ole32.CoUninitialize.restype = None
    ole32.CoCreateInstance.argtypes = [
        ctypes.POINTER(GUID), ctypes.c_void_p, wintypes.DWORD,
        ctypes.POINTER(GUID), ctypes.POINTER(ctypes.c_void_p),
    ]
    ole32.CoCreateInstance.restype = ctypes.c_long
    ole32.CoTaskMemFree.argtypes = [ctypes.c_void_p]
    ole32.CoTaskMemFree.restype = None

    shell32.SHCreateItemFromParsingName.argtypes = [
        wintypes.LPCWSTR, ctypes.c_void_p, ctypes.POINTER(GUID),
        ctypes.POINTER(ctypes.c_void_p),
    ]
    shell32.SHCreateItemFromParsingName.restype = ctypes.c_long
    user32.GetForegroundWindow.argtypes = []
    user32.GetForegroundWindow.restype = wintypes.HWND

    def _vtable_fn(obj_ptr, idx, restype, *argtypes):
        vtable = ctypes.cast(obj_ptr, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p))).contents
        fn_type = ctypes.WINFUNCTYPE(restype, ctypes.c_void_p, *argtypes)
        return fn_type(vtable[idx])

    def _release(obj_ptr):
        if obj_ptr:
            try:
                _vtable_fn(obj_ptr, 2, wintypes.ULONG)(obj_ptr)
            except Exception:
                pass

    def _shell_item_path(item_ptr):
        out_ptr = ctypes.c_void_p()
        hr = _vtable_fn(item_ptr, 5, ctypes.c_long, wintypes.DWORD, ctypes.POINTER(ctypes.c_void_p))(
            item_ptr, SIGDN_FILESYSPATH, ctypes.byref(out_ptr)
        )
        if hr < 0 or not out_ptr.value:
            return ''
        try:
            return ctypes.wstring_at(out_ptr.value)
        finally:
            ole32.CoTaskMemFree(out_ptr)

    result_box = {'ok': False, 'paths': [], 'err': ''}

    def _sta_worker():
        com_init = ole32.CoInitializeEx(None, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)
        # S_OK (0) or S_FALSE (1) both require matching CoUninitialize
        need_uninit = com_init in (0, 1)
        dialog = ctypes.c_void_p()
        folder_item = ctypes.c_void_p()
        results_arr = ctypes.c_void_p()
        single_item = ctypes.c_void_p()
        try:
            if com_init < 0:
                raise OSError(f'CoInitializeEx failed: 0x{com_init & 0xFFFFFFFF:08X}')

            hr = ole32.CoCreateInstance(
                ctypes.byref(CLSID_FileOpenDialog), None, CLSCTX_INPROC_SERVER,
                ctypes.byref(IID_IFileOpenDialog), ctypes.byref(dialog),
            )
            if hr < 0 or not dialog.value:
                raise OSError(f'CoCreateInstance(FileOpenDialog) failed: 0x{hr & 0xFFFFFFFF:08X}')

            cur_opts = wintypes.DWORD(0)
            _vtable_fn(dialog, 10, ctypes.c_long, ctypes.POINTER(wintypes.DWORD))(dialog, ctypes.byref(cur_opts))
            opts = cur_opts.value | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST

            if mode == 'directory':
                opts |= FOS_PICKFOLDERS
                title = 'Select Folder or Drive'
                filters = None
            elif mode == 'zip':
                opts |= FOS_FILEMUSTEXIST
                title = 'Select Archive (.zip)'
                filters = [
                    ('Zip Archives (*.zip)', '*.zip'),
                    ('All Files (*.*)', '*.*'),
                ]
            else:
                opts |= FOS_FILEMUSTEXIST | FOS_ALLOWMULTISELECT
                title = 'Select Xbox 360 / OG ISOs, Archives, XBLA, DLC, or TUs'
                filters = [
                    ('Xbox / Archives', '*.iso;*.xiso;*.gz;*.zip;*.7z;*.rar'),
                    ('All Files (STFS/DLC/XBLA)', '*.*'),
                ]

            _vtable_fn(dialog, 9, ctypes.c_long, wintypes.DWORD)(dialog, opts)
            _vtable_fn(dialog, 17, ctypes.c_long, wintypes.LPCWSTR)(dialog, title)

            if filters:
                arr_type = COMDLG_FILTERSPEC * len(filters)
                spec_arr = arr_type(*(COMDLG_FILTERSPEC(name, spec) for name, spec in filters))
                _vtable_fn(dialog, 4, ctypes.c_long, wintypes.UINT, ctypes.POINTER(COMDLG_FILTERSPEC))(
                    dialog, len(filters), spec_arr
                )

            target_init = initial_dir if (initial_dir and os.path.isdir(initial_dir)) else ''
            if not target_init:
                target_init = 'shell:MyComputerFolder' if prefer_volumes else BASE_DOWNLOAD_DIR

            if target_init:
                hr_f = shell32.SHCreateItemFromParsingName(
                    target_init, None, ctypes.byref(IID_IShellItem), ctypes.byref(folder_item)
                )
                if hr_f >= 0 and folder_item.value:
                    _vtable_fn(dialog, 12, ctypes.c_long, ctypes.c_void_p)(dialog, folder_item)

            owner = user32.GetForegroundWindow()
            hr_show = _vtable_fn(dialog, 3, ctypes.c_long, wintypes.HWND)(dialog, owner)
            if hr_show == HRESULT_CANCELLED:
                result_box['ok'] = True
                result_box['paths'] = []
                return
            if hr_show < 0:
                raise OSError(f'IFileOpenDialog::Show failed: 0x{hr_show & 0xFFFFFFFF:08X}')

            paths = []
            if mode == 'files':
                hr_res = _vtable_fn(dialog, 27, ctypes.c_long, ctypes.POINTER(ctypes.c_void_p))(
                    dialog, ctypes.byref(results_arr)
                )
                if hr_res >= 0 and results_arr.value:
                    count = wintypes.DWORD(0)
                    _vtable_fn(results_arr, 7, ctypes.c_long, ctypes.POINTER(wintypes.DWORD))(
                        results_arr, ctypes.byref(count)
                    )
                    for idx in range(count.value):
                        item = ctypes.c_void_p()
                        hr_it = _vtable_fn(results_arr, 8, ctypes.c_long, wintypes.DWORD, ctypes.POINTER(ctypes.c_void_p))(
                            results_arr, idx, ctypes.byref(item)
                        )
                        if hr_it >= 0 and item.value:
                            try:
                                p = _shell_item_path(item)
                                if p:
                                    paths.append(os.path.abspath(p))
                            finally:
                                _release(item)
            else:
                hr_res = _vtable_fn(dialog, 20, ctypes.c_long, ctypes.POINTER(ctypes.c_void_p))(
                    dialog, ctypes.byref(single_item)
                )
                if hr_res >= 0 and single_item.value:
                    p = _shell_item_path(single_item)
                    if p:
                        paths.append(os.path.abspath(p))

            result_box['ok'] = True
            result_box['paths'] = paths
        except Exception as e:
            result_box['ok'] = False
            result_box['err'] = str(e)
        finally:
            _release(single_item)
            _release(results_arr)
            _release(folder_item)
            _release(dialog)
            if need_uninit:
                ole32.CoUninitialize()

    t = threading.Thread(target=_sta_worker, daemon=True)
    t.start()
    t.join(timeout=180)
    if t.is_alive():
        return True, [], ''
    return result_box['ok'], result_box['paths'], result_box['err']


def _run_windows_ps_picker(mode, initial_dir):
    """Fallback Windows picker using PowerShell STA + System.Windows.Forms (no console window)."""
    init_dir = initial_dir if (initial_dir and os.path.isdir(initial_dir)) else BASE_DOWNLOAD_DIR
    ps_init = init_dir.replace("'", "''")
    if mode == 'directory':
        ps_script = (
            "Add-Type -AssemblyName System.Windows.Forms; "
            "$d = New-Object System.Windows.Forms.FolderBrowserDialog; "
            "$d.Description = 'Select Folder or Drive'; "
            f"$d.SelectedPath = '{ps_init}'; "
            "if ($d.ShowDialog() -eq 'OK') { ConvertTo-Json -Compress @($d.SelectedPath) } else { '[]' }"
        )
    elif mode == 'zip':
        ps_script = (
            "Add-Type -AssemblyName System.Windows.Forms; "
            "$d = New-Object System.Windows.Forms.OpenFileDialog; "
            "$d.Title = 'Select Archive (.zip)'; "
            f"$d.InitialDirectory = '{ps_init}'; "
            "$d.Filter = 'Zip Archives (*.zip)|*.zip|All Files (*.*)|*.*'; "
            "if ($d.ShowDialog() -eq 'OK') { ConvertTo-Json -Compress @($d.FileName) } else { '[]' }"
        )
    else:
        ps_script = (
            "Add-Type -AssemblyName System.Windows.Forms; "
            "$d = New-Object System.Windows.Forms.OpenFileDialog; "
            "$d.Title = 'Select Xbox 360 / OG ISOs, Archives, XBLA, DLC, or TUs'; "
            f"$d.InitialDirectory = '{ps_init}'; "
            "$d.Multiselect = $true; "
            "$d.Filter = 'Xbox / Archives|*.iso;*.xiso;*.gz;*.zip;*.7z;*.rar|All Files (STFS/DLC/XBLA)|*.*'; "
            "if ($d.ShowDialog() -eq 'OK') { ConvertTo-Json -Compress @($d.FileNames) } else { '[]' }"
        )

    try:
        proc = subprocess.run(
            ['powershell', '-NoProfile', '-NonInteractive', '-STA', '-Command', ps_script],
            capture_output=True, text=True, timeout=180,
            creationflags=getattr(subprocess, 'CREATE_NO_WINDOW', 0x08000000),
        )
        if proc.returncode != 0:
            raise RuntimeError(proc.stderr.strip() or 'PowerShell picker error')
        raw = proc.stdout.strip() or '[]'
        parsed = json.loads(raw)
        if isinstance(parsed, str):
            parsed = [parsed] if parsed else []
        return True, [os.path.abspath(p) for p in parsed if p], ''
    except subprocess.TimeoutExpired:
        return True, [], ''
    except Exception as e:
        logger.warning(f"Windows PowerShell picker unavailable: {e}")
        return False, [], 'Native dialog unavailable. Paste the full path manually.'


def _run_windows_picker(mode, initial_dir, prefer_volumes=False):
    ok, paths, err = _run_windows_com_picker(mode, initial_dir, prefer_volumes=prefer_volumes)
    if ok:
        return True, paths, ''
    logger.warning(f"Windows COM picker failed ({err}); falling back to PowerShell picker.")
    return _run_windows_ps_picker(mode, initial_dir)


def _run_native_picker(mode, initial_dir, prefer_volumes=False):
    if sys.platform == 'darwin':
        ok, paths, err = _run_macos_picker(mode, initial_dir, prefer_volumes=prefer_volumes)
        if ok or IS_FROZEN:
            return ok, paths, err
    elif sys.platform == 'win32':
        ok, paths, err = _run_windows_picker(mode, initial_dir, prefer_volumes=prefer_volumes)
        if ok or IS_FROZEN:
            return ok, paths, err
    return _run_tk_picker(mode, initial_dir)


@app.route('/api/browse-folder', methods=['POST'])
def browse_folder_api():
    auth_err = require_session()
    if auth_err:
        return auth_err
    data = request.get_json(silent=True) or {}
    init_dir = clean_user_path(data.get('initial_dir', ''))
    prefer_volumes = bool(data.get('prefer_volumes', False))
    ok, paths, err = _run_native_picker('directory', init_dir, prefer_volumes=prefer_volumes)
    return jsonify({'supported': ok, 'folder': paths[0] if paths else '', 'error': err})


@app.route('/api/browse-files', methods=['POST'])
def browse_files_api():
    auth_err = require_session()
    if auth_err:
        return auth_err
    data = request.get_json(silent=True) or {}
    mode = 'directory' if data.get('mode') == 'folder' else data.get('mode', 'files')
    init_dir = clean_user_path(data.get('initial_dir', ''))
    prefer_volumes = bool(data.get('prefer_volumes', False))
    ok, paths, err = _run_native_picker(mode, init_dir, prefer_volumes=prefer_volumes)
    return jsonify({'supported': ok, 'paths': paths, 'error': err})


def has_active_background_work():
    """Return True if any download queue items, import/drive deploy jobs, drive builds, or AI runs are actively running."""
    with queue_lock:
        if any(it.get('status') not in ('completed', 'error', 'cancelled', 'paused') for it in DOWNLOAD_QUEUE):
            return True
    with deploy_jobs_lock:
        if any(j.get('status') not in ('completed', 'done', 'error', 'failed', 'cancelled') for j in deploy_jobs.values()):
            return True
    with drive_build_lock:
        if any(j.get('status') in ('running', 'cancelling') for j in drive_build_jobs.values()):
            return True
    with bios_updater_lock:
        if bios_updater_state.get('running'):
            return True
    with ai_runs_lock:
        if any(r.get('status') in ('running', 'cancelling') for r in ai_runs.values()):
            return True
    with dash_build_lock:
        if any(j.get('status') == 'running' for j in dash_build_jobs.values()):
            return True
    return False


def cancel_all_background_work():
    """Signal all active downloads, deploy jobs, drive builds, and AI runs to stop cleanly."""
    with queue_lock:
        if _active_item_cancel_event:
            _active_item_cancel_event.set()
    with deploy_jobs_lock:
        for ev in deploy_cancel_events.values():
            ev.set()
    with drive_build_lock:
        for ev in drive_build_cancel_events.values():
            ev.set()
    with ai_runs_lock:
        for ev in ai_cancel_events.values():
            ev.set()
    try:
        COMPANION_MGR.stop_udp_responder()
        COMPANION_MGR.stop_http_listener()
    except Exception:
        pass
    try:
        STREAM_RX.stop()
    except Exception:
        pass


def _is_pid_alive(pid):
    if pid <= 1:
        return False
    if sys.platform == 'win32':
        try:
            import ctypes
            from ctypes import wintypes
            PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
            STILL_ACTIVE = 259
            k32 = ctypes.windll.kernel32
            h = k32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, int(pid))
            if not h:
                return False
            try:
                code = wintypes.DWORD(0)
                if not k32.GetExitCodeProcess(h, ctypes.byref(code)):
                    return False
                return code.value == STILL_ACTIVE
            finally:
                k32.CloseHandle(h)
        except Exception:
            return False
    try:
        if os.getppid() == 1:
            return False
        os.kill(pid, 0)
        return True
    except OSError:
        return False


def _start_parent_watchdog():
    """Exit cleanly if a native desktop launcher terminates while the Flask backend is running."""
    ppid = safe_int(os.environ.get('C360_PARENT_PID', 0), 0)
    if ppid <= 1:
        return

    def _watch():
        while True:
            time.sleep(2.0)
            if not _is_pid_alive(ppid):
                cancel_all_background_work()
                os._exit(0)

    threading.Thread(target=_watch, daemon=True).start()


def _pick_listen_port():
    """Select the configured port or scan 5000..5050 for an available loopback port."""
    env_port = os.environ.get('C360_PORT') or os.environ.get('PORT')
    if env_port:
        return safe_int(env_port, 5000)
    for candidate in range(5000, 5051):
        sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        try:
            sock.bind(('127.0.0.1', candidate))
            return candidate
        except OSError:
            continue
        finally:
            sock.close()
    return 5000


_BG_SERVICES_STARTED = False
_BG_SERVICES_LOCK = threading.Lock()


def start_background_services():
    """Start instant background library scan, LAN PC Companion Server (UDP 36000 + HTTP 36001),
    and Audio/Video Stream Receiver (UDP 36002 + TCP 36003). Idempotent and called by both
    direct `app.py` execution (macOS/CLI) and `windows/launcher.py` (`360Central.exe`).
    """
    global _BG_SERVICES_STARTED
    with _BG_SERVICES_LOCK:
        if _BG_SERVICES_STARTED:
            return
        _BG_SERVICES_STARTED = True

    try:
        _start_background_library_scan(force=False)
    except Exception:
        pass

    try:
        if COMPANION_MGR.is_enabled():
            COMPANION_MGR.start_udp_responder()
            COMPANION_MGR.start_http_listener(app)
            if not STREAM_RX.is_running():
                STREAM_RX.start()
            ccfg = COMPANION_MGR.get_server_config()
            print(f"  LAN Companion ON  : http://{ccfg['host_ip']}:{ccfg['http_port']} (UDP {ccfg['udp_port']}, PIN {ccfg['pin']})")
        elif _OBS_STREAM_ENABLED and not STREAM_RX.is_running():
            STREAM_RX.start()
    except Exception:
        pass


if __name__ == '__main__':
    import signal as _signal

    def _on_sigterm(_signum, _frame):
        try:
            cancel_all_background_work()
        except Exception:
            pass
        sys.exit(0)

    try:
        _signal.signal(_signal.SIGTERM, _on_sigterm)
    except Exception:
        pass
    _start_parent_watchdog()
    debug_mode = False if IS_FROZEN else (os.environ.get('FLASK_DEBUG', '').lower() in ('1', 'true', 'yes'))
    port = _pick_listen_port()
    print("=" * 60)
    print("  360Central - Unified Xbox 360, Xbox OG & Salvia Hub")
    print("=" * 60)
    print(f"  Data directory    : {DATA_DIR}")
    print(f"  Base directory    : {BASE_DOWNLOAD_DIR}")
    print(f"  Supported systems : {len(CONSOLE_CONFIG)}")
    print(f"  iso2god CLI found : {bool(x360.find_iso2god_cli())}")
    print("=" * 60)
    print(f"\n  Starting server on http://127.0.0.1:{port}")
    print("  Press Ctrl+C to stop\n")
    print("=" * 60)

    start_background_services()

    app.run(debug=debug_mode, host='127.0.0.1', port=port, threaded=True, use_reloader=False if IS_DESKTOP_APP else debug_mode)
