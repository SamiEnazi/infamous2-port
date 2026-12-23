/* The glow in front of lamps: a small picture that faces the camera, for every lamp that looks at it.
 *
 * Of the several hundred lamps near the camera a handful glows at a time; most of the work is finding out which. */
#include "scene_nodes.h"
#include "trail.h"
#include "nan_check.h"

namespace game {

/* ---- a lamp: a scene node of the kinds 0xD2 (points) and 0xD3 (cones) ---- */
struct Lamp : Node {
    Addr next() const { return load32(at + 0x38); }
    Vec axis() const { return loadVec(world()); }
    Vec color() const { return loadVec(at + 0x100); }
    float pictureSize() const { return loadFloat(at + 0x110); }
    Vec cone() const { return loadVec(at + 0x120); }            /* the inner and the outer angle, in degrees */
    Vec range() const { return loadVec(at + 0x130); }           /* the distances where the glow begins to fade and where it is gone */
    float size() const { return loadFloat(at + 0x140); }
    float strength() const { return loadFloat(at + 0x144); }
    uint32_t hiddenIn() const { return load32(at + 0x148); }    /* a bit for each state of the world */
};
static const Addr kNodeLists = 0x00A94E80 + 0xA06C;             /* per kind of node 8 bytes: {first, last} */
static const Addr kWorldState = 0x00A2C7F8, kCamera = 0x00A3C830, kGcm = 0x00B77600, kTarget = 0x00A3C980;
static const Addr kGlowMaterials = 0x00A8EFD0 + 0xCC, kLampGrid = 0x00A6E1B0;
static const float kSmall = 9.99999975e-05f;

struct View {
    Vec eye, forward, origin;
    Mat4 toScreen;
    float perPixel;
};

PC_INLINE float clamp01(float f) { return f >= 1 ? 1 : f >= 0 ? f : 0; }
/* 0 at from, 1 at to; a step when the two are the same */
PC_INLINE float between01(float from, float to, float at)
{
    const float span = to - from;
    if (!(span < kSmall)) return (at - from) / span;
    return from >= at ? 0.0f : 1.0f;
}

/* does this lamp glow, and how */
static bool glowOf(Lamp lamp, const View& view, uint32_t worldState, Glow* g)
{
    if (!(lamp.strength() > 0)) return false;
    for (Addr a = lamp.at; a; a = load32(a + 0x1C))
        if (load8(a + 0x58)) return false;                      /* it, or what it hangs on, is hidden */
    if (worldState & 32 ? false : (lamp.hiddenIn() >> (worldState & 31)) & 1) return false;

    const Addr joint = lamp.parentJointMatrix();
    const Vec place = lamp.placeInParent(), pos = joint ? transform(loadMat4(joint), place) : place;
    const Vec toEye = sub(view.eye, pos), range = lamp.range();
    const Vec distance = safeLength3(toEye);
    const float fade = clamp01(1 - between01(first(range), first(lane<1>(range)), first(distance)));
    if (fade == 0) return false;
    if (first(dot3(negate(toEye), view.forward)) < 0) return false;      /* behind the camera */

    /* its place on the screen, 0..1, and how far it reaches over the edge */
    const Vec flat = transform4(view.toScreen, w1(sub(pos, view.origin))), p = mul(flat, reciprocal(lane<3>(flat)));
    const float x = first(p) * 0.5f + 0.5f, y = first(lane<1>(p)) * -0.5f + 0.5f;
    const float perDistance = 1 / (view.perPixel * first(distance)), radius = lamp.size() * 0.5f * perDistance;
    const float inX = __builtin_fmaxf(__builtin_fminf(x, 1 - radius), radius) - x, inY = __builtin_fmaxf(__builtin_fminf(y, 1 - radius), radius) - y;
    const float edge = clamp01(1 - first(safeLength3(_mm_setr_ps(inX, inY, 0, 0))) / (radius * 2));
    if (edge == 0) return false;

    /* the cone it shines in */
    static const float kDegree = 0.0174532924f;
    const Vec cone = lamp.cone();
    const float cosOuter = sinCos(first(lane<1>(cone)) * 0.5f * kDegree).c, cosInner = sinCos(first(cone) * 0.5f * kDegree).c;
    const float angle = first(dot3(normalize3(lamp.axis()), mul(toEye, reciprocal(distance))));
    const float inside = clamp01(between01(cosOuter, cosInner, angle));
    if (inside == 0) return false;

    g->lamp = lamp.at;
    g->ball = _mm_blend_ps(pos, splat(lamp.size()), 8);
    g->screen = _mm_setr_ps(x, y, y, y);
    g->size = lamp.pictureSize() * 0.5f * perDistance;
    g->color = mul(lamp.color(), splat(lamp.strength() * fade * inside * edge));
    return true;
}

/* the game's drawing of one: is it covered by something (two counted draws of a ball), then the picture */
static void drawGlow(ppu_context* c, const Glow& g, uint32_t toc)
{
    nanVec(0, "lamps_draw_glow", "glow ball (centre, radius)", g.ball);                /* (PS3_PC_MAIN2_NANCHECK: what the game is handed) */
    nanVec(0, "lamps_draw_glow", "glow picture place", g.screen);
    nanVec(0, "lamps_draw_glow", "glow colour", g.color);
    nanValue(0, "lamps_draw_glow", "glow size", g.size);
    const auto run = [&](uint32_t code, uint32_t lr) { call(c, Method{code, toc}, lr); };
    const auto marker = [&](uint32_t index, uint32_t lr) { c->gpr[3] = load32(kGcm); c->gpr[4] = 0xA74; c->gpr[5] = index; run(0x0054BB60, lr); };
    c->gpr[3] = load32(load32(kTarget) + 12);
    run(0x0021EDD8, 0x000D8068);
    c->gpr[3] = kLampGrid; c->gpr[4] = 0; returnVec(c, g.ball);
    run(0x0013A710, 0x000D807C);
    marker(0, 0x000D8090);
    c->gpr[3] = kLampGrid; c->gpr[4] = 1; returnVec(c, g.ball);
    run(0x0013A710, 0x000D80A4);
    marker(1, 0x000D80B8);
    c->gpr[3] = load32(load32(kTarget) + 12);
    run(0x0021EDB8, 0x000D80C8);
    c->gpr[3] = load32(kGcm);
    run(0x0054B220, 0x000D815C);
    c->gpr[3] = load32(kGlowMaterials); c->fpr[1] = g.size; returnVec(c, g.screen);
    _mm_storeu_si128((__m128i*)&c->vr[3], swapWords(_mm_castps_si128(g.color)));
    run(0x000ECF10, 0x000D8194);
}

GlowList* g_glowList;                                            /* the check: only say which ones glow */

/* 0xD7B08 (view) */
void lamps_draw_glow(ppu_context* c)
{
    static Trail<6, 11> trail;
    const Addr pass = argInt(c, 3) + 0xFD0, camera = load32(kCamera);
    const uint32_t toc = (uint32_t)c->gpr[2], worldState = load32(kWorldState);
    const auto state = [&](uint32_t method, uint32_t value, uint32_t code, uint32_t lr) {
        c->gpr[3] = load32(kGcm); c->gpr[4] = method; c->gpr[5] = value;
        call(c, Method{code, toc}, lr);
    };
    const bool ahead = mainThread(c);
    GlowList* const only = g_glowList;
    if (!only) {
        c->gpr[3] = pass;
        call(c, Method{0x0021EDD8, toc}, 0x000D7BDC);
        state(0x310, 1, 0x0054BB60, 0x000D7BF4);
        state(1, 1, 0x00548F10, 0x000D7C08);
    }
    View view;
    view.eye = loadVec(camera + 0xA0);
    view.forward = loadVec(camera + 0x70);
    view.origin = loadVec(camera + 0x170);
    view.toScreen = loadMat4(camera + 0x180);
    view.perPixel = loadFloat(camera + 0x2AC);
    for (uint32_t kind = 0xD2; kind <= 0xD3; kind++)
        for (Lamp lamp = {{load32(kNodeLists + kind * 8)}}; lamp.at; lamp = Lamp{{lamp.next()}}) {
            if (const Addr soon = ahead ? trail.visit(lamp.at) : 0) { prefetch(soon); prefetch(soon + 0x40); prefetch(soon + 0x140); }
            Glow g;
            if (!glowOf(lamp, view, worldState, &g)) continue;
            if (only) { if (only->count < GlowList::kRoom) only->glow[only->count++] = g; }
            else drawGlow(c, g, toc);
        }
    if (only) return;
    c->gpr[3] = pass;
    call(c, Method{0x0021EDB8, toc}, 0x000D81CC);
    state(0x310, 0, 0x0054BB60, 0x000D81E0);
}

}   /* namespace game */
