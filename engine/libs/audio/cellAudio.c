/*
 * ps3recomp - cellAudio HLE implementation
 *
 * Real audio mixing and output. A background mixing thread reads audio data
 * from each active port's buffer in guest memory, mixes them, and outputs
 * to the host audio device.
 *
 * Backend selection:
 *   - Windows default: WASAPI (via mmdeviceapi)
 *   - Everywhere else / if PS3RECOMP_AUDIO_USE_SDL defined: SDL3 audio
 *
 * Define PS3RECOMP_AUDIO_USE_SDL (or the older PS3RECOMP_AUDIO_USE_SDL2) to
 * force the SDL backend on Windows.
 */

#include "../../runtime/memory/vm.h"   /* vm_commit */
#include "../../include/ps3emu/log_first.h"   /* PS3_LOG_FIRST */
#include "cellAudio.h"
#include "../../include/ps3emu/ps3_toggles.h"   /* PS3_AUDIO_VOLUME live (PS3_TOGGLE_FILE) */
#include "../../include/ps3emu/ps3_settings.h"  /* (au3) PS3_AUDIO_HOLD live (the menu's "Sound buffer") */
#include "../../runtime/ppu/ppu_memory.h"   /* vm_base, vm_read64, vm_write32 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <math.h>
#include <ctype.h>
#ifdef __linux__
/* (GitHub #101) The PipeWire-or-PulseAudio choice is SDL3's own now: its "pipewire" driver is tried first and
 * steps aside (to "pulseaudio") when PipeWire lists no audio devices -- Ubuntu 22.04 and others run PipeWire for
 * screen sharing next to PulseAudio -- or is older than 1.0. The hand pick SDL2 needed (pipewire when the
 * pipewire-pulse process ran and its socket was there) is gone. SDL_AUDIO_DRIVER=<name> (SDL2's
 * SDL_AUDIODRIVER too: SDL3 reads the old name when the new one is unset) still chooses. */

/* (GitHub #122, #120) SDL's audio init runs on a game thread (cellAudioInit) while cellPad's controller
 * thread and the window's event pump (RSX thread) call into SDL. SDL's init is not made for that, and
 * sdl2-compat (SteamOS, Bazzite) keeps lists without a lock: #122's Bazzite log aborts with "corrupted size
 * vs. prev_size" at exactly this point, just after a controller was opened. So the init and the device open
 * take the lock cellPad already holds around its own SDL work and the pump's queue drain (a pump that finds
 * it held skips one 4 ms pass). Weak: the audio tests build this file without cellPad.c.
 * PS3_AUDIO_SDL_LOCK=0 = without it, as before. */
void cellPad_host_sdl_lock(void) __attribute__((weak));
void cellPad_host_sdl_unlock(void) __attribute__((weak));
static int audio_sdl_lock(void)
{
    const char* e = getenv("PS3_AUDIO_SDL_LOCK");
    if ((e && *e == '0') || !cellPad_host_sdl_lock || !cellPad_host_sdl_unlock) return 0;
    cellPad_host_sdl_lock();
    return 1;
}
#endif

/* Event-queue push/lookup (runtime/syscalls/sys_event.c). Forward-declared
 * rather than including sys_event.h to avoid pulling PPU context/syscall
 * table types into the HLE audio module. */
extern int      sys_event_queue_push_by_id(uint32_t queue_id,
                                            uint64_t source, uint64_t data1,
                                            uint64_t data2,  uint64_t data3);
extern uint32_t sys_event_find_queue_by_key(uint64_t key);
extern uint32_t sys_event_queue_create_direct(uint64_t key, int32_t size);

/* ---------------------------------------------------------------------------
 * Backend selection
 * -----------------------------------------------------------------------*/

#if defined(PS3RECOMP_AUDIO_USE_SDL) || defined(PS3RECOMP_AUDIO_USE_SDL2)
  #define AUDIO_BACKEND_SDL     1
  #define AUDIO_BACKEND_WASAPI  0
#elif defined(_WIN32)
  #define AUDIO_BACKEND_SDL     0
  #define AUDIO_BACKEND_WASAPI  1
#else
  #define AUDIO_BACKEND_SDL     1
  #define AUDIO_BACKEND_WASAPI  0
#endif

#if AUDIO_BACKEND_WASAPI
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #include <windows.h>
  #include <mmdeviceapi.h>
  #include <audioclient.h>
  #include <process.h>

  /* Define WASAPI COM GUIDs (avoids needing uuid.lib linkage for these) */
  #ifdef __cplusplus
    #define GUID_SECT
  #else
    #define GUID_SECT
  #endif
  #ifndef DEFINE_AUDIO_GUID
    #ifdef INITGUID
      #define DEFINE_AUDIO_GUID(name, l, w1, w2, b1, b2, b3, b4, b5, b6, b7, b8) \
              const GUID name = { l, w1, w2, { b1, b2, b3, b4, b5, b6, b7, b8 } }
    #else
      #define DEFINE_AUDIO_GUID(name, l, w1, w2, b1, b2, b3, b4, b5, b6, b7, b8) \
              const GUID name = { l, w1, w2, { b1, b2, b3, b4, b5, b6, b7, b8 } }
    #endif
  #endif
  DEFINE_AUDIO_GUID(ps3r_CLSID_MMDeviceEnumerator, 0xBCDE0395,0xE52F,0x467C,0x8E,0x3D,0xC4,0x57,0x92,0x91,0x69,0x2E);
  DEFINE_AUDIO_GUID(ps3r_IID_IMMDeviceEnumerator,  0xA95664D2,0x9614,0x4F35,0xA7,0x46,0xDE,0x8D,0xB6,0x36,0x17,0xE6);
  DEFINE_AUDIO_GUID(ps3r_IID_IAudioClient,         0x1CB9AD4C,0xDBFA,0x4c32,0xB1,0x78,0xC2,0xF5,0x68,0xA7,0x03,0xB2);
  DEFINE_AUDIO_GUID(ps3r_IID_IAudioRenderClient,   0xF294ACFC,0x3146,0x4483,0xA7,0xBF,0xAD,0xDC,0xA7,0xC2,0x60,0xE2);
  DEFINE_AUDIO_GUID(ps3r_IID_IMMNotificationClient, 0x7991EEC9,0x7E89,0x4D85,0x83,0x90,0x6C,0x70,0x3C,0xEC,0x60,0xC0);
  DEFINE_AUDIO_GUID(ps3r_IID_IUnknown,             0x00000000,0x0000,0x0000,0xC0,0x00,0x00,0x00,0x00,0x00,0x00,0x46);

  /* Map to the names used in the code */
  #define IID_IMMDeviceEnumerator  ps3r_IID_IMMDeviceEnumerator
  #define CLSID_MMDeviceEnumerator ps3r_CLSID_MMDeviceEnumerator
  #define IID_IAudioClient         ps3r_IID_IAudioClient
  #define IID_IAudioRenderClient   ps3r_IID_IAudioRenderClient
#endif

#if AUDIO_BACKEND_SDL
  #include <SDL3/SDL.h>
#endif

/* Portable threading */
#ifdef _WIN32
  #include <windows.h>
  typedef HANDLE thread_t;
  typedef CRITICAL_SECTION mutex_t;
  #define mutex_init(m)    InitializeCriticalSection(m)
  #define mutex_destroy(m) DeleteCriticalSection(m)
  #define mutex_lock(m)    EnterCriticalSection(m)
  #define mutex_unlock(m)  LeaveCriticalSection(m)
#else
  #include <pthread.h>
  #include <unistd.h>
  #include <time.h>
  typedef pthread_t thread_t;
  typedef pthread_mutex_t mutex_t;
  #define mutex_init(m)    pthread_mutex_init(m, NULL)
  #define mutex_destroy(m) pthread_mutex_destroy(m)
  #define mutex_lock(m)    pthread_mutex_lock(m)
  #define mutex_unlock(m)  pthread_mutex_unlock(m)
#endif

/* (au2) PS3_AUDIO_CHAIN_PRIO's writer search (Linux; defined with the POSIX mixer below) */
#if defined(__linux__)
#include <stdatomic.h>
static void audio_chain_arm(int p, u32 guest_buf, u32 bytes);
static void audio_chain_disarm(int p);
static void audio_hold_cleared(int p, u32 blk);   /* (au3) PS3_AUDIO_HOLD: the mixer consumed and cleared the block */
static void audio_hold_consumed(int p, u32 blk, u64 ridx, const float* src, u32 n);   /* (au4) before the clear: the delay, the diag */
#else
#define audio_chain_arm(p, b, n) ((void)0)
#define audio_chain_disarm(p) ((void)0)
#define audio_hold_cleared(p, b) ((void)0)
#define audio_hold_consumed(p, b, r, s, n) ((void)0)
#endif

/* ---------------------------------------------------------------------------
 * Internal state
 * -----------------------------------------------------------------------*/

/* Per-port audio buffer allocated on the host side.
 * In a full emulator these would be in guest VM memory; here we allocate
 * host buffers and expose their addresses through portAddr/readIndexAddr. */
#define AUDIO_PORT_BUF_MAX  (CELL_AUDIO_BLOCK_32 * CELL_AUDIO_BLOCK_SAMPLES * CELL_AUDIO_PORT_8CH)

typedef struct {
    int                  in_use;
    int                  running;
    CellAudioPortParam   param;
    float*               buffer;        /* host audio buffer (float samples) */
    u32                  buf_size;       /* buffer size in bytes */
    u64                  read_index;     /* current read position (block index) */
    u64                  write_index;    /* where the game is writing */
    /* For address reporting to guest */
    u64                  port_addr;      /* guest-visible buffer address */
    u64                  read_idx_addr;  /* guest-visible read index address */
} AudioPortSlot;

static int            s_audio_initialized = 0;
static AudioPortSlot  s_ports[CELL_AUDIO_PORT_MAX];

/* Event queue notification */
typedef struct {
    int  in_use;
    u64  key;
} AudioNotifySlot;
static AudioNotifySlot s_notify_queues[CELL_AUDIO_MAX_NOTIFY_EVENT_QUEUES];

/* Timestamp anchor for cellAudioGetPortTimestamp (microseconds, set at init) */
static u64            s_audio_start_us = 0;

/* Mixing thread */
static unsigned long long g_audio_dropped;   /* frames the device had no room for */
static volatile int  s_mix_thread_running = 0;
static thread_t      s_mix_thread;
#ifndef _WIN32
/* Is s_mix_thread a thread that exists and has not been joined? The Win32
 * branch asks that of the HANDLE itself, which it nulls after closing;
 * pthread_t has no such value, so carry the flag. */
static int           s_mix_thread_live = 0;
#endif
static mutex_t       s_audio_mutex;

/* Output mix buffer (stereo, one block worth) */
static float s_mix_buffer[CELL_AUDIO_BLOCK_SAMPLES * 2];
static unsigned s_mix_sound_mask;   /* (st1) the ports whose block in the last mix held sound (bit p); a read of the counters' test */

/* (bx1) Late-audio counters, always on (2026-11-29; the crackle in heavy scenes on the Steam Deck, which
 * no log line showed). Cheap: a few clock reads and compares a mixed block. Every AT_SUMMARY_S seconds,
 * only when one of them moved, one line on stderr ("[cellAudio] late audio ..."); the totals at the end.
 *   host side (the POSIX mixer loop, SDL): the device's queue found empty at a pass (it plays silence
 *   until the mixer refills it); the mixer woke > AT_LATE_MS after its previous pass (it sleeps 1 ms);
 *   the device took nothing from a queue holding data for more than two device buffers (10.7 ms at 256
 *   frames): its thread missed a cycle -- on PipeWire an xrun of the game's stream, a crackle (checked
 *   against pw-top's ERR, docs/AUDIO_TIMING.md).
 *   guest side (both loops): a "gap" = 1..AT_GAP_MAX consumed blocks of digital silence between blocks
 *   of sound on a port (the title had not written them in time); the lead = the written blocks ahead of
 *   the read slot when a block is consumed (its minimum over the window). */
static int at_hold_on(void);   /* (au3) PS3_AUDIO_HOLD is on (Linux mixer; 0 elsewhere) */
static int at_hold_pad_on(void);   /* (au4) PS3_AUDIO_HOLD_PAD is on (Linux mixer; 0 elsewhere) */
static int at_stretch_on(void);    /* (st1) PS3_AUDIO_HOLD_STRETCH is on (Linux mixer; 0 elsewhere) */
#define AT_SUMMARY_S 10.0
#define AT_LATE_MS   8.0
#define AT_GAP_MAX   8u
/* (au4) a longer run of consumed silent blocks between sound, up to 2 s (a longer one is a load, a pause or silence the
 * title meant): "long gaps N (M blocks)". The counters saw only 1..AT_GAP_MAX, so a whole-ring hole (16 blocks, 85 ms,
 * PS3_AUDIO_HOLD's give-up at the floor in hd13) went uncounted. */
#define AT_LONG_MAX  375u
typedef struct {
    unsigned empty, wake_late, pull_late, gaps, gap_blocks;
    unsigned long_gaps, long_blocks;     /* (au4) AT_GAP_MAX < run <= AT_LONG_MAX */
    double   wake_max, pull_max;
    int      lead_min;
    unsigned holds, hold_floor;          /* (au3) PS3_AUDIO_HOLD: holds that ended with the block written / at the floor */
    double   hold_ms, hold_max;
    unsigned pads, resyncs;              /* (au4) PS3_AUDIO_HOLD_PAD: waits that padded the device at the floor / hit the limit */
    double   pad_ms, pad_max;            /* (au4) the silence they fed (ms), the longest one's */
    unsigned dly_n;                      /* (au4) the delay of the watched port's written blocks: a block's landing (its PUT) */
    double   dly_sum, dly_max;           /*       to its consumption + the device queue then (ms) */
    unsigned st_blocks, st_splices;      /* (st1) PS3_AUDIO_HOLD_STRETCH: blocks mixed at r > 1, the splices among them */
    double   st_rsum, st_rmax, st_add_ms;/*       r's sum and max over those blocks; the time the splices added (ms) */
    double   st_us_sum, st_us_max;       /*       the stretcher's CPU time on those blocks (us, the mixer thread) */
    unsigned st_other;                   /*       blocks mixed while another port had sound (never stretched) */
} audio_timing;
static audio_timing s_at_win, s_at_all;
static unsigned s_at_win_idx;   /* (st1) the 10 s windows closed so far (PS3_AUDIO_HOLD_STRETCH_AB's alternation) */
static int audio_stretch_ab(void);   /* (st1) the bench's A/B alternation: 0 = off, 1 / 2 = the stretch on in odd / even windows */
static unsigned     s_at_silent_run[CELL_AUDIO_PORT_MAX];   /* silent blocks since the port's last sound */
static unsigned char s_at_had_sound[CELL_AUDIO_PORT_MAX];
static void at_reset(audio_timing* a) { memset(a, 0, sizeof *a); a->lead_min = 1000; }
static int at_moved(const audio_timing* a) { return a->empty || a->wake_late || a->pull_late || a->gaps || a->long_gaps || a->holds || a->hold_floor || a->pads || a->resyncs || a->st_blocks; }
/* a block of nch-channel BE float samples with every bit zero (memcpy: no float compare, no DAZ) */
static int at_block_silent(const float* p, u32 n)
{
    for (u32 i = 0; i < n; i++) {
        u32 w;
        memcpy(&w, p + i, 4);
        if (w) return 0;
    }
    return 1;
}
static void at_print(const char* what, const audio_timing* a, double secs)
{
    char lead[48];
    if (a->lead_min < 1000) snprintf(lead, sizeof lead, ", lead min %d block(s)", a->lead_min);
    else lead[0] = 0;
    char hold[512];
    hold[0] = 0;
    if (at_hold_on()) {
        int k = snprintf(hold, sizeof hold, ", held %u (max %.1f ms, %.0f ms in all), held to the floor %u",
                         a->holds, a->hold_max, a->hold_ms, a->hold_floor);
        if (at_hold_pad_on() && k > 0 && k < (int)sizeof hold)   /* (au4) */
            k += snprintf(hold + k, sizeof hold - k, ", padded %u (%.0f ms of silence, longest %.1f ms), resynced %u",
                          a->pads, a->pad_ms, a->pad_max, a->resyncs);
        if (at_stretch_on() && k > 0 && k < (int)sizeof hold) {  /* (st1) */
            k += snprintf(hold + k, sizeof hold - k, ", stretched %u blocks (r mean %.3f / max %.3f), %u splices (+%.0f ms), "
                          "%.1f us a block (max %.1f), another port's sound %u", a->st_blocks, a->st_blocks ? a->st_rsum / a->st_blocks : 1.0,
                          a->st_blocks ? a->st_rmax : 1.0, a->st_splices, a->st_add_ms,
                          a->st_blocks ? a->st_us_sum / a->st_blocks : 0.0, a->st_us_max, a->st_other);
            if (audio_stretch_ab() && a == &s_at_win && k > 0 && k < (int)sizeof hold)
                k += snprintf(hold + k, sizeof hold - k, ", A/B window %u %s", s_at_win_idx,
                              (int)(s_at_win_idx & 1u) == (audio_stretch_ab() == 1) ? "on" : "off");
        }
        if (a->dly_n && k > 0 && k < (int)sizeof hold)
            snprintf(hold + k, sizeof hold - k, ", delay mean %.1f ms (max %.1f)", a->dly_sum / a->dly_n, a->dly_max);
    }
    fprintf(stderr, "[cellAudio] late audio %s %.0f s: queue empty %u, mixer late %u (max %.1f ms), device late %u "
            "(max %.1f ms), title gaps %u (%u block(s)), long gaps %u (%u block(s))%s%s\n", what, secs, a->empty, a->wake_late,
            a->wake_max, a->pull_late, a->pull_max, a->gaps, a->gap_blocks, a->long_gaps, a->long_blocks, lead, hold);
}
/* (au2) AU2_DIAG: a diagnostic build only (-DAU2_DIAG; never in a candidate), PS3_AUDIO_DIAG=<file> at run time.
 * Who writes the title's port ring, when, and what that writer waits for:
 *   - the ring's pages are made read-only after the mixer has consumed (and cleared) both blocks of a page; the
 *     title's first store into the page faults once: the time, the host thread, the guest thread / lr, the host PC
 *     are logged and the page is writable again (the store re-runs). So for every consumed block we know whether
 *     its page was written since it was last cleared (a silent block in a page nobody wrote = written too late; a
 *     silent block in a written page = silence the title meant), and how long before its consumption it came.
 *   - the writer threads (the first 4 host threads that write the ring) get their PPU syscalls and HLE imports
 *     timed (ppu_loader.cpp lv2_syscall, ppu_hle.cpp ps3_hle_call) and their /proc schedstat sampled at every
 *     consumed block (run time, run-queue wait).
 * The events go to <file> (40-byte records, au2/diag.py reads them) from the mixer thread; a line on stderr each 10 s.
 * Linux only. The mix is untouched; only timing changes (a fault per written page, ~94/s). */
