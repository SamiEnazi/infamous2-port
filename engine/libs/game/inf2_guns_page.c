/*
 * inf2_guns_page.c -- WEAPONS, a tenth tab of the game's own powers menu, and the next gun / next bullet on the D-pad (PS3_PC_GUNS).
 *
 * The page is made of the game's own things: its rows, bars, texts, padlock, "equipped" hand, sounds and focus. Only the small pictures are
 * ours (rsx_button_icons.c draws them into the game's font page, they are letters here). What there is to choose, and every word of it, comes
 * from pc_guns_own.h: the weapon files. The map of the menu: work/maps/game-menu/powers-menu.md.
 *
 * How the menu works (title knowledge, v1.04 EBOOT PPU-41a7d047..., read in the code and in the running game):
 *  - Menu M (vtable 0x940018), name id 0x816D4 (0x2B3 in another build of the same screen). Its nine tabs are menu items A13F, A141..A148; its
 *    child menu A149 holds the rows' items. Of the two the one that listens is not frozen (+0x364 counts). Actions (+0x334): {type, button mask,
 *    from id (-1 = any), to id}; type 0 moves the focus and plays the menu's own click, 1 plays its "no", 3 sends an event to the script. The
 *    last one that fits the focus wins, so an action for one id beats one for all.
 *  - A tab gets the focus: the script empties the column F9C and the child menu, then adds what that tab has. For an id it does not know that is
 *    nothing, with no title: a clean page. Cross or right on a tab wakes the child menu, circle or left goes back: also with our tab.
 *  - A row gets the focus: the script takes away the old title, line and bottom text; for an id it does not know it adds none.
 *  - Rows are made from templates in the column (A129 a power, A12B a bar): 0x495658(column, template). The column keeps old rows for the
 *    next page and the script sets every part of them again, so nothing of ours stays on a row.
 *  - A row's parts are shapes to switch on and off: A21F/A212/A213 the picture's plain/blue/red ground, A217 the picture, A138 the big padlock,
 *    A216 the small padlock, A220 the hand, A21C "new".
 *  - The white arrow behind the open tab is a shape of the menu (A152) that follows a meter of 0..8; for a tab it does not know that is 0, the
 *    first one: it is hidden while ours is open, which has its own.
 *  - 0x1BFE90(definition, world, parent) makes an object from a definition block: ours are copies of the title text's (A12F) with another id,
 *    place and size, so our texts are the game's own text boxes and go when the menu goes.
 *
 * With PS3_PC_GUNS off nothing is hooked and the menu is the game's.
 */
#include "../../runtime/ppu/ppu_context.h"
#include "../../include/ps3emu/ppu_hooks.h"
#include "../video/rsx_button_icons.h"
#include "pc_guns_game.h"
#include "pc_guns_own.h"
#include "inf2_guns_page.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern uint8_t* vm_base;
extern void* _sys_malloc(uint32_t size);      /* the guest heap; returns a guest address */
extern void* ps3_module_ppu_fn(uint32_t guest_addr);
extern unsigned long long ps3_ms_now(void);
extern int ps3_lang_arabic(void);              /* runtime/ppu/ppu_fs_lang.h: the game is given Arabic text */

typedef uint32_t __attribute__((aligned(1))) u32u;
static inline uint32_t R32(uint32_t ea) { return __builtin_bswap32(*(volatile const u32u*)(vm_base + ea)); }
static inline void W32(uint32_t ea, uint32_t v) { *(volatile u32u*)(vm_base + ea) = __builtin_bswap32(v); }
static inline void WF(uint32_t ea, float f) { uint32_t v; memcpy(&v, &f, 4); W32(ea, v); }
static inline int gptr(uint32_t a) { return a >= 0x10000u && a < 0xC0000000u && !(a & 3u); }

