/*
 * inf2_movie_skip.c -- skip a pre-rendered cutscene movie (movies/cutscene/*.bik) by holding a button until a
 * ring fills. Title knowledge for the v1.04 EBOOT (PPU-41a7d047...); every guest address below is from that lift.
 *
 * How the game plays a movie (work/fnmap labels, checked against the lifted code 2026-11-28):
 *   The streaming manager [0x0099FE4C] keeps its requests (140-byte objects) in an array: data +64, count +68.
 *   A request: +28 state (0..5, > 4 = finished), +68 the Bink handle (HBINK: Width +0, Height +4, Frames +8,
 *   FrameNum +12), +88 error. open_stream_file 0x1E2D90 opens the .bik (bink_open 0x733EC8), the worker
 *   threads decode it (run_stream_read 0x1E52D0 -> bink_should_decode / swap_request_slot), and whoever
 *   waits on the movie (the mission's wait 0x381644, the front end's 0x37E364, ...) polls
 *   is_request_pending 0x1E2810 = "error set or state > 4" and moves on when it is true.
 *   The game's own way to stop a movie early is cancel_request 0x1E28A4 (a script binding, 0x515C8):
 *   +88 = -132 if it was 0. The manager then closes the Bink handle (bink_close_context: the decode and the
 *   movie's audio stop) and every waiter sees the same "done" it sees at the movie's end.
 *
 * Skipping does exactly that cancel, from the host. While a movies/cutscene/*.bik file is open (ppu_fs.cpp
 * tells us), holding START or CROSS (any controller, mapped keys, PAD_SCRIPT), Enter / Escape / Space, or the
 * left mouse button on the ring fills a ring in the bottom-right corner (drawn by vk_overlay.cpp, the button's
 * glyph in its middle) over MS_FILL_S; letting go before it is full empties it again and nothing happens.
 * Full = the request whose Bink handle matches that file's header (width, height, frame count) is marked
 * cancelled: one aligned 32-bit compare-and-swap, the same store cancel_request makes under its lock.
 * A hold that started before the movie opened does not count (the input must be let go once first), and the
 * pad buttons that filled the ring stay away from the game until they are let go (no jump or menu press after).
 * The ring shows faintly for the first seconds of each movie, then only while it is being filled.
 * In-world TV feeds (movies/tv) are never touched.
 *
 * PS3_MOVIE_SKIP=0 turns it off (default 1). Each skip logs "[movie] skipped <name> at <t> s".
 */
#include "../../runtime/ppu/ppu_context.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

extern uint8_t* vm_base;

#define MS_MAX 8
#define MS_FILL_S 1.2      /* seconds of holding to skip */
#define MS_DRAIN_S 0.3     /* seconds a full ring takes to empty after a release */
#define MS_HINT_S 4.0      /* the faint ring at the start of each movie */

enum { MS_G_NONE = -1, MS_G_CROSS = 0, MS_G_START, MS_G_ENTER, MS_G_ESC, MS_G_SPACE, MS_G_MOUSE };

typedef struct {
    int fd;                 /* -1 = free */
    char name[96];          /* file name without the directory */
    uint32_t w, h, frames;  /* from the .bik header */
    uint32_t rate, rate_div;
    unsigned long long t_open;
    int done;               /* skipped (or no request found): no second try */
} ms_movie;

static ms_movie s_mv[MS_MAX] = { { -1 }, { -1 }, { -1 }, { -1 }, { -1 }, { -1 }, { -1 }, { -1 } };
static volatile int s_nopen;            /* cutscene movies open now */
static void (*s_refresh)(void);         /* vk_overlay.cpp: re-check whether it has something to draw */
static int s_lock;
static void ms_lock(void)   { while (__atomic_test_and_set(&s_lock, __ATOMIC_ACQUIRE)) { } }
static void ms_unlock(void) { __atomic_clear(&s_lock, __ATOMIC_RELEASE); }

static unsigned long long ms_now_us(void)
{
#ifdef _WIN32
    static LARGE_INTEGER f;
    LARGE_INTEGER c;
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (unsigned long long)(c.QuadPart / f.QuadPart) * 1000000ull +
           (unsigned long long)(c.QuadPart % f.QuadPart) * 1000000ull / (unsigned long long)f.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000000ull + (unsigned long long)ts.tv_nsec / 1000ull;
#endif
}

