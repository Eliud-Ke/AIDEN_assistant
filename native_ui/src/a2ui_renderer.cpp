#include "a2ui_renderer.h"
#include "app_state.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>

using Microsoft::WRL::ComPtr;

namespace {

constexpr int kMaxA2UIDepth = 7;

D2D1_COLOR_F toneBgColor(const std::string& tone, float alpha) {
    if (tone == "emerald") return D2D1::ColorF(0.16f, 0.78f, 0.52f, alpha);
    if (tone == "amber")   return D2D1::ColorF(0.96f, 0.68f, 0.22f, alpha);
    if (tone == "rose" || tone == "danger") return D2D1::ColorF(0.95f, 0.34f, 0.44f, alpha);
    if (tone == "sky" || tone == "primary") return D2D1::ColorF(0.28f, 0.68f, 0.98f, alpha);
    return D2D1::ColorF(1.0f, 1.0f, 1.0f, alpha * 0.65f);
}

D2D1_COLOR_F toneTextColor(const std::string& tone, float alpha = 0.96f) {
    if (tone == "emerald") return D2D1::ColorF(0.56f, 0.96f, 0.78f, alpha);
    if (tone == "amber")   return D2D1::ColorF(1.00f, 0.84f, 0.48f, alpha);
    if (tone == "rose" || tone == "danger") return D2D1::ColorF(1.00f, 0.64f, 0.70f, alpha);
    if (tone == "sky" || tone == "primary") return D2D1::ColorF(0.62f, 0.87f, 1.00f, alpha);
    return D2D1::ColorF(0.94f, 0.96f, 1.00f, alpha);
}

float measureTextH(IDWriteFactory* fac, IDWriteTextFormat* fmt, const std::wstring& txt, float maxW, float* outW = nullptr) {
    if (!fac || !fmt) {
        if (outW) *outW = 0.0f;
        return 20.0f;
    }
    std::wstring s = txt.empty() ? L" " : txt;
    ComPtr<IDWriteTextLayout> layout;
    if (SUCCEEDED(fac->CreateTextLayout(s.c_str(), (UINT32)s.size(), fmt, std::max(12.0f, maxW), 4000.0f, &layout))) {
        DWRITE_TEXT_METRICS tm{};
        if (SUCCEEDED(layout->GetMetrics(&tm))) {
            if (outW) *outW = std::ceil(tm.widthIncludingTrailingWhitespace);
            return std::max(16.0f, std::ceil(tm.height));
        }
    }
    if (outW) *outW = 40.0f;
    return 20.0f;
}

void drawLiquidCardSurface(ID2D1DeviceContext* ctx, ID2D1SolidColorBrush* brush, const D2D1_RECT_F& r, float radius) {
    // Airy frosted Liquid Glass card matching our code blocks & obsidian HUD
    brush->SetColor(D2D1::ColorF(0.06f, 0.08f, 0.13f, 0.18f));
    ctx->FillRoundedRectangle(D2D1::RoundedRect(r, radius, radius), brush);

    brush->SetColor(D2D1::ColorF(0.86f, 0.91f, 1.0f, 0.10f));
    ctx->DrawRoundedRectangle(D2D1::RoundedRect(r, radius, radius), brush, 0.85f);

    // Subtle Apple directional top/bottom specular hairline catch
    brush->SetColor(D2D1::ColorF(0.94f, 0.97f, 1.0f, 0.20f));
    ctx->DrawLine(D2D1::Point2F(r.left + radius, r.top + 0.5f), D2D1::Point2F(r.right - radius, r.top + 0.5f), brush, 0.9f);
    brush->SetColor(D2D1::ColorF(0.86f, 0.92f, 1.0f, 0.14f));
    ctx->DrawLine(D2D1::Point2F(r.left + radius, r.bottom - 0.5f), D2D1::Point2F(r.right - radius, r.bottom - 0.5f), brush, 0.9f);
}

bool ptInRect(float x, float y, const D2D1_RECT_F& r) {
    return x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
}

// =============================================================================
// Safe Zero-Eval Reactive Formula Parser (+, -, *, /, %, (), builtins)
// =============================================================================
struct FormulaTok {
    enum class Kind { Num, Str, Id, Op, LParen, RParen, Comma, End };
    Kind kind = Kind::End;
    double num = 0.0;
    std::string text;
};

class FormulaEval {
public:
    FormulaEval(const std::string& expr, const mini_json::Value& data) : m_data(data) {
        tokenize(expr);
    }

    double eval() {
        double v = parseAddSub();
        return std::isfinite(v) ? v : 0.0;
    }

private:
    void tokenize(const std::string& expr) {
        size_t i = 0;
        while (i < expr.size()) {
            char c = expr[i];
            if (std::isspace((unsigned char)c)) { ++i; continue; }
            if (c == '(') { m_toks.push_back({ FormulaTok::Kind::LParen, 0.0, "(" }); ++i; continue; }
            if (c == ')') { m_toks.push_back({ FormulaTok::Kind::RParen, 0.0, ")" }); ++i; continue; }
            if (c == ',') { m_toks.push_back({ FormulaTok::Kind::Comma, 0.0, "," }); ++i; continue; }
            if (c == '+' || c == '-' || c == '*' || c == '/' || c == '%') {
                m_toks.push_back({ FormulaTok::Kind::Op, 0.0, std::string(1, c) });
                ++i;
                continue;
            }
            if (c == '\'' || c == '"') {
                char q = c;
                ++i;
                std::string s;
                while (i < expr.size() && expr[i] != q) s.push_back(expr[i++]);
                if (i < expr.size()) ++i;
                m_toks.push_back({ FormulaTok::Kind::Str, 0.0, std::move(s) });
                continue;
            }
            if (std::isdigit((unsigned char)c) || c == '.') {
                size_t start = i;
                while (i < expr.size() && (std::isdigit((unsigned char)expr[i]) || expr[i] == '.')) ++i;
                double d = std::strtod(expr.substr(start, i - start).c_str(), nullptr);
                m_toks.push_back({ FormulaTok::Kind::Num, d, "" });
                continue;
            }
            if (std::isalpha((unsigned char)c) || c == '_' || c == '/') {
                size_t start = i;
                while (i < expr.size() && (std::isalnum((unsigned char)expr[i]) || expr[i] == '_' || expr[i] == '/' || expr[i] == '.')) ++i;
                m_toks.push_back({ FormulaTok::Kind::Id, 0.0, expr.substr(start, i - start) });
                continue;
            }
            ++i;
        }
        m_toks.push_back({ FormulaTok::Kind::End, 0.0, "" });
    }

    const FormulaTok& peek() const { return m_toks[std::min(m_pos, m_toks.size() - 1)]; }
    const FormulaTok& next() { return m_toks[std::min(m_pos++, m_toks.size() - 1)]; }

    double parseAddSub() {
        double left = parseMulDiv();
        while (peek().kind == FormulaTok::Kind::Op && (peek().text == "+" || peek().text == "-")) {
            std::string op = next().text;
            double right = parseMulDiv();
            left = (op == "+") ? (left + right) : (left - right);
        }
        return left;
    }

    double parseMulDiv() {
        double left = parseUnary();
        while (peek().kind == FormulaTok::Kind::Op && (peek().text == "*" || peek().text == "/" || peek().text == "%")) {
            std::string op = next().text;
            double right = parseUnary();
            if (op == "*") left *= right;
            else if (op == "/") left = (std::fabs(right) > 1e-12) ? (left / right) : 0.0;
            else left = (std::fabs(right) > 1e-12) ? std::fmod(left, right) : 0.0;
        }
        return left;
    }

    double parseUnary() {
        if (peek().kind == FormulaTok::Kind::Op && (peek().text == "+" || peek().text == "-")) {
            std::string op = next().text;
            double v = parseUnary();
            return (op == "-") ? -v : v;
        }
        return parsePrimary();
    }

