#include "cards_renderer.h"
#include "app_state.h"

#include <wrl/client.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <sstream>

using Microsoft::WRL::ComPtr;

namespace {

constexpr double kPi = 3.14159265358979323846;

bool ptInRect(float x, float y, const D2D1_RECT_F& r) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

std::string toLowerStr(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return (char)std::tolower(c);
    });
    return s;
}

float measureTextH(
    IDWriteFactory* fac,
    IDWriteTextFormat* fmt,
    const std::wstring& txt,
    float maxW,
    float* outW = nullptr,
    float maxH = 4000.0f
) {
    if (!fac || !fmt) {
        if (outW) *outW = 0.0f;
        return 18.0f;
    }
    std::wstring s = txt.empty() ? L" " : txt;
    ComPtr<IDWriteTextLayout> layout;
    if (SUCCEEDED(fac->CreateTextLayout(s.c_str(), (UINT32)s.size(), fmt, std::max(12.0f, maxW), maxH, &layout))) {
        DWRITE_TEXT_METRICS tm{};
        if (SUCCEEDED(layout->GetMetrics(&tm))) {
            if (outW) *outW = std::ceil(tm.widthIncludingTrailingWhitespace);
            return std::max(15.0f, std::ceil(tm.height));
        }
    }
    if (outW) *outW = 40.0f;
    return 18.0f;
}

void drawEllipsizedLine(
    ID2D1DeviceContext* ctx,
    IDWriteFactory* fac,
    IDWriteTextFormat* fmt,
    ID2D1SolidColorBrush* brush,
    const std::wstring& text,
    const D2D1_RECT_F& rect
) {
    if (!ctx || !fac || !fmt || !brush || text.empty()) return;
    float w = std::max(8.0f, rect.right - rect.left);
    float h = std::max(12.0f, rect.bottom - rect.top);

    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(fac->CreateTextLayout(text.c_str(), (UINT32)text.size(), fmt, w, h, &layout))) {
        return;
    }
    layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    ComPtr<IDWriteInlineObject> ellipsis;
    if (SUCCEEDED(fac->CreateEllipsisTrimmingSign(fmt, &ellipsis))) {
        DWRITE_TRIMMING trimming{ DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0 };
        layout->SetTrimming(&trimming, ellipsis.Get());
    }
    ctx->DrawTextLayout(D2D1::Point2F(rect.left, rect.top), layout.Get(), brush, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT | D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void drawGlassCardShell(ID2D1DeviceContext* ctx, ID2D1SolidColorBrush* brush, const D2D1_RECT_F& r, float radius) {
    brush->SetColor(D2D1::ColorF(0.06f, 0.08f, 0.13f, 0.24f));
    ctx->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), brush);

    brush->SetColor(D2D1::ColorF(0.88f, 0.92f, 1.0f, 0.12f));
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(r, radius, radius), brush, 0.9f);

    // Subtle Apple top/bottom specular rim catch
    brush->SetColor(D2D1::ColorF(0.95f, 0.98f, 1.0f, 0.22f));
    ctx->DrawLine(D2D1::Point2F(r.left + radius, r.top + 0.5f), D2D1::Point2F(r.right - radius, r.top + 0.5f), brush, 0.9f);
    brush->SetColor(D2D1::ColorF(0.86f, 0.92f, 1.0f, 0.12f));
    ctx->DrawLine(D2D1::Point2F(r.left + radius, r.bottom - 0.5f), D2D1::Point2F(r.right - radius, r.bottom - 0.5f), brush, 0.85f);
}

void drawBitmapCoverRounded(
    ID2D1DeviceContext* ctx,
    ID2D1Bitmap* bmp,
    const D2D1_RECT_F& dst,
    float radius,
    float focusY = 0.5f
) {
    if (!ctx || !bmp) return;
    D2D1_SIZE_F sz = bmp->GetSize();
    if (sz.width <= 0.5f || sz.height <= 0.5f) return;

    float dstW = std::max(1.0f, dst.right - dst.left);
    float dstH = std::max(1.0f, dst.bottom - dst.top);
    float srcAspect = sz.width / sz.height;
    float dstAspect = dstW / dstH;

    D2D1_RECT_F src = D2D1::RectF(0.0f, 0.0f, sz.width, sz.height);
    if (srcAspect > dstAspect) {
        float cropW = sz.height * dstAspect;
        float margin = (sz.width - cropW) * 0.5f;
        src.left = margin;
        src.right = sz.width - margin;
    } else {
        float cropH = sz.width / dstAspect;
        float margin = (sz.height - cropH) * std::clamp(focusY, 0.0f, 1.0f);
        src.top = margin;
        src.bottom = margin + cropH;
    }

    ComPtr<ID2D1Factory> fac;
    ctx->GetFactory(&fac);
    ComPtr<ID2D1RoundedRectangleGeometry> geom;
    if (fac && radius > 0.5f && SUCCEEDED(fac->CreateRoundedRectangleGeometry(D2D1::RoundedRect(dst, radius, radius), &geom))) {
        D2D1_LAYER_PARAMETERS1 lp = D2D1::LayerParameters1(
            dst, geom.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), 1.0f, nullptr, D2D1_LAYER_OPTIONS1_NONE
        );
        ctx->PushLayer(lp, nullptr);
        ctx->DrawBitmap(bmp, dst, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, src);
        ctx->PopLayer();
    } else {
        ctx->DrawBitmap(bmp, dst, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, src);
    }
}

void fillRoundedLinearGradient(
    ID2D1DeviceContext* ctx,
    const D2D1_RECT_F& r,
    float radius,
    D2D1_POINT_2F p0,
    D2D1_POINT_2F p1,
    const D2D1_GRADIENT_STOP* stops,
    UINT32 stopCount
) {
    ComPtr<ID2D1GradientStopCollection> coll;
    if (FAILED(ctx->CreateGradientStopCollection(stops, stopCount, &coll))) return;
    ComPtr<ID2D1LinearGradientBrush> grad;
    if (FAILED(ctx->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(p0, p1), coll.Get(), &grad))) return;
    ctx->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), grad.Get());
}

void drawPlayTriangle(ID2D1DeviceContext* ctx, ID2D1SolidColorBrush* brush, float cx, float cy, float size) {
    ComPtr<ID2D1Factory> fac;
    ctx->GetFactory(&fac);
    if (!fac) return;
    ComPtr<ID2D1PathGeometry> path;
    if (FAILED(fac->CreatePathGeometry(&path))) return;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(path->Open(&sink))) return;

    float halfH = size * 0.54f;
    float left = cx - size * 0.36f;
    float right = cx + size * 0.54f;
    sink->BeginFigure(D2D1::Point2F(left, cy - halfH), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(D2D1::Point2F(right, cy));
    sink->AddLine(D2D1::Point2F(left, cy + halfH));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->Close();
    ctx->FillGeometry(path.Get(), brush);
}

void drawWeatherVectorIcon(
    ID2D1DeviceContext* ctx,
    ID2D1SolidColorBrush* brush,
    const std::string& key,
    float cx,
    float cy,
    float scale
) {
    auto drawCloud = [&](float ox, float oy, float s, D2D1_COLOR_F col) {
        brush->SetColor(col);
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(ox - 7.5f * s, oy + 3.0f * s), 7.0f * s, 6.2f * s), brush);
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(ox + 0.5f * s, oy - 2.0f * s), 9.2f * s, 8.6f * s), brush);
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(ox + 9.0f * s, oy + 3.2f * s), 6.5f * s, 5.8f * s), brush);
        ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(ox - 10.5f * s, oy + 2.0f * s, ox + 11.5f * s, oy + 9.2f * s), 4.0f * s, 4.0f * s), brush);
    };

    if (key == "sunny") {
        brush->SetColor(D2D1::ColorF(1.0f, 0.86f, 0.34f, 0.28f));
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 17.0f * scale, 17.0f * scale), brush);
        brush->SetColor(D2D1::ColorF(1.0f, 0.88f, 0.38f, 0.98f));
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 8.6f * scale, 8.6f * scale), brush);
        for (int i = 0; i < 8; ++i) {
            float ang = (float)i * (float)(kPi / 4.0);
            float x0 = cx + std::cos(ang) * 11.6f * scale;
            float y0 = cy + std::sin(ang) * 11.6f * scale;
            float x1 = cx + std::cos(ang) * 15.6f * scale;
            float y1 = cy + std::sin(ang) * 15.6f * scale;
            ctx->DrawLine(D2D1::Point2F(x0, y0), D2D1::Point2F(x1, y1), brush, 2.0f * scale);
        }
        return;
    }

    if (key == "clear-night") {
        brush->SetColor(D2D1::ColorF(0.86f, 0.92f, 1.0f, 0.96f));
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx - 1.0f * scale, cy), 9.8f * scale, 9.8f * scale), brush);
        // Carve crescent shadow
        brush->SetColor(D2D1::ColorF(0.08f, 0.11f, 0.24f, 0.96f));
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + 4.4f * scale, cy - 2.6f * scale), 8.6f * scale, 8.6f * scale), brush);
        // Two little stars
        brush->SetColor(D2D1::ColorF(1.0f, 0.96f, 0.82f, 0.92f));
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + 10.5f * scale, cy - 8.5f * scale), 1.8f * scale, 1.8f * scale), brush);
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + 13.5f * scale, cy - 1.5f * scale), 1.2f * scale, 1.2f * scale), brush);
        return;
    }

    if (key == "windy" || key == "sandstorm") {
        brush->SetColor(key == "sandstorm" ? D2D1::ColorF(1.0f, 0.88f, 0.56f, 0.95f) : D2D1::ColorF(0.92f, 0.97f, 1.0f, 0.95f));
        ctx->DrawLine(D2D1::Point2F(cx - 13.0f * scale, cy - 5.0f * scale), D2D1::Point2F(cx + 9.0f * scale, cy - 5.0f * scale), brush, 2.2f * scale);
        ctx->DrawLine(D2D1::Point2F(cx - 15.0f * scale, cy + 1.0f * scale), D2D1::Point2F(cx + 14.0f * scale, cy + 1.0f * scale), brush, 2.2f * scale);
        ctx->DrawLine(D2D1::Point2F(cx - 10.0f * scale, cy + 7.0f * scale), D2D1::Point2F(cx + 6.0f * scale, cy + 7.0f * scale), brush, 2.2f * scale);
        return;
    }

    // Cloud-based weather icons
    bool isNight = (key.find("night") != std::string::npos);
    if (key == "cloudy") {
        brush->SetColor(D2D1::ColorF(1.0f, 0.85f, 0.34f, 0.94f));
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + 6.5f * scale, cy - 6.5f * scale), 6.2f * scale, 6.2f * scale), brush);
    } else if (key == "cloudy-night") {
        brush->SetColor(D2D1::ColorF(0.84f, 0.90f, 1.0f, 0.86f));
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + 7.5f * scale, cy - 6.8f * scale), 5.6f * scale, 5.6f * scale), brush);
    }

    drawCloud(cx, cy - 1.5f * scale, scale, isNight ? D2D1::ColorF(0.86f, 0.90f, 0.98f, 0.92f) : D2D1::ColorF(0.98f, 0.99f, 1.0f, 0.96f));

    if (key.find("rain") != std::string::npos) {
        brush->SetColor(D2D1::ColorF(0.62f, 0.88f, 1.0f, 0.95f));
        for (int i = -1; i <= 1; ++i) {
            float rx = cx + (float)i * 6.2f * scale;
            ctx->DrawLine(D2D1::Point2F(rx, cy + 9.5f * scale), D2D1::Point2F(rx - 2.2f * scale, cy + 15.2f * scale), brush, 2.0f * scale);
        }
    } else if (key.find("thunderstorm") != std::string::npos) {
        brush->SetColor(D2D1::ColorF(1.0f, 0.86f, 0.32f, 0.98f));
        ctx->DrawLine(D2D1::Point2F(cx + 1.0f * scale, cy + 7.5f * scale), D2D1::Point2F(cx - 2.8f * scale, cy + 13.2f * scale), brush, 2.2f * scale);
        ctx->DrawLine(D2D1::Point2F(cx - 2.8f * scale, cy + 13.2f * scale), D2D1::Point2F(cx + 1.8f * scale, cy + 13.2f * scale), brush, 2.2f * scale);
        ctx->DrawLine(D2D1::Point2F(cx + 1.8f * scale, cy + 13.2f * scale), D2D1::Point2F(cx - 1.5f * scale, cy + 19.0f * scale), brush, 2.2f * scale);
    } else if (key.find("snow") != std::string::npos) {
        brush->SetColor(D2D1::ColorF(0.94f, 0.98f, 1.0f, 0.96f));
        for (int i = -1; i <= 1; ++i) {
            float sx = cx + (float)i * 6.5f * scale;
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(sx, cy + 12.8f * scale), 2.0f * scale, 2.0f * scale), brush);
        }
    } else if (key.find("fog") != std::string::npos) {
        brush->SetColor(D2D1::ColorF(0.88f, 0.92f, 0.98f, 0.78f));
        ctx->DrawLine(D2D1::Point2F(cx - 11.0f * scale, cy + 11.0f * scale), D2D1::Point2F(cx + 11.0f * scale, cy + 11.0f * scale), brush, 1.9f * scale);
        ctx->DrawLine(D2D1::Point2F(cx - 8.0f * scale, cy + 14.8f * scale), D2D1::Point2F(cx + 8.0f * scale, cy + 14.8f * scale), brush, 1.9f * scale);
    }
}

std::string makeInitials(const std::string& name) {
    std::string out;
    bool next = true;
    for (unsigned char c : name) {
        if (std::isspace(c)) {
            next = true;
        } else if (next && std::isalnum(c)) {
            out.push_back((char)std::toupper(c));
            next = false;
            if (out.size() >= 2) break;
        }
    }
    return out.empty() ? "GM" : out;
}

std::string sanitizeUrl(const std::string& url, const std::string& fallback) {
    if (url.rfind("https://", 0) == 0 || url.rfind("http://", 0) == 0) return url;
    return fallback;
}

} // namespace

void NativeCardHost::clear() {
    m_cards.clear();
    m_hits.clear();
    m_totalHeight = 0.0f;
    m_hoverHitIdx = -1;
    m_draggingSliderIdx = -1;
}

