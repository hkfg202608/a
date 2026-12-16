
import os
import subprocess
import struct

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
    real_fn = fn
    if fn.lower().endswith(".webp"):
        png_path = fn[:-5] + ".png"
        try:
            subprocess.run(["dwebp", fn, "-o", png_path], check=True)
            real_fn = png_path
        except Exception:
            real_fn = fn

    vf = (
        "fps=%d," % FPS
        + "scale=%d:%d:force_original_aspect_ratio=decrease," % (W, H)
        + "pad=%d:%d:(ow-iw)/2:(oh-ih)/2" % (W, H)
    )
    cmd = ["ffmpeg", "-y", "-loglevel", "error", "-i", real_fn]
    if not real_fn.lower().endswith(".gif"):
        cmd += ["-frames:v", "1"]
    cmd += ["-vf", vf, "-pix_fmt", "rgb565le", "-f", "rawvideo", out_bin]
    subprocess.run(cmd, check=True)
    try:
        if real_fn != fn:
            os.remove(real_fn)
    except:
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

out = []
out.append("#pragma once")
out.append("#include <Arduino.h>")
out.append("")
out.append("#define ANIM_W %d" % W)
out.append("#define ANIM_H %d" % H)
out.append("")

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
