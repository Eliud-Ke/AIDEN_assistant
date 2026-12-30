"""
MCP-Style Dynamic Connector Registry loaded directly into RAM.
Uses OpenAI Responses API native server-side `tool_search` + deferred `namespace`
blocks so the `tools` prefix stays 100% immutable across turns (zero KV-cache
invalidation and zero manual `connect_service` round-trips).
"""

import tools_gmail
import tools_calendar
import tools_spotify
import tools_antigravity
import tools_obsidian
import tools_files

CONNECTORS_SCHEMA = {
    "gmail": {
        "display_name": "Gmail",
        "description": "Gmail inbox: list unread, search, read, draft, send, reply, mark read, archive emails. Use ONLY when user explicitly mentions emails, mail, inbox, drafts, or senders.",
        "tools": tools_gmail.GMAIL_TOOLS_SCHEMA,
    },
    "spotify": {
        "display_name": "Spotify",
        "description": "Spotify: search tracks/artists/albums/public playlists/user library playlists, start playlists or items, devices, shuffle/repeat, like/unlike. Core media_* tools handle play/pause/skip/restart/volume.",
        "tools": tools_spotify.SPOTIFY_TOOLS_SCHEMA,
    },
    "google_calendar": {
        "display_name": "Google Calendar",
        "description": "Google Calendar: view daily/weekly agenda, check conflicts/availability, search, create, update, and delete events.",
        "tools": tools_calendar.CALENDAR_TOOLS_SCHEMA,
    },
    "antigravity_work": {
        "display_name": "Antigravity Work",
        "description": "Antigravity Work: persistent background coding/PC task worker (plan -> explicit user approval -> execute -> warm follow-ups, status, cancel).",
        "tools": tools_antigravity.ANTIGRAVITY_TOOLS_SCHEMA,
    },
    "notes_vault": {
        "display_name": "Notes Vault",
        "description": "Obsidian Notes Vault: discover vaults, scan folders, search, read, create, edit, open notes, and map [[wikilink]] graphs.",
        "tools": tools_obsidian.OBSIDIAN_TOOLS_SCHEMA,
    },
    "file_system": {
        "display_name": "Local Files",
        "description": "Local Files (zero-read metadata-only): Tier 1 instant search, Tier 2 async swarm search, list, open/reveal, create, move/rename, copy, and Recycle Bin trash.",
        "tools": tools_files.FILES_TOOLS_SCHEMA,
    },
}

_ALIASES = {
    "gmail_stack": "gmail",
    "mail": "gmail",
    "email": "gmail",
    "spotify_stack": "spotify",
    "google_calendar_stack": "google_calendar",
    "calendar": "google_calendar",
    "notes_vault_stack": "notes_vault",
    "notes": "notes_vault",
    "obsidian": "notes_vault",
    "obsidian_vault": "notes_vault",
    "vault": "notes_vault",
    "file_stack": "file_system",
    "files": "file_system",
    "antigravity": "antigravity_work",
    "antigravity-work": "antigravity_work",
    "antigravity_work_stack": "antigravity_work",
    "agy": "antigravity_work",
    "work": "antigravity_work",
    "work_mode": "antigravity_work",
}


def resolve_connector_key(service_name: str) -> str:
    """Normalizes a service name or alias into its canonical CONNECTORS_SCHEMA key."""
    if not service_name:
        return ""
    clean = service_name.strip().lower()
    return _ALIASES.get(clean, clean)


def _normalize_deferred_tool(tool: dict) -> dict:
    """Converts a connector function schema into Responses API deferred function format."""
    if "function" in tool and isinstance(tool["function"], dict):
        fn = tool["function"]
        return {
            "type": "function",
            "name": fn.get("name", ""),
            "description": fn.get("description", ""),
            "parameters": fn.get("parameters", {"type": "object", "properties": {}}),
            "defer_loading": True,
        }
    out = dict(tool)
    if out.get("type") == "function":
        out["defer_loading"] = True
    return out


def get_deferred_namespace_tools() -> list:
    """
    Returns static OpenAI Responses API `namespace` definitions with `defer_loading=True`
    for all connectors so server-side `tool_search` loads individual tools on-demand at
    the tail without mutating the cached prompt prefix.
    """
    namespaces = []
    for key, stack in CONNECTORS_SCHEMA.items():
        tools = stack.get("tools", [])
        if not tools:
            continue
        namespaces.append({
            "type": "namespace",
            "name": key,
            "description": stack.get("description", key),
            "tools": [_normalize_deferred_tool(t) for t in tools],
        })
    return namespaces


def connect_service(service_name: str) -> str:
    """Legacy fallback stub retained for backward compatibility with tool_registry."""
    key = resolve_connector_key(service_name)
    stack = CONNECTORS_SCHEMA.get(key)
    if not stack:
        available = ", ".join(CONNECTORS_SCHEMA.keys())
        return f"Error: Unknown connector '{service_name}'. Available connectors: {available}."
    display_name = stack.get("display_name", key)
    return f"{display_name} tools are loaded automatically via native tool_search."


def get_connector_tool_names() -> list:
    """Extracts all valid tool names dynamically from the RAM connectors schema."""
    names = []
    for stack_data in CONNECTORS_SCHEMA.values():
        for tool in stack_data.get("tools", []):
            fn = tool.get("function", tool)
            if "name" in fn:
                names.append(fn["name"])
    return names
