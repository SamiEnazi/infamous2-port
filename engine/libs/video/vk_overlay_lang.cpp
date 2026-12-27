/* The F2 menu in Arabic and in Chinese: see vk_overlay_lang.h. */
#include "vk_overlay_lang.h"
#include "imgui_internal.h"
#include "vk_overlay_ar.h"
#include "vk_overlay_cn.h"
#include "vk_overlay_words.h"

#include <SDL3/SDL.h>
#include <float.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <atomic>
#include <string>
#include <unordered_map>
#include <vector>
#ifdef _WIN32
extern "C" __declspec(dllimport) unsigned short __stdcall GetUserDefaultUILanguage(void);
#endif

static const float kLineStep = 1.25f;                           /* between the lines of a paragraph */
static const float kArabicSize = 1.1f;                          /* its small letters are smaller than Latin ones of the same size */
static const float kChineseSize = 1.06f;                        /* its letters are full of strokes: a little larger */
static const float kChineseStep = 1.1f;
static const char* const kLangName[VK_OV_LANGS] = { "English", "Arabic", "Chinese", "Spanish", "Portuguese" };
static const char* const kFolder[VK_OV_LANGS] = { "", "ar", "zh", "es", "pt" };
static int s_lang = VK_OV_EN;                                   /* what is drawn */
static int s_want = VK_OV_EN;                                   /* what was set: Chinese comes when its letters are there */
static bool s_words_only;                                       /* vk_ov_lang_words: s_lang is for the system's windows, nothing is drawn yet */
static bool s_loaded[VK_OV_LANGS], s_faces, s_want_faces, s_inside;
static bool s_game;                                             /* vk_ov_lang_game */
static int s_names;                                             /* > 0: VkOvNames */
static int s_as_is;                                             /* > 0: VkOvNames(true) */
static MenuWords s_words[VK_OV_LANGS];                                    /* by language; Chinese: the reading thread's until s_cn says it is there */
static std::unordered_map<std::string, std::string> s_shown;    /* a text -> what is drawn for it (joined, in reading order) */
static std::string s_fonts;
static ImFont* s_face[4];                                       /* regular, semibold, bold, regular again */

/* the system's own language is simplified Chinese (PS3_HOST_LANG=zh-CN: a test says so) */
static bool host_chinese(void)
{
    static const bool is = [] {
        std::string v;
#ifdef _WIN32
        static const char* const from[] = { "PS3_HOST_LANG" };
#else
        static const char* const from[] = { "PS3_HOST_LANG", "LC_ALL", "LC_MESSAGES", "LANG" };
#endif
        for (const char* n : from) if (v.empty()) { const char* e = getenv(n); v = e ? e : ""; }
        if (!v.empty()) return cn_named(v.substr(0, v.find_first_of(".@")).c_str());
#ifdef _WIN32
        const unsigned id = GetUserDefaultUILanguage(), sub = id >> 10;             /* not Taiwan, Hong Kong, Macao, Hant: as cellSysutil.c */
        return (id & 0x3FFu) == 0x04 && sub != 0x01 && sub != 0x03 && sub != 0x05 && sub != 0x1F;
#else
        return false;
#endif
    }();
    return is;
}
/* Spanish or Portuguese by a setting's value or a system's locale: es, es-419, es_MX, spanish, latino; pt, pt-br, portuguese, brazilian */
static int latin_named(const char* v)
{
    if (!v || !v[0]) return VK_OV_EN;
    static const struct { const char* n; int lang; } k[] = { { "spanish", VK_OV_ES }, { "latino", VK_OV_ES }, { "portuguese", VK_OV_PT }, { "brazilian", VK_OV_PT } };
    for (const auto& e : k) if (!SDL_strcasecmp(v, e.n)) return e.lang;
    if (v[1] && v[2] && v[2] != '-' && v[2] != '_' && v[2] != '.' && v[2] != '@') return VK_OV_EN;
    return !SDL_strncasecmp(v, "es", 2) ? VK_OV_ES : !SDL_strncasecmp(v, "pt", 2) ? VK_OV_PT : VK_OV_EN;
}
static int host_latin(void)
{
    static const int is = [] {
#ifdef _WIN32
        const char* const e = getenv("PS3_HOST_LANG");
        if (e && *e) return latin_named(e);
        const unsigned id = GetUserDefaultUILanguage() & 0x3FFu;
        return id == 0x0A ? (int)VK_OV_ES : id == 0x16 ? (int)VK_OV_PT : (int)VK_OV_EN;
#else
        for (const char* n : { "PS3_HOST_LANG", "LC_ALL", "LC_MESSAGES", "LANG" }) { const char* e = getenv(n); if (e && *e) return latin_named(e); }
        return (int)VK_OV_EN;
#endif
    }();
    return is;
}
int vk_ov_lang_parse(const char* v) { return ar_named(v) ? VK_OV_AR : cn_named(v) ? VK_OV_ZH : latin_named(v); }
int vk_ov_lang_pick(const char* menu, const char* text)
{
    if (cn_named(menu)) return VK_OV_ZH;
    if (const int l = latin_named(menu)) return l;
    if (ar_menu(menu, text)) return VK_OV_AR;
    const bool en = menu && (menu[0] | 32) == 'e' && (menu[1] | 32) == 'n';
    if (en) return VK_OV_EN;
    if (cn_named(text)) return VK_OV_ZH;
    if (const int l = latin_named(text)) return l;
    return host_chinese() ? VK_OV_ZH : host_latin();
}
int vk_ov_lang(void) { return s_lang; }
bool vk_ov_rtl(void) { return s_lang == VK_OV_AR; }
bool vk_ov_latin(void) { return s_lang == VK_OV_ES || s_lang == VK_OV_PT; }
const char* vk_ov_comma(void) { return s_lang == VK_OV_EN ? ", " : s_words[s_lang].comma(); }

