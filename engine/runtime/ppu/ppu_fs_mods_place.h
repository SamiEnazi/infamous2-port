/* ppu_fs_mods_place.h -- included by ppu_fs_mods.h (namespace gmods): live mods that patch packed files ("xpps_patches"
 * with _offset_: models, characters), switched at once and at their exact place.
 *
 * Why not the window search (live_pass)? It writes each window where its bytes are found, over a few frames, from a worker.
 * That is right for textures. A model is index lists, vertex streams and counts that must all change in the same frame, and
 * it holds pointers, which the game has turned into addresses: those bytes are in no file. So here:
 *
 *  - the place is read from the game: its table of loaded packed files (the pool object 0xA780C8: elements of 0x98 bytes:
 *    +0x00 the PACK header, +0x80 state (3 = loaded), +0x84 the name (2 bytes, then text), +0x88 the chunk table: +0x18
 *    chunks, +0x1C how many; a chunk, 0x1C bytes: type, size, offset in the file, address). A place is checked every frame
 *    and forgotten when the game frees the file;
 *  - every choice of the mod's drop-down is built when the game starts and kept in RAM; pointers are stored with their kind
 *    (the file's own link lists) and resolved once for a place. A switch reads no disk and builds nothing;
 *  - a switch is done on the game's main thread between two frames (g_ps3_frame_point: the world loader's slice, 0xB1388),
 *    after the RSX has passed the last frame's reference: the geometry jobs fill the holes of the command stream, so when the
 *    stream is through, no job and no draw reads the old model. Only a frame with a switch waits;
 *  - all or nothing: every byte to be replaced must hold what it should, in every loaded file of the mod, else nothing is
 *    written and the menu says why;
 *  - what was made from the bytes follows: write tracking (textures, vertex and index buffers), the owned meshes of GPU
 *    skinning (g_rsx_pcr_mesh_gen), the city's meshes on the graphics card (pc_city_src_bytes) and the texture descriptors
 *    the game copied into its material slots.
 *
 * Checked 2026-12-14 on memory dumps of the running game: the bytes this computes for cole_gold_amp.xpps are the ones the
 * game has after loading the same mod as a file; the only other difference were those material slots.
 * No such mod: g_ps3_frame_point stays NULL. Log lines start "[mods] place:". */

struct PlRun { uint32_t off, len, at; };          /* bytes [off, off + len) of the file's data; at: where they are in PlVar */
struct PlRel { uint32_t at; int gpu; };           /* a pointer in the runs; gpu: an offset in video memory, not an address */
struct PlTexObj {                                 /* a texture object whose descriptor changes */
    uint32_t off;
    std::vector<std::array<uint32_t, 9>> d;       /* its 9 words per variant (file values) */
    std::vector<uint32_t> copies;                 /* where the game has copied it (data offsets) */
};
struct PlVar { Bytes raw, put; };                 /* as in the file; as in memory at the place */
struct PlChunk { uint32_t size, off, base; };
struct PlFile {
    std::string name;                             /* as the game names it: cole_default.xpp */
    std::vector<PlChunk> ch;
    std::vector<PlRun> runs;
    std::vector<PlRel> rel;
    std::vector<PlTexObj> tex;
    std::vector<uint32_t> parts;                  /* model parts (their records) whose material pointer (+8) changes */
    std::vector<PlVar> v;                         /* 0: the game's own */
    /* the place (main thread) */
    uint32_t slot = 0, name_ea = 0, table = 0;
    int cur = -1;                                 /* the variant that is there; -1: no place */
    bool strange = false;                         /* loaded, but not with the game's own bytes */
};
struct PlMod {
    std::string folder, key, name;
    std::vector<std::string> names;               /* the drop-down's options; variant i + 1 */
    std::vector<PlFile> files;
    std::vector<int> same;                        /* per variant: the first one with the same bytes ("Cole": 0, nothing to do) */
    std::string err;
    bool built = false, building = false, dying = false;
    int want = 0;                                 /* a variant; 0: off */
    int refused = -1, tries = 0;                  /* the variant that could not be put in */
    int scan = 0;                                 /* the rows of `parts` (pl_rows): 0 not looked for, 1 being looked for, 2 found */
    bool after = false;                           /* ... looked for once more after a switch (one made in between) */
    std::vector<uint32_t> rows;
    std::string why;
};
static struct {
    std::mutex mx;                                /* the main thread only tries it: it never waits for the worker */
    std::vector<std::shared_ptr<PlMod>> mods;
} pl;

/* Which of the mod's variants is chosen (1..); one without a drop-down has one. */
static int pl_choice(const Mod& m)
{
    if (m.variants.empty()) return 1;
    const std::set<std::string> ids = picked_ids(m);
    for (size_t i = 0; i < m.variants.size(); i++) if (ids.count(lower(m.variants[i]))) return (int)i + 1;
    return 1;
}

/* The mod with option `id` picked (its parts read). */
static Mod pl_variant(const Mod& m, const std::string& id)
{
    Mod x = m;
    x.have_pick = true;
    x.pick.assign(1, id);
    read_parts(x);
    return x;
}

