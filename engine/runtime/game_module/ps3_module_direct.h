/* Windows, the game module's lifted PPU/firmware TUs (tools/build_module.py force-includes it): the
 * engine functions the lifted code calls most often go straight through their import slot -- one
 * indirect call, call [__imp_<name>], as a dllimport call would -- instead of the stub in
 * ps3_module_imports.c and its extra jmp. Each name is made the slot itself (an object-like
 * macro): the lifted code's own declaration, extern "C" void ps3_indirect_call(ppu_context*),
 * then declares the slot with the function's type, and every call through it is one indirect
 * call. Only names the lifted code declares extern (so the declaration stays a declaration).
 * (slim split, 2026-11-14)
 * Linux (2026-12-07): the same slots (ps3_module_slots_linux.c fills them with the engine's
 * functions when the module is loaded), so the lifted code compiles to the IR Windows compiles:
 * IR PGO's per-function control-flow hash counts indirect calls, and with a direct call here 4300
 * PPU functions (41% of the PPU counts) did not match the profile trained on Windows
 * (tools/module_profile.py: one profile serves both). Hidden: one load and an indirect call, what
 * the -fno-plt call through the GOT it replaces costs. */
#pragma once
#ifndef _WIN32
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
struct ppu_context;
__attribute__((visibility("hidden"))) extern void (*__imp_ps3_indirect_call)(struct ppu_context*);
__attribute__((visibility("hidden"))) extern void (*__imp_ps3_hle_call)(unsigned int, struct ppu_context*);
__attribute__((visibility("hidden"))) extern void (*__imp_lv2_syscall)(struct ppu_context*);
__attribute__((visibility("hidden"))) extern uint64_t (*__imp_ppu_timebase_now)(void);
#ifdef __cplusplus
}
#endif
#endif
#define ps3_indirect_call (*__imp_ps3_indirect_call)
#define ps3_hle_call      (*__imp_ps3_hle_call)
#define lv2_syscall       (*__imp_lv2_syscall)
#define ppu_timebase_now  (*__imp_ppu_timebase_now)
