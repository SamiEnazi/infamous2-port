/* The game's HDD install without the copy (engine/runtime/ppu/ppu_fs_install.h), on small made-up files.
 *   clang++ -std=c++20 -O1 tests/install_from_disc/test_install.cpp -o <out> && <out> <empty folder> [<folder on another drive>]
 */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <atomic>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
#ifdef _WIN32
#include <direct.h>
typedef struct _stat64 fs_stat_t;
#define FS_STAT(p, st) _stat64((p), (st))
static void put_env(const char* v) { _putenv(v); }
#else
typedef struct stat fs_stat_t;
#define FS_STAT(p, st) stat((p), (st))
static void put_env(const char* v) { putenv((char*)v); }
#endif
namespace fs = std::filesystem;
static std::string g_disc, g_hdd;
static void host_path_mount(char* out, size_t cap, const char* g)
{
    if (!strncmp(g, "/dev_hdd0/", 10)) snprintf(out, cap, "%s/%s", g_hdd.c_str(), g + 10);
    else snprintf(out, cap, "%s/%s", g_disc.c_str(), g + 10);
}
static int host_mkdir_p(const char* p) { std::error_code e; fs::create_directories(p, e); return fs::is_directory(p, e) ? 0 : -1; }
#include "../../engine/runtime/ppu/ppu_fs_install.h"

static int bad, n;
static void ok(bool c, const char* what) { n++; if (!c) { bad++; printf("WRONG: %s\n", what); } }
static void put(const std::string& p, size_t size, char c) { fs::create_directories(fs::path(p).parent_path()); std::ofstream(p, std::ios::binary) << std::string(size, c); }
static std::string ask(const char* g) { char o[1100]; host_path_mount(o, sizeof o, g); fsinst::redirect(g, o, sizeof o); return o; }
static const std::string I = "/dev_hdd0/game/BCES01143_INSTALL/USRDIR/";
static std::string askI(const char* rel) { return ask((I + rel).c_str()); }
static bool from_disc(const std::string& p) { return p.compare(0, g_disc.size(), g_disc) == 0; }

