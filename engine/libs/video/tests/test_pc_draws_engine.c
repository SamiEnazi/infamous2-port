/*
 * (pc_draws) PS3_PC_DRAWS through the whole draw engine: the picture must not depend on it.
 *
 * Native draw lists (rsx_pcr_lists.c), as the game's jobs submit them, run through the engine against a backend that
 * DRAWS: every target is a row of 64 pixels with colour, depth and stencil, every draw covers some of them at a depth
 * given by its vertex buffer and its object rows, with a colour made of everything it was drawn with (pipeline text and
 * state, textures' contents at that moment, constants, dynamic state). Depth, stencil, blend and write masks work as on
 * the GPU. The contents of every presented, copied or read target go into the log: PS3_PC_DRAWS=0 and =1 (and its
 * sub-switches) must give the same log, whatever was sorted, merged or instanced.
 *
 * The frames mix what ends a batch: engine draws between lists, clears, target switches, textures written, fragment
 * programs patched, a target or depth buffer read as a texture, blended draws, order-dependent stencil, polygon
 * offsets, second opaque layers on the same vertices, scissor and stencil reference changes.
 * Characters' pieces too (PS3_PC_DRAWS_SKIN): owned meshes drawn by pose (PCR_OP_POSE) or by a palette (PCR_OP_MESH),
 * with and without an array the skinning does not replace, with a tint in a register that now and then changes. The
 * backend keeps what set_skin / set_skin_pose were given under a row number, as the real one does, and says "the twin is
 * not there" to one question in seven; a batch's vertex buffer must be what its raw data expands to.
 *     python -I test_pc_draws_engine_win.py       Usage of the binary: test_pc_draws_engine <log> [seed] [frames]
 */
#include "rsx_draw_engine.h"
#include "rsx_primitives.h"
#include "rsx_test_programs.h"
#include "ps3emu/ps3_pcr.h"
#include "../pc_draws.h"
#include "../rsx_post_table.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#define GUEST_BYTES     (16u << 20)
#define GUEST_LOCAL_EA  (8u << 20)
u8* vm_base;
u32 ppu_vm_size;
volatile u32 g_gcm_xlate_gen = 1;
u32 cellGcmResolveLocated(int local, u32 offset) { return local ? GUEST_LOCAL_EA + offset : offset; }
u32 cellGcmResolveIO(u32 offset) { return offset < GUEST_LOCAL_EA ? offset : 0; }
void rsx_pcr_exec_list_here(u32 id);
void rsx_pcr_native_report(u32 frame);

