/*
 * inf2_evbus.c -- the script event lists' probe (fix/freeze-events, 2026-12-05; REVIEW.md F3.2 / F3.4 L1).
 * Title knowledge for the v1.04 EBOOT (PPU-41a7d047...).
 *
 * 0x360770 (queue_script_event; r3 = the actor, r4 = key, r5 = value) puts (key, value) in the actor's list at
 * actor+4800 ({ptr, count}, 8-byte entries; the game's own find is 0x6494AC). It holds at most 16 entries: a 17th
 * new key is dropped without a word (`if (count <= 15)`, no else), and a key already waiting gets the new value
 * (two changes of one key between two flushes become one). Value 6 takes another path (0x3606FC, at once). The
 * lists are flushed once a frame under 0x361B3C. The PS3 ran this at ~30 fps; the port's frames last 4-500 ms and
 * the game clock catches up after a stall (PS3_GCLOCK_CARRY), so: does a list ever fill, or a waiting key change?
 *
 * PS3_EVBUS_PROBE (default 1; 0 = no hook): before the game's own call, the list is read as the game will read it
 * (nothing is written, the game's call runs unchanged). Counted: calls, value-6 calls, appends, drops (list full),
 * overwrites with another value, overwrites with the same value, the deepest list. Logged: every drop (the first
 * 64, then every 100th) and the first 32 changed overwrites ([evbus] DROP / OVERWRITE: actor, key, value, depth,
 * caller, main's frame so far), one [evbus] line in a second that counted a drop or overwrite (else every 30 s), and the counts go on
 * main's slow-frame line (ev=). Cost: one hook call and a scan of at most 16 entries per call.
 */
#include "../../runtime/ppu/ppu_context.h"
#include "../../include/ps3emu/ppu_hooks.h"
#include "../../include/ps3emu/ps3_slowframe.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <pthread.h>
#include <unistd.h>
#endif

extern uint8_t* vm_base;
typedef uint32_t __attribute__((aligned(1))) ev_u32u;
static inline uint32_t R32(uint32_t ea) { return __builtin_bswap32(*(volatile const ev_u32u*)(vm_base + ea)); }
static inline int gptr(uint32_t a) { return a >= 0x10000u && a < 0xC0000000u; }

double ps3_sf_frame_ms(void);           /* ps3_slowframe.c: main's frame so far */

static volatile uint64_t s_calls, s_imm, s_app, s_drop, s_ovw, s_same, s_hist[5];
static volatile uint32_t s_maxdep;
static volatile long s_logged_drop, s_logged_ovw;

