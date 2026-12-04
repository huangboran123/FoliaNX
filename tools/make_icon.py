"""Rebuild the 256x256 Switch Homebrew icon for FoliaNX in a full-bleed wiliwili-inspired style."""
import math
from pathlib import Path

from PIL import Image, ImageDraw, ImageFilter

ROOT = Path(__file__).resolve().parent.parent
SIZE = 1024


def lerp(a: float, b: float, t: float) -> float:
    return a + (b - a) * t


def lerp_rgb(
    c1: tuple[int, int, int], c2: tuple[int, int, int], t: float
) -> tuple[int, int, int]:
    t = max(0.0, min(1.0, t))
    return (
        int(round(lerp(c1[0], c2[0], t))),
        int(round(lerp(c1[1], c2[1], t))),
        int(round(lerp(c1[2], c2[2], t))),
    )


def make_full_bleed_background() -> Image.Image:
    """Full-bleed luminous Folia aurora indigo-violet gradient (edge-to-edge, no inner box)."""
    small = 256
    bg = Image.new("RGB", (small, small))
    px = bg.load()

    top_col = (84, 146, 255)      # Luminous periwinkle sky
    mid_col = (114, 78, 250)      # Vivid Folia iris-indigo
    bot_col = (146, 42, 224)      # Rich royal orchid-violet
    cyan_glow = (102, 214, 255)   # Subtle upper-left aurora sheen
    rose_glow = (218, 96, 238)    # Soft lower-right orchid bloom

    for y in range(small):
        v = y / (small - 1)
        for x in range(small):
            u = x / (small - 1)
            t = max(0.0, min(1.0, 0.72 * v + 0.28 * u))
            if t < 0.52:
                r, g, b = lerp_rgb(top_col, mid_col, t / 0.52)
            else:
                r, g, b = lerp_rgb(mid_col, bot_col, (t - 0.52) / 0.48)

            # Soft cyan-sky aurora bloom in upper-left.
            dist1 = math.hypot(u - 0.12, v - 0.10)
            g1 = max(0.0, 1.0 - dist1 / 0.72) ** 2.1 * 0.34
            if g1 > 0.0:
                r = int(round(lerp(r, cyan_glow[0], g1)))
                g = int(round(lerp(g, cyan_glow[1], g1)))
                b = int(round(lerp(b, cyan_glow[2], g1)))

            # Soft orchid-magenta bloom in lower-right.
            dist2 = math.hypot(u - 0.90, v - 0.86)
            g2 = max(0.0, 1.0 - dist2 / 0.68) ** 2.2 * 0.28
            if g2 > 0.0:
                r = int(round(lerp(r, rose_glow[0], g2)))
                g = int(round(lerp(g, rose_glow[1], g2)))
                b = int(round(lerp(b, rose_glow[2], g2)))

            px[x, y] = (r, g, b)

    return bg.resize((SIZE, SIZE), Image.Resampling.BICUBIC).convert("RGBA")


def stroke_polyline(
    draw: ImageDraw.ImageDraw, pts: list[tuple[float, float]], color, width: int
) -> None:
    r = width / 2.0
    for i in range(len(pts) - 1):
        draw.line((pts[i], pts[i + 1]), fill=color, width=width)
    for x, y in pts:
        draw.ellipse((x - r, y - r, x + r, y + r), fill=color)


def sample_cubic(
    a: tuple[float, float],
    b: tuple[float, float],
    c: tuple[float, float],
    d: tuple[float, float],
    steps: int = 40,
) -> list[tuple[float, float]]:
    pts = []
    for i in range(steps + 1):
        t = i / steps
        s = 1.0 - t
        pts.append(
            (
                s**3 * a[0] + 3 * s * s * t * b[0] + 3 * s * t * t * c[0] + t**3 * d[0],
                s**3 * a[1] + 3 * s * s * t * b[1] + 3 * s * t * t * c[1] + t**3 * d[1],
            )
        )
    return pts


def mirror_x(pts: list[tuple[float, float]]) -> list[tuple[float, float]]:
    return [(SIZE - x, y) for x, y in pts]


def make_joycon_watermark() -> Image.Image:
    """Clean single-stroke translucent Switch Joy-Con Grip silhouette inspired by wiliwili."""
    # Draw opaque white onto an 8-bit mask first so intersecting joints never double-blend alpha.
    mask = Image.new("L", (SIZE, SIZE), 0)
    d = ImageDraw.Draw(mask)
    sw = 34
    white = 255

    # Left Joy-Con outer Comfort Grip contour.
    left_outer: list[tuple[float, float]] = [(402, 240)]
    left_outer += sample_cubic((402, 240), (324, 212), (242, 206), (194, 266), 32)
    left_outer += sample_cubic((194, 266), (150, 322), (96, 540), (88, 636), 36)
    left_outer += sample_cubic((88, 636), (80, 738), (154, 804), (244, 804), 32)
    left_outer += sample_cubic((244, 804), (294, 804), (326, 774), (344, 718), 24)
    left_outer += [(402, 240)]
    stroke_polyline(d, left_outer, white, sw)

    # Right Joy-Con (exact mirror).
    stroke_polyline(d, mirror_x(left_outer), white, sw)

    # Top bridge bar & inner arch between Joy-Con rails.
    stroke_polyline(d, [(396, 258), (628, 258)], white, sw)
    center_arch = [(346, 694)]
    center_arch += sample_cubic((346, 694), (378, 430), (414, 344), (470, 344), 28)
    center_arch += [(554, 344)]
    center_arch += sample_cubic((554, 344), (610, 344), (646, 430), (678, 694), 28)
    stroke_polyline(d, center_arch, white, sw)

    def ring(cx: float, cy: float, r: float) -> None:
        d.ellipse((cx - r, cy - r, cx + r, cy + r), outline=white, width=22)

    def dot(cx: float, cy: float, r: float = 16.0) -> None:
        d.ellipse((cx - r, cy - r, cx + r, cy + r), fill=white)

    # Left Joy-Con: analog stick upper-left, D-pad dots below.
    ring(268, 354, 46)
    dot(244, 488)
    dot(228, 578)
    dot(188, 524)
    dot(282, 542)

    # Right Joy-Con: ABXY dots upper-right, analog stick below.
    dot(SIZE - 266, 314)
    dot(SIZE - 252, 398)
    dot(SIZE - 304, 348)
    dot(SIZE - 214, 364)
    ring(SIZE - 242, 534, 46)

    # Uniform ~18% translucent white watermark.
    soft_mask = mask.filter(ImageFilter.GaussianBlur(1.2)).point(
        lambda p: int(p * 46 / 255)
    )
    layer = Image.new("RGBA", (SIZE, SIZE), (255, 255, 255, 0))
    layer.putalpha(soft_mask)
    return layer