    double callBuiltin(const std::string& fn, const std::vector<double>& numArgs, const std::vector<std::string>& strArgs) {
        if (fn == "round") {
            double x = numArgs.size() >= 1 ? numArgs[0] : 0.0;
            double d = numArgs.size() >= 2 ? numArgs[1] : 0.0;
            double p = std::pow(10.0, std::clamp(d, 0.0, 6.0));
            return std::round(x * p) / p;
        }
        if (fn == "floor") return numArgs.size() >= 1 ? std::floor(numArgs[0]) : 0.0;
        if (fn == "ceil")  return numArgs.size() >= 1 ? std::ceil(numArgs[0]) : 0.0;
        if (fn == "abs")   return numArgs.size() >= 1 ? std::fabs(numArgs[0]) : 0.0;
        if (fn == "min")   return numArgs.size() >= 2 ? std::min(numArgs[0], numArgs[1]) : (numArgs.empty() ? 0.0 : numArgs[0]);
        if (fn == "max")   return numArgs.size() >= 2 ? std::max(numArgs[0], numArgs[1]) : (numArgs.empty() ? 0.0 : numArgs[0]);
        if (fn == "pow")   return numArgs.size() >= 2 ? std::pow(numArgs[0], numArgs[1]) : 0.0;
        if (fn == "clamp") {
            if (numArgs.size() >= 3) return std::clamp(numArgs[0], numArgs[1], numArgs[2]);
            return numArgs.empty() ? 0.0 : numArgs[0];
        }
        if (fn == "countTrue" || fn == "countKeys" || fn == "pctTrue") {
            std::string prefix = strArgs.empty() ? "" : strArgs[0];
            int total = 0;
            int trues = 0;
            if (m_data.isObject()) {
                for (const auto& kv : m_data.objVal) {
                    if (!prefix.empty() && kv.first.rfind(prefix, 0) != 0) continue;
                    if (fn == "countKeys") {
                        ++total;
                    } else if (kv.second.isBool()) {
                        ++total;
                        if (kv.second.boolVal) ++trues;
                    }
                }
            }
            if (fn == "countKeys") return (double)total;
            if (fn == "countTrue") return (double)trues;
            return (total > 0) ? std::round((double)trues * 100.0 / (double)total) : 0.0;
        }
        return 0.0;
    }

    double parsePrimary() {
        const FormulaTok& t = peek();
        if (t.kind == FormulaTok::Kind::Num) {
            double v = t.num;
            next();
            return v;
        }
        if (t.kind == FormulaTok::Kind::LParen) {
            next();
            double v = parseAddSub();
            if (peek().kind == FormulaTok::Kind::RParen) next();
            return v;
        }
        if (t.kind == FormulaTok::Kind::Id) {
            std::string id = next().text;
            if (peek().kind == FormulaTok::Kind::LParen) {
                next(); // '('
                std::vector<double> numArgs;
                std::vector<std::string> strArgs;
                while (peek().kind != FormulaTok::Kind::RParen && peek().kind != FormulaTok::Kind::End) {
                    if (peek().kind == FormulaTok::Kind::Str) {
                        strArgs.push_back(next().text);
                        numArgs.push_back(0.0);
                    } else {
                        numArgs.push_back(parseAddSub());
                        strArgs.push_back("");
                    }
                    if (peek().kind == FormulaTok::Kind::Comma) next();
                    else break;
                }
                if (peek().kind == FormulaTok::Kind::RParen) next();
                return callBuiltin(id, numArgs, strArgs);
            }
            // Variable lookup in dataModel (supports key or /key/sub)
            std::string clean = id;
            if (!clean.empty() && clean[0] == '/') clean.erase(clean.begin());
            const mini_json::Value* val = m_data.get(clean);
            if (!val && m_data.isObject()) {
                // Walk '/' path
                const mini_json::Value* cur = &m_data;
                size_t p = 0;
                while (p < clean.size() && cur) {
                    size_t sl = clean.find('/', p);
                    std::string seg = (sl == std::string::npos) ? clean.substr(p) : clean.substr(p, sl - p);
                    cur = cur->get(seg);
                    if (sl == std::string::npos) break;
                    p = sl + 1;
                }
                val = cur;
            }
            return val ? val->asNumber(0.0) : 0.0;
        }
        next();
        return 0.0;
    }

    const mini_json::Value& m_data;
    std::vector<FormulaTok> m_toks;
    size_t m_pos = 0;
};

} // namespace

void A2UISurfaceHost::clear() {
    m_surfaces.clear();
    m_hits.clear();
    m_totalHeight = 0.0f;
    m_hoverHitIdx = -1;
    m_draggingSliderIdx = -1;
    m_focusedFieldKey.clear();
    m_focusedSurfaceIdx = -1;
    m_focusedBindPath.clear();
}

const mini_json::Value* A2UISurfaceHost::getPointer(const mini_json::Value& root, const std::string& ptr) {
    if (ptr.empty()) return nullptr;
    std::string clean = ptr;
    while (!clean.empty() && clean[0] == '/') clean.erase(clean.begin());
    if (clean.empty()) return &root;
    if (const mini_json::Value* direct = root.get(clean)) return direct;

    const mini_json::Value* cur = &root;
    size_t p = 0;
    while (p < clean.size() && cur) {
        size_t sl = clean.find('/', p);
        std::string seg = (sl == std::string::npos) ? clean.substr(p) : clean.substr(p, sl - p);
        cur = cur->get(seg);
        if (sl == std::string::npos) break;
        p = sl + 1;
    }
    return cur;
}

void A2UISurfaceHost::setPointer(mini_json::Value& root, const std::string& ptr, const mini_json::Value& val) {
    if (ptr.empty()) return;
    if (!root.isObject()) root = mini_json::Value::makeObject();
    std::string clean = ptr;
    while (!clean.empty() && clean[0] == '/') clean.erase(clean.begin());
    if (clean.empty()) return;

    mini_json::Value* cur = &root;
    size_t p = 0;
    while (p < clean.size()) {
        size_t sl = clean.find('/', p);
        if (sl == std::string::npos) {
            cur->objVal[clean.substr(p)] = val;
            return;
        }
        std::string seg = clean.substr(p, sl - p);
        auto& next = cur->objVal[seg];
        if (!next.isObject()) next = mini_json::Value::makeObject();
        cur = &next;
        p = sl + 1;
    }
}

double A2UISurfaceHost::evalFormula(const std::string& expr, const mini_json::Value& data) {
    FormulaEval ev(expr, data);
    return ev.eval();
}

void A2UISurfaceHost::recomputeSurface(Surface& surf) {
    surf.resolvedModel = surf.dataModel;
    if (!surf.resolvedModel.isObject()) {
        surf.resolvedModel = mini_json::Value::makeObject();
    }
    for (const auto& kv : surf.computed) {
        const auto& spec = kv.second;
        double num = evalFormula(spec.expr, surf.resolvedModel);
        if (spec.decimals >= 0 || !spec.prefix.empty() || !spec.suffix.empty()) {
            char buf[64];
            if (spec.decimals >= 0) {
                std::snprintf(buf, sizeof(buf), "%.*f", std::clamp(spec.decimals, 0, 6), num);
            } else {
                std::snprintf(buf, sizeof(buf), "%s", mini_json::Value::numberToString(num).c_str());
            }
            std::string formatted = spec.prefix + buf + spec.suffix;
            surf.resolvedModel.objVal[kv.first] = mini_json::Value::makeString(formatted);
        } else {
            surf.resolvedModel.objVal[kv.first] = mini_json::Value::makeNumber(num);
        }
    }
}

std::string A2UISurfaceHost::resolveStringProp(const Surface& surf, const mini_json::Value& props, const std::string& key, const std::string& def) {
    const mini_json::Value* v = props.get(key);
    if (!v) return def;

    if (v->isObject() && v->has("path")) {
        const mini_json::Value* bound = getPointer(surf.resolvedModel, v->getString("path"));
        return bound ? bound->asString() : def;
    }

    std::string s = v->asString();
    // Interpolate {{/key}} or {{key}} templates
    size_t pos = 0;
    while ((pos = s.find("{{", pos)) != std::string::npos) {
        size_t close = s.find("}}", pos + 2);
        if (close == std::string::npos) break;
        std::string rawPath = s.substr(pos + 2, close - (pos + 2));
        while (!rawPath.empty() && rawPath.front() == ' ') rawPath.erase(rawPath.begin());
        while (!rawPath.empty() && rawPath.back() == ' ') rawPath.pop_back();
        const mini_json::Value* bound = getPointer(surf.resolvedModel, rawPath);
        std::string repl = bound ? bound->asString() : "";
        s.replace(pos, (close + 2) - pos, repl);
        pos += repl.size();
    }
    return s;
}

double A2UISurfaceHost::resolveNumberProp(const Surface& surf, const mini_json::Value& props, const std::string& key, double def) {
    const mini_json::Value* v = props.get(key);
    if (!v) return def;
    if (v->isObject() && v->has("path")) {
        const mini_json::Value* bound = getPointer(surf.resolvedModel, v->getString("path"));
        return bound ? bound->asNumber(def) : def;
    }
    if (v->isString() && v->strVal.find("{{") != std::string::npos) {
        std::string resolved = resolveStringProp(surf, props, key, "");
        char* end = nullptr;
        double d = std::strtod(resolved.c_str(), &end);
        if (end && end != resolved.c_str()) return d;
        return def;
    }
    return v->asNumber(def);
}

bool A2UISurfaceHost::resolveBoolProp(const Surface& surf, const mini_json::Value& props, const std::string& key, bool def) {
    const mini_json::Value* v = props.get(key);
    if (!v) return def;
    if (v->isObject() && v->has("path")) {
        const mini_json::Value* bound = getPointer(surf.resolvedModel, v->getString("path"));
        return bound ? bound->asBool() : def;
    }
    if (v->isString() && !v->strVal.empty() && v->strVal[0] == '/') {
        const mini_json::Value* bound = getPointer(surf.resolvedModel, v->strVal);
        return bound ? bound->asBool() : def;
    }
    return v->asBool();
}

