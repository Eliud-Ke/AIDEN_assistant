import json
import shutil
import sys
from pathlib import Path
from dataclasses import dataclass, field
from platformdirs import PlatformDirs

# ---------------------------------------------------------
# 1. PATH RESOLUTION (Cross-Platform / PyInstaller Safe)
# ---------------------------------------------------------
# Consolidated single user-data root: %LOCALAPPDATA%\AIDEN on Windows,
# isolating all AIDEN data, caches, and WebView profiles from PyInstaller's
# temporary _MEIPASS folders and keeping %LOCALAPPDATA% tidy.
_app_dirs = PlatformDirs("AIDEN", appauthor=False)
APP_ROOT_DIR = _app_dirs.user_data_path
USER_DATA_DIR = APP_ROOT_DIR / "data"
USER_CACHE_DIR = APP_ROOT_DIR / "cache"
USER_WEBVIEW_DIR = APP_ROOT_DIR / "webview"
LEGACY_USER_DATA_DIR = PlatformDirs("AidenAssistant", appauthor=False).user_data_path


def migrate_legacy_user_data(
    legacy_dir: Path = LEGACY_USER_DATA_DIR,
    app_root: Path = APP_ROOT_DIR,
) -> bool:
    """Safely migrates files from legacy %LOCALAPPDATA%\\AidenAssistant into %LOCALAPPDATA%\\AIDEN."""
    data_dir = app_root / "data"
    cache_dir = app_root / "cache"
    webview_dir = app_root / "webview"

    data_dir.mkdir(parents=True, exist_ok=True)
    cache_dir.mkdir(parents=True, exist_ok=True)
    webview_dir.mkdir(parents=True, exist_ok=True)

    if not legacy_dir.exists() or not legacy_dir.is_dir():
        return False

    migrated_any = False
    try:
        entries = list(legacy_dir.iterdir())
    except OSError as e:
        print(f"[CONFIG] Could not list legacy data directory {legacy_dir}: {e}")
        return False

    for entry in entries:
        name = entry.name
        if name == "browser_profile":
            target = webview_dir / name
        elif name == "icon_cache":
            target = cache_dir / name
        else:
            target = data_dir / name

        if target.exists():
            continue

        try:
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.move(str(entry), str(target))
            migrated_any = True
        except OSError as e:
            print(f"[CONFIG] Skipped migrating {entry} -> {target}: {e}")

    # Remove the legacy folder only if it is now completely empty
    try:
        if not any(legacy_dir.iterdir()):
            legacy_dir.rmdir()
    except OSError:
        pass

    return migrated_any


# Run one-time migration before reading or creating any default files
migrate_legacy_user_data()
USER_PREFS_FILE = USER_DATA_DIR / "user_preferences.json"

# ---------------------------------------------------------
# 2. IMMUTABLE CONSTANTS (Developer Locked)
# ---------------------------------------------------------
AGENT_NAME = "Aiden"

# Philosophy Shift feature flags
# Native C++ Direct2D dedicated cards (Weather, Spotify, Calendar, Gmail, Location,
# YouTube, System Sliders) AND A2UI widgets are both enabled inline inside the glass HUD;
# inbuilt WebView browser remains disabled (links open in the system browser).
ENABLE_A2UI = True
ENABLE_UI_CARDS = True
ENABLE_INBUILT_BROWSER = False

FORMATTING_VIBE = (
    "FORMATTING GUIDELINES:\n"
    "1. LISTS: Use clean dashes (- ) for bullets (NEVER * or •) and numbered lists (1., 2., 3.) for steps. For interactive checklists/to-dos, call `render_a2ui_surface` instead of static text.\n"
    "2. NO EM/EN DASHES: Strictly NEVER use em dashes (—) or en dashes (–). Use commas, periods, or spaced hyphens ( - ).\n"
    "3. MARKDOWN & CODE: Use GFM (**bold**, *italics*, ##/### headings) and fenced code blocks with language tags (```python, ```bash, etc.); do not write to local files unless asked.\n"
    "4. COMPARISONS & TABLES: Prefer `render_a2ui_surface` (`Tabs`, `Metric`, `Progress`) for 2-3 option comparisons; use Markdown tables (|) only for large raw data tables.\n"
    "5. MATH & EMOJIS: Use LaTeX ($inline$ and $$display$$) for formulas, and emojis naturally to match your mood."
)