bool NativeCardHost::addCardJson(
    const std::string& cardType,
    const std::string& utf8Json,
    float contentWidth,
    const CardRenderResources& res
) {
    mini_json::Value root;
    if (!mini_json::parse(utf8Json, root) || !root.isObject()) {
        return false;
    }

    CardEntry entry;
    std::string ct = toLowerStr(cardType);

    if (ct == "weather") {
        entry.kind = CardKind::Weather;
        entry.weather.location = root.getString("location", "Weather");
        entry.weather.temp = root.getNumber("temp", 0.0);
        entry.weather.hasHighLow = root.has("tempHigh") && root.has("tempLow");
        entry.weather.tempHigh = root.getNumber("tempHigh", entry.weather.temp);
        entry.weather.tempLow = root.getNumber("tempLow", entry.weather.temp);
        entry.weather.unit = root.getString("unit", "C");
        entry.weather.condition = root.getString("condition", "Clear");
        entry.weather.isDay = root.getBool("isDay", true);
        std::string ck = toLowerStr(root.getString("conditionKey", "cloudy"));
        if (!entry.weather.isDay) {
            if (ck == "sunny" || ck == "clear") ck = "clear-night";
            else if (ck.find("-night") == std::string::npos) ck += "-night";
        }
        entry.weather.conditionKey = ck;
    } else if (ct == "system_slider") {
        entry.kind = CardKind::SystemSlider;
        std::string st = toLowerStr(root.getString("type", "volume"));
        entry.slider.type = (st == "brightness") ? "brightness" : "volume";
        entry.slider.level = std::clamp((int)std::round(root.getNumber("level", 50.0)), 0, 100);
        entry.slider.muted = root.getBool("muted", false);
    } else if (ct == "location") {
        entry.kind = CardKind::Location;
        entry.location.lat = root.getNumber("lat", 0.0);
        entry.location.lon = root.getNumber("lon", 0.0);
        entry.location.title = root.getString("title", "");
        if (entry.location.title.empty()) {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "%.4f, %.4f", entry.location.lat, entry.location.lon);
            entry.location.title = buf;
        }
        entry.location.zoom = 15;
    } else if (ct == "calendar") {
        entry.kind = CardKind::Calendar;
        entry.calendar.mode = toLowerStr(root.getString("mode", "agenda"));
        entry.calendar.label = root.getString("label", "Today");
        entry.calendar.count = (int)root.getNumber("count", 0.0);
        entry.calendar.query = root.getString("query", "");
        entry.calendar.oldTime = root.getString("oldTime", "");
        entry.calendar.newTime = root.getString("newTime", "");
        entry.calendar.timeWindow = root.getString("timeWindow", "");
        entry.calendar.isFree = root.getBool("isFree", true);
        entry.calendar.suggestedSlot = root.getString("suggestedSlot", "");

        auto parseEv = [](const mini_json::Value& v) -> CalendarEventItem {
            CalendarEventItem ev;
            ev.id = v.getString("id");
            ev.summary = v.getString("summary", "Scheduled Event");
            ev.time = v.getString("time", "");
            ev.date = v.getString("date", "");
            ev.weekday = v.getString("weekday", "");
            ev.dayNumber = v.getString("dayNumber", "");
            ev.month = v.getString("month", "");
            ev.location = v.getString("location", "");
            ev.meetLink = v.getString("meetLink", "");
            ev.htmlLink = v.getString("htmlLink", "");
            ev.duration = v.getString("duration", "");
            ev.isAllDay = v.getBool("isAllDay", false);
            return ev;
        };

        if (const mini_json::Value* evObj = root.get("event"); evObj && evObj->isObject()) {
            entry.calendar.singleEvent = parseEv(*evObj);
            entry.calendar.hasSingleEvent = true;
        }
        if (const mini_json::Value* evs = root.get("events"); evs && evs->isArray()) {
            for (size_t i = 0; i < evs->arrVal.size() && i < 8; ++i) {
                if (evs->arrVal[i].isObject()) {
                    entry.calendar.events.push_back(parseEv(evs->arrVal[i]));
                }
            }
        }
        if (const mini_json::Value* confs = root.get("conflicts"); confs && confs->isArray()) {
            for (size_t i = 0; i < confs->arrVal.size() && i < 5; ++i) {
                if (confs->arrVal[i].isObject()) {
                    CalendarConflictItem ci;
                    ci.summary = confs->arrVal[i].getString("summary");
                    ci.time = confs->arrVal[i].getString("time");
                    ci.location = confs->arrVal[i].getString("location");
                    entry.calendar.conflicts.push_back(std::move(ci));
                }
            }
        }
    } else if (ct == "gmail") {
        entry.kind = CardKind::Gmail;
        entry.gmail.mode = toLowerStr(root.getString("mode", "unread"));
        entry.gmail.count = (int)root.getNumber("count", 0.0);
        entry.gmail.subtitle = root.getString("subtitle", "");
        entry.gmail.query = root.getString("query", "");
        entry.gmail.id = root.getString("id", "");
        entry.gmail.sender = root.getString("sender", "Sender");
        entry.gmail.email = root.getString("email", "");
        entry.gmail.date = root.getString("date", "");
        entry.gmail.subject = root.getString("subject", "(No Subject)");
        entry.gmail.summary = root.getString("summary", "");
        entry.gmail.avatar = root.getString("avatar", "");

        if (const mini_json::Value* ems = root.get("emails"); ems && ems->isArray()) {
            for (size_t i = 0; i < ems->arrVal.size() && i < 6; ++i) {
                if (ems->arrVal[i].isObject()) {
                    const auto& e = ems->arrVal[i];
                    GmailEmailItem item;
                    item.id = e.getString("id");
                    item.sender = e.getString("sender", "Unknown");
                    item.email = e.getString("email");
                    item.time = e.getString("time");
                    item.subject = e.getString("subject", "(No Subject)");
                    item.snippet = e.getString("snippet");
                    item.unread = e.getBool("unread", entry.gmail.mode == "unread");
                    entry.gmail.emails.push_back(std::move(item));
                }
            }
        }
        if (entry.gmail.count <= 0) entry.gmail.count = (int)entry.gmail.emails.size();
    } else if (ct == "spotify_tracks") {
        entry.kind = CardKind::SpotifyTracks;
        entry.spotify.headerTitle = "Spotify Songs";
        entry.spotify.itemType = "track";
        if (const mini_json::Value* arr = root.get("tracks"); arr && arr->isArray()) {
            for (size_t i = 0; i < arr->arrVal.size() && i < 5; ++i) {
                if (!arr->arrVal[i].isObject()) continue;
                const auto& t = arr->arrVal[i];
                SpotifyMediaItem it;
                it.id = t.getString("id");
                it.name = t.getString("name", "Track");
                std::string artists = t.getString("artists");
                std::string dur = t.getString("duration");
                it.subtitle = "Song • " + artists;
                it.meta = dur;
                it.image = t.getString("image");
                it.spotifyUrl = t.getString("spotifyUrl");
                it.explicitFlag = t.getBool("explicit", false);
                if (!it.id.empty()) entry.spotify.items.push_back(std::move(it));
            }
        }
        if (entry.spotify.items.empty()) return false;
    } else if (ct == "spotify_artist") {
        entry.kind = CardKind::SpotifyArtist;
        entry.spotify.headerTitle = "Spotify Artist";
        entry.spotify.itemType = "artist";
        SpotifyMediaItem it;
        it.id = root.getString("artistId", root.getString("id"));
        it.name = root.getString("name", "Artist");
        it.image = root.getString("image");
        it.spotifyUrl = root.getString("spotifyUrl");
        entry.spotify.verified = root.getBool("verified", true);
        std::string ml = root.getString("monthlyListeners");
        std::string fl = root.getString("followers");
        entry.spotify.artistListeners = !ml.empty() ? ml : (!fl.empty() ? fl : "Popular on Spotify");
        std::string g = root.getString("genres");
        entry.spotify.artistGenres = (g != "Music") ? g : "";
        if (it.id.empty() && it.name.empty()) return false;
        entry.spotify.items.push_back(std::move(it));
    } else if (ct == "spotify_albums") {
        entry.kind = CardKind::SpotifyAlbums;
        entry.spotify.headerTitle = "Spotify Albums";
        entry.spotify.itemType = "album";
        if (const mini_json::Value* arr = root.get("albums"); arr && arr->isArray()) {
            for (size_t i = 0; i < arr->arrVal.size() && i < 5; ++i) {
                if (!arr->arrVal[i].isObject()) continue;
                const auto& a = arr->arrVal[i];
                SpotifyMediaItem it;
                it.id = a.getString("id");
                it.name = a.getString("name", "Album");
                std::string artists = a.getString("artists");
                std::string year = a.getString("year");
                int trks = (int)a.getNumber("totalTracks", 0.0);
                it.subtitle = "Album • " + artists;
                if (!year.empty()) it.subtitle += " • " + year;
                if (trks > 0) it.meta = std::to_string(trks) + " tracks";
                it.image = a.getString("image");
                it.spotifyUrl = a.getString("spotifyUrl");
                if (!it.id.empty()) entry.spotify.items.push_back(std::move(it));
            }
        }
        if (entry.spotify.items.empty()) return false;
    } else if (ct == "spotify_playlists" || ct == "spotify_library_playlists") {
        bool isLib = (ct == "spotify_library_playlists");
        std::string libMode = toLowerStr(root.getString("mode", "list"));
        entry.kind = isLib ? CardKind::SpotifyLibraryPlaylists : CardKind::SpotifyPlaylists;
        entry.spotify.headerTitle = isLib ? (libMode == "search" ? "Your Library" : "Your Playlists") : "Spotify Playlists";
        entry.spotify.itemType = "playlist";
        entry.spotify.showShuffle = true;
        entry.spotify.listOnly = (isLib && libMode != "search");
        entry.spotify.totalCount = (int)root.getNumber("total", 0.0);

        if (const mini_json::Value* arr = root.get("playlists"); arr && arr->isArray()) {
            size_t cap = entry.spotify.listOnly ? 6 : 5;
            for (size_t i = 0; i < arr->arrVal.size() && i < cap; ++i) {
                if (!arr->arrVal[i].isObject()) continue;
                const auto& p = arr->arrVal[i];
                SpotifyMediaItem it;
                it.id = p.getString("id");
                it.name = p.getString("name", "Playlist");
                std::string owner = p.getString("owner");
                if (p.has("isOwner")) {
                    it.subtitle = p.getBool("isOwner") ? "Made by you" : (owner.empty() ? "Saved playlist" : "Saved • By " + owner);
                } else {
                    it.subtitle = owner.empty() ? "Spotify Playlist" : "By " + owner;
                }
                int trks = (int)p.getNumber("totalTracks", 0.0);
                if (trks > 0) it.meta = std::to_string(trks) + " tracks";
                it.image = p.getString("image");
                it.spotifyUrl = p.getString("spotifyUrl");
                if (!it.id.empty()) entry.spotify.items.push_back(std::move(it));
            }
        }
        if (entry.spotify.items.empty()) return false;
        if (entry.spotify.totalCount <= 0) entry.spotify.totalCount = (int)entry.spotify.items.size();
    } else if (ct == "youtube") {
        entry.kind = CardKind::YouTube;
        entry.youtube.mode = toLowerStr(root.getString("mode", "search"));
        entry.youtube.query = root.getString("query", "");
        const mini_json::Value* arr = root.get("videos");
        if (arr && arr->isArray()) {
            for (size_t i = 0; i < arr->arrVal.size() && i < 4; ++i) {
                if (!arr->arrVal[i].isObject()) continue;
                const auto& v = arr->arrVal[i];
                YouTubeVideoItem item;
                item.videoId = v.getString("videoId");
                item.title = v.getString("title", "YouTube Video");
                item.channel = v.getString("channel", "YouTube");
                item.duration = v.getString("duration");
                item.views = v.getString("views");
                item.published = v.getString("published");
                item.thumb = v.getString("thumb");
                if (item.thumb.empty() && !item.videoId.empty()) {
                    item.thumb = "https://i.ytimg.com/vi/" + item.videoId + "/hqdefault.jpg";
                }
                item.url = v.getString("url");
                if (item.url.empty() && !item.videoId.empty()) {
                    item.url = "https://www.youtube.com/watch?v=" + item.videoId;
                }
                if (!item.videoId.empty() || !item.url.empty()) {
                    entry.youtube.videos.push_back(std::move(item));
                }
            }
        }
        if (entry.youtube.videos.empty()) return false;
    } else {
        return false;
    }

    if (m_cards.size() >= 3) {
        m_cards.erase(m_cards.begin());
    }
    m_cards.push_back(std::move(entry));
    relayout(contentWidth, res);
    return true;
}

void NativeCardHost::prefetchImages(ID2D1DeviceContext* ctx, const CardRenderResources& res) const {
    if (!ctx || !res.imageCache) return;
    for (const auto& c : m_cards) {
        if (c.kind == CardKind::Location) {
            int z = std::clamp(c.location.zoom, 11, 18);
            double n = (double)(1 << z);
            double latRad = std::clamp(c.location.lat, -85.0511, 85.0511) * kPi / 180.0;
            double txF = (c.location.lon + 180.0) / 360.0 * n;
            double tyF = (1.0 - std::log(std::tan(latRad) + 1.0 / std::cos(latRad)) / kPi) / 2.0 * n;
            int txCenter = (int)std::floor(txF);
            int tyCenter = (int)std::floor(tyF);
            int maxTile = (1 << z);
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    int tx = ((txCenter + dx) % maxTile + maxTile) % maxTile;
                    int ty = tyCenter + dy;
                    if (ty < 0 || ty >= maxTile) continue;
                    char urlBuf[128];
                    std::snprintf(urlBuf, sizeof(urlBuf), "https://tile.openstreetmap.org/%d/%d/%d.png", z, tx, ty);
                    res.imageCache->getOrRequest(urlBuf, ctx);
                }
            }
        } else if (c.kind == CardKind::YouTube) {
            for (const auto& v : c.youtube.videos) {
                if (!v.thumb.empty()) res.imageCache->getOrRequest(v.thumb, ctx);
            }
        } else if (c.kind == CardKind::SpotifyTracks ||
                   c.kind == CardKind::SpotifyArtist ||
                   c.kind == CardKind::SpotifyAlbums ||
                   c.kind == CardKind::SpotifyPlaylists ||
                   c.kind == CardKind::SpotifyLibraryPlaylists) {
            for (const auto& it : c.spotify.items) {
                if (!it.image.empty()) res.imageCache->getOrRequest(it.image, ctx);
            }
        }
    }
}

