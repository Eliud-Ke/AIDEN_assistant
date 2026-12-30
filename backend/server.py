import asyncio
import atexit
import importlib.util
import json
import os
import queue
import random
import re
import subprocess
import sys
import threading
import time
import uuid
from pathlib import Path
from typing import Any, Dict, Optional, Set, Tuple
import websockets

if sys.platform == "win32":
    try:
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")
        sys.stderr.reconfigure(encoding="utf-8", errors="replace")
    except Exception:
        pass

# Connected WebSocket clients (Launcher Window + Chat Pill Window)
_connected_clients: Set[Any] = set()
_server_loop: Optional[asyncio.AbstractEventLoop] = None
_ws_server: Optional[Any] = None

# Thread-safe command queue from UI -> main.py (str or structured dict with text)
ui_command_queue: "queue.Queue[Any]" = queue.Queue()

# Thread-safe mid-flight steering queue from Gemini Live -> main.py (during an active delegated task)
live_steer_queue: "queue.Queue[str]" = queue.Queue()

# In-process pre-warmed Gemini Live controller (backend/live-main.py)
_live_controller: Optional[Any] = None
_live_lock = threading.Lock()
_cancel_task_event: Optional[threading.Event] = None

# Single-task Live delegation state machine (strict 1 active task at a time)
_active_task_lock = threading.Lock()
_active_task: Dict[str, Any] = {
    "task_id": "",
    "request": "",
    "status": "idle",        # idle | running | completed | cancelled | failed
    "current_step": "",
    "steps_log": [],
    "started_at": 0.0,
    "finished_at": 0.0,
    "last_spoken_progress_at": 0.0,
    "result": "",
    "error": "",
    "cards_displayed": [],
}

_CARD_TAG_STRIP_RE = re.compile(
    r"::(?:weather|gmail|calendar|location|youtube|spotify-[a-z-]+|a2ui)-card\[[\s\S]*?\]::|::system-slider\[[\s\S]*?\]::",
    flags=re.IGNORECASE,
)


def set_cancel_task_event(ev: threading.Event) -> None:
    """Registers main.py's dedicated cancel_task_event (aborts active turn without sleeping)."""
    global _cancel_task_event
    _cancel_task_event = ev


def _clean_delegated_result_text(raw_text: str) -> str:
    """Strips embedded UI card tags so the voice agent receives clean spoken-ready text."""
    cleaned = _CARD_TAG_STRIP_RE.sub("", raw_text or "")
    cleaned = re.sub(r"\n{3,}", "\n\n", cleaned).strip()
    return cleaned


def push_live_context_message(text: str, turn_complete: bool = True) -> bool:
    """Pushes a progress or completion message straight into the active Gemini Live session."""
    if not text:
        return False
    with _live_lock:
        ctrl = _live_controller
    if ctrl is None:
        return False
    try:
        return bool(ctrl.push_context_message(text, turn_complete=turn_complete))
    except Exception as e:
        print(f"⚠️ [LIVE PUSH] Failed to push context to Live session: {e}")
        return False


def delegate_live_task(request_text: str) -> Dict[str, Any]:
    """
    Queues a task from Gemini Live into main.py's command queue with strict 1-task concurrency.
    Returns immediately with status='started' or busy=True if another task is already running.
    """
    clean_req = (request_text or "").strip()
    if not clean_req:
        return {"ok": False, "error": "Delegated request cannot be empty."}

    now = time.time()
    with _active_task_lock:
        if _active_task["status"] == "running":
            elapsed = round(max(0.0, now - _active_task["started_at"]), 1)
            return {
                "ok": False,
                "busy": True,
                "active_task": _active_task["request"],
                "current_step": _active_task["current_step"] or "Working",
                "elapsed_seconds": elapsed,
                "message": (
                    f"Already busy with another task ('{_active_task['request']}', "
                    f"currently: {_active_task['current_step'] or 'Working'}). "
                    "Use `steer_task(instruction=...)` to adjust or add to the running task in-flight, "
                    "or `stop_task()` to cancel it completely."
                ),
            }

        task_id = str(uuid.uuid4())
        _active_task.update({
            "task_id": task_id,
            "request": clean_req,
            "status": "running",
            "current_step": "Starting task",
            "steps_log": [],
            "started_at": now,
            "finished_at": 0.0,
            "last_spoken_progress_at": now,
            "result": "",
            "error": "",
            "cards_displayed": [],
        })

    if _cancel_task_event is not None:
        _cancel_task_event.clear()
    clear_pending_live_steers()

    ui_command_queue.put({
        "text": clean_req,
        "delegate_id": task_id,
        "from_live_agent": True,
    })
    if not _current_state["isAwake"] and _wake_event is not None:
        _wake_event.set()
    print(f"📨 [LIVE DELEGATE] Started task {task_id[:8]} -> main.py: {clean_req[:90]}")
    return {
        "ok": True,
        "status": "started",
        "task_id": task_id,
        "request": clean_req,
    }


def get_live_task_progress() -> Dict[str, Any]:
    """Returns a live RAM snapshot of the current/last delegated task for check_task_progress()."""
    now = time.time()
    with _active_task_lock:
        st = _active_task["status"]
        started = _active_task["started_at"]
        finished = _active_task["finished_at"]
        elapsed = 0.0
        if started > 0:
            elapsed = round(max(0.0, (finished if finished > 0 else now) - started), 1)
        payload: Dict[str, Any] = {
            "ok": True,
            "status": st,
            "active": (st == "running"),
            "request": _active_task["request"],
            "current_step": _active_task["current_step"],
            "steps_completed": list(_active_task["steps_log"][-8:]),
            "elapsed_seconds": elapsed,
        }
        if st == "completed":
            payload["result"] = _active_task["result"]
            if _active_task["cards_displayed"]:
                payload["visual_cards_on_screen"] = list(_active_task["cards_displayed"])
        elif st == "failed":
            payload["error"] = _active_task["error"]
        return payload


