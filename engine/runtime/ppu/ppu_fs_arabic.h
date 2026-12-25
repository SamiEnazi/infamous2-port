/*
 * ps3recomp - Arabic as one more language of the game, made on the player's PC (included once, by ppu_fs.cpp, after
 * ppu_fs_mods.h: its archive reader and file helpers are used)
 *
 * We ship one file of our own, assets/lang/ar/game.pak: the Arabic strings and our Arabic letters (pictures), nothing of the
 * game. The game's half comes from the player's own files:
 *   - lang_english.xpps (out of the highest archive that has it) gets the Arabic strings in the place of the English ones and
 *     our letters beside the game's in its two fonts -> lang_arabic.xpps. The game's letters keep their pixels at every size
 *     level, a string without a translation stays English, ids, voice data and order stay as they are.
 *   - each <language>_text.psarc the game opens -> the same archive with the Arabic subtitle lines, times untouched.
 * Both are written once into PS3_ARABIC_DIR (else the port's folder under the user's local data) and made again when the
 * game.pak or the game file they came from changes. A failure is logged and the text stays the game's.
 *
 * The reference is work/maps/arabic/scripts/make_lang.py: `build` there gives the same bytes from the same files, `check`
 * reads a result back. What the file parts mean (addresses, lists, fonts) is written in work/maps/arabic/DRAWING.md.
 *
 * game.pak: "IF2AR003", u64 FNV-1a of all that follows, u32 size, zlib stream of (all little endian)
 *   u32 strings, each {u64 FNV-1a of the key ("lang:u_menu_powers", "bsub:v_00_intro_montage#3"), u16 length, UTF-8};
 *   two fonts (body, title), each u32 letters, each {u16 code, u16 like, u16 w, u16 h, i16 dx, i16 dy, u16 advance, u16 pairs,
 *   pairs x {u16 code read next, i16 px}, w x h bytes of coverage}; like: 0, or the letter whose picture this one uses too (no
 *   bytes then: in headings a letter with a vowel mark looks as it does without)
 */
#ifndef PPU_FS_ARABIC_H
#define PPU_FS_ARABIC_H
#ifndef ARABIC_TEST
#include "../../include/ps3emu/ps3_plain_text.h"
#include <filesystem>   /* read_symlink: libstdc++ gives only the path class without it */
#include "../../libs/video/vk_overlay_words.h"   /* the F2 menu's word list (no ImGui in it) */
#endif

