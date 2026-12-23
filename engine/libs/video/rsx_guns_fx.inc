/*
 * (guns) The draw engine's side of the lightning of Cole's guns (PS3_PC_GUNS=1; libs/game/pc_guns_fx.h makes the shapes, vk_guns_fx.inc
 * draws them). Included by rsx_draw_engine.c after rsx_post.inc.
 *
 * Once a picture, in this order:
 *   the scene's depth is cleared      its camera is read, and pc_guns.h is asked for what is new. Nothing: the rest is one compare a draw
 *   the light pass                    our few lights go behind the game's in its list, so walls, ground and Cole are lit as by any other
 *   the first pass that reads the lit picture (depth of field, the glow's source, or the last composite, whichever comes first)
 *                                     our shapes go into the picture before it: the game's glow, the anti-aliasing and every upscaler
 *                                     take them as part of the scene
 *   the first draw after the composite  the reticle's tick, on the finished picture at the window's size, under the HUD
 */
#include "../game/pc_guns_fx.h"
int vk_debug_shot(const char* path);      /* vk_debug_sample.inc */
#define GFX_RING 6u                     /* pictures whose triangles stay as they are: the backend's thread may still read them */
static struct {
    int on, phase;                      /* 0 nothing to do, 1 before the lit picture is read, 2 before the composite, 3 behind it */
    int live, built, warm;
    u32 zloc, zoff, at;
    pc_gfx_view cam; int cam_ok;
    pc_gfx_scene s;
    pc_gfx_vert* v[GFX_RING]; u16* ix[GFX_RING]; pc_gfx_mark mark[GFX_RING][PC_GFX_MARKS];
    u64 ns, n, verts, no_cam, ns_most; u32 most;
} s_gfx;

