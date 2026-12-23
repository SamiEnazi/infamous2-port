/*
 * The one place that ends the process (runtime/platform/host_exit.cpp).
 *
 * exit() is called while the game's threads, the SPU workers and the engine's
 * own workers still run: nothing here can stop them from outside. The atexit
 * handlers are written for that. What the C runtime does after them is not: it
 * closes every file, deletes its locks, runs the static destructors and unloads
 * the DLLs under those threads. One that prints at that moment ends in the
 * runtime's invalid-parameter crash (0xC0000409), one that reads or writes a
 * file of its own takes a deleted lock (0xC0000005 in ntdll, write to 0x24).
 * So the last handler ends the process itself, before any of that.
 */
#ifndef PS3EMU_HOST_EXIT_H
#define PS3EMU_HOST_EXIT_H

#ifdef __cplusplus
extern "C" {
#endif

/* First line of main(): registers the last handler (atexit runs them in
 * reverse order, so the first one registered is the last one run). Without it
 * ps3_host_end is a plain exit(). */
void ps3_host_exit_arm(void);

/* Ends the process with `code`, or with the restart / update status the
 * launcher waits for (ps3_host_exit_status). From any thread; the first caller
 * ends it, any later one waits for the end. Does not return. In this order:
 *   1. every atexit handler (statistics, log and play-log writers, the pipeline
 *      workers' stop and the recipes' save, the settings);
 *   2. the files' buffers and the log relay written out;
 *   3. a save being written finished (at most 10 s);
 *   4. the process ended at once: TerminateProcess on itself, _exit elsewhere.
 * A handler that hangs does not keep the process: after PS3_EXIT_LIMIT_MS
 * (default 30000, 0 = no limit) it is ended with the same status. */
#if defined(__GNUC__) || defined(__clang__)
__attribute__((noreturn))
#endif
void ps3_host_end(int code);

/* The player asked to close the game (ps3_host_quit): from now on the process ends within PS3_QUIT_LIMIT_MS (default
 * 20000, 0 = no limit), whatever hangs on the way; a save being written gets up to 10 s more. After two thirds of it
 * the log says where every thread is. Returns at once; only the first call counts. */
void ps3_host_quit_limit(void);

#ifdef __cplusplus
}
#endif
#endif
