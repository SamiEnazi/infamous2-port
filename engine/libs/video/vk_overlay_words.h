/* The menu's words in another language: assets/lang/<language>/menu.txt, looked up by the English text. No ImGui.
 *
 * The file (tools/menu_lang.py build makes it):      en: This display: %d Hz.
 *                                                    ar: هذه الشاشة: %d Hz.        (or zh: ..., pt: ..., es: ...)
 * UTF-8, one pair of lines each, "\n" in a text is a new line, lines that begin with # are remarks.
 * An English text with places (%d %u %.1f %x %s) stands for every text that is made from it: the finished text is matched
 * against it, and the numbers and names go into the translation by their place (the same order, or numbered: %2$s). A name
 * that is itself in the file is translated too. So the source keeps its English formats, whoever puts the text together.
 * A text that is not there whole is tried line by line, sentence by sentence, as "name: value" and as a list. Else it stays
 * English and is told once to `gap`. */
#ifndef VK_OVERLAY_WORDS_H
#define VK_OVERLAY_WORDS_H
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <functional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include "vk_overlay_cn.h"

/* A setting's value that names Portuguese: pt, pt-br, pt_BR, pt-pt, and the game's names for its two, brazilian and portuguese, in any case.
 * The menu has one Portuguese, the Brazilian one. */
static inline bool pt_named(const char* v)
{
    static const char* const k[] = { "pt", "pt-br", "pt-pt", "brazilian", "portuguese" };
    for (const char* n : k) {
        size_t i = 0;
        for (; v && v[i] && n[i]; i++) if ((v[i] == '_' ? '-' : tolower((unsigned char)v[i])) != n[i]) break;
        if (v && !v[i] && !n[i]) return true;
    }
    return false;
}
/* The same for Spanish: es, es-419, es_MX and every other country's, and the game's names for its two, spanish and latino. The menu has one, meant for both. */
static inline bool es_named(const char* v)
{
    if (!v || !*v) return false;
    for (const char* n : { "spanish", "latino" }) {
        size_t i = 0;
        while (v[i] && tolower((unsigned char)v[i]) == n[i]) i++;
        if (!v[i] && !n[i]) return true;
    }
    return tolower((unsigned char)v[0]) == 'e' && tolower((unsigned char)v[1]) == 's' && (!v[2] || v[2] == '-' || v[2] == '_');
}
/* big letters: a-z and, in UTF-8, the Latin ones with an accent (U+00E0 to U+00FE: C3 A0 to C3 BE, but not the division sign) */
static inline std::string latin_upper(std::string s)
{
    for (size_t i = 0; i < s.size(); i++) {
        const unsigned char c = (unsigned char)s[i], d = i + 1 < s.size() ? (unsigned char)s[i + 1] : 0;
        if (c >= 'a' && c <= 'z') s[i] = (char)(c - 32);
        else if (c == 0xC3 && d >= 0xA0 && d <= 0xBE && d != 0xB7) s[++i] = (char)(d - 32);
    }
    return s;
}

class MenuWords {
public:
    std::function<void(const std::string&)> gap;
    bool careful = false;                         /* a form of hardly any words takes only names and what is known (texts that may not be ours) */

    int load(const char* text, size_t n)          /* how many texts; what was there before is gone */
    {
        exact_.clear(); lower_.clear(); forms_.clear(); told_.clear();
        chinese_ = latin_ = false;
        std::string en;
        for (size_t i = 0; i < n; ) {
            size_t e = i;
            while (e < n && text[e] != '\n') e++;
            std::string l(text + i, e - i);
            i = e + 1;
            if (!l.empty() && l.back() == '\r') l.pop_back();
            if (!l.compare(0, 3, "\xEF\xBB\xBF")) l.erase(0, 3);
            if (l.size() < 5 || l[2] != ':' || l[3] != ' ') continue;
            const std::string v = unescape(l.substr(4));
            if (!l.compare(0, 2, "en")) { en = v; continue; }
            if (en.empty() || v.empty()) continue;
            chinese_ |= !l.compare(0, 2, "zh");
            latin_ |= !l.compare(0, 2, "pt") || !l.compare(0, 2, "es");
            Form f;
            if (parse(en, f)) { f.to = v; forms_.push_back(f); }
            else { exact_[en] = v; lower_.emplace(low(en), v); }
            en.clear();
        }
        std::stable_sort(forms_.begin(), forms_.end(), [](const Form& a, const Form& b) { return a.fixed > b.fixed; });
        return (int)(exact_.size() + forms_.size());
    }
    bool empty() const { return exact_.empty() && forms_.empty(); }
    const char* comma() const { return latin_ ? ", " : chinese_ ? "\xE3\x80\x81" : "\xD8\x8C "; }        /* between the names of a list: 、 or the Arabic one */

