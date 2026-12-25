/* savedata_pc.h -- [saves] what the port keeps with a save of inFAMOUS 2, beside the game's own files.
 *
 *   PC.INI     the player's name and note for it, favourite, lock, the time played, the playthrough
 *   PC.JPG     a picture of the world when it was made
 * The game never sees the two (savedata_system_file), and its own files stay as it wrote them: the save still goes to a
 * PS3 or RPCS3. A save without them works as before. Every file is written whole beside the old one and then takes its
 * place, so there is never half of one.
 *
 * Mission history: when the game's autosave has come to another mission, a copy of it goes to a folder of its own,
 * <ID>_INF2_MISSION_<n>. That is not the name the game asks for, so neither the game nor an older version of the port
 * sees them; the player's list shows them on a page of their own. One for each mission of a playthrough: the first.
 *
 * Quick saves: <ID>_INFAMOUS2_90000 is the newest, 90001 and 90002 the two before it. The game's own save code makes
 * them (libs/game/inf2_quicksave.c), sent to that folder by ps3_savedata_direct.
 *
 * PS3_SAVE_HISTORY=0: no mission history. PS3_SAVE_NOTES=0: neither file is written, and no history.
 * Included by cellSaveData.c after its helpers.
 */
#ifndef SAVEDATA_PC_H
#define SAVEDATA_PC_H
#include "../../include/ps3emu/pc_saves.h"
#include "../../include/ps3emu/ps3_settings.h"
#include <math.h>
#ifndef _WIN32
#include <fcntl.h>
#endif

#define SIDE_INI "PC.INI"
#define SIDE_JPG "PC.JPG"
#define MISSION_MARK "_INF2_MISSION_"
enum { QUICK_FIRST = PC_QUICK_DIR_NUMBER, QUICK_KEEP = 3 };

/* The list's own thread reads pictures and numbers (side_more) while the player renames, copies or deletes, and may still
 * read when the game writes: a file that somebody reads cannot be replaced or removed on Windows. One at a time. */
static char s_side_busy;
static void side_lock(void)
{
    while (__atomic_test_and_set(&s_side_busy, __ATOMIC_ACQUIRE)) {
#ifdef _WIN32
        Sleep(1);
#else
        usleep(1000);
#endif
    }
}
static void side_unlock(void) { __atomic_clear(&s_side_busy, __ATOMIC_RELEASE); }

static int side_on(void)
{
    static int v = -1;
    if (v < 0) { const char* e = getenv("PS3_SAVE_NOTES"); v = !(e && *e == '0'); }
    return v && slots_on();
}
static int history_on(void) { char b[8]; const char* e = ps3_setting_read("PS3_SAVE_HISTORY", b, sizeof b); return side_on() && !(e && *e == '0'); }   /* (F2 > Interface > Saves changes it) */
static int s_quick_n;
int ps3_savedata_quick_count(void) { return __atomic_load_n(&s_quick_n, __ATOMIC_ACQUIRE); }

/* "<ID>_INF2_MISSION_<n>" -> n, else -1 */
static int mission_number(const char* dir)
{
    const char* p = strstr(dir, MISSION_MARK);
    if (!p) return -1;
    p += sizeof MISSION_MARK - 1;
    int n = 0, digits = 0;
    for (; *p >= '0' && *p <= '9' && digits < 6; p++, digits++) n = n * 10 + (*p - '0');
    return *p || !digits ? -1 : n;
}
static int is_quick(int n) { return n >= QUICK_FIRST && n < QUICK_FIRST + QUICK_KEEP; }
static int side_kind(const char* dir)
{
    int stem = 0;
    if (mission_number(dir) >= 0) return PS3_SAVEKIND_MISSION;
    const int n = slot_number(dir, &stem);
    return n == 0 ? PS3_SAVEKIND_AUTO : is_quick(n) ? PS3_SAVEKIND_QUICK : PS3_SAVEKIND_OWN;
}

