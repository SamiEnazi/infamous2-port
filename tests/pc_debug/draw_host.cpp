/* draw_host.cpp -- the debug tool's window drawn without the game: the real vk_overlay_debug.inc over made-up numbers, by a
 * small software rasteriser, into a PPM. For looking at it after a change.
 * usage: draw_host <page> <mode watch|use> <out.ppm> <NotoSans folder> [frames] [click x y] */
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
/* (SDL's headers do not go together with this compiler's intrinsics: the few names the window uses) */
typedef struct SDL_Window SDL_Window; typedef unsigned short SDL_Keymod; enum { SDL_KMOD_CTRL = 0xC0, SDL_KMOD_ALT = 0x300 };
#include "imgui.h"
#include "imgui_internal.h"
#include "vk_overlay_theme.h"

/* ---- what vk_overlay.cpp has ---- */
enum { DBG_OFF, DBG_WATCH, DBG_USE };
enum { PAD_L1 = 1 << 10, PAD_R1 = 1 << 11, PAD_CIRCLE = 1 << 13 };
static bool s_enabled = true, s_imgui_ready = true, s_sdl_ready; static volatile int s_dbg; static int s_open, s_hud = 1, s_hud_corner = 0, s_refresh_hz = 60;
static double s_open_t; static std::recursive_mutex s_imgui_lock; int g_pad_overlay_open;
static struct { void* sdl_window; unsigned render_width, render_height; } s_vk = { NULL, 1920, 1080 };
static char s_gpu_name[64] = "Test card"; static float s_scale = 1.0f; static double s_now;
static float S(float v) { return v * s_scale; }
static double now_s(void) { return s_now; }
static void update_active(void) {}
static void set_open(int) {}
static int  vk_overlay_saves_active(void) { return 0; }
static void notice_for(const char* t, double) { printf("notice: %s\n", t); }
static const char* port_fonts_dir(void) { return ""; }
static void mkdirs_for(const char*) {}
enum { V_N = 1, LOWEND_N = 1 }; static const char* const kVar[V_N] = { "X" }; static struct { const char* var; } kLowEnd[1] = { { "Y" } };
static char s_extra[1][2][160]; static int s_n_extra;
static int var_index(const char*) { return 0; } static int le_index(const char*) { return 0; }
extern "C" { int ps3_host_cores(void) { return 8; } int vk_debug_shot(const char*) { return 0; } int ps3_setting_setenv(const char*, const char*) { return 0; }
             int ps3_stopped_seen(void) { return 0; } void ps3_stopped_dir(const char*) {} }
#define SDL_GetWindowRelativeMouseMode(w) false
#define SDL_SetWindowRelativeMouseMode(w, b) ((void)0)
#define SDL_CaptureMouse(b) ((void)0)
#define SDL_GetBasePath() ""
#define SDL_GetSystemRAM() 32000
#define SDL_strcasecmp _stricmp
#define SDL_strncasecmp _strnicmp
#include "vk_overlay_debug.inc"
extern "C" void vk_debug_picture(float p[4]) { p[0] = p[1] = 0; p[2] = p[3] = 1; }
/* a street: people near and far, two cars, things; most people kept awake by one event, as in the fault this page is for */
static void world(void)
{
    pc_dbg_world* w = pc_dbg_world_next();
    memset((char*)w + sizeof w->serial, 0, sizeof *w - sizeof w->serial);
    w->clock = 1; w->cost_us = 143; w->cam.eye[2] = 180; w->cam.ahead[0] = w->cam.up[2] = 1; w->cam.right[1] = -1; w->cam.tan_x = 0.64f; w->cam.tan_y = 0.36f; w->cam.ok = 1;
    unsigned r = 5; auto rnd = [&r] { r = r * 1664525u + 1013904223u; return (float)(r >> 8) / 16777216.0f; };
    static const struct { const char* n; int cls, kind; } K[] = { { "CNpc", 9, PCW_PERSON }, { "CNpc", 9, PCW_PERSON }, { "CNpc", 9, PCW_PERSON }, { "CVehicle", 68, PCW_CAR }, { "CBreakable", 61, PCW_THING } };
    w->n = 90; w->total = 412;
    for (int i = 0; i < w->n; i++) {
        pc_dbg_thing& t = w->t[i]; const auto& k = K[i ? (int)(rnd() * 4.99f) : 0];
        const float d = 500.0f + 90.0f * (float)i;
        t.key = 0x01234000u + 0x400u * (unsigned)i; t.vtable = 0x009412F8u; t.cls = (int16_t)k.cls; t.kind = (uint8_t)k.kind; strcpy(t.name, k.n);
        t.at[0] = d; t.at[1] = i ? (rnd() - 0.5f) * 1.2f * d : 10.0f; t.at[2] = 100; t.dist = d; t.half = t.kind == PCW_CAR ? 230.0f : t.kind == PCW_PERSON ? 45.0f : 60.0f; t.below = t.above = t.kind == PCW_THING ? 60.0f : 100.0f;
        t.tier = (uint8_t)(d < 1800 ? 0 : d < 4200 ? 1 : d < 7000 ? 2 : 3); t.why = (uint8_t)(t.tier == 0 ? 4 : 18 + t.tier + 1); t.by = 44; t.left = 1.4f; t.since = 0.004f; t.every = t.tier ? 4u * t.tier : 1; t.share = 0.4f; t.drawn = t.tier ? 9 : 1; t.speed = 120; t.body = PCW_BODY_GAME;
        w->tiers[t.kind][t.tier]++;
    }
    w->tiers[PCW_PERSON][0] += 88; w->whys[PCW_PERSON][4] = 81; w->whys[PCW_PERSON][14] = 12; w->whys[PCW_CAR][11] = 1; w->whys[PCW_THING][14] = 3; w->by[2 + 44] = 79; w->by[0] = 2;
    pc_dbg_world_done();
}

