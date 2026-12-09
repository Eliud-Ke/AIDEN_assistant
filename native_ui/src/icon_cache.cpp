#include "icon_cache.h"

#include <algorithm>
#include <cctype>
#include <filesystem>

using Microsoft::WRL::ComPtr;
namespace fs = std::filesystem;

static std::string toLowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return (char)std::tolower(c);
    });
    return s;
}

void IconCache::clear() {
    m_icons.clear();
}

std::wstring IconCache::findIconsDirectory() const {
    wchar_t exePath[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    fs::path dir = fs::path(exePath).parent_path();

    // Search next to exe and walking upward into repo frontend/public/icons
    fs::path cur = dir;
    for (int depth = 0; depth < 7 && !cur.empty(); ++depth) {
        fs::path candidates[] = {
            cur / L"icons",
            cur / L"resources" / L"icons",
            cur / L"frontend" / L"public" / L"icons",
            cur / L"public" / L"icons",
        };
        for (const auto& c : candidates) {
            std::error_code ec;
            if (fs::exists(c / L"spotify.png", ec) || fs::exists(c / L"mail.png", ec)) {
                return c.wstring();
            }
        }
        cur = cur.parent_path();
    }
    return {};
}

ComPtr<ID2D1Bitmap> IconCache::loadPng(ID2D1DeviceContext* d2dContext, IWICImagingFactory* wic, const std::wstring& fullPath) {
    if (!d2dContext || !wic) return nullptr;

    ComPtr<IWICBitmapDecoder> decoder;
    if (FAILED(wic->CreateDecoderFromFilename(
            fullPath.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &decoder))) {
        return nullptr;
    }

    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(decoder->GetFrame(0, &frame))) {
        return nullptr;
    }

    ComPtr<IWICFormatConverter> converter;
    if (FAILED(wic->CreateFormatConverter(&converter))) {
        return nullptr;
    }

    if (FAILED(converter->Initialize(
            frame.Get(),
            GUID_WICPixelFormat32bppPBGRA,
            WICBitmapDitherTypeNone,
            nullptr,
            0.0,
            WICBitmapPaletteTypeCustom))) {
        return nullptr;
    }

    ComPtr<ID2D1Bitmap> bitmap;
    if (FAILED(d2dContext->CreateBitmapFromWicBitmap(converter.Get(), nullptr, &bitmap))) {
        return nullptr;
    }
    return bitmap;
}

void IconCache::init(ID2D1DeviceContext* d2dContext) {
    clear();
    if (!d2dContext) return;

    std::wstring iconsDir = findIconsDirectory();
    if (iconsDir.empty()) return;

    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) {
        return;
    }

    struct IconEntry { const char* key; const wchar_t* filename; };
    const IconEntry entries[] = {
        { "gmail",            L"mail.png" },
        { "spotify",          L"spotify.png" },
        { "google_calendar",  L"calendar.png" },
        { "notes_vault",      L"obsidian.png" },
        { "youtube_visual",   L"youtube.png" },
        { "file_system",      L"explorer.png" },
        { "antigravity_work", L"antigravity.png" },
    };

    fs::path base(iconsDir);
    for (const auto& entry : entries) {
        fs::path p = base / entry.filename;
        std::error_code ec;
        if (fs::exists(p, ec)) {
            auto bmp = loadPng(d2dContext, wic.Get(), p.wstring());
            if (bmp) {
                m_icons[entry.key] = bmp;
            }
        }
    }
}

ID2D1Bitmap* IconCache::resolveConnectorIcon(const std::string& statusTag, const std::string& explicitConnector) {
    auto lookup = [&](const std::string& key) -> ID2D1Bitmap* {
        auto it = m_icons.find(key);
        return (it != m_icons.end()) ? it->second.Get() : nullptr;
    };

    if (!explicitConnector.empty()) {
        std::string exp = toLowerAscii(explicitConnector);
        if (exp == "mail" || exp == "email") exp = "gmail";
        else if (exp == "calendar") exp = "google_calendar";
        else if (exp == "notes") exp = "notes_vault";
        else if (exp == "youtube") exp = "youtube_visual";
        else if (exp == "files") exp = "file_system";
        else if (exp == "antigravity" || exp == "agy") exp = "antigravity_work";
        if (auto* bmp = lookup(exp)) return bmp;
    }

    if (statusTag.empty()) return nullptr;
    std::string lower = toLowerAscii(statusTag);

    if (lower.find("gmail") != std::string::npos || lower.find("email") != std::string::npos ||
        lower.find("unread") != std::string::npos || lower.find("inbox") != std::string::npos ||
        lower.find("draft") != std::string::npos) {
        return lookup("gmail");
    }
    if (lower.find("spotify") != std::string::npos || lower.find("music") != std::string::npos) {
        return lookup("spotify");
    }
    if (lower.find("calendar") != std::string::npos) {
        return lookup("google_calendar");
    }
    if (lower.find("notes") != std::string::npos || lower.find("obsidian") != std::string::npos) {
        return lookup("notes_vault");
    }
    if (lower.find("youtube") != std::string::npos) {
        return lookup("youtube_visual");
    }
    if (lower.find("file") != std::string::npos || lower.find("explorer") != std::string::npos) {
        return lookup("file_system");
    }
    if (lower.find("antigravity") != std::string::npos || lower.find("agy") != std::string::npos ||
        lower.find("work mode") != std::string::npos) {
        return lookup("antigravity_work");
    }
    return nullptr;
}
