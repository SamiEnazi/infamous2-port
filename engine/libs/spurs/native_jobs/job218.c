/* job218.c -- skeletal animation: one character or moving prop a job, from its clips to the matrices the renderer skins by.
 * A PC function on the job runner (wws_njob.h) in place of the PS3's SPU job 218 (jobmod_ab654d30fd90_efe70). O(people x
 * joints): every clip of the blend tree is sampled for all joints, then the character's program walks them.
 *
 *  1. the clips (job218_clip.h): the command list holds a leaf {u32 clip, u16 header bytes, u16 mirrored, float time, u8 bits, u8 n, u16 first} a
 *     clip and a node {u16 kind, u16 left, u16 right, u16 mirrored, float factor, u8 bits, u8 n, u16 first} a blend; a child = 0x8000 | leaf or 0x4000 | node.
 *     Kick +0x8C = nodes << 16 | leaves. Each leaf: the skeleton's rest pose with the clip over it and the rig's switch
 *     channels; then, as after a blend, the channel swaps (bit 0), the game's touches (bit 1: n lists from `first`) and mirroring.
 *  2. the program (job218_ops.h): the rig's list of steps: forward pass, limits, springs, hanging chains, limbs to targets.
 *  3. the output: the world matrix of each joint (kick +0x80, 4x4), times its inverse rest matrix (kick +0x84, 3x4), the float
 *     channels (kick +0x88), and the values the steps hand back to the game (kick +0x98 bytes, +0x9A {size, address} pairs).
 *
 * Inputs: buffer set 1 = the rig {s16 joints in all, u16 animated ones, then u16 offsets from themselves: +4 skeleton "ES03",
 * +6 pair lists, +8 / +20 reference turns, +10 / +12 mirror pairs, +14 channel swaps, +16 program, +18 parents, +22 own-scale
 * bits, +24 / +26 switch channels; u32 +0x20 the joints no clip moves, +0x24 the inverse rest matrices}; set 2 = a list load: the
 * command list, then the steps' values (kick +0x90.. their sizes). All of it is big-endian game data: it is turned into
 * the PC's floats once on the way in and once on the way out; in between a pose is an array of host floats.
 *
 * Nothing is written before everything is computed, and every count and offset of the input is held against the size of what it
 * points into. What no recording showed (a leaf that is not a clip, blend kinds above 6, more than 512 joints or 64 clips, data that
 * does not fit; the reasons below) declines: the runner then runs the translated job, and the log names the reason once.
 * The numbers are the game's but for their last digits. Where it works at a place in the world (hanging chains: one unit in the
 * last place of a coordinate is 0.004 at 47000) the two differ by as much as the game's own result does when a place moves by that.
 * Built three times for the CPU (wws_njob.c picks): here AVX2 + FMA3, job218_avx.c AVX (Sandy / Ivy Bridge), job218_v2.c SSE4.1.
 * PS3_NATIVE_J218=0: the translated job instead. Replays: tools/jobreplay.ps1 -Mod 218. */
#if !defined(NJ_V2) && defined(__clang__)
#pragma clang attribute push(__attribute__((target("avx2,fma,sse4.1,bmi,bmi2,popcnt"))), apply_to = function)
#define J218_PUSHED 1
#ifndef __FMA__
#define __FMA__ 1
#endif
#elif defined(NJ_AVX1) && defined(__clang__)
#pragma clang attribute push(__attribute__((target("avx,sse4.2,popcnt"))), apply_to = function)
#define J218_PUSHED 1
#endif
#include "../wws_njob.h"
#include <malloc.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <immintrin.h>
#include "job218_clip.h"

enum { FB_BUF = 1, FB_EA = 2, FB_RIG = 4, FB_PROG = 8, FB_TREE = 16, FB_NODE = 32, FB_CLIP = 64, FB_FLAG = 128, FB_LIST = 256, FB_MEM = 512 };
static const char* const s_reasons[] = { "input buffers", "unreadable address", "rig", "program step", "blend tree", "blend node kind",
                                         "clip", "leaf flag", "output list", "no memory", NULL };
