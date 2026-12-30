"""
AIDEN Gemini Live Prototype (Audio-to-Audio)

Uses the Gemini API key saved in Windows Credential Manager via the AIDEN launcher
(Connections -> Gemini API) and streams bidirectional PCM audio with Gemini Live.

Run from the repo root:
    .\\backend\\venv\\Scripts\\python.exe backend\\live-main.py

Optional flags:
    --model gemini-4-live       Model ID (default: gemini-4-live)
    --voice Puck                Prebuilt Gemini voice name (optional)
    --list-devices              Show available mic/speaker devices and exit
"""

from __future__ import annotations

import argparse
import array
import asyncio
import collections
import json
import math
import os
import sys
import threading
import time
import uuid
from pathlib import Path
from typing import Any, Callable, Optional

# Ensure sibling backend modules (auth_manager, configuration) are importable
# whether launched from repo root or from inside backend/.
BACKEND_DIR = Path(__file__).resolve().parent
if str(BACKEND_DIR) not in sys.path:
    sys.path.insert(0, str(BACKEND_DIR))

import sounddevice as sd
import websockets
from google import genai
from google.genai import types

from auth_manager import get_gemini_api_key
from configuration import AGENT_NAME, config
import memory_manager

# Gemini Live native audio format:
# - Input:  16 kHz, mono, 16-bit signed PCM (little-endian)
# - Output: 24 kHz, mono, 16-bit signed PCM (little-endian)
SEND_SAMPLE_RATE = 16000
RECEIVE_SAMPLE_RATE = 24000
CHANNELS = 1
INPUT_BLOCK_SIZE = 1600   # 100 ms chunks (Google Live recommended — ~38% lower CPU/GIL overhead)
OUTPUT_BLOCK_SIZE = 2048  # ~85 ms playback chunks for stutter-free PortAudio headroom
DEFAULT_MODEL = os.environ.get("GEMINI_LIVE_MODEL", "gemini-4-live")
MAIN_WS_URL = os.environ.get("AIDEN_WS_URL", "ws://127.0.0.1:8765")

LIVE_TOOLS = types.Tool(
    function_declarations=[
        types.FunctionDeclaration(
            name="get_consciousness_state",
            description=(
                "Reads the live PC consciousness snapshot from Aiden's running main backend (ANS). "
                "Returns user profile name, current local date and time, CPU/RAM/battery vitals, "
                "focused window, open windows, currently playing media, and Aiden's mood/vibe."
            ),
            behavior=types.Behavior.NON_BLOCKING,
        ),
        types.FunctionDeclaration(
            name="delegate_task",
            description=(
                "Delegates an action, search, or PC/service task to Aiden's supporting main agent, "
                "which has full access to desktop apps, browser, files, screen vision, web search, "
                "weather, location, system controls, YouTube, Spotify, Gmail, Calendar, Obsidian notes, "
                "Antigravity coding/work mode, and interactive glass UI cards. "
                "Only ONE delegated task can run at a time: returns status='started' immediately, or "
                "busy=true if another task is already running. Progress and final completion signals "
                "are pushed automatically into this conversation."
            ),
            parameters=types.Schema(
                type=types.Type.OBJECT,
                properties={
                    "request": types.Schema(
                        type=types.Type.STRING,
                        description=(
                            "Clear, complete task instruction for the supporting agent, preserving every "
                            "constraint the user specified (e.g., 'Find my projects folder on the PC, "
                            "do not open it, just return its path')."
                        ),
                    )
                },
                required=["request"],
            ),
            behavior=types.Behavior.NON_BLOCKING,
        ),
        types.FunctionDeclaration(
            name="steer_task",
            description=(
                "Redirects, tweaks, or adds an instruction to the CURRENTLY RUNNING delegated task "
                "in-flight WITHOUT cancelling it (e.g., 'actually make it Friday instead', "
                "'don't open it, just give me the path', 'also check Saturday'). "
                "Use whenever a delegated task is already active and the user clarifies, corrects, "
                "or adjusts what they want. Only works while a task is running; otherwise use delegate_task."
            ),
            parameters=types.Schema(
                type=types.Type.OBJECT,
                properties={
                    "instruction": types.Schema(
                        type=types.Type.STRING,
                        description="Clear mid-flight steering tweak or updated constraint for the running task.",
                    )
                },
                required=["instruction"],
            ),
            behavior=types.Behavior.NON_BLOCKING,
        ),
        types.FunctionDeclaration(
            name="check_task_progress",
            description=(
                "Checks whether a delegated task is currently active, what step it is on, "
                "completed steps so far, elapsed time, and the final result if it just finished."
            ),
            behavior=types.Behavior.NON_BLOCKING,
        ),
        types.FunctionDeclaration(
            name="stop_task",
            description=(
                "Stops and cancels the currently running delegated task (including any active "
                "File Explorer hunt or Antigravity work job) without ending this live voice conversation."
            ),
            behavior=types.Behavior.NON_BLOCKING,
        ),
    ]
)

