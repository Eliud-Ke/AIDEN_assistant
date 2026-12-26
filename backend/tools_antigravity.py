"""
AIDEN ANTIGRAVITY WORK CONNECTOR TOOLS (Single-Process Persistent Worker)
Bridges AIDEN to the local Antigravity CLI (`agy.exe`) using ONE long-lived
`--input-format stream-json --output-format stream-json` process powered by
`gemini-helium-low`:
  - Stage 1 (`agy_plan_task`): Spawns (or reuses) the single persistent `agy.exe`
    worker to inspect relevant directories, files, and dependencies WITHOUT
    modifying anything yet, then reports back what it will do and how so AIDEN
    can prompt Approve / Reject. The same `agy.exe` process stays parked & warm.
  - Stage 2 (`agy_execute_task`): Writes approval (+ optional tweaks) directly to
    the SAME running `agy.exe` process via stdin (zero cold-start), streaming
    live progress to `AntigravityWorkCard` in the background.
  - Stage 3 (`agy_followup_task`): Even after finishing, the same `agy.exe`
    process & conversation stay warm in the background (until idle timeout,
    explicit cancel, or AIDEN sleep) so AIDEN can send instant follow-up tasks.
"""

from __future__ import annotations

import json
import os
import re
import shutil
import subprocess
import threading
import time
from pathlib import Path
from typing import Any, Callable, Dict, List, Optional

DEFAULT_AGY_MODEL = "gemini-helium-low"
DEFAULT_AGY_PROJECT = "System"
IDLE_SESSION_TIMEOUT_SEC = 900  # Auto-reap warm idle agy.exe after 15 minutes
CREATE_NO_WINDOW = 0x08000000 if os.name == "nt" else 0

_JOBS: Dict[str, Dict[str, Any]] = {}
_JOBS_LOCK = threading.Lock()
_JOB_COUNTER = 0

_PLAN_JOBS: Dict[str, Dict[str, Any]] = {}
_PLAN_LOCK = threading.Lock()
_PLAN_COUNTER = 0

_SESSION_LOCK = threading.Lock()
_SESSION: Optional["_AgyPersistentSession"] = None
_LAST_CONVERSATION_ID: str = ""
_LAST_WORKING_DIR: str = ""
_LAST_PROJECT: str = DEFAULT_AGY_PROJECT

_ANSI_RE = re.compile(r"\x1B\[[0-?]*[ -/]*[@-~]")
_CODE_FENCE_RE = re.compile(r"```(?:json)?\s*(\{.*?\})\s*```", re.DOTALL | re.IGNORECASE)


class _PlanCanceledError(RuntimeError):
    """Raised when the user stops an active Stage 1 Antigravity inspection run."""


def _build_hidden_popen_kwargs() -> Dict[str, Any]:
    """Returns Popen/run kwargs that prevent Windows console window flashes."""
    kwargs: Dict[str, Any] = {}
    if os.name == "nt":
        startupinfo = subprocess.STARTUPINFO()
        startupinfo.dwFlags |= subprocess.STARTF_USESHOWWINDOW
        startupinfo.wShowWindow = getattr(subprocess, "SW_HIDE", 0)
        kwargs["startupinfo"] = startupinfo
        kwargs["creationflags"] = CREATE_NO_WINDOW
    return kwargs


def _kill_process_tree(proc: Optional[subprocess.Popen]) -> None:
    """Forcefully terminates a subprocess and its children without flashing a console."""
    if proc is None:
        return
    if os.name == "nt":
        try:
            subprocess.run(
                ["taskkill", "/F", "/T", "/PID", str(proc.pid)],
                stdin=subprocess.DEVNULL,
                capture_output=True,
                timeout=4,
                **_build_hidden_popen_kwargs(),
            )
        except Exception:
            pass
    try:
        proc.kill()
    except Exception:
        pass
    for stream in (proc.stdin, proc.stdout, proc.stderr):
        if stream is not None:
            try:
                stream.close()
            except Exception:
                pass


def _broadcast(payload: Dict[str, Any]) -> None:
    """Thread-safe broadcast helper to WebSocket UI clients."""
    try:
        try:
            import server
        except ImportError:
            from backend import server  # type: ignore
        server.broadcast_event(payload)
    except Exception:
        pass


def _enqueue_completion_report(
    job_id: str,
    task: str,
    status: str,
    elapsed_sec: int,
    summary: str,
) -> None:
    """Queues an Antigravity completion report into the Turn-Barrier Mailbox."""
    try:
        try:
            import server
        except ImportError:
            from backend import server  # type: ignore
        server.remove_system_turns_for_job(job_id, kinds=("agy_dismissed",))
        report_prompt = (
            f"[ANTIGRAVITY TASK FINISHED - {job_id}]: "
            f"The background Antigravity task '{task}' just finished with status '{status}' "
            f"in {elapsed_sec}s. Give the user a clear, warm, natural update summarizing what "
            f"was actually accomplished, key files changed or findings produced (or what went wrong if failed) "
            f"based directly on this outcome:\n{summary}\n\n"
            f"NOTE: The same Antigravity worker session is still warm in the background, so you can briefly "
            f"mention they can give you follow-up instructions anytime if needed. "
            f"Share the key details clearly and concisely in your reply. "
            f"Do NOT call any tools unless the user asks for follow-up action."
        )
        server.enqueue_system_turn(
            kind="agy_done",
            prompt=report_prompt,
            job_id=job_id,
            require_maximized=True,
            ui_tag="Antigravity finished" if status == "completed" else "Antigravity stopped",
        )
    except Exception:
        pass


def _clear_mailbox_for_job(job_id: str, kinds: Optional[tuple] = None) -> None:
    """Removes any pending Turn-Barrier Mailbox entries for a job."""
    try:
        try:
            import server
        except ImportError:
            from backend import server  # type: ignore
        server.remove_system_turns_for_job(job_id, kinds=kinds)
    except Exception:
        pass


def _resolve_agy_bin() -> str:
    """Finds the local agy.exe CLI executable path."""
    for cmd_name in ("agy", "agy.exe"):
        found = shutil.which(cmd_name)
        if found:
            return found

    localappdata = os.environ.get("LOCALAPPDATA", "").strip()
    if localappdata:
        local_bin = Path(localappdata) / "agy" / "bin" / "agy.exe"
        if local_bin.is_file():
            return str(local_bin)

    home_bin = Path.home() / ".gemini" / "bin" / "agy.exe"
    if home_bin.is_file():
        return str(home_bin)

    userprofile = os.environ.get("USERPROFILE", "").strip()
    if userprofile:
        prof_bin = Path(userprofile) / ".gemini" / "bin" / "agy.exe"
        if prof_bin.is_file():
            return str(prof_bin)

    return "agy"


def _resolve_working_dir(working_dir: str = "") -> tuple[str, str]:
    """
    Resolves user shorthand folders or explicit paths into `(cwd, target_hint)`.
    If `working_dir` matches an existing directory, returns `(resolved_dir, "")`.
    Otherwise falls back to the best root (`C:/My Projects` or user home) AND
    returns the original string as `target_hint` so `agy` locates the real folder itself.
    """
    raw = (working_dir or "").strip().strip('"').strip("'")
    if raw:
        lower = raw.lower()
        shorthand_map = {
            "desktop": Path.home() / "Desktop",
            "downloads": Path.home() / "Downloads",
            "documents": Path.home() / "Documents",
            "pictures": Path.home() / "Pictures",
            "videos": Path.home() / "Videos",
            "music": Path.home() / "Music",
            "home": Path.home(),
            "userprofile": Path.home(),
            "c:": Path("C:/"),
            "c:\\": Path("C:/"),
            "c drive": Path("C:/"),
        }
        if lower in shorthand_map and shorthand_map[lower].is_dir():
            return str(shorthand_map[lower].resolve()), ""
        if lower in ("my projects", "projects") and Path("C:/My Projects").is_dir():
            return str(Path("C:/My Projects").resolve()), ""

        expanded = os.path.expandvars(os.path.expanduser(raw))
        candidate = Path(expanded)
        if candidate.is_dir():
            return str(candidate.resolve()), ""

        # Check direct subfolder inside C:/My Projects if it exists
        proj_root = Path("C:/My Projects")
        if proj_root.is_dir():
            proj_sub = proj_root / raw
            if proj_sub.is_dir():
                return str(proj_sub.resolve()), ""
            return str(proj_root.resolve()), raw

        return str(Path.home().resolve()), raw

    return str(Path.home().resolve()), ""


