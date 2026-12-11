"""
360Central Windows Native Desktop App Launcher (`windows/launcher.py`)
Entry point for the standalone Windows executable (`360Central.exe`).
- Hosts a native dark-themed Windows 10/11 desktop window with embedded Microsoft Edge WebView2
  (the Windows counterpart to macOS Cocoa + WKWebView) and the 360Central icon in the title bar,
  Alt+Tab switcher, Windows Taskbar, and System Tray
- Starts the embedded Flask backend on a free loopback port (with Werkzeug graceful shutdown)
- Redirects stdout/stderr safely to a rotating log file for windowed (--noconsole) builds
- Prevents duplicate instances (restores & focuses the existing native window if already running)
- Supports --portable / portable.txt mode, one-click Administrator elevation for FAT32 formatting,
  and --browser / --no-browser modes (with automatic browser fallback if WebView2 is absent)
"""

import argparse
import base64
import ctypes
from ctypes import wintypes
import html as html_lib
import json
import logging
import os
import socket
import subprocess
import sys
import threading
import time
import urllib.parse
import urllib.request
import webbrowser

APP_NAME = '360Central'
APP_VERSION = '0.0.17-beta'
APP_USER_MODEL_ID = '360Central.Desktop.App'

IS_FROZEN = bool(getattr(sys, 'frozen', False))
if IS_FROZEN:
    EXE_DIR = os.path.dirname(os.path.abspath(sys.executable))
    RESOURCE_DIR = getattr(sys, '_MEIPASS', EXE_DIR)
else:
    EXE_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    RESOURCE_DIR = EXE_DIR
    if EXE_DIR not in sys.path:
        sys.path.insert(0, EXE_DIR)


# ============ Splash & Error HTML (matches macos/360CentralApp.m) ============

def _build_splash_html():
    logo_html = ''
    for cand in (
        os.path.join(RESOURCE_DIR, 'static', 'app_logo.png'),
        os.path.join(EXE_DIR, 'static', 'app_logo.png'),
    ):
        if os.path.isfile(cand):
            try:
                with open(cand, 'rb') as f:
                    b64 = base64.b64encode(f.read()).decode('ascii')
                logo_html = f'<img class="logo" src="data:image/png;base64,{b64}" alt="360Central">'
                break
            except OSError:
                pass
    return f"""<!doctype html>
<html>
<head>
<meta charset="utf-8">
<style>
  html, body {{
    margin: 0; height: 100vh; overflow: hidden;
    display: flex; flex-direction: column; align-items: center; justify-content: center;
    background: #0d1117; color: #e6edf3;
    font-family: "Segoe UI", system-ui, -apple-system, sans-serif;
    user-select: none;
  }}
  .logo {{ max-width: 230px; width: 62%; height: auto; margin-bottom: 20px; display: block; }}
  .spin {{
    width: 28px; height: 28px;
    border: 3px solid #30363d; border-top-color: #3fb950;
    border-radius: 50%; animation: spin 0.7s linear infinite;
    margin-bottom: 14px;
  }}
  @keyframes spin {{ to {{ transform: rotate(360deg); }} }}
  strong {{ font-size: 16px; font-weight: 600; letter-spacing: 0.2px; }}
  p {{ color: #8b949e; font-size: 13px; margin: 6px 0 0; }}
</style>
</head>
<body>
  {logo_html}
  <div class="spin"></div>
  <strong>Starting 360Central...</strong>
  <p>Initializing local library &amp; tools</p>
</body>
</html>"""


SPLASH_HTML = _build_splash_html()


def _build_error_html(title, detail, log_path):
    log_text = '(no backend log output)'
    try:
        if log_path and os.path.isfile(log_path):
            with open(log_path, 'r', encoding='utf-8', errors='replace') as f:
                raw = f.read()
            if raw:
                log_text = raw[-4000:]
    except OSError:
        pass
    return (
        '<!doctype html><html><head><meta charset="utf-8"><style>'
        'body{margin:0;padding:36px;background:#0d1117;color:#e6edf3;font-family:"Segoe UI",system-ui,sans-serif;}'
        '.card{max-width:760px;margin:40px auto;background:#161b22;border:1px solid #30363d;border-radius:12px;padding:24px;}'
        'h2{margin:0 0 8px;color:#f85149;}p{color:#8b949e;font-size:14px;line-height:1.5;}'
        'pre{background:#0d1117;border:1px solid #30363d;border-radius:8px;padding:12px;overflow:auto;max-height:320px;font-size:12px;color:#c9d1d9;white-space:pre-wrap;}'
        '</style></head><body><div class="card">'
        f'<h2>{html_lib.escape(str(title))}</h2>'
        f'<p>{html_lib.escape(str(detail))}</p>'
        f'<pre>{html_lib.escape(log_text)}</pre>'
        f'<p>Log file: <code>{html_lib.escape(str(log_path or ""))}</code></p>'
        '</div></body></html>'
    )


# ============ Windows OS Helpers ============

def _set_app_user_model_id():
    """Assign an explicit AppUserModelID so Windows Taskbar groups & pins 360Central with its own icon."""
    if sys.platform != 'win32':
        return
    try:
        ctypes.windll.shell32.SetCurrentProcessExplicitAppUserModelID(APP_USER_MODEL_ID)
    except Exception:
        pass


def _find_icon_path():
    for candidate in (
        os.path.join(RESOURCE_DIR, 'windows', 'AppIcon.ico'),
        os.path.join(RESOURCE_DIR, 'AppIcon.ico'),
        os.path.join(EXE_DIR, 'windows', 'AppIcon.ico'),
    ):
        if os.path.isfile(candidate):
            return candidate
    return None


_CACHED_WINDOW_ICONS = {}