static bool read_file(const std::string& p, std::string& out)
{
    size_t n = 0;
    void* d = SDL_LoadFile(p.c_str(), &n);                      /* UTF-8 paths on Windows too */
    if (!d) return false;
    out.assign((const char*)d, n);
    SDL_free(d);
    return true;
}

/* A text of the menu without a translation: the first ones in the log, all of them in the file PS3_MENU_LANG_GAPS names. */
static void gap(const std::string& s)
{
    if (s == "Debug" || !s.compare(0, 5, "Espa\xC3") || !s.compare(0, 7, "Portugu")) return;                                   /* (the window ImGui makes for itself) */
    static int n;
    static const char* const file = getenv("PS3_MENU_LANG_GAPS");
    std::string l;
    for (char c : s) { if (c == '\n') l += "\\n"; else l += c; }
    if (++n <= 20) fprintf(stderr, "[lang] no %s for: %s%s\n", kLangName[s_lang], l.c_str(), n == 20 ? " (the last one told here)" : "");
    if (!file || !*file) return;
    if (SDL_IOStream* f = SDL_IOFromFile(file, "ab")) { l += '\n'; SDL_WriteIO(f, l.data(), l.size()); SDL_CloseIO(f); }
}

/* <port>/assets/lang/<ar|zh>/menu.txt, beside the program or up to four folders above it; PS3_LANG_DIR (the lang folder) wins */
static int read_words(int lang, std::string& t)
{
    const std::string file = std::string(kFolder[lang]) + "/menu.txt";
    std::string p;
    const char* e = getenv("PS3_LANG_DIR");
    if (e && *e) { p = std::string(e) + "/" + file; read_file(p, t); }
    else {
        const char* base = SDL_GetBasePath();
        std::string b = base ? base : "";
        for (int up = 0; up < 5 && !b.empty() && t.empty(); up++, b += "../") { p = b + "assets/lang/" + file; read_file(p, t); }
    }
    s_words[lang].gap = gap;
    const int n = s_words[lang].load(t.data(), t.size());
    if (n) fprintf(stderr, "[lang] the menu in %s: %d texts from %s\n", kLangName[lang], n, p.c_str());
    else fprintf(stderr, "[lang] the menu in %s: no assets/lang/%s found, the words stay English\n", kLangName[lang], file.c_str());
    return n;
}
static void load_words(int lang)
{
    if (s_loaded[lang]) return;
    s_loaded[lang] = true;
    std::string t;
    read_words(lang, t);
    if (lang != VK_OV_AR) s_words[lang].careful = true;         /* a trophy "Dazed and Defused" is a name, not "%s and %s" */
}

