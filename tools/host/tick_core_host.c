/* The world tick's scheduler (engine/libs/game/inf2_tick_core.h) against a plain model of the game's lists (tick_core_host.py).
 * A made-up world: entities with parents, items in the two tick lists, members in the phase lists, all in a small guest
 * memory; at random they join, leave, die and come back at the same address, are hung elsewhere, change their tier. */
#include <stdio.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
static unsigned char* vm_base;
static uint64_t s_reads, s_writes;
static inline uint32_t R32(uint32_t a) { uint32_t v; memcpy(&v, vm_base + a, 4); s_reads++; return __builtin_bswap32(v); }
static inline void W32(uint32_t a, uint32_t v) { v = __builtin_bswap32(v); memcpy(vm_base + a, &v, 4); s_writes++; }
#include "../../engine/libs/game/inf2_tick_core.h"

#define MEM (16u << 20)
#define ENT(i) (0x100000u + 0x400u * (uint32_t)(i))         /* entity i; its item at +0xA0, its phase members at +0x200 + 0x10 * p */
#define LISTAT(l) (0x1000u + 0x20u * (uint32_t)(l))
#define SLOTS(l) (0x10000u + 0x8000u * (uint32_t)(l))
#define NE 1500
static struct { int live, tick, phase[10], kind, tier, late, raised, twice; double total, born; float step; uint64_t runs; int last; double got; } E[NE];
static struct { double last, until; int known, frame, yes, no; float dt; uint32_t lead; } C[NE];   /* the test's clock: it follows inf2_worldclock.c's rules */
static double s_now;
static int s_bad, s_frame, s_forgets, s_promotes, s_twice;
#define CHECK(x, ...) do { if (!(x)) { if (s_bad++ < 12) { printf("FAILED line %d frame %d: %s: ", __LINE__, s_frame, #x); printf(__VA_ARGS__); printf("\n"); } } } while (0)
static uint64_t s_x = 88172645463325252ull;
static uint32_t rnd(uint32_t n) { s_x ^= s_x << 13; s_x ^= s_x >> 7; s_x ^= s_x << 17; return (uint32_t)(s_x >> 20) % n; }
static int entOf(uint32_t a) { return (int)((a - 0x100000u) / 0x400u); }

static tk_class TK_CLASSIFY(void* ctx, int list, uint32_t obj)
{
    (void)ctx;
    const int i = entOf(obj);
    tk_class c = { ENT(i), TK_SCHED, 0 };
    if (E[i].kind == 1 && list >= TK_TICK0) c.cat = TK_EVERY;          /* an unknown class of item */
    if (E[i].kind == 2 && list < TK_TICK0 && !E[i].twice++) { c.cat = TK_ALONE; c.e = 0; c.flags |= TK_LATE; }     /* its entity is not there yet */
    if (E[i].kind == 3 && list < TK_TICK0) { c.cat = TK_ALONE; c.e = 0; }
    if (E[i].kind == 4 && list >= TK_TICK0) c.flags |= TK_ASKPARENT;
    return c;
}
static uint64_t s_asked;
static uint32_t TK_PARENT(void* ctx, uint32_t e, uint32_t item, int ask) { (void)ctx; (void)item; s_asked += (uint64_t)ask; return R32(e + 0x1C); }
static int leadOf(uint32_t e) { const uint32_t l = C[entOf(e)].lead; return entOf(l ? l : e); }
static int fTier(uint32_t e) { const int i = leadOf(e); return !C[i].known || s_now < C[i].until ? 0 : E[i].tier; }      /* never asked about: 0 */
static int s_brain;
static int fTurn(uint32_t e)
{
    static const double period[4] = { 0, 1.0 / 30, 1.0 / 15, 1.0 / 7.5 };
    const int i = leadOf(e);
    if (!C[i].known || s_now - C[i].last + 1e-4 >= period[fTier(ENT(i))]) return 1;
    C[i].no = s_frame + 1;                                      /* told no: for the whole frame */
    return 0;
}
static int fDue(uint32_t e, float* dt)
{
    static const double period[4] = { 0, 1.0 / 30, 1.0 / 15, 1.0 / 7.5 };
    const int i = leadOf(e);
    CHECK(s_brain || !C[entOf(e)].lead, "a member is asked itself");
    if (C[i].known && C[i].no == s_frame + 1) { *dt = 0; return 0; }
    if (C[i].known && C[i].frame == s_frame) { *dt = C[i].dt; s_twice++; return C[i].yes; }       /* the same answer all frame */
    const double d = C[i].known ? s_now - C[i].last : 0;
    C[i].yes = !C[i].known || d + 1e-4 >= period[fTier(ENT(i))];
    C[i].known = 1; C[i].frame = s_frame;
    *dt = C[i].dt = (float)d;
    if (C[i].yes) C[i].last = s_now;
    return C[i].yes;
}
static void fPromote(uint32_t e, float s) { const int i = leadOf(e); if (!C[i].known) { C[i].known = 1; C[i].last = s_now - T.dt; } C[i].until = s_now + s; s_promotes++; }
static void fForget(uint32_t e) { C[entOf(e)].known = 0; C[entOf(e)].until = 0; C[entOf(e)].lead = 0; s_forgets++; }
static int s_leads;
static void fLead(uint32_t e, uint32_t lead)
{
    const int i = entOf(e);
    CHECK(lead != e && lead != C[i].lead, "told twice"); s_leads++;
    C[i].lead = lead;
    if (!lead) { C[i].known = 1; C[i].last = s_now - T.dt; C[i].until = s_now + 0.5; }       /* by itself: every frame at first */
}

