/* pc_guns_own.c -- see pc_guns_own.h. No game in here; tests/guns/test_pc_guns_own.c plays it without one. */
#include "pc_guns_core.h"
#include "pc_guns_game.h"
#include "pc_guns_own.h"
#include "pc_gun_model.h"
#include <sys/stat.h>
#ifdef _WIN32
#include <direct.h>
#include <io.h>
#include <windows.h>
#define MKDIR(p) _mkdir(p)
#else
#include <pthread.h>
#include <sched.h>
#include <unistd.h>
#define MKDIR(p) mkdir(p, 0755)
#endif

enum { N_KIND = 2, SLOT_MAX = 64, DIR_MAX = 900, EV_MAX = 8 };
static const int kCount[N_KIND] = { PC_GUN_COUNT, PC_BULLET_COUNT };
static const char* key_of(int kind, int i) { return kind == PC_OWN_GUNS ? kPcgWeaponName[i] : kPcgBulletName[i]; }
static int fits(int kind, int i) { return (kind == PC_OWN_GUNS || kind == PC_OWN_BULLETS) && i >= 0 && i < kCount[kind]; }

/* ---- what is known, under one lock that is only ever held for a copy --------------------------------------------------------------- */
typedef struct { int gun, bullet[PC_GUN_COUNT]; uint32_t own[N_KIND]; int used; } record;       /* used: a gun was picked in this slot once */
static const record kNew = { PC_GUN_AMP, { 0 }, { 1u << PC_GUN_AMP, 1u << PC_BULLET_ZAP }, 0 };
typedef struct { char dir[DIR_MAX], slot[SLOT_MAX]; int save; } event;
static struct {
    volatile int lock;
    record r; unsigned gen, written;                     /* gen goes up with every change; written = the one that is in the file */
    char dir[DIR_MAX], slot[SLOT_MAX];                   /* the file: "" = no slot yet */
    event ev[EV_MAX]; int n_ev;
    pc_guns_words w[N_KIND][PC_OWN_MAX];
} g = { .r = { PC_GUN_AMP, { 0 }, { 1u << PC_GUN_AMP, 1u << PC_BULLET_ZAP }, 0 } };
static int s_all = 1, s_fixed;                           /* s_fixed: a test run says what he starts with */
static void nap(int ms)
{
#ifdef _WIN32
    Sleep((DWORD)ms);
#else
    if (ms) usleep((useconds_t)ms * 1000u); else sched_yield();
#endif
}
static void lock(void) { for (int n = 0; __atomic_exchange_n(&g.lock, 1, __ATOMIC_ACQUIRE); n++) if (n > 200) nap(0); }
static void unlock(void) { __atomic_store_n(&g.lock, 0, __ATOMIC_RELEASE); }
/* (the lock is held in these) */
static int has(int kind, int i) { return g.w[kind][i].ready && (s_all || (g.r.own[kind] >> i & 1u)); }
static void apply(void) { pc_guns_choose(g.r.gun, g.r.bullet[g.r.gun]); }