#define MAX_JOINTS 512u
#define MAX_LEAVES 64u
#define GATHER 0x30000u              /* the command list and the steps' values; the same again behind them stays readable */
#define VALUES 0x10000u              /* what the steps hand back */
#ifndef J218_CSR
#define J218_CSR 0xFFC0u             /* round towards zero as the game does (long chains of joints then lean the same way), denormals are zero */
#endif

#if defined(_WIN32)
#define J218_TLS __declspec(thread)
#define j218_alloc(n) _aligned_malloc((n), 64)
#define j218_free _aligned_free
#else
#define J218_TLS __thread
#define j218_alloc(n) aligned_alloc(64, ((n) + 63) & ~(size_t)63)
#define j218_free free
#endif
/* -DJ218_PROFILE: time per part, printed every 500 jobs */
#ifdef J218_PROFILE
static J218_TLS unsigned long long t_pr[32]; static J218_TLS unsigned t_prn;
#define PR_AT(v) const unsigned long long v = __rdtsc()
#define PR_ADD(i, v) (t_pr[i] += __rdtsc() - (v))
#else
#define PR_AT(v) ((void)0)
#define PR_ADD(i, v) ((void)0)
#endif

/* a thread's working memory: grows to the biggest character seen, kept between jobs */
typedef struct { uint8_t* p; size_t n; } room;
static J218_TLS room t_rig, t_in, t_out, t_work, t_slot[MAX_LEAVES + 1];
static uint8_t* room_for(room* r, size_t n)
{
    if (r->n < n) {
        if (r->p) j218_free(r->p);
        n += n / 4; r->p = (uint8_t*)j218_alloc(n); r->n = r->p ? n : 0;
        if (r->p) memset(r->p, 0, n);
    }
    return r->p;
}
SI uint32_t up16(uint32_t x) { return (x + 15) & ~15u; }
#include "job218_aim.h"             /* Cole's Amp aim (off: nothing of it runs) */
#include "job218_gun.h"             /* (guns) the gun he holds (until one is picked nothing of it runs) */

typedef struct {
    wws_njob* nj;
    const uint8_t *rig, *cl;             /* the rig, the command list */
    const uint8_t* keep01;               /* a byte per channel, bit 0: stays in 0 .. 1, bit 1: layers take the greater */
    const jnt* rest;                     /* the skeleton's rest pose */
    const uint8_t *touch_at, *touch;     /* the touches on single clips: u16 places, the lists */
    const uint8_t *rig_end, *in_end;     /* where the rig and the gathered list end */
    int32_t now;                         /* the job's time, 1440 a second */
    uint32_t tot, N, NU, nl, nn, seen;
} job;

static const uint8_t* need(job* J, uint32_t ea, uint32_t n, uint32_t* fb)
{
    const uint8_t* p = J->nj->read(J->nj, ea, n);
    if (!p) { J->nj->bad_ea = ea; J->nj->bad_size = n; *fb = FB_EA; }
    return p;
}

/* a buffer set, copied: a plain load, or a list of {u32 bytes, u32 address}, each piece from the next multiple of 16 on */
static uint8_t* gather(job* J, const wws_nbuf* b, room* r, uint32_t* end, uint32_t* fb)
{
    uint8_t* to = room_for(r, 2 * GATHER);
    const uint8_t* l = need(J, b->ea, b->size, fb);
    if (!to) *fb = FB_MEM;
    if (!to || !l) return NULL;
    uint32_t at = 0;
    for (uint32_t o = 0; b->list ? o + 8 <= b->size : !o; o += 8) {
        const uint32_t n = b->list ? RW(l + o) & 0x7FFF : b->size, ea = b->list ? RW(l + o + 4) : b->ea, d = at | (ea & 15);
        if (!n) continue;
        if (d + n + 16 > GATHER) { *fb = FB_BUF; return NULL; }
        const uint8_t* s = need(J, ea, n, fb);
        if (!s) return NULL;
        memset(to + at, 0, 16); memset(to + at + up16(n) - 16, 0, 16);
        memcpy(to + d, s, n);
        at += up16(n);
    }
    memset(to + at, 0xFF, 16);
    *end = at;
    return to;
}