enum {
    FN_OPEN = 0x001CE5C8u, FN_FRAME = 0x001CD0B8u, FN_GONE = 0x001CE940u,                          /* hooked, after inf2_menu.c's own */
    FN_ITEM = 0x001CDBC8u, FN_ITEMS_OUT = 0x001CDCF0u, FN_FOCUS = 0x001CCF68u, FN_NAV = 0x001CC36Cu, FN_NO = 0x001CD7BCu,
    FN_ROW = 0x00495658u, FN_ROWS_OUT = 0x0049384Cu, FN_ROWS_ON = 0x00493E18u, FN_ROWS_OFF = 0x00493D54u,
    FN_SHAPE_ON = 0x00324020u, FN_SHAPE_OFF = 0x00323FE8u, FN_SHOW = 0x001BE00Cu, FN_HIDE = 0x001BDF74u,
    FN_TEXT_ID = 0x0039A788u, FN_TEXT = 0x0039C590u, FN_MAKE = 0x001BFE90u, FN_HINT = 0x00469110u,
    TOC = 0x009DB730u, VT_MENU = 0x00940018u, VT_TEXT = 0x009489E0u, HINT_BOX = 0x00B30DC0u, NO_TEXT = 0x00B76288u, FONT_ICONS = 0x00A434F4u,
    O_DEF = 0x14u, O_WORLD = 0x18u, O_NEXT = 0x20u, O_CHILD = 0x110u,
    M_ITEMS = 0x324u, M_ACTIONS = 0x334u, M_FOCUS = 0x344u, M_FROZEN = 0x364u,
    T_SIZE = 0x170u, T_ALIGN = 0x1ACu, T_VALIGN = 0x1B0u, T_FONT = 0x1B4u, T_COLOR = 0x1BCu, T_DIRTY = 0x221u,
    BTN_UP = 1u, BTN_DOWN = 2u, BTN_CROSS = 0x08000000u,
    ID_TAB_FIRST = 0xA13Fu, ID_ROWS_MENU = 0xA149u, ID_COLUMN = 0xF9Cu, ID_T_ROW = 0xA129u, ID_T_BAR = 0xA12Bu,
    ID_NAME = 0xA21Du, ID_COST = 0xA21Eu, ID_BAR_TEXT = 0xA223u, ID_TITLE = 0xA12Fu, ID_XP = 0xA029u,
    ID_D_NAME = 0xA131u, ID_D_LINE = 0xA134u, ID_D_HOW = 0xA135u, ID_D_WHY = 0xA136u, ID_D_BOTTOM = 0xA137u,
    SH_ARROW = 0xA152u, TX_TO_UNLOCK = 0x5B5Bu, TX_PRESS = 0x5ACAu, TX_ACTIVE = 0x5ACBu,
    /* ours; the game's ids end below 0x100000 */
    MY_TAB = 0x50030000u, MY_ROW = 0x50030100u, MY_PRESSED = 0x50030200u, MY_BOX = 0x50030300u,
};
enum { BX_TAB, BX_ARROW, BX_BIG, BX_ROW, ROWS = 12, ROW_BOXES = 2 * ROWS, BOXES = BX_ROW + ROW_BOXES, DEF = 0xD0, GLYPHS = 64,
       SL_TITLE = 0, SL_NAME, SL_LINE, SL_WHY, SL_BAR, SL_HINT, SL_ROW, SL_BOX = SL_ROW + ROWS, SLOTS = SL_BOX + BOXES, STR_SZ = 256 };
#define GLYPH0 0xF0B0u                        /* the letter of our first picture; the game's own end at F0A2 */

/* ---- calling the game from a hook: the guest's main thread, at a call boundary ------------------------------ */
static uint32_t gcallf(ppu_context* c, uint32_t fn, uint32_t r3, uint32_t r4, uint32_t r5, uint32_t r6, double f1)
{
    static ppu_context saved[4];
    static int depth;
    ppu_hook_body f = (ppu_hook_body)ps3_module_ppu_fn(fn);
    if (!f || depth >= 4) return 0;
    ppu_context* s = &saved[depth++];
    memcpy(s, c, sizeof *s);
    c->gpr[2] = TOC; c->gpr[3] = r3;
    c->gpr[4] = (uint64_t)(int64_t)(int32_t)r4; c->gpr[5] = (uint64_t)(int64_t)(int32_t)r5; c->gpr[6] = (uint64_t)(int64_t)(int32_t)r6;
    c->gpr[7] = c->gpr[8] = 0;
    c->fpr[1] = f1;
    ppu_hook_call(c, f);
    const uint32_t r = (uint32_t)c->gpr[3];
    memcpy(c, s, sizeof *s);
    depth--;
    return r;
}
static uint32_t gcall(ppu_context* c, uint32_t fn, uint32_t r3, uint32_t r4, uint32_t r5, uint32_t r6) { return gcallf(c, fn, r3, r4, r5, r6, 0.0); }

/* ---- our guest memory: definitions, letters, texts ----------------------------------------------------------- */
static uint32_t s_defs, s_glyphs, s_strs, s_args;
static int guest_mem(void)
{
    if (s_defs) return 1;
    const uint32_t size = BOXES * DEF + GLYPHS * 24u + 2u * SLOTS * STR_SZ + 64u;
    const uint32_t a = (uint32_t)(uintptr_t)_sys_malloc(size + 64u);
    if (!gptr(a)) return 0;
    const uint32_t b = (a + 63u) & ~63u;
    memset(vm_base + b, 0, size);
    s_glyphs = b + BOXES * DEF; s_strs = s_glyphs + GLYPHS * 24u; s_args = s_strs + 2u * SLOTS * STR_SZ;
    s_defs = b;
    return 1;
}
/* A string of the game's: a use count (0 = nobody frees it), the letters, 0. Anything a weapon file can hold is made safe. A text box keeps the
 * string's address, not its letters: every box has two places of its own, by turns, so what is on the screen is never written over. */
