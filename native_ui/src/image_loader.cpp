#include "image_loader.h"
#include "app_state.h"

#include <objbase.h>
#include <wincodec.h>
#include <winhttp.h>

#include <algorithm>
#include <cstring>

using Microsoft::WRL::ComPtr;

namespace {

constexpr size_t kMaxImageBytes = 6 * 1024 * 1024; // 6 MB cap per remote image
constexpr UINT kMaxImageDim = 1024;

bool downloadHttpBytes(const std::wstring& urlW, std::vector<uint8_t>& outBytes) {
    outBytes.clear();
    if (urlW.size() < 8) return false;

    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t hostBuf[256] = {};
    wchar_t pathBuf[2048] = {};
    uc.lpszHostName = hostBuf;
    uc.dwHostNameLength = _countof(hostBuf);
    uc.lpszUrlPath = pathBuf;
    uc.dwUrlPathLength = _countof(pathBuf);

    if (!WinHttpCrackUrl(urlW.c_str(), (DWORD)urlW.size(), 0, &uc)) {
        return false;
    }
    if (uc.nScheme != INTERNET_SCHEME_HTTP && uc.nScheme != INTERNET_SCHEME_HTTPS) {
        return false;
    }

    HINTERNET hSession = WinHttpOpen(
        L"AIDEN-GlassHUD/1.0 (Windows; Direct2D Native Cards)",
        WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
        WINHTTP_NO_PROXY_NAME,
        WINHTTP_NO_PROXY_BYPASS,
        0
    );
    if (!hSession) return false;

    WinHttpSetTimeouts(hSession, 5000, 6000, 5000, 8000);

    HINTERNET hConnect = WinHttpConnect(hSession, hostBuf, uc.nPort, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        return false;
    }

    DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hRequest = WinHttpOpenRequest(
        hConnect,
        L"GET",
        pathBuf[0] ? pathBuf : L"/",
        nullptr,
        WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES,
        flags
    );
    if (!hRequest) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return false;
    }

    DWORD redirPolicy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(hRequest, WINHTTP_OPTION_REDIRECT_POLICY, &redirPolicy, sizeof(redirPolicy));

    bool ok = false;
    if (WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(hRequest, nullptr)) {
        DWORD statusCode = 0;
        DWORD statusSize = sizeof(statusCode);
        if (WinHttpQueryHeaders(
                hRequest,
                WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                WINHTTP_HEADER_NAME_BY_INDEX,
                &statusCode,
                &statusSize,
                WINHTTP_NO_HEADER_INDEX) &&
            statusCode >= 200 && statusCode < 300) {
            std::vector<uint8_t> buf(16384);
            while (true) {
                DWORD avail = 0;
                if (!WinHttpQueryDataAvailable(hRequest, &avail) || avail == 0) break;
                if (outBytes.size() + avail > kMaxImageBytes) {
                    outBytes.clear();
                    break;
                }
                if (avail > buf.size()) buf.resize(avail);
                DWORD readNow = 0;
                if (!WinHttpReadData(hRequest, buf.data(), avail, &readNow) || readNow == 0) break;
                outBytes.insert(outBytes.end(), buf.begin(), buf.begin() + readNow);
            }
            ok = !outBytes.empty();
        }
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return ok;
}

} // namespace

void AsyncImageCache::start(HWND notifyHwnd) {
    m_notifyHwnd = notifyHwnd;
    if (m_running.exchange(true)) return;
    // 3 lightweight workers so Spotify art + 3x3 OSM tiles load concurrently without blocking UI
    for (int i = 0; i < 3; ++i) {
        m_workers.emplace_back(&AsyncImageCache::workerLoop, this);
    }
}

void AsyncImageCache::shutdown() {
    if (m_running.exchange(false)) {
        m_cv.notify_all();
        for (auto& t : m_workers) {
            if (t.joinable()) t.join();
        }
        m_workers.clear();
    }
    clearBitmaps();
    std::lock_guard<std::mutex> lock(m_mutex);
    m_pendingUrls.clear();
    m_inFlight.clear();
    m_failed.clear();
    m_readyDecoded.clear();
}

void AsyncImageCache::clearBitmaps() {
    m_bitmaps.clear();
    m_lruOrder.clear();
}

