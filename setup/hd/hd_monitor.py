"""Repair of the GDI Weapons Factory control room monitor (mgwep_ag_2.w3d).

The second hanging monitor (WEP#MON02) has lost six of the eight triangles of its casing's front frame
(mgwep_int_n02, MGWEP#SHT), so the screen seems to float beside an open box. This adds the frame as a
small new mesh, built from the numbers below (no data from elsewhere), with the header/material/shader
of the existing mesh WEP#PCT3FRA as the template, and registers it in the hierarchy's aggregate.

make_hd.py calls build(raw) with the original mgwep_ag_2.w3d (from always.dat / Always2.dat of the
player's install) and writes the result to Data/mgwep_ag_2.w3d.
"""
import struct
import numpy as np


def chunks(data, off=0, end=None):
    end = len(data) if end is None else end
    while off + 8 <= end:
        t, s = struct.unpack_from('<II', data, off)
        s &= 0x7FFFFFFF
        yield t, off, s
        off += 8 + s


def cstr(b):
    return b.split(b'\0')[0].decode('latin-1')


def chunk(typ, body, sub=False):
    return struct.pack('<II', typ, len(body) | (0x80000000 if sub else 0)) + body


def name16(s):
    return s.encode('latin-1')[:15].ljust(16, b'\0')


def mesh_chunk(container, name, proto, pos, nrm, uv, tris, texname, surface, attr):
    """One-texture W3D mesh, header / vertex material / shader taken from the template mesh `proto`."""
    sub = {t: proto[o + 8:o + 8 + s] for t, o, s in chunks(proto, 8, len(proto))}
    hdr = bytearray(sub[0x1F])
    struct.pack_into('<I', hdr, 4, attr)
    hdr[8:24] = name16(name)
    hdr[24:40] = name16(container)
    lo, hi = pos.min(0), pos.max(0)
    c = (lo + hi) / 2
    r = float(np.linalg.norm(pos - c, axis=1).max())
    struct.pack_into('<IIIII', hdr, 40, len(tris), len(pos), 1, 0, 0)
    struct.pack_into('<3f3f3ff', hdr, 76, *lo, *hi, *c, r)
    p32 = pos.astype(np.float32)
    n32 = nrm.astype(np.float32)
    e1 = p32[tris[:, 1]] - p32[tris[:, 0]]
    e2 = p32[tris[:, 2]] - p32[tris[:, 0]]
    fn = np.cross(e1, e2)
    fn = fn / np.maximum(np.linalg.norm(fn, axis=1, keepdims=True), 1e-12)
    tri = np.zeros(len(tris), dtype=[('v', '<u4', 3), ('a', '<u4'), ('n', '<f4', 3), ('d', '<f4')])
    tri['v'] = tris
    tri['a'] = surface
    tri['n'] = fn
    tri['d'] = (fn * p32[tris[:, 0]]).sum(1)
    vmats = sub[0x2A]
    vm = bytearray(next(vmats[o:o + 8 + s] for t, o, s in chunks(vmats) if t == 0x2B))
    for t, o, s in chunks(bytes(vm), 8, len(vm)):
        if t == 0x2D:
            struct.pack_into('<ff', vm, o + 8 + 24, 1.0, 0.0)
            at = struct.unpack_from('<I', vm, o + 8)[0]     # no UV mapping types (stage 0/1)
            struct.pack_into('<I', vm, o + 8, at & ~0x00FFFF00)
    sh = sub[0x29]
    cand = [sh[i:i + 16] for i in range(0, len(sh), 16)]
    shader = bytearray(next((x for x in cand if x[8] == 1 and x[3] == 0), cand[0]))
    shader[1] = 1; shader[3] = 0; shader[7] = 1; shader[8] = 1; shader[12] = 0
    stage = chunk(0x49, np.zeros(1, '<u4').tobytes()) + chunk(0x4A, np.stack([uv[:, 0], 1.0 - uv[:, 1]], 1).astype('<f4').tobytes())
    mpass = chunk(0x39, struct.pack('<I', 0)) + chunk(0x3A, struct.pack('<I', 0)) + chunk(0x48, stage, True)
    body = chunk(0x1F, bytes(hdr)) + chunk(0x02, p32.tobytes()) + chunk(0x03, n32.tobytes()) + chunk(0x20, tri.tobytes())
    body += (chunk(0x22, np.arange(len(pos), dtype='<u4').tobytes()) + chunk(0x28, struct.pack('<IIII', 1, 1, 1, 1))
             + chunk(0x2A, bytes(vm), True) + chunk(0x29, bytes(shader))
             + chunk(0x30, chunk(0x31, chunk(0x32, texname.encode() + b'\0'), True), True) + chunk(0x38, mpass, True))
    return chunk(0x00, body, True)


