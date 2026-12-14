/* (native/gfx textures, 2026-12-09) The lock, wake-up and thread of the draw engine's texture converter
 * (PS3_PC_TEXPREP, rsx_draw_engine.c): one lock, one condition, one detached thread. Here so the engine file
 * keeps out of windows.h. */
#ifdef _WIN32
#include <windows.h>
static SRWLOCK s_lk = SRWLOCK_INIT;
static CONDITION_VARIABLE s_cv = CONDITION_VARIABLE_INIT;
void rsx_tp_lock(void) { AcquireSRWLockExclusive(&s_lk); }
void rsx_tp_unlock(void) { ReleaseSRWLockExclusive(&s_lk); }
void rsx_tp_wait(void) { SleepConditionVariableSRW(&s_cv, &s_lk, INFINITE, 0); }
void rsx_tp_wake(void) { WakeConditionVariable(&s_cv); }
static void* (*s_fn)(void*);
static DWORD WINAPI tp_main(LPVOID a) { s_fn(a); return 0; }
int rsx_tp_thread(void* (*fn)(void*))
{
    s_fn = fn;
    HANDLE t = CreateThread(NULL, 0, tp_main, NULL, 0, NULL);
    if (!t) return 0;
    SetThreadPriority(t, THREAD_PRIORITY_BELOW_NORMAL);   /* behind the game's own threads */
    CloseHandle(t);
    return 1;
}
#else
#include <pthread.h>
static pthread_mutex_t s_lk = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_cv = PTHREAD_COND_INITIALIZER;
void rsx_tp_lock(void) { pthread_mutex_lock(&s_lk); }
void rsx_tp_unlock(void) { pthread_mutex_unlock(&s_lk); }
void rsx_tp_wait(void) { pthread_cond_wait(&s_cv, &s_lk); }
void rsx_tp_wake(void) { pthread_cond_signal(&s_cv); }
int rsx_tp_thread(void* (*fn)(void*))
{
    pthread_t t;
    if (pthread_create(&t, NULL, fn, NULL) != 0) return 0;
    pthread_detach(t);
    return 1;
}
#endif
