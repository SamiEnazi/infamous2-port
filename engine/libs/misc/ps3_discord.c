/*
 * ps3recomp - Discord Rich Presence (include/ps3emu/ps3_discord.h has the how and why).
 *
 * One background thread. It finds the Discord app's local IPC endpoint, says
 * hello with the application ID (opcode 0, HANDSHAKE), waits for READY, then
 * sends SET_ACTIVITY (opcode 1, FRAME) whenever the activity text changes
 * (at most once every 5 s: Discord allows 5 updates in 20 s). It answers
 * PING with PONG and reads and drops every other reply. A broken connection
 * (Discord quit or restarted) goes back to looking for it every 15 s; a
 * refused application ID is logged once and tried again every 60 s.
 *
 * Frame: little-endian u32 opcode, u32 length, then that many bytes of JSON.
 */
#include "ps3emu/ps3_discord.h"
#include "ps3emu/ps3_settings.h"

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#else
#  include <errno.h>
#  include <pthread.h>
#  include <sys/socket.h>
#  include <sys/un.h>
#  include <unistd.h>
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

enum { OP_HANDSHAKE = 0, OP_FRAME = 1, OP_CLOSE = 2, OP_PING = 3, OP_PONG = 4 };
enum { JSON_MAX = 4096, FRAME_MAX = 64 * 1024 };

#define RETRY_S        15.0   /* Discord not running: look again */
#define REFUSED_S      60.0   /* the application ID was refused: try again (rarely changes) */
#define MIN_SEND_S      5.0   /* between two SET_ACTIVITY */
#define STATUS_S        2.0   /* how often the title's status is asked for */

/* ---- configuration (stored before main; read on the presence thread) ---------------------- */
static char s_app_id[40];
static char s_large_image[256];
static char s_large_text[128];
static char s_button_label[32];
static char s_button_url[256];
static char s_link_url[256];
static ps3_discord_status_fn s_status_fn;

static volatile int s_started, s_stop, s_done;
static int s_log;                       /* PS3_DISCORD_LOG=1: every activity sent and every reply, logged */
static volatile int s_enabled = 1;
static volatile int s_state = PS3_DISCORD_OFF;

static void copy(char* dst, size_t n, const char* src)
{
    snprintf(dst, n, "%s", src ? src : "");
}

void ps3_discord_configure(const ps3_discord_config* cfg)
{
    if (!cfg) return;
    copy(s_app_id, sizeof s_app_id, cfg->app_id);
    copy(s_large_image, sizeof s_large_image, cfg->large_image);
    copy(s_large_text, sizeof s_large_text, cfg->large_text);
    copy(s_button_label, sizeof s_button_label, cfg->button_label);
    copy(s_button_url, sizeof s_button_url, cfg->button_url);
    copy(s_link_url, sizeof s_link_url, strncmp(cfg->link_url ? cfg->link_url : "", "https://", 8) ? "" : cfg->link_url);
}

void ps3_discord_set_status_fn(ps3_discord_status_fn fn) { s_status_fn = fn; }

int ps3_discord_state(void) { return __atomic_load_n(&s_state, __ATOMIC_ACQUIRE); }

static void set_state(int st) { __atomic_store_n(&s_state, st, __ATOMIC_RELEASE); }

/* (Steam Deck branch) off unless PS3_DISCORD is set to a value other than 0 (the menu row saves 1 or 0; unset or empty = off,
 * so a default start opens no Discord socket). Upstream: unset = on. */
static int env_enabled(const char* v) { return v && *v && !(v[0] == '0' && v[1] == 0); }

/* PS3_DISCORD, live from the menu */
static int discord_apply(const char* value)
{
    __atomic_store_n(&s_enabled, env_enabled(value), __ATOMIC_RELEASE);
    return 1;
}

/* ---- time --------------------------------------------------------------------------------- */
static double mono_s(void)
{
#ifdef _WIN32
    return (double)GetTickCount64() / 1000.0;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
#endif
}

