/*
 * (pc_draws) The recorded frames of PS3_PC_DRAWS on the GPU: test_pc_draws_engine.c's frames (its lists, passes, clears,
 * characters, patched programs ...) through the real draw engine and the real Vulkan backend, headless, no game.
 * Every colour target's pixels are read back every few frames. The first run writes them to a file, the others compare
 * with it, pixel by pixel: every draw where it stands (PS3_PC_DRAWS=0) against collected, sorted and instanced draws
 * recorded the whole way (_DIRECT=0), as data (vk_draws.inc), characters one by one or as data (_SKIN).
 *     python -I test_vk_draws_win.py      Usage: test_vk_draws <write|compare> <file> [seed] [frames]
 */
#define PC_TEST_REAL_BACKEND
#include "../rsx_vulkan_backend.c"
#include "ps3emu/pc_skin.h"

static u8* s_pp; static u32 s_pp_row;                       /* the poses' part of the skinning buffer */
uint32_t pc_skin_pool_bytes(void) { return 1u << 20; }
void pc_skin_pool(void* mapped, uint32_t first_row, uint32_t bytes) { (void)bytes; s_pp = (u8*)mapped; s_pp_row = first_row; }
void pc_skin_frame_done(void) { }
int pc_skin_on(void) { return 1; }

#define mix t_mix
#define cmp t_cmp
#define tex t_tex
#define run t_run
#define surface t_surface
#include "test_pc_draws_engine.c"

static FILE* s_ref; static int s_write; static u32 s_every = 5u;
static u64 s_lit, s_npix, s_ndiff, s_nimg, s_nbad; static u32 s_maxd, s_firstbad = ~0u;
static u64 s_t_ran, s_t_skin, s_t_inst, s_t_cmd, s_t_first, s_t_plain;
static u8 s_px[256 * 256 * 4], s_rf[256 * 256 * 4];

static void real_init(void)
{
    if (rsx_vulkan_backend_init(1280, 720, "test") != 0 || !s_vk.eng_active) { printf("[SKIP] no Vulkan here\n"); exit(77); }
}
static void real_poses(u32 fr)
{
    static u32 slot, had[10];
    (void)fr;
    if (!s_pp) { vk_skb_init(); if (!s_pp) { printf("[FAIL] no pose memory\n"); exit(2); } }
    for (u32 c = 0; c < 10u; c++) {
        if (had[c] == s_pose[c]) continue;
        const u32 at = (slot++ % 480u) * 128u;
        float* f = (float*)(s_pp + (size_t)at * 16u);
        for (u32 b = 0; b < 40u; b++) for (u32 e = 0; e < 12u; e++) {
            const float n = (float)((s_pose[c] * 31u + b * 17u + e * 7u) % 97u) * 0.004f;
            f[b * 12u + e] = (e & 3u) == 3u ? 0.01f * (float)c + n * 0.3f : ((e & 3u) == (e >> 2) ? 1.0f : 0.0f) + n * 0.5f;
        }
        s_posr[c][1] = had[c] ? s_posr[c][0] : s_pp_row + at; s_posr[c][0] = s_pp_row + at; had[c] = s_pose[c];
    }
}
static void real_frame(u32 fr)
{
    s_t_ran += s_vdr.n_ran; s_t_skin += s_vdr.n_skin; s_t_cmd += s_vdr.n_cmd; s_t_first += s_vdr.n_first; s_t_plain += s_vdr.n_plain; s_t_inst += s_vdr.n_inst;
    const u64 fs = s_vdr.frames; memset(&s_vdr, 0, sizeof s_vdr); s_vdr.frames = fs;
    if (fr < 40u) { Sleep(25); }                            /* the pipelines' workers get ahead */
    if (fr % s_every != s_every - 1u) return;
    u32 n = 0;
    for (u32 h = 1; h < VK_ENG_MAX_OBJ; h++) {
        if (s_eobj[h].kind != VK_ENG_COLOR || s_eobj[h].gw != 256u || s_eobj[h].gh != 256u) continue;
        memset(s_px, 0xEE, sizeof s_px);
        vk_eng_readback(NULL, h, 0, 0, 256, 256, s_px, 1024u);
        n++;
        for (u32 i = 0; i < 65536u; i++) s_lit += (s_px[i * 4u] | s_px[i * 4u + 1u] | s_px[i * 4u + 2u]) != 0;
        if (s_write) { fwrite(&n, 4, 1, s_ref); fwrite(s_px, 1, sizeof s_px, s_ref); s_nimg++; continue; }
        u32 q = 0;
        if (fread(&q, 4, 1, s_ref) != 1 || q != n || fread(s_rf, 1, sizeof s_rf, s_ref) != sizeof s_rf) { printf("[FAIL] frame %u: another number of pictures\n", fr); exit(1); }
        u32 d = 0;
        for (u32 i = 0; i < 65536u; i++) {
            u32 a = 0;
            for (u32 k = 0; k < 4u; k++) { const int e = abs((int)s_px[i * 4u + k] - (int)s_rf[i * 4u + k]); if ((u32)e > a) a = (u32)e; }
            if (a) d++;
            if (a > s_maxd) s_maxd = a;
        }
        s_nimg++; s_npix += 65536u; s_ndiff += d;
        if (d) { s_nbad++; if (s_firstbad == ~0u) { s_firstbad = fr; printf("frame %u, picture %u: %u pixels differ\n", fr, n, d); } }
    }
}
static void real_done(void)
{
    printf("%llu pictures (%.0f%% of their pixels drawn), %llu with a difference: %llu pixels, at most %u steps | draws as data %llu (characters' pieces %llu) in %llu commands,"
           " the whole way %llu, on a plain run %llu\n", (unsigned long long)s_nimg, 100.0 * (double)s_lit / (65536.0 * (double)(s_nimg ? s_nimg : 1u)), (unsigned long long)s_nbad, (unsigned long long)s_ndiff, s_maxd,
           (unsigned long long)s_t_ran, (unsigned long long)s_t_skin, (unsigned long long)s_t_cmd, (unsigned long long)s_t_first, (unsigned long long)s_t_plain);
    fflush(stdout);
    fclose(s_ref);
    rsx_vulkan_backend_shutdown();
}
int main(int argc, char** argv)
{
    if (argc < 3) { printf("usage: test_vk_draws <write|compare> <file> [seed] [frames]\n"); return 2; }
    s_write = !strcmp(argv[1], "write");
    if (argc > 3) s_rng = (u32)strtoul(argv[3], NULL, 0) * 2654435761u + 77u;
    s_ref = fopen(argv[2], s_write ? "wb" : "rb"); s_out = fopen("NUL", "wb");
    vm_base = (u8*)VirtualAlloc(NULL, GUEST_BYTES, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!vm_base || !s_ref || !s_out) { printf("[FAIL] memory or file\n"); return 2; }
    ppu_vm_size = GUEST_BYTES;
    g_pcd_hold = 1;
    t_run(argc > 4 ? (u32)atoi(argv[4]) : 200u);
    return s_nbad ? 1 : 0;
}
