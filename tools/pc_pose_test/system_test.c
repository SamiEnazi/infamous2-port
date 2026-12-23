/* system_test.c -- the poses without a job (engine/libs/game/pose/pose_system.c) on recorded jobs, whole: each recording is turned
 * back into the lists the game's walk leaves (0x30158 and the attachments), taken and kicked as natives/main/pose_commands.cpp
 * does, made by a pool of threads and by "main" (its token polled through the hook on 0x38ABF8), and what lies in the game's
 * memory then is held against job 218's PC function.
 *   python -I build.py system_test.c ../../engine/libs/game/pose/pose_eval.c ../../engine/libs/game/pose/pose_eval_avx.c ../../engine/libs/game/pose/pose_eval_v2.c
 *          ../../engine/libs/spurs/native_jobs/job218.c ../../engine/libs/spurs/pc_batch.c      (see system.py)
 *   system_test.exe <list of recordings> [threads] */
#include "jrec218.h"
#include "../../engine/libs/game/pose/pose_system.c"
#include <float.h>
uint8_t* vm_base;
extern const wws_nmod wws_nmod_218;

/* ---- the engine around it ---- */
static struct { uint32_t at; ppu_hook_fn fn; } s_hook[8]; static int s_nhook;
int ppu_hook_exists(uint32_t a) { return a == 0x0038ABF8u || a == 0x0038B43Cu || a == 0x002E7BECu; }
ppu_hook_fn ppu_hook_get(uint32_t a) { for (int i = 0; i < s_nhook; i++) if (s_hook[i].at == a) return s_hook[i].fn; return NULL; }
int ppu_hook_set(uint32_t a, ppu_hook_fn fn) { for (int i = 0; i < s_nhook; i++) if (s_hook[i].at == a) { s_hook[i].fn = fn; return 1; } s_hook[s_nhook].at = a; s_hook[s_nhook++].fn = fn; return 1; }
void ppu_hook_call(struct ppu_context* c, ppu_hook_body body) { body(c); }
void (*volatile inf2_dlogic_help)(uint32_t, uint32_t); void (*volatile inf2_dlogic_idle_wait)(uint32_t, uint32_t); volatile uint64_t inf2_dlogic_help_jobs;
int inf2_dlogic_half_on(void) { return 0; }
float vk_postfx_render_scale(void) { return 1.5f; }
unsigned long long ps3_ms_now(void) { return GetTickCount64(); }
void ps3_host_place_self(int role) { (void)role; }
static int s_tier = 1;
int wc_tier(uint32_t m) { (void)m; return s_tier; }
void pc_phys_host_fill(pc_phys_host* t) { (void)t; }
static HANDLE s_sem; static uint32_t s_threads = 4; static volatile LONG s_lent;
uint32_t wws_pool_threads(void) { return s_threads; }
uint32_t wws_pool_lend(uint32_t n) { InterlockedAdd(&s_lent, (LONG)n); if (s_threads) ReleaseSemaphore(s_sem, (LONG)n, NULL); return s_threads; }
static DWORD WINAPI pool_main(LPVOID a) { (void)a; for (;;) { WaitForSingleObject(s_sem, INFINITE); pc_batch_help(); } return 0; }
static const wws_nmod* s_native = &wws_nmod_218;
const wws_nmod* wws_nmod_find(int m) { return m == 218 ? s_native : NULL; }
int wws_nmod_enabled(int m) { return m == 218; }

/* guest memory: the recording's, and the test's own between LOW and HIGH; every write is looked at */
enum { LOW = 0x00100000, HIGH = 0x00F00000, JOBS = 0x00110000, BLOCK = 0x00110100, LIST = 0x00110200, A_POSES = 0x00111000, A_BLENDS = 0x00112000, A_CURSOR = 0x00113000, A_VALUES = 0x00114000, A_BACK = 0x00115000,
       CAMERA = 0x00120000, PEOPLE = 0x00200000, ONE = 0x18000, MODEL = 0x1000, BONES = 0x2000, PAL = 0xA000, CHANS = 0x10000, HAND = 0x12000 };