u64 g_po_test_fp, g_po_test_vp; int g_po_test_mode = -1, g_po_test_cls = -1;   /* rsx_post.inc with RSX_POST_TEST */
static u64 s_nfx;
static FILE* s_out;
static int s_trace;
static u64 mix(u64 a, u64 b) { a ^= b + 0x9E3779B97F4A7C15ull + (a << 6) + (a >> 2); a *= 0xFF51AFD7ED558CCDull; return a ^ (a >> 32); }
#ifdef PC_TEST_REAL_BACKEND   /* test_vk_draws.c: these frames on the GPU, through rsx_vulkan_backend.c */
static void real_poses(u32 fr); static void real_init(void); static void real_frame(u32 fr); static void real_done(void);
#define REAL 1
#else
#define REAL 0
/* ---- the drawing backend ------------------------------------------------------------------------------------- */
#define NPX 64
#define NOBJ (1u << 20)
typedef struct { int kind; u64 h; u32 src; u8* d; u32 n; u32 c[NPX], z[NPX], s[NPX]; } obj;   /* 1 texture, 2 colour, 3 depth, 4 view, 5 vbuf, 6 pipeline */
static obj** s_obj;
static u32 s_next = 1;
static rsx_be_render_state* s_rs;     /* by pipeline handle */
static u64 s_ndraw, s_nbatch, s_ninst;
static u64 h64(const void* p, size_t n)
{
    const u8* b = (const u8*)p; u64 h = 1469598103934665603ull;
    for (size_t i = 0; b && i < n; i++) { h ^= b[i]; h *= 1099511628211ull; }
    return h;
}
static u32 mk(int kind) { const u32 h = s_next++; if (h >= NOBJ) { printf("[FAIL] too many objects\n"); exit(2); } s_obj[h] = (obj*)calloc(1, sizeof(obj)); s_obj[h]->kind = kind; return h; }
static obj* ob(u32 h) { return h < NOBJ ? s_obj[h] : NULL; }
static u64 content(u32 h)
{
    const obj* o = ob(h);
    if (!o) return 0;
    if (o->kind == 4) return mix(content(o->src), o->h);
    if (o->kind == 2) return h64(o->c, sizeof o->c);
    if (o->kind == 5) return h64(o->d, o->n);
    if (o->kind == 3) return mix(h64(o->z, sizeof o->z), h64(o->s, sizeof o->s));
    return o->h;
}
static struct {
    u32 tgt[RSX_BE_MAX_COLOR_TARGETS], ntgt, depth, pipe;
    const u8* rows; u32 first, count; u64 tail, ps, dyn; u8 vsw[512 * 16];
    u32 tmask, tex[RSX_BE_MAX_TEXTURES]; u64 samp[RSX_BE_MAX_TEXTURES];
    float vp[4]; u32 sc[4], sref; float bias[2]; int clamp, hud;
    u32 skin;                                    /* what set_skin prepared for the next draw: its row, 0 = nothing */
} S;
#define NSK (1u << 16)
static struct { u64 pal; const float* vtx; u32 rows; } s_sk[NSK];   /* row -> what was given (the meshes stay) */
static u32 s_skn;
static u64 s_nsk, s_nskb;                        /* skinned draws, of them in batches */
static int r_init(void* u, u32 w, u32 h) { (void)u; (void)w; (void)h; return 0; }
static void r_shutdown(void* u) { (void)u; }
static void r_submit(void* u, u32 reason) { (void)u; (void)reason; }
static u32 r_tex_create(void* u, rsx_be_format f, u32 w, u32 h, u32 mips, u32 faces, u32 remap, u32 rf)
{ (void)u; const u32 o = mk(1); s_obj[o]->h = mix(mix(f, w * 65536ull + h), mix(mips * 256ull + faces, (u64)remap << 32 | rf)); return o; }
static void r_tex_upload(void* u, u32 t, u32 face, u32 mip, u32 w, u32 h, const void* src, u32 row, u32 rows)
{ (void)u; obj* o = ob(t); if (o) o->h = mix(mix(face * 64ull + mip, w * 65536ull + h), h64(src, (size_t)row * rows)); }
static void r_release(void* u, u32 h) { (void)u; if (h && h < NOBJ && s_obj[h]) { free(s_obj[h]->d); free(s_obj[h]); s_obj[h] = NULL; } }
static u32 r_color_create(void* u, rsx_be_format f, u32 w, u32 h, const void* seed, u32 row) { (void)u; (void)f; (void)w; (void)h; (void)seed; (void)row; return mk(2); }
static u32 r_surface_view(void* u, u32 s, u32 remap, u32 f)
{
    (void)u; static struct { u32 s, r, f, v; } t[256];
    for (u32 i = 0; i < 256; i++) if (t[i].v && t[i].s == s && t[i].r == remap && t[i].f == f) return t[i].v;
    for (u32 i = 0; i < 256; i++) if (!t[i].v) { const u32 v = mk(4); s_obj[v]->src = s; s_obj[v]->h = mix(remap, f); t[i].s = s; t[i].r = remap; t[i].f = f; return t[i].v = v; }
    return 0;
}
static u32 r_depth_create(void* u, u32 w, u32 h) { (void)u; (void)w; (void)h; const u32 o = mk(3); for (u32 i = 0; i < NPX; i++) s_obj[o]->z[i] = ~0u; return o; }
static u32 snap(u32 h, u64 salt) { const u32 o = mk(1); s_obj[o]->h = mix(content(h), salt); fprintf(s_out, "snapshot %016llX\n", (unsigned long long)s_obj[o]->h); return o; }
static u32 r_depth_snapshot(void* u, u32 d, u32 w, u32 h) { (void)u; return snap(d, w * 65536ull + h); }
static u32 r_color_snapshot(void* u, u32 s) { (void)u; return snap(s, 1); }
static u32 r_depth_rgba8(void* u, u32 d, u32 w, u32 h) { (void)u; return snap(d, w * 65536ull + h + 7u); }
static u32 r_pipeline_create(void* u, const char* vs, const char* ps, const rsx_be_render_state* rs, const rsx_vertex_layout_plan* l, u32 stride, rsx_be_format f, u32 n)
{
    (void)u; const u32 o = mk(6);
    s_obj[o]->h = mix(mix(h64(vs, strlen(vs)), h64(ps, strlen(ps))), mix(h64(rs, sizeof *rs), mix(l->mask * 4096ull + stride, f * 16ull + n)));
    s_rs[o] = *rs; s_obj[o]->src = strstr(vs, "sk_pal") != NULL;
    if (s_trace) { fprintf(s_out, "P %016llX %016llX %016llX %u %u %u", (unsigned long long)s_obj[o]->h, (unsigned long long)h64(vs, strlen(vs)), (unsigned long long)h64(ps, strlen(ps)), stride, (u32)f, n);
        for (u32 i = 0; i < sizeof *rs / 4u; i++) fprintf(s_out, " %X", ((const u32*)rs)[i]);
        fputc('\n', s_out); }
    return o;
}
static void r_bind_targets(void* u, const u32* s, u32 n, u32 d) { (void)u; for (u32 i = 0; i < n; i++) S.tgt[i] = s[i]; S.ntgt = n; S.depth = d; }
static void r_bind_pipeline(void* u, u32 p) { (void)u; S.pipe = p; }
static void r_bind_vs(void* u, const void* d, u32 n) { (void)u; S.rows = S.vsw; memcpy(S.vsw, d, n < sizeof S.vsw ? n : sizeof S.vsw); S.first = 0; S.count = 512; S.tail = h64((const u8*)d + 512u * 16u, 32); }
static void r_bind_ps(void* u, const void* d, u32 n) { (void)u; S.ps = h64(d, n); }
static void r_bind_vs_range(void* u, const void* rows, u32 first, u32 count, const void* tail, u32 tb, u32 total)
{ (void)u; (void)total; S.rows = (const u8*)rows; S.first = first; S.count = count; S.tail = h64(tail, tb); }
static void r_vs_gen(void* u, u32 g) { (void)u; (void)g; }
static void r_bind_textures(void* u, const u32* t, const rsx_be_sampler_desc* s, u32 mask)
{ (void)u; S.tmask = mask; for (u32 i = 0; i < RSX_BE_MAX_TEXTURES; i++) if (mask >> i & 1u) { S.tex[i] = t[i]; S.samp[i] = s ? h64(&s[i], sizeof s[i]) : 0; } }
static void r_bind_vtextures(void* u, const u32* t, const rsx_be_sampler_desc* s, u32 mask) { (void)u; (void)t; (void)s; (void)mask; }
static void r_viewport(void* u, float x, float y, float w, float h) { (void)u; S.vp[0] = x; S.vp[1] = y; S.vp[2] = w; S.vp[3] = h; }
static void r_scissor(void* u, u32 x, u32 y, u32 w, u32 h) { (void)u; S.sc[0] = x; S.sc[1] = y; S.sc[2] = w; S.sc[3] = h; }
static void r_stencil(void* u, u32 r) { (void)u; S.sref = r; }
static void r_bias(void* u, float c, float s) { (void)u; S.bias[0] = c; S.bias[1] = s; }
static void r_clamp(void* u, int c) { (void)u; S.clamp = c; }
static void r_hud(void* u, int hud, u32 w) { (void)u; (void)w; if (hud < 3) S.hud = hud; }
static u32 r_vbuf_create(void* u, const void* d, u32 n) { (void)u; const u32 o = mk(5); s_obj[o]->d = (u8*)malloc(n + 4u); if (d) memcpy(s_obj[o]->d, d, n); s_obj[o]->n = n; return o; }

