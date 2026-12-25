/*
 * inf2_menu.c -- the port's settings inside the game's own Options screen (Pause > Options).
 *
 * The game draws everything: its rows, font, sounds, focus, highlight. This file only hands its script a longer
 * (or another) list of rows and looks after the rows that are ours. The settings come from the F2 menu's own rows
 * (include/ps3emu/ps3_menu_rows.h), so every setting there is here too and a change goes the same way.
 *
 *   OPTIONS              the game's own rows + PC SETTINGS
 *     PC SETTINGS        a button for each group: Display, Quality, World, ...
 *       <group>          its rows; a heading ("Advanced") is a button to a page of its own
 *
 * How the screen works (title knowledge, v1.04 EBOOT PPU-41a7d047..., read in the code and in the running game):
 *  - Menu object M (vtable 0x940018): [M+0x14]+0x10 = its name id, Options = 0x9D86. Items M+0x324 {ptr, count} of
 *    {id, widget, extra}; the focused id M+0x344.
 *  - Its script's list of rows: H = [M+0x3C8] {ptr to row objects, 16, 0x16, -1}. Row object {use count, 0, field
 *    types, record}; record (48 bytes): +0 id = the label's text id, +4 -> {value text ids, count, 7, -1} or 0.
 *  - 0x1CE5C8(M) puts the screen up: event 1973, at which the script builds a row for every entry of the list,
 *    then 0x1CCD74(M). The rows sit in a column (vtable 0x954120, the rows' parent at +0x1C); with the screen's items
 *    (0x1CDCF0) and the column (0x49384C) cleared, the same event builds another page in place. A row is a button when
 *     its id is in the one-entry set {0x7A2B4} whose header lies 16 bytes after the set of the four sliders.
 *  - What the pad does: M+0x334 {ptr, count} of {type, button mask, from id, to id}; type 0 moves the focus to `to`,
 *    2 and 3 send event 2009 to the script, which does not know our ids. So a button of ours gets type 0 and an id of
 *    its own to go to: the focus found there after the screen's frame = it was pressed.
 *  - A changed value: 0x490414(widget). Text ids are looked up by 0x39A118, which returns an entry {id, string, ..},
 *    the string being "key\0text\0". Back = 0x1CE83C(M).
 *  - Use counts must not reach 0: the script engine frees such a row.
 *
 * Nothing of the game's is changed for good: the list and the set get their own contents back when the screen
 * goes. When the list is not exactly the one known (the 16 ids), nothing is done and the log says so.
 * PS3_GAME_MENU=0: off, the game's own screen.
 */
#include "../../runtime/ppu/ppu_context.h"
#include "../../include/ps3emu/ppu_hooks.h"
#include "../../include/ps3emu/ps3_menu_rows.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern uint8_t* vm_base;
extern void* _sys_malloc(uint32_t size);      /* the guest heap; returns a guest address */
extern void* ps3_module_ppu_fn(uint32_t guest_addr);
extern int   vk_overlay_can_show(void);
extern int   ps3_lang_arabic(void);           /* runtime/ppu/ppu_fs_lang.h */
extern int   ps3_lang_words(const char* en, char* out, size_t cap);   /* runtime/ppu/ppu_fs_arabic.h */

typedef uint32_t __attribute__((aligned(1))) u32u;
static inline uint32_t R32(uint32_t ea) { return __builtin_bswap32(*(volatile const u32u*)(vm_base + ea)); }
static inline void W32(uint32_t ea, uint32_t v) { *(volatile u32u*)(vm_base + ea) = __builtin_bswap32(v); }
static inline int gptr(uint32_t a) { return a >= 0x10000u && a < 0xC0000000u; }

