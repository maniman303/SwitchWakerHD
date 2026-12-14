#!/usr/bin/env python3
"""SwitchWakerHD: build the game for the Switch from your own dump and lay out an SD card folder.

No game files, code or keys come with this repository or its releases. This script does every step on
your computer, from your own legally dumped copy (The Wind Waker HD, version 0: USA, title
00050000-10143500, or Europe, title 00050000-10143600):

  1. extracts the disc image (.wux/.wud) into build/sd-game/ (or takes an already extracted folder);
  2. checks that code/cking.rpx is the version the port is made for, and content/ against that version's list
     of files (a missing or damaged file is a warning: the game may crash where it needs it);
  3. translates the game's PowerPC code to C (tools/recomp/recomp.py -> build/gen/);
  4. builds the Switch homebrew with the pinned devkitPro toolchain (tools/switch/build_switch.py ->
     build/switch-dk/wwhd.nro; docs/pinned-toolchain-plan.md);
  5. writes OUT/switch/wwhd/ (wwhd.nro, game/, with the code mods, with --ptbr translation/): copy OUT's contents to
     the root of the SD card. The HD minimap is always built in (switched off by default).

usage:
  make_sd.py --image GAME.wux [--out DIR]     disc key: GAME.key next to the image (16 bytes or 32 hex digits);
                                              common key: WIIU_COMMON_KEY (32 hex digits) or common.key
                                              next to the image or in the current folder
  make_sd.py --wua GAME.wua [--out DIR]       a Cemu Wii U archive (no keys; needs Python 3.14+ or: pip install zstandard)
  make_sd.py --game-dir EXTRACTED [--out DIR] a folder with code/, content/, meta/ (e.g. from Cemu's
                                              mlc01/usr/title/00050000/10143500 or 10143600, without the update)
  The graphics (shadercache_dksh.bin) are prepared by default: from this release's shader template, downloaded
  from its GitHub release (shader-template.sealed: shader states without game code, opened with your dump's files;
  none there, or offline: the console compiles them as it always did).
  options: --shaders FILE                     prepare them from FILE instead: the release's template downloaded by
                                              hand, or your console's shader manifest (sdmc:/switch/wwhd/
                                              shader_manifest.bin, after playing a while): the shaders in it, and
                                              guesses for the places not in it (a shadercache_gl.bin is still
                                              accepted: its sources only)
           --no-shaders                       do not prepare them (the console compiles them)
  The game code is optimised with this release's PGO profile for your dump's region when the release has one
  (pgo-profile-USA.zip / -EU.zip: counts of which branches the game takes, measured on a console, no game code;
  docs/pgo-release-plan.md); none there, or offline: a normal build.
           --no-pgo                           a normal build, without the profile
           --jobs N                           parallel compiles (each needs ~1.5 GB of memory)
           --guest-mod PACKAGE                an additional code mod (Mod SDK v2) built into the NRO: its id in the mod
                                              catalogue (downloaded, e.g. gc-minimap), its .zip or its folder, or a
                                              vendored submodule mod; repeat for more (tools/switch/guest_mods.py).
                                              The HD minimap is always built in; this flag is not needed for it.
           --gc-game PATH                     your GameCube Wind Waker (.iso/.gcm/.rvz or extracted), for mods
                                              whose setup reads it (the GameCube sea minimap)
           --mod-option ID.KEY=VALUE          a mod's option (e.g. gc-minimap.size=260); repeat for more
           --guest-mod-off ID                 an additional --guest-mod built in switched off: the player turns it on
                                              in the game's menu (Mods > Built-in). The HD minimap is off by default.
           --ptbr DOWNLOAD                    Brazilian Portuguese: Triforce-Heroes' fan translation as downloaded
                                              from their page (the .rar, its extracted folder or its .pack), rebuilt
                                              on your own English pack (tools/switch/ptbr_pack.py) into
                                              switch/wwhd/translation/pt-BR/; the game offers it in the Language tab
                                              (docs/ptbr-translation-plan.md). Without it an earlier one is kept.
           --no-ptbr                          remove an earlier Brazilian Portuguese translation from OUT

Needs Python 3.14 with cmake and ninja (pip install cmake ninja; pycryptodome too for --image) and the internet
once, for the pinned devkitPro toolchain (devkitPro's own files, ~130 MB, kept in build/toolchain): nothing from a
devkitPro already installed. --toolchain devkitpro|docker: this computer's devkitPro or the devkitpro/devkita64
image instead (INSTALL.md).
What it makes contains the game: it is for your own console only; do not share it.
"""
import argparse
import json
import os
import shutil
import subprocess
import sys

