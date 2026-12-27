#pragma once

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d2d1_1.h>
#include <dwrite_1.h>
#include <wrl/client.h>

#include <string>
#include <vector>

struct MarkdownResources {
    IDWriteFactory* dwriteFactory = nullptr;
    IDWriteTextFormat* bodyFormat = nullptr;
    IDWriteTextFormat* codeFormat = nullptr;
    IDWriteTextFormat* codeHeaderFormat = nullptr;
    IDWriteTextFormat* tableCellFormat = nullptr;

    ID2D1SolidColorBrush* fillBrush = nullptr;
    ID2D1SolidColorBrush* boldBrush = nullptr;
    ID2D1SolidColorBrush* codeBrush = nullptr;
    ID2D1SolidColorBrush* linkBrush = nullptr;
    ID2D1SolidColorBrush* kwBrush = nullptr;
    ID2D1SolidColorBrush* strBrush = nullptr;
    ID2D1SolidColorBrush* numBrush = nullptr;
    ID2D1SolidColorBrush* commentBrush = nullptr;

    std::wstring uiFontFamily = L"Segoe UI Variable";
    std::wstring monoFontFamily = L"Cascadia Code";
};

class MarkdownDocument {
public:
    void clear();

    // Parses Markdown into styled DirectWrite blocks laid out within `contentWidth` DIPs.
    void build(const std::wstring& markdown, float contentWidth, const MarkdownResources& res);

    // Draws all visible blocks at `(originX, originY)` (where originY already includes `-scrollY`).
    void draw(
        ID2D1DeviceContext* ctx,
        const MarkdownResources& res,
        float originX,
        float originY,
        float clipTop,
        float clipBottom,
        float elapsedTime
    ) const;

    // Document-relative hover & click interaction for code copy buttons and clickable links.
    // onHover returns true only when hover visual state actually changed (avoids redundant redraws).
    bool onHover(float docX, float docY);
    bool onClick(float docX, float docY, float elapsedTime, std::wstring& outCopyText, std::wstring& outOpenUrl);

    float totalHeight() const { return m_totalHeight; }
    bool empty() const { return m_blocks.empty(); }

private:
    enum class BlockType {
        Paragraph,
        Heading,
        ListItem,
        CodeBlock,
        Blockquote,
        HorizontalRule,
        Table
    };

    struct InlineSpan {
        UINT32 start = 0;
        UINT32 length = 0;
        bool bold = false;
        bool italic = false;
        bool strike = false;
        bool code = false;
        bool link = false;
        std::wstring url;
    };

    struct LinkHitRect {
        D2D1_RECT_F rect{};
        std::wstring url;
    };

    struct TableRowLayout {
        std::vector<Microsoft::WRL::ComPtr<IDWriteTextLayout>> cells;
        std::vector<std::vector<D2D1_RECT_F>> cellCodeChips;
        float y = 0.0f;
        float height = 0.0f;
        bool isHeader = false;
    };

    struct Block {
        BlockType type = BlockType::Paragraph;
        float y = 0.0f;
        float height = 0.0f;
        float textOffsetX = 0.0f;
        float textOffsetY = 0.0f;
        int headingLevel = 0;
        int indentLevel = 0;

        std::wstring marker; // Bullet or "1."
        std::wstring codeLang;
        std::wstring rawCode;
        float copiedUntilTime = -10.0f;

        D2D1_RECT_F copyBtnRect{}; // Document-space rect for code copy button
        Microsoft::WRL::ComPtr<IDWriteTextLayout> layout;
        Microsoft::WRL::ComPtr<IDWriteTextLayout> markerLayout;
        std::vector<D2D1_RECT_F> inlineCodeChips;
        std::vector<LinkHitRect> linkRects;

        // Table-specific fields
        std::vector<float> colWidths;
        std::vector<TableRowLayout> tableRows;
    };

    static void parseInline(const std::wstring& src, std::wstring& outPlain, std::vector<InlineSpan>& outSpans);
    static void applyInlineStyles(
        IDWriteTextLayout* layout,
        const std::wstring& plain,
        const std::vector<InlineSpan>& spans,
        const MarkdownResources& res,
        float baseOffsetX,
        float baseOffsetY,
        std::vector<D2D1_RECT_F>& outCodeChips,
        std::vector<LinkHitRect>& outLinkRects
    );
    static void applyCodeSyntaxHighlight(
        IDWriteTextLayout* layout,
        const std::wstring& code,
        const MarkdownResources& res
    );

    std::vector<Block> m_blocks;
    float m_contentWidth = 436.0f;
    float m_totalHeight = 0.0f;
    int m_hoverCodeBlock = -1;
    int m_hoverCopyBlock = -1;
    std::wstring m_hoverLinkUrl;
};
