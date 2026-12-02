#!/usr/bin/env python3
"""
Majestic Upscaler — Official YouTube Showcase Video Generator (1920x1080, 60 fps, H.264 + AAC 192 kbps).

Features:
- Uses genuine HUD-free raw GTA V Legacy D3D11 HDR/Depth/MotionVectors captures (MJFR .bin)
  when available (with clean fallback to docs/assets/ PNG plates).
- Smooth studio animations with easeOutCubic / easeInOutSine curves, continuous living
  dark-studio backgrounds (slow Ken Burns 1.00 -> 1.04 + drifting ambient neon glows),
  0.5 s exposure-dipped crossfades between every scene and comparison clip, animated
  pipeline data-flow pulse, silky swipe + animated 2.8x Nearest-Neighbor loupe with
  progressive connector line & breathing callout box, sequential card shimmer, and glossy
  traveling rim highlight on the finale CTA.
- Real atmospheric ambient soundtrack (priority: out/demo/custom_bgm.mp3/.wav, then
  out/demo/bgm_scott_buckley_meanwhile.mp3 — verified via ffprobe; never falls back to a synth),
  mastered with FFmpeg two-pass loudnorm to -16 LUFS / -1.5 dBTP (fade-in 1.5 s, fade-out 2.5 s).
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
import tempfile
from pathlib import Path
from typing import Dict, List, Optional, Tuple

import numpy as np
from PIL import Image, ImageChops, ImageDraw, ImageEnhance, ImageFilter, ImageFont

# ---------------------------------------------------------------------------
# Video & Brand Constants
# ---------------------------------------------------------------------------
WIDTH = 1920
HEIGHT = 1080
FPS = 60
DURATION = 41.0
TOTAL_FRAMES = int(round(DURATION * FPS))
XFADE = 0.50

# Default melodic window inside Scott Buckley's 'Meanwhile' (skips quiet intro)
DEFAULT_BGM_FILE = "bgm_scott_buckley_meanwhile.mp3"
DEFAULT_BGM_START_SEC = 13.0

# Majestic Studio Palette
COL_BG = (14, 16, 21)              # #0E1015
COL_CARD = (20, 24, 34)            # #141822
COL_CARD_DARK = (16, 19, 27)
COL_BORDER = (38, 45, 63)          # #262D3F
COL_ACCENT = (255, 30, 86)         # #FF1E56
COL_ACCENT_SOFT = (255, 133, 166)  # #FF85A6
COL_EMERALD = (26, 206, 134)       # #1ACE86
COL_CYAN = (56, 189, 248)          # #38BDF8
COL_AMBER = (245, 158, 11)         # #F59E0B
COL_TEXT = (244, 246, 250)         # #F4F6FA
COL_TEXT_DIM = (154, 161, 178)     # #9AA1B2
COL_TEXT_MUTED = (108, 117, 138)


# ---------------------------------------------------------------------------
# Easing & Utility Helpers
# ---------------------------------------------------------------------------
def clamp01(x: float) -> float:
    return 0.0 if x < 0.0 else (1.0 if x > 1.0 else x)


def ease_out_cubic(x: float) -> float:
    t = clamp01(x)
    return 1.0 - (1.0 - t) ** 3


def ease_in_out_sine(x: float) -> float:
    t = clamp01(x)
    return 0.5 - 0.5 * math.cos(math.pi * t)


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


def find_ffmpeg_pair(explicit: Optional[str] = None) -> Tuple[str, str]:
    ffmpeg: Optional[str] = None
    if explicit and Path(explicit).exists():
        ffmpeg = explicit
    else:
        ffmpeg = shutil.which("ffmpeg")
        if not ffmpeg:
            candidates = [
                os.path.expandvars(r"%LOCALAPPDATA%\Microsoft\WinGet\Packages\**\ffmpeg.exe"),
                r"C:\ffmpeg\**\ffmpeg.exe",
                r"C:\Program Files\**\ffmpeg.exe",
                r"C:\ProgramData\**\ffmpeg.exe",
            ]
            for pattern in candidates:
                hits = glob.glob(pattern, recursive=True)
                if hits:
                    ffmpeg = hits[0]
                    break
    if not ffmpeg:
        raise FileNotFoundError(
            "ffmpeg.exe not found on PATH or standard install locations. "
            "Install FFmpeg (e.g. `winget install Gyan.FFmpeg`) or pass --ffmpeg."
        )
    ff_path = Path(ffmpeg)
    ffprobe_sib = ff_path.with_name("ffprobe.exe" if ff_path.suffix.lower() == ".exe" else "ffprobe")
    ffprobe = str(ffprobe_sib) if ffprobe_sib.exists() else (shutil.which("ffprobe") or "")
    if not ffprobe:
        raise FileNotFoundError("ffprobe not found alongside ffmpeg or on PATH.")
    return str(ff_path), ffprobe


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


def load_mjfr_raw(path: Path) -> Tuple[int, int, int, int, bytes]:
    data = path.read_bytes()
    magic, w, h, fmt, bpp = struct.unpack_from("<4s4I", data, 0)
    if magic != b"MJFR":
        raise ValueError(f"Not an MJFR dump: {path} (magic={magic!r})")
    return w, h, fmt, bpp, data[32:]


def aces_tonemap_to_srgb(rgb_hdr: np.ndarray, exposure: float) -> Image.Image:
    x = np.maximum(rgb_hdr.astype(np.float32) * float(exposure), 0.0)
    mapped = (x * (2.51 * x + 0.03)) / (x * (2.43 * x + 0.59) + 0.14)
    mapped = np.clip(mapped, 0.0, 1.0)
    srgb = np.where(mapped <= 0.0031308, mapped * 12.92, 1.055 * np.power(mapped, 1.0 / 2.4) - 0.055)
    return Image.fromarray(np.clip(srgb * 255.0 + 0.5, 0, 255).astype(np.uint8), mode="RGB")


def decode_color_mjfr(path: Path, exposure: float) -> Image.Image:
    w, h, _fmt, bpp, payload = load_mjfr_raw(path)
    if bpp == 8:
        arr = np.frombuffer(payload, dtype=np.float16).reshape(h, w, 4)[..., :3]
        return aces_tonemap_to_srgb(arr, exposure)
    if bpp == 4:
        arr = np.frombuffer(payload, dtype=np.uint8).reshape(h, w, 4)[..., :3]
        return Image.fromarray(arr, mode="RGB")
    raise ValueError(f"Unsupported color bpp={bpp} in {path}")


def visualize_depth_mjfr(path: Path) -> Image.Image:
    """Convert Reversed-Z float32 depth buffer into a high-contrast studio cyan/obsidian map."""
    w, h, _fmt, _bpp, payload = load_mjfr_raw(path)
    d = np.frombuffer(payload, dtype=np.float32).reshape(h, w)
    d = np.nan_to_num(d, nan=0.0, posinf=0.0, neginf=0.0)
    d = np.clip(d, 0.0, 1.0)
    nz = d[d > 1e-6]
    hi = float(np.percentile(nz, 99.5)) if nz.size > 0 else 0.05
    hi = max(hi, 1e-4)
    v = np.log1p(d * (140.0 / hi)) / math.log1p(140.0)
    v = np.clip(v, 0.0, 1.0) ** 0.85

    r = (10.0 + 28.0 * v + 145.0 * (v ** 3.2))
    g = (14.0 + 145.0 * (v ** 1.15) + 92.0 * (v ** 2.6))
    b = (22.0 + 185.0 * (v ** 0.85) + 46.0 * (v ** 2.2))
    rgb = np.stack([r, g, b], axis=-1)
    return Image.fromarray(np.clip(rgb, 0, 255).astype(np.uint8), mode="RGB")


def visualize_mv_mjfr(path: Path) -> Image.Image:
    """Convert float16 RG Motion Vectors into vivid studio directional flow visualization."""
    w, h, _fmt, _bpp, payload = load_mjfr_raw(path)
    mv = np.frombuffer(payload, dtype=np.float16).reshape(h, w, 2).astype(np.float32)
    mv = np.nan_to_num(mv, nan=0.0, posinf=0.0, neginf=0.0)
    u, v = mv[..., 0], mv[..., 1]
    mag = np.hypot(u, v)
    p96 = float(np.percentile(mag, 96)) if mag.size > 0 else 10.0
    scale = max(p96, 4.0)
    val = np.log1p(mag * (6.0 / scale)) / math.log1p(6.0)
    val = np.clip(val, 0.0, 1.0) ** 0.82

    ang = (np.arctan2(v, u) + math.pi) / (2.0 * math.pi)
    h6 = ang * 6.0
    i = np.floor(h6).astype(np.int32) % 6
    f = h6 - np.floor(h6)
    s = np.clip(0.30 + 0.70 * val, 0.0, 1.0)
    q = 1.0 - s * f
    t = 1.0 - s * (1.0 - f)
    p = 1.0 - s
    r = np.choose(i, [np.ones_like(f), q, p, p, t, np.ones_like(f)])
    g = np.choose(i, [t, np.ones_like(f), np.ones_like(f), q, p, p])
    b = np.choose(i, [p, p, t, np.ones_like(f), np.ones_like(f), q])

    bright = 0.08 + 0.92 * val
    rgb = np.stack([r * bright * 255.0, g * bright * 255.0, b * bright * 255.0], axis=-1)
    rgb = rgb * 0.92 + np.array([12.0, 15.0, 22.0], dtype=np.float32) * 0.08
    return Image.fromarray(np.clip(rgb, 0, 255).astype(np.uint8), mode="RGB")


def crop_16x9(img: Image.Image, target_w: int = WIDTH, target_h: int = HEIGHT, y_bias: float = 0.55) -> Image.Image:
    w, h = img.size
    desired_h = int(round(w * (target_h / float(target_w))))
    if desired_h < h:
        top = int(round((h - desired_h) * clamp01(y_bias)))
        top = max(0, min(h - desired_h, top))
        img = img.crop((0, top, w, top + desired_h))
    elif desired_h > h:
        desired_w = int(round(h * (target_w / float(target_h))))
        left = max(0, (w - desired_w) // 2)
        img = img.crop((left, 0, left + desired_w, h))
    if img.size != (target_w, target_h):
        img = img.resize((target_w, target_h), Image.Resampling.LANCZOS)
    return img


def discover_captures_root(repo_root: Path, explicit: Optional[str]) -> Optional[Path]:
    candidates: List[Path] = []
    if explicit:
        candidates.append(Path(explicit))
    candidates.extend([
        repo_root / "captures",
        repo_root.parent / "captures",
        repo_root / "dumps",
        repo_root.parent / "dumps",
    ])
    for c in candidates:
        if c.exists() and (c / "cap_20261128_224230").exists():
            return c
    return None


def load_capture_set(captures_root: Path, folder: str, frame_idx: int = 3) -> Dict[str, object]:
    d = captures_root / folder
    meta = load_meta(d / f"frame_{frame_idx}_meta.txt")
    exp = float(meta.get("exposure_r", "4.8"))
    if not (0.2 <= exp <= 25.0):
        exp = 4.8
    in_img = decode_color_mjfr(d / f"frame_{frame_idx}_input_color.bin", exp)
    out_img = decode_color_mjfr(d / f"frame_{frame_idx}_output_color.bin", exp)
    depth_img = visualize_depth_mjfr(d / f"frame_{frame_idx}_depth.bin")
    mv_img = visualize_mv_mjfr(d / f"frame_{frame_idx}_mv.bin")
    return {
        "folder": folder,
        "path": str(d),
        "meta": meta,
        "exposure": exp,
        "input_raw": in_img,
        "output_dlss": out_img,
        "depth_vis": depth_img,
        "mv_vis": mv_img,
        "in_size": in_img.size,
        "out_size": out_img.size,
    }


# ---------------------------------------------------------------------------
# Studio Graphics & Living Background Primitives
# ---------------------------------------------------------------------------
def make_studio_base_plate(backdrop: Optional[Image.Image] = None,
                           backdrop_alpha: float = 0.0,
                           overscan: float = 1.06) -> Image.Image:
    """Create slightly oversized obsidian architectural grid canvas for silky Ken Burns zoom."""
    ow = int(round(WIDTH * overscan))
    oh = int(round(HEIGHT * overscan))
    yy, xx = np.mgrid[0:oh, 0:ow].astype(np.float32)
    base = np.zeros((oh, ow, 3), dtype=np.float32)
    base[..., 0] = COL_BG[0]
    base[..., 1] = COL_BG[1]
    base[..., 2] = COL_BG[2]

    if backdrop is not None and backdrop_alpha > 0.0:
        bg_big = backdrop.convert("RGB").resize((ow, oh), Image.Resampling.LANCZOS)
        bg_np = np.asarray(bg_big, dtype=np.float32)
        base = base * (1.0 - backdrop_alpha) + bg_np * backdrop_alpha

    # Subtle architectural grid (64 px spacing)
    grid = ((xx.astype(np.int32) % 64 == 0) | (yy.astype(np.int32) % 64 == 0)).astype(np.float32) * 5.2
    base += grid[..., None]

    # Cinematic radial vignette
    vx = (xx - ow * 0.5) / (ow * 0.54)
    vy = (yy - oh * 0.5) / (oh * 0.54)
    vig = np.clip(1.0 - 0.40 * (vx * vx + vy * vy), 0.52, 1.0)
    base *= vig[..., None]
    return Image.fromarray(np.clip(base, 0, 255).astype(np.uint8), mode="RGB")


def make_radial_glow_orb(size: int, color: Tuple[int, int, int], max_alpha: float = 0.22) -> Image.Image:
    """Pre-render a silky Gaussian radial neon glow orb for continuous background drift."""
    yy, xx = np.mgrid[0:size, 0:size].astype(np.float32)
    r2 = ((xx - size * 0.5) / (size * 0.34)) ** 2 + ((yy - size * 0.5) / (size * 0.34)) ** 2
    g = np.exp(-r2 * 1.8) * max_alpha
    arr = np.zeros((size, size, 4), dtype=np.uint8)
    arr[..., 0] = color[0]
    arr[..., 1] = color[1]
    arr[..., 2] = color[2]
    arr[..., 3] = np.clip(g * 255.0, 0, 255).astype(np.uint8)
    return Image.fromarray(arr, mode="RGBA")


def ken_burns_crop(img: Image.Image, progress: float, zoom_end: float = 1.04,
                   pan_x: float = 0.0, pan_y: float = 0.0) -> Image.Image:
    """Subtle smooth Ken Burns zoom (1.00 -> zoom_end) with optional gentle drift."""
    w, h = img.size
    # If overscanned plate, baseline already encompasses target aspect
    scale = 1.0 + (zoom_end - 1.0) * clamp01(progress)
    cw = w / scale
    ch = h / scale
    cx = w * 0.5 + pan_x * (progress - 0.5)
    cy = h * 0.5 + pan_y * (progress - 0.5)
    x0 = max(0.0, min(w - cw, cx - cw * 0.5))
    y0 = max(0.0, min(h - ch, cy - ch * 0.5))
    return img.resize((WIDTH, HEIGHT), Image.Resampling.BILINEAR, box=(x0, y0, x0 + cw, y0 + ch))


def crossfade_with_dip(a: Image.Image, b: Image.Image, u: float, dip_strength: float = 0.14) -> Image.Image:
    """Velvety crossfade with easeInOutSine curve and gentle cinema exposure dip."""
    alpha = ease_in_out_sine(u)
    blended = Image.blend(a, b, alpha)
    dip = 1.0 - dip_strength * math.sin(math.pi * clamp01(u))
    if dip < 0.998:
        blended = ImageEnhance.Brightness(blended).enhance(dip)
    return blended


def draw_rounded_card(draw: ImageDraw.ImageDraw, box: Tuple[int, int, int, int],
                      radius: int = 16, fill=(20, 24, 34, 232),
                      outline=(42, 50, 68, 220), outline_w: int = 1,
                      width: Optional[int] = None) -> None:
    w = width if width is not None else outline_w
    draw.rounded_rectangle(box, radius=radius, fill=fill, outline=outline, width=w)


def draw_pill(draw: ImageDraw.ImageDraw, x: int, y: int, text: str, font: ImageFont.FreeTypeFont,
              accent: Tuple[int, int, int], fill_alpha: int = 44, text_col=None,
              pad_x: int = 16, pad_y: int = 7, dot: bool = True) -> int:
    bbox = draw.textbbox((0, 0), text, font=font)
    tw = bbox[2] - bbox[0]
    th = bbox[3] - bbox[1]
    dot_extra = 16 if dot else 0
    w = pad_x * 2 + dot_extra + tw
    h = pad_y * 2 + th + 4
    r = h // 2
    draw.rounded_rectangle((x, y, x + w, y + h), radius=r,
                           fill=(accent[0], accent[1], accent[2], fill_alpha),
                           outline=(accent[0], accent[1], accent[2], 175), width=1)
    tx = x + pad_x
    if dot:
        cy = y + h // 2
        draw.ellipse((x + pad_x, cy - 4, x + pad_x + 8, cy + 4), fill=(*accent, 255))
        tx += dot_extra
    tc = text_col if text_col is not None else (*COL_TEXT, 255)
    draw.text((tx, y + pad_y - bbox[1] + 2), text, font=font, fill=tc)
    return w


def make_single_pill_sprite(text: str, font: ImageFont.FreeTypeFont,
                            accent: Tuple[int, int, int], fill_alpha: int = 42,
                            pad_x: int = 16, pad_y: int = 7, dot: bool = True) -> Image.Image:
    dummy = ImageDraw.Draw(Image.new("RGBA", (10, 10)))
    bb = dummy.textbbox((0, 0), text, font=font)
    w = pad_x * 2 + (16 if dot else 0) + (bb[2] - bb[0]) + 4
    h = pad_y * 2 + (bb[3] - bb[1]) + 8
    spr = Image.new("RGBA", (w, h), (0, 0, 0, 0))
    d = ImageDraw.Draw(spr)
    draw_pill(d, 2, 2, text, font, accent, fill_alpha=fill_alpha, pad_x=pad_x, pad_y=pad_y, dot=dot)
    return spr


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


def paste_scaled_sprite(canvas: Image.Image, sprite: Image.Image,
                        center_x: int, center_y: int, scale: float, alpha: float) -> None:
    """Paste an RGBA sprite scaled around (center_x, center_y) with smooth alpha."""
    if alpha <= 0.004 or scale <= 0.05:
        return
    if abs(scale - 1.0) < 0.002:
        spr = sprite
    else:
        nw = max(2, int(round(sprite.width * scale)))
        nh = max(2, int(round(sprite.height * scale)))
        spr = sprite.resize((nw, nh), Image.Resampling.BILINEAR)
    px = int(round(center_x - spr.width * 0.5))
    py = int(round(center_y - spr.height * 0.5))
    paste_alpha_scaled(canvas, spr, (px, py), alpha)


def apply_diagonal_shimmer(canvas: Image.Image, mask_l: Image.Image,
                           pos: Tuple[int, int], sweep_u: float,
                           tint: Tuple[int, int, int] = (255, 255, 255),
                           peak_alpha: float = 0.24, band_width: float = 0.22) -> None:
    """Render a sleek diagonal specular light sweep clipped cleanly to mask_l."""
    if sweep_u <= -0.35 or sweep_u >= 1.35:
        return
    w, h = mask_l.size
    # Compute shimmer band at 1/4 resolution for silky speed, then upscale cleanly
    sw, sh = max(16, w // 4), max(16, h // 4)
    yy, xx = np.mgrid[0:sh, 0:sw].astype(np.float32)
    xn = xx / float(sw)
    yn = yy / float(sh)
    diag = xn * 0.82 + yn * 0.28 - 0.14
    dist = (diag - sweep_u) / max(band_width, 0.05)
    inten = np.exp(-dist * dist * 3.5) * peak_alpha
    alpha_small = Image.fromarray(np.clip(inten * 255.0, 0, 255).astype(np.uint8), mode="L")
    alpha_full = alpha_small.resize((w, h), Image.Resampling.BILINEAR)
    clipped = ImageChops.multiply(alpha_full, mask_l)
    sheen = Image.new("RGBA", (w, h), (*tint, 255))
    sheen.putalpha(clipped)
    canvas.paste(sheen, pos, sheen)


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

    d.rounded_rectangle((10, 11, 10 + box_w, 11 + box_h), radius=14, fill=(0, 0, 0, 110))
    d.rounded_rectangle((8, 8, 8 + box_w, 8 + box_h), radius=14,
                        fill=(14, 16, 21, 212), outline=(48, 56, 76, 195), width=1)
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
    draw.rounded_rectangle((cx - 26, cy - 26, cx + 26, cy + 26), radius=12,
                           fill=(accent[0], accent[1], accent[2], 34),
                           outline=(accent[0], accent[1], accent[2], 145), width=1)
    col = (*accent, 255)
    if kind == "gpu":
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
# Precomputed Scene Renderers (Zero Frozen Frames)
# ---------------------------------------------------------------------------
class ShowcaseRenderer:
    def __init__(self, version: str, captures_root: Optional[Path], repo_root: Path) -> None:
        self.version = version
        self.fonts = Fonts()
        self.used_captures: List[str] = []

        if captures_root is not None:
            self.cap_dlaa = load_capture_set(captures_root, "cap_20261128_224230", frame_idx=3)
            self.cap_hwy = load_capture_set(captures_root, "cap_20261128_224304", frame_idx=3)
            self.cap_up = load_capture_set(captures_root, "cap_20261128_224522", frame_idx=3)
            self.used_captures = [
                f"{captures_root / 'cap_20261128_224230'} (1920x1200 Native DLAA, input_color + output_color)",
                f"{captures_root / 'cap_20261128_224304'} (1920x1200 Highway DLAA, HDR Color + Reversed-Z Depth + 3D Motion Vectors + Output)",
                f"{captures_root / 'cap_20261128_224522'} (1600x1000 -> 1920x1200 0.833x DLSS Upscaling Highway, input_color + output_color)",
            ]
            hero_src = crop_16x9(self.cap_dlaa["output_dlss"], y_bias=0.72)  # type: ignore[arg-type]
            self.s1_bg_base = hero_src.filter(ImageFilter.GaussianBlur(radius=14))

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

            self.s3a_before = crop_16x9(self.cap_dlaa["input_raw"], y_bias=0.80)   # type: ignore[arg-type]
            self.s3a_after = crop_16x9(self.cap_dlaa["output_dlss"], y_bias=0.80)  # type: ignore[arg-type]
            # True 2.8x Nearest-Neighbor crop (120x85 -> 336x238): front wheel glowing LED spokes & fender arch
            self.s3a_crop = (1125, 760, 1245, 845)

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
            self.s3a_crop = (760, 420, 880, 505)
            self.s3b_before = crop_16x9(p_hwy)
            self.s3b_after = crop_16x9(p_hwy)
            self.s3b_crop = (840, 440, 960, 525)
            s4_src = hero_src.filter(ImageFilter.GaussianBlur(radius=22))

        # Overscanned living dark-studio plates + drifting neon glow orbs
        self.s2_plate = make_studio_base_plate(None, 0.0, overscan=1.06)
        self.s4_plate = make_studio_base_plate(s4_src, 0.14, overscan=1.06)
        self.s5_plate = make_studio_base_plate(None, 0.0, overscan=1.06)

        self.orb_crimson = make_radial_glow_orb(960, COL_ACCENT, max_alpha=0.17)
        self.orb_cyan = make_radial_glow_orb(960, COL_CYAN, max_alpha=0.15)
        self.orb_emerald = make_radial_glow_orb(960, COL_EMERALD, max_alpha=0.15)

        self._build_scene1_sprites()
        self._build_scene2_sprites()
        self._build_scene3_sprites()
        self._build_scene4_sprites()
        self._build_scene5_sprites()
        self._build_subtitles()

    def _render_living_studio_bg(self, plate: Image.Image, lt: float, dur: float,
                                 orb_a: Image.Image, orb_b: Image.Image,
                                 phase: float = 0.0) -> Image.Image:
        """Living dark-studio background: smooth Ken Burns 1.00 -> 1.04 + softly drifting glows."""
        prog = clamp01(lt / max(dur, 0.1))
        frame = ken_burns_crop(plate, prog, zoom_end=1.04, pan_x=22.0, pan_y=-12.0)
        # Smooth continuous orbital glow drift
        ax = int(round(WIDTH * 0.18 + 140.0 * math.sin(lt * 0.42 + phase) - orb_a.width * 0.5))
        ay = int(round(HEIGHT * 0.24 + 85.0 * math.cos(lt * 0.35 + phase) - orb_a.height * 0.5))
        bx = int(round(WIDTH * 0.82 + 130.0 * math.cos(lt * 0.38 + phase + 1.2) - orb_b.width * 0.5))
        by = int(round(HEIGHT * 0.78 + 80.0 * math.sin(lt * 0.44 + phase + 0.7) - orb_b.height * 0.5))
        frame.paste(orb_a, (ax, ay), orb_a)
        frame.paste(orb_b, (bx, by), orb_b)
        return frame

    def _build_scene1_sprites(self) -> None:
        yy, xx = np.mgrid[0:HEIGHT, 0:WIDTH].astype(np.float32)
        d_c = ((xx - WIDTH * 0.5) / (WIDTH * 0.46)) ** 2 + ((yy - HEIGHT * 0.46) / (HEIGHT * 0.48)) ** 2
        glow = np.exp(-d_c * 2.0)
        ov = np.zeros((HEIGHT, WIDTH, 4), dtype=np.uint8)
        ov[..., 0] = np.clip(14 + glow * 34, 0, 255).astype(np.uint8)
        ov[..., 1] = np.clip(16 + glow * 8, 0, 255).astype(np.uint8)
        ov[..., 2] = np.clip(21 + glow * 16, 0, 255).astype(np.uint8)
        ov[..., 3] = np.clip(210 - glow * 30, 168, 226).astype(np.uint8)
        self.s1_dark_overlay = Image.fromarray(ov, mode="RGBA")

        # 1) Top version badge sprite
        self.s1_badge = make_single_pill_sprite(
            f"{self.version}  •  ReShade 6 Add-on  •  DirectX 11",
            self.fonts.get("semibold", 22), COL_ACCENT, fill_alpha=46, dot=True
        )

        # 2) Hero wordmark sprite + exact alpha mask for traveling glossy sheen
        f_hero = self.fonts.get("black", 104)
        t1, t2 = "MAJESTIC", " UPSCALER"
        dummy = ImageDraw.Draw(Image.new("RGBA", (10, 10)))
        b1 = dummy.textbbox((0, 0), t1, font=f_hero)
        b2 = dummy.textbbox((0, 0), t2, font=f_hero)
        w1, w2 = b1[2] - b1[0], b2[2] - b2[0]
        hw = w1 + w2 + 24
        hh = max(b1[3] - b1[1], b2[3] - b2[1]) + 42
        self.s1_wordmark = Image.new("RGBA", (hw, hh), (0, 0, 0, 0))
        dw = ImageDraw.Draw(self.s1_wordmark)
        dw.text((15, 10), t1, font=f_hero, fill=(0, 0, 0, 140))
        dw.text((15 + w1, 10), t2, font=f_hero, fill=(0, 0, 0, 140))
        dw.text((12, 6), t1, font=f_hero, fill=(*COL_ACCENT, 255))
        dw.text((12 + w1, 6), t2, font=f_hero, fill=(*COL_TEXT, 255))

        # Clean glyph-only mask (without drop shadow) so light sweep hits letters sharply
        self.s1_wordmark_mask = Image.new("L", (hw, hh), 0)
        dm = ImageDraw.Draw(self.s1_wordmark_mask)
        dm.text((12, 6), t1, font=f_hero, fill=255)
        dm.text((12 + w1, 6), t2, font=f_hero, fill=255)

        # 3) Subtitle sprite
        f_sub = self.fonts.get("semibold", 32)
        sub_txt = "DLSS / DLAA / FSR 3.1 апскейлер для GTA V Legacy и Majestic RP"
        bs = dummy.textbbox((0, 0), sub_txt, font=f_sub)
        sw = (bs[2] - bs[0]) + 16
        sh = (bs[3] - bs[1]) + 20
        self.s1_subtitle = Image.new("RGBA", (sw, sh), (0, 0, 0, 0))
        ImageDraw.Draw(self.s1_subtitle).text((8, 6 - bs[1]), sub_txt, font=f_sub, fill=(*COL_TEXT_DIM, 255))

        # 4) Individual tech tag sprites for 0.12 s cascaded entrance
        f_tag = self.fonts.get("semibold", 22)
        tags_spec = [
            ("NVIDIA DLSS / DLAA", COL_EMERALD),
            ("AMD FSR 3.1", COL_ACCENT_SOFT),
            ("TAA", COL_CYAN),
            ("3D Motion Vectors", COL_AMBER),
        ]
        self.s1_tag_sprites = [make_single_pill_sprite(lbl, f_tag, col, fill_alpha=38, dot=True)
                               for lbl, col in tags_spec]

    def _build_scene2_sprites(self) -> None:
        self.s2_header = Image.new("RGBA", (WIDTH, 165), (0, 0, 0, 0))
        d = ImageDraw.Draw(self.s2_header)
        d.text((88, 36), "UNDER THE HOOD  •  DIRECTX 11 PIPELINE", font=self.fonts.get("bold", 20), fill=(*COL_ACCENT_SOFT, 255))
        d.text((88, 68), "Реальные буферы рендера GTA V Legacy", font=self.fonts.get("bold", 46), fill=(*COL_TEXT, 255))
        draw_pill(d, WIDTH - 445, 58, "RTX 4050 · 1920×1200 Raw Dump", self.fonts.get("semibold", 21), COL_CYAN, fill_alpha=38, dot=True)

        self.s2_card_w = 408
        self.s2_card_h = 435
        self.s2_cards: List[Image.Image] = []
        self.s2_card_accents: List[Tuple[int, int, int]] = []
        self.s2_card_mask = Image.new("L", (self.s2_card_w, self.s2_card_h), 0)
        ImageDraw.Draw(self.s2_card_mask).rounded_rectangle(
            (0, 0, self.s2_card_w - 1, self.s2_card_h - 1), radius=18, fill=255
        )

        f_ctitle = self.fonts.get("bold", 24)
        f_cfmt = self.fonts.get("semibold", 17)
        f_cdesc = self.fonts.get("regular", 19)

        for idx, (title, fmt_str, desc, accent, img) in enumerate(self.s2_buffers):
            self.s2_card_accents.append(accent)
            card = Image.new("RGBA", (self.s2_card_w, self.s2_card_h), (0, 0, 0, 0))
            dc = ImageDraw.Draw(card)
            draw_rounded_card(dc, (0, 0, self.s2_card_w - 1, self.s2_card_h - 1), radius=18,
                              fill=(20, 24, 34, 236), outline=(*accent, 110), outline_w=2)
            dc.rounded_rectangle((18, 0, self.s2_card_w - 18, 5), radius=2, fill=(*accent, 215))

            step_lbl = f"0{idx + 1}"
            dc.rounded_rectangle((20, 22, 62, 52), radius=8, fill=(accent[0], accent[1], accent[2], 46),
                                 outline=(*accent, 175), width=1)
            dc.text((31, 25), step_lbl, font=self.fonts.get("bold", 19), fill=(*accent, 255))
            dc.text((74, 21), title, font=f_ctitle, fill=(*COL_TEXT, 255))

            tw, th = 372, 210
            thumb = img.resize((tw, th), Image.Resampling.LANCZOS).convert("RGBA")
            mask = Image.new("L", (tw, th), 0)
            ImageDraw.Draw(mask).rounded_rectangle((0, 0, tw - 1, th - 1), radius=12, fill=255)
            card.paste(thumb, (18, 72), mask)
            dc.rounded_rectangle((18, 72, 18 + tw, 72 + th), radius=12, outline=(52, 62, 86, 200), width=1)

            draw_pill(dc, 18, 302, fmt_str, f_cfmt, accent, fill_alpha=34, pad_x=12, pad_y=5, dot=True)
            dc.text((20, 356), desc, font=f_cdesc, fill=(*COL_TEXT_DIM, 255))
            # Base track for animated progress pulse bar
            dc.rounded_rectangle((20, 404, self.s2_card_w - 20, 410), radius=3, fill=(32, 38, 54, 255))
            dc.rounded_rectangle((20, 404, 20 + int((self.s2_card_w - 40) * (0.30 + 0.22 * idx)), 410),
                                 radius=3, fill=(*accent, 140))
            self.s2_cards.append(card)

        # Individual bottom 3 backend cards for cascaded float-up entrance
        specs = [
            ("NVIDIA DLSS / DLAA", "Preset E / J / K  •  AdaptiveExp  •  HDR LED Guard  •  RCAS", COL_EMERALD),
            ("AMD FSR 3.1", "D3D11 → D3D12 Interop  •  Reactive Mask  •  Натив / Апскейл", COL_ACCENT_SOFT),
            ("TAA", "Встроенный без DLL  •  Catmull-Rom  •  Karis YCoCg", COL_CYAN),
        ]
        self.s2_bw = 556
        self.s2_bh = 112
        self.s2_backend_cards: List[Image.Image] = []
        self.s2_backend_cols: List[Tuple[int, int, int]] = []
        for t_head, t_body, col in specs:
            self.s2_backend_cols.append(col)
            bc = Image.new("RGBA", (self.s2_bw, self.s2_bh), (0, 0, 0, 0))
            db = ImageDraw.Draw(bc)
            draw_rounded_card(db, (0, 0, self.s2_bw - 1, self.s2_bh - 1), radius=14,
                              fill=(18, 22, 32, 232), outline=(42, 50, 68, 210), width=1)
            db.rounded_rectangle((2, 14, 7, self.s2_bh - 14), radius=3, fill=(*col, 255))
            db.text((22, 14), t_head, font=self.fonts.get("bold", 24), fill=(*col, 255))
            db.text((22, 55), t_body, font=self.fonts.get("regular", 18), fill=(*COL_TEXT_DIM, 255))
            self.s2_backend_cards.append(bc)

    def _make_loupe_panel(self, before: Image.Image, after: Image.Image,
                          crop_box: Tuple[int, int, int, int],
                          title: str, lbl_l: str, lbl_r: str) -> Image.Image:
        cw = crop_box[2] - crop_box[0]
        ch = crop_box[3] - crop_box[1]
        zoom = 2.8
        zw = min(int(round(cw * zoom)), 340)
        zh = min(int(round(ch * zoom)), 238)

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
                          fill=(14, 16, 22, 238), outline=(56, 66, 92, 235), width=2)
        d.text((pad, 11), title, font=self.fonts.get("bold", 19), fill=(*COL_TEXT, 255))
        f_z = self.fonts.get("semibold", 16)
        ztxt = "2.8× Nearest-Neighbor"
        zb = d.textbbox((0, 0), ztxt, font=f_z)
        d.text((pw - pad - (zb[2] - zb[0]), 14), ztxt, font=f_z, fill=(*COL_ACCENT_SOFT, 255))

        panel.paste(c_b.convert("RGBA"), (pad, header_h))
        panel.paste(c_a.convert("RGBA"), (pad + zw + gap, header_h))
        d.rectangle((pad, header_h, pad + zw, header_h + zh), outline=(*COL_ACCENT, 235), width=2)
        d.rectangle((pad + zw + gap, header_h, pad + zw * 2 + gap, header_h + zh), outline=(*COL_EMERALD, 235), width=2)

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

        scrim = np.zeros((HEIGHT, WIDTH, 4), dtype=np.uint8)
        scrim[..., 0] = 10
        scrim[..., 1] = 12
        scrim[..., 2] = 17
        top_h, bot_h = 135, 195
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
        self.s4_card_cols: List[Tuple[int, int, int]] = []
        self.s4_card_mask = Image.new("L", (self.s4_card_w, self.s4_card_h), 0)
        ImageDraw.Draw(self.s4_card_mask).rounded_rectangle(
            (0, 0, self.s4_card_w - 1, self.s4_card_h - 1), radius=20, fill=255
        )
        for title, tag, icon, col, body in cards_spec:
            self.s4_card_cols.append(col)
            c = Image.new("RGBA", (self.s4_card_w, self.s4_card_h), (0, 0, 0, 0))
            dc = ImageDraw.Draw(c)
            draw_rounded_card(dc, (0, 0, self.s4_card_w - 1, self.s4_card_h - 1), radius=20,
                              fill=(20, 24, 34, 236), outline=(44, 52, 74, 230), width=1)
            dc.rounded_rectangle((2, 24, 8, self.s4_card_h - 24), radius=3, fill=(*col, 255))
            draw_vector_icon(dc, 58, 66, icon, col)
            dc.text((104, 38), title, font=self.fonts.get("bold", 28), fill=(*COL_TEXT, 255))
            draw_pill(dc, self.s4_card_w - 196, 40, tag, self.fonts.get("semibold", 17), col,
                      fill_alpha=36, pad_x=12, pad_y=5, dot=True)
            dc.line((34, 114, self.s4_card_w - 34, 114), fill=(36, 43, 60, 200), width=1)
            y_b = 138
            for ln in body.split("\n"):
                dc.text((36, y_b), ln, font=self.fonts.get("regular", 23), fill=(*COL_TEXT_DIM, 255))
                y_b += 40
            self.s4_cards.append(c)

    def _build_scene5_sprites(self) -> None:
        # 1) Finale wordmark + subtitle sprite
        self.s5_brand = Image.new("RGBA", (WIDTH, 200), (0, 0, 0, 0))
        d = ImageDraw.Draw(self.s5_brand)
        f_w = self.fonts.get("black", 82)
        t1, t2 = "MAJESTIC", " UPSCALER"
        b1 = d.textbbox((0, 0), t1, font=f_w)
        b2 = d.textbbox((0, 0), t2, font=f_w)
        w1, w2 = b1[2] - b1[0], b2[2] - b2[0]
        x0 = (WIDTH - (w1 + w2)) // 2
        d.text((x0, 12), t1, font=f_w, fill=(*COL_ACCENT, 255))
        d.text((x0 + w1, 12), t2, font=f_w, fill=(*COL_TEXT, 255))
        f_sub = self.fonts.get("semibold", 28)
        stxt = f"{self.version}  •  DLSS / DLAA / FSR 3.1 / TAA для GTA V Legacy"
        bs = d.textbbox((0, 0), stxt, font=f_sub)
        d.text(((WIDTH - (bs[2] - bs[0])) // 2, 130), stxt, font=f_sub, fill=(*COL_TEXT_DIM, 255))

        # 2) Separate centered GitHub CTA button sprite + exact border & fill masks for animated rim sheen
        f_url = self.fonts.get("bold", 42)
        url_txt = "github.com/dxrk666/Majestic-Upscaler"
        dummy = ImageDraw.Draw(Image.new("RGBA", (10, 10)))
        bu = dummy.textbbox((0, 0), url_txt, font=f_url)
        uw = bu[2] - bu[0]
        self.s5_btn_w = uw + 128
        self.s5_btn_h = 98
        pad = 12
        bw_full, bh_full = self.s5_btn_w + pad * 2, self.s5_btn_h + pad * 2
        self.s5_cta = Image.new("RGBA", (bw_full, bh_full), (0, 0, 0, 0))
        dc = ImageDraw.Draw(self.s5_cta)
        dc.rounded_rectangle((pad - 4, pad - 4, pad + self.s5_btn_w + 4, pad + self.s5_btn_h + 4),
                             radius=24, fill=(COL_ACCENT[0], COL_ACCENT[1], COL_ACCENT[2], 32))
        dc.rounded_rectangle((pad, pad, pad + self.s5_btn_w, pad + self.s5_btn_h),
                             radius=20, fill=(22, 26, 38, 245), outline=(*COL_ACCENT, 225), width=2)
        gx, gy = pad + 46, pad + self.s5_btn_h // 2
        dc.ellipse((gx - 17, gy - 17, gx + 17, gy + 17), fill=(*COL_ACCENT, 255))
        dc.ellipse((gx - 9, gy - 9, gx + 9, gy + 9), fill=(22, 26, 38, 255))
        dc.ellipse((gx - 4, gy - 4, gx + 4, gy + 4), fill=(*COL_TEXT, 255))
        dc.text((pad + 84, pad + (self.s5_btn_h - (bu[3] - bu[1])) // 2 - bu[1] - 2), url_txt,
                font=f_url, fill=(*COL_TEXT, 255))

        # Precompute CTA interior mask & glowing border ring mask for silky orbiting contour shimmer
        self.s5_cta_fill_mask = Image.new("L", (bw_full, bh_full), 0)
        ImageDraw.Draw(self.s5_cta_fill_mask).rounded_rectangle(
            (pad, pad, pad + self.s5_btn_w, pad + self.s5_btn_h), radius=20, fill=255
        )
        rim = Image.new("L", (bw_full, bh_full), 0)
        ImageDraw.Draw(rim).rounded_rectangle(
            (pad, pad, pad + self.s5_btn_w, pad + self.s5_btn_h), radius=20, outline=255, width=4
        )
        self.s5_cta_rim_mask = np.asarray(rim.filter(ImageFilter.GaussianBlur(radius=1.2)), dtype=np.float32) / 255.0
        yy, xx = np.mgrid[0:bh_full, 0:bw_full].astype(np.float32)
        self.s5_cta_ang = np.arctan2((yy - bh_full * 0.5) * 3.2, xx - bw_full * 0.5)

        # 3) Secondary ecosystem pill: Majestic Doctor
        self.s5_eco = make_single_pill_sprite(
            "Проверка установки ReShade 6 и settings.xml  •  Majestic Doctor",
            self.fonts.get("semibold", 25), COL_EMERALD, fill_alpha=36, dot=True
        )

        # 4) Bottom official disclaimer (NO subtitle bar on Scene 5!)
        self.s5_disclaimer = Image.new("RGBA", (WIDTH, 110), (0, 0, 0, 0))
        dd = ImageDraw.Draw(self.s5_disclaimer)
        f_disc = self.fonts.get("regular", 19)
        line1 = "Неофициальный проект сообщества • Не связано с Majestic RP, Rockstar Games, Take-Two, alt:V, ReShade, NVIDIA или AMD"
        line2 = "Только визуальный рендеринг (ReShade 6 Add-on) • Предоставляется «как есть» (MIT License)"
        b_l1 = dd.textbbox((0, 0), line1, font=f_disc)
        b_l2 = dd.textbbox((0, 0), line2, font=f_disc)
        dd.line((WIDTH // 2 - 420, 12, WIDTH // 2 + 420, 12), fill=(62, 70, 92, 110), width=1)
        dd.text(((WIDTH - (b_l1[2] - b_l1[0])) // 2, 28), line1, font=f_disc, fill=(154, 161, 178, 198))
        dd.text(((WIDTH - (b_l2[2] - b_l2[0])) // 2, 58), line2, font=f_disc, fill=(154, 161, 178, 178))

    def _build_subtitles(self) -> None:
        # Scenes 1–4 ONLY (Scene 5 >= 35.0s intentionally has NO subtitle bar)
        schedule = [
            (0.45, 3.25, "Мыло, лесенки и просадки FPS в GTA V Legacy?"),
            (3.45, 6.30, "Majestic Upscaler — современный апскейлинг на базе ReShade 6"),
            (7.05, 10.75, "Работает напрямую с буферами рендера DirectX 11"),
            (11.00, 14.70, "Поддержка NVIDIA DLSS / DLAA, AMD FSR 3.1 и TAA"),
            (15.45, 20.65, "Реальные игровые кадры: чёткие контуры без мерцания и шлейфов"),
            (21.45, 26.65, "Чистое сглаживание и стабильный FPS в динамике"),
            (27.50, 31.15, "Только визуальный рендеринг через ReShade 6 D3D11 API"),
            (31.40, 34.70, "Автопроверка установки и настроек через Majestic Doctor"),
        ]
        self.subtitles = [(t0, t1, make_subtitle_sprite(txt, self.fonts)) for t0, t1, txt in schedule]

    # -----------------------------------------------------------------------
    # Per-Scene Frame Generators (All Continuous Motion, Zero Frozen Frames)
    # -----------------------------------------------------------------------
    def render_scene1(self, lt: float) -> Image.Image:
        # Continuous slow Ken Burns zoom 1.00 -> 1.04 + softly drifting ambient glows
        frame = ken_burns_crop(self.s1_bg_base, lt / 6.5, zoom_end=1.04, pan_x=18.0, pan_y=-10.0)
        frame.paste(self.s1_dark_overlay, (0, 0), self.s1_dark_overlay)
        gx1 = int(round(WIDTH * 0.24 + 120.0 * math.sin(lt * 0.45) - self.orb_crimson.width * 0.5))
        gy1 = int(round(HEIGHT * 0.30 + 60.0 * math.cos(lt * 0.38) - self.orb_crimson.height * 0.5))
        gx2 = int(round(WIDTH * 0.78 + 110.0 * math.cos(lt * 0.40) - self.orb_emerald.width * 0.5))
        gy2 = int(round(HEIGHT * 0.72 + 55.0 * math.sin(lt * 0.46) - self.orb_emerald.height * 0.5))
        frame.paste(self.orb_crimson, (gx1, gy1), self.orb_crimson)
        frame.paste(self.orb_emerald, (gx2, gy2), self.orb_emerald)

        # 1) Version badge cascade
        p_badge = ease_out_cubic((lt - 0.12) / 0.55)
        bx = (WIDTH - self.s1_badge.width) // 2
        by = 268 + int(round((1.0 - p_badge) * 18))
        paste_alpha_scaled(frame, self.s1_badge, (bx, by), p_badge)

        # 2) MAJESTIC UPSCALER wordmark + soft traveling specular highlight across letters
        p_title = ease_out_cubic((lt - 0.32) / 0.65)
        wx = (WIDTH - self.s1_wordmark.width) // 2
        wy = 338 + int(round((1.0 - p_title) * 22))
        paste_alpha_scaled(frame, self.s1_wordmark, (wx, wy), p_title)
        if p_title > 0.85:
            # Smooth specular sheen sweeping twice gently across the hero letters
            if 1.15 <= lt <= 3.15:
                u_s = ease_in_out_sine((lt - 1.15) / 2.00)
                apply_diagonal_shimmer(frame, self.s1_wordmark_mask, (wx, wy), -0.25 + 1.50 * u_s,
                                       tint=(255, 240, 245), peak_alpha=0.36, band_width=0.14)
            elif 4.00 <= lt <= 5.95:
                u_s = ease_in_out_sine((lt - 4.00) / 1.95)
                apply_diagonal_shimmer(frame, self.s1_wordmark_mask, (wx, wy), -0.25 + 1.50 * u_s,
                                       tint=(255, 235, 242), peak_alpha=0.28, band_width=0.15)

        # Crimson underline drawing symmetrically from center + subtle breathing width
        p_line = ease_out_cubic((lt - 0.62) / 0.65)
        if p_line > 0.01:
            breath = 1.0 + 0.03 * math.sin(lt * 1.9)
            half = int(round(290 * p_line * breath))
            d = ImageDraw.Draw(frame, "RGBA")
            y_l = 472 + int(round((1.0 - p_title) * 14))
            d.rounded_rectangle((WIDTH // 2 - half, y_l, WIDTH // 2 + half, y_l + 4),
                                radius=2, fill=(*COL_ACCENT, int(235 * p_line)))

        # 3) Subtitle cascade
        p_sub = ease_out_cubic((lt - 0.72) / 0.60)
        sx = (WIDTH - self.s1_subtitle.width) // 2
        sy = 502 + int(round((1.0 - p_sub) * 18))
        paste_alpha_scaled(frame, self.s1_subtitle, (sx, sy), p_sub)

        # 4) 4 Tech pills cascading individually (0.12 s stagger, 18 px float-up)
        gap = 18
        total_w = sum(sp.width for sp in self.s1_tag_sprites) + gap * (len(self.s1_tag_sprites) - 1)
        cx = (WIDTH - total_w) // 2
        for idx, sp in enumerate(self.s1_tag_sprites):
            p_tag = ease_out_cubic((lt - (1.02 + idx * 0.12)) / 0.52)
            # Subtle alive float after settling
            micro = math.sin(lt * 1.8 - idx * 0.85) * 1.8 * p_tag
            ty = 582 + int(round((1.0 - p_tag) * 18 + micro))
            paste_alpha_scaled(frame, sp, (cx, ty), p_tag)
            cx += sp.width + gap
        return frame

    def render_scene2(self, lt: float) -> Image.Image:
        frame = self._render_living_studio_bg(self.s2_plate, lt, 8.5, self.orb_crimson, self.orb_cyan, phase=0.4)
        p_h = ease_out_cubic(lt / 0.55)
        paste_alpha_scaled(frame, self.s2_header, (0, int(round((1.0 - p_h) * -14))), p_h)

        # 4 real DirectX 11 buffer cards staggered at 0.25 s with easeOutCubic
        gap = 38
        total_w = self.s2_card_w * 4 + gap * 3
        x_start = (WIDTH - total_w) // 2
        y_cards = 186
        d = ImageDraw.Draw(frame, "RGBA")

        # Continuous data-flow pipeline pulse wave across 01 -> 02 -> 03 -> 04 (starts right after cards settle)
        pulse_en = ease_out_cubic((lt - 1.45) / 0.65)
        wave_pos = ((lt - 1.45) * 1.38) % 4.6  # travels continuously from 0.0 -> 4.6

        for i, (card, accent) in enumerate(zip(self.s2_cards, self.s2_card_accents)):
            p = ease_out_cubic((lt - (0.20 + i * 0.25)) / 0.58)
            cx = x_start + i * (self.s2_card_w + gap)
            cy = y_cards + int(round((1.0 - p) * 26))
            paste_alpha_scaled(frame, card, (cx, cy), p)

            # Data-flow pulse intensity for card i (bell curve peaking when wave hits card i)
            dist = abs(wave_pos - float(i))
            hit = math.exp(-(dist * dist) * 3.0) * pulse_en * p
            if hit > 0.02:
                # Glowing illuminated card border & soft outer aura
                d.rounded_rectangle((cx - 3, cy - 3, cx + self.s2_card_w + 2, cy + self.s2_card_h + 2),
                                    radius=20, outline=(*accent, int(95 * hit)), width=4)
                d.rounded_rectangle((cx, cy, cx + self.s2_card_w - 1, cy + self.s2_card_h - 1),
                                    radius=18, outline=(*accent, int(235 * hit)), width=2)
                # Bright top bar boost
                d.rounded_rectangle((cx + 18, cy, cx + self.s2_card_w - 18, cy + 5),
                                    radius=2, fill=(*accent, int(255 * hit)))
                # Animated bottom progress bar surge
                bar_w = int(round((self.s2_card_w - 40) * clamp01(0.30 + 0.22 * i + 0.42 * hit)))
                d.rounded_rectangle((cx + 20, cy + 404, cx + 20 + bar_w, cy + 410),
                                    radius=3, fill=(*accent, int(255 * clamp01(0.55 + 0.45 * hit))))
                # Subtle bright traveling shimmer inside the highlighted card
                if dist < 0.75:
                    sh_u = 0.5 + (wave_pos - float(i)) * 0.9
                    apply_diagonal_shimmer(frame, self.s2_card_mask, (cx, cy), sh_u,
                                           tint=accent, peak_alpha=0.14 * hit, band_width=0.26)

            # Animated pipeline chevron arrows synced directly to wave crossing between card i and i+1
            if i < 3 and p > 0.45:
                ax = cx + self.s2_card_w + gap // 2
                ay = y_cards + 178
                arr_dist = abs(wave_pos - (float(i) + 0.5))
                arr_hit = math.exp(-(arr_dist * arr_dist) * 6.5) * pulse_en
                base_a = 0.35 + 0.65 * arr_hit
                a_col = (
                    int(COL_ACCENT_SOFT[0] + (255 - COL_ACCENT_SOFT[0]) * arr_hit * 0.5),
                    int(COL_ACCENT_SOFT[1] + (255 - COL_ACCENT_SOFT[1]) * arr_hit * 0.5),
                    int(COL_ACCENT_SOFT[2] + (255 - COL_ACCENT_SOFT[2]) * arr_hit * 0.5),
                    int(235 * p * base_a),
                )
                shift = int(round(3.0 * arr_hit))
                d.line([(ax - 7 + shift, ay - 12), (ax + 5 + shift, ay), (ax - 7 + shift, ay + 12)],
                       fill=a_col, width=3)

        # Bottom 3 backend cards floating up in gentle cascade after the 4 buffer cards
        bgap = 38
        bx0 = (WIDTH - (self.s2_bw * 3 + bgap * 2)) // 2
        for j, (bcard, bcol) in enumerate(zip(self.s2_backend_cards, self.s2_backend_cols)):
            pb = ease_out_cubic((lt - (1.35 + j * 0.16)) / 0.55)
            bx = bx0 + j * (self.s2_bw + bgap)
            by = 692 + int(round((1.0 - pb) * 20))
            paste_alpha_scaled(frame, bcard, (bx, by), pb)
            # Soft ambient echo highlight on bottom cards synced to wave
            bdist = abs(((wave_pos * 0.72) % 3.4) - float(j))
            bhit = math.exp(-(bdist * bdist) * 3.5) * pulse_en * pb
            if bhit > 0.05:
                d.rounded_rectangle((bx, by, bx + self.s2_bw - 1, by + self.s2_bh - 1),
                                    radius=14, outline=(*bcol, int(155 * bhit)), width=1)
        return frame

    def _render_swipe_shot(self, before_np: np.ndarray, after_np: np.ndarray,
                           badges: Image.Image, loupe: Image.Image,
                           crop_box: Tuple[int, int, int, int],
                           t_seg: float, seg_dur: float, reverse_swipe: bool) -> Image.Image:
        # Silky easeInOutSine swipe trajectory: smooth start -> sweep across key detail -> gentle settle
        u = clamp01(t_seg / seg_dur)
        if not reverse_swipe:
            # 3A: gentle glide from left across car & LED wheel, then smooth settle near center
            if u < 0.60:
                sx = 0.22 + 0.58 * ease_in_out_sine(u / 0.60)
            else:
                sx = 0.80 - 0.26 * ease_in_out_sine((u - 0.60) / 0.40)
        else:
            # 3B: gentle glide from right across fast car & spoiler/taillight, then smooth settle
            if u < 0.60:
                sx = 0.78 - 0.56 * ease_in_out_sine(u / 0.60)
            else:
                sx = 0.22 + 0.28 * ease_in_out_sine((u - 0.60) / 0.40)

        split_x = max(2, min(WIDTH - 2, int(round(sx * WIDTH))))
        comp = np.empty_like(before_np)
        comp[:, :split_x, :] = before_np[:, :split_x, :]
        comp[:, split_x:, :] = after_np[:, split_x:, :]
        frame = Image.fromarray(comp, mode="RGB")
        frame.paste(self.s3_scrim, (0, 0), self.s3_scrim)

        d = ImageDraw.Draw(frame, "RGBA")

        # Glowing swipe divider line + gently breathing handle
        d.rectangle((split_x - 3, 0, split_x + 3, HEIGHT), fill=(*COL_ACCENT, 75))
        d.rectangle((split_x - 1, 0, split_x + 1, HEIGHT), fill=(*COL_ACCENT, 245))
        hy = HEIGHT // 2 - 20
        handle_glow = int(40 + 25 * math.sin(t_seg * 3.0))
        d.ellipse((split_x - 30, hy - 30, split_x + 30, hy + 30), fill=(*COL_ACCENT, handle_glow))
        d.ellipse((split_x - 24, hy - 24, split_x + 24, hy + 24),
                  fill=(14, 16, 22, 236), outline=(*COL_ACCENT, 255), width=2)
        d.line([(split_x - 6, hy - 7), (split_x - 12, hy), (split_x - 6, hy + 7)], fill=(*COL_TEXT, 255), width=2)
        d.line([(split_x + 6, hy - 7), (split_x + 12, hy), (split_x + 6, hy + 7)], fill=(*COL_TEXT, 255), width=2)

        # Smooth exit fade on outgoing clip's badges/loupe so 3A->3B crossfade never double-prints text
        p_exit = ease_out_cubic((seg_dur - t_seg) / 0.32) if (not reverse_swipe) else 1.0

        # Top Before / After corner badges fading in softly on segment entry (and cleanly out before 3B)
        p_b_in = ease_out_cubic((t_seg - (0.18 if reverse_swipe else 0.0)) / 0.42)
        p_b = p_b_in * p_exit
        paste_alpha_scaled(frame, badges, (0, int(round((1.0 - p_b_in) * -10))), p_b)

        # Animated 2.8x Nearest-Neighbor loupe + progressive connector line + breathing callout box
        lw, lh = loupe.size
        lx_final = WIDTH - lw - 36
        ly_final = 104

        # 1) Callout highlight box on the wheel/taillight with continuous soft breathing glow
        p_box = ease_out_cubic((t_seg - 0.30) / 0.40) * p_exit
        if p_box > 0.01:
            breath = 0.5 + 0.5 * math.sin((t_seg - 0.30) * 3.8)
            pad_b = 2
            d.rounded_rectangle(
                (crop_box[0] - pad_b, crop_box[1] - pad_b, crop_box[2] + pad_b, crop_box[3] + pad_b),
                radius=8, outline=(*COL_ACCENT, int((65 + 70 * breath) * p_box)), width=4
            )
            d.rounded_rectangle(
                crop_box, radius=6,
                outline=(*COL_ACCENT_SOFT, int((195 + 60 * breath) * p_box)), width=2
            )

        # 2) Progressive connector line drawing smoothly from crop box to loupe
        p_conn = ease_out_cubic((t_seg - 0.40) / 0.45)
        if p_conn * p_exit > 0.01:
            x1, y1 = float(crop_box[2]), float(crop_box[1])
            x2, y2 = float(lx_final + 24), float(ly_final + lh)
            xe = x1 + (x2 - x1) * p_conn
            ye = y1 + (y2 - y1) * p_conn
            d.line([(x1, y1), (xe, ye)], fill=(*COL_ACCENT_SOFT, int(175 * p_conn * p_exit)), width=2)
            d.ellipse((x1 - 4, y1 - 4, x1 + 4, y1 + 4), fill=(*COL_ACCENT_SOFT, int(235 * p_conn * p_exit)))
            if p_conn > 0.92:
                d.ellipse((x2 - 4, y2 - 4, x2 + 4, y2 + 4), fill=(*COL_ACCENT_SOFT, int(210 * p_exit)))

        # 3) Loupe window smooth scale 0.92 -> 1.00 + slide 16 px + fade-in (0.45 s)
        p_l_in = ease_out_cubic((t_seg - 0.52) / 0.45)
        p_l = p_l_in * p_exit
        if p_l > 0.01:
            scale_l = 0.92 + 0.08 * p_l_in
            cx_l = lx_final + lw // 2
            cy_l = ly_final + lh // 2 + int(round((1.0 - p_l_in) * 16))
            paste_scaled_sprite(frame, loupe, cx_l, cy_l, scale_l, p_l)

        return frame

    def render_scene3(self, lt: float) -> Image.Image:
        # 12.0 s total (0:15.0 -> 0:27.0): 3A (0..6.0 s) soft exposure-dipped crossfade (0.5 s) -> 3B (6.0..12.0 s)
        mid = 6.0
        xf = XFADE
        if lt < mid - xf * 0.5:
            return self._render_swipe_shot(
                self.s3a_before_np, self.s3a_after_np, self.s3a_badges, self.s3a_loupe,
                self.s3a_crop, lt, mid, reverse_swipe=False
            )
        if lt >= mid + xf * 0.5:
            return self._render_swipe_shot(
                self.s3b_before_np, self.s3b_after_np, self.s3b_badges, self.s3b_loupe,
                self.s3b_crop, lt - (mid - xf * 0.5), 6.25, reverse_swipe=True
            )
        a = self._render_swipe_shot(
            self.s3a_before_np, self.s3a_after_np, self.s3a_badges, self.s3a_loupe,
            self.s3a_crop, lt, mid, reverse_swipe=False
        )
        b = self._render_swipe_shot(
            self.s3b_before_np, self.s3b_after_np, self.s3b_badges, self.s3b_loupe,
            self.s3b_crop, lt - (mid - xf * 0.5), 6.25, reverse_swipe=True
        )
        u = (lt - (mid - xf * 0.5)) / xf
        return crossfade_with_dip(a, b, u, dip_strength=0.16)

    def render_scene4(self, lt: float) -> Image.Image:
        frame = self._render_living_studio_bg(self.s4_plate, lt, 8.0, self.orb_emerald, self.orb_crimson, phase=1.8)
        p_h = ease_out_cubic(lt / 0.55)
        paste_alpha_scaled(frame, self.s4_header, (0, int(round((1.0 - p_h) * -14))), p_h)

        # 2x2 card layout with 0.22 s cascade stagger + sequential light shimmer while subtitles play
        gx, gy = 48, 36
        x0 = (WIDTH - (self.s4_card_w * 2 + gx)) // 2
        y0 = 205
        d = ImageDraw.Draw(frame, "RGBA")

        shimmer_start = 1.45
        slot_dur = 1.40  # each card gets a smooth 1.4 s shimmer highlight in turn
        for i, (card, col) in enumerate(zip(self.s4_cards, self.s4_card_cols)):
            row, col_i = divmod(i, 2)
            p = ease_out_cubic((lt - (0.18 + i * 0.22)) / 0.55)
            cx = x0 + col_i * (self.s4_card_w + gx)
            cy = y0 + row * (self.s4_card_h + gy) + int(round((1.0 - p) * 24))
            paste_alpha_scaled(frame, card, (cx, cy), p)

            if lt >= shimmer_start and p > 0.95:
                cycle_t = (lt - shimmer_start) % (slot_dur * 4.0)
                local_t = cycle_t - i * slot_dur
                if 0.0 <= local_t <= slot_dur:
                    u = local_t / slot_dur
                    glow_a = math.sin(math.pi * u)
                    apply_diagonal_shimmer(
                        frame, self.s4_card_mask, (cx, cy),
                        -0.25 + 1.50 * ease_in_out_sine(u),
                        tint=(245, 250, 255), peak_alpha=0.16 * glow_a, band_width=0.22
                    )
                    d.rounded_rectangle(
                        (cx, cy, cx + self.s4_card_w - 1, cy + self.s4_card_h - 1),
                        radius=20, outline=(*col, int(190 * glow_a)), width=2
                    )
        return frame

    def render_scene5(self, lt: float) -> Image.Image:
        # Tight 6.0 s finale (0:35.0 -> 0:41.0) with traveling contour shimmer & 1.0 s smooth fade-out
        frame = self._render_living_studio_bg(self.s5_plate, lt, 6.0, self.orb_crimson, self.orb_emerald, phase=3.1)

        # 1) Brand wordmark + version
        p_brand = ease_out_cubic((lt - 0.08) / 0.62)
        paste_alpha_scaled(frame, self.s5_brand, (0, 238 + int(round((1.0 - p_brand) * 20))), p_brand)

        # 2) GitHub CTA pill with smooth entrance + continuous orbiting rim highlight + subtle glass sheen
        p_cta = ease_out_cubic((lt - 0.28) / 0.62)
        cta_cx = WIDTH // 2
        cta_cy = 488 + int(round((1.0 - p_cta) * 18))
        paste_scaled_sprite(frame, self.s5_cta, cta_cx, cta_cy, 0.94 + 0.06 * p_cta, p_cta)

        if p_cta > 0.85:
            bx = cta_cx - self.s5_cta.width // 2
            by = cta_cy - self.s5_cta.height // 2
            # Traveling light highlight gliding around the rounded contour of the CTA button
            theta = lt * 1.95
            diff = np.arctan2(np.sin(self.s5_cta_ang - theta), np.cos(self.s5_cta_ang - theta))
            beam = np.exp(-(diff * diff) * 4.5)
            # Second subtle opposite highlight for balanced studio sheen
            diff2 = np.arctan2(np.sin(self.s5_cta_ang - (theta + math.pi)), np.cos(self.s5_cta_ang - (theta + math.pi)))
            beam2 = np.exp(-(diff2 * diff2) * 5.5) * 0.45
            rim_a = np.clip((beam + beam2) * self.s5_cta_rim_mask * 245.0 * p_cta, 0, 255).astype(np.uint8)
            rim_rgba = np.zeros((self.s5_cta.height, self.s5_cta.width, 4), dtype=np.uint8)
            rim_rgba[..., 0] = 255
            rim_rgba[..., 1] = 205
            rim_rgba[..., 2] = 222
            rim_rgba[..., 3] = rim_a
            rim_img = Image.fromarray(rim_rgba, mode="RGBA")
            frame.paste(rim_img, (bx, by), rim_img)

            # Soft diagonal glass sheen sweeping across the CTA button periodically
            sw_u = ((lt - 0.7) % 2.8) / 1.45
            if 0.0 <= sw_u <= 1.0:
                apply_diagonal_shimmer(frame, self.s5_cta_fill_mask, (bx, by),
                                       -0.25 + 1.50 * ease_in_out_sine(sw_u),
                                       tint=(255, 232, 240), peak_alpha=0.18, band_width=0.20)

        # 3) Majestic Doctor pill
        p_eco = ease_out_cubic((lt - 0.50) / 0.58)
        ex = (WIDTH - self.s5_eco.width) // 2
        ey = 594 + int(round((1.0 - p_eco) * 16))
        paste_alpha_scaled(frame, self.s5_eco, (ex, ey), p_eco)

        # 4) Clean 2-line bottom disclaimer (NO subtitle bar on Scene 5!)
        p_disc = ease_out_cubic((lt - 0.65) / 0.75)
        paste_alpha_scaled(frame, self.s5_disclaimer, (0, HEIGHT - 118), p_disc)

        # Smooth 1.0 s final fade-out (5.0 -> 6.0 s)
        if lt > 5.0:
            fade = ease_in_out_sine((lt - 5.0) / 1.0)
            black = Image.new("RGB", (WIDTH, HEIGHT), COL_BG)
            frame = Image.blend(frame, black, fade)
        return frame

    def composite_subtitle(self, frame: Image.Image, t: float) -> None:
        # Strictly hidden on Scene 5 (>= 34.95 s)
        if t >= 34.95:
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
        # Exact 41.0 s timeline with 0.5 s smooth exposure-dipped crossfades:
        # S1: 0..6.5, S2: 6.5..15.0, S3: 15.0..27.0, S4: 27.0..35.0, S5: 35.0..41.0
        scenes = [
            (0.0, 6.5, self.render_scene1),
            (6.5, 15.0, self.render_scene2),
            (15.0, 27.0, self.render_scene3),
            (27.0, 35.0, self.render_scene4),
            (35.0, 41.0, self.render_scene5),
        ]
        frame: Optional[Image.Image] = None
        for idx, (s0, s1, fn) in enumerate(scenes):
            if idx + 1 < len(scenes):
                _, _, nxt_fn = scenes[idx + 1]
                if s1 - XFADE <= t < s1:
                    a = fn(t - s0)
                    b = nxt_fn(t - (s1 - XFADE))
                    u = (t - (s1 - XFADE)) / XFADE
                    frame = crossfade_with_dip(a, b, u, dip_strength=0.14)
                    break
            if s0 <= t < s1 or (idx == len(scenes) - 1 and t >= s0):
                frame = fn(t - s0)
                break

        assert frame is not None
        # Smooth opening fade-in from obsidian over first 0.55 s
        if t < 0.55:
            black = Image.new("RGB", (WIDTH, HEIGHT), COL_BG)
            frame = Image.blend(black, frame, ease_in_out_sine(t / 0.55))

        self.composite_subtitle(frame, t)
        return frame


# ---------------------------------------------------------------------------
# Real Audio Loader, ffprobe Verification & Two-Pass Loudnorm (-16 LUFS / -1.5 dBTP)
# ---------------------------------------------------------------------------
def verify_audio_with_ffprobe(ffprobe: str, audio_path: Path) -> Dict[str, object]:
    p = subprocess.run(
        [ffprobe, "-v", "error", "-select_streams", "a:0",
         "-show_entries", "stream=codec_name,channels,sample_rate,bit_rate,duration",
         "-show_entries", "format=duration",
         "-of", "json", str(audio_path)],
        capture_output=True, text=True, check=False
    )
    if p.returncode != 0:
        raise RuntimeError(f"ffprobe failed to decode {audio_path}: {p.stderr.strip()}")
    info = json.loads(p.stdout)
    streams = info.get("streams") or []
    if not streams:
        raise RuntimeError(f"No audio stream found in {audio_path}")
    st = streams[0]
    channels = int(st.get("channels") or 0)
    dur_str = st.get("duration") or (info.get("format") or {}).get("duration") or "0"
    dur = float(dur_str)
    if channels < 2:
        raise RuntimeError(f"Audio track {audio_path} must be stereo (got {channels} ch)")
    if dur < 10.0:
        raise RuntimeError(f"Audio track {audio_path} is too short ({dur:.2f} s)")
    return {
        "codec": st.get("codec_name", "unknown"),
        "channels": channels,
        "sample_rate": int(st.get("sample_rate") or 0),
        "duration": dur,
    }


def prepare_mastered_audio(ffmpeg: str, ffprobe: str, demo_dir: Path, tmp_dir: Path,
                           bgm_start_override: Optional[float] = None) -> Tuple[Path, Dict[str, str]]:
    """
    Load real ambient soundtrack (priority: out/demo/custom_bgm.mp3/.wav, then
    out/demo/bgm_scott_buckley_meanwhile.mp3), verify via ffprobe, cut melodic window,
    apply 1.5 s fade-in & 2.5 s fade-out, and master via two-pass loudnorm to -16 LUFS / -1.5 dBTP.
    """
    custom_mp3 = demo_dir / "custom_bgm.mp3"
    custom_wav = demo_dir / "custom_bgm.wav"
    default_bgm = demo_dir / DEFAULT_BGM_FILE

    if custom_mp3.exists():
        src_audio = custom_mp3
        start_sec = bgm_start_override if bgm_start_override is not None else 0.0
    elif custom_wav.exists():
        src_audio = custom_wav
        start_sec = bgm_start_override if bgm_start_override is not None else 0.0
    elif default_bgm.exists():
        src_audio = default_bgm
        start_sec = bgm_start_override if bgm_start_override is not None else DEFAULT_BGM_START_SEC
    else:
        raise FileNotFoundError(
            f"No ambient soundtrack found in {demo_dir}.\n"
            f"Place your custom track at '{custom_mp3}' (or '.wav'), or download the default CC-BY 4.0 track\n"
            f"'Meanwhile' by Scott Buckley (https://www.scottbuckley.com.au/library/meanwhile/) to '{default_bgm}'."
        )

    probe = verify_audio_with_ffprobe(ffprobe, src_audio)
    total_dur = float(probe["duration"])
    if start_sec + DURATION > total_dur - 1.0:
        start_sec = 0.0

    # Stage 1: cut melodic segment (looping only if custom track < DURATION), apply 1.5s fade-in + 2.5s fade-out
    faded_wav = tmp_dir / "audio_faded.wav"
    fade_out_st = DURATION - 2.5
    af_base = f"atrim=0:{DURATION:.3f},asetpts=PTS-STARTPTS,afade=t=in:st=0:d=1.5,afade=t=out:st={fade_out_st:.3f}:d=2.5"
    if total_dur >= start_sec + DURATION:
        in_args = ["-ss", f"{start_sec:.3f}", "-i", str(src_audio)]
    else:
        in_args = ["-stream_loop", "-1", "-i", str(src_audio)]
    subprocess.run(
        [ffmpeg, "-y", *in_args, "-t", f"{DURATION:.3f}",
         "-af", af_base, "-ar", "48000", "-ac", "2", "-c:a", "pcm_s24le", str(faded_wav)],
        check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL
    )

    # Pass 1 loudnorm analysis (-16 LUFS / -1.5 dBTP)
    p1 = subprocess.run(
        [ffmpeg, "-i", str(faded_wav),
         "-af", "loudnorm=I=-16:TP=-1.5:LRA=7:print_format=json",
         "-f", "null", "-"],
        check=True, capture_output=True, text=True
    )
    m = re.search(r"\{[^{}]*\"input_i\"[^{}]*\}", p1.stderr, re.DOTALL)
    if not m:
        raise RuntimeError(f"Failed to parse loudnorm pass-1 JSON:\n{p1.stderr[-800:]}")
    st1 = json.loads(m.group(0))

    # Pass 2 linear mastering (-16 LUFS / -1.5 dBTP)
    master_wav = tmp_dir / "audio_master.wav"
    ln2 = (
        f"loudnorm=I=-16:TP=-1.5:LRA=7:linear=true:"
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
        "source": f"{src_audio} (offset {start_sec:.1f}s..{start_sec + DURATION:.1f}s, {probe['codec']} {probe['sample_rate']} Hz {probe['channels']}ch)",
        "output_i": str(st2.get("output_i", "-16.0")),
        "output_tp": str(st2.get("output_tp", "-1.5")),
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
    parser.add_argument("--bgm-start", type=float, default=None,
                        help="Optional start offset (seconds) inside the BGM track.")
    parser.add_argument("--preview-dir", type=str, default=None,
                        help="Optional folder to save verification keyframes (PNG) during render.")
    parser.add_argument("--preview-only", action="store_true",
                        help="Only render verification keyframes (fast visual check, skips MP4 encode).")
    args = parser.parse_args()

    repo_root = Path(args.repo_root).resolve()
    out_mp4 = Path(args.out).resolve() if args.out else (repo_root / "out" / "demo" / "Majestic_Upscaler_Showcase.mp4")
    out_mp4.parent.mkdir(parents=True, exist_ok=True)

    ffmpeg, ffprobe = find_ffmpeg_pair(args.ffmpeg)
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
    preview_secs = (2.1, 10.2, 15.65, 18.2, 21.0, 24.2, 30.8, 38.0)
    preview_frames = {int(round(sec * FPS)): f"keyframe_{sec:05.2f}s.png" for sec in preview_secs}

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
        print("[Majestic Studio] Mastering ambient audio (-16 LUFS / -1.5 dBTP)...", flush=True)
        master_wav, audio_info = prepare_mastered_audio(ffmpeg, ffprobe, out_mp4.parent, tmp_dir, args.bgm_start)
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
        [ffmpeg, "-i", str(out_mp4), "-af", "loudnorm=I=-16:TP=-1.5:LRA=7:print_format=json", "-f", "null", "-"],
        check=True, capture_output=True, text=True
    )
    m_chk = re.search(r"\{[^{}]*\"input_i\"[^{}]*\}", p_chk.stderr, re.DOTALL)
    if m_chk:
        fin = json.loads(m_chk.group(0))
        print(f"[Majestic Studio] Final MP4 audio check: {fin['input_i']} LUFS | True Peak {fin['input_tp']} dBTP | LRA {fin['input_lra']} LU", flush=True)

    size_mb = out_mp4.stat().st_size / (1024.0 * 1024.0)
    print(f"[Majestic Studio] DONE -> {out_mp4} ({size_mb:.2f} MB)", flush=True)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