sys.dont_write_bytecode = True
ROOT = os.path.normpath(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", ".."))
sys.path.insert(0, os.path.join(ROOT, "tools", "installer"))
import setup  # noqa: E402  (the desktop installer's game checks: same title, same version)
sys.path.insert(0, os.path.join(ROOT, "tools", "switch"))
import game_files  # noqa: E402  (content/ against the build's list)


def fail(msg):
    sys.exit("\nmake_sd: " + msg)


def step(n, text):
    print("\n[%d/5] %s" % (n, text), flush=True)


def run(cmd, env=None, ok=(0,)):
    print("  $ " + " ".join(cmd), flush=True)
    rc = subprocess.call(cmd, cwd=ROOT, env=env)
    if rc not in ok:
        # (a Windows program that cannot start, e.g. a missing DLL, exits with 0xC0000135 and prints nothing)
        fail("this step failed (exit code %s; see the messages above)" % (hex(rc & 0xFFFFFFFF) if rc < 0 or rc > 255 else rc))


# the shader cache's code budget: the console loads it whole into its 64 MiB of shader code memory (gfx/deko/dk.h),
# and what it compiles later goes there too (tools/switch/dksh_cache build). A whole game harvested on the console took
# 14 MiB: 24 MiB stay free.
SHADER_CODE_MIB = "40"


def ptbr(tool_args):
    """ptbr_pack.py (the Portuguese translation): its refusal becomes make_sd's own message, for the installers"""
    cmd = [sys.executable, "-I", os.path.join(ROOT, "tools", "switch", "ptbr_pack.py")] + tool_args
    print("  $ " + " ".join(cmd), flush=True)
    r = subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True, encoding="utf-8", errors="replace")
    if r.stdout:
        print(r.stdout.rstrip(), flush=True)
    if r.returncode != 0:
        why = (r.stderr.strip().splitlines() or ["exit code %d" % r.returncode])[-1].replace("ptbr: ", "", 1)
        fail("the Portuguese translation cannot be used: " + why)


# The releases the assets come from: this fork's, the ones the installers download and the in-game update check
# asks about (runtime/src/platform/update_notice_switch.cpp). (tag, asset name) -> URL.
RELEASE_ASSET = "https://github.com/maniman303/SwitchWakerHD/releases/download/%s/%s"


def release_tag():
    """this source's release tag: cmake/version.txt in a release zip (git archive fills it in: "v0.4.8"; "v0.4.7-55-g..."
    in an archive of a later commit), else the newest v* tag before this commit (a git checkout); "" when unknown"""
    import re
    try:
        with open(os.path.join(ROOT, "cmake", "version.txt")) as f:
            line = f.readline().strip()
    except OSError:
        line = ""
    if line.startswith("$Format") or not line:
        try:
            line = subprocess.run(["git", "-C", ROOT, "describe", "--tags", "--match", "v[0-9]*", "--abbrev=0"],
                                  stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, text=True).stdout.strip()
        except OSError:
            line = ""
    m = re.match(r"v\d+\.\d+\.\d+", line)
    return m.group(0) if m else ""


# The code mod that is always built into the NRO (the submodule mods/ZeldaWWHDMods/hd-minimap, built
# from source). It is switched off by default, as the installers have always built it; an explicit
# --guest-mod hd-minimap keeps the old meaning (on unless --guest-mod-off hd-minimap is also given).
DEFAULT_GUEST_MODS = ("hd-minimap",)


def effective_guest_mods(args):
    """The mods actually built in: the default HD minimap plus the --guest-mod values, without a duplicate,
    and the ones switched off (the minimap off by default unless it was named explicitly)."""
    extra = list(args.guest_mod)
    extra_ids = {guest_mod_id(p) for p in extra}
    mods = ([] if "hd-minimap" in extra_ids else list(DEFAULT_GUEST_MODS)) + extra
    off = list(args.guest_mod_off)
    if "hd-minimap" in {guest_mod_id(p) for p in mods} and "hd-minimap" not in extra_ids and "hd-minimap" not in off:
        off.insert(0, "hd-minimap")
    return mods, off


def guest_mod_id(package):
    """a --guest-mod's id: a catalogue id as it is, a .zip's or folder's from its manifest.json"""
    import zipfile
    try:
        if os.path.isdir(package):
            with open(os.path.join(package, "manifest.json"), encoding="utf-8") as f:
                return json.load(f).get("id", package)
        if os.path.isfile(package) and zipfile.is_zipfile(package):
            with zipfile.ZipFile(package) as z:
                return json.loads(z.read("manifest.json")).get("id", package)
    except (OSError, KeyError, ValueError):
        pass
    return package


