/* test_pc_guns_pad.c -- the guns' trigger where the title reads its pad (pc_guns.c), and a pull that waits for the gun (pcg_wait_step).
 *   gcc -std=gnu11 -O1 -Wall -Wextra -o test_pad tests/guns/test_pc_guns_pad.c && ./test_pad <the port's folder> <an empty folder> */
#include "../../engine/libs/game/pc_guns.c"

static unsigned long long s_now = 1000;
unsigned long long ps3_ms_now(void) { return s_now; }
static int s_n, s_bad;
#define OK(c, ...) do { s_n++; if (!(c)) { s_bad++; printf("WRONG (line %d): ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
#undef OUT
enum { AWAY, OUT, SOON };
#define L1 PC_GUNS_L1
#define R1 PC_GUNS_R1
/* one read of the pad, 4 ms later; 1 = the title does not see R1 */
static int pad(uint16_t b, int live) { uint16_t add; s_now += 4; pc_guns_live(live, 0); return pc_guns_pad(b, &add) != 0; }
static int pulls(void) { int n; pc_guns_trigger(&n); return n; }

static void test_pad(void)
{
    pad(0, OUT); pulls();
    OK(pad(L1 | R1, OUT) && pulls() == 1, "aim and fire together is not the gun's");
    OK(pad(L1 | R1, OUT) && pulls() == 0, "a held trigger counts twice");
    OK(pad(L1 | R1, AWAY) && pulls() == 0, "a trigger held since the gun was out reaches the game when it goes away");
    OK(!pad(L1, AWAY), "R1 is up and still masked");
    OK(!pad(L1 | R1, AWAY) && pulls() == 0, "the game does not get its own bolt while the gun is away");
    pad(0, AWAY);
    /* away for a moment: the pull is the gun's, the title sees nothing, also after it is out */
    OK(pad(L1 | R1, SOON) && pulls() == 1, "a pull while it is away for a moment reaches the game");
    OK(pad(L1 | R1, SOON) && pad(L1 | R1, OUT) && pad(L1 | R1, OUT) && pulls() == 0, "it reaches the game when the gun is out");
    OK(pad(L1 | R1, AWAY), "after that it is as any held trigger");
    pad(0, AWAY);
    /* it stays away after all: an R1 that is still down is the game's, one that was let go is not */
    OK(pad(L1 | R1, SOON) && !pad(L1 | R1, AWAY), "he hangs on a ledge and the game does not get the held trigger");
    pulls(); pad(0, AWAY);
    OK(pad(L1 | R1, SOON) && !pad(L1, SOON) && !pad(L1, AWAY), "a short pull comes back later");
    pulls(); pad(0, AWAY);
    OK(!pad(R1, SOON) && !pad(R1, OUT) && pulls() == 0, "R1 without the aim button is the gun's");
    pad(0, OUT);
    /* a menu: no frame comes, it runs out by itself */
    pad(0, OUT); s_now += 400; { uint16_t add; OK(!pc_guns_pad(L1 | R1, &add), "in a menu the trigger is still the gun's"); }
}
/* the test tool's buttons: a press lets go by itself, a hold stays until it is let go; both go the way of the real pad */
static uint16_t added(unsigned long long later) { uint16_t add; s_now += later; pc_guns_live(OUT, 0); pc_guns_pad(0, &add); return add; }
static void test_hold(void)
{
    pc_guns_test_press(L1);
    OK(added(100) == L1 && added(300) == 0, "a press does not let go after 0.3 s");
    pc_guns_test_hold(L1);
    OK(added(100) == L1 && added(5000) == L1 && added(600000) == L1, "a hold lets go by itself");
    pulls(); pc_guns_test_hold(L1 | R1);
    OK(added(4) == (L1 | R1) && pulls() == 1 && added(4) == (L1 | R1) && pulls() == 0, "a pull while L1 is held is not one shot");
    pc_guns_test_hold(0);
    OK(added(4) == 0, "a hold that was let go is still down");
    pc_guns_test_hold(L1); pc_guns_test_press(R1);
    OK(added(4) == R1 && added(400) == 0, "a press after a hold does not take its place");
}
static void test_wait(void)
{
    static const int fps[] = { 30, 60, 144, 300, 17 };
    pcg_rules r; pcg_defaults(&r);
    pcg_weapon w = r.w[PC_GUN_SHORT_FUSE]; w.autofire = 0;
    for (int k = 0; k < 5; k++) for (int back = 1; back <= 14; back++) {       /* pulled at 0.05 s; the gun shoots again at back / 10 */
        const double dt = 1.0 / fps[k]; pcg_trigger g; pcg_trigger_reset(&g); pcg_wait q = { 0, 0 };
        int shots = 0, pulled = 0; double first = -1;
        for (double t = dt; t < 2; t += dt) {
            const int can = t >= back * 0.1, p = !pulled && t >= 0.05; if (p) pulled = 1;
            const int n = pcg_trigger_step(&g, &w, t, dt, pcg_wait_step(&q, t, p, can, 1), 0, can);
            if (n && first < 0) first = t;
            shots += n;
        }
        const double waited = back * 0.1 - 0.05;
        if (waited > PCG_WAIT - 0.07 && waited < PCG_WAIT + 0.07) continue;      /* (one frame decides) */
        OK(shots == (waited < PCG_WAIT), "%d fps, back after %.1f s: %d shots", fps[k], back * 0.1, shots);
        if (shots) OK(first - back * 0.1 < 2.1 * dt, "%d fps: the shot comes %.3f s after the gun is out", fps[k], first - back * 0.1);
    }
    pcg_wait q = { 0, 0 };
    pcg_wait_step(&q, 1.0, 3, 0, 1); OK(pcg_wait_step(&q, 1.1, 0, 1, 1) == 1, "three pulls while it is away are more than one shot");
    pcg_wait_step(&q, 2.0, 1, 0, 1); pcg_wait_step(&q, 2.1, 0, 0, 0); OK(pcg_wait_step(&q, 2.2, 0, 1, 1) == 0, "a pull before a cutscene shoots after it");
    pcg_wait_step(&q, 3.0, 1, 0, 1); OK(pcg_wait_step(&q, 3.1, 1, 1, 1) == 1, "a new pull and the one that waits are two shots");
    OK(pcg_wait_step(&q, 4.0, 2, 1, 1) == 2 && pcg_wait_step(&q, 4.1, 0, 1, 1) == 0, "pulls of a gun that is out change");
}
static void test_dir(const char* root)                  /* the files are found from a program two folders below */
{
    snprintf(s_base, sizeof s_base, "%s/tests/guns/", root); find_dir();
    OK(strstr(s_dir, "/../../assets/guns") && holds(s_dir), "the shipped guns are not found: %s", s_dir);
    snprintf(s_base, sizeof s_base, "%s/none/", root); s_base[0] = '#'; find_dir();
    OK(!strcmp(s_dir + strlen(s_dir) - 5, "/guns"), "without files the folder is %s", s_dir);
}
/* a file changed while the game's thread has not fetched the last reading (a pause menu is open): it is read later, not lost */
static void rate(const char* dir, const char* text)
{
    char p[800]; snprintf(p, sizeof p, "%s/short_fuse.txt", dir);
    FILE* f = fopen(p, "wb"); if (f) { fputs(text, f); fclose(f); }
}
static void test_late(const char* dir)
{
    s_base[0] = 0; snprintf(s_dir, sizeof s_dir, "%s", dir);
    rate(dir, "rate = 1\n"); look();
    const uint32_t n = s_read_n; OK(n == 1 && s_read[n & 1u].w[PC_GUN_SHORT_FUSE].rate == 1.0f, "the test's file is not read");
    rate(dir, "rate = 22\n"); look();                       /* not fetched: s_taken is still 0 */
    OK(s_read_n == n, "a reading that nobody fetched is written over");
    s_taken = s_read_n; look();
    OK(s_read[s_read_n & 1u].w[PC_GUN_SHORT_FUSE].rate == 22.0f, "a change made before the last one was fetched is lost: rate %.0f", (double)s_read[s_read_n & 1u].w[PC_GUN_SHORT_FUSE].rate);
    const uint32_t m = s_read_n; s_taken = m; look(); OK(s_read_n == m, "it is read again without a change");
    char p[800]; snprintf(p, sizeof p, "%s/short_fuse.txt", dir); remove(p);
}
int main(int argc, char** argv)
{
#ifdef _WIN32
    _putenv("PS3_PC_GUNS=1");
#else
    setenv("PS3_PC_GUNS", "1", 1);
#endif
    test_pad(); test_hold(); test_wait(); test_dir(argc > 1 ? argv[1] : "."); if (argc > 2) test_late(argv[2]);
    printf("%s: %d checks, %d wrong\n", s_bad ? "FAIL" : "PASS", s_n, s_bad);
    return s_bad != 0;
}
