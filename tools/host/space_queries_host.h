/* Part of space_world_host.cpp (its worlds, memory and helpers are used here): where to stand (0x280F18), who asks (0x269774), the nearest
 * point of a path (0x266898, 0x1DBA0C), the free parts of a way (0x285CC4, 0x278800) and the answers the world clock keeps. The floor plans,
 * the pieces with the lines they share, the things and the paths are made up; two functions stay answered here: the maker of a thing's
 * outline (0x27EA44) and the search for ground along one (0x2803F4). */
static const Addr kNavAt = 0x00A3C8F0, kGrid = kWorld + 0x10, kLinearFlag = 0x00A93870;
enum : uint32_t { kMineReach = 0x00F00100, kMineThings = 0x00F00110, kMineCounts = 0x00F00120, kMineExtra = 0x00F00130, kMineIsGround = 0x00F00140, kMineGoesOn = 0x00F00150, kMineJoins = 0x00F00160,
                  kMineTold = 0x00F00170, kMineRegion = 0x00F00180, kMineHimself = 0x00F00190 };
static bool mine(ppu_context* c, uint32_t code)
{
    const Addr a = (Addr)c->gpr[3], b = (Addr)c->gpr[4];
    switch (code) {
        case kMineReach: memmove(vm_base + a, vm_base + b + 0x10, 16); return true;                 /* (r3 the answer, r4 the object) */
        case kMineThings: c->gpr[3] = load32(a + 8); return true;
        case kMineCounts: c->gpr[3] = (load32(b + 0x3C) >> 4 & 3) != 0; return true;      /* (b may be a copy of the thing) */
        case kMineExtra: c->gpr[3] = (b >> 4 & 7) != 0; return true;
        case kMineIsGround: { const int32_t k = (int32_t)b & 0x7FFF; c->gpr[3] = k != 3 && k < (int32_t)load32(a + 8); return true; }
        case kMineGoesOn: c->gpr[3] = ((uint32_t)b % 5) != 0; return true;
        case kMineJoins: c->gpr[3] = ((uint32_t)c->gpr[5] & 1); return true;
        case kMineTold: w32(a + 4, b); w32(a + 8, (uint32_t)c->gpr[5]); return true;
        case kMineRegion: c->gpr[3] = (uint64_t)(int64_t)(int32_t)load32(a + 0x3C); return true;
        case kMineHimself: c->gpr[3] = load32(a + 0x38); return true;
    }
    return false;
}
static Addr methods(uint32_t a, uint32_t b, uint32_t c, uint32_t d)
{
    const Addr v = room(16), o = room(32);
    const uint32_t code[4] = {a, b, c, d};
    for (uint32_t k = 0; k < 4; k++) { w32(o + 8 * k, code[k]); w32(o + 8 * k + 4, 0x9DB730); w32(v + 4 * k, o + 8 * k); }
    return v;
}