/* ---- the two files ------------------------------------------------------------------------------------------------ */
static void side_path(char* out, size_t n, const char* save_path, const char* file)
{
    snprintf(out, n, "%s/%s", save_path, file);
#ifdef _WIN32
    for (char* p = out; *p; p++) if (*p == '/') *p = '\\';
#endif
}
static int side_put(const char* save_path, const char* file, const void* b, size_t n)
{
    char p[1100], q[1120];
    side_path(p, sizeof p, save_path, file);
    snprintf(q, sizeof q, "%s.new", p);
    FILE* f = fopen(q, "wb");
    if (!f) return 0;
    if (file_done(f, fwrite(b, 1, n, f) == n)) return file_swap(q, p);
    remove(q);
    return 0;
}
/* One line of at most n - 1 bytes, not cut inside a letter */
static void side_line(char* out, size_t n, const char* in)
{
    size_t i = 0;
    for (; *in && i + 1 < n; in++) out[i++] = (unsigned char)*in < 0x20 ? ' ' : *in;
    if (((unsigned char)*in & 0xC0) == 0x80) {                           /* a letter of several bytes did not fit whole */
        while (i && ((unsigned char)out[i - 1] & 0xC0) == 0x80) i--;
        if (i) i--;
    }
    out[i] = '\0';
}
/* 1 = read, 0 = the save has none, -1 = there is one and it can't be read (then nothing may be written over it) */
static int side_read(const char* save_path, ps3_save_side* s)
{
    char p[1100];
    HOST_STAT_T st;
    memset(s, 0, sizeof *s);
    s->play = -1.0;
    side_path(p, sizeof p, save_path, SIDE_INI);
    FILE* f = NULL;
    for (int k = 0; !(f = fopen(p, "rb")); k++) {
        if (HOST_STAT(p, &st) != 0) return 0;
        if (k == 3) return -1;
        savedata_nap();
    }
    char line[1024];
    while (fgets(line, sizeof line, f)) {
        line[strcspn(line, "\r\n")] = '\0';
        char* v = strchr(line, '=');
        if (!v) continue;
        *v++ = '\0';
        if (!strcmp(line, "name")) side_line(s->name, sizeof s->name, v);
        else if (!strcmp(line, "note")) side_line(s->note, sizeof s->note, v);
        else if (!strcmp(line, "run")) side_line(s->run, sizeof s->run, v);
        else if (!strcmp(line, "favourite")) s->fav = *v == '1';
        else if (!strcmp(line, "locked")) s->lock = *v == '1';
        else if (!strcmp(line, "played")) { const double t = atof(v); s->play = t >= 0.0 && t < 1e9 ? t : -1.0; }
        else if (!strcmp(line, "at_least")) s->play_part = *v == '1';
    }
    const int bad = ferror(f);
    fclose(f);
    return bad ? -1 : 1;
}
static int save_locked(const char* dir)
{
    char path[1024];
    ps3_save_side s;
    int stem = 0;
    if (!side_on() || slot_number(dir, &stem) < 0) return 0;
    build_save_path(path, sizeof path, dir);
    return side_read(path, &s) < 0 || s.lock;
}
static int side_write(const char* save_path, const ps3_save_side* s)
{
    char t[1400];
    int n = snprintf(t, sizeof t, "; What the PC port keeps with this save. The game's own files are not changed.\nname=%s\nnote=%s\nfavourite=%d\nlocked=%d\n",
                     s->name, s->note, s->fav, s->lock);
    if (s->run[0]) n += snprintf(t + n, sizeof t - (size_t)n, "run=%s\n", s->run);
    if (s->play >= 0.0) n += snprintf(t + n, sizeof t - (size_t)n, "played=%.0f\nat_least=%d\n", s->play, s->play_part);
    return side_put(save_path, SIDE_INI, t, (size_t)n);
}

/* ---- the playthrough: what the next save says about time ------------------------------------------------------------ */
static struct { int known; char run[20]; double base, from; int part; int xp; } s_run;
static unsigned s_run_n;

static void run_new(void)
{
    snprintf(s_run.run, sizeof s_run.run, "%08x%02x", (unsigned)time(NULL), s_run_n++ & 0xFFu);
    s_run.known = 1; s_run.base = 0.0; s_run.from = 0.0; s_run.part = 0; s_run.xp = -1;
}
/* The game begins a new game: the next saves are of a new playthrough. Any thread that is not in a save. */
void ps3_savedata_new_game(void) { pc_saveshot_forget(); if (side_on()) { run_new(); s_run.from = pc_playtime(); } }