/* scan(): whether m is switched here, and the stamp of all its options' files. */
static void pl_scan(Mod& m)
{
    m.placed = false; m.variants.clear(); m.vstamp = 1469598103934665603ull;
    if (!m.live || !m.for_game || !m.levels.empty() || m.dark || !m.scripts.empty() || !m.err.empty()) return;
    bool one = !m.modules.empty() && m.modules.size() <= 16;      /* one drop-down and nothing else: every choice is prepared */
    for (const Module& x : m.modules) if (!x.dropdown || !ieq(x.group_id, m.modules[0].group_id)) one = false;
    if (!one) { m.placed = !m.xp.empty(); return; }
    for (const Module& x : m.modules) for (const std::string& p : x.paths) if (is_dir(join(join(m.path, p), "xpps_patches"))) m.placed = true;
    if (!m.placed) return;
    for (const Module& x : m.modules) {
        const Mod v = pl_variant(m, x.id);
        if (!v.err.empty()) { m.err = x.name + ": " + v.err; m.placed = false; m.variants.clear(); return; }
        m.variants.push_back(x.id);
        m.vstamp = (m.vstamp ^ v.stamp) * 1099511628211ull;
    }
}

/* All its options have one key: a choice is no new build. */
static std::string pl_key(const Mod& m)
{
    if (m.variants.empty()) return mod_key(m);
    char b[32];
    snprintf(b, sizeof b, "|%016llx", (unsigned long long)m.vstamp);
    return lower(m.folder) + b;
}

/* The file's pointers (its ILNK blocks; lf: offset and size of each packed file that holds links): data offset ->
 * 1: an address, 2: an offset in video memory. */
static void pl_links(const Bytes& d, uint32_t dof, const std::vector<uint32_t>& lf, std::unordered_map<uint32_t, int>& out)
{
    for (size_t k = 0; k + 1 < lf.size(); k += 2) {
        size_t p = (size_t)dof + lf[k];
        const size_t end = (std::min)(d.size(), p + lf[k + 1]);
        while (p + 8 <= end && memcmp(&d[p], "END ", 4)) {
            const size_t q = p + 8, sz = be32(&d[p + 4]);
            if (q + sz > end) break;
            if (!memcmp(&d[p], "ILNK", 4) && sz >= 4) {
                const uint32_t ns = be32(&d[q]);
                size_t t = q + 4 + 8 * (size_t)ns;
                for (uint32_t s = 0; s < ns && t <= q + sz; s++) {
                    const int bit = be32(&d[q + 4 + 8 * (size_t)s]) == 0 ? 1 : 2;
                    const uint32_t nt = be32(&d[q + 8 + 8 * (size_t)s]);
                    if (t + 2 * (size_t)nt > q + sz) break;
                    uint32_t page = 0, last = 0;
                    for (uint32_t i = 0; i < nt; i++) {
                        const uint32_t x = (uint32_t)d[t + 2 * (size_t)i] << 8 | d[t + 2 * (size_t)i + 1];
                        if (x >= 0xC000u) page = x & 0x3FFFu;
                        else if (x >= 0x8000u) { for (uint32_t r = x & 0x3FFFu; r; r--) out[4 * ++last] = bit; }
                        else { last = page << 15 | x; out[4 * last] = bit; }
                    }
                    t += 2 * (size_t)nt;
                }
            }
            p = q + sz;
        }
    }
}

