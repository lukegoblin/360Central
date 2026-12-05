#!/usr/bin/env python3
"""
360Central Repository Hygiene & Build Contract Verifier (CI Gate).

Verifies:
  1. Zero proprietary Microsoft Xbox 360 SDK (XDK) headers, libraries, or compiled binaries
     are tracked in Git (strict repository legal hygiene requirement).
  2. shared/consoles.json is valid JSON containing all 40 Salvia console core mappings.
  3. xbox360-dash/themes/*.json are valid JSON theme definitions.
  4. Every .cpp and .h source file under xbox360-dash/src/ is registered in
     xbox360-dash/360CentralDash.vcxproj so VS2010 XDK builds stay 100% in sync.
"""

import json
import os
import re
import subprocess
import sys

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

FORBIDDEN_FILENAMES = {
    "xtl.h",
    "xam.h",
    "xbox.h",
    "xgraphics.h",
    "xaudio2.h",
    "xinputdefs.h",
    "winsockx.h",
    "xboxkrnl.lib",
    "xapilib.lib",
    "xapilibd.lib",
    "d3d9.lib",
    "d3d9d.lib",
    "d3dx9.lib",
    "d3dx9d.lib",
    "xgraphics.lib",
    "xgraphicsd.lib",
    "xnet.lib",
    "xnetd.lib",
    "imagexex.exe",
    "xbecopy.exe",
    "xbdm.dll",
}

FORBIDDEN_EXTENSIONS = {".xex", ".xbe", ".lib", ".pdb", ".obj"}


def list_tracked_files():
    try:
        out = subprocess.check_output(
            ["git", "ls-files"],
            cwd=REPO_ROOT,
            text=True,
            stderr=subprocess.DEVNULL,
        )
        return [line.strip() for line in out.splitlines() if line.strip()]
    except Exception:
        files = []
        for root, dirs, fns in os.walk(REPO_ROOT):
            dirs[:] = [d for d in dirs if d not in (".git", "dist", "cache", "data", "__pycache__")]
            for fn in fns:
                rel = os.path.relpath(os.path.join(root, fn), REPO_ROOT).replace("\\", "/")
                files.append(rel)
        return files


def check_no_proprietary_xdk_files(tracked_files):
    violations = []
    for rel in tracked_files:
        base = os.path.basename(rel).lower()
        _, ext = os.path.splitext(base)
        if base in FORBIDDEN_FILENAMES:
            violations.append(f"Forbidden XDK file tracked: {rel}")
        elif ext in FORBIDDEN_EXTENSIONS:
            violations.append(f"Forbidden binary/lib extension ({ext}) tracked: {rel}")
    return violations


def check_consoles_manifest():
    path = os.path.join(REPO_ROOT, "shared", "consoles.json")
    if not os.path.isfile(path):
        return ["Missing shared/consoles.json"]
    with open(path, "r", encoding="utf-8") as f:
        data = json.load(f)
    consoles = data.get("consoles")
    if not isinstance(consoles, dict):
        return ["shared/consoles.json missing 'consoles' object"]
    salvia_count = sum(
        1 for c in consoles.values()
        if isinstance(c, dict) and c.get("salvia_core")
    )
    if salvia_count < 40:
        return [f"Expected >= 40 Salvia console mappings in shared/consoles.json, found {salvia_count}"]
    return []


def check_themes():
    themes_dir = os.path.join(REPO_ROOT, "xbox360-dash", "themes")
    if not os.path.isdir(themes_dir):
        return ["Missing xbox360-dash/themes/ directory"]
    errors = []
    found = 0
    for fn in sorted(os.listdir(themes_dir)):
        if not fn.endswith(".json"):
            continue
        found += 1
        full = os.path.join(themes_dir, fn)
        try:
            with open(full, "r", encoding="utf-8") as f:
                obj = json.load(f)
            for req in ("id", "name", "default_layout"):
                if not obj.get(req):
                    errors.append(f"Theme {fn} missing required field '{req}'")
        except Exception as exc:
            errors.append(f"Invalid theme JSON {fn}: {exc}")
    if found < 3:
        errors.append(f"Expected >= 3 bundled themes, found {found}")
    return errors


def check_vcxproj_sync():
    vcxproj = os.path.join(REPO_ROOT, "xbox360-dash", "360CentralDash.vcxproj")
    src_root = os.path.join(REPO_ROOT, "xbox360-dash", "src")
    if not os.path.isfile(vcxproj):
        return ["Missing xbox360-dash/360CentralDash.vcxproj"]

    with open(vcxproj, "r", encoding="utf-8") as f:
        xml_text = f.read()

    included = set(
        m.replace("\\", "/")
        for m in re.findall(r'Include="(src\\[^"]+)"', xml_text)
    )
    errors = []
    disk_files = set()
    for root, _, fns in os.walk(src_root):
        for fn in fns:
            if not fn.endswith((".cpp", ".h")):
                continue
            rel = os.path.relpath(os.path.join(root, fn), os.path.join(REPO_ROOT, "xbox360-dash")).replace("\\", "/")
            disk_files.add(rel)
            if rel not in included:
                errors.append(f"Source file not registered in 360CentralDash.vcxproj: {rel}")

    for inc in sorted(included):
        if inc not in disk_files:
            errors.append(f"360CentralDash.vcxproj references missing file: {inc}")

    return errors


def main():
    tracked = list_tracked_files()
    errors = []
    errors.extend(check_no_proprietary_xdk_files(tracked))
    errors.extend(check_consoles_manifest())
    errors.extend(check_themes())
    errors.extend(check_vcxproj_sync())

    if errors:
        print("REPO HYGIENE CHECK FAILED:")
        for e in errors:
            print(f"  - {e}")
        return 1

    print(
        f"REPO_HYGIENE_OK (tracked={len(tracked)}, xdk_files=0, "
        f"consoles=40+, themes=ok, vcxproj_sync=ok)"
    )
    return 0


if __name__ == "__main__":
    sys.exit(main())
