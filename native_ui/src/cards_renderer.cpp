#include "cards_renderer.h"
#include "app_state.h"

#include <wrl/client.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>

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

// =============================================================================
// Shared Direct2D Polish Primitives (Round Stroke, Typography, Shimmer, Icons)
// =============================================================================

ComPtr<ID2D1StrokeStyle> makeRoundStroke(ID2D1DeviceContext* ctx) {
    ComPtr<ID2D1Factory> fac;
    ctx->GetFactory(&fac);
    if (!fac) return nullptr;
    D2D1_STROKE_STYLE_PROPERTIES props = D2D1::StrokeStyleProperties(
        D2D1_CAP_STYLE_ROUND,
        D2D1_CAP_STYLE_ROUND,
        D2D1_CAP_STYLE_ROUND,
        D2D1_LINE_JOIN_ROUND
    );
    ComPtr<ID2D1StrokeStyle> style;
    fac->CreateStrokeStyle(props, nullptr, 0, &style);
    return style;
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

void drawWrappedEllipsized(
    ID2D1DeviceContext* ctx,
    IDWriteFactory* fac,
    IDWriteTextFormat* fmt,
    ID2D1SolidColorBrush* brush,
    const std::wstring& text,
    const D2D1_RECT_F& rect
) {
    if (!ctx || !fac || !fmt || !brush || text.empty()) return;
    float w = std::max(8.0f, rect.right - rect.left);
    float h = std::max(14.0f, rect.bottom - rect.top);

    ComPtr<IDWriteTextLayout> layout;
    if (FAILED(fac->CreateTextLayout(text.c_str(), (UINT32)text.size(), fmt, w, h, &layout))) {
        return;
    }
    layout->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    ComPtr<IDWriteInlineObject> ellipsis;
    if (SUCCEEDED(fac->CreateEllipsisTrimmingSign(fmt, &ellipsis))) {
        DWRITE_TRIMMING trimming{ DWRITE_TRIMMING_GRANULARITY_WORD, 0, 0 };
        layout->SetTrimming(&trimming, ellipsis.Get());
    }
    ctx->DrawTextLayout(D2D1::Point2F(rect.left, rect.top), layout.Get(), brush, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT | D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void drawCenteredText(
    ID2D1DeviceContext* ctx,
    IDWriteFactory* fac,
    IDWriteTextFormat* fmt,
    ID2D1SolidColorBrush* brush,
    const std::wstring& text,
    const D2D1_RECT_F& rect,
    float xOffset = 0.0f
) {
    if (!ctx || !fac || !fmt || !brush || text.empty()) return;
    float maxW = std::max(8.0f, rect.right - rect.left);
    float tw = 0.0f;
    float th = measureTextH(fac, fmt, text, maxW, &tw);
    float cx = rect.left + std::max(2.0f, (maxW - tw) * 0.5f) + xOffset;
    float cy = rect.top + ((rect.bottom - rect.top) - th) * 0.5f;
    drawEllipsizedLine(ctx, fac, fmt, brush, text, D2D1::RectF(cx, cy, rect.right - 2.0f, rect.bottom));
}

void drawGlassCardShell(ID2D1DeviceContext* ctx, ID2D1SolidColorBrush* brush, const D2D1_RECT_F& r, float radius) {
    brush->SetColor(D2D1::ColorF(0.055f, 0.075f, 0.125f, 0.28f));
    ctx->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), brush);

    brush->SetColor(D2D1::ColorF(0.88f, 0.93f, 1.0f, 0.13f));
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(r, radius, radius), brush, 0.9f);

    // Subtle Apple directional top/bottom specular rim catch
    brush->SetColor(D2D1::ColorF(0.96f, 0.98f, 1.0f, 0.24f));
    ctx->DrawLine(D2D1::Point2F(r.left + radius, r.top + 0.5f), D2D1::Point2F(r.right - radius, r.top + 0.5f), brush, 0.95f);
    brush->SetColor(D2D1::ColorF(0.86f, 0.92f, 1.0f, 0.12f));
    ctx->DrawLine(D2D1::Point2F(r.left + radius, r.bottom - 0.5f), D2D1::Point2F(r.right - radius, r.bottom - 0.5f), brush, 0.85f);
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

void drawRadialGlowEllipse(
    ID2D1DeviceContext* ctx,
    float cx,
    float cy,
    float rx,
    float ry,
    D2D1_COLOR_F innerCol,
    D2D1_COLOR_F midCol
) {
    D2D1_GRADIENT_STOP stops[3] = {
        { 0.0f, innerCol },
        { 0.52f, midCol },
        { 1.0f, D2D1::ColorF(midCol.r, midCol.g, midCol.b, 0.0f) }
    };
    ComPtr<ID2D1GradientStopCollection> coll;
    if (FAILED(ctx->CreateGradientStopCollection(stops, 3, &coll))) return;
    ComPtr<ID2D1RadialGradientBrush> rad;
    D2D1_RADIAL_GRADIENT_BRUSH_PROPERTIES rp = D2D1::RadialGradientBrushProperties(
        D2D1::Point2F(cx, cy), D2D1::Point2F(0.0f, 0.0f), rx, ry
    );
    if (FAILED(ctx->CreateRadialGradientBrush(rp, coll.Get(), &rad))) return;
    ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rx, ry), rad.Get());
}

void drawShimmerRect(ID2D1DeviceContext* ctx, const D2D1_RECT_F& r, float radius, float t, D2D1_COLOR_F baseCol) {
    float w = std::max(1.0f, r.right - r.left);
    float sweep = std::fmod(t * 0.85f, 1.8f) - 0.4f; // -0.4 .. 1.4
    float x0 = r.left + (sweep - 0.35f) * w;
    float x1 = r.left + (sweep + 0.35f) * w;
    D2D1_GRADIENT_STOP stops[3] = {
        { 0.0f, baseCol },
        { 0.5f, D2D1::ColorF(std::min(1.0f, baseCol.r + 0.14f), std::min(1.0f, baseCol.g + 0.16f), std::min(1.0f, baseCol.b + 0.20f), std::min(1.0f, baseCol.a + 0.14f)) },
        { 1.0f, baseCol }
    };
    fillRoundedLinearGradient(ctx, r, radius, D2D1::Point2F(x0, r.top), D2D1::Point2F(x1, r.bottom), stops, 3);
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

// =============================================================================
// Crisp Vector Icons (Direct2D PathGeometries & Round-Capped Strokes)
// =============================================================================

void drawPlayTriangle(ID2D1DeviceContext* ctx, ID2D1SolidColorBrush* brush, float cx, float cy, float size) {
    ComPtr<ID2D1Factory> fac;
    ctx->GetFactory(&fac);
    if (!fac) return;
    ComPtr<ID2D1PathGeometry> path;
    if (FAILED(fac->CreatePathGeometry(&path))) return;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(path->Open(&sink))) return;

    float halfH = size * 0.52f;
    float left = cx - size * 0.34f;
    float right = cx + size * 0.54f;
    sink->BeginFigure(D2D1::Point2F(left, cy - halfH), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddLine(D2D1::Point2F(right, cy));
    sink->AddLine(D2D1::Point2F(left, cy + halfH));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->Close();
    ctx->FillGeometry(path.Get(), brush);
}

void drawExternalLinkIcon(ID2D1DeviceContext* ctx, ID2D1SolidColorBrush* brush, ID2D1StrokeStyle* st, float cx, float cy, float s) {
    // Diagonal arrow pointing top-right + corner L-frame
    ctx->DrawLine(D2D1::Point2F(cx - s * 0.45f, cy + s * 0.45f), D2D1::Point2F(cx + s * 0.45f, cy - s * 0.45f), brush, 1.55f, st);
    ctx->DrawLine(D2D1::Point2F(cx - s * 0.05f, cy - s * 0.45f), D2D1::Point2F(cx + s * 0.45f, cy - s * 0.45f), brush, 1.55f, st);
    ctx->DrawLine(D2D1::Point2F(cx + s * 0.45f, cy - s * 0.45f), D2D1::Point2F(cx + s * 0.45f, cy + s * 0.05f), brush, 1.55f, st);
}

void drawCheckIcon(ID2D1DeviceContext* ctx, ID2D1SolidColorBrush* brush, ID2D1StrokeStyle* st, float cx, float cy, float s, float strokeW = 1.9f) {
    ctx->DrawLine(D2D1::Point2F(cx - s * 0.48f, cy + s * 0.04f), D2D1::Point2F(cx - s * 0.12f, cy + s * 0.42f), brush, strokeW, st);
    ctx->DrawLine(D2D1::Point2F(cx - s * 0.12f, cy + s * 0.42f), D2D1::Point2F(cx + s * 0.52f, cy - s * 0.36f), brush, strokeW, st);
}

void drawChevronIcon(ID2D1DeviceContext* ctx, ID2D1SolidColorBrush* brush, ID2D1StrokeStyle* st, float cx, float cy, float s, bool right) {
    float dir = right ? 1.0f : -1.0f;
    ctx->DrawLine(D2D1::Point2F(cx - dir * s * 0.25f, cy - s * 0.46f), D2D1::Point2F(cx + dir * s * 0.28f, cy), brush, 2.0f, st);
    ctx->DrawLine(D2D1::Point2F(cx + dir * s * 0.28f, cy), D2D1::Point2F(cx - dir * s * 0.25f, cy + s * 0.46f), brush, 2.0f, st);
}

void drawShuffleIcon(ID2D1DeviceContext* ctx, ID2D1SolidColorBrush* brush, ID2D1StrokeStyle* st, float cx, float cy, float s) {
    // Upper-left to lower-right crossing + arrowheads
    ctx->DrawLine(D2D1::Point2F(cx - s * 0.50f, cy - s * 0.34f), D2D1::Point2F(cx - s * 0.18f, cy - s * 0.34f), brush, 1.45f, st);
    ctx->DrawLine(D2D1::Point2F(cx - s * 0.18f, cy - s * 0.34f), D2D1::Point2F(cx + s * 0.18f, cy + s * 0.34f), brush, 1.45f, st);
    ctx->DrawLine(D2D1::Point2F(cx + s * 0.18f, cy + s * 0.34f), D2D1::Point2F(cx + s * 0.50f, cy + s * 0.34f), brush, 1.45f, st);

    // Lower-left to upper-right crossing
    ctx->DrawLine(D2D1::Point2F(cx - s * 0.50f, cy + s * 0.34f), D2D1::Point2F(cx - s * 0.18f, cy + s * 0.34f), brush, 1.45f, st);
    ctx->DrawLine(D2D1::Point2F(cx - s * 0.18f, cy + s * 0.34f), D2D1::Point2F(cx + s * 0.18f, cy - s * 0.34f), brush, 1.45f, st);
    ctx->DrawLine(D2D1::Point2F(cx + s * 0.18f, cy - s * 0.34f), D2D1::Point2F(cx + s * 0.50f, cy - s * 0.34f), brush, 1.45f, st);

    // Arrow tips
    ctx->DrawLine(D2D1::Point2F(cx + s * 0.32f, cy - s * 0.52f), D2D1::Point2F(cx + s * 0.50f, cy - s * 0.34f), brush, 1.45f, st);
    ctx->DrawLine(D2D1::Point2F(cx + s * 0.32f, cy - s * 0.16f), D2D1::Point2F(cx + s * 0.50f, cy - s * 0.34f), brush, 1.45f, st);
    ctx->DrawLine(D2D1::Point2F(cx + s * 0.32f, cy + s * 0.16f), D2D1::Point2F(cx + s * 0.50f, cy + s * 0.34f), brush, 1.45f, st);
    ctx->DrawLine(D2D1::Point2F(cx + s * 0.32f, cy + s * 0.52f), D2D1::Point2F(cx + s * 0.50f, cy + s * 0.34f), brush, 1.45f, st);
}

void drawSpeakerVectorIcon(ID2D1DeviceContext* ctx, ID2D1SolidColorBrush* brush, ID2D1StrokeStyle* st, float cx, float cy, int level, bool muted) {
    ComPtr<ID2D1Factory> fac;
    ctx->GetFactory(&fac);
    if (!fac) return;

    // Speaker body polygon
    ComPtr<ID2D1PathGeometry> body;
    if (SUCCEEDED(fac->CreatePathGeometry(&body))) {
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(body->Open(&sink))) {
            sink->BeginFigure(D2D1::Point2F(cx - 7.5f, cy - 3.0f), D2D1_FIGURE_BEGIN_FILLED);
            sink->AddLine(D2D1::Point2F(cx - 3.8f, cy - 3.0f));
            sink->AddLine(D2D1::Point2F(cx + 0.8f, cy - 6.8f));
            sink->AddLine(D2D1::Point2F(cx + 0.8f, cy + 6.8f));
            sink->AddLine(D2D1::Point2F(cx - 3.8f, cy + 3.0f));
            sink->AddLine(D2D1::Point2F(cx - 7.5f, cy + 3.0f));
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            sink->Close();
            ctx->FillGeometry(body.Get(), brush);
        }
    }

    if (muted || level <= 0) {
        ctx->DrawLine(D2D1::Point2F(cx + 3.4f, cy - 3.2f), D2D1::Point2F(cx + 8.6f, cy + 3.2f), brush, 1.75f, st);
        ctx->DrawLine(D2D1::Point2F(cx + 8.6f, cy - 3.2f), D2D1::Point2F(cx + 3.4f, cy + 3.2f), brush, 1.75f, st);
        return;
    }

    auto drawWaveArc = [&](float rx, float ry, float xOff) {
        ComPtr<ID2D1PathGeometry> arc;
        if (FAILED(fac->CreatePathGeometry(&arc))) return;
        ComPtr<ID2D1GeometrySink> sink;
        if (FAILED(arc->Open(&sink))) return;
        sink->BeginFigure(D2D1::Point2F(cx + xOff, cy - ry * 0.72f), D2D1_FIGURE_BEGIN_HOLLOW);
        sink->AddArc(D2D1::ArcSegment(
            D2D1::Point2F(cx + xOff, cy + ry * 0.72f),
            D2D1::SizeF(rx, ry),
            0.0f,
            D2D1_SWEEP_DIRECTION_CLOCKWISE,
            D2D1_ARC_SIZE_SMALL
        ));
        sink->EndFigure(D2D1_FIGURE_END_OPEN);
        sink->Close();
        ctx->DrawGeometry(arc.Get(), brush, 1.65f, st);
    };

    drawWaveArc(4.2f, 4.6f, 3.2f);
    if (level >= 45) {
        drawWaveArc(7.2f, 7.8f, 5.2f);
    }
}

void drawSunVectorIcon(ID2D1DeviceContext* ctx, ID2D1SolidColorBrush* brush, ID2D1StrokeStyle* st, float cx, float cy, float r) {
    ctx->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r * 0.44f, r * 0.44f), brush, 1.75f, st);
    for (int i = 0; i < 8; ++i) {
        float ang = (float)i * (float)(kPi / 4.0);
        float c = std::cos(ang), s = std::sin(ang);
        ctx->DrawLine(
            D2D1::Point2F(cx + c * r * 0.70f, cy + s * r * 0.70f),
            D2D1::Point2F(cx + c * r * 0.98f, cy + s * r * 0.98f),
            brush, 1.75f, st
        );
    }
}

void drawTeardropPin(ID2D1DeviceContext* ctx, ID2D1SolidColorBrush* brush, float tipX, float tipY, float scale) {
    ComPtr<ID2D1Factory> fac;
    ctx->GetFactory(&fac);
    if (!fac) return;

    // Soft ground shadow
    brush->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.34f));
    ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(tipX, tipY + 1.2f * scale), 6.5f * scale, 2.2f * scale), brush);

    // Smooth cubic-Bezier teardrop silhouette (exact Google Maps pin proportions)
    ComPtr<ID2D1PathGeometry> pin;
    if (SUCCEEDED(fac->CreatePathGeometry(&pin))) {
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(pin->Open(&sink))) {
            float topY = tipY - 30.0f * scale;
            sink->BeginFigure(D2D1::Point2F(tipX, tipY), D2D1_FIGURE_BEGIN_FILLED);
            sink->AddBezier(D2D1::BezierSegment(
                D2D1::Point2F(tipX - 2.0f * scale, tipY - 5.0f * scale),
                D2D1::Point2F(tipX - 11.5f * scale, tipY - 12.2f * scale),
                D2D1::Point2F(tipX - 11.5f * scale, tipY - 18.8f * scale)
            ));
            sink->AddBezier(D2D1::BezierSegment(
                D2D1::Point2F(tipX - 11.5f * scale, topY + 4.4f * scale),
                D2D1::Point2F(tipX - 6.4f * scale, topY),
                D2D1::Point2F(tipX, topY)
            ));
            sink->AddBezier(D2D1::BezierSegment(
                D2D1::Point2F(tipX + 6.4f * scale, topY),
                D2D1::Point2F(tipX + 11.5f * scale, topY + 4.4f * scale),
                D2D1::Point2F(tipX + 11.5f * scale, tipY - 18.8f * scale)
            ));
            sink->AddBezier(D2D1::BezierSegment(
                D2D1::Point2F(tipX + 11.5f * scale, tipY - 12.2f * scale),
                D2D1::Point2F(tipX + 2.0f * scale, tipY - 5.0f * scale),
                D2D1::Point2F(tipX, tipY)
            ));
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            sink->Close();

            // Rich red gradient fill
            D2D1_GRADIENT_STOP stops[2] = {
                { 0.0f, D2D1::ColorF(0.96f, 0.32f, 0.26f, 1.0f) },
                { 1.0f, D2D1::ColorF(0.78f, 0.16f, 0.14f, 1.0f) }
            };
            ComPtr<ID2D1GradientStopCollection> coll;
            ComPtr<ID2D1LinearGradientBrush> grad;
            if (SUCCEEDED(ctx->CreateGradientStopCollection(stops, 2, &coll)) &&
                SUCCEEDED(ctx->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(tipX, topY), D2D1::Point2F(tipX, tipY)), coll.Get(), &grad))) {
                ctx->FillGeometry(pin.Get(), grad.Get());
            } else {
                brush->SetColor(D2D1::ColorF(0.92f, 0.26f, 0.21f, 0.99f));
                ctx->FillGeometry(pin.Get(), brush);
            }
            brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.24f));
            ctx->DrawGeometry(pin.Get(), brush, 0.85f);
        }
    }

    // Crisp white inner circle
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.98f));
    ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(tipX, tipY - 18.8f * scale), 4.2f * scale, 4.2f * scale), brush);
}

void drawVideoCamIcon(ID2D1DeviceContext* ctx, ID2D1SolidColorBrush* brush, float cx, float cy, float s) {
    D2D1_RECT_F body = D2D1::RectF(cx - s * 0.55f, cy - s * 0.34f, cx + s * 0.16f, cy + s * 0.34f);
    ctx->FillRoundedRectangle(D2D1::RoundedRect(body, 2.0f, 2.0f), brush);
    ComPtr<ID2D1Factory> fac;
    ctx->GetFactory(&fac);
    if (!fac) return;
    ComPtr<ID2D1PathGeometry> lens;
    if (SUCCEEDED(fac->CreatePathGeometry(&lens))) {
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(lens->Open(&sink))) {
            sink->BeginFigure(D2D1::Point2F(cx + s * 0.20f, cy - s * 0.08f), D2D1_FIGURE_BEGIN_FILLED);
            sink->AddLine(D2D1::Point2F(cx + s * 0.58f, cy - s * 0.30f));
            sink->AddLine(D2D1::Point2F(cx + s * 0.58f, cy + s * 0.30f));
            sink->AddLine(D2D1::Point2F(cx + s * 0.20f, cy + s * 0.08f));
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            sink->Close();
            ctx->FillGeometry(lens.Get(), brush);
        }
    }
}

