"""
360Central Cross-Platform PC Companion LAN Server (Windows & macOS).

Provides:
  - Opt-in UDP discovery responder on port 36000 (responds to '360CENTRAL_DISCOVER_V1')
  - 6-digit PIN pairing & persistent per-console bearer token store
  - Optional background LAN HTTP listener (werkzeug threaded server on 0.0.0.0:36001)
    so the desktop WebView can stay bound to 127.0.0.1 while paired Xbox 360 consoles
    communicate securely over LAN using /api/companion/* endpoints.
  - Pure stdlib networking (works identically on Windows and macOS with zero OS hacks).
"""

import datetime
import json
import os
import platform
import secrets
import socket
import threading
import time

DISCOVER_MAGIC = b"360CENTRAL_DISCOVER_V1"
DEFAULT_UDP_PORT = 36000
DEFAULT_HTTP_PORT = 36001
COMPANION_PROTOCOL = "360CENTRAL_COMPANION_V1"


def detect_lan_ipv4():
    """Best-effort detection of the host's primary LAN IPv4 address (Windows & macOS)."""
    for target in (("8.8.8.8", 80), ("1.1.1.1", 80), ("192.168.1.1", 80), ("10.0.0.1", 80)):
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        try:
            # No packets are sent on UDP connect; OS picks the outbound LAN interface
            sock.connect(target)
            ip = sock.getsockname()[0]
            if ip and not ip.startswith("127.") and not ip.startswith("169.254.") and not ip.startswith("0."):
                return ip
        except OSError:
            pass
        finally:
            try:
                sock.close()
            except OSError:
                pass
    try:
        for info in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET):
            ip = info[4][0]
            if ip and not ip.startswith("127.") and not ip.startswith("169.254.") and not ip.startswith("0."):
                return ip
    except OSError:
        pass
    try:
        ip = socket.gethostbyname(socket.gethostname())
        if ip:
            return ip
    except OSError:
        pass
    return "127.0.0.1"


def detect_lan_broadcast_addresses():
    """Return LAN broadcast targets (limited + /24 subnet broadcast) for proactive UDP discovery beacons."""
    targets = ["255.255.255.255"]
    lan_ip = detect_lan_ipv4()
    if lan_ip and not lan_ip.startswith("127.") and not lan_ip.startswith("169.254."):
        parts = lan_ip.split(".")
        if len(parts) == 4:
            sub_bcast = f"{parts[0]}.{parts[1]}.{parts[2]}.255"
            if sub_bcast not in targets:
                targets.append(sub_bcast)
    return targets


def friendly_os_name():
    sys_name = platform.system()
    if sys_name == "Darwin":
        return "macOS"
    if sys_name == "Windows":
        return "Windows"
    return sys_name or "Desktop"


def generate_pairing_pin():
    """Cryptographically random 6-digit pairing PIN."""
    return f"{secrets.randbelow(900000) + 100000:06d}"


def _make_lan_scoped_wsgi(flask_app):
    """Restrict the LAN HTTP listener (0.0.0.0:36001) strictly to Xbox 360 Companion & OBS routes
    so desktop-only management routes (drive formatting, file deletion, AI keys, pairing PIN)
    remain reachable ONLY on the local loopback server (127.0.0.1).
    """
    def _wsgi(environ, start_response):
        path = str(environ.get("PATH_INFO") or "/")
        allowed = (
            (path.startswith("/api/companion/") and not path.startswith("/api/companion/server/"))
            or path.startswith("/obs/")
        )
        if not allowed:
            body = b'{"error": "Endpoint restricted to local desktop session."}\n'
            start_response(
                "403 Forbidden",
                [("Content-Type", "application/json"), ("Content-Length", str(len(body)))],
            )
            return [body]
        return flask_app(environ, start_response)

    return _wsgi


