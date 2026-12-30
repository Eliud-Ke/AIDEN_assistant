import sys
import multiprocessing

# Ensure Windows stdout/stderr handles UTF-8 cleanly
if hasattr(sys.stdout, 'reconfigure'):
    sys.stdout.reconfigure(encoding='utf-8', errors='replace')
if hasattr(sys.stderr, 'reconfigure'):
    sys.stderr.reconfigure(encoding='utf-8', errors='replace')

if __name__ == "__main__":
    multiprocessing.freeze_support()
    # Fast-path isolated Gemini Live warm sidecar worker (--live-daemon) for frozen PyInstaller builds
    if len(sys.argv) >= 2 and sys.argv[1] == "--live-daemon":
        import importlib.util as _ilu
        from pathlib import Path as _P
        _candidates = []
        if getattr(sys, "frozen", False):
            _mp = getattr(sys, "_MEIPASS", None)
            if _mp:
                _candidates.append(_P(_mp) / "live-main.py")
            _candidates.append(_P(sys.executable).resolve().parent / "live-main.py")
            _candidates.append(_P(sys.executable).resolve().parent / "_internal" / "live-main.py")
        _candidates.append(_P(__file__).resolve().parent / "live-main.py")
        _script = next((p for p in _candidates if p.is_file()), None)
        if _script is not None:
            _spec = _ilu.spec_from_file_location("aiden_live_main", str(_script))
            if _spec and _spec.loader:
                _mod = _ilu.module_from_spec(_spec)
                _spec.loader.exec_module(_mod)
                _mod.run_daemon_mode(model=_mod.DEFAULT_MODEL, voice=None)
        sys.exit(0)
    # Fast-path CLI dispatcher for standalone PyInstaller binary (--cli-module <name> [flags...])
    if len(sys.argv) >= 3 and sys.argv[1] == "--cli-module":
        target_module = sys.argv[2]
        sys.argv = [sys.argv[0]] + sys.argv[3:]
        import runpy
        runpy.run_module(target_module, run_name="__main__", alter_sys=True)
        sys.exit(0)

from auth_manager import ensure_api_key, get_api_key
from openai import AsyncOpenAI
import threading
import time
import asyncio
from contextlib import aclosing
import hashlib
import json
import re
import os
import concurrent.futures
from core_schema import CORE_TOOLS_SCHEMA, get_core_tool_names
from connectors import (
    CONNECTORS_SCHEMA,
    get_connector_tool_names,
    get_deferred_namespace_tools,
    resolve_connector_key,
)
from settings_schema import get_setting_identifiers

# ⚡ Core Modules (In-Memory Refactored)
from configuration import config, ENABLE_A2UI, ENABLE_UI_CARDS, ENABLE_INBUILT_BROWSER
from ans import system_ans, run_ans
from app_registry import update_registry, get_all_app_identifiers
import memory_manager
import card_queue
from shortcut_detector import init_shortcut_detector, get_shortcut_detector
import server

try:
    import msvcrt
except ImportError:
    msvcrt = None

IS_INTERACTIVE_TTY = bool(
    msvcrt and sys.stdin and hasattr(sys.stdin, "isatty") and sys.stdin.isatty()
)

class AsyncBridgeEvent(threading.Event):
    """
    Drop-in threading.Event subclass that also signals a bound asyncio.Event
    via loop.call_soon_threadsafe(), allowing async code to await cross-thread
    signals with 0 polling and 0 wakeups/sec.
    """

    def __init__(self):
        super().__init__()
        self._bridge_lock = threading.Lock()
        self._loop: asyncio.AbstractEventLoop | None = None
        self._async_event: asyncio.Event | None = None

    def bind_loop(self, loop: asyncio.AbstractEventLoop) -> asyncio.Event:
        with self._bridge_lock:
            self._loop = loop
            self._async_event = asyncio.Event()
            if self.is_set():
                self._async_event.set()
            return self._async_event

    def get_async_event(self) -> asyncio.Event | None:
        with self._bridge_lock:
            return self._async_event

    def _on_bound_loop(self, loop: asyncio.AbstractEventLoop) -> bool:
        try:
            return asyncio.get_running_loop() is loop
        except RuntimeError:
            return False

    def set(self) -> None:
        super().set()
        with self._bridge_lock:
            loop = self._loop
            async_ev = self._async_event
        if loop is not None and async_ev is not None and not loop.is_closed():
            if self._on_bound_loop(loop):
                async_ev.set()
            else:
                try:
                    loop.call_soon_threadsafe(async_ev.set)
                except RuntimeError:
                    pass

    def clear(self) -> None:
        super().clear()
        with self._bridge_lock:
            loop = self._loop
            async_ev = self._async_event
        if loop is not None and async_ev is not None and not loop.is_closed():
            if self._on_bound_loop(loop):
                async_ev.clear()
            else:
                try:
                    loop.call_soon_threadsafe(async_ev.clear)
                except RuntimeError:
                    pass


# ⚡ GLOBAL THREAD COORDINATION (SHORTCUT & SLEEP ENGINE) ⚡
shortcut_wake_event = AsyncBridgeEvent()
shortcut_sleep_event = threading.Event()
cancel_task_event = threading.Event()
stop_event = AsyncBridgeEvent()

# ⚡ Import custom tool registry
try:
    import tool_registry
except ImportError:
    tool_registry = None

# 1. SETUP & AUTH
SECURE_API_KEY = ensure_api_key()
brain_client = AsyncOpenAI(api_key=SECURE_API_KEY or "missing-key")
BRAIN_MODEL = "gpt-6-luna"
COMPACTION_CONFIG = [{"type": "compaction", "compact_threshold": 16000}]


async def _log_exact_baseline_tokens(
    client: AsyncOpenAI,
    model: str,
    static_tools: list,
    developer_msg: dict,
) -> None:
    """Queries OpenAI's official `responses.input_tokens.count()` asynchronously (0ms hot-path lag)."""
    api_key = getattr(client, "api_key", "") or ""
    if not api_key or api_key == "missing-key":
        return
    try:
        res = await client.responses.input_tokens.count(
            model=model,
            tools=static_tools,
            input=[developer_msg],
        )
        tok = int(getattr(res, "input_tokens", 0) or 0)
        print(f"📊 [EXACT BASELINE] {model}: {tok:,} tokens (Core Tools + Deferred Namespaces + Developer Prompt)")
    except Exception as e:
        print(f"⚠️ [EXACT BASELINE] input_tokens.count() skipped: {e}")


def build_prompt_cache_key() -> str:
    """Builds a stable per-user/PC cache routing key (no raw PII) to keep wakes pinned to the same warm GPU shard."""
    try:
        user_id = os.getlogin()
    except Exception:
        user_id = "user"
    host_id = os.environ.get("COMPUTERNAME") or os.environ.get("HOSTNAME") or "pc"
    digest = hashlib.sha256(f"{user_id}:{host_id}".encode("utf-8")).hexdigest()[:12]
    return f"aiden-desktop-{digest}"


def build_developer_message(base_persona: str, fresh_memory: str, recent_episodes: str) -> dict:
    """
    Builds the frozen developer prompt with 2 explicit OpenAI prompt cache breakpoints:
      - Breakpoint #1 after `base_persona + [LONG TERM FACTS]`: survives sleep-time episode updates!
      - Breakpoint #2 after `[PAST EPISODES]`: survives working_memory pruning & fresh wakes!
    """
    blocks = [
        {
            "type": "input_text",
            "text": f"{base_persona}\n\n[LONG TERM FACTS]\n{fresh_memory}",
            "prompt_cache_breakpoint": {"mode": "explicit"},
        },
        {
            "type": "input_text",
            "text": f"\n\n[PAST EPISODES]\n{recent_episodes}",
            "prompt_cache_breakpoint": {"mode": "explicit"},
        },
    ]
    return {"role": "developer", "content": blocks}


