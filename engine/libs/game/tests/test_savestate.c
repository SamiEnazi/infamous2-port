/* What a save holds (inf2_savestate.c): a made-up STATE with every field known, broken files (cut at every length, bytes
 * turned over: never a crash, never a number out of its range), the running game's own values, the tables missing or bad,
 * and the time one takes. No game.
 *   clang -std=gnu17 -O2 -Wall -Wextra -I engine/include engine/libs/game/tests/test_savestate.c -o t.exe && t.exe
 * With real saves it also compares each with what the game itself wrote into its PARAM.SFO (the mission's number, the
 * percentage, powers, dead drops, blast shards: numbers only, so in any language):
 *   t.exe [-t tree.bin] [-s shards.bin] <save folder> ...
 * tree.bin / shards.bin: the data of the task graph and the shards' places, cut out of the player's own game files; without
 * them the missions and the shards are -1 and only the rest is compared. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include "../inf2_savestate.c"

#define GUEST 0x4000000u
uint8_t* vm_base;
unsigned char g_ppu_st_pmap[1u << 20];
static int s_bad;
#define CHECK(c, ...) do { const int c_ = (c); printf("  [%s] ", c_ ? "ok" : "FAIL"); printf(__VA_ARGS__); printf("\n"); s_bad += !c_; } while (0)

static uint32_t s_r = 4242u;
static uint32_t rnd(void) { s_r = s_r * 1664525u + 1013904223u; return s_r >> 8; }
static uint32_t bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }

/* ---- a file made here ---------------------------------------------------------------------------------------------- */
static uint8_t s_b[65536]; static uint32_t s_n;
static void p8(uint32_t v) { s_b[s_n++] = (uint8_t)v; }
static void p16(uint32_t v) { p8(v >> 8); p8(v); }
static void p32(uint32_t v) { p16(v >> 16); p16(v); }
static void pf(float v) { p32(bits(v)); }
static void pz(int n) { while (n-- > 0) p8(0); }
enum { NODES = 60 };
typedef struct made { float karma; int xp, total, diff, powers, drops; int n_got; uint32_t got[8]; uint8_t state[NODES]; int counter[12]; float played[3]; } made;
static void make(const made* m)
{
    s_n = 0;
    p32(82); pf(m->karma); pf(-1.0f); pf(1.0f); p32(5); p32((uint32_t)m->xp); p32((uint32_t)m->total); p32(1); p32(0);
    for (int i = 0; i < 96; i++) p32(i < m->powers ? 0x27u : i & 1 ? 0x25u : 0x20u);      /* 0x25: one bit short of owned */
    pz(64);
    p32((uint32_t)(m->drops + m->n_got + 1));
    for (int i = 0; i < m->drops; i++) { p32(1); p32((uint32_t)i); }
    for (int i = 0; i < m->n_got; i++) { p32(2); p32(m->got[i]); }
    p32(4); p32(77);
    pf(1.0f); pf(2.0f); p32(0xBADBAD13u);
    p32(3); p16(1); p32(NODES);
    for (int i = 0; i < NODES; i++) { p8(m->state[i]); p8(0); p16(0); p16(0xFFFF); p16(0); pf(0.0f); }
    p32(6); p8('n'); p8('a'); p8('m'); p8('e'); p8('s'); p8(0); p32(0xBADBAD13u);
    pz(4); p8((uint32_t)m->diff); p8(1); pf(1.0f); pf(2.0f); pf(3.0f);
    for (int i = 0; i < 12; i++) p32((uint32_t)m->counter[i]);
    for (int i = 0; i < 3; i++) pf(m->played[i]);
    pz(4); pf(0.0f); pz(512);
    p32(3); pz(3); p32(0); p32(0); pz(4 + 8 + 1 + 64 + 1 + 4);
    for (int i = 0; i < 16; i++) { p32((uint32_t)(i & 3)); pz(4 * (i & 3)); }
    pz(8 + 3 + 4 + 4 + 12); p32(0xDEADFEEDu);
    pz(300);                                             /* the file is longer than what is in it */
}

/* ---- the game's memory made here ----------------------------------------------------------------------------------- */
static void w32(uint32_t ea, uint32_t v) { v = __builtin_bswap32(v); memcpy(vm_base + ea, &v, 4); }
static void w16(uint32_t ea, uint32_t v) { vm_base[ea] = (uint8_t)(v >> 8); vm_base[ea + 1] = (uint8_t)v; }
enum { ROOT = 0x1000000, LIST = 0x1001000, FIRST = 0x1002000, NODE = 0x1003000, SHARD = 0x1010000, SHARD_DATA = 0x1011000, PLACES = 0x1012000, PAIRS = 0x1018000, COLE = 0x1019000 };
/* NODES nodes, the root's children are 10..49: 0-19 of them story (3 for evil, 3 for good, one the Move lesson), 20-39 side
 * (4 evil, 13 both, 3 good); the nodes outside look like missions too and must not count */
