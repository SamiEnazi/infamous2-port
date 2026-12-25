/* audio_surround.h -- (GitHub #206) the game's own surround sound on a PC whose output has 6 or 8 speakers.
 * Part of cellAudio.c (included there once): the choice, the speaker order, the folds, and the test dump.
 *
 * What the game does (1.04): it asks the console how many channels its output carries (cellAudioOutGetState, byte 13,
 * read at 0x5C5B58) and opens an 8-channel port when that is more than 2, a 2-channel port otherwise. With the
 * 8-channel port its sound engine mixes real 5.1 (speaker mask 0x3F) into channels 0..5 and leaves 6 and 7 silent; the
 * movies do the same through a port of their own (six separate tracks, a table each for 2, 6 and 8 speakers at
 * 0x1E5C28). It asks once, at its start: the choice of 2 or more counts for the whole session.
 *
 *   PS3_AUDIO_CHANNELS = auto (unset) | 2 | 6 | 8
 *       auto = what Windows (or Linux) says the output has: 8 or more -> 7.1, 6 or 7 -> 5.1, anything else -> stereo.
 *       2 = always stereo: the game mixes it itself, exactly as it did before this file.
 *       6, 8 = the output is opened with that many channels whatever it says; the system folds what it has not got.
 *
 * Order: the PS3's 8-channel port (front left, front right, centre, LFE, rear left, rear right, side left, side right)
 * is also the order of WASAPI (mask 0x63F) and SDL3, and its first six are 5.1's: no channel changes places. */
#ifndef AUDIO_SURROUND_H
#define AUDIO_SURROUND_H

#define AS_MAX_CH   8
#define AS_DIAG     0.70710678f      /* -3 dB */

/* PS3_AUDIO_CHANNELS: 0 = auto */
static int as_choice_of(const char* e)
{
    if (!e || !*e) return 0;
    const int n = atoi(e);
    return n == 2 || n == 6 || n == 8 ? n : 0;
}
static int as_choice(void)
{
    static int c = -1;
    if (c < 0) c = as_choice_of(getenv("PS3_AUDIO_CHANNELS"));
    return c;
}

/* the channels to open an output with that has `device` of them (0 = not known) */
static int as_out_for(int choice, int device)
{
    if (choice) return choice;
    return device >= 8 ? 8 : device >= 6 ? 6 : 2;
}

/* ---- one block ------------------------------------------------------------------------------------------------- */

/* One port's block (big-endian floats, nch = 1, 2 or 8) added to `wide`, 8 channels in the port's own order. Returns 1
 * when the side pair (6, 7) carries sound: then the port is real 7.1, which this game never sends. */
static int as_add_port(float* wide, const float* src, u32 nch, u32 frames, float level)
{
    int sides = 0;
    for (u32 s = 0; s < frames; s++, wide += AS_MAX_CH) {
        if (nch == 8) {
            for (u32 c = 0; c < 8; c++) {
                const float v = ld_be_f32(&src[s * 8 + c]) * level;
                if (c >= 6 && v != 0.0f) sides = 1;
                wide[c] += v;
            }
        } else {
            wide[0] += ld_be_f32(&src[s * nch]) * level;
            wide[1] += ld_be_f32(&src[s * nch + (nch >= 2 ? 1 : 0)]) * level;
        }
    }
    return sides;
}

/* 8 channels in the port's order -> what the output takes (6 or 8, interleaved), clipped, no sample that is not a
 * number (audio_clip).
 *   8 speakers, the game's 5.1: the surround pair plays on the rear AND the side pair, 3 dB lower on each. That is the
 *     game's own table for eight speakers (its movies, 0x747C10), so nobody sits behind a silent pair.
 *   8 speakers, a real 7.1 port: as it is.
 *   6 speakers: the first six as they are; a real 7.1 port's side pair joins the rear pair 3 dB lower. */
static void as_layout(float* out, const float* wide, u32 frames, int out_ch, int real71)
{
    for (u32 s = 0; s < frames; s++, wide += AS_MAX_CH, out += out_ch) {
        float v[AS_MAX_CH];
        memcpy(v, wide, sizeof v);
        if (out_ch == 8) {
            if (!real71) {
                v[4] *= AS_DIAG; v[5] *= AS_DIAG;
                v[6] = v[4]; v[7] = v[5];
            }
        } else {
            v[4] += v[6] * AS_DIAG;
            v[5] += v[7] * AS_DIAG;
        }
        for (int c = 0; c < out_ch; c++) out[c] = audio_clip(v[c]);
    }
}

