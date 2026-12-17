#!/usr/bin/env python3
import os, shutil, subprocess, struct, sys

SRC = "anim_src"
OUT = "test/anim_data.h"
W, H = 80, 120
FRAME_BYTES = W * H * 2
FPS = 6
MAX_FRAMES = 6
MAX_TOTAL = 900 * 1024
IMG_EXTS = (".gif", ".webp", ".png", ".jpg", ".jpeg", ".bmp")

def die(msg):
    print("ERROR:", msg)
    sys.exit(1)

if shutil.which("ffmpeg") is None:
    die("ffmpeg 未安装或不在 PATH 中")

os.makedirs(SRC, exist_ok=True)
os.makedirs(os.path.dirname(OUT) or ".", exist_ok=True)

# 1) 把目录下的 bixin.* 图片收进 anim_src
for root, _, fs in os.walk("."):
    if root.startswith("./" + SRC) or "/.git" in root:
        continue
    for f in fs:
        low = f.lower()
        if low.startswith("bixin.") and low.endswith(IMG_EXTS):
            dst = os.path.join(SRC, f)
            if os.path.abspath(os.path.join(root, f)) != os.path.abspath(dst):
                shutil.copy(os.path.join(root, f), dst)

# 2) 收集素材并去重
files, seen = [], set()
for root, _, fs in os.walk(SRC):
    for f in fs:
        if f.lower().endswith(IMG_EXTS):
            p = os.path.join(root, f)
            key = os.path.abspath(p).lower()
            if key not in seen:
                seen.add(key)
                files.append(p)
files.sort()
def safe_name(fn):
    b = os.path.splitext(os.path.basename(fn))[0]
    s = "".join(c.lower() if c.isalnum() else "_" for c in b)
    if not s or s[0].isdigit():
        s = "a_" + s
    return s

def convert(fn, out_bin):
    # 直接用 ffmpeg 解所有格式（含 webp），不再依赖外部 dwebp
    vf = (
        "fps=%d," % FPS
        + "scale=%d:%d:force_original_aspect_ratio=decrease," % (W, H)
        + "pad=%d:%d:(ow-iw)/2:(oh-ih)/2:color=black" % (W, H)
    )
    cmd = ["ffmpeg", "-y", "-loglevel", "error", "-i", fn]
    if not fn.lower().endswith(".gif"):
        cmd += ["-frames:v", "1"]
    cmd += ["-vf", vf, "-pix_fmt", "rgb565le", "-f", "rawvideo", out_bin]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        raise RuntimeError("ffmpeg 失败: %s\n%s" % (fn, r.stderr.strip()))
results, total = [], 0
for fn in files:
    name = safe_name(fn)
    tmp = os.path.join("/tmp", name + ".bin")
    try:
        convert(fn, tmp)
        data = open(tmp, "rb").read()
    except Exception as e:
        print("convert fail:", e)   # 现在会打印 ffmpeg 的真实报错
        continue
    finally:
        try:
            os.remove(tmp)
        except OSError:
            pass
    if len(data) < FRAME_BYTES:
        print("too short:", fn)
        continue
    n = min(len(data) // FRAME_BYTES, MAX_FRAMES)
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
    fallback = next((r for r in results if r[0] in ("kaixin", "haixiu")), None)
    if fallback:
        results.append(("bixin", fallback[1], fallback[2]))
        print("bixin fallback ->", fallback[0])
    else:
        vals = tuple([0xF800] * (W * H))
        results.append(("bixin", vals, 1))
        print("bixin fallback -> solid red")

if not results:
    die("没有任何素材转换成功，未生成文件")

out = ["#pragma once", "#include <Arduino.h>", "",
       "#define ANIM_W %d" % W, "#define ANIM_H %d" % H, ""]
for name, vals, n in results:
    out.append("const uint16_t anim_%s[] PROGMEM = {" % name)
    for i in range(0, len(vals), 16):
        out.append("  " + ", ".join("0x%04X" % v for v in vals[i:i + 16]) + ",")
    out.append("};")
    out.append("const uint16_t anim_%s_frames = %d;" % (name, n))
    out.append("const uint32_t anim_%s_len = %d;" % (name, len(vals)))
    out.append("")
open(OUT, "w").write("\n".join(out))
print("Generated", OUT)
print([(r[0], r[2]) for r in results])
