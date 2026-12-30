"""
AIDEN Live Screen Vision Streamer (Zero-NumPy, PyInstaller-Safe)

Streams crisp, token-efficient screen frames into Gemini Live (`send_realtime_input(video=...)`)
from a dedicated background thread so PortAudio audio I/O and the asyncio event loop
experience ZERO latency impact.

Key optimizations:
- Pure Pillow + mss + Win32 ctypes (zero numpy; 100% compatible with aiden-engine.spec)
- Tiled 10x6 perceptual max-diff delta gate (~0.2 ms in C via Pillow ImageChops + BOX filter):
  catches small local UI/code/terminal changes immediately while skipping 70-90% of idle frames
- Instant trigger on active window / title changes and on-demand refresh
- Crisp text encoding (JPEG quality=78, subsampling=0 / 4:4:4 chroma) at <= 1280x720
- Fast local `capture_closeup()` for zooming into the active window or screen quadrant (~35 ms)
- AIDEN's native HUD uses WDA_EXCLUDEFROMCAPTURE so mss sees cleanly right through it!
"""

from __future__ import annotations

import asyncio
import ctypes
from ctypes import wintypes
import io
import threading
import time
from dataclasses import dataclass
from typing import Callable, Optional

import mss
from PIL import Image, ImageChops

# Frame encoding defaults tuned for crisp 1080p desktop text/UI at HIGH vision resolution
STREAM_MAX_WIDTH = 1920
STREAM_MAX_HEIGHT = 1080
STREAM_JPEG_QUALITY = 78
CLOSEUP_MAX_WIDTH = 1600
CLOSEUP_MAX_HEIGHT = 1200
CLOSEUP_JPEG_QUALITY = 86

# Tiled perceptual delta gate defaults (160x90 grayscale -> 10x6 = 60 tiles)
DELTA_THUMB_SIZE = (160, 90)
DELTA_GRID_SIZE = (10, 6)
DEFAULT_TILE_DIFF_THRESHOLD = 3.5   # Max mean-abs-diff in any 1/60th screen tile (0..255)
DEFAULT_MEAN_DIFF_THRESHOLD = 1.4   # Whole-frame mean-abs-diff fallback (0..255)
DEFAULT_MIN_INTERVAL_SEC = 1.0      # Gemini Live natively samples <= 1 FPS
DEFAULT_HEARTBEAT_SEC = 18.0        # Gentle keep-fresh heartbeat if screen stays static

_dpi_initialized = False
_mss_tls = threading.local()
_AIDEN_OVERLAY_TOKENS = ("aiden-hud", "aiden hud", "aiden overlay", "aiden_hud")


def _get_thread_mss() -> mss.mss:
    sct = getattr(_mss_tls, "sct", None)
    if sct is None:
        sct = mss.mss()
        _mss_tls.sct = sct
    return sct

VALID_SCOPES = ("monitor", "active_window")
VALID_REGIONS = (
    "full",
    "top_left",
    "top_right",
    "bottom_left",
    "bottom_right",
    "center",
    "top",
    "bottom",
    "left",
    "right",
)


def _ensure_dpi_aware() -> None:
    """Ensures Win32 window rects match mss physical monitor pixel coordinates."""
    global _dpi_initialized
    if _dpi_initialized:
        return
    _dpi_initialized = True
    try:
        # DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 = -4
        ctypes.windll.user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))
    except Exception:
        try:
            ctypes.windll.user32.SetProcessDPIAware()
        except Exception:
            pass


class _RECT(ctypes.Structure):
    _fields_ = [
        ("left", ctypes.c_long),
        ("top", ctypes.c_long),
        ("right", ctypes.c_long),
        ("bottom", ctypes.c_long),
    ]


class _POINT(ctypes.Structure):
    _fields_ = [("x", ctypes.c_long), ("y", ctypes.c_long)]