extern int g_rsx_dbounds_native; void rsx_draw_engine_depth_bounds(float out[2]);
static int cmp(u32 f, u32 a, u32 b)
{
    switch (f) { case 0x200: return 0; case 0x201: return a < b; case 0x202: return a == b; case 0x203: return a <= b; case 0x204: return a > b;
                 case 0x205: return a != b; case 0x206: return a >= b; default: return 1; }
}
static u32 sop(u32 op, u32 v, u32 ref) { return op == 0x1E01 ? ref & 0xFFu : op == 0x1E02 ? (v < 255u ? v + 1u : v) : op == 0 ? 0u : v; }
/* one draw: what the program reads is c[256..259] (the object) and c[467] (its literal) */
static void raster(u64 vtx, u64 idx, const u8* obj4, const u8* lit)
{
    const obj* P = ob(S.pipe); if (!P) { fprintf(s_out, "draw without a pipeline\n"); return; }
    const rsx_be_render_state* rs = &s_rs[S.pipe];
    u64 geo = mix(mix(vtx, idx), h64(obj4, 64));
    const u32 x0 = (u32)(geo % 40u), x1 = x0 + 8u + (u32)((geo >> 8) % 24u), zb = (u32)(geo >> 16) & 0xFFFFFu, sl = (u32)(geo >> 40) & 0x3FFFu;
    u64 col = mix(mix(P->h, h64(lit, 32)), mix(mix(S.ps, S.tail), mix((u64)S.clamp, geo)));
    for (u32 i = 0; i < RSX_BE_MAX_TEXTURES; i++) if (S.tmask >> i & 1u) col = mix(col, mix(content(S.tex[i]), S.samp[i] + i));
    col = mix(col, h64(S.vp, sizeof S.vp)); col = mix(col, (u64)S.hud);
    if (rs->depth_bounds) { float b[2]; rsx_draw_engine_depth_bounds(b); col = mix(col, h64(b, sizeof b)); }     /* read at the draw, as the Vulkan backend does */
    obj* D = ob(S.depth);
    const u32 lo = S.sc[0] / 4u, hi = (S.sc[0] + S.sc[2]) / 4u;                  /* the scissor's x, 4 to a pixel */
    if (s_trace) {                                       /* PCD_TRACE=1: every draw, in the order the backend got it */
        fprintf(s_out, "D %llu geo %016llX obj %016llX lit %016llX pipe %016llX ps %016llX tail %016llX clamp %d hud %d sc %u,%u,%u,%u sref %u bias %g,%g vp %g,%g,%g,%g rt %u z %u", (unsigned long long)s_ndraw,
                (unsigned long long)vtx, (unsigned long long)h64(obj4, 64), (unsigned long long)h64(lit, 32), (unsigned long long)P->h, (unsigned long long)S.ps, (unsigned long long)S.tail, S.clamp, S.hud,
                S.sc[0], S.sc[1], S.sc[2], S.sc[3], S.sref, S.bias[0], S.bias[1], S.vp[0], S.vp[1], S.vp[2], S.vp[3], S.ntgt ? S.tgt[0] : 0u, S.depth);
        for (u32 i = 0; i < RSX_BE_MAX_TEXTURES; i++) if (S.tmask >> i & 1u) fprintf(s_out, " t%u %016llX/%016llX", i, (unsigned long long)content(S.tex[i]), (unsigned long long)S.samp[i]);
        fputc('\n', s_out);
    }
    s_ndraw++;
    for (u32 x = x0; x < x1 && x < NPX; x++) {
        if (x < lo || x >= hi) continue;
        const u32 z = zb * 16u + x * sl + (u32)(int)(S.bias[0] * 64.0f) + (u32)(int)(S.bias[1] * 1024.0f);
        if (D) {
            if (rs->stencil_enable) {
                const u32 v = D->s[x];
                const int sp = cmp(rs->s_func, S.sref & rs->s_func_mask, v & rs->s_func_mask), zp = !rs->depth_test || cmp(rs->depth_func, z, D->z[x]);
                D->s[x] = (v & ~rs->s_write_mask) | (sop(!sp ? rs->s_fail : !zp ? rs->s_zfail : rs->s_zpass, v, S.sref) & rs->s_write_mask);
                if (!sp) continue;
            }
            if (rs->depth_test) { if (!cmp(rs->depth_func, z, D->z[x])) continue; if (rs->depth_write) D->z[x] = z; }
        }
        for (u32 t = 0; t < S.ntgt; t++) {
            obj* C = ob(S.tgt[t]); if (!C) continue;
            if (!(t ? rs->color_mask : rs->color_mask)) continue;
            const u32 c = (u32)mix(col, x + t * 64u);
            C->c[x] = rs->blend_enable ? (u32)mix(C->c[x], c) : c;
        }
    }
}
/* the triangles as the GPU reads them: per index, the vertex's bytes */
static void draw_bound(u32 vb, u32 stride, u32 nv, u32 ib, u32 ni)
{
    const obj *V = ob(vb), *I = ob(ib);
    u64 geo = stride;
    const u32 sk = S.skin; S.skin = 0;
    if (ob(S.pipe) && ob(S.pipe)->src != (sk != 0)) { fprintf(s_out, sk ? "skin data without a skinning pipeline\n" : "skinned draw without its data\n"); return; }
    if (sk) { geo = mix(geo, s_sk[sk % NSK].pal); s_nsk++; }
    if (!V || !V->d || (ib && (!I || !I->d))) { fprintf(s_out, "draw from a released buffer\n"); return; }
    for (u32 i = 0; i < (ib ? ni : nv); i++) {
        const u32 x = ib ? ((const u32*)I->d)[i] : i;
        if ((ib && (i + 1u) * 4u > I->n) || (x + 1u) * stride > V->n) { fprintf(s_out, "index out of range\n"); return; }
        geo = mix(geo, h64(V->d + (size_t)x * stride, stride));
        if (sk) { if (x * 4u + 3u >= s_sk[sk % NSK].rows) { fprintf(s_out, "skin row out of range\n"); return; } geo = mix(geo, h64(s_sk[sk % NSK].vtx + (size_t)x * 16u, 64)); }
    }
    static u8 lit[32]; memset(lit, 0, sizeof lit);
    static u8 ob4[64]; memset(ob4, 0, sizeof ob4);
    for (u32 r = 0; r < 4; r++) if (256u + r >= S.first && 256u + r < S.first + S.count) memcpy(ob4 + r * 16u, S.rows + (256u + r) * 16u, 16);
    if (467u >= S.first && 467u < S.first + S.count) memcpy(lit, S.rows + 467u * 16u, 16);   /* (row 466 is written, not read) */
    raster(geo, 0, ob4, lit);
}
static void r_draw(void* u, rsx_topology t, const void* v, u32 nv, u32 stride, const u32* idx, u32 ni)
{ (void)t; const u32 a = r_vbuf_create(u, v, nv * stride), b = idx ? r_vbuf_create(u, idx, ni * 4u) : 0; draw_bound(a, stride, nv, b, ni); r_release(u, a); r_release(u, b); }
static void r_draw_vbuf(void* u, rsx_topology t, u32 vb, u32 nv, u32 stride, const u32* idx, u32 ni)
{ (void)t; const u32 b = idx ? r_vbuf_create(u, idx, ni * 4u) : 0; draw_bound(vb, stride, nv, b, ni); r_release(u, b); }
static void r_draw_vbuf_ib(void* u, rsx_topology t, u32 vb, u32 nv, u32 stride, u32 ib, u32 ni) { (void)u; (void)t; draw_bound(vb, stride, nv, ib, ni); }
static void r_set_skin(void* u, const float* pal, u32 pr, const float* vtx, u32 vr)
{ (void)u; S.skin = ++s_skn; if (!(s_skn % NSK)) S.skin = ++s_skn; s_sk[S.skin % NSK].pal = h64(pal, pr * 16u); s_sk[S.skin % NSK].vtx = vtx; s_sk[S.skin % NSK].rows = vr; }
static void r_set_skin_pose(void* u, const void* pose, const float* vtx, u32 vr)
{ const pcr_pose* p = (const pcr_pose*)pose; float d[24] = { 0 }; memcpy(d, &p->cur, 24); memcpy(d + 6, p->move, 12); r_set_skin(u, d, 6, vtx, vr); }
static int r_skin_take(void* u, u32 pipeline, rsx_be_skin* out)
{
    static u32 q; (void)u;
    if (!out) return ob(pipeline) && ob(pipeline)->src && ++q % 7u != 0;
    memset(out, 0, sizeof *out); out->row = S.skin; S.skin = 0; return out->row != 0;
}
static u32 r_raw_formats(void* u) { (void)u; return ~0u; }
static void r_draw_raw_ib(void* u, rsx_topology t, const rsx_be_raw_attr* at, u32 na, const void* d, u32 bytes, u32 nv, u32 ib, u32 ni)
{
    (void)t; (void)bytes;
    u8* x = (u8*)calloc(nv, na * 16u); pcd_raw_expand(at, na, (const u8*)d, nv, na * 16u, x);
    const u32 vb = r_vbuf_create(u, x, nv * na * 16u); free(x);
    draw_bound(vb, na * 16u, nv, ib, ni); r_release(u, vb);
}
static void r_draw_raw(void* u, rsx_topology t, const rsx_be_raw_attr* at, u32 na, const void* d, u32 bytes, u32 nv, const u32* idx, u32 ni)
{ const u32 b = idx ? r_vbuf_create(u, idx, ni * 4u) : 0; r_draw_raw_ib(u, t, at, na, d, bytes, nv, b, ni); r_release(u, b); }
static void r_draw_batch(void* u, const rsx_be_batch* b)
{
    (void)u; s_nbatch++;
    if ((ob(S.pipe) && ob(S.pipe)->src) != (b->skin != NULL) || !b->skin != !b->raw) fprintf(s_out, "bad skinned batch\n");
    for (u32 k = 0; b->raw && k < b->ncmd; k++) {
        const rsx_be_batch_raw* r = &b->raw[k]; const rsx_be_batch_cmd* c = &b->cmd[k];
        u8* x = (u8*)calloc(c->vertex_count, c->stride); pcd_raw_expand(r->attrs, r->nattr, (const u8*)r->data, c->vertex_count, c->stride, x);
        if (!ob(c->vbuf) || r->nattr * 16u != c->stride || ob(c->vbuf)->n < c->vertex_count * c->stride || memcmp(x, ob(c->vbuf)->d, (size_t)c->vertex_count * c->stride))
            fprintf(s_out, "a piece's vertex buffer is not its data\n");
        free(x);
    }
    if (b->tail_bytes != 32u || b->total_bytes != 514u * 16u || b->first + b->count > RSX_BE_VSC_HI || (b->hi_count && b->hi_first < RSX_BE_VSC_HI))
        fprintf(s_out, "bad batch\n");
    S.tail = h64(b->tail, b->tail_bytes);
    for (u32 k = 0; k < b->ncmd; k++) {
        if (b->cmd[k].ninst > 1u) s_ninst += b->cmd[k].ninst;
        for (u32 q = 0; q < b->cmd[k].ninst; q++) {
            memset(S.vsw, 0xEE, sizeof S.vsw);                     /* a row the batch does not give must not be read */
            memcpy(S.vsw + b->first * 16u, b->pool + (size_t)b->row[b->cmd[k].inst0 + q] * 16u, b->count * 16u);
            memcpy(S.vsw + b->hi_first * 16u, b->hi, b->hi_count * 16u);
            S.rows = S.vsw; S.first = 0; S.count = 512;
            if (b->skin) { S.skin = b->skin[b->cmd[k].inst0 + q].row; s_nskb++; }
            draw_bound(b->cmd[k].vbuf, b->cmd[k].stride, b->cmd[k].vertex_count, b->cmd[k].ibuf, b->cmd[k].index_count);
        }
    }
}
static void r_prefetch(void* u, u32 vb) { (void)u; (void)vb; }
static void r_clear_color(void* u, u32 s, const float c[4]) { (void)u; obj* o = ob(s); if (o) for (u32 i = 0; i < NPX; i++) o->c[i] = (u32)h64(c, 16); }
static void r_clear_ds(void* u, u32 d, u32 f, float z, u8 s)
{ (void)u; (void)z; obj* o = ob(d); if (o) for (u32 i = 0; i < NPX; i++) { if (f & 1u) o->z[i] = ~0u; if (f & 2u) o->s[i] = s; } }
/* the soft layer's two passes: its depth out of the effects buffer's, and what it holds over that buffer */
static u64 s_npost[RSX_BE_POST_COUNT];
static int r_post_caps(void* u, rsx_be_post_caps* c) { static const float one = 1.0f; (void)u; c->vram_mb = 8192; c->integrated = 0; c->scale = c->scale_x = &one; return 1; }
static void r_post_run(void* u, const rsx_be_post* p)
{
    (void)u; obj *O = ob(p->out), *I = ob(p->in[0]); if (!O || !I) return;
    static const float zero[4]; const u32 none = (u32)h64(zero, 16);
    s_npost[p->prog]++;
    if (s_trace) fprintf(s_out, "P %u out %u in %u %016llX\n", p->prog, p->out, p->in[0], (unsigned long long)content(p->in[0]));
    for (u32 i = 0; i < NPX; i++) {
        if (p->prog == RSX_BE_POST_ZDOWN) { O->z[i] = I->z[i]; O->s[i] = I->s[i]; }
        else if (I->c[i] != none) O->c[i] = (u32)mix(O->c[i], I->c[i]);
    }
}
static void r_present(void* u, u32 s) { (void)u; fprintf(s_out, "present %016llX\n", (unsigned long long)content(s)); }
static void r_readback(void* u, u32 s, u32 x, u32 y, u32 w, u32 h, void* out, u32 pitch)
{ (void)u; fprintf(s_out, "readback %016llX\n", (unsigned long long)content(s)); (void)x; (void)y; if (out) for (u32 r = 0; r < h; r++) memset((u8*)out + (size_t)r * pitch, 0x40, (size_t)w * 4u); }
static const rsx_draw_backend g_soft = {
    .init = r_init, .shutdown = r_shutdown, .submit_and_wait = r_submit, .texture_create = r_tex_create, .texture_upload = r_tex_upload,
    .texture_release = r_release, .color_target_create = r_color_create, .color_target_release = r_release, .surface_view = r_surface_view,
    .depth_target_create = r_depth_create, .depth_target_release = r_release, .depth_snapshot = r_depth_snapshot,
    .color_snapshot = r_color_snapshot, .depth_snapshot_rgba8 = r_depth_rgba8, .pipeline_create = r_pipeline_create, .pipeline_release = r_release,
    .bind_targets = r_bind_targets, .bind_pipeline = r_bind_pipeline, .bind_vs_constants = r_bind_vs, .bind_ps_constants = r_bind_ps,
    .bind_textures = r_bind_textures, .bind_vertex_textures = r_bind_vtextures, .set_viewport = r_viewport, .set_scissor = r_scissor,
    .set_stencil_ref = r_stencil, .draw = r_draw, .clear_color = r_clear_color, .clear_depth_stencil = r_clear_ds, .present = r_present,
    .readback = r_readback, .bind_vs_constants_range = r_bind_vs_range, .vbuf_create = r_vbuf_create, .vbuf_release = r_release,
    .draw_vbuf = r_draw_vbuf, .set_hud = r_hud, .set_depth_bias = r_bias, .set_depth_clamp = r_clamp, .draw_vbuf_ib = r_draw_vbuf_ib,
    .vbuf_prefetch = r_prefetch, .vs_constants_gen = r_vs_gen, .draw_vbuf_ib_again = r_draw_vbuf_ib, .draw_batch = r_draw_batch,
    .set_skin = r_set_skin, .set_skin_pose = r_set_skin_pose, .skin_take = r_skin_take, .raw_formats = r_raw_formats, .draw_raw = r_draw_raw, .draw_raw_ib = r_draw_raw_ib,
    .post_caps = r_post_caps, .post_run = r_post_run,
};

