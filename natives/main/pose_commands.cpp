/* The characters' animation pose commands, built on the main thread every frame.
 *
 * A character (here: the owner, the argument a1 of these functions) plays clips: the list at +0x61C, one node per
 * clip, in layers (+0x14), each with a fade (+0x18 start tick, +0x1C end tick, +0x20 weight at the start, +0x24 at
 * the end). Once a frame 0x32C04 asks 0x30158 to turn them into the commands of the SPU's animation job (218): two
 * lists of 16-byte entries in the job's command block (a2):
 *   +0x04 the poses: {pose (an animation), its +0xC, 0, the time in it (frames), 0}; an entry's name is its index | 0x8000
 *   +0x14 the blends: {0, name a, name b, 0, the weight of b, 0}; a blend's name is its index | 0x4000
 * so each layer becomes a tree of blends over sampled poses, the layers blended over each other in order. A clip's
 * definition (+4 -> +0x14, "def") says how: one pose (+0x44 == 1), a weighted set of poses (its player's weights at
 * +0x98; 0x2D288, 0x2D8E4), or poses whose phases are matched first (groups at +0x48; 0x2DC84). Each pose also adds
 * the objects that go with it (0xF3A00: the block's lists +0x24 and +0x34). At the end 0xF3668 copies the lists into
 * the job's ring; 0x32C04 then flips the character's palette records and kicks the job (0xF3DE8).
 * Clips whose weight has dropped to nothing leave the list (0x2FF84) unless they are kept (+0x10 bit 0x80).
 *
 * PC code, not a copy of the PS3's steps (native/main3, 2026-12-21):
 *  - a clip node, its definition, the player's weights and the poses' periods are read once into host values;
 *  - the list counts of the block are held in host variables and stored once (before any call into the game and at
 *    the end); the walk's iterator is kept here too, in the game's registry only for the calls into the game;
 *  - the leaves the original calls are PC code here: the memset of the restart bits, the phase wrap (0x4F4190: fmod
 *    with the PS3's special cases), the commands' marks (0x2C7E4), the pose objects (0xF3A00 with 0x16470, 0xF3440),
 *    and the track compare of 0x25D1C (the game only runs when a track really moves: its footstep events).
 *  What is left of the PS3's: 0x2FF84 for a clip that leaves, 0x25D1C on a new segment, and 0x4F4190 only for fmod's
 *  math error (an infinite phase or a zero period).
 *
 * No job (2026-12-22, PS3_PC_POSE_HOST, pc_pose_host.h): the lists stay where the walk wrote them and the engine takes
 * them from there; nothing is copied into the jobs' ring (0xF3668, 0x33B88, 0xF3B18) and no job is described (0xF3DE8).
 * Those four are for a pose the engine does not take, for PS3_PC_POSE_HOST=0 and for the checks.
 *
 * Same output, not the same bytes: the floats may differ in the last bits (the PS3 fuses multiply-adds); every
 * decision (NaN compares as the PS3's: false), every list entry, every integer and every call into the game (its
 * arguments, its return address) is the original's. */
#include <stdio.h>

#include "pose_commands.h"
#include "math3d.h"
#include "game_functions.h"
#include "trail.h"
#include "nan_check.h"
#include "math_leaves.h"
#include "main3_stats.h"
#include "steps_passed.h"
#include "ps3emu/pc_pose_host.h"

