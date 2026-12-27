# 360Central Network Audio (PC Bluetooth Bridge) & PC-Offloaded Video Streaming Protocol v2

Enables an Xbox 360 running **360Central** (`360Central.xex` + resident `360CentralPlugin.xex`) to stream:
1. **Low-latency 48 kHz Stereo / 5.1 Surround PCM Audio over LAN UDP (`port 36002`)** to a paired Windows or macOS machine running 360Central Desktop — with desktop-side UDP sequence reordering (10 ms jitter window), packet loss concealment (PLC), and dual-layer frozen-buffer anti-beep protection, feeding WebAudio (`AudioWorklet`) or OBS Studio.
2. **PC-Offloaded 30 fps Live Video over LAN TCP (`port 36003`)** (toggleable inside the Xbox 360 dashboard menu): the Xbox 360 sends ultra-thin pipelined dirty 16×16 tiles (`CODEC_TILE_565 = 4`) with zero DCT/Huffman CPU load, while the paired desktop/laptop performs persistent canvas reconstruction, decoupled background JPEG encoding, optional 720p HD bicubic/Lanczos upscaling + unsharp masking, and OBS Studio / WebView streaming.
3. **Guide HUD `"360Central Home"` Branding**: Resident `360CentralPlugin.xex` patches `hud.xex` `"Xbox Home"` labels to `"360Central Home"` while `launch.ini` routes `Default` directly back to `360Central.xex`.

---

## 1. Audio Stream Packet Format (UDP Port `36002`)

Every UDP datagram starts with a **16-byte little-endian header**, followed immediately by interleaved 16-bit signed little-endian (`s16le`) PCM samples:

| Offset | Size | Type | Field | Value / Notes |
|---|---|---|---|---|
| `0` | 6 | `char[6]` | `magic` | `"C360A1"` |
| `6` | 2 | `u16` | `flags` | Bit 0: `1` = test tone; Bit 1: `1` = 5.1 surround |
| `8` | 4 | `u32` | `sequence` | Monotonic packet counter for loss & reorder detection |
| `12` | 2 | `u16` | `sample_rate_div10` | `4800` (= 48,000 Hz) or `4410` (= 44,100 Hz) |
| `14` | 1 | `u8` | `channels` | `2` (stereo) or `6` (5.1 surround: FL, FR, FC, LFE, BL, BR) |
| `15` | 1 | `u8` | `bits_per_sample` | `16` (`s16le`) |
| `16` | `N` | `int16_t[]` | `pcm_samples` | 256 stereo frames (1024 B) or 86/86/84 5.1 frames (1032/1032/1008 B) |

---

## 2. Video Stream Frame Format (TCP Port `36003`)

Persistent TCP stream from Xbox 360 → PC/Mac; each frame is prefixed with a **16-byte little-endian header**:

| Offset | Size | Type | Field | Value / Notes |
|---|---|---|---|---|
| `0` | 6 | `char[6]` | `magic` | `"C360V1"` |
| `6` | 1 | `u8` | `codec` | `1` = JPEG, `2` = Raw RGB565 (LE), `3` = BMP, `4` = Dirty 16×16 Tile-Delta RGB565 (PC-Offloaded) |
| `7` | 1 | `u8` | `flags` | For `codec=4`: Bit 0 = `1` Keyframe (reset canvas); Bit 1 = `1` Title/Game Loading transition keepalive; Bit 2 (`0x04`) = `1` More tile chunks follow for the same frame |
| `8` | 2 | `u16` | `width` | e.g., `640`, `800`, `960`, or `1280` |
| `10` | 2 | `u16` | `height` | e.g., `360`, `448`, `544`, or `720` |
| `12` | 4 | `u32` | `payload_bytes` | Byte length of payload immediately following (`1 .. 4 MB`) |
| `16` | `payload_bytes` | `uint8_t[]` | `payload` | Codec-specific payload |

### Codec `4` (`CODEC_TILE_565`) Payload Structure
- A 1-byte payload `[0xFF]` indicates a no-change keepalive heartbeat.
- Otherwise, a packed sequence of dirty 16×16 tile records `[tx:u8, ty:u8, mode:u8, data...]`:
  - `mode = 0` (`TILE_SOLID`): 2-byte LE RGB565 solid color fill.
  - `mode = 1` (`TILE_RAW565`): 512 bytes of row-major 16×16 LE RGB565 pixels (lossless).
  - `mode = 2` (`TILE_RLE565`): `u16 LE rle_bytes` + PackBits-16 stream (`c < 128`: repeat next `u16` `c+1` times; `c >= 128`: copy `c-127` literal `u16` pixels) (lossless).
  - `mode = 3` (`TILE_HALF565`): 128 bytes of 8×8 LE RGB565 pixels (legacy; bicubic-upscaled on PC/Mac).
  - `mode = 4` (`TILE_BC1`): 128 bytes = 16 × 8-byte BC1/DXT1 opaque blocks (4×4 pixels each, full 16×16 resolution at 4:1 ratio; decoded natively by Pillow's `bcn` codec on PC/Mac).

---

## 3. Shared Console Config (`Apps/360Central/stream_config.json`)

Written atomically by `360Central.xex` whenever toggled in the Dashboard UI and hot-reloaded by `360CentralPlugin.xex` every ~1.5 seconds:

```json
{
  "schema_version": 1,
  "audio_enabled": false,
  "video_enabled": false,
  "audio_surround": true,
  "hdmi_audio_enabled": true,
  "guide_home_branding": true,
  "target_ip": "192.168.1.50",
  "audio_port": 36002,
  "video_port": 36003,
  "video_fps": 30,
  "video_width": 640,
  "video_height": 360
}
```
