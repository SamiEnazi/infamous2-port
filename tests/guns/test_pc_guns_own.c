/* test_pc_guns_own.c -- what Cole owns and has chosen, without the game (engine/libs/game/pc_guns_own.c): the words, the list, locked
 * ones, a file for every save slot, a file that is broken or was cut short.
 *   gcc -O1 -Wall -Wextra -o work/tmp/test_own.exe tests/guns/test_pc_guns_own.c && work/tmp/test_own.exe assets/guns work/tmp/own_test */
#define PC_GUNS_OWN_TEST
#include <stddef.h>
static int s_ar;                                         /* 1 = the game is in Arabic: the names have a word, "Coming soon." has none, a line too long for its place */
static int ps3_lang_arabic(void) { return s_ar; }
static int ps3_lang_words(const char* en, char* out, size_t cap);
#include "../../engine/libs/game/pc_guns_own.c"
static int ps3_lang_words(const char* en, char* out, size_t cap)
{
    if (!strcmp(en, "Zap")) { snprintf(out, cap, "%s", "\xd8\xb5\xd8\xb9\xd9\x82\xd8\xa9"); return 1; }
    if (!strncmp(en, "Bounces", 7)) { memset(out, 'x', cap - 1); out[cap - 1] = 0; return 1; }
    return 0;
}
static int s_w, s_b, s_bad, s_n;
int  pc_guns_on(void) { return 1; }
void pc_guns_choose(int w, int b) { if (w >= 0) s_w = w; if (b >= 0) s_b = b; }
void pc_guns_chosen(int* w, int* b) { *w = s_w; *b = s_b; }
#define OK(c, ...) do { s_n++; if (!(c)) { s_bad++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)
static char s_text[4096];
static const char* slurp(const char* p) { FILE* f = fopen(p, "rb"); s_text[0] = 0; if (f) { s_text[fread(s_text, 1, sizeof s_text - 1, f)] = 0; fclose(f); } return s_text; }
static void spew(const char* p, const char* t) { FILE* f = fopen(p, "wb"); if (f) { fputs(t, f); fclose(f); } }

