/* ppu_fs_install.h -- the game's HDD install without the copy.
 *
 * inFAMOUS 2 is a disc game: at its first start it copies 2.5 GB from the disc to the console's hard drive
 * (/dev_hdd0/game/<ID>_INSTALL: the archives install1 and install2, the text archives, the TV films, the opening
 * film), because the drive is faster than the disc. On a PC both are the same drive. The copy only cost the player
 * 2.5 GB, and minutes of a hard disk's full speed while the game was already playing: a first start that was closed
 * early went on copying under the next start's opening film, which then got a picture every 250 ms (4 a second).
 *
 * The game asks first whether the install is there: it reads <ID>_INSTALL/USRDIR/ne.bv, a small file it writes last
 * ("BVER", 1, 2, six words, an end mark; it only looks that these can be read and that the sixth doesn't say
 * "non-disc"). When that file is missing, the disc's own archives are complete and lie on the same drive, the port
 * answers with a file of its own (port-from-disc.bv, beside it), the game goes on as with a finished install, and
 * every file it then reads from the install comes from the disc folder.
 *
 * As before (the game copies): a disc folder on another drive (it may be a slow one: the console's case), a copy
 * whose archives are not there (unpacked by the Ability Manager), PS3_INSTALL_COPY=1. A finished install (ne.bv is
 * there) is used as it is. PS3_INSTALL_COPY=0: no copy from another drive either (a game folder packed in an AppImage
 * is another "drive"). ne.bv itself is never written here, so an older version of the port still makes its copy.
 */
#ifndef PPU_FS_INSTALL_H
#define PPU_FS_INSTALL_H
#include <atomic>
#include <filesystem>
#include <string>
#ifdef _WIN32
#include <windows.h>
#endif

