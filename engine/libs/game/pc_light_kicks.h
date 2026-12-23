/* pc_light_kicks.h -- light jobs that would do nothing are not started (pc_light_kicks.c, PS3_PC_LIGHT_JOBS). */
#ifndef PC_LIGHT_KICKS_H
#define PC_LIGHT_KICKS_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
void pc_light_kicks_install(void);                      /* one line in inf2_dlogic_install */
/* the occluder gather's kick (0x483450): the job's header, its planes and its items in guest memory. 0 = the job would write
 * nothing: no job, no count on the manager's cell, the record's token stays as the caller made it (-1) */
int  pc_light_gather_wanted(uint32_t head, uint32_t planes, uint32_t items);
#ifdef __cplusplus
}
#endif
#endif
