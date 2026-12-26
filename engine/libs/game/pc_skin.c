/* pc_skin.c -- a character's pose goes to the GPU once, and is blended there (include/ps3emu/pc_skin.h has the design,
 * pc_skin_core.h the rules and the memory). Title knowledge for the v1.04 EBOOT (PPU-41a7d047...).
 *
 * The game's side, as read from its code:
 *   pieces   are queued by job 204 from the lists the scene walk hands it (nearly all) and by 0x184170 on the main thread (r3 draw
 *            instance, r4 -> mesh). Instance +0x50 is the model, +4 its current palette; a mesh with bit 0x100 at +6 (and 0 at
 *            +0xC) is drawn with that. Any other piece brings a matrix of its own (descriptor word 3) and leaves in word 2
 *            whatever the descriptor held before.
 *   model    +0x11E which of its two palette records is current; +0x1F0 + 96 x i the records: the root matrix it was made
 *            with, +0x40 the model's transform count, +0x44 the game clock's ticks, +0x48 the matrices (48 bytes a bone,
 *            world space). Every new pose flips the records (0x32C04, 0x32BF14), so {record, count, ticks} names a pose;
 *            a move without a flip (0x32BF14, bit 0) writes them too. +0x14 -> +0x110 the skeleton, its bone count at +2.
 *            +0x1D8: not 0 = its pose comes from another object, not from its own animation (0x32C474 copies it).
 *            Classes 6..170 have these fields (what 0x32BF14 asks before it writes them); -1 at +0x40 = never filled.
 *   0x351738 the descriptors' pool changes halves (two halves; job object 0xA93E00: +0x504 the half, a record of
 *            128 bytes a half at +0x580: +8 how many descriptors it holds, +0xC where they are, 32 bytes each). It first waits until the jobs of the half before are done.
 *
 * WHEN IS A PALETTE FINAL? At the start of the scene walk (0x2E7BEC), where every character is looked at once (pc_skin_walk).
 *   - Pose jobs (218) are kicked by 0x32C04 only, from 0x32F24, from the ticks of the world's two tick lists; the world tick
 *     0x32E030 (the game's loop and ours, inf2_tick_run.h) goes on until each of them is done. One case is left: an object that
 *     leaves the lists while its job is out is not waited for. pose_out() asks for that job; its character is drawn from the
 *     game's palette in that frame, as in the game.
 *   - The other writers run on the main thread, in the tick and the phases and scripts around it: 0x32BF14 (it moved without
 *     a new pose, was teleported, or physics has it), 0x32C474 (a copy of another one's). None is called in the walk.
 *   - From then on it stays: the next pose goes into the other record. The workers copy a pose at its first piece in that
 *     frame; a pose no piece was drawn from is copied by the main thread when it becomes the one before ("saved late"): it is
 *     whole, in the record that has not been touched since (pose_save looks), so the blend starts from the right pose. */
#include "../../include/ps3emu/pc_stats.h"
#include "../../runtime/ppu/ppu_context.h"
#include "../../include/ps3emu/ppu_hooks.h"
#include "../../include/ps3emu/pc_skin.h"
#include "../../include/ps3emu/pc_pose_host.h"
#include "inf2_worldclock.h"
#include "pc_blend.h"                             /* (track W2a) the same blend for rigid parts and what is held; the rule for both */
#include "pc_skin_core.h"
#include "pc_fp.h"
#include "pc_gun_model.h"

#include <emmintrin.h>
#include <tmmintrin.h>
#include <stdio.h>

extern uint8_t* vm_base;
int pc_pose_host_out(uint32_t token) __attribute__((weak));        /* pose_system.c; absent in the tests here */
typedef uint32_t __attribute__((aligned(1))) sk_u32u;
static inline uint32_t R32(uint32_t ea) { return __builtin_bswap32(*(volatile const sk_u32u*)(vm_base + ea)); }
static inline uint32_t R16(uint32_t ea) { return (uint32_t)vm_base[ea] << 8 | vm_base[ea + 1u]; }
static inline float RF(uint32_t ea) { const uint32_t u = R32(ea); float f; memcpy(&f, &u, 4); return f; }
static inline int gok(uint32_t ea) { return ea >= 0x10000u && ea < 0xE0000000u; }

#define JOB2       0x00A93E00u
#define JOB2_HALF  (JOB2 + 0x504u)
#define JOB2_POOL(h) (JOB2 + 0x580u + 128u * (h))

static int s_on = -1;
int pc_skin_on(void)
{
    if (__builtin_expect(s_on < 0, 0)) { const char* e = getenv("PS3_PC_SKINPOSE"); s_on = !(e && *e == '0'); }
    return s_on;
}
uint32_t pc_skin_pool_bytes(void)
{
    const char* e = getenv("PS3_PC_SKINPOSE_MB");
    const int mb = e && *e ? atoi(e) : 24;
    return pc_skin_on() ? (uint32_t)(mb < 1 ? 1 : mb > 48 ? 48 : mb) << 20 : 0u;
}

