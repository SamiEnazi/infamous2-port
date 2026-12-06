/*
 * inf2_critprobe.c -- PS3_CRIT_PROBE=1: the PPU side of the critical-jobs probe build (include/ps3emu/crit_probe.h;
 * maps work/maps/critical-jobs/physics.md B1-B7, animation.md P0-P5, renderpass.md P0-P7). Title knowledge for the
 * v1.04 EBOOT (PPU-41a7d047...). Off = nothing here is hooked.
 *
 * Hooks (cheats/hooks.txt slots):
 *   0x2E7BEC  frame clock (render P0): walk0, frame number, the passes' per-frame fields reset
 *   0xCDE2C   pass census (P1) at entry, per-pass entry sums at exit (draws, empty entries), P7's frame-end origin
 *   0x38B644  job push: first cull / 204 push of a pass manager in the frame (P3)
 *   0xF1550, 0xDD450, 0xDD5D4  frame-end stamps (P7)
 *   0x4B902C  B1 gather census, body+96 snapshot (B5 d), the call scope for B3's critical job
 *   0x4B7AC4  the kicks' end (B5)
 *   0x4BB2D0  B2 per kick: position, input hash (1 frame in 4), the tag on the job's token
 *   0x298FF4  B6 per query: caller lr, distance band of the query start to Cole, the tag on the job's token
 *   0x139460, 0x4AAF28, 0x294BB8  P5 bone readers
 * Called from inf2_dlogic.c's native world tick: inf2_cp_anim_kick (P3 kicks), inf2_cp_solver1 (B5 room and safety).
 * Log: one [physp], [animp], [rpassp] line a second, cumulative values (us for times): work/maps/critical-jobs/cp_agg.py.
 */
