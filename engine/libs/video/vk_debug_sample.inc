/* vk_debug_sample.inc -- [debug] the debug tool (F4, pc_debug.h): one record a presented frame from the totals the play log
 * reads too, and the tool's screenshot. Included once by rsx_vulkan_backend.c. Only called while g_pc_debug_on. */
#include "../../include/ps3emu/pc_debug.h"

void ps3_gfs_totals(unsigned long long out[4]);         /* runtime/syscalls/sys_fs.c: reads, bytes, ns, opens */
void cellGcm_hattr_peek(unsigned long long* drain_ns, unsigned long long* sema_ns);      /* cellGcmSys.c */
double inf2_frame_last_ms(double* slice_ms);            /* libs/game/inf2_frame.c */
uint64_t inf2_rthread_main_wait_ns(void);               /* libs/game/inf2_rthread.c */
extern volatile unsigned long long g_ps3_pace_wait_us;

/* Before vk_playlog_frame: with the play log on, it takes most of these totals (they start at 0 each frame). */
static __attribute__((noinline)) void vk_debug_frame(void)
{
    enum { PIPES, PIPE_NS, SPV, SPV_NS, ALLOC, PWAIT, PWAIT_NS, FIF, TEX, TEX_B, TEX_NS, DRAIN, SEMA, SCREEN, CAP, READS, READ_B, READ_NS, MAIN_WAIT, N };
    static unsigned long long last[N];
    static u64 t_last;
    static int watched;
    const u64 now = ps3_ft_now();
    unsigned long long v[N], gfs[4], drain = 0, sema = 0;
    ps3_gfs_totals(gfs);
    cellGcm_hattr_peek(&drain, &sema);
    v[PIPES] = s_sc.pipes; v[PIPE_NS] = s_sc.pipe_ns; v[SPV] = s_sc.misses; v[SPV_NS] = s_sc.spv_ns; v[ALLOC] = s_alloc_n;
    v[PWAIT] = s_pa.wait_n; v[PWAIT_NS] = s_pa.wait_ns_sum; v[FIF] = s_ha.fif_ns + s_ha.flush_ns;
    v[TEX] = g_rsx_hattr.tex_new + g_rsx_hattr.tex_reup; v[TEX_B] = g_rsx_hattr.tex_bytes; v[TEX_NS] = g_rsx_hattr.tex_ns;
    v[DRAIN] = drain; v[SEMA] = sema; v[SCREEN] = __atomic_load_n(&s_pt.sum, __ATOMIC_RELAXED);
    v[CAP] = __atomic_load_n(&g_ps3_pace_wait_us, __ATOMIC_RELAXED);
    v[READS] = gfs[0]; v[READ_B] = gfs[1]; v[READ_NS] = gfs[2]; v[MAIN_WAIT] = inf2_rthread_main_wait_ns();
    const int first = !watched || now - t_last > 60000000000ull;
    watched = 1;
    pc_dbg_frame f;
    memset(&f, 0, sizeof f);
#define D(k) (v[k] >= last[k] ? v[k] - last[k] : v[k])
    f.t = (double)now / 1e9; f.ms = (float)((double)(now - t_last) / 1e6);
    double slice = 0.0;
    const double work = inf2_frame_last_ms(&slice), waited = (double)D(MAIN_WAIT) / 1e6;
    f.main_ms = (float)(work > waited ? work - waited : 0.0); f.slice_ms = (float)slice;
    f.gpu_wait_ms = (float)((double)D(FIF) / 1e6);
    const double busy = ((double)D(DRAIN) - (double)D(SEMA) - (double)D(FIF)) / 1e6;
    f.draw_ms = (float)(busy > 0.0 ? busy < f.ms ? busy : f.ms : 0.0);
    f.gpu_ms = s_drs.on ? (float)s_drs.last_gpu_ms : 0.0f;
    f.cap_ms = (float)((double)D(CAP) / 1e3); f.screen_ms = (float)((double)D(SCREEN) / 1e6);
    f.pipes = (u32)D(PIPES); f.pipe_ms = (float)((double)D(PIPE_NS) / 1e6); f.shaders = (u32)D(SPV); f.shader_ms = (float)((double)D(SPV_NS) / 1e6);
    f.pipe_waits = (u32)D(PWAIT); f.pipe_wait_ms = (float)((double)D(PWAIT_NS) / 1e6); f.allocs = (u32)D(ALLOC);
    f.tex = (u32)D(TEX); f.tex_mb = (float)((double)D(TEX_B) / 1048576.0); f.tex_ms = (float)((double)D(TEX_NS) / 1e6);
    f.reads = (u32)D(READS); f.read_mb = (float)((double)D(READ_B) / 1048576.0); f.read_ms = (float)((double)D(READ_NS) / 1e6);
#undef D
    f.draws = rsx_vulkan_backend_guest_draws();
    memcpy(last, v, sizeof last);
    if (s_pl.state == 1) {                              /* the play log clears these after this */
        last[FIF] = last[TEX] = last[TEX_B] = last[TEX_NS] = last[DRAIN] = last[SEMA] = 0;
    }
    t_last = now;
    if (first) { pc_dbg_reset(); return; }
    pc_dbg_frame_done(&f);
}

/* The tool's picture beside its report: what the next present shows (the log writer makes the PNG). 1 = asked for. */
int vk_debug_shot(const char* path)
{
    if (!path || !*path || strlen(path) >= sizeof s_shot_ask.path) return 0;
    if (__atomic_load_n(&s_shot_ask.on, __ATOMIC_ACQUIRE)) return 0;     /* the last one is not taken yet */
    if (!vk_aio_start()) return 0;
    snprintf(s_shot_ask.path, sizeof s_shot_ask.path, "%s", path);
    __atomic_store_n(&s_shot_ask.on, 1, __ATOMIC_RELEASE);
    s_aio.poll = vk_shot_poll;
    vk_aio_write(VK_AIO_ERR, "", 0, 1);                 /* wake the writer into its 50 ms rhythm */
    return 1;
}

/* where the game's picture is in the window: left, top, right, bottom, 0..1 */
void vk_debug_picture(float part[4]) { memcpy(part, s_pic_part, sizeof s_pic_part); }