namespace arab {
using gmods::Bytes;

template <class T> static inline T amin(T a, T b) { return a < b ? a : b; }      /* (windows.h takes the names min and max) */
template <class T> static inline T amax(T a, T b) { return a > b ? a : b; }
struct Fail { std::string why; };
static void need(bool ok, const char* why) { if (!ok) throw Fail{ why }; }

struct Letter { uint16_t code, like; int w, h, dx, dy, adv; std::vector<std::pair<uint16_t, int16_t>> kern; const uint8_t* px; };
struct PakData {
    Bytes raw;
    uint64_t id = 0;                                     /* FNV-1a of the shipped file: a new one makes everything anew */
    std::unordered_map<uint64_t, std::string> text;
    std::vector<Letter> face[2];
};
static uint64_t fnv(const void* p, size_t n, uint64_t h = 0xCBF29CE484222325ull)
{
    for (size_t i = 0; i < n; i++) { h ^= ((const uint8_t*)p)[i]; h *= 0x100000001B3ull; }
    return h;
}
static uint64_t fnv(const std::string& s) { return fnv(s.data(), s.size()); }

/* Is it the file we shipped, to the byte? NULL = yes, else what is wrong with it. (One changed byte always changes the sum.) */
static const char* pak_fault(const Bytes& f)
{
    if (f.size() <= 20 || memcmp(f.data(), "IF2AR", 5)) return "game.pak is not ours";
    if (memcmp(f.data() + 5, "003", 3)) return "game.pak is of another version of the port";
    uint64_t h = 0; for (int i = 0; i < 8; i++) h |= (uint64_t)f[8 + (size_t)i] << (8 * i);
    return h == fnv(f.data() + 16, f.size() - 16) ? nullptr : "game.pak is damaged";
}
static void read_pak(const Bytes& f, PakData& P)
{
    const char* bad = pak_fault(f);
    need(!bad, bad);
    const uint32_t n = (uint32_t)f[16] | (uint32_t)f[17] << 8 | (uint32_t)f[18] << 16 | (uint32_t)f[19] << 24;
    need(n < (64u << 20), "game.pak is too large");
    P.id = fnv(f.data(), f.size());
    P.raw.resize(n);
    need(stbi_zlib_decode_buffer((char*)P.raw.data(), (int)n, (const char*)f.data() + 20, (int)f.size() - 20) == (int)n, "game.pak is damaged");
    size_t at = 0;
    auto le = [&](int k) { need(at + (size_t)k <= P.raw.size(), "game.pak ends too early"); uint64_t v = 0; for (int i = 0; i < k; i++) v |= (uint64_t)P.raw[at + (size_t)i] << (8 * i); at += (size_t)k; return v; };
    for (uint32_t c = (uint32_t)le(4); c; c--) {
        const uint64_t k = le(8); const size_t l = (size_t)le(2);
        need(at + l <= P.raw.size(), "game.pak ends too early");
        P.text.emplace(k, std::string((const char*)P.raw.data() + at, l)); at += l;
    }
    for (auto& face : P.face)
        for (uint32_t c = (uint32_t)le(4); c; c--) {
            Letter g;
            g.code = (uint16_t)le(2); g.like = (uint16_t)le(2); g.w = (int)le(2); g.h = (int)le(2); g.dx = (int16_t)le(2); g.dy = (int16_t)le(2); g.adv = (int)le(2);
            for (int k = (int)le(2); k; k--) { const uint16_t q = (uint16_t)le(2); g.kern.push_back({ q, (int16_t)le(2) }); }
            const size_t bytes = g.like ? 0 : (size_t)g.w * (size_t)g.h;
            need(at + bytes <= P.raw.size(), "game.pak ends too early");
            g.px = P.raw.data() + at; at += bytes;
            face.push_back(std::move(g));
        }
}

/* ---- lang_english.xpps -> lang_arabic.xpps ---------------------------------------------------------------------------- */
static uint64_t ms_now() { return (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
static uint32_t up(uint32_t n, uint32_t k) { return (n + k - 1) / k * k; }

struct Src {                                             /* the file's data part, addresses from its start */
    const uint8_t* d; uint32_t n;
    uint32_t u32(uint32_t a) const { need(a < n && n - a >= 4, "an address outside the file"); return gmods::be32(d + a); }
    uint32_t u16(uint32_t a) const { need(a < n && n - a >= 2, "an address outside the file"); return (uint32_t)d[a] << 8 | d[a + 1]; }
    std::string str(uint32_t a) const { need(a < n, "a string outside the file"); const void* e = memchr(d + a, 0, n - a); need(e != nullptr, "a string without an end"); return std::string((const char*)d + a, (const char*)e - (const char*)(d + a)); }
};
static void p16(Bytes& b, uint32_t v) { b.push_back((uint8_t)(v >> 8)); b.push_back((uint8_t)v); }
static void p32(Bytes& b, uint32_t v) { p16(b, v >> 16); p16(b, v); }
static void set32(Bytes& b, size_t a, uint32_t v) { need(a + 4 <= b.size(), "a write outside the file"); gmods::put_be32(&b[a], v); }

/* A sorted list of addresses as 16-bit tokens: 0xC000 | page, the low 15 bits of the word number, 0x8000 | n = n more in a row. */
static std::vector<uint32_t> toks_read(const Src& s, uint32_t a, uint32_t n)
{
    std::vector<uint32_t> out; uint32_t page = 0, last = 0;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t x = s.u16(a + 2 * i);
        if (x >= 0xC000u) page = x & 0x3FFFu;
        else if (x >= 0x8000u) for (uint32_t k = x & 0x3FFFu; k; k--) out.push_back(4 * ++last);
        else out.push_back(4 * (last = page << 15 | x));
    }
    return out;
}
static std::vector<uint32_t> toks_make(const std::vector<uint32_t>& adr)
{
    std::vector<uint32_t> out; uint32_t page = ~0u;
    for (size_t i = 0; i < adr.size(); ) {
        const uint32_t w = adr[i] / 4;
        if (w >> 15 != page) { page = w >> 15; out.push_back(0xC000u | page); }
        out.push_back(w & 0x7FFFu);
        size_t j = i + 1;
        while (j < adr.size() && adr[j] == adr[j - 1] + 4 && j - i < 0x3FFFu && adr[j] / 4 >> 15 == page) j++;
        if (j - i - 1 >= 2) { out.push_back(0x8000u | (uint32_t)(j - i - 1)); i = j; } else i++;
    }
    return out;
}

struct Val { enum Kind { CUT, VIDEO, NUM } k; uint32_t a, b; };                  /* CUT: place b in new part a; VIDEO: a in the video part */
struct Cut { uint32_t lo, hi; Bytes b; };                                          /* lo..hi of the old file is written anew as b */
struct NewSet { uint32_t cut, off; Val v; };

typedef std::vector<std::pair<uint32_t, uint32_t>> Places;                       /* {byte offset in the text, what the game puts there} */
static std::string fill(const std::string& t, Places& pl)                         /* "Get {1} stunts" -> the text and its places */
{
    std::string out; Places l;
    for (size_t i = 0; i < t.size(); i++) {
        if (t[i] == '{' && i + 2 < t.size() && t[i + 2] == '}' && t[i + 1] >= '0' && t[i + 1] <= '9') {
            const size_t n = (size_t)(t[i + 1] - '0');
            if (n >= 1 && n <= pl.size()) l.push_back({ (uint32_t)out.size(), pl[n - 1].second });   /* a key can stand in two tables, and only one of them gives the value */
            i += 2;
        } else out += t[i];
    }
    need(out.size() <= 0xFFFFu, "a string over 64 KB");
    pl.swap(l);
    return out;
}

struct Img { int w = 0, h = 0; Bytes p; uint8_t* at(int x, int y) { return &p[(size_t)(y * w + x) * 4]; } };     /* 4 bytes a pixel, the letters' channel order */
static std::vector<uint32_t> swizzle(int w, int h)                                /* the place of each pixel in the file */
{
    std::vector<uint32_t> xb((size_t)w), yb((size_t)h), out((size_t)w * (size_t)h);
    int bit = 0;
    for (int i = 0; 1 << i < w || 1 << i < h; i++) {
        if (1 << i < w) { for (int x = 0; x < w; x++) xb[(size_t)x] |= (uint32_t)(x >> i & 1) << bit; bit++; }
        if (1 << i < h) { for (int y = 0; y < h; y++) yb[(size_t)y] |= (uint32_t)(y >> i & 1) << bit; bit++; }
    }
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) out[(size_t)(y * w + x)] = xb[(size_t)x] | yb[(size_t)y];
    return out;
}
static Img tex_level(const Src& s, uint32_t a, int w, int h)
{
    need(a <= s.n && s.n - a >= (uint32_t)(w * h * 4), "a picture outside the file");
    Img o; o.w = w; o.h = h; o.p.resize((size_t)(w * h) * 4);
    const std::vector<uint32_t> z = swizzle(w, h);
    for (size_t i = 0; i < z.size(); i++) { const uint8_t* q = s.d + a + 4 * z[i]; uint8_t* p = &o.p[4 * i]; p[0] = q[1]; p[1] = q[2]; p[2] = q[3]; p[3] = q[0]; }
    return o;
}
/* One size level down as the game's own pictures have it (measured on them): the first step weighs 3 x 3 round pixel 2k + 1,
 * the others take the mean of 2 x 2; both a little brighter than a plain mean, so that thin strokes hold in small text. */
static Img smaller(Img& a, bool first)
{
    Img o; o.w = a.w > 1 ? a.w / 2 : 1; o.h = a.h > 1 ? a.h / 2 : 1; o.p.resize((size_t)(o.w * o.h) * 4);
    auto px = [&](int x, int y, int c) -> uint32_t { return x < 0 || y < 0 || x >= a.w || y >= a.h ? 0u : a.at(x, y)[c]; };
    for (int y = 0; y < o.h; y++) for (int x = 0; x < o.w; x++) for (int c = 0; c < 4; c++) {
        uint32_t v;
        if (first) {
            const int X = 2 * x + 1, Y = 2 * y + 1;
            v = 430u * px(X, Y, c) + 118u * (px(X - 1, Y, c) + px(X + 1, Y, c) + px(X, Y - 1, c) + px(X, Y + 1, c))
                + 80u * (px(X - 1, Y - 1, c) + px(X + 1, Y - 1, c) + px(X - 1, Y + 1, c) + px(X + 1, Y + 1, c));
        } else if (a.w > 1 && a.h > 1) v = 287u * (px(2 * x, 2 * y, c) + px(2 * x + 1, 2 * y, c) + px(2 * x, 2 * y + 1, c) + px(2 * x + 1, 2 * y + 1, c));
        else v = 573u * (a.w > 1 ? px(2 * x, 0, c) + px(2 * x + 1, 0, c) : px(0, 2 * y, c) + px(0, 2 * y + 1, c));
        v = (v + 512u) >> 10;
        o.at(x, y)[c] = (uint8_t)(v > 254u ? 254u : v);
    }
    return o;
}

/* The game keeps one place for a language file: MAIN_MAX for its main part, VIDEO_MAX for its pictures (its table of file
 * kinds, 0x744F80, kind 7). What does not fit is taken from the shared picture memory; then the films or the world find
 * none left and the game stops (seen 2026-12-24). A pack that is too large makes no file: the game stays in its own language.
 * So the letters of both fonts, the game's and ours, are packed anew: without the game's Cyrillic ones, vowel marks as records
 * of their own that share one picture, PAD empty pixels between two letters (the game draws each letter with half of its
 * font's margin, +0x22, round it: the font gets this number too), and LEVELS sizes: at 1280 x 720 a subtitle is drawn at about 1/3. */
enum { LEVELS = 4, PAD = 8, MAIN_MAX = 921600, VIDEO_MAX = 2621440 };
static inline bool dropped(uint32_t c) { return c >= 0x400u && c < 0x500u; }
struct Spot { int x, y, ch; };
/* Tall letters first, each where its lower edge comes to stand highest (then: the narrowest step, the first channel, the left). */
static bool place_letters(const std::vector<Letter>& L, int& W, int& H, std::map<uint16_t, Spot>& at)
{
    std::vector<const Letter*> o;
    for (const Letter& g : L) if (!g.like) o.push_back(&g);
    std::sort(o.begin(), o.end(), [](const Letter* a, const Letter* b) { return a->h != b->h ? a->h > b->h : a->w != b->w ? a->w > b->w : a->code < b->code; });
    struct Step { int x, y, w; };                                                 /* the lower edge of what is placed */
    static const int sizes[][2] = { { 512, 256 }, { 512, 512 } };
    for (const auto& sz : sizes) {
        W = sz[0]; H = sz[1]; at.clear();
        std::vector<Step> line[4]; for (auto& l : line) l.push_back({ 0, 0, W });
        bool all = true;
        for (const Letter* g : o) {
            const int w = g->w + PAD, h = g->h + PAD;
            int bt = 0, bw = 0, bc = -1, by = 0; size_t bi = 0;
            for (int c = 0; c < 4; c++) {
                const std::vector<Step>& s = line[c];
                for (size_t i = 0; i < s.size() && s[i].x + w <= W; i++) {
                    int y = 0, left = w;
                    for (size_t j = i; left > 0; j++) { y = amax(y, s[j].y); left -= s[j].w; }
                    if (y + h > H || (bc >= 0 && (y + h > bt || (y + h == bt && s[i].w >= bw)))) continue;
                    bt = y + h; bw = s[i].w; bc = c; bi = i; by = y;
                }
            }
            if (bc < 0) { all = false; break; }
            std::vector<Step>& s = line[bc]; const int x = s[bi].x, e = x + w;
            std::vector<Step> n(s.begin(), s.begin() + (ptrdiff_t)bi), m;
            n.push_back({ x, bt, w });
            for (size_t i = bi; i < s.size(); i++) {                              /* what the new letter covers goes, a step half under it is cut */
                Step q = s[i];
                if (q.x + q.w <= e) continue;
                if (q.x < e) { q.w -= e - q.x; q.x = e; }
                n.push_back(q);
            }
            for (const Step& q : n) if (!m.empty() && m.back().y == q.y) m.back().w += q.w; else m.push_back(q);
            s = m; at[g->code] = { x + PAD / 2, by + PAD / 2, bc };
        }
        if (!all) continue;
        for (const Letter& g : L) if (g.like) { need(at.count(g.like) != 0, "game.pak: a letter like one that is not there"); at[g.code] = at[g.like]; }
        return true;
    }
    return false;
}

static std::string one_line(std::string t) { for (char& c : t) if (c == '\n' || c == '\r') c = ' '; return t; }
static Bytes make_xpps(const Bytes& raw, const PakData& P, int& used, std::string* trophies = nullptr)      /* trophies: English, Arabic, a line each */
{
    need(raw.size() > 48 && !memcmp(raw.data(), "PACK", 4), "lang_english.xpps is no PACK file");
    const uint32_t tab = gmods::be32(&raw[24]), dof = gmods::be32(&raw[40]), dn = gmods::be32(&raw[44]);
    const Src R = { raw.data(), (uint32_t)raw.size() };
    need(dof <= raw.size() && dn == raw.size() - dof && R.u32(tab + 4) == 3, "lang_english.xpps has another layout");
    const Src s = { raw.data() + dof, dn };
    const uint32_t nf = R.u32(tab + 12), c0 = tab + 24, f0 = c0 + 28 * 3;
    auto chunk = [&](uint32_t i, uint32_t w) { return R.u32(c0 + 28 * i + 4 * w); };
    need(chunk(0, 0) == 0xFF00u && chunk(1, 0) == 0xFF01u && chunk(2, 0) == 0xFF02u && chunk(0, 2) == 0 && chunk(1, 5) >= 1 && chunk(1, 5) < nf && chunk(2, 5) < nf, "lang_english.xpps has another layout");
    const uint32_t main_end = chunk(0, 1);
    std::vector<std::pair<uint32_t, std::vector<uint32_t>>> links; std::vector<uint32_t> cid;
    for (uint32_t p = R.u32(f0 + 16 * chunk(2, 5) + 8); memcmp(s.d + (s.u32(p), p), "END ", 4); ) {
        const uint32_t n = s.u32(p + 4), q = p + 8;
        if (!memcmp(s.d + p, "ILNK", 4)) {
            const uint32_t ns = s.u32(q); uint32_t t = q + 4 + 8 * ns;
            for (uint32_t k = 0; k < ns; k++) { const uint32_t nt = s.u32(q + 8 + 8 * k); links.push_back({ s.u32(q + 4 + 8 * k), toks_read(s, t, nt) }); t += 2 * nt; }
        } else if (!memcmp(s.d + p, "CID ", 4)) cid = toks_read(s, q + 4, s.u32(q));
        need(n < s.n, "a block outside the file");
        p = q + n;
    }
    std::vector<Cut> cuts; std::map<uint32_t, Val> sets; std::vector<NewSet> nsets;
    std::vector<uint32_t> heads; std::map<uint32_t, uint32_t> tex, font;           /* texture id -> its class word / the font that uses it */
    for (uint32_t a : cid) {
        heads.push_back(a - 16);
        if (s.u32(a) == 0x1E02u) tex[s.u32(a + 0x3C)] = a;
        if (s.u32(a) == 0x1E03u) font[s.u32(a + 0x18)] = a;
    }
    std::sort(heads.begin(), heads.end());

    /* the strings: each table's pool and its lists of places are written anew */
    for (uint32_t a : cid) {
        if (s.u32(a) != 0x1E04u) continue;
        const uint32_t A = s.u32(a + 0x24), nA = s.u32(a + 0x28), C = s.u32(a + 0x34), nC = s.u32(a + 0x38);
        if (!nA) continue;
        std::unordered_map<uint32_t, Places> pl;
        for (uint32_t i = 0; i < nC; i++) {
            Places l; const uint32_t at = s.u32(C + 12 * i + 4), n = s.u32(C + 12 * i + 8);
            need(n < 0x10000u, "a list that is too long");
            for (uint32_t j = 0; j < n; j++) l.push_back({ s.u16(at + 8 * j), s.u32(at + 8 * j + 4) });
            pl[s.u32(C + 12 * i)] = l;
        }
        uint32_t lo = ~0u, hi = 0; Bytes pool;
        for (uint32_t i = 0; i < nA; i++) {
            const uint32_t id = s.u32(A + 16 * i), p = s.u32(A + 16 * i + 4);
            const std::string k = s.str(p); std::string v = s.str(p + (uint32_t)k.size() + 1);
            lo = amin(lo, p); hi = amax(hi, p + (uint32_t)(k.size() + v.size()) + 2);
            const auto t = P.text.find(fnv("lang:" + k));
            if (t != P.text.end() && trophies && !k.compare(0, 9, "u_trophy_")) *trophies += one_line(v) + "\n" + one_line(t->second) + "\n";
            if (t != P.text.end()) { v = fill(t->second, pl[id]); used++; }
            sets[A + 16 * i + 4] = { Val::CUT, (uint32_t)cuts.size(), (uint32_t)pool.size() };
            pool.insert(pool.end(), k.begin(), k.end()); pool.push_back(0); pool.insert(pool.end(), v.begin(), v.end()); pool.push_back(0);
        }
        cuts.push_back({ lo, hi, std::move(pool) });
        if (!nC) continue;
        lo = ~0u; hi = 0; Bytes lists;
        for (uint32_t i = 0; i < nC; i++) {
            const uint32_t at = s.u32(C + 12 * i + 4), n = s.u32(C + 12 * i + 8);
            lo = amin(lo, at); hi = amax(hi, at + 8 * n);
            const Places& l = pl[s.u32(C + 12 * i)];
            sets[C + 12 * i + 4] = { Val::CUT, (uint32_t)cuts.size(), (uint32_t)lists.size() }; sets[C + 12 * i + 8] = { Val::NUM, (uint32_t)l.size(), 0 };
            for (const auto& o : l) { p16(lists, o.first); p16(lists, 0); p32(lists, o.second); }
        }
        if (lists.empty()) lists.resize(8);
        cuts.push_back({ lo, hi, std::move(lists) });
    }

    /* the fonts and their pictures */
    std::vector<std::pair<uint32_t, uint32_t>> newlinks;                          /* {cut, offset} of pointers in new parts */
    Bytes video;
    std::vector<uint32_t> order;
    for (const auto& t : tex) order.push_back(t.second);
    std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) { return s.u32(a + 0x10) < s.u32(b + 0x10); });
    for (uint32_t t : order) {
        const uint32_t r = t - 0x10, at = s.u32(r + 0x20), wh = s.u32(r + 0x38), fmt = s.u32(r + 0x24), f = font[s.u32(t + 0x3C)];
        const int bw = (int)(wh >> 16), bh = (int)(wh & 0xFFFFu), bn = (int)(fmt >> 16 & 0xFFu);
        need(f != 0 && bw > 0 && bh > 0 && bw <= 4096 && bh <= 4096 && bn < 14, "a picture without a font");
        const uint32_t slot = s.u32(f + 0x14);
        sets[r + 0x20] = { Val::VIDEO, (uint32_t)video.size(), 0 };
        if (slot > 1u) {                                                          /* the button icons: as they are */
            uint32_t n = 0;
            for (int i = 0; i < bn; i++) n += (uint32_t)(amax(1, bw >> i) * amax(1, bh >> i) * 4);
            n = up(n, 128); need(at <= s.n && s.n - at >= n, "a picture outside the file");
            video.insert(video.end(), s.d + at, s.d + at + n); continue;
        }
        need((fmt >> 8 & 0xFFu) == 0x85u, "another picture format");
        const uint32_t g0 = s.u32(f + 0x24), gn = s.u32(f + 0x28);
        need(gn < 4096, "a font that is too large");
        Img block = tex_level(s, at, bw, bh);
        /* the game's letters, cut out of its picture, and ours */
        std::vector<Letter> L; std::vector<std::unique_ptr<Bytes>> cut; std::map<uint64_t, uint16_t> first; std::set<uint16_t> have, mine;
        for (uint32_t i = 0; i < gn; i++) {
            const uint32_t a = g0 + 24 * i; Letter q; s.u32(a + 20);
            q.code = (uint16_t)s.u16(a); if (dropped(q.code)) continue;
            const uint32_t x = s.u16(a + 2), y = s.u16(a + 4); int ch = -1, on = 0;
            q.w = (int)s.u16(a + 6); q.h = (int)s.u16(a + 8); q.dx = (int16_t)s.u16(a + 10); q.dy = (int16_t)s.u16(a + 12); q.adv = (int)s.u16(a + 14); q.like = 0; q.px = nullptr;
            for (int c = 0; c < 4; c++) if (s.d[a + 16 + (uint32_t)c]) { ch = c; on++; }
            need(on == 1 && x + (uint32_t)q.w <= (uint32_t)bw && y + (uint32_t)q.h <= (uint32_t)bh && have.insert(q.code).second, "a letter of the game's font that is not as we know it");
            const auto own = first.insert({ (uint64_t)x << 48 | (uint64_t)y << 32 | (uint64_t)q.w << 16 | (uint64_t)q.h << 2 | (uint64_t)ch, q.code });
            if (!own.second) q.like = own.first->second;
            else {
                cut.push_back(std::make_unique<Bytes>((size_t)(q.w * q.h) + 1)); uint8_t* o = cut.back()->data(); q.px = o;
                for (int v = 0; v < q.h; v++) for (int u = 0; u < q.w; u++) *o++ = block.at((int)x + u, (int)y + v)[ch];
            }
            if (const uint32_t k = s.u32(a + 20)) for (uint32_t j = 0, l = s.u32(k), n = s.u32(k + 4); j < n; j++) if (!dropped(s.u16(l + 4 * j))) q.kern.push_back({ (uint16_t)s.u16(l + 4 * j), (int16_t)s.u16(l + 4 * j + 2) });
            L.push_back(std::move(q));
        }
        for (const Letter& g : P.face[slot]) mine.insert(g.code);
        for (const Letter& g : P.face[slot]) {
            need(have.insert(g.code).second, "the game's font already has one of our codes");
            Letter q = g; q.kern.clear();
            for (const auto& k : g.kern) if (mine.count(k.first)) q.kern.push_back(k);
            std::sort(q.kern.begin(), q.kern.end());
            L.push_back(std::move(q));
        }
        int W = 0, H = 0; std::map<uint16_t, Spot> spot;
        need(place_letters(L, W, H, spot), "our letters do not fit");
        Img img; img.w = W; img.h = H; img.p.resize((size_t)(W * H) * 4);
        /* all letters in the order of their codes: the game looks them up by halves */
        struct Rec { uint8_t b[20]; std::vector<std::pair<uint16_t, int16_t>> kern; };
        std::map<uint32_t, Rec> rec;
        for (const Letter& g : L) {
            const Spot sp = spot[g.code]; Rec q; const int v[8] = { g.code, sp.x, sp.y, g.w, g.h, g.dx, g.dy, g.adv };
            for (int i = 0; i < 8; i++) { q.b[2 * i] = (uint8_t)((unsigned)v[i] >> 8); q.b[2 * i + 1] = (uint8_t)v[i]; }
            for (int i = 0; i < 4; i++) q.b[16 + i] = i == sp.ch ? 255 : 0;
            for (int y = 0; y < g.h && !g.like; y++) for (int x = 0; x < g.w; x++) img.at(sp.x + x, sp.y + y)[sp.ch] = g.px[(size_t)(y * g.w + x)];
            q.kern = g.kern; rec[g.code] = std::move(q);
        }
        const uint32_t ci = (uint32_t)cuts.size(), k0 = 24 * (uint32_t)rec.size(); uint32_t nk = 0;
        for (const auto& q : rec) nk += !q.second.kern.empty();
        Bytes recs, krec, pairs; uint32_t i = 0;
        for (const auto& q : rec) {
            recs.insert(recs.end(), q.second.b, q.second.b + 20); p32(recs, 0);
            if (!q.second.kern.empty()) {
                const uint32_t kr = k0 + (uint32_t)krec.size();
                nsets.push_back({ ci, 24 * i + 20, { Val::CUT, ci, kr } }); newlinks.push_back({ ci, 24 * i + 20 });
                nsets.push_back({ ci, kr, { Val::CUT, ci, k0 + 8 * nk + (uint32_t)pairs.size() } }); newlinks.push_back({ ci, kr });
                p32(krec, 0); p32(krec, (uint32_t)q.second.kern.size());
                for (const auto& k : q.second.kern) { p16(pairs, k.first); p16(pairs, (uint16_t)k.second); }
            }
            i++;
        }
        recs.insert(recs.end(), krec.begin(), krec.end()); recs.insert(recs.end(), pairs.begin(), pairs.end());
        const auto nx = std::upper_bound(heads.begin(), heads.end(), f);
        cuts.push_back({ f + 0x38, nx == heads.end() ? main_end : *nx, std::move(recs) });
        auto fl = [](float v) { uint32_t u; memcpy(&u, &v, 4); return u; };
        sets[f + 0x20] = { Val::NUM, s.u32(f + 0x20) >> 16 << 16 | (uint32_t)PAD, 0 };
        sets[f + 0x24] = { Val::CUT, ci, 0 }; sets[f + 0x28] = { Val::NUM, (uint32_t)rec.size(), 0 };
        sets[f + 0x30] = { Val::NUM, fl(1.0f / (float)W), 0 }; sets[f + 0x34] = { Val::NUM, fl(1.0f / (float)H), 0 };
        for (int l = 0; l < LEVELS; l++) {
            const std::vector<uint32_t> z = swizzle(img.w, img.h); const size_t v0 = video.size();
            video.resize(v0 + z.size() * 4);
            for (size_t q = 0; q < z.size(); q++) { uint8_t* o = &video[v0 + 4 * z[q]]; const uint8_t* p = &img.p[4 * q]; o[0] = p[3]; o[1] = p[0]; o[2] = p[1]; o[3] = p[2]; }
            if (l + 1 < LEVELS) img = smaller(img, l == 0);
        }
        video.resize(up((uint32_t)video.size(), 128));
        sets[r + 0x24] = { Val::NUM, (fmt & 0xFF00FFFFu) | (uint32_t)LEVELS << 16, 0 }; sets[r + 0x38] = { Val::NUM, (uint32_t)W << 16 | (uint32_t)H, 0 };
    }

    /* everything back together: what stood behind a new part moves by a multiple of 16 */
    std::vector<uint32_t> idx(cuts.size()), cutat(cuts.size());
    for (uint32_t i = 0; i < idx.size(); i++) idx[i] = i;
    std::sort(idx.begin(), idx.end(), [&](uint32_t a, uint32_t b) { return cuts[a].lo < cuts[b].lo; });
    struct Move { uint32_t lo, hi, by; };
    std::vector<Move> moves; Bytes out; uint32_t last = 0;
    for (uint32_t i : idx) {
        const Cut& c = cuts[i];
        need(c.lo >= last && c.hi >= c.lo && c.hi <= main_end, "parts that overlap");
        out.insert(out.end(), s.d + last, s.d + c.lo); cutat[i] = (uint32_t)out.size();
        out.insert(out.end(), c.b.begin(), c.b.end()); while ((c.hi - (uint32_t)out.size()) % 16u) out.push_back(0);
        moves.push_back({ c.lo, c.hi, (uint32_t)out.size() - c.hi }); last = c.hi;
    }
    out.insert(out.end(), s.d + last, s.d + main_end); while (out.size() % 16) out.push_back(0);
    auto inside = [&](uint32_t a) { for (const Move& m : moves) if (a >= m.lo && a < m.hi) return true; return false; };
    auto moved = [&](uint32_t a) { uint32_t by = 0; for (const Move& m : moves) { if (a < m.lo) break; need(a >= m.hi, "a pointer into a part that was written anew"); by = m.by; } return a + by; };
    const uint32_t V = (uint32_t)out.size();
    auto value = [&](const Val& v) { return v.k == Val::CUT ? cutat[v.a] + v.b : v.k == Val::VIDEO ? V + v.a : v.a; };
    std::vector<std::vector<uint32_t>> toks;
    for (auto& l : links) {
        std::vector<uint32_t> n;
        for (uint32_t a : l.second) {
            if (inside(a)) continue;
            const uint32_t b = moved(a); const auto w = sets.find(a);
            need(w != sets.end() || l.first == 0, "a pointer to a picture we do not know");
            set32(out, b, w != sets.end() ? value(w->second) : moved(s.u32(a))); n.push_back(b);
        }
        if (l.first == 0) for (const auto& w : newlinks) n.push_back(cutat[w.first] + w.second);
        std::sort(n.begin(), n.end()); toks.push_back(toks_make(n));
    }
    for (const NewSet& n : nsets) set32(out, cutat[n.cut] + n.off, value(n.v));
    for (const auto& w : sets) if (w.second.k == Val::NUM) set32(out, moved(w.first), w.second.a);
    while (video.size() % 16) video.push_back(0);
    need(video.size() <= VIDEO_MAX, "our letters need too much video memory");
    need(out.size() <= MAIN_MAX, "our texts and letters need more memory than the game keeps for a language file");
    Bytes body, lk;
    p32(body, (uint32_t)links.size());
    for (size_t i = 0; i < links.size(); i++) { p32(body, links[i].first); p32(body, (uint32_t)toks[i].size()); }
    for (const auto& t : toks) for (uint32_t x : t) p16(body, x);
    while (body.size() % 4) body.push_back(0);
    for (uint32_t& a : cid) a = moved(a);
    const std::vector<uint32_t> ct = toks_make(cid); Bytes cb;
    p32(cb, (uint32_t)ct.size()); for (uint32_t x : ct) p16(cb, x);
    while (cb.size() % 4) cb.push_back(0);
    auto tag = [&](const char* m, const Bytes& b) { lk.insert(lk.end(), m, m + 4); p32(lk, (uint32_t)b.size()); lk.insert(lk.end(), b.begin(), b.end()); };
    tag("ILNK", body); tag("CID ", cb); tag("END ", Bytes());

    /* the sizes and offsets in the head */
    Bytes all(raw.begin(), raw.begin() + dof);
    const uint32_t size[3] = { (uint32_t)out.size(), (uint32_t)video.size(), (uint32_t)lk.size() }, at[3] = { 0, size[0], size[0] + size[1] };
    for (uint32_t i = 0; i < 3; i++) { set32(all, c0 + 28 * i + 4, size[i]); set32(all, c0 + 28 * i + 8, at[i]); }
    const uint32_t big = chunk(1, 5) - 1;
    set32(all, f0 + 16 * big + 4, size[0] - (main_end - R.u32(f0 + 16 * big + 4)));
    for (uint32_t i = 1; i < 3; i++) { set32(all, f0 + 16 * chunk(i, 5) + 4, size[i]); set32(all, f0 + 16 * chunk(i, 5) + 8, at[i]); }
    set32(all, 44, size[0] + size[1] + size[2]);
    all.insert(all.end(), out.begin(), out.end()); all.insert(all.end(), video.begin(), video.end()); all.insert(all.end(), lk.begin(), lk.end());
    return all;
}