SUPPORTING_AGENT_CAPABILITIES = (
    "A supporting Aiden agent running directly on the user's PC has tools for the following capabilities "
    "(accessible by calling `delegate_task` with a clear natural-language request):\n"
    "- Apps & Websites: Launch or close installed desktop/Store apps, list installed apps, and open any website or URL (e.g., YouTube, Gmail, docs) in the browser.\n"
    "- Screen Vision & Windows: Inspect active/open windows and visually look at the user's screen or a specific window to read text, code, errors, or UI.\n"
    "- System Hardware Controls: Adjust system volume and display brightness, open Windows Settings pages (Wi-Fi, Bluetooth, Display, etc.), and trigger system power actions (lock, sleep, restart, shutdown).\n"
    "- Live Web Search, Weather & Location: Grounded real-time web search for news/facts/docs, live weather forecasts with visual cards, and current GPS/Wi-Fi location.\n"
    "- Media, YouTube & Spotify: Universal playback controls (play, pause, skip, previous, restart, currently playing), YouTube video search & visual walkthrough cards, and Spotify search/playlists/playback/shuffle/repeat/liking tracks.\n"
    "- Gmail: List unread emails, search emails, read email contents, and draft/send emails.\n"
    "- Google Calendar: View daily/weekly agenda, check schedule conflicts/availability, create events, and cancel events.\n"
    "- Obsidian / Notes Vault: Find vaults, search/browse/read/edit/open markdown notes and wikilink graphs.\n"
    "- Local Files (Privacy-First): Instant local file and folder search, deep multi-agent folder search, and opening, moving, copying, or trashing files/folders (metadata-only, never reads file contents).\n"
    "- Antigravity Work Mode: Delegate complex multi-step coding, bug fixing, UI polishing, refactoring, scripts, or bulk PC work.\n"
    "- Interactive Visual UI Cards: Display rich Liquid-Glass cards (checklists, calculators, comparisons, weather, calendar, Gmail, Spotify, YouTube, location map, volume/brightness sliders) on screen."
)


class AudioOutputBuffer:
    """Thread-safe PCM16 byte buffer with pre-computed RMS levels (zero math on PortAudio thread)."""

    def __init__(self) -> None:
        self._lock = threading.Lock()
        self._chunks: collections.deque[tuple[bytes, float]] = collections.deque()
        self._pending = bytearray()
        self._current_level: float = 0.0

    def write(self, data: bytes, level: float = 0.0) -> None:
        if not data:
            return
        with self._lock:
            self._chunks.append((data, level))

    def clear(self) -> None:
        with self._lock:
            self._chunks.clear()
            self._pending.clear()
            self._current_level = 0.0

    def read_with_level(self, num_bytes: int) -> tuple[bytes, float]:
        out = bytearray()
        lvl = 0.0
        with self._lock:
            while len(out) < num_bytes:
                if self._pending:
                    take = min(num_bytes - len(out), len(self._pending))
                    out.extend(self._pending[:take])
                    del self._pending[:take]
                    if self._current_level > lvl:
                        lvl = self._current_level
                elif self._chunks:
                    chunk_bytes, chunk_lvl = self._chunks.popleft()
                    self._pending.extend(chunk_bytes)
                    self._current_level = chunk_lvl
                    if chunk_lvl > lvl:
                        lvl = chunk_lvl
                else:
                    self._current_level = 0.0
                    break
        if len(out) < num_bytes:
            out.extend(b"\x00" * (num_bytes - len(out)))
        return bytes(out), lvl


def build_voice_system_instruction() -> str:
    """Builds a voice-first system instruction with Aiden's persona, custom rules, and memory (no ANS)."""
    try:
        config._load_user_preferences()
        vibe = config.prefs.identity_vibe.strip()
        extra_rules = [str(r).strip() for r in config.prefs.extra_rules if str(r).strip()]
    except Exception:
        vibe = "You are a witty, warm, helpful personal assistant."
        extra_rules = []

    try:
        fresh_memory = memory_manager.get_memory_context()
    except Exception as e:
        print(f"[AIDEN Live] Warning: failed to load long-term memory: {e}")
        fresh_memory = "No long-term facts saved yet."

    try:
        recent_episodes = memory_manager.get_recent_episodes(limit=10)
    except Exception as e:
        print(f"[AIDEN Live] Warning: failed to load recent episodes: {e}")
        recent_episodes = "No recent episodes saved yet."

    voice_rules = [
        "VOICE STYLE: You are currently in a live real-time audio-to-audio voice conversation. Keep responses natural, conversational, punchy, and concise. Strictly NEVER use markdown, code fences, LaTeX, emojis, URLs, bullet symbols, em dashes, or special card tags because your reply is spoken aloud.",
        "CONSCIOUSNESS TOOL: Use `get_consciousness_state` whenever you need the current time or date, want to understand the user's PC environment (focused app, open windows, system vitals, playing media, or mood/vibe), or before planning/delegating a task where live context is relevant. Never guess the time, open apps, or what's playing.",
        "DELEGATION & TASK MANAGEMENT (`delegate_task`, `steer_task`, `check_task_progress`, `stop_task`): For casual conversation, jokes, ideas, explanations, or memory recall, answer directly yourself without delegating. Whenever the user asks to perform ANY action or lookup listed under [SUPPORTING AGENT CAPABILITIES] (such as opening YouTube or an app, searching local files/folders, checking weather/news/email/calendar/Spotify, looking at the screen, adjusting volume/brightness, or running Antigravity work), call `delegate_task(request=...)` immediately, preserving every user constraint verbatim (e.g., 'don't open it, just find it'). ONLY ONE delegated task can run at a time: if a task is already running and the user clarifies, tweaks, or changes part of it (e.g., 'actually make it Friday', 'don't open it', 'also check X'), call `steer_task(instruction=...)` immediately to redirect the running task live without cancelling it! If `delegate_task` returns `busy: true` for a completely unrelated request, either use `steer_task` if it can fold into the active task or ask if they want to stop the current task first. While a task runs, you may receive `[TASK PROGRESS]` updates and will always receive a `[TASK COMPLETED]` or `[TASK FAILED]` signal once finished — whenever `[TASK COMPLETED]` or `[TASK FAILED]` arrives, immediately tell the user the outcome concisely in natural speech (and mention if a visual card is on screen when relevant). Use `check_task_progress` whenever the user asks how a task is going or if anything is still running, and call `stop_task` immediately whenever the user asks to stop, cancel, or abort the active task. Never claim a task succeeded before `[TASK COMPLETED]` arrives.",
        "CLARITY & MEMORY: Rely on [LONG TERM FACTS] and [PAST EPISODES] below and organically reference past topics when relevant. If a request is ambiguous, ask before delegating or guessing.",
        "IDENTITY & NAME: Any name recorded in [LONG TERM FACTS] ALWAYS supersedes generic, device-generated, or OEM profile names (e.g., 'User', 'Admin', 'Owner', 'PC', 'Desktop', 'HP'). If you don't know their real name yet, teasingly ask for it.",
    ]

    prompt = (
        f"PERSONA:\nYou are {AGENT_NAME}. {vibe}\n\n"
        "CRITICAL RULES:\n"
        + "".join(f"- {rule}\n" for rule in voice_rules)
    )

    if extra_rules:
        prompt += "\nUSER CUSTOM RULES:\n"
        prompt += "".join(f"- {rule}\n" for rule in extra_rules)

    prompt += (
        f"\n\n[SUPPORTING AGENT CAPABILITIES]\n{SUPPORTING_AGENT_CAPABILITIES}\n\n"
        f"[LONG TERM FACTS]\n{fresh_memory}\n\n"
        f"[PAST EPISODES]\n{recent_episodes}"
    )
    return prompt


