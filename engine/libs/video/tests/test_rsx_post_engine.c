/*
 * rsx_post.inc against a model of the guest: soft effects through the smaller layer, unseen sprites, draws that
 * write nothing, and the merged depth of field / glow source / blur passes (PS3_PC_POST). No game, no GPU.
 *
 * The test sends a frame like the game's through rsx_draw_engine_method() and keeps its own account of what every
 * guest target must hold. The backend is a small simulator over the engine's handles: a full-screen pass combines
 * symbolic pictures (one number for rgb, one for alpha), a sprite paints real pixels, a merged pass is worked out as
 * the game's sequence it stands for. Checked: the presented picture is the model's; the effects buffer is the model's
 * wherever something reads it; the merged passes really ran, and stopped for good when a frame read a picture they do
 * not make. Built with RSX_POST_TEST: the test says which of the game's programs its own stand for.
 * Argument: a seed. Exit 0 = every check passed.
 */
#include "rsx_draw_engine.h"
#include "rsx_primitives.h"
#include "rsx_test_programs.h"
#include "../../include/ps3emu/ps3_settings.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#define GUEST_BYTES     (48u << 20)
#define GUEST_LOCAL_EA  (8u << 20)
u8* vm_base;
u32 ppu_vm_size;
volatile u32 g_gcm_xlate_gen = 1;
u32 cellGcmResolveLocated(int local, u32 offset) { return local ? GUEST_LOCAL_EA + offset : offset; }
u32 cellGcmResolveIO(u32 offset) { return offset < GUEST_LOCAL_EA ? offset : 0; }
u64 g_po_test_fp, g_po_test_vp; int g_po_test_mode = -1, g_po_test_cls = -1;

static int g_failures;
#define FAIL(...) do { if (g_failures++ < 40) { printf("[FAIL] " __VA_ARGS__); printf("   (line %d)\n", __LINE__); } } while (0)
#define CHECK(c, ...) do { if (!(c)) FAIL(__VA_ARGS__); } while (0)

static u32 s_rng = 1u;
static u32 rnd(void) { s_rng ^= s_rng << 13; s_rng ^= s_rng >> 17; s_rng ^= s_rng << 5; return s_rng; }
static float rf(float a, float b) { return a + (b - a) * (float)(rnd() >> 8) / 16777216.0f; }
static u64 mix(u64 a, u64 b) { a ^= b + 0x9E3779B97F4A7C15ull + (a << 6) + (a >> 2); a *= 0xFF51AFD7ED558CCDull; return a ^ (a >> 33); }

/* ---- pictures --------------------------------------------------------------- */
#define FW 1280
#define FH 720
typedef struct { u64 rgb, a; } sym;
typedef struct { float c[4]; } px;
static px *s_ref, *s_img[2]; static u32 s_img_of[2]; static u32 s_img_n;      /* the model's effects buffer; F and L */
/* what the current draw is (set by the test before it is sent) */
enum { K_PASS, K_SPRITES, K_Z, K_DEAD };
typedef struct { int x0, y0, x1, y1; } rect;
static struct { int kind; u64 fp; u32 cmask, blend; u64 c; rect r[64]; u32 nr; float s[4]; int add; } cur;
static u32 s_frame;

static u64 hc(const float (*c)[4], u32 rows) { u64 h = 7; for (u32 i = 0; i < rows * 4u; i++) { u32 u; memcpy(&u, &c[i / 4][i % 4], 4); h = mix(h, u); } return h; }
/* the game's passes, a channel group at a time */
static sym run(u64 fp, sym in, u64 c, sym dst, u32 cmask, u32 blend)
{
    sym o;
    if (fp == 0x1fee50e6424f17f9ull) { o.rgb = mix(mix(mix(fp, in.rgb), in.a), c); o.a = mix(mix(fp + 1, in.a), c); }   /* source alpha, nothing of dst */
    else if (fp == 0x67de822cd6878355ull || fp == 0xe6ffee402389db0aull) { o.rgb = mix(fp, in.rgb); o.a = mix(fp, in.a); }
    else if (fp == 0x53b52e72a54d8e27ull) { o.rgb = mix(mix(fp, in.rgb), c); o.a = mix(mix(fp, in.a), c); }
    else if (fp == 0x76c22dbce2a0342eull) { o.rgb = mix(mix(mix(fp, in.rgb), c), dst.rgb); o.a = 0; }
    else if (fp == 0x30369c57cd951d17ull) { o.rgb = 0; o.a = mix(fp, in.a); }
    else {
        o.rgb = mix(mix(fp, in.rgb), in.a); o.a = mix(o.rgb, 3);
        if (blend) { o.rgb = mix(o.rgb, dst.rgb); o.a = mix(o.a, dst.a); }
    }
    if (!(cmask & 0x00010101u)) o.rgb = dst.rgb;
    if (!(cmask & 0x01000000u)) o.a = dst.a;
    return o;
}
static px over(px d, const float* s, int add)
{
    const float a = add ? 0.0f : s[3];
    for (int k = 0; k < 3; k++) d.c[k] = s[k] + (1.0f - a) * d.c[k];
    if (!add) d.c[3] = s[3] + (1.0f - a) * d.c[3];
    return d;
}
static void paint(px* im) { for (u32 i = 0; i < cur.nr; i++) for (int y = cur.r[i].y0; y < cur.r[i].y1; y++) for (int x = cur.r[i].x0; x < cur.r[i].x1; x++) im[y * FW + x] = over(im[y * FW + x], cur.s, cur.add); }

