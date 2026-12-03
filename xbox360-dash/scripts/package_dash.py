#!/usr/bin/env python3
"""
Package a compiled 360Central.xex plus shared manifests into a deployable
Xbox 360 dashboard ZIP archive (Apps/360Central/...).

Validates the XEX2 binary header before packaging so broken or non-XEX outputs
are caught immediately.
"""

import argparse
import datetime
import json
import os
import shutil
import sys
import zipfile

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
DASH_DIR = os.path.dirname(SCRIPT_DIR)
REPO_ROOT = os.path.dirname(DASH_DIR)

if REPO_ROOT not in sys.path:
    sys.path.insert(0, REPO_ROOT)

import xbox360_manager as x360


def build_default_dashboard_config(xex_meta: dict) -> dict:
    return {
        "schema_version": 1,
        "dashboard_name": "360Central",
        "dashboard_version": "0.1.0-phase0",
        "title_id": xex_meta.get("title_id") or "360C0001",
        "built_at_utc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
        "theme": "github-dark",
        "default_view": "all_games",
        "salvia_handoff_path": "Apps/Salvia/salvia_handoff.json",
        "companion": {
            "enabled": True,
            "host": "",
            "port": 5050,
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

    parsed = x360.parse_xex2_bytes(header_data) or {}
    parsed.setdefault("title_id", "")
    parsed["file_size"] = size
    return parsed


def package_dashboard(
    xex_path: str,
    out_zip: str,
    cache_copy: str = "",
    consoles_json: str = "",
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

    dash_cfg = build_default_dashboard_config(xex_meta)
    dash_cfg_bytes = (json.dumps(dash_cfg, indent=2) + "\n").encode("utf-8")

    out_zip_abs = os.path.abspath(out_zip)
    os.makedirs(os.path.dirname(out_zip_abs), exist_ok=True)

    with zipfile.ZipFile(out_zip_abs, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        zf.write(xex_path, arcname="Apps/360Central/360Central.xex")
        zf.write(consoles_path, arcname="Apps/360Central/consoles.json")
        zf.writestr("Apps/360Central/dashboard.json", dash_cfg_bytes)

    if cache_copy:
        cache_abs = os.path.abspath(cache_copy)
        os.makedirs(os.path.dirname(cache_abs), exist_ok=True)
        shutil.copy2(out_zip_abs, cache_abs)

    return {
        "out_zip": out_zip_abs,
        "cache_copy": os.path.abspath(cache_copy) if cache_copy else "",
        "zip_size": os.path.getsize(out_zip_abs),
        "xex_size": xex_meta["file_size"],
        "title_id": xex_meta.get("title_id") or "360C0001",
        "console_count": len(consoles_payload.get("consoles", {})),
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
    args = parser.parse_args()

    try:
        result = package_dashboard(
            xex_path=args.xex,
            out_zip=args.out,
            cache_copy=args.cache_copy,
            consoles_json=args.consoles,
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
