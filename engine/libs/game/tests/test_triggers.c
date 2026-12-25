/* What Cole is doing, for the DualSense's triggers (inf2_triggers.c), read from a made-up game memory; and that the end of the process,
 * also a crash, lets go of the triggers.
 *
 *   clang -std=gnu17 -D_CRT_SECURE_NO_WARNINGS -I include libs/game/tests/test_triggers.c -o test_triggers
 *   test_triggers            the readings
 *   test_triggers exit       ends with a trigger held; test_triggers crash: by a bad write (Windows). "let go" must be printed either way */
#include <stdint.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>


#include "../inf2_triggers.c"

uint8_t* vm_base;
unsigned char g_ppu_st_pmap[1u << 20];
unsigned long long ps3_ms_now(void) { return GetTickCount64(); }
static pc_guns_state s_guns; static int s_guns_on;
int pc_guns_on(void) { return s_guns_on; }
int pc_guns_read(pc_guns_state* o) { *o = s_guns; return 1; }

enum { COLE = 0x01000000, GUN = 0x01100000, POWER = 0x01200000, PAD = 0x01300000, SKILLS = 0x01400000 };
static void w32(uint32_t ea, uint32_t v) { v = __builtin_bswap32(v); memcpy(vm_base + ea, &v, 4); g_ppu_st_pmap[ea >> 12] = 1; }
static void wf(uint32_t ea, float f) { uint32_t u; memcpy(&u, &f, 4); w32(ea, u); }
static int s_owns = 1, s_near, s_asked;
static void f_skill(ppu_context* c)  { c->gpr[3] = (uint32_t)c->gpr[3] == SKILLS && c->gpr[4] == 406 ? GUN : 0; c->gpr[31] = 1; }
static void f_owns(ppu_context* c)   { c->gpr[3] = c->gpr[4] == 80 && s_owns; }
static void f_source(ppu_context* c) { s_asked++; c->gpr[3] = (uint32_t)c->gpr[3] == 0xA43008u && (uint32_t)c->gpr[4] == COLE && c->gpr[5] == 0 && s_near ? 0x01500000 : 0; c->gpr[9] = 77; }
void* ps3_module_ppu_fn(uint32_t at) { return at == FN_SKILL ? (void*)f_skill : at == FN_OWNS ? (void*)f_owns : at == FN_SOURCE ? (void*)f_source : NULL; }
void ppu_hook_call(struct ppu_context* c, ppu_hook_body f) { f(c); }

static int s_bad, s_checks;
#define CHECK(x) do { s_checks++; if (!(x)) { s_bad++; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)
static ppu_context C;
static ptg_game G; static int P;
static void run(int ms) { const unsigned long long to = GetTickCount64() + (unsigned)ms; do { ps3_title_view_mark(1, GetTickCount64()); pc_triggers_frame(&C, COLE); Sleep(8); } while (GetTickCount64() < to); P = ptg_get(&G, (uint32_t)GetTickCount64()); }


#ifdef _WIN32
static DWORD WINAPI pad_thread(LPVOID a)
#else
#include <pthread.h>
static void* pad_thread(void* a)
#endif
{
    (void)a; g_ptg.live = 1;
    while (!g_ptg.quit) Sleep(1);
    fprintf(stderr, "let go\n"); fflush(stderr); g_ptg.live = 0;
    for (;;) Sleep(100);
}