bool A2UISurfaceHost::addSurfaceJson(const std::string& utf8Json, float contentWidth, const A2UIResources& res) {
    mini_json::Value root;
    if (!mini_json::parse(utf8Json, root) || !root.isObject()) return false;

    const mini_json::Value* updComps = root.get("updateComponents");
    if (!updComps || !updComps->isObject()) return false;
    const mini_json::Value* compArr = updComps->get("components");
    if (!compArr || !compArr->isArray() || compArr->arrVal.empty()) return false;

    Surface surf;
    if (const mini_json::Value* cs = root.get("createSurface")) {
        surf.surfaceId = cs->getString("surfaceId", "");
    }
    if (surf.surfaceId.empty()) {
        surf.surfaceId = updComps->getString("surfaceId", "s_a2ui");
    }
    surf.rootId = updComps->getString("rootId", "root");

    if (const mini_json::Value* udm = root.get("updateDataModel")) {
        if (const mini_json::Value* d = udm->get("data"); d && d->isObject()) {
            surf.dataModel = *d;
        }
    }

    if (const mini_json::Value* compObj = root.get("computed"); compObj && compObj->isObject()) {
        for (const auto& kv : compObj->objVal) {
            ComputedSpec spec;
            if (kv.second.isString()) {
                spec.expr = kv.second.strVal;
            } else if (kv.second.isObject()) {
                spec.expr = kv.second.getString("expr");
                spec.prefix = kv.second.getString("prefix");
                spec.suffix = kv.second.getString("suffix");
                if (kv.second.has("decimals")) {
                    spec.decimals = (int)kv.second.getNumber("decimals", -1);
                }
            }
            if (!spec.expr.empty()) {
                surf.computed[kv.first] = std::move(spec);
            }
        }
    }

    for (const auto& item : compArr->arrVal) {
        if (!item.isObject()) continue;
        NodeDef nd;
        nd.id = item.getString("id");
        nd.component = item.getString("component");
        if (nd.id.empty() || nd.component.empty()) continue;
        if (const mini_json::Value* p = item.get("props"); p && p->isObject()) {
            nd.props = *p;
        } else {
            nd.props = mini_json::Value::makeObject();
        }
        if (const mini_json::Value* ch = item.get("children"); ch && ch->isArray()) {
            for (const auto& cid : ch->arrVal) {
                if (cid.isString() && !cid.strVal.empty()) nd.children.push_back(cid.strVal);
            }
        }
        surf.nodes[nd.id] = std::move(nd);
    }

    if (surf.nodes.empty()) return false;
    if (surf.nodes.find(surf.rootId) == surf.nodes.end()) {
        surf.rootId = surf.nodes.begin()->first;
    }

    recomputeSurface(surf);

    // Update existing surface with same ID or append (max 2)
    bool replaced = false;
    for (auto& existing : m_surfaces) {
        if (existing.surfaceId == surf.surfaceId) {
            existing = std::move(surf);
            replaced = true;
            break;
        }
    }
    if (!replaced) {
        if (m_surfaces.size() >= 2) m_surfaces.erase(m_surfaces.begin());
        m_surfaces.push_back(std::move(surf));
    }

    relayout(contentWidth, res);
    return true;
}

float A2UISurfaceHost::measureNode(
    const Surface& surf,
    const std::string& nodeId,
    float availW,
    const A2UIResources& res,
    int depth
) const {
    if (depth > kMaxA2UIDepth) return 0.0f;
    auto it = surf.nodes.find(nodeId);
    if (it == surf.nodes.end()) return 0.0f;
    const NodeDef& nd = it->second;
    const std::string& comp = nd.component;

    if (comp == "Card") {
        constexpr float kPad = 14.0f;
        float gap = (float)nd.props.getNumber("gap", 9.0);
        float innerW = std::max(40.0f, availW - kPad * 2.0f);
        float h = kPad * 2.0f;
        int valid = 0;
        for (const auto& cid : nd.children) {
            float ch = measureNode(surf, cid, innerW, res, depth + 1);
            if (ch > 0.0f) {
                if (valid > 0) h += gap;
                h += ch;
                ++valid;
            }
        }
        return std::max(36.0f, h);
    }

    if (comp == "Column") {
        float gap = (float)nd.props.getNumber("gap", 8.0);
        float h = 0.0f;
        int valid = 0;
        for (const auto& cid : nd.children) {
            float ch = measureNode(surf, cid, availW, res, depth + 1);
            if (ch > 0.0f) {
                if (valid > 0) h += gap;
                h += ch;
                ++valid;
            }
        }
        return h;
    }

    if (comp == "Row") {
        if (nd.children.empty()) return 0.0f;
        float gap = (float)nd.props.getNumber("gap", 8.0);
        size_t n = nd.children.size();
        bool spread = nd.props.getBool("spread", false);
        float maxH = 0.0f;
        if (spread && n == 2) {
            // Right child (often Badge) gets compact width, left gets remainder
            float rightW = std::min(150.0f, availW * 0.36f);
            float leftW = std::max(40.0f, availW - rightW - gap);
            maxH = std::max(
                measureNode(surf, nd.children[0], leftW, res, depth + 1),
                measureNode(surf, nd.children[1], rightW, res, depth + 1)
            );
        } else {
            float colW = std::max(36.0f, (availW - gap * (float)(n - 1)) / (float)n);
            for (const auto& cid : nd.children) {
                maxH = std::max(maxH, measureNode(surf, cid, colW, res, depth + 1));
            }
        }
        return maxH;
    }

    if (comp == "Text") {
        std::string variant = nd.props.getString("variant", "body");
        std::wstring txt = utf8_to_wide(resolveStringProp(surf, nd.props, "text"));
        IDWriteTextFormat* fmt = res.bodyFormat;
        if (variant == "title") fmt = res.titleFormat;
        else if (variant == "caption") fmt = res.captionFormat;
        else if (variant == "mono") fmt = res.monoFormat;
        return measureTextH(res.dwriteFactory, fmt, txt, availW);
    }

    if (comp == "Badge") return 24.0f;
    if (comp == "Divider") return 1.0f;
    if (comp == "Button") return 36.0f;
    if (comp == "TextField") {
        std::string label = resolveStringProp(surf, nd.props, "label");
        return (label.empty() ? 0.0f : 20.0f) + 38.0f;
    }
    if (comp == "CheckBox") {
        std::wstring lbl = utf8_to_wide(resolveStringProp(surf, nd.props, "label"));
        float th = measureTextH(res.dwriteFactory, res.bodyFormat, lbl, std::max(40.0f, availW - 30.0f));
        return std::max(26.0f, th + 4.0f);
    }
    if (comp == "ChoiceChips") {
        std::string label = resolveStringProp(surf, nd.props, "label");
        float h = label.empty() ? 0.0f : 20.0f;
        float curX = 0.0f;
        int rows = 1;
        if (const mini_json::Value* opts = nd.props.get("options"); opts && opts->isArray()) {
            for (const auto& opt : opts->arrVal) {
                std::wstring lbl = utf8_to_wide(opt.isObject() ? opt.getString("label", opt.getString("value")) : opt.asString());
                float tw = 0.0f;
                measureTextH(res.dwriteFactory, res.captionFormat, lbl, 300.0f, &tw);
                float chipW = tw + 24.0f;
                if (curX > 0.0f && curX + chipW > availW) {
                    ++rows;
                    curX = chipW + 7.0f;
                } else {
                    curX += chipW + 7.0f;
                }
            }
        }
        return h + (float)rows * 30.0f + (float)(rows - 1) * 6.0f;
    }
    if (comp == "Slider") return 46.0f;
    if (comp == "Metric") {
        std::string sub = resolveStringProp(surf, nd.props, "sub");
        return sub.empty() ? 64.0f : 80.0f;
    }
    if (comp == "Progress") {
        std::string lbl = resolveStringProp(surf, nd.props, "label");
        return lbl.empty() ? 14.0f : 32.0f;
    }
    if (comp == "ListItem") {
        std::wstring left = utf8_to_wide(resolveStringProp(surf, nd.props, "left"));
        float th = measureTextH(res.dwriteFactory, res.bodyFormat, left, std::max(60.0f, availW - 95.0f));
        return std::max(30.0f, th + 10.0f);
    }
    if (comp == "Tabs") {
        float h = 34.0f;
        if (const mini_json::Value* tabs = nd.props.get("tabs"); tabs && tabs->isArray() && !tabs->arrVal.empty()) {
            std::string bind = nd.props.getString("bind");
            std::string activeId;
            if (!bind.empty()) {
                if (const mini_json::Value* bv = getPointer(surf.resolvedModel, bind)) activeId = bv->asString();
            }
            std::string activeChildId;
            for (const auto& t : tabs->arrVal) {
                std::string tid = t.getString("id");
                if (activeId.empty() || tid == activeId) {
                    activeChildId = t.getString("childId");
                    if (!activeId.empty()) break;
                }
            }
            if (activeChildId.empty()) activeChildId = tabs->arrVal[0].getString("childId");
            if (!activeChildId.empty()) {
                float ch = measureNode(surf, activeChildId, availW, res, depth + 1);
                if (ch > 0.0f) h += 10.0f + ch;
            }
        }
        return h;
    }

    return 0.0f;
}

