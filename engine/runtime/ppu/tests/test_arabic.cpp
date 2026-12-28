/* The Arabic generator (ppu_fs_arabic.h) without the game: makes the files from a copy of the player's own and writes them out.
 *   test_arabic <game.pak> <lang_english.xpps> <out.xpps> [<english_text.psarc> <out.psarc>] ...
 * work/maps/arabic/scripts/make_lang.py `build` gives the same bytes from the same input (compare the files), `check` reads them.
 *   test_arabic --ready [<file the game would open>] ...      as in the port: finds the game's files itself (PS3_VFS_ROOT,
 *                                                             PS3_HDD0_ROOT, PS3_TITLE_ID; packed or unpacked), PS3_ARABIC_DIR
 * With a cut or damaged input it has to say why and end, never crash: --damage <n> tries n damaged copies of the game's language
 * file, --damage-pack <n> <game.pak> n damaged copies of our pack (all have to be refused).
 * Built like test_game_mods.cpp. */
#define ARABIC_TEST 1
#include "../../platform/win32_dirent.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <algorithm>
#include <chrono>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Weverything"
#endif
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include "../../../libs/codec/stb_image.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
extern "C" const char* ppu_vfs_root = ".";
extern "C" void ps3_host_restart(const char*) {}
extern "C" void amp_aim_set_pose_file(const char*) {}
extern "C" void ps3_sysutil_host_language(char* out, size_t n) { if (n) *out = 0; }
#include "../ppu_fs_lang.h"
#include "../ppu_fs_mods.h"
extern "C" {
uint8_t* vm_base = nullptr; void (*g_vm_host_io_hook)(uint32_t, uint32_t, int) = nullptr;
void (*g_ps3_frame_point)(void) = nullptr; volatile uint32_t g_rsx_pcr_mesh_gen = 0;
void pc_city_src_bytes(uint32_t, uint32_t) {}
void cellGcm_ref_on_sleep(void) {}
uint32_t cellGcm_ea_to_io(uint32_t) { return 0xFFFFFFFFu; }
}
#include "../ppu_fs_arabic.h"
static std::string lang_ar_make(void) { return std::string(); }
static std::string lang_ar_text(const char*) { return std::string(); }
static bool lang_ar_have(void) { return false; }

int main(int n, char** a)
{
    int damage = 0;
    if (n > 1 && !strcmp(a[1], "--ready")) {
        if (const char* r = getenv("PS3_VFS_ROOT")) ppu_vfs_root = r;
        const std::string d = arab::ready();
        printf("folder: '%s'\n", d.c_str());
        for (int i = 2; i < n; i++) printf("%s -> '%s'\n", a[i], arab::text_file(a[i]).c_str());
        return d.empty();
    }
    if (n > 3 && !strcmp(a[1], "--damage-pack")) {          /* every kind of damage to our own pack: all have to be refused */
        gmods::Bytes f; if (!gmods::read_all(a[3], f) || arab::pak_fault(f)) { puts("the pack itself is not whole"); return 2; }
        uint32_t r = 2463534242u; int bad = 0; const int all = atoi(a[2]);
        auto rnd = [&]() { r ^= r << 13; r ^= r >> 17; r ^= r << 5; return r; };
        for (int i = 0; i < all; i++) {
            gmods::Bytes b = f; const size_t at = rnd() % b.size();
            switch (i % 5) {
            case 0: b[at] ^= (uint8_t)(1u << (rnd() % 8)); break;                                                      /* one bit */
            case 1: b[at] = (uint8_t)(b[at] + 1 + rnd() % 255); break;                                                 /* one byte */
            case 2: b.resize(at); break;                                                                               /* cut off */
            case 3: b.push_back((uint8_t)rnd()); break;                                                                /* a byte too many */
            default: { const size_t k = at / 512 * 512; size_t e = k + 512; if (e > b.size()) e = b.size(); memset(&b[k], 0, e - k); }   /* a lost sector */
            }
            arab::PakData P;
            try { arab::read_pak(b, P); printf("ACCEPTED: copy %d, kind %d, at %zu\n", i, i % 5, at); } catch (const arab::Fail&) { bad++; }
        }
        size_t one = 0, tried = 0;                                     /* and one changed bit at each byte of the file, the sum only */
        for (size_t i = 0; i < f.size(); i++) { f[i] ^= 1; tried++; one += arab::pak_fault(f) != nullptr; f[i] ^= 1; if (i > 4096 && i + 4096 < f.size()) i += 96; }
        printf("%d damaged packs: %d refused; one bit changed at %zu places: %zu refused\n", all, bad, tried, one);
        return bad != all || one != tried;
    }
    if (n > 2 && !strcmp(a[1], "--damage")) { damage = atoi(a[2]); a += 2; n -= 2; }
    if (n < 4) { puts("test_arabic [--damage <n>] <game.pak> <lang_english.xpps> <out.xpps> [<english_text.psarc> <out.psarc>] ..."); return 2; }
    gmods::Bytes f, en; arab::PakData P; int used = 0;
    try {
        if (!gmods::read_all(a[1], f) || !gmods::read_all(a[2], en)) { puts("cannot read the input"); return 2; }
        arab::read_pak(f, P);
        const uint64_t t0 = arab::ms_now();
        std::string tro;
        const gmods::Bytes x = arab::make_xpps(en, P, used, &tro);
        printf("%s: %zu bytes, %d texts, %d lines of trophies, %llu ms\n", a[3], x.size(), used, (int)std::count(tro.begin(), tro.end(), '\n'), (unsigned long long)(arab::ms_now() - t0));
        if (!gmods::write_all(a[3], x)) return 2;
        for (int i = 4; i + 1 < n; i += 2) {
            used = 0; const uint64_t t1 = arab::ms_now();
            const gmods::Bytes p = arab::make_psarc(a[i], P, used);
            printf("%s: %zu bytes, %d lines, %llu ms\n", a[i + 1], p.size(), used, (unsigned long long)(arab::ms_now() - t1));
            if (!gmods::write_all(a[i + 1], p)) return 2;
        }
    } catch (const arab::Fail& e) { printf("FAILED: %s\n", e.why.c_str()); return 1; }
    uint32_t r = 12345; int said = 0, made = 0;
    auto rnd = [&]() { r ^= r << 13; r ^= r >> 17; r ^= r << 5; return r; };
    for (int i = 0; i < damage; i++) {                      /* a few wrong words where the structure is, or a file that ends too early */
        gmods::Bytes b = en;
        if (i % 4 == 0) b.resize(rnd() % b.size());
        else for (int k = 0; k < 6; k++) { const size_t lo = rnd() % 3 ? b.size() - 40000 : 0, at = (lo + rnd() % (lo ? 39990 : 760000)) & ~(size_t)3; const uint32_t v = rnd() % 2 ? rnd() : rnd() % 800000; memcpy(&b[at], &v, 4); }
        try { arab::make_xpps(b, P, used); made++; }
        catch (const arab::Fail&) { said++; }
        catch (const std::exception&) { said++; }
    }
    if (damage) printf("%d damaged copies: %d refused with a reason, %d made, no crash\n", damage, said, made);
    return 0;
}