def update_live_task_ui_tag(tag: str) -> None:
    """Updates current_step whenever main.py broadcasts a UI status tag during a running task."""
    clean_tag = (tag or "").strip()
    if not clean_tag:
        return
    with _active_task_lock:
        if _active_task["status"] == "running":
            _active_task["current_step"] = clean_tag


def record_live_task_step(
    task_id: str,
    tool_names: list,
    turn_num: int = 0,
    step_label: str = "",
) -> None:
    """
    Records a completed tool turn on the active delegated task (readable on demand via
    check_task_progress) without pinging/interrupting Gemini Live mid-task.
    """
    tools_str = ", ".join(tool_names) if tool_names else "step"
    label = (step_label or "").strip() or f"Completed {tools_str}"

    with _active_task_lock:
        if _active_task["status"] != "running" or (task_id and _active_task["task_id"] != task_id):
            return
        _active_task["current_step"] = label
        _active_task["steps_log"].append(label)


def complete_live_task(
    task_id: str,
    ok: bool,
    result: str = "",
    error: str = "",
    cards_displayed: Optional[list] = None,
) -> None:
    """Marks the active delegated task complete/failed and pushes a spoken completion signal to Gemini Live."""
    if not task_id:
        return
    clean_res = _clean_delegated_result_text(result)
    cards = list(cards_displayed or [])

    with _active_task_lock:
        if _active_task["task_id"] != task_id:
            return
        if _active_task["status"] == "cancelled":
            return
        req_text = _active_task["request"]
        _active_task["status"] = "completed" if ok else "failed"
        _active_task["finished_at"] = time.time()
        _active_task["current_step"] = "Completed" if ok else "Failed"
        _active_task["result"] = clean_res or ("Task completed." if ok else "")
        _active_task["error"] = error or ""
        _active_task["cards_displayed"] = cards

    if ok:
        cards_note = f" Visual cards now displayed on screen: {', '.join(cards)}." if cards else ""
        msg = (
            f"[TASK COMPLETED] The delegated task '{req_text}' is now finished.\n"
            f"Result from supporting agent: {clean_res or 'Completed successfully.'}{cards_note}\n"
            "Proactively tell the user naturally and concisely that it's done and share the result."
        )
    else:
        msg = (
            f"[TASK FAILED] The delegated task '{req_text}' could not complete.\n"
            f"Reason: {error or 'Unknown error.'}\n"
            "Briefly let the user know what happened."
        )
    push_live_context_message(msg, turn_complete=True)


def notify_live_background_completion(
    proactive_kind: str,
    result: str = "",
    cards_displayed: Optional[list] = None,
) -> None:
    """Pushes completion of background File Agent / Antigravity jobs directly to Gemini Live if active."""
    clean_res = _clean_delegated_result_text(result)
    cards = list(cards_displayed or [])
    cards_note = f" Visual cards on screen: {', '.join(cards)}." if cards else ""
    msg = (
        f"[BACKGROUND TASK COMPLETED ({proactive_kind})] "
        f"Result: {clean_res or 'Completed.'}{cards_note}\n"
        "Proactively tell the user naturally and concisely what finished."
    )
    push_live_context_message(msg, turn_complete=True)


def clear_pending_live_steers() -> None:
    """Drains any queued mid-flight live steering instructions."""
    while not live_steer_queue.empty():
        try:
            live_steer_queue.get_nowait()
        except queue.Empty:
            break


def pop_pending_live_steers() -> list[str]:
    """Non-blocking pop of all queued mid-flight live steering instructions in FIFO order."""
    items: list[str] = []
    while not live_steer_queue.empty():
        try:
            val = live_steer_queue.get_nowait()
            if val:
                items.append(val)
        except queue.Empty:
            break
    return items


def steer_active_live_task(instruction: str) -> Dict[str, Any]:
    """
    Queues a live mid-flight steering tweak for the currently running delegated task in main.py
    (sent via OpenAI `response.steer` over Persistent WebSocket or injected before the next tool step).
    """
    clean_instr = (instruction or "").strip()
    if not clean_instr:
        return {"ok": False, "error": "Steering instruction cannot be empty."}

    with _active_task_lock:
        is_running = (_active_task["status"] == "running")
        active_req = _active_task["request"]
        if is_running:
            _active_task["current_step"] = "Adjusting task"

    if not is_running:
        return {
            "ok": False,
            "active": False,
            "message": "No delegated task is currently running. Call delegate_task(request=...) to start a new task instead.",
        }

    live_steer_queue.put(clean_instr)
    broadcast_ui_tag("Adjusting course")
    print(f"🧭 [LIVE STEER] Queued mid-flight steer for '{active_req[:50]}': {clean_instr[:90]}")
    return {
        "ok": True,
        "steered": True,
        "active_task": active_req,
        "instruction": clean_instr,
        "message": "Steering update sent live to the supporting agent without cancelling the task.",
    }


def stop_active_live_task() -> Dict[str, Any]:
    """
    Aborts the currently running delegated task (plus any background Antigravity/File Agent jobs)
    WITHOUT putting Aiden to sleep or stopping Live Mode, and returns the HUD to the compact Listening pill.
    """
    with _active_task_lock:
        was_running = (_active_task["status"] == "running")
        prev_req = _active_task["request"]
        if was_running:
            _active_task["status"] = "cancelled"
            _active_task["finished_at"] = time.time()
            _active_task["current_step"] = "Cancelled"

    if _cancel_task_event is not None:
        _cancel_task_event.set()

    # Clear any queued delegated commands or pending steers not yet picked up by main.py
    clear_pending_ui_commands()
    clear_pending_live_steers()

    # Also cancel any active background Antigravity or File Agent jobs
    bg_cancelled = False
    try:
        import tools_antigravity
        if tools_antigravity.has_active_work_job() or tools_antigravity.has_active_plan_run():
            tools_antigravity.agy_cancel_task("")
            tools_antigravity.agy_cancel_plan_run("")
            bg_cancelled = True
    except Exception:
        pass
    try:
        import file_agent
        if hasattr(file_agent, "stop_file_hunt"):
            res = file_agent.stop_file_hunt("")
            if res and "stopped" in str(res).lower():
                bg_cancelled = True
    except Exception:
        pass

    # Return HUD pill smoothly to compact Listening pill while keeping Live Mode running
    broadcast_event({"type": "live_return_to_listening"})

    if was_running or bg_cancelled:
        print(f"🛑 [LIVE DELEGATE] Stopped active task: {prev_req[:80]}")
        return {
            "ok": True,
            "stopped": True,
            "cancelled_task": prev_req or "background task",
            "message": "Active task stopped cleanly.",
        }
    return {
        "ok": True,
        "stopped": False,
        "message": "No task was currently running.",
    }


