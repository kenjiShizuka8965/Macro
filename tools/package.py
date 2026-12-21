#!/usr/bin/env python3
"""Package a MacroEngine game for players: Linux (tar.gz + AppDir/AppImage), Windows (zip), macOS (.app in a zip), Web.

    python3 tools/package.py --game ../TurboRacers --name "Turbo Racers" --version 1.0.0 --platform linux
    python3 tools/package.py --game ../TurboRacers --platform windows      # cross-builds with zig, zips the result
    python3 tools/package.py --game ../TurboRacers --platform macos        # run on a Mac (needs the Apple SDK)
    python3 tools/package.py --game ../TurboRacers --platform web          # zig build web, zips zig-out/web

Steps: build the game project (zig build -Doptimize=fast [-Dtarget=...] --prefix <tmp>, or --no-build to use what is
there), copy only what a player needs - the host executable, the game library, assets/ (and engine_assets/ when
present) - never user/ (saves, settings), tools (turbo_train, arcade_soak, libmacro_sim) or debug files - then
write the platform's wrapper and a SHA-256 list. Output: dist/<Name>-<version>-<platform>.<ext>.

macOS: the host finds its game files in Contents/Resources (apps/host); the game dylib is signed ad hoc
(codesign -s -) so Gatekeeper on the same machine accepts it - distribution needs a Developer ID + notarisation.
Linux AppImage: made when appimagetool is on PATH, else the AppDir is left in dist/ to run as is.
"""
import argparse
import hashlib
import os
import platform as host_platform
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile
import zipfile

TARGETS = {"linux": "x86_64-linux-gnu", "windows": "x86_64-windows-gnu", "macos": "aarch64-macos"}
SKIP = re.compile(r"^(user|zig-cache|\.zig-cache)$|turbo_train|arcade_soak|macro_sim|\.pdb$|\.lib$|\.a$|\.debug$")


def run(cmd, cwd):
    print("+", " ".join(cmd))
    subprocess.run(cmd, cwd=cwd, check=True)


def build(game, plat, prefix):
    cmd = ["zig", "build", "-Doptimize=fast", "--prefix", prefix]
    if plat == "web":
        cmd.insert(2, "web")
    elif not (plat == host_os()):
        cmd.append("-Dtarget=" + TARGETS[plat])
    run(cmd, game)


def host_os():
    return {"Linux": "linux", "Windows": "windows", "Darwin": "macos"}.get(host_platform.system(), "linux")


def player_files(bin_dir):
    """(source, relative path) of every file a player needs."""
    out = []
    for name in sorted(os.listdir(bin_dir)):
        if SKIP.search(name):
            continue
        src = os.path.join(bin_dir, name)
        if os.path.isdir(src):
            if name not in ("assets", "engine_assets", "licenses"): # (licenses/: the notices every build must carry)
                continue
            for root, _, files in os.walk(src):
                for f in files:
                    full = os.path.join(root, f)
                    out.append((full, os.path.relpath(full, bin_dir)))
        else:
            out.append((src, name))
    return out


def host_exe(files, plat):
    exes = [rel for src, rel in files if os.sep not in rel and os.access(src, os.X_OK) and not rel.endswith((".so", ".dylib", ".dll"))]
    if plat == "windows":
        exes = [rel for _, rel in files if rel.endswith(".exe")]
    if len(exes) != 1:
        sys.exit(f"expected one host executable in the build, found {exes}")
    return exes[0]


def copy_all(files, dest):
    for src, rel in files:
        to = os.path.join(dest, rel)
        os.makedirs(os.path.dirname(to), exist_ok=True)
        shutil.copy2(src, to)


def sha_list(root):
    lines = []
    for r, _, fs in os.walk(root):
        for f in sorted(fs):
            p = os.path.join(r, f)
            lines.append(f"{hashlib.sha256(open(p, 'rb').read()).hexdigest()}  {os.path.relpath(p, root)}")
    return "\n".join(sorted(lines, key=lambda l: l.split("  ", 1)[1])) + "\n"


def zip_dir(root, out, top):
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED) as z:
        for r, _, fs in os.walk(root):
            for f in fs:
                p = os.path.join(r, f)
                info = zipfile.ZipInfo.from_file(p, os.path.join(top, os.path.relpath(p, root)))
                with open(p, "rb") as fh:
                    z.writestr(info, fh.read(), zipfile.ZIP_DEFLATED)


def slug(name):
    return re.sub(r"[^A-Za-z0-9]+", "-", name).strip("-").lower()