def _apply_dark_window_chrome(hwnd, icon_path=None):
    """Force Windows 10/11 dark title bar (#0d1117) and crisp small/large 360Central icons on an HWND."""
    if sys.platform != 'win32' or not hwnd:
        return
    try:
        dwmapi = ctypes.windll.dwmapi
        dwmapi.DwmSetWindowAttribute.argtypes = [
            wintypes.HWND, wintypes.DWORD, ctypes.c_void_p, wintypes.DWORD
        ]
        dwmapi.DwmSetWindowAttribute.restype = ctypes.c_long

        def _set_dwm_int(attr, value):
            v = ctypes.c_int(value)
            dwmapi.DwmSetWindowAttribute(wintypes.HWND(hwnd), attr, ctypes.byref(v), ctypes.sizeof(v))

        # Immersive dark mode (20 on Win10 20H1+/Win11, 19 on older Win10)
        _set_dwm_int(20, 1)
        _set_dwm_int(19, 1)
        # Win11 exact title bar color matching #0d1117 (COLORREF = 0x00BBGGRR)
        _set_dwm_int(35, 0x0017110D)  # DWMWA_CAPTION_COLOR = #0d1117
        _set_dwm_int(36, 0x00F3EDE6)  # DWMWA_TEXT_COLOR    = #e6edf3
        _set_dwm_int(34, 0x003D3630)  # DWMWA_BORDER_COLOR  = #30363d
    except Exception:
        pass

    if icon_path and os.path.isfile(icon_path):
        try:
            user32 = ctypes.windll.user32
            user32.LoadImageW.argtypes = [
                wintypes.HINSTANCE, wintypes.LPCWSTR, wintypes.UINT,
                ctypes.c_int, ctypes.c_int, wintypes.UINT,
            ]
            user32.LoadImageW.restype = wintypes.HANDLE
            user32.SendMessageW.argtypes = [wintypes.HWND, wintypes.UINT, ctypes.c_size_t, ctypes.c_ssize_t]
            user32.SendMessageW.restype = ctypes.c_ssize_t

            WM_SETICON = 0x0080
            IMAGE_ICON = 1
            LR_LOADFROMFILE = 0x0010
            cached = _CACHED_WINDOW_ICONS.get(icon_path)
            if cached is None:
                h_small = user32.LoadImageW(None, icon_path, IMAGE_ICON, 16, 16, LR_LOADFROMFILE)
                h_big = user32.LoadImageW(None, icon_path, IMAGE_ICON, 48, 48, LR_LOADFROMFILE)
                cached = (h_small, h_big)
                _CACHED_WINDOW_ICONS[icon_path] = cached
            else:
                h_small, h_big = cached
            if h_small:
                user32.SendMessageW(wintypes.HWND(hwnd), WM_SETICON, 0, h_small)
            if h_big:
                user32.SendMessageW(wintypes.HWND(hwnd), WM_SETICON, 1, h_big)
        except Exception:
            pass


def _bring_hwnd_to_front(hwnd):
    if sys.platform != 'win32' or not hwnd:
        return
    try:
        user32 = ctypes.windll.user32
        SW_RESTORE = 9
        SW_SHOW = 5
        if user32.IsIconic(wintypes.HWND(hwnd)):
            user32.ShowWindow(wintypes.HWND(hwnd), SW_RESTORE)
        else:
            user32.ShowWindow(wintypes.HWND(hwnd), SW_SHOW)
        user32.SetForegroundWindow(wintypes.HWND(hwnd))
    except Exception:
        pass


def _is_windows_admin():
    if sys.platform != 'win32':
        return False
    try:
        return bool(ctypes.windll.shell32.IsUserAnAdmin())
    except Exception:
        return False


def _show_error_box(title, message):
    if sys.platform == 'win32':
        try:
            MB_OK = 0x0
            MB_ICONERROR = 0x10
            MB_TOPMOST = 0x40000
            ctypes.windll.user32.MessageBoxW(None, str(message), str(title), MB_OK | MB_ICONERROR | MB_TOPMOST)
            return
        except Exception:
            pass
    sys.stderr.write(f'{title}: {message}\n')


def _is_pid_running(pid):
    if pid <= 1 or sys.platform != 'win32':
        return False
    PROCESS_QUERY_LIMITED_INFORMATION = 0x1000
    STILL_ACTIVE = 259
    k32 = ctypes.windll.kernel32
    handle = k32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, int(pid))
    if not handle:
        return False
    try:
        code = wintypes.DWORD(0)
        if not k32.GetExitCodeProcess(handle, ctypes.byref(code)):
            return False
        return code.value == STILL_ACTIVE
    finally:
        k32.CloseHandle(handle)


def _detect_portable_mode(cli_portable):
    if cli_portable:
        return True
    if os.environ.get('C360_PORTABLE', '').strip().lower() in ('1', 'true', 'yes'):
        return True
    for marker in ('portable.txt', '.portable'):
        if os.path.isfile(os.path.join(EXE_DIR, marker)):
            return True
    return False


def _configure_paths(args):
    """Resolve and export C360_DATA_DIR / C360_DOWNLOAD_DIR before importing app.py."""
    os.environ['C360_WINDOWS_APP'] = '1'
    portable = _detect_portable_mode(args.portable)

    if args.data_dir:
        data_dir = os.path.abspath(os.path.expanduser(args.data_dir))
    elif os.environ.get('C360_DATA_DIR', '').strip():
        data_dir = os.path.abspath(os.path.expanduser(os.environ['C360_DATA_DIR'].strip()))
    elif portable:
        data_dir = os.path.join(EXE_DIR, 'data')
    else:
        local_app = os.environ.get('LOCALAPPDATA', '').strip()
        if local_app:
            data_dir = os.path.join(local_app, APP_NAME)
        else:
            data_dir = os.path.join(os.path.expanduser('~'), 'AppData', 'Local', APP_NAME)

    if args.download_dir:
        dl_dir = os.path.abspath(os.path.expanduser(args.download_dir))
    elif os.environ.get('C360_DOWNLOAD_DIR', '').strip():
        dl_dir = os.path.abspath(os.path.expanduser(os.environ['C360_DOWNLOAD_DIR'].strip()))
    elif portable:
        dl_dir = os.path.join(EXE_DIR, 'downloads')
    else:
        dl_dir = os.path.join(os.path.expanduser('~'), 'Downloads', APP_NAME)

    os.environ['C360_DATA_DIR'] = data_dir
    os.environ['C360_DOWNLOAD_DIR'] = dl_dir
    os.makedirs(data_dir, exist_ok=True)
    os.makedirs(dl_dir, exist_ok=True)
    return data_dir, dl_dir, portable


class _TeeStream:
    """Safe text stream writing to the backend log file (and optional console stream)."""
    encoding = 'utf-8'

    def __init__(self, log_file, console_stream=None):
        self._log_file = log_file
        self._console = console_stream
        self._lock = threading.Lock()

    def write(self, data):
        if not data:
            return 0
        with self._lock:
            try:
                self._log_file.write(data)
                self._log_file.flush()
            except Exception:
                pass
            if self._console is not None:
                try:
                    self._console.write(data)
                    self._console.flush()
                except Exception:
                    pass
        return len(data)

    def flush(self):
        with self._lock:
            try:
                self._log_file.flush()
            except Exception:
                pass
            if self._console is not None:
                try:
                    self._console.flush()
                except Exception:
                    pass

    def isatty(self):
        return False


