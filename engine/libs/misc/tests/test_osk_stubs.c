/* test_osk_dialog's link stubs that cannot share its file (ppu_memory.h's inline
 * vm_write* take those names there): cellSysutil.c's own guest stores and title id. */
#include <stdint.h>
void vm_write8(uint64_t a, uint8_t v) { (void)a; (void)v; }
void vm_write32(uint64_t a, uint32_t v) { (void)a; (void)v; }
const char* cellGame_get_title_id(void) { return "TEST00000"; }
