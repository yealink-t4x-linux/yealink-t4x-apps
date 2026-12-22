#!/usr/bin/env python3
# SPDX-License-Identifier: AGPL-3.0-or-later
"""Draw the apps' 96 x 96 icons (binary PPM, what the launcher reads).
Run from the repo root: python3 tools/make-icons.py. Needs python3-pil and
the DejaVu fonts."""
import math
from PIL import Image, ImageDraw, ImageFont

S = 96
BG = (16, 22, 34)
FONT = "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"


def save(im, app):
    im.convert("RGB").save(f"apps/{app}/icon.ppm", format="PPM")


def hello():
    im = Image.new("RGB", (S, S), BG)
    d = ImageDraw.Draw(im)
    d.rounded_rectangle((14, 14, 82, 82), 16, fill=(255, 176, 60))
    f = ImageFont.truetype(FONT, 34)
    d.text((48, 49), "Hi", font=f, fill=BG, anchor="mm")
    save(im, "hello")


def waterfall():
    im = Image.new("RGB", (S, S), (8, 10, 16))
    px = im.load()
    stops = [(8, 10, 16), (11, 16, 48), (42, 20, 80), (122, 36, 72), (217, 96, 30), (255, 159, 28), (255, 232, 184)]

    def ramp(v):
        v = max(0.0, min(1.0, v)) * (len(stops) - 1)
        a = min(int(v), len(stops) - 2)
        f = v - a
        return tuple(int(stops[a][i] * (1 - f) + stops[a + 1][i] * f) for i in range(3))

    for y in range(30, S):
        for x in range(S):
            v = 0.12 + 0.05 * math.sin(x * 1.7 + y * 0.9)
            for c, w in ((28, 5), (64, 7)):
                if (y // 12) % 3 != 1:
                    v += 0.8 * math.exp(-((x - c) / w) ** 2)
            px[x, y] = ramp(v)
    d = ImageDraw.Draw(im)
    pts = [(x, 24 - 14 * math.exp(-((x - 28) / 5) ** 2) - 12 * math.exp(-((x - 64) / 7) ** 2)) for x in range(S)]
    d.line(pts, fill=(255, 176, 60), width=2)
    save(im, "waterfall")


def links():
    im = Image.new("RGB", (S, S), (14, 20, 30))
    d = ImageDraw.Draw(im)
    hub, around = (48, 48), [(20, 22), (78, 18), (82, 70), (24, 78), (50, 86)]
    for i, p in enumerate(around):
        d.line([hub, p], fill=(110, 210, 130) if i < 3 else (70, 90, 115), width=4)
    for p in around:
        d.ellipse((p[0] - 8, p[1] - 8, p[0] + 8, p[1] + 8), fill=(225, 232, 240))
    d.ellipse((hub[0] - 14, hub[1] - 14, hub[0] + 14, hub[1] + 14), fill=(255, 190, 60))
    save(im, "links")


def demo():
    # a lit torus seen at a tilt, on a few stars
    N = 4  # drawn at four times the size, then reduced, for smooth edges
    im = Image.new("RGB", (S * N, S * N), (4, 6, 12))
    px = im.load()
    for sx, sy, v in ((10, 14, 200), (80, 10, 150), (86, 60, 120), (14, 76, 170), (50, 6, 110), (72, 88, 190), (30, 90, 100)):
        for j in range(N):
            for i in range(N):
                px[sx * N + i, sy * N + j] = (v, v, v)
    stops = [(2, 3, 8), (6, 32, 46), (11, 85, 96), (24, 163, 154), (111, 224, 198), (232, 255, 244)]
    R, r, tilt = 27.0, 12.5, math.radians(55)
    ct, st = math.cos(tilt), math.sin(tilt)
    lx, ly, lz = -0.45, -0.55, -0.70
    for y in range(S * N):
        for x in range(S * N):
            # a ray straight into the screen, marched to the torus
            ox, oy = (x + 0.5) / N - 48, (y + 0.5) / N - 48
            t, hit = -60.0, False
            for _ in range(48):
                pz = t
                qy, qz = oy * ct - pz * st, oy * st + pz * ct
                d = math.hypot(math.hypot(ox, qz) - R, qy) - r
                if d < 0.02:
                    hit = True
                    break
                t += d
                if t > 60:
                    break
            if not hit:
                continue
            k = math.hypot(ox, qz)
            n = ((ox - ox * R / k), qy, (qz - qz * R / k))
            ny, nz = n[1] * ct + n[2] * st, -n[1] * st + n[2] * ct
            ln = math.sqrt(n[0] ** 2 + ny ** 2 + nz ** 2)
            dd = max(0.0, (n[0] * lx + ny * ly + nz * lz) / ln)
            v = min(1.0, 0.08 + 0.62 * dd + 0.34 * dd ** 26) * (len(stops) - 1)
            a = min(int(v), len(stops) - 2)
            f = v - a
            px[x, y] = tuple(int(stops[a][i] * (1 - f) + stops[a + 1][i] * f) for i in range(3))
    save(im.resize((S, S), Image.LANCZOS), "demo")


def nes():
    """A two-button pad."""
    im = Image.new("RGB", (S, S), BG)
    d = ImageDraw.Draw(im)
    d.rounded_rectangle((8, 26, 88, 70), 9, fill=(214, 216, 220))
    d.rounded_rectangle((13, 31, 83, 65), 5, fill=(36, 38, 46))
    d.rectangle((25, 37, 31, 59), fill=(214, 216, 220))     # the cross
    d.rectangle((17, 45, 39, 51), fill=(214, 216, 220))
    d.rounded_rectangle((44, 52, 50, 55), 1, fill=(120, 124, 134))   # Select, Start
    d.rounded_rectangle((53, 52, 59, 55), 1, fill=(120, 124, 134))
    d.ellipse((62, 42, 70, 50), fill=(226, 60, 52))         # B, A
    d.ellipse((73, 42, 81, 50), fill=(226, 60, 52))
    save(im, "nes")


def snake():
    im = Image.new("RGB", (S * 4, S * 4), BG)   # drawn large and shrunk, for smooth edges
    d = ImageDraw.Draw(im)
    green, w = (53, 208, 127), 56
    path = [(84, 300), (300, 300), (300, 190), (130, 190), (130, 84), (236, 84)]
    d.line(path, fill=green, width=w, joint="curve")
    for x, y in path:
        d.ellipse((x - w // 2, y - w // 2, x + w // 2, y + w // 2), fill=green)
    hx, hy = path[-1]
    d.ellipse((hx - 34, hy - 34, hx + 34, hy + 34), fill=green)
    for ey in (hy - 15, hy + 15):
        d.ellipse((hx + 2, ey - 10, hx + 22, ey + 10), fill=(255, 255, 255))
        d.ellipse((hx + 12, ey - 4, hx + 20, ey + 4), fill=(16, 16, 16))
    d.ellipse((296, 60, 344, 108), fill=(255, 90, 71))
    d.rounded_rectangle((322, 44, 340, 58), 6, fill=green)
    save(im.resize((S, S), Image.LANCZOS), "snake")


def cameras():
    # CCTV: a video camera with a person in it, as Material's "Video Camera
    # Front", white on dark blue; drawn four times over and scaled down smooth
    k = 4
    blue, white = (18, 42, 94), (244, 246, 250)
    im = Image.new("RGB", (S * k, S * k), blue)
    d = ImageDraw.Draw(im)
    d.rounded_rectangle((14 * k, 26 * k, 66 * k, 70 * k), 7 * k, fill=white)         # the body
    d.polygon([(66 * k, 41 * k), (84 * k, 30 * k), (84 * k, 66 * k), (66 * k, 55 * k)], fill=white)   # the lens
    d.ellipse((33 * k, 33 * k, 47 * k, 47 * k), fill=blue)                            # the head
    d.pieslice((26 * k, 50 * k, 54 * k, 78 * k), 180, 360, fill=blue)                 # the shoulders
    d.rectangle((26 * k, 63 * k, 54 * k, 64 * k), fill=blue)
    im = im.resize((S, S), Image.LANCZOS)
    save(im, "cameras")


def doom():
    """A cacodemon: horns, one eye, teeth."""
    N = 4
    im = Image.new("RGB", (S * N, S * N), (10, 10, 14))
    d = ImageDraw.Draw(im)

    def P(*xy):
        return tuple(v * N for v in xy)

    d.polygon(P(14, 34, 26, 6, 40, 30), fill=(196, 188, 170))
    d.polygon(P(82, 34, 70, 6, 56, 30), fill=(196, 188, 170))
    d.ellipse(P(12, 20, 84, 92), fill=(158, 38, 36))
    d.ellipse(P(16, 24, 80, 88), fill=(178, 46, 42))
    d.ellipse(P(28, 34, 68, 50), fill=(120, 26, 26))
    d.ellipse(P(34, 38, 62, 64), fill=(238, 232, 214))
    d.ellipse(P(43, 44, 53, 56), fill=(24, 14, 12))
    d.ellipse(P(24, 66, 72, 88), fill=(46, 8, 10))
    for x in (30, 41, 52, 63):
        d.polygon(P(x, 67, x + 8, 67, x + 4, 77), fill=(238, 232, 214))
    save(im.resize((S, S), Image.LANCZOS), "doom")


def ubersdr():
    # a little waterfall: noise, three carriers, a tuning cursor and band ticks
    N = 4
    im = Image.new("RGB", (S * N, S * N), (8, 12, 24))
    d = ImageDraw.Draw(im)
    d.rounded_rectangle((8 * N, 14 * N, 88 * N, 74 * N), 6 * N, fill=(14, 30, 64))
    d.rounded_rectangle((10 * N, 16 * N, 86 * N, 72 * N), 4 * N, fill=(6, 12, 30))
    for y in range(18, 71):
        for x in range(11, 86):
            v = 70 + 40 * math.sin(x * 0.7 + y * 0.3) + 30 * math.sin(x * 0.19 - y * 0.11)
            if v < 0: v = 0
            if v > 255: v = 255
            col = (0, 0, 0)
            if y < 24 + (x * 7) % 9:
                col = (0, int(v * 0.55), int(v))
            for j in range(N):
                for i in range(N):
                    im.putpixel((x * N + i, y * N + j), col)
    # a few carriers
    for cx, cc in ((22, (255, 210, 60)), (44, (255, 90, 50)), (68, (255, 210, 60))):
        d.line((cx * N, 18 * N, cx * N, 71 * N), fill=cc, width=N)
    d.line((52 * N, 18 * N, 52 * N, 71 * N), fill=(255, 40, 40), width=N)
    for i in range(6):
        x = 14 + i * 12
        d.line((x * N, 78 * N, x * N, 84 * N), fill=(90, 150, 210), width=N)
    d.rounded_rectangle((36 * N, 86 * N, 60 * N, 92 * N), 3 * N, fill=(150, 170, 200))
    save(im.resize((S, S), Image.LANCZOS), "ubersdr")


def radiohead():
    # a handheld radio's outline: antenna, body, speaker grille, and a green RX lamp
    im = Image.new("RGB", (S * 4, S * 4), BG)
    d = ImageDraw.Draw(im)
    k = 4
    d.rounded_rectangle((60 * k, 8 * k, 66 * k, 34 * k), 3 * k, fill=(200, 200, 190))
    d.rounded_rectangle((26 * k, 28 * k, 70 * k, 88 * k), 9 * k, fill=(244, 243, 238))
    d.rounded_rectangle((32 * k, 36 * k, 64 * k, 52 * k), 3 * k, fill=(23, 23, 21))
    d.ellipse((35 * k, 40 * k, 43 * k, 48 * k), fill=(53, 208, 127))
    for i in range(4):
        y = (60 + i * 6) * k
        d.rounded_rectangle((34 * k, y, 62 * k, y + 3 * k), k, fill=(102, 101, 94))
    save(im.resize((S, S), Image.LANCZOS), "radiohead")
def loopback():
    # a 9-pin serial plug, TX joined to RX by a loop
    big = 384
    im = Image.new("RGB", (big, big), BG)
    d = ImageDraw.Draw(im)
    teal = (64, 196, 180)
    shell = (200, 206, 214)
    d.rounded_rectangle((28, 196, 356, 340), 30, fill=(120, 128, 140))
    d.polygon([(52, 210), (332, 210), (300, 326), (84, 326)], fill=shell)
    top = [84 + 54 * k for k in range(5)]
    bottom = [111 + 54 * k for k in range(4)]
    for x in top:
        d.ellipse((x - 15, 232, x + 15, 262), fill=BG)
    for x in bottom:
        d.ellipse((x - 15, 280, x + 15, 310), fill=BG)
    a, b = top[1], top[2]
    for x in (a, b):
        d.ellipse((x - 17, 230, x + 17, 264), fill=teal)
    w = 22
    d.line([(a, 247), (a, 120)], fill=teal, width=w)
    d.line([(b, 247), (b, 120)], fill=teal, width=w)
    d.arc((a - w // 2, 120 - (b - a) // 2 - w // 2, b + w // 2, 120 + (b - a) // 2 + w // 2), 180, 360, fill=teal, width=w)
    save(im.resize((S, S), Image.LANCZOS), "loopback")


hello()
waterfall()
links()
demo()
nes()
snake()
cameras()
doom()
ubersdr()
radiohead()
loopback()
