/*
 * pose_system.c -- the characters' poses without the PS3's job 218 (track C1c; the evaluator: pc_pose.h). PS3_PC_POSE_HOST.
 * Title knowledge for the v1.04 EBOOT.
 *
 * What went: a job descriptor a character, its lists copied into the jobs' ring, a transfer list over the copies, the SPU's load
 * of all of it into 256 KB of its own, a program looked up step by step for joints nobody can see.
 *
 * What is here: main notes a character's lists in a request (pose_image.h, ~2 KB) when its pose is due (inf2_pose_rate.c says
 * when), and goes on. The pool's threads take requests until none is left (pc_batch.c: one standing batch, no job each). Main
 * takes some too when it has nothing else to do: where it asked whether an animation's job is done (0x38ABF8, by 0x32F24 and the
 * world tick) and where it slept until one is.
 *
 * A pose is final at the start of the scene walk 0x2E7BEC, which hands every character's palette to the renderer: whatever is
 * still out is finished there first. That is also the moment between two frames when the evaluator throws old things away.
 *
 * What the evaluator does not take (it says so before it writes anything: a step it does not know, a number that is none, an
 * address with nothing behind it) goes to job 218's PC function, called as a function on the same bytes. If that says no too, the
 * character keeps its last pose, moved with its root, for this one frame; a rig with a step nobody knows, or that fails again and
 * again, belongs to the job from then on.
 *
 * NaN: the SPU has neither NaN nor infinity (a word of all ones is a large number there); an x86 has both. Every number that
 * comes in is checked where it is read (pose_eval.c: bad3, the steps' data), every matrix that goes out is clean (clean4).
 *
 *   PS3_PC_POSE_HOST   1 (default) as above; 0 = the job a character, as before, whole; 2 = the check: the job does the pose, the
 *                      evaluator makes the same one (all joints, nothing shared) into memory of its own beforehand, and the two are
 *                      compared when the job is done: "[pose-check]" lines
 *   PS3_PC_POSE_LOD    1 (default); 0 = all joints at every distance
 *   PS3_PC_POSE_SHARE  1 (default); 0 = far people who play the same clips at the same moment do not share a pose
 *   PS3_PC_POSE_BAKE_MB  the room for unpacked clips (default: 1/256 of the RAM, 32 .. 128 MB); 0 = none are unpacked
 * Off by itself: with the old half-rate cut (it holds the job's kick), with PS3_NATIVE_CULL without 218, in a lift without the
 * hook slots. One "[pose-host]" line every 30 s.
 */
#include "../../../runtime/ppu/ppu_context.h"
#include "../../../runtime/platform/win32_compat.h"
#include "../../../runtime/platform/host_place.h"
#include "../../../include/ps3emu/ppu_hooks.h"
#include "../../../include/ps3emu/ps3_cpu.h"
#include "../../../include/ps3emu/pc_phys_host.h"
#include "../../../include/ps3emu/pc_pose_host.h"
#include "../../../include/ps3emu/pc_stats.h"
#include "../../spurs/wws_njob.h"
#include "../inf2_worldclock.h"
#include "../pc_gun_model.h"
#include "pose_image.h"

#include <emmintrin.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#ifndef _WIN32
#include <unistd.h>
#endif

extern uint8_t* vm_base;
unsigned long long ps3_ms_now(void);
int inf2_dlogic_half_on(void);                        /* inf2_dlogic.c: the old half-rate cut is on */
float vk_postfx_render_scale(void) __attribute__((weak));        /* 1 = 720 lines */
extern void (*volatile inf2_dlogic_help)(uint32_t mgr, uint32_t token);
extern void (*volatile inf2_dlogic_idle_wait)(uint32_t mgr, uint32_t token);
extern volatile uint64_t inf2_dlogic_help_jobs;

pp_count g_pp_count;
int g_pp_lod = 1, g_pp_share = 1, g_pp_bake = 1;

#define MANAGERS_AT 0x0099F698u
#define CAMERA_AT 0x00AA12A0u
#define PLAIN_CSR 0x9FC0u
#define CAP 512u                                      /* a power of two; the crowd has ~50 a frame */

typedef uint32_t __attribute__((aligned(1))) ps_u32u;
static inline uint32_t R32(uint32_t ea) { return __builtin_bswap32(*(volatile const ps_u32u*)(vm_base + ea)); }
static inline float RF(uint32_t ea) { const uint32_t v = R32(ea); float f; memcpy(&f, &v, 4); return f; }
static inline uint8_t R8(uint32_t ea) { return *(volatile const uint8_t*)(vm_base + ea); }
static inline uint32_t R16(uint32_t ea) { return (uint32_t)R8(ea) << 8 | R8(ea + 1u); }
static inline int gok(uint32_t ea) { return ea >= 0x10000u && ea < 0xF0000000u; }
#define ADD(x, n) __atomic_add_fetch(&(x), (n), __ATOMIC_RELAXED)

