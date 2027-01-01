#!/usr/bin/env python3
"""The masks of MyOBS «Лицо» (data/face/masks/*.png): original vector art drawn here (Pillow + numpy).

Every picture is drawn in FACE UNITS: x along the eyes (0 = between the eyes, 1 = the distance between the eye
centres, + toward the person's left eye = the right of the picture), y down the face (same unit; the chin is at
about +1.7, the top of the forehead at about -0.8, the nose tip at +0.54). core/facetrack.cpp places each
picture by the same numbers (kMaskParts: the centre and the width of its canvas), so a change of a canvas here
must be made there too. 200 px per unit, drawn 4x larger and scaled down (smooth edges).

  python draw_masks.py <out dir>
"""
import math
import os
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

PX = 200  # px per face unit in the file
SS = 4    # supersampling


class Canvas:
    def __init__(self, x0, x1, y0, y1):
        self.x0, self.y0 = x0, y0
        self.w = int(round((x1 - x0) * PX))
        self.h = int(round((y1 - y0) * PX))
        self.img = Image.new('RGBA', (self.w * SS, self.h * SS), (0, 0, 0, 0))

    def p(self, x, y):
        return ((x - self.x0) * PX * SS, (y - self.y0) * PX * SS)

    def pts(self, seq):
        return [self.p(x, y) for x, y in seq]

    def layer(self):
        return Image.new('RGBA', self.img.size, (0, 0, 0, 0))

    def put(self, layer):
        self.img = Image.alpha_composite(self.img, layer)

    def shape(self, poly, fill, outline=None, width=0.0):
        l = self.layer()
        d = ImageDraw.Draw(l)
        d.polygon(self.pts(poly), fill=fill)
        if outline:
            d.line(self.pts(poly + [poly[0]]), fill=outline, width=max(1, int(width * PX * SS)), joint='curve')
        self.put(l)

    def gradient_shape(self, poly, top, bottom, y0, y1, xgrad=None):
        """a polygon filled with a vertical gradient from `top` (at y0) to `bottom` (at y1)"""
        mask = Image.new('L', self.img.size, 0)
        ImageDraw.Draw(mask).polygon(self.pts(poly), fill=255)
        H, W = self.img.size[1], self.img.size[0]
        ys = (np.arange(H) / (PX * SS) + self.y0)
        t = np.clip((ys - y0) / (y1 - y0), 0, 1)[:, None, None]
        c = np.array(top, np.float32)[None, None, :] * (1 - t) + np.array(bottom, np.float32)[None, None, :] * t
        c = np.broadcast_to(c, (H, W, 4)).copy()
        if xgrad is not None:
            xs = (np.arange(W) / (PX * SS) + self.x0)
            c[..., :3] *= xgrad(xs)[None, :, None]
        c[..., 3] *= np.asarray(mask, np.float32) / 255.0
        self.put(Image.fromarray(np.clip(c, 0, 255).astype(np.uint8), 'RGBA'))

    def line(self, seq, fill, width):
        l = self.layer()
        ImageDraw.Draw(l).line(self.pts(seq), fill=fill, width=max(1, int(width * PX * SS)), joint='curve')
        self.put(l)

    def ellipse(self, cx, cy, rx, ry, fill, outline=None, width=0.0):
        l = self.layer()
        a = self.p(cx - rx, cy - ry)
        b = self.p(cx + rx, cy + ry)
        ImageDraw.Draw(l).ellipse([a, b], fill=fill, outline=outline, width=max(1, int(width * PX * SS)) if outline else 0)
        self.put(l)

    def cut(self, poly):
        """make a hole (eye holes of a half mask)"""
        mask = Image.new('L', self.img.size, 0)
        ImageDraw.Draw(mask).polygon(self.pts(poly), fill=255)
        a = np.asarray(self.img).copy()
        m = np.asarray(mask) > 0
        a[m] = 0
        self.img = Image.fromarray(a, 'RGBA')

    def save(self, path):
        self.img.resize((self.w, self.h), Image.LANCZOS).save(path, optimize=True)


def ellipse_poly(cx, cy, rx, ry, n=96, squareness=0.0, rot=0.0):
    out = []
    for i in range(n):
        t = 2 * math.pi * i / n
        c, s = math.cos(t), math.sin(t)
        e = 2.0 / (2.0 + 6.0 * squareness)  # superellipse: rounder rectangles with squareness
        x = math.copysign(abs(c) ** e, c) * rx
        y = math.copysign(abs(s) ** e, s) * ry
        xr = x * math.cos(rot) - y * math.sin(rot)
        yr = x * math.sin(rot) + y * math.cos(rot)
        out.append((cx + xr, cy + yr))
    return out


