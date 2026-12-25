/* A sample that is not a number never reaches the sound device: it becomes silence, its neighbours and the other ports'
 * samples stay as they are, and every ordinary value is clipped as before. The real mixer, no device, no thread.
 *   clang -std=gnu17 -O2 -msse4.1 -I engine/include -I engine engine/libs/audio/tests/test_audio_nan.c -o t.exe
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
void pc_guns_sound_mix(float* out, int frames) { (void)out; (void)frames; }
void pc_fp_air_mix(float* out, int frames) { (void)out; (void)frames; }
unsigned long long ps3_ms_now(void) { return 0; }
uint32_t sys_event_find_queue_by_key(uint64_t k) { (void)k; return 0; }
uint32_t sys_event_queue_create_direct(uint64_t k, int32_t n) { (void)k; (void)n; return 0; }
int sys_event_queue_push_by_id(uint32_t i, uint64_t s, uint64_t a, uint64_t b, uint64_t c) { (void)i; (void)s; (void)a; (void)b; (void)c; return 0; }

static int s_bad;
#define CHECK(x) do { if (!(x)) { s_bad++; printf("FAIL line %d: %s\n", __LINE__, #x); } } while (0)
static uint32_t bits(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static float fl(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static void put(float* p, uint32_t u) { u = __builtin_bswap32(u); memcpy(p, &u, 4); }      /* as the game writes it */
static float old_clip(float v) { if (v > 1.0f) v = 1.0f; if (v < -1.0f) v = -1.0f; return v; }

int main(void)
{
    static float buf[2][CELL_AUDIO_BLOCK_SAMPLES * 2];
    static const uint32_t odd[] = { 0x7FC00000u, 0xFFC00000u, 0x7F800001u, 0xFFFFFFFFu };      /* no numbers, both signs */
    enum { N = CELL_AUDIO_BLOCK_SAMPLES };
    mutex_init(&s_audio_mutex);
    for (int p = 0; p < 2; p++) {
        AudioPortSlot* s = &s_ports[p];
        s->in_use = s->running = 1; s->param.nChannel = 2; s->param.nBlock = 1; s->param.level = 1.0f; s->buffer = buf[p];
    }
    for (int i = 0; i < N * 2; i++) { put(&buf[0][i], bits(0.25f)); put(&buf[1][i], bits(0.125f)); }
    for (int i = 0; i < 4; i++) put(&buf[0][10 + 3 * i], odd[i]);
    put(&buf[0][40], 0x7F800000u); put(&buf[0][41], 0xFF800000u);                              /* +- infinity: full scale */
    put(&buf[0][42], 0x7F800000u); put(&buf[1][42], 0xFF800000u);                              /* their sum: no number */
    put(&buf[0][43], bits(3.0f)); put(&buf[0][44], bits(-3.0f));
    audio_mix_one_block();
    for (int i = 0; i < N * 2; i++) {
        const int nan_in = i == 42 || (i >= 10 && i <= 19 && (i - 10) % 3 == 0);
        const float want = nan_in ? 0.0f : i == 40 || i == 43 ? 1.0f : i == 41 || i == 44 ? -1.0f : 0.375f;
        if (bits(s_mix_buffer[i]) != bits(want)) { s_bad++; printf("FAIL sample %d: %g (%08X), wanted %g\n", i, s_mix_buffer[i], bits(s_mix_buffer[i]), want); }
    }
    /* every 251st bit pattern: a number is clipped to the same bits as before, anything else is 0 */
    unsigned long long n = 0, nn = 0;
    for (uint64_t u = 0; u < 0x100000000ull; u += 251) {
        const float v = fl((uint32_t)u), r = audio_clip(v);
        const int no = (u & 0x7FFFFFFFu) > 0x7F800000u;
        n++; nn += no;
        if (bits(r) != (no ? 0u : bits(old_clip(v)))) { if (s_bad++ < 5) printf("FAIL %08X -> %08X\n", (unsigned)u, bits(r)); }
    }
    CHECK(nn > 0 && n > nn);
    printf("audio nan: one block of two ports, %llu values (%llu no numbers): %s\n", n, nn, s_bad ? "FAILED" : "all right");
    return s_bad != 0;
}
