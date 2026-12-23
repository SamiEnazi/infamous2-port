/* pc_city_cull_gen.inc -- which draw list a mark in the command stream draws (included by pc_city_cull.c; host code).
 *
 * THE PROBLEM. The game's main thread decides, per pass and frame, what the city draws; the walk leaves exactly that out.
 * The city's mark is met on the draw engine's side one to three frames later, or much later after a hitch, and by then
 * the registry has moved on. A mark must draw the set its own frame was built with: the newest one would show an object
 * twice, or lose one for a frame, each time something streams in or out.
 *
 * SO every registry generation that a decision took keeps its draw list until a mark of a newer one has come (marks of
 * a pass come in the order of their decisions). A generation nobody took is replaced at the next change.
 *
 * WHO DRAWS A PASS
 *   TRIAL    the game draws everything; each mark draws the city as well, on top: the same picture. The first time all of
 *            it could be recorded the pass is ON. (MSAA, a pipeline that is not there: it just stays in the trial.)
 *   ON       a decision takes the newest generation: the walk leaves its objects out, its mark draws them
 *   LEAVING  something failed or the pass was refused: decisions own nothing from now on, but the marks still on their
 *            way belong to frames that left the city out: they are drawn, until one comes that owns nothing, or none come
 *   OFF      refused, or it failed too often: the game draws the pass, no marks. After failures only a rest (CG_REST): then
 *            one more trial, and the first failure from there is the next rest, twice as long
 *
 * THREADS: pc_city_cull_take on the game's main thread, pc_city_cull_refuse on any, the rest on the thread that records.
 * The lock is held for a few loads and stores. */
enum { CG_OFF, CG_TRIAL, CG_ON, CG_LEAVING };
static int64_t cg_seconds(void) { return (int64_t)time(NULL); }
int64_t (*city_cull_gen_clock)(void) = cg_seconds;     /* (the test has its own) */
#define CG_LISTS   16u      /* lists kept per pass: the taken generations between the main thread and the GPU, and the newest */
#define CG_LAG     4u       /* presents until a recorded frame has left the GPU (the backend has two in flight) */
#define CG_FAILS   3u       /* a pass that failed so often rests ... */
#define CG_REST    30u      /* ... for so many seconds, twice as long each time, up to 16 times this (each try can cost a picture its city) */
#define CG_CALM    3600u    /* ... unless this many presents lay between */
#define CG_NOMARK  60u      /* presents without a mark after which a leaving pass has left */
#define CG_LOST    64u      /* marks that own nothing, after which the owned ones a leaving pass still waits for were never sent */
#define CG_FORGET  600u     /* presents without a mark after which taken lists are given up */

typedef struct {
    struct city_cull_table t; struct city_cull_soa s;
    uint32_t from, to;              /* the generations it is the list of: they differ in nothing this pass draws */
    uint32_t frame;                 /* the last pc_city_frame it was the newest at */
    uint8_t used, taken;            /* taken: a decision uses it, and no mark of a newer list has come */
} cg_list;
static struct {
    struct city_cull_table build;   /* the newest content, to see changes (and its scratch); with inc only its size is kept */
    struct city_cull_inc inc;       /* (pc_city_lists) what every instance is in the newest list */
    cg_list list[CG_LISTS];
    int newest;                     /* -1 = none */
    int state, next;                /* next: what a leaving pass becomes */
    int real_taken, real_marked;    /* since it is ON: a generation was taken / its mark came */
    uint32_t trial_marks;           /* since it leaves: marks that own nothing */
    uint32_t fails, fail_frame, mark_frame;
    uint32_t rests, rest_s; int64_t rest_from;      /* rest_s: seconds of the rest it is in, 0 = none */
    int said_trial, refused;        /* refused: by pc_city_cull_refuse, for good */
} G[CITY_PASS_COUNT];
static struct {
    int lock, live, soa;            /* live: a backend draws; soa: the CPU culls, lists carry their boxes */
    uint32_t frame, reg_gen; int have_gen;
    uint32_t settled, ring[CG_LAG], nring;
    uint64_t n_check, n_differ;
    uint64_t n_new, n_missed, n_evicted;    /* lists made, marks whose list was gone, taken lists that had to go early */
} GS;
static const char* const k_pass_name[CITY_PASS_COUNT] = { "main picture", "shadow maps" };

