"""
360Central Cross-Platform Xbox 360 Network Audio (PC/Mac Bluetooth Bridge)
& PC-Offloaded Live Video Stream Receiver.

Architecture — Thin Xbox Capture, Heavy PC/Mac Encode:
  - Receives low-latency 48 kHz 16-bit Stereo / 5.1 Surround PCM audio over UDP (port 36002,
    magic 'C360A1'), guards against out-of-order packets and frozen/looping emulator exit beeps,
    coalesces into smooth ~16ms frames, and streams cleanly to WebAudio / OBS / VLC.
  - Receives ultra-thin tile-delta video frames over TCP (port 36003, magic 'C360V1',
    CODEC_TILE_565=4, plus legacy JPEG=1 / RGB565=2 / BMP=3). The paired desktop/laptop
    handles persistent canvas reconstruction, bicubic upscaling of any low-bandwidth tiles,
    and high-quality C-native JPEG encoding (Pillow libjpeg, 4:4:4 Q90) with an automatic
    pure-Python BMP fallback if Pillow is unavailable.
"""

import array
import collections
import io
import math
import queue
import socket
import struct
import sys
import threading
import time
import zlib

try:
    from PIL import Image as _PILImage
    from PIL import ImageDraw as _PILImageDraw
    from PIL import ImageFilter as _PILImageFilter
    from PIL import ImageFont as _PILImageFont
    _HAS_PIL = True
    _RESAMPLING = getattr(_PILImage, "Resampling", _PILImage)
    _PIL_BICUBIC = getattr(_RESAMPLING, "BICUBIC")
    _PIL_LANCZOS = getattr(_RESAMPLING, "LANCZOS", _PIL_BICUBIC)
except Exception:
    _PILImage = None
    _PILImageDraw = None
    _PILImageFilter = None
    _PILImageFont = None
    _HAS_PIL = False
    _PIL_BICUBIC = None
    _PIL_LANCZOS = None

AUDIO_MAGIC = b"C360A1"
LOADING_MAGIC = b"C360L1"
VIDEO_MAGIC = b"C360V1"
PAD_MAGIC = b"C360P1"
DEFAULT_AUDIO_UDP_PORT = 36002
DEFAULT_VIDEO_TCP_PORT = 36003
DEFAULT_PAD_UDP_PORT = 36012

CODEC_JPEG = 1
CODEC_RGB565 = 2
CODEC_BMP = 3
CODEC_TILE_565 = 4

VIDEO_FLAG_KEYFRAME = 0x01
VIDEO_FLAG_LOADING = 0x02
VIDEO_FLAG_MORE_TILES = 0x04

TILE_SOLID = 0
TILE_RAW565 = 1
TILE_RLE565 = 2
TILE_HALF565 = 3
TILE_BC1 = 4

CODEC_NAMES = {
    CODEC_JPEG: "JPEG",
    CODEC_RGB565: "RGB565 (PC Encoded)" if _HAS_PIL else "RGB565",
    CODEC_BMP: "BMP",
    CODEC_TILE_565: "HD-Tiles (PC Encoded)" if _HAS_PIL else "HD-Tiles (BMP)",
}

_RGB565_BGR_LUT = None
_RGB565_RGB_TUPLE_LUT = None


def _get_rgb565_bgr_lut():
    """Precompute 65536-entry RGB565 -> 3-byte BGR24 table once (~10x faster than per-pixel Python math)."""
    global _RGB565_BGR_LUT
    if _RGB565_BGR_LUT is None:
        _RGB565_BGR_LUT = tuple(
            bytes((
                ((px & 0x1F) * 255) // 31,
                (((px >> 5) & 0x3F) * 255) // 63,
                (((px >> 11) & 0x1F) * 255) // 31,
            ))
            for px in range(65536)
        )
    return _RGB565_BGR_LUT


def _get_rgb565_rgb_tuple_lut():
    """Precompute 65536-entry RGB565 -> (R, G, B) tuple table for instant Pillow solid-tile fills."""
    global _RGB565_RGB_TUPLE_LUT
    if _RGB565_RGB_TUPLE_LUT is None:
        _RGB565_RGB_TUPLE_LUT = tuple(
            (
                (((px >> 11) & 0x1F) * 255) // 31,
                (((px >> 5) & 0x3F) * 255) // 63,
                ((px & 0x1F) * 255) // 31,
            )
            for px in range(65536)
        )
    return _RGB565_RGB_TUPLE_LUT


def _decode_rle565_tile(data, offset, rle_len):
    """Decode PackBits-16 RLE stream into exact 512 bytes (256 x little-endian RGB565 pixels)."""
    end = offset + rle_len
    if end > len(data):
        return None
    parts = []
    pixels = 0
    pos = offset
    while pos < end and pixels < 256:
        ctrl = data[pos]
        pos += 1
        if ctrl < 128:
            count = ctrl + 1
            if pos + 2 > end:
                return None
            px = data[pos:pos + 2]
            pos += 2
            if pixels + count > 256:
                count = 256 - pixels
            parts.append(px * count)
            pixels += count
        else:
            count = ctrl - 127
            nbytes = count * 2
            if pos + nbytes > end:
                return None
            if pixels + count > 256:
                count = 256 - pixels
                nbytes = count * 2
            parts.append(data[pos:pos + nbytes])
            pos += nbytes
            pixels += count
    if pixels < 256:
        parts.append(b"\x00\x00" * (256 - pixels))
    out = b"".join(parts)
    return out if len(out) == 512 else out[:512]


