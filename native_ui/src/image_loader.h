#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d2d1_1.h>
#include <wrl/client.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Zero-block async HTTPS image loader & WIC decoder for Spotify art, YouTube thumbs, and OSM map tiles.
// Network + WIC decoding runs on background worker threads; GPU ID2D1Bitmap creation happens lazily on UI thread.
class AsyncImageCache {
public:
    AsyncImageCache() = default;
    ~AsyncImageCache() { shutdown(); }

    void start(HWND notifyHwnd = nullptr);
    void shutdown();

    // Clears GPU D2D bitmaps (e.g. on device reset) while keeping thread pool intact.
    void clearBitmaps();

    // Returns cached ID2D1Bitmap* immediately if available, uploads newly decoded pixels if ready,
    // or queues an async fetch and returns nullptr while loading.
    ID2D1Bitmap* getOrRequest(const std::string& url, ID2D1DeviceContext* d2dContext);

    // Monotonic counter incremented on background threads whenever a decoded image becomes ready.
    uint64_t readyVersion() const { return m_readyVersion.load(std::memory_order_relaxed); }

private:
    struct DecodedImage {
        std::string url;
        UINT width = 0;
        UINT height = 0;
        std::vector<uint8_t> bgra; // 32bppPBGRA premultiplied
        bool ok = false;
    };

    void workerLoop();
    static DecodedImage fetchAndDecode(const std::string& url);

    std::atomic<bool> m_running{ false };
    std::atomic<uint64_t> m_readyVersion{ 0 };
    HWND m_notifyHwnd = nullptr;
    std::vector<std::thread> m_workers;

    std::mutex m_mutex;
    std::condition_variable m_cv;
    std::deque<std::string> m_pendingUrls;
    std::unordered_set<std::string> m_inFlight;
    std::unordered_set<std::string> m_failed;
    std::unordered_map<std::string, DecodedImage> m_readyDecoded;

    // UI-thread only cache
    std::unordered_map<std::string, Microsoft::WRL::ComPtr<ID2D1Bitmap>> m_bitmaps;
    std::deque<std::string> m_lruOrder;
    static constexpr size_t kMaxCachedBitmaps = 72;
};
