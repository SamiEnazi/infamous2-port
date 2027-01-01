/*
 * vk_overlay_trophies.inc -- [trophies] the trophy popup, the grade badges and the
 * trophies' icons. Included by vk_overlay.cpp after vk_overlay_menu.inc (it draws with
 * the menu's helpers); the F2 > Trophies page itself is page_trophies in the menu.
 *
 * Nothing of the game is in the port: the badges (Bronze, Silver, Gold, Platinum)
 * are drawn here; the names, descriptions, grades and icons are read at run time
 * from the player's own TROPHY.TRP (ps3_trophy_ui.h, sceNpTrophy.c).
 *
 * The popup: sceNpTrophyUnlockTrophy -> vk_overlay_trophy(id) (any thread) queues it;
 * one at a time (a platinum right after the trophy that earned it), top right (top
 * left when the HUD is there): the trophy's icon with its grade badge, "TROPHY
 * UNLOCKED", the grade, the name and the description, a bar for the time left;
 * it slides in, stays ~6 s and fades. Not while RecompLauncher shows its own
 * (sceNpTrophy.c asks ps3_ach_quiet). Timed script: "trophy=<id>" shows trophy
 * <id>'s popup as a preview (nothing unlocks).
 *
 * The icons: decoded on their own thread (stb_image, as the mods' pictures), made
 * ImGui textures on the render thread at most one a frame, all freed when neither
 * the Trophies page nor a popup shows them.
 */
#include "../../include/ps3emu/ps3_trophy_ui.h"
#include <time.h>

/* ---- grades ---------------------------------------------------------------- */
static bool tro_pt(void) { const char* l = getenv("PS3_LANG"); return l && !strncmp(l, "pt", 2); }
static ImU32 trophy_col(char g, float a)
{
    switch (g) {
    case 'P': return rgba(0xbf, 0xdf, 0xf5, a);   /* platinum: a cold blue-white */
    case 'G': return rgba(0xf2, 0xc1, 0x4e, a);
    case 'S': return rgba(0xc9, 0xd1, 0xda, a);
    case 'B': return rgba(0xd0, 0x88, 0x52, a);
    default:  return rgba(0x8f, 0xa1, 0xb3, a);
    }
}
static const char* trophy_grade_name(char g)
{
    const bool pt = tro_pt();
    switch (g) {
    case 'P': return pt ? "Platina" : "Platinum";
    case 'G': return pt ? "Ouro" : "Gold";
    case 'S': return pt ? "Prata" : "Silver";
    case 'B': return "Bronze";
    default:  return pt ? "Secreto" : "Secret";
    }
}
static int trophy_points(char g) { return g == 'P' ? 180 : g == 'G' ? 90 : g == 'S' ? 30 : 15; }   /* the PS3's weights */
static ImU32 col_a(ImU32 c, float a) { return (c & 0x00FFFFFFu) | ((ImU32)((float)((c >> 24) & 255u) * a + 0.5f) << 24); }

/* A cup in the 24-unit box around c: filled (the badge) or stroked (the rail's icon). */
static void trophy_cup(ImDrawList* dl, ImVec2 c, float size, ImU32 col, bool filled)
{
    const float k = size / 24.0f, th = 2.0f * k;
    auto P = [&](float x, float y) { return ImVec2(c.x + (x - 12.0f) * k, c.y + (y - 12.0f) * k); };
    dl->PathLineTo(P(6.5f, 4)); dl->PathLineTo(P(17.5f, 4)); dl->PathLineTo(P(17.5f, 9));
    dl->PathArcTo(P(12, 9), 5.5f * k, 0.0f, 3.14159f, 12);
    if (filled) dl->PathFillConvex(col); else dl->PathStroke(col, ImDrawFlags_Closed, th);
    dl->PathArcTo(P(17.5f, 7.5f), 2.6f * k, -1.5708f, 1.5708f, 8); dl->PathStroke(col, 0, th * (filled ? 0.8f : 1.0f));
    dl->PathArcTo(P(6.5f, 7.5f), 2.6f * k, 1.5708f, 4.7124f, 8);   dl->PathStroke(col, 0, th * (filled ? 0.8f : 1.0f));
    if (filled) {
        dl->AddRectFilled(P(11, 14), P(13, 17.5f), col);
        dl->AddRectFilled(P(8, 17.5f), P(16, 20), col, 1.0f * k);
    } else {
        dl->AddLine(P(12, 14.5f), P(12, 18), col, th);
        dl->AddLine(P(8, 20), P(16, 20), col, th);
    }
}

