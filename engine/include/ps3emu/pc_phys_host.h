/* pc_phys_host.h -- what the engine gives the game module for its physics (natives/main/pc_physics*.cpp).
 *
 * One import (ps3_module.h, ABI 12) hands over a table of functions:
 *   - batches: a loop's indices run on the job pool's threads and on the caller, with one event at the end. No job
 *     descriptors, no guest memory, no polling (libs/spurs/pc_batch.c);
 *   - the narrow phase of one body and one segment query as plain function calls on host records (the native cores of
 *     the PS3's jobs 213 and 220, libs/spurs/pc_phys_host.c);
 *   - the world clock's functions (libs/game/inf2_worldclock.h), absent (0) while no clock is linked in. */
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*pc_batch_fn)(void* arg, uint32_t index);

/* One body against the world: the inputs as job 213 reads them (big-endian), in host memory */
typedef struct pc_narrow {
    const uint8_t* record;                       /* 0x80 bytes (job 213's P; +0x6C..+0x78 are not looked at) */
    const uint8_t* shapes;                       /* the shapes' addresses, 4 * nshapes bytes */
    uint32_t nshapes;
    uint32_t program, programBytes;              /* the body's filter program: game address, bytes (0: none) */
    uint8_t* contacts;                           /* the batch's contact room, 256 bytes a contact, shared */
    volatile uint32_t* contactsUsed;             /* bytes taken of it (atomic) */
    uint32_t contactsRoom;
    uint32_t* touched;                           /* every object the walk met, before any filter (0: not wanted) */
    uint32_t touchedRoom;
    /* out */
    uint32_t touchedCount;                       /* may be more than the room: the list is then not whole */
    uint32_t stamp;                              /* the signature of the set of candidates */
    uint32_t firstContact;                       /* where its contacts start in `contacts` (bytes) */
    uint16_t count;
    uint8_t status;                              /* not 0: ran over; the game's own sweep has to find the contacts */
    uint8_t declined;                            /* 1: an input this code does not take; nothing found out */
} pc_narrow;

typedef struct pc_phys_host {
    uint32_t size;                               /* sizeof(pc_phys_host) */
    /* fn(arg, 0..n-1), in any order, on the caller and the pool; returns when all are done */
    void (*run)(pc_batch_fn fn, void* arg, uint32_t n);
    /* the same without waiting. begin: 0 = no room for one more (run them yourself); grow: indices up to n exist now;
     * end: helps, waits for the event, closes it */
    uint32_t (*begin)(pc_batch_fn fn, void* arg, uint32_t n);
    void (*grow)(uint32_t batch, uint32_t n);
    void (*end)(uint32_t batch);
    uint32_t (*threads)(void);                   /* pool threads that can help (0: the caller does it all) */
    int (*narrow_on)(void);                      /* job 213 may run as PC code (PS3_NATIVE_CULL, PS3_NATIVE_J213) */
    void (*narrow)(pc_narrow*);
    int (*query_on)(void);                       /* the same for job 220 */
    /* one query: its record's address (0x90 bytes, as 0x298FF4 makes it), the segments, the filter program. 0: declined,
     * nothing written */
    int (*query)(uint32_t record, uint32_t segments, uint32_t segmentBytes, uint32_t program, uint32_t programBytes);
    /* the world clock (0 = not in this build): inf2_worldclock.h's functions of the same names */
    int (*wc_on)(void);
    int (*wc_tier)(uint32_t object);
    int (*wc_due)(uint32_t object, float* dt);
    void (*wc_promote)(uint32_t object, float seconds);
    uint32_t (*wc_serial)(uint32_t object);
    void (*wc_lead)(uint32_t object, uint32_t lead);
    void (*wc_steady)(uint32_t object, float seconds);
    void (*wc_forget)(uint32_t object);
    void (*wc_enter)(float dt);
    void (*wc_leave)(void);
} pc_phys_host;

const pc_phys_host* pc_phys_host_table(void);

/* libs/spurs/wws_runner.c: n tickets for the pool's threads, each a call of pc_batch_help(); 0 = no pool */
uint32_t wws_pool_lend(uint32_t n);
uint32_t wws_pool_threads(void);
void pc_batch_help(void);

#ifdef __cplusplus
}
#endif
