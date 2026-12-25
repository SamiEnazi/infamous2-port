/*
 * ps3recomp - cellOskDialog HLE implementation
 *
 * The system's on-screen keyboard. On a PS3, cellOskDialogLoadAsync returns at
 * once and the system shows a keyboard; the title hears from it through
 * sysutil events on its cellSysutilCheckCallback polls:
 *   LOADED (0x502)           the keyboard is up
 *   FINISHED (0x503)         the player is done (or the title aborted it):
 *                            the title calls cellOskDialogUnloadAsync, which
 *                            hands over the result and the text
 *   INPUT_CANCELED (0x506)   the player backed out; FINISHED follows
 *   UNLOADED (0x504)         after UnloadAsync
 * inFAMOUS 2's mission creator (UGC) names missions and fills dialogue bubbles
 * this way: its sysutil handler unloads on FINISHED and aborts on
 * INPUT_CANCELED, and never calls an "Init" (there is none on the console).
 *
 * The typing is the provider's (include/ps3emu/ps3_oskdlg.h: the overlay's
 * text box, keyboard or pad). Without one (no window, PS3_OVERLAY=0,
 * PS3_OSK_DIALOG=0) the dialog finishes by itself with PS3_OSK_TEXT, the
 * default response, or the title's initial text. PS3_OSK_TEXT set = always
 * that answer, no box (tests). stdout: "[cellOskDialog] ..." lines.
 */

#include "cellOskDialog.h"
#include "ps3emu/ps3_plain_text.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../../runtime/ppu/ppu_memory.h"   /* vm_read/vm_write: guest EA -> host, byte-swapped */
#include "../guest_struct.h"                /* GUEST_EA */
#include "ps3emu/ps3_oskdlg.h"              /* the player types (vk_overlay_saves.cpp) */

/* CELL_SYSUTIL_OSKDIALOG_* */
enum {
    OSK_EV_LOADED = 0x0502, OSK_EV_FINISHED = 0x0503, OSK_EV_UNLOADED = 0x0504,
    OSK_EV_INPUT_CANCELED = 0x0506
};
extern void ps3_sysutil_queue_event_all(uint32_t status, uint32_t param);   /* cellSysutil.c */

/* ---------------------------------------------------------------------------
 * Internal state
 *
 * The guest thread (Load/Unload/Abort and the tick on its sysutil poll) owns
 * everything except the answer, which the overlay's thread may set; that part
 * and the dialog's id change under one small lock. The provider is never
 * called while it is held.
 * -----------------------------------------------------------------------*/

static char s_default_response[CELL_OSK_MAX_TEXT_LENGTH + 1] = "";

static int s_loaded;          /* LoadAsync .. UnloadAsync */
static int s_ui;              /* the provider shows it */
static int s_sent_answer;     /* FINISHED or INPUT_CANCELED queued for the answer */
static int s_finish_sent;     /* FINISHED queued */
static unsigned s_next_id;

/* under s_lock */
static unsigned s_id;
static u32  s_limit;          /* UTF-16 units the title takes */
static int  s_answered;
static s32  s_result;         /* CELL_OSK_DIALOG_INPUT_FIELD_RESULT_* */
static CellOskDialogChar s_text[CELL_OSK_MAX_TEXT_LENGTH + 1];   /* host order */
static u32  s_len;

static volatile int s_lock;
static void osk_lock(void)   { while (__atomic_exchange_n(&s_lock, 1, __ATOMIC_ACQUIRE)) { } }
static void osk_unlock(void) { __atomic_store_n(&s_lock, 0, __ATOMIC_RELEASE); }

/* ---------------------------------------------------------------------------
 * Text: the title's is big-endian UTF-16 in guest memory, the provider's UTF-8
 * -----------------------------------------------------------------------*/

