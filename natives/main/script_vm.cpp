/* The game's script virtual machine: 0x104718, the loop that runs a script's bytecode until it waits or ends.
 *
 * THE MACHINE (a script context, r3; offsets in it):
 *   +0x00 refcount   +0x04 owner (its +0x10: a tree of named offsets)   +0x0C byte: "take +0x14 from the owner"
 *   +0x10 IP, the address of the next instruction (4-byte aligned, big-endian)
 *   +0x14 the stack (a stream): +0x14 its base address, +0x28 its top (grows up; values sit just below the top),
 *         +0x30 a sorted list of {offset from the base, kind} for the stack slots that hold counted references
 *         (0x33B85C enters one, 0x33B614 drops those of a popped range, 0x33D8EC/0x33DC10/0x33DA50 act on them)
 *   +0x44 a word saved and restored around calls   +0x48 the current handle scope (a refcounted block)
 *   +0x4C frames {data, count (+0x50), capacity (+0x58)} of 24 bytes: saved +0x44, saved scope (a reference),
 *         three stream marks (0x100D7C fills them, 0x101C60 restores them) and the return IP
 *   +0x6C state (1 = running: the loop goes on while it is 1)   +0x7C fault byte (set: state 7, the stream closed)
 * The context is pushed on the global list of running scripts (0x7AA8C) for the run and popped after.
 *
 * INSTRUCTIONS: one word {opcode, a, b, c} (h = the halfword b:c), then operand words for some. T = the stack top.
 * Typed values: a type number t (0..25) has a size (0x4CE310: 0,1,4,4,16,16,64,4,4,16,16,16,0,16,0,4,4,4,0,4,8,16,
 * 4,4,4,4), a stored size (0x4CE3DC: 12 for 4,5,9,11, 8 for 10, 16 for 13), an alignment (0x4CE464) and "counted"
 * (t > 18: references that go through the +0x30 list). 0x4CE708 turns h into a type (bit 15: 0x17, 1xxx: 0x10, ...).
 * Jumps: IP = opcode address + 4 * (int16(h) / 4).
 *   00 6C 6D 87 nothing    0B 84-86 88 9C 9D skip a word    82/83 skip 3/4 words   9A/9B skip 3/4 words
 *   01 push a bytes of inline data aligned to b, IP past them      02 push the byte a
 *   03 bind a local (frame base + stack base - b) to the scope, key word, kind c     04 the same for inline data
 *   05 06 bind T - size(a) to the a-th outer context's scope, pop size(a) + c       07 copy from the b-th outer
 *        context's data (+0x2C) + word to T - a
 *   08 09 open a handle scope (08: and reserve stream room for a word), 0A close it, 0C trim the scope by h
 *   0D enter T - (h + size(a)) in the reference list, pop h       0E-18 make a variable of type h (0x101624 /
 *        0x101400) and copy or convert into / out of it (0x1033EC, 0x1041D8)
 *   10 11 12 look up a named member of an object (0x33C8F0, 0x33CD98) and bind or copy it
 *   19 1A 1C 1D read a handle / handle array from the bytecode (0x10189C, 0x10198C)
 *   1B call the function found under a key in the object at T-4 (22: the function record at T-16): pops a,
 *        pushes a frame, IP = its code      24 return: pops the frame, copies b result bytes to the caller's
 *        local (frame + 8) - a, restores the scope and the stream marks; IP 0 = the script ends (state 7)
 *   1E pop a   1F push a (room)   20 move a bytes down by b   21 zero the top a bytes   23 store the scope at T-8
 *   25 jump if the local byte a of the frame is set   26 jump   27 pop and jump if T-1 == 0   28 jump if 0 else
 *        pop   29 jump if 1 else pop     2A loop: ++index at T-4, jump when it reaches the array (T-8)'s count
 *   2B bind an array element   2C 2D append to an array (made zeroed when absent)
 *   arithmetic on the top: the result goes to T-12 (T-8 for one operand, T-48 for vectors, T-96/T-192 matrices),
 *   the operands stay (the compiler pops them with 1E):
 *     2E 34 3C 46 4D 63 64 65 67 A6  int + - * / % & | max min ~       2F 35 3D 47 4E 66 68  float + - * / fmod max min
 *     30 36  int +/- round(float minutes * 1440)   37 int difference / 1440 as float   70 int->float  72 float->int
 *     73 byte->int   4F-54 5B-60 int compares -> byte   55-5A float compares (NaN: false, 5A !=: true)
 *     61 62 byte == !=   6B not   71 9E word != 0   31 32 38-3A A7-AA vector + - max min   33 3B matrix + -
 *     3E 43-45 vector * float   48 4A-4C vector / float   3F 40 vector by 3x3 / point by 4x3   41 matrix product
 *     42 49 matrix * / float   75 76 77 A0 A1 lane / row / element of a vector or matrix
 *   arrays (0x341EC0 ... 0x342B7C): 74 element  78 make  79 count  7A concatenate  7B contains  7C find  7E shuffle
 *     7F random element  80 empty  9F A3 clone  A2 type check  A4 append one  A5 tail
 *   6E 6F variants (0x473124, 0x472E7C)  81 material table  89 serialized buffer  8A 8B fields of an object
 *   93 94 95 look things up through the scope's child (0x102688, 0x2B673C, 0x10F2D8, 0x10EEF8)
 *   96 stop with state 7    98 99 zero a value of type h    69 6A 7D 8C-92 97 and above AA: fault
 *
 * Everything that the game's own functions do is still theirs (called with the original return addresses); what is
 * here is the loop, the decoding, the stack arithmetic and the frames. Floats: the PS3's results (fcmpu unordered,
 * fctiwz saturating, fmadds fused, VMX flushes denormals, vrefp+Newton = an exact 1/x, the PPC's default NaN).
 *
 * PS3_PC_SCRIPTVM_GAME=<hex>,<hex>... (or all): those opcodes are left to the game: the PC loop stops in front of
 * one, takes the context off the running list again and returns false, and the game's own loop, which starts by
 * putting it back, goes on from the same IP: the same as if it had run the whole call. */
#include <stdio.h>
#include <stdlib.h>
#include <math.h>

#include "math3d.h"
#include "nan_check.h"
#include "script_vm.h"

