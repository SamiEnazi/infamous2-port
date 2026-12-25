/* The DualSense's trigger effects (GitHub #36): the bytes against the layout written down in pad_triggers.h (numbers worked out by hand
 * from the published one), and a whole game played on a fake SDL: what is sent, when, and that every way out of play lets go.
 *
 *   clang -std=gnu17 -D_CRT_SECURE_NO_WARNINGS -I include -isystem <SDL3>/include libs/input/tests/test_pad_triggers.c -o test_pad_triggers
 *
 * pad_triggers_sdl.h is the real one; what it takes from cellPad.c and SDL is made up here. No SDL is linked, no pad is touched. */
#include <SDL3/SDL.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include "../pad_input_map.h"
#include "../pad_triggers.h"
#include "../../../include/ps3emu/ps3_pad_icons.h"

static int s_bad, s_checks;
#define CHECK(x) do { s_checks++; if (!(x)) { s_bad++; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)

/* ---- cellPad.c's side ---- */
#define PAD_MAX_HOST_PORTS 4
typedef struct { uint16_t lo, hi; } PadRumble;
static PadRumble s_rumble[PAD_MAX_HOST_PORTS];
static SDL_Gamepad* s_sdl_controllers[PAD_MAX_HOST_PORTS];
static int s_sdl_type[PAD_MAX_HOST_PORTS];
static volatile int g_pad_overlay_open;
static int s_mode, s_focus = 1;
static uint32_t s_ms = 100000;
static PadInputMap s_map;
static int cellPad_host_input_mode(void) { return s_mode; }
static unsigned long long pad_now_ms(void) { return s_ms; }
static unsigned long long fake_ticks(void) { return s_ms; }
static const PadInputMap* pad_map(void) { return &s_map; }
#undef GetTickCount64
#define GetTickCount64 fake_ticks

/* ---- SDL's side ---- */
struct SDL_Gamepad { Uint16 vid, pid, fw; Uint64 steam; char driver; int refuses, closed; int n; Uint8 last[64]; Uint32 at[4096]; int after_close; };
Uint16 SDLCALL SDL_GetGamepadVendor(SDL_Gamepad* g) { return g->vid; }
Uint16 SDLCALL SDL_GetGamepadProduct(SDL_Gamepad* g) { return g->pid; }
Uint16 SDLCALL SDL_GetGamepadFirmwareVersion(SDL_Gamepad* g) { return g->fw; }
Uint64 SDLCALL SDL_GetGamepadSteamHandle(SDL_Gamepad* g) { return g->steam; }
const char* SDLCALL SDL_GetError(void) { return "fake"; }
bool SDLCALL SDL_SendGamepadEffect(SDL_Gamepad* g, const void* data, int size)
{
    if (g->closed) g->after_close++;
    if (g->n < 4096) g->at[g->n] = s_ms;
    g->n++;
    if (g->refuses) return false;
    CHECK(size == PTG_REPORT);
    memcpy(g->last, data, (size_t)size);
    return true;
}
#include "../pad_triggers_sdl.h"
static int pad_trg_focused(void) { return s_focus; }

/* SDL's DS5EffectsState_t (src/joystick/hidapi/SDL_hidapi_ps5.c), to hold the offsets against */
typedef struct {
    Uint8 ucEnableBits1, ucEnableBits2, ucRumbleRight, ucRumbleLeft, ucHeadphoneVolume, ucSpeakerVolume, ucMicrophoneVolume, ucAudioEnableBits,
          ucMicLightMode, ucAudioMuteBits, rgucRightTriggerEffect[11], rgucLeftTriggerEffect[11], rgucUnknown1[6], ucEnableBits3, rgucUnknown2[2],
          ucLedAnim, ucLedBrightness, ucPadLights, ucLedRed, ucLedGreen, ucLedBlue;
} DS5;

