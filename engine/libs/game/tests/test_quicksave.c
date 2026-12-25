/* Quick save / quick load (inf2_quicksave.c): when it is refused, that every order comes to an end, and that nothing stays held. The real
 * hooks; the game's request list, its save thread and its world change are a small stand-in with the same words in the same places.
 *   clang -std=gnu17 -O1 -msse4.1 -Wno-unknown-attributes -I engine/include engine/libs/game/tests/test_quicksave.c -o t.exe && t.exe */
#include "../inf2_quicksave.c"

uint8_t* vm_base;
unsigned char g_ppu_st_pmap[1u << 20];
void ppu_store_pm_recheck(uint32_t ea, uint32_t n) { (void)ea; (void)n; }
void ppu_lean_st32(uint32_t ea, uint32_t v) { v = __builtin_bswap32(v); memcpy(vm_base + ea, &v, 4); }
void ppu_lean_st8(uint32_t ea, uint8_t v) { vm_base[ea] = v; }
static unsigned long long s_clock = 100000;
unsigned long long ps3_ms_now(void) { return s_clock; }
static int s_movie;
int inf2_movie_playing(void) { return s_movie; }
double pc_playtime(void) { return 0.0; }
int ppu_hook_exists(uint32_t a) { (void)a; return 1; }
static ppu_hook_fn s_h[2];
int ppu_hook_set(uint32_t a, ppu_hook_fn f) { s_h[a == FN_TIMERS] = f; return 1; }
ppu_hook_fn ppu_hook_get(uint32_t a) { (void)a; return NULL; }
void ppu_hook_call(struct ppu_context* c, ppu_hook_body b) { b(c); }
static void body(struct ppu_context* c) { (void)c; }

/* the save layer */
static int s_disk, s_older, s_direct = -1, s_orders, s_new_games;     /* 90000 / 90001 lies on the disk; the order that waits: 1 save, 0 load */
static int s_went = -1;                                     /* the last quick load took 90000 (0) or 90001 (1): savedata_pc.h quick_first */
static char s_direct_dir[64];
int ps3_savedata_exists(const char* d) { return !strcmp(d, "BCES01143_INFAMOUS2_3") || !strcmp(d, "BCES01143_INF2_MISSION_2") || ((s_disk || s_older) && !strcmp(d, "BCES01143_INFAMOUS2_90000")); }
void ps3_savedata_direct(int save, const char* d) { if (d) { if (!save && strstr(d, "_90000")) s_went = s_disk ? 0 : 1; s_direct = save; s_orders++; snprintf(s_direct_dir, sizeof s_direct_dir, "%s", d); } else s_direct = -1; }
void ps3_savedata_new_game(void) { s_new_games++; }

