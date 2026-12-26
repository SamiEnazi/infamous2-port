/* vk_overlay_guns.inc -- [guns] simple bright lines for the bullets of Cole's guns (libs/game/pc_guns.h), until they have their real
 * effects; and the keys F8 (the next gun) and F9 (the next bullet), until there is a Weapons page. Included by vk_overlay.cpp.
 * PS3_PC_GUNS_LINES=0: no lines; 2: only the kinds pc_guns_fx.c does not draw yet (chain, ball, burst, beam) = what it is with the effects on. Nothing here runs while PS3_PC_GUNS is off. */
#include "../game/pc_guns_game.h"
#include "../game/pc_fp.h"
#include "../../include/ps3emu/ps3_pad_icons.h"
extern "C" unsigned long long ps3_ms_now(void);
extern "C" int pc_dbg_shown_camera(pc_dbg_camera* out);

static pc_shot s_gun_shot[PC_SHOTS_MAX];
static int s_gun_lines = -1;
static uint32_t s_gun_frame;
static double s_gun_t;
static int guns_drawn(double now)                        /* how many there are to draw; none when the game stands still (a menu, a pause) */
{
    if (!pc_guns_on()) return 0;
    if (s_gun_lines < 0) { const char* e = getenv("PS3_PC_GUNS_LINES"); s_gun_lines = e && *e == '0' ? 0 : e && *e == '2' ? 2 : 1; }
    if (!s_gun_lines) return 0;
    pc_shot one; uint32_t f = 0;
    int n = pc_guns_shots_read(&one, 1, &f);
    if (n && s_gun_lines == 2) {                         /* the Glock's shots alone do not wake the overlay */
        static thread_local pc_shot all[PC_SHOTS_MAX];   /* (the window's thread and the drawing one both ask) */
        const int m = pc_guns_shots_read(all, PC_SHOTS_MAX, &f);
        n = 0; for (int i = 0; i < m; i++) n += all[i].kind > PC_SHOT_FLASH;
    }
    if (f != s_gun_frame) { s_gun_frame = f; s_gun_t = now; }
    return n && now - s_gun_t < 0.15;
}
static void fp_poll(void)                                /* [first person] R3 or T changed it: the settings file remembers */
{
    static int was = -1;
    if (!pc_fp_on()) return;
    const int is = pc_fp_wanted();
    if (was >= 0 && is != was) set_value(V_FP, "%d", is);
    was = is;
    /* once, some time into playing: how it is reached. The file then has a value and this never comes again (not when a script plays) */
    static int hint = -1; static double since, next;
    if (hint < 0) hint = !s_saved[V_FP][0] && !getenv(kVar[V_FP]) && !getenv("PS3_PC_FP") && !getenv("PAD_SCRIPT") && !getenv("PS3_PAD_FILE");
    const double t = now_s();
    if (!hint || t < next) return;
    next = t + 0.5;
    if (is) { hint = 0; return; }
    if (ps3_title_view_gameplay(ps3_ms_now()) != 1 || s_open) { since = 0.0; return; }
    if (!(since > 0.0)) { since = t; return; }
    if (t - since < 25.0) return;
    hint = 0; set_value(V_FP, "%d", 0);
    notice_for(g_ps3_pad_icons.source > 0 ? "New: first person. Click the right stick." : "New: first person. Press T.", 9.0);
}
static void guns_poll(double now)                        /* the window's thread, all the time */
{
    static int was;
    fp_poll();
    if (!pc_guns_on()) return;
    const int is = guns_drawn(now);
    if (is) __atomic_or_fetch(&g_pc_debug_world, 4, __ATOMIC_ACQ_REL);        /* the picture's camera is kept (vk_upscale.inc) */
    else if (was) __atomic_and_fetch(&g_pc_debug_world, ~4, __ATOMIC_ACQ_REL);
    if (is != was) { was = is; update_active(); }
}
static bool guns_key(int k, bool press)
{
    static int keys = -1; if (keys < 0) { const char* e = getenv("PS3_PC_GUNS_KEYS"); keys = e && *e == '1'; }     /* (tests: a player has the page and L1 with the D-pad) */
    if ((k != SDLK_F8 && k != SDLK_F9) || !keys || !pc_guns_on()) return false;
    if (press) { char s[80]; pc_guns_key(k == SDLK_F9, s, sizeof s); vk_overlay_notice(s); }
    return true;
}

