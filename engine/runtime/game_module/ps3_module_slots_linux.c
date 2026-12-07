/* Linux, the game module: the import slots the lifted PPU code calls through (ps3_module_direct.h,
 * force-included into the lifted PPU/firmware TUs as on Windows), filled with the engine's exported
 * functions by the dynamic loader when the module is loaded (a relocation each: nothing runs).
 * Why slots and not direct calls: the same IR as Windows, so the release's module profile, trained
 * on Windows, matches the Linux build (see ps3_module_direct.h). (2026-12-07) */
#include <stdint.h>

struct ppu_context;
extern void ps3_indirect_call(struct ppu_context*);
extern void ps3_hle_call(unsigned int, struct ppu_context*);
extern void lv2_syscall(struct ppu_context*);
extern uint64_t ppu_timebase_now(void);

__attribute__((visibility("hidden"))) void (*__imp_ps3_indirect_call)(struct ppu_context*) = ps3_indirect_call;
__attribute__((visibility("hidden"))) void (*__imp_ps3_hle_call)(unsigned int, struct ppu_context*) = ps3_hle_call;
__attribute__((visibility("hidden"))) void (*__imp_lv2_syscall)(struct ppu_context*) = lv2_syscall;
__attribute__((visibility("hidden"))) uint64_t (*__imp_ppu_timebase_now)(void) = ppu_timebase_now;