#if defined(AU2_DIAG) && defined(__linux__)
#include <sys/mman.h>
#include <signal.h>
#include <stdatomic.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <dlfcn.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <pthread.h>
#define AU2_EV_BITS 18
#define AU2_EV_N (1u << AU2_EV_BITS)
typedef struct { _Atomic uint32_t seq; uint32_t kind; uint32_t tid; uint32_t aux; uint64_t t, a, b; } au2_ev;
enum { AU2_CONSUME = 1, AU2_WRITE = 2, AU2_CALL = 3, AU2_SCHED = 4, AU2_MARK = 5 };
static void au2_sched(void);
static void* au2_writer(void*);
static au2_ev* s_au2_ev;
static _Atomic uint32_t s_au2_head;            /* next slot to fill */
static uint32_t s_au2_tail;                    /* mixer: next slot to write out */
static FILE* s_au2_f;
static int s_au2_on = -1;
#define AU2_PORTS 2
#define AU2_PAGES 32                           /* 8-ch x 32 blocks = 256 KB = 64 pages: only 2-ch rings <= 32 pages are watched */
static uintptr_t s_au2_lo[AU2_PORTS], s_au2_hi[AU2_PORTS];
static _Atomic int s_au2_prot[AU2_PORTS][AU2_PAGES];   /* 1 = read-only now (nobody wrote it since the mixer cleared it) */
static _Atomic uint64_t s_au2_wt[AU2_PORTS][AU2_PAGES]; /* the first write's time since the clear (ns), 0 = none */
static _Atomic int s_au2_watch[8];             /* host tids: 0-3 the writers of port 0, 4-7 PS3_AUDIO_DIAG_GTIDS threads */
static _Atomic int s_au2_gen;
static struct sigaction s_au2_prev_segv, s_au2_prev_bus;
static unsigned long long s_au2_writes, s_au2_lost, s_au2_late_blocks, s_au2_meant_blocks, s_au2_late_gaps, s_au2_meant_gaps;
static unsigned s_au2_gap_late[CELL_AUDIO_PORT_MAX], s_au2_gap_meant[CELL_AUDIO_PORT_MAX];
static uint64_t au2_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
static int au2_on(void)
{
    if (s_au2_on < 0) {
        const char* e = getenv("PS3_AUDIO_DIAG");
        s_au2_on = 0;
        if (e && *e) {
            s_au2_ev = (au2_ev*)calloc(AU2_EV_N, sizeof(au2_ev));
            s_au2_f = fopen(e, "wb");
            if (s_au2_ev && s_au2_f) s_au2_on = 1;
            fprintf(stderr, "[au2] PS3_AUDIO_DIAG=%s: %s\n", e, s_au2_on ? "on (the ring's write watch, the writers' calls)" : "COULD NOT OPEN");
            if (s_au2_on == 1) { pthread_t th; if (pthread_create(&th, NULL, au2_writer, NULL) == 0) pthread_detach(th); }
        }
    }
    return s_au2_on;
}
static void au2_push(uint32_t kind, uint32_t tid, uint32_t aux, uint64_t t, uint64_t a, uint64_t b)
{
    if (s_au2_on != 1) return;
    const uint32_t i = atomic_fetch_add_explicit(&s_au2_head, 1, memory_order_relaxed);
    au2_ev* e = &s_au2_ev[i & (AU2_EV_N - 1)];
    e->kind = kind; e->tid = tid; e->aux = aux; e->t = t; e->a = a; e->b = b;
    atomic_store_explicit(&e->seq, i + 1, memory_order_release);
}
/* the guest thread / lr of the calling host thread (ppu_loader.cpp; 0 when it runs no PPU code) */
extern void au2_guest_ctx(uint32_t* gtid, uint32_t* lr);
static void au2_fault(int sig, siginfo_t* si, void* uctx)
{
    const uintptr_t a = (uintptr_t)si->si_addr;
    for (int p = 0; p < AU2_PORTS; p++) {
        if (a < s_au2_lo[p] || a >= s_au2_hi[p]) continue;
        const unsigned pg = (unsigned)((a - s_au2_lo[p]) >> 12);
        const int was = atomic_exchange(&s_au2_prot[p][pg], 0);
        mprotect((void*)(s_au2_lo[p] + ((uintptr_t)pg << 12)), 4096, PROT_READ | PROT_WRITE);
        if (was) {
            const uint64_t t = au2_ns();
            uint64_t z = 0;
            atomic_compare_exchange_strong(&s_au2_wt[p][pg], &z, t);
            const int tid = (int)syscall(SYS_gettid);
            uint32_t gtid = 0, lr = 0;
            au2_guest_ctx(&gtid, &lr);
            const ucontext_t* uc = (const ucontext_t*)uctx;
            const uint64_t pc = uc ? (uint64_t)uc->uc_mcontext.gregs[REG_RIP] : 0;
            const unsigned blk = (unsigned)((a - s_au2_lo[p]) >> 11);
            au2_push(AU2_WRITE, (uint32_t)tid, (uint32_t)((p << 16) | blk), t, ((uint64_t)gtid << 32) | lr, pc);
            int k = p == 0 ? 0 : 4;               /* the writers of port 0 (the title's mix) only */
            for (; k < 4; k++) {
                int v = atomic_load(&s_au2_watch[k]);
                if (v == tid) break;
                if (v == 0) {
                    int zero = 0;
                    if (atomic_compare_exchange_strong(&s_au2_watch[k], &zero, tid)) { atomic_fetch_add(&s_au2_gen, 1); break; }
                    if (atomic_load(&s_au2_watch[k]) == tid) break;
                }
            }
        }
        return;
    }
    const struct sigaction* prev = sig == SIGBUS ? &s_au2_prev_bus : &s_au2_prev_segv;
    if ((prev->sa_flags & SA_SIGINFO) && prev->sa_sigaction) { prev->sa_sigaction(sig, si, uctx); return; }
    if (prev->sa_handler && prev->sa_handler != SIG_DFL && prev->sa_handler != SIG_IGN) { prev->sa_handler(sig); return; }
    signal(sig, SIG_DFL);
}
/* PortStart: watch this port's ring (2-ch, <= 32 pages), every page read-only (nobody has written it yet) */
static void au2_arm(int p, float* buffer, u32 bytes)
{
    if (!au2_on() || p >= AU2_PORTS || !buffer) return;
    const u32 pages = (bytes + 4095u) >> 12;
    if (pages > AU2_PAGES || ((uintptr_t)buffer & 4095u)) { fprintf(stderr, "[au2] port %d: ring not watched (%u bytes)\n", p, bytes); return; }
    static int handler;
    if (!handler) {
        handler = 1;
        struct sigaction sa; memset(&sa, 0, sizeof sa);
        sa.sa_sigaction = au2_fault; sa.sa_flags = SA_SIGINFO | SA_ONSTACK; sigemptyset(&sa.sa_mask);
        sigaction(SIGSEGV, &sa, &s_au2_prev_segv);
        sigaction(SIGBUS, &sa, &s_au2_prev_bus);
    }
    s_au2_lo[p] = (uintptr_t)buffer; s_au2_hi[p] = (uintptr_t)buffer + ((uintptr_t)pages << 12);
    for (u32 g = 0; g < pages; g++) { atomic_store(&s_au2_wt[p][g], 0); atomic_store(&s_au2_prot[p][g], 1); }
    mprotect(buffer, (size_t)pages << 12, PROT_READ);
    fprintf(stderr, "[au2] port %d: ring %u bytes (%u pages) at %p watched\n", p, bytes, pages, (void*)buffer);
}
static void au2_disarm(int p)
{
    if (s_au2_on != 1 || p >= AU2_PORTS || !s_au2_lo[p]) return;
    mprotect((void*)s_au2_lo[p], s_au2_hi[p] - s_au2_lo[p], PROT_READ | PROT_WRITE);
    for (int g = 0; g < AU2_PAGES; g++) atomic_store(&s_au2_prot[p][g], 0);
    s_au2_lo[p] = s_au2_hi[p] = 0;
}
/* the mixer, before it clears the consumed block blk (and before the counters see it): the CONSUME event (silent?
 * its page written since the mixer last cleared it? when? the lead, the device queue). A page still read-only (the
 * title wrote neither block) is opened for our own clear and closed again after it (au2_cleared), so the page's other
 * block is still watched. Returns 1 when it opened the page. */
static int au2_consume(int p, u32 blk, u64 ridx, const float* src, u32 n, u32 nblock, u32 queued)
{
    if (s_au2_on != 1 || p >= AU2_PORTS || !s_au2_lo[p]) return 0;
    const unsigned pg = blk >> 1;
    const uint64_t t = au2_ns();
    const int prot = atomic_load(&s_au2_prot[p][pg]);
    const uint64_t wt = atomic_load(&s_au2_wt[p][pg]);
    const int silent = at_block_silent(src, n);
    int lead = 0;
    const float* base = src - (size_t)blk * n;
    if (!silent)
        for (u32 k = 1; k < nblock; k++) { if (at_block_silent(base + (size_t)((blk + k) % nblock) * n, n)) break; lead++; }
    if (prot) {                                   /* nobody wrote the page: open it for our own clear */
        atomic_store(&s_au2_prot[p][pg], 0);
        mprotect((void*)(s_au2_lo[p] + ((uintptr_t)pg << 12)), 4096, PROT_READ | PROT_WRITE);
    }
    uint32_t age_us = 0xFFFFFFFFu;
    if (wt && t > wt) { const uint64_t d = (t - wt) / 1000u; age_us = d > 0xFFFFFFFEull ? 0xFFFFFFFEu : (uint32_t)d; }
    const uint64_t b = (uint64_t)(silent ? 1 : 0) | ((uint64_t)(prot ? 1 : 0) << 1) | ((uint64_t)(lead & 0xFF) << 8)
                     | ((uint64_t)((queued / 256u) & 0xFF) << 16) | ((uint64_t)blk << 24) | ((uint64_t)age_us << 32);
    au2_push(AU2_CONSUME, 0, (uint32_t)p, t, ridx, b);
    /* the gap classes (the same gap as the counters: 1..AT_GAP_MAX silent blocks between sound) */
    if (silent) { if (prot) { s_au2_late_blocks++; s_au2_gap_late[p]++; } else { s_au2_meant_blocks++; s_au2_gap_meant[p]++; } }
    else {
        const unsigned run = s_au2_gap_late[p] + s_au2_gap_meant[p];
        if (s_at_had_sound[p] && run && run <= AT_GAP_MAX) { if (s_au2_gap_late[p]) s_au2_late_gaps++; else s_au2_meant_gaps++; }
        s_au2_gap_late[p] = s_au2_gap_meant[p] = 0;
    }
    return prot;
}
/* the mixer, after the clear: both blocks of the page consumed (or the page was still unwritten) -> read-only until
 * the title writes it again */
static void au2_cleared(int p, u32 blk, int reopen)
{
    if (s_au2_on != 1 || p >= AU2_PORTS || !s_au2_lo[p] || !((blk & 1) || reopen)) return;
    const unsigned pg = blk >> 1;
    atomic_store(&s_au2_wt[p][pg], 0);
    atomic_store(&s_au2_prot[p][pg], 1);
    mprotect((void*)(s_au2_lo[p] + ((uintptr_t)pg << 12)), 4096, PROT_READ);
}
/* the writer threads' calls (ppu_loader.cpp / ppu_hle.cpp under AU2_DIAG) */
static __thread int t_au2_gen = -1, t_au2_w;
static int s_au2_gtids[8], s_au2_ngt = -1;
int au2_diag_watched_g(uint32_t gtid)
{
    if (s_au2_on != 1) return 0;
    if (s_au2_ngt < 0) {
        int n = 0;
        const char* e = getenv("PS3_AUDIO_DIAG_GTIDS");   /* e.g. "21" (AK::EventManager) */
        for (const char* q = e; q && *q && n < 8;) { char* qe; long v = strtol(q, &qe, 10); if (qe == q) break; s_au2_gtids[n++] = (int)v; q = *qe ? qe + 1 : qe; }
        s_au2_ngt = n;
    }
    for (int k = 0; k < s_au2_ngt; k++) if ((uint32_t)s_au2_gtids[k] == gtid) return 1;
    return 0;
}
int au2_diag_watched(void)
{
    if (s_au2_on != 1) return 0;
    const int g = atomic_load_explicit(&s_au2_gen, memory_order_relaxed);
    if (g != t_au2_gen) {
        const int me = (int)syscall(SYS_gettid);
        t_au2_w = 0;
        for (int k = 0; k < 4; k++) if (atomic_load(&s_au2_watch[k]) == me) t_au2_w = 1;
        t_au2_gen = g;
    }
    return t_au2_w;
}
uint64_t au2_diag_now(void) { return au2_ns(); }
/* kind 0 = lv2 syscall (id = its number), 1 = HLE import (id = its NID) */
void au2_diag_call(uint32_t kind, uint32_t id, uint64_t t0, uint32_t lr, uint32_t a3, uint32_t gtid)
{
    const uint64_t t1 = au2_ns();
    static __thread int tid;
    if (!tid) {
        tid = (int)syscall(SYS_gettid);
        int k = 0;
        for (; k < 8; k++) if (atomic_load(&s_au2_watch[k]) == tid) break;
        for (k = k < 8 ? 8 : 4; k < 8; k++) { int z = 0; if (atomic_compare_exchange_strong(&s_au2_watch[k], &z, tid)) break; }
    }
    au2_push(AU2_CALL, (uint32_t)tid, (kind << 24) | (gtid & 0xFFFFFF), t1, ((uint64_t)id << 32) | (uint32_t)((t1 - t0) / 1000u), ((uint64_t)lr << 32) | a3);
}
/* the mixer: the writers' schedstat at every consumed block */
static void au2_sched(void)
{
    if (s_au2_on != 1) return;
    for (int k = 0; k < 8; k++) {
        const int tid = atomic_load(&s_au2_watch[k]);
        if (!tid) continue;
        char p[64], buf[96];
        snprintf(p, sizeof p, "/proc/self/task/%d/schedstat", tid);
        FILE* f = fopen(p, "r");
        if (!f) continue;
        unsigned long long run = 0, wait = 0, sl = 0;
        if (fgets(buf, sizeof buf, f) && sscanf(buf, "%llu %llu %llu", &run, &wait, &sl) == 3)
            au2_push(AU2_SCHED, (uint32_t)tid, (uint32_t)sl, au2_ns(), run, wait);
        fclose(f);
    }
}
extern uint32_t ppu_prof_resolve_host(void* ra);
/* the mixer, every pass: the events out to the file; the writers' PCs named once; a line each 10 s */
static void au2_flush(void)
{
    if (s_au2_on != 1) return;
    static uint64_t pcs[64]; static int npc;
    static uint64_t t_line;
    const uint32_t head = atomic_load_explicit(&s_au2_head, memory_order_acquire);
    while (s_au2_tail != head) {
        au2_ev* e = &s_au2_ev[s_au2_tail & (AU2_EV_N - 1)];
        const uint32_t sq = atomic_load_explicit(&e->seq, memory_order_acquire);
        if (sq != s_au2_tail + 1) {
            if ((int32_t)(sq - (s_au2_tail + 1)) > 0) { s_au2_lost++; s_au2_tail++; continue; }   /* lapped */
            break;                                                                               /* not filled yet */
        }
        struct { uint32_t kind, tid, aux, pad; uint64_t t, a, b; } r = { e->kind, e->tid, e->aux, 0, e->t, e->a, e->b };
        fwrite(&r, sizeof r, 1, s_au2_f);
        if (e->kind == AU2_WRITE) {
            s_au2_writes++;
            int k = 0;
            while (k < npc && pcs[k] != e->b) k++;
            if (k == npc && npc < 64) {
                pcs[npc++] = e->b;
                Dl_info di; memset(&di, 0, sizeof di);
                dladdr((void*)(uintptr_t)e->b, &di);
                fprintf(stderr, "[au2] ring writer #%d: host thread %u, guest thread %u lr 0x%08X, pc %p = guest func 0x%08X (%s%s%s)\n",
                        npc, e->tid, (unsigned)(e->a >> 32), (unsigned)e->a, (void*)(uintptr_t)e->b,
                        ppu_prof_resolve_host((void*)(uintptr_t)e->b), di.dli_fname ? di.dli_fname : "?",
                        di.dli_sname ? " " : "", di.dli_sname ? di.dli_sname : "");
            }
        }
        s_au2_tail++;
    }
    const uint64_t t = au2_ns();
    if (!t_line) t_line = t;
    if (t - t_line >= 10000000000ull) {
        t_line = t;
        fflush(s_au2_f);
        fprintf(stderr, "[au2] ring writes %llu; consumed silent blocks: not written in time %llu, written silent %llu; "
                "gaps: late %llu, meant %llu; events lost %llu\n", s_au2_writes, s_au2_late_blocks, s_au2_meant_blocks,
                s_au2_late_gaps, s_au2_meant_gaps, s_au2_lost);
    }
}
/* (au2) the diag's own thread: every 1 ms the writers' schedstat, the events out to the file (off the mixer, whose
 * own timing is what is measured); niced +5 so it never competes with the game */
#include "../../include/ps3emu/ps3_ftrace.h"
static void* au2_writer(void* arg)
{
    (void)arg;
    prctl(PR_SET_NAME, "au2-diag", 0, 0, 0);
    setpriority(PRIO_PROCESS, 0, 5);
    int said = 0;
    for (;;) {
        usleep(1000);
        au2_sched();
        au2_flush();
        if (!said && __atomic_load_n(&g_ps3_ft.on, __ATOMIC_RELAXED) == 2) {
            said = 1;
            fprintf(stderr, "[au2] ftrace base %llu ns (CLOCK_MONOTONIC; the ftrace times are us after it)\n",
                    (unsigned long long)g_ps3_ft.base);
        }
    }
    return NULL;
}
#else
#define au2_on() 0
#define au2_arm(p, b, n) ((void)0)
#define au2_disarm(p) ((void)0)
#define au2_consume(p, blk, ridx, src, n, nb, q) 0
#define au2_cleared(p, blk, r) ((void)0)
#define au2_sched() ((void)0)
#define au2_flush() ((void)0)
#endif

static void at_add(audio_timing* t, const audio_timing* w)
{
    t->empty += w->empty; t->wake_late += w->wake_late; t->pull_late += w->pull_late;
    t->gaps += w->gaps; t->gap_blocks += w->gap_blocks;
    t->long_gaps += w->long_gaps; t->long_blocks += w->long_blocks;
    if (w->wake_max > t->wake_max) t->wake_max = w->wake_max;
    if (w->pull_max > t->pull_max) t->pull_max = w->pull_max;
    if (w->lead_min < t->lead_min) t->lead_min = w->lead_min;
    t->holds += w->holds; t->hold_floor += w->hold_floor; t->hold_ms += w->hold_ms;
    if (w->hold_max > t->hold_max) t->hold_max = w->hold_max;
    t->pads += w->pads; t->resyncs += w->resyncs; t->pad_ms += w->pad_ms;   /* (au4) */
    if (w->pad_max > t->pad_max) t->pad_max = w->pad_max;
    t->dly_n += w->dly_n; t->dly_sum += w->dly_sum;
    if (w->dly_max > t->dly_max) t->dly_max = w->dly_max;
    t->st_blocks += w->st_blocks; t->st_splices += w->st_splices; t->st_rsum += w->st_rsum;   /* (st1) */
    t->st_add_ms += w->st_add_ms; t->st_us_sum += w->st_us_sum; t->st_other += w->st_other;
    if (w->st_rmax > t->st_rmax) t->st_rmax = w->st_rmax;
    if (w->st_us_max > t->st_us_max) t->st_us_max = w->st_us_max;
}
/* the totals at the process's exit too (a game closed by its window never stops the mixer) */
static double s_at_t_start = -1.0, s_at_t_last;
static void at_exit_print(void)
{
    audio_timing t = s_at_all;
    at_add(&t, &s_at_win);
    if (s_at_t_start >= 0.0) at_print("in all (at exit)", &t, s_at_t_last - s_at_t_start);
}
/* the window's line (when anything moved) and the totals; mixer thread only */
static void at_tick(double now_s, int final)
{
    static double t_win = -1.0, t_start = -1.0;
    if (t_win < 0) {
        t_win = t_start = s_at_t_start = now_s; at_reset(&s_at_win); at_reset(&s_at_all);
        atexit(at_exit_print);
        return;
    }
    s_at_t_last = now_s;
    if (!final && now_s - t_win < AT_SUMMARY_S) return;
    if (at_moved(&s_at_win)) at_print("in the last", &s_at_win, now_s - t_win);
    s_at_win_idx++;                                  /* (st1) */
    at_add(&s_at_all, &s_at_win);
    at_reset(&s_at_win);
    t_win = now_s;
    if (final) at_print("in all", &s_at_all, now_s - t_start);
}

/* ---------------------------------------------------------------------------
 * Host audio output backend
 * -----------------------------------------------------------------------*/

/* PS3_AUDIO_VOLUME=0..100: the host's master volume in percent (100 = the
 * title's own mix, unchanged). Applied to the final mix just before the
 * device, on a squared curve so the slider sounds even (50 is about -12 dB,
 * 25 about -24 dB); 0 is silence. Like PS3_AUDIO_MUTE it only touches what the
 * host plays, never what the title sees. */
static float audio_volume_gain(const char* e)
{
    if (!e || !*e) return 1.0f;
    char* end = NULL;
    double v = strtod(e, &end);
    if (end == e || v != v) return 1.0f;
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    return (float)((v / 100.0) * (v / 100.0));
}

/* The gain in use, file scope so the in-game menu (ps3_overlay.mm) can set
 * the volume live: < 0 until PS3_AUDIO_VOLUME is first read. */
static volatile float s_host_gain = -1.0f;
static volatile int   s_host_volume = -1;   /* percent, as the menu shows it */
/* PS3_TOGGLE_FILE can change PS3_AUDIO_VOLUME while the game runs: the
 * watcher only marks it, and the next mixed block re-reads the text. The
 * in-game menu's slider sets the gain directly; whichever moved last wins. */
static volatile int   s_host_volume_dirty;
static void audio_volume_changed(int id, int v) { (void)id; (void)v; s_host_volume_dirty = 1; }
static float cellAudio_host_gain(void)
{
    float gain = s_host_gain;
    if (__builtin_expect(s_host_volume_dirty, 0) && gain >= 0) {
        s_host_volume_dirty = 0;
        char buf[PS3_TOGGLE_STR];
        const char* e = ps3_toggle_str(PS3T_AUDIO_VOLUME, buf, sizeof buf);
        gain = audio_volume_gain(e);
        s_host_volume = (int)(sqrt((double)gain) * 100.0 + 0.5);
        s_host_gain = gain;
        printf("[cellAudio] volume %d%% (gain %.3f)\n", s_host_volume, gain);
    }
    if (gain < 0) {
        ps3_toggle_watch(PS3T_AUDIO_VOLUME, audio_volume_changed);
        s_host_volume_dirty = 0;
        char buf[PS3_TOGGLE_STR];
        const char* e = ps3_toggle_str(PS3T_AUDIO_VOLUME, buf, sizeof buf);
        gain = audio_volume_gain(e);
        if (gain != 1.0f) printf("[cellAudio] PS3_AUDIO_VOLUME=%s: gain %.3f\n", e, gain);
        if (s_host_volume < 0) s_host_volume = (int)(sqrt((double)gain) * 100.0 + 0.5);
        s_host_gain = gain;
    }
    return gain;
}
int cellAudio_host_volume(void) { cellAudio_host_gain(); return s_host_volume; }
void cellAudio_host_set_volume(int pct)
{
    char v[16];
    pct = pct < 0 ? 0 : pct > 100 ? 100 : pct;
    snprintf(v, sizeof v, "%d", pct);
    s_host_volume = pct;
    s_host_gain = audio_volume_gain(v);
}

#if AUDIO_BACKEND_SDL

/* SDL3: one audio stream bound to the output device (SDL_OpenAudioDeviceStream); the mixer puts its
 * blocks into the stream, which plays them (SDL2's SDL_QueueAudio queue, the same way). */