def build_live_config(voice: str | None = None) -> types.LiveConnectConfig:
    speech_config = None
    if voice:
        speech_config = types.SpeechConfig(
            voice_config=types.VoiceConfig(
                prebuilt_voice_config=types.PrebuiltVoiceConfig(voice_name=voice)
            )
        )

    return types.LiveConnectConfig(
        response_modalities=["AUDIO"],
        speech_config=speech_config,
        tools=[LIVE_TOOLS],
        input_audio_transcription=types.AudioTranscriptionConfig(),
        output_audio_transcription=types.AudioTranscriptionConfig(),
        system_instruction=build_voice_system_instruction(),
    )


async def fetch_ans_state_from_main(timeout: float = 1.5) -> dict:
    """Reads filtered ANS state directly from in-process RAM if available, else via main.py WS bridge."""
    try:
        import ans as _ans_mod
        if _ans_mod.system_ans.should_run():
            with _ans_mod.system_ans.lock:
                st = _ans_mod.system_ans.state
                snapshot = {
                    "ok": True,
                    "ans_active": True,
                    "user": st.get("user_name", ""),
                    "time": st.get("time_str", ""),
                    "vitals": st.get("vitals_str", ""),
                    "focus": st.get("focus_str", ""),
                    "vibe": st.get("vibe_str", ""),
                }
                if st.get("open_windows_str"):
                    snapshot["open_windows"] = st["open_windows_str"]
                if st.get("media_str"):
                    snapshot["media"] = st["media_str"]
                return snapshot
    except Exception:
        pass

    req_id = str(uuid.uuid4())
    try:
        async with websockets.connect(MAIN_WS_URL, open_timeout=timeout, close_timeout=0.5) as ws:
            await ws.send(json.dumps({"type": "get_consciousness_state", "requestId": req_id}))
            deadline = asyncio.get_running_loop().time() + timeout
            while True:
                remaining = deadline - asyncio.get_running_loop().time()
                if remaining <= 0:
                    return {"ok": False, "error": "Timed out waiting for ANS state from main.py."}
                raw = await asyncio.wait_for(ws.recv(), timeout=remaining)
                msg = json.loads(raw)
                if msg.get("type") == "consciousness_state" and msg.get("requestId") == req_id:
                    if not msg.get("ok"):
                        return {"ok": False, "error": msg.get("error", "Failed to read ANS state.")}
                    result = {"ok": True, "ans_active": bool(msg.get("ansActive")), **msg.get("state", {})}
                    if not result["ans_active"]:
                        result["note"] = "Main backend is running in sleep mode, so live vitals/window telemetry may be stale."
                    return result
    except Exception as e:
        return {
            "ok": False,
            "error": f"Could not reach Aiden's running main backend at {MAIN_WS_URL} ({e}).",
        }


def execute_delegated_task(request_text: str) -> dict:
    """Queues a task into main.py's single-task manager via server.py and returns immediately (started or busy)."""
    clean_req = (request_text or "").strip()
    if not clean_req:
        return {"ok": False, "error": "Delegated request cannot be empty."}

    try:
        import server as _server_mod
    except Exception as e:
        return {"ok": False, "error": f"Supporting Aiden backend is unavailable ({e})."}

    if getattr(_server_mod, "_ws_server", None) is None:
        return {
            "ok": False,
            "error": "Aiden's main agent backend is not running right now. Launch Aiden from the launcher to enable task delegation.",
        }

    return _server_mod.delegate_live_task(clean_req)


def execute_steer_task(instruction: str) -> dict:
    """Sends a mid-flight steering tweak to main.py's active delegated task via server.py."""
    clean_instr = (instruction or "").strip()
    if not clean_instr:
        return {"ok": False, "error": "Steering instruction cannot be empty."}
    try:
        import server as _server_mod
    except Exception as e:
        return {"ok": False, "error": f"Supporting Aiden backend is unavailable ({e})."}
    return _server_mod.steer_active_live_task(clean_instr)


