/* pc_light_shadow.h -- every knob of the light pass and the sun shadows in one table (pc/gpu, track R2b).
 *
 * The presets (track R2a) set them with pc_ls_preset(level), a menu row or a script with ps3_setting_apply(<the
 * variable>, value): each knob has an environment variable, and each one takes effect at the next light pass / the next
 * shadow refresh, no restart. A variable that is set when the game starts, or later through ps3_setting_apply, is the
 * player's own choice: pc_ls_preset leaves it alone.
 *
 * Reading is one array load (pc_ls(id)), from any thread.
 */
#ifndef PC_LIGHT_SHADOW_H
#define PC_LIGHT_SHADOW_H
#ifdef __cplusplus
extern "C" {
#endif

enum pc_ls_id {
    /* lights (vk_light_cluster.inc) */
    PC_LS_CLUSTER,          /* 1 = lists per cluster, lit tiles only; 0 = the old light pass whole */
    PC_LS_LIGHT_CUT,        /* a light ends where its share falls below this many steps of the 8-bit light buffer */
    PC_LS_LIGHT_MIN_PX,     /* a light whose reach is smaller than this many pixels on screen has faded out (0 = never) */
    /* sun shadows (libs/game/pc_shadow.c, rsx_shadow_cache.inc). The near map is drawn every frame at every level. The
     * middle and the far one keep what stands still. What moves is drawn onto it: in the middle map every frame, in the far
     * one every PS3_PC_SHADOW_CACHE frames (3, inf2_shadowcache.c's rule), whatever these say. */
    PC_LS_SHADOW,           /* 1 = the refresh schedule below; 0 = the old path (inf2_shadowcache.c) whole */
    PC_LS_SH_PER_FRAME,     /* at most this many of the kept maps redrawn in one frame (the view leaving one goes first) */
    PC_LS_SH_MID_DRIFT,     /* middle map: texels the view may reach past its edge before it is redrawn at once */
    PC_LS_SH_FAR_DRIFT,     /* far map: the same */
    PC_LS_SH_MID_AGE,       /* middle map: what stands still is redrawn after at most this many frames; 1 = the whole map every
                             * frame, nothing kept (the strongest PCs) */
    PC_LS_SH_FAR_AGE,       /* far map: the same; 1 = the whole map whenever it is drawn */
    PC_LS_SH_CASTER_TEXELS, /* a caster smaller than this many texels of the map it goes into is left out (0 = none) */
    /* the CPU side (libs/game/pc_light_kicks.c) */
    PC_LS_JOBS,             /* 1 = light jobs that would do nothing are not started; 0 = all, as the PS3 did */
    PC_LS_COUNT
};
enum { PC_LS_LOW, PC_LS_MEDIUM, PC_LS_HIGH, PC_LS_ULTRA, PC_LS_LEVELS };

struct pc_ls_knob {
    const char* env;                    /* the variable */
    const char* what;                   /* one line for a menu */
    float def, lo, hi;                  /* the default and the bounds a value is clamped to */
    float level[PC_LS_LEVELS];          /* what each preset sets */
};
/* The resolution of the maps themselves is PS3RECOMP_SHADOW_RES (rsx_shadow_res.inc: 1 = 1024, 2 = 2048, 4 = 4096),
 * the filter PS3RECOMP_SOFT_SHADOWS: both exist already and are live. Suggested per level: */
extern const char* const pc_ls_shadow_res_level[PC_LS_LEVELS];      /* "1", "2", "2", "4" */

const struct pc_ls_knob* pc_ls_knob_get(int id);        /* NULL = no such id */
void  pc_ls_init(void);                                 /* reads the environment; called by the first pc_ls too */
float pc_ls_slow(int id);
extern volatile int   g_pc_ls_ready;
extern volatile float g_pc_ls[PC_LS_COUNT];
static inline float pc_ls(int id) { return g_pc_ls_ready ? g_pc_ls[id] : pc_ls_slow(id); }
static inline int   pc_lsi(int id) { return (int)(pc_ls(id) + 0.5f); }
int   pc_ls_set(int id, float value);                   /* clamped; 1 = taken, 0 = not a number or no such id */
void  pc_ls_preset(int level);                          /* PC_LS_LOW .. PC_LS_ULTRA; the player's own values stay */
unsigned pc_ls_generation(void);                        /* changes with every change of a value */

#ifdef __cplusplus
}
#endif
#endif
