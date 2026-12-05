# 360Central PC Companion LAN Bridge API (`v1`)

> Shared contract between **360Central Desktop** (`app.py` / `companion_server.py` on Windows & macOS) and **360Central Xbox 360 Dashboard** (`xbox360-dash/src/services/companion_client.cpp`).

---

## 1. UDP LAN Discovery (Port `36000`)

- **Probe packet (Xbox 360 → LAN broadcast `255.255.255.255:36000` or unicast):**
  ```text
  360CENTRAL_DISCOVER_V1
  ```
- **Response packet (Desktop PC/Mac → sender IP:port, UTF-8 JSON):**
  ```json
  {
    "protocol": "360CENTRAL_COMPANION_V1",
    "name": "Lukes-MacBook-Pro",
    "os": "macOS",
    "host_ip": "192.168.1.42",
    "http_port": 36001,
    "ai_enabled": true,
    "ai_model": "qwen2.5-14b-instruct",
    "version": "0.5.0"
  }
  ```
- **Manual fallback:** Users whose router blocks UDP broadcast can enter `<host_ip>` (and optional port, default `36001`) directly in the Xbox 360 Companion Pairing screen.

---

## 2. Authentication & Pairing

- Pairing uses an ephemeral **6-digit numeric PIN** displayed in the Desktop app (regeneratable at any time).
- All endpoints except `POST /api/companion/pair` require the paired device bearer token:
  ```http
  Authorization: Bearer <device_token>
  ```
- Desktop local management endpoints (`/api/companion/server/*`) require the local Desktop WebView session (`require_session()`), never exposed to unauthenticated LAN callers.

---

## 3. Companion REST Endpoints

### `POST /api/companion/pair`
Exchange the 6-digit PIN for a persistent device bearer token and optionally register the Xbox 360's built-in FTP server so completed downloads push straight to the console.

**Request:**
```json
{
  "pin": "482913",
  "console_name": "Xbox 360 (Living Room)",
  "console_ip": "192.168.1.88",
  "ftp_port": 21,
  "ftp_user": "xboxftp",
  "ftp_pass": "xboxftp",
  "ftp_device": "Hdd1"
}
```
**Response (`200 OK`):**
```json
{
  "ok": true,
  "token": "c360_...",
  "host_name": "Lukes-MacBook-Pro",
  "os": "macOS",
  "ai_enabled": true,
  "ai_model": "qwen2.5-14b-instruct",
  "ftp_auto_configured": true
}
```

### `GET /api/companion/status`
Returns live PC capabilities and queue summary.
```json
{
  "ok": true,
  "host_name": "Lukes-MacBook-Pro",
  "os": "macOS",
  "version": "0.5.0",
  "ai_enabled": true,
  "ai_model": "qwen2.5-14b-instruct",
  "active_queue_count": 2,
  "queued_count": 1,
  "queue_paused": false,
  "xbox_ftp_connected": true,
  "target_mode": "ftp",
  "target_device": "Hdd1"
}
```

### `POST /api/companion/discover/search`
Proxies Internet Archive search, item file listing, and remote `.zip` ROM pack browsing:
- **Search:** `{"query": "super metroid", "console": "snes", "page": 1, "limit": 20}`
- **Item files:** `{"mode": "files", "identifier": "nintendo-snes-romset", "console": "snes", "query": "metroid"}`
- **ZIP ROM pack contents:** `{"mode": "archive", "identifier": "nintendo-snes-romset", "archive": "SNES_USA.zip", "console": "snes", "query": "metroid"}`

### `POST /api/companion/queue/add`
Enqueues one or more downloads on the paired PC/Mac (automatically targeting the paired Xbox 360's FTP server when available).
```json
{
  "items": [
    {
      "identifier": "xbox360_halo3",
      "filename": "Halo 3 (USA).iso",
      "console": "xbox360",
      "item_title": "Halo 3"
    }
  ]
}
```

### `GET /api/companion/queue` · `POST /api/companion/queue/pause` · `POST /api/companion/queue/resume`
Inspects the live download/conversion/FTP-push queue and pauses or resumes it from the Xbox 360 controller.

### `POST /api/companion/ai/run` · `GET /api/companion/ai/status/<run_id>`
Runs a 360Central AI Chat prompt (`{"prompt": "Get me 20 popular N64 games"}`) on the paired PC/Mac and polls live stage, tool steps, streamed reply, and spawned download batch IDs.

### `POST /api/companion/sync-wishlist`
Synchronizes `Apps/360Central/pending_pc_queue.json` (items saved offline on Xbox 360 while gated) to the paired PC/Mac and optionally starts downloading & converting them immediately (`{"items": [...], "auto_start": true}` or `{"pull_from_ftp": true, "auto_start": true}`).

---

## 4. Heavy-File Capability Gating Matrix (On-Console)

| Condition | Standalone Xbox 360 | Paired PC/Mac Companion |
|---|---|---|
| Xbox 360 ISO / `.iso.gz` / SVOD | **Gated** → offer **Save to PC Wishlist** | **Allowed** (PC converts ISO → GOD & pushes over FTP) |
| Original Xbox ISO / `.xiso` | **Gated** → offer **Save to PC Wishlist** | **Allowed** (PC extracts XISO & pushes to `Games Xbox`) |
| `.7z` / `.rar` compressed archives | **Gated** → offer **Save to PC Wishlist** | **Allowed** (PC unpacks, validates, & pushes) |
| Large files (`>= 150 MB`) | **Gated** → offer **Save to PC Wishlist** | **Allowed** (PC stages & pushes) |
| Lightweight retro ROM (`< 150 MB`, direct playable) | **Allowed** (Phase 6 standalone TLS) | **Allowed** (PC sorts & pushes) |
| AI Chat | **Gated** (requires PC/Mac Companion + AI model) | **Allowed** |

## 5. Offline Wishlist File (`Apps/360Central/pending_pc_queue.json`)

```json
{
  "version": 1,
  "items": [
    {
      "id": "wl_1",
      "identifier": "xbox360_halo3",
      "filename": "Halo 3 (USA).iso",
      "title": "Halo 3",
      "console": "xbox360",
      "size_bytes": 7838695424,
      "reason": "Xbox 360 ISO requires PC/Mac Companion for ISO->GOD conversion",
      "added_unix": 1796420000
    }
  ]
}
```
