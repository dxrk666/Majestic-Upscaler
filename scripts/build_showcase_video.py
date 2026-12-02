#!/usr/bin/env python3
"""
Majestic Upscaler — Official YouTube Showcase Video Generator (1920x1080, 60 fps, H.264 + AAC 192 kbps).

Uses genuine HUD-free raw GTA V Legacy D3D11 HDR/Depth/MotionVectors captures (MJFR .bin)
when available (with clean fallback to docs/assets/ PNG plates), composites Majestic Studio
motion graphics + kinetic subtitles + animated Before/After swipe & 2.8x Nearest-Neighbor loupes,
synthesizes a warm dark-tech ambient soundtrack (or loads out/demo/custom_bgm.mp3/.wav),
and masters audio to -17 LUFS / -2.0 dBTP via FFmpeg two-pass loudnorm.
"""

from __future__ import annotations

import argparse
import glob
import json
import math
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import wave
from pathlib import Path
from typing import Dict, List, Optional, Tuple

import numpy as np
from PIL import Image, ImageDraw, ImageFilter, ImageFont

# ---------------------------------------------------------------------------
# Video & Brand Constants
# ---------------------------------------------------------------------------
WIDTH = 1920
HEIGHT = 1080
FPS = 60
DURATION = 44.0
TOTAL_FRAMES = int(round(DURATION * FPS))
XFADE = 0.50

# Majestic Studio Palette
COL_BG = (14, 16, 21)           # #0E1015
COL_CARD = (20, 24, 34)         # #141822
COL_CARD_DARK = (16, 19, 27)
COL_BORDER = (38, 45, 63)       # #262D3F
COL_ACCENT = (255, 30, 86)      # #FF1E56
COL_ACCENT_SOFT = (255, 133, 166)  # #FF85A6
COL_EMERALD = (26, 206, 134)    # #1ACE86
COL_CYAN = (56, 189, 248)       # #38BDF8
COL_AMBER = (245, 158, 11)      # #F59E0B
COL_TEXT = (244, 246, 250)      # #F4F6FA
COL_TEXT_DIM = (154, 161, 178)  # #9AA1B2
COL_TEXT_MUTED = (108, 117, 138)


# ---------------------------------------------------------------------------
# Utility Helpers
# ---------------------------------------------------------------------------
def clamp01(x: float) -> float:
    return 0.0 if x < 0.0 else (1.0 if x > 1.0 else x)


def ease_out_cubic(x: float) -> float:
    t = clamp01(x)
    return 1.0 - (1.0 - t) ** 3


def ease_in_out_cubic(x: float) -> float:
    t = clamp01(x)
    return 4.0 * t * t * t if t < 0.5 else 1.0 - ((-2.0 * t + 2.0) ** 3) * 0.5


def read_project_version(repo_root: Path) -> str:
    cm = repo_root / "CMakeLists.txt"
    if cm.exists():
        txt = cm.read_text(encoding="utf-8", errors="ignore")
        m = re.search(r"project\s*\(\s*Majestic_Upscaler\s+VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)", txt)
        if m:
            return f"v{m.group(1)}"
    return "v2.1.0"


def find_ffmpeg(explicit: Optional[str] = None) -> str:
    if explicit and Path(explicit).exists():
        return explicit
    which = shutil.which("ffmpeg")
    if which:
        return which
    candidates = [
        os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\WinGet\Packages\**\ffmpeg.exe"),
        r"C:\ffmpeg\**\ffmpeg.exe",
        r"C:\Program Files\**\ffmpeg.exe",
        r"C:\ProgramData\**\ffmpeg.exe",
    ]
    for pattern in candidates:
        hits = glob.glob(pattern, recursive=True)
        if hits:
            return hits[0]
    raise FileNotFoundError(
        "ffmpeg.exe not found on PATH or standard install locations. "
        "Install FFmpeg (e.g. `winget install Gyan.FFmpeg`) or pass --ffmpeg."
    )


def find_font(filename: str) -> str:
    win_fonts = Path(os.environ.get("WINDIR", r"C:\Windows")) / "Fonts" / filename
    if win_fonts.exists():
        return str(win_fonts)
    return filename


class Fonts:
    def __init__(self) -> None:
        self._cache: Dict[Tuple[str, int], ImageFont.FreeTypeFont] = {}
        self.paths = {
            "regular": find_font("segoeui.ttf"),
            "semibold": find_font("seguisb.ttf"),
            "bold": find_font("segoeuib.ttf"),
            "black": find_font("seguibl.ttf"),
        }

    def get(self, style: str, size: int) -> ImageFont.FreeTypeFont:
        key = (style, size)
        if key not in self._cache:
            p = self.paths.get(style, self.paths["regular"])
            self._cache[key] = ImageFont.truetype(p, size)
        return self._cache[key]


# ---------------------------------------------------------------------------
# MJFR Raw Capture Loader & Scientific Buffer Visualizers
# ---------------------------------------------------------------------------
def load_meta(path: Path) -> Dict[str, str]:
    out: Dict[str, str] = {}
    if not path.exists():
        return out
    for line in path.read_text(encoding="utf-8", errors="ignore").splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            out[k.strip()] = v.strip()
    return out


def read_mjfr(path: Path) -> Tuple[int, int, int, int, bytes]:
    raw = path.read_bytes()
    magic, w, h, fmt, bpp = struct.unpack("<4s4I", raw[:20])
    if magic != b"MJFR":
        raise ValueError(f"Not an MJFR binary: {path}")
    return w, h, fmt, bpp, raw[32:]


def aces_tonemap_rgb(rgba16: np.ndarray, exp_mul: float) -> Image.Image:
    """ACES filmic tonemap + exact sRGB transfer curve (matches Majestic Upscaler showcase plates)."""
    rgb = np.nan_to_num(rgba16[..., :3].astype(np.float32), nan=0.0, posinf=65504.0, neginf=0.0)
    x = np.maximum(rgb * exp_mul, 0.0)
    mapped = np.clip((x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14), 0.0, 1.0)
    srgb = np.where(mapped <= 0.0031308, 12.92 * mapped, 1.055 * np.power(mapped, 1.0 / 2.4) - 0.055)
    u8 = np.clip(srgb * 255.0 + 0.5, 0, 255).astype(np.uint8)
    return Image.fromarray(u8, mode="RGB")


def visualize_depth(depth_f32: np.ndarray) -> Image.Image:
    """High-contrast Majestic Studio cyan/obsidian log-depth visualization for Reversed-Z depth."""
    d = np.nan_to_num(depth_f32, nan=0.0, posinf=1.0, neginf=0.0)
    d = np.clip(d, 0.0, 1.0)
    # Reversed-Z: near ~ 0.05, mid road ~ 0.009, sky = 0.0
    norm = np.log1p(d * 180.0) / math.log1p(180.0 * 0.055)
    norm = np.clip(norm, 0.0, 1.0)
    # Multi-stop studio gradient: deep obsidian -> slate blue -> vibrant cyan -> crisp white near
    r = np.clip(12.0 + 30.0 * (norm ** 1.4) + 195.0 * np.clip((norm - 0.62) / 0.38, 0.0, 1.0) ** 1.6, 0, 255)
    g = np.clip(16.0 + 185.0 * (norm ** 0.92) + 50.0 * np.clip((norm - 0.65) / 0.35, 0.0, 1.0), 0, 255)
    b = np.clip(28.0 + 220.0 * (norm ** 0.72), 0, 255)
    rgb = np.stack([r, g, b], axis=-1).astype(np.uint8)
    return Image.fromarray(rgb, mode="RGB")


def visualize_motion_vectors(mv_f16: np.ndarray) -> Image.Image:
    """Directional + magnitude studio visualization of 3D camera + rigid-body motion vectors."""
    vx = np.nan_to_num(mv_f16[..., 0].astype(np.float32), nan=0.0, posinf=0.0, neginf=0.0)
    vy = np.nan_to_num(mv_f16[..., 1].astype(np.float32), nan=0.0, posinf=0.0, neginf=0.0)
    mag = np.hypot(vx, vy)
    ang = np.arctan2(vy, vx)  # [-pi, pi]
    # Smooth perceptual gain so both mid-field and high-speed highway parallax read cleanly
    intensity = np.clip(np.log1p(mag * 0.16) / math.log1p(140.0 * 0.16), 0.0, 1.0)
    hue = (ang + math.pi) / (2.0 * math.pi)  # [0, 1]
    # Vectorized HSV -> RGB on dark studio obsidian base
    h6 = hue * 6.0
    hi = np.floor(h6).astype(np.int32) % 6
    f = h6 - np.floor(h6)
    v = 0.08 + 0.92 * intensity
    s = 0.88 * np.clip(intensity * 1.4, 0.0, 1.0)
    p = v * (1.0 - s)
    q = v * (1.0 - f * s)
    t = v * (1.0 - (1.0 - f) * s)
    r = np.select([hi == 0, hi == 1, hi == 2, hi == 3, hi == 4, hi == 5], [v, q, p, p, t, v])
    g = np.select([hi == 0, hi == 1, hi == 2, hi == 3, hi == 4, hi == 5], [t, v, v, q, p, p])
    b = np.select([hi == 0, hi == 1, hi == 2, hi == 3, hi == 4, hi == 5], [p, p, t, v, v, q])
    # Tint quiet regions (like steady moving vehicle with matching 3D OBB MV) with subtle obsidian-slate
    rgb = np.stack([
        np.clip(14.0 + r * 241.0, 0, 255),
        np.clip(16.0 + g * 239.0, 0, 255),
        np.clip(22.0 + b * 233.0, 0, 255),
    ], axis=-1).astype(np.uint8)
    return Image.fromarray(rgb, mode="RGB")


