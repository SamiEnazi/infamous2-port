/*
 * ps3recomp - cellAudio HLE implementation
 *
 * Real audio mixing and output. A background mixing thread reads audio data
 * from each active port's buffer in guest memory, mixes them, and outputs
 * to the host audio device.
 *
 * Backend selection:
 *   - Windows default: WASAPI (via mmdeviceapi)
 *   - Everywhere else / if PS3RECOMP_AUDIO_USE_SDL defined: SDL3 audio
 *
 * Define PS3RECOMP_AUDIO_USE_SDL (or the older PS3RECOMP_AUDIO_USE_SDL2) to
 * force the SDL backend on Windows.
 */

#include "../../runtime/memory/vm.h"   /* vm_commit */
#include "../../include/ps3emu/log_first.h"   /* PS3_LOG_FIRST */
#include "cellAudio.h"
#include "../../include/ps3emu/ps3_toggles.h"   /* PS3_AUDIO_VOLUME live (PS3_TOGGLE_FILE) */
#include "pc_guns_sound.h"
#include "pc_fp_air.h"
#include "../../runtime/ppu/ppu_memory.h"   /* vm_base, vm_read64, vm_write32 */
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <math.h>
#include <ctype.h>
#ifdef __linux__
/* (GitHub #101) The PipeWire-or-PulseAudio choice is SDL3's own now: its "pipewire" driver is tried first and
 * steps aside (to "pulseaudio") when PipeWire lists no audio devices -- Ubuntu 22.04 and others run PipeWire for
 * screen sharing next to PulseAudio -- or is older than 1.0. The hand pick SDL2 needed (pipewire when the
 * pipewire-pulse process ran and its socket was there) is gone. SDL_AUDIO_DRIVER=<name> (SDL2's
 * SDL_AUDIODRIVER too: SDL3 reads the old name when the new one is unset) still chooses. */

/* (GitHub #122, #120) SDL's audio init runs on a game thread (cellAudioInit) while cellPad's controller
 * thread and the window's event pump (RSX thread) call into SDL. SDL's init is not made for that, and
 * sdl2-compat (SteamOS, Bazzite) keeps lists without a lock: #122's Bazzite log aborts with "corrupted size
 * vs. prev_size" at exactly this point, just after a controller was opened. So the init and the device open
 * take the lock cellPad already holds around its own SDL work and the pump's queue drain (a pump that finds
 * it held skips one 4 ms pass). Weak: the audio tests build this file without cellPad.c.
 * PS3_AUDIO_SDL_LOCK=0 = without it, as before. */
void cellPad_host_sdl_lock(void) __attribute__((weak));
void cellPad_host_sdl_unlock(void) __attribute__((weak));
static int audio_sdl_lock(void)
{
    const char* e = getenv("PS3_AUDIO_SDL_LOCK");
    if ((e && *e == '0') || !cellPad_host_sdl_lock || !cellPad_host_sdl_unlock) return 0;
    cellPad_host_sdl_lock();
    return 1;
}
#endif

/* Event-queue push/lookup (runtime/syscalls/sys_event.c). Forward-declared
 * rather than including sys_event.h to avoid pulling PPU context/syscall
 * table types into the HLE audio module. */
extern int      sys_event_queue_push_by_id(uint32_t queue_id,
                                            uint64_t source, uint64_t data1,
                                            uint64_t data2,  uint64_t data3);
extern uint32_t sys_event_find_queue_by_key(uint64_t key);
extern uint32_t sys_event_queue_create_direct(uint64_t key, int32_t size);

/* ---------------------------------------------------------------------------
 * Backend selection
 * -----------------------------------------------------------------------*/

#if defined(PS3RECOMP_AUDIO_USE_SDL) || defined(PS3RECOMP_AUDIO_USE_SDL2)
  #define AUDIO_BACKEND_SDL     1
  #define AUDIO_BACKEND_WASAPI  0
#elif defined(_WIN32)
  #define AUDIO_BACKEND_SDL     0
  #define AUDIO_BACKEND_WASAPI  1
#else
  #define AUDIO_BACKEND_SDL     1
  #define AUDIO_BACKEND_WASAPI  0
#endif

#if AUDIO_BACKEND_WASAPI
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #include <windows.h>
  #include <mmdeviceapi.h>
  #include <audioclient.h>
  #include <process.h>

  /* Define WASAPI COM GUIDs (avoids needing uuid.lib linkage for these) */
  #ifdef __cplusplus
    #define GUID_SECT
  #else
    #define GUID_SECT
  #endif
  #ifndef DEFINE_AUDIO_GUID
    #ifdef INITGUID
      #define DEFINE_AUDIO_GUID(name, l, w1, w2, b1, b2, b3, b4, b5, b6, b7, b8) \
              const GUID name = { l, w1, w2, { b1, b2, b3, b4, b5, b6, b7, b8 } }
    #else
      #define DEFINE_AUDIO_GUID(name, l, w1, w2, b1, b2, b3, b4, b5, b6, b7, b8) \
              const GUID name = { l, w1, w2, { b1, b2, b3, b4, b5, b6, b7, b8 } }
    #endif
  #endif
  DEFINE_AUDIO_GUID(ps3r_CLSID_MMDeviceEnumerator, 0xBCDE0395,0xE52F,0x467C,0x8E,0x3D,0xC4,0x57,0x92,0x91,0x69,0x2E);
  DEFINE_AUDIO_GUID(ps3r_IID_IMMDeviceEnumerator,  0xA95664D2,0x9614,0x4F35,0xA7,0x46,0xDE,0x8D,0xB6,0x36,0x17,0xE6);
  DEFINE_AUDIO_GUID(ps3r_IID_IAudioClient,         0x1CB9AD4C,0xDBFA,0x4c32,0xB1,0x78,0xC2,0xF5,0x68,0xA7,0x03,0xB2);
  DEFINE_AUDIO_GUID(ps3r_IID_IAudioRenderClient,   0xF294ACFC,0x3146,0x4483,0xA7,0xBF,0xAD,0xDC,0xA7,0xC2,0x60,0xE2);
  DEFINE_AUDIO_GUID(ps3r_IID_IMMNotificationClient, 0x7991EEC9,0x7E89,0x4D85,0x83,0x90,0x6C,0x70,0x3C,0xEC,0x60,0xC0);
  DEFINE_AUDIO_GUID(ps3r_IID_IUnknown,             0x00000000,0x0000,0x0000,0xC0,0x00,0x00,0x00,0x00,0x00,0x00,0x46);

  /* Map to the names used in the code */
  #define IID_IMMDeviceEnumerator  ps3r_IID_IMMDeviceEnumerator
  #define CLSID_MMDeviceEnumerator ps3r_CLSID_MMDeviceEnumerator
  #define IID_IAudioClient         ps3r_IID_IAudioClient
  #define IID_IAudioRenderClient   ps3r_IID_IAudioRenderClient
#endif

#if AUDIO_BACKEND_SDL
  #include <SDL3/SDL.h>
#endif

/* Portable threading */
#ifdef _WIN32
  #include <windows.h>
  typedef HANDLE thread_t;
  typedef CRITICAL_SECTION mutex_t;
  #define mutex_init(m)    InitializeCriticalSection(m)
  #define mutex_destroy(m) DeleteCriticalSection(m)
  #define mutex_lock(m)    EnterCriticalSection(m)
  #define mutex_unlock(m)  LeaveCriticalSection(m)
#else
  #include <pthread.h>
  #include <unistd.h>
  #include <time.h>
  typedef pthread_t thread_t;
  typedef pthread_mutex_t mutex_t;
  #define mutex_init(m)    pthread_mutex_init(m, NULL)
  #define mutex_destroy(m) pthread_mutex_destroy(m)
  #define mutex_lock(m)    pthread_mutex_lock(m)
  #define mutex_unlock(m)  pthread_mutex_unlock(m)
#endif

/* ---------------------------------------------------------------------------
 * Internal state
 * -----------------------------------------------------------------------*/

/* Per-port audio buffer allocated on the host side.
 * In a full emulator these would be in guest VM memory; here we allocate
 * host buffers and expose their addresses through portAddr/readIndexAddr. */
#define AUDIO_PORT_BUF_MAX  (CELL_AUDIO_BLOCK_32 * CELL_AUDIO_BLOCK_SAMPLES * CELL_AUDIO_PORT_8CH)

typedef struct {
    int                  in_use;
    int                  running;
    CellAudioPortParam   param;
    float*               buffer;        /* host audio buffer (float samples) */
    u32                  buf_size;       /* buffer size in bytes */
    u64                  read_index;     /* current read position (block index) */
    u64                  write_index;    /* where the game is writing */
    /* For address reporting to guest */
    u64                  port_addr;      /* guest-visible buffer address */
    u64                  read_idx_addr;  /* guest-visible read index address */
} AudioPortSlot;

static int            s_audio_initialized = 0;
static AudioPortSlot  s_ports[CELL_AUDIO_PORT_MAX];

/* Event queue notification */
typedef struct {
    int  in_use;
    u64  key;
} AudioNotifySlot;
static AudioNotifySlot s_notify_queues[CELL_AUDIO_MAX_NOTIFY_EVENT_QUEUES];

/* Timestamp anchor for cellAudioGetPortTimestamp (microseconds, set at init) */
static u64            s_audio_start_us = 0;

/* Mixing thread */
static unsigned long long g_audio_dropped;   /* frames the device had no room for */
static volatile int  s_mix_thread_running = 0;
static thread_t      s_mix_thread;
#ifndef _WIN32
/* Is s_mix_thread a thread that exists and has not been joined? The Win32
 * branch asks that of the HANDLE itself, which it nulls after closing;
 * pthread_t has no such value, so carry the flag. */
static int           s_mix_thread_live = 0;
#endif
static mutex_t       s_audio_mutex;

/* Output mix buffer (stereo, one block worth) */
static float s_mix_buffer[CELL_AUDIO_BLOCK_SAMPLES * 2];

/* (GitHub #206) surround, audio_surround.h. s_out_ch: the channels the open output takes, 2 (everything below as it
 * always was), 6 or 8; set where the output is opened, used by the mixing thread. s_game_ch: what the game was told its
 * output carries (cellAudio_game_channels), 2 or 6, for the whole session; with 2 nothing here is ever wide. */
static int            s_out_ch = 2;
static volatile int   s_game_ch = 2;
static float          s_wide[CELL_AUDIO_BLOCK_SAMPLES * 8];   /* the ports' sound, 8 channels in the port's order */
static float          s_out[CELL_AUDIO_BLOCK_SAMPLES * 8];    /* ... as the output takes it, s_out_ch channels */
static int            s_real71;                               /* a port sent sound for the side pair */

/* Guest PCM is BIG-ENDIAN float32; the port buffer is a raw vm_base view, so
 * every sample must be byte-swapped before use. Reading it as a host float
 * turned the whole mix into denormal noise -- silence after clipping (LBP
 * had a verified end-to-end pipeline with no audible output). */
static inline float ld_be_f32(const float* p)
{
    u32 v;
    memcpy(&v, p, 4);
    v = (v >> 24) | ((v >> 8) & 0xFF00u) | ((v << 8) & 0xFF0000u) | (v << 24);
    float f;
    memcpy(&f, &v, 4);
    return f;
}

/* [-1, 1]; a sample that is not a number becomes silence (both comparisons with it are false, so a plain clip would
 * hand it to the sound device). tests/test_audio_nan.c */
static inline float audio_clip(float v)
{
    return v >= -1.0f ? (v <= 1.0f ? v : 1.0f) : v < -1.0f ? -1.0f : 0.0f;
}

