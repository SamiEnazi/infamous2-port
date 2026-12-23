/* Host test: the PC's pose request against the game's job buffers (see pose_image_host.py). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stddef.h>
#include "lifted.inc"
#include "pose/pose_image.h"

extern "C" { uint8_t* vm_base; int vm_inline_ok = 1; uint32_t ppu_vm_size = 0; uint32_t ppu_hle_inject_base = 0xFFFFFFF0u; }
extern "C" {
unsigned char g_ppu_toc_ok[4096]; unsigned char g_ppu_st_pmap[1u << 20];
void ppu_lean_st8(uint32_t, uint8_t) {} void ppu_lean_st16(uint32_t, uint16_t) {} void ppu_lean_st32(uint32_t, uint32_t) {} void ppu_lean_st64(uint32_t, uint64_t) {}
void ppu_store_pm_recheck(uint32_t, uint32_t) {}
int ppu_hook_register(uint32_t, ppu_hook_fn volatile*) { return 0; }
}
enum : uint32_t { SIZE = 0x04000000u, STK = 0x03F00000u, JOBS = 0x01000000u, BLOCK = 0x01001000u, LIST = 0x01001100u, POSES = 0x01002000u, BLENDS = 0x01003000u,
                  PAIRS = 0x01004000u, ROOMS = 0x01005000u, CURSOR = 0x01006000u, VALUES = 0x01007000u, BACK = 0x01008000u, ROOT = 0x01009000u, TOKEN = 0x01009100u,
                  RIG = 0x0100A000u, PIECES = 0x01100000u, RING = 0x02000000u };
static uint32_t s_ring, s_last;
static uint32_t R(uint32_t a) { return pi_r32(vm_base + a); }
static void W(uint32_t a, uint32_t v) { pi_w32(vm_base + a, v); }
/* the jobs' ring: the next piece, 16-aligned, with what was in it before (never cleared) */
void func_0038ACAC(ppu_context* c) { s_last = s_ring; s_ring += ((uint32_t)c->gpr[4] + 15) & ~15u; c->gpr[3] = s_last; }
void func_00626900(ppu_context* c) { memcpy(vm_base + (uint32_t)c->gpr[3], vm_base + (uint32_t)c->gpr[4], (uint32_t)c->gpr[5]); }
void func_0054D598(ppu_context* c) { c->gpr[3] = 0; }
void func_0038B644(ppu_context* c) { W((uint32_t)c->gpr[3], 0x02050007u); }
void func_0038AC78(ppu_context*) {}

static uint64_t s_x = 0x9E3779B97F4A7C15ull;
static uint32_t rnd() { s_x ^= s_x << 13; s_x ^= s_x >> 7; s_x ^= s_x << 17; return (uint32_t)(s_x >> 16); }
static uint32_t below(uint32_t n) { return n ? rnd() % n : 0; }
static ppu_context base() { ppu_context c; memset(&c, 0, sizeof c); c.gpr[1] = STK; c.gpr[2] = 0x9DB730ull; return c; }
static uint32_t s_out;                                           /* reads outside of what the test wrote */
static const uint8_t* rd(void*, uint32_t ea, uint32_t n) { if (ea < PIECES || ea + n > RING) { s_out++; return 0; } return vm_base + ea; }