enum {
    FN_OPEN = 0x001CE5C8u, FN_SHOWN = 0x001CCD74u, FN_FRAME = 0x001CD0B8u, FN_BACK = 0x001CE83Cu, FN_GONE = 0x001CE940u,
    FN_CHANGED = 0x00490414u, FN_TEXT = 0x0039A118u, FN_EVENT = 0x0004CC00u, /* called, no hook */
    FN_FOCUS = 0x001CCF68u, FN_SELECT = 0x00490680u,
    TOC = 0x009DB730u, TOP_PAUSE = 0x00A7631Cu,
    NAME_OPTIONS = 0x9D86u, EV_OPEN = 1973u, FN_CLEAR_ITEMS = 0x001CDCF0u, FN_CLEAR_ROWS = 0x0049384Cu, VT_COLUMN = 0x00954120u,
    FN_CLEAR_VALUES = 0x0052B214u, VT_CHOICE = 0x00954890u, ID_SLIDER0 = 0x592Cu, ID_BUTTON = 0x7A2B4u,
    M_DEF = 0x14u, M_ITEMS = 0x324u, M_ACTIONS = 0x334u, M_FOCUS = 0x344u, M_LIST = 0x3C8u, W_INDEX = 0x580u,
};
static const uint32_t kGameRows[16] = {
    0x5915, 0x5918, 0x5913, 0x5914, 0x5919, 0x592E, 0x5928, 0x593F, 0x592C, 0x60C80, 0x60C7F, 0x60C7E, 0x60C7D, 0x5944, 0x804BF, 0x7A2B4 };

enum { PAGE_ROWS = 12,                        /* what fits above the button hints */
       TEXT_N = 2048, TEXT_SZ = 112, ARENA_N = 8, ARENA_SZ = 8192, DEPTH = 8, LABEL_MAX = 40 };   /* letters: a longer label takes two lines */
#define PRESSED_ID 0x50010000u                /* the focus goes here when a button of ours is pressed */
#define TEXT_ID 0x50000000u                   /* our text ids: the game's end below 0x100000 */

/* ---- calling the game from a hook: the guest's main thread, at a call boundary ------------------------------ */
static void gcall(ppu_context* c, uint32_t fn, uint32_t r3, uint32_t r4)
{
    static ppu_context saved[4];
    static int depth;
    ppu_hook_body f = (ppu_hook_body)ps3_module_ppu_fn(fn);
    if (!f || depth >= 4) return;
    ppu_context* s = &saved[depth++];
    memcpy(s, c, sizeof *s);
    c->gpr[2] = TOC; c->gpr[3] = r3; c->gpr[4] = (uint64_t)(int64_t)(int32_t)r4;
    c->gpr[5] = c->gpr[6] = c->gpr[7] = c->gpr[8] = 0;
    ppu_hook_call(c, f);
    memcpy(c, s, sizeof *s);
    depth--;
}

/* ---- state (the guest's main thread) ------------------------------------------------------------------------ */
typedef struct { int kind; char key[24]; char head[64]; int start; } Page;    /* where we are */
enum { PG_GAME, PG_GROUPS, PG_ROWS };
enum { GO_SET, GO_PRESS, GO_PAGE, GO_F2 };
typedef struct {
    int go; char key[24], row[64]; Page to;
    uint32_t id, val0;                        /* the label's text id, the first value's */
    int n_opts, cur, filled;
    unsigned seq;                             /* our last change of it (ps3_mrows_set) */
} Item;

static int s_on;
static uint32_t s_menu;                       /* the Options screen that is up, 0 = none */
static Page s_stack[DEPTH]; static int s_focus[DEPTH]; static int s_depth;   /* s_stack[s_depth] = the page shown */
static Item s_it[PAGE_ROWS + 1]; static int s_n;
static uint64_t s_hash;                       /* of the page's texts: another one = build the page again */
static uint32_t s_hdr, s_list, s_count, s_set, s_set_p, s_types;   /* the script's list and button set, as they were */
static ps3_mmenu* s_mm;
static int s_quiet, s_want_focus = -1, s_pressed = -1, s_last_focus = -1, s_back;
static uint32_t s_ent, s_str, s_arena; static unsigned s_text_k, s_arena_k;
static uint32_t s_ent8, s_entC; static int s_ent_like;   /* the rest of a text entry, from one of the game's */

static int is_options(uint32_t m)
{
    if (!gptr(m)) return 0;
    const uint32_t d = R32(m + M_DEF);
    return gptr(d) && R32(d + 0x10u) == NAME_OPTIONS;
}