void A2UISurfaceHost::layoutAndCollectHits(
    int surfIdx,
    const Surface& surf,
    const std::string& nodeId,
    float x,
    float y,
    float w,
    const A2UIResources& res,
    int depth
) {
    if (depth > kMaxA2UIDepth) return;
    auto it = surf.nodes.find(nodeId);
    if (it == surf.nodes.end()) return;
    const NodeDef& nd = it->second;
    const std::string& comp = nd.component;

    if (comp == "Card") {
        constexpr float kPad = 14.0f;
        float gap = (float)nd.props.getNumber("gap", 9.0);
        float innerW = std::max(40.0f, w - kPad * 2.0f);
        float curY = y + kPad;
        int valid = 0;
        for (const auto& cid : nd.children) {
            float ch = measureNode(surf, cid, innerW, res, depth + 1);
            if (ch > 0.0f) {
                if (valid > 0) curY += gap;
                layoutAndCollectHits(surfIdx, surf, cid, x + kPad, curY, innerW, res, depth + 1);
                curY += ch;
                ++valid;
            }
        }
        return;
    }

    if (comp == "Column") {
        float gap = (float)nd.props.getNumber("gap", 8.0);
        float curY = y;
        int valid = 0;
        for (const auto& cid : nd.children) {
            float ch = measureNode(surf, cid, w, res, depth + 1);
            if (ch > 0.0f) {
                if (valid > 0) curY += gap;
                layoutAndCollectHits(surfIdx, surf, cid, x, curY, w, res, depth + 1);
                curY += ch;
                ++valid;
            }
        }
        return;
    }

    if (comp == "Row") {
        if (nd.children.empty()) return;
        float gap = (float)nd.props.getNumber("gap", 8.0);
        size_t n = nd.children.size();
        bool spread = nd.props.getBool("spread", false);
        if (spread && n == 2) {
            float rightW = std::min(150.0f, w * 0.36f);
            float leftW = std::max(40.0f, w - rightW - gap);
            layoutAndCollectHits(surfIdx, surf, nd.children[0], x, y, leftW, res, depth + 1);
            layoutAndCollectHits(surfIdx, surf, nd.children[1], x + leftW + gap, y, rightW, res, depth + 1);
        } else {
            float colW = std::max(36.0f, (w - gap * (float)(n - 1)) / (float)n);
            float curX = x;
            for (const auto& cid : nd.children) {
                layoutAndCollectHits(surfIdx, surf, cid, curX, y, colW, res, depth + 1);
                curX += colW + gap;
            }
        }
        return;
    }

    if (comp == "Button") {
        HitControl hc;
        hc.kind = HitControl::Kind::Button;
        hc.surfaceIdx = surfIdx;
        hc.nodeId = nd.id;
        hc.actionId = nd.props.getString("actionId");
        hc.labelStr = resolveStringProp(surf, nd.props, "label", "Action");
        hc.copyText = resolveStringProp(surf, nd.props, "copyText");
        hc.prefillText = resolveStringProp(surf, nd.props, "clientPrefill");
        hc.resolvedLabel = nd.props.getString("resolvedLabel");
        hc.resolvedTone = nd.props.getString("resolvedTone");
        hc.lockOnClick = nd.props.getBool("lockOnClick", false);
        hc.disabled = resolveBoolProp(surf, nd.props, "disableWhen", false);
        hc.rect = D2D1::RectF(x, y, x + w, y + 36.0f);
        m_hits.push_back(std::move(hc));
        return;
    }

    if (comp == "CheckBox") {
        float h = measureNode(surf, nodeId, w, res, depth);
        HitControl hc;
        hc.kind = HitControl::Kind::CheckBox;
        hc.surfaceIdx = surfIdx;
        hc.nodeId = nd.id;
        hc.bindPath = nd.props.getString("bind");
        hc.disabled = resolveBoolProp(surf, nd.props, "disableWhen", false);
        hc.rect = D2D1::RectF(x, y, x + w, y + h);
        m_hits.push_back(std::move(hc));
        return;
    }

    if (comp == "Slider") {
        HitControl hc;
        hc.kind = HitControl::Kind::Slider;
        hc.surfaceIdx = surfIdx;
        hc.nodeId = nd.id;
        hc.bindPath = nd.props.getString("bind");
        hc.sliderMin = nd.props.getNumber("min", 0.0);
        hc.sliderMax = nd.props.getNumber("max", 100.0);
        hc.sliderStep = std::max(1e-6, nd.props.getNumber("step", 1.0));
        hc.disabled = resolveBoolProp(surf, nd.props, "disableWhen", false);
        hc.rect = D2D1::RectF(x, y + 18.0f, x + w, y + 46.0f);
        hc.trackRect = D2D1::RectF(x + 8.0f, y + 30.0f, x + w - 8.0f, y + 36.0f);
        m_hits.push_back(std::move(hc));
        return;
    }

    if (comp == "TextField") {
        std::string label = resolveStringProp(surf, nd.props, "label");
        float topY = y + (label.empty() ? 0.0f : 20.0f);
        HitControl hc;
        hc.kind = HitControl::Kind::TextField;
        hc.surfaceIdx = surfIdx;
        hc.nodeId = nd.id;
        hc.bindPath = nd.props.getString("bind");
        hc.disabled = resolveBoolProp(surf, nd.props, "disableWhen", false);
        hc.rect = D2D1::RectF(x, topY, x + w, topY + 38.0f);
        m_hits.push_back(std::move(hc));
        return;
    }

    if (comp == "ChoiceChips") {
        std::string label = resolveStringProp(surf, nd.props, "label");
        float curX = x;
        float curY = y + (label.empty() ? 0.0f : 20.0f);
        bool disabled = resolveBoolProp(surf, nd.props, "disableWhen", false);
        std::string bind = nd.props.getString("bind");
        std::string actionId = nd.props.getString("actionId");

        if (const mini_json::Value* opts = nd.props.get("options"); opts && opts->isArray()) {
            for (const auto& opt : opts->arrVal) {
                std::string valStr = opt.isObject() ? opt.getString("value", opt.getString("label")) : opt.asString();
                std::string lblStr = opt.isObject() ? opt.getString("label", valStr) : valStr;
                float tw = 0.0f;
                measureTextH(res.dwriteFactory, res.captionFormat, utf8_to_wide(lblStr), 300.0f, &tw);
                float chipW = tw + 24.0f;
                if (curX > x && curX + chipW > x + w) {
                    curX = x;
                    curY += 36.0f;
                }
                HitControl hc;
                hc.kind = HitControl::Kind::Chip;
                hc.surfaceIdx = surfIdx;
                hc.nodeId = nd.id;
                hc.bindPath = bind;
                hc.actionId = actionId;
                hc.valueStr = valStr;
                hc.labelStr = lblStr;
                hc.disabled = disabled;
                hc.rect = D2D1::RectF(curX, curY, curX + chipW, curY + 30.0f);
                m_hits.push_back(std::move(hc));
                curX += chipW + 7.0f;
            }
        }
        return;
    }

    if (comp == "Tabs") {
        if (const mini_json::Value* tabs = nd.props.get("tabs"); tabs && tabs->isArray() && !tabs->arrVal.empty()) {
            std::string bind = nd.props.getString("bind");
            size_t cnt = tabs->arrVal.size();
            float tabW = (w - 6.0f) / (float)cnt;
            std::string activeId;
            if (!bind.empty()) {
                if (const mini_json::Value* bv = getPointer(surf.resolvedModel, bind)) activeId = bv->asString();
            }
            if (activeId.empty()) activeId = tabs->arrVal[0].getString("id");

            std::string activeChildId;
            for (size_t i = 0; i < cnt; ++i) {
                const auto& t = tabs->arrVal[i];
                std::string tid = t.getString("id");
                if (tid == activeId) activeChildId = t.getString("childId");
                HitControl hc;
                hc.kind = HitControl::Kind::Tab;
                hc.surfaceIdx = surfIdx;
                hc.nodeId = nd.id;
                hc.bindPath = bind;
                hc.valueStr = tid;
                hc.rect = D2D1::RectF(x + 3.0f + (float)i * tabW, y + 3.0f, x + 3.0f + (float)(i + 1) * tabW, y + 31.0f);
                m_hits.push_back(std::move(hc));
            }
            if (!activeChildId.empty()) {
                layoutAndCollectHits(surfIdx, surf, activeChildId, x, y + 44.0f, w, res, depth + 1);
            }
        }
        return;
    }
}

