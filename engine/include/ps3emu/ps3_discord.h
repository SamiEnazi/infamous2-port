/*
 * ps3_discord -- Discord Rich Presence: the player's Discord profile shows
 * "Playing <the Discord application's name>", two lines about the game, the
 * time played and a button to the project page.
 *
 * libs/misc/ps3_discord.c talks to the Discord app on the same PC through its
 * local IPC (Windows: the named pipe \\.\pipe\discord-ipc-N; Linux: the socket
 * $XDG_RUNTIME_DIR/discord-ipc-N, also the Flatpak and Snap places). No Discord
 * SDK and no DLL: the frames are 8 bytes of header and a line of JSON. Nothing
 * leaves the PC except through the user's own Discord app; when Discord is not
 * running, the port tries again every 15 s and changes nothing else.
 *
 * The title side (the port's game code) says which Discord application it is
 * and may add what the game is doing:
 *
 *     static int status(ps3_discord_status* st) {          // presence thread, every few s
 *         snprintf(st->details, sizeof st->details, "Good karma: %s", rank);
 *         return 1;
 *     }
 *     static const ps3_discord_config cfg = { "<application ID>", "logo", "inFAMOUS 2", "Get the port", "https://..." };
 *     ps3_discord_configure(&cfg);
 *     ps3_discord_set_status_fn(status);
 *
 * Both may be called before main (static initialisation): they only store.
 * The Vulkan backend calls ps3_discord_start() once the game's window is up.
 *
 * Off unless PS3_DISCORD is set and not 0 (this Steam Deck branch; upstream: on unless PS3_DISCORD=0); the menu's
 * Interface page ("Show on Discord", live) saves PS3_DISCORD=1 / 0 in the settings file;
 * PS3_DISCORD_APP_ID=<id> overrides the application ID (a fork's own app).
 * Without an application ID nothing starts.
 */
#ifndef PS3EMU_PS3_DISCORD_H
#define PS3EMU_PS3_DISCORD_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    char details[128];       /* the first line under the game's name (2..127 characters, else left out) */
    char state[128];         /* the second line */
    char small_image[64];    /* the small round picture: an art asset key of the application or an https URL */
    char small_text[64];     /* its tooltip */
} ps3_discord_status;

/* Called on the presence thread every few seconds with the defaults filled in
 * (details "Native PC port", state the internal resolution); change what it
 * knows better and return 1, or return 0 to keep the defaults. Quick and never
 * blocking: reading a few guest words is fine, waiting on a game lock is not. */
typedef int (*ps3_discord_status_fn)(ps3_discord_status* st);

typedef struct {
    const char* app_id;        /* the Discord application's ID (discord.com/developers: General Information) */
    const char* large_image;   /* the big picture: an art asset key or an https URL ("" = none) */
    const char* large_text;    /* its tooltip */
    const char* button_label;  /* one button others see on the profile ("" = none) */
    const char* button_url;
    const char* link_url;      /* https: the two lines and the big picture become links to it (details_url,
                                  state_url, large_url; everyone sees them, the player too); NULL / "" = none */
} ps3_discord_config;

/* The strings are copied. */
void ps3_discord_configure(const ps3_discord_config* cfg);
void ps3_discord_set_status_fn(ps3_discord_status_fn fn);

/* Once, after the window is up (more calls do nothing). */
void ps3_discord_start(void);
/* Clears the presence and closes the connection (process exit does the same on its own). */
void ps3_discord_stop(void);

enum {
    PS3_DISCORD_NO_APP = -1,    /* no application ID: never starts */
    PS3_DISCORD_OFF = 0,        /* PS3_DISCORD=0, or not started */
    PS3_DISCORD_WAITING = 1,    /* on, Discord not running (or not reached yet) */
    PS3_DISCORD_SHOWING = 2,    /* connected; the profile shows the game */
    PS3_DISCORD_REFUSED = 3     /* Discord refused the application ID */
};
int ps3_discord_state(void);

#ifdef __cplusplus
}
#endif

#endif