/* ---- the backend ------------------------------------------------------------ */
#define MAXH (1u << 20)
typedef struct { u32 view; u32 w, h; u8 depth; signed char img; sym s; } obj;
static obj* o;
static u32 s_next = 1, s_tgt, s_z, s_tex0, s_mask;
static u32 s_ran[RSX_BE_POST_COUNT], s_draws, s_clears, s_to_l, s_fsize_made;
static sym s_shown;
static float s_scale = 1.0f;
static u32 newh(void) { const u32 h = s_next++; if (h >= MAXH) { printf("[FAIL] handle space\n"); exit(2); } memset(&o[h], 0, sizeof o[h]); o[h].img = -1; return h; }
static u32 base(u32 h) { while (h && o[h].view) h = o[h].view; return h; }
static int  r_init(void* u, u32 w, u32 h) { (void)u; (void)w; (void)h; return 0; }
static void r_shutdown(void* u) { (void)u; }
static void r_submit(void* u, u32 reason) { (void)u; (void)reason; }
static u32  r_tex_create(void* u, rsx_be_format f, u32 w, u32 h, u32 m, u32 fa, u32 re, u32 rf_) { (void)u; (void)f; (void)w; (void)h; (void)m; (void)fa; (void)re; (void)rf_; return newh(); }
static void r_tex_upload(void* u, u32 t, u32 face, u32 mip, u32 w, u32 h, const void* src, u32 row, u32 rows) { (void)u; (void)t; (void)face; (void)mip; (void)w; (void)h; (void)src; (void)row; (void)rows; }
static void r_release(void* u, u32 h) { (void)u; (void)h; }
static u32  r_color_create(void* u, rsx_be_format f, u32 w, u32 h, const void* seed, u32 row)
{
    (void)u; (void)f; (void)seed; (void)row;
    const u32 hd = newh(); o[hd].w = w; o[hd].h = h;
    o[hd].s.rgb = mix(0xBAD, hd); o[hd].s.a = mix(0xBAD, hd);      /* what a new target holds nobody may read */
    if ((w == FW && h == FH && s_fsize_made) || (w == 640 && h == 360)) {
        const int k = w == FW ? 0 : 1;
        o[hd].img = (signed char)k; s_img_of[k] = hd; s_img_n++;
        for (u32 i = 0; i < FW * FH; i++) s_img[k][i].c[0] = 99.0f;
    }
    return hd;
}
static u32  copy_of(u32 s) { const u32 hd = newh(); o[hd].s = o[s].s; o[hd].w = o[s].w; o[hd].h = o[s].h; return hd; }
static u32  r_reduce(void* u, u32 s, u32 w, u32 h) { (void)u; (void)w; (void)h; return copy_of(s); }
static u32  r_view(void* u, u32 s, u32 remap, u32 f) { (void)u; (void)remap; (void)f; const u32 hd = newh(); o[hd].view = s; return hd; }
static u32  r_depth_create(void* u, u32 w, u32 h) { (void)u; const u32 hd = newh(); o[hd].depth = 1; o[hd].w = w; o[hd].h = h; o[hd].s.rgb = o[hd].s.a = mix(0xBADD, hd); return hd; }
static u32  r_depth_snap(void* u, u32 d, u32 w, u32 h) { (void)u; (void)w; (void)h; return copy_of(d); }
static u32  r_color_snap(void* u, u32 s) { (void)u; return copy_of(s); }
static u32  r_pipe(void* u, const char* vs, const char* ps, const rsx_be_render_state* rs, const rsx_vertex_layout_plan* l, u32 st, rsx_be_format f, u32 n)
{ (void)u; (void)vs; (void)ps; (void)rs; (void)l; (void)st; (void)f; (void)n; return newh(); }
static void r_targets(void* u, const u32* s, u32 n, u32 d) { (void)u; s_tgt = n && s ? s[0] : 0u; s_z = d; }
static void r_bind(void* u, u32 p) { (void)u; (void)p; }
static void r_vsc(void* u, const void* d, u32 n) { (void)u; (void)d; (void)n; }
static void r_vsr(void* u, const void* r, u32 a, u32 b, const void* t, u32 c, u32 d) { (void)u; (void)r; (void)a; (void)b; (void)t; (void)c; (void)d; }
static void r_tex(void* u, const u32* t, const rsx_be_sampler_desc* s, u32 mask) { (void)u; (void)s; s_mask = mask; s_tex0 = (mask & 1u) ? t[0] : 0u; }
static void r_vtex(void* u, const u32* t, const rsx_be_sampler_desc* s, u32 mask) { (void)u; (void)t; (void)s; (void)mask; }
static void r_vp(void* u, float x, float y, float w, float h) { (void)u; (void)x; (void)y; (void)w; (void)h; }
static void r_sc(void* u, u32 x, u32 y, u32 w, u32 h) { (void)u; (void)x; (void)y; (void)w; (void)h; }
static void r_st(void* u, u32 r) { (void)u; (void)r; }
static u64 zdown(u64 z) { return mix(0x2D0, z); }
static void drawn(void)
{
    s_draws++;
    const sym in = s_tex0 ? o[base(s_tex0)].s : (sym){ 0, 0 };
    if (cur.kind == K_PASS) o[s_tgt].s = run(cur.fp, in, cur.c, o[s_tgt].s, cur.cmask, cur.blend);
    else if (cur.kind == K_Z) o[s_z].s.rgb = o[s_z].s.a = mix(0x5EA, cur.c);
    else if (cur.kind == K_SPRITES) {
        if (o[s_tgt].img < 0) { FAIL("frame %u: a sprite draw went to h%u %ux%u", s_frame, s_tgt, o[s_tgt].w, o[s_tgt].h); return; }
        paint(s_img[o[s_tgt].img]);
        s_to_l += (u32)o[s_tgt].img;
        /* the depth it is tested against, and the one its program reads, belong to its target */
        const u64 f = mix(0x5EA, 0xF0000000u + s_frame), want = o[s_tgt].img ? zdown(f) : f;
        CHECK(o[s_z].s.a == want, "frame %u: a sprite draw into the %s is tested against another depth", s_frame, o[s_tgt].img ? "layer" : "effects buffer");
        CHECK(in.a == want, "frame %u: a sprite draw into the %s reads another depth", s_frame, o[s_tgt].img ? "layer" : "effects buffer");
    }
}
static void r_draw(void* u, rsx_topology t, const void* v, u32 nv, u32 st, const u32* idx, u32 ni) { (void)u; (void)t; (void)v; (void)nv; (void)st; (void)idx; (void)ni; drawn(); }
static u32  r_vb(void* u, const void* d, u32 n) { (void)u; (void)d; (void)n; return newh(); }
static void r_dvb(void* u, rsx_topology t, u32 vb, u32 nv, u32 st, const u32* idx, u32 ni) { (void)u; (void)t; (void)vb; (void)nv; (void)st; (void)idx; (void)ni; drawn(); }
static void r_dib(void* u, rsx_topology t, u32 vb, u32 nv, u32 st, u32 ib, u32 ni) { (void)u; (void)t; (void)vb; (void)nv; (void)st; (void)ib; (void)ni; drawn(); }
static void r_pre(void* u, u32 vb) { (void)u; (void)vb; }
static void r_clear(void* u, u32 s, const float c[4])
{
    (void)u; s_clears++;
    o[s].s.rgb = mix(0xC1, (u64)(c[0] * 255.0f)); o[s].s.a = mix(0xC2, (u64)(c[3] * 255.0f));
    if (o[s].img >= 0) for (u32 i = 0; i < FW * FH; i++) memcpy(s_img[o[s].img][i].c, c, 16);
}
static void r_clear_ds(void* u, u32 d, u32 f, float z, u8 s) { (void)u; (void)z; (void)s; if (f & RSX_BE_CLEAR_DEPTH) o[d].s.rgb = o[d].s.a = 0xD00D; }
static void r_present(void* u, u32 s) { (void)u; s_shown = o[s].s; }
static void r_read(void* u, u32 s, u32 x, u32 y, u32 w, u32 h, void* out, u32 pitch) { (void)u; (void)s; (void)x; (void)y; if (out) for (u32 r = 0; r < h; r++) memset((u8*)out + (size_t)r * pitch, 0, (size_t)w * 4u); }
static void r_gen(void* u, u32 g) { (void)u; (void)g; }
static int  r_caps(void* u, rsx_be_post_caps* c) { (void)u; c->vram_mb = 8192; c->integrated = 0; c->scale = c->scale_x = &s_scale; return 1; }
static void r_post(void* u, const rsx_be_post* p)
{
    (void)u; s_ran[p->prog]++;
    const sym a = o[p->in[0]].s, none = { 0, 0 };
    obj* d = &o[p->out];
    for (u32 i = 0; i < 3; i++) if (p->in[i]) CHECK(((p->zin >> i) & 1u) == o[p->in[i]].depth && p->in_w[i] <= o[p->in[i]].w && p->in_h[i] <= o[p->in[i]].h && p->in_w[i], "pass %u input %u is no picture of %ux%u", p->prog, i, p->in_w[i], p->in_h[i]);
    CHECK(p->out_w <= d->w && p->out_h <= d->h && p->out_w, "pass %u target %ux%u", p->prog, p->out_w, p->out_h);
    switch (p->prog) {
    case RSX_BE_POST_ZDOWN: d->s.rgb = d->s.a = zdown(a.a); break;
    case RSX_BE_POST_LAYER_UP: {
        CHECK(d->img == 0 && o[p->in[0]].img == 1, "the layer goes from h%u over h%u", p->in[0], p->out);
        if (d->img || o[p->in[0]].img != 1) break;
        CHECK(o[p->in[1]].s.a == zdown(o[p->in[2]].s.a), "frame %u: the layer comes back with another depth", s_frame);
        for (u32 y = p->y0; y < p->y1 && y < FH; y++) for (u32 x = p->x0; x < p->x1 && x < FW; x++) {
            px* f = &s_img[0][y * FW + x]; const px l = s_img[1][y * FW + x];
            for (int k = 0; k < 4; k++) f->c[k] = l.c[k] + (1.0f - l.c[3]) * f->c[k];
        }
        break; }
    case RSX_BE_POST_DOF: {
        sym e = run(0x30369c57cd951d17ull, o[p->in[1]].s, 0, none, 0x01000000u, 0), b = run(0x67de822cd6878355ull, e, 0, none, 0x01000000u, 0);
        b = run(0x67de822cd6878355ull, a, 0, b, 0x00010101u, 0);
        d->s = run(0xe6ffee402389db0aull, b, 0, none, 0x01010101u, 0);
        break; }
    case RSX_BE_POST_BLOOM: {
        const sym t = run(0x1fee50e6424f17f9ull, a, hc(p->c, 2), none, 0x01010101u, 1), q = run(0xe6ffee402389db0aull, t, 0, none, 0x01010101u, 0);
        d->s = run(0x76c22dbce2a0342eull, o[p->in[1]].s, hc(p->c + 2, 2), q, 0x00010101u, 1);
        break; }
    case RSX_BE_POST_BLUR: d->s = run(0x53b52e72a54d8e27ull, run(0x53b52e72a54d8e27ull, a, hc(p->c, 5), none, 0x01010101u, 0), hc(p->c + 5, 5), none, 0x01010101u, 0); break;
    }
}
static const rsx_draw_backend g_sim = {
    .init = r_init, .shutdown = r_shutdown, .submit_and_wait = r_submit, .texture_create = r_tex_create, .texture_upload = r_tex_upload,
    .texture_release = r_release, .color_target_create = r_color_create, .color_target_release = r_release, .surface_view = r_view,
    .depth_target_create = r_depth_create, .depth_target_release = r_release, .depth_snapshot = r_depth_snap, .color_snapshot = r_color_snap,
    .depth_snapshot_rgba8 = r_depth_snap, .color_target_create_guest = r_color_create, .color_reduce = r_reduce, .pipeline_create = r_pipe,
    .pipeline_release = r_release, .bind_targets = r_targets, .bind_pipeline = r_bind, .bind_vs_constants = r_vsc, .bind_ps_constants = r_vsc,
    .bind_textures = r_tex, .bind_vertex_textures = r_vtex, .set_viewport = r_vp, .set_scissor = r_sc, .set_stencil_ref = r_st, .draw = r_draw,
    .clear_color = r_clear, .clear_depth_stencil = r_clear_ds, .present = r_present, .readback = r_read, .bind_vs_constants_range = r_vsr,
    .vbuf_create = r_vb, .vbuf_release = r_release, .draw_vbuf = r_dvb, .draw_vbuf_ib = r_dib, .vbuf_prefetch = r_pre, .vs_constants_gen = r_gen,
    .draw_vbuf_ib_again = r_dib, .post_caps = r_caps, .post_run = r_post };

