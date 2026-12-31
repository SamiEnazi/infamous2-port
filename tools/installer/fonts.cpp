// fonts.cpp -- the fonts: plain resources of the exe on Windows (installer.rc), .incbin on Linux.
#include "fonts.h"
#include "imgui.h"
#include "../../engine/libs/video/vk_overlay_lang.h"
#include <cstdint>
#include <cstring>

struct Blob { const unsigned char* data; int size; };

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static Blob Get(int id)
{
    Blob b = { nullptr, 0 };
    HRSRC r = FindResourceW(nullptr, MAKEINTRESOURCEW(100 + id), MAKEINTRESOURCEW(10) /* RT_RCDATA */);
    HGLOBAL h = r ? LoadResource(nullptr, r) : nullptr;
    if (h) { b.data = (const unsigned char*)LockResource(h); b.size = (int)SizeofResource(nullptr, r); }
    return b;
}
#else
// build.sh runs in tools/installer, so the paths are the repository's
#define FONT(name, file) \
    __asm__(".section .rodata\n.balign 16\n.global " #name "\n" #name ":\n.incbin \"" file "\"\n.global " #name "_end\n" #name "_end:\n.byte 0\n.previous\n"); \
    extern "C" const unsigned char name[], name##_end[];
FONT(font_body, "../../assets/fonts/ComicNeue/ComicNeue-Regular.ttf")
FONT(font_bold, "../../assets/fonts/ComicNeue/ComicNeue-Bold.ttf")
FONT(font_head, "../../assets/fonts/Anton/Anton-Regular.ttf")
FONT(font_arabic, "../../assets/fonts/NotoSansArabic/NotoSansArabic-Regular.ttf")
FONT(font_arabic_bold, "../../assets/fonts/NotoSansArabic/NotoSansArabic-Bold.ttf")
FONT(data_settings, "../setup_exe/settings_table.json")
FONT(data_menu_words, "../../assets/lang/ar/menu.txt")
FONT(data_words, "../../assets/lang/ar/launcher.txt")
FONT(data_menu_words_zh, "../../assets/lang/zh/menu.txt")
FONT(data_words_zh, "../../assets/lang/zh/launcher.txt")
FONT(data_menu_words_pt, "../../assets/lang/pt/menu.txt")
FONT(data_words_pt, "../../assets/lang/pt/launcher.txt")
FONT(data_menu_words_es, "../../assets/lang/es/menu.txt")
FONT(data_words_es, "../../assets/lang/es/launcher.txt")
static Blob Get(int id)
{
    const unsigned char* a[] = { font_body, font_bold, font_head, font_arabic, font_arabic_bold, data_settings, data_menu_words, data_words, data_menu_words_zh, data_words_zh,
                                 data_menu_words_pt, data_words_pt, data_menu_words_es, data_words_es };
    const unsigned char* z[] = { font_body_end, font_bold_end, font_head_end, font_arabic_end, font_arabic_bold_end, data_settings_end, data_menu_words_end, data_words_end,
                                 data_menu_words_zh_end, data_words_zh_end, data_menu_words_pt_end, data_words_pt_end, data_menu_words_es_end, data_words_es_end };
    Blob b = { a[id], (int)(z[id] - a[id]) };
    return b;
}
#endif

const void* Fonts_Data(FontId id, size_t* size)
{
    Blob b = Get(id);
    *size = (size_t)b.size;
    return b.data;
}

static ImFont* g_font[FontCount];
static float g_ratio[FontCount];

static unsigned U16(const unsigned char* p) { return (unsigned)p[0] << 8 | p[1]; }
static uint32_t U32(const unsigned char* p) { return (uint32_t)U16(p) << 16 | U16(p + 2); }

// (ascent - descent) / units per em, from the font's head and hhea tables: ImGui sizes a font by that height
static float Ratio(Blob b)
{
    float upm = 0, height = 0;
    if (b.size < 12) return 1.0f;
    unsigned n = U16(b.data + 4);
    for (unsigned i = 0; i < n && 12 + (i + 1) * 16 <= (unsigned)b.size; i++)
    {
        const unsigned char* t = b.data + 12 + i * 16;
        uint32_t off = U32(t + 8);
        if (off > (uint32_t)b.size - 36) continue;
        if (!memcmp(t, "head", 4)) upm = (float)U16(b.data + off + 18);
        if (!memcmp(t, "hhea", 4)) height = (float)((int16_t)U16(b.data + off + 4) - (int16_t)U16(b.data + off + 6));
    }
    return upm > 0 && height > 0 ? height / upm : 1.0f;
}

bool Fonts_Load()
{
    // the Arabic letters of each face, and their size beside its Latin ones (the small Arabic letters are smaller, Anton's large)
    static const struct { FontId file; float size; } arabic[FontCount] = { { FontArabic, 1.12f }, { FontArabicBold, 1.12f }, { FontArabicBold, 1.08f } };
    static const float chinese[FontCount] = { 1.0f, 1.0f, 1.0f };   // the Chinese letters beside each face's Latin ones
    VkOvCnFace cn[FontCount];
    ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    for (int i = 0; i < FontCount; i++)
    {
        Blob b = Get(i);
        if (!b.data) return false;
        ImFontConfig c;
        c.FontDataOwnedByAtlas = false;
        g_font[i] = atlas->AddFontFromMemoryTTF((void*)b.data, b.size, 16.0f, &c);
        if (!g_font[i]) return false;
        g_ratio[i] = Ratio(b);
        Blob a = Get(arabic[i].file);
        if (!a.data) return false;
        c.MergeMode = true;   // (sizes are ascent to descent: so each by its own ratio)
        if (!atlas->AddFontFromMemoryTTF((void*)a.data, a.size, 16.0f * arabic[i].size * Ratio(a) / g_ratio[i], &c)) return false;
        cn[i] = { g_font[i], i != FontBody, 16.0f * chinese[i] / g_ratio[i] };
    }
    vk_ov_lang_cn_faces(cn, FontCount);
    return true;
}

ImFont* Fonts_Get(FontId id) { return g_font[id]; }
float Fonts_Size(FontId id, float em) { return em * g_ratio[id]; }
