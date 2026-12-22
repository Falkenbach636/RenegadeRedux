"""High-resolution effects atlas (e_master01) for the Renegade HD pack.

The game's particle effects all use one 512x512 atlas (e_master01: 8x8 cells of 64 px, the fire
animation in 4x4 cells of 128 px). The GAN upscaler of build_pack.py adds noise to soft effects, so
this builds the atlas at 4x (2048x2048) differently:

  * fire (4x4 frames 8-15, an 8-frame animation), explosion fireballs (8x8 frames 10, 11, 14, 15) and
    smoke puffs (8x8 frames 6, 7, 17, 18) are regenerated: new structure from domain-warped fractal
    noise (one 3D noise field over the 8 fire frames, rising with time, so the animation flows),
    shaped by the original cell's silhouette, then tone-mapped onto the original cell's colours
    (luminance quantiles -> the original's luminance, colour by luminance from the original), so
    palette, brightness and coverage stay what the effects were authored for;
  * every other cell is a smooth Lanczos upscale (flares, sparks, arcs, debris: no GAN noise).

Additive cells keep black where there is no fire (additive blending ignores alpha).

Called by make_hd.py (set SRC_DIR, OUT_DIR, TEXCONV first).
"""
import os, sys, subprocess, argparse
import numpy as np
from PIL import Image, ImageFilter

# set by make_hd.py: folder of the extracted original textures, output folder, texconv.exe
SRC_DIR = OUT_DIR = TEXCONV = None
CREATIONFLAGS = 0          # make_hd.py: no console windows, below-normal priority


def log(*a, **k):
    pass
SCALE = 4

# (grid rows, frame, kind)
FIRE = [(4, f, 'fire') for f in range(8, 16)]
EXPLOSIONS = [(8, f, 'explosion') for f in (10, 11, 14, 15)]
SMOKE = [(8, f, 'smoke') for f in (6, 7, 17, 18)]
ARCS = [(8, f, 'arc') for f in range(24, 30)]   # electric arcs (e_electric*, e_v-arc*): redrawn crisp


class Noise3:
    """Periodic value noise on a random lattice, trilinear with smoothstep weights."""

    def __init__(self, seed, size=64):
        self.size = size
        self.lattice = np.random.default_rng(seed).random((size, size, size)).astype(np.float32)

    def __call__(self, x, y, z):
        n = self.size
        xi, yi, zi = np.floor(x).astype(np.int64), np.floor(y).astype(np.int64), np.floor(z).astype(np.int64)
        fx, fy, fz = x - xi, y - yi, z - zi
        fx, fy, fz = fx * fx * (3 - 2 * fx), fy * fy * (3 - 2 * fy), fz * fz * (3 - 2 * fz)
        L = self.lattice
        def g(dx, dy, dz):
            return L[(xi + dx) % n, (yi + dy) % n, (zi + dz) % n]
        c00 = g(0, 0, 0) * (1 - fx) + g(1, 0, 0) * fx
        c10 = g(0, 1, 0) * (1 - fx) + g(1, 1, 0) * fx
        c01 = g(0, 0, 1) * (1 - fx) + g(1, 0, 1) * fx
        c11 = g(0, 1, 1) * (1 - fx) + g(1, 1, 1) * fx
        c0 = c00 * (1 - fy) + c10 * fy
        c1 = c01 * (1 - fy) + c11 * fy
        return (c0 * (1 - fz) + c1 * fz).astype(np.float32)


def fbm(noise, x, y, z, octaves=5, lacunarity=2.03, gain=0.5):
    total = np.zeros_like(x, dtype=np.float32)
    amp, norm = 1.0, 0.0
    for o in range(octaves):
        total += amp * noise(x, y, z + o * 7.31)
        norm += amp
        amp *= gain
        x, y, z = x * lacunarity + 3.7, y * lacunarity - 1.9, z * lacunarity + 0.6
    return total / norm


