#pragma once

#include "app_state.h"

#include <atomic>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

class WsClient {
public:
    WsClient() = default;
    ~WsClient() { stop(); }

    void start(HWND targetHwnd, const std::wstring& host = L"127.0.0.1", unsigned short port = 8765);
    void stop();

    void sendCommand(const std::string& utf8Text);
    void sendA2uiAction(
        const std::string& surfaceId,
        const std::string& actionId,
        const std::string& label,
        const std::string& contextJson
    );
    void sendHardwareControl(const std::string& action, int level, bool hasLevel, bool muted, bool hasMuted);
    void sendSpotifyPlay(const std::string& spotifyId, const std::string& itemType);
    void sendAgyStopTask(const std::string& jobId);
    void sendAgyCloseSession();
    void sendUiSurface(bool pipMinimized);
    void sendWake();
    void sendSleep();
    void sendLiveStart();
    void sendLiveStop();
    void sendRawJson(const std::string& jsonPayload);

    bool isConnected() const { return m_connected.load(); }

    // Drains all queued incoming WebSocket events on the UI thread
    std::vector<WsIncomingEvent> drainEvents();

private:
    void workerLoop();
    void pushIncoming(WsIncomingEvent ev);
    static WsIncomingEvent parseJsonMessage(const std::string& raw);
    static std::string escapeJsonString(const std::string& s);

    HWND m_hwnd = nullptr;
    std::wstring m_host = L"127.0.0.1";
    unsigned short m_port = 8765;

    std::atomic<bool> m_running{false};
    std::atomic<bool> m_connected{false};
    std::thread m_thread;

    std::mutex m_inMutex;
    std::vector<WsIncomingEvent> m_inQueue;

    std::mutex m_outMutex;
    std::deque<std::string> m_outQueue;

    std::mutex m_socketMutex;
    void* m_activeWebSocket = nullptr; // HINTERNET
};
