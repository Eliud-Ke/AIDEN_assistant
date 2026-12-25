#include "markdown_renderer.h"

#include <algorithm>
#include <cmath>
#include <cwctype>
#include <unordered_set>

using Microsoft::WRL::ComPtr;

namespace {

std::wstring trimSpaces(const std::wstring& s) {
    size_t a = 0;
    while (a < s.size() && (s[a] == L' ' || s[a] == L'\t' || s[a] == L'\r')) ++a;
    size_t b = s.size();
    while (b > a && (s[b - 1] == L' ' || s[b - 1] == L'\t' || s[b - 1] == L'\r')) --b;
    return s.substr(a, b - a);
}

bool isBlankLine(const std::wstring& line) {
    for (wchar_t c : line) {
        if (c != L' ' && c != L'\t' && c != L'\r') return false;
    }
    return true;
}

bool isHorizontalRule(const std::wstring& line) {
    std::wstring t = trimSpaces(line);
    if (t.size() < 3) return false;
    wchar_t ch = t[0];
    if (ch != L'-' && ch != L'*' && ch != L'_') return false;
    int count = 0;
    for (wchar_t c : t) {
        if (c == ch) ++count;
        else if (c != L' ') return false;
    }
    return count >= 3;
}

bool isHeadingLine(const std::wstring& line, int& outLevel, std::wstring& outText) {
    size_t i = 0;
    while (i < line.size() && line[i] == L' ') ++i;
    size_t hashes = 0;
    while (i + hashes < line.size() && line[i + hashes] == L'#') ++hashes;
    if (hashes >= 1 && hashes <= 4 && i + hashes < line.size() && line[i + hashes] == L' ') {
        outLevel = (int)hashes;
        outText = trimSpaces(line.substr(i + hashes + 1));
        return true;
    }
    return false;
}

bool isCodeFenceLine(const std::wstring& line, std::wstring& outLang) {
    size_t i = 0;
    while (i < line.size() && (line[i] == L' ' || line[i] == L'\t')) ++i;
    if (i + 3 <= line.size() && line.compare(i, 3, L"```") == 0) {
        outLang = trimSpaces(line.substr(i + 3));
        return true;
    }
    return false;
}

bool isBlockquoteLine(const std::wstring& line, std::wstring& outText) {
    size_t i = 0;
    while (i < line.size() && line[i] == L' ') ++i;
    if (i < line.size() && line[i] == L'>') {
        size_t start = i + 1;
        if (start < line.size() && line[start] == L' ') ++start;
        outText = line.substr(start);
        return true;
    }
    return false;
}

bool isListItemLine(const std::wstring& line, int& outIndent, std::wstring& outMarker, std::wstring& outText) {
    size_t spaces = 0;
    while (spaces < line.size() && (line[spaces] == L' ' || line[spaces] == L'\t')) {
        spaces += (line[spaces] == L'\t') ? 2 : 1;
    }
    size_t i = 0;
    while (i < line.size() && (line[i] == L' ' || line[i] == L'\t')) ++i;
    if (i >= line.size()) return false;

    // Unordered bullet: "- ", "* ", "+ "
    if ((line[i] == L'-' || line[i] == L'*' || line[i] == L'+') &&
        i + 1 < line.size() && line[i + 1] == L' ') {
        outIndent = std::min(3, (int)(spaces / 2));
        outMarker = L"\x2022";
        outText = trimSpaces(line.substr(i + 2));
        return true;
    }

    // Ordered list: "1. ", "2) "
    if (iswdigit(line[i])) {
        size_t d = i;
        while (d < line.size() && iswdigit(line[d]) && (d - i) < 4) ++d;
        if (d < line.size() && (line[d] == L'.' || line[d] == L')') &&
            d + 1 < line.size() && line[d + 1] == L' ') {
            outIndent = std::min(3, (int)(spaces / 2));
            outMarker = line.substr(i, d - i) + L".";
            outText = trimSpaces(line.substr(d + 2));
            return true;
        }
    }
    return false;
}

std::vector<std::wstring> splitTableRow(const std::wstring& line) {
    std::wstring t = trimSpaces(line);
    if (!t.empty() && t.front() == L'|') t.erase(t.begin());
    if (!t.empty() && t.back() == L'|') t.pop_back();
    std::vector<std::wstring> cells;
    size_t start = 0;
    while (start <= t.size()) {
        size_t bar = t.find(L'|', start);
        if (bar == std::wstring::npos) {
            cells.push_back(trimSpaces(t.substr(start)));
            break;
        }
        cells.push_back(trimSpaces(t.substr(start, bar - start)));
        start = bar + 1;
    }
    return cells;
}

bool isTableSeparatorLine(const std::wstring& line) {
    std::wstring t = trimSpaces(line);
    if (t.find(L'|') == std::wstring::npos || t.find(L'-') == std::wstring::npos) return false;
    auto cells = splitTableRow(t);
    if (cells.empty()) return false;
    for (const auto& cell : cells) {
        if (cell.empty()) return false;
        int dashes = 0;
        for (wchar_t c : cell) {
            if (c == L'-') ++dashes;
            else if (c != L':' && c != L' ') return false;
        }
        if (dashes < 2) return false;
    }
    return true;
}

bool isWordChar(wchar_t c) {
    return iswalnum(c) || c == L'_';
}

bool pointInRect(float x, float y, const D2D1_RECT_F& r) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

const std::unordered_set<std::wstring>& getCodeKeywords() {
    static const std::unordered_set<std::wstring> kw = {
        L"def", L"class", L"return", L"import", L"from", L"as", L"if", L"elif", L"else",
        L"for", L"while", L"break", L"continue", L"try", L"except", L"finally", L"with",
        L"async", L"await", L"yield", L"lambda", L"pass", L"raise", L"in", L"is", L"not",
        L"and", L"or", L"None", L"True", L"False", L"self",
        L"const", L"let", L"var", L"function", L"export", L"default", L"new", L"this",
        L"true", L"false", L"null", L"undefined", L"interface", L"type", L"enum",
        L"auto", L"void", L"int", L"float", L"double", L"bool", L"char", L"struct",
        L"public", L"private", L"protected", L"static", L"constexpr", L"namespace",
        L"using", L"template", L"typename", L"nullptr", L"switch", L"case", L"fn",
        L"pub", L"mut", L"match", L"impl", L"use", L"mod", L"select", L"where", L"SELECT",
        L"FROM", L"WHERE", L"INSERT", L"UPDATE", L"DELETE", L"CREATE", L"TABLE"
    };
    return kw;
}

} // namespace