float NativeCardHost::measureCard(const CardEntry& c, float w, const CardRenderResources& res) const {
    switch (c.kind) {
        case CardKind::Weather:
            return 136.0f;
        case CardKind::SystemSlider:
            return 78.0f;
        case CardKind::Location:
            return 204.0f;
        case CardKind::Calendar: {
            const auto& cal = c.calendar;
            float h = 50.0f; // Header + padding
            if (cal.mode == "created" || cal.mode == "updated" || cal.mode == "deleted") {
                h += 88.0f;
                if (cal.hasSingleEvent && !cal.singleEvent.meetLink.empty()) h += 38.0f;
            } else if (cal.mode == "availability") {
                h += 42.0f;
                if (!cal.isFree) {
                    h += (float)std::min<size_t>(cal.conflicts.size(), 4) * 44.0f;
                    if (!cal.suggestedSlot.empty()) h += 44.0f;
                }
            } else {
                if (cal.events.empty()) {
                    h += 48.0f;
                } else {
                    size_t shown = std::min<size_t>(cal.events.size(), 6);
                    h += (float)shown * 52.0f + 8.0f;
                }
            }
            return std::max(108.0f, h);
        }
        case CardKind::Gmail: {
            const auto& gm = c.gmail;
            if (gm.mode == "read") {
                float sumH = measureTextH(res.dwriteFactory, res.bodyFormat, utf8_to_wide(gm.summary), std::max(120.0f, w - 44.0f));
                return 52.0f + 46.0f + 28.0f + std::min(140.0f, sumH + 14.0f) + 48.0f;
            }
            if (gm.emails.empty()) return 104.0f;
            size_t shown = std::min<size_t>(gm.emails.size(), 5);
            return 52.0f + (float)shown * 60.0f + 10.0f;
        }
        case CardKind::SpotifyArtist:
            return 184.0f;
        case CardKind::SpotifyTracks:
        case CardKind::SpotifyAlbums:
        case CardKind::SpotifyPlaylists:
        case CardKind::SpotifyLibraryPlaylists: {
            const auto& sp = c.spotify;
            float h = 44.0f; // top bar
            if (sp.listOnly) {
                size_t rows = std::min<size_t>(sp.items.size(), 6);
                h += (float)rows * 50.0f + 10.0f;
            } else {
                h += 76.0f; // hero card
                size_t rem = sp.items.size() > 1 ? std::min<size_t>(sp.items.size() - 1, 4) : 0;
                if (rem > 0) {
                    h += 24.0f + (float)rem * 48.0f;
                }
                h += 10.0f;
            }
            return h;
        }
        case CardKind::YouTube: {
            float thumbH = std::round(std::clamp(w * 9.0f / 16.0f, 168.0f, 226.0f));
            return thumbH + 118.0f;
        }
    }
    return 100.0f;
}

void NativeCardHost::collectCardHits(int cardIdx, const CardEntry& c, float x, float y, float w, const CardRenderResources& res) {
    (void)res;
    switch (c.kind) {
        case CardKind::Weather:
            break;

        case CardKind::SystemSlider: {
            if (c.slider.type == "volume") {
                HitRegion muteHit;
                muteHit.type = HitRegion::ActionType::SliderMuteToggle;
                muteHit.cardIdx = cardIdx;
                muteHit.rect = D2D1::RectF(x + 12.0f, y + 18.0f, x + 52.0f, y + 60.0f);
                m_hits.push_back(std::move(muteHit));
            }
            HitRegion trHit;
            trHit.type = HitRegion::ActionType::SliderTrack;
            trHit.cardIdx = cardIdx;
            trHit.trackRect = D2D1::RectF(x + 62.0f, y + 40.0f, x + w - 18.0f, y + 54.0f);
            trHit.rect = D2D1::RectF(x + 56.0f, y + 26.0f, x + w - 12.0f, y + 68.0f);
            m_hits.push_back(std::move(trHit));
            break;
        }

        case CardKind::Location: {
            char mapUrl[160];
            std::snprintf(mapUrl, sizeof(mapUrl), "https://www.google.com/maps?q=%.6f,%.6f", c.location.lat, c.location.lon);
            HitRegion pillHit;
            pillHit.type = HitRegion::ActionType::OpenUrl;
            pillHit.cardIdx = cardIdx;
            pillHit.strParam1 = mapUrl;
            pillHit.rect = D2D1::RectF(x + 12.0f, y + 12.0f, x + std::min(w - 24.0f, 260.0f), y + 42.0f);
            m_hits.push_back(std::move(pillHit));

            float bx = x + w - 42.0f;
            float by = y + c.height - 102.0f;
            auto addCtrl = [&](HitRegion::ActionType t, float top) {
                HitRegion hr;
                hr.type = t;
                hr.cardIdx = cardIdx;
                hr.rect = D2D1::RectF(bx, top, bx + 30.0f, top + 28.0f);
                m_hits.push_back(std::move(hr));
            };
            addCtrl(HitRegion::ActionType::MapZoomIn, by);
            addCtrl(HitRegion::ActionType::MapZoomOut, by + 30.0f);
            addCtrl(HitRegion::ActionType::MapRecenter, by + 62.0f);
            break;
        }

        case CardKind::Calendar: {
            const auto& cal = c.calendar;
            // Top-right Open Calendar button
            HitRegion openCal;
            openCal.type = HitRegion::ActionType::OpenUrl;
            openCal.cardIdx = cardIdx;
            openCal.strParam1 = "https://calendar.google.com";
            openCal.rect = D2D1::RectF(x + w - 118.0f, y + 11.0f, x + w - 12.0f, y + 36.0f);
            m_hits.push_back(std::move(openCal));

            if (cal.mode == "created" || cal.mode == "updated" || cal.mode == "deleted") {
                if (cal.hasSingleEvent) {
                    const auto& ev = cal.singleEvent;
                    if (!ev.meetLink.empty()) {
                        HitRegion mh;
                        mh.type = HitRegion::ActionType::OpenUrl;
                        mh.cardIdx = cardIdx;
                        mh.strParam1 = sanitizeUrl(ev.meetLink, "https://calendar.google.com");
                        mh.rect = D2D1::RectF(x + 14.0f, y + c.height - 44.0f, x + 152.0f, y + c.height - 12.0f);
                        m_hits.push_back(std::move(mh));
                    }
                    if (!ev.htmlLink.empty()) {
                        HitRegion eh;
                        eh.type = HitRegion::ActionType::OpenUrl;
                        eh.cardIdx = cardIdx;
                        eh.strParam1 = sanitizeUrl(ev.htmlLink, "https://calendar.google.com");
                        eh.rect = D2D1::RectF(x + 14.0f, y + 48.0f, x + w - 14.0f, y + 124.0f);
                        m_hits.push_back(std::move(eh));
                    }
                }
            } else if (cal.mode == "availability") {
                if (!cal.isFree && !cal.suggestedSlot.empty()) {
                    HitRegion book;
                    book.type = HitRegion::ActionType::SendCommand;
                    book.cardIdx = cardIdx;
                    book.strParam1 = "Book the suggested calendar slot: " + cal.suggestedSlot;
                    book.rect = D2D1::RectF(x + 14.0f, y + c.height - 44.0f, x + w - 14.0f, y + c.height - 12.0f);
                    m_hits.push_back(std::move(book));
                }
            } else {
                float curY = y + 48.0f;
                size_t shown = std::min<size_t>(cal.events.size(), 6);
                for (size_t i = 0; i < shown; ++i) {
                    const auto& ev = cal.events[i];
                    if (!ev.meetLink.empty()) {
                        HitRegion mh;
                        mh.type = HitRegion::ActionType::OpenUrl;
                        mh.cardIdx = cardIdx;
                        mh.intParam = (int)i;
                        mh.strParam1 = sanitizeUrl(ev.meetLink, "https://calendar.google.com");
                        mh.rect = D2D1::RectF(x + w - 82.0f, curY + 10.0f, x + w - 18.0f, curY + 36.0f);
                        m_hits.push_back(std::move(mh));
                    }
                    HitRegion rowHit;
                    rowHit.type = HitRegion::ActionType::OpenUrl;
                    rowHit.cardIdx = cardIdx;
                    rowHit.intParam = (int)i;
                    rowHit.strParam1 = sanitizeUrl(!ev.htmlLink.empty() ? ev.htmlLink : ev.meetLink, "https://calendar.google.com");
                    rowHit.rect = D2D1::RectF(x + 12.0f, curY, x + w - 12.0f, curY + 46.0f);
                    m_hits.push_back(std::move(rowHit));
                    curY += 52.0f;
                }
            }
            break;
        }

        case CardKind::Gmail: {
            const auto& gm = c.gmail;
            std::string openUrl = (!gm.id.empty() && gm.mode == "read")
                ? ("https://mail.google.com/mail/u/0/#inbox/" + gm.id)
                : "https://mail.google.com/mail/u/0/#inbox";
            HitRegion openBtn;
            openBtn.type = HitRegion::ActionType::OpenUrl;
            openBtn.cardIdx = cardIdx;
            openBtn.strParam1 = openUrl;
            openBtn.rect = D2D1::RectF(x + w - 118.0f, y + 11.0f, x + w - 12.0f, y + 36.0f);
            m_hits.push_back(std::move(openBtn));

            if (gm.mode == "read") {
                float btnY = y + c.height - 42.0f;
                float btnW = (w - 36.0f) * 0.5f;
                HitRegion replyHit;
                replyHit.type = HitRegion::ActionType::SendCommand;
                replyHit.cardIdx = cardIdx;
                replyHit.intParam = 1;
                replyHit.strParam1 = "Help me draft a reply to the email from " + gm.sender + " (ID: " + gm.id + ")";
                replyHit.rect = D2D1::RectF(x + 14.0f, btnY, x + 14.0f + btnW, btnY + 30.0f);
                m_hits.push_back(std::move(replyHit));

                HitRegion archHit;
                archHit.type = HitRegion::ActionType::SendCommand;
                archHit.cardIdx = cardIdx;
                archHit.intParam = 2;
                archHit.strParam1 = "Archive the email from " + gm.sender + " (ID: " + gm.id + ")";
                archHit.rect = D2D1::RectF(x + 22.0f + btnW, btnY, x + w - 14.0f, btnY + 30.0f);
                m_hits.push_back(std::move(archHit));
            } else {
                float curY = y + 48.0f;
                size_t shown = std::min<size_t>(gm.emails.size(), 5);
                for (size_t i = 0; i < shown; ++i) {
                    const auto& em = gm.emails[i];
                    HitRegion row;
                    row.type = HitRegion::ActionType::SendCommand;
                    row.cardIdx = cardIdx;
                    row.intParam = (int)i;
                    row.strParam1 = "Read the email from " + em.sender + " with subject \"" + em.subject + "\" (UID: " + em.id + ")";
                    row.rect = D2D1::RectF(x + 12.0f, curY, x + w - 12.0f, curY + 54.0f);
                    m_hits.push_back(std::move(row));
                    curY += 60.0f;
                }
            }
            break;
        }

        case CardKind::SpotifyArtist: {
            if (!c.spotify.items.empty()) {
                HitRegion hr;
                hr.type = HitRegion::ActionType::SpotifyPlay;
                hr.cardIdx = cardIdx;
                hr.intParam = 0;
                hr.strParam1 = c.spotify.items[0].id;
                hr.strParam2 = "artist";
                hr.rect = D2D1::RectF(x, y, x + w, y + c.height);
                m_hits.push_back(std::move(hr));
            }
            break;
        }

        case CardKind::SpotifyTracks:
        case CardKind::SpotifyAlbums:
        case CardKind::SpotifyPlaylists:
        case CardKind::SpotifyLibraryPlaylists: {
            const auto& sp = c.spotify;
            if (sp.listOnly) {
                float curY = y + 44.0f;
                size_t rows = std::min<size_t>(sp.items.size(), 6);
                for (size_t i = 0; i < rows; ++i) {
                    HitRegion hr;
                    hr.type = HitRegion::ActionType::SpotifyPlay;
                    hr.cardIdx = cardIdx;
                    hr.intParam = (int)i;
                    hr.strParam1 = sp.items[i].id;
                    hr.strParam2 = sp.itemType;
                    hr.rect = D2D1::RectF(x + 12.0f, curY, x + w - 12.0f, curY + 46.0f);
                    m_hits.push_back(std::move(hr));
                    curY += 50.0f;
                }
            } else if (!sp.items.empty()) {
                HitRegion hero;
                hero.type = HitRegion::ActionType::SpotifyPlay;
                hero.cardIdx = cardIdx;
                hero.intParam = 0;
                hero.strParam1 = sp.items[0].id;
                hero.strParam2 = sp.itemType;
                hero.rect = D2D1::RectF(x + 12.0f, y + 44.0f, x + w - 12.0f, y + 114.0f);
                m_hits.push_back(std::move(hero));

                float curY = y + 144.0f;
                for (size_t i = 1; i < sp.items.size() && i < 5; ++i) {
                    HitRegion row;
                    row.type = HitRegion::ActionType::SpotifyPlay;
                    row.cardIdx = cardIdx;
                    row.intParam = (int)i;
                    row.strParam1 = sp.items[i].id;
                    row.strParam2 = sp.itemType;
                    row.rect = D2D1::RectF(x + 12.0f, curY, x + w - 12.0f, curY + 44.0f);
                    m_hits.push_back(std::move(row));
                    curY += 48.0f;
                }
            }
            break;
        }

        case CardKind::YouTube: {
            const auto& yt = c.youtube;
            if (yt.videos.empty()) break;
            int idx = std::clamp(yt.activeIdx, 0, (int)yt.videos.size() - 1);
            const auto& vid = yt.videos[idx];
            float thumbH = std::round(std::clamp(w * 9.0f / 16.0f, 168.0f, 226.0f));

            // Carousel dots + prev/next arrows if > 1 video
            if (yt.videos.size() > 1) {
                float dotRowW = 0.0f;
                for (size_t i = 0; i < yt.videos.size(); ++i) {
                    dotRowW += ((int)i == idx ? 26.0f : 12.0f) + (i > 0 ? 6.0f : 0.0f);
                }
                float dx = x + (w - dotRowW) * 0.5f;
                float dy = y + 10.0f;
                for (size_t i = 0; i < yt.videos.size(); ++i) {
                    float dw = ((int)i == idx) ? 26.0f : 12.0f;
                    HitRegion dh;
                    dh.type = HitRegion::ActionType::YouTubeSelectIdx;
                    dh.cardIdx = cardIdx;
                    dh.intParam = (int)i;
                    dh.rect = D2D1::RectF(dx - 3.0f, dy - 3.0f, dx + dw + 3.0f, dy + 17.0f);
                    m_hits.push_back(std::move(dh));
                    dx += dw + 6.0f;
                }

                HitRegion prevH;
                prevH.type = HitRegion::ActionType::YouTubePrev;
                prevH.cardIdx = cardIdx;
                prevH.rect = D2D1::RectF(x + 10.0f, y + thumbH * 0.5f - 18.0f, x + 42.0f, y + thumbH * 0.5f + 18.0f);
                m_hits.push_back(std::move(prevH));

                HitRegion nextH;
                nextH.type = HitRegion::ActionType::YouTubeNext;
                nextH.cardIdx = cardIdx;
                nextH.rect = D2D1::RectF(x + w - 42.0f, y + thumbH * 0.5f - 18.0f, x + w - 10.0f, y + thumbH * 0.5f + 18.0f);
                m_hits.push_back(std::move(nextH));
            }

            // Clicking thumbnail opens video
            HitRegion thumbHit;
            thumbHit.type = HitRegion::ActionType::OpenUrl;
            thumbHit.cardIdx = cardIdx;
            thumbHit.intParam = 100;
            thumbHit.strParam1 = sanitizeUrl(vid.url, "https://www.youtube.com");
            thumbHit.rect = D2D1::RectF(x, y, x + w, y + thumbH);
            m_hits.push_back(std::move(thumbHit));

            // Bottom buttons: Watch Video + Copy Link
            float btnY = y + c.height - 44.0f;
            HitRegion watchBtn;
            watchBtn.type = HitRegion::ActionType::OpenUrl;
            watchBtn.cardIdx = cardIdx;
            watchBtn.intParam = 101;
            watchBtn.strParam1 = sanitizeUrl(vid.url, "https://www.youtube.com");
            watchBtn.rect = D2D1::RectF(x + 14.0f, btnY, x + w - 120.0f, btnY + 32.0f);
            m_hits.push_back(std::move(watchBtn));

            HitRegion copyBtn;
            copyBtn.type = HitRegion::ActionType::YouTubeCopyLink;
            copyBtn.cardIdx = cardIdx;
            copyBtn.strParam1 = sanitizeUrl(vid.url, "https://www.youtube.com");
            copyBtn.rect = D2D1::RectF(x + w - 110.0f, btnY, x + w - 14.0f, btnY + 32.0f);
            m_hits.push_back(std::move(copyBtn));
            break;
        }
    }
}

