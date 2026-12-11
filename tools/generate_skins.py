#!/usr/bin/env python3
"""Generate the bundled BMP skins used by LockKingPlayer.

Only the Python standard library is used.  Every bitmap is drawn from
primitives (gradients, rounded rectangles and simple vector icons), so the
repository does not depend on external artwork or licensed fonts.
"""

from __future__ import annotations

import os
import struct


PALETTES = {
    "浅蓝黑绿": {
        "style": "metal",
        "bg_top": (22, 68, 105),
        "bg_bottom": (5, 21, 38),
        "frame": (39, 120, 172),
        "frame_dark": (16, 61, 96),
        "frame_light": (112, 190, 226),
        "screen": (3, 8, 9),
        "accent": (0, 196, 128),
        "accent_dim": (0, 118, 92),
        "text": (224, 244, 255),
        "muted": (127, 178, 204),
        "button_top": (66, 151, 198),
        "button_bottom": (24, 82, 125),
        "hot_top": (99, 184, 223),
        "hot_bottom": (42, 110, 158),
        "pressed_top": (13, 62, 100),
        "pressed_bottom": (7, 38, 65),
        "disabled_top": (78, 96, 108),
        "disabled_bottom": (48, 62, 72),
        "display_name": "浅蓝黑绿",
        "author": "周师",
    },
    "暖夜金橙": {
        "style": "classic",
        "bg_top": (78, 40, 66),
        "bg_bottom": (17, 10, 24),
        "frame": (186, 100, 48),
        "frame_dark": (83, 39, 31),
        "frame_light": (248, 187, 100),
        "screen": (13, 7, 13),
        "accent": (255, 190, 70),
        "accent_dim": (154, 100, 36),
        "text": (255, 240, 216),
        "muted": (200, 157, 133),
        "button_top": (214, 126, 62),
        "button_bottom": (126, 58, 38),
        "hot_top": (247, 170, 89),
        "hot_bottom": (165, 82, 47),
        "pressed_top": (112, 49, 34),
        "pressed_bottom": (62, 25, 25),
        "disabled_top": (101, 87, 89),
        "disabled_bottom": (57, 47, 52),
        "display_name": "暖夜金橙",
        "author": "周师",
    },
}


def parse_hex_color(value) -> tuple[int, int, int] | str:
    """解析 skin.ini 里的颜色：#RRGGBB -> (r,g,b)，其余字符串原样返回。"""
    if isinstance(value, str) and value.startswith("#") and len(value) == 7:
        try:
            return (int(value[1:3], 16), int(value[3:5], 16), int(value[5:7], 16))
        except ValueError:
            return value
    return value


# skin.ini 键 -> palette 键。skin.ini 是每套皮肤的唯一配置源，
# 其中 Border/Background/TitleTop/TitleBottom/BodyTop/BodyBottom 是 C++ 运行时兼容键，
# 值与对应的主键相同，读取时无需重复映射。
INI_TO_PALETTE = {
    "Name": "display_name",
    "Style": "style",
    "Layout": "layout",
    "Author": "author",
    "BgTop": "bg_top",
    "BgBottom": "bg_bottom",
    "Frame": "frame",
    "FrameDark": "frame_dark",
    "FrameLight": "frame_light",
    "Screen": "screen",
    "Text": "text",
    "Muted": "muted",
    "Accent": "accent",
    "AccentDim": "accent_dim",
    "ButtonTop": "button_top",
    "ButtonBottom": "button_bottom",
    "HotTop": "hot_top",
    "HotBottom": "hot_bottom",
    "PressedTop": "pressed_top",
    "PressedBottom": "pressed_bottom",
    "DisabledTop": "disabled_top",
    "DisabledBottom": "disabled_bottom",
}


def load_palette(directory: str, fallback: dict) -> dict:
    """从皮肤目录的 skin.ini 读取配色；没有或未写全的键用 PALETTES 模板补齐。"""
    path = os.path.join(directory, "skin.ini")
    if not os.path.isfile(path):
        return dict(fallback)
    palette = dict(fallback)
    try:
        with open(path, "r", encoding="utf-8-sig") as handle:
            for line in handle:
                line = line.strip()
                if not line or line.startswith("[") or "=" not in line:
                    continue
                key, value = line.split("=", 1)
                target = INI_TO_PALETTE.get(key.strip())
                if target is not None:
                    palette[target] = parse_hex_color(value.strip())
    except (OSError, UnicodeError):
        return dict(fallback)
    return palette


def clamp_channel(value: float) -> int:
    return max(0, min(255, int(round(value))))


def rgba(color):
    """Normalize an RGB triple (or RGBA tuple) to a 4-channel pixel."""
    if len(color) == 4:
        return color
    return (color[0], color[1], color[2], 255)


def mix(a, b, t: float):
    t = max(0.0, min(1.0, t))
    return (
        clamp_channel(a[0] + (b[0] - a[0]) * t),
        clamp_channel(a[1] + (b[1] - a[1]) * t),
        clamp_channel(a[2] + (b[2] - a[2]) * t),
    )


def shade(color, amount: float):
    if amount >= 0:
        return mix(color, (255, 255, 255), amount)
    return mix(color, (0, 0, 0), -amount)


def hex_color(color) -> str:
    return "#{:02X}{:02X}{:02X}".format(*color)


