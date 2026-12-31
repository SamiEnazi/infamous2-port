// lang.h -- the launcher in Arabic, from right to left, in Chinese, in Brazilian Portuguese and in Spanish, the way the in-game F2 menu does it and with the same setting
// (settings.ini's PS3_MENU_LANG: en, ar, zh, pt, es, or auto: Arabic when the game's text is, Chinese, Portuguese or Spanish when that or Windows is). The code is the
// menu's: engine/libs/video/vk_overlay_lang.h.
// The source keeps its English texts: ImGui looks each up as it draws it, in assets/lang/<ar|zh|pt|es>/launcher.txt (this program's own
// texts and the scripts') and menu.txt (the settings). In Arabic the finished picture is mirrored, letters and pictures upright;
// in Chinese the letters are Windows's own font.
#pragma once
#include <string>
void Lang_Load();                          // the words, carried inside the program
void Lang_Set(const std::string& menu, const std::string& text);   // PS3_MENU_LANG's and PS3_TEXT_LANG's values ("": not set); between two frames
void Lang_Words(const std::string& menu, const std::string& text); // the same for the system's own windows, before there is a frame
bool Rtl();                                // the window is in Arabic
std::string Tr(const std::string& s);      // the text in the window's language, for sentences put together from pieces
std::string Gap();                         // between two sentences: a space, in Chinese nothing
std::string Colon();                       // between a name and what it is
std::string Boxed(const std::string& s);   // the same for a window of the system's own: it orders the lines itself
