/* pc_city_game.c -- the static city: the game's own calls that put a draw instance into the scene, take it out or change
 * what it shows (PS3_PC_CITY; the registry is libs/video/pc_city*.c, its source side pc_city_src.c).
 *
 * A cell of the scene keeps the instances that never move in a list of their own (cell +0x48: {array, count, .., capacity}).
 * What goes on that list is handed to the registry; it is taken back before it comes off or its memory is freed. Nothing
 * here runs once a frame, and nothing of the game's data is changed. A lift without the slots: the registry stays empty and
 * the old path draws everything.
 *
 *   0x2EC3F4  cell_add_static (r3 cell, r4 instance)            0x2EC070  cell_remove_static (r3 cell, r4 instance)
 *   0x2EC8AC  cell_clear (r3 cell): a cell is unlinked or destroyed with what is still on its lists
 *   0x138288  an instance's destructor (r3; may be 0)           chained: [blend] has it too
 * Writers of what an instance shows, after it was placed:
 *   0x137F88 / 0x137F78  the whole instance hidden / shown (r3 its first word)
 *   0x138668 / 0x13840C  entries by a list of numbers           0x138778 / 0x1387F0  the entries of one mesh
 *   0x13886C             all entries                            0x1388C8 / 0x13891C  a range of entries
 *   0x1385D8             an entry's material (r3 instance, r4 entry)
 * Any other writer (an entry's fade byte, 0x138620: called for moving things all the time) is found by the registry's own
 * guard, which compares every entry about once in two seconds. */
#include "../../runtime/ppu/ppu_context.h"
#include "../../include/ps3emu/ppu_hooks.h"
#include "../video/pc_city.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern uint8_t* vm_base;

static inline int gok(uint32_t ea) { return ea >= 0x10000u && ea < 0xC0000000u; }
static inline uint32_t g32(uint32_t ea) { uint32_t v; memcpy(&v, vm_base + ea, 4); return __builtin_bswap32(v); }

enum { H_ADD, H_REMOVE, H_CLEAR, H_GONE, H_HIDE, H_SHOW, H_HIDE_LIST, H_SHOW_LIST, H_HIDE_MESH, H_SHOW_MESH, H_HIDE_ALL,
       H_HIDE_RANGE, H_SHOW_RANGE, H_MATERIAL, H_COUNT };
static ppu_hook_fn s_was[H_COUNT];
static void go_on(int h, ppu_context* c, ppu_hook_body body) { if (s_was[h]) s_was[h](c, body); else ppu_hook_call(c, body); }

static void hook_add(ppu_context* c, ppu_hook_body body)
{
    const uint32_t inst = (uint32_t)c->gpr[4];
    go_on(H_ADD, c, body);
    if (gok(inst)) pc_city_src_attach(inst);
}
static void hook_remove(ppu_context* c, ppu_hook_body body) { pc_city_src_detach((uint32_t)c->gpr[4]); go_on(H_REMOVE, c, body); }
static void hook_clear(ppu_context* c, ppu_hook_body body)
{
    const uint32_t cell = (uint32_t)c->gpr[3];
    if (gok(cell)) {
        const uint32_t a = g32(cell + 0x48u), n = g32(cell + 0x4Cu);
        if (gok(a) && n <= 65536u && gok(a + 4u * n)) for (uint32_t i = 0; i < n; i++) pc_city_src_detach(g32(a + 4u * i));
    }
    go_on(H_CLEAR, c, body);
}
static void hook_gone(ppu_context* c, ppu_hook_body body) { pc_city_src_detach((uint32_t)c->gpr[3]); go_on(H_GONE, c, body); }

/* what moves is never registered: its byte +0x58 answers for the many calls that are not about the city */
static inline void changed(uint32_t inst) { if (gok(inst) && vm_base[inst + 0x58u] == 1u) pc_city_src_touch(inst); }
#define WRITER(name, h) static void name(ppu_context* c, ppu_hook_body body) { const uint32_t i = (uint32_t)c->gpr[3]; go_on(h, c, body); changed(i); }
WRITER(hook_hide, H_HIDE)
WRITER(hook_show, H_SHOW)
WRITER(hook_hide_list, H_HIDE_LIST)
WRITER(hook_show_list, H_SHOW_LIST)
WRITER(hook_hide_mesh, H_HIDE_MESH)
WRITER(hook_show_mesh, H_SHOW_MESH)
WRITER(hook_hide_all, H_HIDE_ALL)
WRITER(hook_hide_range, H_HIDE_RANGE)
WRITER(hook_show_range, H_SHOW_RANGE)
WRITER(hook_material, H_MATERIAL)

void pc_city_game_install(void)
{
    static int done;
    if (done || !pc_city_on()) return;
    done = 1;
    static const struct { uint32_t at; ppu_hook_fn fn; int needed; } H[H_COUNT] = {
        [H_ADD] = { 0x002EC3F4u, hook_add, 1 },             [H_REMOVE] = { 0x002EC070u, hook_remove, 1 },
        [H_CLEAR] = { 0x002EC8ACu, hook_clear, 1 },         [H_GONE] = { 0x00138288u, hook_gone, 1 },
        [H_HIDE] = { 0x00137F88u, hook_hide, 1 },           [H_SHOW] = { 0x00137F78u, hook_show, 0 },
        [H_HIDE_LIST] = { 0x00138668u, hook_hide_list, 1 }, [H_SHOW_LIST] = { 0x0013840Cu, hook_show_list, 0 },
        [H_HIDE_MESH] = { 0x00138778u, hook_hide_mesh, 1 }, [H_SHOW_MESH] = { 0x001387F0u, hook_show_mesh, 0 },
        [H_HIDE_ALL] = { 0x0013886Cu, hook_hide_all, 1 },   [H_HIDE_RANGE] = { 0x001388C8u, hook_hide_range, 1 },
        [H_SHOW_RANGE] = { 0x0013891Cu, hook_show_range, 0 }, [H_MATERIAL] = { 0x001385D8u, hook_material, 0 },
    };
    for (int i = 0; i < H_COUNT; i++)
        if (H[i].needed && !ppu_hook_exists(H[i].at)) {
            fprintf(stderr, "[city] this lift has no hook slot 0x%08X: the city stays with the old path\n", H[i].at);
            return;
        }
    for (int i = 0; i < H_COUNT; i++) {
        if (!ppu_hook_exists(H[i].at)) { fprintf(stderr, "[city] no hook slot 0x%08X: found later, by the guard\n", H[i].at); continue; }
        s_was[i] = ppu_hook_get(H[i].at);
        ppu_hook_set(H[i].at, H[i].fn);
    }
}