static bool pl_build_file(const std::string& t, const std::vector<Mod>& vm, Arcs& arcs, PlFile& f, std::string& err)
{
    static const char* const kRestart = ", which needs a restart: take \"live\" out of its mod.json";
    std::vector<Bytes> fb(1);
    std::string from;
    if (!arcs.get(t, fb[0], from, err)) return false;
    XpLayout L;
    if (!xp_layout(fb[0], L, err)) { err = t + ": " + err; return false; }
    for (const Mod& x : vm) {
        std::vector<const Tex*> tl;
        std::vector<const Xp*> xl;
        for (const Tex& q : x.tex) if (q.target == t) tl.push_back(&q);
        for (const Xp& q : x.xp) if (q.target == t) xl.push_back(&q);
        Bytes n;
        if (tl.empty() && xl.empty()) n = fb[0];
        else {
            std::string path;
            if (!build(t, nullptr, tl, xl, arcs, path, err, false, &n)) return false;
            if (n.size() != fb[0].size()) { err = t + ": a live mod must not change the file's size"; return false; }
        }
        fb.push_back(std::move(n));
    }
    const Bytes& g0 = fb[0];
    const uint32_t dof = L.data_off, tab = be32(&g0[24]), nc = be32(&g0[tab + 4]);
    std::vector<uint32_t> lf;
    std::vector<char> links;
    for (uint32_t i = 0; i < nc; i++) {
        const uint8_t* r = &g0[tab + 24 + 28 * (size_t)i];
        f.ch.push_back({ be32(r + 4), be32(r + 8), 0 });
        links.push_back(be32(r) == 0xFF02u);             /* read once by the loader, not kept */
        if (links.back())
            for (uint64_t k = be32(r + 20); k < (uint64_t)be32(r + 20) + be32(r + 24) && k < L.files.size(); k++) {
                lf.push_back(L.files[(size_t)k].off); lf.push_back(L.files[(size_t)k].size);
            }
    }
    std::unordered_map<uint32_t, int> link;
    pl_links(g0, dof, lf, link);
    auto differs = [&](size_t a, size_t n) { for (size_t i = 1; i < fb.size(); i++) if (memcmp(&g0[a], &fb[i][a], n)) return true; return false; };
    if (dof > g0.size() || differs(0, dof)) { err = t + ": it changes the file's tables" + kRestart; return false; }
    f.v.resize(fb.size());
    for (uint32_t c = 0; c < nc; c++) {
        const size_t a0 = (size_t)dof + f.ch[c].off, a1 = a0 + f.ch[c].size;
        if (a1 > g0.size() || (f.ch[c].off & 3)) { err = t + ": a chunk lies outside the file"; return false; }
        if (links[c]) {
            if (differs(a0, a1 - a0)) { err = t + ": it changes the file's links" + kRestart; return false; }
            continue;
        }
        for (size_t a = a0; a + 4 <= a1; ) {
            if (a + 4096 <= a1 && !differs(a, 4096)) { a += 4096; continue; }
            if (!differs(a, 4)) { a += 4; continue; }
            size_t e = a + 4;
            while (e + 4 <= a1 && differs(e, 4)) e += 4;
            const uint32_t at = (uint32_t)f.v[0].raw.size();
            f.runs.push_back({ (uint32_t)(a - dof), (uint32_t)(e - a), at });
            for (size_t i = 0; i < fb.size(); i++) f.v[i].raw.insert(f.v[i].raw.end(), fb[i].begin() + (ptrdiff_t)a, fb[i].begin() + (ptrdiff_t)e);
            for (size_t q = a; q < e; q += 4) {
                auto it = link.find((uint32_t)(q - dof));
                if (it == link.end()) continue;
                f.rel.push_back({ at + (uint32_t)(q - a), it->second == 2 });
                bool mat = it->second == 1 && q >= a0 + 8;     /* a part's material (type word 0x1E06) */
                for (size_t i = 0; mat && i < fb.size(); i++) {
                    const uint64_t t2 = (uint64_t)dof + be32(&fb[i][q]);
                    mat = t2 + 0x30 <= fb[i].size() && be32(&fb[i][(size_t)t2]) == 0x1E06u;
                }
                if (mat) f.parts.push_back((uint32_t)(q - 8 - dof));
                if (it->second == 2 && q >= a0 + 0x20 && q + 0x24 <= a1 && be32(&g0[q - 0x10]) == 0x1E02u) {   /* a texture object: type +0x10, descriptor +0x20 */
                    PlTexObj x;
                    x.off = (uint32_t)(q - 0x20 - dof);
                    for (const Bytes& b : fb) { std::array<uint32_t, 9> w; for (size_t k = 0; k < 9; k++) w[k] = be32(&b[q + 4 * k]); x.d.push_back(w); }
                    f.tex.push_back(x);
                }
            }
            a = e;
        }
    }
    f.name = ends_i(t, ".xpps") ? t.substr(0, t.size() - 1) : t;
    for (PlVar& v : f.v) v.put = v.raw;
    return true;
}

