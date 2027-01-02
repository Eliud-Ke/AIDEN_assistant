<div align="center">

# AIDEN Assistant

**A fast, zero-idle-overhead, shortcut-summoned Windows desktop agent powered by a Native C++17 Direct3D 11 Liquid Glass HUD, real-time Gemini Live voice + always-on 1080p screen vision, a Persistent WebSocket OpenAI brain, native Direct2D interactive cards & A2UI surfaces, privacy-first local file hunting, and background Antigravity Work delegation.**

Built with **C++17 + Direct3D 11 / Direct2D**, **Tauri v2 + Rust**, **React 19 + TypeScript**, and an autonomous **Python 3.12+ AI engine**.

[![Latest Release](https://img.shields.io/github/v/release/Eliud-Ke/AIDEN_assistant?style=flat-square&color=258292&label=Release)](https://github.com/Eliud-Ke/AIDEN_assistant/releases/latest)
[![Platform](https://img.shields.io/badge/Platform-Windows%2010%20%2F%2011%20(x64)-0078D6?style=flat-square&logo=windows)](https://github.com/Eliud-Ke/AIDEN_assistant/releases/latest)
[![Native HUD](https://img.shields.io/badge/HUD-C%2B%2B17%20Direct3D%2011%20%2F%20D2D-00599C?style=flat-square&logo=cplusplus&logoColor=fff)](native_ui/)
[![Tauri v2](https://img.shields.io/badge/Launcher-Tauri%20v2%20%2B%20Rust-FFC131?style=flat-square&logo=tauri&logoColor=111)](https://v2.tauri.app/)
[![Python 3.12+](https://img.shields.io/badge/Engine-Python%203.12%2B-3776AB?style=flat-square&logo=python&logoColor=fff)](https://www.python.org/)
[![License: MIT](https://img.shields.io/badge/License-MIT-green?style=flat-square)](LICENSE)

[**Download Latest Installer (.exe)**](https://github.com/Eliud-Ke/AIDEN_assistant/releases/latest) · [**Shortcuts**](#-usage--keyboard-shortcuts) · [**Architecture**](#-system-architecture) · [**Build from Source**](#-developer-setup)

<br />

<img src="docs/media/01-hero-liquid-glass.gif" alt="AIDEN Native C++ Direct3D Liquid Glass HUD, Streaming Reply & Animated Weather Card" width="860" />

</div>

---

## ⚡ Quick Install (Windows 10 / 11)

No build tools required for end users:

1. Download the latest **`AIDEN Assistant_<version>_x64-setup.exe`** from [**GitHub Releases**](https://github.com/Eliud-Ke/AIDEN_assistant/releases/latest).
2. Run the per-user installer and launch **AIDEN Assistant** — the bundled Python AI engine (`aiden-engine.exe`) and native C++ Direct3D HUD (`aiden-hud.exe`) boot automatically in the background.
3. Open **Authentication** in the Launcher and add your **OpenAI API Key** (encrypted in **Windows Credential Manager**, never stored in plaintext).
4. *(Optional)* Add your **Gemini API Key** in **Authentication** to unlock **Gemini Live Mode v2** (real-time audio-to-audio voice + always-on 1080p screen vision).
5. *(Optional)* Connect **Gmail**, **Google Calendar**, and **Spotify** (OAuth 2.0 PKCE — no client secret required) inside **Integrations**.
6. *(Optional)* Install Google **Antigravity CLI (`agy.exe`)** to unlock headless background **Antigravity Work** delegation.

---

## ✨ What AIDEN Actually Does

### 🪟 Native C++17 Direct3D 11 / Direct2D Liquid Glass HUD (`native_ui/aiden-hud.exe`)
Summoned instantly via **`Alt + Space`** (native Win32 `WH_KEYBOARD_LL` hook that leaves solo `Alt` and every other `Alt + *` system shortcut untouched) or **`Ctrl + Shift + Space`**:
* **Zero WebView2 Overhead for the Floating Pill**: Rendered natively in C++17 with Direct3D 11, Direct2D, DirectWrite, and DirectComposition — eliminating Chromium RAM footprint and compositor-vs-DWM blur desync.
* **Apple Liquid Glass Visuals**: 3-level **Dual-Kawase** backdrop blur pyramid, direct sub-rect DXGI dirty-rect desktop capture, glossy obsidian vignette, top-down blur-to-sharp curtain reveal, balanced `480px` response / `428px` input widths, and spring-driven **Liquid Squash** minimize animations.
* **Adaptive 3-Tier Frame Pacing & Zero-Idle CPU**: Runs 60 Hz motion bursts during springs/streaming and parks cleanly when asleep or hidden (**0 visible overlay windows**, **0 ANS polling wakeups/sec**).
* **Two-Mode Dismissal, Tray Activity Badge & Clickable Windows Toasts**:
  * **Soft-Hide (`Esc`, `Ctrl + M`, or minimize button)**: Squashes and hides the HUD while keeping your session awake and any background Antigravity or File Agent jobs running. Windows pops a clickable **native Toast notification** (`toast_notify.rs`) the moment a reply or background job finishes.
  * **Full Sleep (`Alt + Space` while visible, or `×`)**: Triggers background memory consolidation, cancels active jobs, clears session working memory, closes the OpenAI WebSocket, and parks ANS at **0 wakeups/sec**.
  * **Live System Tray Badge**: Displays an emerald working indicator and **`● AIDEN is working — <task>`** status while streaming or running background jobs.

### 🎙️ Gemini Live Mode v2 (Real-Time Voice + Always-On 1080p Screen Vision)
Flip the **Live / Keyboard toggle** right inside the HUD to talk naturally with AIDEN hands-free:
* **Isolated Warm Sidecar (`backend/live-main.py`)**: Runs in its own OS process and Python GIL communicating over pure NDJSON IPC so heavy PC tools or OpenAI streams can never stutter PortAudio or real-time voice audio.
* **Always-On 1080p Screen Vision (`live_screen.py`)**: Streams continuous 1080p desktop context directly to Gemini Live so AIDEN answers visual questions about code, tracebacks, designs, and apps instantly without taking separate screenshots.
* **Volumetric HLSL Audio Glow**: The command bar melts into a full-bottom Liquid Glass Gemini Live glow rendered via custom Direct3D HLSL shaders reacting smoothly to both user and AI audio RMS.
* **Resilient Voice Sessions & Single-Task Delegation**: Includes session resumption, context compression, echo guard, non-blocking live ANS consciousness lookup, and clean single-task delegation (`delegate_task`, `check_task_progress`, `stop_task`) to AIDEN's main PC agent.

<div align="center">
  <img src="docs/media/02-gemini-live-glow.gif" alt="AIDEN Gemini Live Mode v2 — Volumetric HLSL Audio-Reactive Bottom Glow" width="860" />
</div>

### 🚀 High-Efficiency OpenAI Brain & Prompt-Cache Architecture
Engineered for sub-second responsiveness and minimal token burn across long desktop sessions:
* **Persistent OpenAI WebSocket (`OpenAIWebSocketSession`)**: Opens on Wake and closes cleanly on Sleep (with automatic HTTP+SSE fallback), eliminating per-turn TCP/TLS handshakes.
* **3 Explicit KV-Cache Breakpoints + Smart Wake Prewarm Gate**:
  * Separates `base_persona` → `[LONG TERM FACTS]` → `[PAST EPISODES]` with explicit OpenAI prompt-cache breakpoints, sustaining **`~96–99%` cache hits** across active turns and **`~82–87%`** even after sleep updates both facts and episodes.
  * Pre-warms the KV cache in the background on Wake *only* when cold, near the 30-minute TTL (`>25m` idle), or when the developer prompt hash changes — skipping redundant wakes at **0 tokens**.
* **Server-Side `tool_search` & Deferred Connector Namespaces (`connectors.py`)**: Keeps the `tools` payload 100% immutable across every turn (zero mid-session cache invalidation and zero `connect_service` hops) while preserving custom per-connector HUD status icons.
* **Hybrid Model Routing & Billing Telemetry**: Runs Main Brain on **`gpt-5.6-luna`** (with server-side context compaction at 16k tokens and preserved in-session vision screenshots) while routing fast grounded web search (`effort="none"/"low"`, `verbosity="low"`), parallel File Swarm nodes, and `service_tier="flex"` background sleep memory consolidation to **`gpt-6-luna`**, logging exact token counts and live `billing.payer` (`FREE (OPENAI)` vs `PAID (DEVELOPER)`).

### 🧩 Native Direct2D Interactive Cards & A2UI Express DSL
AIDEN pairs concise natural replies with rich native Direct2D cards rendered inside the glass HUD via a zero-output-token **side-channel RAM queue (`card_queue.py`)** — the model never wastes tokens printing raw card tags or JSON:
* **A2UI Express DSL (`tools_a2ui.py` + `a2ui_renderer.cpp`)**: Zero-`eval` reactive UI engine supporting live checkable lists, 60fps sliders/calculators, `Tabs` comparisons, `ChoiceChips`, `TextField` with clipboard support, `visibleWhen`, `if()` formulas, local `reset`/`set`, and interactive Antigravity Plan Gate cards.
* **Redesigned Native Glass Cards (`cards_renderer.cpp`)**:
  * **Weather** — Live conditions, hourly/daily forecasts, and dynamic visuals.
  * **Live Location** — Current location details and quick map links.
  * **Google Calendar** — Clean timeline agenda pill, quick scheduling, updates, cancellation, and pre-flight conflict detection.
  * **Gmail** — Spacious unread inbox & search cards backed by a warm persistent IMAP session (`~350–730ms`), plus reading, drafting, sending, replying, and archiving.
  * **Spotify (OAuth PKCE)** — Dedicated Tracks, Artist, Albums, Public Playlists, and Personal Library Playlists cards with direct playback, shuffle/repeat, and Liked Songs control.
  * **YouTube** — Zero-config Hero Video Card carousel (`search_youtube`) and quiet walkthrough suggestions (`video_suggestion`) opening cleanly in your system browser.
  * **Hardware Glass Sliders** — Interactive volume and display brightness controls right inside the HUD.
  * **Rich Markdown (`markdown_renderer.cpp`)** — Native DirectWrite GFM headings, lists, bold/italic styling, code blocks, and clickable links.

<div align="center">
  <img src="docs/media/03-a2ui-interactive-checklist.gif" alt="AIDEN Native Direct2D A2UI Interactive Checklist inside Frosted Liquid Glass" width="860" />
</div>

### ⚙️ Antigravity Work Mode (Headless CLI Agent Delegation)
For multi-step coding, refactoring, scripting, or deep workspace tasks, AIDEN delegates asynchronously to Google **Antigravity CLI (`agy.exe`)** without blocking chat:
* **Human-in-the-Loop Plan Gate (`agy_plan_task` / `agy_revise_plan`)**: Inspects your workspace read-only first, summarizes the plan and affected paths, and waits for your explicit approval before editing files.
* **Persistent Worker & Native HUD Card**: Executes approved plans asynchronously using a persistent `gemini-helium-low` worker with live step progress, a warm HUD chip, direct process-tree cancel, and collision-safe **Turn-Barrier Mailbox** completion notifications.
* **Process Hygiene (`JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE`)**: Tauri binds `aiden-hud.exe`, `aiden-engine.exe`, and any spawned workers to a Windows Job Object so exiting AIDEN leaves zero orphaned processes.

### 🗂️ AI File Agent (`file_system` — Zero-Read Privacy Connector)
Finds, inspects, organizes, and cleans local files **without ever opening or reading file contents**:
* **Tier 1 Instant Index (`file_search`)**: Queries local **Everything (`es.exe`)** in milliseconds.
* **Tier 2 Async Parallel Hive-Mind Swarm (`file_agent.py`)**: Dispatches parallel metadata-only directory scouts when Tier 1 misses, reporting results via the Turn-Barrier Mailbox to finish any chained move/copy/open action.
* **Safe Native Win32 Operations**: Reveals items directly in File Explorer (`SHOpenFolderAndSelectItems`), resolves shorthand folders (`Desktop`, `Downloads`, `Documents`, etc.), copies with 2 GB guardrails, and deletes strictly to the Windows **Recycle Bin** (`SHFileOperationW`).

### 🎛️ Control Launcher, Unified Data & Rotating Logs
* **Dual-Theme Control Launcher (`880×580` React 19 + Tauri v2)**: Instant circular-wipe theme switching (**Dark Velvet** ↔ **Warm Biscuit Cream**), Authentication (OpenAI + Gemini keys), Integrations (Gmail, Calendar, Spotify PKCE), Visual Long-Term Memory Manager, and Personality/Rules editor.
* **Unified User Data & Rotating Logs (`%LOCALAPPDATA%\AIDEN\`)**:
  * `data/` — `memory.json`, `episodic_memory.json`, `user_preferences.json`, `file_landmarks.json`
  * `cache/` & `webview/` — Icon caches & Launcher WebView2 storage
  * `logs/` — Automatic rotating logs (**5 MB × 3 backups**) for both **`aiden_backend.log`** and **`aiden_live.log`** whenever the app runs:
    ```powershell
    Get-Content "$env:LOCALAPPDATA\AIDEN\logs\aiden_backend.log" -Wait -Tail 50
    Get-Content "$env:LOCALAPPDATA\AIDEN\logs\aiden_live.log" -Wait -Tail 50
    ```

<div align="center">
  <img src="docs/media/05-control-launcher.gif" alt="AIDEN Control Launcher — System, Connections, Behavior, Memory & Dark/Cream Circular-Wipe Theme Switch" width="860" />
</div>

---

## 🔌 Core Tools & Deferred Connector Namespaces

| Category | Loading Mode | Capabilities |
| :--- | :---: | :--- |
| **Core OS & Media** | Eager | App launching (`launch_app`, `list_installed_apps`), window inspection & closing, Windows Settings deep-links, Recycle Bin, volume & brightness sliders, universal media playback, power controls, external browser links, Bible passages |
| **Vision, Web & Weather** | Eager | Screen Vision (`look_at_screen`: whole screen / active / background window, kept in wake working memory), Live Grounded Web Search (`gpt-6-luna`), Weather Forecast, Live Location |
| **YouTube & A2UI** | Eager | Zero-config YouTube search & walkthrough cards (`search_youtube`, `video_suggestion`), Native Direct2D **A2UI Express DSL** (`render_a2ui_surface`) |
| **Gmail** | Deferred (`tool_search`) | Persistent warm IMAP + SMTP: unread inbox, fast search, read, draft, send, reply, mark read, archive |
| **Google Calendar** | Deferred (`tool_search`) | OAuth 2.0: daily/weekly agenda, availability & conflict checks, event create/update/cancel |
| **Spotify** | Deferred (`tool_search`) | OAuth 2.0 PKCE: search tracks/artists/albums/playlists, personal library playlists, playback, shuffle/repeat, like/unlike, device checks |
| **Notes Vault (Obsidian)** | Deferred (`tool_search`) | Auto-discover vaults, folder scan, full-text search, read/create/edit Markdown notes, `obsidian://` deep-links, `[[wikilink]]` graph |
| **Antigravity Work** | Deferred (`tool_search`) | Headless `agy.exe` Plan Gate (`agy_plan_task` / `agy_revise_plan`), async Turbo execution (`agy_execute_task`), status checks, process-tree cancel |
| **AI File Agent** | Deferred (`tool_search`) | Zero-read privacy (`file_system`): Everything (`es.exe`) search, async Hive-Mind Swarm (`file_agent_search`), directory listing, create/move/copy, Explorer reveal, Recycle-Bin trash |

<div align="center">
  <img src="docs/media/04-calendar-scheduling.gif" alt="AIDEN Deferred Google Calendar Connector — Conflict Checking & Native Direct2D Event Card" width="860" />
</div>

---

## 🏛️ System Architecture

```mermaid
flowchart TD
    subgraph NativeHUD ["Native C++17 Direct3D 11 / Direct2D HUD (native_ui/aiden-hud.exe)"]
        Pill["Liquid Glass Pill (Dual-Kawase Blur + DXGI Capture)"]
        LiveGlow["Volumetric HLSL Gemini Live Audio Glow"]
        Cards["Native Direct2D Cards & A2UI Express DSL Renderer"]
    end

    subgraph TauriShell ["Tauri v2 + Rust Supervisor & Launcher (frontend/src-tauri)"]
        Launcher["Control Launcher & Settings Hub (React 19, 880x580)"]
        ProcMgr["Process Supervisor, Windows Job Object & Tray Badge (lib.rs)"]
        WinHook["Win32 Low-Level Alt+Space & Esc Hook (win_hotkey.rs)"]
        ToastMod["WinRT Clickable Windows Toasts (toast_notify.rs)"]
    end

    subgraph PythonEngine ["AIDEN AI Engine (Python 3.12+ / aiden-engine.exe)"]
        WSServer["Async WebSocket Server & Turn-Barrier Mailbox (Port 8765)"]
        ANS["Event-Gated Delta ANS Telemetry (ans.py)"]
        Brain["OpenAI Persistent WS Brain (gpt-5.6-luna + 3-BP KV Cache)"]
        CardQ["Side-Channel Card RAM Queue (card_queue.py)"]
        Tools["Core Tools + Deferred Namespaces (tool_search)"]
        Helpers["gpt-6-luna Helpers (Web Search, File Swarm, Flex Librarian)"]
        LiveWorker["Isolated Gemini Live v2 Sidecar (live-main.py + 1080p Vision)"]
        Logger["Rotating File Logger (%LOCALAPPDATA%\\AIDEN\\logs\\)"]
    end

    NativeHUD <--> |WebSocket Stream & Native Card Events| WSServer
    Launcher <--> |Tauri IPC| ProcMgr
    WinHook --> |Wake / Soft-Hide / Sleep| ProcMgr
    ProcMgr --> |Supervise & Kill-on-Close Job| NativeHUD
    ProcMgr --> |Supervise & Kill-on-Close Job| PythonEngine
    ProcMgr --> ToastMod
    WSServer <--> |NDJSON IPC| LiveWorker
    LiveWorker --> |Audio RMS & Live Status| NativeHUD
    ANS --> Brain
    Brain --> Tools
    Brain --> Helpers
    Tools --> CardQ
    CardQ --> WSServer
    PythonEngine --> Logger
```

---

## 📁 Repository Structure

```text
AIDEN_assistant/
├── backend/
│   ├── main.py                   # Master Sleep <-> Awake loop, Persistent OpenAI WS, 3-BP KV cache
│   ├── server.py                 # Async WebSocket server (port 8765), Turn-Barrier Mailbox, Live proxy
│   ├── live-main.py              # Isolated Gemini Live v2 sidecar (audio-to-audio + 1080p vision)
│   ├── live_screen.py            # Continuous 1080p screen frame capture for Gemini Live
│   ├── ans.py                    # Event-gated delta Autonomic Nervous System (0 wakeups asleep)
│   ├── app_logger.py             # Rotating stdout/stderr file logger (%LOCALAPPDATA%\AIDEN\logs\)
│   ├── card_queue.py             # Per-turn side-channel RAM queue for native Direct2D HUD cards
│   ├── core_schema.py            # Eager core OpenAI Responses API tool schemas
│   ├── connectors.py             # Immutable deferred connector namespaces (server-side tool_search)
│   ├── tool_registry.py          # Unified tool dispatch map
│   ├── tools_system.py           # OS controls, look_at_screen, gpt-6-luna web search, weather, media
│   ├── tools_browser.py          # External browser URL launching
│   ├── tools_gmail.py            # Persistent warm IMAP/SMTP Gmail tools
│   ├── tools_calendar.py         # Google Calendar OAuth & conflict-aware scheduling tools
│   ├── tools_spotify.py          # Spotify PKCE search, library & playback tools
│   ├── tools_obsidian.py         # Obsidian vault discovery, search, CRUD & wikilink graph
│   ├── tools_files.py            # Zero-read local file search, Explorer reveal, move/copy & Recycle Bin
│   ├── file_agent.py             # Tier 2 async parallel Hive-Mind File Explorer swarm (gpt-6-luna)
│   ├── tools_youtube.py          # Zero-config YouTube search & silent walkthrough cards
│   ├── tools_a2ui.py             # A2UI Express DSL compiler, validator & surface queue
│   ├── tools_antigravity.py      # Headless agy.exe Plan Gate & persistent worker delegation
│   ├── memory_manager.py         # Semantic facts & episodic ledger (gpt-6-luna flex Responses API)
│   ├── configuration.py          # Persona, rules, preferences & unified %LOCALAPPDATA%\AIDEN paths
│   ├── auth_manager.py           # Windows Credential Manager encryption (OpenAI, Gemini, OAuth)
│   ├── status_tags.py            # Organic per-tool HUD status phrasing
│   ├── app_registry.py           # Installed desktop/Store/PWA app discovery
│   ├── shortcut_detector.py      # Configurable wake/sleep shortcut listener (Ctrl+Shift+Space)
│   └── requirements.txt          # Python dependencies (openai==3.76.1, google-genai, etc.)
├── native_ui/
│   ├── CMakeLists.txt            # C++17 Direct3D 11 / Direct2D / DirectComposition build config
│   └── src/
│       ├── main.cpp              # Win32 HUD loop, adaptive 3-tier frame pacing & Liquid Squash
│       ├── pill_renderer.cpp     # Dual-Kawase blur, obsidian vignette, volumetric Live glow
│       ├── cards_renderer.cpp    # Native Direct2D Weather, Gmail, Calendar, Spotify, YouTube, Sliders
│       ├── a2ui_renderer.cpp     # Native Direct2D A2UI Express DSL interactive renderer
│       ├── markdown_renderer.cpp # DirectWrite GFM markdown & code block renderer
│       ├── desktop_capture.cpp   # Direct sub-rect DXGI dirty-rect desktop capture
│       ├── glass_shaders.h       # HLSL shaders (Dual-Kawase blur, curtain reveal, Gemini glow)
│       ├── ws_client.cpp         # Native WinHTTP WebSocket client to backend port 8765
│       └── icon_cache.cpp / image_loader.cpp  # Async WIC texture & icon loader
├── frontend/
│   ├── src/
│   │   ├── App.tsx               # Control Launcher (Auth, Integrations, Memory, Preferences)
│   │   ├── components/launcher/  # AmbientDotsCanvas, BrandIcons, MiniAidenCube
│   │   └── main.tsx              # Launcher entrypoint
│   └── src-tauri/
│       ├── src/
│       │   ├── lib.rs            # Tauri IPC, Job Object supervisor, HUD/backend boot & Tray badge
│       │   ├── native_window.rs  # Native window chrome helpers
│       │   ├── toast_notify.rs   # WinRT clickable Windows Toast notifications
│       │   └── win_hotkey.rs     # Native Win32 WH_KEYBOARD_LL hook (Alt + Space & Esc)
│       ├── nsis/                 # Branded per-user NSIS installer script & assets
│       ├── Cargo.toml            # Rust dependencies
│       └── tauri.conf.json       # Launcher config & 3-runtime resource bundling
└── README.md
```

---

## 🎮 Usage & Keyboard Shortcuts

| Action | Trigger | Behavior |
| :--- | :--- | :--- |
| **Wake / Restore / Sleep** | **`Alt + Space`** or `Ctrl + Shift + Space` | Blooms the Native Liquid Glass HUD when asleep or soft-hidden; when visible, triggers **Full Sleep** (consolidates memory, cancels active tasks & clears session) |
| **Send Prompt** | `Enter` | Sends your message to AIDEN |
| **Insert Newline** | `Shift + Enter` | Inserts a newline in a multi-line prompt |
| **Live Voice & 1080p Vision** | Live / Keyboard toggle button in HUD | Switches seamlessly into real-time Gemini Live voice + screen vision (or back to keyboard chat) |
| **Standby (Soft-Hide)** | `Esc` (works even unfocused), `Ctrl + M`, or minimize | Liquid-squashes and hides the HUD while keeping AIDEN awake, session intact, and background tasks running (clickable Windows Toast notifies on completion) |
| **Close / Full Sleep** | `×` (or `Alt + Space` while visible) | Triggers background sleep consolidation, closes OpenAI WS, clears session, and parks AIDEN at 0 wakeups/sec |
| **Open Launcher** | Left-click System Tray icon | Opens Authentication, Integrations, Preferences, and Memory Manager |
| **Tray Status / Engine Controls** | Right-click System Tray icon | Shows **`● AIDEN is working`** (click to restore HUD), **Open Launcher**, **Boot up**, **Restart**, **Shutdown**, or **Exit** |

---

## 🪟 Tiling Window Managers (GlazeWM Setup)

If you use [GlazeWM](https://github.com/glzr-io/glazewm), add an ignore rule in `~/.glzr/glazewm/config.yaml` so GlazeWM never tiles AIDEN's Launcher or Native Direct3D HUD (`aiden-hud`):

```yaml
window_rules:
  - commands: ["ignore"]
    match:
      - window_process: { equals: "AIDEN Assistant" }
      - window_process: { equals: "aiden-hud" }
      - window_process: { equals: "frontend" }
        window_title: { regex: "(?i)^AIDEN" }
      - window_title: { regex: "(?i)^AIDEN" }
```

Reload with `Alt + Shift + R` or `glazewm command wm-reload-config`.

---

## 🛠️ Developer Setup

### Prerequisites
* **OS**: Windows 10 / 11 (64-bit)
* **Python**: `3.12+` (with `venv` & `pip`)
* **CMake**: `3.20+` and **Visual Studio C++ Build Tools (MSVC)** (required for `native_ui/aiden-hud.exe` and Rust)
* **Node.js**: `v20+` and `npm`
* **Rust**: `1.85+` (Rust Edition 2024) via [rustup.rs](https://rustup.rs/)
* **Optional**: Google **Antigravity CLI (`agy.exe`)** for background Work Mode delegation

### 1. Set Up the Python AI Engine
```powershell
git clone https://github.com/Eliud-Ke/AIDEN_assistant.git
cd AIDEN_assistant/backend
python -m venv venv
.\venv\Scripts\activate
pip install -r requirements.txt
cd ..
```

### 2. Compile the Native C++17 Direct3D HUD
```powershell
cmake -S native_ui -B native_ui/build
cmake --build native_ui/build --config Release
```

### 3. Install Frontend & Run Dev Mode
```powershell
cd frontend
npm install
npm run tauri dev
```

This starts Vite (`http://localhost:1420/`), compiles the Rust/Tauri supervisor, auto-boots `backend/main.py` on WebSocket port `8765`, launches `native_ui/build/Release/aiden-hud.exe`, and opens the Control Launcher.

### 4. Production Installer Build
Packaging the standalone NSIS `.exe` requires compiling all three runtimes in order:
1. PyInstaller (`backend/aiden-engine.spec` → `backend/dist/aiden-engine/aiden-engine.exe`)
2. CMake Release (`native_ui/` → `native_ui/build/Release/aiden-hud.exe`)
3. Tauri Build (`cd frontend && npm run tauri build` → `AIDEN Assistant_<version>_x64-setup.exe`)

---

## 🛡️ License

This project is licensed under the **MIT License** — see the [LICENSE](LICENSE) file for details.