static uint32_t str_new(int slot, const char* t)
{
    static uint8_t turn[SLOTS];
    const uint32_t s = s_strs + (2u * (uint32_t)slot + (turn[slot] ^= 1u)) * STR_SZ;
    uint8_t* p = vm_base + s;
    size_t n = 2;
    p[0] = p[1] = 0;
    for (const unsigned char* u = (const unsigned char*)t; *u && n < STR_SZ - 5u; ) {
        const unsigned len = *u < 0x80u ? 1u : (*u & 0xE0u) == 0xC0u ? 2u : (*u & 0xF0u) == 0xE0u ? 3u : 0u;
        unsigned k = 1;
        while (k < len && (u[k] & 0xC0u) == 0x80u) k++;
        if (!len || k != len || (len == 1u && (*u < 0x20u || *u == 0x7Fu))) { p[n++] = '?'; u++; continue; }
        memcpy(p + n, u, len); n += len; u += len;
    }
    p[n] = p[n + 1] = 0;
    return s;
}
static void text(ppu_context* c, int slot, uint32_t box, const char* t)
{
    if (!gptr(box)) return;
    if (!t || !*t) { gcall(c, FN_TEXT_ID, box, ~0u, 0, 0); return; }
    W32(s_args, str_new(slot, t));
    gcall(c, FN_TEXT, box, s_args, 0, 0);
}
static uint32_t s_box[BOXES];                 /* our own text boxes on the menu */
static void icon(ppu_context* c, int box, int i)
{
    const unsigned u = GLYPH0 + (unsigned)i;
    const char t[4] = { (char)(0xE0u | u >> 12), (char)(0x80u | (u >> 6 & 0x3Fu)), (char)(0x80u | (u & 0x3Fu)), 0 };
    text(c, SL_BOX + box, s_box[box], t);
}
static int icon_of(int kind, int i)           /* one without a picture of its own has the tab's */
{
    const int k = kind == PC_OWN_GUNS ? RSX_GUN_TAB + 1 + i : RSX_GUN_TAB + 6 + i;
    return (kind == PC_OWN_GUNS ? i < 5 : i < 3) && k < RSX_GUN_ARROW ? k : RSX_GUN_TAB;
}
static float icon_scale(int kind) { return kind == PC_OWN_BULLETS ? 58.0f / 50.0f : 1.0f; }     /* the bullets' are drawn a little smaller */
/* The icon font's list of letters, longer by ours: {code, x, y, w, h, 0, 0, width, 0, 0}, in the codes' order. */
static int letters(void)
{
    const uint32_t f = R32(FONT_ICONS);
    if (!gptr(f)) return 0;
    const uint32_t p = R32(f + 0x24u), n = R32(f + 0x28u);
    if (p == s_glyphs) return 1;
    if (!gptr(p) || n < 20u || n + RSX_GUN_ICONS > GLYPHS || R32(p) >> 16 != 0xF080u || R32(p + 24u * (n - 1u)) >> 16 >= GLYPH0 || R32(f + 0x30u) != 0x3B000000u) {
        static int said; if (!said) { said = 1; fprintf(stderr, "[weapons] the icon font is not the one known: no pictures\n"); }
        return 0;
    }
    memcpy(vm_base + s_glyphs, vm_base + p, 24u * n);
    for (int i = 0; i < RSX_GUN_ICONS; i++) {
        short b[4]; rsx_button_icons_gun_cell(i, b);
        const uint32_t e = s_glyphs + 24u * (n + (uint32_t)i);
        W32(e, (GLYPH0 + (uint32_t)i) << 16 | (uint16_t)b[0]); W32(e + 4u, (uint32_t)(uint16_t)b[1] << 16 | (uint16_t)b[2]);
        W32(e + 8u, (uint32_t)(uint16_t)b[3] << 16); W32(e + 12u, (uint16_t)b[2]); W32(e + 16u, 0); W32(e + 20u, 0);
    }
    W32(f + 0x24u, s_glyphs); W32(f + 0x28u, n + RSX_GUN_ICONS);
    return 1;
}

