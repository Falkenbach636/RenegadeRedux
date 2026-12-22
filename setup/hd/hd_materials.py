"""Generate per-texture material maps (roughness / metalness / AO) for the Vulkan ray tracer.

No artist data exists for Renegade, so the maps are estimated:
  roughness : name category gives a range [smooth, rough]; within it, each pixel is placed by how
              much local high-frequency detail and luminance variance it has (busy = rough).
              Unknown names stay rough (about 0.9), so nothing turns into a mirror.
  metalness : name category gives a base; pixels that are unsaturated, bright and smooth keep it,
              saturated / dark / busy pixels (paint, rust, grime) lose it. Unknown names can reach
              at most UNKNOWN_METAL_MAX, and only on clearly metal-looking pixels.
  ao        : cavity from a height field derived from luminance (the same idea as the engine's
              generated bump maps): pixels darker than their surroundings are treated as recessed.

Called by make_hd.py: analyse() + write_png() per texture (the HD replacement at full resolution, or the
original texture), materials.txt / materials.json written by make_hd.py.

Output (Data/HD/materials/):
  <stem>_mat.png   RGBA8, R = roughness, G = metalness, B = AO, A = 255; at most MAX_SIZE px
  materials.txt    one tab-separated line per texture: stem, roughness, metalness, ao, category, the
                   averages over its opaque pixels (what the engine's per-instance RT material uses)
  materials.json   the same plus source, size and pixel statistics

"""
import argparse, json, os, sys
import numpy as np
from PIL import Image

MAX_SIZE = 256
ANALYSIS_SIZE = 512          # textures are analysed at most this large (detail scale stays comparable)
UNKNOWN_METAL_MAX = 0.25

UI_PREFIXES = ('hud_', 'hd_', 'if_', 'pog_', 'loadscreen', 'map_', 'mapicons', 'cursor', 'mul_',
               'i_', 'font', 'button', 'dialog', 'x00_', 'ren_', 'mp_', 'o_emoticons', 'gdilogo',
               'nodlogo', 'nod_logolock', 'credits', 'menu', 'scr_', 'title')

# (category, words, roughness range (smooth end, rough end), metal base). First match wins, so
# rough "damage" words come before shiny ones (metal_nod_symbol_rust is rust, not metal).
CATEGORIES = [
    ('rust',     ('rust', 'dmg', 'damage', 'burn', 'scorch', 'rubble', 'debris'),   (0.80, 1.00), 0.15),
    ('dirt',     ('dirt', 'drt', 'mud', 'sand', 'earth', 'terra', 'dust', 'ground', 'gravel'), (0.88, 1.00), 0.0),
    ('grass',    ('grass', 'gras', 'bush', 'tree', 'leaf', 'leav', 'foliage', 'plant', 'palm', 'fern', 'moss'), (0.85, 0.98), 0.0),
    ('rock',     ('rock', 'stone', 'cliff', 'boulder', 'brick', 'cave', 'mount', 'mtn'), (0.75, 0.95), 0.0),
    ('concrete', ('conc', 'cement', 'asphalt', 'road', 'sidewalk', 'pave', 'plaster', 'wall'), (0.75, 0.95), 0.0),
    ('fabric',   ('cloth', 'fabric', 'carpet', 'rug', 'flag', 'tent', 'canvas', 'sandbag', 'uniform', 'bed'), (0.85, 1.00), 0.0),
    ('wood',     ('wood', 'plank', 'crate', 'barrel_w', 'log', 'bark', 'board', 'fence'), (0.65, 0.92), 0.0),
    ('skin',     ('skin', 'face', 'head', 'hand', 'arm_', 'teeth', 'eye', 'hair'), (0.50, 0.75), 0.0),
    ('water',    ('water', 'wtr', 'ocean', 'sea_', 'river', 'lake', 'pool'), (0.05, 0.15), 0.0),
    ('glass',    ('glass', 'glas', 'windw', 'window', 'windo'), (0.05, 0.20), 0.0),
    ('metal',    ('metal', 'metl', 'mtl', 'steel', 'chrome', 'alum', 'iron', 'pipe', 'plate', 'tank', 'girder', 'grate', 'rail', 'duct'), (0.30, 0.65), 0.85),
    ('polished', ('tile', 'flr', 'flor', 'floor', 'marble', 'polish', 'ceramic', 'porcelain'), (0.35, 0.65), 0.0),
    ('plastic',  ('plastic', 'rubber', 'tire', 'tyre', 'console', 'panel', 'computer', 'comp_'), (0.45, 0.80), 0.0),
]
UNKNOWN = ('unknown', (0.80, 0.97), 0.0)
# grate / grill metal is perforated: keep it rougher
ROUGH_METAL_WORDS = ('grate', 'grill', 'mesh', 'diamond', 'tread')


def classify_name(stem):
    for cat, words, rng, metal in CATEGORIES:
        if any(w in stem for w in words):
            if cat == 'metal' and any(w in stem for w in ROUGH_METAL_WORDS):
                return cat, (0.50, 0.80), 0.7
            return cat, rng, metal
    return UNKNOWN


