#!/usr/bin/env python3
"""
Package a direct-boot-patched Salvia.xex (or full Salvia release ZIP + patched Salvia.xex)
into a Drive-Builder-ready Salvia-DirectBoot-Xbox360.zip archive.

Validates the XEX2 binary header, probes for the C360_SALVIA_DIRECT_BOOT_V1 capability marker,
and injects salvia_bridge.json so 360Central.xex and Drive Builder detect direct-boot readiness.
"""

import argparse
import datetime
import json
import os
import shutil
import sys
import tempfile
import zipfile

SCRIPT_DIR = os.path.dirname(os.path.abspath(__file__))
BRIDGE_DIR = os.path.dirname(SCRIPT_DIR)
REPO_ROOT = os.path.dirname(BRIDGE_DIR)

if REPO_ROOT not in sys.path:
    sys.path.insert(0, REPO_ROOT)

import xbox360_manager as x360

DIRECT_BOOT_MARKER = b"C360_SALVIA_DIRECT_BOOT_V1"


def scan_binary_for_marker(file_path: str, marker: bytes = DIRECT_BOOT_MARKER) -> bool:
    if not os.path.isfile(file_path):
        return False
    chunk_size = 65536
    overlap = max(len(marker) - 1, 0)
    tail = b""
    with open(file_path, "rb") as f:
        while True:
            chunk = f.read(chunk_size)
            if not chunk:
                break
            window = tail + chunk
            if marker in window:
                return True
            tail = window[-overlap:] if overlap else b""
    return False


def validate_salvia_xex(xex_path: str) -> dict:
    if not os.path.isfile(xex_path):
        raise FileNotFoundError(f"Salvia XEX not found: {xex_path}")

    size = os.path.getsize(xex_path)
    if size < 24:
        raise ValueError(f"Salvia XEX is too small ({size} bytes): {xex_path}")

    with open(xex_path, "rb") as f:
        hdr = f.read(min(size, 65536))

    if hdr[:4] != b"XEX2":
        raise ValueError(f"Invalid XEX magic {hdr[:4]!r} in {xex_path} (expected b'XEX2').")

    meta = x360.parse_xex2_bytes(hdr) or {}
    meta["file_size"] = size
    meta["has_direct_boot_marker"] = scan_binary_for_marker(xex_path)
    return meta


def build_bridge_manifest(has_marker: bool, title_id: str = "") -> dict:
    return {
        "direct_boot": bool(has_marker),
        "bridge_version": 1 if has_marker else 0,
        "protocol": "salvia_handoff_v1",
        "signature": DIRECT_BOOT_MARKER.decode("ascii") if has_marker else "",
        "title_id": title_id,
        "packaged_at_utc": datetime.datetime.now(datetime.timezone.utc).strftime("%Y-%m-%dT%H:%M:%SZ"),
    }


