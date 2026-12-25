/* Arabic for the overlay's text: joined letters and the order they are drawn in. No library, no ImGui.
 *
 * ar_join   a text in reading order -> the same with each letter in its joined form (U+FB50.., U+FE70..) and lam + alef as
 *           one letter. The order stays, so wrapping and measuring work on it as on any text.
 * ar_line   one line (after wrapping) -> the order it is drawn in. Two kinds of list:
 *             mirrored (the menu in Arabic): the list is flipped left to right when it is done (vk_overlay_lang.inc), so a pen
 *               that moves right here moves left on the screen. Arabic keeps its reading order; Latin words and numbers are
 *               reversed, and come out from left to right again.
 *             not mirrored: the same line, the other way round.
 * The order follows the Unicode bidirectional algorithm for one level of embedding, with one wanted difference: numbers with
 * only spaces and signs between them stay together from left to right ("1920 x 1080", "30 / 60"), which a menu needs. */
#ifndef VK_OVERLAY_AR_H
#define VK_OVERLAY_AR_H
#include <stdint.h>
#include <string>
#include <vector>

typedef std::vector<uint32_t> ArText;

static inline void ar_decode(const char* b, const char* e, ArText& out)
{
    out.clear();
    while (b < e) {
        const unsigned char c = (unsigned char)*b;
        int n = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
        if (!n || e - b < n) { out.push_back(0xFFFD); b++; continue; }
        uint32_t v = n == 1 ? c : c & (0x7Fu >> n);
        int i = 1;
        for (; i < n && ((unsigned char)b[i] >> 6) == 2; i++) v = v << 6 | ((unsigned char)b[i] & 63u);
        if (i < n) { out.push_back(0xFFFD); b++; continue; }
        out.push_back(v);
        b += n;
    }
}
static inline void ar_put(std::string& s, uint32_t c)
{
    if (c < 0x80) s += (char)c;
    else if (c < 0x800) { s += (char)(0xC0 | c >> 6); s += (char)(0x80 | (c & 63)); }
    else if (c < 0x10000) { s += (char)(0xE0 | c >> 12); s += (char)(0x80 | (c >> 6 & 63)); s += (char)(0x80 | (c & 63)); }
    else { s += (char)(0xF0 | c >> 18); s += (char)(0x80 | (c >> 12 & 63)); s += (char)(0x80 | (c >> 6 & 63)); s += (char)(0x80 | (c & 63)); }
}

/* A setting's value that names Arabic: "ar" or "arabic", in any case. */
static inline bool ar_named(const char* v)
{
    static const char kName[] = "arabic";
    int n = 0;
    while (v && v[n] && n < 7 && (v[n] | 32) == kName[n]) n++;
    return v && !v[n] && (n == 2 || n == 6);
}
/* Is the menu in Arabic? menu: PS3_MENU_LANG (auto | en | ar), text: PS3_TEXT_LANG, the language of the game's text. A language that
 * was chosen for the menu wins; automatic (also: not set, or a word it does not know) follows the game's text. */
static inline bool ar_menu(const char* menu, const char* text)
{
    if (ar_named(menu)) return true;
    const bool en = menu && (menu[0] | 32) == 'e' && (menu[1] | 32) == 'n';         /* en, english */
    return !en && ar_named(text);
}

static inline bool ar_mark(uint32_t c) { return (c >= 0x064B && c <= 0x065F) || c == 0x0670; }        /* a sign over or under a letter */
static inline bool ar_hidden(uint32_t c) { return (c >= 0x200C && c <= 0x200F) || (c >= 0x202A && c <= 0x202E) || (c >= 0x2066 && c <= 0x2069) || c == 0xFEFF; }
static inline bool ar_rtl(uint32_t c)
{
    return !(c >= 0x0660 && c <= 0x066C) && ((c >= 0x0590 && c <= 0x08FF) || (c >= 0xFB1D && c <= 0xFDFF) || (c >= 0xFE70 && c <= 0xFEFC));
}
static inline bool ar_has(const char* b, const char* e)      /* any Arabic (or joined Arabic) letter: D8..DB xx, EF AC.. / EF B9.. */
{
    for (; b < e; b++) {
        const unsigned char c = (unsigned char)*b;
        if (c < 0xD6) continue;
        if (c <= 0xDF) return true;
        if (c == 0xEF && e - b >= 3) { const unsigned char d = (unsigned char)b[1]; if ((d >= 0xAC && d <= 0xB7) || (d >= 0xB9 && d <= 0xBB)) return true; }
    }
    return false;
}

/* A letter's joined forms: alone, at the end, at the start, in the middle (in this order from `form` on).
 * n = 4: it joins on both sides; 2: only to the letter before it; 1: never. 0: not a letter of the table. */
