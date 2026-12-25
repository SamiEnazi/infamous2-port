/* (GitHub #206) Surround: what the ports hold reaches the right speaker, nothing is lost, nothing that is not a number or
 * over full scale gets out, and two speakers get exactly the stereo mix. The real mixer, no device, no thread.
 *   clang -std=gnu17 -O2 -msse4.1 -I engine/include -I engine engine/libs/audio/tests/test_audio_surround.c -o t.exe
 *         -lole32 -luuid -lwinmm && t.exe          (from the repository; Windows: cellAudio.c needs SDL3 elsewhere) */
#include "../cellAudio.c"
#include <math.h>
#include <stdio.h>

uint8_t* vm_base; uint32_t ppu_vm_size; int g_resv_store_active; uint32_t g_ww_lo, g_ww_hi;
void ppu_resv_break_store(uint64_t ea) { (void)ea; }
void ps3_ww_report_inline(uint32_t a, uint64_t v, int w) { (void)a; (void)v; (void)w; }
int spu_coh_is_reserved(uint32_t a) { (void)a; return 0; }
void spu_coh_notify_write_from_ppu(uint32_t a) { (void)a; }
uint64_t spu_lockline_mask_range(uint32_t a, uint32_t n) { (void)a; (void)n; return 0; }
void spu_lockline_lock_mask(uint64_t m) { (void)m; }
void spu_lockline_unlock_mask(uint64_t m) { (void)m; }
static float s_gun;   /* our own sounds: stereo, left = s_gun, right = -s_gun */
void pc_guns_sound_mix(float* out, int frames) { for (int i = 0; i < frames; i++) { out[i * 2] += s_gun; out[i * 2 + 1] -= s_gun; } }
void pc_fp_air_mix(float* out, int frames) { (void)out; (void)frames; }
unsigned long long ps3_ms_now(void) { return 0; }
uint32_t sys_event_find_queue_by_key(uint64_t k) { (void)k; return 0; }
uint32_t sys_event_queue_create_direct(uint64_t k, int32_t n) { (void)k; (void)n; return 0; }
int sys_event_queue_push_by_id(uint32_t i, uint64_t s, uint64_t a, uint64_t b, uint64_t c) { (void)i; (void)s; (void)a; (void)b; (void)c; return 0; }