static void sleep_ms(unsigned ms)
{
#ifdef _WIN32
    Sleep(ms);
#else
    struct timespec ts = { (time_t)(ms / 1000u), (long)(ms % 1000u) * 1000000L };
    nanosleep(&ts, NULL);
#endif
}

static unsigned long my_pid(void)
{
#ifdef _WIN32
    return (unsigned long)GetCurrentProcessId();
#else
    return (unsigned long)getpid();
#endif
}

/* ---- the connection ------------------------------------------------------------------------ */
#ifdef _WIN32
static HANDLE s_conn = INVALID_HANDLE_VALUE;
static int conn_is_open(void) { return s_conn != INVALID_HANDLE_VALUE; }

static int conn_open(void)
{
    for (int i = 0; i < 10; i++) {
        char name[64];
        snprintf(name, sizeof name, "\\\\.\\pipe\\discord-ipc-%d", i);
        for (int attempt = 0; attempt < 2; attempt++) {
            HANDLE h = CreateFileA(name, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
            if (h != INVALID_HANDLE_VALUE) { s_conn = h; return 1; }
            if (GetLastError() != ERROR_PIPE_BUSY || !WaitNamedPipeA(name, 1000)) break;
        }
    }
    return 0;
}

static void conn_close(void)
{
    if (s_conn != INVALID_HANDLE_VALUE) CloseHandle(s_conn);
    s_conn = INVALID_HANDLE_VALUE;
}

static int conn_write(const void* p, size_t n)
{
    const char* c = (const char*)p;
    while (n) {
        DWORD w = 0;
        if (!WriteFile(s_conn, c, (DWORD)n, &w, NULL) || !w) return 0;
        c += w; n -= w;
    }
    return 1;
}

/* Bytes waiting (0 = none yet); -1 = the connection is gone. */
static long conn_avail(void)
{
    DWORD avail = 0;
    if (!PeekNamedPipe(s_conn, NULL, 0, NULL, &avail, NULL)) return -1;
    return (long)avail;
}

static int conn_read(void* p, size_t n)
{
    char* c = (char*)p;
    while (n) {
        DWORD r = 0;
        if (!ReadFile(s_conn, c, (DWORD)n, &r, NULL) || !r) return 0;
        c += r; n -= r;
    }
    return 1;
}
#else
static int s_conn = -1;
static int conn_is_open(void) { return s_conn >= 0; }

static int try_socket(const char* path)
{
    struct sockaddr_un a;
    if (strlen(path) >= sizeof a.sun_path) return 0;
    const int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0) return 0;
    memset(&a, 0, sizeof a);
    a.sun_family = AF_UNIX;
    memcpy(a.sun_path, path, strlen(path) + 1);
    if (connect(fd, (struct sockaddr*)&a, sizeof a) == 0) { s_conn = fd; return 1; }
    close(fd);
    return 0;
}

static int conn_open(void)
{
    /* Discord, then its Flatpak and Snap packages and Vesktop's Flatpak, in each usual temp place */
    static const char* const subs[] = { "", "app/com.discordapp.Discord/", "snap.discord/",
                                        ".flatpak/dev.vencord.Vesktop/xdg-run/" };
    const char* bases[] = { getenv("XDG_RUNTIME_DIR"), getenv("TMPDIR"), getenv("TMP"), getenv("TEMP"), "/tmp" };
    for (size_t b = 0; b < sizeof bases / sizeof bases[0]; b++) {
        if (!bases[b] || !*bases[b]) continue;
        const size_t bl = strlen(bases[b]);
        const char* sep = bases[b][bl - 1] == '/' ? "" : "/";
        for (size_t s = 0; s < sizeof subs / sizeof subs[0]; s++)
            for (int i = 0; i < 10; i++) {
                char path[512];
                snprintf(path, sizeof path, "%s%s%sdiscord-ipc-%d", bases[b], sep, subs[s], i);
                if (try_socket(path)) return 1;
            }
    }
    return 0;
}

