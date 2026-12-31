/* Issue 237: the search for the move camera (pc_fp.c) in an object that is full of anything, as one the game has freed is. No number in it may lead
 * to a read of a closed page: here every page that is not made for the test is closed, and the page map says 1 for all of them, as the store path's
 * map does. A read there ends this program, as it ended the game on Linux.
 *   build: work\fptests.cmd; the parts of the game that this way never calls stay unresolved (/FORCE:UNRESOLVED) */
#include <windows.h>
#ifndef PC_FP_C
#define PC_FP_C "../pc_fp.c"
#endif
#include PC_FP_C
#include <stdio.h>
#include <stdlib.h>
uint8_t* vm_base;
unsigned char g_ppu_st_pmap[1u << 20];
static long n, bad;
#define CHECK(c, ...) do { n++; if (!(c)) { bad++; printf(__VA_ARGS__); printf("\n"); } } while (0)
static void put(uint32_t ea, uint32_t v) { v = __builtin_bswap32(v); memcpy(vm_base + ea, &v, 4); }
static void page_at(uint32_t ea, uint32_t len) { if (!VirtualAlloc(vm_base + ea, len, MEM_COMMIT, PAGE_READWRITE)) exit(3); }
static LONG WINAPI closed(EXCEPTION_POINTERS* e)
{
    const uintptr_t a = (uintptr_t)e->ExceptionRecord->ExceptionInformation[1] - (uintptr_t)vm_base;
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || a >> 32) return EXCEPTION_CONTINUE_SEARCH;
    printf("WRONG: a read of a closed page, 0x%08X\n", (unsigned)a); fflush(stdout); ExitProcess(2);
}
int main(void)
{
    enum { COLE = 0x40000000, CAM = 0x40010000, GUN = 0x40020000, VT = 0x00900000, FN = 0x00901000, CLOSED = 0xD0000000 };
    vm_base = VirtualAlloc(NULL, 0x100010000ull, MEM_RESERVE, PAGE_READWRITE); if (!vm_base) return 3;
    AddVectoredExceptionHandler(1, closed);
    page_at(0x10000, 0x00BA4000 - 0x10000); page_at(COLE, 0x40000);
    memset(g_ppu_st_pmap + 0x10, 1, 0xDFFFF - 0x10);
    put(COLE_AT, COLE); put(COLE, VT_COLE);
    s_on = 1; s_want = 1;

    /* a real one is found, where the game has it and elsewhere */
    put(VT + 8, FN); put(FN, FN_MOVE_CAM);
    put(GUN + G_MOVE_CAM, VT); s_gun = GUN; CHECK(move_cam() == GUN + G_MOVE_CAM, "the move camera is not found");
    put(GUN + G_MOVE_CAM, 0); put(GUN + 0x400, VT); s_gun = 0; move_cam(); s_gun = GUN; CHECK(move_cam() == GUN + 0x400, "the move camera is not found elsewhere");

    /* anything: numbers that lead to closed pages at once, by one step (the first report) and by two (the second) */
    unsigned dice = 7;
    for (int round = 0; round < 400; round++) {
        for (uint32_t o = 0; o < 0x1180; o += 4) {
            dice = dice * 1664525u + 1013904223u;
            const uint32_t any = dice, to[] = { CLOSED + (any & 0xFFF), CLOSED + 0x102000 + (any & 0x1FFF), any, 0x41200000 + (any >> 12), 0x3F800000, VT + 0x100 + (any >> 28), 0x00047B17 };
            put(GUN + o, to[(any >> 9) % 7]);
        }
        for (uint32_t k = 0; k < 0x120; k += 4) { dice = dice * 1664525u + 1013904223u; put(VT + 0x100 + k, dice & 1 ? CLOSED + (dice >> 20) : dice); }
        put(0x00047B1C, 0xD01021F0); put(0x00047B20, 0xF0D01021);
        s_gun = 0; pc_fp_free_frame(CAM, 0); pc_fp_free_frame(CAM, 1);
        s_gun = GUN; pc_fp_free_frame(CAM, 0); pc_fp_free_frame(CAM, 1);
        n++;
    }
    printf("%ld checks, %ld wrong\n", n, bad); return bad != 0;
}