void drawReplyIcon(ID2D1DeviceContext* ctx, ID2D1SolidColorBrush* brush, ID2D1StrokeStyle* st, float cx, float cy, float s) {
    ctx->DrawLine(D2D1::Point2F(cx - s * 0.48f, cy - s * 0.08f), D2D1::Point2F(cx - s * 0.12f, cy - s * 0.42f), brush, 1.55f, st);
    ctx->DrawLine(D2D1::Point2F(cx - s * 0.48f, cy - s * 0.08f), D2D1::Point2F(cx - s * 0.12f, cy + s * 0.26f), brush, 1.55f, st);
    ComPtr<ID2D1Factory> fac;
    ctx->GetFactory(&fac);
    if (!fac) return;
    ComPtr<ID2D1PathGeometry> curve;
    if (SUCCEEDED(fac->CreatePathGeometry(&curve))) {
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(curve->Open(&sink))) {
            sink->BeginFigure(D2D1::Point2F(cx - s * 0.44f, cy - s * 0.08f), D2D1_FIGURE_BEGIN_HOLLOW);
            sink->AddBezier(D2D1::BezierSegment(
                D2D1::Point2F(cx + s * 0.24f, cy - s * 0.08f),
                D2D1::Point2F(cx + s * 0.50f, cy + s * 0.06f),
                D2D1::Point2F(cx + s * 0.48f, cy + s * 0.44f)
            ));
            sink->EndFigure(D2D1_FIGURE_END_OPEN);
            sink->Close();
            ctx->DrawGeometry(curve.Get(), brush, 1.55f, st);
        }
    }
}

void drawArchiveIcon(ID2D1DeviceContext* ctx, ID2D1SolidColorBrush* brush, ID2D1StrokeStyle* st, float cx, float cy, float s) {
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - s * 0.50f, cy - s * 0.42f, cx + s * 0.50f, cy - s * 0.14f), 1.5f, 1.5f), brush, 1.4f, st);
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - s * 0.42f, cy - s * 0.14f, cx + s * 0.42f, cy + s * 0.44f), 1.5f, 1.5f), brush, 1.4f, st);
    ctx->DrawLine(D2D1::Point2F(cx - s * 0.14f, cy + s * 0.12f), D2D1::Point2F(cx + s * 0.14f, cy + s * 0.12f), brush, 1.5f, st);
}

void drawCopyIcon(ID2D1DeviceContext* ctx, ID2D1SolidColorBrush* brush, ID2D1StrokeStyle* st, float cx, float cy, float s) {
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - s * 0.14f, cy - s * 0.16f, cx + s * 0.46f, cy + s * 0.46f), 2.0f, 2.0f), brush, 1.4f, st);
    ctx->DrawLine(D2D1::Point2F(cx - s * 0.44f, cy + s * 0.16f), D2D1::Point2F(cx - s * 0.44f, cy - s * 0.44f), brush, 1.4f, st);
    ctx->DrawLine(D2D1::Point2F(cx - s * 0.44f, cy - s * 0.44f), D2D1::Point2F(cx + s * 0.16f, cy - s * 0.44f), brush, 1.4f, st);
}

// =============================================================================
// Apple-Quality Bezier Weather Vector Icons (Zero Primitive Circle Stacking)
// =============================================================================

void fillSmoothCloudPath(ID2D1DeviceContext* ctx, ID2D1SolidColorBrush* brush, float cx, float cy, float s, D2D1_COLOR_F col) {
    ComPtr<ID2D1Factory> fac;
    ctx->GetFactory(&fac);
    if (!fac) return;
    ComPtr<ID2D1PathGeometry> cloud;
    if (FAILED(fac->CreatePathGeometry(&cloud))) return;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(cloud->Open(&sink))) return;

    // Single continuous organic Bezier cloud silhouette
    sink->BeginFigure(D2D1::Point2F(cx - 8.5f * s, cy + 7.2f * s), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddBezier(D2D1::BezierSegment(
        D2D1::Point2F(cx - 14.5f * s, cy + 7.2f * s),
        D2D1::Point2F(cx - 15.2f * s, cy - 1.2f * s),
        D2D1::Point2F(cx - 9.0f * s, cy - 2.0f * s)
    ));
    sink->AddBezier(D2D1::BezierSegment(
        D2D1::Point2F(cx - 8.4f * s, cy - 9.6f * s),
        D2D1::Point2F(cx + 2.8f * s, cy - 11.4f * s),
        D2D1::Point2F(cx + 6.2f * s, cy - 3.6f * s)
    ));
    sink->AddBezier(D2D1::BezierSegment(
        D2D1::Point2F(cx + 13.8f * s, cy - 3.4f * s),
        D2D1::Point2F(cx + 15.0f * s, cy + 7.2f * s),
        D2D1::Point2F(cx + 7.8f * s, cy + 7.2f * s)
    ));
    sink->AddLine(D2D1::Point2F(cx - 8.5f * s, cy + 7.2f * s));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->Close();

    brush->SetColor(col);
    ctx->FillGeometry(cloud.Get(), brush);
}

void fillCrescentMoonPath(ID2D1DeviceContext* ctx, ID2D1SolidColorBrush* brush, float cx, float cy, float s, D2D1_COLOR_F col) {
    ComPtr<ID2D1Factory> fac;
    ctx->GetFactory(&fac);
    if (!fac) return;
    ComPtr<ID2D1PathGeometry> moon;
    if (FAILED(fac->CreatePathGeometry(&moon))) return;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(moon->Open(&sink))) return;

    // True crescent path via two opposing circular arcs (no background-colored cutout circle!)
    float rOut = 9.8f * s;
    float rIn = 8.4f * s;
    D2D1_POINT_2F pTop = D2D1::Point2F(cx + 1.8f * s, cy - 9.2f * s);
    D2D1_POINT_2F pBot = D2D1::Point2F(cx + 7.2f * s, cy + 5.8f * s);
    sink->BeginFigure(pTop, D2D1_FIGURE_BEGIN_FILLED);
    sink->AddArc(D2D1::ArcSegment(pBot, D2D1::SizeF(rOut, rOut), 0.0f, D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, D2D1_ARC_SIZE_LARGE));
    sink->AddArc(D2D1::ArcSegment(pTop, D2D1::SizeF(rIn, rIn), 0.0f, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->Close();

    brush->SetColor(col);
    ctx->FillGeometry(moon.Get(), brush);
}

void drawFourPointStar(ID2D1DeviceContext* ctx, ID2D1SolidColorBrush* brush, float cx, float cy, float r) {
    ComPtr<ID2D1Factory> fac;
    ctx->GetFactory(&fac);
    if (!fac) return;
    ComPtr<ID2D1PathGeometry> star;
    if (FAILED(fac->CreatePathGeometry(&star))) return;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(star->Open(&sink))) return;
    sink->BeginFigure(D2D1::Point2F(cx, cy - r), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(D2D1::Point2F(cx, cy), D2D1::Point2F(cx + r, cy)));
    sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(D2D1::Point2F(cx, cy), D2D1::Point2F(cx, cy + r)));
    sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(D2D1::Point2F(cx, cy), D2D1::Point2F(cx - r, cy)));
    sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(D2D1::Point2F(cx, cy), D2D1::Point2F(cx, cy - r)));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->Close();
    ctx->FillGeometry(star.Get(), brush);
}

void drawWeatherVectorIcon(
    ID2D1DeviceContext* ctx,
    ID2D1SolidColorBrush* brush,
    ID2D1StrokeStyle* roundStroke,
    const std::string& key,
    float cx,
    float cy,
    float s,
    float t
) {
    if (key == "sunny") {
        // Warm layered radial glow + crisp sun + gently rotating round-capped rays
        drawRadialGlowEllipse(ctx, cx, cy, 22.0f * s, 22.0f * s, D2D1::ColorF(1.0f, 0.90f, 0.42f, 0.36f), D2D1::ColorF(1.0f, 0.84f, 0.30f, 0.12f));
        brush->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.18f));
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy + 1.8f * s), 8.2f * s, 8.2f * s), brush);

        D2D1_GRADIENT_STOP stops[2] = {
            { 0.0f, D2D1::ColorF(1.0f, 0.96f, 0.62f, 1.0f) },
            { 1.0f, D2D1::ColorF(1.0f, 0.78f, 0.18f, 1.0f) }
        };
        ComPtr<ID2D1GradientStopCollection> coll;
        ComPtr<ID2D1LinearGradientBrush> grad;
        if (SUCCEEDED(ctx->CreateGradientStopCollection(stops, 2, &coll)) &&
            SUCCEEDED(ctx->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(cx, cy - 8.0f * s), D2D1::Point2F(cx, cy + 8.0f * s)), coll.Get(), &grad))) {
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), 8.2f * s, 8.2f * s), grad.Get());
        }
        brush->SetColor(D2D1::ColorF(1.0f, 0.92f, 0.46f, 0.96f));
        float rot = t * 0.14f;
        for (int i = 0; i < 8; ++i) {
            float ang = rot + (float)i * (float)(kPi / 4.0);
            float c = std::cos(ang), sn = std::sin(ang);
            ctx->DrawLine(
                D2D1::Point2F(cx + c * 11.4f * s, cy + sn * 11.4f * s),
                D2D1::Point2F(cx + c * 14.6f * s, cy + sn * 14.6f * s),
                brush, 2.2f * s, roundStroke
            );
        }
        return;
    }

    if (key == "clear-night") {
        drawRadialGlowEllipse(ctx, cx, cy, 18.0f * s, 18.0f * s, D2D1::ColorF(0.76f, 0.86f, 1.0f, 0.22f), D2D1::ColorF(0.56f, 0.70f, 1.0f, 0.06f));
        fillCrescentMoonPath(ctx, brush, cx - 1.5f * s, cy + 1.5f * s, s, D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.26f));
        fillCrescentMoonPath(ctx, brush, cx - 1.5f * s, cy, s, D2D1::ColorF(0.94f, 0.96f, 1.0f, 0.98f));
        float tw = 0.65f + 0.35f * std::sin(t * 2.4f);
        brush->SetColor(D2D1::ColorF(1.0f, 0.96f, 0.78f, tw));
        drawFourPointStar(ctx, brush, cx + 10.2f * s, cy - 8.2f * s, 3.6f * s);
        brush->SetColor(D2D1::ColorF(0.90f, 0.95f, 1.0f, 1.0f - tw * 0.35f));
        drawFourPointStar(ctx, brush, cx + 13.4f * s, cy - 1.0f * s, 2.2f * s);
        return;
    }

    if (key == "windy" || key == "sandstorm") {
        ComPtr<ID2D1Factory> fac;
        ctx->GetFactory(&fac);
        D2D1_COLOR_F col = (key == "sandstorm")
            ? D2D1::ColorF(1.0f, 0.90f, 0.62f, 0.96f)
            : D2D1::ColorF(0.94f, 0.98f, 1.0f, 0.96f);
        brush->SetColor(col);
        auto drawGust = [&](float x0, float y0, float len, float curlDir) {
            if (!fac) return;
            ComPtr<ID2D1PathGeometry> pg;
            if (FAILED(fac->CreatePathGeometry(&pg))) return;
            ComPtr<ID2D1GeometrySink> sink;
            if (FAILED(pg->Open(&sink))) return;
            sink->BeginFigure(D2D1::Point2F(x0, y0), D2D1_FIGURE_BEGIN_HOLLOW);
            sink->AddLine(D2D1::Point2F(x0 + len, y0));
            sink->AddBezier(D2D1::BezierSegment(
                D2D1::Point2F(x0 + len + 4.0f * s, y0),
                D2D1::Point2F(x0 + len + 4.0f * s, y0 + curlDir * 5.2f * s),
                D2D1::Point2F(x0 + len - 0.5f * s, y0 + curlDir * 4.8f * s)
            ));
            sink->EndFigure(D2D1_FIGURE_END_OPEN);
            sink->Close();
            ctx->DrawGeometry(pg.Get(), brush, 2.0f * s, roundStroke);
        };
        drawGust(cx - 12.0f * s, cy - 4.5f * s, 18.0f * s, -1.0f);
        drawGust(cx - 14.0f * s, cy + 1.2f * s, 23.0f * s, 1.0f);
        drawGust(cx - 8.5f * s, cy + 6.8f * s, 14.0f * s, 1.0f);
        return;
    }

    // Cloud-based weather icons
    bool isNight = (key.find("night") != std::string::npos);
    if (key == "cloudy") {
        drawRadialGlowEllipse(ctx, cx + 6.5f * s, cy - 6.0f * s, 12.0f * s, 12.0f * s, D2D1::ColorF(1.0f, 0.88f, 0.36f, 0.38f), D2D1::ColorF(1.0f, 0.80f, 0.20f, 0.08f));
        brush->SetColor(D2D1::ColorF(1.0f, 0.85f, 0.30f, 0.98f));
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + 6.5f * s, cy - 6.0f * s), 6.2f * s, 6.2f * s), brush);
    } else if (key == "cloudy-night") {
        fillCrescentMoonPath(ctx, brush, cx + 6.2f * s, cy - 6.2f * s, s * 0.68f, D2D1::ColorF(0.92f, 0.95f, 1.0f, 0.92f));
    }

    // Soft drop shadow + crisp single-contour Bezier cloud
    fillSmoothCloudPath(ctx, brush, cx, cy + 0.8f * s, s, D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.24f));
    fillSmoothCloudPath(ctx, brush, cx, cy - 1.2f * s, s, isNight
        ? D2D1::ColorF(0.88f, 0.92f, 0.99f, 0.94f)
        : D2D1::ColorF(0.98f, 0.99f, 1.0f, 0.97f));

    if (key.find("rain") != std::string::npos) {
        brush->SetColor(D2D1::ColorF(0.58f, 0.86f, 1.0f, 0.96f));
        for (int i = -1; i <= 1; ++i) {
            float rx = cx + (float)i * 5.8f * s;
            float ry = cy + 9.2f * s + (i == 0 ? 1.5f * s : 0.0f);
            ctx->DrawLine(D2D1::Point2F(rx, ry), D2D1::Point2F(rx - 2.0f * s, ry + 5.4f * s), brush, 2.0f * s, roundStroke);
        }
    } else if (key.find("thunderstorm") != std::string::npos) {
        // Crisp filled golden lightning bolt polygon
        ComPtr<ID2D1Factory> fac;
        ctx->GetFactory(&fac);
        if (fac) {
            ComPtr<ID2D1PathGeometry> bolt;
            if (SUCCEEDED(fac->CreatePathGeometry(&bolt))) {
                ComPtr<ID2D1GeometrySink> sink;
                if (SUCCEEDED(bolt->Open(&sink))) {
                    sink->BeginFigure(D2D1::Point2F(cx + 1.4f * s, cy + 4.5f * s), D2D1_FIGURE_BEGIN_FILLED);
                    sink->AddLine(D2D1::Point2F(cx - 3.6f * s, cy + 11.8f * s));
                    sink->AddLine(D2D1::Point2F(cx + 0.2f * s, cy + 11.8f * s));
                    sink->AddLine(D2D1::Point2F(cx - 2.2f * s, cy + 18.2f * s));
                    sink->AddLine(D2D1::Point2F(cx + 4.6f * s, cy + 9.6f * s));
                    sink->AddLine(D2D1::Point2F(cx + 0.8f * s, cy + 9.6f * s));
                    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                    sink->Close();
                    brush->SetColor(D2D1::ColorF(1.0f, 0.86f, 0.26f, 0.99f));
                    ctx->FillGeometry(bolt.Get(), brush);
                }
            }
        }
    } else if (key.find("snow") != std::string::npos) {
        brush->SetColor(D2D1::ColorF(0.95f, 0.98f, 1.0f, 0.96f));
        for (int i = -1; i <= 1; ++i) {
            float fx = cx + (float)i * 6.4f * s;
            float fy = cy + 11.8f * s + (i == 0 ? 1.8f * s : 0.0f);
            float fr = 2.6f * s;
            for (int k = 0; k < 3; ++k) {
                float a = (float)k * (float)(kPi / 3.0);
                ctx->DrawLine(D2D1::Point2F(fx - std::cos(a) * fr, fy - std::sin(a) * fr), D2D1::Point2F(fx + std::cos(a) * fr, fy + std::sin(a) * fr), brush, 1.25f * s, roundStroke);
            }
        }
    } else if (key.find("fog") != std::string::npos) {
        brush->SetColor(D2D1::ColorF(0.90f, 0.94f, 0.99f, 0.82f));
        ctx->DrawLine(D2D1::Point2F(cx - 10.5f * s, cy + 9.8f * s), D2D1::Point2F(cx + 10.5f * s, cy + 9.8f * s), brush, 2.0f * s, roundStroke);
        brush->SetColor(D2D1::ColorF(0.90f, 0.94f, 0.99f, 0.56f));
        ctx->DrawLine(D2D1::Point2F(cx - 7.5f * s, cy + 13.6f * s), D2D1::Point2F(cx + 7.5f * s, cy + 13.6f * s), brush, 2.0f * s, roundStroke);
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

std::pair<D2D1_COLOR_F, D2D1_COLOR_F> pickAvatarPalette(const std::string& seed) {
    static const std::pair<D2D1_COLOR_F, D2D1_COLOR_F> kPalettes[] = {
        { D2D1::ColorF(0.34f, 0.56f, 0.98f, 0.30f), D2D1::ColorF(0.76f, 0.88f, 1.00f, 0.98f) }, // Sky/Indigo
        { D2D1::ColorF(0.18f, 0.78f, 0.54f, 0.28f), D2D1::ColorF(0.64f, 0.98f, 0.82f, 0.98f) }, // Emerald
        { D2D1::ColorF(0.94f, 0.34f, 0.46f, 0.28f), D2D1::ColorF(1.00f, 0.78f, 0.84f, 0.98f) }, // Rose
        { D2D1::ColorF(0.96f, 0.66f, 0.20f, 0.28f), D2D1::ColorF(1.00f, 0.88f, 0.62f, 0.98f) }, // Amber
        { D2D1::ColorF(0.66f, 0.44f, 0.98f, 0.30f), D2D1::ColorF(0.86f, 0.78f, 1.00f, 0.98f) }, // Violet
        { D2D1::ColorF(0.16f, 0.72f, 0.86f, 0.28f), D2D1::ColorF(0.68f, 0.94f, 1.00f, 0.98f) }, // Cyan
    };
    unsigned h = 2166136261u;
    for (unsigned char c : seed) {
        h ^= c;
        h *= 16777619u;
    }
    return kPalettes[h % 6];
}

std::string sanitizeUrl(const std::string& url, const std::string& fallback) {
    if (url.rfind("https://", 0) == 0 || url.rfind("http://", 0) == 0) return url;
    return fallback;
}

std::string trimAscii(std::string s) {
    auto isSp = [](unsigned char c) { return std::isspace(c) != 0; };
    while (!s.empty() && isSp((unsigned char)s.front())) s.erase(s.begin());
    while (!s.empty() && isSp((unsigned char)s.back())) s.pop_back();
    return s;
}

std::string ordinalSuffix(int day) {
    int mod100 = day % 100;
    if (mod100 >= 11 && mod100 <= 13) return "th";
    switch (day % 10) {
        case 1: return "st";
        case 2: return "nd";
        case 3: return "rd";
        default: return "th";
    }
}

std::string formatLocalDateWithOffset(int offsetDays) {
    static const char* kDays[] = { "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday" };
    static const char* kMonths[] = {
        "January", "February", "March", "April", "May", "June",
        "July", "August", "September", "October", "November", "December"
    };
    SYSTEMTIME st{};
    GetLocalTime(&st);
    if (offsetDays != 0) {
        FILETIME ft{};
        if (SystemTimeToFileTime(&st, &ft)) {
            ULARGE_INTEGER ui{};
            ui.LowPart = ft.dwLowDateTime;
            ui.HighPart = ft.dwHighDateTime;
            ui.QuadPart += (ULONGLONG)((int64_t)offsetDays * 86400LL * 10000000LL);
            ft.dwLowDateTime = ui.LowPart;
            ft.dwHighDateTime = ui.HighPart;
            FileTimeToSystemTime(&ft, &st);
        }
    }
    int dow = std::clamp((int)st.wDayOfWeek, 0, 6);
    int mon = std::clamp((int)st.wMonth - 1, 0, 11);
    int day = (int)st.wDay;
    return std::string(kDays[dow]) + " " + std::to_string(day) + ordinalSuffix(day) + ", " + kMonths[mon];
}

std::string expandMonthAbbr(const std::string& m) {
    std::string lo = toLowerStr(m);
    if (lo == "jan") return "January";
    if (lo == "feb") return "February";
    if (lo == "mar") return "March";
    if (lo == "apr") return "April";
    if (lo == "may") return "May";
    if (lo == "jun") return "June";
    if (lo == "jul") return "July";
    if (lo == "aug") return "August";
    if (lo == "sep" || lo == "sept") return "September";
    if (lo == "oct") return "October";
    if (lo == "nov") return "November";
    if (lo == "dec") return "December";
    return m;
}

std::string formatCalendarHeaderDate(const std::string& rawLabel) {
    std::string clean = trimAscii(rawLabel);
    std::string lo = toLowerStr(clean);
    if (lo.empty() || lo == "today") return formatLocalDateWithOffset(0);
    if (lo == "tomorrow") return formatLocalDateWithOffset(1);
    if (lo == "yesterday") return formatLocalDateWithOffset(-1);

    // Convert backend format like "Saturday, Dec 26" -> "Saturday 26th, December"
    size_t comma = clean.find(',');
    if (comma != std::string::npos) {
        std::string weekday = trimAscii(clean.substr(0, comma));
        std::string rest = trimAscii(clean.substr(comma + 1));
        size_t sp = rest.find(' ');
        if (sp != std::string::npos) {
            std::string monTok = trimAscii(rest.substr(0, sp));
            std::string dayTok = trimAscii(rest.substr(sp + 1));
            int dayNum = std::atoi(dayTok.c_str());
            if (!weekday.empty() && dayNum >= 1 && dayNum <= 31) {
                return weekday + " " + std::to_string(dayNum) + ordinalSuffix(dayNum) + ", " + expandMonthAbbr(monTok);
            }
        }
    }
    return clean;
}

std::pair<std::string, std::string> splitTimeRange(const std::string& rawTime, bool isAllDay) {
    if (isAllDay) return { "All day", "" };
    std::string t = trimAscii(rawTime);
    if (t.empty()) return { "All day", "" };

    static const char* kSeps[] = { "\xE2\x80\x93", "\xE2\x80\x94", " - ", "-" };
    for (const char* sep : kSeps) {
        size_t pos = t.find(sep);
        if (pos != std::string::npos) {
            std::string a = trimAscii(t.substr(0, pos));
            std::string b = trimAscii(t.substr(pos + std::strlen(sep)));
            if (!a.empty()) return { a, b };
        }
    }
    return { t, "" };
}

} // namespace