namespace fsinst {

static std::atomic<int> g_from_disc{0};     /* 1: the install's files are read from the disc folder */
static const char kMark[] = "port-from-disc.bv";

/* "/dev_hdd0/game/<ID>_INSTALL/USRDIR/<rel>" -> <rel>, else null */
static const char* rel_of(const char* g)
{
    static const char kGame[] = "/dev_hdd0/game/", kInst[] = "_INSTALL", kUsr[] = "/USRDIR/";
    if (strncmp(g, kGame, sizeof kGame - 1)) return nullptr;
    const char* id = g + sizeof kGame - 1;
    const char* s = strchr(id, '/');
    if (!s || (size_t)(s - id) < sizeof kInst || strncmp(s - (sizeof kInst - 1), kInst, sizeof kInst - 1)) return nullptr;
    if (strncmp(s, kUsr, sizeof kUsr - 1) || strstr(s, "..")) return nullptr;
    return s + sizeof kUsr - 1;
}
static bool is_file(const char* p, int64_t least = 1)
{
    fs_stat_t st;
    return FS_STAT(p, &st) == 0 && !(st.st_mode & S_IFDIR) && (int64_t)st.st_size >= least;
}
/* the drive a file or folder is really on (a junction or link followed); false: unknown */
static bool drive_of(const char* p, uint64_t* id)
{
#ifdef _WIN32
    HANDLE h = CreateFileA(p, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION fi;
    const BOOL ok = GetFileInformationByHandle(h, &fi);
    CloseHandle(h);
    if (!ok) return false;
    *id = fi.dwVolumeSerialNumber;
#else
    struct stat st;
    if (stat(p, &st) != 0) return false;
    *id = (uint64_t)st.st_dev;
#endif
    return true;
}
static std::string disc_path(const char* rel)
{
    char out[1100];
    const std::string g = std::string("/dev_bdvd/PS3_GAME/USRDIR/") + rel;
    host_path_mount(out, sizeof out, g.c_str());
    return out;
}
static bool write_mark(const std::string& at)
{
    static const char* const words[6] = { "PORT", "disc", "1", "read from the disc folder", "", "no copy made" };
    std::string b("BVER\0\0\0\1\0\0\0\2", 12);
    for (const char* w : words) { b += (char)strlen(w); b += w; }
    b += "\xBA\xDB\xAD\x13";
    FILE* f = fopen(at.c_str(), "wb");
    if (!f) return false;
    const bool ok = fwrite(b.data(), 1, b.size(), f) == b.size();
    return fclose(f) == 0 && ok;
}
/* What an unfinished copy left (the game asks the console to remove it here, and would write over it): the files of
 * cache/psarc and movies that the disc folder has too. Half an archive must not be taken for the game's. */
static void drop_remains(const std::string& usrdir)
{
    namespace fs = std::filesystem;
    uint64_t bytes = 0; int n = 0;
    try {
        for (const char* top : { "cache/psarc", "movies" }) {
            std::error_code ec;
            const fs::path base = fs::path(usrdir) / top;
            std::vector<std::pair<fs::path, fs::path>> gone;
            for (auto it = fs::recursive_directory_iterator(base, ec); !ec && it != fs::recursive_directory_iterator(); it.increment(ec)) {
                std::error_code e2;
                if (!it->is_regular_file(e2)) continue;
                const fs::path src = fs::path(disc_path(top)) / it->path().lexically_relative(base);
                /* (the same file under two names -- a link the player made -- is the disc's own: left alone) */
                if (fs::is_regular_file(src, e2) && !fs::equivalent(src, it->path(), e2) && !e2) gone.push_back({ it->path(), src });
            }
            for (const auto& g : gone) {
                std::error_code e2;
                const uint64_t sz = (uint64_t)fs::file_size(g.first, e2);
                if (fs::remove(g.first, e2)) { n++; bytes += sz; }
            }
        }
    } catch (const std::exception&) {}
    if (n) fprintf(stderr, "[install] removed what an unfinished copy had left: %d files, %llu MB\n", n, (unsigned long long)(bytes >> 20));
}
/* The game asks for ne.bv, which is not there: true = answer with `mark` (host path) */
static bool no_copy(const char* ne_host, std::string& mark)
{
    const char* why = nullptr;
    const char* sw = getenv("PS3_INSTALL_COPY");
    const std::string a1 = disc_path("cache/psarc/install1/infamous1.psarc_s"), a2 = disc_path("cache/psarc/install2/infamous2.psarc_s");
    std::string dir(ne_host);
    for (char& c : dir) if (c == '\\') c = '/';     /* (the sys_fs layer's paths) */
    const size_t cut = dir.find_last_of('/');
    dir.resize(cut == std::string::npos ? 0 : cut);
    uint64_t d1 = 0, d2 = 0;
    if (sw && *sw == '1') why = "PS3_INSTALL_COPY=1";
    else if (dir.empty()) why = "its folder is unknown";
    else if (!is_file(a1.c_str(), 1 << 20) || !is_file(a2.c_str(), 1 << 20)) why = "the disc folder has no install1/install2 archives";
    else if (host_mkdir_p(dir.c_str()) != 0) why = "its folder can't be made";
    else if (!drive_of(a2.c_str(), &d1) || !drive_of(dir.c_str(), &d2)) why = "the drives are unknown";
    else if (d1 != d2 && !(sw && *sw == '0')) why = "the disc folder is on another drive (PS3_INSTALL_COPY=0: never)";
    else {
        mark = dir + "/" + kMark;
        /* one that is there already and can't be written is as good (a copy taken out of a read-only folder) */
        if (!write_mark(mark) && !is_file(mark.c_str(), 32)) why = "its folder can't be written";
    }
    if (why) { fprintf(stderr, "[install] the game copies its files itself, as on the console (%s)\n", why); return false; }
    drop_remains(dir);
    fprintf(stderr, "[install] no 2.5 GB copy: the game's files are read where they are, from the disc folder\n");
    return true;
}
/* A file opened to read, or asked for its size: `out` holds the host path and is changed when another file is meant.
 * Shared by both file layers (cellFs here, sys_fs through g_ps3_fs_install). */
static void redirect(const char* guest, char* out, size_t cap)
{
    const char* rel = rel_of(guest);
    if (!rel) return;
    if (!strcmp(rel, "ne.bv")) {
        std::string mark;
        const bool on = !is_file(out) && no_copy(out, mark);
        if (on && mark.size() < cap) snprintf(out, cap, "%s", mark.c_str());
        g_from_disc.store(on ? 1 : 0, std::memory_order_release);
        return;
    }
    if (!g_from_disc.load(std::memory_order_acquire)) return;
    if (strncmp(rel, "cache/psarc/", 12) && strncmp(rel, "movies/", 7)) return;
    const std::string d = disc_path(rel);
    if (d.size() < cap && is_file(d.c_str(), 0)) snprintf(out, cap, "%s", d.c_str());
}
}   /* namespace fsinst */

#endif
