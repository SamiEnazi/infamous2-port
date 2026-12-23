/* pc_phys_host.c -- the physics' heavy parts as plain calls (include/ps3emu/pc_phys_host.h).
 *
 * One body against the world and one segment query are the native cores of the PS3's jobs 213 and 220
 * (native_jobs/job213.c, job220.c), called with their inputs in host memory: no descriptor, no queue, no output slot,
 * no shared contact buffer in game memory. The cores name their inputs by address; the body's record, its shapes and
 * its results live in host memory behind addresses below 0x10000, which no game object can have. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../../runtime/spu/spu_context.h"
#include "wws_njob.h"
#include "../../include/ps3emu/pc_phys_host.h"
#include "../game/inf2_worldclock.h"

#define AT_LIST   0x1000u
#define AT_RECORD 0x2000u
#define AT_SHAPES 0x3000u                        /* up to 1024 addresses */
#define AT_RESULT 0x5000u
#define AT_CURSOR 0x6000u
#define AT_ROOM   0x7000u                        /* the contacts of one body: at most 63 * 256 bytes */
#define MAX_SHAPES 1024u
#define ROOM_END  0x10000u

SPU_THREAD_LOCAL wws_touch* t_wws_touch;         /* job213.c: the objects its walk met */

static inline void B32(uint8_t* p, uint32_t v) { v = __builtin_bswap32(v); memcpy(p, &v, 4); }
static inline uint32_t H32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }

typedef struct body_svc {
    pc_narrow* q;
    const uint8_t* (*game)(wws_njob*, uint32_t, uint32_t);
    uint8_t list[32] __attribute__((aligned(16)));
    uint8_t record[0x80] __attribute__((aligned(16)));
    uint8_t shapes[4 * MAX_SHAPES + 16] __attribute__((aligned(16)));
    uint8_t result[16] __attribute__((aligned(16)));
    int full;
} body_svc;

static const uint8_t* body_read(wws_njob* nj, uint32_t ea, uint32_t size)
{
    body_svc* s = (body_svc*)nj->svc;
    if (ea >= 0x10000u) return s->game(nj, ea, size);
    if (ea >= AT_LIST && ea + size <= AT_LIST + sizeof s->list) return s->list + (ea - AT_LIST);
    if (ea >= AT_RECORD && ea + size <= AT_RECORD + sizeof s->record) return s->record + (ea - AT_RECORD);
    if (ea >= AT_SHAPES && ea + size <= AT_SHAPES + sizeof s->shapes) return s->shapes + (ea - AT_SHAPES);
    return NULL;
}
/* the core asks for its place in the contact buffer: a piece of the batch's room */
static uint32_t body_add(wws_njob* nj, uint32_t ea, uint32_t bytes)
{
    body_svc* s = (body_svc*)nj->svc;
    if (ea != AT_CURSOR || !bytes) return AT_ROOM;
    const uint32_t at = __atomic_fetch_add(s->q->contactsUsed, bytes, __ATOMIC_ACQ_REL);
    if (at > s->q->contactsRoom || bytes > s->q->contactsRoom - at) { s->full = 1; return 0; }
    s->q->firstContact = at;
    return AT_ROOM;
}
static void body_put(wws_njob* nj, uint32_t ea, const uint8_t* src, uint32_t size, const uint8_t* dc)
{
    body_svc* s = (body_svc*)nj->svc;
    (void)dc;
    if (ea == AT_RESULT && size == 16) memcpy(s->result, src, 16);
    else if (ea >= AT_ROOM && size <= ROOM_END - ea && !s->full && (uint64_t)s->q->firstContact + (ea - AT_ROOM) + size <= s->q->contactsRoom)
        memcpy(s->q->contacts + s->q->firstContact + (ea - AT_ROOM), src, size);
}

static int narrow_on(void) { return wws_nmod_mode() == 1 && wws_nmod_enabled(213) && wws_nmod_find(213) != NULL; }
static int query_on(void) { return wws_nmod_mode() == 1 && wws_nmod_enabled(220) && wws_nmod_find(220) != NULL; }

