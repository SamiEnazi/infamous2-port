/* job_io.h -- what the whole-job functions share (native_jobs/job2xx.c): big-endian words, the inputs a list names, long
 * outputs. */
#ifndef NATIVE_JOB_IO_H
#define NATIVE_JOB_IO_H

#include "../wws_njob.h"
#include "guard.h"
#include <string.h>

static inline uint32_t R32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return __builtin_bswap32(v); }
static inline uint32_t R16(const uint8_t* p) { uint16_t v; memcpy(&v, p, 2); return __builtin_bswap16(v); }
static inline void W32(uint8_t* p, uint32_t v) { v = __builtin_bswap32(v); memcpy(p, &v, 4); }
static inline void W16(uint8_t* p, uint32_t v) { const uint16_t h = __builtin_bswap16((uint16_t)v); memcpy(p, &h, 2); }

/* the first reason bits of every job that uses this file */
enum { IO_LIST = 1, IO_EA = 2, IO_PARAM = 4, IO_SIZE = 8, IO_MEM = 16 };
#define IO_REASONS "LIST", "EA", "PARAM", "SIZE", "MEM"

static inline int io_decline(wws_njob* nj, uint32_t why, uint32_t ea, uint32_t size)
{
    nj->fallback |= why; nj->bad_ea = ea; nj->bad_size = size;
    return 0;
}

/* The pieces the buffer set's list names, one after the other in dst (each from a multiple of 16 on), as the job manager
 * loads them. Returns the bytes, 0 = declined. */
static inline uint32_t io_gather(wws_njob* nj, uint32_t set, uint8_t* dst, uint32_t cap)
{
    const wws_nbuf* b = &nj->buf[set];
    if (!b->used || !b->load || !b->list) { io_decline(nj, IO_LIST, b->ea, b->size); return 0; }
    const uint8_t* list = nj->read(nj, b->ea, b->size);
    if (!list) { io_decline(nj, IO_EA, b->ea, b->size); return 0; }
    uint32_t have = 0;
    for (uint32_t o = 0; o + 8 <= b->size; o += 8) {
        const uint32_t size = R32(list + o) & 0x7FFF, ea = R32(list + o + 4), at = have + (ea & 15);
        if (!size) continue;
        if (at + size > cap) { io_decline(nj, IO_SIZE, ea, size); return 0; }
        const uint8_t* s = nj->read(nj, ea, size);
        if (!s) { io_decline(nj, IO_EA, ea, size); return 0; }
        memcpy(dst + at, s, size);
        have = (at + size + 15) & ~15u;
    }
    if (!have) io_decline(nj, IO_LIST, b->ea, b->size);
    return have;
}

/* is the shared cursor there to be moved? (asked before anything is written) */
static inline int io_cursor(wws_njob* nj, uint32_t ea) { return !(ea & 3) && nj->read(nj, ea, 4) != NULL; }

/* a long output, in the 16 KB pieces a transfer has */
static inline void io_put(wws_njob* nj, uint32_t ea, const uint8_t* src, uint32_t size)
{
    for (uint32_t o = 0; o < size; o += 0x4000) nj->put(nj, ea + o, src + o, size - o < 0x4000 ? size - o : 0x4000, NULL);
}

#endif
