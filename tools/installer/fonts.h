// fonts.h -- the open fonts (SIL OFL, assets/fonts) carried inside the program, so it looks the same everywhere.
#pragma once
#include <cstddef>
struct ImFont;
enum FontId { FontBody, FontBold, FontHead, FontCount,          // Comic Neue, Comic Neue Bold, Anton
              FontArabic = FontCount, FontArabicBold,           // Noto Sans Arabic, Bold: the Arabic letters of the three above
              DataSettings, DataMenuWords, DataWords,           // the settings table; the F2 menu's words in Arabic, this program's
              DataMenuWordsZh, DataWordsZh,                     // the same in Chinese (its letters: the PC's own font, vk_overlay_lang.h)
              DataMenuWordsPt, DataWordsPt,                     // and in Brazilian Portuguese (the three fonts have its letters)
              DataMenuWordsEs, DataWordsEs };                   // and in Spanish (likewise)
const void* Fonts_Data(FontId id, size_t* size);   // the file as it is; nullptr: not in the program
bool Fonts_Load();              // after ImGui::CreateContext; false: a font is missing from the program
ImFont* Fonts_Get(FontId id);
float Fonts_Size(FontId id, float em);   // ImGui's size (ascent to descent) for a letter size in em pixels
