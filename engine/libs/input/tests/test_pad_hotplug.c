/* cellPad's SDL controller hot-plug: a controller switched off and on again
 * (a DualSense over Bluetooth comes back with a new instance id) is opened
 * again without a restart, into the port it had; a new one goes into a free
 * port; the ports report it (CELL_PAD_STATUS_ASSIGN_CHANGES once), no rumble
 * is left over, and the live input map and input mode apply to it.
 *
 *   cc -std=gnu17 -I include -isystem /opt/homebrew/include \
 *      libs/input/tests/test_pad_hotplug.c \
 *      -o /tmp/test_pad_hotplug && /tmp/test_pad_hotplug
 *   (SDL3's headers only: <SDL3/SDL.h> under that include folder.)
 *
 * Nothing links SDL: the test defines every SDL3 call the backend makes, over
 * a fake device list: SDL_GetJoysticks lists the pads present now, so a pad
 * switched off and on comes back with a new instance id. (With SDL2 the fake
 * behaved like sdl2-compat's index list, refreshed only by SDL_NumJoysticks.)
 */
#include "../cellPad.c"
#include <assert.h>
#include <sys/mman.h>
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
/* the guest-memory writers' SPU coherence hooks (ppu_memory.h) */
uint64_t spu_lockline_mask_range(uint32_t ea, uint32_t len) { (void)ea; (void)len; return 0; }
void spu_lockline_lock_mask(uint64_t mask) { (void)mask; }
void spu_lockline_unlock_mask(uint64_t mask) { (void)mask; }
void spu_coh_notify_write_from_ppu(uint32_t addr) { (void)addr; }

/* ---- the fake SDL ----------------------------------------------------------- */
typedef struct {
    int      id;           /* SDL instance id; a reconnect gets a new one */
    int      guid;         /* which physical pad */
    int      present;      /* in the system's device list */
    uint32_t buttons;      /* SDL_GamepadButton bits */
    int      opens;        /* times SDL_OpenGamepad returned it */
    int      closed;       /* its handle was closed */
    unsigned rumble_lo, rumble_hi, rumble_calls;
} FakePad;
static FakePad s_fp[8];
static int s_nfp;
static int s_cached[8], s_ncached;   /* the last SDL_GetJoysticks list */
static Uint32 s_events[64];
static int s_nevents;
static int s_fake_hidapi;            /* 1: the pads belong to SDL's own HIDAPI driver, so trigger effects may be sent */
/* test_pad_thread.c (which includes this file): the fake drivers take their
 * time, as real ones do with a Bluetooth pad. 0 here. */
static volatile int s_fake_open_ms, s_fake_update_once_ms, s_fake_rumble_ms;

static FakePad* fake_new(int id, int guid)
{
    FakePad* p = &s_fp[s_nfp++];
    memset(p, 0, sizeof *p);
    p->id = id; p->guid = guid; p->present = 1;
    return p;
}
static void fake_event(Uint32 type) { s_events[s_nevents++] = type; }
static FakePad* fake_by_id(int id)
{
    for (int i = 0; i < s_nfp; i++) if (s_fp[i].id == id) return &s_fp[i];
    return NULL;
}

/* SDL3 has no device indexes: SDL_GetJoysticks hands out the instance ids
 * connected now (a copy, freed by the caller). s_cached is that last list. */