static void cg_lock(void)
{
    for (uint32_t n = 0; __atomic_exchange_n(&GS.lock, 1, __ATOMIC_ACQUIRE); n++) {
        if (n >= 256u) {                /* its holder is not running: let it */
#ifdef _WIN32
            Sleep(0);
#else
            sched_yield();
#endif
        }
#if CITY_SSE
        else _mm_pause();
#endif
    }
}
static void cg_unlock(void) { __atomic_store_n(&GS.lock, 0, __ATOMIC_RELEASE); }

/* locked: only the newest list stays */
static void cg_drop_old(uint32_t p) { for (int i = 0; i < (int)CG_LISTS; i++) if (i != G[p].newest) G[p].list[i].used = 0; }
/* locked: no mark of an owned generation is on its way any more */
static void cg_left(uint32_t p)
{
    G[p].state = G[p].next;
    G[p].real_taken = G[p].real_marked = 0;
    cg_drop_old(p);
    if (G[p].newest >= 0) G[p].list[G[p].newest].taken = 0;
    pc_city_set_drawing(p, 0);
}
static void cg_leave(uint32_t p, int next)      /* locked */
{
    if (G[p].state == CG_ON) { G[p].state = CG_LEAVING; G[p].next = next; G[p].trial_marks = 0; }
    else if (next == CG_OFF) { if (G[p].state == CG_LEAVING) G[p].next = CG_OFF; else G[p].state = CG_OFF; }
}

uint32_t pc_city_cull_take(uint32_t p)
{
    if (p >= CITY_PASS_COUNT || !__atomic_load_n(&GS.live, __ATOMIC_ACQUIRE) || !pc_city_live()) return 0;
    uint32_t g = 0;
    cg_lock();
    if (GS.live && G[p].state != CG_OFF) {
        g = CITY_GENERATION_TRIAL;
        if (G[p].state == CG_ON && G[p].newest >= 0) {
            cg_list* e = &G[p].list[G[p].newest];
            e->taken = 1; G[p].real_taken = 1; g = e->to;
        }
    }
    cg_unlock();
    return g;
}
uint32_t pc_city_cull_settled(void) { return __atomic_load_n(&GS.settled, __ATOMIC_ACQUIRE); }
int pc_city_cull_refused(uint32_t p) { return p < CITY_PASS_COUNT && __atomic_load_n(&G[p].state, __ATOMIC_ACQUIRE) == CG_OFF && __atomic_load_n(&GS.live, __ATOMIC_ACQUIRE); }
void pc_city_cull_refuse(uint32_t p, const char* why)
{
    if (p >= CITY_PASS_COUNT) return;
    cg_lock();
    const int was = G[p].refused;
    G[p].refused = 1;
    cg_leave(p, CG_OFF);
    cg_unlock();
    if (!was) fprintf(stderr, "[city-cull] %s: the old path draws it from now on (%s)\n", k_pass_name[p], why);
}