/* ---- PS3_AUDIO_DUMP=<file.wav>: exactly what goes to the output (order, volume and all), 32-bit float, for measuring.
 * Test runs only. When the number of channels changes on the way, the next file is <file.wav>.2.wav, .3.wav, ... */
static void as_dump(const float* pcm, u32 frames, int ch)
{
    static const char* path; static int asked, part, open_ch; static FILE* f; static u32 bytes; static unsigned n;
    if (!asked) { asked = 1; path = getenv("PS3_AUDIO_DUMP"); if (path && !*path) path = NULL; }
    if (!path) return;
    if (!f || open_ch != ch) {
        char name[1100];
        if (f) fclose(f);
        if (++part == 1) snprintf(name, sizeof name, "%s", path);
        else snprintf(name, sizeof name, "%s.%d.wav", path, part);
        f = fopen(name, "wb"); open_ch = ch; bytes = 0; n = 0;
        if (!f) { path = NULL; return; }
    }
    if ((n++ & 63) == 0) {   /* the header again every 0.34 s: a run that is ended hard leaves a good file */
        const u32 mask = ch == 8 ? 0x63Fu : ch == 6 ? 0x3Fu : 3u, rate = CELL_AUDIO_SAMPLE_RATE;
        unsigned char h[68] = { 'R','I','F','F', 0,0,0,0, 'W','A','V','E', 'f','m','t',' ', 40,0,0,0, 0xFE,0xFF };
        static const unsigned char guid[16] = { 3,0,0,0,0,0,0x10,0,0x80,0,0,0xAA,0,0x38,0x9B,0x71 };
#define AS_PUT32(at, v) do { const u32 x_ = (u32)(v); h[at] = (unsigned char)x_; h[(at) + 1] = (unsigned char)(x_ >> 8); \
                             h[(at) + 2] = (unsigned char)(x_ >> 16); h[(at) + 3] = (unsigned char)(x_ >> 24); } while (0)
        AS_PUT32(4, 60 + bytes); h[22] = (unsigned char)ch; AS_PUT32(24, rate); AS_PUT32(28, rate * (u32)ch * 4u);
        h[32] = (unsigned char)(ch * 4); h[34] = 32; h[36] = 22; h[38] = 32; AS_PUT32(40, mask);
        memcpy(h + 44, guid, 16); memcpy(h + 60, "data", 4); AS_PUT32(64, bytes);
#undef AS_PUT32
        fseek(f, 0, SEEK_SET); fwrite(h, 1, sizeof h, f); fseek(f, 0, SEEK_END);
    }
    fwrite(pcm, sizeof(float) * (size_t)ch, frames, f);
    bytes += frames * (u32)ch * 4u;
}

/* ---- PS3_AUDIO_TEST_DEVICE=<ch>[,<second>:<ch>...]: the output claims to have <ch> channels, and at each <second> the
 * player "plugs in" another one (the output is opened again, as when Windows' default changes). Test runs only: this
 * PC has two speakers. Returns 0 with no test, else the channels now; *changed = 1 once per change. */
static int as_test_device(double seconds, int* changed)
{
    static struct { double at; int ch; } step[16]; static int n = -1, now;
    if (changed) *changed = 0;
    if (n < 0) {
        const char* e = getenv("PS3_AUDIO_TEST_DEVICE");
        n = 0;
        while (e && *e && n < 16) {
            const char* colon = strchr(e, ':'); const char* comma = strchr(e, ',');
            if (colon && (!comma || colon < comma)) { step[n].at = atof(e); step[n].ch = atoi(colon + 1); }
            else { step[n].at = 0.0; step[n].ch = atoi(e); }
            n++;
            e = comma ? comma + 1 : NULL;
        }
    }
    if (!n) return 0;
    while (now + 1 < n && seconds >= step[now + 1].at) { now++; if (changed) *changed = 1; }
    return step[now].ch;
}

#endif /* AUDIO_SURROUND_H */
