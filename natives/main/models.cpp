/* Skinned models: the palette (one matrix per bone, as the shaders read it) and what is computed from it.
 *
 * A model keeps two palettes, this frame's and the last one's, each with the model's world matrix of that time.
 * A bone of a palette is three rows of four: the matrix' x, y and z of every axis, then of the position. */
#include "scene_nodes.h"
#include "nan_check.h"

namespace game {

PC_INLINE Mat4 loadBone(Addr bones, int32_t joint)
{
    const Addr a = bones + (uint32_t)joint * 48u;
    Mat4 m = Mat4{loadVec(a), loadVec(a + 16), loadVec(a + 32), _mm_setr_ps(0, 0, 0, 1)};
    _MM_TRANSPOSE4_PS(m.x, m.y, m.z, m.pos);
    return m;
}

/* one of a skinned model's two palettes */
struct Palette {
    Addr at;
    Mat4 root() const { return loadMat4(at); }
    Addr serial() const { return at + 0x40; }                   /* the node's transform serial; -1 = never filled */
    Addr time() const { return at + 0x44; }                     /* the game clock's ticks */
    Addr bones() const { return load32(at + 0x48); }
    Mat4 bone(int32_t joint) const { return loadBone(bones(), joint); }
};
PC_INLINE int32_t currentPalette(Addr model) { return (int8_t)load8(model + 0x11E); }
PC_INLINE Palette palette(Addr model, int32_t which) { return Palette{model + 0x1F0 + (uint32_t)which * 96u}; }

static const Addr kTicks = 0x00A2C504;                          /* the game clock, 1440 ticks a second */
static const float kSecondsPerTick = 0.000694444461f;

/* how a joint moves: the model's own motion and the joint's way between the two palettes */
Mat4 skinnedJointMotion(ppu_context* c, Node n, int32_t joint)
{
    if (joint == -1) return nodeMotion(c, n);
    const int32_t which = currentPalette(n.at);
    const Palette now = palette(n.at, which), then = palette(n.at, 1 - which);
    const Mat4 none = Mat4{zero(), zero(), zero(), zero()};
    if (load32(then.serial()) == 0xFFFFFFFFu) return none;
    const float seconds = (float)(int32_t)(load32(now.time()) - load32(then.time())) * kSecondsPerTick;
    if (seconds < 9.99999975e-05f) return none;

    const Addr skeleton = load32(load32(n.at + 0x190) + 0x614);
    const Mat4 fromRest = inverse(loadBone(load32(load32(skeleton + 0x14) + 0x24), joint));
    const Mat4 jointNow = compose(now.bone(joint), fromRest), jointThen = compose(then.bone(joint), fromRest);
    const Mat4 a = compose(inverse(now.root()), jointNow), b = compose(inverse(then.root()), jointThen);   /* in the model's space */
    const Vec rate = splat(1.0f / seconds);
    const Mat4 change = Mat4{w0(mul(sub(a.x, b.x), rate)), w0(mul(sub(a.y, b.y), rate)), w0(mul(sub(a.z, b.z), rate)), w1(mul(sub(a.pos, b.pos), rate))};
    Mat4 world = loadMat4(n.world());
    world.pos = _mm_setr_ps(0, 0, 0, 1);
    const Mat4 own = compose(world, compose(change, inverse(jointNow))), whole = nodeMotion(c, n);
    return Mat4{add(own.x, whole.x), add(own.y, whole.y), add(own.z, whole.z), add(own.pos, whole.pos)};
}

/* Moves the whole palette to where the model is now, without a new pose. flags: 1 = in place (not the other
 * palette), 2 = the skinned models hanging on it too */
static void movePalette(ppu_context* c, Addr model, uint32_t flags)
{
    const Palette from = palette(model, currentPalette(model));
    Palette to = from;
    if (!(flags & 1)) {
        const int32_t other = (int8_t)(1 - currentPalette(model));
        store8(model + 0x11E, (uint8_t)other);
        to = palette(model, other);
        store32(load32(model + 0x128) + 4, to.bones());
    }
    const Mat4 old = from.root(), world = loadMat4(model + 0xB0);
    store32(to.serial(), load32(model + 0xF0));
    store32(to.time(), load32(kTicks));
    storeMat4(to.at, world);

    const Mat4 m = compose(world, inverseAxes(old));
    const Addr skeleton = load32(load32(model + 0x14) + 0x110);
    const int32_t bones = skeleton ? (int16_t)(load32(skeleton) & 0xFFFFu) : 0;
    /* row by row: new x = m.x.x * x + m.y.x * y + m.z.x * z, with the position taken relative to the old root */
    const Vec xx = lane<0>(m.x), xy = lane<0>(m.y), xz = lane<0>(m.z), yx = lane<1>(m.x), yy = lane<1>(m.y), yz = lane<1>(m.z),
              zx = lane<2>(m.x), zy = lane<2>(m.y), zz = lane<2>(m.z), none = zero();
    const Vec oldX = _mm_insert_ps(none, old.pos, 0x30), oldY = _mm_insert_ps(none, old.pos, 0x70), oldZ = _mm_insert_ps(none, old.pos, 0xB0);
    const Vec newX = _mm_insert_ps(none, m.pos, 0x30), newY = _mm_insert_ps(none, m.pos, 0x70), newZ = _mm_insert_ps(none, m.pos, 0xB0);
    Addr in = from.bones(), out = to.bones();
    for (int32_t i = 0; i < bones; i++, in += 48, out += 48) {
        const Vec x = sub(loadVec(in), oldX), y = sub(loadVec(in + 16), oldY), z = sub(loadVec(in + 32), oldZ);
        storeVec(out, add(mulAdd(z, xz, mulAdd(y, xy, mul(x, xx))), newX));
        storeVec(out + 16, add(mulAdd(z, yz, mulAdd(y, yy, mul(x, yx))), newY));
        storeVec(out + 32, add(mulAdd(z, zz, mulAdd(y, zy, mul(x, zx))), newZ));
    }
    /* the floats written (the palette's serial, ticks and bone pointer are integers: main_thread.cpp's NAN_OWN) */
    nanFloats(0, "model_move_palette", "palette root matrix", to.at, 16);
    if (bones > 0) nanFloats(0, "model_move_palette", "palette bones", to.bones(), 12u * (uint32_t)bones);
    if (!(flags & 2)) return;
    for (Addr child = load32(model + 0x110); child; child = load32(child + 0x20)) {
        c->gpr[3] = child;
        call(c, method(child, kGetType), 0x0032C32C);
        const int32_t kind = (int32_t)load32((Addr)c->gpr[3] + 4);
        if (kind > 5 && kind <= 0xAA) movePalette(c, child, flags);
    }
}

/* ---- the game's functions ---- */

/* 0x32D84C a skinned model's getMotion(out, model, joint) */
void model_get_motion(ppu_context* c)
{
    const Addr out = argInt(c, 3);
    storeMat4(out, skinnedJointMotion(c, Node{argInt(c, 4)}, (int32_t)argInt(c, 5)));
    returnAddr(c, out);
}
/* 0x32BF14 the palette follows the model (model, flags) */
void model_move_palette(ppu_context* c) { movePalette(c, argInt(c, 3), argInt(c, 4)); }

/* 0x662EF0 the matrix a mesh part is drawn with: its bone's, its instance's, and the part's own centre and
 * scale (its vertices are stored as 16-bit fractions) (out, instance, part) */
void mesh_part_matrix(ppu_context* c)
{
    const Addr out = argInt(c, 3), instance = argInt(c, 4), part = argInt(c, 5);
    const uint32_t which = load32(part + 8);                    /* two 16-bit numbers: the bone, the instance matrix */
    const Addr base = load32(instance + 0x1C) + (which & 0xFFFFu) * 64u;
    const Mat4 m = compose(loadMat4(base), loadBone(load32(load32(instance + 0x30) + 8), (int32_t)(which >> 16)));
    const Addr mesh = load32(part + 4) & ~15u;
    const Vec centre = _mm_setr_ps(loadFloat(mesh + 0x28), loadFloat(mesh + 0x2C), loadFloat(mesh + 0x30), 0);
    const Vec size = splat(loadFloat(mesh + 0x34) * 1.00004995f);
    storeMat4(out, Mat4{mul(m.x, size), mul(m.y, size), mul(m.z, size), w1(transform(m, centre))});
    returnAddr(c, out);
}

}   /* namespace game */
