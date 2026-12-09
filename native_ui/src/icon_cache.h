#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d2d1_1.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <string>
#include <unordered_map>

class IconCache {
public:
    IconCache() = default;
    ~IconCache() { clear(); }

    void init(ID2D1DeviceContext* d2dContext);
    void clear();

    // Resolves a connector icon from either an explicit connector key or a status tag string
    ID2D1Bitmap* resolveConnectorIcon(const std::string& statusTag, const std::string& explicitConnector);

private:
    std::wstring findIconsDirectory() const;
    Microsoft::WRL::ComPtr<ID2D1Bitmap> loadPng(ID2D1DeviceContext* d2dContext, IWICImagingFactory* wic, const std::wstring& fullPath);

    std::unordered_map<std::string, Microsoft::WRL::ComPtr<ID2D1Bitmap>> m_icons;
};