/* The worker: the next mod that is not built (all its options), read from the archives. */
static bool pl_build_one()
{
    std::shared_ptr<PlMod> P;
    {
        std::lock_guard<std::mutex> lk(pl.mx);
        for (auto& p : pl.mods) if (!p->built && !p->building && !p->dying) { P = p; p->building = true; break; }
    }
    if (!P) return false;
    const auto t0 = std::chrono::steady_clock::now();
    Mod m;
    bool found = false;
    {
        std::lock_guard<std::mutex> lk(g.mx);
        for (const Mod& x : g.list) if (x.placed && lower(x.folder) == P->folder && pl_key(x) == P->key) { m = x; found = true; break; }
    }
    std::vector<PlFile> files;
    std::string err;
    if (!found) err = "it changed while it was read";
    else {
        try {
            std::vector<Mod> vm;
            if (m.variants.empty()) vm.push_back(m);
            for (const std::string& id : m.variants) vm.push_back(pl_variant(m, id));
            std::set<std::string> targets;
            for (const Mod& x : vm) { if (err.empty()) err = x.err; targets.insert(x.targets.begin(), x.targets.end()); }
            Arcs arcs;
            for (const std::string& t : targets) {
                if (!err.empty()) break;
                PlFile f;
                if (pl_build_file(t, vm, arcs, f, err) && !f.runs.empty()) files.push_back(std::move(f));
            }
        } catch (const std::exception& e) { err = std::string("could not be read (") + e.what() + ")"; }
    }
    if (err.empty() && files.empty()) err = "its patches are the same as the game's own bytes";
    std::vector<int> same;
    for (size_t i = 0; !files.empty() && i < files[0].v.size(); i++) {
        int k = 0;
        for (bool eq = false; k < (int)i; k++) { eq = true; for (const PlFile& f : files) if (f.v[(size_t)k].raw != f.v[i].raw) eq = false; if (eq) break; }
        same.push_back(k);
    }
    size_t bytes = 0, runs = 0;
    for (const PlFile& f : files) { bytes += f.v[0].raw.size() * f.v.size() * 2; runs += f.runs.size(); }
    std::lock_guard<std::mutex> lk(pl.mx);
    P->building = false; P->built = true; P->err = err;
    P->files.swap(files);
    P->same.swap(same);
    if (!err.empty()) fprintf(stderr, "[mods] place: \"%s\" not used: %s\n", P->name.c_str(), err.c_str());
    else fprintf(stderr, "[mods] place: \"%s\" ready: %zu choice(s), %zu file(s), %zu run(s) of bytes, %zu MB kept (%.0f ms)\n", P->name.c_str(),
                 P->names.empty() ? (size_t)1 : P->names.size(), P->files.size(), runs, bytes >> 20,
                 std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    return true;
}

/* ---- the main thread, between two frames ------------------------------------------------------------------------- */

static inline uint32_t pl_r32(uint32_t ea) { return ea >= 0x10000u && ea < 0xCFFFFFFCu ? be32(vm_base + ea) : 0u; }
static inline bool pl_ok(uint32_t ea, uint32_t n)   /* main memory the game allocates from, or video memory */
{
    return (ea >= 0x30000000u && ea < 0x50000000u && n <= 0x50000000u - ea) || (ea >= 0xC0000000u && ea < 0xD0000000u && n <= 0xD0000000u - ea);
}

static const uint32_t kPlPool = 0x00A780C8u, kPlElem = 0x98u, kPlPack = 0x5041434Bu;

static uint32_t pl_ea(const PlFile& f, uint32_t off)
{
    for (const PlChunk& c : f.ch) if (off >= c.off && off - c.off < c.size && c.base) return c.base + (off - c.off);
    return 0;
}
/* a pointer's value in memory, as the game's loader makes it; 0: none. For the RSX: the offset in video memory, or bit 31 and
 * the offset in the main memory it sees (some outfits keep vertices there). */
static uint32_t pl_val(const PlFile& f, uint32_t v, int gpu)
{
    const uint32_t ea = pl_ea(f, v);
    if (!gpu || !ea) return ea;
    if (ea >= 0xC0000000u) return ea - 0xC0000000u;
    const uint32_t io = cellGcm_ea_to_io(ea);
    return io < 0x80000000u ? io | 0x80000000u : 0u;
}

static bool pl_holds(const PlFile& f, int v)
{
    for (const PlRun& r : f.runs) if (memcmp(vm_base + pl_ea(f, r.off), &f.v[(size_t)v].put[r.at], r.len)) return false;
    return true;
}
static bool pl_still(const PlFile& f)
{
    if (pl_r32(f.slot) != kPlPack || pl_r32(f.slot + 0x80) != 3u || pl_r32(f.slot + 0x84) != f.name_ea || pl_r32(f.slot + 0x88) != f.table) return false;
    return lang_ieq_n((const char*)vm_base + f.name_ea + 2, f.name.c_str(), f.name.size() + 1);   /* (an outfit change: another file, the same slot, name buffer and place) */
}
/* The entry of a file whose memory another one has got can stay in the table (an outfit change: seen live): the one whose bytes
 * are there has the place. */
static bool pl_taken(const PlFile& f)
{
    if (f.strange)
        for (auto& p : pl.mods) for (const PlFile& o : p->files) if (&o != &f && o.slot && !o.strange && o.ch[0].base == f.ch[0].base && !ieq(o.name, f.name)) return true;
    return false;
}
static void pl_which(PlFile& f)   /* which variant the place holds */
{
    f.cur = -1;
    for (size_t i = 0; i < f.v.size() && f.cur < 0; i++) if (pl_holds(f, (int)i)) f.cur = (int)i;
    f.strange = f.cur < 0;
}

/* For the log: the first places that hold something else than the game's own bytes. */
static void pl_say_other(const PlFile& f)
{
    int n = 0;
    for (const PlRun& r : f.runs)
        for (uint32_t k = 0; k < r.len; k += 4) {
            const uint8_t* p = vm_base + pl_ea(f, r.off + k);
            if (!memcmp(p, &f.v[0].put[r.at + k], 4)) continue;
            if (n++ < 4) fprintf(stderr, "[mods] place:   data offset %X: %08X, the file has %08X\n", r.off + k, be32(p), be32(&f.v[0].put[r.at + k]));
        }
    fprintf(stderr, "[mods] place:   %d words of %zu are not the game's own\n", n, f.v[0].put.size() / 4);
}

static bool pl_take(PlFile& f, uint32_t slot)
{
    const uint32_t T = pl_r32(slot + 0x88);
    if (!pl_ok(T, 0x20) || pl_r32(T + 0x1C) != f.ch.size()) return false;
    uint32_t c = pl_r32(T + 0x18);
    if (!pl_ok(c, 0x1C * (uint32_t)f.ch.size())) return false;
    for (PlChunk& x : f.ch) {
        x.base = pl_r32(c + 12);
        if (pl_r32(c + 4) != x.size || pl_r32(c + 8) != x.off || (x.base && !pl_ok(x.base, x.size))) return false;
        c += 0x1C;
    }
    for (const PlRun& r : f.runs) if (!pl_ea(f, r.off) || !pl_ea(f, r.off + r.len - 1)) return false;
    for (PlVar& v : f.v) for (const PlRel& r : f.rel) put_be32(&v.put[r.at], pl_val(f, be32(&v.raw[r.at]), r.gpu));
    f.slot = slot; f.table = T; f.name_ea = pl_r32(slot + 0x84);
    for (PlTexObj& x : f.tex) x.copies.clear();
    pl_which(f);
    if (pl_taken(f)) { f.slot = 0; f.cur = -1; f.strange = false; return false; }
    if (!f.strange) for (auto& p : pl.mods) for (PlFile& o : p->files) if (&o != &f && o.slot && !o.strange && o.ch[0].base == f.ch[0].base && !ieq(o.name, f.name)) {
        pl_which(o);
        if (o.strange) { o.slot = 0; o.cur = -1; o.strange = false; fprintf(stderr, "[mods] place: %s has given its place away\n", o.name.c_str()); }
    }
    return true;
}

/* The game's loaded files, for the mods' files without a place. all: every entry; else those that changed since the last look. */
static void pl_find(bool all)
{
    static std::vector<std::array<uint32_t, 3>> last;
    size_t at = 0;
    const uint32_t count = (std::min)(pl_r32(kPlPool), (uint32_t)4096);
    if (pl_r32(kPlPool + 0x14) != kPlElem) return;         /* (not made yet) */
    int blocks = 0;
    for (uint32_t b = pl_r32(kPlPool + 0x20); pl_ok(b, 16) && blocks < 16; b = pl_r32(b + 4), blocks++) {
        const uint32_t e0 = pl_r32(b);
        if (!pl_ok(e0, count * kPlElem)) break;
        for (uint32_t e = e0; e < e0 + count * kPlElem; e += kPlElem) {
            const uint32_t nm = pl_r32(e + 0x84);
            const std::array<uint32_t, 3> now = { { pl_r32(e + 0x80), nm, pl_r32(e + 0x88) } };
            if (at == last.size()) last.push_back({ { 0u, 0u, 0u } });
            const bool same = last[at] == now;
            last[at++] = now;
            if ((same && !all) || now[0] != 3u || pl_r32(e) != kPlPack) continue;
            if (nm < 0x10000u || nm >= 0x50000000u) continue;
            const char* s = (const char*)vm_base + nm + 2;
            for (auto& p : pl.mods)
                for (PlFile& f : p->files) {
                    if (f.slot || !lang_ieq_n(s, f.name.c_str(), f.name.size() + 1)) continue;
                    if (!pl_take(f, e)) continue;
                    p->refused = -1; p->tries = 0;
                    fprintf(stderr, "[mods] place: %s is loaded at 0x%08X (%s)\n", f.name.c_str(), f.ch[0].base,
                            f.strange ? "its bytes are not the game's own" : f.cur ? "a choice of the mod is in it" : "the game's own");
                    if (f.strange) pl_say_other(f);
                }
        }
    }
}

/* The game's copies of the texture objects' descriptors in the file's material slots, found while its own bytes are there. */
static void pl_copies(PlFile& f)
{
    std::vector<std::array<uint32_t, 3>> k;
    for (PlTexObj& x : f.tex) { x.copies.clear(); k.push_back({ { pl_val(f, x.d[0][0], 1), x.d[0][1], x.d[0][6] } }); }
    if (k.empty()) return;
    for (const PlChunk& c : f.ch) {
        if (!c.base || c.base >= 0xC0000000u) continue;
        const uint8_t* m = vm_base + c.base;
        for (uint32_t a = 0; a + 36 <= c.size; a += 4) {
            const uint32_t w = be32(m + a);
            for (size_t i = 0; i < k.size(); i++)
                if (w == k[i][0] && be32(m + a + 4) == k[i][1] && be32(m + a + 24) == k[i][2] && c.off + a != f.tex[i].off + 0x20) f.tex[i].copies.push_back(c.off + a);
        }
    }
}

static void pl_put(PlFile& f, int w)
{
    void (*const io)(uint32_t, uint32_t, int) = g_vm_host_io_hook;
    const PlVar& v = f.v[(size_t)w];
    for (size_t i = 0; i < f.runs.size(); ) {    /* runs close together: one bracket for the write tracker */
        size_t j = i + 1;
        const uint32_t a = f.runs[i].off, ea = pl_ea(f, a);
        uint32_t end = a + f.runs[i].len;
        while (j < f.runs.size() && f.runs[j].off - end < 4096u && pl_ea(f, f.runs[j].off) == ea + (f.runs[j].off - a)) { end = f.runs[j].off + f.runs[j].len; j++; }
        if (io) io(ea, end - a, 0);
        for (; i < j; i++) memcpy(vm_base + pl_ea(f, f.runs[i].off), &v.put[f.runs[i].at], f.runs[i].len);
        if (io) io(ea, end - a, 1);
        pc_city_src_bytes(ea, end - a);
    }
    for (const PlTexObj& x : f.tex)
        for (uint32_t c : x.copies) {
            uint8_t* p = vm_base + pl_ea(f, c);
            const std::array<uint32_t, 9>&was = x.d[(size_t)f.cur], &now = x.d[(size_t)w];
            for (size_t k = 0; k < 9; k++) {     /* a slot's own sampler bits (words 2 to 5) stay */
                const uint32_t o = k ? was[k] : pl_val(f, was[0], 1), n = k ? now[k] : pl_val(f, now[0], 1);
                if (o != n && be32(p + 4 * k) == o) put_be32(p + 4 * k, n);
            }
        }
    f.cur = w;
}

/* ---- the parts' rows in the characters that are there -------------------------------------------------------------
 * Every object in the world has a render object (0x138D34): model +0x30, its owner +0x50, rows +0x54 = +0xA0, 16 bytes a part:
 * { key, the part's record (low 4 bits: flags), .., the material to draw with }. The game fills them when the object is made
 * (0x138B9C: [material + 0x20]) and, for the player, puts the karma look's materials in (0x153F9C / 0x326158 / 0x1385D8). A
 * switch that gives a part another material must change these rows too: the old one's vertex layout and textures would be
 * used with the new vertices. They are looked for by a thread of their own, by the records' addresses (a switch waits for it,
 * the game does not), checked and written on the main thread with the model's bytes. */
static bool pl_peek(uint32_t ea, uint8_t* to, size_t n)   /* memory that may not be there */
{
#ifdef _WIN32
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), vm_base + ea, to, n, &got) && got == n;
#elif defined(__linux__)
    struct iovec l = { to, n }, r = { vm_base + ea, n };
    return process_vm_readv(getpid(), &l, 1, &r, 1, 0) == (ssize_t)n;