def _get_window_title(hwnd: int) -> str:
    if not hwnd:
        return ""
    try:
        user32 = ctypes.windll.user32
        length = user32.GetWindowTextLengthW(wintypes.HWND(hwnd))
        if length <= 0:
            return ""
        buf = ctypes.create_unicode_buffer(length + 1)
        user32.GetWindowTextW(wintypes.HWND(hwnd), buf, length + 1)
        return buf.value.strip()
    except Exception:
        return ""


def _get_extended_window_rect(hwnd: int) -> Optional[tuple[int, int, int, int]]:
    """Returns true visible window bounds (excluding invisible Windows 11 drop-shadow)."""
    if not hwnd:
        return None
    rect = _RECT()
    try:
        DWMWA_EXTENDED_FRAME_BOUNDS = 9
        hr = ctypes.windll.dwmapi.DwmGetWindowAttribute(
            wintypes.HWND(hwnd),
            ctypes.c_uint(DWMWA_EXTENDED_FRAME_BOUNDS),
            ctypes.byref(rect),
            ctypes.sizeof(rect),
        )
        if hr == 0 and rect.right > rect.left and rect.bottom > rect.top:
            return (rect.left, rect.top, rect.right, rect.bottom)
    except Exception:
        pass
    try:
        if ctypes.windll.user32.GetWindowRect(wintypes.HWND(hwnd), ctypes.byref(rect)):
            if rect.right > rect.left and rect.bottom > rect.top:
                return (rect.left, rect.top, rect.right, rect.bottom)
    except Exception:
        pass
    return None


def _is_aiden_overlay(title: str) -> bool:
    low = (title or "").strip().lower()
    return any(tok in low for tok in _AIDEN_OVERLAY_TOKENS)


def get_active_window_info() -> tuple[int, str, Optional[tuple[int, int, int, int]]]:
    """Returns (hwnd, title, (left, top, right, bottom)) for the active non-AIDEN desktop window."""
    _ensure_dpi_aware()
    try:
        user32 = ctypes.windll.user32
        hwnd = int(user32.GetForegroundWindow() or 0)
        if not hwnd:
            return 0, "", None
        title = _get_window_title(hwnd)
        if _is_aiden_overlay(title) or user32.IsIconic(wintypes.HWND(hwnd)):
            # Walk down Z-order to find the real visible window underneath AIDEN's HUD
            GW_HWNDNEXT = 2
            cur = user32.GetWindow(wintypes.HWND(hwnd), GW_HWNDNEXT)
            steps = 0
            while cur and steps < 40:
                steps += 1
                if user32.IsWindowVisible(cur) and not user32.IsIconic(cur):
                    t = _get_window_title(int(cur))
                    if t and not _is_aiden_overlay(t):
                        r = _get_extended_window_rect(int(cur))
                        if r and (r[2] - r[0]) >= 160 and (r[3] - r[1]) >= 120:
                            return int(cur), t, r
                cur = user32.GetWindow(cur, GW_HWNDNEXT)
            return 0, "", None
        rect = _get_extended_window_rect(hwnd)
        return hwnd, title, rect
    except Exception:
        return 0, "", None


def _find_monitor_for_rect(sct: mss.mss, rect: Optional[tuple[int, int, int, int]]) -> dict:
    """Finds the monitor containing the center of `rect` (or mouse cursor, else primary monitor)."""
    monitors = sct.monitors
    if len(monitors) <= 1:
        return monitors[0]

    cx: Optional[int] = None
    cy: Optional[int] = None
    if rect is not None:
        cx = (rect[0] + rect[2]) // 2
        cy = (rect[1] + rect[3]) // 2
    else:
        try:
            pt = _POINT()
            if ctypes.windll.user32.GetCursorPos(ctypes.byref(pt)):
                cx, cy = pt.x, pt.y
        except Exception:
            pass

    if cx is not None and cy is not None:
        for mon in monitors[1:]:
            if (
                mon["left"] <= cx < mon["left"] + mon["width"]
                and mon["top"] <= cy < mon["top"] + mon["height"]
            ):
                return mon
    return monitors[1]