enum { N = CELL_AUDIO_BLOCK_SAMPLES };
static int s_bad;
#define CHECK(x) do { if (!(x)) { s_bad++; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)
static void put(float* p, float f) { uint32_t u; memcpy(&u, &f, 4); u = __builtin_bswap32(u); memcpy(p, &u, 4); }   /* as the game writes it */
static float fl(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static int near_(float a, float b) { return fabsf(a - b) < 1e-6f; }

static float buf[2][N * 8];
static void port(int p, int nch)
{
    AudioPortSlot* s = &s_ports[p];
    memset(s, 0, sizeof *s);
    s->in_use = s->running = 1; s->param.nChannel = (u64)nch; s->param.nBlock = 1; s->param.level = 1.0f; s->buffer = buf[p];
}
static void fill(int p, int nch, const float* v) { for (int i = 0; i < N; i++) for (int c = 0; c < nch; c++) put(&buf[p][i * nch + c], v[c]); }
static void expect(const char* what, const float* got, int ch, const float* want)
{
    for (int i = 0; i < N; i += 51) for (int c = 0; c < ch; c++)
        if (!near_(got[i * ch + c], want[c])) { s_bad++; printf("FAIL %s: channel %d = %g, wanted %g\n", what, c, got[i * ch + c], want[c]); return; }
}

int main(void)
{
    mutex_init(&s_audio_mutex);

    /* the choice, and what an output gets */
    CHECK(as_choice_of(NULL) == 0 && as_choice_of("") == 0 && as_choice_of("auto") == 0 && as_choice_of("2") == 2);
    CHECK(as_choice_of("6") == 6 && as_choice_of("8") == 8 && as_choice_of("7") == 0 && as_choice_of("-6") == 0 && as_choice_of("60") == 0);
    { static const int dev[] = { 0, 1, 2, 4, 5, 6, 7, 8, 12 }, want[] = { 2, 2, 2, 2, 2, 6, 6, 8, 8 };
      for (int i = 0; i < 9; i++) { CHECK(as_out_for(0, dev[i]) == want[i]); CHECK(as_out_for(2, dev[i]) == 2 && as_out_for(6, dev[i]) == 6 && as_out_for(8, dev[i]) == 8); } }

    /* one channel at a time: the game's 5.1 (0..5 of the 8-channel port) on 6, 8 and 2 speakers */
    s_game_ch = 6;
    for (int c = 0; c < 6; c++) {
        float v[8] = { 0 }; v[c] = 0.5f;
        port(0, 8);
        s_out_ch = 6; fill(0, 8, v); audio_mix_one_block();
        { float w[6] = { 0 }; w[c] = 0.5f; expect("5.1 on 6", s_out, 6, w); }
        s_out_ch = 8; fill(0, 8, v); audio_mix_one_block();
        { float w[8] = { 0 }; if (c < 4) w[c] = 0.5f; else w[c] = w[c + 2] = 0.5f * 0.70710678f; expect("5.1 on 8", s_out, 8, w); }
        { static const float L[6] = { 1, 0, 0.70710678f, 0.31622777f, 0.8660254f, 0.5f }, R[6] = { 0, 1, 0.70710678f, 0.31622777f, 0.5f, 0.8660254f };
          float w[2] = { 0.5f * L[c], 0.5f * R[c] };
          expect("the stereo fold beside 8", s_mix_buffer, 2, w);
          s_out_ch = 2; fill(0, 8, v); audio_mix_one_block();
          expect("5.1 on 2", s_mix_buffer, 2, w); }
    }
    CHECK(s_real71 == 0);

    /* two ports (the game's sound and a movie), a stereo port among them, and our own stereo sounds: all add up */
    { const float a[8] = { .10f, .20f, .30f, .05f, .15f, .25f, 0, 0 }, st[2] = { .01f, .02f };
      s_gun = 0.03f; s_out_ch = 6; port(0, 8); port(1, 2); fill(0, 8, a); fill(1, 2, st); audio_mix_one_block();
      const float w[6] = { .14f, .19f, .30f, .05f, .15f, .25f }; expect("two ports and our own", s_out, 6, w); s_gun = 0; s_ports[1].in_use = 0; }

    /* not a number, infinity, too loud: silence or full scale, only where it was (the rear pair feeds two speakers) */
    { float v[8] = { fl(0x7FC00000u), fl(0x7F800000u), fl(0xFF800000u), 3.0f, fl(0xFFFFFFFFu), -9.0f, 0, 0 };
      s_out_ch = 6; port(0, 8); fill(0, 8, v); audio_mix_one_block();
      const float w6[6] = { 0, 1, -1, 1, 0, -1 }; expect("odd values on 6", s_out, 6, w6);
      s_out_ch = 8; fill(0, 8, v); audio_mix_one_block();
      const float w8[8] = { 0, 1, -1, 1, 0, -1, 0, -1 }; expect("odd values on 8", s_out, 8, w8);
      for (int i = 0; i < N * 2; i++) CHECK(s_mix_buffer[i] >= -1.0f && s_mix_buffer[i] <= 1.0f); }

    /* a real 7.1 port: as it is on 8, its side pair with the rear one on 6 */
    { const float v[8] = { .1f, .2f, .3f, .4f, .05f, .06f, .07f, .08f };
      s_out_ch = 8; port(0, 8); fill(0, 8, v); audio_mix_one_block(); CHECK(s_real71 == 1); expect("7.1 on 8", s_out, 8, v);
      s_out_ch = 6; fill(0, 8, v); audio_mix_one_block();
      const float w[6] = { .1f, .2f, .3f, .4f, .05f + .07f * 0.70710678f, .06f + .08f * 0.70710678f }; expect("7.1 on 6", s_out, 6, w); s_real71 = 0; }

    /* the ring block is cleared after it was heard */
    for (int i = 0; i < N * 8; i++) CHECK(buf[0][i] == 0.0f);

    printf("audio surround: order, folds, sums, odd values: %s\n", s_bad ? "FAILED" : "all right");
    return s_bad != 0;
}
