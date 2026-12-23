/* tests/gun_clip/cliptest.c -- an animation clip ("EA05") read by the game's own decoder without the game: the frame set
 * picked as job218.c leaf() picks it, sample() of job218_clip.h over a rig's rest pose, and a rig's program (job218_ops.h,
 * the steps that need the game's values skip themselves) run on a pose. Built as a library by tools/gun_clip_preview.py.
 * No game data in here. A pose is a joint after another of 12 floats {qx qy qz qw, x y z 1, sx sy sz 1}.
 *   int rig_rest(D, DN, h, out): the rig at h (the game's header 0x30 before "ES03"): its joints (out: tot of them, the
 *     animated ones first, rest pose) -> tot, or -1 = not a rig.
 *   int clip_sample(D, DN, h, t, N, rest, out): the clip at h at time t (frames) over `rest` (N joints) -> out. 1 = done,
 *     0 = not a clip sample() takes, -1 = not a clip.
 *   int rig_pose(D, DN, h, locals, out): the rig at h, its N animated joints' locals given, the others its own; the program
 *     run; out: tot joints against the character's root. 1 = done and every value finite, 2 = a value not finite, -1 = not a rig. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <immintrin.h>
#include "job218_clip.h"

#if defined(_WIN32)
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif
#define MAXJ 1024u

typedef struct { const uint8_t* rig; uint32_t tot, N, NU, dpo, mo; } rig_t;
static int rig_at(const uint8_t* D, size_t DN, uint32_t h, rig_t* r)
{
    if ((size_t)h + 0x40 > DN) return 0;
    r->rig = D + h;
    const uint32_t so = 4 + RU(r->rig + 4);
    if ((size_t)h + so + 0x30 > DN || RW(r->rig + so) != 0x45533033) return 0;     /* "ES03" */
    const uint8_t* skel = r->rig + so;
    r->tot = RU(r->rig); r->N = RU(r->rig + 2); r->NU = RU(skel + 0x12); r->dpo = so + 0x18 + RW(skel + 0x18); r->mo = RW(r->rig + 0x20);
    return r->N && r->tot >= r->N && r->tot < MAXJ && (size_t)h + r->dpo + 48 * r->N <= DN && (size_t)r->mo + 48 * (r->tot - r->N) <= DN;
}
static void rest_of(const uint8_t* D, const rig_t* r, jnt* lp)
{
    for (uint32_t i = 0; i < 3 * r->N; i++) ((v4*)lp)[i] = RV(r->rig + r->dpo + 16 * i);
    for (uint32_t i = 0; i < 3 * (r->tot - r->N); i++) ((v4*)(lp + r->N))[i] = RV(D + r->mo + 16 * i);
}
EXPORT int rig_rest(const uint8_t* D, size_t DN, uint32_t h, float* out)
{
    static jnt lp[MAXJ + 8]; rig_t r;
    if (!rig_at(D, DN, h, &r)) return -1;
    rest_of(D, &r, lp);
    memcpy(out, lp, sizeof(jnt) * r.tot);
    return (int)r.tot;
}
EXPORT int clip_sample(const uint8_t* D, size_t DN, uint32_t h, float t, uint32_t N, const float* rest, float* out)
{
    static jnt j[MAXJ + 8]; static float ch[0x1008]; static const uint8_t none[64];
    if ((size_t)h + 0x60 > DN || N >= MAXJ) return -1;
    const uint8_t* H = D + h;
    const uint32_t hs = DN - h > 0x100000 ? 0x100000 : (uint32_t)(DN - h);
    const uint32_t cJ = RU(H + 0xE), sets = RU(H + 0x12), od = 0x38 + RW(H + 0x38), oi = 0x3C + RW(H + 0x3C);
    if (RW(H) != 0x45413035) return -1;     /* "EA05" */
    if (cJ > N || !sets || od + 8 * sets > hs || oi + 4 * sets > hs) return 0;
    /* as leaf(): the frame set that holds the time, the frame in it and how far past it */
    t *= RF(H + 8);
    t = t > 0 ? (t < 65535.0f ? t : 65535.0f) : 0;
    const uint32_t frame = (uint32_t)(int32_t)t;
    uint32_t lo = 0, hi = sets - 1;
    while (hi > lo + 1) { const uint32_t mid = (lo + hi) >> 1; if (RU(H + oi + 4 * mid) > frame) hi = mid; else lo = mid; }
    const uint32_t n = RU(H + oi + 4 * lo + 2);
    t -= (float)(int32_t)RU(H + oi + 4 * lo);
    uint32_t f = t > 0 ? (uint32_t)(int32_t)t : 0; float frac = t - (float)(int32_t)f;
    if (f > n) { f = n; frac = 1.0f; }
    const uint32_t ds = RW(H + od + 8 * lo) & 0x7FFF;
    const uint8_t* C = ds ? H + RW(H + od + 8 * lo + 4) : none;
    if (ds && (ds < 16 || C < D || (size_t)(C - D) + ds > DN)) return 0;
    memcpy(j, rest, sizeof(jnt) * N);
    j[N] = s_idj;
    memset(ch, 0, sizeof ch);
    const pose o = { j, ch, NULL, NULL, N, 0x1000, 0 };
    if (!sample(&o, H, hs, C, ds ? ds : sizeof none, n, f, frac)) return 0;
    memcpy(out, j, sizeof(jnt) * N);
    return 1;
}
static int finite_all(const jnt* p, uint32_t n)
{
    const float* f = (const float*)p;
    for (uint32_t i = 0; i < 12 * n; i++) if (!isfinite(f[i])) return 0;
    return 1;
}
EXPORT int rig_pose(const uint8_t* D, size_t DN, uint32_t h, const float* locals, float* out)
{
    static jnt lp[MAXJ + 8], mp[MAXJ + 8]; static float ch[0x404]; static uint8_t vals[0x10000]; rig_t r;
    if (!rig_at(D, DN, h, &r) || r.NU > 0x400) return -1;
    memset(lp, 0, sizeof lp); memset(mp, 0, sizeof mp); memset(ch, 0, sizeof ch);
    rest_of(D, &r, lp);
    memcpy(lp, locals, sizeof(jnt) * r.N);
    lp[r.tot] = s_idj;
    const uint8_t* rig = r.rig;
    anim A = { .lp = lp, .mp = mp, .ch = ch, .nch = r.NU, .tot = r.tot, .N = r.N, .par = rig + 0x12 + RU(rig + 0x12), .comp = rig + 0x16 + RU(rig + 0x16),
               .refi = RU(rig + 0x14) ? rig + 0x14 + RU(rig + 0x14) : NULL, .refq = RU(rig + 8) ? rig + 8 + RU(rig + 8) : NULL, .pairs = rig + 6 + RU(rig + 6),
               .now = 0, .sp = NULL, .b1 = vals, .b2 = vals, .count = 0xFFFFFFFF, .rig_end = D + DN, .b1_end = vals + sizeof vals, .b2_end = vals + sizeof vals };
    A.root.r[0] = _mm_setr_ps(1, 0, 0, 0); A.root.r[1] = _mm_setr_ps(0, 1, 0, 0); A.root.r[2] = _mm_setr_ps(0, 0, 1, 0); A.root.r[3] = _mm_setr_ps(0, 0, 0, 1);
    if (!in_rig(&A, A.par, 2 * r.tot) || !in_rig(&A, A.comp, (r.tot + 7) / 8)) return -1;
    const uint8_t* p = rig + 16 + RU(rig + 16);
    for (uint32_t k = 0; k < 1024 && in_rig(&A, p, 8); k++) {
        const uint32_t op = p[0];
        if (!op || op >= 18 || !s_ops[op]) break;
        p = s_ops[op](&A, p);
        if (A.bad) return -1;
    }
    memcpy(out, mp, sizeof(jnt) * r.tot);
    return finite_all(mp, r.tot) ? 1 : 2;
}
