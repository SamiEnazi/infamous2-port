/*
 * ps3_oskdlg -- the system's on-screen keyboard (cellOskDialogLoadAsync). On a
 * PS3 the system draws a keyboard and the title learns the player is done
 * through sysutil events (FINISHED, or INPUT_CANCELED), then reads the text
 * with cellOskDialogUnloadAsync. libs/misc/cellOskDialog.c keeps that flow and
 * hands the typing to a provider -- the Vulkan overlay
 * (libs/video/vk_overlay_saves.cpp) -- which shows a text box the player types
 * in with the keyboard, or with the pad on a small key grid. With none
 * (headless, no window, PS3_OVERLAY=0, PS3_OSK_DIALOG=0) the dialog finishes
 * by itself with the title's initial text, as before.
 *
 * One weak object, as in ps3_msgdlg.h, so cellOskDialog.c builds without the
 * overlay.
 */
#ifndef PS3EMU_PS3_OSKDLG_H
#define PS3EMU_PS3_OSKDLG_H

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_MSC_VER)
#  define PS3_OSKDLG_SHARED __declspec(selectany)
#else
#  define PS3_OSKDLG_SHARED __attribute__((weak))
#endif

/* The player finished dialog `id`: ok = 1 with `utf8` (the whole text, UTF-8,
 * never NULL), ok = 0 = cancelled. Called from the thread that draws; never
 * twice for one id, and not after close(id). */
typedef void (*ps3_oskdlg_done_fn)(unsigned id, int ok, const char* utf8);

typedef struct ps3_oskdlg_provider {
    /* Show dialog `id` (any thread; returns at once). `title` (the title's
     * prompt) and `init` (the text the box starts with) are UTF-8 and copied.
     * `limit`: the most UTF-16 units the title takes. 1 = shown (the answer
     * comes through `done`), 0 = it cannot be shown (the caller answers). */
    int  (*open)(unsigned id, const char* title, const char* init, unsigned limit, ps3_oskdlg_done_fn done);
    /* The title took dialog `id` down itself (Abort / Unload before the player finished). */
    void (*close)(unsigned id);
} ps3_oskdlg_provider;

PS3_OSKDLG_SHARED ps3_oskdlg_provider g_ps3_oskdlg = { 0, 0 };

#ifdef __cplusplus
}
#endif

#endif
