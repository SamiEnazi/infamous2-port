/* inFAMOUS 2's saves past the ninth (savedata_slots.h).
 * clang -std=gnu17 -I include libs/system/tests/test_savedata_slots.c -o /tmp/t && /tmp/t <an empty folder> */
#include "../cellSaveData.c"
#undef NDEBUG
#include <assert.h>
#ifdef _WIN32
#include <sys/utime.h>
#else
#include <utime.h>
#endif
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
void spu_lockline_lock_mask(uint64_t m) { (void)m; }
void spu_lockline_unlock_mask(uint64_t m) { (void)m; }
void spu_coh_notify_write_from_ppu(uint32_t a) { (void)a; }
uint64_t spu_lockline_mask_range(uint32_t a, uint32_t n) { (void)a; (void)n; return 0; }
int pc_bench_save_blocked(void) { return 0; }
void pc_guns_own_slot(const char* r, const char* d, int s) { (void)r; (void)d; (void)s; }
/* [saves] a world of the test's own: the time played, XP in STATE's first word, a picture that says when it was made */
static double t_played; static float t_game; static unsigned char t_pic; static int t_xp;
double pc_playtime(void) { return t_played; }
int pc_save_parse(const void* b, unsigned n, struct pc_save_info* o) { memset(o, 0, sizeof *o); if (n < 4) return 0; memcpy(&o->xp_total, b, 4); o->played = t_game; return o->ok = 1; }
int pc_saveshot_get(unsigned char** j, unsigned* n) { if (!t_pic) return 0; *j = malloc(1); **j = t_pic; *n = 1; return 1; }
void pc_saveshot_forget(void) { t_pic = 0; }

void ps3_hle_register_ctx(uint32_t n, const char* s, void (*f)(ppu_context*)) { (void)n; (void)s; (void)f; }
ps3_guest_caller_fn g_ps3_guest_caller;

#define PRE "BCES01143_INFAMOUS2_"
enum { PARAM = 0x10000, FNAME = 0x1A00, STATEBUF = 0x20000, SETLIST = 0x1000, SETBUF = 0x1100, PREFIX = 0x1200, BUF = 0x1400, NAME = 0x1800, LISTED = 0x2000, NEWD = 0x1900 };
static char told_stat[32], root[512];
static int saving, file_step, must_fail, fail_early, fail_write;
static int stat_new, picked_action, picked_at, shown_n;
static ps3_savedlg_entry shown[256];

