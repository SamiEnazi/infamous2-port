/* pc_gun_parts.h -- what moves on Cole's guns. Each has a trigger and two parts more, A and B: Short Fuse's drum turns and its hammer falls, the M16Hz' plunger
 * slides and its meter shivers, the ColeRay's fan spins and its valve is turned on, the Bolt Action's bolt is worked; and the whole gun can turn round the finger in its guard. No game in it: the pose of the game (pc_gun_model.c), first person (pc_fp.c) and the preview use the same numbers.
 *
 * Each part hangs on a joint of its own: joints of his skeleton that carry no skin (what he carries in his hands and on his back is hung there, as
 * models of their own). Their rows of the palette are written as the hand's row x the part's movement; still, they are the hand's row itself */
#ifndef PC_GUN_PARTS_H
#define PC_GUN_PARTS_H
#include <math.h>
#include <stdint.h>
enum { PC_GUN_PART_GUN, PC_GUN_PART_HOLSTER, PC_GUN_PART_DRUM /* A */, PC_GUN_PART_HAMMER /* B */, PC_GUN_PART_TRIGGER, PC_GUN_PARTS };        /* as the pack names a vertex' part */
/* how a part moves: turns about x, y or z through its pin, or slides along x; RIDES: B goes where A goes, and then its own way */
enum { PC_GUN_TURN_X = 0, PC_GUN_TURN_Y = 1, PC_GUN_TURN_Z = 2, PC_GUN_SLIDE_X = 3, PC_GUN_RIDES = 8 };
/* the joint a part hangs on (the holster: his pelvis) */
static const uint8_t kGunJoint[PC_GUN_PARTS] = { 188, 12, 68, 99, 35 };
/* where they turn, in gun space (x to the muzzle, y left, z up; cm): tools/gun_pack.py writes them into the pack */
typedef struct pc_gun_pins { float drum[3], hammer[3], trigger[3], ring[3]; int how_a, how_b; } pc_gun_pins;
typedef struct pc_gun_move {
    float drum;                                          /* A: degrees, or cm. Short Fuse's drum looks the same every 60 */
    float hammer;                                        /* B: degrees, or cm. Short Fuse's lever: how far it has fallen, 0 .. PC_GUN_FALL */
    float press;                                         /* degrees the trigger is pulled: 0 .. 14 */
    float spin, tilt;                                    /* the gun round the finger (+ = the muzzle goes down), and then about its own up (+ = to the left), degrees */
} pc_gun_move;
#define PC_GUN_FALL 130.0f                            /* the lever from where it leans to where it lies between its contacts */

