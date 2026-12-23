/* (pc_draws) What rsx_vulkan_backend.c names of the rest of the runtime, for test_vk_draws: the window's menus, the
 * picture filters, the upscalers, the pads and the clocks are not there; each answers 0. */
#define F(n) long long n(void) { return 0; }
F(cellPad_host_capture_wanted_now) F(cellPad_host_set_mouse_captured) F(cellPad_host_window_event)
F(cellPad_host_window_focus) F(cellPad_pace_now_us) F(gcm_dbg_spin) F(ilp_now_us) F(ilp_on) F(ilp_present_drawn)
F(ilp_present_peek) F(ilp_present_queued) F(ilp_present_shown) F(ilp_present_submitted) F(ilp_set_present_wait)
F(ps3_aspect_game) F(ps3_aspect_wanted) F(ps3_discord_start) F(ps3_fs_game_shaders) F(ps3_fs_game_shaders_at) F(ps3_hc_frame) F(ps3_stopped_hold)
F(ps3_hc_session) F(ps3_host_specs_line) F(ps3_input_pace_on) F(ps3_label_written) F(ps3_liveab_present) F(ps3_ms)
F(ps3_rl_ach_frame) F(ps3_stderr_relay_flush) F(rsx_snap_event) F(spu_edge_vp_set) F(vk_dlss_active)
F(vk_dlss_device_exts) F(vk_dlss_evaluate) F(vk_dlss_init) F(vk_dlss_instance_exts) F(vk_dlss_set_steps)
F(vk_dlss_shutdown) F(vk_dlss_wanted) F(vk_ffxup_evaluate) F(vk_ffxup_init) F(vk_ffxup_ready) F(vk_ffxup_set_max)
F(vk_ffxup_shutdown) F(vk_ffxup_wanted) F(vk_overlay_attach) F(vk_overlay_draw) F(vk_overlay_event)
F(vk_overlay_liveab_hud) F(vk_overlay_lowend_auto) F(vk_overlay_lowend_state) F(vk_overlay_menu_open)
F(vk_overlay_notice_for) F(vk_overlay_notice_update) F(vk_overlay_poll) F(vk_overlay_shutdown)
F(vk_overlay_swapchain_changed) F(vk_postfx_aa) F(vk_postfx_ahead_sources) F(vk_postfx_ahead_step) F(ps3_host_quit) F(vk_postfx_apply) F(vk_postfx_apply_split)
F(vk_postfx_aspect_active) F(vk_postfx_compare_frame) F(vk_postfx_device_features) F(vk_postfx_frame)
F(vk_postfx_frame_to) F(vk_postfx_fsr2) F(vk_postfx_fsr2_dead) F(vk_postfx_fsr2_set_max) F(vk_postfx_hud_after) F(vk_postfx_init)
F(vk_postfx_motion) F(vk_postfx_motion_image) F(vk_postfx_motion_own) F(vk_postfx_out_rp) F(vk_postfx_reactive)
F(vk_postfx_render_scale_active) F(vk_postfx_set_resolved) F(vk_postfx_set_spatial_only)
F(vk_postfx_sharpen_after) F(vk_postfx_shutdown) F(vk_postfx_smaat) F(vk_postfx_split_active) F(vk_postfx_steps)
F(vk_postfx_steps_prepare) F(vk_postfx_views_gone) F(vk_postfx_upscale_mode) F(vk_postfx_upscaler) F(vk_postfx_upscaler_setting)
int   ps3_host_cpus(void) { return 8; }
int   vk_postfx_aniso(void) { return 1; }
float vk_postfx_sampler_aniso(int a, int b) { (void)a; (void)b; return 0.0f; }
float g_t_scale = 1.0f; int (*g_t_set_named)(const char*, const char*);   /* (test_vk_live_oom.c) */
float vk_postfx_render_scale_wanted(void) { return g_t_scale; }
int   vk_postfx_set_named(const char* n, const char* v) { return g_t_set_named ? g_t_set_named(n, v) : 0; }
float vk_postfx_sharpen(void) { return 0.0f; }
float vk_postfx_compare_frac(void) { return 0.0f; }
double inf2_frame_last_ms(double* s) { if (s) *s = 0.0; return 0.0; }
unsigned inf2_frame_count(void) { return 0; }
void pc_city_src_moves(unsigned n[2]) { n[0] = n[1] = 0; }
void  cellGcm_hattr_take(unsigned long long* a, unsigned long long* b, unsigned long long* c) { *a = *b = *c = 0; }
void  ps3_gfs_take(unsigned long long* a, unsigned long long* b, unsigned long long* c, unsigned long long* d) { *a = *b = *c = *d = 0; }
unsigned ppu_hle_inject_base;
volatile unsigned g_ps3_input_pace_us, g_ps3_input_paced, g_ps3_pace_read_n, g_ps3_pace_read_us, g_ps3_pace_wait_us;
volatile int g_ps3_liveab_on, g_vk_overlay_active, g_vk_overlay_on_worker;
volatile unsigned long long g_ps3_liveab_gpu_ns[16];
void  vm_write32(unsigned ea, unsigned v) { (void)ea; (void)v; }
/* (2026-12-22) the city, the debugging tool and the benchmark area the backend also calls: none in these tests (the city has
 * its own, test_pc_city_vk.c; PC_TEST_REAL_CITY = a test that links it) */
