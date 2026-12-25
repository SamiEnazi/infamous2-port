/*
 * inf2_rtl.c -- Arabic in the game's own text (PS3_TEXT_LANG=arabic)
 *
 * The Arabic files (runtime/ppu/ppu_fs_lang.h) hold every string joined, in reading order, with codes of our own that the
 * letters we add to the game's fonts answer to. So the game measures and wraps an Arabic text as it does any other. Two
 * things are left, and are done here, at the two functions every text of the game passes (subtitles, HUD, menus):
 *
 *   0x0011E0F4  the layout: text -> glyph records + lines.
 *       before: a number's plural form is chosen (the game has put its value into the string by now), and Arabic that comes
 *               from the port's own rows (plain Unicode) is joined;
 *       after:  the glyph records of each finished line are put into the order they are drawn in.
 *   0x0011EBBC  the drawing: a left aligned Arabic text stands on the right of its box, unless it is wider than the box
 *               (kPlace: the few boxes where that is not the place).
 *
 * Nothing is hooked unless Arabic is the text language and its files are there: every other language runs the game's code
 * untouched. The rules are those of work/maps/arabic/scripts/rtl.py, which holds the examples they were checked with.
 *
 * Layout object L: +0x00 font slot {body or title font, icon font}, +0x04 glyph records {u16 code, u16 index << 1 | icon,
 * f32 advance}, +0x20 lines {u16 count, u16, f32 width}, +0x24 line count, +0xB0 box width, +0xB8 widest line, +0xC0 scale.
 * Font: +0x1C units per pixel, +0x24 glyphs, 24 bytes each, ascending: first u16 the code, u16 at 14 the advance; +0x28 count.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef INF2_RTL_TEST
#include "../../runtime/ppu/ppu_context.h"
#include "../../include/ps3emu/ppu_hooks.h"
#include "../../include/ps3emu/ps3_plain_text.h"

extern uint8_t* vm_base;
extern void* _sys_malloc(uint32_t size);      /* libs/system/sysPrxForUser.c: the guest heap; returns a guest EA */
extern int ps3_lang_arabic(void);             /* runtime/ppu/ppu_fs_lang.h */

typedef uint32_t __attribute__((aligned(1))) rt_u32u;
typedef uint16_t __attribute__((aligned(1))) rt_u16u;
static inline uint32_t R32(uint32_t ea) { return __builtin_bswap32(*(const rt_u32u*)(vm_base + ea)); }
static inline uint16_t R16(uint32_t ea) { return __builtin_bswap16(*(const rt_u16u*)(vm_base + ea)); }
static inline void W32(uint32_t ea, uint32_t v) { *(rt_u32u*)(vm_base + ea) = __builtin_bswap32(v); }
static inline void W16(uint32_t ea, uint16_t v) { *(rt_u16u*)(vm_base + ea) = __builtin_bswap16(v); }
static inline float RF(uint32_t ea) { const uint32_t v = R32(ea); float f; memcpy(&f, &v, 4); return f; }
static inline void WF(uint32_t ea, float f) { uint32_t v; memcpy(&v, &f, 4); W32(ea, v); }
static inline int gptr(uint32_t a) { return a >= 0x10000u && a < 0xC0000000u; }

enum { FN_LAYOUT = 0x0011E0F4u, FN_DRAW = 0x0011EBBCu, MAX_G = 4096, BUF = 8192 };
enum { PL_BEGIN = 0xE0E0u, PL_ZERO, PL_ONE, PL_TWO, PL_FEW, PL_MANY, PL_OTHER, PL_END };
static ppu_hook_fn s_prev_layout, s_prev_draw;
#else
enum { PL_BEGIN = 0xE0E0u, PL_ZERO, PL_ONE, PL_TWO, PL_FEW, PL_MANY, PL_OTHER, PL_END };
#endif

/* ---- rules on codes (no guest memory: engine/libs/game/tests/test_inf2_rtl.c runs them) ----------------------------- */
static inline int is_rtl(uint32_t c) { return c >= 0x500u && c < 0x800u; }
static inline int is_digit(uint32_t c) { return c >= '0' && c <= '9'; }
static inline int is_latin(uint32_t c)
{
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= 0xC0u && c < 0x500u && c != 0xD7u && c != 0xF7u);
}
static inline int one_of(uint32_t c, const char* s) { return c && c < 0x80u && strchr(s, (int)c) != NULL; }
static uint32_t mirror(uint32_t c)
{
    static const uint16_t k[][2] = { {'(',')'}, {'[',']'}, {'{','}'}, {'<','>'}, {0xAB,0xBB}, {0x2039,0x203A} };
    for (unsigned i = 0; i < sizeof k / sizeof k[0]; i++) { if (c == k[i][0]) return k[i][1]; if (c == k[i][1]) return k[i][0]; }
    return c;
}