/* a mark: the list it draws, NULL = nothing to draw for it */
const struct city_cull_table* city_cull_gen_mark(uint32_t p, uint32_t g)
{
    cg_list* e = NULL;
    if (p >= CITY_PASS_COUNT || !g) return NULL;
    cg_lock();
    G[p].mark_frame = GS.frame;
    if (g == CITY_GENERATION_TRIAL) {
        /* the first mark that owns nothing ends the leaving; not one from before the pass was ON, whose owned marks are
         * still behind it (none of those was seen yet) */
        if (G[p].state == CG_LEAVING && (!G[p].real_taken || G[p].real_marked || ++G[p].trial_marks >= CG_LOST)) cg_left(p);
        if (G[p].state == CG_TRIAL && G[p].newest >= 0) e = &G[p].list[G[p].newest];
    } else if (G[p].newest >= 0) {          /* its frame left the city out: drawn whatever the state is by now */
        G[p].real_marked = 1;
        for (uint32_t i = 0; i < CG_LISTS; i++) if (G[p].list[i].used && G[p].list[i].from <= g && g <= G[p].list[i].to) e = &G[p].list[i];
        if (!e) {                           /* gone: the nearest newer one, else the newest */
            GS.n_missed++;
            for (uint32_t i = 0; i < CG_LISTS; i++) if (G[p].list[i].used && G[p].list[i].from > g && (!e || G[p].list[i].from < e->from)) e = &G[p].list[i];
            if (!e) e = &G[p].list[G[p].newest];
        }
        for (int i = 0; i < (int)CG_LISTS; i++) if (G[p].list[i].used && i != G[p].newest && G[p].list[i].to < e->from) G[p].list[i].used = 0;
    }
    cg_unlock();
    return e ? &e->t : NULL;
}
/* what became of a mark that had something to draw */
void city_cull_gen_result(uint32_t p, int ok, const char* why)
{
    int say = 0;
    cg_lock();
    if (ok && G[p].state == CG_TRIAL) {
        G[p].state = CG_ON; G[p].real_taken = G[p].real_marked = 0; say = 1;
        pc_city_set_drawing(p, 1);
    } else if (!ok && G[p].state == CG_ON) {
        if (GS.frame - G[p].fail_frame > CG_CALM) G[p].fails = G[p].rests = 0;
        G[p].fail_frame = GS.frame;
        const int off = ++G[p].fails >= CG_FAILS;
        if (off) { G[p].rest_s = CG_REST << (G[p].rests < 4u ? G[p].rests : 4u); G[p].rests++; G[p].rest_from = city_cull_gen_clock(); }
        cg_leave(p, off ? CG_OFF : CG_TRIAL); say = off ? 3 : 2;
    } else if (!ok && G[p].state == CG_TRIAL && !G[p].said_trial) { G[p].said_trial = 1; say = 4; }
    cg_unlock();
    static const char* const what[5] = { "", "the city was drawn whole; from now on the game leaves it out", "not drawn, the old path takes it back for now",
        "not drawn again, the old path draws it for a while", "the old path draws the city as long as it is not drawn here" };
    if (say) fprintf(stderr, "[city-cull] frame %u, %s: %s%s%s\n", GS.frame, k_pass_name[p], what[say], say == 1 ? "" : ": ", say == 1 ? "" : why);
}

/* (PS3_PC_CITY_LISTS=2) the list made from what moved against the one made from everything */
static void cg_check(const struct pc_city_view* reg, uint32_t p, const struct city_cull_table* t)
{
    struct city_cull_table* const b = &G[p].build;
    if (city_cull_table_build(b, reg, p) < 0) return;
    GS.n_check++;
    if (b->nslot == t->nslot && b->ngroup == t->ngroup && !memcmp(b->slot, t->slot, (size_t)b->nslot * sizeof *b->slot) && !memcmp(b->group, t->group, (size_t)b->ngroup * sizeof *b->group)) return;
    if (GS.n_differ++ < 20u) {
        uint32_t k = 0; while (k < b->nslot && k < t->nslot && b->slot[k].instance == t->slot[k].instance && b->slot[k].group == t->slot[k].group) k++;
        fprintf(stderr, "[city-cull] CHECK: generation %u, %s: the list differs from one made whole: %u objects in %u groups, not %u in %u; first at %u; %s, %u moved\n",
                reg->generation, k_pass_name[p], t->nslot, t->ngroup, b->nslot, b->ngroup, k, G[p].inc.all ? "made whole" : "made from the last", G[p].inc.nmv);
    }
}
uint64_t city_cull_checked(uint64_t* differ) { *differ = GS.n_differ; return GS.n_check; }

