/* inf2_fx_seam.h -- what the PC effects (inf2_arcs.c lightning, inf2_trails.c trails and streaks) share where they touch the
 * still translated game: guest memory, calls, the effects' camera block, and a table from a node's address in the game to its
 * PC state. Included by those files only; every one has its own statics. */
#ifndef INF2_FX_SEAM_H
#define INF2_FX_SEAM_H
#include "../../runtime/ppu/ppu_context.h"
#include "../../include/ps3emu/ppu_hooks.h"
#include "../../include/ps3emu/ps3_pcr.h"
#include "pc_arc_sim.h"

#include <stdio.h>
#include <stdlib.h>

extern uint8_t* vm_base;
void* ps3_module_ppu_fn(uint32_t guest_addr);
void ppu_lean_st8(uint32_t ea, uint8_t v);
void ppu_lean_st32(uint32_t ea, uint32_t v);
extern unsigned char g_ppu_st_pmap[1u << 20];
void ppu_store_pm_recheck(uint32_t ea, uint32_t n);

int inf2_arcs_draw(ppu_context* c, uint32_t id);        /* inf2_arcs.c: a draw of record id into the command buffer; 0 = no room */

#define TOC      0x009DB730u
#define FX_FRAME 0x00A7FB10u            /* the camera block of the effects' step */
#define FX_MAN   0x00A7FA80u            /* +0x1D0 the light grid */
#define P_GCM    0x009A98A4u            /* -> -> the command buffer's context */

typedef uint32_t __attribute__((aligned(1))) u32u;
static inline uint32_t R32(uint32_t ea) { return __builtin_bswap32(*(volatile const u32u*)(vm_base + ea)); }
static inline uint32_t R16(uint32_t ea) { return (uint32_t)vm_base[ea] << 8 | vm_base[ea + 1u]; }
static inline uint32_t R8(uint32_t ea) { return *(volatile const uint8_t*)(vm_base + ea); }
static inline float RF(uint32_t ea) { return ab_f(vm_base + ea); }
static inline av3 RV(uint32_t ea) { return ab_v3(vm_base + ea); }
static inline int pm_fast(uint32_t ea) { return __atomic_load_n(&g_ppu_st_pmap[ea >> 12], __ATOMIC_RELAXED) == 1u; }
static inline void W32(uint32_t ea, uint32_t v)
{
    if (__builtin_expect(pm_fast(ea), 1)) {
        *(volatile u32u*)(vm_base + ea) = __builtin_bswap32(v);
        __atomic_signal_fence(__ATOMIC_SEQ_CST);
        if (__builtin_expect(!pm_fast(ea), 0)) ppu_store_pm_recheck(ea, 4);
        return;
    }
    ppu_lean_st32(ea, v);
}
static inline void WF(uint32_t ea, float f) { uint32_t v; memcpy(&v, &f, 4); W32(ea, v); }
static inline void WV(uint32_t ea, av3 v) { WF(ea, v.x); WF(ea + 4u, v.y); WF(ea + 8u, v.z); }
static inline int gptr(uint32_t a) { return a >= 0x10000u && a < 0xD0000000u && !(a & 3u); }

/* ---- calls into the game. A callee keeps what the ABI says it keeps; the caller's frame gives it a place for its link word
 * and us 0x180 bytes to pass things in ---- */
#define FRAME 0x200u
static uint32_t frame_in(ppu_context* c)                    /* -> the scratch (16-aligned) */
{
    const uint32_t old = (uint32_t)c->gpr[1], sp = (old - FRAME) & ~15u;
    W32(sp, 0); W32(sp + 4u, old);
    c->gpr[1] = sp;
    return sp + 0x80u;
}
static uint32_t gcall(ppu_context* c, uint32_t fn, uint32_t a, uint32_t b, uint32_t d)
{
    static uint32_t addr[16]; static ppu_hook_body body[16];
    ppu_hook_body f = NULL;
    for (int i = 0; i < 16; i++) {
        if (addr[i] == fn) { f = body[i]; break; }
        if (!addr[i]) { f = (ppu_hook_body)ps3_module_ppu_fn(fn); if (f) { body[i] = f; addr[i] = fn; } break; }
    }
    if (!f) return 0;
    c->gpr[2] = TOC; c->gpr[3] = a; c->gpr[4] = b; c->gpr[5] = d;
    ppu_hook_call(c, f);
    return (uint32_t)c->gpr[3];
}