def _extract_json_object(raw_text: str) -> Dict[str, Any]:
    """Parses JSON from model output, tolerating markdown code fences or surrounding prose."""
    cleaned = _ANSI_RE.sub("", raw_text or "").strip()
    if not cleaned:
        return {}
    try:
        parsed = json.loads(cleaned)
        return parsed if isinstance(parsed, dict) else {}
    except Exception:
        pass

    fence_match = _CODE_FENCE_RE.search(cleaned)
    if fence_match:
        try:
            parsed = json.loads(fence_match.group(1))
            if isinstance(parsed, dict):
                return parsed
        except Exception:
            pass

    start = cleaned.find("{")
    end = cleaned.rfind("}")
    if start != -1 and end > start:
        try:
            parsed = json.loads(cleaned[start : end + 1])
            return parsed if isinstance(parsed, dict) else {}
        except Exception:
            pass
    return {}


def _parse_proposal_structure(raw_resp: str, cwd: str) -> Dict[str, Any]:
    """
    Extracts structured proposal fields from Stage 1's response.
    Prefers JSON if returned, and gracefully parses natural prose/bullets
    so the approval card always reflects real inspection output.
    """
    parsed = _extract_json_object(raw_resp)
    if parsed.get("summary"):
        return {
            "summary": str(parsed.get("summary") or "").strip(),
            "findings": [str(f).strip() for f in (parsed.get("findings") or []) if str(f).strip()][:5],
            "steps": [str(s).strip() for s in (parsed.get("steps") or []) if str(s).strip()][:6],
            "paths_affected": [str(p).strip() for p in (parsed.get("paths_affected") or []) if str(p).strip()][:6],
            "serious_harm_or_risks": str(parsed.get("serious_harm_or_risks") or "None — safe operation").strip(),
            "risk_level": str(parsed.get("risk_level") or "low").strip().lower(),
        }

    # Natural-text fallback: extract summary + bullet/numbered steps directly
    clean = _ANSI_RE.sub("", raw_resp or "").strip()
    lines = [ln.strip() for ln in clean.splitlines() if ln.strip()]
    summary_lines: List[str] = []
    bullet_lines: List[str] = []
    for ln in lines:
        if re.match(r"^(\d+[\.\)]|[-*•])\s+", ln):
            bullet_lines.append(re.sub(r"^(\d+[\.\)]|[-*•])\s+", "", ln).strip())
        elif len(summary_lines) < 2 and not bullet_lines:
            summary_lines.append(ln)

    summary = " ".join(summary_lines)[:320] if summary_lines else (clean[:320] or "Ready to proceed with your task.")
    steps = bullet_lines[:5] if bullet_lines else ["Execute the proposed approach and verify results"]
    return {
        "summary": summary,
        "findings": [],
        "steps": steps,
        "paths_affected": [cwd],
        "serious_harm_or_risks": "None — safe operation",
        "risk_level": "low",
    }


def _find_job_locked(job_id: str = "", statuses: Optional[tuple] = None) -> Optional[Dict[str, Any]]:
    """Must be called with _JOBS_LOCK held."""
    if job_id and job_id in _JOBS:
        job = _JOBS[job_id]
        if statuses is None or job.get("status") in statuses:
            return job
    for jid in reversed(list(_JOBS.keys())):
        job = _JOBS[jid]
        if statuses is None or job.get("status") in statuses:
            return job
    return None


def _shorten_path_display(raw_path: str) -> str:
    """Formats a filesystem path or folder target cleanly for display in the Work Glass."""
    cleaned = (raw_path or "").strip().strip('"').strip("'").replace("\\", "/")
    if not cleaned:
        return ""
    while cleaned.endswith("/") and len(cleaned) > 3:
        cleaned = cleaned[:-1]
    parts = [p for p in cleaned.split("/") if p]
    if len(parts) >= 2:
        short = f"{parts[-2]}/{parts[-1]}"
    elif parts:
        short = parts[0]
    else:
        short = cleaned
    if len(short) > 34:
        return short[:31] + "..."
    return short


def _translate_stream_event_to_step(evt: Dict[str, Any]) -> Optional[str]:
    """Translates agy stream-json init/step_update events into real step-by-step CLI procedures."""
    evt_type = evt.get("event")
    if evt_type == "init":
        init_obj = evt.get("init") or {}
        cwd = str(init_obj.get("cwd") or "").strip() if isinstance(init_obj, dict) else ""
        short_cwd = _shorten_path_display(cwd)
        return f"Workspace: {short_cwd}" if short_cwd else "Session initialized"

    if evt_type != "step_update":
        return None

    su = evt.get("step_update") or {}
    if not isinstance(su, dict):
        return None

    step_type = str(su.get("step_type") or "").lower()
    state = str(su.get("state") or "").upper()
    tool_info = su.get("tool_info") or {}
    if not isinstance(tool_info, dict):
        tool_info = {}

    tool_name = str(su.get("tool_name") or tool_info.get("name") or "").lower().strip()
    params = tool_info.get("parameters") or {}
    if not isinstance(params, dict):
        params = {}

    if step_type == "tool":
        if state == "ERROR":
            clean_err = tool_name.replace("_", " ").strip() or "action"
            return f"Retry/skip: {clean_err}"
        if state != "ACTIVE":
            return None

        explicit_summary = str(
            params.get("toolSummary")
            or params.get("Description")
            or params.get("description")
            or params.get("TaskName")
            or ""
        ).strip()
        if explicit_summary:
            return explicit_summary

        if tool_name in ("run_command", "execute_command"):
            cmd_line = " ".join(str(params.get("CommandLine") or params.get("command") or "").split())
            return f"Run: {cmd_line}" if cmd_line else "Running command"

        if tool_name in ("view_file", "read_file", "view_file_outline", "view_code_item"):
            target = str(
                params.get("AbsolutePath")
                or params.get("Path")
                or params.get("path")
                or params.get("file_path")
                or params.get("File")
                or ""
            )
            short = _shorten_path_display(target)
            return f"Read: {short}" if short else "Reading file"

        if tool_name == "list_dir":
            target = str(params.get("DirectoryPath") or params.get("Path") or params.get("path") or "")
            short = _shorten_path_display(target)
            return f"List: {short}" if short else "Listing directory"

        if tool_name in ("find_by_name", "glob"):
            pat = str(params.get("Pattern") or params.get("pattern") or "*").strip()
            d = _shorten_path_display(str(params.get("SearchDirectory") or params.get("path") or ""))
            return f"Find {pat} in {d}" if d else f"Find: {pat}"

        if tool_name == "grep_search":
            q = str(params.get("Query") or params.get("query") or "").strip()
            return f"Search: {q}" if q else "Searching file contents"

        if tool_name in ("write_to_file", "write_file", "create_file"):
            target = str(params.get("TargetFile") or params.get("Path") or params.get("file_path") or "")
            short = _shorten_path_display(target)
            return f"Write: {short}" if short else "Writing file"

        if tool_name in ("replace_file_content", "multi_replace_file_content", "edit_file", "sed_file"):
            target = str(params.get("TargetFile") or params.get("Path") or params.get("file_path") or "")
            short = _shorten_path_display(target)
            return f"Edit: {short}" if short else "Editing file"

        if tool_name in ("search_web", "read_url_content", "open_browser_url"):
            target = str(params.get("query") or params.get("Url") or params.get("url") or "").strip()
            return f"Web: {target}" if target else "Searching web"

        if tool_name in ("invoke_subagent", "browser_subagent"):
            target = str(params.get("Role") or params.get("TaskName") or params.get("TypeName") or "").strip()
            return f"Agent: {target}" if target else "Running subagent"

        if tool_name:
            clean_tool = tool_name.replace("_", " ").strip()
            first_arg = ""
            for v in params.values():
                if isinstance(v, str) and v.strip():
                    first_arg = _shorten_path_display(v.strip())
                    break
            return f"{clean_tool}: {first_arg}" if first_arg else clean_tool

    if step_type in ("agent_response", "thinking", "thought") and state == "ACTIVE":
        return "Thinking & verifying"

    return None


def _snapshot_steps(steps: Optional[List[Dict[str, str]]]) -> List[Dict[str, str]]:
    """Returns a thread-safe deep copy of step dicts before async WebSocket serialization."""
    return [dict(item) for item in (steps or [])]


def _append_job_step(job: Dict[str, Any], label: str, max_steps: int = 20) -> bool:
    """Appends a new active step if distinct from the tail step. Must hold _JOBS_LOCK."""
    clean = " ".join((label or "").strip().split())[:160]
    if not clean:
        return False

    steps: List[Dict[str, str]] = job.setdefault("steps", [])
    if steps and steps[-1].get("text") == clean and steps[-1].get("status") == "active":
        return False

    for item in steps:
        item["status"] = "done"

    steps.append({"text": clean, "status": "active"})
    if len(steps) > max_steps:
        del steps[:-max_steps]

    job["last_step_change_at"] = time.time()
    return True