static void narrow(pc_narrow* q)
{
    static const wws_nmod* m;
    if (!m) m = wws_nmod_find(213);
    q->touchedCount = 0; q->stamp = 0; q->firstContact = 0; q->count = 0; q->status = 0; q->declined = 1;
    if (!m || q->nshapes > MAX_SHAPES) return;
    wws_njob nj;
    body_svc s;
    memset(&nj, 0, sizeof nj);
    wws_njob_services(&nj);
    s.q = q; s.game = nj.read; s.full = 0;
    memcpy(s.record, q->record, 0x80);
    B32(s.record + 0x64, q->nshapes);
    B32(s.record + 0x68, q->programBytes);
    B32(s.record + 0x6C, AT_CURSOR); B32(s.record + 0x70, ROOM_END); B32(s.record + 0x74, AT_RESULT); B32(s.record + 0x78, 0x20000u);
    memcpy(s.shapes, q->shapes, 4u * q->nshapes);
    memset(s.shapes + 4u * q->nshapes, 0, 16);
    memset(s.list, 0, sizeof s.list);
    B32(s.list, 0x80); B32(s.list + 4, AT_RECORD);
    B32(s.list + 8, (4u * q->nshapes + 15u) & ~15u); B32(s.list + 12, AT_SHAPES);
    B32(s.list + 16, (q->programBytes + 15u) & ~15u); B32(s.list + 20, q->program);
    nj.module = 213; nj.spu = ~0u;
    nj.buf[1].used = nj.buf[1].load = nj.buf[1].list = 1;
    nj.buf[1].ea = AT_LIST; nj.buf[1].size = 32;
    nj.read = body_read; nj.put = body_put; nj.atomic_add = body_add; nj.svc = &s;
    wws_touch t = { q->touched, 0, q->touchedRoom };
    t_wws_touch = q->touched ? &t : NULL;
    const int ran = m->run(&nj);
    t_wws_touch = NULL;
    if (ran != 1) return;
    q->declined = 0;
    q->touchedCount = t.n;
    q->stamp = H32(s.result + 4);
    q->status = s.result[8];
    q->count = (uint16_t)(s.result[10] << 8 | s.result[11]);
}

static int query(uint32_t record, uint32_t segments, uint32_t segmentBytes, uint32_t program, uint32_t programBytes)
{
    static const wws_nmod* m;
    if (!m) m = wws_nmod_find(220);
    if (!m) return 0;
    wws_njob nj;
    body_svc s;                                  /* (only its list and the game's reader) */
    memset(&nj, 0, sizeof nj);
    wws_njob_services(&nj);
    s.q = NULL; s.game = nj.read; s.full = 0;
    memset(s.list, 0, sizeof s.list);
    B32(s.list, 0x90); B32(s.list + 4, record);
    B32(s.list + 8, segmentBytes); B32(s.list + 12, segments);
    B32(s.list + 16, (programBytes + 15u) & ~15u); B32(s.list + 20, program);
    nj.module = 220; nj.spu = ~0u;
    nj.buf[1].used = nj.buf[1].load = nj.buf[1].list = 1;
    nj.buf[1].ea = AT_LIST; nj.buf[1].size = 32;
    nj.read = body_read; nj.svc = &s;            /* results go to game memory: the callbacks read them there */
    return m->run(&nj) == 1;
}

/* the world clock may not be linked in (its file belongs to another track): then its places stay 0 */
extern int wc_on(void) __attribute__((weak));
extern int wc_tier(uint32_t) __attribute__((weak));
extern int wc_due(uint32_t, float*) __attribute__((weak));
extern void wc_promote(uint32_t, float) __attribute__((weak));
extern uint32_t wc_serial(uint32_t) __attribute__((weak));
extern void wc_lead(uint32_t, uint32_t) __attribute__((weak));
extern void wc_steady(uint32_t, float) __attribute__((weak));
extern void wc_forget(uint32_t) __attribute__((weak));
extern void wc_enter(float) __attribute__((weak));
extern void wc_leave(void) __attribute__((weak));

void pc_phys_host_fill(pc_phys_host* t)
{
    t->narrow_on = narrow_on; t->narrow = narrow;
    t->query_on = query_on; t->query = query;
    t->wc_on = wc_on; t->wc_tier = wc_tier; t->wc_due = wc_due; t->wc_promote = wc_promote; t->wc_serial = wc_serial;
    t->wc_lead = wc_lead; t->wc_steady = wc_steady; t->wc_forget = wc_forget; t->wc_enter = wc_enter; t->wc_leave = wc_leave;
}