def bezier(p0, p1, p2, p3, n=24):
    out = []
    for i in range(n + 1):
        t = i / n
        a = (1 - t) ** 3
        b = 3 * (1 - t) ** 2 * t
        c = 3 * (1 - t) * t ** 2
        d = t ** 3
        out.append((a * p0[0] + b * p1[0] + c * p2[0] + d * p3[0], a * p0[1] + b * p1[1] + c * p2[1] + d * p3[1]))
    return out


def mirror(poly):
    return [(-x, y) for x, y in poly]


# ---- sunglasses: rounded lenses, a thin gold frame, smoke gradient, a highlight ----
def sunglasses(path):
    c = Canvas(-1.2, 1.2, -0.45, 0.45)
    for side in (-1, 1):
        lens = ellipse_poly(0.5 * side, 0.04, 0.40, 0.29, squareness=0.35)
        c.gradient_shape(lens, (22, 26, 34, 238), (70, 48, 40, 225), -0.26, 0.33)
        c.line(lens + [lens[0]], (196, 160, 82, 255), 0.045)
        c.line(lens + [lens[0]], (238, 212, 140, 255), 0.014)
        # highlight: a soft diagonal streak
        hl = [(0.5 * side - 0.27, -0.12), (0.5 * side - 0.12, -0.2), (0.5 * side - 0.02, -0.2), (0.5 * side - 0.22, -0.02)]
        c.shape(hl, (255, 255, 255, 70))
        c.ellipse(0.5 * side + 0.2, 0.17, 0.05, 0.025, (255, 255, 255, 45))
        # temple stubs to the sides
        c.line([(0.89 * side, -0.02), (1.17 * side, -0.06)], (196, 160, 82, 255), 0.05)
    # bridge
    c.line(bezier((-0.12, -0.06), (-0.06, -0.13), (0.06, -0.13), (0.12, -0.06)), (196, 160, 82, 255), 0.045)
    c.line([(-0.5, -0.27), (0.5, -0.27)], (196, 160, 82, 0), 0.01)
    c.save(path)


# ---- carnival half mask (Venetian style): gold face with teal panels, swirls, eye holes ----
def carnival(path):
    c = Canvas(-1.35, 1.35, -0.85, 0.5)
    right = (bezier((0.0, -0.28), (0.25, -0.5), (0.75, -0.62), (1.02, -0.52))
             + bezier((1.02, -0.52), (1.3, -0.72), (1.33, -0.35), (1.18, -0.2))
             + bezier((1.18, -0.2), (1.1, 0.12), (0.9, 0.38), (0.62, 0.36))
             + bezier((0.62, 0.36), (0.38, 0.35), (0.2, 0.2), (0.06, 0.3))
             + [(0.0, 0.36)])
    outline = [(x, y) for x, y in right] + mirror(list(reversed(right)))
    c.gradient_shape(outline, (248, 214, 120, 255), (178, 118, 36, 255), -0.6, 0.36,
                     xgrad=lambda xs: 0.85 + 0.15 * np.cos(xs * 2.2))
    for side in (-1, 1):
        panel = [(side * x, y) for x, y in (bezier((0.18, -0.2), (0.45, -0.42), (0.85, -0.45), (1.05, -0.3))
                                             + bezier((1.05, -0.3), (1.0, 0.0), (0.85, 0.2), (0.62, 0.22))
                                             + bezier((0.62, 0.22), (0.4, 0.22), (0.2, 0.08), (0.18, -0.2)))]
        c.gradient_shape(panel, (40, 150, 160, 255), (18, 78, 96, 255), -0.45, 0.22)
        c.line(panel + [panel[0]], (255, 232, 160, 255), 0.02)
        # swirls
        for k in range(3):
            r = 0.06 + 0.03 * k
            arc = [(side * (1.12 + r * math.cos(t)), -0.5 + r * math.sin(t)) for t in np.linspace(0.3, 4.8, 24)]
            c.line(arc, (255, 236, 170, 255), 0.016)
        # gems
        c.ellipse(side * 0.98, -0.02, 0.045, 0.045, (160, 30, 70, 255), (255, 230, 150, 255), 0.012)
    c.line(outline + [outline[0]], (120, 74, 20, 255), 0.025)
    c.ellipse(0.0, -0.33, 0.05, 0.06, (160, 30, 70, 255), (255, 230, 150, 255), 0.012)
    for side in (-1, 1):
        hole = ellipse_poly(0.5 * side, 0.02, 0.21, 0.13, rot=-0.18 * side, squareness=0.1)
        c.line(hole + [hole[0]], (90, 52, 14, 255), 0.05)
        c.cut(hole)
    c.save(path)