void MarkdownDocument::clear() {
    m_blocks.clear();
    m_totalHeight = 0.0f;
    m_hoverCodeBlock = -1;
    m_hoverCopyBlock = -1;
    m_hoverLinkUrl.clear();
}

void MarkdownDocument::parseInline(const std::wstring& src, std::wstring& outPlain, std::vector<InlineSpan>& outSpans) {
    outPlain.clear();
    outSpans.clear();
    outPlain.reserve(src.size());

    size_t p = 0;
    while (p < src.size()) {
        // Escaped punctuation: \* \` \[ \_ \~
        if (src[p] == L'\\' && p + 1 < src.size() &&
            (src[p + 1] == L'*' || src[p + 1] == L'`' || src[p + 1] == L'[' ||
             src[p + 1] == L']' || src[p + 1] == L'_' || src[p + 1] == L'~')) {
            outPlain.push_back(src[p + 1]);
            p += 2;
            continue;
        }

        // Inline code: `...`
        if (src[p] == L'`') {
            size_t close = src.find(L'`', p + 1);
            if (close != std::wstring::npos && close > p + 1) {
                UINT32 sOff = (UINT32)outPlain.size();
                outPlain += src.substr(p + 1, close - (p + 1));
                InlineSpan sp;
                sp.start = sOff;
                sp.length = (UINT32)(outPlain.size() - sOff);
                sp.code = true;
                outSpans.push_back(sp);
                p = close + 1;
                continue;
            }
        }

        // Bold + Italic: ***...***
        if (p + 2 < src.size() && src[p] == L'*' && src[p + 1] == L'*' && src[p + 2] == L'*') {
            size_t close = src.find(L"***", p + 3);
            if (close != std::wstring::npos && close > p + 3) {
                UINT32 sOff = (UINT32)outPlain.size();
                outPlain += src.substr(p + 3, close - (p + 3));
                InlineSpan sp;
                sp.start = sOff;
                sp.length = (UINT32)(outPlain.size() - sOff);
                sp.bold = true;
                sp.italic = true;
                outSpans.push_back(sp);
                p = close + 3;
                continue;
            }
        }

        // Bold: **...** or __...__
        if (p + 1 < src.size() && ((src[p] == L'*' && src[p + 1] == L'*') || (src[p] == L'_' && src[p + 1] == L'_'))) {
            std::wstring delim = src.substr(p, 2);
            size_t close = src.find(delim, p + 2);
            if (close != std::wstring::npos && close > p + 2) {
                UINT32 sOff = (UINT32)outPlain.size();
                std::wstring inner = src.substr(p + 2, close - (p + 2));
                std::wstring innerPlain;
                std::vector<InlineSpan> innerSpans;
                parseInline(inner, innerPlain, innerSpans);
                outPlain += innerPlain;
                InlineSpan sp;
                sp.start = sOff;
                sp.length = (UINT32)innerPlain.size();
                sp.bold = true;
                outSpans.push_back(sp);
                for (auto& is : innerSpans) {
                    is.start += sOff;
                    outSpans.push_back(is);
                }
                p = close + 2;
                continue;
            }
        }

        // Strikethrough: ~~...~~
        if (p + 1 < src.size() && src[p] == L'~' && src[p + 1] == L'~') {
            size_t close = src.find(L"~~", p + 2);
            if (close != std::wstring::npos && close > p + 2) {
                UINT32 sOff = (UINT32)outPlain.size();
                outPlain += src.substr(p + 2, close - (p + 2));
                InlineSpan sp;
                sp.start = sOff;
                sp.length = (UINT32)(outPlain.size() - sOff);
                sp.strike = true;
                outSpans.push_back(sp);
                p = close + 2;
                continue;
            }
        }

        // Link: [label](url)
        if (src[p] == L'[') {
            size_t mid = src.find(L"](", p + 1);
            if (mid != std::wstring::npos) {
                size_t endParen = src.find(L')', mid + 2);
                if (endParen != std::wstring::npos) {
                    std::wstring label = src.substr(p + 1, mid - (p + 1));
                    std::wstring url = trimSpaces(src.substr(mid + 2, endParen - (mid + 2)));
                    UINT32 sOff = (UINT32)outPlain.size();
                    outPlain += label;
                    InlineSpan sp;
                    sp.start = sOff;
                    sp.length = (UINT32)(outPlain.size() - sOff);
                    sp.bold = true;
                    sp.link = true;
                    sp.url = url;
                    outSpans.push_back(sp);
                    p = endParen + 1;
                    continue;
                }
            }
        }

        // Italic: *...*
        if (src[p] == L'*' && p + 1 < src.size() && src[p + 1] != L' ' && src[p + 1] != L'*') {
            size_t close = src.find(L'*', p + 1);
            if (close != std::wstring::npos && close > p + 1 && src[close - 1] != L' ') {
                UINT32 sOff = (UINT32)outPlain.size();
                outPlain += src.substr(p + 1, close - (p + 1));
                InlineSpan sp;
                sp.start = sOff;
                sp.length = (UINT32)(outPlain.size() - sOff);
                sp.italic = true;
                outSpans.push_back(sp);
                p = close + 1;
                continue;
            }
        }

        // Word-boundary Italic: _..._ (does not trigger inside snake_case_identifiers)
        if (src[p] == L'_' && (p == 0 || !isWordChar(src[p - 1])) &&
            p + 1 < src.size() && src[p + 1] != L' ' && src[p + 1] != L'_') {
            size_t close = src.find(L'_', p + 1);
            if (close != std::wstring::npos && close > p + 1 && src[close - 1] != L' ' &&
                (close + 1 >= src.size() || !isWordChar(src[close + 1]))) {
                UINT32 sOff = (UINT32)outPlain.size();
                outPlain += src.substr(p + 1, close - (p + 1));
                InlineSpan sp;
                sp.start = sOff;
                sp.length = (UINT32)(outPlain.size() - sOff);
                sp.italic = true;
                outSpans.push_back(sp);
                p = close + 1;
                continue;
            }
        }

        outPlain.push_back(src[p++]);
    }
}

