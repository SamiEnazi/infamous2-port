/*
 * (shader-once) The title's work on shaders without a game: the shipped lists, the player's own shader file, an empty
 * cache, the real Vulkan backend (headless) and its workers. Then: is every pipeline the lists name there, are its draw
 * twins, is anything asked of the disk or the translator again.
 *     python -I test_vk_title_work_win.py      Usage: test_vk_title_work prepare <all_shaders.xpps> | load <all_shaders.xpps> [<seconds of title>]
 * Exit 0 = every pipeline of the lists is built (or its recipe says why it can't be: printed), 1 = not, 77 = no Vulkan here.
 */
#define PC_TEST_REAL_BACKEND
#define ps3_fs_game_shaders t_game_shaders
#define ps3_fs_game_shaders_at t_game_shaders_at
/* "load": a hidden window, the engine's present and its draw counts played by the test, the notice printed */
#include <SDL3/SDL.h>
#undef SDL_WINDOW_RESIZABLE
#define SDL_WINDOW_RESIZABLE (SDL_UINT64_C(0x20) | SDL_WINDOW_HIDDEN)
#define rsx_draw_engine_draws_now t_draws_now
#define rsx_draw_engine_guest_draws t_guest_draws
#define rsx_draw_engine_present t_engine_present
#define vk_overlay_notice_update t_notice
#include "../rsx_vulkan_backend.c"
#include "ps3emu/pc_skin.h"

u8* vm_base;                                                /* no guest memory: nothing draws */
u32 ppu_vm_size;
volatile u32 g_gcm_xlate_gen = 1;
u32 cellGcmResolveLocated(int local, u32 offset) { (void)local; (void)offset; return 0; }
u32 cellGcmResolveIO(u32 offset) { (void)offset; return 0; }
u64 g_po_test_fp, g_po_test_vp; int g_po_test_mode = -1, g_po_test_cls = -1;
uint32_t pc_skin_pool_bytes(void) { return 1u << 20; }      /* as in the game: the characters' twins read their poses there */
void pc_skin_pool(void* mapped, uint32_t first_row, uint32_t bytes) { (void)mapped; (void)first_row; (void)bytes; }
void pc_skin_frame_done(void) { }
int pc_skin_on(void) { return 1; }

