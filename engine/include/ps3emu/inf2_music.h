#ifndef PS3EMU_INF2_MUSIC_H
#define PS3EMU_INF2_MUSIC_H

#ifdef __cplusplus
extern "C" {
#endif

int inf2_music_available(void);
int inf2_music_volume(void);
void inf2_music_set_volume(int percent);
void inf2_music_install(void);

#ifdef __cplusplus
}
#endif

#endif