/* ---- the stream and the model ------------------------------------------------ */
static void m(u32 method, u32 arg) { rsx_draw_engine_method(method, arg); }
static void be32(u8* p, u32 w) { p[0] = (u8)(w >> 24); p[1] = (u8)(w >> 16); p[2] = (u8)(w >> 8); p[3] = (u8)w; }
static u32 f2u(float f) { u32 u; memcpy(&u, &f, 4); return u; }
static void half(u8* p, float f)
{
    u32 u = f2u(f), h = 0; const int e = (int)(u >> 23 & 255u) - 112;
    if (e > 0) h = (e >= 31 ? 0x7BFFu : (u32)e << 10 | (u >> 13 & 1023u)) | (u >> 16 & 0x8000u);
    p[0] = (u8)(h >> 8); p[1] = (u8)h;
}
#define SCENE 0x00040000u
#define DISP0 0x00400000u
#define DISP1 0x007A0000u
#define FX    0x00B9E000u
#define AB    0x00C40000u
#define E3    0x00D20000u
#define F2    0x010B0000u
#define MAINZ 0x01100000u
#define FZ    0x01490000u
#define SIX   0x01830000u
#define VTX   0x01900000u
#define CARDS 0x01920000u
#define TSOFT 0x01A00000u
#define TSHRP 0x01A10000u
#define FPS   0x01A20000u
typedef struct { u32 off, w, h; sym s; } gt;
static gt s_gt[64]; static u32 s_ngt;
static struct { u32 off; u64 z; } s_gz[4];
static gt* G(u32 off, u32 w, u32 h) { for (u32 i = 0; i < s_ngt; i++) if (s_gt[i].off == off && s_gt[i].w == w && s_gt[i].h == h) return &s_gt[i]; s_gt[s_ngt].off = off; s_gt[s_ngt].w = w; s_gt[s_ngt].h = h; return &s_gt[s_ngt++]; }
static u64* Z(u32 off) { for (u32 i = 0; i < 4; i++) { if (!s_gz[i].off) s_gz[i].off = off; if (s_gz[i].off == off) return &s_gz[i].z; } return NULL; }