#include "audio_surround.h"

/* ---------------------------------------------------------------------------
 * Host audio output backend
 * -----------------------------------------------------------------------*/

/* PS3_AUDIO_VOLUME=0..100: the host's master volume in percent (100 = the
 * title's own mix, unchanged). Applied to the final mix just before the
 * device, on a squared curve so the slider sounds even (50 is about -12 dB,
 * 25 about -24 dB); 0 is silence. Like PS3_AUDIO_MUTE it only touches what the
 * host plays, never what the title sees. */
static float audio_volume_gain(const char* e)
{
    if (!e || !*e) return 1.0f;
    char* end = NULL;
    double v = strtod(e, &end);
    if (end == e || v != v) return 1.0f;
    if (v < 0) v = 0;
    if (v > 100) v = 100;
    return (float)((v / 100.0) * (v / 100.0));
}

/* The gain in use, file scope so the in-game menu (ps3_overlay.mm) can set
 * the volume live: < 0 until PS3_AUDIO_VOLUME is first read. */
static volatile float s_host_gain = -1.0f;
static volatile int   s_host_volume = -1;   /* percent, as the menu shows it */
/* PS3_TOGGLE_FILE can change PS3_AUDIO_VOLUME while the game runs: the
 * watcher only marks it, and the next mixed block re-reads the text. The
 * in-game menu's slider sets the gain directly; whichever moved last wins. */
static volatile int   s_host_volume_dirty;
static void audio_volume_changed(int id, int v) { (void)id; (void)v; s_host_volume_dirty = 1; }
static float cellAudio_host_gain(void)
{
    float gain = s_host_gain;
    if (__builtin_expect(s_host_volume_dirty, 0) && gain >= 0) {
        s_host_volume_dirty = 0;
        char buf[PS3_TOGGLE_STR];
        const char* e = ps3_toggle_str(PS3T_AUDIO_VOLUME, buf, sizeof buf);
        gain = audio_volume_gain(e);
        s_host_volume = (int)(sqrt((double)gain) * 100.0 + 0.5);
        s_host_gain = gain;
        printf("[cellAudio] volume %d%% (gain %.3f)\n", s_host_volume, gain);
    }
    if (gain < 0) {
        ps3_toggle_watch(PS3T_AUDIO_VOLUME, audio_volume_changed);
        s_host_volume_dirty = 0;
        char buf[PS3_TOGGLE_STR];
        const char* e = ps3_toggle_str(PS3T_AUDIO_VOLUME, buf, sizeof buf);
        gain = audio_volume_gain(e);
        if (gain != 1.0f) printf("[cellAudio] PS3_AUDIO_VOLUME=%s: gain %.3f\n", e, gain);
        if (s_host_volume < 0) s_host_volume = (int)(sqrt((double)gain) * 100.0 + 0.5);
        s_host_gain = gain;
    }
    return gain;
}
int cellAudio_host_volume(void) { cellAudio_host_gain(); return s_host_volume; }
void cellAudio_host_set_volume(int pct)
{
    char v[16];
    pct = pct < 0 ? 0 : pct > 100 ? 100 : pct;
    snprintf(v, sizeof v, "%d", pct);
    s_host_volume = pct;
    s_host_gain = audio_volume_gain(v);
}

/* seconds since the first call (the test switch and the once-a-second look at the output) */
static double audio_seconds(void)
{
    static u64 t0;
#ifdef _WIN32
    const u64 now = (u64)GetTickCount64();
#else
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    const u64 now = (u64)ts.tv_sec * 1000u + (u64)ts.tv_nsec / 1000000u;
#endif
    if (!t0) t0 = now ? now : 1;
    return (double)(now - t0) / 1000.0;
}

static void audio_say_layout(int device)
{
    fprintf(stderr, "[cellAudio] surround: the game mixes 5.1, the output takes %s (the device says %d channels; PS3_AUDIO_CHANNELS=%s)%c",
            s_out_ch == 8 ? "7.1" : s_out_ch == 6 ? "5.1" : "stereo (folded)", device,
            as_choice() == 8 ? "8" : as_choice() == 6 ? "6" : as_choice() == 2 ? "2" : "auto", 10);
}

static int  audio_backend_init(void);
static void audio_backend_shutdown(void);

#if AUDIO_BACKEND_SDL

/* SDL3: one audio stream bound to the output device (SDL_OpenAudioDeviceStream); the mixer puts its
 * blocks into the stream, which plays them (SDL2's SDL_QueueAudio queue, the same way). */
static SDL_AudioStream* s_sdl_stream = NULL;

/* Case-insensitive strstr (ASCII), for audio_match_device. */
static const char* audio_find_nocase(const char* hay, const char* needle)
{
    for (; *hay; hay++) {
        size_t k = 0;
        while (needle[k] && hay[k] &&
               tolower((unsigned char)hay[k]) == tolower((unsigned char)needle[k])) k++;
        if (!needle[k]) return hay;
    }
    return NULL;
}

/* PS3_AUDIO_DEVICE=<name>: which output device the host plays to. The name
 * is matched exactly first, then ignoring case, then as a part of a device's
 * name ("AirPods" finds "Erik's AirPods Pro"); unset or no match = the
 * system default output (which SDL follows when it changes). SDL backend
 * only; WASAPI keeps the default endpoint. Returns the index of the device
 * in names[], or -1. */
static int audio_match_device(const char* want, const char* const* names, int n)
{
    if (!want || !*want) return -1;
    for (int i = 0; i < n; i++) if (names[i] && !strcmp(names[i], want)) return i;
    for (int i = 0; i < n; i++)
        if (names[i] && strlen(names[i]) == strlen(want) && audio_find_nocase(names[i], want) == names[i])
            return i;
    for (int i = 0; i < n; i++) if (names[i] && audio_find_nocase(names[i], want)) return i;
    return -1;
}

/* The SDL output device PS3_AUDIO_DEVICE names (its name copied to name_out), or
 * SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK for the default. */
static SDL_AudioDeviceID audio_sdl_pick_device(char* name_out, size_t name_cap)
{
    const char* want = getenv("PS3_AUDIO_DEVICE");
    if (!want || !*want) return SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    int n = 0;
    SDL_AudioDeviceID* ids = SDL_GetAudioPlaybackDevices(&n);
    const char* names[32];
    if (!ids || n < 0) n = 0;
    if (n > 32) n = 32;
    for (int i = 0; i < n; i++) names[i] = SDL_GetAudioDeviceName(ids[i]);
    const int k = audio_match_device(want, names, n);
    SDL_AudioDeviceID id = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    if (k < 0) {
        printf("[cellAudio] PS3_AUDIO_DEVICE=%s: no such output, using the default. Outputs:\n", want);
        for (int i = 0; i < n; i++) printf("[cellAudio]   %s\n", names[i] ? names[i] : "?");
    } else {
        snprintf(name_out, name_cap, "%s", names[k]);
        id = ids[k];
    }
    SDL_free(ids);
    return id;
}

static char s_sdl_name[256];   /* the device the stream plays on, to see that another one took over */

/* the channels an output says it has (0 = it does not say) */
static int audio_sdl_channels(SDL_AudioDeviceID dev)
{
    SDL_AudioSpec have;
    memset(&have, 0, sizeof have);
    if (!SDL_GetAudioDeviceFormat(dev, &have, NULL)) return 0;
    return have.channels;
}

static int audio_backend_init_sdl(void)
{
    /* One device period = one mixer block (SDL2's want.samples); SDL_AUDIO_DEVICE_SAMPLE_FRAMES in the
     * environment wins (SDL_SetHint does not override it). */
    { char frames[16];
      snprintf(frames, sizeof frames, "%d", (int)CELL_AUDIO_BLOCK_SAMPLES);
      SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, frames); }
    if (SDL_WasInit(SDL_INIT_AUDIO) == 0) {
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            printf("[cellAudio] SDL audio init failed: %s\n", SDL_GetError());
            return -1;
        }
    }
    printf("[cellAudio] audio driver: %s\n", SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "?");

    SDL_AudioSpec spec;
    memset(&spec, 0, sizeof(spec));
    spec.freq     = CELL_AUDIO_SAMPLE_RATE;
    spec.format   = SDL_AUDIO_F32;
    spec.channels = 2;

    char picked[256] = { 0 };
    SDL_AudioDeviceID dev = audio_sdl_pick_device(picked, sizeof picked);
    int have_ch = 0;
    if (s_game_ch > 2) {   /* (GitHub #206) the game mixes 5.1: as many of its channels as this output has */
        have_ch = as_test_device(audio_seconds(), NULL);
        if (!have_ch) have_ch = audio_sdl_channels(dev);
        spec.channels = as_out_for(as_choice(), have_ch);
    }
    s_sdl_stream = SDL_OpenAudioDeviceStream(dev, &spec, NULL, NULL);
    if (!s_sdl_stream && spec.channels > 2) {
        printf("[cellAudio] the output does not open with %d channels (%s), trying stereo\n", spec.channels, SDL_GetError());
        spec.channels = 2;
        s_sdl_stream = SDL_OpenAudioDeviceStream(dev, &spec, NULL, NULL);
    }
    if (!s_sdl_stream && dev != SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK) {
        printf("[cellAudio] cannot open \"%s\" (%s), using the default output\n", picked, SDL_GetError());
        picked[0] = 0;
        s_sdl_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, NULL, NULL);
    }
    if (!s_sdl_stream) {
        printf("[cellAudio] SDL_OpenAudioDeviceStream failed: %s\n", SDL_GetError());
        return -1;
    }
    printf("[cellAudio] output: %s\n", picked[0] ? picked : "system default");
    s_out_ch = spec.channels;
    { const char* nm = SDL_GetAudioDeviceName(SDL_GetAudioStreamDevice(s_sdl_stream));
      snprintf(s_sdl_name, sizeof s_sdl_name, "%s", nm ? nm : ""); }
    if (s_game_ch > 2) audio_say_layout(have_ch);

    SDL_ResumeAudioStreamDevice(s_sdl_stream); /* Start playback (a device stream opens paused) */
    return 0;
}

static int audio_backend_init(void)
{
#ifdef __linux__
    const int locked = audio_sdl_lock();   /* (GitHub #122) not while the pad thread / the pump are in SDL */
    const int r = audio_backend_init_sdl();
    if (locked) cellPad_host_sdl_unlock();
    return r;
#else
    return audio_backend_init_sdl();
#endif
}

static void audio_backend_shutdown(void)
{
    if (s_sdl_stream) {
        SDL_DestroyAudioStream(s_sdl_stream);   /* closes the device it opened */
        s_sdl_stream = NULL;
    }
}

static void audio_backend_submit(const float* samples, u32 num_samples)
{
    if (s_sdl_stream) {
        SDL_PutAudioStreamData(s_sdl_stream, samples,
                               (int)(num_samples * (u32)s_out_ch * sizeof(float)));
    }
}

/* (GitHub #206) the game mixes 5.1 and another output took over (headphones plugged in; SDL moves the stream there by
 * itself, still with our 6 or 8 channels): open it again with the channels the new one has. Asked once a second, on the
 * mixing thread; a stereo session never asks. */