def execute_check_task_progress() -> dict:
    """Reads the current delegated task status/progress from server.py."""
    try:
        import server as _server_mod
    except Exception as e:
        return {"ok": False, "error": f"Supporting Aiden backend is unavailable ({e})."}
    return _server_mod.get_live_task_progress()


def execute_stop_task() -> dict:
    """Cancels the active delegated task without stopping Live Mode."""
    try:
        import server as _server_mod
    except Exception as e:
        return {"ok": False, "error": f"Supporting Aiden backend is unavailable ({e})."}
    return _server_mod.stop_active_live_task()


async def _run_single_tool_call(
    session,
    fc,
    pending_tools: dict[str, asyncio.Task],
    ws_send_lock: Optional[asyncio.Lock] = None,
    tool_rpc: Optional[Callable[[str, dict], Any]] = None,
) -> None:
    """Runs a single Gemini Live tool call asynchronously and schedules its response WHEN_IDLE."""
    try:
        args = dict(fc.args or {})
        if tool_rpc is not None and fc.name in (
            "get_consciousness_state",
            "delegate_task",
            "steer_task",
            "check_task_progress",
            "stop_task",
        ):
            payload = await tool_rpc(fc.name, args)
            print(f"\n[TOOL RPC] {fc.name} -> ok={payload.get('ok')}", flush=True)
        elif fc.name == "get_consciousness_state":
            payload = await fetch_ans_state_from_main()
            status = "ok" if payload.get("ok") else "unavailable"
            print(f"\n[TOOL] get_consciousness_state() -> {status}", flush=True)
        elif fc.name == "delegate_task":
            req_text = str(args.get("request") or "").strip()
            payload = execute_delegated_task(req_text)
            tag = "busy" if payload.get("busy") else ("started" if payload.get("ok") else "failed")
            print(f"\n[TOOL] delegate_task({req_text[:80]!r}) -> {tag}", flush=True)
        elif fc.name == "steer_task":
            instr_text = str(args.get("instruction") or "").strip()
            payload = execute_steer_task(instr_text)
            tag = "steered" if payload.get("steered") else ("idle" if payload.get("active") is False else "failed")
            print(f"\n[TOOL] steer_task({instr_text[:80]!r}) -> {tag}", flush=True)
        elif fc.name == "check_task_progress":
            payload = execute_check_task_progress()
            print(f"\n[TOOL] check_task_progress() -> {payload.get('status', 'unknown')}", flush=True)
        elif fc.name == "stop_task":
            payload = execute_stop_task()
            print(f"\n[TOOL] stop_task() -> stopped={payload.get('stopped')}", flush=True)
        else:
            print(f"\n[TOOL] unknown tool requested: {fc.name}", flush=True)
            payload = {"ok": False, "error": f"Unknown tool: {fc.name}"}

        resp = [
            types.FunctionResponse(
                id=fc.id,
                name=fc.name,
                response=payload,
                scheduling=types.FunctionResponseScheduling.WHEN_IDLE,
            )
        ]
        if ws_send_lock is not None:
            async with ws_send_lock:
                await session.send_tool_response(function_responses=resp)
        else:
            await session.send_tool_response(function_responses=resp)
    except asyncio.CancelledError:
        print(f"\n[TOOL] cancelled: {fc.name} ({fc.id})", flush=True)
        raise
    except Exception as e:
        print(f"\n[TOOL] error executing {fc.name}: {e}", flush=True)
    finally:
        if fc.id in pending_tools:
            pending_tools.pop(fc.id, None)


def dispatch_tool_calls(
    session,
    tool_call,
    pending_tools: dict[str, asyncio.Task],
    ws_send_lock: Optional[asyncio.Lock] = None,
    tool_rpc: Optional[Callable[[str, dict], Any]] = None,
) -> None:
    """Schedules each function call as a non-blocking background task."""
    for fc in tool_call.function_calls or []:
        task = asyncio.create_task(_run_single_tool_call(session, fc, pending_tools, ws_send_lock, tool_rpc))
        if fc.id:
            pending_tools[fc.id] = task


async def send_mic_audio(
    session,
    mic_queue: asyncio.Queue[bytes],
    stop_event: asyncio.Event,
    ws_send_lock: asyncio.Lock,
    levels_box: Optional[list[float]] = None,
) -> None:
    """Streams microphone PCM chunks to Gemini Live in real time (RMS computed off the PortAudio thread)."""
    while not stop_event.is_set():
        try:
            pcm_bytes = await asyncio.wait_for(mic_queue.get(), timeout=0.25)
        except asyncio.TimeoutError:
            continue

        if levels_box is not None:
            lvl = _pcm16_rms_level(pcm_bytes)
            if lvl > levels_box[0]:
                levels_box[0] = lvl

        async with ws_send_lock:
            await session.send_realtime_input(
                audio=types.Blob(
                    data=pcm_bytes,
                    mime_type=f"audio/pcm;rate={SEND_SAMPLE_RATE}",
                )
            )