static uint32_t s_piece;
/* a piece somewhere: its bytes random; mostly 16-aligned sizes, small ones odd */
static uint32_t piece(uint32_t* size) { *size = below(8) ? 16 * (1 + below(12)) : 1 + below(15); s_piece = (s_piece + 15) & ~15u; const uint32_t ea = s_piece; s_piece += *size; for (uint32_t i = 0; i < *size; i += 4) W(ea + i, rnd()); return ea; }
static void lists(void)
{
    s_piece = PIECES;
    for (uint32_t i = 0; i < 0x34; i += 4) W(JOBS + i, rnd());
    W(JOBS + 0x44, BLOCK); W(JOBS + 0x48, LIST);
    const uint32_t nl = 1 + below(below(4) ? 26 : PP_MAX_LEAVES), nn = nl - 1;
    for (uint32_t i = 0; i < 16 * 64; i += 4) { W(POSES + i, rnd()); W(BLENDS + i, rnd()); }
    for (uint32_t i = 0; i < 64; i++) { W(POSES + 16 * i + 12, 0); W(BLENDS + 16 * i + 12, 0); if (!below(4)) vm_base[POSES + 16 * i + 12] = 1; }
    W(BLOCK + 4, POSES); W(BLOCK + 8, nl); W(BLOCK + 0x14, BLENDS); W(BLOCK + 0x18, nn); W(BLOCK + 0x24, PAIRS); W(BLOCK + 0x34, ROOMS);
    uint32_t pairs = 0, rooms = 0, room_bytes = 0;
    if (below(3)) for (uint32_t k = 1 + below(12); k; k--) {     /* entries with touch lists: runs of the same name, some come back */
        const uint32_t name = nn && below(2) ? 0x4000u | below(nn) : 0x8000u | below(nl);
        for (uint32_t m = 1 + below(5); m && pairs < PI_PAIRS; m--) { W(PAIRS + 8 * pairs, name); W(PAIRS + 8 * pairs++ + 4, room_bytes); if (below(2) || !rooms) { uint32_t z; const uint32_t ea = piece(&z); W(ROOMS + 8 * rooms, z); W(ROOMS + 8 * rooms++ + 4, ea); room_bytes += (z + 15) & ~15u; } }
    }
    W(BLOCK + 0x28, pairs); W(BLOCK + 0x38, rooms); W(BLOCK, room_bytes);
    uint32_t values = 0, nval = 0, back = 0, nback = 0;
    const uint32_t ncur = below(3) ? 1 + below(60) : 0;
    for (uint32_t i = 0; i < 2 * ncur; i += 4) W(CURSOR + i, rnd());
    if (ncur) for (uint32_t k = below(20); k; k--) { uint32_t z; const uint32_t ea = piece(&z); W(VALUES + 8 * nval, z); W(VALUES + 8 * nval++ + 4, ea); values += (z + 15) & ~15u; }
    if (nval) for (uint32_t k = below(8); k; k--) { uint32_t z; const uint32_t ea = piece(&z); W(BACK + 8 * nback, z); W(BACK + 8 * nback++ + 4, ea); back += (z + 15) & ~15u; }
    W(LIST, CURSOR); W(LIST + 4, ncur); W(LIST + 0x10, VALUES); W(LIST + 0x14, nval); W(LIST + 0x20, values); W(LIST + 0x24, BACK); W(LIST + 0x28, nback); W(LIST + 0x34, back);
    W(LIST + 0x38, 0); W(LIST + 0x3C, 0);
    for (uint32_t i = 0; i < 64; i += 4) W(ROOT + i, rnd());
}
static uint8_t s_a[0x12000] __attribute__((aligned(64))), s_b[0x12000] __attribute__((aligned(64)));
int main()
{
    vm_base = (uint8_t*)calloc(1, SIZE);
    if (FILE* f = fopen("image.bin", "rb")) { fread(vm_base, 1, 0xB00000, f); fclose(f); }
    memset(g_ppu_st_pmap, 1, sizeof g_ppu_st_pmap); memset(g_ppu_toc_ok, 0, sizeof g_ppu_toc_ok);
    const uint32_t A = 0x1234560u, B = 0x2345670u, C = 0x3456780u;
    W(RIG + 0x1C, 0x4D200000u);
    static pi_note n; static pp_req q;
    pp_io io = { rd, 0, 0 };
    uint32_t bad = 0, same = 0, bytes = 0, touched = 0;
    for (int turn = 0; turn < 300000 && bad < 10; turn++) {
        lists();
        for (uint32_t i = 0; i < 0x2000; i += 4) W(RING + i, 0xCDCDCDCDu);           /* what an earlier job left in the ring */
        s_ring = RING;
        const int took = pi_take(&n, vm_base, JOBS, BLOCK, LIST);
        pi_params(&n, vm_base + ROOT, A, B, C);
        const uint32_t size = took ? pi_block(&n, &io, s_a) : 0;
        /* the game's way */
        ppu_context c = base();
        c.gpr[3] = BLOCK; game_000F3668(&c);
        const uint32_t ok1 = (uint8_t)c.gpr[3];
        c = base(); c.gpr[3] = LIST; game_00033B88(&c);
        const uint32_t ok2 = (uint8_t)c.gpr[3];
        c = base(); c.gpr[3] = JOBS; game_000F3B18(&c);
        const uint32_t ok3 = (uint8_t)c.gpr[3];
        c = base(); c.gpr[3] = TOKEN; c.gpr[4] = JOBS; c.gpr[5] = RIG; c.gpr[6] = ROOT; c.gpr[7] = A; c.gpr[8] = B; c.gpr[9] = C;
        game_000F3DE8(&c);
        const uint8_t* kp = vm_base + s_last + 0x50;
        const uint32_t elements = R(JOBS + 0x4C), at = R(JOBS + 0x50);
        uint32_t to = 0, need = 0;
        for (uint32_t i = 0; i < elements; i++) {
            const uint32_t z = R(at + 8 * i) & 0x7FFF, ea = R(at + 8 * i + 4);
            if (!z) continue;
            if (to + z + 16 < sizeof s_b) memcpy(s_b + to + (ea & 15), vm_base + ea, z);
            to += (z + 15) & ~15u;
        }
        need = to;
        if (!took) { if (ok1 && ok2 && ok3 && need <= PI_BLOCK) { bad++; printf("turn %d: not taken, %u bytes\n", turn, need); } continue; }
        /* the same bytes, but for what lies between the pieces and behind the index's last number (the game leaves old bytes there) */
        const uint32_t nl = R(BLOCK + 8), nn = R(BLOCK + 0x18), pairs = R(BLOCK + 0x28), index_end = 16 * (nl + nn) + 2 * pairs;
        int wrong = 0;
        if (size != need) { wrong = 1; printf("turn %d: %u bytes, the game's %u\n", turn, size, need); }
        uint32_t p = 0;
        for (uint32_t i = 0; i < elements && !wrong; i++) {
            const uint32_t z = R(at + 8 * i) & 0x7FFF, ea = R(at + 8 * i + 4);
            if (!z) continue;
            const uint32_t end = p == 0 ? index_end : z;
            for (uint32_t k = 0; k < end; k++) if (s_a[p + (ea & 15) + k] != s_b[p + (ea & 15) + k]) {
                const uint32_t ncur = R(LIST + 4);               /* (behind the cursor's end too) */
                if (ea == R(LIST + 0x3C) && k >= 2 * ncur) break;
                wrong = 1; printf("turn %d: piece %u of %u at %u (+%u of %u): %02X, the game's %02X (nl %u nn %u pairs %u)\n", turn, i, elements, p, k, z, s_a[p + k], s_b[p + k], nl, nn, pairs); break;
            }
            p += (z + 15) & ~15u;
        }
        for (uint32_t k = 0; k < 0x9C && !wrong; k++) if ((k < 0x34 || k >= 0x40) && n.kp[k] != kp[k]) { wrong = 1; printf("turn %d: parameter +%02X: %02X, the game's %02X\n", turn, k, n.kp[k], kp[k]); }
        const int no = wrong ? 0 : pi_request(&n, s_a, size, RIG, 1234, &q);
        if (no) { wrong = 1; printf("turn %d: no request (%d)\n", turn, no); }
        if (!wrong && q.nback != R(LIST + 0x28)) { wrong = 1; printf("turn %d: %u pieces back, the game's %u\n", turn, q.nback, R(LIST + 0x28)); }
        if (wrong) bad++; else { same++; bytes += size >> 4; touched += pairs != 0; }
    }
    printf("requests: %u the same as the game's (%u with touch lists, mean %u bytes), %u not, %u reads outside\n", same, touched, same ? (uint32_t)(16ull * bytes / same) : 0, bad, s_out);
    bad += s_out;

    /* lists that are none. The pieces are checked by the reader, as the engine's does */
    uint32_t taken = 0, not_ = 0, done = 0;
    static const uint32_t odd[] = { 0xFFFFFFFFu, 0x7FFFFFFFu, 0x80000000u, 0, 1, 0x4000, 0x4001, 0x8000, 0xFFFF, 0x7FC00000u };
    for (int turn = 0; turn < 300000; turn++) {
        lists();
        for (int k = 1 + below(3); k; k--) {
            const uint32_t v = odd[below(10)];
            switch (below(6)) {
            case 0: W(BLOCK + 4 * below(16), v); break;
            case 1: W(LIST + 4 * below(16), v); break;
            case 2: W(PAIRS + 4 * below(24), v); break;
            case 3: W(ROOMS + 4 * below(16), v); break;
            case 4: W(VALUES + 4 * below(24), v); break;
            case 5: W(BACK + 4 * below(12), v); break;
            }
        }
        memset(&n, 0xEE, sizeof n);
        /* (a list moved to a wild address: the engine's memory is there or the reader says no; here only what lies in the test's is looked at) */
        const uint32_t at7[7] = { BLOCK + 4, BLOCK + 0x14, BLOCK + 0x24, BLOCK + 0x34, LIST, LIST + 0x10, LIST + 0x24 };
        int in = 1; for (uint32_t o : at7) if (R(o) >= 0x10000u && R(o) <= 0xEFFF0000u && R(o) > SIZE - 0x10000u) in = 0;
        if (!in) continue;
        if (!pi_take(&n, vm_base, JOBS, BLOCK, LIST)) { not_++; continue; }
        taken++;
        if (n.nown > PI_OWN_BYTES || n.npiece > PI_PIECES) { bad++; printf("over its room\n"); }
        pi_params(&n, vm_base + ROOT, A, B, C);
        memset(s_a, 0xAB, sizeof s_a);
        const uint32_t size = pi_block(&n, &io, s_a);
        for (uint32_t i = PI_BLOCK + 64; i < sizeof s_a; i++) if (s_a[i] != 0xAB) { bad++; printf("block over its room at %u\n", i); break; }
        if (size && !pi_request(&n, s_a, size, RIG, 1234, &q)) { done++; if (q.data_size > PI_BLOCK + 16 || q.touch_at > size || q.nback > PP_MAX_BACK) { bad++; printf("a request over its block\n"); } }
    }
    printf("odd lists: %u taken (%u made a request), %u not taken; %u wrong\n", taken, done, not_, bad);
    return bad != 0;
}