def verify_guest_mods_region(mods_dir, region, gen):
    """the vendored code mods were built for the same game region as the recompiled game, and every hook they
    ask for actually landed in this build's generated code; fail rather than ship an NRO whose mod then reports
    'hook target ... is not a game function' (tools/switch/guest_mods.py, recomp.py)"""
    try:
        with open(os.path.join(mods_dir, "guest-mods.json")) as f:
            info = json.load(f)
    except (OSError, ValueError):
        return  # no mods, or nothing to check
    if info.get("build") != region:
        fail("code mods were built for %s but the game is %s; rebuild --guest-mod for this game (guest_mods.py "
             "--build %s)" % (info.get("build"), region, region))
    hooks = os.path.join(mods_dir, "hooks.txt")
    try:
        with open(hooks) as f:
            want = [int(l.split()[0], 16) for l in f if l.strip() and not l.strip().startswith("#")]
    except (OSError, ValueError):
        return
    if not want:
        return
    try:
        with open(os.path.join(gen, "table.c"), errors="replace") as f:
            table = f.read()
    except OSError:
        return
    # guestmod maps canonical hook addresses to this build's address; the generated game must carry a check there
    sys.path.insert(0, os.path.join(ROOT, "tools", "recomp"))
    from builds import by_name  # noqa: E402
    built = by_name(region)
    try:
        funcs = open(os.path.join(gen, "funcs.h"), errors="replace").read().upper()
    except OSError:
        funcs = ""
    hay = (table + funcs).upper()
    for target in want:
        mapped = built.code(target) if built is not None else target
        forms = {"0x%08X" % target, "%08X" % target, "0x%08X" % mapped, "%08X" % mapped}
        if not any(f.upper() in hay for f in forms):
            fail("hook target %08X is not in this build's generated game code (%s); rebuild --guest-mod for this "
                 "game region (guest_mods.py --build %s) and recompile build/gen" % (target, region, region))


def release_template():
    """this release's shader template (issue #88): shader-template.sealed of its GitHub release, checked against its
    .sha256 and kept in build/; None (with a note) when there is none or it cannot be downloaded: the console then
    compiles the graphics itself"""
    import hashlib
    import guest_mods
    tag = release_tag()
    if not tag:
        print("  (no release version known: the graphics are not prepared; --shaders FILE to give a template)")
        return None
    out = os.path.join(ROOT, "build", "shader-template-%s.sealed" % tag)
    if os.path.isfile(out):
        return out
    url = RELEASE_ASSET % (tag, "shader-template.sealed")
    try:
        data = guest_mods.fetch(url, 64 << 20)
        want = guest_mods.fetch(url + ".sha256", 4096).decode("ascii", "replace").split()[0].lower()
    except (guest_mods.Fail, IndexError) as e:
        print("  (no graphics template for %s: %s; the console compiles the graphics as you play)" % (tag, e))
        return None
    if hashlib.sha256(data).hexdigest() != want:
        print("  (the downloaded graphics template does not match its .sha256: not used)")
        return None
    os.makedirs(os.path.dirname(out), exist_ok=True)
    with open(out, "wb") as f:
        f.write(data)
    print("  graphics template of %s: %s" % (tag, out))
    return out


PGO_DIR = os.path.join("build", "pgo-release")  # relative to ROOT: the same for the container (/src) and the native builds


def release_pgo(region):
    """this release's PGO profile for `region` (issue #90): pgo-profile-<region>.zip of its GitHub release, checked
    against its .sha256 and unpacked into PGO_DIR. True when the build can use it; False (with a note) when there is
    none, it cannot be downloaded or it does not fit: a normal build.

    A local profile wins over the release download (the installer's local build mode, and a maintainer's own
    training): $WWHD_PGO_ZIP if set, else build/pgo-profile-<region>.zip next to this checkout (the name
    pgo_pack.py pack writes) — used only when its manifest's hot_sha256 matches this build's generated code,
    so a stale profile from another commit falls through to the release's instead of silently degrading."""
    import hashlib
    import guest_mods
    import pgo_pack
    local = os.environ.get("WWHD_PGO_ZIP") or os.path.join(ROOT, "build", pgo_pack.zip_name(region))
    if os.path.isfile(local):
        try:
            m = pgo_pack.unpack(local, os.path.join(ROOT, PGO_DIR), region)
        except pgo_pack.Fail as e:
            print("  (the local PGO profile %s cannot be used: %s; trying the release's)" % (local, e))
        else:
            import players_gen
            fp, _ = players_gen.hot_fingerprint(os.path.join(ROOT, "build", "gen"))
            if fp == m.get("hot_sha256"):
                print("  PGO profile (local %s) for the %s game (%d files, %s)" % (local, region, len(m["files"]), m["compiler"]))
                print("[pgo] using local %s %d %s" % (region, len(m["files"]), m["compiler"]), flush=True)  # the installer's PGO step
                return True
            print("  (the local PGO profile %s does not fit this build's generated code: trying the release's)" % local)
    tag = release_tag()
    if not tag:
        print("  (no release version known: a normal build, without the PGO profile)")
        print("[pgo] notused no-release-tag", flush=True)
        return False
    name = pgo_pack.zip_name(region)
    cached = os.path.join(ROOT, "build", "pgo-profile-%s-%s.zip" % (tag, region))
    print("[pgo] checking %s %s" % (tag, region), flush=True)  # the installer's PGO step (a download may follow)
    if not os.path.isfile(cached):
        url = RELEASE_ASSET % (tag, name)
        try:
            data = guest_mods.fetch(url, 64 << 20)
            want = guest_mods.fetch(url + ".sha256", 4096).decode("ascii", "replace").split()[0].lower()
        except (guest_mods.Fail, IndexError) as e:
            print("  (no PGO profile for %s %s: %s; a normal build)" % (tag, region, e))
            print("[pgo] notused download-failed", flush=True)
            return False
        if hashlib.sha256(data).hexdigest() != want:
            print("  (the downloaded PGO profile does not match its .sha256: a normal build)")
            print("[pgo] notused checksum", flush=True)
            return False
        os.makedirs(os.path.dirname(cached), exist_ok=True)
        with open(cached, "wb") as f:
            f.write(data)
    try:
        m = pgo_pack.unpack(cached, os.path.join(ROOT, PGO_DIR), region)
    except pgo_pack.Fail as e:
        print("  (the PGO profile of %s %s cannot be used: %s; a normal build)" % (tag, region, e))
        print("[pgo] notused unusable", flush=True)
        return False
    print("  PGO profile of %s for the %s game (%d files, %s)" % (tag, region, len(m["files"]), m["compiler"]))
    print("[pgo] using release %s %s %d %s" % (tag, region, len(m["files"]), m["compiler"]), flush=True)
    return True


