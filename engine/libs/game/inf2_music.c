/* Music gain for the 1.04 EBOOT, applied by the guest Wwise EventManager.
 *
 * Threads and locks (review 2026-12-08): 0x579D94 has one caller, the EventManager thread's loop
 * (0x57A924), which holds no guest lock when it calls it; the body's own first step is to lock
 * RENDER_MUTEX (0xB8B2E8). So the hook runs on that thread with neither RENDER_MUTEX nor the
 * object-index mutex held, and takes them in the order the body and its callees do (render, then
 * index, as 0x59EBA4 / 0x59E970 inside the render lock): no recursive lock, no new lock order.
 * The guest calls run on the caller's stack below its r1 (callee-owned space at a call); the
 * ppu_context (architectural registers + reservation) is restored before the body runs.
 * [music] lines on stderr: install, the bus found, each level applied. */
#include "../../include/ps3emu/inf2_music.h"
#include "../../include/ps3emu/ppu_hooks.h"
#include "../../include/ps3emu/ps3_settings.h"
#include "../../runtime/ppu/ppu_context.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

extern uint16_t vm_read16(uint64_t ea);
extern uint32_t vm_read32(uint64_t ea);
extern void vm_write32(uint64_t ea, uint32_t value);
extern void ps3_indirect_call_to(ppu_context* ctx, uint32_t addr);

enum {
    MUSIC_BUS_ID = 0x11BB02C3,
    BUS_VTABLE = 0x0099BD30,
    BANK_PARSE = 0x005BC554,
    BUS_DESTROY = 0x005BD2DC,
    EVENT_TICK = 0x00579D94,
    SET_VOLUME = 0x005B8B14,
    RELEASE_BUS = 0x0059E970,
    LOCK_MUTEX = 0x007428F8,
    UNLOCK_MUTEX = 0x00742918,
    WWISE_TOC = 0x009DB730,
    WWISE_INDEX = 0x00B8B240,
    RENDER_MUTEX = 0x00B8B2E8,
};

static int s_available;
static int s_percent = 100;
static uint32_t s_bus;
static unsigned s_generation;

int inf2_music_available(void) { return __atomic_load_n(&s_available, __ATOMIC_ACQUIRE); }
int inf2_music_volume(void) { return __atomic_load_n(&s_percent, __ATOMIC_RELAXED); }

void inf2_music_set_volume(int percent)
{
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    __atomic_store_n(&s_percent, percent, __ATOMIC_RELAXED);
}

static int is_music_bus(uint32_t bus)
{
    return bus && vm_read32(bus) == BUS_VTABLE && vm_read32(bus + 0x0C) == MUSIC_BUS_ID;
}

static void bank_parse(ppu_context* ctx, ppu_hook_body body)
{
    const uint32_t bus = (uint32_t)ctx->gpr[3];
    const int music = is_music_bus(bus);
    ppu_hook_call(ctx, body);
    if (music && (uint32_t)ctx->gpr[3] == 1) {
        __atomic_store_n(&s_bus, bus, __ATOMIC_RELEASE);
        __atomic_add_fetch(&s_generation, 1, __ATOMIC_RELEASE);
        fprintf(stderr, "[music] music bus loaded at 0x%08X\n", bus);
    }
}

static void bus_destroy(ppu_context* ctx, ppu_hook_body body)
{
    uint32_t bus = (uint32_t)ctx->gpr[3];
    if (__atomic_compare_exchange_n(&s_bus, &bus, 0, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED))
        __atomic_add_fetch(&s_generation, 1, __ATOMIC_RELEASE);
    ppu_hook_call(ctx, body);
}

/* Match the native mutex calls and reference count at 0x59E970/0x59EBA4.
 * Each call starts from the same PPU stack and TOC. The caller's live
 * register file stays untouched. */
static void guest_call(ppu_context* ctx, uint64_t stack, uint32_t addr, uint32_t arg)
{
    ctx->gpr[1] = stack;
    ctx->gpr[2] = WWISE_TOC;
    ctx->gpr[3] = arg;
    ps3_indirect_call_to(ctx, addr);
}

static int lock(ppu_context* ctx, uint64_t stack, uint32_t mutex)
{
    ctx->gpr[4] = 0;
    guest_call(ctx, stack, LOCK_MUTEX, mutex);
    return (uint32_t)ctx->gpr[3] == 0;
}