/* The grade badge: a disc in the grade's colour with a cup; dark and grey when locked;
 * grade 0 / '?': a secret trophy (a "?"). */
static void trophy_badge(ImDrawList* dl, ImVec2 c, float r, char g, bool lit, float a)
{
    const bool secret = !g || g == '?';
    const ImU32 gc = trophy_col(secret ? 0 : g, a);
    if (lit && g == 'P') dl->AddCircleFilled(c, r * 1.22f, trophy_col('P', 0.18f * a), 32);   /* the platinum's glow */
    dl->AddCircleFilled(c, r, lit ? rgba(0x14, 0x1a, 0x22, 0.95f * a) : rgba(0x10, 0x15, 0x1b, 0.90f * a), 32);
    /* locked: the grade still shows, dimmed (a secret one: grey) */
    dl->AddCircle(c, r - S(0.75f), lit ? gc : secret ? rgba(255, 255, 255, 0.16f * a) : col_a(gc, 0.55f), 32, r > S(14) ? S(2.0f) : S(1.5f));
    if (lit) dl->AddCircle(c, r * 0.80f, col_a(gc, 0.22f), 32, S(1.0f));
    if (secret) {
        const float px = r * 1.15f / s_scale;
        const float w = tw(f_bold(), px, "?");
        txt(dl, f_bold(), px, ImVec2(c.x - w * 0.5f, c.y - S(px) * 0.55f), lit ? gc : rgba(0x7f, 0x91, 0xa3, a), "?");
        return;
    }
    trophy_cup(dl, ImVec2(c.x, c.y + r * 0.04f), r * 1.18f, lit ? gc : col_a(gc, 0.62f), true);
}

/* letter-spaced caps, UTF-8 aware ("TROFÉU DESBLOQUEADO") */
static float txt_spaced_u8(ImDrawList* dl, ImFont* f, float px, ImVec2 p, ImU32 col, const char* t, float sp)
{
    if (vk_ov_lang() != VK_OV_EN) return txt_spaced(dl, f, px, p, col, t, sp);   /* [lang] */
    float x = p.x;
    for (const char* c = t; *c; ) {
        const unsigned char u = (unsigned char)*c;
        const int n = u < 0x80 ? 1 : (u >> 5) == 6 ? 2 : (u >> 4) == 14 ? 3 : (u >> 3) == 30 ? 4 : 1;
        const char* e = c + n;
        for (const char* q = c + 1; q < e; q++) if (!*q) { e = q; break; }
        if (dl) dl->AddText(f, S(px), ImVec2(x, p.y), col, c, e);
        x += f->CalcTextSizeA(S(px), FLT_MAX, 0.0f, c, e).x + S(sp);
        c = e;
    }
    return x - p.x;
}

/* "25 Nov 2026" / "25 Nov 2026, 14:03" in local time; the month in the menu's language when that is Portuguese or Spanish */
static std::string trophy_when(uint64_t unix_secs, bool clock)
{
    if (!unix_secs) return std::string();
    const time_t t = (time_t)unix_secs;
    struct tm tm;
#ifdef _WIN32
    if (localtime_s(&tm, &t)) return std::string();
#else
    if (!localtime_r(&t, &tm)) return std::string();
#endif
    char b[64];
    strftime(b, sizeof b, clock ? "%d %b %Y, %H:%M" : "%d %b %Y", &tm);
    static const char kMonth[2][12][4] = { { "jan", "fev", "mar", "abr", "mai", "jun", "jul", "ago", "set", "out", "nov", "dez" },
                                           { "ene", "feb", "mar", "abr", "may", "jun", "jul", "ago", "sep", "oct", "nov", "dic" } };
    const int l = vk_ov_lang();
    if ((l == VK_OV_PT || l == VK_OV_ES) && tm.tm_mon >= 0 && tm.tm_mon < 12) memcpy(b + 3, kMonth[l == VK_OV_ES][tm.tm_mon], 3);
    return b[0] == '0' ? std::string(b + 1) : std::string(b);
}

