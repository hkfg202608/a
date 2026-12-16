import os, subprocess, struct

SRC = "anim_src"
OUT = "test/anim_data.h"
W, H = 96, 72
FRAME_BYTES = W * H * 2
FPS = 6
MAX_FRAMES = 6
MAX_TOTAL = 900 * 1024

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
    vf = (
        f"fps={FPS},"
        f"scale={W}:{H}:force_original_aspect_ratio=decrease,"
        f"pad={W}:{H}:(ow-iw)/2:(oh-ih)/2"
    )
    cmd = ["ffmpeg", "-y", "-loglevel", "error", "-i", fn]
    if not fn.lower().endswith(".gif"):
        cmd += ["-frames:v", "1"]
    cmd += ["-vf", vf, "-pix_fmt", "rgb565le", "-f", "rawvideo", out_bin]
    subprocess.run(cmd, check=True)
  results = []
total = 0
for fn in files:
    name = safe_name(fn)
    tmp = f"/tmp/{name}.bin"
    try:
        convert(fn, tmp)
        data = open(tmp, "rb").read()
    except Exception as e:
        print("convert fail:", fn, e)
        continue
    n = max(1, len(data) // FRAME_BYTES)
    n = min(n, MAX_FRAMES)
    if total + n * FRAME_BYTES > MAX_TOTAL:
        n = max(1, (MAX_TOTAL - total) // FRAME_BYTES)
        if n < 1:
            break
    data = data[:n * FRAME_BYTES]
    vals = struct.unpack("<%dH" % (len(data) // 2), data)
    results.append((name, vals, n))
    total += len(data)

out = ["#pragma once", "#include <Arduino.h>", "",
       f"#define ANIM_W {W}", f"#define ANIM_H {H}", ""]
for name, vals, n in results:
    out.append(f"const uint16_t anim_{name}[] PROGMEM = {{")
    for i in range(0, len(vals), 16):
        chunk = ", ".join("0x%04X" % v for v in vals[i:i+16])
        out.append("  " + chunk + ",")
    out.append("};")
    out.append(f"const uint16_t anim_{name}_frames = {n};")
    out.append(f"const uint32_t anim_{name}_len = {len(vals)};")
    out.append("")

open(OUT, "w").write("\n".join(out))
print("Generated", OUT)
print([(r[0], r[2]) for r in results])
