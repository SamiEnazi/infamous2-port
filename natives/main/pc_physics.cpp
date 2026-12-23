/* The switches, the hook and the numbers of the PC physics (pc_physics.h). */
#include <stdio.h>

#include "pc_physics.h"
#include "ps3emu/pc_stats.h"

namespace game {
namespace phys {

const pc_phys_host* g_host;
Switches g_on;
Counts g_counts;

/* pc_stats.h: published by count_frame (the step's thread); the two live switches are taken there too, between calls */
static uint64_t* s_st[9];
static Counts s_sent;
static volatile int s_wantPiles, s_wantQueries;
static void setPiles(int on) { s_wantPiles = on; }
static void setQueries(int on) { s_wantQueries = on; }

/* 0x292178 (r3 a part): it leaves its box tree, or its body leaves the world */
static void partRemoved(ppu_context* c, ppu_hook_body body)
{
    boxes_part_removed(argInt(c, 3));
    runBody(c, body);
}
static bool wanted(const char* name)
{
    const char* e = getenv(name);
    return !(e && e[0] == '0' && !e[1]);
}

void pc_physics_install(bool check, bool boxes, bool step, bool queries, bool solver)
{
    g_on = Switches{};
    const pc_phys_host* const h = pc_phys_host_table();
    if (check || !h || h->size < sizeof(pc_phys_host) || !wanted("PS3_PC_PHYS")) {
        pc_switch_add("PS3_PC_PHYS", "Physics", "the PC version of the physics", 0, nullptr);
        fprintf(stderr, "[phys-pc] off (%s)\n", check ? "the PS3 versions are being checked" : !h || h->size < sizeof(pc_phys_host) ? "this engine has no table for it" : "PS3_PC_PHYS=0");
        return;
    }
    g_host = h;
    g_on.step = step && h->narrow_on() && wanted("PS3_PC_PHYS_STEP");
    g_on.tree = g_on.step && boxes && wanted("PS3_PC_PHYS_TREE");
    g_on.sleep = g_on.tree && wanted("PS3_PC_PHYS_SLEEP");
    bool slot = true;
    if (g_on.sleep && !ppu_hook_set(0x00292178, partRemoved)) { slot = false; g_on.sleep = false; }
    g_on.solver = solver && wanted("PS3_PC_PHYS_SOLVER");
    g_on.piles = g_on.solver && wanted("PS3_PC_PHYS_PILES");
    g_on.queries = queries && h->query_on() && wanted("PS3_PC_PHYS_QUERIES");
    g_on.clock = g_on.solver && h->wc_on && h->wc_tier && h->wc_due && h->wc_promote && h->wc_serial && h->wc_enter && h->wc_leave && h->wc_on() && wanted("PS3_PC_PHYS_CLOCK");
    g_on.share = g_on.clock && h->wc_lead && h->wc_steady && h->wc_forget && wanted("PS3_PC_PHYS_SHARE");
    g_on.seconds = (g_on.solver || g_on.sleep) && wanted("PS3_PC_PHYS_SLEEPTIME");
    g_on.floor = g_on.solver && wanted("PS3_PC_PHYS_FLOOR");
    const char* s = getenv("PS3_PC_PHYS_STATS");
    g_on.stats = s && *s && *s != '0';
    s = getenv("PS3_PC_PHYS_CHECK");
    g_on.check = g_on.solver && s && *s && *s != '0';
    fprintf(stderr, "[phys-pc] step %d, trees that stay %d, sleep %d%s, solver %d (large piles whole: %d), queries %d, clock %d (far piles share a step: %d), waits in seconds %d, the floor holds %d%s\n", g_on.step, g_on.tree, g_on.sleep,
            slot ? "" : " (this lift has no slot 00292178: the piles and the quiet bodies are looked at every time)", g_on.solver, g_on.piles, g_on.queries, g_on.clock, g_on.share, g_on.seconds, g_on.floor,
            h->wc_on ? "" : " (no world clock in this engine)");

    static const struct { const char *name, *what; } kRows[9] = {
        {"bodies looked at", "loose bodies the step had to look at"}, {"bodies left alone", "bodies nothing happened around"},
        {"bodies woken", "sleeping bodies woken"}, {"bodies put to sleep", "bodies that came to rest"},
        {"contacts solved", "touching points worked out"}, {"piles solved", "piles of touching bodies worked out"},
        {"piles", "piles of touching bodies"}, {"queries in batches", "line and shape tests done together"},
        {"game calls", "times the physics called back into the game"}};
    for (int i = 0; i < 9; i++) s_st[i] = pc_stat_slot("Physics", kRows[i].name, kRows[i].what, PC_STAT_COUNT);
    s_wantPiles = g_on.piles; s_wantQueries = g_on.queries;
    const bool live = g_on.step;                     /* count_frame runs */
    pc_switch_add("PS3_PC_PHYS", "Physics", "the PC version of the physics", 1, nullptr);
    pc_switch_add("PS3_PC_PHYS_STEP", "Physics", "only bodies something happened around are looked at", g_on.step, nullptr);
    pc_switch_add("PS3_PC_PHYS_TREE", "Physics", "the collision trees are kept, not rebuilt", g_on.tree, nullptr);
    pc_switch_add("PS3_PC_PHYS_SLEEP", "Physics", "resting piles sleep", g_on.sleep, nullptr);
    pc_switch_add("PS3_PC_PHYS_SOLVER", "Physics", "piles are solved by PC code", g_on.solver, nullptr);
    pc_switch_add("PS3_PC_PHYS_PILES", "Physics", "big piles are solved in one piece", g_on.piles, live && g_on.solver ? setPiles : nullptr);
    pc_switch_add("PS3_PC_PHYS_QUERIES", "Physics", "collision tests are done in batches", g_on.queries, live && queries && h->query_on() ? setQueries : nullptr);
    pc_switch_add("PS3_PC_PHYS_CLOCK", "Physics", "far bodies are updated less often", g_on.clock, nullptr);
    pc_switch_add("PS3_PC_PHYS_SLEEPTIME", "Physics", "things come to rest after the same time at every frame rate", g_on.seconds, nullptr);
    pc_switch_add("PS3_PC_PHYS_FLOOR", "Physics", "nothing is pressed through the ground", g_on.floor, nullptr);
}

void count_frame()
{
    if (s_st[0]) {
        const Counts& n = g_counts;
        const uint64_t now[9] = { n.looked, n.kept, n.woken, n.asleep, n.contactsSolved, n.islandsSolved, n.islands, n.queries, n.gameCalls };
        const uint64_t was[9] = { s_sent.looked, s_sent.kept, s_sent.woken, s_sent.asleep, s_sent.contactsSolved, s_sent.islandsSolved, s_sent.islands,
                                  s_sent.queries, s_sent.gameCalls };
        for (int i = 0; i < 9; i++) pc_stat_add(s_st[i], now[i] - was[i]);
        s_sent = n;
        g_on.piles = g_on.solver && s_wantPiles;
        g_on.queries = s_wantQueries != 0;
    }
    static uint32_t s_n;
    if ((!g_on.stats && !g_on.check) || ++s_n < 1200) return;               /* twice a frame: 600 frames */
    const double f = s_n / 2.0;
    s_n = 0;
    const Counts& k = g_counts;
    if (g_on.check)
        fprintf(stderr, "[phys-check] %llu piles looked at again: %llu results that are no numbers, in %llu a contact still goes in by more than 5 (worst %.1f)\n",
                (unsigned long long)k.checked, (unsigned long long)k.checkWrong, (unsigned long long)k.checkIn, (double)k.checkWorst);
    if (!g_on.stats) { g_counts = Counts{}; s_sent = Counts{}; return; }
    fprintf(stderr, "[phys-pc] piles of more than 76 contacts %llu (largest %u contacts), %.1f sweeps each, %llu not still at the end of them; %llu contacts began with their last push, for %llu it was too old\n", (unsigned long long)k.large,
            k.contactsMost, k.large ? (double)k.largeSweeps / (double)k.large : 0.0, (unsigned long long)k.largeOpen,
            (unsigned long long)k.warm, (unsigned long long)k.late);
    fprintf(stderr, "[phys-pc] a frame: bodies %.1f, looked at %.1f (changed %.1f, by turn and changed %llu), contacts made %.1f, swept %.2f; boxes: %.1f dirty, %.1f inside their margin,"
            " %.1f moved, trees rebuilt %.2f of %.2f\n", (double)k.bodies / f, (double)k.looked / f, (double)k.changedStamps / f, (unsigned long long)k.missedWakes, (double)k.contactsNew / f,
            (double)k.sweeps / f, (double)k.dirty / f, (double)k.inside / f, (double)k.moved / f, (double)k.treesOpened / f, (double)(k.treesOpened + k.treesLeft) / f);
    fprintf(stderr, "[phys-pc] a frame: piles %.1f of %.1f bodies (%.1f calm), solved %.1f with %.1f bodies and %.1f contacts (%.1f steps each), not updated %.1f, given up %.2f, bad contacts %llu; woken with their pile"
            " %.2f, asleep %.2f, by turn and needed %llu, too deep %llu, debris %llu; same steps %.2f, piles that share the world's %.2f (kept from it by what hangs on them %.2f); queries %.1f in %.2f batches, left to the game %llu\n",
            (double)k.islands / f, (double)k.bodiesInPiles / f, (double)k.bodiesCalm / f, (double)k.islandsSolved / f, (double)k.bodiesSolved / f, (double)k.contactsSolved / f, (double)k.smallSteps / (double)(k.islandsSolved > k.large ? k.islandsSolved - k.large : 1),
            (double)k.islandsStill / f, (double)k.givenUp / f, (unsigned long long)k.solverRepairs, (double)k.woken / f, (double)k.asleep / f, (unsigned long long)k.missedPiles,
            (unsigned long long)k.unstuck, (unsigned long long)k.debris, (double)k.together / f, (double)k.shared / f, (double)k.hung / f, (double)k.queries / f, (double)k.queryBatches / f, (unsigned long long)k.queriesDeclined);
    g_counts = Counts{};
    s_sent = Counts{};
}

}   /* namespace phys */
}   /* namespace game */