SDL_JoystickID* SDL_GetJoysticks(int* count)
{
    s_ncached = 0;
    for (int i = 0; i < s_nfp; i++) if (s_fp[i].present) s_cached[s_ncached++] = s_fp[i].id;
    SDL_JoystickID* ids = (SDL_JoystickID*)malloc(sizeof *ids * (size_t)(s_ncached + 1));
    for (int i = 0; i < s_ncached; i++) ids[i] = (SDL_JoystickID)s_cached[i];
    ids[s_ncached] = 0;
    if (count) *count = s_ncached;
    return ids;
}
bool SDL_IsGamepad(SDL_JoystickID id) { FakePad* p = fake_by_id((int)id); return p && p->present; }
SDL_GUID SDL_GetJoystickGUIDForID(SDL_JoystickID id)
{
    SDL_GUID g; memset(&g, 0, sizeof g);
    FakePad* p = fake_by_id((int)id);
    if (p) g.data[0] = (Uint8)p->guid;
    if (s_fake_hidapi) g.data[14] = 'h';
    return g;
}
const char* SDL_GetJoystickNameForID(SDL_JoystickID id) { (void)id; return "Fake DualSense"; }
SDL_Gamepad* SDL_OpenGamepad(SDL_JoystickID id)
{
    FakePad* p = fake_by_id((int)id);
    if (!p || !p->present) return NULL;
    if (s_fake_open_ms) usleep((unsigned)s_fake_open_ms * 1000u);
    p->opens++; p->closed = 0;
    return (SDL_Gamepad*)p;
}
void SDL_CloseGamepad(SDL_Gamepad* gc) { ((FakePad*)gc)->closed = 1; }
bool SDL_GamepadConnected(SDL_Gamepad* gc) { return ((FakePad*)gc)->present != 0; }
const char* SDL_GetGamepadName(SDL_Gamepad* gc) { (void)gc; return "Fake DualSense"; }
SDL_GamepadType SDL_GetGamepadType(SDL_Gamepad* gc) { (void)gc; return SDL_GAMEPAD_TYPE_PS5; }
SDL_GamepadButtonLabel SDL_GetGamepadButtonLabel(SDL_Gamepad* gc, SDL_GamepadButton b) { (void)gc; (void)b; return SDL_GAMEPAD_BUTTON_LABEL_CROSS; }
SDL_PropertiesID SDL_GetGamepadProperties(SDL_Gamepad* gc) { (void)gc; return 1; }
bool SDL_GetBooleanProperty(SDL_PropertiesID p, const char* n, bool d) { (void)p; (void)n; (void)d; return true; }
bool SDL_RumbleGamepad(SDL_Gamepad* gc, Uint16 lo, Uint16 hi, Uint32 ms)
{
    (void)ms;
    FakePad* p = (FakePad*)gc;
    assert(!p->closed);
    if (s_fake_rumble_ms) usleep((unsigned)s_fake_rumble_ms * 1000u);
    p->rumble_lo = lo; p->rumble_hi = hi; p->rumble_calls++;
    return true;
}
bool SDL_GetGamepadButton(SDL_Gamepad* gc, SDL_GamepadButton b)
{
    return ((((FakePad*)gc)->buttons >> b) & 1u) != 0;
}
Sint16 SDL_GetGamepadAxis(SDL_Gamepad* gc, SDL_GamepadAxis a) { (void)gc; (void)a; return 0; }
void SDL_UpdateGamepads(void)
{
    const int ms = __atomic_exchange_n(&s_fake_update_once_ms, 0, __ATOMIC_RELAXED);
    if (ms) usleep((unsigned)ms * 1000u);
}
int SDL_PeepEvents(SDL_Event* ev, int n, SDL_EventAction action, Uint32 lo, Uint32 hi)
{
    assert(action == SDL_GETEVENT);
    int got = 0, keep = 0;
    for (int i = 0; i < s_nevents; i++) {
        if (got < n && s_events[i] >= lo && s_events[i] <= hi) {
            memset(&ev[got], 0, sizeof ev[got]);
            ev[got++].type = s_events[i];
        } else {
            s_events[keep++] = s_events[i];
        }
    }
    s_nevents = keep;
    return got;
}
SDL_InitFlags SDL_WasInit(SDL_InitFlags flags) { return flags; }
bool SDL_InitSubSystem(SDL_InitFlags flags) { (void)flags; return true; }
const char* SDL_GetError(void) { return "fake"; }
/* start-up: hints, the mapping database, no joystick events (pad_sdl_init_subsystem) */
bool SDL_SetHint(const char* n, const char* v) { (void)n; (void)v; return true; }
char** SDL_GetGamepadMappings(int* count) { if (count) *count = 0; return (char**)calloc(1, sizeof(char*)); }
int SDL_AddGamepadMapping(const char* m) { (void)m; return 1; }
int SDL_AddGamepadMappingsFromFile(const char* f) { (void)f; return -1; }
void SDL_SetGamepadEventsEnabled(bool on) { (void)on; }
void SDL_SetJoystickEventsEnabled(bool on) { (void)on; }
/* the connect line (pad_sdl_describe) */
void SDL_GUIDToString(SDL_GUID g, char* out, int n) { (void)g; if (n > 0) snprintf(out, (size_t)n, "fake"); }
Uint16 SDL_GetGamepadVendor(SDL_Gamepad* gc) { (void)gc; return 0x054C; }
Uint16 SDL_GetGamepadProduct(SDL_Gamepad* gc) { (void)gc; return 0x0CE6; }
char* SDL_GetGamepadMapping(SDL_Gamepad* gc) { (void)gc; return NULL; }
/* the triggers' motors (pad_triggers_sdl.h): these pads are not SDL's own driver's (their GUID), so nothing may be sent */
Uint16 SDL_GetGamepadFirmwareVersion(SDL_Gamepad* gc) { (void)gc; return 0; }
Uint64 SDL_GetGamepadSteamHandle(SDL_Gamepad* gc) { (void)gc; return 0; }
#ifndef PAD_TEST_EFFECTS
bool SDL_SendGamepadEffect(SDL_Gamepad* gc, const void* d, int n) { (void)gc; (void)d; (void)n; assert(!"no trigger effects here"); return false; }
#endif
void SDL_free(void* p) { free(p); }
/* PS3_PAD_VIRTUAL (not set here) */
SDL_JoystickID SDL_AttachVirtualJoystick(const SDL_VirtualJoystickDesc* d) { (void)d; return 0; }
SDL_Joystick* SDL_OpenJoystick(SDL_JoystickID i) { (void)i; return NULL; }
bool SDL_SetJoystickVirtualAxis(SDL_Joystick* j, int a, Sint16 v) { (void)j; (void)a; (void)v; return false; }
bool SDL_SetJoystickVirtualButton(SDL_Joystick* j, int b, bool v) { (void)j; (void)b; (void)v; return false; }
/* SIXAXIS tilt: the fake pad has no motion sensor */
bool SDL_GamepadHasSensor(SDL_Gamepad* gc, SDL_SensorType t) { (void)gc; (void)t; return false; }
bool SDL_SetGamepadSensorEnabled(SDL_Gamepad* gc, SDL_SensorType t, bool on) { (void)gc; (void)t; (void)on; return false; }
bool SDL_GamepadSensorEnabled(SDL_Gamepad* gc, SDL_SensorType t) { (void)gc; (void)t; return false; }
bool SDL_GetGamepadSensorData(SDL_Gamepad* gc, SDL_SensorType t, float* d, int n) { (void)gc; (void)t; (void)d; (void)n; return false; }