/* ---- the memory ------------------------------------------------------------------------------------------------------ */
static psk_pool s_pool;                           /* main thread, except each pose's state */
static uint8_t* s_map;                            /* the GPU's */
static float*   s_ram;                            /* the same poses in ordinary memory */
static uint32_t s_row0;
static uint32_t s_place_ea[PC_SKIN_PLACES];      /* (first person) behind the pool: poses of its own; the palettes they were made from */
#define PLACES_BYTES (PC_SKIN_PLACES * 16u * PSK_UNIT)
static volatile uint32_t s_ready, s_wanted, s_done;   /* the renderer gave the memory; the mesh store asks for poses; frames finished */

static void touch_tables(void);
void pc_skin_pool(void* mapped, uint32_t first_row, uint32_t bytes)
{
    if (!mapped) { __atomic_store_n(&s_ready, 0u, __ATOMIC_RELEASE); return; }
    if (!pc_skin_on()) return;
    if (!s_ram) {
        s_ram = (float*)malloc(bytes);
        if (!s_ram || !psk_pool_init(&s_pool, bytes - PLACES_BYTES)) { free(s_ram); s_ram = NULL; return; }
        /* the memory is really there from now on, not page by page at the first characters */
        memset(s_ram, 0, bytes);
        touch_tables();
    }
    memset(mapped, 0, bytes);
    s_map = (uint8_t*)mapped; s_row0 = first_row;
    __atomic_store_n(&s_ready, 1u, __ATOMIC_RELEASE);
    fprintf(stderr, "[pc-skin] a character's pose is uploaded once and blended on the GPU (PS3_PC_SKINPOSE): %u MB for poses\n", bytes >> 20);
}
void pc_skin_frame_done(void) { __atomic_fetch_add(&s_done, 1u, __ATOMIC_RELEASE); }

/* ---- the counters (one line every 600 drawn frames) -------------------------------------------------------------------- */
enum { N_CHARS, N_BLEND, N_NEW, N_NOROOM, N_PIECES, N_MISS, N_COPIES, N_BYTES, N_BAD, N_SAVED, N_OUT, N_LOOKS, N_NOBODY, N_N };
static uint64_t s_n[N_N], s_why[PSK_S_N];
#define COUNT(i, v) __atomic_fetch_add(&s_n[i], (uint64_t)(v), __ATOMIC_RELAXED)
static uint32_t s_more_n;                         /* characters the world clock does not have */
/* pc_stats.h: what the counters above gained in this frame */
#define S_ROWS 6
static const struct { int n; const char *name, *what; } s_row[S_ROWS] = {
    { N_CHARS,  "characters drawn", "characters whose pose was followed for drawing" },
    { N_BLEND,  "characters smoothed", "characters drawn between their last two poses" },
    { N_PIECES, "pieces sharing a pose", "model pieces drawn from their character's one shared pose" },
    { N_MISS,   "pieces with their own pose", "model pieces drawn from the game's own copy of the bones" },
    { N_COPIES, "poses sent", "new poses copied to the graphics card" },
    { N_BYTES,  "pose bytes sent", "bytes of poses copied to the graphics card" },
};
static uint64_t* s_slot_of[S_ROWS];
static uint64_t s_sent[S_ROWS];
static void stats_frame(void)
{
    if (!s_slot_of[0]) return;
    for (int i = 0; i < S_ROWS; i++) {
        const uint64_t v = __atomic_load_n(&s_n[s_row[i].n], __ATOMIC_RELAXED);
        if (v > s_sent[i]) pc_stat_add(s_slot_of[i], v - s_sent[i]);
        s_sent[i] = v;
    }
}
static void report(void)
{
    const double f = 600.0;
    fprintf(stderr, "[pc-skin] a frame: %.1f characters followed, %.1f of them blended, %.1f new poses (%.1f KB copied), %.1f pieces drawn from them, %.1f from the game's palette"
            " | not on the clock: %u now, looked for %llu times, %llu palettes are nobody's | not blended: first seen %llu, other body %llu, driven %llu, jumped %llu, turned %llu, gap %llu, lost %llu"
            " | no room %llu, not finite %llu, saved late %llu, still being made %llu | poses %u KB, at most %u KB of %u\n",
            (double)s_n[N_CHARS] / f, (double)s_n[N_BLEND] / f, (double)s_n[N_COPIES] / f, (double)s_n[N_BYTES] / f / 1024.0,
            (double)s_n[N_PIECES] / f, (double)s_n[N_MISS] / f, s_more_n, (unsigned long long)s_n[N_LOOKS], (unsigned long long)s_n[N_NOBODY], (unsigned long long)s_why[PSK_S_FIRST], (unsigned long long)s_why[PSK_S_BODY],
            (unsigned long long)s_why[PSK_S_DRIVEN], (unsigned long long)s_why[PSK_S_FAR],
            (unsigned long long)s_why[PSK_S_TURN], (unsigned long long)s_why[PSK_S_GAP], (unsigned long long)s_why[PSK_S_LOST],
            (unsigned long long)s_n[N_NOROOM], (unsigned long long)s_n[N_BAD], (unsigned long long)s_n[N_SAVED], (unsigned long long)s_n[N_OUT], s_pool.live, s_pool.live_max, s_pool.units);
    for (int i = 0; i < N_N; i++) __atomic_store_n(&s_n[i], 0u, __ATOMIC_RELAXED);
    memset(s_why, 0, sizeof s_why);
    memset(s_sent, 0, sizeof s_sent);
}

