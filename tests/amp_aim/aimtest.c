/* tests/amp_aim/aimtest.c -- Cole's Amp aim (engine/libs/spurs/native_jobs/job218_aim.h) without the game: his rig from
 * the player's own model file, its rest pose, his rig program (the steps that need the game's values skip themselves, as
 * they do when the game sends none) and the aim layer at the place job218.c runs it. Built as a library by
 * tools/amp_aim_preview.py, which also draws the result. No game data in here.
 *   int aim_preview(data, size, rig, w, poison, out): the model file's bytes, the rig's offset in them, the aim's weight;
 *   poison 1 = a value not finite in the joints before the layer, 2 = one inside the layer (the chest's bind matrix).
 *   Writes `path`: a line a joint {number, parent, x y z, qx qy qz qw} of the character's space. Returns 1 = Cole's rig and
 *   every value finite, 2 = Cole's rig with a value not finite, 0 = another rig (written without the layer), -1 = not a rig. */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <immintrin.h>
#define J218_TLS
typedef struct { uint8_t* p; size_t n; } room;
static uint8_t* room_for(room* r, size_t n) { if (r->n < n) { free(r->p); r->p = (uint8_t*)calloc(1, n); r->n = r->p ? n : 0; } return r->p; }
#include "job218_ops.h"
#include "job218_aim.h"
int cellPad_amp_aim_held(void) { return 0; }
unsigned long long ps3_ms_now(void) { return 0; }

#if defined(_WIN32)
#define EXPORT __declspec(dllexport)
#else
#define EXPORT __attribute__((visibility("default")))
#endif
/* a moving Cole for the live part's test (tests/amp_aim/motion_test.py): the job's time and his place, turned about z */
static int32_t s_now; static float s_rx, s_ry, s_ryaw;
EXPORT void aim_set_motion(int32_t now, float x, float y, float yaw_deg) { s_now = now; s_rx = x; s_ry = y; s_ryaw = yaw_deg; }
EXPORT float aim_live_stance(void) { return s_live.stance; }
/* clip mode (job218_aim_clip.h): the pose's clip settings and the aim's pitch set for a test (clips: 0 / 1, slot -1 = by speed) */
EXPORT void aim_clip_cfg(float clips, float set, float slot, float pitch)
{
    amp_pose* P = (amp_pose*)amp_aim_pose();
    P->clips = clips; P->clip_set = set; P->clip_slot = slot; P->aim_pitch = pitch;
}
EXPORT int aim_clip_have(void) { return amp_aim_clips() != NULL; }
/* what the clip mode aimed at last: 1 = it ran; o: the left hand's place on the gun (3; 0 0 0 one-handed), the gun's hold
 * in the fist (3), the muzzle's way (3) */
EXPORT int aim_clip_debug(float* o)
{
    if (!s_clip_dbg.have) return 0;
    float b[4];
    _mm_storeu_ps(b, s_clip_dbg.left); memcpy(o, b, 12);
    _mm_storeu_ps(b, s_clip_dbg.hold); memcpy(o + 3, b, 12);
    _mm_storeu_ps(b, s_clip_dbg.tip); memcpy(o + 6, b, 12);
    s_clip_dbg.have = 0;
    return 1;
}
/* a pose of the game's own animation as the start (tests/amp_aim/hand_test.py: a clip sampled by tests/gun_clip/cliptest.c
 * over the rig's rest pose): N joints' locals, 12 floats each; NULL = the rest pose. The rest handed to the layer stays the rig's */
