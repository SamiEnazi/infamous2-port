/* pc_guns_game.c -- Cole's guns in the game: his state, the ray under the reticle, who is an enemy, damage. Title knowledge for the
 * v1.04 EBOOT (docs/GAME_MAP.md; the arguments of the two calls below were read off the game's own callers).
 *
 * On the game's thread, right after Cole's own update (0x1578F8), so his state is this frame's and his animation job is not kicked
 * yet. The guest's stack below r1 is free there. A game function is called in place, with the running context, and the registers are
 * put back: never with a copy of the context.
 *
 *   ray     0x29BD64(r3 = 0xAA16C0 the physics, v2 from, v3 to, r8 0, r9 -> filter {[0x9A4468], a shape that is left out}, r10 -> the
 *           point; stack +0x70 -> the normal, +0x78 -> the shape hit, +0x80 -> its part) -> r3 bool. Shape +8 -> +0x24 = the object.
 *           As 0x176904 does for the reticle's target. An object's shape is its +0x138.
 *   camera  0x2A6638(r3 Cole) -> the view; 0x4817EC(r3 view, f1 cm) -> v2 = the point so far under the reticle; view +0x290 = where
 *           the game starts its own reticle ray (past Cole)
 *   damage  0xD08A4(r3 = 0xB018C0 the damage list, r4 1 = now, r5 -> a hit). The hit (0x78 bytes, as 0xCFA5C clears it): +0 from, +0x10
 *           at, +0x20 normal, +0x30 the push, +0x40 attack number, +0x44 who did it, +0x4C whom, +0x58 type bits, +0x5C health points,
 *           +0x60 flags (4: the player's), +0x68 power, +0x6C its number. As the game's own shots do it (0x78E74). For a thing also +0x50 =
 *           the shape that was hit (a contact has it: 0x78E74, 0x29AE50): whether a hit counts is then asked of that shape (0x291EFC), not
 *           of the whole object (0xD0498). One that counts goes to the thing and as event 11 to whoever waits for it
 *
 * A hit that is Cole's (source = Cole) gives him karma, XP and the game's reactions as his own bolts do. */
#include "../../runtime/ppu/ppu_context.h"
#include "pc_guns_core.h"
#include "pc_guns_game.h"
#include "pc_gun_model.h"
#include "pc_fp.h"
#include "inf2_worldclock.h"
#include "../../include/ps3emu/ppu_hooks.h"
#include "../../include/ps3emu/ps3_module.h"
#include "../../include/ps3emu/ps3_title_view.h"

extern uint8_t* vm_base;
extern unsigned char g_ppu_st_pmap[1u << 20];
void ppu_store_pm_recheck(uint32_t ea, uint32_t n);
void ppu_lean_st32(uint32_t ea, uint32_t v);
unsigned long long ps3_ms_now(void);

enum { PHYSICS = 0x00AA16C0, FILTER_AT = 0x009A4468, DAMAGE_LIST = 0x00B018C0, CLOCK = 0x00A2C500, CLASS_LISTS = 0x00A94E80 + 0xA06C, NEXT = 0x38, TOC_ = 0x009DB730 };
enum { FN_RAY = 0x0029BD64, FN_VIEW = 0x002A6638, FN_VIEW_POINT = 0x004817EC, FN_HIT = 0x000D08A4, FN_SKILL = 0x0030EFF0, FN_GRINDING = 0x00157288 };
enum { VT_COLE = 0x0093E1E0, CLS_NPC = 9, CLS_BEAST = 10, CLS_COLE = 11 };
enum { O_PARENT = 0x1C, O_OFF = 0x58, O_ATTACHED = 0x64, O_WORLD = 0xB0, O_PLACE = 0xE0, O_SHAPE = 0x138, C_GROUND = 0x3C0, C_SKILLS = 0x378, C_HP_MAX = 0x7EC, C_HP = 0x7F0,
       N_FACTION = 0x12AC, N_KIND = 0x12B0, N_TRAITS = 0x12C0, N_DEFEAT = 0x1FDC, COLE_SPEED = 0x1570, COLE_ENERGY = 0x1F68, COLE_ENERGY_MAX = 0x1F70 };
#define IMAGE_END 0x00BA4000u

typedef uint32_t __attribute__((aligned(1), may_alias)) u32u;
/* is there memory? Any mark but 0 (spu_coherency.c): 1 plain, +2 a lock was once taken on the page (it stays marked for good), 4 watched. Only
 * a store has to ask for exactly 1. (2026-12-23: this asked for 1 too, so whatever came to lie on a page with a lock was not there for the
 * guns: Cole's gun skill -- no gun for minutes --, a person, a thing. More of them the longer the game runs) */
static inline int page(uint32_t ea) { return ea < IMAGE_END || __atomic_load_n(&g_ppu_st_pmap[ea >> 12], __ATOMIC_RELAXED) != 0u; }
static inline int ok(uint32_t ea, uint32_t len) { return ea >= 0x10000u && ea < 0xF0000000u && page(ea) && page(ea + len - 1u); }
static inline uint32_t R32(uint32_t ea) { return ok(ea, 4) ? __builtin_bswap32(*(volatile const u32u*)(vm_base + ea)) : 0u; }
static inline float RF(uint32_t ea) { const uint32_t u = R32(ea); float f; memcpy(&f, &u, 4); return f; }
static inline void W32(uint32_t ea, uint32_t v)         /* the lift's own store (inf2_dlogic.c) */
{
    if (__atomic_load_n(&g_ppu_st_pmap[ea >> 12], __ATOMIC_RELAXED) == 1u) {
        *(volatile u32u*)(vm_base + ea) = __builtin_bswap32(v);
        __atomic_signal_fence(__ATOMIC_SEQ_CST);
        if (__atomic_load_n(&g_ppu_st_pmap[ea >> 12], __ATOMIC_RELAXED) != 1u) ppu_store_pm_recheck(ea, 4);
        return;
    }
    ppu_lean_st32(ea, v);
}
static inline void WF(uint32_t ea, float f) { uint32_t u; if (!isfinite(f)) f = 0.0f; memcpy(&u, &f, 4); W32(ea, u); }
static int place_of(uint32_t ea, float v[3]) { for (uint32_t k = 0; k < 3; k++) v[k] = RF(ea + 4u * k); return pcg_fine(v); }
static void W3(uint32_t ea, const float v[3]) { for (uint32_t k = 0; k < 3; k++) WF(ea + 4u * k, v[k]); W32(ea + 12u, 0); }
static void to_reg(ppu_context* c, int r, const float v[3])
{
    uint32_t w[4] = { 0, 0, 0, 0 };
    memcpy(w, v, 12);
    for (int k = 0; k < 3; k++) w[k] = __builtin_bswap32(w[k]);
    memcpy(&c->vr[r], w, 16);
}
static void from_reg(const ppu_context* c, int r, float v[3]) { uint32_t w[4]; memcpy(w, &c->vr[r], 16); for (int k = 0; k < 3; k++) w[k] = __builtin_bswap32(w[k]); memcpy(v, w, 12); }

/* ---- calls ------------------------------------------------------------------------------------------------------------------------ */
static ppu_hook_body fn(uint32_t at)
{
    static struct { uint32_t at; ppu_hook_body f; } kept[16];
    int i = 0;
    for (; i < 16 && kept[i].at; i++) if (kept[i].at == at) return kept[i].f;
    ppu_hook_body f = (ppu_hook_body)ps3_module_ppu_fn(at);
    if (!f) fprintf(stderr, "[guns] the game module has no function at 0x%08X: guns are off\n", at);
    if (i < 16) { kept[i].at = at; kept[i].f = f; }
    return f;
}
static ppu_context* s_ctx;                               /* the running one, only during a frame */
#define CALL(at, setup) do { const ppu_context was_ = *s_ctx; ppu_context* x = s_ctx; x->gpr[1] = (was_.gpr[1] & ~15ull) - 0x200u; x->gpr[2] = TOC_; setup; ppu_hook_call(x, fn(at)); after_ = *x; *s_ctx = was_; } while (0)

static uint32_t call_r3(uint32_t at, uint32_t r3, uint32_t r4)
{
    ppu_context after_;
    CALL(at, { x->gpr[3] = r3; x->gpr[4] = r4; });
    return (uint32_t)after_.gpr[3];
}
static int class_at(uint32_t o) { return ok(o, 0x140) ? wc_class(R32(o)) : -1; }
static int is_person(int cls) { return cls >= 8 && cls <= 12; }
/* what was hit, as something that can be hurt: a rifle in his hand is its owner */
static uint32_t owner_of(uint32_t o)
{
    uint32_t p = o;
    for (int i = 0; i < 4 && ok(p, 0x140); i++) {
        if (is_person(class_at(p))) return p;
        if (!vm_base[p + O_ATTACHED]) break;
        p = R32(p + O_PARENT);
    }
    return o;
}
static int hostile(uint32_t n)
{
    const uint32_t l = R32(n + N_TRAITS), c = R32(n + N_TRAITS + 4u);
    if (!l || c > 256u) return 0;
    for (uint32_t i = 0; i < c; i++) if (R32(l + 8u * i) == 0x2D0u) { const int32_t v = (int32_t)R32(l + 8u * i + 4u); return v != -1 && v != 6; }
    return 0;
}
static int stands(uint32_t n) { return RF(n + C_HP) > 0.0f && !R32(n + N_DEFEAT); }

