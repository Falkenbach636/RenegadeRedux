# Stages the setup payload into setup/installer/stage and compiles setup/out/OpenW3D-Setup.exe.
# The setup holds no game data: the player's own Renegade install is copied and processed at install time.
#
# python -I build.py --build <folder with renegade.exe> --streamline <Streamline SDK> --fidelityfx <FidelityFX SDK>
#                    --vcpkg-share <vcpkg installed/x64-windows/share> --dl <downloads> --renegade <Renegade install>
# <downloads> holds is6/ (Inno Setup 6), py/ (Python 3.15.3 embeddable zip, x64) and wheels/ (NumPy 2.5.5, Pillow
# 13.0.0, cp315 win_amd64). setup/hd needs realesrgan/ and texconv/, see setup/README.md.
import argparse, hashlib, json, os, shutil, subprocess, sys, zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
SETUP = os.path.dirname(HERE)
REPO = os.path.dirname(SETUP)
_ap = argparse.ArgumentParser()
for _a in ("build", "streamline", "fidelityfx", "vcpkg-share", "dl", "renegade"):
    _ap.add_argument("--" + _a, required=True)
_ap.add_argument("--out", default=os.path.join(SETUP, "out"))
_o = _ap.parse_args()
REL, SL, FFX, VCS, DL, OUT = map(os.path.abspath, (_o.build, _o.streamline, _o.fidelityfx, _o.vcpkg_share, _o.dl, _o.out))
STAGE = os.path.join(HERE, "stage")
APP = os.path.join(STAGE, "app")
ISCC = os.path.join(DL, "is6", "ISCC.exe")

OURS = ["renegade.exe", "renegadeserver.exe", "scripts.dll", "bandtest.dll", "launcher.exe",
        "OpenAL32.dll", "avcodec-63.dll", "avformat-63.dll", "avutil-61.dll", "swresample-7.dll",
        "swscale-10.dll", "fmt.dll"]
# Fill in before publishing: the public repository with the OpenW3D source code (GPL v3).
with open(os.path.join(SETUP, "VERSION")) as _f:     # the one place for the version number
    VERSION = _f.read().strip()
SOURCE_URL = "https://github.com/Falkenbach636/RenegadeRedux"
# Streamline (MIT-style). sl.dlss.dll is only installed with the DLSS option (useless without nvngx_dlss.dll).
SDKFILES = [(SL, "bin/x64/" + f) for f in ["sl.common.dll", "sl.interposer.dll", "sl.pcl.dll", "sl.reflex.dll"]]
# NOT in the setup: nvngx_dlss.dll (NVIDIA) and amd_fidelityfx_*.dll (AMD); the setup downloads them from the vendors
# when the player picks the option (URLs and SHA-256 pinned in OpenW3D.iss). Only their plain licence texts are here.
OPTFILES = {"dlss/sl.dlss.dll": os.path.join(SL, "bin", "x64", "sl.dlss.dll")}
VENDOR_LICENSES = {"nvngx_dlss.license.txt": os.path.join(SL, "bin", "x64", "nvngx_dlss.license.txt"),
                   "AMD-FidelityFX-license.txt": os.path.join(FFX, "docs", "license.md")}
LICENSES = {
    "FFmpeg-LGPL-2.1.txt": os.path.join(VCS, "ffmpeg", "copyright"),
    "OpenAL-Soft-COPYING.txt": os.path.join(VCS, "openal-soft", "copyright"),
    "fmt-LICENSE.txt": os.path.join(VCS, "fmt", "copyright"),
    "NVIDIA-Streamline-license.txt": os.path.join(SL, "license.txt"),
    "NVIDIA-Streamline-3rd-party-licenses.md": os.path.join(SL, "3rd-party-licenses.md"),
    "OpenW3D-LICENSE.md": os.path.join(REPO, "LICENSE.md"),
}
PYZIP = os.path.join(DL, "py", "python-3.15.3-embed-amd64.zip")
WHEELS = [os.path.join(DL, "wheels", w) for w in ["numpy-2.5.5-cp315-cp315-win_amd64.whl",
                                                  "pillow-13.0.0-cp315-cp315-win_amd64.whl"]]

