/* The samplers of textures that fade in (vk_samp_fade.h): 50 loads of the whole map must not use up the room, the first ones are
 * as the game asks for them, and a fade never reads a finer level than the game allows.
 *   clang -std=gnu17 -O1 engine/libs/video/tests/test_vk_samp_fade.c -o t.exe && t.exe */
#include <stdio.h>
#include <string.h>
#include "../vk_samp_fade.h"

static struct { float lod; unsigned kind; } s_key[1 << 16];
static unsigned s_n, s_bad;
static unsigned s_r = 1; static unsigned rnd(void) { s_r = s_r * 1664525u + 1013904223u; return s_r >> 8; }
static void sampler(float lod, unsigned kind)
{
    for (unsigned i = 0; i < s_n; i++) if (s_key[i].lod == lod && s_key[i].kind == kind) return;
    s_key[s_n].lod = lod; s_key[s_n++].kind = kind;
}
static unsigned play(unsigned room, int fade)
{
    s_n = 0; s_r = 1;
    unsigned first = 0;
    for (unsigned load = 0; load < 50; load++) {
        for (unsigned t = 0; t < 200; t++) {            /* a texture: its wraps, filter and last level, then a fade over ~20 frames */
            const unsigned kind = rnd() % 40u;
            float was = 2.0f;
            for (unsigned at = 256u + rnd() % 13u; ; at = at > 13u ? at - 13u : 0u) {
                const float ask = (float)(at > 256u ? 256u : at) / 256.0f, lod = fade ? vk_samp_fade(ask, s_n, room) : ask;
                if (lod < ask || lod > ask + 1.0f / 16.0f || (at == 0 && lod != 0.0f) || (ask == 1.0f && lod != 1.0f)) s_bad++;
                if (s_n < room / 4u && lod != ask) s_bad++;
                if (lod > was + 1.0f / 16.0f) s_bad++;
                was = lod;
                sampler(lod, kind);
                if (!at) break;
            }
        }
        if (!load) first = s_n;
    }
    printf("  room for %u: %u samplers after one load, %u after 50%s\n", room, first, s_n, fade ? "" : " as the game asks for them");
    return s_n;
}

int main(void)
{
    const unsigned as_asked = play(2048, 0);
    s_bad += as_asked < 3800;                           /* else the test says nothing */
    s_bad += play(3800, 1) >= 3800;
    s_bad += play(2048, 1) >= 2048;
    puts(s_bad ? "FAILED" : "all right");
    return s_bad != 0;
}