static void tree(void)
{
    w32(STORY + 4, ROOT); w32(STORY + 8, LIST); w16(STORY + 0xC, NODES); w32(STORY + 0x68, 2); w32(STORY_CHILDREN, FIRST);
    w16(ROOT + 8, 40); w16(ROOT + 0x12, 3); w16(FIRST + 6, 10);
    for (uint32_t i = 0; i < NODES; i++) {
        const uint32_t p = NODE + 0x40u * i, k = i - 10u;
        w32(LIST + 4 * i, p); vm_base[p + 4] = 3; w16(p + 6, k < 40u ? 0xFFFFu : 2u); vm_base[p + 8] = 0;
        w32(p + 0x30, k >= 20u ? (k < 24u ? 0u : k < 37u ? 7u : 2u) << 20 : (k < 3u ? 0x01000000u : k < 6u ? 0x01200000u : k == 6u ? 0x08700000u : 0x01700000u));
    }
}
static void place(uint32_t i, float x, float y, float z) { const uint32_t p = PLACES + 32u * i; w32(p, bits(x)); w32(p + 4, bits(y)); w32(p + 8, bits(z)); w32(p + 12, 0x3F800000u); }
static uint32_t number_of(int x, int y, int z) { return (uint32_t)x ^ (uint32_t)y * 0x829u ^ (uint32_t)z * 0x4613u; }
static void shard_list(void)
{
    w32(SHARD_OBJECTS, SHARD); w32(SHARD + 0x14, SHARD_DATA); w32(SHARD_DATA + 0x44, PLACES); w32(SHARD_DATA + 0x48, 5);
    place(0, 10.9f, -20.9f, 30.0f); place(1, -1000.5f, 2000.25f, 7.0f); place(2, 1.0f, 2.0f, 3.0f); place(3, 4.0f, 5.0f, 6.0f); place(4, 3e9f, -3e9f, NAN);
}

static int in_range(const pc_save_info* o, int ret)
{
    if (ret != o->ok || (o->ok != 0 && o->ok != 1)) return 0;
    if (!(o->karma >= -3200.0f && o->karma <= 3200.0f) || o->karma_rank < -3 || o->karma_rank > 3 || o->xp < 0 || o->xp_total < 0) return 0;
    if (o->difficulty < -1 || o->difficulty > 2 || o->powers < -1 || o->powers > 96 || o->drops < -1 || o->drops > 29) return 0;
    if (o->story_done > o->story_all || o->side_done > o->side_all || o->shards > o->shards_all || o->n_stats < 0 || o->n_stats > PC_SAVE_STATS_MAX) return 0;
    for (int i = 0; i < o->n_stats; i++) if (!o->stat[i].label || !(o->stat[i].value >= 0.0 && o->stat[i].value <= 2147483647.0)) return 0;
    return 1;
}
static double stat_of(const pc_save_info* o, const char* label) { for (int i = 0; i < o->n_stats; i++) if (!strcmp(o->stat[i].label, label)) return o->stat[i].value; return -1.0; }

