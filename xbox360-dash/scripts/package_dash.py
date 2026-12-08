#!/usr/bin/env python3
"""
Package a compiled 360Central.xex plus shared manifests into a deployable
Xbox 360 dashboard ZIP archive (Apps/360Central/...).

Validates the XEX2 binary header before packaging so broken or non-XEX outputs
are caught immediately.
"""

import argparse
import datetime
import hashlib
import json
import os
import shutil
import struct
import sys
import zipfile

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
DASH_DIR = os.path.dirname(SCRIPT_DIR)
REPO_ROOT = os.path.dirname(DASH_DIR)

if REPO_ROOT not in sys.path:
    sys.path.insert(0, REPO_ROOT)

try:
    import xbox360_manager as x360
except Exception:
    x360 = None


def _parse_xex2_title_id_stdlib(header_data: bytes) -> dict:
    """Pure-stdlib XEX2 optional-header parser for TitleID (used in minimal CI environments)."""
    if len(header_data) < 24 or header_data[:4] != b"XEX2":
        return {}
    opt_count = struct.unpack_from(">I", header_data, 20)[0]
    for i in range(min(opt_count, 256)):
        off = 24 + i * 8
        if off + 8 > len(header_data):
            break
        key, val = struct.unpack_from(">II", header_data, off)
        if key == 0x00040006 and val + 24 <= len(header_data):  # XEX_HEADER_EXECUTION_INFO
            tid = struct.unpack_from(">I", header_data, val + 12)[0]
            return {"title_id": f"{tid:08X}"}
    return {}


def build_default_dashboard_config(xex_meta: dict, version_str: str = "1.0.0") -> dict:
    return {
        "schema_version": 1,
        "dashboard_name": "360Central",
        "dashboard_version": version_str,
        "title_id": xex_meta.get("title_id") or "360C0001",
        "built_at_utc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "theme": "360central-dark",
        "default_view": "all",
        "layout_mode": "coverflow",
        "auto_scrape_covers": True,
        "ftp_enabled": True,
        "custom_scan_paths": [],
        "custom_categories": [],
        "salvia_handoff_path": "Apps/Salvia/salvia_handoff.json",
        "companion": {
            "enabled": True,
            "host": "",
            "port": 36001,
            "pair_token": "",
        },
        "storage_scan_roots": [
            "Usb0:",
            "Usb1:",
            "Hdd1:",
        ],
    }


def validate_xex_file(xex_path: str) -> dict:
    if not os.path.isfile(xex_path):
        raise FileNotFoundError(f"XEX file not found: {xex_path}")

    size = os.path.getsize(xex_path)
    if size < 24:
        raise ValueError(f"XEX file is too small ({size} bytes): {xex_path}")

    with open(xex_path, "rb") as f:
        header_data = f.read(min(size, 65536))

    if header_data[:4] != b"XEX2":
        raise ValueError(
            f"Invalid XEX magic {header_data[:4]!r} in {xex_path} (expected b'XEX2')."
        )

    if x360 is not None:
        parsed = x360.parse_xex2_bytes(header_data) or {}
    else:
        parsed = _parse_xex2_title_id_stdlib(header_data)
    parsed.setdefault("title_id", "")
    parsed["file_size"] = size
    return parsed