/* ---- a pose's copy ----------------------------------------------------------------------------------------------------- */
/* the game's floats turned round, into ordinary memory and from there into the GPU's (which is slow to read back) */
static void pose_copy(uint32_t unit)
{
    psk_pose* q = &s_pool.pose[unit];
    const uint32_t rows = q->bones * 3u;
    const uint8_t* in = vm_base + q->ea;
    float* out = s_ram + (size_t)unit * (PSK_UNIT / 4u);
    const __m128i turn = _mm_setr_epi8(3, 2, 1, 0, 7, 6, 5, 4, 11, 10, 9, 8, 15, 14, 13, 12), top = _mm_set1_epi32(0x7F800000);
    __m128i bad = _mm_setzero_si128();
    for (uint32_t r = 0; r < rows; r++) {
        const __m128i v = _mm_shuffle_epi8(_mm_loadu_si128((const __m128i*)(in + 16u * r)), turn);
        bad = _mm_or_si128(bad, _mm_cmpeq_epi32(_mm_and_si128(v, top), top));
        _mm_storeu_si128((__m128i*)(out + 4u * r), v);
    }
    if (q->bones == g_pc_gun_bones && pc_gun_model_mine(q->ea)) pc_gun_model_shot(q->ea, out, q->bones);     /* the parts of the gun in his hand */
    memcpy(s_map + (size_t)unit * PSK_UNIT, out, 16u * (size_t)rows);
    const int nan = _mm_movemask_epi8(bad) != 0;
    COUNT(N_COPIES, 1); COUNT(N_BYTES, 16u * rows);
    if (nan) COUNT(N_BAD, 1);
    __atomic_store_n(&q->state, (uint32_t)(nan ? PSK_BAD : PSK_READY), __ATOMIC_RELEASE);
}
/* the pose is in both memories after this; 0 = a value in it is not finite */
static int pose_ready(uint32_t unit)
{
    psk_pose* q = &s_pool.pose[unit];
    uint32_t s = __atomic_load_n(&q->state, __ATOMIC_ACQUIRE);
    if (s == PSK_EMPTY && __atomic_compare_exchange_n(&q->state, &s, (uint32_t)PSK_BUSY, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) pose_copy(unit);
    while ((s = __atomic_load_n(&q->state, __ATOMIC_ACQUIRE)) < PSK_READY) _mm_pause();
    return s == PSK_READY;
}

/* ---- this frame's poses, by the palette the descriptors name ------------------------------------------------------------ */
#define TAB_N 4096u
typedef struct { uint32_t ea, gen, bones, cur, prev, lcur, lprev; float w, lw, move[3], lmove[3]; } sk_shown;   /* places as units */
static sk_shown s_tab[2][TAB_N];
static uint32_t s_tab_n[2], s_tab_gen[2] = { 1u, 1u }, s_tab_at[2], s_tab_len[2];   /* entries; the generation in use; the half's descriptors, bytes */
static uint32_t s_gen = 1u, s_half;
static inline uint32_t tab_home(uint32_t ea) { return (ea >> 4) * 2654435761u >> 20; }

static void show(const psk_char* t)
{
    sk_shown* T = s_tab[s_half];
    if (s_tab_n[s_half] >= TAB_N / 4u * 3u) {
        static int said;
        if (!said) { said = 1; fprintf(stderr, "[pc-skin] %u characters' poses in one frame: the others take the game's palette\n", s_tab_n[s_half]); }
        return;
    }
    uint32_t i = tab_home(t->ea);
    while (__atomic_load_n(&T[i].gen, __ATOMIC_RELAXED) == s_gen) { if (T[i].ea == t->ea) return; i = (i + 1u) & (TAB_N - 1u); }
    sk_shown* e = &T[i];
    e->ea = t->ea; e->bones = t->bones; e->w = t->w; e->lw = t->lw;
    memcpy(e->move, t->move, sizeof e->move); memcpy(e->lmove, t->lmove, sizeof e->lmove);
    e->cur = t->cur - 1u; e->prev = t->prev && t->w < 1.0f ? t->prev - 1u : e->cur;
    e->lcur = t->lcur; e->lprev = t->lprev && t->lw < 1.0f ? t->lprev : t->lcur;   /* (+1, 0 = none) */
    s_tab_n[s_half]++;
    __atomic_store_n(&e->gen, s_gen, __ATOMIC_RELEASE);
}
/* Palettes a piece named that are not in the table: the main thread looks at its next walk whose they are (any worker puts
 * them here; full = asked again with the next piece) */
#define ASK_N 64u
static uint32_t s_ask[ASK_N];
static void ask_whose(uint32_t ea)
{
    if (!gok(ea) || (ea & 15u)) return;
    for (uint32_t k = 0, i = (ea >> 4) * 2654435761u >> 26; k < 8u; k++, i = (i + 1u) & (ASK_N - 1u)) {
        uint32_t is = __atomic_load_n(&s_ask[i], __ATOMIC_RELAXED);
        if (!is && __atomic_compare_exchange_n(&s_ask[i], &is, ea, 0, __ATOMIC_RELEASE, __ATOMIC_RELAXED)) return;
        if (is == ea) return;
    }
}
static int find_pose(uint32_t desc_ea, uint32_t pal_ea, uint32_t bytes, pc_skin_ref* out)
{
    if (!pc_skin_on()) return 0;
    if (__builtin_expect(!s_wanted, 0)) __atomic_store_n(&s_wanted, 1u, __ATOMIC_RELEASE);   /* (the main thread starts with its next frame) */
    if (!__atomic_load_n(&s_ready, __ATOMIC_ACQUIRE)) return 0;
    uint32_t h = __atomic_load_n(&s_half, __ATOMIC_ACQUIRE);   /* (the jobs of one half are done before the next one opens) */
    if (desc_ea) {
        const uint32_t d0 = desc_ea - __atomic_load_n(&s_tab_at[0], __ATOMIC_ACQUIRE), d1 = desc_ea - __atomic_load_n(&s_tab_at[1], __ATOMIC_ACQUIRE);
        h = d1 < d0;
        if ((h ? d1 : d0) >= __atomic_load_n(&s_tab_len[h], __ATOMIC_ACQUIRE)) { if (bytes) COUNT(N_MISS, 1); return 0; }
    }
    const uint32_t gen = __atomic_load_n(&s_tab_gen[h], __ATOMIC_ACQUIRE);
    const sk_shown* T = s_tab[h];
    uint32_t i = tab_home(pal_ea);
    while (__atomic_load_n(&T[i].gen, __ATOMIC_ACQUIRE) == gen && T[i].ea != pal_ea) i = (i + 1u) & (TAB_N - 1u);
    if (__atomic_load_n(&T[i].gen, __ATOMIC_ACQUIRE) != gen) { if (bytes) { COUNT(N_MISS, 1); ask_whose(pal_ea); } return 0; }
    const sk_shown e = T[i];
    if (bytes > e.bones * 48u) { COUNT(N_MISS, 1); return 0; }
    /* the pose before was copied when it was the last one; a pose with a value that is not finite is not blended with */
    const int good = pose_ready(e.cur);
    const int blend = e.prev != e.cur && good && pose_ready(e.prev);
    const uint32_t prev = blend ? e.prev : e.cur;
#define PLACE_ROW(u) (s_row0 + (u) * PSK_UNIT_ROWS)
    out->cur = PLACE_ROW(e.cur); out->prev = PLACE_ROW(prev); out->w = blend ? e.w : 1.0f;
    out->bones = e.bones;
    memcpy(out->move, e.move, sizeof out->move); memcpy(out->lmove, e.lmove, sizeof out->lmove);
    out->c = s_ram + (size_t)e.cur * (PSK_UNIT / 4u); out->p = s_ram + (size_t)prev * (PSK_UNIT / 4u);
    out->lcur = out->lprev = 0; out->lw = 1.0f;
    if (e.lcur && __atomic_load_n(&s_pool.pose[e.lcur - 1u].state, __ATOMIC_ACQUIRE) == PSK_READY) {
        out->lcur = out->lprev = PLACE_ROW(e.lcur - 1u);
        if (e.lprev != e.lcur && __atomic_load_n(&s_pool.pose[e.lprev - 1u].state, __ATOMIC_ACQUIRE) == PSK_READY) { out->lprev = PLACE_ROW(e.lprev - 1u); out->lw = e.lw; }
    }
#undef PLACE_ROW
    if (!desc_ea && __builtin_expect(g_pc_fp_body, 0)) {   /* (first person) the job's own piece asks for matrices: all of the pose made for the picture (p, with w 0), checked against c */
        const float* own;
        if (pc_fp_own(out->cur, out->bones, &own)) { out->p = own; out->w = 0.0f; if (out->prev == out->cur) out->prev = out->cur + 1u; }
    }
    COUNT(N_PIECES, 1);
    return 1;
}

/* (first person, tests) what becomes of his own pieces: by the way they ask and what they get */
static void fp_said(uint32_t desc_ea, uint32_t pal_ea, uint32_t bytes, int got, const pc_skin_ref* r)
{
    static int log = -1; static uint32_t n[2][2][3], all;
    if (log < 0) { const char* v = getenv("PS3_PC_FP_LOG"); log = v && atoi(v) > 1; }
    if (!log) return;
    int his = 0; for (uint32_t k = 0; k < PC_SKIN_PLACES; k++) his |= pal_ea && __atomic_load_n(&s_place_ea[k], __ATOMIC_RELAXED) == pal_ea;
    if (!his) return;
    const float* own; const int place = got ? pc_fp_own(r->cur, r->bones, &own) ? 2 : 1 : 0;      /* 0 nobody's, 1 named but no pose of ours for it, 2 as it should be */
    __atomic_fetch_add(&n[desc_ea != 0][bytes > 48u][place], 1u, __ATOMIC_RELAXED);
    if (__atomic_add_fetch(&all, 1u, __ATOMIC_RELAXED) % 3000u == 0) fprintf(stderr, "[first-person] his pieces ask (nobody's / no pose of ours / ours): owned meshes %u %u %u, with bones of their own %u %u %u, the job's %u %u %u\n",
        n[1][1][0], n[1][1][1], n[1][1][2], n[1][0][0], n[1][0][1], n[1][0][2], n[0][0][0] + n[0][1][0], n[0][0][1] + n[0][1][1], n[0][0][2] + n[0][1][2]);
}
int pc_skin_find(uint32_t desc_ea, uint32_t pal_ea, uint32_t bytes, pc_skin_ref* out)
{
    const int got = find_pose(desc_ea, pal_ea, bytes, out);
    if (__builtin_expect(g_pc_fp_body, 0)) fp_said(desc_ea, pal_ea, bytes, got, out);
    return got;
}

const float* pc_skin_ram(uint32_t row)
{
    const uint32_t at = row - s_row0;
    return __atomic_load_n(&s_ready, __ATOMIC_ACQUIRE) && at < (s_pool.units + PC_SKIN_PLACES * 16u) * PSK_UNIT_ROWS ? s_ram + 4u * (size_t)at : NULL;
}

uint32_t pc_skin_row_ea(uint32_t row)        /* (guns) whose pose lies there: the palette it was copied from; 0 = none */
{
    const uint32_t at = (row - s_row0) / PSK_UNIT_ROWS;
    if (!__atomic_load_n(&s_ready, __ATOMIC_ACQUIRE)) return 0u;
    if (at < s_pool.units) return __atomic_load_n(&s_pool.pose[at].ea, __ATOMIC_RELAXED);
    /* (first person) a place of 16 units: his own pose is at its start, what he carries behind it */
    const uint32_t in = row - s_row0 - s_pool.units * PSK_UNIT_ROWS;
    return at - s_pool.units < PC_SKIN_PLACES * 16u && !(in % (16u * PSK_UNIT_ROWS)) ? __atomic_load_n(&s_place_ea[(at - s_pool.units) / 16u], __ATOMIC_RELAXED) : 0u;
}
float* pc_skin_place(uint32_t k, uint32_t ea, uint32_t* row, uint8_t** gpu)
{
    if (k >= PC_SKIN_PLACES || !__atomic_load_n(&s_ready, __ATOMIC_ACQUIRE)) return NULL;
    const uint32_t unit = s_pool.units + 16u * k;
    __atomic_store_n(&s_place_ea[k], ea, __ATOMIC_RELAXED);
    *row = s_row0 + unit * PSK_UNIT_ROWS; *gpu = s_map + (size_t)unit * PSK_UNIT;
    return s_ram + (size_t)unit * (PSK_UNIT / 4u);
}

/* ---- the characters (main thread) ----------------------------------------------------------------------------------------- */
#define CH_N 4096u
#define CH_H 4096u
#define CH_IDLE 120u                              /* drawn frames out of sight before its poses go */
static psk_char s_ch[CH_N];
static uint16_t s_ch_head[CH_H], s_ch_next[CH_N], s_ch_free;   /* +1 */
static uint32_t s_ch_used, s_ch_sweep, s_frame = 1u;
static int s_active, s_frame_open;
static void touch_tables(void) { memset(s_tab, 0, sizeof s_tab); memset(s_ch, 0, sizeof s_ch); }   /* (before anybody uses them) */
static inline uint32_t ch_home(uint32_t model) { return (model >> 4) * 2654435761u >> 20; }

static psk_char* ch_find(uint32_t model, int make)
{
    uint16_t* hd = &s_ch_head[ch_home(model)];
    for (uint32_t i = *hd; i; i = s_ch_next[i - 1u]) if (s_ch[i - 1u].model == model) return &s_ch[i - 1u];
    if (!make) return NULL;
    uint32_t i = s_ch_free;
    if (i) s_ch_free = s_ch_next[i - 1u];
    else if (s_ch_used < CH_N) i = ++s_ch_used;
    else return NULL;
    memset(&s_ch[i - 1u], 0, sizeof s_ch[0]);
    s_ch[i - 1u].model = model;
    s_ch_next[i - 1u] = *hd; *hd = (uint16_t)i;
    return &s_ch[i - 1u];
}
static void ch_sweep(void)
{
    for (uint32_t k = 0; k < 64u && s_ch_used; k++) {
        s_ch_sweep = s_ch_sweep + 1u < s_ch_used ? s_ch_sweep + 1u : 0u;
        psk_char* t = &s_ch[s_ch_sweep];
        if (!t->model || s_frame - t->frame <= CH_IDLE) continue;
        psk_forget(&s_pool, t, s_done);
        uint16_t* p = &s_ch_head[ch_home(t->model)];
        while (*p != s_ch_sweep + 1u) p = &s_ch_next[*p - 1u];
        *p = s_ch_next[s_ch_sweep];
        t->model = 0;
        s_ch_next[s_ch_sweep] = s_ch_free; s_ch_free = (uint16_t)(s_ch_sweep + 1u);
    }
}
int pc_skin_blending(void) { return s_active && pcb_on(); }
const float* pc_skin_now(uint32_t model, uint32_t* row, uint32_t* bones)
{
    const psk_char* t = s_active ? ch_find(model, 0) : NULL;
    if (!t || t->gen != s_gen || !t->cur || !pose_ready(t->cur - 1u)) return NULL;
    *row = s_row0 + (t->cur - 1u) * PSK_UNIT_ROWS; *bones = t->bones;
    return s_ram + (size_t)(t->cur - 1u) * (PSK_UNIT / 4u);
}

/* the pose t shows is the "before" of the next one: in the buffer already, or still in the game's other palette record */
static int pose_save(void* ctx, const psk_char* t, const psk_in* in)
{
    (void)ctx;
    const uint32_t unit = t->cur - 1u;
    if (__atomic_load_n(&s_pool.pose[unit].state, __ATOMIC_ACQUIRE) == PSK_EMPTY) {
        const uint32_t o = in->model + 0x1F0u + 96u * (in->slot ^ 1u);
        if (t->slot != (in->slot ^ 1u) || R32(o + 0x48u) != t->ea || R32(o + 0x40u) != t->serial || R32(o + 0x44u) != t->tick) return 0;
        COUNT(N_SAVED, 1);
    }
    return pose_ready(unit);
}
static uint64_t pal_mark(uint32_t ea, uint32_t bones)
{
    uint64_t h = 0xCBF29CE484222325ull;
    for (uint32_t i = 0; i < 4u; i++) {
        const uint8_t* p = vm_base + ea + 48u * ((bones - 1u) * i / 3u);
        for (int k = 0; k < 6; k++) { uint64_t v; memcpy(&v, p + 8 * k, 8); h = (h ^ v) * 0x100000001B3ull; h ^= h >> 31; }
    }
    return h;
}
/* an object with palettes in it, with a draw instance and a skeleton, the current palette filled */
static int has_pose(uint32_t m)
{
    const int id = wc_class(R32(m));
    if (id < 6 || id > 170) return 0;
    const uint32_t inst = R32(m + 0x128u), slot = vm_base[m + 0x11Eu], body = R32(m + 0x14u);
    if (!gok(inst) || R32(inst + 0x50u) != m || slot > 1u || !gok(body) || !gok(R32(body + 0x110u))) return 0;
    const uint32_t rec = m + 0x1F0u + 96u * slot;
    return gok(R32(rec + 0x48u)) && R32(rec + 0x40u) != 0xFFFFFFFFu;
}
/* Its pose job is still at work. 0x32F24 puts the mark +0x66C on the animation object when it kicks the job and takes it off
 * when the job is done. The job's token +0x610 is {manager, group, number}: done when none of the group's seven counters is
 * below the number, or when the group is gone (0x38ABF8). */
static int pose_out(uint32_t m)
{
    const uint32_t a = R32(m + 0x190u);
    if (!gok(a) || !vm_base[a + 0x66Cu] || R32(a + 0x618u) != m || vm_base[a + 0x610u] == 0xFFu) return 0;
    if (vm_base[a + 0x610u] == PC_POSE_SLOT) return pc_pose_host_out && pc_pose_host_out(R32(a + 0x610u));     /* no job: pose_system.c's */
    const uint32_t mgr = R32(0x0099F698u) + 384u * vm_base[a + 0x610u], group = vm_base[a + 0x611u], number = R16(a + 0x612u);
    if (!gok(mgr)) return 0;
    const int k = vm_base[mgr + 0xB8u] == group ? 0 : vm_base[mgr + 0xD4u] == group ? 1 : -1;
    if (k < 0) return 0;
    const uint32_t at = R32(mgr + 0x80u) + 0x40u + 16u * (uint32_t)k;
    for (uint32_t i = 1; i < 8u; i++) if (R16(at + 2u * i) < number) return 1;
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
    return 0;
}
/* First person draws Cole and what he holds with poses of its own (pc_fp.c), which it finds by the row of the pose they were made from. While the
 * job of a new pose is still at work there would be no row, and the piece would come with the game's own palette: the Amp out of his hand for a
 * picture or for many. Then both of its palettes stand for the last pose that is done */
#define LED_N 24u
static uint32_t s_led[LED_N], s_led_n;
static int is_led(uint32_t m) { for (uint32_t i = 0; i < s_led_n; i++) if (s_led[i] == m) return 1; return 0; }
static void show_late(const psk_char* t, uint32_t model)
{
    if (!t || !t->cur || t->gen != s_gen || !pose_ready(t->cur - 1u)) return;
    psk_char late = *t; late.w = late.lw = 1.0f; late.prev = 0; late.lprev = 0;
    for (uint32_t slot = 0; slot < 2u; slot++) { late.ea = R32(model + 0x1F0u + 96u * slot + 0x48u); if (gok(late.ea) && !(late.ea & 15u)) show(&late); }
}
static void character(uint32_t model)
{
    psk_char* t = ch_find(model, 1);
    if (!t || t->gen == s_gen) return;            /* its first look of the frame did all of this */
    t->gen = s_gen;
    if (t->cur && t->frame == s_frame) { show(t); return; }   /* (the pool changed halves inside a frame) */
    if (pose_out(model)) { s_n[N_OUT]++; if (s_led_n && is_led(model)) show_late(t, model); return; }
    psk_in in;
    memset(&in, 0, sizeof in);
    in.model = model;
    in.slot = vm_base[model + 0x11Eu];
    if (in.slot > 1u) return;
    const uint32_t rec = model + 0x1F0u + 96u * in.slot;
    in.ea = R32(rec + 0x48u); in.serial = R32(rec + 0x40u); in.tick = R32(rec + 0x44u);
    in.body = R32(model + 0x14u);
    const uint32_t sk = gok(in.body) ? R32(in.body + 0x110u) : 0u;
    in.bones = gok(sk) ? R16(sk + 2u) : 0u;
    if (!gok(in.ea) || (in.ea & 15u) || !in.bones || in.bones > PSK_BONES_MAX) return;
    in.driven = R32(model + 0x1D8u);
    for (int a = 0; a < 3; a++) { for (int k = 0; k < 3; k++) in.root[a][k] = RF(rec + 16u * a + 4u * k); in.root[3][a] = RF(rec + 48u + 4u * a); }
    in.mark = pal_mark(in.ea, in.bones);
    const uint32_t old = model + 0x1F0u + 96u * (in.slot ^ 1u);
    in.old_ea = R32(old + 0x48u); in.old_serial = R32(old + 0x40u); in.old_tick = R32(old + 0x44u);
    if (!gok(in.old_ea) || (in.old_ea & 15u)) in.old_ea = 0;
    in.every = 1; in.alpha = 1.0f;
    pcb_skin_t rt;
    if (wc_on()) {
        const uint32_t clock = pcb_clock(model);
        in.updates = wc_serial(clock);
        in.known = in.updates != 0u;
        if (in.known) in.every = wc_tier(clock) == WC_EVERY_FRAME;
        /* the number and the offset are pc_blend.c's, which draws its rigid parts and what it holds with them. Not
         * followed there: those are in their newer state, and so is the body */
        if (pcb_skin(model, &rt)) {
            in.follows = 1;
            in.updates = rt.serial; in.known = rt.serial != 0u;
            in.alpha = rt.t;
            memcpy(in.move, rt.move, sizeof in.move);
        }
    }
    int why = 0;
    const int r = psk_step(&s_pool, t, &in, s_frame, s_done, pose_save, NULL, &why);
    s_n[N_CHARS]++; s_why[why]++;
    if (r & PSK_NOROOM) { s_n[N_NOROOM]++; return; }
    if (r & PSK_NEW) s_n[N_NEW]++;
    if (r & PSK_BLEND) s_n[N_BLEND]++;
    show(t);
}

/* ---- characters the world clock does not have: Cole, the Beast, a mission's own (they are updated in every frame) --------
 * Nobody lists them, so the pieces say who they are: a palette that is not in the table (ask_whose) belongs to an object of the
 * world's two tick lists, for that is where poses are made. One pass over the lists when somebody new is drawn, none
 * otherwise; from then on the object is looked at in every walk, until nothing has been drawn from its poses for a while. */
#define COLE_AT  0x00A6E9E4u
#define MORE_N   1024u
#define LOOK_EACH 8u                              /* walks between two passes */
static struct { uint32_t model, idle; } s_more[MORE_N];
static struct { uint32_t ea, until; } s_nobody[1024];   /* palettes nobody was found for (or who is followed anyway), and until when */
static uint32_t s_walk, s_look_at;
static inline uint32_t nobody_at(uint32_t ea) { return (ea >> 4) * 2654435761u >> 22; }

/* one of its two palettes was asked for? */
static void is_it(uint32_t m, uint32_t* ask, uint32_t n)
{
    if (!gok(m)) return;
    const uint32_t a = R32(m + 0x1F0u + 0x48u), b = R32(m + 0x250u + 0x48u);
    for (uint32_t i = 0; i < n; i++) {
        if (!ask[i] || (ask[i] != a && ask[i] != b)) continue;
        if (!has_pose(m) || wc_serial(m)) return; /* (the clock has it: a pose still being made, or made since) */
        ask[i] = 0;
        uint32_t k = 0;
        while (k < s_more_n && s_more[k].model != m) k++;
        if (k == s_more_n && k < MORE_N) { s_more[k].model = m; s_more[k].idle = 0; s_more_n++; }
    }
}
static void look_for_them(void)
{
    if ((int32_t)(s_walk - s_look_at) < 0) return;
    uint32_t ask[ASK_N], n = 0;
    for (uint32_t i = 0; i < ASK_N; i++) {
        if (!__atomic_load_n(&s_ask[i], __ATOMIC_RELAXED)) continue;
        const uint32_t ea = __atomic_exchange_n(&s_ask[i], 0u, __ATOMIC_ACQUIRE), at = nobody_at(ea);
        if (s_nobody[at].ea != ea || (int32_t)(s_walk - s_nobody[at].until) >= 0) ask[n++] = ea;
    }
    if (!n) return;
    s_look_at = s_walk + LOOK_EACH;
    s_n[N_LOOKS]++;
    is_it(R32(COLE_AT), ask, n);
    const uint32_t toc = R32(0x009AE65Cu), world = gok(toc) ? R32(toc - 0x7FDCu) : 0u;   /* (as the main loop 0x1EF000 finds it) */
    for (uint32_t w = 0; w < 2u && gok(world); w++) {
        const uint32_t list = world + 51216u + 20u * w, items = R32(list + 4u), len = R32(list + 8u);
        if (!gok(items) || len > 65536u) continue;
        for (uint32_t k = 0; k < len; k++) { const uint32_t item = R32(items + 4u * k); if (gok(item)) is_it(item - 0xA0u, ask, n); }
    }
    for (uint32_t i = 0; i < n; i++) if (ask[i]) { const uint32_t at = nobody_at(ask[i]); s_nobody[at].ea = ask[i]; s_nobody[at].until = s_walk + 600u; s_n[N_NOBODY]++; }
}

/* (first person) somebody nobody lists, by name: what Cole carries hangs on him and is in neither tick list. Its pose of this walk is ready
 * after this, and its pieces are drawn from it from the next frame on */
void pc_skin_follow(uint32_t model)
{
    if (!s_active || !gok(model) || !has_pose(model)) return;
    uint32_t k = 0;
    while (k < s_more_n && s_more[k].model != model) k++;
    if (k == s_more_n) { if (k >= MORE_N) return; s_more[k].model = model; s_more_n++; }
    s_more[k].idle = 0;
    if (!is_led(model) && s_led_n < LED_N) s_led[s_led_n++] = model;
    s_frame_open = 1;
    character(model);
    show_late(ch_find(model, 0), model);          /* (what is in the table already stays) */
}

/* The scene walk begins (main thread, after pcb_walk_begin): every character, whoever queues its pieces. */
void pc_skin_walk(void)
{
    if (!s_active) return;
    s_walk++;
    static uint32_t keys[8192];
    const uint32_t n = wc_objects(keys, 8192u, 0);
    for (uint32_t i = 0; i < n; i++) if (has_pose(keys[i])) { s_frame_open = 1; character(keys[i]); }
    look_for_them();
    s_led_n = 0;
    for (uint32_t i = 0; i < s_more_n;) {
        const uint32_t m = s_more[i].model;
        const psk_char* t = ch_find(m, 0);
        s_more[i].idle = t && t->cur && __atomic_load_n(&s_pool.pose[t->cur - 1u].state, __ATOMIC_RELAXED) == PSK_EMPTY ? s_more[i].idle + 1u : 0u;
        if (s_more[i].idle > CH_IDLE || !has_pose(m)) { s_more[i] = s_more[--s_more_n]; continue; }
        s_frame_open = 1;
        character(m);
        i++;
    }
    pc_fp_walk();
}
static ppu_hook_fn s_next_184170, s_next_351738, s_next_2E7BEC;
static void hk_2E7BEC(ppu_context* c, ppu_hook_body body)
{
    if (!pcb_on() && c->thread_id == 1) pc_skin_walk();   /* (on: pc_blend.c's hook calls it, between its own two halves) */
    if (s_next_2E7BEC) s_next_2E7BEC(c, body); else ppu_hook_call(c, body);
}
static void hk_184170(ppu_context* c, ppu_hook_body body)
{
    if (s_active) {
        const uint32_t item = (uint32_t)c->gpr[3], ref = (uint32_t)c->gpr[4];
        const uint32_t mesh = gok(ref) ? R32(ref) & ~15u : 0u;
        if (gok(mesh) && gok(item) && !vm_base[mesh + 12u] && (R16(mesh + 6u) & 0x100u)) {
            const uint32_t model = R32(item + 0x50u);
            const int id = gok(model) ? wc_class(R32(model)) : -1;
            if (id >= 6 && id <= 170) { s_frame_open = 1; character(model); }
        }
    }
    if (s_next_184170) s_next_184170(c, body); else ppu_hook_call(c, body);
}
static void hk_351738(ppu_context* c, ppu_hook_body body)
{
    if (s_next_351738) s_next_351738(c, body); else ppu_hook_call(c, body);
    if (s_frame_open) {                           /* characters were drawn since the last change: a frame of them ends */
        s_frame_open = 0;
        s_frame++;
        ch_sweep();
        stats_frame();
        if (!(s_frame % 600u)) report();
    }
    s_active = __atomic_load_n(&s_ready, __ATOMIC_ACQUIRE) && __atomic_load_n(&s_wanted, __ATOMIC_ACQUIRE);
    const uint32_t h = R32(JOB2_HALF) & 1u;
    s_gen++;
    s_tab_n[h] = 0;
    __atomic_store_n(&s_tab_at[h], R32(JOB2_POOL(h) + 12u), __ATOMIC_RELEASE);
    __atomic_store_n(&s_tab_len[h], 32u * R16(JOB2_POOL(h) + 8u), __ATOMIC_RELEASE);
    __atomic_store_n(&s_tab_gen[h], s_gen, __ATOMIC_RELEASE);
    __atomic_store_n(&s_half, h, __ATOMIC_RELEASE);
}
void pc_skin_install(void)
{
    static int done;
    if (done) return;
    done = 1;
    pc_switch_add("PS3_PC_SKINPOSE", "People", "a character's pose is sent to the graphics card once", pc_skin_on(), NULL);
    if (!pc_skin_on()) { fprintf(stderr, "[pc-skin] off (PS3_PC_SKINPOSE=0): a palette per draw\n"); return; }
    if (!ppu_hook_exists(0x00184170u) || !ppu_hook_exists(0x00351738u) || !ppu_hook_exists(0x002E7BECu)) {
        fprintf(stderr, "[pc-skin] off: this lift has no hook slot 0x00184170 / 0x00351738 / 0x002E7BEC\n");
        s_on = 0;
        return;
    }
    for (int i = 0; i < S_ROWS; i++) s_slot_of[i] = pc_stat_slot("People", s_row[i].name, s_row[i].what, PC_STAT_COUNT);
    s_next_184170 = ppu_hook_get(0x00184170u); s_next_351738 = ppu_hook_get(0x00351738u);
    s_next_2E7BEC = ppu_hook_get(0x002E7BECu);
    ppu_hook_set(0x00184170u, hk_184170);
    ppu_hook_set(0x00351738u, hk_351738);
    ppu_hook_set(0x002E7BECu, hk_2E7BEC);
}
