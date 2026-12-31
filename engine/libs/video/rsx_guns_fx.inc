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
#include "../game/pc_fp.h"
#include "../game/pc_guns_fx.h"
#include "pc_fx.h"              /* g_pc_fx_near */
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
    int hits;                           /* rsx_hits_fx.inc has something in this picture */
    int rush; pc_fp_rush r;             /* (first person) he rushes in this picture, and how */
} s_gfx;

static u32 gfx_be(u32 ea) { const u8* p = vm_base + ea; return (u32)p[0] << 24 | (u32)p[1] << 16 | (u32)p[2] << 8 | p[3]; }
static float gfx_f(u32 ea) { const u32 w = gfx_be(ea); float f; memcpy(&f, &w, 4); return f; }
/* the camera of the picture that begins now: eng_camera_send has where it stands and why the other slot */
static int gfx_camera_read(pc_gfx_view* c)
{
    static u32 at = ~0u;
    if (at == ~0u) { const char* e = getenv("PS3_UP_CAMERA"); at = e && *e ? (u32)strtoul(e, NULL, 16) : 0x00A94600u; }
    if (!at || !vm_base) return 0;
    const u32 slot = at + 0x2B0u + 96u * (1u - (gfx_be(at + 0x290u) & 1u));
    c->tan[0] = gfx_f(slot + 8u); c->tan[1] = gfx_f(slot + 12u);
    for (u32 k = 0; k < 3u; k++) { c->ahead[k] = gfx_f(slot + 32u + 4u * k); c->right[k] = -gfx_f(slot + 48u + 4u * k); c->up[k] = gfx_f(slot + 64u + 4u * k); c->eye[k] = gfx_f(slot + 80u + 4u * k); }
    const float l = c->ahead[0] * c->ahead[0] + c->ahead[1] * c->ahead[1] + c->ahead[2] * c->ahead[2];
    return c->tan[0] > 0.02f && c->tan[0] < 20.0f && c->tan[1] > 0.02f && c->tan[1] < 20.0f && l > 0.98f && l < 1.02f;
}
static int gfx_camera(void) { return gfx_camera_read(&s_gfx.cam); }
#include "rsx_hits_fx.inc"
static void gfx_clear(u32 mask)
{
    if (!(mask & RSX_CLEAR_DEPTH)) return;
    rsx_dsp_surface sf;
    rsx_dsp_get_surface(&g.rsx, &sf);
    if (sf.clip_w != g.width || sf.clip_h != g.height) return;           /* a shadow map's, a mirror's */
    if (s_gfx.phase == 3) return;                                        /* the HUD's own clear, before the tick is drawn */
    s_gfx.zloc = sf.zeta_location; s_gfx.zoff = sf.zeta_offset;
    pc_gfx_drawn_none();
    s_gfx.phase = 0; s_gfx.built = 0; s_gfx.s.nv = s_gfx.s.ni = s_gfx.s.tick_n = 0;
    s_gfx.live = pc_guns_fx_take((double)ps3_ft_now() * 1e-9);
    s_gfx.rush = pc_fp_on() && s_po.have && pc_fp_rushes(&s_gfx.r) && s_gfx.r.fast > 0.03f;
    s_gfx.hits = pc_fx_impact_on();
    if (!s_gfx.live && s_gfx.warm && !s_gfx.rush && !s_gfx.hits) return;
    s_gfx.cam_ok = gfx_camera();
    if (!s_gfx.cam_ok) { s_gfx.no_cam++; s_gfx.hits = 0; return; }
    if (s_gfx.hits && !(s_gfx.hits = hx_step(&s_gfx.cam)) && !s_gfx.live && s_gfx.warm && !s_gfx.rush) return;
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
    (void)pc_gfx_drawn_is(&s_gfx.cam);                                 /* he is drawn by now: by the view he was drawn with */
    pc_guns_fx_build(&s_gfx.cam, &s_gfx.s);
    const u64 dt = ps3_ft_now() - t0;
    gfx_shots();
    if (s_gfx.s.nv) { s_gfx.ns += dt; s_gfx.n++; s_gfx.verts += (u32)s_gfx.s.nv; if (dt > s_gfx.ns_most) s_gfx.ns_most = dt; if ((u32)s_gfx.s.nv > s_gfx.most) s_gfx.most = (u32)s_gfx.s.nv; }
}
static int gfx_dot(void) { pc_guns_state st; return pc_guns_on() && pc_guns_read(&st) && st.weapon && st.out; }
/* First person: a blow or a shot throws several lights at once, made for an eye 5 m away. At arm's length they make every wall white. All of
 * them together get no stronger here than one good light; lamps (red, then green, then blue) and what is far away stay as they are. */