class OpenAIWebSocketSession:
    """
    Manages a persistent OpenAI Responses API WebSocket (`client.responses.connect()`).
    - On Wake shortcut, opens the socket AND fires `prompt_cache_options={'prewarm': True}`
      in the background while the user types Turn 1 (zero output tokens; Turn 1 hits ~99% cache!).
    - Closes cleanly on Sleep or Shutdown (zero idle sockets while dormant).
    - Automatically falls back to HTTP+SSE (`client.responses.create`) if the socket
      cannot connect or drops before emitting events.
    """

    def __init__(self) -> None:
        self._cm = None
        self._conn = None
        self._client: AsyncOpenAI | None = None
        self._connect_task: asyncio.Task | None = None

    def prewarm(
        self,
        client: AsyncOpenAI,
        *,
        static_tools: list | None = None,
        developer_message: dict | None = None,
        prompt_cache_key: str = "",
    ) -> None:
        """Non-blocking background WS connect + optional KV-cache prewarm triggered on Wake shortcut."""
        api_key = getattr(client, "api_key", "") or ""
        if not api_key or api_key == "missing-key":
            return
        if self._conn is not None and self._client is client and developer_message is None:
            return
        if self._connect_task is not None and not self._connect_task.done() and self._client is client:
            return
        self._client = client
        self._connect_task = asyncio.create_task(
            self._connect_bg(
                client,
                static_tools=static_tools,
                developer_message=developer_message,
                prompt_cache_key=prompt_cache_key,
            )
        )

    async def _connect_bg(
        self,
        client: AsyncOpenAI,
        *,
        static_tools: list | None = None,
        developer_message: dict | None = None,
        prompt_cache_key: str = "",
    ) -> None:
        t0 = time.perf_counter()
        try:
            if self._conn is None or self._client is not client:
                if self._cm is not None:
                    await self._close_internal()
                cm = client.responses.connect()
                conn = await cm.__aenter__()
                self._cm = cm
                self._conn = conn
                self._client = client
                print(f"🔌 [OPENAI WS] Persistent socket warm ({time.perf_counter() - t0:.2f}s)")

            # Run GPU KV-cache prewarm over the freshly opened socket while user types Turn 1
            if developer_message is not None and self._conn is not None:
                t_pw = time.perf_counter()
                pw_payload: dict = {
                    "type": "response.create",
                    "model": BRAIN_MODEL,
                    "input": [developer_message],
                    "prompt_cache_options": {"prewarm": True},
                    "context_management": COMPACTION_CONFIG,
                    "reasoning": {"effort": "none"},
                    "temperature": 0.8,
                }
                if static_tools:
                    pw_payload["tools"] = static_tools
                if prompt_cache_key:
                    pw_payload["prompt_cache_key"] = prompt_cache_key

                await self._conn.send(pw_payload)
                async for ev in self._conn:
                    et = getattr(ev, "type", "")
                    if et == "error":
                        raise RuntimeError(f"Prewarm WS error: {ev}")
                    if et in ("response.completed", "response.failed", "response.incomplete"):
                        resp_obj = getattr(ev, "response", None)
                        usage = getattr(resp_obj, "usage", None) if resp_obj else None
                        det = getattr(usage, "input_tokens_details", None) if usage else None
                        cached_t = int(getattr(det, "cached_tokens", 0) or 0) if det else 0
                        write_t = int(getattr(det, "cache_write_tokens", 0) or 0) if det else 0
                        print(
                            f"🧊 [OPENAI CACHE] Pre-warmed in {time.perf_counter() - t_pw:.2f}s "
                            f"(cached: {cached_t:,} | written: {write_t:,})"
                        )
                        break
        except asyncio.CancelledError:
            # If cancelled mid-prewarm (e.g. user slept immediately), close socket to avoid stale frames
            await self._close_internal()
            raise
        except Exception as e:
            await self._close_internal()
            print(f"⚠️ [OPENAI WS] Pre-warm failed (will use HTTP fallback): {e}")

    async def _close_internal(self) -> None:
        cm = self._cm
        self._cm = None
        self._conn = None
        if cm is not None:
            try:
                await cm.__aexit__(None, None, None)
            except Exception:
                pass

    async def close(self) -> None:
        """Cancels any pending handshake/prewarm and closes the persistent WebSocket cleanly."""
        task = self._connect_task
        self._connect_task = None
        if task is not None and not task.done():
            task.cancel()
            try:
                await task
            except (asyncio.CancelledError, Exception):
                pass
        was_open = self._conn is not None or self._cm is not None
        await self._close_internal()
        if was_open:
            print("🔌 [OPENAI WS] Persistent socket closed (sleep/shutdown).")

    async def _get_connection(self, client: AsyncOpenAI, timeout: float = 4.5):
        if self._client is not None and self._client is not client:
            await self.close()

        # Always await any in-flight connect/prewarm task before reusing self._conn
        # so Turn 1 never collides with prewarm frames and immediately hits the warm cache.
        if self._connect_task is not None and not self._connect_task.done():
            try:
                await asyncio.wait_for(asyncio.shield(self._connect_task), timeout=timeout)
            except asyncio.TimeoutError:
                await self.close()
                return None
            except Exception:
                pass

        if self._conn is not None:
            return self._conn

        # Socket wasn't pre-warmed or dropped earlier; try a quick on-demand connect (without extra prewarm)
        self.prewarm(client)
        if self._connect_task is not None:
            try:
                await asyncio.wait_for(asyncio.shield(self._connect_task), timeout=3.0)
            except Exception:
                pass
        return self._conn

    async def stream_events(self, client: AsyncOpenAI, api_kwargs: dict, steer_poller=None):
        """
        Streams Responses API events over the persistent WebSocket, with automatic
        HTTP+SSE fallback if the socket is unavailable or fails before first event.
        When `steer_poller` is supplied (Live Voice delegated turns), polls for mid-flight
        user steering instructions and dispatches native `response.steer` events live.
        """
        conn = await self._get_connection(client)
        if conn is not None:
            yielded_any = False
            finished_cleanly = False
            recv_task: asyncio.Task | None = None
            try:
                payload = {k: v for k, v in api_kwargs.items() if k != "stream"}
                payload["type"] = "response.create"
                await conn.send(payload)

                current_resp_id: str | None = None
                steer_accepted = False
                steer_pending_tool = False
                awaiting_successor = False
                pending_steer_texts: list[str] = []

                while True:
                    if steer_poller is None:
                        event = await conn.recv()
                    else:
                        if recv_task is None:
                            recv_task = asyncio.create_task(conn.recv())
                        done, _ = await asyncio.wait({recv_task}, timeout=0.05)
                        if not done:
                            # Poll for mid-flight Live steering while waiting for next server frame
                            if current_resp_id and not awaiting_successor:
                                steers = steer_poller()
                                if steers:
                                    combined = "\n".join(steers)
                                    pending_steer_texts.append(combined)
                                    print(f"🧭 [OPENAI WS] Sending response.steer on {current_resp_id[:20]}...")
                                    await conn.send({
                                        "type": "response.steer",
                                        "previous_response_id": current_resp_id,
                                        "input": f"[LIVE USER STEER / UPDATE]\n{combined}",
                                    })
                            continue
                        event = recv_task.result()
                        recv_task = None

                    etype = getattr(event, "type", "")
                    if etype == "error":
                        raise RuntimeError(f"OpenAI WS error: {event}")

                    if etype == "response.steer.accepted":
                        steer_accepted = True
                        print("🧭 [OPENAI WS] Live steer accepted by gpt-6-luna!")
                        continue
                    if etype == "response.steer.pending":
                        steer_pending_tool = True
                        print("🧭 [OPENAI WS] Live steer queued behind client tool output (will apply on next step).")
                        if awaiting_successor:
                            finished_cleanly = True
                            break
                        continue
                    if etype == "response.steer.failed":
                        print(f"⚠️ [OPENAI WS] Live steer failed: {getattr(event, 'error', event)}")
                        steer_accepted = False
                        if awaiting_successor:
                            finished_cleanly = True
                            break
                        continue

                    if etype == "response.created":
                        resp_obj = getattr(event, "response", None)
                        new_rid = getattr(resp_obj, "id", None) if resp_obj else None
                        if awaiting_successor and new_rid:
                            print(f"🧭 [OPENAI WS] Steered successor response committed: {new_rid[:24]}...")
                            awaiting_successor = False
                            steer_accepted = False
                            steer_pending_tool = False
                            current_resp_id = new_rid
                            yield {
                                "_type": "steer_successor",
                                "steer_texts": list(pending_steer_texts),
                            }
                            pending_steer_texts.clear()
                        elif new_rid:
                            current_resp_id = new_rid

                    yielded_any = True
                    yield event

                    # Also check steers right after receiving a frame if we haven't sent yet
                    if steer_poller is not None and current_resp_id and not awaiting_successor:
                        steers = steer_poller()
                        if steers:
                            combined = "\n".join(steers)
                            pending_steer_texts.append(combined)
                            print(f"🧭 [OPENAI WS] Sending response.steer on {current_resp_id[:20]}...")
                            await conn.send({
                                "type": "response.steer",
                                "previous_response_id": current_resp_id,
                                "input": f"[LIVE USER STEER / UPDATE]\n{combined}",
                            })

                    if etype in ("response.completed", "response.failed", "response.incomplete"):
                        if (steer_accepted or pending_steer_texts) and not steer_pending_tool and etype != "response.failed":
                            # Wait briefly for either the steered successor `response.created` or `response.steer.pending`
                            awaiting_successor = True
                            try:
                                next_ev = await asyncio.wait_for(conn.recv(), timeout=3.0)
                                next_type = getattr(next_ev, "type", "")
                                if next_type == "response.steer.pending":
                                    print("🧭 [OPENAI WS] Live steer queued behind client tool output.")
                                    finished_cleanly = True
                                    break
                                if next_type == "response.created":
                                    resp_obj = getattr(next_ev, "response", None)
                                    new_rid = getattr(resp_obj, "id", None) if resp_obj else None
                                    print(f"🧭 [OPENAI WS] Steered successor response committed: {(new_rid or '')[:24]}...")
                                    awaiting_successor = False
                                    steer_accepted = False
                                    steer_pending_tool = False
                                    current_resp_id = new_rid
                                    yield {
                                        "_type": "steer_successor",
                                        "steer_texts": list(pending_steer_texts),
                                    }
                                    pending_steer_texts.clear()
                                    yield next_ev
                                    continue
                                if next_type == "response.steer.accepted":
                                    steer_accepted = True
                                    continue
                            except asyncio.TimeoutError:
                                finished_cleanly = True
                                break
                        finished_cleanly = True
                        break
                return
            except Exception as ws_err:
                await self.close()
                if yielded_any:
                    raise Exception(f"Brain WS Stream Failure: {ws_err}")
                print(f"⚠️ [OPENAI WS] Falling back to HTTP SSE ({ws_err})")
            finally:
                if recv_task is not None and not recv_task.done():
                    recv_task.cancel()
                    try:
                        await recv_task
                    except (asyncio.CancelledError, Exception):
                        pass
                if yielded_any and not finished_cleanly:
                    # Caller aborted mid-stream (sleep/cancel/stop) — drop socket so unread frames never leak
                    await self.close()

        # Fallback: standard HTTP POST + SSE streaming
        try:
            http_stream = await client.responses.create(**api_kwargs)
        except Exception as e_api:
            raise Exception(f"Brain API Failure: {e_api}")
        async for event in http_stream:
            yield event