static int ms_enabled(void)
{
    static int on = -1;
    if (on < 0) { const char* e = getenv("PS3_MOVIE_SKIP"); on = (e && e[0] == '0') ? 0 : 1; }
    return on;
}

void inf2_movie_skip_set_refresh(void (*fn)(void)) { s_refresh = fn; }
int inf2_movie_open_now(void) { return s_nopen > 0 && ms_enabled(); }
/* a cutscene movie is open, skippable or not: the wide picture's bars (GitHub #213, rsx_draw_engine.c) */
int inf2_movie_playing(void) { return s_nopen > 0; }

static uint32_t le32(const unsigned char* p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24); }

static int ms_guest_ok(uint32_t a) { return a >= 0x10000u && a < 0xE0000000u && !(a & 3u); }
static uint32_t ms_rd(uint32_t a) { uint32_t v; memcpy(&v, vm_base + a, 4); return __builtin_bswap32(v); }

/* ppu_fs.cpp: a guest file was opened (fd) / closed */
void inf2_movie_note_open(int fd, const char* gpath, const char* hpath)
{
    if (!gpath || !strstr(gpath, "movies/cutscene/")) return;
    const size_t n = strlen(gpath);
    if (n < 4 || strcmp(gpath + n - 4, ".bik") != 0) return;
    unsigned char hd[44] = { 0 };
    FILE* f = fopen(hpath, "rb");
    if (f) { if (fread(hd, 1, sizeof hd, f) != sizeof hd) memset(hd, 0, sizeof hd); fclose(f); }
    ms_lock();
    int i = 0;
    for (; i < MS_MAX; i++) {
        if (s_mv[i].fd != -1) continue;
        ms_movie* m = &s_mv[i];
        memset(m, 0, sizeof *m);
        m->fd = fd;
        const char* b = strrchr(gpath, '/');
        snprintf(m->name, sizeof m->name, "%s", b ? b + 1 : gpath);
        m->frames = le32(hd + 8);
        m->w = le32(hd + 20);
        m->h = le32(hd + 24);
        m->rate = le32(hd + 28);
        m->rate_div = le32(hd + 32);
        m->t_open = ms_now_us();
        s_nopen++;
        break;
    }
    if (i == MS_MAX) { static int said; if (!said) { said = 1; fprintf(stderr, "[movie] %d movies open at once: the next ones cannot be skipped\n", MS_MAX); } }
    ms_unlock();
    if (s_refresh) s_refresh();
}

void inf2_movie_note_close(int fd)
{
    if (s_nopen <= 0) return;
    ms_lock();
    for (int i = 0; i < MS_MAX; i++)
        if (s_mv[i].fd == fd) { s_mv[i].fd = -1; s_nopen--; }
    ms_unlock();
    if (s_refresh) s_refresh();
}

/* The request playing movie m (its Bink handle carries the file's width, height and frame count), cancelled
 * the way cancel_request does it. Returns 1 when cancelled; *frame = the handle's FrameNum. */