def _setup_logging(data_dir):
    logs_dir = os.path.join(data_dir, 'logs')
    os.makedirs(logs_dir, exist_ok=True)
    log_path = os.path.join(logs_dir, 'backend.log')

    try:
        if os.path.isfile(log_path) and os.path.getsize(log_path) > 5 * 1024 * 1024:
            prev_path = os.path.join(logs_dir, 'backend.log.1')
            if os.path.isfile(prev_path):
                os.remove(prev_path)
            os.replace(log_path, prev_path)
    except OSError:
        pass

    log_handle = open(log_path, 'a', encoding='utf-8', errors='replace')
    log_handle.write(f'\n===== 360Central Windows Launch ({time.strftime("%Y-%m-%d %H:%M:%S")}) =====\n')
    log_handle.flush()

    orig_stdout = sys.stdout if hasattr(sys.stdout, 'write') else None
    orig_stderr = sys.stderr if hasattr(sys.stderr, 'write') else None
    sys.stdout = _TeeStream(log_handle, orig_stdout)
    sys.stderr = _TeeStream(log_handle, orig_stderr)

    logging.basicConfig(
        level=logging.INFO,
        stream=sys.stderr,
        format='%(asctime)s [%(levelname)s] %(name)s: %(message)s',
        force=True,
    )
    return log_path, log_handle


def _probe_health(port, timeout=1.0):
    url = f'http://127.0.0.1:{port}/api/health'
    try:
        opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
        req = urllib.request.Request(url, headers={'User-Agent': '360Central-Launcher'})
        with opener.open(req, timeout=timeout) as resp:
            if resp.status == 200:
                payload = json.loads(resp.read().decode('utf-8', errors='replace'))
                if payload.get('ok') and payload.get('app') == APP_NAME:
                    return True
    except Exception:
        pass
    return False


def _pick_free_port(preferred_port=0):
    if preferred_port and preferred_port > 0:
        return int(preferred_port)
    env_port = os.environ.get('C360_PORT') or os.environ.get('PORT')
    if env_port:
        try:
            p = int(env_port)
            if 1024 <= p <= 65535:
                return p
        except ValueError:
            pass
    for candidate in range(5000, 5051):
        sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        try:
            sock.bind(('127.0.0.1', candidate))
            return candidate
        except OSError:
            continue
        finally:
            sock.close()
    sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    try:
        sock.bind(('127.0.0.1', 0))
        return sock.getsockname()[1]
    finally:
        sock.close()


def _open_path_in_explorer(path):
    try:
        os.makedirs(path, exist_ok=True)
    except OSError:
        pass
    try:
        os.startfile(path)
    except Exception:
        subprocess.Popen(['explorer.exe', path], close_fds=True)


def _open_file_default(path):
    if os.path.isfile(path):
        try:
            os.startfile(path)
        except Exception:
            subprocess.Popen(['notepad.exe', path], close_fds=True)


# ============ Native Win32 System Tray Host (Zero External Dependencies) ============