#endif /* !PC_TEST_REAL_BACKEND */

/* ---- the frames ---------------------------------------------------------------------------------------------- */
static void m(u32 method, u32 arg) { rsx_draw_engine_method(method, arg); }
static u32 s_rng = 0x12345678u;
static u32 rnd(u32 n) { s_rng = s_rng * 1664525u + 1013904223u; return (s_rng >> 8) % n; }
#define VTX_MAIN   0x00010000u
#define IDX_MAIN   0x00030000u
#define TEX_MAIN   0x00040000u     /* four 8 x 8 textures, 4 KB apart */
#define FP_LOCAL   0x00001000u     /* programs 0x100 apart */
#define RT_A_LOCAL 0x00040000u
#define RT_B_LOCAL 0x000C0000u
#define ZETA_LOCAL 0x00100000u
#define ZSH_LOCAL  0x00180000u
#define FX_LOCAL   0x00200000u     /* the effects buffer, 512 x 288, and its depth */
#define FXZ_LOCAL  0x00300000u
#define NVERT 96u
static void put_be32(u8* p, u32 w) { p[0] = (u8)(w >> 24); p[1] = (u8)(w >> 16); p[2] = (u8)(w >> 8); p[3] = (u8)w; }
static u32 f2u(float f) { u32 u; memcpy(&u, &f, 4); return u; }

