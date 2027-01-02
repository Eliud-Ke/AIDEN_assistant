#include "app_state.h"
#include "pill_renderer.h"
#include "ws_client.h"

#include <objbase.h>
#include <shellapi.h>
#include <cstring>
#include <filesystem>
#include <string>

namespace {

struct AppContext {
    HWND hwnd = nullptr;
    HWND prevForeground = nullptr;
    PillRenderer renderer;
    WsClient ws;
    bool managedByLauncher = false;
    bool lastKnownBackendAwake = false;
    bool trackingMouse = false;
    bool toastIconActive = false;
    HICON toastIconHandle = nullptr;
};

AppContext* g_app = nullptr;
HHOOK g_standaloneHook = nullptr;
bool g_altDown = false;
bool g_spaceSwallowed = false;

void restorePreviousForeground(AppContext* app) {
    if (!app || !app->prevForeground) return;
    if (IsWindow(app->prevForeground) && app->prevForeground != app->hwnd) {
        SetForegroundWindow(app->prevForeground);
    }
    app->prevForeground = nullptr;
}

void forceFocusWindow(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    HWND fg = GetForegroundWindow();
    DWORD curTid = GetCurrentThreadId();
    DWORD fgTid = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;

    bool attached = false;
    if (fgTid != 0 && fgTid != curTid) {
        attached = AttachThreadInput(fgTid, curTid, TRUE) != 0;
    }
    BringWindowToTop(hwnd);
    SetForegroundWindow(hwnd);
    SetActiveWindow(hwnd);
    SetFocus(hwnd);
    if (attached) {
        AttachThreadInput(fgTid, curTid, FALSE);
    }
}

HICON loadAidenToastIcon() {
    wchar_t exePath[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::filesystem::path cur = std::filesystem::path(exePath).parent_path();
    for (int depth = 0; depth < 7 && !cur.empty(); ++depth) {
        std::filesystem::path candidates[] = {
            cur / L"icon.ico",
            cur / L"icons" / L"icon.ico",
            cur / L"resources" / L"icon.ico",
            cur / L"frontend" / L"src-tauri" / L"icons" / L"icon.ico",
            cur / L"frontend" / L"public" / L"favicon.ico",
        };
        for (const auto& p : candidates) {
            std::error_code ec;
            if (std::filesystem::exists(p, ec)) {
                HICON ico = (HICON)LoadImageW(nullptr, p.wstring().c_str(), IMAGE_ICON, 64, 64, LR_LOADFROMFILE);
                if (ico) return ico;
            }
        }
        cur = cur.parent_path();
    }
    return LoadIconW(nullptr, IDI_APPLICATION);
}

std::wstring summarizeForToast(const std::string& utf8Text) {
    std::string clean;
    clean.reserve(utf8Text.size());
    bool lastSpace = true;
    for (size_t i = 0; i < utf8Text.size(); ++i) {
        char c = utf8Text[i];
        if (c == '*' || c == '`' || c == '#' || c == '_') continue;
        if (c == '\r' || c == '\n' || c == '\t') c = ' ';
        if (c == ' ') {
            if (!lastSpace) clean.push_back(' ');
            lastSpace = true;
        } else {
            clean.push_back(c);
            lastSpace = false;
        }
        if (clean.size() >= 180) break;
    }
    while (!clean.empty() && clean.back() == ' ') clean.pop_back();
    if (clean.empty()) {
        return L"Finished! Click or press Alt+Space to view.";
    }
    std::wstring w = utf8_to_wide(clean);
    if (w.size() > 140) {
        w.resize(137);
        w += L"...";
    }
    return w;
}

void dismissCompletionToast(AppContext* app) {
    if (!app || !app->toastIconActive) return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = app->hwnd;
    nid.uID = 4201;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    app->toastIconActive = false;
}

void showCompletionToast(AppContext* app, const std::wstring& title, const std::string& utf8Body) {
    if (!app || !app->hwnd) return;
    if (!app->toastIconHandle) {
        app->toastIconHandle = loadAidenToastIcon();
    }
    std::wstring body = summarizeForToast(utf8Body);

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = app->hwnd;
    nid.uID = 4201;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP | NIF_INFO;
    nid.uCallbackMessage = WM_AIDEN_TOAST_CB;
    nid.hIcon = app->toastIconHandle;
    nid.hBalloonIcon = app->toastIconHandle;
    nid.dwInfoFlags = NIIF_USER | NIIF_LARGE_ICON;
    wcsncpy_s(nid.szTip, L"AIDEN Assistant", _TRUNCATE);
    wcsncpy_s(nid.szInfoTitle, title.c_str(), _TRUNCATE);
    wcsncpy_s(nid.szInfo, body.c_str(), _TRUNCATE);

    if (!app->toastIconActive) {
        if (Shell_NotifyIconW(NIM_ADD, &nid)) {
            nid.uVersion = NOTIFYICON_VERSION_4;
            Shell_NotifyIconW(NIM_SETVERSION, &nid);
            app->toastIconActive = true;
        }
    } else {
        Shell_NotifyIconW(NIM_MODIFY, &nid);
    }
}

void wakePill(AppContext* app, bool notifyBackendWake) {
    if (!app) return;
    dismissCompletionToast(app);
    HWND fg = GetForegroundWindow();
    if (fg && fg != app->hwnd) {
        app->prevForeground = fg;
    }

    POINT pt{};
    GetCursorPos(&pt);
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);

    app->renderer.wakeToInput(mon, app->ws.isConnected());
    forceFocusWindow(app->hwnd);
    app->ws.sendUiSurface(false);
    if (notifyBackendWake) {
        app->ws.sendWake();
    }
}

void softHidePill(AppContext* app) {
    if (!app) return;
    if (app->renderer.phase() == PillPhase::Hidden) return;
    if (app->renderer.isLiveMode()) {
        app->ws.sendLiveStop();
    }
    app->renderer.softHideAnimated();
    app->ws.sendUiSurface(true);
    restorePreviousForeground(app);
}

void restoreSoftHiddenPill(AppContext* app) {
    if (!app) return;
    dismissCompletionToast(app);
    HWND fg = GetForegroundWindow();
    if (fg && fg != app->hwnd) {
        app->prevForeground = fg;
    }

    POINT pt{};
    GetCursorPos(&pt);
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);