def package_linux(files, stage, name, version, dist):
    exe = host_exe(files, "linux")
    app = os.path.join(stage, name)
    copy_all(files, app)
    with open(os.path.join(app, "SHA256SUMS"), "w") as f:
        f.write(sha_list(app))
    tgz = os.path.join(dist, f"{slug(name)}-{version}-linux-x86_64.tar.gz")
    with tarfile.open(tgz, "w:gz") as t:
        t.add(app, arcname=name)
    # AppDir: AppRun + .desktop + icon at the top, the game in usr/bin
    appdir = os.path.join(dist, f"{slug(name)}.AppDir")
    shutil.rmtree(appdir, ignore_errors=True)
    copy_all(files, os.path.join(appdir, "usr", "bin"))
    with open(os.path.join(appdir, "AppRun"), "w") as f:
        f.write(f'#!/bin/sh\nHERE="$(dirname "$(readlink -f "$0")")"\nexec "$HERE/usr/bin/{exe}" "$@"\n')
    os.chmod(os.path.join(appdir, "AppRun"), 0o755)
    with open(os.path.join(appdir, f"{slug(name)}.desktop"), "w") as f:
        f.write(f"[Desktop Entry]\nType=Application\nName={name}\nExec={exe}\nIcon={slug(name)}\nCategories=Game;\n")
    icon = next((s for s, r in files if r.endswith("icon.png")), None)
    if icon:
        shutil.copy2(icon, os.path.join(appdir, f"{slug(name)}.png"))
    else: # a 1x1 placeholder: appimagetool insists on an icon
        open(os.path.join(appdir, f"{slug(name)}.png"), "wb").write(bytes.fromhex(
            "89504e470d0a1a0a0000000d4948445200000001000000010806000000" "1f15c4890000000d49444154789c6360f8cfc0f01f0005fe02fea7d64c240000000049454e44ae426082"))
    out = [tgz]
    if shutil.which("appimagetool"):
        image = os.path.join(dist, f"{slug(name)}-{version}-x86_64.AppImage")
        run(["appimagetool", appdir, image], dist)
        out.append(image)
    else:
        out.append(appdir + " (appimagetool not found: run the AppDir's AppRun, or install appimagetool)")
    return out


def package_windows(files, stage, name, version, dist):
    host_exe(files, "windows")
    app = os.path.join(stage, name)
    copy_all(files, app)
    with open(os.path.join(app, "SHA256SUMS.txt"), "w") as f:
        f.write(sha_list(app))
    out = os.path.join(dist, f"{slug(name)}-{version}-windows-x64.zip")
    zip_dir(app, out, name)
    return [out]


def package_macos(files, stage, name, version, dist):
    exe = host_exe(files, "macos")
    app = os.path.join(stage, f"{name}.app")
    contents = os.path.join(app, "Contents")
    os.makedirs(os.path.join(contents, "MacOS"))
    shutil.copy2([s for s, r in files if r == exe][0], os.path.join(contents, "MacOS", exe))
    copy_all([(s, r) for s, r in files if r != exe], os.path.join(contents, "Resources")) # dylib + assets: the host looks here
    bundle_id = "com.macroengine." + slug(name).replace("-", "")
    with open(os.path.join(contents, "Info.plist"), "w") as f:
        f.write(f"""<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
<key>CFBundleName</key><string>{name}</string>
<key>CFBundleDisplayName</key><string>{name}</string>
<key>CFBundleIdentifier</key><string>{bundle_id}</string>
<key>CFBundleVersion</key><string>{version}</string>
<key>CFBundleShortVersionString</key><string>{version}</string>
<key>CFBundleExecutable</key><string>{exe}</string>
<key>CFBundlePackageType</key><string>APPL</string>
<key>LSMinimumSystemVersion</key><string>11.0</string>
<key>NSHighResolutionCapable</key><true/>
<key>NSMicrophoneUsageDescription</key><string>Voice chat and microphone input in games.</string>
<key>LSApplicationCategoryType</key><string>public.app-category.games</string>
</dict></plist>
""")
    if host_os() == "macos" and shutil.which("codesign"):
        for r, _, fs in os.walk(os.path.join(contents, "Resources")):
            for f in fs:
                if f.endswith(".dylib"):
                    run(["codesign", "--force", "-s", "-", os.path.join(r, f)], stage)
        run(["codesign", "--force", "-s", "-", app], stage)
    out = os.path.join(dist, f"{slug(name)}-{version}-macos.zip")
    zip_dir(app, out, f"{name}.app")
    return [out]


def package_web(web_dir, stage, name, version, dist):
    out = os.path.join(dist, f"{slug(name)}-{version}-web.zip")
    keep = os.path.join(stage, "web")
    shutil.copytree(web_dir, keep, ignore=shutil.ignore_patterns("serve_web.py"))
    with open(os.path.join(keep, "SHA256SUMS"), "w") as f:
        f.write(sha_list(keep))
    zip_dir(keep, out, slug(name))
    return [out + "  (serve over HTTPS with COOP/COEP headers for the threaded build; see apps/web)"]


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--game", default=os.path.join(os.path.dirname(__file__), "..", "..", "TurboRacers"))
    ap.add_argument("--name", default="Turbo Racers")
    ap.add_argument("--version", default="0.1.0")
    ap.add_argument("--platform", choices=["linux", "windows", "macos", "web"], default=host_os())
    ap.add_argument("--no-build", action="store_true", help="package the game's existing zig-out instead of building")
    ap.add_argument("--dist", default="dist")
    a = ap.parse_args()
    if not re.fullmatch(r"[0-9A-Za-z.\-+]+", a.version):
        sys.exit("--version: letters, digits and . - + only")
    game = os.path.abspath(a.game)
    dist = os.path.abspath(a.dist)
    os.makedirs(dist, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        prefix = os.path.join(game, "zig-out") if a.no_build else os.path.join(tmp, "prefix")
        if not a.no_build:
            build(game, a.platform, prefix)
        stage = os.path.join(tmp, "stage")
        os.makedirs(stage)
        if a.platform == "web":
            out = package_web(os.path.join(prefix, "web"), stage, a.name, a.version, dist)
        else:
            files = player_files(os.path.join(prefix, "bin"))
            out = {"linux": package_linux, "windows": package_windows, "macos": package_macos}[a.platform](files, stage, a.name, a.version, dist)
    for o in out:
        print("made", o)


if __name__ == "__main__":
    main()
