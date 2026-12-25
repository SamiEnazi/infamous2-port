/* inf2_quicksave.c -- [saves] quick save and quick load (pc_saves.h), and the moment a new game begins. Title knowledge for the
 * v1.04 EBOOT.
 *
 * The game does all of it by its own code; here it is only asked to. What it has (the fn map's names for these are guesses):
 *
 *   G = 0x00A64E20 is the player's progress and its save manager. G+0x9290 is a list of requests {+4 references, +0x14 kind,
 *   +0x18 0 waits / 1 runs / 2 gone / 3 done, +0x1C flags}. The main loop calls the manager's step 0x134650 once a frame, paused or
 *   not: it takes the first request, writes the world's state into G (0x12F1B0), starts a thread (0x13324C(G+0x980, mode, G+0x20))
 *   and, when that is done, does what follows from it.
 *
 *     kind 0  the autosave              0x12F470(G, flags)   mode 4  AutoSave2, no list
 *     kind 1  Continue on the title     0x12F64C(G)          mode 0  ListAutoLoad; no save there = a new game
 *     kind 2  NEW GAME                  0x12F464(G)          mode 3  "save before?"; then the progress starts over
 *     kind 3  SAVE GAME                 0x12F40C(G)          mode 5  the list
 *     kind 4  LOAD GAME                 0x12F400(G)          mode 2  "save before?", save, the list; mode 1 (when there is nothing
 *                                                                    the game would save) the list alone
 *
 *   After a load of kind 4 the step reads the file into G and calls 0x383520: "begin again where the progress says", the same call as
 *   the pause menu's restart. It puts one order into the list of world changes GM+0x3C (GM = 0x00A94E80); that takes the world down
 *   and up, holds the clock meanwhile and asks for an autosave at its end. So:
 *
 *   quick save = kind 0 with mode 4, quick load = kind 4 with mode 1. The save layer sends that one call to the folder we name (90000 is
 *   always the newest quick save that is there: it moves the older ones on, and a load of 90000 takes 90001 when a save broke off). The
 *   request is started here the way the step does it (0x134BA4 / 0x134C18) and not left to it, because the step would take mode 2 for
 *   the load; from there on everything is the step's.
 *
 * What a save holds is the game's rule, as in every save of it: the missions and side work done up to the last checkpoint, and the
 * place: Cole's own, or in a mission the mission's marker (0x12F05C).
 *
 * Refused although the game's own test (0x12DB10: its story world is up and the progress is somebody's) would allow it: while the world
 * changes, when Cole is down, in a cutscene, in the mission creator. The pause menu, from which the game does this, is not there then.
 *
 * Differences from the game's own way, both on purpose: a quick save leaves the "not saved yet since" mark G+0x92AC as it was, so the
 * autosave still comes when it is due; and the clock stands from the start of a quick load, as it does under the pause menu.
 *
 * Everything that touches the game runs on its main thread at one place: after the main loop's timer lists (0x1EF22C), right before the
 * manager's step. The asking side (any thread) sees only the few words that place leaves for it.
 *
 *   PS3_QUICK_SAVE=0                    off, live (the new game's mark stays)
 *   PS3_QUICK_TEXT=1                    the loading screen's text keeps its reading time (15 s) after a quick load too
 *   PS3_QUICK_TEST="save@5,load@12"     seconds after the world is there ("boot@0," first: after the program's start); also load=<folder>,
 *                                       mash (save save load load three times in a second, from another thread). A line a second
 */
#include "../../runtime/ppu/ppu_context.h"
#include "../../include/ps3emu/pc_saves.h"
#include "../../include/ps3emu/ppu_hooks.h"
#include "../../include/ps3emu/ps3_settings.h"
#include "../../include/ps3emu/ps3_title_view.h"
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <pthread.h>
#include <unistd.h>
#endif

extern uint8_t* vm_base;
extern unsigned char g_ppu_st_pmap[1u << 20];
void ppu_store_pm_recheck(uint32_t ea, uint32_t n);
void ppu_lean_st32(uint32_t ea, uint32_t v);
void ppu_lean_st8(uint32_t ea, uint8_t v);
void ps3_indirect_call_to(ppu_context* ctx, uint32_t addr);
unsigned long long ps3_ms_now(void);
int inf2_movie_playing(void);                            /* inf2_movie_skip.c */