class Win32TrayHost:
    """Native Win32 message-window + Shell_NotifyIconW tray host with context menu & single-instance restore."""

    WM_NULL = 0x0000
    WM_DESTROY = 0x0002
    WM_CLOSE = 0x0010
    WM_QUERYENDSESSION = 0x0011
    WM_ENDSESSION = 0x0016
    WM_COMMAND = 0x0111
    WM_LBUTTONUP = 0x0202
    WM_LBUTTONDBLCLK = 0x0203
    WM_RBUTTONUP = 0x0205
    WM_CONTEXTMENU = 0x007B
    WM_APP = 0x8000
    WM_TRAYICON = WM_APP + 1
    WM_RESTORE_WINDOW = WM_APP + 2

    NIM_ADD = 0x00000000
    NIM_MODIFY = 0x00000001
    NIM_DELETE = 0x00000002

    NIF_MESSAGE = 0x00000001
    NIF_ICON = 0x00000002
    NIF_TIP = 0x00000004
    NIF_INFO = 0x00000010
    NIIF_INFO = 0x00000001

    IMAGE_ICON = 1
    LR_LOADFROMFILE = 0x00000010

    MF_STRING = 0x00000000
    MF_SEPARATOR = 0x00000800
    MF_GRAYED = 0x00000001
    TPM_LEFTALIGN = 0x0000
    TPM_BOTTOMALIGN = 0x0020
    TPM_RIGHTBUTTON = 0x0002

    ID_OPEN_APP = 1001
    ID_OPEN_BROWSER = 1002
    ID_OPEN_DOWNLOADS = 1003
    ID_OPEN_DATA = 1004
    ID_VIEW_LOG = 1005
    ID_RESTART_ADMIN = 1006
    ID_QUIT = 1007

    def __init__(self, port, on_open_app, on_open_browser, on_open_downloads,
                 on_open_data, on_view_log, on_restart_admin, on_quit, on_ready=None):
        self.port = port
        self.on_open_app = on_open_app
        self.on_open_browser = on_open_browser
        self.on_open_downloads = on_open_downloads
        self.on_open_data = on_open_data
        self.on_view_log = on_view_log
        self.on_restart_admin = on_restart_admin
        self.on_quit = on_quit
        self.on_ready = on_ready

        self.hwnd = None
        self.hicon = None
        self._own_icon = False
        self._wndproc_ref = None
        self._taskbar_created_msg = 0
        self._closed = False

    def _define_win32_types(self):
        LRESULT = ctypes.c_ssize_t
        WPARAM = ctypes.c_size_t
        LPARAM = ctypes.c_ssize_t

        class GUID(ctypes.Structure):
            _fields_ = [
                ('Data1', wintypes.DWORD),
                ('Data2', wintypes.WORD),
                ('Data3', wintypes.WORD),
                ('Data4', ctypes.c_ubyte * 8),
            ]

        class WNDCLASSEXW(ctypes.Structure):
            _fields_ = [
                ('cbSize', wintypes.UINT),
                ('style', wintypes.UINT),
                ('lpfnWndProc', ctypes.c_void_p),
                ('cbClsExtra', ctypes.c_int),
                ('cbWndExtra', ctypes.c_int),
                ('hInstance', wintypes.HINSTANCE),
                ('hIcon', wintypes.HICON),
                ('hCursor', wintypes.HANDLE),
                ('hbrBackground', wintypes.HBRUSH),
                ('lpszMenuName', wintypes.LPCWSTR),
                ('lpszClassName', wintypes.LPCWSTR),
                ('hIconSm', wintypes.HICON),
            ]

        class NOTIFYICONDATAW(ctypes.Structure):
            _fields_ = [
                ('cbSize', wintypes.DWORD),
                ('hWnd', wintypes.HWND),
                ('uID', wintypes.UINT),
                ('uFlags', wintypes.UINT),
                ('uCallbackMessage', wintypes.UINT),
                ('hIcon', wintypes.HICON),
                ('szTip', ctypes.c_wchar * 128),
                ('dwState', wintypes.DWORD),
                ('dwStateMask', wintypes.DWORD),
                ('szInfo', ctypes.c_wchar * 256),
                ('uTimeoutOrVersion', wintypes.UINT),
                ('szInfoTitle', ctypes.c_wchar * 64),
                ('dwInfoFlags', wintypes.DWORD),
                ('guidItem', GUID),
                ('hBalloonIcon', wintypes.HICON),
            ]

        WNDPROC = ctypes.WINFUNCTYPE(LRESULT, wintypes.HWND, wintypes.UINT, WPARAM, LPARAM)
        return LRESULT, WPARAM, LPARAM, WNDCLASSEXW, NOTIFYICONDATAW, WNDPROC

    def _load_icon(self, user32, shell32):
        icon_path = _find_icon_path()
        if icon_path:
            h = user32.LoadImageW(None, icon_path, self.IMAGE_ICON, 32, 32, self.LR_LOADFROMFILE)
            if h:
                self._own_icon = True
                return h

        if IS_FROZEN:
            small_icon = wintypes.HICON()
            large_icon = wintypes.HICON()
            count = shell32.ExtractIconExW(sys.executable, 0, ctypes.byref(large_icon), ctypes.byref(small_icon), 1)
            if count > 0:
                if large_icon.value and small_icon.value:
                    user32.DestroyIcon(large_icon)
                chosen = small_icon.value or large_icon.value
                if chosen:
                    self._own_icon = True
                    return chosen

        IDI_APPLICATION = ctypes.c_void_p(32512)
        return user32.LoadIconW(None, IDI_APPLICATION)

    def _add_tray_icon(self, shell32):
        nid = self._NOTIFYICONDATAW()
        nid.cbSize = ctypes.sizeof(self._NOTIFYICONDATAW)
        nid.hWnd = self.hwnd
        nid.uID = 1
        nid.uFlags = self.NIF_MESSAGE | self.NIF_ICON | self.NIF_TIP
        nid.uCallbackMessage = self.WM_TRAYICON
        nid.hIcon = self.hicon
        admin_tag = ' [Admin]' if _is_windows_admin() else ''
        nid.szTip = f'{APP_NAME}{admin_tag} — http://127.0.0.1:{self.port}'[:127]
        shell32.Shell_NotifyIconW(self.NIM_ADD, ctypes.byref(nid))

    def _remove_tray_icon(self):
        if not self.hwnd:
            return
        try:
            shell32 = ctypes.windll.shell32
            nid = self._NOTIFYICONDATAW()
            nid.cbSize = ctypes.sizeof(self._NOTIFYICONDATAW)
            nid.hWnd = self.hwnd
            nid.uID = 1
            shell32.Shell_NotifyIconW(self.NIM_DELETE, ctypes.byref(nid))
        except Exception:
            pass

    def show_notification(self, title, message):
        if not self.hwnd or self._closed:
            return
        try:
            shell32 = ctypes.windll.shell32
            nid = self._NOTIFYICONDATAW()
            nid.cbSize = ctypes.sizeof(self._NOTIFYICONDATAW)
            nid.hWnd = self.hwnd
            nid.uID = 1
            nid.uFlags = self.NIF_INFO
            nid.szInfoTitle = str(title)[:63]
            nid.szInfo = str(message)[:255]
            nid.dwInfoFlags = self.NIIF_INFO
            shell32.Shell_NotifyIconW(self.NIM_MODIFY, ctypes.byref(nid))
        except Exception:
            pass

    def request_quit(self):
        if self.hwnd and not self._closed:
            try:
                ctypes.windll.user32.PostMessageW(self.hwnd, self.WM_CLOSE, 0, 0)
            except Exception:
                pass

    def _show_context_menu(self, user32):
        hmenu = user32.CreatePopupMenu()
        if not hmenu:
            return
        try:
            user32.AppendMenuW(hmenu, self.MF_STRING, self.ID_OPEN_APP, f'Open {APP_NAME}')
            user32.SetMenuDefaultItem(hmenu, self.ID_OPEN_APP, False)
            user32.AppendMenuW(hmenu, self.MF_STRING, self.ID_OPEN_BROWSER, 'Open in Default Browser')
            user32.AppendMenuW(hmenu, self.MF_SEPARATOR, 0, None)
            user32.AppendMenuW(hmenu, self.MF_STRING, self.ID_OPEN_DOWNLOADS, 'Open Downloads Folder')
            user32.AppendMenuW(hmenu, self.MF_STRING, self.ID_OPEN_DATA, 'Open Data Folder')
            user32.AppendMenuW(hmenu, self.MF_STRING, self.ID_VIEW_LOG, 'View Backend Log')
            user32.AppendMenuW(hmenu, self.MF_SEPARATOR, 0, None)
            if _is_windows_admin():
                user32.AppendMenuW(hmenu, self.MF_STRING | self.MF_GRAYED, self.ID_RESTART_ADMIN, 'Running as Administrator')
            else:
                user32.AppendMenuW(hmenu, self.MF_STRING, self.ID_RESTART_ADMIN, 'Restart as Administrator (FAT32 Format)')
            user32.AppendMenuW(hmenu, self.MF_SEPARATOR, 0, None)
            user32.AppendMenuW(hmenu, self.MF_STRING, self.ID_QUIT, f'Quit {APP_NAME}')

            pt = wintypes.POINT()
            user32.GetCursorPos(ctypes.byref(pt))
            user32.SetForegroundWindow(self.hwnd)
            user32.TrackPopupMenu(
                hmenu,
                self.TPM_LEFTALIGN | self.TPM_BOTTOMALIGN | self.TPM_RIGHTBUTTON,
                pt.x, pt.y, 0, self.hwnd, None
            )
            user32.PostMessageW(self.hwnd, self.WM_NULL, 0, 0)
        finally:
            user32.DestroyMenu(hmenu)

    def run_message_loop(self):
        LRESULT, WPARAM, LPARAM, WNDCLASSEXW, NOTIFYICONDATAW, WNDPROC = self._define_win32_types()
        self._NOTIFYICONDATAW = NOTIFYICONDATAW

        user32 = ctypes.windll.user32
        kernel32 = ctypes.windll.kernel32
        shell32 = ctypes.windll.shell32

        kernel32.GetModuleHandleW.argtypes = [wintypes.LPCWSTR]
        kernel32.GetModuleHandleW.restype = wintypes.HMODULE
        user32.DefWindowProcW.argtypes = [wintypes.HWND, wintypes.UINT, WPARAM, LPARAM]
        user32.DefWindowProcW.restype = LRESULT
        user32.RegisterClassExW.argtypes = [ctypes.POINTER(WNDCLASSEXW)]
        user32.RegisterClassExW.restype = wintypes.ATOM
        user32.CreateWindowExW.argtypes = [
            wintypes.DWORD, wintypes.LPCWSTR, wintypes.LPCWSTR, wintypes.DWORD,
            ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
            wintypes.HWND, wintypes.HMENU, wintypes.HINSTANCE, wintypes.LPVOID,
        ]
        user32.CreateWindowExW.restype = wintypes.HWND
        user32.LoadImageW.argtypes = [
            wintypes.HINSTANCE, wintypes.LPCWSTR, wintypes.UINT,
            ctypes.c_int, ctypes.c_int, wintypes.UINT,
        ]
        user32.LoadImageW.restype = wintypes.HANDLE
        user32.LoadIconW.argtypes = [wintypes.HINSTANCE, ctypes.c_void_p]
        user32.LoadIconW.restype = wintypes.HICON
        user32.DestroyIcon.argtypes = [wintypes.HICON]
        user32.DestroyIcon.restype = wintypes.BOOL
        user32.CreatePopupMenu.argtypes = []
        user32.CreatePopupMenu.restype = wintypes.HMENU
        user32.AppendMenuW.argtypes = [wintypes.HMENU, wintypes.UINT, ctypes.c_size_t, wintypes.LPCWSTR]
        user32.AppendMenuW.restype = wintypes.BOOL
        user32.SetMenuDefaultItem.argtypes = [wintypes.HMENU, wintypes.UINT, wintypes.UINT]
        user32.SetMenuDefaultItem.restype = wintypes.BOOL
        user32.TrackPopupMenu.argtypes = [
            wintypes.HMENU, wintypes.UINT, ctypes.c_int, ctypes.c_int,
            ctypes.c_int, wintypes.HWND, ctypes.c_void_p,
        ]
        user32.TrackPopupMenu.restype = wintypes.BOOL
        user32.DestroyMenu.argtypes = [wintypes.HMENU]
        user32.DestroyMenu.restype = wintypes.BOOL
        user32.SetForegroundWindow.argtypes = [wintypes.HWND]
        user32.SetForegroundWindow.restype = wintypes.BOOL
        user32.GetCursorPos.argtypes = [ctypes.POINTER(wintypes.POINT)]
        user32.GetCursorPos.restype = wintypes.BOOL
        user32.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, WPARAM, LPARAM]
        user32.PostMessageW.restype = wintypes.BOOL
        user32.DestroyWindow.argtypes = [wintypes.HWND]
        user32.DestroyWindow.restype = wintypes.BOOL
        user32.PostQuitMessage.argtypes = [ctypes.c_int]
        user32.PostQuitMessage.restype = None
        user32.RegisterWindowMessageW.argtypes = [wintypes.LPCWSTR]
        user32.RegisterWindowMessageW.restype = wintypes.UINT
        user32.GetMessageW.argtypes = [ctypes.POINTER(wintypes.MSG), wintypes.HWND, wintypes.UINT, wintypes.UINT]
        user32.GetMessageW.restype = wintypes.BOOL
        user32.TranslateMessage.argtypes = [ctypes.POINTER(wintypes.MSG)]
        user32.TranslateMessage.restype = wintypes.BOOL
        user32.DispatchMessageW.argtypes = [ctypes.POINTER(wintypes.MSG)]
        user32.DispatchMessageW.restype = LRESULT
        shell32.Shell_NotifyIconW.argtypes = [wintypes.DWORD, ctypes.POINTER(NOTIFYICONDATAW)]
        shell32.Shell_NotifyIconW.restype = wintypes.BOOL
        shell32.ExtractIconExW.argtypes = [
            wintypes.LPCWSTR, ctypes.c_int,
            ctypes.POINTER(wintypes.HICON), ctypes.POINTER(wintypes.HICON), wintypes.UINT,
        ]
        shell32.ExtractIconExW.restype = wintypes.UINT

        self._taskbar_created_msg = user32.RegisterWindowMessageW('TaskbarCreated')

        def _wndproc(hwnd, msg, wparam, lparam):
            if msg == self.WM_TRAYICON:
                event = lparam & 0xFFFF
                if event in (self.WM_LBUTTONUP, self.WM_LBUTTONDBLCLK):
                    threading.Thread(target=self.on_open_app, daemon=True).start()
                    return 0
                if event in (self.WM_RBUTTONUP, self.WM_CONTEXTMENU):
                    self._show_context_menu(user32)
                    return 0
            elif msg == self.WM_RESTORE_WINDOW:
                threading.Thread(target=self.on_open_app, daemon=True).start()
                return 0
            elif msg == self.WM_COMMAND:
                cmd_id = wparam & 0xFFFF
                if cmd_id == self.ID_OPEN_APP:
                    threading.Thread(target=self.on_open_app, daemon=True).start()
                elif cmd_id == self.ID_OPEN_BROWSER:
                    threading.Thread(target=self.on_open_browser, daemon=True).start()
                elif cmd_id == self.ID_OPEN_DOWNLOADS:
                    threading.Thread(target=self.on_open_downloads, daemon=True).start()
                elif cmd_id == self.ID_OPEN_DATA:
                    threading.Thread(target=self.on_open_data, daemon=True).start()
                elif cmd_id == self.ID_VIEW_LOG:
                    threading.Thread(target=self.on_view_log, daemon=True).start()
                elif cmd_id == self.ID_RESTART_ADMIN:
                    threading.Thread(target=self.on_restart_admin, daemon=True).start()
                elif cmd_id == self.ID_QUIT:
                    threading.Thread(target=self.on_quit, daemon=True).start()
                return 0
            elif self._taskbar_created_msg and msg == self._taskbar_created_msg:
                self._add_tray_icon(shell32)
                return 0
            elif msg in (self.WM_CLOSE, self.WM_ENDSESSION):
                user32.DestroyWindow(hwnd)
                return 0
            elif msg == self.WM_QUERYENDSESSION:
                return 1
            elif msg == self.WM_DESTROY:
                self._closed = True
                self._remove_tray_icon()
                user32.PostQuitMessage(0)
                return 0
            return user32.DefWindowProcW(hwnd, msg, wparam, lparam)

        self._wndproc_ref = WNDPROC(_wndproc)
        hinstance = kernel32.GetModuleHandleW(None)
        class_name = f'360CentralTrayWindow_{os.getpid()}'

        wc = WNDCLASSEXW()
        wc.cbSize = ctypes.sizeof(WNDCLASSEXW)
        wc.lpfnWndProc = ctypes.cast(self._wndproc_ref, ctypes.c_void_p).value
        wc.hInstance = hinstance
        wc.lpszClassName = class_name
        user32.RegisterClassExW(ctypes.byref(wc))

        self.hwnd = user32.CreateWindowExW(
            0, class_name, f'{APP_NAME}TrayHost', 0,
            0, 0, 0, 0, None, None, hinstance, None
        )
        if not self.hwnd:
            raise RuntimeError('Failed to create Win32 tray message window.')

        # Allow non-elevated secondary launches to restore an elevated (Admin) instance across Windows UIPI
        try:
            MSGFLT_ALLOW = 1
            user32.ChangeWindowMessageFilterEx.argtypes = [
                wintypes.HWND, wintypes.UINT, wintypes.DWORD, ctypes.c_void_p
            ]
            user32.ChangeWindowMessageFilterEx.restype = wintypes.BOOL
            user32.ChangeWindowMessageFilterEx(wintypes.HWND(self.hwnd), self.WM_RESTORE_WINDOW, MSGFLT_ALLOW, None)
        except Exception:
            pass

        self.hicon = self._load_icon(user32, shell32)
        self._add_tray_icon(shell32)
        if self.on_ready:
            try:
                self.on_ready(int(self.hwnd))
            except Exception:
                pass

        msg = wintypes.MSG()
        try:
            while user32.GetMessageW(ctypes.byref(msg), None, 0, 0) > 0:
                user32.TranslateMessage(ctypes.byref(msg))
                user32.DispatchMessageW(ctypes.byref(msg))
        finally:
            self._closed = True
            self._remove_tray_icon()
            if self._own_icon and self.hicon:
                user32.DestroyIcon(self.hicon)
                self.hicon = None