def reset_live_task_state(reason: str = "Live mode stopped.") -> None:
    """Resets active task tracking when Live mode stops or Aiden enters full sleep."""
    with _active_task_lock:
        if _active_task["status"] == "running":
            _active_task["status"] = "cancelled"
            _active_task["finished_at"] = time.time()
            _active_task["current_step"] = reason


def _find_live_main_script() -> Optional[Path]:
    """Resolves live-main.py in both dev source trees and frozen PyInstaller bundles."""
    candidates = [
        Path(__file__).resolve().parent / "live-main.py",
    ]
    if getattr(sys, "frozen", False):
        meipass = getattr(sys, "_MEIPASS", None)
        if meipass:
            candidates.insert(0, Path(meipass) / "live-main.py")
        candidates.insert(1, Path(sys.executable).resolve().parent / "live-main.py")
        candidates.insert(2, Path(sys.executable).resolve().parent / "_internal" / "live-main.py")
    for p in candidates:
        if p.is_file():
            return p
    return None


def _read_filtered_ans_state() -> Dict[str, Any]:
    """Reads the filtered 7-field ANS snapshot directly from RAM for Live Mode tool RPC."""
    try:
        try:
            from ans import system_ans
        except ImportError:
            from backend.ans import system_ans  # type: ignore

        with system_ans.lock:
            snapshot: Dict[str, Any] = {
                "ok": True,
                "ans_active": bool(system_ans.should_run()),
                "user": system_ans.state.get("user_name", ""),
                "time": system_ans.state.get("time_str", ""),
                "vitals": system_ans.state.get("vitals_str", ""),
                "focus": system_ans.state.get("focus_str", ""),
                "vibe": system_ans.state.get("vibe_str", ""),
            }
            if system_ans.state.get("open_windows_str"):
                snapshot["open_windows"] = system_ans.state["open_windows_str"]
            if system_ans.state.get("media_str"):
                snapshot["media"] = system_ans.state["media_str"]
        if not snapshot["ans_active"]:
            snapshot["note"] = "Main backend is in sleep mode, so live vitals/window telemetry may be stale."
        return snapshot
    except Exception as e:
        return {"ok": False, "error": str(e)}


