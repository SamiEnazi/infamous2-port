// lang.cpp -- see lang.h.
#include "lang.h"
#include "fonts.h"
#include "../../engine/libs/video/vk_overlay_ar.h"
#include "../../engine/libs/video/vk_overlay_lang.h"

void Lang_Load()
{
    std::string words;
    for (FontId id : { DataMenuWords, DataWords })   // (the last one wins: "Space" is a key there, room on the disk here)
    {
        size_t n = 0;
        const char* t = (const char*)Fonts_Data(id, &n);
        if (t) words.append(t, n) += '\n';
    }
#ifdef INF2_PICTURES
    vk_ov_lang_inside(words.data(), words.size(), true);
#else
    vk_ov_lang_inside(words.data(), words.size(), false);
#endif
}

void Lang_Set(const std::string& menu, const std::string& text) { vk_ov_lang_set(vk_ov_lang_pick(menu.c_str(), text.c_str())); }

bool Rtl() { return vk_ov_rtl(); }

std::string Tr(const std::string& s)
{
    std::string o;
    return Rtl() && !ar_has(s.data(), s.data() + s.size()) && vk_ov_find(s.c_str(), o) ? o : s;
}

// each line between the signs "from right to left" and "end of it": the box itself is one from left to right
std::string Boxed(const std::string& s)
{
    const std::string t = Tr(s);
    if (!Rtl() || !ar_has(t.data(), t.data() + t.size())) return t;
    std::string o = "\xE2\x80\xAB";
    for (char c : t) if (c == '\n') o += "\xE2\x80\xAC\n\xE2\x80\xAB"; else o += c;
    return o + "\xE2\x80\xAC";
}