/* ---- <language>_text.psarc: the subtitle files with our lines, everything else block by block as it was ----------------- */
static Bytes make_bsub(const Bytes& b, const std::string& name, const PakData& P, int& used)
{
    const Src s = { b.data(), (uint32_t)b.size() };
    if (b.size() < 16 || memcmp(b.data(), "BSUB", 4)) return b;
    const uint32_t n = s.u32(8), base = 16 + 12 * n; int mine = 0;
    need(n < 65536, "a subtitle file that is too long");
    Bytes e, t;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t a = 16 + 12 * i, o = base + s.u16(a + 8), l = s.u16(a + 10);
        need(o <= s.n && s.n - o >= l, "a subtitle outside its file");
        const auto w = P.text.find(fnv("bsub:" + name + "#" + std::to_string(i)));
        std::string v((const char*)s.d + o, l);
        if (w != P.text.end()) { v = w->second; mine++; }
        need(t.size() <= 0xFFFFu && v.size() <= 0xFFFFu, "a subtitle file that is too long");
        p32(e, s.u32(a)); p32(e, s.u32(a + 4)); p16(e, (uint32_t)t.size()); p16(e, (uint32_t)v.size());
        t.insert(t.end(), v.begin(), v.end());
    }
    if (!mine) return b;
    used += mine;
    Bytes out(b.begin(), b.begin() + 12);
    p32(out, (uint32_t)t.size()); out.insert(out.end(), e.begin(), e.end()); out.insert(out.end(), t.begin(), t.end());
    return out;
}
static Bytes make_psarc(const std::string& path, const PakData& P, int& used)
{
    gmods::Psarc a; Bytes raw;
    need(a.open(path) && gmods::read_all(path, raw), "the subtitles' archive cannot be read");
    need(a.nb == 2, "another kind of archive");
    std::vector<uint32_t> z; Bytes toc, data;
    for (uint32_t i = 0; i < a.n; i++) {
        const uint8_t* r = a.rec(i); const uint32_t z0 = (uint32_t)z.size(); const uint64_t off = data.size();
        uint64_t size = a.rd(r + 20, 5); Bytes b, nb; const std::string& nm = a.names[i];
        if (nm.size() > 5 && nm.compare(nm.size() - 5, 5, ".bsub") == 0) {
            const size_t sl = nm.rfind('/'); const size_t from = sl == std::string::npos ? 0 : sl + 1;
            need(a.entry(i, b), "the subtitles' archive cannot be read");
            nb = make_bsub(b, nm.substr(from, nm.size() - 5 - from), P, used);
            size = nb.size();
            for (size_t q = 0; q < nb.size(); q += a.bsz) z.push_back((uint32_t)(amin((size_t)a.bsz, nb.size() - q) % a.bsz));   /* plain, as the game's own are */
            data.insert(data.end(), nb.begin(), nb.end());
        } else {
            uint64_t blk = a.rd(r + 16, 4), at = a.rd(r + 25, 5);
            for (uint64_t left = size; left; left -= amin<uint64_t>(left, a.bsz), blk++) {
                need(blk < a.nblocks, "the subtitles' archive is damaged");
                const uint32_t c = (uint32_t)a.rd(a.toc.data() + (size_t)a.n * a.esz + blk * 2, 2), take = c ? c : a.bsz;
                need(at <= raw.size() && raw.size() - at >= take, "the subtitles' archive is damaged");
                z.push_back(c); data.insert(data.end(), raw.begin() + (ptrdiff_t)at, raw.begin() + (ptrdiff_t)(at + take)); at += take;
            }
        }
        toc.insert(toc.end(), r, r + 16); p32(toc, z0);
        for (int k = 4; k >= 0; k--) toc.push_back((uint8_t)(size >> (8 * k)));
        for (int k = 4; k >= 0; k--) toc.push_back((uint8_t)(off >> (8 * k)));
    }
    const uint32_t n = 32 + (uint32_t)toc.size() + 2 * (uint32_t)z.size();
    Bytes out(raw.begin(), raw.begin() + 32);
    set32(out, 12, n);
    for (uint32_t i = 0; i < a.n; i++) {
        uint8_t* r = &toc[(size_t)i * 30 + 25]; uint64_t v = a.rd(r, 5) + n;
        for (int k = 4; k >= 0; k--) { r[k] = (uint8_t)v; v >>= 8; }
    }
    out.insert(out.end(), toc.begin(), toc.end());
    for (uint32_t x : z) p16(out, x);
    out.insert(out.end(), data.begin(), data.end());
    return out;
}