/* ---- the icons ------------------------------------------------------------- */
struct TroTex { int id; ImTextureData* tex; int state; };   /* state 0 loading, 1 ready, -1 none */
struct TroDone { int id; unsigned gen; std::vector<unsigned char> rgba; int w, h; bool ok; };
static std::vector<TroTex> s_tro_tex;           /* render thread */
static std::mutex s_tro_lock;                   /* below */
static std::vector<int> s_tro_queue;
static std::vector<TroDone> s_tro_done;
static bool s_tro_worker;
static unsigned s_tro_gen;

static void trophies_worker(void)
{
    for (;;) {
        int id;
        unsigned gen;
        {
            std::lock_guard<std::mutex> g(s_tro_lock);
            if (s_tro_queue.empty()) { s_tro_worker = false; return; }
            id = s_tro_queue.front();
            s_tro_queue.erase(s_tro_queue.begin());
            gen = s_tro_gen;
        }
        TroDone d;
        d.id = id; d.gen = gen; d.w = d.h = 0; d.ok = false;
        size_t n = 0;
        unsigned char* png = ps3_trophy_ui_icon_png(id, &n);
        if (png && n > 0 && n < (8u << 20)) {
            int w = 0, h = 0, comp = 0;
            unsigned char* px = stbi_load_from_memory(png, (int)n, &w, &h, &comp, 4);
            if (px && w > 0 && h > 0 && w <= 1024 && h <= 1024) {
                d.rgba.assign(px, px + (size_t)w * h * 4);
                d.w = w; d.h = h; d.ok = true;
            }
            if (px) stbi_image_free(px);
        }
        free(png);
        std::lock_guard<std::mutex> g(s_tro_lock);
        s_tro_done.push_back(std::move(d));
    }
}

/* Trophy id's icon: NULL while it loads or when the pack has none. *state: 0 loading, 1, -1. */
static ImTextureData* trophy_icon(int id, int* state)
{
    for (TroTex& t : s_tro_tex)
        if (t.id == id) { if (state) *state = t.state; return t.state == 1 ? t.tex : NULL; }
    s_tro_tex.push_back({ id, NULL, 0 });
    if (state) *state = 0;
    std::lock_guard<std::mutex> g(s_tro_lock);
    s_tro_queue.push_back(id);
    if (!s_tro_worker) { s_tro_worker = true; std::thread(trophies_worker).detach(); }
    return NULL;
}

static void trophies_release_all(void)
{
    for (TroTex& t : s_tro_tex)
        if (t.tex) { t.tex->WantDestroyNextFrame = true; s_pics_dying.push_back(t.tex); }   /* pics_tick frees them */
    s_tro_tex.clear();
    std::lock_guard<std::mutex> g(s_tro_lock);
    s_tro_queue.clear();
    s_tro_done.clear();
    s_tro_gen++;
}

/* ---- the popup -------------------------------------------------------------- */
enum { TRO_QMAX = 16 };
static const double kTroIn = 0.35, kTroOut = 0.45, kTroShow = 6.5;
static std::mutex s_pop_lock;
static std::vector<int> s_pop_q;                /* any thread */
static int    s_pop_id = -1;                    /* render thread: the one showing (or waiting for its icon) */
static double s_pop_t0, s_pop_asked;

static void trophy_keep_drawing(double until)
{
    { std::lock_guard<std::mutex> g(s_notice_lock); if (until > s_notice_until) s_notice_until = until; }
    update_active();
}

