/* inf2_savestate.c -- [saves] what a save holds: the game's STATE file read for the save list, and the same numbers of the
 * running game (include/ps3emu/pc_saves.h). Title knowledge for the v1.04 EBOOT. Reads only, guest memory too.
 *
 * STATE is the player's progress G = 0x00A64E20 written field after field, big-endian (0x001334C0 reads
 * it back), so every number has an address in the running game, given here as G+x:
 *   version (82)
 *   karma G+20, its lowest and highest G+24 / G+28; one int; XP to spend G+30, earned in all G+34; two ints
 *   96 power words G+40 (a power is owned when bits 1, 2 and 4 are all set: 0x0012D364); 16 ints: the slots
 *   "taken once" pairs {what, which}, G+600 list / G+604 count: 1 = a dead drop (0x0012CF08), 2 = a shard, 4 = other things
 *   two floats, a mark; int, short; the story's nodes {state, byte, name, parent's name, short, best time}, their names, a mark
 *   4 option bytes, difficulty G+644 (the Options page's value: 0 easy, 1 medium, 2 hard), a byte, his place
 *   12 counters G+65C (below), 3 floats G+68C: seconds played on each difficulty, once the player has set one (0x00134650)
 *   script variables, options, the chapter, lists, and 0xDEADFEED at the end
 *
 * The counters are the trophies' (script natives 0x0004F760 "add one", 0x0004F728 "read"; a counter's number becomes its
 * place in the table 0x0074BEC0). Which counter is which trophy's stands in the game's own script: one table with a row
 * for each counter = {how many, which trophy}; the script adds one to counter k and gives row k's trophies when row k's
 * number is reached. The trophy's text says what is counted.
 *
 * Not in the file, but in the game's tables, so only known while they are in memory (else -1):
 *   the story tree 0x00B03210 {tree, root, node list, count}: entry i of the file is node i of the list. The root's children
 *     of type 3 are the missions; node+30 = 0: a side mission, else a story one; its bits 20-22: 0 for the evil side only,
 *     2 for the good side only, 7 for both. Done = state above 1. (0x0038CBD8, 0x0012CFE8)
 *   the blast shards: the one object of class 306 has the list of their places; a shard's number is a hash of its place
 *     (0x0009A38C). The file's pairs of kind 2 hold more than those (shards a mission gave), so the game counts how many
 *     of the list are in the file (0x0009A810), and so does this. */
#include "../../include/ps3emu/pc_saves.h"
#include <stdint.h>
#include <string.h>

extern uint8_t* vm_base;
extern unsigned char g_ppu_st_pmap[1u << 20];            /* 0 = no page of the game's memory (runtime/spu/spu_coherency.c) */

/* The counters: their place among the 12 in the file, and what the save list calls them */
static const struct { int at; const char* label; } k_stat[] = {
    { 3,  "Enemies defeated" },
    { 6,  "Enemies defeated with thrown cars" },
    { 1,  "Enemies defeated in blackouts" },
    { 2,  "Civilians defeated" },
    { 5,  "Crimes stopped" },
    { 0,  "Melee finishers" },
    { 4,  "Objects thrown" },
    { 8,  "Ionic powers used" },
    { 7,  "Launch poles ridden" },
    { 10, "User missions played" },
};
enum { STATS = (int)(sizeof k_stat / sizeof k_stat[0]) };

enum { G = 0x00A64E20, G_KARMA = 0x20, G_XP = 0x30, G_POWERS = 0x40, G_PAIRS = 0x600, G_DIFFICULTY = 0x644, G_COUNTERS = 0x65C, G_PLAYED = 0x68C };
enum { COLE_AT = 0x00A6E9E4 /* the player, 0 = no world */, VT_COLE = 0x0093E1E0, STORY = 0x00B03210, STORY_CHILDREN = 0x00B03200,
       SHARD_OBJECTS = 0x00A9F87C /* the list of class 306 */, IMAGE_END = 0x00BA4000 };
