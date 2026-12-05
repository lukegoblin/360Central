"""
Programmatic multi-resolution Windows AppIcon.ico generator for 360Central.
Matches macos/make_icon.m (dark rounded card, green glow, Xbox-green ring, crisp white X, blue inner rim)
using only the Python standard library (zero external dependencies).
"""

import math
import os
import struct
import sys
import zlib


def _clamp01(v):
    if v < 0.0:
        return 0.0
    if v > 1.0:
        return 1.0
    return v


def _smoothstep(edge0, edge1, x):
    if edge0 == edge1:
        return 0.0 if x < edge0 else 1.0
    t = _clamp01((x - edge0) / (edge1 - edge0))
    return t * t * (3.0 - 2.0 * t)


def _over(dst_r, dst_g, dst_b, dst_a, src_r, src_g, src_b, src_a):
    """Standard Porter-Duff source-over alpha compositing (straight alpha in 0..1)."""
    if src_a <= 0.0:
        return dst_r, dst_g, dst_b, dst_a
    out_a = src_a + dst_a * (1.0 - src_a)
    if out_a <= 1e-6:
        return 0.0, 0.0, 0.0, 0.0
    inv = 1.0 / out_a
    out_r = (src_r * src_a + dst_r * dst_a * (1.0 - src_a)) * inv
    out_g = (src_g * src_a + dst_g * dst_a * (1.0 - src_a)) * inv
    out_b = (src_b * src_a + dst_b * dst_a * (1.0 - src_a)) * inv
    return out_r, out_g, out_b, out_a


def _sd_rounded_box(px, py, half_w, half_h, radius):
    qx = abs(px) - (half_w - radius)
    qy = abs(py) - (half_h - radius)
    ox = max(qx, 0.0)
    oy = max(qy, 0.0)
    return math.hypot(ox, oy) + min(max(qx, qy), 0.0) - radius


def _sd_segment(px, py, ax, ay, bx, by):
    pax = px - ax
    pay = py - ay
    bax = bx - ax
    bay = by - ay
    denom = bax * bax + bay * bay
    h = _clamp01((pax * bax + pay * bay) / denom) if denom > 0.0 else 0.0
    return math.hypot(pax - bax * h, pay - bay * h)