/* ---- helpers ---------------------------------------------------------------- */
static void poll_once(void)
{
    usleep((PAD_POLL_INTERVAL_MS + 2) * 1000);
    cellPad_poll();
}
/* port_status[port] from cellPadGetInfo2 (guest big-endian). */
static u32 info_status(u32 port)
{
    const uint32_t ea = 0x1000;
    assert(cellPadGetInfo2((CellPadInfo2*)(uintptr_t)ea) == CELL_OK);
    const uint8_t* b = vm_base + ea + 12 + port * 4;
    return (u32)b[0] << 24 | (u32)b[1] << 16 | (u32)b[2] << 8 | b[3];
}
/* DIGITAL2 of cellPadGetData(port) (0 if it reported nothing new). */
static unsigned data_digital2(u32 port)
{
    const uint32_t ea = 0x2000;
    usleep((PAD_POLL_INTERVAL_MS + 2) * 1000);
    assert(cellPadGetData(port, (CellPadData*)(uintptr_t)ea) == CELL_OK);
    const uint8_t* b = vm_base + ea + 4 + CELL_PAD_BTN_OFFSET_DIGITAL2 * 2;
    return (unsigned)b[0] << 8 | b[1];
}
static unsigned data_digital1(u32 port)
{
    const uint32_t ea = 0x2000;
    usleep((PAD_POLL_INTERVAL_MS + 2) * 1000);
    assert(cellPadGetData(port, (CellPadData*)(uintptr_t)ea) == CELL_OK);
    const uint8_t* b = vm_base + ea + 4 + CELL_PAD_BTN_OFFSET_DIGITAL1 * 2;
    return (unsigned)b[0] << 8 | b[1];
}
#define CROSS_BIT  0x40u   /* in DIGITAL2 */
#define CIRCLE_BIT 0x20u

