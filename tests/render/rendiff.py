#!/usr/bin/env python3
"""Compare two render-capture folders (baseline vs candidate) produced by
`renegade --capture-map ... --capture-out <dir>`.

For every <view>.tga present in the baseline it reports:
  * mean absolute error (0-255 scale, averaged over RGB)
  * percentage of pixels whose largest channel difference exceeds --pixel-threshold
  * PSNR in dB
and writes into --out:
  * <view>_base.png, <view>_cand.png  (viewable copies)
  * <view>_diff.png                     (heatmap, black = identical, red/yellow = different)
  * report.md                           (table + overall PASS/FAIL)

A view passes when mean error <= --max-mean and changed pixels <= --max-changed-pct.
Exit code: 0 all pass, 1 any fail/missing, 2 usage error.

Pure standard library (no Pillow/numpy) so it runs on any Python 3.8+.
"""
from __future__ import annotations

import argparse
import math
import struct
import sys
import zlib
from pathlib import Path


def read_tga(path: Path) -> tuple[int, int, bytes]:
    """Return (width, height, rgb bytes top-down) for an uncompressed 24/32-bit TGA."""
    data = path.read_bytes()
    id_len, cmap_type, img_type = data[0], data[1], data[2]
    if cmap_type != 0 or img_type != 2:
        raise ValueError(f"{path}: only uncompressed true-color TGA is supported (type {img_type})")
    width, height = struct.unpack_from("<HH", data, 12)
    bpp, descriptor = data[16], data[17]
    if bpp not in (24, 32):
        raise ValueError(f"{path}: unsupported bit depth {bpp}")
    step = bpp // 8
    offset = 18 + id_len
    row_bytes = width * step
    top_down = bool(descriptor & 0x20)
    out = bytearray(width * height * 3)
    for y in range(height):
        src_y = y if top_down else height - 1 - y
        row = data[offset + src_y * row_bytes: offset + (src_y + 1) * row_bytes]
        # BGR(A) -> RGB
        out[y * width * 3 + 0: (y + 1) * width * 3: 3] = row[2::step]
        out[y * width * 3 + 1: (y + 1) * width * 3: 3] = row[1::step]
        out[y * width * 3 + 2: (y + 1) * width * 3: 3] = row[0::step]
    return width, height, bytes(out)


def write_png(path: Path, width: int, height: int, rgb: bytes) -> None:
    raw = bytearray()
    stride = width * 3
    for y in range(height):
        raw.append(0)
        raw += rgb[y * stride:(y + 1) * stride]

    def chunk(tag: bytes, payload: bytes) -> bytes:
        return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", zlib.crc32(tag + payload) & 0xFFFFFFFF)

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(bytes(raw), 6))
    png += chunk(b"IEND", b"")
    path.write_bytes(png)


def heat(v: int) -> tuple[int, int, int]:
    """0..255 difference -> black..red..yellow..white, boosted so small diffs are visible."""
    if v == 0:
        return (0, 0, 0)
    t = min(1.0, math.sqrt(v / 255.0) * 1.6)
    r = int(255 * min(1.0, t * 2.0))
    g = int(255 * max(0.0, min(1.0, t * 2.0 - 1.0)))
    b = int(255 * max(0.0, t * 3.0 - 2.0))
    return (r, g, b)


HEAT_LUT = [heat(i) for i in range(256)]


def compare(base: bytes, cand: bytes, width: int, height: int, threshold: int):
    n = width * height
    abs_sum = 0
    sq_sum = 0
    changed = 0
    heatmap = bytearray(n * 3)
    for i in range(n):
        j = i * 3
        d0 = abs(base[j] - cand[j])
        d1 = abs(base[j + 1] - cand[j + 1])
        d2 = abs(base[j + 2] - cand[j + 2])
        abs_sum += d0 + d1 + d2
        sq_sum += d0 * d0 + d1 * d1 + d2 * d2
        m = d0 if d0 > d1 else d1
        if d2 > m:
            m = d2
        if m > threshold:
            changed += 1
        heatmap[j:j + 3] = bytes(HEAT_LUT[m])
    mean = abs_sum / (n * 3)
    mse = sq_sum / (n * 3)
    psnr = float("inf") if mse == 0 else 10.0 * math.log10(255.0 * 255.0 / mse)
    return mean, 100.0 * changed / n, psnr, bytes(heatmap)


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("baseline", type=Path)
    ap.add_argument("candidate", type=Path)
    ap.add_argument("--out", type=Path, default=None, help="report folder (default: <candidate>/diff)")
    ap.add_argument("--pixel-threshold", type=int, default=8, help="per-pixel max channel diff counted as 'changed'")
    ap.add_argument("--max-mean", type=float, default=1.0, help="max mean abs error (0-255) for a pass")
    ap.add_argument("--max-changed-pct", type=float, default=1.0, help="max %% changed pixels for a pass")
    args = ap.parse_args()

    if not args.baseline.is_dir() or not args.candidate.is_dir():
        print("baseline and candidate must be folders", file=sys.stderr)
        return 2
    out = args.out or (args.candidate / "diff")
    out.mkdir(parents=True, exist_ok=True)

    views = sorted(p.stem for p in args.baseline.glob("*.tga"))
    if not views:
        print(f"no .tga files in {args.baseline}", file=sys.stderr)
        return 2

    rows = []
    all_ok = True
    for view in views:
        cand_path = args.candidate / f"{view}.tga"
        if not cand_path.exists():
            rows.append((view, None, None, None, "MISSING"))
            all_ok = False
            continue
        bw, bh, brgb = read_tga(args.baseline / f"{view}.tga")
        cw, ch, crgb = read_tga(cand_path)
        if (bw, bh) != (cw, ch):
            rows.append((view, None, None, None, f"SIZE {bw}x{bh} vs {cw}x{ch}"))
            all_ok = False
            continue
        mean, changed_pct, psnr, heatmap = compare(brgb, crgb, bw, bh, args.pixel_threshold)
        ok = mean <= args.max_mean and changed_pct <= args.max_changed_pct
        all_ok = all_ok and ok
        rows.append((view, mean, changed_pct, psnr, "pass" if ok else "FAIL"))
        write_png(out / f"{view}_base.png", bw, bh, brgb)
        write_png(out / f"{view}_cand.png", cw, ch, crgb)
        write_png(out / f"{view}_diff.png", bw, bh, heatmap)

    lines = [
        "# Render comparison",
        "",
        f"- baseline: `{args.baseline}`",
        f"- candidate: `{args.candidate}`",
        f"- pass if mean error <= {args.max_mean} and changed pixels (> {args.pixel_threshold}/255) <= {args.max_changed_pct}%",
        f"- **overall: {'PASS' if all_ok else 'FAIL'}**",
        "",
        "| view | mean err | changed % | PSNR dB | result |",
        "|---|---:|---:|---:|---|",
    ]
    for view, mean, changed_pct, psnr, result in rows:
        if mean is None:
            lines.append(f"| {view} | | | | {result} |")
        else:
            psnr_s = "inf" if psnr == float("inf") else f"{psnr:.1f}"
            lines.append(f"| {view} | {mean:.3f} | {changed_pct:.3f} | {psnr_s} | {result} |")
    report = "\n".join(lines) + "\n"
    (out / "report.md").write_text(report, encoding="utf-8")
    print(report)
    return 0 if all_ok else 1


if __name__ == "__main__":
    sys.exit(main())