static int ms_cancel(const ms_movie* m, uint32_t* frame)
{
    static const uint32_t kMgrPtr[2] = { 0x0099FE4Cu, 0x009AC698u };   /* the manager, two of its TOC slots */
    for (int k = 0; k < 2; k++) {
        const uint32_t mgr = ms_rd(kMgrPtr[k]);
        if (!ms_guest_ok(mgr)) continue;
        const uint32_t arr = ms_rd(mgr + 64), cnt = ms_rd(mgr + 68);
        if (!ms_guest_ok(arr) || cnt > 4096u) continue;
        for (uint32_t i = 0; i < cnt; i++) {
            const uint32_t rq = ms_rd(arr + 4u * i);
            if (!ms_guest_ok(rq)) continue;
            const uint32_t hb = ms_rd(rq + 68);
            if (!ms_guest_ok(hb)) continue;
            if (ms_rd(hb) != m->w || ms_rd(hb + 4) != m->h || ms_rd(hb + 8) != m->frames) continue;
            if (ms_rd(rq + 28) > 4u) continue;   /* already finished */
            *frame = ms_rd(hb + 12);
            uint32_t want = 0;
            const uint32_t cancel = __builtin_bswap32((uint32_t)-132);
            __atomic_compare_exchange_n((uint32_t*)(vm_base + rq + 88), &want, cancel, 0,
                                        __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST);
            return 1;
        }
    }
    /* nothing matched: what the requests hold, for the next look (once per run) */
    static int said;
    if (said++) return 0;
    for (int k = 0; k < 2; k++) {
        const uint32_t mgr = ms_rd(kMgrPtr[k]);
        if (!ms_guest_ok(mgr)) { fprintf(stderr, "[movie]   manager %08X: %08X (not a pointer)\n", kMgrPtr[k], mgr); continue; }
        const uint32_t arr = ms_rd(mgr + 64), cnt = ms_rd(mgr + 68);
        fprintf(stderr, "[movie]   manager %08X -> %08X: %u requests at %08X\n", kMgrPtr[k], mgr, cnt, arr);
        if (!ms_guest_ok(arr) || cnt > 4096u) continue;
        for (uint32_t i = 0; i < cnt && i < 64; i++) {
            const uint32_t rq = ms_rd(arr + 4u * i);
            if (!ms_guest_ok(rq)) continue;
            const uint32_t hb = ms_rd(rq + 68);
            fprintf(stderr, "[movie]   rq %08X state %u err %d +68 %08X", rq, ms_rd(rq + 28), (int)ms_rd(rq + 88), hb);
            if (ms_guest_ok(hb))
                for (int j = 0; j < 8; j++) fprintf(stderr, " %08X", ms_rd(hb + 4u * j));
            fprintf(stderr, "\n");
        }
    }
    return 0;
}

#ifdef _WIN32
int ps3_pad_host_vk_down(unsigned vk);   /* libs/input/cellPad.c (#171): -1 = not available */
int ps3_pad_host_focused(void);
static int ms_keys_down(void)   /* MS_G_ENTER / ESC / SPACE, or -1 */
{
    /* (#171) on the pad read (the main thread): the focus watcher's value and the raw input keys when
     * there are, so no window-manager call here (a system-wide stall caught such calls for 200-300 ms) */
    const int f = ps3_pad_host_focused();
    if (!f) return -1;
    if (f < 0) {
        HWND fg = GetForegroundWindow();
        DWORD pid = 0;
        if (!fg) return -1;
        GetWindowThreadProcessId(fg, &pid);
        if (pid != GetCurrentProcessId()) return -1;
    }
    if (ps3_pad_host_vk_down(VK_RETURN) >= 0) {
        if (ps3_pad_host_vk_down(VK_RETURN) > 0) return MS_G_ENTER;
        if (ps3_pad_host_vk_down(VK_ESCAPE) > 0) return MS_G_ESC;
        if (ps3_pad_host_vk_down(VK_SPACE) > 0) return MS_G_SPACE;
        return -1;
    }
    if (GetAsyncKeyState(VK_RETURN) & 0x8000) return MS_G_ENTER;
    if (GetAsyncKeyState(VK_ESCAPE) & 0x8000) return MS_G_ESC;
    if (GetAsyncKeyState(VK_SPACE) & 0x8000) return MS_G_SPACE;
    return -1;
}
#else
static int ms_keys_down(void) { return -1; }
#endif

/* the ring, for vk_overlay.cpp (render thread; plain values, a torn read only shows one frame off) */
static volatile float s_fill;            /* 0..1 */
static volatile int s_glyph = MS_G_NONE; /* the input that filled it last (this movie), -1 = none yet */
static volatile double s_t_open_s, s_t_press_s;
static volatile int s_mouse_down;        /* vk_overlay.cpp: the left button is held on the ring */

void inf2_movie_skip_mouse(int down_on_ring) { s_mouse_down = down_on_ring; }

/* 1 while a cutscene movie is open: *fill 0..1, *alpha 0..1 (0 = draw nothing), *glyph MS_G_* (-1: the
 * overlay picks the default for the input in use) */