def cp(src, dst):
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    shutil.copy2(src, dst)

def hd_version():
    """setup/hd/hd_version.txt: "<version> <digest of the generator> <first version that make_hd.py --repair can bring up to
    date>". The digest only makes sure that a change of the generator is not forgotten: a new version makes every player
    repair the HD textures or generate them again."""
    h = hashlib.sha256()
    for f in ("hd_recipe.json", "hd_fx.py", "hd_materials.py", "hd_mips.py", "hd_monitor.py", "make_hd.py"):
        with open(os.path.join(SETUP, "hd", f), "rb") as fh:
            h.update(fh.read().replace(b"\r\n", b"\n"))
    with open(os.path.join(SETUP, "hd", "hd_version.txt")) as f:
        version, digest, repair_from = f.read().split()
    if digest != h.hexdigest()[:16]:
        sys.exit("setup/hd has changed. If the HD textures or material maps come out differently, raise the version in "
                 f"hd_version.txt; in any case write this digest there: {h.hexdigest()[:16]}")
    return ["/DHDVersion=" + version, "/DHDRepairFrom=" + repair_from]

def file_lists():
    """tools/files.txt, origlist.txt and hdlist.txt: what the setup may replace or remove in an update or uninstall."""
    def write(name, lines, head=""):
        with open(os.path.join(APP, "tools", name), "w", encoding="utf-8", newline="\r\n") as f:
            f.write(head + "\n".join(l.replace("/", "\\") for l in lines) + "\n")
    ours = ["tools/files.txt", "tools/origlist.txt", "tools/hdlist.txt"] + [os.path.basename(f) for f in OPTFILES]
    for d, _, fs in os.walk(APP):
        ours += [os.path.relpath(os.path.join(d, f), APP).replace("\\", "/") for f in fs]
    ours.remove("openw3d.ini")      # belongs to the player
    tag = ".cpython-" + "".join(os.path.basename(PYZIP).split("-")[1].split(".")[:2]) + ".pyc"
    ours += [os.path.dirname(f) + "/__pycache__/" + os.path.basename(f)[:-3] + tag for f in ours if f.endswith(".py")]
    with open(os.path.join(HERE, "origfiles.txt")) as f:
        orig = [l.strip() for l in f if l.strip()]
    with open(os.path.join(SETUP, "hd", "hd_recipe.json"), encoding="utf-8") as f:
        recipe = json.load(f)
    hd = [f"Data/HD/{s}.dds" for s in recipe["hd"]] + [f"Data/HD/materials/{s}_mat.png" for s in recipe["materials"]]
    hd += ["Data/HD/materials/materials.txt", "Data/HD/materials/materials.json", "Data/mgwep_ag_2.w3d"]
    write("files.txt", sorted(ours), f"; version {VERSION}\n")
    write("origlist.txt", orig)
    write("hdlist.txt", hd)
    return orig

def user_name_in(root):
    """Payload files that contain the name of the Windows user, usually in paths left by the compiler."""
    user = os.path.basename(os.path.expanduser("~")).lower()
    pats = [("\\" + user).encode(), ("/" + user).encode(), user.encode("utf-16-le")]
    hits = []
    for d, _, fs in os.walk(root):
        for f in fs:
            with open(os.path.join(d, f), "rb") as fh:
                b = fh.read().lower()
            if any(p in b for p in pats):
                hits.append(f)
    return hits