static void audio_backend_follow(void)
{
    if (s_game_ch <= 2) return;
    static double next;
    const double t = audio_seconds();
    int changed = 0;
    as_test_device(t, &changed);
    if (!changed) {
        if (t < next) return;
        next = t + 1.0;
        if (s_sdl_stream) {
            const char* nm = SDL_GetAudioDeviceName(SDL_GetAudioStreamDevice(s_sdl_stream));
            if (!nm || !*nm || !strcmp(nm, s_sdl_name)) return;
        }
        printf("[cellAudio] the audio output changed: opening it again\n");
    }
    audio_backend_shutdown();
    if (audio_backend_init() != 0) next = t + 5.0;   /* no output just now: later */
}

/* The stream queues without bound: keep about four blocks ahead of the device. */
static int audio_backend_room(void)
{
    audio_backend_follow();
    if (!s_sdl_stream) return -1;
    const int q = SDL_GetAudioStreamQueued(s_sdl_stream);
    return (q < 0 ? 0 : q) / (int)((u32)s_out_ch * sizeof(float)) <
           CELL_AUDIO_BLOCK_SAMPLES * 4 ? CELL_AUDIO_BLOCK_SAMPLES : 0;
}

static void audio_backend_wait(void) { SDL_Delay(1); }

static u32 audio_backend_queued_samples(void)
{
    audio_backend_follow();
    if (s_sdl_stream) {
        const int q = SDL_GetAudioStreamQueued(s_sdl_stream);
        return q > 0 ? (u32)q / ((u32)s_out_ch * (u32)sizeof(float)) : 0;
    }
    return 0;
}

/* (GitHub #206) the channels of the output the game will play on, before it is opened (audio_probe_thread) */
static int audio_probe_device(void)
{
#ifdef __linux__
    const int locked = audio_sdl_lock();
#endif
    int ch = 0;
    if (SDL_WasInit(SDL_INIT_AUDIO) || SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        char picked[256] = { 0 };
        ch = audio_sdl_channels(audio_sdl_pick_device(picked, sizeof picked));
    }
#ifdef __linux__
    if (locked) cellPad_host_sdl_unlock();
#endif
    return ch;
}

#endif /* AUDIO_BACKEND_SDL */

#if AUDIO_BACKEND_WASAPI

static IAudioClient*        s_wasapi_client = NULL;
static IAudioRenderClient*  s_wasapi_render = NULL;
static HANDLE               s_wasapi_event  = NULL;
static UINT32               s_wasapi_buf_frames = 0;

/* (native/frame, 2026-12-10; CENSUS AU2) how full the mixer keeps the device buffer. It used to fill all 60 ms, so
 * the sound left ~60 ms after the game wrote it. Now: PS3_AUDIO_FILL_MS unset = from the device, 3 of its periods
 * (GetDevicePeriod, usually 10 ms), at least 30 ms; N = N ms; 0 = to the top as before. Each "output gap" (the
 * device ran dry) raises it by 10 ms up to the buffer: a PC that needs more gets it after one gap. */
static UINT32 s_wasapi_fill = 0;   /* frames; 0 = the whole buffer */
static void wasapi_fill_target(void)
{
    s_wasapi_fill = 0;
    const char* e = getenv("PS3_AUDIO_FILL_MS");
    double ms = 0.0, period_ms = 0.0;
    if (e && *e) ms = atof(e);
    else {
        REFERENCE_TIME def = 0, mn = 0;
        if (s_wasapi_client && SUCCEEDED(s_wasapi_client->lpVtbl->GetDevicePeriod(s_wasapi_client, &def, &mn)) && def > 0)
            period_ms = (double)def / 10000.0;
        ms = 3.0 * (period_ms > 0.0 ? period_ms : 10.0);
        if (ms < 30.0) ms = 30.0;
    }
    if (ms > 0.0) {
        const double f = ms * CELL_AUDIO_SAMPLE_RATE / 1000.0;
        s_wasapi_fill = f >= (double)s_wasapi_buf_frames ? 0u : (UINT32)f;
    }
    static int logged;
    if (logged++ < 3)
        fprintf(stderr, "[cellAudio] output fill: %s (%.1f ms; device period %.1f ms, buffer %u frames) (PS3_AUDIO_FILL_MS)\n",
                s_wasapi_fill ? "kept low" : "to the top", s_wasapi_fill ? s_wasapi_fill * 1000.0 / CELL_AUDIO_SAMPLE_RATE :
                s_wasapi_buf_frames * 1000.0 / CELL_AUDIO_SAMPLE_RATE, period_ms, (unsigned)s_wasapi_buf_frames);
}

#ifndef AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM
#define AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM 0x80000000
#endif
#ifndef AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY
#define AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY 0x08000000
#endif

/* Reopen attempts after the third one log nothing (a PC with no output device
 * would otherwise print a few lines every 30 s for the whole session). */
static int s_wasapi_quiet = 0;
#define WLOG(...) do { if (!s_wasapi_quiet) printf(__VA_ARGS__); } while (0)

static void audio_backend_shutdown(void);

/* ---- Follow the Windows default output -----------------------------------
 * A shared-mode stream is opened on one endpoint, and choosing another
 * default output in Windows does not invalidate it: the game kept playing to
 * the old device until it was restarted. An IMMNotificationClient registered
 * on the device enumerator hears the change (OnDefaultDeviceChanged, render
 * flow, console role -- the role audio_backend_init opens) and only raises a
 * flag plus the new device's id; the mixing thread sees the flag in
 * audio_backend_room and reopens on the new default (wasapi_reopen) when it
 * is not the device already open. The callback runs on a Windows thread and
 * must not block or call back into the enumerator, so it does nothing else.
 * PS3_AUDIO_FOLLOW_DEFAULT=0 = keep the device opened at start, as before. */
static IMMDeviceEnumerator* s_wasapi_notify_enum = NULL;  /* holds the registration */
static volatile LONG        s_wasapi_default_changed = 0;
static CRITICAL_SECTION     s_wasapi_id_lock;
static int                  s_wasapi_id_lock_init = 0;
static WCHAR                s_wasapi_dev_id[512];      /* endpoint now open ("" = none) */
static WCHAR                s_wasapi_pending_id[512];  /* newest default reported */

static void wasapi_copy_id(WCHAR* dst, LPCWSTR src)
{
    if (!src) { dst[0] = 0; return; }
    size_t i = 0;
    for (; src[i] && i < 511; i++) dst[i] = src[i];
    dst[i] = 0;
}

static HRESULT STDMETHODCALLTYPE wnc_QueryInterface(IMMNotificationClient* self, REFIID riid, void** out)
{
    if (!out) return E_POINTER;
    if (!memcmp(riid, &ps3r_IID_IUnknown, sizeof(GUID)) ||
        !memcmp(riid, &ps3r_IID_IMMNotificationClient, sizeof(GUID))) {
        *out = self;
        return S_OK;
    }
    *out = NULL;
    return E_NOINTERFACE;
}
/* One static object for the whole run: the count is not needed. */
static ULONG STDMETHODCALLTYPE wnc_AddRef(IMMNotificationClient* self)  { (void)self; return 1; }
static ULONG STDMETHODCALLTYPE wnc_Release(IMMNotificationClient* self) { (void)self; return 1; }
static HRESULT STDMETHODCALLTYPE wnc_OnDeviceStateChanged(IMMNotificationClient* self, LPCWSTR id, DWORD st)
{ (void)self; (void)id; (void)st; return S_OK; }
static HRESULT STDMETHODCALLTYPE wnc_OnDeviceAdded(IMMNotificationClient* self, LPCWSTR id)
{ (void)self; (void)id; return S_OK; }
static HRESULT STDMETHODCALLTYPE wnc_OnDeviceRemoved(IMMNotificationClient* self, LPCWSTR id)
{ (void)self; (void)id; return S_OK; }
static HRESULT STDMETHODCALLTYPE wnc_OnDefaultDeviceChanged(IMMNotificationClient* self, EDataFlow flow,
                                                            ERole role, LPCWSTR id)
{
    (void)self;
    if (flow != eRender || role != eConsole) return S_OK;
    EnterCriticalSection(&s_wasapi_id_lock);
    wasapi_copy_id(s_wasapi_pending_id, id);
    LeaveCriticalSection(&s_wasapi_id_lock);
    InterlockedExchange(&s_wasapi_default_changed, 1);
    return S_OK;
}
static HRESULT STDMETHODCALLTYPE wnc_OnPropertyValueChanged(IMMNotificationClient* self, LPCWSTR id,
                                                            const PROPERTYKEY key)
{ (void)self; (void)id; (void)key; return S_OK; }

static IMMNotificationClientVtbl s_wnc_vtbl = {
    wnc_QueryInterface, wnc_AddRef, wnc_Release,
    wnc_OnDeviceStateChanged, wnc_OnDeviceAdded, wnc_OnDeviceRemoved,
    wnc_OnDefaultDeviceChanged, wnc_OnPropertyValueChanged
};
static IMMNotificationClient s_wnc = { &s_wnc_vtbl };

/* Register once, on the enumerator the first open made (kept until Quit). */
static void wasapi_notify_start(IMMDeviceEnumerator* enumerator)
{
    if (s_wasapi_notify_enum) return;
    { const char* e = getenv("PS3_AUDIO_FOLLOW_DEFAULT"); if (e && e[0] == '0') return; }
    if (!s_wasapi_id_lock_init) { InitializeCriticalSection(&s_wasapi_id_lock); s_wasapi_id_lock_init = 1; }
    const HRESULT hr = enumerator->lpVtbl->RegisterEndpointNotificationCallback(enumerator, &s_wnc);
    if (FAILED(hr)) {
        fprintf(stderr, "[cellAudio] default-output notifications unavailable (0x%08lX)\n", (unsigned long)hr);
        return;
    }
    enumerator->lpVtbl->AddRef(enumerator);
    s_wasapi_notify_enum = enumerator;
}

static void wasapi_notify_stop(void)
{
    if (!s_wasapi_notify_enum) return;
    s_wasapi_notify_enum->lpVtbl->UnregisterEndpointNotificationCallback(s_wasapi_notify_enum, &s_wnc);
    s_wasapi_notify_enum->lpVtbl->Release(s_wasapi_notify_enum);
    s_wasapi_notify_enum = NULL;
    InterlockedExchange(&s_wasapi_default_changed, 0);
}

/* The channels Windows' own mix for a device has ("Configure speakers" in its sound settings), and which speakers they
 * are. 0 = it does not say. */
static int wasapi_mix_channels(IMMDevice* device, DWORD* mask)
{
    IAudioClient* c = NULL; WAVEFORMATEX* mix = NULL; int ch = 0;
    if (FAILED(device->lpVtbl->Activate(device, &IID_IAudioClient, CLSCTX_ALL, NULL, (void**)&c)) || !c) return 0;
    if (SUCCEEDED(c->lpVtbl->GetMixFormat(c, &mix)) && mix) {
        ch = mix->nChannels;
        if (mask && mix->wFormatTag == WAVE_FORMAT_EXTENSIBLE && mix->cbSize >= sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX))
            *mask = ((const WAVEFORMATEXTENSIBLE*)mix)->dwChannelMask;
        CoTaskMemFree(mix);
    }
    c->lpVtbl->Release(c);
    return ch;
}

/* (GitHub #206) the channels of the output the game will play on, before it is opened (audio_probe_thread) */
static int audio_probe_device(void)
{
    const HRESULT co = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    IMMDeviceEnumerator* en = NULL; IMMDevice* device = NULL; int ch = 0;
    if (SUCCEEDED(CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL, &IID_IMMDeviceEnumerator, (void**)&en)) && en) {
        if (SUCCEEDED(en->lpVtbl->GetDefaultAudioEndpoint(en, eRender, eConsole, &device)) && device) {
            ch = wasapi_mix_channels(device, NULL);
            device->lpVtbl->Release(device);
        }
        en->lpVtbl->Release(en);
    }
    if (SUCCEEDED(co)) CoUninitialize();
    return ch;
}