/* ---- real saves ---------------------------------------------------------------------------------------------------- */
static unsigned char* slurp(const char* dir, const char* file, unsigned* n)
{
    char p[1200]; snprintf(p, sizeof p, "%s%s%s", dir, *dir ? "/" : "", file);
    FILE* f = fopen(p, "rb"); if (!f) return NULL;
    unsigned char* b = (unsigned char*)malloc(1u << 20);
    *n = b ? (unsigned)fread(b, 1, 1u << 20, f) : 0;
    fclose(f);
    return b;
}
static uint32_t le(const unsigned char* p, int n) { uint32_t v = 0; while (n--) v = v << 8 | p[n]; return v; }
static int numbers(const unsigned char* b, unsigned n, const char* key, int out[8])      /* the numbers in a text of a PARAM.SFO */
{
    if (!b || n < 20) return 0;
    const uint32_t keys = le(b + 8, 4), data = le(b + 12, 4), count = le(b + 16, 4);
    for (uint32_t i = 0; i < count && 36 + 16 * i <= n; i++) {
        const unsigned char* e = b + 20 + 16 * i;
        const uint32_t k = keys + le(e, 2), at = data + le(e + 12, 4), len = le(e + 4, 4);
        if (k + strlen(key) >= n || at + len > n || strcmp((const char*)b + k, key)) continue;
        int m = 0;
        for (const unsigned char *p = b + at, *q = p + len; p < q && *p && m < 8;) if (*p >= '0' && *p <= '9') { int v = 0; while (p < q && *p >= '0' && *p <= '9') v = v * 10 + *p++ - '0'; out[m++] = v; } else p++;
        return m;
    }
    return 0;
}
static uint32_t dump_at(uint32_t base, const char* file)
{
    unsigned n = 0; unsigned char* b = slurp("", file, &n);
    if (!b) { printf("no %s\n", file); exit(2); }
    memcpy(vm_base + base, b, n); free(b);
    return n;
}
static void real_tree(const char* file)                 /* its own pointers count from 0 */
{
    const uint32_t B = 0x2000000u, D = B + 0x90u;
    dump_at(B, file);
    const uint32_t list = B + be32(vm_base + D + 0x14), n = be32(vm_base + D + 0x18);
    w32(STORY, D); w32(STORY + 4, B + be32(vm_base + D + 0x10)); w32(STORY + 8, list); w16(STORY + 0xC, n);
    w32(STORY_CHILDREN, B + be32(vm_base + D + 0x1C)); w32(STORY + 0x68, 2);
    for (uint32_t i = 0; i < n; i++) w32(list + 4 * i, B + be32(vm_base + list + 4 * i));
}
static void real_save(const char* dir, int with_tree, int with_shards, double* worst)
{
    unsigned n = 0, sn = 0;
    unsigned char *b = slurp(dir, "STATE", &n), *sfo = slurp(dir, "PARAM.SFO", &sn);
    pc_save_info o; int t[8], d[8], bad = 0;
    if (!b) { printf("  [FAIL] no STATE in %s\n", dir); s_bad++; free(sfo); return; }
    const int ret = pc_save_parse(b, n, &o), nt = numbers(sfo, sn, "SUB_TITLE", t), nd = numbers(sfo, sn, "DETAIL", d);
    const clock_t t0 = clock();
    pc_save_info w; for (int i = 0; i < 2000; i++) pc_save_parse(b, n, &w);
    const double us = (double)(clock() - t0) * 1e6 / CLOCKS_PER_SEC / 2000; if (us > *worst) *worst = us;
    bad += !ret || !in_range(&o, ret);
    if (nd >= 2) bad += o.powers != d[1];
    if (nd >= 6) bad += o.drops != d[2] || o.drops_all != d[3];
    if (with_shards && nd >= 6) bad += o.shards != d[4] || o.shards_all != d[5];
    if (!with_shards) bad += o.shards != -1 || o.shards_all != -1;
    if (with_tree && nt >= 1) bad += o.story_done != t[0] - 1;
    if (!with_tree) bad += o.story_done != -1 || o.side_all != -1;
    if (with_tree && with_shards && nd >= 1)             /* the game's formula (0x001328DC); its story total counts both sides: 44 */
        bad += 35 * o.story_done / 44 + 35 * o.side_done / o.side_all + 10 * o.shards / o.shards_all + 5 * o.drops / o.drops_all != d[0];
    printf("  [%s] %s: no. %d, %d%%  karma %.1f (%d) xp %d/%d diff %d story %d/%d side %d/%d drops %d/%d shards %d/%d powers %d/%d;", bad ? "FAIL" : "ok", dir + (strlen(dir) > 22 ? strlen(dir) - 22 : 0),
           nt ? t[0] : -1, nd ? d[0] : -1, o.karma, o.karma_rank, o.xp, o.xp_total, o.difficulty, o.story_done, o.story_all, o.side_done, o.side_all, o.drops, o.drops_all, o.shards, o.shards_all, o.powers, o.powers_all);
    for (int i = 0; i < o.n_stats; i++) printf(" %.0f", o.stat[i].value);
    printf("\n");
    for (unsigned k = 0; k + 200 < n && s_n; k += 97) { pc_save_info x; const int r = pc_save_parse(b, k, &x); if (k < 8000 && (r || x.ok)) { printf("  [FAIL] cut at %u and yet read\n", k); s_bad++; break; } }
    s_bad += bad != 0;
    free(b); free(sfo);
}