def smoothstep(e0, e1, x):
    t = np.clip((x - e0) / (e1 - e0), 0.0, 1.0)
    return t * t * (3 - 2 * t)


def tone_map(structure, inside, src_rgb, src_lum, src_mask):
    """Map the new structure's values (inside the new silhouette) onto the original cell's luminance
    distribution and its colour-by-luminance relationship."""
    out = np.zeros(structure.shape + (3,), np.float32)
    sel = src_mask > 0.05
    if sel.sum() < 8 or inside.sum() < 8:
        return out
    lum_o = np.sort(src_lum[sel])
    # colour per luminance bin of the original
    bins = 32
    edges = np.quantile(src_lum[sel], np.linspace(0, 1, bins + 1))
    idx = np.clip(np.searchsorted(edges, src_lum[sel], side='right') - 1, 0, bins - 1)
    colours = np.zeros((bins, 3), np.float32)
    for b in range(bins):
        m = idx == b
        colours[b] = src_rgb[sel][m].mean(axis=0) if m.any() else (colours[b - 1] if b else 0)
    # quantile of each new pixel within the new silhouette
    vals = structure[inside]
    order = np.argsort(np.argsort(vals))
    q = order / max(len(vals) - 1, 1)
    target_lum = lum_o[np.clip((q * (len(lum_o) - 1)).astype(int), 0, len(lum_o) - 1)]
    b = np.clip((q * bins).astype(int), 0, bins - 1)
    rgb = colours[b]
    lum_c = rgb @ np.array([0.299, 0.587, 0.114], np.float32)
    rgb = rgb * (target_lum / np.maximum(lum_c, 1e-4))[:, None]
    out[inside] = rgb
    return out


def blur(x, radius):
    """Separable Gaussian blur (wrap-around: the noise fields tile)."""
    r = max(int(radius * 3), 1)
    k = np.exp(-0.5 * (np.arange(-r, r + 1) / radius) ** 2).astype(np.float32)
    k /= k.sum()
    out = sum(w * np.roll(x, i - r, axis=0) for i, w in enumerate(k))
    return sum(w * np.roll(out, i - r, axis=1) for i, w in enumerate(k)).astype(np.float32)


def regenerate(cell_rgba, kind, size, noise, t, seed_offset):
    """Detail transfer: the original cell, upscaled (Lanczos + unsharp mask) so its shapes stay, with
    new fine structure (band-passed, domain-warped noise; flames stretched upward and scrolling with
    the animation) modulating brightness and eroding the soft edges."""
    src = Image.fromarray((cell_rgba * 255 + 0.5).astype(np.uint8), 'RGBA')
    up = src.resize((size, size), Image.LANCZOS).filter(ImageFilter.UnsharpMask(radius=size / 96, percent=60, threshold=0))
    up = np.asarray(up, np.float32) / 255.0
    rgb, a = up[..., :3].copy(), up[..., 3].copy()
    if kind == 'smoke':
        a = blur(a, size / 80)      # the 64 px original's alpha is almost binary: soft edges at 4x
    lum = rgb @ np.array([0.299, 0.587, 0.114], np.float32)
    additive = kind in ('fire', 'explosion')

    yy, xx = np.mgrid[0:size, 0:size].astype(np.float32) / size
    z = np.full_like(xx, seed_offset + t * 1.7)
    if kind == 'fire':
        wx = fbm(noise, xx * 3 + 11, yy * 2 + t * 1.2, z, 3)
        raw = fbm(noise, (xx + (wx - 0.5) * 0.15) * 22, (yy + t * 0.8) * 9, z + 2, 4)
        amp, edge = 0.75, 0.35
    elif kind == 'explosion':
        wx = fbm(noise, xx * 4 + 2, yy * 4, z, 3)
        raw = fbm(noise, (xx + (wx - 0.5) * 0.2) * 18, (yy - (wx - 0.5) * 0.2) * 18, z + 5, 4)
        amp, edge = 0.6, 0.3
    else:
        wx = fbm(noise, xx * 3 + 7, yy * 3 + 1, z, 3)
        raw = fbm(noise, (xx + (wx - 0.5) * 0.25) * 14, (yy + (wx - 0.5) * 0.2) * 14, z + 9, 4)
        amp, edge = 0.45, 0.4
    # band-pass: only the detail finer than the original's own resolution
    detail = raw - blur(raw, size / 64)
    detail /= max(detail.std(), 1e-4) * 3.0          # roughly -1..1
    if additive:
        core = np.clip(lum / max(lum.max(), 1e-3), 0, 1)
        # more detail at the soft edges than in the hot core, which stays bright
        k = amp * (1.0 - 0.5 * core)
        rgb *= np.clip(1.0 + k[..., None] * detail[..., None], 0.0, 2.0)
        # wispy edge: thin parts break up into tongues
        rgb *= smoothstep(0.0, 1.0, core * 4.0 + detail * edge * 2.0 - 0.1)[..., None] * 0.5 + 0.5 * (core > 0.25)[..., None]
        a = np.clip(a * np.clip(1.0 + detail * amp, 0.0, 2.0), 0, 1)
    else:
        rgb *= np.clip(1.0 + amp * 0.6 * detail[..., None], 0.0, 2.0)
        thin = 1.0 - np.clip(a * 1.5, 0, 1)
        a = np.clip(a * (1.0 + amp * detail) - thin * edge * np.maximum(-detail, 0.0), 0, 1)
    # keep the cell's mean brightness / opacity as authored
    for c in range(3):
        m0, m1 = up[..., c].mean(), rgb[..., c].mean()
        if m1 > 1e-4:
            rgb[..., c] *= m0 / m1
    if a.mean() > 1e-4:
        a *= up[..., 3].mean() / a.mean()
    return np.dstack([np.clip(rgb, 0, 1), np.clip(a, 0, 1)]).astype(np.float32)