void A2UISurfaceHost::relayout(float contentWidth, const A2UIResources& res) {
    m_contentWidth = std::max(140.0f, contentWidth);
    m_hits.clear();
    m_totalHeight = 0.0f;

    float curY = 0.0f;
    for (size_t i = 0; i < m_surfaces.size(); ++i) {
        auto& surf = m_surfaces[i];
        recomputeSurface(surf);
        if (i > 0) curY += 10.0f;
        surf.y = curY;
        surf.height = measureNode(surf, surf.rootId, m_contentWidth, res, 0);
        layoutAndCollectHits((int)i, surf, surf.rootId, 0.0f, surf.y, m_contentWidth, res, 0);
        curY += surf.height;
    }
    m_totalHeight = curY;
}

void A2UISurfaceHost::drawNode(
    ID2D1DeviceContext* ctx,
    int surfIdx,
    const Surface& surf,
    const std::string& nodeId,
    float x,
    float y,
    float w,
    const A2UIResources& res,
    float elapsedTime,
    int depth
) const {
    if (depth > kMaxA2UIDepth) return;
    auto it = surf.nodes.find(nodeId);
    if (it == surf.nodes.end()) return;
    const NodeDef& nd = it->second;
    const std::string& comp = nd.component;
    auto* brush = res.brush;

    auto isHovered = [&](HitControl::Kind k, const std::string& val = "") -> bool {
        if (m_hoverHitIdx < 0 || m_hoverHitIdx >= (int)m_hits.size()) return false;
        const auto& h = m_hits[m_hoverHitIdx];
        return h.kind == k && h.surfaceIdx == surfIdx && h.nodeId == nodeId && (val.empty() || h.valueStr == val);
    };

    if (comp == "Card") {
        float h = measureNode(surf, nodeId, w, res, depth);
        drawLiquidCardSurface(ctx, brush, D2D1::RectF(x, y, x + w, y + h), 15.0f);

        constexpr float kPad = 14.0f;
        float gap = (float)nd.props.getNumber("gap", 9.0);
        float innerW = std::max(40.0f, w - kPad * 2.0f);
        float curY = y + kPad;
        int valid = 0;
        for (const auto& cid : nd.children) {
            float ch = measureNode(surf, cid, innerW, res, depth + 1);
            if (ch > 0.0f) {
                if (valid > 0) curY += gap;
                drawNode(ctx, surfIdx, surf, cid, x + kPad, curY, innerW, res, elapsedTime, depth + 1);
                curY += ch;
                ++valid;
            }
        }
        return;
    }

    if (comp == "Column") {
        float gap = (float)nd.props.getNumber("gap", 8.0);
        float curY = y;
        int valid = 0;
        for (const auto& cid : nd.children) {
            float ch = measureNode(surf, cid, w, res, depth + 1);
            if (ch > 0.0f) {
                if (valid > 0) curY += gap;
                drawNode(ctx, surfIdx, surf, cid, x, curY, w, res, elapsedTime, depth + 1);
                curY += ch;
                ++valid;
            }
        }
        return;
    }

    if (comp == "Row") {
        if (nd.children.empty()) return;
        float gap = (float)nd.props.getNumber("gap", 8.0);
        size_t n = nd.children.size();
        bool spread = nd.props.getBool("spread", false);
        if (spread && n == 2) {
            float rightW = std::min(150.0f, w * 0.36f);
            float leftW = std::max(40.0f, w - rightW - gap);
            drawNode(ctx, surfIdx, surf, nd.children[0], x, y, leftW, res, elapsedTime, depth + 1);
            // Right-align badge if second child is Badge
            auto rit = surf.nodes.find(nd.children[1]);
            if (rit != surf.nodes.end() && rit->second.component == "Badge") {
                std::wstring bt = utf8_to_wide(resolveStringProp(surf, rit->second.props, "text"));
                float bw = 0.0f;
                measureTextH(res.dwriteFactory, res.captionFormat, bt, rightW, &bw);
                float pillW = std::min(rightW, bw + 20.0f);
                drawNode(ctx, surfIdx, surf, nd.children[1], x + w - pillW, y, pillW, res, elapsedTime, depth + 1);
            } else {
                drawNode(ctx, surfIdx, surf, nd.children[1], x + leftW + gap, y, rightW, res, elapsedTime, depth + 1);
            }
        } else {
            float colW = std::max(36.0f, (w - gap * (float)(n - 1)) / (float)n);
            float curX = x;
            for (const auto& cid : nd.children) {
                drawNode(ctx, surfIdx, surf, cid, curX, y, colW, res, elapsedTime, depth + 1);
                curX += colW + gap;
            }
        }
        return;
    }

    if (comp == "Text") {
        std::string variant = nd.props.getString("variant", "body");
        std::wstring txt = utf8_to_wide(resolveStringProp(surf, nd.props, "text"));
        IDWriteTextFormat* fmt = res.bodyFormat;
        D2D1_COLOR_F col = D2D1::ColorF(0.95f, 0.97f, 1.0f, 0.94f);
        if (variant == "title") {
            fmt = res.titleFormat;
            col = D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.99f);
        } else if (variant == "subtitle") {
            col = D2D1::ColorF(0.86f, 0.90f, 0.96f, 0.78f);
        } else if (variant == "caption") {
            fmt = res.captionFormat;
            col = D2D1::ColorF(0.82f, 0.86f, 0.94f, 0.64f);
        } else if (variant == "mono") {
            fmt = res.monoFormat;
            col = D2D1::ColorF(0.56f, 0.86f, 1.0f, 0.95f);
        }
        brush->SetColor(col);
        float h = measureTextH(res.dwriteFactory, fmt, txt, w);
        ctx->DrawText(txt.c_str(), (UINT32)txt.size(), fmt, D2D1::RectF(x, y, x + w, y + h + 4.0f), brush, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
        return;
    }

    if (comp == "Badge") {
        std::wstring txt = utf8_to_wide(resolveStringProp(surf, nd.props, "text"));
        std::string tone = resolveStringProp(surf, nd.props, "tone", "sky");
        float tw = 0.0f;
        measureTextH(res.dwriteFactory, res.captionFormat, txt, w, &tw);
        float pillW = std::min(w, tw + 20.0f);
        D2D1_RECT_F r = D2D1::RectF(x, y, x + pillW, y + 24.0f);

        brush->SetColor(toneBgColor(tone, 0.22f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(r, 12.0f, 12.0f), brush);
        brush->SetColor(toneBgColor(tone, 0.48f));
        ctx->DrawRoundedRectangle(D2D1::RoundedRect(r, 12.0f, 12.0f), brush, 0.9f);

        brush->SetColor(toneTextColor(tone, 0.98f));
        ctx->DrawText(txt.c_str(), (UINT32)txt.size(), res.captionFormat, D2D1::RectF(r.left + 10.0f, r.top + 3.5f, r.right - 6.0f, r.bottom), brush, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
        return;
    }

    if (comp == "Divider") {
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.12f));
        ctx->DrawLine(D2D1::Point2F(x, y + 0.5f), D2D1::Point2F(x + w, y + 0.5f), brush, 1.0f);
        return;
    }

    if (comp == "Button") {
        bool disabled = resolveBoolProp(surf, nd.props, "disableWhen", false);
        bool hovered = !disabled && isHovered(HitControl::Kind::Button);
        std::string variant = nd.props.getString("variant", "primary");
        std::string label = resolveStringProp(surf, nd.props, "label", "Action");

        auto rlIt = surf.buttonResolvedLabel.find(nd.id);
        if (rlIt != surf.buttonResolvedLabel.end() && !rlIt->second.empty()) label = rlIt->second;
        auto rtIt = surf.buttonResolvedTone.find(nd.id);
        if (rtIt != surf.buttonResolvedTone.end() && !rtIt->second.empty()) variant = rtIt->second;

        D2D1_RECT_F r = D2D1::RectF(x, y, x + w, y + 36.0f);
        float fillA = disabled ? 0.10f : (hovered ? 0.34f : 0.22f);
        float borderA = disabled ? 0.16f : (hovered ? 0.58f : 0.36f);
        if (variant == "ghost") {
            brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, hovered ? 0.16f : 0.08f));
        } else {
            brush->SetColor(toneBgColor(variant, fillA));
        }
        ctx->FillRoundedRectangle(D2D1::RoundedRect(r, 11.0f, 11.0f), brush);

        brush->SetColor(variant == "ghost" ? D2D1::ColorF(1.0f, 1.0f, 1.0f, hovered ? 0.28f : 0.14f) : toneBgColor(variant, borderA));
        ctx->DrawRoundedRectangle(D2D1::RoundedRect(r, 11.0f, 11.0f), brush, 1.0f);

        std::wstring wLbl = utf8_to_wide(label);
        float tw = 0.0f;
        float th = measureTextH(res.dwriteFactory, res.bodyFormat, wLbl, w - 16.0f, &tw);
        float tx = r.left + std::max(8.0f, (w - tw) * 0.5f);
        float ty = r.top + std::max(4.0f, (36.0f - th) * 0.5f);
        brush->SetColor(variant == "ghost"
            ? D2D1::ColorF(0.95f, 0.97f, 1.0f, disabled ? 0.45f : 0.94f)
            : toneTextColor(variant, disabled ? 0.50f : 0.98f));
        ctx->DrawText(wLbl.c_str(), (UINT32)wLbl.size(), res.bodyFormat, D2D1::RectF(tx, ty, r.right - 6.0f, r.bottom), brush, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
        return;
    }

    if (comp == "CheckBox") {
        std::string bind = nd.props.getString("bind");
        bool checked = false;
        if (!bind.empty()) {
            if (const mini_json::Value* bv = getPointer(surf.resolvedModel, bind)) checked = bv->asBool();
        }
        bool strike = nd.props.getBool("strikeOnCheck", false);
        bool hovered = isHovered(HitControl::Kind::CheckBox);

        D2D1_RECT_F box = D2D1::RectF(x, y + 3.0f, x + 20.0f, y + 23.0f);
        if (checked) {
            brush->SetColor(D2D1::ColorF(0.24f, 0.80f, 0.58f, 0.34f));
            ctx->FillRoundedRectangle(D2D1::RoundedRect(box, 6.0f, 6.0f), brush);
            brush->SetColor(D2D1::ColorF(0.45f, 0.94f, 0.74f, 0.85f));
            ctx->DrawRoundedRectangle(D2D1::RoundedRect(box, 6.0f, 6.0f), brush, 1.1f);
            // Checkmark
            ctx->DrawLine(D2D1::Point2F(box.left + 4.8f, box.top + 10.2f), D2D1::Point2F(box.left + 8.6f, box.top + 14.0f), brush, 1.9f);
            ctx->DrawLine(D2D1::Point2F(box.left + 8.6f, box.top + 14.0f), D2D1::Point2F(box.left + 15.2f, box.top + 6.4f), brush, 1.9f);
        } else {
            brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, hovered ? 0.14f : 0.06f));
            ctx->FillRoundedRectangle(D2D1::RoundedRect(box, 6.0f, 6.0f), brush);
            brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, hovered ? 0.44f : 0.24f));
            ctx->DrawRoundedRectangle(D2D1::RoundedRect(box, 6.0f, 6.0f), brush, 1.0f);
        }

        std::wstring lbl = utf8_to_wide(resolveStringProp(surf, nd.props, "label"));
        ComPtr<IDWriteTextLayout> tl;
        if (SUCCEEDED(res.dwriteFactory->CreateTextLayout(lbl.c_str(), (UINT32)lbl.size(), res.bodyFormat, std::max(40.0f, w - 30.0f), 400.0f, &tl))) {
            if (checked && strike) {
                tl->SetStrikethrough(TRUE, { 0, (UINT32)lbl.size() });
            }
            brush->SetColor(D2D1::ColorF(0.95f, 0.97f, 1.0f, (checked && strike) ? 0.48f : 0.94f));
            ctx->DrawTextLayout(D2D1::Point2F(x + 28.0f, y + 1.5f), tl.Get(), brush, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
        }
        return;
    }

    if (comp == "Slider") {
        std::string bind = nd.props.getString("bind");
        std::string label = resolveStringProp(surf, nd.props, "label");
        std::string prefix = nd.props.getString("prefix");
        std::string unit = nd.props.getString("unit");
        double mn = nd.props.getNumber("min", 0.0);
        double mx = nd.props.getNumber("max", 100.0);
        double val = mn;
        if (!bind.empty()) {
            if (const mini_json::Value* bv = getPointer(surf.resolvedModel, bind)) val = bv->asNumber(mn);
        }
        double frac = (mx > mn) ? std::clamp((val - mn) / (mx - mn), 0.0, 1.0) : 0.0;

        // Top row: label left, live readout right
        std::wstring wLbl = utf8_to_wide(label);
        brush->SetColor(D2D1::ColorF(0.88f, 0.92f, 0.98f, 0.80f));
        ctx->DrawText(wLbl.c_str(), (UINT32)wLbl.size(), res.captionFormat, D2D1::RectF(x, y, x + w - 70.0f, y + 20.0f), brush, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);

        std::wstring wVal = utf8_to_wide(prefix + mini_json::Value::numberToString(val) + unit);
        float vw = 0.0f;
        measureTextH(res.dwriteFactory, res.captionFormat, wVal, 120.0f, &vw);
        brush->SetColor(D2D1::ColorF(0.62f, 0.88f, 1.0f, 0.96f));
        ctx->DrawText(wVal.c_str(), (UINT32)wVal.size(), res.captionFormat, D2D1::RectF(x + w - vw - 2.0f, y, x + w, y + 20.0f), brush, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);

        // Glass track
        float trackL = x + 8.0f;
        float trackR = x + w - 8.0f;
        float trackY = y + 33.0f;
        float fillX = trackL + (float)frac * (trackR - trackL);

        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.14f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(trackL, trackY - 3.0f, trackR, trackY + 3.0f), 3.0f, 3.0f), brush);

        brush->SetColor(D2D1::ColorF(0.38f, 0.78f, 1.0f, 0.85f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(trackL, trackY - 3.0f, std::max(trackL + 6.0f, fillX), trackY + 3.0f), 3.0f, 3.0f), brush);

        // Luminous white glass thumb
        bool hot = isHovered(HitControl::Kind::Slider);
        float thumbR = hot ? 8.5f : 7.5f;
        brush->SetColor(D2D1::ColorF(0.98f, 0.99f, 1.0f, 0.98f));
        ctx->FillEllipse(D2D1::Ellipse(D2D1::Point2F(fillX, trackY), thumbR, thumbR), brush);
        brush->SetColor(D2D1::ColorF(0.42f, 0.80f, 1.0f, 0.55f));
        ctx->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(fillX, trackY), thumbR, thumbR), brush, 1.2f);
        return;
    }

    if (comp == "TextField") {
        std::string label = resolveStringProp(surf, nd.props, "label");
        std::string placeholder = resolveStringProp(surf, nd.props, "placeholder", "Type here...");
        std::string bind = nd.props.getString("bind");
        std::string val;
        if (!bind.empty()) {
            if (const mini_json::Value* bv = getPointer(surf.resolvedModel, bind)) val = bv->asString();
        }
        float curY = y;
        if (!label.empty()) {
            std::wstring wLbl = utf8_to_wide(label);
            brush->SetColor(D2D1::ColorF(0.84f, 0.88f, 0.96f, 0.72f));
            ctx->DrawText(wLbl.c_str(), (UINT32)wLbl.size(), res.captionFormat, D2D1::RectF(x, curY, x + w, curY + 18.0f), brush, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
            curY += 20.0f;
        }

        std::string fieldKey = std::to_string(surfIdx) + ":" + nodeId;
        bool focused = (m_focusedFieldKey == fieldKey);
        D2D1_RECT_F r = D2D1::RectF(x, curY, x + w, curY + 38.0f);

        brush->SetColor(D2D1::ColorF(0.04f, 0.06f, 0.10f, focused ? 0.36f : 0.24f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(r, 11.0f, 11.0f), brush);
        brush->SetColor(focused ? D2D1::ColorF(0.45f, 0.80f, 1.0f, 0.65f) : D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.16f));
        ctx->DrawRoundedRectangle(D2D1::RoundedRect(r, 11.0f, 11.0f), brush, focused ? 1.2f : 0.9f);

        std::wstring display = val.empty() ? utf8_to_wide(placeholder) : utf8_to_wide(val);
        brush->SetColor(val.empty() ? D2D1::ColorF(0.84f, 0.87f, 0.92f, 0.45f) : D2D1::ColorF(0.98f, 0.99f, 1.0f, 0.96f));
        D2D1_RECT_F textR = D2D1::RectF(r.left + 12.0f, r.top + 8.0f, r.right - 12.0f, r.bottom - 4.0f);
        ctx->DrawText(display.c_str(), (UINT32)display.size(), res.bodyFormat, textR, brush, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);

        if (focused && (std::fmod(elapsedTime, 1.0f) < 0.55f)) {
            float tw = 0.0f;
            if (!val.empty()) measureTextH(res.dwriteFactory, res.bodyFormat, display, w - 24.0f, &tw);
            float cx = std::min(r.right - 10.0f, r.left + 12.0f + tw + 1.5f);
            brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.95f));
            ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx, r.top + 9.0f, cx + 1.8f, r.bottom - 9.0f), 0.9f, 0.9f), brush);
        }
        return;
    }

    if (comp == "ChoiceChips") {
        std::string label = resolveStringProp(surf, nd.props, "label");
        float curX = x;
        float curY = y;
        if (!label.empty()) {
            std::wstring wLbl = utf8_to_wide(label);
            brush->SetColor(D2D1::ColorF(0.84f, 0.88f, 0.96f, 0.72f));
            ctx->DrawText(wLbl.c_str(), (UINT32)wLbl.size(), res.captionFormat, D2D1::RectF(x, curY, x + w, curY + 18.0f), brush, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
            curY += 20.0f;
        }
        std::string bind = nd.props.getString("bind");
        std::string selected;
        if (!bind.empty()) {
            if (const mini_json::Value* bv = getPointer(surf.resolvedModel, bind)) selected = bv->asString();
        }
        if (const mini_json::Value* opts = nd.props.get("options"); opts && opts->isArray()) {
            for (const auto& opt : opts->arrVal) {
                std::string valStr = opt.isObject() ? opt.getString("value", opt.getString("label")) : opt.asString();
                std::string lblStr = opt.isObject() ? opt.getString("label", valStr) : valStr;
                std::wstring wLbl = utf8_to_wide(lblStr);
                float tw = 0.0f;
                measureTextH(res.dwriteFactory, res.captionFormat, wLbl, 300.0f, &tw);
                float chipW = tw + 24.0f;
                if (curX > x && curX + chipW > x + w) {
                    curX = x;
                    curY += 36.0f;
                }
                bool active = (valStr == selected);
                bool hovered = isHovered(HitControl::Kind::Chip, valStr);
                D2D1_RECT_F r = D2D1::RectF(curX, curY, curX + chipW, curY + 30.0f);
                if (active) {
                    brush->SetColor(D2D1::ColorF(0.28f, 0.68f, 0.98f, 0.30f));
                    ctx->FillRoundedRectangle(D2D1::RoundedRect(r, 15.0f, 15.0f), brush);
                    brush->SetColor(D2D1::ColorF(0.48f, 0.82f, 1.0f, 0.68f));
                    ctx->DrawRoundedRectangle(D2D1::RoundedRect(r, 15.0f, 15.0f), brush, 1.0f);
                    brush->SetColor(D2D1::ColorF(0.74f, 0.92f, 1.0f, 0.98f));
                } else {
                    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, hovered ? 0.14f : 0.07f));
                    ctx->FillRoundedRectangle(D2D1::RoundedRect(r, 15.0f, 15.0f), brush);
                    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, hovered ? 0.26f : 0.14f));
                    ctx->DrawRoundedRectangle(D2D1::RoundedRect(r, 15.0f, 15.0f), brush, 0.85f);
                    brush->SetColor(D2D1::ColorF(0.92f, 0.95f, 1.0f, 0.86f));
                }
                ctx->DrawText(wLbl.c_str(), (UINT32)wLbl.size(), res.captionFormat, D2D1::RectF(r.left + 12.0f, r.top + 6.5f, r.right - 8.0f, r.bottom), brush, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
                curX += chipW + 7.0f;
            }
        }
        return;
    }

    if (comp == "Metric") {
        std::string sub = resolveStringProp(surf, nd.props, "sub");
        float h = sub.empty() ? 64.0f : 80.0f;
        D2D1_RECT_F r = D2D1::RectF(x, y, x + w, y + h);
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.06f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(r, 12.0f, 12.0f), brush);
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.12f));
        ctx->DrawRoundedRectangle(D2D1::RoundedRect(r, 12.0f, 12.0f), brush, 0.85f);

        std::wstring lbl = utf8_to_wide(resolveStringProp(surf, nd.props, "label"));
        std::wstring val = utf8_to_wide(resolveStringProp(surf, nd.props, "value"));
        brush->SetColor(D2D1::ColorF(0.84f, 0.88f, 0.95f, 0.65f));
        ctx->DrawText(lbl.c_str(), (UINT32)lbl.size(), res.captionFormat, D2D1::RectF(x + 12.0f, y + 9.0f, x + w - 10.0f, y + 26.0f), brush, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);

        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.98f));
        ctx->DrawText(val.c_str(), (UINT32)val.size(), res.metricFormat, D2D1::RectF(x + 12.0f, y + 27.0f, x + w - 10.0f, y + 58.0f), brush, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);

        if (!sub.empty()) {
            std::wstring wSub = utf8_to_wide(sub);
            brush->SetColor(D2D1::ColorF(0.78f, 0.84f, 0.94f, 0.58f));
            ctx->DrawText(wSub.c_str(), (UINT32)wSub.size(), res.captionFormat, D2D1::RectF(x + 12.0f, y + 57.0f, x + w - 10.0f, y + 76.0f), brush, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
        }
        return;
    }

    if (comp == "Progress") {
        std::string lbl = resolveStringProp(surf, nd.props, "label");
        std::string tone = resolveStringProp(surf, nd.props, "tone", "sky");
        double val = std::clamp(resolveNumberProp(surf, nd.props, "value", 0.0), 0.0, 100.0);
        float barY = y;
        if (!lbl.empty()) {
            std::wstring wLbl = utf8_to_wide(lbl);
            brush->SetColor(D2D1::ColorF(0.86f, 0.90f, 0.96f, 0.80f));
            ctx->DrawText(wLbl.c_str(), (UINT32)wLbl.size(), res.captionFormat, D2D1::RectF(x, y, x + w - 50.0f, y + 18.0f), brush, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);

            char pctBuf[16];
            std::snprintf(pctBuf, sizeof(pctBuf), "%.0f%%", val);
            std::wstring wPct = utf8_to_wide(pctBuf);
            float pw = 0.0f;
            measureTextH(res.dwriteFactory, res.captionFormat, wPct, 60.0f, &pw);
            brush->SetColor(toneTextColor(tone, 0.92f));
            ctx->DrawText(wPct.c_str(), (UINT32)wPct.size(), res.captionFormat, D2D1::RectF(x + w - pw - 2.0f, y, x + w, y + 18.0f), brush, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
            barY += 20.0f;
        }
        D2D1_RECT_F tr = D2D1::RectF(x, barY + 2.0f, x + w, barY + 9.0f);
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.12f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(tr, 3.5f, 3.5f), brush);
        if (val > 0.5) {
            float fw = std::max(7.0f, w * (float)(val / 100.0));
            brush->SetColor(toneBgColor(tone, 0.86f));
            ctx->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x, barY + 2.0f, x + fw, barY + 9.0f), 3.5f, 3.5f), brush);
        }
        return;
    }

    if (comp == "ListItem") {
        std::wstring left = utf8_to_wide(resolveStringProp(surf, nd.props, "left"));
        std::wstring right = utf8_to_wide(resolveStringProp(surf, nd.props, "right"));
        std::string tone = resolveStringProp(surf, nd.props, "tone", "");
        float h = measureNode(surf, nodeId, w, res, depth);
        D2D1_RECT_F r = D2D1::RectF(x, y, x + w, y + h);
        brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.045f));
        ctx->FillRoundedRectangle(D2D1::RoundedRect(r, 9.0f, 9.0f), brush);

        float rw = 0.0f;
        if (!right.empty()) measureTextH(res.dwriteFactory, res.captionFormat, right, 130.0f, &rw);
        brush->SetColor(D2D1::ColorF(0.94f, 0.96f, 1.0f, 0.92f));
        ctx->DrawText(left.c_str(), (UINT32)left.size(), res.bodyFormat, D2D1::RectF(x + 10.0f, y + 5.0f, x + w - rw - 20.0f, y + h), brush, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);

        if (!right.empty()) {
            brush->SetColor(tone.empty() ? D2D1::ColorF(0.84f, 0.88f, 0.96f, 0.72f) : toneTextColor(tone, 0.94f));
            ctx->DrawText(right.c_str(), (UINT32)right.size(), res.captionFormat, D2D1::RectF(x + w - rw - 10.0f, y + (h - 17.0f) * 0.5f, x + w - 6.0f, y + h), brush, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
        }
        return;
    }

    if (comp == "Tabs") {
        if (const mini_json::Value* tabs = nd.props.get("tabs"); tabs && tabs->isArray() && !tabs->arrVal.empty()) {
            std::string bind = nd.props.getString("bind");
            std::string activeId;
            if (!bind.empty()) {
                if (const mini_json::Value* bv = getPointer(surf.resolvedModel, bind)) activeId = bv->asString();
            }
            if (activeId.empty()) activeId = tabs->arrVal[0].getString("id");

            // Segmented glass pill bar
            D2D1_RECT_F bar = D2D1::RectF(x, y, x + w, y + 34.0f);
            brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.07f));
            ctx->FillRoundedRectangle(D2D1::RoundedRect(bar, 17.0f, 17.0f), brush);
            brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.12f));
            ctx->DrawRoundedRectangle(D2D1::RoundedRect(bar, 17.0f, 17.0f), brush, 0.8f);

            size_t cnt = tabs->arrVal.size();
            float tabW = (w - 6.0f) / (float)cnt;
            std::string activeChildId;
            for (size_t i = 0; i < cnt; ++i) {
                const auto& t = tabs->arrVal[i];
                std::string tid = t.getString("id");
                std::wstring lbl = utf8_to_wide(t.getString("label", tid));
                bool active = (tid == activeId);
                if (active) activeChildId = t.getString("childId");

                D2D1_RECT_F tr = D2D1::RectF(x + 3.0f + (float)i * tabW, y + 3.0f, x + 3.0f + (float)(i + 1) * tabW, y + 31.0f);
                if (active) {
                    brush->SetColor(D2D1::ColorF(1.0f, 1.0f, 1.0f, 0.20f));
                    ctx->FillRoundedRectangle(D2D1::RoundedRect(tr, 14.0f, 14.0f), brush);
                }
                float tw = 0.0f;
                measureTextH(res.dwriteFactory, res.captionFormat, lbl, tabW - 8.0f, &tw);
                brush->SetColor(D2D1::ColorF(0.98f, 0.99f, 1.0f, active ? 0.98f : 0.64f));
                ctx->DrawText(lbl.c_str(), (UINT32)lbl.size(), res.captionFormat, D2D1::RectF(tr.left + std::max(4.0f, (tabW - tw) * 0.5f), tr.top + 5.5f, tr.right - 4.0f, tr.bottom), brush, D2D1_DRAW_TEXT_OPTIONS_ENABLE_COLOR_FONT);
            }
            if (!activeChildId.empty()) {
                drawNode(ctx, surfIdx, surf, activeChildId, x, y + 44.0f, w, res, elapsedTime, depth + 1);
            }
        }
        return;
    }
}

