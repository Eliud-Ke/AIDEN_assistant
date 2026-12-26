#include "ws_client.h"

#include <winhttp.h>
#include <cctype>
#include <cstdio>

static bool parseJsonStringAt(const std::string& s, size_t& i, std::string& out) {
    if (i >= s.size() || s[i] != '"') return false;
    ++i;
    out.clear();
    while (i < s.size()) {
        char c = s[i++];
        if (c == '"') return true;
        if (c == '\\' && i < s.size()) {
            char esc = s[i++];
            switch (esc) {
                case '"':  out.push_back('"'); break;
                case '\\': out.push_back('\\'); break;
                case '/':  out.push_back('/'); break;
                case 'b':  out.push_back('\b'); break;
                case 'f':  out.push_back('\f'); break;
                case 'n':  out.push_back('\n'); break;
                case 'r':  out.push_back('\r'); break;
                case 't':  out.push_back('\t'); break;
                case 'u': {
                    if (i + 4 <= s.size()) {
                        unsigned int cp = 0;
                        bool ok = true;
                        for (int k = 0; k < 4; ++k) {
                            char h = s[i + k];
                            cp <<= 4;
                            if (h >= '0' && h <= '9') cp |= (unsigned int)(h - '0');
                            else if (h >= 'a' && h <= 'f') cp |= (unsigned int)(h - 'a' + 10);
                            else if (h >= 'A' && h <= 'F') cp |= (unsigned int)(h - 'A' + 10);
                            else { ok = false; break; }
                        }
                        if (ok) {
                            i += 4;
                            // Handle UTF-16 surrogate pairs (\uD800-\uDBFF followed by \uDC00-\uDFFF)
                            if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 <= s.size() && s[i] == '\\' && s[i + 1] == 'u') {
                                unsigned int low = 0;
                                bool okLow = true;
                                for (int k = 0; k < 4; ++k) {
                                    char h = s[i + 2 + k];
                                    low <<= 4;
                                    if (h >= '0' && h <= '9') low |= (unsigned int)(h - '0');
                                    else if (h >= 'a' && h <= 'f') low |= (unsigned int)(h - 'a' + 10);
                                    else if (h >= 'A' && h <= 'F') low |= (unsigned int)(h - 'A' + 10);
                                    else { okLow = false; break; }
                                }
                                if (okLow && low >= 0xDC00 && low <= 0xDFFF) {
                                    i += 6;
                                    cp = 0x10000 + (((cp - 0xD800) << 10) | (low - 0xDC00));
                                }
                            }
                            // Encode codepoint as UTF-8
                            if (cp < 0x80) {
                                out.push_back((char)cp);
                            } else if (cp < 0x800) {
                                out.push_back((char)(0xC0 | (cp >> 6)));
                                out.push_back((char)(0x80 | (cp & 0x3F)));
                            } else if (cp < 0x10000) {
                                out.push_back((char)(0xE0 | (cp >> 12)));
                                out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
                                out.push_back((char)(0x80 | (cp & 0x3F)));
                            } else {
                                out.push_back((char)(0xF0 | (cp >> 18)));
                                out.push_back((char)(0x80 | ((cp >> 12) & 0x3F)));
                                out.push_back((char)(0x80 | ((cp >> 6) & 0x3F)));
                                out.push_back((char)(0x80 | (cp & 0x3F)));
                            }
                        }
                    }
                    break;
                }
                default:
                    out.push_back(esc);
                    break;
            }
        } else {
            out.push_back(c);
        }
    }
    return false;
}

static void skipJsonWhitespace(const std::string& s, size_t& i) {
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) {
        ++i;
    }
}

