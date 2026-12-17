"""Génère l'icône de ClaudeDesk (claudedesk.ico multi-tailles + claudedesk.png).

Dessin : sur un carré arrondi sombre, la bulle de discussion principale « >_ »
(couleur accent du thème) et, derrière elle en perspective, deux bulles d'agents
où s'écrivent des lignes de code. Un voile translucide relie chaque bulle à la
suivante ; un halo léger les entoure.
Rendu à 1024 px puis réduit (Lanczos).
Usage : python assets/icon/make_icon.py   (nécessite Pillow)
"""
import math
from pathlib import Path
from PIL import Image, ImageDraw, ImageFilter

HERE = Path(__file__).resolve().parent
S = 1024                      # résolution de travail
BG_TOP = (48, 46, 43)         # fond sombre, léger dégradé vertical
BG_BOT = (30, 29, 27)
ACCENT = (217, 119, 87)       # Theme.cpp : accent du thème sombre
CREAM = (250, 246, 238)
AGENT_FAR = (112, 106, 98)    # bulle d'agent la plus éloignée
AGENT_NEAR = (165, 110, 88)   # bulle d'agent intermédiaire
HALO_STRENGTH, HALO_BLUR = 0.42, 30
VEIL_ALPHA = 30


def bubble(center, scale):
    """Rectangle et rayon d'une bulle : la bulle principale réduite de `scale`."""
    w, h = 580 * scale, 350 * scale
    cx, cy = center
    return (cx - w / 2, cy - h / 2, cx + w / 2, cy + h / 2), 110 * scale


FRONT, R_FRONT = bubble((440, 615), 1.0)
NEAR, R_NEAR = bubble((560, 480), 0.84)
FAR, R_FAR = bubble((670, 350), 0.70)


def front_tail():
    x0, _, _, y1 = FRONT
    return [(x0 + 90, y1 - 50), (x0 + 240, y1 - 10), (x0 + 60, y1 + 100)]


def mix(a, b, t):
    return tuple(int(x + (y - x) * t) for x, y in zip(a, b))


def rounded_rect_points(r, rad, n=12):
    x0, y0, x1, y1 = r
    pts = []
    for cx, cy, a0 in ((x1 - rad, y0 + rad, -90), (x1 - rad, y1 - rad, 0),
                       (x0 + rad, y1 - rad, 90), (x0 + rad, y0 + rad, 180)):
        for i in range(n + 1):
            a = math.radians(a0 + 90 * i / n)
            pts.append((cx + rad * math.cos(a), cy + rad * math.sin(a)))
    return pts


def convex_hull(pts):
    pts = sorted(set(pts))

    def cross(o, a, b):
        return (a[0] - o[0]) * (b[1] - o[1]) - (a[1] - o[1]) * (b[0] - o[0])

    lower, upper = [], []
    for p in pts:
        while len(lower) >= 2 and cross(lower[-2], lower[-1], p) <= 0:
            lower.pop()
        lower.append(p)
    for p in reversed(pts):
        while len(upper) >= 2 and cross(upper[-2], upper[-1], p) <= 0:
            upper.pop()
        upper.append(p)
    return lower[:-1] + upper[:-1]


def tile_mask():
    m = Image.new("L", (S, S), 0)
    ImageDraw.Draw(m).rounded_rectangle([40, 40, S - 40, S - 40], radius=210, fill=255)
    return m


def background(tile):
    img = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    grad = Image.new("RGBA", (S, S))
    gd = ImageDraw.Draw(grad)
    for y in range(S):
        gd.line([(0, y), (S, y)], fill=mix(BG_TOP, BG_BOT, y / (S - 1)) + (255,))
    img.paste(grad, (0, 0), tile)
    return img


def halo(img, tile):
    """Lueur accent discrète autour de chaque bulle."""
    m = Image.new("L", (S, S), 0)
    d = ImageDraw.Draw(m)
    for r, rad in ((FAR, R_FAR), (NEAR, R_NEAR), (FRONT, R_FRONT)):
        d.rounded_rectangle(r, radius=rad, fill=255)
    d.polygon(front_tail(), fill=255)
    m = m.filter(ImageFilter.GaussianBlur(HALO_BLUR)).point(lambda v: int(min(255, v * HALO_STRENGTH)))
    m = Image.composite(m, Image.new("L", (S, S), 0), tile)
    layer = Image.new("RGBA", (S, S), ACCENT + (0,))
    layer.putalpha(m)
    img.alpha_composite(layer)


def veil(img, a, ra, b, rb):
    """Volume translucide reliant deux bulles (effet de perspective)."""
    layer = Image.new("RGBA", (S, S), (0, 0, 0, 0))
    hull = convex_hull(rounded_rect_points(a, ra) + rounded_rect_points(b, rb))
    ImageDraw.Draw(layer).polygon(hull, fill=CREAM + (VEIL_ALPHA,))
    img.alpha_composite(layer)


def code_lines(d, r, bg, k):
    """Lignes de code indentées, ton sur ton ; le bas passe sous la bulle de devant."""
    c = mix(bg, (20, 19, 18), 0.42)
    x, y, t = r[0] + 48 * k, r[1] + 40 * k, 17 * k
    for indent, length in ((0, 150), (36, 210), (36, 120), (72, 180), (0, 90)):
        d.rounded_rectangle([x + indent * k, y, x + (indent + length) * k, y + t], radius=t / 2, fill=c)
        y += t + 15 * k


def prompt(d, cx, cy, k):
    """Invite de terminal « >_ »."""
    w = 64 * k
    pts = [(cx - 130 * k, cy - 110 * k), (cx, cy), (cx - 130 * k, cy + 110 * k)]
    d.line(pts, fill=CREAM, width=int(w), joint="curve")
    for x, y in (pts[0], pts[2]):
        d.ellipse([x - w / 2, y - w / 2, x + w / 2, y + w / 2], fill=CREAM)
    d.rounded_rectangle([cx + 60 * k, cy + 75 * k, cx + 240 * k, cy + 75 * k + w], radius=w / 2, fill=CREAM)


def render() -> Image.Image:
    tile = tile_mask()
    img = background(tile)
    halo(img, tile)

    d = ImageDraw.Draw(img)
    d.rounded_rectangle(FAR, radius=R_FAR, fill=AGENT_FAR)
    code_lines(d, FAR, AGENT_FAR, 0.85)
    veil(img, FAR, R_FAR, NEAR, R_NEAR)

    d = ImageDraw.Draw(img)
    d.rounded_rectangle(NEAR, radius=R_NEAR, fill=AGENT_NEAR)
    code_lines(d, NEAR, AGENT_NEAR, 1.0)
    veil(img, NEAR, R_NEAR, FRONT, R_FRONT)

    d = ImageDraw.Draw(img)
    d.rounded_rectangle(FRONT, radius=R_FRONT, fill=ACCENT)
    d.polygon(front_tail(), fill=ACCENT)
    prompt(d, (FRONT[0] + FRONT[2]) / 2 - 40, (FRONT[1] + FRONT[3]) / 2 - 5, 0.72)
    return img


def main() -> None:
    big = render()
    big.resize((256, 256), Image.LANCZOS).save(HERE / "claudedesk.png")
    sizes = [16, 20, 24, 32, 40, 48, 64, 128, 256]
    big.save(HERE / "claudedesk.ico", sizes=[(s, s) for s in sizes])
    print("claudedesk.ico / claudedesk.png écrits dans", HERE)


if __name__ == "__main__":
    main()