void A2UISurfaceHost::draw(
    ID2D1DeviceContext* ctx,
    const A2UIResources& res,
    float originX,
    float originY,
    float clipTop,
    float clipBottom,
    float elapsedTime
) const {
    if (!ctx || !res.brush || m_surfaces.empty()) return;

    for (size_t i = 0; i < m_surfaces.size(); ++i) {
        const auto& surf = m_surfaces[i];
        float sTop = originY + surf.y;
        float sBot = sTop + surf.height;
        if (sBot < clipTop - 24.0f || sTop > clipBottom + 24.0f) continue;
        drawNode(ctx, (int)i, surf, surf.rootId, originX, sTop, m_contentWidth, res, elapsedTime, 0);
    }
}

void A2UISurfaceHost::updateSliderFromX(float relX, const A2UIResources& res) {
    if (m_draggingSliderIdx < 0 || m_draggingSliderIdx >= (int)m_hits.size()) return;
    const auto& hc = m_hits[m_draggingSliderIdx];
    if (hc.surfaceIdx < 0 || hc.surfaceIdx >= (int)m_surfaces.size()) return;

    float trackW = std::max(1.0f, hc.trackRect.right - hc.trackRect.left);
    double frac = std::clamp((double)(relX - hc.trackRect.left) / (double)trackW, 0.0, 1.0);
    double raw = hc.sliderMin + frac * (hc.sliderMax - hc.sliderMin);
    double stepped = std::round((raw - hc.sliderMin) / hc.sliderStep) * hc.sliderStep + hc.sliderMin;
    stepped = std::clamp(stepped, hc.sliderMin, hc.sliderMax);

    auto& surf = m_surfaces[hc.surfaceIdx];
    setPointer(surf.dataModel, hc.bindPath, mini_json::Value::makeNumber(stepped));
    recomputeSurface(surf);
    (void)res;
}