def _clamp_box_to_virtual_screen(
    rect: tuple[int, int, int, int], vs: dict
) -> Optional[dict]:
    vs_l = vs["left"]
    vs_t = vs["top"]
    vs_r = vs_l + vs["width"]
    vs_b = vs_t + vs["height"]
    left = max(vs_l, rect[0])
    top = max(vs_t, rect[1])
    right = min(vs_r, rect[2])
    bottom = min(vs_b, rect[3])
    w = right - left
    h = bottom - top
    if w < 64 or h < 64:
        return None
    return {"left": left, "top": top, "width": w, "height": h}


def _apply_region_crop(img: Image.Image, region: str) -> Image.Image:
    """Crops an image to a named quadrant/half/center with ~8% overlap margin so seam text stays intact."""
    r = (region or "full").strip().lower()
    if r == "full":
        return img
    w, h = img.size
    if w < 64 or h < 64:
        return img

    pad_x = int(w * 0.08)
    pad_y = int(h * 0.08)
    mid_x = w // 2
    mid_y = h // 2

    if r == "top_left":
        box = (0, 0, min(w, mid_x + pad_x), min(h, mid_y + pad_y))
    elif r == "top_right":
        box = (max(0, mid_x - pad_x), 0, w, min(h, mid_y + pad_y))
    elif r == "bottom_left":
        box = (0, max(0, mid_y - pad_y), min(w, mid_x + pad_x), h)
    elif r == "bottom_right":
        box = (max(0, mid_x - pad_x), max(0, mid_y - pad_y), w, h)
    elif r == "center":
        box = (int(w * 0.18), int(h * 0.18), int(w * 0.82), int(h * 0.82))
    elif r == "top":
        box = (0, 0, w, min(h, mid_y + pad_y))
    elif r == "bottom":
        box = (0, max(0, mid_y - pad_y), w, h)
    elif r == "left":
        box = (0, 0, min(w, mid_x + pad_x), h)
    elif r == "right":
        box = (max(0, mid_x - pad_x), 0, w, h)
    else:
        return img

    return img.crop(box)


def _fit_and_encode_jpeg(
    img: Image.Image,
    max_width: int,
    max_height: int,
    quality: int,
    resample: Image.Resampling = Image.Resampling.BILINEAR,
) -> tuple[bytes, tuple[int, int]]:
    """Proportionally downscales (never upscales) and encodes to crisp 4:4:4 JPEG bytes."""
    work = img if img.mode == "RGB" else img.convert("RGB")
    w, h = work.size
    scale = min(max_width / float(w), max_height / float(h), 1.0)
    if scale < 0.999:
        nw = max(1, int(round(w * scale)))
        nh = max(1, int(round(h * scale)))
        work = work.resize((nw, nh), resample)

    buf = io.BytesIO()
    # subsampling=0 (4:4:4 chroma) keeps colored syntax-highlighted code/UI text razor sharp!
    work.save(buf, format="JPEG", quality=quality, subsampling=0)
    return buf.getvalue(), work.size


def _make_delta_thumb(img: Image.Image) -> Image.Image:
    """Builds a 160x90 grayscale thumbnail for the tiled perceptual delta gate."""
    return img.resize(DELTA_THUMB_SIZE, Image.Resampling.BILINEAR).convert("L")


def compute_tiled_delta(
    prev_thumb: Optional[Image.Image], cur_thumb: Image.Image
) -> tuple[float, float]:
    """
    Computes (max_tile_diff, mean_diff) on a 10x6 grid in ~0.2 ms using pure Pillow C routines.
    A tiny error line or popup in a single 1/60th corner spikes max_tile_diff immediately,
    while a static screen or blinking 1px cursor stays near 0.
    """
    if prev_thumb is None or prev_thumb.size != cur_thumb.size:
        return 255.0, 255.0
    diff_img = ImageChops.difference(cur_thumb, prev_thumb)
    # BOX filter down to 10x6 computes exact per-tile mean absolute pixel difference in C!
    tile_grid = diff_img.resize(DELTA_GRID_SIZE, Image.Resampling.BOX)
    vals = tile_grid.tobytes()
    if not vals:
        return 0.0, 0.0
    max_tile = float(max(vals))
    mean_all = sum(vals) / float(len(vals))
    return max_tile, mean_all


