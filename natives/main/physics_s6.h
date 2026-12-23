/* S6, physics + collision, as PC code (native/sys6; work/maps/main-thread-systems-plan.md 3.7, physics-rewrite.md).
 *
 * Group 70 PS3_PC_QUERIES (collision_queries.cpp): the collision-query kick 0x298FF4 (job 220, 25-67 a frame from ten
 *   callers: ground probes, particles, aim rays ...) and the query drain 0x29A8EC (4 a frame).
 *   - The kick: the game's record, job description and pending node, word for word, but the manager is started (its
 *     "flush", 0x38AC78) at the drain only (native/left1; PS3_PC_S6_FLUSHN=n: also every n-th job, sys6 had 8), not
 *     once a job.
 *   - The drain: the game's walks the pending list from its head, runs the callback of each query whose job is done,
 *     skips the others and starts again from the head until the list is empty (a busy poll of every token, many
 *     passes). Here: the pending flushes go out first, then the list is taken from its head in order, each query's
 *     job WAITED for (0x38B43C: the native job runner sleeps on it and runs queued jobs meanwhile), its callback run as
 *     the game runs it. Same callbacks with the same arguments, in kick order instead of completion order (the PS3's
 *     order depended on SPU timing); no restart passes, no iterator registration (the head is read again after each
 *     callback, so a callback that cancels or adds queries is handled as the game's iterator fix-ups handle it).
 * Group 71 PS3_PC_BODYKICKS (collision_queries.cpp): the physics body-job kick 0x4BB2D0 (62-133 a frame from 0x4B902C),
 *   word for word; inside 0x4B902C's kick loop (physics_step.cpp) the flush goes out every PS3_PC_S6_FLUSHN jobs and
 *   once after the loop (PS3_PC_S6_BODY_FLUSHN, default 8; PS3_PHYS_FLUSHN=8 measured: the step's time unchanged, physics-rewrite.md).
 * Group 72 PS3_PC_PAIRSOLVE (pair_solver.cpp): the contact solver's driver 0x4BB070 (2 a frame from the world tick):
 *   bodies gathered, islands (union-find with the game's path compression), sorted with the game's qsort but keys read
 *   once (the translated comparator 0x4B7650 ran 30-805 times a frame), the islands' contacts gathered (0x4B7690) and
 *   filtered (0x4BAB04) here; the game's solver 0x4B9FCC, partition 0x4B8D80 and slot functions are called.
 * Group 73 PS3_PC_STREAMPOLL (collision_queries.cpp): 0x1E2810, "is this stream request finished" (1 a frame from the
 *   handle refresh 0x1E73E4, also 4 other callers): the game takes the stream manager's lightweight mutex (an lv2
 *   call, blocking while the stream thread holds it) to read two words; here they are read directly (each is one
 *   aligned word; a late "not yet" is seen next frame, as with the lock taken a moment earlier).
 * Group 74 PS3_PC_LINKS (entity_links.cpp): 0x4A385C, an entity's connection codes (from 0x4A3ABC, every frame per
 *   connection list): the 3-bit code of each entry from the frame's id table, the game's 0x4A2EB4 only for a changed one.
 *
 * Check (PS3_PC_S6_CHECK=1, or the whole table's PS3_PC_MAIN1_CHECK=1): the kicks build their words dry before the
 * game's version runs and every word is compared where the game put it; the solver's islands, order, groups, gathered
 * contacts and filter decisions are compared with the game's as its own 0x4BB070 runs; the stream poll by its answer;
 * the drain (it cannot run twice) is counted.
 *
 * Group 75 PS3_PC_MESHCACHE (nav_mesh_cache.cpp, native/left1): 0x27632C, the queued obstacles' collision meshes (removed,
 *   rebuilt from faces and triangulated every frame, 3.4 / 2.2 / 3.7 a frame), as PC code that keeps an entity's mesh while
 *   everything its build reads is unchanged and nobody touched the mesh (0xD3E7C / 0xD40C8 / 0xD3844 / 0xD312C counted).
 * Queries' flushes (native/left1): with the native job runner the query kick does not flush at all; the drain flushes
 *   once (what is pending) before its waits. PS3_PC_S6_FLUSHN=n: every n-th job flushes too (sys6's 8). Safe for the
 *   reason sys6's every-8 was: the tail of every burst already waited for the drain; the ring's waits flush first and
 *   the native runner's waits claim queued jobs; nothing but the drain waits on a query's token. PS3_NATIVE_JOBS=0:
 *   one flush a job (SPURS's waits do not claim).
 *
 * On by default (2026-12-22, native/sys6): check crowd + fly 0 differences in every group (query kicks ~6% not compared:
 * the ring entry moved on by another thread first), NaN check crowd/fly/melee on v3 and v2 4C/8T no hit in 70-74,
 * melee black.py ok. Each group off with PS3_PC_<NAME>=0. */
#pragma once
#include "game_memory.h"
#include "ps3emu/ppu_hooks.h"

namespace game {

enum { kS6QueriesGroup = 70, kS6BodyKicksGroup = 71, kS6PairSolveGroup = 72, kS6StreamPollGroup = 73, kS6LinksGroup = 74, kS6MeshCacheGroup = 75 };   /* main_thread.cpp's kGroups (S6 has 70-79) */

void query_kick(ppu_context*);                          /* 00298FF4 the collision-query kick */
void query_drain(ppu_context*);                         /* 0029A8EC the pending queries' drain */
void body_job_kick(ppu_context*);                       /* 004BB2D0 a physics body's job */
void stream_request_done(ppu_context*);
void entity_links(ppu_context*);                        /* 004A385C an entity's connection codes (entity_links.cpp) */
void entity_links_check(ppu_context*, ppu_hook_body);
void s6_links_check_report();                 /* 001E2810 a stream request finished (or failed) */
void pair_solve_step(ppu_context*);                     /* 004BB070 the contact solver's driver */

/* group 75 PS3_PC_MESHCACHE (nav_mesh_cache.cpp, native/left1): the obstacles' collision meshes kept while their source is unchanged */
bool nav_mesh_rebuild(ppu_context*);                    /* 0027632C the queued obstacles' meshes rebuilt (false: the game's) */
bool nav_tri_remove(ppu_context*);                      /* 000D3E7C the triangulator's mesh of an id removed: counted, the game's */
bool nav_tri_add(ppu_context*);                         /* 000D40C8 a mesh added for an id: counted, the game's */
bool nav_tri_remap(ppu_context*);                       /* 000D3844 the triangulator's ids remapped: counted, the game's */
bool nav_tri_triangulate(ppu_context*);                 /* 000D312C a mesh triangulated: counted (outside 0x27632C), the game's */
void s6_mesh_cache_check_mode(bool on);
void s6_mesh_cache_check_report();

void query_kick_check(ppu_context*, ppu_hook_body);
void body_job_kick_check(ppu_context*, ppu_hook_body);
void pair_solve_check(ppu_context*, ppu_hook_body);
void s6_check_report();
void s6_kicks_check_report();

/* physics_step.cpp's kick loop (0x4B902C): the body kicks' flushes wait for the end of the loop (or every n-th) */
void s6_body_kicks_open();
void s6_body_kicks_close(ppu_context*);

}   /* namespace game */