/* ---- Chinese: the PC's own fonts and the words, each read by a thread of its own; the frame only looks whether they are there ---- */
enum { CN_REGULAR, CN_BOLD, CN_WORDS };
enum { CN_NOT_ASKED, CN_READING, CN_THERE, CN_NONE };
struct CnFile { void* d; size_t n; int no; float high; std::atomic<int> st; };   /* a font: the file, the face in it, its line for a letter of size 1 */
static CnFile s_cn[3];
static VkOvCnFace s_cn_face[4];
static int s_cn_faces;
static bool s_cn_in[4];                                         /* the face has the letters */
static std::vector<ImWchar> s_cn_ahead;                         /* the letters of the notices: vk_ov_lang_begin */
static float s_cn_ahead_size;

static bool cn_font(CnFile& f, bool bold)
{
    std::string p, tried;
    const auto take = [&](const std::string& path, int no) {
        size_t n = 0;
        void* d = SDL_LoadFile(path.c_str(), &n);
        if (!d) return false;
        const float high = n < 0x7FFFFFFF ? cn_font_height((const unsigned char*)d, n, no) : 0.0f;
        if (high <= 0.0f) { fprintf(stderr, "[lang] not a font that can be drawn: %s\n", path.c_str()); SDL_free(d); return false; }
        f.d = d; f.n = n; f.no = no; f.high = high; p = path;
        return true;
    };
    const char* own = getenv("PS3_MENU_CN_FONT");               /* another font file; "none": as on a PC that has no such font */
    bool ok = own && *own && take(own, 0);
    if (!own || !*own)
        for (int i = 0; !ok; i++) {
            const std::string dir = cn_font_folder(i);
            if (dir.empty()) break;
            for (const CnFontFile* k = cn_fonts(bold); k->name && !ok; k++) ok = take(dir + k->name, k->no);
        }
    if (ok) fprintf(stderr, "[lang] Chinese letters, %s: %s, %.1f MB\n", bold ? "bold" : "regular", p.c_str(), (double)f.n / 1048576.0);
    return ok;
}
/* the letters the notices are made of: those of the file's parts about notices and saves */
static void cn_notice_letters(const std::string& t)
{
    ArText c;
    bool in = false;
    for (size_t i = 0; i < t.size(); ) {
        size_t e = t.find('\n', i);
        if (e == std::string::npos) e = t.size();
        const std::string l = t.substr(i, e - i);
        i = e + 1;
        if (!l.compare(0, 6, "# ----")) in = l.find("notice") != std::string::npos || l.find("saves") != std::string::npos;
        if (!in || l.compare(0, 4, "zh: ")) continue;
        ar_decode(l.data(), l.data() + l.size(), c);
        for (uint32_t u : c) if (cn_letter(u) && u < 0x10000) s_cn_ahead.push_back((ImWchar)u);
    }
    std::sort(s_cn_ahead.begin(), s_cn_ahead.end());
    s_cn_ahead.erase(std::unique(s_cn_ahead.begin(), s_cn_ahead.end()), s_cn_ahead.end());
}
static int SDLCALL cn_read(void* which)
{
    const int k = (int)(intptr_t)which;
    const Uint64 t0 = SDL_GetTicksNS();
    bool ok;
    if (k == CN_WORDS) { std::string t; ok = read_words(VK_OV_ZH, t) > 0; if (ok) cn_notice_letters(t); }
    else ok = cn_font(s_cn[k], k == CN_BOLD);
    fprintf(stderr, "[lang] Chinese, %s: %s after %.0f ms on a thread of its own\n", k == CN_WORDS ? "words" : k == CN_BOLD ? "bold letters" : "letters",
            ok ? "read" : "none", (double)(SDL_GetTicksNS() - t0) / 1e6);
    s_cn[k].st.store(ok ? CN_THERE : CN_NONE, std::memory_order_release);
    return 0;
}
static int cn_state(int k) { return s_cn[k].st.load(std::memory_order_acquire); }
static void cn_ask(int k)
{
    int st = CN_NOT_ASKED;
    if (!s_cn[k].st.compare_exchange_strong(st, CN_READING)) return;
    SDL_GetBasePath();                                          /* (SDL keeps it: the first call is this thread's) */
    SDL_Thread* t = SDL_CreateThread(cn_read, "menu-chinese", (void*)(intptr_t)k);
    if (t) SDL_DetachThread(t); else cn_read((void*)(intptr_t)k);
}
/* between two frames: what was read goes into its faces. A weight the PC does not have is drawn with the other one. */
static void cn_merge(void)
{
    for (int i = 0; i < s_cn_faces; i++) {
        int k = s_cn_face[i].bold ? CN_BOLD : CN_REGULAR;
        if (s_cn_in[i] || cn_state(k) == CN_NOT_ASKED) continue;
        if (cn_state(k) == CN_NONE) { k = k == CN_BOLD ? CN_REGULAR : CN_BOLD; cn_ask(k); }
        if (cn_state(k) != CN_THERE) continue;
        ImFontConfig c;
        c.MergeMode = true;
        c.DstFont = s_cn_face[i].font;
        c.FontNo = s_cn[k].no;
        c.FontDataOwnedByAtlas = false;                         /* (one file for several faces, kept until the program ends) */
        s_cn_in[i] = ImGui::GetIO().Fonts->AddFontFromMemoryTTF(s_cn[k].d, (int)s_cn[k].n, s_cn_face[i].em * s_cn[k].high, &c) != NULL;
        if (!s_cn_in[i]) s_cn[k].st.store(CN_NONE);
    }
}
static bool cn_ready(void)
{
    for (int i = 0; i < s_cn_faces; i++) if (!s_cn_in[i]) return false;
    return s_cn_faces > 0 && cn_state(CN_WORDS) == CN_THERE;
}
bool vk_ov_chinese_missing(void) { return cn_state(CN_REGULAR) == CN_NONE && cn_state(CN_BOLD) == CN_NONE; }
void vk_ov_lang_cn_faces(const VkOvCnFace* f, int n)
{
    s_cn_faces = 0;
    for (int i = 0; i < n && s_cn_faces < 4; i++) if (f[i].font) { s_cn_in[s_cn_faces] = false; s_cn_face[s_cn_faces++] = f[i]; }
}
void vk_ov_lang_ahead(int lang)
{
    if (lang != VK_OV_ZH) return;
    for (int k : { CN_WORDS, CN_REGULAR, CN_BOLD }) cn_ask(k);
}