/* ---- finding, making, keeping ------------------------------------------------------------------------------------------- */
static struct { std::mutex mx; bool tried = false; int fault = 0; /* ps3_lang_arabic_fault */ std::string dir; PakData pak; std::map<std::string, std::string> arc, trophy; } g;

static std::string pak_path()
{
    if (const char* e = getenv("PS3_LANG_DIR")) if (*e) { const std::string p = gmods::slashes(e) + "/ar/game.pak"; return lang_file_exists(p.c_str()) ? p : std::string(); }
    std::string b;
#ifdef _WIN32
    char m[1024]; const DWORD n = GetModuleFileNameA(nullptr, m, sizeof m);
    if (n && n < sizeof m) b = gmods::dir_of(gmods::slashes(std::string(m, n)));
#else
    std::error_code ec; b = std::filesystem::read_symlink("/proc/self/exe", ec).parent_path().string();
#endif
    for (int i = 0; i < 5; i++, b += "/..") if (lang_file_exists((b + "/assets/lang/ar/game.pak").c_str())) return b + "/assets/lang/ar/game.pak";
    return std::string();
}
static std::string out_dir()
{
    if (const char* e = getenv("PS3_ARABIC_DIR")) if (*e) { std::string d = gmods::slashes(e); while (d.size() > 1 && d.back() == '/') d.pop_back(); return d; }
#ifdef _WIN32
    const char* a = getenv("LOCALAPPDATA");
    return a && *a ? gmods::join(gmods::slashes(a), "inFAMOUS2-port/arabic") : std::string();
#else
    const char* x = getenv("XDG_CACHE_HOME"); const char* h = getenv("HOME");
    return x && *x ? gmods::join(x, "infamous2-port/arabic") : h && *h ? gmods::join(h, ".cache/infamous2-port/arabic") : std::string();
#endif
}
/* Is `file` the one made from exactly this game.pak and this game file? (a line in <file>.from says so; its first number goes up when this code makes other files) */
static std::string stamp(const std::string& src)
{
    const gmods::FInfo f = gmods::finfo(src); char b[96];
    snprintf(b, sizeof b, "3 %016llx %llu %lld ", (unsigned long long)g.pak.id, (unsigned long long)f.size, (long long)f.mtime);
    return b + src;
}
static bool fresh(const std::string& file, const std::string& src)
{
    Bytes b;
    return lang_file_exists(file.c_str()) && gmods::read_all(file + ".from", b) && std::string(b.begin(), b.end()) == stamp(src);
}
static bool keep(const std::string& file, const std::string& src, const Bytes& d)
{
    const std::string s = stamp(src);
    remove((file + ".from").c_str());
    return gmods::write_all(file, d) && gmods::write_all(file + ".from", Bytes(s.begin(), s.end()));
}