/* ---- texts -------------------------------------------------------------------------------------------------- */
static int guest_mem(void)
{
    if (s_ent) return 1;
    const uint32_t a = (uint32_t)(uintptr_t)_sys_malloc(TEXT_N * 16u + TEXT_N * TEXT_SZ + ARENA_N * ARENA_SZ + 64u);
    if (!gptr(a)) { fprintf(stderr, "[menu] no guest memory: the game's Options stay as they are\n"); s_on = 0; return 0; }
    const uint32_t b = (a + 63u) & ~63u;
    memset(vm_base + b, 0, TEXT_N * 16u + TEXT_N * TEXT_SZ + ARENA_N * ARENA_SZ);
    s_str = b + TEXT_N * 16u; s_arena = s_str + TEXT_N * TEXT_SZ;
    s_ent = b;
    return 1;
}
/* Whole UTF-8 letters only, as many as fit. A mod's name can be anything: control characters, broken UTF-8, letters past
 * U+FFFF and the private ones the game's texts keep for button pictures and highlights (U+F000..) become '?'. */
static size_t text_clean(uint8_t* out, size_t cap, const char* text)
{
    const unsigned char* t = (const unsigned char*)text;
    size_t n = 0;
    while (*t) {
        const unsigned c = *t;
        const unsigned len = c < 0x80u ? 1u : (c & 0xE0u) == 0xC0u ? 2u : (c & 0xF0u) == 0xE0u ? 3u : 0u;
        unsigned v = c & (len == 1u ? 0x7Fu : len == 2u ? 0x1Fu : 0x0Fu), k = 1;
        while (k < len && (t[k] & 0xC0u) == 0x80u) v = v << 6 | (t[k++] & 0x3Fu);
        const int ok = len && k == len && v >= 0x20u && !(v >= 0x7Fu && v < 0xA0u) && !(len == 3u && v < 0x800u) && !(v >= 0xD800u && v < 0xF900u);
        const unsigned w = ok ? len : 1u;
        if (n + w > cap) break;
        if (ok) memcpy(out + n, t, len); else out[n] = '?';
        n += w; t += ok ? len : 1u;
        if (!ok) while ((*t & 0xC0u) == 0x80u) t++;
    }
    return n;
}
static uint32_t text_new(const char* t)
{
    const uint32_t k = s_text_k++ % TEXT_N, e = s_ent + k * 16u, s = s_str + k * TEXT_SZ;
    uint8_t* p = vm_base + s;
    const size_t n = text_clean(p + 2, TEXT_SZ - 4u, t);
    p[0] = 'k'; p[1] = 0; p[2 + n] = 0; p[3 + n] = 0;
    W32(e, TEXT_ID + k); W32(e + 4u, s); W32(e + 8u, s_ent8); W32(e + 12u, s_entC);
    return TEXT_ID + k;
}
static void hook_text(ppu_context* c, ppu_hook_body b)
{
    const uint32_t k = (uint32_t)c->gpr[4] - TEXT_ID;
    if (k < TEXT_N && s_ent) { c->gpr[3] = s_ent + k * 16u; return; }
    ppu_hook_call(c, b);
    if (!s_ent_like) {                        /* once: the rest of a text entry, as the game's have it */
        const uint32_t e = (uint32_t)c->gpr[3];
        if (gptr(e)) { s_ent8 = R32(e + 8u); s_entC = R32(e + 12u); s_ent_like = 1; }
    }
}

/* ---- the pages ---------------------------------------------------------------------------------------------- */
static const ps3_mgroup* group_of(const char* key)
{
    for (int i = 0; s_mm && i < s_mm->n; i++) if (!strcmp(s_mm->groups[i].key, key)) return &s_mm->groups[i];
    return NULL;
}
/* What a page shows: calls f for each row, in order. g, r: a setting's row; else a button to `to` named `name`. */
typedef struct { uint64_t h; int n; int build; } Walk;
static void hash_s(Walk* w, const char* s) { for (; *s; s++) w->h = (w->h ^ (uint8_t)*s) * 1099511628211ull; w->h = (w->h ^ 1u) * 1099511628211ull; }

/* The port's own words in the game's language, when that is Arabic: the F2 menu's list has them (assets/lang/ar/menu.txt), but for the
 * few that only stand here. Plain letters in reading order; inf2_rtl.c joins and orders them. */