void vk_ov_lang_faces(const char* fonts, ImFont* regular, ImFont* semibold, ImFont* bold, ImFont* plain)
{
    s_fonts = fonts ? fonts : "";
    s_face[0] = regular; s_face[1] = semibold; s_face[2] = bold; s_face[3] = plain;
    s_faces = false;
    const float em = 17.0f / 1.362f * kChineseSize;             /* (Noto Sans: a line of 17 px is for letters of 12.5) */
    const VkOvCnFace cn[4] = { { regular, false, em }, { semibold, true, em }, { bold, true, em }, { plain, false, em } };
    vk_ov_lang_cn_faces(cn, 4);
}

void vk_ov_lang_inside(int lang, const char* words, size_t n, bool tell)
{
    s_inside = true;
    s_loaded[lang] = true;
    if (lang == VK_OV_AR) s_faces = true;
    MenuWords& w = s_words[lang];
    if (tell) w.gap = gap;
    w.careful = true;                                           /* the scripts' lines are shown there */
    const int got = w.load(words, n);
    if (lang == VK_OV_ZH) s_cn[CN_WORDS].st.store(got ? CN_THERE : CN_NONE);
}
bool vk_ov_find(const char* t, std::string& out) { return s_words[s_lang].find(t, out); }

/* The Arabic letters go into the menu's own faces (they were made to stand beside them: tools/make_arabic_font.py). */
static void load_faces(void)
{
    if (s_faces || !s_face[0]) return;
    s_faces = true;
    static const char* const k[4] = { "Regular", "SemiBold", "Bold", "Regular" };
    int n = 0;
    for (int i = 0; i < 4; i++) {
        if (!s_face[i]) continue;
        std::string t;
        if (!read_file(s_fonts + "/NotoSansArabic/NotoSansArabic-" + k[i] + ".ttf", t)) continue;
        void* d = IM_ALLOC(t.size());                           /* the atlas frees it */
        memcpy(d, t.data(), t.size());
        ImFontConfig c;
        c.MergeMode = true;
        c.DstFont = s_face[i];
        n += ImGui::GetIO().Fonts->AddFontFromMemoryTTF(d, (int)t.size(), 17.0f * kArabicSize, &c) != NULL;
    }
    if (!n) { fprintf(stderr, "[lang] no Arabic letters: assets/fonts/NotoSansArabic is missing\n"); s_face[0] = NULL; }
}

