"""
360Central Cross-Platform Xbox 360 Network Audio (PC/Mac Bluetooth Bridge)
& Live Video Stream Receiver.

Pure Python standard library (zero native PortAudio/PyAudio build dependencies):
  - Receives low-latency 48 kHz 16-bit stereo PCM audio packets over UDP (port 36002, magic 'C360A1')
    and streams them to the 360Central Desktop WebView's WebAudio player, which outputs directly
    to Windows/macOS Bluetooth headphones, AirPods, or speakers.
  - Receives optional live video frames over TCP (port 36003, magic 'C360V1', JPEG/RGB565/BMP)
    and serves them as an MJPEG multipart stream for live viewing in the Desktop App.
"""

import array
import collections
import math
import queue
import socket
import struct
import sys
import threading
import time

AUDIO_MAGIC = b"C360A1"
VIDEO_MAGIC = b"C360V1"
PAD_MAGIC = b"C360P1"
DEFAULT_AUDIO_UDP_PORT = 36002
DEFAULT_VIDEO_TCP_PORT = 36003
DEFAULT_PAD_UDP_PORT = 36012

CODEC_JPEG = 1
CODEC_RGB565 = 2
CODEC_BMP = 3


_RGB565_BGR_LUT = None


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


def get_standby_bmp_bytes():
    global _STANDBY_BMP_BYTES
    if _STANDBY_BMP_BYTES is None:
        _STANDBY_BMP_BYTES = _build_standby_bmp(640, 360)
    return _STANDBY_BMP_BYTES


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