/* per present, right behind pc_city_frame(frame): the lists of what it published */
void city_cull_gen_frame(const struct pc_city_view* reg, uint32_t frame)
{
    GS.frame = frame;
    if (!GS.have_gen || GS.reg_gen != reg->generation) {
        int ok = 1;
        for (uint32_t p = 0; p < CITY_PASS_COUNT; p++) {
            const int n = G[p].newest, inc = pc_city_lists(), k = inc ? city_cull_inc_keys(&G[p].inc, reg, p) : city_cull_table_build(&G[p].build, reg, p);
            if (k < 0) { ok = 0; continue; }            /* no memory: the newest list stays what it is, asked again */
            if (n >= 0 && (inc ? !k : G[p].list[n].t.stamp == G[p].build.stamp)) {
                if (inc && pc_city_lists() > 1) cg_check(reg, p, &G[p].list[n].t);
                cg_lock(); G[p].list[n].to = reg->generation; cg_unlock();
                continue;
            }
            int i = -1, old = -1;
            for (int j = 0; j < (int)CG_LISTS; j++) {
                if (!G[p].list[j].used) { i = j; break; }
                if (j != n && (old < 0 || G[p].list[j].from < G[p].list[old].from)) old = j;
            }
            if (i < 0) { i = old; GS.n_evicted++; cg_lock(); G[p].list[i].used = 0; cg_unlock(); }
            cg_list* e = &G[p].list[i];
            if ((inc ? city_cull_inc_make(&G[p].inc, n >= 0 ? &G[p].list[n].t : NULL, &e->t) : city_cull_table_copy(&e->t, &G[p].build)) || (GS.soa && city_cull_soa_build(&e->s, &e->t, reg))) { G[p].inc.ok = 0; ok = 0; continue; }
            if (inc && pc_city_lists() > 1) cg_check(reg, p, &e->t);
            else if (inc) { G[p].build.nslot = e->t.nslot; G[p].build.ngroup = e->t.ngroup; }       /* (the log) */
            GS.n_new++;
            cg_lock();
            e->from = e->to = reg->generation; e->taken = 0; e->used = 1; G[p].newest = i;
            if (n >= 0 && !G[p].list[n].taken) G[p].list[n].used = 0;
            cg_unlock();
        }
        if (ok) { GS.reg_gen = reg->generation; GS.have_gen = 1; }
    }
    uint32_t oldest = frame;
    uint32_t again = 0;
    cg_lock();
    for (uint32_t p = 0; p < CITY_PASS_COUNT; p++) {
        const uint32_t quiet = frame - G[p].mark_frame;
        if (G[p].state == CG_LEAVING && quiet > CG_NOMARK) cg_left(p);
        if (G[p].state == CG_OFF && !G[p].refused && G[p].rest_s && (uint64_t)(city_cull_gen_clock() - G[p].rest_from) >= G[p].rest_s) {
            G[p].state = CG_TRIAL; G[p].rest_s = 0; G[p].fails = CG_FAILS - 1u; G[p].fail_frame = frame; again |= 1u << p;
        }
        if (quiet > CG_FORGET) { cg_drop_old(p); if (G[p].newest >= 0) G[p].list[G[p].newest].taken = 0; G[p].mark_frame = frame; }
        if (G[p].newest >= 0 && G[p].list[G[p].newest].to == reg->generation) G[p].list[G[p].newest].frame = frame;
        for (uint32_t i = 0; i < CG_LISTS; i++)
            if (G[p].list[i].used && (int32_t)(G[p].list[i].frame - oldest) < 0) oldest = G[p].list[i].frame;
    }
    cg_unlock();
    for (uint32_t p = 0; p < CITY_PASS_COUNT; p++)
        if (again & 1u << p) fprintf(stderr, "[city-cull] frame %u, %s: rested, tried again\n", frame, k_pass_name[p]);
    if (!GS.nring) for (uint32_t i = 0; i < CG_LAG; i++) GS.ring[i] = oldest;
    const uint32_t k = GS.nring++ % CG_LAG;
    __atomic_store_n(&GS.settled, GS.ring[k], __ATOMIC_RELEASE);        /* as it was CG_LAG presents ago */
    GS.ring[k] = oldest;
}
/* a backend is there (soa: the CPU culls) */
void city_cull_gen_start(int soa)
{
    cg_lock();
    for (uint32_t p = 0; p < CITY_PASS_COUNT; p++) { G[p].newest = -1; G[p].state = G[p].refused ? CG_OFF : CG_TRIAL; }
    GS.soa = soa; GS.have_gen = 0; GS.nring = 0;
    __atomic_store_n(&GS.live, 1, __ATOMIC_RELEASE);
    cg_unlock();
}
void city_cull_gen_stop(void)
{
    cg_lock();
    __atomic_store_n(&GS.live, 0, __ATOMIC_RELEASE);
    cg_unlock();
    for (uint32_t p = 0; p < CITY_PASS_COUNT; p++) {
        if (G[p].state == CG_ON || G[p].state == CG_LEAVING) pc_city_set_drawing(p, 0);
        city_cull_table_free(&G[p].build); city_cull_inc_free(&G[p].inc);
        for (uint32_t i = 0; i < CG_LISTS; i++) { city_cull_table_free(&G[p].list[i].t); city_cull_soa_free(&G[p].list[i].s); }
        const int refused = G[p].refused;
        memset(&G[p], 0, sizeof G[p]);
        G[p].newest = -1; G[p].refused = refused;
    }
}
