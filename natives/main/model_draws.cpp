/* The PPU side of the model draws: the code that turns a view's draw lists into GPU work.
 *
 * A view's submission (0x47D664) hands its draw list to 0xCE464, which sorts the items and, in order, opens and
 * closes the render groups their objects belong to (callbacks of a 40-entry table) and calls each object's draw
 * method. For a model that is 0x2FDE18: the material bind 0x2FDAC4 (vertex program, fragment program, a few
 * per-material constants), then the object's draw and finish methods; a mesh draw ends in 0x301094 (the noise
 * texture, a vertex stream, the mesh's render state, the bone matrices, the eye constant, the mesh's own draw
 * method), whose draw path reaches 0x2FB8F0: the material's texture units and its constants table 0x34E97C, which
 * writes vertex program constants straight into the GCM command buffer and patches fragment program constants into
 * the program's microcode (0x2FEDB0). Colour constants flagged sRGB are made linear on the way (the SDK's powf4).
 *
 * The GCM setters (0x548xxx-0x54Cxxx) are hooked by engine/libs/game/inf2_gfx.c (they record native ops): they are
 * called here through game::call, with the arguments and return addresses of the game's own call sites, in the
 * game's order. 0x34E97C writes its command words itself, as the game did. 0x2FDAC4 is also a [gfx] hook (opt-in
 * whole bind, PS3_PC_PPU_NATIVE bit 1024): only one function can sit in a hook slot; this version calls the same
 * three setters, so the setters' own [gfx] hooks still record. 0x301094 / 0x300ED8 are PS3_PC_GFX_TIME timing slots
 * (research only). */
#ifndef MODEL_DRAWS_PURE_ONLY
#include <math.h>
#include <stdio.h>

#include "math3d.h"
#include "model_draws.h"
#include "nan_check.h"
#include "gfx_ops.h"
#else
#include <math.h>
#include <stdint.h>
#include <string.h>
#endif

