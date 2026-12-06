/* The on-screen keyboard's sysutil flow, as inFAMOUS 2's mission creator drives it.
 * gcc -std=gnu17 -I include -I libs/system libs/misc/tests/test_osk_dialog.c libs/system/cellSysutil.c
 *   libs/misc/tests/test_osk_stubs.c -o test_osk_dialog && ./test_osk_dialog */
#include "../cellOskDialog.c"
#include "../../system/cellSysutil.h"
#include "ps3emu/guest_call.h"
#include "ps3emu/ps3_limits.h"
#include <assert.h>
#include <stdlib.h>
uint8_t* vm_base;
uint32_t ppu_vm_size;
int g_resv_store_active;
uint32_t g_ww_lo, g_ww_hi;
void ppu_resv_break_store(uint64_t ea) { (void)ea; }
void ps3_ww_report_inline(uint32_t a, uint64_t v, int w) { (void)a; (void)v; (void)w; }
int spu_coh_is_reserved(uint32_t a) { (void)a; return 0; }
void spu_coh_notify_write(uint32_t a) { (void)a; }
void spu_lockline_lock(void) {}
void spu_lockline_unlock(void) {}
void np_psnr_pump(void) {}
void ps3_np_eula_tick(void) {}
void cellMsgDialog_tick(void) {}
int ps3_savedata_busy(void) { return 0; }
uint64_t spu_lockline_mask_range(uint32_t ea, uint32_t len) { (void)ea; (void)len; return 0; }
void spu_lockline_lock_mask(uint64_t m) { (void)m; }
void spu_lockline_unlock_mask(uint64_t m) { (void)m; }
void spu_coh_notify_write_from_ppu(uint32_t a) { (void)a; }
void ps3_lim_set(ps3_lim* l, long v) { (void)l; (void)v; }
void ps3_lim_full(ps3_lim* l, const char* f, ...) { (void)l; (void)f; }

#define RET 0x1000u    /* CellOskDialogCallbackReturnParam */
#define BUF 0x2000u    /* the title's result buffer */
#define INFO 0x3000u   /* CellOskDialogInputFieldInfo */
static u32 s_cap = 0x200;
static u32 events[64];
static int n_events;
static ps3_oskdlg_done_fn shown_done;
static unsigned shown_id;
static char shown_title[256], shown_init[256];

/* the game's sysutil handler (0x1EFB4C): FINISHED -> unload, INPUT_CANCELED -> abort */
static void guest(u32 opd, u64 status, u64 param, u64 user, u64 c, u64 d, u64 e, u64 f, u64 g)
{
    (void)param; (void)c; (void)d; (void)e; (void)f; (void)g;
    assert(opd == 0x100 && user == 0x1234);
    events[n_events++] = (u32)status;
    if (status == 0x503) {
        vm_write32(RET + 0, 0);
        vm_write32(RET + 4, s_cap);
        vm_write32(RET + 8, BUF);
        for (int i = 0; i < 0x201; i++) vm_write16(BUF + i * 2, 0xAAAA);
        assert(cellOskDialogUnloadAsync((CellOskDialogCallbackReturnParam*)(uintptr_t)RET) == CELL_OK);
    } else if (status == 0x506) {
        assert(cellOskDialogAbort() == CELL_OK);
    }
}

static int prov_open(unsigned id, const char* title, const char* init, unsigned limit, ps3_oskdlg_done_fn done)
{
    assert(limit == 0x200);
    shown_id = id; shown_done = done;
    snprintf(shown_title, sizeof shown_title, "%s", title);
    snprintf(shown_init, sizeof shown_init, "%s", init);
    return 1;
}
static void prov_close(unsigned id) { (void)id; shown_done = NULL; }

static void put16(u32 ea, const char* ascii)
{
    for (; *ascii; ascii++, ea += 2) vm_write16(ea, (u8)*ascii);
    vm_write16(ea, 0);
}

static void load(const char* init)
{
    vm_write32(INFO + 0, 0x3100);
    vm_write32(INFO + 4, init ? 0x3200 : 0);
    vm_write32(INFO + 8, 0x200);
    put16(0x3100, "Mission name");
    if (init) put16(0x3200, init);
    assert(cellOskDialogLoadAsync(0xFFFFFFFF, (const CellOskDialogParam*)(uintptr_t)0x3400,
                                  (const CellOskDialogInputFieldInfo*)(uintptr_t)INFO) == CELL_OK);
}

