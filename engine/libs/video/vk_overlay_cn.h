/* Simplified Chinese for the overlay's text: its names, its letters, where a line may end, the fonts a PC has for it. No library, no ImGui. */
#ifndef VK_OVERLAY_CN_H
#define VK_OVERLAY_CN_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <string>

/* A setting's value that names simplified Chinese: zh, zh-cn, zh_CN, zh-sg, zh-hans, zh-s, chinese_s, in any case. ("chinese" is the
 * game's traditional one.) */
static inline bool cn_named(const char* v)
{
    static const char* const k[] = { "zh", "zh-cn", "zh-sg", "zh-hans", "zh-s", "chinese-s" };
    for (const char* n : k) {
        size_t i = 0;
        for (; v && v[i] && n[i]; i++) {
            const char c = v[i] == '_' ? '-' : v[i] >= 'A' && v[i] <= 'Z' ? (char)(v[i] | 32) : v[i];
            if (c != n[i]) break;
        }
        if (v && !v[i] && !n[i]) return true;
    }
    return false;
}

static inline bool cn_letter(uint32_t c)                        /* characters, and the signs of their own width: a line may end at them */
{
    return (c >= 0x2E80 && c <= 0x9FFF) || (c >= 0xF900 && c <= 0xFAFF) || (c >= 0xFF01 && c <= 0xFF60) || (c >= 0x20000 && c <= 0x3FFFF);
}
static inline bool cn_has(const char* b, const char* e)         /* any of them: E2 BA.. - E9, EF A4..AB / BC / BD */
{
    for (; b < e; b++) {
        const unsigned char c = (unsigned char)*b;
        if (c < 0xE2) continue;
        const unsigned char d = e - b >= 3 ? (unsigned char)b[1] : 0;
        if (d && ((c >= 0xE3 && c <= 0xE9) || (c == 0xE2 && d >= 0xBA) || (c == 0xEF && ((d >= 0xA4 && d <= 0xAB) || d == 0xBC || d == 0xBD)))) return true;
    }
    return false;
}

static inline bool cn_one_of(uint32_t c, const uint16_t* k, size_t n) { for (size_t i = 0; i < n; i++) if (k[i] == c) return true; return false; }

/* May a line end between these two? Beside every Chinese character, but no line begins with a sign that closes or ends with one that opens. */
static inline bool cn_break(unsigned int before, unsigned int c)
{
    static const uint16_t closing[] = { '!', '%', ')', ',', '.', ':', ';', '?', ']', '}', 0xB0, 0xB7, 0xBB, 0x2014, 0x2019, 0x201D, 0x2026, 0x2030, 0x3001, 0x3002, 0x3009,
                                        0x300B, 0x300D, 0x300F, 0x3011, 0xFF01, 0xFF05, 0xFF09, 0xFF0C, 0xFF0E, 0xFF1A, 0xFF1B, 0xFF1F, 0xFF5E };
    static const uint16_t opening[] = { '(', '[', '{', '$', 0xAB, 0x2018, 0x201C, 0x3008, 0x300A, 0x300C, 0x300E, 0x3010, 0xFF08 };
    if (before <= ' ' || c <= ' ' || (!cn_letter(before) && !cn_letter(c))) return false;
    return !cn_one_of(c, closing, sizeof closing / sizeof *closing) && !cn_one_of(before, opening, sizeof opening / sizeof *opening);
}

/* A font file as it is in memory: is face `no` of it one that can be drawn (TrueType or plain PostScript outlines), and how high is its line
 * (from the top of the letters to the bottom) for letters of size 1? 0: it can't be used. */
static inline float cn_font_height(const unsigned char* d, size_t n, int no)
{
    const auto u16 = [&](size_t p) { return p + 2 <= n ? (unsigned)d[p] << 8 | d[p + 1] : 0u; };
    const auto u32 = [&](size_t p) { return (size_t)u16(p) << 16 | u16(p + 2); };
    if (n < 64) return 0;
    size_t at = 0;
    if (!memcmp(d, "ttcf", 4)) { if (no < 0 || (size_t)no >= u32(8)) return 0; at = u32(12 + 4 * (size_t)no); }
    else if (no) return 0;
    float em = 0, high = 0;
    bool shapes = false, map = false;
    for (size_t i = 0, k = u16(at + 4); i < k; i++) {
        const size_t t = at + 12 + 16 * i;
        if (t + 16 > n) return 0;
        const size_t p = u32(t + 8);
        if (p >= n) return 0;
        if (!memcmp(d + t, "head", 4)) em = (float)u16(p + 18);
        else if (!memcmp(d + t, "hhea", 4)) high = (float)((int16_t)u16(p + 4) - (int16_t)u16(p + 6));
        else if (!memcmp(d + t, "glyf", 4) || !memcmp(d + t, "CFF ", 4)) shapes = true;
        else if (!memcmp(d + t, "cmap", 4)) map = true;
    }
    return shapes && map && em > 0 && high > 0 ? high / em : 0;
}