enum { MIDDLE = 95, SHOULDER = 145, EYES = 165, HEAD = 150, TOP = 215 };      /* cm above a character's place, which is between his feet */
static uint32_t s_cole;
static uint32_t s_n_ray, s_part, s_part_of;             /* the last person a ray met, and where on his body */
static uint32_t s_shape, s_shape_of;                    /* the last thing a ray met, and its shape */
static uint32_t s_met, s_met_shape, s_met_tri;                     /* the probe's: what the last ray met, whatever it is */
/* the object of a shape (0x176904 reads it so), 0 = the shape is not a whole one */
static uint32_t object_of(uint32_t s) { if (!ok(s, 0xCu) || !ok(R32(s), 0x44u)) return 0; const uint32_t b = R32(s + 8u); return ok(b, 0x28u) ? R32(b + 0x24u) : 0; }
static int ray(void* u, const float a[3], const float b[3], uint32_t skip, pcg_hit* h)
{
    (void)u;
    float d[3]; pcg_sub(d, b, a);
    if (!pcg_fine(a) || !pcg_fine(b) || pcg_len(d) < 1.0f || !fn(FN_RAY)) return 0;
    const uint32_t f = ((uint32_t)s_ctx->gpr[1] & ~15u) - 0x200u;
    const uint32_t point = f + 0xA0u, normal = f + 0xB0u, filter = f + 0xC0u, shape = f + 0xCCu, part = f + 0xD0u;
    ppu_context after_;
    float from[3]; memcpy(from, a, 12);
    s_n_ray++;
    W32(filter, R32(FILTER_AT)); W32(filter + 4u, R32((skip ? skip : s_cole) + O_SHAPE));
    W32(shape, 0); W32(part, 0);
    CALL(FN_RAY, {
        W32(f + 0x70u, 0); W32(f + 0x74u, normal); W32(f + 0x78u, 0); W32(f + 0x7Cu, shape); W32(f + 0x80u, 0); W32(f + 0x84u, part);
        x->gpr[3] = PHYSICS; x->gpr[4] = x->gpr[5] = x->gpr[6] = x->gpr[7] = x->gpr[8] = 0; x->gpr[9] = filter; x->gpr[10] = point;
        to_reg(x, 2, from); to_reg(x, 3, b); });
    if (!((uint32_t)after_.gpr[3] & 0xFFu)) return 0;
    memset(h, 0, sizeof *h);
    if (!place_of(point, h->at)) return 0;
    pcg_unit(d, d);
    const float back[3] = { -d[0], -d[1], -d[2] };
    if (!place_of(normal, h->n)) memcpy(h->n, back, 12);
    pcg_unit(h->n, back);
    if (pcg_dot(h->n, d) > 0.0f) for (int k = 0; k < 3; k++) h->n[k] = -h->n[k];
    const uint32_t s = R32(shape), o = owner_of(R32(R32(s + 8u) + 0x24u));
    const int cls = class_at(o);
    s_met = o; s_met_shape = s; s_met_tri = R32(part) >> 16;
    if (cls >= 5 && o != s_cole) h->object = o;
    if (cls == CLS_NPC || cls == CLS_BEAST) {
        h->enemy = 1;
        float at[3]; h->head = cls == CLS_NPC && stands(o) && place_of(o + O_PLACE, at) && h->at[2] - at[2] > (float)HEAD && h->at[2] - at[2] < (float)TOP;
        s_part = R32(part) >> 16; s_part_of = o;
    } else if (h->object) { s_shape = s; s_shape_of = o; }
    return 1;
}

static int s_log = -1;
static int logs(void) { if (s_log < 0) { const char* e = getenv("PS3_PC_GUNS_LOG"); s_log = e ? atoi(e) : 0; } return s_log; }
/* Cole's own bolt (PS3_PC_GUNS_PROBE wrote it down, 2026-12-23): type bits 0x2000, power 5, 56.25 points of a fighter's 300, 3.7 a second,
 * and its speed, 8000 cm/s, as the push */
#define BOLT_TYPE 0x2000u
static uint32_t s_type = BOLT_TYPE;
static uint32_t s_down_by[PC_BULLET_COUNT], s_down_gun[PC_GUN_COUNT], s_down_riding;
static int s_riding;
/* A Pinball gets there up to a second after its way was looked up: is what it flew at still in the world? A person: in the game's list of
 * them; a thing: a short ray at the hit still meets it. (Damage to an object that is gone would run on freed memory) */
static uint32_t s_n_gone;
static int s_why; static double s_why_since;             /* why the gun is away (away()) */
static int s_landing;                                   /* the blows of the last frame's shots: whom they hit may be gone */
static int still_there(uint32_t o, int cls, int person, const float at[3], const float dir[3])
{
    if (person) {
        int n = 0;
        for (uint32_t p = R32(CLASS_LISTS + 8u * (uint32_t)cls); ok(p, 0x140) && n < 4000; p = R32(p + NEXT), n++) if (p == o) return 1;
        return 0;
    }
    float a[3], b[3]; pcg_hit h;
    pcg_mad(a, at, dir, -60.0f); pcg_mad(b, at, dir, 20.0f);
    if (ray(0, a, b, 0, &h) && h.object == o) return 1;
    pcg_mad(a, at, dir, -4.0f);                          /* (close behind a person or a thin wall that the Bolt Action went through: that is met first) */
    return ray(0, a, b, 0, &h) && h.object == o;
}
/* a thing: did the hit count? Then event 11 names it on the way (cheats.cpp's bus hook); for the log only */
static uint32_t s_thing, s_thing_counts, s_thing_mask, s_thing_shape_mask;
static int s_sending;                                    /* the hit under way is a gun's */
static int probe(void);
static uint32_t object_mask(uint32_t o) { return R32(o + 0x140u) >> 8; }
static uint32_t shape_mask(uint32_t s) { return object_of(s) ? (R32(R32(s) + 0x40u) & R32(R32(s + 8u) + 0x10u)) >> 8 : 0; }
static void thing_before(uint32_t o, uint32_t shape)
{
    s_thing = o; s_thing_counts = 0;
    if (logs() > 1 || probe()) { s_thing_mask = object_mask(o); s_thing_shape_mask = shape ? shape_mask(shape) : 0; }
}
static void thing_after(uint32_t o, int cls, float points)
{
    if (logs() > 1 || probe())
        fprintf(stderr, "[guns] hit a thing of class %d (%08X) for %.0f: %s; type %X, its mask %06X, the shape's %06X\n", cls, o, (double)points, s_thing_counts ? "it counts" : "NO ANSWER", s_type, s_thing_mask, s_thing_shape_mask);
    s_thing = 0;
}
static int hurt(void* u, uint32_t o, const float from[3], const float at[3], const float n[3], const float dir[3], float points, float push, int weapon, int bullet)
{
    (void)u;
    const int cls = class_at(o);
    if (cls < 5 || cls > 217 || (cls >= 50 && cls <= 60) || o == s_cole || !fn(FN_HIT) || !(points > 0.0f) || s_why == PC_AWAY_CUTSCENE) return PC_HIT_WORLD;      /* (what still flies when a scene begins touches nobody in it) */
    const int person = cls == CLS_NPC || cls == CLS_BEAST;
    if ((bullet == PC_BULLET_PINBALL || s_landing) && !still_there(o, cls, person, at, dir)) { s_n_gone++; return PC_HIT_WORLD; }
    const float hp = person ? RF(o + C_HP) : 0.0f;
    const uint32_t before = person ? R32(o + N_DEFEAT) : 0;
    const uint32_t t = ((uint32_t)s_ctx->gpr[1] & ~15u) - 0x200u + 0x100u, part = person && s_part_of == o ? s_part : ~0u;
    const uint32_t shape = !person && s_shape_of == o && object_of(s_shape) == o ? s_shape : 0;
    s_shape_of = 0;                                      /* (this blow may be its end) */
    if (!person) thing_before(o, shape);
    ppu_context after_;
    s_sending = 1;
    CALL(FN_HIT, {
        for (uint32_t k = 0; k < 0x80u; k += 4u) W32(t + k, 0);
        float v[3]; pcg_mad(v, dir, dir, push - 1.0f);  /* dir * push */
        W3(t, from); W3(t + 0x10u, at); W3(t + 0x20u, n); W3(t + 0x30u, v);
        W32(t + 0x40u, ~0u); W32(t + 0x44u, s_cole); W32(t + 0x4Cu, o); W32(t + 0x50u, shape); W32(t + 0x54u, part < 64u ? part << 16 | part : ~0u); W32(t + 0x58u, s_type); WF(t + 0x5Cu, points); W32(t + 0x60u, 4u);
        W32(t + 0x64u, ~0u); W32(t + 0x68u, 5u); W32(t + 0x6Cu, ~0u);
        x->gpr[3] = DAMAGE_LIST; x->gpr[4] = 1; x->gpr[5] = t; });
    (void)after_; s_sending = 0;
    s_part_of = 0;                                       /* (a fence's shock has no place on the body) */
    if (!person) { thing_after(o, cls, points); return PC_HIT_WORLD; }
    const float left = RF(o + C_HP);
    const uint32_t now = R32(o + N_DEFEAT);
    const int down = !before && (now || !(left > 0.0f)) && hp > 0.0f;
    if (down) { s_down_by[bullet]++; s_down_gun[weapon]++; if (s_riding) s_down_riding++; }
    if (logs() && (down || logs() > 1))
        fprintf(stderr, "[guns] %s %s %s: %08X class %d kind %d%s, %.0f cm up, part %d, health %.0f -> %.0f, defeat flags %X -> %X%s\n", kPcgWeaponName[weapon], kPcgBulletName[bullet], down ? "DEFEATED" : "hit", o, cls, (int)R32(o + N_KIND),
                hostile(o) ? " (enemy)" : "", (double)(at[2] - RF(o + O_PLACE + 8u)), (int)part, (double)hp, (double)left, before, now, s_riding ? ", riding" : "");
    return PC_HIT_ENEMY | (down ? PC_HIT_DEFEATED : 0);
}
static volatile int s_new_world;                         /* the game has emptied its world since Cole's last update */
static int frame_of(void* u, uint32_t o, float m[12])
{
    (void)u;
    const int cls = class_at(o);
    if (!(is_person(cls) || cls == 62 || (cls >= 67 && cls <= 71) || cls == 166)) return 0;
    static const float X[3] = { 1, 0, 0 }, Y[3] = { 0, 1, 0 }, Z[3] = { 0, 0, 1 };
    if (!place_of(o + O_WORLD, &m[0]) || !place_of(o + O_WORLD + 0x10u, &m[3]) || !place_of(o + O_WORLD + 0x20u, &m[6]) || !place_of(o + O_PLACE, &m[9])) return 0;
    pcg_unit(&m[0], X); pcg_unit(&m[3], Y); pcg_unit(&m[6], Z);
    return 1 + cls;                                      /* what it is: another kind at the same address is another object */
}
/* the game's own placing, as cheats.cpp's place(): upright, looking to yaw */
static uint32_t put(uint32_t who, const float p[3], float yaw)
{
    if (!s_ctx || !fn(0x004AE348u) || !pcg_fine(p) || !isfinite(yaw)) return 0;
    const uint32_t m = ((uint32_t)s_ctx->gpr[1] & ~15u) - 0x200u + 0x80u;
    const float cs = cosf(yaw), sn = sinf(yaw), rows[16] = { cs, sn, 0, 0, -sn, cs, 0, 0, 0, 0, 1, 0, p[0], p[1], p[2], 1 };
    ppu_context after_;
    CALL(0x004AE348u, { for (uint32_t i = 0; i < 16; i++) WF(m + 4u * i, rows[i]); x->gpr[3] = who; x->gpr[4] = m; });
    return (uint32_t)after_.gpr[3] | 1u;
}
/* The ColeRay drags people. The push of a hit (record +0x30) does not do it: 0x364044 leaves it to the reactions, and only a body that falls is
 * thrown by it. So they are placed, a little further in every frame, along the ground: up a kerb or down a step, not through a wall, not
 * into somebody else. Whoever hangs on something, sits in a car or is no longer up is left alone; a heavy one comes slower */