static uint32_t flip(const job* J, const pose* o)
{
    const uint8_t* e = J->rig + 10 + RU(J->rig + 10); const uint32_t n = RU(J->rig + 12);
    if (!RU(J->rig + 10) || e + 8 * n > J->rig_end) return FB_FLAG;
    mirror(o, e, n);
    return 0;
}

/* what a leaf or a node asks for on its finished pose: {+6: bit 0 mirrored; +12: u8 bit 0 the channel swaps, bit 1 the touches, u8 n
 * lists, u16 the first} */
static uint32_t after(const job* J, const uint8_t* e, pose* o)
{
    if (e[12] & 1 && (!RU(J->rig + 14) || !swaps(o, J->rig + 14 + RU(J->rig + 14), J->rig_end))) return FB_FLAG;
    if (e[12] & 2) for (uint32_t i = 0; i < e[13]; i++) {
        const uint8_t* at = J->touch_at + 2 * (RU(e + 14) + i);
        if (at + 2 > J->in_end) return FB_FLAG;
        touches(o, J->touch + RU(at), J->in_end, J->now);
    }
    return e[7] & 1 ? flip(J, o) : 0;
}

/* ---- one clip at its time, over the rest pose ---- */
static uint32_t leaf(job* J, const uint8_t* e, pose* o)
{
    uint32_t fb = 0; const uint32_t ea = RW(e), hs = RU(e + 4), N = J->N, NU = J->NU;
    if ((ea & 15) || hs < 0x60 || RU(e + 6) & 6) { J->nj->bad_ea = ea; J->nj->bad_size = hs; J->nj->bad_op = RU(e + 6); return FB_CLIP; }
    const uint8_t* H = need(J, ea, hs, &fb);
    if (!H) return fb;
    const uint32_t cJ = RU(H + 0xE), sets = RU(H + 0x12), cU = RW(H + 0x30), od = 0x38 + RW(H + 0x38), oi = 0x3C + RW(H + 0x3C);
    if (RW(H) != 0x45413035 || RW(H + 0x28) > 0x10000 || cJ > N || cU > NU || !sets || od > hs || oi > hs || od + 8 * sets > hs || oi + 4 * sets > hs) return FB_CLIP;     /* "EA05" */
    /* the frame set that holds the time, the frame in it and how far past it */
    float t = RF(e + 8) * RF(H + 8);
    t = t > 0 ? (t < 65535.0f ? t : 65535.0f) : 0;
    const uint32_t frame = (uint32_t)(int32_t)t;
    uint32_t lo = 0, hi = sets - 1;
    while (hi > lo + 1) { const uint32_t mid = (lo + hi) >> 1; if (RU(H + oi + 4 * mid) > frame) hi = mid; else lo = mid; }
    const uint32_t n = RU(H + oi + 4 * lo + 2);
    t -= (float)(int32_t)RU(H + oi + 4 * lo);
    uint32_t f = t > 0 ? (uint32_t)(int32_t)t : 0; float frac = t - (float)(int32_t)f;
    if (f > n) { f = n; frac = 1.0f; }
    static const uint8_t none[64];
    const uint32_t ds = RW(H + od + 8 * lo) & 0x7FFF, ws = RW(H + 0x28);
    const uint8_t* C = ds ? need(J, ea + RW(H + od + 8 * lo + 4), ds, &fb) : none;     /* a still clip has no frame sets */
    if (!C) return fb;
    const uint8_t* wb = ws ? need(J, ea + RW(H + 0x34), ws, &fb) : NULL;               /* its weights: a byte a joint (up to 4), a byte a channel */
    if (ws && !wb) return fb;
    memcpy(o->j, J->rest, sizeof(jnt) * ((N + 3) & ~3u));
    memset(o->ch, 0, 4 * ((NU + 3) & ~3u));
    PR_AT(TC);
    if (ds && ds < 16) return FB_CLIP;
    if (!sample(o, H, hs, C, ds ? ds : sizeof none, n, f, frac)) return FB_CLIP;
    PR_ADD(18, TC);
    o->full = !ws && cJ == N && cU == NU;
    if (!ws) {
        memset(o->jw, 255, (N + 3) & ~3u); memset(o->cw, 255, (NU + 3) & ~3u);
    } else {
        const uint32_t c4 = (cJ + 3) & ~3u;
        memset(o->jw, 0, cJ); memset(o->cw, 0, cU);
        memcpy(o->jw, wb, ws < cJ ? ws : cJ);
        if (ws > c4) memcpy(o->cw, wb + c4, ws - c4 < cU ? ws - c4 : cU);
    }
    memset(o->jw + cJ, 0, N - cJ); memset(o->cw + cU, 0, NU - cU);
    for (uint32_t i = N; i & 3; i++) o->jw[i] = 255;                                   /* (what fills the last four) */
    for (uint32_t i = NU; i & 3; i++) o->cw[i] = 0;
    /* the rig's touches */
    switches(o, J->rig, J->rig_end);
    return after(J, e, o);
}
/* a slot of the blend stack: the pose of `tot` joints, the channels, the weights */
static int slot(const job* J, uint32_t d, pose* o)
{
    const uint32_t nj = (J->tot + 4) & ~3u, nu = (J->NU + 8) & ~3u;
    uint8_t* p = room_for(&t_slot[d], sizeof(jnt) * (nj + 1) + 4 * nu + nj + nu + 16);
    if (!p) return 0;
    o->j = (jnt*)p; o->ch = (float*)(p + sizeof(jnt) * (nj + 1)); o->jw = (uint8_t*)(o->ch + nu); o->cw = o->jw + nj;
    o->nj = J->N; o->nch = J->NU;
    return 1;
}
/* the result of child c in slot d */
static uint32_t tree(job* J, uint32_t c, uint32_t d, pose* o);
static uint32_t node(job* J, const uint8_t* e, uint32_t d, pose* o);
static uint32_t tree(job* J, uint32_t c, uint32_t d, pose* o)
{
    if (++J->seen > J->nl + J->nn || d >= MAX_LEAVES) return FB_TREE;
    const uint32_t i = c & 0x3FFF;
    if (c & 0x8000) {
        if (i >= J->nl) return FB_TREE;
        if (!slot(J, d, o)) return FB_MEM;
        PR_AT(TL);
        const uint32_t fb = leaf(J, J->cl + 16 * i, o);
        PR_ADD(19, TL);
        return fb;
    }
    if (!(c & 0x4000) || i >= J->nn) return FB_TREE;
    const uint8_t* e = J->cl + 16 * (J->nl + i);
    const uint32_t kind = RU(e);             /* 0: a mix; 1, 2: the right one as a layer on the left; 3, 4: all of it; 5, 6: all of it taken off */
    if (kind > 6) { J->nj->bad_op = kind; return FB_NODE; }
    const uint32_t fb = node(J, e, d, o);
    return fb ? fb : after(J, e, o);
}
static uint32_t node(job* J, const uint8_t* e, uint32_t d, pose* o)
{
    const float T = RF(e + 8); const uint32_t kind = RU(e);
    pose b; uint32_t fb;
    if (T == 1.0f && !kind) {            /* all of the right one, if it speaks for every joint: the left is not looked at */
        if ((fb = tree(J, RU(e + 4), d, o)) || o->full) return fb;
        if ((fb = tree(J, RU(e + 2), d + 1, &b))) return fb;
        PR_AT(TB);
        blend(&b, o, T, J->keep01);
        PR_ADD(20, TB);
        const room r = t_slot[d]; t_slot[d] = t_slot[d + 1]; t_slot[d + 1] = r;
        *o = b;
        return 0;
    }
    if ((fb = tree(J, RU(e + 2), d, o)) || (T == 0 && !kind && o->full)) return fb;
    if ((fb = tree(J, RU(e + 4), d + 1, &b))) return fb;
    PR_AT(TB);
    if (!kind) blend(o, &b, T, J->keep01);
    else layer(o, &b, T, kind > 4, kind > 2, J->keep01);
    PR_ADD(20, TB);
    return 0;
}

