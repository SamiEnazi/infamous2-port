/* The F2 menu in Arabic: see vk_overlay_lang.h. */
#include "vk_overlay_lang.h"
#include "imgui_internal.h"
#include "vk_overlay_ar.h"
#include "vk_overlay_words.h"

#include <SDL3/SDL.h>
#include <float.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <string>
#include <unordered_map>

static const float kLineStep = 1.25f;                           /* between the lines of a paragraph */
static const float kArabicSize = 1.1f;                          /* its small letters are smaller than Latin ones of the same size */
static int s_lang = VK_OV_EN;
static bool s_loaded, s_faces, s_want_faces, s_inside;
static bool s_game;                                             /* vk_ov_lang_game */
static int s_names;                                             /* > 0: VkOvNames */
static int s_as_is;                                             /* > 0: VkOvNames(true) */
static MenuWords s_words;
static std::unordered_map<std::string, std::string> s_shown;    /* a text -> what is drawn for it (joined, in reading order) */
static std::string s_fonts;
static ImFont* s_face[3];                                       /* regular, semibold, bold */

int vk_ov_lang_parse(const char* v) { return ar_named(v) ? VK_OV_AR : VK_OV_EN; }
int vk_ov_lang_pick(const char* menu, const char* text) { return ar_menu(menu, text) ? VK_OV_AR : VK_OV_EN; }
bool vk_ov_rtl(void) { return s_lang == VK_OV_AR; }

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
    if (s == "Debug") return;                                   /* (the window ImGui makes for itself) */
    static int n;
    static const char* const file = getenv("PS3_MENU_LANG_GAPS");
    std::string l;
    for (char c : s) { if (c == '\n') l += "\\n"; else l += c; }
    if (++n <= 20) fprintf(stderr, "[lang] no Arabic for: %s%s\n", l.c_str(), n == 20 ? " (the last one told here)" : "");
    if (!file || !*file) return;
    if (SDL_IOStream* f = SDL_IOFromFile(file, "ab")) { l += '\n'; SDL_WriteIO(f, l.data(), l.size()); SDL_CloseIO(f); }
}

/* <port>/assets/lang/ar/menu.txt, beside the program or up to four folders above it; PS3_LANG_DIR (the lang folder) wins */
static void load_words(void)
{
    if (s_loaded) return;
    s_loaded = true;
    std::string t, p;
    const char* e = getenv("PS3_LANG_DIR");
    if (e && *e) { p = std::string(e) + "/ar/menu.txt"; read_file(p, t); }
    else {
        const char* base = SDL_GetBasePath();
        std::string b = base ? base : "";
        for (int up = 0; up < 5 && !b.empty() && t.empty(); up++, b += "../") { p = b + "assets/lang/ar/menu.txt"; read_file(p, t); }
    }
    s_words.gap = gap;
    const int n = s_words.load(t.data(), t.size());
    if (n) fprintf(stderr, "[lang] the menu in Arabic: %d texts from %s\n", n, p.c_str());
    else fprintf(stderr, "[lang] the menu in Arabic: no assets/lang/ar/menu.txt found, the words stay English\n");
}

void vk_ov_lang_faces(const char* fonts, ImFont* regular, ImFont* semibold, ImFont* bold)
{
    s_fonts = fonts ? fonts : "";
    s_face[0] = regular; s_face[1] = semibold; s_face[2] = bold;
    s_faces = false;
}

void vk_ov_lang_inside(const char* words, size_t n, bool tell)
{
    s_loaded = s_faces = s_inside = true;
    if (tell) s_words.gap = gap;
    s_words.careful = true;                                     /* the scripts' lines are shown there */
    s_words.load(words, n);
}
bool vk_ov_find(const char* t, std::string& out) { return s_words.find(t, out); }