/* ---- the ground plans ---- */
static float s_angle, s_cell;
static int s_wide, s_high;
static void toWorld(float x, float y, float* ox, float* oy) { *ox = cosf(s_angle) * x - sinf(s_angle) * y; *oy = sinf(s_angle) * x + cosf(s_angle) * y; }
static void line(Addr node, float nx, float ny, float d, int below, int above)
{
    float x, y;
    toWorld(nx, ny, &x, &y);
    wf(node, x); wf(node + 4, y); wf(node + 8, d);
    w16(node + 12, (uint32_t)below); w16(node + 14, (uint32_t)above);
}
/* a region's pieces: the squares of a turned board; each square's tree is its four sides, then a few walls. The sides lead to the next square */
static void pieces(Addr record)
{
    const uint32_t n = (uint32_t)(s_wide * s_high);
    const Addr list = room(16 * n);
    vm_base[record + 0x11] = (uint8_t)n;
    w16(record + 0x14, 0); w16(record + 0x16, oneIn(3) ? 6 : 9);
    w32(record + 0x18, list);
    for (uint32_t p = 0; p < n; p++) {
        const int cx = (int)p % s_wide, cy = (int)p / s_wide;
        const float x0 = ((float)cx - 0.5f * (float)s_wide) * s_cell, y0 = ((float)cy - 0.5f * (float)s_high) * s_cell, x1 = x0 + s_cell, y1 = y0 + s_cell;
        const Addr nodes = room(16 * 70), exits = room(4 * 70), edges = room(32 * 4);
        line(nodes, 1, 0, x0, -1, 1); line(nodes + 16, 1, 0, x1, 1, -1); line(nodes + 32, 0, 1, y0, -1, 1);
        uint32_t used = 4;
        float mx, my;
        toWorld(x0 + 0.5f * s_cell, y0 + 0.5f * s_cell, &mx, &my);
        const int32_t in = oneIn(3) ? (int32_t)(int16_t)0x8001 : tree(nodes, &used, 1 + (int)(rnd() % 3), mx, my, s_cell * 0.5f, 8);
        line(nodes + 48, 0, 1, y1, in < 0 ? in : in - 3, -1);
        for (int k = 0; k < 70; k++) w32(exits + 4 * k, 0xFFFFFFFFu);
        const int next[4] = {cx > 0 ? (int)p - 1 : -1, cx + 1 < s_wide ? (int)p + 1 : -1, cy > 0 ? (int)p - s_wide : -1, cy + 1 < s_high ? (int)p + s_wide : -1};
        const float ends[4][4] = {{x0, y0, x0, y1}, {x1, y0, x1, y1}, {x0, y0, x1, y0}, {x0, y1, x1, y1}};
        uint32_t count = 0;
        for (int k = 0; k < 4; k++) {
            if (next[k] < 0 || oneIn(12)) continue;                                                 /* (some sides are shut from one side only) */
            w32(exits + 4 * k, (uint32_t)next[k]);
            float ax, ay, bx, by;
            toWorld(ends[k][0], ends[k][1], &ax, &ay); toWorld(ends[k][2], ends[k][3], &bx, &by);
            const Addr e = edges + 32 * count++;
            wf(e, ax); wf(e + 4, ay); wf(e + 8, bx); wf(e + 12, by); w32(e + 16, (uint32_t)next[k]);
        }
        w32(list + 16 * p, nodes); w32(list + 16 * p + 4, oneIn(15) ? 0 : exits); w32(list + 16 * p + 8, edges); w32(list + 16 * p + 12, count);
    }
}
static void plan(Addr at, int32_t region, Addr outlines, uint32_t* outline)
{
    const uint32_t layers = 1 + rnd() % 2, n = 1 + rnd() % 14, list = room(56 * layers);
    w32(at, list); w32(at + 4, layers); w32(at + 0x30, *outline); w32(at + 0x34, *outline + n);
    w32(at + 0x38, oneIn(8) ? 0 : 1 + rnd() % 15);
    for (uint32_t l = 0; l < layers; l++) {
        const Addr nodes = room(16 * 64);
        uint32_t used = 0;
        tree(nodes, &used, 3, 0, 0, s_span, n + 3);
        w32(list + 56 * l, nodes);
        const uint32_t m = s_mesh.empty() ? 0 : rnd() % 9;
        const Addr handles = room(4 * m + 16);
        for (uint32_t k = 0; k < m; k++) w32(handles + 4 * k, s_mesh[rnd() % s_mesh.size()].handle);
        w32(list + 56 * l + 0x28, handles); w32(list + 56 * l + 0x2C, m);
    }
    for (uint32_t k = 0; k < n; k++) {
        const Addr o = outlines + 64 * (*outline)++;
        const uint32_t corners = 3 + rnd() % 12;
        const Addr c = room(16 * corners);
        const float x = in(-s_span, s_span), y = in(-s_span, s_span), r = in(100, s_span * 0.3f);
        float lo[2] = {1e9f, 1e9f}, hi[2] = {-1e9f, -1e9f};
        for (uint32_t i = 0; i < corners; i++) {
            const float a = 6.2831853f * (float)i / (float)corners, s = r * in(0.6f, 1), px = x + cosf(a) * s, py = y + sinf(a) * s;
            wv(c + 16 * i, px, py, in(-99, 99), 0);
            lo[0] = fminf(lo[0], px); lo[1] = fminf(lo[1], py); hi[0] = fmaxf(hi[0], px); hi[1] = fmaxf(hi[1], py);
        }
        w32(o, c); w32(o + 4, corners);
        wv(o + 0x10, lo[0], lo[1], -500, 0); wv(o + 0x20, hi[0], hi[1], 500, 0);
        w32(o + 0x30, (uint32_t)region);
    }
}
static std::vector<Addr> s_things;
static Addr s_bodies[8];                                                                             /* who things belong to, and who asks */
static void things(uint32_t n)
{
    s_things.clear();
    const Addr cells = room(64 * 64 * 12);
    for (Addr& b : s_bodies) { b = room(0x140); w32(b + 0x130, oneIn(4) ? rnd() % 16 : 15); }
    w32(kGrid + 8, cells);
    std::map<uint32_t, std::vector<Addr>> in3;
    for (uint32_t k = 0; k < n; k++) {
        const Addr t = room(0x60), owner = room(16);
        const uint32_t corners = oneIn(30) ? 0 : 3 + rnd() % 8;
        const Addr c = room(8 * corners + 8);
        const float x = in(-s_span, s_span), y = in(-s_span, s_span), z = in(-250, 250), r = in(30, 500), phase = in(0, 6.28f);
        const bool other = oneIn(12);                                                               /* the other way round: nothing is inside */
        float lo[2] = {1e9f, 1e9f}, hi[2] = {-1e9f, -1e9f};
        for (uint32_t i = 0; i < corners; i++) {
            const uint32_t j = oneIn(25) && i ? i - 1 : i;                                          /* (two corners in one place) */
            const float a = phase + (other ? -6.2831853f : 6.2831853f) * (float)j / (float)corners, px = x + cosf(a) * r, py = y + sinf(a) * r;
            wf(c + 8 * i, px); wf(c + 8 * i + 4, py);
            lo[0] = fminf(lo[0], px); lo[1] = fminf(lo[1], py); hi[0] = fmaxf(hi[0], px); hi[1] = fmaxf(hi[1], py);
        }
        if (!corners) { lo[0] = x - r; hi[0] = x + r; lo[1] = y - r; hi[1] = y + r; }
        wv(t, lo[0], lo[1], z - 100, 0); wv(t + 0x10, hi[0], hi[1], z + 100, 0);
        w32(t + 0x24, oneIn(20) ? 0xFFFFFFFFu : k); w32(t + 0x28, corners); w32(t + 0x2C, c); w32(t + 0x30, oneIn(6) ? 0xFFFFFFFFu : rnd() % s_regions);
        w32(t + 0x3C, oneIn(30) ? 0 : owner); w32(owner + 4, oneIn(30) ? 0 : s_bodies[rnd() % 8]);
        s_things.push_back(t);
        for (int cx = (int)floorf((lo[0] - 500) / 1000); cx <= (int)floorf((hi[0] + 500) / 1000); cx++)
            for (int cy = (int)floorf((lo[1] - 500) / 1000); cy <= (int)floorf((hi[1] + 500) / 1000); cy++)
                for (uint32_t kind = 0; kind < 3; kind++) in3[(uint32_t)((cy & 63) + (cx & 63) * 64) * 3 + kind].push_back(t);
    }
    for (auto& e : in3) {                                                                           /* blocks of three, the first one's first places empty */
        const std::vector<Addr>& v = e.second;
        size_t at = (3 - v.size() % 3) % 3;
        Addr block = room(16);
        w32(cells + 4 * e.first, block);
        for (size_t k = 0; k < v.size(); k++) {
            if (at == 3) { const Addr more = room(16); w32(block + 12, more); block = more; at = 0; }
            w32(block + 4 * (uint32_t)at++, v[k]);
        }
    }
}
/* the thing's outline for a size class: its corners moved out; some sides closed */
static void makeOutline(ppu_context* c)                                                             /* 0x27EA44 (r3 world, r4 thing, r5 class) */
{
    const Addr t = (Addr)c->gpr[4];
    const uint32_t kind = (uint32_t)c->gpr[5], n = load32(t + 0x28);
    if ((Addr)c->gpr[3] != kWorld || kind > 3) unexpected(0x0027EA44, c);
    s_outlines++;
    w32(t + 0x50, load32(t + 0x50) | 1u << kind);
    if (n == 0 || (t >> 5) % 9 == 0) return;                                                        /* (one without) */
    const Addr o = room(32), to = room(12 * n);
    const float x = 0.5f * (loadFloat(t) + loadFloat(t + 16)), y = 0.5f * (loadFloat(t + 4) + loadFloat(t + 20)), s = 1.2f + 0.3f * (float)kind;
    for (uint32_t k = 0; k < n; k++) {
        const Addr a = load32(t + 0x2C) + 8 * k;
        wf(to + 12 * k, x + (loadFloat(a) - x) * s); wf(to + 12 * k + 4, y + (loadFloat(a + 4) - y) * s);
        vm_base[to + 12 * k + 8] = (t >> 5) % 11 == 3 ? 1 : ((t >> 5) + k) % 5 == 0;
    }
    w32(o + 12, n); w32(o + 16, to);
    w32(t + 0x40 + 4 * kind, o);
}
static void landNearby(ppu_context* c)                                                              /* 0x2803F4 (r3 outline, v2 point, r4 region, r5 1, r9 -> place) */
{
    s_lands++;
    const Addr to = load32((Addr)c->gpr[3] + 16);
    wv((Addr)c->gpr[9], loadFloat(to), loadFloat(to + 4), laneOf(*c, 2, 2) + (float)(c->gpr[4] & 3), 0);
}
void func_0027EA44(ppu_context* c) { makeOutline(c); }
void func_002803F4(ppu_context* c) { landNearby(c); }