/* UTF-8 -> UTF-16 (host order), at most `max` units, NUL-terminated (dst has max + 1). */
static u32 osk_utf8_to_utf16(const char* s, CellOskDialogChar* dst, u32 max)
{
    const unsigned char* p = (const unsigned char*)s;
    u32 n = 0;
    while (p && *p && n < max) {
        u32 c;
        int k;
        if (p[0] < 0x80) { c = p[0]; k = 1; }
        else if ((p[0] & 0xE0) == 0xC0 && (p[1] & 0xC0) == 0x80) {
            c = ((u32)(p[0] & 0x1F) << 6) | (p[1] & 0x3F); k = 2;
        } else if ((p[0] & 0xF0) == 0xE0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80) {
            c = ((u32)(p[0] & 0x0F) << 12) | ((u32)(p[1] & 0x3F) << 6) | (p[2] & 0x3F); k = 3;
        } else if ((p[0] & 0xF8) == 0xF0 && (p[1] & 0xC0) == 0x80 && (p[2] & 0xC0) == 0x80 &&
                   (p[3] & 0xC0) == 0x80) {
            c = ((u32)(p[0] & 0x07) << 18) | ((u32)(p[1] & 0x3F) << 12) | ((u32)(p[2] & 0x3F) << 6) |
                (p[3] & 0x3F);
            k = 4;
        } else { c = 0xFFFD; k = 1; }
        p += k;
        if (c < 0x20 && c != '\n') continue;            /* no control codes */
        if (c >= 0x10000 && c <= 0x10FFFF) {
            if (n + 2 > max) break;
            c -= 0x10000;
            dst[n++] = (CellOskDialogChar)(0xD800 | (c >> 10));
            dst[n++] = (CellOskDialogChar)(0xDC00 | (c & 0x3FF));
        } else {
            dst[n++] = (CellOskDialogChar)((c >= 0xD800 && c < 0xE000) || c > 0xFFFF ? 0xFFFD : c);
        }
    }
    dst[n] = 0;
    return n;
}

/* UTF-16 (host order, n units or up to a NUL) -> UTF-8 in out[cap]. */
static void osk_utf16_to_utf8(const CellOskDialogChar* s, u32 n, char* out, size_t cap)
{
    size_t o = 0;
    for (u32 i = 0; i < n && s[i]; i++) {
        u32 c = s[i];
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < n && s[i + 1] >= 0xDC00 && s[i + 1] < 0xE000) {
            c = 0x10000 + ((c - 0xD800) << 10) + (s[i + 1] - 0xDC00u);
            i++;
        } else if (c >= 0xD800 && c < 0xE000) {
            c = 0xFFFD;
        }
        char b[4];
        size_t k;
        if (c < 0x80) { b[0] = (char)c; k = 1; }
        else if (c < 0x800) { b[0] = (char)(0xC0 | (c >> 6)); b[1] = (char)(0x80 | (c & 0x3F)); k = 2; }
        else if (c < 0x10000) {
            b[0] = (char)(0xE0 | (c >> 12)); b[1] = (char)(0x80 | ((c >> 6) & 0x3F));
            b[2] = (char)(0x80 | (c & 0x3F)); k = 3;
        } else {
            b[0] = (char)(0xF0 | (c >> 18)); b[1] = (char)(0x80 | ((c >> 12) & 0x3F));
            b[2] = (char)(0x80 | ((c >> 6) & 0x3F)); b[3] = (char)(0x80 | (c & 0x3F)); k = 4;
        }
        if (o + k >= cap) break;
        memcpy(out + o, b, k);
        o += k;
    }
    out[o] = 0;
}

/* ---------------------------------------------------------------------------
 * Guest struct access
 *
 * CellOskDialogInputFieldInfo is { CellOskDialogChar* message;
 * CellOskDialogChar* init_text; u32 limit_length; } and
 * CellOskDialogCallbackReturnParam is { s32 result; s32 numCharsResultString;
 * CellOskDialogChar* pResultString; }. Both lead with (or contain) pointers,
 * which the guest stores in four bytes and we in eight, so a cast misplaces
 * every field after the first. The strings are UTF-16 and big-endian, so the
 * code units come across one at a time too. numCharsResultString is the
 * title's buffer size in characters (inFAMOUS 2: 0x200 into 0x402 bytes); it
 * is read, not written.
 * -----------------------------------------------------------------------*/
