/*
 * ps3recomp - cellFs VFS (sys_fs HLE)
 *
 * Backs the game's file I/O with the real host filesystem so it can load its
 * data/config/assets. Guest PS3 paths (/dev_bdvd/..., /app_home/..., /dev_hdd0,
 * etc.) are translated to a host root (the game directory that contains
 * PS3_GAME), set by the boot harness from the EBOOT path (or $PS3_VFS_ROOT).
 *
 * Only the calls the boot actually imports are implemented:
 *   cellFsOpen/Close/Read/Write/Lseek/Stat/Fstat/Opendir/Readdir/Closedir/
 *   Mkdir/Rmdir/Unlink/Fsync.
 *
 * Context-aware HLE: guest pointers (path, buffers, out params) are read/written
 * through vm_base in big-endian.
 */
#include "../../include/ps3emu/pc_stats.h"
#include "../../include/ps3emu/log_first.h"   /* PS3_LOG_FIRST */
#ifndef _WIN32
#include <atomic>
#include <execinfo.h>
#endif
#include "ppu_recomp.h"      /* ppu_context */
#include "../../libs/filesystem/edat.h"
#include "ps3emu/nid.h"      /* ps3_compute_nid */
#include "ps3emu/guest_call.h" /* ps3_invoke_guest: AIO completion is a guest OPD */
#include "sdata_decrypt.h"   /* SDATA/EDAT (NPD) decryption for cellFsSdataOpen */
#include <stdint.h>
#include <stdio.h>
#include <time.h>    /* trace timestamps */
#include <string.h>
#include <stdlib.h>
#include <errno.h>
#include <sys/stat.h>
/* (cpu-compat, 2026-11-30) Windows is LLP64: long is 32-bit, so ftell/fseek and the plain stat()
 * (st_size an _off_t) break past 2 GB -- ftell returns -1, stat fails with EOVERFLOW (the file
 * "is not there"). The archive infamous2.psarc_s is 1.86 GB today, a mod archive can be more.
 * Every offset here is 64-bit: FS_FTELL64 / FS_FSEEK64, and stat/fstat are the 64-bit forms (the
 * fs_stat_t / FS_STAT / FS_FSTAT). Linux x86-64 is LP64: the plain calls already are. */
#ifdef _WIN32
#  define FS_FTELL64(f)          ((int64_t)_ftelli64(f))
#  define FS_FSEEK64(f, off, wh) _fseeki64((f), (__int64)(off), (wh))
typedef struct _stat64 fs_stat_t;
#  define FS_STAT(p, st)         _stat64((p), (st))
#  define FS_FSTAT(fd, st)       _fstat64((fd), (st))
#else
#  define FS_FTELL64(f)          ((int64_t)ftello(f))
#  define FS_FSEEK64(f, off, wh) fseeko((f), (off_t)(off), (wh))
typedef struct stat fs_stat_t;
#  define FS_STAT(p, st)         stat((p), (st))
#  define FS_FSTAT(fd, st)       fstat((fd), (st))
#endif
#include "../platform/win32_dirent.h"   /* <dirent.h>, or a Win32 stand-in */

/* Guest-resolving host backtrace (ppu_loader.cpp). Must be declared at file scope:
 * `extern "C"` inside a function body is ill-formed in C++. */
extern "C" void ydkj_host_bt(const char* tag);
extern "C" void inf2_movie_note_open(int fd, const char* gpath, const char* hpath);   /* libs/game/inf2_movie_skip.c */
extern "C" void inf2_movie_note_close(int fd);
#include <fcntl.h>
#ifdef _WIN32
#include <io.h>          /* open/close on MinGW */
#else
#include <unistd.h>
#endif
#ifndef O_BINARY
#define O_BINARY 0       /* POSIX has no text/binary distinction */
#endif

extern "C" uint8_t* vm_base;
extern "C" void ppu_guest_caller(char* out, size_t n);
extern "C" uint32_t ppu_vm_size;
extern "C" void     ps3_hle_register_ctx(uint32_t nid, const char* name, void (*fn)(ppu_context*));
extern "C" void     vm_write32(uint64_t a, uint32_t v);
extern "C" void     vm_write64(uint64_t a, uint64_t v);
#include "../platform/win32_backtrace.h"   /* RtlCaptureStackBackTrace / GetModuleHandleA on POSIX */

/* Host root that the PS3 mount points map into (dir containing PS3_GAME). */
extern "C" const char* ppu_vfs_root = ".";

/* PS3_VOICE_LANG / PS3_TEXT_LANG: voice and text in different languages
 * (redirected language archives, see the header). */
#include "ppu_fs_lang.h"

/* PS3_GAME_MODS_DIR: mods in the inFAMOUS Mod Manager's format, served as the
 * loose files the game falls back to (see the header). */
#include "ppu_fs_mods.h"
/* PS3_TEXT_LANG=arabic: the Arabic files, made from the player's own (see the header). */
#include "ppu_fs_arabic.h"
extern "C" { void (*g_ps3_frame_point)(void) = nullptr; }   /* (live mods) between two frames, on the main thread */

/* CELL_FS return / mode / flag constants. */
#define CELL_OK              0
#define CELL_FS_ENOENT       (-2147418106)   /* 0x80010006 -- was -2147418090, which is 0x80010016 = CELL_ENOTCONN, not ENOENT */
#define CELL_FS_EISDIR       (-2147418094)   /* 0x80010012 */
#define CELL_FS_EIO          (-2147418111)
#define CELL_FS_S_IFDIR      0x4000u
#define CELL_FS_S_IFREG      0x8000u
#define CELL_FS_O_RDONLY     0
#define CELL_FS_O_WRONLY     1
#define CELL_FS_O_RDWR       2
/* Open flags: the PS3 SDK values (octal), as libs/filesystem/cellFs.h
 * declares them. The hex guesses that were here (CREAT 0x200, TRUNC 0x400,
 * APPEND 0x100) put TRUNC's and APPEND's numbers on CREAT and TRUNC, so an
 * O_RDWR|O_CREAT open (0x42) never created the file. As
 * sp00nznet/ps3recomp#349. */
#define CELL_FS_O_CREAT      0x0040   /* 000100 */
#define CELL_FS_O_TRUNC      0x0200   /* 001000 */
#define CELL_FS_O_APPEND     0x0400   /* 002000 */
#define CELL_FS_SEEK_SET     0
#define CELL_FS_SEEK_CUR     1
#define CELL_FS_SEEK_END     2
#define CELL_FS_TYPE_DIR     1
#define CELL_FS_TYPE_REG     2

/* ---- guest memory string helpers ---- */
static void guest_strcpy(char* dst, uint32_t gaddr, size_t cap)
{
    size_t i = 0;
    for (; i < cap - 1; i++) {
        if (ppu_vm_size && gaddr + i >= ppu_vm_size) break;
        char c = (char)vm_base[gaddr + i];
        if (!c) break;
        dst[i] = c;
    }
    dst[i] = 0;
}

/* Defined in runtime/syscalls/sys_fs.c -- shared by all three path
 * translators. (extern "C" is ill-formed at block scope.) */
extern "C" void ps3_vfs_ps3game_fallback(char* path, size_t cap);

/* Translate a guest path to a host path under ppu_vfs_root. Known PS3 mount
 * prefixes are stripped; the rest is appended to the root. */
static void host_path_mount(char* out, size_t cap, const char* guest)
{
    const char* rel = guest;
    /* /dev_hdd0 overlays the installed game-update dir (a disc title patched to
     * e.g. v1.30 runs the update's EBOOT and reads its patchN.farc from
     * /dev_hdd0/game/<title>/), mirroring the PS3/RPCS3 layout: base data on
     * /dev_bdvd (disc), update data on /dev_hdd0. Set PS3_HDD0_ROOT to the host
     * dir that /dev_hdd0 maps into (the one containing game/<title>/). */
    static const char* hdd0_root = nullptr; static std::atomic<int> hdd0_init = 0;
    if (!hdd0_init) { hdd0_root = getenv("PS3_HDD0_ROOT"); hdd0_init = 1; }
    if (hdd0_root && strncmp(guest, "/dev_hdd0/", 10) == 0) {
        snprintf(out, cap, "%s/%s", hdd0_root, guest + 10);
        for (char* p = out; *p; p++) if (*p == '\\') *p = '/';
        return;
    }

    /* /dev_flash is FIRMWARE, not game data — mapping it into the game root (the
     * old behaviour) makes every firmware lookup miss. YDKJ's FMOD asks for
     * /dev_flash/sys/external/flashMP3.pic and, on a miss, prints "mp3 failed to
     * load MP3 codec (are you using the correct flash?)" and then crashes.
     * Serve it from a real dev_flash tree instead ($PS3_DEV_FLASH, else RPCS3's). */
    if (strncmp(guest, "/dev_flash/", 11) == 0) {
        const char* fw = getenv("PS3_DEV_FLASH");
        /* (portable install, v0.6.0) unset: the port's own copy beside the game, <game>/dev_flash, with
         * <game> the folder holding PS3_VFS_ROOT (game/disc); no absolute path of the PC that built it */
        char own[1024];
        if (!fw || !*fw) {
            const char* vr = getenv("PS3_VFS_ROOT");
            snprintf(own, sizeof own, "%s/../dev_flash", vr && *vr ? vr : "game/disc");
            fw = own;
        }
        snprintf(out, cap, "%s/%s", fw, guest + 11);
        for (char* p = out; *p; p++) if (*p == '\\') *p = '/';
        return;
    }

    static const char* mounts[] = {
        "/dev_bdvd/", "/app_home/", "/dev_hdd0/", "/dev_hdd1/",
        "/dev_flash/", "/host_root/", "/dev_usb000/", "/dev_usb/"
    };
    for (size_t i = 0; i < sizeof(mounts)/sizeof(mounts[0]); i++) {
        size_t n = strlen(mounts[i]);
        if (strncmp(guest, mounts[i], n) == 0) { rel = guest + n; break; }
        /* Every mount above ends in '/', so a BARE device root never matched
         * its own mount: "/dev_bdvd" is not a prefix-match for "/dev_bdvd/".
         * It fell through to the strip-leading-slash case and resolved to
         * <root>/dev_bdvd, which does not exist -- so a title that opendirs or
         * stats the device to check the medium is present reads it as "no
         * disc". YDKJ does exactly that, 27 times a boot, and consequently
         * loaded none of its Scaleform UI or FMOD banks: no logos, no legal
         * screen, just a clear colour.
         *
         * libs/filesystem/cellFs.c already carries this fix (Tokyo Jungle hit
         * the same wall and retried forever); ppu_fs is the other half of the
         * split filesystem and never got it. Map the bare root to the mount
         * directory itself. */
        if (n > 1 && strncmp(guest, mounts[i], n - 1) == 0 && guest[n - 1] == '\0') {
            rel = guest + n - 1;   /* points at the NUL -> <root>/ */
            break;
        }
    }
    if (rel == guest && guest[0] == '/') rel = guest + 1;   /* strip leading '/' */
    snprintf(out, cap, "%s/%s", ppu_vfs_root, rel);
    for (char* p = out; *p; p++) if (*p == '\\') *p = '/';
    ps3_vfs_ps3game_fallback(out, cap);
}

