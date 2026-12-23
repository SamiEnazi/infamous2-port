/* The vertex program constants of a draw: 0x34C278 (the function map's "dispatch_vertex_shader_table"; it really
 * spans 0x34C278..0x34DFB4).
 *
 * A material's vertex table T (+0xC0 the count, +0xC4 the kinds, +0xA4..+0xB0 seven constant slots, -1 = none) is
 * walked kind by kind over a stream of parameters inside the material's values (V + [T+0xB4]*0x2C + 8 +
 * [T+0xB8]*4). Each kind takes its parameters (a fixed number of words) and, when its slot is set, writes command
 * words at the GCM context's write head: TRANSFORM_CONSTANT_LOAD (0x1EFC) packets of one, two or three rows, or a
 * vertex texture unit (0x1A00 + 32*unit: 8 words, then 0x1840 / 0xB00 / 0x1D00). What the kinds compute:
 *   0  a point of an animated 2D curve (0x34B450) at the scene time          -> (x, y, 0, 0)
 *   1  the same, snapped to a grid of 1/p6 x 1/p7 (a sprite sheet's frames)    -> (x, y, 0, 0)
 *   2  the curve with fixed ends                                               -> (x, y, 0, 0)
 *   3  a 2D rotation and scale made of three sines of the time                 -> two rows
 *   4  a vertex texture from the frame's texture records (14: its format word gets 7 in bits 20..23), and a
 *      flag of that texture as 1.0 / 0.0
 *   5, 9  a cell of a sprite sheet picked by the object's byte (col / cols, row / rows)
 *   6  a vector through a found 3x3 matrix (or none), clamped to 0..1
 *   7  a sprite sheet frame from the time and the object's byte
 *   8  a colour: 4 bytes (all 255, a grey from the scene, or the scene's colour) / 255
 *   9  also the sheet's cell size (second slot)
 *  10  three vertex textures in a row (the material's own records)
 *  11  a 3x4 matrix (found, or from the stream) as three rows, and as a fragment program constant (0x2FEDB0)
 *  12  a scroll: fract(speed * time + byte / 256) (fmod 0x622830)
 *  13  nothing; above 14: nothing and no parameters.
 * Arguments: (T, the fragment program holder or 0, V, the find object (+0x20), the object's bytes (+1, +2, +7's
 * low 4 bits, +0xC), the find base, the scene C (+0x160 / +0x170 the time vectors, +0x180 the colour, +0x184 the
 * grey, +0x24C the texture records, +0x2FC their flags), the last texture index or 0; 9th: the GCM context, 10th:
 * the last cell or 0). Its only caller, the wrapper 0x34DFB4, always passes holder 0, last 0 and cell 0; those
 * paths are written all the same.
 *
 * Floats: every packet word is the game's (copies of the parameters and of the game functions' results, or IEEE
 * single operations that round the same: divisions, products, int<->float, the fused multiply-adds as fmaf). Only
 * kinds 3 and 6 are vector math whose words the GPU reads: written with fmaf as the PS3's fused vector unit did,
 * they may differ from it where the PS3 flushed a denormal (non-Java mode) or in the sign of a zero. Every integer
 * decision (truncations, divw with the translated code's x/0 = 0, the slot tests, the cache compares) is exact.
 * NaN (PS3_PC_MAIN2_NANCHECK): every float constant word is looked at as it goes into the command stream (and the
 * rows handed to the fragment patcher); the command, method and texture words are integers and are skipped. */
#ifndef VERTEX_CONSTANTS_PURE_ONLY
#include <math.h>
#include <stdio.h>

#include "nan_check.h"
#include "gfx_ops.h"
#include "vertex_constants.h"
#else
#include <math.h>
#include <stdint.h>
#include <string.h>
#endif