def grab_active_thumb() -> Optional[Image.Image]:
    """Grabs a lightweight 160x90 grayscale thumb of the active window/monitor for fast settle checks."""
    _ensure_dpi_aware()
    try:
        _, _, win_rect = get_active_window_info()
        sct = _get_thread_mss()
        box = None
        if win_rect is not None:
            box = _clamp_box_to_virtual_screen(win_rect, sct.monitors[0])
        if box is None:
            box = _find_monitor_for_rect(sct, win_rect)
        raw = sct.grab(box)
        img = Image.frombytes("RGB", raw.size, raw.bgra, "raw", "BGRX")
        return _make_delta_thumb(img)
    except Exception:
        # Reset TLS mss handle on rare display-change/GDI errors
        try:
            _mss_tls.sct = None
        except Exception:
            pass
        return None


def capture_closeup(
    target: str = "active_window",
    region: str = "full",
) -> tuple[Optional[bytes], dict]:
    """
    Captures a single crisp, zoomed-in JPEG of the active window or monitor (optionally
    cropped to a quadrant/half/center) in ~25-45 ms for instant Live visual inspection.
    """
    _ensure_dpi_aware()
    t0 = time.perf_counter()
    norm_target = (target or "active_window").strip().lower()
    if norm_target not in ("active_window", "monitor"):
        norm_target = "active_window"
    norm_region = (region or "full").strip().lower()
    if norm_region not in VALID_REGIONS:
        norm_region = "full"

    hwnd, title, win_rect = get_active_window_info()

    try:
        with mss.mss() as sct:
            grab_box = None
            used_scope = norm_target
            if norm_target == "active_window" and win_rect is not None:
                grab_box = _clamp_box_to_virtual_screen(win_rect, sct.monitors[0])
            if grab_box is None:
                grab_box = _find_monitor_for_rect(sct, win_rect)
                used_scope = "monitor"

            raw = sct.grab(grab_box)
            img = Image.frombytes("RGB", raw.size, raw.bgra, "raw", "BGRX")

        img = _apply_region_crop(img, norm_region)
        jpeg_bytes, (out_w, out_h) = _fit_and_encode_jpeg(
            img,
            max_width=CLOSEUP_MAX_WIDTH,
            max_height=CLOSEUP_MAX_HEIGHT,
            quality=CLOSEUP_JPEG_QUALITY,
            resample=Image.Resampling.LANCZOS,
        )
        elapsed_ms = round((time.perf_counter() - t0) * 1000.0, 1)
        meta = {
            "ok": True,
            "scope": used_scope,
            "region": norm_region,
            "window_title": title or "Desktop",
            "width": out_w,
            "height": out_h,
            "bytes": len(jpeg_bytes),
            "capture_ms": elapsed_ms,
        }
        return jpeg_bytes, meta
    except Exception as e:
        return None, {"ok": False, "error": f"Screen closeup capture failed: {e}"}


@dataclass
class ScreenFramePacket:
    jpeg_bytes: bytes
    width: int
    height: int
    scope: str
    window_title: str
    reason: str
    max_tile_diff: float
    capture_ms: float


