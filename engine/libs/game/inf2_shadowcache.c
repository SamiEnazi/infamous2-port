/*
 * inf2_shadowcache.c -- (native/shadow, 2026-12-10) the far sun-shadow cascade kept in VRAM and reused
 * (PS3_PC_SHADOW_CACHE). Title knowledge for the v1.04 EBOOT (PPU-41a7d047...).
 *
 * The PS3 design it replaces: the game renders its three sun-shadow cascades from scratch every frame, one after the
 * other into ONE 1024x1024 zeta (0x0F2F0000), each read by its full-screen sun-visibility pass right after it is
 * drawn (the PS3 had no memory to keep three). The far cascade alone is 4,000-7,000 tiny caster draws a frame
 * (critical-jobs/RESULTS.md H5: p2 4,000-5,800 of the 204 draws; draw-path-2026-12-09.md), each paid on main (cull
 * kicks, render-pass wait), on the job pool (210 culls, 204 lists), on the draw thread and on the GPU.
 *
 * The PC design: the far cascade's map stays in VRAM with the light matrix it was drawn with, and is redrawn only
 * every PS3_PC_SHADOW_CACHE frames, or at once when its light frustum moved more than a few texels (camera cut,
 * fast turn, sun change), or when the cache is not known good. On a frame that reuses it:
 *   - the cascade's light camera keeps last render's state (0x2F4A8C's outputs on the view are put back: the bytes
 *     that call changes, learned at run time, inside the light camera block +0x100..+0x280 and the shadow
 *     matrix / split block +0x8A00..+0x8B00 only), so the receivers (the sun-visibility pass, the forward materials) use the matrix the map was
 *     drawn with: no swimming;
 *   - its cull kicks see an empty cell list (0x2ED354 with the world's cell head at 0): no 210 / 208 jobs, every 204
 *     list empty (skipped by PS3_CRIT_E204), no caster draw reaches the draw thread or the GPU;
 *   - the pass itself still runs (surface, clear, the empty 204 chunks, the sun-visibility pass), so the game's pass
 *     list, registry and job managers see a normal frame;
 *   - one empty 204 chunk word of the pass (a NOP placeholder 0xCDE2C left at 0) becomes a marker the FIFO walker
 *     hands to the draw engine in stream order: 0x00001FF0 = "keep the reads of this map" (a drawn frame: the next
 *     snapshot of the zeta, which the sun-visibility pass makes, is pinned), 0x00001FF4 = "serve this map from the
 *     cache" (a reused frame: every read of the zeta until its next clear or depth write gets the pinned copy).
 *     As a PS3 command word both are count-0 method headers (no-ops). Engine side: rsx_draw_engine.c [shcache].
 *     A reused frame still draws a few casters into the pass now and then (seen: 1-2 draws every ~120 frames):
 *     the engine copies the kept map back into the depth target before such a draw (backend depth_restore), so
 *     the draw lands on it and the reads after it see kept map + those casters.
 *   - the 204 job weights of the next drawn frame (0xCD6BC sizes each material's jobs by its last-frame draws)
 *     get the last drawn frame's per-material draw counts back, so a drawn frame is split across the pool as before.
 * Memory: one extra R32F map of the shadow-map size (PS3RECOMP_SHADOW_RES, itself from the machine) held pinned.
 *
 * Hooks (cheats/hooks.txt): 0x2F4A8C the cascade view setup (from 0x2F4E20: r3 view, +0x284 cascade index),
 * 0x2ED354 the cull kicks (r3 = world light manager: [r3] = cell list head, r4 view), 0xCDE2C flush_render_passes.
 * Off while the render thread overlap (PS3_PC_RTHREAD=2) or another module holds the 0xCDE2C slot.
 *
 * Switches:
 *   PS3_PC_SHADOW_CACHE=<n>       redraw the far cascade every n-th frame at most (0 or 1 = off, every frame)
 *   PS3_PC_SHADOW_CACHE_TEXELS=<t> redraw at once when the map's matrix moved more than t texels of a 1024 map at
 *                                  the points checked (Cole and 4 points 300 m round him)
 *   PS3_PC_SHADOW_CACHE_CASCADE=<i> the cascade index to cache (default: the highest = the far one)
 *   PS3_PC_SHADOW_CACHE_LOG=<0|1|2> [shcache] line every 10 s (1, default) / + ordering + learned ranges (2)
 *   PS3_PC_SHADOW_CACHE_FAULTS=<n> reuse rests after n frames without their map (default 5; a good minute
 *                                  takes one off)
 */