def crop_16x9(img: Image.Image, y_bias: float = 0.50) -> Image.Image:
    """Crop a 16:10 (1920x1200) or arbitrary capture to exact 1920x1080 without distortion."""
    w, h = img.size
    target_h = int(round(w * 9.0 / 16.0))
    if h > target_h:
        max_top = h - target_h
        top = int(round(max_top * clamp01(y_bias)))
        img = img.crop((0, top, w, top + target_h))
    elif h < target_h:
        target_w = int(round(h * 16.0 / 9.0))
        left = (w - target_w) // 2
        img = img.crop((left, 0, left + target_w, h))
    if img.size != (WIDTH, HEIGHT):
        img = img.resize((WIDTH, HEIGHT), Image.Resampling.LANCZOS)
    return img


def discover_captures_root(repo_root: Path, explicit: Optional[str]) -> Optional[Path]:
    candidates: List[Path] = []
    if explicit:
        candidates.append(Path(explicit))
    candidates.extend([
        repo_root / "captures",
        repo_root.parent / "captures",
        repo_root / "dumps",
        repo_root / "majestic_captures",
    ])
    for c in candidates:
        if c.is_dir() and any((p / "frame_0_input_color.bin").exists() for p in c.iterdir() if p.is_dir()):
            return c
    return None


def load_capture_set(captures_root: Path, cap_name: str, frame_idx: int = 3) -> Dict[str, object]:
    d = captures_root / cap_name
    pfx = f"frame_{frame_idx}_"
    meta = load_meta(d / f"{pfx}meta.txt")
    exp_r = float(meta.get("exposure_r", "4.8"))

    w_in, h_in, _, _, raw_in = read_mjfr(d / f"{pfx}input_color.bin")
    in_arr = np.frombuffer(raw_in, dtype=np.float16).reshape(h_in, w_in, 4)
    in_img = aces_tonemap_rgb(in_arr, exp_r)

    w_out, h_out, _, _, raw_out = read_mjfr(d / f"{pfx}output_color.bin")
    out_arr = np.frombuffer(raw_out, dtype=np.float16).reshape(h_out, w_out, 4)
    out_img = aces_tonemap_rgb(out_arr, exp_r)

    w_d, h_d, _, _, raw_d = read_mjfr(d / f"{pfx}depth.bin")
    dep_arr = np.frombuffer(raw_d, dtype=np.float32).reshape(h_d, w_d)
    dep_img = visualize_depth(dep_arr)

    w_m, h_m, _, _, raw_m = read_mjfr(d / f"{pfx}mv.bin")
    mv_arr = np.frombuffer(raw_m, dtype=np.float16).reshape(h_m, w_m, 2)
    mv_img = visualize_motion_vectors(mv_arr)

    return {
        "name": cap_name,
        "meta": meta,
        "render_size": (w_in, h_in),
        "out_size": (w_out, h_out),
        "input_raw": in_img,
        "output_dlss": out_img,
        "depth_vis": dep_img,
        "mv_vis": mv_img,
    }


# ---------------------------------------------------------------------------
# Studio Vector & Compositing Primitives
# ---------------------------------------------------------------------------
def make_studio_canvas(backdrop: Optional[Image.Image] = None, backdrop_alpha: float = 0.22,
                       glow_left: Tuple[int, int, int] = COL_ACCENT,
                       glow_right: Tuple[int, int, int] = COL_EMERALD) -> Image.Image:
    """Create a rich dark obsidian Majestic Studio canvas with radial glows and subtle grid."""
    yy, xx = np.mgrid[0:HEIGHT, 0:WIDTH].astype(np.float32)
    base = np.zeros((HEIGHT, WIDTH, 3), dtype=np.float32)
    base[..., 0] = COL_BG[0]
    base[..., 1] = COL_BG[1]
    base[..., 2] = COL_BG[2]

    if backdrop is not None and backdrop_alpha > 0.0:
        bg_np = np.asarray(backdrop.convert("RGB"), dtype=np.float32)
        base = base * (1.0 - backdrop_alpha) + bg_np * backdrop_alpha

    # Soft studio radial glows
    d1 = ((xx - WIDTH * 0.18) / (WIDTH * 0.55)) ** 2 + ((yy - HEIGHT * 0.22) / (HEIGHT * 0.65)) ** 2
    g1 = np.exp(-d1 * 2.2) * 0.16
    d2 = ((xx - WIDTH * 0.84) / (WIDTH * 0.55)) ** 2 + ((yy - HEIGHT * 0.78) / (HEIGHT * 0.65)) ** 2
    g2 = np.exp(-d2 * 2.2) * 0.13
    for ch in range(3):
        base[..., ch] += g1 * glow_left[ch] + g2 * glow_right[ch]

    # Subtle architectural grid (60px spacing)
    grid = ((xx.astype(np.int32) % 60 == 0) | (yy.astype(np.int32) % 60 == 0)).astype(np.float32) * 5.0
    base += grid[..., None]

    # Cinematic vignette
    vx = (xx - WIDTH * 0.5) / (WIDTH * 0.55)
    vy = (yy - HEIGHT * 0.5) / (HEIGHT * 0.55)
    vig = np.clip(1.0 - 0.38 * (vx * vx + vy * vy), 0.55, 1.0)
    base *= vig[..., None]

    return Image.fromarray(np.clip(base, 0, 255).astype(np.uint8), mode="RGB")


def draw_rounded_card(draw: ImageDraw.ImageDraw, box: Tuple[int, int, int, int],
                      radius: int = 16, fill=(20, 24, 34, 232),
                      outline=(42, 50, 68, 220), outline_w: int = 1,
                      width: Optional[int] = None) -> None:
    w = width if width is not None else outline_w
    draw.rounded_rectangle(box, radius=radius, fill=fill, outline=outline, width=w)


def draw_pill(draw: ImageDraw.ImageDraw, x: int, y: int, text: str, font: ImageFont.FreeTypeFont,
              accent: Tuple[int, int, int], fill_alpha: int = 44, text_col=None,
              pad_x: int = 16, pad_y: int = 7, dot: bool = True) -> int:
    """Draw a studio status/tech pill with optional glowing indicator dot. Returns total width."""
    bbox = draw.textbbox((0, 0), text, font=font)
    tw = bbox[2] - bbox[0]
    th = bbox[3] - bbox[1]
    dot_extra = 16 if dot else 0
    w = pad_x * 2 + dot_extra + tw
    h = pad_y * 2 + th + 4
    r = h // 2
    draw.rounded_rectangle((x, y, x + w, y + h), radius=r,
                           fill=(accent[0], accent[1], accent[2], fill_alpha),
                           outline=(accent[0], accent[1], accent[2], 170), width=1)
    tx = x + pad_x
    if dot:
        cy = y + h // 2
        draw.ellipse((x + pad_x, cy - 4, x + pad_x + 8, cy + 4), fill=(*accent, 255))
        tx += dot_extra
    tc = text_col if text_col is not None else (*COL_TEXT, 255)
    draw.text((tx, y + pad_y - bbox[1] + 2), text, font=font, fill=tc)
    return w


def paste_alpha_scaled(canvas: Image.Image, overlay: Image.Image, pos: Tuple[int, int], alpha: float) -> None:
    if alpha <= 0.004:
        return
    if alpha >= 0.996:
        canvas.paste(overlay, pos, overlay)
        return
    r, g, b, a = overlay.split()
    a = a.point(lambda v: int(v * alpha))
    tmp = Image.merge("RGBA", (r, g, b, a))
    canvas.paste(tmp, pos, tmp)


def make_subtitle_sprite(text: str, fonts: Fonts) -> Image.Image:
    """Render a crisp kinetic subtitle pill (Segoe UI Semibold, #0E1015 ~82%, #FF1E56 left bar)."""
    font = fonts.get("semibold", 30)
    lines = text.split("\n")
    dummy = ImageDraw.Draw(Image.new("RGBA", (10, 10)))
    widths, heights = [], []
    for ln in lines:
        bb = dummy.textbbox((0, 0), ln, font=font)
        widths.append(bb[2] - bb[0])
        heights.append(bb[3] - bb[1])
    line_gap = 8
    pad_x_l = 30
    pad_x_r = 28
    pad_y = 16
    box_w = max(widths) + pad_x_l + pad_x_r
    box_h = sum(heights) + line_gap * (len(lines) - 1) + pad_y * 2 + 6
    sprite = Image.new("RGBA", (box_w + 16, box_h + 16), (0, 0, 0, 0))
    d = ImageDraw.Draw(sprite)

    # Soft outer shadow
    d.rounded_rectangle((10, 11, 10 + box_w, 11 + box_h), radius=14, fill=(0, 0, 0, 110))
    # Main pill (#0E1015 @ 82% = alpha 210)
    d.rounded_rectangle((8, 8, 8 + box_w, 8 + box_h), radius=14,
                        fill=(14, 16, 21, 212), outline=(48, 56, 76, 195), width=1)
    # Thin crimson accent bar on left
    d.rounded_rectangle((16, 17, 21, 8 + box_h - 9), radius=3, fill=(*COL_ACCENT, 255))

    cy = 8 + pad_y
    for ln, w_ln, h_ln in zip(lines, widths, heights):
        bb = d.textbbox((0, 0), ln, font=font)
        tx = 8 + pad_x_l + (max(widths) - w_ln) // 2
        d.text((tx, cy - bb[1] + 2), ln, font=font, fill=(*COL_TEXT, 255))
        cy += h_ln + line_gap
    return sprite


