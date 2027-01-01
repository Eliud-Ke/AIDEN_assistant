"""
Lightweight rotating file logger for AIDEN desktop processes.

Tees `sys.stdout` and/or `sys.stderr` to `%LOCALAPPDATA%\\AIDEN\\logs\\<filename>`
without altering console output or breaking streamed token printing or NDJSON IPC.
"""
from __future__ import annotations

import atexit
import datetime
import io
import os
import threading
from pathlib import Path
from typing import Optional

from configuration import USER_LOGS_DIR

DEFAULT_MAX_BYTES = 5 * 1024 * 1024  # 5 MB per file
DEFAULT_BACKUP_COUNT = 3             # Keep up to 3 rotated backups (max ~20 MB total)

_init_lock = threading.Lock()
_initialized_files: dict[str, Path] = {}


class _RotatingLogSink:
    """Thread-safe UTF-8 line-timestamped rotating file sink (Windows-lock resilient)."""

    def __init__(
        self,
        log_path: Path,
        *,
        max_bytes: int = DEFAULT_MAX_BYTES,
        backup_count: int = DEFAULT_BACKUP_COUNT,
    ) -> None:
        self.log_path = log_path
        self.max_bytes = max_bytes
        self.backup_count = backup_count
        self._lock = threading.Lock()
        self._at_line_start = True
        self._fp: Optional[io.TextIOWrapper] = None
        self._open_file()
        atexit.register(self.close)

    def _open_file(self) -> None:
        self.log_path.parent.mkdir(parents=True, exist_ok=True)
        self._fp = open(self.log_path, "a", encoding="utf-8", errors="replace", buffering=1)

    def _rotate_if_needed(self) -> None:
        if self._fp is None or self.max_bytes <= 0:
            return
        try:
            self._fp.flush()
            size = self.log_path.stat().st_size if self.log_path.exists() else 0
            if size < self.max_bytes:
                return

            self._fp.close()
            self._fp = None

            # Shift backups: .2 -> .3, .1 -> .2, current -> .1
            for idx in range(self.backup_count, 0, -1):
                src = self.log_path if idx == 1 else self.log_path.with_name(f"{self.log_path.name}.{idx - 1}")
                dst = self.log_path.with_name(f"{self.log_path.name}.{idx}")
                if src.exists():
                    try:
                        if dst.exists():
                            dst.unlink()
                        src.replace(dst)
                    except OSError:
                        # Another viewer (e.g., PowerShell Get-Content -Wait) may briefly hold a lock on Windows;
                        # skip rotation safely and keep appending so the app never crashes.
                        break
        except OSError:
            pass
        finally:
            if self._fp is None:
                try:
                    self._open_file()
                except OSError:
                    pass

    def write_text(self, text: str) -> None:
        if not text:
            return
        with self._lock:
            if self._fp is None:
                try:
                    self._open_file()
                except OSError:
                    return
            try:
                # Normalize CR/CRLF so log files stay clean in Notepad / VS Code / Get-Content
                normalized = text.replace("\r\n", "\n").replace("\r", "\n")
                ts = datetime.datetime.now().strftime("%Y-%m-%d %H:%M:%S")
                out_parts: list[str] = []
                for chunk in normalized.splitlines(keepends=True):
                    if self._at_line_start:
                        if chunk == "\n":
                            out_parts.append("\n")
                            self._at_line_start = True
                            continue
                        out_parts.append(f"[{ts}] {chunk}")
                    else:
                        out_parts.append(chunk)
                    self._at_line_start = chunk.endswith("\n")

                if out_parts and self._fp is not None:
                    self._fp.write("".join(out_parts))
                    self._fp.flush()
                    if self._at_line_start:
                        self._rotate_if_needed()
            except OSError:
                pass

    def write_banner(self, title: str) -> None:
        stamp = datetime.datetime.now().strftime("%Y-%m-%d %H:%M:%S")
        pid = os.getpid()
        header = f"\n==================== {title} STARTED (PID {pid}) @ {stamp} ====================\n"
        with self._lock:
            if self._fp is not None:
                try:
                    self._fp.write(header)
                    self._fp.flush()
                    self._at_line_start = True
                    self._rotate_if_needed()
                except OSError:
                    pass

    def flush(self) -> None:
        with self._lock:
            if self._fp is not None:
                try:
                    self._fp.flush()
                except OSError:
                    pass

    def close(self) -> None:
        with self._lock:
            fp = self._fp
            self._fp = None
            if fp is not None:
                try:
                    fp.flush()
                    fp.close()
                except OSError:
                    pass


class _TeeStream:
    """Forwards writes to both the original console/pipe stream and a `_RotatingLogSink`."""

    def __init__(self, original, sink: _RotatingLogSink) -> None:
        self._original = original
        self._sink = sink

    @property
    def encoding(self) -> str:
        return getattr(self._original, "encoding", None) or "utf-8"

    @property
    def errors(self) -> str:
        return getattr(self._original, "errors", None) or "replace"

    def isatty(self) -> bool:
        try:
            return bool(self._original is not None and self._original.isatty())
        except Exception:
            return False

    def fileno(self) -> int:
        if self._original is not None and hasattr(self._original, "fileno"):
            return self._original.fileno()
        raise io.UnsupportedOperation("fileno")

    def reconfigure(self, *args, **kwargs) -> None:
        if self._original is not None and hasattr(self._original, "reconfigure"):
            try:
                self._original.reconfigure(*args, **kwargs)
            except Exception:
                pass

    def write(self, data: str) -> int:
        if not isinstance(data, str):
            data = str(data)
        if self._original is not None:
            try:
                self._original.write(data)
            except Exception:
                pass
        self._sink.write_text(data)
        return len(data)

    def writelines(self, lines) -> None:
        for line in lines:
            self.write(line)

    def flush(self) -> None:
        if self._original is not None:
            try:
                self._original.flush()
            except Exception:
                pass
        self._sink.flush()

    def __getattr__(self, name: str):
        return getattr(self._original, name)


def setup_process_logging(
    filename: str,
    *,
    tee_stdout: bool = True,
    tee_stderr: bool = True,
    banner: str = "AIDEN",
    max_bytes: int = DEFAULT_MAX_BYTES,
    backup_count: int = DEFAULT_BACKUP_COUNT,
) -> Path:
    """
    Initializes rotating file logging inside `%LOCALAPPDATA%\\AIDEN\\logs\\<filename>`.
    Safe to call multiple times in the same process (subsequent calls are no-ops).
    """
    import sys

    with _init_lock:
        if filename in _initialized_files:
            return _initialized_files[filename]

        log_path = USER_LOGS_DIR / filename
        sink = _RotatingLogSink(log_path, max_bytes=max_bytes, backup_count=backup_count)
        if banner:
            sink.write_banner(banner)

        if tee_stdout and not isinstance(sys.stdout, _TeeStream):
            sys.stdout = _TeeStream(sys.stdout, sink)
        if tee_stderr and not isinstance(sys.stderr, _TeeStream):
            sys.stderr = _TeeStream(sys.stderr, sink)

        _initialized_files[filename] = log_path
        return log_path
