/* guard.h -- gaps between the arrays of a job's work memory. In the sanitizer build (tools/njob_fuzz) nobody may touch them,
 * so that running past one array into the next is caught; in the game they are not there. */
#ifndef NATIVE_GUARD_H
#define NATIVE_GUARD_H
#ifdef NJOB_GUARDS
#include <sanitizer/asan_interface.h>
#define GUARD(n) _Alignas(16) uint8_t guard_##n[64];
#define GUARD_ON(j, n) __asan_poison_memory_region((j)->guard_##n, 64)
#else
#define GUARD(n)
#define GUARD_ON(j, n) ((void)0)
#endif
#endif