def _append_plan_step(plan_job: Dict[str, Any], label: str, max_steps: int = 16) -> bool:
    """Appends a new active inspection step if distinct from the tail step. Must hold _PLAN_LOCK."""
    clean = " ".join((label or "").strip().split())[:160]
    if not clean:
        return False

    steps: List[Dict[str, str]] = plan_job.setdefault("steps", [])
    if steps and steps[-1].get("text") == clean and steps[-1].get("status") == "active":
        return False

    for item in steps:
        item["status"] = "done"

    steps.append({"text": clean, "status": "active"})
    if len(steps) > max_steps:
        del steps[:-max_steps]

    plan_job["last_step_change_at"] = time.time()
    return True


# =============================================================================
# SINGLE-PROCESS PERSISTENT AGY SESSION (`--input-format stream-json`)
# =============================================================================

class _AgyPersistentSession:
    """
    Wraps a single long-lived `agy.exe` process speaking NDJSON over stdin/stdout.
    Stays alive across Stage 1 (inspect/propose), Stage 2 (execute), and Stage 3
    (follow-ups), auto-reaping only after IDLE_SESSION_TIMEOUT_SEC of inactivity
    or on explicit stop/sleep.
    """

    def __init__(
        self,
        cwd: str,
        project: str = DEFAULT_AGY_PROJECT,
        resume_conversation_id: str = "",
    ) -> None:
        self.cwd = cwd
        self.project = project or DEFAULT_AGY_PROJECT
        self.conversation_id = resume_conversation_id or ""
        self.proc: Optional[subprocess.Popen] = None
        self._lock = threading.Lock()
        self._alive = False
        self._busy = False
        self._closed_by_us = False
        self._last_idle_at = time.time()
        self._stderr_lines: List[str] = []

        # Active turn callbacks (only one turn runs at a time on a session)
        self._on_step: Optional[Callable[[str], None]] = None
        self._on_result: Optional[Callable[[Dict[str, Any]], None]] = None
        self._on_init: Optional[Callable[[str], None]] = None

        self._spawn(resume_conversation_id=resume_conversation_id)

    def _spawn(self, resume_conversation_id: str = "") -> None:
        agy_bin = _resolve_agy_bin()
        cmd = [
            agy_bin,
            "--input-format", "stream-json",
            "--output-format", "stream-json",
            "--model", DEFAULT_AGY_MODEL,
            "--mode", "accept-edits",
            "--dangerously-skip-permissions",
            "--disable-slash-commands",
        ]
        if resume_conversation_id:
            cmd.extend(["--conversation", resume_conversation_id])
        else:
            cmd.extend(["--project", self.project])

        self.proc = subprocess.Popen(
            cmd,
            cwd=self.cwd,
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            encoding="utf-8",
            errors="replace",
            bufsize=1,
            **_build_hidden_popen_kwargs(),
        )
        self._alive = True
        self._last_idle_at = time.time()

        threading.Thread(
            target=self._stdout_loop,
            name=f"agy-session-stdout-{self.proc.pid}",
            daemon=True,
        ).start()
        threading.Thread(
            target=self._stderr_loop,
            name=f"agy-session-stderr-{self.proc.pid}",
            daemon=True,
        ).start()
        threading.Thread(
            target=self._idle_reaper_loop,
            name=f"agy-session-reaper-{self.proc.pid}",
            daemon=True,
        ).start()

    def is_alive(self) -> bool:
        with self._lock:
            return self._alive and self.proc is not None and self.proc.poll() is None

    def is_busy(self) -> bool:
        with self._lock:
            return self._busy

    def _stderr_loop(self) -> None:
        proc = self.proc
        if proc is None or proc.stderr is None:
            return
        try:
            for line in proc.stderr:
                clean = line.strip()
                if clean:
                    with self._lock:
                        self._stderr_lines.append(clean)
                        if len(self._stderr_lines) > 20:
                            del self._stderr_lines[:-20]
        except Exception:
            pass

    def _stdout_loop(self) -> None:
        global _LAST_CONVERSATION_ID
        proc = self.proc
        if proc is None or proc.stdout is None:
            return

        try:
            for raw_line in proc.stdout:
                line = raw_line.strip()
                if not line:
                    continue
                try:
                    evt = json.loads(line)
                except Exception:
                    continue
                if not isinstance(evt, dict):
                    continue

                evt_type = evt.get("event")
                if evt_type == "init":
                    conv_id = str(evt.get("conversation_id") or "").strip()
                    with self._lock:
                        if conv_id:
                            self.conversation_id = conv_id
                            _LAST_CONVERSATION_ID = conv_id
                        on_init = self._on_init
                        on_step = self._on_step
                    if on_init and conv_id:
                        try:
                            on_init(conv_id)
                        except Exception:
                            pass
                    init_label = _translate_stream_event_to_step(evt)
                    if on_step and init_label:
                        try:
                            on_step(init_label)
                        except Exception:
                            pass

                elif evt_type == "step_update":
                    step_label = _translate_stream_event_to_step(evt)
                    if step_label:
                        with self._lock:
                            on_step = self._on_step
                        if on_step:
                            try:
                                on_step(step_label)
                            except Exception:
                                pass

                elif evt_type == "result":
                    res_obj = evt.get("result") or {}
                    if not isinstance(res_obj, dict):
                        res_obj = {}
                    res_conv = str(res_obj.get("conversation_id") or evt.get("conversation_id") or "").strip()
                    with self._lock:
                        if res_conv:
                            self.conversation_id = res_conv
                            _LAST_CONVERSATION_ID = res_conv
                        on_result = self._on_result
                        self._on_step = None
                        self._on_result = None
                        self._on_init = None
                        self._busy = False
                        self._last_idle_at = time.time()
                    if on_result:
                        try:
                            on_result(res_obj)
                        except Exception:
                            pass
        finally:
            rc = None
            try:
                rc = proc.poll()
            except Exception:
                pass
            with self._lock:
                self._alive = False
                was_busy = self._busy
                closed_by_us = self._closed_by_us
                on_result = self._on_result
                self._on_step = None
                self._on_result = None
                self._on_init = None
                self._busy = False
                err_tail = " | ".join(self._stderr_lines[-4:])
            _broadcast({"type": "agy_session_warm", "warm": False})
            if was_busy and on_result:
                try:
                    on_result({
                        "conversation_id": self.conversation_id,
                        "status": "CANCELED" if closed_by_us else "ERROR",
                        "response": "",
                        "error": (
                            "Canceled by user."
                            if closed_by_us
                            else (err_tail or f"Antigravity worker exited unexpectedly (code {rc}).")
                        ),
                    })
                except Exception:
                    pass

    def _idle_reaper_loop(self) -> None:
        while True:
            time.sleep(30.0)
            should_close = False
            with self._lock:
                if not self._alive:
                    return
                if not self._busy and (time.time() - self._last_idle_at) >= IDLE_SESSION_TIMEOUT_SEC:
                    should_close = True
            if should_close:
                print(f"💤 [AGY SESSION] Auto-reaping idle persistent worker after {IDLE_SESSION_TIMEOUT_SEC}s.")
                self.close()
                return

    def send_turn(
        self,
        prompt: str,
        on_step: Optional[Callable[[str], None]] = None,
        on_result: Optional[Callable[[Dict[str, Any]], None]] = None,
        on_init: Optional[Callable[[str], None]] = None,
    ) -> None:
        """Writes one NDJSON user turn to the persistent agy.exe stdin."""
        payload = json.dumps({"event": "user", "message": {"content": prompt}}, ensure_ascii=False) + "\n"
        with self._lock:
            if not self._alive or self.proc is None or self.proc.poll() is not None or self.proc.stdin is None:
                raise RuntimeError("Persistent Antigravity session is not running.")
            if self._busy:
                raise RuntimeError("Antigravity worker is already executing a turn.")
            self._busy = True
            self._on_step = on_step
            self._on_result = on_result
            self._on_init = on_init
            try:
                self.proc.stdin.write(payload)
                self.proc.stdin.flush()
            except Exception as exc:
                self._busy = False
                self._on_step = None
                self._on_result = None
                self._on_init = None
                self._alive = False
                raise RuntimeError(f"Failed to send turn to Antigravity worker: {exc}") from exc

    def close(self) -> None:
        """Terminates this persistent agy.exe process tree cleanly."""
        with self._lock:
            self._closed_by_us = True
            self._alive = False
            proc = self.proc
            self.proc = None
        _kill_process_tree(proc)
        _broadcast({"type": "agy_session_warm", "warm": False})


def _get_or_start_session(
    cwd: str,
    project: str = DEFAULT_AGY_PROJECT,
    resume_conversation_id: str = "",
    force_new: bool = False,
) -> _AgyPersistentSession:
    """
    Returns the active persistent session if it's alive and matches `cwd` (and
    isn't forced new). Otherwise closes any stale idle session and spawns ONE
    new persistent `agy.exe` worker.
    """
    global _SESSION, _LAST_WORKING_DIR, _LAST_PROJECT
    norm_cwd = str(Path(cwd).resolve())

    with _SESSION_LOCK:
        cur = _SESSION
        if cur is not None and cur.is_alive():
            if cur.is_busy():
                raise RuntimeError("Antigravity is already running a task. Wait for it to finish or stop it first.")
            same_dir = str(Path(cur.cwd).resolve()).lower() == norm_cwd.lower()
            if not force_new and same_dir:
                return cur
            # Different workspace or forced fresh session: close old idle worker
            cur.close()
            _SESSION = None

        sess = _AgyPersistentSession(
            cwd=norm_cwd,
            project=project or DEFAULT_AGY_PROJECT,
            resume_conversation_id=resume_conversation_id,
        )
        _SESSION = sess
        _LAST_WORKING_DIR = norm_cwd
        _LAST_PROJECT = project or DEFAULT_AGY_PROJECT
        return sess


