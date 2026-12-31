/* (rnd1) Stubs for test_rsx_draw_delta's Windows link: the runtime pieces the
 * draw engine names but the test does not exercise. */
#include <stdint.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
void (*g_vm_host_io_hook)(uint32_t ea, uint32_t len, int end);
void gcm_split_run(uint32_t kind, uint32_t a, uint32_t b, uint32_t c) { (void)kind; (void)a; (void)b; (void)c; }
void ps3_host_place_self_once(int role) { (void)role; }
double ps3_host_tsc_per_us(void) { return 3000.0; }   /* (specs) rsx_split.c's spin lengths */
int ps3_limits_format(char* buf, int len, int size) { (void)buf; (void)size; return len; }
int ps3_limits_take_frame(char* buf, int len, int size) { (void)buf; (void)size; return len; }
int ps3_limits_pending(void) { return 0; }
unsigned long long ps3_ms_now(void) { return GetTickCount64(); }
float vk_postfx_aspect_k(void) { return 1.0f; }   /* (GitHub #47) the wide map layer: 16:9 here */
/* (pc_draws, 2026-12-22) the pieces the engine has come to name since: per-frame timers, live switches, the game window's
 * label page and a backend answer. Nothing here is exercised; g_active_ctx is a PPU_THREAD_LOCAL pointer (ppu_context.h). */
#include "ps3emu/ps3types.h"
#ifndef PC_TEST_REAL_BACKEND
int  rsx_vk_raw_ib_failed(void) { return 0; }
#endif
void spu_edge_shadow_set(float k, uint32_t side) { (void)k; (void)side; }
uint32_t g_spu_edge_shadow_hits;
volatile int g_ps3_lab[64];
volatile unsigned long long g_ps3_liveab_ev;
u32  cellGcmGetCurrentDisplayBufferId(void) { return 0; }
u32  gcm_label_base(void) { return 0; }
void ps3_hc_thread_begin(int kind, unsigned id, const char* name, const void* spu) { (void)kind; (void)id; (void)name; (void)spu; }
void ps3_sf_wtfault(uint64_t dt) { (void)dt; }
__declspec(thread) int ps3_sf_t_main;
int  g_ps3_sf_on;
__declspec(thread) void* g_active_ctx;
/* (pc/skin) a pose in ordinary memory: none here (no pose draws in these tests) */
const float* pc_skin_ram(uint32_t row) { (void)row; return 0; }
/* (pc/city) its log line when nothing is registered */
void city_src_say(void) { }
/* Cole's guns (PS3_PC_GUNS): off here, nobody holds one. The materials made ahead (pc_city_ahead.inc): none */
int      pc_guns_on(void) { return 0; }
int      pc_guns_read(void* st) { (void)st; return 0; }
int      pc_guns_muzzle(float pos[3], float dir[3], uint32_t* frame) { (void)pos; (void)dir; (void)frame; return 0; }
int      pc_guns_fx_take(double wall) { (void)wall; return 0; }
void     pc_guns_fx_build(const void* view, void* scene) { (void)view; (void)scene; }
float    pc_guns_fx_hand(float hand[3]) { (void)hand; return 1.0f; }
int      pc_guns_fx_on_him(const float p[3], const float hand[3]) { (void)p; (void)hand; return 0; }
int      pc_guns_fx_test_on(void) { return 0; }
void     pc_guns_fx_arcs(void) { }
int      pc_gun_model_can(int say) { (void)say; return 0; }
volatile uint32_t g_pc_gun_bones;
int      pc_gun_model_mine(uint32_t palette) { (void)palette; return 0; }
uint32_t pc_gun_model_dot(int which) { (void)which; return 0; }
const void* pc_gun_model_mesh(uint32_t palette, int where, void* look) { (void)palette; (void)where; (void)look; return 0; }
uint32_t pc_skin_row_ea(uint32_t row) { (void)row; return 0; }
#include "pc_fp_test_stubs.h"
int      pc_gfx_drawn_of(const uint32_t rows[4][4], const float org[3], void* o) { (void)rows; (void)org; (void)o; return 0; }
void     pc_gfx_drawn_at(const void* v) { (void)v; }
int      pc_gfx_drawn_is(void* c) { (void)c; return 0; }
void     pc_gfx_drawn_none(void) { }
int      inf2_movie_playing(void) { return 0; }
float  (*g_pc_fx_hand_hook)(float hand[3]);
/* what Cole's bolts hit, who walks through smoke (pc_hits.h): nothing, nobody */
#include "../../game/pc_hits.h"
pc_hit   g_pc_hit[PC_HITS];
volatile uint32_t g_pc_hit_n;
int      pc_movers_get(pc_mover out[PC_MOVERS]) { (void)out; return 0; }
int    (*g_pc_gfx_wet)(const float at[3]);
const void* pc_city_ahead_next(void) { return 0; }
void     pc_city_ahead_done(void) { }
#ifndef PC_TEST_REAL_BACKEND
int      vk_debug_shot(const char* path) { (void)path; return 0; }
unsigned long long ilp_now_us(void) { return GetTickCount64() * 1000ull; }
#endif