static u32 s_w[1 << 16], s_n, s_nd;       /* the list being written */
static u32 s_rh;                           /* its open register op (index of the header), 0 = none */
static void l_reg(u32 r, u32 v)
{
    if (!s_rh) { s_rh = s_n + 1u; s_w[s_n++] = (u32)PCR_OP_REGS << 24 | 1u; s_w[s_n++] = 0; }
    s_w[s_n++] = r; s_w[s_n++] = v; s_w[s_rh - 1u] += 2u; s_w[s_rh]++;
}
static void l_const(u32 slot, u32 nvec, const u32* w) { s_rh = 0; s_w[s_n++] = (u32)PCR_OP_CONST << 24 | (2u + 4u * nvec); s_w[s_n++] = slot; s_w[s_n++] = nvec; memcpy(s_w + s_n, w, nvec * 16u); s_n += nvec * 4u; }
static void l_draw(u32 off, u32 fmt, u32 n) { s_rh = 0; s_w[s_n++] = (u32)PCR_OP_DRAW << 24 | 3u; s_w[s_n++] = off; s_w[s_n++] = fmt; s_w[s_n++] = n; s_nd++; }
static void l_run(void)
{
    s_rh = 0; s_w[s_n++] = 0xFF000000u;
    const u32 id = rsx_pcr_list_submit(s_w, s_n, s_nd);
    if (!id) { printf("[FAIL] list refused\n"); exit(2); }
    rsx_pcr_exec_list_here(id);
    s_n = s_nd = 0;
}
typedef void (*wr)(u32, u32);
static void upload_vp(u32 slot, const u8* words, u32 instrs)
{
    m(0x1E9C, slot);
    for (u32 i = 0; i < instrs * 4u; i++) { u32 w; memcpy(&w, words + i * 4u, 4); m(0x0B80 + (i & 3u) * 4u, w); }
}
/* MOV o[out], c[row] */
static void vp_const_out(u8* p, u32 row, u32 out, int end)
{
    rsx_test_vp_mov_out(p, 0, RSX_TEST_VP_SWZ_IDENT, out, end);
    u32 d1, d2; memcpy(&d1, p + 4, 4); memcpy(&d2, p + 8, 4);
    const u32 s0 = rsx_test_vp_src(3u, 0, RSX_TEST_VP_SWZ_IDENT);
    d1 = (d1 & ~0xFFu) | (s0 >> 9) | (row & 511u) << 12; d2 = (d2 & 0x7FFFFFu) | (s0 & 0x1FFu) << 23;
    memcpy(p + 4, &d1, 4); memcpy(p + 8, &d2, 4);
}
#if REAL
/* one instruction, its sources as (type, register): type 1 temp, 2 input, 3 constant; dst: an output, or temp r0 (~0u) */
static void vp_op(u8* p, u32 op, u32 in, u32 row, u32 s0, u32 s1, u32 s2, u32 out, int end)
{
    const u32 a = rsx_test_vp_src(s0, 0, RSX_TEST_VP_SWZ_IDENT), b = rsx_test_vp_src(s1, 0, RSX_TEST_VP_SWZ_IDENT), c = rsx_test_vp_src(s2, 0, RSX_TEST_VP_SWZ_IDENT);
    const u32 w[4] = { out == ~0u ? 0u : 0x3Fu << 15 | 1u << 30, a >> 9 | in << 8 | (row & 511u) << 12 | op << 22, c >> 11 | b << 6 | (a & 0x1FFu) << 23,
                       (end ? 1u : 0u) | (out == ~0u ? 31u : out) << 2 | 0x3Fu << 7 | 0xFu << 13 | (c & 0x7FFu) << 21 };
    memcpy(p, w, 16);
}
#endif
static void tex(wr w, u32 unit, u32 loc, u32 offset, u32 wh)
{
    const u32 b = 0x1A00 + unit * 0x20;
    w(b + 0x00, offset); w(b + 0x04, (loc ? 1u : 2u) | (2u << 4) | ((0x85u | 0x20u) << 8) | (1u << 16)); w(b + 0x08, 0x00030303u);
    w(b + 0x0C, 0x80000000u); w(b + 0x10, 0xAAE4u); w(b + 0x14, (2u << 24) | (2u << 16)); w(b + 0x18, (wh << 16) | wh); w(0x1840 + unit * 4u, wh * 4u);
}
static void surface(u32 color, u32 zeta, int colour)
{
    m(0x0194, 0xFEED0000u); m(0x0198, 0xFEED0000u);
    m(0x0200, 256u << 16); m(0x0204, 256u << 16); m(0x0208, 5u | (2u << 5) | (1u << 8)); m(0x020C, 1024u); m(0x022C, 1024u);
    m(0x0210, color); m(0x0214, zeta); m(0x0220, 1u); m(0x0A00, 256u << 16); m(0x0A04, 256u << 16);
    m(0x0A20, f2u(128.0f)); m(0x0A24, f2u(128.0f)); m(0x0A28, f2u(0.5f)); m(0x0A2C, 0);
    m(0x0A30, f2u(128.0f)); m(0x0A34, f2u(-128.0f)); m(0x0A38, f2u(0.5f)); m(0x0A3C, 0);
    m(0x0324, colour ? 0x01010101u : 0u);
    m(0x08C0, 256u << 16); m(0x08C4, 256u << 16);
}
/* What the game sets before a list (the pass key's registers): the program, blend, depth and stencil on / off. */
static u32 s_ls;                            /* 0..2 opaque, 3..5 stencil read / replaced / counted, 6 equal depth, 7 blended, 8 opaque with offset */
static void list_state(u32 v, u32 f, int shadow)
{
    s_ls = v = shadow ? 0 : v;
    m(0x08E4, (FP_LOCAL + f * 0x100u) | 1u);
    m(0x0310, v == 7u); m(0x0314, 0x03020302u); m(0x0318, 0x03030303u);
    m(0x0A6C, v == 6u ? 0x0202u : 0x0203u); m(0x0A74, 1u); m(0x0A70, v == 7u || v == 6u ? 0u : 1u);
    m(0x0328, v >= 3u && v <= 5u);
}
/* What a list writes per material: its texture, stencil operations, polygon offset; k names it for good. */
static void material(wr w, u32 k, int shadow)
{
    const u32 v = s_ls;
    tex(w, 0, 0, TEX_MAIN + (k % 4u) * 0x1000u, 8);
    w(0x032C, 0xFFu); w(0x0330, v == 3u ? 0x0202u : 0x0207u); w(0x0338, 3u);
    w(0x033C, 0x1E00u); w(0x0340, 0x1E00u); w(0x0344, v == 4u ? 0x1E01u : v == 5u ? 0x1E02u : 0x1E00u);
    w(0x0A60, 0u); w(0x0A64, 0u); w(0x0A68, shadow || v == 8u);                      /* polygon offset (fill) */
    w(0x0A78, f2u(1.0f + (float)(k & 1u))); w(0x0A7C, f2u(4.0f));
}
static void direct(u32 v, u32 f, u32 k)        /* a draw outside a list */
{
    list_state(v, f, 0); material(m, k, 0);
    m(0x181C, IDX_MAIN); m(0x1820, 1u | (1u << 4));     /* (a list leaves its own) */
    m(0x1808, 5); m(0x1824, (rnd(12) * 12u) | (11u << 24)); m(0x1808, 0);
}
/* The effects buffer's turn (rsx_post.inc): soft draws go into the layer in some frames, 0..15 of each 32, and straight
 * into the buffer in the others -- with the same registers. The scene's lists after it meet a layer that is still full. */