void NativeCardHost::clear() {
    m_cards.clear();
    m_hits.clear();
    m_totalHeight = 0.0f;
    m_hoverHitIdx = -1;
    m_draggingSliderIdx = -1;
}

bool NativeCardHost::hasAnimatedCard(float elapsedTime) const {
    for (const auto& c : m_cards) {
        switch (c.kind) {
            case CardKind::Weather:
            case CardKind::Location:
                return true;
            case CardKind::SpotifyTracks:
            case CardKind::SpotifyArtist:
            case CardKind::SpotifyAlbums:
            case CardKind::SpotifyPlaylists:
            case CardKind::SpotifyLibraryPlaylists:
                if (!c.spotify.playingId.empty()) return true;
                break;
            case CardKind::YouTube:
                if (c.youtube.copiedUntilTime > 0.0f && elapsedTime <= c.youtube.copiedUntilTime + 0.25f) {
                    return true;
                }
                break;
            default:
                break;
        }
    }
    return false;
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
        entry.spotify.headerTitle = "Songs";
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
                it.artist = artists;
                it.subtitle = !artists.empty() ? artists : "Spotify Track";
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
        entry.spotify.headerTitle = "Albums";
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
                std::string trkStr = (trks > 0) ? (std::to_string(trks) + (trks == 1 ? " track" : " tracks")) : "";
                it.artist = artists;
                it.year = year;
                it.meta = trkStr;
                if (!year.empty() && !trkStr.empty()) {
                    it.subtitle = year + " \xC2\xB7 " + trkStr;
                } else if (!year.empty()) {
                    it.subtitle = year;
                } else if (!trkStr.empty()) {
                    it.subtitle = trkStr;
                } else {
                    it.subtitle = artists;
                }
                it.image = a.getString("image");
                it.spotifyUrl = a.getString("spotifyUrl");
                if (!it.id.empty()) entry.spotify.items.push_back(std::move(it));
            }
        }
        if (entry.spotify.items.empty()) return false;
    } else if (ct == "spotify_playlists" || ct == "spotify_library_playlists") {
        bool isLib = (ct == "spotify_library_playlists");
        entry.kind = isLib ? CardKind::SpotifyLibraryPlaylists : CardKind::SpotifyPlaylists;
        entry.spotify.headerTitle = isLib ? "Your Library" : "Playlists";
        entry.spotify.itemType = "playlist";
        entry.spotify.showShuffle = false;
        entry.spotify.listOnly = isLib;
        entry.spotify.totalCount = (int)root.getNumber("total", 0.0);

        if (const mini_json::Value* arr = root.get("playlists"); arr && arr->isArray()) {
            size_t cap = isLib ? 6 : 5;
            for (size_t i = 0; i < arr->arrVal.size() && i < cap; ++i) {
                if (!arr->arrVal[i].isObject()) continue;
                const auto& p = arr->arrVal[i];
                SpotifyMediaItem it;
                it.id = p.getString("id");
                it.name = p.getString("name", "Playlist");
                std::string owner = p.getString("owner");
                it.artist = owner;
                if (isLib && p.has("isOwner")) {
                    it.subtitle = p.getBool("isOwner")
                        ? "Made by you"
                        : (owner.empty() ? "Saved playlist" : ("Saved \xC2\xB7 " + owner));
                } else if (isLib) {
                    it.subtitle = owner.empty() ? "Saved playlist" : ("Saved \xC2\xB7 " + owner);
                } else {
                    it.subtitle = owner.empty() ? "Spotify Playlist" : ("By " + owner);
                }
                int trks = (int)p.getNumber("totalTracks", 0.0);
                if (trks > 0) it.meta = std::to_string(trks) + (trks == 1 ? " track" : " tracks");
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
            return 134.0f;
        case CardKind::SystemSlider:
            return 78.0f;
        case CardKind::Location:
            return 208.0f;
        case CardKind::Calendar: {
            const auto& cal = c.calendar;
            float h = 54.0f;
            if (cal.mode == "created" || cal.mode == "updated" || cal.mode == "deleted") {
                h += 84.0f + 14.0f;
                if (cal.hasSingleEvent && !cal.singleEvent.meetLink.empty()) h += 42.0f;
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
                    h += (float)shown * 84.0f + 14.0f;
                }
            }
            return std::max(108.0f, h);
        }
        case CardKind::Gmail: {
            const auto& gm = c.gmail;
            if (gm.mode == "read") {
                float sumH = measureTextH(res.dwriteFactory, res.bodyFormat, utf8_to_wide(gm.summary), std::max(120.0f, w - 36.0f));
                return 144.0f + std::min(180.0f, sumH + 14.0f) + 56.0f;
            }
            if (gm.emails.empty()) return 104.0f;
            size_t shown = std::min<size_t>(gm.emails.size(), 5);
            return 54.0f + (float)shown * 122.0f + 6.0f;
        }
        case CardKind::SpotifyArtist:
            return 186.0f;
        case CardKind::SpotifyTracks: {
            const auto& sp = c.spotify;
            size_t rem = sp.items.size() > 1 ? std::min<size_t>(sp.items.size() - 1, 4) : 0;
            return 110.0f + (float)rem * 58.0f;
        }
        case CardKind::SpotifyAlbums: {
            float tileW = (w - 32.0f - 24.0f) / 3.0f;
            float artSz = std::max(64.0f, tileW - 16.0f);
            float tileH = artSz + 62.0f;
            return 44.0f + tileH + 16.0f;
        }
        case CardKind::SpotifyPlaylists: {
            return (c.spotify.items.size() > 1) ? (138.0f + 12.0f + 64.0f + 14.0f) : 138.0f;
        }
        case CardKind::SpotifyLibraryPlaylists: {
            size_t rows = std::min<size_t>(c.spotify.items.size(), 6);
            return 54.0f + (float)rows * 64.0f + 14.0f;
        }
        case CardKind::YouTube: {
            float thumbH = std::round(std::clamp(w * 9.0f / 16.0f, 168.0f, 226.0f));
            return thumbH + 132.0f;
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
                muteHit.rect = D2D1::RectF(x + 12.0f, y + 18.0f, x + 54.0f, y + 60.0f);
                m_hits.push_back(std::move(muteHit));
            }
            HitRegion trHit;
            trHit.type = HitRegion::ActionType::SliderTrack;
            trHit.cardIdx = cardIdx;
            trHit.trackRect = D2D1::RectF(x + 64.0f, y + 41.0f, x + w - 18.0f, y + 53.0f);
            trHit.rect = D2D1::RectF(x + 58.0f, y + 26.0f, x + w - 12.0f, y + 68.0f);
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
            pillHit.rect = D2D1::RectF(x + 12.0f, y + 12.0f, x + std::min(w - 24.0f, 268.0f), y + 42.0f);
            m_hits.push_back(std::move(pillHit));

            float bx = x + w - 42.0f;
            float by = y + c.height - 104.0f;
            auto addCtrl = [&](HitRegion::ActionType t, float top) {
                HitRegion hr;
                hr.type = t;
                hr.cardIdx = cardIdx;
                hr.rect = D2D1::RectF(bx, top, bx + 30.0f, top + 28.0f);
                m_hits.push_back(std::move(hr));
            };
            addCtrl(HitRegion::ActionType::MapZoomIn, by);
            addCtrl(HitRegion::ActionType::MapZoomOut, by + 28.0f);
            addCtrl(HitRegion::ActionType::MapRecenter, by + 64.0f);
            break;
        }

        case CardKind::Calendar: {
            const auto& cal = c.calendar;
            HitRegion openCal;
            openCal.type = HitRegion::ActionType::OpenUrl;
            openCal.cardIdx = cardIdx;
            openCal.strParam1 = "https://calendar.google.com";
            openCal.rect = D2D1::RectF(x + w - 114.0f, y + 11.0f, x + w - 12.0f, y + 36.0f);
            m_hits.push_back(std::move(openCal));

            if (cal.mode == "created" || cal.mode == "updated" || cal.mode == "deleted") {
                if (cal.hasSingleEvent) {
                    const auto& ev = cal.singleEvent;
                    if (!ev.meetLink.empty()) {
                        HitRegion mh;
                        mh.type = HitRegion::ActionType::OpenUrl;
                        mh.cardIdx = cardIdx;
                        mh.strParam1 = sanitizeUrl(ev.meetLink, "https://calendar.google.com");
                        mh.rect = D2D1::RectF(x + 14.0f, y + c.height - 46.0f, x + 154.0f, y + c.height - 14.0f);
                        m_hits.push_back(std::move(mh));
                    }
                    if (!ev.htmlLink.empty()) {
                        HitRegion eh;
                        eh.type = HitRegion::ActionType::OpenUrl;
                        eh.cardIdx = cardIdx;
                        eh.strParam1 = sanitizeUrl(ev.htmlLink, "https://calendar.google.com");
                        eh.rect = D2D1::RectF(x + 14.0f, y + 54.0f, x + w - 14.0f, y + 138.0f);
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
                float curY = y + 54.0f;
                size_t shown = std::min<size_t>(cal.events.size(), 6);
                for (size_t i = 0; i < shown; ++i) {
                    const auto& ev = cal.events[i];
                    if (!ev.meetLink.empty()) {
                        HitRegion mh;
                        mh.type = HitRegion::ActionType::OpenUrl;
                        mh.cardIdx = cardIdx;
                        mh.intParam = 100 + (int)i;
                        mh.strParam1 = sanitizeUrl(ev.meetLink, "https://calendar.google.com");
                        mh.rect = D2D1::RectF(x + w - 102.0f, curY + 27.0f, x + w - 28.0f, curY + 57.0f);
                        m_hits.push_back(std::move(mh));
                    }
                    HitRegion rowHit;
                    rowHit.type = HitRegion::ActionType::OpenUrl;
                    rowHit.cardIdx = cardIdx;
                    rowHit.intParam = (int)i;
                    rowHit.strParam1 = sanitizeUrl(!ev.htmlLink.empty() ? ev.htmlLink : ev.meetLink, "https://calendar.google.com");
                    rowHit.rect = D2D1::RectF(x + 14.0f, curY, x + w - 14.0f, curY + 84.0f);
                    m_hits.push_back(std::move(rowHit));
                    curY += 84.0f;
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
                float btnY = y + c.height - 46.0f;
                float btnW = (w - 46.0f) * 0.5f;
                HitRegion replyHit;
                replyHit.type = HitRegion::ActionType::SendCommand;
                replyHit.cardIdx = cardIdx;
                replyHit.intParam = 1;
                replyHit.strParam1 = "Help me draft a reply to the email from " + gm.sender + " (ID: " + gm.id + ")";
                replyHit.rect = D2D1::RectF(x + 18.0f, btnY, x + 18.0f + btnW, btnY + 34.0f);
                m_hits.push_back(std::move(replyHit));

                HitRegion archHit;
                archHit.type = HitRegion::ActionType::SendCommand;
                archHit.cardIdx = cardIdx;
                archHit.intParam = 2;
                archHit.strParam1 = "Archive the email from " + gm.sender + " (ID: " + gm.id + ")";
                archHit.rect = D2D1::RectF(x + 28.0f + btnW, btnY, x + w - 18.0f, btnY + 34.0f);
                m_hits.push_back(std::move(archHit));
            } else {
                float curY = y + 54.0f;
                size_t shown = std::min<size_t>(gm.emails.size(), 5);
                for (size_t i = 0; i < shown; ++i) {
                    const auto& em = gm.emails[i];
                    HitRegion row;
                    row.type = HitRegion::ActionType::SendCommand;
                    row.cardIdx = cardIdx;
                    row.intParam = (int)i;
                    row.strParam1 = "Read the email from " + em.sender + " with subject \"" + em.subject + "\" (UID: " + em.id + ")";
                    row.rect = D2D1::RectF(x + 14.0f, curY, x + w - 14.0f, curY + 114.0f);
                    m_hits.push_back(std::move(row));
                    curY += 122.0f;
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

        case CardKind::SpotifyTracks: {
            const auto& sp = c.spotify;
            if (sp.items.empty()) break;
            HitRegion hero;
            hero.type = HitRegion::ActionType::SpotifyPlay;
            hero.cardIdx = cardIdx;
            hero.intParam = 0;
            hero.strParam1 = sp.items[0].id;
            hero.strParam2 = "track";
            hero.rect = D2D1::RectF(x, y, x + w, y + 110.0f);
            m_hits.push_back(std::move(hero));

            float curY = y + 110.0f;
            for (size_t i = 1; i < sp.items.size() && i < 5; ++i) {
                HitRegion row;
                row.type = HitRegion::ActionType::SpotifyPlay;
                row.cardIdx = cardIdx;
                row.intParam = (int)i;
                row.strParam1 = sp.items[i].id;
                row.strParam2 = "track";
                row.rect = D2D1::RectF(x, curY, x + w, curY + 58.0f);
                m_hits.push_back(std::move(row));
                curY += 58.0f;
            }
            break;
        }

        case CardKind::SpotifyAlbums: {
            const auto& sp = c.spotify;
            size_t shown = std::min<size_t>(sp.items.size(), 3);
            float tileW = (w - 32.0f - 24.0f) / 3.0f;
            float artSz = std::max(64.0f, tileW - 16.0f);
            float tileH = artSz + 62.0f;
            float ty = y + 44.0f;
            for (size_t i = 0; i < shown; ++i) {
                float tx = x + 16.0f + (float)i * (tileW + 12.0f);
                HitRegion hr;
                hr.type = HitRegion::ActionType::SpotifyPlay;
                hr.cardIdx = cardIdx;
                hr.intParam = (int)i;
                hr.strParam1 = sp.items[i].id;
                hr.strParam2 = "album";
                hr.rect = D2D1::RectF(tx, ty, tx + tileW, ty + tileH);
                m_hits.push_back(std::move(hr));
            }
            break;
        }

        case CardKind::SpotifyPlaylists: {
            const auto& sp = c.spotify;
            if (sp.items.empty()) break;
            HitRegion hero;
            hero.type = HitRegion::ActionType::SpotifyPlay;
            hero.cardIdx = cardIdx;
            hero.intParam = 0;
            hero.strParam1 = sp.items[0].id;
            hero.strParam2 = "playlist";
            hero.rect = D2D1::RectF(x, y, x + w, y + 138.0f);
            m_hits.push_back(std::move(hero));

            if (sp.items.size() > 1) {
                size_t compCount = std::min<size_t>(sp.items.size() - 1, 2);
                float tileW = (compCount == 1) ? (w - 28.0f) : ((w - 28.0f - 10.0f) * 0.5f);
                float ty = y + 138.0f + 12.0f;
                for (size_t ci = 0; ci < compCount; ++ci) {
                    float tx = x + 14.0f + (float)ci * (tileW + 10.0f);
                    HitRegion hr;
                    hr.type = HitRegion::ActionType::SpotifyPlay;
                    hr.cardIdx = cardIdx;
                    hr.intParam = (int)(ci + 1);
                    hr.strParam1 = sp.items[ci + 1].id;
                    hr.strParam2 = "playlist";
                    hr.rect = D2D1::RectF(tx, ty, tx + tileW, ty + 64.0f);
                    m_hits.push_back(std::move(hr));
                }
            }
            break;
        }

        case CardKind::SpotifyLibraryPlaylists: {
            const auto& sp = c.spotify;
            float curY = y + 54.0f;
            size_t rows = std::min<size_t>(sp.items.size(), 6);
            for (size_t i = 0; i < rows; ++i) {
                HitRegion hr;
                hr.type = HitRegion::ActionType::SpotifyPlay;
                hr.cardIdx = cardIdx;
                hr.intParam = (int)i;
                hr.strParam1 = sp.items[i].id;
                hr.strParam2 = "playlist";
                hr.rect = D2D1::RectF(x + 14.0f, curY, x + w - 14.0f, curY + 64.0f);
                m_hits.push_back(std::move(hr));
                curY += 64.0f;
            }
            break;
        }

        case CardKind::YouTube: {
            const auto& yt = c.youtube;
            if (yt.videos.empty()) break;
            int idx = std::clamp(yt.activeIdx, 0, (int)yt.videos.size() - 1);
            const auto& vid = yt.videos[idx];
            float thumbH = std::round(std::clamp(w * 9.0f / 16.0f, 168.0f, 226.0f));

            if (yt.videos.size() > 1) {
                float dotRowW = 0.0f;
                for (size_t i = 0; i < yt.videos.size(); ++i) {
                    dotRowW += ((int)i == idx ? 26.0f : 10.0f) + (i > 0 ? 6.0f : 0.0f);
                }
                float dx = x + (w - dotRowW) * 0.5f;
                float dy = y + 10.0f;
                for (size_t i = 0; i < yt.videos.size(); ++i) {
                    float dw = ((int)i == idx) ? 26.0f : 10.0f;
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
                prevH.rect = D2D1::RectF(x + 10.0f, y + thumbH * 0.5f - 18.0f, x + 44.0f, y + thumbH * 0.5f + 18.0f);
                m_hits.push_back(std::move(prevH));

                HitRegion nextH;
                nextH.type = HitRegion::ActionType::YouTubeNext;
                nextH.cardIdx = cardIdx;
                nextH.rect = D2D1::RectF(x + w - 44.0f, y + thumbH * 0.5f - 18.0f, x + w - 10.0f, y + thumbH * 0.5f + 18.0f);
                m_hits.push_back(std::move(nextH));
            }

            HitRegion thumbHit;
            thumbHit.type = HitRegion::ActionType::OpenUrl;
            thumbHit.cardIdx = cardIdx;
            thumbHit.intParam = 100;
            thumbHit.strParam1 = sanitizeUrl(vid.url, "https://www.youtube.com");
            thumbHit.rect = D2D1::RectF(x, y, x + w, y + thumbH);
            m_hits.push_back(std::move(thumbHit));

            float btnY = y + c.height - 44.0f;
            HitRegion watchBtn;
            watchBtn.type = HitRegion::ActionType::OpenUrl;
            watchBtn.cardIdx = cardIdx;
            watchBtn.intParam = 101;
            watchBtn.strParam1 = sanitizeUrl(vid.url, "https://www.youtube.com");
            watchBtn.rect = D2D1::RectF(x + 14.0f, btnY, x + w - 124.0f, btnY + 32.0f);
            m_hits.push_back(std::move(watchBtn));

            HitRegion copyBtn;
            copyBtn.type = HitRegion::ActionType::YouTubeCopyLink;
            copyBtn.cardIdx = cardIdx;
            copyBtn.strParam1 = sanitizeUrl(vid.url, "https://www.youtube.com");
            copyBtn.rect = D2D1::RectF(x + w - 114.0f, btnY, x + w - 14.0f, btnY + 32.0f);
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
// 1. APPLE WEATHER CARD (Feathered Radial Cloud Mist + Bezier Icon + Shadows)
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
    auto roundStroke = makeRoundStroke(ctx);
    D2D1_RECT_F r = D2D1::RectF(x, y, x + w, y + h);
    constexpr float kR = 24.0f;

    // 1:1 Apple Weather palettes matching ChatPill.css themes
    D2D1_COLOR_F cTop = D2D1::ColorF(0.12f, 0.46f, 0.81f, 0.92f);
    D2D1_COLOR_F cBot = D2D1::ColorF(0.24f, 0.64f, 0.92f, 0.88f);
    bool showClouds = true;
    bool darkStormClouds = false;

    if (wt.conditionKey == "sunny") {
        cTop = D2D1::ColorF(0.12f, 0.47f, 0.81f, 0.94f);
        cBot = D2D1::ColorF(0.24f, 0.64f, 0.92f, 0.90f);
        showClouds = false;
    } else if (wt.conditionKey == "cloudy") {
        cTop = D2D1::ColorF(0.08f, 0.28f, 0.47f, 0.94f);
        cBot = D2D1::ColorF(0.12f, 0.36f, 0.61f, 0.90f);
    } else if (wt.conditionKey == "overcast") {
        cTop = D2D1::ColorF(0.26f, 0.33f, 0.39f, 0.94f);
        cBot = D2D1::ColorF(0.36f, 0.43f, 0.50f, 0.90f);
    } else if (wt.conditionKey == "rain") {
        cTop = D2D1::ColorF(0.15f, 0.22f, 0.28f, 0.95f);
        cBot = D2D1::ColorF(0.21f, 0.29f, 0.36f, 0.92f);
        darkStormClouds = true;
    } else if (wt.conditionKey == "thunderstorm" || wt.conditionKey == "thunderstorm-night") {
        cTop = D2D1::ColorF(0.08f, 0.09f, 0.14f, 0.96f);
        cBot = D2D1::ColorF(0.13f, 0.14f, 0.21f, 0.94f);
        darkStormClouds = true;
    } else if (wt.conditionKey == "snow" || wt.conditionKey == "snow-night") {
        cTop = D2D1::ColorF(0.29f, 0.38f, 0.47f, 0.94f);
        cBot = D2D1::ColorF(0.41f, 0.51f, 0.60f, 0.90f);
    } else if (wt.conditionKey == "sandstorm") {
        cTop = D2D1::ColorF(0.54f, 0.32f, 0.11f, 0.94f);
        cBot = D2D1::ColorF(0.70f, 0.45f, 0.17f, 0.90f);
    } else if (wt.conditionKey == "fog" || wt.conditionKey == "fog-night") {
        cTop = D2D1::ColorF(0.30f, 0.35f, 0.40f, 0.94f);
        cBot = D2D1::ColorF(0.40f, 0.45f, 0.51f, 0.90f);
    } else if (wt.conditionKey.find("night") != std::string::npos) {
        cTop = D2D1::ColorF(0.05f, 0.07f, 0.16f, 0.96f);
        cBot = D2D1::ColorF(0.12f, 0.17f, 0.32f, 0.92f);
        if (wt.conditionKey == "clear-night") showClouds = false;
        if (wt.conditionKey == "rain-night") darkStormClouds = true;
    }

    D2D1_GRADIENT_STOP stops[2] = { { 0.0f, cTop }, { 1.0f, cBot } };
    fillRoundedLinearGradient(ctx, r, kR, D2D1::Point2F(x, y), D2D1::Point2F(x + w * 0.15f, y + h), stops, 2);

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

    // Feathered radial-gradient atmospheric cloud mist OR warm solar bloom (zero sharp ovals!)
    if (wt.conditionKey == "sunny") {
        drawRadialGlowEllipse(ctx, x + w * 0.84f, y + 18.0f, 165.0f, 98.0f, D2D1::ColorF(1.0f, 0.92f, 0.62f, 0.28f), D2D1::ColorF(0.95f, 0.88f, 0.72f, 0.09f));
    } else if (showClouds) {
        D2D1_COLOR_F cloudInner = darkStormClouds
            ? D2D1::ColorF(0.04f, 0.06f, 0.10f, 0.42f)
            : (wt.conditionKey == "sandstorm"
                ? D2D1::ColorF(0.98f, 0.78f, 0.50f, 0.24f)
                : D2D1::ColorF(0.92f, 0.96f, 1.0f, wt.isDay ? 0.22f : 0.12f));
        D2D1_COLOR_F cloudMid = D2D1::ColorF(cloudInner.r, cloudInner.g, cloudInner.b, cloudInner.a * 0.45f);

        float d1 = std::sin(t * 0.18f) * 34.0f;
        float d2 = std::cos(t * 0.14f + 1.4f) * 30.0f;
        float d3 = std::sin(t * 0.22f + 2.8f) * 26.0f;
        drawRadialGlowEllipse(ctx, x + w * 0.22f + d1, y + 20.0f, 185.0f, 68.0f, cloudInner, cloudMid);
        drawRadialGlowEllipse(ctx, x + w * 0.78f - d2, y + h - 14.0f, 175.0f, 66.0f, cloudInner, cloudMid);
        drawRadialGlowEllipse(ctx, x + w * 0.48f + d3, y + h * 0.52f, 145.0f, 58.0f, cloudMid, D2D1::ColorF(cloudMid.r, cloudMid.g, cloudMid.b, cloudMid.a * 0.35f));
    }

    // Live 60fps deterministic particle FX
    if (wt.conditionKey.find("rain") != std::string::npos || wt.conditionKey.find("thunderstorm") != std::string::npos) {
        for (int i = 0; i < 38; ++i) {
            float seed = (float)i * 37.7f;
            float speed = 165.0f + std::fmod(seed * 13.0f, 105.0f);
            float py = std::fmod(t * speed + seed * 19.0f, h + 28.0f) - 14.0f;
            float px = std::fmod(seed * 29.0f - py * 0.20f + w * 4.0f, w);
            float alpha = 0.22f + 0.32f * (float)(i % 3) * 0.5f;
            brush->SetColor(D2D1::ColorF(0.86f, 0.94f, 1.0f, alpha));
            ctx->DrawLine(D2D1::Point2F(x + px, y + py), D2D1::Point2F(x + px - 2.0f, y + py + 11.5f), brush, 1.1f, roundStroke.Get());
        }
        if (wt.conditionKey.find("thunderstorm") != std::string::npos) {
            float phase = std::fmod(t, 4.3f);
            if ((phase > 2.80f && phase < 2.88f) || (phase > 2.94f && phase < 3.00f)) {
                brush->SetColor(D2D1::ColorF(0.92f, 0.88f, 1.0f, 0.24f));
                ctx->FillRectangle(r, brush);
            }
        }
    } else if (wt.conditionKey.find("snow") != std::string::npos) {
        for (int i = 0; i < 30; ++i) {
            float seed = (float)i * 53.3f;
            float py = std::fmod(t * (26.0f + std::fmod(seed, 20.0f)) + seed * 11.0f, h + 14.0f) - 7.0f;
            float px = std::fmod(seed * 41.0f, w) + std::sin(t * 1.7f + seed) * 8.0f;
            float rad = 1.4f + (float)(i % 3) * 0.65f;
            brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.45f + 0.35f * (0.5f + 0.5f * std::sin(seed))));
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x + px, y + py), rad, rad), brush);
        }
    } else if (wt.conditionKey == "sandstorm") {
        for (int i = 0; i < 28; ++i) {
            float seed = (float)i * 43.1f;
            float px = std::fmod(t * (190.0f + std::fmod(seed, 90.0f)) + seed * 17.0f, w + 40.0f) - 20.0f;
            float py = std::fmod(seed * 27.0f, h);
            brush->SetColor(D2D1::ColorF(0.99f, 0.86f, 0.54f, 0.36f));
            ctx->DrawLine(D2D1::Point2F(x + px, y + py), D2D1::Point2F(x + px + 16.0f, y + py + 2.2f), brush, 1.05f, roundStroke.Get());
        }
    } else if (wt.conditionKey == "clear-night" || wt.conditionKey == "cloudy-night") {
        for (int i = 0; i < 28; ++i) {
            float seed = (float)i * 67.1f;
            float px = std::fmod(seed * 47.0f, w - 20.0f) + 10.0f;
            float py = std::fmod(seed * 23.0f, h * 0.78f) + 8.0f;
            float tw = 0.25f + 0.65f * (0.5f + 0.5f * std::sin(t * (1.7f + std::fmod(seed, 2.2f)) + seed));
            brush->SetColor(D2D1::ColorF(0.96f, 0.98f, 1.0f, tw));
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x + px, y + py), 1.25f, 1.25f), brush);
        }
    }

    if (clipped) ctx->PopLayer();

    // Soft glass rim + top specular hairline
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.22f));
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(r, kR, kR), brush, 0.95f);

    // Left: Location + Shadowed 52pt Light Temperature
    std::wstring locW = utf8_to_wide(wt.location);
    brush->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.28f));
    drawEllipsizedLine(ctx, res.dwriteFactory, res.titleFormat, brush, locW, D2D1::RectF(x + 22.0f, y + 17.5f, x + w * 0.62f, y + 42.0f));
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.98f));
    drawEllipsizedLine(ctx, res.dwriteFactory, res.titleFormat, brush, locW, D2D1::RectF(x + 22.0f, y + 16.0f, x + w * 0.62f, y + 41.0f));

    char tempBuf[32];
    std::snprintf(tempBuf, sizeof(tempBuf), "%.0f°", std::round(wt.temp));
    std::wstring tempW = utf8_to_wide(tempBuf);
    IDWriteTextFormat* bigFmt = res.heroTempFormat ? res.heroTempFormat : res.metricFormat;
    brush->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.26f));
    ctx->DrawText(tempW.c_str(), (UINT32)tempW.size(), bigFmt, D2D1::RectF(x + 20.0f, y + 46.0f, x + 210.0f, y + h - 4.0f), brush);
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.99f));
    ctx->DrawText(tempW.c_str(), (UINT32)tempW.size(), bigFmt, D2D1::RectF(x + 20.0f, y + 44.0f, x + 210.0f, y + h - 6.0f), brush);

    // Right: Crisp Bezier Weather Icon + Shadowed Condition & H/L
    drawWeatherVectorIcon(ctx, brush, roundStroke.Get(), wt.conditionKey, x + w - 42.0f, y + 38.0f, 1.15f, t);

    std::wstring condW = utf8_to_wide(wt.condition);
    float cw = 0.0f;
    measureTextH(res.dwriteFactory, res.bodyFormat, condW, w * 0.45f, &cw);
    float condLeft = std::max(x + w * 0.48f, x + w - 22.0f - std::min(cw + 4.0f, w * 0.46f));
    brush->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.28f));
    drawEllipsizedLine(ctx, res.dwriteFactory, res.bodyFormat, brush, condW, D2D1::RectF(condLeft, y + h - 50.5f, x + w - 22.0f, y + h - 28.0f));
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.97f));
    drawEllipsizedLine(ctx, res.dwriteFactory, res.bodyFormat, brush, condW, D2D1::RectF(condLeft, y + h - 52.0f, x + w - 22.0f, y + h - 30.0f));

    if (wt.hasHighLow) {
        char hlBuf[48];
        std::snprintf(hlBuf, sizeof(hlBuf), "H:%.0f°  L:%.0f°", std::round(wt.tempHigh), std::round(wt.tempLow));
        std::wstring hlW = utf8_to_wide(hlBuf);
        float hlw = 0.0f;
        measureTextH(res.dwriteFactory, res.captionFormat, hlW, 180.0f, &hlw);
        brush->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.25f));
        ctx->DrawText(hlW.c_str(), (UINT32)hlW.size(), res.captionFormat, D2D1::RectF(x + w - 22.0f - hlw - 2.0f, y + h - 28.5f, x + w - 18.0f, y + h - 9.0f), brush);
        brush->SetColor(D2D1::ColorF(0.96f, 0.98f, 1.0f, 0.90f));
        ctx->DrawText(hlW.c_str(), (UINT32)hlW.size(), res.captionFormat, D2D1::RectF(x + w - 22.0f - hlw - 2.0f, y + h - 30.0f, x + w - 18.0f, y + h - 10.0f), brush);
    }
}