/* lv[i] = 1: right to left; 2: stays left to right (Latin words, numbers and what belongs to them). One line. */
static void rtl_levels(const uint16_t* c, int n, uint8_t* lv)
{
    /* k: 'R' 'L' 'N' (number) or 0 = neither; kept in lv until the end */
    uint8_t* k = lv;
    for (int i = 0; i < n; i++) k[i] = is_rtl(c[i]) ? 'R' : is_latin(c[i]) ? 'L' : is_digit(c[i]) ? 'N' : 0;
    for (int i = 1; i < n - 1; i++)                              /* inside a number: 1,204  2.5  12:30  3/5  10-20 */
        if (!k[i] && one_of(c[i], ",.:/-") && is_digit(c[i - 1]) && is_digit(c[i + 1])) k[i] = 'N';
    for (int i = 0; i < n; i++) {                                /* touching a number: 50%  #3  $5 */
        if (k[i] != 'N') continue;
        for (int j = i + 1; j < n && !k[j] && (c[j] == '%' || c[j] == 0xB0u || c[j] == '$' || c[j] == 0x20ACu); j++) k[j] = 'N';
        for (int j = i - 1; j >= 0 && !k[j] && (c[j] == '#' || c[j] == '$' || c[j] == 0x20ACu); j--) k[j] = 'N';
    }
    for (int i = 0; i < n - 1; i++)                              /* a sign before a number, not a dash after a word */
        if (!k[i] && (c[i] == '+' || c[i] == '-') && k[i + 1] == 'N' && (i == 0 || c[i - 1] == ' ' || c[i - 1] == 0xA0u || c[i - 1] == '(')) k[i] = 'N';
    uint8_t last = 'R';                                          /* a number after a Latin word belongs to it: FSR 3 */
    for (int i = 0; i < n; i++) {
        if (k[i] == 'R' || k[i] == 'L') last = k[i];
        else if (k[i] == 'N' && last == 'L') k[i] = 'L';
    }
    for (int i = 0; i < n; ) {                                   /* what stands between two Latin pieces goes with them */
        if (k[i]) { i++; continue; }
        int j = i, plain = 1;
        while (j < n && !k[j]) { if (!one_of(c[j], " +-/x*=&'")) plain = 0; j++; }
        const uint8_t a = i > 0 && j < n ? k[i - 1] : 'R', b = i > 0 && j < n ? k[j] : 'R';
        const int both = (a == 'L' && b == 'L') || (a != 'R' && b != 'R' && plain);      /* 1920 x 1080, 30 / 60 */
        /* small letters mark a neutral that was settled: the bracket rule below asks for real Latin */
        for (; i < j; i++) k[i] = both ? 'l' : 'r';
    }
    int st[32], ns = 0;                                          /* a pair of brackets stands on one level: FSR (3.1) */
    for (int i = 0; i < n; i++) {
        if (one_of(c[i], "([{")) { if (ns < 32) st[ns++] = i; }
        else if (one_of(c[i], ")]}") && ns) {
            const int j = st[--ns];
            const int li = k[i] != 'R' && k[i] != 'r', lj = k[j] != 'R' && k[j] != 'r';
            if (li == lj) continue;
            int inner = 1;
            for (int q = j + 1; q < i; q++) if (k[q] == 'R' || k[q] == 'r') inner = 0;
            const int before = (j > 0 && (k[j - 1] == 'L' || k[j - 1] == 'l')) || (j > 1 && c[j - 1] == ' ' && (k[j - 2] == 'L' || k[j - 2] == 'l'));
            k[i] = k[j] = inner && before ? 'l' : 'r';
            if (inner && before && c[j - 1] == ' ') k[j - 1] = 'l';
        }
    }
    for (int i = 0; i < n; i++) lv[i] = k[i] == 'R' || k[i] == 'r' ? 1 : 2;
}

/* at[p] = which glyph of the line is drawn at place p, from left to right. */
static void rtl_order(const uint8_t* lv, int n, uint16_t* at)
{
    int p = 0;
    for (int i = n - 1; i >= 0; ) {
        if (lv[i] == 1) { at[p++] = (uint16_t)i--; continue; }
        int j = i;
        while (j >= 0 && lv[j] == 2) j--;
        for (int q = j + 1; q <= i; q++) at[p++] = (uint16_t)q;
        i = j;
    }
}