static u32 (*s_world)[16];
static void effects(u32 fr)
{
    s_nfx++;
    surface(FX_LOCAL, FXZ_LOCAL, 1);
    m(0x0200, 512u << 16); m(0x0204, 288u << 16); m(0x020C, 2048u); m(0x022C, 2048u);
    g_po_test_mode = (fr & 31u) < 16u ? 2 : 0; g_po_test_cls = RSX_FX_SHARP;
    m(0x1D94, 0xF0u);
    m(0x0A00, 512u << 16); m(0x0A04, 288u << 16);
    direct(0, rnd(2), rnd(8));                             /* it writes the depth the layer's is made of */
    const u32 nl = 1u + rnd(4);
    for (u32 l = 0; l < nl; l++) {
        g_po_test_cls = rnd(4) ? RSX_FX_SOFT : RSX_FX_SHARP;
        if (rnd(4) == 0) { direct(7, rnd(4), rnd(8)); continue; }
        list_state(rnd(3) ? 7u : 0u, rnd(4), 0);
        const u32 ng = 1u + rnd(3);
        for (u32 gi = 0; gi < ng; gi++) {
            const u32 k = rnd(8), nd = 1u + rnd(5);
            material(l_reg, k, 0); l_reg(0x08C0, 256u << 16);
            for (u32 d = 0; d < nd; d++) { l_const(256, 4, s_world[rnd(24)]); l_draw(IDX_MAIN + rnd(12) * 24u, 1u | (1u << 4), 12); }
        }
        l_run();
    }
}
/* the characters: meshes as the renderer owns them, and poses (numbers here; the backend above only hashes them) */
#define NMESH 7u
static pcr_mesh s_mesh[NMESH];
static u32 s_pose[10];
static void meshes(void)
{
    for (u32 i = 0; i < NMESH; i++) {
        const u32 nv = 8u + rnd(5) * 4u, ni = 12u + rnd(4) * 12u;
        float* v = (float*)calloc(nv * 16u, 4); u8* x = (u8*)calloc(ni, 2);
        for (u32 k = 0; k < nv * 16u; k++) v[k] = ((float)rnd(1000) / 100.0f - 5.0f) * (REAL ? 0.05f : 1.0f);
        for (u32 k = 0; REAL && k < nv; k++) {   /* two of the character's bones: palette places 0 and 1, bones 3 i and 3 i + 1 */
            const u32 bones[4] = { 0x00000100u, 127u + rnd(128) | rnd(100) << 8, (i * 3u) | (i * 3u + 1u) << 16, 0u };
            v[k * 16u + 3u] = 1.0f; memcpy(v + k * 16u + 12u, bones, 16);
        }
        for (u32 k = 0; k < ni; k++) x[k * 2u + 1u] = (u8)(k < nv ? k : rnd(nv));
        s_mesh[i] = (pcr_mesh){ PCR_MESH_MAGIC, nv, ni, 100u + i, v, x, 1000u + i, 2000u + i, 1u << 30, 0 };
    }
    for (u32 i = 0; i < 10u; i++) s_pose[i] = 4096u + i * 300u;
}
static u32 s_tint[4], s_posr[10][2];                    /* s_posr: on the GPU, where the pose and the one before it are */
/* one piece: mesh i of character c (its pose or, odd characters, a palette of its own) */
static void l_piece(u32 i, u32 c)
{
    const pcr_mesh* me = &s_mesh[i];
    const u64 a = (u64)(uintptr_t)me;
    const u32 key = 0x80000000u | (15u << 4) | (15u << 8);
    s_rh = 0;
    if (c & 1u) {
        s_w[s_n++] = (u32)PCR_OP_MESH << 24 | (4u + 24u); s_w[s_n++] = (u32)a; s_w[s_n++] = (u32)(a >> 32); s_w[s_n++] = key; s_w[s_n++] = 2u;
        for (u32 k = 0; k < 24u; k++)
            s_w[s_n++] = f2u(!REAL ? (float)(s_pose[c] * 31u + k * 7u) * 0.001f : (k % 4u == (k / 4u) % 3u ? 1.0f : 0.0f) + (float)((s_pose[c] * 31u + k * 7u) % 97u) * 0.002f);
    } else {
        pcr_pose p; memset(&p, 0, sizeof p);
        p.mesh_lo = (u32)a; p.mesh_hi = (u32)(a >> 32); p.key = key; p.npal = 2u; p.cur = s_pose[c]; p.prev = s_pose[c] + 3u; p.w = 0.5f;
#if REAL
        p.cur = s_posr[c][0]; p.prev = s_posr[c][1];
#endif
        p.org[0] = REAL ? 0.01f * (float)c : (float)c; p.bones = 40u; p.lcur = p.lprev = 0; p.lw = (float)s_n;   /* (lw: must not tell two draws of one pose apart) */
        s_w[s_n++] = (u32)PCR_OP_POSE << 24 | PCR_POSE_WORDS; memcpy(s_w + s_n, &p, sizeof p); s_n += PCR_POSE_WORDS;
    }
    l_draw(IDX_MAIN, 1u | (1u << 4), me->nidx);
}
static u32 lits[2][4];
static void literals(u32 k) { for (u32 i = 0; i < 8; i++) lits[i / 4][i % 4] = f2u((float)(k * 8u + i) * (REAL ? 0.004f : 0.25f)); }
/* word i of an object's rows. On the GPU: c[256] its place, c[257] its colour, c[258] its texture coordinates' offset */
static u32 wval(u32 i)
{
    if (!REAL) return f2u((float)rnd(4000) / 500.0f - 4.0f);
    const float r = (float)rnd(4000) / 4000.0f;
    return f2u(i < 2u ? r * 1.6f - 0.9f : i == 2u ? r * 0.8f : i == 3u ? 0.0f : i < 8u ? 0.2f + r * 0.8f : r);
}