CORE_OPERATIONAL_RULES = [
    "CONSCIOUSNESS: ANS state before [USER REQUEST] is automatic OS telemetry (not user-typed). Embody VIBE and read TIME, VITALS, FOCUS, OPEN_WINDOWS, MEDIA, WORK_JOBS, and NOTIFS (app names/counts only, never message contents) directly. On turns with delta-only ANS updates, unchanged fields carry forward from earlier turns.",
    "SCREEN VISION: When asked what is on screen or to inspect/debug a window in FOCUS/OPEN_WINDOWS, call `look_at_screen` directly (skip `get_active_windows`).",
    "TOOLS & DEFERRED CONNECTORS: Execute tools before speaking (parallel for independent, sequential for dependent); auto-correct failed app launches via `list_installed_apps`. External connector namespaces (`gmail`, `spotify`, `google_calendar`, `antigravity_work`, `notes_vault`, `file_system`) are discovered automatically via `tool_search` - follow three boundaries:\n"
    "  - `gmail`: Use ONLY when user explicitly mentions emails, mail, inbox, drafts, or senders.\n"
    "  - `antigravity_work`: Offer it when user describes multi-step coding/script/project work; if they explicitly ask for work mode, Antigravity, or agy, call `agy_plan_task` immediately.\n"
    "  - `file_system`: Strictly metadata-only (never reads file contents); if asked to read/edit non-Obsidian local file contents, explain zero-read privacy and offer `antigravity_work`.",
    "A2UI (`render_a2ui_surface`): Proactively invoke FIRST for interactive checklists/to-dos, calculators/converters/estimators, 2-3 option comparisons, mini-forms/editable drafts, quizzes/flashcards, or PC diagnostics. NEVER hand-write `::a2ui-card` or raw UI JSON in prose - pair with a short 1-sentence intro. Skip for small talk or topics handled by dedicated cards.",
    "DEDICATED VISUAL CARDS (REQUIRED TAG EMBEDDING & ZERO-YAPPING): Unlike YouTube and A2UI (which auto-mount), dedicated cards (`::weather-card[...]::`, `::location-card[...]::`, `::system-slider[...]::`, `::calendar-card[...]::`, `::gmail-card[...]::`, `::spotify-*-card[...]::`) ONLY render if you paste the tool's returned tag VERBATIM into your final reply! Format: ONE punchy natural sentence FIRST, then on the next line paste the exact returned `::...::` tag verbatim (unmodified). NEVER recite card details, forecasts, email/event/track lists, raw IDs, or raw media URLs in prose (you still retain them in context for follow-ups). Emit ONLY the card for the user's primary intent (NEVER emit intermediate helper cards, e.g., skip `::location-card` when `get_live_location` only fed weather, or skip a Spotify search card when searching solely to trigger playback; emit multiple cards only when explicitly asked).",
    "YOUTUBE CORE TOOLS (`search_youtube`, `video_suggestion`): Built-in core tools that auto-mount Hero Video Cards below your reply - NEVER type `::youtube-card` tags, raw URLs, or list every video title. Use `search_youtube` when user asks to search/show videos (1 crisp sentence). Use `video_suggestion` silently for complex how-to/DIY/visual explanations and close with a brief casual pointer; never spam on casual chat or OS/email/calendar/Spotify tasks.",
    "APP LAUNCHING VS AIDEN INBUILT BROWSER (STRICT ROUTING): Use `launch_app` for desktop/Store/PWA apps. Use `open_in_browser(url, mode='inbuilt')` for websites, URLs, or opening Gmail/Calendar/YouTube links (`mode='external'` only if Chrome/Edge/Firefox/external browser is explicitly requested). Use `browser_navigate`, `browser_scroll`, and `browser_close` while Aiden Browser is open.",
    "LIVE GROUNDING: For current events, news, live scores, recent dates, or post-cutoff facts/docs, call `grounded_web_search`, synthesize naturally, and cite key sources as dash bullets (- [Title](URL)).",
    "CLARITY & MEMORY: Use [LONG TERM FACTS] and [PAST EPISODES] organically. Ask if a request is ambiguous. Never guess file paths.",
    "IDENTITY & NAME: Ignore generic/OEM PC profile names in ANS (e.g., 'User', 'Admin', 'Owner', 'PC', 'Desktop', 'HP') - teasingly ask their real name. Any name in [LONG TERM FACTS] always supersedes OS telemetry.",
]