/* a call through a descriptor (a virtual function) */
static uint32_t gcall_desc(ppu_context* c, uint32_t desc, uint32_t a)
{
    const ppu_hook_body f = gptr(desc) ? (ppu_hook_body)ps3_module_ppu_fn(R32(desc)) : NULL;
    if (!f) return 0;
    c->gpr[2] = R32(desc + 4u); c->gpr[3] = a;
    ppu_hook_call(c, f);
    c->gpr[2] = TOC;
    return (uint32_t)c->gpr[3];
}

/* ---- the nodes, by their address in the game ---- */
#define NTAB 8192u                                          /* a power of two; the game's pool grows, so does ours (by chunks) */
typedef struct { uint32_t ea, seen; void* n; } fx_slot;
typedef struct {
    fx_slot  tab[NTAB];
    void*    spare[NTAB]; uint32_t nspare, nused;
    uint32_t frame, at;                                     /* frames of the effects' clock */
    size_t   size;
    int    (*made)(void* n);                                /* a new node's own memory, ahead; NULL = none */
    int      busy;                                          /* the draw may be on another thread than the step */
} fx_table;
static inline void fx_lock(fx_table* t) { while (__atomic_exchange_n(&t->busy, 1, __ATOMIC_ACQUIRE)) __builtin_ia32_pause(); }
static inline void fx_unlock(fx_table* t) { __atomic_store_n(&t->busy, 0, __ATOMIC_RELEASE); }
static int fx_chunk(fx_table* t, uint32_t count)            /* made ahead: 64 at the start, 64 more whenever 16 are left */
{
    uint8_t* a = t->nspare + count <= NTAB ? (uint8_t*)calloc(count, t->size) : NULL;
    if (!a) return 0;
    for (uint32_t i = 0; i < count; i++) { if (t->made && !t->made(a + i * t->size)) return t->nspare != 0; t->spare[t->nspare++] = a + i * t->size; }
    return 1;
}
static inline uint32_t fx_home(uint32_t ea) { return (ea * 2654435761u) >> 19; }
static void* fx_find(fx_table* t, uint32_t ea)
{
    for (uint32_t i = fx_home(ea), k = 0; k < NTAB; k++, i = (i + 1u) & (NTAB - 1u)) {
        if (t->tab[i].ea == ea) { t->tab[i].seen = t->frame; return t->tab[i].n; }
        if (!t->tab[i].ea) return NULL;
    }
    return NULL;
}
static void fx_drop(fx_table* t, uint32_t i)                /* and close the gap it leaves in its run */
{
    t->spare[t->nspare++] = t->tab[i].n; t->nused--;
    for (uint32_t j = i;;) {
        t->tab[i].ea = 0; t->tab[i].n = NULL;
        for (;;) {
            j = (j + 1u) & (NTAB - 1u);
            if (!t->tab[j].ea) return;
            const uint32_t h = fx_home(t->tab[j].ea);
            if (((j - h) & (NTAB - 1u)) >= ((j - i) & (NTAB - 1u))) break;
        }
        t->tab[i] = t->tab[j]; i = j;
    }
}
static void* fx_get(fx_table* t, uint32_t ea)               /* the node's state, a spare one if it has none; NULL = no more */
{
    void* n = fx_find(t, ea);
    if (n) return n;
    if (t->nused >= NTAB / 2u) return NULL;
    if (t->nspare < 16u) (void)fx_chunk(t, 64);
    if (!t->nspare) return NULL;
    uint32_t i = fx_home(ea);
    while (t->tab[i].ea) i = (i + 1u) & (NTAB - 1u);
    t->tab[i].ea = ea; t->tab[i].seen = t->frame; t->nused++;
    return t->tab[i].n = t->spare[--t->nspare];
}
/* nodes the game freed on its own ways (an emitter taken away): nobody asked for them in 240 frames; some are looked at each frame */
static void fx_sweep(fx_table* t)
{
    for (uint32_t k = 0; k < 64u; k++, t->at = (t->at + 1u) & (NTAB - 1u)) if (t->tab[t->at].ea && t->frame - t->tab[t->at].seen > 240u) fx_drop(t, t->at);
}

/* ---- the frame, decoded when it has changed ---- */
static arc_frame s_fr;
static int fx_frame(void)                                   /* 1 = a new one by the effects' clock */
{
    static uint8_t raw[0x140]; static uint32_t grid0, now0; static int have;
    const uint32_t grid = R32(FX_MAN + 0x1D0u);
    if (have && grid == grid0 && !memcmp(raw, vm_base + FX_FRAME, sizeof raw)) return 0;
    memcpy(raw, vm_base + FX_FRAME, sizeof raw); grid0 = grid;
    arc_frame_read(&s_fr, raw, gptr(grid) ? vm_base + grid : NULL);
    const int fresh = !have || s_fr.now != now0;
    have = 1; now0 = s_fr.now;
    return fresh;
}
#endif