def shader_cache(src, game, pinned):
    """build/shadercache_dksh.bin from the console's shader manifest (docs/shader-cache-from-dump-plan.md) or a
    shadercache_gl.bin. The files in build/shader-cache/ hold game code: they stay on this computer."""
    out = os.path.join(ROOT, "build", "shadercache_dksh.bin")
    env = dict(os.environ)
    if pinned:  # the pinned toolchain's zig (tools/switch/dksh_cache/build.py)
        tool = [sys.executable, "-I", os.path.join(ROOT, "tools", "switch", "dksh_cache", "build.py")]
    else:
        # natively when CMake, Ninja and a C++ compiler are there (on Windows devkitPro's MSYS2 ones: INSTALL.md),
        # else in a container (tools/switch/dksh_cache/build.sh)
        shell = native_shell(env) if os.name == "nt" else ["bash"]
        tool = shell + [os.path.join("tools", "switch", "dksh_cache", "build.sh")]
    with open(src, "rb") as f:
        head = f.read(8)
    template = head in (b"WSME0001", b"WWHT0003")  # the release's sealed template, or one opened (issue #88)
    if head[:4] != b"WSM1" and not template:
        run(tool + ["build", src, out], env=env)
        return out
    work = os.path.join(ROOT, "build", "shader-cache")
    os.makedirs(work, exist_ok=True)
    m, programs, gl = (os.path.join(work, n) for n in ("manifest.bin", "programs.bin", "shadercache_gl.bin"))
    script = os.path.join(ROOT, "tools", "switch", "shader_manifest.py")
    if template:
        # the template's states with the dump's programs: a manifest as the console writes it, then as below
        recorded = os.path.join(work, "template_manifest.bin")
        run([sys.executable, "-I", script, "from-template", src, game, recorded, programs])
        src = recorded
    run([sys.executable, "-I", script, "speculate", src, game, m, programs])
    # (2: a few variants failed: speculative ones whose guessed state does not fit their program)
    run(tool + ["translate", m, programs, gl], env=env, ok=(0, 2))
    run(tool + ["build", gl, out, SHADER_CODE_MIB], env=env, ok=(0, 2))
    return out


# Native build (no Docker/Podman): used when neither is installed, and on Windows whenever devkitPro is there (issue
# #22: Docker from devkitPro's MSYS2 bash got its container paths rewritten). On Windows it needs a devkitPro install
# (C:/devkitPro, https://devkitpro.org) with: pacman -S devkitA64 switch-dev deko3d uam switch-lz4 switch-zlib switch-cmake cmake make
def find_devkitpro_win():
    """C:/devkitPro (devkitPro's default), or X:/devkitPro on another fixed drive when it was installed there"""
    if os.name != "nt":
        return "C:/devkitPro"
    import string
    for letter in "C" + string.ascii_uppercase.replace("C", ""):
        root = letter + ":/devkitPro"
        if os.path.isfile(root + "/msys2/usr/bin/bash.exe"):
            return root
    return "C:/devkitPro"


DKP_WIN = find_devkitpro_win()


def have_container_engine():
    return bool(shutil.which("docker") or shutil.which("podman"))