static double run_played(void) { const double d = pc_playtime() - s_run.from; return s_run.base + (d > 0.0 ? d : 0.0); }
int ps3_savedata_played(double* seconds, int* part)
{
    if (!s_run.known) { *seconds = pc_playtime(); *part = 0; return 0; }
    *seconds = run_played(); *part = s_run.part;
    return 1;
}
static int state_info(const char* save_path, pc_save_info* in)      /* 1 = its STATE was read */
{
    char p[1100];
    unsigned n = 0;
    side_path(p, sizeof p, save_path, "STATE");
    unsigned char* b = savedata_slurp(p, 1L << 20, &n);
    const int ok = b && pc_save_parse(b, n, in);
    free(b);
    return ok;
}
static int state_xp(const char* save_path) { pc_save_info in; return state_info(save_path, &in) ? in.xp_total : -1; }

/* ---- whole saves --------------------------------------------------------------------------------------------------- */
/* The gun file of a slot goes with it (libs/game/pc_guns_own.c: <gamedata>/guns/<slot>.txt) */
static int guns_path(char* out, size_t n, const char* dir)
{
    char r[1024];
    adopt_gamedata_root();
    snprintf(r, sizeof r, "%s", s_save_root);
    char* c = strstr(r, "dev_hdd0");
    if (!c || c == r) return 0;
    *c = '\0';
    snprintf(out, n, "%sguns/%s.txt", r, dir);
    return 1;
}
/* A file with its time: "Continue" takes the newest save, and a copy is as old as what it was made from. */
static int copy_file(const char* from, const char* to)
{
#ifdef _WIN32
    if (!CopyFileA(from, to, FALSE)) return 0;
    HANDLE h = CreateFileA(to, GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING, 0, NULL);
    if (h != INVALID_HANDLE_VALUE) { FlushFileBuffers(h); CloseHandle(h); }      /* on the disk before the folder gets its name */
    return 1;
#else
    HOST_STAT_T st;
    if (HOST_STAT(from, &st) != 0) return 0;
    FILE *a = fopen(from, "rb"), *b = a ? fopen(to, "wb") : NULL;
    int ok = b != NULL;
    char buf[65536];
    size_t n;
    while (ok && (n = fread(buf, 1, sizeof buf, a)) > 0) ok = fwrite(buf, 1, n, b) == n;
    if (a) { ok = ok && !ferror(a); fclose(a); }
    if (b) ok = file_done(b, ok);
#ifdef __APPLE__
    struct timespec t[2] = { st.st_atimespec, st.st_mtimespec };
#else
    struct timespec t[2] = { st.st_atim, st.st_mtim };
#endif
    if (ok) utimensat(AT_FDCWD, to, t, 0);
    return ok;
#endif
}
/* A copy is made in a folder of a name that nobody asks for, and gets its own name when it is whole: a copy that was cut short
 * (a full disk, the power) must never stand in the list, or be what "Continue" takes. */
static int side_copy(const char* from_dir, const char* to_dir)
{
    static const char* const kFile[] = { "STATE", "ICON0.PNG", "PARAM.PFD", SIDE_JPG, SIDE_INI, "PARAM.SFO" };
    char a[1024], b[1024], w[1024], p[1100], q[1100], work[CELL_SAVEDATA_DIRNAME_SIZE];
    const char* u = strchr(from_dir, '_');
    build_save_path(a, sizeof a, from_dir);
    build_save_path(b, sizeof b, to_dir);
    if (!u || !dir_has_save(a) || dir_exists(b)) return 0;
    snprintf(work, sizeof work, "%.*s_INF2_COPY", (int)(u - from_dir), from_dir);
    build_save_path(w, sizeof w, work);
    if (dir_exists(w) && !savedata_delete_dir(work)) return 0;         /* what is left of one that was cut short */
    ensure_dirs(w);
    int ok = dir_exists(w);
    for (size_t i = 0; i < sizeof kFile / sizeof *kFile && ok; i++) {
        HOST_STAT_T st;
        side_path(p, sizeof p, a, kFile[i]);
        side_path(q, sizeof q, w, kFile[i]);
        if (HOST_STAT(p, &st) != 0) { ok = strcmp(kFile[i], "STATE") && strcmp(kFile[i], "PARAM.SFO"); continue; }
        ok = copy_file(p, q);
    }
    ok = ok && dir_rename(w, b);
    if (!ok) savedata_delete_dir(work);
    else if (guns_path(p, sizeof p, from_dir) && guns_path(q, sizeof q, to_dir)) copy_file(p, q);
    printf("[cellSaveData] copy '%s' -> '%s': %s\n", from_dir, to_dir, ok ? "done" : "FAILED");
    return ok;
}
static int side_move(const char* from_dir, const char* to_dir, int gun_stays)
{
    char a[1024], b[1024], p[1100], q[1100];
    build_save_path(a, sizeof a, from_dir);
    build_save_path(b, sizeof b, to_dir);
    if (!dir_exists(a) || dir_exists(b) || !dir_rename(a, b)) return 0;
    if (guns_path(p, sizeof p, from_dir) && guns_path(q, sizeof q, to_dir)) {
        if (gun_stays) copy_file(p, q);
        else { remove(q); rename(p, q); }
    }
    return 1;
}
/* Before the newest quick save is written the ones before it move on, as far as the first free place; with none free the
 * oldest is put aside. When the save is there (quick_settle) that one goes; when it failed, all is as it was. */
