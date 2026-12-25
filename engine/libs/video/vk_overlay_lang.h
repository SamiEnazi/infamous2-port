/* The F2 menu's language (PS3_MENU_LANG=auto|en|ar; the row "Menu language" beside the game's own languages).
 * auto: Arabic when the game's text is (PS3_TEXT_LANG), else English: vk_ov_lang_pick, the launcher's rule too.
 *
 * The source keeps its English texts. In Arabic every text that ImGui measures or draws is looked up on its way
 * (assets/lang/ar/menu.txt, vk_overlay_words.h), its letters are joined and its lines ordered (vk_overlay_ar.h), and the
 * finished pictures of the menus are flipped left to right, each letter and picture flipped back in place: so columns,
 * alignment, sliders and scroll bars all run from right to left without a second layout. The mouse and left/right on the
 * keyboard and the pad are flipped the same way going in.
 * Not mirrored (VkOvLtr): the performance HUD (numbers and a graph over time), the debug tool, the movies' skip ring, the
 * gun lines over the game and the on-screen keyboard. In English nothing of this runs. */
#ifndef PS3RECOMP_VK_OVERLAY_LANG_H
#define PS3RECOMP_VK_OVERLAY_LANG_H
#include "imgui.h"
#include <string>

enum { VK_OV_EN, VK_OV_AR };
int  vk_ov_lang_pick(const char* menu, const char* text);   /* the menu's language: PS3_MENU_LANG's value (en and ar win), and for auto, NULL
                                                    or anything else PS3_TEXT_LANG's as the game started with it: Arabic with Arabic, else English */
int  vk_ov_lang_parse(const char* v);            /* one value by itself: "ar" = Arabic, anything else = English */
bool vk_ov_rtl(void);                            /* the menu is in a language that is written from right to left */
const char* vk_ov_tr(const char* t);             /* the text as it is shown; English: `t` itself. Good until the next frame */
const char* vk_ov_arabic_name(void);             /* the language's own name, for a row; "Arabic" until its letters are loaded */

/* The launcher (tools/installer) carries the words (menu.txt and its own) and the letters inside: `words` instead of the file, and
 * no letters are loaded here. Its own frame calls set, input, begin and end as below. tell: texts without a translation are told, as
 * the menu does (its test build). */
void vk_ov_lang_inside(const char* words, size_t n, bool tell);
bool vk_ov_find(const char* t, std::string& out);    /* the translation in plain letters (for the system's own windows); false: none */

/* The overlay's frame, in this order. `fonts`: the port's fonts folder; the faces are the ones to add Arabic letters to. */
void vk_ov_lang_faces(const char* fonts, ImFont* regular, ImFont* semibold, ImFont* bold);
void vk_ov_lang_set(int lang);                   /* before a frame */
void vk_ov_lang_game(bool arabic);               /* the game itself is in Arabic: its texts are readable in the English menu too */
void vk_ov_lang_input(float width, bool mirrored);   /* before the frame's mouse events: is what they point at mirrored? */
void vk_ov_lang_begin(void);                     /* right after ImGui::NewFrame() */
void vk_ov_lang_end(void);                       /* right after ImGui::Render() */

/* What is drawn while it lives is not mirrored and not translated. words: lines of Arabic (vk_ov_tr) are still ordered. */
struct VkOvLtr {
    explicit VkOvLtr(bool words = false);
    ~VkOvLtr();
    VkOvLtr(const VkOvLtr&) = delete;
    VkOvLtr& operator=(const VkOvLtr&) = delete;
private:
    bool on_;
    int fg_, bg_;
};
/* Names and texts that are not the menu's own (trophies, release notes): not reported as missing in the translation.
 * as_is: not looked up either (the lines a save file brings: a word of them would be Arabic and the rest English). */
struct VkOvNames {
    explicit VkOvNames(bool as_is = false);
    ~VkOvNames();
private:
    bool as_is_;
};
#endif