#define GFX_NEAR_MOST 0.85f
static void gfx_lights_near(rsx_gpu_light_params* p)
{
    if (!(g_pc_fx_near > 0.0f)) return;
    const u32 n = p->count > 0.0f ? p->count < (float)RSX_GPU_LIGHT_MAX ? (u32)p->count : RSX_GPU_LIGHT_MAX : 0u;
    float w[RSX_GPU_LIGHT_MAX], all = 0;
    for (u32 i = 0; i < n; i++) {
        const float* const q = p->light[i].pos, * const c = p->light[i].col; const float d = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]), most = fmaxf(c[0], fmaxf(c[1], c[2]));
        w[i] = 0; if (!(d < 900.0f) || !(most > 0.0f) || !(most < 1.0e6f) || (c[0] >= c[1] && c[1] >= c[2])) continue;
        const float t = d > 300.0f ? (d - 300.0f) / 600.0f : 0.0f; w[i] = 1.0f - t * t * (3.0f - 2.0f * t);
        /* the small ones he carries on his hands: twelve times a lamp, for an eye 5 m away. Alone, too, none is more than one good light */
        if (most > GFX_NEAR_MOST) { const float one = 1.0f - w[i] * g_pc_fx_near * (1.0f - GFX_NEAR_MOST / most); if (p->light[i].outer < 300.0f) for (int k = 0; k < 3; k++) p->light[i].col[k] *= one; }
        const float wide = (p->light[i].outer - 40.0f) / 260.0f; w[i] *= wide > 0.0f ? wide < 1.0f ? wide : 1.0f : 0.0f; all += w[i] * fmaxf(c[0], fmaxf(c[1], c[2]));      /* (one that reaches a hand's width lights no wall) */
    }
    {   static int say = -1; static u64 was; if (say < 0) { const char* e = getenv("PS3_PC_FP_LOG"); say = e && atoi(e) > 2 ? 400 : 0; }
        pc_guns_state st;
        if (say > 0 && ps3_ft_now() - was > 50000000ull && pc_guns_read(&st) && st.shot_age < 1.3f) {
            was = ps3_ft_now(); say--; fprintf(stderr, "[first-person] %.2f s after a shot, %u lights, near ones:", st.shot_age, n);
            for (u32 i = 0; i < n; i++) { const float* const q = p->light[i].pos, * const c = p->light[i].col; const float d = sqrtf(q[0] * q[0] + q[1] * q[1] + q[2] * q[2]); if (d < 400.0f) fprintf(stderr, " (%.2f %.2f %.2f, %.0f to %.0f, %.0f off, kind %.0f)", c[0], c[1], c[2], p->light[i].inner, p->light[i].outer, d, p->light[i].type); }
            fprintf(stderr, "\n");
        }
    }
    if (!(all > GFX_NEAR_MOST)) return;
    const float k = 1.0f - g_pc_fx_near * (1.0f - GFX_NEAR_MOST / all);
    static int log = -1; static u64 last; if (log < 0) { const char* e = getenv("PS3_PC_FP_LOG"); log = e && atoi(e) > 1 ? 40 : 0; }
    if (log > 0 && ps3_ft_now() - last > 300000000ull) { last = ps3_ft_now(); log--; fprintf(stderr, "[first-person] light right before the eye %.2f, now x %.2f:", all, k);
        for (u32 i = 0; i < n; i++) if (w[i] > 0) fprintf(stderr, " (%.2f %.2f %.2f to %.0f, %.0f off)", p->light[i].col[0], p->light[i].col[1], p->light[i].col[2], p->light[i].outer, sqrtf(p->light[i].pos[0] * p->light[i].pos[0] + p->light[i].pos[1] * p->light[i].pos[1] + p->light[i].pos[2] * p->light[i].pos[2])); fprintf(stderr, "\n"); }
    for (u32 i = 0; i < n; i++) if (w[i] > 0) for (int c = 0; c < 3; c++) p->light[i].col[c] *= 1.0f - w[i] * (1.0f - k);
}
/* While he aims the game draws one more light, apart from its list: a ball of 80 cm at his feet, 120 times as strong as a lamp and flickering, that turns
 * whatever stands within two metres white. From 5 m away it is a gleam on a wall; from his eyes it is most of the picture. Left out there: his own only
 * (row 259: where the thing drawn stands, from the eye) */
