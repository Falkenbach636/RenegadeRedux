# Stages the setup payload into setup/installer/stage and compiles setup/out/OpenW3D-Setup.exe.
# The setup holds no game data: the player's own Renegade install is copied and processed at install time.
#
# python -I build.py --build <folder with renegade.exe> --streamline <Streamline SDK> --fidelityfx <FidelityFX SDK>
#                    --vcpkg-share <vcpkg installed/x64-windows/share> --dl <downloads> --renegade <Renegade install>
# <downloads> holds is6/ (Inno Setup 6), py/ (Python 3.15.3 embeddable zip, x64) and wheels/ (NumPy 2.5.5, Pillow
# 13.0.0, cp315 win_amd64). setup/hd needs realesrgan/ and texconv/, see setup/README.md.
import argparse, os, shutil, subprocess, sys, zipfile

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

def main():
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
        shutil.copytree(hd_src, hd_dst, ignore=shutil.ignore_patterns("__pycache__", "*.pyc", "work", "out", "test*", ".git*"))
        print("HD: packaged setup/hd")
    # Original files to copy from the player's install (verified against the 2nd build)
    with open(os.path.join(HERE, "origfiles.txt")) as f:
        orig = [l.strip() for l in f if l.strip()]
    with open(os.path.join(STAGE, "origfiles.iss"), "w", encoding="utf-8") as f:
        for r in orig:
            r = r.replace("/", "\\")
            d = os.path.dirname(r)
            dest = "{app}\\" + d if d else "{app}"
            f.write(f'Source: "{{code:SrcDir}}\\{r}"; DestDir: "{dest}"; '
                    f'Flags: external skipifsourcedoesntexist onlyifdoesntexist ignoreversion\n')
    with open(os.path.join(STAGE, "origlist.txt"), "w", newline="\r\n") as f:
        f.write("\n".join(r.replace("/", "\\") for r in orig) + "\n")
    os.makedirs(OUT, exist_ok=True)
    r = subprocess.run([ISCC, "/Q", "/O" + OUT, "/DSourceURL=" + SOURCE_URL, os.path.join(HERE, "OpenW3D.iss")])
    if r.returncode:
        sys.exit(r.returncode)
    # Hard rule check: no payload file may match a file of the Renegade install or of its archives.
    sys.exit(subprocess.run([sys.executable, "-I", os.path.join(HERE, "tools", "payload_check.py"), _o.renegade]).returncode)

if __name__ == "__main__":
    main()
