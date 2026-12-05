# 360Central Resident DashLaunch System Plugin (`360CentralPlugin.xex`)

Lightweight resident Xbox 360 system DLL loaded via DashLaunch `launch.ini`:

```ini
[Plugins]
plugin2 = Usb:\Apps\360Central\360CentralPlugin.xex
```

### Capabilities
1. **Guide Button `"360Central Home"` Branding:** Patches Xbox Guide `hud.xex` `"Xbox Home"` / `"Return to Xbox Home"` strings in memory to **`360Central Home`** so pressing the Guide button inside any game matches your 360Central dashboard.
2. **In-Game Network Audio Streaming (PC/Mac Bluetooth Bridge):** Taps the Xbox 360 48 kHz stereo hardware mixer (`XAudioRegisterRenderDriverClient`) and streams low-latency `C360A1` UDP packets (port `36002`) to your paired Windows or macOS machine running 360Central Desktop — letting your laptop/PC route Xbox 360 game audio directly to Bluetooth headphones, AirPods, or speakers.
3. **Zero-Reboot Control:** Hot-reloads `Apps/360Central/stream_config.json` every 2 seconds whenever you toggle Audio/Video streaming or Guide Home branding inside the 360Central Dashboard menu.

### Building (Windows + VS2010 + `%XEDK%`)
Open `360CentralPlugin.vcxproj` in VS2010 (`Release | Xbox 360`) and copy `Xbox 360\Release\360CentralPlugin.xex` next to `360Central.xex` (or pass `--plugin-xex` to `xbox360-dash/scripts/package_dash.py`).