class _LiveSidecarProxy:
    """
    Manages a warm persistent live-main.py --daemon child process (isolated OS process & GIL!)
    with NDJSON IPC over stdin/stdout. Provides instant connects (~1.5s) with ZERO GIL contention
    against main.py's multi-step tools, OpenAI streaming, File Agent, or Antigravity jobs.
    """

    def __init__(self) -> None:
        self._lock = threading.Lock()
        self._write_lock = threading.Lock()
        self._proc: Optional[subprocess.Popen] = None
        self._ready_event = threading.Event()
        self._status_cb: Optional[Any] = None
        self._audio_level_cb: Optional[Any] = None

    def _build_sidecar_cmd(self) -> Optional[list]:
        if getattr(sys, "frozen", False):
            return [sys.executable, "--live-daemon"]
        script_path = _find_live_main_script()
        if script_path is None:
            return None
        return [sys.executable, "-u", str(script_path), "--daemon"]

    def ensure_running(self) -> bool:
        with self._lock:
            if self._proc is not None and self._proc.poll() is None:
                return True
            cmd = self._build_sidecar_cmd()
            if not cmd:
                print("⚠️ [LIVE SIDECAR] live-main.py not found.")
                return False
            self._ready_event.clear()
            creation_flags = subprocess.CREATE_NO_WINDOW if os.name == "nt" else 0
            try:
                cwd = str(Path(__file__).resolve().parent)
                env = os.environ.copy()
                env["PYTHONUTF8"] = "1"
                env["PYTHONIOENCODING"] = "utf-8"
                proc = subprocess.Popen(
                    cmd,
                    cwd=cwd,
                    env=env,
                    stdin=subprocess.PIPE,
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                    text=True,
                    encoding="utf-8",
                    errors="replace",
                    bufsize=1,
                    creationflags=creation_flags,
                )
            except Exception as e:
                print(f"⚠️ [LIVE SIDECAR] Failed to spawn daemon: {e}")
                return False
            self._proc = proc

        threading.Thread(target=self._read_stdout, args=(proc,), daemon=True, name="AidenLiveSidecarOut").start()
        threading.Thread(target=self._read_stderr, args=(proc,), daemon=True, name="AidenLiveSidecarErr").start()
        return True

    def _send_cmd(self, obj: Dict[str, Any]) -> bool:
        with self._lock:
            proc = self._proc
        if proc is None or proc.poll() is not None or proc.stdin is None:
            return False
        line = json.dumps(obj, ensure_ascii=False) + "\n"
        with self._write_lock:
            try:
                proc.stdin.write(line)
                proc.stdin.flush()
                return True
            except Exception:
                return False

    def _handle_tool_rpc(self, call_id: str, name: str, args: Dict[str, Any]) -> None:
        try:
            if name == "get_consciousness_state":
                payload = _read_filtered_ans_state()
            elif name == "delegate_task":
                payload = delegate_live_task(str(args.get("request") or ""))
            elif name == "steer_task":
                payload = steer_active_live_task(str(args.get("instruction") or ""))
            elif name == "check_task_progress":
                payload = get_live_task_progress()
            elif name == "stop_task":
                payload = stop_active_live_task()
            else:
                payload = {"ok": False, "error": f"Unknown tool: {name}"}
        except Exception as e:
            payload = {"ok": False, "error": str(e)}
        self._send_cmd({"cmd": "tool_reply", "call_id": call_id, "payload": payload})

    def _read_stdout(self, proc: subprocess.Popen) -> None:
        try:
            if proc.stdout is None:
                return
            for raw_line in proc.stdout:
                line = raw_line.strip()
                if not line:
                    continue
                try:
                    msg = json.loads(line)
                except Exception:
                    continue
                ev = msg.get("event")
                if ev == "ready":
                    self._ready_event.set()
                    print("⚡ [LIVE SIDECAR] Warm worker ready in isolated OS process (zero GIL contention).")
                elif ev == "status":
                    cb = self._status_cb
                    if cb:
                        cb(str(msg.get("status") or ""), str(msg.get("message") or ""))
                elif ev == "audio_level":
                    cb = self._audio_level_cb
                    if cb:
                        cb(float(msg.get("user", 0.0)), float(msg.get("ai", 0.0)))
                elif ev == "tool_request":
                    call_id = str(msg.get("call_id") or "")
                    name = str(msg.get("name") or "")
                    args = msg.get("args") if isinstance(msg.get("args"), dict) else {}
                    if call_id and name:
                        threading.Thread(
                            target=self._handle_tool_rpc,
                            args=(call_id, name, args),
                            daemon=True,
                        ).start()
        except Exception as e:
            print(f"⚠️ [LIVE SIDECAR] Stdout reader error: {e}")
        finally:
            with self._lock:
                is_cur = (self._proc is proc)
                if is_cur:
                    self._proc = None
            if is_cur and self._status_cb:
                self._status_cb("stopped", "")

    def _read_stderr(self, proc: subprocess.Popen) -> None:
        try:
            if proc.stderr is None:
                return
            for raw_line in proc.stderr:
                line = raw_line.rstrip()
                if line:
                    print(f"[LIVE] {line}")
        except Exception:
            pass

    def start(self, status_cb: Any = None, audio_level_cb: Any = None) -> None:
        self._status_cb = status_cb
        self._audio_level_cb = audio_level_cb
        if not self.ensure_running():
            if status_cb:
                status_cb("error", "Failed to start isolated Gemini Live worker.")
            return
        self._ready_event.wait(timeout=12.0)
        if not self._send_cmd({"cmd": "start"}):
            if status_cb:
                status_cb("error", "Gemini Live worker was not ready.")

    def stop(self, notify: bool = True, status_cb: Any = None) -> None:
        self._status_cb = None
        self._audio_level_cb = None
        self._send_cmd({"cmd": "stop", "notify": False})
        if notify and status_cb:
            status_cb("stopped", "")

    def push_context_message(self, text: str, turn_complete: bool = True) -> bool:
        return self._send_cmd({
            "cmd": "push_context",
            "text": text,
            "turn_complete": bool(turn_complete),
        })

    def shutdown(self) -> None:
        with self._lock:
            proc = self._proc
            self._proc = None
        if proc is None:
            return
        try:
            if proc.poll() is None:
                if proc.stdin is not None:
                    try:
                        proc.stdin.write('{"cmd":"shutdown"}\n')
                        proc.stdin.flush()
                    except Exception:
                        pass
                try:
                    proc.wait(timeout=1.2)
                except subprocess.TimeoutExpired:
                    proc.terminate()
                    try:
                        proc.wait(timeout=1.0)
                    except subprocess.TimeoutExpired:
                        proc.kill()
        except Exception:
            pass


def _ensure_live_controller() -> Optional[Any]:
    """Returns the warm persistent _LiveSidecarProxy singleton (spawns isolated process once)."""
    global _live_controller
    with _live_lock:
        if _live_controller is None:
            _live_controller = _LiveSidecarProxy()
        ctrl = _live_controller
    ctrl.ensure_running()
    return ctrl


def preload_live_mode_async() -> None:
    """Pre-spawns the warm isolated Gemini Live sidecar process at backend boot."""
    def _warm():
        _ensure_live_controller()

    threading.Thread(target=_warm, daemon=True, name="AidenLivePreload").start()


def _on_live_status(status: str, message: str = "") -> None:
    ev: Dict[str, Any] = {"type": "live_status", "status": status}
    if message:
        ev["message"] = message
    broadcast_event(ev)


def _on_live_audio_level(user_level: float, ai_level: float) -> None:
    broadcast_event({
        "type": "live_audio_level",
        "user": round(float(user_level), 3),
        "ai": round(float(ai_level), 3),
    })


def stop_live_mode(broadcast: bool = True) -> None:
    """Immediately stops the active Gemini Live voice session (keeps warm sidecar alive for next instant start)."""
    reset_live_task_state("Live mode stopped.")
    with _live_lock:
        ctrl = _live_controller
    if ctrl is not None:
        ctrl.stop(notify=broadcast, status_cb=_on_live_status if broadcast else None)
        print("🛑 [LIVE] Gemini Live session stopped.")


def shutdown_live_sidecar() -> None:
    """Cleanly terminates the persistent sidecar worker process when main.py exits."""
    reset_live_task_state("Backend shutting down.")
    with _live_lock:
        ctrl = _live_controller
    if ctrl is not None and hasattr(ctrl, "shutdown"):
        ctrl.shutdown()


def start_live_mode() -> None:
    """Starts a Gemini Live voice session in the pre-warmed isolated sidecar process."""
    broadcast_event({"type": "live_status", "status": "connecting"})

    def _launch():
        ctrl = _ensure_live_controller()
        if ctrl is None:
            _on_live_status("error", "Failed to initialize Gemini Live worker.")
            return
        ctrl.start(status_cb=_on_live_status, audio_level_cb=_on_live_audio_level)

    threading.Thread(target=_launch, daemon=True, name="AidenLiveStart").start()


atexit.register(shutdown_live_sidecar)

# UI surface visibility state (tracks whether chat_pill is minimized to 68x68 Living Cube)
_ui_surface_lock = threading.Lock()
_ui_surface_state: Dict[str, Any] = {
    "pipMinimized": False,
}