static int host_mkdir_p(const char* path);
#include "ppu_fs_install.h"   /* the game's HDD install without the 2.5 GB copy */
extern "C" { extern void (*g_ps3_fs_install)(const char* guest, char* host, size_t cap); }   /* runtime/syscalls/sys_fs.c */

namespace fpl { static std::string narrow(const std::filesystem::path& p); }   /* ppu_fs_preload.h */
/* The list of the menus' files, cache/load_menu_catalog.log, stands on the disc and, a little longer, in the game's update. Some copies of the disc
 * come without it (a tool that leaves out *.log): the game then waits for its first menu for good, a black screen after the logos (issue 225). A read
 * of the disc's gets the update's there. Only this one name is ever looked for. */
static void menu_catalog_redirect(const char* guest, char* host, size_t cap)
{
    static const char kName[] = "/USRDIR/cache/load_menu_catalog.log";
    const size_t n = strlen(guest), k = sizeof kName - 1;
    if (n < k || strcmp(guest + n - k, kName) != 0 || strncmp(guest, "/dev_bdvd/", 10) != 0) return;
    fs_stat_t st;
    if (FS_STAT(host, &st) == 0) return;
    const char* hdd0 = getenv("PS3_HDD0_ROOT");
    if (!hdd0 || !*hdd0) return;
    std::error_code ec;
    for (auto it = std::filesystem::directory_iterator(std::string(hdd0) + "/game", ec); !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
        const std::string f = fpl::narrow(it->path()) + kName;
        if (f.size() >= cap || FS_STAT(f.c_str(), &st) != 0) continue;
        snprintf(host, cap, "%s", f.c_str());
        for (char* q = host; *q; q++) if (*q == '\\') *q = '/';
        static std::atomic<int> said = 0;
        if (!said.exchange(1)) fprintf(stderr, "[fs] this copy of the disc has no cache/load_menu_catalog.log: the update's is read instead\n");
        return;
    }
}

/* The host file the guest gets: its translated path, then a language archive
 * swapped for the chosen language's (ppu_fs_lang.h; open and stat agree), or
 * a game mod's file (ppu_fs_mods.h). */
static void host_path(char* out, size_t cap, const char* guest, bool mods_ok = false)
{
    host_path_mount(out, cap, guest);
    if (mods_ok) { fsinst::redirect(guest, out, cap); menu_catalog_redirect(guest, out, cap); }
    lang_redirect_host(out, cap);
    /* a loose USRDIR file a mod changes -- for reads only (a read-only open, a
     * stat): a write, mkdir or opendir of that name must never reach the
     * user's mod file or the build cache */
    if (mods_ok) gmods::redirect(guest, out, cap);
}

/* ---- fd / dir handle tables ---- */
#include "ps3emu/ps3_limits.h"   /* PS3RECOMP_LIMITS: runtime gauges */
#define FS_MAX 256
static_assert(FS_MAX == LANG_FD_MAX, "ppu_fs_lang.h keeps per-fd state for every descriptor");
static FILE* g_files[FS_MAX];
static uint8_t g_fd_usm[FS_MAX];
static char    g_fd_path[FS_MAX][192];   /* guest path per fd (diagnostics) */   /* 1 if this fd is an open .usm movie (read tracker) */
static DIR*  g_dirs[FS_MAX];
static char  g_dir_path[FS_MAX][1024];   /* host path per open dir (for readdir stat) */

/* PS3_FSCACHE: read-ahead and a RAM cache under cellFsRead (see the header). */
#include "ppu_fs_cache.h"
/* PS3_PRELOAD: the game's psarc archives mapped and brought into RAM from the start (see the header). */
#include "ppu_fs_preload.h"

/* (preload, shader harvest stage 2) The game's own shader file for the renderer: /all_shaders.xpps of the install1
 * archive (cache/psarc/install1/infamous1.psarc_s; 1.2 MB, every vertex and fragment program the game draws with),
 * read from the player's own game files with the mod manager's PSARC reader (TOC + zlib blocks, ppu_fs_mods.h) and
 * handed over inflated. The archive folder is learnt from the game's own opens (the first read-only open of a file
 * under .../cache/psarc/), so nothing here knows where the game is installed.
 * A copy whose archives a mod tool has unpacked (the Ability Manager's "Unlocker": infamous1.psarc_s moved away, its
 * files loose under USRDIR) has it as USRDIR/all_shaders.xpps: the game reads that one, and so does this.
 * ps3_fs_game_shaders: 1 = *out (malloc'd, the caller frees it) and *size; 0 = the game has not opened an archive
 * yet (ask again); -1 = neither an archive nor the folder has the file. Any thread. */
static std::mutex  g_shd_mu;
static std::string g_shd_root[4];
static int         g_shd_nroot = 0;
static void shd_note_open(const char* hpath)
{
    std::string hp(hpath);
    for (char& c : hp) if (c == '\\') c = '/';
    std::string low = hp;
    for (char& c : low) c = (char)tolower((unsigned char)c);
    const size_t at = low.find("/cache/psarc/");
    if (at == std::string::npos) return;
    const std::string root = hp.substr(0, at + 12);
    std::lock_guard<std::mutex> lk(g_shd_mu);
    for (int i = 0; i < g_shd_nroot; i++) if (g_shd_root[i] == root) return;
    if (g_shd_nroot < 4) g_shd_root[g_shd_nroot++] = root;
}
/* (shader-once) --prepare-shaders runs without the game, so nothing opens an archive: the folders are found from the two
 * the launcher names, PS3_HDD0_ROOT (the HDD install's archives) and PS3_VFS_ROOT (the disc's). Returns how many. */