typedef struct { pc_dbg_camera cam; ImDrawList* dl; float x0, y0, w, h; } gun_pen;
static bool gun_point(const gun_pen* p, const float v[3], ImVec2* o, float* z)
{
    float x, y;
    if (!pc_dbg_point(&p->cam, v, &x, &y, z)) return false;
    *o = ImVec2(p->x0 + x * p->w, p->y0 + y * p->h);
    return true;
}
static void gun_line(const gun_pen* p, const float a[3], const float b[3], ImU32 glow, ImU32 core, float cm)
{
    float u[3], v[3], du = 0, dv = 0;                    /* what is behind the eye is cut off */
    for (int k = 0; k < 3; k++) { u[k] = a[k]; v[k] = b[k]; du += (a[k] - p->cam.eye[k]) * p->cam.ahead[k]; dv += (b[k] - p->cam.eye[k]) * p->cam.ahead[k]; }
    const float near_ = 25.0f;
    if (du < near_ && dv < near_) return;
    if (du < near_ || dv < near_) { const float t = (near_ - du) / (dv - du); float* c = du < near_ ? u : v; for (int k = 0; k < 3; k++) c[k] = a[k] + (b[k] - a[k]) * t; }
    ImVec2 q, r; float zq, zr;
    if (!gun_point(p, u, &q, &zq) || !gun_point(p, v, &r, &zr)) return;
    const float z = zq < zr ? zq : zr, px = cm * 0.5f * p->h / ((z > 100.0f ? z : 100.0f) * p->cam.tan_y), t = px < 1.2f ? 1.2f : px > 14.0f ? 14.0f : px;
    p->dl->AddLine(q, r, glow, t * 3.0f);
    p->dl->AddLine(q, r, core, t);
}
static void gun_star(const gun_pen* p, const float at[3], float cm, float cm_min, ImU32 col, uint32_t seed)
{
    ImVec2 c; float z;
    if (!gun_point(p, at, &c, &z)) return;
    float r = cm * 0.5f * p->h / (z * p->cam.tan_y); if (r < cm_min) r = cm_min; if (r > 0.2f * p->h) r = 0.2f * p->h;
    for (int i = 0; i < 6; i++) {
        seed = seed * 1664525u + 1013904223u;
        const float a = (float)i * 1.0472f + (float)(seed >> 24) / 256.0f, l = r * (0.6f + 0.4f * (float)((seed >> 12) & 255u) / 255.0f);
        p->dl->AddLine(c, ImVec2(c.x + cosf(a) * l, c.y + sinf(a) * l), col, r > 12.0f ? 2.5f : 1.5f);
    }
    p->dl->AddCircleFilled(c, r * 0.22f, col);
}
static void draw_guns(void)
{
    gun_pen p;
    const int n = pc_guns_shots_read(s_gun_shot, PC_SHOTS_MAX, 0);
    if (!n) return;
    const bool shown = pc_dbg_shown_camera(&p.cam) != 0;
    if (!shown) {                                        /* the renderer does not say with what camera the picture was made: the game's newest */
        pc_guns_state s;
        if (!pc_guns_read(&s)) return;
        memset(&p.cam, 0, sizeof p.cam);
        memcpy(p.cam.eye, s.cam_eye, 12); memcpy(p.cam.right, s.cam_right, 12); memcpy(p.cam.up, s.cam_up, 12); memcpy(p.cam.ahead, s.cam_ahead, 12);
        p.cam.tan_x = s.cam_tan[0]; p.cam.tan_y = s.cam_tan[1]; p.cam.ok = 1;
    }
    static int said;
    if (!said++) fprintf(stderr, "[guns] lines drawn, with the %s camera%s\n", shown ? "picture's" : "game's", pc_dbg_camera_ok(&p.cam) ? "" : ": it is not a camera");
    if (!pc_dbg_camera_ok(&p.cam)) return;
    const ImVec2 px = ImGui::GetIO().DisplaySize;
    float part[4];
    vk_debug_picture(part);
    p.x0 = part[0] * px.x; p.y0 = part[1] * px.y; p.w = (part[2] - part[0]) * px.x; p.h = (part[3] - part[1]) * px.y;
    p.dl = ImGui::GetBackgroundDrawList();
    p.dl->PushClipRect(ImVec2(p.x0, p.y0), ImVec2(p.x0 + p.w, p.y0 + p.h), true);
    static const int tint[3][3] = { { 110, 200, 255 }, { 255, 190, 70 }, { 190, 120, 255 } };      /* Zap, Pinball, Tripwire */
    for (int i = 0; i < n; i++) {
        const pc_shot& s = s_gun_shot[i];
        if (s_gun_lines == 2 && s.kind <= PC_SHOT_FLASH) continue;      /* the effects have it */
        const int* t = tint[s.bullet >= 0 && s.bullet < 3 ? s.bullet : 0];
        const float left = s.life > 0 ? 1.0f - s.age / s.life : 0.0f, f = left < 0 ? 0 : left > 1 ? 1 : left;
        const ImU32 glow = IM_COL32(t[0], t[1], t[2], (int)(110 * f)), core = IM_COL32(235, 245, 255, (int)(255 * f));
        switch (s.kind) {
        case PC_SHOT_TRACER: {
            float d = 0; for (int k = 0; k < 3; k++) d += (s.b[k] - s.a[k]) * (s.b[k] - s.a[k]);
            d = sqrtf(d);
            const float g = s.age - s.start; float u = d > 1.0f ? g * s.speed / d : 1.0f; if (g < 0) break; if (u > 1) u = 1;
            float b[3]; for (int k = 0; k < 3; k++) b[k] = s.a[k] + (s.b[k] - s.a[k]) * u;
            gun_line(&p, s.a, b, glow, core, 4.0f);
            if (u < 1) gun_star(&p, b, 14.0f, 3.0f, core, s.id);
            break; }
        case PC_SHOT_FENCE: {                            /* crackles: the middle points jump 20 times a second */
            const float f2 = s.life - s.age < 1.0f ? s.life - s.age : 1.0f;
            float at[7][3];
            for (int k = 0; k < 7; k++) {
                uint32_t r = (s.id * 7919u + (uint32_t)(s.age * 20.0f) * 104729u + (uint32_t)k) * 2654435761u;
                for (int c = 0; c < 3; c++) { r = r * 1664525u + 1013904223u; at[k][c] = s.a[c] + (s.b[c] - s.a[c]) * (float)k / 6.0f + (k && k < 6 ? ((float)(r >> 20) / 4096.0f - 0.5f) * 24.0f : 0.0f); }
            }
            for (int k = 0; k < 6; k++) gun_line(&p, at[k], at[k + 1], IM_COL32(t[0], t[1], t[2], (int)(110 * f2)), IM_COL32(235, 225, 255, (int)(230 * f2)), 3.0f);
            break; }
        case PC_SHOT_CHAIN: case PC_SHOT_BEAM: gun_line(&p, s.a, s.b, glow, core, s.kind == PC_SHOT_BEAM ? 7.0f : 5.0f); break;
        case PC_SHOT_BALL: gun_star(&p, s.a, 60.0f + 60.0f * s.power, 8.0f, IM_COL32(200, 255, 170, 235), s.id + (uint32_t)(s.age * 25.0f)); break;
        case PC_SHOT_BURST: gun_star(&p, s.a, s.size, 20.0f, glow, s.id + (uint32_t)(s.age * 30.0f)); break;
        case PC_SHOT_MINE: gun_star(&p, s.a, 10.0f, 3.0f, IM_COL32(t[0], t[1], t[2], 220), s.id + (uint32_t)(s.age * 12.0f)); break;
        case PC_SHOT_FLASH: gun_star(&p, s.a, 22.0f, 5.0f, core, s.id); break;
        case PC_SHOT_HIT: if (s.age >= s.start) gun_star(&p, s.a, s.what & PC_HIT_DEFEATED ? 70.0f : s.what & PC_HIT_ENEMY ? 45.0f : 20.0f, 4.0f, s.what & PC_HIT_HEAD ? IM_COL32(255, 240, 120, (int)(255 * f)) : core, s.id); break;
        case PC_SHOT_ZAPPED: gun_star(&p, s.a, 90.0f, 6.0f, glow, s.id + (uint32_t)(s.age * 25.0f)); break;
        default: break;
        }
    }
    p.dl->PopClipRect();
}