static void nav()
{
    memset(vm_base + kNavAt, 0, 0x80);
    memset(vm_base, 0xFF, 4 * 70);                                                                  /* (a piece without a table of exits: read there all the same) */
    w32(kLinearFlag, 1); w32(kLinearFlag + 4, room(0x10000));                                       /* (the thread's scratch: without it the PS3 code uses the frame allocator) */
    const Addr table = room(4 * s_regions), outlines = room(64 * 2 * 16 * s_regions + 64), records = room(4 * s_regions);
    uint32_t outline = 0;
    Addr first = 0;
    for (uint32_t r = 0; r < s_regions; r++) {
        if (oneIn(9)) continue;
        const Addr p = room(0xD0);
        plan(p + 0x40, (int32_t)r, outlines, &outline); plan(p + 0x7C, (int32_t)r, outlines, &outline);
        w32(p + 0xC0, first); first = p;
        w32(table + 4 * r, p);
    }
    w32(kNavAt, first); w32(kNavAt + 0x4C, table); w32(kNavAt + 0x50, s_regions); w32(kNavAt + 0x5C, outlines);
    s_angle = oneIn(3) ? 0.0f : in(0, 1.5f); s_wide = 1 + (int)(rnd() % 4); s_high = 1 + (int)(rnd() % 4); s_cell = 2.0f * s_span / (float)s_wide;
    for (uint32_t r = 0; r < s_regions; r++) {
        if (oneIn(9)) continue;
        const Addr both = room(0x40);
        const uint32_t layers = 1 + rnd() % 15;
        vm_base[both + 0x10] = (uint8_t)layers; vm_base[both + 0x30] = (uint8_t)(oneIn(4) ? 0 : 15 & ~layers);
        pieces(both); pieces(both + 0x20);
        w32(records + 4 * r, both);
    }
    w32(kGrid, s_regions); w32(kGrid + 4, records);
    things(rnd() % (s_span < 2000 ? 40 : 300));                                                      /* (the PS3 has room for 32 cuts of a way: not so many that they matter) */
    for (const Mesh& m : s_mesh) w32(m.record + 8, oneIn(10) ? 0xFFFFFFFFu : rnd() % s_regions);
}