static void bytes(void)
{
    static const struct { ptg_effect e; Uint8 b[11]; } k[] = {
        { { PTG_OFF, 0, 0, 0, 0 },     { 0x05 } },
        { { PTG_WEIGHT, 3, 0, 4, 0 },  { 0x21, 0xF8, 0x03, 0x00, 0xB6, 0x6D, 0x1B } },
        { { PTG_WEIGHT, 0, 0, 8, 0 },  { 0x21, 0xFF, 0x03, 0xFF, 0xFF, 0xFF, 0x3F } },
        { { PTG_WEIGHT, 9, 0, 1, 0 },  { 0x21, 0x00, 0x02 } },
        { { PTG_CLICK, 2, 5, 2, 0 },   { 0x25, 0x24, 0x00, 0x01 } },
        { { PTG_CLICK, 7, 8, 8, 0 },   { 0x25, 0x80, 0x01, 0x07 } },
        { { PTG_PULSE, 2, 0, 4, 22 },  { 0x26, 0xFC, 0x03, 0xC0, 0xB6, 0x6D, 0x1B, 0, 0, 22 } },
        { { PTG_PULSE, 9, 0, 2, 6 },   { 0x26, 0x00, 0x02, 0x00, 0x00, 0x00, 0x08, 0, 0, 6 } },
        /* numbers the pad does not know: nothing */
        { { PTG_WEIGHT, 10, 0, 4, 0 }, { 0x05 } }, { { PTG_WEIGHT, 3, 0, 9, 0 }, { 0x05 } }, { { PTG_WEIGHT, 3, 0, 0, 0 }, { 0x05 } },
        { { PTG_CLICK, 1, 5, 2, 0 },   { 0x05 } }, { { PTG_CLICK, 5, 5, 2, 0 },  { 0x05 } }, { { PTG_CLICK, 5, 9, 2, 0 },  { 0x05 } },
        { { PTG_PULSE, 2, 0, 4, 0 },   { 0x05 } }, { { 9, 2, 5, 4, 9 },          { 0x05 } },
    };
    for (size_t i = 0; i < sizeof k / sizeof k[0]; i++) {
        Uint8 o[13]; memset(o, 0xEE, sizeof o);
        ptg_encode(&k[i].e, o);
        s_checks++;
        if (memcmp(o, k[i].b, 11) || o[11] != 0xEE) {
            s_bad++; printf("FAIL effect %d:", (int)i); for (int j = 0; j < 11; j++) printf(" %02x/%02x", o[j], k[i].b[j]); puts("");
        }
    }
    CHECK(sizeof(DS5) == PTG_REPORT);
    CHECK(offsetof(DS5, rgucRightTriggerEffect) == 10 && offsetof(DS5, rgucLeftTriggerEffect) == 21 && offsetof(DS5, ucEnableBits3) == 38);
    const ptg_effect e[2] = { { PTG_PULSE, 2, 0, 4, 22 }, { PTG_CLICK, 2, 5, 2, 0 } };
    DS5 r;
    for (int c = 0; c < 3; c++) {          /* no rumble, rumble on new firmware, on old firmware */
        ptg_report((Uint8*)&r, e, c ? 0x8000 : 0, c ? 0xFFFF : 0, c == 1);
        CHECK(r.rgucLeftTriggerEffect[0] == 0x26 && r.rgucLeftTriggerEffect[9] == 22 && r.rgucRightTriggerEffect[0] == 0x25 && r.rgucRightTriggerEffect[3] == 1);
        CHECK(r.ucEnableBits1 == (c == 0 ? 0x0C : c == 1 ? 0x0E : 0x0F) && r.ucEnableBits2 == 0 && r.ucEnableBits3 == (c == 1 ? 0x04 : 0));
        CHECK(r.ucRumbleLeft == (c == 0 ? 0 : c == 1 ? 0x80 : 0x40) && r.ucRumbleRight == (c == 0 ? 0 : c == 1 ? 0xFF : 0x7F));
        /* the lights, the sound and the microphone: never ours */
        CHECK(!r.ucHeadphoneVolume && !r.ucSpeakerVolume && !r.ucMicrophoneVolume && !r.ucAudioEnableBits && !r.ucMicLightMode && !r.ucAudioMuteBits &&
              !r.ucLedAnim && !r.ucLedBrightness && !r.ucPadLights && !r.ucLedRed && !r.ucLedGreen && !r.ucLedBlue);
    }
    /* everything the feel can give is something the pad knows, and never stronger than half */
    for (int m = 0; m < 16; m++) for (int lv = 1; lv < 3; lv++) for (int c = 0; c <= 100; c++) for (int d = 0; d < 32; d++) {
        const ptg_game g = { d & 1, d >> 1 & 1, (Uint8)c, d >> 2 & 3, d >> 4 & 1 };
        const ptg_effect f = ptg_feel((Uint32)m, &g, lv);
        Uint8 o[11]; ptg_encode(&f, o);
        if ((f.mode != PTG_OFF && o[0] == 0x05) || f.strength > 4) { CHECK(!"an effect the pad does not know"); return; }
    }
    CHECK(ptg_drain_hz(0) == 6 && ptg_drain_hz(100) == 22 && ptg_drain_hz(255) == 22);
    for (Uint32 c = 1; c <= 100; c++) if (ptg_drain_hz(c) < ptg_drain_hz(c - 1)) CHECK(!"slower while he fills up");
}