/* The Arabic class of a number as the game wrote it ("12", "1,204", "2.5"): PL_ZERO .. PL_OTHER. */
static uint32_t rtl_plural(const uint16_t* s, int n)
{
    uint32_t v = 0; int d = 0, i = 0;
    while (i < n && (s[i] == ' ' || s[i] == '+' || s[i] == '-')) i++;
    for (; i < n; i++) {
        if (s[i] == ',' || s[i] == ' ') continue;
        if (!is_digit(s[i])) return PL_OTHER;
        v = v >= 1000000u ? v % 1000u + 1000u : v; v = v * 10u + (s[i] - '0'); d++;      /* only the last digits and "over 2" count */
    }
    if (!d) return PL_OTHER;
    const uint32_t r = v % 100u;
    return v == 0 ? PL_ZERO : v == 1 ? PL_ONE : v == 2 ? PL_TWO : r >= 3 && r <= 10 ? PL_FEW : r >= 11 ? PL_MANY : PL_OTHER;
}

/* Every plural group -> its fitting form; an inner group first. In place; returns the new length. */
static int rtl_pick_plural(uint16_t* t, int n)
{
    for (;;) {
        int e = 0;
        while (e < n && t[e] != PL_END) e++;
        if (e == n) return n;
        int b = e;
        while (b >= 0 && t[b] != PL_BEGIN) b--;
        if (b < 0) { memmove(t + e, t + e + 1, (size_t)(n - e - 1) * 2); n--; continue; }
        int m = b + 1;
        while (m < e && !(t[m] >= PL_ZERO && t[m] <= PL_OTHER)) m++;
        const uint32_t want = rtl_plural(t + b + 1, m - b - 1);
        int from = -1, to = -1, ofrom = e, oto = e;              /* the wanted form, and "other" */
        for (int i = m; i < e; ) {
            int j = i + 1;
            while (j < e && !(t[j] >= PL_ZERO && t[j] <= PL_OTHER)) j++;
            if (t[i] == want) { from = i + 1; to = j; }
            if (t[i] == PL_OTHER) { ofrom = i + 1; oto = j; }
            i = j;
        }
        if (from < 0) { from = ofrom; to = oto; }
        const int len = to - from;
        memmove(t + b, t + from, (size_t)len * 2);
        memmove(t + b + len, t + e + 1, (size_t)(n - e - 1) * 2);
        n = b + len + (n - e - 1);
    }
}

/* Plain Arabic letters -> our joined codes; vowel marks are left out. In place (never longer); returns the new length. */
static int forms_of(uint32_t c, uint32_t* first)                 /* 0 = no letter; 1 stands alone, 2 joins back, 4 joins both ways */
{
    static const uint8_t two[] = { 0x22,0x23,0x24,0x25,0x27,0x29,0x2F,0x30,0x31,0x32,0x48,0x49 };
    if (c < 0x621u || c > 0x64Au || (c > 0x63Au && c < 0x641u)) return 0;
    uint32_t at = 0xFE80u; int k = 1;
    for (uint32_t x = 0x621u; ; x++) {
        if (x == 0x63Bu) x = 0x641u;
        k = x == 0x621u ? 1 : 4;
        for (unsigned i = 0; i < sizeof two; i++) if (x == 0x600u + two[i]) k = 2;
        if (x == c) break;
        at += (uint32_t)k;
    }
    *first = at;
    return k;
}
static int rtl_join(uint16_t* t, int n)
{
    int w = 0, prev = 0;                                          /* prev: the letter before reaches out to this one */
    #define MARK(c) (((c) >= 0x64Bu && (c) <= 0x652u) || (c) == 0x670u)
    for (int i = 0; i < n; i++) {
        const uint32_t c = t[i];
        if (MARK(c)) continue;
        uint32_t a = 0, b = 0;
        const int k = forms_of(c, &a);
        if (!k) { t[w++] = (uint16_t)c; prev = 0; continue; }
        int j = i + 1;
        while (j < n && MARK(t[j])) j++;
        const uint32_t nx = j < n ? t[j] : 0;
        if (c == 0x644u && (nx == 0x622u || nx == 0x623u || nx == 0x625u || nx == 0x627u)) {
            const uint32_t f = nx == 0x622u ? 0xFEF5u : nx == 0x623u ? 0xFEF7u : nx == 0x625u ? 0xFEF9u : 0xFEFBu;
            t[w++] = (uint16_t)(0x500u + f + (prev ? 1u : 0u) - 0xFE70u); prev = 0; i = j; continue;
        }
        const int next = k == 4 && forms_of(nx, &b) >= 2, back = prev && k >= 2;
        t[w++] = (uint16_t)(0x500u + a + (back && next ? 3u : back ? 1u : next ? 2u : 0u) - 0xFE70u);
        prev = next;
    }
    #undef MARK
    return w;
}