#include "../../runtime/ppu/ppu_context.h"
#include "../../include/ps3emu/ppu_hooks.h"
#include "pc_shadow_sched.h"            /* psh_moved_texels: the rule both caches share */

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef uint32_t u32;
typedef uint64_t u64;
typedef uint8_t u8;

extern uint8_t* vm_base;
extern unsigned char g_ppu_st_pmap[1u << 20];
void ppu_store_pm_recheck(uint32_t ea, uint32_t n);
void ppu_lean_st32(uint32_t ea, uint32_t v);
int inf2_rthread_overlap(void);

/* engine side (rsx_draw_engine.c [shcache]): what the draw engine did with the markers */
extern volatile u32 g_shc_saves, g_shc_pins, g_shc_save_miss, g_shc_restores, g_shc_restore_hits, g_shc_restore_miss,
    g_shc_broken;

typedef uint32_t __attribute__((aligned(1))) sc_u32u;
static inline u32 R32(u32 ea) { return __builtin_bswap32(*(volatile const sc_u32u*)(vm_base + ea)); }
static inline float RF(u32 ea) { const u32 v = R32(ea); float f; memcpy(&f, &v, 4); return f; }
static inline int gptr(u32 a) { return a >= 0x10000u && a < 0xC0000000u; }
static inline int pm_fast(u32 ea) { return __atomic_load_n(&g_ppu_st_pmap[ea >> 12], __ATOMIC_RELAXED) == 1u; }
static inline void W32(u32 ea, u32 v)   /* a guest store as the lean lift makes it (inf2_gfx.c) */
{
    if (__builtin_expect(pm_fast(ea), 1)) {
        *(volatile sc_u32u*)(vm_base + ea) = __builtin_bswap32(v);
        __atomic_signal_fence(__ATOMIC_SEQ_CST);
        if (__builtin_expect(!pm_fast(ea), 0)) ppu_store_pm_recheck(ea, 4);
        return;
    }
    ppu_lean_st32(ea, v);
}

#define VIEW_CLASS   0x009449D0u   /* the sun-shadow cascade views' vtable (job210.c) */
#define VIEW_SPAN    0x8B00u       /* bytes of the view object watched (0x2F2294 writes up to +0x8AB0) */
#define F_2F4E20_LO  0x002F4E20u
#define F_2F4E20_HI  0x002F5530u
#define MARK_SAVE    0x00001FF0u
#define MARK_RESTORE 0x00001FF4u
#define MAX_ENT      1024u
#define MAX_MAT      512u

/* put back only inside the light camera's matrix block (+0x100..+0x280: the run's learned set is +0x130..+0x260,
 * set_camera_transform 0x480158's +0x130 / +0x180 / +0x1C0 and the frustum after them) and the shadow matrix / split
 * block (+0x8A00..+0x8B00: 0x2F3860's +0x8A50, the splits +0x8A90 / +0x8AA0); never the pointers and links
 * (+0x280..+0x310), the registry and its 204 entries, the draw context / cull planes (+0x800..), the job manager,
 * frame id and cull records (+0x8800..), nor the one-byte flag at +0x4788 the call also changes */
static const u32 s_keep[][2] = { { 0x100u, 0x280u }, { 0x8A00u, 0x8B00u } };