static int gfx_own_light(void)
{
    if (!(g_pc_fx_near > 0.5f)) return 0;
    const eng_vp_memo* vp = NULL; const eng_fp_memo* fp = NULL;
    if (!eng_guest_programs(&vp, &fp) || fp->structural != 0xd98fefc56d43594bull) return 0;
    float at[3]; memcpy(at, g.rsx.constants[259], sizeof at);
    return at[0] * at[0] + at[1] * at[1] + at[2] * at[2] < 220.0f * 220.0f;
}
/* our lights behind the game's (eng_gpu_light_texture) */
static void gfx_lights_put(rsx_gpu_light_params* p);
static void gfx_lights(rsx_gpu_light_params* p) { gfx_lights_put(p); gfx_lights_near(p); }
static void gfx_lights_put(rsx_gpu_light_params* p)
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
static u32 s_gfx_calm;
static int s_gfx_own;               /* gfx_send: the hits' triangles, from this corner on (0: the guns') */
static void gfx_send(u32 slot, u32 depth, int first, int n)
{
    const u32 q = g.surfaces[slot].kq > 4u ? g.surfaces[slot].kq : 4u;
    rsx_be_gfx p;
    memset(&p, 0, sizeof p);
    p.out = g.surfaces[slot].handle; p.depth = depth; p.calm = s_gfx_calm;
    p.out_w = eng_fxres_px(g.surfaces[slot].w, q); p.out_h = eng_fxres_px(g.surfaces[slot].h, q);
    const u16* ix = s_gfx.s.ix + first;
    p.ix = ix; p.ni = (u32)n;
    if (s_gfx_own) {
        p.base = (u32)s_gfx_own - 1u; p.v = s_gfx.s.v + p.base; p.nv = (u32)s_gfx.s.nv - p.base; p.grabs = s_hx.want;
        memcpy(p.grab, s_hx.grab, sizeof p.grab); p.look = &s_hx.look;
    } else if (depth) { p.v = s_gfx.s.v; p.nv = (u32)s_gfx.s.nv; p.base = 0; }
    else { p.base = ix[0]; p.v = s_gfx.s.v + p.base; p.nv = (u32)s_gfx.s.nv - p.base; }
    p.view[0] = 1.0f / s_gfx.cam.tan[0]; p.view[1] = 1.0f / s_gfx.cam.tan[1];
    if (depth && s_up_gate_tmp && g.be->get_jitter) { p.view[2] = s_jit_last[0]; p.view[3] = s_jit_last[1]; }      /* [up] as the scene's own draws */
    p.time = s_gfx.s.time; p.near_ = pc_fp_near();
    memcpy(s_gfx.mark[s_gfx.at], s_gfx.s.mark, sizeof s_gfx.s.mark); p.marks = s_gfx.mark[s_gfx.at]; p.n_mark = (u32)s_gfx.s.n_mark;
    if (s_po.la.pending || s_prt.on) po_sync();
    pcd_be()->gfx_run(g.be->user, &p);
    po_event();                         /* nothing the engine kept of the last draw holds */
}
/* First person: he rushes (pc_fp_rush.h). What goes by close gets soft along its way, in the lit picture, before the depth of field, the glow and the HUD;
 * the lightning of his guns comes on top. Two passes, and only while he is fast: into a picture of our own, and back */