static int game_number(u32 ea)     /* the game's 0x12BD24 */
{
    char n[32]; savedata_guest_str(ea, n, sizeof n);
    const char* p = n + strlen(PRE);
    return !strncmp(n, PRE, strlen(PRE)) && p[0] >= '0' && p[0] <= '9' && !p[1] ? p[0] - '0' : -1;
}
static void put(u32 ea, const char* s) { memcpy(vm_base + ea, s, strlen(s) + 1); }
static void guest(u32 opd, u64 cb, u64 get, u64 set, u64 a, u64 b, u64 c, u64 d, u64 e)
{
    (void)a; (void)b; (void)c; (void)d; (void)e;
    if (opd == 0x700) {                          /* 0x12BF80: the save list */
        const u32 n = vm_read32(get + 4), l = vm_read32(get + 8); u32 out = 0; int used[10] = { 0 };
        assert(n <= 10);
        for (u32 i = 0; i < n; i++) { const int k = game_number(l + i * 48); if (k >= 1) { memcpy(vm_base + LISTED + out++ * 48, vm_base + l + i * 48, 48); used[k] = 1; } }
        vm_write32(set + 0, 1); vm_write32(set + 8, out); vm_write32(set + 12, LISTED); vm_write32(set + 16, 0);
        for (int k = 1; k <= 9; k++) if (!used[k]) { char s[32]; snprintf(s, sizeof s, PRE "%d", k); put(NAME, s); vm_write32(NEWD, 0); vm_write32(NEWD + 4, NAME); vm_write32(NEWD + 8, 0); vm_write32(set + 16, NEWD); break; }
    } else if (opd == 0x800) {                   /* 0x12C2B0: Continue takes the first */
        const u32 l = vm_read32(get + 8); const int k = vm_read32(get + 4) ? game_number(l) : -1;
        if (k < 0) { vm_write32(cb, 1); return; }
        char s[32]; snprintf(s, sizeof s, PRE "%d", k); put(NAME, s); vm_write32(set, NAME);
    } else if (opd == 0xA00) {                   /* funcStat of a save with something in it */
        savedata_guest_str((u32)get + 32, told_stat, sizeof told_stat); stat_new = (int)vm_read32(get + 4);
        assert(game_number((u32)get + 32) >= 0); assert(vm_read32(get + 1628) <= 1);      /* PC.INI and PC.JPG are not in its list */
        vm_write32(set, saving ? PARAM : 0); vm_write32(cb, fail_early ? (u32)-1 : 0); file_step = 0;
    } else if (opd == 0xB00) {
        if (file_step++) { vm_write32(cb, fail_write ? (u32)-1 : 1); return; }                  /* (fail_write: after STATE is there) */
        vm_write32(set, saving ? CELL_SAVEDATA_FILEOP_WRITE : CELL_SAVEDATA_FILEOP_READ); vm_write32(set + 28, FNAME);
        vm_write32(set + 36, 32768); vm_write32(set + 40, 32768); vm_write32(set + 44, STATEBUF);
        put(FNAME, "STATE"); if (saving) memcpy(vm_base + STATEBUF, &t_xp, 4); vm_write32(cb, 0);
    } else {                                     /* funcStat: a name it can't read is an error */
        assert(opd == 0x900);
        savedata_guest_str((u32)get + 32, told_stat, sizeof told_stat); stat_new = (int)vm_read32(get + 4);
        if (game_number((u32)get + 32) < 0) { vm_write32(cb, (u32)-1); return; }
        vm_write32(cb, 1);
    }
}
static ps3_savedlg_answer then[8];       /* what the player does first */ static int then_n, then_i;
static int show(const ps3_savedlg_request* rq, ps3_savedlg_answer* an)
{
    int* action = &an->action; int* index = &an->index;
    shown_n = rq->n; assert(rq->n < 256);
    memcpy(shown, rq->entries, sizeof *shown * (size_t)rq->n);
    if (then_i < then_n) { *an = then[then_i++]; return 1; }
    *action = picked_action; *index = picked_at < 0 ? rq->n + picked_at : picked_at;
    if (picked_action == PS3_SAVEDLG_DELETE) picked_action = PS3_SAVEDLG_CANCEL;
    return 1;
}
static void make(int k, int age)
{
    char d[700], f[800]; snprintf(d, sizeof d, "%s/" PRE "%d", root, k);
    ensure_dirs(d);
    const struct { const char* n; int bytes; } files[] = { { "PARAM.SFO", 100 + k }, { "STATE", 32768 }, { "ICON0.PNG", 5000 } };
    for (int i = 0; i < 3; i++) {
        snprintf(f, sizeof f, "%s/%s", d, files[i].n); FILE* fp = fopen(f, "wb"); assert(fp);
        for (int j = 0; j < files[i].bytes; j++) fputc(0, fp);
        fclose(fp);
    }
    snprintf(f, sizeof f, "%s/PARAM.SFO", d);
#ifdef _WIN32
    struct _utimbuf t = { 1700000000 - age, 1700000000 - age }; assert(_utime(f, &t) == 0);
#else
    struct utimbuf t = { 1700000000 - age, 1700000000 - age }; assert(utime(f, &t) == 0);
#endif
}
static int find(const char* d) { for (int i = 0; i < shown_n; i++) if (!strcmp(shown[i].dir, d)) return i; return -1; }
#define G(x) ((void*)(uintptr_t)(x))
static s32 list(int save) { return save ? cellSaveDataListSave2(0, G(SETLIST), G(SETBUF), G(0x700), G(0x900), G(0x900), 0, 0) : cellSaveDataListLoad2(0, G(SETLIST), G(SETBUF), G(0x700), G(0x900), G(0x900), 0, 0); }