#else
    (void)ea; (void)to; (void)n;
    return false;
#endif
}

static void pl_rows(std::shared_ptr<PlMod> P, std::vector<uint32_t> recs)
{
    std::sort(recs.begin(), recs.end());
    const uint32_t lo = recs.front(), hi = recs.back() - lo;
    std::vector<uint32_t> rows;
    std::vector<uint8_t> b(1u << 20);
    for (uint32_t ea = 0x30000000u; ea < 0x50000000u; ) {
        uint32_t end = ea + (uint32_t)b.size();
#ifdef _WIN32
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery(vm_base + ea, &mbi, sizeof mbi)) break;
        const uint64_t re = (uint64_t)((uint8_t*)mbi.BaseAddress - vm_base) + mbi.RegionSize;
        if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS))) { if (re >= 0x50000000u) break; ea = (uint32_t)re; continue; }
        if (re < end) end = (uint32_t)re;
#endif
        size_t step = end - ea;
        bool ok = pl_peek(ea, b.data(), step);
        if (!ok && step > 0x10000u) { step = 0x10000u; ok = pl_peek(ea, b.data(), step); }
        for (size_t p = 0; ok && p + 16 <= step; p += 16) {
            const uint32_t w = be32(&b[p + 4]) & ~15u;
            if (w - lo <= hi && std::binary_search(recs.begin(), recs.end(), w) && be32(&b[p + 12])) rows.push_back(ea + (uint32_t)p);
        }
        ea += (uint32_t)step;
    }
    std::lock_guard<std::mutex> lk(pl.mx);
    P->rows.swap(rows);
    P->scan = 2;
}