    app->renderer.restoreFromSoftHide(mon, app->ws.isConnected());
    forceFocusWindow(app->hwnd);
    app->ws.sendUiSurface(false);
}

void hardSleepPill(AppContext* app, bool notifyBackendSleep) {
    if (!app) return;
    dismissCompletionToast(app);
    if (app->renderer.isLiveMode()) {
        app->ws.sendLiveStop();
    }
    app->renderer.hideAnimated();
    app->ws.sendUiSurface(true);
    if (notifyBackendSleep) {
        app->ws.sendSleep();
    }
    restorePreviousForeground(app);
}

void togglePill(AppContext* app) {
    if (!app) return;
    if (app->renderer.phase() == PillPhase::Hidden) {
        if (app->renderer.isSoftHidden()) {
            restoreSoftHiddenPill(app);
        } else {
            wakePill(app, true);
        }
    } else {
        // Alt+Space while visible = Hard Sleep & Cancel active turn
        hardSleepPill(app, true);
    }
}

// Lightweight standalone Alt+Space / Esc hook (only installed when NOT managed by Tauri Launcher)
LRESULT CALLBACK standaloneKeyboardHook(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION && g_app && g_app->hwnd) {
        auto* kb = reinterpret_cast<KBDLLHOOKSTRUCT*>(lParam);
        if (kb && !(kb->flags & LLKHF_INJECTED)) {
            bool isDown = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
            bool isUp = (wParam == WM_KEYUP || wParam == WM_SYSKEYUP);
            DWORD vk = kb->vkCode;

            if (vk == VK_LMENU || vk == VK_RMENU || vk == VK_MENU) {
                if (isDown) g_altDown = true;
                else if (isUp) { g_altDown = false; g_spaceSwallowed = false; }
            } else if (vk == VK_SPACE) {
                bool altHeld = g_altDown || ((GetAsyncKeyState(VK_MENU) & 0x8000) != 0);
                bool otherMod = ((GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) ||
                                ((GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0) ||
                                ((GetAsyncKeyState(VK_LWIN) & 0x8000) != 0) ||
                                ((GetAsyncKeyState(VK_RWIN) & 0x8000) != 0);
                if (isDown && altHeld && !otherMod) {
                    if (!g_spaceSwallowed) {
                        g_spaceSwallowed = true;
                        // Suppress Alt menu bar activation on key release
                        INPUT inp{};
                        inp.type = INPUT_KEYBOARD;
                        inp.ki.wVk = 0xFF;
                        inp.ki.dwFlags = KEYEVENTF_KEYUP;
                        SendInput(1, &inp, sizeof(INPUT));
                        PostMessageW(g_app->hwnd, WM_AIDEN_TOGGLE, 0, 0);
                    }
                    return 1;
                } else if (isUp && g_spaceSwallowed) {
                    g_spaceSwallowed = false;
                    return 1;
                }
            } else if (vk == VK_ESCAPE && isDown) {
                if (g_app->renderer.phase() != PillPhase::Hidden) {
                    PostMessageW(g_app->hwnd, WM_AIDEN_HIDE, 0, 0);
                    return 1;
                }
            }
        }
    }
    return CallNextHookEx(g_standaloneHook, nCode, wParam, lParam);
}

void processWsEvents(AppContext* app) {
    if (!app) return;
    auto events = app->ws.drainEvents();
    for (const auto& ev : events) {
        if (ev.type == "_ws_connected") {
            app->renderer.setBackendConnected(true);
        } else if (ev.type == "_ws_disconnected") {
            app->renderer.setBackendConnected(false);
            app->renderer.onLiveStatus("stopped");
        } else if (ev.type == "live_status") {
            app->renderer.onLiveStatus(ev.status);
            if (ev.status == "error") {
                bool wasSoftHidden = app->renderer.isSoftHidden();
                std::string detail = ev.text.empty()
                    ? "Could not connect to Gemini Live."
                    : ev.text;
                std::string errMsg = "**Gemini Live unavailable:** " + detail;
                app->renderer.showErrorText(errMsg);
                if (wasSoftHidden) {
                    showCompletionToast(app, L"AIDEN Live · Attention", detail);
                }
            }
        } else if (ev.type == "live_audio_level") {
            app->renderer.setLiveAudioLevels(ev.userLevel, ev.aiLevel);
        } else if (ev.type == "live_return_to_listening") {
            app->renderer.returnToListeningPill();
        } else if (ev.type == "state") {
            app->renderer.setBackendConnected(ev.backendOnline);
            if (ev.hasIsAwake) {
                if (ev.isAwake && !app->lastKnownBackendAwake) {
                    if (app->renderer.phase() == PillPhase::Hidden) {
                        wakePill(app, false);
                    }
                } else if (!ev.isAwake && app->lastKnownBackendAwake) {
                    if (app->renderer.phase() != PillPhase::Hidden || app->renderer.isSoftHidden()) {
                        hardSleepPill(app, false);
                    }
                }
                app->lastKnownBackendAwake = ev.isAwake;
            }
        } else if (ev.type == "ui_tag") {
            app->renderer.updateStatusTag(ev.text, ev.connector);
        } else if (ev.type == "proactive_turn_start") {
            std::string tag = ev.text.empty() ? "Antigravity finished" : ev.text;
            std::string conn = ev.connector.empty() ? "antigravity_work" : ev.connector;
            app->renderer.updateStatusTag(tag, conn);
        } else if (ev.type == "agy_plan_start" || ev.type == "agy_plan_step" || ev.type == "agy_plan_hide") {
            app->renderer.onAgyPlanEvent(ev.type, ev.rawJson);
        } else if (ev.type == "agy_work_start" || ev.type == "agy_work_step" || ev.type == "agy_work_done" || ev.type == "agy_work_hide") {
            app->renderer.onAgyWorkEvent(ev.type, ev.rawJson);
        } else if (ev.type == "agy_session_warm") {
            app->renderer.onAgySessionWarm(ev.rawJson);
        } else if (ev.type == "stream_start") {
            app->renderer.beginResponseStream();
        } else if (ev.type == "stream_chunk") {
            app->renderer.updateResponseText(ev.text, false);
        } else if (ev.type == "stream_end") {
            bool wasSoftHidden = app->renderer.isSoftHidden();
            app->renderer.updateResponseText(ev.text, true);
            if (wasSoftHidden) {
                showCompletionToast(app, L"AIDEN · Done", ev.text);
            }
        } else if (ev.type == "a2ui_surface") {
            app->renderer.addA2uiSurface(ev.surfaceJson);
        } else if (ev.type == "ui_card") {
            app->renderer.addUiCard(ev.cardType, ev.cardJson);
        } else if (ev.type == "error") {
            bool wasSoftHidden = app->renderer.isSoftHidden();
            std::string errMsg = ev.text.empty() ? "Something went wrong." : ev.text;
            app->renderer.showErrorText(errMsg);
            if (wasSoftHidden) {
                showCompletionToast(app, L"AIDEN · Attention", errMsg);
            }
        } else if (ev.type == "screen_capture_fx") {
            // Screen-warp capture animation removed; ignore event cleanly
        } else if (ev.type == "clear_response") {
            if (app->renderer.phase() == PillPhase::Responding) {
                POINT pt{};
                GetCursorPos(&pt);
                app->renderer.wakeToInput(MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY), app->ws.isConnected());
            }
        }
    }
}