class Canvas:
    """Small software rasterizer with 2x supersampling."""

    def __init__(self, width: int, height: int, background=(0, 0, 0, 255), scale: int = 2):
        self.width = width
        self.height = height
        self.scale = scale
        self.pw = width * scale
        self.ph = height * scale
        pixel = rgba(background)
        self.pixels = [[pixel for _ in range(self.pw)] for _ in range(self.ph)]

    def s(self, value: float) -> int:
        return int(round(value * self.scale))

    def pset(self, x: int, y: int, color) -> None:
        if 0 <= x < self.pw and 0 <= y < self.ph:
            self.pixels[y][x] = color

    def fill_rect(self, x0, y0, x1, y1, color) -> None:
        left, right = sorted((self.s(x0), self.s(x1)))
        top, bottom = sorted((self.s(y0), self.s(y1)))
        left, right = max(0, left), min(self.pw - 1, right)
        top, bottom = max(0, top), min(self.ph - 1, bottom)
        for y in range(top, bottom + 1):
            for x in range(left, right + 1):
                self.pixels[y][x] = color

    def vgrad(self, x0, y0, x1, y1, top_color, bottom_color) -> None:
        left, right = sorted((self.s(x0), self.s(x1)))
        top, bottom = sorted((self.s(y0), self.s(y1)))
        span = max(1, bottom - top)
        for y in range(max(0, top), min(self.ph, bottom + 1)):
            color = mix(top_color, bottom_color, (y - top) / span)
            for x in range(max(0, left), min(self.pw, right + 1)):
                self.pixels[y][x] = color

    def hgrad(self, x0, y0, x1, y1, left_color, right_color) -> None:
        left, right = sorted((self.s(x0), self.s(x1)))
        top, bottom = sorted((self.s(y0), self.s(y1)))
        span = max(1, right - left)
        for x in range(max(0, left), min(self.pw, right + 1)):
            color = mix(left_color, right_color, (x - left) / span)
            for y in range(max(0, top), min(self.ph, bottom + 1)):
                self.pixels[y][x] = color

    def line(self, x0, y0, x1, y1, color, width=1) -> None:
        ax, ay, bx, by = self.s(x0), self.s(y0), self.s(x1), self.s(y1)
        half = max(0.5, self.s(width) / 2.0)
        dx, dy = bx - ax, by - ay
        length_sq = dx * dx + dy * dy
        left = max(0, int(min(ax, bx) - half - 1))
        right = min(self.pw - 1, int(max(ax, bx) + half + 1))
        top = max(0, int(min(ay, by) - half - 1))
        bottom = min(self.ph - 1, int(max(ay, by) + half + 1))
        for y in range(top, bottom + 1):
            for x in range(left, right + 1):
                if length_sq == 0:
                    dist = ((x - ax) ** 2 + (y - ay) ** 2) ** 0.5
                else:
                    t = max(0.0, min(1.0, ((x - ax) * dx + (y - ay) * dy) / length_sq))
                    px, py = ax + t * dx, ay + t * dy
                    dist = ((x - px) ** 2 + (y - py) ** 2) ** 0.5
                if dist <= half:
                    self.pixels[y][x] = color

    def polygon(self, points, color) -> None:
        pts = [(self.s(x), self.s(y)) for x, y in points]
        if len(pts) < 3:
            return
        min_x = max(0, min(p[0] for p in pts))
        max_x = min(self.pw - 1, max(p[0] for p in pts))
        min_y = max(0, min(p[1] for p in pts))
        max_y = min(self.ph - 1, max(p[1] for p in pts))
        for y in range(min_y, max_y + 1):
            for x in range(min_x, max_x + 1):
                inside = False
                j = len(pts) - 1
                for i in range(len(pts)):
                    xi, yi = pts[i]
                    xj, yj = pts[j]
                    if (yi > y) != (yj > y):
                        crossing = (xj - xi) * (y - yi) / float(yj - yi) + xi
                        if x < crossing:
                            inside = not inside
                    j = i
                if inside:
                    self.pixels[y][x] = color

    def ellipse(self, x0, y0, x1, y1, color) -> None:
        left, right = sorted((self.s(x0), self.s(x1)))
        top, bottom = sorted((self.s(y0), self.s(y1)))
        cx, cy = (left + right) / 2.0, (top + bottom) / 2.0
        rx, ry = max(1.0, (right - left) / 2.0), max(1.0, (bottom - top) / 2.0)
        for y in range(max(0, top), min(self.ph, bottom + 1)):
            for x in range(max(0, left), min(self.pw, right + 1)):
                if ((x - cx) / rx) ** 2 + ((y - cy) / ry) ** 2 <= 1.0:
                    self.pixels[y][x] = color

    @staticmethod
    def _inside_round(x, y, left, top, right, bottom, radius) -> bool:
        radius = min(radius, (right - left) / 2.0, (bottom - top) / 2.0)
        if radius <= 0:
            return left <= x <= right and top <= y <= bottom
        cx1, cx2 = left + radius, right - radius
        cy1, cy2 = top + radius, bottom - radius
        if x < cx1 and y < cy1:
            return (x - cx1) ** 2 + (y - cy1) ** 2 <= radius ** 2
        if x > cx2 and y < cy1:
            return (x - cx2) ** 2 + (y - cy1) ** 2 <= radius ** 2
        if x < cx1 and y > cy2:
            return (x - cx1) ** 2 + (y - cy2) ** 2 <= radius ** 2
        if x > cx2 and y > cy2:
            return (x - cx2) ** 2 + (y - cy2) ** 2 <= radius ** 2
        return left <= x <= right and top <= y <= bottom

    def rounded_rect(self, x0, y0, x1, y1, radius, fill, outline=None,
                     outline_width=1, gradient=None) -> None:
        left, right = sorted((self.s(x0), self.s(x1)))
        top, bottom = sorted((self.s(y0), self.s(y1)))
        r = self.s(radius)
        if outline is not None:
            for y in range(top, bottom + 1):
                for x in range(left, right + 1):
                    if self._inside_round(x, y, left, top, right, bottom, r):
                        self.pixels[y][x] = outline
        ow = max(1, self.s(outline_width))
        for y in range(top + ow, bottom - ow + 1):
            for x in range(left + ow, right - ow + 1):
                if self._inside_round(x, y, left + ow, top + ow, right - ow, bottom - ow,
                                      max(0, r - ow)):
                    color = fill
                    if gradient is not None:
                        color = mix(gradient[0], gradient[1],
                                    (y - top) / max(1, bottom - top))
                    self.pixels[y][x] = color

    def downsample(self):
        """Return non-premultiplied RGBA pixels with alpha-aware antialiasing."""
        result = []
        for y in range(self.height):
            row = []
            for x in range(self.width):
                total_r = total_g = total_b = total_a = 0.0
                for sy in range(y * self.scale, (y + 1) * self.scale):
                    for sx in range(x * self.scale, (x + 1) * self.scale):
                        r, g, b, a = rgba(self.pixels[sy][sx])
                        weight = a / 255.0
                        total_r += r * weight
                        total_g += g * weight
                        total_b += b * weight
                        total_a += a
                count = self.scale * self.scale
                alpha = total_a / count
                if alpha <= 0.5:
                    row.append((0, 0, 0, 0))
                else:
                    weight_sum = total_a / 255.0
                    row.append((clamp_channel(total_r / weight_sum),
                                clamp_channel(total_g / weight_sum),
                                clamp_channel(total_b / weight_sum),
                                clamp_channel(alpha)))
            result.append(row)
        return result

    def save(self, path: str, alpha: bool = False) -> None:
        rows = self.downsample()
        channels = 4 if alpha else 3
        bit_count = 32 if alpha else 24
        row_size = self.width * channels
        stride = (row_size + 3) // 4 * 4
        pixel_offset = 14 + 40
        if alpha:
            # BITMAPV4HEADER with alpha bit mask so GDI keeps the alpha channel.
            info_size = 108
            pixel_offset = 14 + info_size
        header = struct.pack("<2sIHHI", b"BM", pixel_offset + stride * self.height, 0, 0, pixel_offset)
        # 32 位带 alpha 的位图必须用 BI_BITFIELDS(3) 并附带通道掩码；
        # 写成 BI_RGB(0) 会让 GDI 的 LoadImage 忽略甚至拒绝加载 alpha 位图。
        compression = 3 if alpha else 0
        info = struct.pack("<IiiHHIIiiII", info_size if alpha else 40,
                           self.width, self.height, 1, bit_count, compression,
                           stride * self.height, 2835, 2835, 0, 0)
        if alpha:
            # Masks: red 0x00FF0000, green 0x0000FF00, blue 0x000000FF, alpha 0xFF000000.
            info += struct.pack("<IIII", 0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000)
            info += struct.pack("<I", 0)  # CSType = LCS_CALIBRATED_RGB
            info += bytes(36)  # CIEXYZTRIPLE endpoints
            info += struct.pack("<III", 0, 0, 0)  # gamma red / green / blue
        payload = bytearray()
        for y in range(self.height - 1, -1, -1):
            for r, g, b, a in rows[y]:
                if alpha:
                    payload += struct.pack("<4B", b, g, r, a)
                else:
                    payload += struct.pack("<3B", b, g, r)
            payload += bytes(stride - row_size)
        with open(path, "wb") as handle:
            handle.write(header + info + payload)