/* [saves] one save by the game: to slot n (0 = the autosave), in this mission, with this much XP */
static void game_saves(int n, const char* mission, int xp)
{
    char d[32]; snprintf(d, sizeof d, PRE "%d", n); put(NAME, d);
    memset(vm_base + PARAM, 0, 1552); put(PARAM, "inFAMOUS 2"); put(PARAM + 128, mission); put(PARAM + 256, "Completion: 7%\nBlast Shards: 15 of 305");
    saving = 1; t_xp = xp;
    const s32 r = cellSaveDataAutoSave2(0, G(NAME), 0, G(SETBUF), G(0xA00), G(0xB00), 0, 0);
    saving = 0; assert((r == CELL_OK) == !must_fail);
}
static int has_file(const char* dir, const char* f) { char p[900]; HOST_STAT_T st; snprintf(p, sizeof p, "%s/%s/%s", root, dir, f); return HOST_STAT(p, &st) == 0; }
/* a file of that name can't be made (a full disk): a folder has the name */
static void block(const char* dir, const char* f, int on)
{
    char p[900]; snprintf(p, sizeof p, "%s/%s/%s", root, dir, f);
    if (on) { ensure_dirs(p); assert(dir_exists(p)); } else { dir_remove(p); assert(!dir_exists(p)); }
}
static int xp_of(const char* dir) { char p[900]; snprintf(p, sizeof p, "%s/%s", root, dir); return dir_has_save(p) ? state_xp(p) : -1; }
static void quicks(int a, int b, int c) { const int x = xp_of(PRE "90000"), y = xp_of(PRE "90001"), z = xp_of(PRE "90002"); if (x != a || y != b || z != c) { fprintf(stderr, "quick saves: %d %d %d, not %d %d %d\n", x, y, z, a, b, c); assert(0); } }
static void quick(int xp) { ps3_savedata_direct(1, PRE "90000"); game_saves(0, "1. First", xp); }
/* every accident the check of 26 December found (what a save, a delete, a quick save lose when something goes wrong) */
static void accidents(void)
{
    char p[900]; ps3_save_side sd; const int count = ps3_savedata_quick_count();
    /* the disk is full: the old save is as it was, and it is told */
    game_saves(3, "3. Third", 500); block(PRE "3", "STATE" SAVE_NEW, 1); must_fail = 1; game_saves(3, "3. Third", 501); must_fail = 0;
    assert(xp_of(PRE "3") == 500); block(PRE "3", "STATE" SAVE_NEW, 0);
    block(PRE "3", "PARAM.SFO.tmp", 1); must_fail = 1; game_saves(3, "3. Third", 502); must_fail = 0; block(PRE "3", "PARAM.SFO.tmp", 0);
    game_saves(3, "3. Third", 503); assert(xp_of(PRE "3") == 503 && !has_file(PRE "3", "STATE" SAVE_NEW) && !has_file(PRE "3", "PARAM.SFO.tmp"));
    /* what is left of a write that was cut short is no file of the title */
    snprintf(p, sizeof p, "%s/" PRE "3", root); side_put(p, "x", "x", 1); const u32 files = enumerate_save_files(p, NULL, 0);
    { char f[1000]; snprintf(f, sizeof f, "%s/STATE" SAVE_NEW, p); FILE* o = fopen(f, "wb"); fclose(o); assert(enumerate_save_files(p, NULL, 0) == files); remove(f); }
#ifdef _WIN32
    /* a delete that can't be done takes nothing */
    { char f[1000]; snprintf(f, sizeof f, "%s/STATE", p); FILE* o = fopen(f, "rb"); assert(!savedata_delete_dir(PRE "3") && xp_of(PRE "3") == 503 && has_file(PRE "3", "PC.INI")); fclose(o); }
#endif
    { char f[1000]; snprintf(f, sizeof f, "%s/BCES01143_INF2_GONE0", root); ensure_dirs(f); side_put(f, "STATE", "x", 1); assert(savedata_delete_dir(PRE "3") && !dir_exists(p) && !dir_exists(f)); }
    /* quick saves: a new one that fails takes none away; a free place is used; the newest is the one that is there */
    for (int i = 0; i < 3; i++) quick(100 + i);
    quicks(102, 101, 100); assert(ps3_savedata_quick_count() == count + 3);
    must_fail = 1; fail_early = 1; quick(103); fail_early = 0; quicks(102, 101, 100); assert(ps3_savedata_quick_count() == count + 3);
    fail_write = 1; quick(103); fail_write = 0; must_fail = 0; quicks(102, 101, 100);
    quick(103); quicks(103, 102, 101); snprintf(p, sizeof p, "%s/BCES01143_INF2_QUICKOLD", root); assert(!dir_exists(p));
    savedata_delete_dir(PRE "90001"); quick(104); quicks(104, 103, 101);
    savedata_delete_dir(PRE "90000"); assert(ps3_savedata_exists(PRE "90000")); ps3_savedata_direct(0, PRE "90000");
    cellSaveDataListLoad2(0, G(SETLIST), G(SETBUF), G(0x700), G(0xA00), G(0xB00), 0, 0); { int xp; memcpy(&xp, vm_base + STATEBUF, 4); assert(xp == 103); }
    quick(105); quicks(105, 103, 101);
#ifdef _WIN32
    { char f[1000]; snprintf(f, sizeof f, "%s/" PRE "90001/STATE", root); FILE* o = fopen(f, "rb"); quick(106); fclose(o); quicks(106, 103, 101); }   /* one that is held open: over the newest, the others stay */
    quick(107); quicks(107, 106, 103);
#endif
    /* a mission's copy that failed is made by the next autosave */
    ps3_savedata_new_game(); snprintf(p, sizeof p, "%s/BCES01143_INF2_COPY", root); ensure_dirs(p);
    { char n[900]; const u32 was = enumerate_save_dirs("BCES01143_INF2_MISSION_", NULL, 0); int last = 0; for (int i = 1; i < 60; i++) { snprintf(n, sizeof n, "BCES01143_INF2_MISSION_%d", i); if (has_file(n, "STATE")) last = i; }
      snprintf(n, sizeof n, "%s/BCES01143_INF2_MISSION_%d", root, last + 1); FILE* o = fopen(n, "wb"); assert(o); fclose(o);
      game_saves(0, "(Autosave) 7. Seventh", 700); assert(enumerate_save_dirs("BCES01143_INF2_MISSION_", NULL, 0) == was); remove(n);
      game_saves(0, "(Autosave) 7. Seventh", 701); assert(enumerate_save_dirs("BCES01143_INF2_MISSION_", NULL, 0) == was + 1); game_saves(0, "(Autosave) 7. Seventh", 702); assert(enumerate_save_dirs("BCES01143_INF2_MISSION_", NULL, 0) == was + 1); }
    /* locked: also where no dialog can ask */
    game_saves(4, "4. Fourth", 400); snprintf(p, sizeof p, "%s/" PRE "4", root); side_read(p, &sd); sd.lock = 1; side_write(p, &sd); assert(save_locked(PRE "4") && !save_locked(PRE "0"));
    /* a PARAM.SFO with any numbers in it */
    { unsigned char b[600]; CellSaveDataSystemFileParam sp; for (unsigned i = 0; i < 4000; i++) { for (unsigned k = 0; k < sizeof b; k++) b[k] = (unsigned char)((i * 2654435761u + k * 40503u) >> (i % 13 + 3) ^ (k % 5 ? 0 : 0xFF));
        memcpy(b, "\0PSF", 4); psf_le32(b + 8, 100); psf_le32(b + 12, i % 3 ? 200 : 0xFFFFFF00u); psf_le32(b + 16, 5); for (int e = 0; e < 5; e++) { unsigned char* x = b + 20 + 16 * e; psf_le16(x, 0); if (i % 2) psf_le32(x + 4, 0xFFFFFFF0u + (i & 15)); } memcpy(b + 100, "TITLE", 6);
        side_put(p, "PARAM.SFO", b, sizeof b); read_param_sfo(p, &sp); } }
    savedata_delete_dir(PRE "4");
    /* the ten newest are 1..9 and a higher one, the autosave is older than all: Continue takes the newest, whatever its number */
    { CellSaveDataDirList d[10]; memset(d, 0, sizeof d); snprintf(d[0].dirName, 32, PRE "90000"); for (int i = 1; i < 10; i++) snprintf(d[i].dirName, 32, PRE "%d", i);
      char (*t)[32] = slots_told(d, 10); assert(t && !strcmp(t[0], PRE "0")); char n[64]; strcpy(n, t[0]); slots_untold(t, d, 10, n); assert(!strcmp(n, PRE "90000")); free(t);
      snprintf(d[9].dirName, 32, PRE "0"); t = slots_told(d, 10); assert(t && !strcmp(t[0], PRE "9") && !strcmp(t[9], PRE "0")); free(t); }
    assert(!ps3_savedata_busy()); fprintf(stderr, "accidents: all right\n");
}
static void player(int action, int at, const char* text) { then[then_n].action = action; then[then_n].index = at; snprintf(then[then_n].text, sizeof then->text, "%s", text ? text : ""); then_n++; }
static int listed(int save) { then_i = 0; cellSaveDataListLoad2(0, G(SETLIST), G(SETBUF), G(0x700), G(0xA00), G(0xB00), 0, 0); (void)save; then_n = then_i = 0; return shown_n; }
static int missions(void) { int n = 0; for (int i = 0; i < shown_n; i++) n += shown[i].side.kind == PS3_SAVEKIND_MISSION; return n; }
static void saves_test(const char* folder)
{
    snprintf(root, sizeof root, "%s/pc", folder); snprintf(s_save_root, sizeof s_save_root, "%s", root);
    vm_write32(SETBUF + 4, 8); g_ps3_savedlg.show = show; picked_action = PS3_SAVEDLG_CANCEL; picked_at = 0;
    ps3_save_side sd; char p[900]; double t; int part; memset(&s_run, 0, sizeof s_run);
#define SIDE(n) (snprintf(p, sizeof p, "%s/%s", root, n), side_read(p, &sd))

    /* a new game: the autosave of mission 1, a second one in it, then mission 2 */
    t_played = 60; t_pic = 'a'; game_saves(0, "(Autosave) 1. First", 10);
    SIDE(PRE "0"); assert(sd.play == 60 && !sd.play_part && sd.run[0] && !sd.name[0] && has_file(PRE "0", "PC.JPG"));
    assert(has_file("BCES01143_INF2_MISSION_1", "STATE") && has_file("BCES01143_INF2_MISSION_1", "PC.JPG"));
    t_played = 90; game_saves(0, "(Autosave) 1. First", 20); assert(!has_file("BCES01143_INF2_MISSION_2", "STATE"));
    t_played = 200; game_saves(0, "(Autosave) 2. Second", 30); assert(has_file("BCES01143_INF2_MISSION_2", "STATE"));
    char first_run[20]; SIDE("BCES01143_INF2_MISSION_2"); assert(sd.play == 200); strcpy(first_run, sd.run);
    t_pic = 0; t_played = 210; game_saves(0, "(Autosave) 2. Second", 31); assert(!has_file(PRE "0", "PC.JPG"));   /* no picture is better than the old one */

    /* the list: the autosave and two missions, the newest first; the names without "(Autosave)" */
    assert(listed(0) == 3 && missions() == 2 && !strcmp(shown[1].dir, "BCES01143_INF2_MISSION_2") && !strcmp(shown[1].subtitle, "2. Second"));
    assert(!strcmp(shown[0].subtitle, "2. Second") && shown[0].side.kind == PS3_SAVEKIND_AUTO);
    /* keep the first mission as a save of his own, name it, a note, a favourite, locked; then it is loaded: the time goes on from there */
    player(PS3_SAVEDLG_COPY, 2, NULL); player(PS3_SAVEDLG_NAME, 2, "Any% \xC3\xA9\nx"); player(PS3_SAVEDLG_NOTE, 2, "good start"); player(PS3_SAVEDLG_FAV, 2, NULL); player(PS3_SAVEDLG_LOCK, 2, NULL);
    listed(0); SIDE(PRE "1"); assert(!strcmp(sd.name, "Any% \xC3\xA9 x") && !strcmp(sd.note, "good start") && sd.fav && sd.lock && sd.play == 60 && !strcmp(sd.run, first_run));
    { char a[900], b[900]; snprintf(a, sizeof a, "%s/BCES01143_INF2_MISSION_1", root); snprintf(b, sizeof b, "%s/" PRE "1", root); assert(save_mtime(a) == save_mtime(b)); }   /* as old as what it is made from */
    t_played = 1000; player(PS3_SAVEDLG_PICK, 3, NULL); listed(0);
    assert(!strcmp(told_stat, PRE "9") && !stat_new);                                  /* a mission's save has a name the game can read */
    assert(ps3_savedata_played(&t, &part) && t == 60 && !part); t_played = 1100;
    game_saves(0, "(Autosave) 1. First", 21); SIDE(PRE "0"); assert(sd.play == 160 && !strcmp(sd.run, first_run) && !has_file("BCES01143_INF2_MISSION_3", "STATE"));
    assert(has_file(PRE "0", "PC.JPG"));                                               /* no new picture yet: the one of the save he loaded */
    t_pic = 'b'; game_saves(0, "(Autosave) 1. First", 21); t_pic = 0; game_saves(0, "(Autosave) 1. First", 21); assert(!has_file(PRE "0", "PC.JPG"));   /* only until the first new one */
      /* that mission of that playthrough is there */

    /* a save from before all this: the game's own count is the start, "at least" */
    side_path(p, sizeof p, root, PRE "1/" SIDE_INI); { char keep[1100]; snprintf(keep, sizeof keep, "%s.k", p); assert(rename(p, keep) == 0); t_game = 7200.0f;
      side_loaded(PRE "1", (snprintf(p, sizeof p, "%s/" PRE "1", root), p)); assert(ps3_savedata_played(&t, &part) && t == 7200 && part); t_game = 0.0f;
      side_path(p, sizeof p, root, PRE "1/" SIDE_INI); assert(rename(keep, p) == 0); side_loaded(PRE "0", (snprintf(p, sizeof p, "%s/" PRE "0", root), p)); }
    /* over a save with a name: the name stays, the rest is new */
    game_saves(1, "3. Third", 40); SIDE(PRE "1"); assert(!strcmp(sd.name, "Any% \xC3\xA9 x") && sd.lock && sd.play == 160);
    /* he starts over without a word (less XP than before): another playthrough, "at least" */
    t_played = 1200; game_saves(0, "(Autosave) 1. First", 5); SIDE(PRE "0"); assert(sd.play == 0 && sd.play_part && strcmp(sd.run, first_run) && has_file("BCES01143_INF2_MISSION_3", "STATE"));
    ps3_savedata_new_game(); t_played = 1230; game_saves(0, "(Autosave) 1. First", 6); SIDE(PRE "0"); assert(sd.play == 30 && !sd.play_part && !has_file(PRE "0", "PC.JPG"));

    /* quick saves: the game means its autosave, it goes to the quick folder; three are kept; nobody is asked on a load */
    for (int i = 0; i < 5; i++) { ps3_savedata_direct(1, PRE "90000"); game_saves(0, "1. First", 100 + i); }
    assert(has_file(PRE "90000", "STATE") && has_file(PRE "90002", "STATE") && !has_file(PRE "90003", "STATE") && ps3_savedata_exists(PRE "90000") && !ps3_savedata_exists(PRE "90003"));
    snprintf(p, sizeof p, "%s/" PRE "90000", root); assert(state_xp(p) == 104); snprintf(p, sizeof p, "%s/" PRE "90002", root); assert(state_xp(p) == 102);
    shown_n = -1; ps3_savedata_direct(0, PRE "90001"); assert(cellSaveDataListLoad2(0, G(SETLIST), G(SETBUF), G(0x700), G(0xA00), G(0xB00), 0, 0) == CELL_OK && shown_n == -1);
    { int xp; memcpy(&xp, vm_base + STATEBUF, 4); assert(xp == 103); }
    ps3_savedata_direct(0, PRE "90001"); assert(cellSaveDataListAutoLoad(0, 0, G(SETLIST), G(SETBUF), G(0x800), G(0xA00), G(0xB00), 0, 0) == CELL_OK);
    ps3_savedata_direct(0, PRE "90001"); ps3_savedata_direct(0, NULL); listed(0); assert(shown_n > 0);       /* taken back */
    cellSaveDataListSave2(0, G(SETLIST), G(SETBUF), G(0x700), G(0xA00), G(0xB00), 0, 0);                    /* saving: no autosave, no quick save, no mission */
    for (int i = 0; i < shown_n; i++) assert(shown[i].side.kind == PS3_SAVEKIND_OWN);

    /* what more there is to a save, and files that anybody may have changed */
    unsigned char* j; unsigned n; pc_save_info in; assert(side_more(PRE "90000", &j, &n, &in) && in.ok && in.xp_total == 104); free(j);
    assert(!side_more("../x", &j, &n, &in) && !j && !in.ok);
    char big[3000]; memset(big, 0xC3, sizeof big); memcpy(big, "name=", 5); side_put(p, SIDE_INI, big, sizeof big); side_read(p, &sd); assert(strlen(sd.name) < sizeof sd.name);
    side_put(p, SIDE_INI, "played=nan\nplayed\n=\nlocked=7", 28); side_read(p, &sd); assert(sd.play < 0 && !sd.lock);
    char ln[5]; side_line(ln, sizeof ln, "abc\xC3\xA9"); assert(!strcmp(ln, "abc")); side_line(ln, sizeof ln, "ab\xC3\xA9"); assert(!strcmp(ln, "ab\xC3\xA9"));
    /* a copy that is cut short is no save: nothing of it stands under a save's name, and what an earlier one left does not matter */
    { char w[900], f[1100]; const u32 was = enumerate_save_dirs(PRE, NULL, 0);
      snprintf(p, sizeof p, "%s/" PRE "90001/STATE", root); snprintf(f, sizeof f, "%s.away", p); assert(rename(p, f) == 0);
      assert(!side_copy(PRE "90001", PRE "50") && enumerate_save_dirs(PRE, NULL, 0) == was && !has_file(PRE "50", "PARAM.SFO")); assert(rename(f, p) == 0);
      snprintf(w, sizeof w, "%s/BCES01143_INF2_COPY", root); ensure_dirs(w); side_put(w, "STATE", "half", 4);
      assert(side_copy(PRE "90001", PRE "50") && has_file(PRE "50", "STATE") && !dir_exists(w)); snprintf(w, sizeof w, "%s/" PRE "50", root); assert(state_xp(w) == 103);
      assert(!side_copy(PRE "90002", PRE "50") && state_xp(w) == 103);                                  /* never onto another one */
      /* a folder with a STATE and no PARAM.SFO (an older port's copy, a save that the power cut): last, "Continue" never prefers it; an empty one is not there */
      snprintf(w, sizeof w, "%s/" PRE "60", root); ensure_dirs(w); side_put(w, "STATE", "half", 4); snprintf(w, sizeof w, "%s/" PRE "61", root); ensure_dirs(w);
      CellSaveDataDirList d[64]; const u32 n = enumerate_save_dirs_sorted(SETLIST, PRE, d, 64);
      assert(n == was + 2 && !strcmp(d[n - 1].dirName, PRE "60")); for (u32 i = 0; i < n; i++) assert(strcmp(d[i].dirName, PRE "61"));
      char name[64]; slots_free_name(SETLIST, name); assert(strcmp(name, PRE "60") && strcmp(name, PRE "61") && strcmp(name, PRE "50")); }
    fprintf(stderr, "saves: all right\n");
}