// =============================================================================
// 2. SYSTEM SLIDER CARD (Monochrome Vector Speaker/Sun + Specular Glass Rail)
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
    auto roundStroke = makeRoundStroke(ctx);
    D2D1_RECT_F r = D2D1::RectF(x, y, x + w, y + h);
    drawGlassCardShell(ctx, brush, r, 18.0f);

    bool isBright = (sl.type == "brightness");
    bool isMuted = (!isBright && (sl.muted || sl.level <= 0));
    bool iconHover = isHitHovered(cardIdx, HitRegion::ActionType::SliderMuteToggle);

    // Left Circular Glass Icon Button
    D2D1_RECT_F iconR = D2D1::RectF(x + 14.0f, y + 19.0f, x + 54.0f, y + 59.0f);
    float icx = (iconR.left + iconR.right) * 0.5f;
    float icy = (iconR.top + iconR.bottom) * 0.5f;
    brush->SetColor(isMuted
        ? D2D1::ColorF(0.95f, 0.34f, 0.44f, iconHover ? 0.34f : 0.24f)
        : (isBright ? D2D1::ColorF(1.0f, 0.78f, 0.24f, 0.20f) : D2D1::ColorF(0.28f, 0.68f, 0.98f, iconHover ? 0.30f : 0.20f)));
    ctx->FillRoundedRectangle(D2D1::RoundedRect(iconR, 20.0f, 20.0f), brush);
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, iconHover ? 0.28f : 0.16f));
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(iconR, 20.0f, 20.0f), brush, 0.85f);

    if (isBright) {
        brush->SetColor(D2D1::ColorF(1.0f, 0.90f, 0.52f, 0.98f));
        drawSunVectorIcon(ctx, brush, roundStroke.Get(), icx, icy, 9.2f);
    } else {
        brush->SetColor(isMuted ? D2D1::ColorF(1.0f, 0.68f, 0.74f, 0.98f) : D2D1::ColorF(0.95f, 0.98f, 1.0f, 0.98f));
        drawSpeakerVectorIcon(ctx, brush, roundStroke.Get(), icx, icy, sl.level, isMuted);
    }

    // Label + Crisp Right-Aligned Readout
    std::wstring titleW = isBright ? L"Display Brightness" : L"System Volume";
    brush->SetColor(D2D1::ColorF(0.90f, 0.94f, 1.0f, 0.86f));
    ctx->DrawText(titleW.c_str(), (UINT32)titleW.size(), res.captionFormat, D2D1::RectF(x + 64.0f, y + 15.0f, x + w - 76.0f, y + 34.0f), brush);

    char pctBuf[24];
    if (isMuted) std::snprintf(pctBuf, sizeof(pctBuf), "Muted");
    else std::snprintf(pctBuf, sizeof(pctBuf), "%d%%", sl.level);
    std::wstring pctW = utf8_to_wide(pctBuf);
    float pw = 0.0f;
    measureTextH(res.dwriteFactory, res.bodyFormat, pctW, 80.0f, &pw);
    brush->SetColor(isMuted ? D2D1::ColorF(1.0f, 0.56f, 0.62f, 0.96f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.98f));
    ctx->DrawText(pctW.c_str(), (UINT32)pctW.size(), res.bodyFormat, D2D1::RectF(x + w - 18.0f - pw - 2.0f, y + 13.0f, x + w - 16.0f, y + 34.0f), brush);

    // Inset Frosted Slider Track
    D2D1_RECT_F tr = D2D1::RectF(x + 64.0f, y + 42.0f, x + w - 18.0f, y + 52.0f);
    brush->SetColor(D2D1::ColorF(0.02f, 0.03f, 0.06f, 0.34f));
    ctx->FillRoundedRectangle(D2D1::RoundedRect(tr, 5.0f, 5.0f), brush);
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f));
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(tr, 5.0f, 5.0f), brush, 0.8f);

    float frac = isMuted ? 0.0f : (float)std::clamp(sl.level, 0, 100) / 100.0f;
    float fillRight = tr.left + (tr.right - tr.left) * frac;
    if (fillRight > tr.left + 4.0f) {
        D2D1_RECT_F fr = D2D1::RectF(tr.left, tr.top, fillRight, tr.bottom);
        D2D1_GRADIENT_STOP stops[2] = {
            { 0.0f, isBright ? D2D1::ColorF(0.98f, 0.72f, 0.20f, 0.95f) : D2D1::ColorF(0.20f, 0.62f, 0.98f, 0.95f) },
            { 1.0f, isBright ? D2D1::ColorF(1.00f, 0.92f, 0.54f, 0.99f) : D2D1::ColorF(0.56f, 0.90f, 1.00f, 0.99f) }
        };
        fillRoundedLinearGradient(ctx, fr, 5.0f, D2D1::Point2F(fr.left, fr.top), D2D1::Point2F(fr.right, fr.top), stops, 2);
    }

    // Specular Glass Thumb with accent center pip
    float thumbX = tr.left + (tr.right - tr.left) * frac;
    float thumbY = (tr.top + tr.bottom) * 0.5f;
    bool active = (m_draggingSliderIdx >= 0) || isHitHovered(cardIdx, HitRegion::ActionType::SliderTrack);
    float thumbR = active ? 9.6f : 8.2f;
    brush->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.30f));
    ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(thumbX, thumbY + 1.6f), thumbR + 1.0f, thumbR + 1.0f), brush);
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.99f));
    ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(thumbX, thumbY), thumbR, thumbR), brush);
    brush->SetColor(isBright ? D2D1::ColorF(0.98f, 0.72f, 0.18f, active ? 0.95f : 0.72f)
                             : (isMuted ? D2D1::ColorF(0.95f, 0.36f, 0.44f, 0.85f)
                                        : D2D1::ColorF(0.24f, 0.66f, 0.98f, active ? 0.95f : 0.72f)));
    ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(thumbX, thumbY), active ? 3.2f : 2.5f, active ? 3.2f : 2.5f), brush);
}