# Turn-Barrier System Mailbox (proactive turns like Antigravity completion or inline card dismissal)
_system_mailbox_lock = threading.Lock()
_system_mailbox: list = []

# References to main.py threading events
_wake_event: Optional[threading.Event] = None
_sleep_event: Optional[threading.Event] = None
_stop_event: Optional[threading.Event] = None

# Active state snapshot sent immediately to newly connected UI clients
_current_state: Dict[str, Any] = {
    "isAwake": False,
    "wakeSource": None,
    "mood": None,
}


def init_bridge(
    wake_event: threading.Event,
    sleep_event: threading.Event,
    stop_event: threading.Event,
):
    """Links main.py's coordination events with the WebSocket server."""
    global _wake_event, _sleep_event, _stop_event
    _wake_event = wake_event
    _sleep_event = sleep_event
    _stop_event = stop_event
    preload_live_mode_async()


def set_ui_pip_minimized(minimized: bool) -> None:
    """Updates whether ChatPill is currently soft-hidden (minimized via Escape)."""
    with _ui_surface_lock:
        _ui_surface_state["pipMinimized"] = bool(minimized)


def is_ui_pip_minimized() -> bool:
    """Returns True when ChatPill is soft-hidden (minimized via Escape)."""
    with _ui_surface_lock:
        return bool(_ui_surface_state["pipMinimized"])


def enqueue_system_turn(
    kind: str,
    prompt: str,
    job_id: str = "",
    require_maximized: bool = True,
    ui_tag: str = "",
) -> None:
    """
    Thread-safe push into the Turn-Barrier Mailbox.
    Delivered strictly between active LLM turns so it can never collide with an in-flight stream.
    """
    entry = {
        "kind": kind,
        "prompt": prompt,
        "job_id": job_id,
        "require_maximized": bool(require_maximized),
        "ui_tag": ui_tag,
    }
    with _system_mailbox_lock:
        if job_id:
            for existing in _system_mailbox:
                if existing.get("kind") == kind and existing.get("job_id") == job_id:
                    return
        _system_mailbox.append(entry)


def remove_system_turns_for_job(job_id: str, kinds: Optional[tuple] = None) -> None:
    """Removes queued mailbox items for a job (e.g. if canceled or already checked manually)."""
    if not job_id:
        return
    with _system_mailbox_lock:
        _system_mailbox[:] = [
            item
            for item in _system_mailbox
            if not (
                item.get("job_id") == job_id
                and (kinds is None or item.get("kind") in kinds)
            )
        ]


def pop_ready_system_turn() -> Optional[Dict[str, Any]]:
    """
    Pops the next eligible Turn-Barrier system turn.
    Items with require_maximized=True remain safely queued while minimized to PiP Cube,
    then fire immediately the moment the user expands back into ChatPill.
    """
    minimized = bool(_connected_clients) and is_ui_pip_minimized()
    with _system_mailbox_lock:
        for idx, item in enumerate(_system_mailbox):
            if item.get("require_maximized") and minimized:
                continue
            return _system_mailbox.pop(idx)
    return None


def clear_transient_system_turns_on_sleep() -> None:
    """Clears all queued system turns when AIDEN enters Full Sleep (active tasks are cancelled)."""
    stop_live_mode(broadcast=True)
    with _system_mailbox_lock:
        _system_mailbox.clear()


def get_pending_ui_command() -> Optional[Any]:
    """Non-blocking pop of the next user command sent from the Chat Pill UI."""
    try:
        return ui_command_queue.get_nowait()
    except queue.Empty:
        return None


def clear_pending_ui_commands():
    """Clears any queued commands when transitioning to sleep."""
    while not ui_command_queue.empty():
        try:
            ui_command_queue.get_nowait()
        except queue.Empty:
            break


async def _send_safe(ws: Any, message_str: str):
    try:
        await ws.send(message_str)
    except Exception:
        _connected_clients.discard(ws)


async def broadcast_event_async(payload: Dict[str, Any]):
    """Direct non-blocking async broadcast with zero queuing latency."""
    if not _connected_clients:
        return
    message_str = json.dumps(payload)
    clients_snapshot = list(_connected_clients)
    await asyncio.gather(
        *[_send_safe(ws, message_str) for ws in clients_snapshot],
        return_exceptions=True,
    )


def broadcast_event(payload: Dict[str, Any]):
    """Thread-safe broadcast fallback for background threads."""
    global _server_loop
    if _server_loop is None or _server_loop.is_closed():
        return
    try:
        asyncio.run_coroutine_threadsafe(broadcast_event_async(payload), _server_loop)
    except Exception:
        pass


async def broadcast_state_async(
    is_awake: bool,
    wake_source: Optional[str] = None,
    mood: Optional[str] = None,
):
    """Updates and asynchronously broadcasts Aiden's sleep/awake state to the UI."""
    _current_state["isAwake"] = is_awake
    _current_state["wakeSource"] = wake_source
    if mood is not None:
        _current_state["mood"] = mood

    await broadcast_event_async({
        "type": "state",
        "isAwake": is_awake,
        "backendOnline": True,
        "wakeSource": wake_source,
        "mood": _current_state.get("mood"),
    })


def broadcast_state(
    is_awake: bool,
    wake_source: Optional[str] = None,
    mood: Optional[str] = None,
):
    """Thread-safe sync wrapper for broadcast_state."""
    global _server_loop
    if _server_loop and not _server_loop.is_closed():
        try:
            asyncio.run_coroutine_threadsafe(
                broadcast_state_async(is_awake, wake_source, mood), _server_loop
            )
            return
        except Exception:
            pass
    _current_state["isAwake"] = is_awake


async def broadcast_ui_tag_async(tag: str, connector: Optional[str] = None):
    """Directly pushes an active execution status tag to the Reply Window."""
    update_live_task_ui_tag(tag)
    payload: Dict[str, Any] = {
        "type": "ui_tag",
        "tag": tag,
    }
    if connector:
        payload["connector"] = connector
    await broadcast_event_async(payload)


