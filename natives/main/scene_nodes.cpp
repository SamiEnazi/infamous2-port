/* The scene graph's transforms: where a node is, how it moves, and the small integrator that moves attached bodies.
 *
 * A node may be attached to a joint of its parent. Its own place is a rotation, a scale and an offset relative
 * to that joint, taken around a pivot; its world matrix is kept in the node and recomputed when it changes. */
#include "scene_nodes.h"
#include "trail.h"

namespace game {

/* a node's motion: its body's and its parent's, added (a plain node has no joints) */
Mat4 nodeMotion(ppu_context* c, Node n)
{
    Mat4 m = Mat4{zero(), zero(), zero(), zero()};
    if (const Addr body = n.body()) m = bodyMotion(body);
    if (const Addr p = n.parent()) {
        const Method way = method(p, kGetMotion);
        Mat4 q;
        if (way.code == kNodeMotionCode) q = nodeMotion(c, Node{p});
        else if (way.code == kSkinnedMotionCode) q = skinnedJointMotion(c, Node{p}, n.parentJoint());
        else {
            StackFrame f(c, 64);
            c->gpr[3] = f.room();
            c->gpr[4] = p;
            c->gpr[5] = (uint64_t)(int64_t)n.parentJoint();
            call(c, way, 0x004ABB08);
            q = loadMat4(f.room());
        }
        m = Mat4{add(m.x, q.x), add(m.y, q.y), add(m.z, q.z), add(m.pos, q.pos)};
    }
    return m;
}
/* the same through the node's own method (joint -1 = the node itself) */
static Mat4 motionOf(ppu_context* c, Node n, uint32_t returnAddress, int32_t joint = -1)
{
    const Method way = method(n.at, kGetMotion);
    if (way.code == kNodeMotionCode) return nodeMotion(c, n);
    if (way.code == kSkinnedMotionCode) return skinnedJointMotion(c, n, joint);
    StackFrame f(c, 64);
    c->gpr[3] = f.room();
    c->gpr[4] = n.at;
    c->gpr[5] = (uint64_t)(int64_t)joint;
    call(c, way, returnAddress);
    return loadMat4(f.room());
}

/* the turning part of a motion matrix, in the node's own parent space: an angular velocity */
PC_INLINE Vec spinOf(Node n, const Mat4& motion)
{
    const Addr joint = n.parentJointMatrix();
    Mat4 m = motion;
    if (joint) {
        const Mat4 parent = loadMat4(joint);
        m = compose(orthonormalize(parent), compose(inverseAxes(parent), motion));
    }
    /* y.z, z.x, x.y, 0 */
    return _mm_insert_ps(_mm_insert_ps(_mm_insert_ps(zero(), m.y, 0x80), m.z, 0x10), m.x, 0x60);
}

/* ---- bodies: one step of the frame's length ---- */
PC_INLINE void moveBody(Addr body, Vec acceleration)
{
    const Node n = Node{load32(body + 4)};
    const Vec dt = splat(loadFloat(kFrameClock + 8)), before = loadVec(body + 0x10);
    const Vec after = mulAdd(acceleration, dt, before);
    storeVec(body + 0x40, after);                               /* the next velocity: the body takes it over later */
    storeVec(body + 0x60, add(n.placeInParent(), mul(add(before, after), mul(dt, splat(0.5f)))));
}
PC_INLINE void turnBody(Addr body, Vec acceleration)
{
    const Node n = Node{load32(body + 4)};
    const Vec dt = splat(loadFloat(kFrameClock + 8)), before = loadVec(body + 0x20);
    const Vec after = mulAdd(acceleration, dt, before);
    storeVec(body + 0x50, after);
    const Vec turned = quatFromRotationVector(mul(mul(dt, splat(0.5f)), add(before, after)));
    storeVec(body + 0x70, normalize4(quatMul(turned, n.rotation())));
}
PC_INLINE bool nothing(Vec v) { return (_mm_movemask_ps(_mm_cmpeq_ps(v, zero())) & 7) == 7; }
/* the accelerations given in world space (usually none at all) */
PC_INLINE void moveBodyWorld(Addr body, Vec a)
{
    if (!nothing(a)) a = rotate(inverseAxes(Node{load32(body + 4)}.parentSpace()), a);
    moveBody(body, a);
}

/* ---- a matrix taken apart ---- */

/* are the rows of m perpendicular and of length 1 (to 0.0001)? */
PC_INLINE bool isRotation(const Mat4& m)
{
    Vec tx = m.x, ty = m.y, tz = m.z, tw = m.pos;
    _MM_TRANSPOSE4_PS(tx, ty, tz, tw);
    const Mat4 one4 = identity();
    const Vec row[4] = {m.x, m.y, m.z, m.pos}, want[4] = {one4.x, one4.y, one4.z, one4.pos};
    Vec worst = zero();
    for (int i = 0; i < 4; i++) {
        const Vec products = mulAdd(tw, lane<3>(row[i]), mulAdd(tz, lane<2>(row[i]), mulAdd(ty, lane<1>(row[i]), mul(tx, lane<0>(row[i])))));
        const Vec off = _mm_cmplt_ps(absolute(sub(products, want[i])), splat(kNoRotation));     /* false for NaN */
        worst = i ? _mm_and_ps(worst, off) : off;
    }
    return _mm_movemask_ps(worst) == 15;
}

/* the rotation made from an x axis and a direction near y */
static Mat4 rotationFromXY(ppu_context* c, Vec x, Vec y)
{
    const Vec l2 = dot3(x, x);
    const Vec ux = _mm_blendv_ps(_mm_setr_ps(1, 0, 0, 0), mul(x, inverseSqrt(l2)), _mm_cmpgt_ps(l2, splat(1e-30f)));
    Vec z = cross(ux, y);
    const Vec length = safeLength3(z);
    if (first(length) < kNoRotation) {                          /* y lies along x: any perpendicular will do */
        returnVec(c, ux);
        func_004EC53C(c);                                      /* the game's own: a perpendicular of v2, in v2 */
        z = argVec(c, 2);
    } else {
        z = mul(z, reciprocal(length));
    }
    return Mat4{w0(ux), w0(cross(z, ux)), w0(z), _mm_setr_ps(0, 0, 0, 1)};
}

/* m's rotation without its scale */
PC_INLINE Mat4 rotationOf(ppu_context* c, const Mat4& m, Vec* scale)
{
    const Vec lx = safeLength3(m.x), ly = safeLength3(m.y), lz = safeLength3(m.z);
    if (scale) *scale = _mm_movelh_ps(_mm_unpacklo_ps(lx, ly), lz);
    const Mat4 r = Mat4{w0(mul(m.x, reciprocal(lx))), w0(mul(m.y, reciprocal(ly))), w0(mul(m.z, reciprocal(lz))), _mm_setr_ps(0, 0, 0, 1)};
    return isRotation(r) ? r : rotationFromXY(c, r.x, r.y);
}

PC_INLINE Mat4 parentRotation(ppu_context* c, Node n)
{
    const Addr m = n.parentJointMatrix();
    return m ? rotationOf(c, loadMat4(m), 0) : identity();
}
Mat4 node_parent_rotation(ppu_context* c, Addr node) { return parentRotation(c, Node{node}); }      /* (updaters_u1.cpp) */
PC_INLINE void turnBodyWorld(ppu_context* c, Addr body, Vec a)
{
    if (!nothing(a)) a = rotate(inverseAxes(parentRotation(c, Node{load32(body + 4)})), w0(a));
    turnBody(body, a);
}

/* ---- for other PC code (scene_nodes.h) ---- */
Vec nodeVelocity(ppu_context* c, Node n)
{
    const Vec place = nodePlace(n);
    return transform(motionOf(c, n, 0x004AB13C), place);
}
Mat4 nodeMotionAt(ppu_context* c, Node n, int32_t joint) { return motionOf(c, n, 0x0014856C, joint); }
static Mat4 worldOf(ppu_context* c, Node n) { return keepsWorldMatrix(c, n, 0x004AEDB4) ? loadMat4(n.world()) : worldMatrix(c, n, 0x004AB59C); }
Mat4 nodeRotation(ppu_context* c, Node n) { return rotationOf(c, worldOf(c, n), 0); }
Vec nodePointToWorld(ppu_context* c, Node n, Vec point) { return n.at ? transform(worldOf(c, n), point) : point; }

/* ---- the game's functions -------------------------------------------------------------------------------- */

/* 0x4ABB84 the plain node's getLocalMatrix(out, node) */
void node_get_local_matrix(ppu_context* c)
{
    const Addr out = argInt(c, 3);
    storeMat4(out, plainLocalMatrix(Node{argInt(c, 4)}));
    returnAddr(c, out);
}
/* 0x4AB55C the world matrix computed now (out, node) */
void node_get_world_matrix(ppu_context* c)
{
    const Addr out = argInt(c, 3);
    storeMat4(out, worldMatrix(c, Node{argInt(c, 4)}, 0x004AB59C));
    returnAddr(c, out);
}
/* 0x4AB698 recompute and keep the node's world matrix */
void node_update_world_matrix(ppu_context* c)
{
    static Trail<3, 11> nodes, pivots;                           /* ~600 a frame, in nearly the same order */
    const Node n = Node{argInt(c, 3)};
    if (mainThread(c)) {
        if (const Addr soon = nodes.visit(n.at)) { prefetch(soon); prefetch(soon + 0x40); prefetch(soon + 0x80); prefetch(soon + 0xC0); }
        if (const Addr soon = pivots.visit(n.pivotData())) { prefetch(soon + 0x70); prefetch(soon + 0x80); }
    }
    storeMat4(n.world(), worldMatrix(c, n, 0x004AB6E8));
    const uint32_t serial = load32(kTransformSerial) + 1;
    store32(kTransformSerial, serial);
    store32(n.at + 0xF0, serial);
}
/* 0x4AAF28 the node's place in the world */
void node_get_position(ppu_context* c)
{
    const Node n = Node{argInt(c, 3)};
    const Addr joint = n.parentJointMatrix();
    const Vec place = n.placeInParent();
    returnVec(c, joint ? transform(loadMat4(joint), place) : place);
}
/* 0x4AED48 a point of node a's space in node b's (no node = the world) */
void node_change_space(ppu_context* c)
{
    const Node from = Node{argInt(c, 3)}, to = Node{argInt(c, 4)};
    Vec p = argVec(c, 2);
    if (from.at) {
        const Mat4 m = keepsWorldMatrix(c, from, 0x004AEDB4) ? loadMat4(from.world()) : worldMatrix(c, from, 0x004AB59C);
        p = transform(m, p);
    }
    if (to.at) {
        const Mat4 m = keepsWorldMatrix(c, to, 0x004AEE68) ? loadMat4(to.world()) : worldMatrix(c, to, 0x004AB59C);
        p = w1(rotate(inverseAxes(m), sub(p, m.pos)));
    }
    returnVec(c, p);
}

/* 0x4A7088 a body's motion (out, body) */
void body_get_motion(ppu_context* c)
{
    const Addr out = argInt(c, 3);
    storeMat4(out, bodyMotion(argInt(c, 4)));
    returnAddr(c, out);
}
/* 0x4ABA38 a node's motion: its body's and its parent's, added (out, node) */
void node_get_motion(ppu_context* c)
{
    const Addr out = argInt(c, 3);
    const Mat4 m = nodeMotion(c, Node{argInt(c, 4)});
    storeMat4(out, m);
    returnAddr(c, out);
}
/* 0x4ADD44 the angular velocity in a motion matrix (node, motion) */
void node_spin_of_motion(ppu_context* c)
{
    returnVec(c, spinOf(Node{argInt(c, 3)}, loadMat4(argInt(c, 4))));
}
/* 0x4ACB98 a node's angular velocity */
void node_get_spin(ppu_context* c)
{
    const Node n = Node{argInt(c, 3)};
    const Mat4 motion = motionOf(c, n, 0x004ACC0C);
    returnVec(c, spinOf(n, motion));
}
/* 0x4AB0E8 the velocity of the node's place */
void node_get_velocity(ppu_context* c)
{
    returnVec(c, nodeVelocity(c, Node{argInt(c, 3)}));
}

/* 0x4ACFE4 the parent joint's rotation without its scale (out, node) */
void node_get_parent_rotation(ppu_context* c)
{
    const Addr out = argInt(c, 3);
    storeMat4(out, parentRotation(c, Node{argInt(c, 4)}));
    returnAddr(c, out);
}
/* 0x4A7B7C / 0x4A7604 one step of a body's place / rotation under a world-space acceleration in v2 */
void body_move(ppu_context* c) { moveBodyWorld(argInt(c, 3), argVec(c, 2)); }
void body_turn(ppu_context* c) { turnBodyWorld(c, argInt(c, 3), argVec(c, 2)); }
/* 0x4A9494 a body with nothing pushing it (-, body) */
void body_step_free(ppu_context* c)
{
    const Addr body = argInt(c, 4);
    moveBody(body, zero());
    turnBody(body, zero());
}
/* 0x325804 a body of an entity (entity, body): modes above 3 have an acceleration of their own */
void entity_step_body(ppu_context* c)
{
    const Addr entity = argInt(c, 3), body = argInt(c, 4);
    const bool pushed = (int8_t)load8(entity + 0x158) > 3;
    moveBodyWorld(body, pushed ? loadVec(entity + 0x160) : zero());
    turnBody(body, zero());
}

/* 0x4EA0F8 perpendicular axes of length 1 (out, matrix) */
void matrix_orthonormalize(ppu_context* c)
{
    const Addr out = argInt(c, 3);
    storeMat4(out, orthonormalize(loadMat4(argInt(c, 4))));
    returnAddr(c, out);
}
/* 0x4E9ED4 is it a rotation? */
void matrix_is_rotation(ppu_context* c) { returnInt(c, isRotation(loadMat4(argInt(c, 3)))); }
/* 0x4EB51C take a matrix apart (matrix, out position, out rotation, out scale; each out may be 0) */
void matrix_decompose(ppu_context* c)
{
    const Mat4 m = loadMat4(argInt(c, 3));
    const Addr position = argInt(c, 4), rotation = argInt(c, 5), scaleOut = argInt(c, 6);
    if (position) storeVec(position, m.pos);
    if (!rotation && !scaleOut) return;
    Vec scale;
    if (rotation) {
        const Mat4 r = rotationOf(c, m, &scale);
        storeMat4(rotation, r);
    } else {
        scale = _mm_movelh_ps(_mm_unpacklo_ps(safeLength3(m.x), safeLength3(m.y)), safeLength3(m.z));
    }
    if (scaleOut) storeVec(scaleOut, scale);
}
/* 0x4EFB24 the quaternion of a rotation vector in v2 */
void quat_from_rotation_vector(ppu_context* c) { returnVec(c, quatFromRotationVector(argVec(c, 2))); }
/* 0x4EA6D4 the matrix of a rotation vector (out; v2) */
void matrix_from_rotation_vector(ppu_context* c)
{
    const Addr out = argInt(c, 3);
    storeMat4(out, rotationFromVector(argVec(c, 2)));
    returnAddr(c, out);
}
/* 0x4EA460 the matrix of a rotation about a unit axis in v2 by f1 (out) */
void matrix_from_axis_angle(ppu_context* c)
{
    const Addr out = argInt(c, 3);
    storeMat4(out, rotationAboutAxis(argVec(c, 2), (float)c->fpr[1]));
    returnAddr(c, out);
}

}   /* namespace game */
