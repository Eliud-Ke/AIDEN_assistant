#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "mini_json.h"

#include <windows.h>
#include <d2d1_1.h>
#include <dwrite_1.h>
#include <wrl/client.h>

#include <map>
#include <string>
#include <vector>

struct A2UIAction {
    std::string surfaceId;
    std::string actionId;
    std::string label;
    std::string contextJson;
};

struct A2UIResources {
    IDWriteFactory* dwriteFactory = nullptr;
    ID2D1SolidColorBrush* brush = nullptr;
    IDWriteTextFormat* titleFormat = nullptr;    // 17.5pt Bold
    IDWriteTextFormat* bodyFormat = nullptr;     // 15.0pt SemiBold
    IDWriteTextFormat* captionFormat = nullptr;  // 12.5pt SemiBold
    IDWriteTextFormat* monoFormat = nullptr;     // 13.5pt Mono
    IDWriteTextFormat* metricFormat = nullptr;   // 21.0pt Bold
};

class A2UISurfaceHost {
public:
    void clear();
    bool empty() const { return m_surfaces.empty(); }

    // Parses an A2UI v0.9 JSON envelope and appends/updates it (max 2 per response)
    bool addSurfaceJson(const std::string& utf8Json, float contentWidth, const A2UIResources& res);

    // Recomputes layout if content width or state changed
    void relayout(float contentWidth, const A2UIResources& res);

    // Draws all mounted A2UI surfaces starting at `(originX, originY)` (in response doc coordinates)
    void draw(
        ID2D1DeviceContext* ctx,
        const A2UIResources& res,
        float originX,
        float originY,
        float clipTop,
        float clipBottom,
        float elapsedTime
    ) const;

    // Interactions (coordinates are relative to the start of the A2UI section: x=0..contentWidth, y=0..totalHeight)
    bool onMouseMove(float relX, float relY, const A2UIResources& res);
    bool onMouseDown(
        float relX,
        float relY,
        const A2UIResources& res,
        A2UIAction& outAction,
        std::wstring& outCopyText,
        std::wstring& outPrefillText
    );
    void onMouseUp();
    bool onChar(wchar_t ch, const A2UIResources& res);
    bool onKeyDown(WPARAM vk, const A2UIResources& res);

    bool hasFocusedTextField() const { return !m_focusedFieldKey.empty(); }
    void clearFocus() { m_focusedFieldKey.clear(); m_focusedSelectAll = false; }
    bool isDraggingSlider() const { return m_draggingSliderIdx >= 0; }
    bool isHoveringInteractive() const {
        return m_hoverHitIdx >= 0 && m_hoverHitIdx < (int)m_hits.size() &&
               m_hits[m_hoverHitIdx].kind != HitControl::Kind::TextField;
    }
    float totalHeight() const { return m_totalHeight; }

private:
    struct ComputedSpec {
        std::string expr;
        std::string prefix;
        std::string suffix;
        int decimals = -1; // -1 = auto
    };

    struct NodeDef {
        std::string id;
        std::string component;
        mini_json::Value props;
        std::vector<std::string> children;
    };

    struct HitControl {
        enum class Kind { Button, CheckBox, Slider, Chip, Tab, TextField };
        Kind kind = Kind::Button;
        int surfaceIdx = 0;
        std::string nodeId;
        std::string bindPath;
        std::string actionId;
        std::string valueStr;
        std::string labelStr;
        std::string copyText;
        std::string prefillText;
        std::string resolvedLabel;
        std::string resolvedTone;
        bool lockOnClick = false;
        bool resetOnClick = false;
        bool disabled = false;
        mini_json::Value setPatch;
        double sliderMin = 0.0;
        double sliderMax = 100.0;
        double sliderStep = 1.0;
        D2D1_RECT_F rect{};
        D2D1_RECT_F trackRect{};
    };

    struct Surface {
        std::string surfaceId;
        std::string rootId = "root";
        std::map<std::string, NodeDef> nodes;
        mini_json::Value initialDataModel = mini_json::Value::makeObject();
        mini_json::Value dataModel = mini_json::Value::makeObject();
        mini_json::Value resolvedModel = mini_json::Value::makeObject();
        std::map<std::string, ComputedSpec> computed;
        std::map<std::string, std::string> buttonResolvedLabel;
        std::map<std::string, std::string> buttonResolvedTone;
        std::map<std::string, D2D1_RECT_F> nodeRects;
        bool hasConditionalNodes = false;
        float y = 0.0f;
        float height = 0.0f;
    };

    // Data model & formula helpers
    static const mini_json::Value* getPointer(const mini_json::Value& root, const std::string& ptr);
    static void setPointer(mini_json::Value& root, const std::string& ptr, const mini_json::Value& val);
    static void applySetPatch(mini_json::Value& dataModel, const mini_json::Value& patch);
    static void recomputeSurface(Surface& surf);
    static double evalFormula(const std::string& expr, const mini_json::Value& data);
    static bool isNodeVisible(const Surface& surf, const NodeDef& nd);
    static std::string resolveStringProp(const Surface& surf, const mini_json::Value& props, const std::string& key, const std::string& def = "");
    static double resolveNumberProp(const Surface& surf, const mini_json::Value& props, const std::string& key, double def = 0.0);
    static bool resolveBoolProp(const Surface& surf, const mini_json::Value& props, const std::string& key, bool def = false);

    // Measure & Draw recursive tree
    float measureNode(
        const Surface& surf,
        const std::string& nodeId,
        float availW,
        const A2UIResources& res,
        int depth
    ) const;

    void layoutAndCollectHits(
        int surfIdx,
        Surface& surf,
        const std::string& nodeId,
        float x,
        float y,
        float w,
        const A2UIResources& res,
        int depth
    );

    void drawNode(
        ID2D1DeviceContext* ctx,
        int surfIdx,
        const Surface& surf,
        const std::string& nodeId,
        float originX,
        float surfTopY,
        const A2UIResources& res,
        float elapsedTime,
        int depth
    ) const;

    void updateSliderFromX(float relX, const A2UIResources& res);

    std::vector<Surface> m_surfaces;
    std::vector<HitControl> m_hits;
    float m_contentWidth = 500.0f;
    float m_totalHeight = 0.0f;

    int m_hoverHitIdx = -1;
    int m_draggingSliderIdx = -1;
    std::string m_focusedFieldKey; // "surfIdx:nodeId"
    int m_focusedSurfaceIdx = -1;
    std::string m_focusedBindPath;
    bool m_focusedSelectAll = false;
};