extern "C" void vk_overlay_trophy(int id)
{
    if (!s_enabled) return;
    {
        std::lock_guard<std::mutex> g(s_pop_lock);
        if (s_pop_q.size() >= TRO_QMAX) return;
        s_pop_q.push_back(id);
    }
    fprintf(stderr, "[overlay] trophy popup #%d queued\n", id);
    trophy_keep_drawing(now_s() + kTroShow + 1.5);
}

/* Once a frame (render thread, ImGui lock held, after NewFrame). */
static void trophies_tick(double now)
{
    (void)now;
    const bool page = s_open && tab_page(s_tab) == TAB_TROPHIES;
    bool queued;
    { std::lock_guard<std::mutex> g(s_pop_lock); queued = !s_pop_q.empty(); }
    if (!page && s_pop_id < 0 && !queued) { if (!s_tro_tex.empty()) trophies_release_all(); return; }
    TroDone d;
    bool have = false;
    {
        std::lock_guard<std::mutex> g(s_tro_lock);
        if (!s_tro_done.empty()) { d = std::move(s_tro_done.front()); s_tro_done.erase(s_tro_done.begin()); have = true; }
    }
    if (!have || d.gen != s_tro_gen) return;
    for (TroTex& t : s_tro_tex) {
        if (t.id != d.id || t.state != 0) continue;
        if (!d.ok) { t.state = -1; break; }
        ImTextureData* tex = new ImTextureData();
        tex->Create(ImTextureFormat_RGBA32, d.w, d.h);
        memcpy(tex->Pixels, d.rgba.data(), (size_t)d.w * d.h * 4);
        tex->UseColors = true;
        ImGui::RegisterUserTexture(tex);
        t.tex = tex; t.state = 1;
        break;
    }
}

