"""Builds the HD textures, material maps and the Weapons Factory monitor repair from the player's own
C&C Renegade files, on the player's PC.

usage: python -I make_hd.py --game "<target folder>" [--progress <file>] [--only stem,stem] [--keep-work] [--force]
       python -I make_hd.py --repair "<Data/HD folder>" [--listed] [--progress <file>]

Reads <game>/Data/*.mix|*.dat (always.dat, Always2.dat, maps) and writes
  <game>/Data/HD/<stem>.dds                 HD textures (1239)
  <game>/Data/HD/materials/<stem>_mat.png   material maps (1333) + materials.txt + materials.json
  <game>/Data/HD/version.txt                version of the generator (hd_version.txt), written last
  <game>/Data/mgwep_ag_2.w3d                repaired Weapons Factory monitor
Work files go to <game>/_hd_work (deleted at the end; a rerun after an interruption continues there).

--repair makes only the smaller levels (mipmaps) of the textures with an alpha channel again: version 1 had black patches
there. It takes seconds, needs no GPU and can be interrupted and repeated. --listed leaves files alone that this generator
does not make. A run with --game does the same first if it finds textures of version 1; if the set is complete, that is all.

Prints "PROGRESS <done> <total> <stage>" lines (also written to --progress <file>, last line only).
Exit code 0: done. 2: no usable Vulkan GPU for the upscaler: the monitor repair is written, no HD
textures or material maps (the game runs with the original textures). 1: error.

Tools (looked up next to this file first, then one folder up):
  realesrgan/realesrgan-ncnn-vulkan.exe, realesrgan/vcomp140.dll, realesrgan/models/realesrgan-x4plus.{param,bin}
  texconv/texconv.exe
Which texture gets which treatment is in hd_recipe.json (names only, no image data).
"""
import argparse, concurrent.futures, ctypes, json, multiprocessing, os, queue, shutil, struct, subprocess, sys, threading, time
import numpy as np
from PIL import Image, ImageFilter

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import hd_fx, hd_materials, hd_mips, hd_monitor  # noqa: E402

with open(os.path.join(HERE, 'hd_version.txt')) as _f:
    _v = _f.read().split()
VERSION, REPAIR_FROM = int(_v[0]), int(_v[2])       # textures of REPAIR_FROM .. VERSION - 1 need only a repair

SCALE = 4
MAX_OUT = 2048
CHUNK = 96                      # images per upscaler run
IN_FLIGHT = 4                   # chunks in the work folder at once (bounds its size)
MAX_WORKERS = 12
WORKER_MEM = 1.5 * 2**30        # free memory needed per worker process
MAT_SIZE = 256
NO_WINDOW = 0x08000000 | 0x00004000     # CREATE_NO_WINDOW | BELOW_NORMAL_PRIORITY_CLASS
ESRGAN_ARGS = {'pack': ['-j', '2:2:2'], 'redo': ['-j', '1:1:1', '-t', '400'], 'extra': ['-j', '1:1:1', '-t', '600']}
SAFE_ARGS = ['-j', '1:1:1', '-t', '128']


def tool(*rel):
    for base in (HERE, os.path.dirname(HERE)):
        p = os.path.join(base, *rel)
        if os.path.exists(p):
            return p
    return None


ESRGAN = tool('realesrgan', 'realesrgan-ncnn-vulkan.exe')
TEXCONV = tool('texconv', 'texconv.exe')


class Progress:
    def __init__(self, path):
        self.path, self.done, self.total = path, 0.0, 1
        self.lock = threading.Lock()

    def __call__(self, stage, step=1):
        self.set(self.done + step, stage)

    def set(self, done, stage):
        self.done = min(max(done, self.done), self.total)
        line = f'PROGRESS {int(self.done)} {self.total} {stage}'
        print(line, flush=True)
        if self.path:
            try:
                with open(self.path, 'w') as f:
                    f.write(line + '\n')
            except OSError:
                pass


def run(cmd, **kw):
    return subprocess.run(cmd, stdin=subprocess.DEVNULL, creationflags=NO_WINDOW if os.name == 'nt' else 0, **kw)


# ---------------------------------------------------------------- archives

def mix_index(path):
    """MIX1 archive (Code/wwlib/mixfile.cpp): header, {crc, offset, size} table, name table (same order)."""
    with open(path, 'rb') as f:
        sig, hoff, noff = struct.unpack('<4sII', f.read(12))
        if sig != b'MIX1':
            raise ValueError('not a MIX1 archive')
        f.seek(hoff)
        (count,) = struct.unpack('<I', f.read(4))
        infos = [struct.unpack_from('<III', b, i * 12) for b in [f.read(count * 12)] for i in range(count)]
        f.seek(noff)
        (ncount,) = struct.unpack('<I', f.read(4))
        names = []
        for _ in range(ncount):
            n = f.read(1)[0]
            names.append(f.read(n).split(b'\0')[0].decode('latin-1'))
    return [(name, off, size) for (crc, off, size), name in zip(infos, names)]