enum { G = 0x00A64E20, GM = 0x00A94E80, STORY = 0x00B03210, CREATOR = 0x00B03CF0, COLE_AT = 0x00A6E9E4, CLOCK = 0x00A2C500, KIND_OF_GAME = 0x00A2C7F4 + 88,
       TOP_PAUSE = 0x00A7631C, TOC_ = 0x009DB730, VT_COLE = 0x0093E1E0, IMAGE_END = 0x00BA4000 };
enum { G_KARMA = 0x20, G_XP = 0x30, G_PLACE = 0x64C, G_OP = 0x980, G_LIST = 0x9290, G_OURS = 0x92A1, G_RUNS = 0x92A2, G_CHANGES = 0x92A8, G_SINCE = 0x92AC };
enum { OP_STATE = 0, OP_MODE = 4, OP_SLOT = 0x800C, OP_PREFIX = 0x88C8 };            /* from G+G_OP */
enum { GM_CHANGES = 0x3C, GM_LEVEL = 0xC3F4, GM_AGAIN = 0xC410 /* he died: it begins again */, STORY_STATE = 0x68, STORY_MISSION = 0x7C };
enum { E_REFS = 4, E_KIND = 0x14, E_STATE = 0x18 };
enum { KIND_AUTOSAVE = 0, KIND_CONTINUE = 1, KIND_NEW = 2, KIND_LOAD = 4, MODE_LIST_LOAD = 1, MODE_AUTOSAVE = 4 };
enum { WAITS = 0, RUNS = 1, GONE = 2, DONE = 3 };
enum { FN_ACTORS = 0x002C0020, FN_TIMERS = 0x0007A1AC, FN_ASK_SAVE = 0x0012F470, FN_ASK_LOAD = 0x0012F400, FN_WRITE_DOWN = 0x0012F1B0, FN_START = 0x0013324C,
       FN_FREE = 0x0004C80C, FN_FACTOR = 0x0008908C, FN_PLACE = 0x004AE348 };
enum { O_PARENT = 0x1C, O_OFF = 0x58, O_HELD = 0x64, O_TURN = 0xB0, O_PLACE = 0xE0, C_HP = 0x7F0, PAUSE_FACTOR = 5 };
enum { CARD = 0x00A84530, CARD_STATE = 1156, CARD_SINCE = 1164, CARD_SPOKEN = 1216, CLOCK_TICKS = 0x24, TICKS = 1440 };     /* the loading screen's text */
#define NEVER ((uint32_t)-14400)

typedef uint32_t __attribute__((aligned(1), may_alias)) u32u;
static inline int page(uint32_t ea) { return ea < IMAGE_END || __atomic_load_n(&g_ppu_st_pmap[ea >> 12], __ATOMIC_RELAXED) != 0u; }
static inline int ok(uint32_t ea, uint32_t len) { return ea >= 0x10000u && ea < 0xF0000000u && page(ea) && page(ea + len - 1u); }
static inline uint32_t R32(uint32_t ea) { return ok(ea, 4) ? __builtin_bswap32(*(volatile const u32u*)(vm_base + ea)) : 0u; }
static inline uint32_t R8(uint32_t ea) { return ok(ea, 1) ? *(volatile const uint8_t*)(vm_base + ea) : 0u; }
static inline float RF(uint32_t ea) { const uint32_t u = R32(ea); float f; memcpy(&f, &u, 4); return f; }
static inline int plain(uint32_t ea) { return __atomic_load_n(&g_ppu_st_pmap[ea >> 12], __ATOMIC_RELAXED) == 1u; }
static inline void W32(uint32_t ea, uint32_t v)         /* the lift's own stores (inf2_dlogic.c) */
{
    if (!plain(ea)) { ppu_lean_st32(ea, v); return; }
    *(volatile u32u*)(vm_base + ea) = __builtin_bswap32(v);
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    if (!plain(ea)) ppu_store_pm_recheck(ea, 4);
}
static inline void W8(uint32_t ea, uint8_t v)
{
    if (!plain(ea)) { ppu_lean_st8(ea, v); return; }
    *(volatile uint8_t*)(vm_base + ea) = v;
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    if (!plain(ea)) ppu_store_pm_recheck(ea, 1);
}

