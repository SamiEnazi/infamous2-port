/* inf2_triggers.c -- [triggers] what Cole is doing, for the DualSense's trigger motors (GitHub #36). Title knowledge for the v1.04 EBOOT.
 *
 * PS3_TRIGGER_EFFECTS=0|1|2   0 off (the default), 1 light, 2 full. Live (F2 > Controls).
 * PS3_TRIGGER_EFFECTS_LOG=1   writes down every report and why; with no DualSense here, what one would be sent. 2 = also while another
 *                             window has the focus (test runs).
 *
 * Once a frame, after Cole's own update (cheats.cpp), one word goes to the controller thread (libs/input/pad_triggers.h: ptg_put); that
 * one decides what is felt and talks to the pad. When no word has come for a quarter of a second it lets go of the triggers: a pause, a
 * film, a load and the title need nothing here, and a game thread that hangs doesn't either.
 *
 *   he drains     his gun skill's state 21 (a thing) or 22 (a person); on a pole or a wire another part of the game does it, so also: L2
 *                 is down and his meter goes up
 *   a source      the game's own search, the one L2 asks (0xFBF58), five times a second, while he owns the drain and has room for it
 *   kinetic       his gun skill's power in progress is number 41: it looks for something, pulls it, holds it
 *   the gun       the port's own (pc_guns.h) is in his hand
 *
 * Off: one test a frame, nothing is read. */
#include "../../runtime/ppu/ppu_context.h"
#include "../input/pad_triggers.h"
#include "pc_guns.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../include/ps3emu/ppu_hooks.h"
#include "../../include/ps3emu/ps3_module.h"
#include "../../include/ps3emu/ps3_settings.h"
#include "../../include/ps3emu/ps3_title_view.h"
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include "../../runtime/platform/win32_compat.h"      /* GetTickCount64, Sleep */
#endif

extern uint8_t* vm_base;
extern unsigned char g_ppu_st_pmap[1u << 20];
unsigned long long ps3_ms_now(void);

enum { CLOCK_STEP = 0x00A2C508, TOC_ = 0x009DB730, VT_COLE = 0x0093E1E0, IMAGE_END = 0x00BA4000 };
enum { SOURCES_AT = 0x009A4708, PROGRESS_AT = 0x009A43C4, CMD_DRAIN = 0x00A2C8D8 };      /* words: the drain sources, what he owns, L2's command */
enum { FN_SKILL = 0x0030EFF0, FN_SOURCE = 0x000FBF58, FN_OWNS = 0x0012D2FC };
enum { O_OFF = 0x58, C_PAD = 0x2B4, C_SKILLS = 0x378, C_HP_MAX = 0x7EC, C_HP = 0x7F0, C_ENERGY = 0x1F68, C_ENERGY_MAX = 0x1F70, PAD_DOWN = 0x1C };
enum { G_STATE = 0x724, G_POWER = 0x90C, G_POWERS = 0x910, G_SIZE = 0x1180, P_NUMBER = 0x10, P_STATE = 0x44 };
enum { POWER_DRAIN = 80, POWER_KINETIC = 41, SKILL_GUN = 406 };

typedef uint32_t __attribute__((aligned(1), may_alias)) u32u;
static inline int page(uint32_t ea) { return ea < IMAGE_END || __atomic_load_n(&g_ppu_st_pmap[ea >> 12], __ATOMIC_RELAXED) != 0u; }
static inline int ok(uint32_t ea, uint32_t len) { return ea >= 0x10000u && ea < 0xF0000000u && page(ea) && page(ea + len - 1u); }
static inline uint32_t R32(uint32_t ea) { return ok(ea, 4) ? __builtin_bswap32(*(volatile const u32u*)(vm_base + ea)) : 0u; }
static inline float RF(uint32_t ea) { const uint32_t u = R32(ea); float f; memcpy(&f, &u, 4); return isfinite(f) ? f : 0.0f; }

static uint32_t call(struct ppu_context* x, uint32_t at, uint32_t r3, uint32_t r4, uint32_t r5)
{
    static ppu_context was;                              /* one thread runs Cole's update */
    const ppu_hook_body f = (ppu_hook_body)ps3_module_ppu_fn(at);
    if (!f) return 0;
    was = *x;
    x->gpr[1] = (was.gpr[1] & ~15ull) - 0x200u; x->gpr[2] = TOC_; x->gpr[3] = r3; x->gpr[4] = r4; x->gpr[5] = r5;
    ppu_hook_call(x, f);
    const uint32_t r = (uint32_t)x->gpr[3];
    *x = was;
    return r;
}

/* ---- his frame --------------------------------------------------------------------------------------------------------------------- */
static struct {
    uint32_t cole, skill, skill_ms;
    uint32_t asked_ms; uint8_t owns_drain, near_one;
    float energy; uint32_t rose_ms;
    ptg_calm source, drain;
} s;