int pc_guns_own_words(int kind, int i, pc_guns_words* out)
{
    memset(out, 0, sizeof *out); out->order = -1;
    if (!fits(kind, i)) return 0;
    lock(); *out = g.w[kind][i]; unlock();
    return out->name[0] != 0;
}
static int list(int kind, int* out)
{
    int n = 0;
    for (int i = 0; i < kCount[kind] && i < PC_OWN_MAX; i++) {
        const int o = g.w[kind][i].order;
        if (o < 0) continue;
        int k = n++;
        while (k > 0 && g.w[kind][out[k - 1]].order > o) { out[k] = out[k - 1]; k--; }
        out[k] = i;
    }
    return n;
}
int pc_guns_own_list(int kind, int out[PC_OWN_MAX]) { if (!fits(kind, 0)) return 0; lock(); const int n = list(kind, out); unlock(); return n; }
int pc_guns_own_has(int kind, int i) { if (!fits(kind, i)) return 0; lock(); const int h = has(kind, i); unlock(); return h; }
int pc_guns_own_used(void) { return __atomic_load_n(&g.r.used, __ATOMIC_RELAXED); }
int pc_guns_own_bullet_of(int gun) { if (!fits(PC_OWN_GUNS, gun)) return 0; lock(); const int b = g.r.bullet[gun]; unlock(); return b; }
void pc_guns_own_chosen(int* gun, int* bullet) { lock(); *gun = g.r.gun; *bullet = g.r.bullet[g.r.gun]; unlock(); }
static void choose(int gun, int bullet)
{
    record r = g.r;
    if (fits(PC_OWN_GUNS, gun) && has(PC_OWN_GUNS, gun)) r.gun = gun;
    if (r.gun != PC_GUN_AMP) r.used = 1;
    if (fits(PC_OWN_BULLETS, bullet) && has(PC_OWN_BULLETS, bullet)) r.bullet[r.gun] = bullet;
    if (memcmp(&r, &g.r, sizeof r)) { g.r = r; g.gen++; }
    apply();
}
void pc_guns_own_choose(int gun, int bullet) { lock(); choose(gun, bullet); unlock(); }
int pc_guns_own_next(int kind, int step)
{
    if (!fits(kind, 0) || !step) return -1;
    int l[PC_OWN_MAX], got = -1;
    lock();
    const int n = list(kind, l), now = kind == PC_OWN_GUNS ? g.r.gun : g.r.bullet[g.r.gun];
    int at = 0; while (at < n && l[at] != now) at++;
    for (int k = 1; k < n && got < 0; k++) {
        const int i = l[(((at + (step > 0 ? k : -k)) % n) + n) % n];
        if (i != now && has(kind, i)) got = i;
    }
    if (got >= 0) choose(kind == PC_OWN_GUNS ? got : -1, kind == PC_OWN_BULLETS ? got : -1);
    unlock();
    return got;
}
/* F8 and F9: the page's own next one, so the page marks what he holds */
void pc_guns_key(int which, char* text, int n)
{
    pc_guns_own_next(which ? PC_OWN_BULLETS : PC_OWN_GUNS, 1);
    int gun, bullet; pc_guns_own_chosen(&gun, &bullet);
    pc_guns_words w, b; pc_guns_own_words(PC_OWN_GUNS, gun, &w); pc_guns_own_words(PC_OWN_BULLETS, bullet, &b);
    const char* const gn = w.name[0] ? w.name : kPcgWeaponName[gun]; const char* const bn = b.name[0] ? b.name : kPcgBulletName[bullet];
    if (gun == PC_GUN_AMP) snprintf(text, (size_t)n, "%s", gn); else snprintf(text, (size_t)n, "%s, %s", gn, bn);
}
void pc_guns_own_give(int kind, int i)
{
    if (!fits(kind, i)) return;
    lock();
    if (!(g.r.own[kind] >> i & 1u)) { g.r.own[kind] |= 1u << i; g.gen++; }
    unlock();
}

/* ---- the words ---------------------------------------------------------------------------------------------------------------------- */
/* In the game's language, when that is Arabic: the port's own list has them (assets/lang/ar/menu.txt), plain letters in reading order;
 * inf2_rtl.c joins and orders them. Looked up here, on this file's own thread, so the page never waits for a file. */