static void run(u32 frames)
{
#if REAL
    real_init();
#else
    rsx_draw_engine_set_backend(&g_soft);
    if (rsx_draw_engine_init(1280, 720) != 0) { printf("[FAIL] engine init\n"); exit(2); }
#endif
    u8 vp[7 * 16];
    rsx_test_vp_mov_out(vp, 0, RSX_TEST_VP_SWZ_IDENT, 0, 0);
    rsx_test_vp_mov_out(vp + 16, 3, RSX_TEST_VP_SWZ_IDENT, 7, 0);
    vp_const_out(vp + 32, 256, 1, 0); vp_const_out(vp + 48, 257, 2, 0); vp_const_out(vp + 64, 259, 8, 0);
    vp_const_out(vp + 80, 258, 9, 0); vp_const_out(vp + 96, 467, 10, 1);
#if REAL   /* place = v0 + c[256]; colour = (v3 + c[467]) * c[257]; texture coordinates = v3 + c[258] */
    vp_op(vp, 3u, 0u, 256u, 2u, 1u, 3u, 0u, 0); vp_op(vp + 16, 3u, 3u, 467u, 2u, 1u, 3u, ~0u, 0);
    vp_op(vp + 32, 2u, 0u, 257u, 1u, 3u, 1u, 1u, 0); vp_op(vp + 48, 3u, 3u, 258u, 2u, 1u, 3u, 7u, 1);
    upload_vp(0, vp, 4); m(0x1EA0, 0);
#else
    upload_vp(0, vp, 7); m(0x1EA0, 0);
#endif
    for (u32 i = 0; i < 5; i++) {
        u8* p = vm_base + GUEST_LOCAL_EA + FP_LOCAL + i * 0x100u;
        if (!i) rsx_test_fp_mov_r0_col0(p, RSX_TEST_FP_SWZ_IDENT); else if (i < 4) rsx_test_fp_tex_r0_tc0(p, 0); else rsx_test_fp_mov_r0_col0(p, RSX_TEST_FP_SWZ(2, 1, 0, 3));
    }
    for (u32 i = 0; i < NVERT; i++) for (u32 c = 0; c < 4; c++) {
        put_be32(vm_base + VTX_MAIN + i * 16u + c * 4u, f2u((float)((i * 7u + c * 3u) % 17u) / 8.0f - 1.0f));
        put_be32(vm_base + VTX_MAIN + NVERT * 16u + i * 16u + c * 4u, f2u((float)((i + c) % 5u) / 4.0f));
    }
    for (u32 i = 0; REAL && i < NVERT; i++) {               /* 24 squares, a little apart in place, depth and size */
        const u32 q = i / 4u; const float s = 0.08f + 0.02f * (float)(q % 5u);
        const float v[4] = { s * (float)(i & 1u) + 0.01f * (float)(q % 7u), s * (float)(i >> 1 & 1u) - 0.01f * (float)(q % 3u), 0.01f * (float)(q % 11u), 1.0f };
        for (u32 c = 0; c < 4; c++) put_be32(vm_base + VTX_MAIN + i * 16u + c * 4u, f2u(v[c]));
    }
    static const u8 quad2[12] = { 0, 1, 2, 2, 1, 3, 4, 5, 6, 6, 5, 7 };
    for (u32 i = 0; i < 144u; i++) { const u32 v = (i / 12u) * 8u + quad2[i % 12u]; vm_base[IDX_MAIN + i * 2u] = (u8)(v >> 8); vm_base[IDX_MAIN + i * 2u + 1u] = (u8)v; }
    for (u32 i = 0; i < 0x4000u; i++) vm_base[TEX_MAIN + i] = (u8)(i * 13u + (i >> 12));
    m(0x1740, 2u | (4u << 4) | (16u << 8)); m(0x1740 + 12u, 2u | (4u << 4) | (16u << 8));
    m(0x1680, 0x80000000u | VTX_MAIN); m(0x1680 + 12u, 0x80000000u | (VTX_MAIN + NVERT * 16u));
    m(0x181C, IDX_MAIN); m(0x1820, 1u | (1u << 4));
    m(0x1D78, 1u);
    meshes(); for (u32 i = 0; i < 4; i++) s_tint[i] = f2u(0.25f * (float)(i + 1u));
    static u32 world[24][16];                              /* the objects' rows: a few, used again and again */
    for (u32 o = 0; o < 24; o++) for (u32 i = 0; i < 16; i++) world[o][i] = wval(i);
    s_world = world;

    for (u32 fr = 0; fr < frames; fr++) {
        for (u32 o = 0; o < 24; o++) if (rnd(3) == 0) { const u32 i = rnd(16); world[o][i] = wval(i); }
        /* (vertex bytes only between frames: how soon a write inside one shows differs between the engine's own caches) */
        if (rnd(60) == 0) { const u32 v = rnd(NVERT); put_be32(vm_base + VTX_MAIN + v * 16u, f2u((float)rnd(100) / 50.0f - 1.0f)); if (s_trace) fprintf(s_out, "W vertex %u\n", v); }
        for (u32 c = 0; c < 10; c++) if (rnd(2)) s_pose[c] += 300u + rnd(4);     /* they move */
#if REAL
        real_poses(fr);
#endif
        const u32 npass = 1u + rnd(4);
        for (u32 pass = 0; pass < npass; pass++) {
            if (pass && rnd(2)) effects(fr);
            const int shadow = pass == 0 && (fr & 1u), b = pass == 1;
            surface(b ? RT_B_LOCAL : RT_A_LOCAL, shadow ? ZSH_LOCAL : ZETA_LOCAL, !shadow);
            if (pass == 0 || rnd(4) == 0) m(0x1D94, shadow ? 0x03u : 0xF3u);
            const u32 nl = 1u + rnd(6);
            for (u32 l = 0; l < nl; l++) {
                const u32 e = rnd(40);                     /* between two lists */
                if (e == 0) vm_base[TEX_MAIN + rnd(4) * 0x1000u + rnd(256)] ^= 0x5A;
                else if (e == 1) rsx_test_fp_mov_r0_col0(vm_base + GUEST_LOCAL_EA + FP_LOCAL, rnd(2) ? RSX_TEST_FP_SWZ_IDENT : RSX_TEST_FP_SWZ(1, 2, 0, 3));
                else if (e == 2) m(0x1D94, 0x01u);
                else if (e <= 4) {                         /* an engine draw, sometimes reading a target or the depth */
                    list_state(rnd(9), rnd(5), shadow); material(m, rnd(8), shadow); literals(3);
                    if (e == 4) {
                        const u32 w = rnd(3);
                        m(0x08E4, (FP_LOCAL + 0x100u) | 1u); tex(m, 0, 1, w == 0 ? RT_B_LOCAL : w == 1 ? ZETA_LOCAL : FX_LOCAL, 256);
                        if (w == 2) { m(0x1A18, 512u << 16 | 288u); m(0x1840, 2048u); }
                    }
                    m(0x1EFC, 256); const u32 o = rnd(24); for (u32 i = 0; i < 16; i++) m(0x1F00 + i * 4u, world[o][i]);
                    m(0x181C, IDX_MAIN); m(0x1820, 1u | (1u << 4));     /* (a list leaves its own) */
                    m(0x1808, 5); m(0x1824, (rnd(12) * 12u) | (11u << 24)); m(0x1808, 0);
                }
                list_state(rnd(10) < 6 ? rnd(3) : rnd(9), rnd(4) ? rnd(2) : rnd(5), shadow);
                const u32 ng = 1u + rnd(5);
                const int lamps = rnd(7) == 0;
                const int plain = lamps || rnd(3) != 0;             /* no characters: a list its worker compiles (PS3_PC_DRAWS_LISTS) */
                for (u32 gi = 0; gi < ng; gi++) {
                    const u32 k = rnd(8);
                    material(l_reg, k, shadow); literals(k);
                    if (rnd(6) == 0) l_reg(0x08E4, (FP_LOCAL + rnd(5) * 0x100u) | 1u);
                    if (rnd(12) == 0) l_reg(0x0334, rnd(4));
                    if (rnd(16) == 0) { l_reg(0x08C0, ((64u + rnd(192)) << 16) | rnd(64)); } else l_reg(0x08C0, 256u << 16);
                    l_const(466, 2, &lits[0][0]);
                    if (!plain && rnd(2) == 0) {           /* characters: each with some of its pieces */
                        const int bare = rnd(3) != 0;      /* no array beside the skinned ones: the tint is a register's */
                        const u32 q = rnd(30) == 0 ? 1u : 0u, np = 1u + rnd(8);
                        if (bare) { l_reg(0x1740 + 12u, 2u); for (u32 i = 0; i < 4; i++) l_reg(0x1C00 + 0x30u + i * 4u, q ? f2u(0.7f) : s_tint[i]); }
                        for (u32 d = 0; d < np; d++) { l_const(256, 4, world[rnd(3)]); l_piece(rnd(NMESH), rnd(10)); }
                        if (bare) l_reg(0x1740 + 12u, 2u | (4u << 4) | (16u << 8));
                    }
                    const u32 nd = 1u + rnd(9);
                    const int cur = plain && rnd(4) == 0, moved = rnd(8) == 0;   /* the colour is a register's; vertices from 8 on */
                    if (cur) l_reg(0x1740 + 12u, 2u);
                    if (moved) l_reg(0x1680, 0x80000000u | (VTX_MAIN + 128u));
                    for (u32 d = 0; d < nd; d++) {
                        if (cur && (d == 0 || rnd(3) == 0)) { const u32 q = rnd(3); for (u32 i = 0; i < 4; i++) l_reg(0x1C00 + 0x30u + i * 4u, s_tint[(i + q) & 3u]); }
                        if (rnd(24) == 0) { literals(k + 1u); l_const(466, 2, &lits[0][0]); }
                        l_const(256, 4, world[rnd(24)]);
                        if (lamps) {                       /* job 204's light volumes: each with its own depth bounds, drawn side and stencil test */
                            const int in = rnd(3) == 0;
                            l_reg(0x0380, 1u); l_reg(0x0384, f2u((float)rnd(900) * 0.001f)); l_reg(0x0388, f2u(0.9f + (float)rnd(99) * 0.001f));
                            l_reg(0x1830, in ? 0x405u : 0x404u);
                        }
                        l_draw(IDX_MAIN + (rnd(4) ? rnd(3) : rnd(12)) * 24u, 1u | (1u << 4), 12);
                        if (lamps) { l_reg(0x1830, 0x405u); l_reg(0x0380, 0u); }
                    }
                    if (cur) l_reg(0x1740 + 12u, 2u | (4u << 4) | (16u << 8));
                    if (moved) l_reg(0x1680, 0x80000000u | VTX_MAIN);
                }
                if (rnd(4) == 0) { l_const(256, 2, world[rnd(24)]); l_reg(0x1C30, s_tint[rnd(4)]); l_reg(0x0334, rnd(3)); }   /* after its last draw */
                l_run();
            }
        }
        rsx_draw_engine_present();
#if REAL
        real_frame(fr);
#endif
    }
    rsx_pcd_sync(PCD_WHY_PRESENT);
    rsx_pcr_native_report(600);
#if REAL
    real_done();
    return;
#else
    for (u32 h = 1; h < s_next; h++) if (s_obj[h] && (s_obj[h]->kind == 2 || s_obj[h]->kind == 3)) fprintf(s_out, "end %u %016llX\n", s_obj[h]->kind, (unsigned long long)content(h));
    printf("draws %llu, batches %llu, instances %llu, characters' pieces %llu, of them in batches %llu\n", (unsigned long long)s_ndraw, (unsigned long long)s_nbatch,
           (unsigned long long)s_ninst, (unsigned long long)s_nsk, (unsigned long long)s_nskb);
    printf("effects %llu, layer put down %llu, its depth made %llu\n", (unsigned long long)s_nfx, (unsigned long long)s_npost[RSX_BE_POST_LAYER_UP], (unsigned long long)s_npost[RSX_BE_POST_ZDOWN]);
    rsx_draw_engine_shutdown();
#endif
}
#if !REAL
int main(int argc, char** argv)
{
    if (argc < 2) { printf("usage: test_pc_draws_engine <log> [seed] [frames]\n"); return 2; }
    if (argc > 2) s_rng = (u32)strtoul(argv[2], NULL, 0) * 2654435761u + 77u;
    s_out = fopen(argv[1], "wb"); { const char* e = getenv("PCD_TRACE"); s_trace = e && *e == '1'; }
    s_obj = (obj**)calloc(NOBJ, sizeof *s_obj); s_rs = (rsx_be_render_state*)calloc(NOBJ, sizeof *s_rs);
    vm_base = (u8*)VirtualAlloc(NULL, GUEST_BYTES, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!vm_base || !s_out || !s_obj || !s_rs) { printf("[FAIL] memory\n"); return 2; }
    ppu_vm_size = GUEST_BYTES;
    g_rsx_dbounds_native = 1;
    g_pcd_hold = 1;                                        /* a batch outlives its list, as on the draw thread */
    run(argc > 3 ? (u32)atoi(argv[3]) : 600u);
    fclose(s_out);
    return 0;
}
#endif