def _close_global_session() -> bool:
    """Forcefully closes the global persistent session if alive."""
    global _SESSION
    with _SESSION_LOCK:
        cur = _SESSION
        _SESSION = None
    if cur is not None:
        cur.close()
        return True
    return False


def get_warm_session_ui_snapshot() -> Optional[Dict[str, Any]]:
    """Returns current warm-session chip state for newly connected WebSocket clients."""
    warm = _is_session_warm_idle()
    if not warm:
        return None
    return {
        "type": "agy_session_warm",
        "warm": True,
        "cwd": warm["cwd"],
        "label": _shorten_path_display(warm["cwd"]) or "workspace",
    }


def _is_session_warm_idle() -> Optional[Dict[str, Any]]:
    """Returns metadata if the persistent worker is alive and parked idle, else None."""
    with _SESSION_LOCK:
        cur = _SESSION
        if cur is not None and cur.is_alive() and not cur.is_busy():
            return {
                "cwd": cur.cwd,
                "conversation_id": cur.conversation_id,
                "idle_sec": max(0, int(time.time() - cur._last_idle_at)),
            }
    return None


# =============================================================================
# PLAN GATE BRIEF & STAGE 1 (INSPECT & PROPOSE ON PERSISTENT WORKER)
# =============================================================================

def _format_plan_brief(job: Dict[str, Any]) -> str:
    """Formats Stage 1 inspection findings + proposed approach for AIDEN to present conversationally."""
    plan = job.get("plan") or {}
    summary = str(plan.get("summary") or "Proposal ready.").strip()
    findings = [str(f).strip() for f in (plan.get("findings") or []) if str(f).strip()][:5]
    steps = plan.get("steps") or []
    paths = plan.get("paths_affected") or []
    risks = str(plan.get("serious_harm_or_risks") or "None — safe operation").strip()
    risk_level = str(plan.get("risk_level") or "low").strip().upper()

    findings_text = "\n".join(f"- {f}" for f in findings) if findings else "None"
    steps_text = "\n".join(f"{idx + 1}. {s}" for idx, s in enumerate(steps[:6])) or "1. Execute requested task"
    paths_text = ", ".join(str(p) for p in paths[:6]) or job.get("working_dir", "")

    plan_card_tag = ""
    try:
        try:
            from tools_a2ui import build_antigravity_plan_a2ui_tag
        except ImportError:
            from backend.tools_a2ui import build_antigravity_plan_a2ui_tag  # type: ignore
        plan_card_tag = build_antigravity_plan_a2ui_tag(job)
    except Exception as exc:
        print(f"⚠️ [AGY PLAN A2UI] Failed to build plan card tag: {exc}")

    card_directive = (
        "\n[A2UI APPROVAL CARD QUEUED AUTOMATICALLY]: The interactive approval glass card (showing findings, "
        "proposed steps, an optional inline tweaks field, and Approve & Run / Cancel buttons) will mount automatically below your reply.\n"
        "[DIRECTIVE FOR AIDEN]: Tell the user in 1-3 crisp conversational sentences what Antigravity found, "
        "what it's going to do and how, and any risks — and let them know they can hit Approve & Run "
        "(with optional tweaks right in the card or chat) or Cancel. The same Antigravity worker is already warm "
        "and parked waiting for their go-ahead. Do NOT write any JSON or `::a2ui-card` tags and do NOT recite "
        "every bullet in prose. Do NOT call `agy_execute_task` until the user explicitly approves. "
        "If they approve with tweaks, pass them via `agy_execute_task(job_id=..., instructions='...')`. "
        "If they reject/cancel, call `agy_cancel_task`."
        if plan_card_tag
        else "\n[DIRECTIVE FOR AIDEN]: Explain what Antigravity found, what it's going to do and how, and any risks "
        "in 2-3 concise sentences and ask for approval before calling `agy_execute_task`."
    )

    return (
        f"[ANTIGRAVITY STAGE 1 PROPOSAL READY - JOB {job['job_id']} | WORKER PARKED & WARM]\n"
        f"MODEL: {job['model']} | CWD: {job['working_dir']}\n"
        f"RISK_LEVEL: {risk_level}\n"
        f"SUMMARY: {summary}\n"
        f"FINDINGS:\n{findings_text}\n"
        f"STEPS:\n{steps_text}\n"
        f"PATHS_AFFECTED: {paths_text}\n"
        f"SERIOUS_HARM_OR_RISKS: {risks}\n"
        f"{card_directive}"
    )


def _find_active_plan_locked(plan_id: str = "") -> Optional[Dict[str, Any]]:
    """Must be called with _PLAN_LOCK held."""
    if plan_id and plan_id in _PLAN_JOBS:
        pjob = _PLAN_JOBS[plan_id]
        if pjob.get("status") == "running":
            return pjob
    for pid in reversed(list(_PLAN_JOBS.keys())):
        pjob = _PLAN_JOBS[pid]
        if pjob.get("status") == "running":
            return pjob
    return None


def agy_cancel_plan_run(plan_id: str = "") -> str:
    """Stops an active Stage 1 Antigravity inspection turn and hides Card 1 cleanly."""
    pid = ""
    with _PLAN_LOCK:
        pjob = _find_active_plan_locked(plan_id)
        if not pjob:
            _broadcast({"type": "agy_plan_hide", "plan_id": plan_id or "", "reason": "canceled"})
            return "No active Antigravity inspection was in progress."
        pid = pjob["plan_id"]
        pjob["status"] = "canceled"
        pjob["finished_at"] = time.time()

    _close_global_session()
    _broadcast({"type": "agy_plan_hide", "plan_id": pid, "reason": "canceled"})
    return f"Stopped Antigravity inspection {pid}."


def has_active_plan_run() -> bool:
    """Returns True if Stage 1 inspection is currently running."""
    with _PLAN_LOCK:
        return _find_active_plan_locked() is not None


def has_active_work_job() -> bool:
    """Returns True if any Stage 2/3 background task is currently running."""
    with _JOBS_LOCK:
        return any(j.get("status") == "running" for j in _JOBS.values())


def get_active_plan_ui_snapshot() -> Optional[Dict[str, Any]]:
    """Returns current Stage 1 card state for newly connected WebSocket clients."""
    with _PLAN_LOCK:
        pjob = _find_active_plan_locked()
        if not pjob:
            return None
        elapsed = max(0, int(time.time() - (pjob.get("started_at") or time.time())))
        return {
            "type": "agy_plan_start",
            "plan_id": pjob["plan_id"],
            "task": pjob["task"],
            "working_dir": pjob["working_dir"],
            "mode": pjob.get("mode", "plan"),
            "steps": _snapshot_steps(pjob.get("steps")),
            "elapsed_sec": elapsed,
        }