void NativeCardHost::relayout(float contentWidth, const CardRenderResources& res) {
    m_contentWidth = std::max(180.0f, contentWidth);
    m_hits.clear();
    m_totalHeight = 0.0f;

    float curY = 0.0f;
    for (size_t i = 0; i < m_cards.size(); ++i) {
        auto& c = m_cards[i];
        if (i > 0) curY += 10.0f;
        c.y = curY;
        c.height = measureCard(c, m_contentWidth, res);
        collectCardHits((int)i, c, 0.0f, c.y, m_contentWidth, res);
        curY += c.height;
    }
    m_totalHeight = curY;
}

bool NativeCardHost::isHitHovered(int cardIdx, HitRegion::ActionType type, int intParam, const std::string& str1) const {
    if (m_hoverHitIdx < 0 || m_hoverHitIdx >= (int)m_hits.size()) return false;
    const auto& h = m_hits[m_hoverHitIdx];
    if (h.cardIdx != cardIdx || h.type != type) return false;
    if (intParam != -999 && h.intParam != intParam) return false;
    if (!str1.empty() && h.strParam1 != str1) return false;
    return true;
}

// =============================================================================
// 1. APPLE WEATHER CARD (Atmospheric Gradients + 60fps Particle FX + Vector Icon)
// =============================================================================
void NativeCardHost::drawWeatherCard(
    ID2D1DeviceContext* ctx,
    const CardEntry& c,
    float x,
    float y,
    float w,
    float h,
    const CardRenderResources& res,
    float t
) const {
    const auto& wt = c.weather;
    auto* brush = res.brush;
    D2D1_RECT_F r = D2D1::RectF(x, y, x + w, y + h);
    constexpr float kR = 18.0f;

    // Select Apple Weather atmospheric sky gradient per conditionKey
    D2D1_COLOR_F cTop = D2D1::ColorF(0.14f, 0.45f, 0.84f, 0.88f);
    D2D1_COLOR_F cBot = D2D1::ColorF(0.28f, 0.64f, 0.94f, 0.82f);

    if (wt.conditionKey == "sunny") {
        cTop = D2D1::ColorF(0.13f, 0.48f, 0.90f, 0.88f);
        cBot = D2D1::ColorF(0.32f, 0.69f, 0.96f, 0.82f);
    } else if (wt.conditionKey == "cloudy" || wt.conditionKey == "overcast") {
        cTop = D2D1::ColorF(0.25f, 0.35f, 0.49f, 0.88f);
        cBot = D2D1::ColorF(0.41f, 0.51f, 0.64f, 0.82f);
    } else if (wt.conditionKey == "rain") {
        cTop = D2D1::ColorF(0.15f, 0.24f, 0.38f, 0.90f);
        cBot = D2D1::ColorF(0.26f, 0.38f, 0.52f, 0.85f);
    } else if (wt.conditionKey == "thunderstorm" || wt.conditionKey == "thunderstorm-night") {
        cTop = D2D1::ColorF(0.11f, 0.13f, 0.24f, 0.92f);
        cBot = D2D1::ColorF(0.22f, 0.20f, 0.36f, 0.88f);
    } else if (wt.conditionKey == "snow" || wt.conditionKey == "snow-night") {
        cTop = D2D1::ColorF(0.30f, 0.46f, 0.64f, 0.88f);
        cBot = D2D1::ColorF(0.56f, 0.68f, 0.82f, 0.82f);
    } else if (wt.conditionKey == "sandstorm") {
        cTop = D2D1::ColorF(0.62f, 0.44f, 0.22f, 0.88f);
        cBot = D2D1::ColorF(0.78f, 0.60f, 0.32f, 0.82f);
    } else if (wt.conditionKey.find("night") != std::string::npos) {
        cTop = D2D1::ColorF(0.06f, 0.09f, 0.20f, 0.92f);
        cBot = D2D1::ColorF(0.14f, 0.20f, 0.38f, 0.86f);
    }

    D2D1_GRADIENT_STOP stops[2] = { { 0.0f, cTop }, { 1.0f, cBot } };
    fillRoundedLinearGradient(ctx, r, kR, D2D1::Point2F(x, y), D2D1::Point2F(x + w * 0.4f, y + h), stops, 2);

    // Clip animated clouds & weather particles cleanly to rounded card
    ComPtr<ID2D1Factory> fac;
    ctx->GetFactory(&fac);
    ComPtr<ID2D1RoundedRectangleGeometry> clipGeom;
    bool clipped = false;
    if (fac && SUCCEEDED(fac->CreateRoundedRectangleGeometry(D2D1::RoundedRect(r, kR, kR), &clipGeom))) {
        D2D1_LAYER_PARAMETERS1 lp = D2D1::LayerParameters1(
            r, clipGeom.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), 1.0f, nullptr, D2D1_LAYER_OPTIONS1_NONE
        );
        ctx->PushLayer(lp, nullptr);
        clipped = true;
    }

    // Soft drifting cloud puffs
    for (int i = 0; i < 3; ++i) {
        float drift = std::fmod(t * (7.0f + (float)i * 3.0f) + (float)i * 170.0f, w + 180.0f) - 90.0f;
        float cy = y + 26.0f + (float)i * 32.0f;
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, wt.isDay ? 0.11f : 0.06f));
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x + drift, cy), 86.0f + (float)i * 18.0f, 30.0f), brush);
    }

    // Live 60fps deterministic particle FX
    if (wt.conditionKey.find("rain") != std::string::npos || wt.conditionKey.find("thunderstorm") != std::string::npos) {
        brush->SetColor(D2D1::ColorF(0.84f, 0.94f, 1.0f, 0.45f));
        for (int i = 0; i < 34; ++i) {
            float seed = (float)i * 37.7f;
            float speed = 155.0f + std::fmod(seed * 13.0f, 95.0f);
            float py = std::fmod(t * speed + seed * 19.0f, h + 24.0f) - 12.0f;
            float px = std::fmod(seed * 29.0f - py * 0.22f + w * 4.0f, w);
            ctx->DrawLine(D2D1::Point2F(x + px, y + py), D2D1::Point2F(x + px - 2.2f, y + py + 10.5f), brush, 1.15f);
        }
        // Periodic subtle lightning flash on thunderstorm
        if (wt.conditionKey.find("thunderstorm") != std::string::npos) {
            float phase = std::fmod(t, 4.3f);
            if ((phase > 2.80f && phase < 2.88f) || (phase > 2.94f && phase < 3.00f)) {
                brush->SetColor(D2D1::ColorF(0.92f, 0.90f, 1.0f, 0.28f));
                ctx->FillRectangle(r, brush);
            }
        }
    } else if (wt.conditionKey.find("snow") != std::string::npos) {
        for (int i = 0; i < 28; ++i) {
            float seed = (float)i * 53.3f;
            float py = std::fmod(t * (28.0f + std::fmod(seed, 22.0f)) + seed * 11.0f, h + 12.0f) - 6.0f;
            float px = std::fmod(seed * 41.0f, w) + std::sin(t * 1.8f + seed) * 7.0f;
            brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.55f + 0.35f * std::sin(seed)));
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x + px, y + py), 2.1f, 2.1f), brush);
        }
    } else if (wt.conditionKey == "clear-night" || wt.conditionKey == "cloudy-night") {
        for (int i = 0; i < 26; ++i) {
            float seed = (float)i * 67.1f;
            float px = std::fmod(seed * 47.0f, w - 20.0f) + 10.0f;
            float py = std::fmod(seed * 23.0f, h * 0.72f) + 8.0f;
            float tw = 0.35f + 0.55f * (0.5f + 0.5f * std::sin(t * (1.8f + std::fmod(seed, 2.2f)) + seed));
            brush->SetColor(D2D1::ColorF(0.96f, 0.98f, 1.0f, tw));
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x + px, y + py), 1.35f, 1.35f), brush);
        }
    }

    if (clipped) ctx->PopLayer();

    // Specular rim border
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.22f));
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(r, kR, kR), brush, 0.95f);

    // Left: Location + Hero Temperature
    std::wstring locW = utf8_to_wide(wt.location);
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.98f));
    drawEllipsizedLine(ctx, res.dwriteFactory, res.titleFormat, brush, locW, D2D1::RectF(x + 18.0f, y + 16.0f, x + w * 0.62f, y + 42.0f));

    char tempBuf[32];
    std::snprintf(tempBuf, sizeof(tempBuf), "%.0f°", std::round(wt.temp));
    std::wstring tempW = utf8_to_wide(tempBuf);
    IDWriteTextFormat* bigFmt = res.heroTempFormat ? res.heroTempFormat : res.metricFormat;
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.99f));
    ctx->DrawText(tempW.c_str(), (UINT32)tempW.size(), bigFmt, D2D1::RectF(x + 16.0f, y + 44.0f, x + 190.0f, y + h - 10.0f), brush, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);

    // Right: Crisp Vector Weather Icon + Condition + H/L
    drawWeatherVectorIcon(ctx, brush, wt.conditionKey, x + w - 42.0f, y + 42.0f, 1.25f);

    std::wstring condW = utf8_to_wide(wt.condition);
    float cw = 0.0f;
    measureTextH(res.dwriteFactory, res.bodyFormat, condW, w * 0.45f, &cw);
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.95f));
    float condLeft = std::max(x + w * 0.48f, x + w - 18.0f - std::min(cw + 4.0f, w * 0.46f));
    drawEllipsizedLine(ctx, res.dwriteFactory, res.bodyFormat, brush, condW, D2D1::RectF(condLeft, y + h - 52.0f, x + w - 18.0f, y + h - 30.0f));

    if (wt.hasHighLow) {
        char hlBuf[48];
        std::snprintf(hlBuf, sizeof(hlBuf), "H:%.0f°  L:%.0f°", std::round(wt.tempHigh), std::round(wt.tempLow));
        std::wstring hlW = utf8_to_wide(hlBuf);
        float hlw = 0.0f;
        measureTextH(res.dwriteFactory, res.captionFormat, hlW, 180.0f, &hlw);
        brush->SetColor(D2D1::ColorF(0.95f, 0.98f, 1.0f, 0.84f));
        ctx->DrawText(hlW.c_str(), (UINT32)hlW.size(), res.captionFormat, D2D1::RectF(x + w - 18.0f - hlw - 2.0f, y + h - 29.0f, x + w - 16.0f, y + h - 10.0f), brush);
    }
}

// =============================================================================
// 2. SYSTEM SLIDER CARD (Interactive Volume / Brightness Control Center Glass)
// =============================================================================
void NativeCardHost::drawSliderCard(
    ID2D1DeviceContext* ctx,
    int cardIdx,
    const CardEntry& c,
    float x,
    float y,
    float w,
    float h,
    const CardRenderResources& res
) const {
    const auto& sl = c.slider;
    auto* brush = res.brush;
    D2D1_RECT_F r = D2D1::RectF(x, y, x + w, y + h);
    drawGlassCardShell(ctx, brush, r, 16.0f);

    bool isBright = (sl.type == "brightness");
    bool isMuted = (!isBright && (sl.muted || sl.level <= 0));
    bool iconHover = isHitHovered(cardIdx, HitRegion::ActionType::SliderMuteToggle);

    // Left Circular Icon Button (Speaker / Sun)
    D2D1_RECT_F iconR = D2D1::RectF(x + 14.0f, y + 19.0f, x + 52.0f, y + 57.0f);
    brush->SetColor(isMuted
        ? D2D1::ColorF(0.95f, 0.36f, 0.44f, iconHover ? 0.34f : 0.24f)
        : (isBright ? D2D1::ColorF(1.0f, 0.78f, 0.24f, 0.22f) : D2D1::ColorF(0.32f, 0.72f, 1.0f, iconHover ? 0.30f : 0.20f)));
    ctx->FillRoundedRectangle(D2D1::RoundedRect(iconR, 19.0f, 19.0f), brush);
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.16f));
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(iconR, 19.0f, 19.0f), brush, 0.85f);

    std::wstring ico = isBright ? L"☀" : (isMuted ? L"🔇" : (sl.level < 40 ? L"🔉" : L"🔊"));
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.96f));
    ctx->DrawText(ico.c_str(), (UINT32)ico.size(), res.titleFormat, D2D1::RectF(iconR.left + 8.0f, iconR.top + 7.0f, iconR.right, iconR.bottom), brush, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);

    // Label + Live Percentage
    std::wstring titleW = isBright ? L"Display Brightness" : L"System Volume";
    brush->SetColor(D2D1::ColorF(0.92f, 0.95f, 1.0f, 0.88f));
    ctx->DrawText(titleW.c_str(), (UINT32)titleW.size(), res.captionFormat, D2D1::RectF(x + 62.0f, y + 15.0f, x + w - 70.0f, y + 34.0f), brush);

    char pctBuf[24];
    if (isMuted) std::snprintf(pctBuf, sizeof(pctBuf), "Muted");
    else std::snprintf(pctBuf, sizeof(pctBuf), "%d%%", sl.level);
    std::wstring pctW = utf8_to_wide(pctBuf);
    float pw = 0.0f;
    measureTextH(res.dwriteFactory, res.bodyFormat, pctW, 80.0f, &pw);
    brush->SetColor(isMuted ? D2D1::ColorF(1.0f, 0.56f, 0.62f, 0.96f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.98f));
    ctx->DrawText(pctW.c_str(), (UINT32)pctW.size(), res.bodyFormat, D2D1::RectF(x + w - 18.0f - pw - 2.0f, y + 13.0f, x + w - 16.0f, y + 34.0f), brush);

    // Tactile Slider Track
    D2D1_RECT_F tr = D2D1::RectF(x + 62.0f, y + 41.0f, x + w - 18.0f, y + 53.0f);
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f));
    ctx->FillRoundedRectangle(D2D1::RoundedRect(tr, 6.0f, 6.0f), brush);

    float frac = isMuted ? 0.0f : (float)std::clamp(sl.level, 0, 100) / 100.0f;
    float fillRight = tr.left + (tr.right - tr.left) * frac;
    if (fillRight > tr.left + 3.0f) {
        D2D1_RECT_F fr = D2D1::RectF(tr.left, tr.top, fillRight, tr.bottom);
        D2D1_GRADIENT_STOP stops[2] = {
            { 0.0f, isBright ? D2D1::ColorF(0.98f, 0.72f, 0.22f, 0.95f) : D2D1::ColorF(0.24f, 0.66f, 0.98f, 0.95f) },
            { 1.0f, isBright ? D2D1::ColorF(1.00f, 0.90f, 0.48f, 0.98f) : D2D1::ColorF(0.56f, 0.88f, 1.00f, 0.98f) }
        };
        fillRoundedLinearGradient(ctx, fr, 6.0f, D2D1::Point2F(fr.left, fr.top), D2D1::Point2F(fr.right, fr.top), stops, 2);
    }

    // Glowing Glass Thumb
    float thumbX = tr.left + (tr.right - tr.left) * frac;
    float thumbY = (tr.top + tr.bottom) * 0.5f;
    bool trackHover = isHitHovered(cardIdx, HitRegion::ActionType::SliderTrack);
    float thumbR = (m_draggingSliderIdx >= 0 || trackHover) ? 9.2f : 8.0f;
    brush->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.26f));
    ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(thumbX, thumbY + 1.5f), thumbR + 1.0f, thumbR + 1.0f), brush);
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.98f));
    ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(thumbX, thumbY), thumbR, thumbR), brush);
}