typedef struct { uint32_t lo, hi; } span; static span s_may[1024]; static uint32_t s_nmay; static volatile LONG s_stray, s_puts;
static const uint8_t* t_read(wws_njob* nj, uint32_t ea, uint32_t n) { (void)nj; if (ea >= LOW && (uint64_t)ea + n <= HIGH) return vm + ea; return (uint64_t)ea + n < 0x100000000ull && have(ea, n ? n : 1) ? vm + ea : NULL; }
static void t_put(wws_njob* nj, uint32_t ea, const uint8_t* s, uint32_t n, const uint8_t* d)
{
    (void)nj; (void)d;
    uint32_t i = 0; while (i < s_nmay && !(ea >= s_may[i].lo && ea + n <= s_may[i].hi)) i++;
    if (i == s_nmay || (ea & 15) || !n || n > 0x4000) { InterlockedIncrement(&s_stray); return; }
    InterlockedIncrement(&s_puts); memcpy(vm + ea, s, n);
}
void wws_njob_services(wws_njob* nj) { nj->read = t_read; nj->put = t_put; }

/* ---- a recording as the game's lists ---- */
static void W(uint32_t ea, uint32_t v) { wbe(vm + ea, v); }
static void WF(uint32_t ea, float f) { uint32_t v; memcpy(&v, &f, 4); W(ea, v); }
static uint32_t U(const uint8_t* p) { return (uint32_t)p[0] << 8 | p[1]; }
typedef struct { uint32_t rig, N, NU, nback, now; uint32_t back[PP_MAX_BACK][2]; uint8_t root[64]; uint32_t bones, pal, chans; } job_in;
static int lists(const wws_njob* nj, job_in* o)
{
    const uint8_t* kp = nj->params; const wws_nbuf *r = &nj->buf[1], *l = &nj->buf[2];
    memset(o, 0, sizeof *o);
    if (r->list || !l->list || U(kp + 0x90) || U(kp + 0x92) || !have(r->ea, r->size)) return 0;
    const uint32_t nl = U(kp + 0x8E), nn = U(kp + 0x8C), C = U(kp + 0x94), V = U(kp + 0x96), P = U(kp + 0x9A); uint32_t part = 0, v = 0, nv = 0;
    if (!nl || nn != nl - 1 || nl > 64) return 0;
    memset(vm + BLOCK, 0, 0x200); W(LIST + 4, 0);
    for (uint32_t k = 0; k + 8 <= l->size; k += 8) {
        const uint32_t n = be(vm + l->ea + k) & 0x7FFF, ea = be(vm + l->ea + k + 4);
        if (!n) continue;
        if (!have(ea, n)) return 0;
        if (!part) { if (n != 16 * (nl + nn)) return 0; memcpy(vm + A_POSES, vm + ea, 16 * nl); memcpy(vm + A_BLENDS, vm + ea + 16 * nl, 16 * nn); part = C ? 1 : 3; continue; }
        if (part == 1) { if (n != C) return 0; memcpy(vm + A_CURSOR, vm + ea, n); uint32_t c = 0; while (c < n / 2 && U(vm + A_CURSOR + 2 * c) != 0xFFFF) c++; if (c == n / 2) return 0; W(LIST + 4, c); part = V ? 2 : 3; continue; }
        if (part == 2) { W(A_VALUES + 8 * nv, n); W(A_VALUES + 8 * nv++ + 4, ea); v += (n + 15) & ~15u; if (v >= V) part = 3; continue; }
        if (part == 3) { if (n != 8 * P) return 0; for (uint32_t i = 0; i < P; i++) { const uint32_t z = be(vm + ea + 8 * i), a = be(vm + ea + 8 * i + 4); if (z && o->nback < PP_MAX_BACK) { o->back[o->nback][0] = z; o->back[o->nback++][1] = a; } } part = 4; }
    }
    if (v != V || (P && part != 4)) return 0;
    for (uint32_t i = 0; i < nl; i++) if (vm[A_POSES + 16 * i + 12] & 2) return 0;
    memcpy(vm + JOBS, kp, 0x34); W(JOBS + 0x44, BLOCK); W(JOBS + 0x48, LIST);
    W(BLOCK + 4, A_POSES); W(BLOCK + 8, nl); W(BLOCK + 0x14, A_BLENDS); W(BLOCK + 0x18, nn); W(BLOCK + 0x24, A_BACK + 0x800); W(BLOCK + 0x34, A_BACK + 0x800);
    W(LIST, A_CURSOR); W(LIST + 0x10, A_VALUES); W(LIST + 0x14, nv); W(LIST + 0x20, V); W(LIST + 0x24, A_BACK); W(LIST + 0x28, o->nback); W(LIST + 0x34, U(kp + 0x98));
    o->rig = r->ea; o->N = U(vm + r->ea + 2); o->NU = U(vm + r->ea + 4 + U(vm + r->ea + 4) + 0x12); memcpy(o->root, kp + 0x40, 64);
    o->bones = be(kp + 0x80); o->pal = be(kp + 0x84); o->chans = be(kp + 0x88);
    return o->N <= 400 && o->NU <= 0x400;
}
static uint32_t may(uint32_t lo, uint32_t n) { s_may[s_nmay].lo = lo; s_may[s_nmay++].hi = lo + n; return lo; }
/* person p: a model of its own, its results in memory of its own, its hand-backs too (they are read first) */
static uint32_t base(uint32_t p) { return PEOPLE + ONE * p; }
static void person(uint32_t p, const job_in* j, int kids)
{
    const uint32_t b = base(p), m = b + MODEL, rec = m + 0x1F0 + 96;
    memset(vm + m, 0, 0x400); memset(vm + b + BONES, 0xCD, 64 * j->N); memset(vm + b + PAL, 0xCD, 48 * j->N); memset(vm + b + CHANS, 0, 4 * j->NU + 32);
    memcpy(vm + rec, j->root, 64); memcpy(vm + m + 0x1F0, j->root, 64); W(rec + 0x48, b + PAL); W(m + 0x1F0 + 0x48, b + PAL); W(b + 0x18C, m);
    for (int k = 0; k < kids; k++) { const uint32_t c = m + 0x400 + 0x80 * (uint32_t)k; memset(vm + c, 0, 0x80); W(c + 0x1C, m); vm[c + 0x64] = 1; W(c + 0x60, (uint32_t)(k * 7) % j->N); W(c + 0x20, k + 1 < kids ? c + 0x80 : 0); }
    if (kids) W(m + 0x110, m + 0x400);
    may(b + BONES, 64 * j->N); may(b + PAL, 48 * j->N); may(b + CHANS, (4 * j->NU + 15) & ~15u);
    uint32_t at = b + HAND;
    for (uint32_t k = 0; k < j->nback; k++) { const uint32_t n = j->back[k][0]; W(A_BACK + 8 * k, n); W(A_BACK + 8 * k + 4, at); if (have(j->back[k][1], n)) memcpy(vm + at, vm + j->back[k][1], n); else memset(vm + at, 0, n); may(at, n); at += (n + 15) & ~15u; }
}
static uint32_t kick_it(const pc_pose_host* h, uint32_t p, const job_in* j)
{
    const uint32_t b = base(p), m = b + MODEL;
    if (!h->take(JOBS, BLOCK, LIST, j->rig)) return 0;
    const uint32_t tok = h->kick(b, m, m + 0x1F0 + 96, m + 0x1F0, b + BONES, j->pal ? b + PAL : 0, j->chans ? b + CHANS : 0);
    if (tok != ~0u) W(b + 0x610, tok);
    return tok;
}
/* the token test, as 0x32F24 calls it */
static int s_chain_says = 1, s_chain;
static void chain(ppu_context* c) { s_chain++; c->gpr[3] = (uint64_t)s_chain_says; }
static int done_yet(uint32_t p)
{
    static ppu_context c; const uint32_t tok = base(p) + 0x610;
    c.thread_id = 1; c.gpr[3] = (uint32_t)(384 * (int32_t)(int8_t)vm[tok] + (int32_t)be(vm + MANAGERS_AT)); c.gpr[4] = tok;
    ppu_hook_get(0x0038ABF8u)(&c, chain);
    return (uint8_t)c.gpr[3];
}
static void walk(void) { static ppu_context c; c.thread_id = 1; ppu_hook_get(0x002E7BECu)(&c, chain); }

