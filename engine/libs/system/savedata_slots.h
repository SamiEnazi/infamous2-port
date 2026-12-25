/* savedata_slots.h -- [slots] inFAMOUS 2: as many saves as the player wants.
 *
 * The game knows ten save folders, <ID>_INFAMOUS2_0 (its autosave) to _9: it asks the console for at most ten, reads a
 * folder's number back out of its name and takes only 0..9, and once 1..9 are used its save list has no "New Save
 * Data" any more. Nothing in a save knows its number, so the limit is only in the names, and it ends here: the player
 * picks from every save on the disk and always has a new one, and the game is told a number it knows for a save whose
 * own is higher (the folder's real name stays on this side).
 *
 * The lowest free number is used first, so nine saves are the same nine folders as on the console, and an older
 * version of the port sees them. PS3_SAVE_SLOTS=9: the game's own nine.
 *
 * Included by cellSaveData.c (its types and folder helpers).
 */
#ifndef SAVEDATA_SLOTS_H
#define SAVEDATA_SLOTS_H

#define SLOT_MARK "_INFAMOUS2_"
enum { SLOT_GAME_LAST = 9, SLOT_LAST = 99999, SLOT_QUICK = 90000 };   /* from SLOT_QUICK: quick saves (savedata_pc.h) */

static u32 enumerate_save_dirs(const char* prefix, CellSaveDataDirList* dirList, u32 max);
static u32 enumerate_save_dirs_sorted(u32 setList_ea, const char* prefix, CellSaveDataDirList* dirList, u32 max);
static void savedata_guest_str(uint32_t ea, char* out, size_t n);

static int slots_on(void)
{
    static int v = -1;
    if (v < 0) { const char* e = getenv("PS3_SAVE_SLOTS"); v = !(e && !strcmp(e, "9")); }
    return v && !savedata_legacy();
}

/* "<ID>_INFAMOUS2_<n>" -> n (`stem`: the length before it), any other name -> -1 */
static int slot_number(const char* dir, int* stem)
{
    const char* p = strstr(dir, SLOT_MARK);
    if (!p) return -1;
    p += sizeof SLOT_MARK - 1;
    *stem = (int)(p - dir);
    int n = 0, digits = 0;
    for (; *p >= '0' && *p <= '9' && digits < 6; p++, digits++) n = n * 10 + (*p - '0');
    if (*p || !digits || n > SLOT_LAST || (digits > 1 && dir[*stem] == '0')) return -1;
    return n;
}

/* The title's prefix when its saves are numbered this way: 1 = yes, in `prefix` */
static int slots_prefix(u32 setList_ea, char prefix[CELL_SAVEDATA_DIRNAME_SIZE])
{
    if (!slots_on() || !setList_ea) return 0;
    savedata_guest_str(vm_read32(setList_ea + 8), prefix, CELL_SAVEDATA_DIRNAME_SIZE);
    const size_t n = strlen(prefix), m = sizeof SLOT_MARK - 1;
    return n > m && n + 6 <= CELL_SAVEDATA_DIRNAME_SIZE && !strcmp(prefix + n - m, SLOT_MARK);
}

/* The name funcStat sees: it only wants a number it knows (0 = the autosave, any other = a save of the player's). */
static const char* slots_guest_name(const char* dir, char out[CELL_SAVEDATA_DIRNAME_SIZE])
{
    int stem = 0;
    if (!slots_on()) return dir;
    const char* m = strstr(dir, "_INF2_MISSION_");       /* a mission's save (savedata_pc.h): it is only ever loaded */
    if (m) { snprintf(out, CELL_SAVEDATA_DIRNAME_SIZE, "%.*s" SLOT_MARK "%d", (int)(m - dir), dir, SLOT_GAME_LAST); return out; }
    if (slot_number(dir, &stem) <= SLOT_GAME_LAST) return dir;
    snprintf(out, CELL_SAVEDATA_DIRNAME_SIZE, "%.*s%d", stem, dir, SLOT_GAME_LAST);
    return out;
}

