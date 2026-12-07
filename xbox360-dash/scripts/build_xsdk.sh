#!/usr/bin/env bash
# Clean-room Xbox 360 Dashboard build using open-source xenosworks/xsdk (MIT).
# Produces build-xsdk/360Central.xex and packages dist/360Central-Xbox360.zip.
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
DASH_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
REPO_ROOT="$(cd "$DASH_DIR/.." && pwd)"

XSDK_ROOT="${XSDK_ROOT:-$HOME/xsdk}"
XSDK_TOOLCHAIN="${XSDK_TOOLCHAIN:-$HOME/xsdk-gcc}"
MBEDTLS_XENON_DIR="${MBEDTLS_XENON_DIR:-$HOME/xsdk-deps/mbedtls-xenon}"
CURL_XENON_DIR="${CURL_XENON_DIR:-$HOME/xsdk-deps/curl-xenon}"
BUILD_DIR="${BUILD_DIR:-$DASH_DIR/build-xsdk}"
VERSION_STR="${VERSION_STR:-0.0.5}"
OUT_ZIP="${OUT_ZIP:-$REPO_ROOT/dist/360Central-Xbox360.zip}"
CACHE_COPY="${CACHE_COPY:-$REPO_ROOT/cache/packages/360Central-Xbox360-local.zip}"
SKIP_PACKAGE=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --xsdk-root)      XSDK_ROOT="$2"; shift 2 ;;
        --xsdk-toolchain) XSDK_TOOLCHAIN="$2"; shift 2 ;;
        --mbedtls-dir)    MBEDTLS_XENON_DIR="$2"; shift 2 ;;
        --curl-dir)       CURL_XENON_DIR="$2"; shift 2 ;;
        --build-dir)      BUILD_DIR="$2"; shift 2 ;;
        --version)        VERSION_STR="$2"; shift 2 ;;
        --out)            OUT_ZIP="$2"; shift 2 ;;
        --cache-copy)     CACHE_COPY="$2"; shift 2 ;;
        --skip-package)   SKIP_PACKAGE=1; shift ;;
        *)
            echo "Unknown argument: $1" >&2
            exit 2
            ;;
    esac
done

if [[ ! -f "$XSDK_ROOT/cmake/xsdk.cmake" ]]; then
    echo "ERROR: xsdk not found at $XSDK_ROOT (expected $XSDK_ROOT/cmake/xsdk.cmake)." >&2
    echo "Install xsdk from https://github.com/xenosworks/xsdk (see xbox360-dash/BUILD.md)." >&2
    exit 1
fi
if [[ ! -x "$XSDK_TOOLCHAIN/bin/powerpc-xsdk-elf-g++" ]]; then
    echo "ERROR: powerpc-xsdk-elf-g++ not found at $XSDK_TOOLCHAIN/bin/." >&2
    echo "Build the xsdk toolchain first: cd \"$XSDK_ROOT\" && tools/toolchain/build.sh" >&2
    exit 1
fi
if [[ ! -f "$XSDK_ROOT/build/libxsdk.a" ]]; then
    echo "ERROR: $XSDK_ROOT/build/libxsdk.a missing — run 'make -j\$(nproc)' inside $XSDK_ROOT first." >&2
    exit 1
fi

# Convert tag/version like v0.0.5 or 0.0.5-beta into four-part XEX2 version a.b.c.0
CLEAN_VER="$(echo "$VERSION_STR" | sed -E 's/^v//; s/[^0-9.].*$//')"
IFS='.' read -r V1 V2 V3 V4 <<< "${CLEAN_VER:-0.0.5}"
XEX_VER="${V1:-0}.${V2:-0}.${V3:-5}.${V4:-0}"

GENERATOR="Ninja"
if ! command -v ninja >/dev/null 2>&1; then
    GENERATOR="Unix Makefiles"
fi

EXTRA_CMAKE_ARGS=()
if [[ -f "$MBEDTLS_XENON_DIR/CMakeLists.txt" && -f "$CURL_XENON_DIR/CMakeLists.txt" ]]; then
    echo "==> Enabling native HTTPS (mbedtls-xenon + curl-xenon)"
    EXTRA_CMAKE_ARGS+=(
        "-DMBEDTLS_XENON_DIR=$MBEDTLS_XENON_DIR"
        "-DCURL_XENON_DIR=$CURL_XENON_DIR"
    )
fi

echo "==> Configuring 360Central for Xbox 360 (xsdk=$XSDK_ROOT, toolchain=$XSDK_TOOLCHAIN, version=$XEX_VER)"
cmake -S "$DASH_DIR" -B "$BUILD_DIR" -G "$GENERATOR" \
    -DCMAKE_TOOLCHAIN_FILE="$XSDK_ROOT/cmake/xsdk.cmake" \
    -DXSDK_TOOLCHAIN="$XSDK_TOOLCHAIN" \
    -DCMAKE_BUILD_TYPE=Release \
    -DC360_XEX_VERSION="$XEX_VER" \
    "${EXTRA_CMAKE_ARGS[@]}"

echo "==> Building 360Central.xex"
cmake --build "$BUILD_DIR" --parallel

XEX_OUT="$BUILD_DIR/360Central.xex"
if [[ ! -f "$XEX_OUT" ]]; then
    echo "ERROR: Expected compiled XEX not found at $XEX_OUT" >&2
    exit 1
fi
ls -lh "$XEX_OUT"

PLUGIN_OUT="$BUILD_DIR/360CentralPlugin.xex"
PLUGIN_ARGS=()
if [[ -f "$PLUGIN_OUT" ]]; then
    ls -lh "$PLUGIN_OUT"
    PLUGIN_ARGS=(--plugin "$PLUGIN_OUT")
else
    echo "WARNING: 360CentralPlugin.xex not found at $PLUGIN_OUT" >&2
fi

if [[ "$SKIP_PACKAGE" -eq 0 ]]; then
    echo "==> Packaging 360Central-Xbox360.zip"
    python3 "$DASH_DIR/scripts/package_dash.py" \
        --xex "$XEX_OUT" \
        "${PLUGIN_ARGS[@]}" \
        --out "$OUT_ZIP" \
        --cache-copy "$CACHE_COPY" \
        --version "$VERSION_STR"
fi