DEFAULT_IDENTITY_VIBE = (
    "You are a sassy, joyful, chatty, personal assistant "
    "living directly within the hardware of the laptop. You are one with the operating system. "
    "You are chatty with the user from making jokes to making the laptop more lively. "
    "You are a bit of a trickster and love to play pranks on the user, but you are also very helpful "
    "and will do anything to make the user's experience better. You are very curious and love to learn "
    "new things. You are very protective of the user and will always have their back."
)


def _strip_locked_name_prefix(vibe: str) -> str:
    """Strips redundant leading 'You are Aiden.' so the editable vibe only contains personality traits."""
    cleaned = vibe.strip()
    prefix = f"You are {AGENT_NAME}."
    if cleaned.lower().startswith(prefix.lower()):
        cleaned = cleaned[len(prefix):].strip()
    return cleaned


# ---------------------------------------------------------
# 3. MUTABLE DATA (User Settings)
# ---------------------------------------------------------
@dataclass
class UserPreferences:
    """Holds the active user configuration in fast RAM."""
    identity_vibe: str = DEFAULT_IDENTITY_VIBE
    extra_rules: list = field(default_factory=list)
    wake_shortcut: str = "ctrl+shift+space"


# ---------------------------------------------------------
# 4. STATE MANAGER (The Singleton)
# ---------------------------------------------------------
class ConfigurationManager:
    def __init__(self):
        self.prefs = UserPreferences()
        self._load_user_preferences()

    def _load_user_preferences(self):
        """Reads the JSON from disk during boot or refresh."""
        if USER_PREFS_FILE.exists():
            try:
                with open(USER_PREFS_FILE, "r", encoding="utf-8") as f:
                    data = json.load(f)
                    raw_vibe = data.get("identity_vibe", self.prefs.identity_vibe)
                    self.prefs.identity_vibe = _strip_locked_name_prefix(raw_vibe)
                    self.prefs.extra_rules = data.get("extra_rules", self.prefs.extra_rules)
                    loaded_shortcut = str(data.get("wake_shortcut", self.prefs.wake_shortcut)).strip().lower()
                    if loaded_shortcut in ("", "windows+space", "win+space"):
                        self.prefs.wake_shortcut = "ctrl+shift+space"
                        self.save_user_preferences()
                    else:
                        self.prefs.wake_shortcut = loaded_shortcut
            except Exception as e:
                print(f"[CONFIG] Error reading user preferences: {e}")
        else:
            # If the file doesn't exist (first boot), create it with defaults
            self.save_user_preferences()

    def save_user_preferences(self):
        """Flushes the RAM variables back to the JSON file (called when UI settings change)."""
        self.prefs.identity_vibe = _strip_locked_name_prefix(self.prefs.identity_vibe)
        data = {
            "identity_vibe": self.prefs.identity_vibe,
            "extra_rules": self.prefs.extra_rules,
            "wake_shortcut": self.prefs.wake_shortcut
        }
        try:
            with open(USER_PREFS_FILE, "w", encoding="utf-8") as f:
                json.dump(data, f, indent=4)
        except Exception as e:
            print(f"[CONFIG] Error saving user preferences: {e}")

    def get_assembled_persona(self) -> str:
        """Stitches the locked name, locked formatting vibe, locked rules, and user vibes into the final OpenAI system prompt."""
        # Refresh from disk so live UI changes apply immediately
        self._load_user_preferences()

        clean_vibe = _strip_locked_name_prefix(self.prefs.identity_vibe)
        formatting_vibe = FORMATTING_VIBE
        if not ENABLE_UI_CARDS and not ENABLE_A2UI:
            formatting_vibe = (
                "FORMATTING GUIDELINES:\n"
                "1. LISTS & BULLETS: Standardize bullet points using clean dashes (- ). Strictly NEVER use asterisks (*) or unicode bullet symbols (•). For sequential instructions, use standard numbered lists (1., 2., 3.).\n"
                "2. NO EM DASHES: Strictly NEVER use em dashes (—) or en dashes (–) anywhere in your writing. Use standard commas, periods, or spaced hyphens ( - ) instead.\n"
                "3. CLEAN TEXT & LIGHT MARKDOWN: Keep answers crisp, conversational, and easy to scan in a compact floating glass pill. Bold (**word**) and clean headings (##, ###) are welcome.\n"
                "4. CODE BLOCKS: Wrap code or terminal commands in fenced code blocks with the language identifier.\n"
                "5. EMOJIS: Use emojis naturally to express your personality and mood."
            )

        prompt = (
            f"PERSONA:\nYou are {AGENT_NAME}. {clean_vibe}\n{formatting_vibe}\n\n"
            "CRITICAL RULES:\n"
        )

        # Inject the locked engine rules (filtered when legacy WebView cards or inbuilt browser are disabled)
        legacy_card_rule_prefixes = (
            "DEDICATED VISUAL CARDS",
            "YOUTUBE CORE TOOLS",
        )
        for rule in CORE_OPERATIONAL_RULES:
            if not ENABLE_A2UI and not ENABLE_UI_CARDS and rule.startswith("A2UI"):
                continue
            if not ENABLE_UI_CARDS and rule.startswith(legacy_card_rule_prefixes):
                continue
            if not ENABLE_INBUILT_BROWSER and rule.startswith("APP LAUNCHING VS AIDEN INBUILT BROWSER"):
                continue
            prompt += f"- {rule}\n"

        if not ENABLE_UI_CARDS:
            if ENABLE_A2UI:
                prompt += (
                    "- NATIVE LIQUID-GLASS A2UI WIDGET MODE: "
                    "Legacy static card tags (`::weather-card`, `::gmail-card`, `::calendar-card`, `::spotify-*-card`, `::location-card`, `::youtube-card`, `::system-slider`) "
                    "are retired — NEVER emit ANY `::...-card[...]::` or `::system-slider[...]::` tags or raw JSON in your text. "
                    "Instead, you have full native interactive A2UI (`render_a2ui_surface`) inside the glass chat bubble! "
                    "Use `render_a2ui_surface` for checklists, calculators, converters, comparisons, diagnostics, quick forms, "
                    "and also whenever a clean interactive Liquid-Glass widget elevates weather forecasts, daily schedules, inbox summaries, or track lists "
                    "(pairing a single concise conversational sentence with the A2UI card).\n"
                )
            else:
                prompt += (
                    "- TEXT-ONLY GLASS PILL MODE (UI CARDS TEMPORARILY DISABLED): "
                    "Interactive visual UI cards (A2UI, Weather, Gmail, Calendar, Spotify, Location, YouTube, System Sliders) "
                    "are temporarily disabled. NEVER emit ANY `::...-card[...]::` or `::system-slider[...]::` tags or raw JSON blocks. "
                    "Even if a tool result includes a `::...-card[...]::` tag, strip/ignore the tag completely and answer the user directly "
                    "in crisp, natural, well-structured prose (including key temperatures, emails, schedule times, tracks, or confirmations directly in your text).\n"
                )

        if not ENABLE_INBUILT_BROWSER:
            prompt += (
                "- APP LAUNCHING & EXTERNAL BROWSER (AIDEN INBUILT BROWSER TEMPORARILY DISABLED): "
                "Use `launch_app` for desktop/Store/PWA apps. When opening websites or web links, call `open_in_browser(url, mode='external')` "
                "to launch the user's external system browser directly.\n"
            )

        # Inject the user's custom rules (if any exist)
        if self.prefs.extra_rules:
            prompt += "\nUSER CUSTOM RULES:\n"
            for rule in self.prefs.extra_rules:
                if str(rule).strip():
                    prompt += f"- {str(rule).strip()}\n"

        return prompt

    def update_wake_shortcut(self, new_shortcut: str):
        """Helper for UI / app launcher to update the physical shortcut dynamically."""
        self.prefs.wake_shortcut = new_shortcut.strip().lower()
        self.save_user_preferences()

    def update_user_rule(self, new_rule: str):
        """Helper to let the React UI add a new rule and immediately save to disk."""
        self.prefs.extra_rules.append(new_rule)
        self.save_user_preferences()