static void target(u32 off, u32 w, u32 h, u32 z)
{
    m(0x0194, 0xFEED0000u); m(0x0198, 0xFEED0000u);
    m(0x0200, w << 16); m(0x0204, h << 16); m(0x0208, 5u | (2u << 5) | (1u << 8)); m(0x020C, w * 4u); m(0x022C, 1280u * 4u);
    m(0x0210, off); m(0x0214, z); m(0x0220, 1u);
    m(0x0A00, w << 16); m(0x0A04, h << 16); m(0x08C0, w << 16); m(0x08C4, h << 16);
    m(0x0A20, f2u(w / 2.0f)); m(0x0A24, f2u(h / 2.0f)); m(0x0A28, f2u(0.5f)); m(0x0A2C, 0);
    m(0x0A30, f2u(w / 2.0f)); m(0x0A34, f2u(-(h / 2.0f))); m(0x0A38, f2u(0.5f)); m(0x0A3C, 0);
}
static void unit(u32 u, u32 off, u32 w, u32 h, u32 fmt, u32 mips, u32 pitch)
{
    const u32 b = 0x1A00 + u * 0x20u;
    m(b, off); m(b + 4, 1u | (2u << 4) | (fmt << 8) | (mips << 16)); m(b + 8, 0x00030303u); m(b + 0xC, off ? 0x80000000u : 0); m(b + 0x10, 0xAAE4u);
    m(b + 0x14, (2u << 24) | (2u << 16)); m(b + 0x18, (w << 16) | h); m(0x1840 + u * 4u, pitch);
}
static void arrays(int cards, u32 at)
{
    static const u8 a[5] = { 0, 3, 8, 9, 10 };
    if (cards) {
        static const u32 f[5] = { 0x000C2442u, 0x000C2444u, 0x000C2443u, 0x000C1042u, 0x000C2433u }, d[5] = { 0, 24, 16, 0, 28 };
        for (int i = 0; i < 5; i++) { m(0x1740 + a[i] * 4u, f[i]); m(0x1680 + a[i] * 4u, a[i] == 9 ? VTX : at + d[i]); }
    } else {
        for (int i = 0; i < 5; i++) m(0x1740 + a[i] * 4u, 2u);
        m(0x1740, 2u | (4u << 4) | (16u << 8)); m(0x174C, 2u | (4u << 4) | (16u << 8)); m(0x1680, VTX); m(0x168C, VTX + 256u);
    }
}
static void consts(u32 at, const float (*c)[4], u32 rows) { m(0x1EFC, at); for (u32 i = 0; i < rows * 4u; i++) m(0x1F00 + (i & 3u) * 4u + (i / 4u % 8u) * 16u, f2u(c[i / 4][i % 4])); }
static void state(u32 cmask, u32 blend, u32 sf, u32 df, int zt, int zw)
{
    m(0x0324, cmask); m(0x0310, blend); m(0x0314, sf); m(0x0318, df); m(0x0320, 0x80068006u);
    m(0x0A74, (u32)zt); m(0x0A70, (u32)zw); m(0x0A6C, zt && zw ? 0x0207u : 0x0203u); m(0x0328, 0); m(0x0304, 0); m(0x0374, 0);
}
static void clear(u32 mask) { m(0x1D90, 0); m(0x1D94, mask); }
/* a full-screen pass: the model's account, then the stream */
static float s_fc[2][4];                                   /* its program's two inline constants */
static u32 s_fp_at;
static void pass(u64 fp, u32 dst, u32 w, u32 h, u32 src, u32 sw, u32 sh, u32 cmask, u32 blend, u32 sf, u32 df, const float (*vc)[4], u32 rows)
{
    const int z = src == MAINZ;
    gt* d = G(dst, w, h);
    cur.kind = K_PASS; cur.fp = fp; cur.cmask = cmask; cur.blend = blend; cur.nr = 0;
    cur.c = fp == 0x53b52e72a54d8e27ull ? hc(vc, 5) : hc(s_fc, 2);
    if (fp == 0x76c22dbce2a0342eull) { float c[2][4]; memcpy(c, s_fc, sizeof c); c[1][3] = 0; cur.c = hc(c, 2); }     /* it uses .x and .rgb */
    const sym in = z ? (sym){ *Z(MAINZ), *Z(MAINZ) } : G(src, sw, sh)->s;
    d->s = run(fp, in, cur.c, d->s, cmask, blend);
    g_po_test_fp = fp; g_po_test_vp = 1;
    target(dst, w, h, SIX); state(cmask, blend, sf, df, 0, 0); arrays(0, 0);
    unit(0, src, sw, sh, 0xA5u, 1, sw * 4u);
    if (vc) consts(fp == 0x53b52e72a54d8e27ull ? 462u : 463u, vc, rows);
    /* the two constants sit inside the program, as the game's: a new copy when they change */
    u8* p = vm_base + GUEST_LOCAL_EA + FPS + s_fp_at;
    rsx_test_fp_instr(p, RSX_TEST_FP_OPC(RSX_TEST_FP_OP_TEX) | RSX_TEST_FP_MASK_XYZW | RSX_TEST_FP_INSRC_TC0, RSX_TEST_FP_SRC_INPUT | RSX_TEST_FP_SWZ_IDENT);
    for (u32 i = 0; i < 2; i++) {
        rsx_test_fp_instr(p + 16 + 32 * i, RSX_TEST_FP_OPC(RSX_TEST_FP_OP_MOV) | RSX_TEST_FP_MASK_XYZW | RSX_TEST_FP_OUTREG(2 + i) | (i ? RSX_TEST_FP_END : 0u), 2u | RSX_TEST_FP_SWZ_IDENT);
        for (u32 k = 0; k < 4; k++) rsx_test_fp_put_word(p + 32 + 32 * i + k * 4u, f2u(s_fc[i][k]));
    }
    m(0x08E4, (FPS + s_fp_at) | 1u);
    s_fp_at = (s_fp_at + 256u) & 0xFFFFu;
    m(0x1808, RSX_PRIMITIVE_TRIANGLES); m(0x1814, 0u | (2u << 24)); m(0x1808, 0);
}
#define ALL 0x01010101u
static void generic(u64 id, u32 dst, u32 w, u32 h, u32 src, u32 sw, u32 sh, int add) { pass(id, dst, w, h, src, sw, sh, ALL, (u32)add, 1, 1, NULL, 0); }
static void depth(u32 surf, u32 w, u32 h, u32 z, u32 tag)      /* geometry that writes depth, no colour */
{
    cur.kind = K_Z; cur.c = tag; *Z(z) = mix(0x5EA, tag);
    g_po_test_fp = g_po_test_vp = 1;
    target(surf, w, h, z); state(0, 0, 1, 0, 1, 1); arrays(0, 0); unit(0, SIX, 16, 16, 0xA5u, 1, 64);
    m(0x1808, RSX_PRIMITIVE_TRIANGLES); m(0x1814, 0u | (2u << 24)); m(0x1808, 0);
}
static u32 s_unknown = 1000000u, s_mid;
static u32 s_dead_sent, s_unseen, s_sharp_sent, s_card_at;
static void dead(u32 disp)
{
    cur.kind = K_DEAD; s_dead_sent++;
    g_po_test_fp = 0x6304bfd61114c039ull; g_po_test_vp = 1;
    target(disp, 1280, 720, MAINZ); state(0, 0, 1, 0, 1, 0); arrays(0, 0);
    m(0x1808, RSX_PRIMITIVE_TRIANGLES); m(0x1814, 0u | (2u << 24)); m(0x1808, 0);
}
/* n sprites facing the camera (it looks along +z from 0, clip w = z), each painted by the model as its screen box */
static void sprites(u32 n, int sharp, int add, float big, int off)
{
    const float f = 1.5f;
    static const float M[4][4] = { { 1.5f, 0, 0, 0 }, { 0, 1.5f * 1.7777778f, 0, 0 }, { 0, 0, 1, 1 }, { 0, 0, -10, 0 } };
    cur.kind = K_SPRITES; cur.nr = 0; cur.add = add;
    cur.s[3] = rf(0.05f, 0.9f);
    for (int k = 0; k < 3; k++) cur.s[k] = cur.s[3] * rf(0, 1);
    if (s_card_at + n * 36u > 0x10000u) s_card_at = 0;
    const u32 at = CARDS + s_card_at; s_card_at += n * 36u;
    u8* r = vm_base + GUEST_LOCAL_EA + at;
    memset(r, 0, n * 36u);
    for (u32 i = 0; i < n; i++, r += 36) {
        const float z = expf(rf(5.5f, 9.0f)), nx = off ? (rnd() & 1 ? rf(3.0f, 6.0f) : -rf(3.0f, 6.0f)) : rf(-1.0f, 1.0f), ny = rf(-1.0f, 1.0f);
        const float hw = big * rf(0.4f, 1.0f) * z / f, hh = big * rf(0.4f, 1.0f) * z / f;
        const float x = nx * z / f, y = ny * z / (f * 1.7777778f);
        be32(r, f2u(x)); be32(r + 4, f2u(y)); be32(r + 8, f2u(z));
        half(r + 16, hw * 2.0f); half(r + 22, hh * 2.0f); r[24] = r[25] = r[26] = 255; r[27] = 128; half(r + 28, 1); half(r + 30, 1); half(r + 32, 1);
        /* the quad the game's program makes: half the long axis to each side, half the width across it, at right angles to the view */
        const float zc = z;
        double b[3] = { 0, z * hw, -(double)y * hw };              /* cross(pos, axis x) */
        const double bn = sqrt(b[1] * b[1] + b[2] * b[2]);
        double q0 = 1e30, q1 = -1e30, p0 = 1e30, p1 = -1e30;
        for (int c = 0; c < 4; c++) {
            const double s = c & 1 ? 1 : -1, t = c & 2 ? 1 : -1;
            const double cx = x + s * hw, cy = y + t * hh * b[1] / bn, cz = zc + t * hh * b[2] / bn;
            const double sx = (cx * f / cz * 0.5 + 0.5) * FW, sy = (0.5 - cy * f * 1.7777778 / cz * 0.5) * FH;
            if (sx < q0) q0 = sx;
            if (sx > q1) q1 = sx;
            if (sy < p0) p0 = sy;
            if (sy > p1) p1 = sy;
        }
        rect k = { (int)ceil(q0 - 0.499), (int)ceil(p0 - 0.499), (int)floor(q1 - 0.501) + 1, (int)floor(p1 - 0.501) + 1 };
        if (k.x0 < 0) k.x0 = 0;
        if (k.y0 < 0) k.y0 = 0;
        if (k.x1 > FW) k.x1 = FW;
        if (k.y1 > FH) k.y1 = FH;
        if (k.x0 < k.x1 && k.y0 < k.y1) cur.r[cur.nr++] = k;
    }
    paint(s_ref);
    if (!cur.nr) s_unseen++;
    s_sharp_sent += (u32)sharp;
    /* now and then a program the engine does not know: full size, over whatever the layer holds */
    g_po_test_fp = 2; g_po_test_vp = !(rnd() % s_unknown) ? 5 : rnd() & 1 ? 0x5fffecdd33857db1ull : 0x24fde21fff2d1441ull;
    target(FX, 512, 288, FZ);
    if (add) state(ALL, 1, 0x00000302u, 0x00010001u, 1, 0); else state(ALL, 1, 0x03050302u, 0x00010303u, 1, 0);
    arrays(1, at); consts(256, M, 4);
    static const float atlas[1][4] = { { 1, 1, 1, 1 } };
    consts(463, atlas, 1);
    unit(0, FZ, 512, 288, 0xA5u, 1, 512 * 4); unit(1, sharp ? TSHRP : TSOFT, 64, 64, 0x88u, 7, 0);
    m(0x08E4, (FPS + 0x10000u) | 1u);
    m(0x1808, RSX_PRIMITIVE_TRIANGLES);
    for (u32 v = 0; v < n * 12u; v += 240u) { const u32 c = n * 12u - v < 240u ? n * 12u - v : 240u; m(0x1814, v | (c - 1u) << 24); }
    m(0x1808, 0);
    unit(1, 0, 16, 16, 0xA5u, 1, 64);
}
static void check_fx(const char* who)
{
    double worst = 0; u32 at = 0;
    for (u32 i = 0; i < FW * FH; i++) for (int k = 0; k < 4; k++) { const double e = fabs((double)s_ref[i].c[k] - s_img[0][i].c[k]); if (!(e <= worst)) { worst = e; at = i; } }
    CHECK(worst < 2e-5, "frame %u: the effects buffer read by %s is off by %g at (%u,%u): %.4f %.4f, wanted %.4f %.4f", s_frame, who, worst, at % FW, at / FW,
          s_img[0][at].c[0], s_img[0][at].c[3], s_ref[at].c[0], s_ref[at].c[3]);
}
#define E6 0xe6ffee402389db0aull
#define B53 0x53b52e72a54d8e27ull
enum { ODD_NONE, ODD_READ_STRIP, ODD_READ_DISPLAY, ODD_BREAK_DOF, ODD_BREAK_BLUR, ODD_DRAW_IN_BLUR };
static u32 s_steps_sent;
static void frame(u32 nfx, int odd)
{
    const float t = (float)s_frame, taps[4][4] = { { 1 / 1280.f, 1 / 720.f, .25f, 1 }, { -1 / 1280.f, 1 / 720.f, .25f, 1 }, { 1 / 1280.f, -1 / 720.f, .25f, 1 }, { -1 / 1280.f, -1 / 720.f, .25f, 1 } };
    const float tap2[4][4] = { { .0015625f, .00277778f, .25f, 1 }, { -.0015625f, .00277778f, .25f, 1 }, { .0015625f, -.00277778f, .25f, 1 }, { -.0015625f, -.00277778f, .25f, 1 } };
    float h[5][4] = { { 4 / 320.f, 0, .036f, 1 }, { 2.375f / 320, 0, .2f, 1 }, { .475f / 320, 0, .358f, 1 }, { -1.424f / 320, 0, .295f, 1 }, { -3.324f / 320, 0, .111f, 1 } }, v[5][4];
    for (int i = 0; i < 5; i++) { v[i][0] = 0; v[i][1] = h[i][0] * 320 / 180; v[i][2] = h[i][2] * (2 + .01f * t); v[i][3] = 1; }
    const u32 disp = s_frame & 1u ? DISP1 : DISP0;
    s_fc[0][0] = .1f + t * .001f; s_fc[0][1] = s_fc[0][2] = s_fc[0][3] = 0; for (int k = 0; k < 4; k++) s_fc[1][k] = 1 + .01f * t;
    /* the scene: cleared, depth, a picture */
    target(SCENE, 1280, 720, MAINZ); m(0x1D8C, 0xFFFFFF00u); clear(0xF3u); G(SCENE, 1280, 720)->s = (sym){ mix(0xC1, 0), mix(0xC2, 0) };
    depth(SCENE, 1280, 720, MAINZ, 0x10000u + s_frame);
    generic(0x1000u + s_frame, SCENE, 1280, 720, SIX, 16, 16, 1);
    /* depth of field source */
    pass(0x30369c57cd951d17ull, E3, 1280, 720, MAINZ, 1280, 720, 0x01000000u, 0, 1, 0, NULL, 0);
    pass(0x67de822cd6878355ull, AB, 1280, 180, E3, 1280, 720, 0x01000000u, 0, 1, 0, NULL, 0);
    if (odd == ODD_BREAK_DOF) generic(0x77, F2, 320, 180, SCENE, 1280, 720, 0);
    pass(0x67de822cd6878355ull, AB, 1280, 180, SCENE, 1280, 720, 0x00010101u, 0, 1, 0, NULL, 0);
    pass(E6, E3, 320, 180, AB, 1280, 180, ALL, 0, 1, 0, taps, 4);
    pass(E6, F2, 320, 180, E3, 320, 180, ALL, 0, 1, 0, tap2, 4);
    generic(0x59313a119f622eb5ull, SCENE, 1280, 720, F2, 320, 180, 1);
    if (odd == ODD_READ_STRIP) generic(0x78, SCENE, 1280, 720, AB, 1280, 180, 1);
    /* effects */
    s_fsize_made = 1;           /* a target of the display's size made now is the effects buffer */
    depth(FX, 512, 288, FZ, 0xF0000000u + s_frame);
    target(FX, 512, 288, FZ); clear(0xF0u);
    G(FX, 512, 288)->s = (sym){ mix(0xC1, 0), mix(0xC2, 0) };
    memset(s_ref, 0, sizeof(px) * FW * FH);
    s_fsize_made = 0;
    for (u32 i = 0; i < nfx; i++) {
        const u32 r = rnd() % 100u;
        sprites(1u + rnd() % (r < 5 ? 40u : 3u), r > 92, rnd() % 4 == 0, r < 30 ? rf(.2f, .7f) : r < 60 ? .02f : .0004f, r % 9 == 0);
        if (rnd() % 60 == 0) dead(disp);
        if (nfx > 10 && rnd() % 150 == 0) { s_mid++; generic(0x90, SCENE, 1280, 720, FX, 512, 288, 1); check_fx("a pass between the effects"); }
    }
    /* glow source */
    pass(0x1fee50e6424f17f9ull, disp, 1280, 720, SCENE, 1280, 720, ALL, 1, 0x03020302u, 0, NULL, 0);
    check_fx("the glow source");
    pass(E6, E3, 320, 180, disp, 1280, 720, ALL, 0, 1, 0, taps, 4);
    pass(0x76c22dbce2a0342eull, E3, 320, 180, FX, 512, 288, 0x00010101u, 1, 0x00010001u, 0x03030303u, NULL, 0);
    if (odd == ODD_READ_DISPLAY) generic(0x79, SCENE, 1280, 720, disp, 1280, 720, 1);
    pass(B53, F2, 320, 180, E3, 320, 180, ALL, 0, 1, 0, h, 5);
    if (odd == ODD_BREAK_BLUR) generic(0x7A, SCENE, 1280, 720, SIX, 16, 16, 1);
    pass(B53, E3, 320, 180, F2, 320, 180, ALL, 0, 1, 0, v, 5);
    s_steps_sent += 9;
    for (int i = 0; i < 4; i++) dead(disp);
    /* composite */
    generic(0x136d0d1989147bd8ull, disp, 1280, 720, SCENE, 1280, 720, 0);
    generic(0x80, disp, 1280, 720, E3, 320, 180, 1);
    generic(0x81, disp, 1280, 720, FX, 512, 288, 1);
    check_fx("the composite");
    rsx_draw_engine_present_buffer(disp == DISP1);
    s_frame++;
}
static void tex(u32 at, int sharp)
{
    u8* p = vm_base + GUEST_LOCAL_EA + at;
    for (u32 i = 0; i < 512u; i++, p += 16) {
        const u8 a = sharp ? (i & 1 ? 255 : 0) : 128;
        p[0] = a; p[1] = sharp ? 0 : 126; memset(p + 2, sharp ? 0x88 : 0, 6);
        const u32 c0 = 0xFFFFu, c1 = sharp ? 0u : 0xF7BEu;
        p[8] = (u8)c0; p[9] = (u8)(c0 >> 8); p[10] = (u8)c1; p[11] = (u8)(c1 >> 8); memset(p + 12, sharp ? 0x44 : 0x55, 4);
    }
}
static int same(void) { const sym w = G(s_frame & 1u ? DISP0 : DISP1, 1280, 720)->s; return w.rgb == s_shown.rgb && w.a == s_shown.a; }

