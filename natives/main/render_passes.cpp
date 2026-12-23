/* The render passes' draw lists: which job builds which part of them.
 *
 * A view draws a pass as a row of materials. For every material one to eight jobs walk the objects the culling
 * left and write their draws; how many depends on how much the material drew in the last frame. This file makes
 * those jobs: one part record, one job description and one place in the queue per job, and tells the view's
 * registry which parts belong to which material.
 *
 * Everything a material needs lies behind three pointers, cold in the cache for most of a frame's ~400 materials.
 * So the walk goes over all of them in stages and asks for the next stage's data ahead. */
#include "scene_nodes.h"

namespace game {

/* ---- the job queue of a view (the game's job manager) ---- */
struct JobQueue {
    Addr at;
    Addr ringBase() const { return load32(at + 0xE4); }         /* the job descriptions: a ring of ringSize bytes */
    uint32_t ringSize() const { return load32(at + 0xE8); }
    uint32_t head() const { return load32(at + 0xEC); }         /* counts on for ever; the place is (head - origin) % size */
    uint32_t limit() const { return load32(at + 0xF0); }        /* the head may go up to here: the jobs behind it are done */
    uint32_t origin() const { return load32(at + 0xF4); }
    uint32_t lastFence() const { return load32(at + 0xF8); }
    uint32_t side() const { return load32(at + 0x100); }        /* which of its two entry arrays fills now */
    Addr entries() const { return at + 0xA4 + side() * 28u; }   /* {first, room, count} of 8-byte entries */
    Addr fences() const { return at + 0x108; }                  /* an Array of {token, the head it frees} */
    uint32_t token() const { return (uint32_t)load8(at + 0xFF) << 24 | (uint32_t)load8(at + 0x104) << 16; }
};
/* a growing array of the game: first, count, -, room */
struct Array {
    Addr at;
    Addr first() const { return load32(at); }
    int32_t count() const { return (int32_t)load32(at + 4); }
    int32_t room() const { return (int32_t)load32(at + 12); }
};

static const Addr kPassMaterials = 0x00A8F120;                  /* per pass: the materials (+0), their order (+0x7E0), how many (+0x7E4) */
static const Addr kDrawCounters = 0x00A93E00;                   /* +0x80 an Array of counters, one per job; +0x6A0 its state */
static const Addr kEffectLevel = 0x00A6E1F0 + 0x6D0, kEffectLevels = 0x009D7224;
static const Addr kJobCode = 0x009E5EF8, kLightRecords = 0x00A74920;
enum { kPassBytes = 0xBD0, kPartBytes = 64, kJobBytes = 0xD0, kJobAlign = 0x80, kMaxMaterials = 248 };
enum { kPrepareDraw = 0x18, kGetMaterialType = 0x28 };          /* methods of a material */

struct Material {
    Addr object, mesh, shader;
    uint32_t index;
    int32_t parts, items;                                       /* items: what the culling left for it (-1: its job must look) */
    bool ownPixelCode;                                          /* its pixel program is written anew with the frame's constants */
};
static __thread Material t_materials[kMaxMaterials];

bool g_holdKicks;                                               /* the check lets only one of its two passes start jobs */
/* With g_holdKicks the entry count stays here, not in the queue: the job runner claims new entries up to the queue's
 * count on any flush or finished job (wws_runner.c), with or without the pass's own flush, so a count written there
 * would let it take the held pass's barrier and jobs, which the check then takes back (2026-12-22: the whole-table
 * check run's third stop, a light pass's manager parked on a barrier whose culls never counted down). Nor does the
 * held pass swap arrays or wait for the ring (both start jobs): it leaves the call to the game then. */
uint32_t g_heldCount;

/* how many draws each material had last frame, from the parts' results */
static int32_t lastDraws(Array parts, int32_t* perMaterial)
{
    int32_t total = 0;
    const Addr first = parts.first();
    for (int32_t i = 0, n = parts.count(); i < n; i++) {
        const Addr part = first + (uint32_t)i * kPartBytes;
        prefetch(part + 8 * kPartBytes);
        const uint32_t material = load32(part + 0x34);
        const int32_t draws = (int32_t)load32(part + 0x18);
        if (material < kMaxMaterials) perMaterial[material] += draws;
        total += draws;
    }
    return total;
}

/* the registry of what the view draws, a hash table: a material's entry is {material, 0, -, -, first part, end} */
PC_INLINE Addr registryRow(Addr pass, uint32_t size, Addr material) { return load32(pass + 0x18) + material % size * 4u; }
static Addr findEntry(Addr pass, Addr material)
{
    const uint32_t size = load32(pass + 0x14);
    if (!size) return 0;
    for (Addr n = load32(registryRow(pass, size, material)); n; n = load32(n + 0x10))
        if (load32(n) == material && load32(n + 4) == material && load32(n + 8) == 0) return load32(n + 12);
    return 0;
}

uint32_t g_passLeft[12];                                         /* why a call was left to the game (the check prints it) */
static bool left(int why) { g_passLeft[why]++; return false; }

/* the view's queue; the first pass of a frame takes a free one of the game's ten. 0 = none free */
Addr pass_take_queue(Addr view)
{
    static const Addr kQueues = 0x00B01C80 + 0x200;
    const Addr slot = view + 0x8830;
    if (const Addr taken = load32(slot)) return taken;
    for (Addr q = kQueues; q < kQueues + 10 * 0x180; q += 0x180)
        if (load32(q + 0x128) == 0) {                           /* how many hold it */
            store32(q + 0x128, 1);
            store32(slot, q);
            return q;
        }
    return 0;
}

bool g_onlyMakeRoom;                                            /* the check: no waiting inside the two passes it compares */

/* The queue as the loop below has it at hand; save() puts back what it changed */
struct Writer {
    ppu_context* c;
    JobQueue queue;
    uint32_t toc, ringSize, newOrigin, ring, limit, lastFence, token, count, room;
    Addr entries, queued, ringBase;
    void load()
    {
        entries = queue.entries(); queued = load32(entries); room = load32(entries + 4); count = load32(entries + 8);
        ringBase = queue.ringBase(); ringSize = queue.ringSize();
        newOrigin = queue.origin(); ring = queue.head(); limit = queue.limit(); lastFence = queue.lastFence();
        token = queue.token();
    }
    void save()
    {
        if (g_holdKicks) g_heldCount = count; else store32(entries + 8, count);
        store32(queue.at + 0xEC, ring);
        store32(queue.at + 0xF4, newOrigin);
        store32(queue.at + 0xF8, lastFence);
    }
    /* the entry array is full: start what is in it and go on in the other one, once that one's jobs are done */
    void __attribute__((noinline)) swapSides()
    {
        save();
        c->gpr[3] = queue.at;
        call(c, Method{0x0038AE0C, toc}, 0x0038B7B8);
        load();
    }
    void __attribute__((noinline)) growFences(uint32_t to)
    {
        c->gpr[3] = queue.fences();
        c->gpr[4] = to;
        call(c, Method{0x006B486C, toc}, 0x0038B7AC);
    }
    /* the ring has come round to jobs that may still run: start ours and wait for the oldest of them */
    bool __attribute__((noinline)) waitForRing(Addr scratch)
    {
        const Addr fences = queue.fences();
        if (load32(fences + 4) == 0) return false;
        save();
        const uint32_t oldest[2] = {load32(load32(fences)), load32(load32(fences) + 4)};
        storeWords(scratch, oldest, 2);
        c->gpr[3] = fences; c->gpr[4] = 0; c->gpr[5] = 1;
        call(c, Method{0x006B46C0, toc}, 0x0038AD64);
        c->gpr[3] = queue.at;
        call(c, Method{0x0038AC78, toc}, 0x0038AD70);
        c->gpr[3] = queue.at; c->gpr[4] = scratch;
        c->gpr[5] = (uint64_t)load32(0x00B76290) << 32 | load32(0x00B76294);
        call(c, Method{0x0038AAB8, toc}, 0x0038AD80);
        store32(queue.at + 0xF0, load32(scratch + 4));
        load();
        return true;
    }
};

/* What the culling left for a pass, per bucket (a material's bucket: the low byte of its mesh word). Known when no cull
 * job of the view is out any more: always with the PC walk (engine/libs/game/pc_walk.c culls on this thread, before the
 * pass is built), on the PS3's way only for a view whose culls are already back. Then a material nothing is left for
 * gets no job, no part, no registry row: so no bind, no texture command and no hole in the command stream either.
 * PS3_PC_WALK=0: a job for every material, as the PS3 did. */
PC_INLINE uint32_t load16(Addr a) { uint16_t v; memcpy(&v, vm_base + a, 2); return __builtin_bswap16(v); }
struct Occupancy {
    enum { kHeaderBytes = 512, kMaxHeaders = 4096 };
    bool known;
    uint32_t items[256];

