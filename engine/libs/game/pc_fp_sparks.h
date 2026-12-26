/* pc_fp_sparks.h -- first person: the current on Cole's hands while he plays with it (pc_fp_show.h says what there is to see, pc_guns_fx.c draws
 * it with the same pen as the guns' lightning). Every place is against the eye his pose was made for: right, up, ahead (cm). The picture's own eye may
 * shake: the drawing puts them where the pose has them in the world (scene_true). */
#ifndef PC_FP_SPARKS_H
#define PC_FP_SPARKS_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct pc_fp_hand_at { float tip[5][3], mid[5][3], knuckle[5][3], palm[3], way[3], wrist[3], elbow[3]; } pc_fp_hand_at;      /* the fingers: thumb first; way = where the palm looks */
enum { PC_FP_SNAP = 1, PC_FP_CATCH, PC_FP_OPEN, PC_FP_SHAKE, PC_FP_CLAP };         /* what happens at once */
typedef struct pc_fp_event { int kind; float age, power, at[3], way[3]; uint32_t seed; } pc_fp_event;
enum { PC_FP_EVENTS = 6, PC_FP_TRAIL = 9 };
typedef struct pc_fp_sparks {
    uint32_t row;                                        /* the pose it belongs to (g_pc_fp_drawn) */
    double time;                                         /* s, any clock that goes on evenly */
    float power[2], vein[2];                             /* how much runs over the left, the right hand, and under its skin: 0 .. 1 */
    float radius, ball, wild, centre[3];                 /* the ball: cm, how bright, how hard it is to hold, where */
    float bead, trail[PC_FP_TRAIL][3];                   /* the single spark: how bright; where it is, and where it was, 1/60 s apart */
    int events; pc_fp_event ev[PC_FP_EVENTS];
    pc_fp_hand_at hand[2];
    float amp, prong[2][3][3];                           /* what runs between the Amp's two prongs: 0 .. 1; each of them: its foot, its middle, its tip */
    int gun /* which: PC_GUN_* */; float muzzle[3], way[3], drum[3], turned;   /* the gun in his hand: its muzzle and where that looks, the middle of its drum, degrees the drum has turned */
    float over[3];                                       /* what is up for the gun */
    float fork;                                          /* what jumps between the two prongs of its muzzle: 0 .. 1 */
    float feed;                                          /* what runs from his right first finger into the drum: 0 .. 1 */
    float eye[3], ax[3][3];                              /* the eye those places are against, and its right, up, ahead, in the world */
    float close;                                         /* all of it is drawn that much nearer to the eye, and as much smaller (pc_fp.c: nearer) */
} pc_fp_sparks;
void pc_fp_sparks_set(const pc_fp_sparks* s);            /* once a frame of the game; nothing in it: nothing to see */
int pc_fp_sparks_get(pc_fp_sparks* s, uint32_t row);     /* any thread; the pose of that row's, else the newest; 0 = nothing to draw */
#ifdef __cplusplus
}
#endif
#endif