static struct { int moved, aside; char dir[CELL_SAVEDATA_DIRNAME_SIZE]; } s_shift;
static const char* quick_name(const char* dir, int k, char out[CELL_SAVEDATA_DIRNAME_SIZE])       /* k = QUICK_KEEP: the one put aside */
{
    int stem = 0;
    slot_number(dir, &stem);
    if (k < QUICK_KEEP) snprintf(out, CELL_SAVEDATA_DIRNAME_SIZE, "%.*s%d", stem, dir, QUICK_FIRST + k);
    else snprintf(out, CELL_SAVEDATA_DIRNAME_SIZE, "%.*s_INF2_QUICKOLD", stem - (int)(sizeof SLOT_MARK - 1), dir);
    return out;
}
static int quick_move(const char* dir, int from, int to, int gun_stays)
{
    char a[CELL_SAVEDATA_DIRNAME_SIZE], b[CELL_SAVEDATA_DIRNAME_SIZE];
    return side_move(quick_name(dir, from, a), quick_name(dir, to, b), gun_stays);
}
static void quick_back(int first)                                      /* the ones from `first` on go back where they were */
{
    for (int k = first; k < s_shift.moved; k++) quick_move(s_shift.dir, k + 1, k, 0);
    if (s_shift.aside) quick_move(s_shift.dir, QUICK_KEEP, QUICK_KEEP - 1, 0);
    s_shift.moved = s_shift.aside = 0;
}
static void quick_shift(const char* dir)
{
    int stem = 0, n = 1;
    char path[1024], a[CELL_SAVEDATA_DIRNAME_SIZE];
    s_shift.moved = s_shift.aside = 0;
    if (slot_number(dir, &stem) != QUICK_FIRST) return;
    build_save_path(path, sizeof path, dir);
    if (!dir_has_save(path)) return;
    snprintf(s_shift.dir, sizeof s_shift.dir, "%s", dir);
    build_save_path(path, sizeof path, quick_name(dir, QUICK_KEEP, a));
    if (dir_exists(path)) savedata_delete_dir(a);                      /* from a game that ended in the middle: a newer one has its place */
    for (; n < QUICK_KEEP; n++) {
        build_save_path(path, sizeof path, quick_name(dir, n, a));
        if (!dir_exists(path)) break;
    }
    if (n == QUICK_KEEP) {
        if (!quick_move(dir, QUICK_KEEP - 1, QUICK_KEEP, 0)) return;   /* no place can be made: this save goes over the newest */
        s_shift.aside = 1;
        n--;
    }
    s_shift.moved = n;
    for (int k = n - 1; k >= 0; k--)
        if (!quick_move(dir, k, k + 1, k == 0)) { quick_back(k + 1); return; }
}
static void quick_settle(int saved)
{
    char a[CELL_SAVEDATA_DIRNAME_SIZE], p[1100];
    if (!saved) { if (s_shift.moved) quick_back(0); return; }
    if (s_shift.aside) {
        savedata_delete_dir(quick_name(s_shift.dir, QUICK_KEEP, a));
        if (guns_path(p, sizeof p, a)) remove(p);
    }
    s_shift.moved = s_shift.aside = 0;
}
/* The newest quick save there is, for a load: 90000, else (the player deleted it) the one before */
static const char* quick_first(const char* dir, char out[CELL_SAVEDATA_DIRNAME_SIZE])
{
    int stem = 0;
    char path[1024];
    if (slot_number(dir, &stem) != QUICK_FIRST) return dir;
    for (int k = 0; k < QUICK_KEEP; k++) {
        build_save_path(path, sizeof path, quick_name(dir, k, out));
        if (dir_has_save(path)) return out;
    }
    return dir;
}