SEGMENTS = {
    "0": (0, 1, 2, 3, 4, 5),
    "1": (1, 2),
    "2": (0, 1, 6, 4, 3),
    "3": (0, 1, 6, 2, 3),
    "4": (5, 6, 1, 2),
    "5": (0, 5, 6, 2, 3),
    "6": (0, 5, 6, 4, 2, 3),
    "7": (0, 1, 2),
    "8": (0, 1, 2, 3, 4, 5, 6),
    "9": (0, 1, 2, 3, 5, 6),
}

SEGMENT_LINES = {
    0: ((1, 0), (7, 0)),
    1: ((7, 1), (7, 5)),
    2: ((7, 6), (7, 10)),
    3: ((1, 11), (7, 11)),
    4: ((1, 6), (1, 10)),
    5: ((1, 1), (1, 5)),
    6: ((1, 5.5), (7, 5.5)),
}


def draw_digit(canvas: Canvas, cx: float, cy: float, digit: str, color, scale=1.0) -> None:
    left, top = cx - 4 * scale, cy - 6 * scale
    for index in SEGMENTS.get(digit, ()):
        (x0, y0), (x1, y1) = SEGMENT_LINES[index]
        canvas.line(left + x0 * scale, top + y0 * scale,
                    left + x1 * scale, top + y1 * scale, color, 1.7 * scale)