static SDL_AudioStream* s_sdl_stream = NULL;

/* Case-insensitive strstr (ASCII), for audio_match_device. */
static const char* audio_find_nocase(const char* hay, const char* needle)
{
    for (; *hay; hay++) {
        size_t k = 0;
        while (needle[k] && hay[k] &&
               tolower((unsigned char)hay[k]) == tolower((unsigned char)needle[k])) k++;
        if (!needle[k]) return hay;
    }
    return NULL;
}

/* PS3_AUDIO_DEVICE=<name>: which output device the host plays to. The name
 * is matched exactly first, then ignoring case, then as a part of a device's
 * name ("AirPods" finds "Erik's AirPods Pro"); unset or no match = the
 * system default output (which SDL follows when it changes). SDL backend
 * only; WASAPI keeps the default endpoint. Returns the index of the device
 * in names[], or -1. */
static int audio_match_device(const char* want, const char* const* names, int n)
{
    if (!want || !*want) return -1;
    for (int i = 0; i < n; i++) if (names[i] && !strcmp(names[i], want)) return i;
    for (int i = 0; i < n; i++)
        if (names[i] && strlen(names[i]) == strlen(want) && audio_find_nocase(names[i], want) == names[i])
            return i;
    for (int i = 0; i < n; i++) if (names[i] && audio_find_nocase(names[i], want)) return i;
    return -1;
}

/* The SDL output device PS3_AUDIO_DEVICE names (its name copied to name_out), or
 * SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK for the default. */
static SDL_AudioDeviceID audio_sdl_pick_device(char* name_out, size_t name_cap)
{
    const char* want = getenv("PS3_AUDIO_DEVICE");
    if (!want || !*want) return SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    int n = 0;
    SDL_AudioDeviceID* ids = SDL_GetAudioPlaybackDevices(&n);
    const char* names[32];
    if (!ids || n < 0) n = 0;
    if (n > 32) n = 32;
    for (int i = 0; i < n; i++) names[i] = SDL_GetAudioDeviceName(ids[i]);
    const int k = audio_match_device(want, names, n);
    SDL_AudioDeviceID id = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    if (k < 0) {
        printf("[cellAudio] PS3_AUDIO_DEVICE=%s: no such output, using the default. Outputs:\n", want);
        for (int i = 0; i < n; i++) printf("[cellAudio]   %s\n", names[i] ? names[i] : "?");
    } else {
        snprintf(name_out, name_cap, "%s", names[k]);
        id = ids[k];
    }
    SDL_free(ids);
    return id;
}

/* (bx1) PS3_AUDIO_FRAMES=<256..4096>: the device buffer SDL asks the system for (PipeWire: the game's node
 * latency, so the graph's quantum while the game plays). Unset / 256 = one block, 5.3 ms, as before. A bigger one
 * gives the device thread more time a quantum (fewer wakeups, more slack) for that much more latency; the mixer
 * then keeps two device buffers queued (at least the 4 blocks it always kept). A test switch (docs/AUDIO_TIMING.md). */
static u32 audio_device_frames(void)
{
    static u32 f;
    if (!f) {
        const char* e = getenv("PS3_AUDIO_FRAMES");
        const long v = (e && *e) ? atol(e) : 256;
        f = (v >= 256 && v <= 4096) ? (u32)(v & ~255L) : 256u;
    }
    return f;
}
static u32 audio_queue_target(void)   /* samples the mixer keeps queued */
{
    const u32 two = 2u * audio_device_frames();
    return two > CELL_AUDIO_BLOCK_SAMPLES * 4 ? two : CELL_AUDIO_BLOCK_SAMPLES * 4;
}

static int audio_backend_init_sdl(void)
{
    /* One device period = one mixer block (SDL2's want.samples); SDL_AUDIO_DEVICE_SAMPLE_FRAMES in the
     * environment wins (SDL_SetHint does not override it). (mg64) (bx1) PS3_AUDIO_FRAMES sets it (256 = one block). */
    { char frames[16];
      snprintf(frames, sizeof frames, "%d", (int)audio_device_frames());
      SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, frames); }
    if (SDL_WasInit(SDL_INIT_AUDIO) == 0) {
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            printf("[cellAudio] SDL audio init failed: %s\n", SDL_GetError());
            return -1;
        }
    }
    printf("[cellAudio] audio driver: %s\n", SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "?");

    SDL_AudioSpec spec;
    memset(&spec, 0, sizeof(spec));
    spec.freq     = CELL_AUDIO_SAMPLE_RATE;
    spec.format   = SDL_AUDIO_F32;
    spec.channels = 2;

    char picked[256] = { 0 };
    SDL_AudioDeviceID dev = audio_sdl_pick_device(picked, sizeof picked);
    s_sdl_stream = SDL_OpenAudioDeviceStream(dev, &spec, NULL, NULL);
    if (!s_sdl_stream && dev != SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK) {
        printf("[cellAudio] cannot open \"%s\" (%s), using the default output\n", picked, SDL_GetError());
        picked[0] = 0;
        s_sdl_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    }
    if (!s_sdl_stream) {
        printf("[cellAudio] SDL_OpenAudioDeviceStream failed: %s\n", SDL_GetError());
        return -1;
    }
    printf("[cellAudio] output: %s\n", picked[0] ? picked : "system default");
    {   /* (bx1) which SDL / driver plays it (for the late-audio lines); (mg64) SDL3: the device's own buffer size */
        const int lv = SDL_GetVersion();
        const char* drv = SDL_GetCurrentAudioDriver();
        SDL_AudioSpec ds; int frames = 0;
        memset(&ds, 0, sizeof ds);
        const SDL_AudioDeviceID did = SDL_GetAudioStreamDevice(s_sdl_stream);
        if (!did || !SDL_GetAudioDeviceFormat(did, &ds, &frames)) frames = 0;
        fprintf(stderr, "[cellAudio] SDL %d.%d.%d, audio driver %s, %d Hz, %d frames a device buffer (asked %u)\n",
                SDL_VERSIONNUM_MAJOR(lv), SDL_VERSIONNUM_MINOR(lv), SDL_VERSIONNUM_MICRO(lv), drv ? drv : "?", ds.freq, frames,
                (unsigned)audio_device_frames());
    }

    SDL_ResumeAudioStreamDevice(s_sdl_stream); /* Start playback (a device stream opens paused) */
    return 0;
}

static int audio_backend_init(void)
{
#ifdef __linux__
    const int locked = audio_sdl_lock();   /* (GitHub #122) not while the pad thread / the pump are in SDL */
    const int r = audio_backend_init_sdl();
    if (locked) cellPad_host_sdl_unlock();
    return r;
#else
    return audio_backend_init_sdl();
#endif
}

static void audio_backend_shutdown(void)
{
    if (s_sdl_stream) {
        SDL_DestroyAudioStream(s_sdl_stream);   /* closes the device it opened */
        s_sdl_stream = NULL;
    }
}

static void audio_backend_submit(const float* stereo_samples, u32 num_samples)
{
    if (s_sdl_stream) {
        SDL_PutAudioStreamData(s_sdl_stream, stereo_samples,
                               (int)(num_samples * 2 * sizeof(float)));
    }
}

/* The stream queues without bound: keep about four blocks ahead of the device. */
static int audio_backend_room(void)
{
    if (!s_sdl_stream) return -1;
    const int q = SDL_GetAudioStreamQueued(s_sdl_stream);
    return (q < 0 ? 0 : q) / (int)(2 * sizeof(float)) <
           CELL_AUDIO_BLOCK_SAMPLES * 4 ? CELL_AUDIO_BLOCK_SAMPLES : 0;
}

static void audio_backend_wait(void) { SDL_Delay(1); }

static u32 audio_backend_queued_samples(void)
{
    if (s_sdl_stream) {
        const int q = SDL_GetAudioStreamQueued(s_sdl_stream);
        return q > 0 ? (u32)q / (2 * sizeof(float)) : 0;
    }
    return 0;
}

#endif /* AUDIO_BACKEND_SDL */

#if AUDIO_BACKEND_WASAPI

static IAudioClient*        s_wasapi_client = NULL;
static IAudioRenderClient*  s_wasapi_render = NULL;
static HANDLE               s_wasapi_event  = NULL;
static UINT32               s_wasapi_buf_frames = 0;

#ifndef AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
#define AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM 0x80000000
#endif
#ifndef AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY
#define AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY 0x08000000
#endif

/* Reopen attempts after the third one log nothing (a PC with no output device
 * would otherwise print a few lines every 30 s for the whole session). */
static int s_wasapi_quiet = 0;
#define WLOG(...) do { if (!s_wasapi_quiet) printf(__VA_ARGS__); } while (0)

static void audio_backend_shutdown(void);

/* ---- Follow the Windows default output -----------------------------------
 * A shared-mode stream is opened on one endpoint, and choosing another
 * default output in Windows does not invalidate it: the game kept playing to
 * the old device until it was restarted. An IMMNotificationClient registered
 * on the device enumerator hears the change (OnDefaultDeviceChanged, render
 * flow, console role -- the role audio_backend_init opens) and only raises a
 * flag plus the new device's id; the mixing thread sees the flag in
 * audio_backend_room and reopens on the new default (wasapi_reopen) when it
 * is not the device already open. The callback runs on a Windows thread and
 * must not block or call back into the enumerator, so it does nothing else.
 * PS3_AUDIO_FOLLOW_DEFAULT=0 = keep the device opened at start, as before. */
static IMMDeviceEnumerator* s_wasapi_notify_enum = NULL;  /* holds the registration */
static volatile LONG        s_wasapi_default_changed = 0;
static CRITICAL_SECTION     s_wasapi_id_lock;
static int                  s_wasapi_id_lock_init = 0;
static WCHAR                s_wasapi_dev_id[512];      /* endpoint now open ("" = none) */
static WCHAR                s_wasapi_pending_id[512];  /* newest default reported */

static void wasapi_copy_id(WCHAR* dst, LPCWSTR src)
{
    if (!src) { dst[0] = 0; return; }
    size_t i = 0;
    for (; src[i] && i < 511; i++) dst[i] = src[i];
    dst[i] = 0;
}