/* A save's mission: SUB_TITLE without the "(Autosave) " the game puts before it, in any language */
static const char* mission_title(const char* sub)
{
    const char* p = *sub == '(' ? strchr(sub, ')') : NULL;
    if (!p) return sub;
    for (p++; *p == ' '; p++) {}
    return *p ? p : sub;
}

/* The autosave is of another mission (or playthrough) than the one before it: its copy is where that mission can be gone back to. */
static int history_add(const char* dir, const char* save_path, const ps3_save_side* side)        /* 0 = it could not be made */
{
    int ok = 1;
    int stem = 0;
    slot_number(dir, &stem);
    char prefix[CELL_SAVEDATA_DIRNAME_SIZE], to[CELL_SAVEDATA_DIRNAME_SIZE], path[1024];
    snprintf(prefix, sizeof prefix, "%.*s" MISSION_MARK, stem - (int)(sizeof SLOT_MARK - 1), dir);
    CellSaveDataSystemFileParam* sp = (CellSaveDataSystemFileParam*)malloc(2 * sizeof *sp);
    const u32 room = enumerate_save_dirs(prefix, NULL, 0) + 4;
    CellSaveDataDirList* d = (CellSaveDataDirList*)calloc(room, sizeof *d);
    if (!sp || !d) { free(sp); free(d); return 0; }
    read_param_sfo(save_path, &sp[0]);
    u32 n = enumerate_save_dirs(prefix, d, room);
    if (n > room) n = room;
    int last = 0, there = !sp[0].subTitle[0];
    for (u32 i = 0; i < n && !there; i++) {
        const int k = mission_number(d[i].dirName);
        ps3_save_side s;
        if (k > last) last = k;
        build_save_path(path, sizeof path, d[i].dirName);
        side_read(path, &s);
        if (strcmp(s.run, side->run)) continue;
        read_param_sfo(path, &sp[1]);
        there = !strcmp(mission_title(sp[0].subTitle), mission_title(sp[1].subTitle)) && dir_has_save(path);
    }
    if (!there && last < SLOT_LAST) {
        snprintf(to, sizeof to, "%s%d", prefix, last + 1);
        ok = side_copy(dir, to);
        if (ok) {
            ps3_save_side s = *side;
            s.name[0] = s.note[0] = '\0'; s.fav = s.lock = 0;
            build_save_path(path, sizeof path, to);
            side_write(path, &s);
        }
    }
    free(sp); free(d);
    return ok;
}

/* ---- after the game's save or load ------------------------------------------------------------------------------------ */
/* The picture of the save that was loaded: the game saves again a moment later at the same place, before the world gave a new
 * picture (pc_saveshot_forget). The game's saves and loads come one at a time, on its own thread. */
static unsigned char* s_load_jpg;
static unsigned s_load_n;
static char s_load_run[20];                                            /* only for that playthrough */