/* ---- the tests -------------------------------------------------------------- */
int main(void)
{
    unsetenv("PS3_PAD_SDL");
    /* every SDL call inside the pad call, so each step below can look at the
     * backend's state right after it (the controller thread: test_pad_thread.c) */
    setenv("PS3_PAD_THREAD", "0", 1);
    unsetenv("PS3_INPUT_MAP");
    unsetenv("PS3_INPUT_MODE");
    unsetenv("PS3_RUMBLE");
    unsetenv("PS3_RUMBLE_STRENGTH");
    vm_base = mmap(NULL, 0x10000, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0);
    assert(vm_base != MAP_FAILED);

    /* A DualSense is on at start: port 0. */
    FakePad* a = fake_new(1, 0xA5);
    assert(cellPadInit(4) == CELL_OK);
    assert(a->opens == 1 && s_sdl_controllers[0] == (SDL_Gamepad*)a);
    assert(info_status(0) == CELL_PAD_STATUS_CONNECTED);   /* what is there at start: no change flag */
    a->buttons = 1u << SDL_GAMEPAD_BUTTON_SOUTH;
    assert(data_digital2(0) & CROSS_BIT);
    a->buttons = 0;

    /* The title asks for rumble: it reaches the controller. */
    CellPadActParam* act = (CellPadActParam*)(vm_base + 0x3000);
    act->motor[CELL_PAD_ACTUATOR_PARAM_SMALL] = 1;
    act->motor[CELL_PAD_ACTUATOR_PARAM_LARGE] = 255;
    assert(cellPadSetActDirect(0, (CellPadActParam*)(uintptr_t)0x3000) == CELL_OK);
    assert(a->rumble_lo == 65535 && a->rumble_hi == 65535);

    /* Switched off: SDL drops it (and says so with an event). */
    a->present = 0;
    fake_event(SDL_EVENT_GAMEPAD_REMOVED);
    fake_event(SDL_EVENT_JOYSTICK_REMOVED);
    poll_once();
    assert(a->closed && s_sdl_controllers[0] == NULL && s_sdl_ids[0] == PAD_SDL_NO_ID);
    assert(s_rumble[0].lo == 0 && s_rumble[0].hi == 0 && s_rumble[0].sent_ms == 0);
    assert(info_status(0) == CELL_PAD_STATUS_CONNECTED);   /* port 0 is the virtual pad: still there */
    assert(s_nevents == 0);                                 /* the events were drained */

    /* Switched on again: the same pad, a new instance id. Port 0 again, motors
     * off, nothing of the old rumble renewed. */
    FakePad* a2 = fake_new(7, 0xA5);
    fake_event(SDL_EVENT_JOYSTICK_ADDED);
    fake_event(SDL_EVENT_GAMEPAD_ADDED);
    poll_once();
    assert(a2->opens == 1 && s_sdl_controllers[0] == (SDL_Gamepad*)a2 && s_sdl_ids[0] == 7);
    assert(a2->rumble_calls == 1 && a2->rumble_lo == 0 && a2->rumble_hi == 0);
    assert(g_ps3_pad_icons.connected == 1 + 7);   /* the prompt glyphs see it (SDL2's PS5 number) */
    a2->buttons = 1u << SDL_GAMEPAD_BUTTON_SOUTH;
    assert(data_digital2(0) & CROSS_BIT);                   /* it plays again */
    assert(g_ps3_pad_icons.source == 1 + 7);      /* ... and that it was used */
    a2->buttons = 0;
    usleep((PAD_RUMBLE_RENEW_MS + 50) * 1000);
    poll_once();
    assert(a2->rumble_calls == 1);                          /* no old rumble came back */

    /* A second controller with no event (someone else drained the queue):
     * found by the periodic rescan, on port 1, flagged once. */
    FakePad* b = fake_new(9, 0xB6);
    poll_once();
    if (!s_sdl_controllers[1]) { usleep((PAD_SDL_RESCAN_MS + 50) * 1000); poll_once(); }
    assert(b->opens == 1 && s_sdl_controllers[1] == (SDL_Gamepad*)b);
    assert(a2->opens == 1);                                 /* the open one is not opened twice */
    assert(info_status(1) == (CELL_PAD_STATUS_CONNECTED | CELL_PAD_STATUS_ASSIGN_CHANGES));
    assert(info_status(1) == CELL_PAD_STATUS_CONNECTED);
    b->buttons = 1u << SDL_GAMEPAD_BUTTON_EAST;
    assert(data_digital2(1) & CIRCLE_BIT);
    b->buttons = 0;

    /* Both go off; the second one comes back first: it gets port 1 back, the
     * port its GUID had, not the lowest free one. */
    a2->present = 0; b->present = 0;
    fake_event(SDL_EVENT_GAMEPAD_REMOVED);
    poll_once();
    assert(!s_sdl_controllers[0] && !s_sdl_controllers[1]);
    assert(info_status(1) == (CELL_PAD_STATUS_DISCONNECTED | CELL_PAD_STATUS_ASSIGN_CHANGES));
    assert(info_status(1) == CELL_PAD_STATUS_DISCONNECTED);
    FakePad* b2 = fake_new(11, 0xB6);
    fake_event(SDL_EVENT_GAMEPAD_ADDED);
    poll_once();
    assert(s_sdl_controllers[1] == (SDL_Gamepad*)b2 && !s_sdl_controllers[0]);
    FakePad* a3 = fake_new(12, 0xA5);
    fake_event(SDL_EVENT_GAMEPAD_ADDED);
    poll_once();
    assert(s_sdl_controllers[0] == (SDL_Gamepad*)a3);

    /* A new pad with no history takes the lowest free port. */
    FakePad* c = fake_new(13, 0xC7);
    fake_event(SDL_EVENT_GAMEPAD_ADDED);
    poll_once();
    assert(s_sdl_controllers[2] == (SDL_Gamepad*)c);

    /* The live map: the menu binds Circle (SDL "b") to Cross; it applies to
     * the reconnected pad at once. */
    PadInputMap m;
    cellPad_host_input_map(&m);
    pim_rebind(&m, PIM_SEC_CONTROLLER, PIM_CROSS, 1);
    cellPad_host_set_input_map(&m);
    a3->buttons = 1u << SDL_GAMEPAD_BUTTON_EAST;
    { const unsigned d2 = data_digital2(0);
      assert((d2 & CROSS_BIT) && !(d2 & CIRCLE_BIT)); }      /* b left circle: it was moved */
    assert(g_pad_overlay_raw & (1u << SDL_GAMEPAD_BUTTON_EAST)); /* the menu sees the raw button */

    /* Input mode: keyboard and mouse only hides the controllers from the
     * title; controller only hides the keys. */
    cellPad_host_set_input_mode(PAD_MODE_KEYBOARD);
    assert(!(data_digital2(0) & CROSS_BIT));
    cellPad_host_set_input_mode(PAD_MODE_CONTROLLER);
    a3->buttons = 0;
    g_pad_host_keys[0x31 >> 5] |= 1u << (0x31 & 31);        /* Space: Cross on the keyboard */
    assert(!(data_digital2(0) & CROSS_BIT));
    cellPad_host_set_input_mode(PAD_MODE_BOTH);
    assert(data_digital2(0) & CROSS_BIT);
    g_pad_host_keys[0x31 >> 5] = 0;
    (void)data_digital1;

    assert(cellPadEnd() == CELL_OK);
    assert(a3->closed && b2->closed && c->closed);
    printf("test_pad_hotplug: ok\n");
    return 0;
}
