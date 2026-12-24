"""Smaller levels (mipmaps) of the HD textures that have an alpha channel.

texconv averages colours weighted by alpha, and where alpha is 0 the colour becomes black. On leaves nobody sees that, but
on solid surfaces the game uses alpha for other things (shine, glow), and they got black patches at a distance. So the
levels are made here; texconv only compresses them.

save()                        writes a picture with all its levels as an uncompressed DDS, the input for compress()
repair_make(), repair_put()   make the levels of a finished texture again from its own largest level, which stays as it is
"""
import os, struct, subprocess
import numpy as np

EPS = 1e-6
ALPHA_REF = 0.5         # the game's alpha test on cutouts


def level_count(w, h):
    return max(w, h).bit_length()


# ---------------------------------------------------------------- making the levels

def halve(a):
    """Sums of 2x2 texels (2x1 or 1x2 at the thin end), and how many texels went into each."""
    h, w = a.shape[:2]
    n = 1
    if h > 1:
        a = a[:h // 2 * 2]
        a = a[0::2] + a[1::2]
        n *= 2
    if w > 1:
        a = a[:, :w // 2 * 2]
        a = a[:, 0::2] + a[:, 1::2]
        n *= 2
    return a, n


def keep_coverage(alpha, share):
    """alpha scaled so that the share of texels above ALPHA_REF is that of the largest level."""
    if share <= 0 or share >= 1:
        return alpha
    lo, hi = 0.0, 4.0
    for _ in range(12):
        k = (lo + hi) / 2
        if np.count_nonzero(alpha * k > ALPHA_REF) / alpha.size < share:
            lo = k
        else:
            hi = k
    return np.minimum(alpha * hi, 1)


def levels(img, count, cutout):
    """The levels 1 .. count-1 of an RGBA picture (uint8)."""
    f = img.astype(np.float32) / 255
    rgb, a = f[..., :3], f[..., 3]
    share = np.count_nonzero(a > ALPHA_REF) / a.size
    out = []
    for _ in range(1, count):
        plain, n = halve(rgb)
        weighted, _n = halve(rgb * a[..., None])
        s, _n = halve(a)
        a = s / n
        rgb = np.where((s > EPS)[..., None], weighted / np.maximum(s, EPS)[..., None], plain / n)
        alpha = keep_coverage(a, share) if cutout else a
        out.append((np.clip(np.dstack([rgb, alpha]), 0, 1) * 255 + 0.5).astype(np.uint8))
    return out


def is_cutout(alpha):
    """A finished cutout has only 0 and 255 (a few values between when it was made smaller)."""
    return alpha.min() < 128 and np.count_nonzero((alpha > 12) & (alpha < 243)) / alpha.size < 0.04


# ---------------------------------------------------------------- DDS files

def write_uncompressed(path, pictures):
    h, w = pictures[0].shape[:2]
    head = struct.pack('<4s7I44x8I5I', b'DDS ', 124, 0x2100F, h, w, w * 4, 0, len(pictures),
                       32, 0x41, 0, 32, 0xFF0000, 0xFF00, 0xFF, 0xFF000000, 0x401008, 0, 0, 0, 0)
    with open(path, 'wb') as f:
        f.write(head)
        for p in pictures:
            f.write(p[..., [2, 1, 0, 3]].tobytes())


def save(path, img, cutout):
    """img (RGBA, uint8) and its levels for compress(); returns how many levels that are."""
    n = level_count(img.shape[1], img.shape[0])
    write_uncompressed(path, [img] + levels(img, n, cutout))
    return n


def compress(texconv, files, out_dir, count, flags=0):
    """BC3; -m <count> makes texconv keep the levels that are in the files."""
    r = subprocess.run([texconv, '-nologo', '-y', '-dx9', '-f', 'BC3_UNORM', '-m', str(count), '-o', out_dir, '--'] + files,
                       stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, creationflags=flags)
    if r.returncode:
        raise RuntimeError('texconv failed: ' + r.stderr.decode('latin-1', 'replace')[-500:])


def read_dds(path):
    """(whole file, format, [(width, height, offset, size)] of the levels), or None for anything but DXT1 / DXT5."""
    with open(path, 'rb') as f:
        b = f.read()
    if len(b) < 128 or b[:4] != b'DDS ' or b[84:88] not in (b'DXT1', b'DXT5'):
        return None
    h, w = struct.unpack_from('<2I', b, 12)
    count, block = max(1, struct.unpack_from('<I', b, 28)[0]), 8 if b[84:88] == b'DXT1' else 16
    off, lv = 128, []
    for i in range(count):
        lw, lh = max(1, w >> i), max(1, h >> i)
        size = (lw + 3) // 4 * ((lh + 3) // 4) * block
        lv.append((lw, lh, off, size))
        off += size
    return (b, b[84:88], lv) if off == len(b) else None


def decode(b, fmt, level):
    """One level as RGBA (uint8)."""
    w, h, off, size = level
    color = [('c0', '<u2'), ('c1', '<u2'), ('ci', '<u4')]
    d = np.frombuffer(b, np.dtype(color if fmt == b'DXT1' else [('a0', 'u1'), ('a1', 'u1'), ('ai', 'u1', 6)] + color),
                      offset=off, count=size // (8 if fmt == b'DXT1' else 16))
    n = len(d)
    e = []
    for c in (d['c0'].astype(np.int32), d['c1'].astype(np.int32)):
        r, g, bl = c >> 11, c >> 5 & 63, c & 31
        e.append(np.stack([r << 3 | r >> 2, g << 2 | g >> 4, bl << 3 | bl >> 2], -1))
    pal = np.zeros((n, 4, 4), np.uint8)
    pal[..., 3] = 255
    three = (d['c0'] <= d['c1'])[:, None] if fmt == b'DXT1' else np.zeros((n, 1), bool)
    pal[:, 0, :3], pal[:, 1, :3] = e
    pal[:, 2, :3] = np.where(three, (e[0] + e[1]) // 2, (2 * e[0] + e[1]) // 3)
    pal[:, 3, :3] = np.where(three, 0, (e[0] + 2 * e[1]) // 3)
    if fmt == b'DXT1':
        pal[:, 3, 3] = np.where(three[:, 0], 0, 255)
    idx = d['ci'][:, None] >> (2 * np.arange(16, dtype=np.uint32)) & 3
    px = pal[np.arange(n)[:, None], idx]
    if fmt == b'DXT5':
        a0, a1 = d['a0'].astype(np.int32)[:, None], d['a1'].astype(np.int32)[:, None]
        k = np.arange(1, 7)
        eight = ((7 - k) * a0 + k * a1) // 7
        k = np.arange(1, 5)
        six = np.hstack([((5 - k) * a0 + k * a1) // 5, np.zeros((n, 1), np.int32), np.full((n, 1), 255, np.int32)])
        apal = np.hstack([a0, a1, np.where(a0 > a1, eight, six)]).astype(np.uint8)
        bits = (d['ai'].astype(np.uint64) << (8 * np.arange(6, dtype=np.uint64))).sum(1)
        ai = (bits[:, None] >> (3 * np.arange(16, dtype=np.uint64)) & 7).astype(np.int64)
        px[..., 3] = apal[np.arange(n)[:, None], ai]
    bw, bh = (w + 3) // 4, (h + 3) // 4
    return px.reshape(bh, bw, 4, 4, 4).transpose(0, 2, 1, 3, 4).reshape(bh * 4, bw * 4, 4)[:h, :w]


# ---------------------------------------------------------------- repair of finished textures

def repair_make(path, work, cutout):
    """Writes the new smaller levels to work/<name>.dds (uncompressed); returns how many, 0 = nothing to do."""
    r = read_dds(path)
    if r is None or r[1] != b'DXT5' or len(r[2]) < 2:
        return 0
    b, fmt, lv = r
    img = decode(b, fmt, lv[0])
    if img[..., 3].min() == 255:
        return 0
    write_uncompressed(os.path.join(work, os.path.basename(path)),
                       levels(img, len(lv), is_cutout(img[..., 3]) if cutout is None else cutout))
    return len(lv) - 1


def repair_put(path, made):
    """Puts the compressed levels of <made> behind the untouched first part of the texture, in one step."""
    b, fmt, lv = read_dds(path)
    m = read_dds(made)
    if m is None or m[1] != fmt or [l[:2] for l in m[2]] != [l[:2] for l in lv[1:]]:
        raise RuntimeError('unexpected levels in ' + made)
    with open(made, 'wb') as f:
        f.write(b[:lv[1][2]] + m[0][128:])
    os.replace(made, path)
