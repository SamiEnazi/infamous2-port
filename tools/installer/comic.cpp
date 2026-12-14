// comic.cpp -- see comic.h. The shapes, colours and sizes are those of tools/setup_exe/Comic.cs.
#include "comic.h"
#include "imgui_internal.h"
#include <algorithm>
#include <cmath>

namespace Comic
{
static ImDrawList* L;
static float K = 1;
static bool smooth;   // what will be tilted gets soft edges (an upright box's are sharp on the pixels)

static ImVec2 P(float x, float y) { return ImVec2(x * K, y * K); }

void Begin(ImDrawList* list, float scale) { L = list; K = scale; }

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

std::string Upper(const std::string& s)
{
    std::string o = s;
    for (char& ch : o) if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
    return o;
}

ImVec2 TextSize(FontId f, float em, const std::string& s, float wrap)
{
    ImVec2 z = Fonts_Get(f)->CalcTextSizeA(Fonts_Size(f, em * K), FLT_MAX, wrap * K, s.c_str(), s.c_str() + s.size());
    return ImVec2(z.x / K, z.y / K);
}

float Text(FontId f, float em, float x, float y, ImU32 c, const std::string& s, float wrap)
{
    L->AddText(Fonts_Get(f), Fonts_Size(f, em * K), P(x, y), c, s.c_str(), s.c_str() + s.size(), wrap * K);
    return TextSize(f, em, s, wrap).y;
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

void TextMiddle(FontId f, float em, Rect r, ImU32 c, const std::string& s)
{
    float t, b;
    Caps(f, em, &t, &b);
    Text(f, em, r.x + (r.w - TextSize(f, em, s).x) / 2, r.y + r.h / 2 - (t + b) / 2, c, s);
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

static void BurstShape(Rect r, float grow, float off, ImVec2* out)
{
    float cx = r.x + r.w / 2, cy = r.y + r.h / 2;
    for (int i = 0; i < BurstN; i++)
        out[i] = P(cx + (BurstPts[i * 2] / 100 * r.w - r.w / 2) * grow + off, cy + (BurstPts[i * 2 + 1] / 100 * r.h - r.h / 2) * grow + off);
}

bool BurstHit(Rect r, ImVec2 p)
{
    bool in = false;
    for (int i = 0, j = BurstN - 1; i < BurstN; j = i++)
    {
        float xi = r.x + BurstPts[i * 2] / 100 * r.w, yi = r.y + BurstPts[i * 2 + 1] / 100 * r.h;
        float xj = r.x + BurstPts[j * 2] / 100 * r.w, yj = r.y + BurstPts[j * 2 + 1] / 100 * r.h;
        if ((yi > p.y) != (yj > p.y) && p.x < (xj - xi) * (p.y - yi) / (yj - yi) + xi) in = !in;
    }
    return in;
}

static float WordWidth(const std::string& s, float em, float gap)
{
    float w = 0;
    for (char ch : s) w += TextSize(FontHead, em, std::string(1, ch)).x + gap;
    return w - gap;
}

static void Word(const std::string& s, float em, float gap, float x, float y, ImU32 c)
{
    for (char ch : s)
    {
        std::string one(1, ch);
        Text(FontHead, em, x, y, c, one);
        x += TextSize(FontHead, em, one).x + gap;
    }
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
    for (const char* c = word; *c; c++) { if (*c == '\n') n = 2; else lines[n - 1] += *c; }
    float em = 44 * grow, wide = 1, top, bottom;
    for (int i = 0; i < n; i++) wide = std::max(wide, WordWidth(lines[i], em, 2.5f));
    Caps(FontHead, em, &top, &bottom);
    float tall = (bottom - top) + (float)(n - 1) * em * 1.02f;
    // the word stays inside the burst's middle
    float k = std::min(1.0f, std::min(r.w * 0.60f * grow / wide, r.h * 0.46f * grow / tall));
    em *= k;
    Caps(FontHead, em, &top, &bottom);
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
    return std::ceil(TextSize(FontBody, CaptionEm, Upper(s), w - 30).y) + 22 + (bar ? 26.0f : 0.0f);
}

void Caption(Rect r, float deg, ImU32 bg, ImU32 fg, const std::string& s, double pct, float phase)
{
    int from = L->VtxBuffer.Size;
    smooth = deg != 0;
    Fill({ r.x + 5, r.y + 5, r.w, r.h }, Ink);
    Fill(r, Ink);
    Fill({ r.x + 3, r.y + 3, r.w - 6, r.h - 6 }, bg);
    smooth = false;
    Text(FontBody, CaptionEm, r.x + 15, r.y + 10, fg, Upper(s), r.w - 30);
    if (pct >= 0) Bar({ r.x + 17, r.y + r.h - 30, r.w - 34, 18 }, pct, phase);
    if (deg != 0) Turn(from, r.x + r.w / 2, r.y + r.h / 2, deg);
}

void Bar(Rect r, double pct, float phase)
{
    Fill(r, Ink);
    Rect in = { r.x + 3, r.y + 3, r.w - 6, r.h - 6 };
    Fill(in, White);
    float end = in.x + in.w * (float)std::min(1.0, std::max(0.0, pct));
    if (end - in.x < 0.5f) return;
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
    ImVec2 p[3] = { P(x, y + z * 0.55f), P(x + z * 0.36f, y + z * 0.88f), P(x + z, y + z * 0.1f) };
    L->AddPolyline(p, 3, c, 0, thick * K);
}

void FocusRing(Rect r) { Border({ r.x - 4, r.y - 4, r.w + 8, r.h + 8 }, BlueInk, 2.5f); }

// ---------------------------------------------------------------- the backdrop

static float Clamp01(float v) { return v < 0 ? 0 : v > 1 ? 1 : v; }

// the inner shadow's darkness at a distance from the edge (design px)
static float Edge(float e) { return 0.9f / (1 + std::exp((e - 30) / 30)); }

void Backdrop(unsigned char* out, int w, int h, float s, const unsigned char* art, int aw, int ah)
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
            unsigned char* o = out + ((size_t)yi * (size_t)w + (size_t)xi) * 4;
            for (int i = 0; i < 3; i++) o[i] = (unsigned char)(c[i] + 0.5f);
            o[3] = 255;
        }
}
}