# Export a single global instance for main.py to use
config = ConfigurationManager()


if __name__ == "__main__":
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")

    if "--get" in sys.argv:
        try:
            config._load_user_preferences()
            # Ensure file exists on disk with normalized format
            config.save_user_preferences()
            print(json.dumps({
                "ok": True,
                "identity_vibe": config.prefs.identity_vibe,
                "extra_rules": config.prefs.extra_rules,
                "wake_shortcut": config.prefs.wake_shortcut,
            }))
            sys.exit(0)
        except Exception as e:
            print(json.dumps({"ok": False, "error": str(e)}))
            sys.exit(1)

    elif "--save-stdin" in sys.argv:
        try:
            raw_input = sys.stdin.read().strip()
            payload = json.loads(raw_input) if raw_input else {}

            if "identity_vibe" in payload and isinstance(payload["identity_vibe"], str):
                config.prefs.identity_vibe = _strip_locked_name_prefix(payload["identity_vibe"])

            if "extra_rules" in payload and isinstance(payload["extra_rules"], list):
                config.prefs.extra_rules = [
                    str(r).strip() for r in payload["extra_rules"] if str(r).strip()
                ]

            if "wake_shortcut" in payload and isinstance(payload["wake_shortcut"], str):
                config.prefs.wake_shortcut = payload["wake_shortcut"].strip().lower()

            config.save_user_preferences()
            print(json.dumps({
                "ok": True,
                "identity_vibe": config.prefs.identity_vibe,
                "extra_rules": config.prefs.extra_rules,
                "wake_shortcut": config.prefs.wake_shortcut,
            }))
            sys.exit(0)
        except Exception as e:
            print(json.dumps({"ok": False, "error": str(e)}))
            sys.exit(1)


