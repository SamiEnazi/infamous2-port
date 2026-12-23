/*
 * ps3recomp - a mod's scripts (mod.json "scripts") and the watch over a mod its
 * maker is working on (mod.json "dev": true). Included by ppu_fs_mods.h inside
 * namespace gmods, after struct Mod and before read_parts.
 *
 *   "scripts": ["scripts/main.lua"]   Lua text files inside the mod's folder. The
 *       script host (libs/game/inf2_script*) runs the ones of the mods that are
 *       on: ps3_game_mods_scripts. The same rules hold for a folder (read_scripts)
 *       and for a zip, before anything is unpacked (zip_check).
 *   "dev": true   the mod's files are looked at once a second while it is on
 *       (dev_stamp, dev_poll), and read again when one changed.
 */
#ifndef PPU_FS_MODS_SCRIPT_H
#define PPU_FS_MODS_SCRIPT_H

static const uint64_t kMaxScript = 1ull << 20;
static const size_t kMaxScripts = 64;

/* A script is plain text: never compiled Lua (its first byte is 0x1B), which a
 * crafted file could use to break out of the script host. */
static bool script_text_ok(const Bytes& b, std::string* why)
{
    auto no = [&](const char* w) { if (why) *why = w; return false; };
    if (b.size() > kMaxScript) return no("is bigger than 1 MB: split it into smaller scripts");
    if (!b.empty() && b[0] == 0x1B) return no("is compiled Lua, which the game never runs: use the script's own .lua text instead");
    for (uint8_t c : b) if (!c) return no("is not plain text: save it again as UTF-8 text");
    return true;
}

/* The "scripts" entries as paths inside the mod ('/'-separated). */
static bool script_list(const J& mod_json, std::vector<std::string>& out, std::string& err)
{
    out.clear();
    const J* sj = mod_json.get("scripts");
    if (!sj || sj->t == 0) return true;
    if (sj->t != 4) { err = "\"scripts\" in mod.json must be a list, like \"scripts\": [\"scripts/main.lua\"]"; return false; }
    if (sj->a.size() > kMaxScripts) { err = "mod.json names more than 64 scripts"; return false; }
    for (const J& x : sj->a) {
        std::string rel, why;
        if (x.t != 3) { err = "\"scripts\" in mod.json must hold file names in quotes, like \"scripts/main.lua\""; return false; }
        if (!safe_rel(x.s, rel, &why)) {
            err = "mod.json names the script \"" + x.s + "\": " + why + ". Use a path inside the mod, like scripts/main.lua";
            return false;
        }
        if (!ends_i(rel, ".lua")) { err = "mod.json names the script " + rel + ", which is not a .lua file"; return false; }
        if (std::find_if(out.begin(), out.end(), [&](const std::string& o) { return ieq(o, rel); }) == out.end()) out.push_back(rel);
    }
    return true;
}

/* A file's size and time, the time as fine as the disk keeps it (finfo's is in seconds). */
static bool fine_stat(const std::string& p, uint64_t& size, uint64_t& time)
{
#ifdef _WIN32
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExA(p.c_str(), GetFileExInfoStandard, &a)) return false;
    size = ((uint64_t)a.nFileSizeHigh << 32) | a.nFileSizeLow;
    time = ((uint64_t)a.ftLastWriteTime.dwHighDateTime << 32) | a.ftLastWriteTime.dwLowDateTime;
#else
    struct stat st;
    if (stat(p.c_str(), &st) != 0) return false;
    size = (uint64_t)st.st_size;
#ifdef __APPLE__
    time = (uint64_t)st.st_mtimespec.tv_sec * 1000000000ull + (uint64_t)st.st_mtimespec.tv_nsec;
#else
    time = (uint64_t)st.st_mtim.tv_sec * 1000000000ull + (uint64_t)st.st_mtim.tv_nsec;
#endif
#endif
    return true;
}

static void read_scripts(Mod& m, const J& mod_json)
{
    m.scripts.clear(); m.script_err.clear(); m.script_sig.clear();
    std::vector<std::string> rels;
    if (!script_list(mod_json, rels, m.script_err)) return;
    for (const std::string& rel : rels) {
        std::string p = m.path, why;
        for (const std::string& part : split_parts(rel)) {
            p = join(p, part);
            if (is_link(p)) { m.script_err = rel + " is reached through a junction or link: copy the file into the mod instead"; return; }
        }
        const FInfo f = finfo(p);
        if (!f.ok || f.dir) { m.script_err = "mod.json names the script " + rel + ", but the mod has no such file: add it, or correct the name"; return; }
        if (f.size > kMaxScript) { m.script_err = rel + " is bigger than 1 MB: split it into smaller scripts"; return; }
        uint64_t sz = 0, tm = 0;
        fine_stat(p, sz, tm);
        Bytes b;
        if (!read_all(p, b, 0, ~0ull, kMaxScript)) { m.script_err = rel + " cannot be read (is it open in another program?)"; return; }
        if (!script_text_ok(b, &why)) { m.script_err = rel + " " + why; return; }
        m.scripts.push_back(p);
        m.script_sig += rel + "|" + std::to_string(sz) + "|" + std::to_string(tm) + ";";
    }
}

/* What a dev mod's files are now: the name, size and time of every file of a
 * kind the game reads from a mod, in any order. Not its "source" folder (the
 * maker's pictures: modkit), dot folders, backups or links. No file is opened. */