enum { VERSION = 82, POWERS = 96, PAIRS_MAX = 1000, NODES_MAX = 4096, COUNTERS = 12, DROPS_ALL = 29 /* 0x0012CF08 */, SHARDS_MAX = 1024 };
#define KARMA_END 3200.0f

/* What both ways in fill, before the numbers are made of it */
typedef struct facts {
    float karma;
    float played;                                        /* seconds */
    int xp, xp_total, difficulty, powers, drops;
    int counter[COUNTERS];
    int n_got;
    uint32_t got[PAIRS_MAX];                             /* pairs of kind 2 */
    int n_nodes;
    const uint8_t* node;                                 /* 12 bytes each, the state first; NULL = the running game's */
} facts;

/* ---- the game's memory --------------------------------------------------------------------------------------------- */
static int page(uint32_t ea) { return ea < IMAGE_END || __atomic_load_n(&g_ppu_st_pmap[ea >> 12], __ATOMIC_RELAXED) != 0u; }
static int ok(uint32_t ea, uint32_t len)
{
    if (!vm_base || ea < 0x10000u || ea >= 0xC0000000u || !len || len > 0x100000u) return 0;
    for (uint32_t p = ea >> 12, e = (ea + len - 1u) >> 12; p <= e; p++) if (!page(p << 12)) return 0;
    return 1;
}
static uint32_t be32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static uint32_t be16(const uint8_t* p) { return (uint32_t)p[0] << 8 | p[1]; }
static uint32_t R32(uint32_t ea) { return ok(ea, 4) ? be32(vm_base + ea) : 0u; }
static float to_f(uint32_t u) { float f; if ((u & 0x7F800000u) == 0x7F800000u) return 0.0f; memcpy(&f, &u, 4); return f; }      /* NaN, inf = 0 */
static int to_n(uint32_t u) { return u > 0x7FFFFFFFu ? 0 : (int)u; }      /* a count */

/* ---- the numbers --------------------------------------------------------------------------------------------------- */
static int rank_of(float k)                              /* 0x0012D0F4 with the bounds at 0x00745EC8 */
{
    static const float end[6] = { -2500.0f, -1000.0f, -1.0f, 1.0f, 1000.0f, 2500.0f };
    int i = 0;
    while (i < 6 && k > end[i]) i++;
    return i - 3;
}

/* The missions done: the tree's list must be the one the file was written with */
static void missions(const facts* f, pc_save_info* o)
{
    const uint32_t root = R32(STORY + 4u), list = R32(STORY + 8u), first_of = R32(STORY_CHILDREN), loaded = R32(STORY + 0x68u);
    if (!ok(STORY + 0xCu, 2) || !ok(root, 0x14)) return;
    const uint32_t n = be16(vm_base + STORY + 0xCu), kids = be16(vm_base + root + 8u), at = be16(vm_base + root + 0x12u);
    if ((loaded != 1u && loaded != 2u) || !n || n > NODES_MAX || (f->node && (int)n != f->n_nodes)) return;
    if (!ok(first_of + 2u * at, 2) || !ok(list, 4u * n)) return;
    const uint32_t first = be16(vm_base + first_of + 2u * at);
    if (!kids || first + kids > n) return;
    int story = 0, story_done = 0, one_side[8] = { 0 }, side[8] = { 0 }, side_done = 0, move = 0;
    for (uint32_t i = first; i < first + kids; i++) {
        const uint32_t p = be32(vm_base + list + 4u * i);
        if (!ok(p, 0x34) || be16(vm_base + p + 6u) != 0xFFFFu) return;                    /* no child of the root: not this tree */
        if (vm_base[p + 4u] != 3u) continue;
        const int done = (int8_t)(f->node ? f->node[12u * i] : vm_base[p + 8u]) > 1, kind = vm_base[p + 0x30u];
        const int whose = (int)(be32(vm_base + p + 0x30u) >> 20 & 7u);
        if (kind) { story++; story_done += done; one_side[whose]++; move += kind == 8; }
        else      { side[whose == 7 ? 1 : whose]++; if (whose < 3 || whose == 7) side_done += done; }
    }
    /* Side missions: the game's own total. The story: the game counts both sides' missions (44); one playthrough has one
     * side's, and never the lesson for the Move controller (kind 8) */
    const int story_all = story - (one_side[0] < one_side[2] ? one_side[0] : one_side[2]) - move, side_all = side[0] + side[1] - 3;
    if (story_all <= 0 || side_all <= 0) return;
    o->story_all = story_all; o->story_done = story_done < story_all ? story_done : story_all;
    o->side_all = side_all;   o->side_done = side_done < side_all ? side_done : side_all;
}