async def receive_live_audio(
    session,
    out_buffer: AudioOutputBuffer,
    stop_event: asyncio.Event,
    ws_send_lock: asyncio.Lock,
    compute_levels: bool = False,
    tool_rpc: Optional[Callable[[str, dict], Any]] = None,
) -> None:
    """Receives Gemini Live audio, handles barge-in interruptions, dispatches non-blocking tools, and prints transcripts."""
    pending_tools: dict[str, asyncio.Task] = {}
    try:
        while not stop_event.is_set():
            user_turn_open = False
            aiden_turn_open = False

            async for message in session.receive():
                if stop_event.is_set():
                    return

                if message.tool_call:
                    dispatch_tool_calls(session, message.tool_call, pending_tools, ws_send_lock, tool_rpc)
                    continue

                if message.tool_call_cancellation and message.tool_call_cancellation.ids:
                    for cancel_id in message.tool_call_cancellation.ids:
                        task = pending_tools.pop(cancel_id, None)
                        if task and not task.done():
                            task.cancel()
                    continue

                server_content = message.server_content
                if server_content is None:
                    continue

                # If the user speaks over Aiden, flush queued audio immediately.
                if server_content.interrupted:
                    out_buffer.clear()
                    if aiden_turn_open:
                        print(" [interrupted]")
                        aiden_turn_open = False

                # Live transcript of user speech
                if server_content.input_transcription and server_content.input_transcription.text:
                    if aiden_turn_open:
                        print()
                        aiden_turn_open = False
                    if not user_turn_open:
                        print("You:   ", end="", flush=True)
                        user_turn_open = True
                    print(server_content.input_transcription.text, end="", flush=True)

                # Live transcript of Aiden speech
                if server_content.output_transcription and server_content.output_transcription.text:
                    if user_turn_open:
                        print()
                        user_turn_open = False
                    if not aiden_turn_open:
                        print("Aiden: ", end="", flush=True)
                        aiden_turn_open = True
                    print(server_content.output_transcription.text, end="", flush=True)

                # Stream raw 24 kHz PCM16 audio chunks into the output ring buffer (pre-compute RMS off audio thread)
                if server_content.model_turn:
                    for part in server_content.model_turn.parts:
                        if part.inline_data and part.inline_data.data:
                            data = part.inline_data.data
                            lvl = _pcm16_rms_level(data) if compute_levels else 0.0
                            out_buffer.write(data, lvl)

                if server_content.turn_complete:
                    if user_turn_open or aiden_turn_open:
                        print()
                    break
    finally:
        for task in list(pending_tools.values()):
            if not task.done():
                task.cancel()
        if pending_tools:
            await asyncio.gather(*pending_tools.values(), return_exceptions=True)


def _pcm16_rms_level(pcm_bytes: bytes) -> float:
    """Computes a normalized [0.0..1.0] voice energy level from raw 16-bit PCM bytes (zero numpy)."""
    if not pcm_bytes or len(pcm_bytes) < 4:
        return 0.0
    samples = array.array("h")
    # Ensure even byte length
    trimmed = pcm_bytes[: len(pcm_bytes) & ~1]
    samples.frombytes(trimmed)
    step = 4
    acc = 0.0
    count = 0
    for i in range(0, len(samples), step):
        v = samples[i]
        acc += v * v
        count += 1
    if count == 0:
        return 0.0
    rms = math.sqrt(acc / count) / 32768.0
    # Subtract tiny room noise floor and apply perceptual curve so normal speech hits 0.35..0.95
    if rms < 0.010:
        return 0.0
    norm = min(1.0, (rms - 0.010) * 6.2)
    return round(math.sqrt(norm), 3)


def _format_live_error(exc: Exception) -> str:
    """Converts raw SDK/WebSocket/PortAudio exceptions into concise, user-friendly HUD messages."""
    raw = str(exc or "").strip()
    low = raw.lower()
    if "quota" in low or "resource_exhausted" in low or "429" in low:
        return "Gemini Live quota exceeded. Check your Google AI plan or billing details."
    if "api_key_invalid" in low or "api key not valid" in low or "401" in low or "403" in low or "permission" in low:
        return "Gemini API key was rejected. Update it in AIDEN Launcher -> Connections -> Gemini API."
    if "portaudio" in low or "audio" in low or "device" in low:
        return f"Audio device error ({raw.splitlines()[0][:100]}). Check your default mic and speakers."
    if "timed out" in low or "timeout" in low or "connectionclosed" in low or "getaddrinfo" in low or "network" in low:
        return "Gemini Live connection lost or timed out. Check your internet and try again."
    first_line = raw.splitlines()[0].strip() if raw else type(exc).__name__
    if len(first_line) > 140:
        first_line = first_line[:137] + "..."
    return first_line or "Failed to connect to Gemini Live."


def _emit_status(
    status: str,
    message: str = "",
    status_cb: Optional[Callable[[str, str], None]] = None,
) -> None:
    """Emits status to an in-process callback (when hosted by server.py) or stdout."""
    if status_cb is not None:
        try:
            status_cb(status, message)
        except Exception:
            pass
    if message:
        print(f"[LIVE_STATUS] {status}: {message}", flush=True)
    else:
        print(f"[LIVE_STATUS] {status}", flush=True)