def broadcast_ui_tag(tag: str, connector: Optional[str] = None):
    """Sync wrapper for broadcast_ui_tag."""
    payload: Dict[str, Any] = {
        "type": "ui_tag",
        "tag": tag,
    }
    if connector:
        payload["connector"] = connector
    broadcast_event(payload)


async def broadcast_stream_start():
    """Immediately notifies the Reply Window that text token streaming has begun."""
    await broadcast_event_async({
        "type": "stream_start",
    })


async def broadcast_stream_chunk(token: str, full_content: str):
    """Directly flushes an individual LLM token to the Reply Window in real-time."""
    await broadcast_event_async({
        "type": "stream_chunk",
        "token": token,
        "fullContent": full_content,
    })


def estimate_response_height(text: str, connectors: Optional[list] = None) -> float:
    """Calculates estimated pixel height of response card for DWM & Chromium lockstep animation."""
    # Base container: top padding (16px) + speaker/close button headroom (32px) + bottom margin/padding (32px)
    base_h = 80.0

    clean_text = (text or "").strip()
    has_a2ui_card = "::a2ui-card[" in clean_text
    if has_a2ui_card:
        import re as _re
        clean_text = _re.sub(r"::a2ui-card\[[\s\S]*?\]::", "", clean_text).strip()
    if clean_text:
        lines = clean_text.split("\n")
        total_wrapped_lines = 0
        for line in lines:
            trimmed = line.strip()
            if not trimmed:
                total_wrapped_lines += 1
                continue
            # Approximately 52 chars per line inside 430px text wrap at 14px Segoe UI Variable
            wrapped = max(1, (len(trimmed) + 51) // 52)
            total_wrapped_lines += wrapped
        # ~22px line height per rendered markdown line
        text_h = total_wrapped_lines * 22.0
    else:
        text_h = 40.0

    # Extra height for embedded cards
    conn_h = 220.0 if has_a2ui_card else 0.0
    if connectors:
        if any(c in connectors for c in ["spotify_track", "spotify_artist", "spotify_album", "spotify"]):
            conn_h += 135.0
        elif any(c in connectors for c in ["clock", "weather"]):
            conn_h += 110.0
        else:
            conn_h += 50.0

    total_h = base_h + text_h + conn_h
    # Clamp to valid response card bounds (min 120px, max 620px matching CSS)
    return float(max(120.0, min(620.0, total_h)))


async def broadcast_stream_end(
    full_content: str,
    connectors: Optional[list] = None,
    target_height: Optional[float] = None,
    proactive_kind: Optional[str] = None,
):
    """Marks completion of the streamed assistant reply."""
    calc_h = target_height if target_height is not None else estimate_response_height(full_content, connectors)
    payload: Dict[str, Any] = {
        "type": "stream_end",
        "fullContent": full_content,
        "targetHeight": calc_h,
    }
    if connectors:
        payload["connectors"] = connectors
    if proactive_kind:
        payload["proactiveKind"] = proactive_kind
    await broadcast_event_async(payload)


async def handle_connection(websocket: Any):
    """Handles a single WebSocket client connection from Tauri (Launcher or Chat Pill)."""
    _connected_clients.add(websocket)
    print(f"🔗 [WS BRIDGE] UI client connected ({len(_connected_clients)} active).")

    # Send initial state snapshot immediately upon connection
    try:
        await websocket.send(json.dumps({
            "type": "state",
            "isAwake": _current_state["isAwake"],
            "backendOnline": True,
            "wakeSource": _current_state["wakeSource"],
            "mood": _current_state["mood"],
        }))
        try:
            try:
                import tools_antigravity
            except ImportError:
                from backend import tools_antigravity  # type: ignore
            plan_snap = tools_antigravity.get_active_plan_ui_snapshot()
            if plan_snap:
                await websocket.send(json.dumps(plan_snap))
            work_snap = tools_antigravity.get_active_work_ui_snapshot()
            if work_snap:
                await websocket.send(json.dumps(work_snap))
            warm_snap = tools_antigravity.get_warm_session_ui_snapshot()
            if warm_snap:
                await websocket.send(json.dumps(warm_snap))
        except Exception:
            pass

        async for raw_message in websocket:
            try:
                data = json.loads(raw_message)
            except Exception:
                data = {"type": "command", "text": str(raw_message)}

            msg_type = data.get("type")

            if msg_type == "command":
                text = str(data.get("text", "")).strip()
                if text:
                    print(f"💬 [WS BRIDGE] Command received from HUD: {text[:80]}")
                    ui_command_queue.put({"text": text})
                    if not _current_state["isAwake"] and _wake_event is not None:
                        _wake_event.set()

            elif msg_type == "hardware_control":
                # Real-time zero-latency hardware control (Volume / Brightness)
                control_action = data.get("action")
                level = data.get("level")
                muted = data.get("muted")
                try:
                    try:
                        import comtypes
                        comtypes.CoInitialize()
                    except Exception:
                        pass

                    if control_action == "volume":
                        from tools_system import set_system_volume
                        if level is not None:
                            set_system_volume(str(level))
                        elif muted is not None:
                            try:
                                from pycaw.pycaw import AudioUtilities
                                device = AudioUtilities.GetSpeakers()
                                volume = device.EndpointVolume
                                volume.SetMute(1 if muted else 0, None)
                            except Exception as mute_err:
                                print(f"⚠️ [HARDWARE CONTROL] Mute error: {mute_err}")
                    elif control_action == "brightness":
                        from tools_system import set_system_brightness
                        if level is not None:
                            set_system_brightness(str(level))
                except Exception as e:
                    print(f"⚠️ [HARDWARE CONTROL] Error: {e}")

            elif msg_type == "spotify_play":
                spotify_id = str(data.get("spotifyId", "")).strip()
                item_type = str(data.get("itemType", "track")).strip() or "track"
                if spotify_id:
                    def _run_spotify_play(sid: str, itype: str):
                        try:
                            if itype.strip().lower() == "playlist":
                                try:
                                    from tools_spotify import spotify_play_playlist
                                except ImportError:
                                    from backend.tools_spotify import spotify_play_playlist
                                res_msg = spotify_play_playlist(sid)
                            else:
                                try:
                                    from tools_spotify import spotify_play_item
                                except ImportError:
                                    from backend.tools_spotify import spotify_play_item
                                res_msg = spotify_play_item(sid, itype)
                            print(f"🎵 [SPOTIFY DIRECT PLAY] {itype}:{sid} -> {res_msg}")
                        except Exception as sp_err:
                            print(f"⚠️ [SPOTIFY DIRECT PLAY] Error: {sp_err}")
                    threading.Thread(
                        target=_run_spotify_play,
                        args=(spotify_id, item_type),
                        daemon=True,
                    ).start()

            elif msg_type == "clear_response":
                print("🧹 [WS BRIDGE] Clear response received.")

            elif msg_type == "live_start":
                print("🎙️ [WS BRIDGE] Live start requested from HUD.")
                start_live_mode()

            elif msg_type == "live_stop":
                print("🛑 [WS BRIDGE] Live stop requested from HUD.")
                stop_live_mode(broadcast=False)

            elif msg_type == "get_consciousness_state":
                req_id = data.get("requestId")
                try:
                    try:
                        from ans import system_ans
                    except ImportError:
                        from backend.ans import system_ans  # type: ignore

                    with system_ans.lock:
                        snapshot = {
                            "user": system_ans.state.get("user_name", ""),
                            "time": system_ans.state.get("time_str", ""),
                            "vitals": system_ans.state.get("vitals_str", ""),
                            "focus": system_ans.state.get("focus_str", ""),
                            "vibe": system_ans.state.get("vibe_str", ""),
                        }
                        if system_ans.state.get("open_windows_str"):
                            snapshot["open_windows"] = system_ans.state["open_windows_str"]
                        if system_ans.state.get("media_str"):
                            snapshot["media"] = system_ans.state["media_str"]
                        ans_active = bool(system_ans.should_run())

                    await _send_safe(
                        websocket,
                        json.dumps({
                            "type": "consciousness_state",
                            "requestId": req_id,
                            "ok": True,
                            "ansActive": ans_active,
                            "state": snapshot,
                        }),
                    )
                except Exception as ans_err:
                    await _send_safe(
                        websocket,
                        json.dumps({
                            "type": "consciousness_state",
                            "requestId": req_id,
                            "ok": False,
                            "error": str(ans_err),
                        }),
                    )
                await broadcast_event_async({
                    "type": "clear_response"
                })

            elif msg_type == "ui_surface":
                set_ui_pip_minimized(bool(data.get("pipMinimized", False)))

            elif msg_type == "agy_card_dismissed":
                job_id = str(data.get("job_id", "")).strip()
                try:
                    try:
                        import tools_antigravity
                    except ImportError:
                        from backend import tools_antigravity  # type: ignore
                    dismissed = tools_antigravity.mark_job_dismissed(job_id)
                except Exception as agy_err:
                    print(f"⚠️ [WS BRIDGE] agy_card_dismissed error: {agy_err}")
                    dismissed = None

                if dismissed:
                    dismiss_prompt = (
                        f"[ANTIGRAVITY INLINE CARD MINIMIZED - {dismissed['job_id']}]: "
                        f"The user has seen the live progress card for '{dismissed['task']}' and "
                        f"minimized/dismissed it to continue chatting with you while Antigravity keeps "
                        f"running in the background. Reply in ONE short, warm, natural sentence letting "
                        f"them know you will notify them as soon as it is done and asking if there is "
                        f"anything else they need right now. Do NOT call any tools."
                    )
                    print(f"🛠️ [WS BRIDGE] Inline Antigravity card dismissed for {dismissed['job_id']}; queuing acknowledgement.")
                    enqueue_system_turn(
                        kind="agy_dismissed",
                        prompt=dismiss_prompt,
                        job_id=dismissed["job_id"],
                        require_maximized=True,
                        ui_tag="Continuing in background",
                    )

            elif msg_type == "agy_stop_plan":
                plan_id = str(data.get("plan_id", "")).strip()
                def _run_agy_plan_stop(pid: str):
                    try:
                        try:
                            import tools_antigravity
                        except ImportError:
                            from backend import tools_antigravity  # type: ignore
                        res_msg = tools_antigravity.agy_cancel_plan_run(pid)
                        print(f"🛑 [WS BRIDGE] Direct inline plan stop for {pid or 'active'}: {res_msg}")
                    except Exception as stop_err:
                        print(f"⚠️ [WS BRIDGE] Direct inline plan stop error: {stop_err}")
                threading.Thread(
                    target=_run_agy_plan_stop,
                    args=(plan_id,),
                    daemon=True,
                ).start()

            elif msg_type == "agy_stop_task":
                job_id = str(data.get("job_id", "")).strip()
                def _run_agy_stop(jid: str):
                    try:
                        try:
                            import tools_antigravity
                        except ImportError:
                            from backend import tools_antigravity  # type: ignore
                        res_msg = tools_antigravity.agy_cancel_task(jid)
                        print(f"🛑 [WS BRIDGE] Direct inline stop for {jid or 'latest'}: {res_msg}")
                    except Exception as stop_err:
                        print(f"⚠️ [WS BRIDGE] Direct inline stop error: {stop_err}")
                threading.Thread(
                    target=_run_agy_stop,
                    args=(job_id,),
                    daemon=True,
                ).start()

            elif msg_type == "agy_close_session":
                def _run_agy_close_session():
                    try:
                        try:
                            import tools_antigravity
                        except ImportError:
                            from backend import tools_antigravity  # type: ignore
                        res_msg = tools_antigravity.agy_close_warm_session()
                        print(f"💤 [WS BRIDGE] Closed warm Antigravity session: {res_msg}")
                    except Exception as close_err:
                        print(f"⚠️ [WS BRIDGE] Close warm session error: {close_err}")
                threading.Thread(
                    target=_run_agy_close_session,
                    daemon=True,
                ).start()

            elif msg_type == "file_agent_stop":
                job_id = str(data.get("job_id", "")).strip()
                def _run_file_stop(jid: str):
                    try:
                        try:
                            import file_agent
                        except ImportError:
                            from backend import file_agent  # type: ignore
                        res_msg = file_agent.stop_file_hunt(jid)
                        print(f"🛑 [WS BRIDGE] Direct file_agent_stop for {jid or 'active'}: {res_msg}")
                    except Exception as stop_err:
                        print(f"⚠️ [WS BRIDGE] Direct file_agent_stop error: {stop_err}")
                threading.Thread(
                    target=_run_file_stop,
                    args=(job_id,),
                    daemon=True,
                ).start()

            elif msg_type == "file_open_path":
                target_path = str(data.get("path", "")).strip()
                open_mode = str(data.get("mode", "open")).strip().lower() or "open"
                if target_path:
                    def _run_file_open(p: str, m: str):
                        try:
                            try:
                                import tools_files
                            except ImportError:
                                from backend import tools_files  # type: ignore
                            res_msg = tools_files.file_open(p, mode=m)
                            print(f"📂 [WS BRIDGE] Direct file_open_path ({m}): {res_msg}")
                        except Exception as open_err:
                            print(f"⚠️ [WS BRIDGE] Direct file_open_path error: {open_err}")
                    threading.Thread(
                        target=_run_file_open,
                        args=(target_path, open_mode),
                        daemon=True,
                    ).start()

            elif msg_type == "a2ui_action":
                raw_action = data.get("userAction") if isinstance(data.get("userAction"), dict) else data
                surface_id = str(raw_action.get("surfaceId") or "").strip()[:80]
                action_id = str(raw_action.get("actionId") or "").strip()[:80]
                label = str(raw_action.get("label") or action_id).strip()[:120]
                ctx = raw_action.get("context") if isinstance(raw_action.get("context"), dict) else {}
                ctx_json = json.dumps(ctx, ensure_ascii=False)[:1800]

                if action_id == "agy_approve_plan":
                    jid = str(ctx.get("job_id") or "").strip()
                    instructions = str(ctx.get("instructions") or "").strip()[:600]
                    if instructions:
                        cmd_text = (
                            f"[A2UI USER ACTION: agy_approve_plan] The user clicked 'Approve & Run' on the "
                            f"Antigravity Plan Gate card{f' for job {jid}' if jid else ''} WITH inline adjustments: "
                            f"{json.dumps(instructions)}. "
                            f"Call `agy_execute_task(job_id={json.dumps(jid)}, instructions={json.dumps(instructions)})` right now."
                        )
                    else:
                        cmd_text = (
                            f"[A2UI USER ACTION: agy_approve_plan] The user clicked 'Approve & Run' on the "
                            f"Antigravity Plan Gate card{f' for job {jid}' if jid else ''}. "
                            f"Call `agy_execute_task(job_id={json.dumps(jid)})` right now."
                        )
                elif action_id == "agy_cancel_plan":
                    jid = str(ctx.get("job_id") or "").strip()
                    cmd_text = (
                        f"[A2UI USER ACTION: agy_cancel_plan] The user clicked 'Cancel' on the "
                        f"Antigravity Plan Gate card{f' for job {jid}' if jid else ''}. "
                        f"Call `agy_cancel_task({json.dumps(jid) if jid else ''})` right now."
                    )
                else:
                    cmd_text = (
                        f"[A2UI USER ACTION] surface={surface_id or 'unknown'} | "
                        f"actionId={action_id or 'action'} | label={label} | "
                        f"context={ctx_json}\n"
                        "Process this interactive card action cleanly and respond concisely."
                    )

                print(f"🧩 [WS BRIDGE] A2UI userAction received: {action_id} (surface={surface_id})")
                ui_command_queue.put({"text": cmd_text})
                if not _current_state["isAwake"] and _wake_event is not None:
                    _wake_event.set()

            elif msg_type == "wake":
                if _wake_event is not None:
                    _wake_event.set()

            elif msg_type == "sleep":
                if _sleep_event is not None:
                    _sleep_event.set()

            elif msg_type == "toggle_sleep":
                if _current_state["isAwake"]:
                    if _sleep_event is not None:
                        _sleep_event.set()
                else:
                    if _wake_event is not None:
                        _wake_event.set()

            elif msg_type == "shutdown":
                print("🛑 [WS BRIDGE] Shutdown signal received from Control Panel.")
                if _stop_event is not None:
                    _stop_event.set()
                if _sleep_event is not None:
                    _sleep_event.set()

            elif msg_type == "ping":
                await websocket.send(json.dumps({
                    "type": "pong",
                    "isAwake": _current_state["isAwake"],
                    "backendOnline": True,
                }))

    except websockets.exceptions.ConnectionClosed:
        pass
    except Exception as e:
        print(f"⚠️ [WS BRIDGE] Client handler error: {e}")
    finally:
        _connected_clients.discard(websocket)
        print(f"🔌 [WS BRIDGE] UI client disconnected ({len(_connected_clients)} active).")


async def start_ws_server(host: str = "127.0.0.1", port: int = 8765):
    """Starts the WebSocket server inside main.py's asyncio loop."""
    global _server_loop, _ws_server
    _server_loop = asyncio.get_running_loop()
    _ws_server = await websockets.serve(
        handle_connection,
        host,
        port,
        max_size=16 * 1024 * 1024,
    )
    print(f"🌐 [WS BRIDGE] Listening for UI connections on ws://{host}:{port}")
    return _ws_server


async def stop_ws_server():
    """Gracefully closes the WebSocket server on shutdown."""
    global _ws_server
    if _ws_server is not None:
        try:
            _ws_server.close()
            await _ws_server.wait_closed()
        except Exception:
            pass
        _ws_server = None


if __name__ == "__main__":
    async def _standalone():
        await start_ws_server()
        await asyncio.Future()

    asyncio.run(_standalone())