def draw_icon(canvas: Canvas, cx: float, cy: float, kind: str, color, size=1.0) -> None:
    """现代简约线性图标：统一 1.25px 描边、圆润几何、克制留白。"""
    s = size
    lw = 1.3 * s
    if kind == "play":
        # 圆润三角：实心但收窄，避免笨重。
        canvas.polygon([(cx - 3 * s, cy - 5.5 * s), (cx - 3 * s, cy + 5.5 * s),
                        (cx + 5.5 * s, cy)], color)
    elif kind == "pause":
        canvas.rounded_rect(cx - 5 * s, cy - 5.5 * s, cx - 1.5 * s, cy + 5.5 * s, 0.8 * s, color)
        canvas.rounded_rect(cx + 1.5 * s, cy - 5.5 * s, cx + 5 * s, cy + 5.5 * s, 0.8 * s, color)
    elif kind == "stop":
        canvas.rounded_rect(cx - 4.5 * s, cy - 4.5 * s, cx + 4.5 * s, cy + 4.5 * s, 1 * s, color)
    elif kind == "prev":
        canvas.rounded_rect(cx - 6 * s, cy - 5.5 * s, cx - 4.3 * s, cy + 5.5 * s, 0.7 * s, color)
        canvas.polygon([(cx + 4.5 * s, cy - 5.5 * s), (cx + 4.5 * s, cy + 5.5 * s),
                        (cx - 3.5 * s, cy)], color)
    elif kind == "next":
        canvas.rounded_rect(cx + 4.3 * s, cy - 5.5 * s, cx + 6 * s, cy + 5.5 * s, 0.7 * s, color)
        canvas.polygon([(cx - 4.5 * s, cy - 5.5 * s), (cx - 4.5 * s, cy + 5.5 * s),
                        (cx + 3.5 * s, cy)], color)
    elif kind in ("mute", "muted"):
        canvas.polygon([(cx - 6 * s, cy - 2.8 * s), (cx - 3 * s, cy - 2.8 * s),
                        (cx + 0.5 * s, cy - 5.5 * s), (cx + 0.5 * s, cy + 5.5 * s),
                        (cx - 3 * s, cy + 2.8 * s), (cx - 6 * s, cy + 2.8 * s)], color)
        if kind == "muted":
            # 静音：喇叭 + 交叉叉号
            canvas.line(cx + 3 * s, cy - 4 * s, cx + 7 * s, cy + 4 * s, color, lw)
            canvas.line(cx + 7 * s, cy - 4 * s, cx + 3 * s, cy + 4 * s, color, lw)
        else:
            # 非静音：喇叭 + 两道声波弧线，和叉号一眼可分
            canvas.line(cx + 2.5 * s, cy - 3 * s, cx + 4.5 * s, cy - 1.5 * s, color, lw)
            canvas.line(cx + 4.5 * s, cy - 1.5 * s, cx + 4.5 * s, cy + 1.5 * s, color, lw)
            canvas.line(cx + 4.5 * s, cy + 1.5 * s, cx + 2.5 * s, cy + 3 * s, color, lw)
            canvas.line(cx + 5.8 * s, cy - 4.5 * s, cx + 7 * s, cy - 3 * s, color, 0.9 * s)
            canvas.line(cx + 7 * s, cy - 3 * s, cx + 7 * s, cy + 3 * s, color, 0.9 * s)
            canvas.line(cx + 7 * s, cy + 3 * s, cx + 5.8 * s, cy + 4.5 * s, color, 0.9 * s)
    elif kind in ("open", "browser"):
        canvas.polygon([(cx - 8 * s, cy - 4 * s), (cx - 2 * s, cy - 4 * s),
                        (cx, cy - 2 * s), (cx + 8 * s, cy - 2 * s),
                        (cx + 8 * s, cy + 6 * s), (cx - 8 * s, cy + 6 * s)], color)
        canvas.line(cx - 8 * s, cy - 0.5 * s, cx + 8 * s, cy - 0.5 * s, shade(color, -0.25), 0.8 * s)
        if kind == "browser":
            canvas.ellipse(cx + 2 * s, cy + 1 * s, cx + 7 * s, cy + 6 * s, shade(color, -0.4))
            canvas.line(cx + 6 * s, cy + 4 * s, cx + 9 * s, cy + 7 * s, color, lw)
    elif kind == "lyric":
        canvas.ellipse(cx - 5 * s, cy + 2 * s, cx + 0.5 * s, cy + 6 * s, color)
        canvas.line(cx + 0.5 * s, cy + 4 * s, cx + 0.5 * s, cy - 6 * s, color, 1.6 * s)
        canvas.polygon([(cx + 0.5 * s, cy - 6 * s), (cx + 6 * s, cy - 3.8 * s),
                        (cx + 0.5 * s, cy - 1.6 * s)], color)
    elif kind == "equalizer":
        for index, height in enumerate((4.5, 8, 5.5)):
            x = cx + (index - 1) * 5 * s
            canvas.line(x, cy - 5.5 * s, x, cy + 5.5 * s, color, lw)
            canvas.ellipse(x - 1.6 * s, cy + 5.5 * s - height * s - 1.6 * s,
                           x + 1.6 * s, cy + 5.5 * s - height * s + 1.6 * s, color)
    elif kind == "playlist":
        for row in range(3):
            yy = cy + (row - 1) * 4 * s
            canvas.line(cx - 6 * s, yy, cx + 7 * s, yy, color, 1.2 * s)
            canvas.ellipse(cx - 8.5 * s, yy - 1 * s, cx - 6.5 * s, yy + 1 * s, color)
    elif kind == "minimize":
        canvas.line(cx - 6 * s, cy + 3.5 * s, cx + 6 * s, cy + 3.5 * s, color, 1.6 * s)
    elif kind == "minimode":
        # 迷你模式切换：左右相向的尖括号 <>，直观表示收起/展开。
        stroke = 1.5 * s
        canvas.line(cx - 3 * s, cy - 4 * s, cx - 7 * s, cy, color, stroke)
        canvas.line(cx - 7 * s, cy, cx - 3 * s, cy + 4 * s, color, stroke)
        canvas.line(cx + 3 * s, cy - 4 * s, cx + 7 * s, cy, color, stroke)
        canvas.line(cx + 7 * s, cy, cx + 3 * s, cy + 4 * s, color, stroke)
    elif kind == "exit":
        canvas.line(cx - 5 * s, cy - 5 * s, cx + 5 * s, cy + 5 * s, color, 1.6 * s)
        canvas.line(cx + 5 * s, cy - 5 * s, cx - 5 * s, cy + 5 * s, color, 1.6 * s)
    elif kind == "pin":
        canvas.ellipse(cx - 4 * s, cy - 6 * s, cx + 4 * s, cy + 2 * s, color)
        canvas.line(cx, cy + 1 * s, cx, cy + 7 * s, color, lw)
        canvas.line(cx - 4 * s, cy + 7 * s, cx + 4 * s, cy + 7 * s, color, 1.2 * s)
    elif kind == "check":
        canvas.line(cx - 6 * s, cy, cx - 1 * s, cy + 5 * s, color, 1.8 * s)
        canvas.line(cx - 1 * s, cy + 5 * s, cx + 7 * s, cy - 5 * s, color, 1.8 * s)
    elif kind == "reset":
        import math as _m
        radius = 5 * s
        steps = 16
        points = []
        for i in range(steps + 1):
            ang = _m.radians(-110 + i * 300 / steps)
            points.append((cx + radius * _m.cos(ang), cy + radius * _m.sin(ang)))
        for i in range(steps):
            canvas.line(points[i][0], points[i][1], points[i + 1][0],
                        points[i + 1][1], color, lw)
        tip = points[-1]
        canvas.line(tip[0] - 3 * s, tip[1] - 0.5 * s, tip[0], tip[1], color, lw)
        canvas.line(tip[0] - 0.8 * s, tip[1] - 2.8 * s, tip[0], tip[1], color, lw)
    elif kind == "profile":
        for index, offset in enumerate((-4, 0, 4)):
            canvas.line(cx - 7 * s, cy + offset * s, cx + 7 * s, cy + offset * s, color, 1 * s)
            canvas.fill_rect(cx + (index - 1) * 4 * s - 1 * s,
                             cy + offset * s - 2 * s,
                             cx + (index - 1) * 4 * s + 1 * s,
                             cy + offset * s + 2 * s, color)
    elif kind == "desklrc":
        canvas.rounded_rect(cx - 8 * s, cy - 5 * s, cx + 8 * s, cy + 4 * s, 1.2 * s, shade(color, -0.55))
        canvas.line(cx - 5 * s, cy - 1 * s, cx + 5 * s, cy - 1 * s, color, 1.1 * s)
        canvas.line(cx - 3 * s, cy + 2 * s, cx + 3 * s, cy + 2 * s, color, 1.1 * s)


def button_sheet(directory: str, name: str, palette: dict, icon: str,
                 frame_w: int, frame_h: int, icon_scale=1.0) -> None:
    if icon.startswith("digit:"):
        digit_sheet(directory, name, palette, frame_h, icon_scale)
        return
    # 按钮位图是带 alpha 通道的透明图片：背景完全透明，图标边缘用
    # alpha 抗锯齿。这样按钮后面的皮肤背景能原样透出，且没有洋红描边。
    canvas = Canvas(frame_w * 4, frame_h, background=(0, 0, 0, 0))
    for frame in range(4):
        left = frame * frame_w + 1
        right = (frame + 1) * frame_w - 1
        top, bottom = 1, frame_h - 1
        if frame == 0:
            foreground = palette["text"]
        elif frame == 1:
            foreground = shade(palette["text"], 0.25)
        elif frame == 2:
            foreground = palette["accent"]
        else:
            foreground = shade(palette["muted"], 0.1)
        offset_y = 0.5 if frame == 2 else -0.5
        draw_icon(canvas, (left + right) / 2, (top + bottom) / 2 + offset_y,
                  icon, foreground, icon_scale)
    canvas.save(os.path.join(directory, name + ".bmp"), alpha=True)


