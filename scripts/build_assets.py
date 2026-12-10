#!/usr/bin/env python3
"""Builds OptiCraft's assets.pak for the DS / DSi ROMs from the user's own
Minecraft 1.2.5 client jar (and, optionally, its resources/ folder with the
sounds and music).

No game file ships with OptiCraft: everything in the pak comes from files the
user already owns and supplies here.

    build_assets.py --jar <1.2.5.jar> [--resources <dir>] [--extras <dir>]
                    --work <dir> --out <assets.pak>

What it writes under <work>/data (the tree make_pak.py packs):

    assets/...      every non-code file of the jar, same paths as inside it
                    (terrain.png, gui/items.png, mob/pig.png, lang/..., ...)
    resources/...   every .ogg of --resources converted to the format the DS
                    sound hardware plays directly: mono IMA-ADPCM .wav, 1024-
                    byte blocks (2041 samples), 11025 Hz for effects and
                    16000 Hz for music and records (music/, newmusic/,
                    streaming/) -- what src/dsi/audio/DsiSoundFiles.cpp reads
    (extras)        --extras is copied over the result as-is: a folder laid
                    out like data/ (assets/..., resources/...), for the
                    optional OptiCraft-only files (legacy menu textures, the
                    tutorial world, ctm.png, ...). Without it those features
                    fall back to the plain look.

ffmpeg: the one on PATH, else the static build of the imageio-ffmpeg package.
"""

import argparse
import concurrent.futures
import os
import shutil
import struct
import subprocess
import sys
import zipfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import make_pak  # noqa: E402

# Present in every 1.2.x client jar; the port cannot start without them.
REQUIRED = ("terrain.png", "gui/gui.png", "gui/items.png", "gui/icons.png", "font/default.png",
            "mob/char.png", "particles.png")
# 1.2 added these (ocelot, iron golem): an older jar lacks them.
SINCE_1_2 = ("mob/ozelot.png", "mob/villager_golem.png")

MUSIC_DIRS = ("music", "newmusic", "streaming")
EFFECT_RATE = 11025
MUSIC_RATE = 16000


def log(msg):
    print(msg, flush=True)


def find_ffmpeg():
    exe = shutil.which("ffmpeg")
    if exe:
        return exe
    try:
        import imageio_ffmpeg
        return imageio_ffmpeg.get_ffmpeg_exe()
    except Exception:
        return None


def extract_jar(jar, dest):
    try:
        zf = zipfile.ZipFile(jar)
    except (OSError, zipfile.BadZipFile) as e:
        raise SystemExit("ERROR: %s is not a readable .jar (%s)" % (jar, e))
    names = set(zf.namelist())
    missing = [n for n in REQUIRED if n not in names]
    if missing:
        raise SystemExit("ERROR: %s does not look like a Minecraft client jar (missing %s)"
                         % (os.path.basename(jar), ", ".join(missing)))
    if any(n not in names for n in SINCE_1_2):
        log("WARNING: this jar looks OLDER than 1.2 (no ocelot / iron golem textures).")
        log("         OptiCraft expects the 1.2.5 jar; some textures may be missing.")
    if "gui/trading.png" in names:
        log("WARNING: this jar looks NEWER than 1.2.5 (it has the 1.3 trading screen).")
        log("         OptiCraft expects the 1.2.5 jar; textures may not line up.")
    count = 0
    for info in zf.infolist():
        name = info.filename
        if info.is_dir() or name.endswith(".class") or name.upper().startswith("META-INF/"):
            continue
        # Only data: the jar's own code and the libraries bundled with it stay out.
        if name.startswith(("net/", "com/", "paulscode/", "org/", "argo/", "javax/")):
            continue
        target = os.path.join(dest, "assets", *name.split("/"))
        os.makedirs(os.path.dirname(target), exist_ok=True)
        with zf.open(info) as src, open(target, "wb") as out:
            shutil.copyfileobj(src, out)
        count += 1
    return count