def read_entry(path, off, size):
    with open(path, 'rb') as f:
        f.seek(off)
        return f.read(size)


def archives(data_dir):
    a = sorted((f for f in os.listdir(data_dir) if f.lower().endswith(('.mix', '.dat'))), key=str.lower)
    a.sort(key=lambda f: 0 if f.lower().startswith('always') else 1)    # shared textures first
    return a


def extract(data_dir, src_dir, stems, prog):
    """Top-level .tga/.dds of the wanted stems, first copy found (always*.dat first, then the maps)."""
    os.makedirs(src_dir, exist_ok=True)
    seen = set()
    for arc in archives(data_dir):
        p = os.path.join(data_dir, arc)
        try:
            idx = mix_index(p)
        except Exception as e:
            print('skip', arc, e, flush=True)
            prog('extract')
            continue
        for name, off, size in idx:
            key = name.lower()
            stem, ext = os.path.splitext(key)
            if ext not in ('.tga', '.dds') or '\\' in key or '/' in key or key in seen or stem not in stems:
                continue
            seen.add(key)
            with open(os.path.join(src_dir, key), 'wb') as f:
                f.write(read_entry(p, off, size))
        prog('extract')
    return seen


def monitor_fix(data_dir, out_path):
    raw = None
    for arc in ('always.dat', 'Always2.dat'):        # later archive wins, like the game
        p = os.path.join(data_dir, arc)
        if not os.path.exists(p):
            continue
        for name, off, size in mix_index(p):
            if name.lower() == 'mgwep_ag_2.w3d':
                raw = read_entry(p, off, size)
    if raw is None:
        raise SystemExit('mgwep_ag_2.w3d not found in always.dat / Always2.dat')
    out = hd_monitor.build(raw)
    with open(out_path + '.tmp', 'wb') as f:
        f.write(out)
    os.replace(out_path + '.tmp', out_path)


# ---------------------------------------------------------------- texture helpers

def source_file(src_dir, stem):
    for ext in ('.dds', '.tga'):
        p = os.path.join(src_dir, stem + ext)
        if os.path.exists(p):
            return p
    return None


def load_src(src_dir, stem):
    return np.asarray(Image.open(source_file(src_dir, stem)).convert('RGBA'))


def alpha_kind(a):
    if a.min() >= 250:
        return 'opaque'
    mid = np.count_nonzero((a > 12) & (a < 243)) / a.size
    return 'cutout' if mid < 0.04 else 'blend'