/* The way back, for the port's own windows and the save's PARAM.SFO (ps3emu/ps3_plain_text.h): our codes -> plain letters in
 * reading order, a plural group -> its fitting form; the pictures of vowel marks and the colour switches are left out. */
static int rtl_plain(uint16_t* t, int n, uint16_t* out, int cap)
{
    static const uint16_t names[] = { 0x67E, 0x686, 0x698, 0x6A4, 0x6AF }, alef[] = { 0x622, 0x623, 0x625, 0x627 };
    int w = 0;
    n = rtl_pick_plural(t, n);
    for (int i = 0; i < n && w < cap - 1; i++) {
        const uint32_t c = t[i];
        if (c >= 0x700u && c < 0x800u) continue;
        if (c >= 0x5C0u && c < 0x600u) continue;
        if (c == 0xF000u || c == 0xF001u) continue;
        if (c >= 0x590u && c < 0x5A4u) { out[w++] = names[(c - 0x590u) / 4u]; continue; }
        if (c < 0x500u || c >= 0x58Du) { out[w++] = (uint16_t)c; continue; }
        const uint32_t f = c - 0x500u + 0xFE70u;
        if (f < 0xFE80u) continue;                               /* a mark on its own */
        if (f >= 0xFEF5u) { out[w++] = 0x644u; out[w++] = alef[(f - 0xFEF5u) / 2u]; continue; }
        for (uint32_t x = 0x621u; x <= 0x64Au; x++) {
            uint32_t a = 0; const int k = forms_of(x, &a);
            if (k && f >= a && f < a + (uint32_t)k) { out[w++] = (uint16_t)x; break; }
        }
    }
    return w;
}

/* UTF-8, in place. A text that is not ours, or not whole UTF-8, stays as it is. */
static void inf2_rtl_plain(char* s, size_t cap)
{
    enum { MAX = 2048 };
    uint16_t t[MAX], o[MAX]; int n = 0, ours = 0;
    for (const uint8_t* p = (const uint8_t*)s; *p; ) {
        uint32_t c = *p; const int len = c < 0x80u ? 1 : (c & 0xE0u) == 0xC0u ? 2 : (c & 0xF0u) == 0xE0u ? 3 : 0;
        if (!len || n >= MAX - 1) return;
        for (int i = 1; i < len; i++) if ((p[i] & 0xC0u) != 0x80u) return;
        if (len == 2) c = (c & 31u) << 6 | (p[1] & 63u);
        else if (len == 3) c = (c & 15u) << 12 | (uint32_t)(p[1] & 63u) << 6 | (p[2] & 63u);
        ours |= is_rtl(c) || (c >= PL_BEGIN && c <= PL_END) || c == 0xF000u || c == 0xF001u;
        t[n++] = (uint16_t)c; p += len;
    }
    if (!ours) return;
    n = rtl_plain(t, n, o, MAX);
    size_t w = 0;
    for (int i = 0; i < n; i++) {                                /* a text that has no room ends at a whole letter */
        const uint32_t c = o[i]; const size_t len = c < 0x80u ? 1 : c < 0x800u ? 2 : 3;
        if (w + len >= cap) break;
        if (len == 1) s[w] = (char)c;
        else if (len == 2) { s[w] = (char)(0xC0u | c >> 6); s[w + 1] = (char)(0x80u | (c & 63u)); }
        else { s[w] = (char)(0xE0u | c >> 12); s[w + 1] = (char)(0x80u | (c >> 6 & 63u)); s[w + 2] = (char)(0x80u | (c & 63u)); }
        w += len;
    }
    s[w] = 0;
}

#ifndef INF2_RTL_TEST
/* ---- before the layout ------------------------------------------------------------------------------------------------ */
/* 1 = Arabic is in it (a lead byte D4..DF: U+0500..U+07FF); *work = something has to be changed before the game sees it */
static int text_scan(const uint8_t* p, int* work)
{
    int ar = 0;
    *work = 0;
    for (; *p; p++) {
        if (*p >= 0xD4u && *p <= 0xDFu) { ar = 1; if (*p >= 0xD8u && *p <= 0xDBu && !(p[0] == 0xD8u && (p[1] == 0x8Cu || p[1] == 0x9Bu || p[1] == 0x9Fu))) *work = 1; }
        else if (p[0] == 0xEEu && p[1] == 0x83u) *work = 1;                          /* a plural group */
        else if (p[0] == 0xEFu && p[1] == 0x80u && (p[2] == 0x80u || p[2] == 0x81u)) *work |= 2;   /* a colour switch */
    }
    return ar;
}