/* The names a list callback sees for dirs[0..n): a number past 9 becomes one of 1..9 that is not in the list, so that
 * the title's answer can be told apart (slots_untold). The first ones get theirs first: "Continue" takes the first.
 * 0, the autosave's number, only when no other one is left and the autosave is not in the list.
 * malloc'd, NULL when every name can stay. */
static char (*slots_told(const CellSaveDataDirList* dirs, u32 n))[CELL_SAVEDATA_DIRNAME_SIZE]
{
    int stem = 0, high = 0;
    unsigned used = 0;
    if (!slots_on()) return NULL;
    for (u32 i = 0; i < n; i++) {
        const int k = slot_number(dirs[i].dirName, &stem);
        if (k > SLOT_GAME_LAST) high++;
        else if (k >= 0) used |= 1u << k;
    }
    if (!high) return NULL;
    char (*t)[CELL_SAVEDATA_DIRNAME_SIZE] = calloc(n, CELL_SAVEDATA_DIRNAME_SIZE);
    if (!t) return NULL;
    for (u32 i = 0; i < n; i++) {
        memcpy(t[i], dirs[i].dirName, CELL_SAVEDATA_DIRNAME_SIZE);
        if (slot_number(dirs[i].dirName, &stem) <= SLOT_GAME_LAST) continue;
        int k = 1;
        while (k <= SLOT_GAME_LAST && (used >> k & 1u)) k++;
        if (k > SLOT_GAME_LAST) k = 0;
        if (used >> k & 1u) continue;       /* none left: the title passes over the name it can't read */
        used |= 1u << k;
        memset(t[i], 0, CELL_SAVEDATA_DIRNAME_SIZE);
        snprintf(t[i], CELL_SAVEDATA_DIRNAME_SIZE, "%.*s%d", stem, dirs[i].dirName, k);
    }
    return t;
}

/* The title's answer back to the folder's own name */
static void slots_untold(char (*told)[CELL_SAVEDATA_DIRNAME_SIZE], const CellSaveDataDirList* dirs, u32 n, char name[64])
{
    for (u32 i = 0; told && i < n; i++)
        if (!strcmp(told[i], name)) { snprintf(name, 64, "%s", dirs[i].dirName); return; }
}

/* Every save for the player's list, in the title's order (saving: not the autosave's folder, as the game has it, and no quick save's).
 * 0 = not this title's names (the list is the title's own). */
static int slots_all(u32 setList_ea, int is_save, CellSaveDataDirList** out, uint32_t* n)
{
    char prefix[CELL_SAVEDATA_DIRNAME_SIZE];
    if (!slots_prefix(setList_ea, prefix)) return 0;
    const u32 room = enumerate_save_dirs(prefix, NULL, 0) + 16;
    CellSaveDataDirList* d = (CellSaveDataDirList*)calloc(room, sizeof *d);
    if (!d) return 0;
    u32 got = enumerate_save_dirs_sorted(setList_ea, prefix, d, room), kept = 0;
    if (got > room) got = room;
    for (u32 i = 0; i < got; i++) {
        int stem = 0;
        const int k = slot_number(d[i].dirName, &stem);
        char path[1024];
        if (k < 0 || (is_save && (k == 0 || k >= SLOT_QUICK))) continue;
        build_save_path(path, sizeof path, d[i].dirName);
        if (!dir_has_save(path)) continue;   /* a folder without a finished save in it */
        if (kept != i) d[kept] = d[i];
        kept++;
    }
    *out = d;
    *n = kept;
    return 1;
}

/* The folder a new save gets: the lowest number from 1 that no folder has. `name` stays when it isn't this title. */
static void slots_free_name(u32 setList_ea, char* name)
{
    char prefix[CELL_SAVEDATA_DIRNAME_SIZE], path[1024], dir[CELL_SAVEDATA_DIRNAME_SIZE];
    if (!slots_prefix(setList_ea, prefix)) return;
    for (int k = 1; k < SLOT_QUICK; k++) {
        snprintf(dir, sizeof dir, "%s%d", prefix, k);
        build_save_path(path, sizeof path, dir);
        if (dir_exists(path)) continue;                 /* also when it holds no finished save: nothing is written over */
        memcpy(name, dir, sizeof dir);
        return;
    }
    name[0] = '\0';
}

#endif
