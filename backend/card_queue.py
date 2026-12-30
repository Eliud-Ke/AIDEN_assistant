"""
Thread-safe per-turn side-channel queue for AIDEN's native Direct2D HUD UI cards.

Replaces the legacy inline `::*-card[...]::` echo-back pattern so:
  1. Heavy UI JSON (album art URLs, thumbnails, hourly arrays, email/playlist lists)
     never travels through OpenAI's output stream or gets stored twice in working_memory.
  2. Cards render faster (~1-3s faster) and with 100% reliability (LLM can never drop/corrupt JSON).
  3. Intermediate helper cards (e.g., get_live_location before weather, or spotify_search_*
     before spotify_play_*) are automatically suppressed in Python before broadcasting.
"""

from __future__ import annotations

import re
import threading
from typing import Any, Dict, List

_LOCK = threading.Lock()
_PENDING_CARDS: List[Dict[str, Any]] = []
_TURN_TOOLS: set[str] = set()

_SPOTIFY_SEARCH_CARD_TYPES = frozenset({
    "spotify_tracks",
    "spotify_artist",
    "spotify_albums",
    "spotify_playlists",
    "spotify_library_playlists",
})

_SPOTIFY_PLAY_TOOLS = frozenset({
    "spotify_play_item",
    "spotify_play_playlist",
})

_EXPLICIT_LOCATION_RE = re.compile(
    r"\b(where\s+am\s+i|my\s+location|current\s+location|find\s+my\s+location|show\s+.*location|gps|coordinates)\b",
    flags=re.IGNORECASE,
)


def clear_pending_cards() -> None:
    """Clears queued cards and per-turn tool markers at the start of a new user turn."""
    with _LOCK:
        _PENDING_CARDS.clear()
        _TURN_TOOLS.clear()


def mark_turn_tool(tool_name: str) -> None:
    """Records a tool executed during the current turn for deterministic helper-card suppression."""
    if not tool_name:
        return
    with _LOCK:
        _TURN_TOOLS.add(tool_name)


def enqueue_card(
    card_type: str,
    card: Dict[str, Any],
    *,
    source_tool: str = "",
    inject_reply_field: str = "",
) -> None:
    """Queues a native UI card payload for automatic attachment at stream_end."""
    if not card_type or not isinstance(card, dict):
        return
    with _LOCK:
        if source_tool:
            _TURN_TOOLS.add(source_tool)
        _PENDING_CARDS.append({
            "cardType": card_type,
            "card": dict(card),
            "source_tool": source_tool,
            "inject_reply_field": inject_reply_field,
        })


def pop_pending_cards(reply_text: str = "", user_text: str = "") -> List[Dict[str, Any]]:
    """
    Atomically pops, filters (suppressing intermediate helper cards), deduplicates,
    and returns ready-to-broadcast `{"cardType": ..., "card": ...}` items.
    """
    with _LOCK:
        raw_items = list(_PENDING_CARDS)
        turn_tools = set(_TURN_TOOLS)
        _PENDING_CARDS.clear()
        _TURN_TOOLS.clear()

    if not raw_items:
        return []

    has_weather = any(it["cardType"] == "weather" for it in raw_items)
    explicit_location = bool(_EXPLICIT_LOCATION_RE.search(user_text or ""))
    ran_spotify_play = bool(turn_tools & _SPOTIFY_PLAY_TOOLS)

    filtered: List[Dict[str, Any]] = []
    for it in raw_items:
        ctype = it["cardType"]
        # Suppress helper location card when weather is the primary deliverable (unless user asked for both)
        if ctype == "location" and has_weather and not explicit_location:
            continue
        # Suppress intermediate Spotify search/list cards when playback was triggered in the same turn
        if ctype in _SPOTIFY_SEARCH_CARD_TYPES and ran_spotify_play:
            continue
        filtered.append(it)

    # Deduplicate keeping the latest card per logical slot (system_slider keyed by volume vs brightness)
    deduped_rev: List[Dict[str, Any]] = []
    seen_keys: set[tuple] = set()
    clean_reply = (reply_text or "").strip()

    for it in reversed(filtered):
        ctype = it["cardType"]
        card_payload = it["card"]
        dedup_key = (ctype, card_payload.get("type")) if ctype == "system_slider" else (ctype,)
        if dedup_key in seen_keys:
            continue
        seen_keys.add(dedup_key)

        inject_field = it.get("inject_reply_field") or ""
        if inject_field and clean_reply:
            card_payload[inject_field] = clean_reply

        deduped_rev.append({"cardType": ctype, "card": card_payload})

    deduped_rev.reverse()
    return deduped_rev
