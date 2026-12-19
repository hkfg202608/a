#!/usr/bin/env python3
import os, shutil, subprocess, struct

SRC, OUT = "anim_src", "test/anim_data.h"
W, H, FPS, MAX_FRAMES, MAX_TOTAL = 80, 120, 6, 6, 900 * 1024
FRAME_BYTES = W * H * 2

os.makedirs(SRC, exist_ok=True)
for root, _, fs in os.walk("."):
    if root.startswith("./anim_src") or "/.git" in root:
        continue
    for f in fs:
        if f.lower().startswith("bixin.") and f.lower().endswith((".png", ".jpg", ".jpeg", ".webp")):
            shutil.copy(os.path.join(root, f), os.path.join(SRC, f))

files = []
for root, _, fs in os.walk(SRC):
    for f in fs:
        if f.lower().endswith((".gif", ".webp", ".png", ".jpg", ".jpeg", ".bmp")):
            files.append(os.path.join(root, f))
files.sort()

def safe_name(fn):
    b = os.path.splitext(os.path.basename(fn))[0]
    s = "".join(c.lower() if c.isalnum() else "_" for c in b)
    return ("a_" + s) if (not s or s[0].isdigit()) else s

def convert(fn, out_bin):
    real_fn = fn
    if fn.lower().endswith(".webp"):
        png_path = fn[:-5] + ".png"
        try:
            subprocess.run(["dwebp", fn, "-o", png_path], check=True, capture_output=True)
            real_fn = png_path
        except Exception as e:
            print("dwebp fail:", fn, e)
    fc = (
        f"color=c=black:s={W}x{H}:r={FPS}[bg];"
        f"[0:v]fps={FPS},scale={W}:{H}:force_original_aspect_ratio=decrease,"
        f"format=rgba,pad={W}:{H}:(ow-iw)/2:(oh-ih)/2:color=black@0[fg];"
        f"[bg][fg]overlay=shortest=1,format=rgb565le[out]"
    )
    cmd = ["ffmpeg", "-y", "-loglevel", "error"]
    if real_fn.lower().endswith(".gif"):
        cmd += ["-i", real_fn]
    else:
        cmd += ["-loop", "1", "-i", real_fn, "-frames:v", "1"]
    cmd += ["-filter_complex", fc, "-map", "[out]", "-f", "rawvideo", out_bin]
    subprocess.run(cmd, check=True, capture_output=True)
    try:
        if real_fn != fn:
            os.remove(real_fn)
    except Exception:
        pass

results, total = [], 0
for fn in files:
    name = safe_name(fn)
    tmp = f"/tmp/{name}.bin"
    try:
        convert(fn, tmp)
        data = open(tmp, "rb").read()
    except Exception as e:
        print("convert fail:", fn, e)
        continue
    if len(data) < FRAME_BYTES:
        print("too short:", fn)
        continue
    n = min(len(data) // FRAME_BYTES, MAX_FRAMES)
    if total + n * FRAME_BYTES > MAX_TOTAL:
        n = (MAX_TOTAL - total) // FRAME_BYTES
        if n < 1:
            break
    data = data[:n * FRAME_BYTES]
    vals = struct.unpack(f"<{len(data)//2}H", data)
    results.append((name, vals, n))
    total += len(data)

names = [r[0] for r in results]
if "bixin" not in names:
    fb = next((r for r in results if r[0] in ("kaixin", "haixiu")), None)
    if fb:
        results.append(("bixin", fb[1], fb[2]))
        print("bixin fallback ->", fb[0])
    else:
        results.append(("bixin", tuple([0xF800] * (W * H)), 1))
        print("bixin fallback -> solid red")

out = ["#pragma once", "#include <Arduino.h>", "",
       f"#define ANIM_W {W}", f"#define ANIM_H {H}", ""]
for name, vals, n in results:
    out.append(f"const uint16_t anim_{name}[] PROGMEM = {{")
    for i in range(0, len(vals), 16):
        out.append("  " + ", ".join(f"0x{v:04X}" for v in vals[i:i+16]) + ",")
    out.append("};")
    out.append(f"const uint16_t anim_{name}_frames = {n};")
    out.append(f"const uint32_t anim_{name}_len = {len(vals)};")
    out.append("")
open(OUT, "w").write("\n".join(out))
print("Generated", OUT)
print([(r[0], r[2]) for r in results])