    /* `s` in the other language, or false: it is not there */
    bool find(const std::string& s, std::string& out) const { return s.size() < 2000 && look(s, out, 0); }

    /* the same, and a text that should have been there is told to `gap`, once */
    bool find_or_tell(const std::string& s, std::string& out)
    {
        if (find(s, out)) return true;
        if (gap && is_text(s) && told_.size() < 500) {
            std::string k;
            for (char c : s) if (!isdigit((unsigned char)c)) k += c;
            if (told_.insert(k).second) gap(s);
        }
        return false;
    }

    static bool is_text(const std::string& s)     /* words, not a name, a path or a key: three small letters in a row, and no lone path */
    {
        int run = 0;
        bool words = false;
        for (char c : s) { run = c >= 'a' && c <= 'z' ? run + 1 : 0; words |= run >= 3; }
        return words && (s.find(' ') != std::string::npos || s.find_first_of("/\\._") == std::string::npos);
    }

private:
    struct Form {
        std::vector<std::string> lit;             /* the fixed pieces: one more than places */
        std::string kind;                         /* a place each: d number, x hexadecimal, s any text */
        std::string to;
        int fixed = 0, letters = 0;               /* characters, and letters, in the fixed pieces */
    };
    std::unordered_map<std::string, std::string> exact_, lower_;
    std::vector<Form> forms_;
    std::unordered_set<std::string> told_;
    bool chinese_ = false;                        /* the file's lines are zh: no space after a sentence, signs of full width */
    bool latin_ = false;                          /* the file's lines are pt or es: they have big letters, and the English signs */