openai_ws = OpenAIWebSocketSession()

# ⚡ PER-TURN CONNECTOR ICON TRACKER ⚡
active_turn_connectors = set()


def get_connector_for_tool(func_name: str, args: dict = None, namespace: str = "") -> str:
    """Returns canonical connector key (e.g. 'gmail') for a tool, or empty string."""
    if namespace:
        resolved_ns = resolve_connector_key(namespace)
        if resolved_ns in CONNECTORS_SCHEMA:
            return resolved_ns
    if func_name.startswith("gmail_"):
        return "gmail"
    if func_name.startswith("spotify_"):
        return "spotify"
    if func_name.startswith("calendar_"):
        return "google_calendar"
    if func_name.startswith("notes_") or func_name.startswith("obsidian_") or "_obsidian" in func_name:
        return "notes_vault"
    if func_name in ("search_youtube", "video_suggestion") or func_name.startswith("youtube_") or "youtube" in func_name:
        return "youtube_visual"
    if func_name.startswith("file_"):
        return "file_system"
    if func_name.startswith("agy_"):
        return "antigravity_work"
    return ""

# ⚡ THE STATUS DICTIONARY (10 Organic Variations per Tool via status_tags.py)
from status_tags import TOOL_STATUS_MAP, pick_tool_status_tag

# ---------------------------------------------------------
# 1. UI EVENT BRIDGE & ROUTERS
# ---------------------------------------------------------


def get_all_valid_tool_identifiers():
    """Dynamically parses registries and RAM to extract all valid identifiers."""
    valid_identifiers = set()

    # 1. Parse Core Tools directly from RAM
    try:
        valid_identifiers.update(get_core_tool_names())
    except Exception as e:
        print(f"⚠️ [SYSTEM] Failed to load core tool identifiers: {e}")

    # 2. Parse Connectors directly from RAM
    try:
        valid_identifiers.update(get_connector_tool_names())
    except Exception as e:
        print(f"⚠️ [SYSTEM] Failed to load connector tool identifiers: {e}")

    # ⚡ 3. Instant RAM Lookup for Apps (Zero Disk I/O)
    try:
        valid_identifiers.update(get_all_app_identifiers())
    except Exception:
        pass

    # 4. Parse Settings directly from RAM
    try:
        valid_identifiers.update(get_setting_identifiers())
    except Exception as e:
        print(f"⚠️ [SYSTEM] Failed to load settings identifiers: {e}")

    return list(valid_identifiers)


# ---------------------------------------------------------
# 2. TOOL EXECUTION & INTERCEPTOR ENGINE (RESPONSES API)
# ---------------------------------------------------------

def to_responses_tools(tools_list: list) -> list:
    """Normalizes tool schemas into OpenAI Responses API flattened function format."""
    normalized = []
    for t in tools_list:
        if "function" in t and isinstance(t["function"], dict):
            fn = t["function"]
            normalized.append({
                "type": "function",
                "name": fn.get("name", ""),
                "description": fn.get("description", ""),
                "parameters": fn.get("parameters", {"type": "object", "properties": {}}),
            })
        else:
            normalized.append(t)
    return normalized


def build_static_responses_tools() -> list:
    """
    Builds the 100% immutable Responses API `tools` array once:
      - Active core tools (eager)
      - Hosted server-side `tool_search`
      - 6 deferred connector `namespace`s (`defer_loading=True`)
    Keeping `tools` immutable prevents KV-cache prefix invalidation across all turns.
    """
    disabled_tools = set()
    if not ENABLE_UI_CARDS and not ENABLE_A2UI:
        disabled_tools.add("render_a2ui_surface")
    if not ENABLE_INBUILT_BROWSER:
        disabled_tools.update({"browser_navigate", "browser_scroll", "browser_close"})

    core_filtered = [
        t for t in CORE_TOOLS_SCHEMA
        if t.get("function", t).get("name") not in disabled_tools
    ]
    return to_responses_tools(core_filtered) + [{"type": "tool_search"}] + get_deferred_namespace_tools()


def execute_and_intercept(tc_id, func_name, arguments_str, namespace=""):
    """Executes a single tool and formats Responses API function_call_output item."""
    try:
        args = json.loads(arguments_str) if arguments_str else {}
    except Exception:
        args = {}

    print(f"   ⚙ [WORKER] Executing: {func_name}({args})")
    card_queue.mark_turn_tool(func_name)

    conn_key = get_connector_for_tool(func_name, args, namespace=namespace)
    if conn_key:
        active_turn_connectors.add(conn_key)

    try:
        if tool_registry and func_name in tool_registry.AVAILABLE_TOOLS:
            result = tool_registry.AVAILABLE_TOOLS[func_name](**args)
        else:
            result = f"Error: Tool {func_name} not found."
    except Exception as e:
        result = f"Error executing tool: {str(e)}"

    if isinstance(result, list):
        tool_result = result
        img_kb = sum(
            round(len(str(item.get("image_url", ""))) * 0.75 / 1024, 1)
            for item in result
            if isinstance(item, dict) and item.get("type") == "input_image"
        )
        print(
            f"   📥 [RESULT]: Multimodal output from {func_name} ({len(result)} items, ~{img_kb} KB image)"
        )
    else:
        tool_result = str(result)
        print(
            f"   📥 [RESULT]: Data received from {func_name} (Length: {len(tool_result)} chars)"
        )
    return {
        "type": "function_call_output",
        "call_id": tc_id,
        "output": tool_result,
        "_tool_name": func_name,
    }


