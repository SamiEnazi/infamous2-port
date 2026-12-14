/*
 * ps3recomp - the game's archives held in RAM from the start (included once, by ppu_fs.cpp, after ppu_fs_cache.h)
 *
 * (native/preload, 2026-12-09; the maintainer's order: "the game is started, then it loads whatever it needs
 * throughout the whole game in RAM or VRAM ... and never ever feel any stutter"; memory prepare-ahead-not-on-demand)
 * The game's data is 3.6 GB of psarc archives under USRDIR/cache/psarc (install2/infamous2.psarc_s 1.86 GB, music
 * 0.80, core 0.49, english 0.42, install1 0.24, the *_text ones ~0.1 MB each). The PS3 streams them from a Blu-ray /
 * HDD through FIOS in 8-32 KB reads; every read that missed the OS file cache waited for the disk on the game's
 * thread (17-42 ms on a hard disk). A PC has the RAM to hold all of it: wait -> process -> deliver becomes
 * process (here, from the start) -> wait -> deliver (a memcpy).
 *
 * What this does:
 *   - at the first open of a file under .../cache/psarc/, the archives there (and one folder down: install1/2) are
 *     listed and each one picked is MAPPED read-only (the OS's file mapping: clean file pages, which the OS can drop
 *     under memory pressure without writing anything to the page file -- never a commit charge on a small PC);
 *   - one low-priority thread (background mode on Windows: low IO priority too, so the game's own reads always go
 *     first) brings the mapped files into RAM in 4 MB chunks: a prefetch of the chunk (PrefetchVirtualMemory /
 *     madvise WILLNEED: one large read) and a touch of every page; a chunk is marked ready after that;
 *   - cellFsRead / cellFsAioRead of a mapped file whose bytes are all in ready chunks are a memcpy from the mapping;
 *     anything else goes the old way (PS3_FSCACHE or the plain fread) and the chunk it wanted goes to the front of the
 *     thread's queue (with the next 28 MB of that file: the rest of what the game is loading);
 *   - order: core, install1, install2, music; a language archive (english.psarc and the *_text ones: only the
 *     game's language is ever read) only once the game opens it, then right away;
 *   - the game start never waits for any of it: listing a folder and mapping files at the first open is ~1 ms, the
 *     reading is all on the thread.
 * RAM budget, from what the OS reports at the first open (no timing, memory specs-not-gauge-runs):
 *   min(total RAM - 4 GB, free RAM - 1.5 GB). A 16 GB PC with 8 GB free: 6.5 GB -> all 3.6 GB. An 8 GB PC with
 *   4 GB free: 2.5 GB -> core, install1, the language, most of install2 by the order above (files that do not fit
 *   whole are skipped, a smaller one later in the order still goes). Under 256 MB: off.
 * The bytes the game gets are the file's bytes either way (lang_apply / mods patch after the read as before).
 *
 *   PS3_PRELOAD=0      off (the reads of before)
 *   PS3_PRELOAD=2      the game's reads of a loaded archive are a copy from the mapping (the first design)
 * (native/all, 2026-12-09, first runs) Default 1 = the thread only WARMS the OS file cache: each archive is mapped,
 * prefetched and touched as above, then unmapped once whole; the game's reads stay on the read path of before
 * (PS3_FSCACHE / fread), which finds the bytes in the OS cache. Why: with the copy-from-the-mapping path the suite's
 * flight froze in every run (main 100-780 ms in guest code with ~10 ms of CPU and almost no page faults counted,
 * at the same places of the route; 6 runs), and never with PS3_PRELOAD=0, with a 300 MB budget (install1 only) or
 * with this mode. The mechanism is NOT found (not the thread's background mode: tried). Mode 2 keeps the code.
 *   PS3_PRELOAD_MB=<n> the budget in MB instead of the RAM rule
 * Log: "[preload] ..." at the start (budget, files picked), when everything picked is in RAM, every 20 s while the
 * game reads (served from RAM / not yet), and at exit.
 */
#include <filesystem>
#ifndef _WIN32
#  include <sys/mman.h>
#  include <sys/resource.h>
#endif