def convert_pcm_channels(pcm_bytes, src_ch, dst_ch):
    """Convert interleaved 16-bit s16le PCM between 1/2/6 channels without glitches."""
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
        # ITU-R BS.775 stereo downmix with gentle LFE warmth
        for i in range(n_frames):
            base = i * 6
            fl, fr, fc, lfe, bl, br = (
                samples[base], samples[base + 1], samples[base + 2],
                samples[base + 3], samples[base + 4], samples[base + 5],
            )
            fc_m = (fc * 181) >> 8
            lfe_m = (lfe * 96) >> 8
            l = fl + fc_m + lfe_m + ((bl * 181) >> 8)
            r = fr + fc_m + lfe_m + ((br * 181) >> 8)
            out[i * 2] = 32767 if l > 32767 else (-32767 if l < -32767 else l)
            out[i * 2 + 1] = 32767 if r > 32767 else (-32767 if r < -32767 else r)
    elif src_ch == 2 and dst_ch == 6:
        # Route stereo cleanly to Front-Left / Front-Right of 5.1 bed
        for i in range(n_frames):
            out[i * 6] = samples[i * 2]
            out[i * 6 + 1] = samples[i * 2 + 1]
    elif src_ch == 1 and dst_ch == 2:
        for i in range(n_frames):
            s = samples[i]
            out[i * 2] = s
            out[i * 2 + 1] = s
    elif src_ch == 1 and dst_ch == 6:
        for i in range(n_frames):
            s = samples[i]
            out[i * 6] = s
            out[i * 6 + 1] = s
            out[i * 6 + 2] = s
    else:
        for i in range(n_frames):
            out[i * dst_ch] = samples[i * src_ch]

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
    """Manages UDP audio (48 kHz stereo s16le) and TCP video (JPEG/RGB565/BMP) receivers."""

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
        self._video_bound_port = 0
        self._video_error = ""
        self._video_clients = set()

        # Live telemetry
        self._audio_packets = 0
        self._audio_dropped = 0
        self._audio_bytes = 0
        self._audio_last_seq = None
        self._audio_last_rx = 0.0
        self._audio_source_ip = ""
        self._audio_sample_rate = 48000
        self._audio_channels = 2
        self._audio_level = 0.0
        self._audio_rate_window = collections.deque(maxlen=64)

        self._video_frames = 0
        self._video_bytes = 0
        self._video_last_rx = 0.0
        self._video_source_ip = ""
        self._video_width = 0
        self._video_height = 0
        self._video_codec = CODEC_JPEG
        self._video_fps_window = collections.deque(maxlen=32)

        # Connected HTTP audio stream subscribers (bounded per-client queues for low latency)
        self._audio_subscribers = set()

        # Latest video frame + condition variable for MJPEG subscribers
        self._video_cond = threading.Condition(self._lock)
        self._latest_frame_bytes = b""
        self._latest_frame_mime = "image/jpeg"
        self._latest_frame_seq = 0

    def is_running(self):
        with self._lock:
            return self._running

    def start(self, bind_host="0.0.0.0", audio_port=None, video_port=None):
        with self._lock:
            if self._running:
                return self.get_status()
            if audio_port is not None:
                self._audio_port = int(audio_port)
            if video_port is not None:
                self._video_port = int(video_port)
            # Fresh per-generation stop event so rapid stop()/start() cannot resurrect old client threads
            self._stop = threading.Event()
            stop_ev = self._stop
            self._audio_error = ""
            self._video_error = ""

            # Bind UDP audio listener
            asock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            try:
                asock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
                try:
                    asock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 262144)
                except OSError:
                    pass
                asock.bind((bind_host, self._audio_port))
                asock.settimeout(0.25)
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
            self._audio_thread = None
            self._video_thread = None
            self._audio_level = 0.0
            for q in list(self._audio_subscribers):
                try:
                    q.put_nowait(None)
                except queue.Full:
                    pass
            self._video_cond.notify_all()

        for s in [asock, vsock] + clients:
            if s is not None:
                try:
                    s.close()
                except OSError:
                    pass
        for t in (ath, vth):
            if t is not None and t.is_alive():
                t.join(timeout=2.0)
        return self.get_status()

    def _audio_loop(self, stop_ev=None):
        ev = stop_ev or self._stop
        while not ev.is_set():
            sock = self._audio_sock
            if sock is None:
                break
            try:
                data, addr = sock.recvfrom(8192)
            except socket.timeout:
                with self._lock:
                    if time.time() - self._audio_last_rx > 0.6:
                        self._audio_level = 0.0
                continue
            except OSError:
                break

            if len(data) <= 16 or data[:6] != AUDIO_MAGIC:
                continue

            _flags, seq, sr_div10, channels, bits = struct.unpack_from("<HIHBB", data, 6)
            if bits != 16 or channels not in (1, 2, 6):
                continue
            pcm = data[16:]
            if len(pcm) < 4:
                continue
            # Ensure whole 1ch/2ch/6ch 16-bit samples
            frame_align = channels * 2
            rem = len(pcm) % frame_align
            if rem:
                pcm = pcm[:-rem]
            if not pcm:
                continue

            now = time.time()
            level = _compute_pcm_rms_level(pcm)
            sr_hz = max(8000, int(sr_div10) * 10)
            pkt_item = (sr_hz, int(channels), pcm)

            with self._lock:
                # Reset rate window and sequence baseline after an idle gap or sender restart
                new_session = (self._audio_last_rx > 0.0 and (now - self._audio_last_rx) > 1.5)
                if new_session:
                    self._audio_rate_window.clear()
                    self._audio_last_seq = None
                self._audio_packets += 1
                self._audio_bytes += len(pcm)
                self._audio_last_rx = now
                self._audio_source_ip = addr[0]
                self._audio_sample_rate = sr_hz
                self._audio_channels = int(channels)
                self._audio_level = level
                self._audio_rate_window.append((now, len(pcm)))
                if self._audio_last_seq is not None and seq > self._audio_last_seq + 1:
                    gap = seq - self._audio_last_seq - 1
                    if gap <= 500:
                        self._audio_dropped += gap
                self._audio_last_seq = seq
                subs = list(self._audio_subscribers)

            for q in subs:
                try:
                    q.put_nowait(pkt_item)
                except queue.Full:
                    # Drop oldest packet to keep Bluetooth / 5.1 latency strictly bounded
                    try:
                        q.get_nowait()
                    except queue.Empty:
                        pass
                    try:
                        q.put_nowait(pkt_item)
                    except queue.Full:
                        pass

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
        except OSError:
            pass
        try:
            while not ev.is_set():
                hdr = _recv_exact(conn, 16, ev)
                if len(hdr) < 16:
                    break
                if hdr[:6] != VIDEO_MAGIC:
                    break
                codec, _flags, width, height, payload_len = struct.unpack_from("<BBHHI", hdr, 6)
                if payload_len == 0 or payload_len > 2 * 1024 * 1024:
                    break
                payload = _recv_exact(conn, payload_len, ev)
                if len(payload) < payload_len:
                    break

                frame_bytes = payload
                frame_mime = "image/jpeg"
                if codec == CODEC_RGB565:
                    frame_bytes = _rgb565_to_bmp(width, height, payload)
                    frame_mime = "image/bmp"
                elif codec == CODEC_BMP:
                    frame_mime = "image/bmp"
                if not frame_bytes:
                    continue

                now = time.time()
                with self._lock:
                    if self._video_last_rx > 0.0 and (now - self._video_last_rx) > 2.5:
                        self._video_fps_window.clear()
                    self._video_frames += 1
                    self._video_bytes += len(payload)
                    self._video_last_rx = now
                    self._video_source_ip = addr[0]
                    self._video_width = int(width)
                    self._video_height = int(height)
                    self._video_codec = int(codec)
                    self._video_fps_window.append(now)
                    self._latest_frame_bytes = frame_bytes
                    self._latest_frame_mime = frame_mime
                    self._latest_frame_seq += 1
                    self._video_cond.notify_all()
        finally:
            with self._lock:
                self._video_clients.discard(conn)
            try:
                conn.close()
            except OSError:
                pass

    def iter_audio_pcm_chunks(self, target_channels=2):
        """Generator yielding coalesced ~20ms fixed-channel s16le PCM chunks (normalizes 1/2/6ch cleanly)."""
        dst_ch = int(target_channels) if int(target_channels or 0) in (1, 2, 6) else 2
        q = queue.Queue(maxsize=256)
        with self._lock:
            self._audio_subscribers.add(q)
            stop_ev = self._stop
        silence_keepalive = b"\x00" * (960 * dst_ch * 2)
        target_bytes = 960 * dst_ch * 2  # ~20ms at 48 kHz
        try:
            yield silence_keepalive
            while not stop_ev.is_set():
                try:
                    item = q.get(timeout=0.4)
                except queue.Empty:
                    if not self.is_running():
                        break
                    yield silence_keepalive
                    continue
                if item is None:
                    break
                _sr, src_ch, pcm = item
                batch = bytearray(convert_pcm_channels(pcm, src_ch, dst_ch))
                deadline = time.monotonic() + 0.020
                while len(batch) < target_bytes and not stop_ev.is_set():
                    rem = deadline - time.monotonic()
                    if rem <= 0.0:
                        break
                    try:
                        nxt = q.get(timeout=min(rem, 0.006))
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
        Coalesces 5.33ms UDP sub-packets into smooth ~20ms (960-sample) frames so WebAudio & OBS
        receive a steady 50 Hz stream with zero micro-packet drops or scheduling clicks.
        """
        q = queue.Queue(maxsize=256)
        with self._lock:
            self._audio_subscribers.add(q)
            stop_ev = self._stop
        silence_pcm = b"\x00" * (960 * 2 * 2)
        silence_frame = struct.pack("<HHI", 4800, 2, len(silence_pcm)) + silence_pcm
        pending_item = None
        try:
            yield silence_frame
            while not stop_ev.is_set():
                if pending_item is not None:
                    item = pending_item
                    pending_item = None
                else:
                    try:
                        item = q.get(timeout=0.35)
                    except queue.Empty:
                        if not self.is_running():
                            break
                        yield silence_frame
                        continue
                if item is None:
                    break

                sr_hz, ch, pcm = item
                frame_stride = max(2, int(ch) * 2)
                target_bytes = 960 * frame_stride  # ~20ms @ 48 kHz (fits cleanly under 64 KB limit)
                batch = bytearray(pcm)
                deadline = time.monotonic() + 0.020

                while len(batch) < target_bytes and not stop_ev.is_set():
                    rem = deadline - time.monotonic()
                    if rem <= 0.0:
                        break
                    try:
                        nxt = q.get(timeout=min(rem, 0.006))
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
        """Continuous real-time 48kHz 16-bit Stereo or 5.1 Surround WAV HTTP stream for OBS/VLC/FFmpeg."""
        q = queue.Queue(maxsize=256)
        with self._lock:
            sr = int(self._audio_sample_rate or 48000)
            ch = int(target_channels) if target_channels in (1, 2, 6) else int(self._audio_channels or 2)
            self._audio_subscribers.add(q)
            stop_ev = self._stop
        silence_idle = b"\x00" * (max(1, sr // 10) * ch * 2)
        target_bytes = 960 * ch * 2
        try:
            yield build_streaming_wav_header(sample_rate=sr, channels=ch, bits_per_sample=16)
            while not stop_ev.is_set():
                try:
                    item = q.get(timeout=0.12)
                except queue.Empty:
                    if not self.is_running():
                        break
                    yield silence_idle
                    continue
                if item is None:
                    break
                _sr, src_ch, pcm = item
                batch = bytearray(convert_pcm_channels(pcm, src_ch, ch))
                deadline = time.monotonic() + 0.020
                while len(batch) < target_bytes and not stop_ev.is_set():
                    rem = deadline - time.monotonic()
                    if rem <= 0.0:
                        break
                    try:
                        nxt = q.get(timeout=min(rem, 0.006))
                    except queue.Empty:
                        break
                    if nxt is None:
                        yield bytes(batch)
                        return
                    _sr2, src_ch2, pcm2 = nxt
                    batch.extend(convert_pcm_channels(pcm2, src_ch2, ch))
                yield bytes(batch)
        finally:
            with self._lock:
                self._audio_subscribers.discard(q)

    def iter_video_mjpeg_frames(self, include_standby=True):
        """Generator yielding multipart MJPEG/MBMP boundary frames for live desktop & OBS display."""
        last_seq = -1
        sent_initial = False
        while not self._stop.is_set():
            with self._lock:
                if not self._running:
                    break
                if self._latest_frame_seq == last_seq or not self._latest_frame_bytes:
                    if not sent_initial and include_standby and not self._latest_frame_bytes:
                        frame = get_standby_bmp_bytes()
                        mime = "image/bmp"
                        last_seq = self._latest_frame_seq
                        sent_initial = True
                    else:
                        self._video_cond.wait(timeout=0.5)
                        if not self._running:
                            break
                        if self._latest_frame_seq == last_seq or not self._latest_frame_bytes:
                            continue
                        last_seq = self._latest_frame_seq
                        frame = self._latest_frame_bytes
                        mime = self._latest_frame_mime
                        sent_initial = True
                else:
                    last_seq = self._latest_frame_seq
                    frame = self._latest_frame_bytes
                    mime = self._latest_frame_mime
                    sent_initial = True
            header = (
                f"--c360frame\r\n"
                f"Content-Type: {mime}\r\n"
                f"Content-Length: {len(frame)}\r\n\r\n"
            ).encode("ascii")
            yield header + frame + b"\r\n"

    def get_status(self):
        now = time.time()
        with self._lock:
            audio_active = self._running and (now - self._audio_last_rx) < 2.0 and self._audio_packets > 0
            video_active = self._running and (now - self._video_last_rx) < 3.0 and self._video_frames > 0

            audio_kbps = 0.0
            if len(self._audio_rate_window) >= 2:
                dt = self._audio_rate_window[-1][0] - self._audio_rate_window[0][0]
                if dt > 0.05:
                    total_b = sum(b for _, b in self._audio_rate_window)
                    audio_kbps = round((total_b * 8.0) / (dt * 1000.0), 1)

            video_fps = 0.0
            if len(self._video_fps_window) >= 2:
                dt = self._video_fps_window[-1] - self._video_fps_window[0]
                if dt > 0.05:
                    video_fps = round((len(self._video_fps_window) - 1) / dt, 1)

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
                "audio_kbps": audio_kbps if audio_active else 0.0,
                "audio_level": round(self._audio_level if audio_active else 0.0, 3),
                "audio_listeners": len(self._audio_subscribers),
                "video_active": video_active,
                "video_source_ip": self._video_source_ip if video_active else "",
                "video_width": self._video_width if video_active else 0,
                "video_height": self._video_height if video_active else 0,
                "video_frames": self._video_frames,
                "video_fps": video_fps if video_active else 0.0,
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