// =============================================================================
// 3. LOCATION CARD (3x3 Stitched OpenStreetMap Tiles + Red Pin + Zoom/Maps Pill)
// =============================================================================
void NativeCardHost::drawLocationCard(
    ID2D1DeviceContext* ctx,
    int cardIdx,
    const CardEntry& c,
    float x,
    float y,
    float w,
    float h,
    const CardRenderResources& res
) const {
    const auto& loc = c.location;
    auto* brush = res.brush;
    D2D1_RECT_F r = D2D1::RectF(x, y, x + w, y + h);
    constexpr float kR = 16.0f;

    // Fallback dark map base while tiles stream in
    brush->SetColor(D2D1::ColorF(0.08f, 0.12f, 0.18f, 0.88f));
    ctx->FillRoundedRectangle(D2D1::RoundedRect(r, kR, kR), brush);

    // Slippy-map tile projection for (lat, lon) at loc.zoom
    int z = std::clamp(loc.zoom, 11, 18);
    double n = (double)(1 << z);
    double latRad = std::clamp(loc.lat, -85.0511, 85.0511) * kPi / 180.0;
    double txF = (loc.lon + 180.0) / 360.0 * n;
    double tyF = (1.0 - std::log(std::tan(latRad) + 1.0 / std::cos(latRad)) / kPi) / 2.0 * n;
    int txCenter = (int)std::floor(txF);
    int tyCenter = (int)std::floor(tyF);
    float fracX = (float)(txF - txCenter);
    float fracY = (float)(tyF - tyCenter);

    ComPtr<ID2D1Factory> fac;
    ctx->GetFactory(&fac);
    ComPtr<ID2D1RoundedRectangleGeometry> clipGeom;
    bool clipped = false;
    if (fac && SUCCEEDED(fac->CreateRoundedRectangleGeometry(D2D1::RoundedRect(r, kR, kR), &clipGeom))) {
        D2D1_LAYER_PARAMETERS1 lp = D2D1::LayerParameters1(
            r, clipGeom.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), 1.0f, nullptr, D2D1_LAYER_OPTIONS1_NONE
        );
        ctx->PushLayer(lp, nullptr);
        clipped = true;
    }

    // Subtle radar grid placeholder underneath tiles
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.06f));
    for (float gx = x + 32.0f; gx < x + w; gx += 32.0f) {
        ctx->DrawLine(D2D1::Point2F(gx, y), D2D1::Point2F(gx, y + h), brush, 0.7f);
    }
    for (float gy = y + 32.0f; gy < y + h; gy += 32.0f) {
        ctx->DrawLine(D2D1::Point2F(x, gy), D2D1::Point2F(x + w, gy), brush, 0.7f);
    }

    float centerX = x + w * 0.5f;
    float centerY = y + h * 0.5f;
    constexpr float kTileSize = 256.0f;
    int maxTile = (1 << z);

    if (res.imageCache) {
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                int tx = ((txCenter + dx) % maxTile + maxTile) % maxTile;
                int ty = tyCenter + dy;
                if (ty < 0 || ty >= maxTile) continue;

                float drawX = centerX - fracX * kTileSize + (float)dx * kTileSize;
                float drawY = centerY - fracY * kTileSize + (float)dy * kTileSize;
                if (drawX + kTileSize < x || drawX > x + w || drawY + kTileSize < y || drawY > y + h) {
                    continue;
                }

                char urlBuf[128];
                std::snprintf(urlBuf, sizeof(urlBuf), "https://tile.openstreetmap.org/%d/%d/%d.png", z, tx, ty);
                if (ID2D1Bitmap* tile = res.imageCache->getOrRequest(urlBuf, ctx)) {
                    ctx->DrawBitmap(
                        tile,
                        D2D1::RectF(drawX, drawY, drawX + kTileSize, drawY + kTileSize),
                        1.0f,
                        D2D1_BITMAP_INTERPOLATION_MODE_LINEAR
                    );
                }
            }
        }
    }

    // Google Maps Red Teardrop Pin centered at exact coordinates
    brush->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.36f));
    ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(centerX, centerY + 1.5f), 6.0f, 2.2f), brush);
    brush->SetColor(D2D1::ColorF(0.92f, 0.26f, 0.21f, 0.98f));
    ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(centerX, centerY - 18.0f), 10.5f, 10.5f), brush);
    // Pin tip triangle
    if (fac) {
        ComPtr<ID2D1PathGeometry> pinPath;
        if (SUCCEEDED(fac->CreatePathGeometry(&pinPath))) {
            ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(pinPath->Open(&sink))) {
                sink->BeginFigure(D2D1::Point2F(centerX - 9.0f, centerY - 13.0f), D2D1_FIGURE_BEGIN_FILLED);
                sink->AddLine(D2D1::Point2F(centerX, centerY));
                sink->AddLine(D2D1::Point2F(centerX + 9.0f, centerY - 13.0f));
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                sink->Close();
                ctx->FillGeometry(pinPath.Get(), brush);
            }
        }
    }
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.98f));
    ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(centerX, centerY - 18.0f), 4.0f, 4.0f), brush);

    if (clipped) ctx->PopLayer();

    // Outer glass border
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.24f));
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(r, kR, kR), brush, 0.95f);

    // Top-left Frosted Location Pill (click opens Google Maps)
    bool pillHov = isHitHovered(cardIdx, HitRegion::ActionType::OpenUrl);
    D2D1_RECT_F pillR = D2D1::RectF(x + 12.0f, y + 12.0f, x + std::min(w - 24.0f, 260.0f), y + 42.0f);
    brush->SetColor(D2D1::ColorF(0.06f, 0.08f, 0.14f, pillHov ? 0.86f : 0.74f));
    ctx->FillRoundedRectangle(D2D1::RoundedRect(pillR, 15.0f, 15.0f), brush);
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, pillHov ? 0.34f : 0.18f));
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(pillR, 15.0f, 15.0f), brush, 0.85f);

    std::wstring labelW = L"📍 " + utf8_to_wide(loc.title) + L"  ↗";
    brush->SetColor(D2D1::ColorF(0.98f, 0.99f, 1.0f, 0.96f));
    drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, labelW, D2D1::RectF(pillR.left + 12.0f, pillR.top + 6.5f, pillR.right - 10.0f, pillR.bottom));

    // Bottom-right Zoom & Recenter glass controls
    float bx = x + w - 42.0f;
    float by = y + h - 102.0f;
    auto drawBtn = [&](float top, const wchar_t* glyph, HitRegion::ActionType t) {
        bool hov = isHitHovered(cardIdx, t);
        D2D1_RECT_F br = D2D1::RectF(bx, top, bx + 30.0f, top + 28.0f);
        brush->SetColor(D2D1::ColorF(0.06f, 0.08f, 0.14f, hov ? 0.88f : 0.72f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(br, 8.0f, 8.0f), brush);
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, hov ? 0.32f : 0.16f));
        ctx->DrawRoundedRectangle(D2D1::RoundedRect(br, 8.0f, 8.0f), brush, 0.85f);
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.95f));
        ctx->DrawText(glyph, (UINT32)wcslen(glyph), res.bodyFormat, D2D1::RectF(br.left + 9.0f, br.top + 4.0f, br.right, br.bottom), brush);
    };
    drawBtn(by, L"+", HitRegion::ActionType::MapZoomIn);
    drawBtn(by + 30.0f, L"−", HitRegion::ActionType::MapZoomOut);
    drawBtn(by + 62.0f, L"⌖", HitRegion::ActionType::MapRecenter);
}