static const char* tr(const char* t, char* b, size_t cap)
{
    static const char* const own[][2] = {
        { "PC settings", "إعدادات PC" }, { "All settings (F2 menu)", "كل الإعدادات (F2)" }, { "More", "المزيد" }, { " (restart)", " (بعد إعادة التشغيل)" },
    };
    if (!ps3_lang_arabic()) return t;
    for (unsigned i = 0; i < sizeof own / sizeof own[0]; i++) if (!strcmp(t, own[i][0])) return own[i][1];
    return ps3_lang_words(t, b, cap) ? b : t;
}
static int letters(const char* s) { int n = 0; for (; *s; s++) n += ((unsigned char)*s & 0xC0u) != 0x80u; return n; }
/* A label that stays on one line: without the part before ": ", without its remarks, at last cut. */
static void label_fit(char* out, size_t cap, const char* label, int restart, const char* end)
{
    const char* r = restart ? tr(" (restart)", NULL, 0) : "";
    if (*end && ps3_lang_arabic()) {                                  /* a name without an Arabic letter ("V-Sync") in the Arabic page: its colon stands on its left */
        const char* p = label; while (*p && (unsigned char)*p < 0x80u) p++;
        if (!*p && !restart) { snprintf(out, cap, "%s%s", end, label); return; }
    }
    const char* tail = strstr(label, ": ");
    snprintf(out, cap, "%s%s%s", label, r, end);
    if (letters(out) <= LABEL_MAX) return;
    if (tail && tail[2]) { label = tail + 2; snprintf(out, cap, "%s%s%s", label, r, end); if (letters(out) <= LABEL_MAX) return; }
    snprintf(out, cap, "%s%s", label, end);
    if (letters(out) <= LABEL_MAX) return;
    const char* q = strstr(label, " (");
    if (q) { snprintf(out, cap, "%.*s%s", (int)(q - label), label, end); if (letters(out) <= LABEL_MAX) return; }
    int k = 0, n = LABEL_MAX - 3 - letters(end);
    for (; label[k]; k++) if (((unsigned char)label[k] & 0xC0u) != 0x80u && n-- == 0) break;      /* at the start of a UTF-8 letter, never inside one */
    snprintf(out, cap, "%.*s...%s", k, label, end);
}

static void put(Walk* w, int go, const ps3_mgroup* g, const ps3_mrow* r, const char* name, const Page* to)
{
    if (w->n > PAGE_ROWS) return;
    const int i = w->n++;
    hash_s(w, r ? r->id : name); hash_s(w, r ? r->label : name);
    for (int o = 0; r && o < r->n_opts; o++) hash_s(w, r->opts[o]);
    if (!w->build) return;
    Item* it = &s_it[i];
    memset(it, 0, sizeof *it);
    it->go = go;
    if (to) it->to = *to;
    char b[192], t[256];
    if (r) {
        snprintf(it->key, sizeof it->key, "%s", g->key);
        snprintf(it->row, sizeof it->row, "%s", r->id);
        it->n_opts = r->n_opts; it->cur = r->cur;
        if (r->kind == PS3_MROW_CHOICE) label_fit(b, sizeof b, tr(r->label, t, sizeof t), r->restart, ":");
        else label_fit(b, sizeof b, tr(r->label, t, sizeof t), 0, "");
    } else label_fit(b, sizeof b, tr(name, t, sizeof t), 0, "");
    it->id = text_new(b);
    for (int o = 0; r && o < r->n_opts; o++) { const uint32_t v = text_new(tr(r->opts[o], t, sizeof t)); if (!o) it->val0 = v; }
}