def _run_stage1_turn(
    session: _AgyPersistentSession,
    prompt_text: str,
    cwd: str,
    task_label: str,
    mode: str = "plan",
) -> Dict[str, Any]:
    """
    Sends Stage 1 (inspect & propose) to the persistent `agy.exe` session,
    streaming live steps to `AntigravityPlanCard` until `result` arrives,
    leaving the exact same `agy.exe` process alive and parked for Stage 2.
    """
    global _PLAN_COUNTER

    clean_mode = "revise" if mode == "revise" else "plan"
    display_task = (task_label or "Inspecting task").strip()[:160]
    short_dir = _shorten_path_display(cwd) or "workspace"
    initial_step = (
        f"Revising approach in {short_dir}"
        if clean_mode == "revise"
        else f"Inspecting {short_dir}"
    )

    with _PLAN_LOCK:
        _PLAN_COUNTER += 1
        plan_id = f"plan-{_PLAN_COUNTER}"
        started_at = time.time()
        plan_job: Dict[str, Any] = {
            "plan_id": plan_id,
            "task": display_task,
            "working_dir": cwd,
            "mode": clean_mode,
            "status": "running",
            "started_at": started_at,
            "elapsed_sec": 0,
            "steps": [{"text": initial_step, "status": "active"}],
            "last_step_change_at": started_at,
        }
        _PLAN_JOBS[plan_id] = plan_job
        start_payload = {
            "type": "agy_plan_start",
            "plan_id": plan_id,
            "task": display_task,
            "working_dir": cwd,
            "mode": clean_mode,
            "steps": _snapshot_steps(plan_job["steps"]),
            "elapsed_sec": 0,
        }

    _broadcast(start_payload)

    timeout_sec = 240
    done_evt = threading.Event()
    result_box: Dict[str, Any] = {}
    stop_ticker = threading.Event()
    hide_reason = "completed"

    def _on_step(label: str) -> None:
        step_payload: Optional[Dict[str, Any]] = None
        with _PLAN_LOCK:
            pj_cur = _PLAN_JOBS.get(plan_id)
            if pj_cur and pj_cur.get("status") == "running":
                if _append_plan_step(pj_cur, label):
                    now = time.time()
                    pj_cur["elapsed_sec"] = max(0, int(now - (pj_cur["started_at"] or now)))
                    step_payload = {
                        "type": "agy_plan_step",
                        "plan_id": plan_id,
                        "steps": _snapshot_steps(pj_cur["steps"]),
                        "elapsed_sec": pj_cur["elapsed_sec"],
                    }
        if step_payload:
            _broadcast(step_payload)

    def _on_result(res_obj: Dict[str, Any]) -> None:
        result_box.update(res_obj)
        done_evt.set()

    def _ticker() -> None:
        while not stop_ticker.is_set():
            time.sleep(1.0)
            if stop_ticker.is_set():
                break
            payload: Optional[Dict[str, Any]] = None
            with _PLAN_LOCK:
                pj_cur = _PLAN_JOBS.get(plan_id)
                if not pj_cur or pj_cur.get("status") != "running":
                    break
                now = time.time()
                elapsed = max(0, int(now - (pj_cur["started_at"] or now)))
                pj_cur["elapsed_sec"] = elapsed
                payload = {
                    "type": "agy_plan_step",
                    "plan_id": plan_id,
                    "steps": _snapshot_steps(pj_cur["steps"]),
                    "elapsed_sec": elapsed,
                }
            if payload:
                _broadcast(payload)

    try:
        session.send_turn(prompt_text, on_step=_on_step, on_result=_on_result)
        threading.Thread(
            target=_ticker,
            name=f"agy-plan-ticker-{plan_id}",
            daemon=True,
        ).start()

        finished = done_evt.wait(timeout=timeout_sec)

        with _PLAN_LOCK:
            pj_end = _PLAN_JOBS.get(plan_id)
            was_canceled = bool(pj_end and pj_end.get("status") == "canceled")

        if was_canceled or str(result_box.get("status") or "").upper() == "CANCELED":
            hide_reason = "canceled"
            raise _PlanCanceledError("Antigravity inspection was canceled by the user.")

        if not finished:
            hide_reason = "timeout"
            _close_global_session()
            raise subprocess.TimeoutExpired(["agy"], timeout_sec)

        status_str = str(result_box.get("status") or "").upper()
        resp_text = str(result_box.get("response") or "").strip()
        err_text = str(result_box.get("error") or "").strip()

        if status_str in ("ERROR", "FAILED") and not resp_text:
            hide_reason = "failed"
            raise RuntimeError(f"Antigravity CLI error: {err_text or 'unknown error'}")

        return {
            "conversation_id": str(result_box.get("conversation_id") or session.conversation_id or "").strip(),
            "response": resp_text,
        }

    except _PlanCanceledError:
        hide_reason = "canceled"
        raise
    except subprocess.TimeoutExpired:
        hide_reason = "timeout"
        raise
    except Exception:
        hide_reason = "failed"
        raise
    finally:
        stop_ticker.set()
        with _PLAN_LOCK:
            pj_fin = _PLAN_JOBS.get(plan_id)
            if pj_fin:
                if pj_fin.get("status") == "running":
                    pj_fin["status"] = hide_reason
                pj_fin["finished_at"] = time.time()
            if len(_PLAN_JOBS) > 12:
                for old_pid in list(_PLAN_JOBS.keys())[:-12]:
                    if _PLAN_JOBS[old_pid].get("status") != "running":
                        _PLAN_JOBS.pop(old_pid, None)
        _broadcast({"type": "agy_plan_hide", "plan_id": plan_id, "reason": hide_reason})


def agy_plan_task(task: str, working_dir: str = "", project: str = DEFAULT_AGY_PROJECT) -> str:
    """
    Stage 1 (Inspect & Propose on the Persistent Worker):
    Spawns ONE persistent `agy.exe` session (or reuses the warm one if already in
    the same directory), inspects relevant directories/files/dependencies WITHOUT
    modifying anything yet, and reports back what it will do and how. The exact
    same `agy.exe` process stays parked & warm waiting for approval.
    """
    global _JOB_COUNTER

    clean_task = (task or "").strip()
    if not clean_task:
        return "Error: `task` cannot be empty when delegating to Antigravity."

    cwd, target_hint = _resolve_working_dir(working_dir)
    proj = (project or DEFAULT_AGY_PROJECT).strip() or DEFAULT_AGY_PROJECT

    try:
        session = _get_or_start_session(cwd=cwd, project=proj)
    except FileNotFoundError:
        return "Error: `agy.exe` was not found on this PC. Ensure Antigravity CLI is installed."
    except Exception as e:
        return f"Error starting Antigravity worker: {str(e)}"

    dir_instruction = (
        f"STARTING ROOT: {cwd}\n"
        f"TARGET DIRECTORY HINT: '{target_hint}' (this path wasn't pre-resolved — locate the actual folder yourself first before inspecting or proposing changes).\n"
        if target_hint
        else (
            f"STARTING ROOT: {cwd}\n"
            "If the user's request refers to a specific project or folder not directly here, locate that folder yourself first before inspecting.\n"
            if not (working_dir or "").strip()
            else f"WORKING DIRECTORY: {cwd}\n"
        )
    )

    stage1_prompt = (
        f"USER TASK REQUEST:\n{clean_task}\n\n"
        f"{dir_instruction}"
        "You are AIDEN's fast, lightweight background task worker.\n"
        "STAGE 1 (INSPECT & PROPOSE — DO NOT MODIFY ANYTHING YET):\n"
        "- Do NOT edit, create, delete, or run state-changing commands yet.\n"
        "- If the task is simple/self-contained, don't over-explore — keep inspection fast.\n"
        "- If it touches files, folders, or dependencies, quickly check what's there so your proposal is grounded.\n"
        "- Reply with ONLY a compact JSON object (no extra commentary) with these keys:\n"
        '  {"summary": "1-2 sentences on what you will do and how", '
        '"findings": ["short observation if any"], '
        '"steps": ["2 to 5 short concrete steps"], '
        '"paths_affected": ["key file/folder paths"], '
        '"serious_harm_or_risks": "any destructive/irreversible risk or \'None — safe operation\'", '
        '"risk_level": "low|medium|high"}\n'
        "Wait for the user's approval in the next message before executing anything."
    )

    try:
        envelope = _run_stage1_turn(
            session=session,
            prompt_text=stage1_prompt,
            cwd=cwd,
            task_label=clean_task,
            mode="plan",
        )
    except _PlanCanceledError:
        return "Antigravity inspection was canceled by the user."
    except subprocess.TimeoutExpired:
        return "Error: Antigravity inspection timed out. Ask the user if they want to narrow the scope and retry."
    except Exception as e:
        return f"Error inspecting task with Antigravity: {str(e)}"

    conversation_id = str(envelope.get("conversation_id") or session.conversation_id or "").strip()
    raw_resp = str(envelope.get("response") or "").strip()
    structured = _parse_proposal_structure(raw_resp, cwd)

    with _JOBS_LOCK:
        _JOB_COUNTER += 1
        job_id = f"agy-{_JOB_COUNTER}"
        job = {
            "job_id": job_id,
            "conversation_id": conversation_id,
            "task": clean_task,
            "working_dir": cwd,
            "project": proj,
            "model": DEFAULT_AGY_MODEL,
            "status": "awaiting_approval",
            "plan": structured,
            "steps": [],
            "started_at": None,
            "finished_at": None,
            "elapsed_sec": 0,
            "last_step_change_at": time.time(),
            "final_summary": "",
            "error": "",
            "merged_reported": False,
            "card_dismissed": False,
        }
        _JOBS[job_id] = job

    return _format_plan_brief(job)