/* ---- numbers ---- */
static void sw(int) {}
static uint64_t* s_sl[32]; static int s_nsl;
static void setup(void)
{
    static const struct { const char *g, *n, *w; int k; double v; } R[] = {
        { "World", "updates run", "objects updated this frame", PC_STAT_COUNT, 212 }, { "World", "updates skipped", "objects that waited for their turn", PC_STAT_COUNT, 640 },
        { "World", "objects", "objects the world clock knows", PC_STAT_LEVEL, 852 }, { "World", "clock", "time of the world clock", PC_STAT_US, 310 },
        { "Crowd", "people drawn", "", PC_STAT_COUNT, 94 }, { "Crowd", "poses made", "bones worked out this frame", PC_STAT_COUNT, 41 },
        { "Physics", "bodies awake", "bodies that move", PC_STAT_LEVEL, 63 }, { "Physics", "steps", "", PC_STAT_COUNT, 2 },
        { "Lights", "lights drawn", "", PC_STAT_COUNT, 58 }, { "Draw", "draws", "draw calls sent to the graphics card", PC_STAT_COUNT, 3120 }, { "Draw", "bytes sent", "", PC_STAT_COUNT, 18200000 } };
    for (auto& r : R) s_sl[s_nsl++] = pc_stat_slot(r.g, r.n, r.w[0] ? r.w : r.n, r.k);
    pc_switch_add("PS3_PC_BLEND", "World", "smooth drawing between updates", 1, sw);
    pc_switch_add("PS3_WORLD_CLOCK", "World", "far things are updated less often", 1, sw);
    pc_switch_add("PS3_PC_CROWD", "Crowd", "the PC version's crowd", 1, NULL);
    pc_switch_add("PS3_PC_LIGHTS", "Lights", "lights drawn all at once", 0, sw);
    double t = 1000;
    for (int f = 0; f < 400; f++) {
        for (int i = 0; i < s_nsl; i++) {
            const double v = R[i].v * (1.0 + 0.15 * sin(f * 0.21 + i));
            if (R[i].k == PC_STAT_LEVEL) pc_stat_set(s_sl[i], (uint64_t)v); else pc_stat_add(s_sl[i], (uint64_t)(i == 5 && f == 392 ? 900 : v));
        }
        pc_stats_frame();
        pc_dbg_frame q; memset(&q, 0, sizeof q);
        q.ms = f == 150 ? 212.0f : f == 260 ? 74.0f : f == 392 ? 96.0f : 15.0f + (float)(f % 5) * 0.3f; q.t = t += q.ms / 1000; q.main_ms = 13.9f; q.draw_ms = 8.1f; q.gpu_ms = 9.4f; q.cap_ms = 0.2f; q.draws = 3120;
        if (f == 150) { q.shaders = 3; q.shader_ms = 120; q.pipes = 4; q.pipe_ms = 40; q.reads = 12; q.read_mb = 22; q.read_ms = 61; q.tex = 9; q.tex_mb = 14; q.tex_ms = 11; }
        pc_dbg_frame_done(&q);
    }
}