/* SETTINGS -> AJUSTES: a text the menu wrote in big letters stays in them (Latin-1's small letters too: C3 A0 - C3 BE) */
static void big_letters(const std::string& en, std::string& t)
{
    int n = 0;
    for (char c : en) { if (c >= 'a' && c <= 'z') return; n += c >= 'A' && c <= 'Z'; }
    if (n < 3) return;
    for (size_t i = 0; i < t.size(); i++) {
        const unsigned char c = (unsigned char)t[i], p = i ? (unsigned char)t[i - 1] : 0;
        if (c >= 'a' && c <= 'z') t[i] = (char)(c - 32);
        else if (p == 0xC3 && c >= 0xA0 && c <= 0xBE && c != 0xB7) t[i] = (char)(c - 32);
    }
}

/* ---- ImGui's calls (imgui_internal.h ImTextHook) ---- */
static void shown(const char** b, const char** e)
{
    const size_t n = (size_t)(*e - *b);
    if (!n || n > 20000) return;
    const bool ar = ar_has(*b, *e);
    if (!ar && (s_as_is || (s_lang == VK_OV_ZH && cn_has(*b, *e)))) return;   /* somebody's own words, or Chinese already */
    static std::string key;
    key.assign(*b, n);
    auto it = s_shown.find(key);
    if (it == s_shown.end()) {
        std::string t;
        bool have = false;
        if (!ar) {
            MenuWords& w = s_words[s_lang];
            const bool was = w.careful;
            if (s_names) w.careful = true;                      /* (a trophy "Dazed and Defused" is a name, not "%s and %s") */
            have = s_names ? w.find(key, t) : w.find_or_tell(key, t);
            w.careful = was;
        }
        if (!have) t = key;
        else if (vk_ov_latin()) {
            big_letters(key, t);
            if (t != key) s_shown.emplace(t, t);                /* what vk_ov_tr gave comes by again when it is drawn: it is done */
        }
        if (ar_has(t.data(), t.data() + t.size())) t = ar_join(t.data(), t.data() + t.size());
        it = s_shown.emplace(key, t).first;
    }
    *b = it->second.data();
    *e = *b + it->second.size();
}

static void lines(ImFont* font, float size, const char** b, const char** e, float wrap, ImDrawTextFlags flags, bool mirrored)
{
    static std::string out;
    out.clear();
    const char* s = *b;
    const char* const end = *e;
    const char* para = s;                                       /* the end of the paragraph `s` is in */
    bool arabic = false, fresh = true;
    while (s < end) {
        if (fresh) {
            para = (const char*)memchr(s, '\n', (size_t)(end - s));
            if (!para) para = end;
            arabic = ar_has(s, para);
            fresh = false;
        }
        const char* l = wrap > 0.0f ? ImFontCalcWordWrapPositionEx(font, size, s, end, wrap, flags) : para;
        out += ar_line(s, l, arabic, mirrored);
        if (l >= end) break;
        out += '\n';
        s = wrap > 0.0f ? ImTextCalcWordWrapNextLineStart(l, end, flags) : l + 1;
        if (s > para) fresh = true;
    }
    *b = out.data();
    *e = *b + out.size();
}

const char* vk_ov_tr(const char* t)
{
    if (s_lang == VK_OV_EN || !t || !*t) return t;
    const char *b = t, *e = t + strlen(t);
    shown(&b, &e);
    return b;
}

void vk_ov_done(const std::string& t) { if (vk_ov_latin()) s_shown.emplace(t, t); }
const char* vk_ov_latin_name(int lang) { return lang == VK_OV_PT ? "Portugu\xC3\xAAs" : "Espa\xC3\xB1ol"; }
const char* vk_ov_arabic_name(void)
{
    static const char kName[] = "\xD8\xA7\xD9\x84\xD8\xB9\xD8\xB1\xD8\xA8\xD9\x8A\xD8\xA9";   /* العربية */
    if (s_lang == VK_OV_AR) return kName;
    if (!s_faces) { s_want_faces = true; return "Arabic"; }     /* the next frame has them */
    if (!s_face[0] && !s_inside) return "Arabic";
    static const std::string drawn = [] { const std::string j = ar_join(kName, kName + sizeof kName - 1); return ar_line(j.data(), j.data() + j.size(), true, false); }();
    return drawn.c_str();
}