struct ArLetter { uint16_t form; uint8_t n; };
static inline ArLetter ar_letter(uint32_t c)
{
    static const ArLetter k[] = {      /* U+0621 .. U+064A */
        { 0xFE80, 1 }, { 0xFE81, 2 }, { 0xFE83, 2 }, { 0xFE85, 2 }, { 0xFE87, 2 }, { 0xFE89, 4 }, { 0xFE8D, 2 }, { 0xFE8F, 4 },
        { 0xFE93, 2 }, { 0xFE95, 4 }, { 0xFE99, 4 }, { 0xFE9D, 4 }, { 0xFEA1, 4 }, { 0xFEA5, 4 }, { 0xFEA9, 2 }, { 0xFEAB, 2 },
        { 0xFEAD, 2 }, { 0xFEAF, 2 }, { 0xFEB1, 4 }, { 0xFEB5, 4 }, { 0xFEB9, 4 }, { 0xFEBD, 4 }, { 0xFEC1, 4 }, { 0xFEC5, 4 },
        { 0xFEC9, 4 }, { 0xFECD, 4 }, { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0x0640, 3 }, { 0xFED1, 4 }, { 0xFED5, 4 },
        { 0xFED9, 4 }, { 0xFEDD, 4 }, { 0xFEE1, 4 }, { 0xFEE5, 4 }, { 0xFEE9, 4 }, { 0xFEED, 2 }, { 0xFEEF, 2 }, { 0xFEF1, 4 } };
    if (c >= 0x0621 && c <= 0x064A) return k[c - 0x0621];
    switch (c) {                       /* letters of names from other languages */
    case 0x0671: return { 0xFB50, 2 };
    case 0x067E: return { 0xFB56, 4 };
    case 0x0686: return { 0xFB7A, 4 };
    case 0x0698: return { 0xFB8A, 2 };
    case 0x06A4: return { 0xFB6A, 4 };
    case 0x06A9: return { 0xFB8E, 4 };
    case 0x06AF: return { 0xFB92, 4 };
    case 0x06CC: return { 0xFBFC, 4 };
    }
    return { 0, 0 };
}

static inline std::string ar_join(const char* b, const char* e)
{
    ArText t;
    ar_decode(b, e, t);
    std::string out;
    out.reserve((size_t)(e - b) + 16);
    bool open = false;                 /* the letter before joins to this one */
    for (size_t i = 0; i < t.size(); i++) {
        const uint32_t c = t[i];
        if (ar_mark(c)) { ar_put(out, c); continue; }
        if (c == 0x200C) { open = false; continue; }           /* "do not join here" */
        if (ar_hidden(c)) continue;
        const ArLetter l = ar_letter(c);
        if (!l.n) { ar_put(out, c); open = false; continue; }
        size_t j = i + 1;
        while (j < t.size() && ar_mark(t[j])) j++;
        const uint32_t nx = j < t.size() ? t[j] : 0;
        if (c == 0x0644 && (nx == 0x0622 || nx == 0x0623 || nx == 0x0625 || nx == 0x0627)) {        /* lam + alef: one letter */
            const uint32_t f = nx == 0x0622 ? 0xFEF5 : nx == 0x0623 ? 0xFEF7 : nx == 0x0625 ? 0xFEF9 : 0xFEFB;
            ar_put(out, f + (open ? 1u : 0u));
            for (size_t m = i + 1; m < j; m++) ar_put(out, t[m]);
            i = j;
            open = false;
            continue;
        }
        const bool next = l.n >= 3 && ar_letter(nx).n >= 2;
        const bool prev = open && l.n >= 2;
        if (l.n == 3) ar_put(out, l.form);                     /* the stretching line: one form */
        else ar_put(out, l.form + (prev && next ? 3u : next ? 2u : prev ? 1u : 0u));
        open = l.n >= 3;
    }
    return out;
}

static inline uint32_t ar_flip(uint32_t c)                      /* a sign that opens to the other side in Arabic */
{
    static const uint16_t k[][2] = { { '(', ')' }, { '[', ']' }, { '{', '}' }, { '<', '>' }, { 0xAB, 0xBB }, { 0x2039, 0x203A }, { 0x2264, 0x2265 },
                                     { 0x2190, 0x2192 } };
    for (const auto& p : k) { if (c == p[0]) return p[1]; if (c == p[1]) return p[0]; }
    return c;
}