/* ---- the picture ---- */
struct Px { float r, g, b; };
static std::vector<Px> s_px; static int W = 1280, H = 720;
static void raster(const ImDrawData* dd)
{
    for (const ImDrawList* dl : dd->CmdLists) for (const ImDrawCmd& c : dl->CmdBuffer) {
        if (c.UserCallback) continue;
        ImTextureData* tex = c.TexRef._TexData;
        for (unsigned e = 0; e + 2 < c.ElemCount; e += 3) {
            const ImDrawVert* v[3]; for (int k = 0; k < 3; k++) v[k] = &dl->VtxBuffer[c.VtxOffset + dl->IdxBuffer[c.IdxOffset + e + k]];
            const float x0 = v[0]->pos.x, y0 = v[0]->pos.y, x1 = v[1]->pos.x, y1 = v[1]->pos.y, x2 = v[2]->pos.x, y2 = v[2]->pos.y, ar = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0);
            if (fabsf(ar) < 1e-6f) continue;
            const int ax = (int)ImMax(ImMax(0.0f, c.ClipRect.x), floorf(ImMin(x0, ImMin(x1, x2)))), bx = (int)ImMin(ImMin((float)W, c.ClipRect.z), ceilf(ImMax(x0, ImMax(x1, x2))));
            const int ay = (int)ImMax(ImMax(0.0f, c.ClipRect.y), floorf(ImMin(y0, ImMin(y1, y2)))), by = (int)ImMin(ImMin((float)H, c.ClipRect.w), ceilf(ImMax(y0, ImMax(y1, y2))));
            for (int y = ay; y < by; y++) for (int x = ax; x < bx; x++) {
                const float px = x + 0.5f, py = y + 0.5f, b1 = ((px - x0) * (y2 - y0) - (x2 - x0) * (py - y0)) / ar, b2 = ((x1 - x0) * (py - y0) - (px - x0) * (y1 - y0)) / ar, b0 = 1 - b1 - b2;
                if (b0 < 0 || b1 < 0 || b2 < 0) continue;
                if ((b0 == 0 && y1 < y2) || (b1 == 0 && y2 < y0) || (b2 == 0 && y0 < y1)) continue;
                float col[4]; for (int k = 0; k < 4; k++) col[k] = (b0 * ((v[0]->col >> (8 * k)) & 255) + b1 * ((v[1]->col >> (8 * k)) & 255) + b2 * ((v[2]->col >> (8 * k)) & 255)) / 255.0f;
                if (tex && tex->Pixels) {
                    const float u = (b0 * v[0]->uv.x + b1 * v[1]->uv.x + b2 * v[2]->uv.x) * tex->Width - 0.5f, w = (b0 * v[0]->uv.y + b1 * v[1]->uv.y + b2 * v[2]->uv.y) * tex->Height - 0.5f;
                    const int iu = (int)floorf(u), iw = (int)floorf(w); float a[4] = { 0, 0, 0, 0 };
                    for (int q = 0; q < 4; q++) {
                        const int tx = ImClamp(iu + (q & 1), 0, tex->Width - 1), ty = ImClamp(iw + (q >> 1), 0, tex->Height - 1); const float k = ((q & 1) ? u - iu : 1 - (u - iu)) * ((q >> 1) ? w - iw : 1 - (w - iw));
                        const unsigned char* p = (const unsigned char*)tex->GetPixelsAt(tx, ty);
                        if (tex->BytesPerPixel == 4) for (int z = 0; z < 4; z++) a[z] += k * p[z] / 255.0f; else { a[0] = a[1] = a[2] = 1; a[3] += k * p[0] / 255.0f; }
                    }
                    for (int z = 0; z < 4; z++) col[z] *= a[z];
                }
                Px& d = s_px[(size_t)y * W + x]; d.r += (col[0] - d.r) * col[3]; d.g += (col[1] - d.g) * col[3]; d.b += (col[2] - d.b) * col[3];
            }
        }
    }
}
int main(int argc, char** argv)
{
    if (argc < 5) return 2;
    const std::string fonts = argv[4];
    IMGUI_CHECKVERSION(); ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO(); io.IniFilename = NULL; io.DisplaySize = ImVec2((float)W, (float)H); io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_RendererHasVtxOffset;
    io.Fonts->AddFontFromFileTTF((fonts + "/NotoSans-Regular.ttf").c_str(), 17.0f);
    vk_ov_theme_set_bold(io.Fonts->AddFontFromFileTTF((fonts + "/NotoSans-Bold.ttf").c_str(), 17.0f));
    ImGui::StyleColorsDark(); vk_ov_theme_style(ImGui::GetStyle());
    setup();
    s_now = 100.0;
    char w[64]; snprintf(w, sizeof w, "%s:%s", argv[2], argv[1]);
    dbg_script(w);
    world();
    const int n = argc > 5 ? atoi(argv[5]) : 6;
    for (int f = 0; f < n; f++) {
        s_now += 0.3; io.DeltaTime = 1.0f / 60;
        for (int a = 6; a + 2 < argc && !strcmp(argv[a], "click"); a += 3) if (f == 3 + (a - 6) || f == 4 + (a - 6)) { io.AddMousePosEvent((float)atof(argv[a + 1]), (float)atof(argv[a + 2])); io.AddMouseButtonEvent(0, f == 3 + (a - 6)); }
        dbg_poll(s_now);
        ImGui::NewFrame();
        if (s_dbg) dbg_draw(s_now);
        ImGui::Render();
        for (ImTextureData* t : *ImGui::GetDrawData()->Textures) if (t->Status != ImTextureStatus_OK) { t->SetTexID((ImTextureID)1); t->SetStatus(ImTextureStatus_OK); }
    }
    s_px.resize((size_t)W * H);
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) s_px[(size_t)y * W + x] = { 0.32f + 0.10f * y / H, 0.38f + 0.05f * x / W, 0.42f - 0.12f * y / H };
    raster(ImGui::GetDrawData());
    FILE* o = fopen(argv[3], "wb"); if (!o) return 1;
    fprintf(o, "P6\n%d %d\n255\n", W, H);
    for (const Px& p : s_px) { const unsigned char b[3] = { (unsigned char)(ImSaturate(p.r) * 255), (unsigned char)(ImSaturate(p.g) * 255), (unsigned char)(ImSaturate(p.b) * 255) }; fwrite(b, 1, 3, o); }
    fclose(o);
    return 0;
}