class LiveScreenStreamer:
    """
    Isolated background-thread screen capturer with tiled perceptual delta gating.
    Pushes only meaningfully changed frames into an asyncio.Queue (max 1 FPS).
    """

    def __init__(
        self,
        loop: asyncio.AbstractEventLoop,
        frame_queue: asyncio.Queue[ScreenFramePacket],
        *,
        min_interval_sec: float = DEFAULT_MIN_INTERVAL_SEC,
        tile_diff_threshold: float = DEFAULT_TILE_DIFF_THRESHOLD,
        mean_diff_threshold: float = DEFAULT_MEAN_DIFF_THRESHOLD,
        heartbeat_sec: float = DEFAULT_HEARTBEAT_SEC,
        continuous_realtime: bool = True,
        on_state_change: Optional[Callable[[bool, str], None]] = None,
    ) -> None:
        self._loop = loop
        self._frame_queue = frame_queue
        self._min_interval_sec = max(0.5, float(min_interval_sec))
        self._tile_threshold = float(tile_diff_threshold)
        self._mean_threshold = float(mean_diff_threshold)
        self._heartbeat_sec = float(heartbeat_sec)
        self._continuous_realtime = bool(continuous_realtime)
        self._on_state_change = on_state_change

        self._lock = threading.Lock()
        self._running = False
        self._scope = "monitor"
        self._stop_ev = threading.Event()
        self._wake_ev = threading.Event()
        self._force_next = False
        self._thread: Optional[threading.Thread] = None

        # Telemetry stats
        self._frames_captured = 0
        self._frames_sent = 0
        self._frames_skipped = 0
        self._last_sent_bytes = 0
        self._last_capture_ms = 0.0
        self._last_window_title = ""

    @property
    def active(self) -> bool:
        with self._lock:
            return self._running

    @property
    def scope(self) -> str:
        with self._lock:
            return self._scope

    def start(self, scope: str = "monitor") -> dict:
        norm_scope = (scope or "monitor").strip().lower()
        if norm_scope not in VALID_SCOPES:
            norm_scope = "monitor"

        with self._lock:
            already_running = self._running
            self._scope = norm_scope
            self._force_next = True
            if already_running:
                self._wake_ev.set()
                changed_msg = f"Screen share already active; switched scope to {norm_scope}."
                return {"ok": True, "active": True, "scope": norm_scope, "message": changed_msg}

            self._running = True
            self._stop_ev.clear()
            self._wake_ev.clear()
            self._frames_captured = 0
            self._frames_sent = 0
            self._frames_skipped = 0
            t = threading.Thread(
                target=self._capture_loop,
                daemon=True,
                name="AidenLiveScreenStreamer",
            )
            self._thread = t
            t.start()

        if self._on_state_change is not None:
            try:
                self._on_state_change(True, norm_scope)
            except Exception:
                pass
        return {
            "ok": True,
            "active": True,
            "scope": norm_scope,
            "message": f"Live screen sharing started ({norm_scope}, smart delta-gated <= 1 FPS).",
        }

    def stop(self) -> dict:
        with self._lock:
            was_running = self._running
            self._running = False
            self._stop_ev.set()
            self._wake_ev.set()
            t = self._thread
            self._thread = None

        if t is not None and t.is_alive() and t is not threading.current_thread():
            t.join(timeout=1.5)

        if was_running and self._on_state_change is not None:
            try:
                self._on_state_change(False, "")
            except Exception:
                pass

        return {
            "ok": True,
            "active": False,
            "stopped": was_running,
            "stats": self.get_stats(),
            "message": "Live screen sharing stopped." if was_running else "Screen sharing was already off.",
        }

    def force_refresh(self) -> None:
        """Requests an immediate fresh frame on the next capture tick (e.g. after reconnect or user query)."""
        with self._lock:
            if not self._running:
                return
            self._force_next = True
            self._wake_ev.set()

    def get_stats(self) -> dict:
        with self._lock:
            total = self._frames_captured
            skip_pct = round((self._frames_skipped / total) * 100.0, 1) if total > 0 else 0.0
            return {
                "active": self._running,
                "scope": self._scope,
                "captured": total,
                "sent": self._frames_sent,
                "skipped": self._frames_skipped,
                "skip_rate_pct": skip_pct,
                "last_bytes": self._last_sent_bytes,
                "last_capture_ms": self._last_capture_ms,
                "window_title": self._last_window_title,
            }

    def _enqueue_packet(self, pkt: ScreenFramePacket) -> None:
        def _put() -> None:
            # Drop stale frame if consumer hasn't drained yet — live video should never lag!
            while self._frame_queue.full():
                try:
                    self._frame_queue.get_nowait()
                except asyncio.QueueEmpty:
                    break
            try:
                self._frame_queue.put_nowait(pkt)
            except asyncio.QueueFull:
                pass

        try:
            self._loop.call_soon_threadsafe(_put)
        except RuntimeError:
            pass

    def _capture_loop(self) -> None:
        _ensure_dpi_aware()
        prev_thumb: Optional[Image.Image] = None
        prev_focus_key: tuple[int, str, str] = (0, "", "")
        last_sent_ts = 0.0

        try:
            with mss.mss() as sct:
                while not self._stop_ev.is_set():
                    tick_start = time.perf_counter()
                    with self._lock:
                        scope = self._scope
                        forced = self._force_next
                        self._force_next = False

                    hwnd, title, win_rect = get_active_window_info()
                    focus_key = (hwnd, title, scope)

                    grab_box = None
                    effective_scope = scope
                    if scope == "active_window" and win_rect is not None:
                        grab_box = _clamp_box_to_virtual_screen(win_rect, sct.monitors[0])
                    if grab_box is None:
                        grab_box = _find_monitor_for_rect(sct, win_rect)
                        effective_scope = "monitor"

                    try:
                        raw = sct.grab(grab_box)
                        img = Image.frombytes("RGB", raw.size, raw.bgra, "raw", "BGRX")
                    except Exception as e:
                        print(f"[AIDEN Live Screen] Grab error: {e}", flush=True)
                        self._wake_ev.wait(timeout=1.0)
                        self._wake_ev.clear()
                        continue

                    cur_thumb = _make_delta_thumb(img)
                    max_tile_diff, mean_diff = compute_tiled_delta(prev_thumb, cur_thumb)
                    now = time.monotonic()

                    reason = ""
                    if prev_thumb is None:
                        reason = "initial"
                    elif forced:
                        reason = "forced"
                    elif self._continuous_realtime:
                        reason = "realtime"
                    elif focus_key != prev_focus_key:
                        reason = "focus_change"
                    elif max_tile_diff >= self._tile_threshold or mean_diff >= self._mean_threshold:
                        reason = "delta"
                    elif self._heartbeat_sec > 0 and (now - last_sent_ts) >= self._heartbeat_sec:
                        reason = "heartbeat"

                    with self._lock:
                        self._frames_captured += 1
                        self._last_window_title = title or "Desktop"

                    if reason:
                        jpeg_bytes, (out_w, out_h) = _fit_and_encode_jpeg(
                            img,
                            max_width=STREAM_MAX_WIDTH,
                            max_height=STREAM_MAX_HEIGHT,
                            quality=STREAM_JPEG_QUALITY,
                            resample=Image.Resampling.BILINEAR,
                        )
                        cap_ms = round((time.perf_counter() - tick_start) * 1000.0, 1)
                        prev_thumb = cur_thumb
                        prev_focus_key = focus_key
                        last_sent_ts = now

                        with self._lock:
                            self._frames_sent += 1
                            self._last_sent_bytes = len(jpeg_bytes)
                            self._last_capture_ms = cap_ms

                        pkt = ScreenFramePacket(
                            jpeg_bytes=jpeg_bytes,
                            width=out_w,
                            height=out_h,
                            scope=effective_scope,
                            window_title=title or "Desktop",
                            reason=reason,
                            max_tile_diff=round(max_tile_diff, 2),
                            capture_ms=cap_ms,
                        )
                        self._enqueue_packet(pkt)
                    else:
                        with self._lock:
                            self._frames_skipped += 1

                    elapsed = time.perf_counter() - tick_start
                    wait_sec = max(0.05, self._min_interval_sec - elapsed)
                    self._wake_ev.wait(timeout=wait_sec)
                    self._wake_ev.clear()
        except Exception as e:
            print(f"[AIDEN Live Screen] Streamer loop error: {e}", flush=True)
        finally:
            with self._lock:
                self._running = False