namespace game {
namespace {

/* the game's own functions these use (0x2C7E4 the marks, 0xF3A00 the objects, 0x630538 memset: PC code here) */
enum : uint32_t {
    kMemset = 0x00630538, kUnlinkClip = 0x0002FF84, kMakeBuffers = 0x000F3668, kWrapPhase = 0x004F4190, kSetTrack = 0x00025D1C,
    kPoseCommands = 0x00030158, kVisNode = 0x000F35E0, kVisList = 0x000F38B8, kVisFinish = 0x00033B88, kVisCommands = 0x000F3B18,
    kNoPose = 0x0002D220, kKickPose = 0x000F3DE8,
};
const Addr kClock = 0x00A2C500;                                 /* +4 the game's ticks (1440 a second), +0x24 the other clock's */
const Addr kIterators = 0x00BA3F2C;                             /* the list iterators at work: {+0 where the next node's address is, +4 next} */
const Addr kPoseJobsAt = 0x0099F694;                            /* -> the pose jobs' manager */
const float kSecondsPerTick = __builtin_bit_cast(float, 0x3A360B61u);   /* 1/1440, the game's constant */
const float kTiny = 1e-4f;                                      /* 0x38D1B717 (and -kTiny 0xB8D1B717, the game's) */
const float kLargest = 3.40282347e38f;                          /* 0x7F7FFFFF */
const float kNaN = __builtin_bit_cast(float, 0x7FC00000u);      /* the game's constant at TOC -0x7FA8 */

PC_INLINE uint16_t load16(Addr a) { uint16_t v; memcpy(&v, vm_base + a, 2); return __builtin_bswap16(v); }
PC_INLINE void store16(Addr a, uint16_t v)
{
    if (__builtin_expect(g_ppu_st_pmap[a >> 12] == 1, 1)) {
        const uint16_t b = __builtin_bswap16(v);
        memcpy(vm_base + a, &b, 2);
        __atomic_signal_fence(__ATOMIC_SEQ_CST);
        if (__builtin_expect(__atomic_load_n(&g_ppu_st_pmap[a >> 12], __ATOMIC_RELAXED) != 1, 0)) ppu_store_pm_recheck(a, 2);
        return;
    }
    ppu_lean_st16(a, v);
}
/* n zero bytes at a (the restart bits) */
PC_INLINE void storeZeros(Addr a, uint32_t n)
{
    const uint32_t first = a >> 12, last = (a + n - 1) >> 12;
    if (__builtin_expect(n <= 4096 && g_ppu_st_pmap[first] == 1 && g_ppu_st_pmap[last] == 1, 1)) {
        memset(vm_base + a, 0, n);
        __atomic_signal_fence(__ATOMIC_SEQ_CST);
        if (__builtin_expect(__atomic_load_n(&g_ppu_st_pmap[first], __ATOMIC_RELAXED) != 1 || __atomic_load_n(&g_ppu_st_pmap[last], __ATOMIC_RELAXED) != 1, 0))
            ppu_store_pm_recheck(a, n);
        return;
    }
    for (uint32_t k = 0; k < n; k++) store8(a + k, 0);
}
PC_INLINE uint32_t bitsOf(float f) { uint32_t v; memcpy(&v, &f, 4); return v; }
PC_INLINE float fromBits(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }
PC_INLINE uint64_t wide(int32_t v) { return (uint64_t)(int64_t)v; }               /* extsw */
enum { kGroup = 7 };                                            /* PS3_PC_POSE (main_thread.cpp kGroups), for the NaN check */
/* NaN choice (nan_check.h): fmadds / fnmsubs below take the PS3's order (frA, frB, frC; fnmsub never negates a NaN);
 * a NaN made from numbers is turned into the PS3's 0x7FC00000 where a float leaves (ppcNaN). The plain + - * / keep
 * SSE's operand order: with two NaN operands at once the other NaN's bits could come out; job 218 reads a NaN weight
 * or time as a fault either way (the check below reports it), so those bits matter to nobody. */
/* A NaN made here (0/0, inf - inf, 0 * inf) is x86's default one, 0xFFC00000; the PS3's (and the lift's) is 0x7FC00000.
 * Every float that leaves these functions goes through this; a negation (fneg, which flips a NaN's sign on the PS3
 * too) comes after it (a NaN read from the game keeps its own bits, unless it is exactly 0xFFC00000). */
PC_INLINE float ppcNaN(float f)
{
    uint32_t v; memcpy(&v, &f, 4);
    if (__builtin_expect(v == 0xFFC00000u, 0)) { v = 0x7FC00000u; memcpy(&f, &v, 4); }
    return f;
}
/* a*b + c, fused where the processor can (fmadds). NaNs as the PS3 (and the lift): an input NaN comes out in the order
 * a, c, b (FRA, FRB, FRC); a NaN made here is the positive one */
PC_INLINE float quiet(float x) { uint32_t v; memcpy(&v, &x, 4); v |= 0x00400000u; memcpy(&x, &v, 4); return x; }
PC_INLINE float fusedRaw(float a, float b, float c)
{
#if defined(__FMA__)
    return _mm_cvtss_f32(_mm_fmadd_ss(_mm_set_ss(a), _mm_set_ss(b), _mm_set_ss(c)));
#else
    return a * b + c;
#endif
}
PC_INLINE float fmadd(float a, float b, float c)
{
    const float r = fusedRaw(a, b, c);
    if (__builtin_expect(r != r, 0)) return a != a ? quiet(a) : c != c ? quiet(c) : b != b ? quiet(b) : kNaN;
    return r;
}
/* -(a*b - c) (fnmsubs); a NaN is not negated */
PC_INLINE float fnmsub(float a, float b, float c)
{
    const float r = fusedRaw(a, b, -c);
    if (__builtin_expect(r != r, 0)) return a != a ? quiet(a) : c != c ? quiet(c) : b != b ? quiet(b) : kNaN;
    return -r;
}
/* fmadds rounded once where the result becomes an integer: the product is exact in a double */
PC_INLINE float fmaddForInt(float a, float b, float c)
{
#if defined(__FMA__)
    return fmadd(a, b, c);
#else
    return (float)((double)a * (double)b + (double)c);
#endif
}
/* fctiwz: toward zero, saturating; NaN -> INT_MIN */
PC_INLINE int32_t toIntTruncated(float x)
{
    if (!(x < 2147483648.0f)) return x != x ? INT32_MIN : INT32_MAX;
    return _mm_cvttss_si32(_mm_set_ss(x));
}
PC_INLINE float select(float test, float atLeastZero, float otherwise) { return test >= 0.0f ? atLeastZero : otherwise; }   /* fsel */
/* the game's clamp to 0..1 (two fsel): a NaN becomes 0 */
PC_INLINE float clamp01(float x) { const float m = select(x - 1.0f, 1.0f, x); return select(m, m, 0.0f); }
PC_INLINE float frames(Addr pose) { return (float)((int32_t)load16(pose + 0x10) - 1); }
/* the next phase of k: (k + 1) mod per as divw / mullw / subf leave it (divw by 0 and INT_MIN / -1 give 0 in the lift) */
PC_INLINE int32_t phaseIndex(int32_t k, int32_t per)
{
    const int32_t a = (int32_t)((uint32_t)k + 1u);
    if (per == 0 || (per == -1 && a == INT32_MIN)) return a;
    return a % per;
}

/* ---- the counters (main3_stats.h): machine-independent, off = one branch ------------------------------------ */
Main3Stat s_statClips = {"build_anim_pose_commands: clips (all calls)"};       /* game: its own and its builders' */
Main3Stat s_statCommands = {"build_anim_pose_commands: commands written"};      /* poses + blends; bytes with the objects */
Main3Stat s_statBlendSet = {"build_anim_blend_set: poses"};
Main3Stat s_statWeighted = {"clip_weighted_poses: poses"};
Main3Stat s_statMulti = {"clip_phase_matched_poses: poses"};
Main3Stat s_statFade = {"sample_fade_curve (called by the game)"};
Main3Stat s_statSubmit = {"render_submit_geometry_batch: attachments"};

/* ---- the check's state the PC code looks at (pose_commands_check) ------------------------------------------- */
__thread bool s_holdBack;                                       /* the check's PC pass: no call into the game, nothing to the job */
__thread bool s_gamePass;                                       /* the check's game pass: the builders' hooks run the game's */
struct Removed {
    enum { kRoom = 256 };
    Addr clip[kRoom];
    uint32_t n;
    bool over;
    void note(Addr k) { if (n < kRoom) clip[n++] = k; else over = true; }
    bool has(Addr k) const { for (uint32_t i = 0; i < n; i++) if (clip[i] == k) return true; return false; }
} s_removed;
/* the track words of the phase-matched clips: their values at the start, then what the PC pass would set */
struct Tracks { enum { kRoom = 512 }; Addr at[kRoom]; uint32_t pc[kRoom]; int n; bool unknown; } s_tracks;
void trackNote(Addr slot, int32_t s)
{
    for (int i = 0; i < s_tracks.n; i++)
        if (s_tracks.at[i] == slot) { s_tracks.pc[i] = (uint32_t)s; return; }
    s_tracks.unknown = true;
}
/* the previous clip, as the list is once the ones the check's PC pass holds back are out */
PC_INLINE Addr keptPrev(Addr m)
{
    while (__builtin_expect(s_holdBack, 0) && m && s_removed.has(m)) m = load32(m + 0xC);
    return m;
}

/* ---- a clip and its definition, read once ------------------------------------------------------------------- */
struct ClipNode {
    Addr at, player, source, next, prev;
    uint8_t flags;                                              /* +0x10: 0x80 kept when faded out, 0x40 marks its commands */
    int32_t layer, from, to;                                    /* +0x14, +0x18 +0x1C the fade's ticks */
    float w0, w1, pos, len;                                     /* +0x20 +0x24 the fade's weights, +0x28 the position, +0x2C the length */
};
PC_INLINE ClipNode readClip(Addr at)
{
    uint32_t w[12];
    memcpy(w, vm_base + at, sizeof w);
    for (uint32_t& v : w) v = __builtin_bswap32(v);
    ClipNode k;
    k.at = at; k.player = w[0]; k.source = w[1]; k.next = w[2]; k.prev = w[3];
    k.flags = (uint8_t)(w[4] >> 24);
    k.layer = (int32_t)w[5]; k.from = (int32_t)w[6]; k.to = (int32_t)w[7];
    k.w0 = fromBits(w[8]); k.w1 = fromBits(w[9]); k.pos = fromBits(w[10]); k.len = fromBits(w[11]);
    return k;
}
/* only the fade (+0x18 .. +0x27): 0x2C9B8's other callers hand it records of their own */
PC_INLINE ClipNode readFade(Addr at)
{
    uint32_t w[4];
    memcpy(w, vm_base + at + 0x18, sizeof w);
    for (uint32_t& v : w) v = __builtin_bswap32(v);
    ClipNode k{};
    k.at = at; k.from = (int32_t)w[0]; k.to = (int32_t)w[1]; k.w0 = fromBits(w[2]); k.w1 = fromBits(w[3]);
    return k;
}
PC_INLINE uint8_t flagsOf(Addr clip) { return load8(clip + 0x10); }    /* (read where the game reads it again) */

/* the definition (the source's +0x14): the game's asset data, it does not change while a frame's pose is made */
struct DefInfo {
    Addr at;
    uint32_t objectKey;                                         /* +0x10 */
    Addr entries;                                               /* +0x40: 48 bytes each: +0 -> its poses, +4 its period */
    int32_t count;                                              /* +0x44 */
    Addr groups;                                                /* +0x48: 8 bytes each: +0 which pose of an entry, +2 phases per pose, +4 -> the phases */
    int32_t groupCount;                                         /* +0x4C */
    Addr markers;                                               /* +0x50: frames (u16) */
    int32_t markerCount;                                        /* +0x54 */
    float scale;                                                /* +0x68 */
    uint16_t use;                                               /* +0x70: 1 weighted, 2 phase-matched (0: not used) */
    uint8_t kind;                                               /* +0x72: 2 one pose, 4 a handover, 8 to the first pose, 9 the scale as the time */
};
PC_INLINE DefInfo readDef(Addr d)
{
    uint32_t w[6];
    memcpy(w, vm_base + d + 0x40, sizeof w);
    for (uint32_t& v : w) v = __builtin_bswap32(v);
    DefInfo r;
    r.at = d; r.objectKey = load32(d + 0x10);
    r.entries = w[0]; r.count = (int32_t)w[1]; r.groups = w[2]; r.groupCount = (int32_t)w[3]; r.markers = w[4]; r.markerCount = (int32_t)w[5];
    r.scale = loadFloat(d + 0x68); r.use = load16(d + 0x70); r.kind = load8(d + 0x72);
    return r;
}
PC_INLINE Addr entry(const DefInfo& d, int32_t i) { return d.entries + 48u * (uint32_t)i; }

/* floats of the game's, `step` bytes apart, read once (the first kRoom; the rest straight from the game) */
struct HostFloats {
    enum { kRoom = 64 };
    Addr at;
    uint32_t step;
    int32_t held;
    float v[kRoom];
    void read(Addr a, int32_t n, uint32_t bytes = 4)
    {
        at = a; step = bytes;
        held = n < 0 ? 0 : n > kRoom ? (int32_t)kRoom : n;
        for (int32_t i = 0; i < held; i++) v[i] = loadFloat(a + step * (uint32_t)i);
    }
    float operator[](int32_t i) const { return (uint32_t)i < (uint32_t)held ? v[i] : loadFloat(at + step * (uint32_t)i); }
};

/* 0x2C9B8: the weight at tick t: the start weight before the fade, the end weight after it, a straight line between */
PC_INLINE float fadeAt(const ClipNode& k, int32_t t)
{
    const int32_t t0 = k.from;
    if (t0 > t) return k.w0;
    const int32_t t1 = k.to;
    if (t1 <= t) return k.w1;
    const float done = (float)(int32_t)((uint32_t)t - (uint32_t)t0), length = (float)(int32_t)((uint32_t)t1 - (uint32_t)t0);
    return fmadd(done * kSecondsPerTick / (length * kSecondsPerTick), k.w1 - k.w0, k.w0);
}

/* the engine makes the poses (0: this engine cannot, or one of the two functions here runs translated or is checked) */
const pc_pose_host* s_poseHost;
PC_INLINE bool withoutJob() { return s_poseHost && s_poseHost->mode != 0; }

/* ---- the job's command block: the counts held here, stored before any call into the game and at the end ---- */
enum : uint32_t { kPoses = 0x04, kBlends = 0x14 };
struct Commands {
    Addr at, poseArr, blendArr;
    uint32_t poses, blends;
    uint32_t written, objects;                                  /* entries written, object entries (the counters) */
    explicit Commands(Addr block) : at(block), poseArr(0), blendArr(0), poses(0), blends(0), written(0), objects(0) { open(); }
    void open() { poseArr = load32(at + kPoses); poses = load32(at + kPoses + 4); blendArr = load32(at + kBlends); blends = load32(at + kBlends + 4); }
    void close() const { store32(at + kPoses + 4, poses); store32(at + kBlends + 4, blends); }
    static void put(Addr e, uint32_t w0, uint32_t w1, uint32_t f)
    {
        const uint32_t w[4] = {w0, w1, f, 0};
        storeWords(e, w, 4);
    }
    /* {pose, its +0xC << 16, time, 0}: name index | 0x8000 */
    uint32_t pose(Addr anim, float time, const char* fn)
    {
        const uint32_t i = poses++;
        const Addr e = poseArr + 16u * i;
        put(e, anim, (uint32_t)load16(anim + 0xC) << 16, bitsOf(ppcNaN(time)));
        nanFloats(kGroup, fn, "job 218 pose time (frames)", e + 8, 1);   /* job 218 samples the pose at this time */
        written++;
        return i | 0x8000;
    }
    /* {0 | a, b << 16, weight (fneg'd: negate), 0}: name index | 0x4000 */
    uint32_t blend(int32_t a, int32_t b, float weight, const char* fn, bool negate = false)
    {
        const uint32_t i = blends++;
        const Addr e = blendArr + 16u * i;
        weight = ppcNaN(weight);
        put(e, (uint16_t)a, (uint32_t)(uint16_t)b << 16, bitsOf(negate ? -weight : weight));
        nanFloats(kGroup, fn, "job 218 blend weight", e + 8, 1);         /* job 218 blends by this weight */
        written++;
        return i | 0x4000;
    }
};

/* one call of 0x30158 (or of a builder the game calls itself) */
struct Walk {
    Addr it;                                                    /* the iterator in the game's registry (0: none) */
    Addr cursor;                                                /* its +0: where the next clip's address is (kept here between calls into the game) */
    uint32_t games;                                             /* calls into translated code, every function of the call */
};
struct Pose {                                                   /* one function's share of it */
    ppu_context* c;
    Addr owner;
    Commands* cmd;
    Walk* walk;
    const char* fn;                                             /* its name (the NaN check's: its kFunctions row) */
    uint32_t games, poses;
    Pose(ppu_context* ctx, Addr o, Commands* k, Walk* w, const char* name) : c(ctx), owner(o), cmd(k), walk(w), fn(name), games(0), poses(0) {}
    Pose sub(const char* name) const { return Pose(c, owner, cmd, walk, name); }
    /* a call into the game: what it may read is in the game's memory first, what it may change is read again after */
    void callGame(uint32_t code, uint32_t returnAddress)
    {
        cmd->close();
        if (walk->it) store32(walk->it, walk->cursor);
        call(c, Method{code, (uint32_t)c->gpr[2]}, returnAddress);
        if (walk->it) walk->cursor = load32(walk->it);
        cmd->open();
        games++;
        walk->games++;
    }
};

/* ---- the leaves the original calls, as PC code ------------------------------------------------------------- */

/* 0x2C7E4 (lod, block, name): the commands' marks. The lod's +0x14 says which: a halfword offset at +0xA (the entry's
 * +6 halfword = 1) and one at +0xE (the entry's +0xC byte |= 1). The entry: name & 0x4000 a blend, else a pose; the
 * address as the game makes it, 32-bit (also for name -1, as the game does) */
void markLod(Pose& p, int32_t name)
{
    const Addr d = load32(load32(p.owner + 0x614) + 0x14);
    if (!d) return;
    const uint32_t a = load16(d + 0xA), e = load16(d + 0xE);
    const bool half = a && (uint32_t)(d + 0xA + a) != 0, byte = e && (uint32_t)(d + 0xE + e) != 0;
    if (!half && !byte) return;
    const uint32_t n = (uint32_t)name;
    const Addr at = (n & 0x4000) ? p.cmd->blendArr + ((n & ~0x4000u) << 4) : p.cmd->poseArr + ((n & ~0x8000u) << 4);
    if (half) store16(at + 6, 1);
    if (byte) store8(at + 0xC, (uint8_t)(load8(at + 0xC) | 1));
}

/* 0x16470: does the pose object's table (+0x14: rows {model, definition, object} of 12 bytes, sorted, -1 = any one)
 * take this key? */
PC_INLINE bool objectTakes(Addr object, int32_t model, int32_t def, int32_t index)
{
    const int32_t rows = (int32_t)load32(object + 0x18);
    if (rows <= 0) return false;
    Addr r = load32(object + 0x14);
    for (int32_t k = 0; k < rows; k++, r += 12) {
        const int32_t a = (int32_t)load32(r);
        if (a < model) continue;
        if (a > model) return false;
        const int32_t b = (int32_t)load32(r + 4);
        if (b != -1) {
            if (b < def) continue;
            if (b > def) return false;
        }
        const int32_t o = (int32_t)load32(r + 8);
        if (o == -1) return true;
        if (index == -1) return false;
        if (o < index) continue;
        return o == index;
    }
    return false;
}
/* 0xF3440 (block, size, key): the room of `key` in the job's buffer: the rooms so far (+0x34: {size, key}, the last
 * first; +0 the bytes so far), a new one at the end. Returns its offset */
PC_INLINE int32_t roomFor(Addr block, uint32_t size, uint32_t key)
{
    const Addr rooms = load32(block + 0x34);
    const int32_t n = (int32_t)load32(block + 0x38);
    uint32_t at = load32(block);
    for (int32_t k = n - 1; k >= 0; k--) {
        const Addr e = rooms + 8u * (uint32_t)k;
        at -= load32(e);
        if (load32(e + 4) == key) return (int32_t)at;
    }
    const Addr e = rooms + 8u * (uint32_t)n;
    store32(block + 0x38, (uint32_t)n + 1u);
    store32(e + 4, key);
    store32(e, size);
    const uint32_t old = load32(block);
    store32(block, size + old);
    return (int32_t)old;
}
/* 0xF3A00: the objects of pose `name` (the owner's list +0x65C), keyed by its player's model (+0x10), the definition's
 * +0x10 and the pose's own object (the model's +0x60 list: index i, or the first one): each one that takes the key
 * gets a room and an entry {name, offset} in the block's list +0x24. Most characters have none: one load. */
void addObjects(Pose& p, int32_t name, Addr player, const DefInfo& d, uint32_t i, bool indexed)
{
    const Addr list = p.owner + 0x65C;
    if ((int32_t)load32(list + 4) <= 0) return;
    const Addr model = load32(player + 0x14);
    int32_t object = -1;
    if (indexed) { if (load32(model + 0x64) > i) object = (int32_t)load32(load32(model + 0x60) + 4u * i); }
    else if (load32(model + 0x64)) object = (int32_t)load32(load32(model + 0x60));
    const int32_t modelKey = (int32_t)load32(model + 0x10), defKey = (int32_t)d.objectKey;
    const Addr block = p.cmd->at;
    for (uint32_t k = 0;;) {
        const Addr o = load32(load32(list) + 4u * k);
        k++;
        if (objectTakes(o, modelKey, defKey, object)) {
            const uint32_t key = load32(o + 0x20);
            if (key) {
                const int32_t at = roomFor(block, load16(o + 0x1C), key);
                const uint32_t n = load32(block + 0x28);
                const Addr e = load32(block + 0x24) + 8u * n;
                store32(block + 0x28, n + 1u);
                store32(e + 4, (uint32_t)at);
                store32(e, (uint32_t)name);
                p.cmd->objects++;
            }
        }
        if (!((int32_t)load32(list + 4) > (int32_t)k)) return;
    }
}

/* 0x4F4190 (x, period): x mod period in 0..period: fmodf (the game's 0x622830, exact) and + period below 0. fmod's
 * math error (x infinite or a zero period: errno) is the game's own */
float wrapPhase(Pose& p, float x, float period, uint32_t returnAddress)
{
    nanValue(kGroup, p.fn, "phase handed to wrap_angle_2pi", x);
    nanValue(kGroup, p.fn, "phase period handed to wrap_angle_2pi", period);
    float r;
    if (x != x) r = x;                                          /* the NaN operand itself, as the game's fmod */
    else if (period != period) r = period;
    else if (__builtin_expect(__builtin_isinf(x) || period == 0.0f, 0)) {
        p.c->fpr[1] = (double)x; p.c->fpr[2] = (double)period;
        p.callGame(kWrapPhase, returnAddress);
        return (float)p.c->fpr[1];
    } else r = exact_fmodf(x, period);                          /* (x = +-0 or period infinite: x, as the game's) */
    if (r != r) return quiet(r);
    return r >= 0.0f ? r : r + period;
}

/* where each phase-matched clip was when its groups were looked at last (host memory, main thread): the slot of the group's
 * segment, the clip, its position and how far into the segment that was. A clip not looked at for half a second starts anew. */
struct Seen { Addr slot, clip; uint32_t tick; float at, into; };
struct SeenTable {
    enum { kRoom = 2048, kTries = 16 };                          /* a power of two; full = the one looked at longest ago goes */
    Seen e[kRoom];
    Seen& of(Addr slot, uint32_t now)
    {
        const uint32_t h = (slot >> 2) * 2654435761u >> 21;
        Seen* oldest = &e[h];
        for (uint32_t k = 0; k < kTries; k++) {
            Seen& x = e[(h + k) & (kRoom - 1)];
            if (x.slot == slot) return x;
            if (!x.slot) { oldest = &x; break; }
            if (now - x.tick > now - oldest->tick) oldest = &x;
        }
        *oldest = Seen{slot, 0, now, 0.0f, 0.0f};
        return *oldest;
    }
} s_seen;
bool everyStep()                                                 /* PS3_PC_POSE_EVENTS=0: only the segment it is in, as the game */
{
    static int8_t on = -1;                                       /* (main thread) */
    if (__builtin_expect(on < 0, 0)) { const char* e = getenv("PS3_PC_POSE_EVENTS"); on = !(e && e[0] == '0' && !e[1]); }
    return on != 0;
}

/* 0x25D1C (source, clip, g, s): the group's segment (source +0x3C, a word a group). Only a new one goes to the game
 * (it stores it and runs the footstep events, 0x25B64), after the ones the clip passed since the last look, in their
 * order (steps_passed.h). into: how far into s it is, 0..1; lasts(j): segment j's length in clip seconds. true = the game ran */
template <class Lasts>
bool setTrack(Pose& p, const ClipNode& k, int32_t g, int32_t s, float into, int32_t count, Lasts lasts)
{
    const Addr slot = load32(k.source + 0x3C) + 4u * (uint32_t)g;
    const int32_t was = (int32_t)load32(slot);
    if (s_holdBack) { if (was != s) trackNote(slot, s); return false; }   /* the check's PC pass: the game's pass sets it */
    int32_t steps[kMostSteps], n = was != s;
    steps[0] = s;
    if (everyStep()) {
        const uint32_t now = load32(kClock + 4);
        Seen& seen = s_seen.of(slot, now);
        if (seen.clip == k.at && now - seen.tick < 720u)
            n = stepsPassed(was, seen.into, s, into, count, clipMoved(seen.at, k.pos, k.len, loadFloat(k.at + 0x38)), lasts, steps);
        seen = Seen{slot, k.at, now, k.pos, into};
    }
    if (!n) return false;
    ppu_context* c = p.c;
    for (int32_t i = 0; i < n; i++) {
        if (i && load32(k.source + 0x3C) + 4u * (uint32_t)g != slot) break;     /* (a footstep changed the clip's groups) */
        c->gpr[3] = k.source; c->gpr[4] = k.at; c->gpr[5] = wide(g); c->gpr[6] = wide(steps[i]);
        p.callGame(kSetTrack, 0x0002E004);
    }
    return true;
}

/* ---- the builders --------------------------------------------------------------------------------------- */

/* The weighted poses of a clip: the positive weights first, then (if any weight is below -1e-4) the negative ones;
 * each pose that has an animation becomes a pose entry, blended into the ones before by its share of the sum so far.
 * weight(i), anim(i), time(i, anim) are the builder's own; returns the last name (or `last` if none). */
template <class Weight, class Anim, class Time>
PC_INLINE int32_t weightedPoses(Pose& p, int32_t n, Addr player, const DefInfo& d, int32_t last, Weight weight, Anim anim, Time time)
{
    float sum = 0.0f, least = kLargest, sign = 1.0f;
    for (int pass = 0;;) {
        for (int32_t i = 0; i < n; i++) {
            const float w = weight(i);
            if (w * sign < kTiny) { if (!(least < w)) least = w; continue; }
            const Addr a = anim(i);
            if (!a) continue;
            const int32_t name = (int32_t)p.cmd->pose(a, time(i, a), p.fn);
            p.poses++;
            sum += w;
            addObjects(p, name, player, d, (uint32_t)i, true);
            if (last < 0) { last = name; continue; }
            last = (int32_t)p.cmd->blend(last, name, w / sum, p.fn);
        }
        if (least > -kTiny || ++pass > 1) return last;
        sign = -sign;
    }
}

/* a pose's time (frames): the frame just before the first marker it has passed, if any (0x30158, 0x2D8E4) */
PC_INLINE bool beforeMarker(const DefInfo& d, float pos, float* foundAt)
{
    Addr m = d.markers;
    for (int32_t k = 0; k < d.markerCount; k++, m += 2) {
        const uint32_t v = load16(m);
        const float at = (float)(int32_t)v, before = (float)((int32_t)v - 1);
        if (pos > before) { if (at > pos) { *foundAt = before; return true; } }
        else if (pos < before) break;
    }
    return false;
}

/* ---- 0x2D288: one clip's blend of poses, blended with what came before (last) by its weight ---------------- */
int32_t blendSet(Pose& caller, const ClipNode& k, const DefInfo& d, int32_t last, int32_t layerTop, float weight)
{
    Pose p = caller.sub("build_anim_blend_set");
    Commands& cmd = *p.cmd;
    const uint32_t before = cmd.written;
    int32_t r;
    if (d.count == 1 || (d.kind & 2)) {                         /* one pose */
        const uint32_t first = cmd.blends;
        cmd.blend(last, layerTop, weight / (weight + 1.0f), p.fn);
        const Addr a = load32(load32(d.entries));
        const float t = (d.kind & 9) ? d.scale : clamp01(loadFloat(k.at + 0x28) / loadFloat(k.at + 0x2C));
        const int32_t name = (int32_t)cmd.pose(a, t * frames(a), p.fn);
        p.poses++;
        addObjects(p, name, k.player, d, 0, false);
        if (flagsOf(k.at) & 0x40) markLod(p, name);
        r = (int32_t)cmd.blend((int32_t)(first | 0x4000), name, weight, p.fn, true);
    } else if (d.groupCount) r = (int32_t)cmd.blend(last, layerTop, weight, p.fn);
    else {
        const uint32_t first = cmd.blend(last, layerTop, weight / (weight + 1.0f), p.fn);
        const float scale = d.scale;
        const float toFirst = (d.kind & 8) ? clamp01(loadFloat(k.at + 0x28) / loadFloat(k.at + 0x2C)) : 0.0f;
        HostFloats wt;
        wt.read(load32(k.player + 0x98), d.count);
        const int32_t top = weightedPoses(p, d.count, k.player, d, -1,
            [&](int32_t i) {
                const float w = wt[i];
                return toFirst == 0.0f ? w : fmadd(toFirst, (i == 0 ? 1.0f : 0.0f) - w, w);
            },
            [&](int32_t i) { return load32(load32(entry(d, i))); },
            [&](int32_t, Addr a) { return scale * frames(a); });
        if (flagsOf(k.at) & 0x40) markLod(p, top);
        r = (int32_t)cmd.blend((int32_t)first, top, weight, p.fn, true);
    }
    main3Count(s_statBlendSet, p.poses, p.games, 16u * (cmd.written - before));
    return r;
}

/* ---- 0x2D8E4: one clip's weighted poses at the clip's position ---------------------------------------------- */
int32_t weighted(Pose& caller, const ClipNode& k, const DefInfo& d, int32_t last)
{
    Pose p = caller.sub("clip_weighted_poses");
    const uint32_t before = p.cmd->written;
    float t = clamp01(loadFloat(k.at + 0x28) / loadFloat(k.at + 0x2C));
    if (d.markerCount) {
        const Addr a = load32(load32(d.entries));
        const float f = frames(a);
        float at;
        if (beforeMarker(d, t * f, &at)) t = at / f;
    }
    HostFloats wt;
    wt.read(load32(k.player + 0x98), d.count);
    const int32_t r = weightedPoses(p, d.count, k.player, d, last, [&](int32_t i) { return wt[i]; },
        [&](int32_t i) { return load32(load32(entry(d, i))); },
        [&](int32_t, Addr a) { return t * frames(a); });
    main3Count(s_statWeighted, p.poses, p.games, 16u * (p.cmd->written - before));
    return r;
}

/* ---- 0x2DC84: poses whose phases are matched first, one group of poses (def +0x48, 8 bytes each: +0 which of an
 * entry's poses, +2 the phases per pose, +4 -> the phases) after the other; returns the groups' blend.
 * Work: per group the mean (n poses), the segment search (n per segment it passes: n x segments, segments <= the
 * phases per pose, a handful) and the poses (n). */
int32_t multi(Pose& caller, const ClipNode& k, const DefInfo& d)
{
    Pose p = caller.sub("clip_phase_matched_poses");
    Commands& cmd = *p.cmd;
    const uint32_t before = cmd.written;
    const float at = loadFloat(k.at + 0x28), length = loadFloat(k.at + 0x2C);
    float start = 0.0f;
    if (!(at < start)) start = select(at - length, length, at);
    int32_t result = -1;
    if (d.groupCount > 0) {
        const int32_t n = d.count;
        const Addr weightsAt = load32(k.player + 0x98);
        HostFloats wt, period;
        wt.read(weightsAt, n);
        period.read(d.entries + 4, n, 48);
        for (int32_t g = 0;;) {
            const Addr group = d.groups + 8u * (uint32_t)g;
            const int32_t which = (int16_t)load16(group), per = (int16_t)load16(group + 2);
            const Addr phases = load32(group + 4);
            auto phase = [&](int32_t i, int32_t j) { return loadFloat(phases + 4u * ((uint32_t)i * (uint32_t)per) + 4u * (uint32_t)j); };
            /* how long segment s takes (between phase s and s+1), the weighted mean of the poses' */
            auto segment = [&](int32_t s) {
                const int32_t s1 = phaseIndex(s, per);
                float segLength = 0.0f, weights = 0.0f;
                for (int32_t i = 0; i < n; i++) {
                    const float w = wt[i];
                    if (!(w > 0.0f)) continue;
                    weights += w;
                    float dd = phase(i, s1) - phase(i, s);
                    if (dd < 0.0f) dd += period[i];
                    segLength = fmadd(dd, w, segLength);
                }
                return segLength / weights;
            };
            /* the segment (between phase s and s+1) the clip's position is in, and how far into it */
            int32_t s = 0;
            float into = 1.0f;
            if (n > 0) {
                /* the weighted mean of the poses' first phases, each taken to within half a turn of the first pose's */
                float acc = 0.0f, total = 0.0f, ref = 0.0f;
                bool have = false;
                for (int32_t i = 0; i < n; i++) {
                    const float w = wt[i];
                    if (!(w > 0.0f)) continue;
                    const float ph = phase(i, 0) / period[i];
                    if (!have) ref = ph;
                    else {
                        float dd = ph - ref;
                        if (dd < -0.5f || dd > 0.5f) dd = wrapPhase(p, dd + 0.5f, 1.0f, 0x0002DE9C) - 0.5f;
                        acc = fmadd(dd, w, acc);
                    }
                    total += w;
                    have = true;
                }
                const float mean = fmadd(ref, total, acc) / total;
                const float len = loadFloat(k.at + 0x2C);
                float rest = wrapPhase(p, fnmsub(len, mean, start), len, 0x0002DEC8);
                for (;;) {
                    const float seg = segment(s);
                    if (!(rest > seg)) { into = rest / seg; break; }
                    if (per <= ++s) { s--; into = 1.0f; break; }
                    rest -= seg;
                }
            } else s = per > 1 ? per - 1 : 0;                   /* (the mean, NaN then, is not used: the game's wrap of it neither) */
            if (setTrack(p, k, g, s, into, per, segment)) wt.read(weightsAt, n);  /* the game ran: what it may have changed is read again */
            const int32_t s1 = phaseIndex(s, per);
            const uint32_t pick = (uint32_t)which * 4u;
            const int32_t top = weightedPoses(p, n, k.player, d, -1, [&](int32_t i) { return wt[i]; },
                [&](int32_t i) { return load32(load32(entry(d, i)) + pick); },
                [&](int32_t i, Addr pose) {
                    const float a = phase(i, s), pe = period[i];
                    const float dd = wrapPhase(p, phase(i, s1) - a, pe, 0x0002E110);
                    return wrapPhase(p, fmadd(into, dd, a), pe, 0x0002E120) / pe * frames(pose);
                });
            if (result < 0) result = top;
            else result = (int32_t)cmd.blend(result, top, 0.5f, p.fn);
            if (!(d.groupCount > ++g)) break;
        }
    }
    main3Count(s_statMulti, p.poses, p.games, 16u * (cmd.written - before));
    return result;
}

}   /* namespace */

/* ---- 0x30158 (owner, command block) -> 0/1 (the job's buffers made) ----------------------------------------- */
static uint8_t poseCommands(ppu_context* c, Addr owner, Addr block)
{
    clips_ahead(c, owner);
    const Addr lod = load32(owner + 0x614);
    const int32_t now = (int32_t)load32(kClock + (lod && load8(lod + 0x10) ? 0x24 : 4));
    /* the layers restarted since the last frame: a bit each (layer + 64), taken over and cleared */
    const Addr bits = load32(owner + 0x674);
    uint8_t restarted[16];
    memcpy(restarted, vm_base + bits, 16);
    StackFrame f(c, 0x110);
    Commands cmd(block);
    Walk walk{0, owner + 0x61C, 0};
    Pose p(c, owner, &cmd, &walk, "build_anim_pose_commands");
    const int32_t clearBytes = (int32_t)(load32(owner + 0x670) + 7u) / 8;
    if (clearBytes > 0 && clearBytes <= 0x10000) storeZeros(bits, (uint32_t)clearBytes);
    else if (clearBytes) {                                      /* (never seen: the game's memset, as the original) */
        c->gpr[3] = bits; c->gpr[4] = 0; c->gpr[5] = (uint64_t)(uint32_t)clearBytes;
        p.callGame(kMemset, 0x00030250);
    }
    /* the iterator, in the game's registry while the walk runs (0x2FF84 moves the ones at the clip it takes out) */
    const Addr it = f.room();
    store32(it, owner + 0x61C);
    store32(it + 4, load32(kIterators));
    store32(kIterators, it);
    walk.it = it;

    const float kOne = 1.0f;
    float carried = 0.0f;                                       /* the weight the layers so far leave (f26) */
    int32_t layerSeen = INT32_MIN, top = -1;                    /* the last layer, the name of what is built so far */
    uint32_t clips = 0;
    auto drop = [&](const ClipNode& k, uint32_t returnAddress) {
        if (flagsOf(k.at) & 0x80) return;
        if (s_holdBack) { s_removed.note(k.at); return; }
        c->gpr[3] = owner; c->gpr[4] = k.at;
        p.callGame(kUnlinkClip, returnAddress);
    };
    for (;;) {
        const Addr at = load32(walk.cursor);
        walk.cursor = at + 8;
        if (!at) break;
        clips++;
        ClipNode k = readClip(at);
        const DefInfo d = readDef(load32(k.source + 0x14));
        const int32_t layer = k.layer;

        /* a restarted layer: its fading-out clips after this one get times that continue this one's fade */
        int32_t b = layer > 63 ? 63 : layer;
        if (b < -64) b = -64;
        b += 64;
        const uint8_t bit = (uint8_t)(1u << (b & 7));
        const bool restart = restarted[b >> 3] & bit;
        restarted[b >> 3] &= (uint8_t)~bit;
        if (restart && k.w0 < k.w1) {
            const int32_t t0 = k.from;
            const float rate = (float)(int32_t)((uint32_t)k.to - (uint32_t)t0) * kSecondsPerTick / (k.w1 - k.w0);
            if (k.next) {
                ClipNode last = readClip(k.next);
                if (last.layer == layer) {
                    for (Addr m = last.next; m;) {
                        const ClipNode n = readClip(m);
                        if (n.layer != layer) break;
                        last = n;
                        m = n.next;
                    }
                    if (last.w0 > last.w1) {
                        int32_t t = t0;
                        for (ClipNode m = last;;) {
                            const float w = fadeAt(m, t0);
                            if (!(w < 0.0f)) {
                                const float ticks = fmaddForInt(rate, w * 1440.0f, 0.5f);
                                nanValue(kGroup, "build_anim_pose_commands", "restarted clip's fade length (ticks, before fctiwz)", ticks);
                                const int32_t dt = toIntTruncated(ticks);
                                storeFloat(m.at + 0x20, ppcNaN(w));
                                nanFloats(kGroup, "build_anim_pose_commands", "restarted clip's start weight", m.at + 0x20, 1);
                                store32(m.at + 0x18, (uint32_t)t);
                                t = (int32_t)((uint32_t)t + (uint32_t)dt);
                                store32(m.at + 0x1C, (uint32_t)t);
                            }
                            const Addr prev = keptPrev(m.prev);
                            if (!prev) break;
                            m = readClip(prev);
                            if (!(m.w1 < m.w0)) break;
                        }
                    }
                }
            }
            if (d.kind == 4) {                                  /* (a copy: its bits as the game's) */
                store32(k.at + 0x20, load32(load32(k.source + 0x1C) + 0x80));
                nanFloats(kGroup, "build_anim_pose_commands", "handover clip's start weight", k.at + 0x20, 1);
            }
            k = readClip(k.at);                                 /* its fade as the walk above and the handover left it */
        }

        float w = fadeAt(k, now);
        if (__builtin_fabsf(w) < kTiny) { drop(k, 0x0003064C); continue; }
        if (d.kind == 4) {                                      /* a clip that hands over to the same source: skipped while the pair adds to nothing */
            if (k.next && load32(k.next + 4) == k.source && __builtin_fabsf(w + fadeAt(readClip(k.next), now)) < kTiny) continue;
            const Addr prev = keptPrev(k.prev);                 /* (as the list is once the held-back ones are out) */
            if (prev && load32(prev + 4) == k.source && __builtin_fabsf(w + fadeAt(readClip(prev), now)) < kTiny) continue;
        }
        if ((d.use & 3) == 0) { drop(k, 0x0003064C); continue; }

        if (layerSeen != layer) {                               /* a new layer: what the ones before leave for it */
            float layerSum = w;
            for (Addr m = k.next; m;) {
                const ClipNode n = readClip(m);
                if (n.layer != layer) break;
                const Addr dm = load32(n.source + 0x14);
                if (!(load8(dm + 0x72) & 0xB) && (load16(dm + 0x70) & 3)) layerSum += fadeAt(n, now);
                m = n.next;
            }
            carried = 0.0f;
            if (top >= 0) carried = kOne - select(layerSum - kOne, kOne, layerSum);
        }
        const bool plain = (d.kind & 0xB) == 0;
        if (plain) {
            const float sum = carried + w, capped = select(sum - kOne, kOne, sum);
            w = (capped - carried) / capped;
            carried = capped;
            if (__builtin_fabsf(w) < kTiny) {                   /* adds nothing: dropped */
                layerSeen = layer;
                drop(k, 0x0003057C);
                continue;
            }
        }

        /* the clip's own poses -> name */
        int32_t name;
        if (d.count == 1) {                                     /* one pose, at the clip's position (before the next marker) */
            const Addr a = load32(load32(d.entries));
            float t = clamp01(k.pos / k.len) * frames(a);
            if (d.markerCount > 0) { float before; if (beforeMarker(d, t, &before)) t = before; }
            name = (int32_t)cmd.pose(a, t, p.fn);
            p.poses++;
            addObjects(p, name, k.player, d, 0, false);
        } else {
            name = -1;
            if (d.use & 2) name = multi(p, k, d);
            if (d.use & 1) name = weighted(p, k, d, name);
        }
        if (flagsOf(k.at) & 0x40) markLod(p, name);
        layerSeen = layer;
        if (top < 0) { top = name; continue; }
        top = plain ? (int32_t)cmd.blend(top, name, w, p.fn) : blendSet(p, k, d, top, name, w);
    }

    uint8_t made = 1;
    if (withoutJob()) {                                         /* the lists as they are: 0x32C04 has them taken (or packed) */
        cmd.close();
        made = cmd.poses != 0;                                  /* (0xF3668's answer) */
    } else if (!s_holdBack) {
        c->gpr[3] = block;
        p.callGame(kMakeBuffers, 0x0003059C);                   /* (stores the counts first) */
        made = (uint8_t)c->gpr[3];
    } else cmd.close();
    /* the iterator leaves the registry (0x647354) */
    const Addr head = load32(kIterators);
    if (head == it) store32(kIterators, load32(it + 4));
    else if (head)
        for (Addr q = head;;) {
            const Addr r = load32(q + 4);
            if (!r) break;
            if (r == it) { store32(q + 4, load32(it + 4)); break; }
            q = r;
        }
    main3Count(s_statClips, clips, walk.games);
    main3Count(s_statCommands, cmd.written, 0, 16ull * cmd.written + 8ull * cmd.objects);
    return made;
}

void build_anim_pose_commands(ppu_context* c)
{
    const uint64_t lr = c->lr;
    const uint8_t made = poseCommands(c, argInt(c, 3), argInt(c, 4));
    c->lr = lr;
    c->gpr[3] = made;
}

/* the builders on their own (when the game's 0x30158 runs): the same code, called from the game */
bool build_anim_blend_set(ppu_context* c)
{
    if (s_gamePass) return false;
    const uint64_t lr = c->lr;
    StackFrame f(c, 0xF0);
    Commands cmd(argInt(c, 4));
    Walk walk{0, 0, 0};
    Pose p(c, argInt(c, 3), &cmd, &walk, "build_anim_pose_commands");
    const ClipNode k = readClip(argInt(c, 5));
    const int32_t r = blendSet(p, k, readDef(load32(k.source + 0x14)), (int32_t)argInt(c, 6), (int32_t)argInt(c, 7), (float)c->fpr[1]);
    cmd.close();
    c->lr = lr;
    returnInt(c, r);
    return true;
}
bool build_light_contribution_list(ppu_context* c)
{
    if (s_gamePass) return false;
    const uint64_t lr = c->lr;
    StackFrame f(c, 0xD0);
    Commands cmd(argInt(c, 4));
    Walk walk{0, 0, 0};
    Pose p(c, argInt(c, 3), &cmd, &walk, "build_anim_pose_commands");
    const ClipNode k = readClip(argInt(c, 5));
    const int32_t r = weighted(p, k, readDef(load32(k.source + 0x14)), (int32_t)argInt(c, 6));
    cmd.close();
    c->lr = lr;
    returnInt(c, r);
    return true;
}
bool build_light_contribution_list_multi(ppu_context* c)
{
    if (s_gamePass) return false;
    const uint64_t lr = c->lr;
    StackFrame f(c, 0x130);
    Commands cmd(argInt(c, 4));
    Walk walk{0, 0, 0};
    Pose p(c, argInt(c, 3), &cmd, &walk, "build_anim_pose_commands");
    const ClipNode k = readClip(argInt(c, 5));
    const int32_t r = multi(p, k, readDef(load32(k.source + 0x14)));
    cmd.close();
    c->lr = lr;
    returnInt(c, r);
    return true;
}
bool sample_fade_curve(ppu_context* c)
{
    if (s_gamePass) return false;
    c->fpr[1] = (double)ppcNaN(fadeAt(readFade(argInt(c, 3)), (int32_t)argInt(c, 4)));
    nanValue(kGroup, "sample_fade_curve", "clip fade weight (f1)", (float)c->fpr[1]);
    main3Count(s_statFade, 1, 0);
    return true;
}

/* ---- 0x32C04 (owner): the frame's pose: the commands, the attachments' poses, the palette flip, the job's kick ----
 * (its PC code runs in the check too, unchecked: it kicks the job; every register it hands the game is the lift's) */
void render_submit_geometry_batch(ppu_context* c)
{
    const Addr owner = argInt(c, 3);
    const uint64_t lr = c->lr, r28 = c->gpr[28], r31 = c->gpr[31];
    const uint32_t toc = (uint32_t)c->gpr[2];
    const Addr jobs = load32(kPoseJobsAt);
    StackFrame f(c, 0xB0);
    uint32_t games = 0, attachments = 0;
    auto run = [&](uint32_t code, uint32_t returnAddress) { call(c, Method{code, toc}, returnAddress); games++; return (uint32_t)c->gpr[3]; };
    auto finish = [&] { main3Count(s_statSubmit, attachments, games); c->lr = lr; };
    auto none = [&] { c->gpr[3] = owner; run(kNoPose, 0x00032D50); finish(); };
    c->gpr[3] = jobs;
    const Addr block = run(kVisNode, 0x00032C54);
    c->gpr[3] = owner; c->gpr[4] = block;
    call(c, Method{kPoseCommands, toc}, 0x00032C64);            /* (0x30158: this group's PC code, through its hook) */
    if (!(uint8_t)c->gpr[3]) { none(); return; }
    /* each attachment (+0x648, indices into +0x638) is put in the frame's list; its method (slot 0x18: object, list)
     * adds what it needs; one that says no comes out again */
    c->gpr[3] = jobs;
    const Addr list = run(kVisList, 0x00032C7C);
    for (int32_t i = 0; i < (int32_t)load32(owner + 0x64C); i++) {
        const uint32_t idx = load32(load32(owner + 0x648) + 4u * (uint32_t)i);
        const uint32_t n = load32(list + 4);
        store32(list + 4, n + 1);
        store16(load32(list) + 2u * n, (uint16_t)idx);
        const Addr object = load32(load32(owner + 0x638) + 4u * idx);
        c->gpr[3] = object;
        c->gpr[4] = list;                                       /* (r4 = the list, as the lift's 0x32C98 sets it: without it 0x33FF0 wrote to page 0) */
        call(c, method(object, 0x18), 0x00032D08);
        games++;
        attachments++;
        if (!(uint8_t)c->gpr[3]) store32(list + 4, load32(list + 4) - 1);
    }
    const bool lists = withoutJob();                            /* (they have not been packed yet) */
    const Addr rig = load32(load32(owner + 0x614) + 0x14);
    const bool taken = lists && s_poseHost->take(jobs, block, list, rig) != 0;
    if (!taken || s_poseHost->mode == 2) {                      /* the job's buffers, its transfer list */
        if (lists) { c->gpr[3] = block; if (!(uint8_t)run(kMakeBuffers, 0x0003059C)) { none(); return; } }
        c->gpr[3] = list;
        if (!(uint8_t)run(kVisFinish, 0x00032D38)) { none(); return; }
        c->gpr[3] = jobs;
        if (!(uint8_t)run(kVisCommands, 0x00032D94)) { none(); return; }
    }
    /* the palette records flip; the new one gets the root matrix, the frame's tick and +0xF0; bone 0 = the root */
    const Addr model = load32(owner + 0x618);
    const uint8_t now = (uint8_t)(1 - load8(model + 0x11E));
    store8(model + 0x11E, now);
    const Addr record = model + 0x1F0 + 96u * (uint32_t)(int32_t)(int8_t)now, before = model + 0x1F0 + 96u * (uint32_t)(1 - (int32_t)(int8_t)now);
    store32(load32(model + 0x128) + 4, load32(record + 0x48));
    const Mat4 root = loadMat4(model + 0xB0);
    const Addr bones = load32(model + 0xF8), extra = load32(model + 0xF0);
    storeMat4(record, root);
    store32(record + 0x44, load32(kClock + 4));
    store32(record + 0x40, extra);
    storeMat4(bones, root);
    store32(model + 0x1D4, extra);
    if (taken) {
        const uint32_t out = s_poseHost->kick(owner, model, record, before, bones + 0x40, load32(record + 0x48), load32(owner + 0x634));
        if (out != ~0u) { store32(owner + 0x610, out); store8(owner + 0x66C, 1); finish(); return; }
    }
    const Addr matrix = f.room(), token = f.room() + 0x40;
    storeMat4(matrix, root);
    /* copies of the model's root matrix (the game's own bits): the new palette record job 218 reads, bone 0 */
    nanVecs(kGroup, "render_submit_geometry_batch", "palette record root matrix", record, 4);
    nanVecs(kGroup, "render_submit_geometry_batch", "bone 0 matrix", bones, 4);
    c->gpr[3] = token; c->gpr[4] = jobs; c->gpr[5] = rig; c->gpr[6] = matrix;
    c->gpr[7] = bones + 0x40; c->gpr[8] = load32(record + 0x48); c->gpr[9] = load32(owner + 0x634);
    c->gpr[31] = owner; c->gpr[28] = model;                     /* (the engine's hook on the kick reads them: inf2_dlogic.c hook_F3DE8) */
    run(kKickPose, 0x00032EC8);
    c->gpr[31] = r31; c->gpr[28] = r28;
    store32(owner + 0x610, load32(token));
    if (load8(owner + 0x610) != 0xFF) store8(owner + 0x66C, 1);
    finish();
}

void pose_commands_install(bool whole)
{
    const pc_pose_host* const h = pc_pose_host_table();
    s_poseHost = whole && h && h->size >= sizeof(pc_pose_host) ? h : 0;
}

/* ---- the check ------------------------------------------------------------------------------------------------ */
PoseCheck g_poseCheck;
namespace {
/* kind: 0 kept and put back only, 1 ints, 2 list entries (the 3rd word a float), 3 a clip's +0x18 +0x1C (ticks) +0x20 (weight) */
struct Area { Addr at; uint32_t bytes, kind; int list; };
struct Snapshot {
    enum { kAreas = 300, kBytes = 1 << 17 };
    Area a[kAreas];
    int n;
    uint32_t bytes;
    bool over;
    uint8_t before[kBytes], pc[kBytes];
    void add(Addr at, uint32_t size, uint32_t kind, int list = -1)
    {
        if (n < kAreas && bytes + size <= kBytes && at >= 0x10000u) { a[n++] = Area{at, size, kind, list}; bytes += size; }
        else over = true;
    }
    void copy(uint8_t* to) const { for (int i = 0; i < n; i++) { memcpy(to, vm_base + a[i].at, a[i].bytes); to += a[i].bytes; } }
    void restore() const
    {
        const uint8_t* p = before;
        for (int i = 0; i < n; i++) { memcpy(vm_base + a[i].at, p, a[i].bytes); p += a[i].bytes; }
    }
};
Snapshot s_snap;
const uint32_t kLists[4][2] = {{kPoses, 16}, {kBlends, 16}, {0x24, 8}, {0x34, 8}};   /* +offset {first, count}, entry bytes */

PC_INLINE uint32_t word(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
bool nearFloat(uint32_t a, uint32_t b, double* worst)
{
    if (a == b) return true;
    const float x = fromBits(a), y = fromBits(b);
    if (x != x || y != y || __builtin_isinf(x) || __builtin_isinf(y)) return false;
    const double size = __builtin_fabs((double)x) > 1.0 ? __builtin_fabs((double)x) : 1.0, d = __builtin_fabs((double)x - (double)y) / size;
    if (d > *worst) *worst = d;
    return d <= 1e-4;
}
}   /* namespace */

void pose_commands_check(ppu_context* c, ppu_hook_body body)
{
    PoseCheck& k = g_poseCheck;
    static bool busy;
    if (busy || !mainThread(c)) { build_anim_pose_commands(c); return; }
    busy = true;
    const ppu_context atEntry = *c;
    const Addr owner = argInt(c, 3), block = argInt(c, 4);
    Snapshot& s = s_snap;
    s.n = 0; s.bytes = 0; s.over = false;
    s_tracks.n = 0; s_tracks.unknown = false;
    /* what the PC pass writes: the restart bits, the clips' fade fields, the block's counts and the room after each
     * list (the job's buffer offset +0 and the objects' lists too). It calls nothing of the game: the clips it would
     * take out are noted, the tracks it would move are noted, the job's buffers are not made. */
    const uint32_t bitBytes = (uint32_t)((int32_t)(load32(owner + 0x670) + 7u) / 8);
    s.add(load32(owner + 0x674), bitBytes > 16 && bitBytes <= 512 ? bitBytes : 16, 1);
    static Addr clips[256], kept[256];
    int nClips = 0;
    for (Addr n = load32(owner + 0x61C); n && nClips < 256; n = load32(n + 8)) {
        clips[nClips++] = n;
        s.add(n + 0x18, 12, 3);
        const Addr def = load32(load32(n + 4) + 0x14), groups = load32(def + 0x4C);
        if ((load16(def + 0x70) & 2) && groups && groups <= 64 && s_tracks.n + (int)groups <= Tracks::kRoom) {
            const Addr values = load32(load32(n + 4) + 0x3C);
            for (uint32_t g = 0; g < groups; g++) {
                s_tracks.at[s_tracks.n] = values + 4 * g;
                s_tracks.pc[s_tracks.n++] = load32(values + 4 * g);   /* (as it is: the PC pass notes what it would set) */
            }
        }
    }
    s.add(block, 0x40, 0);
    uint32_t start[4], pcCount[4];
    for (int l = 0; l < 4; l++) {
        start[l] = load32(block + kLists[l][0] + 4);
        s.add(load32(block + kLists[l][0]) + start[l] * kLists[l][1], 256 * kLists[l][1], l < 2 ? 2 : 1, l);
    }
    if (s.over) { k.skipped++; busy = false; build_anim_pose_commands(c); return; }
    s.copy(s.before);

    /* the PC version, holding back the clips' removal, the tracks' events and the buffers */
    s_holdBack = true;
    s_removed.n = 0; s_removed.over = false;
    uint64_t t0 = __rdtsc();
    build_anim_pose_commands(c);
    uint64_t t1 = __rdtsc();
    s_holdBack = false;
    k.ticksPc += t1 - t0;
    s.copy(s.pc);
    const uint32_t pcWord = load32(block);
    for (int l = 0; l < 4; l++) pcCount[l] = load32(block + kLists[l][0] + 4);
    s.restore();
    *c = atEntry;

    /* the game's own, on the same input, with the builders and the fade curve translated too; its results stay */
    s_gamePass = true;
    t0 = __rdtsc();
    runBody(c, body);
    t1 = __rdtsc();
    s_gamePass = false;
    k.ticksGame += t1 - t0;
    k.calls++;

    /* compare */
    bool same = load32(block) == pcWord, nearInts = false;
    for (int l = 0; l < 4; l++) same &= load32(block + kLists[l][0] + 4) == pcCount[l];
    if (!same && k.shown < 16) {
        k.shown++;
        fprintf(stderr, "[main1-check] pose_commands(%08X, %08X): counts game %u %u %u %u (+0 %08X), pc %u %u %u %u (+0 %08X), from %u %u %u %u\n", owner, block,
                load32(block + 8), load32(block + 0x18), load32(block + 0x28), load32(block + 0x38), load32(block), pcCount[0], pcCount[1], pcCount[2], pcCount[3], pcWord,
                start[0], start[1], start[2], start[3]);
    }
    /* the clips the game took out, in order, against the ones the PC version noted */
    int nKept = 0;
    for (Addr n = load32(owner + 0x61C); n && nKept < 256; n = load32(n + 8)) kept[nKept++] = n;
    uint32_t r = 0;
    bool removedSame = !s_removed.over;
    for (int i = 0, j = 0; i < nClips; i++) {
        if (j < nKept && kept[j] == clips[i]) { j++; continue; }
        removedSame &= r < s_removed.n && s_removed.clip[r] == clips[i];
        r++;
    }
    removedSame &= r == s_removed.n;
    if (!removedSame) {
        k.removedWrong++;
        if (k.shown < 16) { k.shown++; fprintf(stderr, "[main1-check] pose_commands(%08X): the game took %u clips out, the pc version %u (not the same ones)\n", owner, r, s_removed.n); }
    }
    const uint8_t* pc = s.pc;
    for (int i = 0; i < s.n; i++) {
        const Area& a = s.a[i];
        uint32_t used = a.bytes;
        if (a.list >= 0) {                                      /* only the entries both versions added (counts compared above) */
            const uint32_t added = (pcCount[a.list] - start[a.list]) * kLists[a.list][1];
            if (added < used) used = added;
        }
        if (a.kind)
            for (uint32_t w = 0; w + 4 <= used; w += 4) {
                const uint32_t g = load32(a.at + w), q = word(pc + w);
                bool ok;
                if (a.kind == 2 && (w & 15) == 8) { ok = nearFloat(g, q, &k.worst); k.entries++; }
                else if (a.kind == 3 && w == 8) ok = nearFloat(g, q, &k.worst);
                else if (a.kind == 3) { ok = g == q; if (!ok && g - q + 1u <= 2u) { ok = true; nearInts = true; } }   /* a tick from a rounding at the cut */
                else ok = g == q;
                if (!ok) {
                    same = false;
                    if (k.shown < 16) {
                        k.shown++;
                        fprintf(stderr, "[main1-check] pose_commands(%08X, %08X): area %d (%08X, kind %u) +%X: game %08X, pc %08X\n", owner, block, i, a.at, a.kind, w, g, q);
                    }
                }
            }
        pc += a.bytes;
    }
    /* the tracks: the game's pass set them (and ran their events); the PC pass only noted what it would set */
    for (int i = 0; i < s_tracks.n; i++)
        if (load32(s_tracks.at[i]) != s_tracks.pc[i]) {
            same = false;
            if (k.shown < 16) { k.shown++; fprintf(stderr, "[main1-check] pose_commands(%08X): track value at %08X: game %u, pc %u\n", owner, s_tracks.at[i], load32(s_tracks.at[i]), s_tracks.pc[i]); }
        }
    if (s_tracks.unknown) k.trackUnknown++;
    if (!same) k.wrong++;
    if (nearInts) k.nearInts++;
    busy = false;
}

void pose_commands_check_report()
{
    const PoseCheck& k = g_poseCheck;
    fprintf(stderr, "[main1-check] pose_commands: %llu calls, %llu weights compared, %llu not the same, %llu removals not the same, %llu with a tick off by one, %llu too big to check, %llu with a track outside the list, worst %.2e, game %.2f us, pc %.2f us\n",
            (unsigned long long)k.calls, (unsigned long long)k.entries, (unsigned long long)k.wrong, (unsigned long long)k.removedWrong, (unsigned long long)k.nearInts,
            (unsigned long long)k.skipped, (unsigned long long)k.trackUnknown, k.worst, k.calls ? (double)k.ticksGame / (double)k.calls / 3500.0 : 0.0,
            k.calls ? (double)k.ticksPc / (double)k.calls / 3500.0 : 0.0);
}

}   /* namespace game */
