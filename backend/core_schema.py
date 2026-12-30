"""
Core OpenAI tool schemas loaded directly into RAM.
Replaces tool_registry.json to eliminate disk reads and PyInstaller pathing traps.
"""

from configuration import ENABLE_INBUILT_BROWSER
import tools_youtube

_OPEN_IN_BROWSER_SCHEMA = (
    {
        "type": "function",
        "function": {
            "name": "open_in_browser",
            "description": "Opens a URL in Aiden's inbuilt browser (mode='inbuilt' default) or external system browser (mode='external'). Use for websites/links instead of launch_app.",
            "parameters": {
                "type": "object",
                "properties": {
                    "url": {
                        "type": "string",
                        "description": "Full HTTPS URL.",
                    },
                    "mode": {
                        "type": "string",
                        "enum": ["inbuilt", "external"],
                        "description": "'inbuilt' (default) or 'external' only when Chrome/Edge/Firefox/external browser is explicitly requested.",
                    },
                },
                "required": ["url"],
                "additionalProperties": False,
            },
        },
    }
    if ENABLE_INBUILT_BROWSER
    else {
        "type": "function",
        "function": {
            "name": "open_in_browser",
            "description": "Opens a web URL in the system browser. Use for websites/links instead of launch_app.",
            "parameters": {
                "type": "object",
                "properties": {
                    "url": {
                        "type": "string",
                        "description": "Full HTTPS URL.",
                    },
                },
                "required": ["url"],
                "additionalProperties": False,
            },
        },
    }
)

