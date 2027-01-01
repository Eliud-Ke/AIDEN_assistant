# AIDEN Frontend (Tauri v2 Control Launcher & Rust Supervisor)

This directory contains AIDEN's **Tauri v2 + Rust** desktop shell and **React 19 + TypeScript** Control Launcher (`880×580` Settings, Authentication, Integrations, and Memory Manager window).

- The floating Liquid Glass HUD (`aiden-hud.exe`) lives separately in [`../native_ui/`](../native_ui/) (Native C++17 Direct3D 11 / Direct2D).
- The Python AI engine (`main.py` / `live-main.py`) lives in [`../backend/`](../backend/).

## Quick Dev Run

```powershell
npm install
npm run tauri dev
```