/* ---- what both sides see ------------------------------------------------------------------------------------------ */
enum { NO_REASON, NO_GAME, NOT_THIS_GAME, WORLD_CHANGES, IN_CREATOR, HE_IS_DOWN, IN_CUTSCENE };
static const char* const kWhy[] = { "", "no story world is up", "the game does not save in this mode", "the world is being loaded", "the mission creator is open",
                                    "Cole is down", "a cutscene" };
enum { ACT_NONE, ACT_SAVE, ACT_LOAD };
typedef struct { int act; char dir[64]; unsigned long long since; } order;

static int s_on = 1, s_ready;
#ifdef _WIN32
static SRWLOCK s_m = SRWLOCK_INIT;
static void lock(void) { AcquireSRWLockExclusive(&s_m); }
static void unlock(void) { ReleaseSRWLockExclusive(&s_m); }
#else
static pthread_mutex_t s_m = PTHREAD_MUTEX_INITIALIZER;
static void lock(void) { pthread_mutex_lock(&s_m); }
static void unlock(void) { pthread_mutex_unlock(&s_m); }
#endif
/* under s_m: */
static order s_next[2];                                 /* asked for, not begun: at most a save and then a load */
static order s_now;                                     /* the one that runs */
static int s_why;                                       /* why it could not be now */
static int s_game_busy;                                 /* the game's own request: 1 an autosave (it takes a moment), 2 a list, a question */
static unsigned long long s_seen;                       /* the main loop was here (ms) */
static char s_quick[64];                                /* the quick save's folder */

static void refused(int act, const char* why) { fprintf(stderr, "[quicksave] %s refused: %s\n", act == ACT_SAVE ? "save" : "load", why); }

static int ask(int act, const char* dir)
{
    if (!__atomic_load_n(&s_on, __ATOMIC_RELAXED) || !s_ready) return PC_QS_OFF;
    char quick[64];
    lock();
    memcpy(quick, s_quick, sizeof quick);
    const int on_its_way = s_now.act == ACT_LOAD || s_next[0].act == ACT_LOAD || s_next[1].act == ACT_LOAD;
    unlock();
    if (on_its_way) { refused(act, "a load is on its way"); return PC_QS_BUSY; }     /* (without a look at the disk: a key held down stays cheap) */
    const char* to = dir && dir[0] ? dir : quick;
    const int fits = to[0] && strlen(to) < sizeof s_now.dir;
    const int there = act == ACT_LOAD && fits && ps3_savedata_exists(to);    /* (the disk may sleep: not while the game waits for s_m) */

    const unsigned long long t = ps3_ms_now();
    int r = PC_QS_OK;
    const char* why = "";
    lock();
    const int saving = s_now.act == ACT_SAVE || s_next[0].act == ACT_SAVE;
    const int loading = s_now.act == ACT_LOAD || s_next[0].act == ACT_LOAD || s_next[1].act == ACT_LOAD;
    if (loading || (act == ACT_SAVE && saving)) { r = PC_QS_BUSY; why = loading ? "a load is on its way" : "a save is on its way"; }
    else if (!s_seen || (t > s_seen && t - s_seen > 1500)) { r = PC_QS_NOT_NOW; why = "the game does not run"; }
    else if (s_game_busy == 2) { r = PC_QS_BUSY; why = "the game's own save list or a question is open"; }
    else if (s_why) { r = PC_QS_NOT_NOW; why = kWhy[s_why]; }
    else if (!to[0]) { r = PC_QS_NOT_NOW; why = "the game has not named its saves yet"; }
    else if (!fits || (act == ACT_LOAD && !there && !(saving && !strcmp(to, quick)))) { r = PC_QS_NONE; why = "there is no such save"; }
    else {
        order* o = &s_next[s_next[0].act ? 1 : 0];
        o->act = act; o->since = t;
        snprintf(o->dir, sizeof o->dir, "%s", to);
    }
    unlock();
    if (r != PC_QS_OK) refused(act, why);
    return r;
}
int pc_quicksave(void) { return ask(ACT_SAVE, NULL); }
int pc_quickload(const char* dir) { return ask(ACT_LOAD, dir); }
int pc_quicksave_there(void)
{
    char quick[64];
    lock();
    memcpy(quick, s_quick, sizeof quick);
    unlock();
    return quick[0] && ps3_savedata_exists(quick);
}