// =============================================================================
// 3. LOCATION CARD (Bezier Teardrop Pin + Segmented Vector Map Controls)
// =============================================================================
void NativeCardHost::drawLocationCard(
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
    const auto& loc = c.location;
    auto* brush = res.brush;
    auto roundStroke = makeRoundStroke(ctx);
    D2D1_RECT_F r = D2D1::RectF(x, y, x + w, y + h);
    constexpr float kR = 18.0f;

    // Animated dark shimmer backdrop while OSM tiles stream in
    drawShimmerRect(ctx, r, kR, t, D2D1::ColorF(0.08f, 0.12f, 0.18f, 0.90f));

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

    // Subtle radar grid while tiles load
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.05f));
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
                if (drawX + kTileSize < x || drawX > x + w || drawY + kTileSize < y || drawY > y + h) continue;

                char urlBuf[128];
                std::snprintf(urlBuf, sizeof(urlBuf), "https://tile.openstreetmap.org/%d/%d/%d.png", z, tx, ty);
                if (ID2D1Bitmap* tile = res.imageCache->getOrRequest(urlBuf, ctx)) {
                    ctx->DrawBitmap(tile, D2D1::RectF(drawX, drawY, drawX + kTileSize, drawY + kTileSize), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                }
            }
        }
    }

    // Subtle top/bottom vignette to seat daylight tiles smoothly into the smoked glass HUD
    D2D1_GRADIENT_STOP mapVig[3] = {
        { 0.0f, D2D1::ColorF(0.03f, 0.05f, 0.09f, 0.26f) },
        { 0.28f, D2D1::ColorF(0.03f, 0.05f, 0.09f, 0.00f) },
        { 1.0f, D2D1::ColorF(0.03f, 0.05f, 0.09f, 0.22f) }
    };
    fillRoundedLinearGradient(ctx, r, kR, D2D1::Point2F(x, y), D2D1::Point2F(x, y + h), mapVig, 3);

    // Smooth Bezier Teardrop Pin
    drawTeardropPin(ctx, brush, centerX, centerY, 1.0f);

    if (clipped) ctx->PopLayer();

    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.26f));
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(r, kR, kR), brush, 0.95f);

    // Top-left Frosted Location Pill with vector mini-pin & external arrow (zero emoji!)
    bool pillHov = isHitHovered(cardIdx, HitRegion::ActionType::OpenUrl);
    D2D1_RECT_F pillR = D2D1::RectF(x + 12.0f, y + 12.0f, x + std::min(w - 24.0f, 268.0f), y + 42.0f);
    brush->SetColor(D2D1::ColorF(0.06f, 0.08f, 0.14f, pillHov ? 0.88f : 0.78f));
    ctx->FillRoundedRectangle(D2D1::RoundedRect(pillR, 15.0f, 15.0f), brush);
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, pillHov ? 0.36f : 0.20f));
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(pillR, 15.0f, 15.0f), brush, 0.85f);

    drawTeardropPin(ctx, brush, pillR.left + 16.0f, pillR.top + 22.0f, 0.45f);
    brush->SetColor(D2D1::ColorF(0.98f, 0.99f, 1.0f, 0.96f));
    drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(loc.title), D2D1::RectF(pillR.left + 27.0f, pillR.top + 6.5f, pillR.right - 24.0f, pillR.bottom));
    brush->SetColor(D2D1::ColorF(0.84f, 0.90f, 0.98f, 0.85f));
    drawExternalLinkIcon(ctx, brush, roundStroke.Get(), pillR.right - 14.0f, pillR.top + 15.0f, 8.5f);

    // Bottom-right Apple Segmented Zoom Control (+ / -) + Circular Recenter Button
    float bx = x + w - 42.0f;
    float by = y + h - 104.0f;
    D2D1_RECT_F zoomStack = D2D1::RectF(bx, by, bx + 30.0f, by + 56.0f);
    brush->SetColor(D2D1::ColorF(0.06f, 0.08f, 0.14f, 0.78f));
    ctx->FillRoundedRectangle(D2D1::RoundedRect(zoomStack, 10.0f, 10.0f), brush);
    if (isHitHovered(cardIdx, HitRegion::ActionType::MapZoomIn)) {
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bx, by, bx + 30.0f, by + 28.0f), 10.0f, 10.0f), brush);
    } else if (isHitHovered(cardIdx, HitRegion::ActionType::MapZoomOut)) {
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bx, by + 28.0f, bx + 30.0f, by + 56.0f), 10.0f, 10.0f), brush);
    }
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.18f));
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(zoomStack, 10.0f, 10.0f), brush, 0.85f);
    ctx->DrawLine(D2D1::Point2F(bx + 5.0f, by + 28.0f), D2D1::Point2F(bx + 25.0f, by + 28.0f), brush, 0.8f);

    // Crisp vector '+' and '-'
    brush->SetColor(D2D1::ColorF(0.98f, 0.99f, 1.0f, 0.96f));
    float cxB = bx + 15.0f;
    ctx->DrawLine(D2D1::Point2F(cxB - 4.5f, by + 14.0f), D2D1::Point2F(cxB + 4.5f, by + 14.0f), brush, 1.8f, roundStroke.Get());
    ctx->DrawLine(D2D1::Point2F(cxB, by + 9.5f), D2D1::Point2F(cxB, by + 18.5f), brush, 1.8f, roundStroke.Get());
    ctx->DrawLine(D2D1::Point2F(cxB - 4.5f, by + 42.0f), D2D1::Point2F(cxB + 4.5f, by + 42.0f), brush, 1.8f, roundStroke.Get());

    // Recenter Crosshair Button
    bool recHov = isHitHovered(cardIdx, HitRegion::ActionType::MapRecenter);
    D2D1_RECT_F recR = D2D1::RectF(bx, by + 64.0f, bx + 30.0f, by + 92.0f);
    brush->SetColor(D2D1::ColorF(0.06f, 0.08f, 0.14f, recHov ? 0.90f : 0.78f));
    ctx->FillRoundedRectangle(D2D1::RoundedRect(recR, 10.0f, 10.0f), brush);
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, recHov ? 0.34f : 0.18f));
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(recR, 10.0f, 10.0f), brush, 0.85f);
    float rcy = by + 78.0f;
    brush->SetColor(D2D1::ColorF(0.98f, 0.99f, 1.0f, 0.96f));
    ctx->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cxB, rcy), 4.8f, 4.8f), brush, 1.5f);
    ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cxB, rcy), 1.6f, 1.6f), brush);
    ctx->DrawLine(D2D1::Point2F(cxB, rcy - 7.4f), D2D1::Point2F(cxB, rcy - 4.8f), brush, 1.5f, roundStroke.Get());
    ctx->DrawLine(D2D1::Point2F(cxB, rcy + 4.8f), D2D1::Point2F(cxB, rcy + 7.4f), brush, 1.5f, roundStroke.Get());
    ctx->DrawLine(D2D1::Point2F(cxB - 7.4f, rcy), D2D1::Point2F(cxB - 4.8f, rcy), brush, 1.5f, roundStroke.Get());
    ctx->DrawLine(D2D1::Point2F(cxB + 4.8f, rcy), D2D1::Point2F(cxB + 7.4f, rcy), brush, 1.5f, roundStroke.Get());
}

// =============================================================================
// 4. GOOGLE CALENDAR CARD (Calm Unified Pill Timeline + Bold Left Start/End Times)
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
    auto roundStroke = makeRoundStroke(ctx);
    D2D1_RECT_F r = D2D1::RectF(x, y, x + w, y + h);
    drawGlassCardShell(ctx, brush, r, 18.0f);

    float textLeft = x + 16.0f;
    if (res.iconCache) {
        if (ID2D1Bitmap* ico = res.iconCache->resolveConnectorIcon("", "google_calendar")) {
            ctx->DrawBitmap(ico, D2D1::RectF(x + 14.0f, y + 12.0f, x + 34.0f, y + 32.0f));
            textLeft = x + 42.0f;
        }
    }

    D2D1_COLOR_F accentCol = D2D1::ColorF(0.34f, 0.72f, 1.0f, 0.98f);
    bool showCheck = false;
    bool isStatusMode = (cal.mode == "created" || cal.mode == "updated" || cal.mode == "deleted" || cal.mode == "availability");
    std::string statusHeader;
    if (cal.mode == "created") { statusHeader = "Event Scheduled"; accentCol = D2D1::ColorF(0.24f, 0.86f, 0.56f, 0.98f); showCheck = true; }
    else if (cal.mode == "updated") { statusHeader = "Event Updated"; accentCol = D2D1::ColorF(0.98f, 0.74f, 0.24f, 0.98f); }
    else if (cal.mode == "deleted") { statusHeader = "Event Cancelled"; accentCol = D2D1::ColorF(0.98f, 0.42f, 0.48f, 0.98f); }
    else if (cal.mode == "availability") {
        statusHeader = cal.isFree ? "Available · Free Slot" : "Schedule Conflict";
        accentCol = cal.isFree ? D2D1::ColorF(0.24f, 0.86f, 0.56f, 0.98f) : D2D1::ColorF(0.98f, 0.42f, 0.48f, 0.98f);
        showCheck = cal.isFree;
    }

    if (isStatusMode) {
        if (showCheck) {
            brush->SetColor(D2D1::ColorF(accentCol.r, accentCol.g, accentCol.b, 0.22f));
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(textLeft + 8.0f, y + 22.0f), 8.5f, 8.5f), brush);
            brush->SetColor(accentCol);
            drawCheckIcon(ctx, brush, roundStroke.Get(), textLeft + 8.0f, y + 22.0f, 8.5f, 1.7f);
            textLeft += 22.0f;
        }
        brush->SetColor(accentCol);
        drawEllipsizedLine(ctx, res.dwriteFactory, res.bodyFormat, brush, utf8_to_wide(statusHeader), D2D1::RectF(textLeft, y + 12.0f, x + w - 122.0f, y + 34.0f));
    } else {
        // Agenda / Search: "Calendar" in crisp white + actual date checked beside it (e.g. "Saturday 26th, December")
        std::wstring calWord = L"Calendar";
        float calW = 0.0f;
        measureTextH(res.dwriteFactory, res.bodyFormat, calWord, 120.0f, &calW);
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.98f));
        drawEllipsizedLine(ctx, res.dwriteFactory, res.bodyFormat, brush, calWord, D2D1::RectF(textLeft, y + 12.0f, textLeft + calW + 4.0f, y + 34.0f));

        std::string dateLabel = formatCalendarHeaderDate(cal.label);
        if (!dateLabel.empty()) {
            brush->SetColor(D2D1::ColorF(0.80f, 0.86f, 0.95f, 0.72f));
            drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(dateLabel), D2D1::RectF(textLeft + calW + 8.0f, y + 14.0f, x + w - 122.0f, y + 34.0f));
        }
    }

    // Top-right Open Calendar pill (optically centered + vector arrow)
    bool openHov = isHitHovered(cardIdx, HitRegion::ActionType::OpenUrl, 0, "https://calendar.google.com");
    D2D1_RECT_F openR = D2D1::RectF(x + w - 114.0f, y + 10.0f, x + w - 12.0f, y + 35.0f);
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, openHov ? 0.16f : 0.08f));
    ctx->FillRoundedRectangle(D2D1::RoundedRect(openR, 12.5f, 12.5f), brush);
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, openHov ? 0.26f : 0.12f));
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(openR, 12.5f, 12.5f), brush, 0.8f);
    brush->SetColor(D2D1::ColorF(0.94f, 0.97f, 1.0f, 0.92f));
    drawCenteredText(ctx, res.dwriteFactory, res.captionFormat, brush, L"Calendar", openR, -6.0f);
    drawExternalLinkIcon(ctx, brush, roundStroke.Get(), openR.right - 16.0f, (openR.top + openR.bottom) * 0.5f, 8.0f);

    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.10f));
    ctx->DrawLine(D2D1::Point2F(x + 14.0f, y + 44.0f), D2D1::Point2F(x + w - 14.0f, y + 44.0f), brush, 0.85f);

    auto drawBoldTimeColumn = [&](const std::string& rawTime, bool isAllDay, float colLeft, float rowTop, float rowH) {
        auto [startStr, endStr] = splitTimeRange(rawTime, isAllDay);
        float colRight = colLeft + 76.0f;
        if (!endStr.empty()) {
            brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.99f));
            drawEllipsizedLine(ctx, res.dwriteFactory, res.bodyFormat, brush, utf8_to_wide(startStr), D2D1::RectF(colLeft, rowTop + 20.0f, colRight, rowTop + 42.0f));
            brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.80f));
            drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(endStr), D2D1::RectF(colLeft, rowTop + 44.0f, colRight, rowTop + 64.0f));
        } else {
            brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.98f));
            drawEllipsizedLine(ctx, res.dwriteFactory, res.bodyFormat, brush, utf8_to_wide(startStr), D2D1::RectF(colLeft, rowTop + (rowH - 20.0f) * 0.5f, colRight, rowTop + rowH - 10.0f));
        }
    };

    if (cal.mode == "created" || cal.mode == "updated" || cal.mode == "deleted") {
        const auto& ev = cal.hasSingleEvent ? cal.singleEvent : (!cal.events.empty() ? cal.events[0] : CalendarEventItem{});
        D2D1_RECT_F box = D2D1::RectF(x + 14.0f, y + 54.0f, x + w - 14.0f, y + 138.0f);
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.06f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(box, 14.0f, 14.0f), brush);
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.09f));
        ctx->DrawRoundedRectangle(D2D1::RoundedRect(box, 14.0f, 14.0f), brush, 0.85f);

        // Bold white Start / End time on the left (consistent with Agenda)
        std::string timeSrc = (cal.mode == "updated" && !cal.newTime.empty()) ? cal.newTime : ev.time;
        drawBoldTimeColumn(timeSrc, ev.isAllDay, box.left + 16.0f, box.top, 84.0f);

        // Vertical timeline accent bar
        brush->SetColor(accentCol);
        ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(box.left + 98.0f, box.top + 20.0f, box.left + 101.5f, box.bottom - 20.0f), 1.8f, 1.8f), brush);

        // Title + relevant info underneath
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.99f));
        drawEllipsizedLine(ctx, res.dwriteFactory, res.titleFormat, brush, utf8_to_wide(ev.summary), D2D1::RectF(box.left + 114.0f, box.top + 18.0f, box.right - 14.0f, box.top + 43.0f));

        std::string details = formatCalendarHeaderDate(ev.date);
        if (cal.mode == "updated" && !cal.oldTime.empty()) {
            details += (details.empty() ? "" : " · ") + std::string("Was ") + cal.oldTime;
        } else if (!ev.location.empty()) {
            details += (details.empty() ? "" : " · ") + ev.location;
        } else if (!ev.meetLink.empty()) {
            details += (details.empty() ? "" : " · ") + std::string("Google Meet");
        }
        brush->SetColor(D2D1::ColorF(0.84f, 0.90f, 0.98f, 0.76f));
        drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(details), D2D1::RectF(box.left + 114.0f, box.top + 46.0f, box.right - 14.0f, box.bottom - 14.0f));

        if (!ev.meetLink.empty()) {
            D2D1_RECT_F mb = D2D1::RectF(x + 14.0f, y + h - 46.0f, x + 154.0f, y + h - 14.0f);
            brush->SetColor(D2D1::ColorF(0.18f, 0.74f, 0.50f, 0.28f));
            ctx->FillRoundedRectangle(D2D1::RoundedRect(mb, 10.0f, 10.0f), brush);
            brush->SetColor(D2D1::ColorF(0.56f, 0.96f, 0.78f, 0.98f));
            drawVideoCamIcon(ctx, brush, mb.left + 26.0f, (mb.top + mb.bottom) * 0.5f, 12.0f);
            drawCenteredText(ctx, res.dwriteFactory, res.captionFormat, brush, L"Join Meet", mb, 10.0f);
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
            brush->SetColor(D2D1::ColorF(0.96f, 0.34f, 0.44f, 0.78f));
            ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cr.left, cr.top + 8.0f, cr.left + 3.0f, cr.bottom - 8.0f), 1.5f, 1.5f), brush);
            brush->SetColor(D2D1::ColorF(1.0f, 0.86f, 0.90f, 0.96f));
            drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(cal.conflicts[i].summary + " · " + cal.conflicts[i].time), D2D1::RectF(cr.left + 12.0f, cr.top + 10.0f, cr.right - 12.0f, cr.bottom));
            curY += 44.0f;
        }
        if (!cal.isFree && !cal.suggestedSlot.empty()) {
            bool bhov = isHitHovered(cardIdx, HitRegion::ActionType::SendCommand);
            D2D1_RECT_F bb = D2D1::RectF(x + 14.0f, y + h - 44.0f, x + w - 14.0f, y + h - 12.0f);
            brush->SetColor(D2D1::ColorF(0.24f, 0.72f, 0.98f, bhov ? 0.34f : 0.22f));
            ctx->FillRoundedRectangle(D2D1::RoundedRect(bb, 10.0f, 10.0f), brush);
            brush->SetColor(D2D1::ColorF(0.76f, 0.93f, 1.0f, 0.98f));
            drawCenteredText(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide("Book suggested: " + cal.suggestedSlot), bb);
        }
        return;
    }

    if (cal.events.empty()) {
        brush->SetColor(D2D1::ColorF(0.84f, 0.89f, 0.96f, 0.68f));
        ctx->DrawText(L"No scheduled events for this period.", 36, res.bodyFormat, D2D1::RectF(x + 16.0f, y + 60.0f, x + w - 16.0f, y + 88.0f), brush);
        return;
    }

    static const D2D1_COLOR_F kEventAccents[] = {
        D2D1::ColorF(0.28f, 0.68f, 0.98f, 0.95f),
        D2D1::ColorF(0.24f, 0.84f, 0.56f, 0.95f),
        D2D1::ColorF(0.74f, 0.50f, 0.98f, 0.95f),
        D2D1::ColorF(0.98f, 0.70f, 0.24f, 0.95f),
    };

    // Single unified glass pill containing all events separated by clean hairlines
    size_t shown = std::min<size_t>(cal.events.size(), 6);
    float listTop = y + 54.0f;
    float listH = (float)shown * 84.0f;
    D2D1_RECT_F listPill = D2D1::RectF(x + 14.0f, listTop, x + w - 14.0f, listTop + listH);
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.055f));
    ctx->FillRoundedRectangle(D2D1::RoundedRect(listPill, 14.0f, 14.0f), brush);

    ComPtr<ID2D1Factory> fac;
    ctx->GetFactory(&fac);
    ComPtr<ID2D1RoundedRectangleGeometry> listClip;
    bool listClipped = false;
    if (fac && SUCCEEDED(fac->CreateRoundedRectangleGeometry(D2D1::RoundedRect(listPill, 14.0f, 14.0f), &listClip))) {
        D2D1_LAYER_PARAMETERS1 lp = D2D1::LayerParameters1(
            listPill, listClip.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), 1.0f, nullptr, D2D1_LAYER_OPTIONS1_NONE
        );
        ctx->PushLayer(lp, nullptr);
        listClipped = true;
    }

    float curY = listTop;
    for (size_t i = 0; i < shown; ++i) {
        const auto& ev = cal.events[i];
        bool hov = isHitHovered(cardIdx, HitRegion::ActionType::OpenUrl, (int)i);
        D2D1_RECT_F rowR = D2D1::RectF(listPill.left, curY, listPill.right, curY + 84.0f);

        if (hov) {
            brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.06f));
            ctx->FillRectangle(rowR, brush);
        }
        if (i > 0) {
            brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.08f));
            ctx->DrawLine(D2D1::Point2F(listPill.left + 14.0f, curY), D2D1::Point2F(listPill.right - 14.0f, curY), brush, 0.85f);
        }

        // Bold white Start & End times on the left
        drawBoldTimeColumn(ev.time, ev.isAllDay, rowR.left + 16.0f, curY, 84.0f);

        // Colored vertical timeline bar
        D2D1_COLOR_F barCol = kEventAccents[i % 4];
        brush->SetColor(barCol);
        ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(rowR.left + 98.0f, curY + 20.0f, rowR.left + 101.5f, curY + 64.0f), 1.8f, 1.8f), brush);

        float rightLimit = ev.meetLink.empty() ? (rowR.right - 14.0f) : (rowR.right - 96.0f);
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.99f));
        drawEllipsizedLine(ctx, res.dwriteFactory, res.bodyFormat, brush, utf8_to_wide(ev.summary), D2D1::RectF(rowR.left + 114.0f, curY + 20.0f, rightLimit, curY + 42.0f));

        // Relevant info underneath the event name (location, duration, or Meet label)
        std::string info;
        if (!ev.location.empty()) info = ev.location;
        else if (!ev.meetLink.empty()) info = "Google Meet";
        if (!ev.duration.empty()) info += (info.empty() ? "" : " · ") + ev.duration;
        if (info.empty() && !ev.date.empty()) info = ev.date;

        if (!info.empty()) {
            brush->SetColor(D2D1::ColorF(0.82f, 0.87f, 0.95f, 0.72f));
            drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(info), D2D1::RectF(rowR.left + 114.0f, curY + 44.0f, rightLimit, curY + 66.0f));
        }

        if (!ev.meetLink.empty()) {
            bool mh = isHitHovered(cardIdx, HitRegion::ActionType::OpenUrl, 100 + (int)i);
            D2D1_RECT_F mb = D2D1::RectF(rowR.right - 88.0f, curY + 27.0f, rowR.right - 14.0f, curY + 57.0f);
            brush->SetColor(D2D1::ColorF(0.18f, 0.74f, 0.50f, mh ? 0.40f : 0.26f));
            ctx->FillRoundedRectangle(D2D1::RoundedRect(mb, 9.0f, 9.0f), brush);
            brush->SetColor(D2D1::ColorF(0.58f, 0.98f, 0.78f, 0.98f));
            drawVideoCamIcon(ctx, brush, mb.left + 16.0f, (mb.top + mb.bottom) * 0.5f, 10.5f);
            drawCenteredText(ctx, res.dwriteFactory, res.captionFormat, brush, L"Meet", mb, 8.0f);
        }
        curY += 84.0f;
    }

    if (listClipped) ctx->PopLayer();

    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.085f));
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(listPill, 14.0f, 14.0f), brush, 0.85f);
}

