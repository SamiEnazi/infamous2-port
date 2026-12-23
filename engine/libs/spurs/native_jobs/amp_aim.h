/* amp_aim.h -- Cole's Amp aim, a pose of our own over the game's animation (engine/docs/AMP_AIM.md).
 * amp_aim.c: when it is on, how far it is blended in, the pose's numbers (defaults, or PS3_AMP_AIM_POSE's file).
 * job218_aim.h: the pose itself, inside the skeletal animation job (job218.c). */
#ifndef AMP_AIM_H
#define AMP_AIM_H
#include <stddef.h>
#include <stdint.h>

/* "Cole with pistol" (job218_aim_hand.h), per rig: the right hand's fingers as the game's own fist has them, and the gun's
 * place against the hand joint (tools/gun_fist.py writes these lines from a frame of the game's job) */
#define AMP_FIST_MAX 20
#define AMP_RIGS 3
typedef struct {
    uint32_t hash;                  /* FNV-1a of the rig's s16 parent table (Cole 03727786); 0: unused */
    int32_t nf;                     /* finger joints */
    int32_t fj[AMP_FIST_MAX];       /* their numbers */
    float fq[AMP_FIST_MAX][4];      /* their local turns (x y z w) */
    int32_t hand;                   /* the joint the gun is held by (-1: none) */
    float gt[3], gq[4];             /* the gun model's place and turn against it (cm; x y z w) */
    int32_t sheath, carried;        /* the joints the Amp's model hangs on: the back socket, the carried joint */
} amp_rig;

/* Angles in degrees, places in the game's units (cm) in Cole's own axes: x forward, y left, z up. */
typedef struct {
    float blend_in, blend_out;      /* seconds from nothing to the whole pose and back */
    float aim_yaw, aim_pitch;       /* where the Amp points, from Cole's facing: + = to his left / up */
    float chest_follow;             /* 0 .. 1: how much of the chest's turn is ours (the rest stays the game's) */
    float chest_yaw, chest_pitch, chest_roll;   /* the chest against the aim (- yaw: his right shoulder back) */
    float spine_share[3];           /* how the chest's turn is shared out down the spine (lower, middle, chest) */
    float head_follow;              /* 0 .. 1 */
    float head_yaw, head_pitch;     /* the head against the aim */
    float hand_fwd, hand_side, hand_up;   /* the right hand's grip from the chest joint, along the aim / to his left / up */
    float hand_thumb[3], hand_bone[3];    /* the right hand: where its thumb and its wrist-to-knuckles line point (forward, left, up) */
    float amp_fwd[3], amp_up[3];    /* the Amp's own axes (the carried joint's frame) that point along the aim / up */
    float amp_roll;                 /* the Amp turned about the aim */
    float amp_shift;                /* the Amp slid through the right fist towards its tip */
    float left_hand;                /* 0 .. 1: the left hand on the Amp */
    float left_grip;                /* the left hand this far from the right one, along the Amp towards its tip */
    float left_off[3];              /* and moved by this (forward, left, up against the Amp): a support hand under the fist */
    float left_thumb[3], left_bone[3];    /* the left hand as hand_thumb / hand_bone, against the Amp (forward = its tip) */
    float hand_curl, left_curl;     /* the fingers closed by so many degrees a joint (0: as the game has them) */
    float index_curl, thumb_curl;   /* the right index finger and thumb on their own (-1: as hand_curl; the thumb half of it) */
    float hand_hold[3];             /* where the held thing's axis runs in the right hand (its prop joint's frame: x wrist to
                                     * knuckles, y the palm's side, z along the knuckles to the thumb's side; 0 0 0: the game's) */
    float curl_share[3];            /* how a finger's curl goes to its three joints, knuckle first */
    float reach;                    /* a hand goes no further than this share of the arm's length (nothing stretches) */
    /* a gun in the Amp's model (a weapon mod, engine/docs/AMP_AIM.md): it shows in the hand while aiming and in a holster
     * otherwise, never in the game's own Amp swings */
    float gun;                      /* 1: the Amp's model holds a gun (PS3_AMP_AIM_GUN=1 / 0 overrides) */
    float holster_joint;            /* the joint the holster rides on (12: the pelvis) */
    float holster_pos[3];           /* the grip's place in the holster, in Cole's rest pose (cm, x forward, y left, z up) */
    float holster_fwd[3], holster_up[3];  /* where the muzzle and the gun's top point in the holster, rest pose */
    /* alive, not frozen (job218_aim_live.h) */
    float motion_keep;              /* 0 .. 1: how much of the clip's own chest motion (bob, twist, breathing) stays on the aim */
    float motion_smooth;            /* seconds: motion slower than this is the aim's, faster is the clip's and kept */
    float motion_max;               /* degrees: the most of it kept */
    float sway_hz, sway_damp;       /* the gun's lag behind a turn or a step: spring speed (Hz) and damping (1: no overshoot) */
    float sway_max, sway_turn_max;  /* the most it lags: cm, degrees */
    float walk_speed, run_speed;    /* ground speed (game units a second) where the running stance starts and is whole */
    float run_pitch, run_drop;      /* while running: the gun this many degrees lower (negative = down), the fist so many cm lower */
    float run_arm, run_chest;       /* while running: the share of the aim pose the arms and the chest keep (the rest: the clip's) */
    float recoil_back, recoil_up;   /* a shot kicks the fist back and up by so many cm (the lag's springs bring it back) */
    float recoil_deg;               /* ... and the gun's muzzle up by so many degrees */
    /* "Cole with pistol" (job218_aim_hand.h): the gun always in his right hand, the game's own animation moving it */
    float gun_hand;                 /* 1: on (with gun = 1); no aim pose of ours then */
    amp_rig rig[AMP_RIGS];          /* the fist and the gun's place, per rig (`rig =`, `fist =`, `gun_joint =`, `gun_at =`,
                                     * `gun_q =`, `sockets =` lines) */
    /* clip mode (job218_aim_clip.h): an upright aim with the elbows down, the gunmen's arm motion laid on it
     * (PS3_AMP_AIM_CLIPS=<pack> of tools/gun_clip_pack.py) */
    float clips;                    /* 1: on (needs the pack) */
    float clip_set;                 /* 0 pistol, 1 rifle, 2 pistol_b (names work in a pose file) */
    float clip_slot;                /* -1: by speed (aim, walk-aim, low-ready run); 0 .. 4 one slot only (tests) */
    float clip_spine;               /* 0 .. 1: the share of the aim's pitch the chest takes (the arms the rest) ... */
    float clip_spine_max;           /* ... at most so many degrees */
    float clip_rate;                /* the clips' speed (1: 30 frames a second) */
    float clip_motion;              /* 0 .. 2: how much of the clips' motion (chest, right hand) is laid on the aim */
    float elbow_pole[3];            /* clip mode: where the right elbow points (forward, left, up of the aim) */
    float left_elbow_pole[3];       /* ... and the left one */
} amp_pose;