#define GFX_SHUTTER (1.0f / 120.0f)
static u32 gfx_rush_target(u32 in) { return eng_surface_get_kq(g.surfaces[in].location, po_soft(g.surfaces[in].offset + 0x40u), g.width, g.height, RSX_BE_FMT_R8G8B8A8, 4u, 0); }
static void gfx_rush(u32 in, int z, const pc_fp_rush* r)
{
    static u64 n, ns; static float most;
    const pc_gfx_view* c = &s_gfx.cam;
    rsx_be_post p; memset(&p, 0, sizeof p);
    float l = 0;
    for (int k = 0; k < 3; k++) l += r->go[k] * r->go[k];
    if (!(l > 1.0f) || !(l < 1.0e8f) || !(r->fast > 0.0f) || !(c->tan[0] > 0.0f) || !(c->tan[1] > 0.0f)) return;
    const float t = GFX_SHUTTER * (r->fast < 1.3f ? r->fast : 1.3f);
    for (int k = 0; k < 3; k++) { p.c[0][0] += t * r->go[k] * c->right[k]; p.c[0][1] += t * r->go[k] * c->up[k]; p.c[0][2] += t * r->go[k] * c->ahead[k]; }
    p.c[1][0] = c->tan[0]; p.c[1][1] = c->tan[1]; p.c[1][2] = 0.016f; p.c[1][3] = pc_fp_near(); p.c[2][0] = 75.0f;
    const u32 to = gfx_rush_target(in);
    if (to == ENG_INVALID || to == in || !g.surfaces[to].handle) return;
    const u64 t0 = ps3_ft_now();
    if (s_po.la.pending || s_prt.on) po_sync();
    p.prog = RSX_BE_POST_RUSH; p.zin = 2u;
    p.in[0] = g.surfaces[in].handle; p.in[1] = g.zdepths[z].handle; p.out = g.surfaces[to].handle;
    p.in_w[0] = p.in_w[1] = p.out_w = g.width; p.in_h[0] = p.in_h[1] = p.out_h = g.height;
    pcd_be()->post_run(g.be->user, &p);
    p.zin = 0; p.in[0] = g.surfaces[to].handle; p.in[1] = 0; p.out = g.surfaces[in].handle; p.c[0][3] = 1.0f;
    pcd_be()->post_run(g.be->user, &p);
    po_event();
    n++; ns += ps3_ft_now() - t0; if (r->fast > most) most = r->fast;
    if (n % 600u == 0u) { static int say = -1; if (say < 0) { const char* e = getenv("PS3_PC_FP_LOG"); say = e && atoi(e) > 0; }
        if (say) fprintf(stderr, "[first-person] rushing: %llu pictures with soft edges, %.0f us each on the draw thread, at most %.2f\n", (unsigned long long)n, (double)ns / 1000.0 / (double)n, (double)most);
        ns = 0; n = 0; most = 0; }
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
        if (s_gfx.rush && z >= 0) { gfx_rush((u32)in, z, &s_gfx.r); s_gfx.rush = 0; }
        else if (!s_gfx.warm && pc_fp_on() && s_po.have) (void)gfx_rush_target((u32)in);      /* (its picture is there before he is fast) */
        if (!s_gfx.warm) {              /* once, with nothing to see: the driver has the program ready before the first shot */
            s_gfx.warm = 1;
            if (!n && z >= 0) {
                memset(s_gfx.s.v, 0, 3 * sizeof *s_gfx.s.v); s_gfx.s.ix[0] = 0; s_gfx.s.ix[1] = 1; s_gfx.s.ix[2] = 2; s_gfx.s.nv = s_gfx.s.ni = 3; s_gfx.s.tick_n = 0;
                gfx_send((u32)in, g.zdepths[z].handle, 0, 3);
                s_gfx.s.nv = s_gfx.s.ni = 0;
                fprintf(stderr, "[guns] own effects: into 0x%08X, depth 0x%08X\n", g.surfaces[in].offset, s_gfx.zoff);
            }
        }
        if (s_gfx.hits && s_hx.want && z >= 0) { s_gfx_own = s_gfx.s.nv + 1; gfx_send((u32)in, g.zdepths[z].handle, 0, 0); s_gfx_own = 0; s_hx.want = 0; }      /* the walls, before our own light is on them */
        if (n > 0 && z >= 0) gfx_send((u32)in, g.zdepths[z].handle, 0, n);
        if (s_gfx.hits && z >= 0) {
            int i0 = s_gfx.s.ni; s_gfx_own = s_gfx.s.nv + 1;
            hx_rings(&s_gfx.cam, &s_gfx.s);
            if (s_gfx.s.ni > i0) { s_gfx_calm = 1; gfx_send((u32)in, g.zdepths[z].handle, i0, s_gfx.s.ni - i0); s_gfx_calm = 0; i0 = s_gfx.s.ni; s_gfx_own = s_gfx.s.nv + 1; }
            const u64 t0 = ps3_ft_now();
            hx_live(&s_gfx.cam, &s_gfx.s);
            hx_build(&s_gfx.cam, &s_gfx.s);
            { static u64 ns; static u32 pics, most; static int say = -1; if (say < 0) { const char* e = getenv("PS3_PC_FX_HIT_LOG"); say = e && *e == '1'; }
              ns += ps3_ft_now() - t0; if ((u32)s_hx.n > most) most = (u32)s_hx.n;
              if (say && ++pics % 120u == 0) { fprintf(stderr, "[hits] %u pictures, %.0f us each, %u hits shown, at most %u pieces\n", pics, (double)ns / 1000.0 / pics, s_hx.made, most); } }
            if (s_gfx.s.ni > i0) gfx_send((u32)in, g.zdepths[z].handle, i0, s_gfx.s.ni - i0);
            s_gfx_own = 0; s_gfx.hits = 0;
        }
        s_gfx.phase = s_gfx.s.tick_n ? 2 : 0;
    }
    if (s_gfx.phase == 2) { if (comp) s_gfx.phase = 3; return; }
}
/* phase 3: every draw, large or small */
static void gfx_after(void)
{
    const eng_vp_memo* vp = NULL; const eng_fp_memo* fp = NULL;
    if (eng_guest_programs(&vp, &fp) && fp && PO_FP(fp->structural) == 0x136d0d1989147bd8ull) return;
    if (g.be->set_composite && s_up_gate_comp) eng_composite_note();         /* the picture is brought up to the window's size now, not with the draw itself */
    rsx_dsp_surface sf;
    rsx_dsp_get_surface(&g.rsx, &sf);
    if (sf.clip_w != g.width || sf.clip_h != g.height || eng_surface_format(sf.color_format) != RSX_BE_FMT_R8G8B8A8) return;       /* one of the HUD's own small pictures, which may come first: still to do */
    s_gfx.phase = 0;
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
    if (!(pc_guns_on() || pc_fp_on() || pc_guns_fx_test_on() || pc_hits_wanted()) || !g.be->gfx_caps || !g.be->gfx_run) return;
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
    if (!getenv("PS3_PC_GUNS_LINES")) ps3_setting_setenv("PS3_PC_GUNS_LINES", "0");       /* the simple lines of vk_overlay_guns.inc: every kind has its effect */
}
