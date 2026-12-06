/* rsx_hdtex.h -- the HD texture pack (PS3_HDTEX). work/maps/pc-port-design.md 7.9.
 *
 * The port ships only a loader. The pack -- AI-upscaled versions of the game's picture textures, made once on the
 * pack maker's PC and hosted apart from the port (the maintainer 2026-11-30: "pack online, separate") -- is a folder of
 * <key>.hd3 files (BC1/BC3 with their mip chain), the key being the texture-pack key (eng_texmod_key: the
 * texture's content as the game put it in memory). A player's PC never makes anything.
 *
 *   PS3_HDTEX=1            load the pack from <port>/hdtex (settings.ini; the PC menu's Graphics page; live)
 *   PS3_HDTEX_DIR=<dir>    the pack folder instead
 *   PS3_HDTEX_MAX_SIDE=n   the largest HD side used (default by the card: 8 GB+ 4096, 6 GB 2048, 4 GB 1024,
 *                          integrated 512): a smaller card starts each HD texture lower in its chain
 *   PS3_HDTEX_MAKE=1       the pack MAKER (its PC only): every picture texture the game uploads is staged once into
 *                          <port>/hdtex_make (src/: original + meta, ai_in/: colour for the AI; data textures --
 *                          normal maps, alpha-only maps -- are marked .skp and left out); PS3_HDTEX_MAKE_DIR moves it.
 *                          The pack step (work/hdpack) runs the AI on ai_in and rsx_hdtex_pack_one on each. */
#ifndef RSX_HDTEX_H
#define RSX_HDTEX_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int bc;                 /* 1 = BC1, 3 = BC3 */
    uint32_t w, h, levels;  /* level 0's size, levels in the chain */
    uint8_t* data;          /* every level's blocks, level 0 first */
    uint32_t off[16];       /* each level's offset into data */
} rsx_hdtex_img;

int  rsx_hdtex_on(void);                                   /* load the pack (cheap; live) */
int  rsx_hdtex_make(void);                                 /* the maker stages originals */
int  rsx_hdtex_ready(uint64_t key);                        /* the pack has it */
int  rsx_hdtex_needs(uint64_t key);                        /* the maker: not staged yet, the queue has room */
int  rsx_hdtex_load(uint64_t key, rsx_hdtex_img* out);     /* 1 = read; rsx_hdtex_free after */
/* The render thread: the HD image if it is in RAM (borrowed: valid until rsx_hdtex_trim; never freed by the caller);
 * else 0, and its file is queued for the loader thread (rsx_hdtex_drain gives the key back when it is in). */
int  rsx_hdtex_take(uint64_t key, rsx_hdtex_img* out);
void rsx_hdtex_trim(void);                                 /* at a present: the RAM cap */
void rsx_hdtex_free(rsx_hdtex_img* img);
/* The maker: stage one texture (RGBA8 rows, w x h, level 0; `mips`: the original has a chain). Copies the pixels. */
void rsx_hdtex_request(uint64_t key, const uint8_t* rgba, uint32_t w, uint32_t h, int mips);
uint32_t rsx_hdtex_drain(uint64_t* keys, uint32_t max);    /* keys whose HD image came into RAM since the last call */
/* GitHub #153 #159: the HD upload budget. A texture past the frame's budget is made from its original and its key
 * goes back to the drain list (rsx_hdtex_later), so it turns HD a frame or two later. PS3_HDTEX_FRAME_MB (default 16,
 * 0 = no limit, the old way: every HD texture uploaded whole at its first use). */
void     rsx_hdtex_later(uint64_t key);
uint32_t rsx_hdtex_frame_budget(void);                     /* bytes a frame; 0 = none */

void rsx_hdtex_set_vram(unsigned vram_mb, int integrated); /* the card, at start */
unsigned rsx_hdtex_max_side(void);                         /* the largest HD side this card gets */

/* The pack step (a tool, never the game): the AI's colour (ai: aw x ah, ai_ch channels, an integer multiple of the
 * original) and the original (RGBA w x h: its alpha) into <dir>/<key>.hd3 -- 4x for originals up to 256 a side,
 * else 2x, at most 2048 a side; alpha from the original (cut-outs hard). 1 = written. */
int  rsx_hdtex_pack_one(uint64_t key, const uint8_t* ai, uint32_t aw, uint32_t ah, int ai_ch,
                        const uint8_t* orig, uint32_t w, uint32_t h, int mips, int has_alpha, int hard_alpha, const char* dir);

/* For the menu and the installer: what this PC can do with the pack (vram_mb, integrated from the renderer; 0 =
 * unknown). 2 yes, 1 yes with limits, 0 not recommended; why: one sentence. */
int  rsx_hdtex_verdict(unsigned vram_mb, int integrated, char* why, unsigned why_size);
void rsx_hdtex_stats(unsigned* made, unsigned* queued, unsigned* files, unsigned long long* disk_bytes);
const char* rsx_hdtex_dir(void);

#ifdef __cplusplus
}
#endif
#endif