void MarkdownDocument::applyInlineStyles(
    IDWriteTextLayout* layout,
    const std::wstring& plain,
    const std::vector<InlineSpan>& spans,
    const MarkdownResources& res,
    float baseOffsetX,
    float baseOffsetY,
    std::vector<D2D1_RECT_F>& outCodeChips,
    std::vector<LinkHitRect>& outLinkRects
) {
    if (!layout || plain.empty()) return;

    ComPtr<IDWriteTextLayout1> layout1;
    if (SUCCEEDED(layout->QueryInterface(IID_PPV_ARGS(&layout1)))) {
        layout1->SetCharacterSpacing(-0.10f, 0.0f, 0.0f, { 0, (UINT32)plain.size() });
    }

    for (const auto& sp : spans) {
        if (sp.length == 0 || sp.start >= plain.size()) continue;
        UINT32 len = std::min(sp.length, (UINT32)plain.size() - sp.start);
        DWRITE_TEXT_RANGE range{ sp.start, len };

        if (sp.bold) {
            layout->SetFontWeight(DWRITE_FONT_WEIGHT_BOLD, range);
            if (res.boldBrush && !sp.link && !sp.code) {
                layout->SetDrawingEffect(res.boldBrush, range);
            }
        }
        if (sp.italic) {
            layout->SetFontStyle(DWRITE_FONT_STYLE_ITALIC, range);
        }
        if (sp.strike) {
            layout->SetStrikethrough(TRUE, range);
        }
        if (sp.code) {
            layout->SetFontFamilyName(res.monoFontFamily.c_str(), range);
            layout->SetFontSize(14.5f, range);
            if (res.codeBrush) layout->SetDrawingEffect(res.codeBrush, range);
        }
        if (sp.link) {
            layout->SetUnderline(TRUE, range);
            if (res.linkBrush) layout->SetDrawingEffect(res.linkBrush, range);
        }
    }

    // Collect visual rects for inline code chips and clickable link hitboxes AFTER font sizing settles
    for (const auto& sp : spans) {
        if ((!sp.code && !sp.link) || sp.length == 0 || sp.start >= plain.size()) continue;
        UINT32 len = std::min(sp.length, (UINT32)plain.size() - sp.start);
        UINT32 count = 0;
        layout->HitTestTextRange(sp.start, len, 0.0f, 0.0f, nullptr, 0, &count);
        if (count == 0) continue;

        std::vector<DWRITE_HIT_TEST_METRICS> boxes(count);
        if (FAILED(layout->HitTestTextRange(sp.start, len, 0.0f, 0.0f, boxes.data(), count, &count))) continue;

        for (UINT32 i = 0; i < count; ++i) {
            const auto& b = boxes[i];
            if (sp.code) {
                float cTop = baseOffsetY + b.top + 2.5f;
                float cBot = std::max(cTop + 16.0f, baseOffsetY + b.top + b.height - 3.0f);
                outCodeChips.push_back(D2D1::RectF(
                    baseOffsetX + b.left - 3.5f,
                    cTop,
                    baseOffsetX + b.left + b.width + 3.5f,
                    cBot
                ));
            }
            if (sp.link && !sp.url.empty()) {
                LinkHitRect lr;
                lr.rect = D2D1::RectF(
                    baseOffsetX + b.left,
                    baseOffsetY + b.top,
                    baseOffsetX + b.left + b.width,
                    baseOffsetY + b.top + b.height
                );
                lr.url = sp.url;
                outLinkRects.push_back(std::move(lr));
            }
        }
    }
}

void MarkdownDocument::applyCodeSyntaxHighlight(
    IDWriteTextLayout* layout,
    const std::wstring& code,
    const MarkdownResources& res
) {
    if (!layout || code.empty()) return;
    const auto& keywords = getCodeKeywords();

    size_t i = 0;
    const size_t n = code.size();
    while (i < n) {
        // Line comments: // or #
        if ((code[i] == L'/' && i + 1 < n && code[i + 1] == L'/') ||
            (code[i] == L'#' && (i == 0 || code[i - 1] == L'\n' || code[i - 1] == L' ' || code[i - 1] == L'\t'))) {
            size_t end = code.find(L'\n', i);
            if (end == std::wstring::npos) end = n;
            if (res.commentBrush) {
                layout->SetDrawingEffect(res.commentBrush, { (UINT32)i, (UINT32)(end - i) });
            }
            i = end;
            continue;
        }

        // Strings: "..." or '...'
        if (code[i] == L'"' || code[i] == L'\'') {
            wchar_t q = code[i];
            size_t j = i + 1;
            while (j < n && code[j] != L'\n') {
                if (code[j] == L'\\' && j + 1 < n) { j += 2; continue; }
                if (code[j] == q) { ++j; break; }
                ++j;
            }
            if (res.strBrush) {
                layout->SetDrawingEffect(res.strBrush, { (UINT32)i, (UINT32)(j - i) });
            }
            i = j;
            continue;
        }

        // Numbers
        if (iswdigit(code[i]) && (i == 0 || !isWordChar(code[i - 1]))) {
            size_t j = i + 1;
            while (j < n && (iswalnum(code[j]) || code[j] == L'.' || code[j] == L'_')) ++j;
            if (res.numBrush) {
                layout->SetDrawingEffect(res.numBrush, { (UINT32)i, (UINT32)(j - i) });
            }
            i = j;
            continue;
        }

        // Identifiers / Keywords
        if (iswalpha(code[i]) || code[i] == L'_') {
            size_t j = i + 1;
            while (j < n && isWordChar(code[j])) ++j;
            std::wstring word = code.substr(i, j - i);
            if (res.kwBrush && keywords.find(word) != keywords.end()) {
                layout->SetDrawingEffect(res.kwBrush, { (UINT32)i, (UINT32)(j - i) });
            }
            i = j;
            continue;
        }

        ++i;
    }
}