/* the clip pack, read once and checked whole (version, size, checksum, offsets inside, every number finite) */
#define AMP_CLIP_SLOTS 5            /* aim, walk-aim, low-ready run, low-ready walk, low-ready stand */
#define AMP_CLIP_TRACK 12           /* floats a frame, as turns from the clip's average: the chest against 1F0 (q), the right
                                     * hand against the chest (q, in its own frame; t x y z 0, in the chest's) */
#define AMP_CLIP_MAX 16
#define AMP_CLIP_SETS 8
typedef struct { const float* track; uint32_t last; } amp_clip;     /* frames 0 .. last */
typedef struct {
    uint32_t nclips, nsets;
    amp_clip clip[AMP_CLIP_MAX];
    char set_name[AMP_CLIP_SETS][12];
    int32_t slot[AMP_CLIP_SETS][AMP_CLIP_SLOTS];   /* clip numbers, -1: none */
} amp_clips;
const amp_clips* amp_aim_clips(void);       /* NULL: no pack (or a bad one: the log says why, once) */

int amp_aim_maybe(void);                    /* held, forced or still blending out: cheap, every job may ask */
float amp_aim_weight(int32_t now);          /* Cole's job at job time `now` (1440 a second): the blend 0 .. 1, moved on */
const amp_pose* amp_aim_pose(void);         /* the pose's numbers, all finite and in range */
const char* amp_aim_preset(void);           /* the preset they started from (PS3_AMP_AIM_PRESET, `preset =` of the file) */
int amp_aim_nancheck(void);                 /* PS3_AMP_AIM_NANCHECK=1 */
int amp_aim_gun(void);                      /* the Amp's model is a gun (the pose's `gun`, PS3_AMP_AIM_GUN) */
int amp_aim_find(void);                     /* PS3_AMP_AIM_FIND=1: which of Cole's joints small rigs (the Amp) follow, in the log */
int amp_aim_dump_on(void);                  /* PS3_AMP_AIM_DUMP=<file>: every big rig's pose after its program, appended */
void amp_aim_dump_write(const void* p, size_t n);
/* the pose file a game mod brings (mod.json "amp_aim_pose", runtime/ppu/ppu_fs_mods.h; PS3_AMP_AIM_POSE wins) */
void amp_aim_set_pose_file(const char* path);
void amp_aim_count(int on, int bad);        /* a Cole job checked (nancheck): the layer on, a non-finite value seen */
/* the game's own aim, for a gun (cheats.cpp hooks the aim camera and a power's "it fired") */
void amp_aim_game_aim(float pitch_rad);     /* the aim camera's pitch this frame (rad, + = up) */
void amp_aim_game_fired(int power);         /* Cole fired a power */
int amp_aim_game_aiming(float* pitch_deg);  /* a gun, and the game aims now (its pitch in degrees, + = up) */
int32_t amp_aim_shots(void);                /* shots fired while aiming with a gun, so far (the recoil: a change) */
#endif