/* Where the PC's own fonts with simplified Chinese are, the best first; `no`: which face of a collection. */
struct CnFontFile { const char* name; int no; };
static inline const CnFontFile* cn_fonts(bool bold)
{
#ifdef _WIN32
    static const CnFontFile k[2][7] = {
        { { "msyh.ttc", 0 }, { "msyh.ttf", 0 }, { "Deng.ttf", 0 }, { "simhei.ttf", 0 }, { "simsun.ttc", 0 }, { NULL, 0 } },
        { { "msyhbd.ttc", 0 }, { "msyhbd.ttf", 0 }, { "Dengb.ttf", 0 }, { NULL, 0 } } };
#else
    static const CnFontFile k[2][20] = {
        { { "noto-cjk/NotoSansCJK-Regular.ttc", 2 }, { "opentype/noto/NotoSansCJK-Regular.ttc", 2 }, { "google-noto-cjk/NotoSansCJK-Regular.ttc", 2 },
          { "google-noto-sans-cjk-fonts/NotoSansCJK-Regular.ttc", 2 }, { "noto/NotoSansCJK-Regular.ttc", 2 }, { "truetype/noto/NotoSansCJK-Regular.ttc", 2 },
          { "adobe-source-han-sans/SourceHanSansCN-Regular.otf", 0 }, { "opentype/source-han-sans/SourceHanSansCN-Regular.otf", 0 },
          { "wenquanyi/wqy-microhei/wqy-microhei.ttc", 0 }, { "truetype/wqy/wqy-microhei.ttc", 0 }, { "wqy-microhei-fonts/wqy-microhei.ttc", 0 }, { "wqy-microhei/wqy-microhei.ttc", 0 },
          { "wenquanyi/wqy-zenhei/wqy-zenhei.ttc", 0 }, { "truetype/wqy/wqy-zenhei.ttc", 0 }, { "wqy-zenhei-fonts/wqy-zenhei.ttc", 0 },
          { "truetype/droid/DroidSansFallbackFull.ttf", 0 }, { "google-droid-sans-fonts/DroidSansFallbackFull.ttf", 0 }, { "google-noto-sans-cjk-vf-fonts/NotoSansCJK-VF.ttc", 2 }, { NULL, 0 } },
        { { "noto-cjk/NotoSansCJK-Bold.ttc", 2 }, { "opentype/noto/NotoSansCJK-Bold.ttc", 2 }, { "google-noto-cjk/NotoSansCJK-Bold.ttc", 2 },
          { "google-noto-sans-cjk-fonts/NotoSansCJK-Bold.ttc", 2 }, { "noto/NotoSansCJK-Bold.ttc", 2 }, { "truetype/noto/NotoSansCJK-Bold.ttc", 2 },
          { "adobe-source-han-sans/SourceHanSansCN-Bold.otf", 0 }, { "opentype/source-han-sans/SourceHanSansCN-Bold.otf", 0 }, { NULL, 0 } } };
#endif
    return k[bold];
}
/* the folders those names are in; NULL ends it */
static inline std::string cn_font_folder(int i)
{
    const auto env = [](const char* n) { const char* e = getenv(n); return std::string(e ? e : ""); };
#ifdef _WIN32
    if (i) return "";
    std::string w = env("SystemRoot");
    if (w.empty()) w = env("windir");
    return (w.empty() ? "C:\\Windows" : w) + "\\Fonts\\";
#else
    static const char* const k[] = { "/usr/share/fonts/", "/usr/local/share/fonts/", "/run/host/usr/share/fonts/", "/run/host/fonts/" };
    if (i < 4) return k[i];
    const std::string home = env("HOME");
    return i == 4 && !home.empty() ? home + "/.local/share/fonts/" : "";
#endif
}
#endif
