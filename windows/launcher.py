"""
360Central Windows Desktop Launcher (`windows/launcher.py`)
Entry point for the standalone Windows executable (`360Central.exe`).
- Starts the embedded Flask backend on a free loopback port (with Werkzeug graceful shutdown)
- Redirects stdout/stderr safely to a rotating log file for windowed (--noconsole) builds
- Prevents duplicate instances (re-focuses/opens the active instance if already running)
- Launches a clean Chromium/Edge desktop app window (with automatic default-browser fallback)
- Hosts a native Win32 system tray icon with quick actions, Administrator elevation, and clean quit
"""

import argparse
import ctypes
from ctypes import wintypes
import json
import logging
import os
import shutil
import socket
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request
import webbrowser

APP_NAME = '360Central'
APP_VERSION = '4.0.0'

IS_FROZEN = bool(getattr(sys, 'frozen', False))
if IS_FROZEN:
    EXE_DIR = os.path.dirname(os.path.abspath(sys.executable))
    RESOURCE_DIR = getattr(sys, '_MEIPASS', EXE_DIR)
else:
    EXE_DIR = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    RESOURCE_DIR = EXE_DIR
    if EXE_DIR not in sys.path:
        sys.path.insert(0, EXE_DIR)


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

    # Rotate log if > 5 MB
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


def _find_chromium_app_browser():
    """Return path to Edge, Chrome, or Brave for clean desktop --app window mode."""
    pf = os.environ.get('ProgramFiles', r'C:\Program Files')
    pf86 = os.environ.get('ProgramFiles(x86)', r'C:\Program Files (x86)')
    local_app = os.environ.get('LOCALAPPDATA', '')

    candidates = [
        os.path.join(pf86, 'Microsoft', 'Edge', 'Application', 'msedge.exe'),
        os.path.join(pf, 'Microsoft', 'Edge', 'Application', 'msedge.exe'),
        os.path.join(local_app, 'Microsoft', 'Edge', 'Application', 'msedge.exe'),
        os.path.join(pf, 'Google', 'Chrome', 'Application', 'chrome.exe'),
        os.path.join(pf86, 'Google', 'Chrome', 'Application', 'chrome.exe'),
        os.path.join(local_app, 'Google', 'Chrome', 'Application', 'chrome.exe'),
        os.path.join(pf, 'BraveSoftware', 'Brave-Browser', 'Application', 'brave.exe'),
        os.path.join(local_app, 'BraveSoftware', 'Brave-Browser', 'Application', 'brave.exe'),
    ]
    for path in candidates:
        if path and os.path.isfile(path):
            return path
    for name in ('msedge', 'chrome', 'brave'):
        found = shutil.which(name)
        if found:
            return found
    return None