int inf2_movie_skip_ring(float* fill, float* alpha, int* glyph)
{
    if (s_nopen <= 0 || !ms_enabled()) { *fill = 0; *alpha = 0; *glyph = -1; return 0; }
    const double now = (double)ms_now_us() / 1e6;
    float a = 0.0f;
    const double since_open = now - s_t_open_s;
    if (s_t_open_s > 0 && since_open < MS_HINT_S)   /* faint at the start, fading over its last second */
        a = 0.45f * (float)(since_open > MS_HINT_S - 1.0 ? MS_HINT_S - since_open : 1.0);
    const double since_press = now - s_t_press_s;
    if (s_fill > 0.0f || (s_t_press_s > 0 && since_press < 1.5)) {
        const float b = s_fill > 0.0f ? 1.0f : (float)(since_press > 1.0 ? (1.5 - since_press) / 0.5 : 1.0);
        if (b > a) a = b;
    }
    *fill = s_fill; *alpha = a; *glyph = s_glyph;
    return 1;
}

/* cellPad.c: port 0's buttons as the game gets them (digital1 | digital2 << 8), once per cellPadGetData.
 * Returns the buttons to keep from the game (the ones that just skipped, until they are let go). */
uint16_t inf2_movie_skip_pad(uint16_t buttons)
{
    static int armed;                       /* the skip inputs were seen up since the movie opened */
    static unsigned long long last_us;
    static int last_open_fd = -2;
    static uint16_t swallow;                /* the pad buttons that skipped, kept from the game until released */
    swallow &= buttons;
    if (s_nopen <= 0 || !ms_enabled()) { armed = 0; last_open_fd = -2; s_fill = 0; last_us = 0; return swallow; }
    const unsigned long long now = ms_now_us();
    const double dt = last_us ? (double)(now - last_us) / 1e6 : 0.0;
    last_us = now;
    const int key = ms_keys_down();
    const uint16_t pb = (uint16_t)(buttons & 0x4008u);   /* START 0x0008, CROSS 0x4000 */
    const int mouse = s_mouse_down;
    const int down = pb != 0 || key >= 0 || mouse;
    ms_lock();
    int pick = -1;
    for (int i = 0; i < MS_MAX; i++)   /* the oldest open movie still playing: the one on screen */
        if (s_mv[i].fd != -1 && !s_mv[i].done && (pick < 0 || s_mv[i].t_open < s_mv[pick].t_open)) pick = i;
    if (pick < 0) { ms_unlock(); armed = 0; s_fill = 0; return swallow; }
    if (s_mv[pick].fd != last_open_fd) {   /* a new movie: empty ring, its hint, a fresh press needed */
        last_open_fd = s_mv[pick].fd; armed = 0; s_fill = 0; s_glyph = MS_G_NONE;
        s_t_open_s = (double)s_mv[pick].t_open / 1e6; s_t_press_s = 0;
    }
    float f = s_fill;
    if (!down) armed = 1;
    if (down && armed) {
        s_glyph = (pb & 0x0008u) ? MS_G_START : (pb & 0x4000u) ? MS_G_CROSS : key >= 0 ? key : MS_G_MOUSE;
        s_t_press_s = (double)now / 1e6;
        if (dt < 0.25) f += (float)(dt / MS_FILL_S);   /* a long gap between reads (a hitch): no jump */
    } else {
        f -= (float)(dt / MS_DRAIN_S);
    }
    if (f < 0.0f) f = 0.0f;
    if (f < 1.0f) { s_fill = f; ms_unlock(); return swallow; }
    ms_movie* m = &s_mv[pick];
    m->done = 1;
    uint32_t frame = 0;
    const int ok = ms_cancel(m, &frame);
    const double t = m->rate ? (double)frame * (double)(m->rate_div ? m->rate_div : 1) / (double)m->rate
                             : (double)(now - m->t_open) / 1e6;
    if (ok)
        fprintf(stderr, "[movie] skipped %s at %.1f s (frame %u of %u)\n", m->name, t, frame, m->frames);
    else
        fprintf(stderr, "[movie] skip of %s: no playing request matches it (%ux%u, %u frames); left playing\n",
                m->name, m->w, m->h, m->frames);
    fflush(stderr);
    s_fill = 1.0f;
    armed = 0;
    swallow = pb;
    ms_unlock();
    return swallow;
}
