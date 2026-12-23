/* The game's timers with the scripts' held waits (natives/main/frame_house.cpp group 62 + pc_house.cpp), over a small guest
 * memory: scripts that ask "did the button go down?" (true in the one frame of the press) and wait(0), beside ordinary timers,
 * at frame rates from 30 to 600. Told: no press is missed by any script (with PS3_PC_SCRIPTPRESS=0: how many are), the
 * scripts look about 30 times a second, no ordinary timer runs early, late or out of its order, none is lost or runs twice.
 * Run by test_script_waits.py. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <vector>
#include "../../natives/main/pc_house.h"
#include "../../natives/main/frame_house.h"
#include "ps3emu/ps3_title_view.h"
using namespace game;

extern "C" {
uint8_t* vm_base;
unsigned char g_ppu_st_pmap[1u << 20];
PPU_THREAD_LOCAL void (*g_trampoline_fn)(void*);
void ppu_lean_st32(uint32_t, uint32_t) { abort(); }
void ppu_store_pm_recheck(uint32_t, uint32_t) { }
int ppu_hook_set(uint32_t, ppu_hook_fn) { return 1; }
static double s_ms;
unsigned long long ps3_ms_now(void) { return (unsigned long long)s_ms; }
static float s_step;
void wc_enter(float dt) { s_step = dt; }
void wc_leave(void) { s_step = 0; }
}
static uint32_t s_r = 99;
static float rnd() { s_r = s_r * 1664525u + 1013904223u; return (float)(s_r >> 8) / 16777216.0f; }
static int s_bad;
#define CHECK(x, ...) do { if (!(x)) { if (s_bad++ < 10) { printf("line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } } while (0)

enum : uint32_t { kRun = 0x1000, kEnd = 0x1010, kFree = 0x1020, kClock = 0x00A2C500, kPads = 0x00A73130, kGuards = 0x00BA3F5C,
                  kCounter = 0x00BA4000, kOwner = 0x00BA4100, kVt = 0x00BA4200, kCmp = 0x00BA4300, kTimers = 0x00C00000, kStack = 0x00F00000 };
struct Timer { bool script; int who; uint32_t due; };
static Timer s_t[4096];
static uint32_t s_next;                                         /* the timers' memory, handed out in turn */
static uint32_t s_pressAt, s_runs, s_early, s_lastDue, s_order;
struct Script { uint32_t looks, seen; bool here; };
static std::vector<Script> s_scripts;
static uint64_t s_alive;

static Addr objectOf(uint32_t i) { return kTimers + 0x40 * i; }
static void start(ppu_context* c, bool script, int who, uint32_t ticks)
{
    const uint32_t i = s_next++ & 4095;
    const uint32_t due = load32(kClock + 4) + ticks;
    s_t[i] = Timer{script, who, due};
    c->gpr[3] = objectOf(i); c->gpr[4] = due; c->gpr[5] = 0;
    c->lr = script ? 0x00037A24 : 0x00012345;
    CHECK(timer_start(c), "a start declined");
    s_alive++;
}
static void unlink(Addr t)                                      /* 0x7A75C / 0x64EC48 */
{
    for (Addr g = load32(kGuards); g; g = load32(g + 4))
        if (load32(g) == t + 0x18) store32(g, load32(t + 0x1C) ? load32(t + 0x1C) + 0x18 : load32(t + 0x20));
    const Addr next = load32(t + 0x18), prev = load32(t + 0x1C), list = load32(t + 0x20);
    if (prev) store32(prev + 0x18, next); else store32(list, next);
    if (next) store32(next + 0x1C, prev); else store32(list + 4, prev);
}
namespace game {
bool g_nanCheck;
void nanHitAt(int, const char*, const char*, Addr, uint32_t) { }
bool groupOn(int) { return true; }
void call(ppu_context* c, Method m, uint32_t)
{
    const Addr t = argInt(c, 3);
    if (m.code == 0x0064EBE8) { store32(kGuards, load32(t + 4)); return; }
    Timer& o = s_t[(t - kTimers) / 0x40];
    const uint32_t now = load32(kClock + 4);
    if (m.code == kRun) {
        if (o.script) {
            Script& s = s_scripts[(size_t)o.who];
            s.looks++;
            s.seen += load32(kPads + 0x24 + 4 * 5) == load32(kClock + 0x24);
            start(c, true, o.who, 1);
        } else {
            CHECK((int32_t)(now - o.due) >= 0, "a timer ran %d ticks early", (int)(o.due - now));
            CHECK((int32_t)(o.due - s_lastDue) >= 0, "out of order");
            s_lastDue = o.due;
            s_early += (int32_t)(now - o.due) > (int32_t)s_order;     /* later than the frame it was due in */
            s_runs++;
        }
    } else if (m.code == kEnd) { unlink(t); s_alive--; }
    else CHECK(false, "a call of %X", m.code);
}
}