/* the game */
static int s_fail, s_checks, s_freed, s_file_fails, s_takes = 3, s_world_takes = 20, s_file, s_world, s_started;
#define CHECK(c) do { s_checks++; if (!(c)) { s_fail++; printf("FAILED line %d: %s\n", __LINE__, #c); } } while (0)
#define P32 ppu_lean_st32
enum { HEAP = 0x1000000, LEVEL = 0x1100000, COLE = 0x1200000, LIST = 0x1300000, WORLDS = 0x1400000 };
static void PF(uint32_t a, float f) { uint32_t u; memcpy(&u, &f, 4); P32(a, u); }
static uint32_t s_heap = HEAP;
static int s_put, s_read; static float s_turn;
static void at(float x, float y, float z) { PF(COLE + O_PLACE, x); PF(COLE + O_PLACE + 4u, y); PF(COLE + O_PLACE + 8u, z); }
static uint32_t request(uint32_t kind)
{
    const uint32_t e = s_heap, n = R32(G + G_LIST + 4u);
    s_heap += 64;
    P32(e + E_REFS, 1); P32(e + E_KIND, kind); P32(e + E_STATE, WAITS);
    P32(LIST + 4u * n, e); P32(G + G_LIST + 4u, n + 1u);
    return e;
}
void ps3_indirect_call_to(ppu_context* c, uint32_t fn)
{
    const uint32_t a = (uint32_t)c->gpr[3], b = (uint32_t)c->gpr[4];
    if (fn == FN_ASK_SAVE) request(KIND_AUTOSAVE);
    else if (fn == FN_ASK_LOAD) request(KIND_LOAD);
    else if (fn == FN_FREE) s_freed++;
    else if (fn == FN_FACTOR) PF(CLOCK + 0x34u + 4u * b, (float)c->fpr[1]);
    else if (fn == FN_PLACE) {
        CHECK(a == COLE && !(b & 15u) && b < 0x1F00000u && (uint32_t)c->gpr[1] + 0x80u == b);
        for (uint32_t i = 0; i < 3u; i++) P32(COLE + O_PLACE + 4u * i, R32(b + 48u + 4u * i));
        s_turn = atan2f(RF(b + 4u), RF(b)); s_put++;
    }
    else if (fn == FN_START) {
        CHECK(R8(a) == 0);                                 /* never two at once */
        CHECK((b == MODE_AUTOSAVE && s_direct == 1) || (b == MODE_LIST_LOAD && s_direct == 0));
        vm_base[a] = 1; P32(a + OP_MODE, b); s_file = s_takes; s_started++;
    }
}
/* 0x134650, once a pass: the request that runs, then the world */
static void step(void)
{
    if (R8(G + G_OP) == 1u) {
        if (--s_file > 0) return;
        const uint32_t e = R32(LIST), kind = R32(e + E_KIND);
        if (s_direct >= 0 && !s_file_fails && s_direct == 1) s_disk = 1;
        s_direct = -1;
        P32(e + E_STATE, s_file_fails ? GONE : DONE);
        P32(e + E_REFS, R32(e + E_REFS) - 1u);
        P32(G + G_LIST + 4u, R32(G + G_LIST + 4u) - 1u);
        for (uint32_t i = 0; i < R32(G + G_LIST + 4u); i++) P32(LIST + 4u * i, R32(LIST + 4u * i + 4u));
        vm_base[G + G_RUNS] = 0; vm_base[G + G_OP] = 0;
        if (!s_file_fails && (kind == KIND_LOAD || kind == KIND_NEW)) { P32(GM + GM_CHANGES + 4u, 1); s_world = s_world_takes; }
        if (!s_file_fails && kind == KIND_AUTOSAVE) P32(G + G_SINCE, NEVER);
    } else if (R32(G + G_LIST + 4u)) {                      /* its own start */
        P32(R32(LIST) + E_STATE, RUNS); vm_base[G + G_RUNS] = 1; vm_base[G + G_OP] = 1;
        P32(G + G_OP + OP_MODE, R32(R32(LIST) + E_KIND) == KIND_AUTOSAVE ? 4u : 2u); s_file = s_takes;
    }
    P32(CLOCK + CLOCK_TICKS, R32(CLOCK + CLOCK_TICKS) + 23u);
    if (s_world == s_world_takes - 2) { P32(CARD + CARD_STATE, 2); P32(CARD + CARD_SINCE, R32(CLOCK + CLOCK_TICKS)); s_read = 0; }
    if (s_world == 2) { s_read = (int32_t)(R32(CLOCK + CLOCK_TICKS) - R32(CARD + CARD_SINCE)) >= 15 * TICKS; P32(CARD + CARD_STATE, 0); }
    if (s_world > 0 && --s_world == 0) { P32(GM + GM_CHANGES + 4u, 0); PF(CLOCK + 0x34u + 4u * PAUSE_FACTOR, 1.0f); request(KIND_AUTOSAVE); }
}
static ppu_context s_c;
static int s_cam = 1;
static void frame(void)
{
    s_clock += 16;
    if (s_cam) ps3_title_view_mark(1, s_clock); else ps3_title_view_mark(0, s_clock);
    memset(&s_c, 0x5A, sizeof s_c); s_c.gpr[1] = 0x1F00008u;
    const ppu_context was = s_c;
    s_h[0](&s_c, body); s_h[1](&s_c, body);
    CHECK(!memcmp(&was, &s_c, sizeof was));                 /* the registers are the game's */
    step();
}
static void frames(int n) { while (n-- > 0) frame(); }
static float factor(void) { return RF(CLOCK + 0x34u + 4u * PAUSE_FACTOR); }
static int quiet(void) { return !s_stage && !s_now.act && !s_next[0].act && !s_next[1].act && s_direct == -1 && factor() == 1.0f && !R32(G + G_LIST + 4u); }

