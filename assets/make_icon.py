"""Draws the LudoLens icon. Usage: python make_icon.py  (needs Pillow; writes icon.ico and icon.png here)"""
import io, math, os, struct
from PIL import Image, ImageChops, ImageDraw, ImageFilter

HERE = os.path.dirname(os.path.abspath(__file__))


def gradient(n, stops, angle):
    """Linear gradient across an n x n square, along `angle` degrees."""
    g = 128
    dx, dy = math.cos(math.radians(angle)), math.sin(math.radians(angle))
    reach = (abs(dx) + abs(dy)) / 2
    img = Image.new('RGBA', (g, g))
    px = img.load()
    for y in range(g):
        for x in range(g):
            t = (((x + .5) / g - .5) * dx + ((y + .5) / g - .5) * dy) / reach / 2 + .5
            for (t0, c0), (t1, c1) in zip(stops, stops[1:]):
                if t <= t1 or t1 == stops[-1][0]:
                    k = min(max((t - t0) / (t1 - t0), 0), 1)
                    px[x, y] = tuple(round(a + (b - a) * k) for a, b in zip(c0, c1)) + (255,)
                    break
    return img.resize((n, n), Image.BICUBIC)


def draw(size):
    n = max(size * 4, 1024)  # supersampled
    u = n / 100              # design units: 100 x 100
    small = size <= 32
    canvas = Image.new('RGBA', (n, n))

    def mask(paint):
        m = Image.new('L', (n, n))
        paint(ImageDraw.Draw(m))
        return m

    def fill(paint, stops, angle=90, alpha=1.0):
        m = mask(paint)
        layer = gradient(n, stops, angle)
        layer.putalpha(m.point(lambda v: round(v * alpha)))
        canvas.alpha_composite(layer)

    def glow(paint, colour, blur, alpha, clip=None):
        m = mask(paint).filter(ImageFilter.GaussianBlur(blur * u))
        if clip is not None:
            m = ImageChops.multiply(m, clip)
        layer = Image.new('RGBA', (n, n), colour + (0,))
        layer.putalpha(m.point(lambda v: round(v * alpha)))
        canvas.alpha_composite(layer)

    def disc(cx, cy, r):
        return lambda d: d.ellipse([(cx - r) * u, (cy - r) * u, (cx + r) * u, (cy + r) * u], fill=255)

    def poly(points):
        return lambda d: d.polygon([(x * u, y * u) for x, y in points], fill=255)

    def bar(x0, y0, x1, y1, w):
        def paint(d):
            d.line([x0 * u, y0 * u, x1 * u, y1 * u], fill=255, width=round(w * u))
            for x, y in ((x0, y0), (x1, y1)):
                disc(x, y, w / 2)(d)
        return paint

    edge = 1 if small else 3
    tile = lambda d: d.rounded_rectangle([edge * u, edge * u, (100 - edge) * u, (100 - edge) * u], radius=22 * u, fill=255)
    fill(tile, [(0, (52, 58, 104)), (1, (17, 19, 40))], 65)
    inside = mask(tile)

    cx, cy, r, ring = (44, 44, 34, 10) if small else (45, 45, 30, 6.5)
    ring_stops = [(0, (130, 240, 255)), (.5, (92, 150, 255)), (1, (176, 108, 255))]

    # handle
    k = math.sqrt(.5)
    reach = 88 if small else 84
    start = cx + (r - 1) * k
    if not small:
        glow(bar(start + 2, start + 4, reach, reach + 2, 12), (0, 0, 0), 2.5, .55, inside)
    fill(bar(start, start, reach, reach, 14 if small else 11), [(0, (120, 130, 255)), (1, (190, 110, 255))], 45)

    # glass
    glow(disc(cx, cy, r + 1), (80, 160, 255), 6, .55, inside)
    fill(disc(cx, cy, r), [(0, (24, 38, 82)), (1, (10, 13, 32))], 60)
    glass = mask(disc(cx, cy, r - ring / 2))

    # the block being looked into
    s = 17.5 if small else 17
    h, v = s * math.cos(math.radians(30)), s / 2
    top = [(cx, cy - s), (cx + h, cy - v), (cx, cy), (cx - h, cy - v)]
    left = [(cx - h, cy - v), (cx, cy), (cx, cy + s), (cx - h, cy + v)]
    right = [(cx + h, cy - v), (cx, cy), (cx, cy + s), (cx + h, cy + v)]
    glow(disc(cx, cy, s), (255, 150, 60), 7, .6, glass)
    fill(poly(top), [(0, (255, 236, 150)), (1, (255, 205, 92))], 90)
    fill(poly(left), [(0, (255, 158, 66)), (1, (246, 112, 62))], 90)
    fill(poly(right), [(0, (232, 84, 88)), (1, (186, 52, 104))], 90)

    # lens ring and highlight
    outer, inner = mask(disc(cx, cy, r + ring / 2)), mask(disc(cx, cy, r - ring / 2))
    layer = gradient(n, ring_stops, 45)
    layer.putalpha(ImageChops.subtract(outer, inner))
    canvas.alpha_composite(layer)
    if not small:
        q = r - ring / 2 - 3.2
        fill(lambda d: d.arc([(cx - q) * u, (cy - q) * u, (cx + q) * u, (cy + q) * u], 195, 252, fill=255, width=round(2.4 * u)),
             [(0, (255, 255, 255)), (1, (255, 255, 255))], alpha=.75)
    return canvas.resize((size, size), Image.LANCZOS)


sizes = [16, 20, 24, 32, 40, 48, 64, 128, 256]
images = {s: draw(s) for s in sizes}
blobs = []
for s in sizes:
    buf = io.BytesIO()
    images[s].save(buf, 'PNG')
    blobs.append(buf.getvalue())
offset = 6 + 16 * len(sizes)
with open(os.path.join(HERE, 'icon.ico'), 'wb') as f:
    f.write(struct.pack('<HHH', 0, 1, len(sizes)))
    for s, b in zip(sizes, blobs):
        f.write(struct.pack('<BBBBHHII', s % 256, s % 256, 0, 0, 1, 32, len(b), offset))
        offset += len(b)
    f.write(b''.join(blobs))
draw(512).save(os.path.join(HERE, 'icon.png'))