int main()
{
    vm_base = (uint8_t*)calloc(1, 0x01000000);
    memset(g_ppu_st_pmap, 1, sizeof g_ppu_st_pmap);
    const uint32_t vt[4] = {kRun, kEnd, 0, kFree};
    for (uint32_t i = 0; i < 4; i++) { store32(kVt + 4 * i, kVt + 0x40 + 8 * i); store32(kVt + 0x40 + 8 * i, vt[i]); }
    store32(0x009A06F4, kCounter); store32(0x009A06F8, kOwner + 0x20); store32(0x009A06FC, kGuards);
    storeFloat(0x009A0700, 1.0f / 1440.0f); storeFloat(0x009A0708, 0.0f);
    store32(0x009A0710, kVt); store32(0x009A0714, kClock);
    store32(0x009A0718, kOwner + 0x28); store32(0x009A071C, kOwner + 0x28); store32(0x009A0720, kCmp); store32(kCmp, 0x00079B40);
    store32(0x009A0724, kOwner + 0x30); store32(0x009A0728, kOwner + 0x30);
    store32(kCounter, 1);
    pc_house_install();
    const char* e = getenv("PS3_PC_SCRIPTPRESS");
    const bool press = !(e && e[0] == '0');
    static ppu_context ctx;
    ppu_context* c = &ctx;
    c->gpr[1] = kStack;
    static const int fps[] = {30, 60, 61, 90, 144, 240, 300, 600};
    for (int f : fps) {
        s_scripts.assign(12, Script{});
        for (int i = 0; i < 12; i++) start(c, true, i, 1 + (uint32_t)i % 3);
        double t = 0, next = 0.5;
        uint32_t presses = 0;
        const uint32_t base = load32(kClock + 4);
        s_runs = s_early = 0;
        uint32_t started = 0;
        const int frames = 60 * f;
        for (int k = 0; k < frames; k++) {
            t += 1.0 / f; s_ms += 1000.0 / f;
            const uint32_t before = load32(kClock + 4), now = base + (uint32_t)(t * 1440.0);
            s_order = now - before + 1;
            store32(kClock + 4, now); store32(kClock + 0x24, now + 777); storeFloat(kClock + 8, (float)(1.0 / f));
            ps3_title_view_mark(1, ps3_ms_now());
            if (t > next && k + f < frames) { store32(kPads + 0x24 + 4 * 5, now + 777); presses++; next = t + 0.15 + 0.4 * rnd(); }
            for (int i = 0; i < 2; i++) if (rnd() < 40.0f / f && k + f < frames) { start(c, false, 0, 2 + (uint32_t)(rnd() * 700.0f)); started++; }
            s_lastDue = before - 2000;
            c->gpr[3] = kOwner;
            timer_lists_run(c);
        }
        uint32_t least = ~0u, most = 0, looks = 0;
        for (const Script& s : s_scripts) { if (s.seen < least) least = s.seen; if (s.seen > most) most = s.seen; looks += s.looks; }
        printf("%3d fps: %u presses, a script saw %u to %u of them; it looked %.1f times a second; %u other timers\n", f, presses, least, most,
               looks / 12.0 / 60.0, s_runs);
        if (press) CHECK(least == presses && most == presses, "%u to %u of %u presses", least, most, presses);
        CHECK(s_runs == started && !s_early, "%u of %u timers ran, %u late", s_runs, started, s_early);
        CHECK(looks / 12.0 / 60.0 < 36.0 && looks / 12.0 / 60.0 > 24.0, "%.1f looks a second", looks / 12.0 / 60.0);
        CHECK(!load32(kGuards), "a guard left");
        /* the scripts go: every timer out of the list */
        while (const Addr n = load32(kOwner + 0x28)) { unlink(n); s_alive--; }
        CHECK(!s_alive, "%llu timers lost", (unsigned long long)s_alive);
    }
    printf(s_bad ? "%d failed\n" : "ok\n", s_bad);
    return s_bad != 0;
}
