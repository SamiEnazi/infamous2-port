/* pc_gun_parts.h -- what moves on Short Fuse: the drum turns, the hammer falls, the trigger is pulled; and the whole gun can turn round the finger in its
 * guard. No game in it: the pose of the game (pc_gun_model.c), first person (pc_fp.c) and the preview use the same numbers.
 *
 * Each part hangs on a joint of its own: joints of his skeleton that carry no skin (what he carries in his hands and on his back is hung there, as
 * models of their own). Their rows of the palette are written as the hand's row x the part's movement; still, they are the hand's row itself */
#ifndef PC_GUN_PARTS_H
#define PC_GUN_PARTS_H
#include <math.h>
#include <stdint.h>
enum { PC_GUN_PART_GUN, PC_GUN_PART_HOLSTER, PC_GUN_PART_DRUM, PC_GUN_PART_HAMMER, PC_GUN_PART_TRIGGER, PC_GUN_PARTS };        /* as the pack names a vertex' part */
/* the joint a part hangs on (the holster: his pelvis) */
static const uint8_t kGunJoint[PC_GUN_PARTS] = { 188, 12, 68, 99, 35 };
/* where they turn, in gun space (x to the muzzle, y left, z up; cm): tools/gun_pack.py writes them into the pack */
typedef struct pc_gun_pins { float drum[3], hammer[3], trigger[3], ring[3]; } pc_gun_pins;
typedef struct pc_gun_move {
    float drum;                                          /* degrees; every 60 it looks the same */
    float hammer;                                        /* degrees the lever has fallen: 0 .. PC_GUN_FALL */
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
static inline int pc_gun_moves(const pc_gun_move* m) { return m->drum != 0.0f || m->hammer != 0.0f || m->press != 0.0f || m->spin != 0.0f || m->tilt != 0.0f; }
/* the parts' movements in gun space; [PC_GUN_PART_HOLSTER] is not written */
static inline void pc_gun_moved(const pc_gun_pins* p, const pc_gun_move* m, float o[PC_GUN_PARTS][12])
{
    float a[12], b[12];
    pc_gun_turn(2, m->tilt, p->ring, a); pc_gun_turn(1, m->spin, p->ring, b); pc_gun_mul(a, b, o[PC_GUN_PART_GUN]);
    pc_gun_turn(0, m->drum, p->drum, a); pc_gun_mul(o[PC_GUN_PART_GUN], a, o[PC_GUN_PART_DRUM]);
    pc_gun_turn(1, m->hammer, p->hammer, a); pc_gun_mul(o[PC_GUN_PART_GUN], a, o[PC_GUN_PART_HAMMER]);
    pc_gun_turn(1, m->press, p->trigger, a); pc_gun_mul(o[PC_GUN_PART_GUN], a, o[PC_GUN_PART_TRIGGER]);
}
/* a shot, `age` seconds ago, the `count`th: the hammer has just fallen, the drum goes on to the next fuse while it is drawn back again */
static inline float pc_gun_ease(float x) { x = x < 0.0f ? 0.0f : x > 1.0f ? 1.0f : x; return x * x * (3.0f - 2.0f * x); }
static inline void pc_gun_shot(uint32_t count, float age, pc_gun_move* m)
{
    if (!count || !(age >= 0.0f)) return;
    const float on = (age - 0.045f) / 0.105f, go = pc_gun_ease(on), over = on > 1.0f ? sinf(fminf((on - 1.0f) * 2.2f, 3.14159265f)) * 2.5f * expf(-(on - 1.0f) * 2.0f) : 0.0f;
    m->drum += 60.0f * ((float)((count - 1u) % 6u) + go) + over;
    m->hammer = PC_GUN_FALL * (1.0f - pc_gun_ease((age - 0.05f) / 0.11f));
    m->press = 13.0f * (1.0f - pc_gun_ease((age - 0.06f) / 0.10f));
}
#endif