static void walk_page(const Page* p, Walk* w)
{
    w->h = 1469598103934665603ull; w->n = 0;
    if (p->kind == PG_GAME) {
        Page to; memset(&to, 0, sizeof to); to.kind = PG_GROUPS;
        put(w, GO_PAGE, NULL, NULL, "PC settings", &to);
        return;
    }
    if (p->kind == PG_GROUPS) {
        for (int i = 0; s_mm && i < s_mm->n && w->n < PAGE_ROWS - 1; i++) {
            Page to; memset(&to, 0, sizeof to); to.kind = PG_ROWS;
            snprintf(to.key, sizeof to.key, "%s", s_mm->groups[i].key);
            put(w, GO_PAGE, NULL, NULL, s_mm->groups[i].name, &to);
        }
        put(w, GO_F2, NULL, NULL, "All settings (F2 menu)", NULL);
        return;
    }
    /* a group's rows up to its first heading, then the headings as buttons; or one heading's rows */
    const ps3_mgroup* g = group_of(p->key);
    if (!g) return;
    int idx[256], n = 0, in = !p->head[0];
    for (int i = 0; i < g->n && n < 256; i++) {
        const ps3_mrow* r = &g->rows[i];
        if (r->kind == PS3_MROW_HEAD) {
            if (p->head[0]) { if (in) break; in = !strcmp(r->label, p->head); continue; }
            in = 0;
            if (i + 1 < g->n && g->rows[i + 1].kind != PS3_MROW_HEAD) idx[n++] = i;   /* a heading with rows */
        } else if (in) idx[n++] = i;
    }
    const int left = n - p->start, show = left > PAGE_ROWS ? PAGE_ROWS - 1 : left;
    for (int k = p->start; k < p->start + show; k++) {
        const ps3_mrow* r = &g->rows[idx[k]];
        if (r->kind == PS3_MROW_HEAD) {
            Page to = *p; to.start = 0; snprintf(to.head, sizeof to.head, "%s", r->label);
            put(w, GO_PAGE, NULL, NULL, r->label, &to);
        } else put(w, r->kind == PS3_MROW_BUTTON ? GO_PRESS : GO_SET, g, r, NULL, NULL);
    }
    if (left > show) { Page to = *p; to.start = p->start + show; put(w, GO_PAGE, NULL, NULL, "More", &to); }
}
static uint64_t page_hash(const Page* p) { Walk w = { 0 }; walk_page(p, &w); return w.h; }

/* ---- the script's list -------------------------------------------------------------------------------------- */
static void list_restore(void)
{
    /* (a list without our rows in it is not ours any more: its script was loaded again) */
    if (s_hdr && R32(s_hdr) - s_arena < ARENA_N * ARENA_SZ) { W32(s_hdr, s_list); W32(s_hdr + 4u, s_count); W32(s_set, s_set_p); W32(s_set + 4u, 1u); }
    s_hdr = 0;
}
static int list_find(uint32_t m)
{
    const uint32_t h = R32(m + M_LIST);
    static int said;
    if (!gptr(h) || (h & 3u)) goto no;
    const uint32_t p = R32(h), n = R32(h + 4u);
    if (!gptr(p) || n != 16u) goto no;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t o = R32(p + 4u * i), d = gptr(o) ? R32(o + 12u) : 0;
        if (!gptr(d) || R32(d) != kGameRows[i]) goto no;
    }
    uint32_t set = 0;
    for (uint32_t a = h + 16u; a < h + 0xC00u && !set; a += 4u)
        if (R32(a + 4u) == 4u && R32(a + 8u) == 7u && R32(a + 12u) == ~0u && gptr(R32(a)) && R32(R32(a)) == ID_SLIDER0 &&
            R32(a + 20u) == 1u && gptr(R32(a + 16u)) && R32(R32(a + 16u)) == ID_BUTTON) set = a + 16u;
    if (!set) goto no;
    s_hdr = h; s_list = p; s_count = n; s_set = set; s_set_p = R32(set); s_types = R32(R32(p) + 8u);
    return 1;