/* Open the default output in shared mode for 48 kHz stereo float.
 * Shared mode only takes the device's own mix format unless Windows converts
 * it: without AUTOCONVERTPCM a 44.1 kHz, 5.1 or 7.1 device (HDMI outputs often
 * are) fails Initialize with AUDCLNT_E_UNSUPPORTED_FORMAT and the game was
 * silent for the whole session (GitHub issue #1). With it (plus Windows'
 * default-quality resampler) any device plays. PS3_AUDIO_AUTOCONVERT=0 = only
 * the old flags. The flags are tried from best to plainest, each on a freshly
 * activated client (a client whose Initialize failed is not reused). */
static int audio_backend_init(void)
{
    HRESULT hr;

    hr = CoInitializeEx(NULL, COINIT_MULTITHREADED);
    if (FAILED(hr) && hr != S_FALSE && hr != RPC_E_CHANGED_MODE) {
        WLOG("[cellAudio] CoInitializeEx failed: 0x%08lX\n", hr);
        return -1;
    }

    IMMDeviceEnumerator* enumerator = NULL;
    hr = CoCreateInstance(&CLSID_MMDeviceEnumerator, NULL, CLSCTX_ALL,
                          &IID_IMMDeviceEnumerator, (void**)&enumerator);
    if (FAILED(hr)) {
        WLOG("[cellAudio] Failed to create device enumerator: 0x%08lX\n", hr);
        return -1;
    }

    wasapi_notify_start(enumerator);

    IMMDevice* device = NULL;
    hr = enumerator->lpVtbl->GetDefaultAudioEndpoint(enumerator, eRender,
                                                      eConsole, &device);
    enumerator->lpVtbl->Release(enumerator);
    if (FAILED(hr)) {
        WLOG("[cellAudio] No default audio output (0x%08lX): no sound until one appears\n", hr);
        return -1;
    }
    if (s_wasapi_id_lock_init) {
        LPWSTR id = NULL;
        if (FAILED(device->lpVtbl->GetId(device, &id))) id = NULL;
        EnterCriticalSection(&s_wasapi_id_lock);
        wasapi_copy_id(s_wasapi_dev_id, id);
        LeaveCriticalSection(&s_wasapi_id_lock);
        if (id) CoTaskMemFree(id);
    }

    /* (GitHub #206) stereo, or when the game mixes 5.1 as many channels as this output has (audio_surround.h) */
    int want_ch = 2, have_ch = 0;
    DWORD have_mask = 0;
    if (s_game_ch > 2) {
        have_ch = as_test_device(audio_seconds(), NULL);
        if (!have_ch) have_ch = wasapi_mix_channels(device, &have_mask);
        want_ch = as_out_for(as_choice(), have_ch);
    }
open_format:;
    WAVEFORMATEX wfx;
    wfx.wFormatTag      = WAVE_FORMAT_IEEE_FLOAT;
    wfx.nChannels       = 2;
    wfx.nSamplesPerSec  = CELL_AUDIO_SAMPLE_RATE;
    wfx.wBitsPerSample  = 32;
    wfx.nBlockAlign     = wfx.nChannels * (wfx.wBitsPerSample / 8);
    wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;
    wfx.cbSize          = 0;
    WAVEFORMATEXTENSIBLE wfw;   /* 6 or 8 channels: the speakers have to be named (the device's own names when it has as many) */
    const WAVEFORMATEX* fmt = &wfx;
    if (want_ch > 2) {
        memset(&wfw, 0, sizeof wfw);
        wfw.Format = wfx;
        wfw.Format.wFormatTag      = WAVE_FORMAT_EXTENSIBLE;
        wfw.Format.nChannels       = (WORD)want_ch;
        wfw.Format.nBlockAlign     = (WORD)(want_ch * 4);
        wfw.Format.nAvgBytesPerSec = CELL_AUDIO_SAMPLE_RATE * (DWORD)want_ch * 4u;
        wfw.Format.cbSize          = (WORD)(sizeof wfw - sizeof wfw.Format);
        wfw.Samples.wValidBitsPerSample = 32;
        /* 5.1 with the surround pair behind (0x3F) or at the sides (0x60F), 7.1 (0x63F): our order fits all three. The old
         * "7.1 wide" (0xFF, two more in front) and anything else: ours, and Windows brings it to the device's */
        wfw.dwChannelMask = have_ch == want_ch && (have_mask == 0x3Fu || have_mask == 0x60Fu || have_mask == 0x63Fu) ? have_mask :
                            want_ch == 8 ? 0x63Fu : 0x3Fu;
        memcpy(&wfw.SubFormat, "\3\0\0\0\0\0\x10\0\x80\0\0\xAA\0\x38\x9B\x71", 16);   /* IEEE float */
        fmt = &wfw.Format;
    }

    /* Event-driven, 60 ms by default (PS3_AUDIO_BUF_MS). The old 20 ms ran
     * dry whenever the mixing thread lost the CPU for a moment -- with every
     * core busy running SPU/PPU code that was often, and each time is an
     * audible stutter (Bink cutscenes most of all). Upstream #514, measured on
     * inFAMOUS 2 on Windows: 0 device underruns. */
    /* (native/frame, 2026-12-10) the buffer stays 60 ms as the safety room, but the mixer no longer fills it to the
     * top: see wasapi_fill_target. */
    REFERENCE_TIME buf_duration = 600000; /* 60 ms in 100 ns units */
    { const char* e = getenv("PS3_AUDIO_BUF_MS"); const int ms = e ? atoi(e) : 0;
      if (ms >= 10 && ms <= 500) buf_duration = (REFERENCE_TIME)ms * 10000; }

    const char* ac = getenv("PS3_AUDIO_AUTOCONVERT");
    const DWORD conv = (ac && ac[0] == '0') ? 0 :
        (DWORD)(AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY);
    const DWORD tries[4] = { AUDCLNT_STREAMFLAGS_EVENTCALLBACK | conv, conv,
                             AUDCLNT_STREAMFLAGS_EVENTCALLBACK, 0 };
    const int n_tries = conv ? 4 : 2;   /* without conv, tries[0..1] are the old pair */
    DWORD flags = 0;
    hr = E_FAIL;
    for (int t = 0; t < n_tries; t++) {
        if (s_wasapi_client) { s_wasapi_client->lpVtbl->Release(s_wasapi_client); s_wasapi_client = NULL; }
        hr = device->lpVtbl->Activate(device, &IID_IAudioClient, CLSCTX_ALL,
                                       NULL, (void**)&s_wasapi_client);
        if (FAILED(hr)) {
            s_wasapi_client = NULL;
            WLOG("[cellAudio] Failed to activate audio client: 0x%08lX\n", hr);
            break;
        }
        if (t == 0) {
            WAVEFORMATEX* mix = NULL;
            if (SUCCEEDED(s_wasapi_client->lpVtbl->GetMixFormat(s_wasapi_client, &mix)) && mix) {
                WLOG("[cellAudio] output device: %lu Hz, %u channel(s), %u-bit (the game mixes 48000 Hz %s)\n",
                     (unsigned long)mix->nSamplesPerSec, (unsigned)mix->nChannels, (unsigned)mix->wBitsPerSample,
                     s_game_ch > 2 ? "5.1" : "stereo");
                CoTaskMemFree(mix);
            }
        }
        hr = s_wasapi_client->lpVtbl->Initialize(s_wasapi_client, AUDCLNT_SHAREMODE_SHARED,
                                                 tries[t], buf_duration, 0, fmt, NULL);
        if (SUCCEEDED(hr)) { flags = tries[t]; break; }
        WLOG("[cellAudio] WASAPI Initialize (flags 0x%08lX) failed: 0x%08lX\n",
             (unsigned long)tries[t], (unsigned long)hr);
    }
    if ((FAILED(hr) || !s_wasapi_client) && want_ch > 2) {   /* no surround on this one: the fold, never silence */
        fprintf(stderr, "[cellAudio] the output does not open with %d channels (0x%08lX), trying stereo%c", want_ch, (unsigned long)hr, 10);
        want_ch = 2;
        goto open_format;
    }
    s_out_ch = want_ch;
    device->lpVtbl->Release(device);
    if (FAILED(hr) || !s_wasapi_client) {
        WLOG("[cellAudio] no audio output could be opened (0x%08lX)\n", (unsigned long)hr);
        audio_backend_shutdown();
        return -1;
    }

    if (flags & AUDCLNT_STREAMFLAGS_EVENTCALLBACK) {
        s_wasapi_event = CreateEventW(NULL, FALSE, FALSE, NULL);
        if (s_wasapi_event)
            s_wasapi_client->lpVtbl->SetEventHandle(s_wasapi_client, s_wasapi_event);
    }

    s_wasapi_client->lpVtbl->GetBufferSize(s_wasapi_client, &s_wasapi_buf_frames);
    wasapi_fill_target();

    hr = s_wasapi_client->lpVtbl->GetService(
        s_wasapi_client, &IID_IAudioRenderClient, (void**)&s_wasapi_render);
    if (FAILED(hr)) {
        WLOG("[cellAudio] Failed to get render client: 0x%08lX\n", hr);
        s_wasapi_render = NULL;
        audio_backend_shutdown();
        return -1;
    }

    hr = s_wasapi_client->lpVtbl->Start(s_wasapi_client);
    if (FAILED(hr)) {
        WLOG("[cellAudio] WASAPI Start failed: 0x%08lX\n", hr);
        audio_backend_shutdown();
        return -1;
    }
    if (s_game_ch > 2) audio_say_layout(have_ch);
    WLOG("[cellAudio] output: default device, %s, %s, %u-frame buffer\n",
         (flags & AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM) ? "converted by Windows" : "48000 Hz stereo as is",
         s_wasapi_event ? "event-driven" : "polled", (unsigned)s_wasapi_buf_frames);
    return 0;
}

/* The device went away (AUDCLNT_E_DEVICE_INVALIDATED: headphones or an HDMI
 * screen unplugged, sleep) or never opened:
 * open the default output again, after 1, 2, 4 ... at most 30 s. Before, the
 * game stayed silent until it was restarted. Mixing thread only (the one
 * caller of audio_backend_room); init/shutdown otherwise run before it starts
 * and after it stops. */
static ULONGLONG s_wasapi_retry_at = 0;
static unsigned  s_wasapi_reopens = 0;
static void wasapi_reopen(void)
{
    const ULONGLONG now = GetTickCount64();
    if (now < s_wasapi_retry_at) return;
    s_wasapi_reopens++;
    ULONGLONG wait = 1000ULL << (s_wasapi_reopens < 6 ? s_wasapi_reopens - 1 : 5);
    if (wait > 30000) wait = 30000;
    s_wasapi_retry_at = now + wait;
    s_wasapi_quiet = s_wasapi_reopens > 3;
    audio_backend_shutdown();
    if (audio_backend_init() == 0) {
        fprintf(stderr, "[cellAudio] audio output reopened (try %u)\n", s_wasapi_reopens);
        s_wasapi_reopens = 0;
        s_wasapi_retry_at = 0;
    }
    s_wasapi_quiet = 0;
}

