// comic.cpp -- see comic.h. The shapes, colours and sizes are those of tools/setup_exe/Comic.cs.
#include "comic.h"
#include "imgui_internal.h"
#include "lang.h"
#include "../../engine/libs/video/vk_overlay_ar.h"
#include "../../engine/libs/video/vk_overlay_lang.h"
#include <algorithm>
#include <cmath>
#include <vector>

namespace Comic
{
static ImDrawList* L;
static float K = 1, Wide = 1100;
static bool smooth;   // what will be tilted gets soft edges (an upright box's are sharp on the pixels)

// of the letter size: how much an Arabic heading's strokes grow to each side (small letters would fill up)
static float HeadGrow(float em) { return em < 20 ? 0.013f : 0.02f; }

static ImVec2 P(float x, float y) { return ImVec2(x * K, y * K); }

void Begin(ImDrawList* list, float scale, float width) { L = list; K = scale; Wide = width; }

void Fill(Rect r, ImU32 c)
{
    if (!smooth) { L->AddRectFilled(P(r.x, r.y), P(r.x + r.w, r.y + r.h), c); return; }
    ImVec2 p[4] = { P(r.x, r.y), P(r.x + r.w, r.y), P(r.x + r.w, r.y + r.h), P(r.x, r.y + r.h) };
    L->AddConvexPolyFilled(p, 4, c);
}

void Border(Rect r, ImU32 c, float t)
{
    Fill({ r.x, r.y, r.w, t }, c);
    Fill({ r.x, r.y + r.h - t, r.w, t }, c);
    Fill({ r.x, r.y + t, t, r.h - 2 * t }, c);
    Fill({ r.x + r.w - t, r.y + t, t, r.h - 2 * t }, c);
}

static bool HasArabic(const std::string& s) { return ar_has(s.data(), s.data() + s.size()); }

// the text is Arabic letters as it is shown
static bool Arabic(const std::string& s) { return Rtl() && HasArabic(vk_ov_tr(s.c_str())); }

std::string Upper(const std::string& s)
{
    std::string o = Tr(s);
    if ((Rtl() && HasArabic(o)) || vk_ov_chinese(o.c_str())) return o;
    for (char& ch : o) if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
    return o;
}

ImVec2 TextSize(FontId f, float em, const std::string& s, float wrap)
{
    ImVec2 z = Fonts_Get(f)->CalcTextSizeA(Fonts_Size(f, em * K), FLT_MAX, wrap * K, s.c_str(), s.c_str() + s.size());
    return ImVec2(z.x / K, z.y / K);
}

static void Letters(FontId f, float em, ImVec2 p, ImU32 c, const std::string& s, float wrap = 0)
{
    L->AddText(Fonts_Get(f), Fonts_Size(f, em * K), p, c, s.c_str(), s.c_str() + s.size(), wrap * K);
}

// the text n times on a circle round its place: an outline, or (bold) thicker strokes, of the Arabic letters only (not of
// the Latin ones, which are heavy already, and not of the small signs over a letter, which would fill up)
static void Ring(FontId f, float em, ImVec2 p, float thick, int n, ImU32 c, const std::string& s, bool bold, float wrap = 0)
{
    const ImDrawListFlags was = L->Flags;
    L->Flags |= ImDrawListFlags_TextNoPixelSnap;
    const int from = L->VtxBuffer.Size;
    for (int i = 0; i < n; i++)
    {
        const float a = (float)i * 6.2831853f / (float)n;
        Letters(f, em, ImVec2(p.x + std::cos(a) * thick * K, p.y + std::sin(a) * thick * K), c, s, wrap);
    }
    L->Flags = was;
    if (!bold) return;
    ImFontBaked* b = Fonts_Get(f)->GetFontBaked(Fonts_Size(f, em * K));
    unsigned int ch;
    for (const char* t = vk_ov_tr(s.c_str()); *t; )   // the others' copies: not seen
    {
        t += ImTextCharFromUtf8(&ch, t, nullptr);
        if (ch <= ' ' || (ch >= 0x600 && !(ch >= 0x64B && ch <= 0x65F))) continue;
        const ImFontGlyph* g = b->FindGlyph((ImWchar)ch);
        for (int i = from; i + 3 < L->VtxBuffer.Size; i += 4)   // (a letter is four corners)
        {
            ImDrawVert* v = &L->VtxBuffer[i];
            if (v[0].uv.y == g->V0 && std::min(v[0].uv.x, v[2].uv.x) == g->U0) v[0].col = v[1].col = v[2].col = v[3].col = c & ~IM_COL32_A_MASK;
        }
    }
}

float Text(FontId f, float em, float x, float y, ImU32 c, const std::string& s, float wrap)
{
    const ImVec2 p = P(x, y);
    Letters(f, em, p, c, s, wrap);
    // Anton is much heavier than the Arabic bold beside it: that one's strokes are made thicker
    if (f == FontHead && Arabic(s)) Ring(f, em, ImVec2(std::floor(p.x), std::floor(p.y)), em * HeadGrow(em), 8, c, s, true, wrap);
    return TextSize(f, em, s, wrap).y;
}

float AnyHeight(FontId f, float em, const std::string& s, float width)
{
    if (!Rtl() || Arabic(s)) return TextSize(f, em, s, width).y;
    VkOvLtr ltr;
    return TextSize(f, em, s, width).y;
}

float TextAny(FontId f, float em, float x, float y, ImU32 c, const std::string& s, float width, bool wrap)
{
    if (!Rtl() || Arabic(s)) return Text(f, em, x, y, c, s, wrap ? width : 0);
    VkOvLtr ltr;
    return Text(f, em, Wide - x - width, y, c, s, wrap ? width : 0);
}

std::string Shorten(const std::string& whole, FontId f, float em, float width, bool front)
{
    const std::string s = Tr(whole);
    VkOvNames cut(true);   // (pieces of a text are not texts)
    if (TextSize(f, em, s).x <= width) return s;
    for (size_t n = 1; n < s.size(); n++)
    {
        size_t at = front ? n : s.size() - n;
        if (((unsigned char)s[at] & 0xC0) == 0x80) continue;
        std::string t = front ? "..." + s.substr(at) : s.substr(0, at) + "...";
        if (TextSize(f, em, t).x <= width) return t;
    }
    return "";
}

// A path is read from the left in every language; a folder's Arabic name in it from the right, by itself.
float TextPath(FontId f, float em, float x, float y, ImU32 c, const std::string& path, float width)
{
    const std::string s = Shorten(path, f, em, width, true);
    std::string shown, part;
    for (size_t i = 0; i <= s.size(); i++)
    {
        if (i < s.size() && s[i] != '\\' && s[i] != '/') { part += s[i]; continue; }
        if (HasArabic(part)) { part = ar_join(part.data(), part.data() + part.size()); part = ar_line(part.data(), part.data() + part.size(), true, false); }
        shown += part;
        if (i < s.size()) shown += s[i];
        part.clear();
    }
    const bool rtl = Rtl();
    VkOvLtr ltr;
    return Text(f, em, rtl ? Wide - x - TextSize(f, em, shown).x : x, y, c, shown);
}

// the ink of capital letters in a line drawn at y = 0 (design px)
static void Caps(FontId f, float em, float* top, float* bottom)
{
    ImFontBaked* b = Fonts_Get(f)->GetFontBaked(Fonts_Size(f, em * K));
    ImFontGlyph* g = b->FindGlyph('H');
    float scale = Fonts_Size(f, em * K) / b->Size;
    *top = g->Y0 * scale / K;
    *bottom = g->Y1 * scale / K;
}

// the same for the text in Arabic: an alef from its top to the line, and a little of what hangs below it; in Chinese: a square letter
static void InkOf(const std::string& s, FontId f, float em, float* top, float* bottom)
{
    Caps(f, em, top, bottom);
    if (vk_ov_chinese(s.c_str()))
    {
        ImFontBaked* b = Fonts_Get(f)->GetFontBaked(Fonts_Size(f, em * K));
        const ImFontGlyph* g = b->FindGlyph(0x56FD);
        const float scale = Fonts_Size(f, em * K) / b->Size;
        *top = g->Y0 * scale / K;
        *bottom = g->Y1 * scale / K;
        return;
    }
    if (!Arabic(s)) return;
    ImFontBaked* b = Fonts_Get(f)->GetFontBaked(Fonts_Size(f, em * K));
    ImFontGlyph* g = b->FindGlyph(0xFE8D);
    *top = g->Y0 * Fonts_Size(f, em * K) / b->Size / K;
    *bottom += em * 0.16f;
}

void TextMiddle(FontId f, float em, Rect r, ImU32 c, const std::string& s, bool inRow)
{
    float t, b;
    InkOf(s, f, em, &t, &b);
    const int from = L->VtxBuffer.Size;
    Text(f, em, r.x + (r.w - TextSize(f, em, s).x) / 2, r.y + r.h / 2 - (t + b) / 2, c, s);
    if (inRow || !Arabic(s)) return;
    float high = 1e9f, low = -1e9f;   // the dots under a last yeh hang lowest: such a text goes up, as far as its middle allows
    for (int i = from; i < L->VtxBuffer.Size; i++)
        if (L->VtxBuffer[i].col & IM_COL32_A_MASK) { high = std::min(high, L->VtxBuffer[i].pos.y); low = std::max(low, L->VtxBuffer[i].pos.y); }
    const float top = P(0, r.y).y, bottom = P(0, r.y + r.h).y;
    const float up = std::ceil(std::min(low - (bottom - 2.5f * K), (high + low - top - bottom) / 2));
    if (up > 0) for (int i = from; i < L->VtxBuffer.Size; i++) L->VtxBuffer[i].pos.y -= up;
}

void TextOutlined(FontId f, float em, float x, float y, ImU32 c, ImU32 line, float thick, const std::string& s)
{
    const int n = 16;
    for (int i = 0; i < n; i++)
    {
        float a = (float)i * 6.2831853f / n;
        Text(f, em, x + std::cos(a) * thick, y + std::sin(a) * thick, line, s);
    }
    Text(f, em, x, y, c, s);
}

// what was added to the list since `from`, turned around (x, y)
static void Turn(int from, float x, float y, float deg)
{
    float a = deg * 3.14159265f / 180.0f;
    ImVec2 p = P(x, y);
    ImGui::ShadeVertsTransformPos(L, from, L->VtxBuffer.Size, p, std::cos(a), std::sin(a), p);
}

// ---------------------------------------------------------------- the burst

static const float BurstPts[] = { 50, 0, 61, 22, 85, 8, 78, 33, 100, 40, 80, 55, 95, 78, 68, 72, 62, 100, 48, 78,
                                  30, 96, 30, 72, 4, 82, 18, 58, 0, 42, 22, 34, 12, 10, 38, 22 };
static const int BurstN = IM_ARRAYSIZE(BurstPts) / 2;
// point i in percent of the place. In Arabic only the place is mirrored, not the shape: so it is turned round here, and its
// points go the other way round (the fill needs them clockwise)
static ImVec2 BurstPoint(int i)
{
    const float* p = &BurstPts[(Rtl() ? BurstN - 1 - i : i) * 2];
    return ImVec2(Rtl() ? 100 - p[0] : p[0], p[1]);
}

static void BurstShape(Rect r, float grow, float off, ImVec2* out)
{
    float cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    for (int i = 0; i < BurstN; i++)
        out[i] = P(cx + (BurstPoint(i).x / 100 * r.w - r.w / 2) * grow + off, cy + (BurstPoint(i).y / 100 * r.h - r.h / 2) * grow + off);
}

bool BurstHit(Rect r, ImVec2 p)
{
    bool in = false;
    for (int i = 0, j = BurstN - 1; i < BurstN; j = i++)
    {
        float xi = r.x + BurstPoint(i).x / 100 * r.w, yi = r.y + BurstPoint(i).y / 100 * r.h;
        float xj = r.x + BurstPoint(j).x / 100 * r.w, yj = r.y + BurstPoint(j).y / 100 * r.h;
        if ((yi > p.y) != (yj > p.y) && p.x < (xj - xi) * (p.y - yi) / (yj - yi) + xi) in = !in;
    }
    return in;
}

static std::vector<std::string> LettersOf(const std::string& s)
{
    std::vector<std::string> o;
    for (char ch : s) if (((unsigned char)ch & 0xC0) == 0x80 && !o.empty()) o.back() += ch; else o.push_back(std::string(1, ch));
    return o;
}

static float WordWidth(const std::string& s, float em, float gap)
{
    float w = 0;
    for (const std::string& one : LettersOf(s)) w += TextSize(FontHead, em, one).x + gap;
    return w - gap;
}

static void Word(const std::string& s, float em, float gap, float x, float y, ImU32 c)
{
    for (const std::string& one : LettersOf(s))
    {
        Text(FontHead, em, x, y, c, one);
        x += TextSize(FontHead, em, one).x + gap;
    }
}

// The word in Arabic: its letters are joined, so it is drawn whole. As heavy as Anton by a thick white line round its strokes,
// and it leans up along the way it is read.
static void ArabicWord(const std::string* lines, int n, Rect r, float grow, float off)
{
    float em = 58 * grow, wide = 1, top, bottom;
    for (int i = 0; i < n; i++) wide = std::max(wide, TextSize(FontHead, em, lines[i]).x);
    InkOf(lines[0], FontHead, em, &top, &bottom);
    const float step = 1.25f;
    float tall = (bottom - top) + (float)(n - 1) * em * step;
    float k = std::min(1.0f, std::min(r.w * 0.56f * grow / wide, r.h * 0.5f * grow / tall));
    em *= k; top *= k; tall *= k;
    const float bold = em * 0.03f, line = bold + 2.6f * std::max(0.7f, k), cx = r.x + r.w / 2 + off, cy = r.y + r.h / 2 + off;
    const int from = L->VtxBuffer.Size;
    auto ring = [&](float thick, float away, ImU32 c, bool heavier) {
        for (int i = 0; i < n; i++)
            Ring(FontHead, em, P(cx - TextSize(FontHead, em, lines[i]).x / 2 + away, cy + 1 - tall / 2 - top + em * step * (float)i + away), thick, thick > 0 ? 16 : 1, c, lines[i], heavier);
    };
    ring(line, 3, Ink, false);
    ring(line, 0, Ink, false);
    ring(0, 0, White, false);
    ring(bold, 0, White, true);
    Turn(from, cx, cy, -5);
}

void Burst(Rect r, const char* word, bool hover, bool press, bool focus)
{
    float grow = press ? 0.98f : hover ? 1.06f : 1.0f, off = press ? 3.0f : 0.0f;
    ImVec2 p[BurstN];
    BurstShape(r, grow, off + (press ? 2.0f : 6.0f), p);
    L->AddConcavePolyFilled(p, BurstN, IM_COL32(17, 17, 17, 230));
    BurstShape(r, grow, off, p);
    L->AddConcavePolyFilled(p, BurstN, hover && !press ? RedHot : Red);
    L->AddPolyline(p, BurstN, Ink, ImDrawFlags_Closed, 3.2f * K);
    if (focus)
    {
        BurstShape(r, grow * 0.86f, off, p);
        L->AddPolyline(p, BurstN, Yellow, ImDrawFlags_Closed, 2.5f * K);
    }

    std::string lines[2];
    int n = 1;
    const std::string shown = Tr(word);
    for (const char* c = shown.c_str(); *c; c++) { if (*c == '\n') n = 2; else lines[n - 1] += *c; }
    if (Rtl()) { ArabicWord(lines, n, r, grow, off); return; }
    float em = 44 * grow, wide = 1, top, bottom;
    for (int i = 0; i < n; i++) wide = std::max(wide, WordWidth(lines[i], em, 2.5f));
    InkOf(lines[0], FontHead, em, &top, &bottom);
    float tall = (bottom - top) + (float)(n - 1) * em * 1.02f;
    // the word stays inside the burst's middle
    float k = std::min(1.0f, std::min(r.w * 0.60f * grow / wide, r.h * 0.46f * grow / tall));
    em *= k;
    InkOf(lines[0], FontHead, em, &top, &bottom);
    tall = (bottom - top) + (float)(n - 1) * em * 1.02f;
    float gap = 2.5f * k, cx = r.x + r.w / 2 + off, y = r.y + r.h / 2 + off + 2 - tall / 2 - top, line = 2.4f * std::max(0.6f, k);
    for (int i = 0; i < n; i++, y += em * 1.02f)
    {
        float x = cx - WordWidth(lines[i], em, gap) / 2;
        Word(lines[i], em, gap, x + 3, y + 3, Ink);
        for (int a = 0; a < 16; a++)
            Word(lines[i], em, gap, x + std::cos((float)a * 0.3926991f) * line, y + std::sin((float)a * 0.3926991f) * line, Ink);
        Word(lines[i], em, gap, x, y, White);
    }
}

// ---------------------------------------------------------------- captions, bars, panels

static const float CaptionEm = 15;

float CaptionHeight(const std::string& s, float w, bool bar)
{
    return std::ceil(AnyHeight(FontBody, CaptionEm, Upper(s), w - 30)) + 22 + (bar ? 26.0f : 0.0f);
}

void Caption(Rect r, float deg, ImU32 bg, ImU32 fg, const std::string& s, double pct, float phase)
{
    int from = L->VtxBuffer.Size;
    smooth = deg != 0;
    Fill({ r.x + 5, r.y + 5, r.w, r.h }, Ink);
    Fill(r, Ink);
    Fill({ r.x + 3, r.y + 3, r.w - 6, r.h - 6 }, bg);
    smooth = false;
    TextAny(FontBody, CaptionEm, r.x + 15, r.y + 10, fg, Upper(s), r.w - 30, true);
    if (pct >= 0) Bar({ r.x + 17, r.y + r.h - 30, r.w - 34, 18 }, pct, phase);
    if (deg != 0) Turn(from, r.x + r.w / 2, r.y + r.h / 2, deg);
}

void Bar(Rect r, double pct, float phase)
{
    Fill(r, Ink);
    Rect in = { r.x + 3, r.y + 3, r.w - 6, r.h - 6 };
    Fill(in, White);
    float end = in.x + in.w * (float)std::min(1.0, std::max(0.03, pct));   // (never empty: the stripes that move say it is at work)
    Fill({ in.x, in.y, end - in.x, in.h }, BlueLight);
    // the stripes, each cut at the bar's two ends
    for (float x = in.x - in.h - 16 + std::fmod(phase, 16.0f); x < end; x += 16)
    {
        ImVec2 q[4] = { { x + in.h, in.y }, { x + in.h + 8, in.y }, { x + 8, in.y + in.h }, { x, in.y + in.h } };
        ImVec2 a[8], b[8];
        int na = 0, nb = 0;
        for (int i = 0; i < 4; i++)   // right of the left end
        {
            ImVec2 u = q[i], v = q[(i + 1) & 3];
            if (u.x >= in.x) a[na++] = u;
            if ((u.x >= in.x) != (v.x >= in.x)) a[na++] = ImVec2(in.x, u.y + (v.y - u.y) * (in.x - u.x) / (v.x - u.x));
        }
        for (int i = 0; i < na; i++)  // left of the right end
        {
            ImVec2 u = a[i], v = a[(i + 1) % na];
            if (u.x <= end) b[nb++] = u;
            if ((u.x <= end) != (v.x <= end)) b[nb++] = ImVec2(end, u.y + (v.y - u.y) * (end - u.x) / (v.x - u.x));
        }
        for (int i = 0; i < nb; i++) b[i] = P(b[i].x, b[i].y);
        if (nb >= 3) L->AddConvexPolyFilled(b, nb, Blue);
    }
}

void Frame(Rect r)
{
    Fill({ r.x + 5, r.y + 5, r.w, r.h }, Ink);
    Fill(r, Paper);
    Border(r, Ink, 3);
}

float Tag(float x, float y, const char* s)
{
    Rect r = { x, y, std::ceil(TextSize(FontHead, 20, s).x) + 18, 27 };
    if (Rtl()) { r.y -= 3; r.h += 4; }   // (its letters reach higher and lower than capitals)
    Fill(r, Yellow);
    Border(r, Ink, 1);
    TextMiddle(FontHead, 20, r, Ink, s);
    return r.w;
}

void TiltedTag(float x, float y, const char* s, float deg)
{
    int from = L->VtxBuffer.Size;
    Rect r = { x, y, std::ceil(TextSize(FontHead, 17, s).x) + 20, 31 };
    smooth = true;
    Fill({ r.x + 4, r.y + 4, r.w, r.h }, Ink);
    Fill(r, Ink);
    Fill({ r.x + 2.5f, r.y + 2.5f, r.w - 5, r.h - 5 }, Yellow);
    smooth = false;
    TextMiddle(FontHead, 17, r, Ink, s);
    Turn(from, x, y, deg);
}

void Tick(float x, float y, float z, ImU32 c, float thick)
{
    auto at = [&](float u, float v) { return P(x + z * (Rtl() ? 1 - u : u), y + z * v); };
    ImVec2 p[3] = { at(0, 0.55f), at(0.36f, 0.88f), at(1, 0.1f) };
    L->AddPolyline(p, 3, c, 0, thick * K);
}

void FocusRing(Rect r) { Border({ r.x - 4, r.y - 4, r.w + 8, r.h + 8 }, BlueInk, 2.5f); }

// ---------------------------------------------------------------- the backdrop

static float Clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

// the inner shadow's darkness at a distance from the edge (design px)
static float Edge(float e) { return 0.9f / (1 + std::exp((e - 30) / 30)); }

void Backdrop(unsigned char* out, int w, int h, float s, bool mirrored, const unsigned char* art, int aw, int ah)
{
    const float cover = art ? std::max((float)w / (float)aw, (float)h / (float)ah) : 1;
    const float fw = (float)w, fh = (float)h, cx = fw * 0.78f, cy = fh * 0.86f, diag = std::sqrt(fw * fw + fh * fh);
    const float dirx = std::cos(0.6108652f), diry = std::sin(0.6108652f), along = fw * dirx + fh * diry;   // 35 degrees
    const float step = 9 * s, glow = std::min(fw, fh) * 0.55f;
    for (int yi = 0; yi < h; yi++)
        for (int xi = 0; xi < w; xi++)
        {
            float x = (float)xi + 0.5f, y = (float)yi + 0.5f;
            float t = (x * dirx + y * diry) / along;
            float c[3] = { 20 + 18 * t, 26 + 24 * t, 40 + 34 * t };
            float dx = x - cx, dy = y - cy, dist = std::sqrt(dx * dx + dy * dy);
            auto over = [&c](float r, float g, float b, float a) {
                c[0] += (r - c[0]) * a; c[1] += (g - c[1]) * a; c[2] += (b - c[2]) * a;
            };
            if (art)
            {
                float u = std::min((float)aw - 1.001f, std::max(0.0f, (x - fw / 2) / cover + (float)aw / 2 - 0.5f));
                float v = std::min((float)ah - 1.001f, std::max(0.0f, (y - fh / 2) / cover + (float)ah / 2 - 0.5f));
                int iu = (int)u, iv = (int)v;
                float a = u - (float)iu, b = v - (float)iv;
                const unsigned char* q = art + ((size_t)iv * (size_t)aw + (size_t)iu) * 4;
                const unsigned char* q2 = q + (size_t)aw * 4;
                for (int i = 0; i < 3; i++)
                    c[i] = ((float)q[i] * (1 - a) + (float)q[i + 4] * a) * (1 - b) + ((float)q2[i] * (1 - a) + (float)q2[i + 4] * a) * b;
            }
            else
            {
            // the rays: 18 of them, as wide as the gaps, their edges one pixel soft
            float turn = std::atan2(dy, dx) / 6.2831853f * 18;
            float f = turn - std::floor(turn);                        // 0 .. 0.5 is a ray
            float soft = std::min(std::min(f, 1 - f), std::fabs(f - 0.5f)) * dist * 6.2831853f / 18;
            over(140, 190, 255, 26 / 255.0f * (f < 0.5f ? Clamp01(0.5f + soft) : Clamp01(0.5f - soft)));
            // the blue dots, larger towards the light
            int row = (int)(y / step);
            float ox = (float)(row % 2) * step / 2, gx = (std::floor((x - ox) / step) + 0.5f) * step + ox, gy = ((float)row + 0.5f) * step;
            float gd = std::sqrt((gx - cx) * (gx - cx) + (gy - cy) * (gy - cy)) / diag;
            float rad = step * 0.42f * std::max(0.0f, 1 - gd * 1.6f);
            if (rad > 0.4f)
                over(95, 180, 255, 70 / 255.0f * Clamp01(rad - std::sqrt((x - gx) * (x - gx) + (y - gy) * (y - gy)) + 0.5f));
            over(120, 200, 255, 70 / 255.0f * std::max(0.0f, 1 - dist / glow));
            }
            // the halftone's black dots every 5 px, and the dark edges
            float lx = x / s, ly = y / s, hx = std::fmod(lx, 5.0f) - 2.5f, hy = std::fmod(ly, 5.0f) - 2.5f;
            float dot = 0.35f * Clamp01((1.6f - std::sqrt(hx * hx + hy * hy)) / 0.6f);
            float dark = 1 - (1 - Edge(std::min(lx, fw / s - lx))) * (1 - Edge(std::min(ly, fh / s - ly)));
            over(0, 0, 0, 1 - (1 - dot) * (1 - dark));
            unsigned char* o = out + ((size_t)yi * (size_t)w + (size_t)(mirrored && !art ? w - 1 - xi : xi)) * 4;
            for (int i = 0; i < 3; i++) o[i] = (unsigned char)(c[i] + 0.5f);
            o[3] = 255;
        }
}
}