static uint32_t text_buf(void)
{
    static _Thread_local uint32_t buf;                           /* one for each thread that lays text out; kept */
    if (!buf) buf = (uint32_t)(uintptr_t)_sys_malloc(BUF);
    return gptr(buf) ? buf : 0;
}

/* The text as the game is to lay it out, in guest memory; 0 = take it as it is. */
static uint32_t text_prepare(uint32_t ea, int work)
{
    static _Thread_local uint16_t t[MAX_G];
    const uint8_t* p = vm_base + ea;
    int n = 0, sw = 0;
    while (*p) {
        uint32_t c = *p; int len = c < 0x80u ? 1 : c >= 0xF0u ? 4 : c >= 0xE0u ? 3 : c >= 0xC0u ? 2 : 1;
        for (int i = 1; i < len; i++) if ((p[i] & 0xC0u) != 0x80u) { len = 1; break; }
        if (len == 2) c = (c & 31u) << 6 | (p[1] & 63u);
        else if (len == 3) c = (c & 15u) << 12 | (uint32_t)(p[1] & 63u) << 6 | (p[2] & 63u);
        else if (len == 4) return 0;
        p += len;
        if (n >= MAX_G - 64) return 0;
        t[n++] = (uint16_t)c;
    }
    if (work & 1) { n = rtl_pick_plural(t, n); n = rtl_join(t, n); }
    for (int i = 0; i < n; i++) sw += t[i] == 0xF000u || t[i] == 0xF001u;
    /* a coloured piece that ends a line in the middle needs more switches once it is turned round: room for them, as pairs
     * that cancel out, without width, at the end of the last line */
    if (sw) for (int i = 0; i < 2 * sw + 4 && i < 40 && n < MAX_G; i++) t[n++] = 0xF001u;
    const uint32_t out = text_buf();
    if (!out) return 0;
    uint8_t* w = vm_base + out; uint8_t* const end = w + BUF - 4;
    for (int i = 0; i < n; i++) {
        const uint32_t c = t[i];
        if (w >= end) return 0;
        if (c < 0x80u) *w++ = (uint8_t)c;
        else if (c < 0x800u) { *w++ = (uint8_t)(0xC0u | c >> 6); *w++ = (uint8_t)(0x80u | (c & 63u)); }
        else { *w++ = (uint8_t)(0xE0u | c >> 12); *w++ = (uint8_t)(0x80u | (c >> 6 & 63u)); *w++ = (uint8_t)(0x80u | (c & 63u)); }
    }
    *w = 0;
    return out;
}

/* ---- after the layout --------------------------------------------------------------------------------------------------- */
typedef struct { uint32_t head, adv; } Rec;                      /* a glyph record, host order */
static inline uint32_t rec_code(Rec r) { return r.head >> 16; }
static inline int rec_switch(Rec r) { const uint32_t g = r.head & 0xFFFEu; return g == 0xFFFEu ? 1 : g == 0xFFFCu ? 2 : 0; }

static Rec rec_mirror(uint32_t L, Rec r)
{
    const uint32_t m = mirror(rec_code(r));
    if (m == rec_code(r) || (r.head & 1u)) return r;
    const uint32_t slot = R32(L), font = gptr(slot) ? R32(slot) : 0;
    if (!gptr(font)) return r;
    const uint32_t g = R32(font + 0x24u), cnt = R32(font + 0x28u);
    if (!gptr(g) || cnt > 0x7FF0u) return r;
    uint32_t a = 0, b = cnt;
    while (a < b) { const uint32_t q = (a + b) / 2u; if (R16(g + 24u * q) < m) a = q + 1u; else b = q; }
    if (a < cnt && R16(g + 24u * a) == m) r.head = m << 16 | a << 1;
    return r;
}

/* The game adds a pair's kerning to the letter that is read first. From right to left the room between two letters is the
 * advance of the one read second (it stands on the left): the kerning moves over to it. The line stays as wide as it was.
 * A piece that reads from left to right ends beside another neighbour once the line is turned round ("900 XP." has its full stop on
 * the left): the kerning of its last letter with the letter read next is for nobody and is taken out. Returns what that adds to the line. */