// =============================================================================
// 5. GMAIL CARD (Spacious 2x Inbox Rows + Borderless Editorial Read Summary)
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
    auto roundStroke = makeRoundStroke(ctx);
    D2D1_RECT_F r = D2D1::RectF(x, y, x + w, y + h);
    drawGlassCardShell(ctx, brush, r, 18.0f);

    float textLeft = x + 16.0f;
    if (res.iconCache) {
        if (ID2D1Bitmap* ico = res.iconCache->resolveConnectorIcon("", "gmail")) {
            ctx->DrawBitmap(ico, D2D1::RectF(x + 14.0f, y + 12.0f, x + 34.0f, y + 32.0f));
            textLeft = x + 42.0f;
        }
    }

    std::string title = (gm.mode == "read") ? "Gmail · Summary"
        : (gm.mode == "search" ? ("Gmail · " + std::to_string(gm.count) + " match" + (gm.count == 1 ? "" : "es"))
                               : ("Gmail · " + std::to_string(gm.count) + " unread"));
    brush->SetColor(D2D1::ColorF(0.98f, 0.99f, 1.0f, 0.96f));
    drawEllipsizedLine(ctx, res.dwriteFactory, res.bodyFormat, brush, utf8_to_wide(title), D2D1::RectF(textLeft, y + 12.0f, x + w - 126.0f, y + 34.0f));

    bool openHov = isHitHovered(cardIdx, HitRegion::ActionType::OpenUrl);
    D2D1_RECT_F openR = D2D1::RectF(x + w - 118.0f, y + 10.0f, x + w - 12.0f, y + 35.0f);
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, openHov ? 0.16f : 0.08f));
    ctx->FillRoundedRectangle(D2D1::RoundedRect(openR, 12.5f, 12.5f), brush);
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, openHov ? 0.26f : 0.12f));
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(openR, 12.5f, 12.5f), brush, 0.8f);
    brush->SetColor(D2D1::ColorF(0.95f, 0.97f, 1.0f, 0.92f));
    drawCenteredText(ctx, res.dwriteFactory, res.captionFormat, brush, L"Open Gmail", openR, -6.0f);
    drawExternalLinkIcon(ctx, brush, roundStroke.Get(), openR.right - 14.0f, (openR.top + openR.bottom) * 0.5f, 7.8f);

    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.10f));
    ctx->DrawLine(D2D1::Point2F(x + 14.0f, y + 44.0f), D2D1::Point2F(x + w - 14.0f, y + 44.0f), brush, 0.85f);

    if (gm.mode == "read") {
        // Borderless editorial layout directly on the main Gmail glass surface
        auto [avBg, avFg] = pickAvatarPalette(gm.sender);
        D2D1_RECT_F av = D2D1::RectF(x + 18.0f, y + 58.0f, x + 58.0f, y + 98.0f);
        brush->SetColor(avBg);
        ctx->FillRoundedRectangle(D2D1::RoundedRect(av, 20.0f, 20.0f), brush);
        brush->SetColor(D2D1::ColorF(avFg.r, avFg.g, avFg.b, 0.35f));
        ctx->DrawRoundedRectangle(D2D1::RoundedRect(av, 20.0f, 20.0f), brush, 0.85f);
        std::wstring iniW = utf8_to_wide(gm.avatar.empty() ? makeInitials(gm.sender) : gm.avatar.substr(0, 2));
        brush->SetColor(avFg);
        drawCenteredText(ctx, res.dwriteFactory, res.captionFormat, brush, iniW, av);

        std::wstring dateW = utf8_to_wide(gm.date);
        float dw = 0.0f;
        measureTextH(res.dwriteFactory, res.captionFormat, dateW, 130.0f, &dw);
        float dateLeft = x + w - 18.0f - std::min(dw + 4.0f, 130.0f);

        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.99f));
        drawEllipsizedLine(ctx, res.dwriteFactory, res.bodyFormat, brush, utf8_to_wide(gm.sender), D2D1::RectF(x + 70.0f, y + 58.0f, dateLeft - 10.0f, y + 79.0f));
        brush->SetColor(D2D1::ColorF(0.80f, 0.85f, 0.94f, 0.66f));
        drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(gm.email), D2D1::RectF(x + 70.0f, y + 79.0f, x + w - 18.0f, y + 98.0f));
        drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, dateW, D2D1::RectF(dateLeft, y + 60.0f, x + w - 18.0f, y + 78.0f));

        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.99f));
        drawEllipsizedLine(ctx, res.dwriteFactory, res.titleFormat, brush, utf8_to_wide(gm.subject), D2D1::RectF(x + 18.0f, y + 112.0f, x + w - 18.0f, y + 138.0f));

        // Clean borderless summary text (no inner box!)
        std::wstring sumW = utf8_to_wide(gm.summary);
        brush->SetColor(D2D1::ColorF(0.91f, 0.94f, 0.99f, 0.88f));
        drawWrappedEllipsized(ctx, res.dwriteFactory, res.bodyFormat, brush, sumW, D2D1::RectF(x + 18.0f, y + 144.0f, x + w - 18.0f, y + h - 56.0f));

        // Action buttons with vector Reply & Archive icons
        float btnY = y + h - 46.0f;
        float btnW = (w - 46.0f) * 0.5f;
        bool repHov = isHitHovered(cardIdx, HitRegion::ActionType::SendCommand, 1);
        D2D1_RECT_F repR = D2D1::RectF(x + 18.0f, btnY, x + 18.0f + btnW, btnY + 34.0f);
        brush->SetColor(D2D1::ColorF(0.28f, 0.68f, 0.98f, repHov ? 0.34f : 0.22f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(repR, 11.0f, 11.0f), brush);
        brush->SetColor(D2D1::ColorF(0.76f, 0.93f, 1.0f, 0.98f));
        drawReplyIcon(ctx, brush, roundStroke.Get(), (repR.left + repR.right) * 0.5f - 44.0f, (repR.top + repR.bottom) * 0.5f, 11.0f);
        drawCenteredText(ctx, res.dwriteFactory, res.captionFormat, brush, L"Draft Reply", repR, 8.0f);

        bool arcHov = isHitHovered(cardIdx, HitRegion::ActionType::SendCommand, 2);
        D2D1_RECT_F arcR = D2D1::RectF(x + 28.0f + btnW, btnY, x + w - 18.0f, btnY + 34.0f);
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, arcHov ? 0.16f : 0.08f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(arcR, 11.0f, 11.0f), brush);
        brush->SetColor(D2D1::ColorF(0.92f, 0.95f, 1.0f, 0.92f));
        drawArchiveIcon(ctx, brush, roundStroke.Get(), (arcR.left + arcR.right) * 0.5f - 32.0f, (arcR.top + arcR.bottom) * 0.5f, 11.0f);
        drawCenteredText(ctx, res.dwriteFactory, res.captionFormat, brush, L"Archive", arcR, 8.0f);
        return;
    }

    if (gm.emails.empty()) {
        brush->SetColor(D2D1::ColorF(0.84f, 0.89f, 0.96f, 0.68f));
        ctx->DrawText(L"Inbox clear — no emails found.", 30, res.bodyFormat, D2D1::RectF(x + 16.0f, y + 60.0f, x + w - 16.0f, y + 88.0f), brush);
        return;
    }

    // Airy 2x-height Unread / Search rows with 40px avatars & 2-line preview snippets
    float curY = y + 54.0f;
    size_t shown = std::min<size_t>(gm.emails.size(), 5);
    for (size_t i = 0; i < shown; ++i) {
        const auto& em = gm.emails[i];
        bool hov = isHitHovered(cardIdx, HitRegion::ActionType::SendCommand, (int)i);
        D2D1_RECT_F rowR = D2D1::RectF(x + 14.0f, curY, x + w - 14.0f, curY + 114.0f);
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, hov ? 0.11f : 0.055f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(rowR, 14.0f, 14.0f), brush);
        if (hov) {
            brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.16f));
            ctx->DrawRoundedRectangle(D2D1::RoundedRect(rowR, 14.0f, 14.0f), brush, 0.8f);
        }

        // Sender-hashed glass avatar circle (40x40) with mathematically centered initials
        auto [avBg, avFg] = pickAvatarPalette(em.sender);
        D2D1_RECT_F av = D2D1::RectF(rowR.left + 16.0f, rowR.top + 16.0f, rowR.left + 56.0f, rowR.top + 56.0f);
        brush->SetColor(avBg);
        ctx->FillRoundedRectangle(D2D1::RoundedRect(av, 20.0f, 20.0f), brush);
        brush->SetColor(D2D1::ColorF(avFg.r, avFg.g, avFg.b, 0.30f));
        ctx->DrawRoundedRectangle(D2D1::RoundedRect(av, 20.0f, 20.0f), brush, 0.8f);
        brush->SetColor(avFg);
        drawCenteredText(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(makeInitials(em.sender)), av);

        if (em.unread) {
            drawRadialGlowEllipse(ctx, rowR.left + 7.5f, rowR.top + 26.0f, 5.8f, 5.8f, D2D1::ColorF(0.32f, 0.74f, 1.0f, 0.45f), D2D1::ColorF(0.32f, 0.74f, 1.0f, 0.10f));
            brush->SetColor(D2D1::ColorF(0.36f, 0.78f, 1.0f, 0.98f));
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(rowR.left + 7.5f, rowR.top + 26.0f), 2.8f, 2.8f), brush);
        }

        // Tier 1: Sender + right-aligned timestamp
        std::wstring timeW = utf8_to_wide(em.time);
        float tw = 0.0f;
        measureTextH(res.dwriteFactory, res.captionFormat, timeW, 96.0f, &tw);
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.99f));
        drawEllipsizedLine(ctx, res.dwriteFactory, res.bodyFormat, brush, utf8_to_wide(em.sender), D2D1::RectF(av.right + 13.0f, rowR.top + 14.0f, rowR.right - tw - 22.0f, rowR.top + 35.0f));
        brush->SetColor(D2D1::ColorF(0.76f, 0.82f, 0.92f, 0.68f));
        drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, timeW, D2D1::RectF(rowR.right - tw - 16.0f, rowR.top + 16.0f, rowR.right - 12.0f, rowR.top + 34.0f));

        // Tier 2: Crisp Subject
        brush->SetColor(D2D1::ColorF(0.94f, 0.96f, 1.0f, 0.92f));
        drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(em.subject), D2D1::RectF(av.right + 13.0f, rowR.top + 38.0f, rowR.right - 16.0f, rowR.top + 56.0f));

        // Tier 3: Readable 2-line Snippet
        if (!em.snippet.empty()) {
            brush->SetColor(D2D1::ColorF(0.78f, 0.84f, 0.94f, 0.64f));
            drawWrappedEllipsized(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(em.snippet), D2D1::RectF(av.right + 13.0f, rowR.top + 60.0f, rowR.right - 16.0f, rowR.bottom - 12.0f));
        }
        curY += 122.0f;
    }
}

// =============================================================================
// 6. SPOTIFY CARDS (Tracks Opt A, Albums Opt A, Playlists Opt A, Library Opt B)
// =============================================================================
namespace {

void drawSpotifyGlyph(ID2D1DeviceContext* ctx, const CardRenderResources& res, float x, float y, float sz) {
    if (res.iconCache) {
        if (ID2D1Bitmap* ico = res.iconCache->resolveConnectorIcon("", "spotify")) {
            ctx->DrawBitmap(ico, D2D1::RectF(x, y, x + sz, y + sz));
            return;
        }
    }
    res.brush->SetColor(D2D1::ColorF(0.118f, 0.843f, 0.376f, 0.98f));
    ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x + sz * 0.5f, y + sz * 0.5f), sz * 0.48f, sz * 0.48f), res.brush);
}

void drawSpotifyPauseBars(ID2D1DeviceContext* ctx, ID2D1SolidColorBrush* brush, float cx, float cy, float barW, float barH, float gap) {
    float halfH = barH * 0.5f;
    float leftX = cx - gap * 0.5f - barW;
    float rightX = cx + gap * 0.5f;
    ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(leftX, cy - halfH, leftX + barW, cy + halfH), barW * 0.5f, barW * 0.5f), brush);
    ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(rightX, cy - halfH, rightX + barW, cy + halfH), barW * 0.5f, barW * 0.5f), brush);
}

void drawSpotifyEqualizerBars(ID2D1DeviceContext* ctx, ID2D1SolidColorBrush* brush, float cx, float cy, float t) {
    brush->SetColor(D2D1::ColorF(0.118f, 0.843f, 0.376f, 0.98f));
    for (int b = 0; b < 3; ++b) {
        float bh = 4.5f + 9.5f * (0.5f + 0.5f * std::sin(t * 8.5f + (float)b * 2.1f));
        float bx = cx - 6.0f + (float)b * 5.0f;
        ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bx, cy + 7.0f - bh, bx + 2.6f, cy + 7.0f), 1.3f, 1.3f), brush);
    }
}

void drawSpotifyArtwork(
    ID2D1DeviceContext* ctx,
    const CardRenderResources& res,
    const std::string& imgUrl,
    const D2D1_RECT_F& tr,
    float rad,
    float t,
    bool showShadow,
    bool showHoverPlay
) {
    auto* brush = res.brush;
    if (showShadow) {
        D2D1_RECT_F sh = D2D1::RectF(tr.left - 1.0f, tr.top + 4.0f, tr.right + 1.0f, tr.bottom + 6.0f);
        brush->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.34f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(sh, rad + 1.0f, rad + 1.0f), brush);
    }

    ID2D1Bitmap* bmp = (res.imageCache && !imgUrl.empty()) ? res.imageCache->getOrRequest(imgUrl, ctx) : nullptr;
    if (bmp) {
        drawBitmapCoverRounded(ctx, bmp, tr, rad);
    } else {
        drawShimmerRect(ctx, tr, rad, t, D2D1::ColorF(0.09f, 0.24f, 0.17f, 0.62f));
        brush->SetColor(D2D1::ColorF(0.62f, 0.96f, 0.72f, 0.62f));
        drawCenteredText(ctx, res.dwriteFactory, res.titleFormat, brush, L"\u266A", tr);
    }

    if (showHoverPlay) {
        brush->SetColor(D2D1::ColorF(0.02f, 0.04f, 0.06f, 0.48f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(tr, rad, rad), brush);
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.96f));
        drawPlayTriangle(ctx, brush, (tr.left + tr.right) * 0.5f + 1.0f, (tr.top + tr.bottom) * 0.5f, (tr.right - tr.left) * 0.32f);
    }

    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.13f));
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(tr, rad, rad), brush, 0.85f);
}

void drawSpotifyExplicitSubtitle(
    ID2D1DeviceContext* ctx,
    const CardRenderResources& res,
    bool isExplicit,
    const std::string& subText,
    const D2D1_RECT_F& rect,
    D2D1_COLOR_F textCol
) {
    auto* brush = res.brush;
    float left = rect.left;
    if (isExplicit) {
        D2D1_RECT_F eb = D2D1::RectF(left, rect.top + 1.5f, left + 14.0f, rect.top + 15.5f);
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.16f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(eb, 3.0f, 3.0f), brush);
        brush->SetColor(D2D1::ColorF(0.94f, 0.96f, 1.0f, 0.90f));
        drawCenteredText(ctx, res.dwriteFactory, res.captionFormat, brush, L"E", eb);
        left += 19.0f;
    }
    brush->SetColor(textCol);
    drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(subText), D2D1::RectF(left, rect.top, rect.right, rect.bottom));
}

void drawRightAlignedCaption(
    ID2D1DeviceContext* ctx,
    const CardRenderResources& res,
    const std::string& text,
    float minLeft,
    float rightEdge,
    float topY,
    float bottomY,
    D2D1_COLOR_F color
) {
    if (text.empty()) return;
    std::wstring wtxt = utf8_to_wide(text);
    float maxW = std::max(16.0f, rightEdge - minLeft);
    float tw = 0.0f;
    measureTextH(res.dwriteFactory, res.captionFormat, wtxt, maxW, &tw);
    float left = std::max(minLeft, rightEdge - tw);
    res.brush->SetColor(color);
    drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, res.brush, wtxt, D2D1::RectF(left, topY, rightEdge, bottomY));
}

void drawGlassCardRimOnly(ID2D1DeviceContext* ctx, ID2D1SolidColorBrush* brush, const D2D1_RECT_F& r, float radius) {
    brush->SetColor(D2D1::ColorF(0.88f, 0.93f, 1.0f, 0.15f));
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(r, radius, radius), brush, 0.9f);
    brush->SetColor(D2D1::ColorF(0.96f, 0.98f, 1.0f, 0.24f));
    ctx->DrawLine(D2D1::Point2F(r.left + radius, r.top + 0.5f), D2D1::Point2F(r.right - radius, r.top + 0.5f), brush, 0.95f);
    brush->SetColor(D2D1::ColorF(0.86f, 0.92f, 1.0f, 0.12f));
    ctx->DrawLine(D2D1::Point2F(r.left + radius, r.bottom - 0.5f), D2D1::Point2F(r.right - radius, r.bottom - 0.5f), brush, 0.85f);
}

} // namespace

