/* Scene nodes: their fields, their matrices and their motion (shared by scene_nodes.cpp and models.cpp). */
#pragma once
#include "trig.h"
#include "game_functions.h"

namespace game {

/* ---- a scene node's fields ---- */
struct Node {
    Addr at;
    Addr pivotData() const { return load32(at + 0x14); }        /* +0x70 the pivot, +0x80 its place in the parent */
    Addr parent() const { return load32(at + 0x1C); }
    int32_t parentJoint() const { return (int32_t)load32(at + 0x60); }
    bool attached() const { return load8(at + 0x64) != 0; }
    Vec scale() const { return loadVec(at + 0x70); }
    Vec rotation() const { return loadVec(at + 0x80); }
    Vec offset() const { return loadVec(at + 0x90); }
    Addr world() const { return at + 0xB0; }
    Addr body() const { return load32(at + 0xF4); }             /* the body that moves it, or 0 */

    /* the matrix of the parent's joint the node hangs on (joint -1 = the parent itself), or 0 */
    Addr parentJointMatrix() const
    {
        if (!attached()) return 0;
        const Addr p = parent();
        if (!p) return 0;
        return load32(p + 0xF8) + ((uint32_t)(parentJoint() + 1) << 6);
    }
    Mat4 parentSpace() const { const Addr m = parentJointMatrix(); return m ? loadMat4(m) : identity(); }
    /* the node's place relative to its parent's joint (w as the game leaves it: the offset's) */
    Vec placeInParent() const { return add(offset(), w0(loadVec(pivotData() + 0x80))); }
};

/* virtual methods of a node, by their place in the table */
enum { kGetType = 0x10, kGetLocalMatrix = 0x54, kGetMotion = 0x64 };
/* the usual ones, called directly: the plain node's getLocalMatrix and getMotion, the skinned model's getMotion */
enum : uint32_t { kLocalMatrixCode = 0x004ABB84, kNodeMotionCode = 0x004ABA38, kSkinnedMotionCode = 0x0032D84C };

static const Addr kFrameClock = 0x00A2C500;                     /* +8: the frame's length in seconds */

/* ---- matrices ---- */
PC_INLINE Mat4 plainLocalMatrix(Node n)
{
    Mat4 m = rotationScale(n.rotation(), n.scale());
    const Addr pivot = n.pivotData();
    const Vec turned = rotate(m, negate(loadVec(pivot + 0x70)));
    m.pos = w1(add(add(turned, loadVec(pivot + 0x80)), n.offset()));
    return m;
}

PC_INLINE Mat4 localMatrix(ppu_context* c, Node n, uint32_t returnAddress)
{
    const Method m = method(n.at, kGetLocalMatrix);
    if (__builtin_expect(m.code == kLocalMatrixCode, 1)) return plainLocalMatrix(n);
    StackFrame f(c, 64);
    c->gpr[3] = f.room();
    c->gpr[4] = n.at;
    call(c, m, returnAddress);
    return loadMat4(f.room());
}

PC_INLINE Mat4 worldMatrix(ppu_context* c, Node n, uint32_t returnAddress)
{
    const Mat4 local = localMatrix(c, n, returnAddress);
    const Addr joint = n.parentJointMatrix();
    return joint ? compose(loadMat4(joint), local) : local;
}

/* nodes of these kinds keep their world matrix up to date; the others compute it when asked */
PC_INLINE bool keepsWorldMatrix(ppu_context* c, Node n, uint32_t returnAddress)
{
    c->gpr[3] = n.at;
    call(c, method(n.at, kGetType), returnAddress);
    const int32_t kind = (int32_t)load32((Addr)c->gpr[3] + 4);
    return kind > 4 && kind <= 0xD9;
}

/* ---- motion ----
 * The motion of a body is a matrix too: the turning (each axis' velocity, a skew matrix) and the velocity of the
 * space's origin, so that motion * point = the velocity of that point. */
PC_INLINE Mat4 bodyMotion(Addr body)
{
    const Node n = Node{load32(body + 4)};
    const Vec spin = loadVec(body + 0x20), velocity = w1(loadVec(body + 0x10));
    /* spin x axis: the columns of the skew matrix */
    const Vec sx = lane<0>(spin), sy = lane<1>(spin), sz = lane<2>(spin);
    const Vec zeroes = zero(), nx = negate(sx), ny = negate(sy), nz = negate(sz);
    Mat4 turn;
    turn.x = _mm_movelh_ps(_mm_unpacklo_ps(zeroes, sz), _mm_unpacklo_ps(ny, zeroes));      /*   0  sz -sy */
    turn.y = _mm_movelh_ps(_mm_unpacklo_ps(nz, zeroes), _mm_unpacklo_ps(sx, zeroes));      /* -sz   0  sx */
    turn.z = _mm_movelh_ps(_mm_unpacklo_ps(sy, nx), zeroes);                               /*  sy -sx   0 */
    turn.pos = velocity;
    const Addr joint = n.parentJointMatrix();
    Mat4 m;
    if (!joint) {                                              /* not attached: the parent space is the world */
        m = turn;
        m.pos = add(rotate(turn, negate(n.placeInParent())), velocity);
        return m;
    }
    const Mat4 parent = loadMat4(joint);
    Mat4 at = parent;                                          /* the parent's axes at the body's place */
    at.pos = transform(parent, n.placeInParent());
    const Mat4 inParent = compose(turn, inverse(at));
    m.x = rotate(parent, inParent.x);
    m.y = rotate(parent, inParent.y);
    m.z = rotate(parent, inParent.z);
    m.pos = add(rotate(parent, inParent.pos), _mm_setr_ps(0, 0, 0, 1));
    return m;
}

Mat4 skinnedJointMotion(ppu_context* c, Node n, int32_t joint);     /* models.cpp */
Mat4 nodeMotion(ppu_context* c, Node n);                            /* scene_nodes.cpp, as all below */
Vec nodeVelocity(ppu_context* c, Node n);                           /* of its place */
Mat4 nodeMotionAt(ppu_context* c, Node n, int32_t joint);           /* a joint's (-1: the node's), by the node's own method */
Mat4 nodeRotation(ppu_context* c, Node n);                          /* its world matrix without scale and place */
Vec nodePointToWorld(ppu_context* c, Node n, Vec point);            /* (no node: the point) */
PC_INLINE Vec nodePlace(Node n)                                     /* 0x4AAF28 */
{
    const Addr joint = n.parentJointMatrix();
    const Vec place = n.placeInParent();
    return joint ? transform(loadMat4(joint), place) : place;
}

}   /* namespace game */
