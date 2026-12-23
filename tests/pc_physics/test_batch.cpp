/* engine/libs/spurs/pc_batch.c with a made-up pool: every index runs once, batches that grow, nested and at once, the
 * owner's wait ends. clang++ -O2 -std=c++20 tests/pc_physics/test_batch.cpp -o test_batch && ./test_batch */
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <stdio.h>
#include <thread>
#include <vector>
extern "C" {
#include "../../engine/libs/spurs/pc_batch.c"
}
static std::mutex s_m; static std::condition_variable s_cv; static uint32_t s_tickets; static bool s_quit;
static const uint32_t kThreads = 7;
extern "C" uint32_t wws_pool_threads(void) { return kThreads; }
extern "C" uint32_t wws_pool_lend(uint32_t n)
{
    if (n > kThreads) n = kThreads;
    { std::lock_guard<std::mutex> l(s_m); s_tickets += n; }
    s_cv.notify_all();
    return n;
}
extern "C" void pc_phys_host_fill(pc_phys_host*) {}
static void pool()
{
    for (;;) {
        { std::unique_lock<std::mutex> l(s_m); s_cv.wait(l, [] { return s_tickets || s_quit; }); if (s_quit) return; s_tickets--; }
        pc_batch_help();
    }
}
static void count(void* arg, uint32_t i) { std::atomic<uint32_t>* a = (std::atomic<uint32_t>*)arg; a[i]++; volatile float f = 1; for (uint32_t k = 0; k < (i & 63) * 20; k++) f = f * 1.0001f; }
static const pc_phys_host* s_h;
static void nested(void* arg, uint32_t i) { std::atomic<uint32_t>* a = (std::atomic<uint32_t>*)arg; s_h->run(count, a + 64 * i, 64); }
int main()
{
    std::vector<std::thread> t;
    for (uint32_t i = 0; i < kThreads; i++) t.emplace_back(pool);
    s_h = pc_phys_host_table();
    int bad = 0;
    static std::atomic<uint32_t> a[4096];
    auto check = [&](uint32_t n, const char* what) { for (uint32_t i = 0; i < 4096; i++) { if (a[i] != (i < n ? 1u : 0u)) { if (bad++ < 5) printf("BAD %s: index %u ran %u times\n", what, i, a[i].load()); } a[i] = 0; } };
    const auto t0 = std::chrono::steady_clock::now();
    for (uint32_t r = 0; r < 20000; r++) {
        const uint32_t n = 1 + r * 7 % 300;
        s_h->run(count, a, n); check(n, "run");
        if (r % 4 == 0) {
            const uint32_t b = s_h->begin(count, a, 0);
            if (!b) { bad++; continue; }
            for (uint32_t m = 8; m <= 512; m += 8) { s_h->grow(b, m); if (m % 64 == 0) _mm_pause(); }
            s_h->end(b); check(512, "grow");
        }
        if (r % 16 == 0) { s_h->run(nested, a, 32); check(2048, "nested"); }
    }
    printf("%.1f us a round\n", std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() / 20000);
    { std::lock_guard<std::mutex> l(s_m); s_quit = true; } s_cv.notify_all();
    for (auto& x : t) x.join();
    printf(bad ? "FAILED: %d\n" : "ok\n", bad);
    return bad != 0;
}
