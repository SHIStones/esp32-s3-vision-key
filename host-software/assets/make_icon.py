# -*- coding: utf-8 -*-
"""把生成的图标原图做成 Windows 多尺寸 .ico（透明圆角、抗锯齿）。"""
import os
from PIL import Image, ImageDraw, ImageFilter

HERE = os.path.dirname(os.path.abspath(__file__))
SRC = os.path.join(HERE, "logo_src.png")
MASTER = os.path.join(HERE, "app_icon_1024.png")
ICO = os.path.join(HERE, "app.ico")

im = Image.open(SRC).convert("RGBA")
w, h = im.size
print("src size", im.size)

# 1) 从四角泛洪，把外圈的纯白背景键成透明（内部白色光圈叶片被深色包住，不受影响）
work = im.convert("RGB")
magic = (255, 0, 255)
for seed in [(0, 0), (w - 1, 0), (0, h - 1), (w - 1, h - 1)]:
    ImageDraw.floodfill(work, seed, magic, thresh=70)

px = work.load()
src = im.load()
out = Image.new("RGBA", (w, h), (0, 0, 0, 0))
op = out.load()
for y in range(h):
    for x in range(w):
        r, g, b = px[x, y]
        if r == 255 and g == 0 and b == 255:
            continue
        op[x, y] = src[x, y]

# 2) 收紧边缘：alpha 之外再打一圈羽化，消掉白边
alpha = out.split()[3]
alpha = alpha.filter(ImageFilter.MinFilter(3)).filter(ImageFilter.GaussianBlur(0.8))
out.putalpha(alpha)

# 3) 裁到内容框，四周留 3% 安全边
bbox = out.split()[3].getbbox()
print("bbox", bbox)
out = out.crop(bbox)
side = max(out.size)
pad = int(side * 0.03)
canvas = Image.new("RGBA", (side + pad * 2, side + pad * 2), (0, 0, 0, 0))
canvas.paste(out, ((side + pad * 2 - out.width) // 2, (side + pad * 2 - out.height) // 2), out)

master = canvas.resize((1024, 1024), Image.LANCZOS)
master.save(MASTER)

# 4) 多尺寸 ico（每个尺寸单独重采样，16/20/24 不做模糊）
sizes = [16, 20, 24, 32, 40, 48, 64, 96, 128, 256]
frames = []
for s in sizes:
    f = master.resize((s, s), Image.LANCZOS)
    if s <= 32:  # 小尺寸提一点对比，避免发灰
        from PIL import ImageEnhance
        f = ImageEnhance.Contrast(f).enhance(1.08)
    frames.append(f)
frames[-1].save(ICO, format="ICO", sizes=[(s, s) for s in sizes])
print("wrote", MASTER, os.path.getsize(MASTER))
print("wrote", ICO, os.path.getsize(ICO))

# 5) 出一张预览图，横排各尺寸放在浅灰底上，用于肉眼检查
bg = Image.new("RGBA", (700, 320), (243, 244, 246, 255))
x = 20
for s in [256, 128, 64, 48, 32, 24, 16]:
    f = master.resize((s, s), Image.LANCZOS)
    bg.paste(f, (x, 300 - s - 10), f)
    x += s + 18
bg.save(os.path.join(HERE, "icon_preview.png"))
print("preview ok")