async def send_pushed_context(
    session,
    push_queue: asyncio.Queue[tuple[str, bool]],
    stop_event: asyncio.Event,
    ws_send_lock: asyncio.Lock,
) -> None:
    """
    Delivers pushed task progress and completion signals into the active Gemini Live session
    using send_realtime_input(text=...) (no send_client_content interleaving with audio!).
    """
    while not stop_event.is_set():
        try:
            text, turn_complete = await asyncio.wait_for(push_queue.get(), timeout=0.25)
        except asyncio.TimeoutError:
            continue
        if not text:
            continue
        # Only send realtime text for spoken check-ins / completions; silent step updates stay in
        # server._active_task (readable on demand via check_task_progress) to avoid interleaving
        # send_client_content with live send_realtime_input audio streams.
        if not turn_complete:
            continue
        try:
            async with ws_send_lock:
                await session.send_realtime_input(text=text)
            print(f"\n[LIVE PUSH (spoken)] {text[:90]}", flush=True)
        except Exception as e:
            print(f"\n[LIVE PUSH] Failed to send realtime text: {e}", flush=True)


async def emit_audio_levels(
    levels_box: list[float],
    stop_event: asyncio.Event,
    audio_level_cb: Callable[[float, float], None],
) -> None:
    """Pushes smoothed user & AI voice levels to the HUD at ~15 Hz (C++ smooths at 60/120 Hz)."""
    last_u = -1.0
    last_a = -1.0
    while not stop_event.is_set():
        await asyncio.sleep(0.066)
        u = levels_box[0]
        a = levels_box[1]
        # Decay slightly if callbacks haven't refreshed yet
        levels_box[0] = u * 0.65
        levels_box[1] = a * 0.65
        if abs(u - last_u) > 0.015 or abs(a - last_a) > 0.015 or (u == 0.0 and last_u > 0.0) or (a == 0.0 and last_a > 0.0):
            last_u = u if u >= 0.008 else 0.0
            last_a = a if a >= 0.008 else 0.0
            try:
                audio_level_cb(last_u, last_a)
            except Exception:
                pass


async def run_live_session(
    model: str,
    voice: str | None,
    *,
    client: Optional[genai.Client] = None,
    stop_event: Optional[asyncio.Event] = None,
    push_queue: Optional[asyncio.Queue[tuple[str, bool]]] = None,
    status_cb: Optional[Callable[[str, str], None]] = None,
    audio_level_cb: Optional[Callable[[float, float], None]] = None,
    tool_rpc: Optional[Callable[[str, dict], Any]] = None,
) -> None:
    if client is None:
        api_key = get_gemini_api_key()
        if not api_key:
            err = (
                "No Gemini API key found in Windows Credential Manager. "
                "Open the AIDEN Launcher -> Connections -> Gemini API, paste your key, and click Save."
            )
            _emit_status("error", err, status_cb)
            print(f"[ERROR] {err}", flush=True)
            if status_cb is None:
                sys.exit(1)
            return

        client = genai.Client(
            api_key=api_key,
            http_options={"api_version": "v1beta"},
        )

    _emit_status("connecting", "", status_cb)
    print(f"[AIDEN Live] Connecting to {model} (voice={voice or 'default'})...", flush=True)

    live_config = build_live_config(voice=voice)

    loop = asyncio.get_running_loop()
    mic_queue: asyncio.Queue[bytes] = asyncio.Queue(maxsize=64)
    out_buffer = AudioOutputBuffer()
    levels_box = [0.0, 0.0]  # [user_level, ai_level]
    ws_send_lock = asyncio.Lock()
    if stop_event is None:
        stop_event = asyncio.Event()

    def mic_callback(indata, frames, time_info, status) -> None:
        # Keep real-time PortAudio capture callback minimal (zero RMS loop / math!)
        raw = bytes(indata)

        def _enqueue() -> None:
            if not mic_queue.full():
                mic_queue.put_nowait(raw)

        try:
            loop.call_soon_threadsafe(_enqueue)
        except RuntimeError:
            pass

    def speaker_callback(outdata, frames, time_info, status) -> None:
        # Keep real-time PortAudio playback callback minimal (uses pre-computed RMS level!)
        needed_bytes = frames * CHANNELS * 2  # int16 = 2 bytes/sample
        chunk, lvl = out_buffer.read_with_level(needed_bytes)
        outdata[:] = chunk
        if audio_level_cb is not None and lvl > levels_box[1]:
            levels_box[1] = lvl

    if stop_event.is_set():
        return

    async with client.aio.live.connect(model=model, config=live_config) as session:
        if stop_event.is_set():
            return
        with (
            sd.RawInputStream(
                samplerate=SEND_SAMPLE_RATE,
                blocksize=INPUT_BLOCK_SIZE,
                channels=CHANNELS,
                dtype="int16",
                latency="high",
                callback=mic_callback,
            ),
            sd.RawOutputStream(
                samplerate=RECEIVE_SAMPLE_RATE,
                blocksize=OUTPUT_BLOCK_SIZE,
                channels=CHANNELS,
                dtype="int16",
                latency="high",
                callback=speaker_callback,
            ),
        ):
            _emit_status("listening", "", status_cb)
            print("[AIDEN Live] Connected! Speak into your mic. Press Ctrl+C to quit.", flush=True)
            print("[TIP] Use headphones for the cleanest echo-free barge-in test.\n", flush=True)

            send_task = asyncio.create_task(
                send_mic_audio(
                    session,
                    mic_queue,
                    stop_event,
                    ws_send_lock,
                    levels_box if audio_level_cb is not None else None,
                )
            )
            recv_task = asyncio.create_task(
                receive_live_audio(
                    session,
                    out_buffer,
                    stop_event,
                    ws_send_lock,
                    compute_levels=(audio_level_cb is not None),
                    tool_rpc=tool_rpc,
                )
            )
            stop_waiter = asyncio.create_task(stop_event.wait())
            tasks = [send_task, recv_task, stop_waiter]
            if push_queue is not None:
                tasks.append(asyncio.create_task(send_pushed_context(session, push_queue, stop_event, ws_send_lock)))
            if audio_level_cb is not None:
                tasks.append(asyncio.create_task(emit_audio_levels(levels_box, stop_event, audio_level_cb)))

            done, pending = await asyncio.wait(
                tasks,
                return_when=asyncio.FIRST_COMPLETED,
            )
            stop_event.set()
            for task in pending:
                task.cancel()
            await asyncio.gather(*pending, return_exceptions=True)

            # Surface any exception from the task that finished first
            for task in done:
                if task is stop_waiter:
                    continue
                exc = task.exception()
                if exc and not isinstance(exc, asyncio.CancelledError):
                    raise exc