/* ---- the requests: a ring; main fills it, anybody may take one ------------------------------------------------------------- */
enum { FREE = 0, QUEUED = 1, TAKEN = 2, DONE = 3 };
typedef struct request {
    volatile uint32_t state;
    uint32_t number;                                  /* 24 bits */
    uint32_t owner, rig, rig_size, was;               /* was: the palette record before this one */
    float px;                                         /* dots a centimetre (0: all joints) */
    uint16_t npin, pin[PP_MAX_PINS];
    pi_note note;
} request;
static request* s_ring;
static volatile uint32_t s_in, s_front, s_out;        /* the next number; none queued below; not done yet */
static volatile uint32_t s_moved, s_asleep;           /* goes up with every one done; main sleeps on it */
static int s_mode;
static const pp_api* s_api;
static const pc_phys_host* s_pool;
static uint32_t s_batch, s_tickets;
static pc_pose_host s_table;

enum { N_FULL, N_LISTS, N_RIG, N_N };                 /* why the job has to do one */
static uint64_t s_kicked, s_by_main, s_no[N_N], s_waits;
static volatile uint64_t s_why[8], s_as_job, s_held;
static uint32_t s_frame;
#include "pose_odd.h"
static SRWLOCK s_odd_lock = SRWLOCK_INIT;
static uint32_t rig_sign(uint32_t rig) { uint32_t h = 2166136261u; for (uint32_t i = 0; i < 0x40u; i += 4u) h = (h ^ R32(rig + i)) * 16777619u; return h; }
static int rig_is_out(uint32_t rig) { return odd_is_out(rig, s_frame, rig_sign); }
static void rig_failed(uint32_t rig, int why, uint32_t reasons)
{
    const uint32_t more = why == PP_NO_RIG || why == PP_NO_STEP ? ODD_MOST : 1u;
    AcquireSRWLockExclusive(&s_odd_lock);
    const int was = odd_failed(rig, rig_sign(rig), s_frame, more);
    ReleaseSRWLockExclusive(&s_odd_lock);
    if (!was || (was > 0 && (uint32_t)was < ODD_MOST && (uint32_t)was + more >= ODD_MOST))
        fprintf(stderr, "[pose-host] a pose neither the evaluator (%d) nor job 218's PC function (%X) can make: rig 0x%08X%s\n", why, reasons, rig,
                (uint32_t)was + more >= ODD_MOST ? " goes back to the job" : ", its last pose stays for this frame");
}

/* ---- the evaluator's view of the game's memory ------------------------------------------------------------------------------ */
static const uint8_t* game_read(void* me, uint32_t ea, uint32_t n) { wws_njob* nj = (wws_njob*)me; return nj->read(nj, ea, n); }
static void game_write(void* me, uint32_t ea, const uint8_t* p, uint32_t n) { wws_njob* nj = (wws_njob*)me; nj->put(nj, ea, p, n, NULL); }

/* job 218's PC function on the same block, which it finds behind a one-piece list at addresses the game has nothing at */
#define OWN_LIST 0x100u
#define OWN_BLOCK 0x200u
typedef struct { wws_njob nj; const uint8_t* (*game)(wws_njob*, uint32_t, uint32_t); const uint8_t* block; uint32_t bytes; uint8_t list[16]; } as_job;
static const uint8_t* job_read(wws_njob* nj, uint32_t ea, uint32_t n)
{
    as_job* j = (as_job*)nj;                          /* (nj is its first member) */
    if (ea >= PI_OWN) return j->game(nj, ea, n);
    if (ea >= OWN_BLOCK) return ea - OWN_BLOCK + n <= j->bytes + 16u ? j->block + (ea - OWN_BLOCK) : NULL;
    return ea == OWN_LIST && n <= 8u ? j->list : NULL;
}
static int run_as_job(const request* r, const uint8_t* block, uint32_t bytes, uint32_t* reasons)
{
    const wws_nmod* m = wws_nmod_find(218);
    if (!m) return 0;
    as_job j;
    memset(&j, 0, sizeof j);
    wws_njob_services(&j.nj);
    j.game = j.nj.read; j.nj.read = job_read; j.block = block; j.bytes = bytes;
    pi_w32(j.list, bytes); pi_w32(j.list + 4, OWN_BLOCK);
    j.nj.module = 218; j.nj.spu = ~0u; j.nj.params = r->note.kp; j.nj.params_len = sizeof r->note.kp;
    j.nj.buf[1].used = j.nj.buf[1].load = 1; j.nj.buf[1].ea = r->rig; j.nj.buf[1].size = r->rig_size;
    j.nj.buf[2].used = j.nj.buf[2].load = j.nj.buf[2].list = 1; j.nj.buf[2].ea = OWN_LIST; j.nj.buf[2].size = 8;
    const int ok = m->run(&j.nj);
    *reasons = j.nj.fallback;
    return ok;
}