/* ---- those who ask ---- */
static Addr s_entityMethods, s_extra, s_mineFilter, s_mineLeaves;
static std::vector<Addr> s_entities;
static void askers()
{
    s_entityMethods = methods(kMineRegion, kMineRegion, kMineRegion, kMineHimself);
    s_extra = room(16); w32(s_extra, methods(kMineExtra, 0, 0, 0));
    s_mineFilter = methods(kMineCounts, kMineThings, kMineReach, 0);
    s_mineLeaves = methods(kMineIsGround, kMineGoesOn, kMineJoins, kMineTold);
    wf(0x00A78430, 5); wf(0x00A78434, 180);                                                         /* (set by the game as it starts) */
    wf(0x00A7EE50, 10); wf(0x00A7EE54, 170); w32(0x00A7EE58, rnd() % 3); w32(0x00A7EE5C, 0);
    s_entities.clear();
    for (int k = 0; k < 24; k++) {
        const Addr e = room(0x800);
        w32(e + 0x520, s_entityMethods);
        w32(e + 0x520 + 0x3C, oneIn(4) ? 0xFFFFFFFFu : rnd() % s_regions); w32(e + 0x520 + 0x38, s_bodies[rnd() % 8]);
        w32(e + 0x11C, oneIn(10) ? 0x80000000u : rnd() & 0x7FFFFFFFu);
        wf(e + 0x7DC, in(0, 40)); wf(e + 0x7E0, in(60, 200)); w32(e + 0x7E4, oneIn(25) ? 0xFFFFFFFFu : rnd() % 4); w32(e + 0x7E8, oneIn(4) ? s_extra : 0);
        s_entities.push_back(e);
    }
}
static Addr newFilter(bool pc, bool some, Addr* asker)                                              /* some: not 0 (0x690CF4 calls its methods without a look) */
{
    const uint32_t k = some + rnd() % (12 - some);
    *asker = 0;
    if (k == 0) return 0;
    const Addr f = room(0x30);
    if (k == 1) { w32(f, 0x0093DF80); wf(f + 4, 10); wf(f + 8, 150); w32(f + 12, rnd() % 4); return f; }
    if (k == 2) { w32(f, s_mineFilter); w32(f + 8, !oneIn(4)); wf(f + 0x10, 20); wf(f + 0x14, 120); w32(f + 0x18, rnd() % 4); return f; }
    *asker = s_entities[rnd() % s_entities.size()];
    ppu_context c = base();
    c.gpr[3] = f; c.gpr[4] = *asker;
    if (pc) s_hooks[0x00269774](&c, func_00269774); else func_00269774(&c);
    return f;
}
static Tally s_who = {"0x269774 who asks"}, s_under = {"0x280F18 where to stand"}, s_path = {"0x266898 nearest of a path"}, s_way = {"0x1DBA0C the way to him"}, s_sweep = {"0x285CC4 parts of a way"}, s_walk = {"  the same, by pieces"},
             s_sight = {"0x278800 in sight"}, s_sightKept = {"in sight, kept"};
static uint32_t s_ties, s_outOfThings, s_origin, s_slivers, s_tiesUnder;

static void whoAsks(int rounds)
{
    const Addr mark = s_next, a = room(32), b = room(32);
    for (int q = 0; q < rounds; q++) {
        const Addr e = oneIn(20) ? 0 : s_entities[rnd() % s_entities.size()];
        ppu_context c = base(), d;
        c.gpr[4] = e; d = c;
        c.gpr[3] = a; d.gpr[3] = b;
        memset(vm_base + a, 0x55, 32); memset(vm_base + b, 0x55, 32);
        func_00269774(&c); s_hooks[0x00269774](&d, func_00269774);
        memset(vm_base + a + 0xD, 0, 3); memset(vm_base + b + 0xD, 0, 3);                           /* (padding) */
        s_who.calls++; s_who.some += e != 0;
        if (memcmp(vm_base + a, vm_base + b, 32) && s_who.differ++ < 4) printf("  who asks: entity %08X\n", e);
    }
    s_next = mark;
}

