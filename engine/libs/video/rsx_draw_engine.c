#include <sys/stat.h>   /* mkdir: PS3RECOMP_ENG_OCCDUMP_TRIGGER */
#ifdef _WIN32
#  define PORT_DECK_DEFAULT 0   /* PR #119's Deck-measured defaults: on for Linux, off on Windows until measured there */
#else
#  define PORT_DECK_DEFAULT 1
#endif
#if !defined(_WIN32)
#include <dirent.h>     /* PS3_MODS: the packs' folders */
#include <unistd.h>     /* usleep: the texture-pack preload's waits */
#endif
#include "../../include/ps3emu/log_first.h"   /* PS3_LOG_FIRST */
#if defined(__APPLE__)
#include <mach/mach.h>
#include <mach/mach_vm.h>
#endif
#include <time.h>
/*
 * ps3recomp - platform-neutral RSX draw engine (see rsx_draw_engine.h)
 *
 * The orchestration carried across from libs/video/rsx_live_draw.c, the
 * NV4097 -> D3D12 engine a title has shipped on. Line numbers in the comments
 * below are that file's, so the two can be read side by side; the file itself
 * is vendored and stays exactly as it is.
 *
 * What is deliberately left out, because it is not renderer behaviour a title
 * needs: the shader disk cache, movie mode and its compositor, the a010
 * probe, and every YZ_PERF_PROFILE block.
 */
#include "rsx_draw_engine.h"
#include "pc_draws.h"           /* (pc_draws) PS3_PC_DRAWS: native draws collected and recorded together */
u32 g_rsx_vb_stride;   /* (pc_draws) rsx_draw_engine.h: vbuf_create's vertex stride */
#include "rsx_tc.h"   /* (track C) PS3_RSX_DIGEST, the track's counters */
#include "rsx_split.h"          /* (rsx-par2) rsx_diag_wait: PS3_STALL_MS */

#include "rsx_button_icons.h"   /* prompt glyphs that follow the controller */
#include "rsx_fp_decompiler.h"
#include "rsx_primitives.h"
#include "rsx_restart_cuts.h"
#include "rsx_vertex_formats.h"
#include "rsx_vp_decompiler.h"
#include "rsx_wtrack.h"         /* page-protection write tracking of cached guest bytes */
#include "rsx_georeg.h"         /* (pcr) PS3_PC_RENDER: SPU-written geometry by content */

#include <math.h>
#include <pthread.h>
#include <stdarg.h>   /* (minimap) rsx_logf */
#include <stddef.h>   /* offsetof: the fast pipeline key */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../include/ps3emu/ps3_toggles.h"   /* PS3_TOGGLE_FILE: live knobs */
#include "../../include/ps3emu/ps3_ftrace.h"    /* PS3_FTRACE: compile / texture spans */
#include "../../include/ps3emu/ps3_settings.h"  /* the PC menu's live settings (PS3RECOMP_DOF, ...) */
#include "rsx_hdtex.h"                          /* (hdtex) HD textures made on this PC */
#include "../../include/ps3emu/ps3_lightfx.h"   /* the menu's Lighting page (PS3RECOMP_SOFT_SHADOWS, ...) */
#include "../../include/ps3emu/ps3_title_view.h" /* (dofov) PS3RECOMP_DOF=play: the title says gameplay or cutscene */
#include "../../include/ps3emu/ps3_liveab.h"    /* (r8) PS3RECOMP_ENG_R8 flips live with PS3_LIVEAB */

/* Knobs PS3_TOGGLE_FILE can change while the game runs (their watchers only
 * store; the RSX thread reads). */
static int s_texhash_full = -1;   /* PS3RECOMP_ENG_TEXHASH_FULL */
static void eng_texhash_full_set(int id, int on) { (void)id; __atomic_store_n(&s_texhash_full, on != 0, __ATOMIC_RELAXED); }
static int s_skip_fp_dirty;       /* PS3RECOMP_ENG_SKIP_FP changed: re-read the list */
static void eng_skip_fp_set(int id, int v) { (void)id; (void)v; __atomic_store_n(&s_skip_fp_dirty, 1, __ATOMIC_RELAXED); }
static u32 s_dbounds_of[2]; static int s_dbounds_held;   /* the bounds of the collected draw being sent (pc_draws_exec.inc) */
static int s_dbounds_on = -1;     /* PS3RECOMP_ENG_DEPTH_BOUNDS (live); -1 not read yet */
/* (M3, 2026-11-29) 1 = the backend draws NV4097 depth bounds with the device's own test (set by the Vulkan backend
 * when it made the device: the depthBounds feature, PS3_PC_DEPTH_BOUNDS). Then the render state carries the enable
 * bit (a pipeline with the test), the backend reads the bounds at each draw (rsx_draw_engine_depth_bounds), the
 * fragment-program emulation below is not used (no depth copy, no discard, nothing volatile), and the native
 * executor's material key leaves the bound values out (they change per object every frame). */
int g_rsx_dbounds_native;
static void eng_dbounds_set(int id, int v) { (void)id; __atomic_store_n(&s_dbounds_on, v != 0, __ATOMIC_RELAXED); }
/* PS3RECOMP_ENG_SHADOW_CMP (live): the depth compare's operand order
 * (rsx_fp_set_shadow_rsx_order); the shadow descriptors are part of the
 * program key, so a change recompiles the comparing programs. */
static int s_shadow_epoch;   /* (rsx3) PS3RECOMP_ENG_TEXGEN: the shadow switches changed */
static void eng_shadow_cmp_set(int id, int v) { (void)id; rsx_fp_set_shadow_rsx_order(v != 0); __atomic_fetch_add(&s_shadow_epoch, 1, __ATOMIC_RELAXED); }
/* PS3RECOMP_ENG_SHADOW_D24 (live, diagnostic): the depth compare's precision
 * and filter order (rsx_fp_set_shadow_d24); part of the shadow descriptor,
 * so a change recompiles the comparing programs too. */
static void eng_shadow_d24_set(int id, int v) { (void)id; rsx_fp_set_shadow_d24(v); __atomic_fetch_add(&s_shadow_epoch, 1, __ATOMIC_RELAXED); }
/* PS3RECOMP_SOFT_SHADOWS (live, the menu's Lighting page; ps3_lightfx.h): the
 * filter of the game's filtered shadow lookups (rsx_fp_shadow_desc.soft), so
 * like the two above a change re-keys the programs that read a shadow map. */
static void eng_soft_shadows_set(int level)
{
    rsx_fp_set_shadow_soft(level);
    __atomic_fetch_add(&s_shadow_epoch, 1, __ATOMIC_RELAXED);
}
static int eng_soft_shadows_apply(const char* v)
{
    ps3_lightfx_set(PS3_LFX_SOFT_SHADOWS, v);
    eng_soft_shadows_set(ps3_lightfx_get(PS3_LFX_SOFT_SHADOWS));
    return 1;
}
/* PS3RECOMP_ENG_POLY_OFFSET (live): the polygon offset
 * (SET_POLY_OFFSET_FILL_ENABLE 0x0A68, SET_POLYGON_OFFSET_SCALE_FACTOR /
 * _BIAS 0x0A78 / 0x0A7C), which this engine used to ignore. inFAMOUS 2 draws
 * its sun-shadow casters (the 1024x1024 cascades at zeta 0x0F2F0000) with it
 * on, slope 1 and 2000 depth units. Without it a caster that is also a
 * receiver meets its own depth in the map, and since v0.2.12 compares in the
 * RSX's order (strict "stored > reference" = lit) it fails on every other
 * texel: acne, the sawtooth dark bands and dot lattices on walls, trims and
 * foliage under grazing light. 0 = no offset, as before; N > 1 multiplies the
 * constant term (diagnostic). PS3RECOMP_ENG_POLY_OFFSET_UNITS=<k> (read once)
 * scales it too; PS3RECOMP_ENG_POLY_OFFSET_LOG=1 prints, once each, the depth
 * targets written with which cull and offset, and the programs that compare
 * against a depth map (unit, operator, map size). */
static int s_poly_offset = -1;
static void eng_poly_offset_set(int id, int v) { (void)id; __atomic_store_n(&s_poly_offset, v > 0 ? v : 0, __ATOMIC_RELAXED); }
/* PS3RECOMP_ENG_SOFT_BIAS (live, default 1; 0 = as before): with the Lighting
 * page's soft shadows (PS3RECOMP_SOFT_SHADOWS = s > 0) a caster's polygon
 * offset slope factor is multiplied by R = s + 1. The game sizes its casters'
 * slope-scaled offset (inFAMOUS 2: factor 1) for the RSX's 2x2 filtered
 * compare, whose taps lie within one map texel of the receiver; the soft
 * filter's tent reads taps up to R texels away (fp_shadow_helper), and on a
 * surface sloped to the light such a tap's stored depth is up to R texels'
 * worth of slope nearer the light than the receiver -- faint contour bands on
 * the lit side of faces and clothes (the Kuo cutscene at Softer). Only a
 * positive offset (a caster pushed away from the light) is scaled; off at
 * s = 0, the game's own filter. */
static int s_soft_bias = -1;
static void eng_soft_bias_set(int id, int v) { (void)id; __atomic_store_n(&s_soft_bias, v != 0, __ATOMIC_RELAXED); }
/* PS3RECOMP_ENG_SHADE_BACKFACE (live, after PS3T_ENG_SHADOW_D24; default 1):
 * inFAMOUS 2 draws its world sun-shadow casters "second-depth" (cull FRONT,
 * no polygon offset: the map holds the casters' back faces; game code
 * 0x002F05D0-0x002F0720, mode counter at guest 0x00A8EF50), and its sun mask
 * (FP 55295a0f6cc1985b) biases the reference only for stencil bit 7
 * (characters and some props). A world surface turned away from the sun
 * therefore compares against its own depth: the 2x2 PCF gives a 0..1 ramp
 * per shadow texel, and the deferred composite (FP f384f111ad5956ba) adds
 * mask x sun x N.L unclamped, so the ramp prints as a lattice of dark and
 * ambient-blue dots and stair-steps on every shaded wall at dusk. 1: the
 * composite treats a stencil-bit-7-clear receiver whose N.L < 0 as shadowed
 * (sun mask 0, i.e. ambient only), the look a second-depth map is meant to
 * give; bit-7 receivers keep the game's designed negative N.L. 0 = v0.2.14.
 * PS3RECOMP_ENG_BACKFACE_CASTER_BIAS=<N> (read once, diagnostic): those
 * cull-FRONT depth-only casters get a depth bias of -N x the slope and
 * -1000 x N units (pulled towards the light; < 0 pushes them away). */
static int s_shade_backface = -1;
static void eng_shade_backface_set(int id, int v) { (void)id; __atomic_store_n(&s_shade_backface, v != 0, __ATOMIC_RELAXED); }
#define ENG_SHADE_BACKFACE_FP 0xf384f111ad5956baull
/* PS3RECOMP_ENG_CUBE_GUEST (live, after PS3T_ENG_CUBE_GUEST; default on since
 * v0.5.5, =0 = the old lookup order) and PS3RECOMP_ENG_CUBELOG=1 (read once, diagnostic):
 * see eng_cube_unit, before sink_bind_textures. */
static int s_cube_guest = -1;
static void eng_cube_guest_set(int id, int v) { (void)id; __atomic_store_n(&s_cube_guest, v != 0, __ATOMIC_RELAXED); }
/* PS3RECOMP_DOF=0 / PS3RECOMP_EDGE_BLUR=0 (live, the PC menu's Graphics
 * page): inFAMOUS 2's depth of field and its screen-edge blur turned off.
 * Unset or 1 = the game's own picture.
 *
 * Both are ONE full-screen pass of the game, FX_DOF_BLEND (the post object
 * built by func_002FD1E4 keeps it at +0xA0), FP 59313a119f622eb5 with
 * VP dd2553b92143f18f, drawn into the scene target after the deferred
 * composite (RenderDoc, rd-scout1 frame 47024, event 12578):
 *   unit 0  the depth buffer as RGBA8 -> d; w = c1.x + c1.y * d
 *   unit 1  the sharp scene (a copy)                              = S
 *   unit 2  the scene at 1/4 x 1/4 (320x180), alpha a weight      = Q
 *   unit 3  Q blurred again (320x180), alpha a weight             = B
 *   n = saturate(c2.y / w + c3.x), f = saturate(c2.w / w + c3.z)
 *   a = n * Q.a * c4.x                       (depth of field, first band)
 *   b = max(f * B.a * c5.x, tc0.z)           (second band, or the edge blur)
 *   out = lerp(lerp(S, Q, a), B, b)
 * tc0.z is vertex attribute 8 of the pass's 12-index screen mesh (centre +
 * 4 corners): 0 in the middle, an edge weight at the corners (the TOD
 * EDGE_BLUR_LIMITS). c4.x/c5.x are the depth-of-field strength.
 * Measured (PS3RECOMP_FX_LOG, tw-fxlog1: boot to the docks tutorial and its
 * camera turns): edge weight 0 throughout; DOF strength 0.3-1.0 in the
 * cutscenes, 0.55 in play -- the "motion blur" on distant things when the
 * camera turns is this depth of field (the game has no motion blur pass).
 * Off = those terms replaced by 0 in that program's generated shader: a = 0
 * and b = 0 exactly, so the pass returns S, the sharp scene, bit for bit
 * (every input is a finite UNORM sample). Nothing else in the frame
 * changes (the game still makes the two quarter-size images; they are
 * small). A change builds the other variant of this one pipeline (part of
 * its key).
 * (dofov, 2026-11-13) PS3RECOMP_DOF=play: off in gameplay only. The game's
 * gameplay depth of field is one steady far blur (0.55 in the docks
 * tutorial); its cutscenes set their own strength and focus per shot (0.3 to
 * 1.0: the focus pulls on faces). Which one a frame is, only the title knows
 * (include/ps3emu/ps3_title_view.h: the port's camera-mode hooks): at each
 * frame's end the setting in effect for the next frame (s_fx_dof) is 0 while
 * the title says "the player's camera", 1 otherwise. Both variants of the
 * pipeline stay built, so a cut costs nothing; the frame of a cut may still
 * have the other one (the title's mark comes from the guest's camera update
 * of that frame, the draws are recorded after it). A title that says nothing
 * (-1): off, as "Off" (the player asked for no blur in gameplay). */
#define ENG_DOF_BLEND_FP 0x59313a119f622eb5ull
static int s_fx_dof = -1, s_fx_edge = -1;   /* 1 on (the game's), 0 off, -1 not read yet */
static int s_fx_dof_mode = 1;                /* (dofov) the setting: 0 off, 1 on, 2 off in gameplay */
static int eng_fx_on(const char* v) { return !(v && v[0] == '0' && v[1] == 0); }
static int eng_fx_dof_mode_of(const char* v)
{
    if (v && (!strcmp(v, "play") || !strcmp(v, "gameplay") || !strcmp(v, "2"))) return 2;
    return eng_fx_on(v);
}
/* The value in effect for the next frame (the pipeline key and the delta engine's knobs read s_fx_dof). */
static void eng_fx_dof_frame(void)
{
    const int mode = __atomic_load_n(&s_fx_dof_mode, __ATOMIC_RELAXED);
    int on = mode != 0;
    if (mode == 2) {
        extern unsigned long long ps3_ms_now(void);
        on = ps3_title_view_gameplay(ps3_ms_now()) == 0;   /* off in gameplay and when the title says nothing */
    }
    if (__atomic_load_n(&s_fx_dof, __ATOMIC_RELAXED) != on) __atomic_store_n(&s_fx_dof, on, __ATOMIC_RELAXED);
}
static int eng_fx_dof_apply(const char* v)
{
    __atomic_store_n(&s_fx_dof_mode, eng_fx_dof_mode_of(v), __ATOMIC_RELAXED);
    eng_fx_dof_frame();
    return 1;
}
static int eng_fx_edge_apply(const char* v) { __atomic_store_n(&s_fx_edge, eng_fx_on(v), __ATOMIC_RELAXED); return 1; }
/* The HUD's opacity is the game's own, nothing is added here (2026-12-14; from 2026-11-24 to then its vertex alpha
 * counted 2.7 times, a number taken from screenshots). Traced in the EBOOT: 0x465404 gives each HUD widget's alpha =
 * the widget's own opacity (+0x2D8) x, for a widget with USE_HUD_ALPHA (+0x310), the float at
 * 0x74CB88[Options > HEADS-UP DISPLAY] = { 1.0, 0.6, 0.25, 0.0 } x the widget's animated alpha tracks. The option's
 * index is the profile's word at 0xA64E20+0x69C (set by 0x4E8D8, saved in STATE, 0 = 1.0 in a new game), so a
 * see-through HUD is that option (index 2 = "FAINT"). The HUD's two fragment programs (2921adcb9c915692 and, for the
 * minimap's picture, c27f8c01b940df8a) multiply texture x vertex colour and premultiply; they run unchanged.
 *
 * The game world runs while Cole's per-frame update (0x1578F8, the game module's cheats.cpp hook) runs: it stops in
 * the pause menu, the map and pausing dialogs. Read by the HUD scale (GitHub #174), which leaves those alone. */
#define ENG_HUD_FP     0x2921adcb9c915692ull
#define ENG_HUD_MAP_FP 0xc27f8c01b940df8aull
static volatile u64 s_hud_world_ns;
static u64 eng_ds_now(void);
void ps3_hud_world_ticked(void) { __atomic_store_n(&s_hud_world_ns, eng_ds_now(), __ATOMIC_RELAXED); }
static int eng_hud_in_world(void)
{
    const u64 t = __atomic_load_n(&s_hud_world_ns, __ATOMIC_RELAXED);
    return t && eng_ds_now() - t < 100000000ull;
}
/* [drs] 0 = paused (pause menu, map, pausing dialog, cutscene); 1 = running, or no hook to tell */
int ps3_hud_world_running(void)
{
    return !__atomic_load_n(&s_hud_world_ns, __ATOMIC_RELAXED) || eng_hud_in_world();
}
/* Replace every `from` in `buf` with `to`; the count, or -1 when it would not fit. */
static int eng_hlsl_replace(char* buf, size_t cap, const char* from, const char* to)
{
    const size_t fl = strlen(from), tl = strlen(to);
    int hits = 0;
    for (char* q = strstr(buf, from); q; q = strstr(q + tl, from)) {
        const size_t len = strlen(buf);
        if (len - fl + tl + 1 > cap) return -1;
        memmove(q + tl, q + fl, len + 1 - (size_t)(q - buf) - fl);
        memcpy(q, to, tl);
        hits++;
    }
    return hits;
}
/* PS3RECOMP_ENG_DEPTH_CLAMP (live): NV4097_SET_ZMIN_MAX_CONTROL (0x1D78,
 * cellGcmSetZMinMaxControl: bits 0-3 cull at the near/far planes, 4-7 depth
 * clamp, 8-11 cull ignores W), which this engine used to ignore (always
 * clip). inFAMOUS 2 draws its sun-shadow casters with (0, 1, 0): no near/far
 * clipping, depth clamped ("pancaking": a caster between the sun and the
 * cascade's near plane lands on depth 0 instead of being cut away). The near
 * cascade's light-space depth range is tight, so with clipping the tall
 * casters (building tops, roofs) fell in front of its near plane and were
 * cut: a building's shadow on the street showed from afar (far cascades,
 * wide range) and vanished up close. As RPCS3: clamp when the clamp bit is
 * set or near/far clipping is off. 0 = always clip, as before. */
static int s_depth_clamp = -1;
static int s_clamp_cull_flip = -1;
static void eng_clamp_cull_flip_set(int id, int v) { (void)id; __atomic_store_n(&s_clamp_cull_flip, v > 0, __ATOMIC_RELAXED); }
static void eng_depth_clamp_set(int id, int v) { (void)id; __atomic_store_n(&s_depth_clamp, v != 0, __ATOMIC_RELAXED); }
/* The current draw's depth-bounds test as the fragment program emulates it
 * (eng_depth_bounds_prepare): unit + 1 of the depth copy it reads, 0 = none. */
static struct { u32 unit; float mn, mx; } s_dbz;

/* Guest memory and the RSX offset resolvers, declared the way every backend
 * that reads guest data declares them (rsx_vertex_fetch.h). */
extern u8* vm_base;
u32 cellGcmResolveLocated(int local, u32 offset);
/* (rsx-vtx) bumped by cellGcmSys whenever an RSX offset may translate to
 * another address (IO map / unmap, a local page recorded, init) */
extern volatile u32 g_gcm_xlate_gen;
/* Non-zero only when the offset's page is in the IO table, so a caller can
 * tell IO-mapped main memory from "assume VRAM". */
u32 cellGcmResolveIO(u32 offset);
/* The guest VM's OOB guard: the size a host backed, or 0 for "the whole 32-bit
 * space is backed and no check is needed" (runtime/memory/vm.h). */
extern u32 ppu_vm_size;

/* ------------------------------------------------------------------------- */

#define ENG_MAX_SURFACES   64
#define ENG_MAX_ZDEPTHS    64
#define ENG_MAX_TEXTURES   RSX_DRAW_ENGINE_TEXTURE_CACHE
#define ENG_MAX_VTEXTURES  64
#define ENG_MAX_PIPELINES  32768   /* (rsx5) was 8192: the opening fight alone builds ~1200; pipelines are never evicted */
#define ENG_MAX_BATCHES    256
#define ENG_VERT_STRIDE    (RSX_DSP_NUM_VERTEX_ATTR * 16u)
#define ENG_INVALID        0xFFFFFFFFu
/* Guest textures larger than this are a misdecoded register, not an image;
 * rsx_live_draw.c rejects the same 4096 bound (2033). */
#define ENG_MAX_TEX_DIM    4096u
/* A surface declaration beyond this is a guest pointer read as clip
 * dimensions. rsx_live_draw.c's surface-guard (2625) preserves the existing
 * target rather than destroying a live one. */
#define ENG_MAX_SURFACE_DIM 8192u

#define ENG_VP_CB_BYTES    ((RSX_DSP_NUM_CONSTANTS + 2) * 16u)
#define ENG_FP_MAX_BYTES   0x10000u

#define M_ALPHA_TEST_ENABLE   0x0304
#define M_ALPHA_FUNC          0x0308
#define M_ALPHA_REF           0x030C
#define M_BLEND_ENABLE        0x0310
#define M_BLEND_SFACTOR       0x0314
#define M_BLEND_DFACTOR       0x0318
#define M_BLEND_EQUATION      0x0320
#define M_COLOR_MASK          0x0324
#define M_STENCIL_TEST_ENABLE 0x0328
#define M_STENCIL_MASK        0x032C
#define M_STENCIL_FUNC        0x0330
#define M_STENCIL_FUNC_REF    0x0334
#define M_STENCIL_FUNC_MASK   0x0338
#define M_STENCIL_OP_FAIL     0x033C
#define M_STENCIL_OP_ZFAIL    0x0340
#define M_STENCIL_OP_ZPASS    0x0344
#define M_TWO_SIDED_STENCIL   0x0348
#define M_BACK_STENCIL_FUNC   0x0350
#define M_BACK_STENCIL_OP_FAIL  0x035C
#define M_BACK_STENCIL_OP_ZFAIL 0x0360
#define M_BACK_STENCIL_OP_ZPASS 0x0364
#define M_DEPTH_BOUNDS_ENABLE 0x0380
#define M_DEPTH_BOUNDS_MIN    0x0384
#define M_DEPTH_BOUNDS_MAX    0x0388
#define M_SCISSOR_HORIZONTAL  0x08C0
#define M_SCISSOR_VERTICAL    0x08C4
#define M_DEPTH_FUNC          0x0A6C
#define M_DEPTH_WRITE         0x0A70
#define M_DEPTH_TEST_ENABLE   0x0A74
#define M_POLY_OFFSET_FILL    0x0A68
#define M_POLY_OFFSET_SCALE   0x0A78
#define M_POLY_OFFSET_BIAS    0x0A7C
#define M_ZSTENCIL_CLEAR      0x1D8C

/* ---- module state -------------------------------------------------------- */

typedef struct {
    u32 location, offset;
    u32 w, h;
    rsx_be_format fmt;
    u32 handle;
    u32 stamp;           /* last time it was bound as a target (LRU, newest-wins) */
    u32 wb_stamp;        /* stamp at the last write-back into guest memory */
    u8  kq;              /* PS3RECOMP_FX_RES: the backend image is w*kq/4 x h*kq/4 (0 or 4: w x h) */
    u8  keep;            /* (fx12) PS3RECOMP_FX_GLOW: made at w x h whatever the internal resolution */
} eng_surface;
static u32 s_surf_clock;

/* Framebuffer fetch for read-modify-write passes (rsx_fp_apply_fbfetch).
 * inFAMOUS 2's G-buffer decals blend by hand: each one samples the albedo,
 * normals and material targets it is drawing into, at its own pixel, and
 * the engine copied all three whole targets before EVERY such draw (161
 * full-screen copies a frame on the New Marais walk, ~half the GPU frame at
 * PS3_RES_SCALE=1.5). With PS3_RES_SCALE they also read the wrong pixel:
 * the game's screen texcoord is built for its own 1280x720 grid and does not
 * land on the scaled fragment's own texel, so a decal carried a neighbour's
 * albedo/normal across every edge -- the specks and short vertical streaks
 * on faces (eyelids, nostrils, lips, the face's outline). Reading the
 * attachment itself (Metal [[color(k)]]) needs no copy and is exactly the
 * fragment's own pixel. PS3RECOMP_ENG_FBFETCH (live):
 * unset = on when the targets are scaled (PS3_RES_SCALE or PS3_ASPECT not 1),
 * 1 = always, 0 = never (the copies). */
static volatile int s_fbf_mode = -1;
static void eng_fbf_set(int id, int v) { (void)id; __atomic_store_n(&s_fbf_mode, v, __ATOMIC_RELAXED); }
/* (lowend) Also a menu setting (ps3_settings.h): the low-end defaults turn it
 * on at 720p, where the copies cost ~2 ms of GPU a frame on the city walk
 * (vk_overlay_lowend.inc). The toggle watch is taken at the engine's init and
 * the environment read again after it: the toggles may have been seeded before
 * the low-end defaults set the variable. "" = unset (on when scaled). */
static int eng_fbf_apply(const char* v)
{
    eng_fbf_set(0, (v && *v) ? atoi(v) : -1);
    return 1;
}
static void eng_fbf_init(void)
{
    ps3_toggle_watch(PS3T_ENG_FBFETCH, eng_fbf_set);
    const char* e = getenv("PS3RECOMP_ENG_FBFETCH");
    if (e && *e) eng_fbf_apply(e);
    ps3_setting_register("PS3RECOMP_ENG_FBFETCH", eng_fbf_apply);
}
int (*g_rsx_fbf_ms_target)(u32 handle);   /* [aa] the backend: is this target drawn multisampled? */
static struct {
    u32 cand;                    /* units that sample one of the draw's own targets */
    u8  att[16];                 /* ... which colour attachment */
    u8  sel[16][4];              /* ... through which channel crossbar */
    u32 slot[16], remap[16], fmt[16];
    u32 applied;                 /* the pipeline read them from the attachment */
} s_fbf;

typedef struct {
    u32 location, offset;
    u32 w, h;
    u32 handle;
    u32 snapshot;          /* sampleable copy, or 0                        */
    int cleared;
    int had_write;
    int snapshot_valid;
    u32 snapshot_rgba;     /* colour-format (depth bytes) copy, or 0      */
    int snapshot_rgba_valid;
    u32 crop_rgba;         /* top-left crop of the colour-format copy, or 0 */
    u32 crop_w, crop_h;    /* its size (a texture smaller than the buffer)  */
    int crop_valid;
    u32 crop_z;            /* top-left crop of the sampleable copy, or 0    */
    u32 crop_z_w, crop_z_h;
    int crop_z_valid;
    u32 stamp;             /* last depth write (s_surf_clock)             */
    u32 wb_stamp;          /* stamp at the last write-back into guest memory */
    u64 writer_fp;         /* structural hash of the last depth-writing FP (RESOLVE_LOG) */
    u8  kq;                /* PS3RECOMP_FX_RES: scale of the last depth write (0 or 4: none) */
    u32 square;            /* (city) the last pass that asked for it was a shadow map's: a square of 512 or more */
    u32 ndraw;             /* (city) this frame's draws that write it: the log's count of shadow map draws */
} eng_zdepth;

typedef struct {
    u32 location, offset, format, width, height, pitch, remap, cubemap;
    u32 handle;
    u64 content_hash;
    u64 sparse_hash;            /* eng_texture_sparse_hash, the per-frame check */
    u32 last_hash_frame;
    u32 last_full_frame;        /* the last full content hash (eng_texture_get) */
    u64 last_use_serial;
    u32 levels, span;           /* eng_texture_span for these levels */
    u32 depth;                  /* slices of a 3D texture, else 1 */
    u8 icon_atlas;              /* the button-prompt atlas (rsx_button_icons.c) */
    u32 icon_gen;               /* the glyph set it was drawn with */
    u8 wt_ok;                   /* rsx_wtrack: the span was armed and the upload matches it */
    u64 wt_stamp;               /* ... the page versions it was armed with */
    u8 modded;                  /* PS3_MODS: the upload was a pack's replacement */
    u8 hd;                      /* (hdtex) the upload was the pack's HD version: its scale (2, 4; memory x scale^2) */
    u32 ws_frame;               /* (rsx5) PS3RECOMP_LIMITS: the last frame that bound it */
    u32 acct;                   /* (lowend) the bytes it adds to s_tex_bytes (span with a texture, else 0) */
    u8 res_marked;              /* (preload) marked for a re-upload (packs / HD switched): not kept in VRAM by content */
    u32 res_made;               /* (preload) the frame this content's texture was made (taken back counts) */
    u32 ver, own;               /* (pc_draws_mats.inc) new whenever the picture is another; == s_own_gen: its pages report writes */
} eng_texture;
static u32 s_tex_ver;
static u32 s_slot_tix;                                /* the last eng_texture_slot's entry */
static u32 s_bt_tix[RSX_BE_MAX_TEXTURES]; static int s_bt_plain;   /* sink_bind_textures: the units' entries; every unit is a plain guest texture */
/* (rsx5) PS3RECOMP_LIMITS: textures bound this frame (the working set the
 * cache must hold), and PS3RECOMP_ENG_TEX_RETRY (default 1; 0 = never, as
 * before): an entry whose texture could not be made (handle 0 -- the backend's
 * object table or memory was full at the time) is retried after 60 frames
 * instead of sampling black for the rest of the session. */
static u32 s_tex_ws;
static int s_tex_retry = -1;

/* rsx_button_icons: the glyph set of this frame, and whether the upload
 * that just ran was the prompt atlas. */
static u32 s_icon_gen, s_ring_gen = 1;      /* s_ring_gen: the aiming circle's pictures (icon_atlas 2) */
#define ENG_ICON_GEN(e) ((e)->icon_atlas == 2 ? s_ring_gen : s_icon_gen)
static int s_upload_atlas;
/* PS3_MODS: the upload that just ran was a pack's replacement; the content
 * hash of the texture the last eng_texture_slot returned (its pack key is
 * eng_texmod_key of it: the effects-texture list of the dump). */
static int s_upload_modded;
static int s_upload_hd;                 /* (hdtex) the upload that just ran was the pack's HD version: its scale */
static volatile u64 s_tex_pressure_bytes;   /* (hdtex) declared again below: the backend's limit, 0 = none */
static u64 s_slot_hash;
/* (perf) The content hash of the bytes the next eng_texture_upload decodes, when
 * its caller has just computed it over the same span (s_upload_hash_ok): the
 * pack lookup took a second full hash of every texture uploaded otherwise. */
static u64 s_upload_hash;
static int s_upload_hash_ok;
rsx_hattr g_rsx_hattr;
int g_rsx_hattr_on;
rsx_tex_stats g_rsx_tstat;   /* (stutter) */
static void eng_tstat(unsigned long long ns)
{
    g_rsx_tstat.n++;
    g_rsx_tstat.ns += ns;
    if (ns > g_rsx_tstat.worst_ns) g_rsx_tstat.worst_ns = ns;
}

#include "ps3emu/ps3_limits.h"   /* (limits) the runtime's gauges in the same lines */
/* ---- PS3RECOMP_LIMITS (rsx_draw_engine.h) ---------------------------------- */
rsx_lim g_rsx_lim[RSX_LIM_COUNT] = {
    [RSX_LIM_TEXCACHE] = { "texcache" },           [RSX_LIM_TEXEVICT_RECENT] = { "tex_evict_recent" },
    [RSX_LIM_SURFACES] = { "targets" },            [RSX_LIM_ZDEPTHS] = { "depths" },
    [RSX_LIM_PIPELINES] = { "eng_pipelines" },     [RSX_LIM_VCACHE] = { "vcache" },
    [RSX_LIM_VCACHE_MB] = { "vcache_mb" },         [RSX_LIM_ICACHE] = { "icache" },
    [RSX_LIM_ICACHE_MB] = { "icache_mb" },         [RSX_LIM_DRAW_REFS] = { "draw_refs" },
    [RSX_LIM_DRAW_BATCHES] = { "draw_batches" },   [RSX_LIM_INLINE] = { "inline_bytes" },
    [RSX_LIM_IMM] = { "imm_verts" },               [RSX_LIM_GPU_LIGHTS] = { "gpu_lights" },
    [RSX_LIM_DROPS] = { "draws_dropped" },         [RSX_LIM_VK_OBJ] = { "vk_objects" },
    [RSX_LIM_VK_PIPE] = { "vk_pipelines" },        [RSX_LIM_VK_FB] = { "vk_framebuffers" },
    [RSX_LIM_VK_SAMP] = { "vk_samplers" },         [RSX_LIM_VK_DSETS] = { "vk_dsets_batch" },
    [RSX_LIM_VK_DEAD_IMG] = { "vk_dead_img" },     [RSX_LIM_VK_DEAD_FB] = { "vk_dead_fb" },
    [RSX_LIM_VK_DEAD_BUF] = { "vk_dead_buf" },     [RSX_LIM_VK_VB] = { "vk_vbufs" },
    [RSX_LIM_VK_ARENA_V] = { "arena_v_mb" },       [RSX_LIM_VK_ARENA_I] = { "arena_i_mb" },
    [RSX_LIM_VK_ARENA_U] = { "arena_u_mb" },       [RSX_LIM_VK_ARENA_S] = { "arena_s_mb" },
    [RSX_LIM_VK_ARENA_G] = { "arena_g_mb" },       [RSX_LIM_VK_CSNAP] = { "vk_csnap_batch" },
    [RSX_LIM_VK_ZRGBA] = { "vk_zrgba_batch" },     [RSX_LIM_VK_FBFIN] = { "vk_fbfin_sets" },
    [RSX_LIM_VK_TQ_RING] = { "tq_ring_kb" },       [RSX_LIM_VK_MIDFLUSH] = { "midframe_waits" },
    [RSX_LIM_VK_IMGPOOL] = { "vk_imgpool" },
    [RSX_LIM_GCM_IOMAP] = { "gcm_io_maps" },       [RSX_LIM_GCM_REFQ] = { "gcm_ref_queue" },
    [RSX_LIM_GCM_UPLOADS] = { "gcm_uploads" },     [RSX_LIM_GCM_TABLES] = { "gcm_tables" },
};
static volatile long s_lim_any;
void (*g_rsx_log_hook)(const char* line, unsigned n);
volatile long g_rsx_hudlog_key;   /* (minimap) PS3RECOMP_ENG_HUDLOG_KEY, rsx_draw_engine.h */
/* (rsx5, round 3) one whole line to the log hook, or to stderr as before */
static void rsx_log_line(char* line, int len, int cap)
{
    if (len < 0) return;
    if (len >= cap - 1) { len = cap - 2; line[len++] = '\n'; line[len] = 0; }   /* cut: keep the newline */
    if (g_rsx_log_hook) g_rsx_log_hook(line, (unsigned)len);
    else                fputs(line, stderr);
}
/* (minimap) one formatted line the same way (the HUDLOG lines: a key-asked
 * window prints ~100 draws at once, which must not hold the RSX thread on a
 * slow disk the way direct stderr writes would) */
static void rsx_logf(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void rsx_logf(const char* fmt, ...)
{
    char line[1024];
    va_list ap;
    va_start(ap, fmt);
    const int k = vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    rsx_log_line(line, k, (int)sizeof line);
}
void rsx_lim_event(int id, int kind, const char* what)
{
    if (id < 0 || id >= RSX_LIM_COUNT) return;
    rsx_lim* l = &g_rsx_lim[id];
    const unsigned long long n = kind ? ++l->evict : ++l->full;
    l->frame_ev++;
    s_lim_any = 1;
    /* nothing silent, nothing flooding: the 1st, 2nd, 3rd, then every power of two */
    if (n <= 3u || (n & (n - 1u)) == 0u) {
        char line[640];
        const int k = snprintf(line, sizeof line, "[limits] %s %s #%llu%s%s (use %llu, peak %llu, cap %llu)\n",
                               l->name, kind ? "evicted a live entry" : "FULL", n, what ? ": " : "",
                               what ? what : "", l->cur, l->peak, l->cap);
        rsx_log_line(line, k, (int)sizeof line);
    }
}
const char* rsx_lim_take_frame(char* buf, unsigned n)
{
    if (!n) return "";
    buf[0] = 0;
    /* (limits) the runtime's gauges (ps3_limits.h) hit since the last call come first */
    unsigned p = ps3_limits_pending() ? (unsigned)ps3_limits_take_frame(buf, 0, (int)n) : 0u;
    if (!s_lim_any) return buf;
    s_lim_any = 0;
    for (int i = 0; i < RSX_LIM_COUNT; i++) {
        if (!g_rsx_lim[i].frame_ev) continue;
        const int w = snprintf(buf + p, n - p, "%s%s:%llu", p ? "," : "", g_rsx_lim[i].name, g_rsx_lim[i].frame_ev);
        g_rsx_lim[i].frame_ev = 0;
        if (w < 0 || (unsigned)w >= n - p) { buf[p] = 0; break; }
        p += (unsigned)w;
    }
    return buf;
}
int rsx_lim_format(char* line, int size, const char* why)
{
    if (!line || size < 128) return 0;
    int p = 0;
#define LIM_APPEND(...) do { if (p < size) { const int w_ = snprintf(line + p, (size_t)(size - p), __VA_ARGS__); \
                                             if (w_ > 0) p += w_; } } while (0)
    LIM_APPEND("[limits] %s:", why ? why : "summary");
    for (int i = 0; i < RSX_LIM_COUNT && p < size - 64; i++) {
        const rsx_lim* l = &g_rsx_lim[i];
        if (!l->peak && !l->full && !l->evict) continue;
        LIM_APPEND(" %s=%llu/", l->name, l->peak);
        if (l->cap) LIM_APPEND("%llu", l->cap); else LIM_APPEND("-");
        if (l->full)  LIM_APPEND("!%llu", l->full);
        if (l->evict) LIM_APPEND("~%llu", l->evict);
    }
#undef LIM_APPEND
    if (p > 0 && p < size)   /* (limits) the runtime's half: process + ps3_lim gauges */
        p = ps3_limits_format(line, p, size);
    if (p < 0) p = 0;
    if (p >= size) p = size - 1;
    line[p] = 0;
    return p;
}
void rsx_lim_summary(FILE* f, const char* why)
{
    if (!f) return;
    char line[3072];
    int p = rsx_lim_format(line, (int)sizeof line - 1, why);
    line[p++] = '\n'; line[p] = 0;
    if (f == stderr && g_rsx_log_hook) { g_rsx_log_hook(line, (unsigned)p); return; }   /* (rsx5) */
    fputs(line, f);
    fflush(f);
}
static void eng_dsp_limit(int what, u32 n)
{
    if (what == 2) { if (n > g_rsx_lim[RSX_LIM_IMM].peak) rsx_lim_use(RSX_LIM_IMM, n); return; }
    if (what == 1) rsx_lim_event(RSX_LIM_IMM, 0, "an immediate-mode draw had more vertices than the cap: the rest are not drawn");
    else           rsx_lim_event(RSX_LIM_INLINE, 0, "an inline vertex stream past the cap: the draw is dropped");
}
static void rsx_lim_atexit(void) { rsx_lim_summary(stderr, "at exit (peak/cap, !full ~live evictions)"); }
void rsx_lim_frame(void)
{
    static int on = -1;
    static unsigned long long last;
    extern unsigned long long ps3_ms_now(void);
    if (__builtin_expect(on < 0, 0)) { const char* e = getenv("PS3RECOMP_LIMITS"); on = e && *e && *e != '0'; }
    if (!on) return;
    const unsigned long long now = ps3_ms_now();
    if (!last) { last = now; return; }
    static unsigned long long period = 0;   /* (limits) PS3RECOMP_LIMITS_S=<s>, default 5 */
    if (!period) { const char* e = getenv("PS3RECOMP_LIMITS_S"); const double v = e ? atof(e) : 0.0;
                   period = v >= 1.0 ? (unsigned long long)(v * 1000.0) : 5000u; }
    if (now - last < period) return;
    last = now;
    rsx_lim_summary(stderr, period == 5000u ? "5s (peak/cap, !full ~live evictions)"
                                            : "periodic (peak/cap, !full ~live evictions)");
}
/* Non-zero: eng_texture_upload refills this 2D texture in place instead of
 * creating one (the atlas redraw when the backend has no object to spare). */
static u32 s_upload_into;

typedef struct { u64 key; u32 handle; u8 fixed; u32 fbf; } eng_pipeline;   /* fbf: s_fbf.applied */

/* base: VERTEX_DATA_BASE_INDEX when an index packet arrived (sink_draw_index;
 * 0 for an array packet, which the base index does not apply to). */
typedef struct { u32 first, count, base; } eng_batch;

typedef struct {
    u32 location, offset, pitch, width, height;
    int valid;
} eng_display_buffer;

static struct {
    const rsx_draw_backend* be;
    int ready;
    int default_on;
    u32 width, height;

    rsx_dispatch rsx;

    eng_surface surfaces[ENG_MAX_SURFACES];
    u32 n_surfaces;
    eng_zdepth zdepths[ENG_MAX_ZDEPTHS];
    u32 n_zdepths;
    eng_texture textures[ENG_MAX_TEXTURES];
    u32 n_textures;
    eng_pipeline pipelines[ENG_MAX_PIPELINES];
    u32 n_pipelines;
    eng_display_buffer display_buffers[8];

    u32 frames;
    u64 texture_use_serial;
    /* (#171) eng_tex_lru_victim: the least recently used entries of the last scan, oldest first (index and the
     * serial it had then), and the next one to try */
    u32 tv_idx[64];
    u64 tv_ser[64];
    u32 tv_n, tv_at;
    u32 guest_draws;
    u32 last_guest_draws;
    u32 last_present_surface;
    u32 last_flip_buffer;

    /* staging: decoded texture levels, the constant blocks, the index list */
    u8* tex_staging;
    u32 tex_staging_cap;
    u8* vp_cb;
    /* The vp_c[] rows the current vertex program can read (eng_vertex_layout):
     * vpc_full when it reads any row (relative addressing, no end flag, or no
     * guest program), else [vpc_lo, vpc_lo + vpc_n). */
    int vpc_full;
    u32 vpc_lo, vpc_n;
    u8* fp_cb;
    u32 fp_cb_cap;
    u32* indices;
    u32 index_cap;

    /* The draw's fragment-program constants: the program memo's block (see
     * eng_fp_current), valid until the next draw's lookup. */
    const rsx_fp_constant_block* fp_constants;
} g;
/* (pc_draws) the backend for a call that reads, writes or frees content a collected draw may use: those draws first */
static inline const rsx_draw_backend* pcd_be(void) { rsx_pcd_sync(PCD_WHY_BE); return g.be; }

/* (rnd1) PS3RECOMP_ENG_DELTA (rsx_draw_delta.inc, included before sink_end):
 * what the stages below report to it. s_dl_bump_rec: eng_surface_get_kq notes
 * the target slots whose stamp it moved (the draw's target lookup replays them
 * when it is reused); s_dl_zgen: a depth target was made or replaced;
 * s_tex_volatile: the draw's textures came from a path whose result depends on
 * what was drawn before (depth / colour copies, framebuffer fetch, the GPU light
 * passes), so the next draw binds them again; s_dl_ev: an engine event that
 * ends every reuse (clear, write-back, present). */
static int s_dl_bump_rec;
static u32 s_dl_bumps[8], s_dl_nbumps;
static u32 s_dl_zgen;
static int s_dl_surf_fail;   /* a target or depth lookup could not make its object (retried next draw) */
static int s_tex_volatile;
static int s_texvol_site;   /* (2026-11-29 M3 diag) the source line that last made a draw's textures volatile */
/* (M3, 2026-11-29) PS3_PC_NP_ZSNAP (default 1): a unit that reads the depth buffer as colour (the A8R8G8B8 snapshot,
 * the light / occlusion volumes) still makes the draw volatile for the delta engine, but as a NOTE the native executor
 * can re-check per draw (eng_zsnap_check: the same depth slot still newest, the same snapshot and view) instead of
 * refusing the material. s_tex_vol_other: some OTHER volatile source this draw (then no material, as before). */
static int s_tex_vol_other;
typedef struct { u32 n; u8 unit[4]; u8 slot[4]; rsx_dsp_texture t[4]; u32 handle[4]; } eng_zsnap_notes;
static eng_zsnap_notes s_zsn;
static int s_zsnap_on = -1;
static u32 s_dl_ev;
static inline void dl_note_bump(u32 slot)
{
    if (!s_dl_bump_rec) return;
    if (s_dl_nbumps < 8u) s_dl_bumps[s_dl_nbumps++] = slot;
    else s_dl_nbumps = 9u;   /* more than a replay holds: not reusable */
}

/* [shadow] PS3RECOMP_SHADOW_BIAS: the slope term x the shadow map's scale for a draw into a
 * scaled map (rsx_shadow_res.inc eng_shres_bias_k sets it before each call; 1 = as the game) */
static float s_shres_bias_k = 1.0f;
/* the guest's polygon offset in the host's units, by the settings below */
static inline void eng_poly_offset_host(float* slope_p, float* constant_p, float units_k, int mode)
{
    float slope = *slope_p, constant = *constant_p;
    if (slope != slope) slope = 0.0f;
    if (constant != constant) constant = 0.0f;
    constant *= units_k * (float)mode;   /* mode > 1: diagnostic multiple */
    slope *= s_shres_bias_k;             /* [shadow] PS3RECOMP_SHADOW_BIAS (1 unless set) */
    if (slope > 0.0f && constant >= 0.0f) {   /* PS3RECOMP_ENG_SOFT_BIAS */
        int sbv = __atomic_load_n(&s_soft_bias, __ATOMIC_RELAXED);
        if (__builtin_expect(sbv < 0, 0)) sbv = ps3_toggle_watch(PS3T_ENG_SOFT_BIAS, eng_soft_bias_set) != 0;
        const int soft = sbv ? ps3_lightfx_get(PS3_LFX_SOFT_SHADOWS) : 0;
        if (soft > 0) slope *= (float)(soft + 1);
    }
    *slope_p = slope; *constant_p = constant;
}
static float s_poly_units_k = -1.0f;   /* PS3RECOMP_ENG_POLY_OFFSET_UNITS */
/* fill / sr / br: the polygon offset registers' values (a collected draw brings its own: pc_draws_exec.inc) */
static void eng_apply_depth_bias_v(u32 zeta_offset, const rsx_be_render_state* rs, u32 fill, u32 sr, u32 br)
{
    if (!g.be->set_depth_bias) return;
    if (__builtin_expect(__atomic_load_n(&s_poly_offset, __ATOMIC_RELAXED) < 0, 0)) {
        const char* e = getenv("PS3RECOMP_ENG_POLY_OFFSET");
        const int v = e ? atoi(e) : 1;
        __atomic_store_n(&s_poly_offset, v > 0 ? v : 0, __ATOMIC_RELAXED);
        ps3_toggle_watch(PS3T_ENG_POLY_OFFSET, eng_poly_offset_set);
    }
    static int log_on = -1;
    float units_k = s_poly_units_k;
    if (units_k < 0.0f) { const char* e = getenv("PS3RECOMP_ENG_POLY_OFFSET_UNITS");
        units_k = e ? (float)atof(e) : 1.0f; if (units_k < 0.0f) units_k = 0.0f;
        s_poly_units_k = units_k;
        e = getenv("PS3RECOMP_ENG_POLY_OFFSET_LOG"); log_on = e && *e == '1'; }
    const u32 en = fill & 1u;
    float slope = 0.0f, constant = 0.0f;
    const int mode = __atomic_load_n(&s_poly_offset, __ATOMIC_RELAXED);
    if (en && mode) {
        memcpy(&slope, &sr, 4); memcpy(&constant, &br, 4);
        eng_poly_offset_host(&slope, &constant, units_k, mode);
    }
    /* PS3RECOMP_ENG_BACKFACE_CASTER_BIAS (diagnostic, see SHADE_BACKFACE). */
    static int sb = -1000;
    if (sb == -1000) { const char* e = getenv("PS3RECOMP_ENG_BACKFACE_CASTER_BIAS"); sb = e ? atoi(e) : 0; }
    if (sb && !(en && mode) && rs->depth_write && rs->depth_test && rs->color_mask == 0 &&
        rs->cull_enable && rs->cull_face == 0x0404u) {
        slope = -(float)sb;
        constant = -1000.0f * (float)sb;
    }
    if (log_on && rs->depth_write) {
        /* Which depth targets the offset draws write, how they cull. */
        static u32 seen[64][4]; static int nseen;
        const u32 cull = rs->cull_enable ? rs->cull_face : 0;
        int k = 0; for (; k < nseen; k++)
            if (seen[k][0] == zeta_offset && seen[k][1] == (en ? sr : 0xFFFFFFFFu) && seen[k][2] == (en ? br : 0) && seen[k][3] == cull) break;
        if (k == nseen && nseen < 64) { seen[nseen][0] = zeta_offset; seen[nseen][1] = en ? sr : 0xFFFFFFFFu;
            seen[nseen][2] = en ? br : 0; seen[nseen][3] = cull; nseen++;
            float fs, fb; memcpy(&fs, &sr, 4); memcpy(&fb, &br, 4);
            fprintf(stderr, "[rsx engine] zwrite zeta 0x%08X cull 0x%X poly offset %s scale %g bias %g\n",
                    zeta_offset, cull, en ? "ON" : "off", (double)fs, (double)fb); }
    }
    g.be->set_depth_bias(g.be->user, constant, slope);
}
static void eng_apply_depth_bias(u32 zeta_offset, const rsx_be_render_state* rs)
{
    eng_apply_depth_bias_v(zeta_offset, rs, rsx_dsp_reg(&g.rsx, M_POLY_OFFSET_FILL), rsx_dsp_reg(&g.rsx, M_POLY_OFFSET_SCALE),
                           rsx_dsp_reg(&g.rsx, M_POLY_OFFSET_BIAS));
}

static void eng_apply_depth_clip_v(u32 zeta_offset, const rsx_be_render_state* rs, float vp_sy, u32 v)   /* v: 0x1D78 */
{
    if (!g.be->set_depth_clamp) return;
    if (__builtin_expect(__atomic_load_n(&s_depth_clamp, __ATOMIC_RELAXED) < 0, 0)) {
        const char* e = getenv("PS3RECOMP_ENG_DEPTH_CLAMP");
        __atomic_store_n(&s_depth_clamp, !(e && *e == '0'), __ATOMIC_RELAXED);
        ps3_toggle_watch(PS3T_ENG_DEPTH_CLAMP, eng_depth_clamp_set);
        e = getenv("PS3RECOMP_ENG_CLAMP_CULL_FLIP");
        __atomic_store_n(&s_clamp_cull_flip, e && atoi(e) > 0, __ATOMIC_RELAXED);
        ps3_toggle_watch(PS3T_ENG_CLAMP_CULL_FLIP, eng_clamp_cull_flip_set);
    }
    const int clamp = __atomic_load_n(&s_depth_clamp, __ATOMIC_RELAXED)
                   && ((v & 0xF0u) != 0 || (v & 0xFu) == 0);
    static int log_on = -1;
    if (log_on < 0) { const char* e = getenv("PS3RECOMP_ENG_POLY_OFFSET_LOG"); log_on = e && *e == '1'; }
    if (log_on) {
        static u32 seen[64][3]; static int nseen;
        const u32 cf = (rs->cull_enable ? rs->cull_face : 0) | (rs->front_face << 16) | (vp_sy < 0.0f ? 0x80000000u : 0);
        int k = 0; for (; k < nseen; k++) if (seen[k][0] == zeta_offset && seen[k][1] == v && seen[k][2] == cf) break;
        if (k == nseen && nseen < 64) { seen[nseen][0] = zeta_offset; seen[nseen][1] = v; seen[nseen][2] = cf; nseen++;
            fprintf(stderr, "[rsx engine] zeta 0x%08X ZMIN_MAX_CONTROL 0x%X -> depth %s; cull 0x%X front 0x%X viewport y %s\n",
                    zeta_offset, v, clamp ? "clamp" : "clip", rs->cull_enable ? rs->cull_face : 0, rs->front_face,
                    vp_sy < 0.0f ? "-" : "+"); }
    }
    g.be->set_depth_clamp(g.be->user, clamp);
}
static void eng_apply_depth_clip(u32 zeta_offset, const rsx_be_render_state* rs, float vp_sy)
{
    eng_apply_depth_clip_v(zeta_offset, rs, vp_sy, rsx_dsp_reg(&g.rsx, 0x1D78));
}

/* The decompilers' HLSL. The VP decompiler builds bodies up to 192 KB. */
static char s_vs_hlsl[256 * 1024];
static char s_ps_hlsl[256 * 1024];

/* [aa] PS3RECOMP_ALPHA_AA's programs: [0] rewritten, [1] another comparison
 * (plain test), [2] text not the test's own (plain test kept); [3] mip level
 * helpers added, [4] no room for them (the level is 0: plain test). Read by
 * the Vulkan backend's [aa] stats line. */
u64 g_eng_aa_progs[5];
/* The mip level the thin-cut-out test reads (rsx_fp_alpha_aa_lod), defined on
 * the final text; when it cannot be, the test reads level 0 (the plain one). */
static void eng_aa_lod(char* ps, u32 ps_cap, int hv)   /* hv: the harvest (eng_make_text): no counters, no log */
{
    if (!strstr(ps, "_rsx_alod")) return;
    const int r = rsx_fp_alpha_aa_lod(ps, ps_cap);
    if (r > 0) { if (!hv) g_eng_aa_progs[3]++; return; }
    if (r < 0) {
        if (!hv) g_eng_aa_progs[4]++;
        eng_hlsl_replace(ps, ps_cap, "max(_rsx_alod, 0.0)", "0.0");
        static u32 said;
        if (!hv && said++ < 4) fprintf(stderr, "[aa] WARNING: no room for the mip-level helpers: plain alpha test\n");
    }
}

/* The draw accumulator: one BEGIN_END group's batches, references and cuts. */
static struct {
    eng_batch arr[ENG_MAX_BATCHES];
    u32 n_arr;
    eng_batch idx[ENG_MAX_BATCHES];
    u32 n_idx;
    u32 n_packets;
    /* (minimap2) The index packets' VERTEX_DATA_BASE_INDEX: idx_base is the
     * first packet's; idx_mixed = some packet had another one (an instanced
     * draw: a title sets BASE_INDEX before each instance's packet inside one
     * BEGIN/END -- inFAMOUS 2's 0x0018358C -- and often resets it before END,
     * so the register at END is no packet's). eng_idx_base(). */
    u32 idx_base;
    int idx_mixed;

    rsx_vertex_ref* refs;
    u32 n_refs, cap_refs, n_source_refs;
    int refs_remapped;
    /* An index-cache hit leaves refs[1..n_refs) unwritten (they are span
     * consecutive ids from refs[0], base lazy_base): dc_refs_fill() writes them
     * for the one later reader (a non-indexed refetch). 0 = all written. */
    u32 refs_lazy, lazy_base;
    rsx_vertex_remap ref_remap;
    const u32* pre_map;   /* (prep-ahead) the draw's triangle list from a prepared record (rsx_pcr_prep.inc), else NULL */

    u32* cuts;
    u32 n_cuts, cap_cuts;

    u8* verts;
    u64 verts_cap;
    u32 n_verts;
    u32 vbuf;          /* a cached persistent vertex buffer this draw uses, else 0 */
    int vbuf_hit;      /* dc.verts was NOT filled: the cache supplied the vertices */
    const void* vce;   /* (dofov) that cache entry (eng_vc_entry): its position box, PS3RECOMP_WIDE_FILL */
    /* (pcr) PS3_PC_RENDER bit 32: the draw's vertices as the guest's own arrays, byte-swapped and packed one
     * array per attribute (no float4 conversion); the GPU reads the formats itself (draw_raw). dc.verts unset. */
    int raw;
    u8* raw_buf;
    u32 raw_cap, raw_bytes, raw_n;
    rsx_be_raw_attr raw_attr[RSX_DSP_NUM_VERTEX_ATTR];

    rsx_vertex_layout_plan layout;
    rsx_vertex_fetch_plan fetch_plan;
    int fetch_ok;
    /* (rsx-vtx) refs are one run of vertex ids from refs[0] (one base): the
     * fetch's fast path may read straight down the spans */
    int consecutive;
    /* (rsx-vtx) PS3RECOMP_ENG_PAIR_MEMO hit: fetch_plan was not prepared for
     * this draw (the non-indexed refetch in sink_end prepares it) */
    int plan_stale;

    /* INLINE_ARRAY stream for this group, when the vertices came down the
     * FIFO rather than from a vertex array. */
    const u8* inl;
    u32 inl_bytes;
} dc;

/* ---- guest memory -------------------------------------------------------- */

/* rsx_dsp_* locations are RSX_LOCATION_LOCAL = 0 / _MAIN = 1;
 * cellGcmResolveLocated's argument is the opposite sense (1 = local), and
 * getting that backwards resolves every VRAM object through the IO table. */
static rsx_vertex_guest_ptr_fn s_guest_reader;
static void* s_guest_user;

void rsx_draw_engine_set_guest_memory(rsx_vertex_guest_ptr_fn reader, void* user)
{
    s_dl_ev++;   /* (rnd1) PS3RECOMP_ENG_DELTA */
    s_guest_reader = reader;
    s_guest_user = user;
}

static const u8* eng_guest_ptr(void* user, u32 location, u32 offset,
                               u32 min_bytes)
{
    (void)user;
    if (!min_bytes || min_bytes > (256u << 20)) return NULL;
    if (s_guest_reader) return s_guest_reader(s_guest_user, location, offset, min_bytes);
    if (!vm_base) return NULL;
    const u32 ea = cellGcmResolveLocated(location == RSX_LOCATION_LOCAL, offset);
    if (!ea) return NULL;
    if (ppu_vm_size && (u64)ea + min_bytes > ppu_vm_size) return NULL;
    return vm_base + ea;
}

static u64 eng_fnv1a(const void* data, u32 n, u64 hash)
{
    const u8* p = (const u8*)data;
    for (u32 i = 0; i < n; i++) { hash ^= p[i]; hash *= 1099511628211ull; }
    return hash;
}
/* (rsx5) PS3RECOMP_ENG_FASTKEY: the pipeline key's hash, eight bytes a step.
 * Each step is a bijection of the running hash for a given word and of the
 * word for a given hash (xor, odd multiply, xor-shift), as FNV-1a's is per
 * byte; the segment length goes in first so conditional segments cannot run
 * together. */
static int s_fastkey = -1;
static inline int eng_fastkey_on(void)
{
    if (__builtin_expect(s_fastkey < 0, 0)) {
        const char* e = getenv("PS3RECOMP_ENG_FASTKEY");
        s_fastkey = !(e && *e == '0');
    }
    return s_fastkey;
}
static inline u64 eng_kmix(u64 h, u64 v)
{
    h = (h ^ v) * 0xFF51AFD7ED558CCDull;
    return h ^ (h >> 31);
}
static u64 eng_khash(const void* data, u32 n, u64 h)
{
    const u8* p = (const u8*)data;
    h = eng_kmix(h, 0x9E3779B97F4A7C15ull ^ n);
    for (; n >= 8u; n -= 8u, p += 8) { u64 v; memcpy(&v, p, 8); h = eng_kmix(h, v); }
    if (n) { u64 v = 0; memcpy(&v, p, n); h = eng_kmix(h, v); }
    return h;
}
_Static_assert(sizeof(rsx_be_render_state) % 4u == 0u &&
               offsetof(rsx_be_render_state, alpha_ref_raw) == 8u &&
               offsetof(rsx_be_render_state, blend_enable) == 16u,
               "rsx_be_render_state: the fast key hashes it as two runs of u32 fields");

/* ---- render state -------------------------------------------------------- */

void rsx_draw_engine_decode_render_state(const rsx_dispatch* rsx,
                                         rsx_be_render_state* rs)
{
    memset(rs, 0, sizeof(*rs));
    rs->depth_bounds = g_rsx_dbounds_native && (rsx_dsp_reg(rsx, M_DEPTH_BOUNDS_ENABLE) & 1u) &&
                       __atomic_load_n(&s_dbounds_on, __ATOMIC_RELAXED) != 0;   /* (M3) */
    rs->alpha_test_enable = rsx_dsp_reg(rsx, M_ALPHA_TEST_ENABLE) & 1;
    rs->alpha_func   = rsx_dsp_reg(rsx, M_ALPHA_FUNC);
    rs->alpha_ref_raw = rsx_dsp_reg(rsx, M_ALPHA_REF);
    rsx_dsp_surface sf;
    rsx_dsp_get_surface(rsx, &sf);
    rs->alpha_ref_format = sf.color_format;
    rs->rt_fp16 = sf.color_format == RSX_SURFACE_FMT_F_W16Z16Y16X16;
    rs->blend_enable = rsx_dsp_reg(rsx, M_BLEND_ENABLE) & 1;
    const u32 sfac = rsx_dsp_reg(rsx, M_BLEND_SFACTOR);
    const u32 dfac = rsx_dsp_reg(rsx, M_BLEND_DFACTOR);
    const u32 eq   = rsx_dsp_reg(rsx, M_BLEND_EQUATION);
    rs->sf_rgb = sfac & 0xFFFF; rs->sf_a = sfac >> 16;
    rs->df_rgb = dfac & 0xFFFF; rs->df_a = dfac >> 16;
    rs->eq_rgb = eq & 0xFFFF;   rs->eq_a = eq >> 16;
    rs->depth_test  = rsx_dsp_reg(rsx, M_DEPTH_TEST_ENABLE) & 1;
    rs->depth_write = rsx_dsp_reg(rsx, M_DEPTH_WRITE) & 1;
    rs->depth_func  = rsx_dsp_reg(rsx, M_DEPTH_FUNC);
    rs->cull_enable = rsx_dsp_reg(rsx, 0x183C) & 1;
    rs->cull_face   = rsx_dsp_reg(rsx, 0x1830);
    rs->front_face  = rsx_dsp_reg(rsx, 0x1834);
    /* PS3RECOMP_ENG_CLAMP_CULL_FLIP=1 (live, DIAGNOSTIC): the opposite
     * winding for draws with the depth clamp set (inFAMOUS 2: the sun-shadow
     * casters), to tell which faces of an object land in the shadow map. */
    if (__atomic_load_n(&s_clamp_cull_flip, __ATOMIC_RELAXED) > 0 && (rsx_dsp_reg(rsx, 0x1D78) & 0xF0u))
        rs->front_face = rs->front_face == 0x0901u ? 0x0900u : 0x0901u;
    /* The RAW register: a game-written 0 is a real "write no colour channel"
     * (a depth-prime pass), and rsx_dispatch_init seeds the nv40 reset value
     * so never-written reads as all-on. */
    rs->color_mask  = rsx_dsp_reg(rsx, M_COLOR_MASK);
    rs->color_mask_mrt = rsx_dsp_reg(rsx, 0x0370) & 0xFFF0u;
    rs->blend_mrt      = rsx_dsp_reg(rsx, 0x036C) & 0xEu;
    rs->stencil_enable    = rsx_dsp_reg(rsx, M_STENCIL_TEST_ENABLE) & 1;
    rs->stencil_two_sided = rsx_dsp_reg(rsx, M_TWO_SIDED_STENCIL) & 1;
    rs->s_func       = rsx_dsp_reg(rsx, M_STENCIL_FUNC);
    rs->s_func_mask  = rsx_dsp_reg(rsx, M_STENCIL_FUNC_MASK) & 0xFF;
    rs->s_write_mask = rsx_dsp_reg(rsx, M_STENCIL_MASK) & 0xFF;
    rs->s_fail       = rsx_dsp_reg(rsx, M_STENCIL_OP_FAIL);
    rs->s_zfail      = rsx_dsp_reg(rsx, M_STENCIL_OP_ZFAIL);
    rs->s_zpass      = rsx_dsp_reg(rsx, M_STENCIL_OP_ZPASS);
    rs->bs_func      = rsx_dsp_reg(rsx, M_BACK_STENCIL_FUNC);
    rs->bs_fail      = rsx_dsp_reg(rsx, M_BACK_STENCIL_OP_FAIL);
    rs->bs_zfail     = rsx_dsp_reg(rsx, M_BACK_STENCIL_OP_ZFAIL);
    rs->bs_zpass     = rsx_dsp_reg(rsx, M_BACK_STENCIL_OP_ZPASS);
}

u64 rsx_draw_engine_hash_render_state(const rsx_be_render_state* rs, u64 hash)
{
#define ENG_HASH_FIELD(name) hash = eng_fnv1a(&rs->name, sizeof(rs->name), hash)
    /* The alpha REFERENCE is deliberately absent: it lives in the fragment
     * constant block, so a title animating a fade must not compile a new
     * pipeline per frame. Enable and compare mode still select a variant.
     * Every field is listed by name so struct padding can never be identity
     * (rsx_live_draw.c:3151-3185). */
    ENG_HASH_FIELD(alpha_test_enable);
    ENG_HASH_FIELD(alpha_func);
    ENG_HASH_FIELD(blend_enable);
    ENG_HASH_FIELD(sf_rgb);
    ENG_HASH_FIELD(df_rgb);
    ENG_HASH_FIELD(sf_a);
    ENG_HASH_FIELD(df_a);
    ENG_HASH_FIELD(eq_rgb);
    ENG_HASH_FIELD(eq_a);
    ENG_HASH_FIELD(depth_test);
    ENG_HASH_FIELD(depth_write);
    ENG_HASH_FIELD(depth_func);
    ENG_HASH_FIELD(cull_enable);
    ENG_HASH_FIELD(cull_face);
    ENG_HASH_FIELD(front_face);
    ENG_HASH_FIELD(color_mask);
    ENG_HASH_FIELD(color_mask_mrt);
    ENG_HASH_FIELD(blend_mrt);
    ENG_HASH_FIELD(rt_fp16);
    ENG_HASH_FIELD(stencil_enable);
    ENG_HASH_FIELD(stencil_two_sided);
    ENG_HASH_FIELD(s_func);
    ENG_HASH_FIELD(s_func_mask);
    ENG_HASH_FIELD(s_write_mask);
    ENG_HASH_FIELD(s_fail);
    ENG_HASH_FIELD(s_zfail);
    ENG_HASH_FIELD(s_zpass);
    ENG_HASH_FIELD(bs_func);
    ENG_HASH_FIELD(bs_fail);
    ENG_HASH_FIELD(bs_zfail);
    ENG_HASH_FIELD(bs_zpass);
#undef ENG_HASH_FIELD
    return hash;
}

/* ---- topology expansion -------------------------------------------------- */

/* Every expansion is bounded by the restart cuts, so a strip that the guest
 * broke with the sentinel index gets no connecting triangle across the break.
 * Missing that decode is what upstream's aa7fb63 records as "the exploded
 * spiky mesh that occluded the scene". */
u32 rsx_draw_engine_topology_index_count(u32 primitive, u32 source_refs,
                                         const u32* cuts, u32 cut_count)
{
    const u32 segments = cut_count + 1;
    switch (primitive) {
    case RSX_PRIMITIVE_TRIANGLES:
        return source_refs - source_refs % 3u;
    case RSX_PRIMITIVE_TRIANGLE_STRIP:
    case RSX_PRIMITIVE_TRIANGLE_FAN:
    case RSX_PRIMITIVE_POLYGON: {
        u32 total = 0;
        for (u32 s = 0; s < segments; s++) {
            u32 begin, count;
            rsx_restart_segment_bounds(cuts, cut_count, source_refs, s,
                                       &begin, &count);
            (void)begin;
            if (count >= 3) total += (count - 2) * 3;
        }
        return total;
    }
    case RSX_PRIMITIVE_QUAD_STRIP: {
        /* Two vertices per quad after the first pair, so a segment of n
         * carries (n - 2) / 2 quads and an odd trailing vertex is dropped. */
        u32 total = 0;
        for (u32 s = 0; s < segments; s++) {
            u32 begin, count;
            rsx_restart_segment_bounds(cuts, cut_count, source_refs, s,
                                       &begin, &count);
            (void)begin;
            if (count >= 4) total += ((count - 2u) / 2u) * 6u;
        }
        return total;
    }
    case RSX_PRIMITIVE_QUADS:
        return (source_refs / 4u) * 6u;
    default:
        return 0;
    }
}

static u32 eng_topology_vertex(const u32* occurrence_to_unique, u32 occurrence)
{
    return occurrence_to_unique ? occurrence_to_unique[occurrence] : occurrence;
}

void rsx_draw_engine_write_topology_indices(u32 primitive, u32 source_refs,
                                            const u32* cuts, u32 cut_count,
                                            const u32* occurrence_to_unique,
                                            u32* indices)
{
    u32 write = 0;
    const u32 segments = cut_count + 1;
    switch (primitive) {
    case RSX_PRIMITIVE_TRIANGLES: {
        const u32 count = source_refs - source_refs % 3u;
        for (u32 o = 0; o < count; o++)
            indices[write++] = eng_topology_vertex(occurrence_to_unique, o);
        break;
    }
    case RSX_PRIMITIVE_TRIANGLE_STRIP:
        for (u32 s = 0; s < segments; s++) {
            u32 begin, count;
            rsx_restart_segment_bounds(cuts, cut_count, source_refs, s,
                                       &begin, &count);
            if (count < 3) continue;
            /* Odd triangles swap their first two vertices, so the whole strip
             * keeps one winding. */
            for (u32 i = 0; i + 2 < count; i++) {
                indices[write++] = eng_topology_vertex(
                    occurrence_to_unique, begin + i + (i & 1u));
                indices[write++] = eng_topology_vertex(
                    occurrence_to_unique, begin + i + 1u - (i & 1u));
                indices[write++] = eng_topology_vertex(
                    occurrence_to_unique, begin + i + 2u);
            }
        }
        break;
    /* A polygon is a convex fan around its own first vertex, which is what
     * both of this tree's other renderers make of one. */
    case RSX_PRIMITIVE_TRIANGLE_FAN:
    case RSX_PRIMITIVE_POLYGON:
        for (u32 s = 0; s < segments; s++) {
            u32 begin, count;
            rsx_restart_segment_bounds(cuts, cut_count, source_refs, s,
                                       &begin, &count);
            if (count < 3) continue;
            for (u32 i = 1; i + 1 < count; i++) {
                indices[write++] = eng_topology_vertex(occurrence_to_unique, begin);
                indices[write++] = eng_topology_vertex(occurrence_to_unique, begin + i);
                indices[write++] = eng_topology_vertex(occurrence_to_unique, begin + i + 1u);
            }
        }
        break;
    case RSX_PRIMITIVE_QUAD_STRIP:
        for (u32 s = 0; s < segments; s++) {
            u32 begin, count;
            rsx_restart_segment_bounds(cuts, cut_count, source_refs, s,
                                       &begin, &count);
            if (count < 4) continue;
            /* Every quad is split along the diagonal between the two pairs,
             * so each one keeps the strip's winding without alternating the
             * way a triangle strip has to; a cut simply starts the pairing
             * again from the segment's own first vertex. This is the
             * expansion the vtable path's emit_vertices performs. */
            for (u32 q = 0; q + 3 < count; q += 2) {
                indices[write++] = eng_topology_vertex(occurrence_to_unique, begin + q);
                indices[write++] = eng_topology_vertex(occurrence_to_unique, begin + q + 1u);
                indices[write++] = eng_topology_vertex(occurrence_to_unique, begin + q + 2u);
                indices[write++] = eng_topology_vertex(occurrence_to_unique, begin + q + 1u);
                indices[write++] = eng_topology_vertex(occurrence_to_unique, begin + q + 3u);
                indices[write++] = eng_topology_vertex(occurrence_to_unique, begin + q + 2u);
            }
        }
        break;
    case RSX_PRIMITIVE_QUADS:
        for (u32 q = 0; q < source_refs / 4u; q++) {
            const u32 base = q * 4u;
            indices[write++] = eng_topology_vertex(occurrence_to_unique, base);
            indices[write++] = eng_topology_vertex(occurrence_to_unique, base + 1u);
            indices[write++] = eng_topology_vertex(occurrence_to_unique, base + 2u);
            indices[write++] = eng_topology_vertex(occurrence_to_unique, base + 2u);
            indices[write++] = eng_topology_vertex(occurrence_to_unique, base + 3u);
            indices[write++] = eng_topology_vertex(occurrence_to_unique, base);
        }
        break;
    default:
        break;
    }
}

/* Does this primitive become an indexed triangle list, and is the index buffer
 * needed at all? rsx_vertex_topology_plan answers that for the reference
 * engine, whose own expansion stops at quads. Quad strips and polygons are
 * this engine's, so their two cases are decided here rather than in the
 * shared helper, which the vendored rsx_live_draw.c also calls. */
static int eng_topology_rebuild(u32 primitive, int refs_remapped, int* indexed)
{
    if (primitive == RSX_PRIMITIVE_QUAD_STRIP ||
        primitive == RSX_PRIMITIVE_POLYGON) {
        (void)refs_remapped;
        *indexed = 1;
        return 1;
    }
    return rsx_vertex_topology_plan(primitive, refs_remapped, indexed);
}

/* ---- surfaces ------------------------------------------------------------ */

static rsx_be_format eng_surface_format(u32 color_format)
{
    switch (color_format & 0x1Fu) {
    case RSX_SURFACE_FMT_F_W16Z16Y16X16: return RSX_BE_FMT_R16G16B16A16F;
    case 0x0C: return RSX_BE_FMT_R32G32B32A32F;
    case 0x0D: return RSX_BE_FMT_R32F;
    default:   return RSX_BE_FMT_R8G8B8A8;
    }
}

/* Decode the guest's own bytes behind a colour surface into host R,G,B,A rows
 * so a freshly created target starts with what the title CPU-initialised it
 * to. Returns the staging pointer, or NULL when the bytes are unreadable or
 * the format is not one the decoder handles. */
static const void* eng_surface_seed(u32 location, u32 offset, u32 w, u32 h,
                                    rsx_be_format fmt, u32* out_row_bytes)
{
    *out_row_bytes = 0;
    if (fmt != RSX_BE_FMT_R8G8B8A8) return NULL;
    /* Only a surface in IO-mapped MAIN memory is seeded. RSX local memory is
     * reserved and not backed by this tree's guest VM -- runtime/memory/vm.h
     * maps the whole space PROT_NONE and commits main memory and the stacks,
     * leaving a runner to commit what its own title needs -- so reading a VRAM
     * surface's backing would fault long before it could help. Both halves are
     * checked: the DMA context says which space the offset is in, and the IO
     * table says the page is really mapped. */
    if (location != RSX_LOCATION_MAIN ||
        (!s_guest_reader && !cellGcmResolveIO(offset))) return NULL;
    rsx_tex_layout tl;
    /* A8R8G8B8 with the LN bit: a surface is linear, never swizzled. */
    rsx_texture_layout(0x85u | 0x20u, w, h, &tl);
    if (!tl.face_bytes || !tl.dst_row_bytes) return NULL;
    const u8* src = eng_guest_ptr(NULL, location, offset, tl.face_bytes);
    if (!src) return NULL;
    const u32 bytes = tl.dst_row_bytes * tl.rows;
    if (g.tex_staging_cap < bytes) {
        u8* n = (u8*)realloc(g.tex_staging, bytes);
        if (!n) return NULL;
        g.tex_staging = n;
        g.tex_staging_cap = bytes;
    }
    rsx_texture_decode(g.tex_staging, tl.dst_row_bytes, src, w, h, &tl,
                       rsx_texture_argb_is_rgba());
    *out_row_bytes = tl.dst_row_bytes;
    return g.tex_staging;
}

/* A 1024-bit filter over the colour targets' (location, offset), rebuilt
 * when a slot is (re)assigned (eng_surface_get is the only writer): 0 means no
 * target is at that address, so a texture unit's search over every target can
 * be skipped. A stale filter only errs towards 1. PS3RECOMP_ENG_SURF_FILTER=1 to
 * use it (default off: no measured gain). rsx3 2026-11-08: default ON (=0 off) -- with
 * LAZY_REFS, PLAN_LAYOUT and the E-core worker (and FP_MEMO=64, since reverted), city heavy view +4.7%. */
static u32 s_surf_gen, s_surf_filter_gen = ~0u;
static u64 s_surf_filter[16];
static u32 eng_surf_hash(u32 location, u32 offset) { return ((offset ^ (location << 30)) * 0x9E3779B1u) >> 22; }
static int eng_surface_maybe(u32 location, u32 offset)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("PS3RECOMP_ENG_SURF_FILTER"); on = !(e && e[0] == '0'); }   /* rsx3: default on */
    if (!on) return 1;
    if (s_surf_filter_gen != s_surf_gen) {
        memset(s_surf_filter, 0, sizeof s_surf_filter);
        for (u32 i = 0; i < g.n_surfaces; i++) {
            const u32 h = eng_surf_hash(g.surfaces[i].location, g.surfaces[i].offset);
            s_surf_filter[h >> 6] |= 1ull << (h & 63u);
        }
        s_surf_filter_gen = s_surf_gen;
    }
    const u32 h = eng_surf_hash(location, offset);
    return (int)((s_surf_filter[h >> 6] >> (h & 63u)) & 1u);
}

/* ---- effects resolution (PS3RECOMP_FX_RES) -------------------------------
 * Many PS3 titles draw their particles into a small offscreen target and
 * blend it over the frame afterwards. inFAMOUS 2 draws fire, smoke, sparks,
 * debris and the Beast's burning body into 512x288 (0.4 of the 1280x720
 * frame, colour target 0x00B9E000), tested against a 512x288 depth it makes
 * by depth export with a dummy colour target at 0x0F770000; the composite
 * stretches that 2.5x, which is where the blocky edges round fire and smoke
 * and the stair-stepped Beast silhouette come from.
 *
 *   PS3RECOMP_FX_RES=<k> (live)  render the listed targets k times larger:
 *                                1 = as the game (default), 2, 2.5, ...
 *                                (quarter steps, at most 4), "full" = the
 *                                display's size (2.5 for 512x288 at 720p).
 *   PS3RECOMP_FX_RES_TARGETS=<list>  which colour targets: "WxH" (any
 *                                target that size) or "0xOFFSET:WxH"; comma
 *                                separated. Default "512x288" (both of the
 *                                game's particle targets, nothing else).
 *
 * Only the backend image grows: the engine keeps the guest's size for every
 * decision, scales the viewport and scissor of draws into such a target,
 * makes their depth attachment large enough, and scales the top-left crop a
 * later reader of that depth takes (z->kq records the scale of the last
 * depth write, so a zeta shared with an unscaled pass, the water
 * reflection's 256x256, still crops right). Textures that sample the target
 * use normalised coordinates and see the larger image as is. A target the
 * guest reads back through memory (a write-back) is put back to its own
 * size for good, and one the engine would seed from guest memory starts
 * cleared instead. Fragment programs that read WPOS as a screen position
 * would see scaled pixels: in the 1499 programs of the Beast-fight shader
 * dump none does except through the depth-bounds emulation (its own pixel of
 * a depth copy at the same scale, so it stays right); the particle programs
 * reach the soft-particle depth through projective texcoords.
 * Off (1) costs one load per target lookup. */
#define ENG_FXRES_MAX 8
static volatile int s_fxres_q = -1;   /* quarter steps; 4 = off, -2 = "full", -1 not read yet */
static struct { u32 off, w, h; } s_fxres_t[ENG_FXRES_MAX];
static u32 s_fxres_n;
static u32 s_fxres_block[ENG_FXRES_MAX];   /* (offset ^ location << 31) + 1 of targets put back for good */
static u32 s_fxres_nblock;

static int eng_fxres_parse(const char* v)
{
    if (!v || !*v) return 4;
    if (!strcmp(v, "full") || !strcmp(v, "FULL")) return -2;
    const double k = atof(v);
    if (!(k > 1.0)) return 4;
    int q = (int)(k * 4.0 + 0.5);
    return q > 16 ? 16 : q < 4 ? 4 : q;
}
static int eng_fxres_apply(const char* v)
{
    const int q = eng_fxres_parse(v);
    const int was = __atomic_load_n(&s_fxres_q, __ATOMIC_RELAXED);
    if (q != was && !(was == -1 && q == 4))
        fprintf(stderr, "[fxres] effects resolution %s (targets:%s%s)\n", q == 4 ? "as the game" : v,
                s_fxres_n ? "" : " none", s_fxres_n ? (getenv("PS3RECOMP_FX_RES_TARGETS") ? getenv("PS3RECOMP_FX_RES_TARGETS") : " 512x288") : "");
    __atomic_store_n(&s_fxres_q, q, __ATOMIC_RELAXED);
    return 1;
}
static void eng_fxres_init(void)
{
    const char* t = getenv("PS3RECOMP_FX_RES_TARGETS");
    if (!t) t = "512x288";
    s_fxres_n = 0;
    while (*t && s_fxres_n < ENG_FXRES_MAX) {
        while (*t == ',' || *t == ' ') t++;
        if (!*t) break;
        char* e;
        u32 off = ~0u, w, h;
        const unsigned long a = strtoul(t, &e, 0);
        if (*e == ':') { off = (u32)a; t = e + 1; w = (u32)strtoul(t, &e, 10); }
        else w = (u32)a;
        if (*e != 'x' && *e != 'X') break;
        h = (u32)strtoul(e + 1, &e, 10);
        if (w && h) { s_fxres_t[s_fxres_n].off = off; s_fxres_t[s_fxres_n].w = w; s_fxres_t[s_fxres_n].h = h; s_fxres_n++; }
        t = e;
    }
    eng_fxres_apply(getenv("PS3RECOMP_FX_RES"));
}

#include "rsx_shadow_res.inc"   /* [shadow] PS3RECOMP_SHADOW_RES: the sun-shadow maps at 2x / 4x */

/* The scale (quarter steps, 4 = none) the target at this address and guest
 * size gets now. */
static u32 eng_fxres_kq(u32 location, u32 offset, u32 w, u32 h)
{
    { const u32 sk = eng_shres_kq(location, offset, w, h);   /* [shadow] a registered shadow map: its own scale */
      if (__builtin_expect(sk != 0u, 0)) return sk; }
    int q = __atomic_load_n(&s_fxres_q, __ATOMIC_RELAXED);
    if (__builtin_expect(q == 4, 1)) return 4u;
    if (q == -1) { eng_fxres_init(); q = __atomic_load_n(&s_fxres_q, __ATOMIC_RELAXED); if (q == 4) return 4u; }
    u32 i = 0;
    for (; i < s_fxres_n; i++)
        if (s_fxres_t[i].w == w && s_fxres_t[i].h == h && (s_fxres_t[i].off == ~0u || s_fxres_t[i].off == offset)) break;
    if (i == s_fxres_n) return 4u;
    const u32 id = (offset ^ (location << 31)) + 1u;
    for (u32 b = 0; b < s_fxres_nblock; b++) if (s_fxres_block[b] == id) return 4u;
    if (q == -2) q = (int)((4u * g.width + w / 2u) / w);   /* "full": the display's width */
    if (q > 16) q = 16;
    if (q < 4) q = 4;
    while (q > 4 && ((u32)q * w / 4u > ENG_MAX_SURFACE_DIM || (u32)q * h / 4u > ENG_MAX_SURFACE_DIM)) q--;
    return (u32)q;
}
static inline u32 eng_fxres_px(u32 v, u32 kq) { return kq > 4u ? (v * kq + 3u) / 4u : v; }
/* Whether a target is on the list, whatever the scale (the dump's
 * effects-texture list, PS3_MODS_DUMP). */
static int eng_fxres_listed(u32 offset, u32 w, u32 h)
{
    for (u32 i = 0; i < s_fxres_n; i++)
        if (s_fxres_t[i].w == w && s_fxres_t[i].h == h && (s_fxres_t[i].off == ~0u || s_fxres_t[i].off == offset)) return 1;
    return 0;
}

/* A scaled target the guest reads back through memory: back to its own size
 * for good (the backend cannot hand back the guest's pixels of a larger
 * image). The next lookup recreates it. */
static void eng_fxres_block(eng_surface* s)
{
    const u32 id = (s->offset ^ (s->location << 31)) + 1u;
    if (s_fxres_nblock < ENG_FXRES_MAX) s_fxres_block[s_fxres_nblock++] = id;
    fprintf(stderr, "[fxres] target %u:0x%08X %ux%u is read back by the guest: kept at its own size from now on\n",
            s->location, s->offset, s->w, s->h);
}

/* ---- (fx12) the glow and blur chain at the PS3's size (PS3RECOMP_FX_GLOW) --
 * GitHub issue #12: above 720p the glow round lightning, Cole's charged arms
 * and lamps looked blocky and doubled ("ghosting"). That glow is the game's
 * bloom. Each frame it takes the lit picture (a display buffer, 1280x720)
 * down to 320x180 with four POINT taps one texel either side of every 4x4
 * block (FP e6ffee402389db0a, offsets +-1/1280, +-1/720), adds what is bright
 * (76c22dbce2a0342e, which also reads the particles' 512x288), blurs it with a
 * separable 5-tap filter (53b52e72a54d8e27: taps at +4.0, +2.4, +0.5, -1.4,
 * -3.3 texels in c[462..466], e.g. 0.0125 = 4/320), halves it four times
 * (67de822cd6878355, one bilinear tap: 160x90 .. 20x11), blurs every level
 * the same way and sums the levels (e365d8be3295ae95) into the 320x180 the
 * final pass (136d0d1989147bd8) adds to the frame. The depth of field makes
 * its quarter pictures the same way (1280x720 -> 1280x180 -> 320x180, 67de
 * then e6ff). Every offset is a constant in the guest's texels (RenderDoc
 * rd-scout1 frame 47024 events 22617..23150; HUDLOG runs cut3, kuo8-soft).
 *
 * The internal resolution ([res], PS3RECOMP_RENDER_SCALE) drew these targets
 * s times larger like every other screen target while the offsets stayed the
 * same fractions of the picture: at 1440p neighbouring taps of the blur are 2
 * texels apart, so it leaves gaps and a thin bright line comes out as five
 * copies a few pixels apart (the doubled look); the 4:1 downsample reads one
 * texel in 16 of the lit picture instead of the PS3's one in 4, so a
 * lightning bolt's glow breaks into blocks that change as it moves. (At 1080p
 * the gaps are half a texel: hardly visible.) RPCS3 hides the same thing with
 * its resolution scale threshold (targets under 320x320 are not scaled).
 *
 *   PS3RECOMP_FX_GLOW (live) 1 = the targets on the list stay at the guest's
 *       size (the game's filters are exact again), and a draw into one of
 *       them that samples a larger target reads a copy averaged down to that
 *       target's guest size (the backend's color_reduce): the PS3's sampling
 *       of an anti-aliased picture, so a thin bolt glows steadily (default);
 *       2 = the targets at the guest's size, inputs read as they are (what
 *       RPCS3's threshold gives); 0 = as before (scaled like the rest).
 *   PS3RECOMP_FX_GLOW_TARGETS=<list> (read once) "WxH" (any target that size)
 *       or "0xOFFSET:WxH", comma separated. Default: the chain's sizes.
 * The other 2D blurs of that filter (the water reflection's 256x256, the
 * 128x128 character maps) are depth-tested passes or not screen pictures:
 * left scaled. At 720p (nothing scaled) 1 changes only what PS3RECOMP_FX_RES
 * above 1 changed: the bright pass reads the particles averaged down to the
 * 512x288 the PS3's bloom saw. PS3_TOGGLE_FILE: PS3RECOMP_FX_GLOW_MODE=0|1|2. */
#define ENG_GLOW_MAX 16
static volatile int s_glow_mode = -1;   /* 0 scaled, 1 guest size + averaged inputs, 2 guest size; -1 not read yet */
static struct { u32 off, w, h; } s_glow_t[ENG_GLOW_MAX];
static u32 s_glow_n;

static int eng_glow_apply(const char* v)
{
    const int m = (v && v[0] == '0' && !v[1]) ? 0 : (v && v[0] == '2' && !v[1]) ? 2 : 1;
    const int was = __atomic_exchange_n(&s_glow_mode, m, __ATOMIC_RELAXED);
    if (m != was && !(was == -1 && m == 1))
        fprintf(stderr, "[glow] glow and blur targets %s\n",
                m == 0 ? "at the render resolution (as before)" : m == 2 ? "at the PS3's size, inputs as they are"
                                                                 : "at the PS3's size, inputs averaged down");
    return 1;
}
static void eng_glow_init(void)
{
    const char* t = getenv("PS3RECOMP_FX_GLOW_TARGETS");
    if (!t) t = "1280x180,320x180,160x90,80x45,40x22,20x11";
    s_glow_n = 0;
    while (*t && s_glow_n < ENG_GLOW_MAX) {   /* eng_fxres_init's syntax */
        while (*t == ',' || *t == ' ') t++;
        if (!*t) break;
        char* e;
        u32 off = ~0u, w, h;
        const unsigned long a = strtoul(t, &e, 0);
        if (*e == ':') { off = (u32)a; t = e + 1; w = (u32)strtoul(t, &e, 10); }
        else w = (u32)a;
        if (*e != 'x' && *e != 'X') break;
        h = (u32)strtoul(e + 1, &e, 10);
        if (w && h) { s_glow_t[s_glow_n].off = off; s_glow_t[s_glow_n].w = w; s_glow_t[s_glow_n].h = h; s_glow_n++; }
        t = e;
    }
    eng_glow_apply(getenv("PS3RECOMP_FX_GLOW"));
}
/* 1: a colour target of this guest size is made at that size whatever the
 * internal resolution (PS3RECOMP_FX_GLOW on and the size on the list). */
static int eng_dofc_keep_off(u32 offset, u32 w, u32 h);   /* (dofres) below */
static u32 eng_glow_keep(u32 offset, u32 w, u32 h)
{
    if (__builtin_expect(eng_dofc_keep_off(offset, w, h), 0)) return 0u;   /* (dofres) */
    int m = __atomic_load_n(&s_glow_mode, __ATOMIC_RELAXED);
    if (__builtin_expect(m < 0, 0)) { eng_glow_init(); m = __atomic_load_n(&s_glow_mode, __ATOMIC_RELAXED); }
    if (m == 0) return 0u;
    for (u32 i = 0; i < s_glow_n; i++)
        if (s_glow_t[i].w == w && s_glow_t[i].h == h && (s_glow_t[i].off == ~0u || s_glow_t[i].off == offset)) return 1u;
    return 0u;
}

/* ---- (dofres) the depth of field at the render resolution (PS3RECOMP_DOF_RES)
 * GitHub issue #136: the depth of field looks low-res and blocky. The pass
 * (ENG_DOF_BLEND_FP) blends the sharp scene with two quarter pictures, Q and
 * B (units 2 and 3), made by the chain above: 1280x720 -> 1280x180 -> 320x180,
 * then a blur. Their sizes are the glow chain's, so PS3RECOMP_FX_GLOW keeps
 * them at the PS3's 320x180 at every internal resolution, and at 4K the blend
 * stretches them twelve times.
 *
 *   PS3RECOMP_DOF_RES (live)  0 / unset = as the PS3 (the old path exactly);
 *       1 = the depth of field's own targets follow the internal resolution
 *       (the glow chain keeps its PS3RECOMP_FX_GLOW setting).
 *
 * Which targets: learned, never guessed by size alone (the glow chain has the
 * same sizes, maybe the same memory). A draw of the blend names the targets
 * its units 2 and 3 read; a draw into a named target names the 1280x180 or
 * 320x180 targets it reads (the chain, one step a frame, back to the scene,
 * which is not one of those sizes). eng_glow_keep then answers "not kept" for
 * them, so they are made again at the internal resolution (the keep is part
 * of a target's identity, eng_surface_get_kq). Up to ENG_DOFC_MAX, each one
 * logged once. PS3RECOMP_DOF_RES_TARGETS=<list> (read once; tests, and a
 * stand-in if a build ever stops finding them): "0xOFFSET:WxH" entries,
 * comma separated, named from the start (local memory).
 *
 * Why not only that: the chain's taps are constants in the PS3's texels (the
 * downsample's taps +-1/1280, the blur's +4.0 .. -3.3 texels of 320). Drawn
 * k times larger, those same fractions of the picture land k texels apart:
 * the 4:1 downsample would read one texel in 4k^2, the blur would leave gaps
 * (the doubled, shimmering look PS3RECOMP_FX_GLOW was made for). So every
 * draw INTO a named target reads its render-target inputs through
 * rsx_fp_prefilter: each tap is the average of the k x k texels that make up
 * one PS3 texel around it (k from the image's own size over the size the
 * guest gave it, so 1x is the plain tap). The taps then weigh in what they
 * weigh on a PS3, the blur keeps its strength, and only the grid it lands on
 * is finer: what the blend upsamples is k times sharper-edged, not blurrier
 * or weaker. The blend itself reads Q and B as they are (bilinear). */
#define ENG_DOFC_MAX 8u
static volatile int s_dofres = -1;   /* 1 on, 0 off, -1 not read yet */
static struct { u32 loc, off, w, h; } s_dofc[ENG_DOFC_MAX];
static volatile u32 s_dofc_n;
/* the draw being bound: which units go through the prefilter (eng_pipeline_get's key) */
static struct { u32 mask; u16 gw[16], gh[16]; } s_dofpf;
static int eng_dofres_apply(const char* v)
{
    const int on = v && (!strcmp(v, "1") || !strcmp(v, "render") || !strcmp(v, "full"));
    const int was = __atomic_exchange_n(&s_dofres, on, __ATOMIC_RELAXED);
    if (on != was && !(was == -1 && !on))
        fprintf(stderr, "[dofres] depth of field %s\n", on ? "at the render resolution" : "at the PS3's size");
    return 1;
}
static void eng_dofc_seed(void);
static int eng_dofres_on(void)
{
    int m = __atomic_load_n(&s_dofres, __ATOMIC_RELAXED);
    if (__builtin_expect(m < 0, 0)) {
        eng_dofc_seed();
        eng_dofres_apply(getenv("PS3RECOMP_DOF_RES"));
        m = __atomic_load_n(&s_dofres, __ATOMIC_RELAXED);
    }
    return m;
}
/* the chain's sizes: the 1280x180 strip and the 320x180 quarter pictures */
static int eng_dofc_size(u32 w, u32 h) { return h == 180u && (w == 1280u || w == 320u); }
static int eng_dofc_find(u32 loc, u32 off, u32 w, u32 h)
{
    const u32 n = __atomic_load_n(&s_dofc_n, __ATOMIC_ACQUIRE);
    for (u32 i = 0; i < n; i++)
        if (s_dofc[i].off == off && s_dofc[i].w == w && s_dofc[i].h == h && (loc == ~0u || s_dofc[i].loc == loc)) return (int)i;
    return -1;
}
/* RSX thread only (sink_bind_textures) */
static void eng_dofc_add(u32 loc, u32 off, u32 w, u32 h, const char* why)
{
    if (eng_dofc_find(loc, off, w, h) >= 0) return;
    const u32 n = s_dofc_n;
    if (n >= ENG_DOFC_MAX) { static int said; if (!said++) fprintf(stderr, "[dofres] more than %u depth-of-field targets: the rest stay at the PS3's size\n", ENG_DOFC_MAX); return; }
    s_dofc[n].loc = loc; s_dofc[n].off = off; s_dofc[n].w = w; s_dofc[n].h = h;
    __atomic_store_n(&s_dofc_n, n + 1u, __ATOMIC_RELEASE);
    fprintf(stderr, "[dofres] depth-of-field target %u:0x%08X %ux%u (%s): at the render resolution from the next frame\n",
            loc, off, w, h, why);
}
/* PS3RECOMP_DOF_RES_TARGETS: the list named from the start (eng_fxres_init's syntax, the offset required) */
static void eng_dofc_seed(void)
{
    static int done;
    if (done) return;
    done = 1;
    const char* t = getenv("PS3RECOMP_DOF_RES_TARGETS");
    while (t && *t) {
        while (*t == ',' || *t == ' ') t++;
        if (!*t) break;
        char* e;
        const unsigned long a = strtoul(t, &e, 0);
        if (*e != ':') break;
        const u32 w = (u32)strtoul(e + 1, &e, 10);
        if (*e != 'x' && *e != 'X') break;
        const u32 h = (u32)strtoul(e + 1, &e, 10);
        if (w && h) eng_dofc_add(RSX_LOCATION_LOCAL, (u32)a, w, h, "PS3RECOMP_DOF_RES_TARGETS");
        t = e;
    }
}
/* eng_glow_keep: a depth-of-field target is never kept while the setting is on */
static int eng_dofc_keep_off(u32 offset, u32 w, u32 h)
{
    if (!__atomic_load_n(&s_dofc_n, __ATOMIC_RELAXED) || !eng_dofc_size(w, h)) return 0;
    return eng_dofres_on() > 0 && eng_dofc_find(~0u, offset, w, h) >= 0;
}

static int s_st_on;            /* (#194) rsx_steps.inc: an image for each step of a small target */
static u64 s_st_read;           /* ... the targets read since they were last drawn into, one bit a target */
static void st_drop(u32 slot);
static void st_write(u32 slot, int whole);
#ifdef ST_STALE_TEST
static u32 st_stale_read(u32 handle, int small);
#define ST_ON 1
#else
#define ST_ON s_st_on
#endif

/* The colour target for this (location, offset), created or reallocated when
 * the size or format moved. Returns a slot index, or ENG_INVALID.
 * rsx_live_draw.c's surface_get (2605-2690). force_kq: the effects scale
 * (PS3RECOMP_FX_RES) to use, or 0 for this target's own. force_keep: (fx12)
 * PS3RECOMP_FX_GLOW's keep to use, or -1 for this target's own. */
#define ENG_SOFT_OFF 0xF0000000u   /* (post) the soft layer's targets live at addresses no guest target has */
static u32 eng_surface_get_kq(u32 location, u32 offset, u32 want_w, u32 want_h,
                              rsx_be_format want_fmt, u32 force_kq, int force_keep)
{
    if (!want_w) want_w = g.width;
    if (!want_h) want_h = g.height;
    const u32 want_kq = force_kq ? force_kq : eng_fxres_kq(location, offset, want_w, want_h);
    /* (fx12) a target the effects scale enlarges is never kept */
    const u32 want_keep = force_keep >= 0 ? (u32)force_keep
                        : want_kq == 4u ? eng_glow_keep(offset, want_w, want_h) : 0u;
    u32 reuse = ENG_INVALID;

    /* (rsx5) PS3RECOMP_ENG_SURF_MEMO (default 1; 0 = the scan only): the four
     * targets found last are tried first. A live (address, size, format) has
     * exactly one target (only the creation below adds one, after the scan
     * found none), so a hit is the entry the scan would return; a changed
     * effects scale goes the whole way. The scan touched every target's entry
     * per bind, ~0.8% of the RSX thread in the city. */
    static int memo_on = -1;
    static u32 memo[4], memo_i;
    if (__builtin_expect(memo_on < 0, 0)) { const char* e = getenv("PS3RECOMP_ENG_SURF_MEMO"); memo_on = !(e && *e == '0'); }
    if (memo_on)
        for (u32 k = 0; k < 4u; k++) {
            const u32 i = memo[k];
            if (i < g.n_surfaces && g.surfaces[i].handle && g.surfaces[i].location == location &&
                g.surfaces[i].offset == offset && g.surfaces[i].w == want_w &&
                g.surfaces[i].h == want_h && g.surfaces[i].fmt == want_fmt &&
                (g.surfaces[i].kq ? g.surfaces[i].kq : 4u) == want_kq && g.surfaces[i].keep == want_keep) {
                g.surfaces[i].stamp = ++s_surf_clock;
                dl_note_bump(i);
                return i;
            }
        }

    /* One target per (address, size, format). Reallocating the address's
     * target whenever a pass declared a different clip (a 1280x180 strip, a
     * 256x256 tile over a 1280x720 G-buffer) threw away contents a later pass
     * samples; inFamous lit an empty G-buffer and presented black. */
    for (u32 i = 0; i < g.n_surfaces; i++)
        if (g.surfaces[i].handle && g.surfaces[i].location == location &&
            g.surfaces[i].offset == offset && g.surfaces[i].w == want_w &&
            g.surfaces[i].h == want_h && g.surfaces[i].fmt == want_fmt) {
            if ((g.surfaces[i].kq ? g.surfaces[i].kq : 4u) != want_kq ||
                g.surfaces[i].keep != want_keep) { reuse = i; break; }   /* PS3RECOMP_FX_RES / (fx12) _FX_GLOW changed */
            g.surfaces[i].stamp = ++s_surf_clock;
            dl_note_bump(i);
            if (memo_on) memo[memo_i++ & 3u] = i;
            return i;
        }

    /* Never create a target because one malformed command decoded a guest
     * pointer as clip dimensions: fall back to the newest at this address. */
    if (want_w > ENG_MAX_SURFACE_DIM || want_h > ENG_MAX_SURFACE_DIM) {
        u32 best = ENG_INVALID;
        for (u32 i = 0; i < g.n_surfaces; i++)
            if (g.surfaces[i].handle && g.surfaces[i].location == location &&
                g.surfaces[i].offset == offset &&
                (best == ENG_INVALID || g.surfaces[i].stamp > g.surfaces[best].stamp)) best = i;
        static u32 logs = 0;
        if (__atomic_fetch_add(&logs, 1, __ATOMIC_RELAXED) < 8)
            fprintf(stderr, "[rsx engine] rejected implausible surface 0x%X %ux%u;"
                            " keeping the %s target\n", offset, want_w, want_h,
                    best != ENG_INVALID ? "existing" : "absent");
        return best;
    }
    /* A free slot, else the least recently bound target (or the one whose
     * effects scale changed: replaced in place). */
    u32 slot = reuse != ENG_INVALID ? reuse : g.n_surfaces;
    if (reuse == ENG_INVALID)
        for (u32 i = 0; i < g.n_surfaces; i++) if (!g.surfaces[i].handle) { slot = i; break; }
    if (slot >= ENG_MAX_SURFACES) {
        slot = 0;
        for (u32 i = 1; i < g.n_surfaces; i++)
            if (g.surfaces[i].stamp < g.surfaces[slot].stamp) slot = i;
        rsx_lim_event(RSX_LIM_SURFACES, 1, "render-target table full: the least recently bound target is replaced (its pixels are lost)");
    }

    u32 seed_row = 0;
    /* A scaled target (PS3RECOMP_FX_RES) starts cleared: the guest's bytes
     * are its own size. */
    const void* seed = want_kq > 4u || offset >= ENG_SOFT_OFF ? NULL
                     : eng_surface_seed(location, offset, want_w, want_h, want_fmt, &seed_row);
    /* (fx12) PS3RECOMP_FX_GLOW: a kept target at its own size (want_kq is 4) */
    const u32 handle = (want_keep && g.be->color_target_create_guest)
        ? pcd_be()->color_target_create_guest(g.be->user, want_fmt, want_w, want_h, seed, seed_row)
        : pcd_be()->color_target_create(g.be->user, want_fmt,
                                    eng_fxres_px(want_w, want_kq), eng_fxres_px(want_h, want_kq),
                                    seed, seed_row);
    if (!handle) {
        s_dl_surf_fail = 1;   /* (rnd1) the next lookup tries again: not one to reuse */
        return reuse != ENG_INVALID ? reuse : ENG_INVALID;   /* the old size rather than nothing */
    }

    eng_surface* s = &g.surfaces[slot];
    if (s_st_on) st_drop(slot);          /* (#194) */
    if (s->handle) pcd_be()->color_target_release(g.be->user, s->handle);
    s_surf_gen++;                            /* eng_surface_maybe's filter */
    s->location = location; s->offset = offset;
    s->w = want_w; s->h = want_h; s->fmt = want_fmt;
    s->kq = (u8)want_kq;
    s->keep = (u8)want_keep;
    s->handle = handle;
    s->stamp = ++s_surf_clock;
    dl_note_bump(slot);
    s->wb_stamp = 0;
    if (slot == g.n_surfaces) g.n_surfaces++;
    { static u32 logs = 0, cap = 0;
      if (!cap) cap = getenv("PS3RECOMP_ENG_TEXLOG") ? 256u : 16u;   /* TEXLOG: the whole set */
      static u32 glogs = 0;
      if (want_keep) {
          if (__atomic_fetch_add(&glogs, 1, __ATOMIC_RELAXED) < 32)
              fprintf(stderr, "[glow] target %u:0x%08X %ux%u kept at the guest's size -> h%u\n",
                      location, offset, want_w, want_h, handle);
      } else if (want_kq > 4u || reuse != ENG_INVALID)
        fprintf(stderr, "[fxres] target %u:0x%08X %ux%u drawn at %ux%u -> h%u\n", location, offset,
                want_w, want_h, eng_fxres_px(want_w, want_kq), eng_fxres_px(want_h, want_kq), handle);
      else if (__atomic_fetch_add(&logs, 1, __ATOMIC_RELAXED) < cap)
        fprintf(stderr, "[rsx engine] surface %u:0x%08X %ux%u fmt %d%s -> h%u\n",
                location, offset, want_w, want_h, (int)want_fmt,
                seed ? " (seeded from guest memory)" : "", handle); }
    if (memo_on) memo[memo_i++ & 3u] = slot;
    return slot;
}
static u32 eng_surface_get(u32 location, u32 offset, u32 want_w, u32 want_h,
                          rsx_be_format want_fmt)
{
    return eng_surface_get_kq(location, offset, want_w, want_h, want_fmt, 0, -1);
}

/* The colour targets SET_SURFACE_COLOR_TARGET names, as slots into
 * g.surfaces, with A first. One for an ordinary draw; an MRT set adds B, C
 * and D, each created at target A's size and format, which is the rule the
 * vtable path's target_for binds by. Resolution stops at the first member
 * that cannot be created, as that path stops at the first gap. Returns how
 * many were resolved, or 0. */
/* (post) rsx_post.inc: the draws into the effects target at (its registers') zeta fzoff go into the soft layer's
 * target instead, with its own depth; the pictures a merged pass no longer makes, one bit a target */
static struct { int on; u32 loc, off, zoff, fzloc, fzoff, kq; } s_prt;
static u64 s_po_gone;
static int s_post_on;
static void po_gone_read(u32 slot);
_Static_assert(ENG_MAX_SURFACES <= 64, "s_po_gone has one bit a target");
static u32 eng_current_target_set(u32 slots[RSX_BE_MAX_COLOR_TARGETS])
{
    rsx_dsp_surface sf;
    rsx_dsp_get_surface(&g.rsx, &sf);
    /* SET_SURFACE_COLOR_TARGET 2 selects B alone; every other value starts at
     * A, and the MRT selectors add B, C and D on top of it. */
    const u32 sel = (sf.color_target == CELL_GCM_SURFACE_TARGET_1) ? 1u : 0u;
    const rsx_be_format fmt = eng_surface_format(sf.color_format);
    if (__builtin_expect(s_prt.on, 0)) {   /* (post) */
        slots[0] = eng_surface_get_kq(s_prt.loc, s_prt.off, sf.clip_w, sf.clip_h, fmt, s_prt.kq, 0);
        return slots[0] != ENG_INVALID;
    }
    eng_shres_detect(&sf, sel);   /* [shadow] a depth-only square pass: a shadow map (PS3RECOMP_SHADOW_RES) */
    const u32 first = eng_surface_get(sf.color_location[sel], sf.color_offset[sel],
                                      sf.clip_w, sf.clip_h, fmt);
    if (first == ENG_INVALID) return 0;
    slots[0] = first;
    u32 n = 1;

    static const u32 mrt_from[3] = {
        CELL_GCM_SURFACE_TARGET_MRT1, CELL_GCM_SURFACE_TARGET_MRT2,
        CELL_GCM_SURFACE_TARGET_MRT3
    };
    for (u32 i = 0; i < 3; i++) {
        if (sf.color_target < mrt_from[i]) break;
        /* Every member at A's effects scale (PS3RECOMP_FX_RES): attachments of
         * one pass share one size. */
        const u32 slot = eng_surface_get_kq(sf.color_location[i + 1],
                                            sf.color_offset[i + 1],
                                            sf.clip_w, sf.clip_h, fmt,
                                            g.surfaces[first].kq ? g.surfaces[first].kq : 4u,
                                            (int)g.surfaces[first].keep);
        if (slot == ENG_INVALID) break;
        /* A set naming one buffer twice would attach the same target twice,
         * which no host API allows. */
        int seen = 0;
        for (u32 k = 0; k < n; k++) if (slots[k] == slot) seen = 1;
        if (seen) break;
        slots[n++] = slot;
    }
    return n;
}

static u32 eng_current_surface(void)
{
    u32 slots[RSX_BE_MAX_COLOR_TARGETS];
    return eng_current_target_set(slots) ? slots[0] : ENG_INVALID;
}

/* ---- per-zeta depth ------------------------------------------------------ */

/* (native/shadow, 2026-12-10) [shcache] the far sun-shadow cascade's map kept between frames (PS3_PC_SHADOW_CACHE,
 * engine/libs/game/inf2_shadowcache.c). The game draws its cascades one after the other into one zeta and every
 * reader gets a sampleable copy of it (eng_zdepth_snapshot*: a new texture each time). The game side leaves a marker
 * word in the far cascade's pass (cellGcmSys.c hands it here in stream order):
 *   SAVE (a drawn frame): "armed" -- every copy of that zeta made before its next depth clear is kept (pinned) and
 *        no longer released by the engine; the copies of the last drawn frame are let go when the first new one is
 *        kept.
 *   RESTORE (a reused frame, nothing drawn into the pass): every read of that zeta until its next clear or depth
 *        write gets the kept copy of the same kind and size.
 * g_shc_*: what happened, read by the game side (a lost or unserved map stops reuse). */
volatile u32 g_shc_saves, g_shc_pins, g_shc_save_miss, g_shc_restores, g_shc_restore_hits, g_shc_restore_miss, g_shc_broken,
    g_shc_composites;
enum { SHC_FULL, SHC_RGBA, SHC_CROPZ, SHC_CROPRGBA };
#define SHC_PINS 8u
static struct {
    int arm, ovr;                 /* zdepth slot armed (SAVE) / served from the pins (RESTORE); -1 none */
    int armed_pinned;             /* the armed pass kept at least one copy */
    struct { u32 kind, w, h, tex; } pin[SHC_PINS];
    u32 npin;
    int log;                      /* PS3_PC_SHADOW_CACHE_LOG >= 2: the first frames' events */
    u32 ev_left;
} s_shc = { -1, -1, 0, { { 0, 0, 0, 0 } }, 0, -1, 0 };
static u32 s_shc_nserve;   /* reads served since the last RESTORE marker */
#include "rsx_shadow_cache.inc"   /* (pc/gpu) PS3_PC_SHADOW: the middle and the far map kept (libs/game/pc_shadow.c) */
static int eng_shc_pinned(u32 tex)
{
    if (tex && psm_pinned(tex)) return 1;
    if (!tex || !s_shc.npin) return 0;
    for (u32 i = 0; i < s_shc.npin; i++) if (s_shc.pin[i].tex == tex) return 1;
    return 0;
}
static void eng_shc_ev(const char* what, int slot, u32 a, u32 b)
{
    if (s_shc.log < 0) { const char* e = getenv("PS3_PC_SHADOW_CACHE_LOG"); s_shc.log = e && *e ? atoi(e) : 1; s_shc.ev_left = 400; }
    if (s_shc.log < 2 || !s_shc.ev_left) return;
    s_shc.ev_left--;
    fprintf(stderr, "[shcache-ev] f%u %s slot %d (zeta %08X) %u %u\n", g.frames, what, slot,
            slot >= 0 && (u32)slot < g.n_zdepths ? g.zdepths[slot].offset : 0u, a, b);
}
/* the last drawn frame's copies go (a field of the zdepth table still naming one is cleared first: the engine
 * would release it again later) */
static void eng_shc_unpin_all(void)
{
    for (u32 i = 0; i < s_shc.npin; i++) {
        const u32 t = s_shc.pin[i].tex;
        for (u32 k = 0; k < g.n_zdepths; k++) {
            eng_zdepth* z = &g.zdepths[k];
            if (z->snapshot == t) { z->snapshot = 0; z->snapshot_valid = 0; }
            if (z->snapshot_rgba == t) { z->snapshot_rgba = 0; z->snapshot_rgba_valid = 0; }
            if (z->crop_rgba == t) { z->crop_rgba = 0; z->crop_valid = 0; }
            if (z->crop_z == t) { z->crop_z = 0; z->crop_z_valid = 0; }
        }
        if (t && g.be->texture_release) pcd_be()->texture_release(g.be->user, t);
    }
    s_shc.npin = 0;
}
/* a copy just made of slot: kept when the slot is armed */
static void eng_shc_made(u32 slot, u32 kind, u32 w, u32 h, u32 tex)
{
    if ((int)slot != s_shc.arm || !tex) return;
    if (!s_shc.armed_pinned) { eng_shc_unpin_all(); s_shc.armed_pinned = 1; }
    for (u32 i = 0; i < s_shc.npin; i++)
        if (s_shc.pin[i].kind == kind && s_shc.pin[i].w == w && s_shc.pin[i].h == h) {
            /* a later copy of the same kind (more casters drawn since): it replaces the earlier one */
            const u32 old = s_shc.pin[i].tex;
            s_shc.pin[i].tex = tex;
            if (old && old != tex) {
                for (u32 k = 0; k < g.n_zdepths; k++) {
                    eng_zdepth* z = &g.zdepths[k];
                    if (z->snapshot == old) { z->snapshot = 0; z->snapshot_valid = 0; }
                    if (z->snapshot_rgba == old) { z->snapshot_rgba = 0; z->snapshot_rgba_valid = 0; }
                    if (z->crop_rgba == old) { z->crop_rgba = 0; z->crop_valid = 0; }
                    if (z->crop_z == old) { z->crop_z = 0; z->crop_z_valid = 0; }
                }
                if (g.be->texture_release) pcd_be()->texture_release(g.be->user, old);
            }
            eng_shc_ev("pin again", (int)slot, kind, tex);
            return;
        }
    if (s_shc.npin < SHC_PINS) {
        s_shc.pin[s_shc.npin].kind = kind; s_shc.pin[s_shc.npin].w = w; s_shc.pin[s_shc.npin].h = h;
        s_shc.pin[s_shc.npin].tex = tex; s_shc.npin++;
        __atomic_add_fetch(&g_shc_pins, 1u, __ATOMIC_RELAXED);
        eng_shc_ev("pin", (int)slot, kind, w);
    }
}
/* a read of slot while it is served: the kept copy, or 0 (then the normal path) */
static u32 eng_shc_serve(u32 slot, u32 kind, u32 w, u32 h)
{
    if ((int)slot != s_shc.ovr) return 0;
    for (u32 i = 0; i < s_shc.npin; i++)
        if (s_shc.pin[i].kind == kind && s_shc.pin[i].w == w && s_shc.pin[i].h == h) {
            __atomic_add_fetch(&g_shc_restore_hits, 1u, __ATOMIC_RELAXED);
            s_shc_nserve++;
            eng_shc_ev("serve", (int)slot, kind, w);
            return s_shc.pin[i].tex;
        }
    __atomic_add_fetch(&g_shc_restore_miss, 1u, __ATOMIC_RELAXED);
    eng_shc_ev("serve MISS", (int)slot, kind, w);
    return 0;
}
/* slot cleared (depth) or written: the pass's content is no longer the cached one */
static void eng_shc_slot_cleared(u32 slot)
{
    if (__builtin_expect(s_shc.arm < 0 && s_shc.ovr < 0, 1)) return;
    if ((int)slot == s_shc.ovr) { s_shc.ovr = -1; eng_shc_ev("clear ends serve", (int)slot, 0, 0); }
    if ((int)slot == s_shc.arm) {
        if (!s_shc.armed_pinned) __atomic_add_fetch(&g_shc_save_miss, 1u, __ATOMIC_RELAXED);
        eng_shc_ev(s_shc.armed_pinned ? "clear ends keep" : "clear ends keep, NOTHING KEPT", (int)slot, 0, 0);
        s_shc.arm = -1;
    }
}
static u64 eng_current_fp_structural(void);   /* defined with the program memo */
static u32 s_shc_nbroke_log;
static void eng_shc_broke(u32 slot, int path)
{
    s_shc.ovr = -1;
    __atomic_add_fetch(&g_shc_broken, 1u, __ATOMIC_RELAXED);
    if (s_shc_nbroke_log < 40u) {
        s_shc_nbroke_log++;
        rsx_dsp_surface sf; rsx_dsp_viewport vp;
        rsx_dsp_get_surface(&g.rsx, &sf); rsx_dsp_get_viewport(&g.rsx, &vp);
        fprintf(stderr, "[shcache] a depth draw into the served map (path %d): frame %u, %u reads served before it, surface %ux%u"
                " colour %08X target %u, viewport %u,%u %ux%u, fp %016llX%c", path, g.frames, s_shc_nserve, sf.clip_w, sf.clip_h,
                sf.color_offset[0], sf.color_target, vp.x, vp.y, vp.w, vp.h, (unsigned long long)eng_current_fp_structural(), 10);
    }
}
/* a reused frame still draws casters into the far cascade's pass (seen: one or two engine-path draws of program
 * 3CC5C43D3406DE8F every ~120 frames, before the pass is read): the kept map is copied back into the depth target
 * first, so the draw lands on it and every later read copies the real target (kept map + these casters). Called
 * before the draw is recorded. */
static void eng_shc_composite(u32 slot, int path)
{
    u32 t = 0, kind = 99;
    for (u32 i = 0; i < s_shc.npin; i++)   /* the whole-buffer copy first, else a top-left crop */
        if (s_shc.pin[i].kind == SHC_FULL || (s_shc.pin[i].kind == SHC_CROPZ && kind != SHC_FULL)) { t = s_shc.pin[i].tex; kind = s_shc.pin[i].kind; }
    eng_zdepth* z = &g.zdepths[slot];
    if (!t || !g.be->depth_restore || pcd_be()->depth_restore(g.be->user, z->handle, t) != 0) { eng_shc_broke(slot, path); return; }
    s_shc.ovr = -1;
    z->had_write = 1; z->cleared = 1;
    z->snapshot_valid = 0; z->crop_z_valid = 0; z->snapshot_rgba_valid = 0; z->crop_valid = 0;
    __atomic_add_fetch(&g_shc_composites, 1u, __ATOMIC_RELAXED);
    eng_shc_ev("kept map put back under a draw", (int)slot, (u32)path, kind);
}
static inline void eng_shc_slot_written(u32 slot, int path)
{
    if (__builtin_expect((int)slot != s_shc.ovr, 1)) return;
    eng_shc_composite(slot, path);
}
/* the marker (cellGcmSys.c, stream order): 1 = SAVE, 2 = RESTORE; the pass's zeta is the bound surface's */
void rsx_draw_engine_shcache_marker(u32 kind)
{
    if (!g.ready) return;
    if (s_shc.log < 0) eng_shc_ev("", -1, 0, 0);
    rsx_dsp_surface sf;
    rsx_dsp_get_surface(&g.rsx, &sf);
    int slot = -1;
    for (u32 i = 0; i < g.n_zdepths; i++)
        if (g.zdepths[i].handle && g.zdepths[i].location == sf.zeta_location && g.zdepths[i].offset == sf.zeta_offset) { slot = (int)i; break; }
    if (kind == 1u) {
        __atomic_add_fetch(&g_shc_saves, 1u, __ATOMIC_RELAXED);
        if (slot < 0) { __atomic_add_fetch(&g_shc_save_miss, 1u, __ATOMIC_RELAXED); eng_shc_ev("keep: NO ZETA", -1, sf.zeta_offset, 0); return; }
        if (s_shc.arm >= 0 && !s_shc.armed_pinned) __atomic_add_fetch(&g_shc_save_miss, 1u, __ATOMIC_RELAXED);
        s_shc.arm = slot; s_shc.armed_pinned = 0; s_shc.ovr = -1;
        eng_shc_ev("keep", slot, sf.clip_w, sf.clip_h);
    } else {
        __atomic_add_fetch(&g_shc_restores, 1u, __ATOMIC_RELAXED);
        if (slot < 0 || !s_shc.npin) {
            __atomic_add_fetch(&g_shc_restore_miss, 1u, __ATOMIC_RELAXED);
            eng_shc_ev("serve: NOTHING KEPT / NO ZETA", slot, sf.zeta_offset, s_shc.npin);
            return;
        }
        if (s_shc.arm == slot && !s_shc.armed_pinned) __atomic_add_fetch(&g_shc_save_miss, 1u, __ATOMIC_RELAXED);
        s_shc.arm = -1;
        s_shc.ovr = slot; s_shc_nserve = 0;
        eng_shc_ev("serve from here", slot, sf.clip_w, s_shc.npin);
    }
}

/* One depth target per guest zeta address. Sharing a single resource across a
 * title's shadow, scene and post passes cross-contaminates later depth tests;
 * upstream's ef3271b records that as "the black player-character mass". */
static u32 eng_zdepth_get(u32 location, u32 offset, u32 rt_w, u32 rt_h)
{
    /* The attachment must cover the whole canvas: an early pass declaring a
     * smaller clip than the live viewport otherwise gets a target the host
     * API rejects when a later, larger pass binds it. */
    u32 want_w = rt_w > g.width ? rt_w : g.width;
    u32 want_h = rt_h > g.height ? rt_h : g.height;
    if (offset >= ENG_SOFT_OFF) { want_w = rt_w; want_h = rt_h; }   /* (post) only ever used at its own size */
    if (want_w > ENG_MAX_SURFACE_DIM || want_h > ENG_MAX_SURFACE_DIM)
        return ENG_INVALID;

    u32 slot = ENG_MAX_ZDEPTHS;
    for (u32 i = 0; i < g.n_zdepths; i++) {
        eng_zdepth* z = &g.zdepths[i];
        if (z->location == location && z->offset == offset) {
            z->square = rt_w == rt_h && rt_w >= 512u;
            if (z->w >= want_w && z->h >= want_h) return i;
            slot = i;
            if (want_w < z->w) want_w = z->w;
            if (want_h < z->h) want_h = z->h;
            break;
        }
    }
    int zevict = 0;
    if (slot == ENG_MAX_ZDEPTHS) {
        if (g.n_zdepths >= ENG_MAX_ZDEPTHS) {
            /* (rsx5) PS3RECOMP_ENG_ZDEPTH_EVICT (default 1; 0 = as before): the
             * table never let a buffer go, so after 64 distinct depth addresses
             * in a session every new one drew with the shared scratch depth for
             * good. Now the least recently written one makes room. */
            static int ev = -1;
            if (ev < 0) { const char* e = getenv("PS3RECOMP_ENG_ZDEPTH_EVICT"); ev = !(e && *e == '0'); }
            if (!ev) {
                rsx_lim_event(RSX_LIM_ZDEPTHS, 0, "depth-target table full: drawn with the scratch depth");
                return ENG_INVALID;
            }
            slot = 0;
            for (u32 i = 1; i < g.n_zdepths; i++)
                if (g.zdepths[i].stamp < g.zdepths[slot].stamp) slot = i;
            zevict = 1;
            rsx_lim_event(RSX_LIM_ZDEPTHS, 1, "depth-target table full: the least recently written one is replaced");
        } else slot = g.n_zdepths;
    }

    const u32 handle = pcd_be()->depth_target_create(g.be->user, want_w, want_h);
    if (!handle) {
        s_dl_surf_fail = 1;   /* (rnd1) the next lookup tries again: not one to reuse */
        return (!zevict && slot < g.n_zdepths && g.zdepths[slot].handle) ? slot : ENG_INVALID;
    }

    eng_zdepth* z = &g.zdepths[slot];
    if ((int)slot == s_shc.arm) s_shc.arm = -1;   /* [shcache] the slot is another buffer now */
    if ((int)slot == s_shc.ovr) s_shc.ovr = -1;
    if ((int)slot == s_psm.slot) psm_end();
    if (z->handle) pcd_be()->depth_target_release(g.be->user, z->handle);
    if (z->snapshot && g.be->texture_release && !eng_shc_pinned(z->snapshot)) pcd_be()->texture_release(g.be->user, z->snapshot);
    if (z->snapshot_rgba && g.be->texture_release && !eng_shc_pinned(z->snapshot_rgba)) pcd_be()->texture_release(g.be->user, z->snapshot_rgba);
    z->snapshot_rgba = 0;
    if (z->crop_rgba && g.be->texture_release && !eng_shc_pinned(z->crop_rgba)) pcd_be()->texture_release(g.be->user, z->crop_rgba);
    z->crop_rgba = 0; z->crop_w = z->crop_h = 0;
    if (z->crop_z && g.be->texture_release && !eng_shc_pinned(z->crop_z)) pcd_be()->texture_release(g.be->user, z->crop_z);
    z->crop_z = 0; z->crop_z_w = z->crop_z_h = 0; z->crop_z_valid = 0;
    z->location = location; z->offset = offset; z->square = rt_w == rt_h && rt_w >= 512u;
    z->w = want_w; z->h = want_h;
    z->handle = handle;
    s_dl_zgen++;   /* (rnd1) PS3RECOMP_ENG_DELTA: the depth table changed */
    z->snapshot = 0;
    z->cleared = 0;
    z->had_write = 0;
    z->snapshot_valid = 0;
    z->snapshot_rgba_valid = 0; z->crop_valid = 0;
    z->stamp = ++s_surf_clock;
    z->wb_stamp = 0;
    if (slot == g.n_zdepths) g.n_zdepths++;
    return slot;
}

static u64 eng_current_fp_structural(void);   /* defined with the program memo */

/* PS3RECOMP_ENG_RESOLVE_LOG=1: which programs make the engine resolve depth
 * into a sampleable copy. Every resolve ends the render pass it lands in (the
 * attachments are stored and reloaded around a full-screen decode), so a
 * stream that alternates depth writers and depth readers pays one per reader.
 * Counts (reader FP, last writer FP) pairs and prints the top ones every 4096
 * resolves. */
static void eng_resolve_note(const eng_zdepth* z, int rgba)
{
    static int on = -1;
    if (on < 0) on = getenv("PS3RECOMP_ENG_RESOLVE_LOG") ? 1 : 0;
    if (!on) return;
    enum { N = 64 };
    static struct { u64 reader, writer; u32 n; int rgba; } t[N];
    static u32 used, total;
    const u64 reader = eng_current_fp_structural();
    u32 k = 0;
    while (k < used && !(t[k].reader == reader && t[k].writer == z->writer_fp && t[k].rgba == rgba)) k++;
    if (k == used && used < N) { t[k].reader = reader; t[k].writer = z->writer_fp; t[k].rgba = rgba; t[k].n = 0; used++; }
    if (k < used) t[k].n++;
    if (++total % 4096) return;
    fprintf(stderr, "[resolve] %u depth resolves so far; top (reader fp <- last writer fp):\n", total);
    for (int r = 0; r < 8; r++) {
        int best = -1;
        for (u32 j = 0; j < used; j++) if (t[j].n && (best < 0 || t[j].n > t[best].n)) best = (int)j;
        if (best < 0) break;
        fprintf(stderr, "[resolve]   %6u  %s reader %016llX <- writer %016llX\n", t[best].n,
                t[best].rgba ? "rgba8" : "depth", (unsigned long long)t[best].reader,
                (unsigned long long)t[best].writer);
        t[best].n = 0;
    }
    for (u32 j = 0; j < used; j++) t[j].n = 0;
}

/* A depth target read back as a texture, but only once the pass has executed
 * a depth-WRITING draw: a write-enable bit alone does not prove the pass
 * produced a usable depth map, and a clear-only zeta falls through to guest
 * memory instead (rsx_live_draw.c:6016-6018, 6265-6269). */
static u64 s_sst_zsnap;   /* (sortstat) depth slots read as textures since the last draw (rsx_draw_sortstat.inc) */
static u32 eng_zdepth_snapshot(u32 slot)
{
    s_sst_zsnap |= 1ull << (slot & 63u);
    if (__builtin_expect(s_shc.ovr >= 0, 0)) { const u32 t = eng_shc_serve(slot, SHC_FULL, 0, 0); if (t) return t; }   /* [shcache] */
    if (__builtin_expect((int)slot == s_psm.slot, 0)) { const u32 t = psm_read(slot, SHC_FULL, 0, 0); if (t) return t; }
    eng_zdepth* z = &g.zdepths[slot];
    if (!z->handle || !z->had_write) return 0;
    if (z->snapshot_valid && z->snapshot) return z->snapshot;
    if (!g.be->depth_snapshot) return 0;
    eng_resolve_note(z, 0);
    const u32 tex = pcd_be()->depth_snapshot(g.be->user, z->handle, z->w, z->h);
    if (!tex) return 0;
    /* The stale copy goes: every depth write invalidates the snapshot, and the
     * sun-shadow cascades read their map after each write, so without this
     * every frame leaked a few copies until the backend's object table filled
     * and new textures sampled black. The backend keeps a released object
     * alive until no recorded draw can still name it. */
    if (z->snapshot && z->snapshot != tex && g.be->texture_release && !eng_shc_pinned(z->snapshot))
        pcd_be()->texture_release(g.be->user, z->snapshot);
    z->snapshot = tex;
    z->snapshot_valid = 1;
    if (__builtin_expect(s_shc.arm >= 0, 0)) eng_shc_made(slot, SHC_FULL, 0, 0, tex);   /* [shcache] */
    if (__builtin_expect((int)slot == s_psm.slot, 0)) psm_made(SHC_FULL, 0, 0, tex);
    return tex;
}

static u32 eng_zdepth_snapshot_rgba8(u32 slot)
{
    s_sst_zsnap |= 1ull << (slot & 63u);
    if (__builtin_expect(s_shc.ovr >= 0, 0)) { const u32 t = eng_shc_serve(slot, SHC_RGBA, 0, 0); if (t) return t; }   /* [shcache] */
    if (__builtin_expect((int)slot == s_psm.slot, 0)) { const u32 t = psm_read(slot, SHC_RGBA, 0, 0); if (t) return t; }
    eng_zdepth* z = &g.zdepths[slot];
    if (!z->handle || !z->had_write) return 0;
    if (z->snapshot_rgba_valid && z->snapshot_rgba) return z->snapshot_rgba;
    if (!g.be->depth_snapshot_rgba8) return 0;
    eng_resolve_note(z, 1);
    const u32 tex = pcd_be()->depth_snapshot_rgba8(g.be->user, z->handle, z->w, z->h);
    if (!tex) return 0;
    if (z->snapshot_rgba && z->snapshot_rgba != tex && g.be->texture_release && !eng_shc_pinned(z->snapshot_rgba))
        pcd_be()->texture_release(g.be->user, z->snapshot_rgba);   /* as above */
    z->snapshot_rgba = tex;
    z->snapshot_rgba_valid = 1;
    if (__builtin_expect(s_shc.arm >= 0, 0)) eng_shc_made(slot, SHC_RGBA, 0, 0, tex);   /* [shcache] */
    if (__builtin_expect((int)slot == s_psm.slot, 0)) psm_made(SHC_RGBA, 0, 0, tex);
    return tex;
}

/* The colour-format copy for a texture of w x h at the depth buffer's
 * address. A smaller texture over a bigger buffer is its top-left corner at
 * the buffer's pitch, not the whole buffer scaled down: inFAMOUS 2 keeps a
 * 1280x720 depth at 0x0F770000 and uses 512x288 of it for the menu's half-
 * resolution particle depth and 256x256 for the water reflection; read whole,
 * the particle test saw a 2.5x-shrunk depth (a Cole-shaped hole in the
 * debris). PS3RECOMP_ENG_DEPTH_CROP=0: always the whole buffer (old). */
static u32 eng_zdepth_snapshot_rgba8_sized(u32 slot, u32 w, u32 h)
{
    s_sst_zsnap |= 1ull << (slot & 63u);
    static int on = -1; if (on < 0) { const char* e = getenv("PS3RECOMP_ENG_DEPTH_CROP"); on = e ? atoi(e) : 1; }
    eng_zdepth* z = &g.zdepths[slot];
    if (z->kq > 4u) { w = eng_fxres_px(w, z->kq); h = eng_fxres_px(h, z->kq); }   /* PS3RECOMP_FX_RES */
    if (!on || !w || !h || (w >= z->w && h >= z->h)) return eng_zdepth_snapshot_rgba8(slot);
    if (w > z->w) w = z->w;
    if (h > z->h) h = z->h;
    if (__builtin_expect(s_shc.ovr >= 0, 0)) { const u32 t = eng_shc_serve(slot, SHC_CROPRGBA, w, h); if (t) return t; }   /* [shcache] */
    if (__builtin_expect((int)slot == s_psm.slot, 0)) { const u32 t = psm_read(slot, SHC_CROPRGBA, w, h); if (t) return t; }
    if (!z->handle || !z->had_write || !g.be->depth_snapshot_rgba8) return 0;
    if (z->crop_valid && z->crop_rgba && z->crop_w == w && z->crop_h == h) return z->crop_rgba;
    eng_resolve_note(z, 1);
    const u32 tex = pcd_be()->depth_snapshot_rgba8(g.be->user, z->handle, w, h);
    if (!tex) return 0;
    if (z->crop_rgba && z->crop_rgba != tex && g.be->texture_release && !eng_shc_pinned(z->crop_rgba))
        pcd_be()->texture_release(g.be->user, z->crop_rgba);
    z->crop_rgba = tex; z->crop_w = w; z->crop_h = h; z->crop_valid = 1;
    if (__builtin_expect(s_shc.arm >= 0, 0)) eng_shc_made(slot, SHC_CROPRGBA, w, h, tex);   /* [shcache] */
    if (__builtin_expect((int)slot == s_psm.slot, 0)) psm_made(SHC_CROPRGBA, w, h, tex);
    return tex;
}

/* The sampleable (R32F) copy for a DEPTH-format texture of w x h over the
 * depth buffer: its top-left corner when the texture is smaller, as the
 * colour-format copy above. A depth buffer grows to the largest size any
 * surface at its address asked for, and inFAMOUS 2's sun-shadow zeta at
 * 0x0F2F0000 (1024x1024 cascades) lives in a 1280-wide buffer; sampled whole,
 * every shadow lookup landed 1.25x too far along x: the shadows of the
 * casters near the camera (Cole's own) fell outside the frame or onto the
 * wrong spot, each cascade mis-scaled differently (shadows doubled where two
 * cascades meet), and shadows of things never near the receiver showed up on
 * it. PS3RECOMP_ENG_ZTEX_CROP=0 (live) samples the whole buffer, as before. */
static int s_ztex_crop = -1;   /* PS3RECOMP_ENG_ZTEX_CROP (live); -1 not read yet */
static void eng_ztex_crop_set(int id, int v) { (void)id; __atomic_store_n(&s_ztex_crop, v != 0, __ATOMIC_RELAXED); }
static u32 eng_zdepth_snapshot_sized(u32 slot, u32 w, u32 h)
{
    s_sst_zsnap |= 1ull << (slot & 63u);
    if (__builtin_expect(__atomic_load_n(&s_ztex_crop, __ATOMIC_RELAXED) < 0, 0))
        ps3_toggle_watch(PS3T_ENG_ZTEX_CROP, eng_ztex_crop_set);
    eng_zdepth* z = &g.zdepths[slot];
    if (z->kq > 4u) { w = eng_fxres_px(w, z->kq); h = eng_fxres_px(h, z->kq); }   /* PS3RECOMP_FX_RES */
    if (!__atomic_load_n(&s_ztex_crop, __ATOMIC_RELAXED) || !w || !h || (w >= z->w && h >= z->h))
        return eng_zdepth_snapshot(slot);
    if (w > z->w) w = z->w;
    if (h > z->h) h = z->h;
    if (__builtin_expect(s_shc.ovr >= 0, 0)) { const u32 t = eng_shc_serve(slot, SHC_CROPZ, w, h); if (t) return t; }   /* [shcache] */
    if (__builtin_expect((int)slot == s_psm.slot, 0)) { const u32 t = psm_read(slot, SHC_CROPZ, w, h); if (t) return t; }
    if (!z->handle || !z->had_write || !g.be->depth_snapshot) return 0;
    if (z->crop_z_valid && z->crop_z && z->crop_z_w == w && z->crop_z_h == h) return z->crop_z;
    eng_resolve_note(z, 0);
    const u32 tex = pcd_be()->depth_snapshot(g.be->user, z->handle, w, h);
    if (!tex) return 0;
    if (z->crop_z && z->crop_z != tex && g.be->texture_release && !eng_shc_pinned(z->crop_z))
        pcd_be()->texture_release(g.be->user, z->crop_z);   /* as eng_zdepth_snapshot */
    z->crop_z = tex; z->crop_z_w = w; z->crop_z_h = h; z->crop_z_valid = 1;
    if (__builtin_expect(s_shc.arm >= 0, 0)) eng_shc_made(slot, SHC_CROPZ, w, h, tex);   /* [shcache] */
    if (__builtin_expect((int)slot == s_psm.slot, 0)) psm_made(SHC_CROPZ, w, h, tex);
    return tex;
}

/* ---- textures ------------------------------------------------------------ */

static rsx_be_format eng_texfmt(rsx_texfmt f)
{
    switch (f) {
    case RSX_TEXFMT_R8:              return RSX_BE_FMT_R8;
    case RSX_TEXFMT_R8G8:            return RSX_BE_FMT_R8G8;
    case RSX_TEXFMT_R8G8B8A8:        return RSX_BE_FMT_R8G8B8A8;
    case RSX_TEXFMT_BC1:             return RSX_BE_FMT_BC1;
    case RSX_TEXFMT_BC2:             return RSX_BE_FMT_BC2;
    case RSX_TEXFMT_BC3:             return RSX_BE_FMT_BC3;
    case RSX_TEXFMT_R16:             return RSX_BE_FMT_R16;
    case RSX_TEXFMT_R16G16:          return RSX_BE_FMT_R16G16;
    case RSX_TEXFMT_R16G16F:         return RSX_BE_FMT_R16G16F;
    case RSX_TEXFMT_R16G16B16A16F:   return RSX_BE_FMT_R16G16B16A16F;
    case RSX_TEXFMT_R32F:            return RSX_BE_FMT_R32F;
    case RSX_TEXFMT_R32G32B32A32F:   return RSX_BE_FMT_R32G32B32A32F;
    default:                         return RSX_BE_FMT_R8;
    }
}

/* How many guest bytes a texture occupies: the whole mip chain, times six for
 * a cube map. That is what the content hash has to cover, or a title
 * animating one face or one lower level keeps its stale upload. */
static u32 eng_texture_span(u32 fmt, u32 w, u32 h, u32 levels, u32 pitch, int cube)
{
    if (cube) return rsx_texture_cube_face_stride(fmt, w, h, levels, pitch) * 6u;
    rsx_tex_level lv[RSX_MAX_TEXTURE_LEVELS];
    const u32 n = rsx_texture_mip_chain(fmt, w, h, levels, pitch, lv);
    if (!n) return 0;
    return lv[n - 1].offset + lv[n - 1].tl.face_bytes;
}

/* A 3D texture: each level is `depth` slices (halving with the level), one
 * face_bytes each -- consecutive for a linear image, one Morton block for a
 * swizzled one. */
static u32 eng_texture_span_3d(u32 fmt, u32 w, u32 h, u32 depth, u32 levels, u32 pitch)
{
    rsx_tex_level lv[RSX_MAX_TEXTURE_LEVELS];
    const u32 n = rsx_texture_mip_chain(fmt, w, h, levels, pitch, lv);
    if (!n) return 0;
    u32 total = 0, d = depth ? depth : 1u;
    for (u32 m = 0; m < n; m++) { total += lv[m].tl.face_bytes * d; if (d > 1) d >>= 1; }
    return total;
}

/* Slice z of a swizzled 3D level, de-interleaved into row-major rows of
 * w * bpp bytes, so the 2D decode can convert it as a linear image. */
static void eng_deswizzle_3d_slice(u8* dst, const u8* src, u32 w, u32 h, u32 d, u32 z, u32 bpp)
{
    u32 lw = 0, lh = 0, ld = 0;
    while ((1u << lw) < w) lw++;
    while ((1u << lh) < h) lh++;
    while ((1u << ld) < d) ld++;
    for (u32 y = 0; y < h; y++)
        for (u32 x = 0; x < w; x++)
            memcpy(dst + ((size_t)y * w + x) * bpp,
                   src + (size_t)rsx_swizzle_offset_3d(x, y, z, lw, lh, ld) * bpp, bpp);
}

/* One hash per cached texture per presented frame. Word-at-a-time FNV over
 * the whole span is deliberately cheap: this is a mutation detector, not a
 * content id (rsx_live_draw.c:2002-2026). */
static u64 eng_texture_content_hash(u32 location, u32 offset, u32 span,
                                    int* readable)
{
    const u8* src = span ? eng_guest_ptr(NULL, location, offset, span) : NULL;
    if (!src) { *readable = 0; return 0; }
    /* Eight independent FNV-style lanes: one serial multiply chain capped the
     * hash at ~2 bytes/cycle, and every texture in use is hashed each frame.
     * Four lanes ran 21 GB/s on an M1 Pro, eight 36 GB/s -- about what one
     * core can read (T-0016). The value is only ever compared with another
     * hash from this run. */
    u64 h[8];
    for (int k = 0; k < 8; k++)
        h[k] = 1469598103934665603ull ^ (0x9E3779B97F4A7C15ull * (u64)(k + 1));
    u32 i = 0;
    for (; i + 64 <= span; i += 64) {
        u64 w[8];
        memcpy(w, src + i, sizeof w);
        for (int k = 0; k < 8; k++) h[k] = (h[k] ^ w[k]) * 1099511628211ull;
    }
    u64 hash = 0;
    for (int k = 0; k < 8; k++) hash ^= h[k] * (u64)(2 * k + 1);
    for (; i < span; i++) { hash ^= src[i]; hash *= 1099511628211ull; }
    *readable = 1;
    return hash;
}

/* A cheap per-frame change check: 64 bytes out of every 2 KB plus the last
 * 64. A rewrite of the whole texture (a video frame, a UI redraw, a streamed
 * replacement) changes it at once; a small partial write is caught by the
 * full hash, which each texture still gets every eighth frame. */
static u64 eng_texture_sparse_hash(u32 location, u32 offset, u32 span, int* readable)
{
    const u8* src = span ? eng_guest_ptr(NULL, location, offset, span) : NULL;
    if (!src) { *readable = 0; return 0; }
    u64 h = 1469598103934665603ull;
    /* Under 64 bytes there is no 64-byte block to sample: all of it, bytewise.
     * (This used to report "unreadable", and a tiny texture was then never
     * hashed again after its first upload.) */
    if (span < 64) {
        for (u32 i = 0; i < span; i++) { h ^= src[i]; h *= 1099511628211ull; }
        *readable = 1;
        return h;
    }
    for (u32 i = 0; i + 64 <= span; i += 2048) {
        u64 w[8]; memcpy(w, src + i, sizeof w);
        for (int k = 0; k < 8; k++) h = (h ^ w[k]) * 1099511628211ull;
    }
    { u64 w[8]; memcpy(w, src + span - 64, sizeof w);
      for (int k = 0; k < 8; k++) h = (h ^ w[k]) * 1099511628211ull; }
    *readable = 1;
    return h;
}

static int eng_staging_reserve(u32 bytes)
{
    if (g.tex_staging_cap >= bytes) return 1;
    u8* n = (u8*)realloc(g.tex_staging, bytes);
    if (!n) return 0;
    g.tex_staging = n;
    g.tex_staging_cap = bytes;
    return 1;
}

/* (2026-11-29 ice) PS3RECOMP_ENG_TEXWATCH=1: an address whose texture is replaced by different content (a recycled
 * slot of the game's texture pool) is watched; every later draw that samples it is logged once per program
 * ([texwatch]) -- does the ice keep reading a slot the stripes took over? */
typedef struct { u32 loc, off, frame, n; u64 from, to; u64 fps[24]; } eng_texwatch_ent;
static eng_texwatch_ent s_tw[256]; static u32 s_tw_n; static int s_tw_on = -1;
static int eng_texwatch_on(void) { if (s_tw_on < 0) { const char* e = getenv("PS3RECOMP_ENG_TEXWATCH"); s_tw_on = e && *e == '1'; } return s_tw_on; }
static void eng_texwatch_note(u32 loc, u32 off, u32 w, u32 h, u32 fmt, u64 from, u64 to)
{
    if (!eng_texwatch_on() || !from) return;
    u32 i = 0; while (i < s_tw_n && !(s_tw[i].loc == loc && s_tw[i].off == off)) i++;
    if (i == s_tw_n) { if (s_tw_n >= 256u) return; s_tw_n++; memset(&s_tw[i], 0, sizeof s_tw[i]); s_tw[i].loc = loc; s_tw[i].off = off; }
    s_tw[i].frame = g.frames; s_tw[i].from = from; s_tw[i].to = to; s_tw[i].n = 0;   /* a new change: its readers again */
    fprintf(stderr, "[texwatch] frame %u: loc %u 0x%08X %ux%u fmt 0x%02X replaced (%016llx -> %016llx)\n",
            g.frames, loc, off, w, h, fmt, (unsigned long long)from, (unsigned long long)to);
}
static void eng_texwatch_draw(u32 n_verts, u32 target)
{
    if (!eng_texwatch_on() || !s_tw_n) return;
    for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; u++) {
        rsx_dsp_texture t; rsx_dsp_get_texture(&g.rsx, u, &t);
        if (!t.enabled) continue;
        for (u32 i = 0; i < s_tw_n; i++) {
            eng_texwatch_ent* w = &s_tw[i];
            if (w->loc != t.location || w->off != t.offset) continue;
            const u64 fk = eng_current_fp_structural();
            u32 k = 0; while (k < w->n && w->fps[k] != fk) k++;
            if (k < w->n || w->n >= 24u) break;
            w->fps[w->n++] = fk;
            fprintf(stderr, "[texwatch]   frame %u (%u after the swap at %u): fp %016llx unit %u reads 0x%08X, %u verts into 0x%08X\n",
                    g.frames, g.frames - w->frame, w->frame, (unsigned long long)fk, u, t.offset, n_verts, target);
            break;
        }
    }
}

/* PS3RECOMP_ENG_TEXDUMP=<dir>: the decoded first level of every 2D texture
 * the engine uploads (re-uploads too), as it goes to the backend -- RGBA8,
 * R8, block-compressed blocks, ... -- in <dir>/tNNNNN.bin, one line per file
 * in <dir>/index.txt (guest offset, format byte, size, decoded format, row
 * bytes, and the texture-pack key of a colour texture). For finding a
 * texture by its picture offline (the font atlas with the button glyphs).
 * Stops at 3000 files or 1.5 GB. */
static int eng_texdump_on(void)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("PS3RECOMP_ENG_TEXDUMP"); on = e && *e; }
    return on;
}
static void eng_texdump(u32 location, u32 offset, u32 fmt, u32 w, u32 h,
                        const rsx_tex_layout* tl, u64 key)
{
    static int init; static char dir[400]; static u32 n; static u64 bytes;
    if (!init) { init = 1; const char* e = getenv("PS3RECOMP_ENG_TEXDUMP");
                 if (e && *e) { snprintf(dir, sizeof dir, "%s", e); mkdir(dir, 0755); } }
    if (!dir[0] || n >= 60000u) return;
    const u64 sz = (u64)tl->dst_row_bytes * tl->rows;
    if (bytes + sz > (16ull << 30)) return;
    char path[512]; snprintf(path, sizeof path, "%s/t%05u.bin", dir, n);
    FILE* fo = fopen(path, "wb");
    if (!fo) return;
    fwrite(g.tex_staging, 1, (size_t)sz, fo); fclose(fo);
    snprintf(path, sizeof path, "%s/index.txt", dir);
    FILE* ix = fopen(path, "a");
    if (ix) { fprintf(ix, "t%05u loc %u off 0x%08X fmt 0x%02X %ux%u dfmt %d row %u rows %u compressed %d frame %u",
                      n, location, offset, fmt, w, h, (int)tl->fmt, tl->dst_row_bytes, tl->rows,
                      tl->compressed, g.frames);
              if (key) fprintf(ix, " key %016llx", (unsigned long long)key);
              fputc('\n', ix); fclose(ix); }
    n++; bytes += sz;
}

/* ---- texture packs (PS3_MODS) ---------------------------------------------
 * A pack is a folder of PNGs, each named by the key of the texture it
 * replaces: 16 hex digits, then optionally anything that is not a hex digit
 * (`3f09a1c2b4d5e6f7.png`, `3f09a1c2b4d5e6f7_logo.png`), anywhere below the
 * folder.
 *
 *   PS3_MODS=<pack>,<pack>,..  the packs in use, first wins when two replace
 *                              the same texture; each a folder name inside
 *                              PS3_MODS_DIR, or an absolute path. Unset or
 *                              empty: no packs (nothing below runs).
 *   PS3_MODS_DIR=<dir>         where packs live (run.sh: <data>/mods).
 *   PS3_MODS_DUMP=<dir>        writes every colour texture the game uploads,
 *                              once each, as <dir>/<key>.png, the name a pack
 *                              uses, and a line in <dir>/textures.txt (key,
 *                              size, format, guest address). Dump, edit,
 *                              drop the file into a pack.
 *
 * The key is the texture's content, not where it sits: the engine's content
 * hash (eng_texture_content_hash, over every level of the texture as the
 * guest stored it) mixed with its SET_TEXTURE_FORMAT base and size, so a
 * texture streamed to another address keeps its key, and a texture the game
 * rewrites gets a new one. Changing that hash renames every pack file.
 *
 * Colour textures only: those decoded to RGBA8 (A8R8G8B8, D8R8G8B8, the
 * packed 16-bit formats) or block-compressed (DXT1/3/5). A replacement is
 * uploaded as RGBA8 at its own size (larger is fine: a higher-resolution
 * pack), with a box-filtered mip chain when the original has mips, and keeps
 * the original's sampler state and channel crossbar: the PNG holds the
 * channels as the texture stores them, so one the game reads through a
 * remap looks remapped in the dump too, and the replacement is read the same
 * way. A texture the game samples with unnormalised coordinates (format bit
 * 0x40) must keep its size. Cube maps and volumes are not replaced. */
typedef struct {
    u64 key; u32 path; u16 pack; u8 logged, bad;
    /* (perf) the image decoded once (eng_mod_take): st 0 not yet, 1 being
     * decoded (the preload thread or the RSX thread), 2 px/pw/ph hold it,
     * 3 it cannot be read */
    u8* px; u32 pw, ph; int st;
} eng_mod_entry;
static void eng_mods_preload_start(void);
static void eng_mods_preload_stop(void);
static struct {
    int init, on;
    eng_mod_entry* e; u32 n, cap;
    u32* idx; u32 idx_size;              /* open addressing, entry index + 1 */
    char* pool; u32 pool_used, pool_cap; /* file paths */
    char pack[16][160]; u32 npacks;
    char dump_dir[512];
    u64* dumped; u32 dumped_n, dumped_size;
    u32 applied;
} s_mods;

static u64 eng_texmod_key(u64 content, u32 fmt, u32 w, u32 h)
{
    u64 k = content ^ (((((u64)(fmt & 0x9Fu)) << 48) | ((u64)w << 24) | (u64)h) * 0x9E3779B97F4A7C15ull);
    k ^= k >> 33; k *= 0xFF51AFD7ED558CCDull; k ^= k >> 33; k *= 0xC4CEB9FE1A85EC53ull; k ^= k >> 33;
    return k ? k : 1u;
}

static int eng_hexval(int c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
         : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* The key a pack file's name gives, or 0. */
static u64 eng_mod_name_key(const char* name)
{
    u64 k = 0;
    for (int i = 0; i < 16; i++) {
        const int v = eng_hexval((unsigned char)name[i]);
        if (v < 0) return 0;
        k = (k << 4) | (u64)v;
    }
    if (eng_hexval((unsigned char)name[16]) >= 0) return 0;
    const size_t n = strlen(name);
    if (n < 20 || name[n - 4] != '.') return 0;
    const int png = (name[n - 3] | 32) == 'p' && (name[n - 2] | 32) == 'n' && (name[n - 1] | 32) == 'g';
    const int dds = (name[n - 3] | 32) == 'd' && (name[n - 2] | 32) == 'd' && (name[n - 1] | 32) == 's';
    if (!png && !dds) return 0;
    return k ? k : 1u;
}

static const eng_mod_entry* eng_mod_find(u64 key)
{
    if (!s_mods.idx_size) return NULL;
    for (u32 p = (u32)(key ^ (key >> 32)) & (s_mods.idx_size - 1u); s_mods.idx[p];
         p = (p + 1) & (s_mods.idx_size - 1u))
        if (s_mods.e[s_mods.idx[p] - 1].key == key) return &s_mods.e[s_mods.idx[p] - 1];
    return NULL;
}

static void eng_mod_index_rebuild(void)
{
    u32 size = 64;
    while (size < s_mods.n * 2u + 2u) size <<= 1;
    u32* idx = (u32*)calloc(size, sizeof *idx);
    if (!idx) return;
    free(s_mods.idx);
    s_mods.idx = idx; s_mods.idx_size = size;
    for (u32 i = 0; i < s_mods.n; i++) {
        u32 p = (u32)(s_mods.e[i].key ^ (s_mods.e[i].key >> 32)) & (size - 1u);
        while (idx[p]) p = (p + 1) & (size - 1u);
        idx[p] = i + 1;
    }
}

/* One file of pack `pack`: kept unless an earlier pack (or an earlier file of
 * this one) already replaces that texture. */
static int eng_mod_add(u64 key, const char* path, u32 pack)
{
    if (eng_mod_find(key)) return 0;
    const u32 len = (u32)strlen(path) + 1u;
    if (s_mods.pool_used + len > s_mods.pool_cap) {
        u32 cap = s_mods.pool_cap ? s_mods.pool_cap * 2u : 65536u;
        while (cap < s_mods.pool_used + len) cap *= 2u;
        char* np = (char*)realloc(s_mods.pool, cap);
        if (!np) return 0;
        s_mods.pool = np; s_mods.pool_cap = cap;
    }
    if (s_mods.n == s_mods.cap) {
        const u32 cap = s_mods.cap ? s_mods.cap * 2u : 256u;
        eng_mod_entry* ne = (eng_mod_entry*)realloc(s_mods.e, cap * sizeof *ne);
        if (!ne) return 0;
        s_mods.e = ne; s_mods.cap = cap;
    }
    memcpy(s_mods.pool + s_mods.pool_used, path, len);
    eng_mod_entry* m = &s_mods.e[s_mods.n++];
    memset(m, 0, sizeof *m);
    m->key = key; m->path = s_mods.pool_used; m->pack = (u16)pack;
    s_mods.pool_used += len;
    if (s_mods.n * 2u + 2u > s_mods.idx_size) eng_mod_index_rebuild();
    else {
        u32 p = (u32)(key ^ (key >> 32)) & (s_mods.idx_size - 1u);
        while (s_mods.idx[p]) p = (p + 1) & (s_mods.idx_size - 1u);
        s_mods.idx[p] = s_mods.n;
    }
    return 1;
}

static void eng_mod_scan(const char* dir, u32 pack, int depth, u32* files, u32* shadowed)
{
#if !defined(_WIN32)
    DIR* d = opendir(dir);
    if (!d) return;
    struct dirent* de;
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.') continue;
        char path[1024];
        snprintf(path, sizeof path, "%s/%s", dir, de->d_name);
        struct stat st;
        if (stat(path, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            if (depth < 6) eng_mod_scan(path, pack, depth + 1, files, shadowed);
            continue;
        }
        const u64 key = eng_mod_name_key(de->d_name);
        if (!key) continue;
        if (eng_mod_add(key, path, pack)) (*files)++; else (*shadowed)++;
    }
    closedir(d);
#else
    /* The CRT's find API (io.h, already in the force-included win32 shim). */
    char pat[1040];
    snprintf(pat, sizeof pat, "%s\\*", dir);
    struct __finddata64_t fd;
    const intptr_t h = _findfirst64(pat, &fd);
    if (h == -1) return;
    do {
        if (fd.name[0] == '.') continue;
        char path[1024];
        snprintf(path, sizeof path, "%s\\%s", dir, fd.name);
        if (fd.attrib & _A_SUBDIR) {
            if (depth < 6) eng_mod_scan(path, pack, depth + 1, files, shadowed);
            continue;
        }
        const u64 key = eng_mod_name_key(fd.name);
        if (!key) continue;
        if (eng_mod_add(key, path, pack)) (*files)++; else (*shadowed)++;
    } while (_findnext64(h, &fd) == 0);
    _findclose(h);
#endif
}

static void eng_mkdirs(const char* dir)
{
    char b[512];
    snprintf(b, sizeof b, "%s", dir);
    for (char* q = b + 1; *q; q++)
        if ((*q == '/' || *q == '\\') && q[-1] != ':') { const char c = *q; *q = 0; mkdir(b, 0755); *q = c; }
    mkdir(b, 0755);
}

static int eng_path_absolute(const char* p)
{
    return p[0] == '/' || p[0] == '\\' || (p[0] && p[1] == ':');
}

/* PS3_MODS_DIR, or when it is unset the "texpacks" folder beside the
 * executable, else two folders up from it (a build folder under work\port\
 * finds work\texpacks). "" when there is none. */
static const char* eng_mods_dir(void)
{
    static char dir[600];
    const char* e = getenv("PS3_MODS_DIR");
    if (e && *e) { snprintf(dir, sizeof dir, "%s", e); return dir; }
    dir[0] = 0;
#if defined(_WIN32)
    char exe[520] = "";
    { char* p = NULL; if (_get_pgmptr(&p) == 0 && p) snprintf(exe, sizeof exe, "%s", p); }
    char* slash = strrchr(exe, '\\');
    if (!slash) return dir;
    *slash = 0;
    const char* const up[] = { "%s\\texpacks", "%s\\..\\..\\texpacks" };
    for (int i = 0; i < 2; i++) {
        char p[600]; snprintf(p, sizeof p, up[i], exe);
        struct stat st;
        if (stat(p, &st) == 0 && S_ISDIR(st.st_mode)) {
            if (!_fullpath(dir, p, sizeof dir)) snprintf(dir, sizeof dir, "%s", p);   /* without the ..\.. */
            break;
        }
    }
#endif
    return dir;
}

/* Read the knobs and index the packs, once (on the first upload, and again
 * when the PC menu changes PS3_MODS / PS3_MODS_DUMP: eng_mods_reload). */
static void eng_mods_init(void)
{
    if (s_mods.init) return;
    s_mods.init = 1;
    const char* dir = eng_mods_dir();
    const char* dump = getenv("PS3_MODS_DUMP");
    if (dump && *dump && strcmp(dump, "0")) {
        char dd[512];
        /* "1": the packs folder's _dump */
        if (!strcmp(dump, "1")) snprintf(dd, sizeof dd, "%s%s_dump", dir, *dir ? "/" : "");
        else snprintf(dd, sizeof dd, "%s", dump);
        if (!g.be->image_save) fprintf(stderr, "[mods] PS3_MODS_DUMP: this backend cannot write images; no dump\n");
        else { snprintf(s_mods.dump_dir, sizeof s_mods.dump_dir, "%s", dd); eng_mkdirs(dd);
               fprintf(stderr, "[mods] dumping colour textures to %s (<key>.png, textures.txt, fx_textures.txt)\n", dd); }
    }
    const char* list = getenv("PS3_MODS");
    if (!list || !*list) return;
    if (!g.be->image_load) { fprintf(stderr, "[mods] PS3_MODS: this backend cannot read images; no texture packs\n"); return; }
    const char* q = list;
    while (*q && s_mods.npacks < 16) {
        while (*q == ',' || *q == ' ') q++;
        const char* e = q;
        while (*e && *e != ',') e++;
        const char* t = e;
        while (t > q && t[-1] == ' ') t--;
        if (t > q) {
            char name[160];
            snprintf(name, sizeof name, "%.*s", (int)(t - q), q);
            char path[800];
            if (eng_path_absolute(name)) snprintf(path, sizeof path, "%s", name);
            else if (dir && *dir) snprintf(path, sizeof path, "%s/%s", dir, name);
            else { fprintf(stderr, "[mods] pack \"%s\": PS3_MODS_DIR is not set; skipped\n", name); q = e; continue; }
            struct stat st;
            if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) {
                fprintf(stderr, "[mods] pack \"%s\": no folder %s; skipped\n", name, path);
            } else {
                const u32 id = s_mods.npacks++;
                snprintf(s_mods.pack[id], sizeof s_mods.pack[id], "%s", name);
                u32 files = 0, shadowed = 0;
                eng_mod_scan(path, id, 0, &files, &shadowed);
                fprintf(stderr, "[mods] pack %u \"%s\": %u texture(s)%s", id + 1, name, files,
                        shadowed ? "" : "\n");
                if (shadowed) fprintf(stderr, ", %u left to an earlier pack\n", shadowed);
            }
        }
        q = e;
    }
    s_mods.on = s_mods.n > 0;
    if (s_mods.on) eng_mods_preload_start();
}

static int eng_mods_wanted(void)
{
    if (__builtin_expect(!s_mods.init, 0)) eng_mods_init();
    return s_mods.on || s_mods.dump_dir[0] || eng_texdump_on();
}

/* ---- texture packs switched while the game runs (the PC menu) -------------
 * PS3_MODS and PS3_MODS_DUMP have appliers (eng_texpack_register): they only
 * set s_mods_dirty; the RSX thread re-reads both at the next present
 * (eng_mods_poll) and makes the texture cache take the change at each
 * texture's next use: a cached texture the new packs replace (its pack key
 * is eng_texmod_key of the content hash the cache already holds, so nothing
 * is hashed again to find them), every replaced one when packs go away,
 * every colour texture when a dump starts (so what is in view is written).
 * Such an entry is marked changed (hashes flipped, write-tracking dropped):
 * its next bind re-hashes it in full and uploads it again, through the
 * packs. Without the menu touching them nothing here runs. */
static volatile int s_mods_dirty;
static int eng_texpack_apply(const char* v) { (void)v; __atomic_store_n(&s_mods_dirty, 1, __ATOMIC_RELAXED); return 1; }
static void eng_texpack_register(void)
{
    ps3_setting_register("PS3_MODS", eng_texpack_apply);
    ps3_setting_register("PS3_MODS_DUMP", eng_texpack_apply);
}
static void eng_res_flush(const char* why);   /* (preload) the kept textures (PS3_TEX_RESIDENT, below) */
static void eng_res_frame(void);
int pc_city_keep(void);                      /* pc_city.h */
static void eng_tex_mark_changed(eng_texture* e)
{
    e->res_marked = 1;
    if (e->handle && g.be && g.be->city_stale && pc_city_keep()) g.be->city_stale(g.be->user, e->handle | 0x80000000u);   /* (city) the same bytes show another picture now */
    e->content_hash ^= 0x5A5A5A5A5A5A5A5Aull;
    e->sparse_hash ^= 0xA5A5A5A5A5A5A5A5ull;
    e->wt_ok = 0; e->own = 0;
    e->last_hash_frame = g.frames - 1u;
    e->last_full_frame = g.frames - 8u;
}
static void eng_mods_reload(void)
{
    const int was_on = s_mods.on, was_dump = s_mods.dump_dir[0] != 0;
    eng_mods_preload_stop();                 /* the entries and their images go away below */
    s_mods.init = s_mods.on = 0;
    s_mods.n = s_mods.npacks = s_mods.pool_used = 0;
    if (s_mods.idx) memset(s_mods.idx, 0, s_mods.idx_size * sizeof *s_mods.idx);
    s_mods.dump_dir[0] = 0;
    eng_mods_init();
    eng_res_flush("texture packs changed");   /* (preload) kept ones may be a pack's or the original */
    u32 marked = 0;
    for (u32 i = 0; i < g.n_textures; i++) {
        eng_texture* e = &g.textures[i];
        if (!e->handle || e->cubemap || e->depth > 1) continue;
        int mark = e->modded;                                   /* back to the original, or a new file */
        if (!mark && s_mods.on && eng_mod_find(eng_texmod_key(e->content_hash, e->format, e->width, e->height)))
            mark = 1;                                           /* a pack replaces it now */
        if (!mark && s_mods.dump_dir[0] && !was_dump) mark = 1;  /* a dump started: write what is in view */
        if (mark) { eng_tex_mark_changed(e); marked++; }
    }
    fprintf(stderr, "[mods] packs %s -> %s (%u texture(s) from %u pack(s)), dump %s; %u cached texture(s) re-upload at next use\n",
            was_on ? "on" : "off", s_mods.on ? "on" : "off", s_mods.n, s_mods.npacks,
            s_mods.dump_dir[0] ? "on" : "off", marked);
}
/* For the PC menu's Effects page (vk_overlay.cpp). Reads only: a value a
 * frame old is fine there. */
const char* rsx_texpack_dir(void) { return eng_mods_dir(); }
void rsx_texpack_status(unsigned* packs, unsigned* files, unsigned* applied, int* dumping)
{
    if (packs) *packs = s_mods.on ? s_mods.npacks : 0u;
    if (files) *files = s_mods.on ? s_mods.n : 0u;
    if (applied) *applied = s_mods.applied;
    if (dumping) *dumping = s_mods.dump_dir[0] != 0;
}
/* Scripted A/B in one run (tests only: nothing without PS3_TOGGLE_FILE). The
 * toggle file may name, with numbers as it takes them:
 *   PS3RECOMP_FX_RES_Q=<quarter steps>   effects resolution (4 = the game's, 10 = 2.5x)
 *   PS3_MODS_ON=0|1                      the packs PS3_MODS named at start, off / on
 *   PS3_MODS_DUMP_ON=0|1                 the dump (into PS3_MODS_DUMP_TO, else the packs folder's _dump)
 *   PS3RECOMP_FX_GLOW_MODE=0|1|2         (fx12) PS3RECOMP_FX_GLOW
 *   PS3RECOMP_SHADOW_RES=1|2|4           [shadow] the shadow maps' scale
 * each applied as the PC menu would, at the next present after it changes. */
static void eng_fx_toggle_poll(void)
{
    static int file = -1;
    static int last_q = -1, last_m = -1, last_d = -1, last_g = -1;
    static char mods0[256];
    if (__builtin_expect(file == 0, 1)) return;
    if (file < 0) {
        file = getenv("PS3_TOGGLE_FILE") ? 1 : 0;
        const char* m = getenv("PS3_MODS");
        snprintf(mods0, sizeof mods0, "%s", m ? m : "");
        if (!file) return;
    }
    const int q = ps3_toggle_get("PS3RECOMP_FX_RES_Q", -1);
    if (q != last_q && q >= 4) { char b[16]; snprintf(b, sizeof b, "%.2f", q / 4.0); eng_fxres_apply(b); }
    last_q = q;
    const int m = ps3_toggle_get("PS3_MODS_ON", -1);
    if (m != last_m && m >= 0) { ps3_setting_setenv("PS3_MODS", m ? mods0 : ""); __atomic_store_n(&s_mods_dirty, 1, __ATOMIC_RELAXED); }
    last_m = m;
    const int d = ps3_toggle_get("PS3_MODS_DUMP_ON", -1);
    if (d != last_d && d >= 0) {
        const char* to = getenv("PS3_MODS_DUMP_TO");
        ps3_setting_setenv("PS3_MODS_DUMP", d ? (to && *to ? to : "1") : "0");
        __atomic_store_n(&s_mods_dirty, 1, __ATOMIC_RELAXED);
    }
    last_d = d;
    { static int last_s = -1;   /* [shadow] PS3RECOMP_SHADOW_RES=1|2|4 from the toggle file */
      const int sr = ps3_toggle_get("PS3RECOMP_SHADOW_RES", -1);
      if (sr != last_s && sr >= 1) { char b[16]; snprintf(b, sizeof b, "%d", sr); eng_shres_apply(b); }
      last_s = sr;
      static int last_e = -1;   /* PS3RECOMP_SHADOW_EDGE=0|1: Edge's viewport with the map (diagnostic) */
      const int se = ps3_toggle_get("PS3RECOMP_SHADOW_EDGE", -1);
      if (se != last_e && se >= 0) {
          s_shres_edge = se != 0;
          for (u32 i = 0; i < s_shres_n; i++) s_shres_t[i].kq = 0u;   /* eng_shres_kq tells Edge again */
          if (!se) eng_shres_edge(4u, 0u);
          fprintf(stderr, "[shadow] test toggle: Edge viewport %s\n", se ? "scaled with the map" : "as the game gives it");
      }
      last_e = se;
      static int last_t = -1;   /* PS3RECOMP_MESH_TRIM=0|1 (Edge's triangle culling, tools/spu_patches.txt) as the menu sets it */
      const int mt = ps3_toggle_get("PS3RECOMP_MESH_TRIM", -1);
      if (mt != last_t && mt >= 0) { ps3_setting_apply("PS3RECOMP_MESH_TRIM", mt ? "1" : "0");
          fprintf(stderr, "[shadow] test toggle: PS3RECOMP_MESH_TRIM=%d\n", mt); }
      last_t = mt;
      static int last_b = -1;   /* PS3RECOMP_SHADOW_BIAS=0|1 */
      const int sb = ps3_toggle_get("PS3RECOMP_SHADOW_BIAS", -1);
      if (sb != last_b && sb >= 0) { s_shres_bias = sb != 0;
          fprintf(stderr, "[shadow] test toggle: PS3RECOMP_SHADOW_BIAS=%d\n", sb); }
      last_b = sb; }
    const int gm = ps3_toggle_get("PS3RECOMP_FX_GLOW_MODE", -1);   /* (fx12) */
    if (gm != last_g && gm >= 0 && gm <= 2) eng_glow_apply(gm == 0 ? "0" : gm == 2 ? "2" : "1");
    last_g = gm;
}

/* (hdtex) At each present: the setting switched (the cached BC textures re-upload: HD or queued when on, the
 * originals when off), and textures whose HD version the workers just finished re-upload with it. */
static int eng_hd_candidate(const eng_texture* e)
{
    const u32 f = e->format & 0x9Fu;
    return (f == 0x86u || f == 0x87u || f == 0x88u) && !e->cubemap && e->depth <= 1u && !(e->format & 0x40u);
}
static u32 s_hd_frame_used;              /* (hdtex) HD bytes uploaded this frame (rsx_hdtex_frame_budget) */
static u32 s_hd_later_n, s_hd_up_n;      /*         textures put off to a later frame / uploaded HD, for the log */
static void eng_hdtex_poll(void)
{
    static int prev = -1;
    static u32 frames;
    s_hd_frame_used = 0;
    if (++frames >= 600u && (s_hd_later_n || s_hd_up_n)) {
        fprintf(stderr, "[hdtex] last %u frames: %u HD texture(s) uploaded, %u put off a frame by the budget\n", frames, s_hd_up_n, s_hd_later_n);
        frames = 0; s_hd_later_n = s_hd_up_n = 0;
    }
    const int on = rsx_hdtex_on();
    if (prev < 0) prev = on;
    if (on != prev) {
        prev = on;
        eng_res_flush("HD textures switched");   /* (preload) */
        u32 marked = 0;
        for (u32 i = 0; i < g.n_textures; i++) {
            eng_texture* e = &g.textures[i];
            if (!e->handle || e->icon_atlas) continue;
            if (on ? eng_hd_candidate(e) : e->hd) { eng_tex_mark_changed(e); marked++; }
        }
        fprintf(stderr, "[hdtex] HD textures %s: %u cached texture(s) re-upload at next use\n", on ? "on" : "off", marked);
        return;
    }
    if (!on) return;
    rsx_hdtex_trim();
    u64 keys[16];   /* at most 16 HD swaps a frame: a new area's textures sharpen over a few frames, never in one hitch */
    const u32 n = rsx_hdtex_drain(keys, 16u);
    if (!n) return;
    for (u32 i = 0; i < g.n_textures; i++) {
        eng_texture* e = &g.textures[i];
        if (!e->handle || e->hd || e->icon_atlas || !eng_hd_candidate(e)) continue;
        const u64 k = eng_texmod_key(e->content_hash, e->format, e->width, e->height);
        for (u32 j = 0; j < n; j++) if (keys[j] == k) { eng_tex_mark_changed(e); break; }
    }
}

static void eng_mods_poll(void)
{
    eng_fx_toggle_poll();
    eng_hdtex_poll();
    eng_res_frame();   /* (preload) the kept textures under their budget */
    if (__builtin_expect(!__atomic_load_n(&s_mods_dirty, __ATOMIC_RELAXED), 1)) return;
    __atomic_store_n(&s_mods_dirty, 0, __ATOMIC_RELAXED);
    eng_mods_reload();
}

/* PS3_MODS_DUMP: <dir>/fx_textures.txt names, once each, the textures the
 * draws into the effects targets (PS3RECOMP_FX_RES_TARGETS: the particles)
 * sample -- the fire, smoke, sparks and debris sheets -- so a pack for them
 * starts from the right files. */
static void eng_mods_fx_note(u64 content_hash, u32 fmt, u32 w, u32 h)
{
    static u64 seen[1024]; static u32 ns;
    const u64 key = eng_texmod_key(content_hash, fmt, w, h);
    for (u32 i = 0; i < ns; i++) if (seen[i] == key) return;
    if (ns < 1024) seen[ns++] = key;
    char path[600];
    snprintf(path, sizeof path, "%s/fx_textures.txt", s_mods.dump_dir);
    FILE* f = fopen(path, "a");
    if (!f) return;
    fprintf(f, "%016llx %ux%u fmt 0x%02X frame %u\n", (unsigned long long)key, w, h, fmt, g.frames);
    fclose(f);
}

/* Halve an RGBA8 image (box filter; an odd edge repeats its last texel). */
static void eng_rgba_half(const u8* src, u32 w, u32 h, u8* dst, u32 nw, u32 nh)
{
    for (u32 y = 0; y < nh; y++)
        for (u32 x = 0; x < nw; x++) {
            const u32 x0 = x * 2 < w ? x * 2 : w - 1, x1 = x * 2 + 1 < w ? x * 2 + 1 : x0;
            const u32 y0 = y * 2 < h ? y * 2 : h - 1, y1 = y * 2 + 1 < h ? y * 2 + 1 : y0;
            const u8* a = src + ((size_t)y0 * w + x0) * 4; const u8* b = src + ((size_t)y0 * w + x1) * 4;
            const u8* c = src + ((size_t)y1 * w + x0) * 4; const u8* d = src + ((size_t)y1 * w + x1) * 4;
            u8* o = dst + ((size_t)y * nw + x) * 4;
            for (int k = 0; k < 4; k++) o[k] = (u8)((a[k] + b[k] + c[k] + d[k] + 2) >> 2);
        }
}

static void eng_bc_decode(const u8* blocks, u32 row_bytes, u32 w, u32 h, rsx_texfmt f, u8* rgba);

/* A pack file in DDS: level 0 of an uncompressed 32-bit image (any channel
 * masks) or of DXT1/DXT3/DXT5 (legacy FourCC or the DX10 header's BC1-3 /
 * R8G8B8A8 / B8G8R8A8), as tightly packed straight R,G,B,A rows (what the
 * backend's image_load gives for a PNG). 1 = done; the caller frees *out. */
static int eng_dds_load(const char* path, u8** out, u32* ow, u32* oh)
{
    *out = NULL; *ow = *oh = 0;
    FILE* f = fopen(path, "rb");
    if (!f) return 0;
    u8 hd[148];
    const size_t got = fread(hd, 1, sizeof hd, f);
    #define RD32(o) ((u32)hd[o] | ((u32)hd[(o) + 1] << 8) | ((u32)hd[(o) + 2] << 16) | ((u32)hd[(o) + 3] << 24))
    if (got < 128 || memcmp(hd, "DDS ", 4) || RD32(4) != 124u) { fclose(f); return 0; }
    const u32 h = RD32(12), w = RD32(16), pf_flags = RD32(80), fourcc = RD32(84), bits = RD32(88);
    const u32 mask[4] = { RD32(92), RD32(96), RD32(100), RD32(104) };
    long data = 128;
    int bc = 0;                                       /* 1..3 = BC1..3 */
    int rgba32 = 0, bgra32 = 0;
    if (pf_flags & 4u) {                              /* DDPF_FOURCC */
        if (fourcc == 0x31545844u) bc = 1;            /* "DXT1" */
        else if (fourcc == 0x33545844u) bc = 2;       /* "DXT3" */
        else if (fourcc == 0x35545844u) bc = 3;       /* "DXT5" */
        else if (fourcc == 0x30315844u && got >= 148) {   /* "DX10" */
            const u32 dxgi = RD32(128);
            data = 148;
            if (dxgi == 71u || dxgi == 72u) bc = 1;
            else if (dxgi == 74u || dxgi == 75u) bc = 2;
            else if (dxgi == 77u || dxgi == 78u) bc = 3;
            else if (dxgi == 28u || dxgi == 29u) rgba32 = 1;
            else if (dxgi == 87u || dxgi == 91u) bgra32 = 1;
        }
    } else if ((pf_flags & 0x40u) && bits == 32u) {   /* DDPF_RGB, 32 bits: by the masks */
        rgba32 = 2;
    }
    #undef RD32
    if (!w || !h || w > 8192u || h > 8192u || (!bc && !rgba32 && !bgra32)) {
        fprintf(stderr, "[mods] %s: a DDS this loader does not read (uncompressed 32-bit or DXT1/3/5 only)\n", path);
        fclose(f); return 0;
    }
    const size_t bytes = bc ? (size_t)((w + 3) / 4) * ((h + 3) / 4) * (bc == 1 ? 8u : 16u) : (size_t)w * h * 4u;
    u8* src = (u8*)malloc(bytes);
    u8* px = (u8*)malloc((size_t)w * h * 4u);
    int ok = src && px && fseek(f, data, SEEK_SET) == 0 && fread(src, 1, bytes, f) == bytes;
    fclose(f);
    if (ok && bc) {
        eng_bc_decode(src, ((w + 3) / 4) * (bc == 1 ? 8u : 16u), w, h,
                      bc == 1 ? RSX_TEXFMT_BC1 : bc == 2 ? RSX_TEXFMT_BC2 : RSX_TEXFMT_BC3, px);
    } else if (ok) {
        int sh[4] = { 0, 8, 16, 24 };   /* byte position of R, G, B, A in a little-endian texel */
        if (bgra32) { sh[0] = 16; sh[2] = 0; }
        if (rgba32 == 2)
            for (int c = 0; c < 4; c++) {
                if (!mask[c]) { sh[c] = -1; continue; }
                int s = 0; while (!((mask[c] >> s) & 1u)) s++;
                sh[c] = s;
            }
        for (size_t i = 0; i < (size_t)w * h; i++) {
            const u32 v = (u32)src[i * 4] | ((u32)src[i * 4 + 1] << 8) | ((u32)src[i * 4 + 2] << 16) | ((u32)src[i * 4 + 3] << 24);
            for (int c = 0; c < 4; c++) px[i * 4 + c] = sh[c] < 0 ? 255u : (u8)(v >> sh[c]);
        }
    }
    free(src);
    if (!ok) { free(px); return 0; }
    *out = px; *ow = w; *oh = h;
    return 1;
}

/* ---- pack images decoded once, off the RSX thread (perf, 2026-11-09) --------
 * A replacement's PNG used to be decoded on the RSX thread every time its
 * texture was created: 15-65 ms each (one 65 ms frame on the first fire after
 * a load), and again after every eviction from the texture cache. Each entry
 * now keeps its decoded image (up to ENG_MOD_PX_BUDGET in all), and a
 * background thread decodes every pack file once when the packs are read, so
 * the RSX thread normally finds it ready. An entry the thread is decoding at
 * that moment is waited for; one it has not reached is decoded by the RSX
 * thread itself, as before. PS3_MODS_PRELOAD=0: no background thread (the
 * images are still kept once decoded). */
#define ENG_MOD_PX_BUDGET (512ll << 20)
static long long s_mods_px_bytes;
static int s_mods_pre_stop, s_mods_pre_running;

static int eng_mod_decode(const eng_mod_entry* m, u8** px, u32* pw, u32* ph)
{
    const char* path = s_mods.pool + m->path;
    const size_t plen = strlen(path);
    const int dds = plen > 4 && (path[plen - 1] | 32) == 's' && (path[plen - 2] | 32) == 'd';
    return (dds ? eng_dds_load(path, px, pw, ph) : g.be->image_load(g.be->user, path, px, pw, ph)) &&
           *px && *pw && *ph;
}
/* Keep a decoded image in its entry if the budget allows: 1 = kept (st 2). */
static int eng_mod_keep(eng_mod_entry* m, u8* px, u32 pw, u32 ph)
{
    const long long bytes = (long long)pw * ph * 4;
    if (__atomic_add_fetch(&s_mods_px_bytes, bytes, __ATOMIC_RELAXED) > ENG_MOD_PX_BUDGET) {
        __atomic_sub_fetch(&s_mods_px_bytes, bytes, __ATOMIC_RELAXED);
        return 0;
    }
    m->px = px; m->pw = pw; m->ph = ph;
    __atomic_store_n(&m->st, 2, __ATOMIC_RELEASE);
    return 1;
}
static void eng_mods_preload_run(void)
{
    u32 kept = 0;
    for (u32 i = 0; i < s_mods.n && !__atomic_load_n(&s_mods_pre_stop, __ATOMIC_ACQUIRE); i++) {
        eng_mod_entry* m = &s_mods.e[i];
        int zero = 0;
        if (!__atomic_compare_exchange_n(&m->st, &zero, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) continue;
        u8* px = NULL; u32 pw = 0, ph = 0;
        if (!eng_mod_decode(m, &px, &pw, &ph)) { free(px); __atomic_store_n(&m->st, 3, __ATOMIC_RELEASE); continue; }
        if (eng_mod_keep(m, px, pw, ph)) { kept++; continue; }
        free(px);                                         /* over the budget: decoded when needed */
        __atomic_store_n(&m->st, 0, __ATOMIC_RELEASE);
    }
    fprintf(stderr, "[mods] %u pack image(s) decoded ahead (%.0f MB)\n", kept,
            (double)__atomic_load_n(&s_mods_px_bytes, __ATOMIC_RELAXED) / 1048576.0);
    __atomic_store_n(&s_mods_pre_running, 0, __ATOMIC_RELEASE);
}
#ifdef _WIN32
static void __cdecl eng_mods_preload_thread(void* arg) { (void)arg; eng_mods_preload_run(); }
#else
static void* eng_mods_preload_thread(void* arg) { (void)arg; eng_mods_preload_run(); return NULL; }
#endif
static void eng_mods_preload_start(void)
{
    const char* e = getenv("PS3_MODS_PRELOAD");
    if ((e && e[0] == '0') || __atomic_load_n(&s_mods_pre_running, __ATOMIC_ACQUIRE)) return;
    __atomic_store_n(&s_mods_pre_stop, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&s_mods_pre_running, 1, __ATOMIC_RELEASE);
#ifdef _WIN32
    if (_beginthread(eng_mods_preload_thread, 0, NULL) == (uintptr_t)-1L)
        __atomic_store_n(&s_mods_pre_running, 0, __ATOMIC_RELEASE);
#else
    pthread_t t;
    if (pthread_create(&t, NULL, eng_mods_preload_thread, NULL) == 0) pthread_detach(t);
    else __atomic_store_n(&s_mods_pre_running, 0, __ATOMIC_RELEASE);
#endif
}
/* Before the entries change (eng_mods_reload): the thread stops after the
 * image it is on, and every kept image is freed. */
static void eng_mods_preload_stop(void)
{
    __atomic_store_n(&s_mods_pre_stop, 1, __ATOMIC_RELEASE);
    while (__atomic_load_n(&s_mods_pre_running, __ATOMIC_ACQUIRE)) usleep(1000);
    for (u32 i = 0; i < s_mods.n; i++) {
        free(s_mods.e[i].px);
        s_mods.e[i].px = NULL; s_mods.e[i].st = 0;
    }
    __atomic_store_n(&s_mods_px_bytes, 0, __ATOMIC_RELAXED);
}
/* The entry's image for the RSX thread: *kept points at the entry's own copy
 * (do not free), or *own is a fresh decode the caller frees. 0 = unreadable. */
static int eng_mod_take(eng_mod_entry* m, const u8** kept, u8** own, u32* pw, u32* ph)
{
    *kept = NULL; *own = NULL;
    for (;;) {
        const int st = __atomic_load_n(&m->st, __ATOMIC_ACQUIRE);
        if (st == 2) { *kept = m->px; *pw = m->pw; *ph = m->ph; return 1; }
        if (st == 3) return 0;
        if (st == 1) {                                    /* the preload thread is on it */
            rsx_diag_wait("eng_mod_take: the texture-pack preload thread decodes this entry");
            usleep(200);
            rsx_diag_wait(NULL);
            continue;
        }
        int zero = 0;
        if (!__atomic_compare_exchange_n(&m->st, &zero, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) continue;
        u8* px = NULL; u32 w = 0, h = 0;
        if (!eng_mod_decode(m, &px, &w, &h)) { free(px); __atomic_store_n(&m->st, 3, __ATOMIC_RELEASE); return 0; }
        if (eng_mod_keep(m, px, w, h)) continue;          /* st 2 now */
        __atomic_store_n(&m->st, 0, __ATOMIC_RELEASE);
        *own = px; *pw = w; *ph = h;
        return 1;
    }
}

/* The pack's replacement for `key` as a backend texture, or 0 (none, or it
 * cannot be used: then the original is uploaded as always). */
static u32 eng_texmod_apply(u64 key, u32 fmt, u32 w, u32 h, u32 nlv, u32 remap)
{
    eng_mod_entry* m = (eng_mod_entry*)eng_mod_find(key);
    if (!m || m->bad) return 0;
    const char* path = s_mods.pool + m->path;
    const u8* kept = NULL; u8* px = NULL; u32 pw = 0, ph = 0;
    if (!eng_mod_take(m, &kept, &px, &pw, &ph)) {
        fprintf(stderr, "[mods] %s: cannot read the image; the original is used\n", path);
        m->bad = 1; return 0;
    }
    const u8* src = kept ? kept : px;               /* px: ours to free; kept: the entry's */
    if (pw > 8192u || ph > 8192u) {
        fprintf(stderr, "[mods] %s is %ux%u: at most 8192x8192; the original is used\n", path, pw, ph);
        free(px); m->bad = 1; return 0;
    }
    if ((fmt & 0x40u) && (pw != w || ph != h)) {
        fprintf(stderr, "[mods] %s is %ux%u: the game reads this texture in texels, so it must stay %ux%u;"
                        " the original is used\n", path, pw, ph, w, h);
        free(px); m->bad = 1; return 0;
    }
    u32 mips = 1;
    if (nlv > 1) { u32 big = pw > ph ? pw : ph; while (big > 1) { big >>= 1; mips++; } }
    const u32 handle = g.be->texture_create(g.be->user, RSX_BE_FMT_R8G8B8A8, pw, ph, mips, 1, remap, fmt);
    if (!handle) { free(px); return 0; }
    pcd_be()->texture_upload(g.be->user, handle, 0, 0, pw, ph, src, pw * 4u, ph);
    u32 cw = pw, chh = ph;
    for (u32 lvl = 1; lvl < mips; lvl++) {
        const u32 nw = cw > 1 ? cw / 2 : 1, nh = chh > 1 ? chh / 2 : 1;
        u8* half = (u8*)malloc((size_t)nw * nh * 4);
        if (!half) break;
        eng_rgba_half(src, cw, chh, half, nw, nh);
        free(px); px = half; src = half; cw = nw; chh = nh;
        pcd_be()->texture_upload(g.be->user, handle, 0, lvl, cw, chh, src, cw * 4u, chh);
    }
    free(px);
    s_mods.applied++;
    if (!m->logged) {
        m->logged = 1;
        fprintf(stderr, "[mods] %016llx %ux%u fmt 0x%02X <- \"%s\" %s (%ux%u)\n", (unsigned long long)key,
                w, h, fmt, s_mods.pack[m->pack], path, pw, ph);
    }
    return handle;
}

/* DXT blocks (BC1/2/3, host byte order as rsx_texture_decode leaves them) to
 * RGBA8, for the dump. */
static void eng_bc_color(const u8* b, u8 out[16][4], int punch)
{
    u8 pal[4][4];
    const u32 c[2] = { (u32)b[0] | ((u32)b[1] << 8), (u32)b[2] | ((u32)b[3] << 8) };
    for (int k = 0; k < 2; k++) {
        pal[k][0] = (u8)(((c[k] >> 11) & 31u) * 255u / 31u);
        pal[k][1] = (u8)(((c[k] >> 5) & 63u) * 255u / 63u);
        pal[k][2] = (u8)((c[k] & 31u) * 255u / 31u);
        pal[k][3] = 255;
    }
    for (int ch = 0; ch < 3; ch++) {
        if (!punch || c[0] > c[1]) {
            pal[2][ch] = (u8)((2 * pal[0][ch] + pal[1][ch] + 1) / 3);
            pal[3][ch] = (u8)((pal[0][ch] + 2 * pal[1][ch] + 1) / 3);
        } else {
            pal[2][ch] = (u8)((pal[0][ch] + pal[1][ch] + 1) / 2);
            pal[3][ch] = 0;
        }
    }
    pal[2][3] = 255;
    pal[3][3] = (!punch || c[0] > c[1]) ? 255 : 0;
    const u32 idx = (u32)b[4] | ((u32)b[5] << 8) | ((u32)b[6] << 16) | ((u32)b[7] << 24);
    for (int i = 0; i < 16; i++) memcpy(out[i], pal[(idx >> (2 * i)) & 3u], 4);
}
static void eng_bc_decode(const u8* blocks, u32 row_bytes, u32 w, u32 h, rsx_texfmt f, u8* rgba)
{
    const u32 bb = f == RSX_TEXFMT_BC1 ? 8u : 16u;
    for (u32 by = 0; by * 4 < h; by++)
        for (u32 bx = 0; bx * 4 < w; bx++) {
            const u8* b = blocks + (size_t)by * row_bytes + (size_t)bx * bb;
            u8 t[16][4];
            eng_bc_color(f == RSX_TEXFMT_BC1 ? b : b + 8, t, f == RSX_TEXFMT_BC1);
            if (f == RSX_TEXFMT_BC2) {
                for (int i = 0; i < 16; i++) t[i][3] = (u8)(((b[i / 2] >> ((i & 1) * 4)) & 15u) * 17u);
            } else if (f == RSX_TEXFMT_BC3) {
                u8 a[8]; a[0] = b[0]; a[1] = b[1];
                if (a[0] > a[1]) for (int k = 1; k < 7; k++) a[k + 1] = (u8)(((7 - k) * a[0] + k * a[1] + 3) / 7);
                else { for (int k = 1; k < 5; k++) a[k + 1] = (u8)(((5 - k) * a[0] + k * a[1] + 2) / 5);
                       a[6] = 0; a[7] = 255; }
                u64 bits = 0;
                for (int k = 0; k < 6; k++) bits |= (u64)b[2 + k] << (8 * k);
                for (int i = 0; i < 16; i++) t[i][3] = a[(bits >> (3 * i)) & 7u];
            }
            for (u32 i = 0; i < 16; i++) {
                const u32 x = bx * 4 + (i & 3), y = by * 4 + (i >> 2);
                if (x < w && y < h) memcpy(rgba + ((size_t)y * w + x) * 4, t[i], 4);
            }
        }
}

/* PS3_MODS_DUMP: level 0 of the texture with this key, decoded (in
 * g.tex_staging, laid out as `tl` says), as <dir>/<key>.png -- once a key. */
static void eng_texmod_dump(u64 key, u32 location, u32 offset, u32 fmt, u32 w, u32 h,
                            const rsx_tex_layout* tl)
{
    if (!s_mods.dump_dir[0] || !key) return;
    if (s_mods.dumped_n * 2u + 2u > s_mods.dumped_size) {
        if (s_mods.dumped_size >= (1u << 20)) return;          /* a million: enough */
        const u32 size = s_mods.dumped_size ? s_mods.dumped_size * 2u : 4096u;
        u64* nd = (u64*)calloc(size, sizeof *nd);
        if (!nd) return;
        for (u32 i = 0; i < s_mods.dumped_size; i++)
            if (s_mods.dumped[i]) {
                u32 p = (u32)(s_mods.dumped[i] ^ (s_mods.dumped[i] >> 32)) & (size - 1u);
                while (nd[p]) p = (p + 1) & (size - 1u);
                nd[p] = s_mods.dumped[i];
            }
        free(s_mods.dumped); s_mods.dumped = nd; s_mods.dumped_size = size;
    }
    u32 p = (u32)(key ^ (key >> 32)) & (s_mods.dumped_size - 1u);
    for (; s_mods.dumped[p]; p = (p + 1) & (s_mods.dumped_size - 1u))
        if (s_mods.dumped[p] == key) return;
    s_mods.dumped[p] = key;
    s_mods.dumped_n++;
    char path[640];
    snprintf(path, sizeof path, "%s/%016llx.png", s_mods.dump_dir, (unsigned long long)key);
    int ok = 0;
    if (tl->fmt == RSX_TEXFMT_R8G8B8A8) {
        ok = g.be->image_save(g.be->user, path, g.tex_staging, w, h, tl->dst_row_bytes);
    } else {
        u8* rgba = (u8*)calloc((size_t)w * h, 4);
        if (!rgba) return;
        eng_bc_decode(g.tex_staging, tl->dst_row_bytes, w, h, tl->fmt, rgba);
        ok = g.be->image_save(g.be->user, path, rgba, w, h, w * 4u);
        free(rgba);
    }
    if (!ok) return;
    static const char* const fname[] = { "R8", "R8G8", "RGBA8", "DXT1", "DXT3", "DXT5" };
    snprintf(path, sizeof path, "%s/textures.txt", s_mods.dump_dir);
    FILE* ix = fopen(path, "a");
    if (ix) {
        fprintf(ix, "%016llx %4ux%-4u %-5s fmt 0x%02X loc %u off 0x%08X frame %u\n", (unsigned long long)key,
                w, h, (unsigned)tl->fmt < 6u ? fname[tl->fmt] : "?", fmt, location, offset, g.frames);
        fclose(ix);
    }
}

/* One of the title's separate button pictures (rsx_button_icons.c), drawn for
 * the current glyph set: an RGBA8 texture of the picture's own size with a
 * full mip chain when the guest's has mips (as a texture pack's image is
 * made). 0 = keep the original (PlayStation, nothing bound, no memory). */
static u32 eng_button_image_upload(int img, u32 fmt, u32 nlv, u32 remap)
{
    u32 pw = 0, ph = 0;
    rsx_button_icons_image_size(img, &pw, &ph);
    if (!pw || !ph || !eng_staging_reserve(pw * ph * 4u)) return 0;
    if (!rsx_button_icons_image_draw(img, g.tex_staging)) return 0;
    u32 mips = 1;
    if (nlv > 1) { u32 big = pw > ph ? pw : ph; while (big > 1) { big >>= 1; mips++; } }
    const u32 handle = g.be->texture_create(g.be->user, RSX_BE_FMT_R8G8B8A8, pw, ph, mips, 1, remap, fmt);
    if (!handle) return 0;
    pcd_be()->texture_upload(g.be->user, handle, 0, 0, pw, ph, g.tex_staging, pw * 4u, ph);
    u8* cur = NULL; const u8* src = g.tex_staging;
    u32 cw = pw, chh = ph;
    for (u32 lvl = 1; lvl < mips; lvl++) {
        const u32 nw = cw > 1 ? cw / 2 : 1, nh = chh > 1 ? chh / 2 : 1;
        u8* half = (u8*)malloc((size_t)nw * nh * 4);
        if (!half) break;
        eng_rgba_half(src, cw, chh, half, nw, nh);
        free(cur); cur = half; src = half; cw = nw; chh = nh;
        pcd_be()->texture_upload(g.be->user, handle, 0, lvl, cw, chh, src, cw * 4u, chh);
    }
    free(cur);
    return handle;
}

/* Decode a guest texture out of guest memory and hand every face and level to
 * the backend. Returns the backend handle, or 0. */
/* ---- (native/gfx textures, 2026-12-09) PS3_PC_TEXPREP: streamed textures converted ahead ---------------------------
 * Where they come from (one research run, PS3_VRAMWATCH=all, native/gfx Log): an SPU job (the image at 0x7FA100)
 * DMAs a texture's pixels into RSX local memory while its package streams in; when the package is in, the handle's
 * init callbacks (0x2FAFB8, rebuild_slot_list) copy each texture's 11-word descriptor into the material's slots
 * (0x2F902C) -- the very records 0x54B080 binds. inf2_gfx.c hooks 0x2F902C and hands each new descriptor here
 * (rsx_draw_engine_texprep_note, a PPU thread). A background thread hashes the span and converts every level (the
 * de-swizzle and the RSX formats to the PC ones, rsx_texture_decode), hashing again after (bytes that moved meanwhile:
 * not kept). The draw thread, at its first texture bind of a frame, makes cache entries from the converted levels
 * (a per-frame byte budget; never evicting for them) through the normal miss path -- which arms the span and hashes
 * it, so the converted levels are used only if the bytes are still the ones converted. A bind that misses first takes
 * them too (eng_tp_take). Either way the draw thread no longer de-swizzles or converts a streamed texture.
 * PS3_PC_TEXPREP=0: off. PS3_PC_TEXPREP_MB (default 256): converted bytes held at most (the thread waits past it);
 * PS3_PC_TEXPREP_FRAME_MB (default 8): converted bytes the draw thread makes into textures a frame ahead of binds.
 * Paused while texture dumps or the HD pack's maker are on (their own paths read the guest bytes).
 * (hitch20) Texture packs and the HD pack paused it too: with any pack on, every texture the first frame of the world
 * draws (754 of them, 67 MB in one session) was hashed, de-swizzled and uploaded in that one frame. A pack replaces a
 * few textures; it is asked first as before (eng_texture_upload), and whatever it does not replace takes the converted
 * levels. PS3_PC_TEXPREP_PACKS (default 1; 0 = packs pause it as before). */
typedef struct eng_tprep {
    u32 offset, fmt, w, h, levels, pitch, cube, remap;   /* the cache key (location local, depth 1) */
    u32 span, bytes;
    u64 hash;                                            /* eng_texture_content_hash of the span when converted */
    u8* data;                                            /* faces x levels, each dst_row_bytes x rows */
} eng_tprep;
#define TP_REQ_N 8192u   /* a save load notes thousands at once (1024 dropped ~24k in the first flight run) */
#define TP_RDY_N 1024u
#define TP_SEEN_N 8192u
void rsx_tp_lock(void); void rsx_tp_unlock(void); void rsx_tp_wait(void); void rsx_tp_wake(void);   /* rsx_tp_sync.c */
int rsx_tp_thread(void* (*fn)(void*));
static int s_tp_on = -1;                 /* PS3_PC_TEXPREP */
static int s_tp_pause;                   /* the draw thread: packs / HD / dumps on */
static u64 s_tp_cap = 256ull << 20, s_tp_frame_cap = 8ull << 20;
static u32 s_tp_req[TP_REQ_N][8];        /* offset fmt w h levels pitch cube remap */
static u32 s_tp_rh, s_tp_rt;
static eng_tprep* s_tp_rdy[TP_RDY_N];
static u32 s_tp_nrdy;
static u64 s_tp_held;
static u64 s_tp_seen[TP_SEEN_N];         /* descriptors already queued (direct-mapped, racy: a repeat costs one convert) */
/* noted, queued, dropped (queue full), converted, converted MB, moved while converting, made ahead, taken at bind,
 * stale at use (bytes changed), left (cache full / paused) */
static u64 s_tp_st[10];
static const eng_tprep* s_prep_cur;      /* the draw thread's drain: eng_texture_upload takes its levels */
static int s_prep_hit;
#define TP_ADD(i, n) __atomic_fetch_add(&s_tp_st[i], (u64)(n), __ATOMIC_RELAXED)

static void eng_tp_free(eng_tprep* p) { if (p) { free(p->data); free(p); } }

/* (hitch20) PS3_PC_TEXPREP_PACKS */
static int eng_tp_packs(void)
{
    static int on = -1;
    if (__builtin_expect(on < 0, 0)) { const char* e = getenv("PS3_PC_TEXPREP_PACKS"); on = !(e && *e == '0'); }
    return on;
}
/* The draw thread: 1 = conversion ahead stands still (packs / HD / dumps). */
static int eng_tp_paused_now(void)
{
    if (!eng_tp_packs()) return eng_mods_wanted() || rsx_hdtex_on() || rsx_hdtex_make() || eng_texdump_on();
    (void)eng_mods_wanted();                                      /* reads the packs' settings once */
    return s_mods.dump_dir[0] || rsx_hdtex_make() || eng_texdump_on();
}

static eng_tprep* eng_tp_convert(const u32* r)
{
    const u32 offset = r[0], fmt = r[1], w = r[2], h = r[3], levels = r[4], pitch = r[5], cube = r[6];
    rsx_tex_level lv[RSX_MAX_TEXTURE_LEVELS];
    const u32 nlv = rsx_texture_mip_chain(fmt, w, h, levels, pitch, lv);
    if (!nlv || !lv[0].tl.face_bytes) return NULL;
    const u32 span = eng_texture_span(fmt, w, h, levels, pitch, (int)cube);
    if (!span || span > (64u << 20)) return NULL;
    const u32 faces = cube ? 6u : 1u;
    const u32 face_stride = cube ? rsx_texture_cube_face_stride(fmt, w, h, levels, pitch) : 0u;
    u64 bytes = 0;
    for (u32 m = 0; m < nlv; m++) bytes += (u64)lv[m].tl.dst_row_bytes * lv[m].tl.rows;
    bytes *= faces;
    if (!bytes || bytes > (128ull << 20)) return NULL;
    int rd = 0;
    const u64 h0 = eng_texture_content_hash(RSX_LOCATION_LOCAL, offset, span, &rd);
    const u8* src = rd ? eng_guest_ptr(NULL, RSX_LOCATION_LOCAL, offset, span) : NULL;
    if (!src) return NULL;
    eng_tprep* p = (eng_tprep*)malloc(sizeof *p);
    u8* d = (u8*)malloc((size_t)bytes);
    if (!p || !d) { free(p); free(d); return NULL; }
    u8* o = d;
    for (u32 f = 0; f < faces; f++)
        for (u32 m = 0; m < nlv; m++) {
            const rsx_tex_layout* tl = &lv[m].tl;
            rsx_texture_decode(o, tl->dst_row_bytes, src + (size_t)f * face_stride + lv[m].offset, lv[m].w, lv[m].h,
                               tl, rsx_texture_argb_is_rgba());
            o += (size_t)tl->dst_row_bytes * tl->rows;
        }
    const u64 h1 = eng_texture_content_hash(RSX_LOCATION_LOCAL, offset, span, &rd);
    if (!rd || h1 != h0) { free(p); free(d); TP_ADD(5, 1); return NULL; }   /* still being written */
    p->offset = offset; p->fmt = fmt; p->w = w; p->h = h; p->levels = levels; p->pitch = pitch; p->cube = cube;
    p->remap = r[7]; p->span = span; p->bytes = (u32)bytes; p->hash = h0; p->data = d;
    TP_ADD(3, 1); TP_ADD(4, bytes);
    return p;
}

static void* eng_tp_worker(void* arg)
{
    (void)arg;
    for (;;) {
        u32 r[8];
        rsx_tp_lock();
        while (s_tp_rh == s_tp_rt || s_tp_held >= s_tp_cap || s_tp_nrdy >= TP_RDY_N)
            rsx_tp_wait();
        memcpy(r, s_tp_req[s_tp_rh % TP_REQ_N], sizeof r);
        s_tp_rh++;
        rsx_tp_unlock();
        eng_tprep* p = __atomic_load_n(&s_tp_pause, __ATOMIC_RELAXED) ? NULL : eng_tp_convert(r);
        if (!p) continue;
        rsx_tp_lock();
        s_tp_rdy[s_tp_nrdy++] = p;       /* room: checked above, and only this thread adds */
        s_tp_held += p->bytes;
        rsx_tp_unlock();
    }
    return NULL;
}

static int eng_tp_on(void)
{
    int on = __atomic_load_n(&s_tp_on, __ATOMIC_ACQUIRE);
    if (__builtin_expect(on >= 0, 1)) return on;
    rsx_tp_lock();
    if (s_tp_on < 0) {
        const char* e = getenv("PS3_PC_TEXPREP");
        on = !(e && *e == '0');
        { const char* m = getenv("PS3_PC_TEXPREP_MB"); if (m && *m) s_tp_cap = (u64)atol(m) << 20; }
        { const char* m = getenv("PS3_PC_TEXPREP_FRAME_MB"); if (m && *m) s_tp_frame_cap = (u64)atol(m) << 20; }
        if (!s_tp_cap) on = 0;
        if (on) {
            if (!rsx_tp_thread(eng_tp_worker)) on = 0;
        }
        fprintf(stderr, "[texprep] streamed textures converted ahead on a background thread (PS3_PC_TEXPREP): %s, hold %llu MB, %llu MB a frame made ahead" "\n",
                on ? "on" : "off", (unsigned long long)(s_tp_cap >> 20), (unsigned long long)(s_tp_frame_cap >> 20));
        __atomic_store_n(&s_tp_on, on, __ATOMIC_RELEASE);
    }
    on = s_tp_on;
    rsx_tp_unlock();
    return on;
}

/* (a PPU thread: inf2_gfx.c's 0x2F902C hook) one texture descriptor copied into a material slot: the 11 words as
 * 0x54B080 sends them -- offset, format, address, control0, control1 (remap), filter, image rect, border, control3
 * (pitch | depth << 20), control2, 0x1D00 */
void rsx_draw_engine_texprep_note(const uint32_t* d)
{
    if (!eng_tp_on() || __atomic_load_n(&s_tp_pause, __ATOMIC_RELAXED)) return;
    TP_ADD(0, 1);
    const u32 fw = d[1];
    if ((fw & 3u) == 2u) return;                                  /* main memory: not a streamed texture */
    const u32 cube = (fw >> 2) & 1u, dim = (fw >> 4) & 0xFu;
    if (dim == 3u && !cube) return;                               /* volumes: their own path */
    const u32 w = d[6] >> 16, h = d[6] & 0xFFFFu;
    if (!w || !h || w > ENG_MAX_TEX_DIM || h > ENG_MAX_TEX_DIM || (u64)w * h < 64u * 64u) return;   /* small: cheap anyway */
    u64 sig = ((u64)d[0] << 32) ^ ((u64)fw * 0x9E3779B97F4A7C15ull) ^ ((u64)d[6] << 7) ^ ((u64)d[8] << 19) ^ (u64)(d[4] & 0x1FFFFu);
    sig ^= sig >> 31; sig *= 0xBF58476D1CE4E5B9ull; sig ^= sig >> 29; if (!sig) sig = 1;
    u64* slot = &s_tp_seen[sig & (TP_SEEN_N - 1u)];
    if (__atomic_load_n(slot, __ATOMIC_RELAXED) == sig) return;
    __atomic_store_n(slot, sig, __ATOMIC_RELAXED);
    rsx_tp_lock();
    if (s_tp_rt - s_tp_rh >= TP_REQ_N) { rsx_tp_unlock(); TP_ADD(2, 1); __atomic_store_n(slot, 0, __ATOMIC_RELAXED); return; }
    u32* r = s_tp_req[s_tp_rt % TP_REQ_N];
    r[0] = d[0]; r[1] = (fw >> 8) & 0xFFu; r[2] = w; r[3] = h; r[4] = fw >> 16; r[5] = d[8] & 0xFFFFFu; r[6] = cube;
    r[7] = d[4] & 0x1FFFFu;
    s_tp_rt++;
    rsx_tp_wake();
    rsx_tp_unlock();
    TP_ADD(1, 1);
}

/* (the draw thread) the converted levels of exactly this texture, out of the ready list; the caller frees them */
static eng_tprep* eng_tp_take(u32 offset, u32 fmt, u32 w, u32 h, u32 levels, u32 pitch, u32 cube, u32 remap)
{
    eng_tprep* p = NULL;
    rsx_tp_lock();
    for (u32 i = 0; i < s_tp_nrdy; i++) {
        eng_tprep* q = s_tp_rdy[i];
        if (q->offset == offset && q->fmt == fmt && q->w == w && q->h == h && q->levels == levels &&
            q->pitch == pitch && q->cube == cube && q->remap == remap) {
            p = q; s_tp_rdy[i] = s_tp_rdy[--s_tp_nrdy]; s_tp_held -= p->bytes;
            rsx_tp_wake();
            break;
        }
    }
    rsx_tp_unlock();
    return p;
}

/* (eng_texture_upload, the generic 2D / cube path) a new texture from converted levels instead of decoding: the
 * drain's record (s_prep_cur) or one taken from the ready list for this miss, if its bytes are the ones the caller
 * just hashed. 0 = decode as before. */
static u32 eng_tp_upload(u32 location, u32 offset, u32 fmt, u32 w, u32 h, u32 levels, u32 pitch, int cube, u32 remap,
                         u32 nlv, const rsx_tex_level* lv)
{
    if (s_tp_on <= 0 || location != RSX_LOCATION_LOCAL || !s_upload_hash_ok) return 0;
    if (!cube && lv[0].tl.fmt == RSX_TEXFMT_R8G8B8A8 && w == 512u && h == 256u) return 0;   /* the prompt atlas */
    eng_tprep* own = NULL;
    const eng_tprep* p = s_prep_cur;
    if (!p) {
        if (!__atomic_load_n(&s_tp_nrdy, __ATOMIC_RELAXED)) return 0;
        p = own = eng_tp_take(offset, fmt, w, h, levels, pitch, (u32)(cube != 0), remap);
        if (!p) return 0;
    }
    u32 handle = 0;
    if (p->offset == offset && p->fmt == fmt && p->w == w && p->h == h && p->levels == levels && p->pitch == pitch &&
        p->cube == (u32)(cube != 0) && p->remap == remap && p->hash == s_upload_hash) {
        const u32 faces = cube ? 6u : 1u;
        u64 need = 0;
        for (u32 m = 0; m < nlv; m++) need += (u64)lv[m].tl.dst_row_bytes * lv[m].tl.rows;
        if (need * faces == p->bytes &&
            (handle = g.be->texture_create(g.be->user, eng_texfmt(lv[0].tl.fmt), w, h, nlv, faces, remap, fmt)) != 0) {
            const u8* s = p->data;
            for (u32 f = 0; f < faces; f++)
                for (u32 m = 0; m < nlv; m++) {
                    const rsx_tex_layout* tl = &lv[m].tl;
                    pcd_be()->texture_upload(g.be->user, handle, f, m, lv[m].w, lv[m].h, s, tl->dst_row_bytes, tl->rows);
                    s += (size_t)tl->dst_row_bytes * tl->rows;
                }
            if (own) TP_ADD(7, 1); else s_prep_hit = 1;
        }
    }
    if (own) { if (!handle) TP_ADD(8, 1); eng_tp_free(own); }
    return handle;
}

static u32 eng_texture_upload(u32 location, u32 offset, u32 fmt, u32 w, u32 h,
                              u32 levels, u32 pitch, int cube, u32 remap, u32 depth)
{
    rsx_tex_level lv[RSX_MAX_TEXTURE_LEVELS];
    const u32 nlv = rsx_texture_mip_chain(fmt, w, h, levels, pitch, lv);
    s_upload_atlas = 0;
    s_upload_modded = 0;
    s_upload_hd = 0;
    if (!nlv || !lv[0].tl.face_bytes) return 0;
    /* A volume: every slice of every level decoded and uploaded on its own.
     * inFAMOUS 2's occlusion volumes read an 8x8x8 cone LUT; uploaded as its
     * first slice and sampled in 2D it darkened whole boxes round every prop. */
    if (depth > 1 && !cube && g.be->texture_create_3d && g.be->texture_upload_3d &&
        !lv[0].tl.compressed && lv[0].tl.bytes_per_texel) {
        const u32 span = eng_texture_span_3d(fmt, w, h, depth, levels, pitch);
        const u8* src = eng_guest_ptr(NULL, location, offset, span);
        if (!src) return 0;
        const u32 handle = g.be->texture_create_3d(g.be->user, eng_texfmt(lv[0].tl.fmt),
                                                   w, h, depth, nlv, remap, fmt);
        if (!handle) return 0;
        const u8* level_src = src;
        u32 d = depth;
        for (u32 m = 0; m < nlv; m++) {
            const rsx_tex_layout* tl = &lv[m].tl;
            const u32 lin_bytes = tl->swizzled ? tl->row_bytes * tl->rows : 0u;
            if (!eng_staging_reserve(tl->dst_row_bytes * tl->rows + lin_bytes)) {
                pcd_be()->texture_release(g.be->user, handle);
                return 0;
            }
            for (u32 z = 0; z < d; z++) {
                if (tl->swizzled) {
                    u8* lin = g.tex_staging + tl->dst_row_bytes * tl->rows;
                    eng_deswizzle_3d_slice(lin, level_src, lv[m].w, lv[m].h, d, z, tl->bytes_per_texel);
                    rsx_tex_layout ltl = *tl; ltl.swizzled = 0;
                    rsx_texture_decode(g.tex_staging, tl->dst_row_bytes, lin, lv[m].w, lv[m].h,
                                       &ltl, rsx_texture_argb_is_rgba());
                } else {
                    rsx_texture_decode(g.tex_staging, tl->dst_row_bytes,
                                       level_src + (size_t)z * tl->face_bytes, lv[m].w, lv[m].h,
                                       tl, rsx_texture_argb_is_rgba());
                }
                pcd_be()->texture_upload_3d(g.be->user, handle, z, m, lv[m].w, lv[m].h,
                                        g.tex_staging, tl->dst_row_bytes);
            }
            level_src += (size_t)tl->face_bytes * d;
            if (d > 1) d >>= 1;
        }
        return handle;
    }
    const u32 faces = cube ? 6u : 1u;
    const u32 face_stride = cube
        ? rsx_texture_cube_face_stride(fmt, w, h, levels, pitch) : 0u;
    const u32 span = eng_texture_span(fmt, w, h, levels, pitch, cube);
    const u8* src = eng_guest_ptr(NULL, location, offset, span);
    if (!src) return 0;

    /* (hdtex) the HD texture pack: an original BC texture in 2D, read in normalised coordinates, of a sensible size,
     * loaded while the GPU is not short of video memory -- or, on the pack maker's PC, staged (rsx_hdtex.h) */
    const rsx_texfmt hd_tf = lv[0].tl.fmt;
    const int hd_want = !cube && !s_upload_into && depth <= 1 && (rsx_hdtex_on() || rsx_hdtex_make()) &&
                        (hd_tf == RSX_TEXFMT_BC1 || hd_tf == RSX_TEXFMT_BC2 || hd_tf == RSX_TEXFMT_BC3) &&
                        !(fmt & 0x40u) && w >= 16u && h >= 16u && w <= 1024u && h <= 1024u &&
                        !__atomic_load_n(&s_tex_pressure_bytes, __ATOMIC_RELAXED);
    /* Texture packs and their dump (PS3_MODS, PS3_MODS_DUMP), by content. */
    u64 mod_key = 0;
    if (!cube && !s_upload_into && (eng_mods_wanted() || hd_want)) {
        const rsx_texfmt tf = lv[0].tl.fmt;
        if (tf == RSX_TEXFMT_R8G8B8A8 || tf == RSX_TEXFMT_BC1 || tf == RSX_TEXFMT_BC2 || tf == RSX_TEXFMT_BC3) {
            if (s_upload_hash_ok) {
                mod_key = eng_texmod_key(s_upload_hash, fmt, w, h);   /* the caller's hash of this span */
            } else {
                int readable = 0;
                const u64 content = eng_texture_content_hash(location, offset, span, &readable);
                if (readable) mod_key = eng_texmod_key(content, fmt, w, h);
            }
        }
        if (mod_key && s_mods.on) {
            const u64 mt0 = ps3_ft_now();
            const u32 hnd = eng_texmod_apply(mod_key, fmt, w, h, nlv, remap);
            if (hnd) { g_rsx_hattr.mod_n++; g_rsx_hattr.mod_ns += ps3_ft_now() - mt0; }
            if (hnd) {
                s_upload_modded = 1;
                if (s_mods.dump_dir[0] && eng_staging_reserve(lv[0].tl.dst_row_bytes * lv[0].tl.rows)) {
                    rsx_texture_decode(g.tex_staging, lv[0].tl.dst_row_bytes, src + lv[0].offset,
                                       lv[0].w, lv[0].h, &lv[0].tl, rsx_texture_argb_is_rgba());
                    eng_texmod_dump(mod_key, location, offset, fmt, w, h, &lv[0].tl);
                }
                return hnd;
            }
        }
    }

    /* The title's separate button pictures (the context-action diamond, the
     * powers menu's tabs): known by their level-0 blocks (a 32x32 / 64x64
     * DXT1/DXT5 alone pays for a hash of 512-4096 bytes) and, unless the
     * glyph set is PlayStation's, drawn again instead of uploaded. Flagged
     * like the atlas, so another controller, mode or binding re-uploads them.
     * Redrawing in place (s_upload_into: no texture to be had) is not done
     * for them: the old one may be the RGBA8 picture -- kept until the next
     * change. */
    if (!cube && depth <= 1 && w == h && (w == 32u || w == 64u) &&
        (lv[0].tl.fmt == RSX_TEXFMT_BC1 || lv[0].tl.fmt == RSX_TEXFMT_BC3)) {
        const int img = rsx_button_icons_image(fmt, w, h, src + lv[0].offset, lv[0].tl.face_bytes);
        if (img) {
            s_upload_atlas = img > PS3_BTNIMG_COUNT ? 2 : 1;
            if (s_upload_into) return 0;
            const u32 hnd = eng_button_image_upload(img, fmt, nlv, remap);
            if (hnd) return hnd;
        }
    }

    if (hd_want && rsx_hdtex_on() && mod_key && !s_upload_atlas) {   /* (hdtex) the pack has it, in RAM (never waits) */
        rsx_hdtex_img im;
        if (rsx_hdtex_take(mod_key, &im)) {   /* borrowed: no free */
            /* this card's largest side: start lower in the chain (one pack for every PC); no gain left: the original */
            const u32 cap = rsx_hdtex_max_side(), bs = im.bc == 1 ? 8u : 16u;
            u32 l0 = 0, lw = im.w, lh = im.h;
            while (l0 + 1u < im.levels && (lw > cap || lh > cap)) { lw = lw > 1u ? lw / 2u : 1u; lh = lh > 1u ? lh / 2u : 1u; l0++; }
            const u32 scale = lw / w;
            const u32 hl = nlv > 1u ? im.levels - l0 : 1u;
            /* (GitHub #153 #159) the frame's HD upload budget: past it (and not the frame's first), the original now
             * and the HD version a frame or two later (the key back on the drain list) */
            u32 hd_bytes = 0;
            for (u32 l = 0, bw = lw, bh = lh; l < hl; l++) {
                hd_bytes += ((bw + 3u) / 4u) * bs * ((bh + 3u) / 4u);
                bw = bw > 1u ? bw / 2u : 1u; bh = bh > 1u ? bh / 2u : 1u;
            }
            const u32 budget = rsx_hdtex_frame_budget();
            const int fits = lw <= cap && lh <= cap && scale >= 2u && lh / h == scale;
            const int later = fits && budget && s_hd_frame_used && s_hd_frame_used + hd_bytes > budget;
            if (later) { rsx_hdtex_later(mod_key); s_hd_later_n++; }
            if (fits && !later) {
                s_hd_frame_used += hd_bytes; s_hd_up_n++;
                const u32 hh = g.be->texture_create(g.be->user, im.bc == 1 ? RSX_BE_FMT_BC1 : RSX_BE_FMT_BC3,
                                                    lw, lh, hl, 1, remap, fmt);
                if (hh) {
                    for (u32 l = 0; l < hl; l++) {
                        pcd_be()->texture_upload(g.be->user, hh, 0, l, lw, lh, im.data + im.off[l0 + l], ((lw + 3u) / 4u) * bs, (lh + 3u) / 4u);
                        lw = lw > 1u ? lw / 2u : 1u; lh = lh > 1u ? lh / 2u : 1u;
                    }
                    s_upload_hd = (int)(scale > 255u ? 255u : scale);
                    return hh;
                }
            }
        }
    }
    const int hd_ask = hd_want && mod_key && !s_upload_atlas && rsx_hdtex_needs(mod_key);
    if (!s_upload_into && !hd_ask && (!mod_key || (eng_tp_packs() && !s_mods.dump_dir[0])) && depth <= 1 &&
        !eng_texdump_on()) {                                      /* (PS3_PC_TEXPREP) converted ahead; no pack replaced it above */
        const u32 ph = eng_tp_upload(location, offset, fmt, w, h, levels, pitch, cube, remap, nlv, lv);
        if (ph) return ph;
    }
    const u32 handle = s_upload_into ? s_upload_into
                     : g.be->texture_create(g.be->user, eng_texfmt(lv[0].tl.fmt),
                                            w, h, nlv, faces, remap, fmt);
    if (!handle) return 0;

    for (u32 f = 0; f < faces; f++) {
        const u8* face = src + (size_t)f * face_stride;
        for (u32 m = 0; m < nlv; m++) {
            const rsx_tex_layout* tl = &lv[m].tl;
            if (!eng_staging_reserve(tl->dst_row_bytes * tl->rows)) {
                if (!s_upload_into) pcd_be()->texture_release(g.be->user, handle);
                return 0;
            }
            rsx_texture_decode(g.tex_staging, tl->dst_row_bytes,
                               face + lv[m].offset, lv[m].w, lv[m].h, tl,
                               rsx_texture_argb_is_rgba());
            if (f == 0 && m == 0) {
                eng_texdump(location, offset, fmt, w, h, tl, mod_key);
                if (mod_key) eng_texmod_dump(mod_key, location, offset, fmt, w, h, tl);
                if (hd_ask) {   /* (hdtex) the pack maker's PC: staged once for the AI (rsx_hdtex.h) */
                    u8* rgba = (u8*)malloc((size_t)w * h * 4u);
                    if (rgba) {
                        eng_bc_decode(g.tex_staging, tl->dst_row_bytes, w, h, tl->fmt, rgba);
                        rsx_hdtex_request(mod_key, rgba, w, h, nlv > 1u);
                        free(rgba);
                    }
                }
                /* The button-prompt atlas: redrawn for the controller in use
                 * (one 512x256 ARGB compare for anything else). */
                if (!cube && tl->fmt == RSX_TEXFMT_R8G8B8A8 && w == 512u && h == 256u)
                    s_upload_atlas = rsx_button_icons_upload(fmt, w, h, nlv, g.tex_staging, tl->dst_row_bytes);
            }
            pcd_be()->texture_upload(g.be->user, handle, f, m, lv[m].w, lv[m].h,
                                 g.tex_staging, tl->dst_row_bytes, tl->rows);
        }
    }
    return handle;
}

/* The cache slot for a texture unit's bytes, keyed on where they are and what
 * the registers say they are. An already-cached entry is re-hashed at most
 * once per presented frame and re-decoded when the guest changed it, which is
 * what makes an animated UI or a video texture update at all. A miss with the
 * cache full evicts the least recently used entry rather than returning
 * nothing: returning white "made the recovered orphanage render as flat
 * green/black geometry" (rsx_live_draw.c:2326-2334). */
/* Open-addressed index over g.textures (value = entry index + 1): a bind
 * used to scan the whole cache, per draw and per unit. Rebuilt whenever an
 * entry is added or replaced, which is rare once the cache is warm. */
#define ENG_TIDX_SIZE (ENG_MAX_TEXTURES * 4u)
static u32 s_tidx[ENG_TIDX_SIZE];
static inline u32 eng_tkey(u32 location, u32 offset, u32 fmt, u32 w, u32 h,
                           u32 pitch, u32 remap, u32 cube, u32 depth)
{
    u64 k = ((u64)offset << 3) ^ location ^ ((u64)fmt << 40) ^ ((u64)w << 20)
          ^ ((u64)h << 52) ^ ((u64)pitch << 28) ^ ((u64)remap * 0x9E3779B97F4A7C15ull) ^ cube
          ^ ((u64)depth << 44);
    k ^= k >> 33; k *= 0xFF51AFD7ED558CCDull; k ^= k >> 33;
    return (u32)k & (ENG_TIDX_SIZE - 1u);
}
static inline u32 eng_tkey_of(const eng_texture* e)
{
    return eng_tkey(e->location, e->offset, e->format, e->width, e->height,
                    e->pitch, e->remap, e->cubemap, e->depth);
}
static u32 s_tex_tgen = 1;   /* (rsx-vtx) PS3RECOMP_ENG_TEX_MEMO: moves with every index change */
/* (fastdraw, PS3RECOMP_ENG_DELTA_STATS=2) texture binds through the memo / the
 * probe, pipeline lookups / texture-mask cache hits / key memo hits, counted
 * here and charged to the draw's path by sink_end */
static u64 s_dlx_ts[2], s_dlx_pk[3];
/* ... and the pair memo's misses by reason (none recorded, signature, IO remap,
 * entry gone, spans written, stamp; [7]: of the signature misses, the one this
 * index entry had the draw before last) and its refusals to record (no
 * signature, entry not tracked, no spans, more than two spans, tracking mode,
 * span too long; [7]: spans of the refused, summed) */
static u64 s_dlx_pm[8], s_dlx_pn[8];
static u64 s_dlx_psig[2][16384];   /* the last two signatures noted per index entry (ENG_IC_SIZE) */
/* (fastdraw) PS3RECOMP_FASTDRAW2 (default 1; 0 = round 1 exactly): the pair
 * memo's ways in use (ENG_PAIR_WAYS, or 1) and the way eng_pair_try's hit came
 * from; s_fd_verify / the counters are rsx_draw_fast.inc's (tentative here). */
#define ENG_PAIR_WAYS 4u
static u32 s_pair_ways = 1u, s_pair_way;
static int s_fd_verify;
static struct { u64 way0, wayn, miss, vchk, vdiff; } s_fd2n;
static void fd2_pair_vfail(const char* what)
{
    s_fd2n.vdiff++;
    static u32 n;
    if (n++ >= 64u && (n & 1023u)) return;
    fprintf(stderr, "[fastdraw-verify] pair memo #%u: a way past the first was wrong (%s)\n", n, what);
}
static void eng_tidx_rebuild(void)
{
    s_tex_tgen++;
    memset(s_tidx, 0, sizeof s_tidx);
    for (u32 i = 0; i < g.n_textures; i++) {
        u32 p = eng_tkey_of(&g.textures[i]);
        while (s_tidx[p]) p = (p + 1) & (ENG_TIDX_SIZE - 1u);
        s_tidx[p] = i + 1;
    }
}
/* (perf) One entry in or out of the index, instead of a rebuild per cache
 * miss: with 4096 entries a rebuild is a 64 KB clear and 4096 inserts, paid for
 * every one of the hundreds of textures a new area brings in one frame.
 * Linear probing; removal shifts the probe run back over the hole, so no
 * tombstones. g.textures[i] must hold the key being inserted / removed. */
static void eng_tidx_insert(u32 i)
{
    s_tex_tgen++;
    u32 p = eng_tkey_of(&g.textures[i]);
    while (s_tidx[p]) p = (p + 1) & (ENG_TIDX_SIZE - 1u);
    s_tidx[p] = i + 1;
}
static void eng_tidx_remove(u32 i)
{
    s_tex_tgen++;
    const u32 mask = ENG_TIDX_SIZE - 1u;
    u32 p = eng_tkey_of(&g.textures[i]);
    while (s_tidx[p] && s_tidx[p] != i + 1) p = (p + 1) & mask;
    if (!s_tidx[p]) { eng_tidx_rebuild(); return; }     /* not indexed: cannot happen; stay exact */
    u32 hole = p;
    for (u32 q = (p + 1) & mask; s_tidx[q]; q = (q + 1) & mask) {
        const u32 home = eng_tkey_of(&g.textures[s_tidx[q] - 1]);
        /* the entry at q may fill the hole if the hole is on its probe path,
         * i.e. no further from its home slot than q is */
        if (((q - home) & mask) >= ((q - hole) & mask)) { s_tidx[hole] = s_tidx[q]; hole = q; }
    }
    s_tidx[hole] = 0;
}
/* PS3RECOMP_ENG_TEXCACHE=<n>: entries the texture cache keeps before it evicts
 * (64..RSX_DRAW_ENGINE_TEXTURE_CACHE, which is the default; 1024 = the size
 * before 2026-11-09). Read once. */
static u32 eng_tex_cap(void)
{
    static u32 cap;
    if (__builtin_expect(!cap, 0)) {
        const char* e = getenv("PS3RECOMP_ENG_TEXCACHE");
        long v = (e && *e) ? atol(e) : (long)ENG_MAX_TEXTURES;
        if (v < 64) v = 64;
        if (v > (long)ENG_MAX_TEXTURES) v = (long)ENG_MAX_TEXTURES;
        cap = (u32)v;
        fprintf(stderr, "[rsx engine] texture cache: %u entries (PS3RECOMP_ENG_TEXCACHE)\n", cap);
    }
    return cap;
}

/* ---- (lowend) the texture cache's size in bytes ----------------------------
 * The cache above is capped by entries (4096) and keeps every texture until
 * then, also those of streets long left behind: ~120 MB of guest bytes after a
 * minute's walk in New Marais (in 16 MB blocks: ~300 MB of video memory), more
 * over a long session. A small card (2 GB, integrated graphics) wants a
 * ceiling; past the budget Windows pages video memory to system memory, which
 * shows as heavy frame drops. PS3RECOMP_ENG_TEXCACHE_MB=<n> (default 0
 * = no byte limit, as before; live): past n MB of textures (their guest
 * bytes, about what they take on the GPU) a new texture first drops the least
 * recently used ones -- only ones no draw has bound for ENG_TEX_STALE frames
 * (5 s at 60 fps), so what the scene uses is never pushed out and nothing is
 * uploaded again and again (above the limit when the scene needs more). At
 * most ENG_TEX_DROP_MAX a miss, so a lowered limit is reached over a few
 * frames. The Vulkan backend lowers it on its own when the GPU's memory is
 * near its budget (rsx_draw_engine_tex_pressure; vk_vram.inc). */
#define ENG_TEX_STALE 300u
#define ENG_TEX_DROP_MAX 64u
static u64 s_tex_bytes;                       /* the entries' acct, summed */
static volatile u64 s_tex_cap_bytes;          /* the setting, 0 = none */
static volatile u64 s_tex_pressure_bytes;     /* the backend's limit, 0 = none */
static u64 s_tex_dropped, s_tex_dropped_bytes;
static int eng_texcache_mb_apply(const char* v)
{
    const long mb = (v && *v) ? atol(v) : 0;
    __atomic_store_n(&s_tex_cap_bytes, mb > 0 ? (u64)mb << 20 : 0ull, __ATOMIC_RELAXED);
    return 1;
}
static inline void eng_tex_account(eng_texture* e)
{
    const u32 want = e->handle ? (e->hd ? e->span * (u32)e->hd * (u32)e->hd : e->span) : 0u;   /* (hdtex) memory x scale^2 */
    s_tex_bytes += (u64)want - (u64)e->acct;
    e->acct = want;
}
/* The limit in effect: the smaller of the setting and the backend's. */
static inline u64 eng_tex_limit(void)
{
    const u64 a = __atomic_load_n(&s_tex_cap_bytes, __ATOMIC_RELAXED);
    const u64 b = __atomic_load_n(&s_tex_pressure_bytes, __ATOMIC_RELAXED);
    return !a ? b : !b ? a : (a < b ? a : b);
}
static void eng_tidx_insert(u32 i);
static void eng_tidx_remove(u32 i);
/* Entry i out of the cache: its texture released (after the frames that use
 * it, as every release), the last entry moved into its place. */
static void eng_tex_drop(u32 i)
{
    eng_texture* e = &g.textures[i];
    const u32 h = e->handle;
    s_tex_dropped++; s_tex_dropped_bytes += e->acct;
    e->handle = 0;
    eng_tex_account(e);
    eng_tidx_remove(i);
    const u32 last = g.n_textures - 1u;
    if (i != last) {
        eng_tidx_remove(last);
        g.textures[i] = g.textures[last];
        g.textures[i].own = 0;                /* (the page map names it by its old place) */
        eng_tidx_insert(i);
    }
    memset(&g.textures[last], 0, sizeof g.textures[last]);
    g.n_textures--;
    g.tv_n = g.tv_at = 0;                     /* (#171) an entry moved: the victim list's indices are stale */
    if (h) pcd_be()->texture_release(g.be->user, h);
}
/* Make room for `need` more bytes under the limit (a miss, before its entry).
 * One pass over the cache picks up to ENG_TEX_DROP_MAX of the least recently
 * used stale entries; the oldest of them go until the room is there, highest
 * index first (eng_tex_drop moves the last entry down: never a pending one).
 * A pass that finds none ends the search for this frame (a miss storm in a
 * scene that needs more than the limit costs one pass, not one per miss). */
static u32 s_tex_novictim_frame = ~0u;
static void eng_tex_make_room(u32 need)
{
    const u64 lim = eng_tex_limit();
    if (!lim || s_tex_bytes + need <= lim || s_tex_novictim_frame == g.frames) return;
    u32 cand[ENG_TEX_DROP_MAX];
    u32 nc = 0;
    for (u32 i = 0; i < g.n_textures; i++) {  /* cand: sorted oldest first */
        const eng_texture* e = &g.textures[i];
        if (!e->handle || e->ws_frame + ENG_TEX_STALE > g.frames || e->icon_atlas) continue;
        if (nc == ENG_TEX_DROP_MAX && e->last_use_serial >= g.textures[cand[nc - 1u]].last_use_serial) continue;
        u32 k = nc < ENG_TEX_DROP_MAX ? nc++ : nc - 1u;
        while (k && g.textures[cand[k - 1u]].last_use_serial > e->last_use_serial) { cand[k] = cand[k - 1u]; k--; }
        cand[k] = i;
    }
    if (!nc) { s_tex_novictim_frame = g.frames; return; }   /* all in use: over the limit, as the scene needs */
    u64 freed = 0;
    u32 take = 0;
    while (take < nc && s_tex_bytes - freed + need > lim) freed += g.textures[cand[take++]].acct;
    for (u32 a = 1; a < take; a++) {          /* highest index first */
        const u32 x = cand[a];
        u32 b = a;
        while (b && cand[b - 1u] < x) { cand[b] = cand[b - 1u]; b--; }
        cand[b] = x;
    }
    for (u32 a = 0; a < take; a++) eng_tex_drop(cand[a]);
}
/* (#171) The entry a miss replaces once the cache is full: the least recently used one, as the scan over all
 * 4096 entries found it on every miss before (~128 KB of the entries read per miss; a street's worth of new
 * textures in one frame -- 100-140 misses while flying over the city -- read the whole table that many times on
 * the frame's own thread). Now one scan keeps the 64 oldest, sorted; later misses take them in order, each still
 * holding the serial it had at the scan (one used since has a newer serial than every entry of the list, so the
 * first one that still matches IS the oldest of the cache: the same choice as the full scan). eng_tex_drop
 * (moves an entry) and a cleared engine (memset of g) start the list again. The entry is left at the head until
 * it is replaced: a failed creation keeps it, and the next miss finds it again, as the scan did.
 * PS3RECOMP_ENG_TEX_LRU_LIST=0: the full scan on every miss, as before. */
static u32 eng_tex_lru_victim(void)
{
    static int on = -1;
    if (__builtin_expect(on < 0, 0)) {
        const char* e = getenv("PS3RECOMP_ENG_TEX_LRU_LIST");
        on = !(e && *e == '0');
        fprintf(stderr, "[rsx engine] texture cache victims: %s (PS3RECOMP_ENG_TEX_LRU_LIST)\n",
                on ? "the 64 oldest per scan, taken in order" : "a scan of the whole cache per miss");
    }
    if (!on) {
        u32 index = 0;
        for (u32 i = 1; i < g.n_textures; i++)
            if (g.textures[i].last_use_serial < g.textures[index].last_use_serial)
                index = i;
        return index;
    }
    for (int pass = 0; pass < 2; pass++) {
        for (; g.tv_at < g.tv_n; g.tv_at++) {
            const u32 i = g.tv_idx[g.tv_at];
            if (i < g.n_textures && g.textures[i].last_use_serial == g.tv_ser[g.tv_at]) return i;
        }
        const u32 cap = (u32)(sizeof g.tv_idx / sizeof g.tv_idx[0]);
        u32 nc = 0;
        for (u32 i = 0; i < g.n_textures; i++) {   /* the cap oldest, oldest first (ties: the lower index first, as the scan) */
            const u64 s = g.textures[i].last_use_serial;
            if (nc == cap && s >= g.tv_ser[nc - 1u]) continue;
            u32 k = nc < cap ? nc++ : nc - 1u;
            while (k && g.tv_ser[k - 1u] > s) { g.tv_idx[k] = g.tv_idx[k - 1u]; g.tv_ser[k] = g.tv_ser[k - 1u]; k--; }
            g.tv_idx[k] = i; g.tv_ser[k] = s;
        }
        g.tv_n = nc; g.tv_at = 0;
    }
    return 0;   /* not reached with entries in the cache */
}
void rsx_draw_engine_tex_stats(unsigned* entries, unsigned long long* bytes)
{
    if (entries) *entries = g.n_textures;
    if (bytes) *bytes = s_tex_bytes;
}
unsigned long long rsx_draw_engine_tex_limit(void) { return eng_tex_limit(); }
void rsx_draw_engine_tex_pressure(unsigned long long limit_bytes)
{
    __atomic_store_n(&s_tex_pressure_bytes, (u64)limit_bytes, __ATOMIC_RELAXED);
}
void rsx_draw_engine_tex_dropped(unsigned long long* n, unsigned long long* bytes)
{
    if (n) *n = s_tex_dropped;
    if (bytes) *bytes = s_tex_dropped_bytes;
}


/* ---- (preload) textures stay in VRAM by their content ----------------------
 * (native/preload, 2026-12-09; the maintainer's order: whatever the game needs stays in RAM or VRAM, never a
 * stutter; memory prepare-ahead-not-on-demand.) The cache above is keyed by the guest address: when the game
 * streams a district out and back in, or moves a texture to another place in its pools, the entry's content hash
 * changes (or the entry is pushed out) and the texture was decoded and uploaded again -- up to 60 ms of a frame in
 * player logs. Now a texture leaving the cache (its address reused by other bytes, or the least recently used entry
 * taken for a new one) is not released: it goes to this store, still in VRAM, keyed by its content hash and
 * everything its picture depends on (format, size, levels, pitch, crossbar remap, cube, depth, span). A new entry,
 * or an entry whose bytes changed, first looks its content up here: found = the same picture, taken back with no
 * decode and no upload (one hash, which the cache computes anyway).
 * Budget: the backend sets it from the card's memory (rsx_draw_engine_tex_resident_cap, vk_vram.inc: the
 * device-local heap less 1.5 GB for the screen targets, the live cache and headroom) and lowers it while the
 * driver's budget is nearly used; past it the store's oldest go first. At most ENG_RES_MAX textures (the backend's
 * object table holds the live cache, the targets and these). Not kept: the button-prompt atlas (redrawn per glyph
 * set), an entry marked for a re-upload (packs / HD switched), and everything when texture packs or HD textures are
 * switched (flushed). The byte limit of the live cache (PS3RECOMP_ENG_TEXCACHE_MB, low VRAM) still releases.
 *   PS3_TEX_RESIDENT=0: off (released as before).
 * Log: "[texres]" every 600 frames while it moves: taken back / kept / dropped, what it holds. */
#define ENG_RES_MAX   6144u
#define ENG_RES_MIN_LIFE 600u            /* frames a content must have lived at its address to be worth keeping */
#define ENG_RES_IDX   16384u                 /* power of two, > 2 x ENG_RES_MAX */
#define ENG_RES_FIFO  (ENG_RES_MAX * 2u)
typedef struct {
    u64 content, key;
    u32 fmt, w, h, levels, pitch, remap, cube, depth, span;
    u32 handle, acct, gen;
    u8  modded, hd, used;
} eng_res;
static eng_res s_res[ENG_RES_MAX];
static u32 s_res_idx[ENG_RES_IDX];            /* slot + 1, 0 = empty */
static u32 s_res_free[ENG_RES_MAX], s_res_nfree;
static u32 s_res_fifo[ENG_RES_FIFO][2];       /* (slot, gen) in the order kept: the oldest go first */
static u32 s_res_fh, s_res_ft;
static u32 s_res_n;
static u64 s_res_bytes;
static volatile u64 s_res_cap = (u64)512 << 20;   /* until the backend says */
static int s_res_on = -1;
static u64 s_res_taken, s_res_kept, s_res_dropped;
u64 g_eng_tex_ident[16384];                   /* (city) by backend handle: eng_res_mix of the picture an entry of this cache has there, 0 = none */
static inline u64 eng_res_mix(u64 content, u32 fmt, u32 w, u32 h, u32 levels, u32 pitch, u32 remap, u32 cube, u32 depth)
{
    u64 k = content ^ 0x9E3779B97F4A7C15ull;
    const u32 v[8] = { fmt, w, h, levels, pitch, remap, cube, depth };
    for (int i = 0; i < 8; i++) { k ^= v[i]; k *= 0xBF58476D1CE4E5B9ull; k ^= k >> 31; }
    return k ? k : 1u;
}
static inline void eng_tex_ident(const eng_texture* e)
{
    if (e->handle && e->handle < sizeof g_eng_tex_ident / sizeof g_eng_tex_ident[0])
        __atomic_store_n(&g_eng_tex_ident[e->handle], e->icon_atlas ? 0u : eng_res_mix(e->content_hash, e->format, e->width, e->height, e->levels, e->pitch, e->remap, e->cubemap, e->depth), __ATOMIC_RELEASE);
}
/* (city, any thread) the same number from a texture's descriptor, as the game keeps it (rsx_draw_engine_texprep_note): what
 * a bind of it now would show. 0 = its memory is not there. id NULL: only the cheap check of a few of its bytes. */
int rsx_draw_engine_tex_identity(const uint32_t d[11], uint64_t* id, uint64_t* sparse)
{
    const u32 loc = (d[1] & 3u) == 2u ? RSX_LOCATION_MAIN : RSX_LOCATION_LOCAL, cube = (d[1] >> 2) & 1u, fmt = (d[1] >> 8) & 0xFFu, levels = d[1] >> 16;
    const u32 w = d[6] >> 16, h = d[6] & 0xFFFFu, pitch = d[8] & 0xFFFFFu, vol = ((d[1] >> 4) & 0xFu) == 3u && !cube;
    const u32 depth = vol && d[8] >> 20 ? d[8] >> 20 : 1u;
    if (!w || !h || w > ENG_MAX_TEX_DIM || h > ENG_MAX_TEX_DIM) return 0;
    const u32 span = depth > 1u ? eng_texture_span_3d(fmt, w, h, depth, levels, pitch) : eng_texture_span(fmt, w, h, levels, pitch, (int)cube);
    int ok = 0;
    if (sparse) { *sparse = eng_texture_sparse_hash(loc, d[0], span, &ok); if (!ok) return 0; }
    if (!id) return 1;
    const u64 c = eng_texture_content_hash(loc, d[0], span, &ok);
    if (!ok) return 0;
    *id = eng_res_mix(c, fmt, w, h, levels, pitch, d[4] & 0x1FFFFu, cube, depth);
    return 1;
}
static int eng_res_enabled(void)
{
    if (__builtin_expect(s_res_on < 0, 0)) {
        const char* e = getenv("PS3_TEX_RESIDENT");
        s_res_on = !(e && *e == '0');
        s_res_nfree = 0;
        for (u32 i = ENG_RES_MAX; i-- > 0;) s_res_free[s_res_nfree++] = i;
        fprintf(stderr, "[texres] %s (PS3_TEX_RESIDENT): textures that leave the cache stay in VRAM by content (up to %u, "
                "the backend's budget)\n", s_res_on ? "on" : "off", ENG_RES_MAX);
    }
    return s_res_on;
}
static void eng_res_unindex(u32 slot)
{
    const u32 mask = ENG_RES_IDX - 1u;
    u32 p = (u32)s_res[slot].key & mask;
    while (s_res_idx[p] && s_res_idx[p] != slot + 1u) p = (p + 1u) & mask;
    if (!s_res_idx[p]) return;
    u32 hole = p;                             /* backward-shift delete (as eng_tidx_remove) */
    for (u32 q = (p + 1u) & mask; s_res_idx[q]; q = (q + 1u) & mask) {
        const u32 home = (u32)s_res[s_res_idx[q] - 1u].key & mask;
        if (((q - home) & mask) >= ((q - hole) & mask)) { s_res_idx[hole] = s_res_idx[q]; hole = q; }
    }
    s_res_idx[hole] = 0;
}
/* A slot out of the store: its texture released (release = 1) or handed to the caller (0). */
static void eng_res_remove(u32 slot, int release)
{
    eng_res* r = &s_res[slot];
    eng_res_unindex(slot);
    if (release && r->handle) { pcd_be()->texture_release(g.be->user, r->handle); s_res_dropped++; }
    s_res_bytes -= r->acct;
    s_res_n--;
    r->handle = 0; r->acct = 0; r->gen++; r->used = 0;
    s_res_free[s_res_nfree++] = slot;
}
static void eng_res_drop_oldest(void)
{
    while (s_res_fh != s_res_ft) {
        const u32 slot = s_res_fifo[s_res_fh][0], gen = s_res_fifo[s_res_fh][1];
        s_res_fh = (s_res_fh + 1u) % ENG_RES_FIFO;
        if (s_res[slot].used && s_res[slot].gen == gen) { eng_res_remove(slot, 1); return; }
    }
}
/* Under the cap again (the backend lowered it). Once a frame. */
static void eng_res_trim(void)
{
    const u64 cap = __atomic_load_n(&s_res_cap, __ATOMIC_RELAXED);
    while (s_res_n && s_res_bytes > cap) eng_res_drop_oldest();
}
static void eng_res_flush(const char* why)
{
    if (why && g.be && g.be->city_stale && pc_city_keep()) g.be->city_stale(g.be->user, ~0u);     /* (city) its textures were made the old way too */
    if (!s_res_n) return;
    const u32 n = s_res_n;
    for (u32 i = 0; i < ENG_RES_MAX && s_res_n; i++) if (s_res[i].used) eng_res_remove(i, 1);
    s_res_fh = s_res_ft = 0;
    if (why) fprintf(stderr, "[texres] %u kept texture(s) released: %s\n", n, why);
}
/* A cache entry's texture leaves the cache: kept here (1), or the caller releases it as before (0). */
static int eng_res_put(const eng_texture* e)
{
    if (!e->handle || e->icon_atlas || e->res_marked || !eng_res_enabled()) return 0;
    /* (native/all) a texture the game rewrites in place (one changed EVERY frame in the suite's routes: 6144 dead
     * copies held, none ever taken back, and 50-400 ms stalls) is not a streamed one: content that lived under
     * ENG_RES_MIN_LIFE frames is released as before */
    if (g.frames - e->res_made < ENG_RES_MIN_LIFE) return 0;
    const u64 cap = __atomic_load_n(&s_res_cap, __ATOMIC_RELAXED);
    const u32 acct = e->acct ? e->acct : e->span;
    if (!cap || acct > cap / 4u) return 0;
    const u64 key = eng_res_mix(e->content_hash, e->format, e->width, e->height, e->levels, e->pitch, e->remap,
                                e->cubemap, e->depth);
    const u32 mask = ENG_RES_IDX - 1u;
    for (u32 p = (u32)key & mask; s_res_idx[p]; p = (p + 1u) & mask) {
        const eng_res* q = &s_res[s_res_idx[p] - 1u];
        if (q->key == key && q->content == e->content_hash) return 0;   /* the same picture is kept already */
    }
    while (s_res_n && (s_res_n >= ENG_RES_MAX || s_res_bytes + acct > cap)) eng_res_drop_oldest();
    if (s_res_n >= ENG_RES_MAX || !s_res_nfree) return 0;
    if ((s_res_ft + 1u) % ENG_RES_FIFO == s_res_fh) {   /* the ring is full of stale pairs: skip past them */
        while (s_res_fh != s_res_ft && !(s_res[s_res_fifo[s_res_fh][0]].used &&
                                         s_res[s_res_fifo[s_res_fh][0]].gen == s_res_fifo[s_res_fh][1]))
            s_res_fh = (s_res_fh + 1u) % ENG_RES_FIFO;
        if ((s_res_ft + 1u) % ENG_RES_FIFO == s_res_fh) eng_res_drop_oldest();
    }
    const u32 slot = s_res_free[--s_res_nfree];
    eng_res* r = &s_res[slot];
    r->content = e->content_hash; r->key = key;
    r->fmt = e->format; r->w = e->width; r->h = e->height; r->levels = e->levels; r->pitch = e->pitch;
    r->remap = e->remap; r->cube = e->cubemap; r->depth = e->depth; r->span = e->span;
    r->handle = e->handle; r->acct = acct; r->modded = e->modded; r->hd = e->hd; r->used = 1;
    u32 p = (u32)key & mask;
    while (s_res_idx[p]) p = (p + 1u) & mask;
    s_res_idx[p] = slot + 1u;
    s_res_fifo[s_res_ft][0] = slot; s_res_fifo[s_res_ft][1] = r->gen;
    s_res_ft = (s_res_ft + 1u) % ENG_RES_FIFO;
    s_res_n++; s_res_bytes += acct; s_res_kept++;
    return 1;
}
/* The kept texture with this content and e's shape into *e (handle, modded, hd): 1 = taken back, no upload. */
static int eng_res_take(eng_texture* e, u64 content)
{
    if (!s_res_n || s_res_on != 1) return 0;
    const u64 key = eng_res_mix(content, e->format, e->width, e->height, e->levels, e->pitch, e->remap, e->cubemap, e->depth);
    const u32 mask = ENG_RES_IDX - 1u;
    for (u32 p = (u32)key & mask; s_res_idx[p]; p = (p + 1u) & mask) {
        const u32 slot = s_res_idx[p] - 1u;
        eng_res* r = &s_res[slot];
        if (r->key != key || r->content != content || r->fmt != e->format || r->w != e->width || r->h != e->height ||
            r->levels != e->levels || r->pitch != e->pitch || r->remap != e->remap || r->cube != e->cubemap ||
            r->depth != e->depth || r->span != e->span)
            continue;
        /* (hdtex) an HD version may have come since it was kept: made again then (the pack's path decides) */
        if (!r->hd && rsx_hdtex_on() && eng_hd_candidate(e)) { eng_res_remove(slot, 1); return 0; }
        e->handle = r->handle; e->modded = r->modded; e->hd = r->hd; e->icon_atlas = 0; e->res_marked = 0;
        eng_res_remove(slot, 0);
        s_res_taken++;
        return 1;
    }
    return 0;
}
/* Once a frame (eng_mods_poll): under the cap, and the log line. */
static void eng_res_frame(void)
{
    static u32 frames;
    static u64 pt, pk, pd;
    if (s_res_on != 1) return;
    eng_res_trim();
    if (++frames < 600u) return;
    frames = 0;
    if (s_res_taken == pt && s_res_kept == pk && s_res_dropped == pd) return;
    fprintf(stderr, "[texres] last 600 frames: %llu taken back (no decode/upload), %llu kept, %llu dropped (budget) | "
            "holds %u textures, %llu of %llu MB\n", (unsigned long long)(s_res_taken - pt),
            (unsigned long long)(s_res_kept - pk), (unsigned long long)(s_res_dropped - pd), s_res_n,
            (unsigned long long)(s_res_bytes >> 20), (unsigned long long)(__atomic_load_n(&s_res_cap, __ATOMIC_RELAXED) >> 20));
    pt = s_res_taken; pk = s_res_kept; pd = s_res_dropped;
}
void rsx_draw_engine_tex_resident_cap(unsigned long long bytes)
{
    __atomic_store_n(&s_res_cap, (u64)bytes, __ATOMIC_RELAXED);
}
void rsx_draw_engine_tex_resident_stats(unsigned* n, unsigned long long* bytes)
{
    if (n) *n = s_res_n;
    if (bytes) *bytes = s_res_bytes;
}

static u32 eng_texture_slot_impl(u32 location, u32 offset, u32 fmt, u32 w, u32 h,
                                 u32 levels, u32 pitch, int cube, u32 remap, u32 depth);

/* (PS3_PC_TEXPREP, the draw thread, its first texture bind of a frame) converted textures into the cache ahead of
 * their binds, up to the frame's byte budget: through the normal lookup (a new entry arms and hashes the span; an
 * entry already there re-checks its bytes) with s_prep_cur set, so eng_texture_upload takes the converted levels. */
static void eng_tp_drain(void)
{
    const int pause = eng_tp_paused_now();
    if (pause != s_tp_pause) __atomic_store_n(&s_tp_pause, pause, __ATOMIC_RELAXED);
    u64 used = 0;
    for (u32 n = 0; n < 64u && (pause || used < s_tp_frame_cap); n++) {
        eng_tprep* p = NULL;
        rsx_tp_lock();
        if (s_tp_nrdy) { p = s_tp_rdy[0]; s_tp_rdy[0] = s_tp_rdy[--s_tp_nrdy]; s_tp_held -= p->bytes; rsx_tp_wake(); }
        rsx_tp_unlock();
        if (!p) break;
        int there = 0;
        for (u32 q = eng_tkey(RSX_LOCATION_LOCAL, p->offset, p->fmt, p->w, p->h, p->pitch, p->remap, p->cube, 1u);
             s_tidx[q]; q = (q + 1) & (ENG_TIDX_SIZE - 1u)) {
            const eng_texture* e = &g.textures[s_tidx[q] - 1];
            if (e->location == RSX_LOCATION_LOCAL && e->offset == p->offset && e->format == p->fmt && e->width == p->w &&
                e->height == p->h && e->pitch == p->pitch && e->remap == p->remap && e->cubemap == p->cube && e->depth == 1u) { there = 1; break; }
        }
        const u64 lim = eng_tex_limit();
        if (pause || (!there && (g.n_textures >= eng_tex_cap() || (lim && s_tex_bytes + p->span > lim)))) {
            TP_ADD(9, 1); eng_tp_free(p); continue;                  /* left to its bind (never evicts for a guess) */
        }
        const u32 n_mod = s_mods.applied, n_hd = s_hd_up_n;
        s_prep_cur = p; s_prep_hit = 0;
        (void)eng_texture_slot_impl(RSX_LOCATION_LOCAL, p->offset, p->fmt, p->w, p->h, p->levels, p->pitch,
                                    (int)p->cube, p->remap, 1u);
        s_prep_cur = NULL;
        if (s_prep_hit || s_mods.applied != n_mod || s_hd_up_n != n_hd) { TP_ADD(6, 1); used += p->bytes; }   /* (hitch20) a pack's picture is made ahead as well */
        else if (!there) TP_ADD(8, 1);                              /* bytes changed since: the normal decode ran */
        eng_tp_free(p);
    }
}
static void eng_tp_report(void)
{
    if (s_tp_on <= 0 || g.frames % 600u) return;
    static u64 last;
    const u64 noted = __atomic_load_n(&s_tp_st[0], __ATOMIC_RELAXED);
    if (noted == last) return;
    last = noted;
    u64 v[10]; for (int i = 0; i < 10; i++) v[i] = __atomic_load_n(&s_tp_st[i], __ATOMIC_RELAXED);
    fprintf(stderr, "[texprep] frame %u: %llu descriptors noted, %llu queued, %llu converted (%llu MB) on the worker;"
                    " %llu made ahead, %llu taken at a bind; %llu moved while converting, %llu stale at use, %llu left to the bind,"
                    " %llu dropped (queue full); holding %u (%llu MB)%s" "\n",
            g.frames, (unsigned long long)v[0], (unsigned long long)v[1], (unsigned long long)v[3], (unsigned long long)(v[4] >> 20),
            (unsigned long long)v[6], (unsigned long long)v[7], (unsigned long long)v[5], (unsigned long long)v[8],
            (unsigned long long)v[9], (unsigned long long)v[2], __atomic_load_n(&s_tp_nrdy, __ATOMIC_RELAXED),
            (unsigned long long)(__atomic_load_n(&s_tp_held, __ATOMIC_RELAXED) >> 20), s_tp_pause ? " (paused: packs / HD / dumps)" : "");
}

/* A unit whose bytes could not become a texture samples the null (black)
 * texture, which is what a black object usually is. The first 48 distinct
 * failures are logged with everything the registers said (PS3RECOMP_ENG_TEXFAIL=0 silences). */
static u32 eng_texture_slot(u32 location, u32 offset, u32 fmt, u32 w, u32 h,
                            u32 levels, u32 pitch, int cube, u32 remap, u32 depth)
{
    if (__builtin_expect(s_tp_on > 0, 0)) {   /* (PS3_PC_TEXPREP) the frame's first bind: converted textures in first */
        static u32 tp_frame = ~0u;
        if (tp_frame != g.frames) { tp_frame = g.frames; if (__atomic_load_n(&s_tp_nrdy, __ATOMIC_RELAXED)) eng_tp_drain(); }
    }
    const u32 handle = eng_texture_slot_impl(location, offset, fmt, w, h, levels, pitch, cube, remap, depth);
    if (!handle) {
        static int on = -1; if (on < 0) { const char* e = getenv("PS3RECOMP_ENG_TEXFAIL"); on = e ? atoi(e) : 1; }
        static u64 seen[48]; static u32 ns;
        const u64 k = ((u64)location << 60) ^ ((u64)offset << 24) ^ ((u64)fmt << 16) ^ ((u64)w << 8) ^ h;
        u32 i = 0; while (i < ns && seen[i] != k) i++;
        if (on && i == ns && ns < 48) { seen[ns++] = k;
            fprintf(stderr, "[rsx engine] texture bind FAILED: loc %u off 0x%08X fmt 0x%02X %ux%u mips %u pitch %u cube %d depth %u remap 0x%04X -> black\n",
                    location, offset, fmt, w, h, levels, pitch, cube, depth, remap); }
    }
    return handle;
}

/* Drawstats: the once-a-frame content re-hash of cached textures. */
static u64 ds_th_ns, ds_th_bytes, ds_th_count, ds_th_changed;
static u64 ds_th_wt_clean, ds_vc_wt_clean, ds_ic_wt_clean;   /* rsx_wtrack: checks skipped */
/* Drawstats and state of the vertex cache (defined with it, below dc_reset). */
static u64 ds_vc_hit, ds_vc_miss, ds_vc_skip, ds_vc_new, ds_vc_hashed, ds_vc_ns;
static u64 ds_vc_lazy, ds_ic_lazy, ds_pair_hit, ds_pair_miss;   /* (rsx-vtx) */
/* ... and of the resident index buffers (PS3RECOMP_ENG_ICACHE, below the vertex cache). */
static u32 s_ic_used;
static u64 s_ic_bytes;
static u64 ds_ic_hit, ds_ic_miss, ds_ic_new, ds_ic_hashed;
static u32 s_vc_used;
static u64 s_vc_bytes;
static int eng_ds_enabled(void);
static u64 eng_ds_now(void);

/* (rsx-vtx) PS3RECOMP_ENG_TEX_MEMO (default 1; 0 = the index probe every
 * time): a unit binds the same texture draw after draw, and every bind probed
 * the 64 KB index and compared the entry. A small direct-mapped memo keeps
 * the entry a key found this frame; a bind of the same key in the same frame,
 * with the index unchanged since (s_tex_tgen) and the entry already checked
 * this frame (so the probe path would hash and upload nothing), returns its
 * handle as the probe path would. Anything else takes the probe path. */
typedef struct {
    u32 location, offset, fmt, w, h, levels, pitch, remap, depth, cube;
    u32 index, tgen, frame;
} eng_tmemo;
#define ENG_TMEMO 64u
static eng_tmemo s_tmemo[ENG_TMEMO];
static int s_tmemo_on = -1;
static inline u32 eng_tmemo_slot(u32 location, u32 offset, u32 fmt, u32 w)
{
    return ((offset >> 7) ^ (offset >> 17) ^ (fmt * 13u) ^ w ^ (location << 5)) & (ENG_TMEMO - 1u);
}

static u32 eng_texture_slot_impl(u32 location, u32 offset, u32 fmt, u32 w, u32 h,
                                 u32 levels, u32 pitch, int cube, u32 remap, u32 depth)
{
    if (!w || !h || w > ENG_MAX_TEX_DIM || h > ENG_MAX_TEX_DIM) return 0;
    if (!depth) depth = 1;
    if (__builtin_expect(s_tmemo_on < 0, 0)) { const char* m = getenv("PS3RECOMP_ENG_TEX_MEMO"); s_tmemo_on = !(m && *m == '0'); }
    eng_tmemo* const tm = &s_tmemo[eng_tmemo_slot(location, offset, fmt, w)];
    if (s_tmemo_on && tm->frame == g.frames && tm->tgen == s_tex_tgen && tm->index < g.n_textures &&
        tm->offset == offset && tm->location == location && tm->fmt == fmt && tm->w == w && tm->h == h &&
        tm->levels == levels && tm->pitch == pitch && tm->remap == remap && tm->depth == depth &&
        tm->cube == (u32)(cube != 0)) {
        eng_texture* e = &g.textures[tm->index];
        if (e->handle && e->last_hash_frame == g.frames && e->ws_frame == g.frames && e->levels == levels &&
            !(e->icon_atlas && e->icon_gen != ENG_ICON_GEN(e))) {
            s_dlx_ts[0]++;   /* (fastdraw) */
            e->last_use_serial = ++g.texture_use_serial;
            s_slot_hash = e->content_hash; s_slot_tix = tm->index;
            return e->handle;
        }
    }

    /* The span (a mip-chain walk) is kept with the entry: the key holds
     * everything it depends on except the level count, which is checked. */
    if (__builtin_expect(s_tex_retry < 0, 0)) { const char* r = getenv("PS3RECOMP_ENG_TEX_RETRY"); s_tex_retry = !(r && *r == '0'); }
    s_dlx_ts[1]++;   /* (fastdraw) */
    u32 retry_index = ~0u;
    for (u32 p = eng_tkey(location, offset, fmt, w, h, pitch, remap, (u32)(cube != 0), depth);
         s_tidx[p]; p = (p + 1) & (ENG_TIDX_SIZE - 1u)) {
        eng_texture* e = &g.textures[s_tidx[p] - 1];
        if (e->location != location || e->offset != offset ||
            e->format != fmt || e->width != w || e->height != h ||
            e->pitch != pitch || e->remap != remap ||
            e->cubemap != (u32)(cube != 0) || e->depth != depth)
            continue;
        if (e->ws_frame != g.frames) { e->ws_frame = g.frames; s_tex_ws++; }
        if (!e->handle && s_tex_retry && g.frames - e->last_hash_frame >= 60u) {
            retry_index = s_tidx[p] - 1u;     /* made again in this slot, below */
            break;
        }
        if (e->levels != levels) {
            e->levels = levels;
            e->span = depth > 1 ? eng_texture_span_3d(fmt, w, h, depth, levels, pitch)
                                : eng_texture_span(fmt, w, h, levels, pitch, cube);
            eng_tex_account(e);                 /* (lowend) */
        }
        const u32 span = e->span;
        if (!span) return 0;
        /* rsx_wtrack (PS3RECOMP_WTRACK): pages still write-protected since the
         * last check left the texture as uploaded -- nothing to hash. A span
         * that is not clean is armed first and then hashed in full (exact);
         * one that cannot be armed (pages that keep being written) takes the
         * sparse/budgeted path below as before. */
        int wt_mode = 0, wt_clean = 0, wt_armed = 0;
        u64 wt_st = 0;
        const u8* wt_src = NULL;
        if (e->handle && e->last_hash_frame != g.frames && (wt_mode = rsx_wt_mode_fast()) != 0 &&
            (wt_src = eng_guest_ptr(NULL, location, offset, span)) != NULL) {
            wt_clean = e->wt_ok && rsx_wt_query(wt_src, span, &wt_st) && wt_st == e->wt_stamp;
            if (wt_clean && wt_mode == 1) { e->last_hash_frame = g.frames; ds_th_wt_clean++; }
            else if (!wt_clean) { wt_st = 0; wt_armed = rsx_wt_arm(wt_src, span, &wt_st); }
        }
        if (e->handle && e->last_hash_frame != g.frames) {
            /* Every cached texture used to be hashed in full every frame:
             * ~950 textures, 88 MB, 2.5 ms of the RSX thread a frame in New
             * Marais, for 4 that changed. Now a sparse check every frame and
             * the full hash every eighth (staggered by slot), or always for
             * a small texture. PS3RECOMP_ENG_TEXHASH_FULL=1: full every frame. */
            if (__builtin_expect(s_texhash_full < 0, 0))
                ps3_toggle_watch(PS3T_ENG_TEXHASH_FULL, eng_texhash_full_set);
            const int full_always = __atomic_load_n(&s_texhash_full, __ATOMIC_RELAXED);
            /* Due by age, not by (frame + slot) & 7: a texture sampled only on
             * alternate frames could miss its turn for ever. */
            int full = full_always || span <= 16384u || wt_armed || wt_clean;
            /* The age-due full hashes are budgeted per frame: textures that
             * come into view together (a camera cut) fall due together, every
             * eighth frame -- 50-73 MB of hashing, 4-7 ms of the RSX thread,
             * in one frame of the Empire City cutscene. Past the budget a
             * texture stays due and goes next frame; the first one of a frame
             * always goes, so no size starves. A sparse-hash change is never
             * held back. PS3RECOMP_ENG_TEXHASH_BUDGET_MB (default 12, 0 = no
             * budget). */
            if (!full && g.frames - e->last_full_frame >= 8u) {
                static long budget_mb = -1;
                static u32 budget_frame = ~0u;
                static u64 budget_left;
                if (budget_mb < 0) { const char* be = getenv("PS3RECOMP_ENG_TEXHASH_BUDGET_MB"); budget_mb = be ? atol(be) : 12; }
                const u64 budget = (u64)budget_mb << 20;
                if (budget_frame != g.frames) { budget_frame = g.frames; budget_left = budget; }
                if (!budget_mb || budget_left == budget || span <= budget_left) {
                    full = 1;
                    budget_left = span <= budget_left ? budget_left - span : 0;
                }
            }
            int readable = 0;
            const u64 th0 = eng_ds_enabled() ? eng_ds_now() : 0;
            const uint64_t rh0 = g_rsx_hattr_on ? ps3_ft_now() : 0;   /* (dips) */
            const u64 sparse = eng_texture_sparse_hash(location, offset, span, &readable);
            u64 hash = e->content_hash;
            const u64 pre_hash = e->content_hash;
            if (readable && (full || sparse != e->sparse_hash)) {
                hash = eng_texture_content_hash(location, offset, span, &readable);
                e->last_full_frame = g.frames;
                g_rsx_hattr.rehash_full++; g_rsx_hattr.rehash_bytes += span;
            }
            if (rh0) { g_rsx_hattr.rehash_n++; g_rsx_hattr.rehash_ns += ps3_ft_now() - rh0; }
            if (th0) { ds_th_ns += eng_ds_now() - th0; ds_th_count++;
                       ds_th_bytes += (full || sparse != e->sparse_hash) ? span : span / 32u;
                       ds_th_changed += readable && hash != e->content_hash; }
            e->last_hash_frame = g.frames;
            if (readable) e->sparse_hash = sparse;
            if (readable && hash != e->content_hash) {
                const uint64_t ft_u0 = ps3_ft_now();
                s_upload_hash = hash; s_upload_hash_ok = depth <= 1;   /* (a volume's span is not the 2D one) */
                eng_texture back = *e;                 /* (preload) the same picture kept in VRAM: no decode/upload */
                const int took = !e->icon_atlas && eng_res_take(&back, hash);
                const u32 fresh = took ? back.handle
                                       : eng_texture_upload(location, offset, fmt, w, h, levels, pitch, cube, remap, depth);
                s_upload_hash_ok = 0;
                const uint64_t ft_u1 = ps3_ft_now();
                g_rsx_hattr.tex_reup++; g_rsx_hattr.tex_bytes += span; g_rsx_hattr.tex_ns += ft_u1 - ft_u0;
                eng_tstat(ft_u1 - ft_u0);
                if (PS3_FT_ON()) ps3_ft_span(PS3_FT_TEXUP, 0, span >> 10, 1, ft_u0, ft_u1);
                if (fresh) {
                    eng_texwatch_note(location, offset, w, h, fmt, e->content_hash, hash);   /* (ice) */
                    if (!eng_res_put(e)) pcd_be()->texture_release(g.be->user, e->handle);   /* (preload) kept by content */
                    else if (g.be->city_stale) g.be->city_stale(g.be->user, e->handle);  /* (city) not what is here any more */
                    e->handle = fresh; e->ver = ++s_tex_ver; e->own = 0;
                    e->content_hash = hash;
                    e->icon_atlas = took ? 0 : (u8)s_upload_atlas;
                    e->icon_gen = ENG_ICON_GEN(e);
                    e->modded = took ? back.modded : (u8)s_upload_modded;
                    e->hd = took ? back.hd : (u8)s_upload_hd;
                    e->res_marked = 0;
                    e->res_made = g.frames;
                    eng_tex_ident(e);                     /* (city) */
                    eng_tex_account(e);                   /* (an HD swap changes what it holds) */
                }
            }
            if (wt_clean) {                     /* shadow mode: was the tracker right? */
                if (readable && hash != pre_hash) { rsx_wt_report_miss("texture", wt_src, span); e->wt_ok = 0; }
                else rsx_wt_note_verified();
            } else if (wt_src) {
                /* Clean from here on only if armed and the upload is current. */
                e->wt_ok = (u8)(wt_armed && readable && hash == e->content_hash);
                e->wt_stamp = wt_st;
            }
        }
        /* The prompt glyphs changed (another controller, the menu, rebound
         * controls): the atlas and the button pictures alone are decoded and
         * redrawn again. */
        if (__builtin_expect(e->icon_atlas && e->icon_gen != ENG_ICON_GEN(e), 0) && e->handle) {
            const u32 old = e->handle;
            u32 fresh = eng_texture_upload(location, offset, fmt, w, h, levels, pitch, cube, remap, depth);
            e->ver = ++s_tex_ver; e->own = 0;
            if (fresh) { pcd_be()->texture_release(g.be->user, e->handle); e->handle = fresh; eng_tex_ident(e); }
            else {
                /* No new texture to be had: in New Marais the backend's
                 * object table is full (4096) and creations fail until
                 * something is freed. Redraw the old one in place instead;
                 * at worst a frame already queued samples it half-done. */
                s_upload_into = old;
                fresh = eng_texture_upload(location, offset, fmt, w, h, levels, pitch, cube, remap, depth);
                s_upload_into = 0;
            }
            e->icon_gen = ENG_ICON_GEN(e);   /* (failing both ways: given up until the next change) */
            { static int on = -1; if (on < 0) on = getenv("PS3RECOMP_ENG_TEXLOG") ? 1 : 0;
              if (on) fprintf(stderr, "[rsx texlog] button atlas h%u -> h%u redrawn%s (loc %u off 0x%08X, glyph set %u, atlas %d)\n",
                              old, fresh, fresh == old ? " in place" : "", location, offset, s_icon_gen, s_upload_atlas); }
        }
        e->last_use_serial = ++g.texture_use_serial;
        s_slot_hash = e->content_hash; s_slot_tix = s_tidx[p] - 1u;
        if (s_tmemo_on) {   /* (rsx-vtx) PS3RECOMP_ENG_TEX_MEMO */
            tm->location = location; tm->offset = offset; tm->fmt = fmt; tm->w = w; tm->h = h;
            tm->levels = levels; tm->pitch = pitch; tm->remap = remap; tm->depth = depth;
            tm->cube = (u32)(cube != 0); tm->index = s_tidx[p] - 1u; tm->tgen = s_tex_tgen; tm->frame = g.frames;
        }
        return e->handle;
    }

    const u32 span = depth > 1 ? eng_texture_span_3d(fmt, w, h, depth, levels, pitch)
                               : eng_texture_span(fmt, w, h, levels, pitch, cube);
    if (!span) return 0;

    u32 index;
    u32 evicted = 0;
    int appended = 0;
    if (retry_index == ~0u) eng_tex_make_room(span);   /* (lowend) PS3RECOMP_ENG_TEXCACHE_MB */
    if (retry_index != ~0u) {
        index = retry_index;                  /* its own failed entry: nothing to release */
    } else if (g.n_textures < eng_tex_cap()) {
        index = g.n_textures++;
        appended = 1;
        s_tex_ws++;
    } else {
        index = eng_tex_lru_victim();
        evicted = g.textures[index].handle;
        s_tex_ws++;
        /* (rsx5) PS3RECOMP_LIMITS: the victim was bound in the last ~2 s --
         * the cache is smaller than what the scene uses (the 1024-entry
         * slideshow): it will come back and push another out. */
        if (g.textures[index].ws_frame + 120u >= g.frames)
            rsx_lim_event(RSX_LIM_TEXEVICT_RECENT, 1, "texture cache evicted a texture bound in the last 120 frames (too small for the scene)");
    }

    eng_texture e;
    memset(&e, 0, sizeof(e));
    e.location = location; e.offset = offset; e.format = fmt;
    e.width = w; e.height = h; e.pitch = pitch;
    e.remap = remap; e.cubemap = (u32)(cube != 0); e.depth = depth;
    e.levels = levels; e.span = span;
    e.last_hash_frame = g.frames;
    e.ws_frame = g.frames;
    e.res_made = g.frames;
    e.last_full_frame = g.frames - (index & 7u);   /* staggered: not all due on one frame */
    e.last_use_serial = ++g.texture_use_serial;
    const uint64_t ft_u0 = ps3_ft_now();
    int new_readable = 0, new_armed = 0;
    u64 new_st = 0;
    if (rsx_wt_mode_fast()) {                         /* armed before the hash (rsx_wtrack.h) */
        const u8* src = eng_guest_ptr(NULL, location, offset, span);
        if (src) new_armed = rsx_wt_arm(src, span, &new_st);
    }
    { e.content_hash = eng_texture_content_hash(location, offset, span, &new_readable);
      int readable = 0;
      e.sparse_hash = eng_texture_sparse_hash(location, offset, span, &readable); }
    const uint64_t ft_h1 = ps3_ft_now();
    s_upload_hash = e.content_hash; s_upload_hash_ok = new_readable && depth <= 1;
    const int took = new_readable && eng_res_take(&e, e.content_hash);   /* (preload) kept in VRAM: no decode/upload */
    if (!took) e.handle = eng_texture_upload(location, offset, fmt, w, h, levels, pitch,
                                             cube, remap, depth);
    s_upload_hash_ok = 0;
    if (!e.handle && s_res_n)                 /* (preload) no room for a new one: the oldest kept ones go first */
        for (int k = 0; k < 64 && s_res_n; k++) eng_res_drop_oldest();
    if (!e.handle)
        rsx_lim_event(RSX_LIM_TEXCACHE, 0, "a texture could not be made: it samples black (retried after 60 frames)");
    { const uint64_t ft_u1 = ps3_ft_now();
      g_rsx_hattr.tex_new++; g_rsx_hattr.tex_evict += evicted != 0; g_rsx_hattr.tex_bytes += span;
      g_rsx_hattr.hash_ns += ft_h1 - ft_u0; g_rsx_hattr.tex_ns += ft_u1 - ft_h1;
      eng_tstat(ft_u1 - ft_u0); }
    e.wt_ok = (u8)(new_armed && new_readable && e.handle);
    e.wt_stamp = new_st;
    if (!took) {
        e.icon_atlas = (u8)s_upload_atlas;
        e.modded = (u8)s_upload_modded;
        e.hd = (u8)s_upload_hd;
    }
    e.icon_gen = ENG_ICON_GEN(&e);
    e.ver = ++s_tex_ver;
    s_slot_hash = e.content_hash; s_slot_tix = index;
    if (PS3_FT_ON()) ps3_ft_span(PS3_FT_TEXUP, 0, span >> 10, evicted ? 2u : 0u, ft_u0, ps3_ft_now());
    /* PS3RECOMP_ENG_TEXLOG=1: one line per texture the engine creates (guest
     * location/offset, format byte, size, levels, pitch, cube, crossbar) and
     * the backend handle it got, so a pass log's tex= numbers can be read. */
    { static int on = -1; if (on < 0) on = getenv("PS3RECOMP_ENG_TEXLOG") ? 1 : 0;
      if (on) fprintf(stderr, "[rsx texlog] h%u <- loc %u off 0x%08X fmt 0x%02X %ux%u mips %u pitch %u cube %d remap 0x%04X span %u\n",
                      e.handle, location, offset, fmt, w, h, levels, pitch, cube, remap, span); }
    if (e.handle && evicted) {   /* (preload) kept by content, else released */
        if (!eng_res_put(&g.textures[index])) pcd_be()->texture_release(g.be->user, evicted);
        else if (g.be->city_stale) g.be->city_stale(g.be->user, evicted);
    }
    if (e.handle || !evicted) {
        if (!appended) eng_tidx_remove(index);   /* the old key, still in the slot */
        if (!appended) { g.textures[index].handle = 0; eng_tex_account(&g.textures[index]); }   /* (lowend) */
        g.textures[index] = e;
        eng_tex_ident(&g.textures[index]);       /* (city) */
        eng_tex_account(&g.textures[index]);     /* (lowend) e.acct is 0 */
        eng_tidx_insert(index);
    }
    return e.handle;
}

/* SET_TEXTURE_FILTER's min field is [18:16] (1 NEAREST, 2 LINEAR, then 3..6,
 * the four combinations of a nearest/linear minification with a
 * nearest/linear mip filter) and mag [26:24]; SET_TEXTURE_CONTROL0 carries
 * max LOD at [18:7] and min LOD at [30:19], both 4.8 fixed point. RSX's LOD
 * bias, SET_TEXTURE_FILTER [12:0], is not applied: the reference engine
 * leaves it at zero too. */
/* SET_TEXTURE_BORDER_COLOR as rsx_be_sampler_desc.border. inFAMOUS 2's sun
 * shadow maps (DEPTH24_D8 1024x1024, wrap BORDER, compare GREATER) set
 * 0x00FFFFFF -- depth 1.0 -- so a lookup outside the map compares against
 * the far plane; read as transparent black it compared against 0 instead and
 * flipped the shadow term for everything the map does not cover. */
static u8 eng_border_class(u32 format, u32 border)
{
    static int on = -1;   /* PS3RECOMP_ENG_BORDER=0: always transparent black (the old behaviour) */
    if (on < 0) { const char* e = getenv("PS3RECOMP_ENG_BORDER"); on = e ? atoi(e) : 1; }
    if (!on) return 0u;
    const u32 base = format & 0x9Fu;
    if (base >= 0x90u && base <= 0x93u) {          /* DEPTH24_D8 / _FLOAT, DEPTH16 / _FLOAT */
        const u32 d = border & 0x00FFFFFFu;
        return d == 0x00FFFFFFu ? 2u : 0u;          /* 1.0 -> white (r = 1); 0 -> black */
    }
    if (border == 0x00000000u) return 0u;
    if (border == 0xFF000000u) return 1u;
    if (border == 0xFFFFFFFFu) return 2u;
    return 3u;                                      /* not expressible: edge clamp */
}

static void eng_decode_sampler(u32 filter, u32 wrap, u32 control0,
                               rsx_be_sampler_desc* out)
{
    const u32 minf = (filter >> 16) & 7u;
    const u32 magf = (filter >> 24) & 7u;
    out->min_linear  = (u8)(minf == 2 || minf == 4 || minf == 6);
    out->mag_linear  = (u8)(magf == 2);
    out->mip_present = (u8)(minf >= 3);
    out->mip_linear  = (u8)(minf == 5 || minf == 6);
    out->wrap_s = (u8)(wrap & 0xFu);
    out->wrap_t = (u8)((wrap >> 8) & 0xFu);
    out->wrap_r = (u8)((wrap >> 16) & 0xFu);
    out->guest_only = 0; out->pad[0] = out->pad[1] = out->pad[2] = 0;
    out->min_lod = (float)((control0 >> 19) & 0xFFFu) / 256.0f;
    out->max_lod = out->mip_present ? (float)((control0 >> 7) & 0xFFFu) / 256.0f
                                    : 0.0f;
    if (out->max_lod < out->min_lod) out->max_lod = out->min_lod;
    /* [aa] the LOD bias the guest asked for (applied by the backend only with
     * PS3RECOMP_ENG_LOD_BIAS); its first distinct values are logged */
    const u32 b13 = filter & 0x1FFFu;
    const int bi = (b13 & 0x1000u) ? (int)b13 - 0x2000 : (int)b13;
    out->lod_bias = (float)bi / 256.0f;
    if (__builtin_expect(bi != 0, 0)) {
        static int seen[16]; static int n;
        int k = 0;
        while (k < n && seen[k] != bi) k++;
        if (k == n && n < 16) {
            seen[n++] = bi;
            fprintf(stderr, "[aa] guest texture LOD bias %+.3f (filter 0x%08X, min filter %u, mips %s)%s\n",
                    (double)out->lod_bias, filter, minf, out->mip_present ? "yes" : "no",
                    n == 16 ? " (16 values: no more logged)" : "");
        }
    }
}

/* ---- pipelines ----------------------------------------------------------- */

/* (rsx5) PS3RECOMP_ENG_MISCGEN (default 1; 0 = read the registers every time). */
static int s_miscgen_on = -1;
static inline int eng_miscgen_on(void)
{
    if (__builtin_expect(s_miscgen_on < 0, 0)) {
        const char* e = getenv("PS3RECOMP_ENG_MISCGEN");
        s_miscgen_on = !(e && *e == '0');
    }
    return s_miscgen_on;
}
static u32 eng_vtex_mask(void)
{
    /* The three fields rsx_dsp_get_vertex_texture would decode (enable =
     * CONTROL0 bit 31, width/height = IMAGE_RECT) read directly: this runs
     * twice a draw and the full decode (a memset and eleven fields per unit)
     * showed in the RSX thread's profile. */
    /* (rsx5) PS3RECOMP_ENG_MISCGEN: no vertex texture register changed since
     * the last call (g_rsx_dsp_misc_gen) -> the same mask, without the eight
     * reads of rarely written (so rarely cached) register lines. */
    static u32 m_gen, m_val;
    const u32 now = __atomic_load_n(&g_rsx_dsp_misc_gen, __ATOMIC_RELAXED);
    if (eng_miscgen_on() && m_gen == now) return m_val;
    u32 mask = 0;
    for (u32 u = 0; u < RSX_DSP_NUM_VERTEX_TEXTURES; u++) {
        const u32 base = 0x0900u + u * 0x20u;    /* NV4097_SET_VERTEX_TEXTURE_OFFSET + unit block */
        const u32 ctl0 = rsx_dsp_reg(&g.rsx, base + 0x0Cu), rect = rsx_dsp_reg(&g.rsx, base + 0x18u);
        if ((ctl0 >> 31) && (rect >> 16) && (rect & 0xFFFFu)) mask |= 1u << u;
    }
    m_gen = now; m_val = mask;
    return mask;
}

/* Units bound to a 3D texture (SET_TEXTURE_FORMAT dimension 3 with a
 * depth), declared Texture3D and sampled with three coordinates. Only when
 * the backend can create one: otherwise the first slice stays a 2D texture
 * and the program samples it in 2D, as before. */
static u32 eng_volume_mask(const rsx_dsp_texture tex[RSX_DSP_NUM_TEXTURES])
{
    if (!g.be->texture_create_3d || !g.be->texture_upload_3d) return 0;
    u32 mask = 0;
    for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; u++) {
        const rsx_dsp_texture* t = &tex[u];
        if (t->enabled && !t->cubemap && t->dimension == 3 && t->depth > 1 && t->width && t->height)
            mask |= 1u << u;
    }
    return mask;
}

static u32 eng_cube_mask(const rsx_dsp_texture tex[RSX_DSP_NUM_TEXTURES])
{
    u32 mask = 0;
    for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; u++) {
        const rsx_dsp_texture* t = &tex[u];
        /* A cube face is square by construction, so a non-square image
         * cannot be one; the fragment program is compiled against this mask
         * and a texturecube slot filled with a 2D texture is a validation
         * failure, not a wrong pixel. */
        if (t->enabled && t->cubemap && t->width && t->width == t->height)
            mask |= 1u << u;
    }
    return mask;
}

/* (shader-once, 2026-12-22) PS3_PIPE_USED_UNITS (default 1): only units the fragment program samples say what kind of
 * texture they hold. The game leaves its cube maps bound on units a later program does not touch, and each combination of
 * those leftovers was another text (the kind is in the declaration: TextureCube rsx_tex9), another SPIR-V, another pipeline,
 * at the title and in the middle of play whenever a new combination came along: one lighting program had eleven of them, equal
 * but for declarations nobody reads. Counted: the shipped shader recipes' 1104 fragment programs are 366, a long-played
 * cache's 2213 are 1082. 0: every bound unit counts, as before. */
static int s_used_units = -1;
static int eng_used_units_on(void)
{
    if (__builtin_expect(s_used_units < 0, 0)) { const char* e = getenv("PS3_PIPE_USED_UNITS"); s_used_units = !(e && *e == '0'); }
    return s_used_units;
}

/* ---- program memo ------------------------------------------------------ */

/* Everything a draw derives from its programs' bytes -- the size, the input
 * and constant analyses, the pipeline-key hashes, the FP's inline constants
 * -- is a function of those bytes alone. A draw nearly always runs a program
 * an earlier draw ran, so each memo entry keeps an exact copy of the bytes it
 * was derived from: when the program's bytes compare equal the derivation is
 * reused, and any difference at all (a patched constant, a new program at the
 * same address) recomputes it. An identical prefix up to the stored size also
 * means an identical size, since the size is found by scanning those bytes
 * for the end flag. */
#define ENG_PROG_MEMO 8
/* (rsx5) PS3RECOMP_ENG_VP_MEMO (1..32, default 32; 8 = the size before): how
 * many vertex programs are kept. The city's frame cycles through more than
 * eight, so the table missed and re-analysed (size walk, copy, hash, input and
 * constant analyses) a program it had seen a moment before. A lookup compares
 * only entries at the same start, and two different programs differ in their
 * first bytes, so a bigger table costs little. */
#define ENG_VP_MEMO_MAX 32u
static u32 s_vp_cap;

typedef struct {
    u32 start, instrs;          /* instrs == 0: unused entry */
    u32 input_mask;             /* rsx_vp_analyze_inputs, 0xFFFF when unsure */
    int vpc_full;
    u32 vpc_lo, vpc_n;
    u64 hash;                   /* of the program bytes */
    u32 used;                   /* recency */
    u8 bytes[RSX_DSP_VP_INSTR * 16u];
} eng_vp_memo;

typedef struct {
    u32 loc, off, size;         /* size == 0: unused entry */
    u64 structural;             /* rsx_fp_structural_hash; 0 = will not hash */
    int constants_ok;
    u32 tex_mask;               /* rsx_fp_texture_mask */
    /* Per-program halves of the per-draw unit masks, so a draw does not walk
     * the microcode three times: the units any fetch samples
     * (rsx_fp_texture_units), and those whose fetch could decode gamma or
     * expand signs if the bound texture asks for it (the scans with every
     * unit's mask set). */
    u32 sampled_units, gamma_cand, expand_cand;
    u32 used;
    u8* bytes;
    /* (rsx5) PS3RECOMP_ENG_FP_KPATCH: the 16-byte blocks that are inline
     * constant payloads (block index = byte offset / 16, in program order =
     * constants.values order), and whether a payload-only change may be
     * refreshed in place (kp_ok: no branch instruction, so every microcode
     * walk -- size, constants, structural hash, the unit masks -- splits the
     * program into the same instruction and payload blocks). */
    int kp_ok;
    u32 kp_n;
    u16* kp_blk;
    u32 bcap;                   /* (track C) PS3_RSX_GROWBUF: bytes the `bytes` buffer holds */
    rsx_fp_constant_block constants;
    u32 fill;                   /* (M3) moves whenever the entry's program or constants are (re)written: content identity */
} eng_fp_memo;
static u32 s_fp_fill_clock;

static eng_vp_memo s_vp_memo[ENG_VP_MEMO_MAX];
static u64 s_vp_pfx[ENG_VP_MEMO_MAX][2];   /* (rsx5) each entry's first 16 bytes (PROG_CMEMO) */
/* PS3RECOMP_ENG_VP_GEN: the entry the last lookup found, and the dispatcher's
 * vp_gen and program start it was found under. */
static eng_vp_memo* s_vpgen_memo;
static u32 s_vpgen_gen, s_vpgen_start;
static int s_vpgen_on = -1;
static void eng_vpgen_set(int id, int v) { (void)id; __atomic_store_n(&s_vpgen_on, v != 0, __ATOMIC_RELAXED); }
/* PS3RECOMP_ENG_FP_MEMO (1..64, default 8; rsx3 profile: 64 doubled eng_guest_programs): how many
 * fragment programs are kept. A heavy frame runs far more than eight, so the
 * old table missed and re-analysed (copy, structural hash, constants, three
 * microcode walks) on many draws. The lookup scans compact key arrays, not the
 * 32 KB entries. */
/* (rsx5) PS3RECOMP_ENG_FP_KPATCH=1 (default 0 = the memo as before; MEASURED
 * NO GAIN in the city: only ~15 of its ~170 misses a frame are such patches --
 * the rest are programs uploaded anew -- and the extra lookup passes and scans
 * cost more, RSX drain 7.86 -> 8.04 ms/frame; kept for other scenes):
 * inFAMOUS 2 patches the inline constants of a fragment program in place
 * between draws (same address, same microcode, other constant values). Such a
 * draw missed the memo and re-ran the whole analysis -- a 32 KB clear in
 * rsx_fp_collect_constants, the structural hash a byte at a time, four more
 * microcode walks; the memo's misses were ~9% of the RSX thread in the city
 * dock view -- and every patched copy took another slot. Now an entry
 * whose instruction blocks are unchanged takes the new constant values in
 * place (everything else the memo derives depends on the instruction blocks
 * alone) when no entry matches exactly, so a program has one entry however
 * its constants move. (Measured and dropped: one entry per ADDRESS -- the
 * city puts several programs at one address in turn -- and a 128-entry memo,
 * whose misses each cleared a cold 32 KB block: both slower than before.) */
#define ENG_FP_MEMO_MAX 64u
static int s_fp_kpatch = -1;
u64 g_rsx_eng_prog_vp, g_rsx_eng_prog_fp;      /* (shader064) see the pipeline_create call */
/* (preload, shader harvest stage 1) Everything besides the two guest programs that the engine's shader text of a
 * pipeline is made from (eng_pipeline_get: the decompiler's inputs and the text passes after it, the same values the
 * pipeline key hashes), handed to the backend with the program hashes (g_rsx_eng_xlate, read in pipeline_create on
 * this thread; NULL for a fixed-function pipeline). The backend keeps one per distinct set in <shader cache>/
 * shaders.xrc next to the pipeline recipes: our own values, no shader text. A first start can then make the same
 * text from the game's own programs (all_shaders.xpps on the player's disc data) and translate it at the title,
 * before any draw asks (frame-time.md 6.3 item 2). Settings read at text time (alpha AA) are not in it:
 * the harvest makes the text for the settings of its own run, which is what that run's draws ask for. */
typedef struct {
    u32 version, size;                      /* RSX_ENG_XLATE_VERSION, sizeof */
    u64 vp_hash, fp_struct;
    u32 vp_instrs, fp_size, fp_ctrl, fp_ctrl_key;
    u32 cube_mask, vol_mask, vtex_mask, layout_mask;
    u32 shadow_mask, srgb_output, gamma_units, expand_units;
    u32 ucp, dbz, shade_bf, fx_off;
    u32 dof_pf, fbf_cand, skin_key, rt_count;
    u32 rt_fmt, pad;
    u16 dof_gw[16], dof_gh[16];
    u8  fbf_att[16]; u8 fbf_sel[16][4];
    u8  gamma_masks[RSX_DSP_NUM_TEXTURES];
    u8  expand_masks[RSX_DSP_NUM_TEXTURES];
    rsx_fp_shadow_desc shadow[RSX_DSP_NUM_TEXTURES];
    rsx_be_render_state rs;
} eng_xlate;
#define RSX_ENG_XLATE_VERSION 1u
const void* g_rsx_eng_xlate;
u32 g_rsx_eng_xlate_size;
static eng_xlate s_xlate;
static u8 s_fp_hint[256];                       /* (kpatch) key hash -> slot + 1 */
static eng_fp_memo s_fp_memo[ENG_FP_MEMO_MAX];
static u64 s_fp_key[ENG_FP_MEMO_MAX];           /* loc << 32 | off */
static u32 s_fp_sz[ENG_FP_MEMO_MAX];            /* 0: unused */
static u32 s_fp_use[ENG_FP_MEMO_MAX];           /* recency */
static u32 s_fp_cap;
static u32 s_memo_clock;
static u64 ds_memo_hit[2], ds_memo_miss[2];     /* drawstats: vp, fp */

static u64 eng_fnv1a(const void* data, u32 n, u64 hash);

/* (rsx5, PS3RECOMP_ENG_FP_KPATCH) Find the inline-constant payload blocks of
 * a freshly analysed entry (its bytes = the program). The walk is
 * rsx_fp_collect_constants' (an instruction with a CONST source -- register
 * type 2 in DWORD1..3 -- pulls the next 16 bytes in as its payload; DWORD0
 * bit 0 ends the program); the unit-mask walks also skip a payload only when
 * DWORD2 bit 31 (a branch) is clear, so a program with a branch is left to
 * the full analysis. kp_ok only when the walk ends exactly at the analysed
 * size with one payload per collected constant. */
static void eng_fp_kp_scan(eng_fp_memo* m)
{
    m->kp_ok = 0; m->kp_n = 0;
    if (!m->constants_ok || !m->structural || !m->bytes) return;
    const u8* p = m->bytes;
    const u32 size = m->size, cap = m->constants.count;
    if (cap) {
        u16* b = (u16*)realloc(m->kp_blk, cap * sizeof(u16));
        if (!b) return;
        m->kp_blk = b;
    }
    u32 n = 0;
    for (u32 off = 0; off + 16u <= size;) {
        const u32 w0 = rsx_fp_read_word(p + off), w1 = rsx_fp_read_word(p + off + 4),
                  w2 = rsx_fp_read_word(p + off + 8), w3 = rsx_fp_read_word(p + off + 12);
        if (w2 >> 31) return;
        off += 16u;
        if ((w1 & 3u) == 2u || (w2 & 3u) == 2u || (w3 & 3u) == 2u) {
            if (off + 16u > size || n >= cap || off / 16u > 0xFFFFu) return;
            m->kp_blk[n++] = (u16)(off / 16u);
            off += 16u;
        }
        if (w0 & 1u) {
            if (off == size && n == cap) { m->kp_n = n; m->kp_ok = 1; }
            return;
        }
    }
}
/* (S2, budget) PS3RECOMP_ENG_PROGFAST (default on; PS3RECOMP_DRAWFAST bit 512 in the in-run A/B): the game uploads
 * its fragment programs anew through the frame (a new address, other inline constants, the same instructions), so a
 * draw whose program is the previous draw's in all but the constants went the whole way (3.2% of the draws at m08,
 * 4.9 us each; the pipeline key repeated for 41% of them). The delta engine now takes the previous draw's memo entry
 * for it: when the transform program is unchanged and the new bytes hold the same instruction blocks (the entry's
 * kp_ok walk: no branch, so every block is an instruction or a constant payload), the entry moves to the new address
 * and takes the new payloads -- eng_fp_kp_refresh, the analysis that rests on the instruction blocks alone is kept --
 * and the draw reuses programs, layout and (when the rest holds) pipeline, textures and the short tail
 * (rsx_draw_delta.inc, dl_prog_retarget). The entries' payload walk (eng_fp_kp_scan) runs on every memo miss while
 * the switch is on at start. */
static int s_pf_env = -1;
static inline int eng_progfast_env(void)
{
    if (__builtin_expect(s_pf_env < 0, 0)) { const char* e = getenv("PS3RECOMP_ENG_PROGFAST"); s_pf_env = !(e && *e == '0'); }
    return s_pf_env;
}
static inline int eng_progfast_on(void)
{
    const int lab = g_ps3_lab[PS3_LAB_DRAWFAST];
    if (__builtin_expect(lab >= 0, 0)) return (lab & 512) != 0;
    return eng_progfast_env();
}
/* The entry's program again, at `uc` (m->size bytes): if every block that is
 * not a constant payload is unchanged, take the payloads' new values (as
 * rsx_fp_collect_constants reads them) into the entry and its bytes, and say
 * yes; else no (a different program: the full analysis). */
static int eng_fp_kp_refresh(eng_fp_memo* m, const u8* uc)
{
    if (!m->kp_ok) return 0;
    const u32 nb = m->size / 16u;
    u32 k = 0;
    for (u32 b = 0; b < nb; b++) {
        if (k < m->kp_n && m->kp_blk[k] == b) { k++; continue; }
        u64 a0, a1, b0, b1;
        memcpy(&a0, m->bytes + b * 16u, 8); memcpy(&a1, m->bytes + b * 16u + 8u, 8);
        memcpy(&b0, uc + b * 16u, 8);       memcpy(&b1, uc + b * 16u + 8u, 8);
        if ((a0 ^ b0) | (a1 ^ b1)) return 0;
    }
    for (k = 0; k < m->kp_n; k++) {
        const u32 o = (u32)m->kp_blk[k] * 16u;
        u8 t[16];
        memcpy(t, uc + o, 16);              /* one read: the values and the memo bytes agree */
        if (!memcmp(m->bytes + o, t, 16)) continue;
        for (u32 c = 0; c < 4u; c++)
            m->constants.values[k][c] = rsx_fp_sanitize_constant_word(rsx_fp_read_word(t + c * 4u));
        memcpy(m->bytes + o, t, 16);
    }
    m->fill = ++s_fp_fill_clock;   /* (M3) constants refreshed in place */
    return 1;
}

/* (rsx5) PS3RECOMP_ENG_PROG_CMEMO (default 1; 0 = as before): programs
 * analysed before are remembered by CONTENT, not by where they sit. The city
 * frame re-uploads its fragment and vertex programs (drawstats: ~170 + ~110
 * memo misses a frame), so the address-keyed memos miss on bytes they have
 * analysed many times -- each fragment miss a 32 KB clear, the structural hash
 * a byte at a time and five microcode walks. A miss now hashes the program's
 * bytes (eng_khash), and a table entry with the same hash, length and bytes
 * (compared in full) hands over its analysis -- which depends on those bytes
 * alone. Also, with it: the constant collection's own walk without its 32 KB
 * clear (every reader stops at count), and the vertex memo's scan tests a
 * 16-byte prefix kept beside each entry before comparing the program.
 * PS3RECOMP_ENG_PROG_STATS=1: every 600 frames, the misses, the content hits,
 * and how many misses were bytes ever analysed before (an exact set). */
static int s_cmemo_on = -1;
static inline int eng_cmemo_on(void)
{
    if (__builtin_expect(s_cmemo_on < 0, 0)) {
        const char* e = getenv("PS3RECOMP_ENG_PROG_CMEMO");
        s_cmemo_on = !(e && *e == '0');
    }
    return s_cmemo_on;
}
#define ENG_FPC_SIZE 256u
typedef struct {
    u64 h; u32 size;                /* size 0: empty */
    u8* bytes;
    u64 structural; int constants_ok;
    u32 tex_mask, sampled_units, gamma_cand, expand_cand;
    u32 nconst, vcap; u32 (*vals)[4];
    u32 bcap;                       /* (track C) PS3_RSX_GROWBUF: bytes the `bytes` buffer holds */
} eng_fpc_entry;
static eng_fpc_entry s_fpc[ENG_FPC_SIZE];
#define ENG_VPC_SIZE 128u
typedef struct {
    u64 h; u32 instrs, cap;         /* instrs 0: empty; cap: instructions bytes holds */
    u8* bytes;
    u32 input_mask; int vpc_full; u32 vpc_lo, vpc_n;
    u64 hash;
} eng_vpc_entry;
static eng_vpc_entry s_vpc[ENG_VPC_SIZE];
static u64 s_fpc_hits, s_fpc_misses, s_vpc_hits, s_vpc_misses;
/* PS3RECOMP_ENG_PROG_STATS: per kind (0 vp, 1 fp) an exact set of every
 * program content ever missed on, and how many misses found theirs in it. */
static int s_pstats_on = -1;
static u64* s_pstats_set[2];
static u64 s_pstats_n[2], s_pstats_dup[2], s_pstats_full[2];
#define ENG_PSTATS_SET (1u << 16)
static void eng_prog_stats_note(int kind, u64 h)
{
    if (__builtin_expect(s_pstats_on < 0, 0)) s_pstats_on = getenv("PS3RECOMP_ENG_PROG_STATS") ? 1 : 0;
    if (!s_pstats_on) return;
    if (!s_pstats_set[kind]) s_pstats_set[kind] = (u64*)calloc(ENG_PSTATS_SET, sizeof(u64));
    u64* set = s_pstats_set[kind];
    if (!set) return;
    s_pstats_n[kind]++;
    if (!h) h = 1;
    u32 p = (u32)((h * 0x9E3779B97F4A7C15ull) >> 48);
    for (u32 k = 0; k < ENG_PSTATS_SET; k++, p = (p + 1u) & (ENG_PSTATS_SET - 1u)) {
        if (set[p] == h) { s_pstats_dup[kind]++; return; }
        if (!set[p]) { set[p] = h; return; }
    }
    s_pstats_full[kind]++;
}
static void eng_prog_stats_frame(void)
{
    static u32 last = ~0u;
    if (s_pstats_on <= 0 || g.frames / 600u == last) return;
    if (last != ~0u)
        fprintf(stderr, "[progstats] frames %u..%u: fp misses %llu (%llu bytes seen before), content hits %llu of %llu; "
                        "vp misses %llu (%llu seen before), content hits %llu of %llu%s\n",
                last * 600u, g.frames, (unsigned long long)s_pstats_n[1], (unsigned long long)s_pstats_dup[1],
                (unsigned long long)s_fpc_hits, (unsigned long long)(s_fpc_hits + s_fpc_misses),
                (unsigned long long)s_pstats_n[0], (unsigned long long)s_pstats_dup[0],
                (unsigned long long)s_vpc_hits, (unsigned long long)(s_vpc_hits + s_vpc_misses),
                (s_pstats_full[0] || s_pstats_full[1]) ? " (set full)" : "");
    last = g.frames / 600u;
    s_pstats_n[0] = s_pstats_n[1] = s_pstats_dup[0] = s_pstats_dup[1] = 0;
    s_fpc_hits = s_fpc_misses = s_vpc_hits = s_vpc_misses = 0;
}
/* rsx_fp_collect_constants without its clear of the whole 32 KB block: the
 * same walk and values; past `count` the block keeps older values, which no
 * reader looks at (g.fp_cb copies count rows; the pipeline compares count). */
static int eng_fp_collect_lean(const u8* ucode, u32 max_bytes, rsx_fp_constant_block* out)
{
    out->count = 0;
    u32 off = 0;
    while (off + 16u <= max_bytes) {
        const u32 w0 = rsx_fp_read_word(ucode + off), w1 = rsx_fp_read_word(ucode + off + 4),
                  w2 = rsx_fp_read_word(ucode + off + 8), w3 = rsx_fp_read_word(ucode + off + 12);
        off += 16u;
        if ((w1 & 3u) == 2u || (w2 & 3u) == 2u || (w3 & 3u) == 2u) {
            if (off + 16u > max_bytes || out->count >= RSX_FP_MAX_INLINE_CONSTANTS) return -1;
            for (u32 c = 0; c < 4u; c++)
                out->values[out->count][c] = rsx_fp_sanitize_constant_word(rsx_fp_read_word(ucode + off + c * 4u));
            out->count++;
            off += 16u;
        }
        if (w0 & 1u) return (int)out->count;
    }
    return -1;
}

static u32 eng_memo_victim_vp(void)
{
    u32 v = 0;
    for (u32 i = 1; i < s_vp_cap; i++)
        if (s_vp_memo[i].used < s_vp_memo[v].used) v = i;
    return v;
}

/* The resident vertex program's memo entry, or NULL when there is none. */
static const eng_vp_memo* eng_vp_current(void)
{
    const u32 start = rsx_dsp_vp_start(&g.rsx);
    if (start >= RSX_DSP_VP_INSTR) return NULL;
    const u8* uc = (const u8*)(g.rsx.vp + start * 4);
    /* PS3RECOMP_ENG_VP_GEN (live): no word of the transform program has
     * changed since the last lookup (the dispatcher's vp_gen) and the start
     * is the same, so the entry that matched then still matches -- without
     * comparing up to 8 KB of microcode a draw. 0 = always compare. */
    if (__builtin_expect(s_vpgen_on < 0, 0)) ps3_toggle_watch(PS3T_ENG_VP_GEN, eng_vpgen_set);
    if (s_vpgen_on && s_vpgen_memo && s_vpgen_gen == g.rsx.vp_gen && s_vpgen_start == start &&
        s_vpgen_memo->instrs && s_vpgen_memo->start == start) {
        s_vpgen_memo->used = ++s_memo_clock;
        ds_memo_hit[0]++;
        return s_vpgen_memo;
    }
    s_vpgen_memo = NULL;
    if (__builtin_expect(!s_vp_cap, 0)) {
        const char* e = getenv("PS3RECOMP_ENG_VP_MEMO");
        const long n = e ? strtol(e, NULL, 10) : (long)ENG_VP_MEMO_MAX;
        s_vp_cap = n < 1 ? 1u : n > (long)ENG_VP_MEMO_MAX ? ENG_VP_MEMO_MAX : (u32)n;
    }
    /* (rsx5, PS3RECOMP_ENG_PROG_CMEMO) the first 16 bytes, kept beside each
     * entry (s_vp_pfx), before the entry's own 8 KB copy is touched */
    const int cm = eng_cmemo_on();
    u64 pf0 = 0, pf1 = 0;
    if (cm) { memcpy(&pf0, uc, 8); memcpy(&pf1, uc + 8, 8); }
    for (u32 i = 0; i < s_vp_cap; i++) {
        eng_vp_memo* m = &s_vp_memo[i];
        if (cm && (s_vp_pfx[i][0] != pf0 || s_vp_pfx[i][1] != pf1)) continue;
        if (m->instrs && m->start == start && !memcmp(m->bytes, uc, m->instrs * 16u)) {
            m->used = ++s_memo_clock;
            ds_memo_hit[0]++;
            s_vpgen_memo = m; s_vpgen_gen = g.rsx.vp_gen; s_vpgen_start = start;
            return m;
        }
    }
    ds_memo_miss[0]++;
    const u32 instrs = rsx_vp_program_size_instrs(uc, (RSX_DSP_VP_INSTR - start) * 16u);
    if (!instrs) return NULL;
    const u32 vi = eng_memo_victim_vp();
    eng_vp_memo* m = &s_vp_memo[vi];
    m->start = start;
    m->instrs = instrs;
    memcpy(m->bytes, uc, instrs * 16u);
    m->used = ++s_memo_clock;
    memcpy(&s_vp_pfx[vi][0], m->bytes, 8); memcpy(&s_vp_pfx[vi][1], m->bytes + 8, 8);
    /* (rsx5) PS3RECOMP_ENG_PROG_CMEMO: these bytes analysed before (at any
     * start) -- the hash, input mask and constant range are theirs alone. */
    eng_vpc_entry* ce = NULL;
    u64 ch = 0;
    if (cm) {
        uc = m->bytes;                      /* hash, compare and analyse the one copy */
        ch = eng_khash(uc, instrs * 16u, 0xBB67AE8584CAA73Bull);
        eng_prog_stats_note(0, ch ^ instrs);
        ce = &s_vpc[(u32)(ch >> 40) & (ENG_VPC_SIZE - 1u)];
        if (ce->instrs == instrs && ce->h == ch && ce->bytes && !memcmp(ce->bytes, uc, instrs * 16u)) {
            m->hash = ce->hash;
            m->input_mask = ce->input_mask;
            m->vpc_full = ce->vpc_full; m->vpc_lo = ce->vpc_lo; m->vpc_n = ce->vpc_n;
            s_vpc_hits++;
            s_vpgen_memo = m; s_vpgen_gen = g.rsx.vp_gen; s_vpgen_start = start;
            return m;
        }
    }
    /* (rsx5, PS3RECOMP_ENG_FASTKEY) only the pipeline key reads it */
    m->hash = eng_fastkey_on() ? eng_khash(uc, instrs * 16u, 1469598103934665603ull)
                               : eng_fnv1a(uc, instrs * 16u, 1469598103934665603ull);

    m->input_mask = 0xFFFFu;
    rsx_vp_input_analysis analysis = { 0xFFFFu, 0 };
    if (rsx_vp_analyze_inputs(uc, instrs * 16u, &analysis) == (int)instrs &&
        analysis.exact && analysis.input_mask)
        m->input_mask = analysis.input_mask;
    m->vpc_full = 1;
    m->vpc_lo = m->vpc_n = 0;
    rsx_vp_const_usage cu;
    if (rsx_vp_analyze_constants(uc, instrs * 16u, &cu) >= 0 && cu.valid && !cu.relative) {
        m->vpc_full = 0;
        m->vpc_lo = cu.lo <= cu.hi ? cu.lo : 0;
        m->vpc_n = cu.lo <= cu.hi ? cu.hi - cu.lo + 1u : 0;
    }
    if (ce) {                               /* remembered for the next load of these bytes */
        u8* cb = ce->bytes;
        if (!cb || ce->cap < instrs) {
            cb = (u8*)realloc(ce->bytes, instrs * 16u);
            if (cb) { ce->bytes = cb; ce->cap = instrs; }
        }
        if (cb && ce->cap >= instrs) {
            memcpy(ce->bytes, uc, instrs * 16u);
            ce->h = ch; ce->instrs = instrs; ce->hash = m->hash;
            ce->input_mask = m->input_mask;
            ce->vpc_full = m->vpc_full; ce->vpc_lo = m->vpc_lo; ce->vpc_n = m->vpc_n;
        } else ce->instrs = 0;
        s_vpc_misses++;
    }
    s_vpgen_memo = m; s_vpgen_gen = g.rsx.vp_gen; s_vpgen_start = start;
    return m;
}

/* (r8) PS3RECOMP_ENG_R8: the texture / program draw cuts, a bit mask (default 3 = both since mainperf 2026-11-25;
 * 0 = none, the old paths; live through PS3_LIVEAB). Exact (check build: 2,870 draws / 23.7 GB compared, 0 bytes
 * differ); Deck +0.9-2.0 %; Windows m07 +2.4 % fps / +2.8 % 1% low, m08 neutral (main-bound), RSX -0.2 ms a frame
 * (work/maps/mainthread-perf.md).
 * Bit 1 is the backend's (rsx_vulkan_backend.c, R5: descriptor sets kept across frames); bit 2 the structural memo
 * below. PS3RECOMP_ENG_R8_VERIFY=1: every structural-memo hit is also analysed the whole way and compared ([r8-verify]
 * lines; the whole way's result is the one used). */
static int eng_r8(void)
{
    const int lab = g_ps3_lab[PS3_LAB_R8];
    if (lab >= 0) return lab;
    static int env = -1;
    if (__builtin_expect(env < 0, 0)) { const char* e = getenv("PS3RECOMP_ENG_R8"); env = e && *e ? (int)strtol(e, NULL, 0) : 3; }
    return env;
}
/* (r8) bit 2, the fragment program's STRUCTURAL memo. The game uploads ~170 fragment programs a frame on the street
 * whose bytes the content memo (PROG_CMEMO) has not seen -- the same programs with other inline constants -- and each
 * paid the whole analysis: the structural hash a byte at a time and four more microcode walks (texture mask, sampled
 * units, gamma and sign-expansion candidates), ~2 % of the RSX thread. Those five results depend on the instruction
 * blocks alone when the program has no branch instruction (DWORD2 bit 31): every walk then splits the program into
 * the same instruction blocks and inline-constant payloads (a payload follows each instruction with a constant
 * source; rsx_fp_program_size's rule, which the unit walks also follow without a branch), and the structural hash
 * hashes the instruction blocks and the two counts only. So one walk copies the instruction blocks out; a table entry
 * with the same blocks (compared in full), size and counts hands over the five results. The constants are still
 * collected from the program's own bytes, as before. A program with a branch is analysed the whole way. */
#define ENG_FPS_SIZE 1024u
typedef struct {
    u64 h; u32 size, ni, np;               /* size 0: empty */
    u8* ib; u32 icap;                      /* the instruction blocks (ni x 16 bytes) */
    u64 structural; u32 tex_mask, sampled_units, gamma_cand, expand_cand;
} eng_fps_entry;
static eng_fps_entry s_fps[ENG_FPS_SIZE];
static u8 s_fps_buf[ENG_FP_MAX_BYTES];
static u64 s_fpsn[5];                      /* hits, misses (filled), branch programs, verify checks, verify differences */
static int s_r8_verify = -1;
/* The entry for `uc`'s (size bytes) instruction blocks: *hit = 1 when it holds them, else it is the slot to fill
 * (NULL: a program with a branch, or one the walk does not end where the size says). */
static eng_fps_entry* eng_fps_find(const u8* uc, u32 size, int* hit)
{
    *hit = 0;
    u32 off = 0, ni = 0, np = 0, end = 0;
    while (off + 16u <= size) {
        const u32 w0 = rsx_fp_read_word(uc + off), w1 = rsx_fp_read_word(uc + off + 4),
                  w2 = rsx_fp_read_word(uc + off + 8), w3 = rsx_fp_read_word(uc + off + 12);
        if (w2 >> 31) { s_fpsn[2]++; return NULL; }
        memcpy(s_fps_buf + (size_t)ni * 16u, uc + off, 16);
        ni++;
        off += 16u;
        if (((w1 & 3u) == 2u || (w2 & 3u) == 2u || (w3 & 3u) == 2u) && off + 16u <= size) { off += 16u; np++; }
        if (w0 & 1u) { end = 1; break; }
    }
    if (!end || off != size) return NULL;
    const u64 h = eng_khash(s_fps_buf, ni * 16u, 0x3C6EF372FE94F82Bull ^ size);
    eng_fps_entry* e = &s_fps[(u32)(h >> 40) & (ENG_FPS_SIZE - 1u)];
    if (e->size == size && e->h == h && e->ni == ni && e->np == np && e->ib && !memcmp(e->ib, s_fps_buf, (size_t)ni * 16u)) {
        *hit = 1;
        return e;
    }
    if (!e->ib || e->icap < ni * 16u) {
        u8* b = (u8*)realloc(e->ib, (size_t)ni * 16u);
        if (!b) return NULL;
        e->ib = b; e->icap = ni * 16u;
    }
    e->size = 0;                            /* filled by the caller after the analysis */
    e->h = h; e->ni = ni; e->np = np;
    memcpy(e->ib, s_fps_buf, (size_t)ni * 16u);
    return e;
}
static void eng_fps_report(void)
{
    static u32 last = ~0u;
    if (g.frames / 600u == last) return;
    static int on = -1;
    if (on < 0) { const char* l = getenv("PS3RECOMP_LIMITS"); on = (l && *l && *l != '0') || getenv("PS3RECOMP_ENG_PROG_STATS"); }
    if (on && last != ~0u)
        fprintf(stderr, "[r8-fp] frames %u..%u: structural memo hits %llu, misses %llu, programs with a branch %llu;"
                        " verify %llu checked, %llu differ\n", last * 600u, g.frames,
                (unsigned long long)s_fpsn[0], (unsigned long long)s_fpsn[1], (unsigned long long)s_fpsn[2],
                (unsigned long long)s_fpsn[3], (unsigned long long)s_fpsn[4]);
    last = g.frames / 600u;
    memset(s_fpsn, 0, sizeof s_fpsn);
}

/* The bound fragment program's memo entry, or NULL when there is none (no
 * program, unmapped, or no end flag within ENG_FP_MAX_BYTES). */
static const eng_fp_memo* eng_fp_current(void)
{
    /* A zero SET_SHADER_PROGRAM is "none", not "the program at offset 0": the
     * register carries the location in its low two bits, so a real program can
     * never read back as zero. */
    if (!rsx_dsp_reg(&g.rsx, 0x08E4)) return NULL;
    u32 loc = 0;
    const u32 off = rsx_dsp_fragment_program(&g.rsx, &loc);
    if (__builtin_expect(!s_fp_cap, 0)) {
        const char* k = getenv("PS3RECOMP_ENG_FP_KPATCH");
        s_fp_kpatch = k && *k == '1';   /* default off: measured no gain (see above) */
        const char* e = getenv("PS3RECOMP_ENG_FP_MEMO");
        /* rsx3: 64 measured WORSE without kpatch (same-address programs with
         * patched constants piled up and were all compared). rsx5: 128 with
         * kpatch was worse too -- the misses stayed (new programs every frame)
         * and each one cleared a cold 32 KB constant block -- so 8 either way. */
        const long n = e ? strtol(e, NULL, 10) : 8L;
        s_fp_cap = n < 1 ? 1u : n > (long)ENG_FP_MEMO_MAX ? ENG_FP_MEMO_MAX : (u32)n;
        fprintf(stderr, "[rsx engine] fragment program memo: %u entries, constant refresh in place %s (PS3RECOMP_ENG_FP_KPATCH)\n",
                s_fp_cap, s_fp_kpatch ? "on" : "off");
    }
    const u64 key = ((u64)loc << 32) | off;
    if (s_fp_kpatch) {
        /* An address can hold several programs in turn (each keeps its own
         * entry, as before); a program whose constants alone changed is
         * refreshed in place instead of taking another entry. First the entry
         * the address hit last, then every entry of the address exactly, then
         * a constant refresh of one of them. */
        const u32 h = (u32)((key * 0x9E3779B97F4A7C15ull) >> 56);
        const u32 hs = s_fp_hint[h];
        const u32 first = (hs && hs <= s_fp_cap && s_fp_sz[hs - 1] && s_fp_key[hs - 1] == key) ? hs - 1u : ~0u;
        /* order: `first` exactly; the others exactly; `first` refreshed; the others refreshed */
        for (int pass = 0; pass < 4; pass++) {
            const int refresh = pass >= 2, only_first = !(pass & 1);
            if (only_first && first == ~0u) continue;
            for (u32 i = only_first ? first : 0u; i < s_fp_cap; i++) {
                if (!only_first && i == first) continue;
                if (s_fp_sz[i] && s_fp_key[i] == key) {
                    eng_fp_memo* m = &s_fp_memo[i];
                    const u8* uc = eng_guest_ptr(NULL, loc, off, m->size);
                    if (uc && (refresh ? eng_fp_kp_refresh(m, uc) : !memcmp(m->bytes, uc, m->size))) {
                        s_fp_use[i] = m->used = ++s_memo_clock;
                        s_fp_hint[h] = (u8)(i + 1);
                        ds_memo_hit[1]++;
                        return m;
                    }
                }
                if (only_first) break;
            }
        }
    } else
    for (u32 i = 0; i < s_fp_cap; i++) {
        if (!s_fp_sz[i] || s_fp_key[i] != key) continue;
        eng_fp_memo* m = &s_fp_memo[i];
        const u8* uc = eng_guest_ptr(NULL, loc, off, m->size);
        if (uc && !memcmp(m->bytes, uc, m->size)) {
            s_fp_use[i] = m->used = ++s_memo_clock;
            ds_memo_hit[1]++;
            return m;
        }
    }
    ds_memo_miss[1]++;
    const u8* uc = eng_guest_ptr(NULL, loc, off, 16);
    u32 size = uc ? rsx_fp_program_size(uc, ENG_FP_MAX_BYTES) : 0;
    if (size) uc = eng_guest_ptr(NULL, loc, off, size);
    if (!uc || !size) return NULL;

    u32 v = 0;
    for (u32 i = 1; i < s_fp_cap; i++)
        if (s_fp_use[i] < s_fp_use[v]) v = i;
    eng_fp_memo* m = &s_fp_memo[v];
    /* (track C) PS3_RSX_GROWBUF: a buffer that holds the program already is kept (the
     * entry is compared and copied by `size` alone); a realloc of the same size was a
     * heap round trip per miss */
    if (!m->bytes || m->bcap < size || !rsx_tc(TC_GROWBUF)) {
        u8* copy = (u8*)realloc(m->bytes, size);
        if (!copy) return NULL;
        m->bytes = copy;
        m->bcap = size;
    }
    memcpy(m->bytes, uc, size);
    m->loc = loc;
    m->off = off;
    m->size = size;
    m->used = ++s_memo_clock;
    s_fp_key[v] = key; s_fp_sz[v] = size; s_fp_use[v] = m->used;
    /* (rsx5) PS3RECOMP_ENG_PROG_CMEMO: the same program bytes analysed before
     * (at any address) -- take that analysis. Everything below is a function
     * of the `size` bytes alone; the entry's copy is compared in full. */
    eng_fpc_entry* ce = NULL;
    u64 ch = 0;
    if (eng_cmemo_on()) {
        uc = m->bytes;                      /* hash, compare and analyse the one copy */
        ch = eng_khash(uc, size, 0x6A09E667F3BCC909ull);
        eng_prog_stats_note(1, ch ^ size);
        ce = &s_fpc[(u32)(ch >> 40) & (ENG_FPC_SIZE - 1u)];
        if (ce->size == size && ce->h == ch && ce->bytes && !memcmp(ce->bytes, uc, size)) {
            m->structural = ce->structural;
            m->constants_ok = ce->constants_ok;
            m->fill = ++s_fp_fill_clock;   /* (M3) */
            m->constants.count = ce->nconst;
            if (ce->nconst) memcpy(m->constants.values, ce->vals, (size_t)ce->nconst * 16u);
            m->tex_mask = ce->tex_mask;
            m->sampled_units = ce->sampled_units;
            m->gamma_cand = ce->gamma_cand;
            m->expand_cand = ce->expand_cand;
            s_fpc_hits++;
            m->kp_ok = 0; m->kp_n = 0;
            if (eng_progfast_env() && !s_fp_kpatch) eng_fp_kp_scan(m);   /* (S2) dl_prog_retarget */
            if (s_fp_kpatch) {
                eng_fp_kp_scan(m);
                s_fp_hint[(u32)((key * 0x9E3779B97F4A7C15ull) >> 56)] = (u8)(v + 1);
            }
            return m;
        }
    }
    /* (r8) PS3RECOMP_ENG_R8 bit 2: the five structure-only results from the structural memo */
    eng_fps_entry* fse = NULL;
    int fs_hit = 0;
    if (eng_r8() & 2) {
        eng_fps_report();
        fse = eng_fps_find(uc, size, &fs_hit);
        if (__builtin_expect(s_r8_verify < 0, 0)) { const char* v = getenv("PS3RECOMP_ENG_R8_VERIFY"); s_r8_verify = v && *v == '1'; }
    }
    const int fs_take = fs_hit && !s_r8_verify;
    m->structural = fs_take ? fse->structural : rsx_fp_structural_hash(uc, size, 1469598103934665603ull);
    m->constants.count = 0;
    /* (rsx-vtx) PS3RECOMP_ENG_FPK_LEAN (default 1; 0 = clear the whole 32 KB
     * block first, as before): a memo miss (new or re-uploaded program, ~170
     * a city frame) cleared 32 KB it never reads past count. (merge) rsx-par's
     * content memo made the same cut on its own (eng_fp_collect_lean, kept for
     * FPK_LEAN=0 with a content-memo entry): the two walks give the same values. */
    static int fpk_lean = -1;
    if (fpk_lean < 0) { const char* le = getenv("PS3RECOMP_ENG_FPK_LEAN"); fpk_lean = !(le && *le == '0'); }
    m->constants_ok = (fpk_lean ? rsx_fp_collect_constants_lean(uc, size, &m->constants)
                       : ce     ? eng_fp_collect_lean(uc, size, &m->constants)
                                : rsx_fp_collect_constants(uc, size, &m->constants)) >= 0;
    m->fill = ++s_fp_fill_clock;   /* (M3) */
    if (fs_take) {
        s_fpsn[0]++;
        m->tex_mask = fse->tex_mask; m->sampled_units = fse->sampled_units;
        m->gamma_cand = fse->gamma_cand; m->expand_cand = fse->expand_cand;
    } else {
    m->tex_mask = rsx_fp_texture_mask(uc, size);
    static const u8 all[RSX_DSP_NUM_TEXTURES] = { 1,1,1,1, 1,1,1,1, 1,1,1,1, 1,1,1,1 };
    m->sampled_units = rsx_fp_texture_units(uc, size);
    m->gamma_cand = rsx_fp_texture_gamma_units(uc, size, all);
    m->expand_cand = rsx_fp_texture_expand_units(uc, size, all);
    if (fs_hit) {                           /* (r8) VERIFY: what the memo would have handed over */
        s_fpsn[3]++;
        if (fse->structural != m->structural || fse->tex_mask != m->tex_mask || fse->sampled_units != m->sampled_units ||
            fse->gamma_cand != m->gamma_cand || fse->expand_cand != m->expand_cand) {
            static u32 nd;
            s_fpsn[4]++;
            if (nd++ < 32u)
                fprintf(stderr, "[r8-verify] fp structural memo #%u: loc %u off 0x%08X size %u: hash %016llx/%016llx"
                                " tex %X/%X units %X/%X gamma %X/%X expand %X/%X\n", nd, loc, off, size,
                        (unsigned long long)fse->structural, (unsigned long long)m->structural, fse->tex_mask, m->tex_mask,
                        fse->sampled_units, m->sampled_units, fse->gamma_cand, m->gamma_cand, fse->expand_cand, m->expand_cand);
        }
    } else if (fse) {                       /* (r8) remembered for the next program with these blocks */
        s_fpsn[1]++;
        fse->structural = m->structural; fse->tex_mask = m->tex_mask; fse->sampled_units = m->sampled_units;
        fse->gamma_cand = m->gamma_cand; fse->expand_cand = m->expand_cand;
        fse->size = size;
    }
    }
    if (ce) {                               /* remembered for the next upload of these bytes */
        const u32 nk = m->constants.count;
        u8* cb = ce->bytes;
        if (!cb || ce->bcap < size || !rsx_tc(TC_GROWBUF)) {   /* (track C) PS3_RSX_GROWBUF */
            cb = (u8*)realloc(ce->bytes, size);
            if (cb) { ce->bytes = cb; ce->bcap = size; }
        }
        u32 (*cv)[4] = ce->vals;
        if (cb && nk > ce->vcap) {
            cv = (u32 (*)[4])realloc(ce->vals, (size_t)nk * 16u);
            if (cv) { ce->vals = cv; ce->vcap = nk; }
        }
        if (cb && (!nk || (cv && nk <= ce->vcap))) {
            memcpy(ce->bytes, uc, size);
            if (nk) memcpy(ce->vals, m->constants.values, (size_t)nk * 16u);
            ce->h = ch; ce->size = size; ce->nconst = nk;
            ce->structural = m->structural; ce->constants_ok = m->constants_ok;
            ce->tex_mask = m->tex_mask; ce->sampled_units = m->sampled_units;
            ce->gamma_cand = m->gamma_cand; ce->expand_cand = m->expand_cand;
        } else ce->size = 0;
        s_fpc_misses++;
    }
    m->kp_ok = 0; m->kp_n = 0;
    if (eng_progfast_env() && !s_fp_kpatch) eng_fp_kp_scan(m);   /* (S2) dl_prog_retarget */
    if (s_fp_kpatch) {
        eng_fp_kp_scan(m);
        s_fp_hint[(u32)((key * 0x9E3779B97F4A7C15ull) >> 56)] = (u8)(v + 1);
    }
    return m;
}

/* Are both of the guest's own programs resident? One answer, used by the
 * layout and by the pipeline, because they must not disagree: the built-in
 * program declares all sixteen inputs, so narrowing the layout for it would
 * leave the pipeline's vertex descriptor short of what the shader reads. */
/* sink_end bumps this per draw. The programs cannot change within one draw,
 * and a draw asks for them several times (pipeline, constants, every texture
 * unit's mask, diagnostics), each a memo scan plus a memcmp of both programs'
 * microcode: answer from the first lookup of the draw. */
static u32 s_draw_serial = 1;

static u32 s_gp_serial;
static const eng_vp_memo* s_gp_vp;
static const eng_fp_memo* s_gp_fp;
static int eng_guest_programs(const eng_vp_memo** out_vp, const eng_fp_memo** out_fp)
{
    if (s_gp_serial != s_draw_serial) {
        eng_prog_stats_frame();             /* (rsx5) PS3RECOMP_ENG_PROG_STATS */
        s_gp_vp = eng_vp_current();
        s_gp_fp = s_gp_vp ? eng_fp_current() : NULL;
        s_gp_serial = s_draw_serial;
    }
    const eng_vp_memo* vp = s_gp_vp;
    const eng_fp_memo* fp = s_gp_fp;
    if (out_vp) *out_vp = vp;
    if (out_fp) *out_fp = fp;
    return vp && fp;
}
/* (rnd1) PS3RECOMP_ENG_DELTA: this draw's programs are the last draw's (the
 * registers, the transform program and the fragment program's bytes are as
 * they were): the lookups' answer for this draw without making them. */
static void eng_guest_programs_carry(const eng_vp_memo* vp, const eng_fp_memo* fp)
{
    s_gp_vp = vp; s_gp_fp = fp;
    s_gp_serial = s_draw_serial;
}

static u64 eng_current_fp_structural(void)
{
    const eng_fp_memo* fpm = NULL;
    return eng_guest_programs(NULL, &fpm) && fpm ? fpm->structural : 0;
}

/* PS3RECOMP_ENG_TEXREG_ONCE (live): the sixteen texture units decoded from
 * the register file once per draw. sink_bind_textures and eng_pipeline_get
 * each decoded all of them, and nothing writes a register between the two.
 * 0 = each decodes its own. */
static int s_texreg_once = -1;
static int s_texgen_on = -1;   /* PS3RECOMP_ENG_TEXGEN, eng_draw_textures */
static u32 s_tex_dec_gen;      /* the texture generation the decoded units are (0: not tracked) */
static void eng_texreg_once_set(int id, int v) { (void)id; __atomic_store_n(&s_texreg_once, v != 0, __ATOMIC_RELAXED); }
/* Read-only: the decoded units themselves, not a copy (copying all sixteen
 * twice a draw was ~0.17 ms of the RSX thread a frame in the pier view). */
static const rsx_dsp_texture* eng_draw_textures(void)
{
    static u32 serial;
    static rsx_dsp_texture c[RSX_DSP_NUM_TEXTURES];
    if (__builtin_expect(s_texreg_once < 0, 0)) ps3_toggle_watch(PS3T_ENG_TEXREG_ONCE, eng_texreg_once_set);
    if (!__atomic_load_n(&s_texreg_once, __ATOMIC_RELAXED)) {
        for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; ++u) rsx_dsp_get_texture(&g.rsx, u, &c[u]);
        serial = 0;
        s_tex_dec_gen = 0;
        return c;
    }
    if (serial != s_draw_serial) {
        /* PS3RECOMP_ENG_TEXGEN (rsx3, default 1; 0 = decode every draw): only
         * when a texture register changed since the last decode. */
        static u32 gen;
        if (__builtin_expect(s_texgen_on < 0, 0)) { const char* e = getenv("PS3RECOMP_ENG_TEXGEN"); s_texgen_on = !(e && e[0] == '0'); }
        const u32 now = g_rsx_dsp_tex_gen;
        if (!s_texgen_on || !gen || gen != now) {
            for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; ++u) rsx_dsp_get_texture(&g.rsx, u, &c[u]);
            gen = now;
        }
        s_tex_dec_gen = s_texgen_on ? gen : 0;
        serial = s_draw_serial;
    }
    return c;
}

/* The layout the active vertex program actually reads. An uncertain analysis
 * falls back to all sixteen registers (rsx_live_draw.c:3625-3643). */
static u32 eng_fx_layout_mask(void);   /* (pc/fx) */
static void eng_vertex_layout(rsx_vertex_layout_plan* layout)
{
    u32 mask = 0xFFFFu;
    const eng_vp_memo* vp = NULL;
    g.vpc_full = 1;
    if (eng_guest_programs(&vp, NULL)) {
        mask = vp->input_mask;
        g.vpc_full = vp->vpc_full;
        g.vpc_lo = vp->vpc_lo;
        g.vpc_n = vp->vpc_n;
    }
    rsx_vertex_layout_plan_init(layout, mask | eng_fx_layout_mask());   /* (pc/fx) an emitter's vertices always have the same five */
}

/* What a draw runs before a title has loaded programs of its own.
 *
 * The reference engine has no fallback and drops such a draw, because a title
 * always has both programs resident by the time it draws anything. A general
 * toolkit does not get to assume that: the host harness's fixed-function modes
 * are exactly this case, and so is the first frame of a title that clears and
 * flips before its first SET_TRANSFORM_PROGRAM. It is written in the same HLSL
 * shape the decompilers emit -- ATTRn inputs, the COLOR0/TEXCOORD varyings, the
 * VPConst block and the viewport epilogue -- so it goes through the one
 * pipeline_create the backend already implements rather than needing a second
 * entry point for a built-in shader.
 *
 * Vertex constant rows 0..3 are the transform when the guest programmed them
 * and identity when it did not: an all-zero matrix would collapse every vertex
 * onto the origin. */
static const char* const kEngFixedVS =
"struct VSInput {\n"
"    float4 a0:ATTR0;  float4 a1:ATTR1;  float4 a2:ATTR2;  float4 a3:ATTR3;\n"
"    float4 a4:ATTR4;  float4 a5:ATTR5;  float4 a6:ATTR6;  float4 a7:ATTR7;\n"
"    float4 a8:ATTR8;  float4 a9:ATTR9;  float4 a10:ATTR10; float4 a11:ATTR11;\n"
"    float4 a12:ATTR12; float4 a13:ATTR13; float4 a14:ATTR14; float4 a15:ATTR15;\n"
"};\n"
"struct VSOutput {\n"
"    float4 pos:SV_Position; float4 col0:COLOR0; float4 col1:COLOR1;\n"
"    float4 fog:FOG;\n"
"    float4 t0:TEXCOORD0; float4 t1:TEXCOORD1; float4 t2:TEXCOORD2; float4 t3:TEXCOORD3;\n"
"    float4 t4:TEXCOORD4; float4 t5:TEXCOORD5; float4 t6:TEXCOORD6; float4 t7:TEXCOORD7;\n"
"    float4 t8:TEXCOORD8; float4 t9:TEXCOORD9;\n"
"};\n"
"cbuffer VPConst : register(b0) {\n"
"    float4 vp_c[512];\n"
"    float4 vp_posscale;\n"
"    float4 vp_posoffset;\n"
"};\n"
"VSOutput main(VSInput input) {\n"
"    float4 _p = float4(dot(vp_c[0], input.a0), dot(vp_c[1], input.a0),\n"
"                       dot(vp_c[2], input.a0), dot(vp_c[3], input.a0));\n"
"    float _m = dot(abs(vp_c[0]), 1.0) + dot(abs(vp_c[1]), 1.0)\n"
"             + dot(abs(vp_c[2]), 1.0) + dot(abs(vp_c[3]), 1.0);\n"
"    if (_m == 0.0) _p = input.a0;\n"
"    VSOutput Out;\n"
"    Out.pos = float4(_p.xyz * vp_posscale.xyz + _p.w * vp_posoffset.xyz, _p.w);\n"
"    Out.col0 = input.a3; Out.col1 = float4(0,0,0,1); Out.fog = (float4)0;\n"
"    Out.t0 = input.a8; Out.t1 = (float4)0; Out.t2 = (float4)0; Out.t3 = (float4)0;\n"
"    Out.t4 = (float4)0; Out.t5 = (float4)0; Out.t6 = (float4)0; Out.t7 = (float4)0;\n"
"    Out.t8 = (float4)0; Out.t9 = (float4)0;\n"
"    return Out;\n"
"}\n";

static const char* const kEngFixedPS =
"struct PSInput {\n"
"    float4 position : SV_POSITION; float4 col0 : COLOR0; float4 col1 : COLOR1;\n"
"    float4 fog : FOG;\n"
"    float4 tc0:TEXCOORD0; float4 tc1:TEXCOORD1; float4 tc2:TEXCOORD2; float4 tc3:TEXCOORD3;\n"
"    float4 tc4:TEXCOORD4; float4 tc5:TEXCOORD5; float4 tc6:TEXCOORD6; float4 tc7:TEXCOORD7;\n"
"};\n"
"float4 main(PSInput input) : SV_TARGET { return input.col0; }\n";

/* User clip planes. NV4097_SET_USER_CLIP_PLANE_CONTROL (0x1478) holds one
 * 4-bit op per plane (bits 0..23, planes 0..5): 0 disabled, 1 ENABLE_LT, 2
 * ENABLE_GE. The vertex program writes the six distances into o[5].yzw and
 * o[6].yzw (o[5].x is fog, o[6].x the point size). As RPCS3 does
 * (fill_user_clip_data + the VP reg_table): GE keeps d >= 0 (factor +1), LT
 * keeps d <= 0 (factor -1), a disabled plane gets 0.5 so it never clips.
 * inFAMOUS 2's planar water reflection (256x256 at 0x0F6F0000) clips the
 * mirrored scene at the water plane this way; without it the riverbed and
 * everything under the surface was drawn into the reflection.
 * Returns the op per plane, two bits each (0 = no plane enabled), the form
 * rsx_vp_apply_user_clip takes. PS3RECOMP_ENG_USER_CLIP=0 ignores the
 * register (the old behaviour). */
static u32 eng_user_clip_key(void)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("PS3RECOMP_ENG_USER_CLIP"); on = e ? atoi(e) : 1; }
    if (!on) return 0;
    static u32 m_gen, m_val;   /* (rsx5) PS3RECOMP_ENG_MISCGEN, as eng_vtex_mask */
    const u32 now = __atomic_load_n(&g_rsx_dsp_misc_gen, __ATOMIC_RELAXED);
    if (eng_miscgen_on() && m_gen == now) return m_val;
    const u32 ctl = rsx_dsp_reg(&g.rsx, 0x1478u);
    u32 key = 0;
    for (u32 p = 0; p < 6; p++) {
        const u32 op = (ctl >> (p * 4u)) & 0xFu;
        if (op == 1u || op == 2u) key |= op << (p * 2u);
    }
    m_gen = now; m_val = key;
    return key;
}

/* Drawstats split of eng_pipeline_get (defined with the rest of drawstats
 * below): programs + FP constants, key hashing, table scan. */
static u64 ds_pk_ns[3], ds_pk_scanned;
static int eng_ds_enabled(void);
static u64 eng_ds_now(void);

/* Open-addressed index over g.pipelines by key (value = entry index + 1).
 * Entries are only ever appended, so it catches up with the table when it is
 * next used; a table that shrank (shutdown, re-init) is indexed again. */
#define ENG_PIDX_SIZE (ENG_MAX_PIPELINES * 2u)
static u32 s_pidx[ENG_PIDX_SIZE];
static u32 s_pidx_n;
static int s_pidx_on = -1;
static void eng_pidx_set(int id, int v) { (void)id; __atomic_store_n(&s_pidx_on, v != 0, __ATOMIC_RELAXED); }
static inline u32 eng_pidx_slot(u64 key)
{
    key ^= key >> 33; key *= 0xFF51AFD7ED558CCDull; key ^= key >> 33;
    return (u32)key & (ENG_PIDX_SIZE - 1u);
}
static void eng_pidx_sync(void)
{
    if (s_pidx_n == g.n_pipelines) return;
    if (s_pidx_n > g.n_pipelines) { memset(s_pidx, 0, sizeof s_pidx); s_pidx_n = 0; }
    for (; s_pidx_n < g.n_pipelines; s_pidx_n++) {
        u32 p = eng_pidx_slot(g.pipelines[s_pidx_n].key);
        while (s_pidx[p]) p = (p + 1) & (ENG_PIDX_SIZE - 1u);
        s_pidx[p] = s_pidx_n + 1;
    }
}

/* (shader064) PS3RECOMP_ENG_PROG_BYTES=<dir> (test aid, off by default): every guest program a new
 * pipeline is made from, once each, as the bytes the RSX reads -- <dir>\fp_<structural hash>.bin
 * (the fragment program's ucode as it sits in guest memory) and vp_<hash>.bin (the vertex program's
 * instructions as uploaded) -- plus <dir>\progs.tsv (kind, hash, size, guest location/offset). For
 * the shader-harvest question (frame-time.md §6.3 item 2, step 0): are these bytes stored as they are
 * in the game's files? The files stay on this PC (game-derived: never shipped or committed). */
static void eng_prog_bytes_dump(char kind, u64 h, const void* p, u32 n, u32 loc, u32 off)
{
    static int on = -1; static char dir[512]; static u64 seen[8192]; static u32 nseen;
    if (on < 0) { const char* e = getenv("PS3RECOMP_ENG_PROG_BYTES"); on = e && *e; if (on) snprintf(dir, sizeof dir, "%s", e); }
    if (!on || !h || !p || !n || nseen >= 6144u) return;
    const u64 k = h ^ (u64)(u8)kind << 56;
    u32 q = (u32)(k * 0x9E3779B97F4A7C15ull >> 51);
    while (seen[q]) { if (seen[q] == k) return; q = (q + 1u) & 8191u; }
    seen[q] = k; nseen++;
    char path[600];
    snprintf(path, sizeof path, "%s/%cp_%016llx.bin", dir, kind, (unsigned long long)h);
    FILE* f = fopen(path, "wb");
    if (f) { fwrite(p, 1, n, f); fclose(f); }
    snprintf(path, sizeof path, "%s/progs.tsv", dir);
    if ((f = fopen(path, "a")) != NULL) {
        fprintf(f, "%cp\t%016llx\t%u\t%u\t%08x\n", kind, (unsigned long long)h, n, loc, off);
        fclose(f);
    }
}

/* The pipeline for this draw, built once per distinct key. A negative result
 * is cached too (handle 0), so a program pair that will not translate is not
 * retried on every draw of every frame. */
/* (m4) PS3_PC_GPUSKIN: a list draw with a skin block (PCR_OP_SKIN, rsx_pcr_lists.c) whose vertices go the raw way
 * is drawn with its vertex program's skinning twin (rsx_vp_apply_skin): the unskinned vertices, bones and palette
 * from the block (backend set_skin), vertex v of the draw = element e0 + v of the segment. Any other way (no raw
 * staging, a run past the block) draws the job's own CPU-skinned vertices as before. [gpuskin] line every 600
 * frames: skinned / declined. */
#include "../../include/ps3emu/ps3_pcr.h"
extern const pcr_skin* g_pcr_skin;
extern u32 g_pcr_skin_key;
/* (m4c) the skinned draw's palette / vertex rows (rsx_pcr_lists.c: a skin block's, or an owned mesh's with the list's
 * palette) and an owned mesh's indexes (PCR_OP_MESH, PS3_PC_GPUSKIN=4): read instead of the guest's index array */
extern const float* g_pcr_skin_pal;
extern const float* g_pcr_skin_vtx;
extern const u8* g_pcr_mesh_idx;
extern u32 g_pcr_mesh_nidx;
extern int g_pcr_skin_static;
/* (pc/skin) the draw's character poses, in the skinning buffer (g_pcr_skin_pal is NULL then) */
#include "../../include/ps3emu/pc_skin.h"
#include "pc_fx.h"   /* (pc/fx) PS3_PC_FXGPU: the particle emitters on the GPU */
extern const pcr_pose* g_pcr_pose;
static struct { int on; u32 e0, n, key; u64 n_on, n_off, n_cpu, n_lost; u64 fail_vp[8]; u32 nfail;
                u64 own_n, own_fast, own_ns; } s_skin;   /* (m4f) owned-mesh draws: fetches, without guest arrays, ns */
/* (small spoons 2) the last engine draw of a GPU-skinned owned mesh, for the native executor's capture: its run of the
 * mesh (e0, n), its remapped index count and topology; ok = drawn that way (raw, skinned, indexed triangles) */
static struct { int ok; u32 e0, n, n_draw, frame; } s_npsk;
/* (m4f) PS3_PC_MESH_FAST (default 1; only with PS3_PC_GPUSKIN=4): an owned mesh's draw (PCR_OP_MESH) reads no guest
 * vertex arrays -- the skinning twin replaces every array it has, so each gets one constant (0,0,0,1) element (stride
 * 0: w = 1 as a float3 / CMP fetch gives it) instead of converting the stale guest bytes, and no vertex-cache hash */
static int s_mesh_fast = -1;
static int eng_mesh_fast(void)
{
    if (__builtin_expect(s_mesh_fast < 0, 0)) { const char* e = getenv("PS3_PC_MESH_FAST"); s_mesh_fast = !(e && *e == '0'); }
    return s_mesh_fast;
}
/* (m4) PS3_PC_GPUSKIN=3: the job did not skin (pcr_skin.pad bit 0), so a draw of the block that is not skinned on the
 * GPU is skinned here, on the CPU, from the block: the position and stream slots of the fetched vertices (raw arrays:
 * float3 per slot; float4 layout: 16 bytes a slot) for elements e0 .. e0 + n. 0 = not possible (counted lost). */
static void eng_skin_one(const pcr_skin* sk, u32 el, float pos[3], float sa[3], float sb[3])
{
    const float* vr = g_pcr_skin_vtx + (size_t)el * 16u;
    const float* pal = g_pcr_skin_pal;
    const pcr_pose* ps = g_pcr_pose;
    const float* const pc = ps ? pc_skin_ram(ps->cur) : NULL;
    const float* const pp = ps ? pc_skin_ram(ps->prev) : NULL;
    u32 bi, bw; memcpy(&bi, &vr[12], 4); memcpy(&bw, &vr[13], 4);
    float m[12] = { 0 };
    for (u32 j = 0; j < 4; j++) {
        const float w = (float)((bw >> (8u * j)) & 255u) * (1.0f / 255.0f);
        const u32 i = (bi >> (8u * j)) & 255u;
        if (w == 0.0f || i >= sk->npal) continue;
        if (ps) {   /* (pc/skin) the two poses' matrices of the bone, blended (vk_skin_inst_hlsl.h) */
            u32 bg; memcpy(&bg, &vr[14u + (j >> 1)], 4);
            const u32 b = (bg >> (16u * (j & 1u))) & 0xFFFFu;
            if (!pc || !pp || b >= ps->bones) continue;
            for (u32 e = 0; e < 12; e++) {
                const float o = (e & 3u) == 3u ? ps->org[e >> 2] - ps->move[e >> 2] : 0.0f, q = pp[12u * b + e] - o;
                m[e] += w * (q + ((pc[12u * b + e] - o) - q) * ps->w);
            }
        } else for (u32 e = 0; e < 12; e++) m[e] += w * pal[12u * i + e];
    }
    for (u32 r = 0; r < 3; r++) pos[r] = m[4 * r] * vr[0] + m[4 * r + 1] * vr[1] + m[4 * r + 2] * vr[2] + m[4 * r + 3];
    for (u32 sidx = 0; sidx < 2; sidx++) {
        const float* n = vr + 4 + 4 * sidx;
        float* o = sidx ? sb : sa;
        const int cof = (g_pcr_skin_key >> (12 + sidx)) & 1u;
        if (cof) {
            const float* r0 = m; const float* r1 = m + 4; const float* r2 = m + 8;
            const float c0[3] = { r1[1] * r2[2] - r1[2] * r2[1], r1[2] * r2[0] - r1[0] * r2[2], r1[0] * r2[1] - r1[1] * r2[0] };
            const float c1[3] = { r2[1] * r0[2] - r2[2] * r0[1], r2[2] * r0[0] - r2[0] * r0[2], r2[0] * r0[1] - r2[1] * r0[0] };
            const float c2[3] = { r0[1] * r1[2] - r0[2] * r1[1], r0[2] * r1[0] - r0[0] * r1[2], r0[0] * r1[1] - r0[1] * r1[0] };
            o[0] = c0[0] * n[0] + c0[1] * n[1] + c0[2] * n[2];
            o[1] = c1[0] * n[0] + c1[1] * n[1] + c1[2] * n[2];
            o[2] = c2[0] * n[0] + c2[1] * n[1] + c2[2] * n[2];
        } else for (u32 r = 0; r < 3; r++) o[r] = m[4 * r] * n[0] + m[4 * r + 1] * n[1] + m[4 * r + 2] * n[2];
        if ((g_pcr_skin_key >> 14) & 1u) {
            const float l = o[0] * o[0] + o[1] * o[1] + o[2] * o[2];
            if (l > 0.0f) { const float k = 1.0f / sqrtf(l); o[0] *= k; o[1] *= k; o[2] *= k; }
        }
    }
}
/* the skin data of the next raw draw: its run (e0, n) of the piece's vertex rows, its palette or its character's poses */
static void eng_set_skin(u32 e0, u32 n)
{
    const float* const v = g_pcr_skin_vtx + (size_t)e0 * 16u;
    if (g_pcr_pose) { if (g.be->set_skin_pose) g.be->set_skin_pose(g.be->user, g_pcr_pose, v, n * 4u); }
    else g.be->set_skin(g.be->user, g_pcr_skin_pal, g_pcr_skin->npal * 3u, v, n * 4u);
}
static int eng_skin_cpu(const rsx_vertex_layout_plan* layout, u32 e0, u32 n)
{
    const pcr_skin* sk = g_pcr_skin;
    if (!sk || !(sk->pad & 1u) || (u64)e0 + n > sk->numv) return 0;
    const u32 key = g_pcr_skin_key;
    const u32 at[3] = { key & 15u, (key >> 4) & 15u, (key >> 8) & 15u };
    int slot[3];
    for (int i = 0; i < 3; i++) slot[i] = at[i] < 15u ? layout->slot_by_attr[at[i]] : -1;
    if (slot[0] < 0) return 0;
    for (u32 v = 0; v < n; v++) {
        float p[3], a[3], b[3];
        eng_skin_one(sk, e0 + v, p, a, b);
        const float* src[3] = { p, a, b };
        for (int i = 0; i < 3; i++) {
            if (slot[i] < 0) continue;
            float* d;
            if (dc.raw) {
                const rsx_be_raw_attr* ra = &dc.raw_attr[slot[i]];
                if (ra->type != 2 || ra->size < 3 || !ra->stride) return 0;
                d = (float*)(dc.raw_buf + ra->offset + (size_t)v * ra->stride);
            } else {
                if (!dc.verts || !layout->stride) return 0;
                d = (float*)((u8*)dc.verts + (size_t)v * layout->stride + 16u * (u32)slot[i]);
            }
            d[0] = src[i][0]; d[1] = src[i][1]; d[2] = src[i][2];
        }
    }
    return 1;
}
/* (GitHub #178) PS3_PC_GPUSKIN_VERIFY=1 with PS3_PC_GPUSKIN=1 (the job skins too, the block is kept): every GPU-skinned
 * draw's model (eng_skin_one, the twin's maths) against the job's own output that the draw's raw arrays hold (float3
 * position, CMP streams decoded), per vertex. [gpuskin-verify] lines: the first mismatching draws with the vertex and
 * what the output matches instead (the other stream, the unskinned input, the negation), a summary every 600 frames. */
static int s_skv = -1;
static u64 s_skv_n[8];   /* draws, vertices, bad pos, bad A, bad B, draws with a bad vertex */
static u32 s_skv_said;
static u64 s_skv_vp;
static int eng_skv_on(void)
{
    if (__builtin_expect(s_skv < 0, 0)) { const char* e = getenv("PS3_PC_GPUSKIN_VERIFY"); s_skv = e && *e == '1'; }
    return s_skv;
}
static const float* eng_skv_attr(int slot, u32 v)
{
    if (slot < 0 || !dc.raw) return NULL;
    const rsx_be_raw_attr* ra = &dc.raw_attr[slot];
    if (ra->type != 2 || ra->size < 3) return NULL;
    return (const float*)(dc.raw_buf + ra->offset + (size_t)v * ra->stride);
}
static float eng_skv_d(const float* a, const float* b, float sgn)
{
    float m = 0.0f;
    for (int i = 0; i < 3; i++) { const float d = fabsf(a[i] - sgn * b[i]); m = d > m ? d : m; }
    return m;
}
static void eng_skin_verify(const rsx_vertex_layout_plan* layout, u32 e0, u32 n, u64 vp_id)
{
    const pcr_skin* sk = g_pcr_skin;
    if (!sk || (sk->pad & 1u) || (u64)e0 + n > sk->numv) return;
    const u32 key = g_pcr_skin_key;
    const u32 at[3] = { key & 15u, (key >> 4) & 15u, (key >> 8) & 15u };
    int slot[3];
    for (int i = 0; i < 3; i++) slot[i] = at[i] < 15u ? layout->slot_by_attr[at[i]] : -1;
    u32 bad[3] = { 0, 0, 0 }, first = ~0u, fs = 0;
    float worst[3] = { 0, 0, 0 };
    for (u32 v = 0; v < n; v++) {
        float m[3][3];
        eng_skin_one(sk, e0 + v, m[0], m[1], m[2]);
        for (int i = 0; i < 3; i++) {
            const float* o = eng_skv_attr(slot[i], v);
            if (!o) continue;
            float d = eng_skv_d(o, m[i], 1.0f);
            if (i == 0) { const float mag = fmaxf(fmaxf(fabsf(m[0][0]), fabsf(m[0][1])), fmaxf(fabsf(m[0][2]), 1e-3f)); d /= mag; }
            const float tol = i == 0 ? 1e-3f : 0.02f;
            worst[i] = d > worst[i] ? d : worst[i];
            if (d > tol) { bad[i]++; if (first == ~0u) { first = v; fs = (u32)i; } }
        }
    }
    s_skv_n[0]++; s_skv_n[1] += n; s_skv_n[2] += bad[0]; s_skv_n[3] += bad[1]; s_skv_n[4] += bad[2];
    if (first == ~0u) return;
    s_skv_n[5]++;
    if (s_skv_said >= 60) return;
    s_skv_said++;
    const u32 v = first;
    float m[3][3];
    eng_skin_one(sk, e0 + v, m[0], m[1], m[2]);
    const float* vr = g_pcr_skin_vtx + (size_t)(e0 + v) * 16u;
    const float* o[3] = { eng_skv_attr(slot[0], v), eng_skv_attr(slot[1], v), eng_skv_attr(slot[2], v) };
    static const float z3[3] = { 0, 0, 0 };
    for (int i = 0; i < 3; i++) if (!o[i]) o[i] = z3;
    u32 bi, bw; memcpy(&bi, &vr[12], 4); memcpy(&bw, &vr[13], 4);
    fprintf(stderr, "[gpuskin-verify] vp %016llx key %08X numv %u npal %u e0 %u n %u: bad pos %u A %u B %u (worst %.3g %.3g %.3g), "
            "first v %u (stream %u) bones %08X w %08X\n", (unsigned long long)vp_id, key, sk->numv, sk->npal, e0, n,
            bad[0], bad[1], bad[2], worst[0], worst[1], worst[2], v, fs, bi, bw);
    fprintf(stderr, "[gpuskin-verify]   pos out (%.4g %.4g %.4g) model (%.4g %.4g %.4g) in (%.4g %.4g %.4g)\n",
            o[0][0], o[0][1], o[0][2], m[0][0], m[0][1], m[0][2], vr[0], vr[1], vr[2]);
    for (int i = 1; i < 3; i++)
        fprintf(stderr, "[gpuskin-verify]   %c attr %u out (%.4f %.4f %.4f) model (%.4f %.4f %.4f) in (%.4f %.4f %.4f) | out vs model %.3f, "
                "-model %.3f, other model %.3f, in %.3f, other in %.3f\n", i == 1 ? 'A' : 'B', at[i],
                o[i][0], o[i][1], o[i][2], m[i][0], m[i][1], m[i][2], vr[4 * i], vr[4 * i + 1], vr[4 * i + 2],
                eng_skv_d(o[i], m[i], 1.0f), eng_skv_d(o[i], m[i], -1.0f), eng_skv_d(o[i], m[3 - i], 1.0f),
                eng_skv_d(o[i], vr + 4 * i, 1.0f), eng_skv_d(o[i], vr + 4 * (3 - i), 1.0f));
}
static void eng_skin_verify_report(void)
{
    if (!s_skv_n[0]) return;
    fprintf(stderr, "[gpuskin-verify] frame %u: %llu draws (%llu with a bad vertex), %llu vertices: bad position %llu, stream A %llu, stream B %llu\n",
            g.frames, (unsigned long long)s_skv_n[0], (unsigned long long)s_skv_n[5], (unsigned long long)s_skv_n[1],
            (unsigned long long)s_skv_n[2], (unsigned long long)s_skv_n[3], (unsigned long long)s_skv_n[4]);
    memset(s_skv_n, 0, sizeof s_skv_n);
}
#include "rsx_eng_harvest.inc"   /* (preload, shader harvest stage 2) the programs of the game's shader file */

/* ---- (preload, shader harvest stage 3) the shader text of a pipeline, from its recipe -----------------------
 * Everything eng_pipeline_get did between "no pipeline has this key" and pipeline_create -- the two decompilers and
 * every pass over their text -- as one function of the recipe (eng_xlate) and the two programs' bytes, so the draw
 * path and the title-screen harvest (rsx_eng_harvest_text) make the same text from the same values. The draw path
 * fills the recipe from its draw and calls it with its own buffers; the harvest calls it with a recipe read from
 * shaders.xrc and the programs found in the game's shader file, on a pipeline worker.
 *   want_nconst  the constant count the draw's program memo has (the text is refused when the decompiler counts
 *                another); ~0u = not checked (the harvest: a recipe only exists for a pipeline that was made)
 *   tmp          scratch of ps_cap bytes;  fbf_orig: the fragment text before the framebuffer-fetch pass (NULL: not
 *                kept);  no_fbf: that pass left out (the draw path's fallback when the backend refuses the variant)
 *   hv           the harvest: no log lines, no counters, none of the draw path's "said" budgets
 * The decompilers and passes keep static scratch and are not all re-entrant, so every call is made under
 * s_text_mx; the draw thread goes first (s_text_want). Settings read at text time (alpha AA, shadow
 * filter, vendor paths) are this run's in both callers. */
static pthread_mutex_t s_text_mx = PTHREAD_MUTEX_INITIALIZER;
static volatile int s_text_want;
static void eng_text_lock(int draw)
{
    if (draw) {
        __atomic_store_n(&s_text_want, 1, __ATOMIC_RELEASE);
        pthread_mutex_lock(&s_text_mx);
        __atomic_store_n(&s_text_want, 0, __ATOMIC_RELEASE);
    } else {
        while (__atomic_load_n(&s_text_want, __ATOMIC_ACQUIRE)) usleep(50);
        pthread_mutex_lock(&s_text_mx);
    }
}
static void eng_text_unlock(void) { pthread_mutex_unlock(&s_text_mx); }
/* (realistic smoke, PS3_PC_FX_SMOKE_REAL) The lit particle programs read one picture a puff, the same for all: wisps are cut into
 * it by a noise in the world, so each pixel of a cloud has its own thickness and shade, and they change as the smoke drifts. The
 * vertex program hands the place over in an output it does not use; w = 1 only for the puffs the compute pass marked (their glow
 * is 1 + 1/1024, pc_fx_gpu.h), all others are drawn as before. 1 = done, 0 = not such a program, -1 = no room / another text */
static int eng_smoke_text(char* vs, u32 vs_cap, char* ps, u32 ps_cap)
{
    static const char out7[] = "Out.t7=o[14];", smp[] = "(rsx_tex[1].Sample(rsx_samp[1], ((input.tc0).xyzw).xy)); h[", tail[] = "].xyzw = _v.xyzw; }", mainp[] = "PSOutput main(";
    static const char vfix[] =
        "\n    { float3 _la = input.a8.xyz, _c = cross(input.a0.xyz - vp_c[467].xyz, _la); float _l = dot(_c, _c);\n"
        "      _c = _l > 0.0 ? _c / sqrt(_l) : (float3)0; float3 _w = input.a9.z * _la + input.a9.w * input.a8.w * _c;\n"
        "      Out.t7 = float4(input.a0.xyz * 0.4 + _w, input.a10.x > 1.0003 && input.a10.x < 1.0016 ? 1.0 : 0.0); }\n";
    static const char pfn[] =
        "float _smk_h(float3 p) { p = frac(p * float3(0.1031, 0.1030, 0.0973)); p += dot(p, p.yxz + 33.33); return frac((p.x + p.y) * p.z); }\n"
        "float _smk_n(float3 p) { float3 i = floor(p), f = p - i; f = f * f * (3.0 - 2.0 * f); float2 o = float2(0.0, 1.0);\n"
        "  float4 a = float4(_smk_h(i), _smk_h(i + o.yxx), _smk_h(i + o.xyx), _smk_h(i + o.yyx)), b = float4(_smk_h(i + o.xxy), _smk_h(i + o.yxy), _smk_h(i + o.xyy), _smk_h(i + o.yyy));\n"
        "  a = lerp(a, b, f.z); a.xy = lerp(a.xz, a.yw, f.x); return lerp(a.x, a.y, f.y); }\n"
        "float4 _smk(float4 t, float4 w) { [branch] if (w.w < 0.5 || t.w < 0.004) return t;\n"
        "  float n = _smk_n(w.xyz / 62.0) * 0.6 + _smk_n(w.xyz / 24.0 + 7.3) * 0.4, e = saturate((n - 0.3) * 2.7);\n"
        "  t.w *= lerp(1.45 * e, 1.0, 0.25 + 0.35 * t.w); t.w = min(t.w, 1.0); t.xyz *= 0.66 + 0.68 * n; return t; }\n";
    if (!strstr(vs, "a3:ATTR3") || !strstr(vs, "a8:ATTR8") || !strstr(vs, "a9:ATTR9") || !strstr(vs, "a10:ATTR10") || !strstr(vs, "vp_c[467]") || strstr(vs, "o[14].")) return 0;
    char *a = strstr(ps, smp), *m = strstr(ps, mainp), *v = strstr(vs, out7);
    if (!a || !m || !v || !strstr(ps, "tc7:TEXCOORD7") || strstr(ps, "input.tc7")) return 0;
    char num[4]; u32 n = 0;
    for (char* q = a + sizeof smp - 1; n < 2u && *q >= '0' && *q <= '9'; q++) num[n++] = *q;
    num[n] = 0;
    a += sizeof smp - 1 + n;
    if (!n || strncmp(a, tail, sizeof tail - 1)) return -1;
    a += sizeof tail - 1;
    char call[64];
    const size_t c = (size_t)snprintf(call, sizeof call, "\n    h[%s] = _smk(h[%s], input.tc7);", num, num), lp = strlen(ps), lv = strlen(vs);
    if (lp + c + sizeof pfn >= ps_cap || lv + sizeof vfix >= vs_cap) return -1;
    memmove(a + c, a, lp + 1 - (size_t)(a - ps)); memcpy(a, call, c);
    memmove(m + sizeof pfn - 1, m, lp + c + 1 - (size_t)(m - ps)); memcpy(m, pfn, sizeof pfn - 1);
    v += sizeof out7 - 1;
    memmove(v + sizeof vfix - 1, v, lv + 1 - (size_t)(v - vs)); memcpy(v, vfix, sizeof vfix - 1);
    return 1;
}
static void eng_make_text(const eng_xlate* x, const u8* vp_uc, const u8* fp_uc, u32 want_nconst,
                          char* vs, u32 vs_cap, char* ps, u32 ps_cap, char* tmp, char* fbf_orig,
                          int no_fbf, int hv, int* out_vi, int* out_fi, u32* out_fbf_applied, int* out_skin_fail,
                          u32* out_nconst)
{
    const rsx_be_render_state* rs = &x->rs;
    const u64 in_vp = x->vp_hash, in_fp = x->fp_struct;
    const u32 fp_ctrl = x->fp_ctrl, fp_ctrl_key = x->fp_ctrl_key, ucp = x->ucp, dbz = x->dbz;
    const u32 shade_bf = x->shade_bf, fx_off = x->fx_off, dof_pf = x->dof_pf;
    int vi = 1, fi = 1;
    u32 nconst = 0;
    *out_skin_fail = 0;
    vi = rsx_vp_decompile_compact_ex(vp_uc, x->vp_instrs * 16u, x->vtex_mask,
                                     x->layout_mask, vs,
                                     vs_cap);
    if (vi > 0 && x->skin_key) {   /* (m4) PS3_PC_GPUSKIN: a text it cannot rewrite stays the plain program */
        const int r = rsx_vp_apply_skin(vs, vs_cap, x->skin_key);
        static u32 said;
        if (!hv && said++ < 4) fprintf(stderr, "[gpuskin] vertex program %016llx: skinning twin (key 0x%08X) %s\n",
                                (unsigned long long)in_vp, x->skin_key, r > 0 ? "built" : "NOT built (text not in the expected form)");
        if (r <= 0) *out_skin_fail = 1;   /* the draw path: this program's draws go unskinned from here on */
    }
    if (vi > 0 && ucp) {
        if (rsx_vp_apply_user_clip(vs, vs_cap, ucp) < 0) vi = -1;
        static u32 said;
        if (!hv && said++ < 8)
            fprintf(stderr, "[rsx engine] user clip planes 0x%06X (ops 0x%03X) in a vertex program%s\n",
                    hv ? 0u : rsx_dsp_reg(&g.rsx, 0x1478u), ucp, vi > 0 ? "" : ": NOT applied (unexpected text)");
    }
    fi = rsx_fp_decompile_buffered_shadow_color_expand_vol_ex(fp_uc, x->fp_size, fp_ctrl, x->cube_mask, x->vol_mask,
            x->shadow_mask ? x->shadow : NULL, x->gamma_units ? x->gamma_masks : NULL,
            x->expand_units ? x->expand_masks : NULL,
            ps, ps_cap, &nconst);
    if (fi > 0 && want_nconst != ~0u && nconst != want_nconst) fi = -1;
    if (fi > 0 && x->srgb_output &&
        rsx_fp_apply_srgb_output(ps, ps_cap) < 0)
        fi = -1;
    if (fi > 0 && rs->alpha_test_enable &&
        rsx_fp_apply_alpha_test_buffered(ps, ps_cap,
                                         rs->alpha_func) < 0)
        fi = -1;
    /* [aa] PS3RECOMP_ALPHA_AA: the test keeps thin cut-outs at a distance
     * (mip) and becomes a coverage mask in MSAA passes (cov). A text it
     * cannot rewrite keeps the plain test. */
    if (fi > 0 && rs->alpha_test_enable && (rsx_fp_alpha_aa_mip() || rsx_fp_alpha_aa_cov())) {
        const int r = rsx_fp_apply_alpha_aa(ps, ps_cap, rs->alpha_func,
                                            (fp_ctrl_key & RSX_FP_CTRL_DEPTH_EXPORT) != 0);
        if (!hv) { if (r > 0) g_eng_aa_progs[0]++; else if (r == 0) g_eng_aa_progs[1]++; else g_eng_aa_progs[2]++; }
        static u32 said;
        if (!hv && ((r < 0 && said < 4) || (r > 0 && g_eng_aa_progs[0] == 1))) {
            said += r < 0;
            fprintf(stderr, "[aa] alpha-tested fp %016llx (func 0x%04X): %s\n", (unsigned long long)in_fp,
                    rs->alpha_func, r > 0 ? "first program with the thin-cut-out test (more not logged)"
                                          : "WARNING: text not the alpha test's own, plain test kept");
        }
    }
    if (fi > 0 && (fp_ctrl_key & RSX_FP_CTRL_DEPTH_EXPORT)) {
        if (rsx_fp_apply_depth_export(ps, ps_cap) < 0) fi = -1;
        static u32 said;
        if (!hv && said++ < 8)
            fprintf(stderr, "[rsx engine] depth export (shader control 0x%08X) in a fragment program%s\n",
                    fp_ctrl, fi > 0 ? "" : ": NOT applied (unexpected text)");
    }
    if (fi > 0 && dbz && rsx_fp_apply_depth_bounds(ps, ps_cap, dbz - 1u) < 0) {
        static u32 said;   /* drawn unbounded rather than dropped */
        if (!hv && said++ < 8)
            fprintf(stderr, "[rsx engine] depth bounds NOT applied to fp %016llx (unexpected text)\n",
                    (unsigned long long)in_fp);
    }
    /* PS3RECOMP_ENG_FP_PATCH=<fp hash>:<from>:<to>[;<fp hash>:<from>:<to>...]:
     * DIAGNOSTIC. Replace every <from> with <to> in that fragment program's
     * generated HLSL before it is compiled -- a hypothesis about one program's
     * math tested in a run, without a rebuild. */
    if (fi > 0) { const char* e = getenv("PS3RECOMP_ENG_FP_PATCH");
        while (e && *e) {
            char* d; const u64 h = strtoull(e, &d, 16);
            if (*d != ':') break;
            const char* from = d + 1; const char* c1 = strchr(from, ':'); if (!c1) break;
            const char* to = c1 + 1; const char* c2 = strchr(to, ';');
            const size_t fl = (size_t)(c1 - from), tl = c2 ? (size_t)(c2 - to) : strlen(to);
            if (h == in_fp && fl) {
                size_t o = 0; u32 hits = 0;
                for (const char* q = ps; *q && o + tl + 1 < ps_cap; ) {
                    if (!strncmp(q, from, fl)) { memcpy(tmp + o, to, tl); o += tl; q += fl; hits++; }
                    else tmp[o++] = *q++;
                }
                tmp[o] = 0; memcpy(ps, tmp, o + 1);
                if (!hv) fprintf(stderr, "[rsx engine] FP_PATCH %016llx: %u replacement(s)\n", (unsigned long long)h, hits);
            }
            e = c2 ? c2 + 1 : NULL;
        } }
    /* PS3RECOMP_ENG_SHADE_BACKFACE: right after the composite reads the sun
     * mask (unit 2's R into h4), a receiver without stencil bit 7 (cc0.w, the
     * program's own flag) whose N.L (h5.z, normal . sun) is negative counts as
     * shadowed. Sampled after h5.z and cc0.w are set, before h4.x is used. */
    if (fi > 0 && shade_bf) {
        static const char anchor[] = "h[4].xyzw = _v.xyzw; }";
        static const char fix[] = "\n    /* PS3RECOMP_ENG_SHADE_BACKFACE */ if (cc0.w == 0.0 && h[5].z < 0.0) h[4].x = 0.0;";
        char* at = strstr(ps, "rsx_tex2.Sample(");
        at = at ? strstr(at, anchor) : NULL;
        const size_t len = strlen(ps);
        if (at && len + sizeof fix < ps_cap && strstr(ps, "cc0.w = _v.w;") && strstr(ps, "h[5].z = _v.z;")) {
            at += sizeof anchor - 1;
            memmove(at + sizeof fix - 1, at, len + 1 - (size_t)(at - ps));
            memcpy(at, fix, sizeof fix - 1);
            static u32 said; if (!hv && said++ < 2) fprintf(stderr, "[rsx engine] shade-backface: composite %016llx patched\n", (unsigned long long)in_fp);
        } else { static u32 said; if (!hv && said++ < 2) fprintf(stderr, "[rsx engine] shade-backface: composite %016llx NOT patched (unexpected text)\n", (unsigned long long)in_fp); }
    }
    /* PS3RECOMP_DOF=0 / PS3RECOMP_EDGE_BLUR=0: the DOF/edge-blur pass with
     * those weights at 0 (see ENG_DOF_BLEND_FP). Each term must appear
     * exactly once in the text the decompiler made, else it is left alone. */
    if (fi > 0 && fx_off) {
        int ok_dof = 1, ok_edge = 1;
        memcpy(tmp, ps, strlen(ps) + 1);
        if (fx_off & 1u)
            ok_dof = eng_hlsl_replace(tmp, ps_cap, "((fp_constants[4]).xxxx)", "((float4)0)") == 1 &&
                     eng_hlsl_replace(tmp, ps_cap, "((fp_constants[5]).xxxx)", "((float4)0)") == 1;
        if (ok_dof && (fx_off & 2u))
            ok_edge = eng_hlsl_replace(tmp, ps_cap, "((input.tc0).zzzz)", "((float4)0)") == 1;
        if (ok_dof && ok_edge) memcpy(ps, tmp, strlen(tmp) + 1);
        static u32 said;
        if (!hv && said++ < 8)
            fprintf(stderr, "[rsx engine] game post fx: depth of field %s, edge blur %s (fp %016llx)%s\n",
                    (fx_off & 1u) ? "OFF" : "on", (fx_off & 2u) ? "OFF" : "on", (unsigned long long)in_fp,
                    ok_dof && ok_edge ? "" : ": NOT applied (unexpected text)");
    }
    /* (dofres) PS3RECOMP_DOF_RES: a draw into a depth-of-field target reads
     * its scaled inputs one PS3 texel at a time (rsx_fp_prefilter). */
    if (fi > 0 && dof_pf) {
        const int r = rsx_fp_prefilter(ps, ps_cap, dof_pf, x->dof_gw, x->dof_gh);
        static u32 said;
        if (!hv && said++ < 8)
            fprintf(stderr, "[dofres] fp %016llx: units 0x%X read %s\n", (unsigned long long)in_fp, dof_pf,
                    r > 0 ? "through the prefilter" : r == 0 ? "as they are (no 2D sample of them)" : "as they are (NOT applied: no room)");
    }
    /* PS3RECOMP_ENG_FBFETCH: the units that read their own target. */
    u32 fbf_applied = 0;
    if (fi > 0 && x->fbf_cand && !no_fbf) {
        if (fbf_orig) memcpy(fbf_orig, ps, strlen(ps) + 1);
        if (rsx_fp_apply_fbfetch(ps, ps_cap, x->fbf_cand, x->fbf_att, x->fbf_sel, &fbf_applied) < 0)
            fbf_applied = 0;
    }
    if (fi > 0 && vi > 0) {
        const int r = eng_smoke_text(vs, vs_cap, ps, ps_cap);
        static u32 said;
        if (r && !hv && said++ < 8) fprintf(stderr, "[fxgpu] smoke: fp %016llx %s\n", (unsigned long long)in_fp, r > 0 ? "can draw wisps" : "NOT changed (unexpected text)");
    }
    if (fi > 0) eng_aa_lod(ps, ps_cap, hv);   /* [aa] the mip level the thin-cut-out test reads */
    /* PS3RECOMP_ENG_TEXT_DUMP=<fp hex>[,<fp hex>..] (diagnostic): the final text of every pipeline made with one of
     * these fragment programs (the HUD's: 2921adcb9c915692,c27f8c01b940df8a). */
    { static const char* td; static int tinit; if (!tinit) { td = getenv("PS3RECOMP_ENG_TEXT_DUMP"); tinit = 1; }
      for (const char* e = hv ? NULL : td; e && *e; ) {
          char* q; const u64 h = strtoull(e, &q, 16);
          if (q == e) break;
          if (h == in_fp) fprintf(stderr, "[engtext] vp %016llx\n%s\n[engtext] fp %016llx\n%s\n[engtext] end\n",
                                  (unsigned long long)in_vp, vs, (unsigned long long)in_fp, ps);
          e = *q == ',' ? q + 1 : q;
      } }
    *out_vi = vi; *out_fi = fi; *out_fbf_applied = fbf_applied; *out_nconst = nconst;
}

u32 rsx_eng_xlate_size(void) { return (u32)sizeof(eng_xlate); }   /* this build's shader recipe (shaders.xrc records of another size are not ours) */
/* (preload, shader harvest) rsx_draw_engine.h: the text of the recipe `blob` (an eng_xlate out of shaders.xrc) from
 * the programs of the game's shader file. 1 = vs / ps made and *out_rs the recipe's render state; 0 = one of its
 * programs is not in the file; -1 = another build's recipe, or the text cannot be made. Any thread. */
int rsx_eng_harvest_text(const rsx_eng_harvest* hv, const void* blob, u32 blob_size, int no_fbf,
                         char* vs, u32 vs_cap, char* ps, u32 ps_cap, char* tmp, rsx_be_render_state* out_rs)
{
    return rsx_eng_harvest_text_info(hv, blob, blob_size, no_fbf, vs, vs_cap, ps, ps_cap, tmp, out_rs, NULL);
}
int rsx_eng_harvest_text_info(const rsx_eng_harvest* hv, const void* blob, u32 blob_size, int no_fbf,
                              char* vs, u32 vs_cap, char* ps, u32 ps_cap, char* tmp, rsx_be_render_state* out_rs, u32 info[2])
{
    eng_xlate x;
    if (!hv || !blob || blob_size != (u32)sizeof x) return -1;
    memcpy(&x, blob, sizeof x);
    if (x.version != RSX_ENG_XLATE_VERSION || x.size != (u32)sizeof x) return -1;
    const u8* fp_uc = eng_hv_fp(hv, x.fp_struct, x.fp_size);
    const u8* vp_uc = eng_hv_vp(hv, x.vp_hash, x.vp_instrs);
    if (!fp_uc || !vp_uc) return 0;
    int vi = 0, fi = 0, skin_fail = 0;
    u32 fbf = 0, nconst = 0;
    eng_text_lock(0);
    eng_make_text(&x, vp_uc, fp_uc, ~0u, vs, vs_cap, ps, ps_cap, tmp, NULL, no_fbf, 1, &vi, &fi, &fbf, &skin_fail, &nconst);
    eng_text_unlock();
    if (vi <= 0 || fi <= 0 || skin_fail) return -1;
    if (out_rs) *out_rs = x.rs;
    if (info) { info[0] = nconst; info[1] = fbf; }
    return 1;
}
/* (shader-once) rsx_draw_engine.h: a recipe as today's draws record it. One recorded before PS3_PIPE_USED_UNITS names the
 * leftovers on idle units too; without them many recipes are one. 1 = its programs are in the file. */
int rsx_eng_harvest_canon(const rsx_eng_harvest* hv, void* blob, u32 blob_size)
{
    eng_xlate x;
    if (!hv || !blob || blob_size != (u32)sizeof x) return 0;
    memcpy(&x, blob, sizeof x);
    if (x.version != RSX_ENG_XLATE_VERSION || x.size != (u32)sizeof x) return 0;
    const u8* fp_uc = eng_hv_fp(hv, x.fp_struct, x.fp_size);
    if (!fp_uc || !eng_hv_vp(hv, x.vp_hash, x.vp_instrs)) return 0;
    if (eng_used_units_on() && (x.cube_mask | x.vol_mask)) {
        const u32 m = rsx_fp_texture_units(fp_uc, x.fp_size);
        x.cube_mask &= m; x.vol_mask &= m;
        memcpy(blob, &x, sizeof x);
    }
    return 1;
}
/* the texture kinds a recipe names (0 = plain 2D ones only); and whether today's draws leave the idle units' out */
u32 rsx_eng_xlate_kinds(const void* blob, u32 blob_size)
{
    eng_xlate x;
    if (!blob || blob_size != (u32)sizeof x) return 0;
    memcpy(&x, blob, sizeof x);
    return x.cube_mask | x.vol_mask;
}
int rsx_eng_used_units(void) { return eng_used_units_on(); }
/* (hitch20) rsx_draw_engine.h. Of the render state the text reads the alpha test and the backend's split
 * (vk_eng_sblend_lanes) a signed blend; the targets' number and format are not in the text at all. */
int (*g_rsx_eng_ready)(const void* blob, u32 blob_size, rsx_eng_ready_text* out);
int g_rsx_eng_ready_check;
static void eng_ready_check(const eng_xlate* x, const u8* vp_uc, const u8* fp_uc, const rsx_eng_ready_text* rt)
{
    static u32 n, bad;
    char* const b = (char*)malloc(3u * sizeof s_ps_hlsl);
    if (!b) return;
    char* const vs = b; char* const ps = b + sizeof s_ps_hlsl;
    int vi = 0, fi = 0, sf = 0, no_fbf = x->fbf_cand && !rt->fbf;      /* (a form the backend refuses is kept without that pass) */
    u32 fbf = 0, nc = 0;
    eng_text_lock(1);
    eng_make_text(x, vp_uc, fp_uc, g.fp_constants->count, vs, (u32)sizeof s_vs_hlsl, ps, (u32)sizeof s_ps_hlsl,
                  b + 2u * sizeof s_ps_hlsl, NULL, no_fbf, 1, &vi, &fi, &fbf, &sf, &nc);
    eng_text_unlock();
    const int v = strcmp(vs, rt->vs) != 0, p = strcmp(ps, rt->ps) != 0;
    n++;
    if (vi <= 0 || fi <= 0 || sf || v || p || fbf != rt->fbf) {
        if (++bad <= 16u) fprintf(stderr, "[ahead] CHECK: vp %016llx fp %016llx: the title's text differs (vertex %d, fragment %d, made %d %d)\n",
                                  (unsigned long long)x->vp_hash, (unsigned long long)x->fp_struct, v, p, vi, fi);
    }
    if (!(n & (n - 1u)) || !(n % 256u)) fprintf(stderr, "[ahead] CHECK: %u texts compared, %u differ\n", n, bad);
    free(b);
}
int rsx_eng_text_key(const void* blob, u32 blob_size, u64 key[2])
{
    eng_xlate x;
    if (!blob || blob_size != (u32)sizeof x) return 0;
    memcpy(&x, blob, sizeof x);
    if (x.version != RSX_ENG_XLATE_VERSION || x.size != (u32)sizeof x) return 0;
    const rsx_be_render_state r = x.rs;
    memset(&x.rs, 0, sizeof x.rs);
    x.rt_count = x.rt_fmt = x.pad = 0;
    if (r.alpha_test_enable) { x.rs.alpha_test_enable = 1; x.rs.alpha_func = r.alpha_func; }
    if (r.blend_enable && (r.eq_rgb == 0xF006u || r.eq_a == 0xF006u)) {
        x.rs.blend_enable = 1;
        x.rs.sf_rgb = r.sf_rgb; x.rs.df_rgb = r.df_rgb; x.rs.eq_rgb = r.eq_rgb;
        x.rs.sf_a = r.sf_a; x.rs.df_a = r.df_a; x.rs.eq_a = r.eq_a;
    }
    const u64 s = rsx_fp_text_settings() ^ (u64)(rsx_vp_precise() != 0) ^ ((u64)g_rsx_fbf_ms * (u64)!!x.fbf_cand << 56);
    key[0] = eng_khash(&x, (u32)sizeof x, s);
    key[1] = eng_fnv1a(&x, (u32)sizeof x, 0xBB67AE8584CAA73Bull ^ s);
    return 1;
}

static u32 eng_pipeline_get(const rsx_vertex_layout_plan* layout,
                            const rsx_be_render_state* rs,
                            rsx_be_format rt_fmt, u32 rt_count, int* out_fixed)
{
    *out_fixed = 1;
    (void)eng_fastkey_on();   /* s_fastkey read below */
    const eng_vp_memo* vp = NULL;
    const eng_fp_memo* fp = NULL;
    /* No resident program pair means the built-in one; see kEngFixedVS. */
    const u64 pk0 = eng_ds_enabled() ? eng_ds_now() : 0;
    const int fixed = !eng_guest_programs(&vp, &fp);
    const u8* vp_uc = fixed ? NULL : (const u8*)(g.rsx.vp + vp->start * 4);
    const u8* fp_uc = fixed ? NULL : eng_guest_ptr(NULL, fp->loc, fp->off, fp->size);
    const u32 vp_instrs = fixed ? 0 : vp->instrs, fp_size = fixed ? 0 : fp->size;

    const u32 fp_ctrl  = rsx_dsp_shader_control(&g.rsx);
    /* Integer framebuffer sRGB output (upstream PR #304, ported): a nonzero
     * SET_SHADER_PACKER asks the ROP for linear-to-sRGB on 8-bit colour
     * targets written from the half register file. */
    const u32 srgb_output = !fixed && rsx_fp_srgb_output_enabled(
        rsx_dsp_reg(&g.rsx, 0x1FECu), fp_ctrl, rs->alpha_ref_format & 0x1Fu);
    { static int said = 0;
      if (srgb_output && !said) { said = 1;
          fprintf(stderr, "[rsx engine] sRGB framebuffer output in use (packer=0x%X, fmt=0x%X)\n",
                  rsx_dsp_reg(&g.rsx, 0x1FECu), rs->alpha_ref_format & 0x1Fu); } }
    /* Every unit decoded once for the masks below (they took five decodes
     * of all sixteen units and three microcode walks per draw). */
    const rsx_dsp_texture* tex = eng_draw_textures();
    const u32 vtex_mask = eng_vtex_mask();
    /* (rsx3) PS3RECOMP_ENG_TEXGEN: everything below is a function of the
     * decoded units, the fragment program's analyses and the shadow switches
     * alone -- reused while none of them changed (no texture register write
     * since the decode, same program memo, same switch epoch). ~3% of the RSX
     * thread a draw in the city. */
    static struct {
        int valid; u32 gen, epoch; const eng_fp_memo* fp; u64 fps; u32 gc, ec, su;
        u32 cube, vol, gamma_units, expand_units, shadow_mask;
        u8 gm[RSX_DSP_NUM_TEXTURES], em[RSX_DSP_NUM_TEXTURES];
        rsx_fp_shadow_desc sh[RSX_DSP_NUM_TEXTURES];
    } dm;
    { static int watched; if (!watched) { watched = 1; ps3_toggle_watch(PS3T_ENG_SHADOW_CMP, eng_shadow_cmp_set);
                                          ps3_toggle_watch(PS3T_ENG_SHADOW_D24, eng_shadow_d24_set); } }
    const int dm_hit = s_texgen_on > 0 && s_tex_dec_gen && dm.valid && dm.gen == s_tex_dec_gen &&
                       dm.epoch == __atomic_load_n(&s_shadow_epoch, __ATOMIC_RELAXED) && dm.fp == fp &&
                       (fixed || (dm.fps == fp->structural && dm.gc == fp->gamma_cand &&
                                  dm.ec == fp->expand_cand && dm.su == fp->sampled_units));
    s_dlx_pk[0]++; s_dlx_pk[1] += (u64)(dm_hit != 0);   /* (fastdraw) */
    u32 cube_mask, vol_mask, gamma_units = 0, expand_units = 0, shadow_mask = 0;
    u8 gamma_masks[RSX_DSP_NUM_TEXTURES] = {0};
    u8 expand_masks[RSX_DSP_NUM_TEXTURES] = {0};
    rsx_fp_shadow_desc shadow[RSX_DSP_NUM_TEXTURES] = {{0}};
    if (dm_hit) {
        cube_mask = dm.cube; vol_mask = dm.vol;
        gamma_units = dm.gamma_units; expand_units = dm.expand_units; shadow_mask = dm.shadow_mask;
        memcpy(gamma_masks, dm.gm, sizeof gamma_masks);
        memcpy(expand_masks, dm.em, sizeof expand_masks);
        memcpy(shadow, dm.sh, sizeof shadow);
    } else {
    const u32 dm_epoch = __atomic_load_n(&s_shadow_epoch, __ATOMIC_RELAXED);
    cube_mask = eng_cube_mask(tex);
    vol_mask = eng_volume_mask(tex);
    if (!fixed && eng_used_units_on()) { cube_mask &= fp->sampled_units; vol_mask &= fp->sampled_units; }
    /* Texture input gamma (upstream PR #305, ported): TEXTURE_ADDRESS bits
     * 20..23 ask for sRGB-to-linear on the sampled lanes. Only units the
     * program actually fetches through count, so an idle unit's state does
     * not fork the pipeline. */
    if (!fixed) for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; ++u) {
        const rsx_dsp_texture* t = &tex[u];
        if (t->enabled && (fp->gamma_cand & (1u << u)))
            gamma_masks[u] = rsx_texture_gamma_mask(t->format, t->remap, t->filter, t->wrap);
        if (gamma_masks[u]) gamma_units |= 1u << u;
    }
    for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; ++u)
        if (!(gamma_units & (1u << u))) gamma_masks[u] = 0;
    /* Texture sign expansion: SET_TEXTURE_ADDRESS's UNSIGNED_REMAP_BIASED
     * asks that every fetch come back re-centred to -1..1 (EXP_TEX fetches
     * as x*2-1). inFAMOUS 2's deferred composite reads its normals G-buffer
     * that way. Same rule as gamma: only units the program samples count. */
    if (!fixed) for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; ++u) {
        const rsx_dsp_texture* t = &tex[u];
        if (t->enabled && (fp->expand_cand & (1u << u)))
            expand_masks[u] = rsx_texture_expand_mask(t->format, t->remap, t->filter, t->wrap);
        if (expand_masks[u]) expand_units |= 1u << u;
    }
    for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; ++u)
        if (!(expand_units & (1u << u))) expand_masks[u] = 0;
    /* Depth textures with comparison enabled return visibility, not raw
     * depth (upstream PR #302, adapted: this engine has no UN-unit scaling). */
    const u32 sampled_units = fixed ? 0 : fp->sampled_units;
    for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; u++) {
        if (!(sampled_units & (1u << u))) continue;
        const rsx_dsp_texture* t = &tex[u];
        rsx_fp_shadow_desc_from_texture(&shadow[u], t->format, t->dimension,
            t->cubemap, t->mipmaps, t->filter, t->wrap, t->control0);
        if (shadow[u].enabled) shadow_mask |= 1u << u;
    }
    if (s_texgen_on > 0 && s_tex_dec_gen) {
        dm.valid = 1; dm.gen = s_tex_dec_gen; dm.epoch = dm_epoch; dm.fp = fp;
        dm.fps = fixed ? 0 : fp->structural; dm.gc = fixed ? 0 : fp->gamma_cand;
        dm.ec = fixed ? 0 : fp->expand_cand; dm.su = fixed ? 0 : fp->sampled_units;
        dm.cube = cube_mask; dm.vol = vol_mask; dm.gamma_units = gamma_units;
        dm.expand_units = expand_units; dm.shadow_mask = shadow_mask;
        memcpy(dm.gm, gamma_masks, sizeof dm.gm); memcpy(dm.em, expand_masks, sizeof dm.em);
        memcpy(dm.sh, shadow, sizeof dm.sh);
    }
    }
    { static int said = 0;
      if (expand_units && !said) { said = 1;
          fprintf(stderr, "[rsx engine] texture sign expansion in use (units 0x%X)\n", expand_units); } }
    { static int said = 0;
      if (gamma_units && !said) { said = 1;
          fprintf(stderr, "[rsx engine] texture gamma decode in use (units 0x%X)\n", gamma_units); } }

    static const rsx_fp_constant_block no_constants;
    g.fp_constants = fixed ? &no_constants : &fp->constants;
    if (!fixed && (!fp->constants_ok || !fp_uc)) return 0;

    /* Identity: the vertex program's own bytes, the fragment program's
     * STRUCTURE (its inline constants are hoisted into the buffered block, so
     * a constant change must not be a new pipeline), the export-width bit of
     * SHADER_CONTROL, the cube and vertex-texture masks, the input layout,
     * and the structural render state. */
    const u64 pk1 = pk0 ? eng_ds_now() : 0;
    /* Consecutive draws nearly always repeat every input of the key: reuse
     * the last key when they all compare equal. The render state is zeroed
     * before it is decoded (rsx_draw_engine_decode_render_state), so a byte
     * compare of it is a field compare. The hash over the render state was
     * 2.7% of the RSX thread per draw (T-0016). */
    static struct {
        int valid, fixed;
        u64 vp_hash, fp_struct;
        u32 fp_ctrl_key, cube_mask, vol_mask, vtex_mask, layout_mask, layout_stride, rt_count;
        u32 shadow_mask, srgb_output, gamma_units, expand_units, ucp, dbz, shade_bf, fx_off;
        u32 dof_pf; u16 dof_gw[16], dof_gh[16];   /* (dofres) */
        u32 fbf_cand; u8 fbf_att[16]; u8 fbf_sel[16][4];
        u8 gamma_masks[RSX_DSP_NUM_TEXTURES];
        u8 expand_masks[RSX_DSP_NUM_TEXTURES];
        rsx_fp_shadow_desc shadow[RSX_DSP_NUM_TEXTURES];
        rsx_be_format rt_fmt;
        rsx_be_render_state rs;
        u64 key;
    } kmemo;
    /* SHADER_CONTROL bits 1..3: the program replaces the fragment depth with
     * r1.z (CELL_GCM_SHADER_CONTROL_DEPTH_EXPORT). inFAMOUS 2 downsamples its
     * depth buffer that way (a full-screen pass with the colour mask off,
     * title screen p104, SHADER_CONTROL 0x2500844E, into the 512x288 zeta
     * at 0x0F770000) for the soft particles to test and fade against
     * (FP 169a61d2fe6f3f76 reads it back as A8R8G8B8); without the export
     * that buffer held the full-screen triangle's own z instead of the
     * scene's depth.
     * PS3RECOMP_ENG_DEPTH_EXPORT=0 ignores the bits (the old behaviour). */
    static int depth_export_on = -1;
    if (depth_export_on < 0) { const char* e = getenv("PS3RECOMP_ENG_DEPTH_EXPORT"); depth_export_on = e ? atoi(e) : 1; }
    const u32 fp_ctrl_key = fp_ctrl & (depth_export_on ? (0x40u | RSX_FP_CTRL_DEPTH_EXPORT) : 0x40u);
    const u64 in_vp = fixed ? 0 : vp->hash, in_fp = fixed ? 0 : fp->structural;
    s_skv_vp = in_vp;   /* (GitHub #178) eng_skin_verify's log */
    if (!fixed && !in_fp) return 0;
    const u32 ucp = fixed ? 0 : eng_user_clip_key();
    const u32 dbz = fixed ? 0 : s_dbz.unit;   /* depth-bounds emulation: the copy's unit + 1 */
    /* PS3RECOMP_ENG_SHADE_BACKFACE: the composite's back-face fix is part of
     * that program's identity, so a live change builds the other variant. */
    if (__builtin_expect(__atomic_load_n(&s_shade_backface, __ATOMIC_RELAXED) < 0, 0)) {
        const char* e = getenv("PS3RECOMP_ENG_SHADE_BACKFACE");
        __atomic_store_n(&s_shade_backface, !(e && *e == '0'), __ATOMIC_RELAXED);
        ps3_toggle_watch(PS3T_ENG_SHADE_BACKFACE, eng_shade_backface_set);
    }
    const u32 shade_bf = (!fixed && in_fp == ENG_SHADE_BACKFACE_FP)
                       ? (u32)__atomic_load_n(&s_shade_backface, __ATOMIC_RELAXED) : 0u;
    /* PS3RECOMP_DOF / PS3RECOMP_EDGE_BLUR: which terms of the game's
     * DOF/edge-blur pass are off (bit 0 depth of field, bit 1 edge blur). */
    if (__builtin_expect(__atomic_load_n(&s_fx_dof, __ATOMIC_RELAXED) < 0, 0)) {
        __atomic_store_n(&s_fx_edge, eng_fx_on(getenv("PS3RECOMP_EDGE_BLUR")), __ATOMIC_RELAXED);
        __atomic_store_n(&s_fx_dof_mode, eng_fx_dof_mode_of(getenv("PS3RECOMP_DOF")), __ATOMIC_RELAXED);
        eng_fx_dof_frame();   /* (dofov) =play: from the title's view */
    }
    const u32 fx_off = (!fixed && in_fp == ENG_DOF_BLEND_FP)
                     ? (u32)(!__atomic_load_n(&s_fx_dof, __ATOMIC_RELAXED)) |
                       (u32)(!__atomic_load_n(&s_fx_edge, __ATOMIC_RELAXED)) << 1
                     : 0u;
    /* (dofres) PS3RECOMP_DOF_RES: the units sink_bind_textures sends through
     * the prefilter, and the guest's size of each (its text has them) */
    const u32 dof_pf = fixed ? 0u : s_dofpf.mask;
    u64 key;
    if (kmemo.valid && kmemo.fixed == fixed && kmemo.vp_hash == in_vp && kmemo.fp_struct == in_fp &&
        kmemo.fp_ctrl_key == fp_ctrl_key && kmemo.cube_mask == cube_mask && kmemo.vol_mask == vol_mask &&
        kmemo.vtex_mask == vtex_mask && kmemo.layout_mask == layout->mask &&
        kmemo.layout_stride == layout->stride && kmemo.rt_count == rt_count &&
        kmemo.rt_fmt == rt_fmt &&
        /* (rsx5, FASTKEY) the alpha reference and its format are not key
         * inputs: a fade animating the reference keeps the memo */
        (s_fastkey ? (!memcmp(&kmemo.rs, rs, offsetof(rsx_be_render_state, alpha_ref_raw)) &&
                      !memcmp(&kmemo.rs.blend_enable, &rs->blend_enable,
                              sizeof *rs - offsetof(rsx_be_render_state, blend_enable)))
                   : !memcmp(&kmemo.rs, rs, sizeof *rs)) &&
        kmemo.shadow_mask == shadow_mask && kmemo.srgb_output == srgb_output &&
        kmemo.gamma_units == gamma_units && kmemo.ucp == ucp && kmemo.dbz == dbz &&
        kmemo.shade_bf == shade_bf && kmemo.fx_off == fx_off && kmemo.dof_pf == dof_pf &&
        (!dof_pf || (!memcmp(kmemo.dof_gw, s_dofpf.gw, sizeof kmemo.dof_gw) &&
                     !memcmp(kmemo.dof_gh, s_dofpf.gh, sizeof kmemo.dof_gh))) &&
        (!gamma_units || !memcmp(kmemo.gamma_masks, gamma_masks, sizeof gamma_masks)) &&
        kmemo.expand_units == expand_units &&
        (!expand_units || !memcmp(kmemo.expand_masks, expand_masks, sizeof expand_masks)) &&
        (!shadow_mask || !memcmp(kmemo.shadow, shadow, sizeof shadow)) &&
        kmemo.fbf_cand == s_fbf.cand &&
        (!s_fbf.cand || (!memcmp(kmemo.fbf_att, s_fbf.att, sizeof s_fbf.att) &&
                         !memcmp(kmemo.fbf_sel, s_fbf.sel, sizeof s_fbf.sel)))) {
        key = kmemo.key;
        s_dlx_pk[2]++;   /* (fastdraw) */
        goto key_done;
    }
    key = 1469598103934665603ull;
    /* (rsx5) PS3RECOMP_ENG_FASTKEY (default 1; 0 = FNV-1a a byte at a time,
     * as before): the same inputs in the same order, mixed eight bytes at a
     * step (eng_khash). The key only indexes this run's pipeline table
     * (g.pipelines; the disk caches key on the shader text), so the function
     * may change. The byte-serial FNV over ~250 bytes -- the render state
     * alone is 31 fields -- was ~1000 cycles a key-memo miss. */
#define ENG_KH(ptr, n) (key = s_fastkey ? eng_khash((ptr), (u32)(n), key) : eng_fnv1a((ptr), (u32)(n), key))
    if (fixed) {
        static const u32 fixed_tag = 0x4E464958u;   /* "XIFN" */
        ENG_KH(&fixed_tag, sizeof fixed_tag);
    } else {
        ENG_KH(&vp->hash, sizeof vp->hash);
        ENG_KH(&fp->structural, sizeof fp->structural);
        ENG_KH(&fp_ctrl_key, sizeof fp_ctrl_key);
        if (srgb_output) ENG_KH(&srgb_output, sizeof srgb_output);
        if (gamma_units) ENG_KH(gamma_masks, sizeof gamma_masks);
        if (expand_units) ENG_KH(expand_masks, sizeof expand_masks);
        ENG_KH(&cube_mask, sizeof cube_mask);
        if (vol_mask) ENG_KH(&vol_mask, sizeof vol_mask);
        if (shadow_mask) {
            ENG_KH(&shadow_mask, sizeof shadow_mask);
            ENG_KH(shadow, sizeof shadow);
        }
        ENG_KH(&vtex_mask, sizeof vtex_mask);
        if (ucp) ENG_KH(&ucp, sizeof ucp);
        if (s_fbf.cand) {   /* PS3RECOMP_ENG_FBFETCH */
            ENG_KH(&s_fbf.cand, sizeof s_fbf.cand);
            ENG_KH(s_fbf.att, sizeof s_fbf.att);
            ENG_KH(s_fbf.sel, sizeof s_fbf.sel);
        }
        if (dbz) { const u32 tag = 0x5A424400u | dbz; ENG_KH(&tag, sizeof tag); }
        if (shade_bf) { const u32 tag = 0x53424631u; ENG_KH(&tag, sizeof tag); }   /* "SBF1" */
        if (fx_off) { const u32 tag = 0x46584F00u | fx_off; ENG_KH(&tag, sizeof tag); }   /* "FXO" */
        if (dof_pf) {   /* (dofres) */
            const u32 tag = 0x444F4650u; ENG_KH(&tag, sizeof tag);   /* "DOFP" */
            ENG_KH(&dof_pf, sizeof dof_pf);
            ENG_KH(s_dofpf.gw, sizeof s_dofpf.gw);
            ENG_KH(s_dofpf.gh, sizeof s_dofpf.gh);
        }
    }
    ENG_KH(&layout->mask, sizeof layout->mask);
    ENG_KH(&layout->stride, sizeof layout->stride);
    ENG_KH(&rt_fmt, sizeof rt_fmt);
    /* How many colour attachments the pass will have is pipeline identity:
     * a host API matches the two against each other. */
    ENG_KH(&rt_count, sizeof rt_count);
#undef ENG_KH
    if (s_fastkey) {
        /* rsx_draw_engine_hash_render_state's fields: all but the alpha
         * reference and its format (all u32, no padding: two runs) */
        key = eng_khash(rs, (u32)offsetof(rsx_be_render_state, alpha_ref_raw), key);
        key = eng_khash(&rs->blend_enable, (u32)(sizeof *rs - offsetof(rsx_be_render_state, blend_enable)), key);
    } else
        key = rsx_draw_engine_hash_render_state(rs, key);
    kmemo.valid = 1; kmemo.fixed = fixed; kmemo.vp_hash = in_vp; kmemo.fp_struct = in_fp;
    kmemo.fp_ctrl_key = fp_ctrl_key; kmemo.cube_mask = cube_mask; kmemo.vol_mask = vol_mask; kmemo.vtex_mask = vtex_mask;
    kmemo.layout_mask = layout->mask; kmemo.layout_stride = layout->stride;
    kmemo.rt_count = rt_count; kmemo.rt_fmt = rt_fmt; memcpy(&kmemo.rs, rs, sizeof *rs);
    kmemo.shadow_mask = shadow_mask; memcpy(kmemo.shadow, shadow, sizeof shadow);
    kmemo.srgb_output = srgb_output;
    kmemo.gamma_units = gamma_units; kmemo.expand_units = expand_units; kmemo.ucp = ucp; kmemo.dbz = dbz;
    kmemo.shade_bf = shade_bf; kmemo.fx_off = fx_off;
    kmemo.dof_pf = dof_pf; memcpy(kmemo.dof_gw, s_dofpf.gw, sizeof kmemo.dof_gw); memcpy(kmemo.dof_gh, s_dofpf.gh, sizeof kmemo.dof_gh);
    memcpy(kmemo.expand_masks, expand_masks, sizeof expand_masks); memcpy(kmemo.gamma_masks, gamma_masks, sizeof gamma_masks);
    kmemo.fbf_cand = s_fbf.cand; memcpy(kmemo.fbf_att, s_fbf.att, sizeof s_fbf.att); memcpy(kmemo.fbf_sel, s_fbf.sel, sizeof s_fbf.sel);
    kmemo.key = key;
key_done:;
    if (s_skin.on) for (u32 i = 0; i < s_skin.nfail; i++) if (s_skin.fail_vp[i] == in_vp) s_skin.on = 0;
    if (s_skin.on) key ^= 0x9E3779B97F4A7C15ull * (u64)s_skin.key;   /* (m4) the skinning twin */

    const u64 pk2 = pk0 ? eng_ds_now() : 0;
    /* Consecutive draws mostly share a pipeline: try the last hit first. */
    static u32 last_hit;
    /* PS3RECOMP_ENG_PIPE_INDEX (live): a miss on last_hit used to scan the
     * whole table, and New Marais builds ~1000 pipelines; the open-addressed
     * index finds the entry by key instead. 0 = the scan. */
    if (__builtin_expect(s_pidx_on < 0, 0)) ps3_toggle_watch(PS3T_ENG_PIPE_INDEX, eng_pidx_set);
    if (s_pidx_on) {
        eng_pidx_sync();
        u32 i = ENG_INVALID;
        if (last_hit < g.n_pipelines && g.pipelines[last_hit].key == key) i = last_hit;
        else for (u32 p = eng_pidx_slot(key); s_pidx[p]; p = (p + 1) & (ENG_PIDX_SIZE - 1u))
            if (g.pipelines[s_pidx[p] - 1].key == key) { i = s_pidx[p] - 1; break; }
        if (i != ENG_INVALID) {
            last_hit = i;
            *out_fixed = g.pipelines[i].fixed;
            s_fbf.applied = g.pipelines[i].fbf;
            if (pk0) {
                const u64 pk3 = eng_ds_now();
                ds_pk_ns[0] += pk1 - pk0; ds_pk_ns[1] += pk2 - pk1; ds_pk_ns[2] += pk3 - pk2;
                ds_pk_scanned += 1;
            }
            return g.pipelines[i].handle;
        }
    } else
    for (u32 n = 0; n <= g.n_pipelines; n++) {   /* n = 0 is last_hit, then 0.. */
        const u32 i = n ? n - 1u : last_hit;
        if (n && i == last_hit) continue;
        if (i < g.n_pipelines && g.pipelines[i].key == key) {
            last_hit = i;
            *out_fixed = g.pipelines[i].fixed;
            s_fbf.applied = g.pipelines[i].fbf;
            if (pk0) {
                const u64 pk3 = eng_ds_now();
                ds_pk_ns[0] += pk1 - pk0; ds_pk_ns[1] += pk2 - pk1; ds_pk_ns[2] += pk3 - pk2;
                ds_pk_scanned += n + 1;
            }
            return g.pipelines[i].handle;
        }
    }
    if (g.n_pipelines >= ENG_MAX_PIPELINES) {
        rsx_lim_event(RSX_LIM_PIPELINES, 0, "engine pipeline table full: the draw is dropped");
        return 0;
    }

    const uint64_t ft_c0 = PS3_FT_ON() ? ps3_ft_now() : 0;
    u32 handle = 0;
    int vi = 1, fi = 1;
    u32 nconst = 0, fbf_applied = 0;
    static char fbf_orig[sizeof s_ps_hlsl];
    /* (shader064) the guest programs this pipeline is made from, for the backend's recipes (read in
     * pipeline_create, on this thread): the VP hash and the FP's structural hash (inline constants out) */
    g_rsx_eng_prog_vp = in_vp; g_rsx_eng_prog_fp = in_fp;
    g_rsx_eng_xlate = NULL; g_rsx_eng_xlate_size = 0;
    int ready = 0, ready_no = 0;                    /* (hitch20) */
    const char* vs_t; const char* ps_t;
    rsx_eng_ready_text rt;
make_text:
    vi = fi = 1;
    vs_t = s_vs_hlsl; ps_t = s_ps_hlsl;
    if (fixed) {
        snprintf(s_vs_hlsl, sizeof s_vs_hlsl, "%s", kEngFixedVS);
        snprintf(s_ps_hlsl, sizeof s_ps_hlsl, "%s", kEngFixedPS);
    } else {   /* (preload) the text's inputs: what eng_make_text reads, and the backend's shader recipe (shaders.xrc) */
        eng_xlate* x = &s_xlate;
        _Static_assert(sizeof x->dof_gw == sizeof s_dofpf.gw && sizeof x->fbf_att == sizeof s_fbf.att &&
                       sizeof x->fbf_sel == sizeof s_fbf.sel && sizeof x->shadow == sizeof shadow &&
                       sizeof x->gamma_masks == sizeof gamma_masks && sizeof x->expand_masks == sizeof expand_masks,
                       "eng_xlate follows the key's inputs");
        memset(x, 0, sizeof *x);
        x->version = RSX_ENG_XLATE_VERSION; x->size = (u32)sizeof *x;
        x->vp_hash = in_vp; x->fp_struct = in_fp;
        x->vp_instrs = vp_instrs; x->fp_size = fp_size; x->fp_ctrl = fp_ctrl; x->fp_ctrl_key = fp_ctrl_key;
        x->cube_mask = cube_mask; x->vol_mask = vol_mask; x->vtex_mask = vtex_mask; x->layout_mask = layout->mask;
        x->shadow_mask = shadow_mask; x->srgb_output = srgb_output; x->gamma_units = gamma_units;
        x->expand_units = expand_units; x->ucp = ucp; x->dbz = dbz; x->shade_bf = shade_bf; x->fx_off = fx_off;
        x->dof_pf = dof_pf; x->fbf_cand = s_fbf.cand; x->skin_key = s_skin.on ? (u32)s_skin.key : 0u;
        x->rt_count = rt_count; x->rt_fmt = (u32)rt_fmt;
        if (dof_pf) { memcpy(x->dof_gw, s_dofpf.gw, sizeof x->dof_gw); memcpy(x->dof_gh, s_dofpf.gh, sizeof x->dof_gh); }
        if (s_fbf.cand) { memcpy(x->fbf_att, s_fbf.att, sizeof x->fbf_att); memcpy(x->fbf_sel, s_fbf.sel, sizeof x->fbf_sel); }
        if (gamma_units) memcpy(x->gamma_masks, gamma_masks, sizeof x->gamma_masks);
        if (expand_units) memcpy(x->expand_masks, expand_masks, sizeof x->expand_masks);
        if (shadow_mask) memcpy(x->shadow, shadow, sizeof x->shadow);
        x->rs = *rs;
        g_rsx_eng_xlate = x; g_rsx_eng_xlate_size = (u32)sizeof *x;
        /* (hitch20) the title made this text already: no decompiler here */
        if (!ready_no && g_rsx_eng_ready && g_rsx_eng_ready(x, (u32)sizeof *x, &rt) && rt.nconst == g.fp_constants->count) {
            ready = 1; nconst = rt.nconst; fbf_applied = rt.fbf;
            vs_t = rt.vs; ps_t = rt.ps;
            if (__builtin_expect(g_rsx_eng_ready_check, 0)) eng_ready_check(x, vp_uc, fp_uc, &rt);
            goto text_made;
        }
        static char text_tmp[sizeof s_ps_hlsl];
        int skin_fail = 0;
        eng_text_lock(1);
        eng_make_text(x, vp_uc, fp_uc, g.fp_constants->count, s_vs_hlsl, sizeof s_vs_hlsl, s_ps_hlsl, sizeof s_ps_hlsl,
                      text_tmp, fbf_orig, 0, 0, &vi, &fi, &fbf_applied, &skin_fail, &nconst);
        eng_text_unlock();
        if (skin_fail) {   /* (m4) the text stayed the plain program: so does the recipe */
            if (s_skin.nfail < 8) s_skin.fail_vp[s_skin.nfail++] = in_vp;
            s_skin.on = 0; x->skin_key = 0;
        }
    text_made:;
    }
    if (!fixed) {   /* (shader064) PS3RECOMP_ENG_PROG_BYTES, off by default */
        eng_prog_bytes_dump('f', in_fp, fp->bytes, fp->size, fp->loc, fp->off);
        eng_prog_bytes_dump('v', in_vp, vp->bytes, vp->instrs * 16u, 0, vp->start);
    }
    if (vi > 0 && fi > 0)
        handle = g.be->pipeline_create(g.be->user, vs_t, ps_t, rs,
                                       layout, layout->stride, rt_fmt, rt_count);
    if (!handle && ready) { ready = 0; ready_no = 1; nconst = fbf_applied = 0; goto make_text; }   /* (hitch20) the whole old way */
    if (!handle && fbf_applied && vi > 0 && fi > 0) {
        /* The framebuffer-fetch variant did not build: the copies instead. */
        static u32 said;
        if (said++ < 4) fprintf(stderr, "[rsx engine] framebuffer fetch pipeline failed (fp %016llx); copies instead\n",
                                (unsigned long long)in_fp);
        memcpy(s_ps_hlsl, fbf_orig, strlen(fbf_orig) + 1);
        fbf_applied = 0;
        eng_aa_lod(s_ps_hlsl, sizeof s_ps_hlsl, 0);
        handle = g.be->pipeline_create(g.be->user, s_vs_hlsl, s_ps_hlsl, rs,
                                       layout, layout->stride, rt_fmt, rt_count);
    }
    s_fbf.applied = fbf_applied;
    if (fbf_applied) { static u32 said;
        if (said++ < 8) fprintf(stderr, "[rsx engine] framebuffer fetch: fp %016llx units 0x%X read their own targets\n",
                                (unsigned long long)in_fp, fbf_applied); }
    if (ft_c0) ps3_ft_span(PS3_FT_COMPILE, 0, handle != 0, 0, ft_c0, ps3_ft_now());
    /* PS3RECOMP_ENG_SHADER_DUMP=<dir>: each new pipeline's shaders, named by
     * the backend handle the Metal pass log prints as p=. */
    if (handle) { static const char* dir = (const char*)-1;
        if (dir == (const char*)-1) dir = getenv("PS3RECOMP_ENG_SHADER_DUMP");
        if (dir) { char path[512];
            snprintf(path, sizeof path, "%s/p%u_vs.hlsl", dir, handle);
            FILE* f = fopen(path, "w"); if (f) { fputs(vs_t, f); fclose(f); }
            snprintf(path, sizeof path, "%s/p%u_ps.hlsl", dir, handle);
            f = fopen(path, "w"); if (f) { fputs(ps_t, f); fclose(f); }
            /* manifest.txt: p= to the programs' hashes, so a pass found in one
             * run can be skipped by PS3RECOMP_ENG_SKIP_FP in the next. */
            snprintf(path, sizeof path, "%s/manifest.txt", dir);
            f = fopen(path, "a");
            if (f) { fprintf(f, "p=%u fp=%016llx vp=%016llx targets=%u %s\n", handle,
                             (unsigned long long)in_fp, (unsigned long long)in_vp, rt_count,
                             fixed ? "built-in" : "guest"); fclose(f); } } }
    /* PS3RECOMP_ENG_POLY_OFFSET_LOG=1: which programs compare against a
     * depth map, through which unit, operator (helper order) and map size. */
    if (shadow_mask) { static int on = -1; static u32 n;
        if (on < 0) { const char* e = getenv("PS3RECOMP_ENG_POLY_OFFSET_LOG"); on = e && *e == '1'; }
        if (on && n++ < 256)
            for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; u++) if (shadow_mask & (1u << u))
                fprintf(stderr, "[rsx engine] shadow fp=%016llx p=%u unit %u func %u linear %u grid %u mode %u %ux%u\n",
                        (unsigned long long)in_fp, handle, u, shadow[u].func, shadow[u].linear,
                        shadow[u].grid, shadow[u].mode,
                        tex[u].width, tex[u].height); }
    { static u32 logs = 0; if (__atomic_fetch_add(&logs, 1, __ATOMIC_RELAXED) < 32)
        fprintf(stderr, "[rsx engine] pipeline %016llx: %s vp %d, fp %d,"
                        " %u constants -> %s\n",
                (unsigned long long)key, fixed ? "built-in" : "guest",
                vi, fi, nconst, handle ? "ok" : "FAILED (draw dropped)"); }

    rsx_lim_use(RSX_LIM_PIPELINES, (unsigned long long)g.n_pipelines + 1u);
    g.pipelines[g.n_pipelines].key = key;
    g.pipelines[g.n_pipelines].handle = handle;
    g.pipelines[g.n_pipelines].fixed = (u8)fixed;
    g.pipelines[g.n_pipelines].fbf = fbf_applied;
    g.n_pipelines++;
    *out_fixed = fixed;
    return handle;
}

/* ---- index decoding --------------------------------------------------------- */

/* A mapped run of big-endian indices into dc.refs (room already reserved),
 * restart indices becoming cuts at the reference position they fall on.
 *
 * Out of line and specialised per width and restart mode: inlined into
 * sink_end, the loop's base index, width and shift lived on the stack, the
 * width was tested per index and each index was assembled byte by byte --
 * 11.6% of the RSX thread in inFamous, for reading indices (T-0016). */
#define DC_DECODE(T, BSWAP, RESTART)                                              \
    for (u32 i = 0; i < count; i++) {                                             \
        T raw; memcpy(&raw, run + (size_t)i * sizeof(T), sizeof(T));             \
        const u32 index = (u32)BSWAP(raw);                                        \
        if (RESTART && index == restart_val) {                                    \
            if (!rsx_restart_cut_push(&dc.cuts, &dc.n_cuts, &dc.cap_cuts, n)) {   \
                dc.n_refs = n; return 0;                                          \
            }                                                                     \
            continue;                                                             \
        }                                                                         \
        out[n].vertex_id = index;                                                 \
        out[n].base_index = base_index;                                           \
        n++;                                                                      \
    }
static __attribute__((noinline)) int dc_decode_indices(const u8* run, u32 count, int is_u32,
                                                       int restart_en, u32 restart_val,
                                                       u32 base_index)
{
    rsx_vertex_ref* const out = dc.refs;
    u32 n = dc.n_refs;
    if (is_u32) {
        if (restart_en) { DC_DECODE(u32, __builtin_bswap32, 1) }
        else            { DC_DECODE(u32, __builtin_bswap32, 0) }
    } else {
        if (restart_en) { DC_DECODE(u16, __builtin_bswap16, 1) }
        else            { DC_DECODE(u16, __builtin_bswap16, 0) }
    }
    dc.n_refs = n;
    return 1;
}
#undef DC_DECODE

/* ---- draw accumulation --------------------------------------------------- */

static void dc_reset(void)
{
    dc.n_arr = dc.n_idx = dc.n_packets = 0;
    dc.idx_base = 0; dc.idx_mixed = 0;
    dc.n_refs = dc.n_source_refs = dc.n_verts = dc.n_cuts = 0;
    dc.refs_remapped = 0;
    dc.pre_map = NULL;
    dc.vbuf = 0;
    dc.vbuf_hit = 0;
    dc.vce = NULL;
    dc.raw = 0;   /* (pcr) */
    dc.fetch_ok = 1;
    dc.inl = NULL;
    dc.inl_bytes = 0;
}

static int dc_reserve_refs(u64 need)
{
    if (need <= dc.cap_refs) return 1;
    if (need > 0xFFFFFFFFull) return 0;
    u64 next = dc.cap_refs ? dc.cap_refs : 4096u;
    while (next < need) next *= 2u;
    if (next > 0xFFFFFFFFull) next = need;
    rsx_vertex_ref* r = (rsx_vertex_ref*)realloc(dc.refs,
                                                 (size_t)next * sizeof(*r));
    if (!r) { rsx_lim_event(RSX_LIM_DRAW_REFS, 0, "vertex reference list could not grow: draw dropped"); return 0; }
    dc.refs = r;
    dc.cap_refs = (u32)next;
    rsx_lim_use(RSX_LIM_DRAW_REFS, next);
    return 1;
}

static int dc_push_ref(u32 vertex_id, u32 base_index)
{
    if (dc.n_refs >= dc.cap_refs && !dc_reserve_refs((u64)dc.n_refs + 1u))
        return 0;
    dc.refs[dc.n_refs].vertex_id = vertex_id;
    dc.refs[dc.n_refs].base_index = base_index;
    dc.n_refs++;
    return 1;
}

/* (minimap2) PS3RECOMP_ENG_PACKET_BASE (default 1; 0 = every packet of a draw
 * takes VERTEX_DATA_BASE_INDEX as it stands at END, as before -- for an A/B
 * only: inFAMOUS 2's instanced draws collapse onto their first instance
 * again). Read once. */
static int s_pbase_on = -1;
static inline int eng_pbase_on(void)
{
    if (__builtin_expect(s_pbase_on < 0, 0)) {
        const char* e = getenv("PS3RECOMP_ENG_PACKET_BASE");
        s_pbase_on = !(e && e[0] == '0');
        fprintf(stderr, "[rsx engine] index packets take their own base index: %s (PS3RECOMP_ENG_PACKET_BASE=0 = the one at END)\n",
                s_pbase_on ? "on" : "OFF");
    }
    return s_pbase_on;
}

/* (minimap2) The base index of an indexed draw whose packets all had one
 * (!dc.idx_mixed): the packets' own, which is the register at END for every
 * draw that does not write BASE_INDEX inside its BEGIN/END. A draw without
 * index packets: the register. */
static inline u32 eng_idx_base(void)
{
    return (dc.n_idx && eng_pbase_on()) ? dc.idx_base : rsx_dsp_vertex_data_base_index(&g.rsx);
}

/* (minimap2) The base index batch b's references take (dc_fetch): its packet's
 * own when the draw's packets had several -- an instanced draw, each instance
 * with its own; the remap then keeps the instances apart (references with
 * different bases are different vertices) -- else the draw's one. */
static inline u32 dc_batch_base(u32 b, u32 base_index)
{
    return dc.idx_mixed ? dc.idx[b].base : base_index;
}

/* (minimap2) sink_draw_index's pieces. These live outside it (and outside
 * dc_fetch) so neither function's control flow changed: their PGO profiles
 * (inf2-r11m22) stay valid. */
static inline u32 eng_packet_base(const rsx_dispatch* r)
{
    return eng_pbase_on() ? rsx_dsp_vertex_data_base_index(r ? r : &g.rsx) : 0u;
}
/* The batches eng_batch_merge may extend the last of: none when the last index
 * packet had another base (two instances are not one run). */
static inline u32 dc_idx_merge_n(u32 base)
{
    return (dc.n_idx && dc.idx[dc.n_idx - 1].base == base) ? dc.n_idx : 0u;
}
/* A new index batch with this base: the draw's base, or the draw is mixed. */
static void dc_note_base(u32 base)
{
    if (!dc.n_idx) { dc.idx_base = base; return; }
    if (base == dc.idx_base || dc.idx_mixed) return;
    dc.idx_mixed = 1;
    static int n = 0;   /* that the title does it, and when (the first few) */
    if (PS3_LOG_FIRST(n, 4))
        fprintf(stderr, "[rsx engine] instanced draw: index packets with their own base index (%u, then %u), frame %u;"
                        " each packet is drawn with its own (PS3RECOMP_ENG_PACKET_BASE=0 = the one at END)\n",
                dc.idx_base, base, g.frames);
}

static int dc_reserve_verts(u64 bytes)
{
    if (bytes <= dc.verts_cap) return 1;
    u64 next = dc.verts_cap ? dc.verts_cap : (1u << 20);
    while (next < bytes) next *= 2u;
    u8* v = (u8*)realloc(dc.verts, (size_t)next);
    if (!v) { rsx_lim_event(RSX_LIM_DRAW_REFS, 0, "vertex staging could not grow: draw dropped"); return 0; }
    dc.verts = v;
    dc.verts_cap = next;
    return 1;
}

static int dc_reserve_indices(u32 count)
{
    if (count <= g.index_cap) return 1;
    u32 next = g.index_cap ? g.index_cap : 4096u;
    while (next < count) { if (next >= 0x80000000u) { next = count; break; } next *= 2u; }   /* (rsx5) no wrap to 0 */
    u32* p = (u32*)realloc(g.indices, (size_t)next * sizeof(u32));
    if (!p) { rsx_lim_event(RSX_LIM_DRAW_REFS, 0, "index list could not grow: draw dropped"); return 0; }
    g.indices = p;
    g.index_cap = next;
    return 1;
}

/* PS3RECOMP_ENG_DRAWSTATS=1: per world frame (every 30th), what the draw
 * path does and where its time goes -- the numbers T-0016's vertex work is
 * prioritised by. Draws and references, how much the dedup collapses, the
 * attribute formats actually fetched (weighted by unique vertices), the bytes
 * handed to the backend, how many draws reused the previous draw's vertex
 * constants unchanged, and wall time per stage of sink_end. */
typedef struct {
    u64 draws, refs, uniq, slots, vbytes, ibytes, cbytes, cb_same, cb_range;
    u64 fmt[8][5];                       /* [type][size], unique-vertex weighted */
    u64 ns_refs, ns_remap, ns_plan, ns_fetch, ns_rest;
    u64 ns_layout, ns_tex, ns_pipe, ns_bind, ns_draw;   /* parts of the above + layout */
    u64 span_draws, span_sum, span_uniq, span_refs, span_dense;   /* index-range density */
} eng_drawstats;
static eng_drawstats ds;
static int ds_on = -1;
static int eng_ds_enabled(void)
{
    if (ds_on < 0) ds_on = getenv("PS3RECOMP_ENG_DRAWSTATS") ? 1 : 0;
    return ds_on;
}
static u64 eng_ds_now(void)
{
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return (u64)ts.tv_sec * 1000000000ull + (u64)ts.tv_nsec;
}
static void eng_ds_frame_end(u32 frame_draws)
{
    static u32 wf;
    if (!eng_ds_enabled()) return;
    if (frame_draws <= 1000) { memset(&ds, 0, sizeof ds); memset(ds_pk_ns, 0, sizeof ds_pk_ns); ds_pk_scanned = 0; memset(ds_memo_hit, 0, sizeof ds_memo_hit); memset(ds_memo_miss, 0, sizeof ds_memo_miss); ds_th_ns = ds_th_bytes = ds_th_count = ds_th_changed = 0; ds_th_wt_clean = ds_vc_wt_clean = ds_ic_wt_clean = 0; ds_vc_hit = ds_vc_miss = ds_vc_skip = ds_vc_new = ds_vc_hashed = ds_vc_ns = 0; ds_ic_hit = ds_ic_miss = ds_ic_new = ds_ic_hashed = 0; ds_pair_hit = ds_pair_miss = ds_vc_lazy = ds_ic_lazy = 0; return; }
    if (wf++ % 30 == 0 && ds.draws) {
        const double us = 1e-3;
        fprintf(stderr,
                "[drawstats] draws=%llu refs=%llu unique=%llu (%.0f%%) attrs/vtx=%.2f"
                " staged: vtx %.1f MB idx %.1f MB vs-const %.1f MB (ranged %llu); vs-const unchanged %llu/%llu\n",
                (unsigned long long)ds.draws, (unsigned long long)ds.refs,
                (unsigned long long)ds.uniq, ds.refs ? 100.0 * ds.uniq / ds.refs : 0.0,
                ds.uniq ? (double)ds.slots / ds.uniq : 0.0,
                ds.vbytes / 1e6, ds.ibytes / 1e6, ds.cbytes / 1e6,
                (unsigned long long)ds.cb_range, (unsigned long long)ds.cb_same, (unsigned long long)ds.draws);
        fprintf(stderr,
                "[drawstats] time/frame: refs %.0f us, remap %.0f us, plan %.0f us,"
                " fetch+decode %.0f us, rest of sink_end %.0f us\n",
                ds.ns_refs * us, ds.ns_remap * us, ds.ns_plan * us,
                ds.ns_fetch * us, ds.ns_rest * us);
        fprintf(stderr,
                "[drawstats] time/frame: layout+analysis %.0f us; in rest: textures %.0f us,"
                " pipeline %.0f us, constants+binds %.0f us, backend draw %.0f us\n",
                ds.ns_layout * us, ds.ns_tex * us, ds.ns_pipe * us, ds.ns_bind * us,
                ds.ns_draw * us);
        fprintf(stderr,
                "[drawstats] pipeline hits: programs+fp-consts %.0f us, key %.0f us,"
                " scan %.0f us (%.1f entries/draw of %u); program memo vp %llu/%llu fp %llu/%llu hits\n",
                ds_pk_ns[0] * us, ds_pk_ns[1] * us, ds_pk_ns[2] * us,
                ds.draws ? (double)ds_pk_scanned / ds.draws : 0.0, g.n_pipelines,
                (unsigned long long)ds_memo_hit[0], (unsigned long long)(ds_memo_hit[0] + ds_memo_miss[0]),
                (unsigned long long)ds_memo_hit[1], (unsigned long long)(ds_memo_hit[1] + ds_memo_miss[1]));
        fprintf(stderr, "[drawstats] texture re-hash: %llu textures, %.1f MB, %.0f us, %llu changed; write-tracked clean: %llu textures, %llu vertex, %llu index\n",
                (unsigned long long)ds_th_count, ds_th_bytes / 1e6, ds_th_ns * us,
                (unsigned long long)ds_th_changed, (unsigned long long)ds_th_wt_clean,
                (unsigned long long)ds_vc_wt_clean, (unsigned long long)ds_ic_wt_clean);
        fprintf(stderr, "[drawstats] vertex cache: %llu hits, %llu misses, %llu resting, %llu new; hashed %.1f MB in %.0f us; %u keys, %.0f MB resident\n",
                (unsigned long long)ds_vc_hit, (unsigned long long)ds_vc_miss, (unsigned long long)ds_vc_skip,
                (unsigned long long)ds_vc_new, ds_vc_hashed / 1e6, ds_vc_ns * us, s_vc_used, s_vc_bytes / 1e6);
        fprintf(stderr, "[drawstats] index cache: %llu hits, %llu misses, %llu new; hashed %.1f MB; %u keys, %.1f MB resident\n",
                (unsigned long long)ds_ic_hit, (unsigned long long)ds_ic_miss, (unsigned long long)ds_ic_new,
                ds_ic_hashed / 1e6, s_ic_used, s_ic_bytes / 1e6);
        fprintf(stderr, "[drawstats] (rsx-vtx) pair memo: %llu hits, %llu misses; first sightings not hashed: %llu vertex, %llu index\n",
                (unsigned long long)ds_pair_hit, (unsigned long long)ds_pair_miss,
                (unsigned long long)ds_vc_lazy, (unsigned long long)ds_ic_lazy);
        if (ds.span_draws)
            fprintf(stderr, "[drawstats] index ranges: %llu draws, span %.0f vs unique %.0f vertices"
                    " (%.2fx), refs %.0f; %llu draws (%.0f%%) dense (span <= 1.25 x unique)\n",
                    (unsigned long long)ds.span_draws, (double)ds.span_sum, (double)ds.span_uniq,
                    ds.span_uniq ? (double)ds.span_sum / ds.span_uniq : 0.0, (double)ds.span_refs,
                    (unsigned long long)ds.span_dense, 100.0 * ds.span_dense / ds.span_draws);
        static const char* tn[8] = { "?", "snorm16", "float", "half", "unorm8", "sint16", "cmp32", "uint8" };
        char line[600]; int p = snprintf(line, sizeof line, "[drawstats] formats (unique vtx):");
        for (int t = 0; t < 8; t++) for (int z = 1; z <= 4; z++)
            if (ds.fmt[t][z]) p += snprintf(line + p, sizeof line - p, " %sx%d=%llu", tn[t], z,
                                            (unsigned long long)ds.fmt[t][z]);
        fprintf(stderr, "%s\n", line);
    }
    memset(&ds, 0, sizeof ds); memset(ds_pk_ns, 0, sizeof ds_pk_ns); ds_pk_scanned = 0; memset(ds_memo_hit, 0, sizeof ds_memo_hit); memset(ds_memo_miss, 0, sizeof ds_memo_miss); ds_th_ns = ds_th_bytes = ds_th_count = ds_th_changed = 0; ds_th_wt_clean = ds_vc_wt_clean = ds_ic_wt_clean = 0; ds_vc_hit = ds_vc_miss = ds_vc_skip = ds_vc_new = ds_vc_hashed = ds_vc_ns = 0; ds_ic_hit = ds_ic_miss = ds_ic_new = ds_ic_hashed = 0; ds_pair_hit = ds_pair_miss = ds_vc_lazy = ds_ic_lazy = 0;
}

/* Turn this group's batches into a reference list, recording a CUT rather
 * than fetching a phantom vertex wherever the restart sentinel appears, then
 * collapse repeated references and fetch each unique vertex once.
 * rsx_live_draw.c's fetch_batches_hoisted (4165-4292). */
/* ---- vertex cache ---------------------------------------------------------
 * Most of a New Marais frame's ~1 M fetched vertices are static geometry whose
 * source bytes do not change from one frame to the next, yet every draw
 * fetched, decoded and staged them again (fetch+decode ~5.4 ms of the RSX
 * thread a frame, plus the staging copy). A draw over one consecutive range
 * whose every attribute maps a stable guest span is keyed on its layout and
 * spans and checked by a hash of those source bytes; when the same bytes are
 * seen in two different frames the decoded vertices go into a persistent
 * backend buffer, and later draws with the same key and bytes draw from it.
 * A key whose bytes change three times running (skinned or streamed
 * geometry) is not hashed again for a while. PS3RECOMP_ENG_VCACHE=0 = off. */
typedef struct {
    u64 key, content;
    u32 vbuf, bytes, n;
    u16 stride;
    u8 seen, changes;
    u32 next;                    /* PS3RECOMP_ENG_PREFETCH: the entry the next draw used, index + 1 (render spoons: u32, the table is sized from RAM) */
    u32 last_frame, seen_frame, skip_until;
    u8 wt_ok;                    /* rsx_wtrack: spans armed, wt_content is their hash */
    u8 unhashed;                 /* (rsx-vtx) PS3RECOMP_ENG_LAZY_HASH: seen once, bytes not hashed yet */
    u8 wbox_ok;                  /* (dofov) 1: wbox holds the position attribute's box (PS3RECOMP_WIDE_FILL); 2: attribute 9's (HUD scale) */
    u32 bref;                    /* (M1 step 2) the native meshes drawing from vbuf (rsx_pcr_native.inc's node list, index + 1) */
    u64 wt_stamp, wt_content;
    float wbox[6];               /* (dofov) x0 x1 y0 y1 z0 z1 of attribute 0 when the vbuf was made */
} eng_vc_entry;
_Static_assert(sizeof(eng_vc_entry) == 96, "M1 step 2: eng_vc_entry grew");
/* (M1 step 2, 2026-11-28) PS3_PC_NP_OWNBUF (default 1; 0 = before): the native executor's meshes OWN the GPU buffers
 * they draw. PS3 design replaced: a mesh that borrowed an index-cache and a vertex-cache entry's buffers loaded both
 * entries on every draw (key, buffer, wt_ok: two more cache misses) to learn they were still there. PC design: the
 * meshes drawing from an entry are listed on it (bref), and everything that ends the buffer -- dropped, its bytes
 * hashed again, the entry pruned or the cache started over -- tells them (np_bref_fire), so a mesh's draw reads only
 * the mesh. Where the caches choose what to keep (prune, the vertex budget), the meshes' native draws count as the
 * entry's (np_bref_lastf): a native draw no longer stores into the entries either. */
static void np_bref_fire(u32* head);
static u32 np_bref_lastf(u32 head, u32 lf);
/* (dofov) PS3RECOMP_WIDE_FILL: keep each cached vertex buffer's position box (only while a wide picture pins
 * a HUD: set with PS3_ASPECT_HUD_AFTER), so a pinned draw from the cache can still be measured. */
static int s_wide_box;
static inline int eng_hs_block(void);   /* (GitHub #174) PS3RECOMP_HUD_SCALE: a HUD draw's vertices are kept for its box */
/* The box of attribute `attr` over n decoded vertices (dc.verts, float4 per attribute); 0 = no such attribute. */
static int eng_attr_box(const u8* verts, const rsx_vertex_layout_plan* lay, u32 n, u32 attr, float* b)
{
    const s8 ps = lay->slot_by_attr[attr];
    if (ps < 0 || !verts || !n || !lay->stride) return 0;
    b[0] = b[2] = b[4] = 1e30f; b[1] = b[3] = b[5] = -1e30f;
    for (u32 v = 0; v < n; v++) {
        const float* q = (const float*)(verts + (size_t)v * lay->stride + (size_t)ps * 16u);
        for (int c = 0; c < 3; c++) { if (q[c] < b[2 * c]) b[2 * c] = q[c]; if (q[c] > b[2 * c + 1]) b[2 * c + 1] = q[c]; }
    }
    return b[0] <= b[1];
}
/* The box of attribute 0, the position. */
static int eng_pos_box(const u8* verts, const rsx_vertex_layout_plan* lay, u32 n, float* b) { return eng_attr_box(verts, lay, n, 0, b); }
/* (GitHub #174) A cached buffer's box for the HUD scale: of attribute 9 when the layout has it (the HUD's sprite
 * program places each quad at attribute 9's x y, eng_hs_sprite; no UI quad reads it), else the position's.
 * wbox_ok 2 = attribute 9's. */
static inline u8 eng_hs_want(const rsx_vertex_layout_plan* lay) { return lay->slot_by_attr[9] >= 0 ? 2 : 1; }
static u8 eng_hs_cache_box(const u8* verts, const rsx_vertex_layout_plan* lay, u32 n, float* b)
{
    if (eng_hs_want(lay) == 2) return eng_attr_box(verts, lay, n, 9, b) ? 2 : 0;
    return eng_pos_box(verts, lay, n, b) ? 1 : 0;
}
#define ENG_VC_SIZE   65536u
#define ENG_VC_BUDGET (512ull << 20)
/* (render spoons 1, 2026-12-05) PS3_PC_CACHE_SPOON (default 1; 0 = before): the vertex and index caches were
 * 65,536 / 16,384 slots, "full" at 3/4 by entry count on every route while holding 42 of 512 MB, and each fill
 * stopped the draw thread for a rebuild of the whole table (up to 5 ms; the pier: 1,379 rebuilds, 1.2 s). Now:
 *  - the tables are sized from the machine's RAM at start (eng_cache_tables_init: a 1/1024 share each, power of two,
 *    never below the old sizes), so their entry indexes are u32 (the prefetch links, the pair memo's slot);
 *  - the dead keys go a few at a time: eng_cache_sweep, at each present, looks at a slice of each table (sized
 *    from the keys added since the last sweep) and deletes what the old rebuild would have dropped (no buffer and
 *    not drawn in the last 2 frames; a buffer not drawn in the last 60, 15 when the table is over 5/8 full) with a
 *    backward shift (linear probing needs no tombstones). The full rebuild stays as the backstop at the cap.
 * The [spoonfix] line (every 600 frames) counts rebuilds, their ms, and the sweep's deletions and time, both ways. */
static eng_vc_entry s_vc_fixed[ENG_VC_SIZE];   /* PS3_PC_CACHE_SPOON=0 or no memory: the old table (BSS, untouched otherwise) */
static eng_vc_entry* s_vc = s_vc_fixed;
static u32 s_vc_n = ENG_VC_SIZE, s_vc_mask = ENG_VC_SIZE - 1u;
static u32 s_vc_cursor;
static int s_cache_spoon = -1;                 /* PS3_PC_CACHE_SPOON, -1 = tables not sized yet */
static struct {                                /* [spoonfix] counters (cumulative) */
    u64 vc_prunes, vc_prune_ns, vc_prune_max, vc_restarts, ic_prunes, ic_prune_ns, ic_prune_max, ic_restarts;
    u64 vc_swept, vc_moved, ic_swept, ic_moved, sweep_ns, sweep_max, sweeps;
} s_csp;
static u32 s_vc_ins, s_ic_ins;                 /* keys added since the last sweep */
/* 64-byte aligned, zeroed, never freed (the index entries are aligned(64)) */
static void* aligned_malloc_csp(size_t n)
{
    n = (n + 63u) & ~(size_t)63u;
#ifdef _WIN32
    void* p = _aligned_malloc(n, 64);
#else
    void* p = aligned_alloc(64, n);
#endif
    if (p) memset(p, 0, n);
    return p;
}
/* (render spoons) the machine's memory, for tables sized at start (rule 8). PS3_PC_SIZE_RAM_MB=<mb>: size as if the
 * PC had that much (the small side's test). */
static u64 eng_ram_bytes(void)
{
    static u64 v;
    if (v) return v;
    const char* e = getenv("PS3_PC_SIZE_RAM_MB");
    if (e && atoi(e) > 0) return v = (u64)atoi(e) << 20;
#ifdef _WIN32
    MEMORYSTATUSEX ms; ms.dwLength = sizeof ms;
    if (GlobalMemoryStatusEx(&ms)) v = (u64)ms.ullTotalPhys;
#else
    const long pg = sysconf(_SC_PHYS_PAGES), ps = sysconf(_SC_PAGESIZE);
    if (pg > 0 && ps > 0) v = (u64)pg * (u64)ps;
#endif
    if (!v) v = 8ull << 30;
    return v;
}
unsigned long long rsx_eng_ram_bytes(void) { return eng_ram_bytes(); }
static u32 eng_pow2_floor(u64 x, u32 lo, u32 hi)
{
    u32 r = lo;
    while ((u64)r * 2u <= x && r * 2u <= hi) r *= 2u;
    return r;
}
/* PS3RECOMP_ENG_PREFETCH (rsx3, default 1; 0 = off): a frame draws the same
 * objects in the same order as the frame before, so the cache entry the next
 * draw will probe is, nearly always, the one that followed this one last time.
 * Each table keeps that successor per entry (a parallel array: the entries
 * stay 64 bytes) and prefetches it while this draw is still being processed --
 * the probes of the 4 MB vertex and 1 MB index tables were cache misses, ~4.5%
 * of the RSX thread in the city. Only a hint: a wrong or stale successor (the
 * tables are rebuilt on a prune) costs one useless prefetch. */
static int s_prefetch_on = -1;
static int eng_prefetch_on(void)
{
    if (__builtin_expect(s_prefetch_on < 0, 0)) {
        const char* e = getenv("PS3RECOMP_ENG_PREFETCH");
        s_prefetch_on = !(e && e[0] == '0');
    }
    return s_prefetch_on;
}
/* The successor link lives in the entry itself (the first version kept it in a
 * parallel array, whose own misses cost what the prefetch saved): the previous
 * draw's entry is still in cache when this draw's is linked to it. */
#define ENG_CACHE_PREDICT(TABLE, PREV, E) do { \
    if (eng_prefetch_on()) { \
        const u32 me_ = (u32)((E) - (TABLE)) + 1u; \
        if ((PREV) && (PREV) != (E)) (PREV)->next = me_; \
        (PREV) = (E); \
        if ((E)->next) { \
            /* (deck) every line: the index entries grew to 320 B (the pair memo), whose \
             * middle lines (pair.sig / vkey / vidx) the probe reads too */ \
            const char* p_ = (const char*)&(TABLE)[(E)->next - 1u]; \
            for (u32 o_ = 0; o_ < (u32)sizeof *(E); o_ += 64u) __builtin_prefetch(p_ + o_, 0, 3); \
            __builtin_prefetch(p_ + sizeof *(E) - 1u, 0, 3); \
        } \
    } } while (0)
static eng_vc_entry* s_vc_prev;
/* PS3_TOGGLE_FILE can switch it live: the watcher only records the wish, and
 * the RSX thread (the cache's only user) acts on it at its next draw. Off
 * drops every persistent buffer (the backend retires them once the GPU is past
 * them, as the "full: start over" path does); on starts from an empty cache. */
static int s_vc_want = -1, s_vc_applied = -2;   /* -2: not used yet */
static void eng_vc_set(int id, int on) { (void)id; __atomic_store_n(&s_vc_want, on != 0, __ATOMIC_RELAXED); }
static void eng_vc_drop(eng_vc_entry* e);
static __attribute__((noinline)) int eng_vc_switch(void)
{
    if (__atomic_load_n(&s_vc_want, __ATOMIC_RELAXED) < 0) ps3_toggle_watch(PS3T_ENG_VCACHE, eng_vc_set);
    const int want = __atomic_load_n(&s_vc_want, __ATOMIC_RELAXED);
    if (s_vc_applied >= 0) {   /* a change, not the first use */
        for (u32 i = 0; i < s_vc_n; i++) eng_vc_drop(&s_vc[i]);
        memset(s_vc, 0, (size_t)s_vc_n * sizeof *s_vc); s_vc_used = 0;
    }
    s_vc_applied = want;
    return want;
}
static int eng_vc_on(void)
{
    int on = s_vc_applied;
    if (__builtin_expect(on != __atomic_load_n(&s_vc_want, __ATOMIC_RELAXED), 0)) on = eng_vc_switch();
    return on && g.be->vbuf_create && g.be->draw_vbuf && g.be->vbuf_release;
}

static u64 eng_hash_span(const u8* src, u64 n, u64 seed)
{
    u64 h[8];
    for (int k = 0; k < 8; k++) h[k] = seed ^ (0x9E3779B97F4A7C15ull * (u64)(k + 1));
    u64 i = 0;
    for (; i + 64 <= n; i += 64) {
        u64 w[8]; memcpy(w, src + i, sizeof w);
        for (int k = 0; k < 8; k++) h[k] = (h[k] ^ w[k]) * 1099511628211ull;
    }
    u64 r = n;
    for (int k = 0; k < 8; k++) r ^= h[k] * (u64)(2 * k + 1);
    for (; i < n; i++) { r ^= src[i]; r *= 1099511628211ull; }
    return r;
}
#include "rsx_pcr_prep.inc"   /* (prep-ahead) PS3_PC_PREP_AHEAD: list draws' index lists made at submit, cache buffers kept */
#include "rsx_arrive.inc"     /* (city-keep) PS3_PC_ARRIVE_AHEAD: a loaded block's meshes made before their first draw */
static const u8* s_ar_run; static u32 s_ar_count;   /* the draw's one index run while that is on, else NULL */

/* Word-at-a-time mix for the cache key (the byte-wise FNV of ~200 bytes of
 * attribute description per draw was most of the probe's cost). */
static inline u64 eng_vc_mix(u64 h, u64 v)
{
    h ^= v * 0x9E3779B97F4A7C15ull;
    h = (h << 27) | (h >> 37);
    return h * 0xBF58476D1CE4E5B9ull + 0x94D049BB133111EBull;
}

static void eng_vc_drop(eng_vc_entry* e)
{
    if (e->bref) np_bref_fire(&e->bref);   /* (M1 step 2) */
    if (e->vbuf) { pcd_be()->vbuf_release(g.be->user, e->vbuf); s_vc_bytes -= e->bytes; s_vc_nb--; }
    e->vbuf = 0; e->bytes = 0;
    e->wbox_ok = 0;   /* (dofov) */
}

/* The table full: keep what was drawn recently, forget the rest. Skinned and
 * streamed geometry lands at a new address every frame, so New Marais adds
 * ~300 keys a frame that are never seen again, and the table used to fill
 * every 5-9 s of the walk and be dropped whole -- the static geometry's
 * persistent buffers with it, which the next two frames then fetched,
 * decoded and staged again. Now the entries not drawn in the last
 * ENG_VC_KEEP frames are dropped and the rest are re-inserted; only when that
 * frees too little does the cache start over as before.
 * PS3RECOMP_ENG_VCACHE_PRUNE=0 (environment or PS3_TOGGLE_FILE, read at
 * each fill) = start over every time, the old way.
 *
 * In a dense street (Erik's dusk session near the Club Bar, 2026-10-24) the
 * table filled every 60-130 frames and twice kept more than half of it
 * (36574 and 46205 keys drawn in the last 60 frames) -- so it started over,
 * dropping every persistent buffer, at 20 fps. Most of those keys were the
 * one-frame ones (skinned characters, streamed geometry: ~300-700 new keys a
 * frame there): an entry without a persistent buffer that was not drawn in
 * the last ENG_VC_KEEP_NEW frames cannot become persistent any more (that
 * takes the same bytes in two different frames in a row) and now goes too.
 * PS3RECOMP_ENG_VCACHE_PRUNE=1 = keep every key drawn in the last 60 frames
 * (v0.2.13); 2 (default) = this. */
#define ENG_VC_KEEP 60u
#define ENG_VC_KEEP_NEW 2u
/* (perf60) PS3RECOMP_ENG_VCACHE_PRUNE=3 (default; 2 = the above): no cliff.
 * With more than half the table drawn in the last 60 frames the cache still
 * "started over": every persistent buffer dropped at once, in the densest
 * scenes, where fetching and decoding everything again costs most (the 20 fps
 * moments above; the limits line of every long session showed the table at its
 * cap). Now the keep window is halved (60, 30, 15 ... 1 frames; entries
 * without a buffer: 1) until the survivors fit in half the table, so what was
 * drawn most recently always stays. Starting over is left for a scene that
 * draws more than half the table in one frame. Same rule for the index cache.
 * PS3RECOMP_ENG_CACHE_TEST_CAP=<keys> (test aid): both tables count as full at
 * that many keys (their real cap otherwise), so a short run exercises this. */
static u32 s_vc_cap = ENG_VC_SIZE / 4u * 3u, s_ic_cap_keys;
static int s_cache_cap_read;
static void eng_cache_cap_init(void);
static eng_vc_entry s_vc_tmp_fixed[ENG_VC_SIZE];
static eng_vc_entry* s_vc_tmp;   /* the rebuild's copy: s_vc_tmp_fixed, or (render spoons) allocated at the first rebuild */
static void eng_csp_time(u64* sum, u64* mx, u64 t0) { const u64 d = ps3_ft_now() - t0; *sum += d; if (d > *mx) *mx = d; }
static int eng_vc_prune(void)
{
    static int env = -1;
    if (env < 0) { const char* e = getenv("PS3RECOMP_ENG_VCACHE_PRUNE"); env = e ? atoi(e) : 3; }
    const int mode = ps3_toggle_get("PS3RECOMP_ENG_VCACHE_PRUNE", env);
    if (!mode) return 0;
    if (!s_vc_tmp) s_vc_tmp = s_vc == s_vc_fixed ? s_vc_tmp_fixed : (eng_vc_entry*)malloc((size_t)s_vc_n * sizeof *s_vc);
    if (!s_vc_tmp) return 0;   /* no memory for the copy: start over */
    const u64 pr_t0 = ps3_ft_now();
    s_csp.vc_prunes++;
    const u32 half = s_vc_cap / 3u * 2u;           /* ENG_VC_SIZE / 2 at the real cap */
    u32 kept = 0, keep_old = ENG_VC_KEEP, keep_new = ENG_VC_KEEP_NEW, rounds = 0;
    memcpy(s_vc_tmp, s_vc, (size_t)s_vc_n * sizeof *s_vc);
    for (;;) {
        memset(s_vc, 0, (size_t)s_vc_n * sizeof *s_vc);
        kept = 0;
        for (u32 i = 0; i < s_vc_n; i++) {
            eng_vc_entry* o = &s_vc_tmp[i];
            if (!o->key) continue;
            if (o->bref) o->last_frame = np_bref_lastf(o->bref, o->last_frame);   /* (M1 step 2) native draws count */
            const u32 keep = (mode >= 2 && !o->vbuf) ? keep_new : keep_old;
            /* a resting key (skip_until) is kept in the first round only */
            if (o->last_frame + keep < g.frames && (rounds || o->skip_until <= g.frames)) {
                eng_vc_drop(o); o->key = 0; continue;
            }
            u32 q = (u32)(o->key ^ (o->key >> 32)) & (s_vc_mask);
            while (s_vc[q].key) q = (q + 1) & (s_vc_mask);
            s_vc[q] = *o;
            kept++;
        }
        if (kept <= half || mode < 3 || keep_old <= 1u) break;
        keep_old /= 2u; keep_new = 1u; rounds++;
    }
    s_vc_used = kept;
    { static int n = 0; if (PS3_LOG_FIRST(n, 16))
        fprintf(stderr, "[rsx engine] vertex cache full: kept %u recent keys (%.0f MB resident), frame %u, %.2f ms%s\n",
                kept, s_vc_bytes / 1e6, g.frames, (double)(ps3_ft_now() - pr_t0) / 1e6,
                rounds ? " (keep window shortened)" : ""); }
    if (rounds) { static int n = 0; if (PS3_LOG_FIRST(n, 8))
        fprintf(stderr, "[rsx engine] vertex cache: more than %u keys in the last 60 frames -> kept the last %u frames' (%u keys)\n",
                half, keep_old, kept); }
    if (kept > half) rsx_lim_event(RSX_LIM_VCACHE, 1, "vertex cache full of recent keys: starts over");
    eng_csp_time(&s_csp.vc_prune_ns, &s_csp.vc_prune_max, pr_t0);
    return kept <= half;
}

/* Key, then (unless the key is resting) the content hash of the spans. NULL:
 * this draw is not cached. */
/* (rsx5) PS3RECOMP_WTRACK_ARM_SEEN, eng_vc_probe / eng_ic_probe. */
static int eng_wt_arm_seen(void)
{
    static int on = -1;
    if (__builtin_expect(on < 0, 0)) { const char* e = getenv("PS3RECOMP_WTRACK_ARM_SEEN"); on = !(e && *e == '0'); }
    return on;
}
/* (rsx-vtx) PS3RECOMP_ENG_LAZY_HASH (default 1; 0 = hash at every sighting,
 * as before): a key seen for the first time is not hashed. Most first
 * sightings never come back -- skinned and Edge-culled vertices and their
 * indices land at a new address every frame -- and their one hash bought
 * nothing. The second sighting hashes (and, with rsx_wtrack, arms) as the
 * first one did; a buffer becomes persistent one sighting later than before
 * (the third: same bytes in two different frames after the first hash). */
static int s_lazyhash_on = -1;
static inline int eng_lazyhash_on(void)
{
    if (__builtin_expect(s_lazyhash_on < 0, 0)) {
        const char* e = getenv("PS3RECOMP_ENG_LAZY_HASH");
        s_lazyhash_on = !(e && e[0] == '0');
    }
    return s_lazyhash_on;
}
/* (pcr) PS3_PC_RENDER bit 1, geometry by content (rsx_georeg.h): not with a test reader of guest memory. */
static inline int eng_pcr_geo_on(void) { return (rsx_pcr_mask() & 1) && !s_guest_reader && vm_base; }
static inline int eng_geo_span(const u8* host, u64 len, u64* cid)
{
    if (host < vm_base || len > 0xFFFFFFFFull) return 0;
    const u64 ea = (u64)(host - vm_base);
    if (ea + len > 0x100000000ull) return 0;
    return rsx_georeg_span((u32)ea, (u32)len, cid);
}
static int s_vcp_geo;   /* (pcr) the last eng_vc_probe keyed by content */
/* The merged spans the last eng_vc_probe hashed or queried (for the pair memo). */
static u32 s_vcp_nm;
static const u8* s_vcp_ms[RSX_DSP_NUM_VERTEX_ATTR];
static u64 s_vcp_mn[RSX_DSP_NUM_VERTEX_ATTR];
/* (city-keep) an entry's first sighting, or its pages were written since (the block left and is back, or another came): the
 * vertices made when the block arrived go into its buffer, as eng_vc_after_fetch would keep them at the third sighting
 * (rsx_arrive.inc); a buffer that already holds these bytes stays, without hashing them. 0 = none for exactly this draw: the old way */
static void eng_vc_after_fetch(eng_vc_entry* e, u64 content, u32 stride);
static int ar_take_vc(eng_vc_entry* e, const rsx_vertex_layout_plan* layout, u64* content)
{
    u64 st = 0;
    const ar_vert* v = ar_find_vc(s_ar_run, s_ar_count, dc.n_refs, layout, &dc.fetch_plan, &st);
    s_ar_run = NULL;
    if (!v) return 0;
    s_vcp_nm = v->nm;
    for (u32 k = 0; k < v->nm; k++) { s_vcp_ms[k] = v->ms[k]; s_vcp_mn[k] = v->mn[k]; }
    if (e->bref) np_bref_fire(&e->bref);   /* (M1 step 2) as before a hash: its meshes let go */
    if (e->vbuf && (e->content != v->content || e->n != v->n || e->stride != layout->stride)) eng_vc_drop(e);
    e->wt_ok = 1; e->wt_stamp = st; e->wt_content = v->content; e->unhashed = 0;
    e->seen = 1; e->seen_frame = g.frames - 1u; e->content = v->content;
    u8* const keep = dc.verts;
    dc.verts = v->verts;
    eng_vc_after_fetch(e, v->content, layout->stride);
    dc.verts = keep;
    *content = v->content;
    AR_COUNT(1);
    return 1;
}
static eng_vc_entry* eng_vc_probe(const rsx_vertex_layout_plan* layout, u64* content)
{
    const rsx_vertex_fetch_plan* pl = &dc.fetch_plan;
    if (pl->inline_data || !dc.n_refs) return NULL;
    u64 key = eng_vc_mix(0x243F6A8885A308D3ull, ((u64)layout->count << 32) | layout->stride);
    key = eng_vc_mix(key, dc.n_refs);
    /* (pcr) PS3_PC_RENDER bit 1: the same key with each span's content id in place of its address, while every
     * span is SPU-written data the registry knows (rsx_georeg.h): then the entry is found again next frame,
     * wherever the geometry ring put the bytes, and needs no hash or write tracking. */
    int geo = eng_pcr_geo_on();
    u64 gkey = key ^ 0x6E6F6974617A696Cull, gcont = 0x7A6F6E6B6F6E7465ull;
    const u8* lo[RSX_DSP_NUM_VERTEX_ATTR]; const u8* hi[RSX_DSP_NUM_VERTEX_ATTR];
    u32 nr = 0;
    for (u32 slot = 0; slot < layout->count; slot++) {
        const u32 a = layout->attrs[slot];
        const rsx_vertex_fetch_attr* f = &pl->attr[a];
        const u64 dk = ((u64)a << 56) ^ ((u64)f->desc.type << 48) ^ ((u64)f->desc.size << 40) ^
                       ((u64)((pl->divider_mask >> a) & 1u) << 39) ^ ((u64)f->desc.frequency << 16) ^
                       ((u64)f->stride << 8) ^ f->elem_size;
        key = eng_vc_mix(key, dk);
        if (geo) gkey = eng_vc_mix(gkey, dk);
        if (f->desc.type && f->desc.size && f->elem_size) {
            if (!f->stable_base) return NULL;          /* resolver path: not a plain span */
            key = eng_vc_mix(key, (u64)(uintptr_t)f->stable_base);
            key = eng_vc_mix(key, ((u64)f->stable_first << 32) | f->stable_last);
            lo[nr] = f->stable_base;
            hi[nr] = f->stable_base + (u64)(f->stable_last - f->stable_first) * f->stride + f->elem_size;
            if (geo) gkey = eng_vc_mix(gkey, ((u64)f->stable_first << 32) | f->stable_last);
            nr++;
        } else {
            u64 dv[2]; memcpy(dv, f->default_value, sizeof dv);
            key = eng_vc_mix(eng_vc_mix(key, dv[0]), dv[1]);
            if (geo) gkey = eng_vc_mix(eng_vc_mix(gkey, dv[0]), dv[1]);
        }
    }
    /* (pcr) the spans merged as the hash below merges them (interleaved attributes share one), each merged span's
     * content id, and each attribute's place in its merged span: the key then names the bytes and the layout */
    const u8* gms[RSX_DSP_NUM_VERTEX_ATTR]; u64 gmn[RSX_DSP_NUM_VERTEX_ATTR]; u32 gnm = 0;
    if (geo && nr) {
        const u8* sl[RSX_DSP_NUM_VERTEX_ATTR]; const u8* sh[RSX_DSP_NUM_VERTEX_ATTR];
        for (u32 i = 0; i < nr; i++) { sl[i] = lo[i]; sh[i] = hi[i]; }
        for (u32 i = 1; i < nr; i++)
            for (u32 j = i; j > 0 && sl[j] < sl[j - 1]; j--) {
                const u8* t = sl[j]; sl[j] = sl[j - 1]; sl[j - 1] = t;
                t = sh[j]; sh[j] = sh[j - 1]; sh[j - 1] = t;
            }
        for (u32 i = 0; i < nr; ) {
            const u8* a0 = sl[i]; const u8* a1 = sh[i];
            for (i++; i < nr && sl[i] <= a1 + 64; i++) if (sh[i] > a1) a1 = sh[i];
            gms[gnm] = a0; gmn[gnm] = (u64)(a1 - a0); gnm++;
        }
        for (u32 i = 0; i < nr && geo; i++) {
            u32 k = 0;
            while (k < gnm && !(lo[i] >= gms[k] && lo[i] < gms[k] + gmn[k])) k++;
            if (k == gnm) { geo = 0; break; }
            gkey = eng_vc_mix(gkey, ((u64)k << 32) | (u64)(lo[i] - gms[k]));
        }
        for (u32 k = 0; k < gnm && geo; k++) {
            u64 cid = 0;
            if (!eng_geo_span(gms[k], gmn[k], &cid)) { geo = 0; break; }
            gkey = eng_vc_mix(gkey, cid ^ gmn[k]);
            gcont = eng_vc_mix(gcont, cid);
        }
    }
    if (geo && nr) { key = gkey; g_pcr_eng.vc_geo++; } else { geo = 0; g_pcr_eng.vc_addr++; }
    if (!key) key = 1;
    u32 p = (u32)(key ^ (key >> 32)) & (s_vc_mask);
    eng_vc_entry* e = NULL;
    for (u32 probe = 0; probe < 32; probe++, p = (p + 1) & (s_vc_mask)) {
        if (s_vc[p].key == key) { e = &s_vc[p]; break; }
        if (!s_vc[p].key) {
            if (__builtin_expect(!s_cache_cap_read, 0)) eng_cache_cap_init();
            if (s_vc_used >= s_vc_cap) {   /* full: prune, else start over */
                if (eng_vc_prune()) return NULL;
                { static int n = 0; if (PS3_LOG_FIRST(n, 64))
                    fprintf(stderr, "[rsx engine] vertex cache: %u keys, %.0f MB resident -> start over (frame %u)\n",
                            s_vc_used, s_vc_bytes / 1e6, g.frames); }
                for (u32 i = 0; i < s_vc_n; i++) eng_vc_drop(&s_vc[i]);
                memset(s_vc, 0, (size_t)s_vc_n * sizeof *s_vc); s_vc_used = 0; s_csp.vc_restarts++;
                return NULL;
            }
            e = &s_vc[p]; memset(e, 0, sizeof *e); e->key = key; s_vc_used++; s_vc_ins++;
            break;
        }
    }
    if (!e) return NULL;
    ENG_CACHE_PREDICT(s_vc, s_vc_prev, e);
    if (e->skip_until > g.frames) { ds_vc_skip++; return NULL; }
    s_vcp_nm = 0;
    s_vcp_geo = geo;
    if (geo) {   /* (pcr) the content id is the content: no hash, no write tracking (the pair memo: eng_pair_note_geo) */
        if (e->bref) np_bref_fire(&e->bref);   /* (M1 step 2) wt_ok ends */
        e->wt_ok = 0; e->unhashed = 0;
        *content = gcont;
        s_vcp_nm = gnm;
        for (u32 k = 0; k < gnm; k++) { s_vcp_ms[k] = gms[k]; s_vcp_mn[k] = gmn[k]; }
        if (e->vbuf && e->content == gcont) g_pcr_eng.vc_geo_hit++;
        return e;
    }
    if (__builtin_expect(s_ar_run != NULL, 0) && !e->seen && ar_take_vc(e, layout, content)) return e;   /* (city-keep) */
    if (!e->seen && eng_lazyhash_on()) { e->unhashed = 1; *content = 0; ds_vc_lazy++; return e; }
    /* Hash the union of the attribute spans: interleaved attributes share one. */
    for (u32 i = 1; i < nr; i++)            /* insertion sort by start */
        for (u32 j = i; j > 0 && lo[j] < lo[j - 1]; j--) {
            const u8* t = lo[j]; lo[j] = lo[j - 1]; lo[j - 1] = t;
            t = hi[j]; hi[j] = hi[j - 1]; hi[j - 1] = t;
        }
    const u8* ms[RSX_DSP_NUM_VERTEX_ATTR]; u64 mn[RSX_DSP_NUM_VERTEX_ATTR]; u32 nm = 0;
    for (u32 i = 0; i < nr; ) {
        const u8* a0 = lo[i]; const u8* a1 = hi[i];
        for (i++; i < nr && lo[i] <= a1 + 64; i++) if (hi[i] > a1) a1 = hi[i];
        ms[nm] = a0; mn[nm] = (u64)(a1 - a0); nm++;
    }
    s_vcp_nm = nm;
    for (u32 k = 0; k < nm; k++) { s_vcp_ms[k] = ms[k]; s_vcp_mn[k] = mn[k]; }
    /* rsx_wtrack: spans whose pages stayed write-protected hash as they did. */
    const int wt = rsx_wt_mode_fast();
    int wt_clean = 0;
    if (wt && e->wt_ok) {
        u64 st = 0; wt_clean = 1;
        for (u32 k = 0; k < nm && wt_clean; k++) wt_clean = rsx_wt_query(ms[k], mn[k], &st);
        wt_clean = wt_clean && st == e->wt_stamp;
        if (wt_clean && wt == 1) { *content = e->wt_content; ds_vc_wt_clean++; return e; }
    }
    if (__builtin_expect(s_ar_run != NULL, 0) && !wt_clean && ar_take_vc(e, layout, content)) return e;   /* (city-keep) */
    /* (rsx5) PS3RECOMP_WTRACK_ARM_SEEN (default 1; 0 = arm at every unclean
     * probe, as before): a span is protected only once its entry has been seen
     * before. Most first sightings never come back -- vertices the SPUs (Edge)
     * write into a ring at a new address each frame -- and protecting them cost
     * a VirtualProtect each, plus a write fault on every later SPU store into
     * those pages. A span that does recur is hashed once more and armed then. */
    if (e->bref) np_bref_fire(&e->bref);   /* (M1 step 2) hashed again (wt_ok / the buffer may change): its meshes let go */
    u64 st = 0; int armed = wt && !wt_clean && (e->seen || !eng_wt_arm_seen());
    if (armed) for (u32 k = 0; k < nm; k++) armed &= rsx_wt_arm(ms[k], mn[k], &st);
    u64 c = 0x51ED270B27A3F5E1ull;
    for (u32 k = 0; k < nm; k++) {
        c = eng_hash_span(ms[k], mn[k], c);
        ds_vc_hashed += mn[k];
    }
    if (wt_clean) {                               /* shadow mode */
        if (c != e->wt_content) { rsx_wt_report_miss("vertices", ms[0], (size_t)mn[0]); e->wt_ok = 0; }
        else rsx_wt_note_verified();
    } else if (wt) { e->wt_ok = (u8)armed; e->wt_stamp = st; e->wt_content = c; }
    *content = c;
    return e;
}

/* After a fetch: a second sighting of the same bytes in a later frame makes
 * the decoded vertices persistent; changed bytes drop them. */
static void eng_vc_after_fetch(eng_vc_entry* e, u64 content, u32 stride)
{
    const u32 bytes = dc.n_refs * stride;
    if (e->unhashed) {                 /* (rsx-vtx) PS3RECOMP_ENG_LAZY_HASH */
        /* seen once without a hash: this sighting's hash (the second
         * sighting's) is the first one recorded */
        if (e->seen) { e->unhashed = 0; e->content = content; }
        e->seen = 1; e->seen_frame = g.frames; e->last_frame = g.frames;
        return;
    }
    if (e->seen && e->content == content && e->seen_frame != g.frames) {
        if (!e->vbuf) {
            while (s_vc_bytes + bytes > ENG_VC_BUDGET) {      /* evict the stale */
                u32 tries = 0;
                for (; tries < s_vc_n; tries++, s_vc_cursor = (s_vc_cursor + 1) & (s_vc_mask)) {
                    const eng_vc_entry* ce = &s_vc[s_vc_cursor];   /* (M1 step 2) native draws count */
                    if (ce->vbuf && (ce->bref ? np_bref_lastf(ce->bref, ce->last_frame) : ce->last_frame) + 2 < g.frames) break;
                }
                if (tries == s_vc_n) break;
                eng_vc_drop(&s_vc[s_vc_cursor]);
            }
            if (s_vc_bytes + bytes <= ENG_VC_BUDGET) {
                g_rsx_vb_stride = stride;            /* (pc_draws) */
                e->vbuf = g.be->vbuf_create(g.be->user, dc.verts, bytes);
                g_rsx_vb_stride = 0;
                if (e->vbuf && s_vcp_geo) g_pcr_eng.vc_geo_new++;   /* (pcr) */
                if (e->vbuf) { e->bytes = bytes; e->n = dc.n_refs; e->stride = stride; s_vc_bytes += bytes; ds_vc_new++; s_vc_nb++;
                               e->wbox_ok = eng_hs_block() ? eng_hs_cache_box(dc.verts, &dc.layout, dc.n_refs, e->wbox)   /* (GitHub #174) */
                                          : s_wide_box && eng_pos_box(dc.verts, &dc.layout, dc.n_refs, e->wbox); }   /* (dofov) */
            }
        } else if (eng_hs_block() && e->wbox_ok != eng_hs_want(&dc.layout))   /* (GitHub #174) made before the HUD scale was on */
            e->wbox_ok = eng_hs_cache_box(dc.verts, &dc.layout, dc.n_refs, e->wbox);
        e->changes = 0;
    } else if (e->seen && e->content != content) {
        eng_vc_drop(e);
        if (++e->changes >= 3) { e->skip_until = g.frames + 240u; e->changes = 0; }
    }
    e->content = content; e->seen = 1; e->seen_frame = g.frames; e->last_frame = g.frames;
}

/* ---- resident index buffers -------------------------------------------------
 * A vertex-cache hit still decoded the draw's guest indices into references
 * (dc_decode_indices), found their range (rsx_vertex_remap_build_range),
 * rebuilt the triangle list (rsx_draw_engine_write_topology_indices) and
 * copied it into the frame's staging arena -- four passes over ~1.9 M
 * references a New Marais frame for index lists that do not change. An
 * indexed draw is keyed on everything its index list derives from (index
 * array offset, location and width, restart state, base index, primitive,
 * the index batches) and checked by a hash of the raw guest indices; when
 * the same bytes come back in a later frame the rebuilt list goes into a
 * persistent backend buffer (the vertex cache's vbuf_create), and later
 * draws with the same key and bytes skip all four passes when their vertices
 * also come from the vertex cache. Only draws whose indices form one range
 * with no restart cut qualify. PS3RECOMP_ENG_ICACHE=0 (live) = off. */
typedef struct {
    u64 key, content;
    u32 ibuf, n_draw;            /* persistent rebuilt index list, its length */
    u32 lo, span, n_src;         /* first vertex id, unique vertices, source references */
    u32 last_frame, seen_frame, skip_until;
    u8 seen, changes;
    u8 wt_ok;                    /* rsx_wtrack: runs armed, wt_content is their hash */
    u8 unhashed;                 /* (rsx-vtx) PS3RECOMP_ENG_LAZY_HASH: seen once, bytes not hashed yet */
    u32 next;                    /* PS3RECOMP_ENG_PREFETCH: the entry the next draw used, index + 1 (render spoons: u32) */
    u32 nextw[ENG_PAIR_WAYS];    /* (drawfast) PS3RECOMP_ENG_PREDICT2: ... after a draw that took pair way w */
    u64 wt_stamp, wt_content;
    /* (rsx-vtx) PS3RECOMP_ENG_PAIR_MEMO: the vertex-cache entry an index-cache
     * hit drew from last time, and what it took to find it (eng_pair_try).
     * (fastdraw) ENG_PAIR_WAYS of them with PS3RECOMP_FASTDRAW2 (one without):
     * the same index list is drawn by more than one pass a frame -- the shadow
     * cascades' position-only layout and the main pass's -- and with one memo
     * each user found the other's entry and took the whole search (dock: ~2,100
     * a frame, 61% of them the entry before last). The ways' signatures sit
     * together, so a lookup reads one line. */
    struct {
        u64 sig[ENG_PAIR_WAYS];  /* eng_pair_sig of that draw (0: none) */
        u64 vkey[ENG_PAIR_WAYS]; /* the vertex-cache entry's key */
        const u8* host[ENG_PAIR_WAYS][2];   /* its merged guest spans (host pointers) */
        u32 len[ENG_PAIR_WAYS][2];
        u32 xgen[ENG_PAIR_WAYS]; /* g_gcm_xlate_gen then */
        u32 vidx[ENG_PAIR_WAYS]; /* its slot in s_vc (render spoons: u32) */
        u8 n[ENG_PAIR_WAYS];     /* spans */
        u8 next;                 /* the way a new signature takes next */
        u32 bg[ENG_PAIR_WAYS];   /* (wtblk) rsx_wt_blk_sum of the spans when their query last passed (0: none) */
    } pair;
    /* (wtblk) PS3RECOMP_WT_BLKGEN: rsx_wt_blk_sum of the one index run (at wt_bgp) when its query last passed with
     * wt_stamp (0: none). In the padding before the 64-byte alignment: the entry stays 320 bytes. */
    const u8* wt_bgp;
    u32 wt_bg;
    u32 bref;                    /* (M1 step 2) the native meshes drawing from ibuf (as eng_vc_entry's) */
} __attribute__((aligned(64))) eng_ic_entry;
_Static_assert(sizeof(eng_ic_entry) == 320, "wtblk: eng_ic_entry grew");
#define ENG_IC_SIZE   16384u
#define ENG_IC_BUDGET (128ull << 20)
static eng_ic_entry s_ic_fixed[ENG_IC_SIZE];   /* (render spoons 1) PS3_PC_CACHE_SPOON=0 / no memory: the old table */
static eng_ic_entry* s_ic = s_ic_fixed;
static u32 s_ic_n = ENG_IC_SIZE, s_ic_mask = ENG_IC_SIZE - 1u;
static eng_ic_entry* s_ic_prev;   /* PS3RECOMP_ENG_PREFETCH (ENG_CACHE_PREDICT) */
/* (drawfast) PS3RECOMP_ENG_PREDICT2 (default 1; 0 = ENG_CACHE_PREDICT's one successor, as before): most index
 * entries are drawn by more than one pass a frame (the shadow cascades' layout and the main pass's: the pair memo's
 * ways), so one successor link per entry is the other pass's half the time. Each entry also keeps the successor
 * after a draw that took pair way w (nextw[w]); the next draw's probe first tries that predicted entry -- its key
 * equal and within the probe's 32 slots of the key's home slot, which is exactly the entry the probe would find (a
 * key is in the table once) -- and only then probes. The predicted entry's lines are prefetched as before. */
static int s_pred2_on = -1;
static eng_ic_entry* s_ic_pred;   /* the entry the next indexed draw is expected to probe */
static eng_ic_entry* s_ic_pred_def;   /* ... by the one successor link (the counters' comparison) */
static u8 s_ic_prev_w = 0xFFu;    /* the pair way s_ic_prev's draw took (0xFF: none) */
static u64 s_pred2n[4];           /* probes; predicted entry taken; the one-successor guess was right; way-specific guess used */
/* (wtblk) PS3RECOMP_WT_BLKGEN (default 0 = the page walk every time; 1 = on; PS3RECOMP_DRAWFAST bit 32 under the
 * in-run A/B). Measured 2026-11-27 (in-run A/B 3|35, stats off): the block check answers 99-100% of the queries,
 * but m08 +7.6 / +9.1 ns/draw (slower), m07 -0.5 / -2.7 ns/draw -- the page walk it replaces reads one or two
 * cached pages per span, as cheap as the block sum. Off by default for that reason: the index cache's run query (eng_ic_probe, dl_consts_ok) and the pair memo's span query (eng_pair_try)
 * first compare the blocks' generation sum with the one read before their last passing query: equal = that query
 * would pass again with the same stamp (rsx_wt_blk_sum), so it is skipped. One load per 64 KB block instead of two
 * per 4 KB page; anything else walks the pages as before. PS3RECOMP_WTBLK_STATS=1: a [wtblk] line every 600 frames. */
static int s_wtblk_on = -1;
static u64 s_wtb[6];               /* ic memo hits, ic walks, dl hits, dl walks, pair hits, pair walks */
static inline int eng_wtblk_on(void)
{
    const int lab = g_ps3_lab[PS3_LAB_DRAWFAST];
    if (__builtin_expect(lab >= 0, 0)) return (lab & 32) != 0;
    if (__builtin_expect(s_wtblk_on < 0, 0)) { const char* e = getenv("PS3RECOMP_WT_BLKGEN"); s_wtblk_on = e && *e == '1'; }
    return s_wtblk_on;
}
static void eng_wtblk_report(void)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("PS3RECOMP_WTBLK_STATS"); on = e && *e == '1'; }
    if (!on || g.frames % 600u) return;
    const double t0 = (double)(s_wtb[0] + s_wtb[1]), t1 = (double)(s_wtb[2] + s_wtb[3]), t2 = (double)(s_wtb[4] + s_wtb[5]);
    fprintf(stderr, "[wtblk] 600 frames: ic %.0f/frame %.1f%% by block | dl %.0f/frame %.1f%% | pair %.0f/frame %.1f%%\n",
            t0 / 600.0, t0 ? 100.0 * (double)s_wtb[0] / t0 : 0.0, t1 / 600.0, t1 ? 100.0 * (double)s_wtb[2] / t1 : 0.0,
            t2 / 600.0, t2 ? 100.0 * (double)s_wtb[4] / t2 : 0.0);
    memset(s_wtb, 0, sizeof s_wtb);
}
static inline int eng_pred2_on(void)
{
    const int lab = g_ps3_lab[PS3_LAB_DRAWFAST];   /* (drawfast) PS3_LIVEAB's PS3RECOMP_DRAWFAST bit 2 */
    if (__builtin_expect(lab >= 0, 0)) return (lab & 2) != 0;
    if (__builtin_expect(s_pred2_on < 0, 0)) { const char* e = getenv("PS3RECOMP_ENG_PREDICT2"); s_pred2_on = !(e && *e == '0'); }
    return s_pred2_on;
}
static inline void eng_ic_prefetch(const eng_ic_entry* e)
{
    const char* p_ = (const char*)e;
    for (u32 o_ = 0; o_ < (u32)sizeof *e; o_ += 64u) __builtin_prefetch(p_ + o_, 0, 3);
}
/* This draw's entry: the links from the previous draw's, and the default guess for the next draw (refined by
 * eng_ic_pred_way once the pair way is known). Replaces ENG_CACHE_PREDICT(s_ic, ...) when PREDICT2 is on. */
static inline void eng_ic_link(eng_ic_entry* e)
{
    if (!eng_prefetch_on()) return;
    const u32 me = (u32)(e - s_ic) + 1u;
    if (s_ic_prev && s_ic_prev != e) {
        s_ic_prev->next = me;
        if (s_ic_prev_w < ENG_PAIR_WAYS) s_ic_prev->nextw[s_ic_prev_w] = me;
    }
    s_ic_prev = e; s_ic_prev_w = 0xFFu;
    s_ic_pred = s_ic_pred_def = e->next ? &s_ic[e->next - 1u] : NULL;
    if (s_ic_pred) eng_ic_prefetch(s_ic_pred);
}
static inline void eng_ic_pred_way(eng_ic_entry* e, u32 w)
{
    if (!eng_prefetch_on() || w >= ENG_PAIR_WAYS) return;
    s_ic_prev_w = (u8)w;
    const u32 n = e->nextw[w];
    if (n && n != e->next) { s_ic_pred = &s_ic[n - 1u]; eng_ic_prefetch(s_ic_pred); s_pred2n[3]++; }
}
static int s_ic_want = -1, s_ic_applied = -2;
/* The current draw: the entry its key found (and the content it hashed to),
 * and whether the index work was skipped for it. */
static eng_ic_entry* s_ic_cur;
static u64 s_ic_cur_content;
static int s_ic_hit, s_ic_ranged;
/* (rnd1) PS3RECOMP_ENG_DELTA: the index runs the last eng_ic_probe mapped (the
 * first four) and, for a pair-memo hit, what dc_fetch found it with. */
static const u8* s_icp_runs[4];
static u32 s_icp_n;
static int s_icp_geo;   /* (pcr) the last eng_ic_probe keyed by content */
static eng_vc_entry* s_dl_pv;
static u64 s_dl_psig;
static void eng_ic_set(int id, int on) { (void)id; __atomic_store_n(&s_ic_want, on != 0, __ATOMIC_RELAXED); }
static void eng_ic_drop(eng_ic_entry* e)
{
    if (e->bref) np_bref_fire(&e->bref);   /* (M1 step 2) */
    if (e->ibuf) { pcd_be()->vbuf_release(g.be->user, e->ibuf); s_ic_bytes -= (u64)e->n_draw * 4u; s_ic_nb--; }
    e->ibuf = 0;
}
static void eng_ic_clear(void)
{
    for (u32 i = 0; i < s_ic_n; i++) eng_ic_drop(&s_ic[i]);
    memset(s_ic, 0, (size_t)s_ic_n * sizeof *s_ic); s_ic_used = 0;
}
static __attribute__((noinline)) int eng_ic_switch(void)
{
    if (__atomic_load_n(&s_ic_want, __ATOMIC_RELAXED) < 0) ps3_toggle_watch(PS3T_ENG_ICACHE, eng_ic_set);
    const int want = __atomic_load_n(&s_ic_want, __ATOMIC_RELAXED);
    if (s_ic_applied >= 0) eng_ic_clear();
    s_ic_applied = want;
    return want;
}
static int eng_ic_on(void)
{
    int on = s_ic_applied;
    if (__builtin_expect(on != __atomic_load_n(&s_ic_want, __ATOMIC_RELAXED), 0)) on = eng_ic_switch();
    return on && g.be->vbuf_create && g.be->vbuf_release && g.be->draw_vbuf_ib;
}
/* (minimap2) The index cache for this draw: it keys and rebuilds a draw with
 * one base index, so not a draw whose packets had several (dc.idx_mixed). */
static inline int eng_ic_ok(void) { return !dc.idx_mixed && eng_ic_on(); }
/* Full: keep the entries drawn in the last ENG_VC_KEEP frames; too many of
 * those: the most recent ones (PS3RECOMP_ENG_VCACHE_PRUNE=3, see eng_vc_prune);
 * else start over. */
static void eng_cache_cap_init(void)
{
    s_ic_cap_keys = s_ic_n / 4u * 3u;
    const char* e = getenv("PS3RECOMP_ENG_CACHE_TEST_CAP");
    const u32 v = e ? (u32)strtoul(e, NULL, 0) : 0u;
    if (v >= 64u) {
        if (v < s_vc_cap) s_vc_cap = v;
        if (v / 4u >= 64u && v / 4u < s_ic_cap_keys) s_ic_cap_keys = v / 4u;
        fprintf(stderr, "[rsx engine] PS3RECOMP_ENG_CACHE_TEST_CAP: vertex cache full at %u keys, index cache at %u (test)\n",
                s_vc_cap, s_ic_cap_keys);
    }
    s_cache_cap_read = 1;
}
static void eng_ic_prune(void)
{
    static eng_ic_entry tmp_fixed[ENG_IC_SIZE];
    static eng_ic_entry* tmp;
    if (!tmp) tmp = s_ic == s_ic_fixed ? tmp_fixed : (eng_ic_entry*)aligned_malloc_csp((size_t)s_ic_n * sizeof *s_ic);
    if (!tmp) { s_csp.ic_restarts++; eng_ic_clear(); return; }
    const u64 pr_t0 = ps3_ft_now();
    s_csp.ic_prunes++;
    static int env = -1;
    if (env < 0) { const char* e = getenv("PS3RECOMP_ENG_VCACHE_PRUNE"); env = e ? atoi(e) : 3; }
    const int mode = ps3_toggle_get("PS3RECOMP_ENG_VCACHE_PRUNE", env);
    const u32 half = s_ic_cap_keys / 3u * 2u;      /* ENG_IC_SIZE / 2 at the real cap */
    u32 kept = 0, keep_old = 60u, keep_new = 2u, rounds = 0;
    memcpy(tmp, s_ic, (size_t)s_ic_n * sizeof *s_ic);
    for (;;) {
        memset(s_ic, 0, (size_t)s_ic_n * sizeof *s_ic);
        kept = 0;
        for (u32 i = 0; i < s_ic_n; i++) {
            eng_ic_entry* o = &tmp[i];
            if (!o->key) continue;
            if (o->bref) o->last_frame = np_bref_lastf(o->bref, o->last_frame);   /* (M1 step 2) native draws count */
            const u32 keep = o->ibuf ? keep_old : keep_new;
            if (o->last_frame + keep < g.frames && (rounds || o->skip_until <= g.frames)) {
                eng_ic_drop(o); o->key = 0; continue;
            }
            u32 q = (u32)(o->key ^ (o->key >> 32)) & (s_ic_mask);
            while (s_ic[q].key) q = (q + 1) & (s_ic_mask);
            s_ic[q] = *o; kept++;
        }
        if (kept <= half || mode < 3 || keep_old <= 1u) break;
        keep_old /= 2u; keep_new = 1u; rounds++;
    }
    s_ic_used = kept;
    if (rounds) { static int n = 0; if (PS3_LOG_FIRST(n, 8))
        fprintf(stderr, "[rsx engine] index cache: more than %u keys in the last 60 frames -> kept the last %u frames' (%u keys)\n",
                half, keep_old, kept); }
    if (kept > half) {
        { static int n = 0; if (PS3_LOG_FIRST(n, 16))
            fprintf(stderr, "[rsx engine] index cache: %u keys -> start over (frame %u)\n", kept, g.frames); }
        rsx_lim_event(RSX_LIM_ICACHE, 1, "index cache full of recent keys: starts over");
        eng_ic_clear(); s_csp.ic_restarts++;
    }
    eng_csp_time(&s_csp.ic_prune_ns, &s_csp.ic_prune_max, pr_t0);
}
/* (render spoons 1) PS3_PC_CACHE_SPOON: the tables' sizes from RAM, once at start (before any draw). */
static void eng_cache_tables_init(void)
{
    if (s_cache_spoon >= 0) return;
    const char* e = getenv("PS3_PC_CACHE_SPOON");
    s_cache_spoon = !(e && *e == '0');
    const u64 ram = eng_ram_bytes();
    if (s_cache_spoon) {
        /* a 1/1024 share of RAM each: 8 GB -> the old 65,536 / 16,384; 16 GB -> 131,072 / 32,768; 32 GB -> 262,144 /
         * 65,536 (24 + 20 MB); never below the old sizes, at most 1M / 256K */
        /* (prep-ahead) PS3_PC_PREP_AHEAD: twice the share (1/512), so buffers kept longer leave the tables under 5/8 */
        const u64 share = pp_on() ? 512u : 1024u;
        const u32 vn = eng_pow2_floor(ram / share / sizeof(eng_vc_entry), ENG_VC_SIZE, 1u << 20);
        const u32 in = eng_pow2_floor(ram / share / sizeof(eng_ic_entry), ENG_IC_SIZE, 1u << 18);
        eng_vc_entry* v = vn > ENG_VC_SIZE ? (eng_vc_entry*)aligned_malloc_csp((size_t)vn * sizeof *v) : NULL;
        eng_ic_entry* x = in > ENG_IC_SIZE ? (eng_ic_entry*)aligned_malloc_csp((size_t)in * sizeof *x) : NULL;
        if (v) { s_vc = v; s_vc_n = vn; s_vc_mask = vn - 1u; }
        if (x) { s_ic = x; s_ic_n = in; s_ic_mask = in - 1u; }
    }
    s_vc_cap = s_vc_n / 4u * 3u;
    fprintf(stderr, "[spoonfix] vertex / index caches (PS3_PC_CACHE_SPOON=%d): %u / %u keys (%.0f / %.0f MB) for %.1f GB RAM, "
            "full at %u / %u, dead keys swept %s\n", s_cache_spoon, s_vc_n, s_ic_n,
            (double)s_vc_n * sizeof(eng_vc_entry) / 1048576.0, (double)s_ic_n * sizeof(eng_ic_entry) / 1048576.0,
            (double)ram / 1073741824.0, s_vc_n / 4u * 3u, s_ic_n / 4u * 3u, s_cache_spoon ? "every frame" : "only at the cap (a rebuild)");
}
/* One slot's entry is gone: the entries after it that probed past it move back (no tombstones). */
#define ENG_CACHE_DEL(TAB, MASK, I, MOVED) do { \
    u32 hole_ = (I); \
    for (u32 q_ = ((I) + 1u) & (MASK); (TAB)[q_].key; q_ = (q_ + 1u) & (MASK)) { \
        const u32 home_ = (u32)((TAB)[q_].key ^ ((TAB)[q_].key >> 32)) & (MASK); \
        if (((q_ - home_) & (MASK)) >= ((q_ - hole_) & (MASK))) { (TAB)[hole_] = (TAB)[q_]; hole_ = q_; (MOVED)++; } \
    } \
    memset(&(TAB)[hole_], 0, sizeof (TAB)[hole_]); \
} while (0)
static u32 s_vc_sw, s_ic_sw;   /* the sweep's cursors */
/* At each present: a slice of each table, the dead keys out. The slice: twice the keys added since the last sweep,
 * at least 1/256 of the table, 1/16 while it is over half full. */
static void eng_cache_sweep(void)
{
    if (s_cache_spoon <= 0) return;
    const u64 t0 = ps3_ft_now();
    const u32 f = g.frames;
    s_vc_prev = NULL; s_ic_prev = NULL; s_ic_pred = s_ic_pred_def = NULL;   /* links: entries may move */
    if (s_vc_used) {
        u32 k = s_vc_ins * 2u; if (k < s_vc_n / 256u) k = s_vc_n / 256u;
        if (s_vc_used > s_vc_n / 2u && k < s_vc_n / 16u) k = s_vc_n / 16u;
        if (k > s_vc_n) k = s_vc_n;
        const u32 keep_old = pp_keep(s_vc_used > s_vc_n / 8u * 5u ? 15u : ENG_VC_KEEP, s_vc_bytes, ENG_VC_BUDGET);   /* (prep-ahead) */
        for (u32 seen = 0; seen < k && s_vc_used; seen++) {
            eng_vc_entry* o = &s_vc[s_vc_sw];
            if (o->key && o->skip_until <= f) {
                u32 lf = o->last_frame;
                if (o->bref) lf = np_bref_lastf(o->bref, lf);
                if (lf + (o->vbuf ? keep_old : ENG_VC_KEEP_NEW) < f) {
                    eng_vc_drop(o);
                    ENG_CACHE_DEL(s_vc, s_vc_mask, s_vc_sw, s_csp.vc_moved);
                    s_vc_used--; s_csp.vc_swept++;
                    continue;   /* an entry may have moved into this slot: look again */
                }
            }
            s_vc_sw = (s_vc_sw + 1u) & s_vc_mask;
        }
    }
    if (s_ic_used) {
        u32 k = s_ic_ins * 2u; if (k < s_ic_n / 256u) k = s_ic_n / 256u;
        if (s_ic_used > s_ic_n / 2u && k < s_ic_n / 16u) k = s_ic_n / 16u;
        if (k > s_ic_n) k = s_ic_n;
        const u32 keep_old = pp_keep(s_ic_used > s_ic_n / 8u * 5u ? 15u : 60u, s_ic_bytes, ENG_IC_BUDGET);   /* (prep-ahead) */
        for (u32 seen = 0; seen < k && s_ic_used; seen++) {
            eng_ic_entry* o = &s_ic[s_ic_sw];
            if (o->key && o->skip_until <= f) {
                u32 lf = o->last_frame;
                if (o->bref) lf = np_bref_lastf(o->bref, lf);
                if (lf + (o->ibuf ? keep_old : 2u) < f) {
                    eng_ic_drop(o);
                    ENG_CACHE_DEL(s_ic, s_ic_mask, s_ic_sw, s_csp.ic_moved);
                    s_ic_used--; s_csp.ic_swept++;
                    continue;
                }
            }
            s_ic_sw = (s_ic_sw + 1u) & s_ic_mask;
        }
    }
    s_vc_ins = s_ic_ins = 0;
    s_csp.sweeps++;
    eng_csp_time(&s_csp.sweep_ns, &s_csp.sweep_max, t0);
}
/* The [spoonfix] cache line, every 600 frames (cumulative): rebuilds either way, the sweep's work when on. */
static void eng_cache_report(void)
{
    if (g.frames % 600u || s_cache_spoon < 0) return;
    fprintf(stderr, "[spoonfix] caches frame %u: vertex %u/%u keys, rebuilds %llu (%.1f ms, max %.2f), starts over %llu | "
            "index %u/%u, rebuilds %llu (%.1f ms, max %.2f), starts over %llu | sweep: %llu + %llu keys out, %llu + %llu moved, "
            "%.2f ms in all, avg %.1f us a frame, max %.1f us\n",
            g.frames, s_vc_used, s_vc_n, (unsigned long long)s_csp.vc_prunes, s_csp.vc_prune_ns / 1e6, s_csp.vc_prune_max / 1e6,
            (unsigned long long)s_csp.vc_restarts, s_ic_used, s_ic_n, (unsigned long long)s_csp.ic_prunes, s_csp.ic_prune_ns / 1e6,
            s_csp.ic_prune_max / 1e6, (unsigned long long)s_csp.ic_restarts, (unsigned long long)s_csp.vc_swept,
            (unsigned long long)s_csp.ic_swept, (unsigned long long)s_csp.vc_moved, (unsigned long long)s_csp.ic_moved,
            s_csp.sweep_ns / 1e6, s_csp.sweeps ? s_csp.sweep_ns / 1e3 / (double)s_csp.sweeps : 0.0, s_csp.sweep_max / 1e3);
}
/* The current indexed draw's entry, NULL when it does not qualify. *content
 * is the hash of its raw guest indices. */
/* (city-keep) as ar_take_vc: the index list made when the block arrived */
static int ar_take_ic(eng_ic_entry* e, int restart_en, u32 restart_val, u64* content)
{
    u64 st = 0;
    const ar_mesh* m = ar_find_ic(s_ar_run, s_ar_count, &st);
    if (!m || (restart_en && restart_val >= m->lo && restart_val <= m->hi) || s_ic_bytes + (u64)m->count * 4u > ENG_IC_BUDGET) return 0;
    if (e->bref) np_bref_fire(&e->bref);
    if (e->ibuf && (e->content != m->content || e->n_draw != m->count || e->lo != m->lo)) eng_ic_drop(e);
    if (!e->ibuf) {
        e->ibuf = g.be->vbuf_create(g.be->user, m->map, m->count * 4u);
        if (!e->ibuf) return 0;
        e->n_draw = e->n_src = m->count; e->lo = m->lo; e->span = m->hi - m->lo + 1u;
        s_ic_bytes += (u64)m->count * 4u; ds_ic_new++; s_ic_nb++;
    }
    e->changes = 0;
    e->wt_ok = 1; e->wt_stamp = st; e->wt_content = e->content = m->content; e->wt_bg = 0; e->unhashed = 0;
    e->seen = 1; e->seen_frame = e->last_frame = g.frames;
    *content = m->content;
    AR_COUNT(0);
    return 1;
}
static eng_ic_entry* eng_ic_probe(const rsx_dsp_index_array* ia, u32 ia_loc, int restart_en,
                                  u32 restart_val, u32 base_index, u64* content)
{
    const u32 esz = ia->is_u32 ? 4u : 2u;
    u64 key = eng_vc_mix(0x452821E638D01377ull, ((u64)ia->offset << 32) | ((u64)ia_loc << 4) |
                         ((u64)ia->is_u32 << 1) | (u64)(restart_en != 0));
    key = eng_vc_mix(key, ((u64)g.rsx.current_primitive << 32) | base_index);
    key = eng_vc_mix(key, restart_en ? restart_val : 0u);
    key = eng_vc_mix(key, dc.n_idx);
    /* (rsx-vtx) each run mapped once: the loops below used to map it again */
    const u8* runs[ENG_MAX_BATCHES];
    for (u32 b = 0; b < dc.n_idx; b++) {
        const u32 first = dc.idx[b].first, count = dc.idx[b].count;
        key = eng_vc_mix(key, ((u64)first << 32) | count);
        const u64 start = (u64)ia->offset + (u64)first * esz, bytes = (u64)count * esz;
        if (!count || start + bytes > 0x100000000ull) return NULL;
        if (!(runs[b] = eng_guest_ptr(NULL, ia_loc, (u32)start, (u32)bytes))) return NULL;
    }
    /* (rnd1) PS3RECOMP_ENG_DELTA: the runs, for the next draw's proof (dl_consts_ok) */
    s_icp_n = dc.n_idx;
    for (u32 b = 0; b < dc.n_idx && b < 4u; b++) s_icp_runs[b] = runs[b];
    /* (pcr) PS3_PC_RENDER bit 1: every run SPU-written data the registry knows -> keyed by the runs' content ids
     * instead of the index array's offset (the geometry ring moves it every frame), no hash, no write tracking */
    int geo = eng_pcr_geo_on() && dc.n_idx;
    u64 gcont = 0x1D8E4E27C47D124Full;
    if (geo) {
        u64 gk = eng_vc_mix(0x5BE0CD19137E2179ull, ((u64)ia_loc << 4) | ((u64)ia->is_u32 << 1) | (u64)(restart_en != 0));
        gk = eng_vc_mix(gk, ((u64)g.rsx.current_primitive << 32) | base_index);
        gk = eng_vc_mix(gk, restart_en ? restart_val : 0u);
        gk = eng_vc_mix(gk, dc.n_idx);
        for (u32 b = 0; b < dc.n_idx && geo; b++) {
            u64 cid = 0;
            if (!eng_geo_span(runs[b], (u64)dc.idx[b].count * esz, &cid)) { geo = 0; break; }
            gk = eng_vc_mix(eng_vc_mix(gk, cid), dc.idx[b].count);
            gcont = eng_vc_mix(gcont, cid);
        }
        if (geo) key = gk;
    }
    s_icp_geo = geo;
    if (geo) g_pcr_eng.ic_geo++; else g_pcr_eng.ic_addr++;
    if (!key) key = 1;
    u32 p = (u32)(key ^ (key >> 32)) & (s_ic_mask);
    eng_ic_entry* e = NULL;
    const int p2 = eng_pred2_on();
    if (p2) {   /* (drawfast) PS3RECOMP_ENG_PREDICT2: the predicted entry, when it is the one the probe finds */
        eng_ic_entry* pe = s_ic_pred;
        s_pred2n[0]++;
        if (pe) {
            if (pe->key == key && (((u32)(pe - s_ic) - p) & (s_ic_mask)) < 32u) { e = pe; s_pred2n[1]++; }
            if (s_ic_pred_def && s_ic_pred_def->key == key) s_pred2n[2]++;   /* prefetched too: no extra miss */
        }
    }
    if (!e)
    for (u32 probe = 0; probe < 32; probe++, p = (p + 1) & (s_ic_mask)) {
        if (s_ic[p].key == key) { e = &s_ic[p]; break; }
        if (!s_ic[p].key) {
            if (__builtin_expect(!s_cache_cap_read, 0)) eng_cache_cap_init();
            if (s_ic_used >= s_ic_cap_keys) { eng_ic_prune(); return NULL; }
            e = &s_ic[p];
            memset(e, 0, sizeof *e); e->key = key; s_ic_used++; s_ic_ins++;
            break;
        }
    }
    if (!e) return NULL;
    if (p2) eng_ic_link(e); else ENG_CACHE_PREDICT(s_ic, s_ic_prev, e);
    if (geo) {   /* (pcr) the content ids are the content */
        if (e->bref) np_bref_fire(&e->bref);   /* (M1 step 2) wt_ok ends */
        e->wt_ok = 0; e->unhashed = 0; e->wt_bg = 0;
        *content = gcont;
        if (e->ibuf && e->content == gcont) g_pcr_eng.ic_geo_hit++;
        return e;
    }
    /* (rsx-vtx) PS3RECOMP_ENG_LAZY_HASH: not hashed at its first sighting */
    if (__builtin_expect(ar_on(), 0)) {   /* (city-keep) PS3_PC_ARRIVE_AHEAD: one run of 16-bit indices, a triangle list */
        ar_start();
        s_ar_run = dc.n_idx == 1u && !ia->is_u32 && g.rsx.current_primitive == 5u && !s_guest_reader ? runs[0] : NULL;
        s_ar_count = dc.idx[0].count;
        if (s_ar_run && !e->seen && ar_take_ic(e, restart_en, restart_val, content)) return e;
    }
    if (!e->seen && eng_lazyhash_on()) { e->unhashed = 1; *content = 0; ds_ic_lazy++; return e; }
    /* The raw indices' hash -- or, rsx_wtrack, the one they had when their
     * pages were armed, while those stay unwritten. */
    const int wt = rsx_wt_mode_fast();
    int wt_clean = 0;
    if (wt && e->wt_ok) {
        u32 bg = 0;   /* (wtblk) the run's block generations, read before the query */
        if (wt == 1 && dc.n_idx == 1u && eng_wtblk_on()) {
            bg = rsx_wt_blk_sum(runs[0], (size_t)dc.idx[0].count * esz);
            if (bg && bg == e->wt_bg && runs[0] == e->wt_bgp) { s_wtb[0]++; *content = e->wt_content; ds_ic_wt_clean++; return e; }
            s_wtb[1]++;
        }
        u64 st = 0; wt_clean = 1;
        for (u32 b = 0; b < dc.n_idx && wt_clean; b++)
            wt_clean = rsx_wt_query(runs[b], (size_t)dc.idx[b].count * esz, &st);
        wt_clean = wt_clean && st == e->wt_stamp;
        if (wt_clean && wt == 1) { if (bg) { e->wt_bg = bg; e->wt_bgp = runs[0]; } *content = e->wt_content; ds_ic_wt_clean++; return e; }
    }
    if (__builtin_expect(s_ar_run != NULL, 0) && !wt_clean && ar_take_ic(e, restart_en, restart_val, content)) return e;   /* (city-keep) */
    if (e->bref) np_bref_fire(&e->bref);   /* (M1 step 2) hashed again, as eng_vc_probe */
    u64 st = 0; int armed = wt && !wt_clean && (e->seen || !eng_wt_arm_seen());   /* (rsx5) as eng_vc_probe */
    u64 c = 0x2B992DDFA23249D6ull;
    if (armed)
        for (u32 b = 0; b < dc.n_idx; b++)
            armed &= rsx_wt_arm(runs[b], (size_t)dc.idx[b].count * esz, &st);
    for (u32 b = 0; b < dc.n_idx; b++) {
        const u64 bytes = (u64)dc.idx[b].count * esz;
        c = eng_hash_span(runs[b], bytes, c);
        ds_ic_hashed += bytes;
    }
    if (wt_clean) {                               /* shadow mode */
        if (c != e->wt_content) { rsx_wt_report_miss("indices", eng_guest_ptr(NULL, ia_loc, ia->offset, 4), 4); e->wt_ok = 0; }
        else rsx_wt_note_verified();
    } else if (wt) { e->wt_ok = (u8)armed; e->wt_stamp = st; e->wt_content = c; e->wt_bg = 0; }
    *content = c;
    return e;
}
/* After an indexed draw went the whole way (the rebuilt list is in
 * g.indices): a second sighting of the same indices in a later frame makes
 * the list resident; changed indices drop it. */
static void eng_ic_after_draw(eng_ic_entry* e, u64 content, u32 n_draw)
{
    if (e->skip_until > g.frames) return;
    if (e->unhashed) {                 /* (rsx-vtx) PS3RECOMP_ENG_LAZY_HASH, as eng_vc_after_fetch */
        if (e->seen) { e->unhashed = 0; e->content = content; }
        e->seen = 1; e->seen_frame = g.frames; e->last_frame = g.frames;
        return;
    }
    if (e->seen && e->content == content && e->seen_frame != g.frames) {
        if (!e->ibuf && s_ic_ranged && !dc.n_cuts && dc.refs_remapped && dc.n_refs &&
            s_ic_bytes + (u64)n_draw * 4u > ENG_IC_BUDGET)
            rsx_lim_event(RSX_LIM_ICACHE_MB, 0, "index cache byte budget: a list stays uncached (rebuilt every draw)");
        if (!e->ibuf && s_ic_ranged && !dc.n_cuts && dc.refs_remapped && dc.n_refs &&
            s_ic_bytes + (u64)n_draw * 4u <= ENG_IC_BUDGET) {
            e->ibuf = g.be->vbuf_create(g.be->user, g.indices, n_draw * 4u);
            if (e->ibuf) {
                e->n_draw = n_draw; e->lo = dc.refs[0].vertex_id;
                e->span = dc.n_refs; e->n_src = dc.n_source_refs;
                s_ic_bytes += (u64)n_draw * 4u; ds_ic_new++; s_ic_nb++;
            }
        }
        e->changes = 0;
    } else if (e->seen && e->content != content) {
        eng_ic_drop(e);
        if (++e->changes >= 3) { e->skip_until = g.frames + 240u; e->changes = 0; }
    }
    e->content = content; e->seen = 1; e->seen_frame = g.frames; e->last_frame = g.frames;
}

/* The draw's fetch plan. PS3RECOMP_ENG_PLAN_LAYOUT=1 (default 0 = all
 * sixteen attributes decoded and the plan cleared, as before): only the
 * layout's attributes (rsx_vertex_fetch_plan_init_layout). */
static void eng_plan_init(const rsx_vertex_layout_plan* layout)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("PS3RECOMP_ENG_PLAN_LAYOUT"); on = !(e && e[0] == '0'); }   /* rsx3: default on */
    if (on) rsx_vertex_fetch_plan_init_layout(&dc.fetch_plan, &g.rsx, layout, eng_guest_ptr, NULL);
    else    rsx_vertex_fetch_plan_init(&dc.fetch_plan, &g.rsx, layout, eng_guest_ptr, NULL);
}
/* Write the references an index-cache hit left out (dc.refs_lazy). */
static void dc_refs_fill(void)
{
    if (!dc.refs_lazy) return;
    const u32 lo = dc.refs[0].vertex_id;
    for (u32 i = 1; i < dc.n_refs; i++) { dc.refs[i].vertex_id = lo + i; dc.refs[i].base_index = dc.lazy_base; }
    dc.refs_lazy = 0;
}
/* ---- (rsx-vtx) PS3RECOMP_ENG_PAIR_MEMO ---------------------------------------
 * An index-cache hit whose vertices come from the vertex cache (most of a
 * city frame's draws) still decoded the attribute registers into a fetch
 * plan, mapped every attribute's span, built the vertex-cache key, probed the
 * 4 MB table and merged the spans -- all to find the same entry as last
 * time. The index entry now remembers that entry together with a hash of
 * everything the search reads: the layout, VERTEX_DATA_BASE_OFFSET, the
 * divider operation, the element base, the run (lo, span) and each slot's
 * format, offset and current-value registers. With the hash equal and no IO
 * remap since (g_gcm_xlate_gen), the search would land on the same key, so the
 * entry is taken directly; its spans' pages must still be unwritten
 * (rsx_wtrack, as the probe's clean path asks) with the same version stamp.
 * Anything else -- shadow tracking, a test reader, more than two spans, a
 * changed register, a pruned table -- goes the whole way as before, which
 * records the pair again. Default 1; 0 = the search every time. */
static int s_pair_on = -1;
static inline int eng_pair_on(void)
{
    if (__builtin_expect(s_pair_on < 0, 0)) {
        const char* e = getenv("PS3RECOMP_ENG_PAIR_MEMO");
        s_pair_on = !(e && e[0] == '0');
    }
    return s_pair_on && !s_guest_reader && rsx_wt_mode_fast() == 1;
}
static u64 eng_pair_sig(const rsx_vertex_layout_plan* layout, u32 base_index, const eng_ic_entry* e)
{
    const u32* R = g.rsx.regs;
    u64 h = eng_vc_mix(0x6C62272E07BB0142ull, ((u64)layout->mask << 32) | layout->stride);
    h = eng_vc_mix(h, ((u64)R[0x1738u >> 2] << 32) | R[0x1FC0u >> 2]);   /* VERTEX_DATA_BASE_OFFSET, divider op */
    h = eng_vc_mix(h, ((u64)base_index << 32) | e->lo);
    h = eng_vc_mix(h, ((u64)layout->count << 32) | e->span);
    for (u32 slot = 0; slot < layout->count; slot++) {
        const u32 a = layout->attrs[slot] & 15u;
        h = eng_vc_mix(h, ((u64)R[(0x1740u >> 2) + a] << 32) | R[(0x1680u >> 2) + a]);   /* VTXFMT, VTXBUF_OFFSET */
        const u32* d = &R[(0x1C00u >> 2) + a * 4u];                                     /* VERTEX_DATA4F_M (current value) */
        h = eng_vc_mix(h, ((u64)d[0] << 32) | d[1]);
        h = eng_vc_mix(h, ((u64)d[2] << 32) | d[3]);
    }
    return h ? h : 1u;
}
/* The remembered vertex-cache entry when it still answers this draw, else NULL. */
static eng_vc_entry* eng_pair_try(const eng_ic_entry* e, u64 sig, const rsx_vertex_layout_plan* layout)
{
    /* (fastdraw) the way holding this signature (one way: way 0, as before) */
    u32 w = 0;
    while (w < s_pair_ways && e->pair.sig[w] != sig) w++;
    if (w == s_pair_ways || !e->pair.sig[w] || (e->pair.n[w] & 0x80u) ||   /* (pcr) a way of eng_pair_note_geo's */
        e->pair.xgen[w] != __atomic_load_n(&g_gcm_xlate_gen, __ATOMIC_ACQUIRE)) {
        /* (fastdraw) PS3RECOMP_ENG_DELTA_STATS=2: why */
        const int r = !e->pair.sig[0] ? 0 : w == s_pair_ways ? 1 : 2;
        s_dlx_pm[r]++;
        if (r == 1 && s_dlx_psig[1][(u32)(e - s_ic) & 16383u] == sig) s_dlx_pm[7]++;
        return NULL;
    }
    s_pair_way = w;
    eng_vc_entry* ve = &s_vc[e->pair.vidx[w]];
    if (ve->key != e->pair.vkey[w] || !ve->vbuf || !ve->wt_ok || ve->unhashed || ve->skip_until > g.frames ||
        ve->n != e->span || ve->stride != layout->stride || ve->content != ve->wt_content) {
        s_dlx_pm[3]++;
        return NULL;
    }
    u32 bg = 0;   /* (wtblk) the spans' block generations, read before the query */
    if (eng_wtblk_on()) {
        bg = 1;
        for (u32 k = 0; k < e->pair.n[w]; k++) {
            const u32 s = rsx_wt_blk_sum(e->pair.host[w][k], e->pair.len[w][k]);
            if (!s) { bg = 0; break; }
            bg += s;
        }
        if (bg && bg == e->pair.bg[w]) { s_wtb[4]++; return ve; }
        s_wtb[5]++;
    }
    u64 st = 0;
    for (u32 k = 0; k < e->pair.n[w]; k++)
        if (!rsx_wt_query(e->pair.host[w][k], e->pair.len[w][k], &st)) { s_dlx_pm[4]++; return NULL; }
    if (st != ve->wt_stamp) { s_dlx_pm[5]++; return NULL; }
    if (bg) ((eng_ic_entry*)e)->pair.bg[w] = bg;   /* the memo's own field: the entry is otherwise read only here */
    return ve;
}
/* After the whole way found `ve` for an index-cache hit: remember it. */
static void eng_pair_note(eng_ic_entry* e, const eng_vc_entry* ve, u64 sig, u32 xgen)
{
    /* (fastdraw) the way this signature has, else the next one round (one
     * way: way 0, as before) */
    u32 w = 0;
    if (s_pair_ways > 1u) {
        while (w < s_pair_ways && e->pair.sig[w] != sig) w++;
        if (w == s_pair_ways) { w = e->pair.next % s_pair_ways; e->pair.next = (u8)((w + 1u) % s_pair_ways); }
    }
    e->pair.sig[w] = 0; e->pair.bg[w] = 0;   /* (wtblk) new spans: no memo */
    { const u32 ei = (u32)(e - s_ic) & 16383u;   /* (fastdraw) DELTA_STATS=2: the signatures this entry was noted with */
      if (s_dlx_psig[0][ei] != sig) { s_dlx_psig[1][ei] = s_dlx_psig[0][ei]; s_dlx_psig[0][ei] = sig; } }
    if (!sig || !ve->wt_ok || !s_vcp_nm || s_vcp_nm > 2u || rsx_wt_mode_fast() != 1) {
        s_dlx_pn[!sig ? 0 : !ve->wt_ok ? 1 : !s_vcp_nm ? 2 : s_vcp_nm > 2u ? 3 : 4]++;
        s_dlx_pn[7] += s_vcp_nm;
        return;
    }
    for (u32 k = 0; k < s_vcp_nm; k++) {
        if (s_vcp_mn[k] > 0xFFFFFFFFull) { s_dlx_pn[5]++; return; }
        e->pair.host[w][k] = s_vcp_ms[k]; e->pair.len[w][k] = (u32)s_vcp_mn[k];
    }
    e->pair.n[w] = (u8)s_vcp_nm;
    e->pair.vkey[w] = ve->key;
    e->pair.vidx[w] = (u32)(ve - s_vc);
    e->pair.xgen[w] = xgen;
    e->pair.sig[w] = sig;
}

/* ---- (pcr) PS3_PC_RENDER bit 1: the pair memo for geometry found by content ------------------------------------
 * The SPU geometry job writes a mesh's indices and vertices into its ring at a new place every frame, so the pair
 * memo's signature (which hashes the vertex arrays' offsets) and its host spans never matched twice. For an index
 * entry found by content, the signature takes each vertex array's offset RELATIVE to the index array's (the job
 * writes both into one allocation, so the distance is the mesh's own), and the memo keeps the merged vertex spans
 * relative to the index run. A hit re-reads the spans' content ids where they are now and takes the vertex entry
 * only when they make its content again: exact, without the fetch plan, the vertex-cache key or its probe.
 * Local memory only (an IO-mapped offset is not linear across pages). */
static u64 eng_pair_sig_geo(const rsx_vertex_layout_plan* layout, u32 base_index, const eng_ic_entry* e,
                            const rsx_dsp_index_array* ia, u32 ia_loc)
{
    if (ia_loc != RSX_LOCATION_LOCAL || !dc.n_idx) return 0;
    const u32* R = g.rsx.regs;
    u64 h = eng_vc_mix(0x3C6EF372FE94F82Bull, ((u64)layout->mask << 32) | layout->stride);
    h = eng_vc_mix(h, ((u64)R[0x1738u >> 2] << 32) | R[0x1FC0u >> 2]);   /* VERTEX_DATA_BASE_OFFSET, divider op */
    h = eng_vc_mix(h, ((u64)base_index << 32) | e->lo);
    h = eng_vc_mix(h, ((u64)layout->count << 32) | e->span);
    h = eng_vc_mix(h, ((u64)dc.idx[0].first << 32) | dc.n_idx);
    for (u32 slot = 0; slot < layout->count; slot++) {
        const u32 a = layout->attrs[slot] & 15u;
        const u32 off = R[(0x1680u >> 2) + a];
        if (off >> 31) return 0;                                            /* main memory: not this memo */
        h = eng_vc_mix(h, ((u64)R[(0x1740u >> 2) + a] << 32) | (u32)((off & 0x7FFFFFFFu) - ia->offset));
        const u32* d = &R[(0x1C00u >> 2) + a * 4u];
        h = eng_vc_mix(h, ((u64)d[0] << 32) | d[1]);
        h = eng_vc_mix(h, ((u64)d[2] << 32) | d[3]);
    }
    return h ? h : 1u;
}
static eng_vc_entry* eng_pair_try_geo(const eng_ic_entry* e, u64 sig, const rsx_vertex_layout_plan* layout)
{
    u32 w = 0;
    while (w < s_pair_ways && !(e->pair.sig[w] == sig && (e->pair.n[w] & 0x80u))) w++;
    if (w == s_pair_ways) { g_pcr_eng.pair_geo_miss++; return NULL; }
    eng_vc_entry* ve = &s_vc[e->pair.vidx[w]];
    if (ve->key != e->pair.vkey[w] || !ve->vbuf || ve->skip_until > g.frames || ve->n != e->span ||
        ve->stride != layout->stride || !s_icp_runs[0]) { g_pcr_eng.pair_geo_stale++; return NULL; }
    const u8* run0 = s_icp_runs[0];
    u64 gc = 0x7A6F6E6B6F6E7465ull;                 /* eng_vc_probe's content seed, the same order */
    const u32 n = e->pair.n[w] & 0x7Fu;
    for (u32 k = 0; k < n; k++) {
        u64 cid = 0;
        if (!eng_geo_span(run0 + (intptr_t)e->pair.host[w][k], e->pair.len[w][k], &cid)) { g_pcr_eng.pair_geo_stale++; return NULL; }
        gc = eng_vc_mix(gc, cid);
    }
    if (gc != ve->content) { g_pcr_eng.pair_geo_changed++; return NULL; }
    s_pair_way = w;
    g_pcr_eng.pair_geo_hit++;
    return ve;
}
static void eng_pair_note_geo(eng_ic_entry* e, const eng_vc_entry* ve, u64 sig)
{
    if (!sig || !s_vcp_geo || !s_vcp_nm || s_vcp_nm > 2u || !s_icp_runs[0]) return;
    u32 w = 0;
    if (s_pair_ways > 1u) {
        while (w < s_pair_ways && e->pair.sig[w] != sig) w++;
        if (w == s_pair_ways) { w = e->pair.next % s_pair_ways; e->pair.next = (u8)((w + 1u) % s_pair_ways); }
    }
    e->pair.sig[w] = 0; e->pair.bg[w] = 0;
    for (u32 k = 0; k < s_vcp_nm; k++) {
        if (s_vcp_mn[k] > 0xFFFFFFFFull) return;
        e->pair.host[w][k] = (const u8*)(intptr_t)(s_vcp_ms[k] - s_icp_runs[0]);   /* a distance, not a pointer */
        e->pair.len[w][k] = (u32)s_vcp_mn[k];
    }
    e->pair.n[w] = (u8)(s_vcp_nm | 0x80u);
    e->pair.vkey[w] = ve->key;
    e->pair.vidx[w] = (u32)(ve - s_vc);
    e->pair.xgen[w] = 0;
    e->pair.sig[w] = sig;
    g_pcr_eng.pair_geo_noted++;
}

/* (rsx-vtx) PS3RECOMP_ENG_FETCH_FAST (default 1; 0 = rsx_vertex_fetch_all
 * always): consecutive runs through rsx_vertex_fetch_all_ex. */
static int s_fetch_fast = -1;
static inline int eng_fetch_fast_on(void)
{
    if (__builtin_expect(s_fetch_fast < 0, 0)) {
        const char* e = getenv("PS3RECOMP_ENG_FETCH_FAST");
        s_fetch_fast = !(e && e[0] == '0');
    }
    return s_fetch_fast;
}
#include "rsx_gpuvtx_dry.inc"   /* (gpuvtx) PS3RECOMP_GPUVTX_DRY: the GPU vertex path's per-draw CPU work, timed */
/* (pcr) PS3_PC_RENDER bit 32 -- GPU vertex conversion. A consecutive run whose attributes all lie in plain guest
 * spans goes to the GPU as the guest's own formats: each attribute's span is copied into its own array with only
 * the byte order swapped (three-component 8/16-bit attributes padded to four with w = 1, the value the CPU path
 * gives), and the backend draws it with a twin pipeline whose vertex input is set per draw
 * (VK_EXT_vertex_input_dynamic_state). The float4 conversion, 16 bytes per attribute per vertex, is gone.
 * Not: the packed CMP type (6), instanced attributes, inline arrays, DRAW_ARRAYS, a mesh the vertex cache is
 * about to keep (it needs the float4 copy), wide-HUD frames (their boxes read dc.verts). [pcr-raw] counts. */
static u64 s_raw_e[12];   /* tried, taken, no-backend, shape, type, span, format, cache-keeps, bytes in, bytes float4 */
/* (small spoons, 2026-11-30) PS3_PC_RAW_FREQ (default 1; 0 = refused as before): attributes with a frequency divider
 * (the title's instanced draws: a template MODULO and per-copy data DIVIDE -- crowds, debris, foliage, icons) go the
 * GPU way too. Each such attribute is gathered element by element in its own format ((e0 + v) % or / frequency, the
 * fetch's own rule, rsx_vertex_element_index); the others stay one span copy. They used to send the whole draw to the
 * CPU float4 fetch (dc_fetch): up to 1,700-3,700 draws a frame in the Beast opening, the draw thread's biggest cost. */
static int s_raw_freq = -1;
static u64 s_raw_freq_n;
static int s_raw_fmts_ok = -1;
static u32 s_raw_fmts;
static void eng_raw_report(void)
{
    static u32 last;
    if (!s_raw_e[0] || g.frames - last < 600u) return;
    const double f = (double)(g.frames - last);
    last = g.frames;
    fprintf(stderr, "[pcr-raw] frame %u: %.0f tried/frame, %.0f raw (%.1f%%, %.0f non-indexed); refused: shape %.0f, type %.0f, "
            "instanced %.0f, span %.0f, format %.0f, cache %.0f; inline tried %.0f; %.0f KB packed vs %.0f KB float4 a frame\n",
            g.frames, s_raw_e[0] / f, s_raw_e[1] / f, s_raw_e[0] ? 100.0 * s_raw_e[1] / s_raw_e[0] : 0.0, s_raw_e[11] / f,
            s_raw_e[3] / f, s_raw_e[4] / f, s_raw_e[10] / f, s_raw_e[5] / f, s_raw_e[6] / f, s_raw_e[7] / f, s_raw_e[2] / f,
            s_raw_e[8] / f / 1024.0, s_raw_e[9] / f / 1024.0);
    memset(s_raw_e, 0, sizeof s_raw_e);
    if (s_skin.n_on || s_skin.n_cpu || s_skin.n_lost) {
        fprintf(stderr, "[gpuskin] frame %u: per frame %.1f draws skinned on the GPU, %.2f on the CPU (fallback), %.2f NOT skinned"
                " | owned meshes %.1f a frame (%.1f without guest arrays), vertex fetch %.2f us each, %.3f ms a frame\n",
                g.frames, s_skin.n_on / f, s_skin.n_cpu / f, s_skin.n_lost / f, s_skin.own_n / f, s_skin.own_fast / f,
                s_skin.own_n ? s_skin.own_ns / 1e3 / (double)s_skin.own_n : 0.0, s_skin.own_ns / 1e6 / f);
        s_skin.n_on = s_skin.n_cpu = s_skin.n_lost = 0; s_skin.own_n = s_skin.own_fast = s_skin.own_ns = 0; }
    eng_skin_verify_report();
}
static int eng_raw_try(const rsx_vertex_layout_plan* layout, const eng_vc_entry* ve, u64 vc_content)
{
    s_raw_e[0]++;
    if (__builtin_expect(s_raw_fmts_ok < 0, 0)) {
        s_raw_fmts = (g.be->draw_raw && g.be->raw_formats) ? g.be->raw_formats(g.be->user) : 0;
        s_raw_fmts_ok = s_raw_fmts != 0;
        fprintf(stderr, "[pcr-raw] GPU vertex conversion: %s (formats 0x%08X)\n",
                s_raw_fmts_ok ? "on" : "OFF (the backend or device has no dynamic vertex input)", s_raw_fmts);
    }
    if (!s_raw_fmts_ok) return 0;
    /* (GitHub #164, 2026-12-04) a wide picture (any aspect but 16:9: s_wide_box) refused every draw here, because its
     * HUD boxes read dc.verts. But GPU skinning (PS3_PC_GPUSKIN, 4 by default since 3e2518c4) only happens on this
     * path, and with 4 the job no longer skins known segments: at 16:10 / 21:9 / 32:9 / 4:3 every character drew
     * UNSKINNED (the [gpuskin] line: 0 on the GPU, ~80 NOT skinned a frame) -- huge flat planes and spikes over the
     * whole screen in cutscenes. A skinned draw (skin block or owned mesh) is a character's, never a HUD UI quad
     * (the box's only reader, and it falls back to "pinned" without dc.verts), so it takes this path at any aspect.
     * PS3_PC_WIDE_RAWSKIN=0: as before (test switch). */
    static int wide_rawskin = -1;
    if (__builtin_expect(wide_rawskin < 0, 0)) { const char* e = getenv("PS3_PC_WIDE_RAWSKIN"); wide_rawskin = !(e && *e == '0'); }
    if ((dc.n_idx && dc.n_arr) || (!dc.n_idx && !dc.n_arr && !dc.inl) || (s_wide_box && !(wide_rawskin && g_pcr_skin)) ||
        (eng_hs_block() && !g_pcr_skin) ||   /* (GitHub #174) the HUD scale reads the HUD's boxes */
        !dc.n_refs || layout->count > RSX_DSP_NUM_VERTEX_ATTR) {
        s_raw_e[3]++; return 0; }
    if (dc.inl) s_raw_e[2]++;   /* (counted: inline streams tried) */
    /* the run's first element: an attribute's span must hold [e0, e0 + n) (a guest array's span starts there; an
     * inline stream's at element 0) */
    const u32 e0 = rsx_vertex_element_index(dc.refs[0].vertex_id, dc.refs[0].base_index, 0, 0);
    /* (m4f) an owned mesh (eng_mesh_fast): the arrays the skinning twin replaces are not read from the guest */
    u32 own = 0;
    if (g_pcr_skin_static && g_pcr_skin && eng_mesh_fast() && g.be->set_skin && (u64)e0 + dc.n_refs <= g_pcr_skin->numv && !dc.inl) {
        const u32 key = g_pcr_skin_key;
        own = 1u << (key & 15u);
        if (((key >> 4) & 15u) < 15u) own |= 1u << ((key >> 4) & 15u);
        if (((key >> 8) & 15u) < 15u) own |= 1u << ((key >> 8) & 15u);
    }
    /* the vertex cache keeps this mesh now (its second sighting, same bytes): that needs the float4 copy */
    if (ve && !g_pcr_skin && !ve->unhashed && ve->seen && ve->content == vc_content && ve->seen_frame != g.frames && !ve->vbuf) {
        s_raw_e[7]++; return 0; }
    const u32 n = dc.n_refs;
    u64 need = 0;
    for (u32 slot = 0; slot < layout->count; slot++) {
        const rsx_vertex_fetch_attr* f = &dc.fetch_plan.attr[layout->attrs[slot]];
        if (!f->desc.type || !f->desc.size || (dc.inl && !f->stable_base)) { need += 16u; continue; }   /* default */
        if ((own >> layout->attrs[slot]) & 1u) { need += 16u; continue; }   /* (m4f) one constant element */
        const u32 t = f->desc.type, z = f->desc.size;
        if (f->desc.frequency > 1u) {
            if (__builtin_expect(s_raw_freq < 0, 0)) {
                const char* e = getenv("PS3_PC_RAW_FREQ"); s_raw_freq = !(e && e[0] == '0');
                fprintf(stderr, "[pcr-raw] attributes with a frequency divider: %s (PS3_PC_RAW_FREQ)\n", s_raw_freq ? "the GPU way" : "refused (the CPU fetch)");
            }
            if (!s_raw_freq || dc.inl || !f->stable_base) { s_raw_e[10]++; return 0; }
        }
        if (z > 4u || t > 7u || (t == 6u && z != 1u)) { s_raw_e[4]++; return 0; }
        if (f->desc.frequency <= 1u &&
            (!f->stable_base || e0 < f->stable_first || (u64)e0 + n - 1u > f->stable_last || (!f->stride && n > 1u))) {
            s_raw_e[5]++; return 0; }
        const u32 ft = t == 6u ? 2u : t, fz = t == 6u ? 3u : z;   /* CMP: decoded to float3 below */
        const u32 cb = ft == 2u ? 4u : (ft == 4u || ft == 7u) ? 1u : 2u;
        const u32 oz = (fz == 3u && cb < 4u) ? 4u : fz;
        if (!(s_raw_fmts & (1u << (ft * 4u + oz - 1u)))) { s_raw_e[6]++; return 0; }
        need += ((u64)n * cb * oz + 15u) & ~(u64)15u;
    }
    if (need > (64u << 20)) { s_raw_e[3]++; return 0; }
    if (need > dc.raw_cap) {
        u32 cap = dc.raw_cap ? dc.raw_cap : (1u << 16);
        while (cap < need) cap *= 2u;
        u8* nb = (u8*)realloc(dc.raw_buf, cap);
        if (!nb) { s_raw_e[3]++; return 0; }
        dc.raw_buf = nb; dc.raw_cap = cap;
    }
    u32 off = 0;
    for (u32 slot = 0; slot < layout->count; slot++) {
        const rsx_vertex_fetch_attr* f = &dc.fetch_plan.attr[layout->attrs[slot]];
        rsx_be_raw_attr* a = &dc.raw_attr[slot];
        a->slot = (u8)slot; a->pad = 0; a->offset = off;
        u8* d = dc.raw_buf + off;
        if (f->desc.type && f->desc.size && ((own >> layout->attrs[slot]) & 1u)) {   /* (m4f) the twin replaces it: (0,0,0,1), as
                                                     * a float3 / CMP fetch's w */
            const float c[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
            memcpy(d, c, 16);
            a->type = 2; a->size = 4; a->stride = 0;
            off += 16u;
            continue;
        }
        if (!f->desc.type || !f->desc.size || (dc.inl && !f->stable_base)) {   /* a disabled array (or one an inline
                                                     * stream lacks): its current value, read for every vertex */
            memcpy(d, f->default_value, 16);
            a->type = 2; a->size = 4; a->stride = 0;
            off += 16u;
            continue;
        }
        const u32 t = f->desc.type, z = f->desc.size, st = f->stride;
        const u8* src = f->stable_base + (u64)(e0 - f->stable_first) * st;
        if (f->desc.frequency > 1u) {   /* (small spoons) PS3_PC_RAW_FREQ: element by element */
            const u32 fq = f->desc.frequency, mod = (dc.fetch_plan.divider_mask >> layout->attrs[slot]) & 1u;
            const u32 cb = t == 6u ? 4u : t == 2u ? 4u : (t == 4u || t == 7u) ? 1u : 2u;
            const u32 oz = t == 6u ? 3u : (z == 3u && cb < 4u) ? 4u : z;
            a->type = (u8)(t == 6u ? 2u : t); a->size = (u8)oz; a->stride = cb * oz;
            u8* o = d;
            for (u32 v = 0; v < n; v++) {
                const u32 idx = (e0 + v) & 0x000FFFFFu, el = mod ? idx % fq : idx / fq;
                const u8* sp = (el >= f->stable_first && el <= f->stable_last) ? f->stable_base + (u64)(el - f->stable_first) * st
                                                                              : f->stable_base;   /* (never: the plan's range) */
                if (t == 6u) {
                    u32 w; memcpy(&w, sp, 4); w = __builtin_bswap32(w);
                    s32 x = (s32)(w & 0x7FFu), y = (s32)((w >> 11) & 0x7FFu), zz = (s32)((w >> 22) & 0x3FFu);
                    if (x & 0x400) x -= 0x800;
                    if (y & 0x400) y -= 0x800;
                    if (zz & 0x200) zz -= 0x400;
                    const float fv[3] = { (float)x / 1023.0f, (float)y / 1023.0f, (float)zz / 511.0f };
                    memcpy(o, fv, 12); o += 12;
                } else if (cb == 4u) {
                    for (u32 k = 0; k < z; k++) { u32 w; memcpy(&w, sp + k * 4u, 4); w = __builtin_bswap32(w); memcpy(o, &w, 4); o += 4; }
                } else if (cb == 2u) {
                    const u16 one = t == 1u ? 0x7FFFu : t == 3u ? 0x3C00u : 1u;
                    for (u32 k = 0; k < z; k++) { u16 hh; memcpy(&hh, sp + k * 2u, 2); hh = __builtin_bswap16(hh); memcpy(o, &hh, 2); o += 2; }
                    if (oz != z) { memcpy(o, &one, 2); o += 2; }
                } else {
                    const u8 one = t == 4u ? 255u : 1u;
                    for (u32 k = 0; k < z; k++) *o++ = sp[k];
                    if (oz != z) *o++ = one;
                }
            }
            off += ((u32)(n * cb * oz) + 15u) & ~15u;
            s_raw_freq_n++;
            continue;
        }
        if (t == 6u) {   /* CMP (11:11:10 signed, one big-endian word): float3, as rsx_vertex_fetch_all_ex decodes it */
            a->type = 2; a->size = 3; a->stride = 12;
            float* o = (float*)d;
            for (u32 v = 0; v < n; v++, src += st) {
                u32 w; memcpy(&w, src, 4); w = __builtin_bswap32(w);
                s32 x = (s32)(w & 0x7FFu), y = (s32)((w >> 11) & 0x7FFu), zz = (s32)((w >> 22) & 0x3FFu);
                if (x & 0x400) x -= 0x800;
                if (y & 0x400) y -= 0x800;
                if (zz & 0x200) zz -= 0x400;
                *o++ = (float)x / 1023.0f; *o++ = (float)y / 1023.0f; *o++ = (float)zz / 511.0f;
            }
            off += ((u32)(n * 12u) + 15u) & ~15u;
            continue;
        }
        const u32 cb = t == 2u ? 4u : (t == 4u || t == 7u) ? 1u : 2u;
        const u32 oz = (z == 3u && cb < 4u) ? 4u : z;
        a->type = (u8)t; a->size = (u8)oz; a->stride = cb * oz;
        if (cb == 4u) {
            u32* o = (u32*)d;
            for (u32 v = 0; v < n; v++, src += st)
                for (u32 k = 0; k < z; k++) { u32 w; memcpy(&w, src + k * 4u, 4); *o++ = __builtin_bswap32(w); }
        } else if (cb == 2u) {
            u16* o = (u16*)d;
            const u16 one = t == 1u ? 0x7FFFu : t == 3u ? 0x3C00u : 1u;   /* w = 1 in that format */
            for (u32 v = 0; v < n; v++, src += st) {
                for (u32 k = 0; k < z; k++) { u16 h; memcpy(&h, src + k * 2u, 2); *o++ = __builtin_bswap16(h); }
                if (oz != z) *o++ = one;
            }
        } else {
            u8* o = d;
            const u8 one = t == 4u ? 255u : 1u;
            if (z == 4u && st == 4u) memcpy(o, src, (size_t)n * 4u);
            else for (u32 v = 0; v < n; v++, src += st) {
                for (u32 k = 0; k < z; k++) *o++ = src[k];
                if (oz != z) *o++ = one;
            }
        }
        off += ((u32)(n * cb * oz) + 15u) & ~15u;
    }
    dc.raw = 1;
    dc.raw_n = layout->count;
    dc.raw_bytes = off;
    if (g_pcr_skin) {   /* (m4) */
        s_skin.e0 = e0; s_skin.n = n;
        if (g.be->set_skin && (u64)e0 + n <= g_pcr_skin->numv && !dc.inl) { s_skin.on = 1; s_skin.key = g_pcr_skin_key; }
    }
    dc.n_verts = n;
    if (own) s_skin.own_fast++;
    s_raw_e[1]++;
    s_raw_e[8] += off;
    s_raw_e[9] += (u64)n * layout->stride;
    return 1;
}

/* (prep-ahead) PS3_PC_PREP_AHEAD: a single-run indexed draw's references and triangle list from the record the
 * background thread made at list submit (rsx_pcr_prep.inc), when its bytes are still the ones it decoded. 1 = taken
 * (refs = the run lo..hi, dc.pre_map = the list); 0 = the old way. */
static int s_pp_dedup = -1;
static int dc_fetch_prepared(const rsx_dsp_index_array* ia, u32 ia_loc, int restart_en, u32 restart_val, u32 bbase)
{
    if (__builtin_expect(s_pp_dedup < 0, 0)) s_pp_dedup = getenv("PS3RECOMP_ENG_DEDUP") ? 1 : 0;
    if (s_pp_dedup || dc.n_refs) return 0;
    const u32 first = dc.idx[0].first, count = dc.idx[0].count, esz = ia->is_u32 ? 4u : 2u;
    const u64 start = (u64)ia->offset + (u64)first * esz, bytes = (u64)count * esz;
    if (count < 2u || start + bytes > 0x100000000ull) return 0;
    const u8* run = eng_guest_ptr(NULL, ia_loc, (u32)start, (u32)bytes);
    if (!run) return 0;
    const pp_rec* r = pp_find(run, count, ia->is_u32);
    if (!r) { if (g_pcr_in_list) s_pp_st[1]++; return 0; }
    if (!r->ok || (restart_en && restart_val >= r->lo && restart_val <= r->hi)) { s_pp_st[3]++; return 0; }
    /* the bytes now: the index cache's hash of this run when it made one (same seed, one run), else hashed here */
    const u64 h = (s_ic_cur && !s_icp_geo && s_ic_cur_content) ? s_ic_cur_content : eng_hash_span(run, bytes, PP_IC_SEED);
    if (h != r->hash) { __atomic_store_n(&((pp_rec*)r)->stale, (u8)1, __ATOMIC_RELAXED); s_pp_st[2]++; return 0; }
    const u32 span = r->hi - r->lo + 1u;
    if (!dc_reserve_refs(span)) return 0;
    for (u32 i = 0; i < span; i++) { dc.refs[i].vertex_id = r->lo + i; dc.refs[i].base_index = bbase; }
    dc.n_refs = span; dc.n_source_refs = count; dc.refs_remapped = 1; dc.n_cuts = 0; dc.pre_map = r->map;
    s_pp_st[0]++;
    return 1;
}
/* (prep-ahead) an index-cache entry drawn again after more than 60 frames: kept by PS3_PC_PREP_AHEAD's longer window */
static inline void pp_note_kept(const eng_ic_entry* e)
{
    if (__builtin_expect(e->last_frame + 60u < g.frames, 0) && (e->bref ? np_bref_lastf(e->bref, e->last_frame) : e->last_frame) + 60u < g.frames)
        s_pp_st[4]++;
}

/* (pc/fx) PS3_PC_FXGPU, PCR_OP_FX: the draw being made is a particle emitter's, its vertices and counts are on the GPU */
static struct { int on; u32 handle, start, end; u64 draws, late, shape; } s_fxdraw;
static pc_fx_box s_fxbox[PC_FX_SLOTS];   /* (pc/fx) per slot, of the last packet run: the packet's memory is not ours any more then */
static void fx_fetch(const rsx_vertex_layout_plan* layout);
static void dc_fetch(const rsx_vertex_layout_plan* layout, int allow_remap)
{
    if (__builtin_expect(s_fxdraw.on, 0)) { fx_fetch(layout); return; }
    if (__builtin_expect(gv_on(), 0) && dc.fetch_ok) gv_dry(layout);   /* (gpuvtx) bench only: then as always */
    s_ic_cur = NULL; s_ic_hit = 0; s_ic_ranged = 0; dc.refs_lazy = 0;
    dc.consecutive = 0; dc.plan_stale = 0;
    s_dl_pv = NULL; s_dl_psig = 0; s_icp_n = 0;   /* (rnd1) PS3RECOMP_ENG_DELTA */
    /* PS3RECOMP_ENG_ICACHE: an index-only draw whose rebuilt list is resident
     * and whose vertices the vertex cache holds skips the index work. */
    /* (minimap2) eng_ic_ok: not for a draw whose packets had different base
     * indices (the index cache keys and rebuilds a draw with one) */
    if (dc.n_idx && !dc.n_arr && !dc.inl && dc.fetch_ok && allow_remap && layout->stride &&
        eng_ic_ok() && eng_vc_on() && !g_pcr_mesh_idx) {   /* (m4c) an owned mesh: its indexes are not the guest's */
        rsx_dsp_index_array ia;
        rsx_dsp_get_index_array(&g.rsx, &ia);
        const u32 ia_loc = ia.location ? RSX_LOCATION_MAIN : RSX_LOCATION_LOCAL;
        const u32 base_index = eng_idx_base();
        const int restart_en = rsx_dsp_restart_index_enabled(&g.rsx, ia.is_u32);
        s_ic_cur = eng_ic_probe(&ia, ia_loc, restart_en, rsx_dsp_restart_index(&g.rsx), base_index,
                                &s_ic_cur_content);
        eng_ic_entry* e = s_ic_cur;
        if (e && e->ibuf && e->content == s_ic_cur_content && e->skip_until <= g.frames &&
            dc_reserve_refs(e->span)) {
            /* The references the range remap would have left: span
             * consecutive vertex ids from lo. */
            dc.n_refs = e->span; dc.n_source_refs = e->n_src; dc.refs_remapped = 1; dc.n_cuts = 0;
            dc.layout = *layout;
            dc.consecutive = 1;
            /* (rsx-vtx) PS3RECOMP_ENG_PAIR_MEMO: the vertex entry this index
             * entry drew from last time, when nothing it was found by moved */
            u64 psig = 0; u32 pxgen = 0;
            eng_vc_entry* pv_chk = NULL;   /* (fastdraw) VERIFY: what a later way said */
            /* (pcr) an index entry found by content: the pair memo by content (eng_pair_try_geo) */
            const int gpair = s_icp_geo && eng_pcr_geo_on() && !s_guest_reader;
            if (gpair || eng_pair_on()) {
                if (e->pair.sig[0]) __builtin_prefetch(&s_vc[e->pair.vidx[0]], 0, 3);
                pxgen = __atomic_load_n(&g_gcm_xlate_gen, __ATOMIC_ACQUIRE);
                psig = gpair ? eng_pair_sig_geo(layout, base_index, e, &ia, ia_loc) : eng_pair_sig(layout, base_index, e);
                eng_vc_entry* pv = !psig ? NULL : gpair ? eng_pair_try_geo(e, psig, layout) : eng_pair_try(e, psig, layout);
                /* (fastdraw) PS3RECOMP_ENG_FASTDRAW_VERIFY: a hit from a way past
                 * the first (what one way would have missed) takes the search
                 * below instead, which must find the same entry */
                if (pv && s_pair_way && s_fd_verify) { pv_chk = pv; pv = NULL; s_fd2n.vchk++; }
                if (pv && eng_hs_block() && pv->wbox_ok != eng_hs_want(layout)) pv = NULL;   /* (GitHub #174) no box yet: the search below */
                if (pv) {
                    if (s_pair_way) s_fd2n.wayn++; else s_fd2n.way0++;   /* (fastdraw) */
                    if (eng_pred2_on()) eng_ic_pred_way(e, s_pair_way);   /* (drawfast) */
                    ENG_CACHE_PREDICT(s_vc, s_vc_prev, pv);
                    dc.refs[0].vertex_id = e->lo; dc.refs[0].base_index = base_index;
                    dc.refs_lazy = e->span > 1u; dc.lazy_base = base_index;
                    dc.plan_stale = 1;
                    pv->last_frame = g.frames;
                    dc.vbuf = pv->vbuf; dc.vbuf_hit = 1; dc.n_verts = dc.n_refs; dc.vce = pv;
                    pp_note_kept(e);
                    e->last_frame = g.frames;
                    s_ic_hit = 1; ds_ic_hit++; ds_vc_hit++; ds_pair_hit++;
                    s_dl_pv = pv; s_dl_psig = psig;   /* (rnd1) PS3RECOMP_ENG_DELTA */
                    if (eng_ds_enabled()) { ds.refs += dc.n_source_refs; ds.uniq += dc.n_refs; }
                    return;
                }
                ds_pair_miss++;
                if (!pv_chk) s_fd2n.miss++;   /* (fastdraw) */
            }
            eng_plan_init(layout);
            rsx_vertex_fetch_plan_set_inline(&dc.fetch_plan, &g.rsx, NULL, 0);
            /* PS3RECOMP_ENG_LAZY_REFS=1 (default off: no measured gain): the plan below reads only
             * refs[0] of a consecutive run unless an attribute has a frequency
             * divider; a hit never reads the rest (writing them was ~0.3 ms of
             * the RSX thread a frame in the pier view). */
            static int lazy_on = -1;
            if (lazy_on < 0) { const char* ev = getenv("PS3RECOMP_ENG_LAZY_REFS"); lazy_on = !(ev && ev[0] == '0'); }   /* rsx3: default on */
            /* ... and only while the run does not wrap the 20-bit element index
             * (prepare walks every reference then). */
            int lazy = lazy_on && e->span > 1 &&
                       (u64)rsx_vertex_element_index(e->lo, base_index, 0, 0) + e->span - 1u <= 0x000FFFFFu;
            for (u32 slot = 0; lazy && slot < dc.fetch_plan.layout.count; slot++)
                if (dc.fetch_plan.attr[dc.fetch_plan.layout.attrs[slot]].desc.frequency > 1) lazy = 0;
            const u32 nw = lazy ? 1u : e->span;
            for (u32 i = 0; i < nw; i++) { dc.refs[i].vertex_id = e->lo + i; dc.refs[i].base_index = base_index; }
            dc.refs_lazy = lazy; dc.lazy_base = base_index;
            rsx_vertex_fetch_plan_prepare_ex(&dc.fetch_plan, dc.refs, dc.n_refs, 1);
            u64 vc_content = 0;
            eng_vc_entry* ve = eng_vc_probe(layout, &vc_content);
            if (ve && ve->vbuf && ve->content == vc_content && !g_pcr_skin &&
                ve->n == dc.n_refs && ve->stride == layout->stride && (!eng_hs_block() || ve->wbox_ok == eng_hs_want(layout))) {
                if (pv_chk && ve != pv_chk) fd2_pair_vfail("the search found another vertex-cache entry");   /* (fastdraw) */
                ve->last_frame = g.frames;
                dc.vbuf = ve->vbuf; dc.vbuf_hit = 1; dc.n_verts = dc.n_refs; dc.vce = ve;
                pp_note_kept(e);
                e->last_frame = g.frames;
                if (psig) { if (gpair) eng_pair_note_geo(e, ve, psig); else eng_pair_note(e, ve, psig, pxgen); }
                s_ic_hit = 1; ds_ic_hit++; ds_vc_hit++;
                if (eng_ds_enabled()) { ds.refs += dc.n_source_refs; ds.uniq += dc.n_refs; }
                return;
            }
            /* The vertices changed: the whole way, as if nothing were cached. */
            if (pv_chk) fd2_pair_vfail("the search found the vertices changed");   /* (fastdraw) */
            dc.n_refs = dc.n_source_refs = 0; dc.refs_remapped = 0; dc.refs_lazy = 0;
            dc.consecutive = 0; memset(e->pair.sig, 0, sizeof e->pair.sig);
        }
        if (s_ic_cur) ds_ic_miss++;
    }

    const int dso = eng_ds_enabled();
    u64 t0 = dso ? eng_ds_now() : 0, t1;
    int pre = 0;   /* (prep-ahead) the references and list came from a prepared record */
    for (u32 b = 0; b < dc.n_arr && dc.fetch_ok; b++)
        for (u32 i = 0; i < dc.arr[b].count && dc.fetch_ok; i++)
            if (!dc_push_ref(dc.arr[b].first + i, 0)) dc.fetch_ok = 0;

    if (dc.n_idx && dc.fetch_ok) {
        const u32 base_index = eng_idx_base();   /* (minimap2) the packets', not the register at END */
        rsx_dsp_index_array ia;
        rsx_dsp_get_index_array(&g.rsx, &ia);
        const u32 esz = ia.is_u32 ? 4u : 2u;
        const int restart_en = rsx_dsp_restart_index_enabled(&g.rsx, ia.is_u32);
        const u32 restart_val = rsx_dsp_restart_index(&g.rsx);
        /* The index array's location field is a DMA selector, not the
         * rsx_dsp location enum: 0 selects local memory. */
        const u32 ia_loc = ia.location ? RSX_LOCATION_MAIN : RSX_LOCATION_LOCAL;
        if (dc.n_idx == 1u && !dc.n_arr && !dc.inl && allow_remap && !g_pcr_mesh_idx && !s_guest_reader && pp_on())
            pre = dc_fetch_prepared(&ia, ia_loc, restart_en, restart_val, dc_batch_base(0, base_index));

        for (u32 b = 0; b < dc.n_idx && dc.fetch_ok && !pre; b++) {
            const u32 first = dc.idx[b].first, count = dc.idx[b].count;
            const u32 bbase = dc_batch_base(b, base_index);   /* (minimap2) */
            const u64 start = (u64)ia.offset + (u64)first * esz;
            const u64 bytes = (u64)count * esz;
            const u8* run = NULL;
            if (g_pcr_mesh_idx) {   /* (m4c) the owned mesh's indexes: u16, the draw's batches from 0 */
                if (ia.is_u32 || (u64)first + count > g_pcr_mesh_nidx) { dc.fetch_ok = 0; break; }
                run = g_pcr_mesh_idx + (size_t)first * 2u;
            } else if (count && start <= 0xFFFFFFFFull && bytes <= 0xFFFFFFFFull &&
                start + bytes <= 0x100000000ull)
                run = eng_guest_ptr(NULL, ia_loc, (u32)start, (u32)bytes);
            /* The common case -- the whole run mapped -- in one tight loop
             * per index width: room for every reference reserved up front,
             * no per-index resolver or capacity check. Cuts land at the
             * same reference positions as below. */
            if (run && count) {
                if (!dc_reserve_refs((u64)dc.n_refs + count)) { dc.fetch_ok = 0; break; }
                if (!dc_decode_indices(run, count, ia.is_u32, restart_en, restart_val, bbase))
                    dc.fetch_ok = 0;
                continue;
            }
            for (u32 i = 0; i < count && dc.fetch_ok; i++) {
                const u8* p = run ? run + (size_t)i * esz
                    : eng_guest_ptr(NULL, ia_loc, ia.offset + (first + i) * esz, esz);
                if (!p) { dc.fetch_ok = 0; break; }
                const u32 index = ia.is_u32
                    ? (((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3])
                    : (u32)((p[0] << 8) | p[1]);
                if (restart_en && index == restart_val) {
                    if (!rsx_restart_cut_push(&dc.cuts, &dc.n_cuts, &dc.cap_cuts,
                                              dc.n_refs))
                        dc.fetch_ok = 0;
                    continue;
                }
                if (!dc_push_ref(index, bbase)) dc.fetch_ok = 0;
            }
        }
    }
    if (!dc.fetch_ok) return;

    if (!pre) dc.n_source_refs = dc.n_refs;
    if (dso) { t1 = eng_ds_now(); ds.ns_refs += t1 - t0; t0 = t1; }
    /* Only a topology this engine rebuilds through an index buffer may share
     * repeated references. A line strip or a point list is drawn in the order
     * it arrived, so collapsing duplicates would reorder it. */
    int consecutive = 0;   /* refs = one run of vertex ids (the ranged remap) */
    if (pre) { consecutive = 1; s_ic_ranged = 1; }   /* (prep-ahead) what the ranged remap makes */
    else if (allow_remap && dc.n_refs > 1) {
        u32 unique = dc.n_refs;
        /* Drawstats: how dense each draw's index range is -- the span from its
         * lowest to highest vertex against the unique vertices it uses. A
         * dense range could be fetched whole without deduplicating. */
        u32 span_lo = ~0u, span_hi = 0; int span_same_base = 1;
        if (dso) {
            for (u32 i = 0; i < dc.n_refs; i++) {
                const u32 v = dc.refs[i].vertex_id;
                if (v < span_lo) span_lo = v;
                if (v > span_hi) span_hi = v;
                span_same_base &= dc.refs[i].base_index == dc.refs[0].base_index;
            }
        }
        /* The draw's whole index range first: meshes cover it (see
         * rsx_vertex_remap_build_range), and fetching it in address order
         * skips deduplication, 11.6% of the RSX thread (T-0016).
         * PS3RECOMP_ENG_DEDUP=1 deduplicates always, for an A/B. */
        static int dedup = -1;
        if (dedup < 0) dedup = getenv("PS3RECOMP_ENG_DEDUP") ? 1 : 0;
        u32 ranged = 0;
        if (!dedup && rsx_vertex_remap_build_range(&dc.ref_remap, dc.refs, dc.n_refs, &ranged)) {
            dc.refs_remapped = 1;
            dc.n_refs = ranged;
            consecutive = 1;
            s_ic_ranged = 1;
        } else if (rsx_vertex_remap_build(&dc.ref_remap, dc.refs, dc.n_refs, &unique)) {
            if (dso && span_same_base) {
                const u64 span = (u64)span_hi - span_lo + 1u;
                ds.span_draws++; ds.span_sum += span; ds.span_uniq += unique;
                ds.span_refs += dc.n_source_refs;
                if (span <= (u64)unique + unique / 4u) ds.span_dense++;
            }
            dc.refs_remapped = unique < dc.n_refs;
            dc.n_refs = unique;
        }
    }

    if (dso) { t1 = eng_ds_now(); ds.ns_remap += t1 - t0; t0 = t1; }
    dc.consecutive = consecutive;   /* (rsx-vtx) for the fetch below and the refetch in sink_end */
    dc.layout = *layout;
    eng_plan_init(layout);
    rsx_vertex_fetch_plan_set_inline(&dc.fetch_plan, &g.rsx, dc.inl, dc.inl_bytes);
    rsx_vertex_fetch_plan_prepare_ex(&dc.fetch_plan, dc.refs, dc.n_refs, consecutive);
    if (dso) { t1 = eng_ds_now(); ds.ns_plan += t1 - t0; t0 = t1; }
    eng_vc_entry* ve = NULL;
    u64 vc_content = 0;
    if (consecutive && layout->stride && eng_vc_on() && !(g_pcr_skin_static && eng_mesh_fast())) {   /* (m4f) */
        const u64 v0 = dso ? eng_ds_now() : 0;
        ve = eng_vc_probe(layout, &vc_content);
        if (dso) ds_vc_ns += eng_ds_now() - v0;
        if (ve && ve->vbuf && ve->content == vc_content && !g_pcr_skin &&
            ve->n == dc.n_refs && ve->stride == layout->stride && (!eng_hs_block() || ve->wbox_ok == eng_hs_want(layout))) {
            ve->last_frame = g.frames;
            dc.layout = *layout;
            dc.vbuf = ve->vbuf;
            dc.vbuf_hit = 1;
            dc.vce = ve;   /* (dofov) */
            dc.n_verts = dc.n_refs;
            ds_vc_hit++;
            if (dso) { t1 = eng_ds_now(); ds.ns_fetch += t1 - t0;
                       ds.refs += dc.n_source_refs; ds.uniq += dc.n_refs; }
            return;
        }
        if (ve) ds_vc_miss++;
    }
    /* (pcr) PS3_PC_RENDER bit 32: the GPU converts (eng_raw_try) */
    if ((rsx_pcr_mask() & 32) && consecutive && layout->stride && eng_raw_try(layout, ve, vc_content)) {
        if (ve) eng_vc_after_fetch(ve, vc_content, layout->stride);   /* a changed mesh: drops it, as after a fetch */
        if (dso) { ds.ns_fetch += eng_ds_now() - t0; ds.refs += dc.n_source_refs; ds.uniq += dc.n_refs; }
        return;
    }
    if (!dc_reserve_verts((u64)dc.n_refs * layout->stride)) {
        dc.fetch_ok = 0;
        return;
    }
    /* Attribute by attribute with per-format loops; bit-identical to
     * rsx_vertex_fetch_one per reference (tests/test_vertex_fetch.c).
     * (rsx-vtx) PS3RECOMP_ENG_FETCH_FAST: a consecutive run reads straight
     * down the spans (rsx_vertex_fetch_all_ex). */
    if (!rsx_vertex_fetch_all_ex(&dc.fetch_plan, dc.refs, dc.n_refs,
                                 layout->stride ? dc.verts : NULL, consecutive && eng_fetch_fast_on())) {
        dc.fetch_ok = 0;
        return;
    }
    dc.n_verts = dc.n_refs;
    if (ve) eng_vc_after_fetch(ve, vc_content, layout->stride);
    if (dso) {
        ds.ns_fetch += eng_ds_now() - t0;
        ds.refs += dc.n_source_refs;
        ds.uniq += dc.n_refs;
        ds.slots += (u64)dc.n_refs * layout->count;
        for (u32 slot = 0; slot < layout->count; slot++) {
            const rsx_vertex_fetch_attr* f = &dc.fetch_plan.attr[layout->attrs[slot]];
            const u32 t = f->desc.type < 8 ? f->desc.type : 0, z = f->desc.size <= 4 ? f->desc.size : 0;
            ds.fmt[t][z] += dc.n_refs;
        }
    }
}

/* ---- sink ---------------------------------------------------------------- */

/* PS3RECOMP_ENG_VPLOG=1: print each distinct (viewport y scale sign, y
 * offset, SHADER_WINDOW 0x1D88, color offset 0x0210, surface clip 0x0200)
 * combination the first time a draw uses it -- which way each pass maps
 * NDC +y to rows. */
static void eng_vplog(const rsx_dispatch* r)
{
    static int on = -1;
    if (on < 0) on = getenv("PS3RECOMP_ENG_VPLOG") ? 1 : 0;
    if (!on) return;
    rsx_dsp_viewport vp; rsx_dsp_get_viewport(r, &vp);
    const u32 win = rsx_dsp_reg(r, 0x1D88), coff = rsx_dsp_reg(r, 0x0210), clip = rsx_dsp_reg(r, 0x0200);
    static u32 seen[64][4]; static int n;
    const u32 key[4] = { vp.scale[1] < 0.0f, win, coff, (u32)vp.translate[1] };
    for (int i = 0; i < n; i++) if (!memcmp(seen[i], key, sizeof key)) return;
    if (n >= 64) return;
    memcpy(seen[n++], key, sizeof key);
    fprintf(stderr, "[eng-vp] scale=(%.1f,%.1f) trans=(%.1f,%.1f) vp=%ux%u@%u,%u win=0x%08X color_off=0x%08X clip=0x%08X\n",
            vp.scale[0], vp.scale[1], vp.translate[0], vp.translate[1], vp.w, vp.h, vp.x, vp.y, win, coff, clip);
}

static int s_tc_dg;   /* (track C) PS3_RSX_DIGEST (rsx_tc.h): 0 off; read at engine init */
static int s_tc_stats;   /* (track C) PS3_RSX_STATS (or the check mode): count draws by source */
static void sink_begin(void* user, const rsx_dispatch* r, u32 prim)
{
    (void)user; (void)prim;
    if (__builtin_expect(s_tc_dg != 0, 0)) rsx_tc_pair_reset(0);
    eng_vplog(r);
    dc_reset();
}

/* PS3RECOMP_ENG_BATCH_MERGE (live): a DRAW_ARRAYS / DRAW_INDEX_ARRAY word
 * covers at most 256 vertices, so a big mesh arrives as a run of packets
 * that each continue the last. One that does (first == previous first +
 * count) extends it instead of taking a batch: the reference stream is the
 * same concatenation either way, there are fewer runs to walk, and a mesh
 * of more than ENG_MAX_BATCHES packets is no longer cut short. 0 = one batch
 * per packet. */
static int s_bmerge_on = -1;
static u32 s_batch_lost;   /* packets dropped for want of a batch (logged) */
static void eng_bmerge_set(int id, int v) { (void)id; __atomic_store_n(&s_bmerge_on, v != 0, __ATOMIC_RELAXED); }
static int eng_batch_merge(eng_batch* b, u32 n, u32 first, u32 count)
{
    if (__builtin_expect(s_bmerge_on < 0, 0)) ps3_toggle_watch(PS3T_ENG_BATCH_MERGE, eng_bmerge_set);
    if (!s_bmerge_on || !n) return 0;
    eng_batch* l = &b[n - 1];
    if ((u64)l->first + l->count != first || (u64)l->count + count > 0xFFFFFFFFull) return 0;
    l->count += count;
    return 1;
}
static void eng_batch_lost(void)
{
    s_batch_lost++;
    rsx_lim_event(RSX_LIM_DRAW_BATCHES, 0, "a draw's packet past the per-draw table: dropped");
    static int n = 0;
    if (PS3_LOG_FIRST(n, 8))
        fprintf(stderr, "[rsx engine] draw has more than %u packets: packet dropped (%u so far)\n",
                ENG_MAX_BATCHES, s_batch_lost);
}

static void sink_draw_arrays(void* user, const rsx_dispatch* r, u32 first, u32 count)
{
    (void)user; (void)r;
    if (__builtin_expect(s_tc_dg != 0, 0)) rsx_tc_pair_note(0, 1, first, count);
    dc.n_packets++;
    if (eng_batch_merge(dc.arr, dc.n_arr, first, count)) return;
    if (dc.n_arr >= ENG_MAX_BATCHES) { eng_batch_lost(); return; }
    dc.arr[dc.n_arr].first = first;
    dc.arr[dc.n_arr].count = count;
    dc.arr[dc.n_arr].base = 0u;
    dc.n_arr++;
    if (dc.n_arr > g_rsx_lim[RSX_LIM_DRAW_BATCHES].peak) rsx_lim_use(RSX_LIM_DRAW_BATCHES, dc.n_arr);
}

/* INLINE_ARRAY delivers one finished stream rather than a (first, count)
 * range; queue it as an ordinary consecutive batch and let the fetch plan
 * read the vertices out of it (rsx_vertex_fetch_plan_set_inline). */
static void sink_inline_array(void* user, const rsx_dispatch* r,
                              const u8* data, u32 bytes)
{
    (void)user;
    if (__builtin_expect(s_tc_dg != 0, 0)) rsx_tc_pair_note(0, 3, bytes, 0);
    const u32 stride = rsx_vertex_inline_layout(r, NULL);
    if (!stride || bytes < stride) {
        static int n;
        if (getenv("PS3RECOMP_ENG_DROPLOG") && PS3_LOG_FIRST(n, 6))
            fprintf(stderr, "[rsx engine] inline array dropped: stride=%u bytes=%u\n", stride, bytes);
        return;
    }
    dc.inl = data;
    dc.inl_bytes = bytes;
    dc.n_packets++;
    if (bytes > g_rsx_lim[RSX_LIM_INLINE].peak) rsx_lim_use(RSX_LIM_INLINE, bytes);
    if (dc.n_arr >= ENG_MAX_BATCHES) { eng_batch_lost(); return; }   /* (rsx5) counted like the others */
    dc.arr[dc.n_arr].first = 0;
    dc.arr[dc.n_arr].count = bytes / stride;
    dc.arr[dc.n_arr].base = 0u;
    dc.n_arr++;
}

static void eng_constlog_draw(u32 rt, u32 cw, u32 ch, u32 n, int indexed);

/* (minimap2) Each packet keeps the VERTEX_DATA_BASE_INDEX it was issued with:
 * the hardware applies the register as it stands at each packet, and a title
 * may change it between the packets of one BEGIN/END. inFAMOUS 2's instanced
 * draws (0x0018358C) do: BASE_INDEX = instance * frequency, the template's
 * indices, for every instance, then BASE_INDEX = 0 before END -- read at END,
 * every instance was drawn with base 0 (= instance 0). */
static void sink_draw_index(void* user, const rsx_dispatch* r, u32 first, u32 count)
{
    (void)user;
    if (__builtin_expect(s_tc_dg != 0, 0)) rsx_tc_pair_note(0, 2, first, count);
    dc.n_packets++;
    const u32 base = eng_packet_base(r);
    if (eng_batch_merge(dc.idx, dc_idx_merge_n(base), first, count)) return;
    if (dc.n_idx >= ENG_MAX_BATCHES) { eng_batch_lost(); return; }
    dc_note_base(base);
    dc.idx[dc.n_idx].first = first;
    dc.idx[dc.n_idx].count = count;
    dc.idx[dc.n_idx].base = base;
    dc.n_idx++;
    if (dc.n_idx > g_rsx_lim[RSX_LIM_DRAW_BATCHES].peak) rsx_lim_use(RSX_LIM_DRAW_BATCHES, dc.n_idx);
}

/* Which texture units this draw binds, and from where: a unit naming a
 * registered colour surface samples that live target rather than guest
 * memory (every post-process, shadow and reflection in a PS3 title is a
 * render-to-texture read back through a texture unit), a unit naming a
 * tracked zeta in DEPTH24_D8 samples its snapshot, and everything else is a
 * guest upload (rsx_live_draw.c:5986-6062). */
/* Texture units the current guest fragment program samples: a unit can stay
 * enabled with a stale binding (a shadow pass keeps its own map bound), and a
 * snapshot is only worth taking for one the program reads. */
/* PS3RECOMP_ENG_BIND_UNREAD=1 binds every enabled unit again, read or not (A/B). */
static int eng_bind_unread(void)
{
    static int on = -1;
    if (on < 0) on = getenv("PS3RECOMP_ENG_BIND_UNREAD") ? 1 : 0;
    return on;
}

/* ---- GPU light pass (PS3RECOMP_ENG_GPU_LIGHT=<diffuse off>:<specular off>) ----
 * inFAMOUS 2 lights its frame on the SPUs: the RSX blits the normals target and
 * the depth buffer into two main-memory buffers, an SPU job turns them into
 * diffuse and specular light in place, and the composite samples those two
 * buffers back. Here the blits become GPU copies, the light is computed by the
 * backend's light_pass with the job's own constants (handed over by the port
 * through rsx_draw_engine_gpu_light_data), and the composite's two texture
 * units get its outputs: no write-back flush, no readback, no SPU work. */
static struct {
    int on;                      /* -1 unknown */
    u32 diff_off, spec_off;      /* main-memory offsets of the two buffers */
    u32 n_tex, z_tex, w, h;      /* inputs captured at the blits */
    u32 have;                    /* bit 0 normals, bit 1 depth (this frame) */
    u32 in_seq, out_seq;
    u32 out_diff, out_spec;
    rsx_gpu_light_params params; /* last data from the port */
    int have_params;
    u32 tap_seq, params_tap;     /* (flicker064) light-job taps so far / the one params came from */
    u32 tap_at_in;               /* (flicker064) tap_seq when this frame's blits completed */
} s_gl = { -1 };
static pthread_mutex_t s_gl_lock = PTHREAD_MUTEX_INITIALIZER;
static void eng_fs_light(int d, int ran, int fallback);   /* (flicker064) PS3RECOMP_ENG_FRAMESIG */

static int eng_gpu_light_on(void)
{
    if (s_gl.on < 0) {
        const char* e = getenv("PS3RECOMP_ENG_GPU_LIGHT");
        s_gl.on = 0;
        if (e && *e) {
            char* d; s_gl.diff_off = (u32)strtoul(e, &d, 16);
            if (*d == ':') { s_gl.spec_off = (u32)strtoul(d + 1, 0, 16); s_gl.on = 1; }
        }
        if (s_gl.on) fprintf(stderr, "[rsx engine] GPU light pass: diffuse 0x%08X specular 0x%08X\n",
                             s_gl.diff_off, s_gl.spec_off);
    }
    return s_gl.on && g.be && g.be->light_pass && g.be->color_snapshot && g.be->depth_snapshot;
}

static float eng_half(const u8* p)
{
    const u32 h = ((u32)p[0] << 8) | p[1];
    const u32 s = h >> 15, e = (h >> 10) & 31u, m = h & 1023u;
    float v = e == 0 ? (float)m / 1024.0f / 16384.0f
            : e == 31 ? 65504.0f
            : ldexpf(1.0f + (float)m / 1024.0f, (int)e - 15);
    return s ? -v : v;
}
static float eng_bef(const u8* p)
{
    const u32 w = ((u32)p[0] << 24) | ((u32)p[1] << 16) | ((u32)p[2] << 8) | p[3];
    float f; memcpy(&f, &w, 4); return f;
}

void rsx_draw_engine_gpu_light_data(const void* frame_be, const void* lights_be, u32 count)
{
    const u8* f = (const u8*)frame_be;
    const u8* l = (const u8*)lights_be;
    if (!f || (!l && count)) return;
    rsx_lim_use(RSX_LIM_GPU_LIGHTS, count);
    /* (render spoons 5) PS3_PC_GPU_LIGHT_MAX (default RSX_GPU_LIGHT_MAX = 1020; 512 = before): the pass's size */
    static u32 lmax, lpeak, lcut; static u64 lcalls;
    if (!lmax) {
        const char* e = getenv("PS3_PC_GPU_LIGHT_MAX");
        const long v = (e && *e) ? atol(e) : (long)RSX_GPU_LIGHT_MAX;
        lmax = v < 64 ? 64u : v > (long)RSX_GPU_LIGHT_MAX ? RSX_GPU_LIGHT_MAX : (u32)v;
        fprintf(stderr, "[spoonfix] GPU light list (PS3_PC_GPU_LIGHT_MAX): %u lights a frame (was 512)\n", lmax);
    }
    if (count > lpeak) lpeak = count;
    if (count > lmax) {
        rsx_lim_event(RSX_LIM_GPU_LIGHTS, 0, "more lights than the GPU light pass holds: the rest are not lit");
        count = lmax; lcut++;
    }
    if (!(++lcalls % 3600u))
        fprintf(stderr, "[spoonfix] GPU light list: peak %u lights, %u light lists cut at %u (of %llu)\n", lpeak, lcut, lmax,
                (unsigned long long)lcalls);
    /* (render spoons 5) built in place under the lock: the struct is 64 KB now, too big for an SPU worker's stack */
    pthread_mutex_lock(&s_gl_lock);
    rsx_gpu_light_params* const pp = &s_gl.params;
#define p (*pp)
    memset(&p, 0, sizeof p);
    for (int i = 0; i < 16; i++) p.m[i] = eng_bef(f + 0x10 + i * 4);
    p.scale = eng_bef(f + 0x98);
    u32 n = 0;
    for (u32 i = 0; i < count; i++) {
        const u8* r = l + i * 0x30;
        const u32 type = ((u32)r[0x14] << 24) | ((u32)r[0x15] << 16) | ((u32)r[0x16] << 8) | r[0x17];
        if (type != 1 && type != 2) continue;      /* the job ignores any other type */
        p.light[n].pos[0] = eng_bef(r + 0); p.light[n].pos[1] = eng_bef(r + 4); p.light[n].pos[2] = eng_bef(r + 8);
        p.light[n].type = (float)type;
        p.light[n].col[0] = eng_half(r + 0x0C); p.light[n].col[1] = eng_half(r + 0x0E); p.light[n].col[2] = eng_half(r + 0x10);
        p.light[n].inner  = eng_half(r + 0x20); p.light[n].outer  = eng_half(r + 0x22);
        p.light[n].cone_a = eng_half(r + 0x24); p.light[n].cone_b = eng_half(r + 0x26);
        p.light[n].dir[0] = eng_half(r + 0x28); p.light[n].dir[1] = eng_half(r + 0x2A); p.light[n].dir[2] = eng_half(r + 0x2C);
        p.light[n].near_  = eng_half(r + 0x2E);
        n++;
    }
    p.count = (float)n;
#undef p
    s_gl.have_params = 1;
    s_gl.params_tap = ++s_gl.tap_seq;
    pthread_mutex_unlock(&s_gl_lock);
}

/* At an NV3089 blit: is it one of the light job's inputs? Then take a GPU copy
 * of its source; returns 1 when the guest write-back can be skipped too. */
static int eng_gpu_light_blit(u32 location, u32 offset, u32 pitch, int dst_local, u32 dst_offset)
{
    if (dst_local != 0 || !eng_gpu_light_on()) return 0;
    /* (GitHub #117) The two buffers live in the game's own heap, and its layout moves with the resident
     * language data: with Japanese / Korean / Chinese text they sat 0x38000 lower (06FC8B80 / 0734CB80 instead
     * of the launcher's 07000B80 / 07384B80), the copies were never recognised, the light pass never ran while
     * the SPU light job's pixel work was already removed: the composite read the raw normals / depth copies as
     * light (rainbow metal, a dark world) and both copies took the slow write-back (254 -> 32 fps).
     * Each frame the full-screen depth copy fills the specular buffer and the full-screen normals copy the
     * diffuse buffer exactly one screen below it: follow that PAIR (a copy whose source is a full-screen RGBA8
     * target, and in the same or the previous frame a copy from a full-screen depth buffer to one screen above
     * it). The normals target can share its address with a depth buffer, so a depth-looking copy alone is not
     * enough (it moved the buffers onto the normals copy). A new pair is taken when it is seen in two frames
     * running. Copies to the current places are not looked at. PS3RECOMP_ENG_GPU_LIGHT_FIXED=1: the configured
     * offsets only. */
    if (dst_offset != s_gl.spec_off && dst_offset != s_gl.diff_off) {
        static int fixed = -1;
        static u32 cand = ~0u, cand_frame, zf[2] = { ~0u, ~0u }, zd[2][4], zn[2];
        if (fixed < 0) { const char* e = getenv("PS3RECOMP_ENG_GPU_LIGHT_FIXED"); fixed = e && e[0] == '1'; }
        if (!fixed) {
            const u32 fs = g.frames & 1u;
            if (zf[fs] != g.frames) { zf[fs] = g.frames; zn[fs] = 0; }
            for (u32 i = 0; i < g.n_zdepths; i++) {          /* a full-screen depth copy (row 0, column 0): note it */
                const eng_zdepth* z = &g.zdepths[i];
                if (!z->handle || z->location != location || offset != z->offset) continue;
                const u32 row = pitch ? pitch : z->w * 4u;
                if (z->w >= 640 && row == z->w * 4u && zn[fs] < 4u) zd[fs][zn[fs]++] = dst_offset;
                break;
            }
            for (u32 i = 0; i < g.n_surfaces; i++) {         /* a full-screen RGBA8 copy: its depth partner above? */
                const eng_surface* sf = &g.surfaces[i];
                if (!sf->handle || sf->location != location || sf->fmt != RSX_BE_FMT_R8G8B8A8 || offset != sf->offset) continue;
                const u32 row = pitch ? pitch : sf->w * 4u;
                if (sf->w < 640 || row != sf->w * 4u) continue;
                const u32 spec = dst_offset + sf->h * row;
                int seen = 0;
                for (u32 k = 0; k < zn[fs]; k++) seen |= zd[fs][k] == spec;
                if (zf[fs ^ 1u] == g.frames - 1u) for (u32 k = 0; k < zn[fs ^ 1u]; k++) seen |= zd[fs ^ 1u][k] == spec;
                if (!seen) continue;
                if (cand != dst_offset || g.frames == cand_frame || g.frames - cand_frame > 2u) {
                    cand = dst_offset; cand_frame = g.frames; break;                         /* first sighting */
                }
                static u32 said;
                if (said++ < 8u)
                    fprintf(stderr, "[rsx engine] GPU light buffers moved (GitHub #117): diffuse 0x%08X specular 0x%08X (were 0x%08X 0x%08X)\n",
                            dst_offset, spec, s_gl.diff_off, s_gl.spec_off);
                s_gl.diff_off = dst_offset;
                s_gl.spec_off = spec;
                s_gl.have = 0;
                cand = ~0u;
                break;
            }
        }
    }
    const int is_n = dst_offset >= s_gl.diff_off && dst_offset < s_gl.diff_off + pitch;
    const int is_z = dst_offset >= s_gl.spec_off && dst_offset < s_gl.spec_off + pitch;
    if (!is_n && !is_z) return 0;
    if (is_n && dst_offset == s_gl.diff_off) {
        u32 best = ENG_INVALID;
        for (u32 i = 0; i < g.n_surfaces; i++) {
            const eng_surface* sf = &g.surfaces[i];
            if (!sf->handle || sf->location != location || sf->fmt != RSX_BE_FMT_R8G8B8A8) continue;
            const u32 row = pitch ? pitch : sf->w * 4u;
            if (offset < sf->offset || offset >= sf->offset + row) continue;
            /* Issue #38 (black world / "black fog" until a restart): the newest
             * target at this address is not always the normals. A smaller one
             * the game also draws there (512x288 seen, 2026-11-22) won the stamp
             * race; the light pass then ran on its pixels at its size, lit next
             * to nothing, and everything out of direct sun went black. The light
             * job's buffers hold a whole screen: take the largest target, the
             * newest among equals. PS3RECOMP_ENG_GPU_LIGHT_NEWEST=1: the old rule. */
            static int newest = -1;
            if (newest < 0) newest = getenv("PS3RECOMP_ENG_GPU_LIGHT_NEWEST") ? 1 : 0;
            if (best == ENG_INVALID) { best = i; continue; }
            const eng_surface* bs = &g.surfaces[best];
            const u64 a = (u64)sf->w * sf->h, ba = (u64)bs->w * bs->h;
            if (newest ? sf->stamp > bs->stamp : (a > ba || (a == ba && sf->stamp > bs->stamp))) best = i;
        }
        if (best == ENG_INVALID) return 0;
        const u32 snap = pcd_be()->color_snapshot(g.be->user, g.surfaces[best].handle);
        if (!snap) return 0;
        s_gl.n_tex = snap; s_gl.w = g.surfaces[best].w; s_gl.h = g.surfaces[best].h;
        s_gl.have |= 1u;
    }
    if (is_z && dst_offset == s_gl.spec_off) {
        for (u32 i = 0; i < g.n_zdepths; i++) {
            eng_zdepth* z = &g.zdepths[i];
            if (!z->handle || z->location != location) continue;
            const u32 row = pitch ? pitch : z->w * 4u;
            if (offset < z->offset || offset >= z->offset + row) continue;
            const u32 snap = pcd_be()->depth_snapshot(g.be->user, z->handle, z->w, z->h);
            if (!snap) return 0;
            if (s_gl.z_tex && g.be->texture_release) pcd_be()->texture_release(g.be->user, s_gl.z_tex);
            s_gl.z_tex = snap;
            s_gl.have |= 2u;
            break;
        }
    }
    if (s_gl.have == 3u) {
        s_gl.have = 0; s_gl.in_seq++;
        pthread_mutex_lock(&s_gl_lock); s_gl.tap_at_in = s_gl.tap_seq; pthread_mutex_unlock(&s_gl_lock);
    }
    /* The copies are read by more than the light job (the SSAO job reads all
     * 720 depth rows, and runs with the light pass on hung after melee hits
     * when the normals copy was left stale), so both are still written back;
     * PS3RECOMP_ENG_GPU_LIGHT_NOWB=1 skips the normals one (A/B). */
    /* With the SSAO on the GPU too (PS3RECOMP_ENG_GPU_SSAO), no SPU job reads
     * either copy any more, so neither needs the flush and the readback. */
    { static int nowb = -1, ssao = -1;
      if (nowb < 0) nowb = getenv("PS3RECOMP_ENG_GPU_LIGHT_NOWB") ? 1 : 0;
      if (ssao < 0) { const char* e = getenv("PS3RECOMP_ENG_GPU_SSAO"); ssao = (e && *e) ? 1 : 0; }
      return ssao || (nowb && is_n); }
}

/* At an NV3089 blit: may the guest-memory copy itself be skipped? With both GPU
 * passes on, eng_gpu_light_blit already skips the write-back of the source
 * target, so the blit would copy the same stale VRAM bytes into the light job's
 * two buffers every frame -- 2 x 3.6 MB of memmove on the RSX thread (~9% of it
 * in the docks walk, 2026-11-08 ETW profile) -- for buffers that no SPU job
 * reads any more and whose texture units the engine binds to the GPU outputs.
 * PS3RECOMP_ENG_GPU_LIGHT_SKIPCOPY=0 keeps the copy. */
/* set by rsx_draw_engine_write_back_to: its last call skipped the write-back for a light input */
static int s_gl_wb_skipped;
int rsx_draw_engine_gpu_light_dst_dead(int dst_local, u32 dst_offset, u32 pitch)
{
    static int on = -1, ssao = -1;
    if (on < 0) { const char* e = getenv("PS3RECOMP_ENG_GPU_LIGHT_SKIPCOPY"); on = e ? atoi(e) : 1; }
    if (ssao < 0) { const char* e = getenv("PS3RECOMP_ENG_GPU_SSAO"); ssao = (e && *e) ? 1 : 0; }
    if (!on || !ssao || !s_gl_wb_skipped || dst_local != 0 || !g.ready || !eng_gpu_light_on()) return 0;
    return (dst_offset >= s_gl.diff_off && dst_offset < s_gl.diff_off + pitch) ||
           (dst_offset >= s_gl.spec_off && dst_offset < s_gl.spec_off + pitch);
}

/* ---- GPU SSAO (PS3RECOMP_ENG_GPU_SSAO=<local offset of the AO texture>) ----
 * Same idea for the title's SSAO job: the port hands over the constants of its
 * passes, the backend runs them from the light path's depth and normals
 * copies, and the texture unit that samples the AO buffer gets the result. */
static struct {
    int on;
    u32 off;
    u8 consts[512]; u32 bytes, fw, fh, hw, hh;
    int have;
    u32 out, out_seq;
    int hd_on;          /* (ripples) PS3RECOMP_ENG_GPU_SSAO_HD; -1 not read yet */
    u32 hd, hd_seq;     /* the backend's half depth and the run it was asked after */
} s_gs = { -1, .hd_on = -1 };

void rsx_draw_engine_gpu_ssao_data(const void* consts, u32 bytes, u32 full_w, u32 full_h,
                                   u32 half_w, u32 half_h)
{
    if (!consts || !bytes || bytes > sizeof s_gs.consts) return;
    pthread_mutex_lock(&s_gl_lock);
    memcpy(s_gs.consts, consts, bytes);
    s_gs.bytes = bytes; s_gs.fw = full_w; s_gs.fh = full_h; s_gs.hw = half_w; s_gs.hh = half_h;
    s_gs.have = 1;
    pthread_mutex_unlock(&s_gl_lock);
}

static int eng_gpu_ssao_on(void)
{
    if (s_gs.on < 0) {
        const char* e = getenv("PS3RECOMP_ENG_GPU_SSAO");
        s_gs.on = (e && *e) ? 1 : 0;
        if (s_gs.on) { s_gs.off = (u32)strtoul(e, 0, 16);
                       fprintf(stderr, "[rsx engine] GPU SSAO: AO texture at local 0x%08X\n", s_gs.off); }
    }
    return s_gs.on;
}

/* The passes for this sequence of light inputs, run once per sequence (by
 * whichever reader comes first). 1 when s_gs.out is this sequence's. */
static int eng_gpu_ssao_run(void)
{
    if (!eng_gpu_light_on() || !g.be->ssao_pass || !s_gl.in_seq || !s_gl.n_tex || !s_gl.z_tex) return 0;
    if (s_gs.out_seq != s_gl.in_seq) {
        u8 c[512]; u32 bytes, fw, fh, hw, hh;
        pthread_mutex_lock(&s_gl_lock);
        const int have = s_gs.have;
        memcpy(c, s_gs.consts, sizeof c); bytes = s_gs.bytes;
        fw = s_gs.fw; fh = s_gs.fh; hw = s_gs.hw; hh = s_gs.hh;
        pthread_mutex_unlock(&s_gl_lock);
        if (!have) return 0;
        const u32 out = pcd_be()->ssao_pass(g.be->user, s_gl.z_tex, s_gl.n_tex, c, bytes, fw, fh, hw, hh);
        if (!out) return 0;
        s_gs.out = out; s_gs.out_seq = s_gl.in_seq;
    }
    return 1;
}

static u32 eng_gpu_ssao_texture(const rsx_dsp_texture* t)
{
    if (!eng_gpu_ssao_on() || t->location != RSX_LOCATION_LOCAL || t->offset != s_gs.off) return 0;
    return eng_gpu_ssao_run() ? s_gs.out : 0;
}

/* (ripples, GitHub #18 "missing water ripples") The SSAO job's first pass
 * leaves a half-res linear depth in main memory (f32, half_w x half_h, label
 * 136: notes/ssao, ssao_gpu.h pass E), and the title samples that buffer
 * outside the SSAO too: the water-ripple particles (FX_PARTICLE_WATER_RIPPLE,
 * FP 28d0265d451f8cc9, drawn with FUNC_ADD_SIGNED into the 320x180 offset
 * map the water reads) compare it with their own depth and KIL where the
 * scene is nearer. With the SSAO on the GPU the job does no tile work, so the
 * buffer kept what it held at boot (0 under most of the screen): every ripple
 * fragment was killed and a bolt into the water left no rings. The backend's
 * passes make the same depth (ssao_half_depth); a unit that samples the
 * job's buffer -- main memory, X32_FLOAT, the passes' half size and pitch --
 * gets that instead. PS3RECOMP_ENG_GPU_SSAO_HD=0: the guest buffer (old). */
static int eng_gpu_ssao_hd_match(const rsx_dsp_texture* t)
{
    if (t->location != RSX_LOCATION_MAIN || (t->format & RSX_TEX_FMT_BASE_MASK) != RSX_TEX_FMT_X32_FLOAT) return 0;
    if (!eng_gpu_ssao_on()) return 0;
    if (s_gs.hd_on < 0) {
        const char* e = getenv("PS3RECOMP_ENG_GPU_SSAO_HD");
        s_gs.hd_on = e ? atoi(e) != 0 : 1;
    }
    if (!s_gs.hd_on || !g.be->ssao_half_depth) return 0;
    const u32 hw = __atomic_load_n(&s_gs.hw, __ATOMIC_RELAXED), hh = __atomic_load_n(&s_gs.hh, __ATOMIC_RELAXED);
    return hw && t->width == hw && t->height == hh && (!t->pitch || t->pitch == hw * 4u);
}
static u32 eng_gpu_ssao_half_depth(const rsx_dsp_texture* t)
{
    if (!eng_gpu_ssao_hd_match(t) || !eng_gpu_ssao_run()) return 0;
    if (s_gs.hd_seq != s_gs.out_seq || !s_gs.hd) {
        s_gs.hd = pcd_be()->ssao_half_depth(g.be->user);
        s_gs.hd_seq = s_gs.out_seq;
    }
    if (s_gs.hd) {   /* once per (program, address): which effects read it */
        static u64 seen[8]; static u32 ns;
        const u64 key = eng_current_fp_structural() ^ t->offset;
        u32 k = 0; while (k < ns && seen[k] != key) k++;
        if (k == ns && ns < 8) { seen[ns++] = key;
            fprintf(stderr, "[rsx engine] GPU SSAO: the half depth at main 0x%08X (%ux%u, fp %016llx) reads the GPU passes' (h%u)\n",
                    t->offset, t->width, t->height, (unsigned long long)eng_current_fp_structural(), s_gs.hd); }
    }
    return s_gs.hd;
}

/* (2026-11-29 flight G2) PS3RECOMP_LIGHT_STATS=N: every Nth light pass, one [light-stats] line about the list the
 * GPU light pass gets: count, spots, the reach (outer) and the distance from the camera (positions are
 * camera-relative), how many lights hold the camera inside their reach, and a rough "lights per pixel" (each light's
 * reach sphere projected at a 60-degree view, capped at the whole screen). Diagnostic only. */
static void eng_light_stats(const rsx_gpu_light_params* p)
{
    static int every = -1; static unsigned long long calls;
    if (every < 0) { const char* e = getenv("PS3RECOMP_LIGHT_STATS"); every = e && *e ? atoi(e) : 0; }
    if (every <= 0 || (++calls % (unsigned long long)every) != 0) return;
    int n = (int)p->count; if (n > RSX_GPU_LIGHT_MAX) n = RSX_GPU_LIGHT_MAX;
    float ro[RSX_GPU_LIGHT_MAX], di[RSX_GPU_LIGHT_MAX];
    int spots = 0, inside = 0, noreach = 0; double cover = 0.0, cover_pt = 0.0;
    const double t = 0.57735;   /* tan(30 deg) */
    for (int k = 0; k < n; k++) {
        const float* q = p->light[k].pos;
        const float d = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]);
        const float r = p->light[k].outer;
        ro[k] = r; di[k] = d;
        if (p->light[k].type > 1.5f) spots++;
        if (!(r > p->light[k].inner)) noreach++;
        double c;
        if (d <= r) { inside++; c = 1.0; }
        else { const double a = (double)r / (double)d / t; c = a * a * 0.25 * 3.14159; if (c > 1.0) c = 1.0; }
        cover += c; if (p->light[k].type < 1.5f) cover_pt += c;
    }
    for (int i = 1; i < n; i++) { float a = ro[i], b = di[i]; int j = i - 1;   /* sort by reach, carry distance */
        while (j >= 0 && ro[j] > a) { ro[j + 1] = ro[j]; di[j + 1] = di[j]; j--; } ro[j + 1] = a; di[j + 1] = b; }
    if (n <= 0) { fprintf(stderr, "[light-stats] pass %llu: 0 lights\n", calls); return; }
    fprintf(stderr, "[light-stats] pass %llu: %d lights (%d spot), reach min %.1f p50 %.1f p90 %.1f max %.1f; "
            "camera inside %d; no-reach (outer<=inner) %d; est. lights/pixel %.1f (points %.1f); "
            "largest 3: r %.1f d %.1f | r %.1f d %.1f | r %.1f d %.1f\n",
            calls, n, spots, ro[0], ro[n / 2], ro[(n * 9) / 10], ro[n - 1], inside, noreach, cover, cover_pt,
            ro[n - 1], di[n - 1], n > 1 ? ro[n - 2] : 0.f, n > 1 ? di[n - 2] : 0.f, n > 2 ? ro[n - 3] : 0.f, n > 2 ? di[n - 3] : 0.f);
}

/* The texture a composite unit gets instead of the guest buffer, or 0. */
static void (*g_pc_gfx_lights)(rsx_gpu_light_params* p);      /* (guns) set by rsx_guns_fx.inc */
static u32 eng_gpu_light_texture(const rsx_dsp_texture* t)
{
    if (t->location != RSX_LOCATION_MAIN || !eng_gpu_light_on()) return 0;
    const int want_spec = t->offset == s_gl.spec_off;
    if (t->offset != s_gl.diff_off && !want_spec) return 0;
    if (!s_gl.in_seq || !s_gl.n_tex || !s_gl.z_tex) { eng_fs_light(0, 0, 1); return 0; }
    if (s_gl.out_seq != s_gl.in_seq) {
        static rsx_gpu_light_params p;   /* (render spoons 5) 64 KB: not on the stack (the draw thread only) */
        pthread_mutex_lock(&s_gl_lock);
        const int have = s_gl.have_params;
        p = s_gl.params;
        const int d = (int)(s_gl.params_tap - s_gl.tap_at_in);   /* 1: the light job of THIS frame's blits */
        pthread_mutex_unlock(&s_gl_lock);
        if (!have) { eng_fs_light(0, 0, 1); return 0; }
        p.width = (float)s_gl.w; p.height = (float)s_gl.h;
        eng_light_stats(&p);
        static int z = -1; { if (z < 0) { const char* e = getenv("PS3RECOMP_LIGHT_ZERO"); z = e ? atoi(e) : 0; }
          if (z) p.count = 0.0f; }   /* (2026-11-29 G2 diagnostic) the pass with no lights: its fixed cost */
        if (__builtin_expect(g_pc_gfx_lights != 0, 0)) g_pc_gfx_lights(&p);   /* (guns) rsx_guns_fx.inc: its few behind the game's */
        if (z == 2) p.count = 0.0f;                   /* (not even ours) */
        u32 spec = 0;
        const u32 diff = pcd_be()->light_pass(g.be->user, s_gl.n_tex, s_gl.z_tex, s_gl.w, s_gl.h,
                                          &p, (u32)sizeof p, &spec);
        if (!diff || !spec) { eng_fs_light(d, 0, 1); return 0; }
        s_gl.out_diff = diff; s_gl.out_spec = spec; s_gl.out_seq = s_gl.in_seq;
        eng_fs_light(d, 1, 0);
    }
    const u32 tex = want_spec ? s_gl.out_spec : s_gl.out_diff;
    const u32 view = g.be->surface_view ? g.be->surface_view(g.be->user, tex, t->remap & 0xFFFFu, t->format) : 0;
    return view ? view : tex;
}

static u32 eng_fp_tex_mask(void)
{
    const eng_fp_memo* fp = NULL;
    if (!eng_guest_programs(NULL, &fp)) return 0xFFFFu;
    return fp->tex_mask;
}

/* PS3RECOMP_ENG_FBFETCH: is unit u (sampling the draw's own target
 * target_slots[k] == own_slot) one the pipeline may read from attachment k?
 * Records it in s_fbf and returns 1 (the unit stays unbound for now). */
/* (track C) PS3_RSX_FBF1X: framebuffer fetch at render scale 1.0 too, when the switch is
 * unset on any GPU but AMD (vendor 0x1002) once the vendor is known. Measured at the dock
 * (720p, 2026-11-16): 63 -> 23 passes a frame, GPU 7.1 -> 4.1 ms, pictures unchanged. */
static int eng_fbf_1x(void)
{
    static int v = -2;
    if (__builtin_expect(v == -2, 0)) {
        const int sw = rsx_tc(TC_FBF1X);
        /* [next] MSAA (PS3RECOMP_MSAA=2|4|8) draws a pass that reads its targets as input
         * attachments 1x (vk_msaa.inc MSW_FBF_IN): at 1.0 the merged FBF passes would take most of
         * the scene out of MSAA. Unset with MSAA on: off (an explicit PS3_RSX_FBF1X=1 still wins).
         * (2026-12-31) Not where those passes are multisampled themselves (g_rsx_fbf_ms). */
        const char* ms = getenv("PS3RECOMP_MSAA");
        const int ms_on = ms && *ms && strcmp(ms, "off") && strcmp(ms, "0") && atol(ms) >= 2 && !g_rsx_fbf_ms;
        if (sw >= 0) v = sw;
        else if (ms_on) {
            v = 0;
            fprintf(stderr, "[rsx engine] framebuffer fetch at render scale 1.0 off: MSAA is on (PS3RECOMP_MSAA=%s; PS3_RSX_FBF1X=1 forces it)\n", ms);
        } else {
            const u32 vendor = rsx_fp_host_vendor();
            if (!vendor) return 0;   /* not known yet: as before, ask again later */
            v = vendor != 0x1002u;
        }
        fprintf(stderr, "[rsx engine] framebuffer fetch at render scale 1.0: %s (PS3_RSX_FBF1X)\n", v ? "on" : "off");
    }
    return v;
}
static int eng_fbf_candidate(u32 u, const rsx_dsp_texture* t, const u32* target_slots,
                             u32 n_targets, u32 own_slot)
{
    int mode = __atomic_load_n(&s_fbf_mode, __ATOMIC_RELAXED);   /* (lowend) watched from eng_fbf_init */
    /* Unset: on when the targets are scaled on either axis (PS3_RES_SCALE,
     * PS3_ASPECT) -- rsx_fp_wpos_scale() is 1 only when both axes are. */
    if (mode < 0) mode = rsx_fp_wpos_scale() != 1.0f || eng_fbf_1x();
    if (!mode || !g.be->surface_view || u >= 16 || t->cubemap || t->dimension != 2) return 0;
    u32 k = 0;
    while (k < n_targets && target_slots[k] != own_slot) k++;
    if (k >= n_targets || k > 3) return 0;
    s_fbf.cand |= 1u << u;
    s_fbf.att[u] = (u8)k;
    if (g_rsx_fbf_ms && g_rsx_fbf_ms_target) {   /* [aa] read in the multisampled targets, if all of them are */
        u32 j = 0;
        while (j < n_targets && g_rsx_fbf_ms_target(g.surfaces[target_slots[j]].handle)) j++;
        if (j < n_targets) s_fbf.att[u] |= RSX_FBF_1X;
    }
    rsx_texture_component_remap(t->remap & 0xFFFFu, t->format & 0x9Fu, s_fbf.sel[u]);
    s_fbf.slot[u] = own_slot; s_fbf.remap[u] = t->remap & 0xFFFFu; s_fbf.fmt[u] = t->format;
    return 1;
}

/* After eng_pipeline_get: the candidates the program did not let read the
 * attachment get the copy, as before. */
static void eng_fbf_fallback(u32 textures[RSX_BE_MAX_TEXTURES])
{
    const u32 left = s_fbf.cand & ~s_fbf.applied;
    if (!left) return;
    for (u32 u = 0; u < 16; u++) {
        if (!((left >> u) & 1u)) continue;
        const u32 snap = pcd_be()->color_snapshot(g.be->user, g.surfaces[s_fbf.slot[u]].handle);
        if (!snap) continue;
        const u32 view = g.be->surface_view(g.be->user, snap, s_fbf.remap[u], s_fbf.fmt[u]);
        textures[u] = view ? view : snap;
    }
}

/* (M3) the notes still hold: each unit's depth slot is still newest at its address and still has its snapshot (the
 * same handle -- a depth write since remakes it) and view. 0 = no (the draw goes the engine's way). */
static int eng_zsnap_check(const eng_zsnap_notes* zn)
{
    for (u32 j = 0; j < zn->n; j++) {
        const rsx_dsp_texture* t = &zn->t[j];
        const u32 i = zn->slot[j];
        if (i >= g.n_zdepths) return 0;
        const eng_zdepth* z = &g.zdepths[i];
        if (!z->handle || !z->had_write || z->location != t->location || z->offset != t->offset) return 0;
        for (u32 e = 0; e < i; e++)   /* the texture stage takes the FIRST written depth buffer at the address */
            if (g.zdepths[e].handle && g.zdepths[e].had_write && g.zdepths[e].location == t->location &&
                g.zdepths[e].offset == t->offset) return 0;
        for (u32 k = 0; k < g.n_surfaces; k++)
            if (g.surfaces[k].handle && g.surfaces[k].location == t->location &&
                g.surfaces[k].offset == t->offset && g.surfaces[k].stamp > z->stamp) return 0;
        const u32 snap = eng_zdepth_snapshot_rgba8_sized(i, t->width, t->height);
        if (!snap) return 0;
        const u32 view = g.be->surface_view ? g.be->surface_view(g.be->user, snap, t->remap & 0xFFFFu, t->format) : 0;
        if ((view ? view : snap) != zn->handle[j]) return 0;
    }
    return 1;
}

/* (M3) the current draw's depth bounds, saturated into 0..1 as the hardware does (NaN reads as 0): the Vulkan
 * backend calls it at each draw whose pipeline has the test (the registers are the draw being recorded's) */
void rsx_draw_engine_depth_bounds(float out[2])
{
    float mn, mx;
    { const u32 a = s_dbounds_held ? s_dbounds_of[0] : rsx_dsp_reg(&g.rsx, M_DEPTH_BOUNDS_MIN),
                b = s_dbounds_held ? s_dbounds_of[1] : rsx_dsp_reg(&g.rsx, M_DEPTH_BOUNDS_MAX);
      memcpy(&mn, &a, 4); memcpy(&mx, &b, 4); }
    mn = mn > 0.0f ? (mn < 1.0f ? mn : 1.0f) : 0.0f;
    mx = mx > 0.0f ? (mx < 1.0f ? mx : 1.0f) : 0.0f;
    out[0] = mn; out[1] = mx < mn ? mn : mx;
}

/* The depth-bounds test (NV4097_SET_DEPTH_BOUNDS_TEST_ENABLE 0x0380, MIN
 * 0x0384, MAX 0x0388): a fragment survives only where the depth ALREADY
 * STORED at its pixel lies in [min, max] -- the fragment's own depth plays no
 * part, and the depth test need not be on (RPCS3 binds the zeta for it even
 * then). inFAMOUS 2 bounds its sun-visibility mask, one full-screen triangle
 * per shadow cascade (fp 55295a0f6cc1985b; [0, .987], [.986, .996], [.995, 1]
 * in New Marais), and every light volume and occlusion volume to the depth
 * span of its box. Ignored, those passes reached every pixel their geometry
 * covers: shadow and light shapes far from where they belong.
 *
 * Metal has no usable depth bounds (setDepthTestMinBound:maxBound: is macOS
 * 26+ and traps on Apple M4 GPUs), so the fragment program does the test:
 * the depth buffer's 24-bit copy -- the A8R8G8B8 one the light and occlusion
 * volumes already read, so no extra resolve (an R32F copy cost ~9% of the
 * dusk walk's frame rate) -- goes on a texture unit the program does not sample
 * (rsx_fp_apply_depth_bounds reads it at the pixel and discards), the bounds
 * on the float4 after fp_alpha. A bound of [0, 1] is no bound. Returns the
 * texture mask with that unit added; s_dbz says what eng_pipeline_get and the
 * constants need. PS3RECOMP_ENG_DEPTH_BOUNDS=0 (live) ignores the test, as
 * before. PS3RECOMP_ENG_DBOUNDS_LOG=1: each distinct (fp, min, max), once. */
static u32 eng_depth_bounds_prepare(u32 zslot, const rsx_be_render_state* rs, u32 target, u32 n_verts,
                                    u32 tex_mask, u32 textures[RSX_BE_MAX_TEXTURES],
                                    rsx_be_sampler_desc samplers[RSX_BE_MAX_TEXTURES])
{
    s_dbz.unit = 0;
    if (__builtin_expect(__atomic_load_n(&s_dbounds_on, __ATOMIC_RELAXED) < 0, 0))
        ps3_toggle_watch(PS3T_ENG_DEPTH_BOUNDS, eng_dbounds_set);
    if (g_rsx_dbounds_native) return tex_mask;   /* (M3) the device's own test: the pipeline + the bounds at the draw */
    if (!(rsx_dsp_reg(&g.rsx, M_DEPTH_BOUNDS_ENABLE) & 1u) || zslot == ENG_INVALID ||
        !__atomic_load_n(&s_dbounds_on, __ATOMIC_RELAXED))
        return tex_mask;
    /* (rnd1) PS3RECOMP_ENG_DELTA: from here the answer depends on the depth
     * buffer's state (a copy exists only once it was written since the clear) */
    s_tex_volatile = 1, s_tex_vol_other = 1, s_texvol_site = 7424;
    float mn, mx;
    { const u32 a = rsx_dsp_reg(&g.rsx, M_DEPTH_BOUNDS_MIN), b = rsx_dsp_reg(&g.rsx, M_DEPTH_BOUNDS_MAX);
      memcpy(&mn, &a, 4); memcpy(&mx, &b, 4); }
    /* Saturated into the depth format's range, as the hardware does (RPCS3
     * clamp_depth_bounds_value); NaN reads as 0. */
    mn = mn > 0.0f ? (mn < 1.0f ? mn : 1.0f) : 0.0f;
    mx = mx > 0.0f ? (mx < 1.0f ? mx : 1.0f) : 0.0f;
    if (mn <= 0.0f && mx >= 1.0f) return tex_mask;
    const eng_fp_memo* fpm = NULL;
    if (!eng_guest_programs(NULL, &fpm) || !fpm) return tex_mask;
    { static int lg = -1; if (lg < 0) lg = getenv("PS3RECOMP_ENG_DBOUNDS_LOG") ? 1 : 0;
      if (lg) {
          static u64 seen[512]; static u32 ns;
          u32 a, b; memcpy(&a, &mn, 4); memcpy(&b, &mx, 4);
          const u64 key = fpm->structural ^ ((u64)a << 32) ^ b;
          u32 k = 0; while (k < ns && seen[k] != key) k++;
          if (k == ns && ns < 512) { seen[ns++] = key;
              fprintf(stderr, "[dbounds] frame %u fp %016llx min %.7f max %.7f ztest %u zwrite %u target 0x%08X %ux%u verts %u\n",
                      g.frames, (unsigned long long)fpm->structural, mn, mx, rs->depth_test, rs->depth_write,
                      g.surfaces[target].offset, g.surfaces[target].w, g.surfaces[target].h, n_verts); } } }
    /* A unit the program neither samples nor has declared as a cube or a
     * volume (rsx_fp_apply_depth_bounds reads it as a Texture2D). */
    rsx_dsp_texture tex[RSX_DSP_NUM_TEXTURES];
    for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; ++u) rsx_dsp_get_texture(&g.rsx, u, &tex[u]);
    const u32 busy = fpm->sampled_units | (eng_used_units_on() ? 0u : eng_cube_mask(tex) | eng_volume_mask(tex));
    int unit = -1;
    for (int u = RSX_BE_MAX_TEXTURES - 1; u >= 0 && unit < 0; u--) if (!((busy >> u) & 1u)) unit = u;
    /* The copy of what the passes so far stored; a depth-bounded draw that
     * also writes depth is tested against the depth before it, as one draw
     * on the hardware is. No copy (nothing drawn since the clear): unbounded. */
    const u32 snap = unit >= 0 ? eng_zdepth_snapshot_rgba8(zslot) : 0;
    if (!snap) {
        static u32 said;
        if (said++ < 4) fprintf(stderr, "[rsx engine] depth bounds %.4f..%.4f not applied (fp %016llx: %s)\n",
                                mn, mx, (unsigned long long)fpm->structural, unit < 0 ? "no free texture unit" : "no depth copy");
        return tex_mask;
    }
    textures[unit] = snap;
    memset(&samplers[unit], 0, sizeof samplers[unit]);
    s_dbz.unit = (u32)unit + 1u; s_dbz.mn = mn; s_dbz.mx = mx;
    return tex_mask | (1u << unit);
}

/* ---- cube units (2026-11-14, the New Marais dusk report) -------------------
 * inFAMOUS 2's deferred composite (FP f384f111ad5956ba) takes ALL of its
 * ambient from an 8x8 A8R8G8B8 cube on unit 8 (local 0x0F2EAF00, linear,
 * pitch 32, crossbar 0xAA93 -- bytes the title writes, not a render target),
 * sampled by the normal, times fpc[9].x (1: stencil bit 7, the characters) or
 * fpc[11].x (0.35: the world); unit 9 is the reflection cube. Without it every
 * pixel that neither the sun nor a point light reaches is RGB 0 -- a street in
 * shadow, a facade, Cole's unlit side -- while the lit ones look right.
 *
 * sink_bind_textures tries, before the guest texture, a depth buffer, a colour
 * target, a GPU light or SSAO output at the unit's address. Each of those is a
 * 2D image, and a TextureCube slot given a 2D image gets the backend's 1x1
 * black cube (vk_eng_image_infos). A colour target matches at ANY size, and a
 * target is only forgotten when the 64-slot table is full (a session peaks at
 * ~27), so a target the title once placed at a cube's address would take that
 * cube for the rest of the session.
 *
 * Each (unit, address, kind) found is reported once with PS3RECOMP_ENG_CUBELOG=1;
 * without it, only the first one and only with PS3RECOMP_ENG_CUBE_GUEST=0 (the
 * case that leaves the unit black).
 * PS3RECOMP_ENG_CUBE_GUEST (live, default on since v0.5.5; =0 = the old order):
 * a square cube unit reads the cube in guest memory whatever else is at its
 * address (a 2D image can never serve it). v0.5.4 players saw shadowed streets
 * go black after a long session: the composite's ambient cube took a target.
 * PS3RECOMP_ENG_CUBELOG=1: F9 (the playlog MARK; this takes the key from
 * PS3RECOMP_ENG_HUDLOG_KEY) reports the composite's next draw: per cube unit
 * the registers, what shares its address, the guest bytes per byte lane
 * (min/max/mean: is the title's cube itself black?), the handle bound, and the
 * ambient scales fpc[9]/fpc[11] and sun colour fpc[15] it was handed. */
static int s_cubelog = -1;     /* -1 unread */
static int s_cube_armed;       /* F9 seen: report the composite's next draw */
static int s_cube_rep;         /* this draw reports */
static const char* const k_cube_kind[] = { "nothing", "colour target", "depth buffer", "GPU light output", "GPU SSAO output" };

/* What else sits at a cube's address: 0 nothing, 1 a colour target (the
 * newest), 2 a depth buffer, 3 a GPU light output, 4 the GPU SSAO output. */
static int eng_cube_alias(const rsx_dsp_texture* t, u32* sw, u32* sh, u32* age)
{
    *sw = *sh = *age = 0;
    if (t->location == RSX_LOCATION_MAIN && s_gl.on > 0 && (t->offset == s_gl.diff_off || t->offset == s_gl.spec_off)) return 3;
    if (t->location == RSX_LOCATION_LOCAL && s_gs.on > 0 && t->offset == s_gs.off) return 4;
    for (u32 i = 0; i < g.n_zdepths; i++)
        if (g.zdepths[i].handle && g.zdepths[i].location == t->location && g.zdepths[i].offset == t->offset) {
            *sw = g.zdepths[i].w; *sh = g.zdepths[i].h; *age = s_surf_clock - g.zdepths[i].stamp;
            return 2;
        }
    if (eng_surface_maybe(t->location, t->offset)) {
        int best = -1;
        for (u32 i = 0; i < g.n_surfaces; i++)
            if (g.surfaces[i].handle && g.surfaces[i].location == t->location && g.surfaces[i].offset == t->offset &&
                (best < 0 || g.surfaces[i].stamp > g.surfaces[best].stamp)) best = (int)i;
        if (best >= 0) {
            *sw = g.surfaces[best].w; *sh = g.surfaces[best].h; *age = s_surf_clock - g.surfaces[best].stamp;
            return 1;
        }
    }
    return 0;
}

/* Once a draw, before its units: the env, the toggle, F9. */
static void eng_cube_draw_begin(void)
{
    if (__builtin_expect(s_cubelog < 0, 0)) {
        const char* e = getenv("PS3RECOMP_ENG_CUBE_GUEST");
        __atomic_store_n(&s_cube_guest, !(e && *e == '0'), __ATOMIC_RELAXED);   /* default on */
        ps3_toggle_watch(PS3T_ENG_CUBE_GUEST, eng_cube_guest_set);
        const char* l = getenv("PS3RECOMP_ENG_CUBELOG");
        s_cubelog = l && *l && *l != '0';
        if (s_cubelog) fprintf(stderr, "[cubelog] on: F9 reports the next lighting composite's cube units\n");
    }
    s_cube_rep = 0;
    if (!s_cubelog) return;
    if (__atomic_load_n(&g_rsx_hudlog_key, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&g_rsx_hudlog_key, 0, __ATOMIC_RELAXED);
        s_cube_armed = 1;
        rsx_logf("[cubelog] F9 at frame %u: the next composite draw (fp %016llx) follows\n",
                 g.frames, (unsigned long long)ENG_SHADE_BACKFACE_FP);
    }
    s_cube_rep = s_cube_armed && eng_current_fp_structural() == ENG_SHADE_BACKFACE_FP;
}

/* A cube unit's lookup: reports what shares its address; 1 = bind the guest
 * cube now (PS3RECOMP_ENG_CUBE_GUEST), 0 = the usual lookups. */
static int eng_cube_unit(u32 u, const rsx_dsp_texture* t)
{
    const int square = t->width && t->width == t->height;
    const int guest = square && __atomic_load_n(&s_cube_guest, __ATOMIC_RELAXED) > 0;
    static struct { u32 key, gen, zgen; int kind; } m[RSX_BE_MAX_TEXTURES];
    const u32 key = t->offset ^ (t->location << 31);
    u32 sw = 0, sh = 0, age = 0;
    int kind;
    if (u < RSX_BE_MAX_TEXTURES && !s_cube_rep && m[u].key == key && m[u].gen == s_surf_gen && m[u].zgen == s_dl_zgen) {
        kind = m[u].kind;
    } else {
        kind = eng_cube_alias(t, &sw, &sh, &age);
        if (u < RSX_BE_MAX_TEXTURES) { m[u].key = key; m[u].gen = s_surf_gen; m[u].zgen = s_dl_zgen; m[u].kind = kind; }
        static u64 seen[16]; static u32 ns;
        const u64 sk = ((u64)key << 8) ^ ((u64)u << 3) ^ (u64)kind;
        u32 i = 0; while (i < ns && seen[i] != sk) i++;
        /* quiet by default: every new one with PS3RECOMP_ENG_CUBELOG=1, else
         * one line a session and only when the guest cube is off */
        if (kind && i == ns && ns < 16 && (s_cubelog > 0 || (!guest && ns == 0))) { seen[ns++] = sk;
            fprintf(stderr, "[rsx engine] cube unit %u (%u:0x%08X %ux%u fmt 0x%02X, fp %016llx) shares its address with a %s"
                            " %ux%u (last bound %u target binds ago): %s\n",
                    u, t->location, t->offset, t->width, t->height, t->format,
                    (unsigned long long)eng_current_fp_structural(), k_cube_kind[kind], sw, sh, age,
                    guest ? "PS3RECOMP_ENG_CUBE_GUEST reads the guest cube"
                          : "the unit is given that 2D image and reads a 1x1 black cube (PS3RECOMP_ENG_CUBE_GUEST=0; unset = the guest cube)");
        }
    }
    if (s_cube_rep) {
        const u32 span = eng_texture_span(t->format, t->width, t->height, t->mipmaps, t->pitch, 1);
        const u8* src = span ? eng_guest_ptr(NULL, t->location, t->offset, span) : NULL;
        u32 mn[4] = { 255, 255, 255, 255 }, mx[4] = { 0, 0, 0, 0 }; double sum[4] = { 0, 0, 0, 0 };
        for (u32 i = 0; src && i < span; i++) {
            const u32 v = src[i], l = i & 3u;
            if (v < mn[l]) mn[l] = v;
            if (v > mx[l]) mx[l] = v;
            sum[l] += v;
        }
        const double n = span ? span / 4.0 : 1.0;
        rsx_logf("[cubelog] frame %u unit %u: loc %u off 0x%08X fmt 0x%02X %ux%u mips %u pitch %u remap 0x%08X ctl0 0x%08X;"
                 " at its address: %s %ux%u (%u binds ago); %s\n",
                 g.frames, u, t->location, t->offset, t->format, t->width, t->height, t->mipmaps, t->pitch, t->remap,
                 t->control0, k_cube_kind[kind], sw, sh, age,
                 guest ? "CUBE_GUEST on: guest cube bound" : (kind ? "CUBE_GUEST off: that 2D image is bound" : "guest cube bound"));
        if (src)
            rsx_logf("[cubelog]   guest bytes (%u, byte lanes 0..3 in memory order): min %u %u %u %u  max %u %u %u %u  mean %.1f %.1f %.1f %.1f\n",
                     span, mn[0], mn[1], mn[2], mn[3], mx[0], mx[1], mx[2], mx[3], sum[0] / n, sum[1] / n, sum[2] / n, sum[3] / n);
        else rsx_logf("[cubelog]   guest bytes: not readable (span %u)\n", span);
    }
    return guest;
}

static u32 sink_bind_textures(const u32* target_slots, u32 n_targets,
                              u32 current_zslot,
                              u32 textures[RSX_BE_MAX_TEXTURES],
                              rsx_be_sampler_desc samplers[RSX_BE_MAX_TEXTURES])
{
    u32 mask = 0, plain = 0;
    s_fbf.cand = 0; s_fbf.applied = 0;
    s_tex_volatile = 0;   /* (rnd1) PS3RECOMP_ENG_DELTA: set below by every state-dependent path */
    s_tex_vol_other = 0; s_zsn.n = 0;   /* (M3) */
    eng_cube_draw_begin();   /* PS3RECOMP_ENG_CUBE_GUEST / _CUBELOG */
    /* (dofres) PS3RECOMP_DOF_RES: is this the blend (it names the chain's
     * targets) or a draw into one of them (it names its inputs, and reads
     * them through the prefilter)? Volatile either way: what it binds and
     * which pipeline it takes follow the setting and the list. */
    s_dofpf.mask = 0;
    int dof_blend = 0, dof_into = 0;
    if (__builtin_expect(eng_dofres_on() > 0, 0)) {
        dof_blend = eng_current_fp_structural() == ENG_DOF_BLEND_FP;
        if (n_targets && target_slots[0] != ENG_INVALID) {
            const eng_surface* ts = &g.surfaces[target_slots[0]];
            dof_into = eng_dofc_size(ts->w, ts->h) && eng_dofc_find(ts->location, ts->offset, ts->w, ts->h) >= 0;
        }
        if (dof_blend || dof_into) s_tex_volatile = 1;
    }
    const u32 fp_reads = eng_bind_unread() ? 0xFFFFu : eng_fp_tex_mask();
    const rsx_dsp_texture* units = eng_draw_textures();
    const u64 hud_fp = eng_current_fp_structural();
    const u8 hud_samp = hud_fp == ENG_HUD_FP || hud_fp == ENG_HUD_MAP_FP;
    for (u32 u = 0; u < RSX_BE_MAX_TEXTURES; u++) {
        /* (rsx5) the skip test before the copy of the decoded unit (same
         * test, same code after it): copying all sixteen units' state per
         * draw to look at two fields of each was ~1% of the RSX thread */
        if (!units[u].enabled || !(fp_reads >> u & 1u)) continue;
        rsx_dsp_texture t = units[u];
        /* (post) drawing into the soft layer, the effects depth is the layer's own (not a note: it goes with the route) */
        if (__builtin_expect(s_prt.on, 0) && t.offset == s_prt.fzoff && t.location == s_prt.fzloc) { t.offset = s_prt.zoff; s_tex_vol_other = 1; }
        /* A unit left enabled by an earlier draw but not sampled by this
         * program is skipped (as upstream's sink_bind_textures does): binding
         * it costs a cache check and a hash, and a unit left on the depth
         * buffer a depth resolve. Since each depth write invalidates the
         * resolved copy, inFAMOUS 2's forward materials (FP 3e92fd7ffdfc0f5f,
         * tex0 x constant, depth writes on, a stale unit on the zeta) paid a
         * render-pass break and a full-screen decode per draw: ~1000 a frame,
         * ~45 ms of GPU. */
        if (!t.enabled || !(fp_reads >> u & 1u)) continue;
        mask |= 1u << u;
        eng_decode_sampler(t.filter, t.wrap, t.control0, &samplers[u]);
        samplers[u].guest_only = hud_samp;
        samplers[u].border = eng_border_class(t.format, t.border_color);
        /* Wrap modes that read SET_TEXTURE_BORDER_COLOR (4 BORDER, 5 CLAMP,
         * 7 MIRROR_ONCE_BORDER, 8 MIRROR_ONCE_CLAMP) with a colour the
         * backends cannot express (they sample one of transparent black,
         * opaque black, opaque white): each distinct (program, unit, format,
         * wrap, border) is reported once. PS3RECOMP_ENG_BORDERLOG=0 silences,
         * =2 also reports the expressible ones. */
        { static int on = -1; if (on < 0) { const char* e = getenv("PS3RECOMP_ENG_BORDERLOG"); on = e ? atoi(e) : 1; }
          const u32 ws = t.wrap & 0xFu, wt = (t.wrap >> 8) & 0xFu, wr = (t.wrap >> 16) & 0xFu;
          #define ENG_WRAP_USES_BORDER(w) ((w) == 4u || (w) == 5u || (w) == 7u || (w) == 8u)
          const u32 b = t.border_color, cls = samplers[u].border;
          const int exact = cls == 1 || cls == 2 ||
                            (cls == 0 && (b == 0 || ((t.format & 0x9Fu) >= 0x90u && (t.format & 0x9Fu) <= 0x93u && !(b & 0xFFFFFFu))));
          if (on && (!exact || on >= 2) && (ENG_WRAP_USES_BORDER(ws) || ENG_WRAP_USES_BORDER(wt) ||
                     (t.dimension == 3 && ENG_WRAP_USES_BORDER(wr)))) {
              static u64 seen[64]; static u32 ns;
              const u64 fk = eng_current_fp_structural();
              const u64 key = fk ^ ((u64)u << 59) ^ ((u64)t.format << 48) ^ ((u64)(t.wrap & 0xF0F0Fu) << 20) ^ b;
              u32 k = 0; while (k < ns && seen[k] != key) k++;
              if (k == ns && ns < 64) { seen[ns++] = key;
                  fprintf(stderr, "[rsx engine] border wrap: fp %016llx unit %u fmt 0x%02X %ux%u addr 0x%08X border 0x%08X -> %s\n",
                          (unsigned long long)fk, u, t.format, t.width, t.height, t.wrap, b,
                          cls == 2 ? "opaque white" : cls == 1 ? "opaque black" : cls == 3 ? "edge clamp (INEXACT)" : exact ? "transparent black" : "transparent black (INEXACT)"); } }
          #undef ENG_WRAP_USES_BORDER
        }
        /* PS3RECOMP_ENG_SIGNLOG=1: units bound with SET_TEXTURE_FILTER's
         * signed bits (a,r,g,b at [28..31]) or SET_TEXTURE_ADDRESS's
         * UNSIGNED_REMAP_BIASED (bit 12), once per (unit, format, address). */
        { static int on = -1; if (on < 0) on = getenv("PS3RECOMP_ENG_SIGNLOG") ? 1 : 0;
          if (on && ((t.filter >> 28) || ((t.wrap >> 12) & 1u))) {
              static u64 seen[256]; static u32 ns;
              const u64 key = ((u64)u << 56) ^ ((u64)(t.filter >> 28) << 48) ^ ((u64)((t.wrap >> 12) & 1u) << 44) ^ ((u64)t.format << 32) ^ t.offset;
              u32 k = 0; while (k < ns && seen[k] != key) k++;
              if (k == ns && ns < 256) { seen[ns++] = key;
                  fprintf(stderr, "[sign] unit %u signed=0x%X biased=%u fmt 0x%02X %ux%u loc %u off 0x%08X remap 0x%08X filter 0x%08X addr 0x%08X\n",
                          u, t.filter >> 28, (t.wrap >> 12) & 1u, t.format, t.width, t.height, t.location, t.offset, t.remap, t.filter, t.wrap); } } }

        /* A cube unit reads the guest cube straight away (eng_cube_unit;
         * default since v0.5.5). PS3RECOMP_ENG_CUBE_GUEST=0: the lookups
         * below, as before. */
        if (t.cubemap && eng_cube_unit(u, &t)) {
            textures[u] = eng_texture_slot(t.location, t.offset, t.format, t.width, t.height,
                                           t.mipmaps, t.pitch, 1, t.remap & 0x1FFFFu, 1u);
            if (!textures[u]) s_tex_volatile = 1, s_tex_vol_other = 1, s_texvol_site = 7673;   /* (rnd1) a failed texture may be made at the next bind */
            else { plain |= 1u << u; s_bt_tix[u] = s_slot_tix; }
            continue;
        }
        /* A depth-format texture over a depth buffer reads that depth buffer,
         * even when a colour target is bound at the same address too: a
         * depth-only pass (inFAMOUS 2's sun shadow cascades) leaves a dummy
         * colour target there with its colour mask off. The colour search
         * below took that never-written target first, so the shadow maps read
         * as 0, every compare passed, the sun-visibility mask (display buffer
         * R) came out 1 everywhere, and every surface facing away from the sun
         * got the composite's unclamped sun x N.L -- negative -- on top of its
         * ambient: the black facades and dark Cole at dusk.
         * PS3RECOMP_ENG_DEPTH_TEX_FIRST=0 restores the old order. */
        { static int on = -1; if (on < 0) { const char* e = getenv("PS3RECOMP_ENG_DEPTH_TEX_FIRST"); on = e ? atoi(e) : 1; }
          const u32 zb = t.format & RSX_TEX_FMT_BASE_MASK & ~(u32)RSX_TEX_FMT_UNNORM;
          if (on && zb >= RSX_TEX_FMT_DEPTH24_D8 && zb <= RSX_TEX_FMT_DEPTH24_D8 + 3u) {
              for (u32 i = 0; i < g.n_zdepths; i++)
                  if (g.zdepths[i].handle && g.zdepths[i].location == t.location &&
                      g.zdepths[i].offset == t.offset && current_zslot != i) {
                      s_tex_volatile = 1, s_tex_vol_other = 1, s_texvol_site = 7692;
                      const u32 snap = eng_zdepth_snapshot_sized(i, t.width, t.height);
                      if (snap) textures[u] = snap;
                      eng_shres_check_lookup(&g.zdepths[i], &t, u);   /* [shadow] */
                      break;
                  }
              if (textures[u]) continue;
          } }
        /* The same for a colour-format read (A8R8G8B8 / the 0x9E variant) of a
         * depth buffer that a colour target shares the address with: the
         * memory holds whichever was written last. inFAMOUS 2's menu builds a
         * half-resolution depth (0x0F770000) by depth export with a dummy
         * colour target there (colour mask 0), then its lit particles -- the
         * debris round Cole -- test themselves against those depth bytes by
         * hand. The colour search below took the never-written target, the
         * depth came out 0 and every debris particle discarded itself. A depth
         * buffer written after the colour target was last bound wins.
         * PS3RECOMP_ENG_DEPTH_COLOR_NEWEST=0 restores colour-first. */
        { static int on = -1; if (on < 0) { const char* e = getenv("PS3RECOMP_ENG_DEPTH_COLOR_NEWEST"); on = e ? atoi(e) : 1; }
          const u32 cb = t.format & RSX_TEX_FMT_BASE_MASK & ~(u32)RSX_TEX_FMT_UNNORM;
          if (on && (cb == 0x85u || cb == 0x9Eu)) {
              for (u32 i = 0; i < g.n_zdepths; i++) {
                  const eng_zdepth* z = &g.zdepths[i];
                  /* (rnd1) a depth buffer at this address: had_write and the
                   * stamps move with every draw, so the answer may too */
                  if (z->handle && z->location == t.location && z->offset == t.offset) s_tex_volatile = 1, s_texvol_site = 7717;
                  if (!z->handle || !z->had_write || z->location != t.location || z->offset != t.offset) continue;
                  int newest = 1;
                  for (u32 k = 0; k < g.n_surfaces && newest; k++)
                      if (g.surfaces[k].handle && g.surfaces[k].location == t.location &&
                          g.surfaces[k].offset == t.offset && g.surfaces[k].stamp > z->stamp) newest = 0;
                  if (newest) {
                      const u32 snap = eng_zdepth_snapshot_rgba8_sized(i, t.width, t.height);
                      if (snap) {
                          const u32 view = g.be->surface_view
                              ? g.be->surface_view(g.be->user, snap, t.remap & 0xFFFFu, t.format) : 0;
                          textures[u] = view ? view : snap;
                          if (s_zsnap_on < 0) { const char* e = getenv("PS3_PC_NP_ZSNAP"); s_zsnap_on = !(e && e[0] == '0'); }
                          if (s_zsnap_on && s_zsn.n < 4u) { s_zsn.unit[s_zsn.n] = (u8)u; s_zsn.slot[s_zsn.n] = (u8)i;   /* (M3) */
                              s_zsn.t[s_zsn.n] = t; s_zsn.handle[s_zsn.n] = textures[u]; s_zsn.n++; }
                          else s_tex_vol_other = 1;
                          static u32 seen[16]; static u32 ns;
                          u32 k = 0; while (k < ns && seen[k] != (t.offset ^ u)) k++;
                          if (k == ns && ns < 16) { seen[ns++] = t.offset ^ u;
                              fprintf(stderr, "[rsx engine] unit %u (fmt 0x%02X %ux%u) at loc %u 0x%08X reads the depth buffer"
                                              " written after the colour target there (fp %016llx, depth %ux%u)\n",
                                      u, t.format, t.width, t.height, t.location, t.offset,
                                      (unsigned long long)eng_current_fp_structural(), z->w, z->h); }
                      } else s_tex_vol_other = 1;
                  } else s_tex_vol_other = 1;   /* (M3) the colour target there is newer: not a note */
                  break;
              }
              if (textures[u]) continue;
          } }
        /* Several targets can share an address (one per size/format). Take
         * the one whose size matches the texture, else the newest; never one
         * this draw writes -- reading a target a pass is writing is undefined
         * on every API, and an MRT set writes more than one of them. */
        int sampled = -1, own_hit = 0, own_slot = -1;
        /* eng_surface_maybe: no target at this address at all -> the search
         * below finds nothing (most units sample plain textures). */
        if (eng_surface_maybe(t.location, t.offset))
        for (u32 i = 0; i < g.n_surfaces; i++) {
            if (!g.surfaces[i].handle || g.surfaces[i].location != t.location ||
                g.surfaces[i].offset != t.offset)
                continue;
            int own = 0;
            for (u32 k = 0; k < n_targets; k++) if (target_slots[k] == i) own = 1;
            if (own) {
                own_hit = 1;
                if (g.surfaces[i].w == t.width && g.surfaces[i].h == t.height) own_slot = (int)i;
                continue;
            }
            const int fits = g.surfaces[i].w == t.width && g.surfaces[i].h == t.height;
            if (sampled < 0) { sampled = (int)i; continue; }
            const int best_fits = g.surfaces[sampled].w == t.width && g.surfaces[sampled].h == t.height;
            if (fits > best_fits || (fits == best_fits && g.surfaces[i].stamp > g.surfaces[sampled].stamp))
                sampled = (int)i;
        }
        if (own_hit && sampled >= 0 && !(g.surfaces[sampled].w == t.width && g.surfaces[sampled].h == t.height))
            sampled = -1;   /* only a stale alias of the target being written */
        /* A read-modify-write pass samples the very target it draws into;
         * bind a copy taken just before this draw instead of guest memory,
         * which never sees GPU-rendered pixels. */
        if (sampled < 0 && own_slot >= 0 && g.be->color_snapshot && (eng_fp_tex_mask() >> u & 1u)) {
            s_tex_volatile = 1, s_tex_vol_other = 1, s_texvol_site = 7773;   /* (rnd1) a copy of the target as it is now, or the attachment */
            /* PS3RECOMP_ENG_FBFETCH: read the attachment itself if the
             * program allows (decided with the pipeline; the copy is taken
             * after eng_pipeline_get otherwise -- eng_fbf_fallback). */
            if (eng_fbf_candidate(u, &t, target_slots, n_targets, (u32)own_slot)) continue;
            const u32 snap = pcd_be()->color_snapshot(g.be->user, g.surfaces[own_slot].handle);
            /* PS3RECOMP_ENG_CSNAP_LOG=1: which programs copy their own target
             * (first 400 such binds in world frames), with scissor and mask. */
            { static int on = -1, n; if (on < 0) on = getenv("PS3RECOMP_ENG_CSNAP_LOG") ? 1 : 0;
              if (on && n < 400 && g.guest_draws > 1000) { n++;
                  const u32 sh = rsx_dsp_reg(&g.rsx, M_SCISSOR_HORIZONTAL), sv = rsx_dsp_reg(&g.rsx, M_SCISSOR_VERTICAL);
                  fprintf(stderr, "[csnap] fp %016llx unit %u target 0x%08X %ux%u scissor %u,%u %ux%u cmask 0x%08X\n",
                          (unsigned long long)eng_current_fp_structural(), u, g.surfaces[own_slot].offset,
                          g.surfaces[own_slot].w, g.surfaces[own_slot].h, sh & 0xFFFFu, sv & 0xFFFFu, sh >> 16, sv >> 16,
                          rsx_dsp_reg(&g.rsx, M_COLOR_MASK)); } }
            if (snap) {
                const u32 view = g.be->surface_view
                    ? g.be->surface_view(g.be->user, snap, t.remap & 0xFFFFu, t.format)
                    : 0;
                textures[u] = view ? view : snap;
                continue;
            }
        }
        if (sampled >= 0) {
            if (__builtin_expect((s_po_gone >> sampled & 1u) != 0, 0)) po_gone_read((u32)sampled);   /* (post) */
            u32 src = g.surfaces[sampled].handle;
            s_st_read |= 1ull << sampled;   /* (#194) */
#ifdef ST_STALE_TEST
            src = st_stale_read(src, n_targets && g.surfaces[target_slots[0]].w <= 320u && g.surfaces[target_slots[0]].h <= 180u);
#endif
            if (__builtin_expect(dof_blend | dof_into, 0)) {   /* (dofres) */
                const eng_surface* ss = &g.surfaces[sampled];
                if (eng_dofc_size(ss->w, ss->h) && (dof_into || u == 2u || u == 3u))
                    eng_dofc_add(ss->location, ss->offset, ss->w, ss->h,
                                 dof_into ? "the chain reads it" : u == 2u ? "the blend's first picture" : "the blend's second picture");
                if (dof_into && !ss->keep && !t.cubemap && t.dimension != 3 && t.width && t.height && t.width < 65536u && t.height < 65536u) {
                    s_dofpf.mask |= 1u << u;
                    s_dofpf.gw[u] = (u16)t.width; s_dofpf.gh[u] = (u16)t.height;
                }
            }
            /* (fx12) PS3RECOMP_FX_GLOW=1: a draw into a target kept at the
             * guest's size reads a larger one (the lit picture at the
             * internal resolution, the particles at PS3RECOMP_FX_RES) through
             * a copy averaged down to that target's guest size, taken now:
             * the game's taps then land where they land on a PS3. Volatile
             * either way (the copy follows the target; the mode is live). */
            if (n_targets && g.surfaces[target_slots[0]].keep && !g.surfaces[sampled].keep && g.be->color_reduce) {
                s_tex_volatile = 1, s_tex_vol_other = 1, s_texvol_site = 7805;
                if (__atomic_load_n(&s_glow_mode, __ATOMIC_RELAXED) == 1) {
                    const u32 r = pcd_be()->color_reduce(g.be->user, src, g.surfaces[sampled].w, g.surfaces[sampled].h);
                    if (r) src = r;
                }
            }
            const u32 view = g.be->surface_view
                ? g.be->surface_view(g.be->user, src, t.remap & 0xFFFFu, t.format)
                : 0;
            textures[u] = view ? view : src;
            /* PS3RECOMP_ENG_TEXLOG=1 also names the first 300 render-target
             * reads: which target a unit's address resolved to, and whether
             * the texture's size matched it. */
            { static int on = -1; static int n;
              if (on < 0) on = getenv("PS3RECOMP_ENG_TEXLOG") ? 1 : 0;
              if (on && n < 300) { n++;
                  fprintf(stderr, "[rsx texlog] draw into 0x%08X: unit %u fmt 0x%02X %ux%u remap 0x%04X loc %u off 0x%08X -> surface %ux%u h%u view h%u%s\n",
                          n_targets ? g.surfaces[target_slots[0]].offset : 0u, u, t.format, t.width, t.height,
                          t.remap & 0xFFFFu, t.location, t.offset, g.surfaces[sampled].w, g.surfaces[sampled].h,
                          g.surfaces[sampled].handle, view,
                          (g.surfaces[sampled].w == t.width && g.surfaces[sampled].h == t.height) ? "" : " SIZE MISMATCH"); } }
            continue;
        }
        const u32 base_fmt = t.format & RSX_TEX_FMT_BASE_MASK & ~(u32)RSX_TEX_FMT_UNNORM;
        { static int dbg = -1; if (dbg < 0) dbg = getenv("PS3RECOMP_ENG_ZTEX_LOG") ? 1 : 0;
          if (dbg) for (u32 i = 0; i < g.n_zdepths; i++)
              if (g.zdepths[i].location == t.location && g.zdepths[i].offset == t.offset) {
                  static u32 seen[32]; static u32 ns;
                  const u32 key = (u << 16) ^ t.format ^ (t.remap << 8);
                  u32 k = 0; while (k < ns && seen[k] != key) k++;
                  if (k == ns && ns < 32) { seen[ns++] = key;
                      fprintf(stderr, "[rsx engine] depth-address texture unit=%u fmt=0x%02X base=0x%02X remap=0x%04X %ux%u zcur=%d\n",
                              u, t.format, base_fmt, t.remap & 0xFFFF, t.width, t.height, current_zslot == i); }
              } }
        if (base_fmt == RSX_TEX_FMT_DEPTH24_D8) {
            for (u32 i = 0; i < g.n_zdepths; i++)
                if (g.zdepths[i].location == t.location &&
                    g.zdepths[i].offset == t.offset && current_zslot != i) {
                    s_tex_volatile = 1, s_tex_vol_other = 1, s_texvol_site = 7843;   /* (rnd1) */
                    const u32 snap = eng_zdepth_snapshot_sized(i, t.width, t.height);
                    if (snap) textures[u] = snap;
                    eng_shres_check_lookup(&g.zdepths[i], &t, u);   /* [shadow] */
                    break;
                }
            if (textures[u]) continue;
        }
        /* A colour format over a depth buffer reads the depth bytes (fog,
         * depth-of-field, SSAO); the copy reflects depth before this draw, so
         * the current zeta qualifies too. */
        if (base_fmt == 0x85u || base_fmt == 0x9Eu) {
            for (u32 i = 0; i < g.n_zdepths; i++)
                if (g.zdepths[i].location == t.location && g.zdepths[i].offset == t.offset) {
                    s_tex_volatile = 1, s_tex_vol_other = 1, s_texvol_site = 7857;   /* (rnd1) */
                    const u32 snap = eng_zdepth_snapshot_rgba8_sized(i, t.width, t.height);
                    if (snap) {
                        const u32 view = g.be->surface_view
                            ? g.be->surface_view(g.be->user, snap, t.remap & 0xFFFFu, t.format)
                            : 0;
                        textures[u] = view ? view : snap;
                    }
                    break;
                }
            if (textures[u]) continue;
        }
        /* CONTROL1's high word is the remap override the two-channel 16-bit
         * formats read (rsx_texture_component_remap); it rides along in the
         * cache key like the crossbar itself. */
        if ((textures[u] = eng_gpu_light_texture(&t)) != 0) { s_tex_volatile = 1, s_tex_vol_other = 1, s_texvol_site = 7872; continue; }
        if ((textures[u] = eng_gpu_ssao_texture(&t)) != 0) { s_tex_volatile = 1, s_tex_vol_other = 1, s_texvol_site = 7873; continue; }
        if ((textures[u] = eng_gpu_ssao_half_depth(&t)) != 0) { s_tex_volatile = 1, s_tex_vol_other = 1, s_texvol_site = 7874; continue; }   /* (ripples) */
        textures[u] = eng_texture_slot(t.location, t.offset, t.format,
                                       t.width, t.height, t.mipmaps, t.pitch,
                                       (int)t.cubemap, t.remap & 0x1FFFFu,
                                       (t.dimension == 3 && !t.cubemap) ? t.depth : 1u);
        if (!textures[u]) s_tex_volatile = 1, s_tex_vol_other = 1, s_texvol_site = 7879;   /* (rnd1) a failed texture may be made at the next bind */
        /* (critic) a GPU light / SSAO output address whose pass declined just
         * now (no port params yet, no sequence, a pass that returned 0) got the
         * guest buffer instead; the pass may succeed at the next draw with the
         * same registers, so that binding must not be reused (PS3RECOMP_ENG_DELTA) */
        else if ((t.location == RSX_LOCATION_MAIN && eng_gpu_light_on() &&
                  (t.offset == s_gl.diff_off || t.offset == s_gl.spec_off)) ||
                 (s_gs.on > 0 && t.location == RSX_LOCATION_LOCAL && t.offset == s_gs.off) ||
                 eng_gpu_ssao_hd_match(&t))
            s_tex_volatile = 1, s_tex_vol_other = 1, s_texvol_site = 7888;
        else { plain |= 1u << u; s_bt_tix[u] = s_slot_tix; }   /* (pc_draws_mats.inc) */
        /* PS3_MODS_DUMP: the effects draws' textures (fx_textures.txt). */
        if (__builtin_expect(s_mods.dump_dir[0] != 0, 0) && textures[u] && n_targets &&
            eng_fxres_listed(g.surfaces[target_slots[0]].offset, g.surfaces[target_slots[0]].w,
                             g.surfaces[target_slots[0]].h))
            eng_mods_fx_note(s_slot_hash, t.format, t.width, t.height);
        /* PS3RECOMP_ENG_RES_LOG=1: guest-memory textures of a screen-buffer
         * size (the display's, half, quarter) -- under PS3_RES_SCALE these
         * stay at the guest's resolution while the targets are scaled. Once
         * per (program, unit, address). */
        { static int on = -1; if (on < 0) on = getenv("PS3RECOMP_ENG_RES_LOG") ? 1 : 0;
          if (on && n_targets && t.width && t.height &&
              ((t.width == g.width && t.height == g.height) || (t.width * 2 == g.width && t.height * 2 == g.height) ||
               (t.width * 4 == g.width && t.height * 4 == g.height))) {
              static u64 seen[256]; static u32 ns;
              const u64 fk = eng_current_fp_structural();
              const u64 key = fk ^ ((u64)u << 59) ^ ((u64)t.location << 58) ^ t.offset;
              u32 k = 0; while (k < ns && seen[k] != key) k++;
              if (k == ns && ns < 256) { seen[ns++] = key;
                  fprintf(stderr, "[res-log] fp %016llx unit %u guest texture loc %u off 0x%08X fmt 0x%02X %ux%u filter 0x%08X"
                                  " (draw into 0x%08X %ux%u)\n",
                          (unsigned long long)fk, u, t.location, t.offset, t.format, t.width, t.height, t.filter,
                          g.surfaces[target_slots[0]].offset, g.surfaces[target_slots[0]].w, g.surfaces[target_slots[0]].h); } } }
        /* PS3RECOMP_ENG_TEXLOG_RT=<hex>: guest-memory bindings of draws into
         * colour target A at that offset (first 40). */
        { static long trt = -2; static int n;
          if (trt == -2) { const char* e = getenv("PS3RECOMP_ENG_TEXLOG_RT"); trt = e ? (long)strtoul(e, 0, 16) : -1; }
          if (trt >= 0 && n < 40 && u == 2 && n_targets && g.surfaces[target_slots[0]].offset == (u32)trt) { n++;
              fprintf(stderr, "[rsx texlog] unit %u guest loc %u off 0x%08X fmt 0x%02X %ux%u mips %u pitch %u cube %d remap 0x%04X -> h%u\n",
                      u, t.location, t.offset, t.format, t.width, t.height, t.mipmaps, t.pitch, (int)t.cubemap,
                      t.remap & 0xFFFF, textures[u]); } }
    }
    { static long trt = -2; static int n;
      if (trt == -2) { const char* e = getenv("PS3RECOMP_ENG_TEXLOG_RT"); trt = e ? (long)strtoul(e, 0, 16) : -1; }
      if (trt >= 0 && n < 60 && g.rsx.pair_packets == 0 && n_targets && g.surfaces[target_slots[0]].offset == (u32)trt && (mask & 4u)) {
          rsx_dsp_texture t; rsx_dsp_get_texture(&g.rsx, 2, &t); n++;
          fprintf(stderr, "[rsx texlog2] unit 2 loc %u off 0x%08X fmt 0x%02X %ux%u -> h%u\n",
                  t.location, t.offset, t.format, t.width, t.height, textures[2]); } }
    s_bt_plain = plain == mask && !s_tex_volatile;
    return mask;
}

static u32 sink_bind_vertex_textures(
    u32 vtex_mask, u32 textures[RSX_BE_MAX_VERTEX_TEXTURES],
    rsx_be_sampler_desc samplers[RSX_BE_MAX_VERTEX_TEXTURES])
{
    u32 bound = 0;
    for (u32 u = 0; u < RSX_BE_MAX_VERTEX_TEXTURES; u++) {
        if (!((vtex_mask >> u) & 1u)) continue;
        rsx_dsp_vertex_texture vt;
        rsx_dsp_get_vertex_texture(&g.rsx, u, &vt);
        eng_decode_sampler(vt.filter, vt.wrap, vt.control0, &samplers[u]);
        samplers[u].border = eng_border_class(vt.format, vt.border_color);
        /* A vertex unit has no crossbar, so its remap is the identity. */
        textures[u] = eng_texture_slot(vt.location, vt.offset, vt.format,
                                       vt.width, vt.height, vt.mipmaps,
                                       vt.pitch, 0, 0xAAE4u, 1u);
        if (textures[u]) bound |= 1u << u;
    }
    return bound;
}

/* PS3RECOMP_ENG_DROPLOG=1: name each draw sink_end drops (first 6 per
 * reason), with the primitive, packet/vertex counts and target address. */
static u32 s_drops_frame;   /* (rsx5) PS3RECOMP_LIMITS: draws dropped this frame */
static void eng_drop(const char* why, u32 prim)
{
    s_drops_frame++;
    if (!strcmp(why, "reserve_indices") || !strcmp(why, "n0"))
        rsx_lim_event(RSX_LIM_DROPS, 0, why);
    static int on = -1; static u32 from;
    if (on < 0) { const char* e = getenv("PS3RECOMP_ENG_DROPLOG"); on = e ? 1 : 0; from = e ? (u32)atoi(e) : 0; }
    if (!on || g.frames < from) return;   /* =<frame>: start counting there */
    static struct { const char* why; u32 n; } seen[16];
    u32 k = 0;
    while (k < 16 && seen[k].why && seen[k].why != why) k++;
    if (k == 16) return;
    seen[k].why = why;
    if (seen[k].n++ >= 6) return;
    rsx_dsp_surface sf;
    rsx_dsp_get_surface(&g.rsx, &sf);
    fprintf(stderr, "[rsx engine] drop #%u (%s): prim=%u packets=%u arr=%u idx=%u verts=%u fetch_ok=%d"
                    " rt=0x%X clip=%ux%u frame=%u\n", seen[k].n, why, prim, dc.n_packets, dc.n_arr,
            dc.n_idx, dc.n_verts, dc.fetch_ok, sf.color_offset[0], sf.clip_w, sf.clip_h, g.frames);
}

/* PS3RECOMP_ENG_HUDLOG_RAW=1 (diagnostic, with PS3RECOMP_ENG_HUDLOG): what the title itself gave this draw, straight
 * from the RSX registers and guest memory, not from what this engine made of it: the output stage (surface format,
 * SET_SHADER_PACKER = sRGB write, SHADER_CONTROL, alpha test, dither, logic op), each vertex array's format word, and
 * the range its elements take over the draw's own indices (bytes for the 8-bit types, floats, signed 16-bit). */
static void eng_hudlog_raw(const rsx_be_render_state* rs)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("PS3RECOMP_ENG_HUDLOG_RAW"); on = e && *e == '1'; }
    if (!on) return;
    const u32* R = g.rsx.regs;
    rsx_logf("[hudraw] surf_fmt=0x%X packer=0x%X shader_ctl=0x%X atest=%u func=0x%X ref=0x%X (used 0x%X) dither=%u logicop=%u/0x%X shade=0x%X aa_ctl=0x%X\n",
             rsx_dsp_reg(&g.rsx, 0x0208), rsx_dsp_reg(&g.rsx, 0x1FEC), rsx_dsp_shader_control(&g.rsx),
             rsx_dsp_reg(&g.rsx, M_ALPHA_TEST_ENABLE) & 1u, rsx_dsp_reg(&g.rsx, M_ALPHA_FUNC), rsx_dsp_reg(&g.rsx, M_ALPHA_REF),
             rs->alpha_ref_raw, rsx_dsp_reg(&g.rsx, 0x0300) & 1u, rsx_dsp_reg(&g.rsx, 0x0374) & 1u, rsx_dsp_reg(&g.rsx, 0x0378),
             rsx_dsp_reg(&g.rsx, 0x0368), rsx_dsp_reg(&g.rsx, 0x1D7C));
    const u32 ictl = R[0x1820u >> 2], ioff = R[0x181Cu >> 2], i16 = ((ictl >> 4) & 0xFu) == 1u;
    const u32 bidx = dc.n_idx ? eng_idx_base() : 0u;
    for (u32 a = 0; a < 16u; a++) {
        const u32 f = R[(0x1740u >> 2) + a], o = R[(0x1680u >> 2) + a];
        const u32 type = f & 0xFu, cnt = (f >> 4) & 0xFu, stride = (f >> 8) & 0xFFu;
        if (!cnt) {
            if (a == 3u) { float v[4]; memcpy(v, &R[(0x1C00u >> 2) + a * 4u], sizeof v);
                           rsx_logf("[hudraw]   attr 3: no array, register (%g %g %g %g)\n", v[0], v[1], v[2], v[3]); }
            continue;
        }
        const u32 base = (o & 0x7FFFFFFFu) + R[0x1738u >> 2], loc = o >> 31;
        float mn[4] = { 1e30f, 1e30f, 1e30f, 1e30f }, mx[4] = { -1e30f, -1e30f, -1e30f, -1e30f };
        u32 n = 0; char first[4 * 10 + 1]; int fp = 0; first[0] = 0;
        const eng_batch* bt = dc.n_idx ? dc.idx : dc.arr; const u32 nb = dc.n_idx ? dc.n_idx : dc.n_arr;
        for (u32 b = 0; b < nb; b++) for (u32 k = 0; k < bt[b].count && n < 20000u; k++) {
            u32 id = bt[b].first + k;
            if (dc.n_idx) {
                const u8* ip = eng_guest_ptr(NULL, (ictl & 0xFu) ? 1u : 0u, ioff + id * (i16 ? 2u : 4u), i16 ? 2u : 4u);
                if (!ip) continue;
                id = i16 ? (u32)ip[0] << 8 | ip[1] : (u32)ip[0] << 24 | (u32)ip[1] << 16 | (u32)ip[2] << 8 | ip[3];
                if (id == (i16 ? 0xFFFFu : 0xFFFFFFFFu)) continue;
                id += bidx;
            }
            const u32 sz = type == 2u ? cnt * 4u : (type == 4u || type == 7u) ? cnt : type == 6u ? 4u : cnt * 2u;
            const u8* v = eng_guest_ptr(NULL, loc, base + id * stride, sz);
            if (!v) continue;
            for (u32 c = 0; c < cnt && c < 4u && type != 6u; c++) {
                float x;
                if (type == 2u) { const u32 w = (u32)v[c*4] << 24 | (u32)v[c*4+1] << 16 | (u32)v[c*4+2] << 8 | v[c*4+3]; memcpy(&x, &w, 4); }
                else if (type == 4u || type == 7u) x = v[c];
                else x = (float)(s16)((u32)v[c*2] << 8 | v[c*2+1]);
                if (x < mn[c]) mn[c] = x;
                if (x > mx[c]) mx[c] = x;
            }
            if (n < 4u && sz >= 4u) fp += snprintf(first + fp, sizeof first - (size_t)fp, " %02X%02X%02X%02X", v[0], v[1], v[2], v[3]);
            n++;
        }
        rsx_logf("[hudraw]   attr %u fmt=0x%08X (type %u x%u stride %u) loc %u off 0x%08X n %u first%s range [%g..%g] [%g..%g] [%g..%g] [%g..%g]\n",
                 a, f, type, cnt, stride, loc, base, n, first, mn[0], mx[0], mn[1], mx[1], mn[2], mx[2], mn[3], mx[3]);
    }
    for (u32 c = 256; c < 468u; c = c == 283u ? 440u : c + 1u) {
        float v[4]; memcpy(v, g.rsx.constants[c], sizeof v);
        if (v[0] != 0.0f || v[1] != 0.0f || v[2] != 0.0f || v[3] != 0.0f)
            rsx_logf("[hudraw]   c[%u] = (%g %g %g %g)\n", c, v[0], v[1], v[2], v[3]);
    }
}
static u32 uploaded_hud_n(u32 n_verts, u32 n_draw, int indexed) { return indexed ? n_verts : n_draw; }

/* PS3_ASPECT_HUD_AFTER (see sink_end): the composite programs, the frame the
 * last draw was in, a count of frames that drew ("slices"), the slice that
 * last drew a composite (0 none yet) and whether this one has. */
static u64 s_hud_fp[8];
static u64 s_hud_comp_vp;                 /* (dofov) the composite's vertex program (PS3RECOMP_WIDE_FILL) */
/* (dofov) PS3RECOMP_WIDE_FILL, the UI's quads: the title's 2D draws (inFAMOUS 2: fp 2921adcb9c915692 and its
 * kin) place each element with two matrices in the vertex constants -- clip = ((pos.x c[256] + pos.y c[257]
 * + pos.z c[258] + c[259]).xyz) . rows c[260..263] -- so the hurt overlay is the same program as a prompt's
 * box, a quad of +-256 scaled over the screen. Such a program is recognised by its decompiled text (the
 * eight products, once per program), and a draw of it fills the picture when its position box, through
 * those two matrices, covers the whole guest screen. */
static struct { u64 hash; int ui; int vpb; } s_wide_vpk[512];   /* direct-mapped by the program's hash (a menu frame of
                                                                * the map runs ~100 programs through it every frame) */
/* bit 0: a UI quad (all eight products). *vpb (optional; GitHub #47): the first of the four constants the program
 * multiplies as a whole 4x4 matrix (c[N].xyzw .. c[N+3].xyzw, N >= 256: the UI quads' c[260], the map's 3D
 * programs' c[263]), its clip transform; 0 = none found. */
static int eng_wide_vp_kind(const eng_vp_memo* vm, int* vpb)
{
    if (vpb) *vpb = 0;
    if (!vm || !vm->instrs || vm->vpc_full) return 0;
    const u32 i = (u32)(vm->hash ^ (vm->hash >> 29)) & 511u;
    if (s_wide_vpk[i].hash == vm->hash && vm->hash) { if (vpb) *vpb = s_wide_vpk[i].vpb; return s_wide_vpk[i].ui; }
    int ui = 0, base = 0;
    if (vm->vpc_lo >= 256u && vm->vpc_lo + vm->vpc_n <= 468u) {
        static char txt[64 * 1024];
        eng_text_lock(1);   /* the decompiler's scratch is static, and the title-screen harvest runs it on a worker */
        const int nt = rsx_vp_decompile_compact_ex(vm->bytes, vm->instrs * 16u, 0, vm->input_mask, txt, sizeof txt);
        eng_text_unlock();
        if (nt > 0) {
            static const char* const pat[] = {
                "((v[0]).xxxx),((vp_c[256]).xyzx)", "((v[0]).yyyy),((vp_c[257]).xyzx)",
                "((v[0]).zzzz),((vp_c[258]).xyzx)", "((vp_c[259]).xyzx)",
                "),((vp_c[260]).xyzw)", "),((vp_c[261]).xyzw)", "),((vp_c[262]).xyzw)", "((vp_c[263]).xyzw)" };
            ui = 1;
            for (u32 k = 0; k < sizeof pat / sizeof pat[0]; k++) if (!strstr(txt, pat[k])) { ui = 0; break; }
            for (u32 n = vm->vpc_lo; !base && n + 3u < vm->vpc_lo + vm->vpc_n; n++) {
                u32 r = 0;
                for (; r < 4u; r++) { char p[32]; snprintf(p, sizeof p, "((vp_c[%u]).xyzw)", n + r); if (!strstr(txt, p)) break; }
                if (r == 4u) base = (int)n;
            }
        }
    }
    s_wide_vpk[i].hash = vm->hash; s_wide_vpk[i].ui = ui; s_wide_vpk[i].vpb = base;
    if (ui) { static u32 said; if (said++ < 8) fprintf(stderr, "[engine] aspect: vertex program %016llx is a UI quad (two matrices)\n",
                                                        (unsigned long long)vm->hash); }
    if (vpb) *vpb = base;
    return ui;
}
static int eng_wide_ui_vp(const eng_vp_memo* vm) { return eng_wide_vp_kind(vm, NULL); }
/* (GitHub #47) The wide picture's factor over 16:9 (2 at 32:9; 1 when the picture is 16:9), as the backend set
 * it up (rsx_vulkan_backend.c: s_res.sx / s_res.s, the width the title's cameras see). */
#if defined(__APPLE__)
extern float rsx_metal_aspect(void);
static float eng_wide_k(void) { return rsx_metal_aspect(); }
#else
extern float vk_postfx_aspect_k(void);
static float eng_wide_k(void) { return vk_postfx_aspect_k(); }
#endif
/* (GitHub #47) The shape of the clip transform in c[b..b+3]: its x and y rows' lengths (whatever the view's
 * rotation), x over y against the 16:9 screen's. 1 = the wide picture's shape: one of the title's cameras (every
 * camera's projection is wide, patches/port 0010: hor+); 2 = the 16:9 screen's (the map's icons, districts and
 * labels, the menus' 2D: placed in 1280x720); 0 = neither, or no wide picture. ratio (optional): 1 = 16:9-shaped,
 * k = the wide picture's. */
static int eng_wide_vp_shape(int b, float* ratio)
{
    const float k = eng_wide_k();
    if (b < 256 || b + 3 >= RSX_DSP_NUM_CONSTANTS || !(k > 0.0f) || fabsf(k - 1.0f) < 0.01f) return 0;
    float c0[4], c1[4], c2[4];   /* the constants are f32 bit patterns */
    memcpy(c0, g.rsx.constants[b], sizeof c0); memcpy(c1, g.rsx.constants[b + 1], sizeof c1); memcpy(c2, g.rsx.constants[b + 2], sizeof c2);
    const float sx = sqrtf(c0[0] * c0[0] + c1[0] * c1[0] + c2[0] * c2[0]);
    const float sy = sqrtf(c0[1] * c0[1] + c1[1] * c1[1] + c2[1] * c2[1]);
    if (!(sx > 0.0f) || !(sy > 0.0f)) return 0;
    const float r = (sy / sx) * (9.0f / 16.0f);
    if (ratio) *ratio = r;
    return fabsf(r / k - 1.0f) < 0.02f ? 1 : fabsf(r - 1.0f) < 0.02f ? 2 : 0;
}
/* The position box b (x0 x1 y0 y1 z0 z1) through c[256..259] and c[260..263]: 1 = it covers the guest screen
 * (every corner in front, x and y past 0.98 of w on both sides). out (optional): the clip box x0 x1 y0 y1 (left
 * as it was when a corner is behind the camera). */
static int eng_wide_covers(const float* b, float* out)
{
    float m[8][4];
    for (int r = 0; r < 8; r++) memcpy(m[r], g.rsx.constants[256 + r], sizeof m[r]);
    float xn = 1e30f, xx = -1e30f, yn = 1e30f, yx = -1e30f;
    for (int i = 0; i < 8; i++) {
        const float px = b[i & 1], py = b[2 + ((i >> 1) & 1)], pz = b[4 + ((i >> 2) & 1)];
        float w3[3], c[4];
        for (int k = 0; k < 3; k++) w3[k] = px * m[0][k] + py * m[1][k] + pz * m[2][k] + m[3][k];
        for (int k = 0; k < 4; k++) c[k] = w3[0] * m[4][k] + w3[1] * m[5][k] + w3[2] * m[6][k] + m[7][k];
        if (!(c[3] > 0.0f)) return 0;
        const float x = c[0] / c[3], y = c[1] / c[3];
        if (x < xn) xn = x; if (x > xx) xx = x; if (y < yn) yn = y; if (y > yx) yx = y;
    }
    if (out) { out[0] = xn; out[1] = xx; out[2] = yn; out[3] = yx; }
    return xn <= -0.98f && xx >= 0.98f && yn <= -0.98f && yx >= 0.98f;
}
/* (GitHub #47) The same through one matrix, c[b..b+3] (clip = pos.x c[b] + pos.y c[b+1] + pos.z c[b+2] + c[b+3]). */
static int eng_wide_covers1(int b, const float* bx)
{
    if (b < 256 || b + 3 >= RSX_DSP_NUM_CONSTANTS) return 0;
    float m[4][4];
    for (int r = 0; r < 4; r++) memcpy(m[r], g.rsx.constants[b + r], sizeof m[r]);
    float xn = 1e30f, xx = -1e30f, yn = 1e30f, yx = -1e30f;
    for (int i = 0; i < 8; i++) {
        const float px = bx[i & 1], py = bx[2 + ((i >> 1) & 1)], pz = bx[4 + ((i >> 2) & 1)];
        float c[4];
        for (int k = 0; k < 4; k++) c[k] = px * m[0][k] + py * m[1][k] + pz * m[2][k] + m[3][k];
        if (!(c[3] > 0.0f)) return 0;
        const float x = c[0] / c[3], y = c[1] / c[3];
        if (x < xn) xn = x; if (x > xx) xx = x; if (y < yn) yn = y; if (y > yx) yx = y;
    }
    return xn <= -0.98f && xx >= 0.98f && yn <= -0.98f && yx >= 0.98f;
}
static int s_wide_fill = 1;               /* (dofov) PS3RECOMP_WIDE_FILL, read with PS3_ASPECT_HUD_AFTER */
static unsigned long long s_wide_filled;  /* (dofov) draws after the composite that filled (the [widelog] line) */
static int s_hud_n = -1, s_hud_after;
static u32 s_hud_frame = ~0u, s_hud_slice, s_hud_seen;
/* (GitHub #174) PS3RECOMP_HUD_SCALE=<percent> (default 100 = the game's own HUD, nothing below runs; the F2 menu's
 * Interface page, 60..120, live): the title's HUD -- its meters, the minimap, prompts, objective text, subtitles --
 * smaller or larger. The HUD keeps the same share of the screen at every internal resolution (the game places it in
 * its 1280x720 screen), so on a 1080p monitor the charge meter and the minimap take a lot of room.
 * How: the HUD is what PS3_ASPECT_HUD_AFTER already finds (the draws into the display buffer after the frame's
 * composite, 136d0d1989147bd8), minus the full-screen effects WIDE_FILL lets fill (the hurt overlay, fades, flashes),
 * and only while the game world runs (eng_hud_in_world: the pause menu, the map and dialogs draw after the composite
 * too, and keep their size). Each such draw keeps its own vertices; only its viewport (and scissor) is scaled about
 * an anchor in the 1280x720 screen: the screen's left / right edge for a piece in the left / right third, the top /
 * bottom edge for one in the top / bottom third, else the screen's middle when the piece spans it (centred text,
 * the reticle) or the piece's own middle (a marker over a point of the world stays over it). Every piece of a
 * corner's group (the minimap's ring, picture and markers) scales about the same corner, so the group keeps its
 * shape. Where a piece is comes from its position box through the vertex program's matrices (the UI quads' two,
 * eng_wide_covers; another program's whole 4x4; the sprite program's attribute 9, eng_hs_sprite); a draw whose box
 * is not known, or that spans the screen's width or height (fades, flashes, letterbox bars), is left as it was.
 * At 16:9 the composite tracking above runs only while the scale is not 100 (s_hud_n follows the setting at each
 * frame's end); at a wide aspect it runs anyway, and the scaled HUD is then pinned into the 16:9 rectangle as before.
 * The upscalers draw the HUD after the upscale into the window-sized twin (vk_upscale.inc): the viewport is the
 * guest's pixels there too, so the same transform holds. PS3RECOMP_HUD_SCALE_LOG=1: once a second, each HUD program
 * pair's box and anchor ([hudscale]). */
static volatile int s_hs_pct = 100;          /* the setting, percent */
static int s_hs_live;                        /* this frame: the HUD is scaled */
static int s_hud_nall = -1, s_hud_wide;      /* the composite list (whatever the aspect), a wide picture */
static int eng_hs_parse(const char* v)
{
    { static int film = -1; if (film < 0) { const char* e = getenv("PS3_PC_FILM"); film = e && *e == '1'; } if (film) return 0; }      /* a film (pc_player.c): no HUD in the picture */
    double d = v && *v ? atof(v) : 100.0;
    if (d > 0.0 && d <= 3.0) d *= 100.0;     /* a multiplier: 0.75 */
    int p = (int)(d + 0.5);
    if (p <= 0) p = 100;
    return p < 25 ? 25 : p > 200 ? 200 : p;
}
static int eng_hs_apply(const char* v)
{
    const int p = eng_hs_parse(v);
    if (p != s_hs_pct) fprintf(stderr, "[engine] HUD scale: %d%% (PS3RECOMP_HUD_SCALE%s)\n", p, p == 100 ? ", the game's own" : "");
    __atomic_store_n(&s_hs_pct, p, __ATOMIC_RELAXED);
    return 1;
}
/* At each frame's end: whether the next frame scales its HUD (and, at 16:9, tracks the composite for it) */
static void eng_hs_frame(void)
{
    const int p = __atomic_load_n(&s_hs_pct, __ATOMIC_RELAXED);
    if (s_hud_nall > 0 && !s_hud_wide) s_hud_n = p != 100 ? s_hud_nall : 0;
    s_hs_live = p != 100 && s_hud_n > 0;
}
/* The draws of a frame's HUD block while scaling: their vertices are needed for the box (not the GPU conversion,
 * eng_raw_try; a cached buffer keeps its box, eng_vc_after_fetch). */
static inline int eng_hs_block(void) { return s_hs_live && s_hud_after && s_hud_frame == g.frames; }
/* (GitHub #47) The overlay-only verdict (menus, movies, loading: pinned 16:9 with bars) has hysteresis. Into it: the
 * frames without a composite must come ENW_FRAMES in a row over ENW_MS (frames with fewer than ENW_MIN_DRAWS draws
 * are ignored: they say nothing); out of it at once, at the composite. A 3D frame that came without a composite
 * for a frame or two (more of them at a high frame rate) was judged a menu and squeezed to 16:9 for a moment. Starts
 * in the overlay state (the logos, before the first 3D frame). */
#define ENW_FRAMES 8u
#define ENW_MS 100ull
#define ENW_MIN_DRAWS 6u
/* (GitHub #213) A pre-rendered movie is one or two draws a frame, so ENW_MIN_DRAWS never let a movie after gameplay
 * into the overlay state: it was stretched over the whole wide picture. A frame without a composite, after another one
 * without, while a cutscene movie's file is open (libs/game/inf2_movie_skip.c) is that movie: bars at once. */
static int s_ov_mode = 1;
static u32 s_ov_cnt;
int inf2_movie_playing(void);
static unsigned long long s_ov_t0;
/* (deck) PS3RECOMP_ENG_FASTDRAW_HUD (default 1; 0 = as before): the short tail (rsx_draw_fast.inc) in a wide
 * picture with PS3_ASPECT_HUD_AFTER as well, for the 3D draws before the frame's composite. fd_takes refused
 * every draw while a composite program was set (s_hud_n), because the short tail sends no HUD flag; so with any
 * aspect but 16:9 (the player's 16:10) no draw took it (0.0% of 7,450 draws a frame at the plaza, against ~77%
 * at 16:9). Before the composite of a 3D frame the HUD block's flag depends only on the draw's target (display
 * size or not) and on s_hud_after / s_ov_mode / s_hud_frame, none of which a draw with all of the previous
 * draw's state (DL_STATE: the same programs, so not the composite either, the same targets) changes: its flag
 * is the previous draw's, which the backend holds. Refused as before: a frame whose first draw has not been
 * through the tail (s_hud_frame), after the composite (also refused by sink_end_body with s_wide_box), and
 * frames judged overlay-only (s_ov_mode). s_fd_hud_block is what fd_takes reads (nonzero: refused), kept by
 * eng_fd_hud_note wherever those inputs change (the HUD block, the frame's end); a call of its own, so the
 * callers' control flow and PGO profile stay as they were. PS3RECOMP_ENG_FASTDRAW_VERIFY checks it as any
 * short-tail draw (its fdv_set_hud catches a flag the short tail left out). */
static int s_fd_hud_block = -1;
/* [up] PS3RECOMP_UPSCALE_MODE: the backend's set_composite, sent when the flag changes. The list is
 * PS3_ASPECT_HUD_AFTER's (the title's final composite programs), read here whatever the aspect. */
static u64 s_comp_fp[8];
static int s_comp_n = -1, s_comp_last;
/* [live] the backend says between frames which [up] hooks have work (rsx_draw_engine_set_up): the
 * hooks are installed for the whole session so the upscaler can change in the game, and the
 * per-draw checks below run only while the split / a temporal upscaler is on. 1 until told. */
static int s_up_gate_comp = 1, s_up_gate_tmp = 1;
static int s_jit_ok;
void rsx_draw_engine_set_up(int composite, int temporal)
{
    if (!composite && s_comp_last) s_comp_last = 0;
    if (composite && !s_up_gate_comp) s_comp_last = 0;   /* the backend starts with no composite pending */
    s_up_gate_comp = composite != 0;
    s_up_gate_tmp = temporal != 0;
    if (!s_up_gate_tmp) s_jit_ok = 0;
}
static __attribute__((noinline)) void eng_composite_note(void)
{
    if (__builtin_expect(s_comp_n < 0, 0)) {
        s_comp_n = 0;
        const char* e = getenv("PS3_ASPECT_HUD_AFTER");
        while (e && *e && s_comp_n < 8) { s_comp_fp[s_comp_n++] = strtoull(e, (char**)&e, 16); if (*e == ',') e++; else break; }
        fprintf(stderr, "[engine] [up] composite program(s): %d (PS3_ASPECT_HUD_AFTER%s)\n", s_comp_n,
                s_comp_n ? "" : " unset: no split, the HUD is scaled with the picture");
    }
    int comp = 0;
    if (s_comp_n) {
        const eng_fp_memo* fm = NULL; const eng_vp_memo* vm = NULL;
        const u64 fk = eng_guest_programs(&vm, &fm) && fm ? fm->structural : 0;
        for (int k = 0; k < s_comp_n && fk; k++) if (fk == s_comp_fp[k]) comp = 1;
    }
    if (comp != s_comp_last) { s_comp_last = comp; pcd_be()->set_composite(g.be->user, comp); }
}
/* [up] PS3RECOMP_UP_JLOG=<sec>[,<frames>] (diagnostic, upscale.md section 8): from <sec> seconds after
 * the first draw, every draw of <frames> frames (default 3) on one line -- its target (offset, size,
 * keep = at the guest's size), depth test/write, vertex count, the programs, the constant rows the
 * program reads, the viewport offset (xf[4..5], where a jitter would go), and hashes of c[256..259]
 * (world) and c[260..263] (view-projection); each new c[260..263] of a frame printed once in full.
 * It answers: which draws a "depth on, screen target" jitter rule picks, whether post passes ever
 * test depth, how many view-projections a frame has. */
static u32 eng_jlog_hash(u32 lo, u32 n)
{
    u32 h = 2166136261u;
    for (u32 c = lo; c < lo + n && c < RSX_DSP_NUM_CONSTANTS; c++) {
        const u8* p = (const u8*)g.rsx.constants[c];
        for (u32 i = 0; i < 16u; i++) h = (h ^ p[i]) * 16777619u;
    }
    return h;
}
/* The renderer's camera object (IDA: sub_DAD0C -> sub_355290 copies the camera into
 * one of two 96-byte slots at +0x2B0; sub_354D64 swaps them and writes a 4x4 at +0x420 and
 * scalars at +0x460..0x4AB). Found through the TOC: r2 0x009DB730, [r2-0x7E48] = v1,
 * obj = [v1-0x7FE0]. Printed at the first logged draw of each frame (guest data is big-endian). */
static u32 eng_jlog_be32(u32 ea) { const u8* p = vm_base + ea; return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static void eng_jlog_cam(void)
{
    if (!vm_base) return;
    const u32 v1 = eng_jlog_be32(0x009DB730u - 0x7E48u);
    const u32 obj = v1 ? eng_jlog_be32(v1 - 0x7FE0u) : 0;
    fprintf(stderr, "[upj] cam v1 %08X obj %08X\n", v1, obj);
    if (!obj || obj > 0x0FFFFFFFu) return;
    static const struct { u32 off, n; const char* what; } part[] = {
        { 0x290, 8,  "slot index, counters" }, { 0x2B0, 24, "slot 0" }, { 0x310, 24, "slot 1" },
        { 0x370, 16, "+0x370" }, { 0x380, 8, "+0x380" }, { 0x420, 16, "+0x420 4x4" }, { 0x460, 20, "+0x460" } };
    for (u32 k = 0; k < sizeof part / sizeof part[0]; k++) {
        fprintf(stderr, "[upj] cam %03X %s:", part[k].off, part[k].what);
        for (u32 i = 0; i < part[k].n; i++) {
            const u32 w = eng_jlog_be32(obj + part[k].off + 4u * i);
            float f; memcpy(&f, &w, 4);
            if (part[k].off == 0x290) fprintf(stderr, " %u", w); else fprintf(stderr, " %.7g", f);
        }
        fprintf(stderr, "\n");
    }
}
static __attribute__((noinline)) void eng_jlog_draw(const rsx_be_render_state* rs, const u32* targets, u32 n_targets,
                                                    int has_z, u32 n_draw, const float* xf)
{
    static int on = -1; static long at; static u32 nf, first = ~0u; static unsigned long long t0;
    static u32 seen[1024], nseen, seen_frame = ~0u, idx;
    extern unsigned long long ps3_ms_now(void);
    if (__builtin_expect(on < 0, 0)) {
        const char* e = getenv("PS3RECOMP_UP_JLOG");
        on = e && *e;
        if (on) { at = strtol(e, (char**)&e, 10); nf = (*e == ',') ? (u32)atoi(e + 1) : 3u; if (!nf) nf = 3u; }
    }
    if (!on) return;
    if (!t0) t0 = ps3_ms_now();
    if (first == ~0u) { if (ps3_ms_now() - t0 < (unsigned long long)at * 1000ull) return; first = g.frames; }
    if (g.frames - first >= nf) { if (on == 1) { on = 2; fprintf(stderr, "[upj] done\n"); } return; }
    if (seen_frame != g.frames) { seen_frame = g.frames; nseen = 0; idx = 0; eng_jlog_cam(); }
    const eng_fp_memo* fm = NULL; const eng_vp_memo* vm = NULL;
    eng_guest_programs(&vm, &fm);
    const eng_surface* s = n_targets ? &g.surfaces[targets[0]] : NULL;
    const u32 hw = eng_jlog_hash(256, 4), hv = eng_jlog_hash(260, 4);
    fprintf(stderr, "[upj] f %u d %u rt %u off 0x%08X %ux%u keep %u z %u zt %u zw %u n %u fp %016llx vp %016llx "
                    "vpc %s%u+%u xo %.6g %.6g w %08X vp %08X st %u f %X ref %02X fm %02X wm %02X op %X/%X/%X\n",
            g.frames, idx++, n_targets, s ? s->offset : 0u, s ? s->w : 0u, s ? s->h : 0u, s ? (u32)s->keep : 0u,
            (u32)has_z, rs->depth_test, rs->depth_write, n_draw,
            (unsigned long long)(fm ? fm->structural : 0), (unsigned long long)(vm ? vm->hash : 0),
            g.vpc_full ? "full " : "", g.vpc_full ? 0u : g.vpc_lo, g.vpc_full ? 0u : g.vpc_n, xf[4], xf[5], hw, hv,
            rs->stencil_enable, rs->s_func, rsx_dsp_reg(&g.rsx, M_STENCIL_FUNC_REF) & 0xFFu, rs->s_func_mask & 0xFFu,
            rs->s_write_mask & 0xFFu, rs->s_fail, rs->s_zfail, rs->s_zpass);
    u32 k = 0;
    while (k < nseen && seen[k] != hv) k++;
    if (k == nseen && nseen < 1024u) {
        seen[nseen++] = hv;
        for (u32 c = 256; c < 264; c++) {
            float v[4]; memcpy(v, g.rsx.constants[c], sizeof v);
            fprintf(stderr, "[upj]   c%u %.6g %.6g %.6g %.6g\n", c, v[0], v[1], v[2], v[3]);
        }
    }
}
/* [up] PS3RECOMP_UP_JITTER (the backend's get_jitter): the frame's sub-pixel
 * jitter on the viewport offset of the scene's draws -- a target of the guest
 * screen's size (not kept at the guest size), depth test or write on, before
 * the frame's composite (PS3_ASPECT_HUD_AFTER's program). Shadow maps, the
 * particle buffer and the blur chain are other sizes; full-screen passes and
 * the HUD test no depth (upscale.md section 3, PS3RECOMP_UP_JLOG). s_jit_ok:
 * the last whole-tail draw took it (a short-tail draw repeats that state). */
/* [up] The jitter and the camera follow the GAME's frames, not the presents: one present can hold the
 * head of the next game frame (the #47 note below: the drain runs on past the frame's end), and keyed
 * on g.frames those draws got no jitter and no camera of their own while the rest of that frame did:
 * a picture half at one jitter (or none) and half at another, and vectors from the frame before --
 * the comb edges and the trailing seen in motion. s_gf counts the composites (the end of a game
 * frame's picture); every scene draw after one belongs to the next game frame. */
static u32 s_jit_comp_frame = ~0u;   /* the present the last composite was drawn in */
static u32 s_jit_hud_frame = ~0u, s_jit_hud_off = ~0u;   /* (GitHub #178) the last composite's present and target */
static unsigned long long s_jit_hud_n;                   /* depth-on HUD draws left unjittered ([upjit] line) */
static u32 s_gf, s_gf_late_at = ~0u, s_gf_late, s_gf_logged;
static int s_gf_comp;                /* the last picked draw was the composite (one count per run of them) */
static float s_jit_last[2];
static void eng_jitter_add(float* xf)
{
    float j[2] = { 0.0f, 0.0f };
    if (g.be->get_jitter) g.be->get_jitter(g.be->user, s_gf, j);
    xf[4] += j[0]; xf[5] += j[1];
    s_jit_last[0] = j[0]; s_jit_last[1] = j[1];
}
/* [up] PS3_UP_CAMERA=<guest address> (the title's renderer camera; inFAMOUS 2 sets
 * 0x00A94600, upscale.md section 3): two 96-byte slots at +0x2B0 + 96 * slot =
 * near, far, tanx, tany, 4 floats, the camera->world pose (row-vector 4x4); the
 * word at +0x290 names the slot the game fills next, so the frame being drawn
 * reads the other one. VP = inverse(pose) * P with view +X forward, -Y right,
 * +Z up, GL depth: clip.x = -y / tanx, clip.y = z / tany, clip.w = x,
 * clip.z = (f+n)/(f-n) x - 2fn/(f-n). Verified to 2e-7 against the bare camera
 * matrix the world-space programs upload (PS3RECOMP_UP_JLOG, 5 of 5 frames). */
static u32 s_cam_addr = ~0u, s_cam_frame = ~0u;
static float eng_cam_f(u32 ea)
{
    const u8* p = vm_base + ea;
    const u32 w = (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3];
    float f; memcpy(&f, &w, 4); return f;
}
static void eng_camera_send(const float* xf_unjit)
{
    if (s_cam_addr == ~0u) { const char* e = getenv("PS3_UP_CAMERA"); s_cam_addr = e && *e ? (u32)strtoul(e, NULL, 16) : 0u; }
    if (!s_cam_addr || !vm_base || s_cam_frame == s_gf) return;
    s_cam_frame = s_gf;   /* once per game frame (s_gf), at its first scene draw */
    const u8* ip = vm_base + s_cam_addr + 0x290u;
    const u32 idx = (u32)ip[3] & 1u;
    const u32 slot = s_cam_addr + 0x2B0u + 96u * (1u - idx);
    float v[24];
    for (u32 i = 0; i < 24u; i++) v[i] = eng_cam_f(slot + 4u * i);
    const double n = v[0], f = v[1], tx = v[2], ty = v[3];
    if (!(tx > 0.0 && ty > 0.0 && f > n && n > 0.0)) return;
    const float* M = v + 8;   /* pose rows: X, Y, Z axes, position */
    /* inverse of a rigid pose: rotation transposed, translation -t * R^T */
    double V[4][4] = { { 0 } };
    for (int r = 0; r < 3; r++) for (int c = 0; c < 3; c++) V[r][c] = M[c * 4 + r];
    for (int c = 0; c < 3; c++) V[3][c] = -(M[12] * M[c * 4 + 0] + M[13] * M[c * 4 + 1] + M[14] * M[c * 4 + 2]);
    V[3][3] = 1.0;
    double Pm[4][4] = { { 0 } };
    Pm[1][0] = -1.0 / tx; Pm[2][1] = 1.0 / ty;
    Pm[0][2] = (f + n) / (f - n); Pm[3][2] = -2.0 * f * n / (f - n); Pm[0][3] = 1.0;
    float d[32];
    memset(d, 0, sizeof d);
    for (int r = 0; r < 4; r++) for (int c = 0; c < 4; c++) {
        double a = 0.0; for (int k = 0; k < 4; k++) a += V[r][k] * Pm[k][c];
        d[r * 4 + c] = (float)a;
    }
    d[16] = xf_unjit[0]; d[17] = xf_unjit[1]; d[18] = xf_unjit[2]; d[19] = xf_unjit[6];
    d[20] = xf_unjit[4]; d[21] = xf_unjit[5];
    d[24] = s_jit_last[0]; d[25] = s_jit_last[1];
    /* a cut: the view turned more than ~20 degrees or moved more than 500 units in a frame
     * (the temporal upscalers then drop their history) */
    { static float pf[3], pp[3]; static int have;
      const float dot = pf[0] * M[0] + pf[1] * M[1] + pf[2] * M[2];
      const float dx = M[12] - pp[0], dy = M[13] - pp[1], dz = M[14] - pp[2];
      d[26] = (!have || dot < 0.94f || dx * dx + dy * dy + dz * dz > 500.0f * 500.0f) ? 1.0f : 0.0f;
      pf[0] = M[0]; pf[1] = M[1]; pf[2] = M[2]; pp[0] = M[12]; pp[1] = M[13]; pp[2] = M[14]; have = 1; }
    d[27] = (float)n; d[28] = (float)f; d[29] = (float)tx; d[30] = (float)ty;
    { static int lg = -1; static u32 nlg;   /* PS3RECOMP_UP_CAMLOG=1 (a check): each frame's camera read */
      if (lg < 0) { const char* e = getenv("PS3RECOMP_UP_CAMLOG"); lg = e && *e == '1'; }
      if (lg && nlg++ < 6000u) fprintf(stderr, "[upcam] f %u idx %u ctr %u/%u pos %.2f %.2f %.2f fwd %.4f %.4f %.4f cut %d\n",
                                       g.frames, idx, eng_jlog_be32(s_cam_addr + 0x29Cu), eng_jlog_be32(s_cam_addr + 0x2A0u),
                                       M[12], M[13], M[14], M[0], M[1], M[2], (int)d[26]); }
    pcd_be()->set_camera(g.be->user, d);
}
/* The rule for a draw that does not go through the whole tail (rsx_pcr_native.inc): a scene draw takes the jitter,
 * nothing else does. eng_jitter_xf has the reasons. */
static int eng_jitter_rule(u32 target, int z)
{
    if (!s_up_gate_tmp || !z || !g.be->get_jitter) return 0;
    const eng_surface* s = &g.surfaces[target];
    if (s->keep || s->w != g.width || s->h != g.height) return 0;
    return !(s_jit_hud_frame == g.frames && s->offset == s_jit_hud_off);
}
static __attribute__((noinline)) void eng_jitter_xf(float* xf, const rsx_be_render_state* rs,
                                                    const u32* targets, u32 n_targets)
{
    s_jit_ok = 0;
    if (s_comp_n < 0) {   /* the composite list (eng_composite_note's) */
        s_comp_n = 0;
        const char* e = getenv("PS3_ASPECT_HUD_AFTER");
        while (e && *e && s_comp_n < 8) { s_comp_fp[s_comp_n++] = strtoull(e, (char**)&e, 16); if (*e == ',') e++; else break; }
    }
    if (s_comp_n) {
        const eng_fp_memo* fm = NULL; const eng_vp_memo* vm = NULL;
        const u64 fk = eng_guest_programs(&vm, &fm) && fm ? fm->structural : 0;
        int comp = 0;
        for (int k = 0; k < s_comp_n && fk; k++) if (fk == s_comp_fp[k]) comp = 1;
        if (comp) {
            if (!s_gf_comp) { s_gf_comp = 1; s_gf++; s_jit_comp_frame = g.frames; }
            s_jit_hud_frame = g.frames;   /* (GitHub #178) the buffer the HUD goes to until it is presented */
            s_jit_hud_off = n_targets ? g.surfaces[targets[0]].offset : ~0u;
            return;
        }
    }
    /* after the composite only the HUD (depth off) is this frame's: a depth-on screen draw is the next one's */
    if (!n_targets || !(rs->depth_test || rs->depth_write)) return;
    const eng_surface* s = &g.surfaces[targets[0]];
    if (s->keep || s->w != g.width || s->h != g.height) return;
    /* (GitHub #178) ... unless it goes into the composite's own buffer before that buffer's present: that is the HUD
     * (the game clears the scene depth after its composite and draws HUD parts with the depth test on), drawn after
     * the temporal upscaler at the window's size, so a jitter there is never resolved: the HUD shook by up to half an
     * internal pixel every frame with FSR 2/3 or DLSS (not FSR 1: no jitter). The next game frame's head draws into
     * the other display buffer (or the G-buffer) and keeps its jitter. PS3RECOMP_UP_HUD_JITTER=1: as before (A/B). */
    if (s_jit_hud_frame == g.frames && s->offset == s_jit_hud_off) {
        static int old = -1;
        if (old < 0) { const char* e = getenv("PS3RECOMP_UP_HUD_JITTER"); old = e && *e == '1'; }
        if (!old) { s_jit_hud_n++; return; }
    }
    s_gf_comp = 0;
    if (s_jit_comp_frame == g.frames && s_gf_late_at != s_gf) { s_gf_late_at = s_gf; s_gf_late++; }
    { static int lg = -1;   /* PS3RECOMP_UP_CAMLOG=1: how often a game frame starts before the present */
      if (lg < 0) { const char* e = getenv("PS3RECOMP_UP_CAMLOG"); lg = e && *e == '1'; }
      if (lg && s_gf >= s_gf_logged + 600u) {
          fprintf(stderr, "[upjit] game frames %u, presents %u, frames begun before their present %u, depth-on HUD draws kept unjittered %llu\n",
                  s_gf, g.frames, s_gf_late, s_jit_hud_n);
          s_gf_logged = s_gf;
      } }
    s_jit_ok = 1;
    float xu[8]; memcpy(xu, xf, sizeof xu);
    eng_jitter_add(xf);
    if (g.be->set_camera) eng_camera_send(xu);   /* [up] the frame's first scene draw */
}
static __attribute__((noinline)) void eng_fd_hud_note(void)
{
    static int on = -1;
    /* (GitHub #47, 2026-12-03) on on Windows too, measured there: off, every aspect but 16:9 lost the short tail AND
     * the native executor (s_fd_hud_block also gates rsx_pcr_native.inc), so a player's 16:10 drew 0 of ~7,600 draws
     * natively: the dock at 1728x1080, 16:10 105 -> 201 fps, 32:9 82 -> 140 (16:9: 191-206). Checked at 32:9 with
     * the pause map: PS3RECOMP_ENG_FASTDRAW_VERIFY=1 differences as at 16:9 (set memo notes only), PS3_PC_NATIVE_VERIFY=1
     * 0 of 6,520 draws a frame differing, the HUD where it was. */
    if (__builtin_expect(on < 0, 0)) { const char* e = getenv("PS3RECOMP_ENG_FASTDRAW_HUD"); on = e && *e ? e[0] != '0' : 1; }
    s_fd_hud_block = s_hud_n != 0 && (!on || s_hud_n < 0 || s_hud_after || s_ov_mode || s_hud_frame != g.frames);
}
/* (GitHub #174) The clip box (x0 x1 y0 y1, guest NDC) of position box bx through the draw's vertex program: the UI
 * quads' two matrices (kind 1) or the whole 4x4 at c[vpb]. 0 = not known (no such program, a corner behind). */
static int eng_hs_clip(const float* bx, int ui, int vpb, float* out)
{
    float m[8][4];
    const int two = ui != 0;
    if (!two && (vpb < 256 || vpb + 3 >= RSX_DSP_NUM_CONSTANTS)) return 0;
    for (int r = 0; r < (two ? 8 : 4); r++) memcpy(m[r], g.rsx.constants[(two ? 256 : vpb) + r], sizeof m[r]);
    float xn = 1e30f, xx = -1e30f, yn = 1e30f, yx = -1e30f;
    for (int i = 0; i < 8; i++) {
        const float px = bx[i & 1], py = bx[2 + ((i >> 1) & 1)], pz = bx[4 + ((i >> 2) & 1)];
        float c[4];
        if (two) {
            float w3[3];
            for (int k = 0; k < 3; k++) w3[k] = px * m[0][k] + py * m[1][k] + pz * m[2][k] + m[3][k];
            for (int k = 0; k < 4; k++) c[k] = w3[0] * m[4][k] + w3[1] * m[5][k] + w3[2] * m[6][k] + m[7][k];
        } else for (int k = 0; k < 4; k++) c[k] = px * m[0][k] + py * m[1][k] + pz * m[2][k] + m[3][k];
        if (!(c[3] > 0.0f)) return 0;
        const float x = c[0] / c[3], y = c[1] / c[3];
        if (x < xn) xn = x; if (x > xx) xx = x; if (y < yn) yn = y; if (y > yx) yx = y;
    }
    out[0] = xn; out[1] = xx; out[2] = yn; out[3] = yx;
    return xn <= xx && yn <= yx;
}
/* (GitHub #174) The HUD's sprite program (inFAMOUS 2: vp f97b8b09ef95f2ba, the minimap's waypoint diamond and its
 * icons): each vertex is attribute 9's x y plus attribute 0 turned by v9.z and scaled by v9.w, then
 * clip = x c[256] + y c[257] + c[466].x c[258] + c[259]. Its box is attribute 9's (the quads' centres). */
static int eng_hs_sprite(const eng_vp_memo* vm)
{
    static struct { u64 hash; int s; } memo[64];
    if (!vm || !vm->instrs || vm->vpc_full) return 0;
    const u32 i = (u32)(vm->hash ^ (vm->hash >> 31)) & 63u;
    if (memo[i].hash == vm->hash && vm->hash) return memo[i].s;
    int sp = 0;
    static char txt[64 * 1024];
    eng_text_lock(1);   /* the decompiler's scratch is static, and the title-screen harvest runs it on a worker */
    const int nt = rsx_vp_decompile_compact_ex(vm->bytes, vm->instrs * 16u, 0, vm->input_mask, txt, sizeof txt);
    eng_text_unlock();
    if (nt > 0)
        sp = strstr(txt, "(((v[9]).xyxx)+((r[0]).xyxx))") && strstr(txt, "((vp_c[256]).xyzw)") && strstr(txt, "((vp_c[257]).xyzw)") &&
             strstr(txt, "((vp_c[466]).xxxx)") && strstr(txt, "((vp_c[259]).xyzw)") && strstr(txt, "sin(((v[9]).zzzz)");
    memo[i].hash = vm->hash; memo[i].s = sp;
    return sp;
}
/* One axis' anchor for a piece [a0, a1] of a screen [0, n]: its edge's third, the middle it spans, or its own. */
static float eng_hs_axis(float a0, float a1, float n, int* how)
{
    const float c = 0.5f * (a0 + a1);
    if (a1 <= n * 0.5f && c < n / 3.0f)        { *how = 0; return 0.0f; }   /* the low edge (left / top) */
    if (a0 >= n * 0.5f && c > n * 2.0f / 3.0f) { *how = 2; return n; }      /* the high edge */
    if (a0 < n * 0.5f && a1 > n * 0.5f)        { *how = 1; return n * 0.5f; }   /* spans the middle */
    *how = 3; return c;                                                     /* its own middle */
}
/* The anchor of this HUD draw in the target's guest pixels (top-down, as the viewport and scissor are given):
 * 1 = scale it about (*ax, *ay); 0 = leave it (a full-screen piece). */
static int eng_hs_anchor(const eng_vp_memo* hvm, const rsx_vertex_layout_plan* lay, u32 nv, const rsx_dsp_viewport* vp,
                         float W, float H, float* ax, float* ay, u64 fk)
{
    int vpb = 0;
    const int ui = hvm ? eng_wide_vp_kind(hvm, &vpb) : 0;
    const int sprite = !ui && eng_hs_sprite(hvm);
    if (sprite) vpb = 256;
    float bx[6], cb[4];
    int have = 0, src = 0;
    /* the cache entry the vertices came from: the fetch's, or the delta path's pair-memo hit (dl_consts_take) */
    const eng_vc_entry* ve = dc.vce ? (const eng_vc_entry*)dc.vce : dc.vbuf_hit ? s_dl_pv : NULL;
    if (!dc.vbuf_hit && dc.verts) { have = eng_attr_box(dc.verts, lay, nv, sprite ? 9u : 0u, bx); src = 1; }
    else if (ve && ve->wbox_ok == (sprite ? 2 : 1)) { memcpy(bx, ve->wbox, sizeof bx); have = 1; src = 2; }
    if (have && sprite) { float z[4]; memcpy(z, g.rsx.constants[466], sizeof z); bx[4] = bx[5] = z[0]; }
    if (!have) src = 16 | (dc.vbuf_hit ? 32 : 0) | (dc.verts ? 64 : 0) | (ve ? 128 : 0) | (dc.raw ? 256 : 0) | (dc.inl ? 512 : 0) | (dc.n_idx ? 1024 : 0);
    int ok = have && (ui || vpb) && eng_hs_clip(bx, ui, vpb, cb);
    int hx = 4, hy = 4;
    *ax = W * 0.5f; *ay = H * 0.5f;
    float px0 = 0, px1 = 0, py0 = 0, py1 = 0;
    if (ok) {
        /* guest NDC -> the RSX window's pixels, the target's (top-down, as its viewport and scissor are given) */
        const float x0 = cb[0] * vp->scale[0] + vp->translate[0], x1 = cb[1] * vp->scale[0] + vp->translate[0];
        const float y0 = cb[2] * vp->scale[1] + vp->translate[1], y1 = cb[3] * vp->scale[1] + vp->translate[1];
        px0 = x0 < x1 ? x0 : x1; px1 = x0 < x1 ? x1 : x0; py0 = y0 < y1 ? y0 : y1; py1 = y0 < y1 ? y1 : y0;
        /* a piece across (nearly) the whole screen's width or height -- a fade, a flash, the hurt overlay, a letterbox
         * bar -- or wholly off it: not a corner's piece, left as the game drew it (a piece sliding in from an edge, the
         * minimap at the HUD's start, is scaled: it lands where its scaled self sits) */
        if (px1 - px0 >= W * 0.9f || py1 - py0 >= H * 0.9f || px1 < 0.0f || px0 > W || py1 < 0.0f || py0 > H) ok = -1;
        else { *ax = eng_hs_axis(px0, px1, W, &hx); *ay = eng_hs_axis(py0, py1, H, &hy); }
    }
    static int lg = -1; static unsigned long long last; static u32 n;
    static struct { u64 vp, fp; int ok, src, hx, hy, ui; u32 cnt; float b[4]; } e[48];
    if (__builtin_expect(lg < 0, 0)) { const char* v = getenv("PS3RECOMP_HUD_SCALE_LOG"); lg = v && *v >= '1' && *v <= '2' ? *v - '0' : 0; }
    if (lg) {
        const u64 vh = hvm ? hvm->hash : 0;
        u32 i = 0;
        for (; i < n; i++) if (e[i].vp == vh && e[i].fp == fk && e[i].hx == hx && e[i].hy == hy && e[i].ok == ok) break;
        if (lg == 2 && hvm && hvm->instrs) {   /* =2: each vertex program's text once */
            static u64 said[32]; static u32 ns; u32 j = 0;
            while (j < ns && said[j] != vh) j++;
            if (j == ns && ns < 32u) { said[ns++] = vh; static char txt[64 * 1024];
                if (rsx_vp_decompile_compact_ex(hvm->bytes, hvm->instrs * 16u, 0, hvm->input_mask, txt, sizeof txt) > 0)
                    fprintf(stderr, "[hudscale] vp %016llx text:\n%s\n[hudscale] end\n", (unsigned long long)vh, txt); } }
        if (i == n && n < 48u) { e[i].vp = vh; e[i].fp = fk; e[i].ok = ok; e[i].src = src; e[i].hx = hx; e[i].hy = hy; e[i].ui = ui ? 1 : vpb;
                                 e[i].cnt = 0; e[i].b[0] = px0; e[i].b[1] = px1; e[i].b[2] = py0; e[i].b[3] = py1; n++; }
        if (i < n) e[i].cnt++;
        extern unsigned long long ps3_ms_now(void);
        const unsigned long long now = ps3_ms_now();
        if (now - last >= 1000ull) {
            last = now;
            static const char* const an[5] = { "low", "mid", "high", "own", "-" };
            for (u32 k = 0; k < n; k++)
                fprintf(stderr, "[hudscale] frame %u %d%% vp %016llx fp %016llx prog %d box %s(%x) %s px x[%.0f,%.0f] y[%.0f,%.0f] anchor x %s y %s x%u\n",
                        g.frames, s_hs_pct, (unsigned long long)e[k].vp, (unsigned long long)e[k].fp, e[k].ui,
                        e[k].src == 1 ? "verts" : e[k].src == 2 ? "cache" : "none", e[k].src, e[k].ok > 0 ? "ok" : e[k].ok < 0 ? "FULL" : "unknown",
                        e[k].b[0], e[k].b[1], e[k].b[2], e[k].b[3], an[e[k].hx], an[e[k].hy], e[k].cnt);
            n = 0;
        }
    }
    return ok > 0;   /* a box not known: left as the game drew it */
}
/* (GitHub #47 / #105, agent wide) PS3RECOMP_WIDE_NEXTFRAME (default 1; 0 = as before): the title's next frame can start
 * before the present that ends this one. inFAMOUS 2 flips through the cellGcmSetFlipCommand import (no flip word in
 * its command stream: GCM_FLIP_STATS shows 0 FIFO flips), and the frame clock presents a pending flip between drains;
 * now and then a drain runs on past the frame's end into the next frame (seen on the Deck: one present holding two
 * frames, 16,438 draws against ~8,000), so one present (g.frames) holds the head of the next frame or all of it. Those
 * draws came after this frame's composite (s_hud_after still set) and are display-sized (the 1280x720 G-buffer and
 * post targets), so they were pinned as the HUD: every pass of the next frame's picture was squeezed into the 16:9
 * rectangle again, reading the pass before (0.9^4 of the height at 16:10 in the frame caught, centred), and its
 * composite showed that for one frame -- the "flicker" of #47 / #105, more often at a high frame rate. (Its 3D vertex
 * programs, world matrix then view-projection, also went through eng_wide_ui_vp as "UI quads": the frame's hitch.)
 * The HUD is drawn into the composite's own target (the display buffer); a display-sized draw
 * after the composite into ANOTHER target is the next frame's, so it starts the next slice here (s_hud_after = 0: it
 * and the rest of that frame fill the wide picture, as its draws after the present do). A later draw into the composite's
 * target in the same present takes the break back (the next frame cannot draw into the buffer still waiting to be shown,
 * so that is this frame's HUD after an off-screen pass: pinned as before). Called for every draw of the
 * HUD block (after the composite the short tail is refused, so none is missed); a call of its own, so sink_end_body's
 * control flow and PGO profile stay as they were. PS3RECOMP_WIDE_LOG=1 lists each such frame ([widenext]). */
static u32 s_hc_loc = ~0u, s_hc_off = ~0u, s_hc_draw;    /* the slice's composite: its target, its draw */
static u32 s_wn_n, s_wn_draw, s_wn_off, s_wn_hud;        /* WIDE_LOG: next-frame draws seen, the first one's, HUD after it */
static u32 s_wn_back;                                    /* breaks taken back (a draw into the composite's target after one) */
static int s_wn_broke;                                   /* this present's frame was broken by eng_hud_next_frame */
static u32 s_p3_n;                                       /* WIDE_LOG: those draws pinned all the same (NEXTFRAME=0, or taken back) */
static u64 s_wn_fp;
static int eng_wide_log(void)
{
    static int wl = -1;
    if (__builtin_expect(wl < 0, 0)) { const char* e = getenv("PS3RECOMP_WIDE_LOG"); wl = e && *e == '1'; }
    return wl;
}
static __attribute__((noinline)) void eng_hud_next_frame(u32 target, u64 fp)
{
    static int on = -1;
    if (__builtin_expect(on < 0, 0)) { const char* e = getenv("PS3RECOMP_WIDE_NEXTFRAME"); on = !(e && e[0] == '0'); }
    const eng_surface* s = &g.surfaces[target];
    int composite = 0;   /* as the caller decides them (its own values are not passed: its profile) */
    for (int k = 0; k < s_hud_n; k++) if (fp && fp == s_hud_fp[k]) composite = 1;
    const int display = s->w == g.width && s->h == g.height;
    if (composite) { s_hc_loc = s->location; s_hc_off = s->offset; s_hc_draw = g.guest_draws; s_wn_broke = 0; return; }
    if (!display) return;
    const int other = s->offset != s_hc_off || s->location != s_hc_loc;
    if (!other) {
        if (s_wn_n && s_hud_after) s_wn_hud++;
        /* the composite's target again after a break: still its frame's HUD (the next frame cannot draw into the
         * buffer still waiting to be shown), so the break was not the next frame -- pinned again */
        if (s_wn_broke && !s_hud_after) { s_hud_after = 1; s_wn_broke = 0; s_wn_back++; }
    } else if (s_hud_after) {
        if (!s_wn_n++) { s_wn_draw = g.guest_draws; s_wn_off = s->offset; s_wn_fp = fp; }
        if (on) { s_hud_slice++; s_hud_after = 0; s_wn_broke = 1; }   /* the next frame: fills, as after the present */
    }
    /* WIDE_LOG's count of the bug: a display draw after the composite into another target that is still pinned as
     * the HUD (the caller then decides hud = s_hud_after) -- a pass of a picture squeezed into the 16:9 rectangle */
    if (other && s_hud_after) s_p3_n++;
}
/* Before the present (the bars block, eng_present): WIDE_LOG's line for a frame that held the head of the next one, and
 * the counts once every 10 s. A call of its own (eng_present's profile). */
static __attribute__((noinline)) void eng_hud_next_frame_log(void)
{
    static u32 frames, hits, sq; static unsigned long long t0;
    frames++;
    if (s_p3_n) sq++;
    if (s_wn_n) {
        hits++;
        if (eng_wide_log()) {
            static u32 n;
            if (n++ < 300u)
                fprintf(stderr, "[widenext] frame %u: the next frame began before this present: display draws into other targets "
                                "after the composite, the first at draw %u into 0x%08X (fp %016llx); %u of them pinned as the HUD%s; "
                                "the last composite at draw %u into 0x%08X, %u draws into it after the first; %u draws%s\n",
                        g.frames, s_wn_draw, s_wn_off, (unsigned long long)s_wn_fp, s_p3_n,
                        s_p3_n ? " (a squeezed picture)" : " (none: they filled)", s_hc_draw, s_hc_off, s_wn_hud, g.guest_draws,
                        s_wn_back ? " (break taken back)" : "");
        }
    }
    s_wn_n = s_wn_hud = s_wn_back = s_p3_n = 0; s_wn_broke = 0;
    extern unsigned long long ps3_ms_now(void);
    const unsigned long long now = ps3_ms_now();
    if (!t0) t0 = now;
    if (now - t0 >= 10000ull) {
        if (eng_wide_log()) fprintf(stderr, "[widenext] 10 s: %u frame(s) of %u held the head of the next one, %u of them with "
                                            "its draws pinned as the HUD\n", hits, frames, sq);
        frames = hits = sq = 0; t0 = now;
    }
}

#include "rsx_draw_delta.inc"   /* (rnd1) PS3RECOMP_ENG_DELTA */
static int s_dl_skin_left;   /* (small spoons 2) s_dl holds a skinned draw's record: never reused, dropped at the next draw */
static int eng_nps_rec_on(void);   /* rsx_pcr_native.inc: PS3_PC_NP_SKIN */
static void eng_nps_sweep(void);   /* (skin-store) */
#include "rsx_city_tex.inc"     /* (city) PS3_PC_CITY: what the city learns from draws, and its textures' upkeep */
#include "rsx_draw_fast.inc"    /* (fastdraw) PS3RECOMP_ENG_FASTDRAW */
#include "rsx_draw_merge.inc"   /* (draw-merge) PS3RECOMP_ENG_MERGE_STATS */
#include "rsx_draw_sortstat.inc"   /* (sortstat) PS3RECOMP_ENG_SORT_STATS: what sorting / re-using draws could save */

/* (deck) PS3RECOMP_ENG_PASSSTATS=<frames>: draws per frame by pass (depth buffer, colour targets, size, colour
 * write mask), the top ones printed every <frames> frames. Which passes the draw count comes from (shadow
 * cascades are depth-only: colour mask 0). */
typedef struct { u64 key; u32 zoff, coff, w, h, ct, cmask, vx, vy, vw, vh; u64 n; } eng_pass_ent;
static eng_pass_ent s_pass[256];
static int s_pass_every = -1;
static u32 s_pass_f0;
static const u32* s_pass_runs; static u32 s_pass_nruns;
static void eng_pass_note(const rsx_dsp_surface* sf, const rsx_be_render_state* rs, const rsx_dsp_viewport* vp)
{
    if (__builtin_expect(s_pass_every < 0, 0)) {
        const char* e = getenv("PS3RECOMP_ENG_PASSSTATS"); s_pass_every = e ? atoi(e) : 0;
        if (s_pass_every < 0) s_pass_every = 0;
        s_pass_f0 = g.frames;
    }
    if (!s_pass_every) return;
    const u32 cmask = (rs->color_mask ? 1u : 0u) | (rs->color_mask_mrt ? 2u : 0u);
    /* depth-only passes: split by viewport too (shadow cascades share one atlas) */
    const u32 vx = cmask ? 0u : vp->x, vy = cmask ? 0u : vp->y, vw = cmask ? 0u : vp->w, vh = cmask ? 0u : vp->h;
    u64 key = ((u64)sf->zeta_offset << 32 ^ (u64)sf->color_offset[0] ^ (u64)sf->clip_w << 16 ^ (u64)sf->clip_h << 48 ^
               (u64)sf->color_target << 8 ^ cmask);
    key = (key ^ ((u64)vx << 20 | (u64)vy << 36 | (u64)vw << 4 | (u64)vh << 52) * 0x9E3779B97F4A7C15ull) | 1u;
    /* runs: consecutive draws of one pass; the depth-only runs of the last frame are printed */
    { static u64 run_key; static u32 run_n, run_frame, run_cm; static u32 runs[64], nruns, last_runs[64], last_nruns, runs_frame;
      if (key != run_key || g.frames != run_frame) {
          if (run_key && !run_cm && nruns < 64u) runs[nruns++] = run_n;
          if (g.frames != runs_frame) { memcpy(last_runs, runs, sizeof runs); last_nruns = nruns; nruns = 0; runs_frame = g.frames; }
          run_key = key; run_n = 0; run_frame = g.frames; run_cm = cmask;
      }
      run_n++;
      s_pass_runs = last_runs; s_pass_nruns = last_nruns; }
    u32 i = (u32)(key ^ key >> 29) & 255u;
    for (u32 k = 0; k < 256u; k++, i = (i + 1u) & 255u) {
        eng_pass_ent* e = &s_pass[i];
        if (e->key == key) { e->n++; break; }
        if (!e->key) { e->key = key; e->zoff = sf->zeta_offset; e->coff = sf->color_offset[0]; e->w = sf->clip_w; e->h = sf->clip_h;
                       e->ct = sf->color_target; e->cmask = cmask; e->vx = vx; e->vy = vy; e->vw = vw; e->vh = vh; e->n = 1; break; }
    }
    const u32 nf = g.frames - s_pass_f0;
    if (nf >= (u32)s_pass_every) {
        eng_pass_ent* top[12] = { 0 };
        u64 tot = 0, depth_only = 0;
        for (u32 k = 0; k < 256u; k++) {
            eng_pass_ent* e = &s_pass[k];
            if (!e->key) continue;
            tot += e->n; if (!e->cmask) depth_only += e->n;
            for (int t = 0; t < 12; t++) if (!top[t] || e->n > top[t]->n) { for (int u = 11; u > t; u--) top[u] = top[u - 1]; top[t] = e; break; }
        }
        fprintf(stderr, "[passstats] %u frames: %.0f draws/frame, %.0f depth-only (colour mask 0);", nf, (double)tot / nf, (double)depth_only / nf);
        for (int t = 0; t < 12 && top[t]; t++)
            fprintf(stderr, " [%.0f %ux%u z%08X c%08X ct%u m%u vp %u,%u %ux%u]", (double)top[t]->n / nf, top[t]->w, top[t]->h, top[t]->zoff, top[t]->coff,
                    top[t]->ct, top[t]->cmask, top[t]->vx, top[t]->vy, top[t]->vw, top[t]->vh);
        fprintf(stderr, "; depth-only runs last frame (%u):", s_pass_nruns);
        for (u32 r = 0; r < s_pass_nruns; r++) fprintf(stderr, " %u", s_pass_runs[r]);
        fputc('\n', stderr);
        memset(s_pass, 0, sizeof s_pass);
        s_pass_f0 = g.frames;
    }
}
/* (flicker064) PS3RECOMP_ENG_FRAMESIG=<file> (diagnostic, off): one line per frame, for tools\framesig.py --
 *   F<frame> d<draws sent> L<light> R <id>:<asked>/<sent> ...
 * R lists the frame's passes in order: a pass is a run of consecutive draws with one depth buffer, colour
 * target, size and colour-write mask (depth-only runs split by viewport: the shadow cascades), the same key as
 * PASSSTATS; <id> numbers the keys by first sight in the session. <asked> = draws the guest made in the run
 * (every sink_end), <sent> = the ones that reached the backend (g.guest_draws), so asked > sent = draws the
 * engine dropped. L = the GPU light pass: "<d>/<ran>/<fallback>", d = light-job taps between this frame's
 * normals/depth blits and its light pass (1 = this frame's own constants; 0 = the last frame's, 2+ = a later
 * job's), ran = light passes run, fallback = composite units left on the guest buffer (no GPU light). */
typedef struct { u16 id, asked, sent; } eng_fs_run;
static FILE* s_fs_f; static int s_fs_on = -1;
static eng_fs_run s_fs_runs[192]; static u32 s_fs_nrun, s_fs_lost;
static u32 s_fs_coff[192], s_fs_cloc[192];   /* each run's colour target */
static u32 s_fs_noshow;                     /* presents that found no surface (no frame end) */
static u64 s_fs_key; static u32 s_fs_sent0;
static u64 s_fs_ids[128]; static u32 s_fs_nids;
static int s_fs_ld = -99, s_fs_lran, s_fs_lfb;
static int eng_fs_enabled(void)
{
    if (__builtin_expect(s_fs_on < 0, 0)) {
        const char* e = getenv("PS3RECOMP_ENG_FRAMESIG");
        s_fs_on = 0;
        if (e && *e && (s_fs_f = fopen(e, "w")) != NULL) {
            setvbuf(s_fs_f, NULL, _IOFBF, 1 << 16);
            s_fs_on = 1;
            fprintf(stderr, "[framesig] per-frame pass signature -> %s\n", e);
        }
    }
    return s_fs_on;
}
static void eng_fs_light(int d, int ran, int fallback)
{
    if (!eng_fs_enabled()) return;
    if (ran) { s_fs_ld = d; s_fs_lran++; }
    s_fs_lfb += fallback;
}
static void eng_fs_close_run(void)
{
    if (!s_fs_nrun) return;
    s_fs_runs[s_fs_nrun - 1].sent = (u16)(g.guest_draws - s_fs_sent0);
}
static void eng_fs_draw(void)   /* every sink_end, before the draw */
{
    rsx_dsp_surface sf; rsx_be_render_state rs; rsx_dsp_viewport vp;
    rsx_dsp_get_surface(&g.rsx, &sf);
    rsx_dsp_get_viewport(&g.rsx, &vp);
    rsx_draw_engine_decode_render_state(&g.rsx, &rs);
    const u32 cmask = (rs.color_mask ? 1u : 0u) | (rs.color_mask_mrt ? 2u : 0u);
    const u32 vx = cmask ? 0u : vp.x, vy = cmask ? 0u : vp.y, vw = cmask ? 0u : vp.w, vh = cmask ? 0u : vp.h;
    u64 key = ((u64)sf.zeta_offset << 32 ^ (u64)sf.color_offset[0] ^ (u64)sf.clip_w << 16 ^ (u64)sf.clip_h << 48 ^
               (u64)sf.color_target << 8 ^ cmask);
    key = (key ^ ((u64)vx << 20 | (u64)vy << 36 | (u64)vw << 4 | (u64)vh << 52) * 0x9E3779B97F4A7C15ull) | 1u;
    if (key != s_fs_key || !s_fs_nrun) {
        eng_fs_close_run();
        u32 id = 0;
        while (id < s_fs_nids && s_fs_ids[id] != key) id++;
        if (id == s_fs_nids) { if (s_fs_nids < 128u) s_fs_ids[s_fs_nids++] = key; else id = 127u; }
        if (s_fs_nrun < 192u) { s_fs_coff[s_fs_nrun] = sf.color_offset[0]; s_fs_cloc[s_fs_nrun] = sf.color_location[0];
                                s_fs_runs[s_fs_nrun].id = (u16)id; s_fs_runs[s_fs_nrun].asked = 0; s_fs_runs[s_fs_nrun].sent = 0; s_fs_nrun++; }
        else s_fs_lost++;
        s_fs_key = key; s_fs_sent0 = g.guest_draws;
    }
    if (s_fs_nrun && s_fs_runs[s_fs_nrun - 1].asked < 0xFFFFu) s_fs_runs[s_fs_nrun - 1].asked++;
}
static void eng_fs_frame_end(u32 buffer_id, u32 target, int src)   /* at the present, before g.frames++ */
{
    eng_fs_close_run();
    /* P<src>:<buffer>:<last run drawing the presented surface>/<runs> (-1: not drawn this frame) */
    int last = -1;
    if (target < g.n_surfaces)
        for (u32 i = 0; i < s_fs_nrun; i++)
            if (s_fs_coff[i] == g.surfaces[target].offset && s_fs_cloc[i] == g.surfaces[target].location) last = (int)i;
    fprintf(s_fs_f, "F%u d%u L%d/%d/%d P%d:%u:%d/%u:%u", g.frames, g.guest_draws, s_fs_ld, s_fs_lran, s_fs_lfb,
            src, buffer_id, last, s_fs_nrun, s_fs_noshow);
    {   /* (glitch064) S<presented surface offset>/<d: display buffer, c: current surface fallback>/<guest's flipped id> */
        extern u32 cellGcmGetCurrentDisplayBufferId(void);
        const int disp = buffer_id < 8 && g.display_buffers[buffer_id].valid && target < g.n_surfaces &&
                         g.surfaces[target].offset == g.display_buffers[buffer_id].offset;
        fprintf(s_fs_f, " S%08X/%c/%u R", target < g.n_surfaces ? g.surfaces[target].offset : 0u, disp ? 'd' : 'c',
                cellGcmGetCurrentDisplayBufferId()); }
    s_fs_noshow = 0;
    for (u32 i = 0; i < s_fs_nrun; i++) fprintf(s_fs_f, " %u:%u/%u", s_fs_runs[i].id, s_fs_runs[i].asked, s_fs_runs[i].sent);
    if (s_fs_lost) fprintf(s_fs_f, " +%u", s_fs_lost);
    fputc('\n', s_fs_f);
    if ((g.frames & 63u) == 0) fflush(s_fs_f);
    s_fs_nrun = 0; s_fs_lost = 0; s_fs_key = 0; s_fs_ld = -99; s_fs_lran = 0; s_fs_lfb = 0;
}
/* (pcr) the HUD flag the backend holds (the last set_hud), for a native list's first draw on a kept pass */
static int s_pcr_hud_v = -1; static u32 s_pcr_hud_w;
#include "rsx_draw_arcs.inc"   /* (pc/arcs) a draw whose vertices are an arc record */
#include "rsx_post_table.h"
#include "rsx_post.inc"            /* (post) PS3_PC_POST: soft effects at a smaller size, unseen draws, merged post passes */
#include "rsx_steps.inc"           /* (#194) PS3_RT_STEPS: an image for each step of a small target */
#include "rsx_guns_fx.inc"         /* (guns) PS3_PC_GUNS: the lightning of Cole's guns */
/* (hitch20) see rsx_draw_engine.h */
void rsx_draw_engine_target_facts(rsx_eng_target_facts* f)
{
    memset(f, 0, sizeof *f);
    const int sq = __atomic_load_n(&s_shres_q, __ATOMIC_RELAXED);
    f->shadow_kq = (u32)(sq < 0 ? eng_shres_parse(getenv("PS3RECOMP_SHADOW_RES")) : sq);
    while (f->shadow_kq > 4u && 1024u * f->shadow_kq / 4u > ENG_SHRES_MAX_SIDE) f->shadow_kq--;
    /* an address no guest target has: the list's sizes count, not a target put back for good */
    f->fx_kq = getenv("PS3RECOMP_FX_RES_TARGETS") ? 0u : eng_fxres_kq(RSX_LOCATION_LOCAL, 0xEFFFFF00u, 512u, 288u);
    if (f->fx_kq > 4u && s_po.have && rsx_post_knob(RSX_PK_LAYER) > 0) {        /* po_prepare */
        const u32 q = (f->fx_kq * (u32)rsx_post_knob(RSX_PK_LAYER_RES) + 50u) / 100u, l = q < 4u ? 4u : q;
        if (l < f->fx_kq) f->layer_kq = l;
    }
    const int gm = __atomic_load_n(&s_glow_mode, __ATOMIC_RELAXED);
    f->glow = gm == 0 ? 0 : getenv("PS3RECOMP_FX_GLOW_TARGETS") || gm < 0 ? -1 : gm;
    f->dof = eng_dofres_on() > 0;
    const char *l = getenv("PS3RECOMP_ENG_GPU_LIGHT"), *a = getenv("PS3RECOMP_ENG_GPU_SSAO");
    f->light = l && *l;
    f->ssao = f->light && a && *a;
}
static void sink_end_body(void* user, const rsx_dispatch* r)
{
    if (__builtin_expect(s_fs_on != 0, 0) && g.ready && eng_fs_enabled()) eng_fs_draw();   /* (flicker064) */
    if (__builtin_expect(s_pass_every != 0, 0) && g.ready) {   /* (deck) PS3RECOMP_ENG_PASSSTATS: every draw, fast paths too */
        rsx_dsp_surface psf; rsx_be_render_state prs; rsx_dsp_viewport pvp;
        rsx_dsp_get_surface(&g.rsx, &psf);
        rsx_dsp_get_viewport(&g.rsx, &pvp);
        rsx_draw_engine_decode_render_state(&g.rsx, &prs);
        eng_pass_note(&psf, &prs, &pvp);
    }
    (void)user; (void)r;
    if (!g.ready) return;
    if (++s_draw_serial == 0) s_draw_serial = 1;
    const u32 prim = g.rsx.current_primitive;
    if (__builtin_expect(s_gfx.phase, 0)) gfx_pre();   /* (guns) */
    if (__builtin_expect(g_pc_fx_near > 0.0f, 0) && gfx_own_light()) return;   /* (first person) */
    if (__builtin_expect(s_post_on, 1) && post_pre()) return;   /* (post) nothing of it is needed, or a merged pass did it */
    if (ST_ON) st_draw();   /* (#194) a small target that was read goes on in another image */
    /* (rnd1) PS3RECOMP_ENG_DELTA: the parts of the previous draw's work that
     * still hold for this one (dl_use), or, verifying, which to compare (dl_chk) */
    u32 dl_chk = 0;
    s_skin.on = 0;
    s_npsk.ok = 0;   /* (small spoons 2) only this draw's own skinned engine draw counts for the capture */
    /* (small spoons 2) a skinned owned-mesh draw is RECORDED (its pass, programs, textures, pipeline: what the native
     * executor's capture copies, PS3_PC_NP_SKIN) but takes nothing from the previous draw and leaves no material
     * object; the record is dropped after the capture / at the next draw (s_dl_skin_left): its pipeline is the
     * skinning twin, never a plain draw's */
    if (s_dl_skin_left) { s_dl.valid = 0; s_dl_skin_left = 0; }
    const int dl_skin = g_pcr_skin && g_pcr_skin_static && g_pcr_mesh_idx && s_dl_on > 0 && !s_dl_verify && eng_nps_rec_on();
    if ((g_pcr_skin || s_fxdraw.on) && s_dl_on > 0) s_dl.valid = 0;   /* (m4) its pipeline may be the skinning twin: no reuse either way; (pc/fx) nor an emitter's */
    const int arcs = __builtin_expect(!s_fxdraw.on && (s_arcd.id = eng_arc_id()) != 0, 0);   /* (pc/arcs) takes and leaves nothing, as a skinned draw */
    if (arcs) { s_dl.valid = 0; s_mo_key = 0; s_mo_hit = 0; }
    const int dl = s_dl_on > 0 && !arcs && (!g_pcr_skin || dl_skin) && !s_fxdraw.on;
    u32 dl_use = dl ? dl_begin(prim, &dl_chk) : 0u;
    if (dl_skin) { dl_use = 0; dl_chk = 0; s_mo_key = 0; s_mo_hit = 0; }
    DL_MARK(0);
    if (__builtin_expect(s_mgs_on != 0, 0)) mgs_note(prim, dl_use);   /* (draw-merge) PS3RECOMP_ENG_MERGE_STATS */
    if (!dc.n_packets) { eng_drop("no_packets", prim); return; }

    /* Everything that becomes triangles -- lists, strips, fans, quads, quad
     * strips and polygons -- is REBUILT into one triangle list through an
     * index buffer. A host strip topology cannot express a restart cut, which
     * is the whole reason the reference engine rebuilds them, and rebuilding
     * is also what lets repeated references share an uploaded vertex. Points
     * and lines pass through as the guest issued them, and anything left that
     * would need an expansion this engine does not have is dropped rather
     * than drawn as something else. */
    rsx_topology topology = RSX_TOPOLOGY_TRIANGLES;
    int scratch = 0;
    const int rebuild = eng_topology_rebuild(prim, 0, &scratch) != 0;
    if (arcs && !rebuild) { eng_drop("arcs", prim); return; }   /* (sent as triangles) */
    if (!rebuild) {
        if (rsx_primitive_needs_expansion(prim)) { eng_drop("needs_expansion", prim); return; }
        topology = rsx_primitive_topology(prim);
        if (topology == RSX_TOPOLOGY_UNSUPPORTED) { eng_drop("unsupported_topology", prim); return; }
    }

    rsx_vertex_layout_plan layout;
    const u64 ds_tl = eng_ds_enabled() ? eng_ds_now() : 0;
    if (dl_use & DL_PROG) dl_prog_restore(&layout);
    else {
        eng_vertex_layout(&layout);
        if (dl) dl_prog_note(&layout, (dl_chk & DL_PROG) != 0);
    }
    if (ds_tl) ds.ns_layout += eng_ds_now() - ds_tl;
    DL_MARK(1);
    /* (GitHub #174) PS3RECOMP_HUD_SCALE: a HUD draw whose cached vertices have no box yet takes the whole way once */
    if ((dl_use & DL_CONSTS) && eng_hs_block() && s_dl.dcs.pv->wbox_ok != eng_hs_want(&layout)) dl_use &= ~DL_CONSTS;
    if (dl_use & DL_CONSTS) dl_consts_take();
    else {
        dl_cpred dl_pred;
        if (dl_chk & DL_CONSTS) dl_consts_predict(&dl_pred);
        if (arcs) { if (!eng_arc_fetch(&layout)) return; }   /* (pc/arcs) */
        else if (g_pcr_skin_static) {   /* (m4f) an owned mesh's fetch, timed ([gpuskin] line) */
            const u64 ow0 = ps3_ft_now();
            dc_fetch(&layout, rebuild);
            s_skin.own_ns += ps3_ft_now() - ow0; s_skin.own_n++;
        } else dc_fetch(&layout, rebuild);
        if (dl_chk & DL_CONSTS) dl_consts_check(&dl_pred);
        if (dl) dl_consts_note(prim);
    }
    /* (rsx5, PS3RECOMP_ENG_PREFETCH) the backend's entries for the resident
     * buffers this draw will name, while the rest of the draw is prepared */
    if (g.be->vbuf_prefetch && eng_prefetch_on()) {
        if (dc.vbuf) g.be->vbuf_prefetch(g.be->user, dc.vbuf);
        if (s_ic_hit && s_ic_cur && s_ic_cur->ibuf) g.be->vbuf_prefetch(g.be->user, s_ic_cur->ibuf);
    }
    if (__builtin_expect(s_dl_cost != 0, 0))   /* (fastdraw) pair memo (or the delta's take) / vertex-cache probe / fetched */
        s_dlc.vx[s_dl_path][s_dl_pv ? 0 : (s_ic_hit && dc.vbuf_hit) ? 1 : 2]++;
    DL_MARK(2);
    const u64 ds_t0 = eng_ds_enabled() ? eng_ds_now() : 0;
    u64 ds_m = ds_t0;   /* stage marks within the rest of sink_end */
#define DS_MARK(field) do { if (ds_t0) { const u64 _t = eng_ds_now(); ds.field += _t - ds_m; ds_m = _t; } } while (0)
    if (!dc.n_verts || !dc.fetch_ok) { eng_drop("fetch", prim); return; }

    int indexed = 0;
    u32 n_draw = dc.n_source_refs;
    if (rebuild) {
        if (!eng_topology_rebuild(prim, dc.refs_remapped, &indexed)) { eng_drop("rebuild", prim); return; }
        n_draw = indexed
            ? rsx_draw_engine_topology_index_count(prim, dc.n_source_refs,
                                                   dc.cuts, dc.n_cuts)
            : dc.n_source_refs - dc.n_source_refs % 3u;
    }
    if (!n_draw) { eng_drop("n_draw0", prim); return; }
    /* (fastdraw) PS3RECOMP_ENG_FASTDRAW: a draw whose state is all the previous
     * draw's, with resident vertices and indices, takes the short tail
     * (rsx_draw_fast.inc); verifying, the tail below runs and is compared */
    /* (dofov) not after a wide frame's composite: whether such a draw is pinned with the HUD or fills the
     * picture also depends on its vertices and constants (PS3RECOMP_WIDE_FILL), which the short tail does not see */
    /* (pcr) not a draw that took a material object: the short tail sends nothing the previous draw bound */
    if ((dl_use & DL_STATE) == DL_STATE && s_fd_on > 0 && !(s_wide_box && s_hud_after) && !s_mo_hit) {
        s_fdn.state++;
        if (indexed && fd_takes(n_draw)) {
            if (!s_fd_verify) { fd_draw(prim, topology, &layout, n_draw); return; }
            fdv_arm(topology, &layout, n_draw, 0);
        }
    }
    /* The cache hands over a buffer of unique vertices for an indexed draw;
     * one that ended up non-indexed needs dc.verts after all. */
    if (dc.raw && !indexed && dc.n_verts >= n_draw) s_raw_e[11]++;   /* (pcr) non-indexed, straight from the arrays */
    else if ((dc.vbuf_hit || dc.raw) && !indexed) {   /* (pcr) a raw draw short of vertices too: it left dc.verts unset */
        dc.raw = 0;
        dc_refs_fill();
        if (dc.plan_stale) {   /* (rsx-vtx) a PS3RECOMP_ENG_PAIR_MEMO hit skipped the plan */
            eng_plan_init(&dc.layout);
            rsx_vertex_fetch_plan_set_inline(&dc.fetch_plan, &g.rsx, NULL, 0);
            rsx_vertex_fetch_plan_prepare_ex(&dc.fetch_plan, dc.refs, dc.n_refs, 1);
            dc.plan_stale = 0;
        }
        if (!dc_reserve_verts((u64)dc.n_refs * dc.layout.stride) ||
            !rsx_vertex_fetch_all_ex(&dc.fetch_plan, dc.refs, dc.n_refs, dc.verts,
                                     dc.consecutive && eng_fetch_fast_on())) {
            eng_drop("fetch", prim); return; }
        dc.vbuf = 0; dc.vbuf_hit = 0;
    }

    rsx_be_render_state rs;
    if (dl_use & DL_RS) rs = s_dl.rs;
    else {
        rsx_draw_engine_decode_render_state(&g.rsx, &rs);
        if (dl) dl_rs_note(&rs, (dl_chk & DL_RS) != 0);
    }

    u32 targets[RSX_BE_MAX_COLOR_TARGETS];
    u32 n_targets;
    if (dl_use & DL_SURF) n_targets = dl_surf_take(targets);
    else {
        s_dl_bump_rec = dl; s_dl_nbumps = 0; s_dl_surf_fail = 0;
        n_targets = eng_current_target_set(targets);
        s_dl_bump_rec = 0;
    }
    if (!n_targets) { eng_drop("no_targets", prim); return; }
    const u32 target = targets[0];

    rsx_dsp_surface sf;
    rsx_dsp_viewport vp;
    u32 tkq, zslot;
    if (dl_use & DL_SURF) { sf = s_dl.sf; vp = s_dl.vpt; tkq = s_dl.tkq; zslot = s_dl.zslot; }
    else {
        rsx_dsp_get_surface(&g.rsx, &sf);
        if (__builtin_expect(s_prt.on, 0)) sf.zeta_offset = s_prt.zoff;   /* (post) */
        rsx_dsp_get_viewport(&g.rsx, &vp);
        /* PS3RECOMP_FX_RES: a scaled target's depth attachment is that much larger. */
        tkq = g.surfaces[target].kq > 4u ? g.surfaces[target].kq : 4u;
        zslot = eng_zdepth_get(sf.zeta_location, sf.zeta_offset,
                               eng_fxres_px(sf.clip_w, tkq), eng_fxres_px(sf.clip_h, tkq));
        if (dl) dl_surf_note(targets, n_targets, &sf, &vp, tkq, zslot, (dl_chk & DL_SURF) != 0);
    }

    /* Textures before any pipeline or target binding: a cache refresh can
     * replace a resource, and the backend is free to submit while doing it. */
    u32 textures[RSX_BE_MAX_TEXTURES];
    rsx_be_sampler_desc samplers[RSX_BE_MAX_TEXTURES];
    u32 vtextures[RSX_BE_MAX_VERTEX_TEXTURES];
    rsx_be_sampler_desc vsamplers[RSX_BE_MAX_VERTEX_TEXTURES];
    if (!(dl_use & DL_TEX)) {   /* (rnd1) taken whole from the last draw otherwise */
        memset(textures, 0, sizeof textures);
        memset(samplers, 0, sizeof samplers);
        memset(vtextures, 0, sizeof vtextures);
        memset(vsamplers, 0, sizeof vsamplers);
    }
    DS_MARK(ns_bind);   /* render state, targets, zeta: counted with binds */
    DL_MARK(3);
    u32 tex_mask;
    if (dl_use & DL_TEX) { dl_tex_take(textures, samplers, &tex_mask); DL_MARK(4); }
    else {
        tex_mask = sink_bind_textures(targets, n_targets, zslot,
                                      textures, samplers);
        DL_MARK(4);
        tex_mask = eng_depth_bounds_prepare(zslot, &rs, target, dc.n_verts, tex_mask, textures, samplers);
    }
    /* PS3RECOMP_ENG_TEXSTATE=1: for a full-screen draw (<= 4 vertices) into
     * a 1280-wide target, every enabled unit's raw state and the backend
     * handle it resolved to, once per fragment program -- which buffer a
     * composite really reads, by address, location, format and flags. */
    { static int on = -1; if (on < 0) on = getenv("PS3RECOMP_ENG_TEXSTATE") ? 1 : 0;
      if (on && n_targets && g.surfaces[targets[0]].w >= 1280 && dc.n_verts <= 4) {
          const eng_fp_memo* fpm = NULL;
          static u64 seen[64]; static u32 ns;
          const u64 fk = eng_guest_programs(NULL, &fpm) && fpm ? fpm->structural : 0;
          u32 k = 0; while (k < ns && seen[k] != fk) k++;
          if (k == ns && ns < 64) { seen[ns++] = fk;
              fprintf(stderr, "[texstate] fp=0x%016llX draw into 0x%08X (h%u) verts=%u\n",
                      (unsigned long long)fk, g.surfaces[targets[0]].offset, g.surfaces[targets[0]].handle, dc.n_verts);
              for (u32 u = 0; u < RSX_BE_MAX_TEXTURES; u++) {
                  rsx_dsp_texture t; rsx_dsp_get_texture(&g.rsx, u, &t);
                  if (!t.enabled) continue;
                  fprintf(stderr, "[texstate]   unit %2u -> h%-5u loc %u off 0x%08X fmt 0x%02X %ux%u mips %u pitch %u cube %u remap 0x%08X filter 0x%08X ctl0 0x%08X addr 0x%08X\n",
                          u, textures[u], t.location, t.offset, t.format, t.width, t.height, t.mipmaps, t.pitch,
                          t.cubemap, t.remap, t.filter, t.control0, t.wrap);
              } } } }

    eng_texwatch_draw(dc.n_verts, n_targets ? g.surfaces[targets[0]].offset : 0u);   /* (ice) */
    /* (ice064) PS3RECOMP_ENG_TEXSTATE_ALL=1 (diagnostic): for any draw, once per fragment program and set of
     * bound units (up to 400), every enabled unit's guest state, the cache entry behind it, and whether that
     * upload still matches guest memory: the stored content hash against one taken now ("STALE" when not). */
    { static int on = -1; if (on < 0) { const char* te = getenv("PS3RECOMP_ENG_TEXSTATE_ALL"); on = te ? (te[0] == '2' ? 2 : 1) : 0; }
      /* (2026-11-29) =2: silent until the toggle file (PS3_TOGGLE_FILE) says PS3_TEXALL_NOW=<n>; each new n starts a
       * fresh log of 400 -- armed from outside while the player looks at the thing (the cap filled at the spawn) */
      static int armed, arm_n; static u32 arm_frame = ~0u; int fresh = 0;
      if (on == 2 && g.frames != arm_frame) {
          arm_frame = g.frames;
          const int nv = ps3_toggle_get("PS3_TEXALL_NOW", 0);
          if (nv && nv != arm_n) { fresh = 1; fprintf(stderr, "[texall] armed (%d) at frame %u\n", nv, g.frames); }
          arm_n = nv; armed = nv != 0;
      }
      if (on == 1 || (on == 2 && armed)) {
          const eng_fp_memo* fpm = NULL;
          const u64 fk = eng_guest_programs(NULL, &fpm) && fpm ? fpm->structural : 0;
          u64 key = fk * 0x9E3779B97F4A7C15ull;
          u32 nen = 0, ncube = 0;
          for (u32 u = 0; u < RSX_BE_MAX_TEXTURES; u++) {
              rsx_dsp_texture t; rsx_dsp_get_texture(&g.rsx, u, &t);
              if (t.enabled) { key = (key ^ ((u64)t.offset << 8 | t.format | (u64)u << 40)) * 0x100000001B3ull; nen++; ncube += t.cubemap != 0; }
          }
          /* only materials shaped like the ice (an ambient cube and 5+ units): the cap filled in the menus */
          static u64 seen[400]; static u32 ns;
          if (fresh) ns = 0;
          u32 k = 0; while (k < ns && seen[k] != key) k++;
          if (nen >= 5 && ncube && k == ns && ns < 400) { seen[ns++] = key;
              fprintf(stderr, "[texall] frame %u fp=0x%016llX into 0x%08X verts=%u sampled 0x%04X bound:", g.frames, (unsigned long long)fk,
                      n_targets ? g.surfaces[targets[0]].offset : 0u, dc.n_verts, fpm ? fpm->sampled_units : 0u);
              for (u32 u = 0; u < RSX_BE_MAX_TEXTURES; u++) if (textures[u]) fprintf(stderr, " %u=h%u", u, textures[u]);
              fprintf(stderr, "\n");
              for (u32 u = 0; u < RSX_BE_MAX_TEXTURES; u++) {
                  rsx_dsp_texture t; rsx_dsp_get_texture(&g.rsx, u, &t);
                  if (!t.enabled) continue;
                  const eng_texture* e = NULL;
                  for (u32 i = 0; i < g.n_textures; i++)
                      if (g.textures[i].handle && g.textures[i].location == t.location && g.textures[i].offset == t.offset &&
                          g.textures[i].format == t.format) { e = &g.textures[i]; break; }
                  u64 now_h = 0; int readable = 0;
                  if (e && e->span) now_h = eng_texture_content_hash(t.location, t.offset, e->span, &readable);
                  fprintf(stderr, "[texall]   unit %2u -> h%-5u loc %u off 0x%08X fmt 0x%02X %ux%u mips %u pitch %u cube %u remap 0x%08X"
                                  " | cache %s h%u span %u hash %016llX now %016llX%s wt %u mod %u hashed@%u full@%u\n",
                          u, textures[u], t.location, t.offset, t.format, t.width, t.height, t.mipmaps, t.pitch, t.cubemap, t.remap,
                          e ? "hit" : "none", e ? e->handle : 0u, e ? e->span : 0u,
                          (unsigned long long)(e ? e->content_hash : 0), (unsigned long long)now_h,
                          e && readable && now_h != e->content_hash ? " STALE" : "",
                          e ? e->wt_ok : 0u, e ? e->modded : 0u, e ? e->last_hash_frame : 0u, e ? e->last_full_frame : 0u);
                  if (!textures[u]) {   /* (2026-11-29 ice) an empty unit: the targets at its address, the filter, fb fetch */
                      fprintf(stderr, "[texall]     empty: filter %d fbf_cand 0x%X fbf_applied 0x%X targets of this draw:",
                              eng_surface_maybe(t.location, t.offset), (unsigned)s_fbf.cand, (unsigned)s_fbf.applied);
                      for (u32 k = 0; k < n_targets; k++) fprintf(stderr, " 0x%08X", g.surfaces[targets[k]].offset);
                      fprintf(stderr, " | surfaces here:");
                      for (u32 i = 0; i < g.n_surfaces; i++)
                          if (g.surfaces[i].location == t.location && g.surfaces[i].offset == t.offset)
                              fprintf(stderr, " [slot %u h%u %ux%u stamp %u]", i, g.surfaces[i].handle, g.surfaces[i].w, g.surfaces[i].h,
                                      g.surfaces[i].stamp);
                      fprintf(stderr, " | zdepths here:");
                      for (u32 i = 0; i < g.n_zdepths; i++)
                          if (g.zdepths[i].location == t.location && g.zdepths[i].offset == t.offset)
                              fprintf(stderr, " [z%u h%u %ux%u written %d]", i, g.zdepths[i].handle, g.zdepths[i].w, g.zdepths[i].h,
                                      g.zdepths[i].had_write);
                      fprintf(stderr, "\n");
                  }
              } } } }

    /* PS3RECOMP_ENG_SKIP_FP=<hex>[,<hex>...]: drop draws whose fragment
     * program has that structural hash (TEXSTATE's fp=). Pipeline numbers
     * drift between runs with asset streaming; the hash does not. */
    { static u64 skipfp[32]; static int nskip = -1;
      /* Re-read when PS3_TOGGLE_FILE changes the list (eng_skip_fp_set). */
      if (__builtin_expect(nskip < 0 || __atomic_load_n(&s_skip_fp_dirty, __ATOMIC_RELAXED), 0)) {
          if (nskip < 0) ps3_toggle_watch(PS3T_ENG_SKIP_FP, eng_skip_fp_set);
          __atomic_store_n(&s_skip_fp_dirty, 0, __ATOMIC_RELAXED);
          char buf[PS3_TOGGLE_STR]; const char* e = ps3_toggle_str(PS3T_ENG_SKIP_FP, buf, sizeof buf);
          nskip = 0;
          while (e && *e && nskip < 32) { skipfp[nskip++] = strtoull(e, (char**)&e, 16); if (*e == ',') e++; else break; } }
      if (nskip) { const eng_fp_memo* fpm = NULL;
          const u64 fk = eng_guest_programs(NULL, &fpm) && fpm ? fpm->structural : 0;
          for (int k = 0; k < nskip; k++) if (fk && skipfp[k] == fk) return; } }

    u32 vtex_mask;
    /* (S1) the previous draw's, before the notes below ((pcr) a material object replaced s_dl's at dl_begin) */
    const u32 fdx_vtex0 = s_mo_hit ? s_mo_prev_vtex : s_dl.vtex_mask, fdx_pipe0 = s_mo_hit ? s_mo_prev_pipe : s_dl.pipeline;
    if (dl_use & DL_TEX) {
        memcpy(vtextures, s_dl.vtextures, sizeof vtextures);
        memcpy(vsamplers, s_dl.vsamplers, sizeof vsamplers);
        vtex_mask = s_dl.vtex_mask;
    } else {
        const u32 vreq = eng_vtex_mask();
        vtex_mask = sink_bind_vertex_textures(vreq, vtextures,
                                              vsamplers);
        if (dl) dl_tex_note(textures, samplers, tex_mask, vtextures, vsamplers, vtex_mask,
                            vtex_mask == vreq, (dl_chk & DL_TEX) != 0);
    }

    /* A guest program pair that will not translate has no fallback: the draw
     * is dropped, as the reference engine drops it. Substituting the built-in
     * program would draw the geometry in the wrong colours, which is harder to
     * see than a missing object and hides the translation failure. */
    DS_MARK(ns_tex);
    DL_MARK(5);
    int pipeline_is_fixed = 1;
    u32 pipeline;
    if (dl_use & DL_PIPE) {
        pipeline = s_dl.pipeline; pipeline_is_fixed = s_dl.pipe_fixed;
        s_fbf.applied = s_dl.fbf_applied; g.fp_constants = s_dl.fp_constants;
    } else {
        pipeline = eng_pipeline_get(&layout, &rs,
                                    eng_surface_format(sf.color_format),
                                    n_targets, &pipeline_is_fixed);
        if (dl) dl_pipe_note(pipeline, pipeline_is_fixed, (dl_chk & DL_PIPE) != 0);
    }
    if (!pipeline) { eng_drop("pipeline", prim); return; }
    eng_fbf_fallback(textures);   /* PS3RECOMP_ENG_FBFETCH */
    /* (S1) PS3RECOMP_ENG_TEXFAST: a texture-change draw (programs, render state, targets reused; units and pipeline
     * found above) with resident vertices and plain units takes the short tail with its textures (rsx_draw_fast.inc) */
    /* (pcr) a kind-1 material object (the previous draw's programs, the object's textures and pipeline) is such a
     * texture-change draw too */
    if (dl && (dl_use | dl_chk) & DL_PROG && (dl_use | dl_chk) & DL_RS && (dl_use | dl_chk) & DL_SURF &&
        (!((dl_use | dl_chk) & DL_TEX) || s_mo_hit == 1) && s_mo_hit != 2 && s_fd_on > 0 &&
        !(s_wide_box && s_hud_after) && eng_texfast_on()) {
        if (!s_dl.tex_ok || vtex_mask || fdx_vtex0) g_eng_fd_tex[5]++;
        else if (!indexed || !fd_takes(n_draw)) g_eng_fd_tex[6]++;
        else {
            s_fdx.tex = textures; s_fdx.samp = samplers; s_fdx.mask = tex_mask;
            s_fdx.pipeline = pipeline; s_fdx.pipe_send = pipeline != fdx_pipe0;
            DL_MARK(6);   /* the pipeline stage ends here too */
            if (!s_fd_verify) { fd_draw_ex(prim, topology, &layout, n_draw, 1); return; }
            fdv_arm(topology, &layout, n_draw, 1);
        }
    }
    DS_MARK(ns_pipe);
    DL_MARK(6);
    /* PS3RECOMP_ENG_REGDUMP_PIPE=<p>[,<p>..]: the whole RSX register file (the
     * non-zero words) at the first draw of each listed pipeline, so two passes
     * can be diffed register by register -- which state a pass sets that the
     * engine may not honour (a mirrored render target, a clip plane). */
    { static const char* rd = (const char*)-1; static u32 done_mask;
      if (rd == (const char*)-1) rd = getenv("PS3RECOMP_ENG_REGDUMP_PIPE");
      if (rd) {
          const char* q = rd; int idx = 0, hit = -1;
          while (*q) { char* e; long v = strtol(q, &e, 10); if (e == q) break;
                       if (v == (long)pipeline) { hit = idx; break; } idx++; q = *e == ',' ? e + 1 : e; }
          if (hit >= 0 && hit < 32 && !(done_mask & (1u << hit))) {
              done_mask |= 1u << hit;
              const eng_fp_memo* fpm = NULL;
              const u64 fk = eng_guest_programs(NULL, &fpm) && fpm ? fpm->structural : 0;
              fprintf(stderr, "[regdump] p=%u fp=0x%016llX frame=%u begin\n", pipeline, (unsigned long long)fk, g.frames);
              for (u32 a = 0; a < RSX_DSP_NUM_REGS; a++) {
                  const u32 v = g.rsx.regs[a];
                  if (v) fprintf(stderr, "[regdump] p=%u 0x%04X=0x%08X\n", pipeline, a * 4u, v);
              }
              fprintf(stderr, "[regdump] p=%u end\n", pipeline);
          } } }
    /* PS3RECOMP_ENG_TEXSTATE_PIPE=<p>: the texture registers of every enabled
     * unit of draws through that pipeline, once per fragment program, with
     * the border colour (SET_TEXTURE_BORDER_COLOR, 0x1A1C + 0x20*unit) that
     * wrap mode BORDER returns outside 0..1. */
    { static long tp = -2; if (tp == -2) { const char* e = getenv("PS3RECOMP_ENG_TEXSTATE_PIPE"); tp = e ? strtol(e, 0, 10) : -1; }
      if (tp >= 0 && pipeline == (u32)tp) {
          const eng_fp_memo* fpm = NULL;
          static u64 seen[16]; static u32 ns;
          const u64 fk = eng_guest_programs(NULL, &fpm) && fpm ? fpm->structural : 0;
          u32 k = 0; while (k < ns && seen[k] != fk) k++;
          if (k == ns && ns < 16) { seen[ns++] = fk;
              fprintf(stderr, "[texstate] p=%u fp=0x%016llX verts=%u\n", pipeline, (unsigned long long)fk, dc.n_verts);
              for (u32 u = 0; u < RSX_BE_MAX_TEXTURES; u++) {
                  rsx_dsp_texture t; rsx_dsp_get_texture(&g.rsx, u, &t);
                  if (!t.enabled) continue;
                  fprintf(stderr, "[texstate]   unit %2u -> h%-5u loc %u off 0x%08X fmt 0x%02X %ux%u mips %u pitch %u cube %u remap 0x%08X filter 0x%08X ctl0 0x%08X addr 0x%08X border 0x%08X dim %u depth %u (FORMAT 0x%08X CTL3 0x%08X)\n",
                          u, textures[u], t.location, t.offset, t.format, t.width, t.height, t.mipmaps, t.pitch,
                          t.cubemap, t.remap, t.filter, t.control0, t.wrap, rsx_dsp_reg(&g.rsx, 0x1A1Cu + 0x20u * u),
                          (rsx_dsp_reg(&g.rsx, 0x1A04u + 0x20u * u) >> 4) & 0xFu, rsx_dsp_reg(&g.rsx, 0x1840u + 4u * u) >> 20,
                          rsx_dsp_reg(&g.rsx, 0x1A04u + 0x20u * u), rsx_dsp_reg(&g.rsx, 0x1840u + 4u * u));
              } } } }
    /* PS3RECOMP_ENG_TEXRAW_FP=<hex>:<unit>:<dir>: the guest bytes of the texture
     * bound on <unit> for draws of that fragment program, raw (before any
     * decode), once per distinct texture offset (first 16), with its registers
     * in <dir>/index.txt -- data for an offline check of how a program reads
     * a lookup texture (the occlusion volumes' 8x8x8 cone LUTs). */
    { static u64 rfp; static long runit = -1; static char rdir[400]; static int rinit;
      static u32 rseen[16]; static u32 rn;
      if (!rinit) { rinit = 1; const char* e = getenv("PS3RECOMP_ENG_TEXRAW_FP");
          if (e) { char* d; rfp = strtoull(e, &d, 16);
                   if (*d == ':') runit = strtol(d + 1, &d, 10);
                   if (*d == ':') snprintf(rdir, sizeof rdir, "%s", d + 1); } }
      if (rfp && runit >= 0 && runit < (long)RSX_BE_MAX_TEXTURES && rn < 16 && rdir[0]) {
          const eng_fp_memo* fpm = NULL;
          if (eng_guest_programs(NULL, &fpm) && fpm && fpm->structural == rfp) {
              rsx_dsp_texture t; rsx_dsp_get_texture(&g.rsx, (u32)runit, &t);
              const u32 key = t.offset ^ (t.location << 31);
              u32 k = 0; while (k < rn && rseen[k] != key) k++;
              if (k == rn && t.width && t.height) {
                  rseen[rn++] = key;
                  const u32 depth = (t.dimension == 3 && !t.cubemap && t.depth) ? t.depth : 1u;
                  const u32 span = depth > 1 ? eng_texture_span_3d(t.format, t.width, t.height, depth, t.mipmaps, t.pitch)
                                             : eng_texture_span(t.format, t.width, t.height, t.mipmaps, t.pitch, (int)t.cubemap);
                  const u8* src = span ? eng_guest_ptr(NULL, t.location, t.offset, span) : NULL;
                  char path[512]; snprintf(path, sizeof path, "%s/tex%02u.bin", rdir, rn - 1);
                  FILE* f = src ? fopen(path, "wb") : NULL;
                  if (f) { fwrite(src, 1, span, f); fclose(f); }
                  snprintf(path, sizeof path, "%s/index.txt", rdir);
                  FILE* ix = fopen(path, "a");
                  if (ix) { fprintf(ix, "tex%02u loc %u off 0x%08X fmt 0x%02X %ux%u depth %u dim %u mips %u pitch %u remap 0x%08X filter 0x%08X addr 0x%08X ctl0 0x%08X border 0x%08X span %u frame %u\n",
                                    rn - 1, t.location, t.offset, t.format, t.width, t.height, depth, t.dimension, t.mipmaps,
                                    t.pitch, t.remap, t.filter, t.wrap, t.control0, rsx_dsp_reg(&g.rsx, 0x1A1Cu + 0x20u * (u32)runit),
                                    span, g.frames); fclose(ix); }
              } } } }
    /* PS3RECOMP_ENG_DUMPTEX_FP=<hex>:<unit>:<sec>:<path>: once, at the first
     * draw of that fragment program <sec> seconds after its first draw, read
     * the texture bound on <unit> back (8-bit RGBA only) to <path>.ppm and
     * <path>.a.ppm -- the backend's DUMPTEX by p= number, keyed on the
     * program hash that survives streaming order. */
    { static u64 dfp; static long dunit, dsec; static char dpath[512]; static int dinit, ddone;
      if (!dinit) { dinit = 1; const char* e = getenv("PS3RECOMP_ENG_DUMPTEX_FP");
          if (e) { char* d; dfp = strtoull(e, &d, 16);
                   if (*d == ':') dunit = strtol(d + 1, &d, 10);
                   if (*d == ':') dsec = strtol(d + 1, &d, 10);
                   if (*d == ':') snprintf(dpath, sizeof dpath, "%s", d + 1); } }
      if (dfp && !ddone && dunit >= 0 && dunit < (long)RSX_BE_MAX_TEXTURES && g.be->readback) {
          const eng_fp_memo* fpm = NULL;
          if (eng_guest_programs(NULL, &fpm) && fpm && fpm->structural == dfp) {
              static unsigned long long t0; extern unsigned long long ps3_ms_now(void);
              if (!t0) t0 = ps3_ms_now();
              rsx_dsp_texture t; rsx_dsp_get_texture(&g.rsx, (u32)dunit, &t);
              if (ps3_ms_now() - t0 >= (unsigned long long)dsec * 1000ull && textures[dunit] && t.width && t.height) {
                  ddone = 1;
                  const u32 tw = t.width, th = t.height;
                  u8* px = (u8*)malloc((size_t)tw * th * 4);
                  if (px) {
                      pcd_be()->readback(g.be->user, textures[dunit], 0, 0, tw, th, px, tw * 4);
                      char name[600]; snprintf(name, sizeof name, "%s.ppm", dpath);
                      FILE* f = fopen(name, "wb");
                      snprintf(name, sizeof name, "%s.a.ppm", dpath);
                      FILE* fa = fopen(name, "wb");
                      if (f)  fprintf(f,  "P6 %u %u 255\n", tw, th);
                      if (fa) fprintf(fa, "P6 %u %u 255\n", tw, th);
                      for (u32 i = 0; i < tw * th; i++) {
                          const u8 aaa[3] = { px[i * 4 + 3], px[i * 4 + 3], px[i * 4 + 3] };
                          if (f)  fwrite(px + i * 4, 1, 3, f);
                          if (fa) fwrite(aaa, 1, 3, fa);
                      }
                      if (f) fclose(f); if (fa) fclose(fa);
                      free(px);
                      fprintf(stderr, "[rsx engine] dumptex_fp %016llx unit %ld h%u %ux%u -> %s.ppm\n",
                              (unsigned long long)dfp, dunit, textures[dunit], tw, th, dpath);
                  } } } } }
    /* PS3RECOMP_ENG_MRTLOG=1: each distinct (pipeline, targets, COLOR_MASK,
     * COLOR_MASK_MRT 0x0370, BLEND_ENABLE, BLEND_ENABLE_MRT 0x036C) once --
     * whether an MRT pass gives its extra targets their own mask/blend. */
    /* =2 also logs single-target passes, and every line names each target's
     * guest offset, the engine surface (handle, size) it resolved to and the
     * surface format -- who writes which channel of which G-buffer plane. */
    { static int on = -1; if (on < 0) { const char* e = getenv("PS3RECOMP_ENG_MRTLOG"); on = e ? atoi(e) : 0; }
      /* =3: also one line per frame that had multi-target draws, with the
       * count -- when the title renders its G-buffer at all. */
      if (on >= 3 && n_targets > 1) {
          static u32 mf_last = ~0u, mf_n, mf_lines;
          if (g.frames != mf_last) {
              if (mf_n && mf_lines++ < 4000) fprintf(stderr, "[mrtf] frame=%u multi_draws=%u\n", mf_last, mf_n);
              mf_last = g.frames; mf_n = 0;
          }
          mf_n++;
      }
      if (on && (n_targets > 1 || on >= 2)) {
          static u64 seen[2048]; static u32 ns;
          const u32 cm = rsx_dsp_reg(&g.rsx, 0x0324), cmm = rsx_dsp_reg(&g.rsx, 0x0370);
          const u32 be = rsx_dsp_reg(&g.rsx, 0x0310), bem = rsx_dsp_reg(&g.rsx, 0x036C);
          rsx_dsp_surface msf; rsx_dsp_get_surface(&g.rsx, &msf);
          u64 key = ((u64)pipeline << 40) ^ ((u64)n_targets << 36) ^ ((u64)cmm << 16) ^ ((u64)bem << 8) ^ (be & 1) ^ ((u64)cm * 0x9E3779B1u << 1);
          for (u32 t = 0; t < n_targets; t++) key = key * 1099511628211ull ^ g.surfaces[targets[t]].offset;
          key = key * 1099511628211ull ^ msf.color_target;
          u32 k = 0; while (k < ns && seen[k] != key) k++;
          if (k == ns && ns < 2048) { seen[ns++] = key;
              char tl[256]; int tn = 0; tl[0] = 0;
              for (u32 t = 0; t < n_targets && tn < (int)sizeof tl - 48; t++) {
                  const eng_surface* es = &g.surfaces[targets[t]];
                  tn += snprintf(tl + tn, sizeof tl - tn, " %c=0x%08X/h%u/%ux%u", 'A' + (int)t, es->offset, es->handle, es->w, es->h);
              }
              /* rt_en is the raw SET_SURFACE_COLOR_TARGET; the four guest
               * offsets/locations say which of the targets it names the
               * engine did not resolve (same address twice, or absent). */
              fprintf(stderr, "[mrt] frame=%u p=%u targets=%u rt_en=0x%02X fmt=%u clip=%ux%u offs=%X/%X/%X/%X locs=%u%u%u%u cmask=0x%08X cmask_mrt=0x%04X blend=%u blend_mrt=0x%X%s\n",
                      g.frames, pipeline, n_targets, msf.color_target, msf.color_format, msf.clip_w, msf.clip_h,
                      msf.color_offset[0], msf.color_offset[1], msf.color_offset[2], msf.color_offset[3],
                      msf.color_location[0], msf.color_location[1], msf.color_location[2], msf.color_location[3],
                      cm, cmm, be & 1, bem, tl); } } }

    /* PS3RECOMP_ENG_ICACHE: the rebuilt list is resident (dc_fetch). */
    const u32 ic_buf = (s_ic_hit && indexed && dc.vbuf && s_ic_cur && s_ic_cur->n_draw == n_draw)
                     ? s_ic_cur->ibuf : 0u;
    if (s_ic_hit && !ic_buf) {   /* cannot happen: the entry was made from this same state */
        static int n; if (PS3_LOG_FIRST(n, 4))
            fprintf(stderr, "[rsx engine] index cache: entry disagrees with the draw (n %u vs %u) -- dropped\n",
                    n_draw, s_ic_cur ? s_ic_cur->n_draw : 0u);
        if (s_ic_cur) eng_ic_drop(s_ic_cur);
        eng_drop("icache", prim); return;
    }
    if (indexed && !ic_buf && !(arcs && g.be->draw_arcs)) {
        if (!dc_reserve_indices(n_draw)) { eng_drop("reserve_indices", prim); return; }
        rsx_draw_engine_write_topology_indices(
            prim, dc.n_source_refs, dc.cuts, dc.n_cuts,
            dc.refs_remapped ? (dc.pre_map ? dc.pre_map : dc.ref_remap.occurrence_to_unique) : NULL,
            g.indices);
        if (s_ic_cur && dc.vbuf) eng_ic_after_draw(s_ic_cur, s_ic_cur_content, n_draw);
    }

    /* The transform constant block, then the viewport epilogue the vertex
     * program's tail multiplies by: RSX window coordinates mapped into the
     * host's clip space (rsx_live_draw.c:6143-6156). */
    const float W = sf.clip_w ? (float)sf.clip_w : (float)g.width;
    const float H = sf.clip_h ? (float)sf.clip_h : (float)g.height;
    float xf[8] = { 1, 1, 1, 0, 0, 0, 0, 0 };
    if (vp.scale[0] != 0.0f || vp.translate[0] != 0.0f) {
        /* As RPCS3's Vulkan backend (fill_scale_offset_data, flip_y=false):
         * the window origin does not enter the position transform -- only
         * WPOS (see fp_alpha) -- and FRONT_FACE maps directly. */
        xf[0] = vp.scale[0] / (W * 0.5f);
        xf[1] = -(vp.scale[1] / (H * 0.5f));
        xf[2] = vp.scale[2];
        xf[4] = (vp.translate[0] - W * 0.5f) / (W * 0.5f);
        xf[5] = -((vp.translate[1] - H * 0.5f) / (H * 0.5f));
        xf[6] = vp.translate[2];
    }
    if ((g.be->get_jitter || g.be->set_camera) && s_up_gate_tmp) eng_jitter_xf(xf, &rs, targets, n_targets);   /* [up] PS3RECOMP_UP_JITTER, PS3_UP_CAMERA */
    /* Only the rows the program reads go to the GPU when the backend can
     * take a range: copying all 512 rows twice per draw was ~240 MB of
     * memcpy per world frame in inFamous (T-0016). */
    /* PS3RECOMP_ENG_VPC_FULL=1: always upload the whole block (A/B, bisect). */
    static int vpc_force_full = -1;
    if (vpc_force_full < 0) vpc_force_full = getenv("PS3RECOMP_ENG_VPC_FULL") ? 1 : 0;
    const int vpc_range = g.be->bind_vs_constants_range && !g.vpc_full && !vpc_force_full;
    if (!vpc_range) {
        if (ds_t0 && !memcmp(g.vp_cb, g.rsx.constants, RSX_DSP_NUM_CONSTANTS * 16u)) ds.cb_same++;
        memcpy(g.vp_cb, g.rsx.constants, RSX_DSP_NUM_CONSTANTS * 16u);
        memcpy(g.vp_cb + RSX_DSP_NUM_CONSTANTS * 16u, xf, sizeof xf);
    }
    eng_constlog_draw(sf.color_offset[0], sf.clip_w, sf.clip_h, n_draw, indexed);

    /* The buffered fragment constants, then fp_alpha: the layout
     * rsx_fp_decompile_buffered_ex compiled the shader against. */
    const u32 nslots = g.fp_constants->count ? g.fp_constants->count : 1u;
    /* + fp_dbounds after fp_alpha for a depth-bounded draw. */
    const u32 fp_bytes = (nslots + (s_dbz.unit ? 2u : 1u)) * 16u;
    if (g.fp_cb_cap < fp_bytes) {
        u8* n = (u8*)realloc(g.fp_cb, fp_bytes);
        if (!n) { eng_drop("n0", prim); return; }
        g.fp_cb = n;
        g.fp_cb_cap = fp_bytes;
    }
    memset(g.fp_cb, 0, fp_bytes);
    if (g.fp_constants->count)
        memcpy(g.fp_cb, g.fp_constants->values, g.fp_constants->count * 16u);
    /* PS3RECOMP_ENG_FPK_PIPE=<p>: the fragment constants each draw through
     * pipeline <p> (pass-log p= number) receives, first N draws per 600
     * frames (PS3RECOMP_ENG_FPK_N, default 8) -- tells "the shader math is
     * wrong" from "it was handed zeros". PS3RECOMP_ENG_FPK_AFTER=<sec> waits
     * that long after the pipeline's first draw (a scene, not the boot), and
     * the vertex constants the program reads ([vpk]) come with each dump. */
    { static long fpk = -2; static u32 fpk_n; static long after; static u64 fpk_fp;
      if (fpk == -2) { const char* e = getenv("PS3RECOMP_ENG_FPK_PIPE"); fpk = e ? strtol(e, 0, 10) : -1;
                       const char* c = getenv("PS3RECOMP_ENG_FPK_N"); fpk_n = c ? (u32)atoi(c) : 8u;
                       const char* a = getenv("PS3RECOMP_ENG_FPK_AFTER"); after = a ? strtol(a, 0, 10) : 0;
                       /* PS3RECOMP_ENG_FPK_FP=<hex>: by fragment program hash instead of p= */
                       const char* h = getenv("PS3RECOMP_ENG_FPK_FP"); fpk_fp = h ? strtoull(h, 0, 16) : 0;
                       if (fpk_fp) fpk = 0x7FFFFFFFL; }
      int fpk_hit = fpk >= 0 && pipeline == (u32)fpk;
      if (fpk_fp) { const eng_fp_memo* fpm = NULL;
          fpk_hit = eng_guest_programs(NULL, &fpm) && fpm && fpm->structural == fpk_fp; }
      if (fpk_hit) {
          static u32 n, win = ~0u; static unsigned long long t0;
          extern unsigned long long ps3_ms_now(void);
          if (!t0) t0 = ps3_ms_now();
          if (g.frames / 600 != win) { win = g.frames / 600; n = 0; }
          if (ps3_ms_now() - t0 >= (unsigned long long)after * 1000ull && n++ < fpk_n) {
              const float* k = (const float*)g.fp_cb;
              fprintf(stderr, "[fpk] p=%u frame=%u draw=%u n=%u consts=%u fp=%u:0x%08X\n", pipeline,
                      g.frames, g.guest_draws, n_draw, g.fp_constants->count,
                      rsx_dsp_reg(&g.rsx, 0x08E4) & 3u, rsx_dsp_reg(&g.rsx, 0x08E4) & ~3u);
              for (u32 q = 0; q < g.fp_constants->count; q++)
                  fprintf(stderr, "[fpk]   k[%2u] = (%g %g %g %g)\n", q,
                          k[q * 4], k[q * 4 + 1], k[q * 4 + 2], k[q * 4 + 3]);
              for (u32 c = g.vpc_lo; c < g.vpc_lo + g.vpc_n && c < RSX_DSP_NUM_CONSTANTS; c++) {
                  float v[4]; memcpy(v, g.rsx.constants[c], sizeof v);
                  if (!(v[0] != 0.0f || v[1] != 0.0f || v[2] != 0.0f || v[3] != 0.0f)) continue;
                  fprintf(stderr, "[vpk]   c[%3u] = (%g %g %g %g)\n", c, v[0], v[1], v[2], v[3]);
              }
          }
      } }
    /* PS3RECOMP_ENG_VPC_WATCH=<p>:<c>: how often draws through pipeline <p>
     * run with vertex constant <c> all zero, per 600 frames -- a state
     * register that is sometimes unset at draw time is a FIFO ordering or
     * sync problem, not a shader one. */
    { static long wp = -2, wc; static u32 zero, total, win = ~0u;
      if (wp == -2) { const char* e = getenv("PS3RECOMP_ENG_VPC_WATCH"); wp = -1;
          if (e) { char* d; wp = strtol(e, &d, 10); wc = (*d == ':') ? strtol(d + 1, 0, 10) : 0; } }
      if (wp >= 0 && pipeline == (u32)wp && wc >= 0 && wc < RSX_DSP_NUM_CONSTANTS) {
          float v[4]; memcpy(v, g.rsx.constants[wc], sizeof v);
          total++; if (v[0] == 0.0f && v[1] == 0.0f && v[2] == 0.0f && v[3] == 0.0f) { zero++;
              static u32 said; if (said++ < 40)
                  fprintf(stderr, "[vpcwatch] ZERO c[%ld] at frame %u draw %u (pipeline %ld)\n", wc, g.frames, g.guest_draws, wp); }
          if (g.frames / 600 != win) { if (win != ~0u)
              fprintf(stderr, "[vpcwatch] p=%ld c[%ld] zero at %u of %u draws (frames %u..%u)\n", wp, wc, zero, total, win * 600, g.frames);
              win = g.frames / 600; zero = total = 0; } } }
    { float* alpha = (float*)(g.fp_cb + nslots * 16u);
      alpha[0] = rsx_fp_alpha_ref(rs.alpha_ref_raw, rs.alpha_ref_format);
      /* WPOS y = pos.y * alpha[1] + alpha[2]: SHADER_WINDOW (0x1D88) bits
       * 0..11 height, bit 12 origin (1 = bottom: y counts up from the
       * bottom row). */
      const u32 win = rsx_dsp_reg(&g.rsx, 0x1D88);
      const int bottom = (win >> 12) & 1;
      alpha[1] = bottom ? -1.0f : 1.0f;
      alpha[2] = bottom ? (float)(win & 0xFFFu) : 0.0f;
      alpha[3] = rsx_fp_wpos_inv_y();   /* [live] the WPOS / DDX / DDY scale (rsx_fp_set_wpos_live) */
      if (s_dbz.unit) { alpha[4] = s_dbz.mn; alpha[5] = s_dbz.mx; alpha[6] = alpha[7] = 0.0f; } }

    /* PS3RECOMP_ENG_OCCDUMP=<sec>:<dir>[:<hex>,<hex>..]: DIAGNOSTIC for the
     * occlusion volumes (default programs 5f740845528b0e62 props and
     * 7875289ea6b856a6 characters). In one frame, <sec> seconds after their
     * first draw: the render target's bytes before every volume draw and
     * after the last one (rt_NNN.rgba), the depth snapshot and normals they
     * sample (unit0.rgba / unit1.rgba), each cone LUT raw (lut_<off>.bin) and
     * every draw's constants and state (draws.txt) -- so the per-draw alpha
     * the GPU produced can be checked against the program's math offline.
     * Every dump flushes and waits: one frame, debugging only.
     * PS3RECOMP_ENG_OCCDUMP_TRIGGER=<file>: instead of the timer, dump the next
     * frame each time <file> appears (it is removed), into <dir>/dNN -- for a
     * windowed session at the spot that looks wrong (tools/play_dump.sh). */
    { static int oinit; static u64 ofp[4] = { 0x5f740845528b0e62ull, 0x7875289ea6b856a6ull }; static int nofp = 2;
      static long osec = -1; static char odir[400]; static unsigned long long ot0;
      static u32 oframe = ~0u, on_draw, olast_h, olast_w, olast_hh; static int ostate; /* 0 wait, 1 capturing, 2 done */
      static u32 oluts[64], nluts; static int odone_u[16]; static char ocur[460]; static u32 ondump; static u32 ounits = 3;
      static const char* otrig;
      if (!oinit) { oinit = 1; const char* e = getenv("PS3RECOMP_ENG_OCCDUMP");
          otrig = getenv("PS3RECOMP_ENG_OCCDUMP_TRIGGER");
          /* PS3RECOMP_ENG_OCCDUMP_UNITS=<hex mask>: which texture units of the
           * listed programs to read back (default 3: depth snapshot, normals);
           * only 8-bit ARGB images (a cube or another format is skipped). With
           * the composite's hash (f384f111ad5956ba) and 0x3F, every input of
           * the lighting composite in one frame. */
          { const char* m = getenv("PS3RECOMP_ENG_OCCDUMP_UNITS"); if (m) ounits = (u32)strtoul(m, 0, 16); }
          if (e) { char* d; osec = strtol(e, &d, 10);
                   if (*d == ':') { const char* p = d + 1; const char* c = strchr(p, ':');
                       size_t n = c ? (size_t)(c - p) : strlen(p); if (n >= sizeof odir) n = sizeof odir - 1;
                       memcpy(odir, p, n); odir[n] = 0;
                       if (c) { nofp = 0; c++; while (*c && nofp < 4) { ofp[nofp++] = strtoull(c, (char**)&c, 16); if (*c == ',') c++; else break; } } } } }
      if (!ocur[0] && odir[0]) snprintf(ocur, sizeof ocur, "%s", odir);
      if ((osec >= 0 || otrig) && odir[0] && (ostate < 2 || otrig) && g.be->readback && g.be->submit_and_wait) {
          if (otrig && ostate == 2) ostate = 0;   /* ready for the next trigger */
          const u64 fk = eng_current_fp_structural();
          int vol = 0; for (int k = 0; k < nofp; k++) if (fk && fk == ofp[k]) vol = 1;
          extern unsigned long long ps3_ms_now(void);
          if (vol && !ot0) ot0 = ps3_ms_now();
          char path[512];
          /* PS3RECOMP_ENG_OCCDUMP_SPAN=1: the listed programs' draws are
           * spread over the frame (the sun mask: one draw after each shadow
           * cascade), so the dump goes on to the frame's end, and the first
           * other draw after each listed one dumps the target as that draw
           * left it (rt_NNN_after.rgba, NNN = the listed draw). */
          static int ospan = -1, olastvol;
          if (ospan < 0) { const char* e = getenv("PS3RECOMP_ENG_OCCDUMP_SPAN"); ospan = e ? atoi(e) : 0; }
          if (ospan && ostate == 1 && !vol && olastvol && g.frames == oframe && olast_h) {
              u8* px = (u8*)malloc((size_t)olast_w * olast_hh * 4);
              if (px) { pcd_be()->submit_and_wait(g.be->user, RSX_BE_FLUSH_GUEST_REFERENCE);
                  pcd_be()->readback(g.be->user, olast_h, 0, 0, olast_w, olast_hh, px, olast_w * 4);
                  snprintf(path, sizeof path, "%s/rt_%03u_after.rgba", ocur, on_draw - 1u);
                  FILE* f = fopen(path, "wb"); if (f) { fwrite(px, 1, (size_t)olast_w * olast_hh * 4, f); fclose(f); }
                  free(px); }
          }
          if (!vol) olastvol = 0;
          /* the frame ended, or a non-volume draw follows the volumes: final dump */
          if (ostate == 1 && ((!vol && !ospan) || g.frames != oframe) && olast_h) {
              u8* px = (u8*)malloc((size_t)olast_w * olast_hh * 4);
              if (px) { pcd_be()->submit_and_wait(g.be->user, RSX_BE_FLUSH_GUEST_REFERENCE);
                  pcd_be()->readback(g.be->user, olast_h, 0, 0, olast_w, olast_hh, px, olast_w * 4);
                  snprintf(path, sizeof path, "%s/rt_%03u.rgba", ocur, on_draw);
                  FILE* f = fopen(path, "wb"); if (f) { fwrite(px, 1, (size_t)olast_w * olast_hh * 4, f); fclose(f); }
                  free(px); }
              fprintf(stderr, "[occdump] frame %u: %u volume draws dumped to %s\n", oframe, on_draw, ocur);
              ostate = 2;
          }
          int arm = 0;
          static u32 ochk = ~0u;   /* the trigger file is looked for once a frame */
          if (otrig) { FILE* tf = (ostate == 0 && g.frames != ochk) ? fopen(otrig, "r") : NULL; ochk = g.frames;
              if (tf) { fclose(tf); remove(otrig); arm = 1;
                  snprintf(ocur, sizeof ocur, "%s/d%02u", odir, ++ondump); mkdir(ocur, 0755); } }
          else arm = vol && ps3_ms_now() - ot0 >= (unsigned long long)osec * 1000ull;
          if (ostate == 0 && arm) { ostate = 3; on_draw = 0; olast_h = 0; nluts = 0; memset(odone_u, 0, sizeof odone_u); }
          if (vol && ostate == 3) { ostate = 1; oframe = g.frames; }
          if (vol && ostate == 1 && g.frames == oframe && n_targets) {
              const eng_surface* es = &g.surfaces[targets[0]];
              pcd_be()->submit_and_wait(g.be->user, RSX_BE_FLUSH_GUEST_REFERENCE);
              u8* px = (u8*)malloc((size_t)es->w * es->h * 4);
              if (px) { pcd_be()->readback(g.be->user, es->handle, 0, 0, es->w, es->h, px, es->w * 4);
                  snprintf(path, sizeof path, "%s/rt_%03u.rgba", ocur, on_draw);
                  FILE* f = fopen(path, "wb"); if (f) { fwrite(px, 1, (size_t)es->w * es->h * 4, f); fclose(f); }
                  free(px); }
              olast_h = es->handle; olast_w = es->w; olast_hh = es->h;
              for (u32 u = 0; u < 16; u++) {
                  if (!(ounits >> u & 1u)) continue;
                  rsx_dsp_texture t; rsx_dsp_get_texture(&g.rsx, u, &t);
                  if (ospan) snprintf(path, sizeof path, "%s/unit%u_d%03u.rgba", ocur, u, on_draw);
                  else snprintf(path, sizeof path, "%s/unit%u.rgba", ocur, u);
                  const u32 obase = t.format & 0x9Fu;
                  if (!t.enabled || !textures[u] || !t.width || !t.height || odone_u[u] || t.cubemap ||
                      (u >= 2 && obase != 0x85u && obase != 0x81u)) continue;
                  const u32 obpp = obase == 0x81u ? 1u : 4u;   /* B8 (the SSAO term) reads back one byte a texel */
                  if (obpp == 1u) snprintf(path, sizeof path, "%s/unit%u.r8", ocur, u);
                  if (!ospan) odone_u[u] = 1;   /* SPAN: every draw's inputs */
                  { char ip[512]; snprintf(ip, sizeof ip, "%s/units.txt", ocur); FILE* fi = fopen(ip, "a");
                    if (fi) { fprintf(fi, "unit %u fp %016llx loc %u off 0x%08X fmt 0x%02X %ux%u remap 0x%08X addr 0x%08X\n", u,
                                      (unsigned long long)fk, t.location, t.offset, t.format, t.width, t.height, t.remap, t.wrap); fclose(fi); } }
                  u8* tp = (u8*)malloc((size_t)t.width * t.height * 4);
                  if (!tp) continue;
                  pcd_be()->readback(g.be->user, textures[u], 0, 0, t.width, t.height, tp, t.width * obpp);
                  FILE* f = fopen(path, "wb"); if (f) { fwrite(tp, 1, (size_t)t.width * t.height * obpp, f); fclose(f); }
                  free(tp);
              }
              rsx_dsp_texture lt; rsx_dsp_get_texture(&g.rsx, 2, &lt);
              if (lt.enabled && lt.width) {
                  const u32 key = lt.offset ^ (lt.location << 31);
                  u32 k = 0; while (k < nluts && oluts[k] != key) k++;
                  if (k == nluts && nluts < 64) { oluts[nluts++] = key;
                      const u32 depth = (lt.dimension == 3 && !lt.cubemap && lt.depth) ? lt.depth : 1u;
                      const u32 span = depth > 1 ? eng_texture_span_3d(lt.format, lt.width, lt.height, depth, lt.mipmaps, lt.pitch)
                                                 : eng_texture_span(lt.format, lt.width, lt.height, lt.mipmaps, lt.pitch, (int)lt.cubemap);
                      const u8* src = span ? eng_guest_ptr(NULL, lt.location, lt.offset, span) : NULL;
                      snprintf(path, sizeof path, "%s/lut_%u_%08X.bin", ocur, lt.location, lt.offset);
                      FILE* f = src ? fopen(path, "wb") : NULL; if (f) { fwrite(src, 1, span, f); fclose(f); } } }
              snprintf(path, sizeof path, "%s/draws.txt", ocur);
              FILE* f = fopen(path, "a");
              if (f) {
                  fprintf(f, "draw %u frame %u fp %016llx p %u n %u rt h%u off 0x%08X %ux%u ztest %u zfunc 0x%X zwrite %u cull %u/0x%X front 0x%X stencil %u func 0x%X ref 0x%02X mask 0x%02X blend 0x%08X cmask 0x%08X\n",
                          on_draw, g.frames, (unsigned long long)fk, pipeline, n_draw, es->handle, es->offset, es->w, es->h,
                          rs.depth_test, rs.depth_func, rs.depth_write, rs.cull_enable, rs.cull_face, rs.front_face,
                          rs.stencil_enable, rs.s_func, rsx_dsp_reg(&g.rsx, M_STENCIL_FUNC_REF) & 0xFFu,
                          rsx_dsp_reg(&g.rsx, 0x0330) & 0xFFu, rsx_dsp_reg(&g.rsx, 0x0314), rsx_dsp_reg(&g.rsx, 0x0324));
                  for (u32 u = 0; u < 3; u++) { rsx_dsp_texture t; rsx_dsp_get_texture(&g.rsx, u, &t);
                      fprintf(f, "tex %u en %u h%u loc %u off 0x%08X fmt 0x%02X %ux%u depth %u dim %u remap 0x%08X filter 0x%08X addr 0x%08X\n",
                              u, t.enabled, textures[u], t.location, t.offset, t.format, t.width, t.height, t.depth, t.dimension,
                              t.remap, t.filter, t.wrap); }
                  fprintf(f, "xf %.9g %.9g %.9g %.9g %.9g %.9g %.9g %.9g\n", xf[0], xf[1], xf[2], xf[3], xf[4], xf[5], xf[6], xf[7]);
                  const float* k = (const float*)g.fp_cb;
                  for (u32 q = 0; q < g.fp_constants->count; q++)
                      fprintf(f, "k %u %.9g %.9g %.9g %.9g\n", q, k[q * 4], k[q * 4 + 1], k[q * 4 + 2], k[q * 4 + 3]);
                  for (u32 c = 0; c < RSX_DSP_NUM_CONSTANTS; c++) {
                      float v[4]; memcpy(v, g.rsx.constants[c], sizeof v);
                      if (!(v[0] != 0.0f || v[1] != 0.0f || v[2] != 0.0f || v[3] != 0.0f)) continue;
                      if (!(c >= 256 && c <= 272) && c != 466 && c != 467) continue;
                      fprintf(f, "c %u %.9g %.9g %.9g %.9g\n", c, v[0], v[1], v[2], v[3]);
                  }
                  fclose(f);
              }
              on_draw++; olastvol = 1;
          }
      } }

    DL_MARK(7);
    /* The depth attachment is cleared the first time it is bound, so a title
     * that never clears its shadow zeta still tests against something. */
    const u32 depth_handle = (zslot != ENG_INVALID) ? g.zdepths[zslot].handle : 0;
    if (zslot != ENG_INVALID && !g.zdepths[zslot].cleared) {
        pcd_be()->clear_depth_stencil(g.be->user, depth_handle,
                                  RSX_BE_CLEAR_DEPTH | RSX_BE_CLEAR_STENCIL,
                                  1.0f, 0);
        g.zdepths[zslot].cleared = 1;
        g.zdepths[zslot].had_write = 0;
    }

    u32 handles[RSX_BE_MAX_COLOR_TARGETS];
    for (u32 i = 0; i < n_targets; i++) handles[i] = g.surfaces[targets[i]].handle;
    g.be->bind_targets(g.be->user, handles, n_targets, depth_handle);
    eng_jlog_draw(&rs, targets, n_targets, zslot != ENG_INVALID, n_draw, xf);   /* [up] PS3RECOMP_UP_JLOG */
    g.be->bind_pipeline(g.be->user, pipeline);
    if (vpc_range) {
        if (g.be->vs_constants_gen) g.be->vs_constants_gen(g.be->user, g.rsx.const_gen);   /* (rsx-vtx) */
        g.be->bind_vs_constants_range(g.be->user, g.rsx.constants, g.vpc_lo,
                                      g.vpc_n, xf, sizeof xf, ENG_VP_CB_BYTES);
    }
    else
        g.be->bind_vs_constants(g.be->user, g.vp_cb, ENG_VP_CB_BYTES);
    g.be->bind_ps_constants(g.be->user, g.fp_cb, fp_bytes);
    g.be->bind_textures(g.be->user, textures, samplers, tex_mask);
    g.be->bind_vertex_textures(g.be->user, vtextures, vsamplers, vtex_mask);
    DL_MARK(8);
    /* (fx12) PS3RECOMP_FX_GLOW: a target kept at the guest's size shares its
     * depth buffer with targets drawn at the internal resolution. The glow
     * chain's passes test no depth (HUDLOG cut3, kuo8-soft); say so if one
     * ever does. */
    if (__builtin_expect(n_targets && g.surfaces[targets[0]].keep && rs.depth_test && zslot != ENG_INVALID, 0)) {
        static u32 said;
        if (said < 8) {
            said++;
            fprintf(stderr, "[glow] depth-tested draw into the guest-size target 0x%08X %ux%u (fp %016llx, zeta 0x%08X):"
                            " its depth buffer may be at the render resolution\n",
                    g.surfaces[targets[0]].offset, g.surfaces[targets[0]].w, g.surfaces[targets[0]].h,
                    (unsigned long long)eng_current_fp_structural(), g.zdepths[zslot].offset);
        }
    }
    /* PS3RECOMP_ENG_CUBELOG=1 (eng_cube_unit): the reporting composite draw's
     * bound handles and the ambient constants it was handed. */
    if (__builtin_expect(s_cube_rep, 0)) {
        s_cube_rep = 0; s_cube_armed = 0;
        const float* k = (const float*)g.fp_cb;
        const u32 nk = g.fp_constants ? g.fp_constants->count : 0u;
        char tb[256]; int tp = 0; tb[0] = 0;
        for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES && tp < (int)sizeof tb - 16; u++)
            if (tex_mask & (1u << u)) tp += snprintf(tb + tp, sizeof tb - (size_t)tp, " u%u=h%u", u, textures[u]);
        rsx_logf("[cubelog]   bound:%s\n", tb);
        if (k && nk > 15u)
            rsx_logf("[cubelog]   ambient scale fpc[9].x %g (stencil bit 7) fpc[11].x %g (world); sun fpc[15] (%g %g %g); fpc[22] (%g %g %g %g)%s\n",
                     k[9 * 4], k[11 * 4], k[15 * 4], k[15 * 4 + 1], k[15 * 4 + 2],
                     nk > 22u ? k[22 * 4] : 0.0f, nk > 22u ? k[22 * 4 + 1] : 0.0f, nk > 22u ? k[22 * 4 + 2] : 0.0f,
                     nk > 22u ? k[22 * 4 + 3] : 0.0f, nk > 22u ? "" : " (fewer than 23 constants)");
        else rsx_logf("[cubelog]   fragment constants: %u (not the composite's layout)\n", nk);
    }
    /* PS3RECOMP_ENG_HUDLOG=<sec>: DIAGNOSTIC (PS3_ASPECT). Every draw without
     * a depth test into a single target, for the first world frame <sec>
     * seconds after the first draw and the two after it (a game frame spans
     * two present slices): programs, vertex count, the
     * position attribute's range and the guest viewport -- what tells the
     * title's 2D overlay from its full-screen passes. */
    { static long hsec = -2; static u32 hframe = ~0u, hdone, hafter_frame = ~0u; static unsigned long long ht0;
      static u64 hafter;   /* PS3RECOMP_ENG_HUDLOG_AFTER=<fp hex>: also every draw after it in its frame */
      /* PS3RECOMP_ENG_HUDLOG=<sec>[,<sec>...]: one three-frame window per time
       * (A/B inside one run: a working scene, then a broken one). */
      static long hlist[8]; static u32 hn, hi;
      if (hsec == -2) { const char* e = getenv("PS3RECOMP_ENG_HUDLOG");
                        while (e && *e && hn < 8) { char* q; const long v = strtol(e, &q, 10);
                                                    if (q == e) break; hlist[hn++] = v; e = *q == ',' ? q + 1 : q; }
                        hsec = hn ? hlist[0] : -1;
                        const char* f = getenv("PS3RECOMP_ENG_HUDLOG_AFTER"); hafter = f ? strtoull(f, 0, 16) : 0; }
      if (hdone && hi + 1u < hn) { hsec = hlist[++hi]; hdone = 0; hframe = ~0u; }
      /* (minimap) PS3RECOMP_ENG_HUDLOG_KEY=1: the host key (F9, the playlog
       * MARK) asks for the next two frames' draws into a display buffer, depth
       * tested or not -- the HUD's layers ARE depth tested (inFAMOUS 2: LessEqual
       * + write, one z per layer, drawn back to front), so the timed window's
       * "no depth test" filter does not see them. Every HUD quad of the moment
       * the player saw something wrong: the minimap's markers among them, with
       * their textures, constants (c[256..] the minimap matrix, c[466].x the
       * layer) and input position/colour ranges. */
      static int hkey = -1; static u32 kframe = ~0u;
      if (__builtin_expect(hkey < 0, 0)) { const char* e = getenv("PS3RECOMP_ENG_HUDLOG_KEY"); hkey = e && *e && *e != '0'; }
      if (hkey && __atomic_load_n(&g_rsx_hudlog_key, __ATOMIC_ACQUIRE)) {
          __atomic_store_n(&g_rsx_hudlog_key, 0, __ATOMIC_RELAXED);
          kframe = g.frames + 1u;
          rsx_logf("[hudlog] key at frame %u: every draw into a display buffer in frames %u..%u follows\n",
                   g.frames, kframe, kframe + 1u);
      }
      int kdisp = 0;
      if (kframe != ~0u && g.frames - kframe <= 1u && n_targets == 1)
          for (u32 b = 0; b < 8u && !kdisp; b++)
              kdisp = g.display_buffers[b].valid && g.display_buffers[b].location == g.surfaces[target].location &&
                      g.display_buffers[b].offset == g.surfaces[target].offset;
      int hlog = 0;
      const eng_vp_memo* vpm = NULL; const eng_fp_memo* fpm = NULL;
      if (hsec >= 0 && !hdone) {
          extern unsigned long long ps3_ms_now(void);
          if (!ht0) ht0 = ps3_ms_now();
          if (hframe == ~0u && g.guest_draws > 1000 && ps3_ms_now() - ht0 >= (unsigned long long)hsec * 1000ull) hframe = g.frames;
          if (hframe != ~0u && g.frames > hframe + 2u) hdone = 1;
          if (hframe != ~0u && g.frames - hframe <= 2u) eng_guest_programs(&vpm, &fpm);
          const int after = hafter_frame == g.frames;
          if (hafter && fpm && fpm->structural == hafter) hafter_frame = g.frames;
          /* PS3RECOMP_ENG_HUDLOG_RT=<hex offset>: every draw into that colour
           * target too, depth-tested or not (light volumes, MRT passes). */
          static long hrt = -2;
          if (hrt == -2) { const char* e = getenv("PS3RECOMP_ENG_HUDLOG_RT"); hrt = e ? (long)strtoul(e, 0, 16) : -1; }
          const int rt_match = hrt >= 0 && n_targets && g.surfaces[target].offset == (u32)hrt;
          hlog = hframe != ~0u && g.frames - hframe <= 2u && (after || rt_match || (n_targets == 1 && !rs.depth_test));
      }
      if (kdisp) { if (!fpm) eng_guest_programs(&vpm, &fpm); hlog = 1; }
      if (hlog) {
              float mn[4] = { 1e30f, 1e30f, 1e30f, 1e30f }, mx[4] = { -1e30f, -1e30f, -1e30f, -1e30f };
              const s8 ps = layout.slot_by_attr[0];
              if (ps >= 0 && dc.verts && !((dc.vbuf_hit || dc.raw) && indexed))
                  for (u32 v = 0; v < uploaded_hud_n(dc.n_verts, n_draw, indexed); v++) {
                      const float* q = (const float*)((const u8*)dc.verts + (size_t)v * layout.stride + (size_t)ps * 16u);
                      for (int c = 0; c < 4; c++) { if (q[c] < mn[c]) mn[c] = q[c]; if (q[c] > mx[c]) mx[c] = q[c]; } }
              rsx_logf("[hudlog] f=%u d=%u nt=%u z=%u/0x%X rt=0x%08X %ux%u fp=%016llx vp=%016llx vpc=%u+%u n=%u blend=%u cmask=0x%08X vps=(%g %g) vpt=(%g %g) pos x[%g,%g] y[%g,%g] z[%g,%g] w[%g,%g]\n",
                      g.frames, g.guest_draws, n_targets, rs.depth_test, rs.depth_func, g.surfaces[target].offset, g.surfaces[target].w, g.surfaces[target].h,
                      (unsigned long long)(fpm ? fpm->structural : 0), (unsigned long long)(vpm ? vpm->hash : 0),
                      g.vpc_lo, g.vpc_n, dc.n_verts, rs.blend_enable, rsx_dsp_reg(&g.rsx, 0x0324),
                      vp.scale[0], vp.scale[1], vp.translate[0], vp.translate[1],
                      mn[0], mx[0], mn[1], mx[1], mn[2], mx[2], mn[3], mx[3]);
              /* (minimap) the colour input (attribute 3, COLOR0) the same way: a
               * marker drawn with alpha 0 is drawn and still invisible. No ranges
               * (1e+30) = the vertices came from the vertex cache unread. */
              { const s8 cs = layout.slot_by_attr[3];
                if (cs >= 0) {
                    float cn[4] = { 1e30f, 1e30f, 1e30f, 1e30f }, cx[4] = { -1e30f, -1e30f, -1e30f, -1e30f };
                    if (dc.verts && !((dc.vbuf_hit || dc.raw) && indexed))
                        for (u32 v = 0; v < uploaded_hud_n(dc.n_verts, n_draw, indexed); v++) {
                            const float* q = (const float*)((const u8*)dc.verts + (size_t)v * layout.stride + (size_t)cs * 16u);
                            for (int c = 0; c < 4; c++) { if (q[c] < cn[c]) cn[c] = q[c]; if (q[c] > cx[c]) cx[c] = q[c]; } }
                    rsx_logf("[hudlog]   colour r[%g,%g] g[%g,%g] b[%g,%g] a[%g,%g]\n",
                             cn[0], cx[0], cn[1], cx[1], cn[2], cx[2], cn[3], cx[3]);
                } }
              /* The blend itself (SFACTOR/DFACTOR/EQUATION, A<<16|RGB) and the
               * blend colour 0x0310+.. -- what a fade or composite does with
               * the frame under it. */
              rsx_logf("[hudlog]   blend sf=0x%08X df=0x%08X eq=0x%08X color=0x%08X tex_mask=0x%X\n",
                      rsx_dsp_reg(&g.rsx, M_BLEND_SFACTOR), rsx_dsp_reg(&g.rsx, M_BLEND_DFACTOR),
                      rsx_dsp_reg(&g.rsx, M_BLEND_EQUATION), rsx_dsp_reg(&g.rsx, 0x031C), tex_mask);
              /* What can reject every fragment of a draw whose depth test is
               * off: the stencil test, the scissor, depth bounds. */
              rsx_logf("[hudlog]   stencil en=%u func=0x%X ref=0x%02X fmask=0x%02X wmask=0x%02X ops=0x%X/0x%X/0x%X two=%u dbounds=%u scissor=0x%08X/0x%08X zslot=%d vpz=(%g %g) zminmax=0x%X\n",
                      rsx_dsp_reg(&g.rsx, M_STENCIL_TEST_ENABLE) & 1u, rsx_dsp_reg(&g.rsx, M_STENCIL_FUNC),
                      rsx_dsp_reg(&g.rsx, M_STENCIL_FUNC_REF) & 0xFFu, rsx_dsp_reg(&g.rsx, M_STENCIL_FUNC_MASK) & 0xFFu,
                      rsx_dsp_reg(&g.rsx, M_STENCIL_MASK) & 0xFFu, rsx_dsp_reg(&g.rsx, M_STENCIL_OP_FAIL),
                      rsx_dsp_reg(&g.rsx, M_STENCIL_OP_ZFAIL), rsx_dsp_reg(&g.rsx, M_STENCIL_OP_ZPASS),
                      rsx_dsp_reg(&g.rsx, M_TWO_SIDED_STENCIL) & 1u, rsx_dsp_reg(&g.rsx, M_DEPTH_BOUNDS_ENABLE) & 1u,
                      rsx_dsp_reg(&g.rsx, 0x08C0), rsx_dsp_reg(&g.rsx, 0x08C4), zslot == ENG_INVALID ? -1 : (int)zslot,
                      vp.scale[2], vp.translate[2], rsx_dsp_reg(&g.rsx, 0x1D78));
              { const float* k = (const float*)g.fp_cb;   /* the fragment constants handed over */
                const u32 nk = g.fp_constants->count;
                for (u32 i = 0; i < nk && i < 32u; i++)
                    rsx_logf("[hudlog]   fpc[%u] = (%g %g %g %g)\n", i, k[i*4], k[i*4+1], k[i*4+2], k[i*4+3]);
                if (!nk) rsx_logf("[hudlog]   fpc: none\n");
                char tb[256]; int tp = 0;
                tb[0] = 0;   /* (minimap) no unit bound: an empty list, not stack bytes */
                for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES && tp < (int)sizeof tb - 16; u++)
                    if (tex_mask & (1u << u)) tp += snprintf(tb + tp, sizeof tb - (size_t)tp, " u%u=h%u", u, textures[u]);
                rsx_logf("[hudlog]   textures:%s\n", tb);
                /* Each sampled unit's raw state: what a read returning black
                 * was given (format, remap, filter, wrap, LOD control). */
                for (u32 u = 0; u < RSX_DSP_NUM_TEXTURES; u++) {
                    if (!(tex_mask & (1u << u))) continue;
                    rsx_dsp_texture t; rsx_dsp_get_texture(&g.rsx, u, &t);
                    rsx_logf("[hudlog]     u%u en %u loc %u off 0x%08X fmt 0x%02X %ux%u mips %u pitch %u cube %u dim %u remap 0x%08X filter 0x%08X ctl0 0x%08X wrap 0x%08X\n",
                            u, t.enabled, t.location, t.offset, t.format, t.width, t.height, t.mipmaps, t.pitch,
                            t.cubemap, t.dimension, t.remap, t.filter, t.control0, t.wrap);
                } }
              eng_hudlog_raw(&rs);
              for (u32 c = g.vpc_lo; c < g.vpc_lo + g.vpc_n && c < g.vpc_lo + 6u && c < RSX_DSP_NUM_CONSTANTS; c++) {
                  float v4[4]; memcpy(v4, g.rsx.constants[c], sizeof v4);
                  rsx_logf("[hudlog]   c[%u] = (%g %g %g %g)\n", c, v4[0], v4[1], v4[2], v4[3]); }
              /* The rows full-screen passes take clip z/w and texcoord
               * transforms from (463..467), whatever the program's range. */
              if (g.vpc_lo + g.vpc_n > 463u && g.vpc_lo < 458u)
                  for (u32 c = 463; c < 468; c++) {
                      float v4[4]; memcpy(v4, g.rsx.constants[c], sizeof v4);
                      rsx_logf("[hudlog]   c[%u] = (%g %g %g %g)\n", c, v4[0], v4[1], v4[2], v4[3]); }
          } }
    /* PS3RECOMP_FX_LOG=1 (diagnostic): once a second, how strong the game's
     * DOF/edge-blur pass is (ENG_DOF_BLEND_FP): the largest edge weight of its
     * screen mesh (vertex attribute 8, the tc0.z the pass reads; "cached" =
     * the vertices did not change since they were last read), and the depth
     * of field strengths c4.x / c5.x. */
    { static int on = -1; if (on < 0) on = getenv("PS3RECOMP_FX_LOG") ? 1 : 0;
      const eng_fp_memo* xfm = NULL;
      if (on && eng_guest_programs(NULL, &xfm) && xfm && xfm->structural == ENG_DOF_BLEND_FP) {
          extern unsigned long long ps3_ms_now(void);
          static unsigned long long t0, last; static float emax = -1.0f, dmax; static u32 draws, nread;
          if (!t0) t0 = ps3_ms_now();
          const s8 es = layout.slot_by_attr[8];
          if (es >= 0 && dc.verts && !((dc.vbuf_hit || dc.raw) && indexed)) {
              float e = 0.0f;
              for (u32 v = 0; v < uploaded_hud_n(dc.n_verts, n_draw, indexed); v++) {
                  const float* q = (const float*)((const u8*)dc.verts + (size_t)v * layout.stride + (size_t)es * 16u);
                  if (fabsf(q[0]) > e) e = fabsf(q[0]);
              }
              if (e > emax) emax = e;
              nread++;
          }
          if (g.fp_constants->count > 5u) { const float* k = (const float*)g.fp_cb;
              if (k[16] > dmax) dmax = k[16]; if (k[20] > dmax) dmax = k[20]; }
          draws++;
          const unsigned long long now = ps3_ms_now();
          if (now - last >= 1000ull) {
              /* (dofov) the setting, what it gives now, what the title says (1 gameplay, 0 not, -1 nothing) */
              const int dmode = __atomic_load_n(&s_fx_dof_mode, __ATOMIC_RELAXED);
              const int deff = __atomic_load_n(&s_fx_dof, __ATOMIC_RELAXED), dview = ps3_title_view_gameplay(now);
              if (emax >= 0.0f) fprintf(stderr, "[fxlog] t=%.0f s (clock %.1f) DOF pass x%u: edge weight max %.3f, dof strength max %.3f (setting %d, on %d, view %d)\n",
                                        (double)(now - t0) / 1000.0, (double)now / 1000.0, draws, emax, dmax, dmode, deff, dview);
              else fprintf(stderr, "[fxlog] t=%.0f s (clock %.1f) DOF pass x%u: edge weight cached, dof strength max %.3f (setting %d, on %d, view %d)\n",
                           (double)(now - t0) / 1000.0, (double)now / 1000.0, draws, dmax, dmode, deff, dview);
              last = now; emax = -1.0f; dmax = 0.0f; draws = nread = 0;
          } } }
    /* PS3_ASPECT_HUD_AFTER=<fp hex>[,<fp hex>..]: the title's 2D overlay for
     * a backend rendering wide (PS3_ASPECT, set_hud). The listed fragment
     * programs are the title's last full-screen pass of a 3D frame (its
     * composite); the draws after it in that frame into a display-sized
     * target are the HUD, and so is every display-sized draw of a frame that
     * has no composite at all (menus, motion comics, movies, loading screens;
     * judged by the frame before, since draws are recorded in order). Those
     * keep 16:9 in the middle of the wide picture; the 3D frame up to and
     * including the composite fills it. Frames are counted when they draw
     * (the host clock's repeat presents do not). Unset: nothing is flagged
     * and everything stretches with the 3D picture. */
    int hs_draw = 0; float hs_ax = 0.0f, hs_ay = 0.0f;   /* (GitHub #174) this draw's HUD scale anchor */
    if (g.be->set_hud || s_hud_nall < 0 || s_hud_n > 0) {
        if (s_hud_n < 0) { s_hud_n = 0;
            /* Only while a wide picture is asked for: unset (or 16:9) costs nothing.
             * [wide] PS3RECOMP_ASPECT is the Vulkan backend's name; it installs
             * set_hud only when the picture really is wide. */
            const char* asp = getenv("PS3_ASPECT");
            const char* asp2 = getenv("PS3RECOMP_ASPECT");
            const int wide = (asp && *asp && strcmp(asp, "16:9")) || (asp2 && *asp2 && strcmp(asp2, "16:9"));
            /* (GitHub #174) read whatever the aspect (the HUD scale needs the composite at 16:9 too); used at 16:9 only
             * while the scale is not 100 (eng_hs_frame) */
            const char* e = getenv("PS3_ASPECT_HUD_AFTER");
            { const char* wf = getenv("PS3RECOMP_WIDE_FILL"); s_wide_fill = !(wf && wf[0] == '0'); }   /* (dofov) */
            while (e && *e && s_hud_n < 8) { s_hud_fp[s_hud_n++] = strtoull(e, (char**)&e, 16); if (*e == ',') e++; else break; }
            s_hud_nall = s_hud_n; s_hud_wide = wide && g.be->set_hud != NULL;
            if (!s_hud_wide) { s_hud_n = 0; eng_hs_frame(); }
            s_wide_box = s_hud_wide && s_hud_n > 0 && s_wide_fill;
            if (s_hud_n && s_hud_wide) fprintf(stderr, "[engine] aspect: %d composite program(s) (PS3_ASPECT_HUD_AFTER, first %016llx): "
                                         "display draws after them keep 16:9%s\n", s_hud_n, (unsigned long long)s_hud_fp[0],
                                         s_wide_fill ? ", except full-screen passes (the composite's vertex program, or a UI "
                                                       "quad over the whole screen; PS3RECOMP_WIDE_FILL=0: those too)" : "");
            else if (wide) fprintf(stderr, "[engine] aspect: no PS3_ASPECT_HUD_AFTER: the HUD stretches with the picture\n"); }
        int hud = 0, display = 0, filled = 0, wui = 0;
        float wbx[6] = { 0 }, wcb[4] = { 0 };   /* (dofov) a UI quad's position box and its clip box */
        if (s_hud_n) {
            if (g.frames != s_hud_frame) { s_hud_frame = g.frames; s_hud_slice++; s_hud_after = 0; }
            const eng_fp_memo* hfm = NULL; const eng_vp_memo* hvm = NULL;
            const u64 fk = eng_guest_programs(&hvm, &hfm) && hfm ? hfm->structural : 0;
            const u64 vk = hfm && hvm ? hvm->hash : 0;
            int composite = 0;
            for (int k = 0; k < s_hud_n; k++) if (fk && fk == s_hud_fp[k]) composite = 1;
            display = g.surfaces[target].w == g.width && g.surfaces[target].h == g.height;
            eng_hud_next_frame(target, fk);   /* (#47) a draw of the next frame before this one's present */
            if (composite) { s_hud_after = 1; s_hud_seen = s_hud_slice; s_hud_comp_vp = vk; s_ov_mode = 0; s_ov_cnt = 0; }
            else if (display) hud = s_hud_after || s_ov_mode;
            /* (dofov) PS3RECOMP_WIDE_FILL (default 1): a draw after the composite that covers the whole guest
             * screen is a full-screen effect (the hurt overlay, fades, colour flashes), not a HUD piece: it fills
             * the wide picture like the 3D frame under it (stretched across, as the game drew it over 16:9).
             * Two ways to know: it uses the composite's own vertex program (the post passes' screen mesh), or it
             * is a UI quad (eng_wide_ui_vp) whose position box, through its two matrices, covers the screen (the
             * box comes from the vertices read now, or from the vertex cache entry they were made from). The
             * HUD's pieces (meters, minimap, prompts, subtitles, text) cover less and stay pinned. Only in a
             * frame with a composite (s_hud_after): a frame of overlay alone (menus, movies, loading) keeps its
             * 16:9 and its bars. 0 = every draw after the composite pinned (v0.5). */
            if (hud && s_hud_after && s_wide_fill) {
                if (vk && vk == s_hud_comp_vp) filled = 1;
                else if ((wui = eng_wide_ui_vp(hvm)) != 0) {
                    int have = 0;
                    if (!dc.vbuf_hit && dc.verts) have = eng_pos_box(dc.verts, &layout, uploaded_hud_n(dc.n_verts, n_draw, indexed), wbx);
                    else if (dc.vce && ((const eng_vc_entry*)dc.vce)->wbox_ok == 1) { memcpy(wbx, ((const eng_vc_entry*)dc.vce)->wbox, sizeof wbx); have = 1; }
                    if (!have) wui = 3;                                   /* a UI quad whose vertices are unknown: pinned */
                    else if (eng_wide_covers(wbx, wcb)) filled = 2;
                    /* ... or one that reaches past the screen's left or right edge (the hurt overlay's blood splats
                     * sit half off the screen: pinned, the 16:9 border cut them with a hard vertical line) */
                    else if (wcb[0] < -1.001f || wcb[1] > 1.001f) filled = 3;
                }
                /* (GitHub #213) ... or a screen pass without any matrix: one triangle or quad given in clip space, from
                 * edge to edge (the title's and the scenes' fade to black: vp 4f663e8173cd673f, -1..3). Pinned, it
                 * darkened the 16:9 middle only and the picture stayed bright beside it */
                else if (hvm && dc.n_verts <= 4u) {
                    int vpb = 0, have = 0; float bx[6];
                    eng_wide_vp_kind(hvm, &vpb);
                    if (!vpb && !dc.vbuf_hit && dc.verts) have = eng_pos_box(dc.verts, &layout, uploaded_hud_n(dc.n_verts, n_draw, indexed), bx);
                    else if (!vpb && dc.vce && ((const eng_vc_entry*)dc.vce)->wbox_ok == 1) { memcpy(bx, ((const eng_vc_entry*)dc.vce)->wbox, sizeof bx); have = 1; }
                    if (have && bx[0] <= -0.98f && bx[1] >= 0.98f && bx[2] <= -0.98f && bx[3] >= 0.98f) filled = 6;
                }
                if (filled) { hud = 0; s_wide_filled++; }
            }
            /* (GitHub #174) PS3RECOMP_HUD_SCALE: a HUD piece of the running game, scaled about its anchor */
            if (s_hs_live && hud && s_hud_after && display && eng_hud_in_world())
                hs_draw = eng_hs_anchor(hvm, &layout, uploaded_hud_n(dc.n_verts, n_draw, indexed), &vp,
                                        W, H, &hs_ax, &hs_ay, fk);
            /* (GitHub #47) PS3RECOMP_WIDE_MAP (default 2, below; 0 = pinned, as before): in a frame of overlay alone (no
             * composite: menus), a depth-tested draw is 3D drawn through one of the title's cameras -- the pause
             * map's city -- and every camera's projection is wide (patches/port 0010: the constructor's width).
             * Pinned into the 16:9 rectangle it came out squeezed by 16:9 / the picture's shape (half as wide at
             * 32:9); filled across the wide picture, like the 3D frame, it has its shape, and the frame's bars
             * still cover what lies beside the 16:9. The menu's 2D stays pinned: text and icons draw with the depth
             * test off, and the panels and the backdrop (depth-tested) are the UI's two-matrix quads (eng_wide_ui_vp;
             * filled, the legend's panel went off under the bars, seen at 32:9). */
            /* (GitHub #47, 2026-12-06) PS3RECOMP_WIDE_MAP=2 (the default; 1 = the v0.6.4 rule above alone): the
             * map's layer -- the side missions' hexagons, the icons, the territory lines -- is drawn depth-tested
             * too, but placed in the 16:9 screen (1280x720), not through the map's camera, so the rule above
             * filled it: stretched to twice its width at 32:9 and drifting away from the streets it marks while
             * panning. Each draw now goes by the shape of its own clip transform (the 4x4 the vertex program
             * multiplies as a whole: eng_wide_vp_kind, eng_wide_vp_shape): wide-shaped (a camera's: the city, and
             * the 2D programs drawn through the map's camera) fills, 16:9-shaped (the layer, the legend, the
             * prompts, the labels) stays pinned; a program without one found keeps the rule above. */
            if (hud && !s_hud_after && s_ov_mode && s_wide_fill && display) {
                static int wm = -1;
                if (wm < 0) { const char* e = getenv("PS3RECOMP_WIDE_MAP"); wm = e && e[0] >= '0' && e[0] <= '2' ? e[0] - '0' : 2;
                              fprintf(stderr, "[engine] aspect: PS3RECOMP_WIDE_MAP=%d: the pause map %s\n", wm,
                                      wm >= 2 ? "fills the wide picture, its icons, districts and labels in place (GitHub #47)" :
                                      wm == 1 ? "fills the wide picture, its icons and districts stretched with it (v0.6.4)" :
                                                "pinned into 16:9 (squeezed)"); }
                int vpb = 0, shape = 0, ui = 0; float wr = 0.0f;
                if (wm && hvm) { ui = eng_wide_vp_kind(hvm, &vpb); if (wm >= 2 && vpb) shape = eng_wide_vp_shape(vpb, &wr); }
                /* ... except a 16:9-shaped draw over the whole screen: the picture of the map's city (drawn
                 * through the map's camera into a target of its own, put on the screen by one quad) and the
                 * backdrops fill, as the rule above had them (the bars cover what lies beside the 16:9) */
                if (shape == 2 && (rsx_dsp_reg(&g.rsx, M_DEPTH_TEST_ENABLE) & 1) && rsx_dsp_reg(&g.rsx, M_DEPTH_FUNC) != 0x0207u && !ui) {
                    float bx[6]; int have = 0;
                    if (!dc.vbuf_hit && dc.verts) have = eng_pos_box(dc.verts, &layout, uploaded_hud_n(dc.n_verts, n_draw, indexed), bx);
                    else if (dc.vce && ((const eng_vc_entry*)dc.vce)->wbox_ok == 1) { memcpy(bx, ((const eng_vc_entry*)dc.vce)->wbox, sizeof bx); have = 1; }
                    if (!have || eng_wide_covers1(vpb, bx)) shape = 3;   /* unknown vertices: as the rule above */
                }
                if (shape == 1) { hud = 0; filled = 5; s_wide_filled++; }
                else if (shape == 3) { hud = 0; filled = 4; s_wide_filled++; }
                else if (!shape && wm && (rsx_dsp_reg(&g.rsx, M_DEPTH_TEST_ENABLE) & 1) && rsx_dsp_reg(&g.rsx, M_DEPTH_FUNC) != 0x0207u &&
                         hvm && !ui) { hud = 0; filled = 4; s_wide_filled++; }
                if (shape) { static u64 seen[24]; static u32 ns;
                    u32 j = 0; while (j < ns && seen[j] != hvm->hash) j++;
                    if (j == ns && ns < 24u) { seen[ns++] = hvm->hash;
                        fprintf(stderr, "[engine] aspect: (#47) vertex program %016llx, clip transform c[%d]: x %.3f of 16:9 -> %s\n",
                                (unsigned long long)hvm->hash, vpb, (double)wr, shape == 1 ? "a camera's, fills" :
                                shape == 3 ? "the screen's, over all of it: fills" : "the screen's, pinned"); } }
                /* PS3RECOMP_WIDE_MAPLOG=<frame> (diagnostic): from that frame on, each new program pair of a menu
                 * frame once: every whole-4x4 constant run it multiplies and that run's shape, depth test, verdict */
                { static int ml = -2; if (ml == -2) { const char* e = getenv("PS3RECOMP_WIDE_MAPLOG"); ml = e ? atoi(e) : -1; }
                  if (ml >= 0 && g.frames >= (u32)ml && hvm) {
                    static u64 seen[256]; static u32 ns; const u64 key = hvm->hash ^ (fk * 0x9E3779B97F4A7C15ull);
                    u32 j = 0; while (j < ns && seen[j] != key) j++;
                    if (j == ns && ns < 256u) { seen[ns++] = key;
                        char runs[256] = ""; size_t rl = 0;
                        static char txt[64 * 1024];
                        if (hvm->instrs && rsx_vp_decompile_compact_ex(hvm->bytes, hvm->instrs * 16u, 0, hvm->input_mask, txt, sizeof txt) > 0)
                            for (u32 n = 256; n + 3u < 468u && rl < sizeof runs - 40; n++) {
                                u32 r = 0;
                                for (; r < 4u; r++) { char p[32]; snprintf(p, sizeof p, "((vp_c[%u]).xyzw)", n + r); if (!strstr(txt, p)) break; }
                                if (r == 4u) { float rr = 0.0f; const int s = eng_wide_vp_shape((int)n, &rr);
                                    rl += (size_t)snprintf(runs + rl, sizeof runs - rl, " c[%u]:%.3f(%d)", n, (double)rr, s); }
                            }
                        fprintf(stderr, "[widemap] frame %u vp %016llx fp %016llx ui %d depth %u func 0x%X n %u ->%s%s\n",
                                g.frames, (unsigned long long)hvm->hash, (unsigned long long)fk, ui,
                                rsx_dsp_reg(&g.rsx, M_DEPTH_TEST_ENABLE) & 1, rsx_dsp_reg(&g.rsx, M_DEPTH_FUNC), dc.n_verts,
                                hud ? " pin" : filled == 5 ? " FILL(camera)" : " FILL(depth)", runs); } } }
            }
            /* (dofov) PS3RECOMP_WIDE_LOG=1 (diagnostic): once a second, the draws pinned as the HUD (after the
             * composite, display-sized): program, vertex count, the position attribute's range, the guest
             * viewport, the blend -- what tells a full-screen tint or fade from a HUD piece. */
            { static int wl = -1; static unsigned long long wl_last; static u32 wl_n;
              static struct { u64 fp, vph; u32 n, cnt; float x0, x1, y0, y1; float vs0, vs1, vt0, vt1; u32 sf, df, tm; int fill, ui; float cb[4]; } wl_e[32];
              if (wl < 0) { const char* e = getenv("PS3RECOMP_WIDE_LOG"); wl = e && *e == '1'; }
              if (wl && (hud || filled)) {
                  float mn[2] = { 1e30f, 1e30f }, mx[2] = { -1e30f, -1e30f };
                  const s8 ps = layout.slot_by_attr[0];
                  if (ps >= 0 && dc.verts && !((dc.vbuf_hit || dc.raw) && indexed))
                      for (u32 v = 0; v < uploaded_hud_n(dc.n_verts, n_draw, indexed); v++) {
                          const float* q = (const float*)((const u8*)dc.verts + (size_t)v * layout.stride + (size_t)ps * 16u);
                          for (int c = 0; c < 2; c++) { if (q[c] < mn[c]) mn[c] = q[c]; if (q[c] > mx[c]) mx[c] = q[c]; } }
                  const u32 sf = rsx_dsp_reg(&g.rsx, M_BLEND_SFACTOR), df = rsx_dsp_reg(&g.rsx, M_BLEND_DFACTOR);
                  const eng_vp_memo* wvm = NULL; const eng_fp_memo* wfm = NULL;
                  eng_guest_programs(&wvm, &wfm);
                  const u64 vph = wvm ? wvm->hash : 0;
                  u32 i = 0;
                  for (; i < wl_n; i++)
                      if (wl_e[i].fp == fk && wl_e[i].vph == vph && wl_e[i].fill == filled && wl_e[i].n == dc.n_verts && wl_e[i].x0 == mn[0] && wl_e[i].x1 == mx[0] &&
                          wl_e[i].y0 == mn[1] && wl_e[i].y1 == mx[1] && wl_e[i].vs0 == vp.scale[0] && wl_e[i].vt0 == vp.translate[0]) break;
                  if (i == wl_n && wl_n < 32u) {
                      wl_e[i].fp = fk; wl_e[i].vph = vph; wl_e[i].tm = tex_mask; wl_e[i].fill = filled; wl_e[i].n = dc.n_verts; wl_e[i].cnt = 0;
                      wl_e[i].ui = wui; memcpy(wl_e[i].cb, wcb, sizeof wcb);
                      if (wui == 1 || filled == 2) { mn[0] = wbx[0]; mx[0] = wbx[1]; mn[1] = wbx[2]; mx[1] = wbx[3]; }
                      wl_e[i].x0 = mn[0]; wl_e[i].x1 = mx[0]; wl_e[i].y0 = mn[1]; wl_e[i].y1 = mx[1];
                      wl_e[i].vs0 = vp.scale[0]; wl_e[i].vs1 = vp.scale[1]; wl_e[i].vt0 = vp.translate[0]; wl_e[i].vt1 = vp.translate[1];
                      wl_e[i].sf = sf; wl_e[i].df = df; wl_n++;
                  }
                  if (i < wl_n) wl_e[i].cnt++;
                  extern unsigned long long ps3_ms_now(void);
                  const unsigned long long now = ps3_ms_now();
                  if (now - wl_last >= 1000ull) {
                      wl_last = now;
                      for (u32 k = 0; k < wl_n; k++)
                          fprintf(stderr, "[widelog] clock %.1f frame %u %s ui=%d clip x[%.3f,%.3f] y[%.3f,%.3f] fp=%016llx vp=%016llx (composite vp %016llx) tex=0x%X n=%u x%u pos x[%g,%g] y[%g,%g] vps=(%g %g) vpt=(%g %g) blend sf=0x%08X df=0x%08X\n",
                                  (double)now / 1000.0, g.frames, wl_e[k].fill == 1 ? "FILLc" : wl_e[k].fill == 2 ? "FILLq" : wl_e[k].fill == 5 ? "FILLm" : wl_e[k].fill ? "FILLe" : "pin  ",
                                  wl_e[k].ui, wl_e[k].cb[0], wl_e[k].cb[1], wl_e[k].cb[2], wl_e[k].cb[3], (unsigned long long)wl_e[k].fp,
                                  (unsigned long long)wl_e[k].vph, (unsigned long long)s_hud_comp_vp,
                                  wl_e[k].tm, wl_e[k].n, wl_e[k].cnt,
                                  wl_e[k].x0, wl_e[k].x1, wl_e[k].y0, wl_e[k].y1, wl_e[k].vs0, wl_e[k].vs1, wl_e[k].vt0, wl_e[k].vt1,
                                  wl_e[k].sf, wl_e[k].df);
                      wl_n = 0;
                  }
              } }
        }
        if (g.be->set_hud) {
            g.be->set_hud(g.be->user, hud ? 1 : (s_hud_n && display ? 2 : 0), g.surfaces[target].w);
            s_pcr_hud_v = hud ? 1 : (s_hud_n && display ? 2 : 0); s_pcr_hud_w = g.surfaces[target].w;   /* (pcr) */
        }
        eng_fd_hud_note();   /* (deck) PS3RECOMP_ENG_FASTDRAW_HUD: the short tail's HUD verdict */
    }
    if (g.be->set_composite && s_up_gate_comp) eng_composite_note();   /* [up] the title's composite (vk_upscale.inc) */
    /* PS3RECOMP_FX_RES: the same picture over the scaled target's pixels. */
    const float fxk = tkq > 4u ? (float)tkq * 0.25f : 1.0f;
    const float hsk = hs_draw ? (s_hs_pct ? (float)s_hs_pct * 0.01f : 0.0004f) : 1.0f;   /* (GitHub #174) */
    if (hs_draw) g.be->set_viewport(g.be->user, hs_ax * (1.0f - hsk) * fxk, hs_ay * (1.0f - hsk) * fxk, W * hsk * fxk, H * hsk * fxk);
    else g.be->set_viewport(g.be->user, 0.0f, 0.0f, W * fxk, H * fxk);

    /* The guest scissor intersected with the surface. The nv40 reset is a
     * full 4096x4096 window and a never-written register reads 0 here, which
     * the w == 0 test treats as no scissor, so only a real game scissor
     * narrows anything (rsx_live_draw.c:6180-6197). */
    {
        u32 sx = 0, sy = 0;
        u32 sw = g.surfaces[target].w, sh = g.surfaces[target].h;
        const u32 h = rsx_dsp_reg(&g.rsx, M_SCISSOR_HORIZONTAL);
        const u32 v = rsx_dsp_reg(&g.rsx, M_SCISSOR_VERTICAL);
        const u32 gx = h & 0xFFFFu, gw = h >> 16;
        const u32 gy = v & 0xFFFFu, gh = v >> 16;
        if (gw > 0 && gh > 0) {
            u32 right = sx + sw, bottom = sy + sh;
            if (gx > sx) sx = gx;
            if (gy > sy) sy = gy;
            if (gx + gw < right)  right = gx + gw;
            if (gy + gh < bottom) bottom = gy + gh;
            sw = right > sx ? right - sx : 0;
            sh = bottom > sy ? bottom - sy : 0;
            if (hs_draw && sw && sh) {   /* (GitHub #174) a real scissor moves with the piece (rounded outwards) */
                const float x0 = hs_ax + ((float)sx - hs_ax) * hsk, x1 = hs_ax + ((float)(sx + sw) - hs_ax) * hsk;
                const float y0 = hs_ay + ((float)sy - hs_ay) * hsk, y1 = hs_ay + ((float)(sy + sh) - hs_ay) * hsk;
                const float fw = (float)g.surfaces[target].w, fh = (float)g.surfaces[target].h;
                const u32 a = x0 > 0.0f ? (u32)x0 : 0u, b = y0 > 0.0f ? (u32)y0 : 0u;
                const u32 c = x1 >= fw ? g.surfaces[target].w : (u32)ceilf(x1), d = y1 >= fh ? g.surfaces[target].h : (u32)ceilf(y1);
                sx = a; sy = b; sw = c > a ? c - a : 0; sh = d > b ? d - b : 0;
            }
        }
        if (tkq > 4u) {   /* PS3RECOMP_FX_RES: edges on the scaled grid (left/top down, right/bottom up) */
            const u32 r = eng_fxres_px(sx + sw, tkq), b = eng_fxres_px(sy + sh, tkq);
            sx = sx * tkq / 4u; sy = sy * tkq / 4u; sw = r - sx; sh = b - sy;
        }
        g.be->set_scissor(g.be->user, sx, sy, sw, sh);
    }
    /* Dynamic, and deliberately outside the pipeline key. */
    g.be->set_stencil_ref(g.be->user,
                          rsx_dsp_reg(&g.rsx, M_STENCIL_FUNC_REF) & 0xFFu);
    s_shres_bias_k = eng_shres_bias_k(tkq, target);   /* [shadow] */
    eng_apply_depth_bias(sf.zeta_offset, &rs);
    eng_apply_depth_clip(sf.zeta_offset, &rs, vp.scale[1]);

    if (__builtin_expect(s_shc.ovr >= 0, 0) && zslot != ENG_INVALID && rs.depth_test && rs.depth_write)
        eng_shc_slot_written(zslot, 0);   /* [shcache] before the draw */
    const u32 uploaded = indexed ? dc.n_verts : n_draw;
    DS_MARK(ns_bind);
    DL_MARK_DRAW0();
    if (!dc.raw && g_pcr_skin && (g_pcr_skin->pad & 1u)) s_skin.n_lost++;   /* (m4) =3 and not raw: unskinned */
    if (__builtin_expect(s_fxdraw.on, 0)) {   /* (pc/fx) */
        if (layout.stride == FXG_VTX_ROWS * 16u && topology == RSX_TOPOLOGY_TRIANGLES) {
            g.be->fx_draw(g.be->user, s_fxdraw.handle, s_fxdraw.start, s_fxdraw.end, layout.stride);
            s_fxdraw.draws++;
        } else if (!s_fxdraw.shape++) fprintf(stderr, "[fxgpu] a vertex program that reads other attributes (mask 0x%04X): its particles are not drawn\n", layout.mask);
    } else if (arcs && g.be->draw_arcs) g.be->draw_arcs(g.be->user, s_arcd.id, s_arcd.slot, layout.stride / 16u);   /* (pc/arcs) */
    else if (ic_buf)
        g.be->draw_vbuf_ib(g.be->user, topology, dc.vbuf, uploaded, layout.stride,
                           ic_buf, n_draw);
    else if (dc.vbuf && indexed)
        g.be->draw_vbuf(g.be->user, topology, dc.vbuf, uploaded, layout.stride,
                        g.indices, n_draw);
    else if (dc.raw) {   /* (pcr) PS3_PC_RENDER bit 32: the guest's formats, converted by the GPU */
        if (s_skin.on && eng_skv_on()) eng_skin_verify(&layout, s_skin.e0, s_skin.n, s_skv_vp);   /* (GitHub #178) */
        if (!s_skin.on && g_pcr_skin && (g_pcr_skin->pad & 1u)) {   /* (m4) =3: the job did not skin; nor will the GPU */
            if (eng_skin_cpu(&layout, s_skin.e0, s_skin.n)) s_skin.n_cpu++; else s_skin.n_lost++;
        }
        if (s_skin.on) {   /* (m4) */
            eng_set_skin(s_skin.e0, s_skin.n);
            s_skin.n_on++;
            if (indexed && topology == RSX_TOPOLOGY_TRIANGLES && g_pcr_skin_static && g_pcr_mesh_idx) {   /* (small spoons 2) */
                s_npsk.ok = 1; s_npsk.e0 = s_skin.e0; s_npsk.n = s_skin.n; s_npsk.n_draw = n_draw; s_npsk.frame = g.frames;
            }
        }
        g.be->draw_raw(g.be->user, topology, dc.raw_attr, dc.raw_n, dc.raw_buf, dc.raw_bytes, uploaded,
                       indexed ? g.indices : NULL, indexed ? n_draw : 0);
    } else
        g.be->draw(g.be->user, topology, dc.verts, uploaded, layout.stride,
                   indexed ? g.indices : NULL, indexed ? n_draw : 0);
    DL_MARK_DRAW1();
    ENG_CITY_DREW();
    DS_MARK(ns_draw);
#undef DS_MARK
    /* Counted only when the draw ran the guest's OWN programs, which is what
     * the test hook means: a draw through the built-in pair is a draw, not
     * evidence that the decompile-translate-compile path worked. */
    if (!pipeline_is_fixed) g.guest_draws++;
    if (ds_t0) {
        ds.draws++;
        ds.vbytes += (u64)uploaded * layout.stride;
        ds.ibytes += (indexed && !ic_buf) ? (u64)n_draw * 4u : 0;
        ds.cbytes += vpc_range ? g.vpc_n * 16u + sizeof xf : ENG_VP_CB_BYTES;
        if (vpc_range) ds.cb_range++;
        ds.ns_rest += eng_ds_now() - ds_t0;
    }

    if (zslot != ENG_INVALID && rs.depth_test && rs.depth_write) {
        g.zdepths[zslot].had_write = 1;
        g.zdepths[zslot].stamp = ++s_surf_clock;
        g.zdepths[zslot].kq = (u8)tkq;   /* PS3RECOMP_FX_RES: readers crop at this scale */
        g.zdepths[zslot].ndraw++;
        eng_shres_note_draw(tkq, target);   /* [shadow] the caster count of the scaled maps */
        /* A published depth image is only good until the next depth write:
         * a reader later in the stream resolves again. Kept across writes,
         * inFAMOUS 2's occlusion volumes (drawn after the G-buffer) sampled a
         * snapshot an earlier reader had frozen and reconstructed positions
         * from the wrong depth: flat dark boxes around props and characters. */
        g.zdepths[zslot].snapshot_valid = 0; g.zdepths[zslot].crop_z_valid = 0;
        g.zdepths[zslot].snapshot_rgba_valid = 0; g.zdepths[zslot].crop_valid = 0;
        { static int on = -1;
          if (on < 0) on = getenv("PS3RECOMP_ENG_RESOLVE_LOG") ? 1 : 0;
          if (on) g.zdepths[zslot].writer_fp = eng_current_fp_structural(); }
    }
    if (dl) { dl_end(); sst_note(); if (dl_skin) s_dl_skin_left = 1; }   /* (rnd1) completed: its parts are the next draw's to take; (sortstat) */
}

/* (sz1, bench only) PS3_DBG_DRAW_DELAY_NS=<ns>: a delay per guest draw on the RSX thread (a causal test of the graphics
 * thread's per-draw cost, R2's size); PS3_DBG_DRAW_DELAY_KIND=spin (default mwait: MONITORX/MWAITX, no power).
 * PS3_LIVEAB's PS3_DBG_DRAW_DELAY_NS overrides; every delay counts in g_ps3_liveab_ev. Off: this call, a load, a compare. */
#include "../../include/ps3emu/ps3_dbgdelay.h"
#include "../../include/ps3emu/ps3_liveab.h"
#include "../../include/ps3emu/pc_stats.h"
static __attribute__((noinline)) void eng_dbg_draw_delay(void)
{
    static int ns = -1, spin;
    int v = ns;
    if (__builtin_expect(v < 0, 0)) {
        const char* e = getenv("PS3_DBG_DRAW_DELAY_NS"); ns = v = e ? atoi(e) : 0;
        const char* k = getenv("PS3_DBG_DRAW_DELAY_KIND"); spin = k && !strcmp(k, "spin");
        if (v > 0) fprintf(stderr, "[dbg] PS3_DBG_DRAW_DELAY_NS=%d (%s) per draw\n", v, spin ? "spin" : "mwait");
    }
    const int lab = g_ps3_lab[PS3_LAB_DRAW_DELAY];
    if (lab >= 0) v = lab;
    if (__builtin_expect(v <= 0, 1)) return;
    __atomic_add_fetch(&g_ps3_liveab_ev, 1, __ATOMIC_RELAXED);
    ps3_dbg_wait_ns((uint64_t)v, spin);
}
/* (rnd1) PS3RECOMP_ENG_DELTA's counters: the time a draw takes on this thread. */
/* (pcr) PS3_PC_RING_STATS=1: the draws that do NOT come from a native list (the game's own GCM draws, through the
 * FIFO and the ring), by kind -- vertex source (inline/immediate, arrays, indexed from the caches, indexed fetched),
 * short tail or not, fragment program address, colour target -- with their time on this thread: a [pcr-ring] line
 * every 600 frames, the costliest buckets first. */
int g_pcr_in_list;
static int s_prs = -1;
typedef struct { u64 key, ticks, n, verts; u32 kind, fast, fp, tgt; } prs_b;
#define PRS_N 1024u
static prs_b s_prsb[PRS_N];
static u64 s_prs_n, s_prs_t;
static void prs_note(u64 ticks, int fast)
{
    const u32 kind = dc.inl ? 0u : dc.n_arr ? 1u : dc.n_idx ? ((s_ic_hit && dc.vbuf_hit) ? 2u : 3u) : 4u;
    const u32 fp = rsx_dsp_reg(&g.rsx, 0x08E4), tgt = rsx_dsp_reg(&g.rsx, 0x0210);
    const u64 key = eng_vc_mix(eng_vc_mix(0x1234567u, ((u64)kind << 8) | (u64)fast), ((u64)fp << 32) | tgt) | 1u;
    u32 p = (u32)(key ^ (key >> 29)) & (PRS_N - 1u);
    for (u32 i = 0; i < PRS_N; i++, p = (p + 1u) & (PRS_N - 1u)) {
        prs_b* b = &s_prsb[p];
        if (b->key == key || !b->key) {
            if (!b->key) { b->key = key; b->kind = kind; b->fast = (u32)fast; b->fp = fp; b->tgt = tgt; }
            b->ticks += ticks; b->n++; b->verts += dc.n_verts;
            break;
        }
    }
    s_prs_n++; s_prs_t += ticks;
}
static void prs_report(void)
{
    if (s_prs <= 0 || g.frames % 600u) return;
    static u64 t0n, t0c;
    struct timespec ts; timespec_get(&ts, TIME_UTC);
    const u64 nowns = (u64)ts.tv_sec * 1000000000ull + (u64)ts.tv_nsec, nowc = __builtin_ia32_rdtsc();
    if (t0n) {
        const double tpn = (double)(nowc - t0c) / (double)(nowns - t0n), f = 600.0;
        static const char* const kn[5] = { "inline/immediate", "arrays", "indexed-cached", "indexed-fetched", "other" };
        fprintf(stderr, "[pcr-ring] 600 frames: %.0f draws/frame outside lists, %.3f ms/frame, %.0f ns each; costliest buckets:\n",
                (double)s_prs_n / f, (double)s_prs_t / tpn / 1e6 / f, s_prs_n ? (double)s_prs_t / tpn / (double)s_prs_n : 0.0);
        for (int r = 0; r < 25; r++) {
            prs_b* best = NULL;
            for (u32 i = 0; i < PRS_N; i++) if (s_prsb[i].key && s_prsb[i].n && (!best || s_prsb[i].ticks > best->ticks)) best = &s_prsb[i];
            if (!best) break;
            fprintf(stderr, "[pcr-ring]   %-16s %s fp 0x%08X target 0x%08X: %6.1f draws/frame, %7.0f ns each, %.3f ms/frame, %.0f verts each\n",
                    kn[best->kind], best->fast ? "short-tail" : "whole-tail", best->fp, best->tgt, (double)best->n / f,
                    (double)best->ticks / tpn / (double)best->n, (double)best->ticks / tpn / 1e6 / f, (double)best->verts / (double)best->n);
            best->n = 0;
        }
    }
    memset(s_prsb, 0, sizeof s_prsb); s_prs_n = s_prs_t = 0;
    t0n = nowns; t0c = nowc;
}

static void sink_end(void* user, const rsx_dispatch* r)
{
    rsx_pcd_sync(PCD_WHY_DRAW);   /* (pc_draws) an engine draw: the collected ones before it */
    eng_dbg_draw_delay();   /* (sz1) bench only, default off (a call, no branch here: sink_end keeps its PGO profile) */
    /* (track C) PS3_RSX_DIGEST: the draw's state + packets as the engine starts it;
     * =check: against the split walker's hash of the same draw (g_rsx_tc_ref) */
    if (__builtin_expect(s_tc_dg != 0, 0) && g.ready) {
        const u64 ref = g_rsx_tc_ref;
        rsx_tc_draw((rsx_tc_state_hash(&g.rsx) ^ rsx_tc_pair_hash(0)) | 1u, ref != 0, ref);
    }
    if (__builtin_expect(s_tc_stats != 0, 0)) rsx_tc_src_draw(g_rsx_tc_src_exec != ~0u ? g_rsx_tc_src_exec : g_rsx_tc_src);
    if (__builtin_expect(s_fd_on < 0, 0) && g.ready) fd_init();   /* (fastdraw) PS3RECOMP_ENG_FASTDRAW */
    if (__builtin_expect(s_dl_stats != 0, 0)) {
        if (__builtin_expect(s_dl_cost != 0, 0)) {   /* (fastdraw) two marks back to back: one mark's own cost */
            const u64 c0 = dl_tsc(), c1 = dl_tsc();
            s_dlc.cal += c1 - c0; s_dlc.caln++;
        }
        u64 x0[5] = { 0, 0, 0, 0, 0 };
        if (s_dl_cost) { x0[0] = s_dlx_ts[0]; x0[1] = s_dlx_ts[1]; x0[2] = s_dlx_pk[0]; x0[3] = s_dlx_pk[1]; x0[4] = s_dlx_pk[2]; }
        const u64 t0 = dl_tsc();
        s_dl_path = DLP_WHOLE; s_dl_mt = t0;
        sink_end_body(user, r);
        const u64 t1 = dl_tsc();
        if (s_dl_cost) {
            s_dlc.st[s_dl_path][DLM_N - 1u] += t1 - s_dl_mt;
            s_dlc.ts[s_dl_path][0] += s_dlx_ts[0] - x0[0]; s_dlc.ts[s_dl_path][1] += s_dlx_ts[1] - x0[1];
            s_dlc.pk[s_dl_path][0] += s_dlx_pk[0] - x0[2]; s_dlc.pk[s_dl_path][1] += s_dlx_pk[1] - x0[3];
            s_dlc.pk[s_dl_path][2] += s_dlx_pk[2] - x0[4];
        }
        s_dlc.pt[s_dl_path] += t1 - t0; s_dlc.pn[s_dl_path]++;
        g_eng_bst_t = 0;
        s_dlc.ticks += t1 - t0;
        s_dlc.timed++;
    } else if (__builtin_expect(s_prs != 0, 0) && !g_pcr_in_list) {   /* (pcr) PS3_PC_RING_STATS */
        if (s_prs < 0) { const char* v = getenv("PS3_PC_RING_STATS"); s_prs = v && *v == '1'; }
        if (s_prs > 0) {
            const u64 f0 = s_fdn.fast + g_eng_fd_tex[4], t0 = __builtin_ia32_rdtsc();
            sink_end_body(user, r);
            prs_note(__builtin_ia32_rdtsc() - t0, s_fdn.fast + g_eng_fd_tex[4] != f0);
        } else sink_end_body(user, r);
    } else sink_end_body(user, r);
    if (__builtin_expect(s_fdv.armed != 0, 0)) fdv_check();   /* (fastdraw) VERIFY: the tail against the plan */
}

/* ---- (pcr) PS3_PC_RENDER bit 4: native draw lists (rsx_pcr_lists.c) --------------------------------------------
 * rsx_pcr_native_draw: stage B's native executor (built-once objects) takes a list's draw, or returns 0 and the
 * list's draw goes through the engine's sinks. rsx_pcr_list_done: after a list the delta engine starts over (the
 * list's state came through this thread's own dispatcher, not as the walker's blocks). */
#include "rsx_pcr_native.inc"
#include "rsx_city_mark.inc"     /* (city) PS3_PC_CITY: the static city, drawn at its mark in the command stream */

/* ---- (pc/fx) the particle emitters on the GPU (pc_fx.h) ---- */
static u32 eng_fx_layout_mask(void) { return __builtin_expect(s_fxdraw.on, 0) ? 1u << 0 | 1u << 3 | 1u << 8 | 1u << 9 | 1u << 10 : 0u; }
/* four corners of nothing: what the passes on the way read of a draw's vertices (HUD boxes); the real ones are the GPU's */
static void fx_fetch(const rsx_vertex_layout_plan* layout)
{
    s_ic_cur = NULL; s_ic_hit = 0; s_ic_ranged = 0; dc.refs_lazy = 0;
    dc.consecutive = 1; dc.plan_stale = 0;
    s_dl_pv = NULL; s_dl_psig = 0; s_icp_n = 0;
    dc.layout = *layout;
    dc.vbuf = 0; dc.vbuf_hit = 0; dc.raw = 0; dc.vce = NULL; dc.pre_map = NULL;
    dc.n_refs = dc.n_cuts = 0; dc.refs_remapped = 0;
    if (!dc_reserve_refs(4) || !dc_reserve_verts(4ull * layout->stride)) { dc.fetch_ok = 0; return; }
    for (u32 k = 0; k < 4; k++) { dc.refs[k].vertex_id = k; dc.refs[k].base_index = 0; }
    memset(dc.verts, 0, (size_t)4u * layout->stride);
    dc.n_refs = dc.n_source_refs = dc.n_verts = 4;
}
/* (PS3_PC_FX_HIT) the scene's depth is cleared: a picture begins. Its camera (as gfx_camera, rsx_guns_fx.inc) and where its depth is */
static struct { u32 loc, off; pc_gfx_view cam; int ok; } s_fxsc;
static void fx_scene_clear(void)
{
    rsx_dsp_surface sf;
    rsx_dsp_get_surface(&g.rsx, &sf);
    if (sf.clip_w != g.width || sf.clip_h != g.height) return;           /* a shadow map's, a mirror's */
    s_fxsc.loc = sf.zeta_location; s_fxsc.off = sf.zeta_offset;
    s_fxsc.ok = gfx_camera_read(&s_fxsc.cam);
}
/* the packet p is of this picture: the same eye. Else (a loading screen, a cut) nothing is in its particles' way for a frame */
static void fx_scene_put(const pc_fx_packet* p)
{
    pc_fx_scene* const o = &g_pc_fx_scene;
    o->ok = 0;
    if (!s_fxsc.ok || !(pc_fx_hit_on() || pc_fx_fluid_on())) return;
    const pc_gfx_view* c = &s_fxsc.cam;
    float d = 0;
    for (int k = 0; k < 3; k++) d += (c->eye[k] - p->g.eye[k]) * (c->eye[k] - p->g.eye[k]);
    const int z = po_zslot(s_fxsc.loc, s_fxsc.off);
    { static u32 n, bad; n++; bad += !(d < 100.0f) || z < 0; static int say = -1; if (say < 0) { const char* e = getenv("PS3_PC_FX_HIT_LOG"); say = e && *e == '1'; }
      if (say && n % 300u == 1u) { pc_fx_stats st; pc_fx_stats_get(&st); fprintf(stderr, "[fxhit] %u packets, %u not of this picture; depth %d, near %.1f, eye off by %.2f cm; %llu hits\n", n, bad, z, (double)pc_fp_near(), (double)sqrtf(d), (unsigned long long)st.hits); } }
    if (!(d < 100.0f) || z < 0) return;
    memcpy(o->eye, c->eye, 12); memcpy(o->right, c->right, 12); memcpy(o->up, c->up, 12); memcpy(o->ahead, c->ahead, 12);
    o->tan[0] = c->tan[0]; o->tan[1] = c->tan[1]; o->near_ = pc_fp_near(); if (!(o->near_ > 0.0f)) o->near_ = 10.0f;
    o->depth = g.zdepths[z].handle; o->w = g.width; o->h = g.height; o->ok = 1;
}
/* the packets up to this draw's (0: the frame is over), in order */
static void eng_fx_packets(u32 handle)
{
    const pc_fx_packet* p;
    while ((p = pc_fx_next(handle)) != NULL) {
        fx_scene_put(p);
        if (g.be->fx_run && p->n_em) pcd_be()->fx_run(g.be->user, p);
        for (u32 k = 0; k < p->n_em; k++) s_fxbox[p->em[k].a[0] & (PC_FX_SLOTS - 1u)] = p->box[k];
        pc_fx_packet_done(p->serial);
    }
}
/* rsx_pcr_lists.c, PCR_OP_FX: 1 = the draw that follows is parts start .. end - 1 of this emitter */
int rsx_draw_engine_fx_begin(u32 handle, u32 span)
{
    s_fxdraw.on = 0;
    if (!g.ready || !g.be->fx_run || !g.be->fx_draw) return 0;
    eng_fx_packets(handle);
    s_fxdraw.handle = handle; s_fxdraw.start = span & 0xFFFFu; s_fxdraw.end = span >> 16;
    if (s_fxdraw.start >= s_fxdraw.end || s_fxdraw.end > PC_FX_WHOLE) return 0;
    if (!pc_fx_current(handle)) { s_fxdraw.late++; return 0; }
    return s_fxdraw.on = 1;
}
void rsx_draw_engine_fx_end(void) { s_fxdraw.on = 0; if (s_dl_on > 0) s_dl.valid = 0; }

void rsx_pcr_list_done(rsx_dispatch* e, u32 ndraws)
{
    (void)e; (void)ndraws;
    if (!g_pcd_hold) rsx_pcd_sync(PCD_WHY_LIST);   /* (pc_draws) no split: nothing else ends the batch in time */
    if (s_dl_on > 0) s_dl.valid = 0;
}

static void sink_clear(void* user, const rsx_dispatch* r, u32 mask)
{
    (void)user; (void)r;
    if (!g.ready) return;
    rsx_pcd_sync(PCD_WHY_CLEAR);   /* (pc_draws) */
    s_dl_ev++;   /* (rnd1) PS3RECOMP_ENG_DELTA: the next draw goes the whole way */
    if (s_post_on) post_clear(mask);   /* (post) */
    if (__builtin_expect(s_gfx.on, 0)) gfx_clear(mask);   /* (guns) */
    if ((mask & RSX_CLEAR_DEPTH) && (pc_fx_hit_on() || pc_fx_fluid_on())) fx_scene_clear();
    u32 targets[RSX_BE_MAX_COLOR_TARGETS];
    const u32 n_targets = eng_current_target_set(targets);
    if (!n_targets) return;

    /* PS3RECOMP_ENG_MRTLOG=2: each distinct colour clear -- which channels
     * CLEAR_SURFACE names, the value, and the targets it lands on. */
    { static int on = -1; if (on < 0) { const char* e = getenv("PS3RECOMP_ENG_MRTLOG"); on = e ? atoi(e) : 0; }
      if (on >= 2 && (mask & 0xF0u)) {
          static u64 seen[512]; static u32 ns;
          u64 key = ((u64)(mask & 0xF3u) << 56) ^ rsx_dsp_clear_color(&g.rsx);
          for (u32 t = 0; t < n_targets; t++) key = key * 1099511628211ull ^ g.surfaces[targets[t]].offset;
          u32 k = 0; while (k < ns && seen[k] != key) k++;
          if (k == ns && ns < 512) { seen[ns++] = key;
              fprintf(stderr, "[clr] mask=0x%02X color=0x%08X targets=%u", mask & 0xF3u,
                      rsx_dsp_clear_color(&g.rsx), n_targets);
              for (u32 t = 0; t < n_targets; t++)
                  fprintf(stderr, " %c=0x%08X/h%u", 'A' + (int)t, g.surfaces[targets[t]].offset,
                          g.surfaces[targets[t]].handle);
              fprintf(stderr, "\n"); } } }
    if (mask & (RSX_CLEAR_COLOR_R | RSX_CLEAR_COLOR_G |
                RSX_CLEAR_COLOR_B | RSX_CLEAR_COLOR_A)) {
        const u32 c = rsx_dsp_clear_color(&g.rsx);
        const float rgba[4] = {
            (float)((c >> 16) & 0xFF) / 255.0f,
            (float)((c >>  8) & 0xFF) / 255.0f,
            (float)( c        & 0xFF) / 255.0f,
            (float)((c >> 24) & 0xFF) / 255.0f,
        };
        /* Every target the set names, not only A: a deferred pass clears its
         * whole G-buffer in one CLEAR_SURFACE, and B, C and D would otherwise
         * keep whatever the last frame left in them. */
        for (u32 i = 0; i < n_targets; i++)
            { if (ST_ON) st_write(targets[i], 1);   /* (#194) the backend clears all of it, every channel */
              pcd_be()->clear_color(g.be->user, g.surfaces[targets[i]].handle, rgba); }
    }
    if (mask & (RSX_CLEAR_DEPTH | RSX_CLEAR_STENCIL)) {
        rsx_dsp_surface sf;
        rsx_dsp_get_surface(&g.rsx, &sf);
        /* [shadow] a scaled shadow map's depth is cleared at the size its
         * draws make it (else the first clear of a session made a 1x zeta the
         * first draw then replaced); 1x: ckq 4, the lookup exactly as before */
        const u32 ckq = eng_shres_scaled(targets[0]) ? g.surfaces[targets[0]].kq : 4u;
        const u32 zslot = eng_zdepth_get(sf.zeta_location, sf.zeta_offset,
                                         eng_fxres_px(sf.clip_w, ckq), eng_fxres_px(sf.clip_h, ckq));
        if (zslot == ENG_INVALID) return;
        if (ckq > 4u) s_shres_st.clears++;   /* [shadow] */
        u32 flags = 0;
        if (mask & RSX_CLEAR_DEPTH)   flags |= RSX_BE_CLEAR_DEPTH;
        if (mask & RSX_CLEAR_STENCIL) flags |= RSX_BE_CLEAR_STENCIL;
        /* ZSTENCIL_CLEAR_VALUE is Z24S8: depth24 << 8 | stencil8, with the
         * nv40 reset 0xFFFFFF00 seeded by rsx_dispatch_init, so a stream that
         * never writes it still clears to 1.0 / 0. */
        const u32 zs = rsx_dsp_reg(&g.rsx, M_ZSTENCIL_CLEAR);
        pcd_be()->clear_depth_stencil(g.be->user, g.zdepths[zslot].handle, flags,
                                  zs ? (float)(zs >> 8) / 16777215.0f : 1.0f,
                                  (u8)(zs & 0xFFu));
        g.zdepths[zslot].cleared = 1;
        if (mask & RSX_CLEAR_DEPTH) {
            eng_shc_slot_cleared(zslot);   /* [shcache] */
            if ((int)zslot == s_psm.slot) psm_end();
            /* A clear invalidates the older published depth image; the next
             * texture consumer resolves the newly written pass exactly once. */
            g.zdepths[zslot].had_write = 0;
            g.zdepths[zslot].snapshot_valid = 0; g.zdepths[zslot].crop_z_valid = 0;
            g.zdepths[zslot].snapshot_rgba_valid = 0; g.zdepths[zslot].crop_valid = 0;
        }
    }
}

/* Resolve a flip's buffer id to a REGISTERED surface rather than whatever is
 * currently bound: the live target at that instant is often an offscreen
 * shadow or post-process surface, and copying it presents black despite the
 * scene's draws having executed (rsx_live_draw.c:7557-7570). */
static u32 eng_present_surface(u32 buffer_id)
{
    if (buffer_id < 8 && g.display_buffers[buffer_id].valid) {
        const eng_display_buffer* d = &g.display_buffers[buffer_id];
        u32 best = ENG_INVALID;
        for (u32 i = 0; i < g.n_surfaces; i++)
            if (g.surfaces[i].handle && g.surfaces[i].location == d->location &&
                g.surfaces[i].offset == d->offset &&
                (best == ENG_INVALID || g.surfaces[i].stamp > g.surfaces[best].stamp))
                best = i;
        if (best != ENG_INVALID) return best;
    }
    return eng_current_surface();
}

/* PS3RECOMP_ENG_CONSTLOG=<file>: one line per draw (colour target, clip,
 * count; every non-zero transform constant for the first 4 draws) for world
 * frames (>5000 draws), every 50th such frame, at most 3. Same shape as
 * RPCS3's RPCS3_DRAWLOG with RPCS3_DRAWLOG_CONSTS=4, so the camera matrices
 * can be compared. */
static char*  s_cl_buf;
static size_t s_cl_len, s_cl_cap;
static u32    s_cl_n;
static FILE* eng_constlog_file(void)
{
    static FILE* f = (FILE*)-1;
    if (f == (FILE*)-1) { const char* e = getenv("PS3RECOMP_ENG_CONSTLOG"); f = e ? fopen(e, "w") : NULL; }
    return f;
}
static void eng_constlog_draw(u32 rt, u32 cw, u32 ch, u32 n, int indexed)
{
    if (!eng_constlog_file()) return;
    if (s_cl_cap - s_cl_len < 65536) {
        size_t nc = s_cl_cap ? s_cl_cap * 2 : (1u << 20);
        char* nb = (char*)realloc(s_cl_buf, nc);
        if (!nb) return;
        s_cl_buf = nb; s_cl_cap = nc;
    }
    int k = snprintf(s_cl_buf + s_cl_len, s_cl_cap - s_cl_len, "D%u rt=%x clip=%ux%u n=%u idx=%d",
                     s_cl_n++, rt, cw, ch, n, indexed);
    s_cl_len += (size_t)k;
    for (u32 c = 0; c < RSX_DSP_NUM_CONSTANTS && s_cl_n <= 4; c++) {
        if (!(g.rsx.constants[c][0] | g.rsx.constants[c][1] | g.rsx.constants[c][2] | g.rsx.constants[c][3])) continue;
        if (s_cl_cap - s_cl_len < 128) break;
        float v[4]; memcpy(v, g.rsx.constants[c], 16);
        k = snprintf(s_cl_buf + s_cl_len, s_cl_cap - s_cl_len, " c%u=%g,%g,%g,%g", c, v[0], v[1], v[2], v[3]);
        s_cl_len += (size_t)k;
    }
    s_cl_buf[s_cl_len++] = '\n';
}
/* a test's marker file, made beside the drawing: on a busy hard disk opening it took 860 ms, and the test showed a freeze no player has */
#ifdef _WIN32
static DWORD WINAPI eng_mark_thread(void* path) { FILE* f = fopen((const char*)path, "w"); if (f) fclose(f); return 0; }
static void eng_mark_file(const char* path)
{
    HANDLE t = CreateThread(NULL, 0, eng_mark_thread, (void*)(uintptr_t)path, 0, NULL);
    if (t) CloseHandle(t); else eng_mark_thread((void*)(uintptr_t)path);
}
#else
static void eng_mark_file(const char* path) { FILE* f = fopen(path, "w"); if (f) fclose(f); }
#endif
static void eng_constlog_frame_end(void)
{
    static u32 big, dumped;
    FILE* f = eng_constlog_file();
    if (!f) return;
    if (s_cl_n > 5000 && dumped < 3 && (big++ % 50) == 0) {
        fprintf(f, "---- frame %u draws=%u ----\n", g.frames, s_cl_n);
        /* Where does the camera live? Find a constant row's xyz (default c268,
         * PS3RECOMP_ENG_CONSTLOG_FIND=<n>) as the guest stored it (big-endian
         * floats) in guest memory. */
        { extern uint8_t* vm_base;
          uint8_t pat[12];
          for (int k = 0; k < 3; k++) {
              static int s_row = -1;
              if (s_row < 0) { const char* e = getenv("PS3RECOMP_ENG_CONSTLOG_FIND"); s_row = e ? atoi(e) : 268; }
              u32 w = g.rsx.constants[s_row][k];
              pat[k*4] = (uint8_t)(w >> 24); pat[k*4+1] = (uint8_t)(w >> 16);
              pat[k*4+2] = (uint8_t)(w >> 8); pat[k*4+3] = (uint8_t)w;
          }
          int hits = 0;
#if defined(__APPLE__)
          /* Only readable host regions: most of the 4 GB window is PROT_NONE. */
          if (vm_base && (pat[0] | pat[1] | pat[4] | pat[5])) {
              mach_vm_address_t addr = (mach_vm_address_t)(uintptr_t)vm_base;
              const mach_vm_address_t end = addr + 0x100000000ull;
              while (addr < end && hits < 24) {
                  mach_vm_size_t size = 0; vm_region_basic_info_data_64_t info;
                  mach_msg_type_number_t cnt = VM_REGION_BASIC_INFO_COUNT_64; mach_port_t obj;
                  if (mach_vm_region(mach_task_self(), &addr, &size, VM_REGION_BASIC_INFO_64,
                                     (vm_region_info_t)&info, &cnt, &obj) != KERN_SUCCESS) break;
                  if (addr >= end) break;
                  if (info.protection & VM_PROT_READ) {
                      const uint8_t* p0 = (const uint8_t*)(uintptr_t)addr;
                      mach_vm_size_t lim = (addr + size > end ? end - addr : size);
                      for (mach_vm_size_t o = 0; o + 12 <= lim && hits < 24; o += 4)
                          if (p0[o] == pat[0] && !memcmp(p0 + o, pat, 12)) {
                              fprintf(f, "  find-row xyz found at EA 0x%08X\n",
                                      (u32)((uintptr_t)(p0 + o) - (uintptr_t)vm_base));
                              hits++;
                          }
                  }
                  addr += size;
              }
          }
#endif
        }
        fwrite(s_cl_buf, 1, s_cl_len, f);
        fflush(f);
        dumped++;
    }
    s_cl_len = 0; s_cl_n = 0;
}

/* FPSLOG: where presents come from. 0 = the FIFO's flip (sink_flip), 1 = a
 * host call (rsx_draw_engine_present / _present_buffer). */
static int s_present_src;
static u32 s_pres_n[2], s_pres_drew[2];
static u64 s_pres_ns[2];
static u64 eng_ds_now(void);

volatile u32 g_eng_present_n;   /* (drawfast) presents so far (rsx_split.c PS3RECOMP_DRAWFAST_AB counts frames by it) */
static void eng_present(u32 buffer_id)
{
    g_eng_present_n++;
    if (!g.ready) return;
    rsx_pcd_sync(PCD_WHY_PRESENT);   /* (pc_draws) */
    s_dl_ev++;   /* (rnd1) PS3RECOMP_ENG_DELTA */
    if (s_post_on) post_sync();   /* (post) */
    dl_frame_report();
    /* (rsx5) PS3RECOMP_LIMITS: this frame's uses */
    rsx_lim_use(RSX_LIM_DROPS, s_drops_frame); s_drops_frame = 0;
    rsx_lim_use(RSX_LIM_TEXCACHE, s_tex_ws); s_tex_ws = 0;
    rsx_lim_use(RSX_LIM_SURFACES, g.n_surfaces);
    rsx_lim_use(RSX_LIM_ZDEPTHS, g.n_zdepths);
    rsx_lim_use(RSX_LIM_VCACHE, s_vc_used);
    rsx_lim_use(RSX_LIM_VCACHE_MB, s_vc_bytes >> 20);
    rsx_lim_use(RSX_LIM_ICACHE, s_ic_used);
    rsx_lim_use(RSX_LIM_ICACHE_MB, s_ic_bytes >> 20);
    /* PS3_TOGGLE_FILE runs: the Lighting page's names from the toggle file,
     * once a presented frame (one load and out otherwise). Here, not in
     * sink_flip: inFAMOUS 2 presents through rsx_draw_engine_present (the
     * host flip), and its FIFO carries no flip method. */
    { const unsigned ch = ps3_lightfx_test_poll();
      if (ch & (1u << PS3_LFX_SOFT_SHADOWS)) eng_soft_shadows_set(ps3_lightfx_get(PS3_LFX_SOFT_SHADOWS));
      if (ch) fprintf(stderr, "[light] test toggles applied: soft shadows %d, ssao %d, strength %d%%, dither %d, "
                      "tone %d/%d/%d, clarity %d\n",
                      ps3_lightfx_get(PS3_LFX_SOFT_SHADOWS), ps3_lightfx_get(PS3_LFX_SSAO),
                      ps3_lightfx_get(PS3_LFX_SSAO_STRENGTH), ps3_lightfx_get(PS3_LFX_LIGHT_DITHER),
                      ps3_lightfx_get(PS3_LFX_TONE_SHADOWS), ps3_lightfx_get(PS3_LFX_TONE_MIDTONES),
                      ps3_lightfx_get(PS3_LFX_TONE_HIGHLIGHTS), ps3_lightfx_get(PS3_LFX_CLARITY)); }
    eng_mods_poll();   /* the PC menu switched texture packs or their dump (and the tests' toggle file) */
    eng_shres_frame();   /* [shadow] every 600 frames: caster draws and clears into the scaled maps */
    const u32 target = eng_present_surface(buffer_id);
    if (target == ENG_INVALID) { if (__builtin_expect(s_fs_on > 0, 0)) s_fs_noshow++; return; }   /* (flicker064) */
    if (getenv("PS3RECOMP_METAL_FRAME_DUMP") && g.frames % 120 == 0) {
        u32 current = eng_current_surface();
        fprintf(stderr, "[rsx capture] frame=%u buffer=%u selected=%u current=%u draws=%u surfaces=%u\n",
                g.frames, buffer_id, target, current, g.guest_draws, g.n_surfaces);
        for (u32 i = 0; i < g.n_surfaces; ++i)
            fprintf(stderr, "[rsx capture] surface %u loc=%u offset=%08X size=%ux%u handle=%u\n",
                    i, g.surfaces[i].location, g.surfaces[i].offset,
                    g.surfaces[i].w, g.surfaces[i].h, g.surfaces[i].handle);
    }
    g.last_present_surface = target;
    if (s_post_on) post_present(target);   /* (post) */
    if (s_st_on) st_present();   /* (#194) */
    if (__builtin_expect(s_gfx.on, 0)) gfx_present();   /* (guns) */
    /* PS3RECOMP_ENG_PRESENT_OFFSET=<hex>: present the registered surface at
     * that offset instead (as it stands at the end of the frame), to look
     * at an intermediate render target. */
    { static int on = -1; static u32 off;
      if (on < 0) { const char* e = getenv("PS3RECOMP_ENG_PRESENT_OFFSET");
                    on = e ? 1 : 0; if (e) off = (u32)strtoul(e, NULL, 16); }
      if (on) for (u32 i = 0; i < g.n_surfaces; ++i)
          if (g.surfaces[i].offset == off) { pcd_be()->present(g.be->user, g.surfaces[i].handle); goto presented; } }
    /* PS3_ASPECT_HUD_AFTER: a frame of overlay alone (no composite in it or
     * the one before) is presented with black bars beside its 16:9. */
    if (g.be->set_hud && s_hud_n > 0 && g.guest_draws && s_hud_frame == g.frames) {
        { extern unsigned long long ps3_ms_now(void);
          const int raw = !s_hud_after && (!s_hud_seen || s_hud_slice - s_hud_seen > 1u);
          if (s_hud_after) { s_ov_mode = 0; s_ov_cnt = 0; }
          else if (raw && inf2_movie_playing()) s_ov_mode = 1;   /* (#213) */
          else if (g.guest_draws >= ENW_MIN_DRAWS) {
              if (!raw) s_ov_cnt = 0;
              else {
                  const unsigned long long now = ps3_ms_now();
                  if (!s_ov_cnt) s_ov_t0 = now;
                  if (++s_ov_cnt >= ENW_FRAMES && now - s_ov_t0 >= ENW_MS) s_ov_mode = 1;
              }
          } }
        eng_hud_next_frame_log();   /* (#47) WIDE_LOG */
        const int bars = !s_hud_after && s_ov_mode;
        { static int wl = -1; static int last = -1;   /* PS3RECOMP_WIDE_LOG=1: a change of the bars verdict (GitHub #47) */
          if (wl < 0) { const char* e = getenv("PS3RECOMP_WIDE_LOG"); wl = e && *e == '1'; }
          if (wl && bars != last) { fprintf(stderr, "[widebars] frame %u slice %u: %s (composite seen in slice %u, after=%d, draws %u)\n",
                                            g.frames, (unsigned)s_hud_slice, bars ? "BARS (frame judged overlay-only)" : "3D frame", (unsigned)s_hud_seen, (int)s_hud_after, g.guest_draws); last = bars; } }
        g.be->set_hud(g.be->user, bars ? 3 : 4, 0);
        s_pcr_hud_v = bars ? 3 : 4; s_pcr_hud_w = 0;   /* (pcr) */
    }
    { const u64 t = eng_ds_now();
      pcd_be()->present(g.be->user, g.surfaces[target].handle);
      const int src = s_present_src;
      s_pres_n[src]++; s_pres_drew[src] += g.guest_draws != 0;
      s_pres_ns[src] += eng_ds_now() - t; }
presented:;
    /* PS3RECOMP_ENG_FPSLOG=1: per 10 s, the frame rate -- presents that drew
     * something since the previous present -- and every present bucketed by
     * how many draws preceded it. A present with no draws re-shows an image
     * the title already presented, so it is not a frame; "world" (>1000
     * draws) separates a full 3D frame from a light 2D one. */
    { static int on = -1; static u32 pf, b0, b1, bw; static time_t t0;
      if (on < 0) on = getenv("PS3RECOMP_ENG_FPSLOG") ? 1 : 0;
      if (on) { pf++;
          if (!g.guest_draws) b0++; else if (g.guest_draws > 1000) bw++; else b1++;
          time_t now = time(NULL); if (!t0) t0 = now;
          if (now - t0 >= 10) {
              const double dt = (double)(now - t0);
              fprintf(stderr, "[rsx fps] %.2f fps (%u frames in %lds: %u world, %u light);"
                      " %u presents, %u with no draws\n",
                      (b1 + bw) / dt, b1 + bw, (long)(now - t0), bw, b1, pf, b0);
              fprintf(stderr, "[rsx fps] presents by source: fifo flip %u (%u drew, %.1f ms in present),"
                      " host %u (%u drew, %.1f ms in present)\n",
                      s_pres_n[0], s_pres_drew[0], s_pres_ns[0] / 1e6,
                      s_pres_n[1], s_pres_drew[1], s_pres_ns[1] / 1e6);
              memset(s_pres_n, 0, sizeof s_pres_n); memset(s_pres_drew, 0, sizeof s_pres_drew);
              memset(s_pres_ns, 0, sizeof s_pres_ns);
              pf = b0 = b1 = bw = 0; t0 = now; } } }
    /* PS3RECOMP_ENG_MEMSNAP=<sec>[/<sec>..]:<dir>:<hexEA>:<hexLen>[,<hexEA>:<hexLen>..]:
     * DIAGNOSTIC. Raw guest bytes of every listed range, written to
     * <dir>/t<sec>_<EA>.bin at each listed time (seconds after the first
     * draw), so heap structures can be walked offline (pointers followed
     * within the dumped ranges) and compared between game states. */
    { static int sinit; static u32 ssec[8], nsec, sdone; static char sdir[400];
      static u32 sea[32], slen[32], nr; static struct timespec st0;
      if (!sinit) { sinit = 1; const char* e = getenv("PS3RECOMP_ENG_MEMSNAP");
          if (e) { char* d = (char*)e;
              while (nsec < 8) { ssec[nsec++] = (u32)strtoul(d, &d, 10); if (*d == '/') d++; else break; }
              if (*d == ':') { d++; const char* c = strchr(d, ':'); size_t n = c ? (size_t)(c - d) : 0;
                  if (n && n < sizeof sdir) { memcpy(sdir, d, n); sdir[n] = 0; d = (char*)c + 1;
                      while (*d && nr < 32) { sea[nr] = (u32)strtoul(d, &d, 16); if (*d != ':') break;
                          slen[nr] = (u32)strtoul(d + 1, &d, 16); nr++; if (*d == ',') d++; else break; } } }
              clock_gettime(CLOCK_MONOTONIC, &st0); } }
      if (nr && sdone < nsec) {
          struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
          const double el = (double)(now.tv_sec - st0.tv_sec) + (double)(now.tv_nsec - st0.tv_nsec) * 1e-9;
          if (el >= (double)ssec[sdone]) {
              extern uint8_t* vm_base;
              for (u32 i = 0; i < nr && vm_base; i++) {
                  char path[512]; snprintf(path, sizeof path, "%s/t%u_%08X.bin", sdir, ssec[sdone], sea[i]);
                  FILE* f = fopen(path, "wb"); if (f) { fwrite(vm_base + sea[i], 1, slen[i], f); fclose(f); } }
              fprintf(stderr, "[rsx memsnap] t=%us: %u range(s) -> %s\n", ssec[sdone], nr, sdir);
              sdone++;
          } } }
    /* PS3RECOMP_ENG_MEMDUMP=<hexEA>:<hexLen>:<worldframe>[:file]: at that world
     * frame, write the guest range as hex words, 16 bytes per line -- the same
     * format as the RPCS3 oracle's RPCS3_LP_DUMP, so the two diff directly.
     * "<n>s" in place of the frame dumps n seconds after the first frame
     * (world-frame counts drift with load times; capture.sh timings do not). */
    { static const char* md = (const char*)-1; static u32 dea, dlen, dat, dn, dsec; static char dpath[512];
      static struct timespec dt0;
      if (md == (const char*)-1) { md = getenv("PS3RECOMP_ENG_MEMDUMP");
          if (md) { char* d; dea = (u32)strtoul(md, &d, 16); dlen = (u32)strtoul(d + 1, &d, 16);
                    dat = (u32)strtoul(d + 1, &d, 10);
                    if (*d == 's') { dsec = dat; dat = 0; d++; }
                    snprintf(dpath, sizeof dpath, "%s", *d == ':' ? d + 1 : "/tmp/our_memdump.txt");
                    clock_gettime(CLOCK_MONOTONIC, &dt0); } }
      int due = 0;
      if (md && dsec && !dn) { struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
          if ((double)(now.tv_sec - dt0.tv_sec) + (double)(now.tv_nsec - dt0.tv_nsec) * 1e-9 >= (double)dsec) { dn = 1; due = 1; } }
      else if (md && !dsec && g.guest_draws > 1000 && ++dn == dat) due = 1;
      if (due) {
          fprintf(stderr, "[rsx memdump] 0x%08X+0x%X -> %s\n", dea, dlen, dpath);
          extern uint8_t* vm_base;
          FILE* f = fopen(dpath, "w");
          if (f && vm_base) {
              for (u32 o = 0; o < dlen; o += 16) {
                  fprintf(f, "%08x:", dea + o);
                  for (u32 k = 0; k < 16; k += 4) {
                      const uint8_t* q = vm_base + dea + o + k;
                      fprintf(f, " %02x%02x%02x%02x", q[0], q[1], q[2], q[3]);
                  }
                  fprintf(f, "\n");
              }
          }
          if (f) fclose(f);
      } }
    /* PS3RECOMP_ENG_MEMPROBE=<loc>:<hex offset>:<bytes>: on world frames, how
     * much of that guest range is nonzero (is a texture's source populated?). */
    { static const char* me = (const char*)-1; static u32 mloc, moff, mlen;
      if (me == (const char*)-1) { me = getenv("PS3RECOMP_ENG_MEMPROBE");
          if (me) { char* d; mloc = (u32)strtoul(me, &d, 10); moff = (u32)strtoul(d + 1, &d, 16); mlen = (u32)strtoul(d + 1, 0, 0); } }
      if (me && g.guest_draws > 1000) { static u32 n; if ((n++ % 20) == 0) {
          const u8* q = eng_guest_ptr(NULL, mloc, moff, mlen);
          u32 nz = 0, hsh = 2166136261u; if (q) for (u32 k = 0; k < mlen; k++) { nz += q[k] != 0; hsh = (hsh ^ q[k]) * 16777619u; }
          fprintf(stderr, "[rsx memprobe] world frame %u: loc %u off 0x%08X: %u/%u nonzero hash %08X first %02X%02X%02X%02X%s\n",
                  n - 1, mloc, moff, nz, mlen, hsh, q && mlen >= 4 ? q[0] : 0, q && mlen >= 4 ? q[1] : 0,
                  q && mlen >= 4 ? q[2] : 0, q && mlen >= 4 ? q[3] : 0, q ? "" : " (unmapped)"); } } }
    /* PS3RECOMP_ENG_PROBE=<hex offset>[,<file.ppm>]: on world frames, read
     * back the newest target at that guest address and print its mean --
     * handles are not stable across runs, addresses are. */
    { static const char* pe = (const char*)-1; static u32 paddr; static const char* ppath;
      if (pe == (const char*)-1) { pe = getenv("PS3RECOMP_ENG_PROBE");
          if (pe) { char* d; paddr = (u32)strtoul(pe, &d, 16); ppath = (*d == ',') ? d + 1 : NULL; } }
      if (pe && g.guest_draws > 1000 && g.be->readback) {
          static u32 nprobe;
          if ((nprobe++ % 20) == 0) {
              u32 best = ENG_INVALID;
              for (u32 i = 0; i < g.n_surfaces; i++)
                  if (g.surfaces[i].handle && g.surfaces[i].offset == paddr &&
                      (best == ENG_INVALID || g.surfaces[i].w * g.surfaces[i].h > g.surfaces[best].w * g.surfaces[best].h)) best = i;
              if (best != ENG_INVALID) {
                  const u32 w = g.surfaces[best].w, h = g.surfaces[best].h;
                  u8* px = (u8*)malloc((size_t)w * h * 4);
                  if (px) {
                      pcd_be()->readback(g.be->user, g.surfaces[best].handle, 0, 0, w, h, px, w * 4);
                      unsigned long long sum = 0;
                      for (u32 k = 0; k < w * h; k++) sum += px[k * 4] + px[k * 4 + 1] + px[k * 4 + 2];
                      fprintf(stderr, "[rsx probe] world frame %u: 0x%08X %ux%u fmt %d mean rgb %.2f\n",
                              nprobe - 1, paddr, w, h, (int)g.surfaces[best].fmt, (double)sum / (3.0 * w * h));
                      if (ppath) { FILE* f = fopen(ppath, "wb");
                          if (f) { fprintf(f, "P6\n%u %u\n255\n", w, h);
                              for (u32 k = 0; k < w * h; k++) fwrite(px + k * 4, 1, 3, f); fclose(f); } }
                      free(px);
                  }
              }
          } } }
    eng_constlog_frame_end();
    /* PS3RECOMP_ENG_WORLD_MARK=<path>: create the file on the first world
     * frame (a frame with more than 2500 guest draws), for PAD_SCRIPT_WAIT. */
    { static const char* mark = (const char*)-1; static int done; static long after; static unsigned long long t0;
      if (mark == (const char*)-1) { mark = getenv("PS3RECOMP_ENG_WORLD_MARK");
          /* PS3RECOMP_ENG_WORLD_MARK_AFTER=<sec>: not before that many seconds
           * after the first present -- the in-engine cutscene that opens the
           * save is a world frame too; the pad script's X presses end it. */
          const char* a = getenv("PS3RECOMP_ENG_WORLD_MARK_AFTER"); after = a ? atol(a) : 0; }
      if (mark && !done) {
          extern unsigned long long ps3_ms_now(void);
          if (!t0) t0 = ps3_ms_now();
          if (g.guest_draws + s_city_objects > 2500 && ps3_ms_now() - t0 >= (unsigned long long)after * 1000ull) {
              done = 1; eng_mark_file(mark);
              fprintf(stderr, "[rsx engine] world mark: frame %u, %u draws -> %s\n", g.frames, g.guest_draws, mark); } } }
    if (__builtin_expect(s_fs_on > 0, 0)) eng_fs_frame_end(buffer_id, target, s_present_src);   /* (flicker064) PS3RECOMP_ENG_FRAMESIG */
    eng_fx_packets(0);   /* (pc/fx) packets nobody drew from: their births must not be lost */
    g.frames++;
    eng_tp_report();              /* (native/gfx) the [texprep] line every 600 frames */
    rsx_georeg_frame(g.frames);   /* (pcr) PS3_PC_RENDER: the registry's ages and its [pcr] line every 600 frames */
    dl_mo_report();               /* (pcr) the material objects' [pcr] line every 600 frames */
    prs_report();                 /* (pcr) PS3_PC_RING_STATS */
    { extern void rsx_pcr_lists_report(u32 frame); rsx_pcr_lists_report(g.frames); eng_raw_report(); }   /* (pcr) native lists */
    eng_wtblk_report();   /* (wtblk) PS3RECOMP_WTBLK_STATS=1 */
    np_ahead();           /* (hitch20) the native executor's tables, while the title runs */
    eng_cache_sweep();    /* (render spoons 1) PS3_PC_CACHE_SPOON: the caches' dead keys, a slice a frame */
    eng_city_ahead(); eng_city_tex_sweep(); /* (city) the textures its materials draw with, a slice a frame */
    eng_nps_sweep();      /* (skin-store) the native skinned meshes nobody draws any more, a slice a frame */
    eng_cache_report();   /* (render spoons) the [spoonfix] cache line every 600 frames */
    eng_hs_frame();      /* (GitHub #174) PS3RECOMP_HUD_SCALE: the next frame's */
    eng_fd_hud_note();   /* (deck) PS3RECOMP_ENG_FASTDRAW_HUD: a new frame (and the overlay verdict above) */
    rsx_tc_frame();   /* (track C) the digest's frame line, the counters */
    if (__atomic_load_n(&s_fx_dof_mode, __ATOMIC_RELAXED) == 2) eng_fx_dof_frame();   /* (dofov) =play */
    if (rsx_wt_mode_fast()) rsx_wt_frame(g.frames);
    s_icon_gen = rsx_button_icons_frame();
    { static int was; const int dot = gfx_dot(); if (dot != was) { was = dot; rsx_button_icons_dot(dot); s_ring_gen++; s_tex_tgen++; } }   /* (guns) a dot in the aiming circle's place */
    eng_ds_frame_end(g.guest_draws);
    {   static uint64_t* n;
        if (!n) n = pc_stat_slot("Drawing", "game draws", "draws the game asked for in this frame", PC_STAT_COUNT);
        pc_stat_add(n, g.guest_draws); }
    pc_stats_frame();     /* every system's counters: the debug tool (F4), the benchmark */
    eng_city_frame();     /* (city) */
    g.last_guest_draws = g.guest_draws;
    g.guest_draws = 0;
}

static void sink_flip(void* user, const rsx_dispatch* r, u32 arg)
{
    (void)user; (void)r;
    g.last_flip_buffer = arg & 7u;
    eng_present(g.last_flip_buffer);
}

/* ---- public API ---------------------------------------------------------- */

void rsx_draw_engine_set_backend(const rsx_draw_backend* backend)
{
    g.be = backend;
}

void rsx_draw_engine_set_default(int on)
{
    g.default_on = on;
}

/* (2026-11-29 ice stripes) Frames since the game last bound a texture at (location, offset) with this format
 * (& 0x9F: DXT1 0x86, DXT5 0x88), size and levels (0: any); ~0u when it has not been bound since the cache took it (or the
 * engine is off). The lightning colours (cheats.cpp) recolour a fixed place only while the game draws it as that
 * texture: local memory is reused, and the ice of the frozen areas sits at two of the red set's places. Read from
 * another thread: u32 fields, no pointers -- a racy answer is at worst one second late. */
u32 rsx_draw_engine_tex_bound_age(u32 location, u32 offset, u32 fmt, u32 w, u32 h, u32 levels)
{
    if (!g.be) return ~0u;
    const u32 n = g.n_textures < ENG_MAX_TEXTURES ? g.n_textures : ENG_MAX_TEXTURES;
    u32 best = ~0u;
    for (u32 i = 0; i < n; i++) {
        const eng_texture* e = &g.textures[i];
        if (e->offset != offset || e->location != location || (e->format & 0x9Fu) != fmt || e->width != w ||
            e->height != h || (levels && e->levels != levels) || !e->ws_frame) continue;
        const u32 age = g.frames - e->ws_frame;
        if (age < best) best = age;
    }
    return best;
}

int rsx_draw_engine_enabled(void)
{
    static int cached = -1;
    static int env_seen = 0;
    static int env_on = 0;
    if (!env_seen) {
        const char* e = getenv("PS3RECOMP_RSX_ENGINE");
        env_seen = 1;
        if (e && *e) env_on = (strcmp(e, "dispatch") == 0) ? 1 : -1;
    }
    /* The environment is authoritative in both directions; without it the
     * backend's own default decides. Cached after the first backend has
     * registered, so the FIFO walker pays one compare. */
    const int on = env_on > 0 ? 1 : (env_on < 0 ? 0 : g.default_on);
    if (!g.be) return 0;
    if (cached < 0) cached = on;
    return cached;
}

int rsx_draw_engine_init(u32 width, u32 height)
{
    if (!g.be) return -1;
    g.width  = width  ? width  : 1280;
    g.height = height ? height : 720;
    g.vp_cb = (u8*)calloc(1, ENG_VP_CB_BYTES);
    if (!g.vp_cb) return -1;
    if (g.be->init && g.be->init(g.be->user, g.width, g.height) != 0) {
        free(g.vp_cb); g.vp_cb = NULL;
        return -1;
    }
    rsx_dispatch_sink sink;
    memset(&sink, 0, sizeof sink);
    sink.clear            = sink_clear;
    sink.begin            = sink_begin;
    sink.end              = sink_end;
    sink.draw_arrays      = sink_draw_arrays;
    sink.draw_index_array = sink_draw_index;
    sink.inline_array     = sink_inline_array;
    sink.flip             = sink_flip;
    rsx_dispatch_init(&g.rsx, &sink);
    /* (rsx5) PS3RECOMP_DSP_SEEN=1: count rsx_dispatch.seen[] again (nothing on
     * this path reads it; see rsx_dispatch.h no_seen). */
    { const char* e = getenv("PS3RECOMP_DSP_SEEN"); g.rsx.no_seen = !(e && *e == '1'); }
    dl_init();   /* (rnd1) PS3RECOMP_ENG_DELTA: the dirty bitmap of this instance, the group map */
    s_tc_dg = rsx_tc_digest_mode();   /* (track C) */
    { const char* e = getenv("PS3_RSX_STATS"); s_tc_stats = (e && *e && *e != '0') || s_tc_dg == 2; }
    rsx_tc_banner();
    s_vpgen_memo = NULL;   /* PS3RECOMP_ENG_VP_GEN: vp_gen starts over */
    post_install();   /* (post) rsx_post.inc */
    st_install();     /* (#194) rsx_steps.inc */
    gfx_install();    /* (guns) rsx_guns_fx.inc */
    /* The game's post effects the PC menu turns off (ENG_DOF_BLEND_FP). */
    ps3_setting_register("PS3RECOMP_DOF", eng_fx_dof_apply);
    { const char* e = getenv("PS3RECOMP_HUD_SCALE"); if (e && *e) eng_hs_apply(e); }   /* (GitHub #174) */
    ps3_setting_register("PS3RECOMP_HUD_SCALE", eng_hs_apply);
    ps3_setting_register("PS3RECOMP_EDGE_BLUR", eng_fx_edge_apply);
    ps3_setting_register("PS3RECOMP_SOFT_SHADOWS", eng_soft_shadows_apply);   /* Lighting page */
    /* The PC menu's Effects page: effects resolution and texture packs. */
    eng_fxres_init();
    ps3_setting_register("PS3RECOMP_FX_RES", eng_fxres_apply);
    eng_shres_init();                                                 /* [shadow] the one startup line */
    ps3_setting_register("PS3RECOMP_SHADOW_RES", eng_shres_apply);    /* [shadow] Lighting page, live */
    eng_glow_init();                                                  /* (fx12) */
    ps3_setting_register("PS3RECOMP_FX_GLOW", eng_glow_apply);
    eng_dofres_on();                                                  /* (dofres) */
    ps3_setting_register("PS3RECOMP_DOF_RES", eng_dofres_apply);
    eng_texpack_register();
    eng_fbf_init();                                                   /* (lowend) PS3RECOMP_ENG_FBFETCH: a setting too */
    s_tex_bytes = 0;                                                  /* (lowend) g starts empty */
    eng_texcache_mb_apply(getenv("PS3RECOMP_ENG_TEXCACHE_MB"));
    ps3_setting_register("PS3RECOMP_ENG_TEXCACHE_MB", eng_texcache_mb_apply);
    /* PS3RECOMP_LIMITS: the engine's capacities, and the one line at exit */
    rsx_lim_cap(RSX_LIM_TEXCACHE, eng_tex_cap());
    rsx_lim_cap(RSX_LIM_SURFACES, ENG_MAX_SURFACES);
    rsx_lim_cap(RSX_LIM_ZDEPTHS, ENG_MAX_ZDEPTHS);
    rsx_lim_cap(RSX_LIM_PIPELINES, ENG_MAX_PIPELINES);
    eng_cache_tables_init();                                          /* (render spoons 1) sizes from RAM */
    rsx_lim_cap(RSX_LIM_VCACHE, s_vc_n / 4u * 3u);
    rsx_lim_cap(RSX_LIM_VCACHE_MB, ENG_VC_BUDGET >> 20);
    rsx_lim_cap(RSX_LIM_ICACHE, s_ic_n / 4u * 3u);
    rsx_lim_cap(RSX_LIM_ICACHE_MB, ENG_IC_BUDGET >> 20);
    rsx_lim_cap(RSX_LIM_DRAW_BATCHES, ENG_MAX_BATCHES);
    rsx_lim_cap(RSX_LIM_INLINE, RSX_DSP_INLINE_MAX_BYTES);
    rsx_lim_cap(RSX_LIM_IMM, RSX_DSP_IMM_MAX);
    rsx_lim_cap(RSX_LIM_GPU_LIGHTS, RSX_GPU_LIGHT_MAX);
    { static int reg; if (!reg) { reg = 1; atexit(rsx_lim_atexit); } }
    g_rsx_dsp_limit_hook = eng_dsp_limit;
    g.ready = 1;
    fprintf(stderr, "[rsx engine] register-file draw engine up (%ux%u)\n",
            g.width, g.height);
    return 0;
}

void rsx_draw_engine_shutdown(void)
{
    if (!g.be) return;
    if (s_ar_on > 0) __atomic_store_n(&s_ar_on, 0, __ATOMIC_RELEASE);   /* (city-keep) its thread ends */
    dl_frame_report_ex(1);   /* (rnd1) PS3RECOMP_ENG_DELTA: the last counters */
    if (g.ready && g.be->submit_and_wait)
        pcd_be()->submit_and_wait(g.be->user, RSX_BE_FLUSH_SHUTDOWN);
    eng_res_flush(NULL);   /* (preload) the kept textures */
    for (u32 i = 0; i < g.n_textures; i++)
        if (g.textures[i].handle) pcd_be()->texture_release(g.be->user, g.textures[i].handle);
    for (u32 i = 0; i < g.n_pipelines; i++)
        if (g.pipelines[i].handle) pcd_be()->pipeline_release(g.be->user, g.pipelines[i].handle);
    for (u32 i = 0; i < ENG_MAX_SURFACES; i++) st_drop(i);   /* (#194) */
    for (u32 i = 0; i < g.n_surfaces; i++)
        if (g.surfaces[i].handle) pcd_be()->color_target_release(g.be->user, g.surfaces[i].handle);
    for (u32 i = 0; i < g.n_zdepths; i++)
        if (g.zdepths[i].handle) pcd_be()->depth_target_release(g.be->user, g.zdepths[i].handle);
    if (g.ready && g.be->shutdown) pcd_be()->shutdown(g.be->user);

    rsx_draw_engine_set_guest_memory(NULL, NULL);
    free(dc.refs); free(dc.cuts); free(dc.verts); free(dc.raw_buf); dc.raw_buf = NULL; dc.raw_cap = 0;
    rsx_vertex_remap_destroy(&dc.ref_remap);
    memset(&dc, 0, sizeof dc);
    free(g.tex_staging); free(g.vp_cb); free(g.fp_cb); free(g.indices);
    const rsx_draw_backend* be = g.be;
    memset(&g, 0, sizeof g);
    g.be = be;
    s_tex_bytes = 0;   /* (lowend) */
    eng_tidx_rebuild();
}

void rsx_draw_engine_method(u32 method, u32 arg)
{
    if (!g.ready) return;
    /* The subchannel is a binding slot, not an engine selector, and a title
     * whose SPU-built command lists bind NV4097 elsewhere would otherwise
     * store its state in the wrong register bank.  Standard NV4097 methods
     * (< 0x2000) strip the subchannel with & 0x1FFC.  Driver methods
     * (0xE9xx, 0xEBxx) encode the subchannel bits as part of the address;
     * preserve them with the wider mask. */
    u32 m = (method >= 0xE000u) ? (method & 0xFFFCu) : (method & 0x1FFCu);
    rsx_dispatch_method(&g.rsx, m, arg);
}

/* rsx_draw_engine_method for a whole header (cellGcmSys's walker: only for
 * methods whose mask leaves them unchanged over the burst, < 0x2000). */
void rsx_draw_engine_burst(u32 method, int incr, const u32* be_words, u32 count)
{
    if (!g.ready) return;
    rsx_dispatch_burst(&g.rsx, method & 0x1FFCu, incr, be_words, count);
}

/* (rsx-par) rsx_split.c: the engine's dispatcher instance (its sinks are the
 * engine's), and whether the engine takes methods at all. */
rsx_dispatch* rsx_draw_engine_dsp(void) { return &g.rsx; }
int rsx_draw_engine_ready(void) { return g.ready; }

void rsx_draw_engine_set_display_buffer(u32 buffer_id, u32 location, u32 offset,
                                        u32 pitch, u32 width, u32 height)
{
    if (buffer_id >= 8) return;
    eng_display_buffer* d = &g.display_buffers[buffer_id];
    d->location = location;
    d->offset = offset;
    d->pitch = pitch;
    d->width = width;
    d->height = height;
    d->valid = width && height;
}

/* ---- GPU -> guest memory ------------------------------------------------- */

/* Host R,G,B,A rows into the guest's A8R8G8B8 (bytes A,R,G,B, the big-endian
 * 0xAARRGGBB word). The depth decode uses the same shuffle: its RGBA8 is
 * a = D[23:16], r = D[15:8], g = D[7:0], b = stencil, which lands as the
 * big-endian Z24S8 word D << 8 | S. */
static void eng_rgba_to_guest_argb(u8* dst, u32 dst_pitch, const u8* src,
                                   u32 w, u32 h)
{
    for (u32 y = 0; y < h; y++) {
        const u8* sp = src + (size_t)y * w * 4u;
        u8* dp = dst + (size_t)y * dst_pitch;
        for (u32 x = 0; x < w; x++, sp += 4, dp += 4) {
            dp[0] = sp[3]; dp[1] = sp[0]; dp[2] = sp[1]; dp[3] = sp[2];
        }
    }
}

int rsx_draw_engine_write_back(int local, u32 offset, u32 pitch)
{
    return rsx_draw_engine_write_back_to(local, offset, pitch, -1, 0);
}

int rsx_draw_engine_write_back_to(int local, u32 offset, u32 pitch, int dst_local, u32 dst_offset)
{
    s_gl_wb_skipped = 0;
    s_dl_ev++;   /* (rnd1) PS3RECOMP_ENG_DELTA: targets put back, light copies taken */
    if (!g.ready || !g.be->readback || !g.be->submit_and_wait) return 0;
    if (s_post_on) post_sync();   /* (post) */
    if (eng_gpu_light_blit(local ? RSX_LOCATION_LOCAL : RSX_LOCATION_MAIN, offset, pitch,
                           dst_local, dst_offset)) { s_gl_wb_skipped = 1; return 0; }
    /* PS3RECOMP_ENG_WRITEBACK=0 turns the write-back off, 1 writes colour
     * targets only, 2 depth only (bisecting); unset or 3 is both. */
    static int on = -1;
    if (on < 0) { const char* e = getenv("PS3RECOMP_ENG_WRITEBACK"); on = e ? atoi(e) : 3; }
    if (!on) return 0;
    const u32 location = local ? RSX_LOCATION_LOCAL : RSX_LOCATION_MAIN;
    int wrote = 0;
    static int log_on = -1, logged;
    if (log_on < 0) log_on = getenv("PS3RECOMP_ENG_TEXLOG") ? 1 : 0;

    /* The newest colour target that starts at the offset, or within whose
     * first row it lies: a blit may start inside a row (inFAMOUS 2 copies its
     * 1280-wide G-buffer as 1024 + 256 columns) but never deeper, and a looser
     * match let the phantom 1280x720 target at offset 0 (the zeroed surface
     * registers at boot) claim the depth buffer at 0x10000 and overwrite VRAM
     * 0..0x384000. Only 8-bit targets are stored the way the guest expects. */
    u32 best = ENG_INVALID;
    for (u32 i = 0; i < g.n_surfaces; i++) {
        const eng_surface* sf = &g.surfaces[i];
        if (!sf->handle || sf->location != location || sf->fmt != RSX_BE_FMT_R8G8B8A8) continue;
        const u32 row = pitch ? pitch : sf->w * 4u;
        if (offset < sf->offset || offset >= sf->offset + row) continue;
        if (best == ENG_INVALID || sf->stamp > g.surfaces[best].stamp) best = i;
    }
    if ((on & 1) && best != ENG_INVALID && g.surfaces[best].kq > 4u) {
        /* PS3RECOMP_FX_RES: the guest wants this target's pixels; it goes back
         * to its own size (this read gets what memory holds). */
        eng_fxres_block(&g.surfaces[best]);
        g.surfaces[best].wb_stamp = g.surfaces[best].stamp;
    }
    if ((on & 1) && best != ENG_INVALID && g.surfaces[best].wb_stamp != g.surfaces[best].stamp) {
        eng_surface* sf = &g.surfaces[best];
        const u32 row = pitch ? pitch : sf->w * 4u;
        u8* dst = (u8*)eng_guest_ptr(NULL, location, sf->offset, row * sf->h);
        if (dst && eng_staging_reserve(sf->w * sf->h * 4u)) {
            pcd_be()->submit_and_wait(g.be->user, RSX_BE_FLUSH_GUEST_REFERENCE);
            pcd_be()->readback(g.be->user, sf->handle, 0, 0, sf->w, sf->h, g.tex_staging, sf->w * 4u);
            eng_rgba_to_guest_argb(dst, row, g.tex_staging, sf->w, sf->h);
            sf->wb_stamp = sf->stamp;
            wrote = 1;
            if (log_on && logged < 40) { logged++;
                fprintf(stderr, "[rsx engine] write-back colour %u:0x%08X %ux%u pitch %u -> guest\n",
                        location, sf->offset, sf->w, sf->h, row); }
        }
    }

    /* The depth buffer at the offset, stored as the RSX stores Z24S8. */
    for (u32 i = 0; (on & 2) && i < g.n_zdepths; i++) {
        eng_zdepth* z = &g.zdepths[i];
        if (!z->handle || !z->had_write || z->location != location) continue;
        const u32 row = pitch ? pitch : z->w * 4u;
        if (offset < z->offset || offset >= z->offset + row) continue;
        if (z->wb_stamp == z->stamp) break;
        if (z->kq > 4u) {   /* PS3RECOMP_FX_RES: written at a scale the guest's layout does not have */
            eng_shres_block_zeta(location, z->offset);   /* [shadow] a shadow map: 1x for good (logged) */
            static int said; if (!said++)
                fprintf(stderr, "[fxres] depth %u:0x%08X written at effects scale is read back by the guest: skipped\n",
                        location, z->offset);
            z->wb_stamp = z->stamp;
            break;
        }
        z->snapshot_rgba_valid = 0; z->crop_valid = 0;   /* the decode must follow the latest depth write */
        const u32 snap = eng_zdepth_snapshot_rgba8(i);   /* queues the decode */
        u8* dst = (u8*)eng_guest_ptr(NULL, location, z->offset, row * z->h);
        if (!snap || !dst || !eng_staging_reserve(z->w * z->h * 4u)) break;
        pcd_be()->submit_and_wait(g.be->user, RSX_BE_FLUSH_GUEST_REFERENCE);
        pcd_be()->readback(g.be->user, snap, 0, 0, z->w, z->h, g.tex_staging, z->w * 4u);
        eng_rgba_to_guest_argb(dst, row, g.tex_staging, z->w, z->h);
        /* This decode served the write-back only: a texture consumer later in
         * the frame must resolve at its own point in the stream, after the
         * depth written in between, as it did before. */
        z->snapshot_rgba_valid = 0; z->crop_valid = 0;
        z->wb_stamp = z->stamp;
        wrote = 1;
        if (log_on && logged < 40) { logged++;
            fprintf(stderr, "[rsx engine] write-back depth %u:0x%08X %ux%u pitch %u -> guest\n",
                    location, z->offset, z->w, z->h, row); }
        break;
    }
    return wrote;
}

void rsx_draw_engine_flush(void)
{
    if (g.ready && g.be->submit_and_wait)
        pcd_be()->submit_and_wait(g.be->user, RSX_BE_FLUSH_GUEST_REFERENCE);
}

void rsx_draw_engine_present(void)
{
    /* A host that drives the flip itself gets whichever buffer the guest's
     * own last flip named, and display buffer 0 before there has been one:
     * a runner that both consumes 0xE944 and calls here would otherwise
     * re-present a double-buffered title's OTHER scanout. Presenting twice is
     * harmless either way -- the engine never clears the surface, so a second
     * present just blits the same image again. */
    s_present_src = 1;
    eng_present(g.last_flip_buffer);
    s_present_src = 0;
    g_rsx_hattr.tex_cached = g.n_textures;
}

void rsx_draw_engine_present_buffer(u32 buffer_id)
{
    g.last_flip_buffer = buffer_id & 7u;
    s_present_src = 1;
    eng_present(g.last_flip_buffer);
    s_present_src = 0;
}

void rsx_draw_engine_flip_taken(u32 buffer_id)   /* (glitch064) cellGcmSys: the flip being presented */
{
    g.last_flip_buffer = buffer_id & 7u;
}

u32 rsx_draw_engine_frame_no(void)   /* (glitch064) PS3RECOMP_VK_LUMALOG's frame column */
{
    return g.frames;
}

u32 rsx_draw_engine_guest_draws(void)
{
    return g.last_guest_draws;
}
u32 rsx_draw_engine_draws_now(void) { return g.guest_draws; }

u32 rsx_draw_engine_readback_center(void)
{
    if (!g.ready || !g.be->readback) return 0;
    const u32 slot = g.last_present_surface;
    if (slot >= g.n_surfaces) return 0;
    const eng_surface* s = &g.surfaces[slot];
    if (!s->handle || s->fmt != RSX_BE_FMT_R8G8B8A8 || !s->w || !s->h) return 0;
    u8 px[4] = { 0, 0, 0, 0 };
    pcd_be()->readback(g.be->user, s->handle, s->w / 2u, s->h / 2u, 1, 1, px, 4);
    /* Decoded rows are R,G,B,A; the guest's own clear colour is A8R8G8B8, and
     * a host comparing the two wants them in the same order. */
    return ((u32)px[3] << 24) | ((u32)px[0] << 16) |
           ((u32)px[1] << 8)  |  (u32)px[2];
}