static void pl_ask(const std::shared_ptr<PlMod>& P)
{
    std::vector<uint32_t> recs;
    for (const PlFile& f : P->files) if (f.slot) for (uint32_t r : f.parts) recs.push_back(pl_ea(f, r));
    P->rows.clear();
    if (recs.empty()) { P->scan = 2; return; }
    P->scan = 1;
    try { std::thread(pl_rows, P, std::move(recs)).detach(); } catch (const std::exception&) { P->scan = 2; }
}

/* The render object a row is part of; 0: this is no row. */
static uint32_t pl_row_owner(uint32_t row)
{
    for (uint32_t k = 0, t = row; k < 4096u; k++, t -= 16) {
        if (!pl_ok(t - 0xA0u, 0xA0u + 16u)) return 0;
        if (pl_r32(t - 0xA0u + 0x54u) != t) continue;
        const uint32_t mdl = pl_r32(t - 0xA0u + 0x30u);
        return pl_ok(mdl, 8) && pl_r32(mdl + 4) > k && pl_r32(mdl + 4) <= 4096u ? t - 0xA0u : 0u;
    }
    return 0;
}

static uint32_t pl_shader(uint32_t mat) { return pl_r32(pl_r32(mat + 0x18) + 0x10); }

/* The material a row must have for its part's: the game's two steps. *player: the owner has karma looks. */
static uint32_t pl_row_mat(uint32_t ro, uint32_t mat, bool* player)
{
    const uint32_t own = pl_r32(ro + 0x50), s = own + 9808u;
    *player = false;
    if (pl_ok(own, 0x3000u) && pl_r32(s + 168) == own) {
        const uint32_t n = pl_r32(s + 340), l = pl_r32(s + 368);                                        /* { level, material id, its new id } */
        const uint32_t t = pl_r32(pl_r32(pl_r32(pl_r32(own + 20) + 0x24)) + 0x2C), tp = pl_r32(t + 4), tn = pl_r32(t + 8);   /* { id, material } */
        if (n && n <= 1024u && pl_ok(l, 12 * n) && tn <= 4096u && pl_ok(tp, 8 * tn)) {
            *player = true;
            for (uint32_t i = n; i-- > 0; ) {              /* the last one for a material counts */
                if (pl_r32(l + 12 * i + 4) != pl_r32(mat + 0x10)) continue;
                const uint32_t id = pl_r32(l + 12 * i + 8);
                for (uint32_t k = 0; k < tn; k++) {
                    if (pl_r32(tp + 8 * k) != id) continue;
                    const uint32_t m = pl_r32(tp + 8 * k + 4);
                    if (pl_shader(m) == pl_shader(mat) && pl_r32(m + 0x1C) == pl_r32(mat + 0x1C)) return pl_r32(m + 0x20);
                    break;
                }
                break;
            }
        }
    }
    return pl_r32(mat + 0x20);
}

/* What the game tells the 21 drawing passes of a material when it gives it to a row (0x137D94): all but one kind do nothing
 * (0x6A4CD8), that one marks the row (0x2EEE08). */