def native_toolchain_ok():
    if os.name == "nt":
        return os.path.isdir(DKP_WIN + "/devkitA64") and os.path.isfile(DKP_WIN + "/msys2/usr/bin/bash.exe")
    return bool(os.environ.get("DEVKITPRO"))


def native_shell(env):
    """argv prefix that runs build.sh with devkitPro's own bash. On Windows a plain `bash` may be WSL's, so
    devkitPro's MSYS2 bash is used, with DEVKITPRO as MSYS2 sees it."""
    if os.name != "nt":
        return ["bash"]
    env["DEVKITPRO"] = "/opt/devkitpro"
    env["CHERE_INVOKING"] = "1"  # stay in the repository folder
    env["MSYS2_PATH_TYPE"] = "inherit"  # keep the Windows PATH
    return [DKP_WIN + "/msys2/usr/bin/bash.exe", "-l"]


def extract(image):
    try:
        import Crypto.Cipher.AES  # noqa: F401
    except ImportError:
        fail("extracting a disc image needs pycryptodome: python3 -m pip install pycryptodome")
    if not os.path.isfile(os.path.splitext(image)[0] + ".key"):
        fail("the disc key was not found: put it next to the image as %s" % (os.path.splitext(image)[0] + ".key"))
    dst = os.path.join(ROOT, "build", "sd-game")
    tmp = dst + ".partial"
    shutil.rmtree(tmp, ignore_errors=True)
    run([sys.executable, "-I", os.path.join(ROOT, "tools", "wudextract.py"), image, "extract", tmp])
    if not setup.valid_game_folder(tmp):
        fail("the extracted files are incomplete (no code/cking.rpx, content/ or meta/meta.xml)")
    shutil.rmtree(dst, ignore_errors=True)
    os.replace(tmp, dst)
    return dst


def extract_wua(archive):
    try:
        from compression import zstd  # noqa: F401  (Python 3.14 and newer)
    except ImportError:
        try:
            import zstandard  # noqa: F401
        except ImportError:
            fail("extracting a .wua needs Python 3.14 or newer, or zstandard: python -m pip install zstandard")
    dst = os.path.join(ROOT, "build", "sd-game")
    tmp = dst + ".partial"
    shutil.rmtree(tmp, ignore_errors=True)
    run([sys.executable, "-I", os.path.join(ROOT, "tools", "wuaextract.py"), archive, "extract", tmp])
    if not setup.valid_game_folder(tmp):
        fail("the extracted files are incomplete (no code/cking.rpx, content/ or meta/meta.xml)")
    shutil.rmtree(dst, ignore_errors=True)
    os.replace(tmp, dst)
    return dst