bool vk_ov_chinese(const char* t)
{
    if (s_lang != VK_OV_ZH || !t) return false;
    t = vk_ov_tr(t);
    return cn_has(t, t + strlen(t));
}
const char* vk_ov_chinese_name(bool bold)
{
    static const char kName[] = "\xE7\xAE\x80\xE4\xBD\x93\xE4\xB8\xAD\xE6\x96\x87";   /* 简体中文 */
    if (s_lang == VK_OV_ZH) return kName;
    cn_ask(bold ? CN_BOLD : CN_REGULAR);                        /* a later frame has them */
    bool there = false;
    for (int i = 0; i < s_cn_faces; i++) if (s_cn_face[i].bold == bold) { if (!s_cn_in[i]) return "Chinese (simplified)"; there = true; }
    return there ? kName : "Chinese (simplified)";
}

/* The menu in English, the game in Arabic: only the texts with an Arabic letter in them (the game's questions, the saves' and trophies' names).
 * The menu in Chinese: its lines go through here for the same ones. */
static void shown_game(const char** b, const char** e) { if (ar_has(*b, *e)) shown(b, e); }
static void lines_game(ImFont* font, float size, const char** b, const char** e, float wrap, ImDrawTextFlags flags, bool mirrored)
{
    if (ar_has(*b, *e)) lines(font, size, b, e, wrap, flags, mirrored);
}
static void hooks(void)
{
    const bool ar = s_lang == VK_OV_AR, zh = s_lang == VK_OV_ZH;
    GImTextHook.Text = ar || zh || vk_ov_latin() ? shown : s_game ? shown_game : NULL;
    GImTextHook.Lines = ar ? lines : s_game ? lines_game : NULL;
    GImTextHook.LineStep = ar ? kLineStep : zh ? kChineseStep : 0.0f;
    GImTextHook.Break = zh ? cn_break : NULL;
}
void vk_ov_lang_game(bool arabic)
{
    if (arabic == s_game) return;
    s_game = arabic;
    if (arabic) s_want_faces = true;                            /* the next frame has them */
    hooks();
}

/* ---- the frame ---- */
static void settle(void)
{
    if (s_words_only) { s_words_only = false; s_lang = VK_OV_EN; s_shown.clear(); }
    cn_merge();
    int lang = s_want;
    if (lang == VK_OV_ZH && s_lang != VK_OV_ZH) {
        if (vk_ov_chinese_missing() || cn_state(CN_WORDS) == CN_NONE) {
            static bool told;
            if (!told) fprintf(stderr, "[lang] the menu stays English: %s\n", vk_ov_chinese_missing() ? "this PC has no font with Chinese letters (Microsoft YaHei; Noto Sans CJK or WenQuanYi)" : "its Chinese words are missing");
            told = true;
            lang = VK_OV_EN;
        }
        else if (!cn_ready()) return;                           /* what it was, until the letters are there */
    }
    if (lang == s_lang) return;
    s_lang = lang;
    s_shown.clear();
    if (lang == VK_OV_AR) { load_words(lang); load_faces(); }
    if (vk_ov_latin()) load_words(lang);
    hooks();
    fprintf(stderr, "[lang] the menu's language: %s\n", kLangName[lang]);
}
void vk_ov_lang_set(int lang)
{
    s_want = lang;
    vk_ov_lang_ahead(lang);
    settle();
}
void vk_ov_lang_words(int lang)
{
    if (lang != VK_OV_ZH) { vk_ov_lang_set(lang); return; }
    s_lang = lang;
    s_words_only = true;
}
bool vk_ov_lang_wait(int ms)
{
    const Uint64 end = SDL_GetTicks() + (Uint64)ms;
    for (;;) {
        bool reading = false;
        for (int k : { CN_REGULAR, CN_BOLD, CN_WORDS }) reading |= cn_state(k) == CN_READING;
        settle();
        if (!reading || SDL_GetTicks() >= end) return s_lang == s_want;
        SDL_Delay(2);
    }
}