def draw_vector_icon(draw: ImageDraw.ImageDraw, cx: int, cy: int, kind: str,
                     accent: Tuple[int, int, int]) -> None:
    """Draw crisp geometric Majestic Studio icons (no external icon assets required)."""
    # Backing badge
    draw.rounded_rectangle((cx - 26, cy - 26, cx + 26, cy + 26), radius=12,
                           fill=(accent[0], accent[1], accent[2], 34),
                           outline=(accent[0], accent[1], accent[2], 145), width=1)
    col = (*accent, 255)
    if kind == "gpu":
        # Stylized GPU / rendering pipeline icon
        draw.rounded_rectangle((cx - 14, cy - 9, cx + 14, cy + 9), radius=3, outline=col, width=2)
        draw.ellipse((cx - 9, cy - 5, cx - 1, cy + 3), outline=col, width=2)
        draw.ellipse((cx + 1, cy - 5, cx + 9, cy + 3), outline=col, width=2)
        draw.line((cx - 10, cy + 12, cx + 10, cy + 12), fill=col, width=2)
    elif kind == "shield":
        pts = [(cx, cy - 14), (cx + 12, cy - 9), (cx + 11, cy + 3), (cx, cy + 14), (cx - 11, cy + 3), (cx - 12, cy - 9)]
        draw.polygon(pts, outline=col, width=2)
        draw.line([(cx - 5, cy), (cx - 1, cy + 4), (cx + 6, cy - 4)], fill=col, width=2)
    elif kind == "code":
        draw.line([(cx - 6, cy - 8), (cx - 13, cy), (cx - 6, cy + 8)], fill=col, width=2)
        draw.line([(cx + 6, cy - 8), (cx + 13, cy), (cx + 6, cy + 8)], fill=col, width=2)
        draw.line([(cx + 2, cy - 9), (cx - 2, cy + 9)], fill=col, width=2)
    elif kind == "doctor":
        draw.rounded_rectangle((cx - 12, cy - 12, cx + 12, cy + 12), radius=5, outline=col, width=2)
        draw.line((cx, cy - 6, cx, cy + 6), fill=col, width=3)
        draw.line((cx - 6, cy, cx + 6, cy), fill=col, width=3)


