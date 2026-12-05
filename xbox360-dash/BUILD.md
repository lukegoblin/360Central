# 360Central Xbox 360 Dashboard — Build & Developer Guide (`xbox360-dash/`)

This directory contains the native C++ Xbox 360 dashboard (`360Central.xex`).

It builds **100% clean-room** using the open-source MIT-licensed **[`xenosworks/xsdk`](https://github.com/xenosworks/xsdk)** (recommended — also built automatically by GitHub Actions on every release!) and maintains full backward compatibility with Visual Studio 2010 + Microsoft XDK (`%XEDK%`).

> **Legal / Repository Hygiene Notice:** No proprietary Microsoft XDK headers, libraries, or binaries are stored in this repository. Only original C++ source code, GLSL shaders, CMake/project files, and public-domain `stb_image.h` are committed.

---

## For End Users (Zero SDK Needed)

Every GitHub Release of **360Central** includes a prebuilt **`360Central-Xbox360.zip`** compiled cleanly in GitHub Actions via `xenosworks/xsdk`.

- Open **360Central** on Windows or macOS → **Drive Builder** → keep **360Central Dashboard** checked → click **Build Drive**.
- 360Central automatically downloads `360Central-Xbox360.zip`, installs `Apps/360Central/360Central.xex`, and configures `launch.ini` so your Xbox 360 boots directly into **360Central**.

---

## Recommended: Clean-Room Build with `xenosworks/xsdk` (Linux or Windows WSL2)

### 1. Install `xsdk` Once (Linux or Windows WSL2 Debian/Ubuntu)

```bash
sudo apt update
sudo apt install -y build-essential bison flex texinfo libgmp-dev libmpfr-dev libmpc-dev \
    curl xz-utils patch python3 cmake ninja-build git

git clone https://github.com/xenosworks/xsdk.git ~/xsdk
cd ~/xsdk && PREFIX=$HOME/xsdk-gcc WORK=/tmp/xsdk-work JOBS=$(nproc) bash tools/toolchain/build.sh
rm -rf /tmp/xsdk-work

git clone --depth 1 --branch xenon https://github.com/xenosworks/glslang-xenon.git ~/glslang-xenon
cd ~/glslang-xenon && python3 update_glslang_sources.py
cmake -S ~/glslang-xenon -B ~/glslang-xenon/build -G Ninja \
    -DCMAKE_BUILD_TYPE=Release -DENABLE_OPT=ON -DSPIRV_SKIP_EXECUTABLES=ON -DGLSLANG_TESTS=OFF
cmake --build ~/glslang-xenon/build --parallel
cp ~/glslang-xenon/build/StandAlone/glslang ~/xsdk-gcc/bin/glslang

cd ~/xsdk && PATH="$HOME/xsdk-gcc/bin:$PATH" make -j$(nproc)
```

### 2. Compile & Package `360Central.xex`

```bash
chmod +x xbox360-dash/scripts/build_xsdk.sh
./xbox360-dash/scripts/build_xsdk.sh
```

Outputs:
- `xbox360-dash/build-xsdk/360Central.xex` (valid retail-kernel `XEX2`, Title ID `360C0001`)
- `dist/360Central-Xbox360.zip` + `.sha256`
- `cache/packages/360Central-Xbox360-local.zip` (picked up automatically by the desktop Drive Builder)

On Windows with WSL2 + `xsdk` installed at `~/xsdk` and `~/xsdk-gcc`, the desktop app automatically detects **`xsdk (WSL2) Ready`** and lets you click **Build `360Central.xex`** directly in the UI.

---

## Alternative: Local Windows Build with Visual Studio 2010 + XDK

If you already have Visual Studio 2010 and `%XEDK%` installed on Windows:

```powershell
# Release build + package into dist\360Central-Xbox360.zip
.\xbox360-dash\scripts\build_xex.ps1
```

Or open `xbox360-dash\360CentralDash.sln` in Visual Studio 2010 and build **`Release | Xbox 360`**.

---

## Dashboard Quick Controls (Hardware & Xenia)

- **LB / RB:** Switch category filters (All, Xbox 360, XBLA, OG Xbox, Salvia Retro, Favorites, Recent).
- **A Button:** Launch game (direct-boots Salvia ROMs via `salvia_handoff.json`; multi-disc picker for multi-disc titles).
- **X Button:** Open Game Details (Title Updates, DLC, Trainers/Cheats, Multi-Disc, LiNK System Link).
- **Y Button:** Search / On-Screen Keyboard.
- **Back:** Open Quick Menu (Library Rescan, Cover Scraper, File Manager, Built-in FTP & SMC Fan Control, DashLaunch & Live Blocking Editor, Themes, PC Companion / Discover, Audio Bluetooth Bridge & Video Stream).
- **Start + Back (held):** Return cleanly to system dashboard.