    static std::string low(std::string s) { for (char& c : s) c = (char)tolower((unsigned char)c); return s; }
    static std::string unescape(const std::string& s)
    {
        std::string o;
        for (size_t i = 0; i < s.size(); i++) {
            if (s[i] == '\\' && i + 1 < s.size() && (s[i + 1] == 'n' || s[i + 1] == '\\')) { o += s[i + 1] == 'n' ? '\n' : '\\'; i++; }
            else o += s[i];
        }
        return o;
    }
    /* a place at s[i] == '%': its length, its kind, its number ("%2$s": 2; else 0). 0: a plain percent sign */
    static size_t place(const std::string& s, size_t i, char* kind, int* number)
    {
        size_t j = i + 1;
        *number = 0;
        size_t d = j;
        while (d < s.size() && isdigit((unsigned char)s[d])) d++;
        if (d > j && d < s.size() && s[d] == '$') { *number = atoi(s.c_str() + j); j = d + 1; }
        while (j < s.size() && strchr("-+#0", s[j])) j++;
        while (j < s.size() && isdigit((unsigned char)s[j])) j++;
        if (j < s.size() && s[j] == '.') { j++; while (j < s.size() && isdigit((unsigned char)s[j])) j++; }
        while (j < s.size() && strchr("hlz", s[j])) j++;
        if (j >= s.size() || !s[j] || !strchr("diufgxXs", s[j])) return 0;
        *kind = s[j] == 's' ? 's' : s[j] == 'x' || s[j] == 'X' ? 'x' : 'd';
        return j + 1 - i;
    }
    static bool parse(const std::string& s, Form& f)
    {
        std::string lit;
        for (size_t i = 0; i < s.size(); ) {
            char k = 0;
            int num = 0;
            const size_t n = s[i] == '%' ? place(s, i, &k, &num) : 0;
            if (n) { f.lit.push_back(lit); lit.clear(); f.kind += k; i += n; }
            else lit += s[i++];
        }
        f.lit.push_back(lit);
        for (const std::string& l : f.lit) { f.fixed += (int)l.size(); for (char c : l) f.letters += isalpha((unsigned char)c) != 0; }
        return !f.kind.empty();
    }
    static size_t number(const std::string& s, size_t i, bool hex)      /* how long the number at i is */
    {
        size_t j = i;
        if (!hex && j < s.size() && (s[j] == '-' || s[j] == '+')) j++;
        const size_t d = j;
        if (hex) { while (j < s.size() && isxdigit((unsigned char)s[j])) j++; return j - i; }
        while (j < s.size() && isdigit((unsigned char)s[j])) j++;
        if (j == d) return 0;
        const auto digit = [&](size_t k) { return k < s.size() && isdigit((unsigned char)s[k]); };
        while (j < s.size() && s[j] == ',' && digit(j + 1) && digit(j + 2) && digit(j + 3) && !digit(j + 4)) j += 4;     /* 1,204 */
        if (j + 1 < s.size() && s[j] == '.' && isdigit((unsigned char)s[j + 1])) { j++; while (j < s.size() && isdigit((unsigned char)s[j])) j++; }
        return j - i;
    }
    static bool match(const Form& f, const std::string& s, size_t at, size_t i, std::vector<std::string>& got)
    {
        const std::string& l = f.lit[i];
        if (s.compare(at, l.size(), l)) return false;
        at += l.size();
        if (i == f.kind.size()) return at == s.size();
        if (f.kind[i] != 's') {
            const size_t n = number(s, at, f.kind[i] == 'x');
            if (!n) return false;
            got[i] = s.substr(at, n);
            return match(f, s, at + n, i + 1, got);
        }
        const std::string& nx = f.lit[i + 1];
        if (i + 1 == f.kind.size() && nx.empty()) { got[i] = s.substr(at); return !got[i].empty(); }
        for (size_t e = at + 1; e <= s.size(); e++) {
            if (!nx.empty()) { e = s.find(nx, e); if (e == std::string::npos) return false; }
            if (match(f, s, e, i + 1, got)) { got[i] = s.substr(at, e - at); return true; }
        }
        return false;
    }
    static bool more_than_one(const std::string& s)                     /* "the new version. Check the connection": a sentence ends inside */
    {
        for (size_t i = 1; i + 2 < s.size(); i++) if (s[i] == '.' && s[i + 1] == ' ' && isupper((unsigned char)s[i + 2])) return true;
        return false;
    }
    static bool lettered(const std::string& s) { for (char c : s) if (isalpha((unsigned char)c)) return true; return false; }