void pc_triggers_frame(struct ppu_context* ctx, uint32_t cole)
{
    if (!g_ptg.level) return;
    const uint32_t now = (uint32_t)GetTickCount64();
    if (RF(CLOCK_STEP) <= 0.0f || ps3_title_view_gameplay(ps3_ms_now()) == 0 || !ok(cole, 0x2000u) || R32(cole) != VT_COLE ||
        vm_base[cole + O_OFF] || RF(cole + C_HP) <= 0.0f) { ptg_none(); return; }
    const float energy = RF(cole + C_ENERGY), most = RF(cole + C_ENERGY_MAX);
    if (cole != s.cole) { memset(&s, 0, sizeof s); s.cole = cole; s.energy = energy; s.rose_ms = now - 10000u; s.asked_ms = now - 10000u; }

    ptg_game g;
    memset(&g, 0, sizeof g);
    const float part = most > 0.0f ? energy / most : 0.0f;
    g.charge = (uint8_t)(part <= 0.0f ? 0 : part >= 1.0f ? 100 : (int)(part * 100.0f + 0.5f));
    if (energy > s.energy + most * 0.0005f) s.rose_ms = now;
    s.energy = energy;

    if (!s.skill || now - s.skill_ms >= 500u) { s.skill = call(ctx, FN_SKILL, R32(cole + C_SKILLS), SKILL_GUN, 0); s.skill_ms = now; }
    const uint32_t gun = ok(s.skill, G_SIZE) ? s.skill : 0u;
    const int state = gun ? (int32_t)R32(gun + G_STATE) : -1;

    /* the drain */
    const uint32_t down = R32(R32(cole + C_PAD) + PAD_DOWN), l2 = R32(CMD_DRAIN);
    const int drains = state == 21 || state == 22 || (l2 && (down & l2) && now - s.rose_ms < 300u);
    g.drain = (uint8_t)ptg_calm_step(&s.drain, drains, now, 0u, 150u);
    if (now - s.asked_ms >= 200u) {
        s.asked_ms = now;
        const uint32_t sources = R32(SOURCES_AT), progress = R32(PROGRESS_AT);
        s.owns_drain = progress && (call(ctx, FN_OWNS, progress, POWER_DRAIN, 0) & 0xFFu) != 0;
        const int room = part < 0.99f || RF(cole + C_HP) < RF(cole + C_HP_MAX) * 0.99f;
        s.near_one = s.owns_drain && room && sources && !drains && call(ctx, FN_SOURCE, sources, cole, 0) != 0;
    }
    g.source = (uint8_t)ptg_calm_step(&s.source, s.near_one, now, 250u, 600u);

    /* the kinetic pulse */
    if (gun && R32(gun + G_POWERS + 4u * POWER_KINETIC + 12u)) {
        const uint32_t p = R32(gun + G_POWER);
        const int st = ok(p, P_STATE + 4u) && R32(p + P_NUMBER) == POWER_KINETIC ? (int32_t)R32(p + P_STATE) : -1;
        g.kinetic = st == 2 ? PTG_KIN_HOLDS : st == 1 ? PTG_KIN_REACHING : PTG_KIN_OWNED;
    }

    /* the port's own gun */
    pc_guns_state w;
    if (pc_guns_on() && pc_guns_read(&w)) { g.gun = w.out != 0 && w.weapon != 0; }

    ptg_put(&g, now);
    if (g_ptg.log) {
        static uint32_t said[7];
        const uint32_t is[7] = { (uint32_t)state, g.drain, g.source, g.kinetic, g.gun, (l2 && (down & l2)) != 0u, s.owns_drain };
        if (memcmp(said, is, sizeof is)) {
            memcpy(said, is, sizeof is);
            fprintf(stderr, "[triggers] game %u ms: state %d, drain %u, source %u, kinetic %u, gun %u, L2 %u, owns the drain %u, energy %.1f of %.1f, "
                            "power %d state %d, buttons %08X, L2's command %08X\n", now, state, g.drain, g.source, g.kinetic, g.gun, is[5], is[6], (double)energy,
                    (double)most, (int)R32(R32(gun + G_POWER) + P_NUMBER), (int)R32(R32(gun + G_POWER) + P_STATE), down, l2);
        }
    }
}

/* ---- the end of the process -------------------------------------------------------------------------------------------------------- */
/* A pad keeps its last effect when the game is gone. Ask the controller thread to let go and give it a moment; nothing is asked when no
 * trigger is held. Only a flag and waiting: no lock, no memory, so it may also run in a thread that has just crashed. */
static void let_go(void)
{
    if (!__atomic_load_n(&g_ptg.live, __ATOMIC_ACQUIRE)) { g_ptg.quit = 1; return; }
    g_ptg.quit = 1;
    for (int i = 0; i < 40 && __atomic_load_n(&g_ptg.live, __ATOMIC_ACQUIRE); i++) Sleep(2);
    if (!__atomic_load_n(&g_ptg.live, __ATOMIC_ACQUIRE)) Sleep(30);      /* SDL's own thread writes the report to the pad */
}
#ifdef _WIN32
static LPTOP_LEVEL_EXCEPTION_FILTER s_before;
static LONG WINAPI crashed(EXCEPTION_POINTERS* e)
{
    if (e && e->ExceptionRecord && e->ExceptionRecord->ExceptionCode != EXCEPTION_STACK_OVERFLOW) let_go();      /* (no stack left to wait on) */
    return s_before ? s_before(e) : EXCEPTION_CONTINUE_SEARCH;           /* the crash goes on as it would have */
}
#endif

static int apply(const char* v)
{
    static int armed;
    const int level = v && *v ? atoi(v) : 0;
    g_ptg.level = level < 0 ? 0 : level > 2 ? 2 : level;
    if (g_ptg.level && !armed) {                         /* only for who uses it */
        armed = 1;
        atexit(let_go);
#ifdef _WIN32
        s_before = SetUnhandledExceptionFilter(crashed);
#endif
    }
    if (armed) fprintf(stderr, "[triggers] the DualSense's trigger effects: %s (PS3_TRIGGER_EFFECTS)\n", g_ptg.level == 2 ? "full" : g_ptg.level ? "light" : "off");
    return 1;
}

void inf2_triggers_install(void)
{
    const char* e = getenv("PS3_TRIGGER_EFFECTS_LOG");
    g_ptg.log = e && *e ? atoi(e) : 0;
    ps3_setting_register("PS3_TRIGGER_EFFECTS", apply);
    apply(getenv("PS3_TRIGGER_EFFECTS"));
}
