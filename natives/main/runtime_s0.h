/* S0, the game's shared runtime, as PC code (work/maps/main-thread-systems-plan.md section 3.1): the heap, the frame
 * allocators, the 128-byte arena, the job ring's queue push, copies, and small containers every other system calls.
 *
 *   runtime_heap.cpp    the heap (dlmalloc 2.8.3 mspaces, the game's light mutex taken inline), the chain of small
 *                       functions in front of it, the frame allocators (marks + blocks) and the arena
 *   runtime_leaves.cpp  memmove, copies beyond a page, and small container functions
 *
 * Each part has its own switch (main_thread.cpp kGroups, groups 20-29). The guest entry points keep their contract:
 * guest addresses, return values, the frame allocators' LIFO order, the heap's own data in the game's format (another
 * function of the game - memalign, realloc, calloc - still runs translated on the same heap, under the same lock). */
#pragma once
#include "game_memory.h"
#include "ps3emu/ppu_hooks.h"

namespace game {

enum : int {
    kHeapGroup = 20,        /* PS3_PC_HEAP: mspace_malloc / mspace_free and the functions in front of them */
    kFrameAllocGroup = 21,  /* PS3_PC_FRAMEALLOC: allocator_push_block / allocator_pop_block (blocks kept) */
    kArenaGroup = 22,       /* PS3_PC_ARENA: the 128-byte arena of the draw instances (0x473CEC / 0x473C10 / 0x2FA488) */
    kJobRingGroup = 23,     /* PS3_PC_JOBRING: the job queue's push (0x54D348) inside job_push 0x38B644, the halves' swap */
    kCopiesGroup = 24,      /* PS3_PC_COPIES: memmove, and memory_copy (MAIN1) without its declines */
    kLeavesGroup = 25,      /* PS3_PC_RTLEAVES: small container functions (handles, lists, arrays, the stream ring) */
};
bool groupOn(int group);                                         /* main_thread.cpp: the group's switch */

/* ---- runtime_heap.cpp ---- */
bool heap_malloc(ppu_context*);                                  /* 00632160 mspace_malloc(ms, bytes) */
bool heap_free(ppu_context*);                                    /* 0063132C mspace_free(ms, mem) */
void heap_malloc_check(ppu_context*, ppu_hook_body);
void heap_free_check(ppu_context*, ppu_hook_body);
void gheap_malloc(ppu_context*);                                 /* 006346BC (bytes): the global heap 0xBA3650 */
void gheap_free(ppu_context*);                                   /* 00634690 (mem) */
void free_slow(ppu_context*);                                    /* 004CF080 (mem) -> 0x634690 */
void alloc_desc(ppu_context*);                                   /* 004CF35C (&{bytes, alignment}) */
void alloc_min4(ppu_context*);                                   /* 004CF4A0 (bytes) */
void alloc_dispatch(ppu_context*);                               /* 004CEDF0 (allocator, desc): vtable +0x14 */
void free_dispatch(ppu_context*);                                /* 004CEDEC / 004CEB5C (allocator, &{mem, bytes}): vtable +0xC */
Addr heapAllocGlobal(ppu_context*, uint32_t bytes, uint32_t alignment);   /* 0x4CF2FC's work (malloc / memalign) */
void heapFreeGlobal(ppu_context*, Addr mem);                     /* 0x4CF080's work (free_ptr's slow side) */

void frame_push(ppu_context*);                                   /* 004CF5A4 allocator_push_block(allocator) */
void frame_pop(ppu_context*);                                    /* 004CF884 allocator_pop_block(allocator) */
void frame_pop_check(ppu_context*, ppu_hook_body);

void arena_alloc_atomic(ppu_context*);                           /* 00473C10 */
void arena_alloc_128(ppu_context*);                              /* 00473CEC */
void acquire_buffer(ppu_context*);                               /* 002FA488 */

void runtime_heap_report();                                      /* counts, with PS3_PC_MAIN1_CHECK's table */
void arenaTraceOn(); uint64_t arenaTraceSeq(); void arenaTraceShow(Addr at, uint64_t since);   /* the S1 check: who fetched a program copy where */
void runtime_heap_install();                                     /* main_thread.cpp's install(): switches read */

/* ---- runtime_leaves.cpp ---- */
bool copyGuest(Addr to, Addr from, uint32_t bytes);              /* a copy that does not overlap (false: it does) */
bool memory_copy_any(ppu_context*);                              /* 00626900 memcpy(to, from, bytes) */
bool memory_move(ppu_context*);                                  /* 00626EC4 memmove(to, from, bytes) */
void memcpy_check(ppu_context*, ppu_hook_body);
void memmove_check(ppu_context*, ppu_hook_body);
void heap_ptr_to_index_fast(ppu_context*);                       /* 004E84D4 */
void nth_linked_node(ppu_context*);                              /* 00100E48 */
void resolve_pointer_handle(ppu_context*);                       /* 0021E904 */
void resolve_pointer_handle_check(ppu_context*, ppu_hook_body);
void array_insert_at(ppu_context*);                              /* 006AD358 */
void array_find_dword(ppu_context*);                             /* 006460F8 */
bool ringbuf_write(ppu_context*);                                /* 005D5948 */
void runtime_leaves_report();

}   /* namespace game */