static bool pl_row_mark(uint32_t mat)
{
    const uint32_t sh = pl_r32(mat + 0x18), by = pl_r32(sh + 0x4C) + 21 * pl_r32(mat + 0x1C), objs = pl_r32(sh + 0x5C);
    if (!pl_ok(by, 21) || !pl_ok(objs, 4)) return false;
    for (uint32_t i = 0; i < 21; i++) {
        const uint8_t c = vm_base[by + i];
        if (c != 255 && pl_r32(pl_r32(pl_r32(pl_r32(objs + 4u * c)) + 8)) == 0x002EEE08u) return true;
    }
    return false;
}

/* Writes the rows; was: what each part's material was before the switch, by its record's address (NULL: a second look, which
 * leaves what may be the game's own doing). Returns how many it changed. */
static int pl_fix_rows(PlMod& P, const std::unordered_map<uint32_t, uint32_t>* was)
{
    int n = 0;
    for (uint32_t row : P.rows) {
        const uint32_t rec = pl_r32(row + 4) & ~15u, now = pl_r32(row + 12);
        bool ours = false;
        for (const PlFile& f : P.files) if (f.slot && !f.strange) for (uint32_t r : f.parts) if (pl_ea(f, r) == rec) ours = true;
        const uint32_t ro = ours ? pl_row_owner(row) : 0, mat = pl_r32(rec + 8), old = pl_r32(now + 4);
        if (!ro || !pl_ok(mat, 0x30) || !pl_ok(old, 0x30) || pl_r32(old + 0x20) != now) continue;
        if (was) { auto it = was->find(rec); if (it == was->end() || it->second == mat) continue; }
        bool player;
        const uint32_t v = pl_row_mat(ro, mat, &player);
        if (v == now || !pl_ok(v, 8) || !pl_ok(pl_r32(v + 4), 0x30)) continue;
        if (!was && !player && pl_shader(old) == pl_shader(mat)) continue;
        put_be32(vm_base + row + 12, v);
        if (pl_row_mark(pl_r32(v + 4))) vm_base[row] |= 4u;
        vm_base[ro + 0x59] &= (uint8_t)~8u;                /* its box is measured again (0x138974) */
        n++;
    }
    return n;
}

/* The RSX has passed the last frame: its number is [[0x9A1EB0] + 64], the reference register [[0x9A35F4]] + 8 (end_frame). */
static bool pl_rsx_through(double limit_ms, double& waited)
{
    const uint32_t fr = pl_r32(0x009A1EB0u), q = pl_r32(pl_r32(0x009A35F4u));
    const auto t0 = std::chrono::steady_clock::now();
    waited = 0;
    if (!fr || !q) return false;
    const uint32_t n = pl_r32(fr + 64u);
    for (unsigned i = 0; (int32_t)(__builtin_bswap32(__atomic_load_n((const uint32_t*)(vm_base + q + 8u), __ATOMIC_ACQUIRE)) - n) < 0; i++) {
        cellGcm_ref_on_sleep();
        if (i < 2000) std::this_thread::yield(); else std::this_thread::sleep_for(std::chrono::microseconds(200));
        waited = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        if (waited > limit_ms) return false;
    }
    return true;
}

