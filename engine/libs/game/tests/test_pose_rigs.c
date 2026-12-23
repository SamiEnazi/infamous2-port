/* The pose evaluator's table of rigs (pose/pose_eval.c): 50 loads, each with its characters at other addresses. The characters in
 * play keep their rigs: none is read again while it is posed every frame, and the ones from before the load make room.
 *   clang -std=gnu17 -O1 -msse4.1 -I engine/include -I engine engine/libs/game/tests/test_pose_rigs.c -o t.exe -lm && t.exe */
#include "../pose/pose_eval_v2.c"

pp_count g_pp_count;
int g_pp_lod = 1, g_pp_share = 1, g_pp_bake = 1;

#define RIG_BYTES 0x200u
static uint8_t s_mem[0x400];                        /* one joint, no steps; the same rig stands at every address */
static void w16(uint32_t o, uint32_t v) { s_mem[o] = (uint8_t)(v >> 8); s_mem[o + 1] = (uint8_t)v; }
static void w32(uint32_t o, uint32_t v) { w16(o, v >> 16); w16(o + 2, v & 0xFFFFu); }
static const uint8_t* my_read(void* me, uint32_t ea, uint32_t n) { (void)me; (void)n; return ea >= 0x10000000u ? s_mem : s_mem + 0x300; }
static void my_write(void* me, uint32_t ea, const uint8_t* p, uint32_t n) { (void)me; (void)ea; (void)p; (void)n; }
static const pp_io s_io = { my_read, my_write, NULL };

static uint32_t s_seed = 1;
static uint32_t any(void) { s_seed = s_seed * 1664525u + 1013904223u; return s_seed >> 8; }

int main(void)
{
    enum { LOADS = 50, LIVE = 200, FRAMES = 60 };
    static uint32_t live[LIVE];
    static pp_rig* had[LIVE];
    w16(0, 1); w16(2, 1);                           /* joints: all, animated */
    w16(4, 0x40 - 4);                               /* the rest pose's block at 0x40 */
    w16(0x10, 0x30 - 0x10);                         /* the steps: none (the byte at 0x30 is 0) */
    w16(0x12, 0x34 - 0x12); w16(0x34, 0xFFFFu);     /* the parents: none */
    w16(0x16, 0x38 - 0x16);
    w32(0x24, 0x1000);                              /* the inverse rest matrices: s_mem + 0x300 */
    w32(0x40, 0x45533033u); w16(0x50, 1);
    w32(0x58, 0x80 - 0x58); w32(0x40 + 0x2C, 0xC0 - 0x6C);
    w32(0x80 + 12, 0x3F800000u);                    /* turn 0,0,0,1; place 0; scale 1 */
    for (uint32_t i = 0; i < 4; i++) w32(0xA0 + 4 * i, 0x3F800000u);
    for (uint32_t i = 0; i < 3; i++) w32(0x300 + 16 * i + 4 * i, 0x3F800000u);

    uint32_t frame = 1, again = 0, moved = 0;
    int why = 0, bad = 0;
    for (int l = 0; l < LOADS; l++) {
        for (int i = 0; i < LIVE; i++) live[i] = 0x10000000u + (any() % 0x100000u) * 0x100u;
        for (int f = 0; f < FRAMES; f++) {
            const uint64_t made = g_pp_count.rigs;
            pp_api_v2.quiet(++frame, 1u << 20);
            for (int i = 0; i < LIVE; i++) {
                pp_rig* r = rig_of(&s_io, live[i], RIG_BYTES, &why);
                if (!r) { printf("no rig: %d\n", why); return 2; }
                if (f && r != had[i]) moved++;
                had[i] = r;
            }
            if (f) again += (uint32_t)(g_pp_count.rigs - made);
        }
    }
    printf("  %d loads of %d rigs, %d frames each: %llu rigs made, %u of them again while in play, %u moved\n", LOADS, LIVE, FRAMES,
           (unsigned long long)g_pp_count.rigs, again, moved);
    bad += again || moved || g_pp_count.rigs > (uint64_t)LOADS * LIVE;
    puts(bad ? "FAILED" : "all right");
    return bad;
}