/* ---- the results ---- */
typedef struct { double pos, axis, pal, back, ch; uint64_t n; } worst;
static uint8_t s_ref[ONE];                                              /* person 0's memory after job 218's PC function */
static double off(const uint8_t* a, const uint8_t* b, uint32_t n) { double w = 0; for (uint32_t i = 0; i + 4 <= n; i += 4) { const float x = pi_rf(a + i), y = pi_rf(b + i); if (be(a + i) == be(b + i)) continue; const double d = fabs((double)x - y); if (!(d <= w)) w = d == d ? d : 1e30; } return w; }
static int against(uint32_t p, const job_in* j, worst* w, double limit)
{
    const uint8_t* g = vm + base(p); double far_ = 0;
    for (uint32_t k = 0; k < j->N; k++) { const double d = off(g + BONES + 64 * k + 48, s_ref + BONES + 64 * k + 48, 12); if (d > far_) far_ = d; const double e = off(g + BONES + 64 * k, s_ref + BONES + 64 * k, 48); if (e > w->axis) w->axis = e; }
    if (far_ > w->pos) w->pos = far_;
    if (j->pal) for (uint32_t k = 0; k < j->N; k++) for (int r = 0; r < 3; r++) { const uint32_t o = PAL + 48 * k + 16 * (uint32_t)r; const double e = off(g + o, s_ref + o, 12); if (e > w->pal) w->pal = e; }
    const double c = off(g + CHANS, s_ref + CHANS, 4 * j->NU); if (c > w->ch) w->ch = c;
    w->n++;
    return far_ <= limit;
}
static int sound(uint32_t p, const job_in* j)                            /* every number of the results is one */
{
    const uint8_t* g = vm + base(p);
    for (uint32_t i = 0; i < 16 * j->N; i++) if (!isfinite(pi_rf(g + BONES + 4 * i))) return 0;
    if (j->pal) for (uint32_t i = 0; i < 12 * j->N; i++) if (!isfinite(pi_rf(g + PAL + 4 * i))) return 0;
    return 1;
}
static uint32_t s_rnd = 7; static uint32_t rnd(void) { s_rnd = s_rnd * 1664525u + 1013904223u; return s_rnd >> 8; }
static int no_run(wws_njob* nj) { nj->fallback = 0x40; return 0; }
static int no_eval(pp_req* q, const pp_io* io) { (void)io; if (q->rigid) return pp_api_v3.eval(q, io); return PP_NO_STEP; }
static int no_bake(const pp_io* io) { (void)io; return 0; }
static void no_quiet(uint32_t f, uint64_t b) { (void)f; (void)b; }