/* ---- the game's side: its main thread only --------------------------------------------------------------------------------- */
static void call(ppu_context* c, uint32_t fn, uint32_t a, uint32_t b, uint32_t d)     /* the caller keeps the registers */
{
    c->gpr[2] = TOC_; c->gpr[3] = a; c->gpr[4] = b; c->gpr[5] = d;
    ps3_indirect_call_to(c, fn);
}
static void set_factor(ppu_context* c, float f) { c->fpr[1] = f; call(c, FN_FACTOR, CLOCK, PAUSE_FACTOR, 0); }
static void let_go(ppu_context* c, uint32_t e)          /* one reference of a request less */
{
    const uint32_t n = R32(e + E_REFS) - 1u;
    W32(e + E_REFS, n);
    if (!n) call(c, FN_FREE, e, 0, 0);
}
static uint32_t cole(void) { const uint32_t c = R32(COLE_AT); return ok(c, 0x2600u) && R32(c) == VT_COLE ? c : 0u; }

static int why_not(unsigned long long t)
{
    static int play;                                    /* the last frame in which the world went on was the player's own */
    const uint32_t kind = R32(KIND_OF_GAME), level = R32(GM + GM_LEVEL), c = cole();
    if (RF(CLOCK + 0x10u) > 0.0f) play = ps3_title_view_gameplay(t) != 0;
    if (!R8(G + G_OURS)) return NO_GAME;
    if (kind > 11u || !(0xF03u >> kind & 1u)) return NOT_THIS_GAME;                                         /* 0x12C90C */
    if (kind != 8u && !(ok(level, 5) && (R8(level + 2u) | 32u) == 'i' && R8(level + 3u) == '2' && !R8(level + 4u))) return NO_GAME;     /* 0x12DB10 */
    if (R32(STORY + STORY_STATE) != 2u || R32(GM + GM_CHANGES + 4u)) return WORLD_CHANGES;
    if (R32(CREATOR + 8u)) return IN_CREATOR;
    if (!c) return WORLD_CHANGES;
    if (R8(GM + GM_AGAIN) || !(RF(c + C_HP) > 0.0f)) return HE_IS_DOWN;
    if (inf2_movie_playing() || R8(c + O_OFF) || !play) return IN_CUTSCENE;
    return NO_REASON;
}
static int game_busy(void)
{
    const uint32_t n = R32(G + G_LIST + 4u), list = R32(G + G_LIST);
    if (R8(G + G_OP + OP_STATE) || R8(G + G_RUNS)) { if (R32(G + G_OP + OP_MODE) != MODE_AUTOSAVE) return 2; }
    else if (!n) return 0;
    for (uint32_t i = 0; i < n && i < 16u; i++) if (R32(R32(list + 4u * i) + E_KIND) != KIND_AUTOSAVE) return 2;
    return 1;
}
static void name_quick(void)                            /* "<ID>_INFAMOUS2_" is the game's own word for its saves */
{
    char p[33];
    unsigned n = 0;
    for (; n < 32u; n++) { p[n] = (char)R8(G + G_OP + OP_PREFIX + n); if (!p[n]) break; }
    p[n < 32u ? n : 32u] = '\0';
    if (n > 11u && n < 32u && !strcmp(p + n - 11u, "_INFAMOUS2_")) snprintf(s_quick, sizeof s_quick, "%s%d", p, PC_QUICK_DIR_NUMBER);
}

/* the one that runs */
static uint32_t s_entry, s_since;
static int s_stage, s_held, s_changed;                  /* 1 the file, 2 the world */
static unsigned long long s_t0, s_t1;