static const float* s_locals; static int s_locals_n;
EXPORT void aim_set_locals(const float* lp, int n) { s_locals = lp; s_locals_n = n; }
EXPORT int aim_preview(const uint8_t* D, size_t DN, uint32_t h, float w, int poison, const char* path)
{
    static jnt lp[AIM_MAXJ + 8], mp[AIM_MAXJ + 8]; static float ch[0x404]; static uint8_t vals[0x10000], ibc[48 * AIM_MAXJ];
    if (h + 0x40 > DN) return -1;
    const uint8_t* rig = D + h;
    const uint32_t so = 4 + RU(rig + 4);
    if (h + so + 0x30 > DN || RW(rig + so) != 0x45533033) return -1;     /* "ES03" */
    const uint8_t* skel = rig + so;
    const uint32_t tot = RU(rig), N = RU(rig + 2), NU = RU(skel + 0x12), dpo = so + 0x18 + RW(skel + 0x18);
    const uint32_t mo = RW(rig + 0x20), io = RW(rig + 0x24);
    if (!N || tot < N || tot > AIM_MAXJ || NU > 0x400 || h + dpo + 48 * N > DN || mo + 48 * (tot - N) > DN || io + 48 * N > DN) return -1;
    memset(lp, 0, sizeof lp); memset(mp, 0, sizeof mp); memset(ch, 0, sizeof ch);
    for (uint32_t i = 0; i < 3 * N; i++) ((v4*)lp)[i] = RV(rig + dpo + 16 * i);
    for (uint32_t i = 0; i < 3 * (tot - N); i++) ((v4*)(lp + N))[i] = RV(D + mo + 16 * i);
    lp[tot] = s_idj;
    static jnt rest[AIM_MAXJ + 8];
    memcpy(rest, lp, sizeof(jnt) * N);                   /* the rig's rest pose, as job218.c hands it to the layer */
    if (s_locals && s_locals_n == (int)N) memcpy(lp, s_locals, sizeof(jnt) * N);
    memcpy(ibc, D + io, 48 * N);
    if (poison == 2 && N > AIM_CHEST) memset(ibc + 48 * AIM_CHEST, 0xFF, 48);
    anim A = { .lp = lp, .mp = mp, .ch = ch, .nch = NU, .tot = tot, .N = N, .par = rig + 0x12 + RU(rig + 0x12), .comp = rig + 0x16 + RU(rig + 0x16),
               .refi = RU(rig + 0x14) ? rig + 0x14 + RU(rig + 0x14) : NULL, .refq = RU(rig + 8) ? rig + 8 + RU(rig + 8) : NULL, .pairs = rig + 6 + RU(rig + 6),
               .now = s_now, .sp = NULL, .b1 = vals, .b2 = vals, .count = 0xFFFFFFFF, .rig_end = D + DN, .b1_end = vals + sizeof vals, .b2_end = vals + sizeof vals };
    {
        const float c = cosf(s_ryaw * 0.0174532925f), s = sinf(s_ryaw * 0.0174532925f);
        A.root.r[0] = _mm_setr_ps(c, s, 0, 0); A.root.r[1] = _mm_setr_ps(-s, c, 0, 0); A.root.r[2] = _mm_setr_ps(0, 0, 1, 0); A.root.r[3] = _mm_setr_ps(s_rx, s_ry, 0, 1);
    }
    if (!in_rig(&A, A.par, 2 * tot) || !in_rig(&A, A.comp, (tot + 7) / 8)) return -1;
    const int cole = aim_is_cole(&A);
    const amp_rig* hr = hand_on() ? hand_rig(&A) : NULL;   /* "Cole with pistol", as job218.c */
    const uint8_t* p = rig + 16 + RU(rig + 16); const uint8_t* p15 = NULL; int done = 0, hand_ok = 0; aim_amp out = { 0 };
    for (uint32_t k = 0; k < 1024 && in_rig(&A, p, 8); k++) {
        const uint32_t op = p[0];
        if (!op || op >= 18 || !s_ops[op]) break;
        const uint8_t* st = p;
        p = s_ops[op](&A, p);
        if (A.bad) return -1;
        if (!cole && !hr) continue;
        if (op == 15 && !p15) p15 = st;
        else if (op == 3 && p15 && !done) {
            done = 1;
            const v4 was = lp[40].t;
            if (poison == 1) lp[40].t = _mm_set1_ps(NAN);
            if (hr) hand_ok = aim_hand_pose(&A, hr);
            else aim_layer(&A, p15, ibc, rest, w, &out);
            if (poison == 1) lp[40].t = was;
        }
    }
    if (hr) { if (hand_ok || !done) aim_hand_place(&A, hr, done); }
    else if (cole && !hand_on()) aim_sheath(&A, &out, ibc, amp_aim_gun());
    FILE* f = fopen(path, "w");
    if (!f) return -1;
    for (uint32_t i = 0; i < tot; i++) {
        float t[4], q[4]; _mm_storeu_ps(t, mp[i].t); _mm_storeu_ps(q, mp[i].q);
        fprintf(f, "%u %d %.4f %.4f %.4f %.5f %.5f %.5f %.5f\n", i, parent(&A, (int32_t)i), t[0], t[1], t[2], q[0], q[1], q[2], q[3]);
    }
    fclose(f);
    return cole && aim_finite(mp, tot) && aim_finite(lp, tot) ? 1 : cole ? 2 : 0;
}