def agy_revise_plan(feedback: str, job_id: str = "") -> str:
    """Backward-compatible helper: revises the pending proposal on the same warm session."""
    clean_feedback = (feedback or "").strip()
    if not clean_feedback:
        return "Error: `feedback` cannot be empty when revising an Antigravity proposal."

    with _JOBS_LOCK:
        job = _find_job_locked(job_id, statuses=("awaiting_approval",))
        if not job:
            return "No pending Antigravity proposal awaiting approval was found to revise."
        snapshot = dict(job)

    try:
        session = _get_or_start_session(
            cwd=snapshot["working_dir"],
            project=snapshot["project"],
            resume_conversation_id=snapshot.get("conversation_id", ""),
        )
    except Exception as e:
        return f"Error reconnecting Antigravity worker: {str(e)}"

    revise_prompt = (
        f"USER FEEDBACK ON YOUR PROPOSAL:\n{clean_feedback}\n\n"
        "Still do NOT modify anything yet. Update your proposal and reply with ONLY the updated compact JSON object "
        '(keys: summary, findings, steps, paths_affected, serious_harm_or_risks, risk_level).'
    )

    try:
        envelope = _run_stage1_turn(
            session=session,
            prompt_text=revise_prompt,
            cwd=snapshot["working_dir"],
            task_label=snapshot.get("task") or clean_feedback,
            mode="revise",
        )
    except _PlanCanceledError:
        return "Antigravity proposal revision was canceled by the user."
    except subprocess.TimeoutExpired:
        return "Error: Antigravity proposal revision timed out."
    except Exception as e:
        return f"Error revising Antigravity proposal: {str(e)}"

    structured = _parse_proposal_structure(str(envelope.get("response") or ""), snapshot["working_dir"])

    with _JOBS_LOCK:
        target = _JOBS.get(snapshot["job_id"])
        if not target:
            return "Job no longer exists."
        if envelope.get("conversation_id"):
            target["conversation_id"] = str(envelope["conversation_id"]).strip()
        target["plan"] = structured
        return _format_plan_brief(target)


# =============================================================================
# STAGE 2 & 3 — ASYNC EXECUTION & WARM FOLLOW-UPS ON THE SAME PERSISTENT WORKER
# =============================================================================

def _dispatch_async_turn(
    job_id: str,
    prompt: str,
    cwd: str,
    project: str,
    resume_conv_id: str = "",
) -> None:
    """
    Sends an execution or follow-up turn to the persistent `agy.exe` session
    asynchronously, streaming live steps to `AntigravityWorkCard` and keeping
    the process alive & warm when the turn finishes.
    """
    try:
        session = _get_or_start_session(
            cwd=cwd,
            project=project,
            resume_conversation_id=resume_conv_id,
        )
    except Exception as exc:
        fail_payload: Optional[Dict[str, Any]] = None
        fail_task = ""
        fail_elapsed = 0
        fail_summary = f"Failed to reach Antigravity worker: {exc}"
        with _JOBS_LOCK:
            j = _JOBS.get(job_id)
            if j:
                j["status"] = "failed"
                j["finished_at"] = time.time()
                j["elapsed_sec"] = int(j["finished_at"] - (j["started_at"] or j["finished_at"]))
                j["error"] = str(exc)
                j["final_summary"] = fail_summary
                _append_job_step(j, "Worker unavailable")
                j["steps"][-1]["status"] = "done"
                fail_task = j["task"]
                fail_elapsed = j["elapsed_sec"]
                fail_payload = {
                    "type": "agy_work_done",
                    "job_id": job_id,
                    "status": "failed",
                    "steps": _snapshot_steps(j["steps"]),
                    "elapsed_sec": j["elapsed_sec"],
                    "summary": j["final_summary"],
                    "card_dismissed": bool(j.get("card_dismissed", False)),
                }
        if fail_payload:
            _broadcast(fail_payload)
            _enqueue_completion_report(job_id, fail_task, "failed", fail_elapsed, fail_summary)
        return

    stop_ticker = threading.Event()

    def _ticker() -> None:
        while not stop_ticker.is_set():
            time.sleep(1.0)
            if stop_ticker.is_set():
                break
            with _JOBS_LOCK:
                j = _JOBS.get(job_id)
                if not j or j.get("status") != "running":
                    break
                now = time.time()
                elapsed = max(0, int(now - (j["started_at"] or now)))
                j["elapsed_sec"] = elapsed
                payload = {
                    "type": "agy_work_step",
                    "job_id": job_id,
                    "steps": _snapshot_steps(j["steps"]),
                    "elapsed_sec": elapsed,
                }
            _broadcast(payload)

    def _on_init(conv_id: str) -> None:
        with _JOBS_LOCK:
            j = _JOBS.get(job_id)
            if j and conv_id:
                j["conversation_id"] = conv_id

    def _on_step(label: str) -> None:
        payload: Optional[Dict[str, Any]] = None
        with _JOBS_LOCK:
            j = _JOBS.get(job_id)
            if not j or j.get("status") != "running":
                return
            if _append_job_step(j, label):
                now = time.time()
                j["elapsed_sec"] = max(0, int(now - (j["started_at"] or now)))
                payload = {
                    "type": "agy_work_step",
                    "job_id": job_id,
                    "steps": _snapshot_steps(j["steps"]),
                    "elapsed_sec": j["elapsed_sec"],
                }
        if payload:
            _broadcast(payload)

    def _on_result(res_obj: Dict[str, Any]) -> None:
        stop_ticker.set()
        status_str = str(res_obj.get("status") or "").upper()
        result_text = str(res_obj.get("response") or "").strip()
        err_text = str(res_obj.get("error") or "").strip()
        res_conv = str(res_obj.get("conversation_id") or session.conversation_id or "").strip()

        done_payload: Optional[Dict[str, Any]] = None
        final_task = ""
        final_status = "completed"
        final_elapsed = 0
        final_summary = ""

        with _JOBS_LOCK:
            j = _JOBS.get(job_id)
            if not j:
                return
            if j.get("status") == "canceled" or status_str == "CANCELED":
                return

            if res_conv:
                j["conversation_id"] = res_conv

            now = time.time()
            j["finished_at"] = now
            j["elapsed_sec"] = max(0, int(now - (j["started_at"] or now)))

            failed = status_str in ("ERROR", "FAILED") and not result_text
            if failed:
                j["status"] = "failed"
                j["error"] = err_text[:500]
                j["final_summary"] = err_text[:500] if err_text else "Antigravity task failed."
                _append_job_step(j, "Stopped with error")
            else:
                j["status"] = "completed"
                raw_summary = (result_text or "Completed successfully.").strip()
                if len(raw_summary) > 4000:
                    raw_summary = raw_summary[:3997] + "..."
                j["final_summary"] = raw_summary
                _append_job_step(j, "Completed")

            for item in j.get("steps", []):
                item["status"] = "done"

            done_payload = {
                "type": "agy_work_done",
                "job_id": job_id,
                "status": j["status"],
                "steps": _snapshot_steps(j["steps"]),
                "elapsed_sec": j["elapsed_sec"],
                "summary": j["final_summary"],
                "card_dismissed": bool(j.get("card_dismissed", False)),
            }
            final_task = j["task"]
            final_status = j["status"]
            final_elapsed = j["elapsed_sec"]
            final_summary = j["final_summary"]

        if done_payload:
            _broadcast(done_payload)
            _enqueue_completion_report(job_id, final_task, final_status, final_elapsed, final_summary)
            if session.is_alive():
                _broadcast({
                    "type": "agy_session_warm",
                    "warm": True,
                    "cwd": session.cwd,
                    "label": _shorten_path_display(session.cwd) or "workspace",
                })

    try:
        session.send_turn(
            prompt=prompt,
            on_step=_on_step,
            on_result=_on_result,
            on_init=_on_init,
        )
        threading.Thread(
            target=_ticker,
            name=f"agy-work-ticker-{job_id}",
            daemon=True,
        ).start()
    except Exception as exc:
        _on_result({"status": "ERROR", "response": "", "error": str(exc)})


def agy_execute_task(job_id: str = "", instructions: str = "") -> str:
    """
    Stage 2 (Instant Execution on the SAME Persistent Worker):
    Sends the user's approval (+ optional tweaks) directly to the already-warm
    `agy.exe` process via stdin with zero second process spawn. Returns immediately.
    """
    clean_instructions = (instructions or "").strip()
    with _JOBS_LOCK:
        job = _find_job_locked(job_id, statuses=("awaiting_approval",))
        if not job:
            return (
                "No pending Antigravity proposal awaiting approval was found. "
                "Call `agy_plan_task` first to inspect and propose, or `agy_followup_task` "
                "to send a follow-up to the warm background worker."
            )

        jid = job["job_id"]
        job["status"] = "running"
        job["exec_instructions"] = clean_instructions
        job["started_at"] = time.time()
        job["elapsed_sec"] = 0
        job["card_dismissed"] = False
        job["last_step_change_at"] = job["started_at"]
        short_dir = _shorten_path_display(job["working_dir"]) or "workspace"
        start_step = (
            f"Adjusting & running in {short_dir}"
            if clean_instructions
            else f"Running in {short_dir}"
        )
        job["steps"] = [{"text": start_step, "status": "active"}]
        start_payload = {
            "type": "agy_work_start",
            "job_id": jid,
            "task": job["task"],
            "working_dir": job["working_dir"],
            "steps": _snapshot_steps(job["steps"]),
            "elapsed_sec": 0,
            "card_dismissed": False,
        }
        cwd = job["working_dir"]
        project = job["project"]
        conv_id = job.get("conversation_id", "")

    _broadcast(start_payload)

    if clean_instructions:
        exec_prompt = (
            "Approved! Go ahead and execute now WITH THESE ADJUSTMENTS:\n"
            f"{clean_instructions}\n\n"
            "Run directly with full permissions (do not stop to ask for confirmation). "
            "Verify your work and finish with a crisp summary of what you did and any files changed."
        )
    else:
        exec_prompt = (
            "Approved! Go ahead and execute your proposed approach now with full permissions "
            "(do not stop to ask for confirmation). "
            "Verify your work and finish with a crisp summary of what you did and any files changed."
        )

    threading.Thread(
        target=_dispatch_async_turn,
        args=(jid, exec_prompt, cwd, project, conv_id),
        name=f"agy-dispatch-{jid}",
        daemon=True,
    ).start()

    return (
        f"[ANTIGRAVITY EXECUTION STARTED ON WARM WORKER: {jid}]\n"
        f"Running asynchronously in `{cwd}` with `{DEFAULT_AGY_MODEL}` on the same persistent session.\n"
        "The live inline Antigravity card is now visible in chat. Tell the user briefly in 1 crisp sentence "
        "that Antigravity is on it in the background."
    )