static HRESULT STDMETHODCALLTYPE wnc_QueryInterface(IMMNotificationClient* self, REFIID riid, void** out)
{
    if (!out) return E_POINTER;
    if (!memcmp(riid, &ps3r_IID_IUnknown, sizeof(GUID)) ||
        !memcmp(riid, &ps3r_IID_IMMNotificationClient, sizeof(GUID))) {
        *out = self;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
/* One static object for the whole run: the count is not needed. */
static ULONG STDMETHODCALLTYPE wnc_AddRef(IMMNotificationClient* self)  { (void)self; return 1; }
static ULONG STDMETHODCALLTYPE wnc_Release(IMMNotificationClient* self) { (void)self; return 1; }
static HRESULT STDMETHODCALLTYPE wnc_OnDeviceStateChanged(IMMNotificationClient* self, LPCWSTR id, DWORD st)
{ (void)self; (void)id; (void)st; return S_OK; }
static HRESULT STDMETHODCALLTYPE wnc_OnDeviceAdded(IMMNotificationClient* self, LPCWSTR id)
{ (void)self; (void)id; return S_OK; }
static HRESULT STDMETHODCALLTYPE wnc_OnDeviceRemoved(IMMNotificationClient* self, LPCWSTR id)
{ (void)self; (void)id; return S_OK; }
static HRESULT STDMETHODCALLTYPE wnc_OnDefaultDeviceChanged(IMMNotificationClient* self, EDataFlow flow,
                                                            ERole role, LPCWSTR id)
{
    (void)self;
    if (flow != eRender || role != eConsole) return S_OK;
    EnterCriticalSection(&s_wasapi_id_lock);
    wasapi_copy_id(s_wasapi_pending_id, id);
    LeaveCriticalSection(&s_wasapi_id_lock);
    InterlockedExchange(&s_wasapi_default_changed, 1);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE wnc_OnPropertyValueChanged(IMMNotificationClient* self, LPCWSTR id,
                                                            const PROPERTYKEY key)
{ (void)self; (void)id; (void)key; return S_OK; }

static IMMNotificationClientVtbl s_wnc_vtbl = {
    wnc_QueryInterface, wnc_AddRef, wnc_Release,
    wnc_OnDeviceStateChanged, wnc_OnDeviceAdded, wnc_OnDeviceRemoved,
    wnc_OnDefaultDeviceChanged, wnc_OnPropertyValueChanged
};
static IMMNotificationClient s_wnc = { &s_wnc_vtbl };

/* Register once, on the enumerator the first open made (kept until Quit). */
static void wasapi_notify_start(IMMDeviceEnumerator* enumerator)
{
    if (s_wasapi_notify_enum) return;
    { const char* e = getenv("PS3_AUDIO_FOLLOW_DEFAULT"); if (e && e[0] == '0') return; }
    if (!s_wasapi_id_lock_init) { InitializeCriticalSection(&s_wasapi_id_lock); s_wasapi_id_lock_init = 1; }
    const HRESULT hr = enumerator->lpVtbl->RegisterEndpointNotificationCallback(enumerator, &s_wnc);
    if (FAILED(hr)) {
        fprintf(stderr, "[cellAudio] default-output notifications unavailable (0x%08lX)\n", (unsigned long)hr);
        return;
    }
    enumerator->lpVtbl->AddRef(enumerator);
    s_wasapi_notify_enum = enumerator;
}

static void wasapi_notify_stop(void)
{
    if (!s_wasapi_notify_enum) return;
    s_wasapi_notify_enum->lpVtbl->UnregisterEndpointNotificationCallback(s_wasapi_notify_enum, &s_wnc);
    s_wasapi_notify_enum->lpVtbl->Release(s_wasapi_notify_enum);
    s_wasapi_notify_enum = NULL;
    InterlockedExchange(&s_wasapi_default_changed, 0);
}

/* Open the default output in shared mode for 48 kHz stereo float.
 * Shared mode only takes the device's own mix format unless Windows converts
 * it: without AUTOCONVERTPCM a 44.1 kHz, 5.1 or 7.1 device (HDMI outputs often
 * are) fails Initialize with AUDCLNT_E_UNSUPPORTED_FORMAT and the game was
 * silent for the whole session (GitHub issue #1). With it (plus Windows'
 * default-quality resampler) any device plays. PS3_AUDIO_AUTOCONVERT=0 = only
 * the old flags. The flags are tried from best to plainest, each on a freshly
 * activated client (a client whose Initialize failed is not reused). */
static int audio_backend_init(void)
{
    HRESULT hr;

    hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(hr) && hr != S_FALSE && hr != RPC_E_CHANGED_MODE) {
        WLOG("[cellAudio] CoInitializeEx failed: 0x%08lX\n", hr);
        return -1;
    }

    IMMDeviceEnumerator* enumerator = NULL;
    hr = CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL,
                          &IID_IMMDeviceEnumerator, (void**)&enumerator);
    if (FAILED(hr)) {
        WLOG("[cellAudio] Failed to create device enumerator: 0x%08lX\n", hr);
        return -1;
    }

    wasapi_notify_start(enumerator);

    IMMDevice* device = NULL;
    hr = enumerator->lpVtbl->GetDefaultAudioEndpoint(enumerator, eRender,
                                                      eConsole, &device);
    enumerator->lpVtbl->Release(enumerator);
    if (FAILED(hr)) {
        WLOG("[cellAudio] No default audio output (0x%08lX): no sound until one appears\n", hr);
        return -1;
    }
    if (s_wasapi_id_lock_init) {
        LPWSTR id = NULL;
        if (FAILED(device->lpVtbl->GetId(device, &id))) id = NULL;
        EnterCriticalSection(&s_wasapi_id_lock);
        wasapi_copy_id(s_wasapi_dev_id, id);
        LeaveCriticalSection(&s_wasapi_id_lock);
        if (id) CoTaskMemFree(id);
    }

    WAVEFORMATEX wfx;
    wfx.wFormatTag      = WAVE_FORMAT_IEEE_FLOAT;
    wfx.nChannels       = 2;
    wfx.nSamplesPerSec  = CELL_AUDIO_SAMPLE_RATE;
    wfx.wBitsPerSample  = 32;
    wfx.nBlockAlign     = wfx.nChannels * (wfx.wBitsPerSample / 8);
    wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;
    wfx.cbSize          = 0;

    /* Event-driven, 60 ms by default (PS3_AUDIO_BUF_MS). The old 20 ms ran
     * dry whenever the mixing thread lost the CPU for a moment -- with every
     * core busy running SPU/PPU code that was often, and each time is an
     * audible stutter (Bink cutscenes most of all). Upstream #514, measured on
     * inFAMOUS 2 on Windows: 0 device underruns. */
    REFERENCE_TIME buf_duration = 600000; /* 60 ms in 100 ns units */
    { const char* e = getenv("PS3_AUDIO_BUF_MS"); const int ms = e ? atoi(e) : 0;
      if (ms >= 10 && ms <= 500) buf_duration = (REFERENCE_TIME)ms * 10000; }

    const char* ac = getenv("PS3_AUDIO_AUTOCONVERT");
    const DWORD conv = (ac && ac[0] == '0') ? 0 :
        (DWORD)(AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY);
    const DWORD tries[4] = { AUDCLNT_STREAMFLAGS_EVENTCALLBACK | conv, conv,
                             AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 0 };
    const int n_tries = conv ? 4 : 2;   /* without conv, tries[0..1] are the old pair */
    DWORD flags = 0;
    hr = E_FAIL;
    for (int t = 0; t < n_tries; t++) {
        if (s_wasapi_client) { s_wasapi_client->lpVtbl->Release(s_wasapi_client); s_wasapi_client = NULL; }
        hr = device->lpVtbl->Activate(device, &IID_IAudioClient, CLSCTX_ALL,
                                       NULL, (void**)&s_wasapi_client);
        if (FAILED(hr)) {
            s_wasapi_client = NULL;
            WLOG("[cellAudio] Failed to activate audio client: 0x%08lX\n", hr);
            break;
        }
        if (t == 0) {
            WAVEFORMATEX* mix = NULL;
            if (SUCCEEDED(s_wasapi_client->lpVtbl->GetMixFormat(s_wasapi_client, &mix)) && mix) {
                WLOG("[cellAudio] output device: %lu Hz, %u channel(s), %u-bit (the game mixes 48000 Hz stereo)\n",
                     (unsigned long)mix->nSamplesPerSec, (unsigned)mix->nChannels, (unsigned)mix->wBitsPerSample);
                CoTaskMemFree(mix);
            }
        }
        hr = s_wasapi_client->lpVtbl->Initialize(s_wasapi_client, AUDCLNT_SHAREMODE_SHARED,
                                                 tries[t], buf_duration, 0, &wfx, NULL);
        if (SUCCEEDED(hr)) { flags = tries[t]; break; }
        WLOG("[cellAudio] WASAPI Initialize (flags 0x%08lX) failed: 0x%08lX\n",
             (unsigned long)tries[t], (unsigned long)hr);
    }
    device->lpVtbl->Release(device);
    if (FAILED(hr) || !s_wasapi_client) {
        WLOG("[cellAudio] no audio output could be opened (0x%08lX)\n", (unsigned long)hr);
        audio_backend_shutdown();
        return -1;
    }

    if (flags & AUDCLNT_STREAMFLAGS_EVENTCALLBACK) {
        s_wasapi_event = CreateEventW(NULL, FALSE, FALSE, NULL);
        if (s_wasapi_event)
            s_wasapi_client->lpVtbl->SetEventHandle(s_wasapi_client, s_wasapi_event);
    }

    s_wasapi_client->lpVtbl->GetBufferSize(s_wasapi_client, &s_wasapi_buf_frames);

    hr = s_wasapi_client->lpVtbl->GetService(
        s_wasapi_client, &IID_IAudioRenderClient, (void**)&s_wasapi_render);
    if (FAILED(hr)) {
        WLOG("[cellAudio] Failed to get render client: 0x%08lX\n", hr);
        s_wasapi_render = NULL;
        audio_backend_shutdown();
        return -1;
    }

    hr = s_wasapi_client->lpVtbl->Start(s_wasapi_client);
    if (FAILED(hr)) {
        WLOG("[cellAudio] WASAPI Start failed: 0x%08lX\n", hr);
        audio_backend_shutdown();
        return -1;
    }
    WLOG("[cellAudio] output: default device, %s, %s, %u-frame buffer\n",
         (flags & AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM) ? "converted by Windows" : "48000 Hz stereo as is",
         s_wasapi_event ? "event-driven" : "polled", (unsigned)s_wasapi_buf_frames);
    return 0;
}

/* The device went away (AUDCLNT_E_DEVICE_INVALIDATED: headphones or an HDMI
 * screen unplugged, sleep) or never opened:
 * open the default output again, after 1, 2, 4 ... at most 30 s. Before, the
 * game stayed silent until it was restarted. Mixing thread only (the one
 * caller of audio_backend_room); init/shutdown otherwise run before it starts
 * and after it stops. */
static ULONGLONG s_wasapi_retry_at = 0;
static unsigned  s_wasapi_reopens = 0;
static void wasapi_reopen(void)
{
    const ULONGLONG now = GetTickCount64();
    if (now < s_wasapi_retry_at) return;
    s_wasapi_reopens++;
    ULONGLONG wait = 1000ULL << (s_wasapi_reopens < 6 ? s_wasapi_reopens - 1 : 5);
    if (wait > 30000) wait = 30000;
    s_wasapi_retry_at = now + wait;
    s_wasapi_quiet = s_wasapi_reopens > 3;
    audio_backend_shutdown();
    if (audio_backend_init() == 0) {
        fprintf(stderr, "[cellAudio] audio output reopened (try %u)\n", s_wasapi_reopens);
        s_wasapi_reopens = 0;
        s_wasapi_retry_at = 0;
    }
    s_wasapi_quiet = 0;
}

static void audio_backend_shutdown(void)
{
    if (s_wasapi_client) {
        s_wasapi_client->lpVtbl->Stop(s_wasapi_client);
    }
    if (s_wasapi_render) {
        s_wasapi_render->lpVtbl->Release(s_wasapi_render);
        s_wasapi_render = NULL;
    }
    if (s_wasapi_client) {
        s_wasapi_client->lpVtbl->Release(s_wasapi_client);
        s_wasapi_client = NULL;
    }
    if (s_wasapi_event) {
        CloseHandle(s_wasapi_event);
        s_wasapi_event = NULL;
    }
}

static void audio_backend_submit(const float* stereo_samples, u32 num_samples)
{
    if (!s_wasapi_render) return;

    UINT32 padding = 0;
    s_wasapi_client->lpVtbl->GetCurrentPadding(s_wasapi_client, &padding);

    UINT32 available = s_wasapi_buf_frames - padding;
    if (num_samples > available) {
        g_audio_dropped += num_samples - available;
        num_samples = available;
    }
    if (num_samples == 0) return;

    BYTE* buf = NULL;
    HRESULT hr = s_wasapi_render->lpVtbl->GetBuffer(s_wasapi_render, num_samples, &buf);
    if (SUCCEEDED(hr) && buf) {
        memcpy(buf, stereo_samples, num_samples * 2 * sizeof(float));
        s_wasapi_render->lpVtbl->ReleaseBuffer(s_wasapi_render, num_samples, 0);
    }
}

/* Windows has a new default output (wasapi_notify_start): move to it now,
 * not after the reopen back-off, unless it is the device already open (the
 * same id is reported again, e.g. when only its multimedia role moved). */
static void wasapi_follow_default(void)
{
    if (!InterlockedExchange(&s_wasapi_default_changed, 0)) return;
    EnterCriticalSection(&s_wasapi_id_lock);
    const int same = s_wasapi_client && s_wasapi_pending_id[0] &&
                     wcscmp(s_wasapi_pending_id, s_wasapi_dev_id) == 0;
    LeaveCriticalSection(&s_wasapi_id_lock);
    if (same) return;
    fprintf(stderr, "[cellAudio] Windows default output changed: switching to it\n");
    s_wasapi_reopens = 0;
    s_wasapi_retry_at = 0;
    wasapi_reopen();
}

/* Frames the device can take right now; -1 with no device open. */
static int audio_backend_room(void)
{
    if (s_wasapi_default_changed) wasapi_follow_default();
    if (!s_wasapi_client) { wasapi_reopen(); if (!s_wasapi_client) return -1; }
    UINT32 padding = 0;
    const HRESULT hr = s_wasapi_client->lpVtbl->GetCurrentPadding(s_wasapi_client, &padding);
    if (FAILED(hr)) {
        /* Device gone (AUDCLNT_E_DEVICE_INVALIDATED on a default-device
         * change, sleep, ...): pace on the clock rather than spin, and open
         * the (new) default output again (wasapi_reopen). */
        static int _n = 0; if (PS3_LOG_FIRST(_n, 4))
            fprintf(stderr, "[cellAudio] GetCurrentPadding failed 0x%08lX -- clock pacing, reopening%c", (unsigned long)hr, 10);
        wasapi_reopen();
        return -1;
    }
    return (int)(s_wasapi_buf_frames - padding);
}

/* Block until the device has consumed some of its buffer. */
static void audio_backend_wait(void)
{
    if (s_wasapi_event) WaitForSingleObject(s_wasapi_event, 10);
    else Sleep(1);
}


#endif /* AUDIO_BACKEND_WASAPI */

/* ---------------------------------------------------------------------------
 * Mixing
 * -----------------------------------------------------------------------*/

/* Guest PCM is BIG-ENDIAN float32; the port buffer is a raw vm_base view, so
 * every sample must be byte-swapped before use. Reading it as a host float
 * turned the whole mix into denormal noise -- silence after clipping (LBP
 * had a verified end-to-end pipeline with no audible output). */
static inline float ld_be_f32(const float* p)
{
    u32 v;
    memcpy(&v, p, 4);
    v = (v >> 24) | ((v >> 8) & 0xFF00u) | ((v << 8) & 0xFF0000u) | (v << 24);
    float f;
    memcpy(&f, &v, 4);
    return f;
}

/* Mix one block from all active ports into s_mix_buffer (stereo float) */
/* Hand one mixed block to the host device. Shared by the Windows and POSIX
 * mixer loops so the debug taps behave the same on both:
 *   AUDIO_WAV=<file>  append the final mix as raw f32le stereo 48 kHz
 *                     (ffmpeg -f f32le -ar 48000 -ac 2 -i <file>)
 *   PS3_AUDIO_MUTE=1  silence the HOST output only; the title still sees a
 *                     working device and every mix/pacing path runs as normal
 *                     (unlike PS3_NO_AUDIO, which changes what the guest does).
 *                     AUDIO_WAV still records the real mix.
 *   PS3_AUDIO_VOLUME  0..100, the host's master volume (audio_volume_gain);
 *                     AUDIO_WAV records the mix before it too. Live from
 *                     PS3_TOGGLE_FILE. Every sound the title makes, its
 *                     movies' soundtracks included, leaves through this one
 *                     mix, so it covers them all. */
static void audio_submit_frames(float* buf, u32 frames)   /* (st1) any frame count: a stretched block is longer */
{
    { static FILE* _wf = (FILE*)-1;
      if (_wf == (FILE*)-1) { const char* e = getenv("AUDIO_WAV"); _wf = e ? fopen(e, "wb") : NULL; }
      if (_wf) { fwrite(buf, sizeof(float), frames * 2, _wf); fflush(_wf); } }
    { static int mute = -1; if (mute < 0) mute = getenv("PS3_AUDIO_MUTE") ? 1 : 0;
      if (mute) memset(buf, 0, frames * 2 * sizeof(float)); }
    { float gain = cellAudio_host_gain();
      if (gain != 1.0f)
          for (u32 i = 0; i < frames * 2; i++) buf[i] *= gain; }
    audio_backend_submit(buf, frames);
}
static void audio_submit_mix(void) { audio_submit_frames(s_mix_buffer, CELL_AUDIO_BLOCK_SAMPLES); }
/* (st1) PS3_AUDIO_WAV_PRESTRETCH=<file>: what the POSIX mixer would hand the device without PS3_AUDIO_HOLD_STRETCH (each
 * mixed block before the stretcher, and the pads' silence), in AUDIO_WAV's format; with no splice it equals AUDIO_WAV */
static void audio_tap_prestretch(const float* buf, u32 frames)
{
    static FILE* f = (FILE*)-1;
    if (f == (FILE*)-1) { const char* e = getenv("PS3_AUDIO_WAV_PRESTRETCH"); f = (e && *e) ? fopen(e, "wb") : NULL; }
    if (f) { fwrite(buf, sizeof(float), frames * 2, f); fflush(f); }
}

static void audio_mix_one_block(void)
{
    memset(s_mix_buffer, 0, sizeof(s_mix_buffer));
    s_mix_sound_mask = 0;

    mutex_lock(&s_audio_mutex);

    for (int p = 0; p < CELL_AUDIO_PORT_MAX; p++) {
        AudioPortSlot* port = &s_ports[p];
        /* Diagnostic: a port that HOLDS PCM but was never started is inaudible
         * by design -- flag it once so "no PortStart" vs "no data" is decidable
         * from the log (LBP's Bink movie audio port sat exactly there). */
        if (port->in_use && !port->running && port->buffer) {
            static u8 warned[CELL_AUDIO_PORT_MAX];
            if (!warned[p]) {
                u32 probe = (u32)(port->param.nBlock * CELL_AUDIO_BLOCK_SAMPLES *
                                  port->param.nChannel);
                int nz = 0;
                for (u32 s = 0; s < probe; s += 64) if (port->buffer[s] != 0.0f) { nz = 1; break; }
                if (nz) {
                    warned[p] = 1;
                    fprintf(stderr, "[cellAudio] port %d HAS DATA but never started"
                            " -- game withheld PortStart\n", p);
                }
            }
        }
        if (!port->in_use || !port->running || !port->buffer)
            continue;

        u32 nch    = (u32)port->param.nChannel;
        u32 nblock = (u32)port->param.nBlock;
        float level = port->param.level;
        if (level <= 0.0f) level = 1.0f;
        if (level > 1.0f) level = 1.0f;

        /* Read one block at the current read_index */
        u32 block_idx = (u32)(port->read_index % nblock);
        u32 block_offset = block_idx * CELL_AUDIO_BLOCK_SAMPLES * nch;
        float* src = port->buffer + block_offset;

        /* AUDIO_PEAK diag: which blocks of this port's WHOLE ring hold data,
         * vs which block the read cursor is on -- distinguishes "writer never
         * writes" from "writer and reader cycle out of phase". */
        { static int s_pk = -1; if (s_pk < 0) s_pk = getenv("AUDIO_PEAK") ? 1 : 0;
          if (s_pk) { static _Thread_local unsigned _c;
            if ((++_c % 400) == 0) {
                char map[36]; u32 b;
                for (b = 0; b < nblock && b < 32; b++) {
                    const float* bp = port->buffer + b * CELL_AUDIO_BLOCK_SAMPLES * nch;
                    int nz = 0;
                    for (u32 s2 = 0; s2 < CELL_AUDIO_BLOCK_SAMPLES * nch; s2 += 16)
                        if (bp[s2] != 0.0f) { nz = 1; break; }
                    map[b] = nz ? '#' : '.';
                }
                map[b] = 0;
                fprintf(stderr, "[audio-ring] port %d ridx=%llu blk=%u ring=[%s]\n",
                        p, (unsigned long long)port->read_index, block_idx, map);
            } } }

        for (u32 s = 0; s < CELL_AUDIO_BLOCK_SAMPLES; s++) {
            float left, right;
            if (nch >= 2) {
                left  = ld_be_f32(&src[s * nch + 0]) * level;
                right = ld_be_f32(&src[s * nch + 1]) * level;
            } else {
                /* Mono: duplicate to both channels */
                left = right = ld_be_f32(&src[s]) * level;
            }

            /* If 7.1, mix center and other channels into stereo */
            if (nch == 8) {
                float center = ld_be_f32(&src[s * 8 + 2]) * level * 0.707f;
                float lfe    = ld_be_f32(&src[s * 8 + 3]) * level * 0.5f;
                float rl     = ld_be_f32(&src[s * 8 + 4]) * level * 0.5f;
                float rr     = ld_be_f32(&src[s * 8 + 5]) * level * 0.5f;
                float sl     = ld_be_f32(&src[s * 8 + 6]) * level * 0.3f;
                float sr     = ld_be_f32(&src[s * 8 + 7]) * level * 0.3f;
                left  += center + lfe + rl + sl;
                right += center + lfe + rr + sr;
            }

            s_mix_buffer[s * 2 + 0] += left;
            s_mix_buffer[s * 2 + 1] += right;
        }

        /* (au2) AU2_DIAG builds only: was this block's page written since we last cleared it, and when */
#if defined(AU2_DIAG) && defined(__linux__)
        const int au2_reopen = au2_consume(p, block_idx, port->read_index, src, CELL_AUDIO_BLOCK_SAMPLES * nch, nblock,
                                           s_au2_on == 1 ? audio_backend_queued_samples() : 0);
#endif
        /* (bx1) late-audio counters, guest side: a short run of silent blocks between sound, and the
         * written blocks ahead of this one (reads only; the mix above is untouched). */
        {
            const u32 n = CELL_AUDIO_BLOCK_SAMPLES * nch;
            if (at_block_silent(src, n)) {
                s_at_silent_run[p]++;
            } else {
                s_mix_sound_mask |= 1u << p;     /* (st1) */
                if (s_at_had_sound[p] && s_at_silent_run[p] && s_at_silent_run[p] <= AT_GAP_MAX) {
                    s_at_win.gaps++;
                    s_at_win.gap_blocks += s_at_silent_run[p];
                } else if (s_at_had_sound[p] && s_at_silent_run[p] > AT_GAP_MAX && s_at_silent_run[p] <= AT_LONG_MAX) {
                    s_at_win.long_gaps++;            /* (au4) */
                    s_at_win.long_blocks += s_at_silent_run[p];
                }
                s_at_had_sound[p] = 1;
                s_at_silent_run[p] = 0;
                int lead = 0;
                for (u32 k = 1; k < nblock; k++) {
                    const float* bp = port->buffer + ((block_idx + k) % nblock) * n;
                    if (at_block_silent(bp, n)) break;
                    lead++;
                }
                if (lead < s_at_win.lead_min) s_at_win.lead_min = lead;
            }
        }

        /* Firmware clears a ring-buffer block after consuming it. Besides
         * preventing stale PCM from replaying when a producer stalls, the
         * cleared block is an observable consumption signal for producers. */
        audio_hold_consumed(p, block_idx, port->read_index, src, CELL_AUDIO_BLOCK_SAMPLES * nch);   /* (au4) the delay; AU4_DIAG */
        memset(src, 0, CELL_AUDIO_BLOCK_SAMPLES * nch * sizeof(float));
        audio_hold_cleared(p, block_idx);   /* (au3) PS3_AUDIO_HOLD: after the clear (a PUT racing it re-marks nothing lost) */
#if defined(AU2_DIAG) && defined(__linux__)
        au2_cleared(p, block_idx, au2_reopen);
#endif

        /* Keep the monotonic counter for tags/timestamps, but publish the
         * ring slot to the guest. SurMixer multiplies this value by the block
         * size directly; an unbounded counter walks beyond the audio buffer. */
        port->read_index++;
        if (port->read_idx_addr)
            vm_write64((u32)port->read_idx_addr, port->read_index % nblock);
    }

    mutex_unlock(&s_audio_mutex);

    /* Clip to [-1.0, 1.0] */
    for (u32 i = 0; i < CELL_AUDIO_BLOCK_SAMPLES * 2; i++) {
        if (s_mix_buffer[i] > 1.0f) s_mix_buffer[i] = 1.0f;
        if (s_mix_buffer[i] < -1.0f) s_mix_buffer[i] = -1.0f;
    }
}

/* ---------------------------------------------------------------------------
 * Mixing thread
 * -----------------------------------------------------------------------*/

static void audio_notify_event_queues(void)
{
    /* Push the audio-period event (data1 = CELL_AUDIO_EVENT_MIX = 0) to each
     * registered notify queue, so the game's audio loop (blocked on
     * sys_event_queue_receive) wakes once per block and writes the next one.
     * Resolve the queue by its ipc_key (set via cellAudioSetNotifyEventQueue). */
    for (int i = 0; i < CELL_AUDIO_MAX_NOTIFY_EVENT_QUEUES; i++) {
        if (!s_notify_queues[i].in_use) continue;
        uint32_t qid = sys_event_find_queue_by_key(s_notify_queues[i].key);
        if (qid)
            sys_event_queue_push_by_id(qid, s_notify_queues[i].key,
                                       0 /*CELL_AUDIO_EVENT_MIX*/, 0, 0);
    }
}

#ifdef _WIN32
static unsigned __stdcall audio_mix_thread_func(void* arg)
{
    (void)arg;
    printf("[cellAudio] Mixing thread started\n");

    /* The device deadline is every few ms and the guest threads keep every
     * core busy: run this one ahead of them (MMCSS "Pro Audio" when the
     * service is there, the highest normal priority anyway). avrt.dll is
     * loaded by hand so the runtime does not need avrt.lib to link.
     * Upstream #514. */
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    { HMODULE avrt = LoadLibraryW(L"avrt.dll");
      typedef HANDLE (WINAPI *set_mm_fn)(LPCWSTR, LPDWORD);
      set_mm_fn set_mm = avrt ? (set_mm_fn)(void*)GetProcAddress(avrt, "AvSetMmThreadCharacteristicsW") : NULL;
      DWORD task = 0;
      if (set_mm && !set_mm(L"Pro Audio", &task))
          fprintf(stderr, "[cellAudio] MMCSS Pro Audio unavailable (%lu)\n", (unsigned long)GetLastError()); }

    /* Pace to the device clock. The PS3 consumes one block every 5.33 ms;
     * the old Sleep(2)/Sleep(5) loop keyed on a queue depth the 1056-frame
     * WASAPI buffer can never reach, so it mixed ~225 blocks/s and the device
     * dropped the surplus: 20% of the audio thrown away, and a guest mixer
     * (GH3's FMOD) that could not keep ahead of the read index played gaps.
     * With no device, pace on the performance counter instead. */
    LARGE_INTEGER qf, q0; QueryPerformanceFrequency(&qf); QueryPerformanceCounter(&q0);
    unsigned long long blocks = 0;
    at_tick((double)GetTickCount64() / 1000.0, 0);   /* (bx1) start the late-audio windows */
    while (s_mix_thread_running) {
        const int room = audio_backend_room();
        if (room >= 0 && room < CELL_AUDIO_BLOCK_SAMPLES) { audio_backend_wait(); continue; }
#if AUDIO_BACKEND_WASAPI
        /* (night 2026-12-01) the device found nothing to play: an audible gap the
         * recorded mix (AUDIO_WAV) cannot show. One line a second at most, with
         * the count since the last one (the test suite's ear reads it). */
        if (room >= 0 && s_wasapi_buf_frames && (UINT32)room >= s_wasapi_buf_frames && blocks > 400) {
            static ULONGLONG last_ms; static unsigned n_gap;
            n_gap++;
            const ULONGLONG now_ms = GetTickCount64();
            if (now_ms - last_ms >= 1000) {
                fprintf(stderr, "[cellAudio] output gap: the device ran dry (%u time(s) since the last line)%c", n_gap, 10);
                n_gap = 0; last_ms = now_ms;
            }
        }
#endif
        if (room < 0) {
            LARGE_INTEGER now; QueryPerformanceCounter(&now);
            const long long due = q0.QuadPart +
                (long long)(blocks * CELL_AUDIO_BLOCK_SAMPLES * qf.QuadPart / CELL_AUDIO_SAMPLE_RATE);
            if (now.QuadPart < due) { Sleep(1); continue; }
            /* More than 50 ms behind (device just went away, a debugger
             * stop): drop the backlog instead of mixing it in a burst. */
            if (now.QuadPart - due > qf.QuadPart / 20)
                q0.QuadPart = now.QuadPart -
                    (long long)(blocks * CELL_AUDIO_BLOCK_SAMPLES * qf.QuadPart / CELL_AUDIO_SAMPLE_RATE);
        }
        blocks++;
        /* Mix and submit one block */
        audio_mix_one_block();
        /* AUDIO_PEAK=1: report the mixed block's peak amplitude periodically so
         * "is any port producing sound" is answerable (LBP Bink movie audio). */
        { static int _ap = -1; if (_ap < 0) _ap = getenv("AUDIO_PEAK") ? 1 : 0;
          if (_ap) { static unsigned _n = 0; float pk = 0.0f;
            for (u32 i = 0; i < CELL_AUDIO_BLOCK_SAMPLES * 2; i++) {
                float a = s_mix_buffer[i]; if (a < 0) a = -a; if (a > pk) pk = a; }
            if ((++_n % 200) == 0 || (pk > 0.001f && _n < 40))
                fprintf(stderr, "[audio-peak] block#%u peak=%.4f\n", _n, pk); } }
        audio_submit_mix();
        /* AUDIO_RATE=1: blocks mixed vs real time, and frames dropped. */
        { static int on = -1; if (on < 0) on = getenv("AUDIO_RATE") ? 1 : 0;
          if (on) { static ULONGLONG t0; static unsigned n, z; static unsigned long long d0;
            ULONGLONG now = GetTickCount64(); if (!t0) t0 = now; n++;
            { int nz = 0; for (u32 i = 0; i < CELL_AUDIO_BLOCK_SAMPLES * 2; i++) if (s_mix_buffer[i] != 0.0f) { nz = 1; break; }
              if (!nz) z++; }
            if (now - t0 >= 5000) {
                fprintf(stderr, "[audio-rate] %.1f blocks/s (real time 187.5), silent %.1f%%, dropped %.0f frames/s, device buf %u%c",
                        n * 1000.0 / (now - t0), n ? 100.0 * z / n : 0.0, (g_audio_dropped - d0) * 1000.0 / (now - t0),
                #if AUDIO_BACKEND_WASAPI
                        (unsigned)s_wasapi_buf_frames, 10);
#else
                        0u, 10);
#endif
                n = z = 0; d0 = g_audio_dropped; t0 = now; } } }

        /* Notify event queues */
        audio_notify_event_queues();
        at_tick((double)GetTickCount64() / 1000.0, 0);
    }

    at_tick((double)GetTickCount64() / 1000.0, 1);   /* (bx1) the late-audio totals (title gaps; the host side is counted in the POSIX loop) */
    printf("[cellAudio] Mixing thread stopped\n");
    return 0;
}
#else
#if defined(__linux__)
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <dirent.h>
#include <errno.h>
#include <sched.h>
#include <signal.h>
#endif
/* (bx1) PS3_AUDIO_PRIO (2026-11-29, docs/AUDIO_TIMING.md): the audio path's two threads -- this mixer and
 * the SDL device thread that hands its queue to the system (PipeWire: once a quantum, 5.3 ms at the 256
 * frames asked for) -- ran at nice 0 in the same CPUs as the busy game threads (the main thread, the job
 * pool, the SPU threads; PS3_CPU_PLACE leaves CPUs 0-5 to all of them), so in heavy scenes the device
 * thread missed its quantum now and then: an xrun, a crackle. Now both get ahead of them:
 *   1 (default) nice -10 (RealtimeKit through SDL_LinuxSetThreadPriority; the process's RLIMIT_NICE is
 *     not touched, so no other thread can change its own nice because of this); (au2) now -15 by default,
 *     PS3_AUDIO_PRIO_NICE below (-10 = bx1's level);
 *   2 the real-time class (SCHED_RR via RealtimeKit, SDL_LinuxSetThreadPriorityAndPolicy);
 *   0 neither (as before).
 * Only when they run: what is mixed and queued is the same sample for sample. The SDL device thread is
 * found by its name (SDLAudioP*), again every AT_SUMMARY_S (a new device opens a new thread). */
