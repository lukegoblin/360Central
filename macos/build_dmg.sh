#!/bin/bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT_DIR"

VENV_DIR="$ROOT_DIR/.build-venv"
BUILD_DIR="$ROOT_DIR/build"
DIST_DIR="$ROOT_DIR/dist"
APP_DIR="$DIST_DIR/360Central.app"
DMG_STAGE="$DIST_DIR/dmg_stage"
DMG_PATH="$DIST_DIR/360Central.dmg"

PYTHON_BIN="${PYTHON_BIN:-$(command -v python3 || echo /usr/bin/python3)}"

if [ ! -x "$VENV_DIR/bin/python" ]; then
    echo "==> Creating build virtualenv at $VENV_DIR (using $PYTHON_BIN)"
    "$PYTHON_BIN" -m venv "$VENV_DIR"
fi

if ! "$VENV_DIR/bin/python" -c "import flask, internetarchive, requests, PIL, PyInstaller" >/dev/null 2>&1; then
    echo "==> Installing Python dependencies & PyInstaller"
    "$VENV_DIR/bin/pip" install --upgrade pip flask internetarchive requests Pillow pyinstaller
fi

echo "==> Generating AppIcon.icns"
mkdir -p "$BUILD_DIR" "$DIST_DIR"
rm -rf "$ROOT_DIR/macos/AppIcon.iconset" "$ROOT_DIR/macos/AppIcon.icns"
/usr/bin/clang -fobjc-arc -O2 -framework Cocoa "$ROOT_DIR/macos/make_icon.m" -o "$BUILD_DIR/make_icon"
if [ -f "$ROOT_DIR/static/app_icon.png" ]; then
    "$BUILD_DIR/make_icon" "$ROOT_DIR/macos/AppIcon.icns" "$ROOT_DIR/static/app_icon.png"
else
    "$BUILD_DIR/make_icon" "$ROOT_DIR/macos/AppIcon.icns"
fi

echo "==> Bundling Python backend with PyInstaller"
rm -rf "$BUILD_DIR/pyinstaller" "$DIST_DIR/c360_backend" "$APP_DIR"
export PYINSTALLER_CONFIG_DIR="${PYINSTALLER_CONFIG_DIR:-$BUILD_DIR/pyi_cache}"
"$VENV_DIR/bin/pyinstaller" \
    --noconfirm \
    --clean \
    --onedir \
    --name c360_backend \
    --distpath "$DIST_DIR" \
    --workpath "$BUILD_DIR/pyinstaller" \
    --specpath "$BUILD_DIR" \
    --add-data "$ROOT_DIR/templates:templates" \
    --add-data "$ROOT_DIR/static:static" \
    --add-data "$ROOT_DIR/shared:shared" \
    --hidden-import xbox360_manager \
    --hidden-import ai_assistant \
    --hidden-import companion_server \
    --hidden-import stream_receiver \
    --hidden-import PIL.Image \
    --hidden-import PIL.ImageDraw \
    --hidden-import PIL.ImageFilter \
    --hidden-import PIL.ImageFont \
    --hidden-import PIL.JpegImagePlugin \
    --collect-all internetarchive \
    --collect-data certifi \
    "$ROOT_DIR/app.py"

echo "==> Assembling 360Central.app bundle"
mkdir -p "$APP_DIR/Contents/MacOS" "$APP_DIR/Contents/Resources/backend"
cp "$ROOT_DIR/macos/Info.plist" "$APP_DIR/Contents/Info.plist"
printf "APPL????" > "$APP_DIR/Contents/PkgInfo"
cp "$ROOT_DIR/macos/AppIcon.icns" "$APP_DIR/Contents/Resources/AppIcon.icns"
cp -R "$DIST_DIR/c360_backend/"* "$APP_DIR/Contents/Resources/backend/"
rm -rf "$DIST_DIR/c360_backend"

echo "==> Compiling native Cocoa + WebKit launcher"
/usr/bin/clang -fobjc-arc -O2 -framework Cocoa -framework WebKit \
    "$ROOT_DIR/macos/360CentralApp.m" -o "$APP_DIR/Contents/MacOS/360Central"

/usr/bin/plutil -lint "$APP_DIR/Contents/Info.plist"

echo "==> Ad-hoc code signing 360Central.app"
/usr/bin/codesign --force --deep --sign - "$APP_DIR"
/usr/bin/codesign --verify --deep --strict "$APP_DIR"

echo "==> Creating $DMG_PATH"
rm -rf "$DMG_STAGE" "$DMG_PATH"
mkdir -p "$DMG_STAGE"
cp -R "$APP_DIR" "$DMG_STAGE/360Central.app"
ln -s /Applications "$DMG_STAGE/Applications"
for attempt in 1 2 3; do
    if /usr/bin/hdiutil create -volname "360Central" -srcfolder "$DMG_STAGE" -ov -format UDZO "$DMG_PATH"; then
        break
    fi
    if [ "$attempt" -eq 3 ]; then
        echo "Failed to create DMG after 3 attempts" >&2
        exit 1
    fi
    echo "==> hdiutil busy, retrying ($attempt/3)..."
    sleep 3
done
rm -rf "$DMG_STAGE"
/usr/bin/hdiutil verify "$DMG_PATH"

echo "==> Done!"
echo "    App bundle : $APP_DIR"
echo "    Disk image : $DMG_PATH"