static struct { float at[3], yaw; int set; } s_stood;    /* where he stood at this session's last save, and how he faced (put_back) */
static void note_place(void)
{
    const uint32_t m = cole();
    s_stood.set = m != 0u;
    for (uint32_t i = 0; i < 3u; i++) s_stood.at[i] = RF(G + G_PLACE + 4u * i);
    if (m) s_stood.yaw = atan2f(RF(m + O_TURN + 4u), RF(m + O_TURN));
}
static int begin(ppu_context* c, const order* o)
{
    const int load = o->act == ACT_LOAD;
    s_since = R32(G + G_SINCE);
    call(c, load ? FN_ASK_LOAD : FN_ASK_SAVE, G, 0, 0);
    const uint32_t e = R32(G + G_LIST + 4u) == 1u ? R32(R32(G + G_LIST)) : 0u;
    if (!ok(e, 32) || R32(e + E_KIND) != (uint32_t)(load ? KIND_LOAD : KIND_AUTOSAVE) || R32(e + E_STATE) != WAITS) return 0;
    W32(e + E_REFS, R32(e + E_REFS) + 1u);              /* so that its end can be read */
    s_entry = e;
    s_held = 0;
    if (load && RF(CLOCK + 0x34u + 4u * PAUSE_FACTOR) == 1.0f) { set_factor(c, 0.0f); s_held = 1; }
    call(c, FN_WRITE_DOWN, G, 0, 0);
    if (!load) note_place();
    W32(e + E_STATE, RUNS);
    W8(G + G_RUNS, 1);
    ps3_savedata_direct(!load, o->dir);
    call(c, FN_START, G + G_OP, load ? MODE_LIST_LOAD : MODE_AUTOSAVE, G + 0x20u);
    return 1;
}
static float s_to[3];                                   /* the loaded file's place */
static int s_exact, s_placed;
static void say(const char* what, const char* dir, double s, double all)
{
    const uint32_t m = R32(STORY + STORY_MISSION);
    fprintf(stderr, "[quicksave] %s %s, %.2f s", what, dir, s);
    if (all > 0.0) fprintf(stderr, ", the world back after %.2f s", all);
    fprintf(stderr, " (at %.0f %.0f %.0f%s, karma %.1f, XP %u)\n", (double)RF(G + G_PLACE), (double)RF(G + G_PLACE + 4u), (double)RF(G + G_PLACE + 8u),
            m ? ", in a mission" : "", (double)RF(G + G_KARMA), R32(G + G_XP));
}
/* Where he stood. The game's own load looks for the start point nearest to the saved place (0x12D910), which can be 200 m away: right for its
 * list, not for "back to where I was". So after a quick save that was made in free roam he is put on the saved place itself, by the game's own
 * MATCH_POSITION_AND_ROTATION (0x4AE348, as the saved spots of cheats.cpp do), as soon as he is in the world: the loading screen is still up,
 * the clock stands, and the city loads around the right place. A mission begins at its checkpoint, as ever. The file holds no facing; that
 * of this session's last save is kept here. */
static int is_quick(const char* dir)
{
    const size_t n = strlen(s_quick);
    return n > 2u && strlen(dir) == n && !strncmp(dir, s_quick, n - 2u);        /* 90000 and the older ones behind it */
}
static float far_off(uint32_t m, const float p[3])
{
    const float x = RF(m + O_PLACE) - p[0], y = RF(m + O_PLACE + 4u) - p[1], z = RF(m + O_PLACE + 8u) - p[2];
    return sqrtf(x * x + y * y + z * z);
}
static void put_back(ppu_context* c)
{
    const uint32_t m = cole();
    if (!s_exact || s_placed >= 30 || !m || R8(m + O_OFF) || (R8(m + O_HELD) && R32(m + O_PARENT)) || R32(STORY + STORY_STATE) != 2u || R32(STORY + STORY_MISSION)) return;
    const float p[3] = { s_to[0], s_to[1], s_to[2] };
    if (!isfinite(p[0]) || !isfinite(p[1]) || !isfinite(p[2]) || (p[0] == 0.0f && p[1] == 0.0f && p[2] == 0.0f) || far_off(m, p) < 25.0f) return;
    float yaw = atan2f(RF(m + O_TURN + 4u), RF(m + O_TURN));
    if (s_stood.set && fabsf(s_stood.at[0] - p[0]) + fabsf(s_stood.at[1] - p[1]) + fabsf(s_stood.at[2] - p[2]) < 1.0f) yaw = s_stood.yaw;
    if (!isfinite(yaw)) yaw = 0.0f;
    const float cs = cosf(yaw), sn = sinf(yaw), rows[16] = { cs, sn, 0, 0, -sn, cs, 0, 0, 0, 0, 1, 0, p[0], p[1], p[2] + 5.0f, 1 };   /* 5 cm above the ground */
    const uint64_t sp = c->gpr[1];
    const uint32_t frame = ((uint32_t)sp & ~15u) - 0x100u, at = frame + 0x80u;     /* below the stack pointer: free at a call */
    for (uint32_t i = 0; i < 16u; i++) { uint32_t u; memcpy(&u, &rows[i], 4); W32(at + 4u * i, u); }
    c->gpr[1] = frame;
    call(c, FN_PLACE, m, at, 0);
    c->gpr[1] = sp;
    s_placed++;
}