namespace game {
namespace {

enum : uint32_t {
    kStateSet = 0x001081B8, kCloseStream = 0x00101CF0, kRemoveRange = 0x0033B614, kMemcpy = 0x00626900, kMemset = 0x00630538,
    kDecodeType = 0x004CE708, kWalkParents = 0x0033C8F0, kOffsetWalk = 0x0033CD98, kAppendBytes = 0x0033BC84,
    kInsertInterval = 0x0033BCF8, kInsertChecked = 0x0033C2F8, kSearchInsert = 0x0033B85C, kIntervalOp = 0x0033D8EC,
    kIntervalOp3 = 0x0033DC10, kShiftIntervals = 0x0033BF70, kNthNode = 0x00100E48, kFreeBlock = 0x0033C0A8, kPoolAlloc = 0x00665E80,
    kSetBuffer = 0x0033B440, kTrimFront = 0x0033B700, kAllocAligned = 0x00101624, kAllocCopy = 0x00101400, kByType = 0x001033EC,
    kByTypeTable = 0x001041D8, kDeserRef = 0x0010189C, kDeserArray = 0x0010198C, kThreeMarks = 0x00100D7C, kReserve24 = 0x006664F0,
    kPushHandleRef = 0x001031D8, kFlushStream = 0x00101BAC, kRemoveLast = 0x0010283C, kResetWindow = 0x00101C60,
    kReserveStream = 0x00101D48, kComplain = 0x000BB4B4, kMarkLast = 0x000BB4D0, kFmod = 0x00622830, kVariantConvert = 0x00473124,
    kVariantCompare = 0x00472E7C, kAlloc16 = 0x004CF4A0, kArrayInit = 0x003426D4, kArrayConcat = 0x00341EC0, kArrayContains = 0x003422CC,
    kArrayFind = 0x003421E4, kArrayShuffle = 0x0034244C, kRand = 0x00629148, kMaterialTable = 0x003BF0B8, kFiniContainer = 0x003BF034,
    kArrayPushBack = 0x003429BC, kArrayZeroed = 0x00342AC4, kFindChild = 0x00102688, kIndexedObject = 0x002B673C, kChildren = 0x001C0394,
    kAnimByType = 0x0010F2D8, kAnimByKey = 0x0010EEF8, kSerialInit = 0x0034AB94, kCounterInc = 0x0034A7B4, kReleaseCounted = 0x0034AB48,
    kArrayClone = 0x00342B7C, kDeepClone = 0x00341FD0,
};
const uint32_t kDefaultNaN = 0x7FC00000u;
const float kFltMin = 1.17549435e-38f;

PC_INLINE uint64_t Z(uint32_t v) { return v; }                               /* a register loaded with lwz / clrldi */
PC_INLINE uint64_t S(uint32_t v) { return (uint64_t)(int64_t)(int32_t)v; }   /* ... with extsw / li */
PC_INLINE uint32_t load16(Addr a) { return ((uint32_t)load8(a) << 8) | load8(a + 1); }
PC_INLINE uint32_t bitsOf(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
PC_INLINE float floatOf(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }

/* ---- the value types (0x4CE310, 0x4CE3DC, 0x4CE464, 0x4CE6F0) ---- */
PC_INLINE uint32_t typeSize(uint32_t t)
{
    static const uint8_t k[26] = {0, 1, 4, 4, 16, 16, 64, 4, 4, 16, 16, 16, 0, 16, 0, 4, 4, 4, 0, 4, 8, 16, 4, 4, 4, 4};
    return t > 25 ? 0 : k[t];
}
PC_INLINE uint32_t storedSize(uint32_t t)
{
    if (t > 13) return typeSize(t);
    const uint32_t bit = 1u << t;
    return (bit & 0xA30) ? 12 : (bit & 0x400) ? 8 : (bit & 0x2000) ? 16 : typeSize(t);
}
PC_INLINE uint32_t typeAlign(uint32_t t)
{
    if (t > 25) return 0;
    const uint32_t bit = 1u << t;
    return (bit & 0x3FBA18C) ? 4 : (bit & 0xE70) ? 16 : (bit & 3) ? 1 : 0;
}
PC_INLINE bool counted(uint32_t t) { return (int32_t)t > 18; }
PC_INLINE uint32_t alignUp(uint32_t v, uint32_t a) { return v & (0u - a); }   /* (callers add a - 1 or 3 themselves) */

/* ---- the PPC's float conversions ---- */
PC_INLINE uint32_t fctiwz(double x)
{
    if (x != x) return 0x80000000u;
    if (x >= 2147483648.0) return 0x7FFFFFFFu;
    if (x <= -2147483648.0) return 0x80000000u;
    return (uint32_t)(int32_t)x;
}
/* NaN choice: nan_check.h's ps3* helpers (an input NaN comes out quieted, the first in the PS3's operand order; a NaN
 * made from numbers is 0x7FC00000), since the script can read the bits back (73 / A0 / 75 copy them, compares) */
PC_INLINE float ppcFloat(float r, float a, float b) { return ps3NanPick(r, a, b, a); }

/* ---- VMX (non-Java mode: denormal inputs and results are zeros) ---- */
PC_INLINE Vec flushed(Vec v) { return ps3Flush(v); }
PC_INLINE Vec vAdd(Vec a, Vec b) { return flushed(ps3Add(flushed(a), flushed(b))); }
PC_INLINE Vec vSub(Vec a, Vec b) { return flushed(ps3Sub(flushed(a), flushed(b))); }
/* vmaddfp vD = vA * vC + vB, written here as m * k + c (m = vA, k = vC, c = vB): NaN order vA, vB, vC */
PC_INLINE Vec vMulAdd(Vec m, Vec k, Vec c) { return flushed(ps3Madd(flushed(m), flushed(k), flushed(c))); }
PC_INLINE Vec vMax(Vec a, Vec b) { return ps3Max(flushed(a), flushed(b)); }     /* vmaxfp: NaN wins, +0 above -0 */
PC_INLINE Vec vMin(Vec a, Vec b) { return ps3Min(flushed(a), flushed(b)); }
PC_INLINE Vec xyz(Vec v) { return _mm_blend_ps(v, zero(), 8); }             /* vand with {~0, ~0, ~0, 0} */
/* v / s as the game does it (vrefp and one Newton step: the exact 1/s here): NaN for a zero, denormal, infinite or
 * NaN s, as the estimate gives there; a reciprocal below the normal range is a zero */
PC_INLINE Vec overScalar(Vec v, float s)
{
    const uint32_t e = (bitsOf(s) >> 23) & 0xFF;
    if (e == 0 || e == 0xFF) {
        const uint32_t nan = (s != s) ? (bitsOf(s) | 0x00400000u) : kDefaultNaN;
        return _mm_castsi128_ps(_mm_set1_epi32((int)nan));
    }
    float r = 1.0f / s;
    if (fabsf(r) < kFltMin) r = copysignf(0.0f, r);
    return vMulAdd(splat(r), v, zero());
}

/* ---- the opcodes left to the game, and the counts ---- */
uint8_t s_toGame[256];
bool s_ready;
uint64_t s_runs[256], s_handed[256];
void readSwitch()
{
    s_ready = true;
    const char* e = getenv("PS3_PC_SCRIPTVM_GAME");
    if (!e || !*e) return;
    if (!strcmp(e, "all")) { memset(s_toGame, 1, sizeof s_toGame); return; }
    for (const char* p = e; *p;) {
        char* end;
        const unsigned long v = strtoul(p, &end, 16);
        if (end == p) { p++; continue; }
        if (v < 256) s_toGame[v] = 1;
        p = end;
    }
    fprintf(stderr, "[scriptvm] opcodes left to the game: %s\n", e);
}

struct Vm {
    ppu_context* c;
    Addr ctx, data, sp;
    uint32_t toc;

    uint64_t call(uint32_t code, uint32_t ret) { game::call(c, Method{code, toc}, ret); return c->gpr[3]; }
    uint64_t call(Method m, uint32_t ret) { game::call(c, m, ret); return c->gpr[3]; }
    void a(int r, uint64_t v) { c->gpr[r] = v; }
    Addr top() const { return load32(ctx + 0x28); }
    Addr scope() const { return load32(ctx + 0x48); }
    void setIp(Addr v) { store32(ctx + 0x10, v); }

    /* 0x101C1C: pop n bytes; 0x33B614 drops the references of the popped range (nothing for 3 bytes or fewer or an
     * empty list, as containers.cpp's version shows) */
    void pop(int32_t n)
    {
        const Addr s = ctx + 0x14;
        const Addr t = load32(s + 0x14) - (uint32_t)n;
        store32(s + 0x14, t);
        if (n <= 3 || (int32_t)load32(s + 0x1C + 8) - 1 < 0) return;
        a(3, Z(s + 0x1C)); a(4, Z(t)); a(5, S((uint32_t)n));
        call(kRemoveRange, 0x00101C4C);
    }
    /* memmove of at most 255 bytes (0x626EC4, the copy of 0x101760 / op 20) */
    static void moveBytes(Addr to, Addr from, uint32_t n)
    {
        uint8_t b[256];
        for (uint32_t i = 0; i < n; i++) b[i] = load8(from + i);
        for (uint32_t i = 0; i < n; i++) store8(to + i, b[i]);
    }
    /* 0x101760: align the top to `align`, copy n bytes there, top += n */
    void append(Addr from, uint32_t n, uint32_t align)
    {
        const Addr s = ctx + 0x14;
        const Addr t = (load32(s + 0x14) + align - 1) & (0u - align);
        store32(s + 0x14, t);
        moveBytes(t, from, n);
        store32(s + 0x14, load32(s + 0x14) + n);
    }
    void memcpyGame(Addr to, Addr from, uint32_t n, uint32_t ret) { a(3, Z(to)); a(4, Z(from)); a(5, Z(n)); call(kMemcpy, ret); }
    void memsetGame(Addr to, uint32_t n, uint32_t ret) { a(3, Z(to)); a(4, 0); a(5, Z(n)); call(kMemset, ret); }
    /* the four bytes of a word at `from` to `to`, one by one, as the game copies them */
    static void copy4(Addr to, Addr from) { for (int i = 0; i < 4; i++) store8(to + i, load8(from + i)); }
    static void zero4(Addr to) { store8(to + 3, 0); store8(to, 0); store8(to + 1, 0); store8(to + 2, 0); }
    /* the game's complaint (0xBB4B4 level, then 0xBB4D0 if it says so): `at` = the li of the original's block */
    void complain(int level, uint32_t at)
    {
        a(3, S((uint32_t)level));
        if ((uint8_t)call(kComplain, at + 8)) call(kMarkLast, at + 0x1C);
    }
    /* 0x4CE708 for the halfword h */
    int32_t decodeType(uint32_t h, uint32_t ret)
    {
        static const int8_t k[22] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, -1, 15, 0x15, 0x11, 0x14, -1, 0x13, 0x16};
        if (h & 0x8000) return 0x17;
        switch ((h >> 12) & 3) {
        case 1: return 0x10;
        case 2: a(3, Z(h)); return (int32_t)(uint32_t)call(kDecodeType, ret);   /* asks 0x33D080: the game's */
        case 3: return -1;
        }
        return (h & 0xFFF) > 0x15 ? -1 : k[h & 0xFFF];
    }
    /* refcounted blocks: +0 the count; a block that reaches 0 is freed (fn) and goes on the pool's free list */
    static void addRef(Addr p) { if (p) store32(p, load32(p) + 1); }
    void toPool(Addr p, Addr newHead, uint32_t fn, uint32_t ret, int32_t poolAt)
    {
        a(3, Z(p));
        call(fn, ret);
        const Addr pool = load32(data + (uint32_t)poolAt);
        const uint32_t n = load32(pool + 0x3C), head = load32(pool + 0x20);
        store32(pool + 0x20, newHead);
        store32(pool + 0x3C, n - 1);
        store32(p, head);
    }
    void release(Addr p, uint32_t ret)
    {
        if (!p) return;
        const uint32_t n = load32(p) - 1;
        store32(p, n);
        if (n == 0) toPool(p, p, kFreeBlock, ret, -0x7FE0);
    }
    bool makeVariable(bool copy, int32_t type, uint32_t a1, uint32_t ret)     /* 0x101624 / 0x101400 */
    {
        a(3, Z(ctx)); a(4, S((uint32_t)type)); a(5, Z(a1)); a(6, Z(sp + 0x84)); a(7, Z(sp + 0x88));
        return (uint8_t)call(copy ? kAllocCopy : kAllocAligned, ret) != 0;
    }
    void enterRef(Addr p, uint32_t kind, uint32_t retInsert, uint32_t retOp)  /* 0x33B85C then 0x33D8EC */
    {
        a(3, Z(ctx + 0x30)); a(4, Z(p)); a(5, Z(kind)); call(kSearchInsert, retInsert);
        a(3, Z(p)); a(4, Z(kind)); call(kIntervalOp, retOp);
    }
    void finish()                                                             /* 0x104A94: state 7, the stream closed */
    {
        a(3, Z(ctx)); a(4, 7); call(kStateSet, 0x00104AA0);
        a(3, Z(ctx + 0x14)); call(kCloseStream, 0x00104AAC);
    }
    float oneF() const { return loadFloat(load32(data - 0x7F94)); }            /* the first lane of the {1, 0, 0, 0} */

    bool step(uint32_t op, Addr at, Addr ip);
    void callFunction(Addr at, Addr ip);
    void returnFromFunction(Addr at, Addr ip);
};

/* ---- the NaN check (PS3_PC_MAIN2_NANCHECK): the float results the opcodes push on the script stack ---- */
const char* const kFn = "script_vm_dispatch";
enum { kGroup = 14 };
const char* floatField(uint32_t op)
{
    switch (op) {
    case 0x2F: return "op 2F float add result";
    case 0x35: return "op 35 float subtract result";
    case 0x3D: return "op 3D float multiply result";
    case 0x47: return "op 47 float divide result";
    case 0x4E: return "op 4E float fmod result";
    case 0x66: return "op 66 float max result";
    case 0x68: return "op 68 float min result";
    case 0x37: return "op 37 time difference in days";
    case 0x31: case 0x32: return "op 31/32 vector add result";
    case 0x38: case 0x39: case 0x3A: return "op 38-3A vector subtract result";
    case 0xA7: case 0xA8: return "op A7/A8 vector max result";
    case 0xA9: case 0xAA: return "op A9/AA vector min result";
    case 0x33: return "op 33 matrix add result";
    case 0x3B: return "op 3B matrix subtract result";
    case 0x3E: case 0x43: case 0x44: case 0x45: return "op 3E/43-45 vector times float";
    case 0x48: case 0x4A: case 0x4B: case 0x4C: return "op 48/4A-4C vector over float";
    case 0x3F: return "op 3F vector by 3x3 matrix";
    case 0x40: return "op 40 point by 4x3 matrix";
    case 0x41: return "op 41 matrix product";
    case 0x42: return "op 42 matrix times float";
    case 0x49: return "op 49 matrix over float";
    case 0x75: return "op 75 vector lane";
    case 0x76: return "op 76 matrix row";
    case 0x77: return "op 77 matrix element";
    case 0xA0: case 0xA1: return "op A0/A1 float array element";
    }
    return "float result";
}
PC_INLINE void checkFloats(uint32_t op, Addr at, uint32_t n) { if (__builtin_expect(g_nanCheck, 0)) nanFloats(kGroup, kFn, floatField(op), at, n); }
PC_INLINE void checkVecs(uint32_t op, Addr at, uint32_t n) { if (__builtin_expect(g_nanCheck, 0)) nanVecs(kGroup, kFn, floatField(op), at, n); }

PC_INLINE Addr jumpTarget(Addr ip, uint32_t h)
{
    int32_t q = (int16_t)h;
    q /= 4;
    q = (int16_t)(q - 1);
    return ip + (uint32_t)(q * 4);
}

/* 1B (a function found under the key word in the object at T-4) and 22 (the function record at T-16) */
void Vm::callFunction(Addr at, Addr ip)
{
    const uint32_t a1 = load8(at + 1);
    Addr fn;
    if (load8(at) == 0x22) fn = top() - 0x10;
    else {
        const Addr ownerAt = top() - 4;
        setIp(ip + 8);
        const uint32_t key = load32(ip);
        const Addr owner = load32(ownerAt);
        if (!owner) { complain(2, 0x00107A10); pop((int32_t)a1); a(3, Z(ctx + 0x14)); call(kFlushStream, 0x00107A4C); return; }
        store32(sp + 0x8C, 0);
        const Addr tree = load32(owner + 0x10);
        store32(sp + 0x90, 0);
        if (tree) { a(3, Z(tree)); a(4, S(key)); a(5, 0x10); a(6, Z(sp + 0x90)); a(7, Z(sp + 0x8C)); call(kWalkParents, 0x00104B78); }
        const Addr found = load32(sp + 0x90);
        if (!found) { complain(2, 0x00107A10); pop((int32_t)a1); a(3, Z(ctx + 0x14)); call(kFlushStream, 0x00107A4C); return; }
        const Addr d = load32(found + 0x2C);
        if (!d) { pop((int32_t)a1); a(3, Z(ctx + 0x14)); call(kFlushStream, 0x00107A4C); return; }
        fn = d + load32(sp + 0x8C);
    }
    pop((int32_t)a1);
    if (!fn || !load32(fn)) { a(3, Z(ctx + 0x14)); call(kFlushStream, 0x00107A4C); return; }
    const Addr entry = load32(fn);
    const uint32_t saved44 = load32(ctx + 0x44);
    const Addr retIp = load32(ctx + 0x10);
    store32(sp + 0xF4, 0);
    const Addr cur = scope();
    store32(sp + 0xF0, saved44);
    store32(ctx + 0x10, entry);
    addRef(cur);
    release(load32(sp + 0xF4), 0x00107F64);
    store32(sp + 0xF4, cur);
    const Addr callee = load32(fn + 8);
    store32(sp + 0x104, retIp);
    store32(sp + 0x100, 0xFFFFFFFFu); store32(sp + 0xF8, 0xFFFFFFFFu); store32(sp + 0xFC, 0xFFFFFFFFu);
    addRef(callee);
    release(scope(), 0x00107EF0);
    store32(ctx + 0x48, callee);
    a(3, Z(ctx + 0x14)); a(4, Z(sp + 0xFC)); a(5, Z(sp + 0xF8)); a(6, Z(sp + 0x100));
    call(kThreeMarks, 0x00104C9C);
    uint32_t n = load32(ctx + 0x50);
    if ((int32_t)load32(ctx + 0x58) < (int32_t)(n + 1)) {
        a(3, Z(ctx + 0x4C)); a(4, S(n + 1));
        call(kReserve24, 0x00107EDC);
        n = load32(ctx + 0x50);
    }
    const Addr held = load32(sp + 0xF4);
    const Addr rec = load32(ctx + 0x4C) + n * 24;
    store32(rec, load32(sp + 0xF0));
    store32(rec + 4, held);
    addRef(held);
    store32(rec + 8, load32(sp + 0xF8));
    const Addr h = scope();
    store32(rec + 0x10, load32(sp + 0x100));
    store32(rec + 0xC, load32(sp + 0xFC));
    const uint32_t count = load32(ctx + 0x50) + 1;
    const uint32_t key = load32(h + 0x14);
    store32(rec + 0x14, load32(sp + 0x104));
    store32(ctx + 0x50, count);
    a(3, Z(ctx)); a(4, Z(key));
    call(kPushHandleRef, 0x00104D30);
    const Addr held2 = load32(sp + 0xF4);
    store32(ctx + 0x44, 0xFFFFFFFFu);
    release(held2, 0x00104D64);
}

/* 24: return (b result bytes from the top to the caller's local, frame + 8 - a; c = their type when counted) */
void Vm::returnFromFunction(Addr at, Addr ip)
{
    (void)ip;
    uint32_t n = load32(ctx + 0x50);
    const Addr frames = load32(ctx + 0x4C);
    const uint32_t scopeKey = load32(scope() + 0x14);
    const Addr rec = frames + n * 24 - 24;
    const Addr saved = load32(rec + 4);
    const uint32_t saved44 = load32(rec);
    const Addr keep = saved;                                                  /* (0 when there is none: as the game) */
    if (saved) { store32(saved, load32(saved) + 1); n = load32(ctx + 0x50); }
    const Addr retIp = load32(rec + 0x14);
    const uint32_t mark8 = load32(rec + 8), markC = load32(rec + 0xC), mark10 = load32(rec + 0x10);
    const Addr inRec = load32(frames + n * 24 - 24 + 4);
    if (inRec) {
        const uint32_t rc = load32(inRec) - 1;
        store32(inRec, rc);
        if (rc == 0) toPool(inRec, inRec, kFreeBlock, 0x00107D2C, -0x7FE0);
    }
    n = load32(ctx + 0x50);
    store32(ctx + 0x50, n - 1);
    a(3, Z(ctx)); a(4, Z(scopeKey)); a(5, Z(load32(keep + 0x14)));
    call(kRemoveLast, 0x00105A38);
    const uint32_t bytes = load8(at + 2);
    if (bytes) {
        const Addr to = mark8 - load8(at + 1) + load32(ctx + 0x14);
        memcpyGame(to, top() - bytes, bytes, 0x00107C24);
        const uint32_t kind = load8(at + 3);
        if (counted(kind)) enterRef(to, kind, 0x00107C58, 0x00107C68);
    }
    const Addr cur = scope();
    const uint32_t rcKeep = load32(keep) + 1;
    store32(ctx + 0x44, saved44);
    store32(keep, rcKeep);
    release(cur, 0x00107D5C);
    store32(ctx + 0x48, saved);
    a(3, Z(ctx + 0x14)); a(4, S(markC)); a(5, S(mark8)); a(6, S(mark10));
    call(kResetWindow, 0x00105A94);
    store32(ctx + 0x10, retIp);
    if (!retIp) { a(3, Z(ctx)); a(4, 7); call(kStateSet, 0x0010801C); }
    const uint32_t rc = load32(keep) - 1;
    store32(keep, rc);
    if (rc == 0) toPool(keep, saved, kFreeBlock, 0x00105ABC, -0x7FE0);
}

/* one instruction (IP already past its first word). false: not an instruction (the fault) */
bool Vm::step(uint32_t op, Addr at, Addr ip)
{
    const auto b = [&](int k) { return (uint32_t)load8(at + (uint32_t)k); };
    const auto h = [&]() { return load16(at + 2); };
    switch (op) {
    case 0x00: case 0x6C: case 0x6D: case 0x87: return true;
    case 0x0B: case 0x84: case 0x85: case 0x86: case 0x88: case 0x9C: case 0x9D: setIp(ip + 4); return true;
    case 0x82: case 0x83:
        setIp(ip + 0xC);
        if (load8(at) == 0x83) setIp(ip + 0x10);
        return true;
    case 0x9A: case 0x9B: setIp(ip + (op == 0x9A ? 0xC : 0x10)); return true;

    case 0x01: {
        const uint32_t n = b(1);
        append(ip, n, b(2));
        setIp((n + load32(ctx + 0x10) + 3) & ~3u);
        return true;
    }
    case 0x02: append(at + 1, 1, 1); return true;
    case 0x03: {
        const uint32_t off = b(2);
        setIp(ip + 4);
        const uint32_t n = load32(ctx + 0x50);
        const Addr rec = load32(ctx + 0x4C) + n * 24 - 24;
        const Addr base = load32(ctx + 0x14);
        const uint32_t kind = b(3);
        const uint32_t key = load32(ip);
        const Addr var = load32(rec + 8) - off + base;
        if (counted(kind)) { a(3, Z(scope())); a(4, S(key)); a(5, Z(var)); a(6, Z(kind)); call(kInsertInterval, 0x00107AAC); }
        else { a(3, Z(scope())); a(4, S(key)); a(5, Z(var)); a(6, Z(b(1))); call(kAppendBytes, 0x00104E28); }
        return true;
    }
    case 0x04: {
        setIp(ip + 4);
        const uint32_t key = load32(ip);
        setIp(ip + 4 + b(2));
        const int32_t kind = (int8_t)b(3);
        if (counted((uint32_t)kind)) {
            a(3, Z(scope())); a(4, S(key)); a(5, Z(load32(ctx + 0x10))); a(6, S((uint32_t)kind));
            call(kInsertInterval, 0x00107AC8);
        } else {
            a(3, Z(scope())); a(4, S(key)); a(5, Z(load32(ctx + 0x10))); a(6, Z(b(1)));
            call(kAppendBytes, 0x00104E80);
        }
        setIp((b(1) + load32(ctx + 0x10) + 3) & ~3u);
        return true;
    }
    case 0x05: case 0x06: {
        setIp(ip + 4);
        const uint32_t key = load32(ip);
        a(3, Z(ctx)); a(4, Z(b(2)));
        const Addr node = (Addr)call(kNthNode, 0x00104EC0);
        const uint32_t size = typeSize(b(1));
        const Addr var = top() - size;
        const uint32_t kind = b(1);
        a(3, Z(node)); a(4, S(key)); a(5, Z(var));
        if (!counted(kind)) { a(6, S(size)); call(kAppendBytes, 0x00107BEC); }
        else if ((int32_t)load8(at) <= 5) { a(6, Z(kind)); call(kInsertInterval, 0x00107B44); }
        else { a(6, Z(kind)); call(kInsertChecked, 0x00104F14); }
        pop((int32_t)(size + b(3)));
        return true;
    }
    case 0x07: {
        setIp(ip + 4);
        const uint32_t off = load32(ip);
        a(3, Z(ctx)); a(4, Z(b(2)));
        const Addr node = (Addr)call(kNthNode, 0x00104F4C);
        const uint32_t n = b(1);
        memcpyGame(top() - n, off + load32(node + 0x2C), n, 0x00104F74);
        return true;
    }
    case 0x08: case 0x09: {
        const Addr obj = (Addr)call(kPoolAlloc, 0x00104F80);
        addRef(obj);
        const Addr parent = scope();
        addRef(parent);
        release(load32(obj + 0xC), 0x00107CD4);
        store32(obj + 0xC, parent);
        store32(obj + 0x10, load32(scope() + 0x10));
        a(3, Z(obj)); a(4, Z(h())); a(5, 0);
        call(kSetBuffer, 0x0010500C);
        const uint32_t v = load8(ctx + 0xC) ? load32(ctx + 4) : load32(scope() + 0x14);
        const Addr now = load32(ctx + 0x10);
        store32(obj + 0x14, v);
        setIp(now + 4);
        store8(ctx + 0xC, 0);
        if (load8(at) == 8) {
            const uint32_t words = load32(now + 4);
            setIp(now + 8);
            a(3, Z(ctx + 0x14)); a(4, S(words)); a(5, 0x10);
            call(kReserveStream, 0x00107EC8);
        }
        const Addr cur = scope();
        store32(obj, load32(obj) + 1);
        release(cur, 0x00107D00);
        const uint32_t rc = load32(obj);
        store32(ctx + 0x48, obj);
        store32(obj, rc - 1);
        if (rc - 1 == 0) toPool(obj, obj, kFreeBlock, 0x00105094, -0x7FE0);
        return true;
    }
    case 0x0A: {
        const Addr cur = scope();
        const Addr parent = load32(cur + 0xC);
        addRef(parent);
        if (cur) {
            const uint32_t rc = load32(cur) - 1;
            store32(cur, rc);
            if (rc == 0) { store32(ctx + 0x48, parent); toPool(cur, cur, kFreeBlock, 0x001079B8, -0x7FE0); return true; }
        }
        store32(ctx + 0x48, parent);
        return true;
    }
    case 0x0C: a(3, Z(scope())); a(4, Z(h())); call(kTrimFront, 0x001050C4); return true;
    case 0x0D: {
        const uint32_t kind = b(1), n = h();
        const Addr p = top() - (n + typeSize(kind));
        a(3, Z(ctx + 0x30)); a(4, Z(p)); a(5, Z(kind)); call(kSearchInsert, 0x00105110);
        a(3, Z(p)); a(4, Z(kind)); call(kIntervalOp, 0x00105120);
        pop((int32_t)n);
        return true;
    }
    case 0x0E: case 0x18: {                                                   /* a variable made, data copied into it */
        const bool e = op == 0x0E;
        setIp(ip + (e ? 4 : 8));
        const uint32_t off = load32(ip);
        const int32_t type = decodeType(h(), e ? 0x0010514C : 0x001057C8);
        if (!makeVariable(false, type, b(1), e ? 0x0010516C : 0x001057E8)) return true;
        const Addr to = off + load32(sp + 0x84), from = load32(sp + 0x88);
        memcpyGame(to, from, storedSize((uint32_t)type) & 0xFF, e ? 0x001051A0 : 0x0010581C);
        return true;
    }
    case 0x0F: case 0x16: {                                                   /* ... copied out of it */
        const bool f = op == 0x0F;
        setIp(ip + (f ? 4 : 8));
        const uint32_t off = load32(ip);
        const int32_t type = decodeType(h(), f ? 0x001051C0 : 0x001056E0);
        if (!makeVariable(true, type, b(1), f ? 0x001051E0 : 0x00105700)) return true;
        const Addr from = off + load32(sp + 0x84), to = load32(sp + 0x88);
        memcpyGame(to, from, typeSize((uint32_t)type) & 0xFF, f ? 0x00105214 : 0x00105734);
        return true;
    }
    case 0x10: {
        const Addr t = top();
        setIp(ip + 4);
        const uint32_t key = load32(ip);
        const Addr slot = t - b(1);
        const Addr obj = load32(slot);
        const int32_t type = decodeType(h(), 0x00105248);
        if (!obj) { complain(2, 0x00107F38); return true; }
        store32(sp + 0x90, 0);
        const Addr tree = load32(obj + 0x10);
        if (!tree) { complain(2, 0x00107C70); return true; }
        a(3, Z(tree)); a(4, S(key)); a(5, Z(h())); a(6, Z(sp + 0x90)); a(7, Z(sp + 0x8C));
        call(kWalkParents, 0x00105288);
        const Addr found = load32(sp + 0x90);
        if (!found) { complain(2, 0x00107C70); return true; }
        if (!load32(found + 0x2C)) return true;
        const uint32_t size = typeSize((uint32_t)type), al = typeAlign((uint32_t)type) & 0xFF;
        const Addr var = alignUp(slot + al + 3, al);
        a(3, Z(load32(sp + 0x90))); a(4, S(load32(sp + 0x8C))); a(5, Z(var));
        if (counted((uint32_t)type)) { a(6, S((uint32_t)type)); call(kInsertChecked, 0x00107FFC); }
        else { a(6, Z(size & 0xFF)); call(kAppendBytes, 0x0010530C); }
        return true;
    }
    case 0x11: {
        setIp(ip + 4);
        const uint32_t key = load32(ip);
        const int32_t type = decodeType(h(), 0x0010532C);
        const uint32_t size = typeSize((uint32_t)type) & 0xFF;
        const Addr to = top() - b(1);
        const Addr obj = load32((to + size + 3) & ~3u);
        if (!obj) { complain(2, 0x00107FC0); return true; }
        store32(sp + 0x90, 0);
        store32(sp + 0x8C, 0);
        const Addr tree = load32(obj + 0x10);
        if (tree) { a(3, Z(tree)); a(4, S(key)); a(5, Z(h())); a(6, Z(sp + 0x90)); a(7, Z(sp + 0x8C)); call(kWalkParents, 0x0010539C); }
        const Addr found = load32(sp + 0x90);
        if (!found) { complain(2, 0x00107F14); return true; }
        const Addr d = load32(found + 0x2C);
        if (!d) { memsetGame(to, storedSize((uint32_t)type) & 0xFF, 0x00107AF8); return true; }
        memcpyGame(to, d + load32(sp + 0x8C), storedSize((uint32_t)type) & 0xFF, 0x001053E0);
        return true;
    }
    case 0x12: {
        const Addr owner = load32(ctx + 4);
        setIp(ip + 4);
        const Addr x = load32(owner + 0x10);
        const uint32_t key = load32(ip);
        const Addr y = x ? load32(x + 0xC) : 0;
        if (y) {
            const uint32_t rc = load32(y);                                    /* (a reference taken and given back) */
            store32(y, rc);
            if (rc == 0) toPool(y, y, kFreeBlock, 0x00107D90, -0x7FE0);
            a(3, Z(y)); a(4, S(key)); a(5, 0x15);
            const Addr found = (Addr)call(kOffsetWalk, 0x0010543C);
            const Addr to = top() - 0x10;
            if (found) {
                uint8_t v[16];
                for (int i = 0; i < 16; i++) v[i] = load8(found + (uint32_t)i);
                for (int i = 0; i < 16; i++) store8(to + (uint32_t)i, v[i]);
                enterRef(to, 0x15, 0x001054EC, 0x001054FC);
                return true;
            }
            memsetGame(to, typeSize(0x15), 0x00107A74);
            return true;
        }
        memsetGame(top() - 0x10, typeSize(0x15), 0x00107A74);
        return true;
    }
    case 0x13: case 0x14: case 0x15: case 0x17: {                             /* a variable made, converted into it */
        const bool aligned = op == 0x13 || op == 0x17;
        uint32_t w0, w1;
        int32_t type;
        if (op == 0x13 || op == 0x14) {
            const Addr keep = sp + (op == 0x13 ? 0xB4 : 0xBC);
            store32(keep, load32(ip));
            store32(keep + 4, load32(ip + 4));
            setIp(ip + 8);
            type = decodeType(h(), op == 0x13 ? 0x00105528 : 0x001055FC);
            if (!makeVariable(!aligned, type, b(1), op == 0x13 ? 0x00105548 : 0x0010561C)) return true;
            w0 = load32(keep); w1 = load32(keep + 4);
        } else {
            setIp(ip + 4);
            const Addr p = load32(ip);
            type = decodeType(h(), op == 0x15 ? 0x0010566C : 0x00105754);
            if (!makeVariable(!aligned, type, b(1), op == 0x15 ? 0x0010568C : 0x00105774)) return true;
            w0 = load32(p); w1 = load32(p + 4);
        }
        const Addr copyAt = sp + (op == 0x13 ? 0x9C : op == 0x14 ? 0x94 : op == 0x15 ? 0xC4 : 0xA4);
        a(3, Z(load32(sp + 0x84))); a(4, ((uint64_t)w0 << 32) | w1); a(5, S((uint32_t)type)); a(6, Z(load32(sp + 0x88)));
        store32(copyAt, w0); store32(copyAt + 4, w1);
        call(aligned ? kByType : kByTypeTable, op == 0x13 ? 0x0010557C : op == 0x14 ? 0x00105650 : op == 0x15 ? 0x001056C4 : 0x001057AC);
        return true;
    }
    case 0x19: case 0x1A: case 0x1C: case 0x1D: {
        const uint32_t arg = (op == 0x19 || op == 0x1A) ? load32(top() - 4) : 0;
        a(3, Z(ctx)); a(4, Z(at)); a(5, Z(arg));
        const bool one = op == 0x19 || op == 0x1C;
        call(one ? kDeserRef : kDeserArray, op == 0x19 ? 0x00105840 : op == 0x1A ? 0x00105860 : op == 0x1C ? 0x00105874 : 0x00105888);
        return true;
    }
    case 0x1B: case 0x22: callFunction(at, ip); return true;
    case 0x24: returnFromFunction(at, ip); return true;
    case 0x1E: pop((int32_t)b(1)); return true;
    case 0x1F: store32(ctx + 0x28, top() + b(1)); return true;
    case 0x20: {
        const uint32_t n = b(1), k = b(3) + n, all = k + b(2);
        const Addr t = top(), from = t - k, to = t - all;
        moveBytes(to, from, n);
        a(3, Z(ctx + 0x30)); a(4, Z(to)); a(5, Z(from)); a(6, Z(n));
        call(kShiftIntervals, 0x00105908);
        return true;
    }
    case 0x21: memsetGame(top() - b(1), b(1), 0x0010592C); return true;
    case 0x23: {
        const Addr p = top() - 0x10;
        store32(p + 8, scope());
        enterRef(p, 0x15, 0x0010595C, 0x0010596C);
        return true;
    }
    case 0x25: {
        const uint32_t k = b(1);
        const Addr base = load32(ctx + 0x14);
        const Addr rec = load32(ctx + 0x4C) + load32(ctx + 0x50) * 24 - 24;
        if (load8(load32(rec + 8) - k + base)) setIp(jumpTarget(ip, h()));
        return true;
    }
    case 0x26: setIp(jumpTarget(ip, h())); return true;
    case 0x27: case 0x28: case 0x29:
        if (load8(top() - 1) != (op == 0x29 ? 1u : 0u)) { pop(1); return true; }
        setIp(jumpTarget(ip, h()));
        if (load8(at) == 0x27) pop(1);
        return true;
    case 0x2A: {
        const Addr p = top() - 8;
        const Addr arr = load32(p);
        const uint32_t i = load32(p + 4) + 1;
        store32(p + 4, i);
        if (arr && (int32_t)load32(arr + 4) > (int32_t)i) return true;
        setIp(jumpTarget(ip, h()));
        return true;
    }
    case 0x2B: {
        const Addr p = top() - 8;
        const uint32_t size = typeSize(load32(load32(p) + 8)) & 0xFF;
        const uint32_t i = load32(p + 4);
        const Addr arr = load32(p);
        const uint32_t type = load32(arr + 8);
        const Addr elem = size * i + load32(arr);
        a(3, Z(scope())); a(4, Z(h())); a(5, Z(elem));
        if (counted(type)) { a(6, S(type)); call(kInsertInterval, 0x00106034); }
        else { a(6, S(size)); call(kAppendBytes, 0x00107A90); }
        return true;
    }
    case 0x2C: {
        const Addr slot = top() - b(1);
        const uint32_t size = typeSize(b(2)) & 0xFF;
        const Addr t = top();
        Addr arr = load32(slot);
        if (!arr) {
            a(3, S(load32(load32(slot + 4) + 4))); a(4, Z(b(2)));
            store32(slot, (uint32_t)call(kArrayZeroed, 0x00108034));
            enterRef(slot, 0x17, 0x00108050, 0x00108060);
            arr = load32(slot);
        }
        a(3, Z(arr)); a(4, Z(t - size));
        call(kArrayPushBack, 0x00106088);
        pop((int32_t)b(1) - 12);
        return true;
    }
    case 0x2D: {
        const Addr t = top();
        if (load8(t - 1)) {
            const Addr p = t - 0xD;
            const Addr proto = load32(p + 4);
            if (!load32(p)) {
                a(3, S(load32(proto + 4))); a(4, S(load32(proto + 8)));
                store32(p, (uint32_t)call(kArrayZeroed, 0x00108128));
                enterRef(p, 0x17, 0x00108144, 0x00108154);
            }
            const uint32_t type = load32(proto + 8), i = load32(p + 8);
            const uint32_t size = typeSize(type) & 0xFF;
            const Addr d = load32(proto);
            a(3, Z(load32(p))); a(4, Z(i * size + d));
            call(kArrayPushBack, 0x0010610C);
        }
        pop((int32_t)typeSize(1));
        return true;
    }

    /* ---- arithmetic on the top of the stack ---- */
    case 0x2E: case 0x34: case 0x3C: case 0x46: case 0x4D: case 0x63: case 0x64: case 0x65: case 0x67: {
        const Addr p = top() - 0xC;
        const int32_t x = (int32_t)load32(p + 4), y = (int32_t)load32(p + 8);
        const bool bad = y == 0 || (x == INT32_MIN && y == -1);               /* divw: the translated game's 0 */
        int32_t r;
        switch (op) {
        case 0x2E: r = (int32_t)((uint32_t)x + (uint32_t)y); break;
        case 0x34: r = (int32_t)((uint32_t)x - (uint32_t)y); break;
        case 0x3C: r = (int32_t)((uint32_t)x * (uint32_t)y); break;
        case 0x46: r = bad ? 0 : x / y; break;
        case 0x4D: r = (int32_t)((uint32_t)x - (uint32_t)(bad ? 0 : x / y) * (uint32_t)y); break;
        case 0x63: r = x & y; break;
        case 0x64: r = x | y; break;
        case 0x65: r = x >= y ? x : y; break;
        default: r = x <= y ? x : y; break;
        }
        store32(p, (uint32_t)r);
        return true;
    }
    case 0xA6: { const Addr p = top() - 4; store32(p, ~load32(p)); return true; }
    case 0x2F: case 0x35: case 0x3D: case 0x47: {
        const Addr p = top() - 0xC;
        const float x = loadFloat(p + 4), y = loadFloat(p + 8);
        const float r = op == 0x2F ? x + y : op == 0x35 ? x - y : op == 0x3D ? x * y : x / y;
        storeFloat(p, ppcFloat(r, x, y));
        checkFloats(op, p, 1);
        return true;
    }
    case 0x4E: {
        const Addr p = top() - 0xC;
        c->fpr[1] = loadFloat(p + 4);
        c->fpr[2] = loadFloat(p + 8);
        call(kFmod, 0x00107290);
        storeFloat(p, (float)c->fpr[1]);
        checkFloats(op, p, 1);
        return true;
    }
    case 0x66: case 0x68: {                                                   /* fsel(x - y, ...): NaN takes the second */
        const Addr p = top() - 0xC;
        const uint32_t xw = load32(p + 4), yw = load32(p + 8);
        const bool ge = (double)floatOf(xw) - (double)floatOf(yw) >= 0.0;
        store32(p, op == 0x66 ? (ge ? xw : yw) : (ge ? yw : xw));
        checkFloats(op, p, 1);
        return true;
    }
    case 0x30: case 0x36: {                                                   /* int +/- the rounded minutes * 1440 */
        const Addr p = top() - 0xC;
        const float scale = loadFloat(data - 0x7F80), half = loadFloat(data - 0x7F78);
        const uint32_t k = fctiwz(fmaf(loadFloat(p + 8), scale, half));
        const uint32_t x = load32(p + 4);
        store32(p, op == 0x30 ? x + k : x - k);
        return true;
    }
    case 0x37: {
        const Addr p = top() - 0xC;
        const int32_t d = (int32_t)(load32(p + 4) - load32(p + 8));
        storeFloat(p, (float)d * loadFloat(data - 0x7F90));
        checkFloats(op, p, 1);
        return true;
    }
    case 0x70: { const Addr p = top() - 8; storeFloat(p, (float)(int32_t)load32(p + 4)); return true; }     /* (never a NaN) */
    case 0x72: { const Addr p = top() - 8; store32(p, fctiwz(loadFloat(p + 4))); return true; }
    case 0x73: { const Addr p = top() - 8; store32(p, load8(p + 4)); return true; }
    case 0x4F: case 0x50: case 0x51: case 0x52: case 0x53: case 0x54:
    case 0x5B: case 0x5C: case 0x5D: case 0x5E: case 0x5F: case 0x60: {
        const Addr p = top() - 0xC;
        const int32_t x = (int32_t)load32(p + 4), y = (int32_t)load32(p + 8);
        bool r;
        switch (op) {
        case 0x4F: case 0x5B: r = x < y; break;
        case 0x50: case 0x5C: r = x <= y; break;
        case 0x51: case 0x5D: r = x > y; break;
        case 0x52: case 0x5E: r = x >= y; break;
        case 0x53: case 0x5F: r = x == y; break;
        default: r = x != y; break;
        }
        store8(p, r);
        return true;
    }
    case 0x55: case 0x56: case 0x57: case 0x58: case 0x59: case 0x5A: {
        const Addr p = top() - 0xC;
        const float x = loadFloat(p + 4), y = loadFloat(p + 8);
        const bool r = op == 0x55 ? x < y : op == 0x56 ? x <= y : op == 0x57 ? x > y : op == 0x58 ? x >= y : op == 0x59 ? x == y : !(x == y);
        store8(p, r);
        return true;
    }
    case 0x61: case 0x62: {
        const Addr p = top() - 3;
        const uint32_t x = load8(p + 1) ^ load8(p + 2);
        store8(p, op == 0x61 ? x == 0 : x != 0);
        return true;
    }
    case 0x6B: { const Addr p = top() - 1; store8(p, load8(p) ^ 1); return true; }
    case 0x71: case 0x9E: {
        const Addr p = top() - b(1);
        const uint32_t al = typeAlign(2) & 0xFF;
        store8(p, load32(alignUp(al + p, al)) != 0);
        return true;
    }

    /* ---- vectors and matrices ---- */
    case 0x31: case 0x32: case 0x38: case 0x39: case 0x3A: case 0xA7: case 0xA8: case 0xA9: case 0xAA: {
        const Addr p = top() - 0x30;
        const Vec x = loadVec(p + 0x10), y = loadVec(p + 0x20);
        storeVec(p, (op == 0x31 || op == 0x32) ? vAdd(x, y) : op <= 0x3A ? vSub(x, y) : op <= 0xA8 ? vMax(x, y) : vMin(x, y));
        checkVecs(op, p, 1);
        return true;
    }
    case 0x33: case 0x3B: {
        const Addr t = top(), out = t - 0xC0, m = t - 0x80, n = t - 0x40;
        Vec r[4];
        for (int i = 0; i < 4; i++) {
            const Vec x = loadVec(m + 16u * (uint32_t)i), y = loadVec(n + 16u * (uint32_t)i);
            r[i] = op == 0x33 ? vAdd(x, y) : vSub(x, y);
        }
        for (int i = 0; i < 4; i++) storeVec(out + 16u * (uint32_t)i, r[i]);
        checkVecs(op, out, 4);
        return true;
    }
    case 0x3E: case 0x43: case 0x44: case 0x45: {
        const Addr p = top() - 0x30;
        const Vec s = splat(loadFloat(p + 0x20)), v = loadVec(p + 0x10);
        storeVec(p, op == 0x3E ? vMulAdd(s, v, zero()) : vMulAdd(v, s, zero()));
        checkVecs(op, p, 1);
        return true;
    }
    case 0x48: case 0x4A: case 0x4B: case 0x4C: {
        const Addr p = top() - 0x30;
        storeVec(p, overScalar(loadVec(p + 0x10), loadFloat(p + 0x20)));
        checkVecs(op, p, 1);
        return true;
    }
    case 0x3F: case 0x40: {                                                   /* by the rows of a 3x3 / a 4x3 */
        const Addr t = top(), out = t - 0x60, m = t - 0x40;
        const Vec v = loadVec(out + 0x10);
        Vec r = vMulAdd(loadVec(m), lane<0>(v), zero());
        r = vMulAdd(loadVec(m + 0x10), lane<1>(v), r);
        r = vMulAdd(loadVec(m + 0x20), lane<2>(v), r);
        if (op == 0x40) r = vAdd(r, loadVec(m + 0x30));
        storeVec(out, r);
        checkVecs(op, out, 1);
        return true;
    }
    case 0x41: {
        const Addr t = top(), out = t - 0xC0, m = t - 0x80, n = t - 0x40;
        const Vec n0 = loadVec(n), n1 = loadVec(n + 0x10), n2 = loadVec(n + 0x20), n3 = loadVec(n + 0x30);
        Vec r[4];
        for (int i = 0; i < 4; i++) {
            const Vec row = loadVec(m + 16u * (uint32_t)i);
            r[i] = vMulAdd(n2, lane<2>(row), vMulAdd(n1, lane<1>(row), vMulAdd(n0, lane<0>(row), zero())));
        }
        r[3] = vAdd(r[3], n3);
        for (int i = 0; i < 4; i++) storeVec(out + 16u * (uint32_t)i, r[i]);
        checkVecs(op, out, 4);
        return true;
    }
    case 0x42: case 0x49: {                                                   /* rows * s (42) or / s (49); row 3 w = 1 first */
        const Addr t = top(), out = t - 0x90, m = t - 0x50;
        const float s = loadFloat(out + 0x80);
        const float k = op == 0x42 ? s : ppcFloat(loadFloat(data - 0x7F70) / s, 1.0f, s);
        const Vec ks = splat(k);
        const Vec m0 = xyz(loadVec(m)), m1 = xyz(loadVec(m + 0x10)), m2 = xyz(loadVec(m + 0x20));
        const Vec m3 = _mm_blend_ps(loadVec(m + 0x30), splat(oneF()), 8);
        const Vec r3 = vMulAdd(m3, ks, zero()), r0 = vMulAdd(ks, m0, zero()), r1 = vMulAdd(ks, m1, zero()), r2 = vMulAdd(ks, m2, zero());
        storeVec(out + 0x30, r3); storeVec(out, r0); storeVec(out + 0x10, r1); storeVec(out + 0x20, r2);
        checkVecs(op, out, 4);
        return true;
    }
    case 0x75: {
        const Addr p = top() - 0x30;
        store32(p, load32(((p + 0x10) & ~15u) + 4 * (load32(p + 0x20) & 3)));
        checkFloats(op, p, 1);
        return true;
    }
    case 0x76: {
        const Addr p = top() - 0x60;
        const int32_t row = (int32_t)load32(p + 0x50);
        if (row > 2) storeVec(p, _mm_blend_ps(loadVec(p + 0x40), splat(oneF()), 8));
        else storeVec(p, loadVec(p + (uint32_t)(row * 16 + 16)));
        checkVecs(op, p, 1);
        return true;
    }
    case 0x77: {
        const Addr p = top() - 0x60;
        const int32_t row = (int32_t)load32(p + 0x50);
        const uint32_t col = load32(p + 0x54);
        store32(p, load32(((p + (uint32_t)(row * 16 + 16)) & ~15u) + 4 * (col & 3)));
        checkFloats(op, p, 1);
        return true;
    }
    case 0xA0: case 0xA1: {
        const Addr p = top() - 0x18;
        store32(p, load32(p + (uint32_t)(int32_t)(load32(p + 0x14) * 4) + 4));
        checkFloats(op, p, 1);
        return true;
    }

    /* ---- arrays ---- */
    case 0x74: {
        const Addr slot = top() - b(2);
        const Addr arr = load32(slot);
        const int32_t i = (int32_t)load32(slot + 4);
        if (!arr || (int32_t)load32(arr + 4) <= i || i < 0) { complain(2, 0x001079EC); return true; }
        const uint32_t size = typeSize(load32(arr + 8)) & 0xFF;
        memcpyGame(top() - b(1), (uint32_t)i * size + load32(arr), size, 0x00106334);
        return true;
    }
    case 0x78: {
        const uint32_t n = b(1), type = b(2);
        const uint32_t bytes = (n * (typeSize(type) & 0xFF) + 3) & ~3u;
        const uint32_t al = typeAlign(type) & 0xFF;
        const Addr t = top();
        Addr arr = 0;
        if ((int32_t)n > 0) {
            a(3, 0x10); arr = (Addr)call(kAlloc16, 0x001063D4);
            a(3, Z(arr)); a(4, S(n)); a(5, Z(t - bytes)); a(6, Z(type)); call(kArrayInit, 0x001063F4);
        }
        store32(t - (bytes + alignUp(al + 3, al)), arr);
        return true;
    }
    case 0x79: { const Addr p = top() - 8; const Addr arr = load32(p + 4); store32(p, arr ? load32(arr + 4) : 0); return true; }
    case 0x80: { const Addr p = top() - 8; const Addr arr = load32(p + 4); store8(p, arr ? load32(arr + 4) == 0 : 1); return true; }
    case 0x7A: {
        const Addr p = top() - 0xC;
        const Addr x = load32(p + 4);
        if (!x) { store32(p, load32(p + 8)); return true; }
        const Addr y = load32(p + 8);
        if (!y) { store32(p, x); return true; }
        const uint32_t nx = load32(x + 4), ny = load32(y + 4), dx = load32(x), dy = load32(y), type = load32(x + 8);
        Addr r = 0;
        if ((int32_t)(nx + ny) > 0) {
            a(3, 0x10); r = (Addr)call(kAlloc16, 0x001064A0);
            a(3, Z(r)); a(4, S(nx)); a(5, S(ny)); a(6, Z(dx)); a(7, Z(dy)); a(8, S(type)); call(kArrayConcat, 0x001064C4);
        }
        store32(p, r);
        return true;
    }
    case 0x7B: case 0x7C: {
        const Addr p = top() - b(1);
        const uint32_t al = typeAlign(b(2)) & 0xFF;
        const Addr v = alignUp(al + p + (op == 0x7C ? 3 : 0), al);
        const Addr arr = load32((v + (typeSize(b(2)) & 0xFF) + 3) & ~3u);
        if (op == 0x7B) {
            if (!arr) { store8(p, 0); return true; }
            a(3, Z(arr)); a(4, Z(v)); store8(p, (uint8_t)call(kArrayContains, 0x00106570));
        } else {
            if (!arr) { store32(p, 0xFFFFFFFFu); return true; }
            a(3, Z(arr)); a(4, Z(v)); store32(p, (uint32_t)call(kArrayFind, 0x00105C58));
        }
        return true;
    }
    case 0x7E: { const Addr p = top() - 8; a(3, Z(load32(p + 4))); store32(p, (uint32_t)call(kArrayShuffle, 0x00105C7C)); return true; }
    case 0x7F: {
        const Addr arr = load32(top() - b(2));
        if (!arr) { complain(2, 0x00107E80); return true; }
        const int32_t r = (int32_t)(uint32_t)call(kRand, 0x00105CB0);
        const int32_t n = (int32_t)load32(arr + 4);
        const uint32_t type = load32(arr + 8);
        const int32_t q = (n == 0 || (r == INT32_MIN && n == -1)) ? 0 : r / n;
        const uint32_t i = (uint32_t)r - (uint32_t)q * (uint32_t)n;
        const uint32_t size = typeSize(type) & 0xFF;
        memcpyGame(top() - b(1), i * size + load32(arr), size, 0x00105D04);
        return true;
    }
    case 0x9F: {
        const Addr p = top() - 0x18;
        a(3, Z(load32(p + 4))); a(4, Z(top() - 0x10));
        store32(p, (uint32_t)call(kArrayClone, 0x00106D8C));
        return true;
    }
    case 0xA2: {
        const Addr p = top() - 8;
        const uint32_t k = h();
        const Addr o = load32(p + 4);
        if (!o) { store32(p, 0); return true; }
        a(3, Z(o));
        const Addr r = (Addr)call(method(o, 0x10), 0x00106E28);
        const int32_t want = (int32_t)(k & 0xFFF), have = (int32_t)load32(r + 4);
        if (have < want) { store32(p, 0); return true; }
        if ((int32_t)load32(load32(data - 0x8000) + (uint32_t)(want * 72) + 8) < have) { store32(p, 0); return true; }
        store32(p, load32(p + 4));
        return true;
    }
    case 0xA3: { const Addr p = top() - 8; a(3, Z(load32(p + 4))); a(4, Z(h() & 0xFFF)); store32(p, (uint32_t)call(kDeepClone, 0x00106A4C)); return true; }
    case 0xA4: {
        const Addr slot = top() - b(1);
        const Addr arr = load32(slot + 4);
        const uint32_t al = typeAlign(b(2)) & 0xFF;
        const Addr elem = alignUp(slot + 4 + al + 3, al);
        Addr r = 0;
        if (!arr) {
            a(3, 0x10); r = (Addr)call(kAlloc16, 0x00107F94);
            a(3, Z(r)); a(4, 1); a(5, Z(elem)); a(6, S(b(2))); call(kArrayInit, 0x00107FB0);
            store32(slot, r);
            return true;
        }
        const int32_t n = (int32_t)load32(arr + 4);
        const Addr d = load32(arr);
        if (n > -1) {
            a(3, 0x10); r = (Addr)call(kAlloc16, 0x00106AD0);
            a(3, Z(r)); a(4, S((uint32_t)n)); a(5, 1); a(6, Z(d)); a(7, Z(elem)); a(8, Z(b(2))); call(kArrayConcat, 0x00106AF4);
        }
        store32(slot, r);
        return true;
    }
    case 0xA5: {
        const Addr p = top() - 8;
        const Addr arr = load32(p + 4);
        const int32_t n = (int32_t)load32(arr + 4) - 1;
        if (n <= 0) { store32(p, 0); return true; }
        const uint32_t type = load32(arr + 8);
        const Addr d = load32(arr);
        const uint32_t size = typeSize(type) & 0xFF;
        a(3, 0x10); const Addr r = (Addr)call(kAlloc16, 0x00106FD0);
        a(3, Z(r)); a(4, S((uint32_t)n)); a(5, Z(d + size)); a(6, S(type)); call(kArrayInit, 0x00106FF0);
        store32(p, r);
        return true;
    }

    /* ---- the rest ---- */
    case 0x6E: {
        const Addr p = top() - (uint32_t)(int32_t)(int8_t)b(1);
        const uint32_t al = typeAlign(b(2)) & 0xFF;
        const Addr v = alignUp(al + p + 7, al);
        store32(p, 0);
        a(3, Z(p)); a(4, Z(v)); a(5, Z(b(2)));
        call(kVariantConvert, 0x001061F4);
        return true;
    }
    case 0x6F: {
        const uint32_t size = typeSize(b(2)) & 0xFF;
        const Addr p = top() - (uint32_t)(int32_t)(int8_t)b(1);
        const uint32_t al = typeAlign(0x14) & 0xFF;
        a(3, Z(alignUp(p + size + al - 1, al))); a(4, Z(p)); a(5, Z(b(2)));
        call(kVariantCompare, 0x00106254);
        return true;
    }
    case 0x81: {
        const uint32_t n = b(1);
        const uint32_t span = (n * 16 + n * 4) / 2;
        a(3, Z(sp + 0x80)); a(4, Z(top() - span)); a(5, S(n));
        call(kMaterialTable, 0x00105D8C);
        const Addr p = top() - (span + 4);
        copy4(p, sp + 0x80);
        enterRef(p, 0x13, 0x00105DD0, 0x00105DE0);
        const Addr tbl = load32(sp + 0x80);
        if (tbl) {
            const uint32_t rc = load32(tbl) - 1;
            store32(tbl, rc);
            if (rc == 0) toPool(tbl, tbl, kFiniContainer, 0x00105E10, -0x7FAC);
        }
        return true;
    }
    case 0x89: {
        const uint32_t w0 = load32(ip);
        const Addr t = top();
        setIp(ip + 8);
        const uint32_t k = b(1);
        const uint32_t w1 = load32(ip + 4);
        const Addr from = t - k;
        if (!from) store32(sp + 0x7C, 0);
        else {
            a(3, 0x10); const Addr obj = (Addr)call(kAlloc16, 0x00106B4C);
            a(3, Z(obj)); a(4, Z(w0)); a(5, Z(w1)); a(6, Z(from)); a(7, S(k)); call(kSerialInit, 0x00106B70);
            store32(sp + 0x7C, obj);
            if (obj) { a(3, Z(obj)); call(kCounterInc, 0x00106B88); }
        }
        const Addr p = top() - b(2);
        copy4(p, sp + 0x7C);
        enterRef(p, 0x16, 0x00106BD8, 0x00106BE8);
        const Addr o = load32(sp + 0x7C);
        if (o) { a(3, Z(o)); call(kReleaseCounted, 0x00106C00); }
        return true;
    }
    case 0x8A: {
        const Addr to = top() - b(1);
        const uint32_t n = b(3);
        const Addr obj = load32((n + to + 3) & ~3u);
        if (!obj) { complain(2, 0x00107E18); return true; }
        memcpyGame(to, b(2) + load32(obj + 0xC), n, 0x0010687C);
        return true;
    }
    case 0x8B: {
        const uint32_t type = b(2);
        const uint32_t size = typeSize(type) & 0xFF;
        const uint32_t size4 = (size + 3) & ~3u;
        const uint32_t al = typeAlign(type) & 0xFF;
        const Addr t = top();
        const Addr obj = load32(t - (size4 + alignUp(al + 3, al)));
        if (!obj) { complain(2, 0x00107DB4); return true; }
        const Addr from = t - size4, to = b(1) + load32(obj + 0xC);
        if (counted(type)) { a(3, Z(to)); a(4, Z(from)); a(5, Z(type)); call(kIntervalOp3, 0x00107B1C); }
        else memcpyGame(to, from, size, 0x00106924);
        return true;
    }
    case 0x93: {
        const Addr p = top() - 4;
        a(3, Z(scope())); a(4, 0);
        Addr o = (Addr)call(kFindChild, 0x00106940);
        if (!o) { complain(7, 0x00107E3C); zero4(p); return true; }
        a(3, Z(o)); a(4, Z(h()));
        o = (Addr)call(kIndexedObject, 0x00106958);
        store32(sp + 0x78, o);
        if (!o) { complain(7, 0x00108180); zero4(p); return true; }
        if (!b(1)) { copy4(p, sp + 0x78); return true; }
        a(3, Z(o));
        const Addr r = (Addr)call(method(o, 0x10), 0x00107B78);
        if ((int32_t)load32(r + 4) == 0x148) {
            const Addr e = load32(sp + 0x78);
            if (e) {
                a(3, Z(e));
                store32(sp + 0x74, (uint32_t)call(kChildren, 0x001080DC));
                copy4(p, sp + 0x74);
                return true;
            }
        }
        a(3, 7);
        if ((uint8_t)call(kComplain, 0x00107B9C)) call(kMarkLast, 0x00108008);
        zero4(p);
        return true;
    }
    case 0x94: {
        const Addr t = top();
        setIp(ip + 4);
        const Addr p = t - 4;
        const uint32_t key = load32(ip);
        a(3, Z(scope())); a(4, 0);
        const Addr o = (Addr)call(kFindChild, 0x001069CC);
        if (!o) { complain(7, 0x00107DD8); zero4(p); return true; }
        a(3, Z(load32(data - 0x7FE4))); a(4, 0x805); a(5, S(key)); a(6, 0); a(7, Z(o));
        const uint32_t r = (uint32_t)call(kAnimByType, 0x001069F0);
        store32(sp + 0x78, r);
        if (!r) complain(7, 0x0010815C);
        copy4(p, sp + 0x78);
        return true;
    }
    case 0x95: {
        const Addr t = top();
        setIp(ip + 8);
        const Addr p = t - 4;
        store32(sp + 0xAC, load32(ip));
        store32(sp + 0x78, 0);
        store32(sp + 0xB0, load32(ip + 4));
        a(3, Z(scope())); a(4, Z(sp + 0x78));
        const Addr o = (Addr)call(kFindChild, 0x00106C60);
        if (!o) { complain(7, 0x00108090); zero4(p); return true; }
        const uint32_t x = load32(sp + 0x78);
        a(3, Z(load32(data - 0x7FE4))); a(4, S(5u - (x != 0))); a(5, Z(sp + 0xAC)); a(6, Z(x)); a(7, Z(o));
        const uint32_t r = (uint32_t)call(kAnimByKey, 0x00106C9C);
        store32(sp + 0x70, r);
        if (!r) complain(7, 0x0010806C);
        copy4(p, sp + 0x70);
        return true;
    }
    case 0x96: a(3, Z(ctx)); a(4, 7); call(kStateSet, 0x00106CE0); return true;
    case 0x98: case 0x99: {
        const Addr t = top();
        setIp(ip + (load8(at) == 0x98 ? 0xC : 0x10));
        const Addr p = t - b(1);
        const int32_t type = decodeType(h(), 0x00106D48);
        memsetGame(p, typeSize((uint32_t)type) & 0xFF, 0x00106D68);
        return true;
    }
    }
    return false;                                                             /* 69 6A 7D 8C-92 97: no instruction */
}

}   /* namespace */

bool script_vm_dispatch(ppu_context* c)
{
    if (__builtin_expect(!s_ready, 0)) readSwitch();
    const uint64_t entryR3 = c->gpr[3], lr = c->lr;
    Vm vm;
    vm.c = c;
    vm.ctx = (Addr)entryR3;
    vm.toc = (uint32_t)c->gpr[2];
    vm.data = load32(vm.toc - 0x7E04);
    const Addr ctx = vm.ctx;
    const Addr running = load32(vm.data - 0x7FA8) + 0x10;                     /* the list of running scripts */
    StackFrame frame(c, 0x1D0 - 0x70);                                        /* the original's frame: its callees see the same places */
    vm.sp = (Addr)c->gpr[1];
    {
        const uint32_t n = load32(running + 4);
        const Addr slot = load32(running) + 4 * n;
        store32(running + 4, n + 1);
        store32(slot, ctx);
    }
    for (;;) {
        if (load32(ctx + 0x6C) != 1) break;
        const Addr at = load32(ctx + 0x10);
        const uint32_t op = load8(at);
        if (__builtin_expect(s_toGame[op], 0)) {                              /* the rest is the game's own loop */
            s_handed[op]++;
            store32(running + 4, load32(running + 4) - 1);
            c->gpr[3] = entryR3;
            c->lr = lr;
            return false;
        }
        s_runs[op]++;
        store32(ctx + 0x10, at + 4);
        if (op > 0xAA || !vm.step(op, at, at + 4)) { store8(ctx + 0x7C, 1); vm.finish(); break; }
        if (load8(ctx + 0x7C)) { vm.finish(); break; }
    }
    store32(running + 4, load32(running + 4) - 1);
    c->gpr[3] = running;
    c->lr = lr;
    return true;
}

void script_vm_report()
{
    int order[256];
    uint64_t total = 0, handed = 0;
    for (int i = 0; i < 256; i++) { order[i] = i; total += s_runs[i]; handed += s_handed[i]; }
    for (int i = 1; i < 256; i++)
        for (int j = i; j > 0 && s_runs[order[j]] + s_handed[order[j]] > s_runs[order[j - 1]] + s_handed[order[j - 1]]; j--) {
            const int t = order[j]; order[j] = order[j - 1]; order[j - 1] = t;
        }
    fprintf(stderr, "[scriptvm] %llu instructions, %llu handed to the game; most frequent:", (unsigned long long)total, (unsigned long long)handed);
    for (int i = 0; i < 24 && s_runs[order[i]] + s_handed[order[i]]; i++)
        fprintf(stderr, " %02X:%llu%s", (unsigned)order[i], (unsigned long long)(s_runs[order[i]] + s_handed[order[i]]), s_handed[order[i]] ? "(game)" : "");
    fprintf(stderr, "\n");
    memset(s_runs, 0, sizeof s_runs);
    memset(s_handed, 0, sizeof s_handed);
}

}   /* namespace game */
