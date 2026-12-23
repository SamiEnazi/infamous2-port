/* pc_shadow_filter.h -- which shadow casters a kept map holds already, draw by draw (pc/shadow2, track R2b).
 *
 * The game culls its casters itself, for this frame's receivers and with its occluders (jobs 210 and 208), whatever kind
 * of frame a cascade has. This is the one question the two jobs then ask for each draw that passed: does it have to be
 * drawn? So a frame of a kept map draws a part of what the game's own frame would draw, never more, and never lacks a
 * caster the game's own frame has.
 *
 *   PSH_STATIC  a draw of an object that moves is left out; every other one is drawn and noted: the map holds it now
 *   PSH_HOLD    a noted draw is left out, everything else is drawn (an object that moves always, noted or not)
 *
 * A draw is {its 16-byte entry, its instance}, both 16-byte aligned guest addresses: 28 bits each, and 8 bits that say
 * which map it was noted for, so that a new map does not have to clear the table.
 *
 * pc_shadow.c writes the first block on the game's main thread before it starts a view's jobs; the jobs (several at once)
 * only read it, note draws and add to the counts. Plain C, no guest memory: tests/test_pc_shadow_filter.c. */
#ifndef PC_SHADOW_FILTER_H
#define PC_SHADOW_FILTER_H
#include <stdint.h>
#include <string.h>

enum { PSF_DRAWS = 32768, PSF_MOVING = 4096, PSF_LONGEST = 64 };
enum { PSF_OFF = 0, PSF_NOTE = 2, PSF_LEAVE = 3 };          /* PSH_STATIC, PSH_HOLD (pc_shadow_sched.h) */

typedef struct { uint32_t drawn, kept, moving, extra; } psf_count;
/* drawn: let through. kept: left out, the map holds them. moving: left out, they move. extra: of drawn, those that do not
 * move and that the map does not hold (HOLD) */
typedef struct {
    volatile uint32_t kind, view, id;                       /* id: the view's number in this frame (view +0x8868) */
    uint32_t gen;                                           /* 1..255: the map the notes are for */
    uint32_t moving[PSF_MOVING]; uint32_t n_moving;         /* instances, open addressing, 0 = free */
    volatile uint32_t jobs, done, unfiltered;               /* unfiltered: a job drew without asking (the SPU's own code) */
    volatile uint32_t lost;                                 /* draws there was no room to note: drawn again, not wrong */
    psf_count sum;
    volatile uint64_t draw[PSF_DRAWS];
} psf_view;

static inline uint32_t psf_mix(uint64_t k) { k *= 0x9E3779B97F4A7C15ull; return (uint32_t)(k >> 40); }

/* ---- the main thread, before the view's jobs start ---- */
static inline void psf_new_map(psf_view* f)                 /* nothing noted */
{
    if (++f->gen > 255u) { memset((void*)f->draw, 0, sizeof f->draw); f->gen = 1; }
}
static inline void psf_moving_none(psf_view* f) { if (f->n_moving) memset(f->moving, 0, sizeof f->moving); f->n_moving = 0; }
static inline int psf_moving_add(psf_view* f, uint32_t inst)        /* 0 = no room */
{
    if (!inst) return 1;
    if (f->n_moving >= PSF_MOVING / 2) return 0;
    uint32_t h = psf_mix(inst) & (PSF_MOVING - 1);
    while (f->moving[h]) { if (f->moving[h] == inst) return 1; h = (h + 1) & (PSF_MOVING - 1); }
    f->moving[h] = inst; f->n_moving++;
    return 1;
}
static inline void psf_arm(psf_view* f, uint32_t view, uint32_t id, uint32_t kind)
{
    f->jobs = f->done = f->unfiltered = f->lost = 0;
    memset(&f->sum, 0, sizeof f->sum);
    f->view = view; f->id = id;
    __atomic_store_n(&f->kind, kind, __ATOMIC_RELEASE);
}
static inline void psf_disarm(psf_view* f) { __atomic_store_n(&f->kind, PSF_OFF, __ATOMIC_RELEASE); }