static void side_saved(const char* dir, const char* save_path, const char* sub_before)
{
    int stem = 0;
    if (side_kind(dir) == PS3_SAVEKIND_QUICK) __atomic_add_fetch(&s_quick_n, 1, __ATOMIC_ACQ_REL);
    if (!side_on() || slot_number(dir, &stem) < 0) return;
    const int xp = state_xp(save_path);
    if (!s_run.known) run_new();                                       /* nothing was loaded: the game began with this play */
    else if (xp >= 0 && s_run.xp > xp) { run_new(); s_run.from = pc_playtime(); s_run.part = 1; }   /* it starts over, and nobody said when */
    if (xp >= 0) s_run.xp = xp;
    ps3_save_side s;
    const int marks = side_read(save_path, &s) >= 0;                   /* the slot's name, note and marks stay */
    const int other = strcmp(s.run, s_run.run) != 0;
    memcpy(s.run, s_run.run, sizeof s.run);
    s.play = run_played();
    s.play_part = s_run.part;
    if (marks) side_write(save_path, &s);
    unsigned char* jpg = NULL;
    unsigned n = 0;
    if (pc_saveshot_get(&jpg, &n) && jpg && n) {
        side_put(save_path, SIDE_JPG, jpg, n);
        free(s_load_jpg); s_load_jpg = NULL;
    } else if (s_load_jpg && !strcmp(s_load_run, s_run.run)) side_put(save_path, SIDE_JPG, s_load_jpg, s_load_n);
    else { char p[1100]; side_path(p, sizeof p, save_path, SIDE_JPG); remove(p); }   /* the old one is of another place */
    free(jpg);
    if (side_kind(dir) == PS3_SAVEKIND_AUTO && history_on()) {
        CellSaveDataSystemFileParam* sp = (CellSaveDataSystemFileParam*)malloc(sizeof *sp);
        if (sp) {
            read_param_sfo(save_path, sp);
            static int due;                                            /* the copy failed (a full disk): the next autosave tries again */
            if (due || other || strcmp(mission_title(sub_before), mission_title(sp->subTitle))) due = !history_add(dir, save_path, &s);
            free(sp);
        }
    }
}
static void side_loaded(const char* dir, const char* save_path)
{
    int stem = 0;
    pc_saveshot_forget();
    free(s_load_jpg); s_load_jpg = NULL;
    if (!side_on() || (slot_number(dir, &stem) < 0 && mission_number(dir) < 0)) return;
    { char p[1100]; side_path(p, sizeof p, save_path, SIDE_JPG); s_load_jpg = savedata_slurp(p, 4L << 20, &s_load_n); }
    ps3_save_side s;
    side_read(save_path, &s);
    pc_save_info in;
    const int ok = state_info(save_path, &in);
    s_run.known = 1;
    s_run.base = s.play >= 0.0 ? s.play : 0.0;
    s_run.part = s.play < 0.0 || s.play_part;
    if (ok && s_run.part && in.played > s_run.base) s_run.base = in.played;   /* a save from before the port counted: what the game knows */
    s_run.from = pc_playtime();
    if (s.run[0]) memcpy(s_run.run, s.run, sizeof s_run.run);
    else {                                                             /* a save from before: the same one gives the same playthrough */
        unsigned h = 2166136261u;
        for (const char* p = dir; *p; p++) h = (h ^ (unsigned char)*p) * 16777619u;
        snprintf(s_run.run, sizeof s_run.run, "%08x%08x", h, (unsigned)save_mtime(save_path));
    }
    s_run.xp = ok ? in.xp_total : -1;
    memcpy(s_load_run, s_run.run, sizeof s_load_run);
}