#ifndef SHC_NOW
#  define SHC_NOW() ((int64_t)time(NULL))
#endif
static struct {
    int on, period, log, want_idx;
    float texels;
    u32 far_view, last_idx, cycle, far_seen_cycle;
    int max_idx;
    u8 pre[VIEW_SPAN], saved[VIEW_SPAN];
    u8 mask[VIEW_SPAN];          /* 1 = this byte is 0x2F4A8C's output (learned) */
    u8 lpre[0x800], lmask[0x800]; u32 light;   /* LOG >= 2: what the call changes in the sun light object (r4) */
    u32 calls;                   /* far-view calls seen (learning starts after 30) */
    int cache_ok, age, decision; /* decision of this frame: 0 none, 1 drawn, 2 reused */
    int backoff, faults, max_faults;
    int counted; u32 good;       /* this wait has its fault; frames since the last one */
    int resting, rests; int64_t rest_from;   /* seconds of the rest it is in (0 = none), rests so far, when it began */
    u32 seen_rs, seen_rm, seen_br, seen_sm;
    u32 mat_draws[MAX_MAT]; u32 mat_ids[MAX_MAT]; u32 nmat;   /* last drawn frame: draws per material (+0x34) */
    u32 pa[MAX_ENT]; u32 npa;
    /* counters (since the last line) */
    u64 frames, drawn, reused, f_age, f_move, f_nocache, f_backoff, mk_save, mk_rest, mk_none, wb;
    float mv_max, mv_sum; u64 mv_n;
    u64 cdraws[4], cframes[4];   /* LOG >= 2: 204 draws per cascade index */
    time_t t_last;
} S;

static int excluded(u32 o)
{
    for (unsigned i = 0; i < sizeof s_keep / sizeof s_keep[0]; i++) if (o >= s_keep[i][0] && o < s_keep[i][1]) return 0;
    return 1;
}

/* Cole's position (cheats.cpp kPlayerChar 0x00A6E9E4, +0x1560), game units (cm) */
static int cole_pos(float p[3])
{
    const u32 c = R32(0x00A6E9E4u);
    if (!gptr(c)) return 0;
    for (int k = 0; k < 3; k++) p[k] = RF(c + 0x1560u + 4u * (u32)k);
    return p[0] == p[0] && p[1] == p[1] && p[2] == p[2];
}
/* how far the far cascade's map matrix (the composed shadow matrix 0x2F3860 writes at +0x8A50) moves points round
 * Cole between the drawn state and now, in texels of a 1024 map (the cut / fast-turn guard; the value is logged so its
 * unit can be checked) */
static float moved_texels(const u8* a, const u8* b)
{
    float p[3];
    if (!cole_pos(p)) p[0] = p[1] = p[2] = 0.f;
    return psh_moved_texels(a + 0x8A50u, b + 0x8A50u, p);
}

static void line(int final)
{
    const u32 rs = g_shc_restores, rh = g_shc_restore_hits, rm = g_shc_restore_miss, br = g_shc_broken;
    fprintf(stderr, "[shcache] %s%llu frames: far cascade drawn %llu, reused %llu (drawn because: age %llu, moved %llu,"
            " no cache %llu, backoff %llu) | markers keep %llu, serve %llu, no empty chunk %llu | weights back %llu |"
            " moved texels mean %.1f max %.1f | engine: kept %u pinned %u lost %u, served %u (reads %u, misses %u),"
            " broken %u\n", final ? "run " : "", (unsigned long long)S.frames, (unsigned long long)S.drawn,
            (unsigned long long)S.reused, (unsigned long long)S.f_age, (unsigned long long)S.f_move,
            (unsigned long long)S.f_nocache, (unsigned long long)S.f_backoff, (unsigned long long)S.mk_save,
            (unsigned long long)S.mk_rest, (unsigned long long)S.mk_none, (unsigned long long)S.wb,
            S.mv_n ? S.mv_sum / (float)S.mv_n : 0.f, S.mv_max, g_shc_saves, g_shc_pins, g_shc_save_miss, rs, rh, rm, br);
    S.frames = S.drawn = S.reused = S.f_age = S.f_move = S.f_nocache = S.f_backoff = 0;
    S.mk_save = S.mk_rest = S.mk_none = S.wb = 0;
    S.mv_max = S.mv_sum = 0.f; S.mv_n = 0;
    if (S.log >= 2) {
        fprintf(stderr, "[shcache] 204 draws a frame by cascade index:");
        for (int i = 0; i < 4; i++) if (S.cframes[i]) fprintf(stderr, " %d: %.0f", i, (double)S.cdraws[i] / (double)S.cframes[i]);
        fputc(10, stderr);
        memset(S.cdraws, 0, sizeof S.cdraws); memset(S.cframes, 0, sizeof S.cframes);
    }
}

