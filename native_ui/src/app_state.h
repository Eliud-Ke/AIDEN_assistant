#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <vector>

// Custom Win32 messages for IPC with Tauri Launcher and internal worker threads
constexpr UINT WM_AIDEN_TOGGLE = WM_APP + 101;      // Alt+Space wake/sleep toggle
constexpr UINT WM_AIDEN_HIDE = WM_APP + 102;        // Esc standby / hide
constexpr UINT WM_AIDEN_SHOW = WM_APP + 103;        // Explicit wake / restore
constexpr UINT WM_AIDEN_CAPTURE_FX = WM_APP + 104;  // Standalone screenshot arch wave FX
constexpr UINT WM_AIDEN_WS_EVENT = WM_APP + 110;    // WebSocket message arrived on worker thread
constexpr UINT WM_AIDEN_SHUTDOWN = WM_APP + 111;    // Clean shutdown from Launcher
constexpr UINT WM_AIDEN_TOAST_CB = WM_APP + 112;    // Native Windows toast click/dismiss callback
constexpr UINT WM_AIDEN_IMAGE_READY = WM_APP + 113; // Background async image decoded & ready for upload
constexpr UINT WM_AIDEN_SET_CAPTURE = WM_APP + 114; // wParam: 1 = allow screen capture (recording mode), 0 = exclude (default)

// Window class and title for cross-process lookup from Tauri Launcher
constexpr const wchar_t* AIDEN_HUD_WINDOW_CLASS = L"AidenGlassHudWindowClass";
constexpr const wchar_t* AIDEN_HUD_WINDOW_TITLE = L"AIDEN Glass HUD";

enum class PillPhase {
    Hidden,
    Input,
    Thinking,
    Responding
};

struct SpringFloat {
    float value = 0.0f;
    float target = 0.0f;
    float velocity = 0.0f;

    void snap(float v) {
        value = v;
        target = v;
        velocity = 0.0f;
    }

    bool isSettled() const {
        return std::fabs(target - value) < 0.05f && std::fabs(velocity) < 0.1f;
    }

    // Critically/slightly underdamped spring integrator
    bool step(float dt, float stiffness = 320.0f, float damping = 28.0f) {
        dt = std::clamp(dt, 0.0005f, 0.033f);
        float force = (target - value) * stiffness;
        velocity += force * dt;
        velocity *= std::exp(-damping * dt);
        value += velocity * dt;

        if (std::fabs(target - value) < 0.05f && std::fabs(velocity) < 0.1f) {
            value = target;
            velocity = 0.0f;
            return false;
        }
        return true;
    }
};

struct WsIncomingEvent {
    std::string type;
    std::string text;       // fullContent, tag, message, etc.
    std::string connector;  // optional connector key
    std::string surfaceJson;// raw JSON object for a2ui_surface
    std::string cardType;   // dedicated native card type for ui_card
    std::string cardJson;   // raw JSON object for ui_card
    std::string rawJson;    // raw JSON payload for agy_* events
    std::string status;     // live_status: connecting | listening | stopped | error
    float userLevel = 0.0f; // live_audio_level: user mic RMS [0..1]
    float aiLevel = 0.0f;   // live_audio_level: AI speaker RMS [0..1]
    bool isAwake = false;
    bool hasIsAwake = false;
    bool backendOnline = true;
};

inline std::wstring utf8_to_wide(const std::string& utf8) {
    if (utf8.empty()) return {};
    int needed = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), (int)utf8.size(), nullptr, 0);
    if (needed <= 0) return {};
    std::wstring out((size_t)needed, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, utf8.data(), (int)utf8.size(), out.data(), needed);
    return out;
}

inline std::string wide_to_utf8(const std::wstring& wide) {
    if (wide.empty()) return {};
    int needed = WideCharToMultiByte(CP_UTF8, 0, wide.data(), (int)wide.size(), nullptr, 0, nullptr, nullptr);
    if (needed <= 0) return {};
    std::string out((size_t)needed, '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), (int)wide.size(), out.data(), needed, nullptr, nullptr);
    return out;
}