/* ---- the menu's parts ---------------------------------------------------------------------------------------- */
static uint32_t def_id(uint32_t o) { const uint32_t d = gptr(o) ? R32(o + O_DEF) : 0; return gptr(d) ? R32(d + 0x10u) : 0; }
static uint32_t child(uint32_t o, uint32_t id)
{
    uint32_t k = gptr(o) ? R32(o + O_CHILD) : 0;
    for (int n = 0; gptr(k) && n < 200; n++, k = R32(k + O_NEXT)) if (def_id(k) == id) return k;
    return 0;
}
static uint32_t action_find(uint32_t m, uint32_t mask, uint32_t from, int last)   /* a move of the focus: its address */
{
    const uint32_t p = R32(m + M_ACTIONS), n = R32(m + M_ACTIONS + 4u);
    uint32_t r = 0;
    for (uint32_t i = 0; i < n && i < 256u && gptr(p); i++) {
        const uint32_t a = p + 16u * i;
        if (R32(a) == 0 && R32(a + 4u) == mask && R32(a + 8u) == from) { r = a; if (!last) break; }
    }
    return r;
}
static int has_item(uint32_t m, uint32_t id)
{
    const uint32_t p = R32(m + M_ITEMS), n = R32(m + M_ITEMS + 4u);
    for (uint32_t i = 0; i < n && i < 64u && gptr(p); i++) if (R32(p + 12u * i) == id) return 1;
    return 0;
}

/* ---- state (the guest's main thread) ------------------------------------------------------------------------ */
typedef struct { int kind, i, has; uint32_t w; } Row;   /* kind -1 = a bar */
static uint32_t s_menu, s_child, s_column, s_t_row, s_t_bar;   /* the powers menu that is up, 0 = none */
static Row s_row[ROWS]; static int s_n;
static int s_in, s_wait, s_built;             /* our tab is the open one; frames until its rows are made; they are there */
static int s_focus = -1, s_want = -1, s_shown = -2, s_gun = -1, s_icons;
static int s_late;                            /* frames until our letters may show: their pictures come into the font's page with the menu */

static int is_powers(uint32_t m) { if (!gptr(m) || R32(m) != VT_MENU) return 0; const uint32_t id = def_id(m); return id == 0x816D4u || id == 0x2B3u; }

/* A text box of our own on the menu: middle at (x, y) of the screen's 1280x720, letters `size` high */
static uint32_t box_make(ppu_context* c, int i, float x, float y, float z, float w, float size, uint32_t color)
{
    const uint32_t id = MY_BOX + (uint32_t)i, d = s_defs + (uint32_t)i * DEF, title = child(s_menu, ID_TITLE);
    uint32_t o = child(s_menu, id);
    if (!o) {
        if (!title || R32(title) != VT_TEXT) return 0;
        memcpy(vm_base + d, vm_base + R32(title + O_DEF), DEF);
        W32(d + 0xCu, 1u); W32(d + 0x10u, id); W32(d + 0xC0u, 0); W32(d + 0xC4u, 0);
        for (uint32_t k = 0; k < 3u; k++) WF(d + 0x40u + 4u * k, 1.0f);
        WF(d + 0x50u, 0); WF(d + 0x54u, 0); WF(d + 0x58u, 0); WF(d + 0x5Cu, 1.0f);
        WF(d + 0x60u, x - 640.0f); WF(d + 0x64u, 360.0f - y + size * 0.08f);   /* (a letter sits that much below the middle) */
        WF(d + 0x68u, z);
        WF(d + 0x90u, w); WF(d + 0x94u, size * 1.5f); WF(d + 0x98u, size);
        o = gcall(c, FN_MAKE, d, R32(s_menu + O_WORLD), s_menu, 0);
        if (!gptr(o) || R32(o) != VT_TEXT) return 0;
        W32(o + T_ALIGN, 1u); W32(o + T_VALIGN, 1u); W32(o + T_FONT, 0);
    }
    W32(o + T_COLOR, color); vm_base[o + T_DIRTY] = 1;
    return o;
}
static void show(ppu_context* c, uint32_t o, int on) { if (gptr(o)) gcall(c, on ? FN_SHOW : FN_HIDE, o, 0, 0, 0); }
static void shape(ppu_context* c, uint32_t o, uint32_t id, int on) { gcall(c, on ? FN_SHAPE_ON : FN_SHAPE_OFF, o, id, 0, 0); }

/* The tab into the ring of tabs, between the last one and the first. The script puts the ends of the ring back at every opening. */
static int tab_link(ppu_context* c, uint32_t m)
{
    const uint32_t up = action_find(m, BTN_UP, ID_TAB_FIRST, 1);
    if (!up) return 0;
    const uint32_t last = R32(up + 12u);
    if (last != MY_TAB) {
        const uint32_t down = action_find(m, BTN_DOWN, last, 1), mine = action_find(m, BTN_UP, MY_TAB, 1);
        if (!down) return 0;
        W32(up + 12u, MY_TAB); W32(down + 12u, MY_TAB);
        if (mine) W32(mine + 12u, last);
        else { gcall(c, FN_NAV, m, BTN_UP, MY_TAB, last); gcall(c, FN_NAV, m, BTN_DOWN, MY_TAB, ID_TAB_FIRST); }
    }
    if (!has_item(m, MY_TAB)) gcall(c, FN_ITEM, m, 0, MY_TAB, 0);
    return 1;
}