struct Stood { uint32_t mesh, polygon; float place[4]; };
static Stood standAt(bool pc, const float p[4], int32_t region, Addr filter, Addr hint, Addr out)
{
    ppu_context c = base();
    memset(vm_base + out, 0x55, 48);
    c.gpr[3] = kWorld; c.gpr[4] = (uint64_t)(int64_t)region; c.gpr[5] = filter; c.gpr[6] = hint; c.gpr[9] = out + 16; c.gpr[10] = out;
    w32(kStack + 0x74, out + 4);
    setVec(c, 2, p[0], p[1], p[2], p[3]);
    if (pc) s_hooks[0x00280F18](&c, func_00280F18_game); else func_00280F18_game(&c);
    return Stood{load32(out), load32(out + 4), {loadFloat(out + 16), loadFloat(out + 20), loadFloat(out + 24), loadFloat(out + 28)}};
}
static void standing(int rounds)
{
    for (int q = 0; q < rounds; q++) {
        if (oneIn(4)) change();
        const Addr mark = s_next;
        float p[4];
        somewhere(p);
        if (!s_things.empty() && oneIn(3)) { const Addr t = s_things[rnd() % s_things.size()]; for (int k = 0; k < 3; k++) p[k] = in(loadFloat(t + 4 * k), loadFloat(t + 16 + 4 * k)); }
        Addr asker;
        const Addr filter = newFilter(oneIn(2), false, &asker), out = room(64);
        const int32_t region = oneIn(3) ? -1 : (int32_t)(rnd() % (s_regions + 1));
        const Addr hint = oneIn(4) && !s_mesh.empty() ? s_mesh[rnd() % s_mesh.size()].at : 0;
        if (!isfinite(p[0] + p[1] + p[2])) {
            const Stood s = standAt(true, p, region, filter, hint, out);
            if (!isfinite(s.place[0] + s.place[1] + s.place[2])) { s_under.differ++; printf("  not a number came out\n"); }
            continue;                                                                               /* (outlines made keep their memory) */
        }
        const uint64_t before = game::space::g_n.underThings;
        const uint32_t made = s_outlines;
        const bool first = oneIn(2);
        const Stood a = standAt(first, p, region, filter, hint, out), b = standAt(!first, p, region, filter, hint, out);
        const Stood &g = first ? b : a, &m = first ? a : b;
        s_under.calls++; s_under.some += g.mesh != 0;
        s_outOfThings += game::space::g_n.underThings != before;
        if (g.place[0] == 0.0f && g.place[1] == 0.0f && (p[0] != 0.0f || p[1] != 0.0f)) { s_origin++; if (made == s_outlines) s_next = mark; continue; }   /* (every side closed: the game's place is 0, 0) */
        if (!isfinite(g.place[0] + g.place[1] + g.place[2]) && isfinite(m.place[0] + m.place[1] + m.place[2])) { s_slivers++; if (made == s_outlines) s_next = mark; continue; }
        const bool same = g.mesh == m.mesh && g.polygon == m.polygon && fabsf(g.place[0] - m.place[0]) < 0.05f && fabsf(g.place[1] - m.place[1]) < 0.05f && fabsf(g.place[2] - m.place[2]) < 0.05f + fabsf(g.place[2] - p[2]) * 2e-4f;
        /* two sides of an outline as far from him as the numbers can tell (near a corner): either will do */
        const float gx = g.place[0] - p[0], gy = g.place[1] - p[1], mx = m.place[0] - p[0], my = m.place[1] - p[1], farG = hypotf(gx, gy), farM = hypotf(mx, my);
        if (!same && fabsf(farG - farM) < 1e-4f + farG * 1e-6f) s_tiesUnder++;
        else if (!same && s_under.differ++ < 8)
            printf("  stand at %g %g %g region %d filter %08X mesh %08X: game %08X %08X %g %g %g, PC %08X %08X %g %g %g\n", p[0], p[1], p[2], region, filter ? load32(filter) : 0, hint, g.mesh, g.polygon, g.place[0], g.place[1], g.place[2],
                   m.mesh, m.polygon, m.place[0], m.place[1], m.place[2]);
        if (made == s_outlines) s_next = mark;
    }
}

/* ---- paths ---- */
static void path(Addr at, float x, float y, float size)
{
    const uint32_t n = oneIn(20) ? rnd() % 2 : 2 + rnd() % 11;
    w32(at, n);
    wv(at + 0x10, x, y, 0, 1); wv(at + 0x20, x, y, 0, 0);
    for (uint32_t k = 1; k < (n < 2 ? 2 : n); k++) {
        const Addr p = at + 0x10 + 80 * k;
        x += in(-size, size); y += in(-size, size);
        const float a = in(-3.14159f, 3.14159f);
        wf(p + 0xC, oneIn(2) ? 1.0f : -1.0f);
        wv(p + 0x10, x, y, in(-50, 50), oneIn(5) ? 0.0f : in(10, 300));
        wf(p + 0x30, a); wf(p + 0x40, oneIn(4) ? a : in(-3.14159f, 3.14159f));
    }
}
static void ways(int rounds)
{
    const Addr mark = s_next, out = room(64);
    const Addr m = room(0x900), goal = room(0x40), pivot = node(0x100, in(-500, 500), in(-500, 500), 10), space = node(0x100, in(-2000, 2000), in(-2000, 2000), 20);
    w32(m + 0x74, pivot); w32(m + 0x7C4, goal);
    for (int q = 0; q < rounds; q++) {
        if (q % 8 == 0) { path(m + 0xA0, in(-s_span, s_span), in(-s_span, s_span), oneIn(3) ? 3000.0f : 700.0f); w32(goal + 0x1C, oneIn(3) ? space : 0); w32(m + 0x470, oneIn(10) ? 0xFFFFFFFFu : 1); }
        const uint32_t n = load32(m + 0xA0), k = n > 1 ? rnd() % n : 0;
        const Addr near = m + 0xA0 + 0x10 + 80 * k + 0x10;
        const float x = loadFloat(near) + in(-600, 600), y = loadFloat(near + 4) + in(-600, 600), z = in(-100, 100);
        struct { float p[3], d; uint32_t stretch, arc; } r[2];
        ppu_context c = base();
        for (int pc = 0; pc < 2; pc++) {
            ppu_context a = c;
            memset(vm_base + out, 0x55, 48);
            a.gpr[3] = m + 0xA0; a.gpr[4] = 1; a.gpr[9] = out; a.gpr[10] = out + 16;
            w32(kStack + 0x74, out + 20);
            setVec(a, 2, loadFloat(m + 0xB0), loadFloat(m + 0xB4), loadFloat(m + 0xB8), loadFloat(m + 0xBC)); setVec(a, 3, x, y, z, 1);
            if (pc) s_hooks[0x00266898](&a, func_00266898); else func_00266898(&a);
            for (int i = 0; i < 3; i++) r[pc].p[i] = loadFloat(out + 4 * i);
            r[pc].d = loadFloat(out + 16); r[pc].stretch = load32(out + 20); r[pc].arc = load32(out + 24);
        }
        s_path.calls++; s_path.some += r[0].arc == 1;
        /* on a bend: the game's cosine is the root of 1 - sine^2 (0x4F3B5C), which near 90 degrees goes in steps of up to 4.9e-4; without FMA the sine's last digit can differ */
        const float near1 = 0.1f + (r[0].arc == 1 ? 5e-4f * loadFloat(m + 0xA0 + 0x10 + 80 * r[0].stretch + 0x1C) : 0.0f);
        const bool closeTo = fabsf(r[0].d - r[1].d) < 0.05f, sameOne = r[0].stretch == r[1].stretch && r[0].arc == r[1].arc;
        if (closeTo && !sameOne && fabsf(r[0].d - r[1].d) < 0.02f) s_ties++;                         /* (as far to both) */
        else if (!(closeTo && sameOne && fabsf(r[0].p[0] - r[1].p[0]) < near1 && fabsf(r[0].p[1] - r[1].p[1]) < near1 && fabsf(r[0].p[2] - r[1].p[2]) < 0.1f) && s_path.differ++ < 8)
            printf("  path of %u to %g %g: game %g %g %g far %g (%d, %d), PC %g %g %g far %g (%d, %d)\n", n, x, y, r[0].p[0], r[0].p[1], r[0].p[2], r[0].d, (int)r[0].stretch, (int)r[0].arc, r[1].p[0], r[1].p[1], r[1].p[2], r[1].d, (int)r[1].stretch, (int)r[1].arc);
        for (int pc = 0; pc < 2; pc++) {
            ppu_context a = c;
            memset(vm_base + out, 0x55, 48);
            a.gpr[3] = m; a.gpr[7] = out; a.gpr[8] = out + 16;
            setVec(a, 2, x, y, z, 1);
            if (pc) s_hooks[0x001DBA0C](&a, func_001DBA0C_game); else func_001DBA0C_game(&a);
            for (int i = 0; i < 3; i++) r[pc].p[i] = loadFloat(out + 4 * i);
            r[pc].d = loadFloat(out + 16);
        }
        s_way.calls++; s_way.some += load32(goal + 0x1C) != 0;
        if (!(fabsf(r[0].d - r[1].d) < 0.05f) && s_way.differ++ < 8) printf("  way: game %g %g %g far %g, PC %g %g %g far %g\n", r[0].p[0], r[0].p[1], r[0].p[2], r[0].d, r[1].p[0], r[1].p[1], r[1].p[2], r[1].d);
    }
    s_next = mark;
}