#include "../../runtime/ppu/ppu_context.h"
#include "../../include/ps3emu/ppu_hooks.h"
#include "../../include/ps3emu/crit_probe.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#endif
#if defined(__x86_64__) || defined(_M_X64)
#include <x86intrin.h>
static inline uint64_t tsc(void) { return __rdtsc(); }
#elif defined(_WIN32)
static inline uint64_t tsc(void) { LARGE_INTEGER c; QueryPerformanceCounter(&c); return (uint64_t)c.QuadPart; }
#else
#include <time.h>
static inline uint64_t tsc(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
#endif

extern uint8_t* vm_base;
typedef uint32_t __attribute__((aligned(1))) cp_u32u;
static inline uint32_t R32(uint32_t ea) { return __builtin_bswap32(*(volatile const cp_u32u*)(vm_base + ea)); }
static inline uint32_t R16(uint32_t ea) { const uint8_t* p = vm_base + ea; return ((uint32_t)p[0] << 8) | p[1]; }
static inline uint32_t R8(uint32_t ea) { return vm_base[ea]; }
static inline float RF(uint32_t ea) { const uint32_t v = R32(ea); float f; memcpy(&f, &v, 4); return f; }
static inline int gptr(uint32_t a) { return a >= 0x10000u && a < 0xC0000000u; }   /* main memory (cheats.cpp gptr without the alignment) */
static inline uint32_t fnv(uint32_t h, uint32_t a, uint32_t n)
{
    const uint8_t* p = vm_base + a;
    for (uint32_t i = 0; i < n; i++) h = (h ^ p[i]) * 16777619u;
    return h;
}

/* Cole's position (cheats.cpp: kPlayerChar 0x00A6E9E4, position +0x1560, ~cm), metres */
static int player_pos(float p[3])
{
    const uint32_t c = R32(0x00A6E9E4u);
    if (!gptr(c)) return 0;
    for (int k = 0; k < 3; k++) p[k] = RF(c + 0x1560u + 4u * (uint32_t)k) * 0.01f;
    return 1;
}
static int band_of(const float q[3])   /* metres to Cole: <15, 15-40, 40-80, >80 (no Cole = 3) */
{
    float p[3];
    if (!player_pos(p)) return 3;
    const float dx = q[0] - p[0], dy = q[1] - p[1], dz = q[2] - p[2];
    const float d = sqrtf(dx * dx + dy * dy + dz * dz);
    return d < 15.f ? 0 : d < 40.f ? 1 : d < 80.f ? 2 : 3;
}

/* ============================== render passes (P0, P1, P3, P7) ============================== */
static volatile uint64_t s_cde_t, s_cde_n, s_walk_t, s_push_kind[4], s_frame_t, s_frame_n, s_dd450_t;
static uint64_t s_last_walk;
static void pass_reset_frame(void)
{
    for (int i = 0; i < CP_PASSES; i++) {
        cp_pass_t* P = &g_cp_pass[i];
        P->f_cull_first = P->f_b_first = ~0ull; P->f_cull_last = P->f_b_last = 0;
        P->f_flush = 0; P->f_push_cull = P->f_push_204 = 0;
    }
}
static void h_walk(ppu_context* c, ppu_hook_body b)
{
    if (c->thread_id != 1) { ppu_hook_call(c, b); return; }
    const uint64_t t = tsc();
    if (s_last_walk) { s_frame_t += t - s_last_walk; s_frame_n++; }
    s_last_walk = t;
    g_cp_walk0 = t;
    g_cp_frames++;
    pass_reset_frame();
    ppu_hook_call(c, b);
    s_walk_t += tsc() - t;
}
static int pass_slot(uint32_t mgr)
{
    int n = g_cp_npass;
    for (int i = 0; i < n; i++) if (g_cp_pass[i].mgr == mgr) return i;
    if (n >= CP_PASSES) return -1;
    g_cp_pass[n].mgr = mgr;
    g_cp_npass = n + 1;
    return n;
}
static void h_cde2c(ppu_context* c, ppu_hook_body b)
{
    if (c->thread_id != 1) { ppu_hook_call(c, b); return; }
    uint32_t views[CP_PASSES]; int slots[CP_PASSES], nv = 0;
    const uint32_t g = R32(0x009A1B24u) + 0x10000u;   /* the lift: r9 = [toc 0x9A9ADC - 0x7FB8] + 0x10000; head = [r9 - 0x3BD0] */
    uint32_t pass = g ? R32(g - 15312u) : 0;
    static int s_dbg;
    if (s_dbg < 3) { s_dbg++; fprintf(stderr, "[rpassp] census sample: [0x9B1B24] %08X head %08X mgr %08X next %08X\n", g, pass,
                                      pass ? R32(pass + 0x8830u) : 0, pass ? R32(pass + 0x304u) : 0); }
    for (int guard = 0; gptr(pass) && guard < 16 && nv < CP_PASSES; guard++) {
        const uint32_t mgr = R32(pass + 0x8830u);
        const int s = gptr(mgr) ? pass_slot(mgr) : -1;
        if (s >= 0) {
            cp_pass_t* P = &g_cp_pass[s];
            P->view = pass; P->cls = R32(pass); P->flags = R32(pass + 0x288u); P->deferred = R8(pass + 0x8864u);
            views[nv] = pass; slots[nv] = s; nv++;
        }
        pass = R32(pass + 0x304u);
    }
    wws_crit_cde2c(1);
    const uint64_t t0 = tsc();
    ppu_hook_call(c, b);
    const uint64_t t1 = tsc();
    wws_crit_cde2c(0);
    s_cde_t += t1 - t0; s_cde_n++;
    g_cp_fe[0] = t1; g_cp_fe[6] = 0;
    for (int i = 0; i < nv; i++) {
        cp_pass_t* P = &g_cp_pass[slots[i]];
        const uint32_t base = R32(views[i] + 0x780u), n = R32(views[i] + 0x784u);
        uint64_t dr = 0, by = 0, tr = 0, em = 0;
        if (gptr(base) && n < 4096)
            for (uint32_t k = 0; k < n; k++) {
                const uint32_t e = base + 64u * k, d = R32(e + 0x18u);
                dr += d; by += R32(e + 0x14u); tr += R32(e + 0x24u); em += d == 0;
            }
        P->frames++; P->jobs += n; P->draws += dr; P->bytes += by; P->tris += tr; P->empty += em;
        P->base_n = n;
        if (P->f_cull_first != ~0ull) { P->cull_first += P->f_cull_first; P->cull_last += P->f_cull_last; }
        if (P->f_b_first != ~0ull) { P->b_first += P->f_b_first; P->b_last += P->f_b_last; P->n204++; }
        P->flush_t += P->f_flush; P->push_cull += P->f_push_cull; P->push_204 += P->f_push_204;
    }
}
static void h_push(ppu_context* c, ppu_hook_body b)
{
    const uint32_t mgr = (uint32_t)c->gpr[4], kind = (uint32_t)c->gpr[5];
    const int n = g_cp_npass;
    for (int i = 0; i < n; i++)
        if (g_cp_pass[i].mgr == mgr) {
            cp_pass_t* P = &g_cp_pass[i];
            const uint64_t t = tsc(), w0 = g_cp_walk0, r = t > w0 ? t - w0 : 1;
            if (kind == 21 || kind == 22) { if (!P->f_push_cull) P->f_push_cull = r; s_push_kind[kind - 21]++; }
            else if (kind == 23) { if (!P->f_push_204) P->f_push_204 = r; s_push_kind[2]++; }
            else s_push_kind[3]++;
            break;
        }
    ppu_hook_call(c, b);
}
static void h_f1550(ppu_context* c, ppu_hook_body b) { if (c->thread_id == 1) cp_fe_stamp(1, tsc()); ppu_hook_call(c, b); }
static void h_dd450(ppu_context* c, ppu_hook_body b)
{
    if (c->thread_id != 1) { ppu_hook_call(c, b); return; }
    const uint64_t t = tsc();
    cp_fe_stamp(4, t);
    ppu_hook_call(c, b);
    s_dd450_t += tsc() - t;
}
static void h_dd5d4(ppu_context* c, ppu_hook_body b) { if (c->thread_id == 1) cp_fe_stamp(5, tsc()); ppu_hook_call(c, b); }

/* ============================== physics (B1, B2, B5, B6) ============================== */
static int s_call = -1;                 /* the open 0x4B902C call: 0 = before the tick lists (lr 0x32E870), 1 = the other */
static uint32_t s_phys, s_pos;
static uint64_t s_kickend[2], s_exit1, s_maxend1, s_enter[2];
static int s_have1;
#define SNAP_CAP 4096
static uint32_t s_sb[SNAP_CAP], s_ss[SNAP_CAP]; static uint8_t s_sk[SNAP_CAP]; static int s_sn;
#define BT_CAP 4096u
static struct { uint32_t body, hash; } s_bt[BT_CAP];
/* B5 (c): call #1's kicked bodies on hashed frames: shapes and their transforms' hash */
#define K1_CAP 64
#define K1_SH 32
static struct { uint32_t body, n, xf; uint32_t sh[K1_SH]; int k; } s_k1[K1_CAP];
static int s_k1n, s_k1_frame_hashed;

static uint32_t xf_hash(const uint32_t* sh, uint32_t n)
{
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t s = sh[i];
        if (!gptr(s)) continue;
        const uint32_t m = R32(s + 0xC);
        if (gptr(m)) { h = fnv(h, m, 64); const uint32_t j = R8(s + 0x10); if (j) h = fnv(h, m + 64u * j, 64); }
    }
    return h;
}
static void h_4B902C(ppu_context* c, ppu_hook_body b)
{
    if (c->thread_id != 1) { ppu_hook_call(c, b); return; }
    const uint32_t phys = (uint32_t)c->gpr[3], lr = (uint32_t)c->lr;
    const int call = lr == 0x0032E870u ? 0 : 1;
    cp_phys_t* P = &g_cp_phys;
    /* B1: lists 5, 6, 7 at phys+144+8k, next at body+88 */
    s_sn = 0;
    uint64_t with = 0;
    for (int k = 5; k <= 7; k++) {
        const uint32_t head = R32(phys + 144u + 8u * (uint32_t)k);
        uint32_t bd = head; uint64_t n = 0;
        while (gptr(bd) && n < 1280) {
            n++;
            int en = 0;
            uint32_t part = R32(bd + 80);
            for (int pg = 0; gptr(part) && pg < 64 && !en; pg++) {
                const uint32_t sh = R32(part + 64), ns = R32(part + 68);
                for (uint32_t i = 0; gptr(sh) && i < ns && i < 256; i++) if (!R8(sh + 32u * i + 0x11)) { en = 1; break; }
                part = R32(part + 84);
            }
            with += en;
            if (s_sn < SNAP_CAP) { s_sb[s_sn] = bd; s_ss[s_sn] = R32(bd + 96); s_sk[s_sn] = (uint8_t)(k - 5); s_sn++; }
            bd = R32(bd + 88);
            if (bd == head) break;
        }
        P->gathered[call][k - 5] += n;
    }
    P->with_shapes[call] += with;
    s_call = call; s_phys = phys; s_pos = 0;
    if (call == 0) { s_k1n = 0; s_k1_frame_hashed = (g_cp_frames & 3) == 0; s_have1 = 0; }
    wws_crit_phys_call(call, 1);
    const uint64_t t0 = tsc();
    s_enter[call] = t0; s_kickend[call] = 0;
    ppu_hook_call(c, b);
    const uint64_t t1 = tsc();
    wws_crit_phys_call(call, 0);
    P->calls[call]++; P->ticks[call] += t1 - t0;
    if (s_kickend[call]) P->kickloop_t[call] += s_kickend[call] - t0;
    uint64_t chg = 0;
    for (int i = 0; i < s_sn; i++) chg += R32(s_sb[i] + 96) != s_ss[i];
    P->sigchg_bodies[call] += chg;
    if (call == 0) {
        s_exit1 = t1; s_maxend1 = wws_crit_call_max_end(0); s_have1 = 1;
        if (s_kickend[0]) { P->w1_t += t1 - s_kickend[0]; P->w1_n++; }
        wws_crit_want_anim_poll();
    }
    s_call = -1;
}
static void h_4B7AC4(ppu_context* c, ppu_hook_body b)
{
    ppu_hook_call(c, b);
    if (c->thread_id == 1 && s_call >= 0) s_kickend[s_call] = tsc();
}
static void h_4BB2D0(ppu_context* c, ppu_hook_body b)
{
    if (c->thread_id != 1 || s_call < 0) { ppu_hook_call(c, b); return; }
    const uint32_t tokp = (uint32_t)c->gpr[3], param = (uint32_t)c->gpr[4], shp = (uint32_t)c->gpr[5];
    const uint32_t pos = s_pos++;
    const int call = s_call, hashed = (g_cp_frames & 3) == 0;
    int same = 0;
    if (hashed && gptr(param)) {
        const uint32_t body = R32(param + 64);
        uint32_t nsh = R32(param + 100); if (nsh > 64) nsh = 64;
        uint32_t sh[64];
        for (uint32_t i = 0; i < nsh; i++) sh[i] = gptr(shp) ? R32(shp + 4u * i) : 0;
        uint32_t h = fnv(2166136261u, param + 16, 68);
        h = fnv(h, param + 88, 20);
        if (gptr(shp)) h = fnv(h, shp, 4u * nsh);
        for (uint32_t i = 0; i < nsh; i++) if (gptr(sh[i])) h = fnv(h, sh[i] + 0x10, 2);
        const uint32_t xf = xf_hash(sh, nsh);
        h = (h ^ xf) * 16777619u;
        h = fnv(h, s_phys + 112, 32);
        uint32_t sl = (body * 2654435761u) & (BT_CAP - 1);
        for (int i = 0; i < 64 && s_bt[sl].body && s_bt[sl].body != body; i++) sl = (sl + 1) & (BT_CAP - 1);
        if (s_bt[sl].body == body) same = s_bt[sl].hash == h;
        if (!s_bt[sl].body || s_bt[sl].body == body) { s_bt[sl].body = body; s_bt[sl].hash = h; }
        g_cp_phys.hashed_kicks++; g_cp_phys.same_input += same;
        if (call == 0 && s_k1n < K1_CAP) {
            int k = -1;
            for (int i = 0; i < s_sn; i++) if (s_sb[i] == body) { k = s_sk[i]; break; }
            s_k1[s_k1n].body = body; s_k1[s_k1n].n = nsh > K1_SH ? K1_SH : nsh; s_k1[s_k1n].xf = xf_hash(sh, s_k1[s_k1n].n);
            memcpy(s_k1[s_k1n].sh, sh, 4u * s_k1[s_k1n].n); s_k1[s_k1n].k = k;
            s_k1n++;
        }
    }
    ppu_hook_call(c, b);
    g_cp_phys.kicked[call]++;
    if (gptr(tokp)) wws_crit_tag_token(tokp, (uint16_t)(0x8000u | (pos & 63u) | ((uint32_t)call << 6) | ((uint32_t)hashed << 7) | ((uint32_t)same << 8)), param);
}
/* from inf2_dlogic.c tick_native, right before 0x4BB070(phys, 1): B5 */
void inf2_cp_solver1(uint32_t phys)
{
    (void)phys;
    if (!g_crit_probe || !s_have1) return;
    cp_phys_t* P = &g_cp_phys;
    const uint64_t now = tsc(), room = now - s_exit1;
    P->room_t += room; P->room_n++;
    if (s_kickend[0] && s_maxend1) {
        /* H1 moves call #1's wait to here: main would leave the kicks at s_kickend and reach the first anim poll
         * (first - exit1) later; the jobs end as they did (max end) */
        const int64_t ss = (int64_t)(s_kickend[0] + room) - (int64_t)s_maxend1;
        if (ss >= 0) { P->sslack_pos_n++; P->sslack_t += (uint64_t)ss; } else { P->sslack_neg_n++; P->sslack_neg_t += (uint64_t)(-ss); }
        const uint64_t first = wws_crit_first_anim_poll();
        if (first > s_exit1) {
            const int64_t sa = (int64_t)(s_kickend[0] + (first - s_exit1)) - (int64_t)s_maxend1;
            if (sa >= 0) { P->slack_pos_n++; P->slack_t += (uint64_t)sa; } else { P->slack_neg_n++; P->slack_neg_t += (uint64_t)(-sa); }
        } else P->slack_nopoll++;
    }
    if (s_k1_frame_hashed && s_k1n) {
        P->xf_frames++;
        for (int i = 0; i < s_k1n; i++) {
            P->xf_bodies++;
            if (xf_hash(s_k1[i].sh, s_k1[i].n) != s_k1[i].xf) {
                P->xf_changed++;
                if (s_k1[i].k >= 0 && s_k1[i].k < 3) P->xf_changed_k[s_k1[i].k]++;
            }
        }
    }
    s_have1 = 0;
}
static void h_298FF4(ppu_context* c, ppu_hook_body b)
{
    if (c->thread_id != 1) { ppu_hook_call(c, b); return; }
    const uint32_t phys = (uint32_t)c->gpr[3], hdr = (uint32_t)c->gpr[5], seg = (uint32_t)c->gpr[7], lr = (uint32_t)c->lr;
    float q[3] = { 0, 0, 0 };
    if (gptr(seg)) for (int k = 0; k < 3; k++) q[k] = RF(seg + 4u * (uint32_t)k) * 0.01f;
    static int s_dbg;
    if (s_dbg < 3 && gptr(hdr) && gptr(seg)) {
        float p[3] = { 0, 0, 0 }; player_pos(p); s_dbg++;
        fprintf(stderr, "[physp] query sample lr %08X: header %g %g %g %g | %g %g %g %g; segment %g %g %g %g | %g %g %g %g; Cole %g %g %g m\n", lr,
                RF(hdr), RF(hdr + 4), RF(hdr + 8), RF(hdr + 12), RF(hdr + 16), RF(hdr + 20), RF(hdr + 24), RF(hdr + 28),
                RF(seg), RF(seg + 4), RF(seg + 8), RF(seg + 12), RF(seg + 16), RF(seg + 20), RF(seg + 24), RF(seg + 28), p[0], p[1], p[2]);
    }
    ppu_hook_call(c, b);
    int f = CP_QLR - 1;
    for (int i = 0; i < CP_QLR - 1; i++) {
        if (g_cp_qlr[i] == lr) { f = i; break; }
        if (!g_cp_qlr[i]) { g_cp_qlr[i] = lr; f = i; break; }
    }
    const int band = band_of(q);
    g_cp_phys.q_n++; g_cp_phys.q_band[band]++;
    const uint32_t rec = R32(phys + 262472u);
    if (gptr(rec)) wws_crit_tag_token(rec + 24, (uint16_t)(0x8000u | (uint32_t)f | ((uint32_t)band << 4)), lr);
}