static void skipJsonValue(const std::string& s, size_t& i) {
    skipJsonWhitespace(s, i);
    if (i >= s.size()) return;
    if (s[i] == '"') {
        std::string dummy;
        parseJsonStringAt(s, i, dummy);
        return;
    }
    if (s[i] == '{' || s[i] == '[') {
        char open = s[i];
        char close = (open == '{') ? '}' : ']';
        int depth = 0;
        while (i < s.size()) {
            if (s[i] == '"') {
                std::string dummy;
                parseJsonStringAt(s, i, dummy);
                continue;
            }
            if (s[i] == open) ++depth;
            else if (s[i] == close) {
                --depth;
                ++i;
                if (depth <= 0) return;
                continue;
            }
            ++i;
        }
        return;
    }
    while (i < s.size() && s[i] != ',' && s[i] != '}' && s[i] != ']') {
        ++i;
    }
}

WsIncomingEvent WsClient::parseJsonMessage(const std::string& raw) {
    WsIncomingEvent ev;
    size_t i = 0;
    skipJsonWhitespace(raw, i);
    if (i >= raw.size() || raw[i] != '{') return ev;
    ++i;

    while (i < raw.size()) {
        skipJsonWhitespace(raw, i);
        if (i >= raw.size() || raw[i] == '}') break;
        if (raw[i] == ',') { ++i; continue; }

        std::string key;
        if (!parseJsonStringAt(raw, i, key)) break;
        skipJsonWhitespace(raw, i);
        if (i >= raw.size() || raw[i] != ':') break;
        ++i;
        skipJsonWhitespace(raw, i);
        if (i >= raw.size()) break;

        if (raw[i] == '"') {
            std::string val;
            if (!parseJsonStringAt(raw, i, val)) break;
            if (key == "type") ev.type = std::move(val);
            else if (key == "fullContent" || key == "tag" || key == "message") {
                if (ev.text.empty() || key == "fullContent") {
                    ev.text = std::move(val);
                }
            } else if (key == "connector") {
                ev.connector = std::move(val);
            } else if (key == "cardType") {
                ev.cardType = std::move(val);
            } else if (key == "status") {
                ev.status = std::move(val);
            }
        } else if (raw.compare(i, 4, "true") == 0) {
            i += 4;
            if (key == "isAwake") { ev.isAwake = true; ev.hasIsAwake = true; }
            else if (key == "backendOnline") { ev.backendOnline = true; }
        } else if (raw.compare(i, 5, "false") == 0) {
            i += 5;
            if (key == "isAwake") { ev.isAwake = false; ev.hasIsAwake = true; }
            else if (key == "backendOnline") { ev.backendOnline = false; }
        } else {
            size_t startIdx = i;
            skipJsonValue(raw, i);
            if (key == "surface" && i > startIdx) {
                ev.surfaceJson = raw.substr(startIdx, i - startIdx);
            } else if (key == "card" && i > startIdx) {
                ev.cardJson = raw.substr(startIdx, i - startIdx);
            } else if ((key == "user" || key == "ai") && i > startIdx) {
                float numVal = std::strtof(raw.substr(startIdx, i - startIdx).c_str(), nullptr);
                if (key == "user") ev.userLevel = std::clamp(numVal, 0.0f, 1.0f);
                else ev.aiLevel = std::clamp(numVal, 0.0f, 1.0f);
            }
        }
    }
    if (ev.type.rfind("agy_", 0) == 0) {
        ev.rawJson = raw;
    }
    return ev;
}

std::string WsClient::escapeJsonString(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b";  break;
            case '\f': out += "\\f";  break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out.push_back((char)c);
                }
                break;
        }
    }
    return out;
}

void WsClient::start(HWND targetHwnd, const std::wstring& host, unsigned short port) {
    if (m_running.exchange(true)) return;
    m_hwnd = targetHwnd;
    m_host = host;
    m_port = port;
    m_thread = std::thread(&WsClient::workerLoop, this);
}

void WsClient::stop() {
    if (!m_running.exchange(false)) return;
    {
        std::lock_guard<std::mutex> lock(m_socketMutex);
        if (m_activeWebSocket) {
            WinHttpWebSocketClose((HINTERNET)m_activeWebSocket, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS, nullptr, 0);
            WinHttpCloseHandle((HINTERNET)m_activeWebSocket);
            m_activeWebSocket = nullptr;
        }
    }
    if (m_thread.joinable()) {
        m_thread.join();
    }
    m_connected.store(false);
}