# ---------------------------------------------------------------------------
# Precomputed Scene Renderers
# ---------------------------------------------------------------------------
class ShowcaseRenderer:
    def __init__(self, version: str, captures_root: Optional[Path], repo_root: Path) -> None:
        self.version = version
        self.fonts = Fonts()
        self.used_captures: List[str] = []

        # Load genuine HUD-free raw MJFR captures if present; otherwise fall back to docs/assets
        if captures_root is not None:
            self.cap_dlaa = load_capture_set(captures_root, "cap_20261128_224230", frame_idx=3)
            self.cap_hwy = load_capture_set(captures_root, "cap_20261128_224304", frame_idx=3)
            self.cap_up = load_capture_set(captures_root, "cap_20261128_224522", frame_idx=3)
            self.used_captures = [
                f"{captures_root / 'cap_20261128_224230'} (1920x1200 Native DLAA, input_color + output_color)",
                f"{captures_root / 'cap_20261128_224304'} (1920x1200 Highway DLAA, HDR Color + Reversed-Z Depth + 3D Motion Vectors + Output)",
                f"{captures_root / 'cap_20261128_224522'} (1600x1000 -> 1920x1200 0.833x DLSS Upscaling Highway, input_color + output_color)",
            ]
            # Scene 1 hero background (1920x1080 cropped AMG GT)
            hero_src = crop_16x9(self.cap_dlaa["output_dlss"], y_bias=0.72)  # type: ignore[arg-type]
            self.s1_bg_base = hero_src.filter(ImageFilter.GaussianBlur(radius=14))

            # Scene 2 buffer thumbnails (from cap_20261128_224304 highway flames + rich MV & depth!)
            self.s2_buffers = [
                ("HDR Scene Color", "R16G16B16A16_FLOAT", "Сырой HDR-кадр GTA V", COL_AMBER,
                 crop_16x9(self.cap_hwy["input_raw"], y_bias=0.50)),       # type: ignore[arg-type]
                ("Reversed-Z Depth", "R32_FLOAT + Glass", "Глубина до стёкол", COL_CYAN,
                 crop_16x9(self.cap_hwy["depth_vis"], y_bias=0.50)),       # type: ignore[arg-type]
                ("3D Motion Vectors", "R16G16_FLOAT · 32 OBB", "Камера + авто (Rigid-Body)", COL_ACCENT,
                 crop_16x9(self.cap_hwy["mv_vis"], y_bias=0.50)),          # type: ignore[arg-type]
                ("Upscaled Output", "DLSS Preset K + RCAS", "Чистый кадр без шлейфов", COL_EMERALD,
                 crop_16x9(self.cap_hwy["output_dlss"], y_bias=0.50)),     # type: ignore[arg-type]
            ]

            # Scene 3A paired Native 1920x1200 Raw vs DLAA Preset K (cropped to 1920x1080 around AMG GT)
            self.s3a_before = crop_16x9(self.cap_dlaa["input_raw"], y_bias=0.80)   # type: ignore[arg-type]
            self.s3a_after = crop_16x9(self.cap_dlaa["output_dlss"], y_bias=0.80)  # type: ignore[arg-type]
            # True 2.8x Nearest-Neighbor crop (120x85 -> 336x238): front wheel glowing LED spokes & fender arch
            self.s3a_crop = (1125, 760, 1245, 845)

            # Scene 3B paired 0.833x (1600x1000 bilinear upscale) vs DLSS Upscaling (1920x1200) -> 1920x1080
            up_in_full = self.cap_up["input_raw"].resize(  # type: ignore[union-attr]
                self.cap_up["out_size"], Image.Resampling.BILINEAR  # type: ignore[arg-type]
            )
            self.s3b_before = crop_16x9(up_in_full, y_bias=0.50)
            self.s3b_after = crop_16x9(self.cap_up["output_dlss"], y_bias=0.50)  # type: ignore[arg-type]
            # True 2.8x Nearest-Neighbor crop (120x85 -> 336x238): fast highway AMG GT spoiler winglet & LED taillight
            self.s3b_crop = (1150, 695, 1270, 780)

            s4_src = crop_16x9(self.cap_hwy["output_dlss"], y_bias=0.50).filter(  # type: ignore[arg-type]
                ImageFilter.GaussianBlur(radius=22)
            )
        else:
            # Clean fallback using repository docs/assets plates
            assets = repo_root / "docs" / "assets"
            p_dlaa = Image.open(assets / "showcase_dlaa_native.png").convert("RGB")
            p_hwy = Image.open(assets / "showcase_highway_speed.png").convert("RGB")
            self.used_captures = [str(assets / "showcase_dlaa_native.png"), str(assets / "showcase_highway_speed.png")]
            hero_src = crop_16x9(p_dlaa, y_bias=0.35)
            self.s1_bg_base = hero_src.filter(ImageFilter.GaussianBlur(radius=14))
            self.s2_buffers = [
                ("HDR Scene Color", "R16G16B16A16_FLOAT", "Сырой HDR-кадр GTA V", COL_AMBER, crop_16x9(p_hwy)),
                ("Reversed-Z Depth", "R32_FLOAT + Glass", "Глубина до стёкол", COL_CYAN, crop_16x9(p_hwy)),
                ("3D Motion Vectors", "R16G16_FLOAT · 32 OBB", "Камера + авто", COL_ACCENT, crop_16x9(p_hwy)),
                ("Upscaled Output", "DLSS Preset K + RCAS", "Чистый кадр", COL_EMERALD, crop_16x9(p_dlaa)),
            ]
            self.s3a_before = crop_16x9(p_dlaa)
            self.s3a_after = crop_16x9(p_dlaa)
            self.s3a_crop = (760, 420, 960, 560)
            self.s3b_before = crop_16x9(p_hwy)
            self.s3b_after = crop_16x9(p_hwy)
            self.s3b_crop = (840, 440, 1040, 580)
            s4_src = hero_src.filter(ImageFilter.GaussianBlur(radius=22))

        # Pre-rendered static studio backdrops for fast 60 fps compositing
        self.s2_bg = make_studio_canvas(None, 0.0, COL_ACCENT, COL_CYAN)
        self.s4_bg = make_studio_canvas(s4_src, 0.14, COL_EMERALD, COL_ACCENT)
        self.s5_bg = make_studio_canvas(None, 0.0, COL_ACCENT, COL_EMERALD)

        # Pre-render static sprites for every scene
        self._build_scene1_sprites()
        self._build_scene2_sprites()
        self._build_scene3_sprites()
        self._build_scene4_sprites()
        self._build_scene5_sprites()
        self._build_subtitles()

    def _build_scene1_sprites(self) -> None:
        # Dark gradient overlay for Scene 1 hero readability
        yy, xx = np.mgrid[0:HEIGHT, 0:WIDTH].astype(np.float32)
        d_c = ((xx - WIDTH * 0.5) / (WIDTH * 0.45)) ** 2 + ((yy - HEIGHT * 0.46) / (HEIGHT * 0.48)) ** 2
        glow = np.exp(-d_c * 2.0)
        ov = np.zeros((HEIGHT, WIDTH, 4), dtype=np.uint8)
        ov[..., 0] = np.clip(14 + glow * 44, 0, 255).astype(np.uint8)
        ov[..., 1] = np.clip(16 + glow * 8, 0, 255).astype(np.uint8)
        ov[..., 2] = np.clip(21 + glow * 18, 0, 255).astype(np.uint8)
        ov[..., 3] = np.clip(208 - glow * 32, 165, 224).astype(np.uint8)
        self.s1_dark_overlay = Image.fromarray(ov, mode="RGBA")

        # Title block sprite
        self.s1_title = Image.new("RGBA", (WIDTH, 460), (0, 0, 0, 0))
        d = ImageDraw.Draw(self.s1_title)

        # Top badge pill centered
        f_pill = self.fonts.get("semibold", 22)
        badge_txt = f"{self.version}  •  ReShade 6 Add-on  •  DirectX 11"
        bb = d.textbbox((0, 0), badge_txt, font=f_pill)
        bw = (bb[2] - bb[0]) + 48
        draw_pill(d, (WIDTH - bw) // 2, 18, badge_txt, f_pill, COL_ACCENT, fill_alpha=46, dot=True)

        # Hero wordmark: MAJESTIC UPSCALER
        f_hero = self.fonts.get("black", 104)
        t1, t2 = "MAJESTIC", " UPSCALER"
        b1 = d.textbbox((0, 0), t1, font=f_hero)
        b2 = d.textbbox((0, 0), t2, font=f_hero)
        w1, w2 = b1[2] - b1[0], b2[2] - b2[0]
        x0 = (WIDTH - (w1 + w2)) // 2
        y_hero = 88
        # Subtle shadow
        d.text((x0 + 3, y_hero + 4), t1, font=f_hero, fill=(0, 0, 0, 140))
        d.text((x0 + w1 + 3, y_hero + 4), t2, font=f_hero, fill=(0, 0, 0, 140))
        d.text((x0, y_hero), t1, font=f_hero, fill=(*COL_ACCENT, 255))
        d.text((x0 + w1, y_hero), t2, font=f_hero, fill=(*COL_TEXT, 255))

        # Subtitle
        f_sub = self.fonts.get("semibold", 32)
        sub_txt = "DLSS / DLAA / FSR 3.1 апскейлер для GTA V Legacy и Majestic RP"
        bs = d.textbbox((0, 0), sub_txt, font=f_sub)
        d.text(((WIDTH - (bs[2] - bs[0])) // 2, 246), sub_txt, font=f_sub, fill=(*COL_TEXT_DIM, 255))

        # Tech tags row sprite
        self.s1_tags = Image.new("RGBA", (WIDTH, 80), (0, 0, 0, 0))
        dt = ImageDraw.Draw(self.s1_tags)
        f_tag = self.fonts.get("semibold", 22)
        tags = [
            ("NVIDIA DLSS / DLAA", COL_EMERALD),
            ("AMD FSR 3.1", COL_ACCENT_SOFT),
            ("TAA", COL_CYAN),
            ("3D Motion Vectors", COL_AMBER),
        ]
        # Measure widths
        widths = []
        for label, _ in tags:
            bt = dt.textbbox((0, 0), label, font=f_tag)
            widths.append((bt[2] - bt[0]) + 48)
        gap = 18
        total_w = sum(widths) + gap * (len(tags) - 1)
        cx = (WIDTH - total_w) // 2
        for (label, col), tw in zip(tags, widths):
            draw_pill(dt, cx, 12, label, f_tag, col, fill_alpha=36, dot=True)
            cx += tw + gap

    def _build_scene2_sprites(self) -> None:
        # Static header + bottom backend chips for Scene 2
        self.s2_header = Image.new("RGBA", (WIDTH, 165), (0, 0, 0, 0))
        d = ImageDraw.Draw(self.s2_header)
        f_kicker = self.fonts.get("bold", 20)
        f_title = self.fonts.get("bold", 46)
        f_meta = self.fonts.get("semibold", 21)

        d.text((88, 36), "UNDER THE HOOD  •  DIRECTX 11 PIPELINE", font=f_kicker, fill=(*COL_ACCENT_SOFT, 255))
        d.text((88, 68), "Реальные буферы рендера GTA V Legacy", font=f_title, fill=(*COL_TEXT, 255))
        draw_pill(d, WIDTH - 445, 58, "RTX 4050 · 1920×1200 Raw Dump", f_meta, COL_CYAN, fill_alpha=38, dot=True)

        # Pre-render 4 pipeline buffer cards (414 x 420 each)
        self.s2_card_w = 408
        self.s2_card_h = 435
        self.s2_cards: List[Image.Image] = []
        f_ctitle = self.fonts.get("bold", 24)
        f_cfmt = self.fonts.get("semibold", 17)
        f_cdesc = self.fonts.get("regular", 19)

        for idx, (title, fmt_str, desc, accent, img) in enumerate(self.s2_buffers):
            card = Image.new("RGBA", (self.s2_card_w, self.s2_card_h), (0, 0, 0, 0))
            dc = ImageDraw.Draw(card)
            draw_rounded_card(dc, (0, 0, self.s2_card_w - 1, self.s2_card_h - 1), radius=18,
                              fill=(20, 24, 34, 238), outline=(*accent, 140), outline_w=2)
            # Top colored accent strip
            dc.rounded_rectangle((18, 0, self.s2_card_w - 18, 5), radius=2, fill=(*accent, 255))

            # Step number pill + title
            step_lbl = f"0{idx + 1}"
            dc.rounded_rectangle((20, 22, 62, 52), radius=8, fill=(accent[0], accent[1], accent[2], 46),
                                 outline=(*accent, 175), width=1)
            dc.text((31, 25), step_lbl, font=self.fonts.get("bold", 19), fill=(*accent, 255))
            dc.text((74, 21), title, font=f_ctitle, fill=(*COL_TEXT, 255))

            # Buffer preview thumbnail (372 x 210) with crisp rounded mask
            tw, th = 372, 210
            thumb = img.resize((tw, th), Image.Resampling.LANCZOS).convert("RGBA")
            mask = Image.new("L", (tw, th), 0)
            ImageDraw.Draw(mask).rounded_rectangle((0, 0, tw - 1, th - 1), radius=12, fill=255)
            card.paste(thumb, (18, 72), mask)
            dc.rounded_rectangle((18, 72, 18 + tw, 72 + th), radius=12, outline=(52, 62, 86, 200), width=1)

            # Format pill & description
            draw_pill(dc, 18, 302, fmt_str, f_cfmt, accent, fill_alpha=34, pad_x=12, pad_y=5, dot=True)
            dc.text((20, 356), desc, font=f_cdesc, fill=(*COL_TEXT_DIM, 255))
            # Subtle bottom indicator bar
            dc.rounded_rectangle((20, 404, self.s2_card_w - 20, 410), radius=3, fill=(32, 38, 54, 255))
            dc.rounded_rectangle((20, 404, 20 + int((self.s2_card_w - 40) * (0.35 + 0.21 * idx)), 410),
                                 radius=3, fill=(*accent, 220))
            self.s2_cards.append(card)

        # Bottom 3 backend capability strips (placed cleanly at y=690..850, well above subtitle bar!)
        self.s2_backends = Image.new("RGBA", (WIDTH, 165), (0, 0, 0, 0))
        db = ImageDraw.Draw(self.s2_backends)
        specs = [
            ("NVIDIA DLSS / DLAA", "Preset E / J / K  •  AdaptiveExp  •  HDR LED Guard  •  RCAS", COL_EMERALD),
            ("AMD FSR 3.1", "D3D11 → D3D12 Interop  •  Reactive Mask  •  Натив / Апскейл", COL_ACCENT_SOFT),
            ("TAA", "Встроенный без DLL  •  Catmull-Rom  •  Karis YCoCg", COL_CYAN),
        ]
        bw = 556
        bh = 112
        gap = 38
        x0 = (WIDTH - (bw * 3 + gap * 2)) // 2
        for i, (t_head, t_body, col) in enumerate(specs):
            bx = x0 + i * (bw + gap)
            draw_rounded_card(db, (bx, 12, bx + bw, 12 + bh), radius=14,
                              fill=(18, 22, 32, 230), outline=(42, 50, 68, 210), width=1)
            db.rounded_rectangle((bx + 2, 26, bx + 7, 12 + bh - 14), radius=3, fill=(*col, 255))
            db.text((bx + 22, 26), t_head, font=self.fonts.get("bold", 24), fill=(*col, 255))
            db.text((bx + 22, 67), t_body, font=self.fonts.get("regular", 18), fill=(*COL_TEXT_DIM, 255))

    def _make_loupe_panel(self, before: Image.Image, after: Image.Image,
                          crop_box: Tuple[int, int, int, int],
                          title: str, lbl_l: str, lbl_r: str) -> Image.Image:
        """Build a pixel-exact 2.8x Nearest-Neighbor side-by-side detail loupe panel."""
        cw = crop_box[2] - crop_box[0]
        ch = crop_box[3] - crop_box[1]
        zoom = 2.8
        zw = int(round(cw * zoom))
        zh = int(round(ch * zoom))
        # Clamp size cleanly to fit top-right nicely
        zw = min(zw, 340)
        zh = min(zh, 238)

        c_b = before.crop(crop_box).resize((zw, zh), Image.Resampling.NEAREST)
        c_a = after.crop(crop_box).resize((zw, zh), Image.Resampling.NEAREST)

        pad = 16
        gap = 12
        header_h = 44
        pw = pad * 2 + zw * 2 + gap
        ph = header_h + zh + pad + 10

        panel = Image.new("RGBA", (pw, ph), (0, 0, 0, 0))
        d = ImageDraw.Draw(panel)
        draw_rounded_card(d, (0, 0, pw - 1, ph - 1), radius=16,
                          fill=(14, 16, 22, 236), outline=(56, 66, 92, 235), width=2)
        d.text((pad, 11), title, font=self.fonts.get("bold", 19), fill=(*COL_TEXT, 255))
        f_z = self.fonts.get("semibold", 16)
        ztxt = "2.8× Nearest-Neighbor"
        zb = d.textbbox((0, 0), ztxt, font=f_z)
        d.text((pw - pad - (zb[2] - zb[0]), 14), ztxt, font=f_z, fill=(*COL_ACCENT_SOFT, 255))

        panel.paste(c_b.convert("RGBA"), (pad, header_h))
        panel.paste(c_a.convert("RGBA"), (pad + zw + gap, header_h))
        d.rectangle((pad, header_h, pad + zw, header_h + zh), outline=(*COL_ACCENT, 235), width=2)
        d.rectangle((pad + zw + gap, header_h, pad + zw * 2 + gap, header_h + zh), outline=(*COL_EMERALD, 235), width=2)

        # Mini labels inside bottom corners of loupes
        f_ml = self.fonts.get("bold", 16)
        draw_pill(d, pad + 8, header_h + zh - 36, lbl_l, f_ml, COL_ACCENT, fill_alpha=185, pad_x=10, pad_y=4, dot=True)
        draw_pill(d, pad + zw + gap + 8, header_h + zh - 36, lbl_r, f_ml, COL_EMERALD, fill_alpha=185, pad_x=10, pad_y=4, dot=True)
        return panel

    def _build_scene3_sprites(self) -> None:
        self.s3a_before_np = np.asarray(self.s3a_before, dtype=np.uint8)
        self.s3a_after_np = np.asarray(self.s3a_after, dtype=np.uint8)
        self.s3b_before_np = np.asarray(self.s3b_before, dtype=np.uint8)
        self.s3b_after_np = np.asarray(self.s3b_after, dtype=np.uint8)

        self.s3a_loupe = self._make_loupe_panel(
            self.s3a_before, self.s3a_after, self.s3a_crop,
            "Лупа: арка крыла и LED-спицы", "ДО · Raw", "ПОСЛЕ · DLAA K"
        )
        self.s3b_loupe = self._make_loupe_panel(
            self.s3b_before, self.s3b_after, self.s3b_crop,
            "Лупа: 0.833× апскейл в динамике", "ДО · 0.833×", "ПОСЛЕ · DLSS K"
        )

        # Pre-render top corner badges for 3A and 3B
        f_b = self.fonts.get("bold", 22)
        self.s3a_badges = Image.new("RGBA", (WIDTH, 96), (0, 0, 0, 0))
        da = ImageDraw.Draw(self.s3a_badges)
        draw_pill(da, 36, 26, "ДО  •  GTA V Native 1920×1200 (Raw)", f_b, COL_ACCENT, fill_alpha=195, dot=True)
        txt_ra = "ПОСЛЕ  •  Majestic Upscaler (DLAA Preset K)"
        bra = da.textbbox((0, 0), txt_ra, font=f_b)
        draw_pill(da, WIDTH - 36 - ((bra[2] - bra[0]) + 48), 26, txt_ra, f_b, COL_EMERALD, fill_alpha=195, dot=True)

        self.s3b_badges = Image.new("RGBA", (WIDTH, 96), (0, 0, 0, 0))
        db = ImageDraw.Draw(self.s3b_badges)
        draw_pill(db, 36, 26, "ДО  •  GTA V Frame Scaling 0.833× (1600×1000)", f_b, COL_ACCENT, fill_alpha=195, dot=True)
        txt_rb = "ПОСЛЕ  •  DLSS Upscaling 1920×1200 + 3D MV"
        brb = db.textbbox((0, 0), txt_rb, font=f_b)
        draw_pill(db, WIDTH - 36 - ((brb[2] - brb[0]) + 48), 26, txt_rb, f_b, COL_EMERALD, fill_alpha=195, dot=True)

        # Smooth vertical edge scrims (top & bottom fade without any hard rectangular edge)
        scrim = np.zeros((HEIGHT, WIDTH, 4), dtype=np.uint8)
        scrim[..., 0] = 10
        scrim[..., 1] = 12
        scrim[..., 2] = 17
        top_h = 135
        bot_h = 195
        y_top = np.linspace(1.0, 0.0, top_h, dtype=np.float32) ** 1.6
        y_bot = np.linspace(0.0, 1.0, bot_h, dtype=np.float32) ** 1.5
        scrim[:top_h, :, 3] = (y_top * 155.0).astype(np.uint8)[:, None]
        scrim[HEIGHT - bot_h:, :, 3] = (y_bot * 175.0).astype(np.uint8)[:, None]
        self.s3_scrim = Image.fromarray(scrim, mode="RGBA")

    def _build_scene4_sprites(self) -> None:
        self.s4_header = Image.new("RGBA", (WIDTH, 170), (0, 0, 0, 0))
        d = ImageDraw.Draw(self.s4_header)
        d.text((100, 42), "ARCHITECTURE  •  SECURITY  •  ECOSYSTEM", font=self.fonts.get("bold", 20), fill=(*COL_EMERALD, 255))
        d.text((100, 74), "Безопасная архитектура и экосистема Majestic", font=self.fonts.get("bold", 46), fill=(*COL_TEXT, 255))
        draw_pill(d, WIDTH - 390, 64, "MIT Open Source · CTest CI", self.fonts.get("semibold", 20), COL_CYAN, fill_alpha=38, dot=True)

        cards_spec = [
            ("ReShade 6 Add-on API", "DirectX 11", "gpu", COL_EMERALD,
             "Работает строго на уровне графического рендеринга.\nDeviceGate изолирует аддон от CEF / Web UI оверлеев."),
            ("Без вмешательства в геймплей", "PE Hardening", "shield", COL_ACCENT,
             "Не читает и не патчит память GTA5.exe, без сети и телеметрии.\nСобран с защитой CFG / CET / ASLR / DEP и SHA256SUMS."),
            ("Открытый исходный код", "GitHub · MIT", "code", COL_CYAN,
             "Полностью открытый C++20 / HLSL код с автосборкой,\n9 CPU unit-тестами (CTest) и D3D11/D3D12 Debug Layer."),
            ("Совместимость с Majestic Doctor", "Экосистема", "doctor", COL_ACCENT_SOFT,
             "Автоматическая проверка установки ReShade 6, DLL-бэкендов\nи параметров графики GTA V в settings.xml."),
        ]
        self.s4_card_w = 835
        self.s4_card_h = 285
        self.s4_cards: List[Image.Image] = []
        for title, tag, icon, col, body in cards_spec:
            c = Image.new("RGBA", (self.s4_card_w, self.s4_card_h), (0, 0, 0, 0))
            dc = ImageDraw.Draw(c)
            draw_rounded_card(dc, (0, 0, self.s4_card_w - 1, self.s4_card_h - 1), radius=20,
                              fill=(20, 24, 34, 236), outline=(44, 52, 74, 230), width=1)
            dc.rounded_rectangle((2, 24, 8, self.s4_card_h - 24), radius=3, fill=(*col, 255))
            draw_vector_icon(dc, 58, 66, icon, col)
            dc.text((104, 38), title, font=self.fonts.get("bold", 28), fill=(*COL_TEXT, 255))
            draw_pill(dc, self.s4_card_w - 196, 40, tag, self.fonts.get("semibold", 17), col,
                      fill_alpha=36, pad_x=12, pad_y=5, dot=True)
            # Subtle divider
            dc.line((34, 114, self.s4_card_w - 34, 114), fill=(36, 43, 60, 200), width=1)
            # Body lines
            y_b = 138
            for ln in body.split("\n"):
                dc.text((36, y_b), ln, font=self.fonts.get("regular", 23), fill=(*COL_TEXT_DIM, 255))
                y_b += 40
            self.s4_cards.append(c)

    def _build_scene5_sprites(self) -> None:
        # Center finale card (NO subtitle bar on Scene 5!)
        self.s5_hero = Image.new("RGBA", (WIDTH, 620), (0, 0, 0, 0))
        d = ImageDraw.Draw(self.s5_hero)

        # Top wordmark + version
        f_w = self.fonts.get("black", 82)
        t1, t2 = "MAJESTIC", " UPSCALER"
        b1 = d.textbbox((0, 0), t1, font=f_w)
        b2 = d.textbbox((0, 0), t2, font=f_w)
        w1, w2 = b1[2] - b1[0], b2[2] - b2[0]
        x0 = (WIDTH - (w1 + w2)) // 2
        d.text((x0, 34), t1, font=f_w, fill=(*COL_ACCENT, 255))
        d.text((x0 + w1, 34), t2, font=f_w, fill=(*COL_TEXT, 255))

        # Subtitle
        f_sub = self.fonts.get("semibold", 28)
        stxt = f"{self.version}  •  DLSS / DLAA / FSR 3.1 / TAA для GTA V Legacy"
        bs = d.textbbox((0, 0), stxt, font=f_sub)
        d.text(((WIDTH - (bs[2] - bs[0])) // 2, 152), stxt, font=f_sub, fill=(*COL_TEXT_DIM, 255))

        # Big luminous centered GitHub link button
        f_url = self.fonts.get("bold", 42)
        url_txt = "github.com/dxrk666/Majestic-Upscaler"
        bu = d.textbbox((0, 0), url_txt, font=f_url)
        uw = bu[2] - bu[0]
        btn_w = uw + 128
        btn_h = 98
        bx = (WIDTH - btn_w) // 2
        by = 232
        # Soft glow border
        d.rounded_rectangle((bx - 4, by - 4, bx + btn_w + 4, by + btn_h + 4), radius=24,
                            fill=(COL_ACCENT[0], COL_ACCENT[1], COL_ACCENT[2], 32))
        d.rounded_rectangle((bx, by, bx + btn_w, by + btn_h), radius=20,
                            fill=(22, 26, 38, 245), outline=(*COL_ACCENT, 255), width=2)
        # Clean geometric GitHub dot-octocat/repo emblem on left
        gx, gy = bx + 46, by + btn_h // 2
        d.ellipse((gx - 17, gy - 17, gx + 17, gy + 17), fill=(*COL_ACCENT, 255))
        d.ellipse((gx - 9, gy - 9, gx + 9, gy + 9), fill=(22, 26, 38, 255))
        d.ellipse((gx - 4, gy - 4, gx + 4, gy + 4), fill=(*COL_TEXT, 255))
        d.text((bx + 84, by + (btn_h - (bu[3] - bu[1])) // 2 - bu[1] - 2), url_txt,
               font=f_url, fill=(*COL_TEXT, 255))

        # Secondary ecosystem mention: Majestic Doctor
        f_eco = self.fonts.get("semibold", 25)
        eco_txt = "Проверка установки ReShade 6 и settings.xml  •  Majestic Doctor"
        be = d.textbbox((0, 0), eco_txt, font=f_eco)
        ew = (be[2] - be[0]) + 48
        draw_pill(d, (WIDTH - ew) // 2, 376, eco_txt, f_eco, COL_EMERALD, fill_alpha=34, dot=True)

        # Bottom official disclaimer (small semi-transparent #9AA1B2, Segoe UI Regular)
        self.s5_disclaimer = Image.new("RGBA", (WIDTH, 110), (0, 0, 0, 0))
        dd = ImageDraw.Draw(self.s5_disclaimer)
        f_disc = self.fonts.get("regular", 19)
        line1 = "Неофициальный проект сообщества • Не связано с Majestic RP, Rockstar Games, Take-Two, alt:V, ReShade, NVIDIA или AMD"
        line2 = "Только визуальный рендеринг (ReShade 6 Add-on) • Предоставляется «как есть» (MIT License)"
        b_l1 = dd.textbbox((0, 0), line1, font=f_disc)
        b_l2 = dd.textbbox((0, 0), line2, font=f_disc)
        dd.line((WIDTH // 2 - 420, 12, WIDTH // 2 + 420, 12), fill=(62, 70, 92, 110), width=1)
        dd.text(((WIDTH - (b_l1[2] - b_l1[0])) // 2, 28), line1, font=f_disc, fill=(154, 161, 178, 195))
        dd.text(((WIDTH - (b_l2[2] - b_l2[0])) // 2, 58), line2, font=f_disc, fill=(154, 161, 178, 175))

    def _build_subtitles(self) -> None:
        # Scenes 1–4 ONLY (Scene 5 intentionally has NO subtitle bar)
        schedule = [
            (0.50, 3.55, "Мыло, лесенки и просадки FPS в GTA V Legacy?"),
            (3.75, 6.85, "Majestic Upscaler — современный апскейлинг на базе ReShade 6"),
            (7.55, 11.20, "Работает напрямую с буферами рендера DirectX 11"),
            (11.40, 14.85, "Поддержка NVIDIA DLSS / DLAA, AMD FSR 3.1 и TAA"),
            (15.55, 20.95, "Реальные игровые кадры: чёткие контуры без мерцания и шлейфов"),
            (21.60, 26.85, "Чистое сглаживание и стабильный FPS в динамике"),
            (27.55, 31.75, "Только визуальный рендеринг через ReShade 6 D3D11 API"),
            (31.95, 35.85, "Автопроверка установки и настроек через Majestic Doctor"),
        ]
        self.subtitles = [(t0, t1, make_subtitle_sprite(txt, self.fonts)) for t0, t1, txt in schedule]

    # -----------------------------------------------------------------------
    # Per-Scene Frame Generators
    # -----------------------------------------------------------------------
    def render_scene1(self, lt: float) -> Image.Image:
        # Slow Ken Burns zoom on softly blurred real AMG GT capture
        scale = 1.0 + 0.055 * (lt / 7.5)
        cw = int(round(WIDTH / scale))
        ch = int(round(HEIGHT / scale))
        x0 = (WIDTH - cw) // 2
        y0 = (HEIGHT - ch) // 2
        frame = self.s1_bg_base.crop((x0, y0, x0 + cw, y0 + ch)).resize((WIDTH, HEIGHT), Image.Resampling.BILINEAR)
        frame.paste(self.s1_dark_overlay, (0, 0), self.s1_dark_overlay)

        # Animated title entrance
        p_t = ease_out_cubic((lt - 0.15) / 0.85)
        y_off = int(round((1.0 - p_t) * 28))
        paste_alpha_scaled(frame, self.s1_title, (0, 255 + y_off), p_t)

        # Animated crimson accent underline drawing from center
        p_line = ease_out_cubic((lt - 0.55) / 0.70)
        if p_line > 0.01:
            half = int(round(290 * p_line))
            d = ImageDraw.Draw(frame, "RGBA")
            y_l = 472 + y_off
            d.rounded_rectangle((WIDTH // 2 - half, y_l, WIDTH // 2 + half, y_l + 4),
                                radius=2, fill=(*COL_ACCENT, int(235 * p_line)))

        # Tech tags sliding up smoothly
        p_tags = ease_out_cubic((lt - 0.90) / 0.75)
        paste_alpha_scaled(frame, self.s1_tags, (0, 575 + int(round((1.0 - p_tags) * 22))), p_tags)
        return frame

    def render_scene2(self, lt: float) -> Image.Image:
        frame = self.s2_bg.copy()
        p_h = ease_out_cubic(lt / 0.60)
        paste_alpha_scaled(frame, self.s2_header, (0, int(round((1.0 - p_h) * -14))), p_h)

        # 4 real DirectX 11 buffer cards staggered left-to-right
        gap = 38
        total_w = self.s2_card_w * 4 + gap * 3
        x_start = (WIDTH - total_w) // 2
        y_cards = 186
        d = ImageDraw.Draw(frame, "RGBA")

        for i, card in enumerate(self.s2_cards):
            p = ease_out_cubic((lt - (0.20 + i * 0.30)) / 0.65)
            cx = x_start + i * (self.s2_card_w + gap)
            cy = y_cards + int(round((1.0 - p) * 32))
            paste_alpha_scaled(frame, card, (cx, cy), p)

            # Animated pipeline chevron arrows between cards
            if i < 3 and p > 0.45:
                ax = cx + self.s2_card_w + gap // 2
                ay = y_cards + 178
                pulse = 0.55 + 0.45 * math.sin(lt * 3.8 - i * 1.1)
                a_col = (COL_ACCENT_SOFT[0], COL_ACCENT_SOFT[1], COL_ACCENT_SOFT[2], int(215 * p * pulse))
                d.line([(ax - 7, ay - 12), (ax + 5, ay), (ax - 7, ay + 12)], fill=a_col, width=3)

        # Bottom backend summary cards
        p_b = ease_out_cubic((lt - 1.55) / 0.75)
        paste_alpha_scaled(frame, self.s2_backends, (0, 680 + int(round((1.0 - p_b) * 24))), p_b)
        return frame

    def _render_swipe_shot(self, before_np: np.ndarray, after_np: np.ndarray,
                           badges: Image.Image, loupe: Image.Image,
                           crop_box: Tuple[int, int, int, int],
                           t_seg: float, seg_dur: float, reverse_swipe: bool) -> Image.Image:
        # Smooth swipe trajectory giving plenty of time to inspect both Before & After
        u = clamp01(t_seg / seg_dur)
        if not reverse_swipe:
            if u < 0.42:
                sx = 0.22 + 0.56 * ease_in_out_cubic(u / 0.42)
            elif u < 0.52:
                sx = 0.78
            else:
                sx = 0.78 - 0.30 * ease_in_out_cubic((u - 0.52) / 0.48)
        else:
            if u < 0.42:
                sx = 0.78 - 0.56 * ease_in_out_cubic(u / 0.42)
            elif u < 0.52:
                sx = 0.22
            else:
                sx = 0.22 + 0.28 * ease_in_out_cubic((u - 0.52) / 0.48)

        split_x = max(2, min(WIDTH - 2, int(round(sx * WIDTH))))
        comp = np.empty_like(before_np)
        comp[:, :split_x, :] = before_np[:, :split_x, :]
        comp[:, split_x:, :] = after_np[:, split_x:, :]
        frame = Image.fromarray(comp, mode="RGB")
        # Smooth top & bottom gradient scrims so badges and subtitles pop with zero hard edge
        frame.paste(self.s3_scrim, (0, 0), self.s3_scrim)

        d = ImageDraw.Draw(frame, "RGBA")

        # Glowing swipe divider line + handle
        d.rectangle((split_x - 3, 0, split_x + 3, HEIGHT), fill=(*COL_ACCENT, 70))
        d.rectangle((split_x - 1, 0, split_x + 1, HEIGHT), fill=(*COL_ACCENT, 245))
        hy = HEIGHT // 2 - 20
        d.ellipse((split_x - 24, hy - 24, split_x + 24, hy + 24),
                  fill=(14, 16, 22, 232), outline=(*COL_ACCENT, 255), width=2)
        d.line([(split_x - 6, hy - 7), (split_x - 12, hy), (split_x - 6, hy + 7)], fill=(*COL_TEXT, 255), width=2)
        d.line([(split_x + 6, hy - 7), (split_x + 12, hy), (split_x + 6, hy + 7)], fill=(*COL_TEXT, 255), width=2)

        # Top Before / After corner badges
        frame.paste(badges, (0, 0), badges)

        # Animated 2.8x Nearest-Neighbor loupe fading in smoothly after 0.65s
        p_l = ease_out_cubic((t_seg - 0.55) / 0.65)
        if p_l > 0.01:
            lw, lh = loupe.size
            lx = WIDTH - lw - 36
            ly = 104 + int(round((1.0 - p_l) * -16))
            # Callout highlight box on the real capture region
            d.rounded_rectangle(crop_box, radius=6, outline=(*COL_ACCENT_SOFT, int(230 * p_l)), width=2)
            # Connector line from crop box top-right to loupe bottom-left
            d.line([(crop_box[2], crop_box[1]), (lx + 24, ly + lh)],
                   fill=(*COL_ACCENT_SOFT, int(130 * p_l)), width=2)
            paste_alpha_scaled(frame, loupe, (lx, ly), p_l)

        return frame

    def render_scene3(self, lt: float) -> Image.Image:
        # 12.5s total (0:15.0 -> 0:27.5): 3A (0..6.25s) crossfades smoothly into 3B (6.25..12.5s)
        mid = 6.25
        xf = 0.55
        if lt < mid - xf * 0.5:
            return self._render_swipe_shot(
                self.s3a_before_np, self.s3a_after_np, self.s3a_badges, self.s3a_loupe,
                self.s3a_crop, lt, mid, reverse_swipe=False
            )
        if lt >= mid + xf * 0.5:
            return self._render_swipe_shot(
                self.s3b_before_np, self.s3b_after_np, self.s3b_badges, self.s3b_loupe,
                self.s3b_crop, lt - mid, 6.25, reverse_swipe=True
            )
        a = self._render_swipe_shot(
            self.s3a_before_np, self.s3a_after_np, self.s3a_badges, self.s3a_loupe,
            self.s3a_crop, lt, mid, reverse_swipe=False
        )
        b = self._render_swipe_shot(
            self.s3b_before_np, self.s3b_after_np, self.s3b_badges, self.s3b_loupe,
            self.s3b_crop, max(0.0, lt - (mid - xf * 0.5)), 6.25, reverse_swipe=True
        )
        blend = ease_in_out_cubic((lt - (mid - xf * 0.5)) / xf)
        return Image.blend(a, b, blend)

    def render_scene4(self, lt: float) -> Image.Image:
        frame = self.s4_bg.copy()
        p_h = ease_out_cubic(lt / 0.55)
        paste_alpha_scaled(frame, self.s4_header, (0, int(round((1.0 - p_h) * -14))), p_h)

        # 2x2 card layout cleanly above subtitle bar (y = 200..805)
        gx, gy = 48, 36
        x0 = (WIDTH - (self.s4_card_w * 2 + gx)) // 2
        y0 = 205
        for i, card in enumerate(self.s4_cards):
            row, col = divmod(i, 2)
            p = ease_out_cubic((lt - (0.20 + i * 0.28)) / 0.65)
            cx = x0 + col * (self.s4_card_w + gx)
            cy = y0 + row * (self.s4_card_h + gy) + int(round((1.0 - p) * 28))
            paste_alpha_scaled(frame, card, (cx, cy), p)
        return frame

    def render_scene5(self, lt: float) -> Image.Image:
        frame = self.s5_bg.copy()
        p_hero = ease_out_cubic((lt - 0.15) / 0.85)
        paste_alpha_scaled(frame, self.s5_hero, (0, 225 + int(round((1.0 - p_hero) * 22))), p_hero)

        # Subtle pulsing crimson sheen around URL pill
        if lt > 0.8:
            pulse = 0.5 + 0.5 * math.sin((lt - 0.8) * 2.4)
            d = ImageDraw.Draw(frame, "RGBA")
            y_bar = 225 + 340
            half = int(round(120 + 60 * pulse))
            d.rounded_rectangle((WIDTH // 2 - half, y_bar, WIDTH // 2 + half, y_bar + 3),
                                radius=2, fill=(*COL_ACCENT_SOFT, int(90 + 95 * pulse)))

        # Bottom disclaimer fading in cleanly (NO subtitle bar on Scene 5!)
        p_disc = ease_out_cubic((lt - 0.65) / 0.90)
        paste_alpha_scaled(frame, self.s5_disclaimer, (0, HEIGHT - 118), p_disc)

        # Gentle fade to black over last 0.85s
        if lt > 7.15:
            fade = ease_in_out_cubic((lt - 7.15) / 0.85)
            black = Image.new("RGB", (WIDTH, HEIGHT), COL_BG)
            frame = Image.blend(frame, black, fade)
        return frame

    def composite_subtitle(self, frame: Image.Image, t: float) -> None:
        # Strictly hidden on Scene 5 (>= 36.0s)
        if t >= 35.95:
            return
        for t0, t1, sprite in self.subtitles:
            if t0 <= t <= t1:
                fade_in = ease_out_cubic((t - t0) / 0.30)
                fade_out = ease_out_cubic((t1 - t) / 0.30)
                alpha = min(fade_in, fade_out)
                y_shift = int(round((1.0 - fade_in) * 10))
                sx = (WIDTH - sprite.width) // 2
                sy = HEIGHT - sprite.height - 34 + y_shift
                paste_alpha_scaled(frame, sprite, (sx, sy), alpha)
                break

    def render_frame(self, t: float) -> Image.Image:
        # Scene boundaries with 0.5s crossfades:
        # S1: 0..7, S2: 7..15, S3: 15..27, S4: 27..36, S5: 36..44
        scenes = [
            (0.0, 7.0, self.render_scene1),
            (7.0, 15.0, self.render_scene2),
            (15.0, 27.0, self.render_scene3),
            (27.0, 36.0, self.render_scene4),
            (36.0, 44.0, self.render_scene5),
        ]
        # Fade in from obsidian on first 0.5s
        frame: Optional[Image.Image] = None
        for idx, (s0, s1, fn) in enumerate(scenes):
            if idx + 1 < len(scenes):
                nxt_s0, _, nxt_fn = scenes[idx + 1]
                if s1 - XFADE <= t < s1:
                    a = fn(t - s0)
                    b = nxt_fn(t - (s1 - XFADE))
                    alpha = ease_in_out_cubic((t - (s1 - XFADE)) / XFADE)
                    frame = Image.blend(a, b, alpha)
                    break
            if s0 <= t < s1 or (idx == len(scenes) - 1 and t >= s0):
                frame = fn(t - s0)
                break

        assert frame is not None
        if t < 0.50:
            black = Image.new("RGB", (WIDTH, HEIGHT), COL_BG)
            frame = Image.blend(black, frame, ease_out_cubic(t / 0.50))

        self.composite_subtitle(frame, t)
        return frame


# ---------------------------------------------------------------------------
# Warm Dark-Tech Ambient Synthesizer (48 kHz Stereo, Soft LPF 1400–2200 Hz)
# ---------------------------------------------------------------------------
def biquad_lowpass_block(sig: np.ndarray, sr: int, cutoff_hz: float, q: float = 0.707) -> np.ndarray:
    """Fast vectorized FFT-domain 2nd-order smooth Butterworth low-pass filter (zero ringing)."""
    n = sig.shape[0]
    freqs = np.fft.rfftfreq(n, d=1.0 / sr)
    ratio = freqs / max(cutoff_hz, 40.0)
    # 2nd-order Butterworth magnitude response (12 dB/oct warm velvet roll-off)
    resp = 1.0 / np.sqrt(1.0 + ratio ** 4)
    # Extra gentle air taming above 3.5 kHz so there is zero metallic fizz
    resp *= 1.0 / np.sqrt(1.0 + (freqs / 3200.0) ** 4)
    spec = np.fft.rfft(sig, axis=0)
    return np.fft.irfft(spec * resp[:, None], n=n, axis=0)


def synthesize_dark_ambient(out_wav: Path, duration: float = DURATION, sr: int = 48000) -> None:
    """Synthesize warm cinematic dark-tech ambient pads + deep sub-pad (no harsh highs)."""
    n = int(round(duration * sr))
    t = np.arange(n, dtype=np.float64) / sr

    # Moody D-minor / Dorian 4-chord progression (each 5.5 s = 22 s cycle x 2 = 44 s)
    chords = [
        (73.42, [146.83, 220.00, 261.63, 329.63, 349.23]),  # Dm9
        (58.27, [116.54, 174.61, 220.00, 293.66, 349.23]),  # Bbmaj7
        (98.00, [146.83, 196.00, 233.08, 293.66, 329.63]),  # Gm9/add13
        (55.00, [110.00, 164.81, 220.00, 293.66, 329.63]),  # Asus4 -> A9
    ]
    chord_len = 5.5

    pad = np.zeros((n, 2), dtype=np.float64)
    sub = np.zeros((n, 2), dtype=np.float64)

    for seg_idx in range(int(math.ceil(duration / chord_len))):
        bass_hz, notes = chords[seg_idx % len(chords)]
        t0 = seg_idx * chord_len
        t1 = min(duration, (seg_idx + 1) * chord_len)
        i0 = int(round(t0 * sr))
        i1 = int(round(t1 * sr))
        if i1 <= i0:
            continue
        ts = t[i0:i1] - t0
        seg_d = t1 - t0
        # Smooth overlapping breath envelope per chord
        env = np.sin(np.clip(ts / seg_d, 0.0, 1.0) * math.pi) ** 0.72

        # Deep warm sub-pad (fundamental + subtle octave warmth)
        sub_lfo = 0.85 + 0.15 * np.sin(2.0 * math.pi * 0.14 * t[i0:i1])
        sub_wave = (np.sin(2.0 * math.pi * bass_hz * t[i0:i1]) * 0.72 +
                    np.sin(2.0 * math.pi * (bass_hz * 2.0) * t[i0:i1]) * 0.18) * env * sub_lfo
        sub[i0:i1, 0] += sub_wave
        sub[i0:i1, 1] += sub_wave

        # Multi-voice warm detuned analog pad (left/right stereo spread)
        chord_sig = np.zeros((i1 - i0, 2), dtype=np.float64)
        for v_idx, f0 in enumerate(notes):
            det_l = f0 * (1.0 - 0.0028 - 0.0007 * (v_idx % 3))
            det_r = f0 * (1.0 + 0.0028 + 0.0007 * ((v_idx + 1) % 3))
            ph_l = 2.0 * math.pi * det_l * t[i0:i1] + v_idx * 0.9
            ph_r = 2.0 * math.pi * det_r * t[i0:i1] + v_idx * 1.7
            # Warm bandlimited saw-triangle hybrid (harmonics 1..5 with 1/k^1.5 roll-off)
            vl = (np.sin(ph_l) + 0.36 * np.sin(2 * ph_l) + 0.16 * np.sin(3 * ph_l) +
                  0.07 * np.sin(4 * ph_l) + 0.03 * np.sin(5 * ph_l))
            vr = (np.sin(ph_r) + 0.36 * np.sin(2 * ph_r) + 0.16 * np.sin(3 * ph_r) +
                  0.07 * np.sin(4 * ph_r) + 0.03 * np.sin(5 * ph_r))
            pan = 0.32 + 0.36 * (v_idx / max(len(notes) - 1, 1))
            chord_sig[:, 0] += vl * (1.0 - pan * 0.35) + vr * (pan * 0.35)
            chord_sig[:, 1] += vr * (1.0 - (1.0 - pan) * 0.35) + vl * ((1.0 - pan) * 0.35)

        pad[i0:i1] += chord_sig * (env[:, None] / max(len(notes), 1))

    # Gentle warm time-varying low-pass sweep between 1450 Hz and 2100 Hz
    pad_low = biquad_lowpass_block(pad, sr, cutoff_hz=1450.0)
    pad_high = biquad_lowpass_block(pad, sr, cutoff_hz=2100.0)
    sweep = (0.5 - 0.5 * np.cos(2.0 * math.pi * (t / 14.5)))[:, None]
    pad_filt = pad_low * (1.0 - sweep) + pad_high * sweep

    # Subtle dark-tech low-frequency pulse (soft heartbeat swell at 88 BPM, low-passed at 260 Hz)
    pulse_env = (0.5 + 0.5 * np.sin(2.0 * math.pi * (88.0 / 60.0) * t - math.pi / 2.0)) ** 4.0
    pulse_sig = np.sin(2.0 * math.pi * 73.42 * t) * pulse_env * 0.085
    pulse = np.stack([pulse_sig, pulse_sig], axis=-1)

    mix = pad_filt * 0.72 + sub * 0.38 + pulse

    # Lush multi-tap stereo diffusion reverb
    wet = np.zeros_like(mix)
    for delay_ms, gain, flip in [(97, 0.24, False), (163, 0.18, True), (257, 0.13, False), (389, 0.09, True)]:
        d_s = int(sr * delay_ms / 1000)
        if d_s < n:
            src = mix[:-d_s, ::-1] if flip else mix[:-d_s]
            wet[d_s:] += src * gain
    wet = biquad_lowpass_block(wet, sr, cutoff_hz=1750.0)
    out = mix * 0.80 + wet * 0.35

    # Soft peak safety before FFmpeg loudnorm
    peak = float(np.max(np.abs(out))) + 1e-9
    out = (out / peak) * 0.85

    pcm16 = np.clip(out * 32767.0, -32768, 32767).astype(np.int16)
    with wave.open(str(out_wav), "wb") as wf:
        wf.setnchannels(2)
        wf.setsampwidth(2)
        wf.setframerate(sr)
        wf.writeframes(pcm16.tobytes())


def prepare_mastered_audio(ffmpeg: str, demo_dir: Path, tmp_dir: Path) -> Tuple[Path, Dict[str, str]]:
    """Auto-load custom_bgm.mp3/.wav if present, otherwise synthesize dark-ambient; master to -17 LUFS / -2.0 dBTP."""
    custom_mp3 = demo_dir / "custom_bgm.mp3"
    custom_wav = demo_dir / "custom_bgm.wav"
    if custom_mp3.exists():
        src_audio = custom_mp3
        audio_source = str(custom_mp3)
    elif custom_wav.exists():
        src_audio = custom_wav
        audio_source = str(custom_wav)
    else:
        src_audio = tmp_dir / "synth_ambient.wav"
        synthesize_dark_ambient(src_audio, duration=DURATION, sr=48000)
        audio_source = "synthesized dark-tech ambient (48 kHz stereo, LPF 1450-2100 Hz)"

    # Stage 1: trim/loop to exact DURATION with 1.5s fade-in and 2.5s fade-out, measure loudnorm stats
    faded_wav = tmp_dir / "audio_faded.wav"
    fade_out_st = DURATION - 2.5
    af_base = f"atrim=0:{DURATION:.3f},asetpts=PTS-STARTPTS,afade=t=in:st=0:d=1.5,afade=t=out:st={fade_out_st:.3f}:d=2.5"
    subprocess.run(
        [ffmpeg, "-y", "-stream_loop", "-1", "-i", str(src_audio), "-t", f"{DURATION:.3f}",
         "-af", af_base, "-ar", "48000", "-ac", "2", "-c:a", "pcm_s24le", str(faded_wav)],
        check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL
    )

    # Pass 1 loudnorm analysis
    p1 = subprocess.run(
        [ffmpeg, "-i", str(faded_wav),
         "-af", "loudnorm=I=-17:TP=-2.0:LRA=7:print_format=json",
         "-f", "null", "-"],
        check=True, capture_output=True, text=True
    )
    m = re.search(r"\{[^{}]*\"input_i\"[^{}]*\}", p1.stderr, re.DOTALL)
    if not m:
        raise RuntimeError(f"Failed to parse loudnorm pass-1 JSON:\n{p1.stderr[-800:]}")
    st1 = json.loads(m.group(0))

    # Pass 2 linear loudnorm mastering to exact -17.0 LUFS / -2.0 dBTP
    master_wav = tmp_dir / "audio_master.wav"
    ln2 = (
        f"loudnorm=I=-17:TP=-2.0:LRA=7:linear=true:"
        f"measured_I={st1['input_i']}:measured_TP={st1['input_tp']}:"
        f"measured_LRA={st1['input_lra']}:measured_thresh={st1['input_thresh']}:"
        f"offset={st1['target_offset']}:print_format=json"
    )
    p2 = subprocess.run(
        [ffmpeg, "-y", "-i", str(faded_wav), "-af", ln2, "-ar", "48000", "-ac", "2",
         "-c:a", "pcm_s24le", str(master_wav)],
        check=True, capture_output=True, text=True
    )
    m2 = re.search(r"\{[^{}]*\"output_i\"[^{}]*\}", p2.stderr, re.DOTALL)
    st2 = json.loads(m2.group(0)) if m2 else {}
    return master_wav, {
        "source": audio_source,
        "output_i": str(st2.get("output_i", "-17.0")),
        "output_tp": str(st2.get("output_tp", "-2.0")),
        "output_lra": str(st2.get("output_lra", "")),
    }


# ---------------------------------------------------------------------------
# Main Build Entrypoint
# ---------------------------------------------------------------------------
def main() -> int:
    parser = argparse.ArgumentParser(description="Build Majestic Upscaler YouTube showcase video (1080p60).")
    parser.add_argument("--repo-root", type=str, default=str(Path(__file__).resolve().parent.parent))
    parser.add_argument("--captures-dir", type=str, default=None)
    parser.add_argument("--out", type=str, default=None)
    parser.add_argument("--ffmpeg", type=str, default=None)
    parser.add_argument("--preview-dir", type=str, default=None,
                        help="Optional folder to save 6 verification keyframes (PNG) during render.")
    parser.add_argument("--preview-only", action="store_true",
                        help="Only render the 6 verification keyframes (fast visual check, skips MP4 encode).")
    args = parser.parse_args()

    repo_root = Path(args.repo_root).resolve()
    out_mp4 = Path(args.out).resolve() if args.out else (repo_root / "out" / "demo" / "Majestic_Upscaler_Showcase.mp4")
    out_mp4.parent.mkdir(parents=True, exist_ok=True)

    ffmpeg = find_ffmpeg(args.ffmpeg)
    version = read_project_version(repo_root)
    captures_root = discover_captures_root(repo_root, args.captures_dir)

    print(f"[Majestic Studio] Building showcase for Majestic Upscaler {version}", flush=True)
    print(f"  FFmpeg   : {ffmpeg}", flush=True)
    print(f"  Captures : {captures_root if captures_root else 'fallback docs/assets'}", flush=True)
    print(f"  Output   : {out_mp4}", flush=True)

    renderer = ShowcaseRenderer(version, captures_root, repo_root)
    for item in renderer.used_captures:
        print(f"  Dump used: {item}", flush=True)

    preview_dir = Path(args.preview_dir) if args.preview_dir else None
    if preview_dir:
        preview_dir.mkdir(parents=True, exist_ok=True)
    preview_frames = {int(round(sec * FPS)): f"keyframe_{sec:04.1f}s.png" for sec in (2.5, 10.5, 18.0, 24.5, 31.0, 40.0)}

    if args.preview_only:
        if not preview_dir:
            raise ValueError("--preview-only requires --preview-dir")
        for f_idx, fname in sorted(preview_frames.items()):
            img = renderer.render_frame(f_idx / float(FPS))
            img.save(preview_dir / fname)
            print(f"  saved preview: {preview_dir / fname}", flush=True)
        return 0

    with tempfile.TemporaryDirectory(prefix="majestic_showcase_") as tmp:
        tmp_dir = Path(tmp)
        print("[Majestic Studio] Mastering dark-ambient audio (-17 LUFS / -2.0 dBTP)...", flush=True)
        master_wav, audio_info = prepare_mastered_audio(ffmpeg, out_mp4.parent, tmp_dir)
        print(f"  Audio source: {audio_info['source']}", flush=True)
        print(f"  Mastered    : {audio_info['output_i']} LUFS | TP {audio_info['output_tp']} dBTP | LRA {audio_info['output_lra']} LU", flush=True)

        cmd = [
            ffmpeg, "-y", "-hide_banner", "-loglevel", "warning",
            "-f", "rawvideo", "-vcodec", "rawvideo",
            "-s", f"{WIDTH}x{HEIGHT}", "-pix_fmt", "rgb24", "-r", str(FPS),
            "-i", "-",
            "-i", str(master_wav),
            "-map", "0:v:0", "-map", "1:a:0",
            "-c:v", "libx264", "-preset", "medium", "-crf", "17",
            "-profile:v", "high", "-level", "4.2", "-pix_fmt", "yuv420p",
            "-color_primaries", "bt709", "-color_trc", "bt709", "-colorspace", "bt709",
            "-c:a", "aac", "-b:a", "192k", "-ar", "48000", "-ac", "2",
            "-movflags", "+faststart",
            "-shortest",
            str(out_mp4),
        ]

        print(f"[Majestic Studio] Rendering {TOTAL_FRAMES} frames ({DURATION:.1f}s @ {FPS} fps)...", flush=True)
        ff_log = tmp_dir / "ffmpeg_encode.log"
        with open(ff_log, "wb") as err_f:
            proc = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, stderr=err_f)
            assert proc.stdin is not None
            try:
                for f in range(TOTAL_FRAMES):
                    t = f / float(FPS)
                    img = renderer.render_frame(t)
                    if preview_dir and f in preview_frames:
                        img.save(preview_dir / preview_frames[f])
                    proc.stdin.write(img.tobytes())
                    if (f + 1) % 300 == 0 or (f + 1) == TOTAL_FRAMES:
                        pct = 100.0 * (f + 1) / TOTAL_FRAMES
                        print(f"  progress: {f + 1:4d}/{TOTAL_FRAMES} ({pct:5.1f}%)", flush=True)
                proc.stdin.close()
            except Exception:
                proc.kill()
                raise
            ret = proc.wait()
        if ret != 0:
            stderr_out = ff_log.read_text(encoding="utf-8", errors="ignore")
            raise RuntimeError(f"FFmpeg failed with exit code {ret}:\n{stderr_out[-1200:]}")

    # Final loudnorm measurement directly on the encoded MP4 AAC audio stream
    p_chk = subprocess.run(
        [ffmpeg, "-i", str(out_mp4), "-af", "loudnorm=I=-17:TP=-2.0:LRA=7:print_format=json", "-f", "null", "-"],
        check=True, capture_output=True, text=True
    )
    m_chk = re.search(r"\{[^{}]*\"input_i\"[^{}]*\}", p_chk.stderr, re.DOTALL)
    if m_chk:
        fin = json.loads(m_chk.group(0))
        print(f"[Majestic Studio] Final MP4 audio check: {fin['input_i']} LUFS | True Peak {fin['input_tp']} dBTP | LRA {fin['input_lra']} LU")

    size_mb = out_mp4.stat().st_size / (1024.0 * 1024.0)
    print(f"[Majestic Studio] DONE -> {out_mp4} ({size_mb:.2f} MB)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
