import math, pathlib
from PIL import Image
out = pathlib.Path(__file__).resolve().parent.parent / 'packaging' / 'echo.ico'
sizes = [16, 24, 32, 48, 64, 128, 256]
imgs = []
for s in sizes:
    im = Image.new('RGBA', (s, s), (0, 0, 0, 0)); px = im.load()
    for y in range(s):
        for x in range(s):
            fx = (x + 0.5) / s * 32; fy = (y + 0.5) / s * 32
            qx = abs(fx - 16) - (14.5 - 7.5); qy = abs(fy - 16) - (14.5 - 7.5)
            outside = math.hypot(max(qx, 0), max(qy, 0)); inside = min(max(qx, qy), 0)
            if outside + inside - 7.5 > 0: continue
            d = math.hypot(fx - 16, fy - 16)
            if d <= 3.2: c = (255, 122, 104, 255)
            elif abs(d - 8.4) <= 1.7: c = (255, 255, 255, 255)
            else: c = (37, 99, 235, 255)
            # analytic-ish supersample for AA at small sizes
            cov = 0; n = 4
            for sy in range(n):
                for sx in range(n):
                    xx = (x + (sx + 0.5) / n) / s * 32; yy = (y + (sy + 0.5) / n) / s * 32
                    qx2 = abs(xx - 16) - 7.0; qy2 = abs(yy - 16) - 7.0
                    o2 = math.hypot(max(qx2, 0), max(qy2, 0)); i2 = min(max(qx2, qy2), 0)
                    if o2 + i2 - 7.5 <= 0: cov += 1
            px[x, y] = (c[0], c[1], c[2], int(255 * cov / (n * n)))
    imgs.append(im)
imgs[-1].save(out, format='ICO', sizes=[(s, s) for s in sizes], append_images=imgs[:-1])
print('icon written', out, out.stat().st_size)