int main(int argc, char** argv)
{
    assert(argc == 2); snprintf(root, sizeof root, "%s", argv[1]); snprintf(s_save_root, sizeof s_save_root, "%s", root);
    ppu_vm_size = 0x2800000; vm_base = calloc(1, ppu_vm_size);
    g_ps3_guest_caller = guest; g_ps3_savedlg.show = show;
    put(PREFIX, PRE); vm_write32(SETLIST + 8, PREFIX);
    vm_write32(SETBUF, 10); vm_write32(SETBUF + 4, 1); vm_write32(SETBUF + 32, 480); vm_write32(SETBUF + 36, BUF);

    /* nothing saved: a new save, in folder 1 */
    picked_action = PS3_SAVEDLG_PICK; picked_at = 0; list(1);
    assert(shown_n == 1 && shown[0].is_new && !strcmp(shown[0].dir, PRE "1") && !strcmp(told_stat, PRE "1") && stat_new == 1);
    /* the console's ten: nine and the autosave. The game offers no new one, the list does */
    for (int k = 0; k <= 9; k++) make(k, 1000 - k);
    list(1);
    assert(shown_n == 10 && shown[0].is_new && !strcmp(shown[0].dir, PRE "10") && !strcmp(told_stat, PRE "9") && stat_new == 1);
    assert(find(PRE "0") < 0 && !strcmp(shown[1].dir, PRE "9") && shown[1].bytes == 109 + 32768 + 5000 && !shown[0].bytes);
    /* 40 saves, the newest is 25 */
    for (int k = 10; k <= 40; k++) make(k, k == 25 ? 1 : 900 - k);
    list(1); assert(shown_n == 41 && !strcmp(shown[0].dir, PRE "41") && !strcmp(shown[1].dir, PRE "25"));
    picked_at = -1; list(0);     /* loading: the autosave too, the oldest here */
    assert(shown_n == 41 && !strcmp(shown[40].dir, PRE "0") && !strcmp(told_stat, PRE "0") && !stat_new && shown[3].icon == shown[4].icon);
    picked_at = 0; list(0); assert(!strcmp(told_stat, PRE "9") && !stat_new);
    /* Continue: the newest one's folder */
    told_stat[0] = 0; assert(cellSaveDataListAutoLoad(0, 0, G(SETLIST), G(SETBUF), G(0x800), G(0x900), G(0x900), 0, 0) == CELL_OK);
    assert(told_stat[0] && !stat_new);
    { CellSaveDataDirList d[10]; assert(enumerate_save_dirs_sorted(SETLIST, PRE, d, 10) == 41);
      char (*t)[32] = slots_told(d, 10); assert(t);
      for (int i = 0; i < 10; i++) for (int j = 0; j < i; j++) assert(strcmp(t[i], t[j]));
      char n[64]; strcpy(n, t[0]); slots_untold(t, d, 10, n); assert(!strcmp(n, PRE "25")); free(t); }
    /* deleting one frees its number */
    picked_action = PS3_SAVEDLG_DELETE; picked_at = 1; list(1);
    assert(find(PRE "25") < 0 && shown_n == 40);
    picked_action = PS3_SAVEDLG_PICK; picked_at = 0; list(1); assert(!strcmp(shown[0].dir, PRE "25") && stat_new);
    /* no dialog: never an old folder for a new save */
    g_ps3_savedlg.show = NULL; char sel[64]; int c; CellSaveDataDirList d[10]; const u32 n = enumerate_save_dirs_sorted(SETLIST, PRE, d, 10);
    dispatch_func_select(0x700, d, n < 10 ? n : 10, SETLIST, SETBUF, 1, 0, "t", sel, &c); assert(strstr(sel, PRE));
    int stem; assert(slot_number(PRE "07", &stem) < 0 && slot_number(PRE "7x", &stem) < 0 && slot_number(PRE, &stem) < 0 && slot_number("BLUS00001_SAVE12", &stem) < 0 && slot_number(PRE "123456", &stem) < 0 && slot_number(PRE "99999", &stem) == 99999);
    fprintf(stderr, "slots: all right\n");
    saves_test(argv[1]);
    accidents();
    return 0;
}