bool A2UISurfaceHost::onMouseMove(float relX, float relY, const A2UIResources& res) {
    if (m_draggingSliderIdx >= 0) {
        updateSliderFromX(relX, res);
        return true;
    }
    int nextHover = -1;
    for (int i = (int)m_hits.size() - 1; i >= 0; --i) {
        if (!m_hits[i].disabled && ptInRect(relX, relY, m_hits[i].rect)) {
            nextHover = i;
            break;
        }
    }
    bool changed = (nextHover != m_hoverHitIdx);
    m_hoverHitIdx = nextHover;
    return changed;
}

bool A2UISurfaceHost::onMouseDown(
    float relX,
    float relY,
    const A2UIResources& res,
    A2UIAction& outAction,
    std::wstring& outCopyText,
    std::wstring& outPrefillText
) {
    outAction = {};
    outCopyText.clear();
    outPrefillText.clear();

    for (int i = (int)m_hits.size() - 1; i >= 0; --i) {
        const auto hc = m_hits[i];
        if (hc.disabled || !ptInRect(relX, relY, hc.rect)) continue;
        if (hc.surfaceIdx < 0 || hc.surfaceIdx >= (int)m_surfaces.size()) continue;

        auto& surf = m_surfaces[hc.surfaceIdx];

        if (hc.kind == HitControl::Kind::TextField) {
            m_focusedFieldKey = std::to_string(hc.surfaceIdx) + ":" + hc.nodeId;
            m_focusedSurfaceIdx = hc.surfaceIdx;
            m_focusedBindPath = hc.bindPath;
            return true;
        }

        // Clicking any non-TextField control clears TextField focus
        clearFocus();

        if (hc.kind == HitControl::Kind::Slider) {
            m_draggingSliderIdx = i;
            updateSliderFromX(relX, res);
            return true;
        }

        if (hc.kind == HitControl::Kind::CheckBox) {
            bool cur = false;
            if (const mini_json::Value* bv = getPointer(surf.dataModel, hc.bindPath)) cur = bv->asBool();
            setPointer(surf.dataModel, hc.bindPath, mini_json::Value::makeBool(!cur));
            recomputeSurface(surf);
            return true;
        }

        if (hc.kind == HitControl::Kind::Chip) {
            if (!hc.bindPath.empty()) {
                setPointer(surf.dataModel, hc.bindPath, mini_json::Value::makeString(hc.valueStr));
                recomputeSurface(surf);
            }
            if (!hc.actionId.empty()) {
                outAction.surfaceId = surf.surfaceId;
                outAction.actionId = hc.actionId;
                outAction.label = hc.labelStr;
                outAction.contextJson = surf.resolvedModel.dump();
            }
            return true;
        }

        if (hc.kind == HitControl::Kind::Tab) {
            if (!hc.bindPath.empty()) {
                setPointer(surf.dataModel, hc.bindPath, mini_json::Value::makeString(hc.valueStr));
                relayout(m_contentWidth, res);
            }
            return true;
        }

        if (hc.kind == HitControl::Kind::Button) {
            if (hc.lockOnClick) {
                setPointer(surf.dataModel, "/locked", mini_json::Value::makeBool(true));
                if (!hc.resolvedLabel.empty()) {
                    surf.buttonResolvedLabel[hc.nodeId] = hc.resolvedLabel;
                    setPointer(surf.dataModel, "/statusLabel", mini_json::Value::makeString(hc.resolvedLabel));
                }
                if (!hc.resolvedTone.empty()) {
                    surf.buttonResolvedTone[hc.nodeId] = hc.resolvedTone;
                    setPointer(surf.dataModel, "/statusTone", mini_json::Value::makeString(hc.resolvedTone));
                }
                relayout(m_contentWidth, res);
            }
            if (!hc.copyText.empty()) {
                outCopyText = utf8_to_wide(hc.copyText);
            }
            if (!hc.prefillText.empty()) {
                outPrefillText = utf8_to_wide(hc.prefillText);
            }
            if (!hc.actionId.empty()) {
                outAction.surfaceId = surf.surfaceId;
                outAction.actionId = hc.actionId;
                outAction.label = hc.labelStr;
                outAction.contextJson = surf.resolvedModel.dump();
            }
            return true;
        }
    }

    clearFocus();
    return false;
}