static void page_open(ppu_context* c, uint32_t m)
{
    static int said;
    s_menu = 0; s_in = s_built = 0; s_n = 0; s_focus = s_want = -1; s_shown = -2;
    if (!guest_mem()) return;
    s_child = child(m, ID_ROWS_MENU); s_column = child(m, ID_COLUMN);
    s_t_row = child(s_column, ID_T_ROW); s_t_bar = child(s_column, ID_T_BAR);
    if (!s_child || !s_column || !s_t_row || !s_t_bar || !child(m, ID_TITLE) || !tab_link(c, m)) {
        if (!said) { said = 1; fprintf(stderr, "[weapons] the powers menu is not the one known: unchanged\n"); }
        return;
    }
    s_menu = m;
    s_icons = letters();
    s_box[BX_ARROW] = box_make(c, BX_ARROW, 137.0f, 680.0f, 4.0f, 160.0f, 46.6f, 0xFFFFFFFFu);
    s_box[BX_TAB] = box_make(c, BX_TAB, 128.0f, 680.0f, 12.0f, 120.0f, 42.0f, 0x000000FFu);
    s_box[BX_BIG] = box_make(c, BX_BIG, 880.0f, 254.0f, 40.0f, 280.0f, 116.0f, 0xFFFFFFE0u);
    if (s_icons) { icon(c, BX_ARROW, RSX_GUN_ARROW); icon(c, BX_TAB, RSX_GUN_TAB); }
    show(c, s_box[BX_ARROW], 0); show(c, s_box[BX_TAB], 0); show(c, s_box[BX_BIG], 0); shape(c, m, SH_ARROW, 1);
    rsx_button_icons_guns_page(); s_late = s_icons ? 30 : 0;
    for (int i = 0; i < ROW_BOXES; i++) if (s_box[BX_ROW + i] && child(m, MY_BOX + BX_ROW + (uint32_t)i) == s_box[BX_ROW + i]) show(c, s_box[BX_ROW + i], 0); else s_box[BX_ROW + i] = 0;
    if (!said) { said = 1; fprintf(stderr, "[weapons] the powers menu (%X) has its tenth tab (pictures: %s)\n", def_id(m), s_icons ? "yes" : "no"); }
}

/* ---- the rows ------------------------------------------------------------------------------------------------ */
static void row_marks(ppu_context* c)         /* the hand on what he has chosen */
{
    int gun, bullet; pc_guns_own_chosen(&gun, &bullet);
    for (int k = 0; k < s_n; k++) if (s_row[k].kind >= 0) shape(c, s_row[k].w, 0xA220u, s_row[k].i == (s_row[k].kind == PC_OWN_GUNS ? gun : bullet));
}
static void rows_out(ppu_context* c)
{
    gcall(c, FN_ITEMS_OUT, s_child, 0, 0, 0);
    gcall(c, FN_ROWS_OFF, s_column, 0, 0, 0);
    gcall(c, FN_ROWS_OUT, s_column, 0, 0, 0);
}
static void icons_out(ppu_context* c) { for (int i = 0; i < ROW_BOXES; i++) show(c, s_box[BX_ROW + i], 0); }

