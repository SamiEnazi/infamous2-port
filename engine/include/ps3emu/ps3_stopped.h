/* ps3_stopped.h -- [debug] no frame for 3 seconds: where every thread is, once a run, into the report folder
 * (runtime/diag/ps3_stopped.c). */
#ifndef PS3_STOPPED_H
#define PS3_STOPPED_H
#ifdef __cplusplus
extern "C" {
#endif
void ps3_stopped_start(void);                           /* once, at the start: a thread that sleeps */
void ps3_stopped_dir(const char* dir);                  /* where the text goes (a path as fopen takes it); before that only the log has it */
void ps3_stopped_mkdir(const char* dir);                /* vk_overlay_debug.inc: the folder and what is above it */
void ps3_stopped_hold(int on);                          /* (shader-once) 1: the port itself holds the picture (the loading screen waits for the shaders): no stop; 0: it goes on */
int  ps3_stopped_seen(void);                            /* 1 = it wrote one in this run */
#ifdef __cplusplus
}
#endif
#endif