static void log_learned(void)
{
    char buf[1024]; int o = 0; u32 n = 0;
    for (u32 i = 0; i < VIEW_SPAN && o < 960; ) {
        if (!S.mask[i]) { i++; continue; }
        u32 j = i; while (j < VIEW_SPAN && S.mask[j]) j++;
        o += snprintf(buf + o, sizeof buf - (size_t)o, " +%X..%X", i, j);
        n += j - i; i = j;
    }
    fprintf(stderr, "[shcache] learned: 0x2F4A8C changes %u bytes of the far cascade view %08X:%s\n", n, S.far_view, buf);
}

/* the renderer's answers since the last decision: a lost pin, a read it could not serve or a draw into a served map
 * stops reuse for 2 s. A fault is only what cost a picture its map: a served frame that missed or was drawn into, once for
 * each such wait, and 3600 good frames take one off; the 5th stops reuse for 30 s, and
 * from there one more is enough for the next rest, twice as long each time, up to 8 minutes (a fault costs one picture). A pass that was kept while nobody
 * read it (a death, a load: 159 in a row) costs the wait and no more */
static void check_engine(void)
{
    const u32 sm = g_shc_save_miss, rm = g_shc_restore_miss, br = g_shc_broken;
    if (S.backoff <= 0) S.counted = 0;
    if (sm != S.seen_sm || rm != S.seen_rm || br != S.seen_br) {
        const int fault = rm != S.seen_rm || br != S.seen_br;
        S.seen_sm = sm; S.seen_rm = rm; S.seen_br = br;
        S.cache_ok = 0; S.backoff = 120;
        if (!fault || S.counted) return;
        S.counted = 1; S.good = 0;
        if (++S.faults == S.max_faults) {
            S.resting = 30 << (S.rests < 4 ? S.rests : 4); S.rests++; S.rest_from = SHC_NOW();
            fprintf(stderr, "[shcache] the draw engine lost the far cascade's map too often: no reuse for %d s\n", S.resting);
        }
    } else if (S.faults >= S.max_faults) {
        if (S.max_faults > 0 && (uint64_t)(SHC_NOW() - S.rest_from) >= (uint64_t)S.resting) { S.faults = S.max_faults - 1; S.resting = 0; S.good = 0; S.cache_ok = 0; }
    } else if (++S.good >= 3600u) { S.good = 0; if (S.faults > 0) S.faults--; else S.rests = 0; }
}