class CompanionManager:
    """Manages opt-in LAN Companion state, UDP discovery responder, PIN pairing,
    paired Xbox 360 device tokens, and background LAN HTTP listener.
    """

    def __init__(
        self,
        state_file,
        app_version="1.0.0",
        status_provider=None,
        udp_port=DEFAULT_UDP_PORT,
        http_port=DEFAULT_HTTP_PORT,
    ):
        self.state_file = state_file
        self.app_version = app_version
        self.status_provider = status_provider
        self._lock = threading.RLock()

        self._state = {
            "enabled": True,
            "user_disabled": False,
            "udp_port": int(udp_port),
            "http_port": int(http_port),
            "pin": generate_pairing_pin(),
            "paired_consoles": {},  # token -> {console_name, console_ip, ftp_port, ftp_user, ftp_pass, ftp_device, paired_at, last_seen}
        }
        self._load_state()

        self._udp_stop = threading.Event()
        self._udp_thread = None
        self._udp_sock = None
        self._udp_bind_host = "0.0.0.0"
        self._udp_bound_port = 0
        self._udp_error = ""

        self._http_server = None
        self._http_thread = None
        self._http_bound_port = 0
        self._http_error = ""

    def _load_state(self):
        if not self.state_file or not os.path.isfile(self.state_file):
            return
        try:
            with open(self.state_file, "r", encoding="utf-8") as f:
                data = json.load(f)
            if isinstance(data, dict):
                user_disabled = bool(data.get("user_disabled", False))
                # Upgrade older installs (<=0.0.9-beta) that persisted the old default enabled=False
                # unless the user explicitly clicked Disable (user_disabled=True).
                if "user_disabled" in data:
                    self._state["enabled"] = bool(data.get("enabled", True))
                    self._state["user_disabled"] = user_disabled
                else:
                    self._state["enabled"] = True
                    self._state["user_disabled"] = False
                self._state["udp_port"] = int(data.get("udp_port") or DEFAULT_UDP_PORT)
                self._state["http_port"] = int(data.get("http_port") or DEFAULT_HTTP_PORT)
                pin = str(data.get("pin") or "").strip()
                if len(pin) == 6 and pin.isdigit():
                    self._state["pin"] = pin
                paired = data.get("paired_consoles")
                if isinstance(paired, dict):
                    self._state["paired_consoles"] = paired
        except Exception:
            pass

    def _save_state(self):
        if not self.state_file:
            return
        try:
            os.makedirs(os.path.dirname(os.path.abspath(self.state_file)), exist_ok=True)
            tmp = self.state_file + ".tmp"
            with open(tmp, "w", encoding="utf-8") as f:
                json.dump(self._state, f, indent=2)
                f.write("\n")
            os.replace(tmp, self.state_file)
        except OSError:
            pass

    def _build_discovery_payload(self):
        extra = {}
        if callable(self.status_provider):
            try:
                extra = self.status_provider() or {}
            except Exception:
                extra = {}
        with self._lock:
            http_port = self._http_bound_port or self._state["http_port"]
        return {
            "protocol": COMPANION_PROTOCOL,
            "name": socket.gethostname() or "360Central-PC",
            "os": friendly_os_name(),
            "host_ip": detect_lan_ipv4(),
            "http_port": int(http_port),
            "ai_enabled": bool(extra.get("ai_enabled", False)),
            "ai_model": str(extra.get("ai_model", "")),
            "version": self.app_version,
        }

    def start_udp_responder(self, bind_host="0.0.0.0", port_override=None):
        """Starts the UDP discovery responder thread (port 36000 by default)."""
        with self._lock:
            if self._udp_thread and self._udp_thread.is_alive():
                return True
            target_port = int(self._state["udp_port"] if port_override is None else port_override)
            self._udp_stop.clear()
            self._udp_error = ""

            sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            try:
                sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                if hasattr(socket, "SO_BROADCAST"):
                    try:
                        sock.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
                    except OSError:
                        pass
                sock.bind((bind_host, target_port))
                sock.settimeout(0.25)
                self._udp_sock = sock
                self._udp_bind_host = str(bind_host or "0.0.0.0")
                self._udp_bound_port = sock.getsockname()[1]
            except OSError as exc:
                self._udp_error = str(exc)
                try:
                    sock.close()
                except OSError:
                    pass
                return False

            self._udp_thread = threading.Thread(
                target=self._udp_loop,
                name="CompanionUdpDiscovery",
                daemon=True,
            )
            self._udp_thread.start()
            return True

    def _send_lan_beacon(self, sock):
        if self._udp_bind_host in ("127.0.0.1", "localhost"):
            return
        port = int(self._udp_bound_port or self._state["udp_port"] or DEFAULT_UDP_PORT)
        if port <= 0:
            return
        try:
            payload = json.dumps(self._build_discovery_payload()).encode("utf-8")
        except Exception:
            return
        for bcast_ip in detect_lan_broadcast_addresses():
            try:
                sock.sendto(payload, (bcast_ip, port))
            except OSError:
                pass

    def _udp_loop(self):
        last_beacon = 0.0
        while not self._udp_stop.is_set():
            sock = self._udp_sock
            if sock is None:
                break
            now = time.monotonic()
            if (now - last_beacon) >= 2.0:
                last_beacon = now
                self._send_lan_beacon(sock)
            try:
                data, addr = sock.recvfrom(1024)
            except socket.timeout:
                continue
            except OSError:
                break

            if not data:
                continue
            cleaned = data.strip()
            if cleaned == DISCOVER_MAGIC or cleaned.startswith(DISCOVER_MAGIC):
                try:
                    reply = json.dumps(self._build_discovery_payload()).encode("utf-8")
                    sock.sendto(reply, addr)
                except OSError:
                    pass

    def stop_udp_responder(self):
        self._udp_stop.set()
        with self._lock:
            sock = self._udp_sock
            self._udp_sock = None
            self._udp_bound_port = 0
            thr = self._udp_thread
            self._udp_thread = None
        if sock is not None:
            try:
                sock.close()
            except OSError:
                pass
        if thr is not None and thr.is_alive():
            thr.join(timeout=2.0)

    def start_http_listener(self, flask_app, bind_host="0.0.0.0", port_override=None):
        """Starts a threaded LAN HTTP listener for /api/companion/* without restarting the desktop app."""
        with self._lock:
            if self._http_server is not None:
                return True
            target_port = int(self._state["http_port"] if port_override is None else port_override)
            self._http_error = ""
            try:
                from werkzeug.serving import make_server
                scoped_app = _make_lan_scoped_wsgi(flask_app)
                srv = make_server(bind_host, target_port, scoped_app, threaded=True)
                self._http_server = srv
                self._http_bound_port = srv.server_port
                self._http_thread = threading.Thread(
                    target=srv.serve_forever,
                    name="CompanionLanHttp",
                    daemon=True,
                )
                self._http_thread.start()
                return True
            except Exception as exc:
                self._http_error = str(exc)
                self._http_server = None
                self._http_bound_port = 0
                return False

    def stop_http_listener(self):
        with self._lock:
            srv = self._http_server
            self._http_server = None
            self._http_bound_port = 0
            thr = self._http_thread
            self._http_thread = None
        if srv is not None:
            try:
                srv.shutdown()
                srv.server_close()
            except Exception:
                pass
        if thr is not None and thr.is_alive():
            thr.join(timeout=2.0)

    def set_enabled(self, enabled, flask_app=None, http_port=None, udp_port=None):
        need_udp_rebind = False
        need_http_rebind = False
        with self._lock:
            self._state["enabled"] = bool(enabled)
            self._state["user_disabled"] = not bool(enabled)
            if http_port is not None:
                try:
                    hp = int(http_port)
                except (TypeError, ValueError):
                    hp = 0
                if 1 <= hp <= 65535:
                    if self._http_bound_port and hp != self._http_bound_port:
                        need_http_rebind = True
                    self._state["http_port"] = hp
            if udp_port is not None:
                try:
                    up = int(udp_port)
                except (TypeError, ValueError):
                    up = 0
                if 1 <= up <= 65535:
                    if self._udp_bound_port and up != self._udp_bound_port:
                        need_udp_rebind = True
                    self._state["udp_port"] = up
            self._save_state()

        if enabled:
            if need_udp_rebind:
                self.stop_udp_responder()
            self.start_udp_responder()
            if flask_app is not None:
                if need_http_rebind:
                    self.stop_http_listener()
                self.start_http_listener(flask_app)
        else:
            self.stop_udp_responder()
            self.stop_http_listener()
        return self.get_server_config()

    def is_enabled(self):
        with self._lock:
            return bool(self._state["enabled"])

    def is_http_running(self):
        with self._lock:
            return bool(self._http_server is not None and self._http_bound_port > 0)

    @property
    def http_port(self):
        with self._lock:
            return int(self._http_bound_port or self._state["http_port"] or DEFAULT_HTTP_PORT)

    @property
    def udp_port(self):
        with self._lock:
            return int(self._udp_bound_port or self._state["udp_port"] or DEFAULT_UDP_PORT)

    def verify_token(self, token):
        return self.validate_token(token)

    def get_paired_consoles(self):
        with self._lock:
            consoles = [dict(c) for c in self._state["paired_consoles"].values()]
            consoles.sort(key=lambda c: c.get("last_seen", ""), reverse=True)
            return consoles

    def build_discovery_payload(self):
        return self._build_discovery_payload()

    def create_or_get_preconfig_token(self, console_name="Xbox 360 (Pre-Configured)"):
        """Return (or mint & persist) a pre-paired bearer token for Drive Builder pre-configuration."""
        with self._lock:
            for tok, rec in self._state["paired_consoles"].items():
                if isinstance(rec, dict) and rec.get("preconfigured"):
                    rec["last_seen"] = datetime.datetime.now(datetime.timezone.utc).isoformat()
                    self._save_state()
                    return tok
            token = "c360_" + secrets.token_hex(24)
            now_iso = datetime.datetime.now(datetime.timezone.utc).isoformat()
            self._state["paired_consoles"][token] = {
                "token_id": token[:13],
                "console_name": str(console_name or "Xbox 360 (Pre-Configured)").strip()[:64],
                "console_ip": "",
                "ftp_port": 21,
                "ftp_user": "xboxftp",
                "ftp_pass": "xboxftp",
                "ftp_device": "Hdd1",
                "preconfigured": True,
                "paired_at": now_iso,
                "last_seen": now_iso,
            }
            self._save_state()
            return token

    def regenerate_pin(self):
        with self._lock:
            self._state["pin"] = generate_pairing_pin()
            self._save_state()
            return self._state["pin"]

    def pair_console(
        self,
        pin,
        console_name="Xbox 360",
        console_ip="",
        ftp_port=21,
        ftp_user="xboxftp",
        ftp_pass="xboxftp",
        ftp_device="Hdd1",
    ):
        with self._lock:
            if not self._state["enabled"]:
                return None, "Console Companion Server is disabled on this PC/Mac."
            expected_pin = str(self._state.get("pin") or "")
            if not expected_pin or not secrets.compare_digest(str(pin or "").strip(), expected_pin):
                return None, "Invalid 6-digit pairing PIN."

            token = "c360_" + secrets.token_hex(24)
            now_iso = datetime.datetime.now(datetime.timezone.utc).isoformat()
            rec = {
                "token_id": token[:13],
                "console_name": str(console_name or "Xbox 360").strip()[:64],
                "console_ip": str(console_ip or "").strip()[:64],
                "ftp_port": int(ftp_port or 21),
                "ftp_user": str(ftp_user or "xboxftp").strip()[:64],
                "ftp_pass": str(ftp_pass or "xboxftp").strip()[:64],
                "ftp_device": str(ftp_device or "Hdd1").strip().strip("/") or "Hdd1",
                "paired_at": now_iso,
                "last_seen": now_iso,
            }
            self._state["paired_consoles"][token] = rec
            # Rotate PIN after successful pairing so old PINs cannot be reused
            self._state["pin"] = generate_pairing_pin()
            self._save_state()
            return {"token": token, "console": dict(rec)}, ""

    def validate_token(self, token):
        if not token:
            return None
        with self._lock:
            if not self._state["enabled"]:
                return None
            rec = self._state["paired_consoles"].get(token)
            if not rec:
                return None
            rec["last_seen"] = datetime.datetime.now(datetime.timezone.utc).isoformat()
            return dict(rec)

    def unpair_console(self, token_id):
        with self._lock:
            removed = False
            for tok in list(self._state["paired_consoles"].keys()):
                rec = self._state["paired_consoles"][tok]
                if rec.get("token_id") == token_id or tok == token_id:
                    self._state["paired_consoles"].pop(tok, None)
                    removed = True
            if removed:
                self._save_state()
            return removed

    def get_primary_paired_console(self):
        with self._lock:
            consoles = list(self._state["paired_consoles"].values())
            if not consoles:
                return None
            consoles.sort(key=lambda c: c.get("last_seen", ""), reverse=True)
            return dict(consoles[0])

    def get_server_config(self):
        with self._lock:
            paired_list = [
                {
                    "token_id": c.get("token_id", tok[:13]),
                    "console_name": c.get("console_name", "Xbox 360"),
                    "console_ip": c.get("console_ip", ""),
                    "ftp_port": c.get("ftp_port", 21),
                    "ftp_device": c.get("ftp_device", "Hdd1"),
                    "paired_at": c.get("paired_at", ""),
                    "last_seen": c.get("last_seen", ""),
                }
                for tok, c in self._state["paired_consoles"].items()
            ]
            return {
                "enabled": bool(self._state["enabled"]),
                "host_name": socket.gethostname() or "360Central-PC",
                "os": friendly_os_name(),
                "host_ip": detect_lan_ipv4(),
                "http_port": self._http_bound_port or self._state["http_port"],
                "udp_port": self._udp_bound_port or self._state["udp_port"],
                "udp_running": bool(self._udp_thread and self._udp_thread.is_alive()),
                "http_running": bool(self._http_server is not None),
                "udp_error": self._udp_error,
                "http_error": self._http_error,
                "pin": self._state["pin"],
                "paired_consoles": paired_list,
                "version": self.app_version,
            }
