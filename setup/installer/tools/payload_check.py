# Final check: hash every file of the setup payload (setup/installer/stage = the [Files] sources) against every
# file of the original Renegade install and every member of its MIX1 archives (nested ones too).
# Usage: python -I payload_check.py <renegade_install>   -> prints matches; exit 1 if any.
import hashlib, os, struct, sys

HERE = os.path.dirname(os.path.abspath(__file__))
STAGE = os.path.join(os.path.dirname(HERE), "stage")
SRC = sys.argv[1]

def sha(b):
    return hashlib.sha256(b).hexdigest()

def mix_members(data, where, out):
    try:
        _, hoff, noff = struct.unpack_from("<4sII", data, 0)
        (n,) = struct.unpack_from("<I", data, hoff)
        infos = [struct.unpack_from("<III", data, hoff + 4 + i * 12) for i in range(n)]
        p = noff + 4
        names = []
        for _ in range(n):
            l = data[p]; names.append(data[p + 1:p + l].split(b"\0")[0].decode("latin-1")); p += 1 + l
    except Exception as e:
        print("WARN unreadable archive", where, e); return
    for (crc, off, size), name in zip(infos, names):
        b = data[off:off + size]
        out.setdefault(sha(b), []).append(where + "/" + name)
        if b[:4] == b"MIX1":
            mix_members(b, where + "/" + name, out)

ref, members = {}, 0
for d, _, fs in os.walk(SRC):
    for f in fs:
        p = os.path.join(d, f)
        with open(p, "rb") as fh:
            b = fh.read()
        rel = os.path.relpath(p, SRC)
        ref.setdefault(sha(b), []).append(rel)
        if b[:4] == b"MIX1":
            before = sum(len(v) for v in ref.values())
            mix_members(b, rel, ref)
            members += sum(len(v) for v in ref.values()) - before
payload = []
for d, _, fs in os.walk(STAGE):
    for f in fs:
        payload.append(os.path.join(d, f))
hits = empty = 0
for p in payload:
    with open(p, "rb") as fh:
        b = fh.read()
    if not b:  # zero-byte files (py.typed, empty __init__.py) carry no content; the archives have empty members too
        empty += 1
        continue
    h = sha(b)
    if h in ref:
        hits += 1
        print("MATCH", os.path.relpath(p, STAGE), "==", ref[h][:3])
print(f"payload files {len(payload)}; reference: {sum(len(v) for v in ref.values()) - members} install files + "
      f"{members} archive members ({len(ref)} distinct hashes); matches {hits} (zero-byte payload files not compared: {empty})")
sys.exit(1 if hits else 0)