int main(int argc, char** argv)
{
    vm_base = (uint8_t*)calloc(1, 32u << 20);
    if (argc > 1) {
#ifdef _WIN32
        _putenv_s("PS3_TRIGGER_EFFECTS", "1"); SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
        CreateThread(NULL, 0, pad_thread, NULL, 0, NULL);
#else
        setenv("PS3_TRIGGER_EFFECTS", "1", 1); pthread_t t; pthread_create(&t, NULL, pad_thread, NULL);
#endif
        inf2_triggers_install();
        while (!g_ptg.live) Sleep(1);
        if (!strcmp(argv[1], "crash")) *(volatile int*)8 = 1;
        exit(0);
    }
    w32(SOURCES_AT, 0xA43008u); w32(PROGRESS_AT, 0xA64E20u); w32(CMD_DRAIN, 0x40u); wf(CLOCK_STEP, 0.016f);
    for (uint32_t p = COLE; p < COLE + 0x3000u; p += 0x1000u) w32(p, 0);
    for (uint32_t p = GUN; p < GUN + 0x3000u; p += 0x1000u) w32(p, 0);
    w32(COLE, VT_COLE); w32(COLE + C_PAD, PAD); w32(PAD + PAD_DOWN, 0); w32(COLE + C_SKILLS, SKILLS);
    wf(COLE + C_HP, 100.0f); wf(COLE + C_HP_MAX, 100.0f); wf(COLE + C_ENERGY, 50.0f); wf(COLE + C_ENERGY_MAX, 200.0f);
    w32(GUN + G_POWERS + 4u * POWER_KINETIC + 12u, 0); w32(POWER + P_NUMBER, 0);
    C.gpr[1] = 0x01F00000; C.gpr[3] = 3; C.gpr[9] = 9; C.gpr[31] = 31;
    /* off: nothing is read, nothing is said */
    apply("0"); run(300); CHECK(!P && !s_asked && !g_ptg.game);
    apply("1"); run(400); CHECK(P && G.charge == 25 && !G.drain && !G.source && G.kinetic == PTG_KIN_NONE && !G.gun);
    CHECK(C.gpr[1] == 0x01F00000 && C.gpr[3] == 3 && C.gpr[9] == 9 && C.gpr[31] == 31);        /* the game's registers are as they were */
    const int asked = s_asked; run(1000); CHECK(s_asked - asked >= 4 && s_asked - asked <= 6);  /* five times a second */
    s_near = 1; run(150); CHECK(!G.source); run(500); CHECK(G.source);
    s_near = 0; run(400); CHECK(G.source); run(700); CHECK(!G.source);                          /* later to go */
    s_near = 1; s_owns = 0; run(900); CHECK(!G.source); s_owns = 1; run(700); CHECK(G.source);
    wf(COLE + C_ENERGY, 200.0f); run(1100); CHECK(!G.source && G.charge == 100);                  /* full: no room */
    wf(COLE + C_HP, 60.0f); run(700); CHECK(G.source); wf(COLE + C_HP, 100.0f); wf(COLE + C_ENERGY, 50.0f);
    /* the drain: a thing, a person; while he hangs somewhere only the meter tells */
    w32(GUN + G_STATE, 21); run(50); CHECK(G.drain); w32(GUN + G_STATE, 22); run(50); CHECK(G.drain); w32(GUN + G_STATE, 0); run(300); CHECK(!G.drain);
    w32(PAD + PAD_DOWN, 0x40u); run(400); CHECK(!G.drain);                                        /* L2 alone: the radar pulse */
    for (int i = 1; i <= 10; i++) { wf(COLE + C_ENERGY, 50.0f + 5.0f * (float)i); run(16); } CHECK(G.drain && G.charge == 50);
    run(900); CHECK(!G.drain); w32(PAD + PAD_DOWN, 0);
    for (int i = 1; i <= 10; i++) { wf(COLE + C_ENERGY, 100.0f + 5.0f * (float)i); run(16); } CHECK(!G.drain);      /* a gift of the story: not L2 */
    /* the kinetic pulse */
    w32(GUN + G_POWERS + 4u * POWER_KINETIC + 12u, POWER); run(20); CHECK(G.kinetic == PTG_KIN_OWNED);
    w32(GUN + G_POWER, POWER); w32(POWER + P_NUMBER, POWER_KINETIC); w32(POWER + P_STATE, 0); run(20); CHECK(G.kinetic == PTG_KIN_OWNED);
    w32(POWER + P_STATE, 1); run(20); CHECK(G.kinetic == PTG_KIN_REACHING); w32(POWER + P_STATE, 2); run(20); CHECK(G.kinetic == PTG_KIN_HOLDS);
    w32(POWER + P_STATE, 3); run(20); CHECK(G.kinetic == PTG_KIN_OWNED); w32(POWER + P_STATE, 2); w32(POWER + P_NUMBER, 40); run(20); CHECK(G.kinetic == PTG_KIN_OWNED);
    /* the gun */
    s_guns.weapon = 1; s_guns.out = 1; run(20); CHECK(!G.gun); s_guns_on = 1; run(20); CHECK(G.gun); s_guns.out = 0; run(20); CHECK(!G.gun);
    /* no play: at once */
    wf(CLOCK_STEP, 0.0f); run(20); CHECK(!P); wf(CLOCK_STEP, 0.016f); run(20); CHECK(P);
    wf(COLE + C_HP, 0.0f); run(20); CHECK(!P); wf(COLE + C_HP, 100.0f); run(20); CHECK(P);
    vm_base[COLE + O_OFF] = 1; run(20); CHECK(!P); vm_base[COLE + O_OFF] = 0; run(20); CHECK(P);
    ps3_title_view_mark(0, GetTickCount64()); pc_triggers_frame(&C, COLE); CHECK(!ptg_get(&G, (uint32_t)GetTickCount64()));
    /* numbers that are no numbers, and memory that is not there */
    Sleep(1000); run(20); wf(COLE + C_ENERGY, 0.0f / 0.0f * 1.0f); run(20); CHECK(G.charge == 0); wf(COLE + C_ENERGY_MAX, 0.0f); run(20); CHECK(G.charge == 0);
    w32(COLE + C_PAD, 0xFFFFFFF0u); w32(COLE + C_SKILLS, 0); w32(GUN + G_POWER, 0xDEADBEEFu); run(700); CHECK(P && G.kinetic == PTG_KIN_NONE);
    w32(COLE, 0); run(20); CHECK(!P);
    apply("7"); CHECK(g_ptg.level == 2); apply("-1"); CHECK(g_ptg.level == 0); apply(NULL); CHECK(g_ptg.level == 0);
    printf("test_triggers: %d checks, %d failed\n", s_checks, s_bad);
    return s_bad != 0;
}