static int apply_volume(ppu_context* ctx, int percent)
{
    const ppu_context saved = *ctx;
    const uint64_t stack = ctx->gpr[1];
    uint32_t bus = 0;
    if (lock(ctx, stack, RENDER_MUTEX)) {
        const uint32_t index = vm_read32(WWISE_INDEX);
        if (index && lock(ctx, stack, index)) {
            uint32_t candidate = __atomic_load_n(&s_bus, __ATOMIC_ACQUIRE);
            if (is_music_bus(candidate)) {
                const uint32_t refs = vm_read32(candidate + 4);
                if (refs && refs < UINT32_MAX) {
                    vm_write32(candidate + 4, refs + 1);
                    bus = candidate;
                }
            } else if (candidate) {
                /* no longer the music bus (freed without the destroy hook seeing it): forget it, so the
                 * tick stops retrying (two guest locks per tick) until a bank loads the bus again */
                __atomic_compare_exchange_n(&s_bus, &candidate, 0, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
                fprintf(stderr, "[music] bus 0x%08X is gone; waiting for the next load\n", candidate);
            }
            guest_call(ctx, stack, UNLOCK_MUTEX, index);
        }
        if (bus) {
            const double base = (int16_t)vm_read16(bus + 0x28) / 10.0;
            ctx->fpr[1] = percent ? base + 20.0 * log10(percent / 100.0) : -96.3;
            fprintf(stderr, "[music] volume %d%% (%.1f dB, authored %.1f dB)\n", percent, ctx->fpr[1], base);
            ctx->gpr[4] = 0;  /* global scope */
            ctx->gpr[5] = 1;  /* absolute level, relative to the authored base internally */
            ctx->gpr[7] = 4;  /* linear curve */
            ctx->gpr[8] = 0;  /* Wwise applies the new level on its next render tick */
            guest_call(ctx, stack, SET_VOLUME, bus);
            guest_call(ctx, stack, RELEASE_BUS, bus);
        }
        guest_call(ctx, stack, UNLOCK_MUTEX, RENDER_MUTEX);
    }
    *ctx = saved;
    return bus != 0;
}

static void event_tick(ppu_context* ctx, ppu_hook_body body)
{
    static int applied = 100;
    static unsigned applied_generation;
    const int requested = inf2_music_volume();
    const unsigned generation = __atomic_load_n(&s_generation, __ATOMIC_ACQUIRE);

    if (requested == 100 && generation != applied_generation) {
        /* A newly loaded bus already has its authored level. */
        applied = 100;
        applied_generation = generation;
    }
    if ((requested != applied || generation != applied_generation) &&
        __atomic_load_n(&s_bus, __ATOMIC_ACQUIRE) && apply_volume(ctx, requested)) {
        applied = requested;
        applied_generation = generation;
    }
    ppu_hook_call(ctx, body);
}

static int apply_setting(const char* value)
{
    char* end;
    const long n = strtol(value, &end, 10);
    if (end == value || *end != '\0')
        return 0;
    inf2_music_set_volume(n < 0 ? 0 : n > 100 ? 100 : (int)n);
    return 1;
}

void inf2_music_install(void)
{
    if (!ppu_hook_exists(BANK_PARSE) || !ppu_hook_exists(BUS_DESTROY) || !ppu_hook_exists(EVENT_TICK)) {
        fprintf(stderr, "[music] off: this build's lift has no hook at 0x%X/0x%X/0x%X (cheats/hooks.txt); no Music volume row\n",
                BANK_PARSE, BUS_DESTROY, EVENT_TICK);
        return;
    }
    const char* value = getenv("PS3_MUSIC_VOLUME");
    if (value) apply_setting(value);
    fprintf(stderr, "[music] Music volume on: %d%% (PS3_MUSIC_VOLUME%s)\n", inf2_music_volume(), value ? "" : " unset");
    ps3_setting_register("PS3_MUSIC_VOLUME", apply_setting);
    ppu_hook_set(BANK_PARSE, bank_parse);
    ppu_hook_set(BUS_DESTROY, bus_destroy);
    ppu_hook_set(EVENT_TICK, event_tick);
    __atomic_store_n(&s_available, 1, __ATOMIC_RELEASE);
}