int main(void)
{
    vm_base = calloc(1, 0x2000000);
    memset(g_ppu_st_pmap, 1, sizeof g_ppu_st_pmap);
    P32(G + G_LIST, LIST);
    P32(COLE_AT, COLE); P32(COLE, VT_COLE); PF(COLE + C_HP, 100.0f);
    P32(GM + GM_LEVEL, LEVEL); memcpy(vm_base + LEVEL, "\0\1i2", 5);
    P32(GM + GM_CHANGES, WORLDS);
    PF(CLOCK + 0x10u, 1.0f); PF(CLOCK + 0x34u + 4u * PAUSE_FACTOR, 1.0f);
    memcpy(vm_base + G + G_OP + OP_PREFIX, "BCES01143_INFAMOUS2_", 21);
    CHECK(pc_quicksave() == PC_QS_OFF);                     /* before the install */
    inf2_quicksave_install();
    CHECK(pc_quicksave() == PC_QS_NOT_NOW);                 /* the main loop has not run yet */
    frame();
    CHECK(pc_quicksave() == PC_QS_NOT_NOW);                 /* the title: nobody's progress */
    vm_base[G + G_OURS] = 1;
    frame(); CHECK(pc_quicksave() == PC_QS_NOT_NOW);        /* the world is not loaded */
    P32(STORY + STORY_STATE, 2);
    frames(40);
    CHECK(pc_quickload(NULL) == PC_QS_NONE && !pc_quicksave_there());
    CHECK(pc_quickload("BCES01143_INFAMOUS2_7") == PC_QS_NONE);
    CHECK(s_started == 0 && quiet());

    /* a save: its mark for the autosave stays, one request freed by nobody but us */
    P32(G + G_SINCE, 1234);
    CHECK(pc_quicksave() == PC_QS_OK && pc_quicksave() == PC_QS_BUSY);
    frames(10);
    CHECK(s_started == 1 && s_disk && s_freed == 1 && R32(G + G_SINCE) == 1234 && quiet() && !strcmp(s_direct_dir, "BCES01143_INFAMOUS2_90000"));
    CHECK(pc_quicksave_there());

    /* a load: nothing moves until the world is there; every key meanwhile is refused */
    CHECK(pc_quickload(NULL) == PC_QS_OK);
    frame(); CHECK(factor() == 0.0f);
    for (int i = 0; i < 12; i++) { CHECK(pc_quicksave() == PC_QS_BUSY && pc_quickload(NULL) == PC_QS_BUSY); frame(); }
    frames(60);
    CHECK(quiet() && s_orders == 2 && s_freed == 2 && s_read);     /* the text counts as read; after the game's own load it does not (below) */

    /* mashed: save, save, load, load: one save and then one load */
    s_started = 0;
    CHECK(pc_quicksave() == PC_QS_OK && pc_quicksave() == PC_QS_BUSY && pc_quickload(NULL) == PC_QS_OK && pc_quickload(NULL) == PC_QS_BUSY);
    frames(100);
    CHECK(quiet() && s_orders == 4);

    /* the first save ever and a load right behind it; and the same when that save fails */
    s_disk = 0;
    CHECK(pc_quicksave() == PC_QS_OK && pc_quickload(NULL) == PC_QS_OK);
    frames(100); CHECK(quiet() && s_orders == 6);
    s_disk = 0; s_file_fails = 1;
    CHECK(pc_quicksave() == PC_QS_OK && pc_quickload(NULL) == PC_QS_OK);
    frames(100); CHECK(quiet() && s_orders == 7 && !s_disk);

    /* only 90001 is there (a save broke off after the older one had moved on): F8 goes back to it. F5 that fails with F8 right behind it: he
     * stays where he is, the old one is not what he asked for; F8 once more takes it */
    s_file_fails = 0; s_disk = 0; s_older = 1;
    CHECK(pc_quicksave_there() && pc_quickload(NULL) == PC_QS_OK);
    frames(100); CHECK(quiet() && s_orders == 8 && s_went == 1);
    s_file_fails = 1; s_went = -1;
    CHECK(pc_quicksave() == PC_QS_OK && pc_quickload(NULL) == PC_QS_OK);
    frames(100); CHECK(quiet() && s_orders == 9 && s_went == -1);
    s_file_fails = 0;
    CHECK(pc_quickload(NULL) == PC_QS_OK); frames(100); CHECK(quiet() && s_orders == 10 && s_went == 1);
    CHECK(pc_quicksave() == PC_QS_OK && pc_quickload(NULL) == PC_QS_OK); frames(100); CHECK(quiet() && s_orders == 12 && s_went == 0);
    s_older = 0; s_file_fails = 1; s_orders = 7;

    /* a load whose file fails: the world goes on, the clock too */
    CHECK(pc_quickload("BCES01143_INF2_MISSION_2") == PC_QS_OK);
    frame(); CHECK(factor() == 0.0f);
    frames(100); CHECK(quiet() && s_orders == 8);
    s_file_fails = 0;

    /* the game's own autosave first, ours after it; its list or question: refused */
    s_disk = 1; s_takes = 30;
    request(KIND_AUTOSAVE); frames(3);
    CHECK(pc_quicksave() == PC_QS_OK); frames(5); CHECK(s_orders == 8);
    frames(100); CHECK(quiet() && s_orders == 9);
    request(KIND_LOAD); frames(3);
    CHECK(pc_quicksave() == PC_QS_BUSY && pc_quickload(NULL) == PC_QS_BUSY);
    frames(150); CHECK(quiet() && s_orders == 9 && !s_read);
    s_takes = 3;

    /* where the game would not */
    PF(COLE + C_HP, 0.0f); frame(); CHECK(pc_quicksave() == PC_QS_NOT_NOW && pc_quickload(NULL) == PC_QS_NOT_NOW); PF(COLE + C_HP, 100.0f);
    vm_base[GM + GM_AGAIN] = 1; frame(); CHECK(pc_quickload(NULL) == PC_QS_NOT_NOW); vm_base[GM + GM_AGAIN] = 0;
    s_movie = 1; frame(); CHECK(pc_quicksave() == PC_QS_NOT_NOW); s_movie = 0;
    s_cam = 0; frame(); CHECK(pc_quicksave() == PC_QS_NOT_NOW); s_cam = 1; frames(40); 
    P32(CREATOR + 8u, 5); frame(); CHECK(pc_quicksave() == PC_QS_NOT_NOW && pc_quickload(NULL) == PC_QS_NOT_NOW); P32(CREATOR + 8u, 0);
    P32(KIND_OF_GAME, 4); frame(); CHECK(pc_quicksave() == PC_QS_NOT_NOW); P32(KIND_OF_GAME, 0);
    memcpy(vm_base + LEVEL + 2, "ti", 2); frame(); CHECK(pc_quicksave() == PC_QS_NOT_NOW); memcpy(vm_base + LEVEL + 2, "i2", 2);
    P32(COLE_AT, 0); frame(); CHECK(pc_quicksave() == PC_QS_NOT_NOW); P32(COLE_AT, COLE);
    frame(); s_clock += 5000; CHECK(pc_quicksave() == PC_QS_NOT_NOW);        /* the main loop hangs or waits */
    frames(40); CHECK(quiet() && s_orders == 9);
    /* allowed when the key went down, not any more when its turn comes */
    CHECK(pc_quickload(NULL) == PC_QS_OK); PF(COLE + C_HP, 0.0f); frame(); CHECK(quiet() && s_orders == 9); PF(COLE + C_HP, 100.0f); frame();

    /* off and on while the game runs; off in the middle of a load: the load is brought to its end */
    CHECK(pc_quickload(NULL) == PC_QS_OK); frame(); apply("0");
    CHECK(pc_quicksave() == PC_QS_OFF && pc_quickload(NULL) == PC_QS_OFF);
    frames(100); CHECK(quiet() && s_orders == 10); apply("1");

    /* the place: a quick save goes back to where he stood, facing as he did; a mission and any other save begin where the game says */
    PF(G + G_PLACE, 1000.0f); PF(G + G_PLACE + 4u, 2000.0f); PF(G + G_PLACE + 8u, 300.0f); at(1000, 2000, 300);
    PF(COLE + O_TURN, 0.0f); PF(COLE + O_TURN + 4u, 2.0f);
    CHECK(pc_quicksave() == PC_QS_OK); frames(100); s_put = 0;
    PF(COLE + O_TURN, 1.0f); PF(COLE + O_TURN + 4u, 0.0f); at(9000, 9000, 0);
    CHECK(pc_quickload(NULL) == PC_QS_OK); frames(100);
    CHECK(s_put == 1 && quiet() && RF(COLE + O_PLACE) == 1000.0f && RF(COLE + O_PLACE + 8u) == 305.0f && fabsf(s_turn - 1.5708f) < 1e-3f);
    at(9000, 9000, 0); CHECK(pc_quickload("BCES01143_INFAMOUS2_3") == PC_QS_OK); frames(100); CHECK(s_put == 1 && quiet());
    P32(STORY + STORY_MISSION, 77); CHECK(pc_quickload(NULL) == PC_QS_OK); frames(100); CHECK(s_put == 1 && quiet()); P32(STORY + STORY_MISSION, 0);
    vm_base[COLE + O_OFF] = 1; frame(); CHECK(pc_quickload(NULL) == PC_QS_NOT_NOW); vm_base[COLE + O_OFF] = 0; frames(3);
    PF(G + G_PLACE, NAN); CHECK(pc_quickload(NULL) == PC_QS_OK); frames(100); CHECK(s_put == 1 && quiet());

    /* a new game: once; Continue without a save too; loads and deaths never */
    CHECK(s_new_games == 0);
    request(KIND_NEW); frames(100); CHECK(s_new_games == 1);
    P32(G + G_OP + OP_SLOT, (uint32_t)-1); request(KIND_CONTINUE); frames(60); CHECK(s_new_games == 2);
    P32(G + G_OP + OP_SLOT, 3); request(KIND_CONTINUE); frames(60); CHECK(s_new_games == 2 && quiet());

    printf("%d checks, %d failed\n", s_checks, s_fail);
    return s_fail != 0;
}