enum { ROOM = 45, STEP = 60 };                          /* cm: from the middle of his body to a wall; the highest step */
static uint32_t s_n_drag, s_n_drag_stop;
static int drag(void* u, uint32_t o, const float by[3], float at[3])
{
    (void)u;
    float p[3], row[3], d[3], mid[3], to[3];
    if (s_why == PC_AWAY_CUTSCENE || class_at(o) != CLS_NPC || !stands(o) || vm_base[o + O_ATTACHED] || vm_base[o + O_OFF] || !place_of(o + O_PLACE, p) || !place_of(o + O_WORLD, row) || !pcg_fine(by)) return 0;
    memcpy(d, by, 12); d[2] = 0;
    const float X[3] = { 1, 0, 0 }, k = pcg_clamp(600.0f / pcg_clamp(RF(o + C_HP_MAX), 1.0f, 1.0e6f), 0.0f, 1.0f), go = pcg_len(d) * k;
    if (!(go > 0.01f) || go > 1000.0f || fabsf(row[0]) + fabsf(row[1]) < 0.1f) return 0;
    pcg_unit(d, X);
    memcpy(mid, p, 12); mid[2] += (float)MIDDLE;
    pcg_hit h;
    pcg_mad(to, mid, d, go + (float)ROOM);
    if (ray(0, mid, to, o, &h) && (h.enemy || h.n[2] < 0.5f)) { s_n_drag_stop++; return 0; }
    pcg_mad(to, p, d, go);
    const float over[3] = { to[0], to[1], p[2] + (float)MIDDLE }, under[3] = { to[0], to[1], p[2] - (float)STEP };
    if (ray(0, over, under, o, &h) && !h.enemy) {
        if (h.at[2] > p[2] + (float)STEP) { s_n_drag_stop++; return 0; }
        if (h.at[2] > p[2] || h.at[2] < p[2] - 8.0f) to[2] = h.at[2] + 2.0f;    /* (even ground: his height stays as the game has it) */
    }
    wc_promote(o, 0.5f);                                 /* every frame: not the world clock's slower turns */
    if (!put(o, to, atan2f(row[1], row[0]))) return 0;
    s_n_drag++;
    memcpy(at, to, 12); at[2] += (float)MIDDLE;
    return 1;
}
static const pcg_world kWorld = { 0, ray, hurt, frame_of, drag };

/* everybody he fights, within 200 m (the laser's range); `all`: the people of the street too, within 80 m (the tests, where there is nobody
 * to fight) */
int pc_guns_people(const float from[3], int all, pcg_foe* out, int cap)
{
    int n = 0, seen = 0;
    for (uint32_t cls = CLS_NPC; cls <= CLS_BEAST; cls++)
        for (uint32_t o = R32(CLASS_LISTS + 8u * cls); ok(o, 0x140) && n < cap && seen < 4000; o = R32(o + NEXT), seen++) {
            float at[3];
            if (!place_of(o + O_PLACE, at) || pcg_apart(at, from) > (all ? 8000.0f : 20000.0f) || !stands(o) || !(all || hostile(o))) continue;
            at[2] += MIDDLE;
            out[n].key = o; memcpy(out[n].at, at, 12); n++;
        }
    return n;
}

/* ---- the frame -------------------------------------------------------------------------------------------------------------------- */
static pcg_sim s_sim;
static pcg_trigger s_trigger;
static pc_guns_state s_st;
static uint32_t s_skill;                                 /* the gun skill itself */
static int s_state = -1;                                 /* the gun skill's, of the last frame */
static pcg_wait s_wait;                                  /* a pull that waits for the gun */
static pcg_load s_load;                                  /* M16Hz: the trigger is held */
static float s_scope;                                    /* 0..1: how far he is in the scope */
static uint32_t s_zoom_asked;                            /* the frame in which the aim camera asked for the zoom: only it can do it */
/* the aim camera (cheats.cpp), once in each of its frames: how many times nearer; 1 = as the game has it */
float pc_guns_zoom(void)
{
    if (!pc_guns_on() || !s_st.frame) return 1.0f;
    s_zoom_asked = s_st.frame;
    return pcg_clamp(s_st.zoom, 1.0f, 12.0f);
}
float pc_guns_zoom_now(void) { return pc_guns_on() && s_st.frame && s_st.out ? pcg_clamp(s_st.zoom, 1.0f, 12.0f) : 1.0f; }
static double s_out_since, s_aim_since, s_shot_at = -1.0e9, s_back_at;
static struct { uint32_t frame; float at[3], yaw; } s_past[32];
static pcg_come s_come;                                  /* the camera that comes in after L1 */
/* the shots of this frame, until the camera has moved (pc_guns_game_view) */
static struct { int n, weapon, bullet; double at[8]; float load[8], wide, waited; } s_due;
int g_pc_guns_test_old;                                  /* the test: as it was before (no waiting, the last frame's camera), to compare */

/* On what he holds on to or stands on (state 13, 14): the skill at the gun skill's +0x24. On top of a bar, a wire, a rail or a post his hands
 * are free, and the game lets him shoot there; IsGrinding (0x171708) is only true while he moves along it. By his hands: 400 an edge,
 * 401 a pole, 447 under a bar, 448 a wall */
enum { GUN_ON = 0x24, CLS_BALANCED_IDLE = 386, CLS_BALANCED_RUN = 405, CLS_BAR = 446 };
static int on_feet(uint32_t gun) { const int k = class_at(R32(gun + GUN_ON)); return k == CLS_BAR || k == CLS_BALANCED_IDLE || k == CLS_BALANCED_RUN; }
/* why the gun is away; the state is the gun skill's +0x724 */
static int away(uint32_t c, uint32_t gun, int riding, int feet, int state, double now)
{
    static double climbed = -1.0e9;
    if (now < climbed) climbed = -1.0e9;
    if (!(RF(c + C_HP) > 0.0f) || state == 17) return PC_AWAY_DEAD;
    if (vm_base[c + O_OFF] || ps3_title_view_gameplay(ps3_ms_now()) == 0) return PC_AWAY_CUTSCENE;
    if (!gun) return PC_AWAY_BUSY;
    if (state == 11 || state == 15) return PC_AWAY_MELEE;
    if ((state == 13 || state == 14) && !riding && !feet) { climbed = now; return PC_AWAY_CLIMB; }
    /* a leap from hold to hold: it stays on his back or his belt, unless he aims. Else it came out in the air and went back at the next hold */
    if (state == 7 && now - climbed < 0.9 && (!gun || (int32_t)R32(gun + 0xBD8u) == -1)) return PC_AWAY_CLIMB;
    if (state == 28) return PC_AWAY_BUSY;
    return PC_AWAY_NO;
}
static const float kBackAfter[] = { 0, 0.45f, 0.15f, 0.3f, 0.5f, 0.1f, 0.2f };       /* seconds until it comes out again */

static void turn(float o[3], const float v[3], float yaw) { const float c = cosf(yaw), s = sinf(yaw), x = v[0], y = v[1]; o[0] = c * x - s * y; o[1] = s * x + c * y; o[2] = v[2]; }
/* where the shot starts: the pose's muzzle, moved with Cole since the frame it is from; else about his hand */
static int muzzle_now(const float cole[3], float yaw, const float shoulder[3], const float d[3], float m[3])
{
    float p[3], dir[3]; uint32_t f;
    if (pc_guns_muzzle(p, dir, &f) && s_st.frame - f < 8u && s_past[f & 31u].frame == f) {
        float r[3]; pcg_sub(r, p, s_past[f & 31u].at);
        if (pcg_len(r) < 300.0f) { turn(r, r, yaw - s_past[f & 31u].yaw); pcg_mad(m, cole, r, 1.0f); return 1; }
    }
    const float right[3] = { sinf(yaw), -cosf(yaw), 0 };
    pcg_mad(m, shoulder, d, 55.0f); pcg_mad(m, m, right, 18.0f);
    return 0;
}