// =============================================================================
// 4. GOOGLE CALENDAR CARD (Agenda / Created / Updated / Deleted / Availability)
// =============================================================================
void NativeCardHost::drawCalendarCard(
    ID2D1DeviceContext* ctx,
    int cardIdx,
    const CardEntry& c,
    float x,
    float y,
    float w,
    float h,
    const CardRenderResources& res
) const {
    const auto& cal = c.calendar;
    auto* brush = res.brush;
    D2D1_RECT_F r = D2D1::RectF(x, y, x + w, y + h);
    drawGlassCardShell(ctx, brush, r, 16.0f);

    // Header: Brand icon + title + Open Calendar button
    float textLeft = x + 16.0f;
    if (res.iconCache) {
        if (ID2D1Bitmap* ico = res.iconCache->resolveConnectorIcon("", "google_calendar")) {
            ctx->DrawBitmap(ico, D2D1::RectF(x + 14.0f, y + 13.0f, x + 34.0f, y + 33.0f));
            textLeft = x + 42.0f;
        }
    }

    std::string headerTitle = "Calendar · " + cal.label;
    D2D1_COLOR_F accentCol = D2D1::ColorF(0.32f, 0.70f, 1.0f, 0.95f);
    if (cal.mode == "created") { headerTitle = "Event Scheduled ✓"; accentCol = D2D1::ColorF(0.24f, 0.84f, 0.56f, 0.98f); }
    else if (cal.mode == "updated") { headerTitle = "Event Updated"; accentCol = D2D1::ColorF(0.98f, 0.74f, 0.24f, 0.98f); }
    else if (cal.mode == "deleted") { headerTitle = "Event Cancelled"; accentCol = D2D1::ColorF(0.98f, 0.42f, 0.48f, 0.98f); }
    else if (cal.mode == "availability") {
        headerTitle = cal.isFree ? "Available · Free Slot" : "Schedule Conflict";
        accentCol = cal.isFree ? D2D1::ColorF(0.24f, 0.84f, 0.56f, 0.98f) : D2D1::ColorF(0.98f, 0.42f, 0.48f, 0.98f);
    }

    brush->SetColor(accentCol);
    drawEllipsizedLine(ctx, res.dwriteFactory, res.bodyFormat, brush, utf8_to_wide(headerTitle), D2D1::RectF(textLeft, y + 13.0f, x + w - 126.0f, y + 35.0f));

    // Open Calendar pill
    bool openHov = isHitHovered(cardIdx, HitRegion::ActionType::OpenUrl, 0, "https://calendar.google.com");
    D2D1_RECT_F openR = D2D1::RectF(x + w - 118.0f, y + 11.0f, x + w - 12.0f, y + 36.0f);
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, openHov ? 0.16f : 0.08f));
    ctx->FillRoundedRectangle(D2D1::RoundedRect(openR, 12.5f, 12.5f), brush);
    brush->SetColor(D2D1::ColorF(0.94f, 0.97f, 1.0f, 0.90f));
    ctx->DrawText(L"Calendar ↗", 10, res.captionFormat, D2D1::RectF(openR.left + 14.0f, openR.top + 4.5f, openR.right, openR.bottom), brush);

    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.10f));
    ctx->DrawLine(D2D1::Point2F(x + 14.0f, y + 43.0f), D2D1::Point2F(x + w - 14.0f, y + 43.0f), brush, 0.85f);

    if (cal.mode == "created" || cal.mode == "updated" || cal.mode == "deleted") {
        const auto& ev = cal.hasSingleEvent ? cal.singleEvent : (!cal.events.empty() ? cal.events[0] : CalendarEventItem{});
        D2D1_RECT_F box = D2D1::RectF(x + 14.0f, y + 52.0f, x + w - 14.0f, y + 124.0f);
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.06f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(box, 12.0f, 12.0f), brush);
        brush->SetColor(accentCol);
        ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(box.left, box.top + 10.0f, box.left + 3.5f, box.bottom - 10.0f), 1.8f, 1.8f), brush);

        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.97f));
        drawEllipsizedLine(ctx, res.dwriteFactory, res.titleFormat, brush, utf8_to_wide(ev.summary), D2D1::RectF(box.left + 14.0f, box.top + 10.0f, box.right - 12.0f, box.top + 34.0f));
        std::string sub = ev.date;
        if (!ev.time.empty()) sub += (sub.empty() ? "" : " · ") + ev.time;
        if (cal.mode == "updated" && !cal.newTime.empty()) sub = cal.oldTime + " → " + cal.newTime;
        brush->SetColor(D2D1::ColorF(0.84f, 0.90f, 0.98f, 0.78f));
        drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(sub), D2D1::RectF(box.left + 14.0f, box.top + 38.0f, box.right - 12.0f, box.top + 58.0f));

        if (!ev.meetLink.empty()) {
            D2D1_RECT_F mb = D2D1::RectF(x + 14.0f, y + h - 44.0f, x + 152.0f, y + h - 12.0f);
            brush->SetColor(D2D1::ColorF(0.20f, 0.74f, 0.50f, 0.28f));
            ctx->FillRoundedRectangle(D2D1::RoundedRect(mb, 10.0f, 10.0f), brush);
            brush->SetColor(D2D1::ColorF(0.56f, 0.96f, 0.78f, 0.98f));
            ctx->DrawText(L"Join Meet ↗", 11, res.captionFormat, D2D1::RectF(mb.left + 22.0f, mb.top + 7.5f, mb.right, mb.bottom), brush);
        }
        return;
    }

    if (cal.mode == "availability") {
        std::string statusMsg = cal.isFree
            ? ("You're completely free" + (cal.timeWindow.empty() ? "." : " during " + cal.timeWindow + "."))
            : ("Overlap detected" + (cal.timeWindow.empty() ? ":" : " for " + cal.timeWindow + ":"));
        brush->SetColor(D2D1::ColorF(0.94f, 0.97f, 1.0f, 0.92f));
        drawEllipsizedLine(ctx, res.dwriteFactory, res.bodyFormat, brush, utf8_to_wide(statusMsg), D2D1::RectF(x + 16.0f, y + 52.0f, x + w - 16.0f, y + 76.0f));

        float curY = y + 84.0f;
        for (size_t i = 0; i < cal.conflicts.size() && i < 4; ++i) {
            D2D1_RECT_F cr = D2D1::RectF(x + 14.0f, curY, x + w - 14.0f, curY + 38.0f);
            brush->SetColor(D2D1::ColorF(0.96f, 0.34f, 0.44f, 0.14f));
            ctx->FillRoundedRectangle(D2D1::RoundedRect(cr, 10.0f, 10.0f), brush);
            brush->SetColor(D2D1::ColorF(1.0f, 0.84f, 0.88f, 0.96f));
            drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(cal.conflicts[i].summary + " · " + cal.conflicts[i].time), D2D1::RectF(cr.left + 12.0f, cr.top + 10.0f, cr.right - 12.0f, cr.bottom));
            curY += 44.0f;
        }
        if (!cal.isFree && !cal.suggestedSlot.empty()) {
            bool bhov = isHitHovered(cardIdx, HitRegion::ActionType::SendCommand);
            D2D1_RECT_F bb = D2D1::RectF(x + 14.0f, y + h - 44.0f, x + w - 14.0f, y + h - 12.0f);
            brush->SetColor(D2D1::ColorF(0.24f, 0.72f, 0.98f, bhov ? 0.34f : 0.22f));
            ctx->FillRoundedRectangle(D2D1::RoundedRect(bb, 10.0f, 10.0f), brush);
            brush->SetColor(D2D1::ColorF(0.76f, 0.93f, 1.0f, 0.98f));
            drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide("Book suggested: " + cal.suggestedSlot), D2D1::RectF(bb.left + 14.0f, bb.top + 7.5f, bb.right - 14.0f, bb.bottom));
        }
        return;
    }

    // Agenda / Search Event Rows
    if (cal.events.empty()) {
        brush->SetColor(D2D1::ColorF(0.84f, 0.89f, 0.96f, 0.68f));
        ctx->DrawText(L"No scheduled events for this period.", 36, res.bodyFormat, D2D1::RectF(x + 16.0f, y + 58.0f, x + w - 16.0f, y + 86.0f), brush);
        return;
    }

    float curY = y + 48.0f;
    size_t shown = std::min<size_t>(cal.events.size(), 6);
    for (size_t i = 0; i < shown; ++i) {
        const auto& ev = cal.events[i];
        bool hov = isHitHovered(cardIdx, HitRegion::ActionType::OpenUrl, (int)i);
        D2D1_RECT_F rowR = D2D1::RectF(x + 12.0f, curY, x + w - 12.0f, curY + 46.0f);
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, hov ? 0.11f : 0.05f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(rowR, 11.0f, 11.0f), brush);

        // Mini Apple Date Pill on left
        D2D1_RECT_F dateR = D2D1::RectF(rowR.left + 8.0f, rowR.top + 6.0f, rowR.left + 50.0f, rowR.bottom - 6.0f);
        brush->SetColor(D2D1::ColorF(0.28f, 0.66f, 0.98f, 0.22f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(dateR, 8.0f, 8.0f), brush);
        std::string wd = ev.weekday.empty() ? "DAY" : ev.weekday.substr(0, 3);
        std::string dn = ev.dayNumber.empty() ? "•" : ev.dayNumber;
        brush->SetColor(D2D1::ColorF(0.68f, 0.88f, 1.0f, 0.95f));
        drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(wd), D2D1::RectF(dateR.left + 6.0f, dateR.top + 2.0f, dateR.right - 2.0f, dateR.top + 17.0f));
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.98f));
        drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(dn), D2D1::RectF(dateR.left + 12.0f, dateR.top + 16.0f, dateR.right - 2.0f, dateR.bottom));

        float rightLimit = ev.meetLink.empty() ? (rowR.right - 12.0f) : (rowR.right - 80.0f);
        brush->SetColor(D2D1::ColorF(0.98f, 0.99f, 1.0f, 0.96f));
        drawEllipsizedLine(ctx, res.dwriteFactory, res.bodyFormat, brush, utf8_to_wide(ev.summary), D2D1::RectF(dateR.right + 10.0f, rowR.top + 5.0f, rightLimit, rowR.top + 25.0f));

        std::string meta = ev.time;
        if (!ev.location.empty()) meta += (meta.empty() ? "" : " · ") + ev.location;
        brush->SetColor(D2D1::ColorF(0.82f, 0.87f, 0.95f, 0.68f));
        drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(meta), D2D1::RectF(dateR.right + 10.0f, rowR.top + 25.0f, rightLimit, rowR.bottom - 2.0f));

        if (!ev.meetLink.empty()) {
            D2D1_RECT_F mb = D2D1::RectF(rowR.right - 70.0f, rowR.top + 10.0f, rowR.right - 8.0f, rowR.top + 36.0f);
            brush->SetColor(D2D1::ColorF(0.20f, 0.74f, 0.50f, 0.28f));
            ctx->FillRoundedRectangle(D2D1::RoundedRect(mb, 8.0f, 8.0f), brush);
            brush->SetColor(D2D1::ColorF(0.58f, 0.96f, 0.78f, 0.96f));
            ctx->DrawText(L"Meet", 4, res.captionFormat, D2D1::RectF(mb.left + 14.0f, mb.top + 5.0f, mb.right, mb.bottom), brush);
        }
        curY += 52.0f;
    }
}

// =============================================================================
// 5. GMAIL CARD (Inbox / Search List + Single Email Read Summary)
// =============================================================================
void NativeCardHost::drawGmailCard(
    ID2D1DeviceContext* ctx,
    int cardIdx,
    const CardEntry& c,
    float x,
    float y,
    float w,
    float h,
    const CardRenderResources& res
) const {
    const auto& gm = c.gmail;
    auto* brush = res.brush;
    D2D1_RECT_F r = D2D1::RectF(x, y, x + w, y + h);
    drawGlassCardShell(ctx, brush, r, 16.0f);

    float textLeft = x + 16.0f;
    if (res.iconCache) {
        if (ID2D1Bitmap* ico = res.iconCache->resolveConnectorIcon("", "gmail")) {
            ctx->DrawBitmap(ico, D2D1::RectF(x + 14.0f, y + 13.0f, x + 34.0f, y + 33.0f));
            textLeft = x + 42.0f;
        }
    }

    std::string title = (gm.mode == "read") ? "Gmail · Summary"
        : (gm.mode == "search" ? ("Gmail · " + std::to_string(gm.count) + " match" + (gm.count == 1 ? "" : "es"))
                               : ("Gmail · " + std::to_string(gm.count) + " unread"));
    brush->SetColor(D2D1::ColorF(0.98f, 0.99f, 1.0f, 0.96f));
    drawEllipsizedLine(ctx, res.dwriteFactory, res.bodyFormat, brush, utf8_to_wide(title), D2D1::RectF(textLeft, y + 13.0f, x + w - 126.0f, y + 35.0f));

    bool openHov = isHitHovered(cardIdx, HitRegion::ActionType::OpenUrl);
    D2D1_RECT_F openR = D2D1::RectF(x + w - 118.0f, y + 11.0f, x + w - 12.0f, y + 36.0f);
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, openHov ? 0.16f : 0.08f));
    ctx->FillRoundedRectangle(D2D1::RoundedRect(openR, 12.5f, 12.5f), brush);
    brush->SetColor(D2D1::ColorF(0.95f, 0.97f, 1.0f, 0.92f));
    ctx->DrawText(L"Open Gmail ↗", 12, res.captionFormat, D2D1::RectF(openR.left + 10.0f, openR.top + 4.5f, openR.right, openR.bottom), brush);

    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.10f));
    ctx->DrawLine(D2D1::Point2F(x + 14.0f, y + 43.0f), D2D1::Point2F(x + w - 14.0f, y + 43.0f), brush, 0.85f);

    if (gm.mode == "read") {
        // Avatar + Sender + Date
        D2D1_RECT_F av = D2D1::RectF(x + 14.0f, y + 52.0f, x + 50.0f, y + 88.0f);
        brush->SetColor(D2D1::ColorF(0.92f, 0.30f, 0.28f, 0.32f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(av, 18.0f, 18.0f), brush);
        std::wstring iniW = utf8_to_wide(gm.avatar.empty() ? makeInitials(gm.sender) : gm.avatar.substr(0, 2));
        brush->SetColor(D2D1::ColorF(1.0f, 0.86f, 0.86f, 0.98f));
        ctx->DrawText(iniW.c_str(), (UINT32)iniW.size(), res.captionFormat, D2D1::RectF(av.left + 9.0f, av.top + 10.0f, av.right, av.bottom), brush);

        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.97f));
        drawEllipsizedLine(ctx, res.dwriteFactory, res.bodyFormat, brush, utf8_to_wide(gm.sender), D2D1::RectF(x + 60.0f, y + 52.0f, x + w - 110.0f, y + 72.0f));
        brush->SetColor(D2D1::ColorF(0.80f, 0.85f, 0.94f, 0.66f));
        drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(gm.email), D2D1::RectF(x + 60.0f, y + 71.0f, x + w - 110.0f, y + 89.0f));
        drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(gm.date), D2D1::RectF(x + w - 106.0f, y + 54.0f, x + w - 14.0f, y + 72.0f));

        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.98f));
        drawEllipsizedLine(ctx, res.dwriteFactory, res.titleFormat, brush, utf8_to_wide(gm.subject), D2D1::RectF(x + 16.0f, y + 98.0f, x + w - 16.0f, y + 124.0f));

        std::wstring sumW = utf8_to_wide(gm.summary);
        brush->SetColor(D2D1::ColorF(0.90f, 0.94f, 0.99f, 0.88f));
        ctx->DrawText(sumW.c_str(), (UINT32)sumW.size(), res.bodyFormat, D2D1::RectF(x + 16.0f, y + 128.0f, x + w - 16.0f, y + h - 50.0f), brush, D2D1_DRAW_TEXT_OPTIONS_CLIP | D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);

        // Action buttons: Reply | Archive
        float btnY = y + h - 42.0f;
        float btnW = (w - 36.0f) * 0.5f;
        bool repHov = isHitHovered(cardIdx, HitRegion::ActionType::SendCommand, 1);
        D2D1_RECT_F repR = D2D1::RectF(x + 14.0f, btnY, x + 14.0f + btnW, btnY + 30.0f);
        brush->SetColor(D2D1::ColorF(0.28f, 0.68f, 0.98f, repHov ? 0.34f : 0.22f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(repR, 9.0f, 9.0f), brush);
        brush->SetColor(D2D1::ColorF(0.76f, 0.93f, 1.0f, 0.98f));
        ctx->DrawText(L"Draft Reply", 11, res.captionFormat, D2D1::RectF(repR.left + (btnW - 68.0f) * 0.5f, repR.top + 6.5f, repR.right, repR.bottom), brush);

        bool arcHov = isHitHovered(cardIdx, HitRegion::ActionType::SendCommand, 2);
        D2D1_RECT_F arcR = D2D1::RectF(x + 22.0f + btnW, btnY, x + w - 14.0f, btnY + 30.0f);
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, arcHov ? 0.16f : 0.08f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(arcR, 9.0f, 9.0f), brush);
        brush->SetColor(D2D1::ColorF(0.92f, 0.95f, 1.0f, 0.92f));
        ctx->DrawText(L"Archive", 7, res.captionFormat, D2D1::RectF(arcR.left + (btnW - 44.0f) * 0.5f, arcR.top + 6.5f, arcR.right, arcR.bottom), brush);
        return;
    }

    if (gm.emails.empty()) {
        brush->SetColor(D2D1::ColorF(0.84f, 0.89f, 0.96f, 0.68f));
        ctx->DrawText(L"Inbox clear — no emails found.", 30, res.bodyFormat, D2D1::RectF(x + 16.0f, y + 58.0f, x + w - 16.0f, y + 86.0f), brush);
        return;
    }

    float curY = y + 48.0f;
    size_t shown = std::min<size_t>(gm.emails.size(), 5);
    for (size_t i = 0; i < shown; ++i) {
        const auto& em = gm.emails[i];
        bool hov = isHitHovered(cardIdx, HitRegion::ActionType::SendCommand, (int)i);
        D2D1_RECT_F rowR = D2D1::RectF(x + 12.0f, curY, x + w - 12.0f, curY + 54.0f);
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, hov ? 0.11f : 0.05f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(rowR, 11.0f, 11.0f), brush);

        // Initials avatar circle
        D2D1_RECT_F av = D2D1::RectF(rowR.left + 10.0f, rowR.top + 10.0f, rowR.left + 42.0f, rowR.top + 42.0f);
        brush->SetColor(D2D1::ColorF(0.92f, 0.30f, 0.28f, 0.24f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(av, 16.0f, 16.0f), brush);
        std::wstring iniW = utf8_to_wide(makeInitials(em.sender));
        brush->SetColor(D2D1::ColorF(1.0f, 0.86f, 0.86f, 0.96f));
        ctx->DrawText(iniW.c_str(), (UINT32)iniW.size(), res.captionFormat, D2D1::RectF(av.left + 7.5f, av.top + 8.0f, av.right, av.bottom), brush);

        if (em.unread) {
            brush->SetColor(D2D1::ColorF(0.32f, 0.72f, 1.0f, 0.98f));
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(rowR.left + 4.5f, rowR.top + 27.0f), 2.5f, 2.5f), brush);
        }

        brush->SetColor(D2D1::ColorF(0.98f, 0.99f, 1.0f, 0.96f));
        drawEllipsizedLine(ctx, res.dwriteFactory, res.bodyFormat, brush, utf8_to_wide(em.sender), D2D1::RectF(av.right + 10.0f, rowR.top + 5.0f, rowR.right - 84.0f, rowR.top + 24.0f));
        brush->SetColor(D2D1::ColorF(0.76f, 0.82f, 0.92f, 0.62f));
        drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(em.time), D2D1::RectF(rowR.right - 80.0f, rowR.top + 6.0f, rowR.right - 10.0f, rowR.top + 22.0f));

        std::string subLine = em.subject + (em.snippet.empty() ? "" : " — " + em.snippet);
        brush->SetColor(D2D1::ColorF(0.84f, 0.89f, 0.97f, 0.74f));
        drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(subLine), D2D1::RectF(av.right + 10.0f, rowR.top + 28.0f, rowR.right - 10.0f, rowR.bottom - 4.0f));

        curY += 60.0f;
    }
}