CORE_TOOLS_SCHEMA = [
    {
        "type": "function",
        "function": {
            "name": "get_live_location",
            "description": "Gets OS GPS/Wi-Fi location. Report only clean place name (e.g., 'Kisii, Kenya') unless coordinates are explicitly requested.",
            "parameters": {
                "type": "object",
                "properties": {},
                "additionalProperties": False,
            },
        },
    },
    {
        "type": "function",
        "function": {
            "name": "get_weather_forecast",
            "description": "Fetches live weather, 24h timeline, and 5-day forecast for a city.",
            "parameters": {
                "type": "object",
                "properties": {
                    "location": {
                        "type": "string",
                        "description": "City name (e.g., 'Nairobi').",
                    }
                },
                "required": ["location"],
                "additionalProperties": False,
            },
        },
    },
    _OPEN_IN_BROWSER_SCHEMA,
    {
        "type": "function",
        "function": {
            "name": "browser_navigate",
            "description": "Navigates inside the active Aiden Browser.",
            "parameters": {
                "type": "object",
                "properties": {
                    "action": {
                        "type": "string",
                        "enum": ["back", "forward", "reload", "goto"],
                    },
                    "url": {
                        "type": "string",
                        "description": "Destination HTTPS URL (required if action='goto').",
                    },
                },
                "required": ["action"],
                "additionalProperties": False,
            },
        },
    },
    {
        "type": "function",
        "function": {
            "name": "browser_scroll",
            "description": "Scrolls inside the active Aiden Browser webpage.",
            "parameters": {
                "type": "object",
                "properties": {
                    "direction": {
                        "type": "string",
                        "enum": ["down", "up", "top", "bottom"],
                    },
                    "amount": {
                        "type": "string",
                        "enum": ["small", "half", "page"],
                        "description": "Distance for up/down (default 'half').",
                    },
                },
                "required": ["direction"],
                "additionalProperties": False,
            },
        },
    },
    {
        "type": "function",
        "function": {
            "name": "browser_close",
            "description": "Closes the active Aiden Browser view and returns to chat mode.",
            "parameters": {
                "type": "object",
                "properties": {},
                "additionalProperties": False,
            },
        },
    },
    {
        "type": "function",
        "function": {
            "name": "launch_app",
            "description": "Launches an installed desktop/Store app.",
            "parameters": {
                "type": "object",
                "properties": {
                    "app_name": {
                        "type": "string",
                        "description": "App name or alias.",
                    }
                },
                "required": ["app_name"],
                "additionalProperties": False,
            },
        },
    },
    {
        "type": "function",
        "function": {
            "name": "close_application",
            "description": "Terminates a running PC process.",
            "parameters": {
                "type": "object",
                "properties": {
                    "app_process_name": {
                        "type": "string",
                        "description": "Executable name (e.g., 'msedge.exe').",
                    }
                },
                "required": ["app_process_name"],
                "additionalProperties": False,
            },
        },
    },
    {
        "type": "function",
        "function": {
            "name": "get_active_windows",
            "description": "Lists visible desktop windows, titles, and process names.",
            "parameters": {
                "type": "object",
                "properties": {},
                "additionalProperties": False,
            },
        },
    },
    {
        "type": "function",
        "function": {
            "name": "look_at_screen",
            "description": "Captures screen/window to inspect UI, code, errors, or images. Target windows directly using FOCUS/OPEN_WINDOWS from ANS.",
            "parameters": {
                "type": "object",
                "properties": {
                    "scope": {
                        "type": "string",
                        "enum": ["whole_screen", "active_window", "window"],
                        "description": "Monitor, focused window, or named window.",
                    },
                    "window_name": {
                        "type": "string",
                        "description": "App/title substring from FOCUS/OPEN_WINDOWS (required if scope='window').",
                    },
                    "detail": {
                        "type": "string",
                        "enum": ["low", "high"],
                        "description": "'high' (default) for text/code/UI; 'low' for coarse overview.",
                    },
                },
                "required": ["scope"],
                "additionalProperties": False,
            },
        },
    },
    {
        "type": "function",
        "function": {
            "name": "set_system_volume",
            "description": "Sets master volume: absolute (0-100) or relative (+10, -10).",
            "parameters": {
                "type": "object",
                "properties": {
                    "level": {
                        "type": "string",
                        "description": "e.g., '50', '+10', '0'.",
                    }
                },
                "required": ["level"],
                "additionalProperties": False,
            },
        },
    },
    {
        "type": "function",
        "function": {
            "name": "set_system_brightness",
            "description": "Sets display brightness: absolute (0-100) or relative (+15, -15).",
            "parameters": {
                "type": "object",
                "properties": {
                    "level": {
                        "type": "string",
                        "description": "e.g., '60', '+20'.",
                    }
                },
                "required": ["level"],
                "additionalProperties": False,
            },
        },
    },
    {
        "type": "function",
        "function": {
            "name": "manage_system_power",
            "description": "Runs a Windows power action.",
            "parameters": {
                "type": "object",
                "properties": {
                    "action": {
                        "type": "string",
                        "enum": [
                            "lock",
                            "shutdown",
                            "restart",
                            "hibernate",
                            "abort",
                        ],
                    }
                },
                "required": ["action"],
                "additionalProperties": False,
            },
        },
    },
    {
        "type": "function",
        "function": {
            "name": "open_windows_setting",
            "description": "Opens a Windows Settings or Security page.",
            "parameters": {
                "type": "object",
                "properties": {
                    "setting_name": {
                        "type": "string",
                        "description": "e.g., 'wifi', 'bluetooth', 'display', 'windows update'.",
                    }
                },
                "required": ["setting_name"],
                "additionalProperties": False,
            },
        },
    },
    {
        "type": "function",
        "function": {
            "name": "get_currently_playing",
            "description": "Detects currently playing media across players/browsers.",
            "parameters": {
                "type": "object",
                "properties": {},
                "additionalProperties": False,
            },
        },
    },
    {
        "type": "function",
        "function": {
            "name": "media_play",
            "description": "Resumes active media playback.",
            "parameters": {
                "type": "object",
                "properties": {},
                "additionalProperties": False,
            },
        },
    },
    {
        "type": "function",
        "function": {
            "name": "media_pause",
            "description": "Pauses active media playback.",
            "parameters": {
                "type": "object",
                "properties": {},
                "additionalProperties": False,
            },
        },
    },
    {
        "type": "function",
        "function": {
            "name": "media_next_track",
            "description": "Skips to the next media track.",
            "parameters": {
                "type": "object",
                "properties": {},
                "additionalProperties": False,
            },
        },
    },
    {
        "type": "function",
        "function": {
            "name": "media_previous_track",
            "description": "Jumps to the previous track (not just restarting current).",
            "parameters": {
                "type": "object",
                "properties": {},
                "additionalProperties": False,
            },
        },
    },
    {
        "type": "function",
        "function": {
            "name": "media_restart_track",
            "description": "Restarts the current track from 0:00.",
            "parameters": {
                "type": "object",
                "properties": {},
                "additionalProperties": False,
            },
        },
    },
    {
        "type": "function",
        "function": {
            "name": "manage_recycle_bin",
            "description": "Checks Recycle Bin size/count or empties it.",
            "parameters": {
                "type": "object",
                "properties": {
                    "action": {
                        "type": "string",
                        "enum": ["check", "empty"],
                    }
                },
                "required": ["action"],
                "additionalProperties": False,
            },
        },
    },
    {
        "type": "function",
        "function": {
            "name": "get_bible_passage",
            "description": "Fetches a Bible passage by reference.",
            "parameters": {
                "type": "object",
                "properties": {
                    "reference": {
                        "type": "string",
                        "description": "e.g., 'John 3:16-18', 'Psalm 23'.",
                    },
                    "translation": {
                        "type": "string",
                        "enum": ["web", "kjv", "asv", "bbe"],
                        "description": "Default 'web'.",
                    },
                },
                "required": ["reference"],
                "additionalProperties": False,
            },
        },
    },
    {
        "type": "function",
        "function": {
            "name": "list_installed_apps",
            "description": "Lists installed PC apps. Call ONLY if user asks what is installed or after launch_app fails.",
            "parameters": {
                "type": "object",
                "properties": {},
                "additionalProperties": False,
            },
        },
    },
    {
        "type": "function",
        "function": {
            "name": "grounded_web_search",
            "description": "Live web search for current events, news, scores, or post-cutoff facts with sources.",
            "parameters": {
                "type": "object",
                "properties": {
                    "query": {
                        "type": "string",
                        "description": "Targeted search query.",
                    },
                    "search_context": {
                        "type": "string",
                        "enum": ["low", "medium", "high"],
                        "description": "'low' (default, fast), 'medium', or 'high' (deep).",
                    },
                },
                "required": ["query"],
                "additionalProperties": False,
            },
        },
    },
    {
        "type": "function",
        "function": {
            "name": "connect_service",
            "description": "Mounts tools for an external connector not yet in [ACTIVE CONNECTORS].",
            "parameters": {
                "type": "object",
                "properties": {
                    "service_name": {
                        "type": "string",
                        "enum": [
                            "gmail",
                            "spotify",
                            "google_calendar",
                            "antigravity_work",
                            "notes_vault",
                            "file_system",
                        ],
                    },
                },
                "required": ["service_name"],
                "additionalProperties": False,
            },
        },
    },
    {
        "type": "function",
        "function": {
            "name": "render_a2ui_surface",
            "description": (
                "Renders an interactive Liquid-Glass A2UI card (checklists, 60fps calculators, tabbed comparisons, "
                "mini-forms, quizzes, diagnostics). Never duplicate dedicated cards (Weather/Gmail/Calendar/"
                "Spotify/Location/Sliders/YouTube/Antigravity)."
            ),
            "parameters": {
                "type": "object",
                "properties": {
                    "express": {
                        "type": "string",
                        "description": (
                            "Compact nested DSL (<=40 nodes, auto-IDs, bind values via '{{key}}', any node accepts visibleWhen=\"/k\" or \"a=='B'\"): "
                            "Card/Column(*ch,gap?), Row(*ch,gap?,spread?,stretch?), Text(s,variant='title'|'subtitle'|'body'|'caption'|'mono'), "
                            "Badge(s,tone='emerald'|'amber'|'rose'|'sky'), Divider(), "
                            "Button(lbl,variant='primary'|'emerald'|'danger'|'ghost',reset?,set?,copyText?,clientPrefill?,actionId?,lockOnClick?,resolvedLabel?,resolvedTone?,disableWhen?), "
                            "TextField(lbl,bind,placeholder?,disableWhen?), CheckBox(lbl,bind,strike=true), ChoiceChips(lbl,bind,options[],actionId?), "
                            "Slider(lbl,bind,min,max,step,prefix?,unit?), Tabs(bind,Tab(id,lbl,*ch),...), Metric(lbl,val,sub?), Progress(lbl,val,tone?), ListItem(l,r,tone?). "
                            "Local UI buttons MUST use reset=true or set={'*':true} (0ms local; use actionId only for backend actions). "
                            "Ex: Card(Row(Text('Split','title'),Badge('{{tip}}%','sky'),spread=true),Slider('Bill','/bill',20,500,5,prefix='$'),ChoiceChips('Tip','/tip',['10','15','20']),Row(Metric('Each','{{each}}'),Metric('Total','{{total}}')),Button('Reset','ghost',reset=true))"
                        ),
                    },
                    "data_model": {
                        "type": "object",
                        "description": "Initial reactive state (e.g. {'bill':120,'tip':18}).",
                    },
                    "computed": {
                        "type": "object",
                        "description": (
                            "60fps formulas: key -> expr or {expr,prefix?,suffix?,decimals?}. "
                            "Ops: +-*/%() == != < <= > >= && || ! if(c,a,b) len round floor ceil abs min max pow clamp countTrue('pfx') pctTrue('pfx')."
                        ),
                    },
                    "surface_id": {
                        "type": "string",
                        "description": "Optional short ID.",
                    },
                },
                "required": ["express"],
            },
        },
    },
    *tools_youtube.YOUTUBE_TOOLS_SCHEMA,
]


def get_core_tool_names() -> list:
    """Extracts all function names declared in the core schema directly in RAM."""
    names = []
    for tool in CORE_TOOLS_SCHEMA:
        fn = tool.get("function", tool)
        if "name" in fn:
            names.append(fn["name"])
    return names