static u32 s_now, s_last, s_target;
u32 t_draws_now(void) { return s_now; }
u32 t_guest_draws(void) { return s_last; }
void t_engine_present(void) { vk_eng_present(NULL, s_target); s_last = s_now; }
static u64 s_n0; static u32 s_notes, s_stacked;
void t_notice(const char* key, const char* text, double seconds)
{
    (void)seconds;
    static char last[160];                                  /* as vk_overlay.cpp: a text that does not begin with the key stays, the new one goes above it */
    if (last[0] && strncmp(last, key, strlen(key)) && !s_stacked++) printf("  NOTICES PILE UP: key \"%s\", shown \"%s\"\n", key, last);
    snprintf(last, sizeof last, "%s", text);
    if (!s_notes++ || strstr(text, "done") || !(s_notes % 5u)) printf("  %.1f s: notice \"%s\"\n", (double)(ps3_ft_now() - s_n0) / 1e9, text);
}
static DWORD WINAPI t_close(LPVOID a) { (void)a; Sleep(1500); SDL_Event e = { .type = SDL_EVENT_QUIT }; SDL_PushEvent(&e); return 0; }
/* the title, "Load game", the loading screen, the world: does the world wait, do the workers go down */
static int load(double title_s, double loading_s)
{
    s_n0 = ps3_ft_now();
    if (getenv("T_CLOSE")) CloseHandle(CreateThread(NULL, 0, t_close, NULL, 0, NULL));   /* the window is closed while the loading screen waits */
    s_target = vk_eng_color_target_create(NULL, RSX_BE_FMT_R8G8B8A8, 256, 256, NULL, 0);
    const u64 t0 = ps3_ft_now();
    u32 frames = 0, crew_t = 0, crew_w = 0;
    while ((double)(ps3_ft_now() - t0) / 1e9 < title_s + loading_s) { if (rsx_vulkan_backend_pump_messages() < 0) return 3; s_now = 15; rsx_vulkan_backend_present(); frames++; crew_t = s_pa.crew; Sleep(5); }
    printf("  title and loading: %u frames, %u workers, left %d\n", frames, crew_t, vk_tw_left());
    const u64 t1 = ps3_ft_now(); const int left0 = vk_tw_left();
    s_now = 1500; rsx_vulkan_backend_present();
    const double held = (double)(ps3_ft_now() - t1) / 1e9;
    printf("  the world's first frame took %.2f s, left %d\n", held, vk_tw_left());
    if (getenv("T_CLOSE")) { const int q = rsx_vulkan_backend_pump_messages(); printf("  closed: the game is told %d\n", q); return !(q < 0 && held < 2.0); }
    double worst = 0;
    for (int i = 0; i < 60; i++) { const u64 a = ps3_ft_now(); rsx_vulkan_backend_pump_messages(); rsx_vulkan_backend_present(); const double d = (double)(ps3_ft_now() - a) / 1e6; if (d > worst) worst = d; crew_w = s_pa.crew; Sleep(8); }
    printf("  60 frames of play: worst %.1f ms, %u workers, left %d; waits %u, %.2f s\n", worst, crew_w, vk_tw_left(), s_tw.holds, (double)s_tw.hold_ns / 1e9);
    fflush(stdout);
    return s_stacked || (left0 && s_tw.wait_s > 0 && !s_tw.holds) || (left0 && crew_w > s_pa.nthreads);
}
static const char* s_file;
int t_game_shaders(uint8_t** out, uint32_t* size)
{
    FILE* f = s_file ? fopen(s_file, "rb") : NULL;
    if (!f) return -1;
    fseek(f, 0, SEEK_END); const long n = ftell(f); fseek(f, 0, SEEK_SET);
    *out = (uint8_t*)malloc((size_t)n); *size = (uint32_t)fread(*out, 1, (size_t)n, f);
    fclose(f);
    return 1;
}
int t_game_shaders_at(const char* hdd0, const char* disc) { (void)hdd0; (void)disc; return !getenv("T_NO_GAME"); }
static u32 s_said, s_back;
static void say(u32 done, u32 total)
{
    static u32 ld, lt;
    if (total == lt && done < ld) s_back++;
    ld = done; lt = total;
    if (!(s_said++ % 10u) || done == total) { printf("SHADERS %u %u\n", done, total); fflush(stdout); }
}
int main(int argc, char** argv)
{
    if (argc < 3) return 2;
    s_file = argv[2];
    if (!strcmp(argv[1], "load")) {
        if (rsx_vulkan_backend_init(1280, 720, "test") != 0 || !s_vk.eng_active) { printf("[SKIP] no Vulkan here\n"); return 77; }
        const int r = load(argc > 3 ? atof(argv[3]) : 0.5, 0.5); rsx_vulkan_backend_shutdown(); return r;
    }
    const u64 t0 = ps3_ft_now();
    const char* why = NULL;
    const int rc = rsx_vulkan_prepare_shaders(1280, 720, "test", say, &why);   /* `Infamous2Recomp --prepare-shaders` */
    if (rc) printf("%s\n", why);
    printf("the port's own passes left: %d\n", s_vk.eng_active ? vk_own_left() : -1);
    if (rc == 5) return 77;
    if (rc == 2 || rc == 6) return rc;
    const double s = (double)(ps3_ft_now() - t0) / 1e9;
    /* the map as a draw finds it */
    u32 st[8] = { 0 }, dm[8] = { 0 }, plain = 0, both = 0, own = 0, own_ok = 0;
    vk_pw_lock();
    for (u32 i = 0; i < s_pw.mapcap; i++) {
        const vk_pw_ent* e = &s_pw.map[i];
        if (!e->h) continue;
        const vk_pw_rec* r = &s_pw.rec[e->rec];
        if (r->flags & VK_PW_F_DM) { dm[e->st & 7]++; if (e->held & 1u) { own++; own_ok += e->st == VK_PW_READY; } continue; }
        st[e->st & 7]++; plain++; both += e->dyn;
        if ((e->st == VK_PW_FAILED || e->st == VK_PW_NOSHADER) && st[e->st & 7] <= 5u)
            printf("  not there: state %d, vs %016llx fs %016llx, flags %x neg %u sblend %u idx %u\n", e->st, (unsigned long long)r->vs.a, (unsigned long long)r->fs.a, r->flags, r->neg, r->sblend, r->vk_idx);
    }
    /* every recipe of the list finds a pipeline: by its own identity, or by the one it moved to */
    u32 jobs = 0, notmade = 0, tw = 0;
    for (u32 i = 0; i < s_hv.n; i++) { jobs++; notmade += s_hv.job[i].st != 1; tw += s_hv.job[i].tst == 2; }
    vk_pw_unlock();
    printf("result %d in %.1f s; workers %d; %u texts (%u not made), %u of them with draw twins; plain pipelines: %u (%u also for raw draws): %u ready, %u failed, %u without shaders, %u moved; "
           "draw twins: %u ready, %u failed, %u moved or waiting; count went back %u times\n", rc, s, s_pa.nrun, jobs, notmade, tw, plain, both, st[VK_PW_READY], st[VK_PW_FAILED], st[VK_PW_NOSHADER], st[VK_PW_MOVED],
           dm[VK_PW_READY], dm[VK_PW_FAILED], dm[VK_PW_MOVED] + dm[VK_PW_NOSHADER] + dm[VK_PW_QUEUED], s_back);
    printf("translated %llu, translations failed %llu, prewarm failed %llu, why %d\n", (unsigned long long)s_hv.xl, (unsigned long long)s_hv.xl_fail, (unsigned long long)s_pw.failed, s_tw.why);
    /* (city-ahead) the static city's: every recipe of the lists is a pipeline that is there, with every depth clamp it is drawn with */
    u32 cr = 0, cbad = 0;
    for (u32 i = 0; i < s_ca.n; i++) {
        const ca_ent* a = &s_ca.e[i];
        const int ok = a->st == CA_READY && (a->have & a->r.clamps) == a->r.clamps && (!(a->r.vs.a | a->r.vs.b) || a->info.n);
        cr += ok; cbad += !ok;
        if (!ok && cbad <= 5u) printf("  not there: the city's %u, state %d, clamps %u of %u: %s\n", i, a->st, a->have, a->r.clamps, a->why ? a->why : "-");
    }
    printf("the city: %u recipes read, %u without their programs' recipes, %u pipelines ready, %u not\n", s_ca.nraw, s_ca.lost, cr, cbad);
    if (own) printf("draw twins this PC had recorded: %u, %u of them there again\n", own, own_ok);
    fflush(stdout);
    rsx_vulkan_backend_shutdown();
    return rc || cbad || (vk_tw_env("PS3_VK_CITY_TITLE", 1) && !cr) || st[VK_PW_FAILED] || st[VK_PW_NOSHADER] || st[VK_PW_QUEUED] ? 1 : 0;
}