void dispatchCardAction(AppContext* app, const CardAction& act) {
    if (!app || act.kind == CardAction::Kind::None) return;
    switch (act.kind) {
        case CardAction::Kind::HardwareControl:
            app->ws.sendHardwareControl(act.hwAction, act.hwLevel, act.hwHasLevel, act.hwMuted, act.hwHasMuted);
            break;
        case CardAction::Kind::SpotifyPlay:
            app->ws.sendSpotifyPlay(act.spotifyId, act.spotifyItemType);
            break;
        case CardAction::Kind::SendCommand:
            if (!act.text.empty()) {
                app->ws.sendCommand(act.text);
            }
            break;
        case CardAction::Kind::AgyStopTask:
            app->ws.sendAgyStopTask(act.text);
            break;
        case CardAction::Kind::AgyCloseSession:
            app->ws.sendAgyCloseSession();
            break;
        default:
            break;
    }
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    AppContext* app = g_app;

    switch (msg) {
        case WM_AIDEN_TOGGLE:
            togglePill(app);
            return 0;

        case WM_AIDEN_SHOW:
            if (app && app->renderer.phase() == PillPhase::Hidden) {
                if (app->renderer.isSoftHidden()) {
                    restoreSoftHiddenPill(app);
                } else {
                    wakePill(app, true);
                }
            } else if (app) {
                SetForegroundWindow(hwnd);
                SetFocus(hwnd);
            }
            return 0;

        case WM_AIDEN_HIDE:
            if (app && app->renderer.phase() != PillPhase::Hidden) {
                // Esc = Soft Hide (keep backend request & session running in background)
                softHidePill(app);
            }
            return 0;

        case WM_AIDEN_TOAST_CB: {
            UINT notifyEvent = LOWORD(lParam);
            if (notifyEvent == NIN_BALLOONUSERCLICK || notifyEvent == WM_LBUTTONUP) {
                if (app) {
                    if (app->renderer.phase() == PillPhase::Hidden && app->renderer.isSoftHidden()) {
                        restoreSoftHiddenPill(app);
                    } else if (app->renderer.phase() == PillPhase::Hidden) {
                        wakePill(app, true);
                    } else {
                        forceFocusWindow(hwnd);
                        dismissCompletionToast(app);
                    }
                }
            } else if (notifyEvent == NIN_BALLOONTIMEOUT || notifyEvent == NIN_BALLOONHIDE) {
                dismissCompletionToast(app);
            }
            return 0;
        }

        case WM_AIDEN_CAPTURE_FX:
            return 0;

        case WM_AIDEN_WS_EVENT:
            processWsEvents(app);
            return 0;

        case WM_AIDEN_IMAGE_READY:
            if (app) {
                app->renderer.onAsyncImageReady();
            }
            return 0;

        case WM_AIDEN_SET_CAPTURE:
            if (app) {
                app->renderer.setAllowScreenCapture(wParam != 0);
            }
            return 0;

        case WM_AIDEN_SHUTDOWN:
            if (app && app->renderer.isLiveMode()) {
                app->ws.sendLiveStop();
            }
            DestroyWindow(hwnd);
            return 0;

        case WM_SYSCOMMAND: {
            UINT cmd = (UINT)(wParam & 0xFFF0);
            if (cmd == SC_KEYMENU || cmd == SC_MOUSEMENU) {
                return 0;
            }
            break;
        }

        case WM_SETCURSOR:
            if (LOWORD(lParam) == HTCLIENT) {
                bool hand = (app && app->renderer.wantsHandCursor());
                SetCursor(LoadCursorW(nullptr, hand ? IDC_HAND : IDC_ARROW));
                return TRUE;
            }
            break;

        case WM_CHAR:
            if (app) {
                app->renderer.onChar((wchar_t)wParam);
            }
            return 0;

        case WM_KEYDOWN:
            if (app) {
                if (wParam == VK_ESCAPE) {
                    softHidePill(app);
                    return 0;
                }
                std::string submitted;
                if (app->renderer.onKeyDown(wParam, submitted) && !submitted.empty()) {
                    app->ws.sendCommand(submitted);
                }
            }
            return 0;

        case WM_MOUSEMOVE:
            if (app) {
                if (!app->trackingMouse) {
                    TRACKMOUSEEVENT tme{};
                    tme.cbSize = sizeof(tme);
                    tme.dwFlags = TME_LEAVE;
                    tme.hwndTrack = hwnd;
                    TrackMouseEvent(&tme);
                    app->trackingMouse = true;
                }
                int x = (int)(short)LOWORD(lParam);
                int y = (int)(short)HIWORD(lParam);
                CardAction cardAction;
                if (app->renderer.onMouseMove(x, y, cardAction)) {
                    dispatchCardAction(app, cardAction);
                }
            }
            return 0;

        case WM_MOUSELEAVE:
            if (app) {
                app->trackingMouse = false;
                app->renderer.onMouseLeave();
            }
            return 0;

        case WM_LBUTTONDOWN:
            if (app) {
                SetFocus(hwnd);
                int x = (int)(short)LOWORD(lParam);
                int y = (int)(short)HIWORD(lParam);
                std::string submitted;
                A2UIAction a2uiAction;
                CardAction cardAction;
                if (app->renderer.onMouseDown(x, y, submitted, a2uiAction, cardAction)) {
                    if (!submitted.empty()) {
                        app->ws.sendCommand(submitted);
                    } else if (!a2uiAction.actionId.empty()) {
                        app->ws.sendA2uiAction(
                            a2uiAction.surfaceId,
                            a2uiAction.actionId,
                            a2uiAction.label,
                            a2uiAction.contextJson
                        );
                    } else if (cardAction.kind != CardAction::Kind::None) {
                        dispatchCardAction(app, cardAction);
                    }
                }
                bool wantLive = false;
                if (app->renderer.consumeLiveToggle(wantLive)) {
                    if (wantLive) {
                        app->ws.sendLiveStart();
                    } else {
                        app->ws.sendLiveStop();
                    }
                }
            }
            return 0;

        case WM_LBUTTONUP:
            if (app) {
                int x = (int)(short)LOWORD(lParam);
                int y = (int)(short)HIWORD(lParam);
                CardAction cardAction;
                if (app->renderer.onMouseUp(x, y, cardAction)) {
                    dispatchCardAction(app, cardAction);
                }
            }
            return 0;

        case WM_CAPTURECHANGED:
            if (app) {
                app->renderer.onCaptureChanged();
            }
            return 0;

        case WM_MOUSEWHEEL:
            if (app) {
                app->renderer.onMouseWheel(GET_WHEEL_DELTA_WPARAM(wParam));
            }
            return 0;

        case WM_DESTROY:
            dismissCompletionToast(app);
            if (app && app->toastIconHandle) {
                DestroyIcon(app->toastIconHandle);
                app->toastIconHandle = nullptr;
            }
            PostQuitMessage(0);
            return 0;

        default:
            break;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR lpCmdLine, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    bool managedByLauncher = false;
    bool showImmediately = false;
    bool playCaptureFx = false;
    bool hasCaptureOverride = false;
    bool allowCapture = false;

    wchar_t envBuf[16] = {};
    DWORD envLen = GetEnvironmentVariableW(L"AIDEN_ALLOW_CAPTURE", envBuf, 16);
    if (envLen > 0 && (envBuf[0] == L'1' || envBuf[0] == L't' || envBuf[0] == L'T' || envBuf[0] == L'y' || envBuf[0] == L'Y')) {
        allowCapture = true;
    }

    if (lpCmdLine) {
        std::wstring args(lpCmdLine);
        if (args.find(L"--managed-by-launcher") != std::wstring::npos) {
            managedByLauncher = true;
        }
        if (args.find(L"--show") != std::wstring::npos) {
            showImmediately = true;
        }
        if (args.find(L"--capture-fx") != std::wstring::npos) {
            playCaptureFx = true;
        }
        if (args.find(L"--allow-capture") != std::wstring::npos) {
            hasCaptureOverride = true;
            allowCapture = true;
        } else if (args.find(L"--exclude-capture") != std::wstring::npos) {
            hasCaptureOverride = true;
            allowCapture = false;
        }
    }

    // Single-instance guard
    HANDLE hMutex = CreateMutexW(nullptr, TRUE, L"Local\\AidenGlassHudSingleInstance");
    if (hMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing = FindWindowW(AIDEN_HUD_WINDOW_CLASS, AIDEN_HUD_WINDOW_TITLE);
        if (existing) {
            if (hasCaptureOverride) {
                PostMessageW(existing, WM_AIDEN_SET_CAPTURE, allowCapture ? 1 : 0, 0);
            }
            if (showImmediately) {
                PostMessageW(existing, WM_AIDEN_SHOW, 0, 0);
            }
            if (playCaptureFx) {
                PostMessageW(existing, WM_AIDEN_CAPTURE_FX, 0, 0);
            }
        }
        CloseHandle(hMutex);
        CoUninitialize();
        return 0;
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = AIDEN_HUD_WINDOW_CLASS;

    if (!RegisterClassExW(&wc)) {
        if (hMutex) CloseHandle(hMutex);
        CoUninitialize();
        return 1;
    }

    HWND hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP,
        AIDEN_HUD_WINDOW_CLASS,
        AIDEN_HUD_WINDOW_TITLE,
        WS_POPUP,
        0, 0, 540, 128,
        nullptr,
        nullptr,
        hInstance,
        nullptr
    );

    if (!hwnd) {
        if (hMutex) CloseHandle(hMutex);
        CoUninitialize();
        return 1;
    }

    AppContext app;
    app.hwnd = hwnd;
    app.managedByLauncher = managedByLauncher;
    g_app = &app;

    if (!app.renderer.init(hwnd)) {
        DestroyWindow(hwnd);
        if (hMutex) CloseHandle(hMutex);
        CoUninitialize();
        return 2;
    }

    if (allowCapture) {
        app.renderer.setAllowScreenCapture(true);
    }

    app.ws.start(hwnd, L"127.0.0.1", 8765);

    if (!managedByLauncher) {
        g_standaloneHook = SetWindowsHookExW(WH_KEYBOARD_LL, standaloneKeyboardHook, hInstance, 0);
    }

    if (showImmediately) {
        wakePill(&app, true);
    }

    bool exitAfterCaptureFxOnly = (playCaptureFx && !showImmediately && !managedByLauncher);

    // Adaptive 3-tier zero-waste message & render loop:
    //   1. Hidden: blocks on GetMessageW (0% CPU, 0% GPU, DXGI capture released).
    //   2. Active motion / Thinking / Live / Streaming: VSync-paced 60/120 Hz loop.
    //   3. Visible & visually idle: sleeps in MsgWaitForMultipleObjects (0 ms input wakeup),
    //      skipping GPU render & Present completely when desktop backdrop and UI are static.
    MSG msg{};
    bool running = true;
    bool lastPresented = true;
    while (running) {
        if (!app.renderer.isAnimating()) {
            if (exitAfterCaptureFxOnly) {
                break;
            }
            lastPresented = true;
            BOOL res = GetMessageW(&msg, nullptr, 0, 0);
            if (res <= 0) break;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            continue;
        }

        if (!(app.renderer.needsContinuousRender() && lastPresented)) {
            bool hadMessages = false;
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                hadMessages = true;
                if (msg.message == WM_QUIT) {
                    running = false;
                    break;
                }
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            if (!running) break;
            if (!app.renderer.isAnimating()) continue;

            if (!hadMessages && !(app.renderer.needsContinuousRender() && lastPresented)) {
                DWORD timeoutMs = app.renderer.idleWaitTimeoutMs();
                MsgWaitForMultipleObjects(0, nullptr, FALSE, timeoutMs, QS_ALLINPUT);
            }
        }

        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                running = false;
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (!running) break;
        if (app.renderer.isAnimating()) {
            app.renderer.tickAndRender(&lastPresented);
        }
    }

    if (g_standaloneHook) {
        UnhookWindowsHookEx(g_standaloneHook);
        g_standaloneHook = nullptr;
    }
    app.ws.stop();
    app.renderer.shutdown();
    g_app = nullptr;

    if (hMutex) CloseHandle(hMutex);
    CoUninitialize();
    return 0;
}