// =============================================================================
// 6. SPOTIFY TRACKS / ALBUMS / PLAYLISTS / LIBRARY CARD
// =============================================================================
void NativeCardHost::drawSpotifyListCard(
    ID2D1DeviceContext* ctx,
    int cardIdx,
    const CardEntry& c,
    float x,
    float y,
    float w,
    float h,
    const CardRenderResources& res
) const {
    const auto& sp = c.spotify;
    auto* brush = res.brush;
    D2D1_RECT_F r = D2D1::RectF(x, y, x + w, y + h);
    drawGlassCardShell(ctx, brush, r, 16.0f);

    // Top bar: Spotify green pill + optional Shuffle / Count chip
    float pillLeft = x + 14.0f;
    D2D1_RECT_F tagR = D2D1::RectF(pillLeft, y + 11.0f, pillLeft + 158.0f, y + 34.0f);
    brush->SetColor(D2D1::ColorF(0.114f, 0.725f, 0.329f, 0.20f));
    ctx->FillRoundedRectangle(D2D1::RoundedRect(tagR, 11.5f, 11.5f), brush);
    float txtX = tagR.left + 12.0f;
    if (res.iconCache) {
        if (ID2D1Bitmap* ico = res.iconCache->resolveConnectorIcon("", "spotify")) {
            ctx->DrawBitmap(ico, D2D1::RectF(tagR.left + 8.0f, tagR.top + 4.0f, tagR.left + 23.0f, tagR.top + 19.0f));
            txtX = tagR.left + 28.0f;
        }
    }
    brush->SetColor(D2D1::ColorF(0.56f, 0.96f, 0.68f, 0.98f));
    drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(sp.headerTitle), D2D1::RectF(txtX, tagR.top + 3.5f, tagR.right - 8.0f, tagR.bottom));

    if (sp.showShuffle) {
        D2D1_RECT_F shR = D2D1::RectF(x + w - 82.0f, y + 11.0f, x + w - 14.0f, y + 34.0f);
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.09f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(shR, 11.5f, 11.5f), brush);
        brush->SetColor(D2D1::ColorF(0.86f, 0.92f, 0.98f, 0.86f));
        ctx->DrawText(L"🔀 Shuffle", 10, res.captionFormat, D2D1::RectF(shR.left + 8.0f, shR.top + 3.5f, shR.right, shR.bottom), brush, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
    }

    auto drawThumb = [&](const std::string& imgUrl, const D2D1_RECT_F& tr, float rad) {
        ID2D1Bitmap* bmp = (res.imageCache && !imgUrl.empty()) ? res.imageCache->getOrRequest(imgUrl, ctx) : nullptr;
        if (bmp) {
            drawBitmapCoverRounded(ctx, bmp, tr, rad);
        } else {
            brush->SetColor(D2D1::ColorF(0.114f, 0.725f, 0.329f, 0.18f));
            ctx->FillRoundedRectangle(D2D1::RoundedRect(tr, rad, rad), brush);
            brush->SetColor(D2D1::ColorF(0.62f, 0.96f, 0.72f, 0.78f));
            ctx->DrawText(L"♪", 1, res.titleFormat, D2D1::RectF(tr.left + (tr.right - tr.left) * 0.34f, tr.top + (tr.bottom - tr.top) * 0.24f, tr.right, tr.bottom), brush);
        }
    };

    if (sp.listOnly) {
        float curY = y + 44.0f;
        for (size_t i = 0; i < sp.items.size() && i < 6; ++i) {
            const auto& it = sp.items[i];
            bool hov = isHitHovered(cardIdx, HitRegion::ActionType::SpotifyPlay, (int)i);
            bool playing = (sp.playingId == it.id);
            D2D1_RECT_F rowR = D2D1::RectF(x + 12.0f, curY, x + w - 12.0f, curY + 46.0f);
            brush->SetColor(playing
                ? D2D1::ColorF(0.114f, 0.725f, 0.329f, 0.20f)
                : D2D1::ColorF(1.0f, 1.0f, 1.0f, hov ? 0.11f : 0.05f));
            ctx->FillRoundedRectangle(D2D1::RoundedRect(rowR, 10.0f, 10.0f), brush);

            drawThumb(it.image, D2D1::RectF(rowR.left + 6.0f, rowR.top + 5.0f, rowR.left + 42.0f, rowR.top + 41.0f), 7.0f);

            brush->SetColor(playing ? D2D1::ColorF(0.45f, 0.96f, 0.62f, 0.98f) : D2D1::ColorF(0.98f, 0.99f, 1.0f, 0.96f));
            drawEllipsizedLine(ctx, res.dwriteFactory, res.bodyFormat, brush, utf8_to_wide(it.name), D2D1::RectF(rowR.left + 52.0f, rowR.top + 5.0f, rowR.right - 42.0f, rowR.top + 24.0f));
            brush->SetColor(D2D1::ColorF(0.80f, 0.85f, 0.94f, 0.68f));
            drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(it.subtitle + (it.meta.empty() ? "" : " • " + it.meta)), D2D1::RectF(rowR.left + 52.0f, rowR.top + 25.0f, rowR.right - 42.0f, rowR.bottom - 2.0f));

            // Green play circle
            brush->SetColor(D2D1::ColorF(0.114f, 0.725f, 0.329f, hov || playing ? 0.98f : 0.76f));
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(rowR.right - 22.0f, rowR.top + 23.0f), 13.0f, 13.0f), brush);
            brush->SetColor(D2D1::ColorF(0.04f, 0.08f, 0.06f, 0.96f));
            drawPlayTriangle(ctx, brush, rowR.right - 21.5f, rowR.top + 23.0f, 10.0f);
            curY += 50.0f;
        }
        return;
    }

    if (sp.items.empty()) return;

    // Top-Match Hero Row
    const auto& hero = sp.items[0];
    bool heroHov = isHitHovered(cardIdx, HitRegion::ActionType::SpotifyPlay, 0);
    bool heroPlaying = (sp.playingId == hero.id);
    D2D1_RECT_F heroR = D2D1::RectF(x + 12.0f, y + 44.0f, x + w - 12.0f, y + 114.0f);
    brush->SetColor(heroPlaying
        ? D2D1::ColorF(0.114f, 0.725f, 0.329f, 0.22f)
        : D2D1::ColorF(1.0f, 1.0f, 1.0f, heroHov ? 0.13f : 0.07f));
    ctx->FillRoundedRectangle(D2D1::RoundedRect(heroR, 13.0f, 13.0f), brush);
    brush->SetColor(heroPlaying ? D2D1::ColorF(0.114f, 0.725f, 0.329f, 0.50f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.12f));
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(heroR, 13.0f, 13.0f), brush, 0.85f);

    drawThumb(hero.image, D2D1::RectF(heroR.left + 8.0f, heroR.top + 7.0f, heroR.left + 64.0f, heroR.top + 63.0f), 9.0f);

    brush->SetColor(heroPlaying ? D2D1::ColorF(0.45f, 0.96f, 0.62f, 0.98f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.98f));
    drawEllipsizedLine(ctx, res.dwriteFactory, res.titleFormat, brush, utf8_to_wide(hero.name), D2D1::RectF(heroR.left + 74.0f, heroR.top + 12.0f, heroR.right - 56.0f, heroR.top + 36.0f));

    std::string heroSub = (hero.explicitFlag ? "[E] " : "") + hero.subtitle + (hero.meta.empty() ? "" : " • " + hero.meta);
    brush->SetColor(D2D1::ColorF(0.84f, 0.89f, 0.96f, 0.78f));
    drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(heroSub), D2D1::RectF(heroR.left + 74.0f, heroR.top + 38.0f, heroR.right - 56.0f, heroR.top + 58.0f));

    // Prominent Spotify Green Play Button
    float pCx = heroR.right - 28.0f;
    float pCy = heroR.top + 35.0f;
    brush->SetColor(D2D1::ColorF(0.114f, 0.725f, 0.329f, heroHov ? 1.0f : 0.92f));
    ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(pCx, pCy), 18.0f, 18.0f), brush);
    brush->SetColor(D2D1::ColorF(0.03f, 0.06f, 0.04f, 0.98f));
    drawPlayTriangle(ctx, brush, pCx + 1.0f, pCy, 14.0f);

    // Other matches list
    if (sp.items.size() > 1) {
        brush->SetColor(D2D1::ColorF(0.78f, 0.84f, 0.92f, 0.56f));
        ctx->DrawText(L"OTHER MATCHES", 13, res.captionFormat, D2D1::RectF(x + 16.0f, y + 122.0f, x + 200.0f, y + 139.0f), brush);

        float curY = y + 144.0f;
        for (size_t i = 1; i < sp.items.size() && i < 5; ++i) {
            const auto& it = sp.items[i];
            bool hov = isHitHovered(cardIdx, HitRegion::ActionType::SpotifyPlay, (int)i);
            bool playing = (sp.playingId == it.id);
            D2D1_RECT_F rowR = D2D1::RectF(x + 12.0f, curY, x + w - 12.0f, curY + 44.0f);
            brush->SetColor(playing
                ? D2D1::ColorF(0.114f, 0.725f, 0.329f, 0.18f)
                : D2D1::ColorF(1.0f, 1.0f, 1.0f, hov ? 0.10f : 0.04f));
            ctx->FillRoundedRectangle(D2D1::RoundedRect(rowR, 9.0f, 9.0f), brush);

            drawThumb(it.image, D2D1::RectF(rowR.left + 6.0f, rowR.top + 5.0f, rowR.left + 40.0f, rowR.top + 39.0f), 6.0f);

            brush->SetColor(playing ? D2D1::ColorF(0.45f, 0.96f, 0.62f, 0.98f) : D2D1::ColorF(0.96f, 0.98f, 1.0f, 0.95f));
            drawEllipsizedLine(ctx, res.dwriteFactory, res.bodyFormat, brush, utf8_to_wide(it.name), D2D1::RectF(rowR.left + 49.0f, rowR.top + 4.0f, rowR.right - 68.0f, rowR.top + 23.0f));
            brush->SetColor(D2D1::ColorF(0.78f, 0.84f, 0.93f, 0.66f));
            drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(it.subtitle), D2D1::RectF(rowR.left + 49.0f, rowR.top + 23.0f, rowR.right - 68.0f, rowR.bottom - 2.0f));

            if (!it.meta.empty()) {
                brush->SetColor(D2D1::ColorF(0.76f, 0.82f, 0.92f, 0.62f));
                drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(it.meta), D2D1::RectF(rowR.right - 64.0f, rowR.top + 14.0f, rowR.right - 8.0f, rowR.top + 32.0f));
            }
            curY += 48.0f;
        }
    }
}

// =============================================================================
// 7. SPOTIFY ARTIST HERO CARD (Full-Bleed Portrait + Vignette + Verified + Play)
// =============================================================================
void NativeCardHost::drawSpotifyArtistCard(
    ID2D1DeviceContext* ctx,
    int cardIdx,
    const CardEntry& c,
    float x,
    float y,
    float w,
    float h,
    const CardRenderResources& res
) const {
    if (c.spotify.items.empty()) return;
    const auto& art = c.spotify.items[0];
    auto* brush = res.brush;
    D2D1_RECT_F r = D2D1::RectF(x, y, x + w, y + h);
    constexpr float kR = 16.0f;

    // Artist backdrop photo or sleek emerald-obsidian gradient
    ID2D1Bitmap* bmp = (res.imageCache && !art.image.empty()) ? res.imageCache->getOrRequest(art.image, ctx) : nullptr;
    if (bmp) {
        drawBitmapCoverRounded(ctx, bmp, r, kR, 0.22f);
    } else {
        D2D1_GRADIENT_STOP stops[2] = {
            { 0.0f, D2D1::ColorF(0.08f, 0.24f, 0.16f, 0.92f) },
            { 1.0f, D2D1::ColorF(0.05f, 0.07f, 0.10f, 0.96f) }
        };
        fillRoundedLinearGradient(ctx, r, kR, D2D1::Point2F(x, y), D2D1::Point2F(x, y + h), stops, 2);
    }

    // Dual-axis dark vignette so text pops cleanly over any artist photo
    D2D1_GRADIENT_STOP vig[3] = {
        { 0.0f, D2D1::ColorF(0.02f, 0.03f, 0.05f, 0.08f) },
        { 0.55f, D2D1::ColorF(0.02f, 0.03f, 0.05f, 0.48f) },
        { 1.0f, D2D1::ColorF(0.02f, 0.03f, 0.05f, 0.90f) }
    };
    fillRoundedLinearGradient(ctx, r, kR, D2D1::Point2F(x, y), D2D1::Point2F(x, y + h), vig, 3);

    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.22f));
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(r, kR, kR), brush, 0.95f);

    if (c.spotify.verified) {
        brush->SetColor(D2D1::ColorF(0.24f, 0.68f, 1.0f, 0.98f));
        ctx->DrawText(L"✓ Verified Artist", 17, res.captionFormat, D2D1::RectF(x + 16.0f, y + h - 78.0f, x + w - 80.0f, y + h - 58.0f), brush);
    }

    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.99f));
    drawEllipsizedLine(ctx, res.dwriteFactory, res.metricFormat, brush, utf8_to_wide(art.name), D2D1::RectF(x + 16.0f, y + h - 57.0f, x + w - 82.0f, y + h - 28.0f));

    std::string sub = c.spotify.artistListeners;
    if (!c.spotify.artistGenres.empty()) sub += " • " + c.spotify.artistGenres;
    brush->SetColor(D2D1::ColorF(0.86f, 0.91f, 0.97f, 0.80f));
    drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(sub), D2D1::RectF(x + 16.0f, y + h - 28.0f, x + w - 82.0f, y + h - 10.0f));

    bool hov = isHitHovered(cardIdx, HitRegion::ActionType::SpotifyPlay, 0);
    float pCx = x + w - 38.0f;
    float pCy = y + h - 38.0f;
    brush->SetColor(D2D1::ColorF(0.114f, 0.725f, 0.329f, hov ? 1.0f : 0.94f));
    ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(pCx, pCy), 22.0f, 22.0f), brush);
    brush->SetColor(D2D1::ColorF(0.03f, 0.06f, 0.04f, 0.98f));
    drawPlayTriangle(ctx, brush, pCx + 1.5f, pCy, 16.0f);
}

