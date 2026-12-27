/* The F2 menu's language (PS3_MENU_LANG=auto|en|ar|zh|es|pt; the row "Menu language" beside the game's own languages).
 * auto: Arabic when the game's text is (PS3_TEXT_LANG), simplified Chinese when the system speaks it, else English:
 * vk_ov_lang_pick, the launcher's rule too. It is only about the port's own words: the game's language is PS3_LANG / PS3_TEXT_LANG.
 *
 * The source keeps its English texts. In Arabic every text that ImGui measures or draws is looked up on its way
 * (assets/lang/ar/menu.txt, vk_overlay_words.h), its letters are joined and its lines ordered (vk_overlay_ar.h), and the
 * finished pictures of the menus are flipped left to right, each letter and picture flipped back in place: so columns,
 * alignment, sliders and scroll bars all run from right to left without a second layout. The mouse and left/right on the
 * keyboard and the pad are flipped the same way going in.
 * Not mirrored (VkOvLtr): the performance HUD (numbers and a graph over time), the debug tool, the movies' skip ring, the
 * gun lines over the game and the on-screen keyboard. In English nothing of this runs.
 *
 * In Chinese the words are looked up the same way (assets/lang/zh/menu.txt), nothing is mirrored, and a line may end after any
 * character (vk_overlay_cn.h). The letters are the PC's own font (Microsoft YaHei; Noto Sans CJK or WenQuanYi on Linux): none is
 * shipped. Fonts and words are read by a thread of their own, and ImGui makes only the letters that are drawn; until they are
 * there the menu is what it was, and on a PC without such a font it stays English (the log says so).
 *
 * Spanish and Portuguese (assets/lang/es|pt/menu.txt) are looked up the same way and drawn as English is, with the menu's own
 * faces. auto picks them when the game's text is in the language (spanish, latino, portuguese, brazilian) or the system speaks it. */
#ifndef PS3RECOMP_VK_OVERLAY_LANG_H
#define PS3RECOMP_VK_OVERLAY_LANG_H
#include "imgui.h"
#include <string>

enum { VK_OV_EN, VK_OV_AR, VK_OV_ZH, VK_OV_ES, VK_OV_PT, VK_OV_LANGS };
int  vk_ov_lang_pick(const char* menu, const char* text);   /* the menu's language: PS3_MENU_LANG's value (en, ar and zh win), and for auto, NULL
                                                    or anything else PS3_TEXT_LANG's as the game started with it (Arabic with Arabic, Chinese
                                                    with simplified Chinese), then the system's (simplified Chinese), else English */
int  vk_ov_lang_parse(const char* v);            /* one value by itself: "ar" = Arabic, "zh" = Chinese, "es" = Spanish, "pt" = Portuguese, anything else = English */
int  vk_ov_lang(void);                           /* what the menu is in now (Chinese: once its letters are there) */
bool vk_ov_rtl(void);                            /* the menu is in a language that is written from right to left */
const char* vk_ov_tr(const char* t);             /* the text as it is shown; English: `t` itself. Good until the next frame */
void vk_ov_done(const std::string& t);           /* a text put together from vk_ov_tr's: it is drawn as it is (Spanish, Portuguese) */
const char* vk_ov_comma(void);                   /* between the names of a list, in the menu's language */
bool vk_ov_chinese(const char* t);               /* the text is Chinese as it is shown */
bool vk_ov_latin(void);                          /* the menu is in Spanish or Portuguese */
const char* vk_ov_latin_name(int lang);          /* Spanish's and Portuguese's own names */
const char* vk_ov_arabic_name(void);             /* the language's own name, for a row; "Arabic" until its letters are loaded */
const char* vk_ov_chinese_name(bool bold);       /* the same, to be drawn in a regular or a bold face; "Chinese (simplified)" until then */
bool vk_ov_chinese_missing(void);                /* this PC has no font with Chinese letters (known once one was looked for) */

/* The launcher (tools/installer) carries the words (menu.txt and its own) and the Arabic letters inside: `words` instead of a language's
 * file, and no Arabic letters are loaded here. Its own frame calls set, input, begin and end as below. tell: texts without a translation
 * are told, as the menu does (its test build). */
void vk_ov_lang_inside(int lang, const char* words, size_t n, bool tell);
/* For the system's own windows, before there is a frame (and SDL): the words of this language, no letters. The next vk_ov_lang_set counts. */
void vk_ov_lang_words(int lang);
bool vk_ov_find(const char* t, std::string& out);    /* the translation in plain letters (for the system's own windows); false: none */

/* The overlay's frame, in this order. `fonts`: the port's fonts folder; the faces are the ones to add Arabic letters to. */
void vk_ov_lang_faces(const char* fonts, ImFont* regular, ImFont* semibold, ImFont* bold, ImFont* plain = NULL);   /* (plain: another regular one) */
struct VkOvCnFace { ImFont* font; bool bold; float em; };   /* em: how large a Chinese letter is at the size the font was added with */
void vk_ov_lang_cn_faces(const VkOvCnFace* f, int n);       /* the faces to add Chinese letters to, up to 4 (the overlay: vk_ov_lang_faces does it) */
void vk_ov_lang_ahead(int lang);                 /* any thread, any time before: this one will be wanted. Reads what has to come from the disk */
bool vk_ov_lang_wait(int ms);                    /* until the language that was set can be drawn, or there is nothing to wait for (before a first frame) */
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