def thin(mask):
    """Zhang-Suen thinning of a small binary image -> 1 px skeleton."""
    m = np.pad(mask.astype(np.uint8), 1)
    changed = True
    while changed:
        changed = False
        for step in (0, 1):
            P = [np.roll(np.roll(m, -dy, 0), -dx, 1) for dy, dx in
                 ((-1, 0), (-1, 1), (0, 1), (1, 1), (1, 0), (1, -1), (0, -1), (-1, -1))]  # P2..P9
            B = sum(P)
            A = sum(((P[i] == 0) & (P[(i + 1) % 8] == 1)).astype(np.uint8) for i in range(8))
            if step == 0:
                c = (P[0] * P[2] * P[4] == 0) & (P[2] * P[4] * P[6] == 0)
            else:
                c = (P[0] * P[2] * P[6] == 0) & (P[0] * P[4] * P[6] == 0)
            kill = (m == 1) & (B >= 2) & (B <= 6) & (A == 1) & c
            if kill.any():
                m[kill] = 0
                changed = True
    return m[1:-1, 1:-1].astype(bool)


def redraw_arc(cell_rgba, size, seed, threshold=0.33):
    """Electric arc cell: skeleton of the original's bright path, redrawn at full resolution as a crisp,
    jagged core with a two-layer glow in the original's core and halo colours (additive effect: black
    background, the cell's total light kept)."""
    from PIL import ImageDraw
    rng = np.random.default_rng(seed)
    n = cell_rgba.shape[0]
    scale = size / n
    rgb_o = cell_rgba[..., :3]
    lum = rgb_o @ np.array([0.299, 0.587, 0.114], np.float32)
    peak = max(lum.max(), 1e-3)
    skel = thin(lum >= threshold * peak)
    # brightness along the path: the original's local maximum
    pad = np.pad(lum, 1)
    local = np.max([pad[1 + dy:1 + dy + n, 1 + dx:1 + dx + n] for dy in (-1, 0, 1) for dx in (-1, 0, 1)], axis=0) / peak
    core_sel = lum > 0.8 * peak
    halo_sel = (lum > 0.08 * peak) & (lum < 0.4 * peak)
    core_col = rgb_o[core_sel].mean(axis=0) if core_sel.any() else np.ones(3, np.float32)
    halo_col = rgb_o[halo_sel].mean(axis=0) if halo_sel.any() else core_col
    core_col = core_col / max(core_col.max(), 1e-3)
    halo_col = halo_col / max(halo_col.max(), 1e-3)
    # jittered pixel centres (stable per pixel): a jagged path at the new resolution
    ss = 2                                   # supersampling for smooth line edges
    big = size * ss
    jitter = rng.uniform(-0.38, 0.38, (n, n, 2))
    def pt(y, x):
        return ((x + 0.5 + jitter[y, x, 0]) * scale * ss, (y + 0.5 + jitter[y, x, 1]) * scale * ss)
    canvas = Image.new('F', (big, big), 0.0)
    draw = ImageDraw.Draw(canvas)
    ys, xs = np.nonzero(skel)
    on = set(zip(ys.tolist(), xs.tolist()))
    width = max(int(round(scale * ss * 0.9)), 2)
    for y, x in on:
        v = float(local[y, x])
        for dy, dx in ((0, 1), (1, -1), (1, 0), (1, 1)):
            if (y + dy, x + dx) in on:
                # midpoint kink: lightning zig-zags between the pixel centres too
                (x0, y0), (x1, y1) = pt(y, x), pt(y + dy, x + dx)
                mx = (x0 + x1) / 2 + rng.uniform(-0.3, 0.3) * scale * ss
                my = (y0 + y1) / 2 + rng.uniform(-0.3, 0.3) * scale * ss
                draw.line([(x0, y0), (mx, my), (x1, y1)], fill=v, width=width, joint='curve')
        draw.ellipse([pt(y, x)[0] - width / 2, pt(y, x)[1] - width / 2, pt(y, x)[0] + width / 2, pt(y, x)[1] + width / 2], fill=v)
    core = np.asarray(canvas.resize((size, size), Image.BOX), np.float32)
    glow1 = blur(core, size / 48)
    glow2 = blur(core, size / 14)
    rgb = (core[..., None] * (0.6 * core_col + 0.4)          # white-hot centre
           + glow1[..., None] * halo_col * 2.0
           + glow2[..., None] * halo_col * 2.4)
    # the original's total light (additive): same brightness at a distance / in the small mips
    ref = Image.fromarray((cell_rgba * 255 + 0.5).astype(np.uint8), 'RGBA').resize((size, size), Image.LANCZOS)
    ref = np.asarray(ref, np.float32)[..., :3] / 255.0
    rgb *= ref.sum() / max(rgb.sum(), 1e-3)
    rgb = np.clip(rgb, 0, 1)
    return np.dstack([rgb, rgb.max(axis=2)]).astype(np.float32)