static inline void pc_gun_mul(const float a[12], const float b[12], float o[12])     /* 3x4 rows; o = a after b, o may be neither */
{
    for (int r = 0; r < 3; r++) for (int c = 0; c < 4; c++)
        o[4 * r + c] = a[4 * r] * b[c] + a[4 * r + 1] * b[4 + c] + a[4 * r + 2] * b[8 + c] + (c == 3 ? a[4 * r + 3] : 0.0f);
}
static inline void pc_gun_turn(int axis, float degrees, const float pin[3], float o[12])     /* about x, y or z through pin */
{
    const float a = degrees * 0.01745329252f, c = cosf(a), s = sinf(a); const int i = (axis + 1) % 3, j = (axis + 2) % 3;
    for (int k = 0; k < 12; k++) o[k] = 0.0f;
    o[4 * axis + axis] = 1.0f; o[4 * i + i] = c; o[4 * i + j] = -s; o[4 * j + i] = s; o[4 * j + j] = c;
    for (int r = 0; r < 3; r++) o[4 * r + 3] = pin[r] - (o[4 * r] * pin[0] + o[4 * r + 1] * pin[1] + o[4 * r + 2] * pin[2]);
}
static inline void pc_gun_part(int how, float by, const float pin[3], float o[12])
{
    if ((how & 7) != PC_GUN_SLIDE_X) { pc_gun_turn(how & 3, by, pin, o); return; }
    for (int k = 0; k < 12; k++) o[k] = k % 5 ? 0.0f : 1.0f;
    o[3] = by;
}
static inline int pc_gun_moves(const pc_gun_move* m) { return m->drum != 0.0f || m->hammer != 0.0f || m->press != 0.0f || m->spin != 0.0f || m->tilt != 0.0f; }
/* the parts' movements in gun space; [PC_GUN_PART_HOLSTER] is not written */
static inline void pc_gun_moved(const pc_gun_pins* p, const pc_gun_move* m, float o[PC_GUN_PARTS][12])
{
    float a[12], b[12];
    pc_gun_turn(2, m->tilt, p->ring, a); pc_gun_turn(1, m->spin, p->ring, b); pc_gun_mul(a, b, o[PC_GUN_PART_GUN]);
    pc_gun_part(p->how_a, m->drum, p->drum, a); pc_gun_mul(o[PC_GUN_PART_GUN], a, o[PC_GUN_PART_DRUM]);
    pc_gun_part(p->how_b, m->hammer, p->hammer, a); pc_gun_mul(o[p->how_b & PC_GUN_RIDES ? PC_GUN_PART_DRUM : PC_GUN_PART_GUN], a, o[PC_GUN_PART_HAMMER]);
    pc_gun_turn(1, m->press, p->trigger, a); pc_gun_mul(o[PC_GUN_PART_GUN], a, o[PC_GUN_PART_TRIGGER]);
}
static inline float pc_gun_ease(float x) { x = x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x; return x * x * (3.0f - 2.0f * x); }
/* The Bolt Action's bolt is a knife switch: its blade is pulled up and back so far, degrees */
#define PC_GUN_BOLT_TURN -64.0f
/* when he works it, seconds after the shot: his hand is on it, it is open, it goes home, he lets go of it */
#define PC_GUN_BOLT_ON 0.42f
#define PC_GUN_BOLT_BACK 0.60f
#define PC_GUN_BOLT_HOME 0.72f
#define PC_GUN_BOLT_OFF 0.90f
static inline float pc_gun_bolt(float age) { return pc_gun_ease((age - PC_GUN_BOLT_ON) / (PC_GUN_BOLT_BACK - PC_GUN_BOLT_ON)) * (1.0f - pc_gun_ease((age - PC_GUN_BOLT_HOME) / (PC_GUN_BOLT_OFF - 0.05f - PC_GUN_BOLT_HOME))); }
/* His hand may turn round an upright handle: as far as it takes some of the bend out of his wrist, which it has when his forearm does not come from behind the gun. d: from his elbow to
 * the handle, gun space. Degrees, + = to the left */
static inline float pc_gun_swivel(const float d[3])
{
    const float l = sqrtf(d[0] * d[0] + d[1] * d[1]), k = l < 12.0f ? l / 12.0f : 1.0f;      /* (an arm along the handle has no side) */
    if (!(l > 1e-3f) || !(l < 1e4f)) return 0.0f;
    const float a = atan2f(d[1], d[0] > 0.0f ? d[0] : 0.0f) * 57.29578f * 0.75f * k;
    return a > 48.0f ? 48.0f : a < -48.0f ? -48.0f : a;
}
/* The other hand on a long gun: X, a motion in gun space that takes his hold of the first handle (the mirror image of it: his right hand) to where he has hold now: the second handle, `fore`, turned round it towards his `elbow` (gun space; pc_gun_swivel).
 * To work the bolt the hand goes to its `knob` (all 0: there is none), over the arc with it round `pin`, and back. 1 = on its way or there */