void MarkdownDocument::build(const std::wstring& markdown, float contentWidth, const MarkdownResources& res) {
    clear();
    m_contentWidth = std::max(120.0f, contentWidth);
    if (!res.dwriteFactory || !res.bodyFormat || markdown.empty()) return;

    // Split raw markdown into clean lines
    std::vector<std::wstring> lines;
    size_t pos = 0;
    while (pos <= markdown.size()) {
        size_t nl = markdown.find(L'\n', pos);
        std::wstring line = (nl == std::wstring::npos) ? markdown.substr(pos) : markdown.substr(pos, nl - pos);
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        lines.push_back(std::move(line));
        if (nl == std::wstring::npos) break;
        pos = nl + 1;
    }

    float curY = 0.0f;
    bool hasPrevBlock = false;
    BlockType prevType = BlockType::Paragraph;

    auto addTopGap = [&](BlockType nextType) {
        if (!hasPrevBlock) return;
        float gap = 7.0f; // Crisp Siri-style 7px paragraph spacing (replaces 25px empty newlines!)
        if (nextType == BlockType::Heading) {
            gap = 12.0f;
        } else if (prevType == BlockType::Heading) {
            gap = 5.0f;
        } else if (nextType == BlockType::ListItem && prevType == BlockType::ListItem) {
            gap = 3.0f;
        } else if (nextType == BlockType::ListItem || prevType == BlockType::ListItem) {
            gap = 6.0f;
        } else if (nextType == BlockType::CodeBlock || prevType == BlockType::CodeBlock) {
            gap = 9.0f;
        } else if (nextType == BlockType::Table || prevType == BlockType::Table) {
            gap = 9.0f;
        } else if (nextType == BlockType::HorizontalRule || prevType == BlockType::HorizontalRule) {
            gap = 8.0f;
        }
        curY += gap;
    };

    size_t i = 0;
    while (i < lines.size()) {
        if (isBlankLine(lines[i])) {
            ++i;
            continue;
        }

        // 1. Fenced Code Block ```lang ... ```
        std::wstring fenceLang;
        if (isCodeFenceLine(lines[i], fenceLang)) {
            ++i;
            std::wstring codeBody;
            while (i < lines.size()) {
                std::wstring closeLang;
                if (isCodeFenceLine(lines[i], closeLang)) {
                    ++i;
                    break;
                }
                if (!codeBody.empty()) codeBody.push_back(L'\n');
                codeBody += lines[i];
                ++i;
            }
            if (codeBody.empty()) codeBody = L" ";

            addTopGap(BlockType::CodeBlock);
            Block blk;
            blk.type = BlockType::CodeBlock;
            blk.y = curY;
            blk.codeLang = fenceLang.empty() ? L"CODE" : fenceLang;
            for (wchar_t& c : blk.codeLang) c = (wchar_t)towupper(c);
            blk.rawCode = codeBody;

            constexpr float kTopMetaH = 26.0f;
            constexpr float kCodePadX = 14.0f;
            constexpr float kCodePadBot = 12.0f;
            blk.textOffsetX = kCodePadX;
            blk.textOffsetY = kTopMetaH + 2.0f;

            IDWriteTextFormat* fmt = res.codeFormat ? res.codeFormat : res.bodyFormat;
            float codeW = std::max(80.0f, m_contentWidth - kCodePadX * 2.0f);
            float bodyH = 20.0f;
            if (SUCCEEDED(res.dwriteFactory->CreateTextLayout(
                    codeBody.c_str(), (UINT32)codeBody.size(), fmt, codeW, 10000.0f, &blk.layout))) {
                applyCodeSyntaxHighlight(blk.layout.Get(), codeBody, res);
                DWRITE_TEXT_METRICS tm{};
                if (SUCCEEDED(blk.layout->GetMetrics(&tm))) {
                    bodyH = std::max(18.0f, std::ceil(tm.height));
                }
            }

            blk.height = kTopMetaH + 2.0f + bodyH + kCodePadBot;
            blk.copyBtnRect = D2D1::RectF(
                m_contentWidth - 62.0f,
                blk.y + 7.0f,
                m_contentWidth - 10.0f,
                blk.y + 26.0f
            );

            curY += blk.height;
            hasPrevBlock = true;
            prevType = BlockType::CodeBlock;
            m_blocks.push_back(std::move(blk));
            continue;
        }

        // 2. Horizontal Rule (---, ***, ___)
        if (isHorizontalRule(lines[i])) {
            addTopGap(BlockType::HorizontalRule);
            Block blk;
            blk.type = BlockType::HorizontalRule;
            blk.y = curY;
            blk.height = 1.0f;
            curY += blk.height;
            hasPrevBlock = true;
            prevType = BlockType::HorizontalRule;
            m_blocks.push_back(std::move(blk));
            ++i;
            continue;
        }

        // 3. Heading (# .. ####)
        int hLevel = 0;
        std::wstring hText;
        if (isHeadingLine(lines[i], hLevel, hText)) {
            ++i;
            std::wstring plain;
            std::vector<InlineSpan> spans;
            parseInline(hText, plain, spans);
            if (!plain.empty()) {
                addTopGap(BlockType::Heading);
                Block blk;
                blk.type = BlockType::Heading;
                blk.headingLevel = hLevel;
                blk.y = curY;

                float hSize = (hLevel == 1) ? 20.5f : (hLevel == 2 ? 19.0f : (hLevel == 3 ? 17.8f : 17.0f));
                if (SUCCEEDED(res.dwriteFactory->CreateTextLayout(
                        plain.c_str(), (UINT32)plain.size(), res.bodyFormat, m_contentWidth, 10000.0f, &blk.layout))) {
                    DWRITE_TEXT_RANGE all{ 0, (UINT32)plain.size() };
                    blk.layout->SetFontWeight(DWRITE_FONT_WEIGHT_BOLD, all);
                    blk.layout->SetFontSize(hSize, all);
                    if (res.boldBrush) blk.layout->SetDrawingEffect(res.boldBrush, all);
                    applyInlineStyles(blk.layout.Get(), plain, spans, res, 0.0f, blk.y, blk.inlineCodeChips, blk.linkRects);

                    DWRITE_TEXT_METRICS tm{};
                    if (SUCCEEDED(blk.layout->GetMetrics(&tm))) {
                        blk.height = std::max(20.0f, std::ceil(tm.height));
                    }
                }
                curY += blk.height;
                hasPrevBlock = true;
                prevType = BlockType::Heading;
                m_blocks.push_back(std::move(blk));
            }
            continue;
        }

        // 4. GFM Table (header line with '|' followed by separator |---|---|)
        if (lines[i].find(L'|') != std::wstring::npos &&
            i + 1 < lines.size() && isTableSeparatorLine(lines[i + 1])) {
            auto headerCells = splitTableRow(lines[i]);
            i += 2;
            std::vector<std::vector<std::wstring>> bodyRows;
            while (i < lines.size() && !isBlankLine(lines[i]) && lines[i].find(L'|') != std::wstring::npos) {
                bodyRows.push_back(splitTableRow(lines[i]));
                ++i;
            }

            size_t colCount = headerCells.size();
            for (const auto& r : bodyRows) colCount = std::max(colCount, r.size());
            if (colCount > 0) {
                addTopGap(BlockType::Table);
                Block blk;
                blk.type = BlockType::Table;
                blk.y = curY;

                float cellPadX = 9.0f;
                float cellPadY = 6.0f;
                float colW = m_contentWidth / (float)colCount;
                blk.colWidths.assign(colCount, colW);

                IDWriteTextFormat* cellFmt = res.tableCellFormat ? res.tableCellFormat : res.bodyFormat;
                float rowY = 0.0f;

                auto addTableRow = [&](const std::vector<std::wstring>& rawCells, bool isHeader) {
                    TableRowLayout tr;
                    tr.y = rowY;
                    tr.isHeader = isHeader;
                    tr.cells.resize(colCount);
                    tr.cellCodeChips.resize(colCount);
                    float maxH = 18.0f;
                    float colX = 0.0f;
                    for (size_t c = 0; c < colCount; ++c) {
                        std::wstring raw = (c < rawCells.size()) ? rawCells[c] : L"";
                        std::wstring plain;
                        std::vector<InlineSpan> spans;
                        parseInline(raw, plain, spans);
                        if (!plain.empty()) {
                            float innerW = std::max(28.0f, blk.colWidths[c] - cellPadX * 2.0f);
                            if (SUCCEEDED(res.dwriteFactory->CreateTextLayout(
                                    plain.c_str(), (UINT32)plain.size(), cellFmt, innerW, 10000.0f, &tr.cells[c]))) {
                                if (isHeader) {
                                    DWRITE_TEXT_RANGE all{ 0, (UINT32)plain.size() };
                                    tr.cells[c]->SetFontWeight(DWRITE_FONT_WEIGHT_BOLD, all);
                                    if (res.boldBrush) tr.cells[c]->SetDrawingEffect(res.boldBrush, all);
                                }
                                applyInlineStyles(
                                    tr.cells[c].Get(), plain, spans, res,
                                    colX + cellPadX, blk.y + rowY + cellPadY,
                                    tr.cellCodeChips[c], blk.linkRects
                                );
                                DWRITE_TEXT_METRICS tm{};
                                if (SUCCEEDED(tr.cells[c]->GetMetrics(&tm))) {
                                    maxH = std::max(maxH, std::ceil(tm.height));
                                }
                            }
                        }
                        colX += blk.colWidths[c];
                    }
                    tr.height = maxH + cellPadY * 2.0f;
                    rowY += tr.height;
                    blk.tableRows.push_back(std::move(tr));
                };

                addTableRow(headerCells, true);
                for (const auto& br : bodyRows) addTableRow(br, false);

                blk.height = rowY;
                curY += blk.height;
                hasPrevBlock = true;
                prevType = BlockType::Table;
                m_blocks.push_back(std::move(blk));
            }
            continue;
        }

        // 5. Blockquote (> ...)
        std::wstring qLine;
        if (isBlockquoteLine(lines[i], qLine)) {
            std::wstring qCombined = trimSpaces(qLine);
            ++i;
            while (i < lines.size() && isBlockquoteLine(lines[i], qLine)) {
                std::wstring tq = trimSpaces(qLine);
                if (!tq.empty()) {
                    if (!qCombined.empty()) qCombined.push_back(L'\n');
                    qCombined += tq;
                }
                ++i;
            }
            std::wstring plain;
            std::vector<InlineSpan> spans;
            parseInline(qCombined, plain, spans);
            if (!plain.empty()) {
                addTopGap(BlockType::Blockquote);
                Block blk;
                blk.type = BlockType::Blockquote;
                blk.y = curY;
                blk.textOffsetX = 14.0f;
                blk.textOffsetY = 6.0f;
                float qW = std::max(80.0f, m_contentWidth - 22.0f);
                float bodyH = 20.0f;
                if (SUCCEEDED(res.dwriteFactory->CreateTextLayout(
                        plain.c_str(), (UINT32)plain.size(), res.bodyFormat, qW, 10000.0f, &blk.layout))) {
                    blk.layout->SetFontStyle(DWRITE_FONT_STYLE_ITALIC, { 0, (UINT32)plain.size() });
                    applyInlineStyles(blk.layout.Get(), plain, spans, res, blk.textOffsetX, blk.y + blk.textOffsetY, blk.inlineCodeChips, blk.linkRects);
                    DWRITE_TEXT_METRICS tm{};
                    if (SUCCEEDED(blk.layout->GetMetrics(&tm))) {
                        bodyH = std::max(20.0f, std::ceil(tm.height));
                    }
                }
                blk.height = bodyH + 12.0f;
                curY += blk.height;
                hasPrevBlock = true;
                prevType = BlockType::Blockquote;
                m_blocks.push_back(std::move(blk));
            }
            continue;
        }

        // 6. List Item (- , * , + , 1. ) with true hanging indent
        int indent = 0;
        std::wstring marker, itemText;
        if (isListItemLine(lines[i], indent, marker, itemText)) {
            ++i;
            // Absorb wrapped continuation lines indented under this item
            while (i < lines.size() && !isBlankLine(lines[i])) {
                int tmpIndent = 0, tmpLvl = 0;
                std::wstring tmpM, tmpT;
                if (isListItemLine(lines[i], tmpIndent, tmpM, tmpT) ||
                    isHeadingLine(lines[i], tmpLvl, tmpT) ||
                    isCodeFenceLine(lines[i], tmpT) ||
                    isBlockquoteLine(lines[i], tmpT) ||
                    isHorizontalRule(lines[i])) {
                    break;
                }
                if (!lines[i].empty() && (lines[i][0] == L' ' || lines[i][0] == L'\t')) {
                    if (!itemText.empty()) itemText.push_back(L' ');
                    itemText += trimSpaces(lines[i]);
                    ++i;
                } else {
                    break;
                }
            }

            std::wstring plain;
            std::vector<InlineSpan> spans;
            parseInline(itemText, plain, spans);
            if (!plain.empty()) {
                addTopGap(BlockType::ListItem);
                Block blk;
                blk.type = BlockType::ListItem;
                blk.indentLevel = indent;
                blk.marker = marker;
                blk.y = curY;

                float baseIndentX = 4.0f + (float)indent * 16.0f;
                float markerW = (marker.size() > 1) ? std::max(22.0f, (float)marker.size() * 9.5f + 6.0f) : 16.0f;
                blk.textOffsetX = baseIndentX + markerW;
                blk.textOffsetY = 0.0f;

                res.dwriteFactory->CreateTextLayout(
                    marker.c_str(), (UINT32)marker.size(), res.bodyFormat, markerW, 40.0f, &blk.markerLayout);

                float itemW = std::max(80.0f, m_contentWidth - blk.textOffsetX);
                if (SUCCEEDED(res.dwriteFactory->CreateTextLayout(
                        plain.c_str(), (UINT32)plain.size(), res.bodyFormat, itemW, 10000.0f, &blk.layout))) {
                    applyInlineStyles(blk.layout.Get(), plain, spans, res, blk.textOffsetX, blk.y, blk.inlineCodeChips, blk.linkRects);
                    DWRITE_TEXT_METRICS tm{};
                    if (SUCCEEDED(blk.layout->GetMetrics(&tm))) {
                        blk.height = std::max(20.0f, std::ceil(tm.height));
                    }
                }
                curY += blk.height;
                hasPrevBlock = true;
                prevType = BlockType::ListItem;
                m_blocks.push_back(std::move(blk));
            }
            continue;
        }

        // 7. Standard Paragraph (groups consecutive prose lines tightly, collapsing blank lines into 7px gap!)
        std::wstring paraText = trimSpaces(lines[i]);
        ++i;
        while (i < lines.size() && !isBlankLine(lines[i])) {
            int tmpIndent = 0, tmpLvl = 0;
            std::wstring tmpM, tmpT;
            if (isHeadingLine(lines[i], tmpLvl, tmpT) ||
                isCodeFenceLine(lines[i], tmpT) ||
                isListItemLine(lines[i], tmpIndent, tmpM, tmpT) ||
                isBlockquoteLine(lines[i], tmpT) ||
                isHorizontalRule(lines[i])) {
                break;
            }
            if (lines[i].find(L'|') != std::wstring::npos &&
                i + 1 < lines.size() && isTableSeparatorLine(lines[i + 1])) {
                break;
            }
            if (!paraText.empty()) paraText.push_back(L'\n');
            paraText += trimSpaces(lines[i]);
            ++i;
        }

        std::wstring plain;
        std::vector<InlineSpan> spans;
        parseInline(paraText, plain, spans);
        if (!plain.empty()) {
            addTopGap(BlockType::Paragraph);
            Block blk;
            blk.type = BlockType::Paragraph;
            blk.y = curY;

            if (SUCCEEDED(res.dwriteFactory->CreateTextLayout(
                    plain.c_str(), (UINT32)plain.size(), res.bodyFormat, m_contentWidth, 10000.0f, &blk.layout))) {
                applyInlineStyles(blk.layout.Get(), plain, spans, res, 0.0f, blk.y, blk.inlineCodeChips, blk.linkRects);
                DWRITE_TEXT_METRICS tm{};
                if (SUCCEEDED(blk.layout->GetMetrics(&tm))) {
                    blk.height = std::max(20.0f, std::ceil(tm.height));
                }
            }
            curY += blk.height;
            hasPrevBlock = true;
            prevType = BlockType::Paragraph;
            m_blocks.push_back(std::move(blk));
        }
    }

    m_totalHeight = curY;
}