def build(preview=None):
    atlas = np.asarray(Image.open(os.path.join(SRC_DIR, 'e_master01.dds')).convert('RGBA')).astype(np.float32) / 255.0
    n_src = atlas.shape[0]
    size = n_src * SCALE
    # Base: smooth upscale of everything.
    out = np.asarray(Image.open(os.path.join(SRC_DIR, 'e_master01.dds')).convert('RGBA').resize((size, size), Image.LANCZOS)).astype(np.float32) / 255.0
    out = out.copy()
    noise = Noise3(1234)
    for rows, frame, kind in FIRE + EXPLOSIONS + SMOKE + ARCS:
        cell = n_src // rows
        cx, cy = (frame % rows) * cell, (frame // rows) * cell
        src_cell = atlas[cy:cy + cell, cx:cx + cell]
        if kind == 'fire':
            t = (frame - 8) / 8.0 * 2.0	# 8 frames over two noise periods of the flicker
        else:
            t = 0.0
        if kind == 'arc':
            new = redraw_arc(src_cell, cell * SCALE, seed=frame)
        else:
            new = regenerate(src_cell, kind, cell * SCALE, noise, t, seed_offset=frame * 3.1)
        out[cy * SCALE:(cy + cell) * SCALE, cx * SCALE:(cx + cell) * SCALE] = new
        log(f'{kind:9} {rows}x{rows} frame {frame:2}: cell {cell} px -> {cell * SCALE} px', flush=True)
    img = Image.fromarray((np.clip(out, 0, 1) * 255 + 0.5).astype(np.uint8), 'RGBA')
    os.makedirs(OUT_DIR, exist_ok=True)
    png = os.path.join(OUT_DIR, 'e_master01.png')
    img.save(png)
    if preview:
        bg = Image.new('RGBA', img.size, (40, 60, 90, 255))
        bg.alpha_composite(img)
        bg.convert('RGB').save(preview)
    subprocess.check_call([TEXCONV, '-nologo', '-y', '-dx9', '-f', 'BC3_UNORM', '-m', '0', '-if', 'FANT', '-o', OUT_DIR, '--', png],
                          stdout=subprocess.DEVNULL, creationflags=CREATIONFLAGS)
    return os.path.join(OUT_DIR, 'e_master01.dds')


def build_lightning_bolt():
    """LightningBolt (storm lightning in the sky): the bolt's cross-section, 64x1 in the game. A narrow
    white-hot core and a soft bluish falloff (256x32: textures wider than 8:1 are reshaped by the
    loader and come out black); the engine also draws the bolt 5x wider and dimmer with it
    as the glow."""
    u = np.linspace(-1, 1, 256, dtype=np.float32)
    core = np.exp(-(u / 0.16) ** 2)
    tail = 0.75 * np.exp(-np.abs(u) / 0.3) * (1 - u * u) ** 2
    rgb = core[:, None] * np.array([1.0, 1.0, 1.0]) + tail[:, None] * np.array([0.78, 0.86, 1.0])
    rgb = np.clip(rgb, 0, 1)
    img = np.repeat(rgb[None], 32, axis=0)   # 8:1 at most (the engine reshapes wider textures)
    png = os.path.join(OUT_DIR, 'lightningbolt.png')
    os.makedirs(OUT_DIR, exist_ok=True)
    Image.fromarray((img * 255 + 0.5).astype(np.uint8), 'RGB').save(png)
    subprocess.check_call([TEXCONV, '-nologo', '-y', '-dx9', '-f', 'BC1_UNORM', '-m', '0', '-o', OUT_DIR, '--', png],
                          stdout=subprocess.DEVNULL, creationflags=CREATIONFLAGS)
    return os.path.join(OUT_DIR, 'lightningbolt.dds')


def colour_lookup(src_rgb, bins=48):
    """Mean colour of the source per luminance quantile: f(luminance) -> rgb (keeps the palette)."""
    lum = src_rgb @ np.array([0.299, 0.587, 0.114], np.float32)
    flat_l, flat_c = lum.ravel(), src_rgb.reshape(-1, 3)
    order = np.argsort(flat_l)
    groups = np.array_split(order, bins)
    keys = np.array([flat_l[g].mean() for g in groups], np.float32)
    cols = np.array([flat_c[g].mean(axis=0) for g in groups], np.float32)
    def f(l):
        # colour chroma from the nearest bin, scaled to the requested luminance
        idx = np.clip(np.searchsorted(keys, l), 0, bins - 1)
        c = cols[idx]
        cl = c @ np.array([0.299, 0.587, 0.114], np.float32)
        return np.clip(c * (l / np.maximum(cl, 1e-4))[..., None], 0, 1)
    return f


def sample_bilinear(img, x, y):
    h, w = img.shape[:2]
    x = np.clip(x, 0, w - 1.001); y = np.clip(y, 0, h - 1.001)
    x0, y0 = np.floor(x).astype(int), np.floor(y).astype(int)
    fx, fy = (x - x0)[..., None], (y - y0)[..., None]
    a = img[y0, x0] * (1 - fx) + img[y0, x0 + 1] * fx
    b = img[y0 + 1, x0] * (1 - fx) + img[y0 + 1, x0 + 1] * fx
    return a * (1 - fy) + b * fy


def build_streak(src, size):
    """19_bmflare3: a horizontal light streak (ion cannon beams). H(x) x V(y) from the source, with a
    crisp core added to the cross-section."""
    rgb = src[..., :3]
    lum = rgb @ np.array([0.299, 0.587, 0.114], np.float32)
    n = lum.shape[0]
    cy = int(np.argmax(lum.max(axis=1)))
    H = lum.max(axis=0); H = H / max(H.max(), 1e-4)
    V = lum[:, int(np.argmax(lum[cy]))]; V = V / max(V.max(), 1e-4)
    t = (np.arange(size) + 0.5) / size * n - 0.5
    Hn = np.interp(t, np.arange(n), H)
    Vn = np.interp(t, np.arange(n), V)
    yc = (cy + 0.5) / n * size
    yy = np.arange(size) + 0.5
    core = np.exp(-((yy - yc) / (size / 220.0)) ** 2)
    Vn = np.clip(0.55 * core + 0.75 * Vn, 0, 1)
    l = np.outer(Vn, Hn ** 0.8) * lum.max()
    out = colour_lookup(rgb)(l.astype(np.float32))
    # the hot centre: towards white
    w = np.clip(np.outer(core, Hn) * 1.2 - 0.2, 0, 1)[..., None]
    out = out * (1 - w * 0.6) + w * 0.6 * np.clip(out.max(axis=2, keepdims=True) * 1.1, 0, 1)
    return np.dstack([out, out.max(axis=2)]).astype(np.float32)


def build_starburst(src, size, seed):
    """19_bmflare1/2: starburst flares (ion cannon strike). Resampled in polar coordinates, the rays
    sharpened along the angle and fine thin rays added, colour by luminance from the source."""
    rng = np.random.default_rng(seed)
    rgb = src[..., :3]
    n = rgb.shape[0]
    lum = rgb @ np.array([0.299, 0.587, 0.114], np.float32)
    up = np.asarray(Image.fromarray((lum / max(lum.max(), 1e-4) * 255).astype(np.uint8)).resize((n * 4, n * 4), Image.BICUBIC), np.float32) / 255.0
    m = up.shape[0]
    R, T = 256, 2048
    RMAX = 1.42                                   # out to the corners
    rr = np.linspace(0, RMAX, R, dtype=np.float32)[:, None]
    tt = np.linspace(0, 2 * np.pi, T, endpoint=False, dtype=np.float32)[None, :]
    cx = cy = (m - 1) / 2.0
    P = sample_bilinear(up[..., None], cx + np.cos(tt) * rr * cx, cy + np.sin(tt) * rr * cy)[..., 0]
    # sharpen along the angle (rays crisper), more at larger radius where they were blurred most
    blurred = sum(np.roll(P, k, axis=1) * w for k, w in zip(range(-6, 7), np.exp(-0.5 * (np.arange(-6, 7) / 3.0) ** 2) / np.exp(-0.5 * (np.arange(-6, 7) / 3.0) ** 2).sum()))
    P = np.clip(P + (P - blurred) * (1.0 + 1.5 * np.minimum(rr, 1.0)), 0, None)
    # fine rays: thin, random angle, fading outward
    fine = np.zeros(T, np.float32)
    for _ in range(90):
        c = rng.integers(0, T); wdt = rng.uniform(0.6, 2.0); amp = rng.uniform(0.2, 0.7)
        d = np.minimum(np.abs(np.arange(T) - c), T - np.abs(np.arange(T) - c))
        fine += amp * np.exp(-(d / wdt) ** 2)
    radial = P.mean(axis=1, keepdims=True)
    P = P + fine[None, :] * radial * 0.8 * (rr > 0.03)
    # back to the square
    yy, xx = np.mgrid[0:size, 0:size].astype(np.float32)
    dx, dy = (xx + 0.5) / size * 2 - 1, (yy + 0.5) / size * 2 - 1
    r = np.hypot(dx, dy)
    th = np.mod(np.arctan2(dy, dx), 2 * np.pi)
    v = sample_bilinear(np.concatenate([P, P[:, :1]], axis=1)[..., None], th / (2 * np.pi) * T, r / RMAX * (R - 1))[..., 0]
    v = v * lum.max()
    out = colour_lookup(rgb)(np.clip(v, 0, 1).astype(np.float32))
    # keep the source's total light
    ref = np.asarray(Image.fromarray((src * 255).astype(np.uint8), 'RGBA').resize((size, size), Image.LANCZOS), np.float32)[..., :3] / 255
    out = np.clip(out * ref.sum() / max(out.sum(), 1e-3), 0, 1)
    return np.dstack([out, out.max(axis=2)]).astype(np.float32)


def build_ion_flares():
    outputs = []
    for name, kind in (('19_bmflare1', 'star'), ('19_bmflare2', 'star'), ('19_bmflare3', 'streak')):
        src = np.asarray(Image.open(os.path.join(SRC_DIR, name + '.dds')).convert('RGBA'), np.float32) / 255.0
        size = src.shape[0] * 4
        img = build_streak(src, size) if kind == 'streak' else build_starburst(src, size, seed=len(outputs) + 7)
        png = os.path.join(OUT_DIR, name + '.png')
        Image.fromarray((np.clip(img, 0, 1) * 255 + 0.5).astype(np.uint8), 'RGBA').save(png)
        subprocess.check_call([TEXCONV, '-nologo', '-y', '-dx9', '-f', 'BC3_UNORM', '-m', '0', '-o', OUT_DIR, '--', png], stdout=subprocess.DEVNULL, creationflags=CREATIONFLAGS)
        outputs.append(os.path.join(OUT_DIR, name + '.dds'))
        log(name, kind, size, flush=True)
    return outputs


# Every other effect texture (from fx_inventory.py: emitter textures, additive / screen meshes, beams,
# lens flares), by the method that suits it. Screens, holograms and panels among the additive meshes are
# texture art and keep the HD pack's upscale.
FX_METHODS = {
    'star': ['18_lampflare2', '19_muzzflsh_8', '19_rlflare', 'atr_flar0001', 'flar0003', 'flrb0003',
             'v_flare_head', 'w_bluflare', 'w_bluflash', 'w_elecflare', 'w_muzzleflash1', 'w_smmuzzleflash_1',
             'w_smmuzzleflash_3', 'w_whtlight1', 'l05_halo'],
    'fire': ['19_muzzflsh_5', '20big_flash1', '20big_flash2', 'muzzleball2', 'muzzleball3', 'muzzletest2a',
             'w_smmuzzleflash_2', 'expl-lg01'],
    'smoke': ['muzzle_smoke', 'muzzlesmoke', 'mzle_smoke_yel', 'mzle_smokeballl'],
    'lines': ['e_beam_noise', 'rep^arclight'],
    'soft': ['08spotlite', '19_flareft', '19_tracerbullet', 'band', 'e_beam_1', 'e_beam_2', 'e_beam_3',
             'e_beam_noise_1', 'ion_beam1', 'gvolume2', 'l11_volume', 'ob_light', 'p_glow', 'pwr_runninglight',
             'ref_flicker', 'ref_neon', 'shine_o', 'shine_y', 'w_blubeam', 'w_redbeam', 'w_torch',
             'wep_gdi_runlight', 'blue_triple', 'blue_single', 'beam_texture2', 'green_bloby', 'sundazzle',
             'sunhalo', 'sunlensflare', 'nukegrad1', 'nukefire1', 'ceilcamlite', 'ceilcamlite_red', 'exst0001',
             'v_gdi_orcaflame', '19_dust', 'ref_dust', 'pu0605', 'ion_clouds1', 'prtcls', 'smoke01', 'w_elec1'],
}


def flash_detail(src, size, noise, seed_offset):
    """Muzzle flashes and fireballs: the smooth upscale with fine flame structure only in the mid-tones
    (the white-hot core stays smooth, the soft halo stays), each channel's mean kept."""
    up = build_soft(src, size, size)
    rgb = up[..., :3].copy()
    lum = rgb @ np.array([0.299, 0.587, 0.114], np.float32)
    yy, xx = np.mgrid[0:size, 0:size].astype(np.float32) / size
    z = np.full_like(xx, seed_offset)
    wx = fbm(noise, xx * 4 + 2, yy * 4, z, 3)
    raw = fbm(noise, (xx + (wx - 0.5) * 0.2) * 20, (yy - (wx - 0.5) * 0.2) * 20, z + 5, 4)
    detail = raw - blur(raw, size / 64)
    detail /= max(detail.std(), 1e-4) * 3.0
    mid = np.clip(4.0 * lum * (1.0 - lum), 0, 1)
    rgb *= np.clip(1.0 + 0.55 * mid[..., None] * detail[..., None], 0, 2)
    for c in range(3):
        m0, m1 = up[..., c].mean(), rgb[..., c].mean()
        if m1 > 1e-4:
            rgb[..., c] *= m0 / m1
    return np.dstack([np.clip(rgb, 0, 1), up[..., 3]]).astype(np.float32)


def build_soft(src, size_w, size_h):
    img = Image.fromarray((np.clip(src, 0, 1) * 255 + 0.5).astype(np.uint8), 'RGBA').resize((size_w, size_h), Image.LANCZOS)
    img = img.filter(ImageFilter.UnsharpMask(radius=max(size_w, size_h) / 160, percent=35, threshold=2))
    return np.asarray(img, np.float32) / 255.0


def build_all_fx(wanted=None):
    outputs = []
    noise = Noise3(4321)
    src_dir = SRC_DIR
    files = {os.path.splitext(f)[0].lower(): f for f in sorted(os.listdir(src_dir))}
    for method, names in FX_METHODS.items():
        for i, name in enumerate(names):
            if wanted is not None and name not in wanted:
                continue
            if name not in files:
                log('fx: no source for', name); continue
            src = np.asarray(Image.open(os.path.join(src_dir, files[name])).convert('RGBA'), np.float32) / 255.0
            h, w = src.shape[:2]
            scale = SCALE if max(w, h) <= 256 else 2
            W, H = w * scale, h * scale
            alpha_up = build_soft(src, W, H)[..., 3]
            if method == 'star' and w == h:
                img = build_starburst(src, W, seed=100 + i)
                img[..., 3] = np.maximum(alpha_up, img[..., 3] * (src[..., 3].min() < 0.99))
                if src[..., 3].min() >= 0.99:
                    img[..., 3] = 1.0
            elif method == 'fire' and w == h:
                img = flash_detail(src, W, noise, seed_offset=i * 5.3)
            elif method == 'smoke' and w == h:
                img = regenerate(src, 'smoke', W, noise, 0.0, seed_offset=i * 7.1)
            elif method == 'lines' and w == h:
                img = redraw_arc(src, W, seed=200 + i, threshold=0.2)
                img[..., 3] = np.maximum(alpha_up, img[..., 3]) if src[..., 3].min() < 0.99 else 1.0
            else:
                img = build_soft(src, W, H)
            png = os.path.join(OUT_DIR, name + '.png')
            Image.fromarray((np.clip(img, 0, 1) * 255 + 0.5).astype(np.uint8), 'RGBA').save(png)
            subprocess.check_call([TEXCONV, '-nologo', '-y', '-dx9', '-f', 'BC3_UNORM', '-m', '0', '-o', OUT_DIR, '--', png],
                                  stdout=subprocess.DEVNULL, creationflags=CREATIONFLAGS)
            outputs.append(os.path.join(OUT_DIR, name + '.dds'))
            log(f'{method:6} {name:20} {w}x{h} -> {W}x{H}', flush=True)
    return outputs