static float kern_move(uint32_t L, Rec* r, const uint8_t* lv, const uint16_t* idx, int n)
{
    const uint32_t slot = R32(L), font = gptr(slot) ? R32(slot) : 0;
    if (!gptr(font)) return 0.0f;
    const uint32_t g = R32(font + 0x24u), cnt = R32(font + 0x28u);
    const float k = RF(L + 0xC0u) * RF(font + 0x1Cu);
    if (!gptr(g) || !(k > 0.0f)) return 0.0f;
    float carry = 0.0f, wider = 0.0f;
    for (int q = 0; q < n; q++) {
        Rec* const c = &r[idx[q]];
        float adv, extra = 0.0f; memcpy(&adv, &c->adv, 4);
        const uint32_t gi = c->head >> 1 & 0x7FFFu;
        if (is_rtl(rec_code(*c)) && !(c->head & 1u) && gi < cnt && q + 1 < n && lv[q + 1] == 1) {
            extra = adv - (float)R16(g + 24u * gi + 14u) * k;
            if (extra > -0.01f && extra < 0.01f) extra = 0.0f;
        }
        else if (lv[q] != 1 && q + 1 < n && lv[q + 1] == 1 && !(c->head & 1u) && gi < cnt && R16(g + 24u * gi) == rec_code(*c) && rec_code(r[idx[q + 1]]) != ' ') {
            const float cut = adv - (float)R16(g + 24u * gi + 14u) * k;
            if (cut < -0.01f && cut > -k * 60.0f) { adv -= cut; wider -= cut; }
        }
        adv += carry - extra; carry = extra;
        memcpy(&c->adv, &adv, 4);
    }
    return wider;
}

static void lines_turn(uint32_t L)
{
    static _Thread_local Rec in[MAX_G], out[MAX_G];
    static _Thread_local uint16_t code[MAX_G], at[MAX_G], idx[MAX_G];
    static _Thread_local uint8_t lv[MAX_G], col[MAX_G];
    const uint32_t g = R32(L + 4u), lines = R32(L + 0x20u), nl = R32(L + 0x24u);
    if (!gptr(g) || !gptr(lines) || !nl || nl > 16u) return;
    int total = 0, w = 0, base = 0, state = 0, fits = 1;
    uint16_t cnt[16];
    for (uint32_t i = 0; i < nl; i++) total += R16(lines + 8u * i);
    if (total <= 0 || total > MAX_G) return;
    for (int pass = 0; pass < 2; pass++) {                       /* pass 1 only when the switches do not fit: they stay with their letters */
        for (int i = 0; i < total; i++) { in[i].head = R32(g + 8u * (uint32_t)i); in[i].adv = R32(g + 8u * (uint32_t)i + 4u); }
        w = base = state = 0; fits = 1;
        for (uint32_t i = 0; i < nl; i++) {
            const int n = R16(lines + 8u * i);
            int m = 0, now = state;
            for (int q = 0; q < n; q++) {                        /* the letters without the switches; each one's colour */
                const int s = rec_switch(in[base + q]);
                state ^= s;
                if (s && !pass) continue;
                code[m] = (uint16_t)(s ? 0xF000u : rec_code(in[base + q])); idx[m] = (uint16_t)(base + q); col[m] = (uint8_t)state; m++;
            }
            rtl_levels(code, m, lv); rtl_order(lv, m, at);
            const float more = kern_move(L, in, lv, idx, m);
            if (more > 0.0f && !pass) WF(lines + 8u * i + 4u, RF(lines + 8u * i + 4u) + more);
            const int w0 = w;
            for (int q = 0; q < m && fits; q++) {
                Rec r = in[idx[at[q]]];
                for (int bit = 1; bit < 3 && !pass; bit++) if ((now ^ col[at[q]]) & bit) {
                    if (w >= total) { fits = 0; break; }
                    out[w].head = bit == 1 ? 0xFFFEu : 0xFFFCu; out[w++].adv = 0; now ^= bit;
                }
                if (w >= total) { fits = 0; break; }
                out[w++] = lv[at[q]] == 1 ? rec_mirror(L, r) : r;
            }
            for (int bit = 1; bit < 3 && !pass && fits; bit++) if ((now ^ state) & bit) {      /* the next line starts as the game has it */
                if (w >= total) { fits = 0; break; }
                out[w].head = bit == 1 ? 0xFFFEu : 0xFFFCu; out[w++].adv = 0;
            }
            cnt[i] = (uint16_t)(w - w0); base += n;
            if (!fits) break;
        }
        if (fits) break;
    }
    if (!fits) return;
    for (int i = 0; i < w; i++) { W32(g + 8u * (uint32_t)i, out[i].head); W32(g + 8u * (uint32_t)i + 4u, out[i].adv); }
    for (uint32_t i = 0; i < nl; i++) W16(lines + 8u * i, cnt[i]);
}

static inline void chain(ppu_hook_fn prev, ppu_context* c, ppu_hook_body b) { if (prev) prev(c, b); else ppu_hook_call(c, b); }