static uint64_t dev_stamp(const std::string& dir, int depth = 0)
{
    uint64_t sum = 0;
    if (depth > 16) return sum;
    auto one = [&](const std::string& n, uint64_t size, uint64_t time) {
        uint64_t h = 1469598103934665603ull;
        for (char c : lower(join(dir, n))) { h ^= (uint8_t)c; h *= 1099511628211ull; }
        for (uint64_t v : { size, time }) for (int k = 0; k < 8; k++) { h ^= (uint8_t)(v >> (8 * k)); h *= 1099511628211ull; }
        sum += h;
    };
    auto wanted = [](const std::string& n) {
        return ends_i(n, ".dds") || ends_i(n, ".json") || ends_i(n, ".bin") || ends_i(n, ".lua") || ends_i(n, ".xpps");
    };
    auto folder_ok = [&](const std::string& n) { return n[0] != '.' && !(depth == 0 && (ieq(n, "source") || ieq(n, "backups"))); };
#ifdef _WIN32
    WIN32_FIND_DATAA fd;
    const HANDLE h = FindFirstFileA(join(dir, "*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return sum;
    do {
        const std::string n = fd.cFileName;
        if (n == "." || n == ".." || (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { if (folder_ok(n)) sum += dev_stamp(join(dir, n), depth + 1); }
        else if (wanted(n))
            one(n, ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow,
                ((uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime);
    } while (FindNextFileA(h, &fd));
    FindClose(h);
#else
    for (const std::string& n : list_dir(dir)) {
        const std::string p = join(dir, n);
        if (is_link(p)) continue;
        uint64_t sz = 0, tm = 0;
        if (is_dir(p)) { if (folder_ok(n)) sum += dev_stamp(p, depth + 1); }
        else if (wanted(n) && fine_stat(p, sz, tm)) one(n, sz, tm);
    }
#endif
    return sum;
}

static std::mutex g_dev_mx;
static std::set<std::string> g_dev_seen;   /* lower folder names of the mods that had "dev": true this session */

/* The scan: m.dev and what the files are now, before any of them is read (one
 * saved meanwhile is noticed by the next poll). A mod.json its maker broke
 * while working on it (broken) keeps the mod watched, so the next save mends it. */
static void dev_read(Mod& m, const J& mod_json, bool broken)
{
    m.dev = mod_json.yes("dev");
    std::lock_guard<std::mutex> lk(g_dev_mx);
    if (broken && g_dev_seen.count(lower(m.folder))) m.dev = true;
    if (!m.dev) return;
    g_dev_seen.insert(lower(m.folder));
    m.dev_hash = dev_stamp(m.path);
}

/* ---- what the script host runs ------------------------------------------------ */

static std::atomic<unsigned> g_script_gen{1};    /* changes when the scripts that run, or their content, do */
static std::atomic<int> g_script_mods{0};        /* mods with scripts in the list */
static std::atomic<int> g_script_use{-1};        /* "Use mods" as scripts_sync_locked last saw it */
static std::atomic<int> g_dev_on{0};             /* dev mods that are on: the worker polls only then */
static std::string g_script_sig;                 /* under g.mx */
static std::mutex g_note_mx;
static std::map<std::string, std::string> g_script_note;   /* lower folder -> the script host's line for the menu */

static bool use_next();
static std::set<std::string> picked_ids(const Mod& m);

/* With g.mx held: whether m's scripts run now. A mod that also replaces game
 * files runs them only in a session that uses those files. */
static bool scripts_run_locked(const Mod& m)
{
    if (m.scripts.empty() || !m.on || !m.for_game || !m.err.empty() || !use_next()) return false;
    if (m.targets.empty() || m.live) return true;
    auto it = g.start.find(lower(m.folder));
    return it != g.start.end() && it->second.active;
}

/* With g.mx held, after every change of the list or of a switch. */
static void list_changed_locked()
{
    g.gen++;
    std::string sig;
    int with = 0, dev = 0;
    for (const Mod& m : g.list) {
        if (!m.scripts.empty()) with++;
        if (m.dev && m.on) dev++;
        if (!scripts_run_locked(m)) continue;
        sig += lower(m.folder) + ">" + m.script_sig;
        if (!m.modules.empty()) for (const std::string& id : picked_ids(m)) sig += id + ",";   /* its options are the scripts' settings */
        sig += "\n";
    }
    g_dev_on.store(dev, std::memory_order_relaxed);
    g_script_mods.store(with, std::memory_order_relaxed);
    g_script_use.store(use_next() ? 1 : 0, std::memory_order_relaxed);
    if (sig != g_script_sig) { g_script_sig.swap(sig); g_script_gen.fetch_add(1, std::memory_order_release); }
}

/* The same text at the same address for the whole session (the script host keeps the pointers). */
static const char* interned(const std::string& s)
{
    static std::mutex mx;
    static std::set<std::string> all;
    std::lock_guard<std::mutex> lk(mx);
    return all.insert(s).first->c_str();
}

static std::string script_note(const Mod& m)
{
    if (m.scripts.empty()) return std::string();
    std::lock_guard<std::mutex> lk(g_note_mx);
    auto it = g_script_note.find(lower(m.folder));
    return it == g_script_note.end() ? std::string() : it->second;
}

#endif /* PPU_FS_MODS_SCRIPT_H */