/* ---- the list ---------------------------------------------------------------------------------------------------------- */
/* The mission saves, the newest first, after dirs[0..*n) */
static void list_missions(u32 setList_ea, CellSaveDataDirList** dirs, uint32_t* n)
{
    char prefix[CELL_SAVEDATA_DIRNAME_SIZE], m[CELL_SAVEDATA_DIRNAME_SIZE];
    if (!side_on() || !slots_prefix(setList_ea, prefix)) return;
    snprintf(m, sizeof m, "%.*s" MISSION_MARK, (int)(strlen(prefix) - (sizeof SLOT_MARK - 1)), prefix);
    const u32 room = enumerate_save_dirs(m, NULL, 0);
    if (!room) return;
    CellSaveDataDirList* d = (CellSaveDataDirList*)realloc(*dirs, (*n + room) * sizeof *d);
    if (!d) return;
    *dirs = d;
    u32 got = enumerate_save_dirs(m, d + *n, room), kept = *n;
    if (got > room) got = room;
    for (u32 i = *n; i < *n + got; i++) {
        char path[1024];
        build_save_path(path, sizeof path, d[i].dirName);
        if (mission_number(d[i].dirName) < 0 || !dir_has_save(path)) continue;
        const CellSaveDataDirList x = d[i];
        u32 j = kept++;
        for (; j > *n && mission_number(d[j - 1].dirName) < mission_number(x.dirName); j--) d[j] = d[j - 1];
        d[j] = x;
    }
    *n = kept;
}
static int side_more(const char* dir, unsigned char** jpg, unsigned* jpg_size, struct pc_save_info* info)
{
    char path[1024], p[1100];
    unsigned n = 0;
    if (jpg) { *jpg = NULL; *jpg_size = 0; }
    if (info) memset(info, 0, sizeof *info);
    if (!savedata_dirname_ok(dir)) return 0;
    build_save_path(path, sizeof path, dir);
    side_lock();
    if (jpg) { side_path(p, sizeof p, path, SIDE_JPG); *jpg = savedata_slurp(p, 4L << 20, jpg_size); }
    if (info) {
        side_path(p, sizeof p, path, "STATE");
        unsigned char* b = savedata_slurp(p, 1L << 20, &n);
        if (b) pc_save_parse(b, n, info);
        free(b);
    }
    side_unlock();
    return 1;
}
/* What the player did to one save, the dialog still up. 1 = done; COPY gives the new folder's name in `made`. */
static int side_change(u32 setList_ea, ps3_savedlg_entry* e, const ps3_savedlg_answer* a, char made[CELL_SAVEDATA_DIRNAME_SIZE])
{
    char path[1024];
    build_save_path(path, sizeof path, e->dir);
    made[0] = '\0';
    ps3_save_side s;
    if (side_read(path, &s) < 0) return 0;
    s.kind = e->side.kind;
    switch (a->action) {
    case PS3_SAVEDLG_NAME: side_line(s.name, sizeof s.name, a->text); break;
    case PS3_SAVEDLG_NOTE: side_line(s.note, sizeof s.note, a->text); break;
    case PS3_SAVEDLG_FAV:  s.fav = !e->side.fav; break;
    case PS3_SAVEDLG_LOCK: s.lock = !e->side.lock; break;
    case PS3_SAVEDLG_COPY: {
        char to[CELL_SAVEDATA_DIRNAME_SIZE] = "";
        slots_free_name(setList_ea, to);
        if (!to[0] || !side_copy(e->dir, to)) return 0;
        s.lock = 0; s.fav = 0;
        if (s.name[0]) { char t[sizeof s.name + 8]; snprintf(t, sizeof t, "%s (2)", s.name); side_line(s.name, sizeof s.name, t); }
        build_save_path(path, sizeof path, to);
        side_write(path, &s);
        snprintf(made, CELL_SAVEDATA_DIRNAME_SIZE, "%s", to);
        return 1; }
    default: return 0;
    }
    if (!side_write(path, &s)) return 0;
    e->side = s;
    return 1;
}

/* ---- the next call goes here (pc_saves.h) --------------------------------------------------------------------------------- */
static struct { volatile int on; int is_save; char dir[CELL_SAVEDATA_DIRNAME_SIZE]; long long until; } s_direct;
static long long direct_now(void)
{
#ifdef _WIN32
    return (long long)GetTickCount64();
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (long long)t.tv_sec * 1000 + t.tv_nsec / 1000000;
#endif
}
void ps3_savedata_direct(int is_save, const char* dir)
{
    __atomic_store_n(&s_direct.on, 0, __ATOMIC_RELEASE);
    if (!dir || !savedata_dirname_ok(dir)) return;
    s_direct.is_save = is_save;
    char q[CELL_SAVEDATA_DIRNAME_SIZE];
    snprintf(s_direct.dir, sizeof s_direct.dir, "%s", is_save ? dir : quick_first(dir, q));
    s_direct.until = direct_now() + 10000;
    __atomic_store_n(&s_direct.on, 1, __ATOMIC_RELEASE);
}
static const char* direct_waits(int is_save)
{
    return __atomic_load_n(&s_direct.on, __ATOMIC_ACQUIRE) && s_direct.is_save == is_save && direct_now() < s_direct.until ? s_direct.dir : NULL;
}
static const char* direct_take(int is_save, const char* dir, char out[CELL_SAVEDATA_DIRNAME_SIZE])
{
    const char* d = direct_waits(is_save);
    if (!d) return dir;
    snprintf(out, CELL_SAVEDATA_DIRNAME_SIZE, "%s", d);
    __atomic_store_n(&s_direct.on, 0, __ATOMIC_RELEASE);
    printf("[cellSaveData] this %s goes to '%s' (the game asked for '%s')\n", is_save ? "save" : "load", out, dir);
    return out;
}
int ps3_savedata_exists(const char* dir)
{
    char path[1024], p[1100];
    HOST_STAT_T st;
    char q[CELL_SAVEDATA_DIRNAME_SIZE];
    if (!dir || !savedata_dirname_ok(dir)) return 0;
    build_save_path(path, sizeof path, quick_first(dir, q));
    side_path(p, sizeof p, path, "STATE");
    return dir_has_save(path) && HOST_STAT(p, &st) == 0;
}

#endif