static void audio_backend_shutdown(void)
{
    if (s_wasapi_client) {
        s_wasapi_client->lpVtbl->Stop(s_wasapi_client);
    }
    if (s_wasapi_render) {
        s_wasapi_render->lpVtbl->Release(s_wasapi_render);
        s_wasapi_render = NULL;
    }
    if (s_wasapi_client) {
        s_wasapi_client->lpVtbl->Release(s_wasapi_client);
        s_wasapi_client = NULL;
    }
    if (s_wasapi_event) {
        CloseHandle(s_wasapi_event);
        s_wasapi_event = NULL;
    }
}

static void audio_backend_submit(const float* samples, u32 num_samples)
{
    if (!s_wasapi_render) return;

    UINT32 padding = 0;
    s_wasapi_client->lpVtbl->GetCurrentPadding(s_wasapi_client, &padding);

    UINT32 available = s_wasapi_buf_frames - padding;
    if (num_samples > available) {
        g_audio_dropped += num_samples - available;
        num_samples = available;
    }
    if (num_samples == 0) return;

    BYTE* buf = NULL;
    HRESULT hr = s_wasapi_render->lpVtbl->GetBuffer(s_wasapi_render, num_samples, &buf);
    if (SUCCEEDED(hr) && buf) {
        memcpy(buf, samples, num_samples * (UINT32)s_out_ch * sizeof(float));
        s_wasapi_render->lpVtbl->ReleaseBuffer(s_wasapi_render, num_samples, 0);
    }
}

/* Windows has a new default output (wasapi_notify_start): move to it now,
 * not after the reopen back-off, unless it is the device already open (the
 * same id is reported again, e.g. when only its multimedia role moved). */
static void wasapi_follow_default(void)
{
    if (!InterlockedExchange(&s_wasapi_default_changed, 0)) return;
    EnterCriticalSection(&s_wasapi_id_lock);
    const int same = s_wasapi_client && s_wasapi_pending_id[0] &&
                     wcscmp(s_wasapi_pending_id, s_wasapi_dev_id) == 0;
    LeaveCriticalSection(&s_wasapi_id_lock);
    if (same) return;
    fprintf(stderr, "[cellAudio] Windows default output changed: switching to it\n");
    s_wasapi_reopens = 0;
    s_wasapi_retry_at = 0;
    wasapi_reopen();
}

/* Frames the device can take right now; -1 with no device open. */
static int audio_backend_room(void)
{
    if (s_wasapi_default_changed) wasapi_follow_default();
    if (s_game_ch > 2) {   /* PS3_AUDIO_TEST_DEVICE: "another output" */
        int changed = 0;
        as_test_device(audio_seconds(), &changed);
        if (changed) { s_wasapi_reopens = 0; s_wasapi_retry_at = 0; wasapi_reopen(); }
    }
    if (!s_wasapi_client) { wasapi_reopen(); if (!s_wasapi_client) return -1; }
    UINT32 padding = 0;
    const HRESULT hr = s_wasapi_client->lpVtbl->GetCurrentPadding(s_wasapi_client, &padding);
    if (FAILED(hr)) {
        /* Device gone (AUDCLNT_E_DEVICE_INVALIDATED on a default-device
         * change, sleep, ...): pace on the clock rather than spin, and open
         * the (new) default output again (wasapi_reopen). */
        static int _n = 0; if (PS3_LOG_FIRST(_n, 4))
            fprintf(stderr, "[cellAudio] GetCurrentPadding failed 0x%08lX -- clock pacing, reopening%c", (unsigned long)hr, 10);
        wasapi_reopen();
        return -1;
    }
    return (int)(s_wasapi_buf_frames - padding);
}

/* Block until the device has consumed some of its buffer. */
static void audio_backend_wait(void)
{
    if (s_wasapi_event) WaitForSingleObject(s_wasapi_event, 10);
    else Sleep(1);
}


#endif /* AUDIO_BACKEND_WASAPI */

/* ---------------------------------------------------------------------------
 * Mixing
 * -----------------------------------------------------------------------*/

/* (GitHub #206) audio_submit_mix for an output with 6 or 8 speakers. AUDIO_WAV stays what it was, the stereo mix. */
static FILE* audio_wav_file(void)
{
    static FILE* f = (FILE*)-1;
    if (f == (FILE*)-1) { const char* e = getenv("AUDIO_WAV"); f = e ? fopen(e, "wb") : NULL; }
    return f;
}
static void audio_submit_wide(void)
{
    const u32 n = CELL_AUDIO_BLOCK_SAMPLES * (u32)s_out_ch;
    FILE* wf = audio_wav_file();
    if (wf) { fwrite(s_mix_buffer, sizeof(float), CELL_AUDIO_BLOCK_SAMPLES * 2, wf); fflush(wf); }
    { static int mute = -1; if (mute < 0) mute = getenv("PS3_AUDIO_MUTE") ? 1 : 0;
      if (mute) memset(s_out, 0, sizeof(s_out)); }
    { const float gain = cellAudio_host_gain();
      if (gain != 1.0f) for (u32 i = 0; i < n; i++) s_out[i] *= gain; }
    as_dump(s_out, CELL_AUDIO_BLOCK_SAMPLES, s_out_ch);
    audio_backend_submit(s_out, CELL_AUDIO_BLOCK_SAMPLES);
}

/* Mix one block from all active ports into s_mix_buffer (stereo float) */
/* Hand one mixed block to the host device. Shared by the Windows and POSIX
 * mixer loops so the debug taps behave the same on both:
 *   AUDIO_WAV=<file>  append the final mix as raw f32le stereo 48 kHz
 *                     (ffmpeg -f f32le -ar 48000 -ac 2 -i <file>)
 *   PS3_AUDIO_MUTE=1  silence the HOST output only; the title still sees a
 *                     working device and every mix/pacing path runs as normal
 *                     (unlike PS3_NO_AUDIO, which changes what the guest does).
 *                     AUDIO_WAV still records the real mix.
 *   PS3_AUDIO_VOLUME  0..100, the host's master volume (audio_volume_gain);
 *                     AUDIO_WAV records the mix before it too. Live from
 *                     PS3_TOGGLE_FILE. Every sound the title makes, its
 *                     movies' soundtracks included, leaves through this one
 *                     mix, so it covers them all. */
static void audio_submit_mix(void)
{
    if (s_out_ch > 2) { audio_submit_wide(); return; }
    { FILE* _wf = audio_wav_file();
      if (_wf) { fwrite(s_mix_buffer, sizeof(float), CELL_AUDIO_BLOCK_SAMPLES * 2, _wf); fflush(_wf); } }
    { static int mute = -1; if (mute < 0) mute = getenv("PS3_AUDIO_MUTE") ? 1 : 0;
      if (mute) memset(s_mix_buffer, 0, sizeof(s_mix_buffer)); }
    { float gain = cellAudio_host_gain();
      if (gain != 1.0f)
          for (u32 i = 0; i < CELL_AUDIO_BLOCK_SAMPLES * 2; i++) s_mix_buffer[i] *= gain; }
    as_dump(s_mix_buffer, CELL_AUDIO_BLOCK_SAMPLES, 2);
    audio_backend_submit(s_mix_buffer, CELL_AUDIO_BLOCK_SAMPLES);
}

static void audio_mix_one_block(void)
{
    const int wide = s_out_ch > 2;   /* (GitHub #206) s_out as well; s_mix_buffer is then its stereo fold (films, the debug taps) */
    memset(s_mix_buffer, 0, sizeof(s_mix_buffer));
    if (wide) memset(s_wide, 0, sizeof(s_wide));

    mutex_lock(&s_audio_mutex);

    for (int p = 0; p < CELL_AUDIO_PORT_MAX; p++) {
        AudioPortSlot* port = &s_ports[p];
        /* Diagnostic: a port that HOLDS PCM but was never started is inaudible
         * by design -- flag it once so "no PortStart" vs "no data" is decidable
         * from the log (LBP's Bink movie audio port sat exactly there). */
        if (port->in_use && !port->running && port->buffer) {
            static u8 warned[CELL_AUDIO_PORT_MAX];
            if (!warned[p]) {
                u32 probe = (u32)(port->param.nBlock * CELL_AUDIO_BLOCK_SAMPLES *
                                  port->param.nChannel);
                int nz = 0;
                for (u32 s = 0; s < probe; s += 64) if (port->buffer[s] != 0.0f) { nz = 1; break; }
                if (nz) {
                    warned[p] = 1;
                    fprintf(stderr, "[cellAudio] port %d HAS DATA but never started"
                            " -- game withheld PortStart\n", p);
                }
            }
        }
        if (!port->in_use || !port->running || !port->buffer)
            continue;

        u32 nch    = (u32)port->param.nChannel;
        u32 nblock = (u32)port->param.nBlock;
        float level = port->param.level;
        if (level <= 0.0f) level = 1.0f;
        if (level > 1.0f) level = 1.0f;

        /* Read one block at the current read_index */
        u32 block_idx = (u32)(port->read_index % nblock);
        u32 block_offset = block_idx * CELL_AUDIO_BLOCK_SAMPLES * nch;
        float* src = port->buffer + block_offset;

        /* AUDIO_PEAK diag: which blocks of this port's WHOLE ring hold data,
         * vs which block the read cursor is on -- distinguishes "writer never
         * writes" from "writer and reader cycle out of phase". */
        { static int s_pk = -1; if (s_pk < 0) s_pk = getenv("AUDIO_PEAK") ? 1 : 0;
          if (s_pk) { static _Thread_local unsigned _c;
            if ((++_c % 400) == 0) {
                char map[36]; u32 b;
                for (b = 0; b < nblock && b < 32; b++) {
                    const float* bp = port->buffer + b * CELL_AUDIO_BLOCK_SAMPLES * nch;
                    int nz = 0;
                    for (u32 s2 = 0; s2 < CELL_AUDIO_BLOCK_SAMPLES * nch; s2 += 16)
                        if (bp[s2] != 0.0f) { nz = 1; break; }
                    map[b] = nz ? '#' : '.';
                }
                map[b] = 0;
                fprintf(stderr, "[audio-ring] port %d ridx=%llu blk=%u ring=[%s]\n",
                        p, (unsigned long long)port->read_index, block_idx, map);
            } } }

        for (u32 s = 0; s < CELL_AUDIO_BLOCK_SAMPLES; s++) {
            float left, right;
            if (nch >= 2) {
                left  = ld_be_f32(&src[s * nch + 0]) * level;
                right = ld_be_f32(&src[s * nch + 1]) * level;
            } else {
                /* Mono: duplicate to both channels */
                left = right = ld_be_f32(&src[s]) * level;
            }

            /* An 8-channel port on two speakers (headphones plugged in while the game mixes 5.1): the game's own
             * table for two speakers (its movies, 0x747C10 + 0x100); a side pair counts like the rear one */
            if (nch == 8) {
                const float both = ld_be_f32(&src[s * 8 + 2]) * level * 0.70710678f + ld_be_f32(&src[s * 8 + 3]) * level * 0.31622777f;
                const float bl   = (ld_be_f32(&src[s * 8 + 4]) + ld_be_f32(&src[s * 8 + 6])) * level;
                const float br   = (ld_be_f32(&src[s * 8 + 5]) + ld_be_f32(&src[s * 8 + 7])) * level;
                left  += both + bl * 0.8660254f + br * 0.5f;
                right += both + br * 0.8660254f + bl * 0.5f;
            }

            s_mix_buffer[s * 2 + 0] += left;
            s_mix_buffer[s * 2 + 1] += right;
        }

        if (wide && as_add_port(s_wide, src, nch, CELL_AUDIO_BLOCK_SAMPLES, level) && !s_real71) {
            s_real71 = 1;
            fprintf(stderr, "[cellAudio] surround: port %d sends 7.1%c", p, 10);
        }

        /* Firmware clears a ring-buffer block after consuming it. Besides
         * preventing stale PCM from replaying when a producer stalls, the
         * cleared block is an observable consumption signal for producers. */
        memset(src, 0, CELL_AUDIO_BLOCK_SAMPLES * nch * sizeof(float));

        /* Keep the monotonic counter for tags/timestamps, but publish the
         * ring slot to the guest. SurMixer multiplies this value by the block
         * size directly; an unbounded counter walks beyond the audio buffer. */
        port->read_index++;
        if (port->read_idx_addr)
            vm_write64((u32)port->read_idx_addr, port->read_index % nblock);
    }

    mutex_unlock(&s_audio_mutex);

    static float s_own[CELL_AUDIO_BLOCK_SAMPLES * 2];
    float* const own = wide ? s_own : s_mix_buffer;    /* our own sounds are stereo: the front pair of a surround output */
    if (wide) memset(s_own, 0, sizeof(s_own));
    pc_guns_sound_mix(own, CELL_AUDIO_BLOCK_SAMPLES);   /* (guns) PS3_PC_GUNS: Cole's guns, pc_guns_sound.c */
    pc_fp_air_mix(own, CELL_AUDIO_BLOCK_SAMPLES);       /* (first person) the air at his ears, pc_fp_air.c */
    if (wide) {
        for (u32 s = 0; s < CELL_AUDIO_BLOCK_SAMPLES; s++)
            for (u32 c = 0; c < 2; c++) { s_mix_buffer[s * 2 + c] += own[s * 2 + c]; s_wide[s * 8 + c] += own[s * 2 + c]; }
        as_layout(s_out, s_wide, CELL_AUDIO_BLOCK_SAMPLES, s_out_ch, s_real71);
    }

    /* Clip to [-1.0, 1.0] */
    for (u32 i = 0; i < CELL_AUDIO_BLOCK_SAMPLES * 2; i++) s_mix_buffer[i] = audio_clip(s_mix_buffer[i]);

    {   /* PS3_PC_FILM_SOUND=<file> (a film, rsx_vulkan_backend.c vk_film_record): every block with the pictures' clock, u64 ms, then the samples */
        static FILE* film; static int asked; extern unsigned long long ps3_ms_now(void);
        if (!asked) { const char* e = getenv("PS3_PC_FILM_SOUND"); asked = 1; if (e && *e) { film = fopen(e, "wb"); if (film) setvbuf(film, NULL, _IOFBF, 1u << 20); } }
        if (film) { const unsigned long long ms = ps3_ms_now(); fwrite(&ms, 8, 1, film); fwrite(s_mix_buffer, sizeof(float) * 2u, CELL_AUDIO_BLOCK_SAMPLES, film); }
    }
}