void WsClient::sendCommand(const std::string& utf8Text) {
    std::string payload = "{\"type\":\"command\",\"text\":\"" + escapeJsonString(utf8Text) + "\"}";
    sendRawJson(payload);
}

void WsClient::sendA2uiAction(
    const std::string& surfaceId,
    const std::string& actionId,
    const std::string& label,
    const std::string& contextJson
) {
    std::string ctx = contextJson.empty() ? "{}" : contextJson;
    std::string payload =
        "{\"type\":\"a2ui_action\",\"userAction\":{"
        "\"surfaceId\":\"" + escapeJsonString(surfaceId) + "\","
        "\"actionId\":\"" + escapeJsonString(actionId) + "\","
        "\"label\":\"" + escapeJsonString(label) + "\","
        "\"context\":" + ctx +
        "}}";
    sendRawJson(payload);
}

void WsClient::sendHardwareControl(const std::string& action, int level, bool hasLevel, bool muted, bool hasMuted) {
    std::string payload = "{\"type\":\"hardware_control\",\"action\":\"" + escapeJsonString(action) + "\"";
    if (hasLevel) {
        payload += ",\"level\":" + std::to_string(level);
    }
    if (hasMuted) {
        payload += std::string(",\"muted\":") + (muted ? "true" : "false");
    }
    payload += "}";
    sendRawJson(payload);
}

void WsClient::sendSpotifyPlay(const std::string& spotifyId, const std::string& itemType) {
    std::string payload =
        "{\"type\":\"spotify_play\",\"spotifyId\":\"" + escapeJsonString(spotifyId) +
        "\",\"itemType\":\"" + escapeJsonString(itemType) + "\"}";
    sendRawJson(payload);
}

void WsClient::sendAgyStopTask(const std::string& jobId) {
    std::string payload = "{\"type\":\"agy_stop_task\",\"job_id\":\"" + escapeJsonString(jobId) + "\"}";
    sendRawJson(payload);
}

void WsClient::sendAgyCloseSession() {
    sendRawJson("{\"type\":\"agy_close_session\"}");
}

void WsClient::sendUiSurface(bool pipMinimized) {
    sendRawJson(std::string("{\"type\":\"ui_surface\",\"pipMinimized\":") + (pipMinimized ? "true}" : "false}"));
}

void WsClient::sendWake() {
    sendRawJson("{\"type\":\"wake\"}");
}

void WsClient::sendSleep() {
    sendRawJson("{\"type\":\"sleep\"}");
}

void WsClient::sendLiveStart() {
    sendRawJson("{\"type\":\"live_start\"}");
}

void WsClient::sendLiveStop() {
    sendRawJson("{\"type\":\"live_stop\"}");
}

void WsClient::sendRawJson(const std::string& jsonPayload) {
    std::lock_guard<std::mutex> lock(m_socketMutex);
    if (m_activeWebSocket && m_connected.load()) {
        DWORD err = WinHttpWebSocketSend(
            (HINTERNET)m_activeWebSocket,
            WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
            (PVOID)jsonPayload.data(),
            (DWORD)jsonPayload.size()
        );
        if (err == NO_ERROR) {
            return;
        }
    }
    std::lock_guard<std::mutex> qlock(m_outMutex);
    if (m_outQueue.size() < 16) {
        m_outQueue.push_back(jsonPayload);
    }
}

void WsClient::pushIncoming(WsIncomingEvent ev) {
    bool shouldPost = true;
    {
        std::lock_guard<std::mutex> lock(m_inMutex);
        // Coalesce high-frequency audio level updates so they never pile up PostMessageW
        if (ev.type == "live_audio_level" && !m_inQueue.empty() && m_inQueue.back().type == "live_audio_level") {
            m_inQueue.back().userLevel = ev.userLevel;
            m_inQueue.back().aiLevel = ev.aiLevel;
            shouldPost = false;
        } else {
            m_inQueue.push_back(std::move(ev));
        }
    }
    if (shouldPost && m_hwnd && IsWindow(m_hwnd)) {
        PostMessageW(m_hwnd, WM_AIDEN_WS_EVENT, 0, 0);
    }
}

