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
import asyncio
import collections
import json
import os
import sys
import threading
import uuid
from pathlib import Path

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
INPUT_BLOCK_SIZE = 1024  # ~64 ms chunks for low latency
OUTPUT_BLOCK_SIZE = 1024  # ~42 ms playback callback
DEFAULT_MODEL = os.environ.get("GEMINI_LIVE_MODEL", "gemini-4-live")
MAIN_WS_URL = os.environ.get("AIDEN_WS_URL", "ws://127.0.0.1:8765")

CONSCIOUSNESS_TOOL = types.Tool(
    function_declarations=[
        types.FunctionDeclaration(
            name="get_consciousness_state",
            description=(
                "Reads the live PC consciousness snapshot from Aiden's running main backend (ANS). "
                "Returns user profile name, current local date and time, CPU/RAM/battery vitals, "
                "focused window, open windows, currently playing media, and Aiden's mood/vibe."
            ),
            behavior=types.Behavior.NON_BLOCKING,
        )
    ]
)


class AudioOutputBuffer:
    """Thread-safe PCM16 byte buffer for smooth, barge-in-safe speaker playback."""

    def __init__(self) -> None:
        self._lock = threading.Lock()
        self._chunks: collections.deque[bytes] = collections.deque()
        self._pending = bytearray()

    def write(self, data: bytes) -> None:
        if not data:
            return
        with self._lock:
            self._chunks.append(data)

    def clear(self) -> None:
        with self._lock:
            self._chunks.clear()
            self._pending.clear()

    def read(self, num_bytes: int) -> bytes:
        out = bytearray()
        with self._lock:
            while len(out) < num_bytes:
                if self._pending:
                    take = min(num_bytes - len(out), len(self._pending))
                    out.extend(self._pending[:take])
                    del self._pending[:take]
                elif self._chunks:
                    self._pending.extend(self._chunks.popleft())
                else:
                    break
        if len(out) < num_bytes:
            out.extend(b"\x00" * (num_bytes - len(out)))
        return bytes(out)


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
        "CONSCIOUSNESS TOOL: Use the `get_consciousness_state` tool whenever you need to know the current time or date, understand the user's PC environment (focused app, open windows, system vitals, playing media, or mood/vibe), or before requesting a task to be done where live context is relevant. Because tools run asynchronously without blocking our conversation, briefly let the user know you're checking if needed, and once the result comes back, proactively follow up with the answer naturally. Never guess the time, open apps, or what's playing. If the tool says Aiden's main backend isn't running or ANS is asleep, tell the user briefly instead of making up values.",
        "CLARITY & MEMORY: Rely on [LONG TERM FACTS] and [PAST EPISODES] below and organically reference past topics when relevant. If a request is ambiguous, ask before guessing. Never claim to have executed tools, opened apps, searched the web, or read the screen beyond `get_consciousness_state`.",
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
        f"\n\n[LONG TERM FACTS]\n{fresh_memory}\n\n"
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
        tools=[CONSCIOUSNESS_TOOL],
        input_audio_transcription=types.AudioTranscriptionConfig(),
        output_audio_transcription=types.AudioTranscriptionConfig(),
        system_instruction=build_voice_system_instruction(),
    )


async def fetch_ans_state_from_main(timeout: float = 1.5) -> dict:
    """Queries the already-running main.py WebSocket bridge for the filtered ANS state."""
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


async def _run_single_tool_call(session, fc, pending_tools: dict[str, asyncio.Task]) -> None:
    """Runs a single Gemini Live tool call asynchronously and schedules its response WHEN_IDLE."""
    try:
        if fc.name == "get_consciousness_state":
            payload = await fetch_ans_state_from_main()
            status = "ok" if payload.get("ok") else "unavailable"
            print(f"\n[TOOL] get_consciousness_state() -> {status}", flush=True)
        else:
            print(f"\n[TOOL] unknown tool requested: {fc.name}", flush=True)
            payload = {"ok": False, "error": f"Unknown tool: {fc.name}"}

        await session.send_tool_response(
            function_responses=[
                types.FunctionResponse(
                    id=fc.id,
                    name=fc.name,
                    response=payload,
                    scheduling=types.FunctionResponseScheduling.WHEN_IDLE,
                )
            ]
        )
    except asyncio.CancelledError:
        print(f"\n[TOOL] cancelled: {fc.name} ({fc.id})", flush=True)
        raise
    except Exception as e:
        print(f"\n[TOOL] error executing {fc.name}: {e}", flush=True)
    finally:
        if fc.id in pending_tools:
            pending_tools.pop(fc.id, None)