int main(int argc, char** argv)
{
    pc_save_info o;
    made m = { .karma = 1500.0f, .xp = 300, .total = 900, .diff = 1, .powers = 17, .drops = 4, .n_got = 5, .counter = { 1, 2, 3, 4, 5, 6, 7, 8, 9, 0, 11, 12 }, .played = { 1.0f, 2.0f, 3.0f } };
    m.got[0] = number_of(10, -20, 30); m.got[1] = number_of(-1000, 2000, 7); m.got[2] = m.got[1] + 1; m.got[3] = m.got[1] + 2; m.got[4] = 0;
    for (int i = 0; i < NODES; i++) m.state[i] = 3;                   /* all done, but: */
    m.state[10] = m.state[11] = m.state[12] = 0; m.state[17] = 1; m.state[30] = 0xFF; m.state[16] = 1;
    make(&m);

    printf("no game memory\n");
    int r = pc_save_parse(s_b, s_n, &o);
    CHECK(r == 1 && o.ok == 1 && o.karma == 1500.0f && o.karma_max == 3200.0f && o.karma_rank == 2, "karma %.0f of %.0f, rank %d", o.karma, o.karma_max, o.karma_rank);
    CHECK(o.xp == 300 && o.xp_total == 900 && o.difficulty == 1 && o.powers == 17 && o.powers_all == -1 && o.drops == 4 && o.drops_all == 29, "xp, difficulty, powers, dead drops");
    CHECK(o.story_done == -1 && o.story_all == -1 && o.side_done == -1 && o.side_all == -1 && o.shards == -1 && o.shards_all == -1, "missions and shards not known");
    CHECK(o.n_stats == 10 && stat_of(&o, "Enemies defeated") == 4 && stat_of(&o, "Civilians defeated") == 3 && stat_of(&o, "Melee finishers") == 1 && stat_of(&o, "User missions played") == 11, "the counters");
    CHECK(pc_save_now(&o) == 0 && !o.ok, "no running game");

    printf("broken files\n");
    int bad = 0;
    for (uint32_t n = 0; n < s_n - 300u; n++) { uint8_t* c = (uint8_t*)malloc(n ? n : 1); memcpy(c, s_b, n); r = pc_save_parse(c, n, &o); bad += r || !in_range(&o, r); free(c); }
    CHECK(!bad, "cut at every length: never read, no crash");
    CHECK(!pc_save_parse(NULL, 0, &o) && !pc_save_parse(NULL, 100, &o) && o.story_all == -1, "no file");
    const float inf = INFINITY;
    m.karma = NAN; m.xp = -5; m.counter[3] = -7; m.diff = 9; make(&m); r = pc_save_parse(s_b, s_n, &o);
    CHECK(r && o.karma == 0.0f && o.karma_rank == 0 && o.xp == 0 && o.difficulty == -1 && stat_of(&o, "Enemies defeated") == 0, "NaN, counts below 0, a difficulty there is not");
    m.karma = -inf; make(&m); r = pc_save_parse(s_b, s_n, &o); CHECK(r && o.karma == 0.0f, "infinite karma");
    m.karma = -9000.0f; make(&m); r = pc_save_parse(s_b, s_n, &o); CHECK(r && o.karma == -3200.0f && o.karma_rank == -3, "karma past its end");
    static const struct { float k; int rank; } edge[] = { { -3200, -3 }, { -2500, -3 }, { -2499, -2 }, { -1000, -2 }, { -999, -1 }, { -1, -1 }, { 0, 0 }, { 1, 0 }, { 2, 1 }, { 1000, 1 }, { 1001, 2 }, { 2500, 2 }, { 2501, 3 }, { 3200, 3 } };
    bad = 0; for (size_t i = 0; i < sizeof edge / sizeof edge[0]; i++) { m.karma = edge[i].k; make(&m); pc_save_parse(s_b, s_n, &o); bad += o.karma_rank != edge[i].rank; }
    CHECK(!bad, "the ranks' edges");
    m.karma = 1500.0f; m.xp = 300; m.counter[3] = 4; m.diff = 1; make(&m);

    printf("the game's tables\n");
    vm_base = (uint8_t*)calloc(1, GUEST); if (!vm_base) return 2;
    memset(g_ppu_st_pmap, 1, GUEST >> 12);
    CHECK(pc_save_parse(s_b, s_n, &o) && o.story_all == -1 && o.shards == -1, "memory there, tables not");
    tree(); shard_list();
    r = pc_save_parse(s_b, s_n, &o);
    /* story 20 - 3 of the other side - 1 Move = 16; done: 20 - 3 evil - 2 */
    CHECK(r && o.story_all == 16 && o.story_done == 15, "story %d of %d", o.story_done, o.story_all);
    CHECK(o.side_all == 4 + 13 - 3 && o.side_done == 14, "side %d of %d", o.side_done, o.side_all);
    CHECK(o.shards == 2 && o.shards_all == 5, "shards %d of %d (two more of a mission's own do not count)", o.shards, o.shards_all);
    w16(STORY + 0xC, NODES - 1); CHECK(pc_save_parse(s_b, s_n, &o) && o.story_all == -1, "another tree than the file's"); tree();
    w32(LIST + 4 * 20, 0xF0000000u); CHECK(pc_save_parse(s_b, s_n, &o) && o.story_all == -1, "a wild node pointer"); tree();
    w32(STORY + 0x68, 0); CHECK(pc_save_parse(s_b, s_n, &o) && o.side_all == -1, "the tree not loaded yet"); tree();
    w16(ROOT + 8, 0xFFFF); CHECK(pc_save_parse(s_b, s_n, &o) && o.side_all == -1, "too many children"); tree();
    w32(SHARD_DATA + 0x48, 0x7FFFFFFF); CHECK(pc_save_parse(s_b, s_n, &o) && o.shards == -1, "a wild shard count"); shard_list();
    w32(SHARD_DATA + 0x44, 0x9000000); CHECK(pc_save_parse(s_b, s_n, &o) && o.shards == -1, "places in no memory"); shard_list();

    printf("the running game\n");
    CHECK(!pc_save_now(&o), "no world");
    w32(COLE_AT, COLE); w32(COLE, VT_COLE);
    w32(G + G_KARMA, bits(-1200.0f)); w32(G + G_XP, 7); w32(G + G_XP + 4, 70); w32(G + G_DIFFICULTY, 2);
    for (uint32_t i = 0; i < 12; i++) w32(G + G_COUNTERS + 4 * i, 100 + i);
    for (uint32_t i = 0; i < 9; i++) w32(G + G_POWERS + 4 * i, 7);
    w32(G + G_PAIRS, PAIRS); w32(G + G_PAIRS + 4, 3);
    w32(PAIRS, 1); w32(PAIRS + 4, 3); w32(PAIRS + 8, 2); w32(PAIRS + 12, number_of(4, 5, 6)); w32(PAIRS + 16, 2); w32(PAIRS + 20, 99);
    vm_base[NODE + 0x40 * 18 + 8] = 2; vm_base[NODE + 0x40 * 35 + 8] = 3;
    r = pc_save_now(&o);
    CHECK(r == 1 && o.ok && o.karma == -1200.0f && o.karma_rank == -2 && o.xp == 7 && o.xp_total == 70 && o.difficulty == 2 && o.powers == 9, "karma, xp, difficulty, powers");
    CHECK(o.drops == 1 && o.shards == 1 && o.shards_all == 5 && o.story_done == 1 && o.side_done == 1 && stat_of(&o, "Enemies defeated") == 103, "drops, shards, missions, counters");
    w32(G + G_PAIRS + 4, 0xFFFFFFFF); CHECK(!pc_save_now(&o) && !o.ok, "a wild count of pairs");

    printf("bytes turned over\n");
    static uint8_t keep[sizeof s_b]; memcpy(keep, s_b, s_n);
    int good = 0; bad = 0;
    for (int i = 0; i < 300000; i++) {
        const int k = 1 + (int)(rnd() % 4u); uint32_t at[4];
        for (int j = 0; j < k; j++) { at[j] = rnd() % s_n; s_b[at[j]] = (uint8_t)rnd(); }
        r = pc_save_parse(s_b, rnd() % 8u ? s_n : rnd() % s_n, &o); bad += !in_range(&o, r); good += r;
        for (int j = 0; j < k; j++) s_b[at[j]] = keep[at[j]];
    }
    CHECK(!bad && good > 1000, "300000 files, %d still read, no number out of its range", good);

    int with_tree = 0, with_shards = 0, saves = 0; double worst = 0.0;
    memset(vm_base, 0, GUEST);
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-t") && i + 1 < argc) { real_tree(argv[++i]); with_tree = 1; }
        else if (!strcmp(argv[i], "-s") && i + 1 < argc) {
            const uint32_t n = dump_at(PLACES, argv[++i]) / 32u;
            w32(SHARD_OBJECTS, SHARD); w32(SHARD + 0x14, SHARD_DATA); w32(SHARD_DATA + 0x44, PLACES); w32(SHARD_DATA + 0x48, n); with_shards = 1;
        } else { if (!saves++) printf("real saves\n"); real_save(argv[i], with_tree, with_shards, &worst); }
    }
    if (saves) CHECK(worst < 50.0, "%d saves, the slowest takes %.1f us", saves, worst);
    printf(s_bad ? "%d FAILED\n" : "all ok\n", s_bad);
    return s_bad != 0;
}