def forwarder(args, out, icon=None, pinned=False):
    """Native build, last step: the HOME-screen icon (forwarder .nsp, tools/switch/forwarder). It needs the user's
    own prod.keys, so without them it is skipped; it never fails the build, since the game does not need it."""
    print("\n[+] HOME-screen forwarder (optional)", flush=True)
    keys = os.path.abspath(args.keys or os.path.join(os.path.expanduser("~"), ".switch", "prod.keys"))
    if not os.path.isfile(keys):
        print("  skipped: no prod.keys at %s. For the .nsp that puts an icon on the HOME screen, put your console's "
              "prod.keys there (or use --keys PATH, outside this folder), then run: python "
              "tools/switch/forwarder/build_forwarder_windows.py --sd \"%s\"" % (keys, out))
    else:
        cmd = [sys.executable, "-I", os.path.join(ROOT, "tools", "switch", "forwarder",
                                                  "build_forwarder_windows.py"),
               "--keys", keys, "--sd", out]
        if pinned:
            cmd += ["--toolchain", "pinned"]  # nx-hbloader and hacBrewPack from the pinned toolchain too
        if icon:
            cmd += ["--icon", os.path.abspath(icon)]
        if subprocess.call(cmd, cwd=ROOT) != 0:
            print("  WARNING: the forwarder was not built (see above); wwhd.nro and the SD folder are fine.", flush=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    src = ap.add_mutually_exclusive_group()
    src.add_argument("--image", help="the disc image (.wux/.wud)")
    src.add_argument("--wua", help="a Cemu Wii U archive (.wua; no keys needed)")
    src.add_argument("--game-dir", help="an extracted game folder (code/, content/, meta/)")
    ap.add_argument("--out", default=os.path.join(ROOT, "build", "sd"), help="where the SD card folder goes")
    ap.add_argument("--shaders", help="prepare the graphics from this file (the release's shader-template.sealed, your "
                                      "console's shader_manifest.bin or a shadercache_gl.bin) instead of the release's "
                                      "template, downloaded by default")
    ap.add_argument("--no-shaders", action="store_true", help="do not prepare the graphics (the console compiles them)")
    ap.add_argument("--no-pgo", action="store_true", help="a normal build, without the release's PGO profile")
    ap.add_argument("--jobs", type=int, help="parallel compiles")
    ap.add_argument("--keys", help="native build: your console's prod.keys, for the HOME-screen forwarder "
                    "(default: .switch\\prod.keys in your user folder; without it the forwarder is skipped)")
    ap.add_argument("--icon", help="custom icon (TGA, PNG, JPG) for the NRO and forwarder (default: the title-screen "
                    "logo from the game's files, else its meta/iconTex.tga)")
    ap.add_argument("--no-forwarder", action="store_true", help="native build: do not build the forwarder (.nsp)")
    ap.add_argument("--name", help="custom display name for the NRO (default: Wind Waker HD)")
    ap.add_argument("--guest-mod", action="append", default=[], help="a code mod built into the NRO (catalogue id, .zip or folder)")
    ap.add_argument("--gc-game", help="your GameCube Wind Waker, for mods whose setup reads it")
    ap.add_argument("--mod-option", action="append", default=[], help="a mod's option: ID.KEY=VALUE")
    ap.add_argument("--guest-mod-off", action="append", default=[], metavar="ID",
                    help="a --guest-mod built in switched off (the game's menu turns it on)")
    ptbr_arg = ap.add_mutually_exclusive_group()
    ptbr_arg.add_argument("--ptbr", help="Triforce-Heroes' PT-BR translation download (.rar, folder or .pack)")
    ptbr_arg.add_argument("--no-ptbr", action="store_true", help="remove an earlier PT-BR translation from OUT")
    ap.add_argument("--toolchain", choices=("pinned", "devkitpro", "docker"),
                    default=os.environ.get("WWHD_TOOLCHAIN") or "pinned",
                    help="pinned (default): devkitPro's package files at the versions we build with, fetched into "
                         "build/toolchain (tools/toolchain/fetch.py), nothing from this computer's devkitPro; "
                         "devkitpro: this computer's devkitPro; docker: the devkitpro/devkita64 image (developers)")
    args = ap.parse_args()
    if not (args.image or args.wua or args.game_dir):
        ap.error("one of --image, --wua or --game-dir is required")
    pinned = args.toolchain == "pinned"
    if pinned:
        # fetch.py unpacks devkitPro's zstd packages with Python 3.14's own zstd; the build runs the cmake and ninja
        # installed next to this Python (the installers' pinned packages)
        if sys.version_info < (3, 14):
            fail("the pinned toolchain needs Python 3.14 or newer (this is %d.%d); or --toolchain devkitpro|docker"
                 % sys.version_info[:2])
        sys.path.insert(0, os.path.join(ROOT, "tools", "switch"))
        import build_switch
        build_switch.python_tool("cmake"), build_switch.python_tool("ninja")
    # WWHD_NATIVE=1 (build.sh's switch; the macOS and Linux installers set it): native even with docker/podman around
    native = not pinned and (args.toolchain == "devkitpro" or not have_container_engine() or
                             (os.name == "nt" and native_toolchain_ok()) or os.environ.get("WWHD_NATIVE") == "1")
    if native:
        if not native_toolchain_ok():
            fail("Docker or Podman is needed (the Switch toolchain runs in the devkitpro/devkita64 image), or "
                 "a native devkitPro with the Switch libraries: see INSTALL.md, \"Windows: devkitPro\"")

    # a mod's .zip or folder, or a catalogue id (guest_mods.py downloads it); the HD minimap is always
    # built in, so --guest-mod is only for additional mods
    mods, off = effective_guest_mods(args)
    mods = [os.path.abspath(p) if os.path.exists(p) else p for p in mods]
    run([sys.executable, "-I", os.path.join(ROOT, "tools", "switch", "guest_mods.py"), "--check"] +
        mods +
        (["--gc-game", os.path.abspath(args.gc_game)] if args.gc_game else []))
    if off:  # (#121) each one a built-in mod, checked before the slow steps
        known = {guest_mod_id(p) for p in mods}
        unknown = sorted(set(off) - known)
        if unknown:
            fail("--guest-mod-off %s: not among the built-in mods (%s)" % (", ".join(unknown), ", ".join(sorted(known))))
    if args.ptbr:  # the translation's download, checked before the slow steps (the wrong file picked, say)
        args.ptbr = os.path.abspath(args.ptbr)
        ptbr(["--check", args.ptbr])

    step(1, "the game files")
    if args.image:
        game = extract(os.path.abspath(args.image))
    elif args.wua:
        game = extract_wua(os.path.abspath(args.wua))
    else:
        game = os.path.abspath(args.game_dir)
    if not setup.valid_game_folder(game):
        fail("%s is not an extracted game (code/cking.rpx, content/, meta/meta.xml)" % game)
    print("  " + game)

    # the icon of the NRO and forwarder: --icon, else made from the game's files (forwarder/make_icon.py: the
    # title-screen logo over the boot screen, else meta/iconTex.tga)
    if not args.icon and not os.path.isfile(os.path.join(game, "meta", "bootTvTex.tga")) \
            and not os.path.isfile(os.path.join(game, "meta", "iconTex.tga")):
        print("  WARNING: no bootTvTex.tga or iconTex.tga in %s" % os.path.join(game, "meta"))
        print("  The disc image may not contain them. For the HOME screen icon, use --icon with an image,")
        print("  e.g. iconTex.tga from your Cemu mlc01 folder: --icon <mlc01/usr/title/.../meta/iconTex.tga>")
        print("  Or the NRO/forwarder will use a default icon.")

    step(2, "checking the game version and files")
    try:
        build = setup.check_game_version(game)
    except setup.SetupError as e:
        fail(str(e))
    print("  The Wind Waker HD (%s), version 0: OK" % build.name)
    # (a warning only: whoever changed files on purpose still gets a build)
    problems = game_files.check(game, build.name)
    if problems is None:
        print("  (no file list for %s: content/ is not checked)" % build.name)
    elif any(problems):
        print("  WARNING: game files missing or damaged: %d (content/ against the %s list):" %
              (sum(len(p) for p in problems), build.name))
        for line in game_files.report(problems):
            print("    " + line)
        print("  The game may crash where it needs them. Dump or extract the game again (or copy it again from "
              "where it is); a file you changed on purpose shows up here too.")
    else:
        print("  content/: every file as in the %s list: OK" % build.name)
    ptbr_pack = None
    if args.ptbr:  # Brazilian Portuguese on this game's own English pack (docs/ptbr-translation-plan.md)
        english = "permanent_2d_%sEnglish.pack" % ("Us" if build.name == "USA" else "Eu")
        pack_dir = os.path.join(game, "content", "Common", "Pack")
        base = next((os.path.join(pack_dir, n) for n in sorted(os.listdir(pack_dir)) if n.lower() == english.lower()),
                    None) if os.path.isdir(pack_dir) else None
        if not base:
            fail("the game has no content/Common/Pack/%s for the Portuguese translation" % english)
        ptbr_pack = os.path.join(ROOT, "build", "ptbr", "permanent_2d_ptBR.pack")
        shutil.rmtree(os.path.dirname(ptbr_pack), ignore_errors=True)
        ptbr(["--translation", args.ptbr, "--base", base, "--out", ptbr_pack])

    step(3, "translating the game code to C (about a minute)")
    # code mods built into the NRO (docs/guest-mods-switch-plan.md): the HD minimap is always one of them;
    # --guest-mod adds more. The game code gets their check in the functions they hook.
    mods_dir = os.path.join(ROOT, "build", "guest-mods")
    tool = [sys.executable, "-I", os.path.join(ROOT, "tools", "switch", "guest_mods.py"), "--out", mods_dir]
    # the players' options (the Switch's hook skip list), shared with the PGO training build (#130)
    import players_gen
    renv = players_gen.players_env()
    shutil.rmtree(mods_dir, ignore_errors=True)  # no stubs from an earlier set remain in the NRO
    run(tool + mods + ["--build", build.name] +
        (["--gc-game", os.path.abspath(args.gc_game)] if args.gc_game else []) +
        sum((["--option", o] for o in args.mod_option), []) +
        sum((["--off", m] for m in off), []))
    renv["WWHD_RECOMP_MOD_HOOKS_ONLY"] = os.path.join(mods_dir, "hooks.txt")
    gen = os.path.join(ROOT, "build", "gen")
    if os.path.islink(gen):
        fail("build/gen is a symbolic link: remove it (or run from a checkout without one)")
    shutil.rmtree(gen, ignore_errors=True)
    run([sys.executable, "-I", os.path.join(ROOT, "tools", "recomp", "recomp.py"), os.path.join(game, "code", "cking.rpx"), gen],
        env=renv)
    verify_guest_mods_region(mods_dir, build.name, gen)

    step(4, "building the Switch homebrew (10-20 minutes the first time)")
    env = dict(os.environ)
    if args.jobs:
        env["WWHD_JOBS"] = str(args.jobs)
    if native:
        env["WWHD_NATIVE"] = "1"
    # build.sh makes the NRO's icon on this machine (with this Python, which has Pillow for the forwarder too)
    env["WWHD_PYTHON"] = sys.executable
    if args.icon:
        env["WWHD_ICON"] = os.path.abspath(args.icon)
    env["WWHD_GAME_DIR"] = game  # where build.sh makes the icon from
    # the release's PGO profile (issue #90): build.sh and build_switch.py build with it (cmake/SwitchPgo.cmake checks
    # the compiler and gives a normal build if it differs)
    env.pop("WWHD_BUILD_DIR", None)  # the players' build folder, build/switch-dk (the NRO is taken from there)
    if args.no_pgo:
        print("[pgo] notused no-pgo", flush=True)  # the installer's PGO step (--no-pgo: a normal build by request)
    if not args.no_pgo and release_pgo(build.name):
        env["WWHD_PGO"], env["WWHD_PGO_DIR"] = "USE", PGO_DIR
    else:
        env["WWHD_PGO"] = "OFF"
        env.pop("WWHD_PGO_DIR", None)
    if args.name:
        env["WWHD_NACP_NAME"] = args.name
    if pinned:
        run([sys.executable, "-I", os.path.join(ROOT, "tools", "switch", "build_switch.py")], env=env)
    else:
        run((native_shell(env) if native else ["bash"]) + ["tools/switch/build.sh"], env=env)
    nro = os.path.join(ROOT, "build", "switch-dk", "wwhd.nro")
    if not os.path.isfile(nro):
        fail("the build made no %s" % nro)
    dksh = None
    shaders = os.path.abspath(args.shaders) if args.shaders else None if args.no_shaders else release_template()
    if shaders:
        try:
            dksh = shader_cache(shaders, game, pinned)
        except SystemExit as e:
            with open(shaders, "rb") as f:
                if f.read(8) not in (b"WSME0001", b"WWHT0003"):
                    raise  # the player's own manifest or cache: a failure stops, as always
            # the release's template (issue #88): the game works without the prepared graphics, so this never stops
            # the install (the installers show this line as a warning)
            why = str(e.code).strip().replace("make_sd: ", "") if e.code else "see the messages above"
            print("make_sd: warning: the graphics were not prepared (%s); the console compiles them as you play" % why,
                  flush=True)
            dksh = None

    step(5, "the SD card folder")
    out = os.path.abspath(args.out)
    wwhd = os.path.join(out, "switch", "wwhd")
    os.makedirs(wwhd, exist_ok=True)
    shutil.copyfile(nro, os.path.join(wwhd, "wwhd.nro"))
    if dksh:
        shutil.copyfile(dksh, os.path.join(wwhd, "shadercache_dksh.bin"))
    # (#121) the code mods' package files and settings are in the NRO (the game writes the settings
    # to sdmc:/switch/wwhd/mods/<id>-options.json); only a mod's prepared data goes to mods/<id>/data/
    with open(os.path.join(mods_dir, "guest-mods.json")) as f:
        for m in json.load(f)["mods"]:
            if os.path.isdir(m["data"]) and os.listdir(m["data"]):
                dst = os.path.join(wwhd, "mods", m["id"], "data")
                shutil.rmtree(dst, ignore_errors=True)
                shutil.copytree(m["data"], dst)
    ptbr_dst = os.path.join(wwhd, "translation", "pt-BR")  # read by runtime/src/fan_translation.cpp
    if ptbr_pack:
        shutil.rmtree(ptbr_dst, ignore_errors=True)
        shutil.copytree(os.path.dirname(ptbr_pack), ptbr_dst)
    elif args.no_ptbr:
        shutil.rmtree(ptbr_dst, ignore_errors=True)
    gdst = os.path.join(wwhd, "game")
    if os.path.realpath(gdst) != os.path.realpath(game):
        shutil.rmtree(gdst, ignore_errors=True)
        for part in ("code", "content", "meta"):
            shutil.copytree(os.path.join(game, part), os.path.join(gdst, part))
    # The runtime draws meta/bootTvTex.tga behind the start-up shader bar. The whole game folder above has it,
    # but keep the copy explicit: an older/incomplete game folder on the SD may not, and the boot picture is
    # never required for the game itself.
    boot_src = os.path.join(game, "meta", "bootTvTex.tga")
    boot_dst = os.path.join(gdst, "meta", "bootTvTex.tga")
    if os.path.isfile(boot_src) and not os.path.isfile(boot_dst):
        os.makedirs(os.path.dirname(boot_dst), exist_ok=True)
        shutil.copyfile(boot_src, boot_dst)
    elif not os.path.isfile(boot_dst):
        print("  warning: no meta/bootTvTex.tga in the game files: the start-up bar has no boot picture", flush=True)
    # the forwarder (optional, it never stops the install): with the pinned toolchain too when the game used it
    if (native or pinned) and not args.no_forwarder:
        forwarder(args, out, args.icon or game, pinned)
    print("""
Done: %s

Copy the contents of that folder to the root of the SD card (switch/wwhd/ ends up at
sdmc:/switch/wwhd/). Saves and settings already on the card are kept. Then hold R while starting
any installed game to open the Homebrew Menu in title mode and pick SwitchWakerHD.

These files contain the game: they are for your own console only; do not share them.""" % out)


if __name__ == "__main__":
    main()