/* what is under the ring, as the camera stands now; eye: where that ray begins (past Cole) */
static int under_ring(uint32_t c, const pcg_weapon* w, float yaw, pcg_aim* aim, float eye[3])
{
    const uint32_t view = call_r3(FN_VIEW, c, 0);
    ppu_context after_; float far_[3], d[3];
    if (!ok(view, 0x294u)) return 0;
    const float start = pcg_clamp(RF(view + 0x290u), 0.0f, 2000.0f);
    CALL(FN_VIEW_POINT, { x->gpr[3] = view; x->fpr[1] = (double)start; }); from_reg(&after_, 2, eye);
    CALL(FN_VIEW_POINT, { x->gpr[3] = view; x->fpr[1] = (double)(start + w->range); }); from_reg(&after_, 2, far_);
    pcg_sub(d, far_, eye);
    if (!pcg_fine(eye) || !pcg_fine(far_) || !(pcg_len(d) > 10.0f)) return 0;
    const float fwd[3] = { cosf(yaw), sinf(yaw), 0 };
    pcg_unit(d, fwd); memcpy(aim->ahead, d, 12);
    aim->hits = ray(0, eye, far_, 0, &aim->under);
    memcpy(aim->aim, aim->hits ? aim->under.at : far_, 12);
    return 1;
}
/* the camera the game asks for what is in view (as inf2_debug_world.c reads it): ahead, left, up, its place */
typedef struct { float ahead[3], left[3], up[3], eye[3], tan[2]; } seen_by;
static int camera_now(seen_by* v)
{
    const uint32_t cam = R32(0x00AA12A0u);
    if (!ok(cam, 0x2B0u) || !place_of(cam + 0x70u, v->ahead) || !place_of(cam + 0x80u, v->left) || !place_of(cam + 0x90u, v->up) || !place_of(cam + 0xA0u, v->eye)) return 0;
    v->tan[0] = RF(cam + 0x2A8u); v->tan[1] = RF(cam + 0x2ACu);
    return v->tan[0] > 0.01f && v->tan[0] < 20.0f && v->tan[1] > 0.01f && v->tan[1] < 20.0f;
}
/* In the scope he has his eye at the glass, so the picture is taken from there: the camera goes on along its own line until he is behind it. What is in
 * the middle stays there, and his head and what he has on his back are never in the glass (on a wire the camera looks right past his ear). The ring
 * closes at that moment. cheats.cpp calls it before the camera's update; the game's own place is back before a camera's step reads it */
static struct { int has; uint32_t cam, m[16], put[3]; } s_glass;         /* the game's own matrix, and where the picture was taken from */
enum { FN_CAM_MATRIX = 0x00480B54, CAM_AT = 0x00AA12A0, CAM_MATRIX = 0x70 };
static void glass_put(uint32_t cam, const uint32_t m[16])
{
    ppu_context after_; const uint32_t at = ((uint32_t)s_ctx->gpr[1] & ~15u) - 0x100u;
    for (uint32_t i = 0; i < 16; i++) W32(at + 4u * i, m[i]);
    CALL(FN_CAM_MATRIX, { x->gpr[3] = cam; x->gpr[4] = at; }); (void)after_;
}
void pc_guns_eye_back(struct ppu_context* ctx, uint32_t cam)
{
    if (!s_glass.has) return;
    s_glass.has = 0;
    if (s_ctx || cam != s_glass.cam || !ok(cam, 0x400u)) return;
    s_ctx = ctx; glass_put(cam, s_glass.m); s_ctx = 0;
}
void pc_guns_eye(struct ppu_context* ctx, uint32_t cam)
{
    if (__builtin_expect(!pc_guns_on(), 1) || !s_st.scoped || !s_st.out || s_ctx || cam != R32(CAM_AT) || !ok(cam, 0x400u) || pc_fp_inside() || !s_cole || !fn(FN_CAM_MATRIX) || pc_guns_old() || s_why == PC_AWAY_CUTSCENE || __atomic_load_n(&s_new_world, __ATOMIC_ACQUIRE)) return;
    if (s_glass.has && s_glass.cam == cam && !memcmp(s_glass.put, (uint32_t[3]){ R32(cam + CAM_MATRIX + 48u), R32(cam + CAM_MATRIX + 52u), R32(cam + CAM_MATRIX + 56u) }, 12)) return;      /* no camera's step since: it is still there (the game stands still) */
    seen_by v; if (!camera_now(&v) || !pcg_fine(v.eye) || !pcg_fine(v.ahead)) return;
    const float to[3] = { s_st.cole[0] - v.eye[0], s_st.cole[1] - v.eye[1], s_st.cole[2] + (float)SHOULDER - v.eye[2] };
    float by = pcg_dot(to, v.ahead) + 45.0f;             /* (as far as his gun's glass is before his shoulders) */
    if (!(by > 1.0f) || !(by < 900.0f)) return;
    s_ctx = ctx;
    float on[3]; pcg_mad(on, v.eye, v.ahead, by + 30.0f); pcg_hit h;
    if (ray(0, v.eye, on, s_cole, &h)) { const float room_ = pcg_apart(v.eye, h.at) - 30.0f; if (room_ < by) by = room_; }
    if (by > 1.0f) {
        uint32_t m[16];
        for (uint32_t i = 0; i < 16; i++) m[i] = R32(cam + CAM_MATRIX + 4u * i);
        memcpy(s_glass.m, m, sizeof m); s_glass.cam = cam; s_glass.has = 1;
        for (int k = 0; k < 3; k++) { const float p = v.eye[k] + v.ahead[k] * by; memcpy(&m[12 + k], &p, 4); }
        memcpy(s_glass.put, &m[12], 12);
        glass_put(cam, m);
    }
    s_ctx = 0;
}

/* ---- the measurement (PS3_PC_GUNS_RING=1): how far from the ring, in pixels of a picture of 1280 x 720, a shot's hit is in the picture it
 * is fired in and in the ones after it */
enum { RINGS = 32, RING_AT = 6 };
static const float kRingAt[RING_AT] = { 0, 0.03f, 0.05f, 0.1f, 0.2f, 0.3f };       /* s after the shot */
typedef struct { int live, n, cut, enemy, old, late, bullet; uint32_t shot, frame; double t; int wall, corner, who; float aim_time, waited, cm, aim_cm, speed, wide, hit[3], aim[3], lag, px[RING_AT][2]; const char* how; } ring_shot;
static ring_shot s_ring[RINGS];
static double s_waited_from = -1;
static uint32_t s_bent, s_cover; volatile int g_pc_guns_way;      /* what a shot would do now: 0 straight, 1 round an edge, 2 into his cover (only with PS3_PC_GUNS_RING) */
static int ring_on(void) { static int on = -1; if (on < 0) { const char* e = getenv("PS3_PC_GUNS_RING"); on = e && *e == '1'; } return on; }
static void ring_note(const pcg_aim* aim, int later)
{
    if (!ring_on()) return;
    /* where it really ended: the newest tracer (a Pinball's first leg as well) */
    if (pc_guns_rules()->w[s_due.weapon].ball > 0.0f) return;        /* (a ball flies on its own) */
    const pc_shot* e = 0; for (int i = 0; i < s_sim.n_shot; i++) if (s_sim.shot[i].kind == PC_SHOT_TRACER || s_sim.shot[i].kind == PC_SHOT_BEAM) e = &s_sim.shot[i];
    if (!e) return;
    static int k_; ring_shot* r = &s_ring[k_++ % RINGS];
    memset(r, 0, sizeof *r);
    r->live = 1; r->shot = s_st.shot_count; r->frame = s_st.frame; r->t = s_st.time; r->aim_time = s_st.aim_time; r->waited = s_due.waited;
    r->old = g_pc_guns_test_old; r->late = later; r->bullet = s_due.bullet; r->speed = s_st.speed; r->enemy = aim->hits && aim->under.enemy; r->cut = s_sim.n_cover != s_cover ? 2 : s_sim.n_bent != s_bent; s_cover = s_sim.n_cover; s_bent = s_sim.n_bent;
    r->how = s_st.grinding ? "riding" : s_st.balancing ? "on a wire" : s_st.in_air ? "in the air" : s_st.speed > 100.0f ? "running" : "standing";
    memcpy(r->hit, e->b, 12); r->cm = pcg_apart(aim->muzzle, e->b); memcpy(r->aim, aim->aim, 12); r->aim_cm = pcg_apart(aim->muzzle, aim->aim);
    /* asked again, apart from what decided it: does the way that is drawn go through the world? (corner: only its first part, up to the bend) */
    const pc_shot* f = 0; if (r->cut == 1) for (int i = 0; i < s_sim.n_shot; i++) if (s_sim.shot[i].kind == PC_SHOT_TRACER && &s_sim.shot[i] != e && pcg_apart(s_sim.shot[i].b, e->a) < 0.1f) f = &s_sim.shot[i];
    pcg_hit g; r->wall = pcg_blocked(&kWorld, e->a, e->b, 0, &g) == 1; r->corner = f && pcg_apart(f->a, f->b) > 1.0f && ray(0, f->a, f->b, 0, &g) && !g.enemy;
    const int cls = e->object ? class_at(e->object) : 0; r->who = cls != CLS_NPC && cls != CLS_BEAST ? 0 : aim->hits && aim->under.object == e->object ? 1 : 2;      /* 1: whom the ring is on, 2: somebody else */
    float p[3], q[3]; pcg_sub(p, aim->aim, aim->muzzle); pcg_sub(q, e->b, aim->muzzle); pcg_unit(p, aim->ahead); pcg_unit(q, aim->ahead); r->wide = acosf(pcg_clamp(pcg_dot(p, q), -1, 1)) * 57.29578f;
}
/* the start of a frame: the camera is still the one the last frame was drawn with */
static void ring_look(const seen_by* v, uint32_t last_frame, double last_time)
{
    for (int i = 0; i < RINGS; i++) {
        ring_shot* r = &s_ring[i];
        if (!r->live || last_frame - r->frame > 100000u) continue;
        while (r->n < RING_AT && (r->n ? last_time - r->t >= (double)kRingAt[r->n] : 1)) {
            float d[3]; pcg_sub(d, r->hit, v->eye); const float z = pcg_dot(d, v->ahead);
            if (!r->n) {                                 /* the point that was aimed at, in the picture of the shot: off the ring = lag */
                float e[3]; pcg_sub(e, r->aim, v->eye); const float y = pcg_dot(e, v->ahead);
                const float a = pcg_dot(e, v->left) / y / v->tan[0] * 640.0f, b = pcg_dot(e, v->up) / y / v->tan[1] * 360.0f; r->lag = y > 1.0f ? sqrtf(a * a + b * b) : 9999.0f;
            }
            r->px[r->n][0] = z > 1.0f ? -pcg_dot(d, v->left) / z / v->tan[0] * 640.0f : 9999.0f; r->px[r->n][1] = z > 1.0f ? -pcg_dot(d, v->up) / z / v->tan[1] * 360.0f : 9999.0f;
            r->n++;
        }
        if (r->n < RING_AT) continue;
        r->live = 0;
        char l[200]; int m = 0; for (int k = 0; k < RING_AT; k++) m += snprintf(l + m, sizeof l - (size_t)m, " %.1f,%.1f", (double)r->px[k][0], (double)r->px[k][1]);
        fprintf(stderr, "[guns-ring] shot %u %s %s %s %s cm %.0f speed %.0f aiming %.3f waited %.3f way %d%s ring_cm %.0f lag %.1f wide %.2f wall %d corner %d who %d px%s\n", r->shot, r->old ? "OLD" : "NEW", kPcgBulletName[r->bullet], r->how, r->enemy ? "person" : "wall", (double)r->cm, (double)r->speed,
                (double)r->aim_time, (double)r->waited, r->cut, r->late ? " late" : "", (double)r->aim_cm, (double)r->lag, (double)r->wide, r->wall, r->corner, r->who, l);
    }
}