int main(int argc, char** argv)
{
    if (argc < 2) return 2;
    const std::string top = argv[1];
    auto fresh = [&](const char* name, const char* hdd_top = nullptr) {
        g_disc = top + "/" + name + "/disc"; g_hdd = std::string(hdd_top ? hdd_top : top.c_str()) + "/" + name + "/dev_hdd0";
        std::error_code e; fs::remove_all(top + "/" + name, e); if (hdd_top) fs::remove_all(std::string(hdd_top) + "/" + name, e);
        fsinst::g_from_disc = 0;
        put(g_disc + "/PS3_GAME/USRDIR/cache/psarc/install1/infamous1.psarc_s", 2 << 20, 'a');
        put(g_disc + "/PS3_GAME/USRDIR/cache/psarc/install2/infamous2.psarc_s", 3 << 20, 'b');
        put(g_disc + "/PS3_GAME/USRDIR/movies/tv/v_psa_01.bik", 1000, 'c');
        put(g_disc + "/PS3_GAME/USRDIR/other.txt", 10, 'd');
        host_mkdir_p((g_hdd + "/game").c_str());
    };
    const char* P2 = "cache/psarc/install2/infamous2.psarc_s";

    fresh("new");
    ok(!from_disc(askI(P2)), "before the question nothing changes");
    { const std::string m = askI("ne.bv");
      ok(m.find("port-from-disc.bv") != std::string::npos, "a new player: the port's own answer");
      std::ifstream f(m, std::ios::binary); std::string b((std::istreambuf_iterator<char>(f)), {});
      ok(b.size() > 22 && !memcmp(b.data(), "BVER\0\0\0\1\0\0\0\2", 12), "its head");
      size_t at = 12; for (int i = 0; i < 6 && at < b.size(); i++) at += 1 + (unsigned char)b[at];
      ok(at + 4 == b.size() && !memcmp(b.data() + at, "\xBA\xDB\xAD\x13", 4), "six words, then the end mark");
      ok(b.find("non-disc") == std::string::npos, "not the word the game looks for"); }
    ok(!fs::exists(g_hdd + "/game/BCES01143_INSTALL/USRDIR/ne.bv"), "the game's own file is never written");
    ok(from_disc(askI(P2)) && from_disc(askI("movies/tv/v_psa_01.bik")), "its files come from the disc folder");
    ok(!from_disc(askI("movies/tv/none.bik")), "a file the disc doesn't have keeps its path");
    ok(!from_disc(askI("other.txt")) && !from_disc(askI("lang_british.xpps")), "other files keep their path");
    ok(!from_disc(askI("movies/../other.txt")), "no way out of the folder");
    ok(!from_disc(ask("/dev_hdd0/game/BCES01143/USRDIR/cache/psarc/install2/infamous2.psarc_s")), "the update's folder is not the install's");
    ok(askI("ne.bv").find("port-from-disc.bv") != std::string::npos, "the second start is answered the same");

    fresh("cut");
    { const std::string u = g_hdd + "/game/BCES01143_INSTALL/USRDIR/";
      put(u + "cache/psarc/install1/infamous1.psarc_s", 2 << 20, 'x'); put(u + P2, 1 << 20, 'x'); put(u + "movies/mine.bik", 5, 'm'); put(u + "note.txt", 5, 'n');
      fs::create_directories(u + "movies/tv"); fs::create_hard_link(g_disc + "/PS3_GAME/USRDIR/movies/tv/v_psa_01.bik", u + "movies/tv/v_psa_01.bik");
      ok(from_disc((askI("ne.bv"), askI(P2))), "after a copy that was cut short: from the disc folder");
      ok(!fs::exists(u + P2) && !fs::exists(u + "cache/psarc/install1/infamous1.psarc_s"), "what it had left is removed");
      ok(fs::exists(u + "movies/mine.bik") && fs::exists(u + "note.txt"), "a player's own files stay");
      ok(fs::exists(u + "movies/tv/v_psa_01.bik"), "a link to the disc's own file stays");
      ok(fs::file_size(g_disc + "/PS3_GAME/USRDIR/" + P2) == (3u << 20) && fs::file_size(g_disc + "/PS3_GAME/USRDIR/movies/tv/v_psa_01.bik") == 1000, "the disc folder is untouched"); }

    fresh("linked");   /* the install folder is a link to the disc's folder itself */
    { std::error_code e; const std::string u = g_hdd + "/game/BCES01143_INSTALL/USRDIR"; fs::create_directories(u);
      fs::create_directory_symlink(g_disc + "/PS3_GAME/USRDIR/cache", u + "/cache", e);
#ifdef _WIN32
      if (e) {   /* (no right to make one: a junction needs none) */
          std::string c = "cmd /c mklink /J \"" + u + "/cache\" \"" + g_disc + "/PS3_GAME/USRDIR/cache\" >nul";
          for (size_t i = 7; i < c.size(); i++) if (c[i] == '/' && c.compare(i, 2, "/J")) c[i] = '\\';
          if (system(c.c_str()) == 0) e.clear(); }
#endif
      if (e) printf("(a link to a folder can't be made here: not tested)\n");
      else { askI("ne.bv"); ok(fs::exists(g_disc + "/PS3_GAME/USRDIR/" + P2), "an install folder that is a link to the disc's: nothing deleted"); } }

    fresh("whole");
    { const std::string u = g_hdd + "/game/BCES01143_INSTALL/USRDIR/"; put(u + "ne.bv", 62, 'v'); put(u + P2, 3 << 20, 'y');
      ok(askI("ne.bv") == u + "ne.bv", "a finished install answers for itself");
      ok(!from_disc(askI(P2)) && fs::exists(u + P2), "and is used as it is"); }

    fresh("unpacked"); fs::remove(g_disc + "/PS3_GAME/USRDIR/" + P2);
    ok(askI("ne.bv") == g_hdd + "/game/BCES01143_INSTALL/USRDIR/ne.bv", "an unpacked copy: the game does as before");
    ok(!from_disc(askI("movies/tv/v_psa_01.bik")), "and nothing is moved to the disc folder");

    fresh("switch"); put_env("PS3_INSTALL_COPY=1");
    ok(askI("ne.bv").find("port-from-disc") == std::string::npos && !from_disc(askI(P2)), "PS3_INSTALL_COPY=1: as before");
    put_env("PS3_INSTALL_COPY=0");

    if (argc > 2) { put_env("PS3_INSTALL_COPY="); fresh("drives", argv[2]);
      ok(askI("ne.bv").find("port-from-disc") == std::string::npos && !from_disc(askI(P2)), "the disc folder on another drive: the game copies");
      fresh("drives0", argv[2]); put_env("PS3_INSTALL_COPY=0");
      ok(askI("ne.bv").find("port-from-disc.bv") != std::string::npos && from_disc(askI(P2)), "PS3_INSTALL_COPY=0: no copy from another drive either");
      std::error_code e; fs::remove_all(std::string(argv[2]) + "/drives", e); fs::remove_all(std::string(argv[2]) + "/drives0", e); }
    else printf("(no second drive given: not tested)\n");
    printf("%d checks, %d wrong\n", n, bad);
    return bad != 0;
}