/* ---------------------------------------------------------------------------
 * Mixing thread
 * -----------------------------------------------------------------------*/

static void audio_notify_event_queues(void)
{
    /* Push the audio-period event (data1 = CELL_AUDIO_EVENT_MIX = 0) to each
     * registered notify queue, so the game's audio loop (blocked on
     * sys_event_queue_receive) wakes once per block and writes the next one.
     * Resolve the queue by its ipc_key (set via cellAudioSetNotifyEventQueue). */
    for (int i = 0; i < CELL_AUDIO_MAX_NOTIFY_EVENT_QUEUES; i++) {
        if (!s_notify_queues[i].in_use) continue;
        uint32_t qid = sys_event_find_queue_by_key(s_notify_queues[i].key);
        if (qid)
            sys_event_queue_push_by_id(qid, s_notify_queues[i].key,
                                       0 /*CELL_AUDIO_EVENT_MIX*/, 0, 0);
    }
}

#ifdef _WIN32
static unsigned __stdcall audio_mix_thread_func(void* arg)
{
    (void)arg;
    printf("[cellAudio] Mixing thread started\n");

    /* The device deadline is every few ms and the guest threads keep every
     * core busy: run this one ahead of them (MMCSS "Pro Audio" when the
     * service is there, the highest normal priority anyway). avrt.dll is
     * loaded by hand so the runtime does not need avrt.lib to link.
     * Upstream #514. */
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    { HMODULE avrt = LoadLibraryW(L"avrt.dll");
      typedef HANDLE (WINAPI *set_mm_fn)(LPCWSTR, LPDWORD);
      set_mm_fn set_mm = avrt ? (set_mm_fn)(void*)GetProcAddress(avrt, "AvSetMmThreadCharacteristicsW") : NULL;
      DWORD task = 0;
      if (set_mm && !set_mm(L"Pro Audio", &task))
          fprintf(stderr, "[cellAudio] MMCSS Pro Audio unavailable (%lu)\n", (unsigned long)GetLastError()); }

    /* Pace to the device clock. The PS3 consumes one block every 5.33 ms;
     * the old Sleep(2)/Sleep(5) loop keyed on a queue depth the 1056-frame
     * WASAPI buffer can never reach, so it mixed ~225 blocks/s and the device
     * dropped the surplus: 20% of the audio thrown away, and a guest mixer
     * (GH3's FMOD) that could not keep ahead of the read index played gaps.
     * With no device, pace on the performance counter instead. */
    LARGE_INTEGER qf, q0; QueryPerformanceFrequency(&qf); QueryPerformanceCounter(&q0);
    unsigned long long blocks = 0;
    while (s_mix_thread_running) {
        const int room = audio_backend_room();
        if (room >= 0 && room < CELL_AUDIO_BLOCK_SAMPLES) { audio_backend_wait(); continue; }
#if AUDIO_BACKEND_WASAPI
        /* (native/frame) kept to the fill target, not the top (wasapi_fill_target) */
        if (room >= 0 && s_wasapi_fill && s_wasapi_buf_frames >= (UINT32)room &&
            s_wasapi_buf_frames - (UINT32)room >= s_wasapi_fill) { audio_backend_wait(); continue; }
        /* (night 2026-12-01) the device found nothing to play: an audible gap the
         * recorded mix (AUDIO_WAV) cannot show. One line a second at most, with
         * the count since the last one (the test suite's ear reads it). */
        if (room >= 0 && s_wasapi_buf_frames && (UINT32)room >= s_wasapi_buf_frames && blocks > 400) {
            static ULONGLONG last_ms; static unsigned n_gap;
            n_gap++;
            const ULONGLONG now_ms = GetTickCount64();
            if (now_ms - last_ms >= 1000) {
                fprintf(stderr, "[cellAudio] output gap: the device ran dry (%u time(s) since the last line)%c", n_gap, 10);
                n_gap = 0; last_ms = now_ms;
                if (s_wasapi_fill) {   /* (native/frame) more room from now on */
                    s_wasapi_fill += CELL_AUDIO_SAMPLE_RATE / 100;
                    if (s_wasapi_fill >= s_wasapi_buf_frames) s_wasapi_fill = 0;
                    fprintf(stderr, "[cellAudio] output fill raised to %s%c", s_wasapi_fill ? "+10 ms" : "the whole buffer", 10);
                }
            }
        }
#endif
        if (room < 0) {
            LARGE_INTEGER now; QueryPerformanceCounter(&now);
            const long long due = q0.QuadPart +
                (long long)(blocks * CELL_AUDIO_BLOCK_SAMPLES * qf.QuadPart / CELL_AUDIO_SAMPLE_RATE);
            if (now.QuadPart < due) { Sleep(1); continue; }
            /* More than 50 ms behind (device just went away, a debugger
             * stop): drop the backlog instead of mixing it in a burst. */
            if (now.QuadPart - due > qf.QuadPart / 20)
                q0.QuadPart = now.QuadPart -
                    (long long)(blocks * CELL_AUDIO_BLOCK_SAMPLES * qf.QuadPart / CELL_AUDIO_SAMPLE_RATE);
        }
        blocks++;
        /* Mix and submit one block */
        audio_mix_one_block();
        /* AUDIO_PEAK=1: report the mixed block's peak amplitude periodically so
         * "is any port producing sound" is answerable (LBP Bink movie audio). */
        { static int _ap = -1; if (_ap < 0) _ap = getenv("AUDIO_PEAK") ? 1 : 0;
          if (_ap) { static unsigned _n = 0; float pk = 0.0f;
            for (u32 i = 0; i < CELL_AUDIO_BLOCK_SAMPLES * 2; i++) {
                float a = s_mix_buffer[i]; if (a < 0) a = -a; if (a > pk) pk = a; }
            if ((++_n % 200) == 0 || (pk > 0.001f && _n < 40))
                fprintf(stderr, "[audio-peak] block#%u peak=%.4f\n", _n, pk); } }
        audio_submit_mix();
        /* AUDIO_RATE=1: blocks mixed vs real time, and frames dropped. */
        { static int on = -1; if (on < 0) on = getenv("AUDIO_RATE") ? 1 : 0;
          if (on) { static ULONGLONG t0; static unsigned n, z; static unsigned long long d0;
            ULONGLONG now = GetTickCount64(); if (!t0) t0 = now; n++;
            { int nz = 0; for (u32 i = 0; i < CELL_AUDIO_BLOCK_SAMPLES * 2; i++) if (s_mix_buffer[i] != 0.0f) { nz = 1; break; }
              if (!nz) z++; }
            if (now - t0 >= 5000) {
                fprintf(stderr, "[audio-rate] %.1f blocks/s (real time 187.5), silent %.1f%%, dropped %.0f frames/s, device buf %u%c",
                        n * 1000.0 / (now - t0), n ? 100.0 * z / n : 0.0, (g_audio_dropped - d0) * 1000.0 / (now - t0),
                #if AUDIO_BACKEND_WASAPI
                        (unsigned)s_wasapi_buf_frames, 10);
#else
                        0u, 10);
#endif
                n = z = 0; d0 = g_audio_dropped; t0 = now; } } }

        /* Notify event queues */
        audio_notify_event_queues();
    }

    printf("[cellAudio] Mixing thread stopped\n");
    return 0;
}
#else
static void* audio_mix_thread_func(void* arg)
{
    (void)arg;
    printf("[cellAudio] Mixing thread started\n");

    /* Pace by what the device has actually consumed. The old loop mixed a
     * block and then slept a fixed 2-5 ms -- with a block being 256 samples
     * (5.33 ms at 48 kHz) that ran the guest's audio clock up to ~2.6x faster
     * than real time whenever the queue was short, so the title's producers
     * fell behind and the output was chopped garbage. Keep ~4 blocks
     * (~21 ms) queued: mix only when the device has drained below that. */
    /* Also never run ahead of the wall clock by more than those ~4 blocks:
     * with no host device (or one that swallows samples) the queue reads 0
     * forever and the device bound alone would spin. */
    struct timespec t0; clock_gettime(CLOCK_MONOTONIC, &t0);
    unsigned long long mixed = 0;
    while (s_mix_thread_running) {
        struct timespec now; clock_gettime(CLOCK_MONOTONIC, &now);
        unsigned long long el_us = (unsigned long long)(now.tv_sec - t0.tv_sec) * 1000000ull
                                 + (unsigned long long)((now.tv_nsec - t0.tv_nsec) / 1000);
        unsigned long long ahead_us = mixed * CELL_AUDIO_BLOCK_SAMPLES * 1000000ull / 48000ull;
        if (audio_backend_queued_samples() >= CELL_AUDIO_BLOCK_SAMPLES * 4 ||
            ahead_us > el_us + 4ull * CELL_AUDIO_BLOCK_SAMPLES * 1000000ull / 48000ull) {
            usleep(1000);
            continue;
        }
        mixed++;
        audio_mix_one_block();
        audio_submit_mix();
        audio_notify_event_queues();
    }

    printf("[cellAudio] Mixing thread stopped\n");
    return NULL;
}
#endif