enum {
    OSKIF_O_MESSAGE = 0, OSKIF_O_INIT_TEXT = 4, OSKIF_O_LIMIT_LENGTH = 8,
    OSKRET_O_RESULT = 0, OSKRET_O_NUMCHARS = 4, OSKRET_O_PRESULTSTRING = 8
};

/* Copy a NUL-terminated big-endian UTF-16 string out of guest memory. */
static u32 osk_guest_utf16(u32 ea, CellOskDialogChar* dst, u32 max)
{
    u32 n = 0;
    if (ea) {
        while (n < max) {
            u16 c = vm_read16(ea + n * 2);
            if (!c)
                break;
            dst[n++] = c;
        }
    }
    dst[n] = 0;
    return n;
}

/* Write the text into the title's return parameter: result, and the string
 * cut to its buffer (cap characters, the NUL included). */
static void osk_write_result(u32 res_ea, s32 result, const CellOskDialogChar* text, u32 len)
{
    vm_write32(res_ea + OSKRET_O_RESULT, (u32)result);
    const u32 cap = vm_read32(res_ea + OSKRET_O_NUMCHARS);
    const u32 str_ea = vm_read32(res_ea + OSKRET_O_PRESULTSTRING);
    if (!str_ea || !cap || (s32)cap < 0)
        return;
    const u32 n = len < cap ? len : cap - 1;
    for (u32 i = 0; i < n; i++)
        vm_write16(str_ea + i * 2, text[i]);
    vm_write16(str_ea + n * 2, 0);
}

/* The provider: the player is done (the overlay's thread). */
static void osk_done(unsigned id, int ok, const char* utf8)
{
    int took = 0;
    osk_lock();
    if (id == s_id && !s_answered) {
        if (ok) {
            s_len = osk_utf8_to_utf16(utf8 ? utf8 : "", s_text, s_limit);
            s_result = CELL_OSK_DIALOG_INPUT_FIELD_RESULT_OK;
        } else {
            s_len = 0;
            s_text[0] = 0;
            s_result = CELL_OSK_DIALOG_INPUT_FIELD_RESULT_CANCELED;
        }
        s_answered = 1;
        took = 1;
    }
    osk_unlock();
    if (took)
        printf("[cellOskDialog] %u: the player %s\n", id, ok ? "entered the text" : "cancelled");
}

/* The guest's sysutil poll (cellSysutilCheckCallback, before it delivers
 * events): the answer becomes FINISHED, or INPUT_CANCELED with FINISHED on the
 * next poll -- inFAMOUS 2 aborts on INPUT_CANCELED, and the FINISHED after an
 * abort unloads the keyboard, as on the console. */
void ps3_osk_tick(void)
{
    if (!s_loaded)
        return;
    if (!s_sent_answer) {
        int answered;
        s32 result;
        osk_lock();
        answered = s_answered;
        result = s_result;
        osk_unlock();
        if (!answered)
            return;
        s_sent_answer = 1;
        s_ui = 0;
        if (result == CELL_OSK_DIALOG_INPUT_FIELD_RESULT_CANCELED) {
            ps3_sysutil_queue_event_all(OSK_EV_INPUT_CANCELED, 0);
            return;
        }
    }
    if (!s_finish_sent) {
        s_finish_sent = 1;
        ps3_sysutil_queue_event_all(OSK_EV_FINISHED, 0);
    }
}