static void hook_layout(ppu_context* c, ppu_hook_body b)
{
    const uint32_t L = (uint32_t)c->gpr[3], text = (uint32_t)c->gpr[5];
    int work = 0;
    const int ar = gptr(L) && gptr(text) && text_scan(vm_base + text, &work);
    if (ar || (work & 1)) { const uint32_t t = work ? text_prepare(text, work) : 0; if (t) c->gpr[5] = t; }
    chain(s_prev_layout, c, b);
    if (ar) lines_turn(L);
}

static int layout_arabic(uint32_t L)
{
    const uint32_t g = R32(L + 4u), lines = R32(L + 0x20u), nl = R32(L + 0x24u);
    if (!gptr(g) || !gptr(lines) || nl > 16u) return 0;
    uint32_t n = 0;
    for (uint32_t i = 0; i < nl; i++) n += R16(lines + 8u * i);
    if (n > MAX_G) return 0;
    for (uint32_t i = 0; i < n; i++) if (is_rtl(R16(g + 8u * i))) return 1;
    return 0;
}

/* Where a left aligned Arabic text goes when the right end of its own box is not the place: boxes that are wider or narrower than what the
 * game draws round them, and words that belong to a picture on their left. By the text's id (box +0x184), the box's name id (its definition
 * +0x10) or the box's letter height and width, which a whole list shares. Units are the menu's: 1280 x 720. */
enum { BY_TEXT, BY_BOX, BY_SIZE };
enum { STAY_LEFT, END_AT, END_PLUS };                       /* as in English; the text's end from the box's left edge; the box's right end moved */
static const struct { uint8_t by; uint32_t id; float size, width; uint8_t how; float x; } kPlace[] = {
    { BY_BOX,  0x9DFEu, 0, 0, STAY_LEFT, 0 },               /* the button cross in the world ("Start Mission"): the text right of its right button */
    { BY_BOX,  0x9E01u, 0, 0, STAY_LEFT, 0 },               /*   and the one right of the R1 button */
    { BY_BOX,  0xA139u, 0, 0, STAY_LEFT, 0 },               /* Powers, the row at the bottom: "Good Karma", right after its blue square */
    { BY_BOX,  0xA13Au, 0, 0, STAY_LEFT, 0 },               /*   "Evil Karma", after its red square */
    { BY_BOX,  0xA13Bu, 0, 0, STAY_LEFT, 0 },               /*   "New", after its plus */
    { BY_BOX,  0xA13Cu, 0, 0, STAY_LEFT, 0 },               /*   "Equipped", after its hand */
    { BY_BOX,  0xA131u, 0, 0, END_PLUS, 30 },               /* Powers, the chosen power's name: ends where its description ends */
    { BY_BOX,  0xA21Du, 0, 0, END_PLUS, 0 },                /* Powers, a row's name: one in Latin letters too ("Short Fuse"), under the others */
    { BY_BOX,  0xA135u, 0, 0, END_PLUS, -40 },              /* Powers, "To unlock this power:": the padlock stands at the line's right end */
    { BY_TEXT, 0x5B7Du, 0, 0, END_PLUS, 60 },               /* Powers, "Available XP": the same */
    { BY_TEXT, 0x58FDu, 0, 0, END_PLUS, 40 },               /* map key, its title: ends where the rows under it end */
    { BY_BOX,  0x9C4Du, 0, 0, STAY_LEFT, 0 },               /* the buttons' line under a menu page ("Back"): "Back" stands at the same place on every page */
    { BY_BOX,  0x9C56u, 0, 0, END_AT, 302 },                /* controller pages, the names on the left: their boxes have eight widths, from 302 to 428, and */
    { BY_BOX,  0x9C57u, 0, 0, END_AT, 302 },                /*   the longer ones reach into the drawing: all end where the narrowest one does */
    { BY_BOX,  0x9C58u, 0, 0, END_AT, 302 },
    { BY_BOX,  0x9C59u, 0, 0, END_AT, 302 },
    { BY_BOX,  0x9C5Au, 0, 0, END_AT, 302 },
    { BY_BOX,  0x9C5Bu, 0, 0, END_AT, 302 },
    { BY_BOX,  0x9C5Du, 0, 0, END_AT, 302 },
    { BY_BOX,  0x9C65u, 0, 0, END_AT, 302 },
    { BY_BOX,  0x9C66u, 0, 0, END_AT, 302 },
    { BY_BOX,  0x9C67u, 0, 0, END_AT, 302 },
    { BY_BOX,  0x385B8u, 0, 0, END_AT, 357 },               /* mission editor, the chosen item's name over its description: its own box is 32 wide */
    { BY_SIZE, 0, 58, 501, END_AT, 402 },                   /* saved data: the white bar ends 415 after the text's left edge */
    { BY_SIZE, 0, 36, 650, END_AT, 501 },                   /* story scenes and hidden messages: the white bar ends 511 after the text's left edge */
    { BY_SIZE, 0, 52, 501, END_AT, 375 },                   /* pause menu and lists like it: the white bar ends 385 after the text's left edge */
    { BY_SIZE, 0, 36, 500, END_AT, 481 },                   /* options, a row's name: the box with its value begins 491 after it */
};
enum { VT_TEXT = 0x009489E0u, TEXT_LAYOUT = 0xB0u };
static int near_to(float a, float b) { return a > b - 0.5f && a < b + 0.5f; }
/* 0: leave it on the left; 1: *w = its right end from the box's left edge; 2: the same for a text of these rows without an Arabic letter too ("V-Sync") */
static int place(uint32_t L, float* w)
{
    *w = RF(L + 0xB0u);
    const uint32_t box = L - TEXT_LAYOUT, def = R32(box) == VT_TEXT ? R32(box + 0x14u) : 0;
    if (!gptr(def)) return 1;                               /* a subtitle: it has no box */
    const uint32_t text = R32(box + 0x184u), name = R32(def + 0x10u); const float size = RF(L + 0xC0u);
    for (unsigned i = 0; i < sizeof kPlace / sizeof kPlace[0]; i++) {
        const uint8_t by = kPlace[i].by;
        if (by == BY_TEXT ? text != kPlace[i].id : by == BY_BOX ? name != kPlace[i].id : !(near_to(size, kPlace[i].size) && near_to(*w, kPlace[i].width))) continue;
        if (kPlace[i].how == STAY_LEFT) return 0;
        *w = kPlace[i].how == END_AT ? kPlace[i].x : *w + kPlace[i].x;
        return 2;
    }
    return 1;
}