no:
    if (!said) { said = 1; fprintf(stderr, "[menu] the Options screen's list is not the one known: the game's own screen, unchanged\n"); }
    return 0;
}
/* the page's rows for the script's next build of the screen */
static int page_list(uint32_t m)
{
    if (!guest_mem()) return 0;
    list_restore();
    if (!list_find(m)) return 0;
    const Page* p = &s_stack[s_depth];
    Walk w = { 0 }; w.build = 1;
    walk_page(p, &w);
    s_n = w.n; s_hash = w.h;
    uint32_t a = s_arena + (s_arena_k++ % ARENA_N) * ARENA_SZ;
    const uint32_t game = p->kind == PG_GAME ? s_count : 0u, rows = a, set = a + 4u * (game + (uint32_t)s_n);
    a = set + 4u * (1u + (uint32_t)s_n);
    for (uint32_t i = 0; i < game; i++) W32(rows + 4u * i, R32(s_list + 4u * i));
    W32(set, ID_BUTTON);
    uint32_t nset = 1;
    for (int i = 0; i < s_n; i++) {
        const Item* it = &s_it[i];
        const uint32_t obj = a, rec = a + 16u, vh = a + 64u, v = a + 80u;
        a = v + 4u * (uint32_t)it->n_opts;
        W32(obj, 0x10000u); W32(obj + 4u, 0); W32(obj + 8u, s_types); W32(obj + 12u, rec);
        for (uint32_t k = 0; k < 48u; k += 4u) W32(rec + k, 0);
        W32(rec, it->id);
        if (it->go == GO_SET) {
            W32(rec + 4u, vh);
            W32(vh, v); W32(vh + 4u, (uint32_t)it->n_opts); W32(vh + 8u, 7u); W32(vh + 12u, ~0u);
            for (int o = 0; o < it->n_opts; o++)
                W32(v + 4u * (uint32_t)o, TEXT_ID + (it->val0 - TEXT_ID + (uint32_t)o) % TEXT_N);
        } else W32(set + 4u * nset++, it->id);
        W32(rows + 4u * (game + (uint32_t)i), obj);
    }
    W32(s_hdr, rows); W32(s_hdr + 4u, game + (uint32_t)s_n);
    W32(s_set, set); W32(s_set + 4u, nset);
    return 1;
}

static uint32_t widget_of(uint32_t m, uint32_t id)
{
    const uint32_t p = R32(m + M_ITEMS), n = R32(m + M_ITEMS + 4u);
    for (uint32_t i = 0; i < n && i < 64u && gptr(p); i++) if (R32(p + 12u * i) == id) return R32(p + 12u * i + 4u);
    return 0;
}
static int item_of_id(uint32_t id) { for (int i = 0; i < s_n; i++) if (s_it[i].id == id) return i; return -1; }

/* the rows' values, and the focus, once the script has made the rows */
static void page_fill(ppu_context* c, uint32_t m)
{
    for (int i = 0; i < s_n; i++) {
        Item* it = &s_it[i];
        if (it->filled) continue;
        const uint32_t w = widget_of(m, it->id);
        if (!gptr(w)) continue;
        it->filled = 1;
        if (it->go == GO_SET) { s_quiet++; gcall(c, FN_SELECT, w, (uint32_t)it->cur); s_quiet--; continue; }
        const uint32_t p = R32(m + M_ACTIONS), n = R32(m + M_ACTIONS + 4u);
        int found = 0;
        for (uint32_t k = 0; k < n && k < 256u && gptr(p); k++) {
            const uint32_t a = p + 16u * k, type = R32(a);
            if (R32(a + 8u) == it->id && (type == 2u || type == 3u)) { W32(a, 0); W32(a + 12u, PRESSED_ID); found = 1; }
        }
        if (!found) fprintf(stderr, "[menu] the button %d of the page has no action (%u actions)\n", i, n);
    }
    if (s_want_focus >= 0 && s_want_focus < s_n && gptr(widget_of(m, s_it[s_want_focus].id))) {
        gcall(c, FN_FOCUS, m, s_it[s_want_focus].id);
        s_want_focus = -1;
    }
}
/* The game keeps row widgets for the next screen, a choice's values with them: ours out again */
static void values_clear(ppu_context* c, uint32_t m)
{
    const uint32_t p = R32(m + M_ITEMS), n = R32(m + M_ITEMS + 4u);
    s_quiet++;
    for (uint32_t i = 0; i < n && i < 64u && gptr(p); i++) {
        const uint32_t w = R32(p + 12u * i + 4u);
        if (gptr(w) && R32(w) == VT_CHOICE) gcall(c, FN_CLEAR_VALUES, w, 0);
    }
    s_quiet--;
}
/* the rows of the page before away: the script only does that when the screen goes */
static void page_clear(ppu_context* c, uint32_t m)
{
    values_clear(c, m);
    const uint32_t p = R32(m + M_ITEMS), n = R32(m + M_ITEMS + 4u);
    uint32_t col = 0;
    for (uint32_t i = 0; i < n && i < 64u && gptr(p) && !col; i++) {
        uint32_t w = R32(p + 12u * i + 4u);
        for (int up = 0; up < 6 && gptr(w) && !col; up++) { if (R32(w) == VT_COLUMN) col = w; w = R32(w + 0x1Cu); }
    }
    gcall(c, FN_CLEAR_ITEMS, m, 0);
    if (col) gcall(c, FN_CLEAR_ROWS, col, 0);
    else fprintf(stderr, "[menu] the rows' column was not found\n");
}
static void page_build(ppu_context* c, uint32_t m, int focus)
{
    if (!page_list(m)) return;
    s_want_focus = focus < 0 ? 0 : focus >= s_n ? s_n - 1 : focus;
    page_clear(c, m);
    const uint32_t left = R32(m + M_ACTIONS + 4u);
    gcall(c, FN_EVENT, m, EV_OPEN);           /* the script builds the screen from the list */
    gcall(c, FN_SHOWN, m, 0);
    page_fill(c, m);
    const Page* p = &s_stack[s_depth];
    fprintf(stderr, "[menu] page %s%s%s%s: %d rows (%u actions kept, %u now)\n", p->kind == PG_GAME ? "Options" : p->kind == PG_GROUPS ? "PC settings" : p->key,
            p->head[0] ? " > " : "", p->head, p->start ? " (more)" : "", s_n, left, R32(m + M_ACTIONS + 4u));
}
static void page_go(ppu_context* c, uint32_t m, const Page* to)
{
    if (s_depth + 1 >= DEPTH) return;
    s_stack[++s_depth] = *to;
    page_build(c, m, 0);
}