#ifndef PC_GUNS_OWN_TEST
extern int ps3_lang_arabic(void);                                    /* runtime/ppu/ppu_fs_lang.h */
extern int ps3_lang_words(const char* en, char* out, size_t cap);    /* runtime/ppu/ppu_fs_arabic.h; 0 = not in the list */
#endif
static void in_arabic(char* s, size_t cap)
{
    char t[256];
    if (*s && ps3_lang_words(s, t, sizeof t) && strlen(t) < cap) memcpy(s, t, strlen(t) + 1);
}
static void words_parse(const char* t, pc_guns_words* w)
{
    while (*t) {
        const char* e = strchr(t, '\n'); const size_t n = e ? (size_t)(e - t) : strlen(t);
        char l[400]; const size_t m = n < sizeof l - 1 ? n : sizeof l - 1;
        memcpy(l, t, m); l[m] = 0; t += e ? n + 1 : n;
        char* s = l; while (*s == ' ' || *s == '\t') s++;
        if (s[0] != '#' || s[1] != ':') continue;
        char* v = strchr(s, '='); if (!v) continue;
        *v++ = 0; s += 2; while (*s == ' ' || *s == '\t') s++;
        for (char* q = v - 2; q >= s && (*q == ' ' || *q == '\t'); q--) *q = 0;
        while (*v == ' ' || *v == '\t') v++;
        for (char* q = v + strlen(v) - 1; q >= v && (*q == ' ' || *q == '\t' || *q == '\r'); q--) *q = 0;
        if (!strcmp(s, "name")) snprintf(w->name, sizeof w->name, "%s", v);
        else if (!strcmp(s, "line")) snprintf(w->line, sizeof w->line, "%s", v);
        else if (!strcmp(s, "locked")) snprintf(w->locked, sizeof w->locked, "%s", v);
        else if (!strcmp(s, "order")) { const int o = atoi(v); w->order = o < 0 ? 0 : o; }
        else if (!strcmp(s, "ready")) w->ready = atoi(v) != 0;
    }
}
static void words_look(const char* dir, int first)
{
    static long long when[N_KIND][PC_OWN_MAX]; static long size[N_KIND][PC_OWN_MAX];
    for (int k = 0; k < N_KIND; k++) for (int i = 0; i < kCount[k] && i < PC_OWN_MAX; i++) {
        char p[DIR_MAX + 64], text[8192]; struct stat st; long long t = 0; long z = -1;
        snprintf(p, sizeof p, "%s/%s.txt", dir, key_of(k, i));
        if (!stat(p, &st)) { t = (long long)st.st_mtime; z = (long)st.st_size; }
        if (!first && t == when[k][i] && z == size[k][i]) continue;
        when[k][i] = t; size[k][i] = z;
        pc_guns_words w; memset(&w, 0, sizeof w); w.order = -1; w.ready = 1;
        FILE* f = z >= 0 ? fopen(p, "rb") : NULL;
        if (f) { text[fread(text, 1, sizeof text - 1, f)] = 0; fclose(f); words_parse(text, &w); }
        else { w.ready = 0; if (k == PC_OWN_GUNS && i == PC_GUN_AMP) { snprintf(w.name, sizeof w.name, "AMP"); w.order = 0; w.ready = 1; } }
        if (!w.name[0]) snprintf(w.name, sizeof w.name, "%s", key_of(k, i));
#ifndef PC_GUNS_OWN_TEST
        if (k == PC_OWN_GUNS && i == PC_GUN_SHORT_FUSE && w.ready && !pc_gun_model_grip()) { w.ready = 0; snprintf(w.locked, sizeof w.locked, "Its file is missing: update the port."); }    /* (a gun nobody sees is no gun) */
#endif
        if (ps3_lang_arabic()) { in_arabic(w.name, sizeof w.name); in_arabic(w.line, sizeof w.line); in_arabic(w.locked, sizeof w.locked); }
        lock(); g.w[k][i] = w; unlock();
    }
}