static int audio_start_mix_thread(void)
{
    s_mix_thread_running = 1;

#ifdef _WIN32
    s_mix_thread = (HANDLE)_beginthreadex(NULL, 0, audio_mix_thread_func,
                                           NULL, 0, NULL);
    if (!s_mix_thread) {
        s_mix_thread_running = 0;
        return -1;
    }
#else
    if (pthread_create(&s_mix_thread, NULL, audio_mix_thread_func, NULL) != 0) {
        s_mix_thread_running = 0;
        return -1;
    }
    s_mix_thread_live = 1;
#endif
    return 0;
}

static void audio_stop_mix_thread(void)
{
    s_mix_thread_running = 0;
#ifdef _WIN32
    if (s_mix_thread) {
        WaitForSingleObject(s_mix_thread, 2000);
        CloseHandle(s_mix_thread);
        s_mix_thread = NULL;
    }
#else
    /* Same guard. Init leaves s_audio_initialized set even when the mixing
     * thread failed to start ("continuing silently" -- a title without audio
     * still runs), so Quit reaches here with s_mix_thread never assigned.
     * pthread_t has no null value to test, and joining an unset one, or
     * joining the same one twice, is undefined rather than an error the way
     * WaitForSingleObject on a null HANDLE is. */
    if (s_mix_thread_live) {
        pthread_join(s_mix_thread, NULL);
        s_mix_thread_live = 0;
    }
#endif
}

/* ---------------------------------------------------------------------------
 * (GitHub #206) How many channels does the output carry? The game's question, before it opens anything
 * -----------------------------------------------------------------------*/

static volatile int s_probe;       /* 0 not asked yet, 1 looking, 2 found */
static volatile int s_probe_ch;    /* the output's channels */
#ifdef _WIN32
static unsigned __stdcall audio_probe_thread(void* arg)
#else
static void* audio_probe_thread(void* arg)
#endif
{
    (void)arg;
    s_probe_ch = audio_probe_device();
    __atomic_store_n(&s_probe, 2, __ATOMIC_RELEASE);
    return 0;
}

/* 2 or 6; 0 = not known yet, ask again (cellAudioOutGetState then answers "preparing", for which the game has its own
 * wait of 5 ms, 0x5C5B00: nothing of ours blocks its thread). The first answer counts for the whole session, because the
 * game asks only once. An output that does not answer within 2 s counts as stereo. */
int cellAudio_game_channels(void)
{
    static int answer; static double asked_at;
    if (answer) return answer;
    int ch = as_choice() ? as_choice() : as_test_device(audio_seconds(), NULL);
    if (!ch) {
        int st = __atomic_load_n(&s_probe, __ATOMIC_ACQUIRE);
        if (st == 0) {
            asked_at = audio_seconds();
            __atomic_store_n(&s_probe, 1, __ATOMIC_RELEASE);
#ifdef _WIN32
            HANDLE t = (HANDLE)_beginthreadex(NULL, 0, audio_probe_thread, NULL, 0, NULL);
            if (t) { CloseHandle(t); return 0; }
#else
            pthread_t t;
            if (pthread_create(&t, NULL, audio_probe_thread, NULL) == 0) { pthread_detach(t); return 0; }
#endif
            ch = 2;   /* no thread: stereo */
        } else if (st == 1) {
            if (audio_seconds() - asked_at < 2.0) return 0;
            fprintf(stderr, "[cellAudio] the audio output does not say how many channels it has: stereo%c", 10);
            ch = 2;
        } else ch = s_probe_ch;
    }
    answer = as_out_for(as_choice(), ch) > 2 ? 6 : 2;
    s_game_ch = answer;
    fprintf(stderr, "[cellAudio] the output has %d channel(s) (PS3_AUDIO_CHANNELS=%s): the game mixes %s%c", ch,
            as_choice() ? getenv("PS3_AUDIO_CHANNELS") : "auto", answer > 2 ? "5.1 surround" : "stereo", 10);
    return answer;
}

/* ---------------------------------------------------------------------------
 * API implementations
 * -----------------------------------------------------------------------*/

s32 cellAudioInit(void)
{
    /* PS3_NO_AUDIO=1: report that the audio library is unavailable. Middleware
     * that drives its mixer through SPU jobs will otherwise block the whole boot
     * waiting on work we cannot yet complete; failing here lets a title take its
     * silent path and keep going. Diagnostic first, workaround second. */
    if (getenv("PS3_NO_AUDIO")) {
        printf("[cellAudio] PS3_NO_AUDIO -- reporting audio unavailable\n");
        return (s32)CELL_AUDIO_ERROR_NOT_INIT;
    }
    printf("[cellAudio] Init()\n");

    if (s_audio_initialized)
        return CELL_AUDIO_ERROR_ALREADY_INIT;

    memset(s_ports, 0, sizeof(s_ports));
    memset(s_notify_queues, 0, sizeof(s_notify_queues));
    mutex_init(&s_audio_mutex);

    if (audio_backend_init() < 0) {
        printf("[cellAudio] WARNING: Audio backend init failed, continuing silently\n");
        /* Don't fail -- games should still run without audio */
    }


#ifdef _WIN32
    { LARGE_INTEGER f, c;
      QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c);
      s_audio_start_us = (u64)(c.QuadPart / f.QuadPart) * 1000000ULL +
          (u64)(c.QuadPart % f.QuadPart) * 1000000ULL / (u64)f.QuadPart; }
#else
    { struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
      s_audio_start_us = (u64)ts.tv_sec * 1000000ULL + (u64)ts.tv_nsec / 1000ULL; }
#endif
    if (audio_start_mix_thread() < 0) {
        printf("[cellAudio] WARNING: Could not start mixing thread\n");
    }

    s_audio_initialized = 1;
    return CELL_OK;
}

s32 cellAudioQuit(void)
{
    printf("[cellAudio] Quit()\n");

    if (!s_audio_initialized)
        return CELL_AUDIO_ERROR_NOT_INIT;

    audio_stop_mix_thread();
    audio_backend_shutdown();
#if AUDIO_BACKEND_WASAPI
    wasapi_notify_stop();
#endif

    /* Port buffers live in the guest vm_base arena (bump-allocated, not host
     * malloc) -- just drop the references; never free() them. */
    for (int i = 0; i < CELL_AUDIO_PORT_MAX; i++) {
        s_ports[i].buffer = NULL;
        s_ports[i].in_use = 0;
        s_ports[i].running = 0;
    }

    mutex_destroy(&s_audio_mutex);
    s_audio_initialized = 0;
    return CELL_OK;
}

s32 cellAudioPortOpen(const CellAudioPortParam* param, u32* portNum)
{
    if (!s_audio_initialized)
        return CELL_AUDIO_ERROR_NOT_INIT;

    /* param / portNum are GUEST addresses; translate, and read the BE u64 param
     * fields via vm_read64 (a raw param->nChannel faults / is host-endian). */
    uint32_t param_ea   = (uint32_t)(uintptr_t)param;
    uint32_t portNum_ea = (uint32_t)(uintptr_t)portNum;
    if (!param_ea || !portNum_ea)
        return CELL_AUDIO_ERROR_PARAM;

    u64 nch  = vm_read64(param_ea + 0);   /* nChannel */
    u64 nblk = vm_read64(param_ea + 8);   /* nBlock   */
    printf("[cellAudio] PortOpen(nChannel=%llu, nBlock=%llu)\n",
           (unsigned long long)nch, (unsigned long long)nblk);

    if (nch != CELL_AUDIO_PORT_2CH && nch != CELL_AUDIO_PORT_8CH)
        return CELL_AUDIO_ERROR_PARAM;
    if (nblk != CELL_AUDIO_BLOCK_8 && nblk != CELL_AUDIO_BLOCK_16 && nblk != CELL_AUDIO_BLOCK_32)
        return CELL_AUDIO_ERROR_PARAM;

    mutex_lock(&s_audio_mutex);

    /* Find a free port slot */
    s32 found = -1;
    for (u32 i = 0; i < CELL_AUDIO_PORT_MAX; i++) {
        if (!s_ports[i].in_use) {
            found = (s32)i;
            break;
        }
    }

    if (found < 0) {
        mutex_unlock(&s_audio_mutex);
        return CELL_AUDIO_ERROR_PORT_FULL;
    }

    AudioPortSlot* port = &s_ports[found];
    port->in_use  = 1;
    port->running = 0;
    /* Store the decoded (host-endian) param values, not the raw BE guest bytes. */
    memset(&port->param, 0, sizeof(port->param));
    port->param.nChannel = nch;
    port->param.nBlock   = nblk;
    port->read_index  = 0;
    port->write_index = 0;

    /* Allocate the audio buffer in GUEST memory so portAddr/readIndexAddr are
     * real guest addresses (the game's mixer -- FMOD here -- writes PCM there
     * and validates them as 1 MB-aligned guest pointers; a host pointer trips
     * its "invalid parameter" check). Bump from a free main-memory window; the
     * host-side `buffer` is just the vm_base view of the same bytes. */
    u32 buf_samples = (u32)(nblk * CELL_AUDIO_BLOCK_SAMPLES * nch);
    port->buf_size = buf_samples * (u32)sizeof(float);

    /* Keep audio outside sys_memory (0x40000000..0x50000000), the HLE heap
     * (0x50000000..0x58000000), and sys_vm (0x60000000..0x70000000).
     * Reserve two 1-MB pages per port so reopening reuses its own storage. */
    u32 guest_buf = 0x58000000u + (u32)found * 0x200000u;
    u32 guest_ridx = guest_buf + 0x100000u;
    if (vm_commit(guest_buf, 0x200000u) != CELL_OK) {
        port->in_use = 0;
        mutex_unlock(&s_audio_mutex);
        return CELL_AUDIO_ERROR_AUDIOSYSTEM;
    }

    port->buffer = (float*)(vm_base + guest_buf);     /* host view of guest buffer */
    memset(port->buffer, 0, port->buf_size);
    vm_write64(guest_ridx, 0);                        /* read index counter (u64, see below) */

    port->port_addr     = guest_buf;
    port->read_idx_addr = guest_ridx;

    vm_write32(portNum_ea, (u32)found);   /* guest out-param */

    mutex_unlock(&s_audio_mutex);
    return CELL_OK;
}

s32 cellAudioPortClose(u32 portNum)
{
    printf("[cellAudio] PortClose(port=%u)\n", portNum);

    if (!s_audio_initialized)
        return CELL_AUDIO_ERROR_NOT_INIT;

    if (portNum >= CELL_AUDIO_PORT_MAX)
        return CELL_AUDIO_ERROR_PORT_NOT_OPEN;

    mutex_lock(&s_audio_mutex);

    if (!s_ports[portNum].in_use) {
        mutex_unlock(&s_audio_mutex);
        return CELL_AUDIO_ERROR_PORT_NOT_OPEN;
    }

    /* buffer points INTO the guest vm_base arena (reserved per port in PortOpen),
     * not a host malloc -- do NOT free() it (that corrupts the host heap).
     * The guest window is reclaimed wholesale when vm_base is released. */
    s_ports[portNum].buffer = NULL;

    s_ports[portNum].in_use  = 0;
    s_ports[portNum].running = 0;

    mutex_unlock(&s_audio_mutex);
    return CELL_OK;
}

