# Fonts

Open fonts the port carries, so Setup, the launcher and the F2 menu look the same on every Windows edition, under
Wine/Proton and on Linux. Each folder holds the font files and their license (`OFL.txt`, SIL Open Font License 1.1).
The fonts are unmodified copies from their official sources, except `NotoSansArabic/` (cut down, see its row); they are
not the game's.

| Folder | Font | Version | Used by | Source |
|---|---|---|---|---|
| `ComicNeue/` | Comic Neue Regular, Bold | 2.003 | Setup and launcher: body text | [google/fonts `ofl/comicneue`](https://github.com/google/fonts/tree/main/ofl/comicneue) (project: [crozynski/comicneue](https://github.com/crozynski/comicneue)) |
| `Anton/` | Anton Regular | 2.116 | Setup and launcher: headings, buttons, the burst | [google/fonts `ofl/anton`](https://github.com/google/fonts/tree/main/ofl/anton) (project: [googlefonts/AntonFont](https://github.com/googlefonts/AntonFont)) |
| `BarlowCondensed/` | Barlow Condensed Regular | 1.408 | Launcher: small links and footer | [google/fonts `ofl/barlowcondensed`](https://github.com/google/fonts/tree/main/ofl/barlowcondensed) (project: [jpt/barlow](https://github.com/jpt/barlow)) |
| `NotoSans/` | Noto Sans Regular, SemiBold, Bold (unhinted) | 2.015 | F2 menu (Latin, Latin Extended, Greek, Cyrillic) | [notofonts.github.io `fonts/NotoSans/unhinted/ttf`](https://github.com/notofonts/notofonts.github.io/tree/main/fonts/NotoSans/unhinted/ttf) (project: [notofonts/latin-greek-cyrillic](https://github.com/notofonts/latin-greek-cyrillic)) |
| `NotoSansArabic/` | Noto Sans Arabic Regular, SemiBold, Bold ("Noto Sans Arabic Menu") | 2.004, **modified** | F2 menu and launcher in Arabic | the variable [Noto Sans Arabic](https://github.com/notofonts/arabic), made static, cut down to the letters a menu needs and given Noto Sans's line height by `tools/make_arabic_font.py` |

Setup.exe carries Comic Neue, Anton and Barlow Condensed inside itself (`tools/setup_exe/build.cmd` embeds them).
The game looks for `assets/fonts/NotoSans` (and `NotoSansArabic` when the menu is in Arabic) beside its program or up to four folders above it (`PS3_FONTS_DIR`
overrides); without it, it uses the PC's own fonts as before.
Chinese letters come from the PC's own fonts (`engine/libs/video/vk_overlay_cn.h` lists them): none is here.
