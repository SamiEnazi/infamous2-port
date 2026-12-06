/*
 * ps3recomp - read-ahead and a RAM cache under cellFsRead (included once, by ppu_fs.cpp)
 *
 * (io-spoons, 2026-12-05; work/maps/small-spoons item 6, census H8 / P9) The game reads its archives through
 * Sony's FIOS layer, which asks cellFsRead for 8-32 KB at a time on its own thread, and every one of those
 * was one synchronous fread: a read that missed the OS cache waited for the disk, 17-42 ms on a hard disk
 * in play (5-7k reads a run, ~90% of them sequential, the rest jumps to another file inside a psarc).
 * That is the PS3's shape (a Blu-ray / HDD with FIOS's own small cache in 256 MB); a PC has RAM to spare.
 *
 * What this does, for every read-only file of 1 MB or more (the psarc archives, Bink movies):
 *   - the file is read in 256 KB blocks through a handle of its own (positioned reads: the FILE* the rest
 *     of ppu_fs uses keeps its position, cellFsRead moves it past the bytes it served);
 *   - blocks stay in RAM, least recently used dropped first, up to a budget taken from the machine at the
 *     first open: min(free RAM / 8, total RAM / 16), 32 MB .. 1 GB (an 8 GB PC with 3 GB free gets 384 MB);
 *     every 2 s the worker looks at free RAM again and gives blocks back while it is under 1 GB;
 *   - one worker thread reads ahead: for a psarc (its TOC is read at open) the rest of the archive entry
 *     being read, i.e. whole psarc files ahead; for other files, after two sequential reads, the next
 *     part of the file. The read-ahead window comes from the disk's class as the OS reports it at the first
 *     cached open (Windows: IOCTL_STORAGE_QUERY_PROPERTY StorageDeviceSeekPenaltyProperty on the file's
 *     volume; Linux: /sys/dev/block/<dev>/queue/rotational): a solid-state disk 8 MB, a hard disk 4 MB
 *     (about 40 ms of a hard disk's transfer: big enough to save the seeks, small enough not to hold the
 *     disk from the game's own reads), unknown 4 MB. No timing decides it (the maintainer, 2026-12-06: a
 *     measured speed follows whatever else the PC does at that moment).
 * The game sees the same bytes in the same order: cellFsRead stays synchronous and returns only when its
 * bytes are in the guest buffer; a block the worker is reading is waited for, a queued one is taken over.
 *
 *   PS3_FSCACHE=1      on. DEFAULT OFF (2026-12-06): on the busy dev hard disk it cut the slow reads on cold routes
 *                      (25-65% fewer) but the cache-on runs also had 190-600 ms frame gaps in play that were not
 *                      pinned down (a cache-off run had them too); judge again on a base with the buffered
 *                      game-clock log (fix/freeze-events). Unset or 0: the plain fread of before (counters still run)
 *   PS3_FSCACHE_RA=0   cache only, no read-ahead
 *   PS3_FSCACHE_MB=<n> the budget in MB instead of the RAM rule
 * Every 20 s (and at exit): "[fsc] reads=... slow(>5ms)=... max_ms=..." -- the read times the game saw.
 */
#include <atomic>
#include <mutex>
#include <condition_variable>
#include <thread>
#include <unordered_map>
#include <deque>
#include <vector>
#include <string>
#include <algorithm>
#include <chrono>
#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#else
#  include <fcntl.h>
#  include <unistd.h>
#  include <sys/sysinfo.h>
#endif

