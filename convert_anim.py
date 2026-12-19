#!/usr/bin/env python3
import os
import shutil
import subprocess
import struct

SRC = "anim_src"
OUT = "test/anim_data.h"
W, H = 80, 120
FRAME_BYTES = W * H * 2
FPS = 6
MAX_FRAMES = 6
MAX_TOTAL = 900 * 1024

os.makedirs(SRC, exist_ok=True)

for root, _, fs in os.walk("."):
    if root.startswith("./anim_src") or "/.git" in root:
        continue
    for f in fs:
        low = f.lower()
        if low.startswith("bixin.") and low.endswith((".png", ".jpg", ".jpeg", ".webp")):
            dst = os.path.join(SRC, f)
            if os.path.abspath(os.path.join(root, f)) != os.path.abspath(dst):
                shutil.copy(os.path.join(root, f), dst)

files = []
for root, _, fs in os.walk(SRC):
    for f in fs:
        if f.lower().endswith((".gif", ".webp", ".png", ".jpg", ".jpeg", ".bmp")):
            files.append(os.path.join(root, f))
files.sort()

def safe_name(fn):
    b = os.path.splitext(os.path.basename(fn))[0]
    s = "".join(c.lower() if c.isalnum() else "_" for c in b)
    if not s or s[0].isdigit():
        s = "a_" + s
    return s
    def convert(fn, out_bin):
    real_fn = fn
    if fn.lower().endswith(".webp"):
        png_path = fn[:-5] + ".png"
        try:
            subprocess.run(["dwebp", fn, "-o", png_path],
                           check=True, capture_output=True)
            real_fn = png_path
        except Exception as e:
            print("dwebp fail:", fn, e)
            real_fn = fn

    fc = (
        "color=c=black:s=%dx%d:r=%d[bg];" % (W, H, FPS)
        + "[0:v]fps=%d," % FPS
        + "scale=%d:%d:force_original_aspect_ratio=decrease," % (W, H)
        + "format=rgba,pad=%d:%d:(ow-iw)/2:(oh-ih)/2:color=black@0[fg];" % (W, H)
        + "[bg][fg]overlay=shortest=1,format=rgb565le[out]"
    )

    cmd = ["ffmpeg", "-y", "-loglevel", "error"]
    if not real_fn.lower().endswith(".gif"):
        cmd += ["-loop", "1", "-i", real_fn, "-frames:v", "1"]
    else:
        cmd += ["-i", real_fn]
    cmd += ["-filter_complex", fc, "-map", "[out]",
            "-f", "rawvideo", out_bin]

    subprocess.run(cmd, check=True, capture_output=True)
    try:
        if real_fn != fn:
            os.remove(real_fn)
    except Exception:
        pass

results = []
total = 0
for fn in files:
    name = safe_name(fn)
    tmp = "/tmp/%s.bin" % name
    try:
        convert(fn, tmp)
        data = open(tmp, "rb").read()
    except Exception as e:
        print("convert fail:", fn, e)
        continue
    if len(data) < FRAME_BYTES:
        print("too short:", fn)
        continue
    n = len(data) // FRAME_BYTES
    if n > MAX_FRAMES:
        n = MAX_FRAMES
    if total + n * FRAME_BYTES > MAX_TOTAL:
        n = (MAX_TOTAL - total) // FRAME_BYTES
        if n < 1:
            break
    data = data[:n * FRAME_BYTES]
    vals = struct.unpack("<%dH" % (len(data) // 2), data)
    results.append((name, vals, n))
    total += len(data)

names = [r[0] for r in results]
if "bixin" not in names:
    fallback = None
    for r in results:
        if r[0] in ("kaixin", "haixiu"):
            fallback = r
            break
    if fallback:
        results.append(("bixin", fallback[1], fallback[2]))
        print("bixin fallback ->", fallback[0])
    else:
        vals = tuple([0xF800] * (W * H))
        results.append(("bixin", vals, 1))
        print("bixin fallback -> solid red")

out = ["#pragma once", "#include <Arduino.h>", "",
       "#define ANIM_W %d" % W, "#define ANIM_H %d" % H, ""]
for name, vals, n in results:
    out.append("const uint16_t anim_%s[] PROGMEM = {" % name)
    for i in range(0, len(vals), 16):
        chunk = ", ".join("0x%04X" % v for v in vals[i:i + 16])
        out.append("  " + chunk + ",")
    out.append("};")
    out.append("const uint16_t anim_%s_frames = %d;" % (name, n))
    out.append("const uint32_t anim_%s_len = %d;" % (name, len(vals)))
    out.append("")
open(OUT, "w").write("\n".join(out))
print("Generated", OUT)
print([(r[0], r[2]) for r in results])