/* ============================== animation (P3, P5) ============================== */
#define SK_CAP 2048u
static struct { uint32_t skel, a; } s_sk2a[SK_CAP];
#define KICK_CAP 256
static uint64_t s_kick_t[KICK_CAP]; static int s_kick_n;
void inf2_cp_anim_kick(uint32_t e, uint32_t a, int pass)
{
    cp_anim_t* A = &g_cp_anim;
    const uint32_t skel = R32(a + 1560);
    int band = 3;
    if (gptr(skel)) {
        const uint32_t mats = R32(skel + 0xF8);
        if (gptr(mats)) {
            const float q[3] = { RF(mats + 48) * 0.01f, RF(mats + 52) * 0.01f, RF(mats + 56) * 0.01f };
            if (RF(mats + 60) != 1.0f) A->root_bad++;
            band = band_of(q);
        }
        const uint32_t key = R32(skel + 0xF8);   /* the bone matrices: what the readers' node+28 object points at too */
        uint32_t sl = (key * 2654435761u) & (SK_CAP - 1);
        for (int i = 0; i < 64 && s_sk2a[sl].skel && s_sk2a[sl].skel != key; i++) sl = (sl + 1) & (SK_CAP - 1);
        if (key && (!s_sk2a[sl].skel || s_sk2a[sl].skel == key)) { s_sk2a[sl].skel = key; s_sk2a[sl].a = a; }
    }
    const int32_t v = (int32_t)R32(e + 168);
    const int vis = v == 1 ? 0 : v == 0 ? 1 : v == -1 ? 2 : 3;
    A->kicks++; A->kick_band[band][vis]++;
    if (pass == 0) { if (s_kick_n < KICK_CAP) s_kick_t[s_kick_n++] = tsc(); } else A->kick_late++;
    wws_crit_tag_token(a + 1552, (uint16_t)(0x8000u | (uint32_t)band | ((uint32_t)vis << 2)), e);
}
/* from tick_list: pass 1 of a list ended (t0 = its start) */
void inf2_cp_pass1_end(uint64_t t0, uint64_t t1)
{
    cp_anim_t* A = &g_cp_anim;
    const uint64_t d = t1 > t0 ? t1 - t0 : 1;
    for (int i = 0; i < s_kick_n; i++) {
        const uint64_t r = s_kick_t[i] > t0 ? s_kick_t[i] - t0 : 0;
        int dec = (int)(r * 10 / d); if (dec > 9) dec = 9;
        A->kick_dec[dec]++;
    }
    s_kick_n = 0;
}
static uint32_t sk_anim(uint32_t obj)
{
    const uint32_t skel = gptr(obj) ? R32(obj + 0xF8) : 0;
    if (!skel) return 0;
    uint32_t sl = (skel * 2654435761u) & (SK_CAP - 1);
    for (int i = 0; i < 64 && s_sk2a[sl].skel; i++) { if (s_sk2a[sl].skel == skel) return s_sk2a[sl].a; sl = (sl + 1) & (SK_CAP - 1); }
    return 0;
}
static void h_139460(ppu_context* c, ppu_hook_body b)
{
    const uint32_t node = R32((uint32_t)c->gpr[3] + 80);
    if (gptr(node) && R8(node + 100) && gptr(R32(node + 28))) {
        g_cp_anim.rd139_n++;
        const uint32_t a = sk_anim(R32(node + 28));
        if (a && wws_crit_token_state(a + 1552) > 0) g_cp_anim.rd139_pend++;
    }
    ppu_hook_call(c, b);
}
static void h_4AAF28(ppu_context* c, ppu_hook_body b)
{
    const uint32_t node = (uint32_t)c->gpr[3];
    if (R8(node + 100)) {
        const uint32_t sk = R32(node + 28);
        if (gptr(sk)) {
            g_cp_anim.rd4AAF_n++;
            const uint32_t a = sk_anim(sk);
            if (!a) g_cp_anim.rd4AAF_unknown++;
            else if (R8(a + 1644) && wws_crit_token_state(a + 1552) > 0) g_cp_anim.rd4AAF_pend++;
        }
    }
    ppu_hook_call(c, b);
}
static void h_294BB8(ppu_context* c, ppu_hook_body b)
{
    const uint32_t s = R32((uint32_t)c->gpr[3] + 4);
    g_cp_anim.bb_calls++;
    if (gptr(s)) g_cp_anim.bb_bones += R16(s + 0xA);
    ppu_hook_call(c, b);
}