/* The Arabic letters go into the menu's own faces (they were made to stand beside them: tools/make_arabic_font.py). */
static void load_faces(void)
{
    if (s_faces || !s_face[0]) return;
    s_faces = true;
    static const char* const k[3] = { "Regular", "SemiBold", "Bold" };
    int n = 0;
    for (int i = 0; i < 3; i++) {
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

/* ---- ImGui's calls (imgui_internal.h ImTextHook) ---- */
static void shown(const char** b, const char** e)
{
    const size_t n = (size_t)(*e - *b);
    if (!n || n > 20000 || (s_as_is && !ar_has(*b, *e))) return;
    static std::string key;
    key.assign(*b, n);
    auto it = s_shown.find(key);
    if (it == s_shown.end()) {
        std::string t;
        bool have = false;
        if (!ar_has(*b, *e)) have = s_names ? s_words.find(key, t) : s_words.find_or_tell(key, t);
        if (!have) t = key;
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

const char* vk_ov_arabic_name(void)
{
    static const char kName[] = "\xD8\xA7\xD9\x84\xD8\xB9\xD8\xB1\xD8\xA8\xD9\x8A\xD8\xA9";   /* العربية */
    if (s_lang == VK_OV_AR) return kName;
    if (!s_faces) { s_want_faces = true; return "Arabic"; }     /* the next frame has them */
    if (!s_face[0] && !s_inside) return "Arabic";
    static const std::string drawn = [] { const std::string j = ar_join(kName, kName + sizeof kName - 1); return ar_line(j.data(), j.data() + j.size(), true, false); }();
    return drawn.c_str();
}

/* The menu in English, the game in Arabic: only the texts with an Arabic letter in them (the game's questions, the saves' and trophies' names). */
static void shown_game(const char** b, const char** e) { if (ar_has(*b, *e)) shown(b, e); }
static void lines_game(ImFont* font, float size, const char** b, const char** e, float wrap, ImDrawTextFlags flags, bool mirrored)
{
    if (ar_has(*b, *e)) lines(font, size, b, e, wrap, flags, mirrored);
}
static void hooks(void)
{
    const bool ar = s_lang == VK_OV_AR;
    GImTextHook.Text = ar ? shown : s_game ? shown_game : NULL;
    GImTextHook.Lines = ar ? lines : s_game ? lines_game : NULL;
    GImTextHook.LineStep = ar ? kLineStep : 0.0f;
}
void vk_ov_lang_game(bool arabic)
{
    if (arabic == s_game) return;
    s_game = arabic;
    if (arabic) s_want_faces = true;                            /* the next frame has them */
    hooks();
}

/* ---- the frame ---- */
void vk_ov_lang_set(int lang)
{
    if (lang == s_lang) return;
    s_lang = lang;
    s_shown.clear();
    if (lang == VK_OV_AR) { load_words(); load_faces(); }
    hooks();
    fprintf(stderr, "[lang] the menu's language: %s\n", lang == VK_OV_AR ? "Arabic" : "English");
}

void vk_ov_lang_input(float width, bool mirrored)
{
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
    if (s_lang == VK_OV_EN) return;
    ImGui::GetCurrentContext()->DrawListSharedData.InitialFlags |= ImDrawListFlags_Mirrored;   /* the frame's windows, as they begin */
    ImGui::GetBackgroundDrawList()->Flags |= ImDrawListFlags_Mirrored;
    ImGui::GetForegroundDrawList()->Flags |= ImDrawListFlags_Mirrored;
}

static void mirror(ImDrawList* dl, int from, float w) { for (int i = from; i < dl->VtxBuffer.Size; i++) dl->VtxBuffer[i].pos.x = w - dl->VtxBuffer[i].pos.x; }

void vk_ov_lang_end(void)
{
    if (s_lang == VK_OV_EN) return;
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
    ImDrawList *f = ImGui::GetForegroundDrawList(), *b = ImGui::GetBackgroundDrawList();
    fg_ = f->VtxBuffer.Size; bg_ = b->VtxBuffer.Size;
    f->Flags &= ~ImDrawListFlags_Mirrored; b->Flags &= ~ImDrawListFlags_Mirrored;
    ImGui::GetCurrentContext()->DrawListSharedData.InitialFlags &= ~ImDrawListFlags_Mirrored;
    GImTextHook.Text = NULL;
    if (!words) { GImTextHook.Lines = NULL; GImTextHook.LineStep = 0.0f; }
}
VkOvLtr::~VkOvLtr()
{
    if (!on_) return;
    ImDrawList *f = ImGui::GetForegroundDrawList(), *b = ImGui::GetBackgroundDrawList();
    const float w = ImGui::GetIO().DisplaySize.x;               /* these two lists are flipped whole at the end: flip these back */
    mirror(f, fg_, w); mirror(b, bg_, w);
    f->Flags |= ImDrawListFlags_Mirrored; b->Flags |= ImDrawListFlags_Mirrored;
    ImGui::GetCurrentContext()->DrawListSharedData.InitialFlags |= ImDrawListFlags_Mirrored;
    GImTextHook.Text = shown;
    GImTextHook.Lines = lines;
    GImTextHook.LineStep = kLineStep;
}
VkOvNames::VkOvNames(bool as_is) : as_is_(as_is) { s_names++; s_as_is += as_is_; }
VkOvNames::~VkOvNames() { s_names--; s_as_is -= as_is_; }
