// fonts.h -- the open fonts (SIL OFL, assets/fonts) carried inside the program, so it looks the same everywhere.
#pragma once
#include <cstddef>
struct ImFont;
enum FontId { FontBody, FontBold, FontHead, FontCount, DataSettings = FontCount };   // Comic Neue, Comic Neue Bold, Anton; the settings table
const void* Fonts_Data(FontId id, size_t* size);   // the file as it is; nullptr: not in the program
bool Fonts_Load();              // after ImGui::CreateContext; false: a font is missing from the program
ImFont* Fonts_Get(FontId id);
float Fonts_Size(FontId id, float em);   // ImGui's size (ascent to descent) for a letter size in em pixels