def draw_gradient_rounded_rect(
    target: Image.Image,
    box: tuple[float, float, float, float],
    radius: float,
    left_col: tuple[int, int, int],
    right_col: tuple[int, int, int],
) -> None:
    """Draw a rounded rectangle filled with a smooth horizontal two-tone sheen."""
    x0, y0, x1, y1 = (int(round(v)) for v in box)
    w = max(1, x1 - x0)
    h = max(1, y1 - y0)

    grad = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    gpx = grad.load()
    for x in range(w):
        t = x / max(1, w - 1)
        r, g, b = lerp_rgb(left_col, right_col, t)
        for y in range(h):
            gpx[x, y] = (r, g, b, 255)

    mask = Image.new("L", (w, h), 0)
    md = ImageDraw.Draw(mask)
    md.rounded_rectangle((0, 0, w - 1, h - 1), radius=radius, fill=255)
    grad.putalpha(mask)
    target.alpha_composite(grad, (x0, y0))


def make_foreground_emblem() -> tuple[Image.Image, Image.Image]:
    """Authentic Folia 4-block architectural 'F' emblem centered cleanly over full-bleed backdrop (no NX text)."""
    fg = Image.new("RGBA", (SIZE, SIZE), (0, 0, 0, 0))
    d = ImageDraw.Draw(fg)

    white = (255, 255, 255, 255)

    # Exact relative proportions from folia-major/public/icon.svg (250x340 native bounding box).
    scale = 1.92
    emblem_w = 250.0 * scale
    emblem_h = 340.0 * scale
    # Blend geometric center (125) and area-weighted centroid (95.6) so 'F' sits optically dead-center over Joy-Con.
    ox = (SIZE - emblem_w) * 0.5 + 28.0
    oy = (SIZE - emblem_h) * 0.5
    rad = 26.0

    def rect_box(rx: float, ry: float, rw: float, rh: float) -> tuple[float, float, float, float]:
        return (
            ox + rx * scale,
            oy + ry * scale,
            ox + (rx + rw) * scale,
            oy + (ry + rh) * scale,
        )

    # 1. Top-left vertical pillar (pure white)
    d.rounded_rectangle(rect_box(0, 0, 88, 156), radius=rad, fill=white)
    # 2. Top-right floating bar (luminous Folia warm champagne-gold highlight)
    draw_gradient_rounded_rect(
        fg,
        rect_box(100, 0, 150, 84),
        radius=rad,
        left_col=(255, 246, 206),
        right_col=(255, 212, 102),
    )
    # 3. Middle horizontal bar (pure white)
    d.rounded_rectangle(rect_box(0, 168, 200, 80), radius=rad, fill=white)
    # 4. Bottom anchor foot (pure white)
    d.rounded_rectangle(rect_box(0, 260, 88, 80), radius=rad, fill=white)

    # Soft directional violet-tinted drop shadow under the white foreground emblem.
    alpha = fg.getchannel("A")
    shadow_mask = alpha.filter(ImageFilter.GaussianBlur(24))
    shadow = Image.new("RGBA", (SIZE, SIZE), (26, 10, 96, 0))
    scaled_mask = shadow_mask.point(lambda p: int(p * 0.34))
    shadow.putalpha(scaled_mask)
    shifted_shadow = Image.new("RGBA", (SIZE, SIZE), (0, 0, 0, 0))
    shifted_shadow.alpha_composite(shadow, (0, 16))

    return shifted_shadow, fg


def make_icon() -> Path:
    canvas = make_full_bleed_background()
    canvas.alpha_composite(make_joycon_watermark())
    shadow, fg = make_foreground_emblem()
    canvas.alpha_composite(shadow)
    canvas.alpha_composite(fg)

    out_path = ROOT / "art" / "icon.jpg"
    out_path.parent.mkdir(parents=True, exist_ok=True)
    # Switch elf2nro requires a 256x256 baseline (non-progressive) JPEG.
    canvas.convert("RGB").resize((256, 256), Image.Resampling.LANCZOS).save(
        out_path, format="JPEG", quality=94, optimize=True, progressive=False
    )
    return out_path


if __name__ == "__main__":
    p = make_icon()
    print(f"Generated {p} ({p.stat().st_size} bytes)")