static uint32_t whole(float v)                           /* fctiwz */
{
    return v >= 2147483648.0f ? 0x7FFFFFFFu : v > -2147483648.0f ? (uint32_t)(int32_t)v : 0x80000000u;
}
static void shards(const facts* f, pc_save_info* o)
{
    const uint32_t obj = R32(SHARD_OBJECTS), data = ok(obj, 0x40) ? R32(obj + 0x14u) : 0u;
    if (!ok(data, 0x4C)) return;
    const uint32_t at = R32(data + 0x44u), n = R32(data + 0x48u);
    if (!n || n > SHARDS_MAX || !ok(at, 32u * n)) return;
    uint16_t slot[2048];                                 /* what is in the file, by number; at most half full */
    int have = 0;
    memset(slot, 0, sizeof slot);
    for (int i = 0; i < f->n_got; i++) {
        uint32_t h = f->got[i] * 0x9E3779B1u >> 21;
        while (slot[h]) h = (h + 1u) & 2047u;
        slot[h] = (uint16_t)(i + 1);
    }
    for (uint32_t i = 0; i < n; i++) {
        const uint8_t* p = vm_base + at + 32u * i;
        if (be32(p + 12) != 0x3F800000u) return;         /* a place ends in 1.0: this is no such list */
        const uint32_t id = whole(to_f(be32(p))) ^ whole(to_f(be32(p + 4))) * 0x829u ^ whole(to_f(be32(p + 8))) * 0x4613u;
        for (uint32_t h = id * 0x9E3779B1u >> 21; slot[h]; h = (h + 1u) & 2047u) if (f->got[slot[h] - 1] == id) { have++; break; }
    }
    o->shards = have; o->shards_all = (int)n;
}

static int fill_info(const facts* f, pc_save_info* o)
{
    const float k = f->karma < -KARMA_END ? -KARMA_END : f->karma > KARMA_END ? KARMA_END : f->karma;
    o->karma = k; o->karma_max = KARMA_END; o->karma_rank = rank_of(k);
    o->xp = f->xp; o->xp_total = f->xp_total;
    o->difficulty = f->difficulty;
    o->played = f->played > 0.0f && f->played < 1e8f ? f->played : 0.0f;
    o->powers = f->powers;                               /* all of them: the game names no number, so -1 */
    o->drops = f->drops < DROPS_ALL ? f->drops : DROPS_ALL; o->drops_all = DROPS_ALL;
    for (int i = 0; i < STATS; i++) { o->stat[i].label = k_stat[i].label; o->stat[i].value = f->counter[k_stat[i].at]; o->stat[i].kind = 0; }
    o->n_stats = STATS;
    missions(f, o);
    shards(f, o);
    return o->ok = 1;
}
static void nothing(pc_save_info* o)
{
    memset(o, 0, sizeof *o);
    o->difficulty = o->story_done = o->story_all = o->side_done = o->side_all = -1;
    o->drops = o->drops_all = o->shards = o->shards_all = o->powers = o->powers_all = -1;
}

/* ---- the file ------------------------------------------------------------------------------------------------------ */
typedef struct file { const uint8_t* p; uint32_t n, at; int bad; } file;
static const uint8_t* take(file* r, uint32_t n)          /* the next n bytes; past the end: bad, and zeros for the small ones */
{
    static const uint8_t none[8] = { 0 };
    if (r->bad || n > r->n - r->at) { r->bad = 1; return none; }
    r->at += n;
    return r->p + r->at - n;
}
static uint32_t rd32(file* r) { return be32(take(r, 4)); }
static uint32_t rd8(file* r) { return *take(r, 1); }
static void skip_list(file* r, uint32_t each) { const uint32_t n = rd32(r); if (n > (r->n - r->at) / each) r->bad = 1; else take(r, n * each); }
static void mark(file* r, uint32_t is) { if (rd32(r) != is) r->bad = 1; }