static void conn_close(void)
{
    if (s_conn >= 0) close(s_conn);
    s_conn = -1;
}

static int conn_write(const void* p, size_t n)
{
    const char* c = (const char*)p;
    while (n) {
        const ssize_t w = send(s_conn, c, n, MSG_NOSIGNAL);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return 0;
        c += w; n -= (size_t)w;
    }
    return 1;
}

static long conn_avail(void)
{
    char buf[1024];
    const ssize_t r = recv(s_conn, buf, sizeof buf, MSG_PEEK | MSG_DONTWAIT);
    if (r > 0) return (long)r;
    if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return 0;
    return -1;   /* 0 = closed by Discord, or an error */
}

static int conn_read(void* p, size_t n)
{
    char* c = (char*)p;
    while (n) {
        const ssize_t r = recv(s_conn, c, n, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return 0;
        c += r; n -= (size_t)r;
    }
    return 1;
}
#endif

/* ---- frames -------------------------------------------------------------------------------- */
static void put_le32(unsigned char* p, uint32_t v)
{
    p[0] = (unsigned char)v; p[1] = (unsigned char)(v >> 8); p[2] = (unsigned char)(v >> 16); p[3] = (unsigned char)(v >> 24);
}
static uint32_t get_le32(const unsigned char* p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int send_frame(uint32_t op, const char* json, size_t n)
{
    unsigned char hdr[8];
    put_le32(hdr, op);
    put_le32(hdr + 4, (uint32_t)n);
    return conn_write(hdr, 8) && conn_write(json, n);
}

/* One frame into buf (NUL-terminated, cut at cap - 1; the rest is read and dropped).
 * Returns its length, 0 when none came within timeout_ms, -1 when the connection broke. */
static long read_frame(uint32_t* op, char* buf, size_t cap, unsigned timeout_ms)
{
    const double until = mono_s() + timeout_ms / 1000.0;
    for (;;) {
        const long a = conn_avail();
        if (a < 0) return -1;
        if (a >= 8) break;
        if (mono_s() >= until) return 0;
        sleep_ms(10);
    }
    unsigned char hdr[8];
    if (!conn_read(hdr, 8)) return -1;
    *op = get_le32(hdr);
    const uint32_t len = get_le32(hdr + 4);
    if (len > FRAME_MAX) return -1;
    uint32_t keep = len < cap - 1 ? len : (uint32_t)(cap - 1);
    if (keep && !conn_read(buf, keep)) return -1;
    buf[keep] = 0;
    for (uint32_t left = len - keep; left;) {
        char junk[512];
        const uint32_t k = left < sizeof junk ? left : (uint32_t)sizeof junk;
        if (!conn_read(junk, k)) return -1;
        left -= k;
    }
    return (long)(keep ? keep : 1);
}

/* The "message" of a CLOSE or ERROR reply, for the log. */
static void json_message(const char* json, char* out, size_t n)
{
    out[0] = 0;
    const char* m = strstr(json, "\"message\"");
    if (!m || !(m = strchr(m + 9, '"'))) { copy(out, n, json); return; }
    m++;
    size_t i = 0;
    while (*m && *m != '"' && i + 1 < n) out[i++] = *m++;
    out[i] = 0;
}

/* ---- JSON ------------------------------------------------------------------------------------ */
typedef struct { char* p; size_t n, cap; int over; } jbuf;

static void jraw(jbuf* b, const char* s)
{
    const size_t l = strlen(s);
    if (b->n + l + 1 > b->cap) { b->over = 1; return; }
    memcpy(b->p + b->n, s, l + 1);
    b->n += l;
}

static void jstr(jbuf* b, const char* s)
{
    jraw(b, "\"");
    for (const unsigned char* c = (const unsigned char*)s; *c; c++) {
        char e[8];
        if (*c == '"' || *c == '\\') { e[0] = '\\'; e[1] = (char)*c; e[2] = 0; }
        else if (*c < 0x20) snprintf(e, sizeof e, "\\u%04x", *c);
        else { e[0] = (char)*c; e[1] = 0; }
        jraw(b, e);
    }
    jraw(b, "\"");
}

/* ,"key":"value" -- only when Discord takes the value (2 characters or more) */
static void jfield(jbuf* b, int* first, const char* key, const char* value)
{
    if (!value || strlen(value) < 2) return;
    jraw(b, *first ? "" : ",");
    *first = 0;
    jstr(b, key);
    jraw(b, ":");
    jstr(b, value);
}

/* The internal resolution as the menu names it (PS3RECOMP_RENDER_SCALE x the PS3's 720 lines). */
static void resolution_line(char* out, size_t n)
{
    const char* e = getenv("PS3RECOMP_RENDER_SCALE");
    double k = e && *e ? atof(e) : 1.0;
    if (k <= 0.0) k = 1.0;
    const int lines = (int)(720.0 * k + 0.5);
    if (lines >= 2160) snprintf(out, n, "4K \xC2\xB7 Vulkan");
    else snprintf(out, n, "%dp \xC2\xB7 Vulkan", lines);
}

/* The activity object (no nonce: compared with the last one sent). */
static int build_activity(char* out, size_t cap, long long start_unix)
{
    ps3_discord_status st;
    memset(&st, 0, sizeof st);
    copy(st.details, sizeof st.details, "Native PC port");
    resolution_line(st.state, sizeof st.state);
    if (s_status_fn) {
        ps3_discord_status t = st;
        if (s_status_fn(&t)) st = t;
    }
    st.details[sizeof st.details - 1] = st.state[sizeof st.state - 1] = 0;
    st.small_image[sizeof st.small_image - 1] = st.small_text[sizeof st.small_text - 1] = 0;

    jbuf b = { out, 0, cap, 0 };
    out[0] = 0;
    int first = 1;
    jraw(&b, "{");
    jfield(&b, &first, "details", st.details);
    jfield(&b, &first, "state", st.state);
    if (s_link_url[0]) {   /* the lines as links (only the ones sent: a URL without its text is refused) */
        if (strlen(st.details) >= 2) jfield(&b, &first, "details_url", s_link_url);
        if (strlen(st.state) >= 2) jfield(&b, &first, "state_url", s_link_url);
    }
    { char ts[64];
      snprintf(ts, sizeof ts, "%s\"timestamps\":{\"start\":%lld}", first ? "" : ",", start_unix);
      jraw(&b, ts); first = 0; }
    {
        jbuf a = { 0 };
        char tmp[1024];
        a.p = tmp; a.cap = sizeof tmp;
        tmp[0] = 0;
        int af = 1;
        jfield(&a, &af, "large_image", s_large_image);
        jfield(&a, &af, "large_text", s_large_text);
        if (s_link_url[0] && strlen(s_large_image) >= 2) jfield(&a, &af, "large_url", s_link_url);
        jfield(&a, &af, "small_image", st.small_image);
        jfield(&a, &af, "small_text", st.small_text);
        if (!af && !a.over) { jraw(&b, ",\"assets\":{"); jraw(&b, tmp); jraw(&b, "}"); }
    }
    if (strlen(s_button_label) >= 1 && !strncmp(s_button_url, "https://", 8)) {
        jraw(&b, ",\"buttons\":[{\"label\":");
        jstr(&b, s_button_label);
        jraw(&b, ",\"url\":");
        jstr(&b, s_button_url);
        jraw(&b, "}]");
    }
    jraw(&b, "}");
    return !b.over;
}

static unsigned s_nonce;

static int send_activity(const char* activity)
{
    char json[JSON_MAX + 256];
    int n;
    if (activity)
        n = snprintf(json, sizeof json, "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":%lu,\"activity\":%s},\"nonce\":\"%u\"}",
                     my_pid(), activity, ++s_nonce);
    else
        n = snprintf(json, sizeof json, "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":%lu},\"nonce\":\"%u\"}", my_pid(), ++s_nonce);
    if (n <= 0 || (size_t)n >= sizeof json) return 0;
    return send_frame(OP_FRAME, json, (size_t)n);
}

/* Replies: PING gets PONG; an ERROR is logged once per kind; the rest dropped. 0 = broken. */
static int drain(void)
{
    static int errors_logged;
    for (;;) {
        const long a = conn_avail();
        if (a < 0) return 0;
        if (a < 8) return 1;
        uint32_t op = 0;
        char buf[2048];
        const long n = read_frame(&op, buf, sizeof buf, 0);
        if (n < 0) return 0;
        if (n == 0) return 1;
        if (s_log) fprintf(stderr, "[discord] reply op %u: %.400s\n", op, buf);
        if (op == OP_PING) { if (!send_frame(OP_PONG, buf, strlen(buf))) return 0; continue; }
        if (op == OP_CLOSE) {
            char m[256]; json_message(buf, m, sizeof m);
            fprintf(stderr, "[discord] Discord closed the connection: %s\n", m);
            return 0;
        }
        if (strstr(buf, "\"evt\":\"ERROR\"") && errors_logged < 3) {
            char m[256]; json_message(buf, m, sizeof m);
            fprintf(stderr, "[discord] Discord did not take the activity: %s\n", m);
            errors_logged++;
        }
    }
}

/* 1 connected, 0 not running, -1 the application ID refused */
static int connect_discord(void)
{
    if (!conn_open()) return 0;
    char hello[128];
    const int n = snprintf(hello, sizeof hello, "{\"v\":1,\"client_id\":\"%s\"}", s_app_id);
    if (!send_frame(OP_HANDSHAKE, hello, (size_t)n)) { conn_close(); return 0; }
    uint32_t op = 0;
    char buf[4096];
    const long r = read_frame(&op, buf, sizeof buf, 3000);
    if (r > 0 && op == OP_FRAME && strstr(buf, "\"READY\"")) return 1;
    if (r > 0 && op == OP_CLOSE) {
        char m[256]; json_message(buf, m, sizeof m);
        fprintf(stderr, "[discord] Discord refused application %s: %s\n", s_app_id, m);
        conn_close();
        return -1;
    }
    fprintf(stderr, "[discord] no READY from Discord (%s)\n", r == 0 ? "timed out" : r < 0 ? "connection broke" : "unexpected reply");
    conn_close();
    return 0;
}

/* ---- the thread -------------------------------------------------------------------------------- */
static void presence_loop(void)
{
    const long long start_unix = (long long)time(NULL) * 1000;   /* Discord's timestamps are in ms */
    char last[JSON_MAX] = "", act[JSON_MAX];
    double next_try = 0.0, last_send = -1e9, last_status = -1e9;
    int said_waiting = 0, said_showing = 0;
    while (!__atomic_load_n(&s_stop, __ATOMIC_ACQUIRE)) {
        const double now = mono_s();
        if (!__atomic_load_n(&s_enabled, __ATOMIC_ACQUIRE)) {
            if (conn_is_open()) {
                send_activity(NULL);
                conn_close();
                fprintf(stderr, "[discord] off (the menu or PS3_DISCORD=0): presence cleared\n");
            }
            set_state(PS3_DISCORD_OFF);
            last[0] = 0;
            next_try = 0.0;
            sleep_ms(250);
            continue;
        }
        if (!conn_is_open()) {
            if (now >= next_try) {
                const int c = connect_discord();
                if (c > 0) {
                    set_state(PS3_DISCORD_SHOWING);
                    last[0] = 0;
                    last_status = -1e9;
                    if (!said_showing) fprintf(stderr, "[discord] connected: the profile shows the game\n");
                    said_showing = 1;
                } else {
                    set_state(c < 0 ? PS3_DISCORD_REFUSED : PS3_DISCORD_WAITING);
                    next_try = now + (c < 0 ? REFUSED_S : RETRY_S);
                    if (!c && !said_waiting) fprintf(stderr, "[discord] Discord is not running: looking again every %.0f s\n", RETRY_S);
                    said_waiting = 1;
                }
            }
            if (!conn_is_open()) { sleep_ms(250); continue; }
        }
        if (!drain()) {
            conn_close();
            set_state(PS3_DISCORD_WAITING);
            next_try = now + 2.0;   /* Discord restarting: back soon */
            continue;
        }
        if (now - last_status >= STATUS_S && now - last_send >= MIN_SEND_S) {
            last_status = now;
            if (build_activity(act, sizeof act, start_unix) && strcmp(act, last)) {
                if (!send_activity(act)) {
                    conn_close();
                    set_state(PS3_DISCORD_WAITING);
                    next_try = now + 2.0;
                    continue;
                }
                memcpy(last, act, strlen(act) + 1);
                last_send = now;
                if (s_log) fprintf(stderr, "[discord] activity: %s\n", act);
            }
        }
        sleep_ms(250);
    }
    if (conn_is_open()) { send_activity(NULL); conn_close(); }
    set_state(PS3_DISCORD_OFF);
    __atomic_store_n(&s_done, 1, __ATOMIC_RELEASE);
}

#ifdef _WIN32
static DWORD WINAPI presence_thread(LPVOID arg) { (void)arg; presence_loop(); return 0; }
#else
static void* presence_thread(void* arg) { (void)arg; presence_loop(); return NULL; }
#endif

void ps3_discord_start(void)
{
    if (__atomic_exchange_n(&s_started, 1, __ATOMIC_ACQ_REL)) return;
    const char* id = getenv("PS3_DISCORD_APP_ID");
    if (id && *id) copy(s_app_id, sizeof s_app_id, id);
    ps3_setting_register("PS3_DISCORD", discord_apply);
    { const char* l = getenv("PS3_DISCORD_LOG"); s_log = l && *l && l[0] != '0'; }
    __atomic_store_n(&s_enabled, env_enabled(getenv("PS3_DISCORD")), __ATOMIC_RELEASE);
    for (const char* c = s_app_id; *c; c++)
        if (*c < '0' || *c > '9') { s_app_id[0] = 0; break; }   /* an ID is a number (a snowflake) */
    if (!s_app_id[0]) {
        set_state(PS3_DISCORD_NO_APP);
        return;
    }
    __atomic_store_n(&s_done, 0, __ATOMIC_RELEASE);
#ifdef _WIN32
    HANDLE h = CreateThread(NULL, 64 * 1024, presence_thread, NULL, 0, NULL);
    if (!h) { fprintf(stderr, "[discord] could not start its thread\n"); set_state(PS3_DISCORD_OFF); return; }
    SetThreadPriority(h, THREAD_PRIORITY_BELOW_NORMAL);
    CloseHandle(h);
#else
    pthread_t th;
    if (pthread_create(&th, NULL, presence_thread, NULL) != 0) {
        fprintf(stderr, "[discord] could not start its thread\n");
        set_state(PS3_DISCORD_OFF);
        return;
    }
    pthread_detach(th);
#endif
    set_state(__atomic_load_n(&s_enabled, __ATOMIC_ACQUIRE) ? PS3_DISCORD_WAITING : PS3_DISCORD_OFF);
}

void ps3_discord_stop(void)
{
    if (!__atomic_load_n(&s_started, __ATOMIC_ACQUIRE) || ps3_discord_state() == PS3_DISCORD_NO_APP) return;
    __atomic_store_n(&s_stop, 1, __ATOMIC_RELEASE);
    for (int i = 0; i < 40 && !__atomic_load_n(&s_done, __ATOMIC_ACQUIRE); i++) sleep_ms(25);
}