#if defined(__linux__)
static int audio_prio_mode(void)
{
    static int m = -1;
    if (m < 0) {
        const char* e = getenv("PS3_AUDIO_PRIO");
        m = (e && *e) ? atoi(e) : 1;
        if (m < 0 || m > 2) m = 1;
    }
    return m;
}
/* (au3) the threads this file put in the real-time class, for the SIGXCPU fallback (PS3_AUDIO_CHAIN_RT below):
 * kind 0 = the host path (back to PS3_AUDIO_PRIO_NICE), 1 = the title's chain (back to PS3_AUDIO_CHAIN_NICE) */
#define RT_MAX 16
static _Atomic long s_rt_tid[RT_MAX];
static unsigned char s_rt_kind[RT_MAX];
static _Atomic int s_rt_n;
static void audio_rt_note(long tid, int kind)
{
    const int k = atomic_fetch_add(&s_rt_n, 1);
    if (k >= RT_MAX) return;
    s_rt_kind[k] = (unsigned char)kind;
    atomic_store(&s_rt_tid[k], tid);
}
/* mode 1 nice, 2 SCHED_RR at SDL's TIME_CRITICAL (RealtimeKit's top, 20), 3 (au3) SCHED_RR at SDL's HIGH (below 2) */
static void audio_prio_boost_as(long tid, const char* name, int mode, const char* sw, int nice_level)
{
    if (!mode) return;
    errno = 0;
    const int was = getpriority(PRIO_PROCESS, (id_t)tid);
    const int was_pol = sched_getscheduler((pid_t)tid) & ~SCHED_RESET_ON_FORK;
    int ok = -1;
#if AUDIO_BACKEND_SDL && defined(__linux__)   /* (mg64) SDL3's names (SDL2: SDL_LinuxSetThreadPriority*, 0 = done) */
    if (mode == 2) ok = SDL_SetLinuxThreadPriorityAndPolicy((Sint64)tid, SDL_THREAD_PRIORITY_TIME_CRITICAL, SCHED_RR) ? 0 : -1;
    else if (mode == 3) ok = SDL_SetLinuxThreadPriorityAndPolicy((Sint64)tid, SDL_THREAD_PRIORITY_HIGH, SCHED_RR) ? 0 : -1;
    else ok = SDL_SetLinuxThreadPriority((Sint64)tid, nice_level) ? 0 : -1;
#endif
    errno = 0;
    const int now = getpriority(PRIO_PROCESS, (id_t)tid);
    const int pol = sched_getscheduler((pid_t)tid) & ~SCHED_RESET_ON_FORK;
    struct sched_param sp; memset(&sp, 0, sizeof sp); sched_getparam((pid_t)tid, &sp);
    if (pol == SCHED_RR || pol == SCHED_FIFO) audio_rt_note(tid, strstr(sw, "CHAIN") ? 1 : 0);
    fprintf(stderr, "[cellAudio] %s=%d: %s (thread %ld): %s nice %d -> %s %s %d%s\n", sw, mode == 3 ? 1 : mode, name, tid,
            was_pol == SCHED_OTHER ? "SCHED_OTHER" : was_pol == SCHED_RR ? "SCHED_RR" : "policy", was, ok == 0 ? "" : "NOT CHANGED,",
            pol == SCHED_RR ? "SCHED_RR priority" : pol == SCHED_FIFO ? "SCHED_FIFO priority" : "nice",
            pol == SCHED_RR || pol == SCHED_FIFO ? sp.sched_priority : now,
            ok == 0 ? "" : " (neither RLIMIT_NICE nor RealtimeKit allowed it)");
}
/* (au2) PS3_AUDIO_PRIO_NICE=<-1..-15> (mode 1's nice level for the mixer and SDL's device thread; default -15,
 * RealtimeKit's floor; -10 = as bx1 measured it, before): one step above the title's own audio chain
 * (PS3_AUDIO_CHAIN_PRIO, -10), which runs ~half a core in fights; with both at -10 the device thread shared the CPU
 * with it as an equal and missed quanta (xruns 1-8 a run under 4 busy threads, docs/AUDIO_TIMING.md section 6) */
static int audio_prio_nice(void)
{
    static int v = 1;
    if (v > 0) {
        const char* e = getenv("PS3_AUDIO_PRIO_NICE");
        v = (e && *e) ? atoi(e) : -15;
        if (v < -15 || v > -1) v = -15;
    }
    return v;
}
static void audio_prio_boost(long tid, const char* name) { audio_prio_boost_as(tid, name, audio_prio_mode(), "PS3_AUDIO_PRIO", audio_prio_nice()); }
/* the SDL device threads (SDLAudioP*) not seen yet */
static void audio_prio_sdl_threads(void)
{
    static long seen[8];
    static int n_seen;
    if (!audio_prio_mode()) return;
    DIR* d = opendir("/proc/self/task");
    if (!d) return;
    struct dirent* de;
    while ((de = readdir(d)) != NULL) {
        const long tid = atol(de->d_name);
        if (tid <= 0) continue;
        char p[64], comm[32] = { 0 };
        snprintf(p, sizeof p, "/proc/self/task/%ld/comm", tid);
        FILE* f = fopen(p, "r");
        if (!f) continue;
        if (!fgets(comm, sizeof comm, f)) comm[0] = 0;
        fclose(f);
        comm[strcspn(comm, "\n")] = 0;
        if (strncmp(comm, "SDLAudioP", 9)) continue;
        int k = 0;
        while (k < n_seen && seen[k] != tid) k++;
        if (k < n_seen) continue;
        if (n_seen < 8) seen[n_seen++] = tid;
        else { memmove(seen, seen + 1, sizeof seen - sizeof seen[0]); seen[7] = tid; }
        char what[64];
        snprintf(what, sizeof what, "the SDL device thread %s", comm);
        audio_prio_boost(tid, what);
    }
    closedir(d);
}

/* (au2) PS3_AUDIO_CHAIN_PRIO (2026-11-30, docs/AUDIO_TIMING.md section 6): the title's own audio chain at the
 * mixer's priority. On inFAMOUS 2 the title's mix (Wwise) is made by an SPU program on its own one-SPU SPURS instance
 * (its host thread a ps3-spu* thread at nice 0), driven by the PPU thread AK::EventManager, which kicks it once a
 * 1024-sample frame and answers its ~7 events a frame; the frame lands in the port's ring by the SPU's DMA. Under
 * load (CPUs 0-5 shared with the main thread, the job pool, the RSX's helpers) both threads wait for a CPU at every
 * hop; when a frame's wall time passes its 21.3 ms the title's lead in the ring melts to nothing and the port plays
 * the cleared (silent) blocks: the "title gaps" of the counters, a dropout. Now both run ahead of the game's threads,
 * behind the host's own audio path (PS3_AUDIO_PRIO: the mixer and SDL's device thread, whose 5.3 ms deadline is the
 * harder one; with the host path and the chain both at -10 the xruns went from 0 to 1-8 a run under 4 busy threads,
 * so the host path is now at -15, PS3_AUDIO_PRIO_NICE):
 *   1 (default) nice PS3_AUDIO_CHAIN_NICE (default -10) through RealtimeKit (SDL_LinuxSetThreadPriority), 2 SCHED_RR,
 *   0 neither (as before):
 *   - the SPU host thread whose DMA writes the title's audio into a port's ring: found by the SPU PUT hook from the
 *     port's PortStart until the first such PUT (at most 10 s), then the hook is put back (audio_put_hook below);
 *     for Wwise the host thread of its one-SPU SPURS instance;
 *   - the PPU threads named in PS3_AUDIO_CHAIN_NAMES (comma-separated guest thread names; default
 *     "AK::EventManager", Wwise's audio thread), at their start.
 * What is mixed is the same sample for sample; only when the chain's threads run changes. */
static int audio_chain_mode(void)
{
    static int m = -1;
    if (m < 0) {
        const char* e = getenv("PS3_AUDIO_CHAIN_PRIO");
        m = (e && *e) ? atoi(e) : 1;
        if (m < 0 || m > 2) m = 1;
    }
    return m;
}
/* PS3_AUDIO_CHAIN_NICE=<-1..-15> (mode 1's nice level; default -10): below the mixer and SDL's device thread
 * (PS3_AUDIO_PRIO_NICE, -15), whose 5.3 ms deadline is the harder one, above every game thread (0) */
static int audio_chain_nice(void)
{
    static int v = 1;
    if (v > 0) {
        const char* e = getenv("PS3_AUDIO_CHAIN_NICE");
        v = (e && *e) ? atoi(e) : -10;
        if (v < -15 || v > -1) v = -10;
    }
    return v;
}
#define CHAIN_MAX 16
static _Atomic long s_chain_tid[CHAIN_MAX];
static char s_chain_what[CHAIN_MAX][64];
static _Atomic int s_chain_n;
static int s_chain_done;                        /* mixer: boosted so far */
static void audio_chain_add(long tid, const char* what)   /* any thread: queued; the mixer boosts it */
{
    for (int k = 0; k < atomic_load(&s_chain_n) && k < CHAIN_MAX; k++) if (atomic_load(&s_chain_tid[k]) == tid) return;
    const int k = atomic_fetch_add(&s_chain_n, 1);
    if (k >= CHAIN_MAX) return;
    size_t i = 0;
    for (; what[i] && i < sizeof s_chain_what[k] - 1; i++) s_chain_what[k][i] = what[i];
    s_chain_what[k][i] = 0;
    atomic_store(&s_chain_tid[k], tid);
}
/* sys_ppu_thread.c, a guest thread's host thread at its start */
void cellAudio_note_ppu_thread(const char* name)
{
    if (!name || !*name || !audio_chain_mode()) return;
    const char* list = getenv("PS3_AUDIO_CHAIN_NAMES");
    if (!list) list = "AK::EventManager";
    const size_t n = strlen(name);
    for (const char* q = list; *q;) {
        const char* c = strchr(q, ',');
        const size_t l = c ? (size_t)(c - q) : strlen(q);
        if (l == n && !strncmp(q, name, n)) {
            char what[64];
            snprintf(what, sizeof what, "the guest audio thread %s", name);
            audio_chain_add((long)syscall(SYS_gettid), what);
            return;
        }
        q += l + (c ? 1 : 0);
    }
}
/* The writer search: from a port's PortStart until an SPU's DMA PUT lands in that port's ring (or 10 s), the SPU PUT hook
 * (g_spu_put_hook, which the GCM layer keeps for its pushbuffer search) is wrapped by audio_put_hook: a range test on
 * each PUT, then the GCM hook as before. The first PUT into the ring names its host thread (Wwise's SPU); then the
 * mixer puts the GCM hook back, so after the first frame (~20 ms) no PUT pays anything. No page protection, no signal:
 * a PPU writer (a movie's Bink sound thread stores into port 1 itself) is simply not found here (the 10 s timeout puts
 * the hook back), and the named threads stay the chain. */
typedef void (*audio_put_hook_fn)(u32 ea, u32 size);
static u32 s_pw_lo[CELL_AUDIO_PORT_MAX], s_pw_hi[CELL_AUDIO_PORT_MAX];
static _Atomic int s_pw_armed[CELL_AUDIO_PORT_MAX];
static double s_pw_t[CELL_AUDIO_PORT_MAX];      /* when it was armed (ms, CLOCK_MONOTONIC) */
static audio_put_hook_fn s_pw_prev;             /* the hook before ours */
static _Atomic int s_pw_installed;
static double s_pw_t_inst;                      /* when ours went in */
static unsigned long s_pw_puts;                 /* PUTs through ours (racy: a count for the log line only) */
/* (au3) PS3_AUDIO_HOLD's view of the ring: the port whose writer the search found keeps the hook, and a PUT that ends
 * inside one of its blocks marks that block written (the DMA has landed: the hook runs after the copy); the mixer clears
 * the mark when it consumes the block. Declared here, explained with audio_hold_wait below. */
#define HOLD_BLK_MAX 32
static _Atomic int s_hw_on[CELL_AUDIO_PORT_MAX];         /* the port's ring is watched (its SPU writer was found) */
static _Atomic int s_hw_any;                             /* any port watched: the hook stays in */
static _Atomic int s_hold_rearm;                         /* PS3_AUDIO_HOLD switched on live with no ring watched: re-arm */
static _Atomic unsigned char s_hw_written[CELL_AUDIO_PORT_MAX][HOLD_BLK_MAX];
static u32 s_hw_blk[CELL_AUDIO_PORT_MAX], s_hw_nblk[CELL_AUDIO_PORT_MAX];   /* a block's bytes; the ring's blocks */
static _Atomic uint64_t s_hw_tput[CELL_AUDIO_PORT_MAX][HOLD_BLK_MAX];   /* (au4) when the block's mark was set (ns, CLOCK_MONOTONIC) */
static u32 s_mix_queued;                                 /* (au4) the device queue (samples) at the pass that mixes the block */
static int audio_hold_n(void);
static uint64_t audio_hold_ns(void) { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts); return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec; }
/* (au4) AU4_DIAG: a diagnostic build only (-DAU4_DIAG; never in a candidate), PS3_AUDIO_AU4DIAG=<file> at run time. One
 * text line per event, CLOCK_MONOTONIC ns, the port's absolute read index R (the slot the reader is on = R % nBlock):
 *   P t port R o0 o1 k0 nk   a PUT into a watched ring: bytes [o0, o1) of the ring, blocks k0.. (nk of them) marked
 *   C t port R blk flags q   a consumed block of a watched port: flags 1 = written, 2 = silent, 4 = the port was stalled;
 *                            q = the device queue (samples) at that pass
 *   W t 0 R queued           a wait begins;   F t 0 R queued  the wait reached the floor
 *   D t 0 R queued           PS3_AUDIO_HOLD_PAD: one device buffer of silence fed (the read index kept)
 *   E t why R ms             the wait ends: why 1 = the block came, 2 = the floor's give-up (hd13) / the limit (au4),
 *                            3 = another port's sound
 * The lines go out from a thread of the diag's own every 100 ms. Where the title writes against the reader, block by
 * block, around every wait (docs/AUDIO_TIMING.md section 8). */
#if defined(AU4_DIAG)
#include <sys/prctl.h>
#include <sys/resource.h>
#define AU4_EV_N (1u << 18)
typedef struct { _Atomic uint32_t seq; char kind; unsigned char port; uint64_t t, a, b, c, d; } au4_ev;
static au4_ev* s_au4_ev;
static _Atomic uint32_t s_au4_head;
static _Atomic int s_au4_on;
static unsigned long long s_au4_lost;
static void* au4_flusher(void* arg)
{
    FILE* f = (FILE*)arg;
    uint32_t tail = 0;
    prctl(PR_SET_NAME, "au4-diag", 0, 0, 0);
    setpriority(PRIO_PROCESS, 0, 5);
    for (;;) {
        usleep(100000);
        const uint32_t head = atomic_load_explicit(&s_au4_head, memory_order_acquire);
        while (tail != head) {
            au4_ev* e = &s_au4_ev[tail & (AU4_EV_N - 1)];
            const uint32_t sq = atomic_load_explicit(&e->seq, memory_order_acquire);
            if (sq != tail + 1) {
                if ((int32_t)(sq - (tail + 1)) > 0) { s_au4_lost++; tail++; continue; }   /* lapped */
                break;                                                                   /* not filled yet */
            }
            fprintf(f, "%c %llu %u %llu %llu %llu %llu\n", e->kind, (unsigned long long)e->t, (unsigned)e->port,
                    (unsigned long long)e->a, (unsigned long long)e->b, (unsigned long long)e->c, (unsigned long long)e->d);
            tail++;
        }
        fflush(f);
    }
    return NULL;
}
static void au4_init(void)   /* the mixer thread, at its start */
{
    const char* e = getenv("PS3_AUDIO_AU4DIAG");
    if (!e || !*e || atomic_load(&s_au4_on)) return;
    FILE* f = fopen(e, "w");
    s_au4_ev = (au4_ev*)calloc(AU4_EV_N, sizeof(au4_ev));
    pthread_t th;
    if (f && s_au4_ev && pthread_create(&th, NULL, au4_flusher, f) == 0) { pthread_detach(th); atomic_store(&s_au4_on, 1); }
    fprintf(stderr, "[au4] PS3_AUDIO_AU4DIAG=%s: %s\n", e, atomic_load(&s_au4_on) ? "on (the watched ring's PUTs, the consumed blocks, the waits)" : "COULD NOT OPEN");
}
static void au4_push(char kind, int port, uint64_t a, uint64_t b, uint64_t c, uint64_t d)
{
    if (!atomic_load_explicit(&s_au4_on, memory_order_relaxed)) return;
    const uint32_t i = atomic_fetch_add_explicit(&s_au4_head, 1, memory_order_relaxed);
    au4_ev* e = &s_au4_ev[i & (AU4_EV_N - 1)];
    e->kind = kind; e->port = (unsigned char)port; e->t = audio_hold_ns(); e->a = a; e->b = b; e->c = c; e->d = d;
    atomic_store_explicit(&e->seq, i + 1, memory_order_release);
}
static int au4_watch(void) { return atomic_load_explicit(&s_au4_on, memory_order_relaxed); }   /* the diag watches the ring even with the buffer off (hd12's reader) */
#else
#define au4_init() ((void)0)
#define au4_push(k, p, a, b, c, d) ((void)0)
#define au4_watch() 0
#endif
/* (au3, bench only) PS3_AUDIO_DBG_WDELAY_US=<us> (default 0 = off): a causal slow-down of the title's audio writer alone,
 * a stand-in for its work taking longer (a lower clock): every SPU PUT into a watched ring spins <us> on the writer's
 * own thread before it goes on (so its frame ends later and its CPU time grows, as with more work). Keeps the ring
 * watched (the hook in) like PS3_AUDIO_HOLD. Never in a candidate's defaults. */