def _sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def package_dashboard(
    xex_path: str,
    out_zip: str,
    cache_copy: str = "",
    consoles_json: str = "",
    version_str: str = "1.0.0",
    salvia_bridge_zip: str = "",
    plugin_xex_path: str = "",
) -> dict:
    xex_meta = validate_xex_file(xex_path)

    consoles_path = consoles_json or os.path.join(REPO_ROOT, "shared", "consoles.json")
    if not os.path.isfile(consoles_path):
        raise FileNotFoundError(f"Shared consoles manifest not found: {consoles_path}")

    # Validate consoles.json is well-formed JSON
    with open(consoles_path, "r", encoding="utf-8") as f:
        consoles_payload = json.load(f)
    if not isinstance(consoles_payload, dict) or "consoles" not in consoles_payload:
        raise ValueError(f"Invalid shared/consoles.json structure in {consoles_path}")

    dash_cfg = build_default_dashboard_config(xex_meta, version_str=version_str)
    dash_cfg_bytes = (json.dumps(dash_cfg, indent=2) + "\n").encode("utf-8")
    default_stream_cfg_bytes = (json.dumps({
        "schema_version": 1,
        "audio_enabled": False,
        "video_enabled": False,
        "audio_surround": True,
        "guide_home_branding": True,
        "target_ip": "",
        "audio_port": 36002,
        "video_port": 36003,
        "video_fps": 20,
        "video_width": 480,
        "video_height": 272,
    }, indent=2) + "\n").encode("utf-8")

    plugin_bundled = False
    if plugin_xex_path and os.path.isfile(plugin_xex_path):
        validate_xex_file(plugin_xex_path)
        plugin_bundled = True

    out_zip_abs = os.path.abspath(out_zip)
    os.makedirs(os.path.dirname(out_zip_abs), exist_ok=True)

    themes_src_dir = os.path.join(DASH_DIR, "themes")
    bundled_themes = []
    salvia_files_bundled = 0
    with zipfile.ZipFile(out_zip_abs, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        zf.write(xex_path, arcname="Apps/360Central/360Central.xex")
        if plugin_bundled:
            zf.write(plugin_xex_path, arcname="Apps/360Central/360CentralPlugin.xex")
        zf.write(consoles_path, arcname="Apps/360Central/consoles.json")
        zf.writestr("Apps/360Central/dashboard.json", dash_cfg_bytes)
        zf.writestr("Apps/360Central/stream_config.json", default_stream_cfg_bytes)
        if os.path.isdir(themes_src_dir):
            for fn in sorted(os.listdir(themes_src_dir)):
                if fn.lower().endswith(".json"):
                    full_t = os.path.join(themes_src_dir, fn)
                    if os.path.isfile(full_t):
                        zf.write(full_t, arcname=f"Apps/360Central/themes/{fn}")
                        bundled_themes.append(fn)
        if salvia_bridge_zip and os.path.isfile(salvia_bridge_zip):
            with zipfile.ZipFile(salvia_bridge_zip, "r") as szf:
                for info in szf.infolist():
                    if info.is_dir():
                        continue
                    zf.writestr(info.filename, szf.read(info.filename))
                    salvia_files_bundled += 1

    sha256_hex = _sha256_file(out_zip_abs)
    sha_path = out_zip_abs + ".sha256"
    with open(sha_path, "w", encoding="utf-8") as sf:
        sf.write(f"{sha256_hex}  {os.path.basename(out_zip_abs)}\n")

    if cache_copy:
        cache_abs = os.path.abspath(cache_copy)
        os.makedirs(os.path.dirname(cache_abs), exist_ok=True)
        shutil.copy2(out_zip_abs, cache_abs)

    return {
        "out_zip": out_zip_abs,
        "sha256": sha256_hex,
        "sha256_file": sha_path,
        "cache_copy": os.path.abspath(cache_copy) if cache_copy else "",
        "zip_size": os.path.getsize(out_zip_abs),
        "xex_size": xex_meta["file_size"],
        "title_id": xex_meta.get("title_id") or "360C0001",
        "console_count": len(consoles_payload.get("consoles", {})),
        "themes_count": len(bundled_themes),
        "salvia_files_bundled": salvia_files_bundled,
        "plugin_bundled": plugin_bundled,
    }


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Validate 360Central.xex and package Apps/360Central/ into a deployable ZIP."
    )
    parser.add_argument(
        "--xex",
        required=True,
        help="Path to the compiled 360Central.xex binary.",
    )
    parser.add_argument(
        "--out",
        default=os.path.join(REPO_ROOT, "dist", "360Central-Xbox360.zip"),
        help="Output ZIP path (default: dist/360Central-Xbox360.zip).",
    )
    parser.add_argument(
        "--cache-copy",
        default=os.path.join(REPO_ROOT, "cache", "packages", "360Central-Xbox360-local.zip"),
        help="Optional secondary copy path for the desktop app Drive Builder cache.",
    )
    parser.add_argument(
        "--consoles",
        default="",
        help="Optional override path to shared/consoles.json.",
    )
    parser.add_argument(
        "--version",
        default="1.0.0",
        help="Unified release version string written to dashboard.json.",
    )
    parser.add_argument(
        "--salvia-bridge-zip",
        default="",
        help="Optional packaged Salvia Direct-Boot Bridge ZIP to merge into the unified Xbox 360 bundle.",
    )
    parser.add_argument(
        "--plugin-xex",
        default="",
        help="Optional compiled 360CentralPlugin.xex resident Guide/Audio plugin to include.",
    )
    args = parser.parse_args()

    try:
        result = package_dashboard(
            xex_path=args.xex,
            out_zip=args.out,
            cache_copy=args.cache_copy,
            consoles_json=args.consoles,
            version_str=args.version,
            salvia_bridge_zip=args.salvia_bridge_zip,
            plugin_xex_path=args.plugin_xex,
        )
    except Exception as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1

    print(
        f"Packaged 360Central.xex (TitleID={result['title_id']}, "
        f"{result['xex_size']} bytes, {result['console_count']} consoles) -> "
        f"{result['out_zip']} ({result['zip_size']} bytes)"
    )
    if result["cache_copy"]:
        print(f"Copied local cache package -> {result['cache_copy']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