def equalizer_button_sheet(directory: str, name: str, palette: dict, icon: str,
                           frame_w: int, frame_h: int) -> None:
    """均衡器启用/重置按钮：带高对比底衬的清晰图标。

    这两个按钮在面板上只有 13x13 / 16x16 像素，普通 button_sheet 的细线图标
    在深色背景上几乎看不清。这里给每个 frame 画一个亮色圆角底衬 + 深色粗图标，
    缩到小尺寸后仍能清楚辨认勾选和重置符号。
    """
    canvas = Canvas(frame_w * 4, frame_h, background=(0, 0, 0, 0))
    for frame in range(4):
        left = frame * frame_w
        right = (frame + 1) * frame_w
        # 底衬：normal 用按钮渐变，hot 更亮，pressed 用按下色，disabled 用禁用色。
        if frame == 0:
            top_c, bot_c, outline = palette["button_top"], palette["button_bottom"], palette["frame_light"]
            icon_color = palette["screen"]
        elif frame == 1:
            top_c, bot_c, outline = palette["hot_top"], palette["hot_bottom"], shade(palette["frame_light"], 0.2)
            icon_color = palette["screen"]
        elif frame == 2:
            top_c, bot_c, outline = palette["pressed_top"], palette["pressed_bottom"], palette["frame"]
            icon_color = palette["accent"]
        else:
            top_c, bot_c, outline = palette["disabled_top"], palette["disabled_bottom"], palette["frame"]
            icon_color = shade(palette["muted"], 0.15)
        pad = 1
        canvas.rounded_rect(left + pad, pad, right - pad - 1, frame_h - pad - 1, 3,
                            fill=top_c, outline=outline, outline_width=1,
                            gradient=(top_c, bot_c))
        cx = (left + right) / 2
        cy = frame_h / 2
        draw_icon(canvas, cx, cy, icon, icon_color, 0.95)
    canvas.save(os.path.join(directory, name + ".bmp"), alpha=True)


def checkbox_sheet(directory: str, name: str, palette: dict,
                   frame_w: int, frame_h: int) -> None:
    """均衡器“启用”复选框：未选中=空框，选中=亮底对勾，状态一眼可辨。

    frame 0=未选中 / 1=悬停 / 2=选中(C++ 强制) / 3=禁用。
    未选中时框内是深色凹陷且完全没有勾；选中时整框用主题色高亮并画粗对勾。
    """
    canvas = Canvas(frame_w * 4, frame_h, background=(0, 0, 0, 0))
    for frame in range(4):
        left = frame * frame_w
        pad = 1
        box_l, box_r = left + pad, left + frame_w - pad - 1
        box_t, box_b = pad, frame_h - pad - 1
        if frame == 2:  # 选中：主题色高亮填充 + 深色粗对勾
            fill_top, fill_bot = palette["accent"], palette["accent_dim"]
            outline = shade(palette["accent"], 0.35)
            canvas.rounded_rect(box_l, box_t, box_r, box_b, 3,
                                fill=fill_top, outline=outline, outline_width=1,
                                gradient=(fill_top, fill_bot))
            draw_icon(canvas, (box_l + box_r) / 2, (box_t + box_b) / 2,
                      "check", palette["screen"], 1.0)
        elif frame == 1:  # 悬停未选中：空框，边框亮一点
            canvas.rounded_rect(box_l, box_t, box_r, box_b, 3,
                                fill=palette["screen"],
                                outline=shade(palette["frame_light"], 0.15),
                                outline_width=2,
                                gradient=(palette["screen"], shade(palette["screen"], 0.12)))
        elif frame == 3:  # 禁用：灰色空框
            canvas.rounded_rect(box_l, box_t, box_r, box_b, 3,
                                fill=shade(palette["muted"], -0.45),
                                outline=palette["frame"], outline_width=1)
        else:  # 未选中：深色凹陷空框，无勾
            canvas.rounded_rect(box_l, box_t, box_r, box_b, 3,
                                fill=palette["screen"],
                                outline=palette["frame_light"], outline_width=2,
                                gradient=(palette["screen"], shade(palette["screen"], 0.12)))
    canvas.save(os.path.join(directory, name + ".bmp"), alpha=True)


def digit_sheet(directory: str, name: str, palette: dict, height: int, scale: float) -> None:
    """Draw ten 12px-wide digits in one strip (SkinManager calls DrawFrame with 12)."""
    canvas = Canvas(120, height)
    canvas.vgrad(0, 0, 120, height, palette["screen"], shade(palette["screen"], 0.06))
    for digit in range(10):
        draw_digit(canvas, digit * 12 + 6, height / 2,
                   str(digit), palette["accent"], scale)
    canvas.save(os.path.join(directory, name + ".bmp"))


# 界面款式：窗口尺寸 + 标题栏高度 + 显示区（屏幕框）矩形，需与 C++ MainWindow 布局表一致。
LAYOUTS = {
    "classic": {"width": 270, "height": 168, "mini": (200, 25), "title": 24, "screen": (5, 26, 265, 109)},
    "wide": {"width": 340, "height": 180, "mini": (240, 28), "title": 26, "screen": (8, 30, 332, 124)},
    "vertical": {"width": 210, "height": 300, "mini": (200, 25), "title": 24, "screen": (7, 27, 203, 152)},
    "compact": {"width": 320, "height": 96, "mini": (200, 25), "title": 18, "screen": (6, 20, 314, 58)},
}


def paint_modern_main(canvas: Canvas, palette: dict) -> None:
    """现代简约精致主面板：干净渐变、圆角屏幕、无多余横线、无纹理。
    标题栏与主体同色系，仅用一条极细分隔线勾勒层次。"""
    W, H = canvas.width, canvas.height
    title = 24
    sl, st, sr, sb = 5, 27, 265, 110
    top, bottom = palette["bg_top"], palette["bg_bottom"]
    frame_light = palette["frame_light"]
    screen = palette["screen"]
    accent_dim = palette["accent_dim"]

    # 主体：柔和竖向渐变，无纹理。
    canvas.vgrad(0, 0, W, H, top, bottom)
    # 标题栏：同色系略提亮的一条，底部一条极细分隔线。
    canvas.vgrad(0, 0, W, title, shade(top, 0.06), shade(top, -0.04))
    canvas.line(0, title - 1, W, title - 1, shade(frame_light, -0.35), 1)
    # 屏幕：大圆角、深色柔和渐变；去掉顶部描边与内高光，避免中间出现多余横线。
    canvas.rounded_rect(sl, st, sr, sb, 6, shade(screen, 0.04),
                        outline=None,
                        gradient=(shade(screen, 0.08), screen))
    # 屏幕底部一条 accent 微光，作为整体唯一的色彩点缀。
    canvas.line(sl + 8, sb - 3, sr - 8, sb - 3, shade(accent_dim, -0.1), 1)
    # 进度条凹槽底色（极淡），滑块由代码绘制。
    canvas.rounded_rect(5, 114, 265, 125, 3, shade(bottom, 0.10),
                        outline=shade(frame_light, -0.5), outline_width=1)