/* ---- one request -------------------------------------------------------------------------------------------------------------- */
static uint8_t* my_block(void)
{
#if defined(_WIN32)
    static __declspec(thread) uint8_t* t;
#else
    static __thread uint8_t* t;
#endif
#if defined(_WIN32)
    if (!t) t = (uint8_t*)_aligned_malloc(PI_BLOCK + 128, 64);
#else
    if (!t) t = (uint8_t*)aligned_alloc(64, (PI_BLOCK + 128 + 63) & ~(size_t)63);
#endif
    return t;
}
static int ask(const request* r, uint8_t* block, const pp_io* io, pp_req* q, uint32_t* bytes)
{
    *bytes = pi_block(&r->note, io, block);
    if (!*bytes) return PP_NO_ADDR;
    const int no = pi_request(&r->note, block, *bytes, r->rig, r->rig_size, q);
    if (no) return no;
    q->px_per_cm = r->px;
    q->npin = r->npin;
    memcpy(q->pin, r->pin, sizeof q->pin);
    return PP_OK;
}
/* nobody can make this one: the last pose, moved with the root */
static void hold(const request* r, const pp_io* io, pp_req* q)
{
    const uint8_t *rig = io->read(io->me, r->rig, 4), *was = io->read(io->me, r->was, 0x60);
    if (!rig || !was) return;
    const uint32_t n = 48u * pi_r16(rig + 2), old = pi_r32(was + 0x48);
    const uint8_t* p = n ? io->read(io->me, old, n) : NULL;
    if (!p) return;
    memset(q, 0, offsetof(pp_req, leaf));
    q->rig = r->rig; q->rig_size = r->rig_size; q->rigid = 1;
    for (int i = 0; i < 16; i++) { q->root[i] = pi_rf(r->note.kp + 0x40 + 4 * i); q->old_root[i] = pi_rf(was + 4 * i); }
    q->bones = pi_r32(r->note.kp + 0x80); q->palette = pi_r32(r->note.kp + 0x84);
    if (!io->read(io->me, q->palette, n) || (q->palette & 15u)) return;
    for (uint32_t at = 0; at < n; at += 0x4000u) io->write(io->me, q->palette + at, p + at, n - at < 0x4000u ? n - at : 0x4000u);
    if (!s_api->eval(q, io)) ADD(s_held, 1);
}
/* (guns) Cole, while a gun is chosen: job 218's PC function makes him, as the layer that puts the gun in his hand is a part of it
 * (spurs/native_jobs/job218_gun.h). By his rig's parent table (../pc_gun_model.h: he has two) */
