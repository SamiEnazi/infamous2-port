/* The game's text on its way into one of the port's own windows or files (message window, save list, PARAM.SFO, keyboard).
 *
 * In Arabic the game's strings hold joined letters under codes of our own, which only the letters added to the game's fonts
 * answer to (libs/game/inf2_rtl.c). Everything else needs them as plain letters. The hook is set there, and only when Arabic
 * is the text language: without it every text passes as it is.
 * Defined in this header, once for all who include it, so that a test can link one library without the others. */
#ifndef PS3_PLAIN_TEXT_H
#define PS3_PLAIN_TEXT_H
#include <stddef.h>
#include <stdio.h>
#if defined(_WIN32)
#define PS3_PLAIN_ONCE __declspec(selectany)
#else
#define PS3_PLAIN_ONCE __attribute__((weak))
#endif
#ifdef __cplusplus
extern "C" {
#endif
PS3_PLAIN_ONCE void (*g_ps3_plain_text)(char* utf8, size_t cap) = 0;      /* in place; never past cap, always ended */
/* A trophy's name or description (English, from TROPHY.TRP) as the game's own text has it: plain letters in out, 1; 0 = not known.
 * Set by runtime/ppu/ppu_fs_arabic.h: the game's language file holds the trophies too, so it is translated there already. */
PS3_PLAIN_ONCE int (*g_ps3_trophy_text)(const char* en, char* out, size_t cap) = 0;
#ifdef __cplusplus
}
#endif
static inline void ps3_plain_text(char* utf8, size_t cap) { if (g_ps3_plain_text && cap) g_ps3_plain_text(utf8, cap); }
static inline const char* ps3_plain_text_copy(const char* s, char* buf, size_t cap)
{
    if (!s || !g_ps3_plain_text) return s;
    snprintf(buf, cap, "%s", s);
    ps3_plain_text(buf, cap);
    return buf;
}
#endif