static void hook_360770(ppu_context* c, ppu_hook_body body)
{
    const uint32_t a = (uint32_t)c->gpr[3], key = (uint32_t)c->gpr[4], val = (uint32_t)c->gpr[5], lr = (uint32_t)c->lr;
    __atomic_add_fetch(&s_calls, 1, __ATOMIC_RELAXED);
    if (val == 6u) { __atomic_add_fetch(&s_imm, 1, __ATOMIC_RELAXED); ppu_hook_call(c, body); return; }
    if (gptr(a)) {
        const uint32_t list = R32(a + 4800u), n = R32(a + 4804u);
        int found = -1;
        if (gptr(list))
            for (uint32_t i = 0; i < n && i < 64u; i++) if (R32(list + 8u * i) == key) { found = (int)i; break; }
        if (found >= 0) {
            const uint32_t old = R32(list + 8u * (uint32_t)found + 4u);
            if (old != val) {
                __atomic_add_fetch(&s_ovw, 1, __ATOMIC_RELAXED);
                ps3_sf_ev(0, 1, n);
                const long k = __atomic_add_fetch(&s_logged_ovw, 1, __ATOMIC_RELAXED);
                if (k <= 32)
                    fprintf(stderr, "[evbus] OVERWRITE #%ld actor %08X key %08X: waiting value %u -> %u (list %u deep), caller lr %08X,"
                            " main's frame so far %.1f ms\n", k, a, key, old, val, n, lr, ps3_sf_frame_ms());
            } else __atomic_add_fetch(&s_same, 1, __ATOMIC_RELAXED);
        } else if (n >= 16u) {
            __atomic_add_fetch(&s_drop, 1, __ATOMIC_RELAXED);
            ps3_sf_ev(1, 0, n);
            const long k = __atomic_add_fetch(&s_logged_drop, 1, __ATOMIC_RELAXED);
            if (k <= 64 || k % 100 == 0) {
                char keys[16 * 9 + 1]; int o = 0; keys[0] = 0;
                for (uint32_t i = 0; gptr(list) && i < 16u && o < (int)sizeof keys - 9; i++) o += snprintf(keys + o, sizeof keys - o, " %08X", R32(list + 8u * i));
                fprintf(stderr, "[evbus] DROP #%ld actor %08X key %08X value %u: the list is full (%u), caller lr %08X, main's frame so far"
                        " %.1f ms; waiting keys:%s\n", k, a, key, val, n, lr, ps3_sf_frame_ms(), keys);
            }
        } else {
            __atomic_add_fetch(&s_app, 1, __ATOMIC_RELAXED);
            const uint32_t d = n + 1u;
            __atomic_add_fetch(&s_hist[d <= 4 ? 0 : d <= 8 ? 1 : d <= 12 ? 2 : d <= 15 ? 3 : 4], 1, __ATOMIC_RELAXED);
            if (d > s_maxdep) s_maxdep = d;
            ps3_sf_ev(0, 0, d);
        }
    }
    ppu_hook_call(c, body);
}

#ifdef _WIN32
static DWORD WINAPI ev_log(LPVOID arg)
#else
static void* ev_log(void* arg)
#endif
{
    (void)arg;
    uint64_t lc = 0, lbad = 0;
    for (unsigned t = 1;; t++) {
#ifdef _WIN32
        Sleep(1000);
#else
        sleep(1);
#endif
        const uint64_t calls = s_calls, bad = s_drop + s_ovw;
        if (calls == lc || (bad == lbad && t % 30u)) continue;   /* a line when a drop / overwrite was counted, else every 30 s */
        lc = calls; lbad = bad;
        fprintf(stderr, "[evbus] t=%u calls=%llu value6=%llu appended=%llu dropped=%llu overwritten=%llu same=%llu deepest=%u"
                " depth=%llu,%llu,%llu,%llu,%llu (1-4,5-8,9-12,13-15,16)\n", t, (unsigned long long)calls,
                (unsigned long long)s_imm, (unsigned long long)s_app, (unsigned long long)s_drop, (unsigned long long)s_ovw,
                (unsigned long long)s_same, s_maxdep, (unsigned long long)s_hist[0], (unsigned long long)s_hist[1],
                (unsigned long long)s_hist[2], (unsigned long long)s_hist[3], (unsigned long long)s_hist[4]);
    }
#ifdef _WIN32
    return 0;
#else
    return NULL;
#endif
}

void inf2_evbus_install(void)
{
    static int done;
    if (done) return;
    done = 1;
    const char* e = getenv("PS3_EVBUS_PROBE");
    if (e && e[0] == '0') return;
    if (!ppu_hook_exists(0x00360770u)) { fprintf(stderr, "[evbus] the script event probe needs hook slot 0x360770 (cheats/hooks.txt): off\n"); return; }
    ppu_hook_set(0x00360770u, hook_360770);
#ifdef _WIN32
    CreateThread(NULL, 1u << 16, ev_log, NULL, 0, NULL);
#else
    pthread_t th;
    if (pthread_create(&th, NULL, ev_log, NULL) == 0) pthread_detach(th);
#endif
    fprintf(stderr, "[evbus] script event lists (0x360770): drops and overwrites counted (PS3_EVBUS_PROBE=0: off)\n");
}