def frame_geometry():
    """The casing's front frame: an outer and inner rectangle in the monitor's plane, with back and inner sides."""
    c = np.array([4.374, 8.750, 2.380]); u = np.array([-.766, -.6428, 0])
    v = np.array([-.1942, .2314, .9533]); n = np.array([-.6128, .7303, -.3021])
    at = lambda a, b, d: c + u * a + v * b + n * d
    outer = [(-.616, -.224, .036), (.612, -.224, .036), (.612, .233, .036), (-.616, .233, .036)]
    inner = [(-.552, -.191, .036), (.552, -.191, .036), (.552, .191, .036), (-.552, .191, .036)]
    back = [(a, b, -.06) for a, b, d in outer]
    deep = [(a, b, -.004) for a, b, d in inner]
    V, T, N, U = [], [], [], []

    def quad(a, b, d, e):
        k = len(V)
        q = [at(*x) for x in (a, b, d, e)]
        V.extend(q)
        f = np.cross(q[1] - q[0], q[2] - q[0])
        N.extend([f / np.linalg.norm(f)] * 4)
        U.extend([(x[0] * .6 + .5, x[1] * .6 + x[2] * .6 + .5) for x in (a, b, d, e)])
        T.extend([(k, k + 1, k + 2), (k, k + 2, k + 3)])
    for i in range(4):
        j = (i + 1) % 4
        quad(outer[i], outer[j], inner[j], inner[i])
        quad(back[i], back[j], outer[j], outer[i])
        quad(inner[i], inner[j], deep[j], deep[i])
    V, T, N, U = np.array(V), np.array(T), np.array(N), np.array(U)
    if N[0] @ n < 0:
        T = T[:, ::-1]; N = -N
    return V, N, U, T


def build(raw):
    P = {}
    for t, o, s in chunks(raw):
        if t == 0:
            for t2, o2, s2 in chunks(raw, o + 8, o + 8 + s):
                if t2 == 0x1F:
                    P[cstr(raw[o2 + 8 + 8:o2 + 8 + 24]).upper()] = raw[o:o + 8 + s]
    proto = P['WEP#PCT3FRA']
    sub = {t: proto[o + 8:o + 8 + s] for t, o, s in chunks(proto, 8, len(proto))}
    box = cstr(sub[0x1F][24:40])
    V, N, U, T = frame_geometry()
    mesh = mesh_chunk(box, 'WEP#MON02F', proto, V, N, U, T, 'WP_wall01.tga', 0, 0x20)
    out = b''
    for t, o, s in chunks(raw):
        if t != 0x700:
            out += raw[o:o + 8 + s]
            continue
        body = b''
        for t2, o2, s2 in chunks(raw, o + 8, o + 8 + s):
            if t2 != 0x702:
                body += raw[o2:o2 + 8 + s2]
                continue
            arr = b''
            for t3, o3, s3 in chunks(raw, o2 + 8, o2 + 8 + s2):
                d = raw[o3 + 8:o3 + 8 + s3]
                arr += chunk(0x703, struct.pack('<I', struct.unpack_from('<I', d)[0] + 1) + d[4:]) if t3 == 0x703 else raw[o3:o3 + 8 + s3]
            arr += chunk(0x704, struct.pack('<I', 0) + (box + '.WEP#MON02F').encode('latin1')[:31].ljust(32, b'\0'))
            body += chunk(0x702, arr, True)
        out += mesh + chunk(0x700, body, True)
    return out