/* `arabic`: the paragraph has Arabic in it (a line of it may have none); false: the line is a Latin one, all of it left to right */
static inline std::string ar_line(const char* b, const char* e, bool arabic, bool mirrored)
{
    ArText t;
    ar_decode(b, e, t);
    const size_t n = t.size();
    std::vector<char> k(n, 'N');       /* L from left to right (words and numbers), R Arabic, N not yet known */
    const auto digit = [&](size_t i) { return i < n && ((t[i] >= '0' && t[i] <= '9') || (t[i] >= 0x0660 && t[i] <= 0x0669)); };
    if (!arabic) {                     /* signs alone ("<", "...") have no words to go by: they turn with the page */
        arabic = true;
        for (size_t i = 0; i < n; i++) if (digit(i) || (t[i] >= 'a' && t[i] <= 'z') || (t[i] >= 'A' && t[i] <= 'Z') || (t[i] >= 0xC0 && t[i] < 0x2000)) { arabic = false; break; }
    }
    if (!arabic) k.assign(n, 'L');
    else {
        for (size_t i = 0; i < n; i++) {
            const uint32_t c = t[i];
            if (ar_mark(c)) k[i] = i ? k[i - 1] : 'R';
            else if (ar_rtl(c)) k[i] = 'R';
            else if (digit(i) || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' || (c >= 0xC0 && c != 0xD7 && c != 0xF7 && c < 0x2000)
                     || (c >= 0x2C00 && c < 0xFB00 && !(c >= 0x3000 && c <= 0x3003)) || (c >= 0xFF10 && c != 0xFFFD)) k[i] = 'L';
        }
        const auto start = [&](size_t i) { return !i || t[i - 1] == ' ' || t[i - 1] == '(' || t[i - 1] == '[' || t[i - 1] == 0xA0; };
        for (size_t i = 0; i < n; i++) {                       /* a sign that belongs to its number or its word */
            const uint32_t c = t[i];
            if (k[i] != 'N') continue;
            if ((c == '%' || c == 0xB0 || c == 0x2030) && i && digit(i - 1)) k[i] = 'L';
            else if ((c == '+' || c == '-' || c == 0x2212 || c == 0xB1 || c == '~' || c == 0x2248 || c == '#' || c == '$' || c == '.') && start(i) && digit(i + 1)) k[i] = 'L';
            else if ((c == '-' || c == '.') && start(i) && i + 1 < n && k[i + 1] == 'L') k[i] = 'L';      /* -Switch, .iso */
        }
        std::vector<size_t> st;                                /* a pair of brackets goes one way, both of them */
        std::vector<std::pair<size_t, size_t>> pairs;
        for (size_t i = 0; i < n; i++) {
            const uint32_t c = t[i];
            if (c == '(' || c == '[' || c == '{' || c == '<' || c == 0xAB) st.push_back(i);
            else if (c == ')' || c == ']' || c == '}' || c == '>' || c == 0xBB)
                for (size_t j = st.size(); j-- > 0; ) if (t[st[j]] == ar_flip(c)) { pairs.push_back({ st[j], i }); st.resize(j); break; }
        }
        for (size_t i = 0; i < pairs.size(); i++)              /* in the order they open */
            for (size_t j = i + 1; j < pairs.size(); j++) if (pairs[j].first < pairs[i].first) std::swap(pairs[i], pairs[j]);
        for (const auto& p : pairs) {
            bool l = false, r = false;
            for (size_t i = p.first + 1; i < p.second; i++) { l |= k[i] == 'L'; r |= k[i] == 'R'; }
            char w = r ? 'R' : 'N';
            if (l && !r) {
                w = 'R';
                for (size_t i = p.first; i-- > 0; ) if (k[i] != 'N') { w = k[i]; break; }
            }
            if (w != 'N') k[p.first] = k[p.second] = w;
        }
        for (size_t i = 0; i < n; ) {                          /* what stands between two Latin words is Latin, all else Arabic */
            if (k[i] != 'N') { i++; continue; }
            size_t j = i;
            while (j < n && k[j] == 'N') j++;
            const char w = i && j < n && k[i - 1] == 'L' && k[j] == 'L' ? 'L' : 'R';
            for (; i < j; i++) k[i] = w;
        }
    }
    ArText o;
    o.reserve(n);
    for (size_t i = 0; i < n; ) {
        size_t j = i;
        while (j < n && k[j] == k[i]) j++;
        if (k[i] == 'L') for (size_t m = j; m-- > i; ) o.push_back(t[m]);
        else for (size_t m = i; m < j; m++) o.push_back(ar_flip(t[m]));
        i = j;
    }
    std::string out;
    out.reserve((size_t)(e - b));
    if (mirrored) for (uint32_t c : o) ar_put(out, c);
    else for (size_t i = o.size(); i-- > 0; ) ar_put(out, o[i]);
    return out;
}
#endif
