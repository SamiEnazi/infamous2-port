/* The lights' tree: which lights touch a sphere (0x6A4078), as PC code, with the three small box functions it uses.
 *
 * 0x2EEB14 (once a frame, inside the light list's refill 0x1BA6C4) asks, for each block of the world's lights, which
 * lights a sphere (v2: centre xyz, radius w) touches, and appends them to the frame's candidate list. A block's
 * lights are kept as a small program: a byte stream of nodes, each starting with an opcode byte. The walk runs it
 * from the start (r8, r7 bytes long) and keeps, besides its position, three things that a node can change for the
 * nodes after it: the matrix boxes are turned by (M, identity at the start), the base of the light records (R) and
 * an owner object (O). A node can test the sphere against a box (8 bytes, quantized, in M's space) and skip the
 * nodes it covers, enter a sub-program (a "call": the rest of the current range waits on a stack), or leave a
 * sub-program for later (pushed on the stack, run when the current range ends: last in, first out).
 *
 * The walk's state, at r3 (on 0x2EEB14's stack; 0x48483C zeroes +0, +4, +0x10 before):
 *   +0x00 position, +0x04 end of the current range (the walk runs while position < end, unsigned)
 *   +0x10 stack count (0x180 entries; a push onto a full stack is dropped: the waiting range is lost)
 *   +0x14 + 16 i  entry {R, O, start, u16 length, u8 7, (one byte not written)}
 *   +0x1820 + 64 i  the entry's M (four rows: x, y, z axes and position)
 * When the range ends, the last entry is popped (position = start, end = start + length, R, O, M) and its first
 * node runs without the position < end test (an entry of length 0 still runs one node); with the stack empty the
 * walk is done.
 *
 * A box (B8): 8 bytes {shift a, centre x y z (signed bytes), shift b, half size x y z (unsigned bytes)}; centre
 * << a and half << b as integers, then floats (0x4F5A7C); min = centre - half, max = centre + half; through M
 * (0x4F0F60) into the box around it; the sphere touches it when the distance from the centre to the box is below
 * the radius (0x4ECBF8: radius^2 > distance^2, false with a NaN).
 *
 * Nodes (offsets from the node; u16/u32 big-endian; "defer (t, n)": push {R, O, t, n, M} when n != 0):
 *   0  skip:          position += u16 at +2
 *   1  cull, 12:      B8 at +4; not touched: also skip u16 at +2 bytes (the nodes it covers)
 *   2  call if, 16:   B8 at +4; touched: push the rest of the range (when not empty), run [u32 at +0xC, + u16 at +2)
 *   3, 17, 20:        nothing; 12, 16 and 8 bytes long
 *   4  defer, 16:     (u32 at +0xC, u16 at +8)
 *   5, 6  defer, 24:  (u32 at +0xC, u16 at +8)
 *   9  light, 4:      the record r = R + 16 * u16 at +2; appended {O, r} to the list [[r9]] when the record's byte
 *                     +2 is not 0, its byte +0 has bit 8 clear, and the owner's first byte has bit 0x80 clear
 *   10 defer, 24:     (u32 at +4, u16 at +2)
 *   11 instance, 0x48: a 3x4 matrix at +0x10 (rows x y z, then position; 12 floats) after M gives M'; when byte +1 is
 *                     0 or the sphere touches the B8 at +0x40 through M': push the rest of the range, then run
 *                     [u32 at +4, + u16 at +2) with M', R = u32 at +8, O = u32 at +0xC
 *   12 defer, 20:     (u32 at +4, u16 at +2)
 *   13, 14 defer, 28: (u32 at +4, u16 at +2)
 *   15 defer, 12:     (u32 at +8, 0x200) when that word is not 0
 *   16 defer, 8:      (u32 at +4, u16 at +2)
 *   18 defer, 8:      (u32 at +4, byte +1 * byte +3 + 8) when that word is not 0
 *   19 defer, 24:     (u32 at +0xC, u16 at +0x14)
 *   7, 8, 21..255 and a skip of 0: the position stays. Past the end (a popped range of length 0) the next entry is
 *   popped as usual; before the end the game's walk runs that node again forever: here the walk ends there, with
 *   one line on stderr. The game's data has none.
 * The list [[r9]]: {data, count, (tag), capacity}, 8-byte entries; full: the game's 0x67860C grows it.
 *
 * Same output, not the same bytes: the matrices are the PS3's fused multiply-adds (two roundings on processors
 * without FMA3); the box sizes, the distance and the test are exact; denormals are not flushed (the PS3's VMX
 * flushes them: a difference below 1e-38). */