/* ---- a game ---- */
static ptg_game G;
static int s_playing = 1;
static void run(int ms) { for (int i = 0; i < ms; i++) { s_ms++; if (s_playing && s_ms % 16 == 0) ptg_put(&G, s_ms); pad_trg_service(); } }
static SDL_Gamepad* plug(int p, Uint16 vid, Uint16 pid, Uint16 fw, char driver, Uint64 steam, int type)
{
    SDL_Gamepad* g = (SDL_Gamepad*)calloc(1, sizeof *g);
    g->vid = vid; g->pid = pid; g->fw = fw; g->steam = steam;
    SDL_GUID u; memset(&u, 0, sizeof u); u.data[14] = (Uint8)driver;
    s_sdl_controllers[p] = g; s_sdl_type[p] = 1 + type;
    uint32_t b[PIM_N_CONTROLS]; pim_pad_resolve(&s_map, pim_family_of_sdl_type(type), b);
    pad_trg_opened(p, g, u);
    s_trg_bind[p] = pad_trg_binds(b);
    return g;
}
static void unplug(int p, int gone) { pad_trg_closing(p, gone); s_sdl_controllers[p]->closed = 1; s_sdl_controllers[p] = NULL; s_sdl_type[p] = 0; memset(&s_rumble[p], 0, sizeof s_rumble[p]); }
#define L(g) ((g)->last + 21)
#define R(g) ((g)->last + 10)
#define LOOSE(g) ((g)->n > 0 && L(g)[0] == 0x05 && R(g)[0] == 0x05)
static void play_again(void) { s_playing = 1; g_pad_overlay_open = 0; s_mode = 0; s_focus = 1; g_ps3_pad_icons.source = 8; run(400); }