def box_blur(a, r):
    """Box blur with wrap-around (most world textures tile), radius r, via an integral image."""
    if r < 1:
        return a.copy()
    p = np.pad(a, r + 1, mode='wrap').astype(np.float64)
    c = p.cumsum(0).cumsum(1)
    k = 2 * r + 1
    h, w = a.shape
    s = (c[k:k + h, k:k + w] - c[0:h, k:k + w] - c[k:k + h, 0:w] + c[0:h, 0:w])
    return (s / (k * k)).astype(np.float32)


def blur(a, r):
    # three box passes ~ gaussian
    for _ in range(3):
        a = box_blur(a, r)
    return a


def load(path):
    im = Image.open(path)
    im.load()
    return im.convert('RGBA')


def analyse(im, stem):
    w, h = im.size
    scale = min(1.0, ANALYSIS_SIZE / max(w, h))
    if scale < 1.0:
        im = im.resize((max(4, round(w * scale)), max(4, round(h * scale))), Image.LANCZOS)
    a = np.asarray(im).astype(np.float32) / 255.0
    rgb, alpha = a[..., :3], a[..., 3]
    lum = rgb @ np.array([0.2126, 0.7152, 0.0722], np.float32)
    mx, mn = rgb.max(-1), rgb.min(-1)
    sat = np.where(mx > 1e-3, (mx - mn) / np.maximum(mx, 1e-3), 0.0)
    # detail scale is relative to texture size (an HD 2048 and an original 128 should agree)
    n = max(lum.shape)
    r1 = max(1, n // 256)
    r2 = max(2, n // 64)
    # high-frequency detail: |lum - blur(lum)| averaged locally
    hf = blur(np.abs(lum - blur(lum, r1)), r1)
    # local luminance variance (std) over a larger window
    m = blur(lum, r2)
    var = np.sqrt(np.maximum(blur(lum * lum, r2) - m * m, 0.0))
    # busy-ness 0..1 (thresholds picked so a clean painted panel ~0.1, gravel/grass ~0.8+)
    busy = np.clip(0.5 * np.clip(hf / 0.05, 0, 1) + 0.5 * np.clip(var / 0.12, 0, 1), 0, 1)
    smooth = 1.0 - busy

    cat, (lo, hi), metal_base = classify_name(stem)
    rough = hi - (hi - lo) * smooth
    # very dark texels read as grime/shadowed cavities: a bit rougher
    rough = np.clip(rough + 0.08 * np.clip(0.15 - lum, 0, 0.15) / 0.15, 0.02, 1.0)

    # metal-looking pixels: unsaturated, mid-bright, smooth
    look = (np.clip(1.0 - sat / 0.35, 0, 1) * np.clip((lum - 0.15) / 0.35, 0, 1) * np.clip((smooth - 0.3) / 0.5, 0, 1))
    if metal_base > 0:
        # metal category: keep the base on metal-looking texels, paint / rust lose most of it
        metal = metal_base * (0.25 + 0.75 * look)
        # rust tint (orange-brown, saturated) is not metallic
        rust = (rgb[..., 0] > rgb[..., 1] * 1.15) & (rgb[..., 1] > rgb[..., 2] * 1.1) & (sat > 0.3)
        metal = np.where(rust, metal * 0.2, metal)
        rough = np.where(rust, np.maximum(rough, 0.85), rough)
    elif cat == 'unknown':
        # only clearly specular-looking texels, and only a little
        strong = np.clip((look - 0.6) / 0.4, 0, 1)
        metal = UNKNOWN_METAL_MAX * strong
        rough = rough - 0.15 * strong      # never below ~0.65 for unknown names
    else:
        metal = np.zeros_like(lum)

    # AO / cavity from a luminance height field (wide minus narrow blur)
    height = blur(lum, r1)
    cavity = blur(lum, r2 * 2) - height
    ao = np.clip(1.0 - 2.5 * np.maximum(cavity, 0.0), 0.4, 1.0)

    rough = np.clip(rough, 0.0, 1.0)
    metal = np.clip(metal, 0.0, 1.0)
    mask = alpha > 0.5
    if mask.sum() < 16:
        mask = np.ones_like(mask)
    stats = {
        'category': cat,
        'roughness': float(rough[mask].mean()),
        'metalness': float(metal[mask].mean()),
        'ao': float(ao[mask].mean()),
        'busy': float(busy[mask].mean()),
        'opaque': float(mask.mean()),
    }
    out = np.stack([rough, metal, ao, np.ones_like(rough)], -1)
    return out, stats


def write_png(arr, size, path):
    h, w = arr.shape[:2]
    scale = min(1.0, size / max(w, h))
    img = Image.fromarray(np.clip(arr * 255 + 0.5, 0, 255).astype(np.uint8), 'RGBA')
    if scale < 1.0:
        img = img.resize((max(1, round(w * scale)), max(1, round(h * scale))), Image.BOX)
    img.save(path, optimize=True)
    return img.size