namespace game {

/* ---- pure logic (no game memory; host tests include this part only) --------------------------------------- */
namespace pure {

static inline uint32_t bitsOf(float f) { uint32_t b; memcpy(&b, &f, 4); return b; }
static inline float floatOf(uint32_t b) { float f; memcpy(&f, &b, 4); return f; }
static inline bool isNan(uint32_t b) { return (b & 0x7FFFFFFFu) > 0x7F800000u; }
/* fcmpu's "equal" (the PPU's FPU: a denormal is a number, -0 = +0, NaN equals nothing), whatever the PC's MXCSR says */
static inline bool fpuEqual(uint32_t a, uint32_t b)
{
    if (isNan(a) || isNan(b)) return false;
    return a == b || !((a | b) & 0x7FFFFFFFu);
}
/* the vector unit (non-Java mode) reads a denormal as a zero of its sign, and writes one so */
static inline uint32_t flushBits(uint32_t b) { return (b & 0x7F800000u) ? b : (b & 0x80000000u); }
static inline bool vmxEqual(uint32_t a, uint32_t b) { return fpuEqual(flushBits(a), flushBits(b)); }

/* One word of a material's constants table: the constant register (high half), bit 15 = an sRGB colour, bits 14..10
 * the kind (0..11; anything else is skipped), bits 9..0 the value's place in words. */
struct Param { int32_t slot, type; bool srgb; uint32_t offset; };
static inline bool decodeParam(uint32_t w, Param& p)
{
    const int32_t type = (int32_t)(int16_t)(uint16_t)(w << 1) >> 11;
    if ((uint32_t)type > 11u) return false;
    p.slot = (int16_t)(w >> 16);
    p.type = type;
    p.srgb = (w >> 15) & 1u;
    p.offset = (w & 0x3FFu) * 4u;
    return true;
}

/* sRGB -> linear of one lane, as the game's inlined powf4: x <= thr ? x*c : pow(x*a + b, y), with that function's
 * edges: the power of a NaN is the NaN itself, an exponent of 0 gives 1 (and a base of 1), results from 2^-126 down
 * are 0 and from 2^128 on infinity, a negative base gives |base|^y (negative when y is an odd whole number). The
 * PS3 used polynomials for log2 and exp2; these are the exact ones (the last bit may differ). */
/* NaN bits as the PS3's: a NaN colour comes back as (x*a + b), i.e. x quieted with its sign (vmaddfp's vA); a NaN made
 * from numbers (only a NaN exponent) is 0x7FC00000. */
static inline uint32_t linearOf(uint32_t xBits, float y, float c, float a, float b, float thr)
{
    const float x = floatOf(flushBits(xBits));
    if (thr >= x) return flushBits(bitsOf(x * c + 0.0f));
    if (y == 0.0f) return 0x3F800000u;
    const float t = floatOf(flushBits(bitsOf((float)((double)x * a + b))));
    if (t != t) return bitsOf(t);
    const double l = log2(fabs((double)t)), power = l == 0 && t > 0 ? 0.0 : (double)y * l;
    uint32_t out = power != power ? 0x7FC00000u : power >= 128 ? 0x7F800000u : power <= -126 ? 0u : bitsOf((float)exp2(power));
    const float ay = fabsf(y);
    const uint32_t whole = ay != ay ? 0u : ay >= 4294967296.0f ? 0xFFFFFFFFu : (uint32_t)ay;
    if ((bitsOf(t) & 0x80000000u) && (whole & 1u)) out ^= 0x80000000u;
    return out;
}

}   /* namespace pure */

#ifndef MODEL_DRAWS_PURE_ONLY
using namespace pure;

/* ---- where the game keeps things (v1.04 EBOOT) ---- */
static const Addr kGcmContextAt = 0x009AA764;   /* -> the word holding the current GCM context's address */
static const Addr kBindLimitAt = 0x009AA768;    /* -> +0x2030: the start of the 4.5 MB the material ranges are reset in */
static const Addr kFrameStateAt = 0x009AA73C;   /* -> the render state; +0x3C68 the last material constants block */
static const Addr kMatricesAt = 0x009AA7DC;     /* -> the view's matrices (+0xA0 the eye, +0x130 / +0x180, +0x170 the shift) */
static const Addr kTableContextAt = 0x009AA79C; /* the GCM context the constants table is written into */
static const Addr kFragmentAt = 0x009AA7B4;     /* -> -> the fragment program in use */
static const Addr kUploadListAt = 0x009AA7B8;   /* -> the list of extra vertex uploads (+0x10) */
static const Addr kNoiseTextureAt = 0x009A1EE4; /* -> the noise texture object (made at the first use) */
static const Addr kListStateAt = 0x009A1AE0;    /* -> +0x30 the list being drawn, +0x34 the item */
static const Addr kListCompareAt = 0x009A1B34;  /* the draw-list sort's compare function (descriptor) */
static const Addr kGroupsAt = 0x009A1B38;       /* -> 40 render groups x {open, first, close} callbacks */
static const Addr kSubGroupsAt = 0x009A1B3C;    /* -> sub-groups x {?, open, ?} */
static const Addr kScratchAt = 0x009AB8F8;      /* -> the constants table's matrix scratch (static) */
static const Addr kSrgbAt[5] = {0x009AB884, 0x009AB878, 0x009AB87C, 0x009AB880, 0x009AB888};   /* -> y, c, a, b, thr (vectors) */

static const int kGroup = 6;                    /* PS3_PC_MODELDRAW (the NaN check's group) */
PC_INLINE uint32_t load16(Addr a) { uint16_t v; memcpy(&v, vm_base + a, 2); return __builtin_bswap16(v); }
PC_INLINE Addr gcmContext() { return load32(load32(kGcmContextAt)); }
PC_INLINE void callGame(ppu_context* c, uint32_t code, uint32_t returnAddress) { call(c, Method{code, (uint32_t)c->gpr[2]}, returnAddress); }
PC_INLINE void callDescriptor(ppu_context* c, Addr d, uint32_t returnAddress) { call(c, Method{load32(d), load32(d + 4)}, returnAddress); }
PC_INLINE uint32_t rotate16(uint32_t w) { return (w << 16) | (w >> 16); }

/* 0x54BB60: one GCM register (method, value) */
static void setRegister(ppu_context* c, uint32_t methodWord, uint32_t value, uint32_t returnAddress)
{
    const uint32_t pair[2] = {methodWord, value};               /* (main4) PS3_PC_SUBMIT_OPS: as an op, no setter call */
    if (opsRegs(gcmContext(), pair, 1)) return;
    c->gpr[3] = gcmContext(); c->gpr[4] = methodWord; c->gpr[5] = value;
    callGame(c, 0x0054BB60, returnAddress);
}
/* 0x54AA20: one transform constant row (slot, 16 bytes at a guest address) */
static void setConstantRow(ppu_context* c, uint32_t slot, Addr row, uint32_t returnAddress)
{
    {                                                           /* (main4) PS3_PC_SUBMIT_OPS: as an op, no setter call */
        const Addr r = row & ~15u;
        const uint32_t w[4] = {load32(r), load32(r + 4), load32(r + 8), load32(r + 12)};
        if (opsConst(gcmContext(), (int32_t)slot, w, 1)) return;
    }
    c->gpr[3] = gcmContext(); c->gpr[4] = slot; c->gpr[5] = row & ~15u;
    callGame(c, 0x0054AA20, returnAddress);
}

/* ================================================================================================================
 * 0x2FEDB0 (the function map's "gcm_upload_bone_palette"): fragment program constants. (program, first constant,
 * count, values: count x 16 bytes). A fragment program's constants live in its microcode: each constant has a list
 * of the instruction slots (16 bytes each) that read it. The values go in with their halves swapped (the RSX's
 * order); if any slot of a constant holds something else, all its slots are written. A program not fetched yet
 * (byte +0x14 = 0) is fetched first (0x2FA488). r3 afterwards: as the game leaves it. */
static void patchFragmentConstants(ppu_context* c, Addr program, int32_t first, int32_t count, Addr values, const char* fn)
{
    if (!load8(program + 0x14)) {
        StackFrame f(c, 0xD0 - 0x70);
        c->gpr[3] = program; c->gpr[4] = (uint64_t)(int64_t)first; c->gpr[5] = (uint64_t)(int64_t)count; c->gpr[6] = values;
        callGame(c, 0x002FA488, 0x002FEFA4);
    } else {
        c->gpr[3] = program;
    }
    const Addr code = load32(program + 0x10);
    const int32_t end = (int32_t)((uint32_t)first + (uint32_t)count);
    if (!code || first >= end) return;
    const Addr table = load32(load32(program + 8) + 0x24);
    if (g_nanCheck) nanFloats(kGroup, fn, "fragment program constant", values, 4u * (uint32_t)(end - first));
    uint32_t w[4];
    for (int32_t k = first; ; values += 16) {
        for (int j = 0; j < 4; j++) w[j] = rotate16(load32(values + 4 * j));
        const Addr list = table + load32(table + (uint32_t)k * 4u + 0x18);
        const uint32_t n = load16(list);
        bool differ = false;
        for (uint32_t s = 0; s < n && !differ; s++) {
            const Addr at = code + ((load16(list + 2 + 2 * s) << 4) & 0xFF0u);
            differ = load32(at) != w[0] || load32(at + 4) != w[1] || load32(at + 8) != w[2] || load32(at + 12) != w[3];
        }
        if (differ)
            for (uint32_t s = 0; s < n; s++) storeWords(code + ((load16(list + 2 + 2 * s) << 4) & 0xFF0u), w, 4);
        if (++k == end) break;
    }
    c->gpr[3] = w[2];
}
/* (native/sys1, draw_dispatch.cpp) the same patch with the values in host words (count x 4, as load32 gives them): the
 * callers that compute their constants on the PC hand them over without a copy on the game's stack */
void fragmentConstantsHost(ppu_context* c, Addr program, int32_t first, int32_t count, const uint32_t* values, int group, const char* fn)
{
    if (!load8(program + 0x14)) {
        StackFrame f(c, 0xD0 - 0x70);
        c->gpr[3] = program; c->gpr[4] = (uint64_t)(int64_t)first; c->gpr[5] = (uint64_t)(int64_t)count; c->gpr[6] = 0;
        callGame(c, 0x002FA488, 0x002FEFA4);
    }
    c->gpr[3] = program;
    const Addr code = load32(program + 0x10);
    const int32_t end = (int32_t)((uint32_t)first + (uint32_t)count);
    if (!code || first >= end) return;
    const Addr table = load32(load32(program + 8) + 0x24);
    if (g_nanCheck) nanWords(group, fn, "fragment program constant", values, 4u * (uint32_t)(end - first));
    uint32_t w[4];
    for (int32_t k = first; ; values += 4) {
        for (int j = 0; j < 4; j++) w[j] = rotate16(values[j]);
        const Addr list = table + load32(table + (uint32_t)k * 4u + 0x18);
        const uint32_t n = load16(list);
        bool differ = false;
        for (uint32_t s = 0; s < n && !differ; s++) {
            const Addr at = code + ((load16(list + 2 + 2 * s) << 4) & 0xFF0u);
            differ = load32(at) != w[0] || load32(at + 4) != w[1] || load32(at + 8) != w[2] || load32(at + 12) != w[3];
        }
        if (differ)
            for (uint32_t s = 0; s < n; s++) storeWords(code + ((load16(list + 2 + 2 * s) << 4) & 0xFF0u), w, 4);
        if (++k == end) break;
    }
    c->gpr[3] = w[2];
}
void fragment_constants(ppu_context* c)
{
    const uint64_t lr = c->lr;
    patchFragmentConstants(c, argInt(c, 3), (int32_t)argInt(c, 4), (int32_t)argInt(c, 5), argInt(c, 6), "fragment_constants");
    c->lr = lr;
}

/* 0x5492D0: the stencil reference of both faces (0x032C, 0x034C) */
static void stencilRef(ppu_context* c, uint32_t v, uint32_t returnAddress)
{
    const uint32_t pairs[4] = {0x032Cu, v, 0x034Cu, v};        /* (main4) PS3_PC_SUBMIT_OPS: as an op, no setter call */
    if (opsRegs(gcmContext(), pairs, 2)) return;
    c->gpr[3] = gcmContext(); c->gpr[4] = v;
    callGame(c, 0x005492D0, returnAddress);
}

/* ================================================================================================================
 * 0x34E97C (the function map's "dispatch_material_shader_table"): a material's constants. (table, this frame's
 * values, the last values or 0, -> the fragment program, -, GCM context). The table (+0x80 count, +0x98 the block
 * index, +0x3C the words) names, for every constant, a kind and a place in the block of values (0x2C bytes a block,
 * +8). With last values, a constant that has not changed is skipped (compared as the PS3 compares: scalars by its
 * FPU, vectors by its vector unit). Kinds 0-5 are vertex program constants, written into the command buffer as
 * TRANSFORM_CONSTANT_LOAD (0x1EFC) packets; kinds 6-11 fragment program constants (0x2FEDB0). 4 and 5 (2x4 and
 * 3x3 matrices) and 10 and 11 go through a static scratch of rows whose unused columns keep what they hold. */
struct MaterialRecord {                           /* the check's: what the walk would do */
    enum { kWords = 4096, kPatches = 256, kStores = 512 };
    uint32_t words[kWords]; uint8_t approx[kWords]; uint32_t n;
    struct Patch { Addr program; int32_t slot; uint32_t count; uint32_t w[12]; uint8_t approx, fetch; } patch[kPatches];
    uint32_t patches;
    struct Store { Addr at; uint32_t w; } store[kStores];
    uint32_t stores;
    Addr cursor, end;
    bool over;
};

struct Srgb { float y[4], c[4], a[4], b[4], thr[4]; };
static void srgbConstants(Srgb& s)
{
    float* to[5] = {s.y, s.c, s.a, s.b, s.thr};
    for (int k = 0; k < 5; k++) {
        const Addr v = load32(kSrgbAt[k]) & ~15u;
        for (int i = 0; i < 4; i++) to[k][i] = loadFloat(v + 4 * i);
    }
}
/* the colour (x, y, z, z) of the value at `at`, made linear lane by lane */
static void linearColour(Addr at, const Srgb& s, uint32_t out[4])
{
    const uint32_t x[4] = {load32(at), load32(at + 4), load32(at + 8), load32(at + 8)};
    for (int i = 0; i < 4; i++) out[i] = linearOf(x[i], s.y[i], s.c[i], s.a[i], s.b[i], s.thr[i]);
}
PC_INLINE bool sameVector(Addr a, Addr b, int lanes)
{
    for (int i = 0; i < lanes; i++)
        if (!vmxEqual(load32(a + 4 * i), load32(b + 4 * i))) return false;
    return true;
}
static bool unchanged(int32_t type, Addr now, Addr last)
{
    switch (type) {
    case 0: case 6: return fpuEqual(load32(now), load32(last));
    case 1: case 7: return fpuEqual(load32(now), load32(last)) && fpuEqual(load32(now + 4), load32(last + 4));
    case 2: case 8: return sameVector(now, last, 3);
    case 3: case 4: case 9: case 10: return sameVector(now, last, 4);
    default: return false;                        /* 5, 11: always written */
    }
}

/* a TRANSFORM_CONSTANT_LOAD packet: header, slot, n words. No room: the context's callback (0x536634); when that
 * gives none either, the game leaves the constant out. */
static void vertexConstant(ppu_context* c, MaterialRecord* rec, Addr gcm, uint32_t header, int32_t slot, const uint32_t* data, uint32_t n,
                           uint8_t approx, uint32_t returnAddress)
{
    uint32_t w[16];
    w[0] = header; w[1] = (uint32_t)slot;
    memcpy(w + 2, data, 4 * n);
    const uint32_t bytes = 4 * (n + 2);
    if (rec) {
        if (rec->over || (uint32_t)(rec->cursor + bytes) > rec->end || rec->n + n + 2 > MaterialRecord::kWords) { rec->over = true; return; }
        for (uint32_t i = 0; i < n + 2; i++) { rec->words[rec->n + i] = w[i]; rec->approx[rec->n + i] = i >= 2 ? approx : 0; }
        rec->n += n + 2;
        rec->cursor += bytes;
        return;
    }
    if (opsConst(gcm, slot, data, n / 4)) {                     /* (main4) PS3_PC_SUBMIT_OPS: the rows as an op, no packet */
        nanWords(kGroup, "material_constants", approx ? "vertex program constant (linear colour)" : "vertex program constant", data, n);
        return;
    }
    Addr at = load32(gcm + 8);
    if ((uint32_t)(at + bytes) > load32(gcm + 4)) {
        c->gpr[3] = gcm; c->gpr[4] = n + 2;
        callGame(c, 0x00536634, returnAddress);
        if ((uint8_t)c->gpr[3]) return;
        at = load32(gcm + 8);
    }
    storeWords(at, w, n + 2);
    store32(gcm + 8, at + bytes);
    nanFloats(kGroup, "material_constants", approx ? "vertex program constant (linear colour)" : "vertex program constant", at + 8, n);
}
/* 0x34E734 / 0x34E7B4 / 0x34E774 (count 1 / 2 / 3): the program in *holder, if any, gets the constants */
static void fragmentConstant(ppu_context* c, MaterialRecord* rec, Addr holder, int32_t slot, uint32_t count, Addr values,
                             const uint32_t* w, uint8_t approx)
{
    const Addr program = load32(holder);
    if (!program) return;
    if (rec) {
        if (rec->patches == MaterialRecord::kPatches) { rec->over = true; return; }
        MaterialRecord::Patch& p = rec->patch[rec->patches++];
        p.program = program; p.slot = slot; p.count = count; p.approx = approx; p.fetch = !load8(program + 0x14);
        memcpy(p.w, w, 16 * count);
        return;
    }
    StackFrame f(c, 0x80 - 0x70);
    const uint32_t lr = count == 1 ? 0x0034E760 : count == 2 ? 0x0034E7E0 : 0x0034E7A0;
    const uint64_t keep = c->lr;
    c->lr = lr;                                   /* what 0x2FEDB0's caller frame saw */
    patchFragmentConstants(c, program, slot, (int32_t)count, values, "material_constants");
    c->lr = keep;
}
/* a scratch word: stored (or kept, for the check) */
PC_INLINE void scratchWord(MaterialRecord* rec, Addr at, uint32_t w)
{
    if (!rec) { store32(at, w); return; }
    if (rec->stores == MaterialRecord::kStores) { rec->over = true; return; }
    rec->store[rec->stores++] = MaterialRecord::Store{at, w};
}

static void materialWalk(ppu_context* c, MaterialRecord* rec)
{
    const Addr table = argInt(c, 3), holder = argInt(c, 6), gcm = argInt(c, 8);
    const bool compare = argInt(c, 5) != 0;
    const uint32_t block = load32(table + 0x98) * 0x2Cu + 8;
    const Addr now = argInt(c, 4) + block, last = argInt(c, 5) + block;
    const Addr sp = (Addr)c->gpr[1];
    Addr scratch = 0;
    Srgb srgb;
    bool haveSrgb = false;
    for (uint32_t i = 0; i < load32(table + 0x80); i++) {
        if (rec && rec->over) return;
        Param p;
        if (!decodeParam(load32(table + 0x3C + 4 * i), p)) continue;
        const Addr v = now + p.offset;
        if (compare && unchanged(p.type, v, last + p.offset)) continue;
        uint32_t w[12];
        const bool srgbHere = p.srgb && (p.type == 0 || p.type == 2 || p.type == 6 || p.type == 8);
        if (srgbHere) {
            if (!haveSrgb) { srgbConstants(srgb); haveSrgb = true; }
            linearColour(v, srgb, w);
            if (p.type == 0 || p.type == 6) w[1] = w[2] = w[3] = w[0];
        } else {
            for (int k = 0; k < 4; k++) w[k] = load32(v + 4 * k);
        }
        if (p.type >= 4 && !scratch) scratch = load32(kScratchAt);
        switch (p.type) {
        case 0: case 1: case 2: case 3:
            vertexConstant(c, rec, gcm, 0x00141EFCu, p.slot, w, 4, srgbHere,
                           !srgbHere ? (p.type == 3 ? 0x0034FAA4 : 0x0034FE00) : p.type == 0 ? 0x0034FEDC : 0x0034FEFC);
            break;
        case 4: {                                 /* rows (x, y, S8, SC) and (z, w, S18, S1C) */
            const uint32_t m[8] = {w[0], w[1], load32(scratch + 8), load32(scratch + 12), w[2], w[3], load32(scratch + 0x18), load32(scratch + 0x1C)};
            scratchWord(rec, scratch, w[0]); scratchWord(rec, scratch + 4, w[1]);
            scratchWord(rec, scratch + 0x10, w[2]); scratchWord(rec, scratch + 0x14, w[3]);
            vertexConstant(c, rec, gcm, 0x00241EFCu, p.slot, m, 8, 0, 0x0034FDE0);
            break;
        }
        case 5: case 11: {                        /* 3x3 into rows of four: at +0x20 (vertex) / +0x50 (fragment) */
            const Addr rows = scratch + (p.type == 5 ? 0x20 : 0x50);
            uint32_t m[12];
            for (uint32_t r = 0; r < 3; r++) {
                for (uint32_t k = 0; k < 3; k++) {
                    m[4 * r + k] = load32(v + 12 * r + 4 * k);
                    scratchWord(rec, rows + 16 * r + 4 * k, m[4 * r + k]);
                }
                m[4 * r + 3] = load32(rows + 16 * r + 12);
            }
            if (p.type == 5) vertexConstant(c, rec, gcm, 0x00341EFCu, p.slot, m, 12, 0, 0x0034FE80);
            else fragmentConstant(c, rec, holder, p.slot, 3, rows, m, 0);
            break;
        }
        case 6: case 8: {
            Addr at = v;
            if (srgbHere) {                       /* the linear colour goes in from the game's stack, as there */
                at = sp + (p.type == 6 ? 0x80 : 0xA0);
                if (!rec) storeWords(at, w, 4);
            }
            fragmentConstant(c, rec, holder, p.slot, 1, at, w, srgbHere);
            break;
        }
        case 7: case 9:
            fragmentConstant(c, rec, holder, p.slot, 1, v, w, 0);
            break;
        case 10: {                                /* rows (x, y, S88, S8C) and (z, w, S98, S9C) */
            const uint32_t m[8] = {w[0], w[1], load32(scratch + 0x88), load32(scratch + 0x8C), w[2], w[3], load32(scratch + 0x98), load32(scratch + 0x9C)};
            scratchWord(rec, scratch + 0x80, w[0]); scratchWord(rec, scratch + 0x84, w[1]);
            scratchWord(rec, scratch + 0x90, w[2]); scratchWord(rec, scratch + 0x94, w[3]);
            fragmentConstant(c, rec, holder, p.slot, 2, scratch + 0x80, m, 0);
            break;
        }
        }
    }
}
void material_constants(ppu_context* c)
{
    const uint64_t lr = c->lr;
    {
        StackFrame f(c, 0x350 - 0x70);
        materialWalk(c, 0);
    }
    c->lr = lr;
}

/* ================================================================================================================
 * 0x2FB8F0 (the function map's "dispatch_vertex_uploads") with 0x2FB7B8 (only called from here): (material
 * instance M, its values X). Without values: the render state's last-block word becomes 0, nothing else. Else the
 * shader's texture units (0x54B080 per unit: the unit, the descriptor in the values), the constants table 0x34E97C
 * against the last values, and X's block becomes the last one. Then every extra upload of the upload list goes to
 * M's method +0x24. */
static void textureUnitsAndConstants(ppu_context* c, Addr m, uint64_t values)
{
    StackFrame f(c, 0xB0 - 0x70);
    const Addr x = (Addr)values;
    if (!values) { store32(load32(kFrameStateAt) + 0x3C68, x); return; }
    Addr shader = load32(m + 0x38);
    if (load32(shader + 0x54))
        for (uint32_t i = 0; ; ) {
            const Addr unit = shader + 0x1C + 4 * i;
            c->gpr[3] = gcmContext();
            c->gpr[4] = (uint32_t)(int32_t)(int16_t)load16(unit);
            c->gpr[5] = load16(unit + 2) * 0x2Cu + load32(x + 0x20) + 8;
            callGame(c, 0x0054B080, 0x002FB848);
            i++;
            shader = load32(m + 0x38);
            if (!(load32(shader + 0x54) > i)) break;
        }
    const Addr state = load32(kFrameStateAt), sp = (Addr)c->gpr[1];
    store32(sp + 0x70, load32(load32(load32(kFragmentAt))));
    c->gpr[3] = shader + 0x1C; c->gpr[4] = load32(x + 0x20); c->gpr[5] = load32(state + 0x3C68);
    c->gpr[6] = sp + 0x70; c->gpr[7] = 0; c->gpr[8] = load32(kTableContextAt);
    c->lr = 0x002FB894;
    material_constants(c);
    store32(state + 0x3C68, load32(x + 0x20));
}
void texture_units_and_constants(ppu_context* c)
{
    const uint64_t lr = c->lr;
    const Addr m = argInt(c, 3);
    StackFrame f(c, 0xA0 - 0x70);
    textureUnitsAndConstants(c, m, c->gpr[4]);
    for (Addr list = load32(load32(kUploadListAt)) + 0x10; list; list = load32(list + 0x50)) {
        for (int32_t i = 0; i < (int32_t)load32(list + 4); i++) {
            c->gpr[3] = m; c->gpr[4] = load32(list) + 8u * (uint32_t)i;
            call(c, method(m, 0x24), 0x002FB97C);
        }
    }
    c->lr = lr;
}

/* ================================================================================================================
 * 0xDE9A4 get_noise_texture: the noise texture's descriptor (+0x10 of its object). The first call builds the
 * texture (8 x 1024 values from pow / exp curves): left to the game. */
bool noise_texture(ppu_context* c)
{
    const Addr t = load32(load32(kNoiseTextureAt));
    if (!t) return false;
    returnAddr(c, t + 0x10);
    return true;
}
static Addr noiseTexture(ppu_context* c, uint32_t returnAddress)
{
    if (noise_texture(c)) return (Addr)c->gpr[3];
    callGame(c, 0x000DE9A4, returnAddress);
    return (Addr)c->gpr[3];
}

/* ================================================================================================================
 * 0x300ED8 gcm_set_bone_matrix_constant: (draw D, the view's matrices V). When D has a matrix slot (+0x3E), the
 * view's projection (V+0x180 for draws in the second space, byte [D+0x38]+0x178; else V+0x130), with D's depth
 * offset (+0x20 z, when the vector is not all 0) added into its z column as z + offset * w, goes to the slot as four
 * rows (0x54AC30). */
static void boneMatrixConstants(ppu_context* c, Addr d, Addr v)
{
    const int32_t slot = (int16_t)load16(d + 0x3E);
    if (slot < 0) return;
    StackFrame f(c, 0xC0 - 0x70);
    const Addr sp = (Addr)c->gpr[1];
    const Addr m = v + (load8(load32(d + 0x38) + 0x178) ? 0x180 : 0x130);
    Vec r[4] = {loadVec(m), loadVec(m + 16), loadVec(m + 32), loadVec(m + 48)};
    const Vec offset = loadVec(d + 0x20);
    alignas(16) uint32_t o[4];
    _mm_store_ps((float*)o, offset);
    if (!(vmxEqual(o[0], 0) && vmxEqual(o[1], 0) && vmxEqual(o[2], 0) && vmxEqual(o[3], 0))) {                                 /* each row times {x, y, z, (0, 0, offset.z, 1)}, as the PS3 did it */
        const Vec k0 = _mm_setr_ps(1, 0, 0, 0), k1 = _mm_setr_ps(0, 1, 0, 0), k2 = _mm_setr_ps(0, 0, 1, 0);
        const Vec k3 = _mm_blend_ps(_mm_setr_ps(0, 0, 0, 1), offset, 4);
        for (int i = 0; i < 4; i++)
            r[i] = ps3Madd(k3, lane<3>(r[i]), ps3Madd(k2, lane<2>(r[i]), ps3Madd(k1, lane<1>(r[i]), ps3Madd(k0, lane<0>(r[i]), zero()))));
    }
    for (int i = 0; i < 4; i++) storeVec(sp + 0x70 + 16 * i, r[i]);
    nanVecs(kGroup, "bone_matrix_constants", "projection matrix row", sp + 0x70, 4);
    {                                                           /* (main4) PS3_PC_SUBMIT_OPS: the four rows as an op, no setter call */
        uint32_t w[16];
        for (int i = 0; i < 16; i++) w[i] = load32(sp + 0x70 + 4 * i);
        if (opsConst(gcmContext(), slot, w, 4)) return;
    }
    c->gpr[3] = gcmContext(); c->gpr[4] = (uint32_t)slot; c->gpr[5] = sp + 0x70;
    callGame(c, 0x0054AC30, 0x00300F88);
}
void bone_matrix_constants(ppu_context* c)
{
    const uint64_t lr = c->lr;
    boneMatrixConstants(c, argInt(c, 3), argInt(c, 4));
    c->lr = lr;
}

/* ================================================================================================================
 * 0x301094 render_draw_mesh: (draw D). The noise texture into D's stream slot (+0x56, 0x2FAA74), D's vertex formats
 * (0x2FA220, when +0x3C), the mesh's state around the draw (flags [D+8]+0xC: 1 = register 0x183C 0 / 1, 2 =
 * register 0x1FEC 1 / 0; byte +0x16: the stencil reference 0x5492D0 = byte +0x15 / 0), the projection (0x300ED8),
 * the eye position (slot +0x40; minus the shift for the second space), then D's own draw method (+0x1C). */
void render_draw_mesh(ppu_context* c)
{
    const uint64_t lr = c->lr;
    const Addr d = argInt(c, 3);
    StackFrame f(c, 0xB0 - 0x70);
    const Addr sp = (Addr)c->gpr[1];
    const int32_t stream = (int16_t)load16(d + 0x56);
    const Addr noise = noiseTexture(c, 0x003010D4);
    if (stream >= 0) { c->gpr[3] = (uint32_t)stream; c->gpr[4] = noise; callGame(c, 0x002FAA74, 0x003010F0); }
    if (load8(d + 0x3C)) { c->gpr[3] = d; callGame(c, 0x002FA220, 0x003012A8); }
    const uint32_t flags = load32(load32(d + 8) + 0xC);
    if (flags & 1) setRegister(c, 0x183C, 0, 0x00301298);
    if (flags & 2) setRegister(c, 0x1FEC, 1, 0x0030127C);
    if (load8(d + 0x16)) stencilRef(c, load8(d + 0x15), 0x00301260);
    const Addr matrices = load32(kMatricesAt), view = load32(matrices);
    store32(load32(kFrameStateAt) + 0x3C68, 0);
    c->gpr[3] = d; c->gpr[4] = view;
    {
        const uint64_t keep = c->lr;
        c->lr = 0x00301144;
        boneMatrixConstants(c, d, view);
        c->lr = keep;
    }
    const int32_t eyeSlot = (int16_t)load16(d + 0x40);
    if (eyeSlot >= 0) {
        const Addr v = load32(matrices);
        Vec eye = loadVec(v + 0xA0);
        if (load8(load32(d + 0x38) + 0x178)) eye = ps3Sub(eye, loadVec(v + 0x170));
        storeVec(sp + 0x70, eye);
        nanVec(kGroup, "render_draw_mesh", "eye position constant", eye);
        setConstantRow(c, (uint32_t)eyeSlot, sp + 0x70, 0x00301198);
    }
    c->gpr[3] = d;
    call(c, method(d, 0x1C), 0x003011BC);
    if (load8(d + 0x16)) stencilRef(c, 0, 0x00301244);
    if (flags & 1) setRegister(c, 0x183C, 1, 0x0030122C);
    if (flags & 2) setRegister(c, 0x1FEC, 0, 0x003011E8);
    c->lr = lr;
}

/* ================================================================================================================
 * 0x2FDAC4 gcm_bind_material_state: (bind object B, pass or -1). The shader ([B+8]): its vertex program (+0x20) as
 * the program upload 0x54A770 (0x53668C inlined: load, size, microcode) and its bind words 0x54A650; a material
 * range in the reset window is reset (0x4735FC); the fragment program descriptor (+0x24) gets the pass's texcoord
 * index (pass + B+0x34, 48 and above: 48) in its top byte and is bound (0x54AF30); B is clean (+0x14 = 0). Optional:
 * the viewport as a constant (+0x44), the viewport's two corners (+0x46, +0x48), the frame time (+0x54). */
/* the FPU's single-precision ops with the PS3's NaN (first NaN operand in the order frA, frB, frC, quieted) */
PC_INLINE float fpuAdd(float a, float b) { return ps3NanPick(a + b, a, b, a); }
PC_INLINE float fpuSub(float a, float b) { return ps3NanPick(a - b, a, b, a); }
PC_INLINE float fpuMul(float a, float c) { return ps3NanPick(a * c, a, c, a); }
PC_INLINE float fpuMadd(float a, float c, float b) { return ps3NanPick((float)((double)a * c + b), a, b, c); }   /* fmadds a*c + b */
void material_bind(ppu_context* c)
{
    const uint64_t lr = c->lr;
    const Addr b = argInt(c, 3);
    int32_t pass = (int32_t)argInt(c, 4);
    StackFrame f(c, 0x120 - 0x70);
    const Addr sp = (Addr)c->gpr[1];
    const Addr gcm = gcmContext();
    const Addr program = load32(load32(b + 8) + 0x20);
    {
        StackFrame w(c, 0x80 - 0x70);             /* 0x53668C */
        c->gpr[3] = gcm; c->gpr[4] = load16(program + 2); c->gpr[5] = load16(program); c->gpr[6] = program + load16(program + 0x12);
        callGame(c, 0x0054A770, 0x005366B4);
    }
    c->gpr[3] = gcm; c->gpr[4] = program;
    callGame(c, 0x0054A650, 0x002FDB30);
    const uint32_t range = load32(b + 0x10), window = load32(load32(kBindLimitAt) + 0x2030);
    if (range >= window && (uint32_t)(window + 0x480000u) > range) {
        c->gpr[3] = b + 0x10;
        callGame(c, 0x004735FC, 0x002FDDA0);
        store8(b + 0x14, 0);
    }
    const Addr shader = load32(b + 8);
    if (pass == -1) pass = (int32_t)load32(shader + 0x10);
    const int32_t index = (int32_t)((uint32_t)pass + load32(b + 0x34));
    const uint32_t top = index <= 47 ? (uint32_t)index << 24 : 0x30000000u;
    const Addr fragment = load32(shader + 0x24);
    store32(fragment + 8, (load32(fragment + 8) & 0x00FFFFFFu) | top);
    c->gpr[3] = gcmContext(); c->gpr[4] = load32(shader + 0x24);
    callGame(c, 0x0054AF30, 0x002FDBAC);
    const int32_t screenSlot = (int16_t)load16(b + 0x44);
    store8(b + 0x14, 0);
    const float half = loadFloat(0x009AA7EC), minusHalf = loadFloat(0x009AA7F4), one = loadFloat(0x009AA7FC);
    if (screenSlot >= 0) {                        /* the viewport's (a, b, c, d) as ((c-a)/2, -(d-b)/2, (c+a)/2, 1-(d+b)/2) */
        c->gpr[3] = sp + 0x90;
        callGame(c, 0x0021FD14, 0x002FDBD0);
        const float a0 = loadFloat(sp + 0x90), a1 = loadFloat(sp + 0x94), a2 = loadFloat(sp + 0x98), a3 = loadFloat(sp + 0x9C);
        const float row[4] = {fpuMul(fpuSub(a2, a0), half), fpuMul(fpuSub(a3, a1), minusHalf), fpuMul(fpuAdd(a2, a0), half), fpuMadd(fpuAdd(a3, a1), minusHalf, one)};
        uint32_t w[4];
        memcpy(w, row, 16);
        storeWords(sp + 0xA0, w, 4);
        nanFloats(kGroup, "material_bind", "viewport constant", sp + 0xA0, 4);
        setConstantRow(c, (uint32_t)(int32_t)(int16_t)load16(b + 0x44), sp + 0xA0, 0x002FDC4C);
    }
    if ((int16_t)load16(b + 0x46) >= 0) {
        c->gpr[3] = sp + 0x90;
        callGame(c, 0x0021FD14, 0x002FDC6C);
        const float a0 = loadFloat(sp + 0x90), a1 = loadFloat(sp + 0x94), a2 = loadFloat(sp + 0x98), a3 = loadFloat(sp + 0x9C);
        const float first[4] = {fpuMul(fpuSub(a2, a0), half), fpuMul(fpuSub(a3, a1), minusHalf), half, half};
        const float second[4] = {fpuMul(fpuAdd(a2, a0), half), fpuMadd(fpuAdd(a3, a1), minusHalf, one), half, half};
        if (g_nanCheck) {
            for (int i = 0; i < 4; i++) { nanValue(kGroup, "material_bind", "viewport corner constant 1", first[i]); nanValue(kGroup, "material_bind", "viewport corner constant 2", second[i]); }
        }
        uint32_t w[4];
        memcpy(w, first, 16);
        storeWords(sp + 0xC0, w, 4);
        setConstantRow(c, (uint32_t)(int32_t)(int16_t)load16(b + 0x46), sp + 0xC0, 0x002FDD00);
        const uint32_t slot2 = (uint32_t)(int32_t)(int16_t)load16(b + 0x48);
        memcpy(w, second, 16);
        storeWords(sp + 0xC0, w, 4);
        setConstantRow(c, slot2, sp + 0xC0, 0x002FDD20);
    }
    const int32_t timeSlot = (int16_t)load16(b + 0x54);
    if (timeSlot >= 0) {                          /* (frame time, 0, 0, 1) */
        callGame(c, 0x000CD200, 0x002FDD38);
        c->fpr[2] = c->fpr[3] = loadFloat(0x009AA804);
        c->fpr[4] = one;
        c->gpr[3] = gcmContext(); c->gpr[4] = (uint32_t)timeSlot;
        callGame(c, 0x0054A980, 0x002FDD54);
    }
    c->lr = lr;
}

/* ================================================================================================================
 * 0x2FDE18 reset_and_vcall: (object O, argument). The material bind (O, -1), then O's methods +0x18 (O, argument)
 * and +0x14 (O): the draw and its finish. */
void bind_and_draw(ppu_context* c)
{
    const uint64_t lr = c->lr;
    const Addr o = argInt(c, 3);
    const uint32_t a = argInt(c, 4);
    StackFrame f(c, 0x90 - 0x70);
    c->gpr[3] = o; c->gpr[4] = ~0ull;
    callGame(c, 0x002FDAC4, 0x002FDE3C);
    c->gpr[3] = o; c->gpr[4] = a;
    call(c, method(o, 0x18), 0x002FDE60);
    c->gpr[3] = o;
    call(c, method(o, 0x14), 0x002FDE84);
    c->lr = lr;
}

/* ================================================================================================================
 * 0xCE464 dispatch_list_callbacks_grouped: (draw list L: +0 its argument, +4 the items, +8 their count). Old
 * entries go (0xCE1CC), the items are sorted (qsort 0x629138 with the game's compare), and drawn in order. An item
 * is {object, key}; an object names its render group (+0x5C, 0..39) and sub-group (+0x60, -1 = none). Moving to
 * another group closes the last one (its +8 callback), opens every group up to the new one (+0) and starts it
 * (+4); a sub-group's +4 callback runs when the group or the key changed. Then the object's method +0xC (object,
 * L's argument). At the end the last group is closed and the remaining groups up to 39 opened. The list state
 * words (+0x30 list, +0x34 item) are set while it runs and 0 after. The callbacks take no arguments. */
void draw_lists_grouped(ppu_context* c)
{
    const uint64_t lr = c->lr;
    const Addr list = argInt(c, 3), state = load32(kListStateAt);
    StackFrame f(c, 0xE0 - 0x70);
    store32(state + 0x30, load32(list));
    c->gpr[3] = list;
    callGame(c, 0x000CE1CC, 0x000CE4D0);
    c->gpr[3] = load32(list + 4); c->gpr[4] = load32(list + 8); c->gpr[5] = 4; c->gpr[6] = load32(kListCompareAt);
    callGame(c, 0x00629138, 0x000CE4E8);
    int32_t last = -1;
    if ((int32_t)load32(list + 8) > 0) {
        const Addr subGroups = load32(kSubGroupsAt);
        int32_t group = -1, lastSub = -1;
        uint32_t lastKey = 0;
        for (int32_t i = 0; ; ) {
            const Addr item = load32(load32(list + 4) + 4u * (uint32_t)i);
            store32(state + 0x34, item);
            const Addr object = load32(item);
            const uint32_t key = load32(item + 4);
            const int32_t g = (int32_t)load32(object + 0x5C), sub = (int32_t)load32(object + 0x60);
            const bool sameGroup = g == group;
            if (!sameGroup || key != lastKey || sub != lastSub) {
                if (!sameGroup) {
                    const Addr groups = load32(kGroupsAt);
                    if (group != -1)
                        if (const Addr fn = load32(groups + 12u * (uint32_t)group + 8)) callDescriptor(c, fn, 0x000CE588);
                    for (int32_t j = group + 1; j <= g; j++)
                        if (const Addr fn = load32(groups + 12u * (uint32_t)j)) callDescriptor(c, fn, 0x000CE5D8);
                    if (const Addr fn = load32(groups + 12u * (uint32_t)g + 4)) callDescriptor(c, fn, 0x000CE628);
                }
                if (sub != -1 && (key != lastKey || !sameGroup))
                    if (const Addr fn = load32(subGroups + 12u * (uint32_t)sub + 4)) callDescriptor(c, fn, 0x000CE674);
            }
            c->gpr[3] = object; c->gpr[4] = load32(list);
            i++;
            lastKey = key; group = g;
            call(c, method(object, 0xC), 0x000CE6A8);
            lastSub = sub;
            if (!((int32_t)load32(list + 8) > i)) break;
        }
        if (group != -1)
            if (const Addr fn = load32(load32(kGroupsAt) + 12u * (uint32_t)group + 8)) callDescriptor(c, fn, 0x000CE700);
        last = group;
    }
    const Addr groups = load32(kGroupsAt);
    for (int32_t j = last + 1; j <= 0x27; j++)
        if (const Addr fn = load32(groups + 12u * (uint32_t)j)) callDescriptor(c, fn, 0x000CE75C);
    store32(state + 0x30, 0);
    store32(state + 0x34, 0);
    c->lr = lr;
}

/* 0xCE35C dispatch_list_callbacks: the same list without groups (vehicles, ...): purge, sort, each object's method
 * +0xC (object, L's argument); the list state words are put back as they were. */
void draw_list(ppu_context* c)
{
    const uint64_t lr = c->lr;
    const Addr list = argInt(c, 3), state = load32(kListStateAt);
    StackFrame f(c, 0xB0 - 0x70);
    const uint32_t wasList = load32(state + 0x30);
    store32(state + 0x30, load32(list));
    const uint32_t wasItem = load32(state + 0x34);
    c->gpr[3] = list;
    callGame(c, 0x000CE1CC, 0x000CE3AC);
    c->gpr[3] = load32(list + 4); c->gpr[4] = load32(list + 8); c->gpr[5] = 4; c->gpr[6] = load32(kListCompareAt);
    callGame(c, 0x00629138, 0x000CE3C4);
    if ((int32_t)load32(list + 8) > 0)
        for (int32_t i = 0; ; ) {
            const Addr item = load32(load32(list + 4) + 4u * (uint32_t)i);
            c->gpr[4] = load32(list);
            i++;
            store32(state + 0x34, item);
            const Addr object = load32(item);
            c->gpr[3] = object;
            call(c, method(object, 0xC), 0x000CE420);
            if (!((int32_t)load32(list + 8) > i)) break;
        }
    store32(state + 0x34, wasItem);
    store32(state + 0x30, wasList);
    c->lr = lr;
}

/* ================================================================================================================
 * The checks (PS3_PC_MAIN1_CHECK) */
ModelDrawsCheck g_modelDrawsCheck;
static int s_checkBusy;

static double floatDifference(uint32_t a, uint32_t b)
{
    if (a == b) return 0;
    const float x = floatOf(a), y = floatOf(b);
    if (x != x || y != y) return (x != x) == (y != y) ? 0 : 1;
    const double ax = fabs((double)x), d = fabs((double)x - (double)y);
    return d / (ax > 1e-3 ? ax : 1e-3);
}

void material_constants_check(ppu_context* c, ppu_hook_body body)
{
    ModelDrawsCheck& k = g_modelDrawsCheck;
    if (__atomic_exchange_n(&s_checkBusy, 1, __ATOMIC_ACQUIRE)) { runBody(c, body); return; }
    static MaterialRecord rec;
    const ppu_context entry = *c;
    const Addr gcm = argInt(c, 8);
    rec.n = rec.patches = rec.stores = 0; rec.over = false;
    rec.cursor = load32(gcm + 8); rec.end = load32(gcm + 4);
    const Addr start = rec.cursor;
    {
        StackFrame f(c, 0x350 - 0x70);
        materialWalk(c, &rec);
    }
    *c = entry;
    runBody(c, body);
    k.tables++;
    __atomic_store_n(&s_checkBusy, 0, __ATOMIC_RELEASE);
    if (rec.over) { k.tableSkipped++; return; }
    k.tableWords += rec.n;
    const uint32_t moved = load32(gcm + 8) - start;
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
    /* the fragment constants: the patched words now hold the values (the last patch of a place counts) */
    for (uint32_t pi = rec.patches; pi-- > 0; ) {
        const MaterialRecord::Patch& p = rec.patch[pi];
        const Addr code = load32(p.program + 0x10);
        bool later = false;                       /* a later patch of the same program may have overwritten these places */
        for (uint32_t q = pi + 1; q < rec.patches && !later; q++) later = rec.patch[q].program == p.program;
        if (p.fetch || !code || later) continue;
        const Addr table = load32(load32(p.program + 8) + 0x24);
        for (uint32_t j = 0; j < p.count; j++) {
            const Addr list = table + load32(table + (uint32_t)(p.slot + (int32_t)j) * 4u + 0x18);
            for (uint32_t s = 0, n = load16(list); s < n; s++) {
                const Addr where = code + ((load16(list + 2 + 2 * s) << 4) & 0xFF0u);
                for (uint32_t e = 0; e < 4; e++) {
                    const uint32_t g = rotate16(load32(where + 4 * e)), mine = p.w[4 * j + e];
                    const double d = p.approx ? floatDifference(g, mine) : g == mine ? 0 : 1;
                    if (d > worst) worst = d;
                    if (d > 1e-5) bad++;
                }
            }
        }
    }
    if (worst > k.worst) k.worst = worst;
    if (!bad) return;
    k.tableWrong++;
    if (k.tableShown++ < 8)
        fprintf(stderr, "[main1-check] material_constants(%08X, %08X, %08X) from %08X: %u differences; game wrote %u words, pc %u (first word difference at %u: game %08X pc %08X)\n",
                argInt(&entry, 3), argInt(&entry, 4), argInt(&entry, 5), (uint32_t)entry.lr, bad, moved / 4, rec.n, at,
                at < rec.n ? load32(start + 4 * at) : 0, at < rec.n ? rec.words[at] : 0);
}

void fragment_constants_check(ppu_context* c, ppu_hook_body body)
{
    ModelDrawsCheck& k = g_modelDrawsCheck;
    enum { kRoom = 512 };
    static Addr where[kRoom];
    static uint32_t before[kRoom][4], game[kRoom][4];
    const Addr program = argInt(c, 3), code = load32(program + 0x10);
    const int32_t first = (int32_t)argInt(c, 4), count = (int32_t)argInt(c, 5);
    if (__atomic_exchange_n(&s_checkBusy, 1, __ATOMIC_ACQUIRE)) { runBody(c, body); return; }
    k.patches++;
    uint32_t n = 0;
    bool fits = load8(program + 0x14) && code && count >= 0 && count <= 64;
    if (fits) {
        const Addr table = load32(load32(program + 8) + 0x24);
        for (int32_t j = first; fits && j < first + count; j++) {
            const Addr list = table + load32(table + (uint32_t)j * 4u + 0x18);
            for (uint32_t s = 0, m = load16(list); s < m; s++) {
                if (n == kRoom) { fits = false; break; }
                where[n++] = code + ((load16(list + 2 + 2 * s) << 4) & 0xFF0u);
            }
        }
    }
    if (!fits) { k.patchSkipped++; runBody(c, body); __atomic_store_n(&s_checkBusy, 0, __ATOMIC_RELEASE); return; }
    for (uint32_t i = 0; i < n; i++) for (int e = 0; e < 4; e++) before[i][e] = load32(where[i] + 4 * e);
    const ppu_context entry = *c;
    runBody(c, body);
    const uint32_t gameR3 = (uint32_t)c->gpr[3];
    for (uint32_t i = 0; i < n; i++) for (int e = 0; e < 4; e++) game[i][e] = load32(where[i] + 4 * e);
    for (uint32_t i = n; i-- > 0; ) storeWords(where[i], before[i], 4);
    *c = entry;
    fragment_constants(c);
    __atomic_store_n(&s_checkBusy, 0, __ATOMIC_RELEASE);
    uint32_t bad = (uint32_t)c->gpr[3] != gameR3;
    for (uint32_t i = 0; i < n; i++) for (int e = 0; e < 4; e++) bad += load32(where[i] + 4 * e) != game[i][e];
    if (!bad) return;
    k.patchWrong++;
    if (k.patchShown++ < 8)
        fprintf(stderr, "[main1-check] fragment_constants(%08X, %d, %d, %08X) from %08X: %u differences in %u places (r3 game %08X pc %08X)\n",
                program, first, count, argInt(&entry, 6), (uint32_t)entry.lr, bad, n, gameR3, (uint32_t)c->gpr[3]);
}

void model_draws_check_report()
{
    const ModelDrawsCheck& k = g_modelDrawsCheck;
    if (k.tables)
        fprintf(stderr, "[main1-check] material_constants: %llu tables, %llu words, %llu not the same, %llu without room (not compared), worst sRGB difference %.2e\n",
                (unsigned long long)k.tables, (unsigned long long)k.tableWords, (unsigned long long)k.tableWrong, (unsigned long long)k.tableSkipped, k.worst);
    if (k.patches)
        fprintf(stderr, "[main1-check] fragment_constants: %llu calls, %llu not the same, %llu not compared (program not fetched / too big)\n",
                (unsigned long long)k.patches, (unsigned long long)k.patchWrong, (unsigned long long)k.patchSkipped);
}
#endif   /* MODEL_DRAWS_PURE_ONLY */

}   /* namespace game */