void MarkdownDocument::draw(
    ID2D1DeviceContext* ctx,
    const MarkdownResources& res,
    float originX,
    float originY,
    float clipTop,
    float clipBottom,
    float elapsedTime
) const {
    if (!ctx || !res.fillBrush || m_blocks.empty()) return;

    auto drawCodeChips = [&](const std::vector<D2D1_RECT_F>& chips) {
        for (const auto& c : chips) {
            D2D1_RECT_F r = D2D1::RectF(
                originX + c.left,
                originY + c.top,
                originX + c.right,
                originY + c.bottom
            );
            res.fillBrush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.09f));
            ctx->FillRoundedRectangle(D2D1::RoundedRect(r, 5.0f, 5.0f), res.fillBrush);
            res.fillBrush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f));
            ctx->DrawRoundedRectangle(D2D1::RoundedRect(r, 5.0f, 5.0f), res.fillBrush, 0.8f);
        }
    };

    for (size_t idx = 0; idx < m_blocks.size(); ++idx) {
        const auto& blk = m_blocks[idx];
        float screenTop = originY + blk.y;
        float screenBot = screenTop + blk.height;
        if (screenBot < clipTop - 24.0f || screenTop > clipBottom + 24.0f) continue;

        switch (blk.type) {
            case BlockType::Paragraph:
            case BlockType::Heading: {
                drawCodeChips(blk.inlineCodeChips);
                if (blk.layout) {
                    res.fillBrush->SetColor(D2D1::ColorF(0.95f, 0.97f, 1.0f, 0.93f));
                    ctx->DrawTextLayout(
                        D2D1::Point2F(originX + blk.textOffsetX, screenTop + blk.textOffsetY),
                        blk.layout.Get(),
                        res.fillBrush,
                        D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT
                    );
                }
                break;
            }

            case BlockType::ListItem: {
                float markerX = originX + 4.0f + (float)blk.indentLevel * 16.0f;
                if (blk.markerLayout) {
                    res.fillBrush->SetColor(D2D1::ColorF(0.84f, 0.88f, 0.95f, 0.78f));
                    ctx->DrawTextLayout(
                        D2D1::Point2F(markerX, screenTop),
                        blk.markerLayout.Get(),
                        res.fillBrush,
                        D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT
                    );
                }
                drawCodeChips(blk.inlineCodeChips);
                if (blk.layout) {
                    res.fillBrush->SetColor(D2D1::ColorF(0.95f, 0.97f, 1.0f, 0.93f));
                    ctx->DrawTextLayout(
                        D2D1::Point2F(originX + blk.textOffsetX, screenTop + blk.textOffsetY),
                        blk.layout.Get(),
                        res.fillBrush,
                        D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT
                    );
                }
                break;
            }

            case BlockType::Blockquote: {
                D2D1_RECT_F bg = D2D1::RectF(originX, screenTop, originX + m_contentWidth, screenBot);
                res.fillBrush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.045f));
                ctx->FillRoundedRectangle(D2D1::RoundedRect(bg, 7.0f, 7.0f), res.fillBrush);

                D2D1_RECT_F bar = D2D1::RectF(originX + 2.0f, screenTop + 4.0f, originX + 5.0f, screenBot - 4.0f);
                res.fillBrush->SetColor(D2D1::ColorF(0.49f, 0.83f, 0.99f, 0.65f));
                ctx->FillRoundedRectangle(D2D1::RoundedRect(bar, 1.5f, 1.5f), res.fillBrush);

                drawCodeChips(blk.inlineCodeChips);
                if (blk.layout) {
                    res.fillBrush->SetColor(D2D1::ColorF(0.90f, 0.93f, 0.98f, 0.86f));
                    ctx->DrawTextLayout(
                        D2D1::Point2F(originX + blk.textOffsetX, screenTop + blk.textOffsetY),
                        blk.layout.Get(),
                        res.fillBrush,
                        D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT
                    );
                }
                break;
            }

            case BlockType::HorizontalRule: {
                res.fillBrush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.16f));
                ctx->DrawLine(
                    D2D1::Point2F(originX, screenTop + 0.5f),
                    D2D1::Point2F(originX + m_contentWidth, screenTop + 0.5f),
                    res.fillBrush,
                    1.0f
                );
                break;
            }

            case BlockType::CodeBlock: {
                constexpr float kCardR = 15.0f;
                D2D1_RECT_F card = D2D1::RectF(originX, screenTop, originX + m_contentWidth, screenBot);

                // Translucent Liquid Glass card (lets refracted desktop breathe through)
                res.fillBrush->SetColor(D2D1::ColorF(0.06f, 0.08f, 0.13f, 0.16f));
                ctx->FillRoundedRectangle(D2D1::RoundedRect(card, kCardR, kCardR), res.fillBrush);

                // Subtle directional Apple hairline rim (brighter top/bottom catch, quiet sides)
                res.fillBrush->SetColor(D2D1::ColorF(0.86f, 0.91f, 1.0f, 0.09f));
                ctx->DrawRoundedRectangle(D2D1::RoundedRect(card, kCardR, kCardR), res.fillBrush, 0.85f);
                res.fillBrush->SetColor(D2D1::ColorF(0.92f, 0.96f, 1.0f, 0.18f));
                ctx->DrawLine(
                    D2D1::Point2F(originX + kCardR, screenTop + 0.5f),
                    D2D1::Point2F(originX + m_contentWidth - kCardR, screenTop + 0.5f),
                    res.fillBrush,
                    0.9f
                );
                res.fillBrush->SetColor(D2D1::ColorF(0.86f, 0.92f, 1.0f, 0.14f));
                ctx->DrawLine(
                    D2D1::Point2F(originX + kCardR, screenBot - 0.5f),
                    D2D1::Point2F(originX + m_contentWidth - kCardR, screenBot - 0.5f),
                    res.fillBrush,
                    0.9f
                );

                // Floating language tag & frosted capsule Copy pill (no boxy header bar)
                if (res.codeHeaderFormat) {
                    res.fillBrush->SetColor(D2D1::ColorF(0.88f, 0.92f, 0.98f, 0.46f));
                    ctx->DrawText(
                        blk.codeLang.c_str(),
                        (UINT32)blk.codeLang.size(),
                        res.codeHeaderFormat,
                        D2D1::RectF(originX + 14.0f, screenTop + 7.0f, originX + m_contentWidth - 74.0f, screenTop + 26.0f),
                        res.fillBrush
                    );

                    bool copied = (elapsedTime < blk.copiedUntilTime);
                    bool cardHovered = ((int)idx == m_hoverCodeBlock);
                    bool btnHovered = ((int)idx == m_hoverCopyBlock);
                    D2D1_RECT_F btnR = D2D1::RectF(
                        originX + blk.copyBtnRect.left,
                        originY + blk.copyBtnRect.top,
                        originX + blk.copyBtnRect.right,
                        originY + blk.copyBtnRect.bottom
                    );
                    float btnCorner = (btnR.bottom - btnR.top) * 0.5f;
                    if (copied) {
                        res.fillBrush->SetColor(D2D1::ColorF(0.24f, 0.84f, 0.58f, 0.24f));
                    } else {
                        float fillA = btnHovered ? 0.20f : (cardHovered ? 0.12f : 0.06f);
                        res.fillBrush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, fillA));
                    }
                    ctx->FillRoundedRectangle(D2D1::RoundedRect(btnR, btnCorner, btnCorner), res.fillBrush);

                    res.fillBrush->SetColor(copied
                        ? D2D1::ColorF(0.55f, 0.96f, 0.78f, 0.36f)
                        : D2D1::ColorF(1.0f, 1.0f, 1.0f, btnHovered ? 0.28f : (cardHovered ? 0.18f : 0.10f)));
                    ctx->DrawRoundedRectangle(D2D1::RoundedRect(btnR, btnCorner, btnCorner), res.fillBrush, 0.8f);

                    const wchar_t* label = copied ? L"Copied" : L"Copy";
                    res.fillBrush->SetColor(copied
                        ? D2D1::ColorF(0.70f, 0.98f, 0.84f, 0.98f)
                        : D2D1::ColorF(0.95f, 0.97f, 1.0f, btnHovered ? 0.98f : (cardHovered ? 0.86f : 0.54f)));
                    ctx->DrawText(
                        label,
                        (UINT32)std::wcslen(label),
                        res.codeHeaderFormat,
                        D2D1::RectF(btnR.left + 9.0f, btnR.top, btnR.right, btnR.bottom),
                        res.fillBrush
                    );
                }

                // Highlighted code body
                if (blk.layout) {
                    res.fillBrush->SetColor(D2D1::ColorF(0.95f, 0.97f, 1.0f, 0.95f));
                    ctx->DrawTextLayout(
                        D2D1::Point2F(originX + blk.textOffsetX, screenTop + blk.textOffsetY),
                        blk.layout.Get(),
                        res.fillBrush,
                        D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT
                    );
                }
                break;
            }

            case BlockType::Table: {
                D2D1_RECT_F card = D2D1::RectF(originX, screenTop, originX + m_contentWidth, screenBot);
                res.fillBrush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.035f));
                ctx->FillRoundedRectangle(D2D1::RoundedRect(card, 8.0f, 8.0f), res.fillBrush);

                float cellPadX = 9.0f;
                float cellPadY = 6.0f;
                for (size_t ri = 0; ri < blk.tableRows.size(); ++ri) {
                    const auto& row = blk.tableRows[ri];
                    float rowTop = screenTop + row.y;
                    if (row.isHeader) {
                        res.fillBrush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.065f));
                        ctx->FillRoundedRectangle(
                            D2D1::RoundedRect(D2D1::RectF(originX, rowTop, originX + m_contentWidth, rowTop + row.height), 8.0f, 8.0f),
                            res.fillBrush
                        );
                    }
                    if (ri > 0) {
                        res.fillBrush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, row.isHeader ? 0.14f : 0.08f));
                        ctx->DrawLine(
                            D2D1::Point2F(originX + 1.0f, rowTop),
                            D2D1::Point2F(originX + m_contentWidth - 1.0f, rowTop),
                            res.fillBrush,
                            1.0f
                        );
                    }
                    float colX = originX;
                    for (size_t ci = 0; ci < row.cells.size(); ++ci) {
                        drawCodeChips(row.cellCodeChips[ci]);
                        if (row.cells[ci]) {
                            res.fillBrush->SetColor(D2D1::ColorF(0.95f, 0.97f, 1.0f, 0.92f));
                            ctx->DrawTextLayout(
                                D2D1::Point2F(colX + cellPadX, rowTop + cellPadY),
                                row.cells[ci].Get(),
                                res.fillBrush,
                                D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT
                            );
                        }
                        if (ci < blk.colWidths.size()) colX += blk.colWidths[ci];
                    }
                }

                res.fillBrush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.12f));
                ctx->DrawRoundedRectangle(D2D1::RoundedRect(card, 8.0f, 8.0f), res.fillBrush, 1.0f);
                break;
            }
        }
    }
}