/* The title takes the keyboard down before the player is done. */
static void osk_take_down(void)
{
    int was;
    unsigned id;
    osk_lock();
    was = s_answered;
    if (!was) {
        s_answered = 1;
        s_result = CELL_OSK_DIALOG_INPUT_FIELD_RESULT_ABORT;
        s_len = 0;
        s_text[0] = 0;
    }
    id = s_id;
    osk_unlock();
    if (!was && s_ui && g_ps3_oskdlg.close)
        g_ps3_oskdlg.close(id);
    s_ui = 0;
}

void cellOskDialogSetDefaultResponse(const char* text)
{
    if (text) {
        strncpy(s_default_response, GUEST_PTR(text, const char*),
                CELL_OSK_MAX_TEXT_LENGTH);
        s_default_response[CELL_OSK_MAX_TEXT_LENGTH] = '\0';
    }
}

/* ---------------------------------------------------------------------------
 * API implementations
 * -----------------------------------------------------------------------*/

/* Not console API (the keyboard needs no set-up); kept for callers of the old
 * stub. LoadAsync does not wait for it. */
s32 cellOskDialogInit(u32 container)
{
    (void)container;
    return CELL_OK;
}

s32 cellOskDialogEnd(void)
{
    return CELL_OK;
}

s32 cellOskDialogLoadAsync(u32 container,
                           const CellOskDialogParam* dialogParam,
                           const CellOskDialogInputFieldInfo* inputFieldInfo)
{
    (void)container; (void)dialogParam;

    const u32 info_ea = GUEST_EA(inputFieldInfo);
    if (!info_ea)
        return CELL_OSK_ERROR_INVALID_PARAMETER;
    if (s_loaded)
        return CELL_OSK_ERROR_DIALOG_ALREADY_LOADED;

    const u32 message_ea = vm_read32(info_ea + OSKIF_O_MESSAGE);
    const u32 init_ea    = vm_read32(info_ea + OSKIF_O_INIT_TEXT);
    u32 limit            = vm_read32(info_ea + OSKIF_O_LIMIT_LENGTH);
    if (!limit || limit > CELL_OSK_MAX_TEXT_LENGTH)
        limit = CELL_OSK_MAX_TEXT_LENGTH;

    static CellOskDialogChar msg[CELL_OSK_MAX_TEXT_LENGTH + 1], init[CELL_OSK_MAX_TEXT_LENGTH + 1];
    static char title8[CELL_OSK_MAX_TEXT_LENGTH * 3 + 1], init8[CELL_OSK_MAX_TEXT_LENGTH * 3 + 1];
    const u32 mlen = osk_guest_utf16(message_ea, msg, CELL_OSK_MAX_TEXT_LENGTH);
    const u32 ilen = osk_guest_utf16(init_ea, init, limit);
    osk_utf16_to_utf8(msg, mlen, title8, sizeof title8);
    osk_utf16_to_utf8(init, ilen, init8, sizeof init8);
    ps3_plain_text(title8, sizeof title8);                        /* [arabic] */
    ps3_plain_text(init8, sizeof init8);

    unsigned id = ++s_next_id;
    if (!id) id = ++s_next_id;
    osk_lock();
    s_id = id;
    s_limit = limit;
    s_answered = 0;
    s_result = CELL_OSK_DIALOG_INPUT_FIELD_RESULT_OK;
    s_len = 0;
    s_text[0] = 0;
    osk_unlock();
    s_sent_answer = 0;
    s_finish_sent = 0;
    s_ui = 0;
    s_loaded = 1;
    printf("[cellOskDialog] %u: LoadAsync \"%s\" (starts with \"%s\", up to %u)\n", id, title8, init8, limit);
    ps3_sysutil_queue_event_all(OSK_EV_LOADED, 0);

    const char* forced = getenv("PS3_OSK_TEXT");
    const char* off = getenv("PS3_OSK_DIALOG");
    if (!forced && !(off && off[0] == '0') && g_ps3_oskdlg.open &&
        g_ps3_oskdlg.open(id, title8, init8, limit, osk_done)) {
        s_ui = 1;
        return CELL_OK;
    }

    /* No keyboard to show: done at once (delivered on the next poll). */
    const char* t = forced ? forced : s_default_response[0] ? s_default_response : NULL;
    osk_lock();
    if (t) {
        s_len = osk_utf8_to_utf16(t, s_text, limit);
    } else {
        memcpy(s_text, init, (ilen + 1) * sizeof(CellOskDialogChar));
        s_len = ilen;
    }
    s_answered = 1;
    osk_unlock();
    printf("[cellOskDialog] %u: no keyboard shown, answered \"%s\"\n", id, t ? t : init8);
    return CELL_OK;
}