#ifndef PC_TEST_REAL_CITY
int  pc_city_cull_begin(const void* v) { (void)v; return 0; }
int  pc_city_cull_counted(void* o) { (void)o; return 0; }
void pc_city_cull_depth_ops(const void* o) { (void)o; }
void pc_city_cull_frame(unsigned s) { (void)s; }
extern char* getenv(const char*);
int  pc_city_cull_mode(void) { return getenv("TEST_CITY") ? 2 : 0; }        /* TEST_CITY: its pipelines only (test_vk_title_work.c) */
void pc_city_cull_not_drawn(unsigned p, const char* w) { (void)p; (void)w; }
unsigned pc_city_cull_settled(void) { return 0; }
const void* pc_city_cull_view_now(void) { return 0; }
int  pc_city_cull_vk_cull(const void* r, const void* v, unsigned n) { (void)r; (void)v; (void)n; return 0; }
void pc_city_cull_vk_draw(const void* r, const void* v, unsigned n) { (void)r; (void)v; (void)n; }
int  pc_city_cull_vk_init(const void* d) { (void)d; return 0; }
void pc_city_cull_vk_shutdown(void) { }
int  pc_city_cull_vk_two_rounds(const void* r, const void* v) { (void)r; (void)v; return 0; }
void pc_city_set_memory(const void* m) { (void)m; }
int  pc_city_src_start(void) { return 0; }
void pc_city_src_textures(int all) { (void)all; }
void pc_city_ahead_allow(int on) { (void)on; }
F(pc_city_push)
void (*g_pc_city_say_pipe)(unsigned, char*, unsigned long long);
#endif
volatile int g_pc_debug_on, g_pc_debug_world;
void pc_dbg_frame_done(const void* f) { (void)f; }
void pc_dbg_reset(void) { }
void pc_dbg_world_shown(const float* vp, float x, float y) { (void)vp; (void)x; (void)y; }
int  pc_bench_active(void) { return 0; }
void pc_bench_gpu_ms(double ms) { (void)ms; }
unsigned long long inf2_rthread_main_wait_ns(void) { return 0; }
void cellGcm_hattr_peek(unsigned long long* a, unsigned long long* b) { *a = *b = 0; }
void ps3_gfs_totals(unsigned long long* o) { o[0] = o[1] = o[2] = o[3] = 0; }
unsigned (* volatile g_wws_draw_learn)(unsigned, unsigned, unsigned);