def paint_modern_panel(canvas: Canvas, palette: dict, name: str, height: int) -> None:
    """现代简约面板背景（播放列表 / 歌词 / 均衡器）。"""
    top, bottom = palette["bg_top"], palette["bg_bottom"]
    frame_light = palette["frame_light"]
    accent_dim = palette["accent_dim"]
    canvas.vgrad(0, 0, 270, height, top, bottom)
    canvas.vgrad(0, 0, 270, 24, shade(top, 0.06), shade(top, -0.04))
    canvas.line(0, 23, 270, 23, shade(frame_light, -0.35), 1)
    if name == "playlist_skin":
        canvas.line(0, 51, 270, 51, shade(accent_dim, -0.15), 1)


def paint_main(canvas: Canvas, palette: dict, style: str, layout: str) -> None:
    """按款式尺寸绘制主面板背景。不同款式窗口尺寸与显示区位置各不相同，
    真正改变界面造型；style 决定该造型下的材质纹理。"""
    W = canvas.width
    H = canvas.height
    title = LAYOUTS[layout]["title"]
    sl, st, sr, sb = LAYOUTS[layout]["screen"]
    top, bottom = palette["bg_top"], palette["bg_bottom"]
    frame, frame_dark, frame_light = palette["frame"], palette["frame_dark"], palette["frame_light"]
    screen, accent, accent_dim = palette["screen"], palette["accent"], palette["accent_dim"]

    if style == "modern":
        paint_modern_main(canvas, palette)
    elif style == "flat":  # 扁平：纯色块、直角、细线，无渐变
        canvas.fill_rect(0, 0, W, H, bottom)
        canvas.fill_rect(0, 0, W, title, frame)
        canvas.line(0, title, W, title, frame_dark, 1)
        canvas.fill_rect(sl, st, sr, sb, screen)
        canvas.line(sl, st, sr, st, accent, 2)
        canvas.fill_rect(sl, sb - 2, sr, sb, accent_dim)
    elif style == "neon":  # 霓虹：近黑底 + 高亮描边 + 屏幕扫描线
        canvas.fill_rect(0, 0, W, H, shade(bottom, -0.5))
        canvas.fill_rect(0, 0, W, title, shade(bottom, -0.3))
        canvas.line(0, title - 1, W, title - 1, accent, 2)
        canvas.fill_rect(sl, st, sr, sb, screen)
        for x0, y0, x1, y1 in ((sl, st, sr, st), (sl, sb, sr, sb),
                               (sl, st, sl, sb), (sr, st, sr, sb)):
            canvas.line(x0, y0, x1, y1, accent, 2)
        for y in range(st + 3, sb - 2, 4):
            canvas.line(sl + 3, y, sr - 3, y, shade(screen, 0.06), 1)
    elif style == "glass":  # 玻璃：柔和多层渐变 + 高光带 + 大圆角
        canvas.vgrad(0, 0, W, H, top, bottom)
        canvas.vgrad(0, 0, W, title, shade(frame, 0.25), frame_dark)
        canvas.line(0, 0, W, 0, shade(frame_light, 0.4), 1)
        canvas.line(0, title - 1, W, title - 1, shade(frame_light, 0.2), 1)
        canvas.rounded_rect(sl, st, sr, sb, 7, shade(screen, 0.08),
                            outline=shade(frame_light, 0.25), outline_width=2)
        canvas.line(sl + 2, st + 2, min(sl + 115, sr), st + 2, shade(frame_light, 0.5), 2)
        canvas.vgrad(0, sb + 1, W, H, shade(top, -0.1), bottom)
    elif style == "metal":  # 金属拉丝：细横纹 + 斜面高光 + 凹陷屏幕
        canvas.vgrad(0, 0, W, H, top, bottom)
        for y in range(0, H, 2):
            canvas.line(0, y, W, y, shade(top, 0.05 if (y // 2) % 2 == 0 else -0.03), 1)
        canvas.vgrad(0, 0, W, 3, shade(frame_light, 0.35), frame)
        canvas.vgrad(0, 3, W, title, frame, frame_dark)
        canvas.line(0, title - 1, W, title - 1, shade(frame_light, 0.2), 1)
        canvas.fill_rect(sl, st, sr, sb, screen)
        canvas.line(sl, st, sr, st, frame_dark, 2)
        canvas.line(sl, st, sl, sb, frame_dark, 2)
        canvas.line(sl, sb - 1, sr, sb - 1, shade(frame_light, 0.3), 1)
        canvas.line(sr - 1, st, sr - 1, sb - 1, shade(frame_light, 0.3), 1)
    elif style == "retro":  # 复古：粗双线边框 + 分仓面板 + 扫描纹
        canvas.fill_rect(0, 0, W, H, bottom)
        canvas.fill_rect(0, 0, W, title, frame_dark)
        canvas.line(0, 0, W, 0, frame_light, 2)
        canvas.line(0, 2, W, 2, frame, 1)
        canvas.line(0, title - 2, W, title - 2, frame_light, 1)
        canvas.fill_rect(3, title, W - 3, sb + 2, frame)
        canvas.fill_rect(7, st + 2, W - 7, sb - 2, screen)
        for y in range(st + 4, sb - 3, 5):
            canvas.line(7, y, W - 7, y, shade(screen, 0.05), 1)
        canvas.fill_rect(0, sb + 3, W, H, top)
        canvas.line(0, sb + 3, W, sb + 3, frame_light, 1)
    elif style == "carbon":  # 碳纤维：斜向编织纹 + 硬朗直角 + 强调角标
        canvas.fill_rect(0, 0, W, H, bottom)
        for i in range(-H, W, 8):
            canvas.line(i, 0, i + H, H, shade(bottom, 0.08), 3)
            canvas.line(i + 4, 0, i + 4 - H, H, shade(bottom, 0.03), 3)
        canvas.fill_rect(0, 0, W, title, frame_dark)
        canvas.line(0, title - 1, W, title - 1, accent, 2)
        canvas.fill_rect(sl, st, sr, sb, screen)
        for x0, y0, x1, y1 in ((sl, st, sl + 10, st), (sl, st, sl, st + 10),
                               (sr - 10, st, sr, st), (sr, st, sr, st + 10)):
            canvas.line(x0, y0, x1, y1, accent, 2)
    else:  # classic 立体渐变（原始默认）
        canvas.vgrad(0, 0, W, H, top, bottom)
        canvas.vgrad(0, 0, W, title, frame, frame_dark)
        canvas.line(0, title - 1, W, title - 1, frame_light, 1)
        canvas.rounded_rect(sl, st, sr, sb, 4, screen,
                            outline=frame_light, outline_width=1)
        canvas.fill_rect(sl + 3, st + 26, min(sl + 163, sr - 1), sb - 1, screen)
        canvas.line(sl + 3, sb - 1, min(sl + 163, sr - 1), sb - 1, accent_dim, 1)
        canvas.vgrad(0, sb + 1, W, H, frame_dark, bottom)


def paint_panel(canvas: Canvas, palette: dict, style: str, name: str, height: int) -> None:
    """绘制面板（播放列表 / 歌词 / 均衡器）背景，与主风格一致但更简洁。"""
    top, bottom = palette["bg_top"], palette["bg_bottom"]
    frame, frame_dark, frame_light = palette["frame"], palette["frame_dark"], palette["frame_light"]
    accent, accent_dim = palette["accent"], palette["accent_dim"]
    header = 24
    if style == "modern":
        paint_modern_panel(canvas, palette, name, height)
    elif style == "flat":
        canvas.fill_rect(0, 0, 270, height, bottom)
        canvas.fill_rect(0, 0, 270, header, frame)
        canvas.line(0, header, 270, header, accent, 2)
    elif style == "neon":
        canvas.fill_rect(0, 0, 270, height, shade(bottom, -0.5))
        canvas.fill_rect(0, 0, 270, header, shade(bottom, -0.3))
        canvas.line(0, header - 1, 270, header - 1, accent, 2)
        if name == "playlist_skin":
            canvas.line(0, 50, 270, 50, accent_dim, 1)
    elif style == "glass":
        canvas.vgrad(0, 0, 270, height, top, bottom)
        canvas.vgrad(0, 0, 270, header, shade(frame, 0.25), frame_dark)
        canvas.line(0, 0, 270, 0, shade(frame_light, 0.4), 1)
        canvas.line(0, header - 1, 270, header - 1, shade(frame_light, 0.2), 1)
    elif style == "metal":
        canvas.vgrad(0, 0, 270, height, top, bottom)
        for y in range(0, height, 2):
            canvas.line(0, y, 270, y, shade(top, 0.05 if (y // 2) % 2 == 0 else -0.03), 1)
        canvas.vgrad(0, 0, 270, header, frame, frame_dark)
        canvas.line(0, header - 1, 270, header - 1, shade(frame_light, 0.2), 1)
    elif style == "retro":
        canvas.fill_rect(0, 0, 270, height, bottom)
        canvas.fill_rect(0, 0, 270, header, frame_dark)
        canvas.line(0, 0, 270, 0, frame_light, 2)
        canvas.line(0, header - 2, 270, header - 2, frame_light, 1)
        if name == "playlist_skin":
            canvas.line(0, 50, 270, 50, frame, 1)
    elif style == "carbon":
        canvas.fill_rect(0, 0, 270, height, bottom)
        for i in range(-height, 270, 8):
            canvas.line(i, 0, i + height, height, shade(bottom, 0.08), 3)
        canvas.fill_rect(0, 0, 270, header, frame_dark)
        canvas.line(0, header - 1, 270, header - 1, accent, 2)
    else:  # classic
        canvas.vgrad(0, 0, 270, height, top, bottom)
        canvas.vgrad(0, 0, 270, header, frame, frame_dark)
        canvas.line(0, header - 1, 270, header - 1, frame_light, 1)
        canvas.line(2, height - 2, 268, height - 2, frame_dark, 1)
        if name == "playlist_skin":
            canvas.vgrad(0, header, 270, 51, frame_dark, bottom)
            canvas.line(0, 50, 270, 50, accent_dim, 1)


def make_backgrounds(directory: str, palette: dict) -> None:
    style = palette.get("style", "classic")
    layout = palette.get("layout", "classic")
    spec = LAYOUTS.get(layout, LAYOUTS["classic"])
    main = Canvas(spec["width"], spec["height"])
    paint_main(main, palette, style, layout)
    main.save(os.path.join(directory, "player_skin.bmp"))

    # 迷你皮肤只用主体背景渐变色（单一色系），尺寸随款式变化。
    mw, mh = spec["mini"]
    mini = Canvas(mw, mh)
    mini.vgrad(0, 0, mw, mh, palette["bg_top"], palette["bg_bottom"])
    mini.save(os.path.join(directory, "mini_skin.bmp"))

    for name, height in (("playlist_skin", 80), ("lyric_skin", 80),
                         ("equalizer_skin", 168)):
        panel = Canvas(270, height)
        paint_panel(panel, palette, style, name, height)
        panel.save(os.path.join(directory, name + ".bmp"))



def generate_skin(directory: str, palette: dict) -> None:
    os.makedirs(directory, exist_ok=True)
    make_backgrounds(directory, palette)

    # 底部控制按钮对齐经典界面的视觉大小：经典停止方块约 10px、播放三角约 16px、
    # 静音喇叭+叉号整体约 17px。皮肤图标按 22x22 / 30x30 帧反推缩放，所有皮肤统一。
    transport_icons = {
        "stop": ("stop", 1.10), "prev": ("prev", 1.10), "next": ("next", 1.10),
        "mute": ("mute", 1.30), "muted": ("muted", 1.30),
    }
    for name, (icon, scale) in transport_icons.items():
        button_sheet(directory, name, palette, icon, 22, 22, scale)
    # 其余标题栏/面板小图标维持原尺寸，避免挤出按钮边界。
    small_icons = {
        "open": "open", "browser": "browser", "lyric": "lyric",
        "equalizer": "equalizer", "playlist": "playlist",
        "minimize": "minimize", "minimode": "minimode", "exit": "exit",
    }
    for name, icon in small_icons.items():
        button_sheet(directory, name, palette, icon, 22, 22, 0.85)
    button_sheet(directory, "play", palette, "play", 30, 30, 1.35)
    button_sheet(directory, "pause", palette, "pause", 30, 30, 1.35)
    button_sheet(directory, "number", palette, "digit:0", 12, 13, 0.7)

    mini_icons = {
        "mini_play": "play", "mini_pause": "pause", "mini_stop": "stop",
        "mini_prev": "prev", "mini_next": "next", "mini_mute": "mute", "mini_muted": "muted",
        "mini_minimize": "minimize", "mini_normal": "minimode",
        "mini_exit": "exit", "mini_lyric": "lyric",
    }
    mini_transport = {"mini_play": "play", "mini_pause": "pause", "mini_stop": "stop",
        "mini_prev": "prev", "mini_next": "next", "mini_mute": "mute", "mini_muted": "muted"}
    for name, icon in mini_icons.items():
        scale = 0.80 if name in mini_transport else 0.65
        button_sheet(directory, name, palette, icon, 16, 16, scale)

    button_sheet(directory, "ontop", palette, "pin", 17, 19, 0.7)
    # 均衡器“启用”用真正的复选框：未选中=空框、选中=亮底对勾，状态一眼可辨。
    checkbox_sheet(directory, "eq_enabled", palette, 22, 22)
    # 重置按钮仍用带高对比底衬的环形箭头，正方形 22x22 避免图标压扁变形。
    equalizer_button_sheet(directory, "eq_reset", palette, "reset", 22, 22)

    # skin.ini 写出该皮肤的全部配置：既保留 C++ 运行时读取的兼容键名，
    # 也补全按钮各状态色等所有配色项，使 skin.ini 成为完整的配置清单。
    ini_lines = [
        "[Skin]",
        "Name={}".format(palette["display_name"]),
        "Author={}".format(palette["author"]),
        "Version=1",
        "Style={}".format(palette.get("style", "classic")),
        "Layout={}".format(palette.get("layout", "classic")),
    ]
    # (ini 键名, palette 配色键) —— 前段是 C++ 已读取的兼容键，后段补全其余全部配色。
    color_keys = [
        ("BgTop", "bg_top"),
        ("BgBottom", "bg_bottom"),
        ("Frame", "frame"),
        ("FrameDark", "frame_dark"),
        ("FrameLight", "frame_light"),
        ("Border", "frame"),
        ("Background", "bg_bottom"),
        ("TitleTop", "frame"),
        ("TitleBottom", "frame_dark"),
        ("BodyTop", "bg_top"),
        ("BodyBottom", "bg_bottom"),
        ("Screen", "screen"),
        ("Text", "text"),
        ("Muted", "muted"),
        ("Accent", "accent"),
        ("AccentDim", "accent_dim"),
        ("ButtonTop", "button_top"),
        ("ButtonBottom", "button_bottom"),
        ("HotTop", "hot_top"),
        ("HotBottom", "hot_bottom"),
        ("PressedTop", "pressed_top"),
        ("PressedBottom", "pressed_bottom"),
        ("DisabledTop", "disabled_top"),
        ("DisabledBottom", "disabled_bottom"),
    ]
    for ini_key, palette_key in color_keys:
        ini_lines.append("{}={}".format(ini_key, hex_color(palette[palette_key])))
    ini = "\n".join(ini_lines) + "\n"
    with open(os.path.join(directory, "skin.ini"), "wb") as handle:
        handle.write(ini.replace("\n", "\r\n").encode("utf-8-sig"))


# 每套皮肤的默认视觉风格（skin.ini 里的 Style 键优先覆盖此表）。
# 全部皮肤统一采用现代简约风格：只以配色区分，窗口造型与材质一致。
UNIFIED_STYLE = "modern"
UNIFIED_LAYOUT = "classic"

STYLE_BY_FOLDER = {name: UNIFIED_STYLE for name in (
    "暖夜金橙", "浅蓝黑绿", "墨影青蓝", "玫瑰金",
    "森林翠绿", "极地冰蓝", "曜石红焰",
)}

# 每套皮肤的默认界面款式（窗口造型 + 控件排布），skin.ini 的 Layout 键优先。
LAYOUT_BY_FOLDER = {name: UNIFIED_LAYOUT for name in STYLE_BY_FOLDER}


def _read_ini_name(path: str, fallback: str) -> str:
    """读取 skin.ini 的 Name，作为内嵌皮肤包的显示名。"""
    try:
        with open(path, "r", encoding="utf-8-sig") as handle:
            in_skin = False
            for line in handle:
                line = line.strip()
                if not line or line.startswith((";", "#")):
                    continue
                if line.startswith("[") and line.endswith("]"):
                    # 每遇到一个节头都重新判定：离开 [Skin] 后必须复位，
                    # 否则后续节里的 Name 会被误当成皮肤名。
                    in_skin = line[1:-1].strip().lower() == "skin"
                    continue
                if not in_skin or "=" not in line:
                    continue
                key, value = line.split("=", 1)
                if key.strip().lower() == "name":
                    return value.strip().strip('"').strip("'") or fallback
    except OSError:
        pass
    return fallback


def pack_embedded_skins(root: str, skins_root: str, folders: list[str]) -> None:
    """把全部皮肤打包为 native/skins.pack，供绿色版作为 RCDATA 内嵌。"""
    def u32(value: int) -> bytes:
        return struct.pack("<I", value)

    def wstr(value: str) -> bytes:
        encoded = value.encode("utf-16-le")
        return u32(len(value)) + encoded

    out = bytearray(b"LKS1")
    out += u32(len(folders))
    for folder in folders:
        directory = os.path.join(skins_root, folder)
        display = _read_ini_name(os.path.join(directory, "skin.ini"), folder)
        files = sorted(name for name in os.listdir(directory)
                       if os.path.isfile(os.path.join(directory, name)))
        out += wstr(folder)
        out += wstr(display)
        out += u32(len(files))
        for name in files:
            with open(os.path.join(directory, name), "rb") as handle:
                data = handle.read()
            out += wstr(name)
            out += u32(len(data))
            out += data
    target = os.path.join(root, "native", "skins.pack")
    with open(target, "wb") as handle:
        handle.write(out)
    print("packed {} skins -> {}".format(len(folders), target))


def main() -> None:
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    skins_root = os.path.join(root, "skins")
    # 以皮肤目录为准：每个皮肤的全部配置写在自己目录的 skin.ini 里（唯一配置源）。
    # 脚本内 PALETTES 只作为新皮肤的默认模板（目录尚无 skin.ini 时用它初始化并写出）。
    folders = [name for name in os.listdir(skins_root)
               if os.path.isdir(os.path.join(skins_root, name))]
    if not folders:
        folders = list(PALETTES)
    for folder in folders:
        directory = os.path.join(skins_root, folder)
        ini_path = os.path.join(directory, "skin.ini")
        fallback = dict(PALETTES.get(folder, PALETTES["浅蓝黑绿"]))
        palette = load_palette(directory, fallback)
        # 统一款式：忽略 skin.ini 中可能残留的旧 Style/Layout 值，强制写回 modern+classic。
        palette["style"] = STYLE_BY_FOLDER.get(folder, UNIFIED_STYLE)
        palette["layout"] = LAYOUT_BY_FOLDER.get(folder, UNIFIED_LAYOUT)
        generate_skin(directory, palette)
        source = "skin.ini" if os.path.isfile(ini_path) else "PALETTES(default)"
        print("generated skins/{} (from {})".format(folder, source))
    pack_embedded_skins(root, skins_root, folders)


if __name__ == "__main__":
    main()