static void join(int l, uint32_t obj) { const uint32_t n = R32(LISTAT(l) + 4); W32(SLOTS(l) + 4 * n, obj); W32(obj + 4, n); W32(LISTAT(l) + 4, n + 1); }
static void leave(int l, uint32_t obj) { const uint32_t k = R32(obj + 4); CHECK(R32(SLOTS(l) + 4 * k) == obj, "slot %u of list %d", k, l); W32(SLOTS(l) + 4 * k, 0); W32(obj + 4, 0xFFFFFFFFu); }
static int hangsOn(int a, int b) { for (int n = 0; n < NE; n++) { const uint32_t up = R32(ENT(a) + 0x1C); if (!up) return 0; a = entOf(up); if (a == b) return 1; } return 1; }
static void kill1(int i)
{
    if (E[i].tick) leave(TK_TICK0 + E[i].tick - 1, ENT(i) + 0xA0);
    for (int p = 0; p < 10; p++) if (E[i].phase[p]) leave(p, ENT(i) + 0x200 + 0x10 * (uint32_t)p);
    for (int j = 0; j < NE; j++) if (E[j].live && R32(ENT(j) + 0x1C) == ENT(i)) { W32(ENT(j) + 0x1C, 0); tk_reparented(0, ENT(j)); }
    memset(&E[i], 0, sizeof E[i]);
}
static void make(int i)
{
    memset(&E[i], 0, sizeof E[i]);
    E[i].live = 1; E[i].kind = rnd(12) < 7 ? 0 : (int)rnd(5); E[i].tier = (int)rnd(4); E[i].last = s_frame - 1; E[i].born = s_now;
    if (E[i].kind == 1 && rnd(4)) E[i].kind = 0;
    W32(ENT(i) + 0x1C, 0);
    if (rnd(3) == 0) { const int p = (int)rnd(NE); if (E[p].live && p != i && !hangsOn(p, i)) W32(ENT(i) + 0x1C, ENT(p)); }
    E[i].tick = rnd(12) ? 1 : 2;
    join(TK_TICK0 + E[i].tick - 1, ENT(i) + 0xA0);
    for (int p = 0; p < 10; p++) if (rnd(8) == 0) { E[i].phase[p] = 1; join(p, ENT(i) + 0x200 + 0x10 * (uint32_t)p); }
}