void vk_ov_lang_input(float width, bool mirrored)
{
    settle();
    if (s_want_faces) { s_want_faces = false; load_faces(); }
    if (s_shown.size() > 4096) s_shown.clear();                 /* (texts with a running number in them) */
    mirrored = mirrored && s_lang == VK_OV_AR && width > 0.0f;
    ImGuiIO& io = ImGui::GetIO();
    const float was = GImTextHook.MouseWidth, now = mirrored ? width : 0.0f;
    GImTextHook.NavMirrored = mirrored;
    if (was == now) return;
    GImTextHook.MouseWidth = now;
    if (ImGui::IsMousePosValid(&io.MousePos)) io.AddMousePosEvent(was > 0.0f ? was - 1.0f - io.MousePos.x : io.MousePos.x, io.MousePos.y);
}

void vk_ov_lang_begin(void)
{
    if (s_lang == VK_OV_ZH && s_cn_ahead_size != ImGui::GetFontSize()) {        /* the notices' letters are made now, not when one comes in the middle of the game */
        s_cn_ahead_size = ImGui::GetFontSize();
        const Uint64 t0 = SDL_GetTicksNS();
        ImFontBaked* const k = ImGui::GetFontBaked();
        for (ImWchar c : s_cn_ahead) k->FindGlyph(c);
        if (!s_cn_ahead.empty()) fprintf(stderr, "[lang] %d Chinese letters made ahead in %.1f ms\n", (int)s_cn_ahead.size(), (double)(SDL_GetTicksNS() - t0) / 1e6);
    }
    if (s_lang != VK_OV_AR) return;
    ImGui::GetCurrentContext()->DrawListSharedData.InitialFlags |= ImDrawListFlags_Mirrored;   /* the frame's windows, as they begin */
    ImGui::GetBackgroundDrawList()->Flags |= ImDrawListFlags_Mirrored;
    ImGui::GetForegroundDrawList()->Flags |= ImDrawListFlags_Mirrored;
}

static void mirror(ImDrawList* dl, int from, float w) { for (int i = from; i < dl->VtxBuffer.Size; i++) dl->VtxBuffer[i].pos.x = w - dl->VtxBuffer[i].pos.x; }

void vk_ov_lang_end(void)
{
    if (s_lang != VK_OV_AR) return;
    const float w = ImGui::GetIO().DisplaySize.x;
    for (ImDrawList* dl : ImGui::GetDrawData()->CmdLists) {
        if (!(dl->Flags & ImDrawListFlags_Mirrored)) continue;
        mirror(dl, 0, w);
        for (ImDrawCmd& c : dl->CmdBuffer) { const float x = c.ClipRect.x; c.ClipRect.x = w - c.ClipRect.z; c.ClipRect.z = w - x; }
    }
}

VkOvLtr::VkOvLtr(bool words) : on_(s_lang != VK_OV_EN && GImTextHook.Text != NULL), fg_(0), bg_(0)
{
    if (!on_) return;
    GImTextHook.Text = NULL;
    if (!words) { GImTextHook.Lines = NULL; GImTextHook.LineStep = 0.0f; }
    if (s_lang != VK_OV_AR) return;
    ImDrawList *f = ImGui::GetForegroundDrawList(), *b = ImGui::GetBackgroundDrawList();
    fg_ = f->VtxBuffer.Size; bg_ = b->VtxBuffer.Size;
    f->Flags &= ~ImDrawListFlags_Mirrored; b->Flags &= ~ImDrawListFlags_Mirrored;
    ImGui::GetCurrentContext()->DrawListSharedData.InitialFlags &= ~ImDrawListFlags_Mirrored;
}
VkOvLtr::~VkOvLtr()
{
    if (!on_) return;
    hooks();
    if (s_lang != VK_OV_AR) return;
    ImDrawList *f = ImGui::GetForegroundDrawList(), *b = ImGui::GetBackgroundDrawList();
    const float w = ImGui::GetIO().DisplaySize.x;               /* these two lists are flipped whole at the end: flip these back */
    mirror(f, fg_, w); mirror(b, bg_, w);
    f->Flags |= ImDrawListFlags_Mirrored; b->Flags |= ImDrawListFlags_Mirrored;
    ImGui::GetCurrentContext()->DrawListSharedData.InitialFlags |= ImDrawListFlags_Mirrored;
}
VkOvNames::VkOvNames(bool as_is) : as_is_(as_is) { s_names++; s_as_is += as_is_; }
VkOvNames::~VkOvNames() { s_names--; s_as_is -= as_is_; }