/* The loading screen's text stays for its reading time, 15 s in all, though the world is there after a quarter of a second (stage 13 of a world
 * change, 0x3811F0: it waits for the text 0x2DA458 and for the loader 0xB2280). After a quick load the text counts as read; the wait for the
 * loader stays. PS3_QUICK_TEXT=1 = the game's time. */
static int s_text = -1;
static void text_is_read(void)
{
    if (s_text < 0) { const char* e = getenv("PS3_QUICK_TEXT"); s_text = e && *e == '1'; }
    if (s_text || R32(CARD + CARD_STATE) != 2u) return;
    const uint32_t now = R32(CLOCK + CLOCK_TICKS);
    if ((int32_t)(now - R32(CARD + CARD_SINCE)) >= 60 * TICKS) return;
    W8(CARD + CARD_SPOKEN, 1);                          /* a spoken one does not begin any more */
    W32(CARD + CARD_SINCE, now - 60u * TICKS);
}

static void over(void) { s_stage = 0; lock(); s_now.act = ACT_NONE; unlock(); }

/* F5 and F8 in one go, and the save came to nothing: the load behind it meant that save. The one before it (90001) can be hours old. */
static void drop_load(void)
{
    lock();
    const int drop = s_next[0].act == ACT_LOAD && is_quick(s_next[0].dir);
    if (drop) s_next[0].act = ACT_NONE;
    unlock();
    if (drop) refused(ACT_LOAD, "the quick save before it was not made");
}

static void go_on(ppu_context* c, unsigned long long t)
{
    const int load = s_now.act == ACT_LOAD;
    if (s_stage == 1) {
        const uint32_t st = R32(s_entry + E_STATE);
        if (st == WAITS || st == RUNS) return;
        ps3_savedata_direct(0, NULL);                   /* it is used up, or was never asked for */
        let_go(c, s_entry);
        s_entry = 0;
        s_t1 = t;
        if (st != DONE) {
            fprintf(stderr, "[quicksave] %s failed: %s\n", load ? "load" : "save", s_now.dir);
            if (s_held && !R32(GM + GM_CHANGES + 4u) && !R32(TOP_PAUSE)) set_factor(c, 1.0f);
            if (!load) drop_load();
            over();
            return;
        }
        if (load) {
            s_stage = 2;
            s_changed = s_placed = 0;
            s_exact = is_quick(s_now.dir);
            for (uint32_t i = 0; i < 3u; i++) s_to[i] = RF(G + G_PLACE + 4u * i);
            return;
        }
        if (s_since != NEVER) W32(G + G_SINCE, s_since);
        say("saved", s_now.dir, (double)(t - s_t0) * 1e-3, 0.0);
        over();
        return;
    }
    if (R32(GM + GM_CHANGES + 4u)) { s_changed = 1; put_back(c); text_is_read(); return; }
    if (s_changed) put_back(c);                         /* (he was not there before) */
    if (!s_changed && t - s_t1 < 2000) return;
    if (!s_changed && s_held && !R32(TOP_PAUSE)) set_factor(c, 1.0f);        /* the world did not begin again: never leave it standing */
    say("loaded", s_now.dir, (double)(s_t1 - s_t0) * 1e-3, s_changed ? (double)(t - s_t0) * 1e-3 : 0.0);
    over();
}
static void next(ppu_context* c, unsigned long long t)
{
    order o;
    const char* why = NULL;
    lock();
    o = s_next[0];
    if (o.act && s_game_busy == 1 && t - o.since < 10000) o.act = ACT_NONE;  /* its autosave first */
    if (o.act) {
        s_next[0] = s_next[1];
        s_next[1].act = ACT_NONE;
        if (s_why || s_game_busy) why = s_why ? kWhy[s_why] : "the game is saving or loading";
        else s_now = o;
    }
    unlock();
    if (!o.act) return;
    if (!why && o.act == ACT_LOAD && !ps3_savedata_exists(o.dir)) why = "there is no such save";     /* the save before it failed */
    if (!why) {
        s_t0 = t;
        if (begin(c, &o)) { s_stage = 1; return; }
        why = "the game did not take it";
    }
    refused(o.act, why);
    if (o.act == ACT_SAVE) drop_load();
    over();
}