def _launch_app_window(url, data_dir):
    """Open 360Central in a dedicated Edge/Chrome app window; return Popen or None if fallback browser was used."""
    browser = _find_chromium_app_browser()
    if not browser:
        webbrowser.open(url)
        return None

    profile_dir = os.path.join(data_dir, 'webview')
    os.makedirs(profile_dir, exist_ok=True)
    first_run = os.path.join(profile_dir, 'First Run')
    if not os.path.exists(first_run):
        try:
            with open(first_run, 'wb'):
                pass
        except OSError:
            pass

    cmd = [
        browser,
        f'--user-data-dir={profile_dir}',
        f'--app={url}',
        '--window-size=1320,860',
        '--no-first-run',
        '--no-default-browser-check',
        '--disable-sync',
        '--disable-features=msEdgeSidebarV2',
    ]
    try:
        return subprocess.Popen(cmd, close_fds=True)
    except Exception:
        webbrowser.open(url)
        return None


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
    """Minimal Win32 message-window + Shell_NotifyIconW tray host with right-click context menu."""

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
    LR_DEFAULTSIZE = 0x00000040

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
                 on_open_data, on_view_log, on_restart_admin, on_quit):
        self.port = port
        self.on_open_app = on_open_app
        self.on_open_browser = on_open_browser
        self.on_open_downloads = on_open_downloads
        self.on_open_data = on_open_data
        self.on_view_log = on_view_log
        self.on_restart_admin = on_restart_admin
        self.on_quit = on_quit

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
        # 1. Try bundled AppIcon.ico inside resources or windows/
        for candidate in (
            os.path.join(RESOURCE_DIR, 'windows', 'AppIcon.ico'),
            os.path.join(RESOURCE_DIR, 'AppIcon.ico'),
            os.path.join(EXE_DIR, 'windows', 'AppIcon.ico'),
        ):
            if os.path.isfile(candidate):
                h = user32.LoadImageW(None, candidate, self.IMAGE_ICON, 32, 32, self.LR_LOADFROMFILE)
                if h:
                    self._own_icon = True
                    return h

        # 2. Extract embedded icon from the frozen .exe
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

        # 3. Standard application icon fallback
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

        # Configure pointer-safe Win32 signatures for x64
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
                    user32.DestroyWindow(hwnd)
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
            0, class_name, APP_NAME, 0,
            0, 0, 0, 0, None, None, hinstance, None
        )
        if not self.hwnd:
            raise RuntimeError('Failed to create Win32 tray message window.')

        self.hicon = self._load_icon(user32, shell32)
        self._add_tray_icon(shell32)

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
            self.on_quit()


def _parse_args(argv):
    parser = argparse.ArgumentParser(prog='360Central', description='360Central Windows Desktop Launcher')
    parser.add_argument('--port', type=int, default=0, help='Local loopback port (default: auto 5000..5050)')
    parser.add_argument('--browser', action='store_true', help='Open UI in default web browser instead of app window')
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
            return port
    except Exception:
        pass
    return None


def _write_instance_file(instance_file, port):
    try:
        with open(instance_file, 'w', encoding='utf-8') as f:
            json.dump({'pid': os.getpid(), 'port': port, 'url': f'http://127.0.0.1:{port}/'}, f)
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