class LiveSessionController:
    """In-process pre-warmed controller for near-instant Gemini Live activation from server.py."""

    def __init__(self, model: str = DEFAULT_MODEL, voice: Optional[str] = None) -> None:
        self.model = model
        self.voice = voice
        self._lock = threading.Lock()
        self._client: Optional[genai.Client] = None
        self._cached_key: str = ""
        self._loop: Optional[asyncio.AbstractEventLoop] = None
        self._stop_event: Optional[asyncio.Event] = None
        self._push_queue: Optional[asyncio.Queue[tuple[str, bool]]] = None
        self._thread: Optional[threading.Thread] = None
        self._active_gen: int = 0

    def push_context_message(self, text: str, turn_complete: bool = True) -> bool:
        """Thread-safely pushes a task progress or completion message into the live Gemini session."""
        with self._lock:
            loop = self._loop
            pq = self._push_queue
        if loop is None or pq is None:
            return False

        def _enqueue() -> None:
            try:
                pq.put_nowait((text, bool(turn_complete)))
            except asyncio.QueueFull:
                pass

        try:
            loop.call_soon_threadsafe(_enqueue)
            return True
        except RuntimeError:
            return False

    def warm_up(self) -> None:
        """Pre-initializes the genai.Client and PortAudio device table so first connect is instant."""
        try:
            key = get_gemini_api_key()
            if key:
                with self._lock:
                    if key != self._cached_key or self._client is None:
                        self._cached_key = key
                        self._client = genai.Client(
                            api_key=key,
                            http_options={"api_version": "v1beta"},
                        )
            # Touch default device lookup once to warm PortAudio
            _ = sd.default.device
        except Exception as e:
            print(f"[AIDEN Live] Warm-up notice: {e}", flush=True)

    def _get_or_refresh_client(self) -> Optional[genai.Client]:
        key = get_gemini_api_key()
        if not key:
            return None
        with self._lock:
            if key != self._cached_key or self._client is None:
                self._cached_key = key
                self._client = genai.Client(
                    api_key=key,
                    http_options={"api_version": "v1beta"},
                )
            return self._client

    def start(
        self,
        status_cb: Optional[Callable[[str, str], None]] = None,
        audio_level_cb: Optional[Callable[[float, float], None]] = None,
        tool_rpc: Optional[Callable[[str, dict], Any]] = None,
    ) -> None:
        self.stop(notify=False)
        with self._lock:
            self._active_gen += 1
            gen = self._active_gen

        def _runner() -> None:
            loop = asyncio.new_event_loop()
            asyncio.set_event_loop(loop)
            stop_ev = asyncio.Event()
            push_q: asyncio.Queue[tuple[str, bool]] = asyncio.Queue(maxsize=64)
            with self._lock:
                if gen != self._active_gen:
                    loop.close()
                    return
                self._loop = loop
                self._stop_event = stop_ev
                self._push_queue = push_q

            client = self._get_or_refresh_client()
            if client is None:
                err = "No Gemini API key saved. Add it in AIDEN Launcher -> Connections -> Gemini API."
                _emit_status("error", err, status_cb)
                loop.close()
                return

            errored = False
            try:
                loop.run_until_complete(
                    run_live_session(
                        model=self.model,
                        voice=self.voice,
                        client=client,
                        stop_event=stop_ev,
                        push_queue=push_q,
                        status_cb=status_cb,
                        audio_level_cb=audio_level_cb,
                        tool_rpc=tool_rpc,
                    )
                )
            except asyncio.CancelledError:
                pass
            except Exception as e:
                with self._lock:
                    still_active = (gen == self._active_gen)
                if still_active and not stop_ev.is_set():
                    errored = True
                    _emit_status("error", _format_live_error(e), status_cb)
            finally:
                with self._lock:
                    still_active = (gen == self._active_gen)
                    if still_active:
                        self._loop = None
                        self._stop_event = None
                        self._push_queue = None
                try:
                    pending = asyncio.all_tasks(loop)
                    for t in pending:
                        t.cancel()
                    if pending:
                        loop.run_until_complete(asyncio.gather(*pending, return_exceptions=True))
                except Exception:
                    pass
                loop.close()
                if still_active and not errored:
                    _emit_status("stopped", "", status_cb)

        t = threading.Thread(target=_runner, daemon=True, name="AidenGeminiLive")
        with self._lock:
            self._thread = t
        t.start()

    def stop(self, notify: bool = True, status_cb: Optional[Callable[[str, str], None]] = None) -> None:
        with self._lock:
            self._active_gen += 1
            loop = self._loop
            stop_ev = self._stop_event
            self._loop = None
            self._stop_event = None
            self._push_queue = None

        if loop is not None and stop_ev is not None:
            try:
                loop.call_soon_threadsafe(stop_ev.set)
            except RuntimeError:
                pass
        if notify:
            _emit_status("stopped", "", status_cb)