/* ---- the slot's file ------------------------------------------------------------------------------------------------------------------ */
static int index_of(int kind, const char* key)
{
    if (kind == PC_OWN_GUNS && !strcmp(key, "glock")) return PC_GUN_SHORT_FUSE;      /* (its name in the files of the first test builds) */
    for (int i = 0; i < kCount[kind]; i++) if (!strcmp(key_of(kind, i), key)) return i;
    return -1;
}
static int record_parse(const char* t, record* r)        /* 1 = whole */
{
    int whole = 0; *r = kNew;
    while (*t) {
        const char* e = strchr(t, '\n'); const size_t n = e ? (size_t)(e - t) : strlen(t);
        char l[400], a[32], b[32]; const size_t m = n < sizeof l - 1 ? n : sizeof l - 1;
        memcpy(l, t, m); l[m] = 0; t += e ? n + 1 : n;
        int i, k;
        if (sscanf(l, "gun = %31s", a) == 1) { if ((i = index_of(PC_OWN_GUNS, a)) >= 0) r->gun = i; }
        else if (sscanf(l, "bullet %31s = %31s", a, b) == 2) { if ((i = index_of(PC_OWN_GUNS, a)) >= 0 && (k = index_of(PC_OWN_BULLETS, b)) >= 0) r->bullet[i] = k; }
        else if (sscanf(l, "has %31s", a) == 1) { for (k = 0; k < N_KIND; k++) if ((i = index_of(k, a)) >= 0) r->own[k] |= 1u << i; }
        else if (!strcmp(l, "used")) r->used = 1;
        else if (!strncmp(l, "end", 3)) whole = 1;
    }
    if (r->gun != PC_GUN_AMP) r->used = 1;
    return whole;
}
static int record_text(const record* r, const char* slot, char* o, size_t cap)
{
    int n = snprintf(o, cap, "# Cole's guns in the save slot %s. The port's own file: the game's save is not touched.\ngun = %s\n", slot, kPcgWeaponName[r->gun]);
    for (int i = 1; i < PC_GUN_COUNT; i++) n += snprintf(o + n, cap - (size_t)n, "bullet %s = %s\n", kPcgWeaponName[i], kPcgBulletName[r->bullet[i]]);
    for (int k = 0; k < N_KIND; k++) for (int i = 0; i < kCount[k]; i++) if (r->own[k] >> i & 1u) n += snprintf(o + n, cap - (size_t)n, "has %s\n", key_of(k, i));
    return n + snprintf(o + n, cap - (size_t)n, "%send\n", r->used ? "used\n" : "");
}
static int record_write(const char* dir, const char* slot, const record* r)
{
    char p[DIR_MAX + 80], q[DIR_MAX + 90], text[2048];
    const int n = record_text(r, slot, text, sizeof text);
    MKDIR(dir);
    snprintf(p, sizeof p, "%s/%s.txt", dir, slot); snprintf(q, sizeof q, "%s.new", p);
    FILE* f = fopen(q, "wb");
    if (!f) return 0;
    int ok = fwrite(text, 1, (size_t)n, f) == (size_t)n && !fflush(f);
#ifdef _WIN32
    ok = ok && !_commit(_fileno(f));
    ok = !fclose(f) && ok;
    ok = ok && MoveFileExA(q, p, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
#else
    ok = ok && !fsync(fileno(f));
    ok = !fclose(f) && ok;
    ok = ok && !rename(q, p);
#endif
    if (!ok) remove(q);
    return ok;
}
static int record_read(const char* dir, const char* slot, record* r)
{
    char p[DIR_MAX + 80], text[4096];
    snprintf(p, sizeof p, "%s/%s.txt", dir, slot);
    FILE* f = fopen(p, "rb");
    if (!f) return 0;
    text[fread(text, 1, sizeof text - 1, f)] = 0; fclose(f);
    return record_parse(text, r);
}
void pc_guns_own_slot(const char* save_root, const char* dir, int is_save)
{
    if (!pc_guns_on() || !save_root || !dir || !*dir) return;
    event e; memset(&e, 0, sizeof e); e.save = is_save;
    snprintf(e.dir, sizeof e.dir - 8, "%s", save_root);
    char* c = strstr(e.dir, "dev_hdd0"); if (!c || c == e.dir) return;
    strcpy(c, "guns");                                   /* <gamedata>/guns */
    size_t n = 0;
    for (; dir[n] && n < sizeof e.slot - 1; n++) { const char h = dir[n]; e.slot[n] = (h >= '0' && h <= '9') || (h >= 'A' && h <= 'Z') || (h >= 'a' && h <= 'z') || h == '-' || h == '_' ? h : '_'; }
    lock();
    if (g.n_ev == EV_MAX) { memmove(g.ev, g.ev + 1, sizeof g.ev[0] * (EV_MAX - 1)); g.n_ev--; }
    g.ev[g.n_ev++] = e;
    unlock();
}

/* The same folder as the shooting's (pc_guns.c): a player's own "guns" beside the program, else the shipped assets/guns there or up to four above */
static void words_find(const char* base, char* out, size_t cap, int (*there)(const char*))
{
    char d[DIR_MAX], up[16] = "";
    snprintf(out, cap, "%sguns", base);
    for (int i = 0; i < 5 && !there(out); i++, strcat(up, "../")) {
        snprintf(d, sizeof d, "%s%sassets/guns", base, up);
        if (there(d)) { snprintf(out, cap, "%s", d); return; }
    }
}
/* one turn of the thread (the test calls it itself) */
static void turn(const char* words_dir, int first)
{
    words_look(words_dir, first);
    for (;;) {
        event e; int any = 0;
        lock(); if (g.n_ev) { e = g.ev[0]; any = 1; memmove(g.ev, g.ev + 1, sizeof g.ev[0] * (size_t)--g.n_ev); } unlock();
        if (!any) break;
        record r; int got = 0;
        if (!e.save) got = record_read(e.dir, e.slot, &r);
        lock();
        const int other = strcmp(g.slot, e.slot) || strcmp(g.dir, e.dir), had = g.slot[0] != 0;
        memcpy(g.dir, e.dir, sizeof g.dir); memcpy(g.slot, e.slot, sizeof g.slot);
        if (e.save) { if (other) g.gen++; }              /* what he has goes along to the slot he saves to */
        else if (got && !s_fixed) {
            if (!has(PC_OWN_GUNS, r.gun)) r.gun = PC_GUN_AMP;             /* (a file from another version) */
            for (int i = 0; i < PC_GUN_COUNT; i++) if (!has(PC_OWN_BULLETS, r.bullet[i])) r.bullet[i] = PC_BULLET_ZAP;
            g.r = r; g.written = ++g.gen; apply();
        }
        else if (!got && had && other && !s_fixed) { g.r = kNew; g.written = ++g.gen; apply(); }
        const int gun = g.r.gun, b = g.r.bullet[gun];
        unlock();
        if (!e.save || other) fprintf(stderr, "[guns] save slot %s %s: %s%s%s%s\n", e.slot, e.save ? "saved to" : "loaded", kPcgWeaponName[gun], gun ? " with " : "", gun ? kPcgBulletName[b] : "", e.save || got ? "" : " (no file of its own yet)");
    }
    int gun, bullet; record r; char dir[DIR_MAX], slot[SLOT_MAX]; unsigned gen = 0; int write = 0;
    lock();
    pc_guns_chosen(&gun, &bullet);                       /* chosen past us (a key, a test): it counts as well */
    if (gun != g.r.gun || (gun && bullet != g.r.bullet[gun])) { g.r.gun = gun; g.r.bullet[gun] = bullet; if (gun != PC_GUN_AMP) g.r.used = 1; g.gen++; }
    if (g.slot[0] && g.gen != g.written) { write = 1; gen = g.gen; r = g.r; memcpy(dir, g.dir, sizeof dir); memcpy(slot, g.slot, sizeof slot); }
    unlock();
    if (write) {
        static int said;
        const int ok = record_write(dir, slot, &r);
        if (!ok && !said++) fprintf(stderr, "[guns] %s/%s.txt could not be written: the choice is kept until the game ends\n", dir, slot);
        lock(); g.written = gen; unlock();
    }
}
#ifndef PC_GUNS_OWN_TEST
static char s_words[DIR_MAX], s_beside[600];             /* the weapon files' folder; the program's, with its slash ("" = PS3_PC_GUNS_DIR says where) */
static int holds(const char* dir) { char p[DIR_MAX + 16]; struct stat st; snprintf(p, sizeof p, "%s/short_fuse.txt", dir); return !stat(p, &st); }
static void work(void)
{
    char was[DIR_MAX] = "?";
    for (int n = 0;; n = 1) {
        if (s_beside[0]) words_find(s_beside, s_words, sizeof s_words, holds);
        if (strcmp(was, s_words)) { snprintf(was, sizeof was, "%s", s_words); n = 0; fprintf(stderr, "[guns] the page's words: %s%s\n", s_words, holds(s_words) ? "" : " (no weapon files there: only the AMP)"); }
        turn(s_words, !n); nap(250);
    }
}
#ifdef _WIN32
static DWORD WINAPI worker(LPVOID u) { (void)u; work(); return 0; }
#else
static void* worker(void* u) { (void)u; work(); return 0; }
#endif
void pc_guns_own_start(void)
{
    static volatile int started;
    if (!pc_guns_on() || __atomic_exchange_n(&started, 1, __ATOMIC_ACQ_REL)) return;
    const char* a = getenv("PS3_PC_GUNS_OWN_ALL"); const char* e = getenv("PS3_PC_GUNS_DIR"); const char* st = getenv("PS3_PC_GUNS_START");
    s_all = !(a && a[0] == '0'); s_fixed = st && *st;
    if (e && *e) snprintf(s_words, sizeof s_words, "%s", e);
    else {
        snprintf(s_beside, sizeof s_beside, "./");
        char x[600];
#ifdef _WIN32
        const DWORD k = GetModuleFileNameA(NULL, x, sizeof x);
        char* c = k && k < sizeof x ? strrchr(x, '\\') : 0;
#else
        const ssize_t k = readlink("/proc/self/exe", x, sizeof x - 1); if (k > 0) x[k] = 0;
        char* c = k > 0 ? strrchr(x, '/') : 0;
#endif
        if (c) { c[1] = 0; snprintf(s_beside, sizeof s_beside, "%s", x); }
    }
#ifdef _WIN32
    HANDLE h = CreateThread(NULL, 0, worker, NULL, 0, NULL); if (h) CloseHandle(h);
#else
    pthread_t t; if (!pthread_create(&t, NULL, worker, NULL)) pthread_detach(t);
#endif
}
#endif