def main():
    hdver = hd_version()
    if os.path.isdir(STAGE):
        shutil.rmtree(STAGE)
    for f in OURS:
        cp(os.path.join(REL, f), os.path.join(APP, f))
    for base, rel in SDKFILES:
        cp(os.path.join(base, rel), os.path.join(APP, os.path.basename(rel)))
    cp(os.path.join(HERE, "files", "openw3d.ini"), os.path.join(APP, "openw3d.ini"))
    with open(os.path.join(HERE, "files", "THIRD-PARTY-NOTICES.txt"), encoding="utf-8") as f:
        notices = f.read().replace("{{SOURCE_URL}}", SOURCE_URL)
    with open(os.path.join(APP, "THIRD-PARTY-NOTICES.txt"), "w", encoding="utf-8", newline="\r\n") as f:
        f.write(notices)
    for rel, src in OPTFILES.items():
        cp(src, os.path.join(STAGE, "opt", rel))
    for name, src in VENDOR_LICENSES.items():  # UTF-8 with BOM so the wizard's licence pages show them correctly
        with open(src, encoding="utf-8") as f:
            txt = f.read()
        os.makedirs(os.path.join(STAGE, "opt"), exist_ok=True)
        with open(os.path.join(STAGE, "opt", name), "w", encoding="utf-8-sig", newline="\r\n") as f:
            f.write(txt)
    cp(os.path.join(REPO, "LICENSE.md"), os.path.join(APP, "LICENSE.md"))
    for name, src in LICENSES.items():
        cp(src, os.path.join(APP, "licenses", name))
    extra = os.path.join(HERE, "files", "licenses")
    for name in os.listdir(extra):
        cp(os.path.join(extra, name), os.path.join(APP, "licenses", name))
    # Embedded Python + numpy + Pillow
    py = os.path.join(APP, "tools", "python")
    with zipfile.ZipFile(PYZIP) as z:
        z.extractall(py)
    sp = os.path.join(py, "Lib", "site-packages")
    for w in WHEELS:
        with zipfile.ZipFile(w) as z:
            z.extractall(sp)
    pth = [f for f in os.listdir(py) if f.endswith("._pth")][0]
    with open(os.path.join(py, pth), "a", newline="\r\n") as f:
        f.write("Lib\\site-packages\n")
    cp(os.path.join(sp, "numpy-2.5.5.dist-info", "licenses", "LICENSE.txt"), os.path.join(APP, "licenses", "numpy-LICENSE.txt"))
    cp(os.path.join(sp, "pillow-13.0.0.dist-info", "licenses", "LICENSE"), os.path.join(APP, "licenses", "Pillow-LICENSE.txt"))
    # HD generator
    hd_src = os.path.join(SETUP, "hd")
    hd_dst = os.path.join(APP, "tools", "hd")
    if os.path.isfile(os.path.join(hd_src, "make_hd.py")):
        shutil.copytree(hd_src, hd_dst, ignore=shutil.ignore_patterns("__pycache__", "*.pyc", "work", "out", "test*", ".*"))
        print("HD: packaged setup/hd")
    # Original files to copy from the player's install (verified against the 2nd build). uninsneveruninstall: only the
    # setup's own code removes them, and never through a link that leads out of the game folder.
    orig = file_lists()
    with open(os.path.join(STAGE, "origfiles.iss"), "w", encoding="utf-8") as f:
        for r in orig:
            r = r.replace("/", "\\")
            d = os.path.dirname(r)
            dest = "{app}\\" + d if d else "{app}"
            f.write(f'Source: "{{code:SrcDir}}\\{r}"; DestDir: "{dest}"; '
                    f'Flags: external skipifsourcedoesntexist onlyifdoesntexist ignoreversion uninsneveruninstall; Check: CopyOrig\n')
    os.makedirs(OUT, exist_ok=True)
    r = subprocess.run([ISCC, "/Q", "/O" + OUT, "/DSourceURL=" + SOURCE_URL, *hdver, os.path.join(HERE, "OpenW3D.iss")])
    if r.returncode:
        sys.exit(r.returncode)
    # Hard rule check: no payload file may match a file of the Renegade install or of its archives.
    rc = subprocess.run([sys.executable, "-I", os.path.join(HERE, "tools", "payload_check.py"), _o.renegade]).returncode
    named = user_name_in(STAGE)
    if named:
        print("DO NOT PUBLISH: your Windows user name is in " + ", ".join(named) + ". Build them in a neutral folder.")
    sys.exit(rc or (3 if named else 0))

if __name__ == "__main__":
    main()