s32 cellOskDialogUnloadAsync(CellOskDialogCallbackReturnParam* result)
{
    const u32 res_ea = GUEST_EA(result);
    if (!res_ea)
        return CELL_OSK_ERROR_INVALID_PARAMETER;
    if (!s_loaded)
        return CELL_OSK_ERROR_DIALOG_NOT_LOADED;

    osk_take_down();   /* unloaded before the player was done: an abort */
    static CellOskDialogChar text[CELL_OSK_MAX_TEXT_LENGTH + 1];
    s32 res;
    u32 len;
    unsigned id;
    osk_lock();
    res = s_result;
    len = s_len;
    memcpy(text, s_text, (len + 1) * sizeof(CellOskDialogChar));
    id = s_id;
    osk_unlock();
    osk_write_result(res_ea, res, text, len);

    static char t8[CELL_OSK_MAX_TEXT_LENGTH * 3 + 1];
    osk_utf16_to_utf8(text, len, t8, sizeof t8);
    printf("[cellOskDialog] %u: UnloadAsync, result %d, \"%s\"\n", id, (int)res, t8);

    s_loaded = 0;
    s_ui = 0;
    ps3_sysutil_queue_event_all(OSK_EV_UNLOADED, 0);
    return CELL_OK;
}

s32 cellOskDialogGetSize(u32* width, u32* height)
{
    if (!width || !height)
        return CELL_OSK_ERROR_INVALID_PARAMETER;

    /* Standard PS3 OSK dimensions */
    vm_write32((u32)(uintptr_t)width, (u32)640);
    vm_write32((u32)(uintptr_t)height, (u32)240);
    return CELL_OK;
}

/* The title closes the keyboard; FINISHED follows (ps3_osk_tick), on which
 * it unloads. */
s32 cellOskDialogAbort(void)
{
    if (!s_loaded)
        return CELL_OSK_ERROR_DIALOG_NOT_LOADED;
    printf("[cellOskDialog] Abort()\n");
    osk_take_down();
    return CELL_OK;
}

s32 cellOskDialogSetInitialInputDevice(u32 device)
{
    (void)device;
    return CELL_OK;
}

s32 cellOskDialogSetInitialKeyLayout(u32 layout)
{
    (void)layout;
    return CELL_OK;
}

s32 cellOskDialogSetLayoutMode(u32 mode)
{
    (void)mode;
    return CELL_OK;
}

s32 cellOskDialogSetSeparateWindowOption(u32 option)
{
    (void)option;
    return CELL_OK;
}

/* The text so far (the provider's box hands it over only when the player is
 * done, so this is the answer once there is one). */
s32 cellOskDialogGetInputText(CellOskDialogCallbackReturnParam* result)
{
    const u32 res_ea = GUEST_EA(result);
    if (!res_ea)
        return CELL_OSK_ERROR_INVALID_PARAMETER;
    static CellOskDialogChar text[CELL_OSK_MAX_TEXT_LENGTH + 1];
    u32 len;
    osk_lock();
    len = s_len;
    memcpy(text, s_text, (len + 1) * sizeof(CellOskDialogChar));
    osk_unlock();
    osk_write_result(res_ea, len ? CELL_OSK_DIALOG_INPUT_FIELD_RESULT_OK
                                 : CELL_OSK_DIALOG_INPUT_FIELD_RESULT_NO_INPUT_TEXT, text, len);
    return CELL_OK;
}
