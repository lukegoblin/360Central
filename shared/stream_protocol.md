# 360Central Network Audio (PC Bluetooth Bridge) & Video Streaming Protocol v1

Enables an Xbox 360 running **360Central** (`360Central.xex` + resident `360CentralPlugin.xex`) to stream:
1. **Low-latency 48 kHz Stereo PCM Audio over LAN UDP (`port 36002`)** to a paired Windows or macOS machine running 360Central Desktop — allowing the PC/Mac to act as a **Bluetooth audio bridge** to any Bluetooth headphones, AirPods, or speakers.
2. **Optional Live Video over LAN TCP (`port 36003`)** (toggleable inside the Xbox 360 dashboard menu) rendered live inside 360Central Desktop.
3. **Guide HUD `"360Central Home"` Branding**: Resident `360CentralPlugin.xex` patches `hud.xex` `"Xbox Home"` labels to `"360Central Home"` while `launch.ini` routes `Default` directly back to `360Central.xex`.

---

## 1. Audio Stream Packet Format (UDP Port `36002`)

Every UDP datagram starts with a **16-byte little-endian header**, followed immediately by interleaved 16-bit signed little-endian (`s16le`) stereo PCM samples:

| Offset | Size | Type | Field | Value / Notes |
|---|---|---|---|---|
| `0` | 6 | `char[6]` | `magic` | `"C360A1"` |
| `6` | 2 | `u16` | `flags` | Bit 0: `1` = test tone, `0` = live Xbox 360 mix |
| `8` | 4 | `u32` | `sequence` | Monotonic packet counter for loss detection |
| `12` | 2 | `u16` | `sample_rate_div10` | `4800` (= 48,000 Hz) or `4410` (= 44,100 Hz) |
| `14` | 1 | `u8` | `channels` | `2` (stereo) |
| `15` | 1 | `u8` | `bits_per_sample` | `16` (`s16le`) |
| `16` | `N` | `int16_t[]` | `pcm_samples` | Typically 256–512 stereo frames (`1024–2048` bytes; ~5.3–10.6 ms per packet, ~1.5 Mbps) |

---

## 2. Video Stream Frame Format (TCP Port `36003`)

Persistent TCP stream from Xbox 360 → PC/Mac; each frame is prefixed with a **16-byte little-endian header**:

| Offset | Size | Type | Field | Value / Notes |
|---|---|---|---|---|
| `0` | 6 | `char[6]` | `magic` | `"C360V1"` |
| `6` | 1 | `u8` | `codec` | `1` = JPEG, `2` = Raw RGB565 (little-endian), `3` = BMP |
| `7` | 1 | `u8` | `flags` | Reserved (`0`) |
| `8` | 2 | `u16` | `width` | e.g., `640` or `480` |
| `10` | 2 | `u16` | `height` | e.g., `360` or `270` |
| `12` | 4 | `u32` | `payload_bytes` | Byte length of image payload immediately following (`<= 2 MB`) |
| `16` | `payload_bytes` | `uint8_t[]` | `payload` | JPEG bytes (codec 1), RGB565 pixels (codec 2), or BMP bytes (codec 3) |

---

## 3. Shared Console Config (`Apps/360Central/stream_config.json`)

Written atomically by `360Central.xex` whenever toggled in the Dashboard UI and hot-reloaded by `360CentralPlugin.xex` every ~2 seconds:

```json
{
  "schema_version": 1,
  "audio_enabled": false,
  "video_enabled": false,
  "guide_home_branding": true,
  "target_ip": "192.168.1.50",
  "audio_port": 36002,
  "video_port": 36003,
  "video_fps": 15,
  "video_width": 640,
  "video_height": 360
}
```