def wav_is_ds_ready(path, rate):
    try:
        with open(path, "rb") as f:
            head = f.read(64)
    except OSError:
        return False
    if len(head) < 40 or head[:4] != b"RIFF" or head[8:12] != b"WAVE" or head[12:16] != b"fmt ":
        return False
    fmt, ch, r, _, align, _ = struct.unpack("<HHIIHH", head[20:36])
    return fmt == 0x11 and ch == 1 and r == rate and align == 1024


def convert_one(job):
    ffmpeg, src, dst, rate = job
    os.makedirs(os.path.dirname(dst), exist_ok=True)
    cmd = [ffmpeg, "-v", "error", "-nostdin", "-y", "-i", src, "-vn", "-ac", "1", "-ar", str(rate),
           "-c:a", "adpcm_ima_wav", "-block_size", "1024", dst]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        # Older ffmpeg builds have no -block_size: their default is 1024.
        cmd.remove("-block_size")
        cmd.remove("1024")
        r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0 or not wav_is_ds_ready(dst, rate):
        return src, (r.stderr.strip() or "unexpected output format")
    return src, None


def convert_sounds(resources, dest, ffmpeg):
    jobs = []
    for directory, _, names in os.walk(resources):
        for name in names:
            lower = name.lower()
            if not (lower.endswith(".ogg") or lower.endswith(".wav")):
                continue
            src = os.path.join(directory, name)
            rel = os.path.relpath(src, resources).replace(os.sep, "/")
            top = rel.split("/", 1)[0].lower()
            rate = MUSIC_RATE if top in MUSIC_DIRS else EFFECT_RATE
            dst = os.path.join(dest, "resources", *(os.path.splitext(rel)[0] + ".wav").split("/"))
            jobs.append((ffmpeg, src, dst, rate))
    if not jobs:
        return 0, []
    failures = []
    done = 0
    workers = max(1, min(8, os.cpu_count() or 1))
    with concurrent.futures.ThreadPoolExecutor(max_workers=workers) as pool:
        for src, err in pool.map(convert_one, jobs):
            done += 1
            if err:
                failures.append((src, err))
            if done % 50 == 0 or done == len(jobs):
                log("  sounds: %d / %d" % (done, len(jobs)))
    return len(jobs) - len(failures), failures


def copy_tree_over(src, dest):
    # A folder laid out like data/ (assets/, resources/), or one holding data/.
    if os.path.isdir(os.path.join(src, "data")):
        src = os.path.join(src, "data")
    count = 0
    for directory, _, names in os.walk(src):
        for name in names:
            s = os.path.join(directory, name)
            rel = os.path.relpath(s, src)
            d = os.path.join(dest, rel)
            os.makedirs(os.path.dirname(d), exist_ok=True)
            shutil.copy2(s, d)
            count += 1
    return count


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--jar", required=True)
    ap.add_argument("--resources")
    ap.add_argument("--extras")
    ap.add_argument("--work", required=True)
    ap.add_argument("--out", required=True)
    args = ap.parse_args()

    data = os.path.join(args.work, "data")
    if os.path.isdir(data):
        shutil.rmtree(data)
    os.makedirs(data)

    log("Unpacking textures and texts from %s ..." % os.path.basename(args.jar))
    log("  %d files" % extract_jar(args.jar, data))

    if args.resources and os.path.isdir(args.resources):
        ffmpeg = find_ffmpeg()
        if ffmpeg is None:
            raise SystemExit("ERROR: no ffmpeg found to convert the sounds")
        log("Converting sounds and music (.ogg -> DS .wav) ...")
        ok, failures = convert_sounds(args.resources, data, ffmpeg)
        log("  %d converted" % ok)
        for src, err in failures[:20]:
            log("  FAILED %s: %s" % (src, err.splitlines()[-1] if err else "?"))
        if failures:
            log("  (%d failed: those sounds will be silent)" % len(failures))
    else:
        log("No resources folder: the game will have no sounds or music.")

    if args.extras and os.path.isdir(args.extras):
        log("Adding extra files from %s ..." % args.extras)
        log("  %d files" % copy_tree_over(args.extras, data))

    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    count, total = make_pak.build(data, args.out)
    log("assets.pak: %d files, %.1f MB -> %s" % (count, total / 1048576.0, args.out))
    return 0


if __name__ == "__main__":
    sys.exit(main())