static void game(void)
{
    g_ps3_pad_icons.source = 8;
    memset(&G, 0, sizeof G); G.kinetic = PTG_KIN_OWNED; G.source = 1; G.drain = 1; G.charge = 50;
    SDL_Gamepad* d = plug(0, 0x054C, 0x0CE6, 0x0300, 'h', 0, 7);
    CHECK(s_trg[0].ds && s_trg[0].new_rumble);
    /* off: not one report, whatever he does */
    g_ptg.level = 0; run(2000); CHECK(d->n == 0 && !g_ptg.live);
    /* light, in play: R2 clicks, L2 is free */
    G.drain = G.source = 0; run(20); g_ptg.level = 1; run(400);
    CHECK(d->n == 1 && L(d)[0] == 0x05 && R(d)[0] == 0x25 && R(d)[3] == 0 && g_ptg.live && d->last[0] == 0x0C);
    run(5000); CHECK(d->n == 1);                                             /* nothing changes: nothing is sent */
    /* a source comes into reach */
    G.source = 1; run(100); CHECK(d->n == 2 && L(d)[0] == 0x21);
    /* he drains it: a pulse, quicker and quicker, 8 steps at most */
    G.drain = 1; int n = d->n, hz = 0, down = 0;
    for (int c = 0; c <= 100; c++) { G.charge = (Uint8)c; run(30); if (L(d)[9] < hz) down = 1; hz = L(d)[9]; }
    CHECK(L(d)[0] == 0x26 && hz == 22 && !down && d->n - n == 8 && R(d)[0] == 0x25);
    /* every way out of play lets go: at once, or a quarter of a second after the game's thread went quiet */
    struct { const char* what; int ms; } out[] = { { "pause", 260 }, { "our menu", 2 }, { "another window", 2 }, { "keyboard only", 2 }, { "the keyboard was used", 2 }, { "another pad was used", 2 } };
    for (int i = 0; i < 6; i++) {
        CHECK(L(d)[0] == 0x26); n = d->n;
        if (i == 0) s_playing = 0; else if (i == 1) g_pad_overlay_open = 1; else if (i == 2) s_focus = 0; else if (i == 3) s_mode = 2; else g_ps3_pad_icons.source = i == 4 ? 0 : 2;
        run(out[i].ms);
        s_checks++; if (!LOOSE(d) || g_ptg.live || d->n != n + 1) { s_bad++; printf("FAIL: %s does not let go\n", out[i].what); }
        run(3000); CHECK(d->n == n + 1);
        play_again();
    }
    /* (the game's thread says so itself in a pause: at once) */
    s_playing = 0; ptg_none(); run(1); CHECK(LOOSE(d)); play_again();
    /* full */
    g_ptg.level = 2; run(100); CHECK(L(d)[0] == 0x26 && (L(d)[6] >> 3 & 7) == 3 && R(d)[3] == 1);
    /* the kinetic pulse: it reaches, holds, is thrown */
    G.drain = G.source = 0; G.kinetic = PTG_KIN_REACHING; run(100); CHECK(L(d)[0] == 0x05 && R(d)[0] == 0x21 && (R(d)[6] >> 3 & 7) == 1);
    G.kinetic = PTG_KIN_HOLDS; run(100); CHECK(R(d)[0] == 0x21 && (R(d)[6] >> 3 & 7) == 3);
    G.kinetic = PTG_KIN_OWNED; run(100); CHECK(R(d)[0] == 0x25);
    G.kinetic = PTG_KIN_NONE; run(100); CHECK(LOOSE(d) && !g_ptg.live);
    /* a rumble that runs is said again with the triggers' change; one that is over is not */
    s_rumble[0].lo = 0x8000; s_rumble[0].hi = 0xFFFF; G.kinetic = PTG_KIN_HOLDS; run(100);
    CHECK(d->last[0] == 0x0E && d->last[38] == 0x04 && d->last[3] == 0x80 && d->last[2] == 0xFF);
    s_rumble[0].lo = s_rumble[0].hi = 0; G.kinetic = PTG_KIN_OWNED; run(100); CHECK(d->last[0] == 0x0C && !d->last[38] && !d->last[2] && !d->last[3]);
    /* switched off while something is held: let go, then silence */
    g_ptg.level = 0; run(2); CHECK(LOOSE(d) && !g_ptg.live); n = d->n; G.drain = 1; run(3000); CHECK(d->n == n);
    /* the controller is closed by the game: let go first, and not its old rumble again; gone: nobody to talk to */
    g_ptg.level = 1; run(400); CHECK(L(d)[0] == 0x26); s_rumble[0].lo = 5000; unplug(0, 0); CHECK(LOOSE(d) && d->last[0] == 0x0C && !d->after_close && !g_ptg.live);
    d = plug(0, 0x054C, 0x0CE6, 0x0300, 'h', 0, 7); run(400); CHECK(L(d)[0] == 0x26); n = d->n; unplug(0, 1); CHECK(d->n == n && !g_ptg.live); run(1000); CHECK(d->n == n && !d->after_close);
    /* a pad that comes back is told everything again; what a crashed game left on it goes at once, also outside play */
    s_playing = 0; run(400); d = plug(1, 0x054C, 0x0DF2, 0x0100, 'h', 0, 7); run(2); CHECK(d->n == 1 && LOOSE(d) && s_trg[1].new_rumble);
    play_again(); CHECK(L(d)[0] == 0x26);
    unplug(1, 1);
    /* old firmware */
    d = plug(0, 0x054C, 0x0CE6, 0x0200, 'h', 0, 7); s_rumble[0].lo = 0x8000; run(400); CHECK(d->last[0] == 0x0F && d->last[3] == 0x40 && !d->last[38]); unplug(0, 1);
    /* it says no: three tries, a second apart, then it is left alone */
    d = plug(0, 0x054C, 0x0CE6, 0x0300, 'h', 0, 7); d->refuses = 1; run(20000); CHECK(d->n == 3 && d->at[1] - d->at[0] >= 1000 && !g_ptg.live); unplug(0, 0); CHECK(d->n == 3);
    /* the others never get a thing */
    static const struct { Uint16 v, p; char drv; Uint64 steam; int type; const char* what; } o[] = {
        { 0x045E, 0x02EA, 'h', 0, 2, "Xbox" }, { 0x054C, 0x09CC, 'h', 0, 4, "DualShock 4" }, { 0x057E, 0x2009, 'h', 0, 5, "Switch Pro" }, { 0x054C, 0x0268, 'h', 0, 3, "DualShock 3" },
        { 0x054C, 0x0CE6, 'h', 0x1234, 7, "a DualSense through Steam Input" }, { 0x28DE, 0x11FF, 'x', 0x1234, 1, "Steam's own pad" }, { 0x054C, 0x0CE6, 0, 0, 7, "a DualSense without SDL's driver" } };
    for (size_t i = 0; i < sizeof o / sizeof o[0]; i++) {
        d = plug(0, o[i].v, o[i].p, 0x0300, o[i].drv, o[i].steam, o[i].type); g_ps3_pad_icons.source = 1 + o[i].type;
        for (int lv = 0; lv < 3; lv++) { g_ptg.level = lv; for (int k = 0; k < 8; k++) { G.drain = k & 1; G.kinetic = k >> 1 & 3; run(200); } }
        g_ptg.level = 0; run(10); unplug(0, 0);
        s_checks++; if (d->n) { s_bad++; printf("FAIL: %s got %d reports\n", o[i].what, d->n); }
    }
    /* the player's own layout: aiming and shooting on the triggers, drain and kinetic pulse on the buttons above */
    PadInputMap was = s_map;
    const uint32_t l = s_map.pad[PIM_L1], r = s_map.pad[PIM_R1]; s_map.pad[PIM_L1] = s_map.pad[PIM_L2]; s_map.pad[PIM_R1] = s_map.pad[PIM_R2]; s_map.pad[PIM_L2] = l; s_map.pad[PIM_R2] = r;
    g_ps3_pad_icons.source = 8; g_ptg.level = 2; memset(&G, 0, sizeof G); G.drain = G.source = 1; G.kinetic = PTG_KIN_HOLDS; G.gun = 1;
    d = plug(0, 0x054C, 0x0CE6, 0x0300, 'h', 0, 7); run(400);
    CHECK(L(d)[0] == 0x21 && (L(d)[6] >> 3 & 7) == 1 && R(d)[0] == 0x25 && R(d)[3] == 3);      /* no pulse, no weight of a held car: those are buttons now */
    G.gun = 0; run(100); CHECK(R(d)[3] == 1);
    s_map = was; unplug(0, 0);
    /* swapped: the drain is on the right one */
    { const uint32_t a = s_map.pad[PIM_L2]; s_map.pad[PIM_L2] = s_map.pad[PIM_R2]; s_map.pad[PIM_R2] = a; }
    d = plug(0, 0x054C, 0x0CE6, 0x0300, 'h', 0, 7); run(400); CHECK(R(d)[0] == 0x26 && L(d)[0] == 0x21); s_map = was; unplug(0, 0);

    /* everything at once, changed at random every few ms for ten minutes: never more than 20 a second, loose within a moment of every way
     * out, and once it is calm the pad has exactly what it should */
    d = plug(0, 0x054C, 0x0CE6, 0x0300, 'h', 0, 7); srand(36);
    int most = 0, late = 0;
    for (int i = 0; i < 200000; i++) {
        switch (rand() % 9) {
        case 0: G.drain ^= 1; break; case 1: G.source ^= 1; break; case 2: G.kinetic = rand() & 3; break; case 3: G.gun ^= 1; break; case 4: G.charge = (Uint8)(rand() % 101); break;
        case 5: g_pad_overlay_open = !(rand() % 4); break; case 6: s_focus = rand() % 4 != 0; break; case 7: g_ps3_pad_icons.source = rand() % 4 ? 8 : 0; break;
        default: g_ptg.level = rand() % 3; break; }
        run(1 + rand() % 6);
        if (d->n && (g_pad_overlay_open || !s_focus || g_ps3_pad_icons.source != 8 || !g_ptg.level) && !LOOSE(d)) late++;
        while (d->n > 2048) { memmove(d->at, d->at + 1024, sizeof d->at - 1024 * sizeof d->at[0]); d->n -= 1024; }
        for (int a = d->n > 40 ? d->n - 40 : 0; a < d->n; a++) if (s_ms - d->at[a] < 1000) { if (d->n - a > most) most = d->n - a; break; }
    }
    printf("  random play: at most %d reports in any second, %d late releases\n", most, late);
    CHECK(most <= 21 && late == 0);
    g_ptg.level = 2; G.drain = 1; G.charge = 100; G.kinetic = PTG_KIN_HOLDS; play_again(); CHECK(L(d)[0] == 0x26 && L(d)[9] == 22 && R(d)[0] == 0x21);
    /* the process ends: loose, and nothing after it */
    g_ptg.quit = 1; run(1); CHECK(LOOSE(d) && !g_ptg.live); n = d->n; run(2000); CHECK(d->n == n);
    g_ptg.quit = 0; unplug(0, 0);
    /* the log without a pad: it runs the same way and touches nothing */
    g_ptg.log = 1; play_again(); CHECK(!g_ptg.live);                         /* (one was here: no made-up one after it) */
    s_trg_seen = 0; run(400); CHECK(g_ptg.live && s_trg[PAD_TRG_FAKE].pad.sent >= 1); s_focus = 0; run(2); CHECK(!g_ptg.live);
    g_ptg.log = 2; run(400); CHECK(g_ptg.live); g_ptg.level = 0; run(2); CHECK(!g_ptg.live); g_ptg.log = 0;
}