static void page_build(ppu_context* c)
{
    int gun, bullet, list[PC_OWN_MAX];
    pc_guns_own_chosen(&gun, &bullet);
    icons_out(c);
    s_n = 0; s_gun = gun; s_shown = -2;
    text(c, SL_TITLE, child(s_menu, ID_TITLE), ps3_lang_arabic() ? "الأسلحة" : "Weapons");
    show(c, child(s_menu, ID_XP), 0);
    float y = 134.0f;                         /* where the first row begins; a row takes 52, a bar 24 */
    for (int kind = PC_OWN_GUNS; kind <= PC_OWN_BULLETS; kind++) {
        const int n = pc_guns_own_list(kind, list);
        if (kind == PC_OWN_BULLETS) {
            if (gun == PC_GUN_AMP || !n || s_n >= ROWS) break;   /* the AMP has none */
            pc_guns_words w; char t[120];
            pc_guns_own_words(PC_OWN_GUNS, gun, &w);
            snprintf(t, sizeof t, ps3_lang_arabic() ? "الطلقات: %s" : "Bullets: %s", w.name);
            const uint32_t b = gcall(c, FN_ROW, s_column, s_t_bar, 0, 0);
            if (!gptr(b)) break;
            text(c, SL_BAR, child(b, ID_BAR_TEXT), t);
            s_row[s_n++] = (Row){ -1, 0, 0, b };
            y += 24.0f;
        }
        for (int k = 0; k < n && s_n < ROWS; k++) {
            pc_guns_words w;
            pc_guns_own_words(kind, list[k], &w);
            const uint32_t o = gcall(c, FN_ROW, s_column, s_t_row, 0, 0), name = child(o, ID_NAME);
            if (!gptr(o) || !name) break;
            const int at = s_n++, own = pc_guns_own_has(kind, list[k]);
            s_row[at] = (Row){ kind, list[k], own, o };
            W32(name + T_COLOR, own ? 0x00000082u : 0x00000041u); vm_base[name + T_DIRTY] = 1;     /* the game's own two greys */
            text(c, SL_ROW + at, name, w.name);
            show(c, child(o, ID_COST), 0);
            shape(c, o, 0xA21Fu, 1); shape(c, o, 0xA212u, 0); shape(c, o, 0xA213u, 0);
            shape(c, o, 0xA217u, 0); shape(c, o, 0xA21Cu, 0);
            shape(c, o, 0xA138u, !own); shape(c, o, 0xA216u, !own);
            if (own && s_icons) {
                /* (a box stands where it was made: one for every place, with the bar above it or not) */
                const int at_box = BX_ROW + at + (kind == PC_OWN_BULLETS ? ROWS : 0);
                uint32_t* b = &s_box[at_box];
                *b = box_make(c, at_box, 214.0f, y + 26.0f, 20.0f, 120.0f, 38.0f * icon_scale(kind), 0x000000FFu);
                icon(c, at_box, icon_of(kind, list[k])); show(c, *b, 1);
            }
            gcall(c, FN_ITEM, s_child, o, MY_ROW + (uint32_t)at, 0);
            y += 52.0f;
        }
    }
    /* up and down through the rows and round; cross chooses, or says no */
    int first = -1, before = -1;
    for (int k = 0; k < s_n; k++) {
        if (s_row[k].kind < 0) continue;
        if (before >= 0) { gcall(c, FN_NAV, s_child, BTN_UP, MY_ROW + (uint32_t)k, MY_ROW + (uint32_t)before); gcall(c, FN_NAV, s_child, BTN_DOWN, MY_ROW + (uint32_t)before, MY_ROW + (uint32_t)k); }
        else first = k;
        before = k;
        if (s_row[k].has) gcall(c, FN_NAV, s_child, BTN_CROSS, MY_ROW + (uint32_t)k, MY_PRESSED);
        else gcall(c, FN_NO, s_child, BTN_CROSS, MY_ROW + (uint32_t)k, 0);
    }
    if (first >= 0 && before != first) { gcall(c, FN_NAV, s_child, BTN_UP, MY_ROW + (uint32_t)first, MY_ROW + (uint32_t)before); gcall(c, FN_NAV, s_child, BTN_DOWN, MY_ROW + (uint32_t)before, MY_ROW + (uint32_t)first); }
    row_marks(c);
    gcall(c, FN_ROWS_ON, s_column, 0, 0, 0);
    s_built = 1;
}

/* the right side: what the row with the focus is */
static void details(ppu_context* c, int k)
{
    const int ok = k >= 0 && k < s_n && s_row[k].kind >= 0;
    show(c, s_box[BX_BIG], ok && s_icons);
    if (!ok) return;
    const Row* r = &s_row[k];
    pc_guns_words w; pc_guns_own_words(r->kind, r->i, &w);
    const uint32_t how = child(s_menu, ID_D_HOW), why = child(s_menu, ID_D_WHY), bottom = child(s_menu, ID_D_BOTTOM);
    text(c, SL_NAME, child(s_menu, ID_D_NAME), w.name);
    text(c, SL_LINE, child(s_menu, ID_D_LINE), w.line);
    if (s_icons && gptr(s_box[BX_BIG])) {     /* (the game may have had no memory for it) */
        const uint32_t b = s_box[BX_BIG];
        WF(b + T_SIZE, 116.0f * icon_scale(r->kind)); vm_base[b + T_DIRTY] = 1;
        icon(c, BX_BIG, icon_of(r->kind, r->i));
    }
    shape(c, s_menu, 0xA138u, !r->has);
    show(c, how, !r->has); show(c, why, !r->has && w.ready); show(c, bottom, r->has);
    if (!r->has && !w.ready) { text(c, SL_WHY, how, w.locked); return; }        /* not made yet: only its line ("Coming soon.") */
    if (!r->has) { gcall(c, FN_TEXT_ID, how, TX_TO_UNLOCK, 0, 0); text(c, SL_WHY, why, w.locked); return; }
    int gun, bullet; pc_guns_own_chosen(&gun, &bullet);
    gcall(c, FN_TEXT_ID, bottom, r->i == (r->kind == PC_OWN_GUNS ? gun : bullet) ? TX_ACTIVE : TX_PRESS, 0, 0);
}