s32 cellAudioPortStart(u32 portNum)
{
    printf("[cellAudio] PortStart(port=%u)\n", portNum);

    if (!s_audio_initialized)
        return CELL_AUDIO_ERROR_NOT_INIT;

    if (portNum >= CELL_AUDIO_PORT_MAX || !s_ports[portNum].in_use)
        return CELL_AUDIO_ERROR_PORT_NOT_OPEN;

    if (s_ports[portNum].running)
        return CELL_AUDIO_ERROR_PORT_ALREADY_RUN;

    mutex_lock(&s_audio_mutex);
    s_ports[portNum].running = 1;
    mutex_unlock(&s_audio_mutex);

    return CELL_OK;
}

s32 cellAudioPortStop(u32 portNum)
{
    printf("[cellAudio] PortStop(port=%u)\n", portNum);

    if (!s_audio_initialized)
        return CELL_AUDIO_ERROR_NOT_INIT;

    if (portNum >= CELL_AUDIO_PORT_MAX || !s_ports[portNum].in_use)
        return CELL_AUDIO_ERROR_PORT_NOT_OPEN;

    if (!s_ports[portNum].running)
        return CELL_AUDIO_ERROR_PORT_NOT_RUN;

    mutex_lock(&s_audio_mutex);
    s_ports[portNum].running = 0;
    mutex_unlock(&s_audio_mutex);

    return CELL_OK;
}

s32 cellAudioGetPortBlockTag(u32 portNum, u64 blockNo, u64* tag)
{
    uint32_t tag_ea = (uint32_t)(uintptr_t)tag;
    if (!s_audio_initialized)
        return CELL_AUDIO_ERROR_NOT_INIT;
    if (portNum >= CELL_AUDIO_PORT_MAX)
        return CELL_AUDIO_ERROR_PARAM;
    if (!s_ports[portNum].in_use)
        return CELL_AUDIO_ERROR_PORT_NOT_OPEN;
    if (!tag_ea)
        return CELL_AUDIO_ERROR_PARAM;

    mutex_lock(&s_audio_mutex);
    AudioPortSlot* port = &s_ports[portNum];
    u64 nblk = port->param.nBlock ? port->param.nBlock : 1;
    if (blockNo >= nblk) {
        mutex_unlock(&s_audio_mutex);
        return CELL_AUDIO_ERROR_PARAM;
    }
    u64 t = port->read_index + blockNo - (port->read_index % nblk);
    if (blockNo < port->read_index % nblk) t += nblk;
    mutex_unlock(&s_audio_mutex);

    vm_write64(tag_ea, t);
    return CELL_OK;
}

s32 cellAudioGetPortTimestamp(u32 portNum, u64 tag, u64* stamp)
{
    uint32_t stamp_ea = (uint32_t)(uintptr_t)stamp;
    if (!s_audio_initialized)
        return CELL_AUDIO_ERROR_NOT_INIT;
    if (portNum >= CELL_AUDIO_PORT_MAX)
        return CELL_AUDIO_ERROR_PARAM;
    if (!s_ports[portNum].in_use)
        return CELL_AUDIO_ERROR_PORT_NOT_OPEN;
    if (!stamp_ea)
        return CELL_AUDIO_ERROR_PARAM;

    mutex_lock(&s_audio_mutex);
    u64 global_counter = s_ports[portNum].read_index;
    mutex_unlock(&s_audio_mutex);
    if (tag > global_counter)
        return CELL_AUDIO_ERROR_TAG_NOT_FOUND;

    u64 t = s_audio_start_us + tag * 256000000ULL / 48000ULL;
    vm_write64(stamp_ea, t);
    return CELL_OK;
}

/* cellAudioCreateNotifyEventQueue(sys_event_queue_t* id, u64* key)
 *
 * Creates the queue the game will block on for audio-period events, and
 * registers it for notification in one step -- the game never calls
 * SetNotifyEventQueue for this one.
 *
 * This was missing entirely. YDKJ imports it, got the unimplemented-NID path,
 * and then blocked on an id nothing had created: sys_event_queue_receive
 * answered CELL_ESRCH every time and the title logged 1.7 MILLION
 * "ERROR - LIBAUDIO DROPOUT" lines in a 60 s run.
 *
 * Both params are GUEST addresses and both are big-endian out-values; the id
 * is 32-bit and the key 64-bit, so they cannot be written with a plain store. */
s32 cellAudioCreateNotifyEventQueue(u32* id, u64* key)
{
    uint32_t id_ea  = (uint32_t)(uintptr_t)id;
    uint32_t key_ea = (uint32_t)(uintptr_t)key;

    printf("[cellAudio] CreateNotifyEventQueue(id_ea=0x%08X key_ea=0x%08X)\n",
           id_ea, key_ea);

    if (!s_audio_initialized)
        return CELL_AUDIO_ERROR_NOT_INIT;
    if (!id_ea || !key_ea)
        return CELL_AUDIO_ERROR_PARAM;

    /* A distinct key per queue: the notify path resolves queues BY KEY, and the
     * game creates its other queues with key 0, so reusing 0 here would make
     * find_queue_by_key ambiguous and post audio events to whichever matched. */
    static uint64_t s_next_key = 0x8000000000000001ull;
    uint64_t k = s_next_key++;

    uint32_t qid = sys_event_queue_create_direct(k, 8);
    if (!qid)
        return CELL_AUDIO_ERROR_EVENT_QUEUE;

    mutex_lock(&s_audio_mutex);
    int slot = -1;
    for (int i = 0; i < CELL_AUDIO_MAX_NOTIFY_EVENT_QUEUES; i++) {
        if (!s_notify_queues[i].in_use) { slot = i; break; }
    }
    if (slot < 0) { mutex_unlock(&s_audio_mutex); return CELL_AUDIO_ERROR_PARAM; }
    s_notify_queues[slot].in_use = 1;
    s_notify_queues[slot].key    = k;
    mutex_unlock(&s_audio_mutex);

    vm_write32(id_ea, qid);
    vm_write64(key_ea, k);
    printf("[cellAudio] CreateNotifyEventQueue -> id=%u key=0x%llX\n",
           qid, (unsigned long long)k);
    return CELL_OK;
}

s32 cellAudioSetNotifyEventQueue(u64 key)
{
    printf("[cellAudio] SetNotifyEventQueue(key=0x%llX)\n",
           (unsigned long long)key);

    if (!s_audio_initialized)
        return CELL_AUDIO_ERROR_NOT_INIT;

    mutex_lock(&s_audio_mutex);

    for (int i = 0; i < CELL_AUDIO_MAX_NOTIFY_EVENT_QUEUES; i++) {
        if (!s_notify_queues[i].in_use) {
            s_notify_queues[i].in_use = 1;
            s_notify_queues[i].key = key;
            mutex_unlock(&s_audio_mutex);
            return CELL_OK;
        }
    }

    mutex_unlock(&s_audio_mutex);
    return CELL_AUDIO_ERROR_PARAM; /* no free slots */
}

s32 cellAudioRemoveNotifyEventQueue(u64 key)
{
    printf("[cellAudio] RemoveNotifyEventQueue(key=0x%llX)\n",
           (unsigned long long)key);

    if (!s_audio_initialized)
        return CELL_AUDIO_ERROR_NOT_INIT;

    mutex_lock(&s_audio_mutex);

    for (int i = 0; i < CELL_AUDIO_MAX_NOTIFY_EVENT_QUEUES; i++) {
        if (s_notify_queues[i].in_use && s_notify_queues[i].key == key) {
            s_notify_queues[i].in_use = 0;
            mutex_unlock(&s_audio_mutex);
            return CELL_OK;
        }
    }

    mutex_unlock(&s_audio_mutex);
    return CELL_AUDIO_ERROR_PARAM;
}

s32 cellAudioGetPortConfig(u32 portNum, CellAudioPortConfig* config)
{
    if (!s_audio_initialized)
        return CELL_AUDIO_ERROR_NOT_INIT;

    if (portNum >= CELL_AUDIO_PORT_MAX || !s_ports[portNum].in_use)
        return CELL_AUDIO_ERROR_PORT_NOT_OPEN;

    if (!config)
        return CELL_AUDIO_ERROR_PARAM;

    /* `config` is a GUEST address; write the BE struct field-by-field at its
     * guest offsets (8-byte aligned u64s). */
    uint32_t cfg = (uint32_t)(uintptr_t)config;
    if (!cfg)
        return CELL_AUDIO_ERROR_PARAM;

    mutex_lock(&s_audio_mutex);
    AudioPortSlot* port = &s_ports[portNum];

    /* CellAudioPortConfig (cell/audio.h). sys_addr_t is uintptr_t, which on the
     * 32-bit PPU ABI is FOUR bytes -- not eight. Writing the two sys_addr_t
     * fields as u64 shifted every field past it and left the game reading the
     * high (zero) half of readIndexAddr as its pointer:
     *   sys_addr_t readIndexAddr;  u32 @  0
     *   uint32_t   status;         u32 @  4
     *   uint64_t   nChannel;       u64 @  8
     *   uint64_t   nBlock;         u64 @ 16
     *   uint32_t   portSize;       u32 @ 24
     *   sys_addr_t portAddr;       u32 @ 28      -> 32 bytes */
    vm_write32(cfg +  0, (u32)port->read_idx_addr);                          /* readIndexAddr */
    vm_write32(cfg +  4, port->running ? CELL_AUDIO_STATUS_RUN
                                       : CELL_AUDIO_STATUS_READY);           /* status */
    vm_write64(cfg +  8, port->param.nChannel);                             /* nChannel */
    vm_write64(cfg + 16, port->param.nBlock);                               /* nBlock */
    vm_write32(cfg + 24, port->buf_size);                                   /* portSize */
    vm_write32(cfg + 28, (u32)port->port_addr);                             /* portAddr */

    { static int _n = 0; if (PS3_LOG_FIRST(_n, 24))
        fprintf(stderr, "[cellAudio] GetPortConfig(port=%u) status=%s bufEA=0x%08X ridxEA=0x%08X\n",
                portNum, port->running ? "RUN" : "READY",
                (u32)port->port_addr, (u32)port->read_idx_addr); }

    mutex_unlock(&s_audio_mutex);
    return CELL_OK;
}

s32 cellAudioPortGetStatus(u32 portNum, u32* status)
{
    if (!s_audio_initialized)
        return CELL_AUDIO_ERROR_NOT_INIT;

    if (portNum >= CELL_AUDIO_PORT_MAX || !status)
        return CELL_AUDIO_ERROR_PARAM;

    if (!s_ports[portNum].in_use) {
        vm_write32((u32)(uintptr_t)status, CELL_AUDIO_STATUS_CLOSE);
    } else if (s_ports[portNum].running) {
        vm_write32((u32)(uintptr_t)status, CELL_AUDIO_STATUS_RUN);
    } else {
        vm_write32((u32)(uintptr_t)status, CELL_AUDIO_STATUS_READY);
    }

    return CELL_OK;
}

s32 cellAudioSetPersonalDevice(s32 iPersonalStream, s32 iDevice)
{
    (void)iPersonalStream;
    (void)iDevice;
    printf("[cellAudio] SetPersonalDevice(stream=%d, device=%d) - stub\n",
           iPersonalStream, iDevice);
    return CELL_OK;
}

s32 cellAudioUnsetPersonalDevice(s32 iPersonalStream)
{
    (void)iPersonalStream;
    printf("[cellAudio] UnsetPersonalDevice(stream=%d) - stub\n", iPersonalStream);
    return CELL_OK;
}