# ---- cat: ears over the head, a nose and whiskers ----
def cat_ears(path):
    c = Canvas(-1.5, 1.5, -2.5, -1.15)
    for side in (-1, 1):
        outer = [(side * x, y) for x, y in (bezier((0.35, -1.22), (0.42, -1.75), (0.62, -2.2), (0.86, -2.42))
                                             + bezier((0.86, -2.42), (1.08, -2.1), (1.25, -1.7), (1.22, -1.22)))]
        c.gradient_shape(outer, (92, 88, 96, 255), (58, 54, 62, 255), -2.4, -1.2)
        inner = [(side * x, y) for x, y in (bezier((0.52, -1.3), (0.58, -1.7), (0.7, -2.0), (0.86, -2.18))
                                             + bezier((0.86, -2.18), (1.0, -1.95), (1.1, -1.65), (1.08, -1.3)))]
        c.gradient_shape(inner, (248, 170, 188, 255), (222, 120, 150, 255), -2.2, -1.3)
        c.line(outer, (40, 36, 44, 255), 0.03)
        # fur tufts
        for k in range(4):
            x = 0.6 + 0.12 * k
            c.line([(side * x, -1.3), (side * (x + 0.02), -1.45 - 0.05 * (k % 2))], (235, 235, 240, 200), 0.018)
    c.save(path)


def cat_nose(path):
    c = Canvas(-1.7, 1.7, 0.38, 1.05)
    nose = bezier((-0.16, 0.5), (-0.1, 0.45), (0.1, 0.45), (0.16, 0.5)) + bezier((0.16, 0.5), (0.12, 0.58), (0.05, 0.66), (0.0, 0.68)) \
        + bezier((0.0, 0.68), (-0.05, 0.66), (-0.12, 0.58), (-0.16, 0.5))
    c.gradient_shape(nose, (250, 150, 170, 255), (205, 90, 120, 255), 0.45, 0.68)
    c.line(nose + [nose[0]], (120, 40, 60, 255), 0.018)
    c.ellipse(-0.05, 0.51, 0.045, 0.02, (255, 255, 255, 140))
    c.line(bezier((0.0, 0.68), (0.0, 0.74), (-0.08, 0.8), (-0.16, 0.77)), (60, 40, 46, 255), 0.022)
    c.line(bezier((0.0, 0.68), (0.0, 0.74), (0.08, 0.8), (0.16, 0.77)), (60, 40, 46, 255), 0.022)
    for side in (-1, 1):
        for k, (ang, ln) in enumerate(((-0.16, 1.3), (0.0, 1.38), (0.15, 1.28))):
            x0, y0 = side * 0.36, 0.68 + 0.05 * k
            x1 = side * (0.36 + ln * math.cos(ang))
            y1 = y0 + ln * math.sin(ang) * 0.6
            c.line(bezier((x0, y0), (x0 + side * 0.4, y0 - 0.02), (x1 - side * 0.4, y1 - 0.04), (x1, y1)), (30, 30, 34, 230), 0.02)
        for k in range(3):
            c.ellipse(side * (0.26 + 0.08 * k), 0.72 + 0.03 * (k % 2), 0.018, 0.018, (50, 40, 44, 220))
    c.save(path)


# ---- crown: gold band with five points, jewels ----
def crown(path):
    c = Canvas(-0.9, 0.9, -2.5, -1.35)
    top = [(-0.78, -1.62)]
    pts = [(-0.78, -2.25), (-0.55, -1.85), (-0.3, -2.38), (0.0, -1.9), (0.3, -2.38), (0.55, -1.85), (0.78, -2.25)]
    body = [(-0.82, -1.42)] + [(-0.78, -1.62)] + pts + [(0.78, -1.62), (0.82, -1.42)]
    c.gradient_shape(body, (255, 226, 120, 255), (196, 128, 24, 255), -2.4, -1.42,
                     xgrad=lambda xs: 0.82 + 0.18 * np.cos(xs * 3.0))
    c.line(body + [body[0]], (120, 70, 10, 255), 0.022)
    band = [(-0.84, -1.66), (0.84, -1.66), (0.84, -1.4), (-0.84, -1.4)]
    c.gradient_shape(band, (238, 190, 70, 255), (170, 104, 20, 255), -1.66, -1.4)
    c.line(band + [band[0]], (120, 70, 10, 255), 0.02)
    for x, col in ((-0.55, (30, 90, 200)), (-0.27, (200, 30, 50)), (0.0, (30, 160, 80)), (0.27, (200, 30, 50)), (0.55, (30, 90, 200))):
        c.ellipse(x, -1.53, 0.075, 0.07, col + (255,), (255, 236, 160, 255), 0.014)
        c.ellipse(x - 0.025, -1.56, 0.02, 0.016, (255, 255, 255, 170))
    for x, y in ((-0.78, -2.25), (-0.3, -2.38), (0.3, -2.38), (0.78, -2.25), (0.0, -1.9)):
        c.ellipse(x, y, 0.055, 0.055, (255, 244, 200, 255), (150, 95, 20, 255), 0.012)
    c.save(path)