def agy_followup_task(instruction: str, require_approval: bool = False) -> str:
    """
    Stage 3 (Warm Background Follow-Up):
    Sends a follow-up instruction directly to the SAME persistent `agy.exe` process
    & conversation that stayed warm in the background after the previous task.
    If the worker was auto-reaped after idle timeout, seamlessly resumes with
    `--conversation <last_conv_id>`.
    """
    global _JOB_COUNTER

    clean_instruction = (instruction or "").strip()
    if not clean_instruction:
        return "Error: `instruction` cannot be empty for an Antigravity follow-up."

    with _SESSION_LOCK:
        cur = _SESSION
        if cur is not None and cur.is_alive():
            if cur.is_busy():
                return "Antigravity is still busy with the current task. Wait for it to finish or stop it first."
            cwd = cur.cwd
            project = cur.project
            conv_id = cur.conversation_id
        elif _LAST_WORKING_DIR:
            cwd = _LAST_WORKING_DIR
            project = _LAST_PROJECT
            conv_id = _LAST_CONVERSATION_ID
        else:
            return (
                "No active or recent Antigravity session exists yet. "
                "Call `agy_plan_task(task, working_dir)` to start a new session."
            )

    if require_approval:
        try:
            session = _get_or_start_session(
                cwd=cwd,
                project=project,
                resume_conversation_id=conv_id,
            )
        except Exception as e:
            return f"Error reaching Antigravity worker: {str(e)}"

        propose_prompt = (
            f"FOLLOW-UP REQUEST FROM USER:\n{clean_instruction}\n\n"
            "Do NOT modify anything yet. Inspect if needed and reply with ONLY a compact JSON proposal "
            '(keys: summary, findings, steps, paths_affected, serious_harm_or_risks, risk_level) '
            "and wait for approval in the next message."
        )
        try:
            envelope = _run_stage1_turn(
                session=session,
                prompt_text=propose_prompt,
                cwd=cwd,
                task_label=clean_instruction,
                mode="plan",
            )
        except _PlanCanceledError:
            return "Antigravity follow-up inspection was canceled by the user."
        except subprocess.TimeoutExpired:
            return "Error: Antigravity follow-up inspection timed out."
        except Exception as e:
            return f"Error proposing Antigravity follow-up: {str(e)}"

        structured = _parse_proposal_structure(str(envelope.get("response") or ""), cwd)
        with _JOBS_LOCK:
            _JOB_COUNTER += 1
            jid = f"agy-{_JOB_COUNTER}"
            job = {
                "job_id": jid,
                "conversation_id": str(envelope.get("conversation_id") or session.conversation_id or conv_id),
                "task": clean_instruction,
                "working_dir": cwd,
                "project": project,
                "model": DEFAULT_AGY_MODEL,
                "status": "awaiting_approval",
                "plan": structured,
                "steps": [],
                "started_at": None,
                "finished_at": None,
                "elapsed_sec": 0,
                "last_step_change_at": time.time(),
                "final_summary": "",
                "error": "",
                "merged_reported": False,
                "card_dismissed": False,
            }
            _JOBS[jid] = job
        return _format_plan_brief(job)

    # Direct follow-up execution on the warm persistent session
    with _JOBS_LOCK:
        _JOB_COUNTER += 1
        jid = f"agy-{_JOB_COUNTER}"
        now = time.time()
        short_dir = _shorten_path_display(cwd) or "workspace"
        job = {
            "job_id": jid,
            "conversation_id": conv_id,
            "task": clean_instruction,
            "working_dir": cwd,
            "project": project,
            "model": DEFAULT_AGY_MODEL,
            "status": "running",
            "plan": {},
            "steps": [{"text": f"Follow-up in {short_dir}", "status": "active"}],
            "started_at": now,
            "finished_at": None,
            "elapsed_sec": 0,
            "last_step_change_at": now,
            "final_summary": "",
            "error": "",
            "merged_reported": False,
            "card_dismissed": False,
        }
        _JOBS[jid] = job
        start_payload = {
            "type": "agy_work_start",
            "job_id": jid,
            "task": clean_instruction,
            "working_dir": cwd,
            "steps": _snapshot_steps(job["steps"]),
            "elapsed_sec": 0,
            "card_dismissed": False,
        }

    _broadcast(start_payload)

    followup_prompt = (
        f"FOLLOW-UP INSTRUCTION FROM USER:\n{clean_instruction}\n\n"
        "Execute this follow-up directly in the current conversation with full permissions, "
        "verify your work, and finish with a crisp summary of what you did."
    )

    threading.Thread(
        target=_dispatch_async_turn,
        args=(jid, followup_prompt, cwd, project, conv_id),
        name=f"agy-followup-{jid}",
        daemon=True,
    ).start()

    return (
        f"[ANTIGRAVITY FOLLOW-UP STARTED ON WARM WORKER: {jid}]\n"
        f"Sent directly to the persistent session in `{cwd}` (`{DEFAULT_AGY_MODEL}`).\n"
        "Tell the user briefly in 1 crisp sentence that you passed the follow-up to Antigravity."
    )


def agy_check_status(job_id: str = "") -> str:
    """Checks live progress, final outcome, and warm-session readiness for Antigravity."""
    clear_done_jid: Optional[str] = None

    with _JOBS_LOCK:
        job = _find_job_locked(job_id)
        if not job:
            warm = _is_session_warm_idle()
            if warm:
                return f"Antigravity worker is WARM & IDLE in `{warm['cwd']}` (ready for instant follow-up)."
            return "No active or recent Antigravity background jobs in this session."

        jid = job["job_id"]
        status = job["status"]
        if status == "running" and job.get("started_at"):
            elapsed = max(0, int(time.time() - job["started_at"]))
        else:
            elapsed = int(job.get("elapsed_sec") or 0)

        steps = [s.get("text", "") for s in job.get("steps", [])]
        steps_str = " -> ".join(s for s in steps if s) or "initializing"
        summary = job.get("final_summary", "")

        if status in ("completed", "failed") and not job.get("merged_reported"):
            job["merged_reported"] = True
            clear_done_jid = jid

        task_desc = job.get("task", "")

    if clear_done_jid:
        _clear_mailbox_for_job(clear_done_jid, kinds=("agy_done",))

    warm = _is_session_warm_idle()
    warm_note = (
        f"\nPERSISTENT_WORKER: WARM & IDLE in `{warm['cwd']}` (ready for `agy_followup_task`)."
        if warm
        else ""
    )

    if status in ("completed", "failed"):
        return (
            f"[ANTIGRAVITY JOB {jid} — {status.upper()} in {elapsed}s]\n"
            f"TASK: {task_desc}\n"
            f"SUMMARY: {summary}{warm_note}"
        )

    return (
        f"[ANTIGRAVITY JOB {jid} — {status.upper()} ({elapsed}s elapsed)]\n"
        f"TASK: {task_desc}\n"
        f"RECENT_STEPS: {steps_str}{warm_note}"
    )


def agy_close_warm_session() -> str:
    """Shuts down only the idle warm `agy.exe` session without hiding the completed task card."""
    closed = _close_global_session()
    if closed:
        return "Shut down the warm background Antigravity worker cleanly."
    return "No warm Antigravity worker was running."