# ============ Single-Instance Helpers ============

def _parse_args(argv):
    parser = argparse.ArgumentParser(prog='360Central', description='360Central Windows Desktop App')
    parser.add_argument('--port', type=int, default=0, help='Local loopback port (default: auto 5000..5050)')
    parser.add_argument('--browser', action='store_true', help='Open UI in default web browser instead of native window')
    parser.add_argument('--no-browser', action='store_true', help='Start server in tray without opening UI automatically')
    parser.add_argument('--portable', action='store_true', help='Store config, cache, logs & downloads next to 360Central.exe')
    parser.add_argument('--data-dir', default='', help='Override app data directory (C360_DATA_DIR)')
    parser.add_argument('--download-dir', default='', help='Override default downloads directory (C360_DOWNLOAD_DIR)')
    parser.add_argument('--wait-pid', type=int, default=0, help=argparse.SUPPRESS)
    parser.add_argument('--version', action='version', version=f'{APP_NAME} {APP_VERSION}')
    return parser.parse_args(argv)


def _check_existing_instance(instance_file):
    if not os.path.isfile(instance_file):
        return None
    try:
        with open(instance_file, 'r', encoding='utf-8') as f:
            info = json.load(f)
        port = int(info.get('port', 0))
        if port > 0 and _probe_health(port, timeout=0.8):
            return info
    except Exception:
        pass
    return None