AsyncImageCache::DecodedImage AsyncImageCache::fetchAndDecode(const std::string& url) {
    DecodedImage result;
    result.url = url;

    std::vector<uint8_t> rawBytes;
    if (!downloadHttpBytes(utf8_to_wide(url), rawBytes) || rawBytes.empty()) {
        return result;
    }

    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) {
        return result;
    }

    ComPtr<IWICStream> stream;
    if (FAILED(wic->CreateStream(&stream))) return result;
    if (FAILED(stream->InitializeFromMemory(rawBytes.data(), (DWORD)rawBytes.size()))) return result;

    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder))) {
        return result;
    }

    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) return result;

    UINT w = 0, h = 0;
    if (FAILED(frame->GetSize(&w, &h)) || w == 0 || h == 0) return result;

    ComPtr<IWICBitmapSource> source = frame;
    if (w > kMaxImageDim || h > kMaxImageDim) {
        double scale = std::min((double)kMaxImageDim / (double)w, (double)kMaxImageDim / (double)h);
        UINT nw = std::max(1u, (UINT)std::round(w * scale));
        UINT nh = std::max(1u, (UINT)std::round(h * scale));
        ComPtr<IWICBitmapScaler> scaler;
        if (SUCCEEDED(wic->CreateBitmapScaler(&scaler)) &&
            SUCCEEDED(scaler->Initialize(frame.Get(), nw, nh, WICBitmapInterpolationModeFant))) {
            source = scaler;
            w = nw;
            h = nh;
        }
    }

    ComPtr<IWICFormatConverter> converter;
    if (FAILED(wic->CreateFormatConverter(&converter))) return result;
    if (FAILED(converter->Initialize(
            source.Get(),
            GUID_WICPixelFormat32bppPBGRA,
            WICBitmapDitherTypeNone,
            nullptr,
            0.0,
            WICBitmapPaletteTypeCustom))) {
        return result;
    }

    UINT stride = w * 4;
    result.bgra.resize((size_t)stride * (size_t)h);
    if (FAILED(converter->CopyPixels(nullptr, stride, (UINT)result.bgra.size(), result.bgra.data()))) {
        result.bgra.clear();
        return result;
    }

    result.width = w;
    result.height = h;
    result.ok = true;
    return result;
}

void AsyncImageCache::workerLoop() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    while (m_running.load()) {
        std::string nextUrl;
        {
            std::unique_lock<std::mutex> lock(m_mutex);
            m_cv.wait(lock, [&]() { return !m_running.load() || !m_pendingUrls.empty(); });
            if (!m_running.load()) break;
            nextUrl = std::move(m_pendingUrls.front());
            m_pendingUrls.pop_front();
        }

        DecodedImage decoded = fetchAndDecode(nextUrl);

        bool notifyReady = false;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_inFlight.erase(nextUrl);
            if (decoded.ok) {
                if (m_readyDecoded.size() > 48) {
                    m_readyDecoded.erase(m_readyDecoded.begin());
                }
                m_readyDecoded[nextUrl] = std::move(decoded);
                m_readyVersion.fetch_add(1, std::memory_order_relaxed);
                notifyReady = true;
            } else {
                if (m_failed.size() > 128) m_failed.clear();
                m_failed.insert(nextUrl);
            }
        }
        if (notifyReady && m_notifyHwnd) {
            PostMessageW(m_notifyHwnd, WM_AIDEN_IMAGE_READY, 0, 0);
        }
    }

    CoUninitialize();
}

ID2D1Bitmap* AsyncImageCache::getOrRequest(const std::string& url, ID2D1DeviceContext* d2dContext) {
    if (url.empty() || !d2dContext) return nullptr;
    if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) return nullptr;

    auto bmpIt = m_bitmaps.find(url);
    if (bmpIt != m_bitmaps.end()) {
        return bmpIt->second.Get();
    }

    DecodedImage ready;
    bool hasReady = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto rIt = m_readyDecoded.find(url);
        if (rIt != m_readyDecoded.end()) {
            ready = std::move(rIt->second);
            m_readyDecoded.erase(rIt);
            hasReady = true;
        } else if (m_failed.count(url) == 0 && m_inFlight.count(url) == 0) {
            if (!m_running.load()) return nullptr;
            if (m_pendingUrls.size() < 48) {
                m_inFlight.insert(url);
                m_pendingUrls.push_back(url);
                m_cv.notify_one();
            }
        }
    }

    if (hasReady && ready.ok && !ready.bgra.empty()) {
        D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)
        );
        ComPtr<ID2D1Bitmap> bmp;
        if (SUCCEEDED(d2dContext->CreateBitmap(
                D2D1::SizeU(ready.width, ready.height),
                ready.bgra.data(),
                ready.width * 4,
                &props,
                &bmp))) {
            while (m_lruOrder.size() >= kMaxCachedBitmaps) {
                m_bitmaps.erase(m_lruOrder.front());
                m_lruOrder.pop_front();
            }
            m_lruOrder.push_back(url);
            ID2D1Bitmap* rawPtr = bmp.Get();
            m_bitmaps[url] = std::move(bmp);
            return rawPtr;
        }
    }

    return nullptr;
}