namespace game {

/* ---- pure logic (no game memory; host tests include this part only) --------------------------------------- */
namespace vpure {

static inline uint32_t bitsOf(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }
static inline float floatOf(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
static inline bool isNan(uint32_t b) { return (b & 0x7FFFFFFFu) > 0x7F800000u; }
static inline uint32_t flushBits(uint32_t b) { return (b & 0x7F800000u) ? b : (b & 0x80000000u); }
static inline bool fpuEqual(uint32_t a, uint32_t b)
{
    if (isNan(a) || isNan(b)) return false;
    return a == b || !((a | b) & 0x7FFFFFFFu);
}
/* vcmpeqfp (non-Java mode: a denormal is a zero) */
static inline bool vmxEqual(uint32_t a, uint32_t b) { return fpuEqual(flushBits(a), flushBits(b)); }

/* divw as the translated code does it: x/0 and INT_MIN/-1 give 0 */
static inline int32_t divw(int32_t a, int32_t b) { return (b == 0 || (a == INT32_MIN && b == -1)) ? 0 : a / b; }
static inline int32_t remw(int32_t a, int32_t b) { return (int32_t)((uint32_t)a - (uint32_t)divw(a, b) * (uint32_t)b); }
/* fctiwz: toward zero, saturated, NaN -> INT_MIN */
static inline int32_t truncWord(float f)
{
    if (f != f) return INT32_MIN;
    const double r = trunc((double)f);
    if (r >= 2147483647.0) return INT32_MAX;
    if (r <= -2147483648.0) return INT32_MIN;
    return (int32_t)r;
}
/* vctsxs: toward zero, saturated, NaN -> 0 */
static inline int32_t truncVector(float f)
{
    if (f != f) return 0;
    if (f < -2147483648.0f) return INT32_MIN;
    if (f >= 2147483648.0f) return INT32_MAX;
    return (int32_t)f;
}

/* kind 14: the format word of a vertex texture gets 7 in bits 20..23 */
static inline uint32_t format14(uint32_t w) { return (w & ~0x00F00000u) | 0x00700000u; }

/* the vertex texture unit packet (15 words): 8 words at 0x1A00 + 32*unit, then 0x1840, 0xB00, 0x1D00 + 4*unit */
static inline void texturePacket(int32_t unit, const uint32_t r[11], uint32_t w[15])
{
    const uint32_t u = (uint32_t)unit;
    w[0] = ((u << 5) + 0x1A00u) | 0x00200000u;
    for (int i = 0; i < 8; i++) w[1 + i] = r[i];
    w[9] = ((u << 2) + 0x1840u) | 0x00040000u; w[10] = r[8];
    w[11] = ((u << 2) + 0x0B00u) | 0x00040000u; w[12] = r[9];
    w[13] = ((u << 2) + 0x1D00u) | 0x00040000u; w[14] = r[10];
}

/* the cell of a sheet of cols x rows picked by `pick`: (col / cols, row / rows, row / rows, row / rows) */
static inline void sheetCell(int32_t cols, int32_t rows, uint32_t pick, uint32_t out[4])
{
    const int32_t n = remw((int32_t)pick, (int32_t)((uint32_t)cols * (uint32_t)rows));
    const int32_t row = divw(n, cols), col = (int32_t)((uint32_t)n - (uint32_t)row * (uint32_t)cols);
    out[0] = bitsOf((float)col / (float)cols);
    out[1] = out[2] = out[3] = bitsOf((float)row / (float)rows);
}

/* The game's sine and cosine of `a` (the vector code in kind 3): a quadrant from a * 2/pi (+-0.5, toward zero), the
 * remainder by pi/2 in two parts (high, low), polynomials for sin and cos of the remainder, the quadrant's swap and
 * signs. Every step a single fused or IEEE operation, as there. */
static inline void gameSinCos(float a, float& sinA, float& cosA)
{
    const float twoOverPi = floatOf(0x3F22F983u), hi = floatOf(0x3FC90FDAu), lo = floatOf(0x33A22169u);
    const float c3 = floatOf(0xBAB24993u), c2 = floatOf(0x3D2AA036u), c1 = floatOf(0xBEFFFFDFu);
    const float s3 = floatOf(0xB94C8C6Eu), s2 = floatOf(0x3C088342u), s1 = floatOf(0xBE2AAAA1u);
    const float q = fmaf(a, twoOverPi, 0.0f);
    const float half = floatOf(0x3F000000u | (bitsOf(q) & 0x80000000u));
    const int32_t n = truncVector(q + half);
    const float nf = (float)n;
    const float r = -fmaf(nf, hi, -a);                                    /* vnmsubfp: -(n*hi - a) */
    const float x = -fmaf(nf, lo, -r);
    const float x2 = fmaf(x, x, 0.0f), x3 = fmaf(x2, x, 0.0f);
    const float pc = fmaf(fmaf(fmaf(x2, c3, c2), x2, c1), x2, 1.0f);
    const float ps = fmaf(fmaf(fmaf(x2, s3, s2), x2, s1), x3, x);
    const int32_t k = n & 3, k1 = (k + 1);
    const float s = (k & 1) == 0 ? ps : pc, c = (k1 & 1) == 0 ? ps : pc;
    sinA = (k & 2) == 0 ? s : floatOf(bitsOf(s) ^ 0x80000000u);
    cosA = (k1 & 2) == 0 ? c : floatOf(bitsOf(c) ^ 0x80000000u);
}

/* NaN bits: these words only go to the GPU (no game code reads them back), so a NaN's payload and sign are left as
 * SSE / fmaf make them (the zero lanes do copy the PS3's c*0); a NaN here is a fault either way and the check reports it.
 * kind 3's two rows: (c cos, -c sin, b, 0) and (c sin, c cos, b, 0); the 0 is c*0 (a NaN for an infinite c) */
static inline void rotationRows(float a, float b, float c, uint32_t w[8])
{
    float sinA, cosA;
    gameSinCos(a, sinA, cosA);
    const uint32_t cb = bitsOf(c);
    const uint32_t zero = (cb & 0x7F800000u) != 0x7F800000u ? 0u : isNan(cb) ? (cb | 0x00400000u) : 0x7FC00000u;
    const float ncs = fmaf(c, floatOf(bitsOf(sinA) ^ 0x80000000u), 0.0f);
    w[0] = bitsOf(fmaf(c, cosA, 0.0f)); w[1] = bitsOf(ncs); w[2] = bitsOf(b); w[3] = zero;
    w[4] = bitsOf(fmaf(c, sinA, 0.0f)); w[5] = bitsOf(fmaf(c, cosA, 0.0f)); w[6] = bitsOf(b); w[7] = zero;
}

/* NaN bits: GPU-only words as above; vminfp / vmaxfp's "the NaN stays" is kept, its payload is fmaf's.
 * kind 6: rows (3 x 4 lanes) times (x, y, z), clamped to 0..1 as vminfp/vmaxfp do (a NaN stays) */
static inline void clampedProduct(const uint32_t rows[12], const uint32_t v[3], uint32_t out[4])
{
    for (int i = 0; i < 4; i++) {
        float s = fmaf(floatOf(rows[i]), floatOf(v[0]), 0.0f);
        s = fmaf(floatOf(rows[4 + i]), floatOf(v[1]), s);
        s = fmaf(floatOf(rows[8 + i]), floatOf(v[2]), s);
        const uint32_t sb = bitsOf(s);
        if (isNan(sb)) { out[i] = sb | 0x00400000u; continue; }
        if (s > 1.0f) s = 1.0f;
        if (!(s > 0.0f)) s = 0.0f;
        out[i] = bitsOf(s);
    }
}

}   /* namespace vpure */

#ifndef VERTEX_CONSTANTS_PURE_ONLY
using namespace vpure;

/* ---- where the game keeps things (v1.04 EBOOT) ---- */
static const Addr kProgramHolderAt = 0x009AB84C;  /* -> the word holding -> the fragment program in use (kind 11) */
static const uint32_t kTwoPiBits = 0x40C90FDBu;    /* 2 pi, [0x7CC930] */
static const int kGroup = 6;                       /* main_thread.cpp kGroups: model draws (PS3_PC_MODELDRAW) */
static const char* const kFn = "vertex_constants";

PC_INLINE void callGame(ppu_context* c, uint32_t code, uint32_t returnAddress) { call(c, Method{code, (uint32_t)c->gpr[2]}, returnAddress); }
/* lfs: a single's exact double, whatever the PC's MXCSR says (NaN payloads and denormals kept) */
PC_INLINE double fprOf(uint32_t b)
{
    const uint64_t sign = (uint64_t)(b >> 31) << 63;
    const uint32_t e = (b >> 23) & 0xFFu, m = b & 0x7FFFFFu;
    if (e == 0xFFu) {
        const uint64_t d = sign | 0x7FF0000000000000ull | ((uint64_t)m << 29);
        double r; memcpy(&r, &d, 8); return r;
    }
    if (e == 0) { const double r = (double)m * 0x1p-149; return sign ? -r : r; }
    return (double)floatOf(b);
}
PC_INLINE uint32_t load16(Addr a) { uint16_t v; memcpy(&v, vm_base + a, 2); return __builtin_bswap16(v); }
PC_INLINE uint32_t vectorLane0(Addr a) { return load32(a & ~15u); }

struct VertexRecord {                             /* the check's: what the walk would do */
    enum { kWords = 4096, kPatches = 64, kStores = 256 };
    uint32_t words[kWords]; uint8_t approx[kWords]; uint32_t n;
    struct Patch { Addr program; int32_t slot; uint32_t w[12]; uint8_t fetch; } patch[kPatches];
    uint32_t patches;
    struct Store { Addr at; uint32_t w; } store[kStores];
    uint32_t stores;
    uint32_t kinds[16];
    Addr cursor, end;
    bool over;
};

struct Walk {
    ppu_context* c;
    VertexRecord* rec;
    Addr table, holder, values, findObject, bytes, findBase, scene, last, gcm, cell;
    Addr sp;
};

/* a word of memory the walk itself may have changed (the caches): the check keeps its stores aside */
static uint32_t readWord(const Walk& w, Addr a)
{
    if (w.rec)
        for (uint32_t i = w.rec->stores; i-- > 0; )
            if (w.rec->store[i].at == a) return w.rec->store[i].w;
    return load32(a);
}
static void writeWord(Walk& w, Addr a, uint32_t v)
{
    if (!w.rec) { store32(a, v); return; }
    if (w.rec->stores == VertexRecord::kStores) { w.rec->over = true; return; }
    w.rec->store[w.rec->stores++] = VertexRecord::Store{a, v};
}

/* n command words at the write head. No room: the context's callback (0x536634, words needed); when that makes
 * none (it returns non-zero) the game leaves the packet out. */
static bool packet(Walk& w, const uint32_t* words, uint32_t n, uint8_t approx, uint32_t returnAddress, const char* field = 0)
{
    const uint32_t bytes = 4 * n;
    if (VertexRecord* rec = w.rec) {
        if (rec->over || (uint32_t)(rec->cursor + bytes) > rec->end || rec->n + n > VertexRecord::kWords) { rec->over = true; return false; }
        for (uint32_t i = 0; i < n; i++) { rec->words[rec->n + i] = words[i]; rec->approx[rec->n + i] = i >= 2 ? approx : 0; }
        rec->n += n;
        rec->cursor += bytes;
        return true;
    }
    ppu_context* c = w.c;
    /* (main4) PS3_PC_SUBMIT_OPS: a constant packet (0x1EFC, one to three rows) goes to the renderer as an op */
    if ((words[0] & 0xE003FFFFu) == 0x00001EFCu && n >= 6 && (n - 2) % 4 == 0 && ((words[0] >> 18) & 0x7FFu) == n - 1 &&
        opsConst(w.gcm, (int32_t)words[1], words + 2, (n - 2) / 4)) {
        if (field) nanWords(kGroup, kFn, field, words + 2, n - 2);
        return true;
    }
    Addr at = load32(w.gcm + 8);
    if ((uint32_t)(at + bytes) > load32(w.gcm + 4)) {
        c->gpr[3] = w.gcm; c->gpr[4] = n;
        callGame(c, 0x00536634, returnAddress);
        if ((uint8_t)c->gpr[3]) return false;
        at = load32(w.gcm + 8);
    }
    storeWords(at, words, n);
    store32(w.gcm + 8, at + bytes);
    if (field) nanFloats(kGroup, kFn, field, at + 8, n - 2);    /* words 0, 1: header and slot */
    return true;
}
/* a one-row constant: (0x00141EFC, slot, 4 words) */
static void row(Walk& w, int32_t slot, const uint32_t v[4], uint8_t approx, uint32_t returnAddress, const char* field)
{
    const uint32_t p[6] = {0x00141EFCu, (uint32_t)slot, v[0], v[1], v[2], v[3]};
    packet(w, p, 6, approx, returnAddress, field);
}
PC_INLINE int32_t slotAt(const Walk& w, uint32_t offset) { return (int16_t)load16(w.table + offset); }   /* a constant slot of T, -1 = none */

/* 0x34B450: a point of a 2D curve. (byte +1, byte +2, time, f2, f3, n, f4, f5, f6, -> x, -> y) */
static void curve(Walk& w, double f1, double f2, double f3, int32_t n, double f4, double f5, double f6, uint32_t returnAddress, uint32_t out[2])
{
    ppu_context* c = w.c;
    c->gpr[3] = load8(w.bytes + 1); c->gpr[4] = load8(w.bytes + 2); c->gpr[8] = (uint64_t)(int64_t)n;
    c->fpr[1] = f1; c->fpr[2] = f2; c->fpr[3] = f3; c->fpr[4] = f4; c->fpr[5] = f5; c->fpr[6] = f6;
    store32(w.sp + 0x78, 0); store32(w.sp + 0x7C, w.sp + 0x90);
    store32(w.sp + 0x80, 0); store32(w.sp + 0x84, w.sp + 0x98);
    callGame(c, 0x0034B450, returnAddress);
    out[0] = load32(w.sp + 0x90); out[1] = load32(w.sp + 0x98);
}
/* 0x6245A8 (r4 = 0): the game's sine */
static float sine(Walk& w, float x, uint32_t returnAddress)
{
    w.c->fpr[1] = (double)x; w.c->gpr[4] = 0;
    callGame(w.c, 0x006245A8, returnAddress);
    return (float)w.c->fpr[1];
}
/* 0x34B0C8: the entry for the material's first word in the find object's list, or 0 */
static Addr findSlot(Walk& w, uint32_t returnAddress)
{
    ppu_context* c = w.c;
    c->gpr[3] = w.findBase; c->gpr[4] = load32(w.findObject + 0x20); c->gpr[5] = (uint64_t)(int64_t)(int32_t)load32(w.values);
    callGame(c, 0x0034B0C8, returnAddress);
    return (Addr)c->gpr[3];
}
/* a found 3x4 matrix (entry + 4: 12 words) as rows (x, y, z, 0) (and the fourth row (x, y, z, 1)), or the identity */
static void matrixRows(Addr found, uint32_t rows[16])
{
    for (int r = 0; r < 4; r++)
        for (int i = 0; i < 4; i++) rows[4 * r + i] = r == i ? 0x3F800000u : 0;
    if (!found) return;
    for (int r = 0; r < 4; r++)
        for (int i = 0; i < 3; i++) rows[4 * r + i] = load32(found + 4 + 12 * r + 4 * i);
}

/* kind 4 / 14: the frame's texture record idx as vertex texture unit [T+0xA6], then its flag at [T+0xAC] */
static void sceneTexture(Walk& w, uint32_t kind, uint32_t idx)
{
    const int32_t unit = slotAt(w, 0xA6);
    if (unit < 0) return;
    if (w.last) {
        if (readWord(w, w.last) == idx) return;
        writeWord(w, w.last, idx);
    }
    const Addr r = w.scene + idx * 0x2Cu + 0x24C;
    uint32_t rec[11], p[15];
    for (int i = 0; i < 11; i++) rec[i] = load32(r + 4 * i);
    if (kind == 14) rec[2] = format14(rec[2]);
    texturePacket(slotAt(w, 0xA6), rec, p);
    packet(w, p, 15, 0, 0x0034DDCC);
    const int32_t flagSlot = slotAt(w, 0xAC);
    if (flagSlot < 0) return;
    const uint32_t v[4] = {load32(w.scene + 0x2FC + idx * 4u) == 1 ? 0x3F800000u : 0u, 0, 0, 0};
    row(w, flagSlot, v, 0, 0x0034DF10, "vertex texture flag");
}

/* kind 10: the material's records idx, idx+1, idx+2 as vertex texture units [T+0xA4], [T+0xA6], [T+0xAC] */
static void materialTextures(Walk& w, uint32_t idx)
{
    const uint32_t offsets[3] = {0xA4, 0xA6, 0xAC};
    const uint32_t back[3] = {0x0034DB14, 0x0034DAF0, 0x0034DAA8};
    for (int k = 0; k < 3; k++) {
        const Addr r = w.values + (idx + (uint32_t)k) * 0x2Cu + 8;
        uint32_t rec[11], p[15];
        for (int i = 0; i < 11; i++) rec[i] = load32(r + 4 * i);
        texturePacket(slotAt(w, offsets[k]), rec, p);
        packet(w, p, 15, 0, back[k]);
    }
}

static void walk(Walk& w)
{
    ppu_context* c = w.c;
    const Addr t = w.table;
    Addr p = w.values + load32(t + 0xB4) * 0x2Cu + 8 + load32(t + 0xB8) * 4u;
    for (int32_t i = 0; i < (int32_t)load32(t + 0xC0); i++) {
        if (w.rec && w.rec->over) return;
        const uint32_t kind = load32(t + 0xC4 + 4u * (uint32_t)i);
        const Addr q = p;
        auto word = [&](int k) { return load32(q + 4u * (uint32_t)k); };
        if (w.rec) w.rec->kinds[kind > 14 ? 15 : kind]++;
        switch (kind) {
        case 0: {                                 /* the curve at the time */
            p += 0x18;
            if (slotAt(w, 0xA4) == -1) break;
            uint32_t xy[2];
            curve(w, fprOf(vectorLane0(w.scene + 0x160)), fprOf(word(0)), fprOf(word(1)), (int32_t)word(2), fprOf(word(3)), fprOf(word(4)), fprOf(word(5)),
                  0x0034C708, xy);
            const uint32_t v[4] = {xy[0], xy[1], 0, 0};
            row(w, slotAt(w, 0xA4), v, 0, 0x0034DEAC, "curve point");
            break;
        }
        case 1: {                                 /* the curve on a grid of 1/p6 x 1/p7, snapped to its cells */
            p += 0x20;
            if (slotAt(w, 0xA4) == -1) break;
            const float sx = 1.0f / floatOf(word(6)), sy = 1.0f / floatOf(word(7));
            uint32_t xy[2];
            curve(w, fprOf(vectorLane0(w.scene + 0x160)), (double)(sx * floatOf(word(0))), (double)(sy * floatOf(word(1))), (int32_t)word(2),
                  fprOf(word(3)), fprOf(word(4)), fprOf(word(5)), 0x0034C7F8, xy);
            const float x = sx * (float)truncWord(fmaf(sx, 0.5f, floatOf(xy[0])) / sx);
            const float y = sy * (float)truncWord(fmaf(sy, 0.5f, floatOf(xy[1])) / sy);
            const uint32_t v[4] = {bitsOf(x), bitsOf(y), 0, 0};
            row(w, slotAt(w, 0xA4), v, 0, 0x0034DE88, "sheet frame point");
            break;
        }
        case 2: {                                 /* the curve with ends 0 and 1 */
            p += 0xC;
            if (slotAt(w, 0xA4) == -1) break;
            uint32_t xy[2];
            curve(w, fprOf(vectorLane0(w.scene + 0x160)), fprOf(word(0)), fprOf(word(1)), (int32_t)word(2), 0.0, 1.0, 1.0, 0x0034C938, xy);
            const uint32_t v[4] = {xy[0], xy[1], 0, 0};
            row(w, slotAt(w, 0xA4), v, 0, 0x0034DE40, "curve point (fixed ends)");
            break;
        }
        case 3: {                                 /* rotation p0*sin(t p1), scale p2*sin(t p3)+1, shift p4*sin(t p5) */
            p += 0x18;
            if (slotAt(w, 0xA4) == -1) break;
            const float t2pi = floatOf(vectorLane0(w.scene + 0x160)) * floatOf(kTwoPiBits) + 0.0f;
            const float s1 = sine(w, t2pi * floatOf(word(1)) + 0.0f, 0x0034CA08);
            const float s2 = sine(w, t2pi * floatOf(word(3)) + 0.0f, 0x0034CA4C);
            const float scale = fmaf(floatOf(word(2)), s2, 1.0f);
            const float s3 = sine(w, t2pi * floatOf(word(5)) + 0.0f, 0x0034CA90);
            const float angle = floatOf(word(0)) * s1, shift = floatOf(word(4)) * s3;
            uint32_t pk[10] = {0x00241EFCu, (uint32_t)slotAt(w, 0xA4)};
            rotationRows(angle, shift, scale, pk + 2);
            packet(w, pk, 10, 1, 0x0034DE64, "rotation scale rows");
            break;
        }
        case 4: case 14:
            p += 4;
            sceneTexture(w, kind, word(0));
            break;
        case 5: {                                 /* a sheet cell by the object's byte; the last cell kept at [cell+0x60] */
            p += 8;
            const int32_t slot = slotAt(w, 0xA8);
            if (slot < 0) break;
            uint32_t v[4];
            sheetCell((int32_t)word(0), (int32_t)word(1), load8(w.bytes + 1), v);
            if (w.cell) {
                const Addr at = (w.cell + 0x60) & ~15u;
                if (vmxEqual(v[0], readWord(w, at)) && vmxEqual(v[1], readWord(w, at + 4))) break;
                for (int k = 0; k < 4; k++) writeWord(w, at + 4 * k, v[k]);
                if (!w.rec) nanFloats(kGroup, kFn, "last sheet cell", at, 4);   /* read back only by vcmpeqfp: a NaN's bits don't matter */
            }
            row(w, slotAt(w, 0xA8), v, 0, 0x0034DB98, "sheet cell");
            break;
        }
        case 6: {                                 /* (p0, p1, p2) through the found matrix, clamped to 0..1 */
            p += 0xC;
            if (slotAt(w, 0xAA) < 0) break;
            uint32_t rows[16], v[4];
            matrixRows(findSlot(w, 0x0034CEC0), rows);
            const uint32_t x[3] = {word(0), word(1), word(2)};
            clampedProduct(rows, x, v);
            row(w, slotAt(w, 0xAA), v, 1, 0x0034DD3C, "matrix times vector (clamped)");
            break;
        }
        case 7: {                                 /* a sheet frame: byte/255 of the frames plus the time at a speed */
            p += 0x10;
            const int32_t slot = slotAt(w, 0xA4);
            if (slot < 0) break;
            const float p0 = floatOf(word(0)), p1 = floatOf(word(1)), cols = floatOf(word(2)), rows = floatOf(word(3));
            const float pick = (float)load8(w.bytes + 1) * floatOf(0x3B808081u);
            const float speed = fmaf(pick, p1 - p0, p0);
            const float moved = speed * floatOf(vectorLane0(w.scene + 0x170)) + 0.0f;
            const int32_t nc = truncWord(cols), nr = truncWord(rows);
            const int32_t n = remw(truncWord(fmaf(pick, cols * rows, moved)), (int32_t)((uint32_t)nc * (uint32_t)nr));
            const uint32_t v[4] = {bitsOf((float)remw(n, nc) / cols), bitsOf((float)divw(n, nr) / rows), 0, 0};
            row(w, slot, v, 0, 0x0034DD84, "sheet frame");
            break;
        }
        case 8: {                                 /* a colour of four bytes / 255 */
            p += 4;
            if (slotAt(w, 0xAC) < 0) break;
            uint8_t b[4] = {0xFF, 0xFF, 0xFF, 0xFF};
            if (word(0) == 1) b[0] = b[1] = b[2] = (uint8_t)truncWord(fmaf(loadFloat(w.scene + 0x184), 255.0f, 0.5f));
            else if (word(0) == 2) for (int k = 0; k < 4; k++) b[k] = load8(w.scene + 0x180 + k);
            uint32_t v[4];
            for (int k = 0; k < 4; k++) v[k] = bitsOf((float)b[k] * floatOf(0x3B808081u));
            row(w, slotAt(w, 0xAC), v, 0, 0x0034DA84, "colour");
            break;
        }
        case 9: {                                 /* a sheet cell, then the cell's size (its numerator by byte +7) */
            p += 0x20;
            const int32_t slot = slotAt(w, 0xA8);
            if (slot < 0) break;
            const int32_t cols = (int32_t)word(0), rows = (int32_t)word(1), a = (int32_t)word(2), b = (int32_t)word(3);
            uint32_t v[4];
            sheetCell(cols, rows, load8(w.bytes + 1), v);
            row(w, slot, v, 0, 0x0034DACC, "sheet cell");
            const int32_t sizeSlot = slotAt(w, 0xAC);
            if (sizeSlot < 0) break;
            const uint32_t pick = load8(w.bytes + 7) & 0xFu;
            const float inv = 1.0f / (float)a;
            const float num = pick == 1 ? (float)(int32_t)word(4) * inv : pick == 2 ? (float)(int32_t)word(5) * inv
                            : pick == 4 ? (float)(int32_t)word(6) * inv : 0.0f;
            const float h = num / (float)rows;
            const uint32_t s[4] = {bitsOf(inv), bitsOf(h), a == b ? bitsOf(inv) : 0x3F800000u, a == b ? bitsOf(h) : 0u};
            row(w, sizeSlot, s, 0, 0x0034DD18, "sheet cell size");
            break;
        }
        case 10: {
            p += 4;
            if (slotAt(w, 0xA4) < 0) break;
            materialTextures(w, word(0) + ((load8(w.bytes + 7) & 0xFu) == 4 ? 3u : 0u));
            break;
        }
        case 11: {                                /* a 3x4 matrix: found (word 0 set) or the stream's 3x3 */
            p += 0x28;
            const int32_t slot = slotAt(w, 0xAE), fragmentSlot = slotAt(w, 0xB0);
            if (slot < 0 && fragmentSlot < 0) break;
            const bool found = word(0) != 0;
            uint32_t rows[16];
            if (found) matrixRows(findSlot(w, 0x0034DC04), rows);
            else {
                for (int r = 0; r < 3; r++) {
                    for (int k = 0; k < 3; k++) rows[4 * r + k] = word(1 + 3 * r + k);
                    rows[4 * r + 3] = 0;
                }
                rows[12] = rows[13] = rows[14] = 0; rows[15] = 0x3F800000u;
            }
            const Addr at = (w.sp + 0x2B0) & ~15u;
            if (!w.rec) storeWords(at, rows, 16);
            if (slotAt(w, 0xAE) >= 0) {
                uint32_t pk[14] = {0x00341EFCu, (uint32_t)slotAt(w, 0xAE)};
                memcpy(pk + 2, rows, 48);
                packet(w, pk, 14, 0, 0x0034DB74, "matrix rows");
            }
            const int32_t fs = slotAt(w, 0xB0);
            if (fs < 0) break;
            Addr program;
            if (!w.holder) {
                const Addr holder = load32(load32(kProgramHolderAt));
                if (!holder) break;
                program = load32(holder);
            } else {
                program = load32(w.holder);
            }
            if (VertexRecord* rec = w.rec) {
                if (w.holder && !program) break;
                if (rec->patches == VertexRecord::kPatches) { rec->over = true; break; }
                VertexRecord::Patch& pt = rec->patch[rec->patches++];
                pt.program = program; pt.slot = fs; pt.fetch = !program || !load8(program + 0x14);
                memcpy(pt.w, rows, 48);
                break;
            }
            nanFloats(kGroup, kFn, "fragment matrix rows", at, 12);
            c->gpr[4] = (uint64_t)(int64_t)fs;
            if (!w.holder) {                       /* 0x2FEDB0 (program, slot, 3, rows) */
                c->gpr[3] = program; c->gpr[5] = 3; c->gpr[6] = at;
                callGame(c, 0x002FEDB0, 0x0034DEF0);
            } else {                               /* 0x34E774 (holder, slot, rows, -) */
                c->gpr[3] = w.holder; c->gpr[5] = at; c->gpr[6] = found ? 0 : load32(w.bytes + 0xC);
                callGame(c, 0x0034E774, 0x0034D978);
            }
            break;
        }
        case 12: {                                /* fract(speed * time + byte / 256) */
            p += 4;
            const int32_t slot = slotAt(w, 0xAC);
            if (slot < 0) break;
            const float x = fmaf(floatOf(word(0)), floatOf(vectorLane0(w.scene + 0x160)), (float)load8(w.bytes + 1) * 0.00390625f);
            uint32_t pk[6] = {0x00141EFCu, (uint32_t)slot, 0, 0, 0, 0};
            if (VertexRecord* rec = w.rec) {      /* the fraction: the game's fmod, run here too (it changes nothing) */
                if (rec->over || (uint32_t)(rec->cursor + 24) > rec->end) { rec->over = true; break; }
                c->fpr[1] = (double)x; c->fpr[2] = 1.0;
                callGame(c, 0x00622830, 0x0034DA50);
                pk[2] = bitsOf((float)c->fpr[1]);
                packet(w, pk, 6, 0, 0x0034DD60);
                break;
            }
            if (g_submitOps) {                    /* (main4) PS3_PC_SUBMIT_OPS: the fraction first, then the row as an op */
                c->fpr[1] = (double)x; c->fpr[2] = 1.0;
                callGame(c, 0x00622830, 0x0034DA50);
                pk[2] = bitsOf((float)c->fpr[1]);
                if (opsConst(w.gcm, slot, pk + 2, 1)) { nanWords(kGroup, kFn, "scroll value", pk + 2, 1); break; }
                Addr at = load32(w.gcm + 8);      /* refused: the packet as before (the fraction is already made) */
                if ((uint32_t)(at + 24) > load32(w.gcm + 4)) {
                    c->gpr[3] = w.gcm; c->gpr[4] = 6;
                    callGame(c, 0x00536634, 0x0034DD60);
                    if ((uint8_t)c->gpr[3]) break;
                    at = load32(w.gcm + 8);
                }
                storeWords(at, pk, 6);
                store32(w.gcm + 8, at + 24);
                nanFloats(kGroup, kFn, "scroll value", at + 8, 1);
                break;
            }
            Addr at = load32(w.gcm + 8);
            if ((uint32_t)(at + 24) > load32(w.gcm + 4)) {
                c->gpr[3] = w.gcm; c->gpr[4] = 6;
                callGame(c, 0x00536634, 0x0034DD60);
                if ((uint8_t)c->gpr[3]) break;
                at = load32(w.gcm + 8);
            }
            c->fpr[1] = (double)x; c->fpr[2] = 1.0;
            callGame(c, 0x00622830, 0x0034DA50);
            pk[2] = bitsOf((float)c->fpr[1]);
            storeWords(at, pk, 6);
            store32(w.gcm + 8, at + 24);
            nanFloats(kGroup, kFn, "scroll value", at + 8, 1);
            break;
        }
        case 13:
            p += 4;
            break;
        default:                                  /* not a kind: nothing, the stream stays */
            break;
        }
    }
}

static Walk walkOf(ppu_context* c, VertexRecord* rec)
{
    const Addr entrySp = (Addr)c->gpr[1];
    Walk w;
    w.c = c; w.rec = rec;
    w.table = argInt(c, 3); w.holder = argInt(c, 4); w.values = argInt(c, 5); w.findObject = argInt(c, 6);
    w.bytes = argInt(c, 7); w.findBase = argInt(c, 8); w.scene = argInt(c, 9); w.last = argInt(c, 10);
    w.gcm = load32(entrySp + 0x74); w.cell = load32(entrySp + 0x7C);
    w.sp = entrySp - 0x4D0;
    return w;
}

void vertex_constants(ppu_context* c)
{
    const uint64_t lr = c->lr;
    Walk w = walkOf(c, 0);
    {
        StackFrame f(c, 0x4D0 - 0x70);
        walk(w);
    }
    c->gpr[3] = load32(w.table + 0xC0);
    c->lr = lr;
}

/* ================================================================================================================
 * The check (PS3_PC_MAIN1_CHECK) */
VertexConstantsCheck g_vertexConstantsCheck;
static int s_checkBusy;

static double floatDifference(uint32_t a, uint32_t b)
{
    if (a == b) return 0;
    const float x = floatOf(a), y = floatOf(b);
    if (x != x || y != y) return (x != x) == (y != y) ? 0 : 1;
    const double ax = fabs((double)x), d = fabs((double)x - (double)y);
    return d / (ax > 1e-3 ? ax : 1e-3);
}
static inline uint32_t rotate16(uint32_t w) { return (w << 16) | (w >> 16); }

void vertex_constants_check(ppu_context* c, ppu_hook_body body)
{
    VertexConstantsCheck& k = g_vertexConstantsCheck;
    if (__atomic_exchange_n(&s_checkBusy, 1, __ATOMIC_ACQUIRE)) { runBody(c, body); return; }
    static VertexRecord rec;
    const ppu_context entry = *c;
    Walk w = walkOf(c, &rec);
    rec.n = rec.patches = rec.stores = 0; rec.over = false;
    memset(rec.kinds, 0, sizeof rec.kinds);
    rec.cursor = load32(w.gcm + 8); rec.end = load32(w.gcm + 4);
    const Addr start = rec.cursor;
    {
        StackFrame f(c, 0x4D0 - 0x70);
        walk(w);
    }
    *c = entry;
    runBody(c, body);
    k.tables++;
    for (int i = 0; i < 16; i++) k.kinds[i] += rec.kinds[i];
    __atomic_store_n(&s_checkBusy, 0, __ATOMIC_RELEASE);
    if (rec.over) { k.skipped++; return; }
    k.words += rec.n;
    const uint32_t moved = load32(w.gcm + 8) - start;
    uint32_t bad = 0, at = 0;
    double worst = 0;
    if (moved != 4 * rec.n) bad++;
    for (uint32_t i = 0; !bad && i < rec.n; i++) {
        const uint32_t g = load32(start + 4 * i);
        const double d = rec.approx[i] ? floatDifference(g, rec.words[i]) : g == rec.words[i] ? 0 : 1;
        if (d > worst) worst = d;
        if (d > 1e-5) { bad++; at = i; }
    }
    for (uint32_t i = 0; i < rec.stores; i++)
        if (load32(rec.store[i].at) != rec.store[i].w) bad++;
    /* the fragment constants: the patched places now hold the rows (the last patch of a program counts) */
    for (uint32_t pi = rec.patches; pi-- > 0; ) {
        const VertexRecord::Patch& pt = rec.patch[pi];
        bool later = false;
        for (uint32_t q = pi + 1; q < rec.patches && !later; q++) later = rec.patch[q].program == pt.program;
        const Addr code = pt.program ? load32(pt.program + 0x10) : 0;
        if (pt.fetch || !code || later) continue;
        const Addr table = load32(load32(pt.program + 8) + 0x24);
        for (uint32_t j = 0; j < 3; j++) {
            const Addr list = table + load32(table + (uint32_t)(pt.slot + (int32_t)j) * 4u + 0x18);
            for (uint32_t s = 0, n = load16(list); s < n; s++) {
                const Addr where = code + ((load16(list + 2 + 2 * s) << 4) & 0xFF0u);
                for (uint32_t e = 0; e < 4; e++) bad += rotate16(load32(where + 4 * e)) != pt.w[4 * j + e];
            }
        }
    }
    if (worst > k.worst) k.worst = worst;
    if (!bad) return;
    k.wrong++;
    if (k.shown++ < 8)
        fprintf(stderr, "[main1-check] vertex_constants(%08X, %08X, %08X) from %08X: %u differences; game wrote %u words, pc %u (first word difference at %u: game %08X pc %08X)\n",
                argInt(&entry, 3), argInt(&entry, 5), argInt(&entry, 9), (uint32_t)entry.lr, bad, moved / 4, rec.n, at,
                at < rec.n ? load32(start + 4 * at) : 0, at < rec.n ? rec.words[at] : 0);
}

void vertex_constants_check_report()
{
    const VertexConstantsCheck& k = g_vertexConstantsCheck;
    if (!k.tables) return;
    fprintf(stderr, "[main1-check] vertex_constants: %llu tables, %llu words, %llu not the same, %llu without room (not compared), worst rotation/product difference %.2e; kinds",
            (unsigned long long)k.tables, (unsigned long long)k.words, (unsigned long long)k.wrong, (unsigned long long)k.skipped, k.worst);
    for (int i = 0; i < 16; i++)
        if (k.kinds[i]) fprintf(stderr, " %d:%llu", i, (unsigned long long)k.kinds[i]);
    fprintf(stderr, "\n");
}
#endif   /* VERTEX_CONSTANTS_PURE_ONLY */

}   /* namespace game */