/* (one write is 16 KB at most) */
static void put_all(wws_njob* nj, uint32_t ea, const uint8_t* p, uint32_t n)
{
    for (; n > 0x4000; ea += 0x4000, p += 0x4000, n -= 0x4000) nj->put(nj, ea, p, 0x4000, NULL);
    nj->put(nj, ea, p, n, NULL);
}
static uint32_t run(wws_njob* nj)
{
    PR_AT(T0);
    job J = { .nj = nj }; uint32_t fb = 0;
    const wws_nbuf *rb = &nj->buf[1], *cb = &nj->buf[2]; const uint8_t* kp = nj->params;
    if (!rb->used || !rb->load || !cb->used || !cb->load || !kp || nj->params_len < 0xA0) return FB_BUF;
    /* the rig, where it lies; the command list and the steps' values one after the other (copied: steps keep notes in their values) */
    uint32_t rs = rb->size, end;
    const uint8_t* rig = J.rig = rb->list ? gather(&J, rb, &t_rig, &rs, &fb) : need(&J, rb->ea, rs, &fb);
    if (!rig) return fb;
    uint8_t* in = gather(&J, cb, &t_in, &end, &fb);
    if (!in) return fb;
    /* the rig */
    const uint32_t so = 4 + RU(rig + 4);
    if (rs < 0x40 || so + 0x30 > rs) return FB_RIG;
    const uint8_t* skel = rig + so;
    const uint32_t tot = J.tot = RU(rig), N = J.N = RU(rig + 2), NU = J.NU = RU(skel + 0x12), dpo = so + 0x18 + RW(skel + 0x18), ko = so + 0x2C + RW(skel + 0x2C);
    const uint32_t nl = J.nl = RU(kp + 0x8E), nn = J.nn = RU(kp + 0x8C);
    if (RW(skel) != 0x45533033 || !N || tot < N || tot > MAX_JOINTS || RU(skel + 0x10) != N || NU > 0x400 || dpo > rs || dpo + 48 * N > rs || ko > rs || ko + NU > rs) return FB_RIG;     /* "ES03" */
    if (!nl || nl > MAX_LEAVES || nn != nl - 1 || 16 * (nl + nn) > end) return FB_TREE;
    J.cl = in; J.keep01 = rig + ko; J.rig_end = rig + rs; J.in_end = in + end + 16; J.now = (int32_t)RW(kp + 0x30);
    J.touch_at = in + 16 * (nl + nn); J.touch = J.touch_at + RU(kp + 0x90);
    const uint8_t* ib = need(&J, RW(rig + 0x24), 48 * N, &fb);
    const uint8_t* more = tot > N ? need(&J, RW(rig + 0x20), 48 * (tot - N), &fb) : NULL;
    const uint32_t o4 = RW(kp + 0x80), o3 = RW(kp + 0x84), orec = RW(kp + 0x88), nrec = up16(4 * NU), nout = RU(kp + 0x98), nlist = RU(kp + 0x9A);
    if (fb) return fb;
    if ((o4 | o3 | orec) & 15) return FB_LIST;

    /* the clips */
    jnt* rest = (jnt*)room_for(&t_work, sizeof(jnt) * 2 * (MAX_JOINTS + 8));
    if (!rest) return FB_MEM;
    jnt* mp = rest + MAX_JOINTS + 8;
    memset(mp, 0, sizeof(jnt) * (tot + 8));
    for (uint32_t i = 0; i < 3 * N; i++) ((v4*)rest)[i] = RV(rig + dpo + 16 * i);
    for (uint32_t i = N; i & 3; i++) rest[i] = s_idj;
    J.rest = rest;
    PR_ADD(21, T0); PR_AT(T1);
    pose o;
    fb = tree(&J, nn ? 0x4000 | (nn - 1) : 0x8000, 0, &o);
    if (fb) return fb;
    for (uint32_t i = 0; i < 3 * (tot - N); i++) ((v4*)(o.j + N))[i] = RV(more + 16 * i);
    o.j[tot] = s_idj; o.ch[NU] = 0;                       /* the spare ones, for numbers out of range */
    PR_ADD(22, T1);

    /* the program */
    const uint32_t N8 = (N + 7) & ~7u;
    uint8_t* out = room_for(&t_out, 112 * N8 + 4 * VALUES);
    if (!out) return FB_MEM;
    uint8_t* vals = out + 112 * N8;                       /* what the steps hand back */
    const uint32_t s58 = 16 * (nl + nn) + RU(kp + 0x90) + RU(kp + 0x92), s5c = s58 + RU(kp + 0x94), s60 = s5c + RU(kp + 0x96);
    if (s60 + 8 * nlist > end + 16) return FB_LIST;
    const uint8_t* list = in + s60; uint32_t back = 0;    /* {bytes, address} of each piece; one after the other in vals */
    for (uint32_t k = 0; k < nlist; k++) {
        const uint32_t n = RW(list + 8 * k) & 0x7FFF;
        if (RW(list + 8 * k + 4) & 15 || (n > 15 && n & 15) || back + up16(n) > VALUES) return FB_LIST;
        back += up16(n);
    }
    memset(vals, 0, back > nout ? back : nout);
    /* the pieces start as the game's memory holds them (the job manager loads them into the SPU's buffer before the job): the steps
     * change some values, the rest goes back as it was, as on the PS3. A replay holds no such memory: there these jobs decline
     * (unreadable address). */
    for (uint32_t k = 0, at = 0; k < nlist; k++) {
        const uint32_t n = RW(list + 8 * k) & 0x7FFF;
        if (n) { const uint8_t* s = need(&J, RW(list + 8 * k + 4), n, &fb); if (!s) return fb; memcpy(vals + at, s, n); }
        at += up16(n);
    }
    anim A = { .lp = o.j, .mp = mp, .ch = o.ch, .nch = NU, .tot = tot, .N = N, .par = rig + 0x12 + RU(rig + 0x12), .comp = rig + 0x16 + RU(rig + 0x16),
               .refi = RU(rig + 0x14) ? rig + 0x14 + RU(rig + 0x14) : NULL, .refq = RU(rig + 8) ? rig + 8 + RU(rig + 8) : NULL, .pairs = rig + 6 + RU(rig + 6),
               .root = RM(kp + 0x40), .now = J.now, .sp = RU(kp + 0x94) ? in + s58 : NULL, .b1 = in + s5c, .b2 = vals, .count = 0xFFFFFFFF,
               .rig_end = rig + rs, .b1_end = in + end + 16, .b2_end = vals + 4 * VALUES };
    if (!in_rig(&A, A.par, 2 * tot) || !in_rig(&A, A.comp, (tot + 7) / 8) || (A.refi && !in_rig(&A, A.refi, tot))) return FB_RIG;
    for (int i = 0; i < 3; i++) A.root.r[i] = xyz0(A.root.r[i]);
    A.root.r[3] = one3(A.root.r[3]);
    const uint8_t* p = rig + 16 + RU(rig + 16);
    /* Cole's Amp aim (job218_aim.h): only while it is held or blending out, only on his rig */
    const int guns = pc_guns_awake() && gun_is_cole(&A);       /* (guns) job218_gun.h: the same place in the program */
    gun_pose gun_now = { 0 };
    const int maybe = !guns && amp_aim_maybe(), hmode = maybe && hand_on();
    const amp_rig* hr = hmode ? hand_rig(&A) : NULL;    /* "Cole with pistol": the gun always in his hand (job218_aim_hand.h) */
    const int cole = maybe && !hmode && aim_is_cole(&A);
    const float aim_w = cole ? amp_aim_weight(J.now) : 0.0f;
    const uint8_t* aim15 = NULL; int aim_done = 0, hand_ok = 0; aim_amp aim_out = { 0 };
    for (uint32_t k = 0;; k++) {
        if (k == 1024 || p >= A.rig_end) return FB_PROG;
        const uint32_t op = p[0];
        if (!op) break;
        const uint32_t len = in_rig(&A, p, 8) ? op_len(p) : 0;
        if (!len || !in_rig(&A, p, len)) { nj->bad_op = op; return FB_PROG; }
        PR_AT(TS);
        const uint8_t* step = p;
        p = s_ops[op](&A, p);
        PR_ADD(op, TS);
        if (A.bad) { nj->bad_op = op; return FB_PROG; }
        if (aim_w > 0 || hr || guns) {
            if (op == 15 && !aim15) aim15 = step;
            else if (op == 3 && aim15 && !aim_done) {
                if (guns) gun_pose_layer(&A, aim15, ib, &gun_now);
                else if (hr) hand_ok = aim_hand_pose(&A, hr); else aim_layer(&A, aim15, ib, rest, aim_w, &aim_out);
                aim_done = 1;
            }
        }
    }
    if (hr) { if (hand_ok || !aim_done) aim_hand_place(&A, hr, aim_done); }
    else if (cole) aim_sheath(&A, &aim_out, ib, amp_aim_gun());
    if ((cole || hr) && amp_aim_nancheck()) amp_aim_count(aim_w > 0 || hr, !aim_finite(A.mp, N));
    if (guns) gun_done(&A, &gun_now, ib, o3);
    if (amp_aim_find()) aim_find(&A, aim_is_cole(&A));
    if (amp_aim_dump_on()) aim_dump(&A);

    /* the matrices: joint -> character -> world, and the skinning palette */
    PR_AT(T2);
    uint8_t *pal = out, *world = out + 48 * N8;
    const int gun = maybe && amp_aim_gun() && aim_is_amp(&A);
    if (gun) aim_gun_root(&A);
    matrices(mp, N, &A.root, ib, world, pal);
    if (gun && aim_gun_hidden(&A)) aim_hide(pal, N);
    /* out: nothing can decline from here on */
    put_all(nj, o3, pal, 48 * N);
    if (orec && nrec) {
        /* the channels' rows; the places past the last channel keep what the game's memory holds (the job manager loads the
         * buffer before the job, so the SPU puts them back unchanged) */
        uint8_t rec[0x1000];
        const uint8_t* was = nj->read(nj, orec, nrec);
        if (was) memcpy(rec, was, nrec); else memset(rec, 0, nrec);
        for (uint32_t i = 0; i < NU; i++) { uint32_t v; memcpy(&v, &A.ch[i], 4); WW(rec + 4 * i, v); }
        nj->put(nj, orec, rec, nrec, NULL);
    }
    for (uint32_t k = 0, at = 0; k < nlist; k++) {
        const uint32_t n = RW(list + 8 * k) & 0x7FFF, ea = RW(list + 8 * k + 4);
        if (n) put_all(nj, ea, vals + at, n);
        at += up16(n);
    }
    put_all(nj, o4, world, 64 * N);
    PR_ADD(23, T2); PR_ADD(24, T0);
#ifdef J218_PROFILE
    if (++t_prn % 500 == 0) {
        static const char* const nm[] = { "clip", "leaf", "blend", "load", "tree", "out", "all" };
        for (int i = 0; i < 25; i++) if (t_pr[i]) { if (i < 18) fprintf(stderr, " op%d", i); else fprintf(stderr, " %s", nm[i - 18]); fprintf(stderr, " %.2f", (double)t_pr[i] / 1e3 / t_prn); }
        fprintf(stderr, "  [j218prof] kcycles a job, %u jobs\n", t_prn);
    }
#endif
    return 0;
}

static int run218(wws_njob* nj)
{
    const unsigned csr = _mm_getcsr();
    _mm_setcsr(J218_CSR);
    const uint32_t fb = run(nj);
    _mm_setcsr(csr);
    if (!fb) return 1;
    nj->fallback = fb;
    static unsigned said;
    if (!(said & fb)) {
        said |= fb; int i = 0; while (!(fb >> i & 1)) i++;
        const wws_nbuf *r = &nj->buf[1], *c = &nj->buf[2];
        fprintf(stderr, "[j218] an animation job the PC version does not know (%s; address 0x%08X, %u bytes, kind %X; rig %u%u%u %u bytes, list %u%u%u %u bytes): it runs translated\n",
                s_reasons[i], nj->bad_ea, nj->bad_size, nj->bad_op, r->used, r->load, r->list, r->size, c->used, c->load, c->list, c->size);
    }
    return 0;
}

const wws_nmod wws_nmod_218 = { 218, "skeletal animation", run218, NULL, s_reasons, 1u << 2 };
#if defined(J218_PUSHED)
#pragma clang attribute pop
#endif