/* A new game: the request NEW GAME is done, or Continue is done without a save (its thread leaves the slot at -1). Loads and deaths come
 * through neither. */
static void new_game(ppu_context* c)
{
    static uint32_t e;
    static int slot;
    if (e) {
        const uint32_t st = R32(e + E_STATE), kind = R32(e + E_KIND);
        const int now = (int)R32(G + G_OP + OP_SLOT);
        if (now >= 0 && R32(e + E_STATE) != WAITS) slot = now;
        if (st == WAITS || st == RUNS) return;
        if (st == DONE && (kind == KIND_NEW || (kind == KIND_CONTINUE && slot < 0))) {
            ps3_savedata_new_game();
            fprintf(stderr, "[quicksave] a new game begins (%s)\n", kind == KIND_NEW ? "NEW GAME" : "there was no save");
        }
        let_go(c, e);
        e = 0;
    }
    const uint32_t n = R32(G + G_LIST + 4u), list = R32(G + G_LIST);
    for (uint32_t i = 0; i < n && i < 16u; i++) {
        const uint32_t x = R32(list + 4u * i), kind = R32(x + E_KIND);
        if (!ok(x, 32) || (kind != KIND_NEW && kind != KIND_CONTINUE)) continue;
        e = x; slot = -1;
        W32(e + E_REFS, R32(e + E_REFS) + 1u);
        return;
    }
}

/* ---- the test ---------------------------------------------------------------------------------------------------------- */
static void mash_now(void)
{
    int r[12];
    for (int i = 0; i < 12; i++) {
        r[i] = i % 4 < 2 ? pc_quicksave() : pc_quickload(NULL);
#ifdef _WIN32
        Sleep(80);
#else
        usleep(80000);
#endif
    }
    fprintf(stderr, "[quicksave-test] mash: save save load load, three times: %d %d %d %d  %d %d %d %d  %d %d %d %d\n", r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8], r[9], r[10], r[11]);
}
#ifdef _WIN32
static DWORD WINAPI mash_main(LPVOID a) { (void)a; mash_now(); return 0; }
static void mash(void) { HANDLE h = CreateThread(NULL, 1u << 16, mash_main, NULL, 0, NULL); if (h) CloseHandle(h); }
#else
static void* mash_main(void* a) { mash_now(); return a; }
static void mash(void) { pthread_t h; if (!pthread_create(&h, NULL, mash_main, NULL)) pthread_detach(h); }
#endif
static void test(unsigned long long t)
{
    static struct { char what[80]; double at; } a[24];
    static int n = -1, i, was = -1;
    static unsigned long long t0, told;
    if (n < 0) {
        const char* e = getenv("PS3_QUICK_TEST");
        n = 0;
        while (e && *e && n < 24) {
            const char* p = strchr(e, '@');
            if (!p || (size_t)(p - e) >= sizeof a[0].what) break;
            snprintf(a[n].what, sizeof a[n].what, "%.*s", (int)(p - e), e);
            a[n++].at = strtod(p + 1, (char**)&e);
            if (*e == ',') e++;
        }
    }
    if (!n) return;
    if (s_why != was) { was = s_why; fprintf(stderr, "[quicksave-test] %s\n", s_why ? kWhy[s_why] : "could be now"); }
    {                                                   /* the stages of a world change (0x380BD8) and how long each one takes */
        static uint32_t stage; static unsigned long long since;
        const uint32_t x = R32(GM + GM_CHANGES + 4u) ? R32(R32(GM + GM_CHANGES)) : 0u, now = x ? R32(x + 0x14u) + 1u : 0u;
        if (now != stage) {
            if (stage) fprintf(stderr, "[quicksave-test] world change: stage %u took %.2f s\n", stage - 1u, (double)(t - since) * 1e-3);
            stage = now; since = t;
            const uint32_t m = cole();
            if (now) fprintf(stderr, "[quicksave-test] world change: stage %u, Cole %s at %.0f %.0f %.0f, a mission %X\n", now - 1u, !m ? "none" : R8(m + O_OFF) ? "off" : "there",
                             m ? (double)RF(m + O_PLACE) : 0.0, m ? (double)RF(m + O_PLACE + 4u) : 0.0, m ? (double)RF(m + O_PLACE + 8u) : 0.0, R32(STORY + STORY_MISSION));
        }
    }
    if (t - told >= 1000) {
        const uint32_t c = cole();
        told = t;
        fprintf(stderr, "[quicksave-test] %.1f s: played %.1f s%s%s, Cole %.0f %.0f %.0f, karma %.1f, XP %u, changes %u, unsaved %d\n", t0 ? (double)(t - t0) * 1e-3 : -1.0, pc_playtime(),
                RF(CLOCK + 0x10u) > 0.0f ? "" : ", the clock stands", R32(TOP_PAUSE) ? ", a menu" : "", c ? (double)RF(c + O_PLACE) : 0.0, c ? (double)RF(c + O_PLACE + 4u) : 0.0,
                c ? (double)RF(c + O_PLACE + 8u) : 0.0, (double)RF(G + G_KARMA), R32(G + G_XP), R32(G + G_CHANGES), R32(G + G_SINCE) != NEVER);
    }
    if (!t0) { if (s_why && strcmp(a[0].what, "boot")) return; t0 = t; }
    for (; i < n && (double)(t - t0) * 1e-3 >= a[i].at; i++) {
        int r = -1;
        if (!strcmp(a[i].what, "save")) r = pc_quicksave();
        else if (!strncmp(a[i].what, "load", 4)) r = pc_quickload(a[i].what[4] == '=' ? a[i].what + 5 : NULL);
        else if (!strcmp(a[i].what, "mash")) mash();
        fprintf(stderr, "[quicksave-test] %s at %.2f s: answer %d\n", a[i].what, (double)(t - t0) * 1e-3, r);
    }
}