#define BAD(...) do { bad++; if (bad < 30) { printf("BAD: " __VA_ARGS__); printf("  %s\n", strrchr(line, 92)); } } while (0)
int main(int c, char** v)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    vm = VirtualAlloc(0, 0x100000000ull, MEM_RESERVE, PAGE_READWRITE); vm_base = vm;
    VirtualAlloc(vm + LOW, HIGH - LOW, MEM_COMMIT, PAGE_READWRITE);
    if (c > 2) s_threads = (uint32_t)atoi(v[2]);
    const int mode = c > 3 ? atoi(v[3]) : 1; _putenv_s("PS3_PC_POSE_HOST", mode == 2 ? "2" : "1");
    s_sem = CreateSemaphoreA(NULL, 0, 1 << 30, NULL);
    for (uint32_t i = 0; i < s_threads; i++) CloseHandle(CreateThread(NULL, 0, pool_main, NULL, 0, NULL));
    W(MANAGERS_AT, 0x00B01000);
    pc_pose_host_install();
    const pc_pose_host* h = pc_pose_host_table();
    if (h->mode != (uint32_t)mode) { printf("not on\n"); return 2; }
    const pp_api* real = s_api;
    static const pp_api none = { no_eval, no_bake, no_quiet };
    static const wws_nmod never = { 218, "never", no_run, NULL, NULL, 0, 0, 0 };
    FILE* f = fopen(v[1], "r"); static char line[1024]; int bad = 0, jobs = 0, skipped = 0, same = 0, held = 0; uint32_t damaged = 0, refused = 0; uint64_t kicked = 0;
    worst one = {0}, crowd = {0}, away = {0};
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\t\r\n")] = 0;
        static wws_njob nj; static job_in j;
        if (!jr_load(line, &nj) || !lists(&nj, &j)) { skipped++; continue; }
        /* the reference: job 218's PC function through this system's own way to it (the evaluator says no) */
        s_nmay = 0; s_api = &none; s_mode = 1; person(0, &j, 0);
        const uint32_t t0 = kick_it(h, 0, &j);
        if (!t0) { BAD("not taken"); continue; }
        while (!done_yet(0)) _mm_pause();
        walk();
        memcpy(s_ref, vm + base(0), ONE);
        jobs++;
        /* ... which has to be what the recorded job makes in its own places */
        {
            static uint8_t was[64 * 512]; s_nmay = 0; may(j.bones, 64 * j.N); if (j.pal) may(j.pal, 48 * j.N); if (j.chans) may(j.chans, (4 * j.NU + 15) & ~15u);
            prime(j.bones, was, 64 * j.N); if (j.pal) prime(j.pal, was, 48 * j.N); if (j.chans) prime(j.chans, was, (4 * j.NU + 15) & ~15u);
            static uint8_t z[0x4000]; for (uint32_t k = 0; k < j.nback; k++) { if (!have(j.back[k][1], j.back[k][0])) prime(j.back[k][1], z, j.back[k][0]); may(j.back[k][1], j.back[k][0]); }
            nj.put = t_put; nj.read = t_read;
            if (!wws_nmod_218.run(&nj)) BAD("the recorded job itself is not taken");
            else if (memcmp(vm + j.bones, s_ref + BONES, 64 * j.N) || (j.pal && memcmp(vm + j.pal, s_ref + PAL, 48 * j.N))) BAD("not the recorded job's own result"); else same++;
            jr_load(line, &nj); lists(&nj, &j);                       /* (its hand-backs are written: once more) */
        }
        if (mode == 2) {                                             /* the check: the evaluator's into its own memory, the "job's" result comes after */
            s_api = real; s_mode = 2; s_nmay = 0; person(0, &j, 0);
            const LONG puts = s_puts;
            if (kick_it(h, 0, &j) != ~0u || s_puts != puts) BAD("the check wrote or made a request");
            memcpy(vm + base(0) + BONES, s_ref + BONES, ONE - BONES); W(base(0) + 0x610, 0x02000001u);
            const uint64_t n = s_cmp.poses; done_yet(0);
            if (s_cmp.poses != n + 1) BAD("not compared");
            walk();
            continue;
        }
        /* one: main and the pool, nothing left out (near) */
        W(CAMERA_AT, 0); walk();
        s_api = real; s_nmay = 0; person(0, &j, 3); kicked++;
        if (!kick_it(h, 0, &j)) BAD("not taken");
        while (!done_yet(0)) { if (s_rnd++ & 1) inf2_dlogic_help(be(vm + MANAGERS_AT) - 768u, base(0) + 0x610); else inf2_dlogic_idle_wait(be(vm + MANAGERS_AT) - 768u, base(0) + 0x610); }
        if (!against(0, &j, &one, 0.3)) BAD("one: a joint %.3f cm off", one.pos);
        /* a crowd of it at once, some near, some far, polled in the world tick's way or only finished by the scene walk */
        W(CAMERA_AT, CAMERA); for (int k = 0; k < 3; k++) { WF(CAMERA + 0x89F0 + 4 * k, pi_rf(j.root + 48 + 4 * k) + (k ? 0 : (jobs & 1) ? 300.0f : 9000.0f)); WF(CAMERA + 0x70 + 4 * k, k == 0); } WF(CAMERA + 0x2AC, 0.36f);
        walk();                                                     /* (the camera is looked at once a frame) */
        const uint32_t n = 60; s_nmay = 0;
        for (uint32_t p = 0; p < n; p++) { person(p, &j, (int)(p % 5)); if (!kick_it(h, p, &j)) BAD("person %u not taken", p); kicked++; if (vm[base(p) + 0x610] != PC_POSE_SLOT) BAD("token"); }
        if (jobs % 3) { for (uint32_t left = n, turn = 0; left; turn++) { left = 0; for (uint32_t p = 0; p < n; p++) if (!done_yet(p)) { left++; break; } if (left) inf2_dlogic_idle_wait(be(vm + MANAGERS_AT) - 768u, base(turn % n) + 0x610); } }
        walk();
        for (uint32_t p = 0; p < n; p++) {
            if (!done_yet(p) || pc_pose_host_out(be(vm + base(p) + 0x610))) BAD("person %u is not done after the walk", p);
            if (!sound(p, &j)) BAD("person %u: a number that is none", p);
            if (!against(p, &j, (jobs & 1) ? &crowd : &away, (jobs & 1) ? 0.3 : 60.0)) BAD("person %u: a joint far off (%.2f cm)", p, (jobs & 1) ? crowd.pos : away.pos);
        }
        if (s_out || s_front != s_in) BAD("something is left");
        /* 0x38B43C: waits, then the token says nothing is out */
        { static ppu_context x; person(1, &j, 0); kick_it(h, 1, &j); kicked++; x.thread_id = 1; x.gpr[3] = be(vm + MANAGERS_AT) - 768u; x.gpr[4] = base(1) + 0x610; ppu_hook_get(0x0038B43Cu)(&x, chain); if (vm[base(1) + 0x610] != 0xFF || of_token(PC_POSE_SLOT << 24 | ((s_in - 1u) & 0xFFFFFFu))) BAD("the waiting call"); }
        /* damaged: words of the lists, of the values and the camera's; nothing outside is written, every number out is one */
        for (int k = 0; k < 24; k++) {
            static const uint32_t odd[] = { 0xFFFFFFFF, 0x7FC00000, 0x7F800000, 0xFF800000, 0x7F7FFFFF, 0, 0x80000000, 1, 0x4000, 0x8000 };
            jr_load(line, &nj); lists(&nj, &j); s_nmay = 0; person(0, &j, k % 4);
            const uint32_t nl = be(vm + BLOCK + 8), nv = be(vm + LIST + 0x14);
            for (int m = 0; m < 3; m++) {
                const uint32_t val = odd[rnd() % 10];
                switch (rnd() % 7) {
                case 0: W(A_POSES + 4 * (rnd() % (4 * nl)), val); break;
                case 1: W(A_BLENDS + 4 * (rnd() % (4 * nl)), val); break;
                case 2: if (nv) { const uint32_t e = A_VALUES + 8 * (rnd() % nv), ea = be(vm + e + 4), z = be(vm + e); if (z >= 4 && have(ea, z)) W(ea + 4 * (rnd() % (z / 4)), val); } break;
                case 3: W(A_CURSOR + 4 * (rnd() % 24), val); break;
                case 4: W(LIST + 4 * (rnd() % 14), val); break;
                case 5: W(BLOCK + 4 * (rnd() % 14), val); break;
                case 6: W(base(0) + MODEL + 0x1F0 + 96 + 4 * (rnd() % 16), val); break;
                }
            }
            for (uint32_t o = BLOCK; o < LIST + 0x40; o += 4) { const uint32_t a = be(vm + o); if (a >= HIGH && a < 0xF0000000u && (o == BLOCK + 4 || o == BLOCK + 0x14 || o == BLOCK + 0x24 || o == BLOCK + 0x34 || o == LIST || o == LIST + 0x10 || o == LIST + 0x24)) W(o, LOW + 0x8000); }     /* (memory that is not there: the engine's is) */
            for (uint32_t i = 0; i < PP_MAX_BACK; i++) { const uint32_t z = be(vm + A_BACK + 8 * i) & 0x7FFF, ea = be(vm + A_BACK + 8 * i + 4); if (z && ea >= LOW && ea < HIGH) may(ea, (z + 15) & ~15u); }      /* (what the list says is where it goes, damaged or not) */
            damaged++;
            s_nodd = 0;
            if (!kick_it(h, 0, &j)) { refused++; continue; }
            walk();
            const uint32_t b0 = be(vm + base(0) + BONES);
            if (b0 != 0xCDCDCDCDu && !sound(0, &j)) BAD("damaged input: a number that is none came out");
        }
        s_nodd = 0;
        if (s_stray) { BAD("%ld writes outside of the results", s_stray); s_stray = 0; }
        /* a step nobody knows: held for a frame with its root, its rig the job's from then on */
        if (jobs % 16 == 1) {
            jr_load(line, &nj); lists(&nj, &j); s_nmay = 0; person(0, &j, 0);
            const uint32_t b = base(0), m = b + MODEL;
            memcpy(vm + b + BONES, s_ref + BONES, 64 * j.N); memcpy(vm + b + HAND, s_ref + PAL, 48 * j.N < 0x5000 ? 48 * j.N : 0x5000);
            W(m + 0x1F0 + 0x48, b + HAND);
            const uint32_t rec = m + 0x1F0 + 96; WF(rec + 48, pi_rf(j.root + 48) + 10.0f);
            s_api = &none; s_native = &never;
            const uint64_t was = s_held;
            if (!kick_it(h, 0, &j)) BAD("not taken (held)");
            walk();
            s_api = real; s_native = &wws_nmod_218;
            if (48 * j.N < 0x5000) {
                if (s_held != was + 1) BAD("not held"); else held++;
                double w = 0; for (uint32_t k = 0; k < j.N; k++) { const double d = fabs((double)pi_rf(vm + b + BONES + 64 * k + 48) - pi_rf(s_ref + BONES + 64 * k + 48) - 10.0); if (d > w) w = d; }
                if (w > 0.05) BAD("held: %.3f cm off its root", w);
            }
            if (h->take(JOBS, BLOCK, LIST, j.rig)) BAD("its rig is still taken");
            s_nodd = 0;
        }
    }
    printf("%d jobs (%d skipped), %u threads: %d the recorded job's bytes through the way to job 218; %d bad\n", jobs, skipped, s_threads, same, bad);
    if (mode == 2) printf("the check: %llu compared, %llu not made; worst %.4f cm, mean %.5f; axes %.5f, palettes %.5f, handed back %.4f; over half a cm %llu; numbers that are none %llu / %llu\n", (unsigned long long)s_cmp.poses, (unsigned long long)s_cmp.declined, s_cmp.worst,
        s_cmp.places ? s_cmp.sum / s_cmp.places : 0, s_cmp.axis, s_cmp.pal, s_cmp.back, (unsigned long long)s_cmp.over, (unsigned long long)s_cmp.nan_ours, (unsigned long long)s_cmp.nan_job);
    else {
        printf("one: worst joint %.4f cm, axes %.5f, channels %.5f; a crowd of 60 near: %.4f cm, %.5f; far (detail, shared): %.2f cm\n", one.pos, one.axis, one.ch, crowd.pos, crowd.axis, away.pos);
        printf("kicked %llu: %llu made by main, %llu shared, %llu slept; levels %llu %llu %llu %llu %llu; not taken by the evaluator %llu, as job 218 %llu, held %llu (%d looked at)\n", (unsigned long long)kicked, (unsigned long long)s_by_main, (unsigned long long)g_pp_count.shared,
            (unsigned long long)s_waits, (unsigned long long)g_pp_count.lod[0], (unsigned long long)g_pp_count.lod[1], (unsigned long long)g_pp_count.lod[2], (unsigned long long)g_pp_count.lod[3], (unsigned long long)g_pp_count.lod[4],
            (unsigned long long)(s_why[1] + s_why[2] + s_why[3] + s_why[4] + s_why[5] + s_why[6]), (unsigned long long)s_as_job, (unsigned long long)s_held, held);
        printf("damaged: %u, of them %u not taken by take(); unpacked %llu clips, asked %llu\n", damaged, refused, (unsigned long long)g_pp_count.bakes, (unsigned long long)g_pp_count.asks);
    }
    return bad != 0;
}