def pad_for(w, h):
    return max(4, min(16, w // 4, h // 4))


def context_pad(w, h):
    return max(16, (192 - min(w, h) + 1) // 2)


MIN_IN = 32     # smaller upscaler inputs come out black (and can lose the Vulkan device): more wrap context


def pads(kind, w, h):
    """(pad y, pad x) of the wrap-padded upscaler input."""
    p = pad_for(w, h) if kind == 'pack' else context_pad(w, h)
    return max(p, -(-(MIN_IN - h) // 2)), max(p, -(-(MIN_IN - w) // 2))


def pot(v):
    return 1 << int(np.ceil(np.log2(v) - 0.01))


def match_tone(up, src):
    """Make the upscale's box-filtered average equal the source, per channel (bicubic-upsampled difference)."""
    up = up.astype(np.float32)
    sh, sw = src.shape[:2]
    oh, ow = up.shape[:2]
    out = np.empty_like(up)
    for c in range(up.shape[2]):
        down = np.asarray(Image.fromarray(up[..., c], 'F').resize((sw, sh), Image.BOX))
        diff = Image.fromarray(src[..., c].astype(np.float32) - down, 'F').resize((ow, oh), Image.BICUBIC)
        out[..., c] = up[..., c] + np.asarray(diff)
    return np.clip(out + 0.5, 0, 255).astype(np.uint8)


def bicubic_alpha(src, ow, oh, cutout):
    a = np.asarray(Image.fromarray(src[..., 3]).resize((ow, oh), Image.BICUBIC))
    return np.where(a >= 128, 255, 0).astype(np.uint8) if cutout else a


def fit(img):
    w, h = img.size
    if max(w, h) > MAX_OUT:
        f = MAX_OUT / max(w, h)
        img = img.resize((int(w * f), int(h * f)), Image.LANCZOS)
    return img


def lum(a):
    return a[..., :3].astype(np.float32) @ np.array([.299, .587, .114], np.float32)


def rough(a):
    x = lum(a)
    return np.abs(np.diff(x, axis=0)).mean() + np.abs(np.diff(x, axis=1)).mean()


def is_bad_output(src_png, out_png):
    """ncnn-vulkan occasionally returns an all-black image (GPU contention); detect those."""
    try:
        u = np.asarray(Image.open(out_png).convert('L'))
    except Exception:
        return True
    if u.max() >= 5:
        return False
    return np.asarray(Image.open(src_png).convert('L')).max() > 20


def esrgan(src_dir, dst_dir, args, log, tick=None, retries=3, checker=None):
    """Upscales every PNG of src_dir into dst_dir. Black or missing outputs are retried one image per run
    with safe settings (one bad image can make the Vulkan device fail for the rest of its run)."""
    os.makedirs(dst_dir, exist_ok=True)
    names = sorted(f for f in os.listdir(src_dir) if f.endswith('.png'))
    models = os.path.join(os.path.dirname(ESRGAN), 'models')
    done = lambda: sum(os.path.exists(os.path.join(dst_dir, f)) for f in names)

    def once(files, extra):
        if len(files) == len(names):
            inp = src_dir
        else:                       # the upscaler's directory mode takes the whole folder: stage the rest
            inp = src_dir + '_todo'
            shutil.rmtree(inp, ignore_errors=True)
            os.makedirs(inp)
            for f in files:
                shutil.copy2(os.path.join(src_dir, f), os.path.join(inp, f))
        cmd = [ESRGAN, '-i', inp, '-o', dst_dir, '-n', 'realesrgan-x4plus', '-s', '4', '-m', models, '-f', 'png'] + extra
        with open(log, 'ab') as lf:
            p = subprocess.Popen(cmd, cwd=os.path.dirname(ESRGAN), stdin=subprocess.DEVNULL, stdout=lf,
                                 stderr=lf, creationflags=NO_WINDOW if os.name == 'nt' else 0)
            seen = done()
            while p.poll() is None:
                time.sleep(0.25)
                n = done()
                if tick and n > seen:
                    tick(n - seen)
                seen = n
        if inp != src_dir:
            shutil.rmtree(inp, ignore_errors=True)
        outs = [f for f in files if os.path.exists(os.path.join(dst_dir, f))]
        check = lambda f: is_bad_output(os.path.join(src_dir, f), os.path.join(dst_dir, f))
        bad = [f for f, b in zip(outs, (checker.map(check, outs) if checker else map(check, outs))) if b]
        for f in bad:
            os.remove(os.path.join(dst_dir, f))
        if tick and bad:
            tick(-len(bad))

    todo = [f for f in names if not os.path.exists(os.path.join(dst_dir, f))]
    if todo:
        once(todo, args)
    for attempt in range(retries):
        todo = [f for f in names if not os.path.exists(os.path.join(dst_dir, f))]
        if not todo:
            break
        print(f'upscale: {len(todo)} missing or black outputs, retrying one by one with safe settings', flush=True)
        for f in todo:
            once([f], SAFE_ARGS)
    return [f[:-4] for f in names if not os.path.exists(os.path.join(dst_dir, f))]


def gpu_check(work):
    """Runs the upscaler on a small generated image: False if there is no usable Vulkan device."""
    if not ESRGAN or not os.path.exists(os.path.join(os.path.dirname(ESRGAN), 'models', 'realesrgan-x4plus.bin')):
        print('upscaler not found next to make_hd.py', flush=True)
        return False
    d_in, d_out = os.path.join(work, 'probe_in'), os.path.join(work, 'probe_out')
    for d in (d_in, d_out):
        shutil.rmtree(d, ignore_errors=True)
        os.makedirs(d)
    y, x = np.mgrid[0:32, 0:32]
    img = np.dstack([x * 8, y * 8, ((x // 4 + y // 4) % 2) * 255]).astype(np.uint8)
    Image.fromarray(img, 'RGB').save(os.path.join(d_in, 'probe.png'))
    try:
        missing = esrgan(d_in, d_out, ['-j', '1:1:1'], os.path.join(work, 'esrgan.log'), retries=0)
    except OSError as e:
        print('upscaler failed to start:', e, flush=True)
        return False
    ok = not missing and Image.open(os.path.join(d_out, 'probe.png')).size == (128, 128)
    for d in (d_in, d_out):
        shutil.rmtree(d, ignore_errors=True)
    return ok


def texconv(files, out_dir, levels):
    """levels: 0 = opaque PNGs, texconv makes the levels; otherwise DDS files that have them (hd_mips.save)."""
    if levels:
        return hd_mips.compress(TEXCONV, files, out_dir, levels, NO_WINDOW)
    cmd = [TEXCONV, '-nologo', '-y', '-dx9', '-f', 'BC1_UNORM', '-m', '0', '-if', 'FANT', '-o', out_dir]
    r = run(cmd + ['--'] + files, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)
    if r.returncode:
        raise RuntimeError('texconv failed: ' + r.stderr.decode('latin-1', 'replace')[-500:])


# ---------------------------------------------------------------- material maps

def material(im, stem, mat_dir, stat_dir, kind, source):
    arr, stats = hd_materials.analyse(im, stem)
    tmp = os.path.join(mat_dir, stem + '_mat.tmp.png')
    size = hd_materials.write_png(arr, MAT_SIZE, tmp)
    os.replace(tmp, os.path.join(mat_dir, stem + '_mat.png'))
    stats.update(source=source, kind=kind, size=list(size), mtime=0)
    with open(os.path.join(stat_dir, stem + '.json'), 'w') as f:
        json.dump(stats, f)


# ---------------------------------------------------------------- GAN jobs

def prepare(kind, stem, src, d_rgb, d_alpha):
    h, w = src.shape[:2]
    py, px = pads(kind, w, h)
    if kind == 'pack':
        padded = np.pad(src, ((py, py), (px, px), (0, 0)), mode='wrap')
        Image.fromarray(padded[..., :3], 'RGB').save(os.path.join(d_rgb, stem + '.png'))
        if alpha_kind(src[..., 3]) == 'cutout':
            a = padded[..., 3]
            Image.fromarray(np.stack([a, a, a], -1), 'RGB').save(os.path.join(d_alpha, stem + '.png'))
    else:
        Image.fromarray(np.pad(src[..., :3], ((py, py), (px, px), (0, 0)), mode='wrap')).save(os.path.join(d_rgb, stem + '.png'))


def finish(kind, stem, src, u_rgb, u_alpha):
    """RGBA result at full resolution, or None if the upscale is missing."""
    h, w = src.shape[:2]
    ow, oh = w * SCALE, h * SCALE
    f = os.path.join(u_rgb, stem + '.png')
    if not os.path.exists(f):
        return None
    ak = alpha_kind(src[..., 3])
    py, px = (p * SCALE for p in pads(kind, w, h))
    if kind == 'pack':
        rgb = match_tone(np.asarray(Image.open(f).convert('RGB'))[py:py + oh, px:px + ow], src[..., :3])
        if ak == 'opaque':
            a = np.full((oh, ow), 255, np.uint8)
        elif ak == 'blend':
            a = bicubic_alpha(src, ow, oh, False)
        else:
            fa = os.path.join(u_alpha, stem + '.png')
            if not os.path.exists(fa):
                return None
            a = np.asarray(Image.open(fa).convert('L'))[py:py + oh, px:px + ow]
            a = np.where(a >= 128, 255, 0).astype(np.uint8)
        return fit(Image.fromarray(np.dstack([rgb, a]), 'RGBA'))
    up = np.asarray(Image.open(f).convert('RGB'))[py:py + oh, px:px + ow]
    gan = match_tone(up, src[..., :3])
    if kind == 'redo':
        a = np.full((oh, ow), 255, np.uint8) if ak == 'opaque' else bicubic_alpha(src, ow, oh, ak == 'cutout')
        img = Image.fromarray(np.dstack([gan, a]), 'RGBA')
        size = fit(Image.new('L', (ow, oh))).size
        return img if img.size == size else img.resize(size, Image.LANCZOS)
    # extra: where the upscaler only adds noise, mix its picture with a plain sharp upscale
    im = Image.fromarray(src, 'RGBA')
    plain = im.convert('RGB').resize((ow, oh), Image.LANCZOS).filter(ImageFilter.UnsharpMask(3, 90, 2))
    noise = rough(gan) / max(rough(np.asarray(plain)), 1e-3)
    k = float(np.clip((2.4 - noise) / 1.4, 0.25, 1.0))
    rgb = gan * k + np.asarray(plain).astype(np.float32) * (1 - k)
    al = bicubic_alpha(src, ow, oh, ak == 'cutout')
    o = Image.fromarray(np.dstack([np.clip(rgb + 0.5, 0, 255).astype(np.uint8), al]), 'RGBA')
    size = (min(pot(w) * 4, MAX_OUT), min(pot(h) * 4, MAX_OUT))
    return o if o.size == size else o.resize(size, Image.LANCZOS)


def gan_jobs(recipe, only):
    hd, mats = recipe['hd'], recipe['materials']
    jobs = []
    for stem in sorted(set(hd) | set(mats)):
        if only and stem not in only:
            continue
        if hd.get(stem) == 'pack' or mats.get(stem) == 'hd':
            jobs.append(('pack', stem))
        if hd.get(stem) in ('redo', 'extra'):
            jobs.append((hd[stem], stem))
    return jobs


def job_done(kind, stem, recipe, hd_dir, stat_dir):
    need_dds = recipe['hd'].get(stem) == kind
    need_mat = kind == 'pack' and recipe['materials'].get(stem) == 'hd'
    return ((not need_dds or os.path.exists(os.path.join(hd_dir, stem + '.dds'))) and
            (not need_mat or os.path.exists(os.path.join(stat_dir, stem + '.json'))))



# ---------------------------------------------------------------- worker processes (one task per texture)

def worker_init():
    if os.name == 'nt':
        k32 = ctypes.windll.kernel32
        k32.SetPriorityClass(k32.GetCurrentProcess(), 0x00004000)      # BELOW_NORMAL_PRIORITY_CLASS


def w_alpha_kind(src_dir, stem):
    return alpha_kind(load_src(src_dir, stem)[..., 3])


def w_prepare(kind, stem, src_dir, d_rgb, d_alpha):
    prepare(kind, stem, load_src(src_dir, stem), d_rgb, d_alpha)


def w_finish(kind, stem, src_dir, u_rgb, u_alpha, rgba_dir, mat_dir, stat_dir, want_dds, want_mat):
    """Returns (stem, picture for texconv or None, its levels as in texconv(), failed)."""
    src = load_src(src_dir, stem)
    img = finish(kind, stem, src, u_rgb, u_alpha)
    srcname = os.path.basename(source_file(src_dir, stem))
    if img is None:
        if want_mat:            # material from the original instead
            material(Image.fromarray(src, 'RGBA'), stem, mat_dir, stat_dir, 'original', 'original:' + srcname)
        return stem, None, 0, True
    if want_mat:
        material(img, stem, mat_dir, stat_dir, 'hd', 'upscale:' + srcname)
    if not want_dds:
        return stem, None, 0, False
    ak = alpha_kind(src[..., 3])
    if ak != 'opaque':
        dds = os.path.join(rgba_dir, stem + '.dds')
        return stem, dds, hd_mips.save(dds, np.asarray(img), ak == 'cutout'), False
    png = os.path.join(rgba_dir, stem + '.png')
    img.save(png)
    return stem, png, 0, False


def w_fx(task, src_dir, out_dir, tc):
    hd_fx.SRC_DIR, hd_fx.OUT_DIR, hd_fx.TEXCONV, hd_fx.CREATIONFLAGS = src_dir, out_dir, tc, NO_WINDOW
    if task == 'e_master01':
        return [hd_fx.build()]
    if task == 'flares':
        return hd_fx.build_ion_flares()
    return hd_fx.build_all_fx({task})


def w_material_orig(stem, src_dir, mat_dir, stat_dir):
    p = source_file(src_dir, stem)
    if p:
        material(hd_materials.load(p), stem, mat_dir, stat_dir, 'original', 'original:' + os.path.basename(p))
    return []


def free_memory():
    if os.name != 'nt':
        return None

    class MS(ctypes.Structure):
        _fields_ = [('len', ctypes.c_ulong), ('load', ctypes.c_ulong)] + \
                   [(n, ctypes.c_ulonglong) for n in ('total', 'avail', 'tpage', 'apage', 'tvirt', 'avirt', 'aext')]
    m = MS()
    m.len = ctypes.sizeof(MS)
    return m.avail if ctypes.windll.kernel32.GlobalMemoryStatusEx(ctypes.byref(m)) else None


def make_pool():
    n = min((os.cpu_count() or 2) - 1, MAX_WORKERS)
    mem = free_memory()
    if mem:
        n = min(n, int(mem // WORKER_MEM))
    n = max(1, n)
    ctx = multiprocessing.get_context('spawn')
    w = os.path.join(os.path.dirname(sys.executable), 'pythonw.exe')
    if os.name == 'nt' and os.path.exists(w):
        ctx.set_executable(w)       # workers without a console window
    return concurrent.futures.ProcessPoolExecutor(n, mp_context=ctx, initializer=worker_init), n


def results(futs):
    """Results of a list of futures; a crashed worker raises (BrokenProcessPool) instead of hanging."""
    return [f.result() for f in futs]


def run_gan(todo, recipe, src_dir, work, hd_dir, mat_dir, stat_dir, prog, pool):
    """GPU and CPU overlap: while the upscaler works on chunk n, the workers finish chunk n-1 and prepare n+1.
    One upscaler process at a time; at most IN_FLIGHT chunks in the work folder."""
    tile128 = set(recipe.get('tile128', ()))
    gan = os.path.join(work, 'gan')
    shutil.rmtree(gan, ignore_errors=True)
    packs = [s for k, s in todo if k == 'pack']
    kinds = dict(zip(packs, results([pool.submit(w_alpha_kind, src_dir, s) for s in packs])))
    groups = {}
    for kind, s in todo:      # one upscaler setting per chunk; cutouts together (fewer alpha runs)
        groups.setdefault((kind, kind == 'pack' and s in tile128), []).append(s)
    chunks = []
    for (kind, t128), stems in groups.items():
        stems.sort(key=lambda s: (kinds.get(s) != 'cutout', s))
        chunks += [(kind, t128, stems[i:i + CHUNK]) for i in range(0, len(stems), CHUNK)]
    failed, errors = [], []
    slots = threading.Semaphore(IN_FLIGHT)
    fin_q = queue.Queue()
    log = os.path.join(work, 'esrgan.log')
    checker = concurrent.futures.ThreadPoolExecutor(8)
    tconv = concurrent.futures.ThreadPoolExecutor(4)

    def dirs(i):
        return {n: os.path.join(gan, str(i), n) for n in ('in', 'in_a', 'up', 'up_a', 'rgba', 'dds')}

    def prep(i):
        while not slots.acquire(timeout=1):
            if errors:
                raise errors[0]
        kind, t128, stems = chunks[i]
        d = dirs(i)
        for p in d.values():
            os.makedirs(p)
        return [pool.submit(w_prepare, kind, s, src_dir, d['in'], d['in_a']) for s in stems]

    def finisher():
        while True:
            i = fin_q.get()
            if i is None:
                return
            try:
                kind, t128, stems = chunks[i]
                d = dirs(i)
                futs = [pool.submit(w_finish, kind, s, src_dir, d['up'], d['up_a'], d['rgba'], mat_dir, stat_dir,
                                    recipe['hd'].get(s) == kind, kind == 'pack' and recipe['materials'].get(s) == 'hd')
                        for s in stems]
                batches = {}
                for f in futs:
                    stem, picture, levels, bad = f.result()
                    prog('finish ' + kind, 0.5)
                    if bad:
                        failed.append(stem)
                    elif picture:
                        batches.setdefault(levels, []).append(picture)
                results([tconv.submit(texconv, files[j:j + 16], d['dds'], levels)
                         for levels, files in batches.items() for j in range(0, len(files), 16)])
                for f in os.listdir(d['dds']):
                    os.replace(os.path.join(d['dds'], f), os.path.join(hd_dir, f.lower()))
                shutil.rmtree(os.path.join(gan, str(i)), ignore_errors=True)
            except BaseException as e:
                errors.append(e)
            finally:
                slots.release()

    th = threading.Thread(target=finisher, daemon=True)
    th.start()
    try:
        pending = {0: prep(0)} if chunks else {}
        for i, (kind, t128, stems) in enumerate(chunks):
            results(pending.pop(i))
            if i + 1 < len(chunks):
                pending[i + 1] = prep(i + 1)
            if errors:
                raise errors[0]
            d = dirs(i)
            tick = lambda n: prog('upscale ' + kind, n * 0.5)
            esrgan(d['in'], d['up'], SAFE_ARGS if t128 else ESRGAN_ARGS[kind], log, tick, checker=checker)
            if os.listdir(d['in_a']):
                esrgan(d['in_a'], d['up_a'], ESRGAN_ARGS[kind], log, checker=checker)
            fin_q.put(i)
        fin_q.put(None)
        while th.is_alive():
            th.join(1)
        if errors:
            raise errors[0]
    finally:
        fin_q.put(None)
        checker.shutdown()
        tconv.shutdown()
    return failed


def side_tasks(pool, limit, fx, orig, src_dir, work, hd_dir, mat_dir, stat_dir, prog):
    """Effect textures and the material maps of the textures without an HD source (CPU only)."""
    fx_dir = os.path.join(work, 'fx')
    os.makedirs(fx_dir, exist_ok=True)
    fx_todo = [s for s in fx if not os.path.exists(os.path.join(hd_dir, s + '.dds'))]
    prog('effects', len(fx) - len(fx_todo))
    flares = [s for s in fx_todo if s.startswith('19_bmflare')]
    tasks = [('e_master01', ['e_master01'])] if 'e_master01' in fx_todo else []
    tasks += [('flares', flares)] if flares else []
    tasks += [(s, [s]) for s in fx_todo if s != 'e_master01' and s not in flares]
    todo_m = [s for s in orig if not os.path.exists(os.path.join(stat_dir, s + '.json'))]
    prog('materials', len(orig) - len(todo_m))

    gate = threading.Semaphore(limit)       # leave workers free for the upscaler's chunks
    futs = []

    def callback(names, stage):
        def cb(f):
            gate.release()
            if f.exception() is None:
                for p in f.result():
                    s = os.path.splitext(os.path.basename(p))[0].lower()
                    if s in fx_todo:
                        os.replace(p, os.path.join(hd_dir, s + '.dds'))
                prog(stage, len(names))
        return cb

    def feeder():
        try:
            for fn, args, names, stage in [(w_fx, (t, src_dir, fx_dir, TEXCONV), n, 'effects') for t, n in tasks] +                                           [(w_material_orig, (s, src_dir, mat_dir, stat_dir), [s], 'materials') for s in todo_m]:
                gate.acquire()
                f = pool.submit(fn, *args)
                futs.append(f)
                f.add_done_callback(callback(names, stage))
        except Exception as e:          # broken pool: reported by main through the futures / run_gan
            futs.append(e)
    th = threading.Thread(target=feeder, daemon=True)
    th.start()
    return th, futs


# ---------------------------------------------------------------- repair

def made_version(hd_dir, recipe):
    """Version of the generator that made the textures in hd_dir; without a stamp it was 1. None = there are none."""
    try:
        with open(os.path.join(hd_dir, 'version.txt')) as f:
            return int(f.read())
    except (OSError, ValueError):
        return 1 if any(os.path.exists(os.path.join(hd_dir, s + '.dds')) for s in recipe['hd']) else None


def is_complete(hd_dir, recipe):
    want = [s + '.dds' for s in recipe['hd']] + [f'materials/{s}_mat.png' for s in recipe['materials']]
    return all(os.path.exists(os.path.join(hd_dir, f)) for f in want + ['materials/materials.txt', 'materials/materials.json'])


def write_version(hd_dir):
    with open(os.path.join(hd_dir, 'version.txt'), 'w') as f:
        f.write(f'{VERSION}\n')


def repair(hd_dir, recipe, listed, prog):
    """Returns (textures repaired, names that failed). A texture that fails stays as it was."""
    t0 = time.time()
    names = [f for f in sorted(os.listdir(hd_dir)) if f.lower().endswith('.dds') and (not listed or f[:-4].lower() in recipe['hd'])]
    prog.total = max(1, len(names))
    work = os.path.join(hd_dir, '_repair')              # same drive: each finished file is moved into place in one step
    shutil.rmtree(work, ignore_errors=True)
    made = os.path.join(work, 'made')
    os.makedirs(made)
    failed, batches, count = [], {}, 0
    pool, n = make_pool()
    try:
        # effect textures are never cutouts; None = look at the alpha
        futs = [(f, pool.submit(hd_mips.repair_make, os.path.join(hd_dir, f), work,
                                False if recipe['hd'].get(f[:-4].lower()) == 'fx' else None)) for f in names]
        for f, fut in futs:
            try:
                levels = fut.result()
            except Exception as e:
                print('repair:', f, type(e).__name__, e, flush=True)
                failed.append(f)
                levels = 0
            if levels:
                batches.setdefault(levels, []).append(f)
            else:
                prog('repair')

        def compress(files, levels):
            bad = []
            try:
                texconv([os.path.join(work, f) for f in files], made, levels)
            except Exception as e:
                print('repair:', e, flush=True)
            for f in files:
                try:
                    hd_mips.repair_put(os.path.join(hd_dir, f), os.path.join(made, f))
                except Exception as e:
                    print('repair:', f, type(e).__name__, e, flush=True)
                    bad.append(f)
            return bad
        with concurrent.futures.ThreadPoolExecutor(max(1, min(8, n))) as tp:
            parts = [(files[i:i + 4], levels) for levels, files in batches.items() for i in range(0, len(files), 4)]
            for (files, levels), fut in [(p, tp.submit(compress, *p)) for p in parts]:
                bad = fut.result()
                failed += bad
                count += len(files) - len(bad)
                prog('repair', len(files))
    finally:
        pool.shutdown()
        shutil.rmtree(work, ignore_errors=True)
    print(f'make_hd: repaired {count} of {len(names)} HD textures, {len(failed)} failed, {time.time() - t0:.0f} s', flush=True)
    return count, failed


def repair_set(hd_dir, recipe, listed, prog):
    """Exit code. The stamp is for complete sets only: the setup takes a set with a stamp for complete."""
    if not os.path.isdir(hd_dir) or not TEXCONV:
        print('ERROR: no folder ' + hd_dir if TEXCONV else 'ERROR: texconv.exe not found next to make_hd.py', flush=True)
        return 1
    failed = repair(hd_dir, recipe, listed, prog)[1]
    if failed:
        print('ERROR: these HD textures could not be repaired and stay as they were:', ' '.join(failed), flush=True)
        return 1
    if is_complete(hd_dir, recipe):
        write_version(hd_dir)
    return 0


# ---------------------------------------------------------------- main

def main():
    ap = argparse.ArgumentParser()
    what = ap.add_mutually_exclusive_group(required=True)
    what.add_argument('--game')
    what.add_argument('--repair', metavar='HD_FOLDER')
    ap.add_argument('--listed', action='store_true', help='with --repair: only textures that this generator makes')
    ap.add_argument('--progress')
    ap.add_argument('--only', help='comma separated stems (testing)')
    ap.add_argument('--keep-work', action='store_true')
    ap.add_argument('--force', action='store_true', help='start over (deletes the work folder)')
    a = ap.parse_args()
    t0 = time.time()
    with open(os.path.join(HERE, 'hd_recipe.json')) as f:
        recipe = json.load(f)
    if a.repair:
        return repair_set(os.path.abspath(a.repair), recipe, a.listed, Progress(a.progress))
    game = os.path.abspath(a.game)
    data = os.path.join(game, 'Data')
    if not os.path.exists(os.path.join(data, 'always.dat')):
        print('no Data/always.dat in', game, flush=True)
        return 1
    if not TEXCONV:
        print('texconv.exe not found next to make_hd.py', flush=True)
        return 1
    only = set(s.strip().lower() for s in a.only.split(',')) if a.only else None
    hd = {k: v for k, v in recipe['hd'].items() if not only or k in only}
    mats = {k: v for k, v in recipe['materials'].items() if not only or k in only}
    work = os.path.join(game, '_hd_work')
    if a.force:
        shutil.rmtree(work, ignore_errors=True)
    # Textures of an older version that only need a repair: that is all for a complete set; otherwise the rest is made below.
    hd_dir = os.path.join(data, 'HD')
    marker = os.path.join(work, 'version')      # the textures made with this work folder are of this version
    if not only and not os.path.exists(marker) and REPAIR_FROM <= (made_version(hd_dir, recipe) or 0) < VERSION:
        complete = is_complete(hd_dir, recipe) and os.path.exists(os.path.join(data, 'mgwep_ag_2.w3d'))
        rc = repair_set(hd_dir, recipe, True, Progress(a.progress))
        if rc or complete:
            return rc
    os.makedirs(work, exist_ok=True)
    with open(marker, 'w') as f:
        f.write(f'{VERSION}\n')
    src_dir, stat_dir = os.path.join(work, 'src'), os.path.join(work, 'mat')
    mat_dir = os.path.join(hd_dir, 'materials')
    for p in (stat_dir, hd_dir, mat_dir):
        os.makedirs(p, exist_ok=True)

    jobs = gan_jobs(recipe, only)
    fx = sorted(s for s, m in hd.items() if m == 'fx')
    orig = sorted(s for s, m in mats.items() if m == 'original')
    arcs = archives(data)
    prog = Progress(a.progress)
    prog.total = len(arcs) + 1 + len(jobs) + len(fx) + len(orig) + 1

    # 1. original textures
    stems = set(hd) | set(mats)
    if not os.path.exists(os.path.join(src_dir, '_done')):
        extract(data, src_dir, stems, prog)
        open(os.path.join(src_dir, '_done'), 'w').close()
    else:
        prog('extract', len(arcs))
    # 2. monitor repair (no GPU needed)
    monitor_fix(data, os.path.join(data, 'mgwep_ag_2.w3d'))
    prog('monitor')
    # 3. GAN upscales (+ their material maps), effect textures and the other material maps, in parallel
    todo = [(k, s) for k, s in jobs if not job_done(k, s, recipe, hd_dir, stat_dir)]
    prog('upscale', len(jobs) - len(todo))
    if todo and not gpu_check(work):
        print('HD textures skipped: the upscaler (Real-ESRGAN ncnn-vulkan) found no usable Vulkan GPU. '
              'The game runs with the original textures; the monitor repair is installed.', flush=True)
        for p in (mat_dir, hd_dir):
            try:
                os.rmdir(p)         # only if empty
            except OSError:
                pass
        if not a.keep_work:
            shutil.rmtree(work, ignore_errors=True)
        return 2
    pool, n = make_pool()
    print(f'make_hd: {n} worker processes', flush=True)
    try:
        th, side = side_tasks(pool, max(1, n // 3) if todo else n, fx, orig, src_dir, work, hd_dir, mat_dir, stat_dir, prog)
        failed = run_gan(todo, recipe, src_dir, work, hd_dir, mat_dir, stat_dir, prog, pool) if todo else []
        th.join()
        for f in side:
            if isinstance(f, Exception):
                raise f
            f.result()
    except concurrent.futures.process.BrokenProcessPool:
        print('ERROR: a worker process ended unexpectedly (out of memory?). Run the HD step again to continue.', flush=True)
        pool.shutdown(wait=False, cancel_futures=True)
        return 1
    except Exception as e:
        print('ERROR:', type(e).__name__, e, flush=True)
        pool.shutdown(wait=False, cancel_futures=True)
        return 1
    pool.shutdown()
    if failed:
        print('WARNING: upscale failed (original texture kept) for:', ' '.join(sorted(set(failed))), flush=True)
    manifest = {}
    for f in sorted(os.listdir(stat_dir)):
        with open(os.path.join(stat_dir, f)) as fh:
            manifest[f[:-5]] = json.load(fh)
    with open(os.path.join(mat_dir, 'materials.json'), 'w') as f:
        json.dump(manifest, f, indent=1, sort_keys=True)
    with open(os.path.join(mat_dir, 'materials.txt'), 'w', newline='\n') as f:
        f.write('# stem<TAB>roughness<TAB>metalness<TAB>ao<TAB>category  (build_materials.py; averages of <stem>_mat.png)\n')
        for stem in sorted(manifest):
            s = manifest[stem]
            f.write('%s\t%.3f\t%.3f\t%.3f\t%s\n' % (stem, s['roughness'], s['metalness'], s['ao'], s['category']))
    if not only:        # the setup makes or repairs the textures when this differs from its own version
        write_version(hd_dir)
    prog('done')
    if not a.keep_work:
        shutil.rmtree(work, ignore_errors=True)
    n_dds = sum(1 for f in os.listdir(hd_dir) if f.endswith('.dds'))
    print(f'make_hd: {n_dds} HD textures, {len(manifest)} material maps, {time.time() - t0:.0f} s', flush=True)
    return 0


if __name__ == '__main__':
    sys.exit(main())