std::vector<WsIncomingEvent> WsClient::drainEvents() {
    std::vector<WsIncomingEvent> result;
    std::lock_guard<std::mutex> lock(m_inMutex);
    result.swap(m_inQueue);
    return result;
}

void WsClient::workerLoop() {
    HINTERNET hSession = WinHttpOpen(
        L"AIDEN-GlassHUD/1.0",
        WINHTTP_ACCESS_TYPE_NO_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0
    );
    if (!hSession) return;

    while (m_running.load()) {
        HINTERNET hConnect = WinHttpConnect(hSession, m_host.c_str(), m_port, 0);
        if (!hConnect) {
            Sleep(900);
            continue;
        }

        HINTERNET hRequest = WinHttpOpenRequest(
            hConnect,
            L"GET",
            L"/",
            nullptr,
            WINHTTP_NO_REFERER,
            WINHTTP_DEFAULT_ACCEPT_TYPES,
            0
        );
        if (!hRequest) {
            WinHttpCloseHandle(hConnect);
            Sleep(900);
            continue;
        }

        BOOL optOk = WinHttpSetOption(hRequest, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr, 0);
        BOOL reqOk = optOk && WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0);
        BOOL rspOk = reqOk && WinHttpReceiveResponse(hRequest, nullptr);

        HINTERNET hWebSocket = nullptr;
        if (rspOk) {
            hWebSocket = WinHttpWebSocketCompleteUpgrade(hRequest, 0);
        }
        WinHttpCloseHandle(hRequest);

        if (!hWebSocket) {
            WinHttpCloseHandle(hConnect);
            for (int i = 0; i < 12 && m_running.load(); ++i) Sleep(100);
            continue;
        }

        {
            std::lock_guard<std::mutex> lock(m_socketMutex);
            m_activeWebSocket = hWebSocket;
            m_connected.store(true);

            // Flush any queued messages
            std::lock_guard<std::mutex> qlock(m_outMutex);
            while (!m_outQueue.empty()) {
                const std::string& msg = m_outQueue.front();
                WinHttpWebSocketSend(
                    hWebSocket,
                    WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE,
                    (PVOID)msg.data(),
                    (DWORD)msg.size()
                );
                m_outQueue.pop_front();
            }
        }

        {
            WsIncomingEvent connEv;
            connEv.type = "_ws_connected";
            pushIncoming(std::move(connEv));
        }

        std::string accum;
        std::vector<char> chunk(16384);

        while (m_running.load()) {
            DWORD bytesRead = 0;
            WINHTTP_WEB_SOCKET_BUFFER_TYPE bufType = WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE;
            DWORD err = WinHttpWebSocketReceive(
                hWebSocket,
                chunk.data(),
                (DWORD)chunk.size(),
                &bytesRead,
                &bufType
            );
            if (err != NO_ERROR) {
                break;
            }
            if (bufType == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE) {
                break;
            }
            if (bufType == WINHTTP_WEB_SOCKET_UTF8_FRAGMENT_BUFFER_TYPE ||
                bufType == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) {
                accum.append(chunk.data(), bytesRead);
                if (bufType == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE) {
                    if (!accum.empty()) {
                        WsIncomingEvent ev = parseJsonMessage(accum);
                        if (!ev.type.empty()) {
                            pushIncoming(std::move(ev));
                        }
                        accum.clear();
                    }
                }
            }
        }

        m_connected.store(false);
        {
            std::lock_guard<std::mutex> lock(m_socketMutex);
            if (m_activeWebSocket == hWebSocket) {
                m_activeWebSocket = nullptr;
                WinHttpCloseHandle(hWebSocket);
            }
        }
        WinHttpCloseHandle(hConnect);

        {
            WsIncomingEvent discEv;
            discEv.type = "_ws_disconnected";
            pushIncoming(std::move(discEv));
        }

        for (int i = 0; i < 12 && m_running.load(); ++i) Sleep(100);
    }

    WinHttpCloseHandle(hSession);
}