/* ---- the hooks ---------------------------------------------------------------------------------------------- */
static void hook_open(ppu_context* c, ppu_hook_body b)
{
    const uint32_t m = (uint32_t)c->gpr[3];
    if (s_on && is_options(m) && vk_overlay_can_show()) {
        memset(s_stack, 0, sizeof s_stack); memset(s_focus, 0, sizeof s_focus);
        s_depth = 0; s_pressed = -1; s_back = 0; s_want_focus = -1; s_n = 0;
        ps3_mrows_want();
        s_menu = page_list(m) ? m : 0;
        if (s_menu) fprintf(stderr, "[menu] Options opened: the game's rows and %d of ours\n", s_n);
    }
    ppu_hook_call(c, b);
}
static void hook_gone(ppu_context* c, ppu_hook_body b)
{
    if (s_menu && (uint32_t)c->gpr[3] == s_menu) {
        if (s_depth > 0) values_clear(c, s_menu);
        list_restore();
        s_menu = 0; s_n = 0; s_depth = 0;
        ps3_mrows_free(s_mm); s_mm = NULL;
    }
    ppu_hook_call(c, b);
}
static void hook_back(ppu_context* c, ppu_hook_body b)
{
    if (s_menu && (uint32_t)c->gpr[3] == s_menu && s_depth > 0 && !s_back) { s_back = 1; return; }   /* a page of ours: one page up */
    ppu_hook_call(c, b);
}
static void hook_changed(ppu_context* c, ppu_hook_body b)
{
    const uint32_t w = (uint32_t)c->gpr[3];
    if (s_menu && s_n) for (int i = 0; i < s_n; i++) {
        Item* it = &s_it[i];
        if (it->go != GO_SET || widget_of(s_menu, it->id) != w) continue;
        const int v = it->n_opts ? (((int32_t)R32(w + W_INDEX) % it->n_opts) + it->n_opts) % it->n_opts : 0;
        if (!s_quiet && it->filled && v != it->cur) { it->cur = v; it->seq = ps3_mrows_set(it->key, it->row, v); }
        break;
    }
    ppu_hook_call(c, b);
}