/* ============================== the log ============================== */
#define U(x) ((double)(x) / tu)
#define AP(...) do { if (o < (int)sizeof line - 256) o += snprintf(line + o, sizeof line - o, __VA_ARGS__); } while (0)
#ifdef _WIN32
static DWORD WINAPI cp_log(LPVOID arg)
{
    (void)arg;
    static char line[8192];
    const uint64_t q0 = GetTickCount64();
    for (;;) {
        Sleep(1000);
        const double tu = wws_crit_tsc_per_us();
        const unsigned long long t = (unsigned long long)(GetTickCount64() - q0), f = (unsigned long long)g_cp_frames;
        const cp_phys_t* P = &g_cp_phys;
        int o = 0;
        AP("[physp] t=%llu f=%llu", t, f);
        for (int k = 0; k < 2; k++)
            AP(" c%d=%llu,%.0f,%llu,%llu,%llu,%llu,%llu,%llu,%.0f", k, (unsigned long long)P->calls[k], U(P->ticks[k]),
               (unsigned long long)P->gathered[k][0], (unsigned long long)P->gathered[k][1], (unsigned long long)P->gathered[k][2],
               (unsigned long long)P->with_shapes[k], (unsigned long long)P->kicked[k], (unsigned long long)P->sigchg_bodies[k], U(P->kickloop_t[k]));
        AP(" hashed=%llu same=%llu", (unsigned long long)P->hashed_kicks, (unsigned long long)P->same_input);
        AP(" j=%llu hist=%llu,%llu,%llu,%llu,%llu chg=%llu,%.0f nochg=%llu,%.0f same=%llu,%.0f,%llu ovf=%llu untag=%llu keymis=%llu contacts=%llu",
           (unsigned long long)P->j_n, (unsigned long long)P->j_hist[0], (unsigned long long)P->j_hist[1], (unsigned long long)P->j_hist[2],
           (unsigned long long)P->j_hist[3], (unsigned long long)P->j_hist[4], (unsigned long long)P->j_chg_n, U(P->j_chg_t),
           (unsigned long long)P->j_nochg_n, U(P->j_nochg_t), (unsigned long long)P->j_same_n, U(P->j_same_t), (unsigned long long)P->j_same_chg,
           (unsigned long long)P->j_overflow, (unsigned long long)P->j_untagged, (unsigned long long)P->j_key_mismatch, (unsigned long long)P->j_contacts);
        AP(" jc=%llu,%llu,%.0f,%llu,%llu,%.0f", (unsigned long long)P->j_n_c[0], (unsigned long long)P->j_chg_c[0], U(P->j_t_c[0]),
           (unsigned long long)P->j_n_c[1], (unsigned long long)P->j_chg_c[1], U(P->j_t_c[1]));
        AP(" qdec=");
        for (int d = 0; d < 10; d++) AP("%llu:%.0f:%.0f%s", (unsigned long long)P->q_dec_n[d], U(P->q_dec_t[d]), U(P->r_dec_t[d]), d < 9 ? "," : "");
        AP(" crit=%llu,%llu,%.0f,%llu crithist=", (unsigned long long)P->crit_n, (unsigned long long)P->crit_chg, U(P->crit_dur), (unsigned long long)P->crit_shapes);
        for (int d = 0; d < 10; d++) AP("%llu%s", (unsigned long long)P->crit_pos_hist[d], d < 9 ? "," : "");
        AP(" cor=%.0f,%.3f,%.3f,%.3f,%.3f,%.3f cs=%.0f,%.3f,%.3f,%.3f,%.3f,%.3f", P->cor_n, P->cor_x, P->cor_y, P->cor_xx, P->cor_yy, P->cor_xy,
           P->cs_n, P->cs_x, P->cs_y, P->cs_xx, P->cs_yy, P->cs_xy);
        AP(" room=%llu,%.0f w1=%llu,%.0f aslack=%llu,%.0f,%llu,%.0f,%llu sslack=%llu,%.0f,%llu,%.0f xf=%llu,%llu,%llu,%llu,%llu,%llu",
           (unsigned long long)P->room_n, U(P->room_t), (unsigned long long)P->w1_n, U(P->w1_t),
           (unsigned long long)P->slack_pos_n, U(P->slack_t), (unsigned long long)P->slack_neg_n, U(P->slack_neg_t), (unsigned long long)P->slack_nopoll,
           (unsigned long long)P->sslack_pos_n, U(P->sslack_t), (unsigned long long)P->sslack_neg_n, U(P->sslack_neg_t),
           (unsigned long long)P->xf_frames, (unsigned long long)P->xf_bodies, (unsigned long long)P->xf_changed,
           (unsigned long long)P->xf_changed_k[0], (unsigned long long)P->xf_changed_k[1], (unsigned long long)P->xf_changed_k[2]);
        AP(" q=%llu qband=%llu,%llu,%llu,%llu", (unsigned long long)P->q_n, (unsigned long long)P->q_band[0], (unsigned long long)P->q_band[1],
           (unsigned long long)P->q_band[2], (unsigned long long)P->q_band[3]);
        for (int i = 0; i < CP_QLR; i++) if (g_cp_q_n[i] || g_cp_qlr[i])
            AP(" qf%d=%08X,%llu,%.0f,%.0f", i, g_cp_qlr[i], (unsigned long long)g_cp_q_n[i], U(g_cp_q_run[i]), U(g_cp_q_queue[i]));
        AP(" qbr=");
        for (int i = 0; i < 4; i++) AP("%llu:%.0f%s", (unsigned long long)g_cp_q_band_n[i], U(g_cp_q_band_run[i]), i < 3 ? "," : "");
        AP(" drain=%llu,%.0f,%llu,%.0f dpend=%llu,%llu,%llu,%llu,%llu dirty=%llu,%llu",
           (unsigned long long)P->d_calls[0], U(P->d_t[0]), (unsigned long long)P->d_calls[1], U(P->d_t[1]),
           (unsigned long long)P->d_pend_calls, (unsigned long long)P->d_pend[0], (unsigned long long)P->d_pend[1],
           (unsigned long long)P->d_pend[2], (unsigned long long)P->d_pend[3],
           (unsigned long long)P->d_dirty_calls, (unsigned long long)P->d_dirty_grew);
        fprintf(stderr, "%s\n", line);

        const cp_anim_t* A = &g_cp_anim;
        o = 0;
        AP("[animp] t=%llu f=%llu kicks=%llu late=%llu kb=", t, f, (unsigned long long)A->kicks, (unsigned long long)A->kick_late);
        for (int bnd = 0; bnd < 4; bnd++) for (int v = 0; v < 4; v++) AP("%llu%s", (unsigned long long)A->kick_band[bnd][v], (bnd < 3 || v < 3) ? "," : "");
        AP(" jb=");
        for (int bnd = 0; bnd < 4; bnd++) AP("%llu:%.0f%s", (unsigned long long)A->job_band_n[bnd], U(A->job_band_run[bnd]), bnd < 3 ? "," : "");
        AP(" jv=");
        for (int v = 0; v < 4; v++) AP("%llu:%.0f%s", (unsigned long long)A->job_vis_n[v], U(A->job_vis_run[v]), v < 3 ? "," : "");
        AP(" kdec=");
        for (int d = 0; d < 10; d++) AP("%llu%s", (unsigned long long)A->kick_dec[d], d < 9 ? "," : "");
        AP(" pass1=%.0f idle=%llu,%.0f passes=%llu lists=%llu pp=%llu,%llu,%llu",
           U(A->pass1_t), (unsigned long long)A->idle_passes, U(A->idle_t), (unsigned long long)A->passes, (unsigned long long)A->frames,
           (unsigned long long)A->postpones, (unsigned long long)A->postponed_ran, (unsigned long long)A->max_depth_sum);
        AP(" help=");
        for (int g = 0; g < CPM_N; g++) AP("%llu:%.0f%s", (unsigned long long)A->help_n[g], U(A->help_t[g]), g < CPM_N - 1 ? "," : "");
        AP(" polls=%llu,%llu rd139=%llu,%llu rd4AAF=%llu,%llu,%llu bb=%llu,%llu rootbad=%llu",
           (unsigned long long)A->polls_notdone, (unsigned long long)A->polls_owndone,
           (unsigned long long)A->rd139_n, (unsigned long long)A->rd139_pend, (unsigned long long)A->rd4AAF_n,
           (unsigned long long)A->rd4AAF_pend, (unsigned long long)A->rd4AAF_unknown, (unsigned long long)A->bb_calls,
           (unsigned long long)A->bb_bones, (unsigned long long)A->root_bad);
        fprintf(stderr, "%s\n", line);

        o = 0;
        AP("[rpassp] t=%llu f=%llu frame=%llu,%.0f walk=%.0f cde=%llu,%.0f dd450=%.0f push=%llu,%llu,%llu,%llu fe=", t, f,
           (unsigned long long)s_frame_n, U(s_frame_t), U(s_walk_t), (unsigned long long)s_cde_n, U(s_cde_t), U(s_dd450_t),
           (unsigned long long)s_push_kind[0], (unsigned long long)s_push_kind[1], (unsigned long long)s_push_kind[2], (unsigned long long)s_push_kind[3]);
        for (int k = 1; k < 6; k++) AP("%llu:%.0f%s", (unsigned long long)g_cp_fe_n[k], U(g_cp_fe_sum[k]), k < 5 ? "," : "");
        for (int i = 0; i < g_cp_npass && i < CP_PASSES; i++) {
            const cp_pass_t* S = &g_cp_pass[i];
            AP(" p%d=%08X,%08X,%X,%u,%llu,%.0f,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%.0f,%.0f,%.0f,%.0f,%llu,%.0f,%.0f,%.0f,%.0f,%llu,%.0f,%llu,%.0f,%llu,%llu,%.0f,%.0f,%llu",
               i, S->cls, S->mgr, S->flags, S->deferred, (unsigned long long)S->frames, U(S->wait_t), (unsigned long long)S->helped,
               (unsigned long long)S->jobs, (unsigned long long)S->draws, (unsigned long long)S->bytes, (unsigned long long)S->tris,
               (unsigned long long)S->empty, (unsigned long long)S->cull_n, U(S->cull_run), U(S->cull_q), U(S->cull_first), U(S->cull_last),
               (unsigned long long)S->b_n, U(S->b_run), U(S->b_q), U(S->b_first), U(S->b_last), (unsigned long long)S->b_empty_n,
               U(S->b_empty_run), (unsigned long long)S->b_unknown, U(S->flush_t), (unsigned long long)S->flush_n,
               (unsigned long long)S->flush_cd, U(S->push_cull), U(S->push_204), (unsigned long long)S->n204);
        }
        fprintf(stderr, "%s\n", line);
    }
    return 0;
}
#endif