/* 0x2F4A8C (r3 view, r4 the sun light, r5 camera): the cascade view's light camera for this frame; 1 = submit it */
static void h_2F4A8C(ppu_context* c, ppu_hook_body b)
{
    const u32 lr = (u32)c->lr, view = (u32)c->gpr[3];
    if (c->thread_id != 1 || lr < F_2F4E20_LO || lr >= F_2F4E20_HI || !gptr(view) || R32(view) != VIEW_CLASS) {
        ppu_hook_call(c, b);
        return;
    }
    const u32 idx = R32(view + 0x284u);
    if (idx <= S.last_idx) S.cycle++;
    S.last_idx = idx;
    if ((int)idx > S.max_idx) S.max_idx = (int)idx;
    const int far = S.want_idx >= 0 ? (int)idx == S.want_idx : (int)idx == S.max_idx;
    if (!far) {
        if (S.far_view && S.cycle - S.far_seen_cycle > 30u) { S.max_idx = (int)idx; S.far_view = 0; }   /* fewer cascades now */
        ppu_hook_call(c, b);
        return;
    }
    if (view != S.far_view) {   /* a new far view: learn again */
        S.far_view = view; S.calls = 0; memset(S.mask, 0, sizeof S.mask); S.cache_ok = 0;
    }
    S.far_seen_cycle = S.cycle;
    if (S.decision) { S.cache_ok = 0; S.decision = 0; }   /* the last decision never reached 0xCDE2C: start over */
    memcpy(S.pre, vm_base + view, VIEW_SPAN);
    S.light = (u32)c->gpr[4];
    const int ldiff = S.log >= 2 && gptr(S.light);
    if (ldiff) memcpy(S.lpre, vm_base + S.light, sizeof S.lpre);
    ppu_hook_call(c, b);
    const int submit = (u32)c->gpr[3] & 0xFFu;
    const u8* now = vm_base + view;
    S.calls++;
    if (S.calls > 30u) {   /* learn what the call writes (an unchanged byte is never put back) */
        for (u32 i = 0; i < VIEW_SPAN; i += 8u) {
            u64 a, z; memcpy(&a, S.pre + i, 8); memcpy(&z, now + i, 8);
            if (a == z) continue;
            for (u32 k = 0; k < 8u; k++) if (S.pre[i + k] != now[i + k] && !excluded(i + k)) S.mask[i + k] = 1;
        }
        if (ldiff) for (u32 i = 0; i < sizeof S.lpre; i++) if (S.lpre[i] != vm_base[S.light + i]) S.lmask[i] = 1;
        if (S.log >= 2 && (S.calls == 300u || S.calls == 3000u)) {
            log_learned();
            char lb[512]; int o = 0;
            for (u32 i = 0; i < sizeof S.lmask && o < 480; ) {
                if (!S.lmask[i]) { i++; continue; }
                u32 j = i; while (j < sizeof S.lmask && S.lmask[j]) j++;
                o += snprintf(lb + o, sizeof lb - (size_t)o, " +%X..%X", i, j); i = j;
            }
            fprintf(stderr, "[shcache] learned: the call changes in the light object %08X:%s%c", S.light, o ? lb : " nothing", 10);
        }
    }
    S.frames++;
    if (!submit || S.calls <= 60u) { S.cache_ok = 0; S.decision = 0; return; }
    check_engine();
    if (S.backoff > 0) S.backoff--;
    float mv = S.cache_ok ? moved_texels(now, S.saved) : 0.f;
    if (S.cache_ok) { S.mv_sum += mv; S.mv_n++; if (mv > S.mv_max) S.mv_max = mv; }
    int reuse = S.on && S.faults < S.max_faults;
    if (reuse && S.backoff > 0) { reuse = 0; S.f_backoff++; }
    else if (reuse && !S.cache_ok) { reuse = 0; S.f_nocache++; }
    else if (reuse && S.age + 1 >= S.period) { reuse = 0; S.f_age++; }
    else if (reuse && mv > S.texels) { reuse = 0; S.f_move++; }
    if (reuse) {   /* the drawn frame's light camera back */
        for (u32 i = 0; i < VIEW_SPAN; i += 4u) {
            u32 m = 0, sv, cv;
            for (u32 k = 0; k < 4u; k++) if (S.mask[i + k]) m |= 0xFFu << (8u * (3u - k));
            if (!m) continue;
            memcpy(&sv, S.saved + i, 4); memcpy(&cv, now + i, 4);
            sv = __builtin_bswap32(sv); cv = __builtin_bswap32(cv);
            const u32 v = (cv & ~m) | (sv & m);
            if (v != cv) W32(view + i, v);
        }
        S.age++; S.decision = 2; S.reused++;
    } else {
        memcpy(S.saved, now, VIEW_SPAN);
        S.age = 0; S.decision = 1; S.drawn++;
    }
    if (S.log > 0) {
        const time_t t = time(NULL);
        if (!S.t_last) S.t_last = t;
        if (t - S.t_last >= 10) { S.t_last = t; line(0); }
    }
}