#include <stdio.h>

#include "light_tree.h"
#include "math3d.h"
#include "nan_check.h"

namespace game {
namespace {

PC_INLINE uint16_t load16(Addr a) { uint16_t v; memcpy(&v, vm_base + a, 2); return __builtin_bswap16(v); }

/* ---- boxes ---- */
struct Box { Vec lo, hi; };

/* slw then extsw: a shift of 32..63 gives 0 */
PC_INLINE __m128i shifted(__m128i v, uint32_t s)
{
    return (s & 32) ? _mm_setzero_si128() : _mm_sll_epi32(v, _mm_cvtsi32_si128((int)(s & 31)));
}
/* 0x4F5A7C: the 8 bytes at a -> min, max */
PC_INLINE Box boxOfBytes(Addr a)
{
    uint64_t q;
    memcpy(&q, vm_base + a, 8);
    const __m128i b = _mm_cvtsi64_si128((long long)q);                       /* bytes 0..7 in memory order */
    const __m128i centre = _mm_srai_epi32(_mm_shuffle_epi8(b, _mm_setr_epi8(-1, -1, -1, 1, -1, -1, -1, 2, -1, -1, -1, 3, -1, -1, -1, 3)), 24);
    const __m128i half = _mm_shuffle_epi8(b, _mm_setr_epi8(5, -1, -1, -1, 6, -1, -1, -1, 7, -1, -1, -1, 7, -1, -1, -1));
    const uint8_t* p = vm_base + a;
    const Vec c = _mm_cvtepi32_ps(shifted(centre, p[0] & 63)), h = _mm_cvtepi32_ps(shifted(half, p[4] & 63));
    return Box{sub(c, h), add(c, h)};
}
/* 0x4F0F60: the box (min, max) in m's space -> the box around it */
PC_INLINE Box boxThrough(const Mat4& m, Box b)
{
    const Vec centre = mulAdd(add(b.lo, b.hi), splat(0.5f), zero()), half = sub(b.hi, centre);
    const Vec c = add(mulAdd(m.z, lane<2>(centre), mulAdd(m.y, lane<1>(centre), mulAdd(m.x, lane<0>(centre), zero()))), m.pos);
    /* each product + 0, as vmaddfp gives it (a -0 product becomes +0) */
    const Vec e = add(add(mulAdd(lane<0>(half), absolute(m.x), zero()), mulAdd(lane<1>(half), absolute(m.y), zero())), mulAdd(lane<2>(half), absolute(m.z), zero()));
    return Box{sub(c, e), add(c, e)};
}
/* 0x4F0F60 as the PS3 makes its NaNs (the PS3's order of operands and NaN choice, op by op): for the function on its
 * own, whose 29 callers keep the box. Finite input: the same bits as boxThrough. */
PC_INLINE Box boxThroughPs3(const Mat4& m, Box b)
{
    const Vec z = zero();
    const Vec centre = ps3Madd(ps3Add(b.lo, b.hi), splat(0.5f), z), half = ps3Sub(b.hi, centre);
    const Vec c = ps3Add(ps3Madd(m.z, lane<2>(centre), ps3Madd(m.y, lane<1>(centre), ps3Madd(m.x, lane<0>(centre), z))), m.pos);
    const Vec e = ps3Add(ps3Add(ps3Madd(lane<0>(half), absolute(m.x), z), ps3Madd(lane<1>(half), absolute(m.y), z)), ps3Madd(lane<2>(half), absolute(m.z), z));
    return Box{ps3Sub(c, e), ps3Add(c, e)};
}
/* 0x4ECBF8: radius^2 > (squared distance from the centre to the box), in x y z. The PS3 clamps with vminfp/vmaxfp,
 * which give NaN when either side is NaN: any NaN in the box (or the centre) means false. */
PC_INLINE bool touches(Vec sphere, Vec radius2, const Box& b)
{
    const Vec d = sub(sphere, _mm_max_ps(b.lo, _mm_min_ps(b.hi, sphere)));   /* a NaN centre stays NaN (second operand) */
    const Vec p = mul(d, d);
    const Vec dist = add(add(p, lane<1>(p)), lane<2>(p));
    const int nan = _mm_movemask_ps(_mm_cmpunord_ps(b.lo, b.hi)) & 7;
    return !nan && _mm_comigt_ss(radius2, dist);
}

/* ---- the walk ---- */
enum : uint32_t { kPos = 0, kEnd = 4, kCount = 0x10, kEntries = 0x14, kMatrices = 0x1820, kRoom = 0x180, kGrow = 0x0067860C };

/* where the lights go: the game's list, or (the check) a host array */
struct ToList {
    ppu_context* c;
    Addr holder;
    bool called;
    void flush(Addr state, uint32_t pos, uint32_t end, uint32_t count);
    __attribute__((always_inline)) void append(Addr owner, Addr record, Addr state, uint32_t pos, uint32_t end, uint32_t count)
    {
        const Addr list = load32(holder);
        int32_t n = (int32_t)load32(list + 4);
        if ((int32_t)load32(list + 12) < n + 1) {
            flush(state, pos, end, count);
            StackFrame f(c, 0x270 - 0x70);                          /* the game's own frame: the grow gets the same places */
            c->gpr[3] = list;
            c->gpr[4] = (uint64_t)(int64_t)(n + 1);
            call(c, Method{kGrow, (uint32_t)c->gpr[2]}, 0x006A4CC0);
            called = true;
            n = (int32_t)load32(list + 4);
        }
        store32(list + 4, (uint32_t)(n + 1));
        const uint32_t w[2] = {owner, record};
        storeWords(load32(list) + 8u * (uint32_t)n, w, 2);
    }
};
void ToList::flush(Addr state, uint32_t pos, uint32_t end, uint32_t count)
{
    store32(state + kPos, pos);
    store32(state + kEnd, end);
    store32(state + kCount, count);
}
struct ToHost {
    enum { kRoom = 1 << 16 };
    uint32_t n;
    bool over;
    uint32_t w[kRoom][2];
    __attribute__((always_inline)) void append(Addr owner, Addr record, Addr, uint32_t, uint32_t, uint32_t)
    {
        if (n >= kRoom) { over = true; return; }
        w[n][0] = owner; w[n][1] = record; n++;
    }
};

static uint32_t s_stuck;                                         /* nodes the game's walk would hang on */
static void stuck(Addr node)
{
    if (s_stuck++ < 4) fprintf(stderr, "[main1] light_tree: node %08X (opcode %u) would hang the game's walk; ended it here\n", node, load8(node));
}

struct Walk {
    Addr state;
    uint32_t count;
    __attribute__((always_inline)) void push(Addr start, uint32_t length, Addr records, Addr owner, const Mat4& m)
    {
        if ((int32_t)count > (int32_t)(kRoom - 1)) return;
        const Addr e = state + kEntries + 16u * count;
        const uint32_t w[4] = {records, owner, start, (length & 0xFFFF) << 16 | 7u << 8 | load8(e + 15)};
        storeWords(e, w, 4);
        storeMat4(state + kMatrices + 64u * count, m);
        count++;
    }
};

template <class Out>
static void walk(ppu_context* c, Out& out)
{
    Walk k{argInt(c, 3), 0};
    const Vec sphere = argVec(c, 2), radius2 = mul(lane<3>(sphere), lane<3>(sphere));
    Mat4 m = identity();
    k.count = load32(k.state + kCount);
    if (argInt(c, 7) && (int32_t)k.count <= (int32_t)(kRoom - 1)) k.push(argInt(c, 8), argInt(c, 7), 0, 0, m);
    Addr records = 0, owner = 0;
    uint32_t pos = load32(k.state + kPos), end = load32(k.state + kEnd);
    auto pushRest = [&]() { if (end - pos) k.push(pos, end - pos, records, owner, m); };
    for (;;) {
        if (pos >= end) {
            if (k.count == 0) break;
            k.count--;
            const Addr e = k.state + kEntries + 16u * k.count;
            records = load32(e); owner = load32(e + 4); pos = load32(e + 8); end = pos + load16(e + 12);
            m = loadMat4(k.state + kMatrices + 64u * k.count);
        }
        const Addr n = pos;
        switch (load8(n)) {
        case 0: {
            const uint32_t s = load16(n + 2);
            if (!s && pos < end) { stuck(n); goto done; }
            pos += s;
            break;
        }
        case 1:
            pos += 12;
            if (!touches(sphere, radius2, boxThrough(m, boxOfBytes(n + 4)))) pos += load16(n + 2);
            break;
        case 2:
            pos += 16;
            if (touches(sphere, radius2, boxThrough(m, boxOfBytes(n + 4)))) {
                pushRest();
                pos = load32(n + 12); end = pos + load16(n + 2);
            }
            break;
        case 3: pos += 12; break;
        case 4: if (const uint32_t l = load16(n + 8)) k.push(load32(n + 12), l, records, owner, m); pos += 16; break;
        case 5: case 6: if (const uint32_t l = load16(n + 8)) k.push(load32(n + 12), l, records, owner, m); pos += 24; break;
        case 9: {
            const Addr r = records + ((uint32_t)load16(n + 2) << 4);
            if (load8(r + 2) && !(load8(r) & 8) && !(load8(owner) & 0x80)) out.append(owner, r, k.state, pos, end, k.count);
            pos += 4;
            break;
        }
        case 10: if (const uint32_t l = load16(n + 2)) k.push(load32(n + 4), l, records, owner, m); pos += 24; break;
        case 11: {
            const Addr f = n + 16;
            const Vec x = _mm_setr_ps(loadFloat(f), loadFloat(f + 4), loadFloat(f + 8), 0);
            const Vec y = _mm_setr_ps(loadFloat(f + 12), loadFloat(f + 16), loadFloat(f + 20), 0);
            const Vec z = _mm_setr_ps(loadFloat(f + 24), loadFloat(f + 28), loadFloat(f + 32), 0);
            const Vec p = _mm_setr_ps(loadFloat(f + 36), loadFloat(f + 40), loadFloat(f + 44), 1);
            auto turn = [&](Vec v) { return mulAdd(m.z, lane<2>(v), mulAdd(m.y, lane<1>(v), mulAdd(m.x, lane<0>(v), zero()))); };
            const Mat4 inner{turn(x), turn(y), turn(z), add(turn(p), m.pos)};
            if (__builtin_expect(g_nanCheck, 0)) {
                nanVec(3, "light_tree_query", "instance matrix x", inner.x); nanVec(3, "light_tree_query", "instance matrix y", inner.y);
                nanVec(3, "light_tree_query", "instance matrix z", inner.z); nanVec(3, "light_tree_query", "instance matrix position", inner.pos);
            }
            pos += 0x48;
            if (!load8(n + 1) || touches(sphere, radius2, boxThrough(inner, boxOfBytes(n + 0x40)))) {
                pushRest();
                pos = load32(n + 4); end = pos + load16(n + 2);
                records = load32(n + 8); owner = load32(n + 12);
                m = inner;
            }
            break;
        }
        case 12: if (const uint32_t l = load16(n + 2)) k.push(load32(n + 4), l, records, owner, m); pos += 20; break;
        case 13: case 14: if (const uint32_t l = load16(n + 2)) k.push(load32(n + 4), l, records, owner, m); pos += 28; break;
        case 15: if (const Addr t = load32(n + 8)) k.push(t, 0x200, records, owner, m); pos += 12; break;
        case 16: if (const uint32_t l = load16(n + 2)) k.push(load32(n + 4), l, records, owner, m); pos += 8; break;
        case 17: pos += 16; break;
        case 18: if (const Addr t = load32(n + 4)) k.push(t, (uint32_t)load8(n + 1) * load8(n + 3) + 8, records, owner, m); pos += 8; break;
        case 19: if (const uint32_t l = load16(n + 0x14)) k.push(load32(n + 12), l, records, owner, m); pos += 24; break;
        case 20: pos += 8; break;
        default:
            if (pos < end) { stuck(n); goto done; }
            break;
        }
    }
done:
    store32(k.state + kPos, pos);
    store32(k.state + kEnd, end);
    store32(k.state + kCount, k.count);
}

}   /* namespace */

/* 0x6A4078 (state r3, sphere v2, program r8 of r7 bytes, the list's holder r9). It writes no float the game reads but
 * its own stack's matrices (copies of M, read back only by this walk for box tests); it appends integers (owner,
 * record). So the check looks at the float INPUT that decides the result (a NaN centre or radius finds no lights)
 * and at each instance's matrix (above). NaN bits don't matter here: boxes and matrices only feed the touch test,
 * which is false with any NaN, as on the PS3; the stack's matrices are read by nobody else. */
void light_tree_query(ppu_context* c)
{
    nanVec(3, "light_tree_query", "query sphere", argVec(c, 2));
    const uint64_t lr = c->lr, ctr = c->ctr;
    ToList out{c, argInt(c, 9), false};
    walk(c, out);
    if (out.called) { c->lr = lr; c->ctr = ctr; }
}

/* 0x4F0F60 (r3 = the box around the box at r4 turned by the matrix at r5) */
void box_through_matrix(ppu_context* c)
{
    const Addr to = argInt(c, 3), from = argInt(c, 4);
    const Box b = boxThroughPs3(loadMat4(argInt(c, 5)), Box{loadVec(from), loadVec(from + 16)});
    storeVec(to + 16, b.hi);
    storeVec(to, b.lo);
    nanVecs(3, "box_through_matrix", "world box (min, max)", to, 2);
    c->gpr[3] = to;
}

/* 0x4F5A7C (r3 = min, max of the 8-byte box at r4). No NaN check: integers (at most 2^31 in size) made floats and
 * added are always finite. (Not in kFunctions: its only caller is 0x6A4078.) */
void box_from_bytes(ppu_context* c)
{
    const Addr to = argInt(c, 3);
    const Box b = boxOfBytes(argInt(c, 4));
    storeVec(to + 16, b.hi);
    storeVec(to, b.lo);
    c->gpr[3] = to;
}

/* 0x4ECBF8 (r3 = 1 when the sphere v2 touches the box at r3, else 0) */
void sphere_touches_box(ppu_context* c)
{
    const Addr a = argInt(c, 3);
    const Vec s = argVec(c, 2);
    /* it writes no float: the inputs that decide (a NaN gives 0). The box's w lanes are not read. */
    if (__builtin_expect(g_nanCheck, 0)) {
        nanVec(3, "sphere_touches_box", "query sphere", s);
        nanVecLanes(3, "sphere_touches_box", "box min", a, 7); nanVecLanes(3, "sphere_touches_box", "box max", a + 16, 7);
    }
    c->gpr[3] = touches(s, mul(lane<3>(s), lane<3>(s)), Box{loadVec(a), loadVec(a + 16)}) ? 1 : 0;
}

/* ---- the check ---- */
LightTreeCheck g_lightTreeCheck;

void light_tree_check(ppu_context* c, ppu_hook_body body)
{
    LightTreeCheck& k = g_lightTreeCheck;
    static ToHost mine;
    const ppu_context entry = *c;
    const Addr state = argInt(c, 3);
    const uint32_t was[3] = {load32(state + kPos), load32(state + kEnd), load32(state + kCount)};
    const Addr list = load32(argInt(c, 9));
    const uint32_t before = load32(list + 4);
    /* entries waiting at the start (the game's caller has none): the PC walk pops them and pushes over them */
    static uint8_t stack[kMatrices + 64 * kRoom - kEntries];
    const bool waiting = was[2] != 0;
    if (waiting) memcpy(stack, vm_base + state + kEntries, sizeof stack);
    mine.n = 0; mine.over = false;
    walk(c, mine);
    const uint32_t after[3] = {load32(state + kPos), load32(state + kEnd), load32(state + kCount)};
    store32(state + kPos, was[0]); store32(state + kEnd, was[1]); store32(state + kCount, was[2]);
    if (waiting) memcpy(vm_base + state + kEntries, stack, sizeof stack);     /* back as they were, byte by byte (the stack: no watched page) */
    *c = entry;
    runBody(c, body);
    k.calls++;
    if (mine.over) { k.skipped++; return; }
    const Addr list2 = load32(argInt(&entry, 9)), data = load32(list2);
    const uint32_t got = load32(list2 + 4) - before;
    k.appended += got;
    bool same = got == mine.n && load32(state + kPos) == after[0] && load32(state + kEnd) == after[1] && load32(state + kCount) == after[2];
    uint32_t at = 0;
    for (; same && at < got; at++) same = load32(data + 8u * (before + at)) == mine.w[at][0] && load32(data + 8u * (before + at) + 4) == mine.w[at][1];
    if (same) return;
    k.wrong++;
    if (k.shown++ < 8)
        fprintf(stderr, "[main1-check] light_tree(%08X, program %08X, %u bytes): game appended %u, pc %u, first difference at %u; end state game %08X %08X %u, pc %08X %08X %u\n",
                state, argInt(&entry, 8), argInt(&entry, 7), got, mine.n, at ? at - 1 : 0, load32(state + kPos), load32(state + kEnd), load32(state + kCount),
                after[0], after[1], after[2]);
}

void light_tree_check_report()
{
    const LightTreeCheck& k = g_lightTreeCheck;
    fprintf(stderr, "[main1-check] light_tree: %llu walks, %llu lights appended by the game, %llu not the same, %llu too long to keep\n",
            (unsigned long long)k.calls, (unsigned long long)k.appended, (unsigned long long)k.wrong, (unsigned long long)k.skipped);
}

}   /* namespace game */
