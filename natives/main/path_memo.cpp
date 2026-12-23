/* 0x266E5C (row 84 PS3_PC_PATHMEMO): the smoothed path a character walks along.
 *
 * r3 the path (+0 its count of records, +4 its length, +0x10 the records, 80 bytes each), r4 the count of points, r5 the
 * points (16 bytes each), v2 the turning radius, v3 / v4 the two speeds, v5 the end's. Two dozen square roots and arc
 * tangents a corner. It is called by 0x1DAE50 when the character's "settings changed" byte (+0x781) is up, and the
 * behaviours 0x48537C and 0x3A21A8 put that byte up every frame whether or not anything changed: so the PS3 builds the
 * same path anew every frame for every walking character.
 * Here: the points and speeds a path was last made from are kept beside a copy of the path; when they come again, word
 * for word, the copy is written back. Anything else is built by the game. */
#include <stdio.h>
#include <stdlib.h>

#include "characters_s4a.h"
#include "nan_check.h"
#include "trail.h"

namespace game {
namespace {

enum : uint32_t { kBuild = 0x00266E5C, kReturn = 0x001DAF60, kMostPoints = 12, kRecord = 80, kSlots = 512 };
struct Input { uint32_t count, points[4 * kMostPoints]; uint8_t v[64]; };
struct Kept { Addr path; Input in; uint32_t records, length, words[kMostPoints * kRecord / 4]; };
Kept* s_kept;
struct Counts { uint64_t calls, same, built, notKept; } s_n;
struct Checked { uint64_t compared, differ; } s_ck;
int s_gameOnly;                                                  /* > 0: the hook steps aside (main thread only) */

/* false: not a path to keep */
bool inputOf(const ppu_context* c, Input* in)
{
    in->count = argInt(c, 4);
    if (in->count < 2 || in->count > kMostPoints) return false;
    memset(in->points, 0, sizeof in->points);
    memcpy(in->points, vm_base + (argInt(c, 5) & ~15u), 16 * in->count);
    memcpy(in->v, &c->vr[2], sizeof in->v);
    return true;
}
Kept* slotOf(Addr path)
{
    if (!s_kept && !(s_kept = (Kept*)calloc(kSlots, sizeof(Kept)))) return 0;
    return &s_kept[(path >> 4) * 2654435761u >> 23];
}
PC_INLINE bool holds(const Kept* k, Addr path, const Input& in) { return k->path == path && !memcmp(&k->in, &in, sizeof in); }
void keep(Kept* k, Addr path, const Input& in)
{
    const uint32_t records = load32(path);
    k->path = 0;
    if (records < 2 || records > kMostPoints) { s_n.notKept++; return; }
    k->in = in; k->records = records; k->length = load32(path + 4);
    for (uint32_t w = 0; w < records * kRecord / 4; w++) k->words[w] = load32(path + 16 + 4 * w);
    k->path = path;
}

}   /* namespace */

bool path_build(ppu_context* c)
{
    if (s_gameOnly || !mainThread(c)) return false;
    s_n.calls++;
    const Addr path = argInt(c, 3);
    Input in;
    Kept* k = inputOf(c, &in) ? slotOf(path) : 0;
    if (!k) { s_n.notKept++; return false; }
    if (holds(k, path, in)) {
        s_n.same++;
        const uint32_t head[2] = {k->records, k->length};
        storeWords(path, head, 2);
        storeWords(path + 16, k->words, k->records * kRecord / 4);
        nanFloats(kS4aPathGroup, "path_build", "path records", path + 16, k->records * kRecord / 4);
        return true;
    }
    s_n.built++;
    s_gameOnly++;
    call(c, Method{kBuild, (uint32_t)c->gpr[2]}, kReturn);
    s_gameOnly--;
    keep(k, path, in);
    return true;
}

/* the check: the game builds every path; when the copy would have been used, it has to be the same word for word */
void path_build_check(ppu_context* c, ppu_hook_body body)
{
    if (!mainThread(c)) { runBody(c, body); return; }
    const Addr path = argInt(c, 3);
    Input in;
    Kept* k = inputOf(c, &in) ? slotOf(path) : 0;
    const bool hit = k && holds(k, path, in);
    s_n.calls++;
    runBody(c, body);
    if (hit) {
        s_n.same++; s_ck.compared++;
        int at = -1;
        if (load32(path) != k->records || load32(path + 4) != k->length) at = 0;
        for (uint32_t w = 0; w < k->records * kRecord / 4 && at < 0; w++) if (load32(path + 16 + 4 * w) != k->words[w]) at = 16 + 4 * (int)w;
        if (at >= 0 && s_ck.differ++ < 12)
            fprintf(stderr, "[s4a-check] path %08X (%u points, %u records): +%X game %08X, kept %08X\n", path, in.count, k->records, at, load32(path + (Addr)at),
                    at < 16 ? k->records : k->words[(at - 16) / 4]);
    } else if (k) { s_n.built++; keep(k, path, in); }
    else s_n.notKept++;
}

void s4a_path_report()
{
    typedef unsigned long long U;
    if (s_n.calls)
        fprintf(stderr, "[s4a] paths: %llu asked for, %llu the same as before (not built again), %llu built, %llu not kept\n", (U)s_n.calls, (U)s_n.same, (U)s_n.built, (U)s_n.notKept);
    if (s_ck.compared) fprintf(stderr, "[s4a-check] paths: %llu kept ones compared with the game's, %llu not the same\n", (U)s_ck.compared, (U)s_ck.differ);
}

}   /* namespace game */