void inf2_critprobe_install(void)
{
    static int done;
    if (done || !g_crit_probe) return;
    done = 1;
    static const struct { uint32_t a; ppu_hook_fn f; } H[] = {
        { 0x002E7BECu, h_walk }, { 0x000CDE2Cu, h_cde2c }, { 0x0038B644u, h_push }, { 0x000F1550u, h_f1550 },
        { 0x000DD450u, h_dd450 }, { 0x000DD5D4u, h_dd5d4 }, { 0x004B902Cu, h_4B902C }, { 0x004B7AC4u, h_4B7AC4 },
        { 0x004BB2D0u, h_4BB2D0 }, { 0x00298FF4u, h_298FF4 }, { 0x00139460u, h_139460 }, { 0x004AAF28u, h_4AAF28 },
        { 0x00294BB8u, h_294BB8 },
    };
    const char* e = getenv("PS3_CRIT_PROBE_BONES");
    const int bones = !(e && e[0] == '0');
    char missing[256]; int mo = 0; missing[0] = 0;
    for (size_t i = 0; i < sizeof H / sizeof H[0]; i++) {
        if (H[i].a == 0x004AAF28u && !bones) continue;
        if (!ppu_hook_set(H[i].a, H[i].f) && mo < 200) mo += snprintf(missing + mo, sizeof missing - mo, " %06X", H[i].a);
    }
    pass_reset_frame();
#ifdef _WIN32
    CreateThread(NULL, 1u << 16, cp_log, NULL, 0, NULL);
#endif
    fprintf(stderr, "[physp] critical-jobs probes: PPU hooks set (bone reader 0x4AAF28 %s)%s%s\n", bones ? "on" : "off",
            mo ? "; NO SLOT for" : "", missing);
}