// 6A. SPOTIFY TRACKS (Option A: Atmospheric Top-Match Hero + Hairline Tracklist)
void NativeCardHost::drawSpotifyTracksCard(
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
    const auto& sp = c.spotify;
    if (sp.items.empty()) return;
    auto* brush = res.brush;
    D2D1_RECT_F r = D2D1::RectF(x, y, x + w, y + h);
    constexpr float kR = 18.0f;

    // Base dark glass fill
    brush->SetColor(D2D1::ColorF(0.055f, 0.075f, 0.125f, 0.28f));
    ctx->FillRoundedRectangle(D2D1::RoundedRect(r, kR, kR), brush);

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

    // ---- Top-Match Atmospheric Hero (110px) ----
    const auto& hero = sp.items[0];
    bool heroHov = isHitHovered(cardIdx, HitRegion::ActionType::SpotifyPlay, 0);
    bool heroPlaying = (sp.playingId == hero.id);
    D2D1_RECT_F heroR = D2D1::RectF(x, y, x + w, y + 110.0f);

    // Subtle atmospheric radial color wash + dark bottom gradient
    drawRadialGlowEllipse(
        ctx,
        x + 76.0f,
        y + 34.0f,
        w * 0.56f,
        130.0f,
        heroPlaying ? D2D1::ColorF(0.114f, 0.725f, 0.329f, 0.30f) : D2D1::ColorF(0.12f, 0.56f, 0.44f, 0.25f),
        heroPlaying ? D2D1::ColorF(0.114f, 0.62f, 0.30f, 0.11f) : D2D1::ColorF(0.16f, 0.34f, 0.48f, 0.09f)
    );
    D2D1_GRADIENT_STOP heroGrad[2] = {
        { 0.0f, D2D1::ColorF(1.0f, 1.0f, 1.0f, heroHov ? 0.06f : 0.035f) },
        { 1.0f, D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.24f) }
    };
    fillRoundedLinearGradient(ctx, heroR, 0.0f, D2D1::Point2F(x, heroR.top), D2D1::Point2F(x, heroR.bottom), heroGrad, 2);

    // 74x74 cover art with soft elevation shadow
    D2D1_RECT_F artR = D2D1::RectF(x + 18.0f, y + 18.0f, x + 92.0f, y + 92.0f);
    drawSpotifyArtwork(ctx, res, hero.image, artR, 12.0f, t, true, false);

    // Eyebrow: Spotify icon + "Top Match"
    float txtL = x + 107.0f;
    float txtR = x + w - 74.0f;
    drawSpotifyGlyph(ctx, res, txtL, y + 20.5f, 15.0f);
    brush->SetColor(D2D1::ColorF(0.855f, 0.902f, 0.973f, 0.76f));
    drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, L"Top Match", D2D1::RectF(txtL + 21.0f, y + 20.0f, txtR, y + 37.0f));

    // Hero title + clean "Artist · 3:20"
    brush->SetColor(heroPlaying ? D2D1::ColorF(0.118f, 0.843f, 0.376f, 0.99f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.99f));
    drawEllipsizedLine(ctx, res.dwriteFactory, res.titleFormat, brush, utf8_to_wide(hero.name), D2D1::RectF(txtL, y + 40.0f, txtR, y + 64.0f));

    std::string heroSub = hero.subtitle;
    if (!hero.meta.empty()) heroSub += " \xC2\xB7 " + hero.meta;
    drawSpotifyExplicitSubtitle(
        ctx, res, hero.explicitFlag, heroSub,
        D2D1::RectF(txtL, y + 66.0f, txtR, y + 86.0f),
        D2D1::ColorF(0.863f, 0.910f, 0.973f, 0.78f)
    );

    // Single primary 42x42 Spotify green Play/Pause orb
    float pCx = x + w - 39.0f;
    float pCy = y + 55.0f;
    if (heroHov || heroPlaying) {
        drawRadialGlowEllipse(ctx, pCx, pCy, 30.0f, 30.0f, D2D1::ColorF(0.114f, 0.84f, 0.38f, heroHov ? 0.42f : 0.28f), D2D1::ColorF(0.114f, 0.84f, 0.38f, 0.06f));
    }
    float orbR = heroHov ? 22.0f : 21.0f;
    brush->SetColor(D2D1::ColorF(0.114f, 0.725f, 0.329f, heroHov ? 1.0f : 0.96f));
    ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(pCx, pCy), orbR, orbR), brush);
    brush->SetColor(D2D1::ColorF(0.027f, 0.059f, 0.039f, 0.98f));
    if (heroPlaying) {
        drawSpotifyPauseBars(ctx, brush, pCx, pCy, 3.0f, 12.0f, 3.5f);
    } else {
        drawPlayTriangle(ctx, brush, pCx + 1.4f, pCy, 14.5f);
    }

    // ---- Calm Hairline-Separated Remaining Tracks (58px each) ----
    if (sp.items.size() > 1) {
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.095f));
        ctx->DrawLine(D2D1::Point2F(x, y + 110.0f), D2D1::Point2F(x + w, y + 110.0f), brush, 1.0f);

        float curY = y + 110.0f;
        for (size_t i = 1; i < sp.items.size() && i < 5; ++i) {
            const auto& it = sp.items[i];
            bool hov = isHitHovered(cardIdx, HitRegion::ActionType::SpotifyPlay, (int)i);
            bool playing = (sp.playingId == it.id);

            if (i > 1) {
                brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.065f));
                ctx->DrawLine(D2D1::Point2F(x + 18.0f, curY), D2D1::Point2F(x + w - 18.0f, curY), brush, 1.0f);
            }
            if (playing || hov) {
                brush->SetColor(playing
                    ? D2D1::ColorF(0.114f, 0.725f, 0.329f, 0.10f)
                    : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.065f));
                ctx->FillRectangle(D2D1::RectF(x, curY, x + w, curY + 58.0f), brush);
            }

            D2D1_RECT_F tr = D2D1::RectF(x + 18.0f, curY + 9.0f, x + 58.0f, curY + 49.0f);
            drawSpotifyArtwork(ctx, res, it.image, tr, 8.0f, t, false, false);

            brush->SetColor(playing ? D2D1::ColorF(0.118f, 0.843f, 0.376f, 0.99f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.97f));
            drawEllipsizedLine(ctx, res.dwriteFactory, res.bodyFormat, brush, utf8_to_wide(it.name), D2D1::RectF(x + 70.0f, curY + 10.5f, x + w - 68.0f, curY + 30.0f));

            drawSpotifyExplicitSubtitle(
                ctx, res, it.explicitFlag, it.subtitle,
                D2D1::RectF(x + 70.0f, curY + 32.0f, x + w - 68.0f, curY + 50.0f),
                D2D1::ColorF(0.804f, 0.855f, 0.933f, 0.68f)
            );

            float rCx = x + w - 32.0f;
            float rCy = curY + 29.0f;
            if (playing) {
                drawSpotifyEqualizerBars(ctx, brush, rCx + 6.0f, rCy, t);
            } else if (hov) {
                brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.16f));
                ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(rCx, rCy), 14.0f, 14.0f), brush);
                brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.96f));
                drawPlayTriangle(ctx, brush, rCx + 1.0f, rCy, 10.5f);
            } else if (!it.meta.empty()) {
                drawRightAlignedCaption(
                    ctx, res, it.meta,
                    x + w - 68.0f, x + w - 18.0f, curY + 20.5f, curY + 38.0f,
                    D2D1::ColorF(0.769f, 0.824f, 0.910f, 0.58f)
                );
            }
            curY += 58.0f;
        }
    }

    if (clipped) ctx->PopLayer();
    drawGlassCardRimOnly(ctx, brush, r, kR);
}

// 6B. SPOTIFY ALBUMS (Option A: 3-Up Cover Art Shelf)
void NativeCardHost::drawSpotifyAlbumsCard(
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
    const auto& sp = c.spotify;
    if (sp.items.empty()) return;
    auto* brush = res.brush;
    D2D1_RECT_F r = D2D1::RectF(x, y, x + w, y + h);
    drawGlassCardShell(ctx, brush, r, 18.0f);

    size_t shown = std::min<size_t>(sp.items.size(), 3);

    // Minimal clean header: Spotify icon + bold white "Albums" + artist / count
    drawSpotifyGlyph(ctx, res, x + 16.0f, y + 14.5f, 16.0f);
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.98f));
    drawEllipsizedLine(ctx, res.dwriteFactory, res.bodyFormat, brush, L"Albums", D2D1::RectF(x + 40.0f, y + 12.5f, x + 160.0f, y + 34.0f));

    std::string rightCaption;
    if (!sp.items[0].artist.empty()) {
        bool sameArtist = true;
        for (size_t i = 1; i < shown; ++i) {
            if (sp.items[i].artist != sp.items[0].artist) {
                sameArtist = false;
                break;
            }
        }
        rightCaption = sameArtist ? sp.items[0].artist : (std::to_string(shown) + (shown == 1 ? " album" : " albums"));
    } else {
        rightCaption = std::to_string(shown) + (shown == 1 ? " album" : " albums");
    }
    drawRightAlignedCaption(
        ctx, res, rightCaption,
        x + 150.0f, x + w - 16.0f, y + 14.5f, y + 32.0f,
        D2D1::ColorF(0.80f, 0.855f, 0.941f, 0.60f)
    );

    // 3-Up Cover Art Shelf
    float tileW = (w - 32.0f - 24.0f) / 3.0f;
    float artSz = std::max(64.0f, tileW - 16.0f);
    float tileH = artSz + 62.0f;
    float ty = y + 44.0f;

    for (size_t i = 0; i < shown; ++i) {
        const auto& al = sp.items[i];
        bool hov = isHitHovered(cardIdx, HitRegion::ActionType::SpotifyPlay, (int)i);
        bool playing = (sp.playingId == al.id);
        float tx = x + 16.0f + (float)i * (tileW + 12.0f);
        D2D1_RECT_F tileR = D2D1::RectF(tx, ty, tx + tileW, ty + tileH);

        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, hov ? 0.09f : 0.045f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(tileR, 14.0f, 14.0f), brush);
        brush->SetColor(playing
            ? D2D1::ColorF(0.118f, 0.843f, 0.376f, 0.42f)
            : D2D1::ColorF(1.0f, 1.0f, 1.0f, hov ? 0.16f : 0.08f));
        ctx->DrawRoundedRectangle(D2D1::RoundedRect(tileR, 14.0f, 14.0f), brush, 0.9f);

        // Square Cover Art
        D2D1_RECT_F artR = D2D1::RectF(tx + 8.0f, ty + 8.0f, tx + 8.0f + artSz, ty + 8.0f + artSz);
        drawSpotifyArtwork(ctx, res, al.image, artR, 10.0f, t, true, false);

        // Floating 34x34 green Play/Pause orb on hover or active
        if (hov || playing) {
            float oCx = artR.right - 25.0f;
            float oCy = artR.bottom - 25.0f;
            brush->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.42f));
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(oCx, oCy + 3.0f), 17.5f, 17.5f), brush);
            brush->SetColor(D2D1::ColorF(0.114f, 0.725f, 0.329f, 0.99f));
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(oCx, oCy), 17.0f, 17.0f), brush);
            brush->SetColor(D2D1::ColorF(0.027f, 0.059f, 0.039f, 0.98f));
            if (playing) {
                drawSpotifyPauseBars(ctx, brush, oCx, oCy, 2.8f, 10.5f, 2.8f);
            } else {
                drawPlayTriangle(ctx, brush, oCx + 1.1f, oCy, 11.5f);
            }
        }

        // Album Title + "2020 · 14 tracks"
        brush->SetColor(playing ? D2D1::ColorF(0.118f, 0.843f, 0.376f, 0.99f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.98f));
        drawEllipsizedLine(ctx, res.dwriteFactory, res.bodyFormat, brush, utf8_to_wide(al.name), D2D1::RectF(tx + 10.0f, artR.bottom + 8.0f, tx + tileW - 10.0f, artR.bottom + 28.0f));

        brush->SetColor(D2D1::ColorF(0.80f, 0.855f, 0.941f, 0.66f));
        drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(al.subtitle), D2D1::RectF(tx + 10.0f, artR.bottom + 29.0f, tx + tileW - 10.0f, tileR.bottom - 6.0f));
    }
}

// 6C. SPOTIFY PUBLIC PLAYLISTS (Option A: Full-Bleed Editorial Hero + 2 Picks)
void NativeCardHost::drawSpotifyPlaylistsCard(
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
    const auto& sp = c.spotify;
    if (sp.items.empty()) return;
    auto* brush = res.brush;
    D2D1_RECT_F r = D2D1::RectF(x, y, x + w, y + h);
    constexpr float kR = 18.0f;

    brush->SetColor(D2D1::ColorF(0.055f, 0.075f, 0.125f, 0.28f));
    ctx->FillRoundedRectangle(D2D1::RoundedRect(r, kR, kR), brush);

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

    // ---- Full-Bleed Editorial Playlist Hero (138px) ----
    const auto& hero = sp.items[0];
    bool heroHov = isHitHovered(cardIdx, HitRegion::ActionType::SpotifyPlay, 0);
    bool heroPlaying = (sp.playingId == hero.id);
    D2D1_RECT_F heroR = D2D1::RectF(x, y, x + w, y + 138.0f);

    ID2D1Bitmap* heroBmp = (res.imageCache && !hero.image.empty()) ? res.imageCache->getOrRequest(hero.image, ctx) : nullptr;
    if (heroBmp) {
        drawBitmapCoverRounded(ctx, heroBmp, heroR, 0.0f, 0.35f);
    } else {
        drawShimmerRect(ctx, heroR, 0.0f, t, D2D1::ColorF(0.06f, 0.17f, 0.21f, 0.92f));
    }

    D2D1_GRADIENT_STOP scrim[3] = {
        { 0.0f, D2D1::ColorF(0.02f, 0.03f, 0.05f, 0.14f) },
        { 0.52f, D2D1::ColorF(0.02f, 0.03f, 0.05f, 0.48f) },
        { 1.0f, D2D1::ColorF(0.02f, 0.03f, 0.05f, 0.90f) }
    };
    fillRoundedLinearGradient(ctx, heroR, 0.0f, D2D1::Point2F(x, heroR.top), D2D1::Point2F(x, heroR.bottom), scrim, 3);
    if (heroHov) {
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.045f));
        ctx->FillRectangle(heroR, brush);
    }

    // Top-left Spotify icon + "Playlist"
    drawSpotifyGlyph(ctx, res, x + 18.0f, y + 14.0f, 16.0f);
    brush->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.42f));
    drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, L"Playlist", D2D1::RectF(x + 40.0f, y + 14.5f, x + 160.0f, y + 32.0f));
    brush->SetColor(D2D1::ColorF(0.92f, 0.96f, 1.0f, 0.90f));
    drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, L"Playlist", D2D1::RectF(x + 40.0f, y + 13.5f, x + 160.0f, y + 31.0f));

    // Bottom-left shadowed title + "By Owner · N tracks"
    float txtL = x + 18.0f;
    float txtR = x + w - 76.0f;
    brush->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.40f));
    drawEllipsizedLine(ctx, res.dwriteFactory, res.titleFormat, brush, utf8_to_wide(hero.name), D2D1::RectF(txtL, y + 83.5f, txtR, y + 107.0f));
    brush->SetColor(heroPlaying ? D2D1::ColorF(0.118f, 0.843f, 0.376f, 0.99f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.99f));
    drawEllipsizedLine(ctx, res.dwriteFactory, res.titleFormat, brush, utf8_to_wide(hero.name), D2D1::RectF(txtL, y + 82.0f, txtR, y + 106.0f));

    std::string heroSub = hero.subtitle;
    if (!hero.meta.empty()) heroSub += " \xC2\xB7 " + hero.meta;
    brush->SetColor(D2D1::ColorF(0.863f, 0.910f, 0.973f, 0.84f));
    drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(heroSub), D2D1::RectF(txtL, y + 108.0f, txtR, y + 127.0f));

    // Bottom-right 42x42 Spotify green Play/Pause orb
    float pCx = x + w - 37.0f;
    float pCy = y + 138.0f - 37.0f;
    if (heroHov || heroPlaying) {
        drawRadialGlowEllipse(ctx, pCx, pCy, 31.0f, 31.0f, D2D1::ColorF(0.114f, 0.84f, 0.38f, heroHov ? 0.44f : 0.28f), D2D1::ColorF(0.114f, 0.84f, 0.38f, 0.06f));
    }
    float orbR = heroHov ? 22.5f : 21.0f;
    brush->SetColor(D2D1::ColorF(0.114f, 0.725f, 0.329f, heroHov ? 1.0f : 0.96f));
    ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(pCx, pCy), orbR, orbR), brush);
    brush->SetColor(D2D1::ColorF(0.027f, 0.059f, 0.039f, 0.98f));
    if (heroPlaying) {
        drawSpotifyPauseBars(ctx, brush, pCx, pCy, 3.0f, 12.0f, 3.5f);
    } else {
        drawPlayTriangle(ctx, brush, pCx + 1.4f, pCy, 14.5f);
    }

    // ---- 2 Companion Picks ----
    if (sp.items.size() > 1) {
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.095f));
        ctx->DrawLine(D2D1::Point2F(x, y + 138.0f), D2D1::Point2F(x + w, y + 138.0f), brush, 1.0f);

        size_t compCount = std::min<size_t>(sp.items.size() - 1, 2);
        float tileW = (compCount == 1) ? (w - 28.0f) : ((w - 28.0f - 10.0f) * 0.5f);
        float ty = y + 138.0f + 12.0f;

        for (size_t ci = 0; ci < compCount; ++ci) {
            const auto& pl = sp.items[ci + 1];
            bool hov = isHitHovered(cardIdx, HitRegion::ActionType::SpotifyPlay, (int)(ci + 1));
            bool playing = (sp.playingId == pl.id);
            float tx = x + 14.0f + (float)ci * (tileW + 10.0f);
            D2D1_RECT_F tileR = D2D1::RectF(tx, ty, tx + tileW, ty + 64.0f);

            brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, hov ? 0.095f : 0.048f));
            ctx->FillRoundedRectangle(D2D1::RoundedRect(tileR, 12.0f, 12.0f), brush);
            brush->SetColor(playing
                ? D2D1::ColorF(0.118f, 0.843f, 0.376f, 0.42f)
                : D2D1::ColorF(1.0f, 1.0f, 1.0f, hov ? 0.16f : 0.08f));
            ctx->DrawRoundedRectangle(D2D1::RoundedRect(tileR, 12.0f, 12.0f), brush, 0.9f);

            D2D1_RECT_F artR = D2D1::RectF(tx + 8.0f, ty + 8.0f, tx + 56.0f, ty + 56.0f);
            drawSpotifyArtwork(ctx, res, pl.image, artR, 8.0f, t, false, hov && !playing);

            float rightLim = tx + tileW - (playing ? 32.0f : 10.0f);
            brush->SetColor(playing ? D2D1::ColorF(0.118f, 0.843f, 0.376f, 0.99f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.98f));
            drawEllipsizedLine(ctx, res.dwriteFactory, res.bodyFormat, brush, utf8_to_wide(pl.name), D2D1::RectF(tx + 66.0f, ty + 12.5f, rightLim, ty + 32.0f));

            const std::string& sub = !pl.meta.empty() ? pl.meta : pl.subtitle;
            brush->SetColor(D2D1::ColorF(0.80f, 0.855f, 0.941f, 0.68f));
            drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(sub), D2D1::RectF(tx + 66.0f, ty + 34.0f, rightLim, ty + 52.0f));

            if (playing) {
                drawSpotifyEqualizerBars(ctx, brush, tx + tileW - 18.0f, ty + 32.0f, t);
            }
        }
    }

    if (clipped) ctx->PopLayer();
    drawGlassCardRimOnly(ctx, brush, r, kR);
}