def package_salvia_bridge(
    salvia_xex: str,
    out_zip: str,
    base_salvia_zip: str = "",
    cache_copy: str = "",
    allow_unpatched: bool = False,
) -> dict:
    meta = validate_salvia_xex(salvia_xex)
    if not meta["has_direct_boot_marker"] and not allow_unpatched:
        raise ValueError(
            "Salvia.xex does not contain the C360_SALVIA_DIRECT_BOOT_V1 marker. "
            "Apply salvia-bridge/direct_boot.patch and rebuild Salvia.xex, or pass --allow-unpatched."
        )

    stage_dir = tempfile.mkdtemp(prefix="c360_salvia_pkg_")
    try:
        if base_salvia_zip:
            if not os.path.isfile(base_salvia_zip):
                raise FileNotFoundError(f"Base Salvia ZIP not found: {base_salvia_zip}")
            raw_extract = os.path.join(stage_dir, "raw")
            os.makedirs(raw_extract, exist_ok=True)
            x360.extract_input_archive(base_salvia_zip, raw_extract)
            src_root = x360._unwrap_single_root(raw_extract)
            pkg_root = os.path.join(stage_dir, "pkg")
            shutil.copytree(src_root, pkg_root, dirs_exist_ok=True)
        else:
            pkg_root = os.path.join(stage_dir, "pkg")
            os.makedirs(pkg_root, exist_ok=True)

        # Replace or place Salvia.xex at package root
        shutil.copy2(salvia_xex, os.path.join(pkg_root, "Salvia.xex"))

        manifest = build_bridge_manifest(
            has_marker=meta["has_direct_boot_marker"],
            title_id=meta.get("title_id") or "",
        )
        manifest_path = os.path.join(pkg_root, "salvia_bridge.json")
        with open(manifest_path, "w", encoding="utf-8") as mf:
            json.dump(manifest, mf, indent=2)
            mf.write("\n")

        out_abs = os.path.abspath(out_zip)
        os.makedirs(os.path.dirname(out_abs), exist_ok=True)
        file_count = 0
        with zipfile.ZipFile(out_abs, "w", compression=zipfile.ZIP_DEFLATED) as zf:
            for root_d, _, files in os.walk(pkg_root):
                for fn in sorted(files):
                    full = os.path.join(root_d, fn)
                    rel = os.path.relpath(full, pkg_root).replace("\\", "/")
                    zf.write(full, arcname=rel)
                    file_count += 1

        if cache_copy:
            cache_abs = os.path.abspath(cache_copy)
            os.makedirs(os.path.dirname(cache_abs), exist_ok=True)
            shutil.copy2(out_abs, cache_abs)

        return {
            "out_zip": out_abs,
            "cache_copy": os.path.abspath(cache_copy) if cache_copy else "",
            "zip_size": os.path.getsize(out_abs),
            "xex_size": meta["file_size"],
            "title_id": meta.get("title_id") or "",
            "direct_boot": bool(meta["has_direct_boot_marker"]),
            "files_count": file_count,
        }
    finally:
        shutil.rmtree(stage_dir, ignore_errors=True)


def main() -> int:
    parser = argparse.ArgumentParser(
        description="Validate patched Salvia.xex and package a Drive-Builder-ready Direct-Boot ZIP."
    )
    parser.add_argument("--xex", required=True, help="Path to patched Salvia.xex.")
    parser.add_argument(
        "--base-zip",
        default="",
        help="Optional upstream Salvia 360 release ZIP to merge cores/shaders/assets from.",
    )
    parser.add_argument(
        "--out",
        default=os.path.join(REPO_ROOT, "dist", "Salvia-DirectBoot-Xbox360.zip"),
        help="Output ZIP path (default: dist/Salvia-DirectBoot-Xbox360.zip).",
    )
    parser.add_argument(
        "--cache-copy",
        default=os.path.join(REPO_ROOT, "cache", "packages", "Salvia-DirectBoot-Xbox360-local.zip"),
        help="Optional secondary copy into Drive Builder package cache.",
    )
    parser.add_argument(
        "--allow-unpatched",
        action="store_true",
        help="Allow packaging even if C360_SALVIA_DIRECT_BOOT_V1 marker is absent (writes direct_boot=false).",
    )
    args = parser.parse_args()

    try:
        res = package_salvia_bridge(
            salvia_xex=args.xex,
            out_zip=args.out,
            base_salvia_zip=args.base_zip,
            cache_copy=args.cache_copy,
            allow_unpatched=args.allow_unpatched,
        )
    except Exception as exc:
        print(f"ERROR: {exc}", file=sys.stderr)
        return 1

    mode_str = "Direct-Boot ENABLED" if res["direct_boot"] else "Stock Fallback (unpatched)"
    print(
        f"Packaged Salvia.xex [{mode_str}] ({res['xex_size']} bytes, {res['files_count']} files) -> "
        f"{res['out_zip']} ({res['zip_size']} bytes)"
    )
    if res["cache_copy"]:
        print(f"Copied Drive Builder local cache -> {res['cache_copy']}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