    bool look(const std::string& s, std::string& out, int depth, bool whole = false, bool known = false) const   /* whole: not from pieces; known: every word of it */
    {
        size_t a = 0, b = s.size();
        while (a < b && isspace((unsigned char)s[a])) a++;
        while (b > a && isspace((unsigned char)s[b - 1])) b--;
        if (a == b) return false;
        if (a || b < s.size()) {                  /* the spaces around it stay */
            std::string in;
            if (!look(s.substr(a, b - a), in, depth, whole, known)) return false;
            out = s.substr(0, a) + in + s.substr(b);
            return true;
        }
        if (!lettered(s)) return false;
        auto it = exact_.find(s);
        if (it != exact_.end()) { out = it->second; return true; }
        it = lower_.find(low(s));                 /* (the header's big letters) */
        if (it != lower_.end()) { out = latin_ && low(s) != s && latin_upper(s) == s ? latin_upper(it->second) : it->second; return true; }
        if (depth > 5) return false;
        std::string x, y;
        size_t p = s.find('\n');
        if (p != std::string::npos && !whole) {             /* line by line; a line that is not there stays */
            const std::string l = s.substr(0, p), r = s.substr(p + 1);
            const bool u = look(l, x, depth), v = look(r, y, depth);
            if (!u && !v) return false;
            out = (u ? x : l) + "\n" + (v ? y : r);
            return true;
        }
        std::string late;                         /* a form whose name swallowed the next sentence: only when the sentences by themselves are not there */
        for (int strict = 1; strict >= (known ? 1 : 0); strict--) for (const Form& f : forms_) {         /* first a form whose words are all known */
            std::vector<std::string> got(f.kind.size());
            if (!match(f, s, 0, 0, got)) continue;
            bool ok = true, more = false;
            for (size_t i = 0; i < got.size() && ok; i++) {
                if (f.kind[i] != 's' || !lettered(got[i])) continue;
                if (look(got[i], x, depth + 1)) got[i] = x;
                else if (strict && is_text(got[i])) ok = false;
                /* a form of hardly any words ("%s and %s") fits too much: only what is short, or known */
                else if (careful && f.letters <= 3 && is_text(got[i])) ok = false;
                else if (f.letters <= 3 && f.kind.find('d') == std::string::npos && std::count(got[i].begin(), got[i].end(), ' ') > 3) ok = false;
                else if (!f.letters) ok = false;
                else if (more_than_one(got[i])) more = true;
            }
            if (ok && !more) { out = fill(f.to, got); return true; }
            if (ok && late.empty()) late = fill(f.to, got);
        }
        if (whole) { out = late; return !late.empty(); }
        const auto cut = [&](size_t at, bool all) {
            if (s[at] != ' ' || !strchr(".!?", s[at - 1]) || !look(s.substr(0, at), x, depth + 1, true, all) || !look(s.substr(at + 1), y, depth + 1)) return false;
            out = x + (chinese_ ? "" : " ") + y;
            return true;
        };
        for (p = s.size(); p-- > 1; ) if (cut(p, true)) return true;      /* sentence by sentence: the longest known start first, */
        for (p = 1; p < s.size(); p++) if (cut(p, false)) return true;    /* else the shortest with a name or so in it */
        if (!late.empty()) { out = late; return true; }
        p = s.find(": ");                         /* "name: value" */
        if (p != std::string::npos && look(s.substr(0, p), x, depth + 1, true)) {
            const std::string r = s.substr(p + 2);
            const char* const is = chinese_ ? "\xEF\xBC\x9A" : ": ";       /* ： */
            if (!lettered(r)) { out = x + is + r; return true; }
            if (look(r, y, depth + 1)) { out = x + is + y; return true; }
        }
        for (const char* sep : { ", ", " \xC2\xB7 " }) {         /* a list, or "Cross · Key": names (L1, DLSS) may stay, words may not */
            const size_t w = strlen(sep);
            if (s.find(sep) == std::string::npos) continue;
            std::string o;
            int there = 0;
            bool ok = true;
            for (size_t q = 0; ok; ) {
                const size_t e = s.find(sep, q);
                const std::string part = s.substr(q, e == std::string::npos ? e : e - q);
                if (look(part, x, depth + 1, true)) { o += x; there++; }
                else if (is_text(part)) ok = false;
                else o += part;
                if (e == std::string::npos) break;
                o += *sep == ',' ? comma() : sep;
                q = e + w;
            }
            if (ok && there) { out = o; return true; }
        }
        return false;
    }
    /* Chinese: a space stands beside a number or a Latin name, not between two of its own letters; where a name goes in, that shows only now */
    void add(std::string& o, const std::string& s) const
    {
        size_t a = 0;
        while (a < s.size() && s[a] == ' ') a++;
        const size_t e = o.find_last_not_of(' ');
        if (chinese_ && a < s.size() && e != std::string::npos && e >= 2 && a + (o.size() - 1 - e) == 1 &&
            cn_has(o.data() + e - 2, o.data() + e + 1) && cn_has(s.data() + a, s.data() + (std::min)(s.size(), a + 3))) { o.resize(e + 1); o.append(s, a, std::string::npos); }
        else o += s;
    }
    std::string fill(const std::string& to, const std::vector<std::string>& got) const
    {
        std::string o, piece;
        size_t next = 0;
        for (size_t i = 0; i < to.size(); ) {
            char k = 0;
            int num = 0;
            const size_t n = to[i] == '%' ? place(to, i, &k, &num) : 0;
            if (!n) { piece += to[i++]; continue; }
            const size_t w = num > 0 ? (size_t)num - 1 : next++;
            add(o, piece);
            piece.clear();
            if (w < got.size()) add(o, got[w]);
            i += n;
        }
        add(o, piece);
        return o;
    }
};
#endif
