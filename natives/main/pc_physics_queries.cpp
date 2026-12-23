/* The collision queries in one batch (pc_physics.h; 0x298FF4 asks, 0x29A8EC takes the answers).
 *
 * The characters' ground and cover probes and the effects' traces ask while the world is updated and get their answers
 * at the next build of the box trees. On the PS3 each question was a job with a descriptor and a token that the drain
 * waited for in turn. Here a question is one entry of a batch: threads start on them as they come (a group of 8 at a
 * time), and the drain waits once, for the batch's event. The answers go where the callbacks read them, the query's
 * record in game memory. The callbacks run on the main thread in the order of the questions, as before.
 *
 * A question whose asker is not updated in this frame does not come here at all: they are asked from the updates. */
#include "pc_physics.h"

namespace game {
namespace phys {
namespace {

struct Query { Addr record, segments, program; uint32_t segmentBytes, programBytes; };
static const uint32_t kMost = 1024, kGroup = 8;
static Query s_queries[kMost];
static uint32_t s_count, s_given, s_batch;
static int s_lock;

static void answer(void*, uint32_t i)
{
    const Query q = s_queries[i];
    if (g_host->query(q.record, q.segments, q.segmentBytes, q.program, q.programBytes)) return;
    /* not taken by this code: "ran out of room", and the drain asks the game's own version (0x29A6A4) */
    const uint32_t w[4] = {0, 0x01000000u, 0, 0};
    storeWords(q.record + 0x90, w, 4);
    __atomic_fetch_add(&g_counts.queriesDeclined, 1, __ATOMIC_RELAXED);
}
static void finishLocked()
{
    if (!s_count) return;
    if (s_batch) {
        g_host->grow(s_batch, s_count);
        g_host->end(s_batch);
    } else g_host->run(answer, 0, s_count);
    g_counts.queryBatches++;
    s_count = s_given = s_batch = 0;
}

}   /* namespace */

bool queries_take(Addr record, Addr segments, uint32_t segmentBytes, Addr program, uint32_t programBytes)
{
    if (!g_on.queries || record < 0x10000u) return false;
    if (__atomic_exchange_n(&s_lock, 1, __ATOMIC_ACQUIRE)) return false;       /* (asked from two threads at once: a job then) */
    if (s_count == kMost) finishLocked();
    s_queries[s_count++] = Query{record, segments, program, segmentBytes, programBytes};
    g_counts.queries++;
    if (s_count - s_given >= kGroup && g_host->threads()) {
        if (!s_batch) s_batch = g_host->begin(answer, 0, 0);
        if (s_batch) { g_host->grow(s_batch, s_count); s_given = s_count; }
    }
    __atomic_store_n(&s_lock, 0, __ATOMIC_RELEASE);
    return true;
}

void queries_finish()
{
    if (!__atomic_load_n(&s_count, __ATOMIC_ACQUIRE)) return;
    while (__atomic_exchange_n(&s_lock, 1, __ATOMIC_ACQUIRE)) _mm_pause();
    finishLocked();
    __atomic_store_n(&s_lock, 0, __ATOMIC_RELEASE);
}

}   /* namespace phys */
}   /* namespace game */
