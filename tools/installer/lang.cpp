// lang.cpp -- see lang.h.
#include "lang.h"
#include "fonts.h"
#include "../../engine/libs/video/vk_overlay_ar.h"
#include "../../engine/libs/video/vk_overlay_lang.h"

void Lang_Load()
{
#ifdef INF2_PICTURES
    const bool tell = true;
#else
    const bool tell = false;
#endif
    static const struct { int lang; FontId files[2]; } all[] = { { VK_OV_AR, { DataMenuWords, DataWords } }, { VK_OV_ZH, { DataMenuWordsZh, DataWordsZh } } };
    for (const auto& l : all)
    {
        std::string words;
        for (FontId id : l.files)   // (the last one wins: "Space" is a key there, room on the disk here)
        {
            size_t n = 0;
            const char* t = (const char*)Fonts_Data(id, &n);
            if (t) words.append(t, n) += '\n';
        }
        vk_ov_lang_inside(l.lang, words.data(), words.size(), tell);
    }
}

// (the launcher has no Spanish and Portuguese words of its own yet: it stays English)
static int Pick(const std::string& menu, const std::string& text)
{
    const int l = vk_ov_lang_pick(menu.c_str(), text.c_str());
    return l == VK_OV_ES || l == VK_OV_PT ? VK_OV_EN : l;
}
void Lang_Set(const std::string& menu, const std::string& text) { vk_ov_lang_set(Pick(menu, text)); }
void Lang_Words(const std::string& menu, const std::string& text) { vk_ov_lang_words(Pick(menu, text)); }

bool Rtl() { return vk_ov_rtl(); }

std::string Tr(const std::string& s)
{
    std::string o;
    return vk_ov_lang() != VK_OV_EN && !ar_has(s.data(), s.data() + s.size()) && vk_ov_find(s.c_str(), o) ? o : s;
}

std::string Gap() { return vk_ov_lang() == VK_OV_ZH ? "" : " "; }
std::string Colon() { return vk_ov_lang() == VK_OV_ZH ? "\xEF\xBC\x9A" : ": "; }

// each line between the signs "from right to left" and "end of it": the box itself is one from left to right
std::string Boxed(const std::string& s)
{
    const std::string t = Tr(s);
    if (!Rtl() || !ar_has(t.data(), t.data() + t.size())) return t;
    std::string o = "\xE2\x80\xAB";
    for (char c : t) if (c == '\n') o += "\xE2\x80\xAC\n\xE2\x80\xAB"; else o += c;
    return o + "\xE2\x80\xAC";
}