/* The trophies' names and descriptions: TROPHY.TRP has them in the languages of the disc only, the game's language file has them all, and
 * so has our pack. trophies.txt: English and Arabic, a line each; looked up by the letters and digits of the English. */
static std::string trophy_key(const std::string& t) { std::string k; for (unsigned char c : t) if (isalnum(c) && c < 128) k += (char)tolower(c); return k; }
static void trophy_load(const std::string& file)
{
    Bytes b; g.trophy.clear();
    if (!gmods::read_all(file, b)) return;
    const std::string s(b.begin(), b.end());
    for (size_t p = 0; p < s.size(); ) {
        const size_t e = s.find('\n', p), f = e == std::string::npos ? e : s.find('\n', e + 1);
        if (f == std::string::npos) break;
        const std::string k = trophy_key(s.substr(p, e - p));
        if (!k.empty()) g.trophy[k] = s.substr(e + 1, f - e - 1);
        p = f + 1;
    }
}

/* The folder with lang_arabic.xpps in it, made now if it is not there or old; "" = no Arabic. Called before the game runs. */
static std::string ready()
{
    std::lock_guard<std::mutex> lk(g.mx);
    if (g.tried) return g.dir;
    g.tried = true;
    std::string src;
    try {
        const std::string p = pak_path(), d = out_dir(); Bytes f;
        g.fault = 1;
        need(!p.empty() && gmods::read_all(p, f), "assets/lang/ar/game.pak is not there");
        read_pak(f, g.pak);
        g.fault = 2;
        need(!d.empty(), "no folder to write to");
        const uint64_t t0 = ms_now();
        const std::string out = d + "/lang_arabic.xpps", tro = d + "/trophies.txt";
        gmods::Arcs arcs; int idx = -1; std::string err; Bytes en;
        if (gmods::Psarc* a = arcs.find("lang_english.xpps", idx)) src = a->path; else src = arcs.loose("lang_english.xpps");
        need(!src.empty(), "lang_english.xpps is not in the game's archives");
        if (!fresh(out, src) || !fresh(tro, src)) {
            std::string from, pairs; int used = 0;
            need(arcs.get("lang_english.xpps", en, from, err), err.c_str());
            const Bytes x = make_xpps(en, g.pak, used, &pairs);
            need(keep(out, src, x) && keep(tro, src, Bytes(pairs.begin(), pairs.end())), "the folder cannot be written to");
            fprintf(stderr, "[lang] Arabic: made %s from %s in %llu ms (%d texts)\n", out.c_str(), src.c_str(), (unsigned long long)(ms_now() - t0), used);
        } else fprintf(stderr, "[lang] Arabic: %s (%llu ms)\n", out.c_str(), (unsigned long long)(ms_now() - t0));
        trophy_load(tro);
#ifndef ARABIC_TEST
        g_ps3_trophy_text = [](const char* t, char* o, size_t cap) -> int {                 /* g.trophy does not change any more */
            const auto it = g.trophy.find(trophy_key(t ? t : ""));
            if (it == g.trophy.end() || it->second.size() >= cap || !g_ps3_plain_text) return 0;
            memcpy(o, it->second.c_str(), it->second.size() + 1); ps3_plain_text(o, cap);
            return 1;
        };
#endif
        g.dir = d; g.fault = 0;
    }
    catch (const Fail& e) { fprintf(stderr, "[lang] Arabic: %s; the text stays the game's %s\n", e.why.c_str(), src.c_str()); }
    catch (const std::exception& e) { fprintf(stderr, "[lang] Arabic: %s; the text stays the game's\n", e.what()); }
    return g.dir;
}