bool MarkdownDocument::onHover(float docX, float docY) {
    int prevCodeBlock = m_hoverCodeBlock;
    int prevCopyBlock = m_hoverCopyBlock;
    std::wstring prevLinkUrl = m_hoverLinkUrl;

    m_hoverCodeBlock = -1;
    m_hoverCopyBlock = -1;
    m_hoverLinkUrl.clear();

    for (size_t i = 0; i < m_blocks.size(); ++i) {
        const auto& blk = m_blocks[i];
        if (docY < blk.y - 2.0f || docY > blk.y + blk.height + 2.0f) continue;

        if (blk.type == BlockType::CodeBlock && docX >= 0.0f && docX <= m_contentWidth) {
            m_hoverCodeBlock = (int)i;
            if (pointInRect(docX, docY, blk.copyBtnRect)) {
                m_hoverCopyBlock = (int)i;
                break;
            }
        }
        bool hitLink = false;
        for (const auto& lr : blk.linkRects) {
            if (pointInRect(docX, docY, lr.rect)) {
                m_hoverLinkUrl = lr.url;
                hitLink = true;
                break;
            }
        }
        if (hitLink) break;
    }

    return (m_hoverCodeBlock != prevCodeBlock) ||
           (m_hoverCopyBlock != prevCopyBlock) ||
           (m_hoverLinkUrl != prevLinkUrl);
}

bool MarkdownDocument::onClick(float docX, float docY, float elapsedTime, std::wstring& outCopyText, std::wstring& outOpenUrl) {
    outCopyText.clear();
    outOpenUrl.clear();

    for (auto& blk : m_blocks) {
        if (docY < blk.y - 2.0f || docY > blk.y + blk.height + 2.0f) continue;

        if (blk.type == BlockType::CodeBlock && pointInRect(docX, docY, blk.copyBtnRect)) {
            blk.copiedUntilTime = elapsedTime + 1.8f;
            outCopyText = blk.rawCode;
            return true;
        }
        for (const auto& lr : blk.linkRects) {
            if (pointInRect(docX, docY, lr.rect)) {
                outOpenUrl = lr.url;
                return true;
            }
        }
    }
    return false;
}