static const char* s_where;
static int there(const char* d) { return s_where && !strcmp(d, s_where); }
int main(int c, char** v)
{
    { char w[200];
      s_where = "C:\\x\\guns"; words_find("C:\\x\\", w, sizeof w, there); OK(!strcmp(w, s_where), "his own folder: %s", w);
      s_where = "C:\\x\\assets/guns"; words_find("C:\\x\\", w, sizeof w, there); OK(!strcmp(w, s_where), "the shipped ones: %s", w);
      s_where = "C:\\a\\../../../assets/guns"; words_find("C:\\a\\", w, sizeof w, there); OK(!strcmp(w, s_where), "a build folder: %s", w);
      s_where = "C:\\a\\../../../../assets/guns"; words_find("C:\\a\\", w, sizeof w, there); OK(!strcmp(w, s_where), "four up: %s", w);
      s_where = 0; words_find("C:\\a\\", w, sizeof w, there); OK(!strcmp(w, "C:\\a\\guns"), "nowhere: %s", w); }

    if (c < 3) return 2;
    char words[600], root[600], a[700], b[700];
    MKDIR(v[2]); snprintf(words, sizeof words, "%s/words", v[2]); MKDIR(words);
    /* the shipped words, every one of them ready; here three of the guns are still to come */
    for (int k = 0; k < N_KIND; k++) for (int i = 0; i < kCount[k]; i++) {
        snprintf(a, sizeof a, "%s/%s.txt", v[1], key_of(k, i)); snprintf(b, sizeof b, "%s/%s.txt", words, key_of(k, i)); slurp(a); OK(strstr(s_text, "\n#: ready  = 1"), "%s is not ready", key_of(k, i));
        if (k == PC_OWN_GUNS && i >= PC_GUN_M16HZ) { char* r = strstr(s_text, "\n#: ready  = 1"); if (r) strcpy(r, "\n#: ready  = 0\n#: locked = Coming soon.\n"); }
        spew(b, s_text); }
    snprintf(root, sizeof root, "%s/dev_hdd0/home/00000001/savedata", v[2]);
    snprintf(a, sizeof a, "%s/guns/SLOT_1.txt", v[2]); snprintf(b, sizeof b, "%s/guns/SLOT_2.txt", v[2]);
    remove(a); remove(b);
    turn(words, 1);
    int l[PC_OWN_MAX]; pc_guns_words w;
    OK(pc_guns_own_list(PC_OWN_GUNS, l) == 5 && l[0] == PC_GUN_AMP && l[1] == PC_GUN_SHORT_FUSE && l[2] == PC_GUN_M16HZ && l[3] == PC_GUN_COLERAY && l[4] == PC_GUN_BOLTACTION, "the guns' order");
    OK(pc_guns_own_list(PC_OWN_BULLETS, l) == 3 && l[0] == PC_BULLET_ZAP && l[1] == PC_BULLET_PINBALL && l[2] == PC_BULLET_TRIPWIRE, "the bullets' order");
    for (int k = 0; k < N_KIND; k++) for (int i = 0; i < kCount[k]; i++) OK(pc_guns_own_words(k, i, &w) && w.name[0] && w.line[0] && (w.ready || w.locked[0]) && strlen(w.line) < 110, "words of %s", key_of(k, i));
    OK(pc_guns_own_words(PC_OWN_GUNS, PC_GUN_SHORT_FUSE, &w) && !strcmp(w.name, "Short Fuse"), "name '%s'", w.name);
    OK(pc_guns_own_has(PC_OWN_GUNS, PC_GUN_SHORT_FUSE) && !pc_guns_own_has(PC_OWN_GUNS, PC_GUN_M16HZ), "what is ready is owned");
    OK(!pc_guns_own_words(PC_OWN_GUNS, 99, &w) && !pc_guns_own_words(7, 0, &w) && !pc_guns_own_has(PC_OWN_GUNS, -1), "bounds");

    /* choosing; a locked one is not chosen; each gun keeps its bullet */
    pc_guns_own_choose(PC_GUN_M16HZ, -1); OK(s_w == PC_GUN_AMP, "a locked gun was chosen");
    pc_guns_own_choose(PC_GUN_SHORT_FUSE, PC_BULLET_PINBALL); OK(s_w == PC_GUN_SHORT_FUSE && s_b == PC_BULLET_PINBALL, "%d %d", s_w, s_b);
    pc_guns_own_choose(PC_GUN_AMP, -1); pc_guns_own_choose(PC_GUN_SHORT_FUSE, -1); OK(s_b == PC_BULLET_PINBALL, "the gun forgot its bullet");
    OK(pc_guns_own_next(PC_OWN_BULLETS, 1) == PC_BULLET_TRIPWIRE && pc_guns_own_next(PC_OWN_BULLETS, 1) == PC_BULLET_ZAP && pc_guns_own_next(PC_OWN_BULLETS, -1) == PC_BULLET_TRIPWIRE, "next bullet");
    OK(pc_guns_own_next(PC_OWN_GUNS, 1) == PC_GUN_AMP && pc_guns_own_next(PC_OWN_GUNS, 1) == PC_GUN_SHORT_FUSE, "next gun leaves the locked ones out");
    turn(words, 0); OK(!*slurp(a), "written without a slot");

    /* the slots */
    pc_guns_own_slot(root, "SLOT_1", 1); turn(words, 0);
    OK(strstr(slurp(a), "gun = short_fuse") && strstr(s_text, "bullet short_fuse = tripwire") && strstr(s_text, "end\n"), "slot 1: %s", s_text);
    pc_guns_own_slot(root, "SLOT_2", 0); turn(words, 0);
    OK(s_w == PC_GUN_AMP, "another slot without a file starts as the game is"); OK(!*slurp(b), "a slot that is only loaded gets no file");
    pc_guns_own_choose(PC_GUN_SHORT_FUSE, PC_BULLET_ZAP); turn(words, 0); OK(strstr(slurp(b), "bullet short_fuse = zap") != 0, "slot 2: %s", s_text);
    pc_guns_own_slot(root, "SLOT_1", 0); turn(words, 0); OK(s_w == PC_GUN_SHORT_FUSE && s_b == PC_BULLET_TRIPWIRE, "slot 1 again: %d %d", s_w, s_b);
    s_b = PC_BULLET_PINBALL; turn(words, 0); OK(strstr(slurp(a), "bullet short_fuse = pinball") != 0, "a key's choice is kept: %s", s_text);

    /* broken files: as if there were none; and the old file stays when the new one is cut short */
    spew(a, "gun = short_fuse\nbullet short_fuse = pin"); pc_guns_own_slot(root, "SLOT_2", 0); pc_guns_own_slot(root, "SLOT_1", 0); turn(words, 0); OK(s_w == PC_GUN_AMP, "half a file was believed");
    spew(a, "gun = m16hz\nbullet short_fuse = nonsense\nhas nothing\n\xff\xfe\nend\n"); pc_guns_own_slot(root, "SLOT_2", 0); pc_guns_own_slot(root, "SLOT_1", 0); turn(words, 0); OK(s_w == PC_GUN_AMP, "a locked gun out of a file");
    pc_guns_own_slot(root, "../../evil", 1); OK(!strchr(g.ev[0].slot, '.') && !strchr(g.ev[0].slot, '/'), "slot '%s'", g.ev[0].slot); g.n_ev = 0;
    for (int i = 0; i < 40; i++) pc_guns_own_slot(root, i & 1 ? "SLOT_1" : "SLOT_2", 0);
    OK(g.n_ev == EV_MAX, "%d", g.n_ev); turn(words, 0); OK(!strcmp(g.slot, "SLOT_1"), "%s", g.slot);

    /* only what the file says */
    s_all = 0; pc_guns_own_choose(PC_GUN_AMP, -1);
    OK(!pc_guns_own_has(PC_OWN_GUNS, PC_GUN_SHORT_FUSE) && pc_guns_own_has(PC_OWN_GUNS, PC_GUN_AMP) && pc_guns_own_next(PC_OWN_GUNS, 1) == -1, "owned without being given");
    pc_guns_own_give(PC_OWN_GUNS, PC_GUN_SHORT_FUSE); pc_guns_own_give(PC_OWN_GUNS, 77); turn(words, 0);
    OK(pc_guns_own_has(PC_OWN_GUNS, PC_GUN_SHORT_FUSE) && strstr(slurp(a), "has short_fuse") != 0, "%s", s_text);
    pc_guns_own_slot(root, "SLOT_2", 0); turn(words, 0); OK(!pc_guns_own_has(PC_OWN_GUNS, PC_GUN_SHORT_FUSE), "what one slot has, another has too");
    pc_guns_own_slot(root, "SLOT_1", 0); turn(words, 0); OK(pc_guns_own_has(PC_OWN_GUNS, PC_GUN_SHORT_FUSE), "forgotten");
    /* F8 and F9 are the page's own next one: what he holds is what the page marks */
    s_all = 1; pc_guns_own_choose(PC_GUN_AMP, -1); char t8[80];
    for (int i = 0; i < 9; i++) {
        pc_guns_key(i % 3 == 2, t8, sizeof t8); int g8, b8; pc_guns_own_chosen(&g8, &b8);
        OK(g8 == s_w && b8 == s_b && t8[0], "the key gives %d,%d, the page marks %d,%d (%s)", s_w, s_b, g8, b8, t8);
    }
    pc_guns_own_choose(PC_GUN_AMP, -1); pc_guns_key(0, t8, sizeof t8); OK(s_w != PC_GUN_AMP, "F8 stays at the AMP");
    pc_guns_key(0, t8, 5); OK(strlen(t8) < 5, "more text than room");
    /* who never picked a gun is known, and so is who did, also after he went back to the AMP; the first builds' name for the gun counts */
    spew(b, "gun = amp\nend\n"); pc_guns_own_slot(root, "SLOT_2", 0); turn(words, 0); OK(!pc_guns_own_used() && s_w == PC_GUN_AMP, "used without a gun");
    pc_guns_own_choose(PC_GUN_SHORT_FUSE, -1); pc_guns_own_choose(PC_GUN_AMP, -1); turn(words, 0); OK(pc_guns_own_used() && strstr(slurp(b), "gun = amp") && strstr(s_text, "\nused\nend\n"), "%s", s_text);
    spew(a, "gun = amp\nend\n"); pc_guns_own_slot(root, "SLOT_1", 0); turn(words, 0); OK(!pc_guns_own_used(), "the other slot's");
    pc_guns_own_slot(root, "SLOT_2", 0); turn(words, 0); OK(pc_guns_own_used() && s_w == PC_GUN_AMP, "forgotten after a load");
    spew(a, "gun = glock\nbullet glock = pinball\nhas glock\nend\n"); pc_guns_own_slot(root, "SLOT_1", 0); turn(words, 0); OK(s_w == PC_GUN_SHORT_FUSE && s_b == PC_BULLET_PINBALL && pc_guns_own_used(), "the old name: %d %d", s_w, s_b);
    /* the game in Arabic: a word of the list, one that is not in it, one with no room for it; and English again */
    s_ar = 1; words_look(words, 1);
    OK(pc_guns_own_words(PC_OWN_BULLETS, PC_BULLET_ZAP, &w) && !strcmp(w.name, "\xd8\xb5\xd8\xb9\xd9\x82\xd8\xa9") && !strncmp(w.line, "Flies", 5), "'%s' '%s'", w.name, w.line);
    OK(pc_guns_own_words(PC_OWN_BULLETS, PC_BULLET_PINBALL, &w) && !strncmp(w.line, "Bounces", 7), "'%s'", w.line);
    OK(pc_guns_own_words(PC_OWN_GUNS, PC_GUN_M16HZ, &w) && !strcmp(w.locked, "Coming soon.") && !w.ready && w.order == 2, "'%s'", w.locked);
    s_ar = 0; words_look(words, 1); OK(pc_guns_own_words(PC_OWN_BULLETS, PC_BULLET_ZAP, &w) && !strcmp(w.name, "Zap"), "'%s'", w.name);
    printf("%d checks, %d bad\n", s_n, s_bad);
    return s_bad != 0;
}