_NATIVE_CARD_TAG_MAP = {
    "weather-card": "weather",
    "system-slider": "system_slider",
    "location-card": "location",
    "calendar-card": "calendar",
    "gmail-card": "gmail",
    "spotify-tracks-card": "spotify_tracks",
    "spotify-artist-card": "spotify_artist",
    "spotify-albums-card": "spotify_albums",
    "spotify-playlists-card": "spotify_playlists",
    "spotify-library-playlists-card": "spotify_library_playlists",
    "youtube-card": "youtube",
}

_CARD_TAG_REGEX = re.compile(
    r"::([a-z0-9_-]+)\[([\s\S]*?)\]::",
    flags=re.IGNORECASE,
)


def _parse_pipe_kv_payload(raw_payload: str) -> dict:
    """Parses legacy `key=value | key2=value2` payloads (used by system-slider and location-card)."""
    out = {}
    for token in raw_payload.split("|"):
        if "=" not in token:
            continue
        k, v = token.split("=", 1)
        key = k.strip().lower()
        val = v.strip()
        if not key:
            continue
        if val.lower() in ("true", "false"):
            out[key] = (val.lower() == "true")
        else:
            try:
                if "." in val:
                    out[key] = float(val)
                else:
                    out[key] = int(val)
            except ValueError:
                out[key] = val
    return out


def _extract_native_cards(raw_text: str) -> tuple[str, list]:
    """
    Extracts dedicated `::*-card[...]::` and `::system-slider[...]::` tags from
    model prose into structured native C++ HUD card payloads, returning
    `(cleaned_prose, cards_list)`.
    """
    if not raw_text:
        return "", []

    cards = []

    def _collect(match: re.Match) -> str:
        tag_name = match.group(1).strip().lower()
        raw_payload = match.group(2).strip()
        card_type = _NATIVE_CARD_TAG_MAP.get(tag_name)
        if not card_type:
            return ""
        parsed = None
        if raw_payload.startswith("{") or raw_payload.startswith("["):
            try:
                parsed = json.loads(raw_payload)
            except Exception:
                try:
                    parsed = json.loads(re.sub(r"[\r\n]+", " ", raw_payload))
                except Exception:
                    parsed = None
        elif card_type in ("system_slider", "location"):
            parsed = _parse_pipe_kv_payload(raw_payload)

        if isinstance(parsed, dict):
            cards.append({"cardType": card_type, "card": parsed})
        elif isinstance(parsed, list) and card_type == "youtube":
            cards.append({"cardType": "youtube", "card": {"mode": "search", "videos": parsed}})
        return ""

    cleaned = _CARD_TAG_REGEX.sub(_collect, raw_text)
    # Strip any trailing/partial unclosed ::...-card[ tags so raw JSON never leaks into prose
    cleaned = re.sub(r"::[a-z0-9_-]+\[[\s\S]*$", "", cleaned, flags=re.IGNORECASE).strip()
    return cleaned, cards


def _sanitize_for_token_audit(obj):
    """Strips heavy Base64 data URLs before approximate JSON char token logging."""
    if isinstance(obj, dict):
        if obj.get("type") == "input_image":
            return {"type": "input_image", "detail": obj.get("detail", "auto")}
        return {k: _sanitize_for_token_audit(v) for k, v in obj.items()}
    if isinstance(obj, list):
        return [_sanitize_for_token_audit(x) for x in obj]
    return obj


def _strip_images_from_tool_output(raw_out):
    """Replaces Base64 screenshot payloads with compact text notes before storing in working_memory."""
    if isinstance(raw_out, list):
        text_notes = [
            str(item.get("text", "")).strip()
            for item in raw_out
            if isinstance(item, dict) and item.get("type") == "input_text" and item.get("text")
        ]
        summary_prefix = " ".join(text_notes).strip()
        if summary_prefix:
            return (
                f"{summary_prefix} "
                "[IMAGE DELETED FROM SHORT-TERM MEMORY TO SAVE TOKENS — call look_at_screen again if fresh visual inspection is needed]"
            )
        return "[IMAGE DELETED FROM SHORT-TERM MEMORY TO SAVE TOKENS]"

    content_str = str(raw_out)
    if "[IMAGE_PAYLOAD_START]" in content_str:
        return re.sub(
            r"\[IMAGE_PAYLOAD_START\].*?\[IMAGE_PAYLOAD_END\]",
            "[IMAGE DELETED FROM SHORT-TERM MEMORY TO SAVE TOKENS]",
            content_str,
            flags=re.DOTALL,
        )
    return content_str


# ---------------------------------------------------------
# 3. MAIN CORE LOGIC (HEADLESS TERMINAL & UI BRIDGE LOOP)
# ---------------------------------------------------------


def flush_console_buffer():
    """Drains any stray keystrokes (e.g., Spacebar from Alt+Space) from the Windows console buffer."""
    if IS_INTERACTIVE_TTY and msvcrt:
        while msvcrt.kbhit():
            try:
                msvcrt.getwch()
            except Exception:
                break


async def async_input(prompt: str, sleep_event: threading.Event, stop_event: threading.Event):
    """
    Turn-Barrier input dispatcher waiting for either:
    1. Proactive system turns from the Turn-Barrier Mailbox (e.g. Antigravity completion / card dismiss)
    2. User commands from the floating Chat Pill UI (via server.get_pending_ui_command())
    3. Interactive Windows console (without blocking asyncio)
    Exits immediately (< 30ms) if sleep_event or stop_event is set.
    """
    flush_console_buffer()
    print(prompt, end="", flush=True)
    buffer = []

    while not stop_event.is_set():
        if sleep_event.is_set():
            flush_console_buffer()
            return None

        # 1. Turn-Barrier Mailbox (strict priority between turns; never collides with active streams)
        sys_turn = server.pop_ready_system_turn()
        if sys_turn is not None:
            print(f"[SYSTEM TURN: {sys_turn.get('kind', 'event')}]")
            return {"source": "system", **sys_turn}

        # 2. Check WebSocket UI command queue
        ui_cmd = server.get_pending_ui_command()
        if ui_cmd is not None:
            if isinstance(ui_cmd, dict):
                txt = str(ui_cmd.get("text") or "")
                print(txt)
                return {
                    "source": "user",
                    "text": txt,
                    "delegate_id": str(ui_cmd.get("delegate_id") or ""),
                    "from_live_agent": bool(ui_cmd.get("from_live_agent", False)),
                }
            txt = str(ui_cmd)
            print(txt)
            return {"source": "user", "text": txt}

        # 3. Check interactive terminal input if attached to a console
        if IS_INTERACTIVE_TTY and msvcrt and msvcrt.kbhit():
            ch = msvcrt.getwch()
            # Re-check if this keystroke was actually part of the sleep shortcut
            if sleep_event.is_set():
                flush_console_buffer()
                return None

            if ch in ('\r', '\n'):
                print()  # Move to next line
                return {"source": "user", "text": "".join(buffer)}
            elif ch == '\x08':  # Backspace
                if buffer:
                    buffer.pop()
                    sys.stdout.write('\b \b')
                    sys.stdout.flush()
            elif ch in ('\x00', '\xe0'):
                # Arrow key or function key escape code
                try:
                    _ = msvcrt.getwch()
                except Exception:
                    pass
            elif ch == '\x03':  # Ctrl+C
                raise KeyboardInterrupt
            else:
                buffer.append(ch)
                sys.stdout.write(ch)
                sys.stdout.flush()

        await asyncio.sleep(0.03)

    return None


async def wait_for_wake_signal() -> str:
    """
    Event-driven wait (0 polling, 0 wakeups/sec) for:
    1. Physical keyboard shortcut (Ctrl + Shift + Space / Left Win toggle) or UI wake trigger.
    2. Application stop signal.
    """
    flush_console_buffer()
    if stop_event.is_set():
        return "stop"
    if shortcut_wake_event.is_set():
        flush_console_buffer()
        return "shortcut"

    wake_async = shortcut_wake_event.get_async_event()
    stop_async = stop_event.get_async_event()
    if wake_async is None or stop_async is None:
        loop = asyncio.get_running_loop()
        wake_async = shortcut_wake_event.bind_loop(loop)
        stop_async = stop_event.bind_loop(loop)

    wake_task = asyncio.create_task(wake_async.wait())
    stop_task = asyncio.create_task(stop_async.wait())
    try:
        _, pending = await asyncio.wait(
            {wake_task, stop_task},
            return_when=asyncio.FIRST_COMPLETED,
        )
        for task in pending:
            task.cancel()
        if pending:
            await asyncio.gather(*pending, return_exceptions=True)
    except asyncio.CancelledError:
        wake_task.cancel()
        stop_task.cancel()
        raise

    if stop_event.is_set():
        return "stop"
    flush_console_buffer()
    return "shortcut"


