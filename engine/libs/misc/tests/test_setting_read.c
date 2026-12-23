/* A menu setting read on one thread while another changes it (ps3_settings.h ps3_setting_read): always one of the two values,
 * never a string the C library has freed meanwhile. With "raw" the same with the getenv() it was: shows how it goes wrong.
 *   clang -std=gnu17 -O1 -I engine/include engine/libs/misc/tests/test_setting_read.c -o t.exe && t.exe && t.exe raw */
#include <windows.h>
#include <stdio.h>
#include "ps3emu/ps3_settings.h"

#define NAME "PS3RECOMP_TEST_SETTING"
static const char* const k_val[2] = { "1.5000", "quality-the-other-value-of-24+" };
static volatile LONG s_stop, s_changes;
static DWORD WINAPI menu(void* u)
{
    (void)u;
    for (unsigned i = 0; !s_stop; i++) {
        ps3_setting_apply(NAME, k_val[i & 1u]); s_changes++;
        void* p = malloc(40); if (p) { memset(p, 'x', 40); free(p); }      /* the rest of the game uses the heap too */
    }
    return 0;
}
int main(int argc, char** argv)
{
    const int raw = argc > 1 && !strcmp(argv[1], "raw");
    ps3_setting_apply(NAME, k_val[0]);
    HANDLE t = CreateThread(NULL, 0, menu, NULL, 0, NULL);
    unsigned long long n = 0, bad = 0;
    const ULONGLONG t0 = GetTickCount64();
    while (GetTickCount64() - t0 < 1500) {
        char b[64], c[64];
        const char* e = raw ? getenv(NAME) : ps3_setting_read(NAME, b, sizeof b);
        size_t i = 0; if (e) for (; i < sizeof c - 1 && e[i]; i++) c[i] = e[i];      /* read as a parser reads: byte by byte */
        c[i] = 0; n++;
        if (!e || (strcmp(c, k_val[0]) && strcmp(c, k_val[1]))) bad++;
    }
    s_stop = 1; WaitForSingleObject(t, INFINITE);
    int fail = !raw && bad;
    { char b[4]; ps3_setting_apply(NAME, "12345"); const char* e = ps3_setting_read(NAME, b, sizeof b); fail |= !e || strcmp(e, "123"); }   /* cut, not overrun */
    { char b[4]; ps3_setting_apply(NAME, ""); fail |= ps3_setting_read(NAME, b, sizeof b) != NULL; }                                     /* unset */
    printf("%s: %llu reads during %ld changes, %llu of them neither value\n%s\n", raw ? "getenv" : "ps3_setting_read", n, s_changes, bad, fail ? "FAILED" : "ok");
    return fail;
}