def _sample_icon(u, v, px_size):
    """Sample RGBA (0..1) at normalized coordinates (u, v) in [0, 1] (top-down)."""
    aa = 1.0 / max(px_size, 16)

    # Rounded card geometry: pad = 0.08, half-extent = 0.42, corner = 0.21
    cx = u - 0.5
    cy = v - 0.5
    d_card = _sd_rounded_box(cx, cy, 0.42, 0.42, 0.21)

    r = g = b = a = 0.0

    # Card fill + subtle diagonal gradient + green radial glow
    card_cov = 1.0 - _smoothstep(-aa * 0.75, aa * 0.75, d_card)
    if card_cov > 0.0:
        # Angle -60 deg from top-left toward bottom-right
        t_grad = _clamp01(0.5 + 0.5 * (cx * 0.5 + cy * 0.866) / 0.42)
        bg_r = 0.051 + (0.098 - 0.051) * t_grad
        bg_g = 0.067 + (0.125 - 0.067) * t_grad
        bg_b = 0.090 + (0.165 - 0.090) * t_grad

        # Green radial glow centered slightly above midpoint
        d_glow = math.hypot(u - 0.5, v - 0.48)
        glow_t = _clamp01(1.0 - d_glow / 0.44)
        glow_a = 0.22 * glow_t
        bg_r, bg_g, bg_b, _ = _over(bg_r, bg_g, bg_b, 1.0, 0.247, 0.725, 0.314, glow_a)
        r, g, b, a = _over(r, g, b, a, bg_r, bg_g, bg_b, card_cov)

    # Card border stroke
    border_half = max(1.0 / px_size, 0.018) * 0.5
    d_border = abs(d_card) - border_half
    border_cov = 1.0 - _smoothstep(-aa * 0.75, aa * 0.75, d_border)
    if border_cov > 0.0:
        r, g, b, a = _over(r, g, b, a, 0.22, 0.26, 0.31, 0.95 * border_cov)

    # Outer Xbox-green ring
    dist_c = math.hypot(cx, cy)
    ring_radius = 0.255
    ring_half = max(1.5 / px_size, 0.055) * 0.5
    d_ring = abs(dist_c - ring_radius) - ring_half
    ring_cov = 1.0 - _smoothstep(-aa * 0.75, aa * 0.75, d_ring)
    if ring_cov > 0.0:
        r, g, b, a = _over(r, g, b, a, 0.247, 0.725, 0.314, ring_cov)

    # Crisp light X with rounded caps
    arm = ring_radius * 0.68
    x_half = max(1.4 / px_size, 0.052) * 0.5
    d_x1 = _sd_segment(cx, cy, -arm, -arm, arm, arm) - x_half
    d_x2 = _sd_segment(cx, cy, arm, -arm, -arm, arm) - x_half
    d_x = min(d_x1, d_x2)
    x_cov = 1.0 - _smoothstep(-aa * 0.75, aa * 0.75, d_x)
    if x_cov > 0.0:
        r, g, b, a = _over(r, g, b, a, 0.902, 0.929, 0.953, x_cov)

    # Subtle blue inner rim
    inner_radius = ring_radius - 0.028
    rim_half = max(0.8 / px_size, 0.012) * 0.5
    d_rim = abs(dist_c - inner_radius) - rim_half
    rim_cov = 1.0 - _smoothstep(-aa * 0.75, aa * 0.75, d_rim)
    if rim_cov > 0.0:
        r, g, b, a = _over(r, g, b, a, 0.345, 0.651, 1.0, 0.28 * rim_cov)

    return r, g, b, a


def render_rgba(size):
    """Render a square RGBA byte buffer (size x size x 4, top-down) with supersampling."""
    ss = 3 if size <= 32 else (2 if size <= 64 else 1)
    inv_ss2 = 1.0 / (ss * ss)
    offsets = [(i + 0.5) / ss for i in range(ss)]
    buf = bytearray(size * size * 4)
    idx = 0
    for y in range(size):
        for x in range(size):
            if ss == 1:
                r, g, b, a = _sample_icon((x + 0.5) / size, (y + 0.5) / size, size)
            else:
                ar = ag = ab = aa = 0.0
                for oy in offsets:
                    v = (y + oy) / size
                    for ox in offsets:
                        sr, sg, sb, sa = _sample_icon((x + ox) / size, v, size)
                        ar += sr * sa
                        ag += sg * sa
                        ab += sb * sa
                        aa += sa
                a = aa * inv_ss2
                if a > 1e-6:
                    r = (ar * inv_ss2) / a
                    g = (ag * inv_ss2) / a
                    b = (ab * inv_ss2) / a
                else:
                    r = g = b = 0.0
            buf[idx] = int(_clamp01(r) * 255.0 + 0.5)
            buf[idx + 1] = int(_clamp01(g) * 255.0 + 0.5)
            buf[idx + 2] = int(_clamp01(b) * 255.0 + 0.5)
            buf[idx + 3] = int(_clamp01(a) * 255.0 + 0.5)
            idx += 4
    return bytes(buf)


def _png_chunk(tag, payload):
    crc = zlib.crc32(tag + payload) & 0xFFFFFFFF
    return struct.pack('>I', len(payload)) + tag + payload + struct.pack('>I', crc)