/* ---- the jobs ---- */
static inline int psf_moves(const psf_view* f, uint32_t inst)
{
    if (!f->n_moving) return 0;
    for (uint32_t h = psf_mix(inst) & (PSF_MOVING - 1); f->moving[h]; h = (h + 1) & (PSF_MOVING - 1)) if (f->moving[h] == inst) return 1;
    return 0;
}
static inline uint64_t psf_key(const psf_view* f, uint32_t entry, uint32_t inst)    /* 0 = cannot be noted */
{
    if ((entry | inst) & 15u || !entry) return 0;
    return (uint64_t)f->gen << 56 | (uint64_t)(inst >> 4) << 28 | entry >> 4;
}
static inline int psf_noted(const psf_view* f, uint64_t key)
{
    uint32_t h = psf_mix(key & 0x00FFFFFFFFFFFFFFull) & (PSF_DRAWS - 1);
    for (int n = 0; n < PSF_LONGEST; n++, h = (h + 1) & (PSF_DRAWS - 1)) {
        const uint64_t v = __atomic_load_n(&f->draw[h], __ATOMIC_RELAXED);
        if (v == key) return 1;
        if (v >> 56 != key >> 56) return 0;                 /* free, or a note of an older map: the same */
    }
    return 0;
}
static inline int psf_note(psf_view* f, uint64_t key)       /* 0 = no room near its place */
{
    uint32_t h = psf_mix(key & 0x00FFFFFFFFFFFFFFull) & (PSF_DRAWS - 1);
    for (int n = 0; n < PSF_LONGEST; n++, h = (h + 1) & (PSF_DRAWS - 1)) {
        uint64_t v = __atomic_load_n(&f->draw[h], __ATOMIC_RELAXED);
        while (v != key && v >> 56 != key >> 56)
            if (__atomic_compare_exchange_n(&f->draw[h], &v, key, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED)) return 1;
        if (v == key) return 1;
    }
    return 0;
}
/* one draw that passed the game's own tests: 1 = leave it out */
static inline int psf_draw(psf_view* f, uint32_t kind, uint32_t entry, uint32_t inst, psf_count* n)
{
    const uint64_t key = psf_key(f, entry, inst);
    if (kind == PSF_NOTE) {
        if (psf_moves(f, inst)) { n->moving++; return 1; }
        if (!key || !psf_note(f, key)) __atomic_add_fetch(&f->lost, 1u, __ATOMIC_RELAXED);
        n->drawn++;
        return 0;
    }
    n->drawn++;
    if (psf_moves(f, inst)) return 0;
    if (key && psf_noted(f, key)) { n->drawn--; n->kept++; return 1; }
    n->extra++;
    return 0;
}
/* a job of this view starts: its filter and the kind, or NULL = the view has none (the two kept maps' are in f[2]) */
static inline psf_view* psf_job(psf_view f[2], uint32_t view, uint32_t id, int cannot, uint32_t* kind)
{
    for (int k = 0; k < 2; k++) {
        const uint32_t what = __atomic_load_n(&f[k].kind, __ATOMIC_ACQUIRE);
        if (what == PSF_OFF || f[k].view != view || !view) continue;
        if (cannot || f[k].id != id) { __atomic_add_fetch(&f[k].unfiltered, 1u, __ATOMIC_RELAXED); return NULL; }
        __atomic_add_fetch(&f[k].jobs, 1u, __ATOMIC_RELAXED);
        *kind = what;
        return &f[k];
    }
    return NULL;
}
/* it ends; wrote = 0: it gave up, the SPU's own code does it all again and asks nobody */
static inline void psf_job_end(psf_view* f, const psf_count* n, int wrote)
{
    if (!f) return;
    if (!wrote) __atomic_add_fetch(&f->unfiltered, 1u, __ATOMIC_RELAXED);
    else {
        __atomic_add_fetch(&f->sum.drawn, n->drawn, __ATOMIC_RELAXED);   __atomic_add_fetch(&f->sum.kept, n->kept, __ATOMIC_RELAXED);
        __atomic_add_fetch(&f->sum.moving, n->moving, __ATOMIC_RELAXED); __atomic_add_fetch(&f->sum.extra, n->extra, __ATOMIC_RELAXED);
    }
    __atomic_add_fetch(&f->done, 1u, __ATOMIC_RELEASE);
}
/* a job gave up before it knew whose it was: it may have been one of these */
static inline void psf_job_unknown(psf_view f[2])
{
    for (int k = 0; k < 2; k++)
        if (__atomic_load_n(&f[k].kind, __ATOMIC_ACQUIRE) != PSF_OFF) __atomic_add_fetch(&f[k].unfiltered, 1u, __ATOMIC_RELAXED);
}
extern psf_view g_psf[2];                                   /* the middle, the far map (native_jobs/job210.c) */
#endif