/* The Arabic file for the <language>_text.psarc (or, in an unpacked copy, the loose .bsub) that the game is opening: an
 * existing host path; "" = none. A few ms, once for each file and kept on the disk. */
static std::string text_file(const std::string& asked)
{
    std::lock_guard<std::mutex> lk(g.mx);
    if (g.dir.empty()) return std::string();
    const std::string base = gmods::base_of(gmods::slashes(asked)); const bool arc = gmods::ends_i(base, ".psarc");
    const std::string en = gmods::join(gmods::dir_of(gmods::slashes(asked)), "english_text.psarc"), src = arc && lang_file_exists(en.c_str()) ? en : asked;
    const auto it = g.arc.find(src);
    if (it != g.arc.end()) return it->second;
    std::string& r = g.arc[src];
    char nm[64]; snprintf(nm, sizeof nm, "/text_%08x.%s", (unsigned)fnv(gmods::lower(src)), arc ? "psarc" : "bsub");
    const std::string out = g.dir + nm;
    try {
        if (!fresh(out, src)) {
            int used = 0; Bytes x;
            if (arc) x = make_psarc(src, g.pak, used);
            else { need(gmods::read_all(src, x), "a subtitle file cannot be read"); x = make_bsub(x, gmods::lower(base.substr(0, base.size() - 5)), g.pak, used); }
            need(keep(out, src, x), "the folder cannot be written to");
            fprintf(stderr, "[lang] Arabic: made %s from %s (%d subtitle lines)\n", out.c_str(), src.c_str(), used);
        }
        r = out;
    }
    catch (const Fail& e) { fprintf(stderr, "[lang] Arabic subtitles: %s; they stay the game's: %s\n", e.why.c_str(), src.c_str()); }
    catch (const std::exception& e) { fprintf(stderr, "[lang] Arabic subtitles: %s; they stay the game's\n", e.what()); }
    return r;
}
}   /* namespace arab */