def encode_png(size, rgba):
    """Encode an RGBA buffer as a valid 8-bit RGBA PNG."""
    raw = bytearray()
    stride = size * 4
    for y in range(size):
        raw.append(0)  # filter type 0 (None)
        row_start = y * stride
        raw.extend(rgba[row_start:row_start + stride])
    ihdr = struct.pack('>IIBBBBB', size, size, 8, 6, 0, 0, 0)
    idat = zlib.compress(bytes(raw), level=9)
    return (
        b'\x89PNG\r\n\x1a\n'
        + _png_chunk(b'IHDR', ihdr)
        + _png_chunk(b'IDAT', idat)
        + _png_chunk(b'IEND', b'')
    )


def encode_ico_dib(size, rgba):
    """Encode a 32-bit BGRA DIB entry (BITMAPINFOHEADER + bottom-up XOR + AND mask) for Windows ICO."""
    # BITMAPINFOHEADER (40 bytes): biHeight is doubled (XOR + AND masks)
    bih = struct.pack(
        '<IIIHHIIIIII',
        40,              # biSize
        size,            # biWidth
        size * 2,        # biHeight (XOR + AND)
        1,               # biPlanes
        32,              # biBitCount
        0,               # biCompression (BI_RGB)
        size * size * 4, # biSizeImage
        0, 0, 0, 0,
    )
    xor_mask = bytearray(size * size * 4)
    stride = size * 4
    dst = 0
    for y in range(size - 1, -1, -1):
        row = y * stride
        for x in range(0, stride, 4):
            r = rgba[row + x]
            g = rgba[row + x + 1]
            b = rgba[row + x + 2]
            a = rgba[row + x + 3]
            xor_mask[dst] = b
            xor_mask[dst + 1] = g
            xor_mask[dst + 2] = r
            xor_mask[dst + 3] = a
            dst += 4

    # 1-bit AND mask rows padded to 4-byte boundaries
    and_row_bytes = ((size + 31) // 32) * 4
    and_mask = bytearray(and_row_bytes * size)
    for y in range(size - 1, -1, -1):
        src_row = y * stride
        dst_row = (size - 1 - y) * and_row_bytes
        for x in range(size):
            alpha = rgba[src_row + x * 4 + 3]
            if alpha < 16:
                and_mask[dst_row + (x >> 3)] |= (0x80 >> (x & 7))

    return bih + bytes(xor_mask) + bytes(and_mask)


def _paeth(a, b, c):
    p = a + b - c
    pa = abs(p - a)
    pb = abs(p - b)
    pc = abs(p - c)
    if pa <= pb and pa <= pc:
        return a
    return b if pb <= pc else c


def _decode_rgba_png(png_path):
    """Pure-stdlib RGBA8 PNG decoder (supports non-interlaced 8-bit RGB/RGBA PNGs)."""
    with open(png_path, 'rb') as f:
        data = f.read()
    if data[:8] != b'\x89PNG\r\n\x1a\n':
        return None
    pos = 8
    w = h = bpp = 0
    ctype = 0
    idat = bytearray()
    while pos + 8 <= len(data):
        ln, tag = struct.unpack_from('>I4s', data, pos)
        payload = data[pos + 8:pos + 8 + ln]
        pos += 12 + ln
        if tag == b'IHDR':
            w, h, bit_depth, ctype, comp, filt, interlace = struct.unpack('>IIBBBBB', payload)
            if bit_depth != 8 or ctype not in (2, 6) or interlace != 0:
                return None
            bpp = 4 if ctype == 6 else 3
        elif tag == b'IDAT':
            idat.extend(payload)
        elif tag == b'IEND':
            break
    if not w or not h or not idat:
        return None
    raw = zlib.decompress(bytes(idat))
    stride = w * bpp
    recon = bytearray(h * stride)
    in_off = 0
    for y in range(h):
        ftype = raw[in_off]
        in_off += 1
        row_start = y * stride
        prev_start = (y - 1) * stride
        for x in range(stride):
            v = raw[in_off + x]
            a = recon[row_start + x - bpp] if x >= bpp else 0
            b = recon[prev_start + x] if y > 0 else 0
            c = recon[prev_start + x - bpp] if (y > 0 and x >= bpp) else 0
            if ftype == 0:
                r = v
            elif ftype == 1:
                r = (v + a) & 0xFF
            elif ftype == 2:
                r = (v + b) & 0xFF
            elif ftype == 3:
                r = (v + ((a + b) >> 1)) & 0xFF
            elif ftype == 4:
                r = (v + _paeth(a, b, c)) & 0xFF
            else:
                return None
            recon[row_start + x] = r
        in_off += stride
    if bpp == 4:
        return w, h, bytes(recon)
    rgba = bytearray(w * h * 4)
    for i in range(w * h):
        rgba[i * 4:i * 4 + 3] = recon[i * 3:i * 3 + 3]
        rgba[i * 4 + 3] = 255
    return w, h, bytes(rgba)


def _downscale_rgba(src_w, src_h, src_rgba, dst_sz):
    """Area-averaged RGBA box downscaler for crisp multi-resolution Windows ICO sizes."""
    out = bytearray(dst_sz * dst_sz * 4)
    sx = src_w / float(dst_sz)
    sy = src_h / float(dst_sz)
    for dy in range(dst_sz):
        y0 = int(dy * sy)
        y1 = max(y0 + 1, min(src_h, int((dy + 1) * sy)))
        for dx in range(dst_sz):
            x0 = int(dx * sx)
            x1 = max(x0 + 1, min(src_w, int((dx + 1) * sx)))
            r = g = b = a = cnt = 0
            for yy in range(y0, y1):
                row_off = yy * src_w * 4
                for xx in range(x0, x1):
                    idx = row_off + xx * 4
                    aa = src_rgba[idx + 3]
                    r += src_rgba[idx] * aa
                    g += src_rgba[idx + 1] * aa
                    b += src_rgba[idx + 2] * aa
                    a += aa
                    cnt += 1
            o = (dy * dst_sz + dx) * 4
            if a > 0 and cnt > 0:
                out[o]     = min(255, int(r / a))
                out[o + 1] = min(255, int(g / a))
                out[o + 2] = min(255, int(b / a))
                out[o + 3] = min(255, int(a / cnt))
    return bytes(out)


def generate_ico(output_path):
    sizes = (16, 32, 48, 64, 128, 256)
    repo_root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    master_png = os.path.join(repo_root, 'static', 'app_icon.png')
    decoded = _decode_rgba_png(master_png) if os.path.isfile(master_png) else None

    images = []
    for sz in sizes:
        rgba = _downscale_rgba(decoded[0], decoded[1], decoded[2], sz) if decoded else render_rgba(sz)
        # Use 32-bit DIB for classic small sizes (max Win32/tray compatibility) and PNG for hi-res
        payload = encode_ico_dib(sz, rgba) if sz <= 64 else encode_png(sz, rgba)
        images.append((sz, payload))

    header = struct.pack('<HHH', 0, 1, len(images))
    dir_entries = bytearray()
    offset = 6 + 16 * len(images)
    for sz, payload in images:
        dim = 0 if sz >= 256 else sz
        dir_entries.extend(struct.pack(
            '<BBBBHHII',
            dim, dim, 0, 0, 1, 32, len(payload), offset
        ))
        offset += len(payload)

    out_dir = os.path.dirname(os.path.abspath(output_path))
    if out_dir:
        os.makedirs(out_dir, exist_ok=True)
    with open(output_path, 'wb') as f:
        f.write(header)
        f.write(dir_entries)
        for _, payload in images:
            f.write(payload)


def main():
    if len(sys.argv) < 2:
        default_out = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'AppIcon.ico')
        out_path = default_out
    else:
        out_path = sys.argv[1]
    generate_ico(out_path)
    print(f'Generated Windows icon: {os.path.abspath(out_path)}')


if __name__ == '__main__':
    main()