static int s_ran[NE][3];                                      /* this frame: phases run, tick run, first list */
static uint64_t s_visits, s_members, s_raised, s_brains, s_midway;
static void note(int list, int32_t k)
{
    const int i = entOf(T.l[list].obj[k]);
    const float st = tk_step(list, k);
    s_visits++;
    CHECK(E[i].live, "entity %d is dead", i);
    if (list >= TK_TICK0) { s_ran[i][1]++; const double d = st > 0 ? st : T.still ? 0 : T.dt; E[i].got += d; E[i].runs++; E[i].last = s_frame; CHECK(d <= TK_MAX_DT + 1e-6, "step %f", d); }
    else s_ran[i][0] |= 1 << list;
}
static void runList(int list)
{
    tk_list* l = &T.l[list];
    if (list < TK_TICK0) tk_sync(0, list); else tk_refresh(0, list);
    const int32_t n = l->n;
    s_members += (uint64_t)n;
    if (list >= TK_TICK0 && !T.still)                         /* what C3's transform pass does: some items tick though their tree is not due */
        for (int c = 0; c < 6 && n; c++) { const int32_t k = (int32_t)rnd((uint32_t)n); if (l->obj[k] && l->row[k] >= 0 && !l->due[k]) { l->due[k] = 1; E[entOf(l->obj[k])].raised = 1; s_raised++; } }
    for (int32_t k = tk_next_set(l->due, 0, n); k < n; k = tk_next_set(l->due, k + 1, n)) {
        if (!l->obj[k]) continue;
        CHECK(R32(l->obj[k] + 4) == (uint32_t)k && R32(SLOTS(list) + 4u * (uint32_t)k) == l->obj[k], "list %d slot %d", list, k);
        if (list >= TK_TICK0) {
            const int i = entOf(l->obj[k]);
            const uint32_t up = R32(ENT(i) + 0x1C);
            if (up && E[entOf(up)].tick == E[i].tick) CHECK(l->parent[k] >= 0 && l->parent[k] < k && l->obj[l->parent[k]] == up + 0xA0, "entity %d parent slot %d of %d", i, l->parent[k], k);
            else CHECK(l->parent[k] == -1, "entity %d has parent slot %d", i, l->parent[k]);
        }
        note(list, k);
        if (list >= TK_TICK0) tk_ticked(list, k);
    }
}
int main(void)
{
    vm_base = (unsigned char*)calloc(1, MEM);
    for (int l = 0; l < TK_LISTS; l++) { W32(LISTAT(l), SLOTS(l)); T.l[l].at = LISTAT(l); }
    T.fn = (tk_clock_fns){ fTier, fTurn, fDue, fPromote, fForget, fLead };
    for (int i = 0; i < 700; i++) make(i);
    for (int i = 0; i < NE; i++) E[i].last = -1;
    uint64_t trees = 0, due = 0, quietReads = 0, quiet = 0;
    for (s_frame = 0; s_frame < 40000; s_frame++) {
        const int calm = s_frame % 4000 >= 3000;              /* a quarter of the time nothing changes */
        const float dt = s_frame % 977 == 5 ? 0.0f : s_frame % 8000 < 4000 ? 1.0f / 60 : 1.0f / 144;
        if (!calm)
            for (uint32_t c = rnd(4); c; c--) {
                const int i = (int)rnd(NE);
                switch (rnd(6)) {
                case 0: if (!E[i].live) make(i); break;
                case 1: if (E[i].live && rnd(2)) { kill1(i); if (rnd(2)) make(i); } break;      /* often back at the same address at once */
                case 2: if (E[i].live) { const int p = (int)rnd(NE); if (E[p].live && p != i && !hangsOn(p, i)) { W32(ENT(i) + 0x1C, rnd(3) ? ENT(p) : 0); tk_reparented(0, ENT(i)); } } break;
                case 3: if (E[i].live) E[i].tier = (int)rnd(4); break;
                case 4: if (E[i].live && !E[i].phase[0]) { E[i].phase[0] = 1; join(0, ENT(i) + 0x200); } break;
                case 5: if (E[i].live && E[i].phase[0]) { leave(0, ENT(i) + 0x200); E[i].phase[0] = 0; } break;
                }
            }
        s_now += dt;
        memset(s_ran, 0, sizeof s_ran);
        for (int i = 0; i < NE; i++) if (E[i].live) E[i].total += dt;
        const uint64_t r0 = s_reads, a0 = s_asked;
        CHECK(tk_begin(0, dt, dt, 0), "memory");
        if (calm && s_frame % 4000 > 3050) { quiet++; quietReads += s_reads - r0 - (s_asked - a0); }
        for (int i = 0; i < NE; i++) E[i].late = E[i].raised = 0;
        if (dt > 0)                                           /* a brain: promotes its character in the middle of the frame, then asks the clock itself */
            for (int c = 0; c < 6; c++) {
                const int i = (int)rnd(NE); const int32_t r = E[i].live ? tk_find(ENT(i)) : -1; float d;
                if (r < 0 || !E[i].tick) continue;
                if (rnd(12) == 0) fPromote(ENT(i), 0.05f);
                s_brain = 1; const int yes = fDue(ENT(i), &d); s_brain = 0;
                const tk_tree* g = &T.t[T.r[r].tree];
                CHECK(!yes || g->due, "the brain of %d thinks, its body stands", i);
                if (!yes && !g->every) CHECK(!T.r[T.t[T.r[r].tree].top].turn, "the body of %d runs, its brain does not", i);
                s_brains++;
            }
        for (int p = 0; p < 5; p++) {
            if (!calm && rnd(40) == 0) { for (int i = 0; i < NE; i++) if (!E[i].live) { make(i); E[i].total = 0; E[i].late = 1; break; } }   /* born during the phases */
            for (int c = calm ? 0 : (int)rnd(3); c; c--) {     /* the phases' own work: somebody dies, or hangs elsewhere, or a member leaves its list */
                const int i = (int)rnd(NE), o = (int)rnd(NE);
                if (!E[i].live) continue;
                for (int j = 0; j < NE; j++) if (E[j].live && R32(ENT(j) + 0x1C) == ENT(i)) E[j].late = 1;
                if (rnd(3) == 0) { kill1(i); s_midway++; }
                else if (E[o].live && o != i && !hangsOn(o, i)) { W32(ENT(i) + 0x1C, ENT(o)); tk_reparented(0, ENT(i)); s_midway++; for (int j = 0; j < NE; j++) if (E[j].live && hangsOn(j, i)) E[j].late = 1; E[i].late = 1; }
            }
            runList(p);
        }
        for (int l = TK_TICK0; l < TK_LISTS; l++) {
            runList(l);
            if (!calm && l == TK_TICK0 && rnd(6) == 0) {       /* and between the two tick lists */
                const int i = (int)rnd(NE);
                if (E[i].live) { for (int j = 0; j < NE; j++) if (E[j].live && R32(ENT(j) + 0x1C) == ENT(i)) E[j].late = 1; kill1(i); s_midway++; }
            }
        }
        for (int p = 5; p < 10; p++) runList(p);
        for (int i = 0; i < NE; i++) {
            if (!E[i].live) continue;
            CHECK(s_ran[i][1] <= 1, "entity %d ticked %d times", i, s_ran[i][1]);
            if (dt == 0 && !E[i].late) CHECK(s_ran[i][1] == 1, "entity %d not ticked while the game stands", i);
            const int32_t r = tk_find(ENT(i));
            CHECK(r >= 0, "entity %d has no row", i);
            if (r < 0) continue;
            if (E[i].kind == 1) CHECK(s_ran[i][1] == 1, "entity %d has to run every frame", i);
            const uint32_t up = R32(ENT(i) + 0x1C);
            { int a = i; for (int g = 0; g < NE && R32(ENT(a) + 0x1C); g++) a = entOf(R32(ENT(a) + 0x1C));
              CHECK(C[i].lead == (a == i ? 0u : ENT(a)), "entity %d runs with %d, the clock was told %08X", i, a, C[i].lead); }
            if (up) CHECK(T.r[tk_find(up)].tree == T.r[r].tree, "entity %d and its parent are in different trees", i);
            /* all its phases in the frame of its tick */
            if (!E[i].late && !E[i].raised && s_ran[i][1]) for (int p = 0; p < 10; p++) if (E[i].phase[p] && E[i].kind != 3) CHECK(s_ran[i][0] >> p & 1, "entity %d ticked without its phase %d", i, p);
            /* who is due runs as often as the clock's tier for its top says, whoever hangs on it */
            if (s_ran[i][1] && !E[i].raised && !E[i].late && E[i].runs > 1 && up && E[i].tick == E[entOf(up)].tick) CHECK(s_ran[entOf(up)][1] == 1, "entity %d ran without its parent", i);
            { int a = i; for (int g = 0; g < NE && R32(ENT(a) + 0x1C); g++) a = entOf(R32(ENT(a) + 0x1C));
              if (calm && s_frame % 4000 > 3050 && E[a].tier == 0) CHECK(s_ran[i][1] == 1, "entity %d hangs on one that runs every frame", i); }
            if (!s_ran[i][1]) CHECK((s_frame - E[i].last) * (double)(1.0 / 144) < 2 * 0.134 + 0.02, "entity %d not ticked for %d frames", i, s_frame - E[i].last);
        }
        /* no time is lost or given twice: what each got = its life, but for the step it still waits for */
        if (s_frame % 500 == 499)
            for (int i = 0; i < NE; i++) if (E[i].live && E[i].runs > 3) { const double d = E[i].total - E[i].got; CHECK(d > -0.02 && d < 0.17, "entity %d lived %f, got %f", i, E[i].total, E[i].got); }
        for (int l = 0; l < TK_LISTS; l++) {                  /* the guest's lists are whole */
            int32_t live = 0;
            for (uint32_t k = 0; k < R32(LISTAT(l) + 4); k++) { const uint32_t o = R32(SLOTS(l) + 4 * k); if (o) { live++; CHECK(R32(o + 4) == k, "list %d slot %u", l, k); } }
            int32_t want = 0;
            for (int i = 0; i < NE; i++) want += l < TK_TICK0 ? E[i].phase[l] : E[i].tick == l - TK_TICK0 + 1;
            CHECK(live == want, "list %d has %d, should have %d", l, live, want);
        }
        trees += (uint64_t)T.nt; for (int32_t t = 0; t < T.nt; t++) due += T.t[t].due;
        if (s_bad > 12) break;
    }
    /* a ring of parents must not hang it */
    { int a = -1, b = -1; for (int i = 0; i < NE; i++) if (E[i].live && E[i].tick == 1) { if (a < 0) a = i; else { b = i; break; } }
      W32(ENT(a) + 0x1C, ENT(b)); W32(ENT(b) + 0x1C, ENT(a)); tk_reparented(0, ENT(a)); tk_reparented(0, ENT(b));
      CHECK(tk_begin(0, 1.0f / 60, 1.0f / 60, 0), "ring"); CHECK(tk_begin(0, NAN, INFINITY, 0), "bad clock"); }
    printf("%d frames, %d checks failed; %.0f trees, %.1f%% due a frame; %llu of %llu members visited; %llu regroupings, %llu reorders, %llu compactions, %llu raised; guest reads at the start of a frame without changes %.1f; %d forgotten, %d leads told, %llu brains asked, %llu changes in the middle of a frame\n",
           s_frame, s_bad, (double)trees / s_frame, 100.0 * (double)due / (double)trees, (unsigned long long)s_visits, (unsigned long long)s_members, (unsigned long long)T.st.regroups,
           (unsigned long long)T.st.reorders, (unsigned long long)T.st.compactions, (unsigned long long)s_raised, quiet ? (double)quietReads / (double)quiet : 0.0, s_forgets, s_leads, (unsigned long long)s_brains, (unsigned long long)s_midway);
    return s_bad != 0;
}