static void little_things(void)
{
    /* the word between the threads */
    ptg_game a = { 1, 1, 100, 3, 1 }, b;
    ptg_put(&a, 0xFFFFFFF0u); CHECK(ptg_get(&b, 0x20u) && !memcmp(&a, &b, sizeof a));            /* over the clock's end */
    CHECK(ptg_get(&b, 0xFFFFFFE0u)); CHECK(!ptg_get(&b, 0xFFFFFFF0u + 251u)); CHECK(!b.drain);
    ptg_none(); CHECK(!ptg_get(&b, 0xFFFFFFF0u));
    /* late to come, later to go */
    ptg_calm c = { 0, 0, 0 }; int on = 0, off = 0, flips = 0, o = 0;
    for (uint32_t t = 1000; t < 3000; t++) { const int v = ptg_calm_step(&c, t >= 1100 && t < 2000, t, 250, 600); if (v != o) { flips++; if (v) on = (int)t; else off = (int)t; o = v; } }
    CHECK(flips == 2 && on == 1350 && off == 2600);
    memset(&c, 0, sizeof c); flips = 0; o = 0;
    for (uint32_t t = 0; t < 10000; t++) { const int v = ptg_calm_step(&c, t / 100 & 1, t, 250, 600); if (v != o) { flips++; o = v; } }
    CHECK(flips == 0);
}

int main(void)
{
    pim_defaults(&s_map);
    bytes(); little_things(); game();
    printf("test_pad_triggers: %d checks, %d failed\n", s_checks, s_bad);
    return s_bad != 0;
}