def main(argv=None):
    args = _parse_args(sys.argv[1:] if argv is None else argv)

    # If restarted as Administrator, wait briefly for previous instance to release its port
    if args.wait_pid > 1:
        deadline = time.monotonic() + 8.0
        while time.monotonic() < deadline and _is_pid_running(args.wait_pid):
            time.sleep(0.15)

    data_dir, dl_dir, portable = _configure_paths(args)
    instance_file = os.path.join(data_dir, 'instance.json')

    # Single-instance handoff: reuse active server if already running
    existing_port = _check_existing_instance(instance_file)
    if existing_port:
        existing_url = f'http://127.0.0.1:{existing_port}/'
        if not args.no_browser:
            if args.browser:
                webbrowser.open(existing_url)
            else:
                _launch_app_window(existing_url, data_dir)
        return 0

    log_path, log_handle = _setup_logging(data_dir)
    logger = logging.getLogger('c360_launcher')

    try:
        import app as c360_app
        from werkzeug.serving import make_server
    except Exception as exc:
        logger.exception('Failed to import 360Central backend')
        _show_error_box(
            f'{APP_NAME} Failed to Start',
            f'Could not load the 360Central backend:\n\n{exc}\n\nLog: {log_path}',
        )
        return 1

    port = _pick_free_port(args.port)
    app_url = f'http://127.0.0.1:{port}/'
    logger.info(
        'Starting 360Central v%s on %s (portable=%s, admin=%s, data_dir=%s)',
        APP_VERSION, app_url, portable, _is_windows_admin(), data_dir,
    )

    try:
        server = make_server('127.0.0.1', port, c360_app.app, threaded=True)
    except Exception as exc:
        logger.exception('Failed to bind local server on port %s', port)
        _show_error_box(
            f'{APP_NAME} Port Error',
            f'Could not start local server on http://127.0.0.1:{port}:\n\n{exc}\n\nLog: {log_path}',
        )
        return 1

    server_thread = threading.Thread(target=server.serve_forever, name='c360-http', daemon=True)
    server_thread.start()

    # Wait until /api/health responds
    ready = False
    for _ in range(150):
        if _probe_health(port, timeout=0.5):
            ready = True
            break
        time.sleep(0.1)

    if not ready:
        logger.error('Backend health check timed out on port %s', port)
        try:
            server.shutdown()
        except Exception:
            pass
        _show_error_box(
            f'{APP_NAME} Startup Timeout',
            f'The local 360Central server did not respond in time.\n\nSee log: {log_path}',
        )
        return 1

    _write_instance_file(instance_file, port)

    shutdown_once = threading.Event()
    tray_ref = {'host': None}
    app_window_lock = threading.Lock()
    app_window_proc = {'proc': None}
    restarting_admin = {'flag': False}

    def do_shutdown():
        if shutdown_once.is_set():
            return
        shutdown_once.set()
        logger.info('Shutting down 360Central...')
        try:
            c360_app.cancel_all_background_work()
        except Exception:
            pass
        _remove_instance_file(instance_file)
        try:
            server.shutdown()
            server.server_close()
        except Exception:
            pass
        try:
            log_handle.flush()
        except Exception:
            pass

    def watch_app_window(proc, launched_at):
        try:
            proc.wait()
        except Exception:
            return
        if shutdown_once.is_set() or restarting_admin['flag']:
            return
        elapsed = time.monotonic() - launched_at
        with app_window_lock:
            is_primary = (app_window_proc['proc'] is proc)
            if is_primary:
                app_window_proc['proc'] = None
        # Ignore fast exits (< 1.5s) caused by Chromium handing off to an already-open profile window
        if not is_primary or elapsed < 1.5:
            return
        if c360_app.has_active_background_work():
            host = tray_ref['host']
            if host:
                host.show_notification(
                    APP_NAME,
                    '360Central is still running in the system tray while transfers finish. Click the tray icon to reopen.',
                )
        else:
            host = tray_ref['host']
            if host:
                host.request_quit()

    def open_app_ui():
        if args.browser:
            webbrowser.open(app_url)
            return
        launched_at = time.monotonic()
        proc = _launch_app_window(app_url, data_dir)
        if proc is not None:
            with app_window_lock:
                existing = app_window_proc['proc']
                if existing is None or existing.poll() is not None:
                    app_window_proc['proc'] = proc
            threading.Thread(target=watch_app_window, args=(proc, launched_at), daemon=True).start()

    def open_default_browser():
        webbrowser.open(app_url)

    def restart_as_admin():
        if _is_windows_admin():
            return
        restarting_admin['flag'] = True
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
            script_path = os.path.abspath(__file__)
            fwd_args = [script_path] + fwd_args
        fwd_args.extend(['--wait-pid', str(os.getpid())])
        param_str = subprocess.list2cmdline(fwd_args)
        rc = ctypes.windll.shell32.ShellExecuteW(
            None, 'runas', sys.executable, param_str, EXE_DIR, 1
        )
        if rc > 32:
            host = tray_ref['host']
            if host:
                host.request_quit()
        else:
            restarting_admin['flag'] = False

    if not args.no_browser:
        threading.Thread(target=open_app_ui, daemon=True).start()

    if sys.platform == 'win32':
        tray = Win32TrayHost(
            port=port,
            on_open_app=open_app_ui,
            on_open_browser=open_default_browser,
            on_open_downloads=lambda: _open_path_in_explorer(dl_dir),
            on_open_data=lambda: _open_path_in_explorer(data_dir),
            on_view_log=lambda: _open_file_default(log_path),
            on_restart_admin=restart_as_admin,
            on_quit=do_shutdown,
        )
        tray_ref['host'] = tray
        try:
            tray.run_message_loop()
        except KeyboardInterrupt:
            do_shutdown()
        except Exception as exc:
            logger.exception('Tray host failed; falling back to headless wait')
            try:
                while not shutdown_once.is_set():
                    time.sleep(0.5)
            except KeyboardInterrupt:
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