/* ---- where in a frame the camera is done ----------------------------------------------------------------------------------------- *
 * Cole's update comes before the camera's, so a ray taken there goes through the last frame's picture: turning fast that is 40 pixels beside
 * the ring at 60 fps. The shots wait for the camera of the same frame. Two places can be it: the end of the aim camera's own frame (0x98A00)
 * and of the camera's update (0x480750). A place counts only while the camera it leaves is the one the next frame begins with */
enum { PLACES = 2 };
static struct { uint32_t frame, bad, good; int has; seen_by v; } s_place[PLACES];
static uint32_t s_n_late, s_n_direct;
static void places_check(const seen_by* v, uint32_t last_frame)
{
    for (int p = 0; p < PLACES; p++) {
        if (!s_place[p].has || s_place[p].frame != last_frame) continue;
        const seen_by* o = &s_place[p].v;
        const int same = pcg_apart(o->eye, v->eye) < 0.5f && pcg_apart(o->ahead, v->ahead) < 0.0005f && fabsf(o->tan[0] - v->tan[0]) < 0.0005f;
        if (same) s_place[p].good++; else s_place[p].bad++;
    }
}
static int place_counts(int p) { return s_place[p].has && s_st.frame - s_place[p].frame <= 2u && s_place[p].good > 3u && s_place[p].bad * 50u <= s_place[p].good; }

/* the shots that are due, through the camera as it stands */
/* where a shot starts: the barrel's tip, and Cole's eyes for what stands between it and the ring */
static void barrel(const float at[3], float yaw, const float shoulder[3], pcg_aim* aim)
{
    if (muzzle_now(at, yaw, shoulder, aim->ahead, aim->muzzle) >= 0) {
        pcg_hit h;                                       /* an arm through a wall does not shoot behind it */
        if (ray(0, shoulder, aim->muzzle, 0, &h) && !h.enemy) pcg_mad(aim->muzzle, h.at, h.n, 5.0f);
    }
    memcpy(aim->eyes, shoulder, 12); aim->eyes[2] += (float)(EYES - SHOULDER); aim->has_eyes = !g_pc_guns_test_old;
    aim->wire = s_st.grinding || s_st.balancing;
}
static void shoot(uint32_t c, int later)
{
    const int n = s_due.n; s_due.n = 0;
    pc_guns_state* s = &s_st;
    const pcg_rules* rules = pc_guns_rules();
    const pcg_weapon* w = &rules->w[s_due.weapon];
    float at[3], row[3], eye[3];
    if (!n || !place_of(c + O_PLACE, at) || !place_of(c + O_WORLD, row)) return;
    const float yaw = fabsf(row[0]) + fabsf(row[1]) > 1e-4f ? atan2f(row[1], row[0]) : 0.0f;
    const float shoulder[3] = { at[0], at[1], at[2] + (s->grinding ? 105.0f : (float)SHOULDER) };        /* (riding he is down on his knees) */
    pcg_aim aim; memset(&aim, 0, sizeof aim);
    if (!under_ring(c, w, yaw, &aim, eye)) return;
    memcpy(s->reticle, aim.aim, 12); s->reticle_hit = aim.hits;
    s_sim.later = later;
    if (later) s_n_late += (uint32_t)n; else s_n_direct += (uint32_t)n;
    for (int i = 0; i < n; i++) {
        barrel(at, yaw, shoulder, &aim);
        const float loaded = s_due.load[i]; aim.wide = loaded > 0.0f ? 0.0f : s_due.wide;
        if (loaded > 0.0f) pcg_fire_loaded(&s_sim, &kWorld, rules, s_due.weapon, &aim, loaded, s_due.at[i]);
        else pcg_fire(&s_sim, &kWorld, rules, s_due.weapon, s_due.bullet, &aim, s_due.at[i]);
        ring_note(&aim, later);
        if (logs()) fprintf(stderr, "[guns] shot %u %s %s, loaded %.2f, zoom %.1f: %.0f cm to %s%s, %s; from z %.0f to z %.0f, he is at z %.0f\n", s->shot_count - (uint32_t)(n - 1 - i), kPcgWeaponName[s_due.weapon], kPcgBulletName[s_due.bullet], (double)loaded, (double)s->zoom, (double)pcg_apart(aim.muzzle, aim.aim),
                            !aim.hits ? "nothing" : aim.under.enemy ? "somebody" : "the world", aim.under.head ? " (head)" : "", s->grinding ? "riding" : s->balancing ? "on a wire" : s->in_air ? "in the air" : s->speed > 100.0f ? "running" : "standing", (double)aim.muzzle[2], (double)aim.aim[2], (double)at[2]);
        if (probe() && aim.hits) {                       /* what is there, whatever its class */
            float d_[3], b_[3]; pcg_hit h_; memset(&h_, 0, sizeof h_); pcg_sub(d_, aim.aim, aim.muzzle); const float X[3] = { 1, 0, 0 }; pcg_unit(d_, X); pcg_mad(b_, aim.aim, d_, 20.0f);
            s_met = 0; const int met = ray(0, aim.muzzle, b_, 0, &h_);
            fprintf(stderr, "[guns-probe] there: %s class %d %08X, mask %06X, shape's %06X, over it", met ? "met" : "NOTHING", class_at(s_met), s_met, object_mask(s_met), shape_mask(s_met_shape));
            uint32_t p_ = s_met; for (int k_ = 0; k_ < 6 && ok(p_, 0x40); k_++) { p_ = R32(p_ + O_PARENT); fprintf(stderr, " %d:%08X", class_at(p_), p_); }
            fprintf(stderr, ", at %.0f %.0f %.0f; the camera %.0f %.0f %.0f, he %.0f %.0f %.0f\n", (double)h_.at[0], (double)h_.at[1], (double)h_.at[2], (double)eye[0], (double)eye[1], (double)eye[2], (double)at[0], (double)at[1], (double)at[2]);
            s_shape_of = 0; s_part_of = 0;
        }
    }
    s_sim.later = 0;
}
/* the end of a camera's step (cheats.cpp): place 0 the aim camera's frame, 1 the camera's update */
void pc_guns_game_view(struct ppu_context* ctx, int place)
{
    if (__builtin_expect(!pc_guns_on(), 1)) return;
    pc_guns_beat();
    if (__atomic_load_n(&s_new_world, __ATOMIC_ACQUIRE)) return;
    if (s_ctx || !s_cole || !s_st.weapon || (uint32_t)place >= PLACES || !ok(s_cole, 0x2600u) || R32(s_cole) != VT_COLE) return;
    s_place[place].frame = s_st.frame;
    s_place[place].has = camera_now(&s_place[place].v);
    if (!s_due.n || !place_counts(place)) return;
    s_ctx = ctx;
    shoot(s_cole, 1);
    pc_guns_publish(&s_st, s_sim.shot, s_sim.n_shot);
    s_ctx = 0;
}

int pc_guns_test_frame(uint32_t cole, pc_guns_state* st);        /* pc_guns_test.c: 1 = a test plays */
uint32_t pc_guns_test_put(uint32_t who, const float p[3], float yaw)
{
    return is_person(class_at(who)) || who == s_cole ? put(who, p, yaw) : 0;
}
/* (not a dead Cole, and none whose world is being made anew: moved then, he came back 77 s later once) */
uint32_t pc_guns_test_place(const float p[3], float yaw)
{
    if (!s_cole || !(RF(s_cole + C_HP) > 0.0f) || s_state == 17 || __atomic_load_n(&s_new_world, __ATOMIC_ACQUIRE) || ps3_title_view_gameplay(ps3_ms_now()) == 0) return 0;
    return pc_guns_test_put(s_cole, p, yaw);
}
/* the ground under p, at most 60 m down */
int pc_guns_test_ground(const float p[3], float* z) { const float b[3] = { p[0], p[1], p[2] - 6000.0f }; pcg_hit h; if (!ray(0, p, b, 0, &h) || h.n[2] < 0.7f) return 0; *z = h.at[2]; return 1; }
/* a living Cole only: health (1 = nearly dead, 0 = as it is, else full) and energy (below 0 = as it is) */
void pc_guns_test_fill(int health, float energy)
{
    const float hp = RF(s_cole + C_HP), top = RF(s_cole + COLE_ENERGY_MAX);
    if (!(hp > 0.0f)) return;
    if (health == 1) { if (hp > 1.0f) WF(s_cole + C_HP, 1.0f); } else if (health) WF(s_cole + C_HP, RF(s_cole + C_HP_MAX));
    if (energy >= 0.0f) WF(s_cole + COLE_ENERGY, energy * top);
}

int pc_guns_test_sees(const float at[3], uint32_t who)
{
    float from[3]; pcg_hit h;
    if (!place_of(s_cole + O_PLACE, from)) return 0;
    from[2] += (float)SHOULDER;
    return !ray(0, from, at, 0, &h) || h.object == who;
}