/* a target of space_world_host.cpp's places(), with what the look into the world reads of him */
static void asTarget(Addr target, float x, float y)
{
    const Addr m = target + 0x1520;
    w32(target + 0x520, s_entityMethods); w32(target + 0x520 + 0x3C, rnd() % s_regions); w32(target + 0x520 + 0x38, s_bodies[rnd() % 8]);
    wf(target + 0x7DC, in(0, 40)); wf(target + 0x7E0, in(60, 200)); w32(target + 0x7E4, rnd() % 3);
    path(m + 0xA0, x + in(-300, 300), y + in(-300, 300), 700);
    w32(m + 0x470, oneIn(3) ? 0xFFFFFFFFu : 1); w32(m + 0x7C4, room(0x40));
}

/* ---- the free parts of a way ---- */
static bool s_along;
static uint32_t s_noNumber, s_alongOther, s_stale;                                                                            /* the PS3 reads on behind its list of pieces when none fits: what lay on the stack */
struct Free { int n; uint32_t w[32][8]; int32_t piece[32]; };
static float asFloat(uint32_t v) { float f; memcpy(&f, &v, 4); return f; }
static bool sameParts(const Free& g, const Free& m, float length)
{
    if (g.n != m.n) return false;
    const float near = fmaxf(2e-4f, 0.05f / fmaxf(length, 1.0f));
    for (int k = 0; k < g.n; k++) {
        if (g.piece[k] != m.piece[k]) { if (m.piece[k] != -1) return false; s_stale++; }
        for (int e = 0; e < 8; e += 4) {
            if (!(fabsf(asFloat(g.w[k][e]) - asFloat(m.w[k][e])) <= near) || g.w[k][e + 1] != m.w[k][e + 1]) return false;
            if ((int32_t)g.w[k][e + 1] >> 16 == -1) continue;
            if (g.w[k][e + 2] != m.w[k][e + 2]) return false;
            if (g.w[k][e + 1] >> 16 == 1 ? !(fabsf(asFloat(g.w[k][e + 3]) - asFloat(m.w[k][e + 3])) < 0.01f) : g.w[k][e + 3] != m.w[k][e + 3]) return false;
        }
    }
    return true;
}
static bool finiteParts(const Free& f)
{
    for (int k = 0; k < f.n; k++) if (!isfinite(asFloat(f.w[k][0])) || !isfinite(asFloat(f.w[k][4]))) return false;
    return true;
}
static void print(const char* who, const Free& f)
{
    printf("    %s %d:", who, f.n);
    for (int k = 0; k < f.n; k++) printf(" [%g %08X %08X %08X .. %g %08X %08X %08X] piece %d", asFloat(f.w[k][0]), f.w[k][1], f.w[k][2], f.w[k][3], asFloat(f.w[k][4]), f.w[k][5], f.w[k][6], f.w[k][7], f.piece[k]);
    printf("\n");
}
static Free readParts(const ppu_context& c, Addr hits, Addr pieces)
{
    Free f;
    memset(&f, 0, sizeof f);
    f.n = (int)(int32_t)c.gpr[3];
    if (f.n < 0 || f.n > 32) { printf("  %d parts\n", f.n); s_bad++; f.n = 0; }
    for (int k = 0; k < f.n; k++) { for (int i = 0; i < 8; i++) f.w[k][i] = load32(hits + 32 * k + 4 * i); f.piece[k] = pieces ? (int32_t)load32(pieces + 4 * k) : 0; }
    return f;
}
static Free look(bool pc, const float a[4], const float b[4], int32_t region, Addr filter, int limit, Addr hits)
{
    ppu_context c = base();
    c.gpr[3] = kWorld; c.gpr[4] = (uint64_t)(int64_t)region; c.gpr[5] = filter;
    w32(kStack + 0x74, (uint32_t)limit); w32(kStack + 0x7C, hits);
    setVec(c, 2, a[0], a[1], a[2], a[3]); setVec(c, 3, b[0], b[1], b[2], b[3]);
    if (pc) s_hooks[0x00278800](&c, func_00278800_game); else func_00278800_game(&c);
    return readParts(c, hits, 0);
}
static void fromTo(float a[4], float b[4])
{
    somewhere(a);
    const float t = in(0, 6.2831853f), r = oneIn(30) ? 0.0f : oneIn(4) ? in(1, 60) : in(60, oneIn(3) ? 6000.0f : 1500.0f);
    b[0] = a[0] + cosf(t) * r; b[1] = a[1] + sinf(t) * r; b[2] = a[2] + in(-150, 150); b[3] = 1;
    s_along = oneIn(12);
    if (s_along) {                                                                                  /* along the side of a piece, to the letter if the board isn't turned */
        const float side = ((float)(rnd() % (uint32_t)(s_wide + 1)) - 0.5f * (float)s_wide) * s_cell;
        if (oneIn(2)) { toWorld(side, a[1], &a[0], &a[1]); toWorld(side, b[1], &b[0], &b[1]); } else { toWorld(a[0], side, &a[0], &a[1]); toWorld(b[0], side, &b[0], &b[1]); }
    } else if (oneIn(12)) { b[0] = a[0]; } else if (oneIn(12)) b[1] = a[1];
}
static void sights(int rounds)
{
    for (int q = 0; q < rounds; q++) {
        const Addr mark = s_next;
        float a[4], b[4];
        fromTo(a, b);
        Addr asker;
        const Addr filter = newFilter(oneIn(2), true, &asker), hits = room(32 * 34), of = room(4 * 34), leaves = room(16), inner = room(16), reach = room(16);
        const int32_t region = oneIn(8) ? -1 : (int32_t)(rnd() % (s_regions + 1));
        static const int kLimit[6] = {1, 1, 2, 8, 16, 32};
        const int limit = kLimit[rnd() % 6];
        const bool fine = isfinite(a[0] + a[1] + a[2] + b[0] + b[1] + b[2]);
        const float length = hypotf(b[0] - a[0], b[1] - a[1]);
        int32_t start = -1;
        if (!oneIn(3)) {                                                                            /* from the piece he is in, or one beside it */
            const float x = cosf(s_angle) * a[0] + sinf(s_angle) * a[1], y = cosf(s_angle) * a[1] - sinf(s_angle) * a[0];
            const int cx = (int)floorf(x / s_cell + 0.5f * (float)s_wide), cy = (int)floorf(y / s_cell + 0.5f * (float)s_high);
            start = oneIn(5) || !fine ? (int32_t)(rnd() % (uint32_t)(s_wide * s_high)) : cx < 0 || cy < 0 || cx >= s_wide || cy >= s_high ? 0 : cx + cy * s_wide;
        }
        const uint32_t what = rnd() % 6;
        static const Addr kUsual[3] = {0x00941B70, 0x009427E0, 0x00942808};
        w32(leaves, kUsual[rnd() % 3]); w32(leaves + 4, 0); w32(leaves + 8, 0x7FFFFFFF);
        if (what == 0) { memcpy(vm_base + inner, vm_base + leaves, 16); w32(leaves, 0x00941B58); w32(leaves + 12, inner); }
        else if (what == 1) w32(leaves, s_mineLeaves);
        wf(reach, in(0, 40)); wf(reach + 4, in(60, 200)); w32(reach + 8, oneIn(20) ? 0xFFFFFFFFu : rnd() % 4);
        const std::vector<uint8_t> before(vm_base + leaves, vm_base + leaves + 32);
        Free r[2];
        const uint32_t noNumber = s_lookNoNumber;
        for (int pc = 0; pc < 2; pc++) {
            if (!pc && !fine) continue;
            memcpy(vm_base + leaves, before.data(), 32);
            ppu_context c = base();
            c.gpr[3] = kGrid; c.gpr[4] = (uint64_t)(int64_t)region; c.gpr[5] = (uint64_t)(int64_t)start; c.gpr[6] = leaves; c.gpr[7] = filter; c.gpr[8] = reach;
            w32(kStack + 0x84, (uint32_t)limit); w32(kStack + 0x8C, hits); w32(kStack + 0x94, oneIn(9) ? 0 : of);
            memset(vm_base + of, 0, 4 * 32);
            const bool pieces = load32(kStack + 0x94) != 0;
            if (pc && !pieces) w32(kStack + 0x94, of);
            if (!pc) w32(kStack + 0x94, of);
            setVec(c, 2, a[0], a[1], a[2], a[3]); setVec(c, 3, b[0], b[1], b[2], b[3]);
            if (pc) s_hooks[0x00285CC4](&c, func_00285CC4); else func_00285CC4(&c);
            r[pc] = readParts(c, hits, of);
        }
        if (!fine) { if (r[1].n) s_sweep.differ++; s_next = mark; continue; }
        Tally& t = start == -1 ? s_sweep : s_walk;
        t.calls++; t.some += r[0].n > 0 && !(r[0].n == 1 && asFloat(r[0].w[0][0]) == 0.0f && asFloat(r[0].w[0][4]) == 1.0f);
        if (!finiteParts(r[1])) { s_bad++; printf("  not a number in the parts of a way\n"); }
        if (s_lookNoNumber != noNumber) s_noNumber++;
        else if (s_along && start != -1 && !sameParts(r[0], r[1], length)) s_alongOther++;          /* (there it divides 0 by 0 and goes on with that) */
        else if (!sameParts(r[0], r[1], length) && t.differ++ < 6) {
            printf("  way %g %g %g to %g %g %g (%g), region %d piece %d leaves %u filter %08X limit %d\n", a[0], a[1], a[2], b[0], b[1], b[2], length, region, start, what, filter ? load32(filter) : 0, limit);
            print("game", r[0]); print("PC", r[1]);
        }
        const Free g = look(false, a, b, region, filter, limit, hits), m = look(true, a, b, region, filter, limit, hits), again = look(true, a, b, region, filter, limit, hits);
        s_sight.calls++; s_sight.some += g.n > 0;
        if ((memcmp(&m, &again, sizeof m) || !sameParts(g, m, length)) && s_sight.differ++ < 6) { printf("  sight %g %g %g to %g %g %g region %d limit %d\n", a[0], a[1], a[2], b[0], b[1], b[2], region, limit); print("game", g); print("PC", m); print("again", again); }
        s_next = mark;
    }
}
/* one who looks at another, both moving; his answer may be old only between two of his updates and while neither has moved far */
static void sightsKept(int rounds)
{
    s_clock = 1;
    const Addr mark = s_next, filter = room(32), hits = room(32 * 34);
    for (int q = 0; q < rounds; q++) {
        float a[4], b[4];
        fromTo(a, b);
        if (!isfinite(a[0] + a[1] + a[2] + b[0] + b[1] + b[2])) continue;
        const Addr e = s_entities[rnd() % s_entities.size()];
        ppu_context c = base();
        c.gpr[3] = filter; c.gpr[4] = e;
        s_hooks[0x00269774](&c, func_00269774);
        const int32_t region = (int32_t)(rnd() % s_regions);
        static uint32_t serial = 100;
        s_tier = (int)(rnd() % 4);
        s_serial = oneIn(8) ? 0 : ++serial;
        const Free before = look(true, a, b, region, filter, 1, hits);
        if (!sameParts(look(false, a, b, region, filter, 1, hits), before, 1)) s_sightKept.differ++;  /* his update: asked anew */
        w32(kTicks, load32(kTicks) + 24);
        const float far = oneIn(2) ? 14.0f : 60.0f, dx = in(-far, far), dy = in(-far, far);
        const bool he = oneIn(2);
        (he ? a : b)[0] += dx; (he ? a : b)[1] += dy;
        if (oneIn(6)) s_serial = s_serial ? ++serial : 0;
        const uint64_t kept = game::space::g_n.sightsKept;
        const Free now = look(false, a, b, region, filter, 1, hits), pc = look(true, a, b, region, filter, 1, hits);
        const bool wasKept = game::space::g_n.sightsKept != kept;
        s_sightKept.calls++; s_sightKept.some += wasKept;
        if (wasKept ? (memcmp(&pc, &before, sizeof pc) || s_tier == 0 || !s_serial || hypotf(dx, dy) > 25.1f) : !sameParts(now, pc, hypotf(b[0] - a[0], b[1] - a[1]))) s_sightKept.differ++;
        if (wasKept) { s_serial = ++serial; if (!sameParts(now, look(true, a, b, region, filter, 1, hits), hypotf(b[0] - a[0], b[1] - a[1]))) s_sightKept.differ++; }
        w32(kTicks, load32(kTicks) + 200);
    }
    s_clock = 0;
    s_next = mark;
}
static void queries()
{
    nav();
    askers();
    whoAsks(200);
    standing(2500);
    ways(2000);
    sights(3000);
    sightsKept(400);
}
static void queriesReport()
{
    report(s_who, "an entity");
    report(s_under, "on a mesh");
    report(s_path, "on a bend");
    report(s_way, "in another's space");
    report(s_sweep, "not simply all of it");
    report(s_walk, "not simply all of it");
    report(s_sight, "something free");
    report(s_sightKept, "answers kept");
    printf("  %u put out of a thing (%u outlines made, %u looks for ground along one, %u closed ones; %u slivers whose height is not a number in the game; %u with two sides as near); %u paths with two points as near; %u parts without a piece; %u ways along a side the game gives no number for, %u it goes on with that\n", s_outOfThings, s_outlines, s_lands, s_origin, s_slivers, s_tiesUnder, s_ties, s_stale, s_noNumber, s_alongOther);
    if (s_tiesUnder > s_under.calls / 10000 + 1 || s_placesAtZero > s_places.calls / 100 || s_stale > s_walk.calls / 50 || s_noNumber + s_alongOther > s_walk.calls / 500) s_bad++;
    const game::space::Counts& n = game::space::g_n;
    printf("  %u rounds of places in which the game put somebody at 0, 0 (every side of the thing he is in is closed) or at no number (slivers)\n", s_placesAtZero);
    printf("  edges measured %llu, passed over %llu; bends %llu, passed over %llu\n", (unsigned long long)n.edges, (unsigned long long)n.edgesSkipped, (unsigned long long)n.bends, (unsigned long long)n.bendsSkipped);
    if (!s_outOfThings || !s_lands || !s_outlines) s_bad++;
}