/* ---- the place in the main loop --------------------------------------------------------------------------------------- */
static ppu_hook_fn s_prev_actors, s_prev_timers;
static int s_armed;                                     /* the actors' step is over: the next timer lists are 0x1EF22C's */

static void hook_actors(ppu_context* c, ppu_hook_body b)
{
    if (s_prev_actors) s_prev_actors(c, b); else ppu_hook_call(c, b);
    s_armed = 1;
}
static void hook_timers(ppu_context* c, ppu_hook_body b)
{
    if (s_prev_timers) s_prev_timers(c, b); else ppu_hook_call(c, b);
    if (!s_armed) return;
    s_armed = 0;
    const ppu_context keep = *c;
    const unsigned long long t = ps3_ms_now();
    new_game(c);
    lock();
    s_seen = t;
    s_why = why_not(t);
    s_game_busy = s_stage == 1 ? 0 : game_busy();
    if (!s_quick[0]) name_quick();
    unlock();
    if (s_stage) go_on(c, t); else next(c, t);          /* (switched off meanwhile: what runs is brought to its end) */
    test(t);
    *c = keep;
}

static int apply(const char* v) { __atomic_store_n(&s_on, !(v && *v == '0'), __ATOMIC_RELAXED); return 1; }

void inf2_quicksave_install(void)
{
    apply(getenv("PS3_QUICK_SAVE"));
    if (!ppu_hook_exists(FN_ACTORS) || !ppu_hook_exists(FN_TIMERS)) { fprintf(stderr, "[quicksave] not in this build (no hook slot)\n"); return; }
    s_prev_actors = ppu_hook_get(FN_ACTORS);
    s_prev_timers = ppu_hook_get(FN_TIMERS);
    ppu_hook_set(FN_ACTORS, hook_actors);
    ppu_hook_set(FN_TIMERS, hook_timers);
    s_ready = 1;
    ps3_setting_register("PS3_QUICK_SAVE", apply);
    fprintf(stderr, "[quicksave] %s (PS3_QUICK_SAVE)\n", s_on ? "on" : "off");
}