static int row_of(uint32_t id) { const uint32_t k = id - MY_ROW; return k < (uint32_t)s_n ? (int)k : -1; }
static void focus_row(ppu_context* c, int k) { if (k >= 0) { gcall(c, FN_FOCUS, s_child, MY_ROW + (uint32_t)k, 0, 0); s_focus = k; s_shown = -2; } }

/* After every frame of the menu and of its rows. */
static void tick(ppu_context* c)
{
    rsx_button_icons_guns_page();
    if (s_late) {
        if (!rsx_button_icons_guns_up() && --s_late) return;
        s_late = 0; show(c, s_box[BX_TAB], 1);
    }
    const int in = R32(s_menu + M_FOCUS) == MY_TAB;
    if (in != s_in) {
        s_in = in; s_built = 0; s_n = 0; s_focus = s_want = -1; s_wait = 1;
        shape(c, s_menu, SH_ARROW, !in || !s_icons);
        show(c, s_box[BX_ARROW], in);
        if (in) { show(c, s_box[BX_TAB], 0); show(c, s_box[BX_TAB], 1); }       /* what was shown last is drawn last: on the arrow */
        if (!in) { icons_out(c); show(c, s_box[BX_BIG], 0); gcall(c, FN_TEXT_ID, child(s_menu, ID_D_HOW), TX_TO_UNLOCK, 0, 0); return; }   /* (the rows are the script's again: it has emptied the column) */
    }
    if (!in) return;
    if (s_built && s_n && !has_item(s_child, MY_ROW + (s_row[0].kind < 0 ? 1u : 0u))) { s_built = 0; s_wait = 1; }   /* the script built the tab again */
    if (!s_built) { if (s_wait-- > 0) return; page_build(c); }
    uint32_t f = R32(s_child + M_FOCUS);
    if (f == MY_PRESSED) {
        const int k = s_focus;
        focus_row(c, k);
        if (k >= 0 && k < s_n && s_row[k].has) {
            if (s_row[k].kind == PC_OWN_GUNS) pc_guns_own_choose(s_row[k].i, -1); else pc_guns_own_choose(-1, s_row[k].i);
            int gun, bullet; pc_guns_own_chosen(&gun, &bullet);
            fprintf(stderr, "[weapons] chosen on the page: gun %d, bullet %d\n", gun, bullet);
            if (gun != s_gun) { rows_out(c); page_build(c); focus_row(c, k); }        /* its bullets below (the guns' places stay) */
            else row_marks(c);
        }
        f = R32(s_child + M_FOCUS);
    }
    if ((int32_t)R32(s_child + M_FROZEN) <= 0 && row_of(f) < 0) {        /* he came in from the tabs: to the gun he has */
        int gun, bullet, k; pc_guns_own_chosen(&gun, &bullet);
        for (k = 0; k < s_n && !(s_row[k].kind == PC_OWN_GUNS && s_row[k].i == gun); k++) {}
        focus_row(c, k < s_n ? k : 0);
        f = R32(s_child + M_FOCUS);
    }
    const int k = row_of(f);
    if (k >= 0) s_focus = k;
    if (k != s_shown) { s_shown = k; details(c, k); }
}

/* ---- the hooks: after inf2_menu.c's, which has these slots too ------------------------------------------------ */
static ppu_hook_fn s_prev_open, s_prev_frame, s_prev_gone;
static void pass(ppu_context* c, ppu_hook_body b, ppu_hook_fn prev) { if (prev) prev(c, b); else ppu_hook_call(c, b); }
static void hook_open(ppu_context* c, ppu_hook_body b)
{
    const uint32_t m = (uint32_t)c->gpr[3];
    pass(c, b, s_prev_open);
    if (is_powers(m)) page_open(c, m);
}
static void hook_frame(ppu_context* c, ppu_hook_body b)
{
    const uint32_t m = (uint32_t)c->gpr[3];
    pass(c, b, s_prev_frame);
    if (s_menu && (m == s_menu || m == s_child) && R32(s_menu) == VT_MENU) tick(c);
}
static void hook_gone(ppu_context* c, ppu_hook_body b)
{
    const uint32_t m = (uint32_t)c->gpr[3];
    if (s_menu && m == s_menu) s_menu = 0;
    pass(c, b, s_prev_gone);
}

