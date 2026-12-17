"""Draws panel/icon.png: FrameAwake's, FrameFX's, FrameHands' and FrameFan's icons in one style (the dark rounded
tile, blue strokes of one weight, white accents). The same file in all four repositories.

  python tools/make_icon.py awake|fx|hands|fan panel/icon.png    one 256x256 RGBA icon
  python tools/make_icon.py preview OUT.png                      all four side by side
No dependencies.
"""
import math, struct, sys, zlib

N, SS = 256, 4
BG, ACC, WHITE = (23, 25, 30), (26, 159, 255), (240, 244, 248)
STROKE = 6.5  # half the line width, the same in all three


def seg_d(x, y, ax, ay, bx, by):
    vx, vy = bx - ax, by - ay
    t = max(0.0, min(1.0, ((x - ax) * vx + (y - ay) * vy) / (vx * vx + vy * vy)))
    return math.hypot(x - ax - t * vx, y - ay - t * vy)


def tile(x, y, r=56):
    cx = min(max(x, r), N - r); cy = min(max(y, r), N - r)
    return (x - cx) ** 2 + (y - cy) ** 2 <= r * r


def awake(x, y):  # FrameAwake: an open eye (as it is now, the line in the common weight)
    def almond(scale):
        R = 150 * scale; d = 105 * scale
        return (x - 128) ** 2 + (y - 128 + d) ** 2 <= R * R and (x - 128) ** 2 + (y - 128 - d) ** 2 <= R * R
    if (x - 128) ** 2 + (y - 128) ** 2 <= 28 ** 2:
        return WHITE if (x - 139) ** 2 + (y - 117) ** 2 > 8.5 ** 2 else ACC
    if (x - 128) ** 2 + (y - 128) ** 2 <= 44 ** 2 and almond(1.0):
        return ACC
    if almond(1.0) and not almond(0.885):
        return ACC
    return None


def fx(x, y):  # FrameFX: three sliders, blue tracks, white knobs
    for ty, kx in ((84, 98), (128, 154), (172, 116)):
        if (x - kx) ** 2 + (y - ty) ** 2 <= 17 ** 2: return WHITE
        if seg_d(x, y, 62, ty, 194, ty) <= STROKE: return ACC
    return None


# FrameHands: the tracked hand as hand tracking sees it, bones in blue, joints in white.
WRIST = (128, 204)
FINGERS = [  # knuckle, middle, tip
    ((101, 134), (92, 100), (86, 70)),
    ((122, 128), (120, 88), (118, 56)),
    ((143, 130), (148, 94), (151, 64)),
    ((162, 140), (171, 112), (177, 88)),
]
THUMB = ((104, 178), (82, 156), (64, 136))
BONES = [(WRIST, f[0]) for f in FINGERS] + [(WRIST, THUMB[0])]
for c in FINGERS + [THUMB]:
    BONES += list(zip(c, c[1:]))
JOINTS = [WRIST] + [j for c in FINGERS + [THUMB] for j in c]


def hands(x, y):
    x -= 6  # the thumb reaches further left than the little finger reaches right
    for jx, jy in JOINTS:
        r = 11 if (jx, jy) == WRIST else 9.5
        if (x - jx) ** 2 + (y - jy) ** 2 <= r * r: return WHITE
    for (ax, ay), (bx, by) in BONES:
        if seg_d(x, y, ax, ay, bx, by) <= STROKE * 0.85: return ACC
    return None


# FrameFan: a fan seen from the front, four curved blue blades in a blue ring, a white hub.
def _blade(k):
    pts = []
    for i in range(13):
        u = i / 12.0
        r = 24 + 40 * u
        a = math.radians(k * 90 - 20 + 62 * u - 14 * u * u)
        pts.append((128 + r * math.cos(a), 128 + r * math.sin(a)))
    return pts


BLADES = [_blade(k) for k in range(4)]


def fan(x, y):
    d = math.hypot(x - 128, y - 128)
    if d <= 15: return WHITE
    if abs(d - 80) <= STROKE: return ACC
    for pts in BLADES:
        for i in range(len(pts) - 1):
            u = (i + 0.5) / (len(pts) - 1)
            w = STROKE * (0.9 + 1.1 * math.sin(math.pi * u))  # wider in the middle of the blade
            if seg_d(x, y, *pts[i], *pts[i + 1]) <= w: return ACC
    return None


def draw(fn, bg_out=None):
    rows = []
    for py in range(N):
        row = []
        for px in range(N):
            acc = [0.0, 0.0, 0.0, 0.0]
            for sy in range(SS):
                for sx in range(SS):
                    x = px + (sx + 0.5) / SS; y = py + (sy + 0.5) / SS
                    if not tile(x, y):
                        continue
                    c = fn(x, y) or BG
                    acc = [acc[0] + c[0], acc[1] + c[1], acc[2] + c[2], acc[3] + 1]
            a = acc[3] / (SS * SS)
            if bg_out is None:  # RGBA
                row.append((int(acc[0] / acc[3]), int(acc[1] / acc[3]), int(acc[2] / acc[3]), int(a * 255)) if acc[3] else (0, 0, 0, 0))
            else:
                k = acc[3] / (SS * SS)
                row.append(tuple(int((acc[i] / acc[3] if acc[3] else 0) * k + bg_out[i] * (1 - k)) for i in range(3)))
        rows.append(row)
    return rows


def write(path, img, ct):
    raw = b''.join(b'\0' + bytes(v for p in r for v in p) for r in img)
    ch = lambda t, b: struct.pack('>I', len(b)) + t + b + struct.pack('>I', zlib.crc32(t + b) & 0xffffffff)
    open(path, 'wb').write(b'\x89PNG\r\n\x1a\n' + ch(b'IHDR', struct.pack('>IIBBBBB', len(img[0]), len(img), 8, ct, 0, 0, 0))
                           + ch(b'IDAT', zlib.compress(raw, 9)) + ch(b'IEND', b''))


FNS = {'awake': awake, 'fx': fx, 'hands': hands, 'fan': fan}
if sys.argv[1] == 'preview':
    out = []
    for bg in ((40, 42, 48), (232, 232, 232)):
        ims = [draw(f, bg) for f in (awake, fx, hands, fan)]
        gap = [bg] * 24
        out += [sum((im[y] + gap for im in ims), gap[:]) for y in range(N)] + [[bg] * (4 * N + 120)] * 24
    write(sys.argv[2], out, 2)
else:
    write(sys.argv[2], draw(FNS[sys.argv[1]]), 6)