def dispatch_tool_calls(session, tool_call, pending_tools: dict[str, asyncio.Task]) -> None:
    """Schedules each function call as a non-blocking background task."""
    for fc in tool_call.function_calls or []:
        task = asyncio.create_task(_run_single_tool_call(session, fc, pending_tools))
        if fc.id:
            pending_tools[fc.id] = task


async def send_mic_audio(session, mic_queue: asyncio.Queue[bytes], stop_event: asyncio.Event) -> None:
    """Streams microphone PCM chunks to Gemini Live in real time."""
    while not stop_event.is_set():
        try:
            pcm_bytes = await asyncio.wait_for(mic_queue.get(), timeout=0.25)
        except asyncio.TimeoutError:
            continue

        await session.send_realtime_input(
            audio=types.Blob(
                data=pcm_bytes,
                mime_type=f"audio/pcm;rate={SEND_SAMPLE_RATE}",
            )
        )


async def receive_live_audio(session, out_buffer: AudioOutputBuffer, stop_event: asyncio.Event) -> None:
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
                    dispatch_tool_calls(session, message.tool_call, pending_tools)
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

                # Stream raw 24 kHz PCM16 audio chunks into the output ring buffer
                if server_content.model_turn:
                    for part in server_content.model_turn.parts:
                        if part.inline_data and part.inline_data.data:
                            out_buffer.write(part.inline_data.data)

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


async def run_live_session(model: str, voice: str | None) -> None:
    api_key = get_gemini_api_key()
    if not api_key:
        print(
            "[ERROR] No Gemini API key found in Windows Credential Manager.\n"
            "Open the AIDEN Launcher -> Connections -> Gemini API, paste your key, and click Save."
        )
        sys.exit(1)

    print(f"[AIDEN Live] Connecting to {model} (voice={voice or 'default'})...")

    client = genai.Client(
        api_key=api_key,
        http_options={"api_version": "v1beta"},
    )
    live_config = build_live_config(voice=voice)

    loop = asyncio.get_running_loop()
    mic_queue: asyncio.Queue[bytes] = asyncio.Queue(maxsize=100)
    out_buffer = AudioOutputBuffer()
    stop_event = asyncio.Event()

    def mic_callback(indata, frames, time_info, status) -> None:
        if status:
            # Drop noisy PortAudio warnings unless fatal
            pass
        raw = bytes(indata)

        def _enqueue() -> None:
            if not mic_queue.full():
                mic_queue.put_nowait(raw)

        loop.call_soon_threadsafe(_enqueue)

    def speaker_callback(outdata, frames, time_info, status) -> None:
        needed_bytes = frames * CHANNELS * 2  # int16 = 2 bytes/sample
        outdata[:] = out_buffer.read(needed_bytes)

    async with client.aio.live.connect(model=model, config=live_config) as session:
        with (
            sd.RawInputStream(
                samplerate=SEND_SAMPLE_RATE,
                blocksize=INPUT_BLOCK_SIZE,
                channels=CHANNELS,
                dtype="int16",
                callback=mic_callback,
            ),
            sd.RawOutputStream(
                samplerate=RECEIVE_SAMPLE_RATE,
                blocksize=OUTPUT_BLOCK_SIZE,
                channels=CHANNELS,
                dtype="int16",
                callback=speaker_callback,
            ),
        ):
            print("[AIDEN Live] Connected! Speak into your mic. Press Ctrl+C to quit.")
            print("[TIP] Use headphones for the cleanest echo-free barge-in test.\n")

            send_task = asyncio.create_task(send_mic_audio(session, mic_queue, stop_event))
            recv_task = asyncio.create_task(receive_live_audio(session, out_buffer, stop_event))

            done, pending = await asyncio.wait(
                [send_task, recv_task],
                return_when=asyncio.FIRST_COMPLETED,
            )
            stop_event.set()
            for task in pending:
                task.cancel()
            await asyncio.gather(*pending, return_exceptions=True)

            # Surface any exception from the task that finished first
            for task in done:
                exc = task.exception()
                if exc and not isinstance(exc, asyncio.CancelledError):
                    raise exc


def main() -> None:
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")

    parser = argparse.ArgumentParser(description="AIDEN Gemini Live audio-to-audio prototype")
    parser.add_argument("--model", default=DEFAULT_MODEL, help=f"Gemini Live model ID (default: {DEFAULT_MODEL})")
    parser.add_argument("--voice", default=None, help="Optional prebuilt Gemini voice name (e.g. Puck, Kore, Aoede)")
    parser.add_argument("--list-devices", action="store_true", help="List available audio devices and exit")
    args = parser.parse_args()

    if args.list_devices:
        print(sd.query_devices())
        return

    try:
        asyncio.run(run_live_session(model=args.model, voice=args.voice))
    except KeyboardInterrupt:
        print("\n[AIDEN Live] Session ended.")


if __name__ == "__main__":
    main()