/* ---- without the menu: the D-pad while he aims ----------------------------------------------------------------
 * L1 held, a tap (under a fifth of a second) of D-pad left = the next gun, of D-pad right = the next bullet. The game never sees the tap;
 * held longer, the button is the game's, that much later. With the AMP in hand right is the game's at once. */
enum { P_RIGHT = 0x20, P_LEFT = 0x80, P_L1 = 0x400, TAP_MS = 200 };
static volatile unsigned long long s_play;    /* he can act until then: Cole's own update has run */
static volatile int s_next_gun, s_next_bullet;
uint16_t pc_guns_page_pad(uint16_t b)
{
    static struct { unsigned long long at; int mine; } d[2];
    static uint16_t was;
    if (!pc_guns_on() || !pc_guns_own_used()) return 0;     /* (who never picked a gun has the game's own D-pad) */
    const unsigned long long now = ps3_ms_now();
    uint16_t keep = 0;
    int gun, bullet; pc_guns_chosen(&gun, &bullet);
    const int can = now < __atomic_load_n(&s_play, __ATOMIC_ACQUIRE) && (b & P_L1) && (was & P_L1);
    for (int i = 0; i < 2; i++) {
        const uint16_t m = i ? P_RIGHT : P_LEFT;
        if (b & m) {
            if (!(was & m)) { d[i].mine = can && (!i || gun != PC_GUN_AMP); d[i].at = now; }
            if (d[i].mine && now - d[i].at >= TAP_MS) d[i].mine = 0;
            if (d[i].mine) keep |= m;
        } else {
            if (d[i].mine && now - d[i].at < TAP_MS) __atomic_fetch_add(i ? &s_next_bullet : &s_next_gun, 1, __ATOMIC_ACQ_REL);
            d[i].mine = 0;
        }
    }
    was = b;
    return keep;
}
/* In the game's own line for hints, for a moment. */
static void say(ppu_context* c, const char* t)
{
    const uint32_t box = R32(HINT_BOX);
    if (!gptr(box) || !guest_mem()) return;
    W32(s_args + 16u, ~0u); W32(s_args + 20u, str_new(SL_HINT, t)); W32(s_args + 24u, ~0u); W32(s_args + 28u, NO_TEXT);
    gcallf(c, FN_HINT, box, s_args + 16u, s_args + 24u, 0, 1.5);
}
void pc_guns_page_play(struct ppu_context* c)
{
    if (!pc_guns_on()) return;
    __atomic_store_n(&s_play, ps3_ms_now() + 250ull, __ATOMIC_RELEASE);
    const int g = __atomic_exchange_n(&s_next_gun, 0, __ATOMIC_ACQ_REL), b = __atomic_exchange_n(&s_next_bullet, 0, __ATOMIC_ACQ_REL);
    if (!g && !b) return;
    pc_guns_state s;
    if (pc_guns_read(&s) && (s.away == PC_AWAY_CUTSCENE || s.away == PC_AWAY_DEAD)) return;
    const int r = pc_guns_own_next(g ? PC_OWN_GUNS : PC_OWN_BULLETS, 1);
    int gun, bullet; pc_guns_own_chosen(&gun, &bullet);
    pc_guns_words w, q; pc_guns_own_words(PC_OWN_GUNS, gun, &w); pc_guns_own_words(PC_OWN_BULLETS, bullet, &q);
    char t[160];
    if (gun == PC_GUN_AMP) snprintf(t, sizeof t, "%s", w.name); else snprintf(t, sizeof t, "%s: %s", w.name, q.name);
    say(c, t);
    fprintf(stderr, "[weapons] next %s: %s%s\n", g ? "gun" : "bullet", t, r < 0 ? " (there is no other)" : "");
}

void inf2_guns_page_install(void)
{
    if (!pc_guns_on()) return;
    pc_guns_own_start();
    static const uint32_t need[] = { FN_OPEN, FN_FRAME, FN_GONE };
    for (unsigned i = 0; i < sizeof need / sizeof need[0]; i++)
        if (!ppu_hook_exists(need[i])) { fprintf(stderr, "[weapons] no page: this build has no hook slot 0x%08X\n", need[i]); return; }
    rsx_button_icons_guns(1);
    s_prev_open = ppu_hook_get(FN_OPEN); s_prev_frame = ppu_hook_get(FN_FRAME); s_prev_gone = ppu_hook_get(FN_GONE);
    ppu_hook_set(FN_OPEN, hook_open); ppu_hook_set(FN_FRAME, hook_frame); ppu_hook_set(FN_GONE, hook_gone);
    fprintf(stderr, "[weapons] a Weapons tab in the powers menu: on (PS3_PC_GUNS)\n");
}