static int read_state(const void* state, unsigned size, facts* f)
{
    file r = { (const uint8_t*)state, size, 0, !state };
    memset(f, 0, sizeof *f);
    if (rd32(&r) != VERSION) return 0;
    f->karma = to_f(rd32(&r)); take(&r, 8);
    take(&r, 4); f->xp = to_n(rd32(&r)); f->xp_total = to_n(rd32(&r)); take(&r, 8);
    for (int i = 0; i < POWERS; i++) f->powers += (rd32(&r) & 7u) == 7u;
    take(&r, 64);
    const uint32_t pairs = rd32(&r);
    if (pairs > PAIRS_MAX) return 0;
    for (uint32_t i = 0; i < pairs; i++) {
        const uint32_t what = rd32(&r), which = rd32(&r);
        if (what == 1u) f->drops++;
        else if (what == 2u) f->got[f->n_got++] = which;
    }
    take(&r, 8); mark(&r, 0xBADBAD13u);
    if (rd32(&r) != 3u) return 0;                        /* the node list's own version */
    take(&r, 2);
    const uint32_t nodes = rd32(&r);
    if (nodes > NODES_MAX) return 0;
    f->n_nodes = (int)nodes; f->node = take(&r, 12u * nodes);
    skip_list(&r, 1); mark(&r, 0xBADBAD13u);
    take(&r, 4);
    const uint32_t d = rd8(&r);
    f->difficulty = d <= 2u ? (int)d : -1;
    take(&r, 1 + 12);
    for (int i = 0; i < COUNTERS; i++) f->counter[i] = to_n(rd32(&r));
    for (int i = 0; i < 3; i++) { const float s = to_f(rd32(&r)); if (s > 0.0f) f->played += s; }
    take(&r, 4 + 4 + 256 + 256); skip_list(&r, 1);
    take(&r, 4); skip_list(&r, 1);
    take(&r, 4 + 8 + 1 + 64 + 1 + 4);
    for (int i = 0; i < 16; i++) skip_list(&r, 4);
    take(&r, 8 + 3 + 4 + 4 + 12); mark(&r, 0xDEADFEEDu);
    return !r.bad;
}

int pc_save_parse(const void* state, unsigned size, pc_save_info* out)
{
    facts f;
    nothing(out);
    return read_state(state, size, &f) ? fill_info(&f, out) : 0;
}

/* ---- the running game ---------------------------------------------------------------------------------------------- */
int pc_save_now(pc_save_info* out)
{
    facts f;
    nothing(out);
    if (!vm_base || R32(R32(COLE_AT)) != VT_COLE) return 0;
    memset(&f, 0, sizeof f);
    f.karma = to_f(R32(G + G_KARMA));
    f.xp = to_n(R32(G + G_XP)); f.xp_total = to_n(R32(G + G_XP + 4u));
    for (uint32_t i = 0; i < POWERS; i++) f.powers += (R32(G + G_POWERS + 4u * i) & 7u) == 7u;
    const uint32_t list = R32(G + G_PAIRS), n = R32(G + G_PAIRS + 4u);
    if (n > PAIRS_MAX || (n && !ok(list, 8u * n))) return 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t what = be32(vm_base + list + 8u * i);
        if (what == 1u) f.drops++;
        else if (what == 2u) f.got[f.n_got++] = be32(vm_base + list + 8u * i + 4u);
    }
    const uint32_t d = R32(G + G_DIFFICULTY);
    f.difficulty = d <= 2u ? (int)d : -1;
    for (uint32_t i = 0; i < COUNTERS; i++) f.counter[i] = to_n(R32(G + G_COUNTERS + 4u * i));
    for (uint32_t i = 0; i < 3; i++) { const float s = to_f(R32(G + G_PLAYED + 4u * i)); if (s > 0.0f) f.played += s; }
    return fill_info(&f, out);
}