/* (first person, pc_fp.c) how far one gets from a towards b before something that is no person: 0 .. 1 */
float pc_guns_way(struct ppu_context* ctx, uint32_t cole, const float a[3], const float b[3])
{
    ppu_context* const was = s_ctx; s_ctx = ctx;
    pcg_hit h; float d[3], w = 1.0f;
    if (!s_cole) s_cole = cole;
    if (ray(0, a, b, cole, &h) && !is_person(class_at(s_met))) { pcg_sub(d, h.at, a); w = pcg_len(d) / fmaxf(pcg_apart(a, b), 1.0f); }
    s_ctx = was;
    return w >= 0.0f && w < 1.0f ? w : 1.0f;
}
int pc_guns_test_clear(const float a[3], const float b[3], uint32_t who) { pcg_hit h; return !ray(0, a, b, 0, &h) || h.object == who; }
int pc_guns_test_state(void) { return s_state; }
uint32_t pc_guns_test_offer(void) { return ok(s_skill, 0x1180u) ? R32(s_skill + 0xC2Cu) : 0u; }      /* who lies there to be helped, tied up or drained: the game's choice (its 0x175420) */
uint32_t pc_guns_test_down(void) { return s_down_by[0] + s_down_by[1] + s_down_by[2]; }

static void off(void)
{
    if (!s_st.frame) return;                             /* (it was never on) */
    if (s_st.weapon || s_st.out || pcg_busy(&s_sim)) {
        const uint32_t f = s_st.frame;
        pc_guns_live(0, 0);
        pcg_sim_reset(&s_sim); s_due.n = 0; memset(&s_come, 0, sizeof s_come);
        memset(&s_st, 0, sizeof s_st); s_st.frame = f + 1u; s_st.shot_age = 1e9f; s_st.zoom = 1.0f; s_scope = 0; memset(&s_load, 0, sizeof s_load);
        s_back_at = s_why_since = s_aim_since = 0;       /* the clock begins again: a moment of the old one is in its future (the gun would stay away until then) */
        pc_guns_publish(&s_st, s_sim.shot, 0);
    }
}
/* ---- the check of a long test run (PS3_PC_GUNS_CHECK=1): numbers that are not finite, and anything that hangs --------------------------- */
static uint32_t s_ck_bad, s_ck_stuck;
static void ck_numbers(const char* who, const float* f, int n)
{
    for (int i = 0; i < n; i++) if (!isfinite(f[i]) && s_ck_bad++ < 20) fprintf(stderr, "[guns-check] NOT FINITE: %s, number %d\n", who, i);
}
static void ck_guest(const char* who, uint32_t ea, int n) { float f[16]; for (int i = 0; i < n && i < 16; i++) f[i] = RF(ea + 4u * (uint32_t)i); ck_numbers(who, f, n < 16 ? n : 16); }
static void check(uint32_t c, const pc_guns_state* s, int state, int pulled, int fired, int could)
{
    static int on = -1; if (on < 0) { const char* e = getenv("PS3_PC_GUNS_CHECK"); on = e && *e == '1'; }
    if (!on) return;
    static uint32_t frames, people, fast, slow; static float far_most[2]; static uint64_t far_n[2][5]; static float longest[7]; static double wants = -1, state_since, said; static int state_was = -2, state_said; static float was[3], gone;
    const double now = s->time;
    frames++; if (s->dt > 0.0f && s->dt < 0.005f) fast++; if (s->dt > 0.030f) slow++;
    /* what the pose, the effects and the pages read */
    const float own[] = { s->dt, s->out_time, s->aim_time, s->aim_yaw, s->aim_pitch, s->reticle[0], s->reticle[1], s->reticle[2], s->speed, s->cole[0], s->cole[1], s->cole[2], s->cole_yaw, s->shot_age, s->shot_strength, s->charge, s->refire, s->energy, s->zoom, s->shot_body };
    ck_numbers("the state", own, (int)(sizeof own / sizeof *own)); ck_numbers("the camera", s->cam_eye, 3); ck_numbers("the camera's axes", s->cam_ahead, 3);
    for (int i = 0; i < s_sim.n_shot; i++) { const pc_shot* e = &s_sim.shot[i]; const float t[] = { e->age, e->life, e->start, e->speed, e->power, e->size }; ck_numbers("a shot", t, 6); ck_numbers("a shot's a", e->a, 3); ck_numbers("a shot's b", e->b, 3); ck_numbers("a shot's dir", e->dir, 3); }
    /* the game: Cole, and everybody the bullets can touch */
    ck_guest("Cole's place", c + O_WORLD, 16); ck_guest("Cole's speed", c + COLE_SPEED, 3); ck_guest("Cole's health", c + C_HP, 1); ck_guest("Cole's energy", c + COLE_ENERGY, 1);
    int n = 0;
    for (uint32_t o = R32(CLASS_LISTS + 8u * CLS_NPC); ok(o, 0x140) && n < 4000; o = R32(o + NEXT), n++) { ck_guest("somebody's place", o + O_WORLD, 16); ck_guest("somebody's health", o + C_HP, 1);
        float p[3]; if (!place_of(o + O_PLACE, p) || !stands(o)) continue;      /* how far away there are people at all */
        const float d = pcg_apart(p, s->cole); const int f = hostile(o);
        if (d > far_most[f]) far_most[f] = d;
        far_n[f][d < 4000.0f ? 0 : d < 6000.0f ? 1 : d < 8000.0f ? 2 : d < 12000.0f ? 3 : 4]++;
    }
    if ((uint32_t)n > people) people = (uint32_t)n;
    /* hangs: away too long, a pull that does not shoot, a state that does not end */
    if (!s->out && s->away >= 0 && s->away < 7 && s->out_time > longest[s->away]) longest[s->away] = s->out_time;
    if (!could || fired) wants = -1; else if (pulled && wants < 0) wants = now;
    if (wants >= 0 && now - wants > 1.0 + 1.0 / (double)pc_guns_rules()->w[s->weapon].tap_rate) { s_ck_stuck++; wants = -1; fprintf(stderr, "[guns-check] STUCK: a pull and no shot for a second, state %d\n", state); }
    if (state != state_was) { state_was = state; state_since = now; state_said = 0; }
    if (!s->out && !state_said && now - state_since > (s->away == PC_AWAY_CLIMB ? 25.0 : 12.0)) { state_said = 1; s_ck_stuck++; fprintf(stderr, "[guns-check] STUCK: the gun is away and the state is %d for %.0f s (reason %d)\n", state, now - state_since, s->away); }
    float d[3]; pcg_sub(d, s->cole, was); if (pcg_len(d) < 300.0f) gone += pcg_len(d); memcpy(was, s->cole, 12);
    if (now - said >= 10.0) {
        said = now;
        for (int f = 0; f < 2; f++) {
            uint64_t n_ = 0; for (int k = 0; k < 5; k++) n_ += far_n[f][k];
            const double q = n_ ? 100.0 / (double)n_ : 0;
            fprintf(stderr, "[guns-check] %s: the farthest %.0f m; of all, under 40 m %.0f%%, 60 m %.0f%%, 80 m %.0f%%, 120 m %.0f%%, farther %.0f%%\n", f ? "who he fights" : "people", (double)far_most[f] / 100, q * (double)far_n[f][0], q * (double)far_n[f][1], q * (double)far_n[f][2], q * (double)far_n[f][3], q * (double)far_n[f][4]);
        }
        fprintf(stderr, "[guns-check] %.0f s: %u frames (%u under 5 ms, %u over 30 ms), up to %u people; NOT FINITE %u, STUCK %u; longest away: melee %.1f climbing %.1f cutscene %.1f dead %.1f busy %.1f s; he went %.0f m, shots %u, dry pulls %u, targets gone in flight %u; round an edge %u, into his cover %u; with this frame's camera %u, the last one's %u\n", now, frames, fast, slow, people,
                s_ck_bad, s_ck_stuck, (double)longest[PC_AWAY_MELEE], (double)longest[PC_AWAY_CLIMB], (double)longest[PC_AWAY_CUTSCENE], (double)longest[PC_AWAY_DEAD], (double)longest[PC_AWAY_BUSY], (double)gone / 100, s->shot_count, s->dry_count, s_n_gone, s_sim.n_bent, s_sim.n_cover, s_n_late, s_n_direct);
    }
}