static u32 gfx_be(u32 ea) { const u8* p = vm_base + ea; return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static float gfx_f(u32 ea) { const u32 w = gfx_be(ea); float f; memcpy(&f, &w, 4); return f; }
/* the camera of the picture that begins now: eng_camera_send has where it stands and why the other slot */
static int gfx_camera(void)
{
    static u32 at = ~0u;
    if (at == ~0u) { const char* e = getenv("PS3_UP_CAMERA"); at = e && *e ? (u32)strtoul(e, NULL, 16) : 0x00A94600u; }
    if (!at || !vm_base) return 0;
    const u32 slot = at + 0x2B0u + 96u * (1u - (gfx_be(at + 0x290u) & 1u));
    pc_gfx_view* c = &s_gfx.cam;
    c->tan[0] = gfx_f(slot + 8u); c->tan[1] = gfx_f(slot + 12u);
    for (u32 k = 0; k < 3u; k++) { c->ahead[k] = gfx_f(slot + 32u + 4u * k); c->right[k] = -gfx_f(slot + 48u + 4u * k); c->up[k] = gfx_f(slot + 64u + 4u * k); c->eye[k] = gfx_f(slot + 80u + 4u * k); }
    const float l = c->ahead[0] * c->ahead[0] + c->ahead[1] * c->ahead[1] + c->ahead[2] * c->ahead[2];
    return c->tan[0] > 0.02f && c->tan[0] < 20.0f && c->tan[1] > 0.02f && c->tan[1] < 20.0f && l > 0.98f && l < 1.02f;
}
static void gfx_clear(u32 mask)
{
    if (!(mask & RSX_CLEAR_DEPTH)) return;
    rsx_dsp_surface sf;
    rsx_dsp_get_surface(&g.rsx, &sf);
    if (sf.clip_w != g.width || sf.clip_h != g.height) return;           /* a shadow map's, a mirror's */
    if (s_gfx.phase == 3) return;                                        /* the HUD's own clear, before the tick is drawn */
    s_gfx.zloc = sf.zeta_location; s_gfx.zoff = sf.zeta_offset;
    s_gfx.phase = 0; s_gfx.built = 0; s_gfx.s.nv = s_gfx.s.ni = s_gfx.s.tick_n = 0;
    s_gfx.live = pc_guns_fx_take((double)ps3_ft_now() * 1e-9);
    if (!s_gfx.live && s_gfx.warm) return;
    s_gfx.cam_ok = gfx_camera();
    if (!s_gfx.cam_ok) { s_gfx.no_cam++; return; }
    s_gfx.phase = 1;
}
/* PS3_PC_GUNS_FX_SHOTS=<start of a file name>: a picture of the game while something is to be seen, at most one every 45 ms, and up to
 * two more in the first 85 ms of a shot, 600 in all; the log has the shot's age and where on the picture the barrel's tip is */
int pc_guns_muzzle(float pos[3], float dir[3], uint32_t* frame);
static void gfx_shots(void)
{
    static const char* name; static int asked, n; static u64 last;
    if (!asked) { asked = 1; name = getenv("PS3_PC_GUNS_FX_SHOTS"); if (name && !*name) name = NULL; }
    if (!name || n >= 600 || s_gfx.s.nv < 120) return;
    static u32 shot, of_it; pc_guns_state st; const int have = pc_guns_read(&st);
    if (have && st.shot_count != shot) { shot = st.shot_count; of_it = 0; }
    const int early = have && st.out && st.shot_age > 0.012f && st.shot_age < 0.085f && of_it < 2u && ps3_ft_now() - last > 18000000ull;
    if (!early && ps3_ft_now() - last < 45000000ull) return;
    if (early) of_it++;
    last = ps3_ft_now();
    float tip[3], to[3]; u32 f;
    if (have && pc_guns_muzzle(tip, to, &f)) {
        const pc_gfx_view* w = &s_gfx.cam; float x = 0, y = 0, z = 0;
        for (int k = 0; k < 3; k++) { const float d = tip[k] - w->eye[k]; x += d * w->right[k]; y += d * w->up[k]; z += d * w->ahead[k]; }
        if (z > 1.0f) fprintf(stderr, "[guns] picture %03d: shot %u is %.0f ms old, %s, the barrel's tip at %.0f %.0f of %u x %u\n", n, st.shot_count, 1000.0f * st.shot_age, st.grinding ? "riding" : st.speed > 150.0f ? "running" : "standing",
                              0.5f * (1.0f + x / z / w->tan[0]) * (float)g.width, 0.5f * (1.0f - y / z / w->tan[1]) * (float)g.height, (unsigned)g.width, (unsigned)g.height);
    }
    char p[560]; snprintf(p, sizeof p, "%s%03d_%07.3f.png", name, n++, (double)s_gfx.s.time);
    vk_debug_shot(p);
}
static void gfx_build(void)
{
    if (s_gfx.built) return;
    s_gfx.built = 1;
    s_gfx.at = (s_gfx.at + 1u) % GFX_RING;
    s_gfx.s.v = s_gfx.v[s_gfx.at]; s_gfx.s.ix = s_gfx.ix[s_gfx.at];
    s_gfx.cam.px = (float)g.height * (s_po.caps.scale && *s_po.caps.scale > 0.1f ? *s_po.caps.scale : 1.0f);
    if (!s_gfx.live) { s_gfx.s.nv = s_gfx.s.ni = s_gfx.s.tick_n = s_gfx.s.n_mark = s_gfx.s.n_light = 0; return; }
    const u64 t0 = ps3_ft_now();
    pc_guns_fx_build(&s_gfx.cam, &s_gfx.s);
    const u64 dt = ps3_ft_now() - t0;
    gfx_shots();
    if (s_gfx.s.nv) { s_gfx.ns += dt; s_gfx.n++; s_gfx.verts += (u32)s_gfx.s.nv; if (dt > s_gfx.ns_most) s_gfx.ns_most = dt; if ((u32)s_gfx.s.nv > s_gfx.most) s_gfx.most = (u32)s_gfx.s.nv; }
}
/* our lights behind the game's (eng_gpu_light_texture) */
static void gfx_lights(rsx_gpu_light_params* p)
{
    if (s_gfx.phase != 1 || !s_gfx.live) return;
    gfx_build();
    u32 n = p->count > 0.0f ? (u32)p->count : 0u;
    /* the game's own lights at his hands while a gun is out: weaker and shorter (pc_guns_fx_hand); lamps (red, then green, then blue) are left alone */
    float hand[3]; const float left = pc_guns_fx_hand(hand);
    if (left < 1.0f) {
        static int log = -1; static u64 last; if (log < 0) { const char* e = getenv("PS3_PC_GUNS_LOG"); log = e && atoi(e) ? 24 : 0; }
        const int say = log > 0 && ps3_ft_now() - last > 1500000000ull;
        for (u32 i = 0; i < n && i < RSX_GPU_LIGHT_MAX; i++) {
            float* const q = p->light[i].pos, * const c = p->light[i].col; float d = 0;
            float at[3]; for (int k = 0; k < 3; k++) { at[k] = q[k] + s_gfx.cam.eye[k]; const float x = at[k] - hand[k]; d += x * x; }
            if (!(d < 400.0f * 400.0f)) continue;
            const int its = !(c[0] >= c[1] && c[1] >= c[2]) && pc_guns_fx_on_him(at, hand);
            if (say) { last = ps3_ft_now(); log--; fprintf(stderr, "[guns] a light of the game %.0f cm from the gun hand: colour %.2f %.2f %.2f, reach %.0f to %.0f%s\n", sqrtf(d), c[0], c[1], c[2], p->light[i].inner, p->light[i].outer, its ? ", drawn weaker" : ""); }
            if (!its) continue;
            for (int k = 0; k < 3; k++) c[k] *= left;
            const float r = 0.5f + 0.5f * left; p->light[i].outer *= r; p->light[i].inner *= r;
        }
    }
    for (int i = 0; i < s_gfx.s.n_light && n < RSX_GPU_LIGHT_MAX; i++, n++) {
        const pc_gfx_light* l = &s_gfx.s.light[i];
        memset(&p->light[n], 0, sizeof p->light[n]);
        for (int k = 0; k < 3; k++) { p->light[n].pos[k] = l->at[k] - s_gfx.cam.eye[k]; p->light[n].col[k] = l->col[k]; }
        p->light[n].type = 1.0f; p->light[n].inner = l->in; p->light[n].outer = l->out;
    }
    p->count = (float)n;
}
static void gfx_send(u32 slot, u32 depth, int first, int n)
{
    const u32 q = g.surfaces[slot].kq > 4u ? g.surfaces[slot].kq : 4u;
    rsx_be_gfx p;
    memset(&p, 0, sizeof p);
    p.out = g.surfaces[slot].handle; p.depth = depth;
    p.out_w = eng_fxres_px(g.surfaces[slot].w, q); p.out_h = eng_fxres_px(g.surfaces[slot].h, q);
    const u16* ix = s_gfx.s.ix + first;
    p.ix = ix; p.ni = (u32)n;
    if (depth) { p.v = s_gfx.s.v; p.nv = (u32)s_gfx.s.nv; p.base = 0; }
    else { p.base = ix[0]; p.v = s_gfx.s.v + p.base; p.nv = (u32)s_gfx.s.nv - p.base; }
    p.view[0] = 1.0f / s_gfx.cam.tan[0]; p.view[1] = 1.0f / s_gfx.cam.tan[1];
    if (depth && s_up_gate_tmp && g.be->get_jitter) { p.view[2] = s_jit_last[0]; p.view[3] = s_jit_last[1]; }      /* [up] as the scene's own draws */
    p.time = s_gfx.s.time;
    memcpy(s_gfx.mark[s_gfx.at], s_gfx.s.mark, sizeof s_gfx.s.mark); p.marks = s_gfx.mark[s_gfx.at]; p.n_mark = (u32)s_gfx.s.n_mark;
    if (s_po.la.pending || s_prt.on) po_sync();
    pcd_be()->gfx_run(g.be->user, &p);
    po_event();                         /* nothing the engine kept of the last draw holds */
}
/* before every draw while there is something to do */
static void gfx_draw(void)
{
    if (!dc.n_packets || !po_small()) return;
    const eng_vp_memo* vp = NULL; const eng_fp_memo* fp = NULL;
    if (!eng_guest_programs(&vp, &fp) || !fp) { if (s_gfx.phase != 3) return; }
    const u64 f = fp ? PO_FP(fp->structural) : 0;
    const int comp = f == 0x136d0d1989147bd8ull;
    if (s_gfx.phase == 1) {
        /* (the depth of field's second and third step are one program: the second reads what the first made and writes no colour) */
        const int unit = f == 0x1fee50e6424f17f9ull || (f == 0x67de822cd6878355ull && (PO_REG(M_COLOR_MASK) & 0x00010101u)) ? 0 : comp ? 1 : -1;
        if (unit < 0) return;
        const rsx_dsp_texture* u = eng_draw_textures();
        const int in = po_unit_surface(&u[unit]);
        if (in < 0 || g.surfaces[in].w != g.width || g.surfaces[in].h != g.height || g.surfaces[in].fmt != RSX_BE_FMT_R8G8B8A8) return;
        const int z = po_zslot(s_gfx.zloc, s_gfx.zoff);
        gfx_build();
        const int n = s_gfx.s.ni - s_gfx.s.tick_n;
        if (!s_gfx.warm) {              /* once, with nothing to see: the driver has the program ready before the first shot */
            s_gfx.warm = 1;
            if (!n && z >= 0) {
                memset(s_gfx.s.v, 0, 3 * sizeof *s_gfx.s.v); s_gfx.s.ix[0] = 0; s_gfx.s.ix[1] = 1; s_gfx.s.ix[2] = 2; s_gfx.s.nv = s_gfx.s.ni = 3; s_gfx.s.tick_n = 0;
                gfx_send((u32)in, g.zdepths[z].handle, 0, 3);
                s_gfx.s.nv = s_gfx.s.ni = 0;
                fprintf(stderr, "[guns] own effects: into 0x%08X, depth 0x%08X\n", g.surfaces[in].offset, s_gfx.zoff);
            }
        }
        if (n > 0 && z >= 0) gfx_send((u32)in, g.zdepths[z].handle, 0, n);
        s_gfx.phase = s_gfx.s.tick_n ? 2 : 0;
    }
    if (s_gfx.phase == 2) { if (comp) s_gfx.phase = 3; return; }
}
/* phase 3: every draw, large or small */
static void gfx_after(void)
{
    const eng_vp_memo* vp = NULL; const eng_fp_memo* fp = NULL;
    if (eng_guest_programs(&vp, &fp) && fp && PO_FP(fp->structural) == 0x136d0d1989147bd8ull) return;
    s_gfx.phase = 0;
    if (g.be->set_composite && s_up_gate_comp) eng_composite_note();         /* the picture is brought up to the window's size now, not with the draw itself */
    rsx_dsp_surface sf;
    rsx_dsp_get_surface(&g.rsx, &sf);
    if (sf.clip_w != g.width || sf.clip_h != g.height || eng_surface_format(sf.color_format) != RSX_BE_FMT_R8G8B8A8) return;
    const u32 slot = eng_surface_get(sf.color_location[0], sf.color_offset[0], sf.clip_w, sf.clip_h, RSX_BE_FMT_R8G8B8A8);
    if (slot != ENG_INVALID) gfx_send(slot, 0, s_gfx.s.tick_i, s_gfx.s.tick_n);
}
static inline void gfx_pre(void) { if (s_gfx.phase == 3) gfx_after(); else if (s_gfx.phase) gfx_draw(); }
static void gfx_present(void)
{
    if (s_gfx.phase == 3) s_gfx.phase = 0;      /* nothing was drawn after the composite */
    if (s_gfx.n >= 600u) {
        fprintf(stderr, "[guns] effects: %llu pictures, %.0f us each on the draw thread (most %.0f), %.0f corners (most %u)%s\n", (unsigned long long)s_gfx.n,
                (double)s_gfx.ns / 1000.0 / (double)s_gfx.n, (double)s_gfx.ns_most / 1000.0, (double)s_gfx.verts / (double)s_gfx.n, s_gfx.most, s_gfx.no_cam ? ", some without a camera" : "");
        s_gfx.n = s_gfx.ns = s_gfx.verts = s_gfx.ns_most = s_gfx.no_cam = 0; s_gfx.most = 0;
    }
}
/* the engine's start, after the backend's */
static void gfx_install(void)
{
    memset(&s_gfx, 0, sizeof s_gfx);
    if (!(pc_guns_on() || pc_guns_fx_test_on()) || !g.be->gfx_caps || !g.be->gfx_run) return;
    { const char* e = getenv("PS3_PC_GUNS_FX"); if (e && e[0] == '0') { fprintf(stderr, "[guns] PS3_PC_GUNS_FX=0: no effects\n"); return; } }
    if (!g.be->gfx_caps(g.be->user)) return;
    for (u32 k = 0; k < GFX_RING; k++) {
        s_gfx.v[k] = (pc_gfx_vert*)malloc(PC_GFX_VERTS * sizeof(pc_gfx_vert)); s_gfx.ix[k] = (u16*)malloc(PC_GFX_IDX * sizeof(u16));
        if (!s_gfx.v[k] || !s_gfx.ix[k]) return;
        memset(s_gfx.v[k], 0, PC_GFX_VERTS * sizeof(pc_gfx_vert)); memset(s_gfx.ix[k], 0, PC_GFX_IDX * sizeof(u16));      /* (its pages are there before the first shot) */
    }
    s_gfx.on = 1;
    g_pc_gfx_lights = gfx_lights;
    { extern float (*g_pc_fx_hand_hook)(float hand[3]); g_pc_fx_hand_hook = pc_guns_fx_hand; }      /* pc_fx_emitters.c */
    if (!getenv("PS3_PC_GUNS_LINES")) ps3_setting_setenv("PS3_PC_GUNS_LINES", "0");       /* the simple lines of vk_overlay_guns.inc were only there until now */
}