#ifndef ARABIC_TEST
static std::string lang_ar_make(void) { return arab::ready(); }
static std::string lang_ar_text(const char* path) { return arab::text_file(path); }
static bool lang_ar_have(void)                          /* the pack is there and whole; looked at once, when the menu lists the languages */
{
    static const bool ok = [] { arab::Bytes f; const std::string p = arab::pak_path(); return !p.empty() && gmods::read_all(p, f) && !arab::pak_fault(f); }();
    return ok;
}
/* Arabic was chosen and the game does not have it: 1 = our pack is missing or damaged, 2 = the files could not be made from this copy
 * of the game (a language file that is too large for its place, no room on the disk ...: the log says it), 0 = in use, or not chosen. */
extern "C" int ps3_lang_arabic_fault(void) { lang_ar_dir(); std::lock_guard<std::mutex> lk(arab::g.mx); return arab::g.fault; }

/* A text of the port's own menu in Arabic (plain letters in reading order), for its rows in the game's Options page: menu.txt, the F2
 * menu's list, stands beside game.pak. 0: it has none, the text stays English. Any thread. */
extern "C" int ps3_lang_words(const char* en, char* out, size_t cap)
{
    static std::mutex mx; static MenuWords w; static bool tried;
    std::lock_guard<std::mutex> lk(mx);
    if (!tried) {
        tried = true;
        const std::string p = arab::pak_path(); arab::Bytes b;
        if (!p.empty() && gmods::read_all(p.substr(0, p.size() - 8) + "menu.txt", b)) w.load((const char*)b.data(), b.size());
    }
    std::string t;
    if (!en || !cap || !w.find(en, t) || t.size() >= cap) return 0;
    memcpy(out, t.c_str(), t.size() + 1);
    return 1;
}
#endif
#endif /* PPU_FS_ARABIC_H */