static void frame(uint32_t c)
{
    int weapon, bullet;
    pc_guns_chosen(&weapon, &bullet);
    if (weapon == PC_GUN_AMP || !fn(FN_RAY) || !fn(FN_HIT) || !fn(FN_VIEW) || !fn(FN_VIEW_POINT) || !fn(FN_SKILL) || !fn(FN_GRINDING)) { off(); return; }
    const pcg_rules* rules = pc_guns_rules();
    const pcg_weapon* w = &rules->w[weapon];
    pc_guns_state* s = &s_st;
    float dt = RF(CLOCK + 8u); if (!(dt > 0.0f && dt < 1.0f)) dt = 0.0f;
    if (dt > 0.25f) dt = 0.25f;
    if (!s->frame) { pcg_sim_reset(&s_sim); pcg_trigger_reset(&s_trigger); }
    s->frame++; if (!s->frame) s->frame = 1;
    s->time += (double)dt; s->dt = dt;
    const double now = s->time;
    if (s->weapon != weapon) { pcg_trigger_reset(&s_trigger); s_wait.n = 0; s_load.on = 0; s_out_since = now; }
    s->weapon = weapon; s->bullet = bullet; s->shot_body = w->kick_body; s->kick_series = w->kick_series; s->kick_back = w->kick_back;

    /* Cole */
    float at[3], row[3], v[3];
    if (!place_of(c + O_PLACE, at) || !place_of(c + O_WORLD, row)) { off(); return; }
    const float yaw = fabsf(row[0]) + fabsf(row[1]) > 1e-4f ? atan2f(row[1], row[0]) : 0.0f;
    const uint32_t gun = call_r3(FN_SKILL, R32(c + C_SKILLS), 406u);
    const int state = ok(gun, 0x1180u) ? (int32_t)R32(gun + 0x724u) : -1; s_state = state; s_skill = gun;
    if (logs() && gun >= IMAGE_END && ok(gun, 0x1180u)) {   /* the case that took the gun away until 2026-12-23, to see that it does come */
        static uint32_t said_of; const unsigned m = g_ppu_st_pmap[gun >> 12], e = g_ppu_st_pmap[(gun + 0x117Fu) >> 12];
        if ((m != 1u || e != 1u) && said_of != gun) { said_of = gun; fprintf(stderr, "[guns] his gun skill %08X lies on a page with a lock (marks %u, %u): it counts\n", gun, m, e); }
    }
    s->grinding = (state == 13 || state == 14) && (call_r3(FN_GRINDING, c, 0) & 0xFFu) != 0;
    s->balancing = (state == 13 || state == 14) && !s->grinding && on_feet(gun);
    s->in_air = !s->grinding && !s->balancing && R32(c + C_GROUND) == 0u;
    if (!place_of(c + COLE_SPEED, v)) v[0] = v[1] = v[2] = 0.0f;
    s->speed = pcg_clamp(sqrtf(v[0] * v[0] + v[1] * v[1]), 0.0f, 20000.0f);
    memcpy(s->cole, at, 12); s->cole_yaw = yaw * 57.29578f;
    s_past[s->frame & 31u].frame = s->frame; memcpy(s_past[s->frame & 31u].at, at, 12); s_past[s->frame & 31u].yaw = yaw;
    s_riding = s->grinding;

    const int why = away(c, ok(gun, 0x1180u) ? gun : 0u, s->grinding, s->balancing, state, now);
    s->amp = pc_fp_amp(c) == 2;
    if (why != s_why) { s_why = why; s_why_since = now; }
    if (why) { s->away = why; s_back_at = now + (double)kBackAfter[why]; }
    const int out = !why && now >= s_back_at;
    if (out != s->out) {
        static const char* const kWhy[] = { "-", "melee", "climbing", "cutscene", "dead", "menu", "busy" };
        if (logs()) fprintf(stderr, "[guns] %s (%s, state %d on %d, health %.0f, off %d)\n", out ? "out again" : "put away", kWhy[s->away], state, state == 13 || state == 14 ? class_at(R32(gun + GUN_ON)) : 0, (double)RF(c + C_HP), vm_base[c + O_OFF]);
        s->out = out; s_out_since = now;
    }
    if (out) s->away = PC_AWAY_NO;
    {   /* out for 6 s and never posed with it: a rig that is none of his two (a mod's): the game's own pose, no gun to see */
        static double since; static uint32_t times; static int said;
        const uint32_t t = pc_gun_model_times();
        if (!out || t != times || now < since) { times = t; since = now; }
        else if (!said && now - since > 6.0) { said = 1; fprintf(stderr, "[gun-pose] his rig is not known (or PS3_NATIVE_ANIM=0): the game's own pose, no gun to see\n"); }
    }
    const int aiming = out && ok(gun, 0x1180u) && (int32_t)R32(gun + 0xBD8u) != -1;
    const int let_go = s->aiming && !aiming && out;      /* L1 is up again */
    if (aiming != s->aiming) { s->aiming = aiming; s_aim_since = now; }
    s->out_time = (float)(now - s_out_since); s->aim_time = (float)(now - s_aim_since);
    /* away for a moment (a swing, the time until it is back, the start of a vault): a pull is the gun's and waits. An edge he stays on: after
     * that moment the trigger is the game's again */
    const double so_long = now - s_why_since;
    const int soon = !out && (why == PC_AWAY_NO || why == PC_AWAY_MELEE || (why == PC_AWAY_BUSY && so_long < 1.0) || (why == PC_AWAY_CLIMB && so_long < 0.35));
    pc_guns_live(out ? 1 : soon ? 2 : 0, s->in_air);

    seen_by cam; int cam_is; memset(&cam, 0, sizeof cam);
    {   /* the camera: the last frame's (this frame's comes after him, see pc_guns_game_view) */
        const int is = camera_now(&cam);
        if (!is) memset(s->cam_ahead, 0, 12);
        else {
            memcpy(s->cam_ahead, cam.ahead, 12); memcpy(s->cam_up, cam.up, 12); memcpy(s->cam_eye, cam.eye, 12); memcpy(s->cam_tan, cam.tan, 8);
            for (int k = 0; k < 3; k++) s->cam_right[k] = -cam.left[k];
            places_check(&cam, s->frame - 1u);
            if (ring_on()) ring_look(&cam, s->frame - 1u, now - (double)dt);
        }
        cam_is = is;
    }
    {   /* the scope, while the aim camera is there to show it. Aimed out of a jump that camera first has to come round him: until his back is
         * out of the middle the picture stays wide, half a second at most */
        int past = 1;
        if (cam_is && s_scope <= 0.0f && s->aim_time < 0.5f) {
            const uint32_t was = (s->frame - 1u) & 31u; float o[3]; pcg_sub(o, cam.eye, s_past[was].frame == s->frame - 1u ? s_past[was].at : at); o[2] -= (float)SHOULDER;
            past = pcg_dot(o, cam.ahead) >= 0.0f || fabsf(pcg_dot(o, cam.left)) >= 62.0f;
        }
        s->zoom = pcg_scope_step(&s_scope, w, aiming && past && s->frame - s_zoom_asked <= 4u, (double)dt);
        s->scoped = s_scope > 0.6f;
    }
    /* the point under the reticle */
    pcg_aim aim; memset(&aim, 0, sizeof aim);
    float eye[3] = { 0, 0, 0 };
    const float shoulder[3] = { at[0], at[1], at[2] + (s->grinding ? 105.0f : (float)SHOULDER) };        /* (riding he is down on his knees) */
    int seen = 0;
    if (out) seen = under_ring(c, w, yaw, &aim, eye);
    if (seen) {
        memcpy(s->reticle, aim.aim, 12); s->reticle_hit = aim.hits;
        float d[3]; pcg_sub(d, aim.aim, shoulder);
        pcg_unit(d, aim.ahead);
        float y = atan2f(d[1], d[0]) - yaw; y = remainderf(y, 6.2831853f);
        s->aim_yaw = pcg_clamp(y * 57.29578f, -180, 180);
        s->aim_pitch = pcg_clamp(asinf(pcg_clamp(d[2], -1, 1)) * 57.29578f, -89, 89);
    } else { s->aim_yaw = s->aim_pitch = 0.0f; s->reticle_hit = 0; pcg_mad(s->reticle, shoulder, (const float[3]){ cosf(yaw), sinf(yaw), 0 }, 1000.0f); }

    if (ring_on()) {
        int way = 0;
        if (seen && aiming) {
            pcg_aim a = aim; barrel(at, yaw, shoulder, &a); a.has_eyes = 1;
            const uint32_t b = s_sim.n_bent, k = s_sim.n_cover; pcg_hit h; pcg_way y; memset(&h, 0, sizeof h); pcg_trace(&s_sim, &kWorld, &a, w->range, &h, &y);
            s_sim.n_bent = b; s_sim.n_cover = k; way = y.bent ? 1 : y.cover ? 2 : 0;
        }
        g_pc_guns_way = way;
    }

    /* the bullets that fly, then the new ones */
    pcg_foe foe[PCG_FOES];
    const int need = pcg_busy(&s_sim) || aiming;
    pcg_begin(&s_sim, now, foe, need ? pc_guns_people(at, 0, foe, PCG_FOES) : 0);
    int pulls = 0; const int held = pc_guns_trigger(&pulls);
    const float cost = w->energy * rules->b[bullet].energy, top = RF(c + COLE_ENERGY_MAX);
    float energy = RF(c + COLE_ENERGY); if (!isfinite(energy)) energy = 0.0f;
    /* the draw takes 0.32 s: no shot from the belt; and the camera has to be there (pcg_come_step). A pull waits. Whoever lets go of L1 before
     * that gets the shot at that moment: a quick tap is never lost */
    const float drawn = s->weapon == PC_GUN_M16HZ || s->weapon == PC_GUN_BOLTACTION ? 0.36f : 0.28f; const int up = aiming && s->out_time > drawn;
    float seen_from[3] = { 1e9f, 0, 0 };
    if (cam_is) {
        const uint32_t was = (s->frame - 1u) & 31u; float v_[3]; const float* him = s_past[was].frame == s->frame - 1u ? s_past[was].at : at;
        pcg_sub(v_, cam.eye, him); v_[2] -= (float)SHOULDER;
        seen_from[0] = pcg_dot(v_, cam.ahead); seen_from[1] = pcg_dot(v_, cam.left); seen_from[2] = pcg_dot(v_, cam.up);
    }
    const float far_cm = seen && cam_is ? pcg_clamp(pcg_apart(cam.eye, aim.aim), 150.0f, 1.0e6f) : 1000.0f;
    const int there = pcg_come_step(&s_come, now, (double)dt, up, seen_from, cam_is ? 640.0f / cam.tan[0] / far_cm : 0.0f) || g_pc_guns_test_old;
    const int can = seen && dt > 0.0f && ((up && there) || (let_go && s_wait.n && s->out_time > drawn));
    if (ring_on()) {
        static double from = -1; static int lines; const double a = now - s_aim_since;
        if (aiming && a < 0.0001) { from = now; lines++; }
        if (from >= 0 && aiming && a < 0.7 && lines <= 24) fprintf(stderr, "[guns-swing] %d t %.4f from %.1f %.1f %.1f tan %.4f yaw %.4f pitch %.4f rest %.1f there %d at %.0f\n", lines, a, (double)seen_from[0], (double)seen_from[1], (double)seen_from[2],
            (double)cam.tan[1], (double)atan2f(cam.ahead[1], cam.ahead[0]), (double)asinf(pcg_clamp(cam.ahead[2], -1, 1)), (double)s_come.rest, s_come.there, (double)far_cm);
    }
    if (pulls > 0 && !can && s_waited_from < 0) s_waited_from = now;
    pulls = pcg_wait_step(&s_wait, now, pulls, can, out || soon);
    /* (a frame of no time, a pause: nothing happens, and nothing is forgotten) */
    const int n = dt > 0.0f ? pcg_trigger_step(&s_trigger, w, now, (double)dt, pulls, held, can) : 0;
    float load = dt > 0.0f ? pcg_load_step(&s_load, w, now, pulls, held, can) : 0.0f;
    s->charge = s_load.level;
    int all = n;
    if (load > 0.0f) { load = pcg_afford(w, load, energy); if (load > 0.0f) all++; else s->dry_count++; }
    for (int i = 0; i < all; i++) {
        const float loaded = load > 0.0f && !i ? load : 0.0f, takes = loaded > 0.0f ? pcg_clamp(pcg_cost(w, &rules->b[bullet], loaded), 0, energy) : cost;      /* (the loaded one goes first: it was let go before the next pull) */
        if (energy < takes) { s->dry_count++; s_trigger.left = 0; break; }
        energy = energy > takes ? energy - takes : 0.0f; WF(c + COLE_ENERGY, energy);
        const float off_ = s->grinding || s->in_air ? 1.0f : pcg_clamp(s->speed / 700.0f, 0.0f, 1.0f);
        const double when = loaded > 0.0f ? now : s_trigger.last - (double)(all - 1 - i) / (double)w->rate, then = when > now ? now : when < now - (double)dt ? now - (double)dt : when;
        s_due.wide = w->spread + (w->spread_move - w->spread) * off_; s_due.weapon = weapon; s_due.bullet = bullet; s_due.waited = s_waited_from >= 0 ? (float)(now - s_waited_from) : 0;
        if (s_due.n < 8) { s_due.load[s_due.n] = loaded; s_due.at[s_due.n++] = then; }
        if (loaded > 0.0f && !n) s_trigger.last = now;
        s->shot_count++; s_shot_at = then; s->shot_strength = loaded > 0.0f ? w->kick + (1.0f - w->kick) * loaded : w->kick;
    }
    if (s_due.n && (g_pc_guns_test_old || !(place_counts(0) || place_counts(1)))) shoot(c, 0);      /* else when the camera has moved */
    if (can) s_waited_from = -1;
    if (need) pcg_step(&s_sim, &kWorld, rules);
    s->shot_age = s->shot_count ? pcg_clamp((float)(now - s_shot_at), 0, 1e9f) : 1e9f;
    s->refire = pcg_clamp(s->shot_age * w->tap_rate, 0, 1);
    s->energy = top > 0.0f ? pcg_clamp(energy / top, 0, 1) : 0.0f;
    pc_guns_publish(s, s_sim.shot, s_sim.n_shot);
    check(c, s, state, pulls > 0, n, can && energy >= cost);
    if (logs()) {
        static double said; static uint32_t frames; frames++;
        if (now - said >= 5.0) {
            fprintf(stderr, "[guns] %.0f s: %s%s%s state %d, %u shots, hits %u, defeated zap %u pinball %u tripwire %u (riding %u), bounces %u (to an enemy %u), shocks %u, rays %.1f a frame, enemies %d; by gun %u %u %u %u, jumps %u, bursts %u, dragged %u (stopped %u), through %u\n", now, out ? "out" : "away",
                    aiming ? " aiming" : "", s->grinding ? " riding" : s->balancing ? " on a wire" : "", state, s->shot_count, s_sim.n_hit, s_down_by[0], s_down_by[1], s_down_by[2], s_down_riding, s_sim.n_bounce, s_sim.n_sought, s_sim.n_shock, (double)s_n_ray / (double)frames, s_sim.n_foe, s_down_gun[1], s_down_gun[2], s_down_gun[3], s_down_gun[4], s_sim.n_link, s_sim.n_burst, s_n_drag, s_n_drag_stop, s_sim.n_through);
            said = now; frames = 0; s_n_ray = 0;
        }
    }
}
/* The world is emptied: a load, a respawn. Cole's object may keep its address, so that says nothing. Every way of it goes through 0x0037A08C
 * (modes 0 to 3), which calls 0x00279BFC; event 88 comes for modes 1 and 3 only, not for a loaded game. Any thread: the guns' own things go
 * at Cole's next update, for everybody who reads they are gone now */