static void draw_trophy_popup(double now)
{
    if (s_pop_id < 0) {
        std::lock_guard<std::mutex> g(s_pop_lock);
        if (s_pop_q.empty()) return;
        s_pop_id = s_pop_q.front();
        s_pop_q.erase(s_pop_q.begin());
        s_pop_t0 = 0; s_pop_asked = now;
    }
    int ist = 0;
    ImTextureData* tex = trophy_icon(s_pop_id, &ist);
    if (s_pop_t0 == 0) {
        if (ist == 0 && now - s_pop_asked < 0.6) { trophy_keep_drawing(now + 1.0); return; }   /* its icon first */
        s_pop_t0 = now;
        trophy_keep_drawing(now + kTroShow + 0.2);
    }
    const double t = now - s_pop_t0;
    if (t >= kTroShow) {
        s_pop_id = -1;
        bool more;
        { std::lock_guard<std::mutex> g(s_pop_lock); more = !s_pop_q.empty(); }
        if (more) trophy_keep_drawing(now + kTroShow + 1.5);
        return;
    }
    ps3_trophy_info ti;
    const bool known = ps3_trophy_ui_get(s_pop_id, &ti) != 0;
    if (!known) { memset(&ti, 0, sizeof ti); ti.id = s_pop_id; ti.grade = 'B'; snprintf(ti.name, sizeof ti.name, "Trophy #%d", s_pop_id); }
    const float in = (float)(t < kTroIn ? t / kTroIn : 1.0);
    const float ease = 1.0f - (1.0f - in) * (1.0f - in) * (1.0f - in);
    const float a = (float)(t > kTroShow - kTroOut ? (kTroShow - t) / kTroOut : 1.0) * (0.25f + 0.75f * ease);

    VkOvNames names;   /* [lang] */
    ImDrawList* dl = ImGui::GetForegroundDrawList();
    const ImGuiIO& io = ImGui::GetIO();
    const float W = io.DisplaySize.x;
    const float pad = S(14), isz = S(64), w = S(400);
    const float tx_off = pad + isz + S(14), text_w = w - tx_off - pad;
    const char* detail = ti.detail[0] ? ti.detail : "";
    const float desc_h = detail[0] ? f_reg()->CalcTextSizeA(S(13.5f), FLT_MAX, text_w, detail).y : 0.0f;
    const float text_h = S(14) + S(5) + S(24) + (desc_h > 0 ? S(4) + desc_h : 0.0f);
    const float h = std::max(isz, text_h) + 2 * pad + S(4);
    const bool left = s_hud && !s_open && hud_corner_seen() == 1;      /* the HUD is top right: the popup goes left */
    const float slide = (1.0f - ease) * S(48);
    const float x0 = left ? S(26) - slide : W - S(26) - w + slide, y0 = S(26);
    const ImVec2 A(x0, y0), B(x0 + w, y0 + h);
    const ImU32 gc = trophy_col(ti.grade, 1.0f);

    if (ti.grade == 'P') dl->AddRectFilled(ImVec2(A.x - S(3), A.y - S(3)), ImVec2(B.x + S(3), B.y + S(3)), trophy_col('P', 0.10f * a), S(15));
    dl->AddRectFilled(A, B, rgba(5, 8, 13, 0.88f * a), S(12));
    dl->AddRect(A, B, ti.grade == 'P' ? trophy_col('P', 0.45f * a) : rgba(255, 255, 255, 0.10f * a), S(12), 0, S(1));
    /* the time left: a thin bar in the grade's colour along the bottom */
    { const float f = (float)(1.0 - t / kTroShow);
      const float bx0 = A.x + S(12), bx1 = B.x - S(12);
      dl->AddRectFilled(ImVec2(bx0, B.y - S(4)), ImVec2(bx1, B.y - S(2)), rgba(255, 255, 255, 0.06f * a), S(1));
      dl->AddRectFilled(ImVec2(bx0, B.y - S(4)), ImVec2(bx0 + (bx1 - bx0) * f, B.y - S(2)), col_a(gc, 0.55f * a), S(1)); }
    /* the icon (from the pack) with the badge on its corner, else the badge alone */
    const ImVec2 ia(A.x + pad, A.y + (h - S(4) - isz) * 0.5f), ib(ia.x + isz, ia.y + isz);
    if (tex) {
        dl->AddImageRounded(tex->GetTexRef(), ia, ib, ImVec2(0, 0), ImVec2(1, 1), IM_COL32(255, 255, 255, (int)(255 * a)), S(8));
        dl->AddRect(ia, ib, rgba(255, 255, 255, 0.10f * a), S(8), 0, S(1));
        trophy_badge(dl, ImVec2(ib.x - S(2), ib.y - S(2)), S(12), ti.grade, true, a);
    } else {
        trophy_badge(dl, ImVec2((ia.x + ib.x) * 0.5f, (ia.y + ib.y) * 0.5f), isz * 0.46f, ti.grade, true, a);
    }
    /* the text */
    const float tx = A.x + tx_off;
    float y = A.y + (h - S(4) - text_h) * 0.5f;
    txt_spaced_u8(dl, f_semi(), 11, ImVec2(tx, y), col_a(gc, a), tro_pt() ? "TROFÉU DESBLOQUEADO" : "TROPHY UNLOCKED", 1.4f);
    { const char* gn = trophy_grade_name(ti.grade);
      const float pw = tw(f_semi(), 11, gn) + S(12);
      rect(dl, ImVec2(B.x - pad - pw, y - S(2)), ImVec2(B.x - pad, y + S(15)), col_a(gc, 0.16f * a), 4);
      txt(dl, f_semi(), 11, ImVec2(B.x - pad - pw + S(6), y), col_a(gc, a), gn); }
    y += S(14) + S(5);
    { const float tw0 = tw_cond(24, ti.name);
      const float sq = squeeze(ti.name), sx = tw0 <= text_w ? sq : std::max(0.6f, sq * text_w / tw0);
      txt_cond(dl, 24, ImVec2(tx, y - S(2)), rgba(0xe9, 0xee, 0xf3, a), ti.name, sx); }
    y += S(24);
    if (desc_h > 0) { y += S(4); dl->AddText(f_reg(), S(13.5f), ImVec2(tx, y), rgba(0xb8, 0xc4, 0xcf, a), detail, NULL, text_w); }
}