extern "C" int ps3_fs_game_shaders_at(const char* hdd0, const char* disc)
{
    std::vector<std::string> at;
    std::error_code ec;
    if (hdd0 && *hdd0)
        for (auto it = std::filesystem::directory_iterator(std::string(hdd0) + "/game", ec); !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
            const std::string d = fpl::narrow(it->path());
            if (!d.empty()) at.push_back(d + "/USRDIR/cache/psarc");
        }
    if (disc && *disc) at.push_back(std::string(disc) + "/PS3_GAME/USRDIR/cache/psarc");
    int n = 0;
    for (const std::string& d : at) {
        std::error_code e2;
        if (!std::filesystem::is_directory(d, e2)) continue;
        shd_note_open((d + "/").c_str());
        n++;
    }
    return n;
}
extern "C" int ps3_fs_game_shaders(uint8_t** out, uint32_t* size)
{
    std::string roots[4];
    int n = 0;
    { std::lock_guard<std::mutex> lk(g_shd_mu); n = g_shd_nroot; for (int i = 0; i < n; i++) roots[i] = g_shd_root[i]; }
    if (!out || !size) return -1;
    *out = nullptr; *size = 0;
    if (!n) return 0;
    std::vector<std::filesystem::path> files;   /* install1's archives first, then every other one */
    for (int pass = 0; pass < 2; pass++)
        for (int i = 0; i < n; i++) {
            std::error_code ec;
            for (auto it = std::filesystem::directory_iterator(roots[i], ec); !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
                std::string nm = fpl::narrow(it->path().filename());
                for (char& c : nm) c = (char)tolower((unsigned char)c);
                if (it->is_directory(ec)) {
                    if ((nm == "install1") != (pass == 0)) continue;
                    std::error_code ec2;
                    for (auto jt = std::filesystem::directory_iterator(it->path(), ec2); !ec2 && jt != std::filesystem::directory_iterator(); jt.increment(ec2))
                        if (jt->is_regular_file(ec2)) files.push_back(jt->path());
                } else if (pass == 1 && it->is_regular_file(ec) && nm.find("_text.psarc") == std::string::npos) files.push_back(it->path());
            }
        }
    for (const auto& p : files) {
        std::string nm = fpl::narrow(p.filename());
        for (char& c : nm) c = (char)tolower((unsigned char)c);
        if (nm.find(".psarc") == std::string::npos) continue;
        gmods::Psarc a;
        const std::string np = fpl::narrow(p);
        if (np.empty() || !a.open(np)) continue;
        const int e = a.find("all_shaders.xpps");
        gmods::Bytes b;
        if (e < 0 || !a.entry((uint32_t)e, b) || b.size() < 48 || b.size() > (64u << 20)) continue;
        uint8_t* m = (uint8_t*)malloc(b.size());
        if (!m) return -1;
        memcpy(m, b.data(), b.size());
        *out = m; *size = (uint32_t)b.size();
        return 1;
    }
    for (int i = 0; i < n; i++) {               /* unpacked: <USRDIR>/cache/psarc -> <USRDIR>/all_shaders.xpps */
        FILE* f = fopen((roots[i] + "/../../all_shaders.xpps").c_str(), "rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END);
        const long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        uint8_t* m = sz >= 48 && sz <= (64l << 20) ? (uint8_t*)malloc((size_t)sz) : nullptr;
        const bool ok = m && fread(m, 1, (size_t)sz, f) == (size_t)sz;
        fclose(f);
        if (!ok) { free(m); continue; }
        *out = m; *size = (uint32_t)sz;
        return 1;
    }
    return -1;
}

/* PS3RECOMP_LIMITS: open descriptors (the highest one in use) and a full table. */
static ps3_lim s_lim_fds = PS3_LIM_INIT("fs_fds", FS_MAX - 3);
static int fd_alloc_file(FILE* f)
{
    for (int i = 3; i < FS_MAX; i++) if (!g_files[i] && !g_dirs[i]) {
        g_files[i] = f; fsc::on_close(i); fpl::on_close(i);   /* unbound until cellFsOpen binds it */
        if (i - 2 > s_lim_fds.peak) ps3_lim_set(&s_lim_fds, i - 2); return i; }
    ps3_lim_full(&s_lim_fds, "cellFsOpen: no descriptor -> EIO");
    return -1;
}
static int fd_alloc_dir(DIR* d)
{
    for (int i = 3; i < FS_MAX; i++) if (!g_files[i] && !g_dirs[i]) {
        g_dirs[i] = d; if (i - 2 > s_lim_fds.peak) ps3_lim_set(&s_lim_fds, i - 2); return i; }
    ps3_lim_full(&s_lim_fds, "cellFsOpendir: no descriptor");
    return -1;
}

/* ---- handlers ---- */
static void cellFsOpen(ppu_context* ctx)
{
    char gpath[1024], hpath[1100];
    guest_strcpy(gpath, (uint32_t)ctx->gpr[3], sizeof gpath);
    uint32_t flags  = (uint32_t)ctx->gpr[4];
    uint32_t fd_ptr = (uint32_t)ctx->gpr[5];
    host_path(hpath, sizeof hpath, gpath,
              (flags & 0x3) == CELL_FS_O_RDONLY && !(flags & (CELL_FS_O_CREAT | CELL_FS_O_TRUNC | CELL_FS_O_APPEND)));

    /* NPDRM: see the note in sys_fs.c -- an EDAT is decrypted once into a cache
     * file and that is opened in its place. */
    { char dec_path[1200];
      const char* use = edat_resolve(hpath, dec_path, sizeof dec_path);
      if (use != hpath) snprintf(hpath, sizeof hpath, "%s", use); }

    /* fopen() mode strings can't express the PS3/POSIX open semantics (e.g.
     * O_WRONLY without create+truncate, or O_CREAT without O_TRUNC), so build
     * real open() flags from the access mode (low 2 bits) + the modifiers, then
     * wrap the fd in a FILE* with fdopen() (which neither creates nor truncates
     * -- that was already decided by open()). */
    int acc = flags & 0x3;
    int oflags = (acc == CELL_FS_O_RDWR)   ? O_RDWR
               : (acc == CELL_FS_O_WRONLY) ? O_WRONLY : O_RDONLY;
    if (flags & CELL_FS_O_CREAT)  oflags |= O_CREAT;
    if (flags & CELL_FS_O_TRUNC)  oflags |= O_TRUNC;
    if (flags & CELL_FS_O_APPEND) oflags |= O_APPEND;

    /* A bare device root ("/dev_bdvd") resolves to a DIRECTORY, and open() on a
     * directory fails on Windows. Real cellFsOpen answers EISDIR there, and a
     * title reads that as "the medium is mounted" -- YDKJ probes the disc this
     * way before loading its Scaleform UI and FMOD banks, so the ENOENT it got
     * instead read as "no disc" and it drew nothing but a clear colour.
     * S_IFMT/S_IFDIR rather than S_ISDIR: MSVC's CRT does not define the macro. */
    {
        fs_stat_t _dst;
        if (FS_STAT(hpath, &_dst) == 0 && (_dst.st_mode & S_IFMT) == S_IFDIR) {
            ctx->gpr[3] = (uint64_t)(int64_t)CELL_FS_EISDIR;
            return;
        }
    }
    int hfd = open(hpath, oflags | O_BINARY, 0666);
    if (hfd < 0) {
        fprintf(stderr, "[fs] open FAIL '%s' -> '%s' (flags=0x%X)\n", gpath, hpath, flags);
        ctx->gpr[3] = (uint64_t)(int64_t)CELL_FS_ENOENT; return;
    }
    const char* fmode = (acc == CELL_FS_O_RDWR)
                        ? ((flags & CELL_FS_O_APPEND) ? "ab+" : "rb+")
                        : (acc == CELL_FS_O_WRONLY)
                          ? ((flags & CELL_FS_O_APPEND) ? "ab" : "wb")
                          : "rb";
    FILE* f = fdopen(hfd, fmode);
    if (!f) {
        close(hfd);
        ctx->gpr[3] = (uint64_t)(int64_t)CELL_FS_EIO; return;
    }
    int fd = fd_alloc_file(f);
    if (fd < 0) { fclose(f); ctx->gpr[3] = (uint64_t)(int64_t)CELL_FS_EIO; return; }
    if (fd_ptr) vm_write32(fd_ptr, (uint32_t)fd);
    if (acc == CELL_FS_O_RDONLY && !(flags & (CELL_FS_O_CREAT | CELL_FS_O_TRUNC | CELL_FS_O_APPEND)))
    {
        fsc::on_open(fd, hpath);   /* a read-only file of 1 MB+: read through the cache */
        fpl::on_open(fd, hpath);   /* (preload) an archive held in RAM: its reads are a copy */
        shd_note_open(hpath);      /* (preload) where the archives are: the shader harvest reads all_shaders.xpps */
    }
    g_fd_usm[fd] = (strstr(gpath, ".usm") != nullptr) ? 1 : 0;
    lang_on_open(fd, hpath);   /* a language's archive TOC / movie tracks to patch on read */
    inf2_movie_note_open(fd, gpath, hpath);   /* a cutscene movie: skippable while open (libs/game/inf2_movie_skip.c) */
    gmods::on_open(fd, hpath);  /* an archive: the files mods change hidden from its TOC */
    /* FS_CALLER=1: name the guest function that opened each file. A title whose
     * streaming layer opens a file and never reads it (You Don't Know Jack's
     * movies) is diagnosed from the opener: its sibling read path is the one
     * that is not running. */
    if (fd >= 0 && fd < FS_MAX) { strncpy(g_fd_path[fd], gpath, sizeof g_fd_path[fd]-1); g_fd_path[fd][sizeof g_fd_path[fd]-1]=0; }
    { char who[64] = "?";
      if (getenv("FS_CALLER")) { ppu_guest_caller(who, sizeof who);
          fprintf(stderr, "[fs] open '%s' -> fd %d  (opened by %s)\n", gpath, fd, who);
          /* FS_STACK=<substr>: every open funnels through one guest wrapper, so
           * one caller level says nothing about WHICH subsystem wanted the file.
           * Dump the guest call chain for the opens that matter. */
          { const char* want = getenv("FS_STACK");
            if (want && *want && strstr(gpath, want)) ydkj_host_bt("fs-open");
          } }
      else fprintf(stderr, "[fs] open '%s' -> fd %d\n", gpath, fd); }
    if (getenv("PS3_FSLOG_BT") && strstr(gpath, ".usm")) {
        /* Resolve to GUEST functions (raw host RVAs are useless here): this tells us
         * which criMv/criFs function opened the movie, so the reader-attach path
         * (stream+0x10, never wired => movie opened but never read) can be found. */
        fprintf(stderr,"[USMBT] open '%s' -> fd %d\n", gpath, fd); fflush(stderr);
        ydkj_host_bt("usm-open");
    }
    {   static uint64_t* n;                        /* pc_stats.h */
        if (!n) n = pc_stat_slot("Loading", "files opened", "files the game opened", PC_STAT_COUNT);
        pc_stat_add(n, 1); }
    ctx->gpr[3] = CELL_OK;
}

/* cellFsSdataOpen(path, flags, fd*, arg*, size): opens a PS3 SDATA/EDAT
 * encrypted-data file and returns an fd whose reads yield the DECRYPTED
 * plaintext. LBP 1.30 stores its SPU job code modules inside patch.sdat (an
 * FSHb container, zlib-compressed C0DEC0DE modules) and opens it via this call;
 * leaving it faked (default CELL_OK, no handle) meant the container was never
 * read -> zero job modules loaded -> every SPU physics job dispatched into an
 * empty code buffer -> the loading freeze.
 *
 * Our run env's PS3_HDD0_ROOT (RPCS3 dev_hdd0) already holds patch.sdat in
 * DECRYPTED form (magic "FSHb", not "NPD"), so we just open it read-only --
 * no EDAT decryption needed. (A title supplying a still-encrypted NPD .sdat
 * would need the SDATA block cipher; not required here.) The license `arg`
 * (gpr[6]) and its size (gpr[7]) are ignored. */
static void cellFsSdataOpen(ppu_context* ctx)
{
    char gpath[1024], hpath[1100];
    guest_strcpy(gpath, (uint32_t)ctx->gpr[3], sizeof gpath);
    uint32_t fd_ptr = (uint32_t)ctx->gpr[5];
    host_path(hpath, sizeof hpath, gpath, true);   /* SDATA opens are reads */

    /* Same NPDRM step cellFsOpen does: an encrypted container is decrypted once
     * into a cache file and that is opened in its place. This used to be a
     * second, weaker decryptor local to this function (sdata_decrypt below),
     * which handled the self-keyed SDATA form only and refused every real EDAT
     * -- so a title whose data file was EDAT rather than SDATA got "success
     * without a handle" here while the very same file opened fine through
     * cellFsOpen. One decryptor, reached from both doors. */
    { char dec_path[1200];
      const char* use = edat_resolve(hpath, dec_path, sizeof dec_path);
      if (use != hpath) snprintf(hpath, sizeof hpath, "%s", use); }

    int hfd = open(hpath, O_RDONLY | O_BINARY, 0666);
    if (hfd < 0) {
        fprintf(stderr, "[fs] SdataOpen FAIL '%s' -> '%s'\n", gpath, hpath);
        ctx->gpr[3] = (uint64_t)(int64_t)CELL_FS_ENOENT; return;
    }
    FILE* f = fdopen(hfd, "rb");
    if (!f) { close(hfd); ctx->gpr[3] = (uint64_t)(int64_t)CELL_FS_EIO; return; }
    /* If the file IS still NPD-encrypted, we can't serve it plaintext here --
     * warn loudly rather than hand back ciphertext the title will choke on.
     * Use portable fread/fseek (POSIX read()/ssize_t aren't available under the
     * exe's compiler). */
    unsigned char magic[4] = {0};
    size_t got = fread(magic, 1, 4, f);
    fseek(f, 0, SEEK_SET);
    if (got == 4 && magic[0]=='N' && magic[1]=='P' && magic[2]=='D') {
        /* NPD-encrypted SDATA: decrypt it in full and serve the plaintext from
         * an anonymous tmpfile so the title's reads see the real container. */
        FS_FSEEK64(f, 0, SEEK_END); int64_t enc_sz = FS_FTELL64(f); FS_FSEEK64(f, 0, SEEK_SET);
        uint8_t* enc = (enc_sz > 0) ? (uint8_t*)malloc((size_t)enc_sz) : nullptr;
        size_t rd = enc ? fread(enc, 1, (size_t)enc_sz, f) : 0;
        fclose(f);
        size_t dec_sz = 0;
        uint8_t* dec = (enc && rd == (size_t)enc_sz) ? sdata_decrypt(enc, rd, &dec_sz) : nullptr;
        free(enc);
        if (!dec) {
            fprintf(stderr, "[fs] SdataOpen '%s' NPD decrypt FAILED (unsupported "
                    "EDAT/needs license); returning success without a handle\n", gpath);
            ctx->gpr[3] = CELL_OK; return;   /* don't feed the title ciphertext */
        }
        char dmagic[4] = {0};
        if (dec_sz >= 4) memcpy(dmagic, dec, 4);
        FILE* tf = tmpfile();
        if (!tf || fwrite(dec, 1, dec_sz, tf) != dec_sz) {
            if (tf) fclose(tf); free(dec);
            ctx->gpr[3] = (uint64_t)(int64_t)CELL_FS_EIO; return;
        }
        free(dec);
        rewind(tf);
        int fd = fd_alloc_file(tf);
        if (fd < 0) { fclose(tf); ctx->gpr[3] = (uint64_t)(int64_t)CELL_FS_EIO; return; }
        if (fd_ptr) vm_write32(fd_ptr, (uint32_t)fd);
        fprintf(stderr, "[fs] SdataOpen '%s' -> fd %d (NPD decrypted, 0x%zX bytes, magic '%c%c%c%c')\n",
                gpath, fd, dec_sz,
                dmagic[0]?dmagic[0]:'?', dmagic[1]?dmagic[1]:'?',
                dmagic[2]?dmagic[2]:'?', dmagic[3]?dmagic[3]:'?');
        ctx->gpr[3] = CELL_OK;
        return;
    }
    int fd = fd_alloc_file(f);
    if (fd < 0) { fclose(f); ctx->gpr[3] = (uint64_t)(int64_t)CELL_FS_EIO; return; }
    if (fd_ptr) vm_write32(fd_ptr, (uint32_t)fd);
    fprintf(stderr, "[fs] SdataOpen '%s' -> fd %d (magic %c%c%c%c)\n", gpath, fd,
            magic[0]?magic[0]:'?', magic[1]?magic[1]:'?', magic[2]?magic[2]:'?', magic[3]?magic[3]:'?');
    ctx->gpr[3] = CELL_OK;
}

static void cellFsClose(ppu_context* ctx)
{
    int fd = (int)(uint32_t)ctx->gpr[3];
    if (getenv("FS_CALLER")) { char w[64]="?"; ppu_guest_caller(w,sizeof w);
        fprintf(stderr, "[fs] close fd=%d  (by %s)\n", fd, w); }
    if (fd >= 0 && fd < FS_MAX && g_files[fd]) {
        if (g_fd_usm[fd] && getenv("PS3_FSLOG_READS")) fprintf(stderr, "[USMRD] CLOSE usm fd=%d\n", fd);
        fclose(g_files[fd]); g_files[fd] = nullptr; g_fd_usm[fd] = 0;
        fsc::on_close(fd);
        fpl::on_close(fd);
        lang_on_close(fd);
        inf2_movie_note_close(fd);
    }
    ctx->gpr[3] = CELL_OK;
}

/* Pre-fault a guest range so the kernel can write into it.
 *
 * The flat VM is MEM_RESERVEd and each page is committed on FIRST ACCESS by a
 * vectored exception handler. That covers CPU access from lifted code, but
 * fread/fwrite move data through the kernel, and a kernel write to a reserved
 * page does not raise a user-mode exception -- the I/O just fails, returning 0
 * with ferror set. Twisted Metal hit this on every read whose destination the
 * guest had not touched yet: read 1 of a file succeeded, read 2 into a fresh
 * page came back n=0 eof=0 err=1, and the title logged its own
 * "Short read ... Possible reasons include disc eject" and gave up.
 *
 * Touch each page read-then-write so the fault happens here, in user mode,
 * where the handler can commit it. Read-then-write rather than a plain store so
 * nothing already in the buffer is disturbed. */
extern "C" { extern void (*g_vm_host_io_hook)(uint32_t ea, uint32_t len, int end); }   /* ppu_loader.cpp */
extern "C" { unsigned long long ps3_gfs_now(void); void ps3_gfs_note(unsigned long long bytes, unsigned long long t0); }   /* sys_fs.c (dips) */
static inline void fs_prefault(uint32_t buf, uint64_t len)
{
    if (!vm_base || !len) return;
    volatile uint8_t* p = (volatile uint8_t*)(vm_base + buf);
    for (uint64_t o = 0; o < len; o += 0x1000) p[o] = p[o];
    p[len - 1] = p[len - 1];
}

extern "C" { extern void (*volatile g_ps3_io_note)(int read_done); }   /* runtime/syscalls/sys_timer.c */
/* pc_stats.h: the game's reads */
static void pc_stats_read(uint64_t bytes)
{
    static uint64_t *reads, *total;
    if (!total) {
        reads = pc_stat_slot("Loading", "file reads", "times the game read from a file", PC_STAT_COUNT);
        total = pc_stat_slot("Loading", "bytes read", "bytes the game read from files", PC_STAT_COUNT);
    }
    pc_stat_add(reads, 1); pc_stat_add(total, bytes);
}
static void cellFsRead(ppu_context* ctx)
{
    int fd          = (int)(uint32_t)ctx->gpr[3];
    uint32_t buf    = (uint32_t)ctx->gpr[4];
    uint64_t nbytes = ctx->gpr[5];
    uint32_t nread_ptr = (uint32_t)ctx->gpr[6];
    if (fd < 0 || fd >= FS_MAX || !g_files[fd]) { ctx->gpr[3] = (uint64_t)(int64_t)CELL_FS_EIO; return; }
    uint64_t raw_nbytes = ctx->gpr[5];
    int64_t fpos_before = FS_FTELL64(g_files[fd]);
    if (ppu_vm_size && (uint64_t)buf + nbytes > ppu_vm_size) nbytes = ppu_vm_size - buf;
    void (*const io_hook)(uint32_t, uint32_t, int) = g_vm_host_io_hook;
    if (io_hook) io_hook(buf, (uint32_t)nbytes, 0);
    fs_prefault(buf, nbytes);
    { void (*const n)(int) = g_ps3_io_note; if (n) n(2); }   /* (native/all) PS3_IO_WAIT: a read begins */
    const unsigned long long gfs_t0 = ps3_gfs_now();
    /* PS3_FSCACHE: a bound file's bytes come from the RAM cache (same bytes; the FILE* is moved past them) */
    /* PS3_PRELOAD first: an archive's bytes already in RAM are a copy, never a wait on the disk */
    int64_t fsc_n = fpl::serve(fd, fpos_before, vm_base + buf, nbytes);
    if (fsc_n < 0) fsc_n = fsc::serve(fd, fpos_before, vm_base + buf, nbytes);
    size_t n;
    if (fsc_n >= 0) { n = (size_t)fsc_n; FS_FSEEK64(g_files[fd], fpos_before + fsc_n, SEEK_SET); }
    else n = fread(vm_base + buf, 1, (size_t)nbytes, g_files[fd]);   /* raw bytes, no swap */
    ps3_gfs_note(n, gfs_t0);
    pc_stats_read(n);
    fsc::note((int64_t)((ps3_gfs_now() - gfs_t0) / 1000ull), fd, fpos_before, n, (uint64_t)ctx->thread_id);
    if (io_hook) io_hook(buf, (uint32_t)nbytes, 1);
    if (fpos_before >= 0) lang_apply(fd, (uint64_t)fpos_before, vm_base + buf, n);
    gmods::live_note_read(n);   /* a load: live mods look again (ppu_fs_mods.h) */
    /* PS3_FSLOG_EOF=<fd>,<bytes>: report end-of-file past <bytes> on one descriptor.
     * The intro cinematic is 28 seconds and this port renders it at a few frames
     * a second, so it cannot be watched to its end -- truncating the stream makes
     * the demuxer see EOF and the movie finish, which is what advances the title
     * to whatever follows the intro. Deliberately a testing knob, not a fix. */
    { static std::atomic<int> efd = -2; static std::atomic<long> elim = 0;
      if (efd == -2) { const char* e = getenv("PS3_FSLOG_EOF");
          if (e) { efd = atoi(e); const char* c = strchr(e, 44); elim = c ? atol(c + 1) : 0; }
          else efd = -1; }
      if (efd >= 0 && fd == efd && elim > 0 && fpos_before >= elim) {
          static int once = 0;
          if (!once++) fprintf(stderr, "[fs] PS3_FSLOG_EOF: fd=%d truncated at %ld bytes\n", fd, (long)elim);
          n = 0;
      } }
    if (g_fd_usm[fd] && getenv("PS3_FSLOG_READS")) fprintf(stderr, "[USMRD] READ usm fd=%d nbytes=%llu -> %zu magic=%02X%02X%02X%02X pos=%lld lr=0x%08X\n", fd, (unsigned long long)nbytes, n, vm_base[buf], vm_base[buf+1], vm_base[buf+2], vm_base[buf+3], (long long)fpos_before, (uint32_t)ctx->lr);
    /* PS3_FSLOG_READS=<fd>: log every read on one descriptor. PS3_FSLOG caps at 20
     * lines and they are all spent before a movie ever opens, so it cannot
     * answer "is the streamer reading the .avi". */
    { static std::atomic<int> wfd = -2;
      if (wfd == -2) { const char* e = getenv("PS3_FSLOG_READS"); wfd = e ? atoi(e) : -1; }
      if (wfd >= 0 && fd == wfd)
          fprintf(stderr, "[fsread] fd=%d want=%llu got=%zu pos=%lld\n",
                  fd, (unsigned long long)nbytes, n, (long long)fpos_before); }
    if (getenv("PS3_FSLOG")) { static int _fd=0; if(PS3_LOG_FIRST(_fd, 20)) fprintf(stderr,"[FSDBG] fd=%d raw_nbytes=0x%llX clamped=0x%llX buf=0x%08X fpos_before=%lld n=%zu eof=%d err=%d\n", fd,(unsigned long long)raw_nbytes,(unsigned long long)nbytes,buf,(long long)fpos_before,n,feof(g_files[fd]),ferror(g_files[fd])); }
#ifdef _WIN32
    if (getenv("PS3_FSLOG") && buf==0 && raw_nbytes>0x10000) { static int _b=0; if(PS3_LOG_FIRST(_b, 2)){ void* fr[30]; unsigned short nn=RtlCaptureStackBackTrace(0,30,fr,0); uintptr_t mb=(uintptr_t)GetModuleHandleA(0); fprintf(stderr,"[FSBT] null-buf read caller rvas:"); for(unsigned short i=0;i<nn&&i<16;i++) fprintf(stderr," %llX",(unsigned long long)((uintptr_t)fr[i]-mb)); fprintf(stderr,"\n"); } }
#endif
    /* Per-fd totals, not just the first 50 lines. The flat cap made "this file is
     * opened and never read" unfalsifiable: reads on a later-opened fd fall off
     * the end of the log and look identical to reads that never happen.
     * FS_READ_ALL=1 logs every read; otherwise a per-fd first-read line plus a
     * periodic summary is enough to tell the two apart. */
    { static uint64_t tot=0; static int _n=0;
      static uint64_t per_fd[64]; static uint32_t cnt_fd[64];
      tot+=n;
      if (fd>=0 && fd<64) { per_fd[fd]+=n; cnt_fd[fd]++; }
      int first_for_fd = (fd>=0 && fd<64 && cnt_fd[fd]==1);
      if(PS3_LOG_FIRST(_n, 50) || first_for_fd || getenv("FS_READ_ALL"))
        { struct timespec _ts; clock_gettime(CLOCK_MONOTONIC, &_ts);   /* t= lines up with [lwc]/[ww] */
        fprintf(stderr,"[fs] read fd=%d nbytes=%llu -> %zu (magic=%02X%02X%02X%02X, total=%llu) tid=%llu t=%.3f%s\n",
                fd,(unsigned long long)nbytes,n,vm_base[buf],vm_base[buf+1],vm_base[buf+2],vm_base[buf+3],
                (unsigned long long)tot, (unsigned long long)ctx->thread_id,
                (double)_ts.tv_sec + _ts.tv_nsec / 1e9,
                first_for_fd?"  <= FIRST READ ON THIS FD":""); }
      if (getenv("FS_READ_PATH") && fd>=0 && fd<64 && g_fd_path[fd][0])
          fprintf(stderr, "        from %s\n", g_fd_path[fd]);
#ifndef _WIN32
      /* FS_READ_HOSTBT=<path substring>: host backtrace for reads of matching
       * files. Lifted guest functions are host functions named func_<addr>, so
       * the host stack IS the guest call chain -- no guest stack walk needed. */
      { static const char* want = (const char*)-1;
        if (want == (const char*)-1) want = getenv("FS_READ_HOSTBT");
        if (want && *want && fd>=0 && fd<64 && strstr(g_fd_path[fd], want)) {
            void* fr[48]; int k = backtrace(fr, 48);
            fprintf(stderr, "[fs] read-bt fd=%d:\n", fd);
            backtrace_symbols_fd(fr, k, 2);
        } }
#endif
      if ((_n % 2000)==0) { fprintf(stderr,"[fs] read summary after %d reads:",_n);
          for (int i=0;i<64;i++) if (cnt_fd[i]) fprintf(stderr," fd%d=%ux/%lluB",i,cnt_fd[i],(unsigned long long)per_fd[i]);
          fprintf(stderr,"\n"); } }
    if (getenv("PS3_FSLOG_TOC") && nbytes >= 50000) {  /* data.toc read -> who parses it? */
        fprintf(stderr, "[TOC] data.toc read into buf=0x%08X n=%zu; lr=0x%08llX; guest-stack RAs:\n", buf, n, (unsigned long long)ctx->lr);
        uint32_t sp = (uint32_t)ctx->gpr[1];
        for (uint32_t i = 0; i < 128 && sp + i*4 + 4 <= ppu_vm_size; i++) {
            uint32_t a = sp + i*4; uint32_t w = (vm_base[a]<<24)|(vm_base[a+1]<<16)|(vm_base[a+2]<<8)|vm_base[a+3];
            if (w >= 0x10000u && w < 0x600000u) fprintf(stderr, "[TOC]   ra 0x%08X (@sp+0x%X)\n", w, i*4);
        }
    }
    if (nread_ptr) vm_write64(nread_ptr, n);
    { void (*const n)(int) = g_ps3_io_note; if (n) n(1); }   /* (native/main) PS3_IO_WAIT: a read done */
    ctx->gpr[3] = CELL_OK;
}

static void cellFsWrite(ppu_context* ctx)
{
    int fd          = (int)(uint32_t)ctx->gpr[3];
    uint32_t buf    = (uint32_t)ctx->gpr[4];
    uint64_t nbytes = ctx->gpr[5];
    uint32_t nwr_ptr = (uint32_t)ctx->gpr[6];
    if (fd < 0 || fd >= FS_MAX || !g_files[fd]) { ctx->gpr[3] = (uint64_t)(int64_t)CELL_FS_EIO; return; }
    fs_prefault(buf, nbytes);   /* kernel READS the buffer; same reserved-page trap */
    size_t n = fwrite(vm_base + buf, 1, (size_t)nbytes, g_files[fd]);
    /* DIAGNOSTIC (PS3_FSLOG_BT=1): dump the guest back-chain when the game logs the
     * render-config failure, to locate setScreenRenderTargetInternal & the config obj. */
    if (getenv("PS3_FSLOG_BT") && buf && nbytes > 0 && nbytes < 4096 && vm_base) {
        char tmp[256]; uint32_t nn = (uint32_t)(nbytes < 255 ? nbytes : 255);
        memcpy(tmp, vm_base + buf, nn); tmp[nn] = 0;
        if (strstr(tmp,"config") || strstr(tmp,"Config") || strstr(tmp,"Mystery") ||
            strstr(tmp,"downsample") || strstr(tmp,"RenderTarget")) {
            uint32_t sp = (uint32_t)ctx->gpr[1];
            fprintf(stderr, "[cfgbt] write \"%.60s\" lr=0x%08X sp=0x%08X\n", tmp, (uint32_t)ctx->lr, sp);
            for (int i = 0; i < 24 && sp && sp < 0x10000000u; i++) {
                uint32_t nsp; memcpy(&nsp, vm_base + sp, 4);
                nsp = ((nsp>>24)&0xFF)|((nsp>>8)&0xFF00)|((nsp<<8)&0xFF0000)|((nsp<<24)&0xFF000000);
                if (nsp <= sp || nsp >= 0x10000000u) break;
                uint32_t lr; memcpy(&lr, vm_base + nsp + 0x10, 4);
                lr = ((lr>>24)&0xFF)|((lr>>8)&0xFF00)|((lr<<8)&0xFF0000)|((lr<<24)&0xFF000000);
                fprintf(stderr, "[cfgbt]   #%d lr=0x%08X\n", i, lr);
                sp = nsp;
            }
            fflush(stderr);
        }
    }
    if (nwr_ptr) vm_write64(nwr_ptr, n);
    ctx->gpr[3] = CELL_OK;
}

/* cellFsFGetBlockSize(int fd, u64* sector_size, u64* block_size)
 * cellFsGetBlockSize(const char* path, u64* sector_size, u64* block_size)
 *
 * Titles ask the filesystem what granularity it wants and then size and ALIGN
 * their reads to the answer. Left unregistered, the call fell through to the
 * unresolved-NID path: the out-params were never written, so the title read
 * whatever was already in them.
 *
 * The Orange Box's chooser does exactly this. With no answer it re-seeks to
 * offset 0 and re-reads the same 64 KB of APP_CHOOSER.GRP forever -- 241,997
 * reads and 15.86 GB of I/O against a 4 MB file in one run -- because the
 * offset arithmetic it derives from the block size collapses to zero.
 *
 * Both out-params are u64 and big-endian, so they go through vm_write64.
 * PS3_FS_BLOCK_SIZE overrides the value for a title that wants a different
 * granularity. */
static void fs_report_block_size(ppu_context* ctx, uint32_t sec_ptr, uint32_t blk_ptr)
{
    static std::atomic<uint64_t> bs = 0;
    if (!bs) {
        const char* e = getenv("PS3_FS_BLOCK_SIZE");
        bs = (e && *e) ? (uint64_t)strtoull(e, nullptr, 0) : 4096ull;
        if (!bs) bs = 4096ull;
    }
    if (sec_ptr) vm_write64(sec_ptr, bs);
    if (blk_ptr) vm_write64(blk_ptr, bs);
    ctx->gpr[3] = CELL_OK;
}

static void cellFsFGetBlockSize(ppu_context* ctx)
{
    int fd = (int)(uint32_t)ctx->gpr[3];
    if (fd < 0 || fd >= FS_MAX || !g_files[fd]) {
        ctx->gpr[3] = (uint64_t)(int64_t)CELL_FS_EIO;
        return;
    }
    fs_report_block_size(ctx, (uint32_t)ctx->gpr[4], (uint32_t)ctx->gpr[5]);
}

static void cellFsGetBlockSize(ppu_context* ctx)
{
    /* Path variant: the answer does not depend on the file, only the device,
     * and every mount we serve is backed by the same host filesystem. */
    fs_report_block_size(ctx, (uint32_t)ctx->gpr[4], (uint32_t)ctx->gpr[5]);
}

static void cellFsLseek(ppu_context* ctx)
{
    int fd        = (int)(uint32_t)ctx->gpr[3];
    int64_t off   = (int64_t)ctx->gpr[4];
    uint32_t wh   = (uint32_t)ctx->gpr[5];
    uint32_t pos_ptr = (uint32_t)ctx->gpr[6];
    if (fd < 0 || fd >= FS_MAX || !g_files[fd]) { ctx->gpr[3] = (uint64_t)(int64_t)CELL_FS_EIO; return; }
    if (getenv("FS_CALLER")) { char w[64]="?"; ppu_guest_caller(w,sizeof w);
        fprintf(stderr, "[fs] lseek fd=%d off=%lld whence=%u tid=%llu  (by %s)\n", fd, (long long)off, wh,
                (unsigned long long)ctx->thread_id, w); }
    int worigin = (wh == CELL_FS_SEEK_END) ? SEEK_END : (wh == CELL_FS_SEEK_CUR) ? SEEK_CUR : SEEK_SET;
    FS_FSEEK64(g_files[fd], off, worigin);
    int64_t p = FS_FTELL64(g_files[fd]);
    if (pos_ptr) vm_write64(pos_ptr, (uint64_t)p);
    ctx->gpr[3] = CELL_OK;
}

/* CellFsStat is 0x34 (52) bytes, 4-byte aligned -- the s64/u64 members are
 * be_t<...,4> so there is NO 4-byte pad after gid (verified vs RPCS3:
 * CHECK_SIZE_ALIGN(CellFsStat, 52, 4)). Laying it out 8-byte-aligned (0x38,
 * pad@0x0C) shifts size/blksize +4 and overruns the struct by 4 bytes -- games
 * that embed a CellFsStat inside a larger object (e.g. Dantelion's
 * DLFileDeviceStream, stat@obj+0xD8) then have the trailing blksize clobber the
 * field right after the stat (the fd at obj+0x10c), which later fails lseek.
 * Layout: mode@0 uid@4 gid@8 atime@0x0C mtime@0x14 ctime@0x1C size@0x24 blksize@0x2C. */
/* Times are the host file's (Unix seconds, as CellFsStat's time_t). They used to be 0, and
 * inFamous's menu catalog loader (func_002C5A30) skips a file whose mtime equals its cached
 * value -- which starts at 0 -- so it never parsed cache/load_menu_catalog.log, the "empire"
 * lookup failed, and the boot never pushed the task that starts the save autoload. */
static void write_stat(uint32_t sb, uint32_t mode, uint64_t size, const fs_stat_t* st)
{
    vm_write32(sb + 0x00, mode);
    vm_write32(sb + 0x04, 0);            /* uid */
    vm_write32(sb + 0x08, 0);            /* gid */
    vm_write64(sb + 0x0C, st ? (uint64_t)st->st_atime : 0);   /* atime */
    vm_write64(sb + 0x14, st ? (uint64_t)st->st_mtime : 0);   /* mtime */
    vm_write64(sb + 0x1C, st ? (uint64_t)st->st_ctime : 0);   /* ctime */
    vm_write64(sb + 0x24, size);         /* size */
    vm_write64(sb + 0x2C, 0x200);        /* blksize */
}

static void cellFsStat(ppu_context* ctx)
{
    char gpath[1024], hpath[1100];
    guest_strcpy(gpath, (uint32_t)ctx->gpr[3], sizeof gpath);
    uint32_t sb = (uint32_t)ctx->gpr[4];
    host_path(hpath, sizeof hpath, gpath, true);   /* the size of what a read-only open gets */
    fs_stat_t st;
    if (FS_STAT(hpath, &st) != 0) {
        if (getenv("PS3_FSLOG")) fprintf(stderr, "[fs] stat '%s' -> ENOENT\n", gpath);
        ctx->gpr[3] = (uint64_t)(int64_t)CELL_FS_ENOENT; return;
    }
    if (getenv("PS3_FSLOG")) fprintf(stderr, "[fs] stat '%s' -> OK (size=%lld)\n", gpath, (long long)st.st_size);
    uint32_t mode = (st.st_mode & S_IFDIR) ? (CELL_FS_S_IFDIR | 0x1FF)
                                           : (CELL_FS_S_IFREG | 0x1B6);
    if (sb) write_stat(sb, mode, (uint64_t)st.st_size, &st);
    if (getenv("PS3_FSLOG") && strstr(gpath,".toc")) fprintf(stderr,"[FSDBG] cellFsStat('%s') -> size=0x%llX\n",gpath,(unsigned long long)st.st_size);
    ctx->gpr[3] = CELL_OK;
}

static void cellFsFstat(ppu_context* ctx)
{
    int fd      = (int)(uint32_t)ctx->gpr[3];
    uint32_t sb = (uint32_t)ctx->gpr[4];
    if (fd < 0 || fd >= FS_MAX || !g_files[fd]) { ctx->gpr[3] = (uint64_t)(int64_t)CELL_FS_EIO; return; }
    if (getenv("FS_CALLER")) { char w[64]="?"; ppu_guest_caller(w,sizeof w);
        fprintf(stderr, "[fs] fstat fd=%d  (by %s)\n", fd, w); }
    int64_t cur = FS_FTELL64(g_files[fd]);
    FS_FSEEK64(g_files[fd], 0, SEEK_END);
    int64_t sz = FS_FTELL64(g_files[fd]);
    FS_FSEEK64(g_files[fd], cur, SEEK_SET);
    /* FS_FSTAT_CAP=<bytes>: DIAGNOSTIC. Report a smaller size than the file
     * has. You Don't Know Jack reads a 100 KB archive whole but only probes
     * (open/fstat/close) its 500 KB and 2.4 MB ones; if that branch is driven
     * by the size it just asked for, capping it makes the title take the read
     * path. Answers whether the split is size-based -- nothing more. */
    { const char* cap = getenv("FS_FSTAT_CAP");
      const char* only = getenv("FS_FSTAT_CAP_PATH");
      if (cap && only && *only && !(g_fd_path[fd][0] && strstr(g_fd_path[fd], only))) cap = 0;
      if (cap) { long c = strtol(cap, 0, 0);
          if (c > 0 && sz > c) {
              fprintf(stderr, "[fs] fstat fd=%d size %lld -> capped %ld (FS_FSTAT_CAP)\n", fd, (long long)sz, c);
              sz = c; } } }
    fs_stat_t hst; const int have_st = FS_FSTAT(fileno(g_files[fd]), &hst) == 0;
    if (sb) write_stat(sb, CELL_FS_S_IFREG | 0x1B6, (uint64_t)sz, have_st ? &hst : nullptr);
    if (getenv("PS3_FSLOG")) { static int _n=0; if(PS3_LOG_FIRST(_n, 12)) fprintf(stderr,"[FSDBG] cellFsFstat(fd=%d) -> size=0x%llX\n",fd,(unsigned long long)sz); }
    ctx->gpr[3] = CELL_OK;
}

static void cellFsOpendir(ppu_context* ctx)
{
    char gpath[1024], hpath[1100];
    guest_strcpy(gpath, (uint32_t)ctx->gpr[3], sizeof gpath);
    uint32_t fd_ptr = (uint32_t)ctx->gpr[4];
    host_path(hpath, sizeof hpath, gpath);
    DIR* d = opendir(hpath);
    if (getenv("PS3_FSLOG")) fprintf(stderr, "[fs] opendir '%s' -> %s\n", gpath, d ? "OK" : "ENOENT");
    if (!d) { ctx->gpr[3] = (uint64_t)(int64_t)CELL_FS_ENOENT; return; }
    int fd = fd_alloc_dir(d);
    if (fd < 0) { closedir(d); ctx->gpr[3] = (uint64_t)(int64_t)CELL_FS_EIO; return; }
    strncpy(g_dir_path[fd], hpath, sizeof g_dir_path[fd] - 1);
    if (fd_ptr) vm_write32(fd_ptr, (uint32_t)fd);
    ctx->gpr[3] = CELL_OK;
}

/* CellFsDirent: d_type(1) d_namlen(1) d_name[256]; total 0x102. */
static void cellFsReaddir(ppu_context* ctx)
{
    int fd          = (int)(uint32_t)ctx->gpr[3];
    uint32_t dirent = (uint32_t)ctx->gpr[4];
    uint32_t nread_ptr = (uint32_t)ctx->gpr[5];
    if (fd < 0 || fd >= FS_MAX || !g_dirs[fd]) { ctx->gpr[3] = (uint64_t)(int64_t)CELL_FS_EIO; return; }
    struct dirent* e = readdir(g_dirs[fd]);
    if (!e) { if (nread_ptr) vm_write64(nread_ptr, 0); ctx->gpr[3] = CELL_OK; return; }
    char full[1300]; fs_stat_t st;
    snprintf(full, sizeof full, "%s/%s", g_dir_path[fd], e->d_name);
    uint8_t type = (FS_STAT(full, &st) == 0 && (st.st_mode & S_IFDIR))
                   ? CELL_FS_TYPE_DIR : CELL_FS_TYPE_REG;
    size_t nl = strlen(e->d_name); if (nl > 255) nl = 255;
    vm_base[dirent + 0] = type;
    vm_base[dirent + 1] = (uint8_t)nl;
    for (size_t i = 0; i < nl; i++) vm_base[dirent + 2 + i] = (uint8_t)e->d_name[i];
    vm_base[dirent + 2 + nl] = 0;
    if (nread_ptr) vm_write64(nread_ptr, 0x102);
    ctx->gpr[3] = CELL_OK;
}

/* CellFsDirectoryEntry is a 52-byte stat followed by a 258-byte dirent,
 * rounded to four-byte alignment: 312 bytes. entries_size is bytes, while
 * data_count is a big-endian u32 count of complete entries. The stream is
 * shared with cellFsReaddir and cellFsClosedir. */
static void cellFsGetDirectoryEntries(ppu_context* ctx)
{
    const uint32_t fd = (uint32_t)ctx->gpr[3];
    const uint32_t entries = (uint32_t)ctx->gpr[4];
    const uint32_t bytes = (uint32_t)ctx->gpr[5];
    const uint32_t count_ptr = (uint32_t)ctx->gpr[6];
    const uint64_t limit = ppu_vm_size ? ppu_vm_size : 0x100000000ull;
    if (!entries || !count_ptr || uint64_t(entries) + bytes > limit ||
        uint64_t(count_ptr) + 4 > limit) {
        ctx->gpr[3] = 0x8001000Du; // CELL_EFAULT
        return;
    }
    if (fd < 3 || fd >= FS_MAX || !g_dirs[fd]) {
        ctx->gpr[3] = 0x8001002Au; // CELL_EBADF
        return;
    }
    uint32_t count = 0;
    ctx->gpr[3] = CELL_OK;
    for (; count < bytes / 312; ++count) {
        errno = 0;
        struct dirent* entry = readdir(g_dirs[fd]);
        if (!entry) {
            if (errno) ctx->gpr[3] = 0x8001002Bu; // CELL_EIO
            break;
        }
        char path[1300];
        snprintf(path, sizeof path, "%s/%s", g_dir_path[fd], entry->d_name);
        fs_stat_t st;
        if (FS_STAT(path, &st) != 0) {
            ctx->gpr[3] = 0x8001002Bu; // entry disappeared or cannot be inspected
            break;
        }
        uint32_t out = entries + count * 312;
        memset(vm_base + out, 0, 312);
        bool directory = (st.st_mode & S_IFDIR) != 0;
        /* The fork's write_stat also takes the host stat for the times
         * (upstream PR #247 writes them itself below). */
        write_stat(out, (directory ? CELL_FS_S_IFDIR : CELL_FS_S_IFREG) |
                        (uint32_t(st.st_mode) & 0777), uint64_t(st.st_size), &st);
        vm_write64(out + 0x0C, uint64_t(st.st_atime));
        vm_write64(out + 0x14, uint64_t(st.st_mtime));
        vm_write64(out + 0x1C, uint64_t(st.st_ctime));
        size_t length = strlen(entry->d_name);
        if (length > 255) length = 255;
        vm_base[out + 52] = directory ? CELL_FS_TYPE_DIR : CELL_FS_TYPE_REG;
        vm_base[out + 53] = uint8_t(length);
        memcpy(vm_base + out + 54, entry->d_name, length);
    }
    vm_write32(count_ptr, count);
}

static void cellFsClosedir(ppu_context* ctx)
{
    int fd = (int)(uint32_t)ctx->gpr[3];
    if (fd >= 0 && fd < FS_MAX && g_dirs[fd]) { closedir(g_dirs[fd]); g_dirs[fd] = nullptr; }
    ctx->gpr[3] = CELL_OK;
}

#ifdef _WIN32
#include <direct.h>
#define HOST_MKDIR(p) _mkdir(p)
#else
#define HOST_MKDIR(p) mkdir((p), 0777)
#endif

/* Create `path` and any missing parent dirs on the host. Returns 0 on
 * success or if the directory already exists. */
static int host_mkdir_p(const char* path)
{
    char tmp[1100];
    snprintf(tmp, sizeof tmp, "%s", path);
    size_t len = strlen(tmp);
    while (len > 1 && (tmp[len-1] == '/' || tmp[len-1] == '\\')) tmp[--len] = 0;
    for (char* p = tmp + 1; *p; p++) {
        if (*p == '/' || *p == '\\') { char c = *p; *p = 0; HOST_MKDIR(tmp); *p = c; }
    }
    int r = HOST_MKDIR(tmp);
    if (r != 0) { fs_stat_t st; if (FS_STAT(tmp, &st) == 0 && (st.st_mode & S_IFDIR)) r = 0; }
    return r;
}

/* cellFsMkdir(path, mode): create the guest directory on the host. A no-op stub
 * here silently breaks games that create then poll a dir (e.g. LBP's boot waits
 * for /dev_hdd0/game/<title>/USRDIR to appear). Create parents too. */
static void cellFsMkdir(ppu_context* ctx)
{
    char gpath[1024], hpath[1100];
    guest_strcpy(gpath, (uint32_t)ctx->gpr[3], sizeof gpath);
    host_path(hpath, sizeof hpath, gpath);
    int r = host_mkdir_p(hpath);
    if (getenv("PS3_FSLOG")) fprintf(stderr, "[fs] mkdir '%s' -> '%s' (%s)\n", gpath, hpath, r == 0 ? "OK" : "FAIL");
    ctx->gpr[3] = CELL_OK;   /* existing dir is benign for boot */
}
static void cellFsRmdir(ppu_context* ctx)  { ctx->gpr[3] = CELL_OK; }
static void cellFsUnlink(ppu_context* ctx) { ctx->gpr[3] = CELL_OK; }
/* cellFsRename(from, to) through the same host paths as open and mkdir. Unregistered, it fell through to
 * libs/filesystem/cellFs.c, whose own translation maps /dev_hdd0 to ./gamedata/dev_hdd0 -- not where the
 * port's files are. inFAMOUS 2's first-start HDD install (made by the game itself when RPCS3's copy is not
 * there) writes ICON0.PNG.tmp and PIC1.PNG.tmp and renames them as its last step; with the rename failing the
 * two icons stayed .tmp (the game marks the install finished with USRDIR/ne.bv, so it was not made again).
 * A file at `to` is replaced, as on the console (Windows' rename() refuses). */
static void cellFsRename(ppu_context* ctx)
{
    char gfrom[1024], gto[1024], hfrom[1100], hto[1100];
    guest_strcpy(gfrom, (uint32_t)ctx->gpr[3], sizeof gfrom);
    guest_strcpy(gto, (uint32_t)ctx->gpr[4], sizeof gto);
    host_path(hfrom, sizeof hfrom, gfrom);
    host_path(hto, sizeof hto, gto);
    fs_stat_t st;
    if (FS_STAT(hfrom, &st) != 0) {
        if (getenv("PS3_FSLOG")) fprintf(stderr, "[fs] rename '%s' -> '%s': no such file\n", gfrom, gto);
        ctx->gpr[3] = 0x80010006u;   /* CELL_ENOENT */
        return;
    }
    fs_stat_t sto;
    if (!(st.st_mode & S_IFDIR) && FS_STAT(hto, &sto) == 0 && !(sto.st_mode & S_IFDIR)) remove(hto);
    int r = rename(hfrom, hto);
    if (getenv("PS3_FSLOG")) fprintf(stderr, "[fs] rename '%s' -> '%s' (%s)\n", gfrom, gto, r == 0 ? "OK" : "FAIL");
    ctx->gpr[3] = r == 0 ? CELL_OK : 0x8001002Bu;   /* CELL_EIO */
}
static void cellFsFsync(ppu_context* ctx)
{
    int fd = (int)(uint32_t)ctx->gpr[3];
    if (fd >= 0 && fd < FS_MAX && g_files[fd]) fflush(g_files[fd]);
    ctx->gpr[3] = CELL_OK;
}
/* File-area preallocation (LBP cache warm-up spams this): host filesystems
 * grow files on write, so accepting is correct -- no preallocation needed. */
static void cellFsAllocateFileAreaWithoutZeroFill(ppu_context* ctx) { ctx->gpr[3] = CELL_OK; }

/* ---- cellFs AIO -----------------------------------------------------------
 *
 * Scott Pilgrim loads everything through cellFsAioRead: it opens gamedata.fat
 * with cellFsOpen and then never calls cellFsRead again. With the AIO NIDs
 * unresolved, its loader thread submitted requests that nothing ever completed
 * and the whole boot parked -- one open, no reads, and the main thread spinning.
 *
 * CellFsAio, big-endian, 0x28 bytes:
 *   0x00 u32 fd    0x08 u64 offset    0x10 u32 buf    0x18 u64 size    0x20 u64 user_data
 *
 * The completion callback is (CellFsAio* aio, s32 error, s32 id, u64 size).
 *
 * ponytail: the read runs synchronously and the callback fires before the
 * submit call returns. A title that submits, THEN arms the thing the callback
 * signals, would miss it -- move completion to a worker thread if one shows up.
 */
#ifdef _WIN32
#  define HOST_FSEEK64(f,off) _fseeki64((f), (__int64)(off), SEEK_SET)
#else
#  define HOST_FSEEK64(f,off) fseeko((f), (off_t)(off), SEEK_SET)
#endif

static uint32_t guest_be32(uint32_t a)
{
    if (ppu_vm_size && (uint64_t)a + 4 > ppu_vm_size) return 0;
    return ((uint32_t)vm_base[a] << 24) | ((uint32_t)vm_base[a+1] << 16) |
           ((uint32_t)vm_base[a+2] << 8) | (uint32_t)vm_base[a+3];
}
static uint64_t guest_be64(uint32_t a)
{
    return ((uint64_t)guest_be32(a) << 32) | guest_be32(a + 4);
}

static void cellFsAioInit(ppu_context* ctx)   { ctx->gpr[3] = CELL_OK; }
static void cellFsAioFinish(ppu_context* ctx) { ctx->gpr[3] = CELL_OK; }
/* Nothing is ever outstanding, so a cancel has nothing to find. Real cellFs
 * answers CELL_FS_ENOENT for an unknown id and callers treat that as "already
 * done", which is exactly true here. */
static void cellFsAioCancel(ppu_context* ctx) { ctx->gpr[3] = CELL_OK; }

static void cellFsAioRead(ppu_context* ctx)
{
    uint32_t aio    = (uint32_t)ctx->gpr[3];
    uint32_t id_ptr = (uint32_t)ctx->gpr[4];
    uint32_t cb_opd = (uint32_t)ctx->gpr[5];

    int      fd     = (int)guest_be32(aio + 0x00);
    uint64_t offset = guest_be64(aio + 0x08);
    uint32_t buf    = guest_be32(aio + 0x10);
    uint64_t size   = guest_be64(aio + 0x18);

    static int32_t s_next_id = 1;
    int32_t id = s_next_id++;
    if (id_ptr) vm_write32(id_ptr, (uint32_t)id);

    size_t n = 0;
    int32_t err = CELL_FS_ENOENT;
    if (fd >= 0 && fd < FS_MAX && g_files[fd]) {
        if (ppu_vm_size && (uint64_t)buf + size > ppu_vm_size) size = ppu_vm_size - buf;
        void (*const io_hook)(uint32_t, uint32_t, int) = g_vm_host_io_hook;
        if (io_hook) io_hook(buf, (uint32_t)size, 0);
        fs_prefault(buf, size);
        /* AIO reads are absolute -- they do not disturb the fd's own file
         * position, and the guest interleaves them freely across threads. */
        const unsigned long long gfs_t0 = ps3_gfs_now();
        const int64_t pl = fpl::serve(fd, (int64_t)offset, vm_base + buf, size);   /* (preload) in RAM: a copy */
        if (pl >= 0) n = (size_t)pl;
        else if (HOST_FSEEK64(g_files[fd], offset) == 0)
            n = fread(vm_base + buf, 1, (size_t)size, g_files[fd]);
        ps3_gfs_note(n, gfs_t0);
        pc_stats_read(n);
        if (io_hook) io_hook(buf, (uint32_t)size, 1);
        lang_apply(fd, offset, vm_base + buf, n);
        gmods::live_note_read(n);
        err = CELL_OK;
    }
    if (getenv("PS3_FSLOG"))
        fprintf(stderr, "[fs] aio read id=%d fd=%d off=%llu size=%llu -> %zu\n",
                id, fd, (unsigned long long)offset, (unsigned long long)size, n);

    ctx->gpr[3] = CELL_OK;
    if (cb_opd) ps3_invoke_guest(cb_opd, aio, (uint64_t)(int64_t)err,
                                 (uint64_t)(int64_t)id, (uint64_t)n, 0, 0, 0, 0);
}

extern "C" void ppu_fs_register(void)
{
    g_ps3_fs_install = fsinst::redirect;
    ps3_hle_register_ctx(ps3_compute_nid("cellFsOpen"),     "cellFsOpen",     cellFsOpen);
    /* Register by the literal import NID: LBP imports 0xB1840B53 for
     * cellFsSdataOpen, which ps3_compute_nid("cellFsSdataOpen") does NOT match
     * (the real exported symbol name differs from the friendly name). */
    ps3_hle_register_ctx(0xB1840B53u, "cellFsSdataOpen", cellFsSdataOpen);
    ps3_hle_register_ctx(ps3_compute_nid("cellFsClose"),    "cellFsClose",    cellFsClose);
    ps3_hle_register_ctx(ps3_compute_nid("cellFsRead"),     "cellFsRead",     cellFsRead);
    ps3_hle_register_ctx(ps3_compute_nid("cellFsWrite"),    "cellFsWrite",    cellFsWrite);
    ps3_hle_register_ctx(ps3_compute_nid("cellFsLseek"),    "cellFsLseek",    cellFsLseek);
    ps3_hle_register_ctx(ps3_compute_nid("cellFsFGetBlockSize"), "cellFsFGetBlockSize", cellFsFGetBlockSize);
    ps3_hle_register_ctx(ps3_compute_nid("cellFsGetBlockSize"),  "cellFsGetBlockSize",  cellFsGetBlockSize);
    ps3_hle_register_ctx(ps3_compute_nid("cellFsStat"),     "cellFsStat",     cellFsStat);
    ps3_hle_register_ctx(ps3_compute_nid("cellFsFstat"),    "cellFsFstat",    cellFsFstat);
    ps3_hle_register_ctx(ps3_compute_nid("cellFsOpendir"),  "cellFsOpendir",  cellFsOpendir);
    ps3_hle_register_ctx(ps3_compute_nid("cellFsGetDirectoryEntries"), "cellFsGetDirectoryEntries", cellFsGetDirectoryEntries);
    ps3_hle_register_ctx(ps3_compute_nid("cellFsReaddir"),  "cellFsReaddir",  cellFsReaddir);
    ps3_hle_register_ctx(ps3_compute_nid("cellFsClosedir"), "cellFsClosedir", cellFsClosedir);
    ps3_hle_register_ctx(ps3_compute_nid("cellFsMkdir"),    "cellFsMkdir",    cellFsMkdir);
    ps3_hle_register_ctx(ps3_compute_nid("cellFsRmdir"),    "cellFsRmdir",    cellFsRmdir);
    ps3_hle_register_ctx(ps3_compute_nid("cellFsUnlink"),   "cellFsUnlink",   cellFsUnlink);
    ps3_hle_register_ctx(ps3_compute_nid("cellFsRename"),   "cellFsRename",   cellFsRename);
    ps3_hle_register_ctx(ps3_compute_nid("cellFsFsync"),    "cellFsFsync",    cellFsFsync);
    ps3_hle_register_ctx(ps3_compute_nid("cellFsAllocateFileAreaWithoutZeroFill"),
                         "cellFsAllocateFileAreaWithoutZeroFill", cellFsAllocateFileAreaWithoutZeroFill);
    /* AIO by literal import NID -- ps3_compute_nid() of the friendly name does
     * not match the exported symbols. */
    ps3_hle_register_ctx(0xDB869F20u, "cellFsAioInit",   cellFsAioInit);
    ps3_hle_register_ctx(0x9F951810u, "cellFsAioFinish", cellFsAioFinish);
    ps3_hle_register_ctx(0xC1C507E7u, "cellFsAioRead",   cellFsAioRead);
    ps3_hle_register_ctx(0x7F13FC8Cu, "cellFsAioCancel", cellFsAioCancel);
}