def _decode_bc1_tile_rgb565(raw):
    """Pure-Python BC1/DXT1 decoder for one 16x16 tile -> 512 bytes of row-major LE RGB565.

    Used only when Pillow is unavailable; matches Pillow's native 'bcn' decoder (c0 > c1 4-color
    opaque mode: 0=c0, 1=c1, 2=2/3c0+1/3c1, 3=1/3c0+2/3c1).
    """
    out = array.array("H", [0] * 256)
    blk = 0
    for by in range(0, 16, 4):
        for bx in range(0, 16, 4):
            c0, c1, bits = struct.unpack_from("<HHI", raw, blk * 8)
            blk += 1
            r0, g0, b0 = (c0 >> 11) & 31, (c0 >> 5) & 63, c0 & 31
            r1, g1, b1 = (c1 >> 11) & 31, (c1 >> 5) & 63, c1 & 31
            if c0 > c1:
                c2 = (((2 * r0 + r1 + 1) // 3) << 11) | (((2 * g0 + g1 + 1) // 3) << 5) | ((2 * b0 + b1 + 1) // 3)
                c3 = (((r0 + 2 * r1 + 1) // 3) << 11) | (((g0 + 2 * g1 + 1) // 3) << 5) | ((b0 + 2 * b1 + 1) // 3)
                pal = (c0, c1, c2, c3)
            else:
                c2 = (((r0 + r1) >> 1) << 11) | (((g0 + g1) >> 1) << 5) | ((b0 + b1) >> 1)
                pal = (c0, c1, c2, 0)
            for py in range(4):
                row_off = ((by + py) << 4) + bx
                for px in range(4):
                    sel = (bits >> (((py << 2) | px) << 1)) & 3
                    out[row_off + px] = pal[sel]
    if sys.byteorder != "little":
        out.byteswap()
    return out.tobytes()


def _rgb565_to_bmp(width, height, rgb565_bytes):
    """Convert a raw little-endian RGB565 frame into an uncompressed 24-bit BMP at C-speed (zero external deps)."""
    expected = width * height * 2
    if width <= 0 or height <= 0 or len(rgb565_bytes) < expected:
        return b""
    lut = _get_rgb565_bgr_lut()
    px_arr = array.array("H")
    px_arr.frombytes(rgb565_bytes[:expected])
    if sys.byteorder != "little":
        px_arr.byteswap()

    row_stride = (width * 3 + 3) & ~3
    pad = b"\x00" * (row_stride - width * 3)
    lut_get = lut.__getitem__
    join_b = b"".join
    rows = []
    # BMP stores rows bottom-to-top, BGR order
    for y in range(height - 1, -1, -1):
        start = y * width
        row_b = join_b(map(lut_get, px_arr[start:start + width]))
        rows.append(row_b + pad if pad else row_b)
    pixel_data = join_b(rows)

    img_size = len(pixel_data)
    file_size = 54 + img_size
    bmp_header = struct.pack(
        "<2sIHHI", b"BM", file_size, 0, 0, 54
    ) + struct.pack(
        "<IiiHHIIiiII", 40, width, height, 1, 24, 0, img_size, 2835, 2835, 0, 0
    )
    return bmp_header + pixel_data


def _encode_pil_image_jpeg(img, width):
    """PC-offloaded high-quality JPEG encoding (4:4:4 crisp chroma <= 640px, high-clarity 4:2:2 for 720p)."""
    buf = io.BytesIO()
    quality = 90 if width <= 640 else 89
    subsampling = 0 if width <= 640 else 1
    img.save(buf, format="JPEG", quality=quality, subsampling=subsampling, optimize=False)
    return buf.getvalue()


def encode_video_snapshot(snap, pc_upscale_720p=True):
    """Convert an immutable frame snapshot into (bytes, mime, out_width, out_height) off the TCP thread.

    Performs C-native BGR;16 conversion, bicubic half-tile restoration, optional Lanczos/Bicubic
    1280x720 PC upscaling + subtle unsharp masking, and Pillow JPEG encoding (or BMP fallback).
    """
    kind, width, height, data, extra = snap
    if kind == "passthrough":
        return data, extra, width, height

    if _HAS_PIL:
        im = _PILImage.frombytes("RGB", (width, height), data, "raw", "BGR;16")
        if extra:
            if isinstance(extra, dict):
                bc1_tiles = extra.get("bc1")
                half_tiles = extra.get("half")
            else:
                bc1_tiles = None
                half_tiles = extra
            if bc1_tiles:
                for x0, y0, tw, th, raw128 in bc1_tiles:
                    t_im = _PILImage.frombytes("RGBA", (16, 16), raw128, "bcn", (1,))
                    if tw < 16 or th < 16:
                        t_im = t_im.crop((0, 0, tw, th))
                    im.paste(t_im, (x0, y0))
            if half_tiles:
                for x0, y0, tw, th, raw128 in half_tiles:
                    t_im = _PILImage.frombytes("RGB", (8, 8), raw128, "raw", "BGR;16").resize(
                        (16, 16), _PIL_BICUBIC
                    )
                    if tw < 16 or th < 16:
                        t_im = t_im.crop((0, 0, tw, th))
                    im.paste(t_im, (x0, y0))

        out_w, out_h = width, height
        if pc_upscale_720p and (width < 1280 or height < 720):
            if _PILImageFilter is not None:
                im = im.filter(_PILImageFilter.UnsharpMask(radius=0.8, percent=55, threshold=3))
            im = im.resize((1280, 720), _PIL_BICUBIC)
            out_w, out_h = 1280, 720
        return _encode_pil_image_jpeg(im, out_w), "image/jpeg", out_w, out_h

    return _rgb565_to_bmp(width, height, data), "image/bmp", width, height


class _VideoCanvasDecoder:
    """Fast flat-RGB565 per-connection canvas reconstructor.

    Maintains a persistent raw RGB565 buffer so TCP tile-delta assembly takes < 1 ms per frame
    with zero per-tile PIL object churn; heavy RGB conversion, 720p upscaling, sharpening, and
    JPEG encoding happen asynchronously on the dedicated Xbox360VideoEncoder thread.
    """

    def __init__(self):
        self._w = 0
        self._h = 0
        self._rgb565_canvas = bytearray()
        self._half_tiles = {}
        self._bc1_tiles = {}
        self._has_canvas = False

    def _ensure_canvas(self, width, height, reset=False):
        if reset or self._w != width or self._h != height or len(self._rgb565_canvas) != (width * height * 2):
            self._w = width
            self._h = height
            self._rgb565_canvas = bytearray(width * height * 2)
            self._half_tiles = {}
            self._bc1_tiles = {}
            self._has_canvas = False

    def _blit_tile_565(self, tx, ty, raw512):
        w, h = self._w, self._h
        x0 = tx * 16
        y0 = ty * 16
        tw = min(16, w - x0)
        th = min(16, h - y0)
        if tw <= 0 or th <= 0:
            return
        self._half_tiles.pop((tx, ty), None)
        self._bc1_tiles.pop((tx, ty), None)
        canvas = self._rgb565_canvas
        stride = w * 2
        tw_b = tw * 2
        if len(raw512) >= 512:
            mv = memoryview(raw512)
            row_dst = y0 * stride + x0 * 2
            for by in range(th):
                src_off = by * 32
                canvas[row_dst:row_dst + tw_b] = mv[src_off:src_off + tw_b]
                row_dst += stride

    def _blit_solid_565(self, tx, ty, px_bytes):
        w, h = self._w, self._h
        x0 = tx * 16
        y0 = ty * 16
        tw = min(16, w - x0)
        th = min(16, h - y0)
        if tw <= 0 or th <= 0:
            return
        self._half_tiles.pop((tx, ty), None)
        self._bc1_tiles.pop((tx, ty), None)
        canvas = self._rgb565_canvas
        stride = w * 2
        tw_b = tw * 2
        row_fill = px_bytes * tw
        row_dst = y0 * stride + x0 * 2
        for _ in range(th):
            canvas[row_dst:row_dst + tw_b] = row_fill
            row_dst += stride

    def _blit_half_565(self, tx, ty, raw128):
        w, h = self._w, self._h
        x0 = tx * 16
        y0 = ty * 16
        tw = min(16, w - x0)
        th = min(16, h - y0)
        if tw <= 0 or th <= 0:
            return
        self._bc1_tiles.pop((tx, ty), None)
        self._half_tiles[(tx, ty)] = (x0, y0, tw, th, raw128)
        canvas = self._rgb565_canvas
        stride = w * 2
        tw_b = tw * 2
        for by in range(th):
            sy = (by >> 1) * 16
            row_b = bytearray(tw_b)
            for bx in range(tw):
                s = sy + ((bx >> 1) * 2)
                row_b[bx * 2] = raw128[s]
                row_b[bx * 2 + 1] = raw128[s + 1]
            row_dst = (y0 + by) * stride + x0 * 2
            canvas[row_dst:row_dst + tw_b] = row_b

    def apply_packet(self, codec, flags, width, height, payload):
        """Apply one C360V1 TCP packet. Returns (snapshot_or_None, is_idle_hb)."""
        if width <= 0 or height <= 0 or width > 1920 or height > 1080:
            return None, False

        if codec == CODEC_JPEG:
            return ("passthrough", width, height, payload, "image/jpeg"), False

        if codec == CODEC_BMP:
            return ("passthrough", width, height, payload, "image/bmp"), False

        if codec == CODEC_RGB565:
            expected = width * height * 2
            if len(payload) < expected:
                return None, False
            return ("rgb565", width, height, bytes(payload[:expected]), None), False

        if codec == CODEC_TILE_565:
            # 1-byte no-change heartbeat keeps stream live at ~0 KB/s when idle
            if len(payload) == 1 and payload[0] == 0xFF:
                return None, self._has_canvas

            is_kf = bool(flags & VIDEO_FLAG_KEYFRAME)
            more_tiles = bool(flags & VIDEO_FLAG_MORE_TILES)
            self._ensure_canvas(width, height, reset=is_kf)

            pos = 0
            plen = len(payload)
            while pos + 3 <= plen:
                tx = payload[pos]
                ty = payload[pos + 1]
                mode = payload[pos + 2]
                pos += 3

                if mode == TILE_SOLID:
                    if pos + 2 > plen:
                        break
                    px_bytes = payload[pos:pos + 2]
                    pos += 2
                    self._blit_solid_565(tx, ty, px_bytes)

                elif mode == TILE_RAW565:
                    if pos + 512 > plen:
                        break
                    raw = payload[pos:pos + 512]
                    pos += 512
                    self._blit_tile_565(tx, ty, raw)

                elif mode == TILE_RLE565:
                    if pos + 2 > plen:
                        break
                    rle_len = payload[pos] | (payload[pos + 1] << 8)
                    pos += 2
                    if pos + rle_len > plen:
                        break
                    raw = _decode_rle565_tile(payload, pos, rle_len)
                    pos += rle_len
                    if raw:
                        self._blit_tile_565(tx, ty, raw)

                elif mode == TILE_HALF565:
                    if pos + 128 > plen:
                        break
                    raw = payload[pos:pos + 128]
                    pos += 128
                    self._blit_half_565(tx, ty, raw)

                elif mode == TILE_BC1:
                    if pos + 128 > plen:
                        break
                    raw = payload[pos:pos + 128]
                    pos += 128
                    x0 = tx * 16
                    y0 = ty * 16
                    tw = min(16, width - x0)
                    th = min(16, height - y0)
                    if tw > 0 and th > 0:
                        if _HAS_PIL:
                            self._half_tiles.pop((tx, ty), None)
                            self._bc1_tiles[(tx, ty)] = (x0, y0, tw, th, raw)
                        else:
                            self._blit_tile_565(tx, ty, _decode_bc1_tile_rgb565(raw))
                else:
                    break

            self._has_canvas = True
            if more_tiles:
                return None, False

            extra = None
            if self._bc1_tiles or self._half_tiles:
                extra = {
                    "bc1": list(self._bc1_tiles.values()) if self._bc1_tiles else None,
                    "half": list(self._half_tiles.values()) if self._half_tiles else None,
                }
            return ("rgb565", width, height, bytes(self._rgb565_canvas), extra), False

        return None, False

    def decode(self, codec, flags, width, height, payload, pc_upscale_720p=False):
        snap, _ = self.apply_packet(codec, flags, width, height, payload)
        if snap is None:
            return b"", "image/jpeg"
        encoded, mime, _ow, _oh = encode_video_snapshot(snap, pc_upscale_720p=pc_upscale_720p)
        return encoded, mime


def _build_standby_bmp(width=640, height=360):
    """Build a lightweight 24-bit dark branded standby BMP so OBS / Desktop Preview opens immediately."""
    row_stride = ((width * 3) + 3) & ~3
    img_size = row_stride * height
    bg_row = (bytes((0x17, 0x11, 0x0D)) * width).ljust(row_stride, b"\x00")
    accent_row = (bytes((0x10, 0x7C, 0x10)) * width).ljust(row_stride, b"\x00")
    border_row = (bytes((0x30, 0x26, 0x1E)) * width).ljust(row_stride, b"\x00")
    rows = []
    for y in range(height):
        if y >= height - 6:
            rows.append(accent_row)
        elif y == 0 or y == height - 7:
            rows.append(border_row)
        else:
            rows.append(bg_row)
    pixel_data = b"".join(rows)
    file_size = 54 + img_size
    file_hdr = struct.pack("<2sIHHI", b"BM", file_size, 0, 0, 54)
    dib_hdr = struct.pack("<IiiHHIIiiII", 40, width, height, 1, 24, 0, img_size, 2835, 2835, 0, 0)
    return file_hdr + dib_hdr + pixel_data


_STANDBY_BMP_BYTES = None
_STANDBY_JPEG_BYTES = None
_STANDBY_LOCK = threading.Lock()
_LOADING_FRAME_CACHE = {}
_LOADING_CACHE_LOCK = threading.Lock()
_PIL_FONT_CACHE = {}


def _load_ui_font(size):
    """Load a crisp cross-platform sans-serif font for the OBS Game Loading screen."""
    cached = _PIL_FONT_CACHE.get(size)
    if cached is not None:
        return cached
    candidates = [
        "C:/Windows/Fonts/segoeuib.ttf",
        "C:/Windows/Fonts/segoeui.ttf",
        "C:/Windows/Fonts/arialbd.ttf",
        "C:/Windows/Fonts/arial.ttf",
        "/System/Library/Fonts/SFNS.ttf",
        "/System/Library/Fonts/Helvetica.ttc",
        "/Library/Fonts/Arial Bold.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Bold.ttf",
    ]
    font = None
    for path in candidates:
        try:
            font = _PILImageFont.truetype(path, size)
            break
        except Exception:
            continue
    if font is None:
        try:
            font = _PILImageFont.load_default(size=size)
        except Exception:
            font = _PILImageFont.load_default()
    _PIL_FONT_CACHE[size] = font
    return font


def _build_loading_bmp_fallback(phase=0, width=640, height=360):
    """Pure-Python dark branded loading screen with animated Xbox-green progress bar (zero deps)."""
    row_stride = ((width * 3) + 3) & ~3
    bg = bytes((0x17, 0x11, 0x0D))
    card = bytes((0x24, 0x1B, 0x14))
    track = bytes((0x34, 0x2A, 0x22))
    green = bytes((0x50, 0xB9, 0x3F))
    xbox_green = bytes((0x10, 0x7C, 0x10))

    card_x0, card_x1 = width // 6, (width * 5) // 6
    card_y0, card_y1 = height // 4, (height * 3) // 4
    bar_x0, bar_x1 = width // 4, (width * 3) // 4
    bar_w = bar_x1 - bar_x0
    seg_w = max(40, bar_w // 4)
    pos = int(((phase % 12) / 11.0) * max(1, bar_w - seg_w))
    seg_x0 = bar_x0 + pos
    seg_x1 = min(bar_x1, seg_x0 + seg_w)
    bar_y0, bar_y1 = height // 2 + 12, height // 2 + 24

    bg_row = (bg * width).ljust(row_stride, b"\x00")
    accent_row = (xbox_green * width).ljust(row_stride, b"\x00")
    card_row = (bg * card_x0 + card * (card_x1 - card_x0) + bg * (width - card_x1)).ljust(row_stride, b"\x00")
    bar_row = (
        bg * card_x0
        + card * (bar_x0 - card_x0)
        + track * (seg_x0 - bar_x0)
        + green * (seg_x1 - seg_x0)
        + track * (bar_x1 - seg_x1)
        + card * (card_x1 - bar_x1)
        + bg * (width - card_x1)
    ).ljust(row_stride, b"\x00")

    rows = []
    # BMP is bottom-to-top
    for y in range(height - 1, -1, -1):
        if y < 5 or y >= height - 5:
            rows.append(accent_row)
        elif bar_y0 <= y < bar_y1:
            rows.append(bar_row)
        elif card_y0 <= y < card_y1:
            rows.append(card_row)
        else:
            rows.append(bg_row)
    pixel_data = b"".join(rows)
    img_size = len(pixel_data)
    file_size = 54 + img_size
    file_hdr = struct.pack("<2sIHHI", b"BM", file_size, 0, 0, 54)
    dib_hdr = struct.pack("<IiiHHIIiiII", 40, width, height, 1, 24, 0, img_size, 2835, 2835, 0, 0)
    return file_hdr + dib_hdr + pixel_data


def get_loading_frame_bytes(title="", phase=0, width=1280, height=720):
    """Render (and cache) a crisp 360Central-branded animated Game Loading screen for OBS & Desktop."""
    clean_title = str(title or "").strip()[:72]
    step = int(phase) % 12
    w = 1280 if int(width or 0) >= 800 else 640
    h = 720 if w == 1280 else 360
    cache_key = (clean_title, step, w, h, _HAS_PIL)

    with _LOADING_CACHE_LOCK:
        cached = _LOADING_FRAME_CACHE.get(cache_key)
        if cached is not None:
            return cached

    if not _HAS_PIL:
        data = _build_loading_bmp_fallback(step, w, h)
        result = (data, "image/bmp")
    else:
        scale = w / 1280.0
        img = _PILImage.new("RGB", (w, h), (11, 15, 22))
        draw = _PILImageDraw.Draw(img)

        # Subtle vertical slate gradient + Xbox-green accent strips top & bottom
        for y in range(0, h, 4):
            t = y / float(max(1, h - 1))
            r = int(11 + 8 * t)
            g = int(15 + 11 * t)
            b = int(22 + 14 * t)
            draw.rectangle((0, y, w, min(h, y + 4)), fill=(r, g, b))

        bar_h = max(4, int(6 * scale))
        draw.rectangle((0, 0, w, bar_h), fill=(16, 124, 16))
        draw.rectangle((0, h - bar_h, w, h), fill=(16, 124, 16))

        # Centered elevated card
        cx0, cy0 = int(w * 0.14), int(h * 0.21)
        cx1, cy1 = int(w * 0.86), int(h * 0.79)
        rad = max(10, int(22 * scale))
        try:
            draw.rounded_rectangle((cx0, cy0, cx1, cy1), radius=rad, fill=(20, 27, 38), outline=(45, 62, 82), width=max(1, int(2 * scale)))
        except Exception:
            draw.rectangle((cx0, cy0, cx1, cy1), fill=(20, 27, 38), outline=(45, 62, 82))

        # Brand pill
        pill_w = int(310 * scale)
        pill_h = int(38 * scale)
        px0 = (w - pill_w) // 2
        py0 = cy0 + int(42 * scale)
        try:
            draw.rounded_rectangle((px0, py0, px0 + pill_w, py0 + pill_h), radius=pill_h // 2, fill=(16, 124, 16))
        except Exception:
            draw.rectangle((px0, py0, px0 + pill_w, py0 + pill_h), fill=(16, 124, 16))

        f_pill = _load_ui_font(max(11, int(19 * scale)))
        f_head = _load_ui_font(max(18, int(44 * scale)))
        f_title = _load_ui_font(max(14, int(30 * scale)))
        f_sub = _load_ui_font(max(11, int(19 * scale)))

        def _draw_centered(y_pos, text, font, fill):
            try:
                bbox = draw.textbbox((0, 0), text, font=font)
                tw = bbox[2] - bbox[0]
            except Exception:
                tw = len(text) * 8
            draw.text(((w - tw) // 2, y_pos), text, font=font, fill=fill)

        _draw_centered(py0 + int(7 * scale), "360CENTRAL  •  LIVE STREAM", f_pill, (240, 255, 244))

        dots = "." * ((step % 3) + 1)
        _draw_centered(cy0 + int(112 * scale), f"LOADING GAME{dots}", f_head, (240, 246, 252))

        subtitle_main = clean_title if clean_title else "Switching Title on Xbox 360"
        _draw_centered(cy0 + int(180 * scale), subtitle_main, f_title, (86, 211, 100))

        # Animated indeterminate progress track
        tx0, tx1 = int(w * 0.25), int(w * 0.75)
        ty0 = cy0 + int(252 * scale)
        ty1 = ty0 + max(8, int(14 * scale))
        tr_rad = max(4, (ty1 - ty0) // 2)
        try:
            draw.rounded_rectangle((tx0, ty0, tx1, ty1), radius=tr_rad, fill=(36, 48, 64))
        except Exception:
            draw.rectangle((tx0, ty0, tx1, ty1), fill=(36, 48, 64))

        track_w = tx1 - tx0
        seg_w = int(track_w * 0.28)
        # Smooth ping-pong / forward sweep across track
        frac = step / 11.0
        sx0 = tx0 + int(frac * (track_w - seg_w))
        sx1 = min(tx1, sx0 + seg_w)
        try:
            draw.rounded_rectangle((sx0, ty0, sx1, ty1), radius=tr_rad, fill=(63, 185, 80))
        except Exception:
            draw.rectangle((sx0, ty0, sx1, ty1), fill=(63, 185, 80))

        _draw_centered(
            cy0 + int(298 * scale),
            "Video connection stays live — gameplay will appear automatically",
            f_sub,
            (158, 174, 194),
        )

        buf = io.BytesIO()
        img.save(buf, format="JPEG", quality=88, subsampling=0)
        result = (buf.getvalue(), "image/jpeg")

    with _LOADING_CACHE_LOCK:
        if len(_LOADING_FRAME_CACHE) > 96:
            _LOADING_FRAME_CACHE.clear()
        _LOADING_FRAME_CACHE[cache_key] = result
    return result


def get_standby_bmp_bytes():
    global _STANDBY_BMP_BYTES
    if _STANDBY_BMP_BYTES is None:
        _STANDBY_BMP_BYTES = _build_standby_bmp(640, 360)
    return _STANDBY_BMP_BYTES


def get_standby_frame_bytes(width=1280, height=720):
    """Return a cached 360Central standby JPEG matching OBS & Desktop live stream codec/aspect."""
    global _STANDBY_JPEG_BYTES
    if not _HAS_PIL:
        return get_standby_bmp_bytes(), "image/bmp"

    with _STANDBY_LOCK:
        if _STANDBY_JPEG_BYTES is not None:
            return _STANDBY_JPEG_BYTES, "image/jpeg"

    w = 1280 if int(width or 0) >= 800 else 640
    h = 720 if w == 1280 else 360
    scale = w / 1280.0
    img = _PILImage.new("RGB", (w, h), (11, 15, 22))
    draw = _PILImageDraw.Draw(img)
    for y in range(0, h, 4):
        t = y / float(max(1, h - 1))
        draw.rectangle((0, y, w, min(h, y + 4)), fill=(int(11 + 8 * t), int(15 + 11 * t), int(22 + 14 * t)))

    bar_h = max(4, int(6 * scale))
    draw.rectangle((0, 0, w, bar_h), fill=(16, 124, 16))
    draw.rectangle((0, h - bar_h, w, h), fill=(16, 124, 16))

    cx0, cy0 = int(w * 0.16), int(h * 0.24)
    cx1, cy1 = int(w * 0.84), int(h * 0.76)
    rad = max(10, int(22 * scale))
    try:
        draw.rounded_rectangle((cx0, cy0, cx1, cy1), radius=rad, fill=(20, 27, 38), outline=(45, 62, 82), width=max(1, int(2 * scale)))
    except Exception:
        draw.rectangle((cx0, cy0, cx1, cy1), fill=(20, 27, 38), outline=(45, 62, 82))

    pill_w = int(310 * scale)
    pill_h = int(38 * scale)
    px0 = (w - pill_w) // 2
    py0 = cy0 + int(44 * scale)
    try:
        draw.rounded_rectangle((px0, py0, px0 + pill_w, py0 + pill_h), radius=pill_h // 2, fill=(16, 124, 16))
    except Exception:
        draw.rectangle((px0, py0, px0 + pill_w, py0 + pill_h), fill=(16, 124, 16))

    f_pill = _load_ui_font(max(11, int(19 * scale)))
    f_head = _load_ui_font(max(18, int(42 * scale)))
    f_sub = _load_ui_font(max(11, int(19 * scale)))

    def _draw_centered(y_pos, text, font, fill):
        try:
            bbox = draw.textbbox((0, 0), text, font=font)
            tw = bbox[2] - bbox[0]
        except Exception:
            tw = len(text) * 8
        draw.text(((w - tw) // 2, y_pos), text, font=font, fill=fill)

    _draw_centered(py0 + int(7 * scale), "360CENTRAL  •  LIVE STREAM", f_pill, (240, 255, 244))
    _draw_centered(cy0 + int(124 * scale), "Waiting for Xbox 360 Video...", f_head, (240, 246, 252))
    _draw_centered(
        cy0 + int(202 * scale),
        "On your console press [Start] -> Audio & Video Streaming -> Send Game Video: ON",
        f_sub,
        (158, 174, 194),
    )

    buf = io.BytesIO()
    img.save(buf, format="JPEG", quality=88, subsampling=1, optimize=False)
    jpg = buf.getvalue()
    with _STANDBY_LOCK:
        _STANDBY_JPEG_BYTES = jpg
    return jpg, "image/jpeg"


def build_streaming_wav_header(sample_rate=48000, channels=2, bits_per_sample=16):
    """Build a streaming RIFF/WAVE header (44-byte PCM for 1/2ch, 68-byte WAVE_FORMAT_EXTENSIBLE for 5.1 6ch)."""
    sr = int(sample_rate)
    ch = int(channels)
    bps = int(bits_per_sample)
    byte_rate = sr * ch * (bps // 8)
    block_align = ch * (bps // 8)
    if ch == 6:
        # WAVE_FORMAT_EXTENSIBLE with 5.1 speaker mask (FL|FR|FC|LFE|BL|BR = 0x3F) for OBS/VLC/FFmpeg
        ks_pcm_guid = b"\x01\x00\x00\x00\x00\x00\x10\x00\x80\x00\x00\xaa\x00\x38\x9b\x71"
        return struct.pack(
            "<4sI4s4sIHHIIHHHHI16s4sI",
            b"RIFF",
            0xFFFFFFFF,
            b"WAVE",
            b"fmt ",
            40,
            0xFFFE,
            ch,
            sr,
            byte_rate,
            block_align,
            bps,
            22,
            bps,
            0x0000003F,
            ks_pcm_guid,
            b"data",
            0xFFFFFFFF,
        )
    return struct.pack(
        "<4sI4s4sIHHIIHH4sI",
        b"RIFF",
        0xFFFFFFFF,
        b"WAVE",
        b"fmt ",
        16,
        1,
        ch,
        sr,
        byte_rate,
        block_align,
        bps,
        b"data",
        0xFFFFFFFF,
    )


def _soft_clip_s16(v):
    """Transparent soft-knee limiter matching Xbox 360 plugin: linear <= 28672, smooth knee to 32767."""
    if -28672 <= v <= 28672:
        return v
    neg = v < 0
    mag = -v if neg else v
    ex = mag - 28672
    if ex > 131072:
        ex = 131072
    out = 28672 + (ex * 4095) // (ex + 4095)
    if out > 32767:
        out = 32767
    return -out if neg else out


def _apply_pcm_ramp(pcm_bytes, channels, fade_out=True):
    """Apply a click-free linear fade-in or fade-out across an interleaved s16le PCM chunk."""
    ch = max(1, int(channels or 2))
    usable = len(pcm_bytes) - (len(pcm_bytes) % (ch * 2))
    if usable <= 0:
        return pcm_bytes
    samples = array.array("h")
    samples.frombytes(pcm_bytes[:usable])
    if sys.byteorder != "little":
        samples.byteswap()
    n_frames = len(samples) // ch
    if n_frames <= 1:
        return b"\x00" * usable if fade_out else pcm_bytes
    denom = float(n_frames - 1)
    for i in range(n_frames):
        gain = ((n_frames - 1 - i) / denom) if fade_out else (i / denom)
        base = i * ch
        for c in range(ch):
            samples[base + c] = int(samples[base + c] * gain)
    if sys.byteorder != "little":
        samples.byteswap()
    return samples.tobytes()


def convert_pcm_channels(pcm_bytes, src_ch, dst_ch):
    """Convert interleaved 16-bit s16le PCM between 1/2/6 channels cleanly with soft-knee limiting."""
    src_ch = int(src_ch or 2)
    dst_ch = int(dst_ch or 2)
    if src_ch == dst_ch or not pcm_bytes:
        return pcm_bytes
    samples = array.array("h")
    usable = len(pcm_bytes) - (len(pcm_bytes) % (src_ch * 2))
    if usable <= 0:
        return b""
    samples.frombytes(pcm_bytes[:usable])
    if sys.byteorder != "little":
        samples.byteswap()
    n_frames = len(samples) // src_ch
    out = array.array("h", [0]) * (n_frames * dst_ch)

    if src_ch == 6 and dst_ch == 2:
        # ITU-R BS.775 stereo downmix with gentle LFE warmth & soft-knee limiting (zero hard clipping!)
        fl_a = samples[0::6]
        fr_a = samples[1::6]
        fc_a = samples[2::6]
        lfe_a = samples[3::6]
        bl_a = samples[4::6]
        br_a = samples[5::6]
        clip = _soft_clip_s16
        out_l = [0] * n_frames
        out_r = [0] * n_frames
        for i in range(n_frames):
            fc_m = (fc_a[i] * 181) >> 8
            lfe_m = (lfe_a[i] * 96) >> 8
            out_l[i] = clip(fl_a[i] + fc_m + lfe_m + ((bl_a[i] * 181) >> 8))
            out_r[i] = clip(fr_a[i] + fc_m + lfe_m + ((br_a[i] * 181) >> 8))
        out[0::2] = array.array("h", out_l)
        out[1::2] = array.array("h", out_r)
    elif src_ch == 2 and dst_ch == 6:
        out[0::6] = samples[0::2]
        out[1::6] = samples[1::2]
    elif src_ch == 1 and dst_ch == 2:
        out[0::2] = samples
        out[1::2] = samples
    elif src_ch == 1 and dst_ch == 6:
        out[0::6] = samples
        out[1::6] = samples
        out[2::6] = samples
    else:
        out[0::dst_ch] = samples[0::src_ch]

    if sys.byteorder != "little":
        out.byteswap()
    return out.tobytes()


def _compute_pcm_rms_level(pcm_bytes):
    """Return normalized stereo RMS audio level in [0.0, 1.0] for live UI VU meter."""
    n_samples = len(pcm_bytes) // 2
    if n_samples <= 0:
        return 0.0
    step = max(1, n_samples // 128)
    acc = 0.0
    count = 0
    for i in range(0, n_samples, step):
        s = struct.unpack_from("<h", pcm_bytes, i * 2)[0]
        acc += float(s * s)
        count += 1
    if count <= 0:
        return 0.0
    rms = math.sqrt(acc / count) / 32768.0
    return min(1.0, rms * 2.2)


def _recv_exact(sock, n_bytes, stop_event):
    buf = bytearray()
    while len(buf) < n_bytes and not stop_event.is_set():
        try:
            chunk = sock.recv(n_bytes - len(buf))
        except socket.timeout:
            continue
        except OSError:
            return b""
        if not chunk:
            return b""
        buf.extend(chunk)
    return bytes(buf) if len(buf) == n_bytes else b""


class StreamReceiverManager:
    """Manages UDP audio (48 kHz Stereo/5.1 s16le) and PC-offloaded TCP video (Tiles/JPEG/RGB565/BMP)."""

    def __init__(self, audio_port=DEFAULT_AUDIO_UDP_PORT, video_port=DEFAULT_VIDEO_TCP_PORT):
        self._lock = threading.RLock()
        self._audio_port = int(audio_port)
        self._video_port = int(video_port)
        self._running = False
        self._stop = threading.Event()

        self._audio_sock = None
        self._audio_thread = None
        self._audio_bound_port = 0
        self._audio_error = ""

        self._video_sock = None
        self._video_thread = None
        self._video_encoder_thread = None
        self._video_bound_port = 0
        self._video_error = ""
        self._video_clients = set()

        # Live telemetry
        self._audio_packets = 0
        self._audio_dropped = 0
        self._audio_reordered = 0
        self._audio_plc_concealed = 0
        self._audio_beep_suppressed = 0
        self._audio_bytes = 0
        self._audio_last_seq = None
        self._audio_last_rx = 0.0
        self._audio_source_ip = ""
        self._audio_sample_rate = 48000
        self._audio_channels = 2
        self._audio_level = 0.0
        self._audio_rate_window = collections.deque(maxlen=64)

        self._pc_upscale_720p = True
        self._video_frames = 0
        self._video_bytes = 0
        self._video_last_rx = 0.0
        self._video_source_ip = ""
        self._video_width = 0
        self._video_height = 0
        self._video_output_width = 0
        self._video_output_height = 0
        self._video_codec = CODEC_TILE_565
        self._video_fps_window = collections.deque(maxlen=32)
        self._video_loading = False
        self._video_loading_title = ""
        self._video_loading_since = 0.0
        self._video_loading_hold_until = 0.0

        # Connected HTTP audio stream subscribers (bounded per-client queues for low latency)
        self._audio_subscribers = set()

        # Decoupled PC encoder mailbox + condition variable for MJPEG subscribers
        self._encode_cond = threading.Condition(self._lock)
        self._pending_encode_snap = None
        self._video_cond = threading.Condition(self._lock)
        self._latest_frame_bytes = b""
        self._latest_frame_mime = "image/jpeg"
        self._latest_frame_seq = 0
        self._latest_frame_rx = 0.0

    def is_running(self):
        with self._lock:
            return self._running

    def get_settings(self):
        with self._lock:
            return {
                "pc_upscale_720p": bool(self._pc_upscale_720p),
            }

    def set_settings(self, pc_upscale_720p=None):
        with self._lock:
            if pc_upscale_720p is not None:
                self._pc_upscale_720p = bool(pc_upscale_720p)
            return self.get_settings()

    def start(self, bind_host="0.0.0.0", audio_port=None, video_port=None):
        with self._lock:
            if self._running:
                return self.get_status()
            if audio_port is not None:
                self._audio_port = int(audio_port)
            if video_port is not None:
                self._video_port = int(video_port)
            self._stop = threading.Event()
            stop_ev = self._stop
            self._audio_error = ""
            self._video_error = ""

            # Bind UDP audio listener
            asock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            try:
                asock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                try:
                    asock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1048576)
                except OSError:
                    pass
                asock.bind((bind_host, self._audio_port))
                asock.settimeout(0.20)
                self._audio_sock = asock
                self._audio_bound_port = asock.getsockname()[1]
            except OSError as exc:
                self._audio_error = str(exc)
                try:
                    asock.close()
                except OSError:
                    pass
                self._audio_sock = None
                self._audio_bound_port = 0

            # Bind TCP video listener
            vsock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
            try:
                vsock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                vsock.bind((bind_host, self._video_port))
                vsock.listen(4)
                vsock.settimeout(0.25)
                self._video_sock = vsock
                self._video_bound_port = vsock.getsockname()[1]
            except OSError as exc:
                self._video_error = str(exc)
                try:
                    vsock.close()
                except OSError:
                    pass
                self._video_sock = None
                self._video_bound_port = 0

            if self._audio_sock is None and self._video_sock is None:
                return self.get_status()

            self._running = True
            if self._audio_sock is not None:
                self._audio_thread = threading.Thread(
                    target=self._audio_loop, args=(stop_ev,), name="Xbox360AudioRx", daemon=True
                )
                self._audio_thread.start()
            if self._video_sock is not None:
                self._video_encoder_thread = threading.Thread(
                    target=self._video_encoder_loop, args=(stop_ev,), name="Xbox360VideoEncoder", daemon=True
                )
                self._video_encoder_thread.start()
                self._video_thread = threading.Thread(
                    target=self._video_accept_loop, args=(stop_ev,), name="Xbox360VideoRx", daemon=True
                )
                self._video_thread.start()
            return self.get_status()

    def stop(self):
        with self._lock:
            self._stop.set()
            self._running = False
            asock = self._audio_sock
            vsock = self._video_sock
            clients = list(self._video_clients)
            self._video_clients.clear()
            self._audio_sock = None
            self._video_sock = None
            self._audio_bound_port = 0
            self._video_bound_port = 0
            ath = self._audio_thread
            vth = self._video_thread
            eth = self._video_encoder_thread
            self._audio_thread = None
            self._video_thread = None
            self._video_encoder_thread = None
            self._pending_encode_snap = None
            self._audio_level = 0.0
            for q in list(self._audio_subscribers):
                try:
                    q.put_nowait(None)
                except queue.Full:
                    pass
            self._encode_cond.notify_all()
            self._video_cond.notify_all()

        for s in [asock, vsock] + clients:
            if s is not None:
                try:
                    s.close()
                except OSError:
                    pass
        for t in (ath, vth, eth):
            if t is not None and t.is_alive():
                t.join(timeout=2.0)
        return self.get_status()

    def set_video_loading(self, title="", hold_seconds=0.0):
        """Activate the seamless OBS/Desktop Game Loading screen without closing the MJPEG stream."""
        now = time.time()
        clean = str(title or "").strip()[:96]
        with self._lock:
            self._video_loading = True
            if clean:
                self._video_loading_title = clean
            self._video_loading_since = now
            if hold_seconds > 0.0:
                self._video_loading_hold_until = max(self._video_loading_hold_until, now + hold_seconds)
            self._video_cond.notify_all()

    def _audio_loop(self, stop_ev=None):
        ev = stop_ev or self._stop
        # Independent PC-side frozen-loop / emulator exit beep detector + 10ms UDP jitter reorderer + PLC:
        recent_crcs = collections.deque(maxlen=4)
        stuck_run = 0
        stuck_muted = False
        need_fade_in = False
        expected_seq = None
        last_src_ip = ""
        last_was_tone = None
        reorder_buf = {}  # seq -> (rx_mono, src_ip, sr_hz, channels, is_test_tone, pcm)
        last_good_pcm = b""
        last_good_ch = 2
        last_good_sr = 48000
        vu_tick = 0
        cur_level = 0.0

        def _emit_ordered_packet(src_ip, seq_num, sr_hz, channels, is_test_tone, pcm_raw, rx_wall):
            nonlocal stuck_run, stuck_muted, need_fade_in, last_good_pcm, last_good_ch, last_good_sr
            nonlocal vu_tick, cur_level
            pcm = pcm_raw
            vu_tick += 1
            if (vu_tick % 3) == 1 or len(pcm) >= 2048 or cur_level == 0.0:
                cur_level = _compute_pcm_rms_level(pcm)
            level = cur_level

            # PC-side frozen/looping emulator exit beep suppression (defense-in-depth alongside plugin)
            suppressed_now = False
            if not is_test_tone:
                if level < 0.0012:
                    stuck_run = 0
                    stuck_muted = False
                    recent_crcs.clear()
                else:
                    crc = zlib.crc32(pcm) & 0xFFFFFFFF
                    is_repeat = False
                    if len(recent_crcs) >= 1 and crc == recent_crcs[-1]:
                        is_repeat = True
                    elif channels == 6 and len(recent_crcs) >= 3 and crc == recent_crcs[-3]:
                        is_repeat = True
                    recent_crcs.append(crc)

                    thresh = 42 if channels == 6 else 14  # ~75ms of bit-identical looping audio
                    if is_repeat:
                        stuck_run += 1
                        if stuck_run == thresh:
                            pcm = _apply_pcm_ramp(pcm, channels, fade_out=True)
                            stuck_muted = True
                            suppressed_now = True
                        elif stuck_muted:
                            pcm = b"\x00" * len(pcm)
                            level = 0.0
                    else:
                        stuck_run = 0
                        if stuck_muted or need_fade_in:
                            pcm = _apply_pcm_ramp(pcm, channels, fade_out=False)
                            stuck_muted = False
                            need_fade_in = False

            if level > 0.0:
                last_good_pcm = pcm
                last_good_ch = channels
                last_good_sr = sr_hz

            pkt_item = (sr_hz, int(channels), pcm)
            with self._lock:
                self._audio_packets += 1
                self._audio_bytes += len(pcm)
                self._audio_last_rx = rx_wall
                self._audio_source_ip = src_ip
                self._audio_sample_rate = sr_hz
                self._audio_channels = int(channels)
                self._audio_level = level
                self._audio_last_seq = seq_num
                if suppressed_now:
                    self._audio_beep_suppressed += 1
                self._audio_rate_window.append((rx_wall, len(pcm)))
                subs = list(self._audio_subscribers)

            for q in subs:
                try:
                    q.put_nowait(pkt_item)
                except queue.Full:
                    try:
                        q.get_nowait()
                    except queue.Empty:
                        pass
                    try:
                        q.put_nowait(pkt_item)
                    except queue.Full:
                        pass

        def _flush_reorder_ready(force_expired=False):
            nonlocal expected_seq, need_fade_in
            mono_now = time.monotonic()
            wall_now = time.time()
            while expected_seq is not None and reorder_buf:
                if expected_seq in reorder_buf:
                    _t, ip_s, sr_s, ch_s, tone_s, p_s = reorder_buf.pop(expected_seq)
                    _emit_ordered_packet(ip_s, expected_seq, sr_s, ch_s, tone_s, p_s, wall_now)
                    expected_seq = (expected_seq + 1) & 0xFFFFFFFF
                    continue
                oldest_seq = min(
                    reorder_buf.keys(),
                    key=lambda s: (s - expected_seq) & 0xFFFFFFFF,
                )
                oldest_ts = reorder_buf[oldest_seq][0]
                if not force_expired and (mono_now - oldest_ts) < 0.010 and len(reorder_buf) < 16:
                    break
                gap = (oldest_seq - expected_seq) & 0xFFFFFFFF
                # Brief Packet Loss Concealment for tiny 1-2 packet Wi-Fi drops
                if 1 <= gap <= 2 and last_good_pcm and last_good_ch > 0:
                    plc_pcm = _apply_pcm_ramp(last_good_pcm, last_good_ch, fade_out=True)
                    _emit_ordered_packet(
                        reorder_buf[oldest_seq][1], expected_seq, last_good_sr, last_good_ch, False, plc_pcm, wall_now
                    )
                    with self._lock:
                        self._audio_plc_concealed += 1
                    need_fade_in = True
                with self._lock:
                    if gap <= 500:
                        self._audio_dropped += gap
                expected_seq = oldest_seq

        while not ev.is_set():
            sock = self._audio_sock
            if sock is None:
                break
            try:
                sock.settimeout(0.004 if reorder_buf else 0.15)
            except OSError:
                pass
            try:
                data, addr = sock.recvfrom(8192)
            except socket.timeout:
                if reorder_buf:
                    _flush_reorder_ready(force_expired=False)
                with self._lock:
                    if time.time() - self._audio_last_rx > 0.5:
                        self._audio_level = 0.0
                        recent_crcs.clear()
                        stuck_run = 0
                        stuck_muted = False
                        need_fade_in = True
                        expected_seq = None
                        reorder_buf.clear()
                continue
            except OSError:
                break

            if len(data) >= 10 and data[:6] == LOADING_MAGIC:
                _lflags, tlen = struct.unpack_from("<HH", data, 6)
                title_str = ""
                if tlen > 0 and 10 + tlen <= len(data):
                    title_str = data[10:10 + tlen].decode("utf-8", errors="ignore").strip()
                # Hold loading screen for 1.2s so final tearing-down dashboard frames don't flash back
                self.set_video_loading(title=title_str, hold_seconds=1.2)
                continue

            if len(data) <= 16 or data[:6] != AUDIO_MAGIC:
                continue

            flags, seq, sr_div10, channels, bits = struct.unpack_from("<HIHBB", data, 6)
            if bits != 16 or channels not in (1, 2, 6):
                continue
            pcm = data[16:]
            if len(pcm) < 4:
                continue
            frame_align = channels * 2
            rem = len(pcm) % frame_align
            if rem:
                pcm = pcm[:-rem]
            if not pcm:
                continue

            now = time.time()
            sr_hz = max(8000, int(sr_div10) * 10)
            is_test_tone = bool(flags & 0x0001)

            with self._lock:
                new_session = (
                    (self._audio_last_rx > 0.0 and (now - self._audio_last_rx) > 1.5)
                    or (last_src_ip and addr[0] != last_src_ip)
                    or (last_was_tone is not None and is_test_tone != last_was_tone)
                )
                if new_session:
                    self._audio_rate_window.clear()
                    self._audio_last_seq = None
                    recent_crcs.clear()
                    stuck_run = 0
                    stuck_muted = False
                    need_fade_in = True
                    expected_seq = None
                    reorder_buf.clear()

            last_src_ip = addr[0]
            last_was_tone = is_test_tone

            if expected_seq is None:
                _emit_ordered_packet(addr[0], seq, sr_hz, int(channels), is_test_tone, pcm, now)
                expected_seq = (seq + 1) & 0xFFFFFFFF
                continue

            diff = (seq - expected_seq) & 0xFFFFFFFF
            if diff == 0:
                _emit_ordered_packet(addr[0], seq, sr_hz, int(channels), is_test_tone, pcm, now)
                expected_seq = (expected_seq + 1) & 0xFFFFFFFF
                if reorder_buf:
                    _flush_reorder_ready(force_expired=False)
            elif 0 < diff <= 16:
                if seq not in reorder_buf:
                    reorder_buf[seq] = (time.monotonic(), addr[0], sr_hz, int(channels), is_test_tone, pcm)
                    with self._lock:
                        self._audio_reordered += 1
                _flush_reorder_ready(force_expired=False)
            elif diff > 16 and diff < 0x80000000:
                # Large forward jump (sender restarted or long dropout): flush buffered + resync cleanly
                _flush_reorder_ready(force_expired=True)
                gap = (seq - expected_seq) & 0xFFFFFFFF
                with self._lock:
                    if gap <= 500:
                        self._audio_dropped += gap
                need_fade_in = True
                _emit_ordered_packet(addr[0], seq, sr_hz, int(channels), is_test_tone, pcm, now)
                expected_seq = (seq + 1) & 0xFFFFFFFF
            else:
                # Stale late packet already past expected_seq; ignore silently
                continue

    def _video_encoder_loop(self, stop_ev=None):
        """Dedicated PC/Mac CPU worker that handles RGB565->RGB888 conversion, 720p upscaling,
        unsharp masking, and Pillow JPEG encoding cleanly decoupled from TCP socket I/O."""
        ev = stop_ev or self._stop
        while not ev.is_set():
            job = None
            with self._lock:
                while not ev.is_set() and self._running and self._pending_encode_snap is None:
                    self._encode_cond.wait(timeout=0.25)
                if ev.is_set() or not self._running:
                    break
                if self._pending_encode_snap is not None:
                    job = self._pending_encode_snap
                    self._pending_encode_snap = None
                upscale = self._pc_upscale_720p
            if job is None:
                continue

            snap, src_ip, width, height, codec, total_bytes, rx_wall = job
            frame_bytes, frame_mime, out_w, out_h = encode_video_snapshot(snap, pc_upscale_720p=upscale)
            if not frame_bytes:
                continue

            now = time.time()
            with self._lock:
                if self._video_last_rx > 0.0 and (now - self._video_last_rx) > 2.5:
                    self._video_fps_window.clear()
                self._video_frames += 1
                self._video_bytes += total_bytes
                self._video_last_rx = now
                self._video_source_ip = src_ip
                self._video_width = int(width)
                self._video_height = int(height)
                self._video_output_width = int(out_w)
                self._video_output_height = int(out_h)
                self._video_codec = int(codec)
                self._video_fps_window.append(now)
                self._latest_frame_bytes = frame_bytes
                self._latest_frame_mime = frame_mime
                self._latest_frame_seq += 1
                self._latest_frame_rx = now
                if self._video_loading and now >= self._video_loading_hold_until:
                    self._video_loading = False
                    self._video_loading_title = ""
                    self._video_loading_hold_until = 0.0
                self._video_cond.notify_all()

    def _video_accept_loop(self, stop_ev=None):
        ev = stop_ev or self._stop
        while not ev.is_set():
            sock = self._video_sock
            if sock is None:
                break
            try:
                conn, addr = sock.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            with self._lock:
                self._video_clients.add(conn)
            threading.Thread(
                target=self._video_client_loop,
                args=(conn, addr, ev),
                name=f"Xbox360VideoClient-{addr[0]}",
                daemon=True,
            ).start()

    def _video_client_loop(self, conn, addr, stop_ev=None):
        ev = stop_ev or self._stop
        conn.settimeout(0.5)
        try:
            conn.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            conn.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 524288)
        except OSError:
            pass
        decoder = _VideoCanvasDecoder()
        got_any_frame = False
        pending_chunk_bytes = 0
        try:
            while not ev.is_set():
                hdr = _recv_exact(conn, 16, ev)
                if len(hdr) < 16:
                    break
                if hdr[:6] != VIDEO_MAGIC:
                    break
                codec, flags, width, height, payload_len = struct.unpack_from("<BBHHI", hdr, 6)
                if payload_len == 0 or payload_len > 4 * 1024 * 1024:
                    break
                payload = _recv_exact(conn, payload_len, ev)
                if len(payload) < payload_len:
                    break

                now = time.time()
                # Plugin explicit title-transition / frontbuffer-unmapped loading heartbeat
                if (flags & VIDEO_FLAG_LOADING) or (codec == CODEC_TILE_565 and payload_len == 1 and payload[0] == 0xFE):
                    pending_chunk_bytes = 0
                    with self._lock:
                        self._video_loading = True
                        self._video_loading_since = now
                        self._video_last_rx = now
                        self._video_source_ip = addr[0]
                        if width > 0 and height > 0:
                            self._video_width = int(width)
                            self._video_height = int(height)
                        self._video_cond.notify_all()
                    continue

                pending_chunk_bytes += len(payload)
                snap, is_idle_hb = decoder.apply_packet(codec, flags, width, height, payload)
                if is_idle_hb:
                    pending_chunk_bytes = 0
                    with self._lock:
                        if self._latest_frame_bytes:
                            got_any_frame = True
                            if self._video_last_rx > 0.0 and (now - self._video_last_rx) > 2.5:
                                self._video_fps_window.clear()
                            self._video_frames += 1
                            self._video_bytes += 1
                            self._video_last_rx = now
                            self._video_source_ip = addr[0]
                            self._video_width = int(width)
                            self._video_height = int(height)
                            self._video_codec = int(codec)
                            self._video_fps_window.append(now)
                            self._latest_frame_seq += 1
                            # Clear loading screen on static game title screens once a post-load frame exists & hold expired
                            if (self._video_loading and
                                self._latest_frame_rx >= self._video_loading_since and
                                now >= self._video_loading_hold_until):
                                self._video_loading = False
                                self._video_loading_title = ""
                                self._video_loading_hold_until = 0.0
                            self._video_cond.notify_all()
                    continue

                if snap is None:
                    # Wait for remaining chunks (VIDEO_FLAG_MORE_TILES)
                    continue

                total_b = pending_chunk_bytes
                pending_chunk_bytes = 0
                got_any_frame = True
                with self._lock:
                    self._pending_encode_snap = (snap, addr[0], width, height, codec, total_b, now)
                    self._encode_cond.notify()
        finally:
            with self._lock:
                self._video_clients.discard(conn)
                # If live video connection dropped mid-session (e.g. Xbox title switch resetting XNet),
                # switch smoothly to the Game Loading screen so OBS NEVER drops the video stream!
                if got_any_frame and self._running and not ev.is_set() and not self._video_clients:
                    self._video_loading = True
                    self._video_loading_since = time.time()
                    self._video_cond.notify_all()
            try:
                conn.close()
            except OSError:
                pass

    def iter_audio_pcm_chunks(self, target_channels=2):
        """Generator yielding coalesced ~16ms fixed-channel s16le PCM chunks (normalizes 1/2/6ch cleanly)."""
        dst_ch = int(target_channels) if int(target_channels or 0) in (1, 2, 6) else 2
        q = queue.Queue(maxsize=256)
        with self._lock:
            self._audio_subscribers.add(q)
            stop_ev = self._stop
        silence_keepalive = b"\x00" * (768 * dst_ch * 2)
        target_bytes = 768 * dst_ch * 2  # ~16ms (3 x 256 Xbox ticks) at 48 kHz
        was_active = False
        try:
            yield silence_keepalive
            while not stop_ev.is_set():
                wait_s = 0.08 if was_active else 0.40
                try:
                    item = q.get(timeout=wait_s)
                except queue.Empty:
                    if not self.is_running():
                        break
                    was_active = False
                    yield silence_keepalive
                    continue
                if item is None:
                    break
                was_active = True
                _sr, src_ch, pcm = item
                batch = bytearray(convert_pcm_channels(pcm, src_ch, dst_ch))
                deadline = time.monotonic() + 0.018
                while len(batch) < target_bytes and not stop_ev.is_set():
                    rem = deadline - time.monotonic()
                    if rem <= 0.0:
                        break
                    try:
                        nxt = q.get(timeout=rem)
                    except queue.Empty:
                        break
                    if nxt is None:
                        yield bytes(batch)
                        return
                    _sr2, src_ch2, pcm2 = nxt
                    batch.extend(convert_pcm_channels(pcm2, src_ch2, dst_ch))
                yield bytes(batch)
        finally:
            with self._lock:
                self._audio_subscribers.discard(q)

    def iter_audio_framed_chunks(self):
        """Channel-tagged PCM stream (<HHI: sample_rate_div10, channels, payload_bytes + s16le PCM).
        Coalesces 5.33ms UDP sub-packets into steady ~16ms (768-sample) frames so WebAudio & OBS
        receive a rock-solid 62.5 Hz stream with zero idle silence bloat.
        """
        q = queue.Queue(maxsize=256)
        with self._lock:
            self._audio_subscribers.add(q)
            stop_ev = self._stop
        keepalive_hdr = struct.pack("<HHI", 4800, 0, 0)
        pending_item = None
        was_active = False
        last_ch = 2
        last_sr = 48000
        try:
            yield keepalive_hdr
            while not stop_ev.is_set():
                if pending_item is not None:
                    item = pending_item
                    pending_item = None
                else:
                    wait_s = 0.06 if was_active else 0.50
                    try:
                        item = q.get(timeout=wait_s)
                    except queue.Empty:
                        if not self.is_running():
                            break
                        if was_active:
                            was_active = False
                            fade_sil = b"\x00" * (256 * last_ch * 2)
                            yield struct.pack("<HHI", max(800, last_sr // 10), last_ch, len(fade_sil)) + fade_sil
                        else:
                            yield keepalive_hdr
                        continue
                if item is None:
                    break
                was_active = True

                sr_hz, ch, pcm = item
                last_ch = int(ch) if int(ch) in (1, 2, 6) else 2
                last_sr = int(sr_hz) or 48000
                frame_stride = max(2, int(ch) * 2)
                target_bytes = 768 * frame_stride  # ~16ms @ 48 kHz (3 x 256 Xbox hardware ticks)
                batch = bytearray(pcm)
                deadline = time.monotonic() + 0.018

                while len(batch) < target_bytes and not stop_ev.is_set():
                    rem = deadline - time.monotonic()
                    if rem <= 0.0:
                        break
                    try:
                        nxt = q.get(timeout=rem)
                    except queue.Empty:
                        break
                    if nxt is None:
                        yield struct.pack("<HHI", max(800, int(sr_hz) // 10), int(ch), len(batch)) + bytes(batch)
                        return
                    sr2, ch2, pcm2 = nxt
                    if sr2 != sr_hz or ch2 != ch or (len(batch) + len(pcm2)) > 48000:
                        pending_item = nxt
                        break
                    batch.extend(pcm2)

                yield struct.pack("<HHI", max(800, int(sr_hz) // 10), int(ch), len(batch)) + bytes(batch)
        finally:
            with self._lock:
                self._audio_subscribers.discard(q)

    def iter_audio_wav_stream(self, target_channels=None):
        """Continuous real-time clock-paced 48kHz 16-bit Stereo or 5.1 Surround WAV stream for OBS/VLC/FFmpeg."""
        q = queue.Queue(maxsize=256)
        with self._lock:
            sr = int(self._audio_sample_rate or 48000)
            ch = int(target_channels) if target_channels in (1, 2, 6) else int(self._audio_channels or 2)
            self._audio_subscribers.add(q)
            stop_ev = self._stop
        chunk_frames = max(1, sr // 50)  # Exact 20ms (960 frames @ 48kHz) wall-clock pacing
        silence_20ms = b"\x00" * (chunk_frames * ch * 2)
        target_bytes = 768 * ch * 2
        was_active = False
        next_idle_ts = time.monotonic()
        try:
            yield build_streaming_wav_header(sample_rate=sr, channels=ch, bits_per_sample=16)
            while not stop_ev.is_set():
                if was_active:
                    try:
                        item = q.get(timeout=0.04)
                    except queue.Empty:
                        if not self.is_running():
                            break
                        was_active = False
                        next_idle_ts = time.monotonic() + 0.020
                        yield silence_20ms
                        continue
                else:
                    wait_rem = max(0.002, min(0.020, next_idle_ts - time.monotonic()))
                    try:
                        item = q.get(timeout=wait_rem)
                    except queue.Empty:
                        if not self.is_running():
                            break
                        next_idle_ts += 0.020
                        now_m = time.monotonic()
                        if next_idle_ts < now_m - 0.1:
                            next_idle_ts = now_m
                        yield silence_20ms
                        continue
                if item is None:
                    break

                _sr, src_ch, pcm = item
                batch = bytearray(convert_pcm_channels(pcm, src_ch, ch))
                deadline = time.monotonic() + 0.018
                while len(batch) < target_bytes and not stop_ev.is_set():
                    rem = deadline - time.monotonic()
                    if rem <= 0.0:
                        break
                    try:
                        nxt = q.get(timeout=rem)
                    except queue.Empty:
                        break
                    if nxt is None:
                        yield bytes(batch)
                        return
                    _sr2, src_ch2, pcm2 = nxt
                    batch.extend(convert_pcm_channels(pcm2, src_ch2, ch))
                out_bytes = bytes(batch)
                if not was_active:
                    out_bytes = _apply_pcm_ramp(out_bytes, ch, fade_out=False)
                    was_active = True
                yield out_bytes
        finally:
            with self._lock:
                self._audio_subscribers.discard(q)

    def iter_video_mjpeg_frames(self, include_standby=True):
        """Generator yielding continuous multipart MJPEG frames for OBS & Desktop.
        Uses uniform JPEG standby/loading/gameplay frames so FFmpeg/OBS Media Source probes
        in <100ms and never stalls on codec/resolution switches during game launches.
        """
        last_seq = -1
        sent_initial = False
        loading_phase = 0
        next_loading_ts = 0.0
        last_keepalive = 0.0

        def _format_mjpeg_part(frame_bytes, frame_mime):
            hdr = (
                f"--c360frame\r\n"
                f"Content-Type: {frame_mime}\r\n"
                f"Content-Length: {len(frame_bytes)}\r\n\r\n"
            ).encode("ascii")
            return hdr + frame_bytes + b"\r\n"

        # Immediately prime OBS/FFmpeg probe when idle so Media Source opens instantaneously
        if include_standby:
            with self._lock:
                has_live = (self._latest_frame_seq > 0 and bool(self._latest_frame_bytes))
                is_loading_now = self._video_loading
                running_now = self._running
            if running_now and not has_live and not is_loading_now:
                sb_bytes, sb_mime = get_standby_frame_bytes()
                part = _format_mjpeg_part(sb_bytes, sb_mime)
                for _ in range(3):
                    if self._stop.is_set():
                        break
                    yield part
                    time.sleep(0.025)
                sent_initial = True
                last_keepalive = time.time()

        while not self._stop.is_set():
            frame = b""
            mime = "image/jpeg"
            render_loading = None
            with self._lock:
                if not self._running:
                    break
                now = time.time()
                mono = time.monotonic()
                # Auto-expire loading state after 45s of total silence (e.g. console powered off)
                if self._video_loading and (now - self._video_loading_since) > 45.0:
                    self._video_loading = False
                    self._video_loading_title = ""

                if self._video_loading:
                    wait_rem = next_loading_ts - mono
                    if wait_rem > 0.005:
                        self._video_cond.wait(timeout=min(0.18, wait_rem))
                        if not self._running:
                            break
                        mono = time.monotonic()
                    if self._video_loading:
                        if mono >= next_loading_ts - 0.005:
                            render_loading = (
                                self._video_loading_title,
                                loading_phase,
                                self._video_output_width or self._video_width or 1280,
                                self._video_output_height or self._video_height or 720,
                            )
                            loading_phase = (loading_phase + 1) % 12
                            next_loading_ts = mono + 0.18
                            sent_initial = True
                    elif self._latest_frame_seq != last_seq and self._latest_frame_bytes:
                        last_seq = self._latest_frame_seq
                        frame = self._latest_frame_bytes
                        mime = self._latest_frame_mime
                        next_loading_ts = 0.0
                        sent_initial = True
                elif self._latest_frame_seq != last_seq and self._latest_frame_bytes:
                    last_seq = self._latest_frame_seq
                    frame = self._latest_frame_bytes
                    mime = self._latest_frame_mime
                    next_loading_ts = 0.0
                    sent_initial = True
                elif not sent_initial and include_standby:
                    frame, mime = get_standby_frame_bytes()
                    last_seq = self._latest_frame_seq
                    sent_initial = True
                    last_keepalive = now
                else:
                    self._video_cond.wait(timeout=0.35)
                    if not self._running:
                        break
                    now2 = time.time()
                    mono2 = time.monotonic()
                    if self._video_loading:
                        render_loading = (
                            self._video_loading_title,
                            loading_phase,
                            self._video_output_width or self._video_width or 1280,
                            self._video_output_height or self._video_height or 720,
                        )
                        loading_phase = (loading_phase + 1) % 12
                        next_loading_ts = mono2 + 0.18
                        sent_initial = True
                    elif self._latest_frame_seq != last_seq and self._latest_frame_bytes:
                        last_seq = self._latest_frame_seq
                        frame = self._latest_frame_bytes
                        mime = self._latest_frame_mime
                        next_loading_ts = 0.0
                        sent_initial = True
                    elif include_standby and (now2 - last_keepalive) >= 0.5:
                        # Frequent 0.5s keepalive keeps OBS Media Source & Browser watchdog green
                        if self._latest_frame_bytes:
                            frame = self._latest_frame_bytes
                            mime = self._latest_frame_mime
                        else:
                            frame, mime = get_standby_frame_bytes()
                        last_keepalive = now2

            # Render/fetch loading screen OUTSIDE self._lock so audio/video receivers are never stalled
            if render_loading is not None:
                frame, mime = get_loading_frame_bytes(*render_loading)

            if not frame:
                continue
            yield _format_mjpeg_part(frame, mime)

    def get_status(self):
        now = time.time()
        with self._lock:
            audio_active = self._running and (now - self._audio_last_rx) < 2.0 and self._audio_packets > 0
            video_loading = self._running and self._video_loading and (now - self._video_loading_since) <= 45.0
            video_active = self._running and (video_loading or ((now - self._video_last_rx) < 3.0 and self._video_frames > 0))

            audio_kbps = 0.0
            if len(self._audio_rate_window) >= 2:
                dt = self._audio_rate_window[-1][0] - self._audio_rate_window[0][0]
                if dt > 0.05:
                    total_b = sum(b for _, b in self._audio_rate_window)
                    audio_kbps = round((total_b * 8.0) / (dt * 1000.0), 1)

            video_fps = 0.0
            if not video_loading and len(self._video_fps_window) >= 2:
                dt = self._video_fps_window[-1] - self._video_fps_window[0]
                if dt > 0.05:
                    video_fps = round((len(self._video_fps_window) - 1) / dt, 1)

            out_w = (self._video_output_width or self._video_width) if video_active else 0
            out_h = (self._video_output_height or self._video_height) if video_active else 0

            return {
                "running": self._running,
                "audio_port": self._audio_bound_port or self._audio_port,
                "video_port": self._video_bound_port or self._video_port,
                "audio_error": self._audio_error,
                "video_error": self._video_error,
                "audio_active": audio_active,
                "audio_source_ip": self._audio_source_ip if audio_active else "",
                "audio_sample_rate": self._audio_sample_rate,
                "audio_channels": self._audio_channels,
                "audio_surround": (self._audio_channels == 6),
                "audio_layout": "5.1 Surround" if self._audio_channels == 6 else ("Mono" if self._audio_channels == 1 else "Stereo"),
                "audio_packets": self._audio_packets,
                "audio_dropped": self._audio_dropped,
                "audio_reordered": self._audio_reordered,
                "audio_plc_concealed": self._audio_plc_concealed,
                "audio_beep_suppressed": self._audio_beep_suppressed,
                "audio_kbps": audio_kbps if audio_active else 0.0,
                "audio_level": round(self._audio_level if audio_active else 0.0, 3),
                "audio_listeners": len(self._audio_subscribers),
                "video_active": video_active,
                "video_loading": video_loading,
                "video_loading_title": self._video_loading_title if video_loading else "",
                "video_source_ip": self._video_source_ip if video_active else "",
                "video_width": out_w,
                "video_height": out_h,
                "video_source_width": self._video_width if video_active else 0,
                "video_source_height": self._video_height if video_active else 0,
                "video_output_width": out_w,
                "video_output_height": out_h,
                "video_pc_upscale_720p": bool(self._pc_upscale_720p),
                "video_frames": self._video_frames,
                "video_fps": video_fps if video_active else 0.0,
                "video_codec": self._video_codec if video_active else 0,
                "video_codec_name": ("Loading Game..." if video_loading else CODEC_NAMES.get(self._video_codec, "Stream")) if video_active else "",
                "video_pc_encoder": ("Pillow JPEG (720p HD Upscale)" if (self._pc_upscale_720p and _HAS_PIL) else ("Pillow JPEG (4:4:4)" if _HAS_PIL else "Pure Python BMP")),
            }


_PAD_TX_LOCK = threading.Lock()
_PAD_TX_SOCK = None
_PAD_TX_SEQ = 0


def send_remote_pad_packet(
    target_ip,
    buttons=0,
    lt=0,
    rt=0,
    lx=0,
    ly=0,
    active=True,
    port=DEFAULT_PAD_UDP_PORT,
):
    """Send a 20-byte C360P1 UDP controller state packet from a PC/Mac Bluetooth gamepad to the Xbox 360."""
    global _PAD_TX_SOCK, _PAD_TX_SEQ
    ip = str(target_ip or "").strip()
    if not ip:
        return False
    clamped_lt = max(0, min(255, int(lt)))
    clamped_rt = max(0, min(255, int(rt)))
    clamped_lx = max(-32768, min(32767, int(lx)))
    clamped_ly = max(-32768, min(32767, int(ly)))
    flags = 0x0001 if active else 0x0000

    with _PAD_TX_LOCK:
        if _PAD_TX_SOCK is None:
            _PAD_TX_SOCK = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        _PAD_TX_SEQ = (_PAD_TX_SEQ + 1) & 0xFFFF
        pkt = struct.pack(
            "<6sHIBBhhH",
            PAD_MAGIC,
            flags,
            int(buttons) & 0xFFFFFFFF,
            clamped_lt,
            clamped_rt,
            clamped_lx,
            clamped_ly,
            _PAD_TX_SEQ,
        )
        try:
            _PAD_TX_SOCK.sendto(pkt, (ip, int(port or DEFAULT_PAD_UDP_PORT)))
            return True
        except OSError:
            return False