// 6D. SPOTIFY YOUR LIBRARY (Option B: Borderless Hairline List in Unified Glass Pill)
void NativeCardHost::drawSpotifyLibraryCard(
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
    const auto& sp = c.spotify;
    if (sp.items.empty()) return;
    auto* brush = res.brush;
    D2D1_RECT_F r = D2D1::RectF(x, y, x + w, y + h);
    drawGlassCardShell(ctx, brush, r, 18.0f);

    // Minimal clean header: Spotify icon + "Your Library" + "N playlists"
    drawSpotifyGlyph(ctx, res, x + 16.0f, y + 14.0f, 16.0f);
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.98f));
    drawEllipsizedLine(ctx, res.dwriteFactory, res.bodyFormat, brush, L"Your Library", D2D1::RectF(x + 40.0f, y + 12.0f, x + 220.0f, y + 34.0f));

    std::string countStr = std::to_string(sp.totalCount) + (sp.totalCount == 1 ? " playlist" : " playlists");
    drawRightAlignedCaption(
        ctx, res, countStr,
        x + 220.0f, x + w - 16.0f, y + 14.0f, y + 32.0f,
        D2D1::ColorF(0.80f, 0.855f, 0.941f, 0.60f)
    );

    // Subtle header divider
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.09f));
    ctx->DrawLine(D2D1::Point2F(x + 14.0f, y + 44.0f), D2D1::Point2F(x + w - 14.0f, y + 44.0f), brush, 1.0f);

    // Unified inset glass pill containing airy 64px hairline rows
    size_t rows = std::min<size_t>(sp.items.size(), 6);
    D2D1_RECT_F pillR = D2D1::RectF(x + 14.0f, y + 54.0f, x + w - 14.0f, y + 54.0f + (float)rows * 64.0f);
    constexpr float kPillR = 14.0f;

    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.05f));
    ctx->FillRoundedRectangle(D2D1::RoundedRect(pillR, kPillR, kPillR), brush);

    ComPtr<ID2D1Factory> fac;
    ctx->GetFactory(&fac);
    ComPtr<ID2D1RoundedRectangleGeometry> pillClip;
    bool clipped = false;
    if (fac && SUCCEEDED(fac->CreateRoundedRectangleGeometry(D2D1::RoundedRect(pillR, kPillR, kPillR), &pillClip))) {
        D2D1_LAYER_PARAMETERS1 lp = D2D1::LayerParameters1(
            pillR, pillClip.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), 1.0f, nullptr, D2D1_LAYER_OPTIONS1_NONE
        );
        ctx->PushLayer(lp, nullptr);
        clipped = true;
    }

    float curY = pillR.top;
    for (size_t i = 0; i < rows; ++i) {
        const auto& pl = sp.items[i];
        bool hov = isHitHovered(cardIdx, HitRegion::ActionType::SpotifyPlay, (int)i);
        bool playing = (sp.playingId == pl.id);

        if (i > 0) {
            brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.075f));
            ctx->DrawLine(D2D1::Point2F(pillR.left, curY), D2D1::Point2F(pillR.right, curY), brush, 1.0f);
        }
        if (playing || hov) {
            brush->SetColor(playing
                ? D2D1::ColorF(0.114f, 0.725f, 0.329f, 0.11f)
                : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.065f));
            ctx->FillRectangle(D2D1::RectF(pillR.left, curY, pillR.right, curY + 64.0f), brush);
        }

        // 46x46 cover art
        D2D1_RECT_F artR = D2D1::RectF(pillR.left + 14.0f, curY + 9.0f, pillR.left + 60.0f, curY + 55.0f);
        drawSpotifyArtwork(ctx, res, pl.image, artR, 9.0f, t, false, false);

        // Title + subtitle ("Made by you" / "Saved · Owner")
        float txtL = pillR.left + 73.0f;
        float txtR = pillR.right - 88.0f;
        brush->SetColor(playing ? D2D1::ColorF(0.118f, 0.843f, 0.376f, 0.99f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.98f));
        drawEllipsizedLine(ctx, res.dwriteFactory, res.bodyFormat, brush, utf8_to_wide(pl.name), D2D1::RectF(txtL, curY + 12.5f, txtR, curY + 33.0f));

        brush->SetColor(D2D1::ColorF(0.804f, 0.855f, 0.933f, 0.68f));
        drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(pl.subtitle), D2D1::RectF(txtL, curY + 35.0f, txtR, curY + 53.0f));

        // Right slot: live equalizer if playing, 30x30 green play orb ONLY on hover, quiet track count at rest
        float rCx = pillR.right - 29.0f;
        float rCy = curY + 32.0f;
        if (playing) {
            drawSpotifyEqualizerBars(ctx, brush, pillR.right - 24.0f, rCy, t);
        } else if (hov) {
            brush->SetColor(D2D1::ColorF(0.114f, 0.725f, 0.329f, 0.99f));
            ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(rCx, rCy), 15.0f, 15.0f), brush);
            brush->SetColor(D2D1::ColorF(0.027f, 0.059f, 0.039f, 0.98f));
            drawPlayTriangle(ctx, brush, rCx + 1.0f, rCy, 11.0f);
        } else if (!pl.meta.empty()) {
            drawRightAlignedCaption(
                ctx, res, pl.meta,
                txtR + 4.0f, pillR.right - 14.0f, curY + 23.5f, curY + 41.0f,
                D2D1::ColorF(0.769f, 0.824f, 0.910f, 0.58f)
            );
        }

        curY += 64.0f;
    }

    if (clipped) ctx->PopLayer();
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.08f));
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(pillR, kPillR, kPillR), brush, 0.9f);
}

// =============================================================================
// 7. SPOTIFY ARTIST HERO CARD (Verified Seal + Dual Vignette + Halo Play)
// =============================================================================
void NativeCardHost::drawSpotifyArtistCard(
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
    if (c.spotify.items.empty()) return;
    const auto& art = c.spotify.items[0];
    auto* brush = res.brush;
    auto roundStroke = makeRoundStroke(ctx);
    D2D1_RECT_F r = D2D1::RectF(x, y, x + w, y + h);
    constexpr float kR = 18.0f;

    ID2D1Bitmap* bmp = (res.imageCache && !art.image.empty()) ? res.imageCache->getOrRequest(art.image, ctx) : nullptr;
    if (bmp) {
        drawBitmapCoverRounded(ctx, bmp, r, kR, 0.22f);
    } else {
        drawShimmerRect(ctx, r, kR, t, D2D1::ColorF(0.06f, 0.16f, 0.12f, 0.92f));
    }

    D2D1_GRADIENT_STOP vig[3] = {
        { 0.0f, D2D1::ColorF(0.02f, 0.03f, 0.05f, 0.06f) },
        { 0.50f, D2D1::ColorF(0.02f, 0.03f, 0.05f, 0.44f) },
        { 1.0f, D2D1::ColorF(0.02f, 0.03f, 0.05f, 0.92f) }
    };
    fillRoundedLinearGradient(ctx, r, kR, D2D1::Point2F(x, y), D2D1::Point2F(x, y + h), vig, 3);

    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.24f));
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(r, kR, kR), brush, 0.95f);

    if (c.spotify.verified) {
        // Spotify Blue Verified Seal + white checkmark
        float vx = x + 24.0f;
        float vy = y + h - 72.0f;
        brush->SetColor(D2D1::ColorF(0.22f, 0.68f, 1.0f, 0.98f));
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(vx, vy), 7.5f, 7.5f), brush);
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.99f));
        drawCheckIcon(ctx, brush, roundStroke.Get(), vx, vy, 7.2f, 1.75f);
        brush->SetColor(D2D1::ColorF(0.92f, 0.96f, 1.0f, 0.94f));
        ctx->DrawText(L"Verified Artist", 15, res.captionFormat, D2D1::RectF(x + 36.0f, vy - 8.5f, x + w - 84.0f, vy + 10.0f), brush);
    }

    // Shadowed Artist Name
    brush->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.35f));
    drawEllipsizedLine(ctx, res.dwriteFactory, res.metricFormat, brush, utf8_to_wide(art.name), D2D1::RectF(x + 16.0f, y + h - 56.5f, x + w - 84.0f, y + h - 27.0f));
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.99f));
    drawEllipsizedLine(ctx, res.dwriteFactory, res.metricFormat, brush, utf8_to_wide(art.name), D2D1::RectF(x + 16.0f, y + h - 58.0f, x + w - 84.0f, y + h - 29.0f));

    std::string sub = c.spotify.artistListeners;
    if (!c.spotify.artistGenres.empty()) sub += " • " + c.spotify.artistGenres;
    brush->SetColor(D2D1::ColorF(0.86f, 0.91f, 0.97f, 0.82f));
    drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(sub), D2D1::RectF(x + 16.0f, y + h - 28.0f, x + w - 84.0f, y + h - 10.0f));

    bool hov = isHitHovered(cardIdx, HitRegion::ActionType::SpotifyPlay, 0);
    float pCx = x + w - 38.0f;
    float pCy = y + h - 38.0f;
    if (hov) {
        drawRadialGlowEllipse(ctx, pCx, pCy, 32.0f, 32.0f, D2D1::ColorF(0.114f, 0.82f, 0.38f, 0.44f), D2D1::ColorF(0.114f, 0.82f, 0.38f, 0.08f));
    }
    brush->SetColor(D2D1::ColorF(0.114f, 0.725f, 0.329f, hov ? 1.0f : 0.95f));
    ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(pCx, pCy), hov ? 23.5f : 22.0f, hov ? 23.5f : 22.0f), brush);
    brush->SetColor(D2D1::ColorF(0.03f, 0.06f, 0.04f, 0.98f));
    drawPlayTriangle(ctx, brush, pCx + 1.6f, pCy, 16.0f);
}

// =============================================================================
// 8. YOUTUBE HERO CAROUSEL CARD (2-Line Titles, Vector Chevrons, Glass Play Pill)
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
    auto roundStroke = makeRoundStroke(ctx);

    D2D1_RECT_F r = D2D1::RectF(x, y, x + w, y + h);
    drawGlassCardShell(ctx, brush, r, 18.0f);

    float thumbH = std::round(std::clamp(w * 9.0f / 16.0f, 168.0f, 226.0f));
    D2D1_RECT_F tr = D2D1::RectF(x + 1.0f, y + 1.0f, x + w - 1.0f, y + thumbH);

    // 16:9 Thumbnail or animated glass shimmer while loading
    ID2D1Bitmap* bmp = (res.imageCache && !vid.thumb.empty()) ? res.imageCache->getOrRequest(vid.thumb, ctx) : nullptr;
    if (bmp) {
        drawBitmapCoverRounded(ctx, bmp, tr, 17.0f);
    } else {
        drawShimmerRect(ctx, tr, 17.0f, t, D2D1::ColorF(0.10f, 0.12f, 0.18f, 0.88f));
    }

    D2D1_GRADIENT_STOP tvig[3] = {
        { 0.0f, D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.40f) },
        { 0.45f, D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.04f) },
        { 1.0f, D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.54f) }
    };
    fillRoundedLinearGradient(ctx, tr, 17.0f, D2D1::Point2F(x, tr.top), D2D1::Point2F(x, tr.bottom), tvig, 3);

    // YouTube rounded-rectangle play pill in center
    float pcx = x + w * 0.5f;
    float pcy = y + thumbH * 0.5f;
    bool thumbHov = isHitHovered(cardIdx, HitRegion::ActionType::OpenUrl, 100);
    float pw = thumbHov ? 58.0f : 54.0f;
    float ph = thumbHov ? 39.0f : 36.0f;
    if (thumbHov) {
        drawRadialGlowEllipse(ctx, pcx, pcy, 40.0f, 30.0f, D2D1::ColorF(0.96f, 0.14f, 0.16f, 0.42f), D2D1::ColorF(0.96f, 0.14f, 0.16f, 0.08f));
    }
    D2D1_RECT_F playPill = D2D1::RectF(pcx - pw * 0.5f, pcy - ph * 0.5f, pcx + pw * 0.5f, pcy + ph * 0.5f);
    brush->SetColor(D2D1::ColorF(0.92f, 0.12f, 0.14f, thumbHov ? 0.98f : 0.88f));
    ctx->FillRoundedRectangle(D2D1::RoundedRect(playPill, 11.0f, 11.0f), brush);
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.24f));
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(playPill, 11.0f, 11.0f), brush, 0.85f);
    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.99f));
    drawPlayTriangle(ctx, brush, pcx + 1.2f, pcy, 15.0f);

    // Carousel Dots + Vector Chevron Controls
    if (yt.videos.size() > 1) {
        float dotRowW = 0.0f;
        for (size_t i = 0; i < yt.videos.size(); ++i) {
            dotRowW += ((int)i == idx ? 26.0f : 10.0f) + (i > 0 ? 6.0f : 0.0f);
        }
        D2D1_RECT_F dotPill = D2D1::RectF(x + (w - dotRowW) * 0.5f - 8.0f, y + 8.0f, x + (w + dotRowW) * 0.5f + 8.0f, y + 24.0f);
        brush->SetColor(D2D1::ColorF(0.04f, 0.06f, 0.10f, 0.54f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(dotPill, 8.0f, 8.0f), brush);

        float dx = x + (w - dotRowW) * 0.5f;
        float dy = y + 12.5f;
        for (size_t i = 0; i < yt.videos.size(); ++i) {
            bool active = ((int)i == idx);
            float dw = active ? 26.0f : 10.0f;
            brush->SetColor(active ? D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.96f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.42f));
            ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(dx, dy, dx + dw, dy + 7.0f), 3.5f, 3.5f), brush);
            dx += dw + 6.0f;
        }

        auto drawArrow = [&](D2D1_RECT_F ar, bool right, HitRegion::ActionType at) {
            bool hov = isHitHovered(cardIdx, at);
            brush->SetColor(D2D1::ColorF(0.05f, 0.07f, 0.12f, hov ? 0.86f : 0.58f));
            ctx->FillRoundedRectangle(D2D1::RoundedRect(ar, 17.0f, 17.0f), brush);
            brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, hov ? 0.30f : 0.16f));
            ctx->DrawRoundedRectangle(D2D1::RoundedRect(ar, 17.0f, 17.0f), brush, 0.85f);
            brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.96f));
            drawChevronIcon(ctx, brush, roundStroke.Get(), (ar.left + ar.right) * 0.5f, (ar.top + ar.bottom) * 0.5f, 11.0f, right);
        };
        drawArrow(D2D1::RectF(x + 10.0f, pcy - 17.0f, x + 44.0f, pcy + 17.0f), false, HitRegion::ActionType::YouTubePrev);
        drawArrow(D2D1::RectF(x + w - 44.0f, pcy - 17.0f, x + w - 10.0f, pcy + 17.0f), true, HitRegion::ActionType::YouTubeNext);
    }

    // Duration badge bottom-right of thumbnail
    if (!vid.duration.empty()) {
        std::wstring durW = utf8_to_wide(vid.duration);
        float dw = 0.0f;
        measureTextH(res.dwriteFactory, res.captionFormat, durW, 90.0f, &dw);
        D2D1_RECT_F dr = D2D1::RectF(x + w - dw - 24.0f, y + thumbH - 30.0f, x + w - 10.0f, y + thumbH - 8.0f);
        brush->SetColor(D2D1::ColorF(0.03f, 0.04f, 0.07f, 0.86f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(dr, 6.0f, 6.0f), brush);
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.96f));
        drawCenteredText(ctx, res.dwriteFactory, res.captionFormat, brush, durW, dr);
    }

    // 2-Line Wrapped Title + Channel Metadata
    brush->SetColor(D2D1::ColorF(0.99f, 0.99f, 1.0f, 0.98f));
    drawWrappedEllipsized(ctx, res.dwriteFactory, res.bodyFormat, brush, utf8_to_wide(vid.title), D2D1::RectF(x + 14.0f, y + thumbH + 10.0f, x + w - 14.0f, y + thumbH + 50.0f));

    std::string meta = vid.channel;
    if (!vid.views.empty()) meta += " • " + vid.views;
    if (!vid.published.empty()) meta += " • " + vid.published;
    brush->SetColor(D2D1::ColorF(0.80f, 0.86f, 0.95f, 0.72f));
    drawEllipsizedLine(ctx, res.dwriteFactory, res.captionFormat, brush, utf8_to_wide(meta), D2D1::RectF(x + 14.0f, y + thumbH + 54.0f, x + w - 14.0f, y + thumbH + 74.0f));

    // Bottom Actions with Vector Play / Copy / Check Icons (optically centered)
    float btnY = y + h - 44.0f;
    bool watchHov = isHitHovered(cardIdx, HitRegion::ActionType::OpenUrl, 101);
    D2D1_RECT_F wb = D2D1::RectF(x + 14.0f, btnY, x + w - 124.0f, btnY + 32.0f);
    brush->SetColor(D2D1::ColorF(0.94f, 0.20f, 0.22f, watchHov ? 0.36f : 0.24f));
    ctx->FillRoundedRectangle(D2D1::RoundedRect(wb, 10.0f, 10.0f), brush);
    brush->SetColor(D2D1::ColorF(1.0f, 0.82f, 0.84f, 0.98f));
    drawPlayTriangle(ctx, brush, (wb.left + wb.right) * 0.5f - 46.0f, (wb.top + wb.bottom) * 0.5f, 9.0f);
    drawCenteredText(ctx, res.dwriteFactory, res.captionFormat, brush, L"Watch Video", wb, 6.0f);

    bool copyHov = isHitHovered(cardIdx, HitRegion::ActionType::YouTubeCopyLink);
    bool copied = (t < yt.copiedUntilTime);
    D2D1_RECT_F cb = D2D1::RectF(x + w - 114.0f, btnY, x + w - 14.0f, btnY + 32.0f);
    brush->SetColor(copied ? D2D1::ColorF(0.18f, 0.78f, 0.52f, 0.28f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, copyHov ? 0.16f : 0.09f));
    ctx->FillRoundedRectangle(D2D1::RoundedRect(cb, 10.0f, 10.0f), brush);
    brush->SetColor(copied ? D2D1::ColorF(0.58f, 0.98f, 0.78f, 0.98f) : D2D1::ColorF(0.92f, 0.96f, 1.0f, 0.92f));
    if (copied) {
        drawCheckIcon(ctx, brush, roundStroke.Get(), cb.left + 20.0f, (cb.top + cb.bottom) * 0.5f, 9.0f, 1.8f);
        drawCenteredText(ctx, res.dwriteFactory, res.captionFormat, brush, L"Copied", cb, 8.0f);
    } else {
        drawCopyIcon(ctx, brush, roundStroke.Get(), cb.left + 17.0f, (cb.top + cb.bottom) * 0.5f, 10.0f);
        drawCenteredText(ctx, res.dwriteFactory, res.captionFormat, brush, L"Copy Link", cb, 8.0f);
    }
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
                drawLocationCard(ctx, (int)i, c, originX, cTop, m_contentWidth, c.height, res, elapsedTime);
                break;
            case CardKind::Calendar:
                drawCalendarCard(ctx, (int)i, c, originX, cTop, m_contentWidth, c.height, res);
                break;
            case CardKind::Gmail:
                drawGmailCard(ctx, (int)i, c, originX, cTop, m_contentWidth, c.height, res);
                break;
            case CardKind::SpotifyArtist:
                drawSpotifyArtistCard(ctx, (int)i, c, originX, cTop, m_contentWidth, c.height, res, elapsedTime);
                break;
            case CardKind::SpotifyTracks:
                drawSpotifyTracksCard(ctx, (int)i, c, originX, cTop, m_contentWidth, c.height, res, elapsedTime);
                break;
            case CardKind::SpotifyAlbums:
                drawSpotifyAlbumsCard(ctx, (int)i, c, originX, cTop, m_contentWidth, c.height, res, elapsedTime);
                break;
            case CardKind::SpotifyPlaylists:
                drawSpotifyPlaylistsCard(ctx, (int)i, c, originX, cTop, m_contentWidth, c.height, res, elapsedTime);
                break;
            case CardKind::SpotifyLibraryPlaylists:
                drawSpotifyLibraryCard(ctx, (int)i, c, originX, cTop, m_contentWidth, c.height, res, elapsedTime);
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