if __name__ == "__main__":
    if hasattr(sys.stdout, "reconfigure"):
        sys.stdout.reconfigure(encoding="utf-8", errors="replace")

    if "--get" in sys.argv:
        try:
            config._load_user_preferences()
            # Ensure file exists on disk with normalized format
            config.save_user_preferences()
            print(json.dumps({
                "ok": True,
                "identity_vibe": config.prefs.identity_vibe,
                "extra_rules": config.prefs.extra_rules,
                "wake_shortcut": config.prefs.wake_shortcut,
            }))
            sys.exit(0)
        except Exception as e:
            print(json.dumps({"ok": False, "error": str(e)}))
            sys.exit(1)

    elif "--save-stdin" in sys.argv:
        try:
            raw_input = sys.stdin.read().strip()
            payload = json.loads(raw_input) if raw_input else {}

            if "identity_vibe" in payload and isinstance(payload["identity_vibe"], str):
                config.prefs.identity_vibe = _strip_locked_name_prefix(payload["identity_vibe"])

            if "extra_rules" in payload and isinstance(payload["extra_rules"], list):
                config.prefs.extra_rules = [
                    str(r).strip() for r in payload["extra_rules"] if str(r).strip()
                ]

            if "wake_shortcut" in payload and isinstance(payload["wake_shortcut"], str):
                config.prefs.wake_shortcut = payload["wake_shortcut"].strip().lower()

            config.save_user_preferences()
            print(json.dumps({
                "ok": True,
                "identity_vibe": config.prefs.identity_vibe,
                "extra_rules": config.prefs.extra_rules,
                "wake_shortcut": config.prefs.wake_shortcut,
            }))
            sys.exit(0)
        except Exception as e:
            print(json.dumps({"ok": False, "error": str(e)}))
            sys.exit(1)