static void expect(const u16* want, int n)
{
    for (int i = 0; i < n; i++) assert(vm_read16(BUF + i * 2) == want[i]);
    assert(vm_read16(BUF + n * 2) == 0);
}

int main(void)
{
    vm_base = calloc(1, 0x10000); assert(vm_base);
    g_ps3_guest_caller = guest;
    assert(cellSysutilRegisterCallback(0, (CellSysutilCallback)(uintptr_t)0x100, (void*)(uintptr_t)0x1234) == CELL_OK);
    g_ps3_oskdlg.open = prov_open;
    g_ps3_oskdlg.close = prov_close;

    /* 1. typed text: LOADED, then FINISHED once the player is done; the text arrives */
    load(NULL);
    assert(!strcmp(shown_title, "Mission name") && !shown_init[0] && shown_done);
    assert(cellOskDialogLoadAsync(0, NULL, (const CellOskDialogInputFieldInfo*)(uintptr_t)INFO) ==
           (s32)CELL_OSK_ERROR_DIALOG_ALREADY_LOADED);
    cellSysutilCheckCallback();
    assert(n_events == 1 && events[0] == 0x502);
    cellSysutilCheckCallback();
    assert(n_events == 1);                       /* nothing until the player is done */
    shown_done(shown_id, 1, "G\xC3\xB6rev \xC4\x9F 1");   /* "Görev ğ 1" */
    cellSysutilCheckCallback();
    assert(n_events == 3 && events[1] == 0x503 && events[2] == 0x504);
    assert(vm_read32(RET) == 0);
    { const u16 w[] = { 'G', 0xF6, 'r', 'e', 'v', ' ', 0x11F, ' ', '1' }; expect(w, 9); }

    /* 2. cancelled: INPUT_CANCELED (the game aborts), then FINISHED unloads it */
    n_events = 0;
    load("old");
    assert(!strcmp(shown_init, "old"));
    cellSysutilCheckCallback();
    shown_done(shown_id, 0, NULL);
    shown_done(shown_id, 1, "late");             /* a second answer is ignored */
    cellSysutilCheckCallback();
    assert(n_events == 2 && events[0] == 0x502 && events[1] == 0x506);
    cellSysutilCheckCallback();
    assert(n_events == 4 && events[2] == 0x503 && events[3] == 0x504);
    assert(vm_read32(RET) == CELL_OSK_DIALOG_INPUT_FIELD_RESULT_CANCELED);
    expect(NULL, 0);
    cellSysutilCheckCallback();
    assert(n_events == 4);                       /* exactly one FINISHED */

    /* 3. no keyboard to show: finishes by itself with the initial text */
    n_events = 0;
    g_ps3_oskdlg.open = NULL;
    load("abc");
    cellSysutilCheckCallback();
    assert(n_events == 3 && events[0] == 0x502 && events[1] == 0x503 && events[2] == 0x504);
    { const u16 w[] = { 'a', 'b', 'c' }; expect(w, 3); }

    /* 4. the title's buffer is smaller than the text: cut, NUL inside it */
    n_events = 0;
    g_ps3_oskdlg.open = prov_open;
    s_cap = 4;
    load(NULL);
    shown_done(shown_id, 1, "abcdef");
    cellSysutilCheckCallback();
    { const u16 w[] = { 'a', 'b', 'c' }; expect(w, 3); }
    assert(vm_read16(BUF + 4 * 2) == 0xAAAA);    /* nothing past the buffer */

    /* 5. the title aborts while the player types: the box closes, FINISHED unloads */
    n_events = 0;
    s_cap = 0x200;
    load(NULL);
    assert(cellOskDialogAbort() == CELL_OK && !shown_done);
    cellSysutilCheckCallback();
    assert(n_events == 3 && events[1] == 0x503 && vm_read32(RET) == CELL_OSK_DIALOG_INPUT_FIELD_RESULT_ABORT);
    assert(cellOskDialogAbort() == (s32)CELL_OSK_ERROR_DIALOG_NOT_LOADED);

    puts("test_osk_dialog: ok");
    return 0;
}