/* PS3_RTL_LOG=1: every left aligned text box once, for the lines of kPlace */
static void tell_box(uint32_t L)
{
    static int on = -1; static uint32_t seen[512]; static unsigned n;
    if (on < 0) { const char* e = getenv("PS3_RTL_LOG"); on = e && *e == '1'; }
    const uint32_t box = L - TEXT_LAYOUT, def = on && gptr(L) && R32(box) == VT_TEXT ? R32(box + 0x14u) : 0;
    if (!gptr(def)) return;
    const uint32_t text = R32(box + 0x184u), key = text * 31u + R32(def + 0x10u);
    for (unsigned i = 0; i < n; i++) if (seen[i] == key) return;
    if (n == 512) return;
    seen[n++] = key;
    fprintf(stderr, "[rtl] text %X in box %X: letters %.1f, box %.1f wide, text %.1f, Arabic %d\n", text, R32(def + 0x10u), RF(L + 0xC0u), RF(L + 0xB0u), RF(L + 0xB8u), layout_arabic(L));
}

static void hook_draw(ppu_context* c, ppu_hook_body b)
{
    if ((uint32_t)c->gpr[8] == 0) tell_box((uint32_t)c->gpr[5]);
    const uint32_t L = (uint32_t)c->gpr[5]; float w; int p;
    if ((uint32_t)c->gpr[8] != 0 || !gptr(L) || !(p = place(L, &w)) || RF(L + 0xB8u) > w + 0.01f || (p == 1 && !layout_arabic(L))) { chain(s_prev_draw, c, b); return; }
    const uint32_t was = R32(L + 0xB0u); uint32_t v;
    memcpy(&v, &w, 4);
    c->gpr[8] = 2; W32(L + 0xB0u, v);                       /* the drawing takes the right end from the box's width */
    chain(s_prev_draw, c, b);
    W32(L + 0xB0u, was);
}

void inf2_rtl_install(void)
{
    static int done;
    if (done || !ps3_lang_arabic()) return;
    done = 1;
    if (!ppu_hook_exists(FN_LAYOUT) || !ppu_hook_exists(FN_DRAW)) {
        fprintf(stderr, "[rtl] NOT applied: this lift lacks a hook slot (0011E0F4 / 0011EBBC): Arabic would read backwards\n");
        return;
    }
    g_ps3_plain_text = inf2_rtl_plain;                          /* the port's own windows and the saves: plain letters */
    s_prev_layout = ppu_hook_get(FN_LAYOUT); ppu_hook_set(FN_LAYOUT, hook_layout);
    s_prev_draw = ppu_hook_get(FN_DRAW); ppu_hook_set(FN_DRAW, hook_draw);
    fprintf(stderr, "[rtl] Arabic text: lines ordered right to left, left aligned texts stand on the right\n");
}
#endif