int pc_guns_on(void);
static int cole_with_gun(const request* r, const pp_io* io)
{
    static int on = -1;
    if (__builtin_expect(on < 0, 0)) on = pc_guns_on();
    if (!on || r->rig_size < 0x400u) return 0;
    const uint8_t* rig = io->read(io->me, r->rig, 0x40);
    const pc_gun_rig* his = rig ? pc_gun_rig_of(pi_r16(rig), pi_r16(rig + 2)) : NULL;
    if (!his) return 0;
    const uint32_t at = 0x12u + pi_r16(rig + 0x12), n = 2u * his->joints;
    if (at + n > r->rig_size || !(rig = io->read(io->me, r->rig + at, n))) return 0;
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < n; i++) h = (h ^ rig[i]) * 16777619u;
    return h == his->parents;
}
static void make(request* r)
{
    const unsigned csr = _mm_getcsr();
    _mm_setcsr(PLAIN_CSR);
    wws_njob nj;
    memset(&nj, 0, sizeof nj);
    wws_njob_services(&nj);
    const pp_io io = { game_read, game_write, &nj };
    uint8_t* const block = my_block();
    pp_req q;
    uint32_t bytes = 0;
    int no = block ? PP_OK : PP_NO_MEM, done = 0;
    if (!no && cole_with_gun(r, &io)) {
        uint32_t why = 0;
        bytes = pi_block(&r->note, &io, block);
        done = bytes && run_as_job(r, block, bytes, &why);
    }
    if (!no && !done) no = ask(r, block, &io, &q, &bytes);
    if (!no && !done) no = s_api->eval(&q, &io);
    if (no) {
        ADD(s_why[no & 7], 1);
        uint32_t reasons = 0;
        bytes = block ? pi_block(&r->note, &io, block) : 0;       /* (the evaluator may have turned numbers in it) */
        if (bytes && run_as_job(r, block, bytes, &reasons)) ADD(s_as_job, 1);
        else { rig_failed(r->rig, no, reasons); hold(r, &io, &q); }
    }
    _mm_setcsr(csr);
    __atomic_store_n(&r->state, DONE, __ATOMIC_RELEASE);
    __atomic_sub_fetch(&s_out, 1, __ATOMIC_SEQ_CST);
    __atomic_add_fetch(&s_moved, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&s_asleep, __ATOMIC_SEQ_CST)) WakeByAddressAll((PVOID)&s_moved);
}
static int claim(request* r)
{
    uint32_t is = QUEUED;
    return __atomic_load_n(&r->state, __ATOMIC_RELAXED) == QUEUED && __atomic_compare_exchange_n(&r->state, &is, TAKEN, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
}
/* a pool thread, once for every request there is: the oldest that waits. Main may have been faster: then there is none */
static void pool_one(void* arg, uint32_t index)
{
    (void)arg; (void)index;
    uint32_t k = __atomic_load_n(&s_front, __ATOMIC_ACQUIRE);
    if (__atomic_load_n(&s_in, __ATOMIC_ACQUIRE) - k > CAP) k = s_in - CAP;
    for (; (int32_t)(__atomic_load_n(&s_in, __ATOMIC_ACQUIRE) - k) > 0; k++)
        if (claim(&s_ring[k & (CAP - 1u)])) { make(&s_ring[k & (CAP - 1u)]); return; }
}
/* main: the newest that waits (the pool comes from the other end). 1 = made one */
static int main_one(void)
{
    if (!__atomic_load_n(&s_out, __ATOMIC_ACQUIRE)) return 0;
    for (uint32_t k = s_in, n = 0; k != s_front && n < CAP; k--, n++) {
        request* r = &s_ring[(k - 1u) & (CAP - 1u)];
        if (claim(r)) { make(r); s_by_main++; return 1; }
    }
    return 0;
}
static request* of_token(uint32_t token)              /* NULL: done, its place is somebody else's already */
{
    request* r = &s_ring[token & (CAP - 1u)];
    return r->number == (token & 0xFFFFFFu) && __atomic_load_n(&r->state, __ATOMIC_ACQUIRE) != DONE ? r : NULL;
}
int pc_pose_host_out(uint32_t token) { return s_ring && of_token(token) != NULL; }
/* main asks: done? Its own first, if nobody has it, else another one: there is nothing else to do for whoever asks */
static int asked(uint32_t token)
{
    request* r = of_token(token);
    if (!r) return 1;
    if (claim(r)) { make(r); s_by_main++; return 1; }
    if (!main_one()) for (int i = 0; i < 8; i++) _mm_pause();
    return of_token(token) == NULL;
}
static void sleep_until_moved(uint32_t seen, DWORD ms)
{
    __atomic_add_fetch(&s_asleep, 1, __ATOMIC_SEQ_CST);
    if (__atomic_load_n(&s_moved, __ATOMIC_SEQ_CST) == seen) { s_waits++; WaitOnAddress((volatile VOID*)&s_moved, &seen, sizeof seen, ms); }
    __atomic_sub_fetch(&s_asleep, 1, __ATOMIC_SEQ_CST);
}
/* until one more is done (or this one is) */
static void wait_for(uint32_t token)
{
    const uint32_t seen = __atomic_load_n(&s_moved, __ATOMIC_SEQ_CST);
    if (!of_token(token) || main_one()) return;
    for (int spin = 0; spin < 400; spin++) { if (__atomic_load_n(&s_moved, __ATOMIC_ACQUIRE) != seen) return; _mm_pause(); }
    sleep_until_moved(seen, 1);
}
static void finish_all(void)
{
    while (__atomic_load_n(&s_out, __ATOMIC_ACQUIRE)) {
        const uint32_t seen = __atomic_load_n(&s_moved, __ATOMIC_SEQ_CST);
        if (main_one() || !__atomic_load_n(&s_out, __ATOMIC_ACQUIRE)) continue;
        for (int spin = 0; spin < 400 && __atomic_load_n(&s_moved, __ATOMIC_ACQUIRE) == seen; spin++) _mm_pause();
        if (__atomic_load_n(&s_moved, __ATOMIC_ACQUIRE) == seen) sleep_until_moved(seen, 1);
    }
    __atomic_store_n(&s_front, s_in, __ATOMIC_RELEASE);
}

/* ---- how big it is on the screen, and what hangs on it (main) ---------------------------------------------------------------- */
static struct { int ok; float eye[3], ahead[3], lines_per_tan; } s_cam;
static uint32_t s_cam_frame = ~0u;
static void look(void)
{
    s_cam_frame = s_frame;
    s_cam.ok = 0;
    const uint32_t cam = R32(CAMERA_AT);
    if (!gok(cam)) return;
    float sum = 0.0f;
    for (int k = 0; k < 3; k++) {
        s_cam.eye[k] = RF(cam + 0x89F0u + 4u * (uint32_t)k); s_cam.ahead[k] = RF(cam + 0x70u + 4u * (uint32_t)k);
        sum += fabsf(s_cam.eye[k]) + fabsf(s_cam.ahead[k]);
    }
    if (!(sum < 1.0e9f)) return;                      /* (a number that is none fails this too) */
    const float t = RF(cam + 0x2ACu), tan_half = t > 0.02f && t < 3.0f ? t : 0.36f;
    float lines = vk_postfx_render_scale ? 720.0f * vk_postfx_render_scale() : 1080.0f;
    if (!(lines >= 1080.0f)) lines = 1080.0f;         /* (a smaller picture is made larger again) */
    s_cam.lines_per_tan = 0.5f * lines / tan_half;
    s_cam.ok = 1;
}
/* dots a centimetre at the root's place; behind the camera too (its shadow may be in front). 0 = not known: all joints */
static float dots(uint32_t model, uint32_t record)
{
    if (s_cam_frame != s_frame) look();
    if (!s_cam.ok || !g_pp_lod) return 0.0f;
    float d2 = 0.0f;
    for (int k = 0; k < 3; k++) { const float d = RF(record + 0x30u + 4u * (uint32_t)k) - s_cam.eye[k]; d2 += d * d; }
    if (!(d2 < 1.0e14f)) return 0.0f;
    const float d = sqrtf(d2) - 200.0f;               /* (its nearest hand, not its feet) */
    if (d < 100.0f) return 0.0f;
    const float px = s_cam.lines_per_tan / d;
    return wc_tier(model) == 0 ? 2.0f * px : px;      /* whoever acts in every frame (fights, is aimed at) is made better than it looks */
}
/* the joints other objects hang on: children (+0x110, next +0x20) with +0x64 set, at joint +0x60. 0: too many of them */
static int pins(uint32_t model, request* r)
{
    uint32_t n = 0, most = 0;
    for (uint32_t c = R32(model + 0x110u); gok(c); c = R32(c + 0x20u)) {
        if (++most > 512u) return 0;
        if (!R8(c + 0x64u) || R32(c + 0x1Cu) != model) continue;
        const int32_t j = (int32_t)R32(c + 0x60u);
        if (j < 0 || j >= PP_MAX_JOINTS) continue;
        uint32_t i = 0;
        while (i < n && r->pin[i] != (uint16_t)j) i++;
        if (i < n) continue;
        if (n == PP_MAX_PINS) return 0;
        r->pin[n++] = (uint16_t)j;
    }
    r->npin = (uint16_t)n;
    return 1;
}

/* ---- the check: the evaluator's pose, kept until the job's is there ----------------------------------------------------------- */
typedef struct { uint32_t ea, n, at; } wrote;
typedef struct { uint32_t owner, bones, palette, rig, used, nw, over; wrote w[48]; uint8_t mem[176 * 1024]; } kept;
#define KEPT 96
static kept* s_kept[KEPT];
static struct { uint64_t poses, declined, nan_ours, nan_job, over, unkept, places; double worst, sum, axis, pal, back; } s_cmp;
static void keep(void* me, uint32_t ea, const uint8_t* p, uint32_t n)
{
    kept* k = (kept*)((void**)me)[1];
    if (k->nw == 48 || k->used + n > sizeof k->mem) { k->over = 1; return; }
    k->w[k->nw++] = (wrote){ ea, n, k->used };
    memcpy(k->mem + k->used, p, n);
    k->used += n;
}
static const uint8_t* keep_read(void* me, uint32_t ea, uint32_t n) { wws_njob* nj = (wws_njob*)((void**)me)[0]; return nj->read(nj, ea, n); }
static void check_make(request* r)
{
    kept* k = NULL;
    for (int i = 0; i < KEPT && !k; i++) {
        if (!s_kept[i]) s_kept[i] = (kept*)calloc(1, sizeof(kept));
        if (s_kept[i] && (!s_kept[i]->owner || s_kept[i]->owner == r->owner)) k = s_kept[i];
    }
    if (!k) { s_cmp.unkept++; return; }
    const unsigned csr = _mm_getcsr();
    _mm_setcsr(PLAIN_CSR);
    wws_njob nj;
    memset(&nj, 0, sizeof nj);
    wws_njob_services(&nj);
    void* me[2] = { &nj, k };
    const pp_io io = { keep_read, keep, me };
    uint8_t* const block = my_block();
    pp_req q;
    uint32_t bytes;
    k->owner = k->used = k->nw = k->over = 0;
    const int no = block ? ask(r, block, &io, &q, &bytes) : PP_NO_MEM;
    const int no2 = no ? no : s_api->eval(&q, &io);
    _mm_setcsr(csr);
    if (no2) { s_cmp.declined++; s_why[no2 & 7]++; return; }
    k->bones = q.bones; k->palette = q.palette; k->rig = r->rig;
    k->owner = r->owner;
}
static void check_done(uint32_t owner)
{
    kept* k = NULL;
    for (int i = 0; i < KEPT && !k; i++) if (s_kept[i] && s_kept[i]->owner == owner) k = s_kept[i];
    if (!k) return;
    k->owner = 0;
    if (k->over) { s_cmp.unkept++; return; }
    s_cmp.poses++;
    const uint32_t N = R16(k->rig + 2u);
    double most_off = 0.0;
    uint32_t joint = 0;
    for (uint32_t i = 0; i < k->nw; i++) {
        const wrote* w = &k->w[i];
        const int bones = w->ea >= k->bones && w->ea < k->bones + 64u * N, pal = !bones && k->palette && w->ea >= k->palette && w->ea < k->palette + 48u * N;
        for (uint32_t o = 0; o + 16u <= w->n; o += 16u) {
            float a[4], b[4];
            double d2 = 0.0, most = 0.0;
            int ours = 0, job = 0;
            for (int c = 0; c < 4; c++) {
                a[c] = pi_rf(k->mem + w->at + o + 4u * (uint32_t)c); b[c] = RF(w->ea + o + 4u * (uint32_t)c);
                if (!isfinite(a[c])) ours = 1;
                if (!isfinite(b[c])) job = 1;
                const double d = (double)a[c] - (double)b[c];
                d2 += d * d;
                if (fabs(d) > most) most = fabs(d);
            }
            if (bones || pal) { s_cmp.nan_ours += (uint64_t)ours; s_cmp.nan_job += (uint64_t)job; }
            if (ours || job) continue;                /* (what a step hands back may be words that are no floats) */
            if (bones && (w->ea + o - k->bones) % 64u == 48u) {
                const double d = sqrt(d2);
                s_cmp.places++; s_cmp.sum += d;
                if (d > most_off) { most_off = d; joint = (w->ea + o - k->bones) / 64u; }
            } else if (bones) { if (most > s_cmp.axis) s_cmp.axis = most; }
            else if (pal) { const double d = most / (1.0 + fabs((double)b[3])); if (d > s_cmp.pal) s_cmp.pal = d; }
            else if (fabs((double)b[0]) < 1.0e7 && most > s_cmp.back && most < 1.0e7) s_cmp.back = most;
        }
    }
    if (most_off > s_cmp.worst) s_cmp.worst = most_off;
    if (most_off > 0.5 && s_cmp.over++ < 40)
        fprintf(stderr, "[pose-check] owner 0x%08X rig 0x%08X: joint %u of %u is %.2f cm from the job's\n", owner, k->rig, joint, N, most_off);
}

/* ---- the module's two calls (main) --------------------------------------------------------------------------------------------- */
static int take(uint32_t jobs, uint32_t block, uint32_t list, uint32_t rig)
{
    if (!s_mode) return 0;
    request* r = &s_ring[s_in & (CAP - 1u)];
    const uint32_t is = __atomic_load_n(&r->state, __ATOMIC_ACQUIRE);
    if (is == QUEUED || is == TAKEN) { s_no[N_FULL]++; return 0; }
    if (!gok(jobs) || !gok(block) || !gok(list) || !gok(rig) || (rig & 15u) || rig_is_out(rig)) { s_no[N_RIG]++; return 0; }
    if (!pi_take(&r->note, vm_base, jobs, block, list)) { s_no[N_LISTS]++; return 0; }
    r->rig = rig;
    r->rig_size = (R16(rig + 0x1Cu) + 15u) & ~15u;    /* (the descriptor counts it in 16s) */
    return 1;
}
static uint32_t kick(uint32_t owner, uint32_t model, uint32_t record, uint32_t was, uint32_t bones, uint32_t palette, uint32_t channels)
{
    const uint32_t number = s_in;
    request* r = &s_ring[number & (CAP - 1u)];
    r->owner = owner; r->was = was;
    pi_params(&r->note, vm_base + record, bones, palette, channels);
    r->npin = 0;
    r->px = s_mode == 2 ? 0.0f : dots(model, record);
    if (r->px > 0.0f && r->px < PP_PX_FULL && !pins(model, r)) { r->npin = 0; r->px = 0.0f; }
    if (s_mode == 2) { check_make(r); return ~0u; }
    s_kicked++;
    if (!__atomic_load_n(&s_out, __ATOMIC_ACQUIRE)) __atomic_store_n(&s_front, number, __ATOMIC_RELEASE);        /* nobody waits: who looks for work starts here */
    r->number = number & 0xFFFFFFu;
    __atomic_add_fetch(&s_out, 1, __ATOMIC_SEQ_CST);
    __atomic_store_n(&r->state, QUEUED, __ATOMIC_RELEASE);
    __atomic_store_n(&s_in, number + 1u, __ATOMIC_RELEASE);
    if (!s_batch && s_pool->threads()) { s_batch = s_pool->begin(pool_one, NULL, 0); s_tickets = 0; }
    if (s_batch) s_pool->grow(s_batch, ++s_tickets);
    return PC_POSE_SLOT << 24 | (number & 0xFFFFFFu);
}
const pc_pose_host* pc_pose_host_table(void) { s_table.size = sizeof s_table; s_table.take = take; s_table.kick = kick; return &s_table; }

/* ---- the clips unpacked in the background ---------------------------------------------------------------------------------------- */
static SRWLOCK s_still = SRWLOCK_INIT;                /* held while a clip is unpacked: nothing old is thrown away then */
static volatile uint32_t s_bell;
static uint64_t s_bake_room, s_asks_seen;
static DWORD WINAPI bake_main(LPVOID arg)
{
    (void)arg;
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    ps3_host_place_self(PS3_PLACE_OTHER);
    wws_njob nj;
    memset(&nj, 0, sizeof nj);
    wws_njob_services(&nj);
    const pp_io io = { game_read, game_write, &nj };
    for (;;) {
        uint32_t seen = __atomic_load_n(&s_bell, __ATOMIC_ACQUIRE);
        int more;
        do {
            AcquireSRWLockExclusive(&s_still);
            more = s_api->bake_one(&io);
            ReleaseSRWLockExclusive(&s_still);
        } while (more);
        if (__atomic_load_n(&s_bell, __ATOMIC_ACQUIRE) == seen) WaitOnAddress((volatile VOID*)&s_bell, &seen, sizeof seen, INFINITE);
    }
    return 0;
}

/* ---- the frame's seam, the report ------------------------------------------------------------------------------------------------ */
static void report(void)
{
    static unsigned long long next;
    static pp_count l;
    static uint64_t lk, lm, lw, lj, lh, ln[N_N];
    if (s_frame & 63u) return;
    const unsigned long long t = ps3_ms_now();
    if (!next) { next = t + 30000ull; return; }
    if (t < next) return;
    next = t + 30000ull;
    if (s_mode == 2) {
        fprintf(stderr, "[pose-check] %llu poses against the job's: joints' places worst %.3f cm, mean %.5f; axes %.5f; palettes %.5f; handed back %.4f; over half a cm %llu; numbers that are none: ours %llu, "
                "the job's %llu; not taken %llu, not made %llu, no room %llu\n", (unsigned long long)s_cmp.poses, s_cmp.worst, s_cmp.places ? s_cmp.sum / (double)s_cmp.places : 0.0, s_cmp.axis, s_cmp.pal, s_cmp.back,
                (unsigned long long)s_cmp.over, (unsigned long long)s_cmp.nan_ours, (unsigned long long)s_cmp.nan_job, (unsigned long long)(s_no[N_FULL] + s_no[N_LISTS] + s_no[N_RIG]),
                (unsigned long long)s_cmp.declined, (unsigned long long)s_cmp.unkept);
        return;
    }
    const pp_count g = g_pp_count;
#define D(f) (unsigned long long)(g.f - l.f)
    fprintf(stderr, "[pose-host] 30s: %llu poses (%llu by main), joints %llu of %llu, clips %llu of %llu, shared %llu; by detail %llu %llu %llu %llu %llu; unpacked %llu clips (%.1f MB); slept %llu times; "
            "to the job: %llu full, %llu odd lists, %llu rigs; not taken by the evaluator %llu (as job 218: %llu, held: %llu)\n", (unsigned long long)(s_kicked - lk), (unsigned long long)(s_by_main - lm),
            D(joints), D(joints_all), D(leaves), D(leaves_all), D(shared), D(lod[0]), D(lod[1]), D(lod[2]), D(lod[3]), D(lod[4]), D(bakes), (double)g.bake_bytes / 1048576.0, (unsigned long long)(s_waits - lw),
            (unsigned long long)(s_no[N_FULL] - ln[N_FULL]), (unsigned long long)(s_no[N_LISTS] - ln[N_LISTS]), (unsigned long long)(s_no[N_RIG] - ln[N_RIG]), D(declined), (unsigned long long)(s_as_job - lj),
            (unsigned long long)(s_held - lh));
#undef D
    l = g; lk = s_kicked; lm = s_by_main; lw = s_waits; lj = s_as_job; lh = s_held;
    memcpy(ln, s_no, sizeof ln);
}
/* pc_stats.h: what this frame did */
enum { ST_MADE, ST_JOB, ST_SHARED, ST_JOINTS, ST_CLIPS, ST_BAKES, ST_HELD, ST_ROWS };
static const struct { const char *name, *what; } s_st_row[ST_ROWS] = {
    { "poses without a job", "poses worked out by the PC's own code from the game's lists" },
    { "poses left to a job", "poses the PC's own code did not take" },
    { "poses shared", "far characters who took another one's pose" },
    { "joints worked out", "joints of those poses, after the far ones' small joints are left out" },
    { "clips sampled", "animation clips read for those poses" },
    { "clips unpacked", "animation clips unpacked ahead for quick reading" },
    { "poses held", "characters that kept their last pose because nothing could make the new one" },
};
static uint64_t *s_st[ST_ROWS], s_st_was[ST_ROWS];
static void stats_frame(void)
{
    const uint64_t now[ST_ROWS] = { s_kicked, s_no[N_FULL] + s_no[N_LISTS] + s_no[N_RIG], g_pp_count.shared, g_pp_count.joints, g_pp_count.leaves, g_pp_count.bakes, s_held };
    for (int i = 0; i < ST_ROWS; i++) { pc_stat_add(s_st[i], now[i] - s_st_was[i]); s_st_was[i] = now[i]; }
}
/* the switches of it that can change while it runs (PS3_PC_POSE_HOST itself: at the next start, poses may be on their way) */
static void set_lod(int on) { __atomic_store_n(&g_pp_lod, on != 0, __ATOMIC_RELAXED); }
static void set_share(int on) { __atomic_store_n(&g_pp_share, on != 0, __ATOMIC_RELAXED); }

static void between_frames(void)
{
    static uint32_t made;
    finish_all();
    s_frame++;
    if (s_mode == 1) stats_frame();
    if (made != s_in || s_mode == 2) {
        made = s_in;
        if (TryAcquireSRWLockExclusive(&s_still)) { s_api->quiet(s_frame, s_bake_room); ReleaseSRWLockExclusive(&s_still); }
        const uint64_t asks = __atomic_load_n(&g_pp_count.asks, __ATOMIC_ACQUIRE);
        if (asks != s_asks_seen) { s_asks_seen = asks; __atomic_add_fetch(&s_bell, 1, __ATOMIC_RELEASE); WakeByAddressSingle((PVOID)&s_bell); }
    }
    report();
}

/* ---- the hooks ------------------------------------------------------------------------------------------------------------------- */
static ppu_hook_fn s_was_test, s_was_wait, s_was_walk;
static void (*s_was_help)(uint32_t, uint32_t);
static void (*s_was_idle)(uint32_t, uint32_t);
static inline void go_on(ppu_hook_fn was, ppu_context* c, ppu_hook_body body) { if (was) was(c, body); else ppu_hook_call(c, body); }
static inline int mine(uint32_t mgr, uint32_t tok) { return mgr == R32(MANAGERS_AT) + 384u * (uint32_t)(int32_t)(int8_t)PC_POSE_SLOT && R8(tok) == PC_POSE_SLOT; }

/* 0x38ABF8 (r3 manager, r4 -> token): 1 = done */
static void hook_test(ppu_context* c, ppu_hook_body body)
{
    const uint32_t tok = (uint32_t)c->gpr[4];
    if (s_mode == 1 && mine((uint32_t)c->gpr[3], tok)) { c->gpr[3] = (uint32_t)asked(R32(tok)); return; }
    go_on(s_was_test, c, body);
    if (s_mode == 2 && c->thread_id == 1 && (uint8_t)c->gpr[3]) check_done(tok - 0x610u);
}
/* 0x38B43C the same, waits; then the token says "nothing is out" */
static void hook_wait(ppu_context* c, ppu_hook_body body)
{
    const uint32_t tok = (uint32_t)c->gpr[4];
    if (s_mode == 1 && mine((uint32_t)c->gpr[3], tok)) {
        const uint32_t token = R32(tok);
        while (!asked(token)) wait_for(token);
        vm_base[tok] = 0xFF;
        c->gpr[3] = 1;
        return;
    }
    go_on(s_was_wait, c, body);
}
/* 0x2E7BEC the scene walk: from here on the palettes are read */
static void hook_walk(ppu_context* c, ppu_hook_body body)
{
    if (c->thread_id == 1) between_frames();
    go_on(s_was_walk, c, body);
}
/* the world tick's two seams (inf2_dlogic.c): it has only waiting left */
static void help(uint32_t mgr, uint32_t tok)
{
    if (mine(mgr, tok)) { if (main_one()) inf2_dlogic_help_jobs++; return; }
    if (s_was_help) s_was_help(mgr, tok);
}
static void idle(uint32_t mgr, uint32_t tok)
{
    if (mine(mgr, tok)) { wait_for(R32(tok)); return; }
    if (s_was_idle) s_was_idle(mgr, tok);
}

static int number_of(const char* name, int usual) { const char* e = getenv(name); return e && *e ? atoi(e) : usual; }
static uint64_t ram_mb(void)
{
#ifdef _WIN32
    MEMORYSTATUSEX m; m.dwLength = sizeof m;
    return GlobalMemoryStatusEx(&m) ? (uint64_t)m.ullTotalPhys >> 20 : 0;
#else
    const long p = sysconf(_SC_PHYS_PAGES), s = sysconf(_SC_PAGE_SIZE);
    return p > 0 && s > 0 ? (uint64_t)p * (uint64_t)s >> 20 : 0;
#endif
}
/* called once by inf2_dlogic_install, after the runner's hooks (its constructor) and after pcb_install: on 0x2E7BEC this one has
 * to come before pc_skin_walk, which looks at every palette */
void pc_pose_host_install(void)
{
    static int done;
    if (done) return;
    done = 1;
    const int want = number_of("PS3_PC_POSE_HOST", 1);
    s_pool = pc_phys_host_table();
    const char* off = want <= 0 ? "PS3_PC_POSE_HOST=0" : inf2_dlogic_half_on() ? "PS3_CRIT_HALFANIM has the poses"
                    : !wws_nmod_enabled(218) || !wws_nmod_find(218) ? "PS3_NATIVE_CULL leaves job 218 to the translated code"
                    : !ppu_hook_exists(0x0038ABF8u) || !ppu_hook_exists(0x0038B43Cu) || !ppu_hook_exists(0x002E7BECu) ? "this lift has no hook slots for it" : NULL;
    if (!off && !(s_ring = (request*)calloc(CAP, sizeof(request)))) off = "no memory";
    pc_switch_add("PS3_PC_POSE_HOST", "People", "poses worked out without a job", !off, NULL);
    if (off) { fprintf(stderr, "[pose-host] off (%s): a job a pose\n", off); return; }
    s_api = ps3_cpu_has_v3() ? &pp_api_v3 : ps3_cpu_get()->avx ? &pp_api_avx : &pp_api_v2;
    const uint64_t ram = ram_mb();
    const int mb = number_of("PS3_PC_POSE_BAKE_MB", ram ? (int)(ram / 256u < 32u ? 32u : ram / 256u > 128u ? 128u : ram / 256u) : 32);
    s_bake_room = (uint64_t)(mb > 0 ? mb : 0) << 20;
    g_pp_bake = mb > 0;
    g_pp_lod = want < 2 && number_of("PS3_PC_POSE_LOD", 1) != 0;
    g_pp_share = want < 2 && number_of("PS3_PC_POSE_SHARE", 1) != 0;
    if (g_pp_bake) {
        const HANDLE h = CreateThread(NULL, 1u << 20, bake_main, NULL, STACK_SIZE_PARAM_IS_A_RESERVATION, NULL);
        if (h) CloseHandle(h); else g_pp_bake = 0;
    }
    s_was_test = ppu_hook_get(0x0038ABF8u); ppu_hook_set(0x0038ABF8u, hook_test);
    s_was_wait = ppu_hook_get(0x0038B43Cu); ppu_hook_set(0x0038B43Cu, hook_wait);
    s_was_walk = ppu_hook_get(0x002E7BECu); ppu_hook_set(0x002E7BECu, hook_walk);
    s_was_help = inf2_dlogic_help; inf2_dlogic_help = help;
    s_was_idle = inf2_dlogic_idle_wait; inf2_dlogic_idle_wait = idle;
    s_mode = want > 1 ? 2 : 1;
    for (int i = 0; i < ST_ROWS; i++) s_st[i] = pc_stat_slot("People", s_st_row[i].name, s_st_row[i].what, PC_STAT_COUNT);
    if (s_mode == 1) {
        pc_switch_add("PS3_PC_POSE_LOD", "People", "far characters are posed with fewer joints", g_pp_lod, set_lod);
        pc_switch_add("PS3_PC_POSE_SHARE", "People", "far characters in the same step share a pose", g_pp_share, set_share);
    }
    __atomic_store_n(&s_table.mode, (uint32_t)s_mode, __ATOMIC_RELEASE);
    fprintf(stderr, "[pose-host] %s (PS3_PC_POSE_HOST=%d): %s, detail by distance %d, shared %d, unpacked clips %d MB\n",
            s_mode == 2 ? "the check: job 218 makes the poses, the evaluator's are compared with them" : "poses without a job", s_mode,
            s_api == &pp_api_v3 ? "AVX2" : s_api == &pp_api_avx ? "AVX" : "SSE4.1", g_pp_lod, g_pp_share, mb);
}