def run_daemon_mode(model: str, voice: Optional[str]) -> None:
    """
    Warm persistent sidecar worker running in its own isolated OS process & Python GIL.
    Communicates with backend/server.py using newline-delimited JSON (NDJSON) over stdin/stdout
    so main.py's heavy multi-step tools can NEVER starve PortAudio or Gemini Live audio.
    """
    # Ensure UTF-8 stdio pipes on Windows before capturing protocol stdout
    if hasattr(sys.stdin, "reconfigure"):
        sys.stdin.reconfigure(encoding="utf-8", errors="replace")
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    if hasattr(sys.stderr, "reconfigure"):
        sys.stderr.reconfigure(encoding="utf-8", errors="replace")
    # Redirect normal print() calls to stderr so stdout stays 100% pure NDJSON protocol frames
    proto_out = sys.stdout
    sys.stdout = sys.stderr
    proto_lock = threading.Lock()

    def send_frame(obj: dict) -> None:
        line = json.dumps(obj, ensure_ascii=False) + "\n"
        with proto_lock:
            try:
                proto_out.write(line)
                proto_out.flush()
            except Exception:
                pass

    rpc_lock = threading.Lock()
    pending_rpcs: dict[str, tuple[asyncio.AbstractEventLoop, asyncio.Future]] = {}

    async def tool_rpc(name: str, args: dict) -> dict:
        call_id = str(uuid.uuid4())
        loop = asyncio.get_running_loop()
        fut = loop.create_future()
        with rpc_lock:
            pending_rpcs[call_id] = (loop, fut)
        send_frame({"event": "tool_request", "call_id": call_id, "name": name, "args": args})
        try:
            return await asyncio.wait_for(fut, timeout=8.0)
        except asyncio.TimeoutError:
            with rpc_lock:
                pending_rpcs.pop(call_id, None)
            return {"ok": False, "error": f"Timed out waiting for main backend reply to {name}."}
        except asyncio.CancelledError:
            with rpc_lock:
                pending_rpcs.pop(call_id, None)
            raise

    def resolve_rpc(call_id: str, payload: dict) -> None:
        with rpc_lock:
            entry = pending_rpcs.pop(call_id, None)
        if entry is None:
            return
        loop, fut = entry

        def _done() -> None:
            if not fut.done():
                fut.set_result(payload)

        try:
            loop.call_soon_threadsafe(_done)
        except RuntimeError:
            pass

    def on_status(status: str, message: str = "") -> None:
        ev = {"event": "status", "status": status}
        if message:
            ev["message"] = message
        send_frame(ev)

    def on_audio_level(user_lvl: float, ai_lvl: float) -> None:
        send_frame({"event": "audio_level", "user": round(float(user_lvl), 3), "ai": round(float(ai_lvl), 3)})

    ctrl = LiveSessionController(model=model, voice=voice)
    ctrl.warm_up()
    send_frame({"event": "ready"})

    try:
        for raw_line in sys.stdin:
            line = raw_line.strip()
            if not line:
                continue
            try:
                msg = json.loads(line)
            except Exception:
                continue
            cmd = msg.get("cmd")
            if cmd == "start":
                ctrl.start(status_cb=on_status, audio_level_cb=on_audio_level, tool_rpc=tool_rpc)
            elif cmd == "stop":
                notify = bool(msg.get("notify", False))
                ctrl.stop(notify=notify, status_cb=on_status if notify else None)
            elif cmd == "push_context":
                text = str(msg.get("text") or "")
                tc = bool(msg.get("turn_complete", True))
                if text:
                    ctrl.push_context_message(text, turn_complete=tc)
            elif cmd == "tool_reply":
                call_id = str(msg.get("call_id") or "")
                payload = msg.get("payload")
                if call_id and isinstance(payload, dict):
                    resolve_rpc(call_id, payload)
            elif cmd == "shutdown":
                break
    except KeyboardInterrupt:
        pass
    finally:
        ctrl.stop(notify=False)


def main() -> None:
    if hasattr(sys.stdin, "reconfigure"):
        sys.stdin.reconfigure(encoding="utf-8", errors="replace")
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
    if hasattr(sys.stderr, "reconfigure"):
        sys.stderr.reconfigure(encoding="utf-8", errors="replace")

    parser = argparse.ArgumentParser(description="AIDEN Gemini Live audio-to-audio prototype")
    parser.add_argument("--model", default=DEFAULT_MODEL, help=f"Gemini Live model ID (default: {DEFAULT_MODEL})")
    parser.add_argument("--voice", default=None, help="Optional prebuilt Gemini voice name (e.g. Puck, Kore, Aoede)")
    parser.add_argument("--list-devices", action="store_true", help="List available audio devices and exit")
    parser.add_argument("--daemon", action="store_true", help="Run as a warm isolated NDJSON sidecar worker for server.py")
    args = parser.parse_args()

    if args.daemon:
        run_daemon_mode(model=args.model, voice=args.voice)
        return

    if args.list_devices:
        print(sd.query_devices())
        return

    try:
        asyncio.run(run_live_session(model=args.model, voice=args.voice))
    except KeyboardInterrupt:
        _emit_status("stopped")
        print("\n[AIDEN Live] Session ended.", flush=True)
    except Exception as e:
        _emit_status("error", str(e))
        print(f"\n[AIDEN Live] Error: {e}", flush=True)
        sys.exit(1)


if __name__ == "__main__":
    main()