/* 0x2ED354 (r3 world light manager: [r3] = the cell list head; r4 view): a reused far cascade kicks no cull job */
static void h_2ED354(ppu_context* c, ppu_hook_body b)
{
    const u32 a1 = (u32)c->gpr[3], view = (u32)c->gpr[4];
    if (S.decision != 2 || view != S.far_view || c->thread_id != 1 || !gptr(a1)) { ppu_hook_call(c, b); return; }
    const u32 head = R32(a1);
    W32(a1, 0u);
    ppu_hook_call(c, b);
    W32(a1, head);
}

/* (pc_walk.c) this view is the far cascade and its kept map serves it this frame: nothing is culled for it */
int inf2_shadowcache_reused(u32 view) { return S.decision == 2 && view == S.far_view; }

/* 0xCDE2C flush_render_passes: patches the passes' 204 chunk words, unlinks the passes. Before: the far pass's
 * placeholder words; after: one still-0 word (an empty chunk) becomes the marker; the job weights */
static void h_CDE2C(ppu_context* c, ppu_hook_body b)
{
    const int dec = S.decision;
    const u32 view = S.far_view;
    S.npa = 0;
    u32 base = 0, n = 0;
    if (dec && c->thread_id == 1 && gptr(view)) {
        const u32 g = R32(0x009A1B24u) + 0x10000u;
        u32 pass = gptr(g) ? R32(g - 15312u) : 0;
        int found = 0;
        for (int guard = 0; gptr(pass) && guard < 16; guard++) { if (pass == view) { found = 1; break; } pass = R32(pass + 0x304u); }
        if (found) {
            base = R32(view + 0x780u); n = R32(view + 0x784u);
            if (!gptr(base) || n > MAX_ENT) n = 0;
            for (u32 i = 0; i < n; i++) S.pa[S.npa++] = R32(base + 64u * i + 0x38u);
        }
    }
    u32 cv[8], ncv = 0;
    if (S.log >= 2 && c->thread_id == 1) {
        const u32 g = R32(0x009A1B24u) + 0x10000u;
        u32 pass = gptr(g) ? R32(g - 15312u) : 0;
        for (int guard = 0; gptr(pass) && guard < 16 && ncv < 8u; guard++) { if (R32(pass) == VIEW_CLASS) cv[ncv++] = pass; pass = R32(pass + 0x304u); }
    }
    ppu_hook_call(c, b);
    for (u32 v = 0; v < ncv; v++) {
        const u32 bb = R32(cv[v] + 0x780u), nn = R32(cv[v] + 0x784u), ix = R32(cv[v] + 0x284u) & 3u;
        if (!gptr(bb) || nn > MAX_ENT) continue;
        u64 d = 0; for (u32 i = 0; i < nn; i++) d += R32(bb + 64u * i + 0x18u);
        S.cdraws[ix] += d; S.cframes[ix]++;
    }
    if (!dec) return;
    S.decision = 0;
    u32 best = 0;
    for (u32 i = 0; i < S.npa; i++) {
        const u32 pa = S.pa[i];
        if (!gptr(pa) || (pa & 3u) || R32(pa) != 0u) continue;
        if (!best || pa < best) best = pa;
    }
    if (best) {
        W32(best, dec == 2 ? MARK_RESTORE : MARK_SAVE);
        if (dec == 2) S.mk_rest++; else S.mk_save++;
    } else S.mk_none++;
    if (dec == 1) {
        S.cache_ok = best != 0;
        /* the drawn frame's draws per material, for the reused frames' weights */
        S.nmat = 0;
        for (u32 i = 0; i < n && S.nmat < MAX_MAT; i++) {
            const u32 e = base + 64u * i, mat = R32(e + 0x34u), dr = R32(e + 0x18u);
            u32 k = 0; while (k < S.nmat && S.mat_ids[k] != mat) k++;
            if (k == S.nmat) { S.mat_ids[k] = mat; S.mat_draws[k] = 0; S.nmat++; }
            S.mat_draws[k] += dr;
        }
    } else {
        if (!best) S.cache_ok = 0;
        /* 0xCD6BC sizes the next frame's jobs of each material by these: when the next frame draws the cascade
         * (its age says so), the drawn frame's counts on the first entry of each material (the reused frame has one
         * per material); a reused next frame keeps one (empty) job per material */
        for (u32 i = 0; i < n && S.age + 1 >= S.period; i++) {
            const u32 e = base + 64u * i, mat = R32(e + 0x34u);
            u32 k = 0; while (k < S.nmat && S.mat_ids[k] != mat) k++;
            if (k == S.nmat) continue;
            int first = 1;
            for (u32 j = 0; j < i; j++) if (R32(base + 64u * j + 0x34u) == mat) { first = 0; break; }
            W32(e + 0x18u, first ? S.mat_draws[k] : 0u);
            S.wb++;
        }
    }
}