def _write_instance_file(instance_file, port, tray_hwnd=0):
    try:
        with open(instance_file, 'w', encoding='utf-8') as f:
            json.dump({
                'pid': os.getpid(),
                'port': port,
                'tray_hwnd': int(tray_hwnd or 0),
                'url': f'http://127.0.0.1:{port}/',
            }, f)
    except OSError:
        pass


def _remove_instance_file(instance_file):
    try:
        if os.path.isfile(instance_file):
            with open(instance_file, 'r', encoding='utf-8') as f:
                info = json.load(f)
            if int(info.get('pid', -1)) == os.getpid():
                os.remove(instance_file)
    except Exception:
        pass


def _has_native_webview2():
    """Return True if pywebview is installed and WebView2 / EdgeChromium is available."""
    if sys.platform != 'win32':
        return False
    try:
        import webview  # noqa: F401
        from webview.platforms import winforms as _wf
        return bool(getattr(_wf, 'is_chromium', False))
    except Exception:
        return False


def main(argv=None):
    _set_app_user_model_id()
    args = _parse_args(sys.argv[1:] if argv is None else argv)

    # If restarted as Administrator, wait briefly for previous instance to release its port
    if args.wait_pid > 1:
        deadline = time.monotonic() + 8.0
        while time.monotonic() < deadline and _is_pid_running(args.wait_pid):
            time.sleep(0.15)

    data_dir, dl_dir, portable = _configure_paths(args)
    instance_file = os.path.join(data_dir, 'instance.json')

    # Single-instance handoff: restore existing native window (or open its URL) if already running
    existing = _check_existing_instance(instance_file)
    if existing:
        existing_port = int(existing.get('port', 0))
        existing_url = f'http://127.0.0.1:{existing_port}/'
        tray_hwnd = int(existing.get('tray_hwnd', 0))
        if not args.no_browser:
            if args.browser or not tray_hwnd:
                webbrowser.open(existing_url)
            else:
                try:
                    u32 = ctypes.windll.user32
                    u32.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, ctypes.c_size_t, ctypes.c_ssize_t]
                    u32.PostMessageW.restype = wintypes.BOOL
                    posted = u32.PostMessageW(
                        wintypes.HWND(tray_hwnd), Win32TrayHost.WM_RESTORE_WINDOW, 0, 0
                    )
                    if not posted:
                        webbrowser.open(existing_url)
                except Exception:
                    webbrowser.open(existing_url)
        return 0

    log_path, log_handle = _setup_logging(data_dir)
    logger = logging.getLogger('c360_launcher')
    icon_path = _find_icon_path()

    port = _pick_free_port(args.port)
    app_url = f'http://127.0.0.1:{port}/'
    use_native_window = (not args.browser) and (not args.no_browser) and _has_native_webview2()

    logger.info(
        'Starting 360Central v%s on %s (native_webview2=%s, portable=%s, admin=%s, data_dir=%s)',
        APP_VERSION, app_url, use_native_window, portable, _is_windows_admin(), data_dir,
    )

    state = {
        'app_mod': None,
        'server': None,
        'tray': None,
        'window': None,
        'force_quit': False,
        'tray_hwnd': 0,
        'backend_error': '',
    }
    backend_ready_ev = threading.Event()
    shutdown_once = threading.Event()

    def start_backend_thread():
        try:
            import app as c360_app
            from werkzeug.serving import make_server
            state['app_mod'] = c360_app
            # Start background library scan, automatic LAN PC Companion Server (UDP 36000 + HTTP 36001),
            # and Audio/Video Stream Receiver (UDP 36002 + TCP 36003) immediately on Windows launch!
            if hasattr(c360_app, 'start_background_services'):
                c360_app.start_background_services()
            srv = make_server('127.0.0.1', port, c360_app.app, threaded=True)
            state['server'] = srv
            threading.Thread(target=srv.serve_forever, name='c360-http', daemon=True).start()

            for _ in range(150):
                if _probe_health(port, timeout=0.5):
                    _write_instance_file(instance_file, port, state['tray_hwnd'])
                    backend_ready_ev.set()
                    return
                time.sleep(0.1)

            state['backend_error'] = f'Local server on port {port} did not respond within 15 seconds.'
        except Exception as exc:
            logger.exception('Failed to start 360Central backend')
            state['backend_error'] = str(exc)
        backend_ready_ev.set()

    def do_shutdown():
        if shutdown_once.is_set():
            return
        shutdown_once.set()
        logger.info('Shutting down 360Central...')
        app_mod = state['app_mod']
        if app_mod is not None:
            try:
                app_mod.cancel_all_background_work()
            except Exception:
                pass
        _remove_instance_file(instance_file)
        tray = state['tray']
        if tray is not None:
            try:
                tray._remove_tray_icon()
                tray.request_quit()
            except Exception:
                pass
        srv = state['server']
        if srv is not None:
            # Shut down Werkzeug non-blockingly so keep-alive / polling sockets never stall exit
            def _stop_http():
                try:
                    srv.shutdown()
                except Exception:
                    pass
                try:
                    srv.server_close()
                except Exception:
                    pass

            stopper = threading.Thread(target=_stop_http, daemon=True)
            stopper.start()
            stopper.join(timeout=0.35)
            try:
                srv.server_close()
            except Exception:
                pass
        try:
            log_handle.flush()
        except Exception:
            pass

    def focus_or_open_app():
        win = state['window']
        if win is not None:
            try:
                win.show()
                win.restore()
            except Exception:
                pass
            try:
                native = getattr(win, 'native', None)
                if native is not None:
                    hwnd = int(native.Handle.ToInt64())
                    _apply_dark_window_chrome(hwnd, icon_path)
                    _bring_hwnd_to_front(hwnd)
            except Exception:
                pass
            return
        webbrowser.open(app_url)

    def open_default_browser():
        webbrowser.open(app_url)

    def quit_from_tray():
        state['force_quit'] = True
        win = state['window']
        if win is not None:
            try:
                native = getattr(win, 'native', None)
                if native is not None:
                    from System import Action
                    native.BeginInvoke(Action(lambda: native.Hide()))
            except Exception:
                pass
            try:
                win.destroy()
            except Exception:
                pass
        do_shutdown()
        # Ensure pythonnet / WebView2 finalizers can never stall process exit
        def _force_exit():
            time.sleep(0.5)
            os._exit(0)
        threading.Thread(target=_force_exit, daemon=True).start()

    def restart_as_admin():
        if _is_windows_admin():
            return
        fwd_args = []
        raw_argv = sys.argv[1:]
        i = 0
        while i < len(raw_argv):
            tok = raw_argv[i]
            if tok == '--wait-pid':
                i += 2
                continue
            if tok.startswith('--wait-pid='):
                i += 1
                continue
            fwd_args.append(tok)
            i += 1
        if not IS_FROZEN:
            fwd_args = [os.path.abspath(__file__)] + fwd_args
        fwd_args.extend(['--wait-pid', str(os.getpid())])
        param_str = subprocess.list2cmdline(fwd_args)
        shell32 = ctypes.windll.shell32
        shell32.ShellExecuteW.argtypes = [
            wintypes.HWND, wintypes.LPCWSTR, wintypes.LPCWSTR,
            wintypes.LPCWSTR, wintypes.LPCWSTR, ctypes.c_int,
        ]
        shell32.ShellExecuteW.restype = ctypes.c_void_p
        rc = shell32.ShellExecuteW(
            None, 'runas', sys.executable, param_str, EXE_DIR, 1
        )
        if int(rc or 0) > 32:
            quit_from_tray()

    def on_tray_ready(tray_hwnd):
        state['tray_hwnd'] = tray_hwnd
        if backend_ready_ev.is_set() and not state['backend_error']:
            _write_instance_file(instance_file, port, tray_hwnd)

    # Start Flask backend immediately in background
    threading.Thread(target=start_backend_thread, name='c360-boot', daemon=True).start()

    # Create System Tray host
    tray = Win32TrayHost(
        port=port,
        on_open_app=focus_or_open_app,
        on_open_browser=open_default_browser,
        on_open_downloads=lambda: _open_path_in_explorer(dl_dir),
        on_open_data=lambda: _open_path_in_explorer(data_dir),
        on_view_log=lambda: _open_file_default(log_path),
        on_restart_admin=restart_as_admin,
        on_quit=quit_from_tray,
        on_ready=on_tray_ready,
    )
    state['tray'] = tray

    # ============ Mode 1: Native Dark Windows Desktop Window (Edge WebView2) ============
    if use_native_window:
        import webview

        # Configure dark title bar and Edge WebView2 settings cleanly on the WinForms STA thread
        # (avoids off-thread COM access or extra .NET event subscriptions that can deadlock on close)
        try:
            from webview.platforms import winforms as _wf
            from webview.platforms import edgechromium as _ec

            _orig_update_theme = _wf.BrowserView.BrowserForm.update_title_bar_theme

            def _always_dark_theme(form_self):
                try:
                    hwnd_val = int(form_self.Handle.ToInt64())
                    _apply_dark_window_chrome(hwnd_val, icon_path)
                except Exception:
                    _orig_update_theme(form_self)

            _wf.BrowserView.BrowserForm.is_dark_theme = lambda _self: True
            _wf.BrowserView.BrowserForm.update_title_bar_theme = _always_dark_theme

            _orig_wv_ready = _ec.EdgeChrome.on_webview_ready

            def _patched_wv_ready(ec_self, sender, ready_args):
                _orig_wv_ready(ec_self, sender, ready_args)
                try:
                    if ready_args.IsSuccess and sender.CoreWebView2 is not None:
                        s = sender.CoreWebView2.Settings
                        s.AreBrowserAcceleratorKeysEnabled = True
                        s.AreDefaultContextMenusEnabled = True
                        s.IsStatusBarEnabled = False
                except Exception:
                    pass

            _ec.EdgeChrome.on_webview_ready = _patched_wv_ready

            _orig_nav_start = _ec.EdgeChrome.on_navigation_start

            def _patched_nav_start(ec_self, sender, nav_args):
                try:
                    uri = str(getattr(nav_args, 'Uri', '') or '')
                    parsed = urllib.parse.urlparse(uri)
                    if parsed.scheme in ('http', 'https') and parsed.hostname not in ('127.0.0.1', 'localhost'):
                        nav_args.Cancel = True
                        threading.Thread(target=webbrowser.open, args=(uri,), daemon=True).start()
                        return
                except Exception:
                    pass
                _orig_nav_start(ec_self, sender, nav_args)

            _ec.EdgeChrome.on_navigation_start = _patched_nav_start
        except Exception:
            pass

        # Run Win32 tray icon on its own dedicated message-loop thread
        threading.Thread(target=tray.run_message_loop, name='c360-tray', daemon=True).start()

        # Allow Bluetooth WebAudio playback without blocking on user gesture
        existing_wv2_args = os.environ.get('WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS', '')
        if '--autoplay-policy=' not in existing_wv2_args:
            os.environ['WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS'] = (
                (existing_wv2_args + ' ' if existing_wv2_args else '')
                + '--autoplay-policy=no-user-gesture-required'
            )

        webview.settings['OPEN_EXTERNAL_LINKS_IN_BROWSER'] = True
        webview.settings['ALLOW_DOWNLOADS'] = True

        title = f'{APP_NAME} (Administrator)' if _is_windows_admin() else APP_NAME
        win = webview.create_window(
            title=title,
            html=SPLASH_HTML,
            width=1320,
            height=860,
            min_size=(920, 620),
            resizable=True,
            background_color='#0d1117',
            text_select=True,
            zoomable=True,
        )
        state['window'] = win

        def _on_window_closing():
            native = getattr(win, 'native', None)
            if not state['force_quit'] and not shutdown_once.is_set():
                app_mod = state['app_mod']
                if app_mod is not None and app_mod.has_active_background_work():
                    # Already on WinForms STA thread: hide directly without re-entrant Invoke
                    try:
                        if native is not None:
                            native.Hide()
                    except Exception:
                        pass
                    threading.Thread(
                        target=tray.show_notification,
                        args=(
                            APP_NAME,
                            '360Central is still running in the system tray while transfers finish. Click the tray icon to reopen.',
                        ),
                        daemon=True,
                    ).start()
                    return False

            # Hide window immediately so closing feels instantaneous, then tear down cleanly
            try:
                if native is not None:
                    native.Hide()
            except Exception:
                pass

            def _async_teardown():
                do_shutdown()
                # Failsafe: prevent pythonnet/WebView2 COM disposal from ever hanging process exit
                time.sleep(0.6)
                os._exit(0)

            threading.Thread(target=_async_teardown, name='c360-exit', daemon=True).start()
            return True

        def _on_window_shown():
            try:
                native = getattr(win, 'native', None)
                if native is not None:
                    hwnd = int(native.Handle.ToInt64())
                    _apply_dark_window_chrome(hwnd, icon_path)
            except Exception:
                logger.debug('Could not customize native WinForms chrome', exc_info=True)

        win.events.closing += _on_window_closing
        win.events.shown += _on_window_shown

        def _wait_backend_and_navigate(window):
            backend_ready_ev.wait(timeout=20.0)
            if shutdown_once.is_set():
                return
            if state['backend_error'] or not _probe_health(port, timeout=1.0):
                err_msg = state['backend_error'] or 'Local Flask server did not respond in time.'
                window.load_html(_build_error_html('360Central Failed to Start', err_msg, log_path))
            else:
                window.load_url(app_url)

        webview_storage = os.path.join(data_dir, 'webview2')
        os.makedirs(webview_storage, exist_ok=True)
        try:
            webview.start(
                func=_wait_backend_and_navigate,
                args=(win,),
                gui='edgechromium',
                private_mode=False,
                storage_path=webview_storage,
                icon=icon_path,
            )
        finally:
            do_shutdown()
        os._exit(0)

    # ============ Mode 2: Browser / Headless Tray Mode (--browser, --no-browser, or WebView2 fallback) ============
    backend_ready_ev.wait(timeout=20.0)
    if state['backend_error'] or not _probe_health(port, timeout=1.0):
        err_msg = state['backend_error'] or 'The local 360Central server did not respond in time.'
        do_shutdown()
        _show_error_box(
            f'{APP_NAME} Failed to Start',
            f'{err_msg}\n\nLog: {log_path}',
        )
        return 1

    if not args.no_browser:
        webbrowser.open(app_url)

    if sys.platform == 'win32':
        try:
            tray.run_message_loop()
        except KeyboardInterrupt:
            pass
        finally:
            do_shutdown()
    else:
        try:
            while not shutdown_once.is_set():
                time.sleep(0.5)
        except KeyboardInterrupt:
            do_shutdown()

    return 0


if __name__ == '__main__':
    raise SystemExit(main())