static void pl_frame_body()
{
    static uint64_t reads = ~0ull;
    static uint32_t frames;
    const bool look = (++frames & 31u) == 0;
    for (auto& p : pl.mods)
        for (PlFile& f : p->files) {
            if (!f.slot) continue;
            if (!pl_still(f) || pl_taken(f)) {
                fprintf(stderr, "[mods] place: %s is gone from memory\n", f.name.c_str());
                f.slot = 0; f.cur = -1; f.strange = false; reads = ~0ull;
                p->refused = -1;
                continue;
            }
            /* the same place may hold a fresh copy (freed and loaded again between two looks) */
            const PlRun& r = f.runs[0];
            if (f.strange ? look : memcmp(vm_base + pl_ea(f, r.off), &f.v[(size_t)f.cur].put[r.at], (std::min)(r.len, (uint32_t)64)) != 0) {
                const int was = f.cur;
                pl_which(f);
                if (f.cur != was) p->refused = -1;
                if (f.strange && was >= 0) fprintf(stderr, "[mods] place: %s has other bytes now\n", f.name.c_str());
            }
        }
    const uint64_t rd = g_live_reads.load(std::memory_order_relaxed);
    static size_t known;                          /* a mod has come: every entry */
    const bool all = look || reads == ~0ull || known != pl.mods.size();
    if (all || rd != reads || (frames & 7u) == 0) { reads = rd; known = pl.mods.size(); pl_find(all); }
    for (size_t mi = 0; mi < pl.mods.size(); mi++) {
        PlMod& P = *pl.mods[mi];
        const int want = P.dying || !P.err.empty() || (size_t)P.want >= P.same.size() ? 0 : P.same[(size_t)P.want];
        bool need = false, strange = false, older = false;
        for (const PlFile& f : P.files) if (f.slot) { if (f.strange) strange = true; else if (f.cur != want) need = true; }
        if (P.dying && (!need || P.refused == 0)) { pl.mods.erase(pl.mods.begin() + (ptrdiff_t)mi); mi--; continue; }
        for (size_t k = 0; k < mi; k++) if (pl.mods[k]->folder == P.folder) older = true;   /* an old build of the mod goes out first */
        if (P.after && P.scan == 2) {
            P.after = false; P.scan = 0;
            const int n = pl_fix_rows(P, nullptr);
            if (n) fprintf(stderr, "[mods] place: \"%s\": %d part(s) of an object made meanwhile\n", P.name.c_str(), n);
        }
        if (P.refused == want || older) continue;
        if (strange && want) { P.refused = want; P.why = "another mod changes the same file, or the game has changed it"; continue; }
        if (!need) continue;
        if (P.scan != 2) { if (!P.scan) pl_ask(pl.mods[mi]); continue; }
        const auto t0 = std::chrono::steady_clock::now();
        double waited;
        if (!pl_rsx_through(100.0, waited)) {
            if (++P.tries >= 5) { P.refused = want; P.tries = 0; P.scan = 0; P.why = "the drawing did not come to a stop"; }
            fprintf(stderr, "[mods] place: the RSX was still busy after %.0f ms: %s\n", waited, P.refused == want ? "given up" : "again at the next frame");
            continue;
        }
        bool ok = true;
        for (PlFile& f : P.files) if (f.slot && !f.strange && !pl_holds(f, f.cur)) { pl_which(f); if (f.strange) ok = false; }
        if (!ok) {
            P.refused = want; P.scan = 0; P.why = "the game has changed the model's bytes";
            fprintf(stderr, "[mods] place: \"%s\" not switched, nothing written: %s\n", P.name.c_str(), P.why.c_str());
            continue;
        }
        size_t bytes = 0, copies = 0;
        int from = want;
        std::unordered_map<uint32_t, uint32_t> was;
        for (const PlFile& f : P.files) if (f.slot && !f.strange) for (uint32_t r : f.parts) was[pl_ea(f, r)] = pl_r32(pl_ea(f, r) + 8);
        for (PlFile& f : P.files) {
            if (!f.slot || f.strange || f.cur == want) continue;
            from = f.cur;
            if (!f.cur) pl_copies(f);
            for (const PlTexObj& x : f.tex) copies += x.copies.size();
            bytes += f.v[0].put.size();
            pl_put(f, want);
        }
        const int rows = pl_fix_rows(P, &was);
        P.after = !was.empty(); P.scan = 0;
        if (P.after) pl_ask(pl.mods[mi]);
        __atomic_fetch_add(&g_rsx_pcr_mesh_gen, 1u, __ATOMIC_SEQ_CST);
        pc_city_src_bytes(0, 0);
        P.tries = 0; P.refused = -1;
        auto nm = [&](int v) { return v <= 0 ? std::string("the game's own") : (size_t)v <= P.names.size() ? P.names[(size_t)v - 1] : P.name; };
        fprintf(stderr, "[mods] place: \"%s\": %s -> %s: %zu KB, %zu texture slot(s), %d part(s) with another material, %.2f ms (%.2f of it until the last frame was drawn)\n",
                P.name.c_str(), nm(from).c_str(), nm(want).c_str(), bytes >> 10, copies, rows,
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), waited);
    }
}

static void pl_frame()
{
    std::unique_lock<std::mutex> lk(pl.mx, std::try_to_lock);
    if (lk.owns_lock() && vm_base) pl_frame_body();
}

/* With g.mx held: what each placed mod should be now (from live_sync_locked). */
static void pl_sync_locked()
{
    std::lock_guard<std::mutex> lk(pl.mx);
    const bool use = use_next();
    std::set<PlMod*> present;
    for (const Mod& m : g.list) {
        if (!m.placed) continue;
        const std::string f = lower(m.folder), key = pl_key(m);
        std::shared_ptr<PlMod> P;
        for (auto& p : pl.mods) if (p->folder == f && p->key == key && !p->dying) P = p;
        if (!P) {
            P = std::make_shared<PlMod>();
            P->folder = f; P->key = key;
            for (const std::string& id : m.variants) for (const Module& x : m.modules) if (x.id == id) P->names.push_back(x.name);
            pl.mods.push_back(P);
        }
        present.insert(P.get());
        P->name = m.name;
        const int want = m.on && use && m.for_game && m.err.empty() ? pl_choice(m) : 0;
        if (want != P->want) { P->want = want; P->refused = -1; P->tries = 0; }
    }
    for (auto& p : pl.mods) if (!present.count(p.get())) p->dying = true;
    if (!pl.mods.empty()) __atomic_store_n(&g_ps3_frame_point, &pl_frame, __ATOMIC_RELEASE);
}

/* With g.mx held: the menu's line. */
static std::string pl_status_locked(const Mod& m)
{
    if (!use_next()) return "Not used: mods are off";
    std::lock_guard<std::mutex> lk(pl.mx);
    const PlMod* P = nullptr;
    const std::string f = lower(m.folder), key = pl_key(m);
    for (auto& p : pl.mods) if (p->folder == f && !p->dying && p->key == key) P = p.get();
    if (P && !P->err.empty()) return "Not used: " + P->err;
    if (P && P->refused >= 0) return "Not changed yet: " + P->why + ". Restart to apply";
    if (!m.on) return "Off. It changes the game at once, no restart";
    if (!P || !P->built) return "On: getting ready (a few seconds after the game starts)";
    bool here = false;
    for (const PlFile& x : P->files) if (x.slot) here = true;
    if (!here) return "On: waiting for the game to load what it changes";
    return "On now" + (P->names.empty() ? std::string() : ": " + P->names[(size_t)pl_choice(m) - 1]);
}
static bool pl_refused()
{
    std::lock_guard<std::mutex> lk(pl.mx);
    for (auto& p : pl.mods) if (!p->dying && p->refused >= 0) return true;
    return false;
}
