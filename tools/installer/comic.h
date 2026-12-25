// comic.h -- the "Living comic" look (as tools/setup_exe/Comic.cs draws it): the burst, the captions, the panels.
// Everything takes design pixels (the window is 1100 x 640 of them); Comic::Begin sets the scale.
// In Arabic (lang.h) the places stay those of the English window and the finished picture is mirrored. What must not turn
// round with it (letters, the burst's shape, a tick, a path) is turned back here.
#pragma once
#include "fonts.h"
#include "imgui.h"
#include <string>

namespace Comic
{
const ImU32 Ink = IM_COL32(17, 17, 17, 255), Yellow = IM_COL32(246, 226, 122, 255), Paper = IM_COL32(243, 236, 220, 255),
            PaperDeep = IM_COL32(232, 222, 199, 255), Red = IM_COL32(217, 38, 28, 255), RedHot = IM_COL32(240, 62, 44, 255),
            RedInk = IM_COL32(176, 24, 16, 255), Blue = IM_COL32(43, 141, 224, 255), BlueLight = IM_COL32(95, 180, 255, 255),
            BlueInk = IM_COL32(18, 84, 160, 255), GreenInk = IM_COL32(28, 120, 58, 255), Muted = IM_COL32(84, 74, 60, 255),
            White = IM_COL32(255, 255, 255, 255);

struct Rect
{
    float x, y, w, h;
    bool Has(ImVec2 p) const { return p.x >= x && p.x < x + w && p.y >= y && p.y < y + h; }
};

void Begin(ImDrawList* list, float scale, float width);      // width: the window's, in design pixels
void Fill(Rect r, ImU32 c);
void Border(Rect r, ImU32 c, float thick);                   // inside r
float Text(FontId f, float em, float x, float y, ImU32 c, const std::string& s, float wrap = 0);   // returns its height
ImVec2 TextSize(FontId f, float em, const std::string& s, float wrap = 0);
void TextMiddle(FontId f, float em, Rect r, ImU32 c, const std::string& s, bool inRow = false);   // centred by its ink, for buttons and tags; inRow: on one line with its neighbours
void TextOutlined(FontId f, float em, float x, float y, ImU32 c, ImU32 line, float thick, const std::string& s);
std::string Upper(const std::string& s);                     // the comic's capitals; in Arabic the translation, as it is
// a text that may not be ours (a line of a script): when it stays English in the Arabic window, it is read from the left edge
// of its place, which is `width` wide
float TextAny(FontId f, float em, float x, float y, ImU32 c, const std::string& s, float width, bool wrap);
float AnyHeight(FontId f, float em, const std::string& s, float width);
float TextPath(FontId f, float em, float x, float y, ImU32 c, const std::string& path, float width);   // on one line, its start cut away
std::string Shorten(const std::string& s, FontId f, float em, float width, bool front);   // its start (front) or its end cut away to fit

bool BurstHit(Rect r, ImVec2 p);
void Burst(Rect r, const char* word, bool hover, bool press, bool focus);     // '\n' starts a second line
float CaptionHeight(const std::string& s, float w, bool bar);
void Caption(Rect r, float deg, ImU32 bg, ImU32 fg, const std::string& s, double pct, float phase);   // pct < 0: no bar
void Bar(Rect r, double pct, float phase);
void Frame(Rect r);                                          // a panel of the page: paper, ink border, hard shadow
float Tag(float x, float y, const char* s);                  // a panel's yellow tag; returns its width
void TiltedTag(float x, float y, const char* s, float deg);
void Tick(float x, float y, float size, ImU32 c, float thick);
void FocusRing(Rect r);

// The left side's picture, drawn here (no game art): the night sky, sun rays, blue dots, the halftone and the dark
// edges. Opaque RGBA, w x h device pixels, scale = device pixels per design pixel. art (RGBA, aw x ah): a picture from
// the player's own game instead of the sky, cropped to fill. mirrored: the sky's light is behind the burst on the other side.
void Backdrop(unsigned char* rgba, int w, int h, float scale, bool mirrored, const unsigned char* art = nullptr, int aw = 0, int ah = 0);
}