static int audio_dbg_wdelay_us(void)
{
    static int v = -1;
    if (v < 0) {
        const char* e = getenv("PS3_AUDIO_DBG_WDELAY_US");
        int x = (e && *e) ? atoi(e) : 0;
        v = x < 0 ? 0 : x > 300000 ? 300000 : x;
        if (v) fprintf(stderr, "[cellAudio] PS3_AUDIO_DBG_WDELAY_US=%d: the audio writer spins %d us after each PUT into its ring (bench only)\n", v, v);
    }
    return v;
}
static void audio_dbg_spin_us(int us)
{
    struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
    const long long end = (long long)a.tv_sec * 1000000000ll + a.tv_nsec + (long long)us * 1000ll;
    do { clock_gettime(CLOCK_MONOTONIC, &b); } while ((long long)b.tv_sec * 1000000000ll + b.tv_nsec < end);
}
static int audio_rt_guard_on(void);
static void audio_rt_guard(void);
static void audio_hold_note_put(u32 ea, u32 size)
{
    for (int p = 0; p < CELL_AUDIO_PORT_MAX; p++) {
        if (!atomic_load_explicit(&s_hw_on[p], memory_order_relaxed) || ea >= s_pw_hi[p] || ea + size <= s_pw_lo[p]) continue;
        { const int d = audio_dbg_wdelay_us(); if (__builtin_expect(d > 0, 0)) audio_dbg_spin_us(d); }
        audio_rt_guard();                        /* (au3) PS3_AUDIO_CHAIN_RT: the writer blocks at least every 40 ms */
        const u32 lo = s_pw_lo[p], B = s_hw_blk[p];
        const u32 o0 = (ea > lo ? ea : lo) - lo, o1 = (ea + size < s_pw_hi[p] ? ea + size : s_pw_hi[p]) - lo;
        /* the blocks whose last byte this PUT wrote: (k + 1) * B in (o0, o1] */
        uint64_t tn = 0;
        u32 k = o0 / B, k0 = k;
        for (; (k + 1) * B <= o1 && k < s_hw_nblk[p]; k++) {
            if (!tn) tn = audio_hold_ns();       /* (au4) for the delay (a vDSO clock read, ~2 a Wwise frame) */
            atomic_store_explicit(&s_hw_tput[p][k], tn, memory_order_relaxed);
            atomic_store_explicit(&s_hw_written[p][k], 1, memory_order_release);
        }
        au4_push('P', p, s_ports[p].read_index, o0, o1, ((uint64_t)k0 << 32) | (k - k0));
        (void)k0;
    }
}
static _Atomic int s_pw_search;                 /* (au3) a port is armed: the search's count and loop run (else only the hold's test) */
static void audio_put_hook(u32 ea, u32 size)
{
    if (atomic_load_explicit(&s_hw_any, memory_order_relaxed)) audio_hold_note_put(ea, size);
    if (atomic_load_explicit(&s_pw_search, memory_order_relaxed)) {
    s_pw_puts++;
    for (int p = 0; p < CELL_AUDIO_PORT_MAX; p++) {
        if (atomic_load_explicit(&s_pw_armed[p], memory_order_relaxed) && ea < s_pw_hi[p] && ea + size > s_pw_lo[p] &&
            atomic_exchange(&s_pw_armed[p], 0)) {
            if (audio_chain_mode()) {
                char what[64];
                snprintf(what, sizeof what, "the title's audio writer (port %d, SPU DMA)", p);
                audio_chain_add((long)syscall(SYS_gettid), what);
            }
            if ((audio_hold_n() || audio_dbg_wdelay_us() || audio_rt_guard_on() || au4_watch()) && s_hw_blk[p] && s_hw_nblk[p] <= HOLD_BLK_MAX) {   /* (au3) watch this ring from now on */
                atomic_store(&s_hw_on[p], 1);
                atomic_fetch_add(&s_hw_any, 1);
                audio_hold_note_put(ea, size);
            }
        }
    }
    }
    const audio_put_hook_fn prev = s_pw_prev;
    if (prev) prev(ea, size);
}
static double audio_chain_now_ms(void)
{
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}
/* PortStart (under the audio mutex) */
static void audio_hold_unwatch(int p)
{
    if (p >= 0 && p < CELL_AUDIO_PORT_MAX && atomic_exchange(&s_hw_on[p], 0)) atomic_fetch_sub(&s_hw_any, 1);
}
static void audio_chain_arm(int p, u32 guest_buf, u32 bytes)
{
    if ((!audio_chain_mode() && !audio_hold_n() && !audio_dbg_wdelay_us()) || !guest_buf || p < 0 || p >= CELL_AUDIO_PORT_MAX) return;   /* (the RT guard needs the chain on) */
    extern void (*g_spu_put_hook)(u32 ea, u32 size);
    audio_hold_unwatch(p);                       /* (au3) a new start: found again by its first PUT */
    s_hw_blk[p] = CELL_AUDIO_BLOCK_SAMPLES * (u32)s_ports[p].param.nChannel * (u32)sizeof(float);
    s_hw_nblk[p] = (u32)s_ports[p].param.nBlock;
    for (int k = 0; k < HOLD_BLK_MAX; k++) atomic_store(&s_hw_written[p][k], 0);
    s_pw_lo[p] = guest_buf; s_pw_hi[p] = guest_buf + bytes; s_pw_t[p] = audio_chain_now_ms();
    atomic_store(&s_pw_armed[p], 1);
    atomic_store(&s_pw_search, 1);
    if (!atomic_exchange(&s_pw_installed, 1)) {
        s_pw_t_inst = s_pw_t[p]; s_pw_puts = 0;
        s_pw_prev = g_spu_put_hook;              /* (GCM's, installed at cellGcmInit) */
        __atomic_store_n(&g_spu_put_hook, audio_put_hook, __ATOMIC_RELEASE);
    }
}
static void audio_chain_disarm(int p)
{
    if (p >= 0 && p < CELL_AUDIO_PORT_MAX) atomic_store(&s_pw_armed[p], 0);
    audio_hold_unwatch(p);                       /* (au3) PortClose */
}
/* the mixer: no port armed (found or timed out) -> the hook before ours back, if ours is still the one in place */
static void audio_chain_unhook_if_done(void)
{
    if (!atomic_load_explicit(&s_pw_installed, memory_order_relaxed)) return;
    const double now = audio_chain_now_ms();
    int any = 0;
    mutex_lock(&s_audio_mutex);                  /* (PortStart arms under it) */
    for (int p = 0; p < CELL_AUDIO_PORT_MAX; p++) {
        if (!atomic_load(&s_pw_armed[p])) continue;
        if (now - s_pw_t[p] > 10000.0 && atomic_exchange(&s_pw_armed[p], 0)) {
            fprintf(stderr, "[cellAudio] PS3_AUDIO_CHAIN_PRIO: no SPU wrote port %d's ring in 10 s (a PPU writer?): "
                    "only the named threads for it\n", p);
            continue;
        }
        any = 1;
    }
    if (!any && atomic_load(&s_hw_any)) {        /* (au3) PS3_AUDIO_HOLD watches a ring: the hook stays, the search ends */
        if (atomic_exchange(&s_pw_search, 0))
            fprintf(stderr, "[cellAudio] PS3_AUDIO_CHAIN_RT / PS3_AUDIO_HOLD: the SPU PUT hook stays in (the watched ring: the writer's guard, the written marks); the writer search "
                    "ended after %.0f ms, %lu PUTs through ours\n", now - s_pw_t_inst, s_pw_puts);
        any = 1;
    }
    if (!any) {
        extern void (*g_spu_put_hook)(u32 ea, u32 size);
        audio_put_hook_fn ours = audio_put_hook;
        __atomic_compare_exchange_n(&g_spu_put_hook, &ours, s_pw_prev, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
        atomic_store(&s_pw_installed, 0);
        atomic_store(&s_pw_search, 0);
        fprintf(stderr, "[cellAudio] PS3_AUDIO_CHAIN_PRIO: the SPU PUT hook back after %.0f ms, %lu PUTs through ours\n",
                now - s_pw_t_inst, s_pw_puts);
    }
    mutex_unlock(&s_audio_mutex);
}
/* (au3) PS3_AUDIO_CHAIN_RT (2026-11-30, docs/AUDIO_TIMING.md section 7; default 0 = nice PS3_AUDIO_CHAIN_NICE, as
 * before; OFF by default: measured as no fix in the player's explosion scene (render scale 2.0, GPU auto: 445 / 19 / 192
 * title gaps a run against 11 / 62 / 290 with it off), and a real-time audio thread still ran past RLIMIT_RTTIME in 4 of
 * its 5 runs there (the fallback below took them all back to their nice levels each time). =1:
 * with PS3_AUDIO_CHAIN_PRIO=1 the chain's threads (the ring's SPU writer, AK::EventManager) go to the real-time class,
 * SCHED_RR through RealtimeKit at SDL's HIGH priority: below the host path's SCHED_RR (PS3_AUDIO_PRIO=2, SDL's
 * TIME_CRITICAL), above every game thread. At nice -10 the writer still waited ~1 ms of every 21.3 ms frame for a CPU,
 * mostly in the wake-ups of its ~8 round trips a frame with AK::EventManager; when its own work fills most of the frame
 * (a lower clock, the heaviest fights) that tips it over. In the real-time class a wake-up runs at once.
 * The real-time class has a limit: RealtimeKit's RLIMIT_RTTIME (here 100 ms soft, 200 ms hard) of CPU time without
 * blocking; the soft limit sends SIGXCPU (by default it ends the process), the hard one SIGKILL. The writer blocks ~400
 * times a second in play, but a lifted SPU program could spin. So with this switch a SIGXCPU handler is installed: it
 * puts every thread this file made real-time back to SCHED_OTHER at once (before the hard limit), and the mixer then
 * gives them their nice levels back (the chain -10, the host path -15) and logs it; no real-time class again in that
 * run. With 0 no handler is installed. */
static int audio_chain_rt(void)
{
    static int v = -1;
    if (v < 0) { const char* e = getenv("PS3_AUDIO_CHAIN_RT"); v = (e && *e) ? (atoi(e) != 0) : 0; }
    return v;
}
static volatile sig_atomic_t s_rt_xcpu, s_rt_off;
static void audio_rt_sigxcpu(int sig)
{
    (void)sig;
    s_rt_off = 1;
    struct sched_param sp; memset(&sp, 0, sizeof sp);
    const int n = atomic_load(&s_rt_n);
    for (int k = 0; k < n && k < RT_MAX; k++) {
        const long t = atomic_load(&s_rt_tid[k]);
        if (t) syscall(SYS_sched_setscheduler, (pid_t)t, SCHED_OTHER, &sp);
    }
    s_rt_xcpu++;
}
static void audio_rt_handler_once(void)
{
    static int done;
    if (done) return;
    done = 1;
    struct sigaction sa; memset(&sa, 0, sizeof sa);
    sa.sa_handler = audio_rt_sigxcpu; sigemptyset(&sa.sa_mask); sa.sa_flags = SA_RESTART;
    sigaction(SIGXCPU, &sa, NULL);
}
/* The writer in the real-time class must block now and then: RLIMIT_RTTIME counts its CPU time since it last slept, and
 * when it works back to back (behind, its round trips answered before it asks) it may not sleep for 100 ms. On each of
 * its PUTs into the watched ring (~one a Wwise frame) it sleeps 1 us if it has not done so for 40 ms (a wake-up resets the
 * count). The ring stays watched (the PUT hook in, one range test a PUT) for this. A writer that stops producing and
 * spins elsewhere is left to the SIGXCPU fallback. */
static int audio_rt_guard_on(void) { return audio_chain_mode() == 1 && audio_chain_rt(); }
static void audio_rt_guard(void)
{
    static __thread long long t_last;
    if (!audio_rt_guard_on() || s_rt_off) return;
    struct timespec n; clock_gettime(CLOCK_MONOTONIC, &n);
    const long long ns = (long long)n.tv_sec * 1000000000ll + n.tv_nsec;
    if (ns - t_last < 40000000ll) return;
    t_last = ns;
    const struct timespec d = { 0, 1000 };
    nanosleep(&d, NULL);
}
/* after a SIGXCPU, the nice levels back: a RealtimeKit call each (D-Bus, up to tens of ms), on a thread of its own so the
 * mixer does not stop for them */
static void* audio_rt_fallback_thread(void* arg)
{
    (void)arg;
    const int n = atomic_load(&s_rt_n);
    for (int k = 0; k < n && k < RT_MAX; k++) {
        const long t = atomic_load(&s_rt_tid[k]);
        if (!t) continue;
        char what[64]; snprintf(what, sizeof what, "%s thread (after SIGXCPU)", s_rt_kind[k] ? "a chain" : "a host audio");
        audio_prio_boost_as(t, what, 1, s_rt_kind[k] ? "PS3_AUDIO_CHAIN_PRIO" : "PS3_AUDIO_PRIO",
                            s_rt_kind[k] ? audio_chain_nice() : audio_prio_nice());
    }
    return NULL;
}
static void audio_rt_fallback_poll(void)   /* the mixer, every pass */
{
    static int done;
    if (!s_rt_xcpu || done) return;
    done = 1;
    fprintf(stderr, "[cellAudio] PS3_AUDIO_CHAIN_RT: SIGXCPU (a real-time audio thread ran past RLIMIT_RTTIME without "
            "blocking): every real-time audio thread back to SCHED_OTHER, then its nice level\n");
    pthread_t th;
    if (pthread_create(&th, NULL, audio_rt_fallback_thread, NULL) == 0) pthread_detach(th);
    else audio_rt_fallback_thread(NULL);
}
/* the mixer, every pass: boost the chain's threads found since the last pass (a RealtimeKit call each, once) */
static void audio_chain_poll(void)
{
    audio_rt_fallback_poll();
    if (__builtin_expect(atomic_load_explicit(&s_hold_rearm, memory_order_relaxed), 0) && atomic_exchange(&s_hold_rearm, 0)) {
        int n = 0;                               /* (au3) PS3_AUDIO_HOLD switched on live: find the writers again */
        mutex_lock(&s_audio_mutex);
        for (int p = 0; p < CELL_AUDIO_PORT_MAX; p++)
            if (s_ports[p].in_use && s_ports[p].running && s_ports[p].buffer) {
                audio_chain_arm(p, (u32)s_ports[p].port_addr, s_ports[p].buf_size); n++;
            }
        mutex_unlock(&s_audio_mutex);
        fprintf(stderr, "[cellAudio] PS3_AUDIO_HOLD: on, the writer search armed again on %d running port(s)\n", n);
    }
#if defined(AU2_DIAG)
    if (s_au2_on == 1 && audio_chain_mode())
        for (int k = 0; k < 4; k++) { const int t = atomic_load(&s_au2_watch[k]); if (t) audio_chain_add(t, "the title's audio writer (port 0, diag watch)"); }
#endif
    audio_chain_unhook_if_done();
    const int n = atomic_load(&s_chain_n);
    while (s_chain_done < n && s_chain_done < CHAIN_MAX) {
        const long tid = atomic_load(&s_chain_tid[s_chain_done]);
        if (!tid) break;                         /* being filled */
        char what[96], comm[24] = { 0 }, p[64];
        snprintf(p, sizeof p, "/proc/self/task/%ld/comm", tid);
        FILE* f = fopen(p, "r");
        if (f) { if (!fgets(comm, sizeof comm, f)) comm[0] = 0; fclose(f); comm[strcspn(comm, "\n")] = 0; }
        snprintf(what, sizeof what, "%s [%s]", s_chain_what[s_chain_done], comm[0] ? comm : "gone");
        if (comm[0]) {
            const int rt = audio_chain_mode() == 1 && audio_chain_rt() && !s_rt_off;   /* (au3) PS3_AUDIO_CHAIN_RT */
            if (rt) audio_rt_handler_once();
            audio_prio_boost_as(tid, what, rt ? 3 : audio_chain_mode(), rt ? "PS3_AUDIO_CHAIN_RT" : "PS3_AUDIO_CHAIN_PRIO",
                                audio_chain_nice());
        }
        s_chain_done++;
    }
}

/* (au3) PS3_AUDIO_HOLD=<n> (2026-11-30, docs/AUDIO_TIMING.md section 7; default 0 = off: exactly as before). The safety
 * net for the title's late blocks when its audio chain can't keep up (a lower TDP, the heaviest fights): the mixer keeps
 * n more blocks queued for the device (n x 5.33 ms more latency), and when the block it would consume next on a watched
 * port (one whose SPU writer the PUT hook found: Wwise's port 0) has not been written since it was last consumed, it
 * waits for it instead of playing the cleared block: the device plays from the queue meanwhile, the port's read index
 * (the title's audio clock) stops, and nothing is lost. When the block lands the mixer goes on and refills the queue
 * from what the title has written ahead. The wait ends at the latest when the queue is down to two device buffers
 * (the floor, 10.7 ms): then the block is consumed as before (a "title gap" as today), and the mixer does not wait for
 * that port again until it has written a block (a writer that stopped, a load, is waited for once). So a title late by
 * up to (n + 2) blocks is not heard; the samples are the same, only later. A PPU-written port (a movie's Bink sound) is
 * never waited for, and while one plays sound the mixer waits for nobody (it would stop with the watched one: a
 * movie's audio clock). The cost: the PUT hook stays in for the whole
 * run (each SPU PUT: one more call and a range test against the watched ring). Counted in the 10 s line: "held" = waits
 * that ended with the block written (their longest and their sum), "held to the floor" = waits that ran out. */
/* The size, live (the menu's Audio page, "Sound buffer": ps3_setting_register below; fx_set -> audio_hold_apply).
 * Unset = AUDIO_HOLD_DEFAULT; "0" = off. The ring is watched (the PUT hook kept in) from the port's start when the
 * buffer is on then; switched on later, the mixer arms the writer search again and the watch begins at the writer's
 * next PUT (its first blocks after that are taken as written: a writer that stopped). Switched off, the mixer stops
 * waiting and keeps no extra blocks at once; the watch stays (one range test a PUT) so that on again is immediate. */
#ifndef AUDIO_HOLD_DEFAULT
#define AUDIO_HOLD_DEFAULT 4
#endif
static _Atomic int s_hold_live = -1;
static int audio_hold_parse(const char* e)
{
    const int x = (e && *e) ? atoi(e) : AUDIO_HOLD_DEFAULT;
    return x < 0 ? 0 : x > 16 ? 16 : x;
}
static int audio_hold_n(void)
{
    int v = atomic_load_explicit(&s_hold_live, memory_order_relaxed);
    if (__builtin_expect(v < 0, 0)) {
        v = audio_hold_parse(getenv("PS3_AUDIO_HOLD"));
        int none = -1;
        if (!atomic_compare_exchange_strong(&s_hold_live, &none, v)) v = atomic_load(&s_hold_live);
    }
    return v;
}
static int audio_hold_apply(const char* value)   /* the menu's thread: live */
{
    const int was = audio_hold_n(), v = audio_hold_parse(value && *value ? value : NULL);
    atomic_store(&s_hold_live, v);
    if (v > 0 && !atomic_load(&s_hw_any)) atomic_store(&s_hold_rearm, 1);
    fprintf(stderr, "[cellAudio] PS3_AUDIO_HOLD: %d -> %d block(s) (+%.1f ms), live\n", was, v, v * 256.0 / 48.0);
    return 1;
}
int cellAudio_hold_blocks(void) { return audio_hold_n(); }   /* the menu's row */
static int at_hold_on(void) { return audio_hold_n() > 0; }
static void audio_hold_cleared(int p, u32 blk)
{
    if (blk < HOLD_BLK_MAX && atomic_load_explicit(&s_hw_on[p], memory_order_relaxed))
        atomic_store_explicit(&s_hw_written[p][blk], 0, memory_order_relaxed);
}
/* (au4) PS3_AUDIO_HOLD_PAD (2026-11-30, docs/AUDIO_TIMING.md section 8; default 1 = on with the buffer; 0 = hd13's
 * give-up, exactly). hd13's wait gave up at the floor: it consumed the late block unwritten, and since the port then
 * counted as stalled, the mixer refilled the queue at once (from 2 device buffers to 4 + n blocks) by consuming n + 2
 * more unwritten blocks in ~1 ms. That moved the read index past the frame the title was still rendering, so the title's
 * frame landed in slots the reader had just left: they came round again only one ring later. Every give-up cost exactly
 * one ring, 16 blocks of silence (85.3 ms), not the 1-2 late blocks (measured: section 8). With the pad, at the floor
 * the mixer keeps the port's read index where it is, sends no block event, and feeds the device one device buffer of
 * silence whenever the queue is down to the floor; when the block lands, play goes on from it. A late title then costs
 * only its lateness beyond the buffer. The wait has a limit (PS3_AUDIO_HOLD_PAD_MS, default AUDIO_HOLD_PAD_MS_DEFAULT,
 * from the wait's start) so that a writer that stopped (a load, a pause) never holds the title's audio clock longer:
 * after it the port counts as stalled (as before) and its unwritten blocks are consumed at the device's pace only, one
 * whenever the queue is down to the floor, never in a burst (what the PS3's own reader does). Counted in the 10 s line:
 * "padded N (M ms of silence, longest X ms), resynced K" (K = waits that hit the limit). */
#ifndef AUDIO_HOLD_PAD_MS_DEFAULT
#define AUDIO_HOLD_PAD_MS_DEFAULT 200
#endif
static int audio_hold_pad_on(void)   /* 0 = hd13's give-up, 1 = the pad (default), 2 = a test arm: hd13's give-up at the
                                        * floor without the burst (the unwritten blocks after it at the device's pace) */
{
    static int v = -1;
    if (v < 0) { const char* e = getenv("PS3_AUDIO_HOLD_PAD"); const int x = (e && *e) ? atoi(e) : 1; v = x < 0 ? 0 : x > 2 ? 2 : x; }
    return v;
}
static double audio_hold_pad_limit_ms(void)
{
    static double v = -1.0;
    if (v < 0) {
        const char* e = getenv("PS3_AUDIO_HOLD_PAD_MS");
        const double x = (e && *e) ? atof(e) : (double)AUDIO_HOLD_PAD_MS_DEFAULT;
        v = x < 20.0 ? 20.0 : x > 5000.0 ? 5000.0 : x;
    }
    return v;
}
static int at_hold_pad_on(void) { return audio_hold_pad_on() && audio_hold_n() > 0; }
/* the mixer, before it mixes a block: 1 = wait (a watched port's next block is not written yet and the queue is above
 * the floor), 2 = (au4) feed the device one device buffer of silence and wait (the queue is at the floor) */
static double s_hold_t0 = -1.0;                 /* the current wait's start (ms), -1 = none */
static int s_hold_stalled;                      /* a wait ran out: the writer stopped (a load); not waited for again until it writes */
static int s_hold_padding;                      /* (au4) the current wait reached the floor and pads */
static double s_hold_padded;                    /* (au4) the silence the current wait fed (ms) */
/* (au4) the mixer, for each consumed block (before the clear): the delay of a watched port's written block = its
 * landing (the PUT that set its mark) to now + the device queue in front of it; AU4_DIAG's line */
static void audio_hold_consumed(int p, u32 blk, u64 ridx, const float* src, u32 n)
{
    if (blk >= HOLD_BLK_MAX || !atomic_load_explicit(&s_hw_on[p], memory_order_relaxed)) return;
    const int w = atomic_load_explicit(&s_hw_written[p][blk], memory_order_acquire);
    if (w) {
        const uint64_t tp = atomic_load_explicit(&s_hw_tput[p][blk], memory_order_relaxed);
        if (tp) {
            const double d = (double)(audio_hold_ns() - tp) / 1e6 + (double)s_mix_queued / 48.0;
            s_at_win.dly_n++; s_at_win.dly_sum += d;
            if (d > s_at_win.dly_max) s_at_win.dly_max = d;
        }
    }
#if defined(AU4_DIAG)
    au4_push('C', p, ridx, blk, (uint64_t)(w ? 1 : 0) | (at_block_silent(src, n) ? 2u : 0u) | (s_hold_stalled ? 4u : 0u), s_mix_queued);
#else
    (void)ridx; (void)src; (void)n;
#endif
}
static inline u64 au4_r0(void) { return s_ports[0].read_index; }   /* (au4) the diag's lines: port 0's read index */
static int audio_hold_wait(u32 queued, double t)
{
    int late = 0, other = 0;
    if (atomic_load_explicit(&s_hw_any, memory_order_relaxed)) {
        for (int p = 0; p < CELL_AUDIO_PORT_MAX; p++) {
            const AudioPortSlot* port = &s_ports[p];
            if (!port->running || !port->buffer || !port->param.nBlock) continue;
            const u32 b = (u32)(port->read_index % port->param.nBlock);
            if (atomic_load_explicit(&s_hw_on[p], memory_order_relaxed)) {
                if (b < HOLD_BLK_MAX && !atomic_load_explicit(&s_hw_written[p][b], memory_order_acquire)) late = 1;
            } else if (!other) {                 /* an unwatched port (a movie's Bink sound) playing sound now: never stop it */
                const u32 n = CELL_AUDIO_BLOCK_SAMPLES * (u32)port->param.nChannel;
                other = !at_block_silent(port->buffer + b * n, n);
            }
        }
    }
    const u32 floor = 2u * audio_device_frames();
    if (!audio_hold_pad_on()) {                  /* PS3_AUDIO_HOLD_PAD=0: hd13's wait, exactly */
        if (!late) s_hold_stalled = 0;
        if (late && !other && !s_hold_stalled && queued > floor) {
            if (s_hold_t0 < 0) { s_hold_t0 = t; au4_push('W', 0, au4_r0(), queued, 0, 0); }
            return 1;
        }
        if (s_hold_t0 >= 0) {                    /* a wait ends: the block came, the floor, or another port's sound */
            const double d = t - s_hold_t0;
            if (late) { s_at_win.hold_floor++; s_hold_stalled = 1; } else s_at_win.holds++;
            s_at_win.hold_ms += d;
            if (d > s_at_win.hold_max) s_at_win.hold_max = d;
            au4_push('E', late ? (other ? 3 : 2) : 1, au4_r0(), (uint64_t)(d * 1000.0), 0, 0);
            s_hold_t0 = -1.0;
        }
        return 0;
    }
    /* (au4) PS3_AUDIO_HOLD_PAD=1 (=2: the test arm, the give-up without the burst) */
    const int mode = audio_hold_pad_on();
    if (!late) s_hold_stalled = 0;
    if (late && !other && !s_hold_stalled) {
        if (s_hold_t0 < 0) { s_hold_t0 = t; au4_push('W', 0, au4_r0(), queued, 0, 0); }
        if (t - s_hold_t0 < audio_hold_pad_limit_ms()) {
            if (queued > floor) return 1;        /* the device plays from the queue */
            if (mode == 1) {
                if (!s_hold_padding) { s_hold_padding = 1; s_at_win.hold_floor++; au4_push('F', 0, au4_r0(), queued, 0, 0); }
                return 2;                        /* the floor: one device buffer of silence, the read index kept */
            }
            s_at_win.hold_floor++;               /* mode 2: give up at the floor (no resync count) */
        } else if (!other) s_at_win.resyncs++;   /* the limit */
    }
    if (s_hold_t0 >= 0) {                        /* a wait ends: the block came, the floor (mode 2), the limit, another port's sound */
        const double d = t - s_hold_t0;
        if (late) s_hold_stalled = 1; else s_at_win.holds++;
        s_at_win.hold_ms += d;
        if (d > s_at_win.hold_max) s_at_win.hold_max = d;
        if (s_hold_padding) { s_at_win.pads++; if (s_hold_padded > s_at_win.pad_max) s_at_win.pad_max = s_hold_padded; }
        au4_push('E', late ? (other ? 3 : 2) : 1, au4_r0(), (uint64_t)(d * 1000.0), 0, 0);
        s_hold_t0 = -1.0; s_hold_padding = 0; s_hold_padded = 0.0;
    }
    /* after the limit (a writer that stopped): its unwritten blocks at the device's pace, never a burst through them */
    if (late && s_hold_stalled && !other && queued > floor) return 1;
    return 0;
}
/* (au4) the mixer: the wait is over without a block (the buffer switched off): no wait, no padding left over */
static void audio_hold_reset(void)
{
    if (s_hold_padding) { s_at_win.pads++; if (s_hold_padded > s_at_win.pad_max) s_at_win.pad_max = s_hold_padded; }
    s_hold_t0 = -1.0; s_hold_padding = 0; s_hold_padded = 0.0;
}
/* (st1) PS3_AUDIO_HOLD_STRETCH (2026-11-30, docs/AUDIO_TIMING.md section 11; default AUDIO_STRETCH_DEFAULT = 0 = the pad
 * alone, exactly as before; 1 = on with the sound buffer). Measured at the 10 W stand-in it did not clearly beat the pad
 * alone (the heavy windows' deficit is 10-15 %, the stretch adds ~1 % of the time), so it is off by default. The pad
 * pays a late title with silence; the stretch pays it first with slightly slower sound. Before the mixer mixes a block it takes the slack: the time before a pad would be needed if the title wrote
 * nothing more = (the device queue - the floor) / 256 + the title's lead (its written blocks from the reader's slot on,
 * the PUT hook's marks), in blocks. Below PS3_AUDIO_HOLD_STRETCH_LO blocks (default AUDIO_STRETCH_LO_DEFAULT) the ratio r
 * rises from 1 towards PS3_AUDIO_HOLD_STRETCH_MAX (default AUDIO_STRETCH_MAX_DEFAULT), reaching it at half that slack; it
 * stays up until the slack is above PS3_AUDIO_HOLD_STRETCH_HI (default AUDIO_STRETCH_HI_DEFAULT), then falls back to 1
 * over 4 blocks. At r > 1 the mixed block goes through the stretcher (audio_stretch.h: WSOLA in its sparse form, the
 * pitch kept), which now and then plays a block 2.7-13.3 ms longer: each consumed block still moves the read index by
 * one, so the port is read at the device's rate / r and the title's writer gets that much more time. A splice never
 * takes the device queue above where a plain block could (target + one block), and no samples are held back, so the
 * delay stays bounded as before. No stretch while another port has sound (a movie's Bink sound keeps its sync), on an
 * unwritten block, for a writer that stopped, or with the buffer Off (Off = hd12's reader exactly); the pad stays the
 * fall-back, and a pad breaks the stretcher's history (no splice reaches back across the silence). At r = 1 the block
 * goes to the device exactly as before (the stretcher only copies it into its history). The 10 s line: "stretched N
 * blocks (r mean / max), S splices (+M ms), X us a block (max Y)". PS3_AUDIO_WAV_PRESTRETCH=<file>: what the device would
 * have got without the stretch (AUDIO_WAV's format, pads included): with no splice the two files are the same. */
#include "audio_stretch.h"
#ifndef AUDIO_STRETCH_DEFAULT
#define AUDIO_STRETCH_DEFAULT 0
#endif
#ifndef AUDIO_STRETCH_MAX_DEFAULT
#define AUDIO_STRETCH_MAX_DEFAULT 1.04
#endif
#ifndef AUDIO_STRETCH_LO_DEFAULT
#define AUDIO_STRETCH_LO_DEFAULT 8.0
#endif
#ifndef AUDIO_STRETCH_HI_DEFAULT
#define AUDIO_STRETCH_HI_DEFAULT 12.0
#endif
static ast_state s_ast;
static float s_ast_out[AST_OUT_MAX * 2];
static double s_st_r = 1.0;                     /* the ratio now */
static int s_st_live;                           /* the stretcher holds a history (on, with a watched port) */
static unsigned long long s_st_extra;           /* frames the splices added in all (the mixer's wall-clock bound) */
static double audio_env_num(const char* name, double def, double lo, double hi)
{
    const char* e = getenv(name);
    const double x = (e && *e) ? atof(e) : def;
    return x < lo ? lo : x > hi ? hi : x;
}
static int audio_stretch_mode(void)
{
    static int v = -1;
    if (v < 0) { const char* e = getenv("PS3_AUDIO_HOLD_STRETCH"); v = (e && *e) ? (atoi(e) > 0) : (AUDIO_STRETCH_DEFAULT > 0); }
    return v;
}
static double audio_stretch_max(void)
{
    static double v = -1.0;
    if (v < 0) v = audio_env_num("PS3_AUDIO_HOLD_STRETCH_MAX", AUDIO_STRETCH_MAX_DEFAULT, 1.0, 1.10);
    return v;
}
static double audio_stretch_lo(void)
{
    static double v = -1.0;
    if (v < 0) v = audio_env_num("PS3_AUDIO_HOLD_STRETCH_LO", AUDIO_STRETCH_LO_DEFAULT, 0.0, 32.0);
    return v;
}
static double audio_stretch_hi(void)
{
    static double v = -1.0;
    if (v < 0) v = audio_env_num("PS3_AUDIO_HOLD_STRETCH_HI", AUDIO_STRETCH_HI_DEFAULT, audio_stretch_lo(), 48.0);
    return v;
}
static int at_stretch_on(void) { return audio_stretch_mode() && audio_hold_n() > 0; }
/* (st1) PS3_AUDIO_HOLD_STRETCH_AB=1 / 2 (bench only, default 0): the stretch only in every other 10 s window of the late-audio
 * lines (1: the odd windows, 2: the even ones), each line saying "A/B window N on|off": a within-run comparison (the run's own
 * load on both sides), the two phases across runs balancing the scene's timeline */
static int audio_stretch_ab(void)
{
    static int v = -1;
    if (v < 0) { const char* e = getenv("PS3_AUDIO_HOLD_STRETCH_AB"); const int x = (e && *e) ? atoi(e) : 0; v = x == 1 || x == 2 ? x : 0; }
    return v;
}
static int audio_stretch_ab_on(void) { const int ab = audio_stretch_ab(); return !ab || (int)(s_at_win_idx & 1u) == (ab == 1); }
/* the mixer, before the mix: the watched ports' written blocks from the reader's slot on (the fewest); -1 = none watched */
static int audio_stretch_lead(void)
{
    int lead = -1;
    if (!atomic_load_explicit(&s_hw_any, memory_order_relaxed)) return -1;
    for (int p = 0; p < CELL_AUDIO_PORT_MAX; p++) {
        if (!atomic_load_explicit(&s_hw_on[p], memory_order_relaxed)) continue;
        const AudioPortSlot* port = &s_ports[p];
        const u32 nb = (u32)port->param.nBlock;
        if (!port->running || !port->buffer || !nb || nb > HOLD_BLK_MAX) continue;
        const u32 b = (u32)(port->read_index % nb);
        int n = 0;
        while (n < (int)nb && atomic_load_explicit(&s_hw_written[p][(b + (u32)n) % nb], memory_order_acquire)) n++;
        if (lead < 0 || n < lead) lead = n;
    }
    return lead;
}
/* a pad (silence fed at the floor): the output broke */
static void audio_stretch_break(void) { ast_break(&s_ast); }
/* the mixer, after the mix: r from the slack, then the block out (stretched or as it is); returns the frames queued */
static u32 audio_stretch_submit(int lead, u32 queued, u32 target)
{
    if (lead < 0 || !at_stretch_on() || !audio_stretch_ab_on()) {   /* off (or nothing watched, or the bench's A/B off window) */
        if (s_st_live) { ast_init(&s_ast); s_st_r = 1.0; s_st_live = 0; }
        audio_submit_mix();
        return CELL_AUDIO_BLOCK_SAMPLES;
    }
    if (!s_st_live) { ast_init(&s_ast); s_st_r = 1.0; s_st_live = 1; }
    const double rmax = audio_stretch_max(), lo = audio_stretch_lo(), hi = audio_stretch_hi();
    const double slack = ((double)queued - 2.0 * audio_device_frames()) / CELL_AUDIO_BLOCK_SAMPLES + lead;
    int other = 0;
    for (int p = 0; p < CELL_AUDIO_PORT_MAX; p++)
        if (((s_mix_sound_mask >> p) & 1u) && !atomic_load_explicit(&s_hw_on[p], memory_order_relaxed)) { other = 1; break; }
    if (other) s_at_win.st_other++;
    if (other || lead == 0 || s_hold_stalled || rmax <= 1.0) s_st_r = 1.0;   /* a movie's sound, an unwritten block, a stopped writer */
    else {
        const double full = lo * 0.5;            /* r = the maximum at half the threshold's slack and below */
        double rt = 1.0;
        if (slack < lo) rt = slack <= full ? rmax : 1.0 + (rmax - 1.0) * (lo - slack) / (lo - full);
        if (rt > s_st_r) s_st_r = rt;
        else if (slack > hi) { s_st_r -= (rmax - 1.0) / 4.0; if (s_st_r < 1.0 + 1e-9) s_st_r = 1.0; }
    }
    if (s_st_r <= 1.0) {                         /* a bypass: the history only */
        ast_block(&s_ast, s_mix_buffer, s_ast_out, 1.0, 0, rmax);
        audio_submit_mix();
        return CELL_AUDIO_BLOCK_SAMPLES;
    }
    const uint64_t t0 = audio_hold_ns();
    const u32 room = target > queued + 1u ? target - queued - 1u : 0u;
    const unsigned L = ast_block(&s_ast, s_mix_buffer, s_ast_out, s_st_r, room, rmax);
    const double us = (double)(audio_hold_ns() - t0) / 1000.0;
    s_at_win.st_blocks++; s_at_win.st_rsum += s_st_r;
    if (s_st_r > s_at_win.st_rmax) s_at_win.st_rmax = s_st_r;
    s_at_win.st_us_sum += us;
    if (us > s_at_win.st_us_max) s_at_win.st_us_max = us;
    if (L) {
        s_at_win.st_splices++; s_at_win.st_add_ms += L / 48.0; s_st_extra += L;
        audio_submit_frames(s_ast_out, CELL_AUDIO_BLOCK_SAMPLES + L);
        return CELL_AUDIO_BLOCK_SAMPLES + L;
    }
    audio_submit_mix();
    return CELL_AUDIO_BLOCK_SAMPLES;
}
#else
static void audio_prio_sdl_threads(void) {}
void cellAudio_note_ppu_thread(const char* name) { (void)name; }
#define audio_chain_poll() ((void)0)
#endif
#if !defined(__linux__)
static int at_hold_on(void) { return 0; }
static int at_hold_pad_on(void) { return 0; }
static int at_stretch_on(void) { return 0; }   /* (st1) PS3_AUDIO_HOLD_STRETCH is the Linux / SDL mixer's */
static int audio_stretch_ab(void) { return 0; }
static int audio_stretch_lead(void) { return -1; }
static void audio_stretch_break(void) {}
static u32 audio_stretch_submit(int lead, u32 queued, u32 target) { (void)lead; (void)queued; (void)target; audio_submit_mix(); return CELL_AUDIO_BLOCK_SAMPLES; }
static unsigned long long s_st_extra;
int cellAudio_hold_blocks(void) { return 0; }   /* (au3) PS3_AUDIO_HOLD is the Linux / SDL mixer's */
#endif

static double at_now_ms(void)
{
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

static void* audio_mix_thread_func(void* arg)
{
    (void)arg;
    printf("[cellAudio] Mixing thread started\n");
#if defined(__linux__)
    prctl(PR_SET_NAME, "ps3-audio", 0, 0, 0);   /* (bx1) for profilers and the bench's monitors */
    au4_init();                                  /* (au4) AU4_DIAG builds only */
    audio_prio_boost((long)syscall(SYS_gettid), "the mixer ps3-audio");
#endif
    audio_prio_sdl_threads();
    audio_chain_poll();

    /* Pace by what the device has actually consumed. The old loop mixed a
     * block and then slept a fixed 2-5 ms -- with a block being 256 samples
     * (5.33 ms at 48 kHz) that ran the guest's audio clock up to ~2.6x faster
     * than real time whenever the queue was short, so the title's producers
     * fell behind and the output was chopped garbage. Keep ~4 blocks
     * (~21 ms) queued: mix only when the device has drained below that. */
    /* Also never run ahead of the wall clock by more than those ~4 blocks:
     * with no host device (or one that swallows samples) the queue reads 0
     * forever and the device bound alone would spin. */
    struct timespec t0; clock_gettime(CLOCK_MONOTONIC, &t0);
    unsigned long long mixed = 0;
    /* (bx1) late-audio counters, host side */
    double at_prev = -1.0, at_pull = -1.0, at_next_scan = 0.0;
    u32 at_expect = 0;
    int at_empty = 0, at_empty_since_pull = 0;
    at_tick(at_now_ms() / 1000.0, 0);
    while (s_mix_thread_running) {
        struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
        unsigned long long el_us = (unsigned long long)(now.tv_sec - t0.tv_sec) * 1000000ull
                                 + (unsigned long long)((now.tv_nsec - t0.tv_nsec) / 1000);
        unsigned long long ahead_us = (mixed * CELL_AUDIO_BLOCK_SAMPLES + s_st_extra) * 1000000ull / 48000ull;   /* (st1) + the splices */
        const u32 queued = audio_backend_queued_samples();
        {
            const double t = (double)now.tv_sec * 1000.0 + (double)now.tv_nsec / 1e6;
            const int warm = mixed > 64 && s_sdl_stream != NULL;   /* (mg64) SDL3 */
            if (warm && at_prev >= 0 && t - at_prev > AT_LATE_MS) {
                s_at_win.wake_late++;
                if (t - at_prev > s_at_win.wake_max) s_at_win.wake_max = t - at_prev;
            }
            at_prev = t;
            if (queued < at_expect) {                     /* the device took some */
                /* two device buffers (10.7 ms at 256 frames): PipeWire wakes the device's thread once a quantum and
                 * needs its buffer before the next cycle starts, so a pull two quanta after the last one is an xrun.
                 * Calibrated on the opening against pw-top's ERR (bx1, docs/AUDIO_TIMING.md): 1.75 buffers counted
                 * late wakes inside a cycle too (40 vs 8 xruns), 2 buffers + 1 ms missed most (1 vs 5). */
                const double late = audio_device_frames() * 2.0 / 48.0;
                if (warm && at_pull >= 0 && !at_empty_since_pull && t - at_pull > late) {
                    s_at_win.pull_late++;
                    if (t - at_pull > s_at_win.pull_max) s_at_win.pull_max = t - at_pull;
                }
                at_pull = t; at_empty_since_pull = 0;
            }
            if (queued == 0) {
                if (warm && !at_empty) s_at_win.empty++;
                at_empty = 1; at_empty_since_pull = 1;
            } else at_empty = 0;
            at_expect = queued;
            audio_chain_poll();                           /* (au2) PS3_AUDIO_CHAIN_PRIO: threads found since */
            if (t >= at_next_scan) {                      /* the window's line; a new SDL device thread */
                if (at_next_scan > 0) audio_prio_sdl_threads();
                at_next_scan = t + AT_SUMMARY_S * 1000.0;
            }
            at_tick(t / 1000.0, 0);
        }
        const u32 target = audio_queue_target() + (u32)audio_hold_n() * CELL_AUDIO_BLOCK_SAMPLES;   /* (au3) + the hold's */
        if (queued >= target ||
            ahead_us > el_us + (unsigned long long)target * 1000000ull / 48000ull) {
            usleep(1000);
            continue;
        }
        if (!audio_hold_n()) audio_hold_reset();          /* (au3) switched off during a wait */
        else {
            const int hw = audio_hold_wait(queued, (double)now.tv_sec * 1000.0 + (double)now.tv_nsec / 1e6);
            if (hw == 2) {                                /* (au4) PS3_AUDIO_HOLD_PAD: the floor; one device buffer of silence */
                for (u32 k = 0; k < audio_device_frames(); k += CELL_AUDIO_BLOCK_SAMPLES) {
                    memset(s_mix_buffer, 0, sizeof(s_mix_buffer));
                    audio_tap_prestretch(s_mix_buffer, CELL_AUDIO_BLOCK_SAMPLES);   /* (st1) */
                    audio_submit_mix();                   /* (no port consumed, no read index moved, no block event) */
                    at_expect += CELL_AUDIO_BLOCK_SAMPLES;
                    mixed++;
                }
                audio_stretch_break();                    /* (st1) no splice reaches back across the silence */
                s_hold_padded += audio_device_frames() / 48.0;
                s_at_win.pad_ms += audio_device_frames() / 48.0;
                au4_push('D', 0, au4_r0(), queued, 0, 0);
            }
            if (hw) {
                usleep(1000);                             /* (au3) PS3_AUDIO_HOLD: the title's block is not there yet */
                continue;
            }
        }
        s_mix_queued = queued;                            /* (au4) the delay's queue part */
        const int st_lead = at_stretch_on() ? audio_stretch_lead() : -1;   /* (st1) before the mix consumes the block */
        mixed++;
        audio_mix_one_block();
        audio_tap_prestretch(s_mix_buffer, CELL_AUDIO_BLOCK_SAMPLES);       /* (st1) */
        at_expect += audio_stretch_submit(st_lead, queued, target);        /* (st1) the block, or the stretched block */
        audio_notify_event_queues();
    }
    at_tick(at_now_ms() / 1000.0, 1);

    printf("[cellAudio] Mixing thread stopped\n");
    return NULL;
}
#endif

static int audio_start_mix_thread(void)
{
    s_mix_thread_running = 1;

#ifdef _WIN32
    s_mix_thread = (HANDLE)_beginthreadex(NULL, 0, audio_mix_thread_func,
                                           NULL, 0, NULL);
    if (!s_mix_thread) {
        s_mix_thread_running = 0;
        return -1;
    }
#else
    if (pthread_create(&s_mix_thread, NULL, audio_mix_thread_func, NULL) != 0) {
        s_mix_thread_running = 0;
        return -1;
    }
    s_mix_thread_live = 1;
#endif
    return 0;
}

static void audio_stop_mix_thread(void)
{
    s_mix_thread_running = 0;
#ifdef _WIN32
    if (s_mix_thread) {
        WaitForSingleObject(s_mix_thread, 2000);
        CloseHandle(s_mix_thread);
        s_mix_thread = NULL;
    }
#else
    /* Same guard. Init leaves s_audio_initialized set even when the mixing
     * thread failed to start ("continuing silently" -- a title without audio
     * still runs), so Quit reaches here with s_mix_thread never assigned.
     * pthread_t has no null value to test, and joining an unset one, or
     * joining the same one twice, is undefined rather than an error the way
     * WaitForSingleObject on a null HANDLE is. */
    if (s_mix_thread_live) {
        pthread_join(s_mix_thread, NULL);
        s_mix_thread_live = 0;
    }
#endif
}

/* ---------------------------------------------------------------------------
 * API implementations
 * -----------------------------------------------------------------------*/

s32 cellAudioInit(void)
{
    /* PS3_NO_AUDIO=1: report that the audio library is unavailable. Middleware
     * that drives its mixer through SPU jobs will otherwise block the whole boot
     * waiting on work we cannot yet complete; failing here lets a title take its
     * silent path and keep going. Diagnostic first, workaround second. */
    if (getenv("PS3_NO_AUDIO")) {
        printf("[cellAudio] PS3_NO_AUDIO -- reporting audio unavailable\n");
        return (s32)CELL_AUDIO_ERROR_NOT_INIT;
    }
    printf("[cellAudio] Init()\n");

    if (s_audio_initialized)
        return CELL_AUDIO_ERROR_ALREADY_INIT;

    memset(s_ports, 0, sizeof(s_ports));
    memset(s_notify_queues, 0, sizeof(s_notify_queues));
    mutex_init(&s_audio_mutex);
#if defined(__linux__)
    ps3_setting_register("PS3_AUDIO_HOLD", audio_hold_apply);   /* (au3) the menu's "Sound buffer", live */
    fprintf(stderr, "[cellAudio] PS3_AUDIO_HOLD=%d: %s\n", audio_hold_n(), audio_hold_n() > 0 ?
            "the sound buffer is on (the title's late blocks are waited for)" : "off");
    fprintf(stderr, "[cellAudio] PS3_AUDIO_HOLD_PAD=%d: %s (limit %.0f ms)\n", audio_hold_pad_on(), audio_hold_pad_on() == 1 ?
            "at the buffer's floor the read index is kept and the device fed silence (a late title costs its lateness)" :
            audio_hold_pad_on() == 2 ? "test arm: at the buffer's floor the late block is given up, the unwritten blocks after it at the device's pace" :
            "at the buffer's floor the late block is given up (hd13)", audio_hold_pad_limit_ms());
    fprintf(stderr, "[cellAudio] PS3_AUDIO_HOLD_STRETCH=%d: %s (max r %.3f, from %.1f blocks of slack down, back to 1 above %.1f)\n",
            audio_stretch_mode(), audio_stretch_mode() ? "with the buffer on, a late title's blocks are played up to that much longer"
            " (the pitch kept) before the pad's silence" : "off (the pad alone)", audio_stretch_max(), audio_stretch_lo(), audio_stretch_hi());
#endif

    if (audio_backend_init() < 0) {
        printf("[cellAudio] WARNING: Audio backend init failed, continuing silently\n");
        /* Don't fail -- games should still run without audio */
    }


#ifdef _WIN32
    { LARGE_INTEGER f, c;
      QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c);
      s_audio_start_us = (u64)(c.QuadPart / f.QuadPart) * 1000000ULL +
          (u64)(c.QuadPart % f.QuadPart) * 1000000ULL / (u64)f.QuadPart; }
#else
    { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
      s_audio_start_us = (u64)ts.tv_sec * 1000000ULL + (u64)ts.tv_nsec / 1000ULL; }
#endif
    if (audio_start_mix_thread() < 0) {
        printf("[cellAudio] WARNING: Could not start mixing thread\n");
    }

    s_audio_initialized = 1;
    return CELL_OK;
}

s32 cellAudioQuit(void)
{
    printf("[cellAudio] Quit()\n");

    if (!s_audio_initialized)
        return CELL_AUDIO_ERROR_NOT_INIT;

    audio_stop_mix_thread();
    audio_backend_shutdown();
#if AUDIO_BACKEND_WASAPI
    wasapi_notify_stop();
#endif

    /* Port buffers live in the guest vm_base arena (bump-allocated, not host
     * malloc) -- just drop the references; never free() them. */
    for (int i = 0; i < CELL_AUDIO_PORT_MAX; i++) {
        s_ports[i].buffer = NULL;
        s_ports[i].in_use = 0;
        s_ports[i].running = 0;
    }

    mutex_destroy(&s_audio_mutex);
    s_audio_initialized = 0;
    return CELL_OK;
}

s32 cellAudioPortOpen(const CellAudioPortParam* param, u32* portNum)
{
    if (!s_audio_initialized)
        return CELL_AUDIO_ERROR_NOT_INIT;

    /* param / portNum are GUEST addresses; translate, and read the BE u64 param
     * fields via vm_read64 (a raw param->nChannel faults / is host-endian). */
    uint32_t param_ea   = (uint32_t)(uintptr_t)param;
    uint32_t portNum_ea = (uint32_t)(uintptr_t)portNum;
    if (!param_ea || !portNum_ea)
        return CELL_AUDIO_ERROR_PARAM;

    u64 nch  = vm_read64(param_ea + 0);   /* nChannel */
    u64 nblk = vm_read64(param_ea + 8);   /* nBlock   */
    printf("[cellAudio] PortOpen(nChannel=%llu, nBlock=%llu)\n",
           (unsigned long long)nch, (unsigned long long)nblk);

    if (nch != CELL_AUDIO_PORT_2CH && nch != CELL_AUDIO_PORT_8CH)
        return CELL_AUDIO_ERROR_PARAM;
    if (nblk != CELL_AUDIO_BLOCK_8 && nblk != CELL_AUDIO_BLOCK_16 && nblk != CELL_AUDIO_BLOCK_32)
        return CELL_AUDIO_ERROR_PARAM;

    mutex_lock(&s_audio_mutex);

    /* Find a free port slot */
    s32 found = -1;
    for (u32 i = 0; i < CELL_AUDIO_PORT_MAX; i++) {
        if (!s_ports[i].in_use) {
            found = (s32)i;
            break;
        }
    }

    if (found < 0) {
        mutex_unlock(&s_audio_mutex);
        return CELL_AUDIO_ERROR_PORT_FULL;
    }

    AudioPortSlot* port = &s_ports[found];
    port->in_use  = 1;
    port->running = 0;
    /* Store the decoded (host-endian) param values, not the raw BE guest bytes. */
    memset(&port->param, 0, sizeof(port->param));
    port->param.nChannel = nch;
    port->param.nBlock   = nblk;
    port->read_index  = 0;
    port->write_index = 0;

    /* Allocate the audio buffer in GUEST memory so portAddr/readIndexAddr are
     * real guest addresses (the game's mixer -- FMOD here -- writes PCM there
     * and validates them as 1 MB-aligned guest pointers; a host pointer trips
     * its "invalid parameter" check). Bump from a free main-memory window; the
     * host-side `buffer` is just the vm_base view of the same bytes. */
    u32 buf_samples = (u32)(nblk * CELL_AUDIO_BLOCK_SAMPLES * nch);
    port->buf_size = buf_samples * (u32)sizeof(float);

    /* Keep audio outside sys_memory (0x40000000..0x50000000), the HLE heap
     * (0x50000000..0x58000000), and sys_vm (0x60000000..0x70000000).
     * Reserve two 1-MB pages per port so reopening reuses its own storage. */
    u32 guest_buf = 0x58000000u + (u32)found * 0x200000u;
    u32 guest_ridx = guest_buf + 0x100000u;
    if (vm_commit(guest_buf, 0x200000u) != CELL_OK) {
        port->in_use = 0;
        mutex_unlock(&s_audio_mutex);
        return CELL_AUDIO_ERROR_AUDIOSYSTEM;
    }

    port->buffer = (float*)(vm_base + guest_buf);     /* host view of guest buffer */
    memset(port->buffer, 0, port->buf_size);
    vm_write64(guest_ridx, 0);                        /* read index counter (u64, see below) */

    port->port_addr     = guest_buf;
    port->read_idx_addr = guest_ridx;

    vm_write32(portNum_ea, (u32)found);   /* guest out-param */

    mutex_unlock(&s_audio_mutex);
    return CELL_OK;
}

s32 cellAudioPortClose(u32 portNum)
{
    printf("[cellAudio] PortClose(port=%u)\n", portNum);

    if (!s_audio_initialized)
        return CELL_AUDIO_ERROR_NOT_INIT;

    if (portNum >= CELL_AUDIO_PORT_MAX)
        return CELL_AUDIO_ERROR_PORT_NOT_OPEN;

    mutex_lock(&s_audio_mutex);

    if (!s_ports[portNum].in_use) {
        mutex_unlock(&s_audio_mutex);
        return CELL_AUDIO_ERROR_PORT_NOT_OPEN;
    }

    /* buffer points INTO the guest vm_base arena (reserved per port in PortOpen),
     * not a host malloc -- do NOT free() it (that corrupts the host heap).
     * The guest window is reclaimed wholesale when vm_base is released. */
    au2_disarm((int)portNum);   /* (au2) AU2_DIAG builds only */
    audio_chain_disarm((int)portNum);   /* (au2) PS3_AUDIO_CHAIN_PRIO */
    s_ports[portNum].buffer = NULL;

    s_ports[portNum].in_use  = 0;
    s_ports[portNum].running = 0;

    mutex_unlock(&s_audio_mutex);
    return CELL_OK;
}

s32 cellAudioPortStart(u32 portNum)
{
    printf("[cellAudio] PortStart(port=%u)\n", portNum);

    if (!s_audio_initialized)
        return CELL_AUDIO_ERROR_NOT_INIT;

    if (portNum >= CELL_AUDIO_PORT_MAX || !s_ports[portNum].in_use)
        return CELL_AUDIO_ERROR_PORT_NOT_OPEN;

    if (s_ports[portNum].running)
        return CELL_AUDIO_ERROR_PORT_ALREADY_RUN;

    mutex_lock(&s_audio_mutex);
    s_ports[portNum].running = 1;
    au2_arm((int)portNum, s_ports[portNum].buffer, s_ports[portNum].buf_size);   /* (au2) AU2_DIAG builds only */
    audio_chain_arm((int)portNum, (u32)s_ports[portNum].port_addr, s_ports[portNum].buf_size);   /* (au2) PS3_AUDIO_CHAIN_PRIO */
    mutex_unlock(&s_audio_mutex);

    return CELL_OK;
}

s32 cellAudioPortStop(u32 portNum)
{
    printf("[cellAudio] PortStop(port=%u)\n", portNum);

    if (!s_audio_initialized)
        return CELL_AUDIO_ERROR_NOT_INIT;

    if (portNum >= CELL_AUDIO_PORT_MAX || !s_ports[portNum].in_use)
        return CELL_AUDIO_ERROR_PORT_NOT_OPEN;

    if (!s_ports[portNum].running)
        return CELL_AUDIO_ERROR_PORT_NOT_RUN;

    mutex_lock(&s_audio_mutex);
    s_ports[portNum].running = 0;
    mutex_unlock(&s_audio_mutex);

    return CELL_OK;
}

s32 cellAudioGetPortBlockTag(u32 portNum, u64 blockNo, u64* tag)
{
    uint32_t tag_ea = (uint32_t)(uintptr_t)tag;
    if (!s_audio_initialized)
        return CELL_AUDIO_ERROR_NOT_INIT;
    if (portNum >= CELL_AUDIO_PORT_MAX)
        return CELL_AUDIO_ERROR_PARAM;
    if (!s_ports[portNum].in_use)
        return CELL_AUDIO_ERROR_PORT_NOT_OPEN;
    if (!tag_ea)
        return CELL_AUDIO_ERROR_PARAM;

    mutex_lock(&s_audio_mutex);
    AudioPortSlot* port = &s_ports[portNum];
    u64 nblk = port->param.nBlock ? port->param.nBlock : 1;
    if (blockNo >= nblk) {
        mutex_unlock(&s_audio_mutex);
        return CELL_AUDIO_ERROR_PARAM;
    }
    u64 t = port->read_index + blockNo - (port->read_index % nblk);
    if (blockNo < port->read_index % nblk) t += nblk;
    mutex_unlock(&s_audio_mutex);

    vm_write64(tag_ea, t);
    return CELL_OK;
}

s32 cellAudioGetPortTimestamp(u32 portNum, u64 tag, u64* stamp)
{
    uint32_t stamp_ea = (uint32_t)(uintptr_t)stamp;
    if (!s_audio_initialized)
        return CELL_AUDIO_ERROR_NOT_INIT;
    if (portNum >= CELL_AUDIO_PORT_MAX)
        return CELL_AUDIO_ERROR_PARAM;
    if (!s_ports[portNum].in_use)
        return CELL_AUDIO_ERROR_PORT_NOT_OPEN;
    if (!stamp_ea)
        return CELL_AUDIO_ERROR_PARAM;

    mutex_lock(&s_audio_mutex);
    u64 global_counter = s_ports[portNum].read_index;
    mutex_unlock(&s_audio_mutex);
    if (tag > global_counter)
        return CELL_AUDIO_ERROR_TAG_NOT_FOUND;

    u64 t = s_audio_start_us + tag * 256000000ULL / 48000ULL;
    vm_write64(stamp_ea, t);
    return CELL_OK;
}

/* cellAudioCreateNotifyEventQueue(sys_event_queue_t* id, u64* key)
 *
 * Creates the queue the game will block on for audio-period events, and
 * registers it for notification in one step -- the game never calls
 * SetNotifyEventQueue for this one.
 *
 * This was missing entirely. YDKJ imports it, got the unimplemented-NID path,
 * and then blocked on an id nothing had created: sys_event_queue_receive
 * answered CELL_ESRCH every time and the title logged 1.7 MILLION
 * "ERROR - LIBAUDIO DROPOUT" lines in a 60 s run.
 *
 * Both params are GUEST addresses and both are big-endian out-values; the id
 * is 32-bit and the key 64-bit, so they cannot be written with a plain store. */
s32 cellAudioCreateNotifyEventQueue(u32* id, u64* key)
{
    uint32_t id_ea  = (uint32_t)(uintptr_t)id;
    uint32_t key_ea = (uint32_t)(uintptr_t)key;

    printf("[cellAudio] CreateNotifyEventQueue(id_ea=0x%08X key_ea=0x%08X)\n",
           id_ea, key_ea);

    if (!s_audio_initialized)
        return CELL_AUDIO_ERROR_NOT_INIT;
    if (!id_ea || !key_ea)
        return CELL_AUDIO_ERROR_PARAM;

    /* A distinct key per queue: the notify path resolves queues BY KEY, and the
     * game creates its other queues with key 0, so reusing 0 here would make
     * find_queue_by_key ambiguous and post audio events to whichever matched. */
    static uint64_t s_next_key = 0x8000000000000001ull;
    uint64_t k = s_next_key++;

    uint32_t qid = sys_event_queue_create_direct(k, 8);
    if (!qid)
        return CELL_AUDIO_ERROR_EVENT_QUEUE;

    mutex_lock(&s_audio_mutex);
    int slot = -1;
    for (int i = 0; i < CELL_AUDIO_MAX_NOTIFY_EVENT_QUEUES; i++) {
        if (!s_notify_queues[i].in_use) { slot = i; break; }
    }
    if (slot < 0) { mutex_unlock(&s_audio_mutex); return CELL_AUDIO_ERROR_PARAM; }
    s_notify_queues[slot].in_use = 1;
    s_notify_queues[slot].key    = k;
    mutex_unlock(&s_audio_mutex);

    vm_write32(id_ea, qid);
    vm_write64(key_ea, k);
    printf("[cellAudio] CreateNotifyEventQueue -> id=%u key=0x%llX\n",
           qid, (unsigned long long)k);
    return CELL_OK;
}

s32 cellAudioSetNotifyEventQueue(u64 key)
{
    printf("[cellAudio] SetNotifyEventQueue(key=0x%llX)\n",
           (unsigned long long)key);

    if (!s_audio_initialized)
        return CELL_AUDIO_ERROR_NOT_INIT;

    mutex_lock(&s_audio_mutex);

    for (int i = 0; i < CELL_AUDIO_MAX_NOTIFY_EVENT_QUEUES; i++) {
        if (!s_notify_queues[i].in_use) {
            s_notify_queues[i].in_use = 1;
            s_notify_queues[i].key = key;
            mutex_unlock(&s_audio_mutex);
            return CELL_OK;
        }
    }

    mutex_unlock(&s_audio_mutex);
    return CELL_AUDIO_ERROR_PARAM; /* no free slots */
}

s32 cellAudioRemoveNotifyEventQueue(u64 key)
{
    printf("[cellAudio] RemoveNotifyEventQueue(key=0x%llX)\n",
           (unsigned long long)key);

    if (!s_audio_initialized)
        return CELL_AUDIO_ERROR_NOT_INIT;

    mutex_lock(&s_audio_mutex);

    for (int i = 0; i < CELL_AUDIO_MAX_NOTIFY_EVENT_QUEUES; i++) {
        if (s_notify_queues[i].in_use && s_notify_queues[i].key == key) {
            s_notify_queues[i].in_use = 0;
            mutex_unlock(&s_audio_mutex);
            return CELL_OK;
        }
    }

    mutex_unlock(&s_audio_mutex);
    return CELL_AUDIO_ERROR_PARAM;
}

s32 cellAudioGetPortConfig(u32 portNum, CellAudioPortConfig* config)
{
    if (!s_audio_initialized)
        return CELL_AUDIO_ERROR_NOT_INIT;

    if (portNum >= CELL_AUDIO_PORT_MAX || !s_ports[portNum].in_use)
        return CELL_AUDIO_ERROR_PORT_NOT_OPEN;

    if (!config)
        return CELL_AUDIO_ERROR_PARAM;

    /* `config` is a GUEST address; write the BE struct field-by-field at its
     * guest offsets (8-byte aligned u64s). */
    uint32_t cfg = (uint32_t)(uintptr_t)config;
    if (!cfg)
        return CELL_AUDIO_ERROR_PARAM;

    mutex_lock(&s_audio_mutex);
    AudioPortSlot* port = &s_ports[portNum];

    /* CellAudioPortConfig (cell/audio.h). sys_addr_t is uintptr_t, which on the
     * 32-bit PPU ABI is FOUR bytes -- not eight. Writing the two sys_addr_t
     * fields as u64 shifted every field past it and left the game reading the
     * high (zero) half of readIndexAddr as its pointer:
     *   sys_addr_t readIndexAddr;  u32 @  0
     *   uint32_t   status;         u32 @  4
     *   uint64_t   nChannel;       u64 @  8
     *   uint64_t   nBlock;         u64 @ 16
     *   uint32_t   portSize;       u32 @ 24
     *   sys_addr_t portAddr;       u32 @ 28      -> 32 bytes */
    vm_write32(cfg +  0, (u32)port->read_idx_addr);                          /* readIndexAddr */
    vm_write32(cfg +  4, port->running ? CELL_AUDIO_STATUS_RUN
                                       : CELL_AUDIO_STATUS_READY);           /* status */
    vm_write64(cfg +  8, port->param.nChannel);                             /* nChannel */
    vm_write64(cfg + 16, port->param.nBlock);                               /* nBlock */
    vm_write32(cfg + 24, port->buf_size);                                   /* portSize */
    vm_write32(cfg + 28, (u32)port->port_addr);                             /* portAddr */

    { static int _n = 0; if (PS3_LOG_FIRST(_n, 24))
        fprintf(stderr, "[cellAudio] GetPortConfig(port=%u) status=%s bufEA=0x%08X ridxEA=0x%08X\n",
                portNum, port->running ? "RUN" : "READY",
                (u32)port->port_addr, (u32)port->read_idx_addr); }

    mutex_unlock(&s_audio_mutex);
    return CELL_OK;
}

s32 cellAudioPortGetStatus(u32 portNum, u32* status)
{
    if (!s_audio_initialized)
        return CELL_AUDIO_ERROR_NOT_INIT;

    if (portNum >= CELL_AUDIO_PORT_MAX || !status)
        return CELL_AUDIO_ERROR_PARAM;

    if (!s_ports[portNum].in_use) {
        vm_write32((u32)(uintptr_t)status, CELL_AUDIO_STATUS_CLOSE);
    } else if (s_ports[portNum].running) {
        vm_write32((u32)(uintptr_t)status, CELL_AUDIO_STATUS_RUN);
    } else {
        vm_write32((u32)(uintptr_t)status, CELL_AUDIO_STATUS_READY);
    }

    return CELL_OK;
}

s32 cellAudioSetPersonalDevice(s32 iPersonalStream, s32 iDevice)
{
    (void)iPersonalStream;
    (void)iDevice;
    printf("[cellAudio] SetPersonalDevice(stream=%d, device=%d) - stub\n",
           iPersonalStream, iDevice);
    return CELL_OK;
}

s32 cellAudioUnsetPersonalDevice(s32 iPersonalStream)
{
    (void)iPersonalStream;
    printf("[cellAudio] UnsetPersonalDevice(stream=%d) - stub\n", iPersonalStream);
    return CELL_OK;
}