static void frame(ppu_context* c, uint32_t m)
{
    ps3_mrows_want();
    page_fill(c, m);
    const unsigned gen = ps3_mrows_gen();
    if (gen && (!s_mm || s_mm->gen != gen)) {
        ps3_mmenu* n = ps3_mrows_copy();
        if (n) {
            ps3_mrows_free(s_mm); s_mm = n;
            const Page* p = &s_stack[s_depth];
            if (p->kind != PG_GAME && page_hash(p) != s_hash) {     /* rows came or went (a setting that needs another one) */
                const int f = item_of_id(R32(m + M_FOCUS));
                char row[64] = ""; if (f >= 0) memcpy(row, s_it[f].row, sizeof row);
                page_build(c, m, f);
                for (int i = 0; row[0] && i < s_n; i++)
                    if (!strcmp(s_it[i].row, row) && i != f) gcall(c, FN_FOCUS, m, s_it[i].id);
            } else if (p->kind == PG_ROWS) {                        /* values changed elsewhere: the preset, F1, the F2 menu */
                const ps3_mgroup* g = group_of(p->key);
                for (int i = 0; g && i < s_n; i++) {
                    Item* it = &s_it[i];
                    if (it->go != GO_SET || !it->filled || (int)(n->applied - it->seq) < 0) continue;
                    for (int k = 0; k < g->n; k++) if (!strcmp(g->rows[k].id, it->row)) {
                        if (g->rows[k].cur != it->cur) {
                            it->cur = g->rows[k].cur;
                            const uint32_t w = widget_of(m, it->id);
                            if (gptr(w)) { s_quiet++; gcall(c, FN_SELECT, w, (uint32_t)it->cur); s_quiet--; }
                        }
                        break;
                    }
                }
            }
        }
    }
    if (R32(m + M_FOCUS) == PRESSED_ID) {                           /* a button of ours: the focus back on it, then what it does */
        s_pressed = s_last_focus;
        if (s_pressed >= 0 && s_pressed < s_n) gcall(c, FN_FOCUS, m, s_it[s_pressed].id);
    } else s_last_focus = item_of_id(R32(m + M_FOCUS));
    if (s_back) {
        s_back = 0; s_pressed = -1;
        if (s_depth > 0) { s_depth--; page_build(c, m, s_focus[s_depth]); }
    }
    if (s_pressed >= 0 && s_pressed < s_n) {
        const Item it = s_it[s_pressed];
        if (it.go == GO_PAGE && !s_mm) return;                      /* the rows are on their way */
        s_focus[s_depth] = s_pressed; s_pressed = -1;
        if (it.go == GO_PAGE) page_go(c, m, &it.to);
        else if (it.go == GO_PRESS) ps3_mrows_set(it.key, it.row, -1);
        else if (it.go == GO_F2) ps3_mrows_set("", "", -1);
    }
}
static void hook_frame(ppu_context* c, ppu_hook_body b)
{
    const uint32_t m = (uint32_t)c->gpr[3];
    ppu_hook_call(c, b);
    if (s_menu && m == s_menu) frame(c, m);
    else if (R32(TOP_PAUSE)) ps3_mrows_want();   /* the pause menu is up: have the rows ready before Options is opened */
}

void inf2_menu_install(void)
{
    const char* e = getenv("PS3_GAME_MENU");
    if (e && e[0] == '0' && !e[1]) { fprintf(stderr, "[menu] PC settings in the game's Options: off (PS3_GAME_MENU=0)\n"); return; }
    static const uint32_t need[] = { FN_OPEN, FN_FRAME, FN_BACK, FN_GONE, FN_CHANGED, FN_TEXT };
    for (unsigned i = 0; i < sizeof need / sizeof need[0]; i++)
        if (!ppu_hook_exists(need[i])) { fprintf(stderr, "[menu] PC settings in the game's Options: not in this build (no hook slot 0x%08X)\n", need[i]); return; }
    s_on = 1;
    ppu_hook_set(FN_OPEN, hook_open);
    ppu_hook_set(FN_FRAME, hook_frame);
    ppu_hook_set(FN_BACK, hook_back);
    ppu_hook_set(FN_GONE, hook_gone);
    ppu_hook_set(FN_CHANGED, hook_changed);
    ppu_hook_set(FN_TEXT, hook_text);
    fprintf(stderr, "[menu] PC settings in the game's Options: on (PS3_GAME_MENU)\n");
}