static int clock_stands(void) { return vm_base && !(RF(CLOCK + 8u) > 0.0f); }
void pc_guns_game_new_world(void)
{
    if (!pc_guns_on()) return;
    __atomic_store_n(&s_new_world, 1, __ATOMIC_RELEASE);
    pc_guns_forget();
}
static void new_world(void)
{
    int balls = 0, mines = 0, fences = 0;
    for (int i = 0; i < PCG_BALLS; i++) balls += s_sim.ball[i].live != 0;
    for (int i = 0; i < PCG_MINES; i++) mines += s_sim.mine[i].live != 0;
    for (int i = 0; i < PCG_FENCES; i++) fences += s_sim.fence[i].live != 0;
    fprintf(stderr, "[guns] a new world: %d shots, %d balls, %d ends, %d fences, %d blows and %d waiting shots of the old one are gone\n", s_sim.n_shot, balls, mines, fences, s_sim.n_late, s_due.n);
    pcg_sim_reset(&s_sim); pcg_trigger_reset(&s_trigger); s_part_of = 0; s_due.n = 0; memset(&s_come, 0, sizeof s_come); s_load.on = 0; s_scope = 0;
}
#include "pc_hits_game.inc"
static void hits_tick(struct ppu_context* ctx, uint32_t cole)
{
    if (__builtin_expect(!pc_hits_wanted(), 1)) { s_hq.n = 0; return; }
    if (s_ctx || !ok(cole, 0x2600u) || R32(cole) != VT_COLE) return;
    const uint32_t was = s_cole, met = s_met, met_shape = s_met_shape;
    s_ctx = ctx; s_cole = cole;
    hits_frame(cole);
    s_ctx = 0; s_cole = was; s_met = met; s_met_shape = met_shape;
}
void pc_guns_game_frame(struct ppu_context* ctx, uint32_t cole)
{
    hits_tick(ctx, cole);
    if (__builtin_expect(!pc_guns_on(), 1)) return;
    if (s_ctx || !ok(cole, 0x2600u) || R32(cole) != VT_COLE) return;       /* (never inside itself) */
    if (!s_cole) pc_guns_clock(clock_stands);
    if (__atomic_exchange_n(&s_new_world, 0, __ATOMIC_ACQ_REL) || (s_cole && s_cole != cole)) new_world();
    s_ctx = ctx; s_cole = cole;
    if (s_due.n) shoot(cole, 0);                         /* (the camera did not come in that frame) */
    if (s_sim.n_late) { s_landing = 1; pcg_land(&s_sim, &kWorld); s_landing = 0; }
    pc_guns_test_frame(cole, &s_st);
    frame(cole);
    s_ctx = 0;
}

/* ---- the probe: what the game's own shots do (PS3_PC_GUNS_PROBE=1) ------------------------------------------------------------------ */
static int probe(void) { static int on = -1; if (on < 0) { const char* e = getenv("PS3_PC_GUNS_PROBE"); on = e && *e == '1'; } return on; }
void pc_guns_game_damage(uint32_t victim, uint32_t d)
{
    static int said;
    if (!probe() || said >= 60 || !ok(d, 0xB0)) return;
    said++;
    char l[700]; int n = snprintf(l, sizeof l, "[guns-probe] damage to class %d %08X hp %.0f:", class_at(victim), victim, (double)RF(victim + C_HP));
    for (uint32_t o = 0x20; o < 0x60; o += 4) n += snprintf(l + n, sizeof l - (size_t)n, o % 16 ? " %.0f" : " | %.0f", (double)RF(d + o));
    (void)n;
    fprintf(stderr, "%s\n[guns-probe]   +60:", l);
    for (uint32_t o = 0x60; o < 0xB0; o += 4) fprintf(stderr, " %08X", R32(d + o));
    fprintf(stderr, " | points %g, source class %d\n", (double)RF(d + 0x7Cu), class_at(R32(d + 0x64u)));
    const int from = class_at(R32(d + 0x64u));
    if (from >= 52 && from <= 58 && R32(d + 0x78u) && s_type != R32(d + 0x78u)) { s_type = R32(d + 0x78u); fprintf(stderr, "[guns-probe] our hits have its type bits from now on: %08X\n", s_type); }
}
/* every hit that counted, of Cole's and of anything he sent off (the source is then the shot): the game's own bolt beside ours */
static void thing_probe(uint32_t victim, uint32_t d)
{
    static uint32_t lines;
    if (lines >= 400 || !ok(d, 0xA0)) return;
    const uint32_t from = R32(d + 0x64u); const int cls = class_at(from);
    if (from != s_cole && !(cls >= 52 && cls <= 58)) return;
    lines++;
    char l[500]; int n = snprintf(l, sizeof l, "[guns-probe] event 11: class %d %08X, source %s class %d, mask %06X, shape's %06X |", class_at(victim), victim, s_sending ? "OURS" : "the game's", cls, object_mask(victim), shape_mask(R32(d + 0x70u)));
    for (uint32_t o = 0x20; o < 0x60; o += 4) if (o % 16 != 12) n += snprintf(l + n, sizeof l - (size_t)n, " %.0f", (double)RF(d + o));
    n += snprintf(l + n, sizeof l - (size_t)n, " |");
    for (uint32_t o = 0x60; o < 0x98; o += 4) n += snprintf(l + n, sizeof l - (size_t)n, " %08X", R32(d + o));
    fprintf(stderr, "%s\n", l);
}
void pc_guns_game_event(struct ppu_context* ctx, uint32_t event, uint32_t a0, uint32_t a1)
{
    (void)ctx;
    hits_event(event, a0);
    if (!pc_guns_on()) return;
    if (event == 88) pc_guns_game_new_world();
    if (event == 11) { if (s_thing && a0 == s_thing) s_thing_counts++; if (probe()) thing_probe(a0, a1); }
    if (event == 80 && s_st.out && s_st.aiming) {
        static uint32_t n;                               /* it should never */
        if (n++ < 20) fprintf(stderr, "[guns] the game fired power %d itself while a gun is aimed\n", (int)a0);
    }
    if (probe() && (event == 80 || event == 81 || event == 82 || event == 12 || (event >= 67 && event <= 69))) fprintf(stderr, "[guns-probe] event %u: %08X %08X\n", event, a0, a1);
}
