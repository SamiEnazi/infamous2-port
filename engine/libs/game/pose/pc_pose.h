/* pc_pose.h -- the characters' poses as one PC system (track C1c, 2026-12-22): from the clips a character plays to the matrices it
 * is drawn and hit by. Shared by the evaluator (pose_eval.c, built three times for the CPU) and the system around it (pose_system.c).
 *
 * The PS3 way (0x32C04 -> 0xF3668, 0x33B88, 0xF3B18, 0xF3DE8 -> SPU job 218): a job a character a frame, its inputs packed for a
 * 256 KB local store, every clip's key bits searched for every track, the character's program walked step by step, all joints of
 * everybody, 30 times a second, also for a person three pixels high behind a wall.
 * Here:
 *  - a pose is made when its character was updated (the world clock, inf2_worldclock.h); in between nothing is done and nothing
 *    is uploaded: the renderer blends the last two palettes;
 *  - main writes a request (which clips, at which time, blended how) into host memory; the pool's threads take requests until
 *    none is left, many a task;
 *  - a rig is turned into host tables once (pose_rig.h): joints in the order of how much of the picture they move, so a level of
 *    detail is the front part of every table; the program's steps thinned to what the result needs;
 *  - a clip's frames are unpacked once, in the background (pose_bake.h): a sample is two rows of a table, no search;
 *  - four joints at a time from the first to the last step (SSE4.1; the matrices eight at a time with AVX);
 *  - far people who play the same clips at the same moment share the result.
 * Switches (pose_system.c): PS3_PC_POSE_HOST=0 the job per character as before, 2 the check; PS3_PC_POSE_LOD=0 all joints at every
 * distance; PS3_PC_POSE_SHARE=0; PS3_PC_POSE_BAKE_MB=<n> the unpacked clips' room. */
#ifndef PC_POSE_H
#define PC_POSE_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

/* from this many dots a centimetre on no joint is left out (pose_rig.h: the smallest class reaches 3 cm, 3 x 0.7 x this = 1.5) */
#define PP_PX_FULL 0.7150f
enum { PP_MAX_JOINTS = 512, PP_MAX_LEAVES = 64, PP_MAX_STEPS = 64, PP_MAX_PINS = 24, PP_MAX_BACK = 24, PP_LODS = 5 };

/* a clip at a time. mirror: its left and right change places; swaps: the rig's channel pairs do; touches: n lists of the game's
 * from `touch` on (an index into the request's touch table) */
typedef struct pp_leaf { uint32_t clip; float time; uint8_t mirror, swaps; uint16_t ntouch, touch, unused; } pp_leaf;
/* two of them blended: a, b = 0x8000 | leaf or 0x4000 | node. kind 0: a to b by t; 1 .. 6 the layers of job218.c */
typedef struct pp_node { uint16_t kind, a, b; uint8_t mirror, swaps; uint16_t ntouch, touch; float t; } pp_node;
typedef struct pp_piece { uint32_t size, ea; } pp_piece;

/* one character's request: everything the evaluator needs but the rig and the clips, which stay where the game has them */
typedef struct pp_req {
    uint32_t rig, rig_size;                 /* the rig in guest memory */
    int32_t now;                            /* the job's clock, 1440 a second */
    float px_per_cm;                        /* how big a centimetre of it is on the screen (0: not known: full detail) */
    float root[16];                         /* its place in the world */
    uint32_t bones, palette, chans;         /* where the results go: 4x4 a joint, 3x4 a joint, a float a channel (0: nobody wants them) */
    uint16_t nl, nn, npin, nback;           /* leaves, nodes, joints something hangs on, pieces handed back */
    uint8_t rigid;                          /* 1: nobody sees it: no pose, only its last one moved with the root (old_root) */
    uint8_t unused[3];
    float old_root[16];
    pp_leaf leaf[PP_MAX_LEAVES];
    pp_node node[PP_MAX_LEAVES];
    uint16_t pin[PP_MAX_PINS];
    pp_piece back[PP_MAX_BACK];
    /* the game's own values for the program's steps, big-endian as it wrote them, in one block: the touch table (u16 a list), the
     * lists, the cursor (u16), the values. Offsets into `data`;
     * data_size counts 16 bytes of zeros behind them. */
    uint8_t* data;
    uint32_t data_size, touch_at, touch, cursor, values;
    uint32_t cursor_size;
    uint32_t back_size;                     /* the bytes the steps may hand back (the pieces of back[] lie one after the other in them) */
} pp_req;

/* guest memory as the evaluator sees it: the game's, or a recording's (tools/pc_pose_test) */
typedef struct pp_io {
    const uint8_t* (*read)(void* me, uint32_t ea, uint32_t n);          /* NULL: not there */
    void (*write)(void* me, uint32_t ea, const uint8_t* p, uint32_t n);  /* n <= 16 KB, ea a multiple of 16 */
    void* me;
} pp_io;

/* what the evaluators count (relaxed adds; pose_system.c prints them) */
typedef struct pp_count {
    uint64_t poses, rigid, joints, joints_all, leaves, leaves_all, direct, blends, steps, shared, asks, bakes, bake_bytes, evicted, stale, declined, rigs, plans;
    uint64_t lod[PP_LODS];
} pp_count;
extern pp_count g_pp_count;

/* 0 = done, else why not (PP_NO_*); nothing is written then */
enum { PP_OK = 0, PP_NO_RIG = 1, PP_NO_MEM = 2, PP_NO_TREE = 3, PP_NO_CLIP = 4, PP_NO_STEP = 5, PP_NO_ADDR = 6 };
typedef struct pp_api {
    int (*eval)(pp_req* q, const pp_io* io);
    int (*bake_one)(const pp_io* io);       /* one clip set of the queue unpacked: 1, nothing waits: 0 */
    void (*quiet)(uint32_t frame, uint64_t budget);    /* main, while no eval or bake runs: throws the old away */
} pp_api;
extern const pp_api pp_api_v2, pp_api_avx, pp_api_v3;   /* SSE4.1; AVX; AVX2 + FMA3 */
extern int g_pp_lod, g_pp_share, g_pp_bake;             /* the switches the evaluator reads */

#ifdef __cplusplus
}
#endif
#endif