void A2UISurfaceHost::onMouseUp() {
    m_draggingSliderIdx = -1;
}

bool A2UISurfaceHost::onChar(wchar_t ch, const A2UIResources& res) {
    if (!hasFocusedTextField() || m_focusedSurfaceIdx < 0 || m_focusedSurfaceIdx >= (int)m_surfaces.size()) {
        return false;
    }
    if (ch < 0x20 || ch == 0x7F) return false;

    auto& surf = m_surfaces[m_focusedSurfaceIdx];
    std::wstring curW;
    if (const mini_json::Value* bv = getPointer(surf.dataModel, m_focusedBindPath)) {
        curW = utf8_to_wide(bv->asString());
    }
    curW.push_back(ch);
    setPointer(surf.dataModel, m_focusedBindPath, mini_json::Value::makeString(wide_to_utf8(curW)));
    recomputeSurface(surf);
    (void)res;
    return true;
}

bool A2UISurfaceHost::onKeyDown(WPARAM vk, const A2UIResources& res) {
    if (!hasFocusedTextField() || m_focusedSurfaceIdx < 0 || m_focusedSurfaceIdx >= (int)m_surfaces.size()) {
        return false;
    }
    if (vk == VK_BACK) {
        auto& surf = m_surfaces[m_focusedSurfaceIdx];
        std::wstring curW;
        if (const mini_json::Value* bv = getPointer(surf.dataModel, m_focusedBindPath)) {
            curW = utf8_to_wide(bv->asString());
        }
        if (!curW.empty()) {
            curW.pop_back();
            setPointer(surf.dataModel, m_focusedBindPath, mini_json::Value::makeString(wide_to_utf8(curW)));
            recomputeSurface(surf);
        }
        (void)res;
        return true;
    }
    if (vk == VK_ESCAPE || vk == VK_TAB) {
        clearFocus();
        return true;
    }
    return false;
}