    static bool on()
    {
        static int s = -1;
        if (s < 0) {
            const char* e = getenv("PS3_PC_WALK");
            const char* ck = getenv("PS3_PC_MAIN1_CHECK");      /* (the check compares with the game's, a job for each) */
            s = !(e && e[0] == '0' && !e[1]) && !(ck && *ck && *ck != '0');
        }
        return s != 0;
    }
    void read(Addr pass, Addr manager)
    {
        known = false;
        if (!on() || load32(manager + 0x120) != 0) return;      /* cull jobs still out: nobody knows yet */
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        const Addr first = load32(pass + 0x80), cursor = load32(pass + 0x84);
        if (!first || !cursor) return;
        const int32_t n = (int32_t)(load32(cursor) - first) / kHeaderBytes;
        if (n < 0 || n > kMaxHeaders) return;
        const uint32_t view = load32(pass + 0xAC), id = load32(pass + 0xB0);
        for (uint32_t& i : items) i = 0;
        for (int32_t h = 0; h < n; h++) {
            const Addr at = first + (uint32_t)h * kHeaderBytes;
            if (load32(at) != view || load32(at + 4) != id) continue;
            uint32_t from = load16(at + 0x0E);
            for (uint32_t b = 0; b < kMaxMaterials; b++) {
                const uint32_t to = load16(at + 0x10 + 2 * b);
                if (to != from) items[b] += to > from ? to - from : 1u;   /* (a range the wrong way round: the job decides) */
                from = to;
            }
        }
        known = true;
    }
};
static const Addr kShadowViewClass = 0x009449D0;                /* the sun's cascades */

/* 0xCD6BC the jobs of a pass (pass context, -, pass). false: an array must grow first, the game's function does it */
bool pass_build_jobs(ppu_context* c)
{
    const Addr pass = argInt(c, 3), view = load32(pass);
    const uint32_t which = argInt(c, 5);
    const Addr manager = pass_take_queue(view);
    if (!manager) return left(1);
    const JobQueue queue = JobQueue{manager};
    const Array parts = Array{pass + 0x400}, counters = Array{kDrawCounters + 0x80}, fences = Array{queue.fences()};
    const Addr list = kPassMaterials + which * kPassBytes, objects = load32(list), order = load32(list + 0x7E0);
    const int32_t materials = (int32_t)load32(list + 0x7E4);
    if (materials < 0 || materials > kMaxMaterials) return left(2);

    int32_t draws[kMaxMaterials] = {0};
    const int32_t allDraws = lastDraws(parts, draws);

    Material* const m = t_materials;
    for (int32_t i = 0; i < materials; i++) {
        m[i].index = load32(order + 4u * (uint32_t)i);
        if (m[i].index >= kMaxMaterials) return left(3);
        m[i].object = load32(objects + 4u * m[i].index);
        prefetch(m[i].object);
        prefetch(m[i].object + 0x38);
    }
    const uint32_t registrySize = load32(pass + 0x14);
    for (int32_t i = 0; i < materials; i++) {
        m[i].mesh = load32(m[i].object + 0x38);
        m[i].shader = load32(m[i].object + 8);
        prefetch(m[i].mesh); prefetch(m[i].mesh + 0xD4); prefetch(m[i].mesh + 0x17A);
        prefetch(m[i].shader + 0x24);
        if (registrySize) prefetch(registryRow(pass, registrySize, m[i].object));
    }
    static __thread Occupancy left_;                            /* (1 KB: not on the game's thread stack each time) */
    Occupancy& found = left_;
    found.read(pass, manager);
    int32_t weight = allDraws;
    if (found.known) {                                          /* this frame's objects count too, not only the last frame's draws */
        weight = 0;
        for (int32_t i = 0; i < materials; i++) {
            const uint32_t bucket = load32(m[i].mesh) & 0xFF;
            const int32_t here = bucket < kMaxMaterials && load32(m[i].mesh + 4) <= 4u ? (int32_t)found.items[bucket] : -1;
            m[i].items = here;
            int32_t& d = draws[m[i].index];
            if (here == 0) d = 0;
            else if (d < here) d = here;
            weight += d;
        }
    }
    int32_t jobs = 0, empty = -1;
    for (int32_t i = 0; i < materials; i++) {
        m[i].ownPixelCode = load8(m[i].mesh + 0xD4) || load8(m[i].mesh + 0x17A);
        if (found.known && m[i].items == 0) {
            m[i].parts = 0;
            if (empty < 0 || (m[empty].ownPixelCode && !m[i].ownPixelCode)) empty = i;
            continue;
        }
        const bool whole = load8(m[i].mesh + 10) != 0;          /* every part walks all objects and takes its share of their pieces */
        m[i].parts = whole ? 8 : (int32_t)((int64_t)draws[m[i].index] * 8 / (weight + 64)) + 1;
        if (found.known && !whole && m[i].items > 0 && m[i].parts > m[i].items) m[i].parts = m[i].items;
        if (m[i].parts < 1) return left(4);
        jobs += m[i].parts;
        if (registrySize)
            if (const Addr n = load32(registryRow(pass, registrySize, m[i].object))) prefetch(n);
    }
    /* A sun cascade keeps one empty part: its word in the command stream, which stays 0, is where the shadow cache
     * leaves its marker (inf2_shadowcache.c). A cascade with a job for every material has empty ones by itself. */
    const bool marker = found.known && materials > 0 && load32(view) == kShadowViewClass;
    if (marker && empty < 0) empty = materials - 1;
    if (marker) jobs++;                                         /* (its record and counter; it gets no job) */

    const uint32_t code = load32(kJobCode), codeHigh = load32(kJobCode + 4);
    const uint32_t codeSize = (load32(code + 0x14) + 0x3FF + load32(code + 0x18)) >> 10;   /* KB */
    if (parts.room() < jobs) return left(5);                    /* the arrays that grow: only in a level's first frames */
    if (codeSize > 180) return left(7);
    if ((int32_t)load32(kDrawCounters + 0x6A0) <= 1 || counters.count() + jobs > counters.room()) return left(8);

    const uint32_t toc = (uint32_t)c->gpr[2];
    StackFrame f(c, 48);
    Writer w;
    w.c = c; w.queue = queue; w.toc = toc;
    w.load();
    if (g_onlyMakeRoom) {
        const uint32_t need = (uint32_t)(jobs + 2) * 0x100u;
        if (fences.count() + jobs / 32 + 8 > fences.room()) w.growFences((uint32_t)(fences.count() + jobs / 32 + 8));
        if (w.count + (uint32_t)jobs + 8 > w.room) w.swapSides();
        while (w.limit - (w.ring + need) > w.ringSize)
            if (need * 2 > w.ringSize || !w.waitForRing(f.room() + 16)) return left(9);
        return w.count + (uint32_t)jobs + 8 <= w.room || left(10);
    }

    /* a barrier in the queue: nothing of this pass starts before its culling is done */
    if (w.count >= w.room - 2) { if (g_holdKicks) return left(11); w.swapSides(); }
    const uint32_t barrier[2] = {2, queue.at + 0x120};
    storeWords(w.queued + 8 * w.count++, barrier, 2);
    if (g_holdKicks) g_heldCount = w.count; else store32(w.entries + 8, w.count);
    const uint32_t culled = w.token | (w.count & 0xFFFFu);

    c->gpr[3] = pass + 0x210;                                   /* the view's fog and wind, for the jobs */
    c->gpr[4] = f.room();
    call(c, Method{0x001199E8, toc}, 0x000CD780);
    const Addr effects = load32(f.room());

    const uint32_t lights = load32(kLightRecords), effectLevel = load32(kEffectLevels + load32(kEffectLevel) * 20u + 16u);
    const Addr partsFirst = parts.first(), countersFirst = counters.first();
    uint32_t part = 0, counter = (uint32_t)counters.count();
    Addr lastTable = 0;
    bool lastIsEffect = false;

    for (int32_t i = 0; i < materials; i++) {
        const Material& a = m[i];
        const bool mark = marker && i == empty;
        /* Nothing to draw, but its copy of the pixel program is given back all the same, as the game does for every
         * material of a pass in every frame (0x2FA3FC): a copy lives in the frame's arena, whose two halves take turns,
         * and one that is kept belongs to another program two frames later. This is what the game leaves behind, no
         * more: it did not cure the foreign programs seen after long jumps (still there with it, 2026-12-23). */
        if (!a.parts && a.ownPixelCode && load32(a.object + 0x10)) {
            store32(a.object + 0x10, 0);
            store8(a.object + 0x14, 0);
        }
        if (!a.parts && !mark) continue;                        /* nothing to draw: no part, no registry row */
        const Addr pixelProgram = load32(a.shader + 0x24);
        Addr pixelCode = 0;
        if (a.ownPixelCode && a.parts) {
            c->gpr[3] = a.object;
            c->gpr[4] = view;
            call(c, method(a.object, kPrepareDraw), 0x000CD938);
            pixelCode = load32(a.object + 0x10);
            if (pixelCode) {                                    /* written for this pass: taken over, once */
                store32(a.object + 0x10, 0);
                store8(a.object + 0x14, 0);
            } else {
                pixelCode = pixelProgram + load32(pixelProgram + 0x10);
            }
        }
        const Addr table = load32(a.object);
        if (table != lastTable) {
            c->gpr[3] = a.object;
            call(c, method(a.object, kGetMaterialType), 0x000CDA24);
            const int32_t type = (int32_t)load32((Addr)c->gpr[3] + 4);
            lastTable = table;
            lastIsEffect = type > 0x3C7 && type <= 0x40D;
        }
        const uint32_t firstPart = part;
        for (uint32_t k = 0; k < (uint32_t)a.parts; k++, part++, counter++) {
            const Addr record = partsFirst + part * kPartBytes;
            uint32_t start = (w.ring + kJobAlign - 1) & ~(kJobAlign - 1u), place = (start - w.newOrigin) % w.ringSize;
            if (place + kJobBytes > w.ringSize) { start += w.ringSize - place; place = 0; }
            while (__builtin_expect(w.limit - (start + kJobBytes) > w.ringSize, 0)) {
                if (g_holdKicks) return left(11);
                if (!w.waitForRing(f.room() + 16)) break;
            }
            while (start - w.newOrigin >= w.ringSize) w.newOrigin += w.ringSize;
            w.ring = start + kJobBytes;
            if (__builtin_expect(w.count >= w.room - 2, 0)) { if (g_holdKicks) return left(11); w.swapSides(); }
            const Addr job = w.ringBase + place;
            prefetch(job + 0x300); prefetch(job + 0x340); prefetch(job + 0x380);
            w.count++;
            const uint32_t mine = w.token | (w.count & 0xFFFFu);

            const uint32_t r[5] = {(uint32_t)a.parts, k, counter, lastIsEffect ? effectLevel : 0, 0};
            storeWords(record, r, 5);                           /* +0x14..+0x2F: the last result, until the job has run */
            const uint32_t tail[4] = {which, a.index, 0, mine};
            storeWords(record + 0x30, tail, 4);
            store32(countersFirst + 4 * counter, 0xFFFFFFFFu);

            /* the job: how much memory it takes, its code, where its input list is, where the result goes */
            const uint32_t d[24] = {
                0x200, 0x10000100u | codeSize << 16, 0x220, 0x00110200u | (codeSize + 0x10) << 24,
                0x240, 0x00090200u | (codeSize + 0x32) << 24, 0x260, 0x00380100u | (codeSize + 0x44) << 24,
                0xA400u | codeHigh << 14, code, pixelCode ? 0x10C420u : 0x0CC420u, job + 0x80,
                0x440, 0, 0x460, 0, 0x600, 15, 0xA00, 0, record + 0x10, 0, 0, 0};
            storeWords(job, d, 24);
            const uint32_t in[16] = {0x380, pass + 0x80, 0x180, a.mesh, 0x10, record, 0x2400, effects, 0xC00, lights,
                                     pixelCode ? 0x100u : 0, pixelCode ? pixelProgram : 0, 0xC00, pixelCode, 0, 0};
            storeWords(job + 0x80, in, pixelCode ? 16 : 12);
            const uint32_t entry[2] = {0x00600001, job};
            storeWords(w.queued + 8 * (w.count - 1), entry, 2);
            if (w.ring - w.lastFence > w.ringSize >> 2) {       /* every quarter of the ring: what frees it again */
                w.lastFence = w.ring;
                if (__builtin_expect(fences.count() + 1 > fences.room(), 0)) w.growFences((uint32_t)fences.count() + 1);
                const uint32_t fence[2] = {mine, w.ring + w.ringSize};
                storeWords(fences.first() + 8u * (uint32_t)fences.count(), fence, 2);
                store32(fences.at + 4, (uint32_t)fences.count() + 1);
            }
        }
        if (mark) {                                             /* a finished part that drew nothing */
            const uint32_t r[16] = {1, 0, counter, 0, 0, 0, 0, 0, 0, 0, 0, 0, which, a.index, 0, culled};
            storeWords(partsFirst + part * kPartBytes, r, 16);
            store32(countersFirst + 4 * counter, 0xFFFFFFFFu);
            part++; counter++;
        }
        Addr e = findEntry(pass, a.object);
        if (__builtin_expect(!e, 0)) {                          /* a new one: the game's registry makes it */
            store32(f.room() + 8, a.object);
            store32(f.room() + 12, 0);
            c->gpr[3] = pass;
            c->gpr[4] = f.room() + 8;
            call(c, Method{0x000CD388, toc}, 0x000CD4C0);
            e = (Addr)c->gpr[3];
        }
        store32(e + 0x10, firstPart);
        store32(e + 0x14, part);
    }
    store32(parts.at + 4, part);
    store32(counters.at + 4, counter);
    w.save();
    if (!g_holdKicks) {
        c->gpr[3] = queue.at;
        call(c, Method{0x0038AC78, toc}, 0x000CDB34);           /* go */
    }
    return true;
}

}   /* namespace game */