int main(int argc, char** argv)
{
    s_rng = argc > 1 ? (u32)atoi(argv[1]) * 2654435761u | 1u : 1u;
    const char* off = getenv("PS3_PC_POST"); const int on = !(off && off[0] == '0');
    vm_base = (u8*)VirtualAlloc((void*)(uintptr_t)0x300000000ull, GUEST_BYTES, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    o = (obj*)calloc(MAXH, sizeof *o); s_ref = (px*)calloc(FW * FH, sizeof(px)); s_img[0] = (px*)calloc(FW * FH, sizeof(px)); s_img[1] = (px*)calloc(FW * FH, sizeof(px));
    if (!vm_base || !o || !s_ref || !s_img[0] || !s_img[1]) { printf("[FAIL] memory\n"); return 2; }
    ppu_vm_size = GUEST_BYTES;
    rsx_draw_engine_set_backend(&g_sim);
    if (rsx_draw_engine_init(1280, 720) != 0) { printf("[FAIL] engine init\n"); return 2; }
    rsx_draw_engine_set_display_buffer(0, 0, DISP0, 1280u * 4u, 1280, 720); rsx_draw_engine_set_display_buffer(1, 0, DISP1, 1280u * 4u, 1280, 720);
    u8 vp[32];
    rsx_test_vp_mov_out(vp, 0, RSX_TEST_VP_SWZ_IDENT, 0, 0); rsx_test_vp_mov_out(vp + 16, 3, RSX_TEST_VP_SWZ_IDENT, 7, 1);
    m(0x1E9C, 0); for (u32 i = 0; i < 8u; i++) { u32 w; memcpy(&w, vp + i * 4u, 4); m(0x0B80 + (i & 3u) * 4u, w); } m(0x1EA0, 0);
    rsx_test_fp_tex_r0_tc0(vm_base + GUEST_LOCAL_EA + FPS + 0x10000u, 0);
    for (u32 i = 0; i < 128u; i++) be32(vm_base + GUEST_LOCAL_EA + VTX + i * 4u, f2u((float)(i % 17u) / 8.0f - 1.0f));
    tex(TSOFT, 0); tex(TSHRP, 1);
    m(0x1FC0, 0); m(0x1738, 0); m(0x173C, 0);

    /* quiet frames, then a fight, then quiet again */
    u32 bad = 0;
    for (u32 f = 0; f < 45; f++) {
        s_unknown = f % 3 == 0 ? 25u : f % 3 == 1 ? 120u : 1000000u;
        frame(f < 12 ? 2 : f < 34 ? 60 + rnd() % 200u : 1, ODD_NONE);
        if (!same()) { bad++; if (bad < 5) FAIL("frame %u: another picture is shown", s_frame - 1u); }
    }
    printf("seed run: %u reads between the effects; %u draws reached the backend; %u sprite draws sharp, %u unseen, %u sprite draws went to the layer; passes: depth %u, layer %u, glow source %u, blur %u, depth of field %u\n",
           s_mid, s_draws, s_sharp_sent, s_unseen, s_to_l, s_ran[0], s_ran[1], s_ran[2], s_ran[3], s_ran[4]);
    if (on) {
        CHECK(s_ran[RSX_BE_POST_DOF] == 45 - 8, "depth of field merged in %u frames", s_ran[RSX_BE_POST_DOF]);
        CHECK(s_ran[RSX_BE_POST_BLOOM] == 45 - 8, "glow source merged in %u frames", s_ran[RSX_BE_POST_BLOOM]);
        CHECK(s_ran[RSX_BE_POST_BLUR] == 45 - 8, "blur merged in %u frames", s_ran[RSX_BE_POST_BLUR]);
        CHECK(s_to_l > 500 && s_ran[RSX_BE_POST_LAYER_UP] > 40, "the layer took %u draws and was put down %u times", s_to_l, s_ran[RSX_BE_POST_LAYER_UP]);
    } else CHECK(!(s_ran[0] | s_ran[1] | s_ran[2] | s_ran[3] | s_ran[4]) && !s_to_l, "PS3_PC_POST=0 still ran passes");
    /* a frame that does something else: it may show one wrong picture, the next ones not, and that pass is the game's again */
    static const struct { int odd, prog; } k[] = { { ODD_READ_STRIP, RSX_BE_POST_DOF }, { ODD_READ_DISPLAY, RSX_BE_POST_BLOOM }, { ODD_BREAK_BLUR, RSX_BE_POST_BLUR } };
    const int first = (int)(rnd() % 3u);
    for (int i = 0; i < 3; i++) {
        const int j = (first + i) % 3;
        frame(3, k[j].odd);
        const u32 ran = s_ran[k[j].prog];
        for (int f = 0; f < 14; f++) { frame(3, f == 5 ? k[j].odd : ODD_NONE); CHECK(same(), "frame %u: another picture is shown after a surprise (%d)", s_frame - 1u, k[j].odd); }
        CHECK(s_ran[k[j].prog] == ran, "a merged pass that was wrong once ran again (%d)", k[j].odd);
    }
    rsx_draw_engine_shutdown();
    printf("%s: %d failure(s)\n", g_failures ? "FAILED" : "ALL PASSED", g_failures);
    return g_failures ? 1 : 0;
}