# ---- moustache: a dark handlebar with curled ends ----
def moustache(path):
    c = Canvas(-0.7, 0.7, 0.6, 0.98)
    half = (bezier((0.0, 0.7), (0.12, 0.66), (0.3, 0.68), (0.46, 0.78))
            + bezier((0.46, 0.78), (0.56, 0.83), (0.64, 0.78), (0.62, 0.7))
            + bezier((0.62, 0.7), (0.6, 0.64), (0.54, 0.66), (0.56, 0.7))
            + bezier((0.56, 0.7), (0.56, 0.78), (0.44, 0.9), (0.28, 0.87))
            + bezier((0.28, 0.87), (0.16, 0.85), (0.06, 0.8), (0.0, 0.79)))
    poly = mirror(list(reversed(half))) + half
    c.gradient_shape(poly, (70, 46, 30, 255), (38, 24, 16, 255), 0.66, 0.9)
    c.line(poly + [poly[0]], (26, 16, 10, 255), 0.01)
    for k in range(9):
        x = 0.05 + 0.05 * k
        for side in (-1, 1):
            c.line([(side * x, 0.73 + 0.005 * k), (side * (x + 0.04), 0.82)], (110, 78, 52, 160), 0.008)
    c.save(path)


# ---- medical mask: light blue, pleats, ear loops ----
def medical(path):
    c = Canvas(-1.25, 1.25, 0.1, 1.9)
    body = (bezier((-0.95, 0.42), (-0.5, 0.22), (0.5, 0.22), (0.95, 0.42))
            + bezier((0.95, 0.42), (1.0, 0.8), (0.98, 1.2), (0.9, 1.42))
            + bezier((0.9, 1.42), (0.6, 1.85), (-0.6, 1.85), (-0.9, 1.42))
            + bezier((-0.9, 1.42), (-0.98, 1.2), (-1.0, 0.8), (-0.95, 0.42)))
    for side in (-1, 1):  # ear loops
        c.line(bezier((side * 0.93, 0.48), (side * 1.2, 0.5), (side * 1.24, 0.75), (side * 1.2, 0.95)), (235, 238, 242, 255), 0.03)
        c.line(bezier((side * 0.9, 1.36), (side * 1.18, 1.3), (side * 1.24, 1.1), (side * 1.2, 0.95)), (235, 238, 242, 255), 0.03)
    c.gradient_shape(body, (196, 226, 240, 255), (150, 196, 222, 255), 0.25, 1.8,
                     xgrad=lambda xs: 0.9 + 0.1 * np.cos(xs * 1.6))
    for k, y in enumerate((0.62, 0.9, 1.18)):  # pleats: a shadow line and a light line
        c.line(bezier((-0.95, y + 0.02), (-0.4, y - 0.06), (0.4, y - 0.06), (0.95, y + 0.02)), (110, 150, 178, 200), 0.02)
        c.line(bezier((-0.95, y + 0.05), (-0.4, y - 0.03), (0.4, y - 0.03), (0.95, y + 0.05)), (235, 248, 255, 170), 0.012)
    c.line(bezier((-0.55, 0.32), (-0.2, 0.24), (0.2, 0.24), (0.55, 0.32)), (230, 235, 240, 255), 0.03)  # nose wire
    c.line(body + [body[0]], (120, 160, 188, 255), 0.018)
    c.save(path)


if __name__ == '__main__':
    out = sys.argv[1] if len(sys.argv) > 1 else '.'
    os.makedirs(out, exist_ok=True)
    for name, fn in (('sunglasses', sunglasses), ('carnival', carnival), ('cat_ears', cat_ears), ('cat_nose', cat_nose),
                     ('crown', crown), ('moustache', moustache), ('medical', medical)):
        fn(os.path.join(out, name + '.png'))
        print(name)
