/* (city) test_pc_city_vk's link: what the backend and the draw engine name of the rest of the runtime. No overlay, no post
 * effects, no upscaler, no skins, no window input. An offset in main memory is its address; local memory has no bytes. */
#include <stdint.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
typedef unsigned long long u64;
#define NOP(n)  void n(void) {}
#define ZERO(n) u64 n(void) { return 0; }
#define FLT(n, v) float n(void) { return v; }

uint32_t cellGcmGetCurrentDisplayBufferId(void) { return 0; }
uint32_t cellGcmResolveIO(uint32_t o) { return o; }
uint32_t cellGcmResolveLocated(int local, uint32_t o) { return local ? 0u : o; }
void cellGcm_hattr_take(u64* a, u64* b, u64* c) { if (a) *a = 0; if (b) *b = 0; if (c) *c = 0; }
void cellGcm_hattr_peek(u64* a, u64* b) { if (a) *a = 0; if (b) *b = 0; }
void ps3_gfs_totals(u64 o[4]) { o[0] = o[1] = o[2] = o[3] = 0; }
u64  inf2_rthread_main_wait_ns(void) { return 0; }
int  pc_bench_active(void) { return 0; }
void pc_bench_gpu_ms(double ms) { (void)ms; }
/* what Cole's bolts hit, who walks through smoke (pc_hits.h): nothing, nobody */
#include "../../game/pc_hits.h"
pc_hit g_pc_hit[PC_HITS];
volatile uint32_t g_pc_hit_n;
int  pc_movers_get(pc_mover out[PC_MOVERS]) { (void)out; return 0; }
/* Cole's guns (PS3_PC_GUNS): off here */
#ifndef TEST_HAS_GUNS
int  (*g_pc_gfx_wet)(const float at[3]);
ZERO(pc_guns_on) ZERO(pc_guns_fx_arcs) ZERO(pc_guns_fx_test_on) ZERO(pc_guns_fx_build) ZERO(pc_guns_fx_take) ZERO(pc_guns_read) ZERO(pc_guns_muzzle) ZERO(pc_guns_fx_on_him)
FLT(pc_guns_fx_hand, 1.0f)
float (*g_pc_fx_hand_hook)(float hand[3]);
#else                    /* the guns' test: no city, so nothing made ahead */
ZERO(pc_city_ahead_next) ZERO(pc_city_ahead_done) ZERO(pc_city_ahead_allow)
#endif
ZERO(pc_gun_model_can) ZERO(pc_gun_model_mesh) ZERO(pc_gun_model_mine) ZERO(pc_gun_model_dot) ZERO(pc_skin_row_ea)
volatile unsigned g_pc_gun_bones;
int  g_pc_debug_on, g_pc_debug_world;
void pc_dbg_reset(void) {}
void pc_dbg_frame_done(const void* f) { (void)f; }
void pc_dbg_world_shown(const float* d, float a, float b) { (void)d; (void)a; (void)b; }
void ps3_gfs_take(u64* a, u64* b, u64* c, u64* d) { if (a) *a = 0; if (b) *b = 0; if (c) *c = 0; if (d) *d = 0; }
uint32_t ppu_vm_size;
int  ps3_host_cpus(void) { return 8; }
double ps3_host_tsc_per_us(void) { return 3000.0; }
u64  ps3_ms_now(void) { return GetTickCount64(); }
static u64 us(void) { LARGE_INTEGER c, f; QueryPerformanceCounter(&c); QueryPerformanceFrequency(&f); return (u64)((double)c.QuadPart * 1e6 / (double)f.QuadPart); }
u64  cellPad_pace_now_us(void) { return us(); }
u64  ilp_now_us(void) { return us(); }
double inf2_frame_last_ms(double* s) { if (s) *s = 0; return 16.0; }
uint32_t inf2_frame_count(void) { return 0; }
int  ps3_limits_format(char* b, int len, int size) { (void)b; (void)size; return len; }
int  ps3_limits_take_frame(char* b, int len, int size) { (void)b; (void)size; return len; }

__declspec(thread) void* g_active_ctx;
__declspec(thread) int ps3_sf_t_main;
void (*g_vm_host_io_hook)(uint32_t, uint32_t, int);
void* g_wws_draw_learn;
volatile unsigned g_wws_draw_learn_scale;
int g_ps3_sf_on;
uint32_t g_spu_edge_shadow_hits;
volatile uint32_t g_gcm_xlate_gen = 1;
volatile float g_pc_ls[256];
volatile int g_pc_ls_ready, g_ps3_lab[256], g_ps3_liveab_on, g_vk_overlay_active, g_vk_overlay_on_worker;
volatile unsigned g_ps3_input_pace_us, g_ps3_input_paced, g_ps3_pace_read_n;
volatile u64 g_ps3_liveab_ev, g_ps3_liveab_gpu_ns, g_ps3_pace_read_us, g_ps3_pace_wait_us;

FLT(vk_postfx_aspect_k, 1.0f) FLT(vk_postfx_compare_frac, 0.0f) FLT(vk_postfx_compare_frame, 0.0f) FLT(vk_postfx_render_scale_wanted, 1.0f)
FLT(vk_postfx_sampler_aniso, 0.0f) FLT(vk_postfx_sharpen, 0.0f) FLT(pc_ls_slow, 1.0f)