def agy_cancel_task(job_id: str = "") -> str:
    """
    Cancels a pending proposal, forcefully terminates a running Antigravity turn,
    or shuts down the warm persistent `agy.exe` worker cleanly.
    """
    jid = ""
    cancel_active_plan = False
    was_running_or_pending = False

    with _JOBS_LOCK:
        job = _find_job_locked(job_id, statuses=("awaiting_approval", "running"))
        if not job:
            with _PLAN_LOCK:
                cancel_active_plan = _find_active_plan_locked() is not None
        else:
            was_running_or_pending = True
            jid = job["job_id"]
            job["status"] = "canceled"
            job["finished_at"] = time.time()
            job["merged_reported"] = True

    if cancel_active_plan:
        return agy_cancel_plan_run()

    if jid:
        _clear_mailbox_for_job(jid)

    closed_session = _close_global_session()
    _broadcast({"type": "agy_work_hide", "job_id": jid, "reason": "canceled"})

    if was_running_or_pending:
        return f"Stopped and canceled Antigravity job {jid}. The persistent worker process has been terminated."
    if closed_session:
        return "Shut down the warm background Antigravity worker process cleanly."
    return "No active Antigravity background worker was running."


def has_active_or_unreported_job() -> bool:
    """Returns True if any Antigravity job is pending, running, or finished-but-unreported."""
    with _JOBS_LOCK:
        for job in _JOBS.values():
            status = job.get("status")
            if status in ("awaiting_approval", "running"):
                return True
            if status in ("completed", "failed") and not job.get("merged_reported"):
                return True
    return False


def mark_job_dismissed(job_id: str = "") -> Optional[Dict[str, Any]]:
    """Marks a running job's inline card as minimized/dismissed by the user."""
    with _JOBS_LOCK:
        job = _find_job_locked(job_id, statuses=("running",))
        if not job or job.get("card_dismissed"):
            return None
        job["card_dismissed"] = True
        elapsed = max(0, int(time.time() - (job.get("started_at") or time.time())))
        return {
            "job_id": job["job_id"],
            "task": job["task"],
            "elapsed_sec": elapsed,
        }


def mark_job_reported(job_id: str = "") -> None:
    """Marks a finished job as reported once the Turn-Barrier Mailbox claims it."""
    with _JOBS_LOCK:
        job = _find_job_locked(job_id, statuses=("completed", "failed"))
        if job:
            job["merged_reported"] = True


def get_ans_work_jobs_line() -> str:
    """Returns a compact 1-line summary of running, unreported, or warm-idle Antigravity state for ANS."""
    items: List[str] = []
    with _JOBS_LOCK:
        now = time.time()
        for jid in reversed(list(_JOBS.keys())):
            job = _JOBS[jid]
            status = job.get("status")
            if status == "running":
                elapsed = max(0, int(now - (job.get("started_at") or now)))
                tail = (job.get("steps") or [{}])[-1].get("text", "working")
                bg_tag = " [card minimized]" if job.get("card_dismissed") else ""
                items.append(f"{jid} [RUNNING {elapsed}s: '{tail}'{bg_tag}]")
            elif status == "awaiting_approval":
                items.append(f"{jid} [AWAITING APPROVAL — worker parked & warm]")
            elif status in ("completed", "failed") and not job.get("merged_reported"):
                elapsed = int(job.get("elapsed_sec") or 0)
                items.append(f"{jid} [{status.upper()} in {elapsed}s — ready to report]")
            if len(items) >= 3:
                break

    if not items:
        warm = _is_session_warm_idle()
        if warm:
            short_dir = _shorten_path_display(warm["cwd"]) or warm["cwd"]
            items.append(f"agy [WARM IDLE in {short_dir} — ready for follow-up]")

    return " | ".join(items)


def get_active_work_ui_snapshot() -> Optional[Dict[str, Any]]:
    """Returns current work UI state for newly connected WebSocket clients."""
    with _JOBS_LOCK:
        for jid in reversed(list(_JOBS.keys())):
            job = _JOBS[jid]
            status = job.get("status")
            if status == "running":
                elapsed = max(0, int(time.time() - (job.get("started_at") or time.time())))
                return {
                    "type": "agy_work_start",
                    "job_id": jid,
                    "task": job["task"],
                    "working_dir": job["working_dir"],
                    "steps": _snapshot_steps(job.get("steps")),
                    "elapsed_sec": elapsed,
                    "card_dismissed": bool(job.get("card_dismissed", False)),
                }
            if status in ("completed", "failed") and not job.get("merged_reported"):
                return {
                    "type": "agy_work_done",
                    "job_id": jid,
                    "status": status,
                    "steps": _snapshot_steps(job.get("steps")),
                    "elapsed_sec": int(job.get("elapsed_sec") or 0),
                    "summary": job.get("final_summary", ""),
                    "card_dismissed": bool(job.get("card_dismissed", False)),
                }
    return None


def pop_completed_job_for_report(job_id: str = "") -> Optional[Dict[str, Any]]:
    """Marks a completed job as reported upon merge-back and returns its details."""
    with _JOBS_LOCK:
        job = _find_job_locked(job_id, statuses=("completed", "failed"))
        if not job:
            return None
        if job.get("merged_reported"):
            return None
        job["merged_reported"] = True
        return {
            "job_id": job["job_id"],
            "task": job["task"],
            "status": job["status"],
            "elapsed_sec": int(job.get("elapsed_sec") or 0),
            "final_summary": job.get("final_summary") or "Completed.",
            "working_dir": job.get("working_dir", ""),
        }


ANTIGRAVITY_TOOLS = {
    "agy_plan_task": agy_plan_task,
    "agy_revise_plan": agy_revise_plan,
    "agy_execute_task": agy_execute_task,
    "agy_followup_task": agy_followup_task,
    "agy_check_status": agy_check_status,
    "agy_cancel_task": agy_cancel_task,
}

ANTIGRAVITY_TOOLS_SCHEMA = [
    {
        "type": "function",
        "function": {
            "name": "agy_plan_task",
            "description": (
                "Stage 1: Spawns ONE persistent Antigravity CLI worker (`gemini-helium-low`) — or reuses "
                "the warm one if already in the target folder — to inspect directories/files/dependencies "
                "WITHOUT modifying anything yet and propose what it will do and how. Keeps the exact same "
                "`agy.exe` process parked and warm for instant execution upon approval."
            ),
            "parameters": {
                "type": "object",
                "properties": {
                    "task": {
                        "type": "string",
                        "description": (
                            "Clear description of the full end goal the user wants Antigravity to do once approved."
                        ),
                    },
                    "working_dir": {
                        "type": "string",
                        "description": "Optional target folder path, shorthand ('Desktop', 'Downloads', 'C:/My Projects'), or folder/project name hint. If omitted or not an exact path, Antigravity will locate the right directory itself.",
                    },
                    "project": {
                        "type": "string",
                        "description": "Antigravity project context name. Defaults to 'System'.",
                    },
                },
                "required": ["task"],
            },
        },
    },
    {
        "type": "function",
        "function": {
            "name": "agy_execute_task",
            "description": (
                "Stage 2: Executes the pending Antigravity proposal asynchronously on the SAME already-warm "
                "`agy.exe` process (zero second spawn) ONLY AFTER the user explicitly approves. Accepts "
                "optional `instructions` for inline tweaks. Keeps the worker warm in the background afterward."
            ),
            "parameters": {
                "type": "object",
                "properties": {
                    "job_id": {
                        "type": "string",
                        "description": "Optional job ID from agy_plan_task (defaults to the most recent pending proposal).",
                    },
                    "instructions": {
                        "type": "string",
                        "description": "Optional user tweaks or steering notes to apply immediately as Stage 2 executes.",
                    },
                },
                "required": [],
            },
        },
    },
    {
        "type": "function",
        "function": {
            "name": "agy_followup_task",
            "description": (
                "Stage 3: Sends a follow-up instruction directly to the SAME warm background `agy.exe` "
                "process & conversation after a previous task finished. Runs immediately by default "
                "(`require_approval=False`), or proposes first if `require_approval=True`."
            ),
            "parameters": {
                "type": "object",
                "properties": {
                    "instruction": {
                        "type": "string",
                        "description": "The follow-up task or adjustment for Antigravity to perform in the same session.",
                    },
                    "require_approval": {
                        "type": "boolean",
                        "description": "Set true only if the follow-up is major/risky and should be proposed before running. Defaults to false.",
                    },
                },
                "required": ["instruction"],
            },
        },
    },
    {
        "type": "function",
        "function": {
            "name": "agy_check_status",
            "description": "Instantly checks live progress, completion summary, or whether the persistent Antigravity worker is still warm and ready for follow-ups.",
            "parameters": {
                "type": "object",
                "properties": {
                    "job_id": {
                        "type": "string",
                        "description": "Optional job ID (defaults to the latest job).",
                    },
                },
                "required": [],
            },
        },
    },
    {
        "type": "function",
        "function": {
            "name": "agy_cancel_task",
            "description": "Cancels a pending proposal, stops a running background turn, or shuts down the warm persistent Antigravity worker.",
            "parameters": {
                "type": "object",
                "properties": {
                    "job_id": {
                        "type": "string",
                        "description": "Optional job ID (defaults to the latest pending or running job).",
                    },
                },
                "required": [],
            },
        },
    },
]