namespace fpl {

static const uint32_t kChunkShift = 22;                  /* 4 MB chunks */
static const int64_t  kChunk = (int64_t)1 << kChunkShift;
static const uint32_t kHintRun = 8;                      /* a missed chunk + the 7 after it (32 MB) */
static const int      kMaxImg = 48;

struct Img {
    std::string path, key;          /* host path; key = "<parent>/<name>" lower-case (how an open finds it) */
    int64_t size = 0;
    const uint8_t* base = nullptr;  /* the read-only mapping (nullptr: not picked); warm mode on Windows: only a flag */
#ifdef _WIN32
    HANDLE fh = INVALID_HANDLE_VALUE;   /* warm mode: the thread's own handle */
#endif
    uint32_t nchunks = 0;
    std::atomic<uint8_t>* ready = nullptr;   /* per chunk: 1 = every page touched */
    std::atomic<uint32_t> nready{0};
    int prio = 0;                   /* 0 core, 1 install1, 2 install2 / other, 3 music; 9 = only once opened */
    bool lang = false;              /* loaded only once the game opens it */
    std::atomic<int> wanted{0};     /* 1 = in the load order (always, or opened) */
    uint32_t next = 0;              /* the thread's sequential cursor */
};

static Img            g_img[kMaxImg];
static int            g_nimg = 0;
static int            g_fd_img[FS_MAX];     /* image index + 1 per descriptor */
static std::atomic<int> g_state{0};         /* 0 not started, 1 started (or off), 2 running */
static int            g_on = -1;
static int            g_copy = 0;           /* PS3_PRELOAD=2: reads are a copy from the mapping */
static std::mutex     g_hmu;                /* the hint queue */
static std::condition_variable g_hcv;
static std::deque<std::pair<int, uint32_t>> g_hints;
static uint64_t       g_budget = 0, g_picked = 0, g_total = 0;
static uint64_t       g_tot_mb = 0, g_free_mb = 0;
static int64_t        g_t0 = 0;
static std::atomic<uint64_t> s_hit{0}, s_miss{0}, s_hit_bytes{0}, s_loaded_bytes{0};
static std::atomic<int64_t>  s_last_print{0};
static std::atomic<int>      s_done_said{0};

/* A path as the engine's narrow text; "" when the PC's code page cannot write it (path::string() throws then, and nothing
 * above catches it). The game never opens such a file: it is left out. */
static std::string narrow(const std::filesystem::path& p)
{
    try { return p.generic_string(); } catch (const std::exception&) { return std::string(); }
}
static std::string lower_key(const std::filesystem::path& p)
{
    std::string s = narrow(p.parent_path().filename()) + "/" + narrow(p.filename());
    for (char& c : s) c = (char)tolower((unsigned char)c);
    return s;
}

static bool map_file(Img& m)
{
#ifdef _WIN32
    HANDLE f = CreateFileA(m.path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    if (!g_copy) {
        /* warm mode reads the file instead of touching a mapping: a disk error (or a drive pulled out) is a failed read
         * here and an exception there */
        m.fh = f;
        m.base = (const uint8_t*)1;
    } else {
        HANDLE s = CreateFileMappingA(f, nullptr, PAGE_READONLY, 0, 0, nullptr);
        CloseHandle(f);
        if (!s) return false;
        void* v = MapViewOfFile(s, FILE_MAP_READ, 0, 0, 0);
        CloseHandle(s);                  /* the view keeps the section */
        if (!v) return false;
        m.base = (const uint8_t*)v;
    }
#else
    const int f = open(m.path.c_str(), O_RDONLY);
    if (f < 0) return false;
    void* v = mmap(nullptr, (size_t)m.size, PROT_READ, MAP_SHARED, f, 0);
    close(f);
    if (v == MAP_FAILED) return false;
    m.base = (const uint8_t*)v;
#endif
    m.nchunks = (uint32_t)((m.size + kChunk - 1) >> kChunkShift);
    m.ready = new std::atomic<uint8_t>[m.nchunks];
    for (uint32_t i = 0; i < m.nchunks; i++) m.ready[i].store(0, std::memory_order_relaxed);
    return true;
}

#ifdef _WIN32
typedef struct { void* VirtualAddress; size_t NumberOfBytes; } fpl_range;
typedef BOOL (WINAPI* fpl_prefetch_fn)(HANDLE, ULONG_PTR, fpl_range*, ULONG);
static fpl_prefetch_fn g_prefetch = nullptr;
#endif

/* Chunk c of image m into RAM (the thread). */
static void load_chunk(Img& m, uint32_t c)
{
    if (m.ready[c].load(std::memory_order_acquire)) return;
    const int64_t lo = (int64_t)c << kChunkShift;
    const int64_t n = (std::min)(kChunk, m.size - lo);
#ifdef _WIN32
    if (!g_copy) {
        static uint8_t* scratch = (uint8_t*)malloc(1u << 20);   /* the one preload thread's */
        for (int64_t at = 0; scratch && at < n; ) {
            OVERLAPPED ov = {}; const uint64_t o = (uint64_t)(lo + at);
            ov.Offset = (DWORD)o; ov.OffsetHigh = (DWORD)(o >> 32);
            DWORD got = 0;
            if (!ReadFile(m.fh, scratch, (DWORD)(std::min)(n - at, (int64_t)(1u << 20)), &got, &ov) || !got) {
                static int said;
                if (!said++) fprintf(stderr, "[preload] %s: a read failed (error %lu) at %lld; the game reads that part itself\n",
                                     m.key.c_str(), GetLastError(), (long long)(lo + at));
                break;
            }
            at += got;
        }
        m.ready[c].store(1, std::memory_order_release);
        s_loaded_bytes.fetch_add((uint64_t)n, std::memory_order_relaxed);
        if (m.nready.fetch_add(1, std::memory_order_relaxed) + 1 == m.nchunks) {
            m.base = nullptr;
            CloseHandle(m.fh); m.fh = INVALID_HANDLE_VALUE;
        }
        return;
    }
#endif
    const uint8_t* p = m.base + lo;
#ifdef _WIN32
    if (g_prefetch) { fpl_range r = { (void*)p, (size_t)n }; g_prefetch(GetCurrentProcess(), 1, &r, 0); }
#else
    madvise((void*)((uintptr_t)p & ~(uintptr_t)4095), (size_t)n + ((uintptr_t)p & 4095), MADV_WILLNEED);
#endif
    volatile uint8_t sink = 0;
    for (int64_t i = 0; i < n; i += 4096) sink ^= p[i];   /* every page in (waits for the prefetch's reads) */
    sink ^= p[n - 1];
    (void)sink;
    m.ready[c].store(1, std::memory_order_release);
    s_loaded_bytes.fetch_add((uint64_t)n, std::memory_order_relaxed);
    if (m.nready.fetch_add(1, std::memory_order_relaxed) + 1 == m.nchunks && !g_copy) {
        /* warm mode: the whole file is in the OS cache; the view is not needed (serve never reads it in this mode) */
        const uint8_t* b = m.base;
        m.base = nullptr;
#ifdef _WIN32
        UnmapViewOfFile(b);
#else
        munmap((void*)b, (size_t)m.size);
#endif
    }
}

static void say_done_if()
{
    for (int i = 0; i < g_nimg; i++)
        if (g_img[i].wanted.load() == 1 && g_img[i].ready && g_img[i].nready.load() < g_img[i].nchunks) return;
    if (s_done_said.exchange(1)) return;
    fprintf(stderr, "[preload] every picked archive is in RAM: %.0f MB in %.1f s (%s)\n", s_loaded_bytes.load() / 1048576.0,
            (fsc::now_us() - g_t0) / 1e6, g_copy ? "the game's reads of them are a copy from the mapping from here on"
                                                 : "in the OS file cache: the game's reads find them there");
}

static void thread_main()
{
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);   /* low CPU, IO and memory priority */
    g_prefetch = (fpl_prefetch_fn)GetProcAddress(GetModuleHandleA("kernel32.dll"), "PrefetchVirtualMemory");
#else
    setpriority(PRIO_PROCESS, 0, 10);   /* this thread (Linux: per-thread nice) */
#endif
    for (;;) {
        /* 1: a chunk a game read wanted (and the ones after it) */
        std::pair<int, uint32_t> h(-1, 0);
        {
            std::unique_lock<std::mutex> lk(g_hmu);
            if (!g_hints.empty()) { h = g_hints.front(); g_hints.pop_front(); }
        }
        if (h.first >= 0) {
            Img& m = g_img[h.first];
            for (uint32_t c = h.second; m.base && c < m.nchunks && c < h.second + kHintRun; c++) load_chunk(m, c);
            continue;
        }
        /* 2: the next chunk in the order */
        Img* best = nullptr;
        for (int i = 0; i < g_nimg; i++) {
            Img& m = g_img[i];
            if (m.wanted.load(std::memory_order_acquire) != 1 || !m.base || m.next >= m.nchunks) continue;
            if (!best || m.prio < best->prio) best = &m;
        }
        if (best) {
            while (best->next < best->nchunks && best->ready[best->next].load(std::memory_order_acquire)) best->next++;
            if (best->next < best->nchunks) load_chunk(*best, best->next++);
            continue;
        }
        say_done_if();
        std::unique_lock<std::mutex> lk(g_hmu);
        if (g_hints.empty()) g_hcv.wait_for(lk, std::chrono::seconds(2));
    }
}

/* At the first open of a file under .../cache/psarc/: list, pick, map; start the thread. */
static void start(const char* hpath)
{
    const char* e = getenv("PS3_PRELOAD");
    g_on = !(e && e[0] == '0');
    g_copy = e && e[0] == '2';
    if (!g_on) { fprintf(stderr, "[preload] off (PS3_PRELOAD=0): archives read from the disk as the game asks\n"); return; }
    std::string hp(hpath);
    for (char& c : hp) if (c == '\\') c = '/';
    std::string low = hp;
    for (char& c : low) c = (char)tolower((unsigned char)c);
    const size_t at = low.find("/cache/psarc/");
    if (at == std::string::npos) { g_on = 0; return; }
    const std::filesystem::path root(hp.substr(0, at + 12));   /* ".../cache/psarc" */
    g_t0 = fsc::now_us();
    fsc::ram_mb(&g_tot_mb, &g_free_mb);
    int64_t mb = (std::min)((int64_t)g_tot_mb - 4096, (int64_t)g_free_mb - 1536);
    if (const char* m = getenv("PS3_PRELOAD_MB")) mb = atol(m);
    if (mb < 256) {
        g_on = 0;
        fprintf(stderr, "[preload] off: RAM %llu MB, %llu MB free -> budget %lld MB (under 256; PS3_PRELOAD_MB sets one)\n",
                (unsigned long long)g_tot_mb, (unsigned long long)g_free_mb, (long long)mb);
        return;
    }
    g_budget = (uint64_t)mb << 20;
    /* list: the folder and one level down */
    std::error_code ec;
    std::vector<std::filesystem::path> files;
    for (auto it = std::filesystem::directory_iterator(root, ec); !ec && it != std::filesystem::directory_iterator(); it.increment(ec)) {
        if (it->is_directory(ec)) {
            std::error_code ec2;
            for (auto jt = std::filesystem::directory_iterator(it->path(), ec2); !ec2 && jt != std::filesystem::directory_iterator(); jt.increment(ec2))
                if (jt->is_regular_file(ec2)) files.push_back(jt->path());
        } else if (it->is_regular_file(ec)) files.push_back(it->path());
    }
    for (const auto& p : files) {
        if (g_nimg >= kMaxImg) break;
        std::string name = narrow(p.filename());
        for (char& c : name) c = (char)tolower((unsigned char)c);
        if (name.find(".psarc") == std::string::npos) continue;
        const uint64_t sz = (uint64_t)std::filesystem::file_size(p, ec);
        if (ec || !sz) continue;
        Img& m = g_img[g_nimg];
        if (narrow(p).empty()) continue;
        m.path = narrow(p); m.key = lower_key(p); m.size = (int64_t)sz;
        const std::string parent = lower_key(p).substr(0, lower_key(p).find('/'));
        if (name == "core.psarc") m.prio = 0;
        else if (parent == "install1") m.prio = 1;
        else if (parent == "install2") m.prio = 2;
        else if (name == "music.psarc") m.prio = 3;
        else { m.prio = 1; m.lang = true; }   /* english.psarc, *_text.psarc: the game's language only */
        g_total += sz;
        g_nimg++;
    }
    /* pick in the order (prio, then the folder's order); a language archive is picked when it is opened */
    for (int pr = 0; pr <= 3; pr++)
        for (int i = 0; i < g_nimg; i++) {
            Img& m = g_img[i];
            if (m.lang || m.prio != pr || g_picked + (uint64_t)m.size > g_budget) continue;
            if (!map_file(m)) { fprintf(stderr, "[preload] cannot map %s\n", m.path.c_str()); continue; }
            g_picked += (uint64_t)m.size;
            m.wanted.store(1, std::memory_order_release);
        }
    int npick = 0;
    for (int i = 0; i < g_nimg; i++) npick += g_img[i].ready != nullptr;
    fprintf(stderr, "[preload] on (%s): %d of %d archives (%.0f of %.0f MB) to RAM in the background; budget %llu MB = "
            "min(RAM %llu - 4096, free %llu - 1536) (PS3_PRELOAD_MB); the game's language archive joins when opened\n",
            g_copy ? "PS3_PRELOAD=2: reads copied from the mapping" : "warming the OS file cache", npick, g_nimg, g_picked / 1048576.0, g_total / 1048576.0, (unsigned long long)(g_budget >> 20),
            (unsigned long long)g_tot_mb, (unsigned long long)g_free_mb);
    for (int i = 0; i < g_nimg; i++)
        if (g_img[i].ready) fprintf(stderr, "[preload]   %s (%lld MB, order %d)\n", g_img[i].key.c_str(),
                                   (long long)(g_img[i].size >> 20), g_img[i].prio);
    std::thread(thread_main).detach();
    g_state.store(2, std::memory_order_release);
}

/* cellFsOpen (read-only, opened): bind the descriptor to its image. */
static void on_open(int fd, const char* hpath)
{
    if (fd < 0 || fd >= FS_MAX) return;
    g_fd_img[fd] = 0;
    if (g_on == 0) return;
    if (g_state.load(std::memory_order_acquire) == 0) {
        std::string low(hpath);
        for (char& c : low) c = (char)tolower((unsigned char)(c == '\\' ? '/' : c));
        if (low.find("/cache/psarc/") == std::string::npos) return;
        int expect = 0;
        if (!g_state.compare_exchange_strong(expect, 1)) return;   /* (one guest thread opens at a time; never twice) */
        start(hpath);
        if (!g_on) return;
    }
    if (g_state.load(std::memory_order_acquire) != 2) return;
    std::error_code ec;
    const std::filesystem::path p(hpath);
    const std::string key = lower_key(p);
    const int64_t sz = (int64_t)std::filesystem::file_size(p, ec);
    if (ec) return;
    for (int i = 0; i < g_nimg; i++) {
        Img& m = g_img[i];
        if (m.size != sz || m.key != key) continue;
        if (m.lang && !m.base && !m.wanted.load()) {   /* the game's language: picked now, first in the order */
            if (g_picked + (uint64_t)m.size <= g_budget && map_file(m)) {
                g_picked += (uint64_t)m.size;
                m.prio = 0;
                m.wanted.store(1, std::memory_order_release);
                fprintf(stderr, "[preload] %s (%lld MB) opened by the game: to RAM next\n", m.key.c_str(), (long long)(m.size >> 20));
                g_hcv.notify_one();
            } else m.wanted.store(-1);   /* over the budget: read from the disk */
        }
        if (m.base || m.ready) g_fd_img[fd] = i + 1;
        return;
    }
}
static void on_close(int fd) { if (fd >= 0 && fd < FS_MAX) g_fd_img[fd] = 0; }

static void print_stats(const char* when)
{
    if (g_on != 1 || g_state.load() != 2) return;
    fprintf(stderr, "[preload] %s: in RAM %.0f of %.0f MB picked | game reads served from RAM %llu (%.0f MB), not yet %llu\n",
            when, s_loaded_bytes.load() / 1048576.0, g_picked / 1048576.0, (unsigned long long)s_hit.load(),
            s_hit_bytes.load() / 1048576.0, (unsigned long long)s_miss.load());
}
static void at_exit_stats() { print_stats("at exit"); }

/* A read of [pos, pos+len) on fd: the bytes copied from RAM (>= 0), or -1 = not bound / not all in RAM yet
 * (the caller reads as before; the chunk is put first in the thread's queue). */
static int64_t serve(int fd, int64_t pos, uint8_t* dst, uint64_t len)
{
    if (fd < 0 || fd >= FS_MAX || !g_fd_img[fd] || pos < 0) return -1;
    Img& m = g_img[g_fd_img[fd] - 1];
    if (pos >= m.size || !len) return pos >= m.size ? 0 : -1;
    const int64_t end = (std::min)(m.size, pos + (int64_t)len);
    const uint32_t c0 = (uint32_t)(pos >> kChunkShift), c1 = (uint32_t)((end - 1) >> kChunkShift);
    for (uint32_t c = c0; c <= c1; c++)
        if (!m.ready[c].load(std::memory_order_acquire)) {
            s_miss.fetch_add(1, std::memory_order_relaxed);
            {
                std::lock_guard<std::mutex> lk(g_hmu);
                if (g_hints.size() < 64) g_hints.emplace_back(g_fd_img[fd] - 1, c);
            }
            g_hcv.notify_one();
            return -1;
        }
    if (!g_copy) return -1;                  /* warm mode: the read of before, from the OS cache */
    memcpy(dst, m.base + pos, (size_t)(end - pos));
    s_hit.fetch_add(1, std::memory_order_relaxed);
    s_hit_bytes.fetch_add((uint64_t)(end - pos), std::memory_order_relaxed);
    static std::atomic<int> s_reg{0};
    if (!s_reg.exchange(1)) atexit(at_exit_stats);
    const int64_t t = fsc::now_us();
    int64_t lp = s_last_print.load();
    if (lp == 0) s_last_print = t;
    else if (t - lp > 20000000 && s_last_print.compare_exchange_strong(lp, t)) print_stats("20s");
    return end - pos;
}

}  /* namespace fpl */