ZERO(cellPad_host_capture_wanted_now) ZERO(cellPad_host_window_event) ZERO(gcm_label_base) ZERO(ilp_on) ZERO(ilp_present_peek)
ZERO(ilp_present_submitted) ZERO(pc_drs_budget_mb) ZERO(pc_drs_builtin) ZERO(pc_drs_marks_parse) ZERO(pc_drs_marks_print) ZERO(pc_drs_over)
ZERO(pc_drs_screen) ZERO(pc_drs_separate) ZERO(pc_drs_want) ZERO(pc_skin_on) ZERO(pc_skin_pool_bytes) ZERO(pc_skin_ram)
ZERO(vk_postfx_ahead_step) ZERO(ps3_aspect_game) ZERO(ps3_aspect_wanted) ZERO(ps3_fs_game_shaders) ZERO(ps3_fs_game_shaders_at) ZERO(ps3_input_pace_on) ZERO(ps3_limits_pending)
ZERO(rsx_get_backend) ZERO(vk_dlss_active) ZERO(vk_dlss_device_exts) ZERO(vk_dlss_evaluate) ZERO(vk_dlss_init) ZERO(vk_dlss_instance_exts)
ZERO(vk_dlss_wanted) ZERO(vk_ffxup_evaluate) ZERO(vk_ffxup_init) ZERO(vk_ffxup_ready) ZERO(vk_ffxup_wanted) ZERO(vk_overlay_draw)
ZERO(vk_overlay_event) ZERO(vk_overlay_lowend_auto) ZERO(vk_overlay_lowend_state) ZERO(vk_overlay_menu_open) ZERO(vk_postfx_aa)
ZERO(vk_postfx_aniso) ZERO(vk_postfx_apply) ZERO(vk_postfx_apply_split) ZERO(vk_postfx_frame) ZERO(vk_postfx_frame_to) ZERO(vk_postfx_fsr2)
ZERO(vk_postfx_init) ZERO(vk_postfx_motion) ZERO(vk_postfx_motion_image) ZERO(vk_postfx_out_rp) ZERO(vk_postfx_reactive)
ZERO(vk_postfx_set_named) ZERO(vk_postfx_sharpen_after) ZERO(vk_postfx_smaat) ZERO(vk_postfx_upscale_mode) ZERO(vk_postfx_upscaler)
ZERO(vk_postfx_upscaler_setting)

NOP(cellPad_host_set_mouse_captured) NOP(cellPad_host_window_focus) NOP(gcm_dbg_spin) NOP(gcm_split_run) NOP(ilp_present_drawn)
NOP(ilp_present_queued) NOP(ilp_present_shown) NOP(ilp_set_present_wait) NOP(pc_drs_init) NOP(pc_drs_sample) NOP(pc_skin_frame_done)
NOP(vk_postfx_ahead_sources) NOP(city_src_say) NOP(ps3_host_quit) NOP(pc_skin_pool) NOP(ps3_discord_start) NOP(ps3_hc_frame) NOP(ps3_stopped_hold) NOP(ps3_hc_session) NOP(ps3_hc_thread_begin) NOP(ps3_host_place_self_once)
NOP(ps3_host_specs_line) NOP(ps3_liveab_present) NOP(ps3_rl_ach_frame) NOP(ps3_sf_wtfault) NOP(ps3_stderr_relay_flush) NOP(rsx_set_backend)
NOP(spu_edge_shadow_set) NOP(spu_edge_vp_set) NOP(vk_dlss_set_steps) NOP(vk_dlss_shutdown) NOP(vk_ffxup_set_max) NOP(vk_ffxup_shutdown)
NOP(vk_overlay_attach) NOP(vk_overlay_liveab_hud) NOP(vk_overlay_notice_for) NOP(vk_overlay_notice_update) NOP(vk_overlay_poll)
NOP(vk_overlay_shutdown) NOP(vk_overlay_swapchain_changed) NOP(vk_postfx_aspect_active) NOP(vk_postfx_device_features)
NOP(vk_postfx_fsr2_set_max) NOP(vk_postfx_fsr2_dead) NOP(vk_postfx_hud_after) NOP(vk_postfx_motion_own) NOP(vk_postfx_render_scale_active)
NOP(vk_postfx_set_resolved) NOP(vk_postfx_set_spatial_only) NOP(vk_postfx_shutdown) NOP(vk_postfx_split_active) NOP(vk_postfx_steps)
NOP(vk_postfx_steps_prepare) NOP(vk_postfx_views_gone) NOP(pc_city_src_textures)
void pc_city_src_moves(unsigned n[2]) { n[0] = n[1] = 0; }
#include "pc_fp_test_stubs.h"
/* the first person's own view and the pictures of the saves: none here */
int  inf2_movie_playing(void) { return 0; }
#ifndef TEST_HAS_GUNS
int  pc_gfx_drawn_of(const void* rows, const float* org, void* o) { (void)rows; (void)org; (void)o; return 0; }
void pc_gfx_drawn_at(const void* v) { (void)v; }
int  pc_gfx_drawn_is(void* c) { (void)c; return 0; }
void pc_gfx_drawn_none(void) { }
#endif
int  stbi_write_jpg_to_func(void* f, void* c, int w, int h, int n, const void* d, int q) { (void)f; (void)c; (void)w; (void)h; (void)n; (void)d; (void)q; return 0; }