// =============================================================================
// 8. YOUTUBE HERO CAROUSEL CARD (16:9 Thumb + 4-Dot Carousel + Watch & Copy)
// =============================================================================
void NativeCardHost::drawYouTubeCard(
    ID2D1DeviceContext* ctx,
    int cardIdx,
    const CardEntry& c,
    float x,
    float y,
    float w,
    float h,
    const CardRenderResources& res,
    float t
) const {
    const auto& yt = c.youtube;
    if (yt.videos.empty()) return;
    int idx = std::clamp(yt.activeIdx, 0, (int)yt.videos.size() - 1);
    const auto& vid = yt.videos[idx];
    auto* brush = res.brush;

    D2D1_RECT_F r = D2D1::RectF(x, y, x + w, y + h);
    drawGlassCardShell(ctx, brush, r, 16.0f);

    float thumbH = std::round(std::clamp(w * 9.0f / 16.0f, 168.0f, 226.0f));
    D2D1_RECT_F tr = D2D1::RectF(x + 1.0f, y + 1.0f, x + w - 1.0f, y + thumbH);

    // 16:9 Thumbnail
    ID2D1Bitmap* bmp = (res.imageCache && !vid.thumb.empty()) ? res.imageCache->getOrRequest(vid.thumb, ctx) : nullptr;
    if (bmp) {
        drawBitmapCoverRounded(ctx, bmp, tr, 15.0f);
    } else {
        brush->SetColor(D2D1::ColorF(0.10f, 0.12f, 0.18f, 0.85f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(tr, 15.0f, 15.0f), brush);
    }

    // Subtle top/bottom vignette over thumbnail
    D2D1_GRADIENT_STOP tvig[3] = {
        { 0.0f, D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.42f) },
        { 0.45f, D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.04f) },
        { 1.0f, D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.56f) }
    };
    fillRoundedLinearGradient(ctx, tr, 15.0f, D2D1::Point2F(x, tr.top), D2D1::Point2F(x, tr.bottom), tvig, 3);

    // Center frosted play badge
    float pcx = x + w * 0.5f;
    float pcy = y + thumbH * 0.5f;
    bool thumbHov = isHitHovered(cardIdx, HitRegion::ActionType::OpenUrl, 100);
    brush->SetColor(D2D1::ColorF(0.92f, 0.14f, 0.16f, thumbHov ? 0.96f : 0.84f));
    ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(pcx, pcy), 22.0f, 22.0f), brush);
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.98f));
    drawPlayTriangle(ctx, brush, pcx + 1.5f, pcy, 15.0f);

    // Carousel Dots + Prev/Next arrows if multiple videos
    if (yt.videos.size() > 1) {
        float dotRowW = 0.0f;
        for (size_t i = 0; i < yt.videos.size(); ++i) {
            dotRowW += ((int)i == idx ? 26.0f : 12.0f) + (i > 0 ? 6.0f : 0.0f);
        }
        float dx = x + (w - dotRowW) * 0.5f;
        float dy = y + 11.0f;
        for (size_t i = 0; i < yt.videos.size(); ++i) {
            bool active = ((int)i == idx);
            float dw = active ? 26.0f : 12.0f;
            brush->SetColor(active ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.96f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.40f));
            ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(dx, dy, dx + dw, dy + 8.0f), 4.0f, 4.0f), brush);
            dx += dw + 6.0f;
        }

        auto drawArrow = [&](D2D1_RECT_F ar, const wchar_t* sym, HitRegion::ActionType at) {
            bool hov = isHitHovered(cardIdx, at);
            brush->SetColor(D2D1::ColorF(0.05f, 0.07f, 0.12f, hov ? 0.84f : 0.56f));
            ctx->FillRoundedRectangle(D2D1::RoundedRect(ar, 16.0f, 16.0f), brush);
            brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.95f));
            ctx->DrawText(sym, 1, res.titleFormat, D2D1::RectF(ar.left + 10.0f, ar.top + 6.0f, ar.right, ar.bottom), brush);
        };
        drawArrow(D2D1::RectF(x + 10.0f, pcy - 18.0f, x + 42.0f, pcy + 18.0f), L"‹", HitRegion::ActionType::YouTubePrev);
        drawArrow(D2D1::RectF(x + w - 42.0f, pcy - 18.0f, x + w - 10.0f, pcy + 18.0f), L"›", HitRegion::ActionType::YouTubeNext);
    }

    // Duration badge bottom-right of thumbnail
    if (!vid.duration.empty()) {
        std::wstring durW = utf8_to_wide(vid.duration);
        float dw = 0.0f;
        measureTextH(res.dwriteFactory, res.captionFormat, durW, 90.0f, &dw);
        D2D1_RECT_F dr = D2D1::RectF(x + w - dw - 24.0f, y + thumbH - 30.0f, x + w - 10.0f, y + thumbH - 8.0f);
        brush->SetColor(D2D1::ColorF(0.04f, 0.05f, 0.08f, 0.84f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(dr, 6.0f, 6.0f), brush);
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.96f));
        ctx->DrawText(durW.c_str(), (UINT32)durW.size(), res.captionFormat, D2D1::RectF(dr.left + 7.0f, dr.top + 3.0f, dr.right, dr.bottom), brush);
    }

    // Title + Channel Metadata
    brush->SetColor(D2D1::ColorF(0.99f, 0.99f, 1.0f, 0.98f));
    drawEllipsizedLine(ctx, res.dwriteFactory, res.bodyFormat, brush, utf8_to_wide(vid.title), D2D1::RectF(x + 14.0f, y + thumbH + 12.0f, x + w - 14.0f, y + thumbH + 34.0f));

    std::string meta = vid.channel;
    if (!vid.views.empty()) meta += " • " + vid.views;
    if (!vid.published.empty()) meta += " • " + vid.published;
    brush->SetColor(D2D1::ColorF(0.80f, 0.86f, 0.95f, 0.72f));
    drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(meta), D2D1::RectF(x + 14.0f, y + thumbH + 38.0f, x + w - 14.0f, y + thumbH + 58.0f));

    // Bottom Actions: Watch Video + Copy Link
    float btnY = y + h - 44.0f;
    bool watchHov = isHitHovered(cardIdx, HitRegion::ActionType::OpenUrl, 101);
    D2D1_RECT_F wb = D2D1::RectF(x + 14.0f, btnY, x + w - 120.0f, btnY + 32.0f);
    brush->SetColor(D2D1::ColorF(0.94f, 0.22f, 0.24f, watchHov ? 0.36f : 0.24f));
    ctx->FillRoundedRectangle(D2D1::RoundedRect(wb, 10.0f, 10.0f), brush);
    brush->SetColor(D2D1::ColorF(1.0f, 0.80f, 0.82f, 0.98f));
    ctx->DrawText(L"▶  Watch Video", 14, res.captionFormat, D2D1::RectF(wb.left + ((wb.right - wb.left) - 96.0f) * 0.5f, wb.top + 7.5f, wb.right, wb.bottom), brush);

    bool copyHov = isHitHovered(cardIdx, HitRegion::ActionType::YouTubeCopyLink);
    bool copied = (t < yt.copiedUntilTime);
    D2D1_RECT_F cb = D2D1::RectF(x + w - 110.0f, btnY, x + w - 14.0f, btnY + 32.0f);
    brush->SetColor(copied ? D2D1::ColorF(0.20f, 0.78f, 0.52f, 0.28f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, copyHov ? 0.16f : 0.09f));
    ctx->FillRoundedRectangle(D2D1::RoundedRect(cb, 10.0f, 10.0f), brush);
    brush->SetColor(copied ? D2D1::ColorF(0.58f, 0.96f, 0.78f, 0.98f) : D2D1::ColorF(0.92f, 0.96f, 1.0f, 0.90f));
    const wchar_t* copyLbl = copied ? L"Copied ✓" : L"Copy Link";
    ctx->DrawText(copyLbl, (UINT32)wcslen(copyLbl), res.captionFormat, D2D1::RectF(cb.left + 16.0f, cb.top + 7.5f, cb.right, cb.bottom), brush);
}

void NativeCardHost::draw(
    ID2D1DeviceContext* ctx,
    const CardRenderResources& res,
    float originX,
    float originY,
    float clipTop,
    float clipBottom,
    float elapsedTime
) const {
    if (!ctx || !res.brush || m_cards.empty()) return;

    for (size_t i = 0; i < m_cards.size(); ++i) {
        const auto& c = m_cards[i];
        float cTop = originY + c.y;
        float cBot = cTop + c.height;
        if (cBot < clipTop - 24.0f || cTop > clipBottom + 24.0f) continue;

        switch (c.kind) {
            case CardKind::Weather:
                drawWeatherCard(ctx, c, originX, cTop, m_contentWidth, c.height, res, elapsedTime);
                break;
            case CardKind::SystemSlider:
                drawSliderCard(ctx, (int)i, c, originX, cTop, m_contentWidth, c.height, res);
                break;
            case CardKind::Location:
                drawLocationCard(ctx, (int)i, c, originX, cTop, m_contentWidth, c.height, res);
                break;
            case CardKind::Calendar:
                drawCalendarCard(ctx, (int)i, c, originX, cTop, m_contentWidth, c.height, res);
                break;
            case CardKind::Gmail:
                drawGmailCard(ctx, (int)i, c, originX, cTop, m_contentWidth, c.height, res);
                break;
            case CardKind::SpotifyArtist:
                drawSpotifyArtistCard(ctx, (int)i, c, originX, cTop, m_contentWidth, c.height, res);
                break;
            case CardKind::SpotifyTracks:
            case CardKind::SpotifyAlbums:
            case CardKind::SpotifyPlaylists:
            case CardKind::SpotifyLibraryPlaylists:
                drawSpotifyListCard(ctx, (int)i, c, originX, cTop, m_contentWidth, c.height, res);
                break;
            case CardKind::YouTube:
                drawYouTubeCard(ctx, (int)i, c, originX, cTop, m_contentWidth, c.height, res, elapsedTime);
                break;
        }
    }
}

bool NativeCardHost::updateSliderFromX(float relX, bool forceSend, CardAction& outAction) {
    if (m_draggingSliderIdx < 0 || m_draggingSliderIdx >= (int)m_hits.size()) return false;
    const auto& h = m_hits[m_draggingSliderIdx];
    if (h.cardIdx < 0 || h.cardIdx >= (int)m_cards.size()) return false;

    auto& sl = m_cards[h.cardIdx].slider;
    float trackW = std::max(1.0f, h.trackRect.right - h.trackRect.left);
    float frac = std::clamp((relX - h.trackRect.left) / trackW, 0.0f, 1.0f);
    int pct = std::clamp((int)std::round(frac * 100.0f), 0, 100);
    sl.level = pct;
    if (sl.muted && pct > 0) sl.muted = false;

    DWORD now = GetTickCount();
    if (forceSend || (now - sl.lastSendTick) >= 60) {
        sl.lastSendTick = now;
        outAction.kind = CardAction::Kind::HardwareControl;
        outAction.hwAction = sl.type;
        outAction.hwLevel = pct;
        outAction.hwHasLevel = true;
        return true;
    }
    return false;
}

bool NativeCardHost::onMouseMove(float relX, float relY, const CardRenderResources& res, CardAction& outAction) {
    (void)res;
    outAction = {};
    if (m_draggingSliderIdx >= 0) {
        updateSliderFromX(relX, false, outAction);
        return true;
    }

    int nextHover = -1;
    for (int i = 0; i < (int)m_hits.size(); ++i) {
        if (ptInRect(relX, relY, m_hits[i].rect)) {
            nextHover = i;
            break;
        }
    }
    bool changed = (nextHover != m_hoverHitIdx);
    m_hoverHitIdx = nextHover;
    return changed;
}

bool NativeCardHost::onMouseDown(float relX, float relY, float elapsedTime, const CardRenderResources& res, CardAction& outAction) {
    outAction = {};
    for (int i = 0; i < (int)m_hits.size(); ++i) {
        const auto& h = m_hits[i];
        if (!ptInRect(relX, relY, h.rect)) continue;
        if (h.cardIdx < 0 || h.cardIdx >= (int)m_cards.size()) continue;

        auto& card = m_cards[h.cardIdx];
        switch (h.type) {
            case HitRegion::ActionType::SliderTrack:
                m_draggingSliderIdx = i;
                updateSliderFromX(relX, true, outAction);
                return true;

            case HitRegion::ActionType::SliderMuteToggle:
                card.slider.muted = !card.slider.muted;
                outAction.kind = CardAction::Kind::HardwareControl;
                outAction.hwAction = "volume";
                outAction.hwMuted = card.slider.muted;
                outAction.hwHasMuted = true;
                return true;

            case HitRegion::ActionType::MapZoomIn:
                card.location.zoom = std::min(18, card.location.zoom + 1);
                return true;

            case HitRegion::ActionType::MapZoomOut:
                card.location.zoom = std::max(11, card.location.zoom - 1);
                return true;

            case HitRegion::ActionType::MapRecenter:
                card.location.zoom = 15;
                return true;

            case HitRegion::ActionType::OpenUrl:
                outAction.kind = CardAction::Kind::OpenUrl;
                outAction.text = h.strParam1;
                return true;

            case HitRegion::ActionType::SendCommand:
                outAction.kind = CardAction::Kind::SendCommand;
                outAction.text = h.strParam1;
                return true;

            case HitRegion::ActionType::SpotifyPlay:
                card.spotify.playingId = h.strParam1;
                outAction.kind = CardAction::Kind::SpotifyPlay;
                outAction.spotifyId = h.strParam1;
                outAction.spotifyItemType = h.strParam2;
                return true;

            case HitRegion::ActionType::YouTubeSelectIdx:
                if (!card.youtube.videos.empty()) {
                    card.youtube.activeIdx = std::clamp(h.intParam, 0, (int)card.youtube.videos.size() - 1);
                    relayout(m_contentWidth, res);
                }
                return true;

            case HitRegion::ActionType::YouTubePrev:
                if (!card.youtube.videos.empty()) {
                    int n = (int)card.youtube.videos.size();
                    card.youtube.activeIdx = (card.youtube.activeIdx - 1 + n) % n;
                    relayout(m_contentWidth, res);
                }
                return true;

            case HitRegion::ActionType::YouTubeNext:
                if (!card.youtube.videos.empty()) {
                    int n = (int)card.youtube.videos.size();
                    card.youtube.activeIdx = (card.youtube.activeIdx + 1) % n;
                    relayout(m_contentWidth, res);
                }
                return true;

            case HitRegion::ActionType::YouTubeCopyLink:
                card.youtube.copiedUntilTime = elapsedTime + 1.5f;
                outAction.kind = CardAction::Kind::CopyText;
                outAction.text = h.strParam1;
                return true;
        }
    }
    return false;
}

bool NativeCardHost::onMouseUp(float relX, float relY, const CardRenderResources& res, CardAction& outAction) {
    (void)relY;
    (void)res;
    outAction = {};
    if (m_draggingSliderIdx >= 0) {
        updateSliderFromX(relX, true, outAction);
        m_draggingSliderIdx = -1;
        return true;
    }
    return false;
}