async def main_loop():
    global SECURE_API_KEY, brain_client

    # Bind cross-thread wake/stop events to this asyncio loop for 0-polling sleep
    running_loop = asyncio.get_running_loop()
    shortcut_wake_event.bind_loop(running_loop)
    stop_event.bind_loop(running_loop)

    # ⚡ Start WebSocket UI Bridge on ws://127.0.0.1:8765
    server.init_bridge(shortcut_wake_event, shortcut_sleep_event, stop_event)
    server.set_cancel_task_event(cancel_task_event)
    try:
        await server.start_ws_server("127.0.0.1", 8765)
    except Exception as ws_err:
        print(f"⚠️ [WS BRIDGE] Failed to bind port 8765: {ws_err}")

    # ⚡ Load assembled persona & 100% immutable Responses API tools (server tool_search + deferred namespaces)
    base_persona = config.get_assembled_persona()
    static_tools = build_static_responses_tools()
    prompt_cache_key = build_prompt_cache_key()

    # ⚡ Initial Long-Term Memory Load (with 2 explicit cache breakpoints)
    print(">> [SYSTEM] Loading long-term memory into RAM...")
    fresh_memory = memory_manager.get_memory_context()
    recent_episodes = memory_manager.get_recent_episodes()
    static_developer_msg = build_developer_message(base_persona, fresh_memory, recent_episodes)
    asyncio.create_task(_log_exact_baseline_tokens(brain_client, BRAIN_MODEL, static_tools, static_developer_msg))

    chat_history = []      # Legacy Memory: Keeps the last 20 messages
    working_memory = []    # Native Memory: Multi-step OpenAI context
    session_history = []   # Current wake cycle tracker

    print("🟢 Boot Sequence: Core Logic Online (Dormant Sleep Mode).")
    try:
        import tools_gmail
        tools_gmail.warm_gmail_connection()
    except Exception:
        pass

    # 💤 THE SLEEP ⟷ AWAKE MASTER STATE MACHINE
    while not stop_event.is_set():
        # Ensure dormant sleep state
        shortcut_wake_event.clear()
        shortcut_sleep_event.clear()
        server.clear_pending_ui_commands()
        server.clear_transient_system_turns_on_sleep()
        server.set_ui_pip_minimized(True)
        system_ans.set_awake(False)

        detector = get_shortcut_detector()
        if detector:
            detector.set_state("sleeping")

        # Broadcast SLEEP state to floating Chat Pill & Launcher UI
        await server.broadcast_state_async(is_awake=False)

        current_shortcut = config.prefs.wake_shortcut.upper()
        print("\n" + "=" * 60)
        print("💤 [AIDEN SLEEPING] Status: Dormant in RAM (Shortcut Wake Mode).")
        print(f"   ⌨️ Physical Shortcut: Press {current_shortcut} (or Left Win / Cube click) to wake/sleep")
        print("=" * 60 + "\n")

        wake_source = await wait_for_wake_signal()
        if wake_source == "stop" or stop_event.is_set():
            break

        # --- TRANSITION TO AWAKE ---
        shortcut_wake_event.clear()
        shortcut_sleep_event.clear()
        server.set_ui_pip_minimized(False)
        system_ans.set_awake(True)

        # Ensure fresh API key & pre-warm persistent OpenAI WebSocket + GPU KV cache while user types Turn 1
        latest_key = get_api_key()
        if latest_key and latest_key != SECURE_API_KEY:
            SECURE_API_KEY = latest_key
            await openai_ws.close()
            brain_client = AsyncOpenAI(api_key=SECURE_API_KEY)
        openai_ws.prewarm(
            brain_client,
            static_tools=static_tools,
            developer_message=static_developer_msg,
            prompt_cache_key=prompt_cache_key,
        )

        if detector:
            detector.set_state("awake")

        mood = system_ans.state.get("current_mood", "Sassy, sharp, and witty.")
        print(f"\n⚡ [AIDEN AWAKE] Activated via {wake_source.upper()} trigger! Current Mood: {mood}")
        print("✨ [AIDEN]: I'm listening! What can I do for you?")
        print(f"💡 Press {current_shortcut} anytime to put Aiden back to sleep.\n")

        # Broadcast AWAKE state to slide up the floating Chat Pill UI
        await server.broadcast_state_async(is_awake=True, wake_source=wake_source, mood=mood)

        is_awake = True
        while is_awake and not stop_event.is_set():
            try:
                raw_command = await async_input("\n🟢 [YOU]: ", shortcut_sleep_event, stop_event)
            except (EOFError, KeyboardInterrupt):
                print("\n🛑 Shutting down AIDEN...")
                stop_event.set()
                break

            # ⚡ PHYSICAL SHORTCUT SLEEP TOGGLE (Full Sleep: kill active tasks & clear session) ⚡
            if shortcut_sleep_event.is_set() or raw_command is None:
                shortcut_sleep_event.clear()
                print("\n💤 [SHORTCUT] Sleep triggered — cancelling active tasks & clearing session...")
                server.set_ui_pip_minimized(True)
                system_ans.set_awake(False)

                # Kill any active background agent tasks (Antigravity jobs/plans & File Agent hunts)
                try:
                    import tools_antigravity
                    tools_antigravity.agy_cancel_task("")
                    tools_antigravity.agy_cancel_plan_run("")
                except Exception:
                    pass
                try:
                    import file_agent
                    file_agent.stop_file_hunt("")
                except Exception:
                    pass

                server.clear_pending_ui_commands()
                server.clear_transient_system_turns_on_sleep()
                await server.broadcast_state_async(is_awake=False)
                await openai_ws.close()
                if session_history:
                    print(">> [SYSTEM] Consolidating session memory before sleep...")
                    memory_manager.trigger_consolidation(session_history)
                    session_history.clear()
                working_memory.clear()
                system_ans.reset_prompt_delta()

                base_persona = config.get_assembled_persona()
                fresh_memory = memory_manager.get_memory_context()
                recent_episodes = memory_manager.get_recent_episodes()
                static_developer_msg = build_developer_message(base_persona, fresh_memory, recent_episodes)
                asyncio.create_task(_log_exact_baseline_tokens(brain_client, BRAIN_MODEL, static_tools, static_developer_msg))
                print("🟢 [SYSTEM] Memory consolidated. Aiden is now asleep.")
                is_awake = False
                break

            is_system_turn = isinstance(raw_command, dict) and raw_command.get("source") == "system"
            is_live_delegated = isinstance(raw_command, dict) and bool(raw_command.get("from_live_agent", False))
            delegate_id = str(raw_command.get("delegate_id") or "") if isinstance(raw_command, dict) else ""
            delegate_resolved = False
            proactive_kind = raw_command.get("kind") if is_system_turn else None
            proactive_job_id = str(raw_command.get("job_id") or "") if is_system_turn else ""
            proactive_ui_tag = str(raw_command.get("ui_tag") or "") if is_system_turn else ""
            raw_text = (
                str(raw_command.get("prompt") or "")
                if is_system_turn
                else str(raw_command.get("text") if isinstance(raw_command, dict) else raw_command)
            )
            clean_command = raw_text.strip()
            if not clean_command:
                if delegate_id:
                    server.complete_live_task(delegate_id, ok=False, error="Empty delegated request.")
                continue

            cancel_task_event.clear()
            command = clean_command

            if is_system_turn and proactive_kind == "agy_done" and proactive_job_id:
                try:
                    import tools_antigravity
                    tools_antigravity.mark_job_reported(proactive_job_id)
                except Exception:
                    pass

            # Ensure fresh API key if updated from UI
            latest_key = get_api_key()
            if latest_key and latest_key != SECURE_API_KEY:
                SECURE_API_KEY = latest_key
                await openai_ws.close()
                brain_client = AsyncOpenAI(api_key=SECURE_API_KEY)

            # --- STANDARD AI PROCESSING ---
            print("\n☁️ [OPENAI CLOUD] THINKING...")
            active_turn_connectors.clear()
            card_queue.clear_pending_cards()
            try:
                import tools_a2ui
                tools_a2ui.clear_pending_surfaces()
            except Exception:
                pass
            try:
                import tools_youtube
                tools_youtube.clear_pending_youtube_cards()
            except Exception:
                pass
            if is_system_turn:
                proactive_conn = (
                    "file_system"
                    if proactive_kind == "file_agent_done"
                    else "antigravity_work"
                )
                if proactive_kind in ("agy_done", "file_agent_done"):
                    active_turn_connectors.add(proactive_conn)
                await server.broadcast_event_async({
                    "type": "proactive_turn_start",
                    "kind": proactive_kind,
                    "job_id": proactive_job_id,
                    "tag": proactive_ui_tag or "Thinking",
                    "connector": proactive_conn,
                })
                await server.broadcast_ui_tag_async(
                    proactive_ui_tag or "Thinking",
                    connector=proactive_conn,
                )
            else:
                await server.broadcast_ui_tag_async("Thinking")

            try:
                # ⚡ DYNAMIC CONSCIOUSNESS READ (EVERY TURN) - Full on Turn 1, Delta-only on Turns 2+
                try:
                    dynamic_consciousness = system_ans.get_consciousness_prompt(delta=bool(working_memory))
                except Exception as e:
                    print(
                        f"⚠️ [SYSTEM] Failed to read RAM consciousness state: {e}")
                    dynamic_consciousness = "[ANS]\nVIBE: Sassy"

                # 1. Initialize Active Context Array with the FROZEN Vault (2 explicit cache breakpoints)
                messages = [static_developer_msg]

                # 2. CLEAN WORKING MEMORY: Inject past turns
                if working_memory:
                    messages.extend(working_memory)

                # 3. THE TRIGGER (ANS Consciousness prepended before User Request)
                ans_block = dynamic_consciousness.strip()

                parts = []
                if ans_block:
                    parts.append(ans_block)
                if is_system_turn:
                    parts.append(f"[PROACTIVE SYSTEM EVENT]\n{command}")
                elif is_live_delegated:
                    parts.append(
                        "[DELEGATED TASK FROM AIDEN LIVE VOICE AGENT]\n"
                        "This is a request delegated by another agent (your real-time voice interface). "
                        "Perform the requested task faithfully using your tools, strictly respecting every "
                        "constraint in the request (e.g., if asked only to find a folder and not open it, "
                        "do not open it). Return a clear, factual, concise summary of what you did or found "
                        "so the voice agent can speak the result back to the user.\n\n"
                        f"Task request:\n{command}"
                    )
                else:
                    parts.append(f"[USER REQUEST]\n{command}")
                user_payload = "\n\n".join(parts)

                messages.append({"role": "user", "content": user_payload})

                # 4. THE SMART TRIMMER MARKER
                turn_start_index = len(messages) - 1

                # ⚡ THE AGENTIC SMART CHAIN LOOP (OPENAI RESPONSES API)
                max_turns = 15
                current_turn = 0
                last_response_id = None
                pending_tool_outputs = []

                while current_turn < max_turns:
                    if shortcut_sleep_event.is_set() or stop_event.is_set() or cancel_task_event.is_set():
                        break

                    current_turn += 1
                    print(f"\n🧠 [BRAIN] Thinking (Turn {current_turn})...")

                    # Construct stateful or initial Responses API payload with 100% immutable `static_tools`
                    # Note: OpenAI forbids automatic `context_management` compaction on requests that use
                    # live `response.steer`, so omit compaction on Live-delegated turns where steering is active.
                    if current_turn == 1 or not last_response_id:
                        active_input = [
                            {k: v for k, v in m.items() if k != "_tool_name"}
                            for m in messages
                        ]
                        api_kwargs = {
                            "model": BRAIN_MODEL,
                            "input": active_input,
                            "prompt_cache_key": prompt_cache_key,
                            "stream": True,
                            "reasoning": {"effort": "none"},
                            "temperature": 0.8,
                        }
                        if not is_live_delegated:
                            api_kwargs["context_management"] = COMPACTION_CONFIG
                        if static_tools:
                            api_kwargs["tools"] = static_tools
                    else:
                        active_input = [
                            {
                                "type": "function_call_output",
                                "call_id": r["call_id"],
                                "output": r["output"],
                            }
                            for r in pending_tool_outputs
                        ]
                        # Layer B: inject any Live steering tweaks that arrived while a local tool was running
                        if is_live_delegated:
                            mid_steers = server.pop_pending_live_steers()
                            if mid_steers:
                                steer_msg = {
                                    "role": "user",
                                    "content": "[LIVE USER STEER / UPDATE]\n" + "\n".join(mid_steers),
                                }
                                messages.append(steer_msg)
                                active_input.append(steer_msg)
                                print(f"🧭 [LIVE STEER] Applied mid-tool steer before Turn {current_turn}.")
                        api_kwargs = {
                            "model": BRAIN_MODEL,
                            "previous_response_id": last_response_id,
                            "input": active_input,
                            "prompt_cache_key": prompt_cache_key,
                            "stream": True,
                            "reasoning": {"effort": "none"},
                            "temperature": 0.8,
                        }
                        if not is_live_delegated:
                            api_kwargs["context_management"] = COMPACTION_CONFIG
                        if static_tools:
                            api_kwargs["tools"] = static_tools

                    t_api_start = time.perf_counter()

                    first_token = True
                    last_chunk_emit_t = 0.0
                    tool_calls_buffer = {}
                    step_server_items = []
                    is_tool_call = False
                    live_tool_names = []
                    full_ai_msg = ""

                    steer_poller_fn = server.pop_pending_live_steers if is_live_delegated else None
                    async with aclosing(
                        openai_ws.stream_events(brain_client, api_kwargs, steer_poller=steer_poller_fn)
                    ) as response_stream:
                        async for event in response_stream:
                            if shortcut_sleep_event.is_set() or stop_event.is_set() or cancel_task_event.is_set():
                                break

                            if isinstance(event, dict) and event.get("_type") == "steer_successor":
                                # Reset partial buffers cleanly so the steered successor replaces the abandoned draft
                                steer_texts = event.get("steer_texts") or []
                                if steer_texts:
                                    messages.append({
                                        "role": "user",
                                        "content": "[LIVE USER STEER / UPDATE]\n" + "\n".join(steer_texts),
                                    })
                                first_token = True
                                tool_calls_buffer.clear()
                                step_server_items.clear()
                                is_tool_call = False
                                live_tool_names.clear()
                                full_ai_msg = ""
                                card_queue.clear_pending_cards()
                                continue

                            event_type = getattr(event, "type", "")

                            if event_type == "response.created":
                                resp_obj = getattr(event, "response", None)
                                if resp_obj and getattr(resp_obj, "id", None):
                                    last_response_id = resp_obj.id

                            elif event_type == "response.output_item.added":
                                item = getattr(event, "item", None)
                                if item and getattr(item, "type", None) == "function_call":
                                    is_tool_call = True
                                    allowed_identifiers = get_all_valid_tool_identifiers()
                                    item_key = getattr(item, "id", None) or getattr(item, "call_id", "unknown")
                                    call_id = getattr(item, "call_id", None) or item_key
                                    func_name = getattr(item, "name", None) or "unknown"
                                    func_ns = getattr(item, "namespace", None) or ""
                                    init_args = getattr(item, "arguments", "") or ""

                                    if func_name != "unknown" and func_name not in allowed_identifiers:
                                        print(
                                            f"\n🛑 [ROUTER] Prevented hallucinated tool/app call: '{func_name}'")
                                        full_ai_msg += f"\n[SYSTEM ALERT: Prevented invalid tool call '{func_name}'.]"
                                        tool_calls_buffer[item_key] = {"invalid": True}
                                        continue

                                    tool_calls_buffer[item_key] = {
                                        "id": call_id,
                                        "name": func_name,
                                        "namespace": func_ns,
                                        "arguments": init_args,
                                    }

                                    if func_name == "render_a2ui_surface":
                                        # Treat A2UI generation as organic polishing cycles rather than a robotic tool call
                                        if not live_tool_names:
                                            print("\n✨ [STATUS]: Polishing response (A2UI)")
                                            await server.broadcast_stream_start()
                                    elif func_name != "unknown" and func_name not in live_tool_names:
                                        live_tool_names.append(func_name)
                                        status_payload = pick_tool_status_tag(
                                            live_tool_names[0],
                                            is_multi_tool=(len(live_tool_names) > 1),
                                        )
                                        print(f"\n⚡ [STATUS]: {status_payload}")
                                        tool_conn = get_connector_for_tool(func_name, namespace=func_ns)
                                        if tool_conn:
                                            active_turn_connectors.add(tool_conn)
                                            await server.broadcast_ui_tag_async(status_payload, connector=tool_conn)
                                        else:
                                            await server.broadcast_ui_tag_async(status_payload)

                            elif event_type == "response.function_call_arguments.delta":
                                item_key = getattr(event, "item_id", None)
                                if item_key in tool_calls_buffer and not tool_calls_buffer[item_key].get("invalid"):
                                    tool_calls_buffer[item_key]["arguments"] += getattr(event, "delta", "") or ""

                            elif event_type == "response.output_item.done":
                                item = getattr(event, "item", None)
                                item_type = getattr(item, "type", None) if item else None
                                if item_type in ("tool_search_call", "tool_search_output", "compaction", "configuration_update"):
                                    if hasattr(item, "model_dump"):
                                        step_server_items.append(item.model_dump(exclude_none=True))
                                    if item_type == "compaction":
                                        print("\n🗜️ [COMPACTION] Server compacted older session context cleanly.")
                                elif item_type == "function_call":
                                    item_key = getattr(item, "id", None) or getattr(item, "call_id", "unknown")
                                    if item_key in tool_calls_buffer and not tool_calls_buffer[item_key].get("invalid"):
                                        final_args = getattr(item, "arguments", None)
                                        if final_args:
                                            tool_calls_buffer[item_key]["arguments"] = final_args
                                        final_ns = getattr(item, "namespace", None)
                                        if final_ns:
                                            tool_calls_buffer[item_key]["namespace"] = final_ns

                            elif event_type == "response.output_text.delta":
                                token = getattr(event, "delta", "")
                                if token:
                                    if first_token:
                                        print(
                                            f"   ⏱️ [TIMER] Brain TTFT: {time.perf_counter() - t_api_start:.3f}s\n")
                                        print("✨ [AIDEN]: ", end="", flush=True)
                                        await server.broadcast_stream_start()
                                        first_token = False

                                    full_ai_msg += token
                                    print(token, end="", flush=True)
                                    now_chunk_t = time.perf_counter()
                                    if (now_chunk_t - last_chunk_emit_t) >= 0.08:
                                        last_chunk_emit_t = now_chunk_t
                                        ui_stream_text = re.sub(
                                            r"::[a-z0-9_-]+\[[\s\S]*?(?:\]::|$)",
                                            "",
                                            full_ai_msg,
                                            flags=re.IGNORECASE,
                                        ).strip()
                                        await server.broadcast_stream_chunk(token, ui_stream_text)
                                        await asyncio.sleep(0)

                            elif event_type == "response.completed":
                                resp_obj = getattr(event, "response", None)
                                if resp_obj:
                                    if getattr(resp_obj, "id", None):
                                        last_response_id = resp_obj.id
                                    usage = getattr(resp_obj, "usage", None)
                                    if usage is not None:
                                        try:
                                            prompt_tokens = int(getattr(usage, "input_tokens", 0) or 0)
                                            output_tokens = int(getattr(usage, "output_tokens", 0) or 0)
                                            details = getattr(usage, "input_tokens_details", None)
                                            cached_tokens = int(getattr(details, "cached_tokens", 0) or 0) if details else 0
                                            write_tokens = int(getattr(details, "cache_write_tokens", 0) or 0) if details else 0
                                            uncached_tokens = max(0, prompt_tokens - cached_tokens)

                                            if prompt_tokens > 0:
                                                savings = (cached_tokens / prompt_tokens) * 100
                                                status = "🟢 CACHE HIT" if cached_tokens > 0 else "🔴 CACHE MISS"
                                                print(
                                                    f"\n   🧊 [{status}] In: {prompt_tokens:,} | Cached: {cached_tokens:,} ({savings:.1f}%) "
                                                    f"| Uncached: {uncached_tokens:,} | Write: {write_tokens:,} | Out: {output_tokens:,}"
                                                )
                                        except Exception:
                                            pass

                    # If Hard Sleep (Alt+Space), stop_task, or shutdown fired mid-stream, abort cleanly
                    # without executing half-parsed tool calls or emitting partial replies/cards.
                    if shortcut_sleep_event.is_set() or stop_event.is_set() or cancel_task_event.is_set():
                        if cancel_task_event.is_set():
                            print("\n🛑 [SYSTEM] Active task aborted cleanly by Live stop_task.")
                            cancel_task_event.clear()
                            delegate_resolved = True
                        else:
                            print("\n💤 [SYSTEM] Turn aborted cleanly due to hard sleep/stop.")
                        break

                    # --- PROCESS TOOLS IF REQUIRED ---
                    if is_tool_call:
                        valid_calls = [
                            tc for tc in tool_calls_buffer.values()
                            if not tc.get("invalid")
                        ]

                        if valid_calls:
                            if step_server_items:
                                messages.extend(step_server_items)

                            if full_ai_msg:
                                messages.append({"role": "assistant", "content": full_ai_msg})

                            for tc in valid_calls:
                                fc_msg = {
                                    "type": "function_call",
                                    "call_id": tc["id"],
                                    "name": tc["name"],
                                    "arguments": tc["arguments"] or "{}",
                                }
                                if tc.get("namespace"):
                                    fc_msg["namespace"] = tc["namespace"]
                                messages.append(fc_msg)

                            tool_results = []
                            loop = asyncio.get_running_loop()
                            with concurrent.futures.ThreadPoolExecutor() as executor:
                                futures = [
                                    loop.run_in_executor(
                                        executor,
                                        execute_and_intercept,
                                        tc["id"],
                                        tc["name"],
                                        tc["arguments"],
                                        tc.get("namespace", ""),
                                    )
                                    for tc in valid_calls
                                ]
                                for fut in asyncio.as_completed(futures):
                                    res = await fut
                                    tool_results.append(res)

                            results_by_id = {r["call_id"]: r for r in tool_results}
                            ordered_results = [
                                results_by_id[tc["id"]]
                                for tc in valid_calls
                                if tc["id"] in results_by_id
                            ]

                            messages.extend(ordered_results)
                            pending_tool_outputs = ordered_results

                            if cancel_task_event.is_set():
                                print("\n🛑 [SYSTEM] Active task cancelled after tool step.")
                                cancel_task_event.clear()
                                delegate_resolved = True
                                break

                            if delegate_id:
                                step_tools = [tc["name"] for tc in valid_calls]
                                if step_tools:
                                    server.record_live_task_step(
                                        delegate_id,
                                        tool_names=step_tools,
                                        turn_num=current_turn,
                                        step_label=pick_tool_status_tag(step_tools[0], is_multi_tool=(len(step_tools) > 1)),
                                    )
                        else:
                            break
                    else:
                        if step_server_items:
                            messages.extend(step_server_items)
                        print()  # Clean newline after stream finishes
                        ui_full_msg = full_ai_msg or ""
                        native_ui_cards = []
                        native_a2ui_surfaces = []

                        if ENABLE_UI_CARDS:
                            ui_full_msg, inline_cards = _extract_native_cards(ui_full_msg)
                            try:
                                queued_cards = card_queue.pop_pending_cards(
                                    reply_text=ui_full_msg,
                                    user_text=command,
                                )
                                native_ui_cards.extend(queued_cards)
                            except Exception as cq_err:
                                print(f"⚠️ [CARD QUEUE] Pop error: {cq_err}")
                            # Defensive fallback: include any inline card whose type wasn't already queued
                            queued_types = {c.get("cardType") for c in native_ui_cards}
                            for ic in inline_cards:
                                if ic.get("cardType") not in queued_types:
                                    native_ui_cards.append(ic)
                            try:
                                import tools_youtube
                                pending_yt = tools_youtube.pop_pending_youtube_cards()
                                has_inline_yt = any(c.get("cardType") == "youtube" for c in native_ui_cards)
                                if pending_yt and not has_inline_yt:
                                    for card in pending_yt:
                                        native_ui_cards.append({"cardType": "youtube", "card": card})
                            except Exception as yt_err:
                                print(f"⚠️ [YOUTUBE NATIVE] Card pop error: {yt_err}")
                        else:
                            card_queue.clear_pending_cards()
                            try:
                                import tools_youtube
                                tools_youtube.clear_pending_youtube_cards()
                            except Exception:
                                pass
                            ui_full_msg = re.sub(
                                r"::[a-z0-9_-]+\[[\s\S]*?(?:\]::|$)",
                                "",
                                ui_full_msg,
                                flags=re.IGNORECASE,
                            ).strip()

                        # Pop validated A2UI surfaces for native C++ HUD rendering, or drain if disabled
                        try:
                            import tools_a2ui
                            if ENABLE_A2UI:
                                native_a2ui_surfaces = tools_a2ui.pop_pending_surfaces()
                            else:
                                tools_a2ui.clear_pending_surfaces()
                        except Exception as a2ui_err:
                            print(f"⚠️ [A2UI NATIVE] Surface pop error: {a2ui_err}")

                        await server.broadcast_stream_end(
                            ui_full_msg,
                            connectors=sorted(list(active_turn_connectors)),
                            proactive_kind=proactive_kind,
                        )
                        for card_item in native_ui_cards:
                            await server.broadcast_event_async({
                                "type": "ui_card",
                                "cardType": card_item["cardType"],
                                "card": card_item["card"],
                            })
                        for surf in native_a2ui_surfaces:
                            await server.broadcast_event_async({
                                "type": "a2ui_surface",
                                "surface": surf,
                            })

                        cards_displayed = [c.get("cardType", "card") for c in native_ui_cards]
                        if native_a2ui_surfaces:
                            cards_displayed.append("a2ui_surface")

                        if delegate_id and not delegate_resolved:
                            server.complete_live_task(
                                delegate_id,
                                ok=True,
                                result=ui_full_msg or full_ai_msg,
                                cards_displayed=cards_displayed,
                            )
                            delegate_resolved = True
                        elif is_system_turn and proactive_kind in ("file_agent_done", "agy_done"):
                            server.notify_live_background_completion(
                                proactive_kind,
                                result=ui_full_msg or full_ai_msg,
                                cards_displayed=cards_displayed,
                            )

                        # 1. Append final text to active messages sequence
                        messages.append(
                            {"role": "assistant", "content": full_ai_msg})

                        # 2. Append to Legacy Memory and Session Tracker
                        history_user_label = (
                            f"[System: {proactive_kind}]" if is_system_turn else command
                        )
                        chat_history.append(
                            {"user": history_user_label, "aiden": full_ai_msg})
                        session_history.append(
                            {"user": history_user_label, "aiden": full_ai_msg})
                        if len(chat_history) > 20:
                            chat_history.pop(0)

                        # ⚡ 3. THE SMART TRIMMER: Process this turn into Working Memory ⚡
                        # Preserve exact tool output strings in working_memory so OpenAI's
                        # prefix KV cache remains 100% intact across turns (strip Base64 screen vision images).
                        # If server-side compaction ran during this turn, drop pre-compaction history and keep
                        # from the latest `compaction` item forward so we never duplicate compressed turns.
                        new_turn_messages = messages[turn_start_index:]
                        cleaned_turn = []
                        last_compaction_idx = -1
                        for idx, msg in enumerate(new_turn_messages):
                            if msg.get("type") == "function_call_output":
                                msg.pop("_tool_name", None)
                                msg["output"] = _strip_images_from_tool_output(msg.get("output", ""))
                            if msg.get("type") == "compaction":
                                last_compaction_idx = idx
                            cleaned_turn.append(msg)

                        if last_compaction_idx != -1:
                            working_memory = cleaned_turn[last_compaction_idx:]
                            system_ans.reset_prompt_delta()
                            print(f"🗜️ [COMPACTION] Replaced old working_memory with compacted state ({len(working_memory)} items).")
                        else:
                            working_memory.extend(cleaned_turn)

                        break

                if current_turn >= max_turns:
                    print(
                        "\n💀 [SYSTEM] Smart Chain hit the Max Turn Limit (Infinite Loop Protection).")
                    chat_history.append({"user": command, "aiden": full_ai_msg})
                    session_history.append({"user": command, "aiden": full_ai_msg})
                    if delegate_id and not delegate_resolved:
                        server.complete_live_task(
                            delegate_id,
                            ok=bool(full_ai_msg),
                            result=full_ai_msg,
                            error="Reached maximum tool turn limit.",
                        )
                        delegate_resolved = True

                # ⚡ --- EMERGENCY WORKING MEMORY BACKSTOP --- ⚡
                # Server-side compaction handles normal long sessions cleanly at 16k tokens;
                # this high-water guardrail (80k chars -> 20k chars) only acts as an emergency OOM safety net.
                def _msg_char_len(m: dict) -> int:
                    if m.get("type") == "tool_search_output":
                        return len(json.dumps(m.get("tools", []), ensure_ascii=False))
                    return len(str(m.get("content") or m.get("output") or m.get("arguments") or m.get("encrypted_content") or ""))

                WORKING_MEMORY_HIGH_CHARS = 80000
                WORKING_MEMORY_LOW_CHARS = 20000
                total_chars = sum(_msg_char_len(msg) for msg in working_memory)
                if total_chars > WORKING_MEMORY_HIGH_CHARS:
                    print(
                        f"\n>> [SYSTEM] Emergency working memory ceiling reached ({total_chars:,} chars). Pruning cleanly to <= {WORKING_MEMORY_LOW_CHARS:,} chars...")
                    kept = []
                    kept_chars = 0
                    for msg in reversed(working_memory):
                        c = _msg_char_len(msg)
                        if kept and (kept_chars + c) > WORKING_MEMORY_LOW_CHARS:
                            break
                        kept.append(msg)
                        kept_chars += c
                    kept.reverse()
                    while kept and kept[0].get("role") != "user" and kept[0].get("type") != "compaction":
                        kept.pop(0)
                    working_memory = kept
                    system_ans.reset_prompt_delta()
                    print(
                        f">> [SYSTEM] Short-term context pruned cleanly ({len(working_memory)} items, {sum(_msg_char_len(m) for m in working_memory):,} chars).")

            except Exception as e:
                print(f"\n🔴 [CRITICAL BRAIN ERROR]: {e}\n")
                if delegate_id and not delegate_resolved:
                    server.complete_live_task(delegate_id, ok=False, error=str(e))
                    delegate_resolved = True
                await server.broadcast_event_async({
                    "type": "error",
                    "message": f"Error: {str(e)}",
                })
            finally:
                if delegate_id and not delegate_resolved:
                    server.complete_live_task(
                        delegate_id,
                        ok=False,
                        error="Task was interrupted before completion.",
                    )
                    delegate_resolved = True

    await openai_ws.close()
    await server.stop_ws_server()


if __name__ == "__main__":
    # 1. Silently update the App Registry in RAM on boot
    print(">> [SYSTEM] Synchronizing Master App Registry in RAM...")
    threading.Thread(target=update_registry, daemon=True).start()

    # 2. Boot the in-memory Autonomic Nervous System
    print(">> [SYSTEM] Booting Autonomic Nervous System (ANS)...")
    threading.Thread(target=run_ans, daemon=True).start()

    # 3. Boot the Dynamic Physical Shortcut Detector (Ctrl + Shift + Space)
    print(">> [SYSTEM] Booting Dynamic Physical Shortcut Detector...")
    init_shortcut_detector(shortcut_wake_event, shortcut_sleep_event)

    # 4. Start the headless CLI & WebSocket loop
    try:
        asyncio.run(main_loop())
    except KeyboardInterrupt:
        stop_event.set()
        system_ans.stop()
        detector = get_shortcut_detector()
        if detector:
            detector.stop()
        print("\nSystems shutting down.")