void inf2_shadowcache_install(void)
{
    const char* e = getenv("PS3_PC_SHADOW_CACHE");
    S.period = e && *e ? atoi(e) : 3;
    S.on = S.period > 1;
    e = getenv("PS3_PC_SHADOW_CACHE_TEXELS"); S.texels = e && *e ? (float)atof(e) : 24.f;
    e = getenv("PS3_PC_SHADOW_CACHE_CASCADE"); S.want_idx = e && *e ? atoi(e) : -1;
    e = getenv("PS3_PC_SHADOW_CACHE_LOG"); S.log = e && *e ? atoi(e) : 1;
    e = getenv("PS3_PC_SHADOW_CACHE_FAULTS"); S.max_faults = e && *e ? atoi(e) : 5;
    S.max_idx = -1; S.last_idx = 0xFFFFFFFFu;
    if (!S.on) { fprintf(stderr, "[shcache] far shadow cascade reuse: off (PS3_PC_SHADOW_CACHE=%d)\n", S.period); return; }
    const char* why = NULL;
    if (inf2_rthread_overlap()) why = "the render thread overlap (PS3_PC_RTHREAD=2) runs 0xCDE2C";
    else if (ppu_hook_get(0x000CDE2Cu)) why = "another module holds the 0xCDE2C slot";
    else if (!ppu_hook_exists(0x002F4A8Cu) || !ppu_hook_exists(0x002ED354u) || !ppu_hook_exists(0x000CDE2Cu))
        why = "this lift has no hook slot 0x2F4A8C / 0x2ED354 / 0xCDE2C";
    if (why) { S.on = 0; fprintf(stderr, "[shcache] far shadow cascade reuse: OFF -- %s\n", why); return; }
    ppu_hook_set(0x002F4A8Cu, h_2F4A8C);
    ppu_hook_set(0x002ED354u, h_2ED354);
    ppu_hook_set(0x000CDE2Cu, h_CDE2C);
    fprintf(stderr, "[shcache] far shadow cascade reuse: on -- drawn every %d frames at most, at once past %.0f texels of"
            " movement (PS3_PC_SHADOW_CACHE, _TEXELS; cascade %s)\n", S.period, S.texels, S.want_idx >= 0 ? "set" : "highest");
}
