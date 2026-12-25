/* pc_guns.h -- Cole's guns: the state everybody else reads (the pose, the gun's model, the effects, the sounds, the pages).
 * Plain C, host memory only, no game knowledge in here. The shooting itself: pc_guns.c / pc_guns_core.h.
 *
 * Who writes what:
 *   the main thread, once a frame in Cole's own update (before his animation job is kicked): pc_guns_state
 *   the pose (job 218's native, any thread), once a frame: pc_guns_set_muzzle
 * Anybody, any thread: pc_guns_read / pc_guns_shots_read copy a whole frame's values (never half of one, no lock held for long).
 *
 * Units: the game's own. Places in the world in cm, z up. Angles in degrees, + = to his left / up (as amp_aim.h). Times in seconds of
 * the game's world clock: they stand still in a pause and never count frames.
 *
 * PS3_PC_GUNS=1 turns it on (off by default: new). Off, or weapon 0: `weapon` and `out` are 0 and nothing else is worth reading. */
#ifndef PC_GUNS_H
#define PC_GUNS_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { PC_GUN_AMP, PC_GUN_SHORT_FUSE, PC_GUN_M16HZ, PC_GUN_COLERAY, PC_GUN_BOLTACTION, PC_GUN_COUNT };
enum { PC_BULLET_ZAP, PC_BULLET_PINBALL, PC_BULLET_TRIPWIRE, PC_BULLET_COUNT };

/* why the chosen gun is not in his hand now (`away`); 0 = it is, or none is chosen */
enum { PC_AWAY_NO, PC_AWAY_MELEE, PC_AWAY_CLIMB, PC_AWAY_CUTSCENE, PC_AWAY_DEAD, PC_AWAY_MENU, PC_AWAY_BUSY /* carried off, stunned, another power */ };

typedef struct {
    uint32_t frame;                 /* goes up by one every time this is published; the muzzle's frame number is this one */
    float dt;                       /* seconds since the last one (0 in a pause) */
    double time;                    /* seconds of play */

    int32_t weapon;                 /* PC_GUN_*: what he has chosen (0: the game exactly as it is) */
    int32_t bullet;                 /* PC_BULLET_* */
    int32_t out;                    /* 1: the gun belongs in his hand now. It is 0 at once when it must go: blend it yourself */
    int32_t away;                   /* PC_AWAY_*: why not */
    float out_time;                 /* seconds since `out` last changed */

    int32_t aiming;                 /* 1: he aims (the aim button), so the gun points at the reticle */
    float aim_time;                 /* seconds since `aiming` last changed */
    float aim_yaw, aim_pitch;       /* from Cole's facing to the reticle point, as seen from his shoulders. Valid while `out` (not
                                     * only while aiming). -180..180, -89..89, never NaN */
    float reticle[3];               /* the point in the world under the reticle: every shot goes there */
    int32_t reticle_hit;            /* 1: something is there; 0: open sky, a far point on the ray */

    int32_t grinding;               /* rides a rail or a power line */
    int32_t in_air;
    float speed;                    /* cm/s over the ground */
    float cole[3], cole_yaw;        /* where he stands, and his facing (degrees about z) */

    uint32_t shot_count;            /* goes up by one per shot. A shot = this changed; never a flag of one frame */
    float shot_age;                 /* seconds since the last shot (1e9: none yet) */
    float shot_strength;            /* 0..1 of the last shot (a charged one later): the kick's size */
    uint32_t dry_count;             /* pulls of the trigger with no energy: the weak click-spark */
    float charge;                   /* 0..1, for guns that charge */
    float refire;                   /* 0..1: how far the gun is on its way to be ready again; 1 = ready */
    float energy;                   /* 0..1: his meter */
    float cam_eye[3], cam_right[3], cam_up[3], cam_ahead[3], cam_tan[2];   /* the game's camera in this frame; the tangents of half the view. 0 = not known */
    int32_t balancing;              /* he stands or walks on a wire or a rail (grinding is 0 then): his hands are free, the gun stays out */
    float shot_body;                /* degrees his shoulders and head go with a kick of strength 1: the weapon's kick_body, always there */
    float kick_series, kick_back;   /* a shot right after another: the share of the kick it has, the seconds until it is over (always there) */
} pc_guns_state;

/* 1 = a frame has been published (else *out is all zero). When Cole's update no longer comes (a film) or his world is gone: weapon 0, not
 * out, and no shots; in a pause it stays as it was */
int pc_guns_read(pc_guns_state* out);
int pc_guns_on(void);               /* the switch */

/* The muzzle in the world, from the pose: `frame` = the pc_guns_state.frame the pose was made from. Not a number, a zero direction or
 * more than 3 m from Cole = ignored. A muzzle a few frames old still counts: it moves with Cole. None = Cole's hand is used. */
void pc_guns_set_muzzle(const float pos[3], const float dir[3], uint32_t frame);
void pc_guns_lead_muzzle(const float pos[3], const float dir[3], uint32_t frame);     /* first person: his hand is led there. For the next frames only this counts */

/* ---- what flies, for the effects and the sounds ---------------------------------------------------------------------------------- */
enum { PC_SHOT_NONE,
       PC_SHOT_TRACER,              /* a bullet's way, whole: a (start) -> b (where it hit). Pinball: one for every leg, `n` = which */
       PC_SHOT_MINE,                /* a Tripwire bullet stuck at a; dir = the surface's normal */
       PC_SHOT_FENCE,               /* a live fence a -- b */
       PC_SHOT_HIT,                 /* something was hit at a; dir = the surface's normal (or back along the shot) */
       PC_SHOT_ZAPPED,              /* a fence shocked somebody at a */
       PC_SHOT_FLASH };             /* the shot leaves the muzzle at a towards dir */
enum { PC_HIT_WORLD = 1, PC_HIT_ENEMY = 2, PC_HIT_DEFEATED = 4, PC_HIT_HEAD = 8 };      /* `what` of HIT / ZAPPED, and of a TRACER's end */

typedef struct {
    uint32_t id;                    /* its own for as long as it lives; never reused in a session */
    int16_t kind, bullet;           /* PC_SHOT_*, PC_BULLET_* */
    int16_t weapon, what;           /* PC_GUN_*, PC_HIT_* bits */
    int32_t n;                      /* the bounce (0 = from the gun) */
    float age, life;                /* seconds; it leaves the list when age reaches life */
    float a[3], b[3], dir[3];
    float start, speed;             /* a tracer's front leaves a at age `start` and moves at `speed` cm/s (Zap and Tripwire hit at once whatever
                                     * is seen; a Pinball's HIT comes when the ball gets there) */
    uint32_t object;                /* who was hit (a game address, only to tell one from another); 0 = none */
} pc_shot;

#define PC_SHOTS_MAX 192
/* copies at most `max` live ones, oldest first; returns how many. *frame (may be 0) = the pc_guns_state.frame they belong to */
int pc_guns_shots_read(pc_shot* out, int max, uint32_t* frame);

/* ---- choosing (the page, the temporary keys): any thread; taken over in the next frame ------------------------------------------- */
int  pc_guns_awake(void);                                /* a gun was picked since the program started: until then Cole's pose, his pad and the picture are the game's own */
void pc_guns_choose(int weapon, int bullet);            /* -1 = leave as it is */

#ifdef __cplusplus
}
#endif
#endif