namespace fsc {

static const uint32_t kShift = 18;                 /* 256 KB blocks */
static const uint32_t kBlock = 1u << kShift;
static const int64_t  kMinFile = 1 << 20;          /* smaller files: the plain path */
static const int      kMaxFiles = 64;
static const int64_t  kSyncMax = 2 << 20;          /* a miss reads at most this much in one go */
static const int64_t  kAheadIoMax = 2 << 20;       /* one read-ahead IO at most (a game read never queues behind more) */

struct File {
    std::string path; int64_t size = 0; int64_t mtime = 0; uint32_t id = 0;
#ifdef _WIN32
    HANDLE h = INVALID_HANDLE_VALUE, hw = INVALID_HANDLE_VALUE;   /* the game's reads / the worker's (low IO priority) */
#else
    int h = -1;
#endif
    std::vector<int64_t> ext;   /* psarc: sorted entry starts + the TOC end + the file end; empty = not a psarc */
};
enum : uint8_t { B_QUEUED, B_LOADING, B_READY };
struct Block {
    uint64_t key = 0; File* f = nullptr; uint64_t idx = 0;
    uint8_t* data = nullptr; uint32_t len = 0; uint8_t state = B_QUEUED;
    bool ra = false, used = false;               /* read ahead by the worker / since served to the game */
    Block* prev = nullptr; Block* next = nullptr; /* LRU of ready blocks, head = newest */
};
struct Fd { File* f = nullptr; int64_t last_end = -1; uint32_t streak = 0; uint64_t ra_next = 0; };

static std::mutex              g_mu;
static std::condition_variable g_cv;    /* a block left B_LOADING */
static std::condition_variable g_wcv;   /* work for the worker */
static std::unordered_map<uint64_t, Block*> g_map;
static std::deque<uint64_t>    g_q;     /* keys of queued blocks (a key no longer queued is skipped) */
static Block* g_head = nullptr; static Block* g_tail = nullptr;
static uint64_t g_bytes = 0, g_budget = 0, g_budget0 = 0;
static std::vector<File*> g_files;
static Fd g_fd[FS_MAX];
static int g_on = -1, g_ra = 1;
static double g_tput = 0;               /* worker read speed, bytes per ms (EWMA): for the log line only */
static int g_disk = -1;                 /* the disk class: -1 not read yet, 0 unknown, 1 solid state, 2 hard disk */
static uint64_t g_tot_mb = 0, g_free_mb = 0;
/* counters (the read times are counted with the cache off too) */
static std::atomic<uint64_t> s_n{0}, s_us{0}, s_slow{0}, s_slow_us{0}, s_max_us{0};
static uint64_t s_ios = 0, s_io_bytes = 0;
static uint64_t s_hit = 0, s_miss = 0, s_wait = 0, s_steal = 0, s_raq = 0, s_raused = 0, s_rawaste = 0, s_evict = 0;
static std::atomic<int64_t> s_last_print{0};

static int64_t now_us()
{
    return std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

static void ram_mb(uint64_t* total, uint64_t* avail)
{
#ifdef _WIN32
    MEMORYSTATUSEX ms; ms.dwLength = sizeof ms;
    if (GlobalMemoryStatusEx(&ms)) { *total = ms.ullTotalPhys >> 20; *avail = ms.ullAvailPhys >> 20; return; }
#else
    struct sysinfo si;
    if (sysinfo(&si) == 0) {
        *total = (uint64_t)si.totalram * si.mem_unit >> 20;
        *avail = ((uint64_t)si.freeram + si.bufferram) * si.mem_unit >> 20; return;
    }
#endif
    *total = 8192; *avail = 2048;
}

static int64_t pread_at(File* f, void* dst, uint32_t len, int64_t off, bool worker = false)
{
#ifdef _WIN32
    OVERLAPPED ov = {}; ov.Offset = (DWORD)off; ov.OffsetHigh = (DWORD)((uint64_t)off >> 32);
    DWORD got = 0;
    if (!ReadFile(worker && f->hw != INVALID_HANDLE_VALUE ? f->hw : f->h, dst, len, &got, &ov)) return GetLastError() == ERROR_HANDLE_EOF ? 0 : -1;
    return (int64_t)got;
#else
    size_t done = 0;
    while (done < len) {
        const ssize_t r = pread(f->h, (char*)dst + done, len - done, (off_t)(off + (int64_t)done));
        if (r < 0) { if (errno == EINTR) continue; return -1; }
        if (r == 0) break;
        done += (size_t)r;
    }
    return (int64_t)done;
#endif
}

static const char* disk_name() { return g_disk == 1 ? "solid state" : g_disk == 2 ? "hard disk" : "unknown"; }
static uint64_t ra_window()   /* bytes: by the disk's class (8 MB solid state, 4 MB hard disk or unknown), at most budget / 8 */
{
    uint64_t w = (g_disk == 1 ? 8ull : 4ull) << 20;
    w = (std::min)(w, (std::max)(g_budget / 8, (uint64_t)kBlock * 2));
    return w;
}

/* ---- LRU (under g_mu) ---- */
static void lru_unlink(Block* b)
{
    if (b->prev) b->prev->next = b->next; else if (g_head == b) g_head = b->next;
    if (b->next) b->next->prev = b->prev; else if (g_tail == b) g_tail = b->prev;
    b->prev = b->next = nullptr;
}
static void lru_front(Block* b)
{
    b->prev = nullptr; b->next = g_head;
    if (g_head) g_head->prev = b; g_head = b;
    if (!g_tail) g_tail = b;
}
static void evict_locked()
{
    while (g_bytes > g_budget && g_tail && g_tail != g_head) {
        Block* b = g_tail;
        lru_unlink(b);
        g_map.erase(b->key);
        g_bytes -= b->len; s_evict++;
        if (b->ra && !b->used) s_rawaste++;
        free(b->data); delete b;
    }
}

/* One read for blocks [b0, b1) of f: every block of the run that is absent or still queued becomes the
 * caller's (B_LOADING); the run stops at the first block that is already there or being read. One IO, not
 * one per 256 KB: on a hard disk the cost is the seek, and the game interleaves several archives.
 * Called and returns with g_mu held (released for the read). 0 = the read failed (the run's blocks are dropped). */
static int load_run(std::unique_lock<std::mutex>& lk, File* f, uint64_t b0, uint64_t b1, bool worker)
{
    std::vector<Block*> run;
    for (uint64_t bi = b0; bi < b1; bi++) {
        const uint64_t key = ((uint64_t)f->id << 40) | bi;
        auto it = g_map.find(key);
        Block* bl;
        if (it == g_map.end()) {
            bl = new Block(); bl->key = key; bl->f = f; bl->idx = bi;
            bl->ra = worker; g_map.emplace(key, bl);
        } else if (it->second->state == B_QUEUED) {
            bl = it->second;
            if (!worker) s_steal++;
        } else break;
        bl->state = B_LOADING;
        run.push_back(bl);
    }
    if (run.empty()) return 1;
    const int64_t off = (int64_t)(b0 << kShift);
    const int64_t end = (std::min)(f->size, (int64_t)((b0 + run.size()) << kShift));
    const uint32_t want = (uint32_t)(end - off);
    lk.unlock();
    uint8_t* big = run.size() > 1 ? (uint8_t*)malloc(want) : nullptr;
    uint8_t* one = run.size() == 1 ? (uint8_t*)malloc(kBlock) : nullptr;
    const int64_t t0 = now_us();
    const int64_t got = (big || one) ? pread_at(f, big ? big : one, want, off, worker) : -1;
    const int64_t dt = now_us() - t0;
    std::vector<uint8_t*> bufs(run.size(), nullptr);
    bool ok = got == (int64_t)want;
    if (ok && big) {
        for (size_t i = 0; i < run.size() && ok; i++) {
            const int64_t lo = (int64_t)(i << kShift);
            const uint32_t n = (uint32_t)(std::min)((int64_t)kBlock, (int64_t)want - lo);
            bufs[i] = (uint8_t*)malloc(kBlock);
            if (!bufs[i]) ok = false; else memcpy(bufs[i], big + lo, n);
        }
    } else if (ok) bufs[0] = one, one = nullptr;
    free(big); free(one);
    lk.lock();
    if (!ok) {
        for (size_t i = 0; i < run.size(); i++) { free(bufs[i]); g_map.erase(run[i]->key); delete run[i]; }
        g_cv.notify_all();
        return 0;
    }
    if (worker && dt > 0) {   /* the disk's speed (seek included), from the worker's reads only */
        const double t = (double)want / ((double)dt / 1000.0);
        g_tput = g_tput > 0 ? g_tput * 0.8 + t * 0.2 : t;
    }
    s_ios++; s_io_bytes += want;
    for (size_t i = run.size(); i-- > 0; ) {   /* b0 ends at the front of the LRU */
        Block* bl = run[i];
        bl->data = bufs[i];
        bl->len = (uint32_t)(std::min)((int64_t)kBlock, end - (int64_t)(bl->idx << kShift));
        bl->state = B_READY;
        g_bytes += bl->len;
        lru_front(bl);
    }
    evict_locked();
    g_cv.notify_all();
    return 1;
}

static void worker()
{
    std::unique_lock<std::mutex> lk(g_mu);
    int64_t last_ram = now_us();
    for (;;) {
        if (g_q.empty()) g_wcv.wait_for(lk, std::chrono::seconds(2));
        const int64_t t = now_us();
        if (t - last_ram > 2000000) {   /* free RAM again: give blocks back under 1 GB free, take them back above */
            last_ram = t;
            uint64_t tot, av; lk.unlock(); ram_mb(&tot, &av); lk.lock();
            const uint64_t floor = 32ull << 20;
            if (av < 1024) {
                const uint64_t give = (1024 - av) << 20;
                g_budget = g_bytes > give + floor ? g_bytes - give : floor;
                if (g_budget > g_budget0) g_budget = g_budget0;
                evict_locked();
            } else if (g_budget < g_budget0) {
                g_budget = (std::min)(g_budget0, g_budget + ((av - 1024) << 20) / 2);
            }
        }
        if (g_q.empty()) continue;
        const uint64_t key = g_q.front(); g_q.pop_front();
        auto it = g_map.find(key);
        if (it == g_map.end() || it->second->state != B_QUEUED) continue;   /* taken over or dropped */
        Block* b = it->second;
        uint64_t b1 = b->idx + 1;
        const uint64_t cap = b->idx + (std::max)((uint64_t)1, (std::min)(ra_window(), (uint64_t)kAheadIoMax) >> kShift);
        while (b1 < cap) {   /* the queued blocks right after it: one read */
            auto nx = g_map.find(((uint64_t)b->f->id << 40) | b1);
            if (nx == g_map.end() || nx->second->state != B_QUEUED) break;
            b1++;
        }
        load_run(lk, b->f, b->idx, b1, true);
    }
}

static std::once_flag g_once;
static void init()
{
    const char* e = getenv("PS3_FSCACHE");
    g_on = e && e[0] == '1';   /* default off until proven: see the note at the top */
    const char* r = getenv("PS3_FSCACHE_RA");
    g_ra = !(r && r[0] == '0');
    if (!g_on) { fprintf(stderr, "[fsc] off (default; PS3_FSCACHE=1 = on): plain synchronous reads\n"); return; }
    ram_mb(&g_tot_mb, &g_free_mb);
    uint64_t mb = (std::min)(g_free_mb / 8, g_tot_mb / 16);
    mb = (std::max)(mb, (uint64_t)32); mb = (std::min)(mb, (uint64_t)1024);
    if (const char* m = getenv("PS3_FSCACHE_MB")) { const long v = atol(m); if (v >= 8) mb = (uint64_t)v; }
    g_budget = g_budget0 = mb << 20;
    fprintf(stderr, "[fsc] on: RAM cache %llu MB (RAM %llu MB, %llu MB free at start), %u KB blocks, read-ahead %s "
            "(psarc: the rest of the entry; window by the disk's class, 8 MB solid state / 4 MB hard disk; 2 MB IOs at low IO priority)\n",
            (unsigned long long)mb, (unsigned long long)g_tot_mb, (unsigned long long)g_free_mb, kBlock >> 10,
            g_ra ? "on" : "off (PS3_FSCACHE_RA=0)");
    std::thread(worker).detach();
}
static int on() { std::call_once(g_once, init); return g_on; }

static int64_t be(const uint8_t* p, int n) { int64_t v = 0; for (int i = 0; i < n; i++) v = (v << 8) | p[i]; return v; }

/* psarc TOC: header "PSAR", ver, "zlib", toc_len, entry_size, n_files, block_size, flags (big-endian u32s);
 * entries from 32: md5[16], block index u32, size u40, offset u40. Only the offsets are kept. */
static void read_toc(File* f)
{
    uint8_t h[32];
    if (pread_at(f, h, 32, 0) != 32 || memcmp(h, "PSAR", 4) != 0) return;
    const int64_t toc = be(h + 12, 4), esz = be(h + 16, 4), nf = be(h + 20, 4);
    if (toc < 32 || toc > (16 << 20) || toc > f->size || esz < 30 || nf <= 0 || 32 + nf * esz > toc) return;
    std::vector<uint8_t> t((size_t)toc);
    if (pread_at(f, t.data(), (uint32_t)toc, 0) != toc) return;
    f->ext.reserve((size_t)nf + 2);
    f->ext.push_back(toc);
    for (int64_t i = 0; i < nf; i++) {
        const int64_t o = be(t.data() + 32 + i * esz + 25, 5);
        if (o >= toc && o < f->size) f->ext.push_back(o);
    }
    f->ext.push_back(f->size);
    std::sort(f->ext.begin(), f->ext.end());
    f->ext.erase(std::unique(f->ext.begin(), f->ext.end()), f->ext.end());
}

/* The disk class of an open file's volume, from the OS (no timing): 1 solid state, 2 hard disk, 0 unknown. */
#ifdef _WIN32
#include <winioctl.h>
static int disk_class_of(HANDLE h)
{
    wchar_t p[MAX_PATH + 8];
    const DWORD n = GetFinalPathNameByHandleW(h, p, MAX_PATH, VOLUME_NAME_GUID);   /* \\?\Volume{...}\path */
    if (!n || n >= MAX_PATH || wcsncmp(p, L"\\\\?\\Volume{", 11) != 0) return 0;
    wchar_t* end = wcschr(p + 11, L'}');
    if (!end) return 0;
    end[1] = 0;
    p[2] = L'.';                                                                   /* \\.\Volume{...} */
    HANDLE v = CreateFileW(p, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (v == INVALID_HANDLE_VALUE) return 0;
    STORAGE_PROPERTY_QUERY q = {}; q.PropertyId = StorageDeviceSeekPenaltyProperty; q.QueryType = PropertyStandardQuery;
    DEVICE_SEEK_PENALTY_DESCRIPTOR d = {}; DWORD got = 0;
    const BOOL ok = DeviceIoControl(v, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q, &d, sizeof d, &got, nullptr);
    CloseHandle(v);
    if (!ok || got < sizeof d) return 0;
    return d.IncursSeekPenalty ? 2 : 1;
}
#else
#include <sys/stat.h>
#include <sys/sysmacros.h>
static int disk_class_of(int fd)
{
    struct stat st;
    if (fstat(fd, &st) != 0) return 0;
    char path[128];
    for (int up = 0; up < 2; up++) {   /* a partition's queue is its disk's: /sys/dev/block/M:m/../queue */
        snprintf(path, sizeof path, up ? "/sys/dev/block/%u:%u/../queue/rotational" : "/sys/dev/block/%u:%u/queue/rotational",
                 major(st.st_dev), minor(st.st_dev));
        FILE* f = fopen(path, "r");
        if (!f) continue;
        int r = -1;
        if (fscanf(f, "%d", &r) != 1) r = -1;
        fclose(f);
        if (r == 0) return 1;
        if (r == 1) return 2;
    }
    return 0;
}
#endif

/* cellFsOpen, a read-only open that worked: bind the descriptor to the file's cache entry. */
static void on_open(int fd, const char* hpath)
{
    if (fd < 0 || fd >= FS_MAX) return;
    g_fd[fd] = Fd();
    fs_stat_t st;
    if (FS_STAT(hpath, &st) != 0 || (int64_t)st.st_size < kMinFile || !on()) return;
    std::unique_lock<std::mutex> lk(g_mu);
    File* f = nullptr;
    for (File* x : g_files)
        if (x->size == (int64_t)st.st_size && x->mtime == (int64_t)st.st_mtime && x->path == hpath) { f = x; break; }
    if (!f) {
        if ((int)g_files.size() >= kMaxFiles) return;
        f = new File();
        f->path = hpath; f->size = (int64_t)st.st_size; f->mtime = (int64_t)st.st_mtime;
        f->id = (uint32_t)g_files.size() + 1;
#ifdef _WIN32
        f->h = CreateFileA(hpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS, nullptr);
        if (f->h == INVALID_HANDLE_VALUE) { delete f; return; }
        if (g_disk < 0) {
            g_disk = disk_class_of(f->h);
            fprintf(stderr, "[fsc] disk: %s (the OS's seek-penalty answer for %s): read-ahead window %.0f MB\n",
                    disk_name(), hpath, ra_window() / 1048576.0);
        }
        /* the worker's own handle, low IO priority: on a busy disk the game's reads go first */
        f->hw = CreateFileA(hpath, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_RANDOM_ACCESS, nullptr);
        if (f->hw != INVALID_HANDLE_VALUE) {
            FILE_IO_PRIORITY_HINT_INFO pi; pi.PriorityHint = IoPriorityHintLow;
            SetFileInformationByHandle(f->hw, FileIoPriorityHintInfo, &pi, sizeof pi);
        }
#else
        f->h = open(hpath, O_RDONLY);
        if (f->h < 0) { delete f; return; }
        if (g_disk < 0) {
            g_disk = disk_class_of(f->h);
            fprintf(stderr, "[fsc] disk: %s (/sys rotational for %s): read-ahead window %.0f MB\n",
                    disk_name(), hpath, ra_window() / 1048576.0);
        }
#endif
        lk.unlock(); read_toc(f); lk.lock();
        g_files.push_back(f);
        fprintf(stderr, "[fsc] file %u: %s (%lld MB%s)\n", f->id, hpath, (long long)(f->size >> 20),
                f->ext.empty() ? "" : ", psarc entries mapped");
    }
    g_fd[fd].f = f;
}
static void on_close(int fd) { if (fd >= 0 && fd < FS_MAX) g_fd[fd] = Fd(); }

/* Queue the read-ahead after a read that ended at `end` (under g_mu). */
static void read_ahead_locked(Fd& d, int64_t end)
{
    File* f = d.f;
    if (!g_ra || end >= f->size) return;
    int64_t lim;
    if (!f->ext.empty()) {
        auto it = std::upper_bound(f->ext.begin(), f->ext.end(), end - 1);   /* end of the entry holding the last byte */
        const int64_t hi = it == f->ext.end() ? f->size : *it;
        lim = (std::min)(hi, end + (int64_t)ra_window());
    } else {
        if (d.streak < 1) return;
        lim = (std::min)(f->size, end + (int64_t)ra_window());
    }
    if (lim <= end) return;
    uint64_t b = (std::max)(d.ra_next, (uint64_t)((end - 1) >> kShift) + 1);
    const uint64_t last = (uint64_t)((lim - 1) >> kShift);
    int queued = 0;
    for (; b <= last; b++) {
        const uint64_t key = ((uint64_t)f->id << 40) | b;
        if (g_map.count(key)) continue;
        Block* nb = new Block(); nb->key = key; nb->f = f; nb->idx = b; nb->ra = true; nb->state = B_QUEUED;
        g_map.emplace(key, nb); g_q.push_back(key); s_raq++; queued++;
    }
    d.ra_next = last + 1;
    /* a queue far past what the disk can do in time is stale: drop its oldest (still queued) blocks */
    const size_t qmax = (size_t)(4 * ra_window() / kBlock + 16);
    while (g_q.size() > qmax) {
        const uint64_t k = g_q.front(); g_q.pop_front();
        auto it = g_map.find(k);
        if (it != g_map.end() && it->second->state == B_QUEUED) { delete it->second; g_map.erase(it); }
    }
    if (queued) g_wcv.notify_one();
}

/* cellFsRead's bytes for a bound descriptor: [pos, pos+len) into dst. -1 = not bound (the caller freads). */
static int64_t serve(int fd, int64_t pos, uint8_t* dst, uint64_t len)
{
    if (fd < 0 || fd >= FS_MAX || !g_fd[fd].f || pos < 0) return -1;
    Fd& d = g_fd[fd];
    File* f = d.f;
    if (pos >= f->size || !len) return 0;
    const int64_t end = (std::min)(f->size, pos + (int64_t)len);
    std::unique_lock<std::mutex> lk(g_mu);
    if (pos == d.last_end) d.streak++; else { d.streak = 0; d.ra_next = 0; }
    for (uint64_t bi = (uint64_t)(pos >> kShift); bi <= (uint64_t)((end - 1) >> kShift); bi++) {
        const int64_t lo = (std::max)(pos, (int64_t)(bi << kShift));
        const int64_t hi = (std::min)(end, (int64_t)((bi + 1) << kShift));
        const uint64_t key = ((uint64_t)f->id << 40) | bi;
        bool done = false;
        for (int tries = 0; !done && tries < 4; ) {
            auto it = g_map.find(key);
            if (it == g_map.end() || it->second->state == B_QUEUED) {
                /* read here: through the end of the request, and for a psarc on through the end of the entry
                 * (whole psarc files, 4 MB at most in one go; the worker takes the rest) */
                uint64_t b1 = (uint64_t)((end - 1) >> kShift) + 1;
                if (g_ra && !f->ext.empty()) {
                    auto e = std::upper_bound(f->ext.begin(), f->ext.end(), lo);
                    const int64_t hi_e = e == f->ext.end() ? f->size : *e;
                    const uint64_t eb = (uint64_t)((hi_e - 1) >> kShift) + 1;
                    b1 = (std::max)(b1, (std::min)(eb, bi + (kSyncMax >> kShift)));
                }
                s_miss++;
                if (!load_run(lk, f, bi, b1, false)) { tries++; break; }
                continue;
            }
            Block* b = it->second;
            if (b->state == B_READY) {
                memcpy(dst + (lo - pos), b->data + (lo - (int64_t)(bi << kShift)), (size_t)(hi - lo));
                if (b != g_head) { lru_unlink(b); lru_front(b); }
                if (b->ra && !b->used) s_raused++;
                b->used = true; s_hit++; done = true;
            } else {
                s_wait++;
                g_cv.wait(lk);
            }
        }
        if (!done) {   /* the cache could not read it: read the range straight, as before */
            lk.unlock();
            const int64_t r = pread_at(f, dst + (lo - pos), (uint32_t)(hi - lo), lo);
            lk.lock();
            if (r != hi - lo) { d.last_end = -1; return (lo - pos) + (r > 0 ? r : 0); }
        }
    }
    d.last_end = end;
    read_ahead_locked(d, end);
    return end - pos;
}

static void print_stats(const char* when)
{
    const uint64_t n = s_n.load(), us = s_us.load(), sl = s_slow.load(), slus = s_slow_us.load(), mx = s_max_us.load();
    /* try_lock: at exit a killed thread may have left the lock taken */
    std::unique_lock<std::mutex> lk(g_mu, std::defer_lock);
    if (g_on == 1 && lk.try_lock()) {
        fprintf(stderr, "[fsc] %s reads=%llu ms=%.1f slow(>5ms)=%llu slow_ms=%.1f max_ms=%.1f | hit=%llu miss=%llu "
                "ios=%llu io_MB=%llu wait=%llu took_over=%llu ahead=%llu ahead_used=%llu ahead_wasted=%llu evicted=%llu cache=%llu/%llu MB "
                "window=%.1f MB disk=%s %.0f MB/s\n", when,
                (unsigned long long)n, us / 1000.0, (unsigned long long)sl, slus / 1000.0, mx / 1000.0,
                (unsigned long long)s_hit, (unsigned long long)s_miss, (unsigned long long)s_ios,
                (unsigned long long)(s_io_bytes >> 20), (unsigned long long)s_wait,
                (unsigned long long)s_steal, (unsigned long long)s_raq, (unsigned long long)s_raused,
                (unsigned long long)s_rawaste, (unsigned long long)s_evict,
                (unsigned long long)(g_bytes >> 20), (unsigned long long)(g_budget >> 20),
                ra_window() / 1048576.0, disk_name(), g_tput * 1000.0 / 1048576.0);
    } else {
        fprintf(stderr, "[fsc] %s reads=%llu ms=%.1f slow(>5ms)=%llu slow_ms=%.1f max_ms=%.1f | cache off\n", when,
                (unsigned long long)n, us / 1000.0, (unsigned long long)sl, slus / 1000.0, mx / 1000.0);
    }
}
static void at_exit_stats() { print_stats("at exit"); }

/* every cellFsRead, cache on or off: the time the game waited; a read over 50 ms gets a line of its own */
static void note(int64_t us, int fd, int64_t pos, uint64_t n, uint64_t tid)
{
    if (us > 50000) {
        static std::atomic<int> s_lines{0};
        if (s_lines++ < 200)
            fprintf(stderr, "[fsc] slow read %.1f ms: fd %d pos %lld len %llu guest thread %llu t=%.3f s\n", us / 1000.0, fd,
                    (long long)pos, (unsigned long long)n, (unsigned long long)tid, now_us() / 1e6);
    }
    static std::atomic<int> s_reg{0};
    if (!s_reg.exchange(1)) atexit(at_exit_stats);
    s_n++; s_us += (uint64_t)us;
    if (us > 5000) { s_slow++; s_slow_us += (uint64_t)us; }
    uint64_t m = s_max_us.load();
    while ((uint64_t)us > m && !s_max_us.compare_exchange_weak(m, (uint64_t)us)) {}
    const int64_t t = now_us();
    int64_t lp = s_last_print.load();
    if (lp == 0) { s_last_print = t; return; }
    if (t - lp > 20000000 && s_last_print.compare_exchange_strong(lp, t)) print_stats("20s");
}

}  /* namespace fsc */