static inline int pc_gun_other(const float fore[3], const float knob[3], const float pin[3], const float elbow[3], float age, float X[12])
{
    static const float kFist[3] = { 1.5f, 0.0f, -2.0f };                 /* what his fist closes round, there */
    float go = pc_gun_ease((age - PC_GUN_BOLT_ON + 0.18f) / 0.17f) * (1.0f - pc_gun_ease((age - PC_GUN_BOLT_OFF) / 0.20f)), at[3], to[3], lean = 0.0f;
    if (!(age >= 0.0f) || (knob[0] == 0.0f && knob[1] == 0.0f && knob[2] == 0.0f)) go = 0.0f;
    for (int i = 0; i < 3; i++) at[i] = fore[i] + kFist[i];
    if (go > 0.0f) {
        const float open = pc_gun_bolt(age); float m[12];
        pc_gun_turn(1, PC_GUN_BOLT_TURN * open, pin, m);
        for (int i = 0; i < 3; i++) to[i] = m[4 * i] * knob[0] + m[4 * i + 1] * knob[1] + m[4 * i + 2] * knob[2] + m[4 * i + 3];
        to[1] -= 2.2f + 4.0f * 4.5f * go * (1.0f - go);  /* the fingertips have it; and round the gun, not through it */
        for (int i = 0; i < 3; i++) at[i] += (to[i] - at[i]) * go;
        lean = go * (42.0f - 34.0f * open);              /* the thumb's side along the lever, half of it while that lies forward */
    }
    float a[12], b[12]; pc_gun_turn(1, lean, kFist, a); const float d[3] = { at[0] - elbow[0], at[1] - elbow[1], at[2] - elbow[2] }; pc_gun_turn(2, pc_gun_swivel(d), kFist, b); pc_gun_mul(a, b, X);
    for (int i = 0; i < 3; i++) X[4 * i + 3] += at[i] - kFist[i];
    return go > 0.0f;
}
/* What goes on by itself: the ColeRay's fan turns as long as it is out, once in six seconds (time: seconds, any beginning) */
static inline void pc_gun_idle(int gun, double time, pc_gun_move* m) { if (gun == 3 && time >= 0.0) m->drum += (float)(fmod(time, 6.0) * 60.0); }
/* A shot, `age` seconds ago, the `count`th of this gun (PC_GUN_* of pc_guns.h, as a number: 1 Short Fuse, 2 M16Hz, 3 ColeRay, 4 Bolt Action). Only of the two:
 * nothing is added up, every frame rate is alike. Short Fuse: the hammer has just fallen, the drum goes on to the next fuse while it is drawn back again */
static inline void pc_gun_shot(int gun, uint32_t count, float age, pc_gun_move* m)
{
    if (!count || !(age >= 0.0f)) return;
    if (gun != 1) m->press = 13.0f * (1.0f - pc_gun_ease((age - 0.06f) / 0.10f));
    if (gun == 2) {                                      /* the plunger flies back and comes home within a burst's 0.07 s; the reeds of the meter shiver */
        m->drum = -3.0f * (age < 0.012f ? age / 0.012f : 1.0f - pc_gun_ease((age - 0.012f) / 0.052f));
        m->hammer = 2.5f * expf(-7.0f * age) * cosf(100.0f * age);
        return;
    }
    if (gun == 3) {                                      /* the fan is thrown round four times and runs out before the next shot (0.9 s); the valve wheel goes on by one spoke */
        const float left = age < 0.86f ? 1.0f - age / 0.86f : 0.0f;
        m->drum += 1440.0f * (1.0f - left * left * left);
        m->hammer = 120.0f * ((float)((count - 1u) % 3u) + pc_gun_ease((age - 0.10f) / 0.40f));
        return;
    }
    if (gun == 4) { m->hammer = PC_GUN_BOLT_TURN * pc_gun_bolt(age); return; }
    const float on = (age - 0.045f) / 0.105f, go = pc_gun_ease(on), over = on > 1.0f ? sinf(fminf((on - 1.0f) * 2.2f, 3.14159265f)) * 2.5f * expf(-(on - 1.0f) * 2.0f) : 0.0f;
    m->drum += 60.0f * ((float)((count - 1u) % 6u) + go) + over;
    m->hammer = PC_GUN_FALL * (1.0f - pc_gun_ease((age - 0.05f) / 0.11f));
    m->press = 13.0f * (1.0f - pc_gun_ease((age - 0.06f) / 0.10f));
}
#endif
