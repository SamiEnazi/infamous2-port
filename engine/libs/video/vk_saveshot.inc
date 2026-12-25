/* vk_saveshot.inc -- the picture of a save: the last good pictures of the WORLD, 640x360, without the HUD
 * (included by rsx_vulkan_backend.c behind vk_upscale.inc; asked for with pc_saveshot_get, include/ps3emu/pc_saves.h).
 *
 * A save is made from the pause menu or behind a black fade, so the picture is taken beforehand, while the game is played:
 * every 1.5 s, at the game's final composite. That is the one draw that puts the finished 3D picture (light, particles,
 * blur, colours) into the display buffer; the HUD, the hints, the damage vignette, the fade to black and the pause menu are
 * drawn over it afterwards. The draw engine knows its program (PS3_ASPECT_HUD_AFTER) and says so (set_composite); the
 * upscalers and the anti-aliasing run at the same place, and the picture is taken behind them.
 *
 * What it costs: one time in ~200 frames a few commands (halve the picture until it is small, copy it into a buffer the CPU
 * can read). Nothing waits: the frame's own fence, which is waited for anyway, says when the copy is there. Everything is
 * made ahead (vk_ss_tick, at the title). The log writer's thread looks at the pixels; the JPEG is made by who asks.
 *
 * What counts as the world (all of it; a picture too few is better than a wrong one):
 *   - a composite: videos, the title and loading screens have none
 *   - Cole's own update runs (ps3_hud_world_running): not in the pause menu, the map, a dialog that stops the game
 *   - the player's camera (ps3_title_view.h): not in a cutscene of the game's engine
 *   - no cutscene file is open
 *   - for 0.7 s already, and still 0.5 s after the picture: what was taken as the world stopped is thrown away, so a kept
 *     picture is always at least 0.5 s older than the pause or the fade that came
 *   - it is not black or of one colour, and the finished frame at 64 places is not much darker than the picture (a fade over it)
 *
 *   state   IDLE -> RECORDED (in a frame's commands) -> DONE (its fence passed) -> TAKE (0.5 s later, the world still runs)
 *           -> BUSY (the log writer copies it into ordinary memory) -> IDLE
 * All but the last two steps are the drawing thread's. The kept pictures are ordinary memory: they outlive a new swapchain,
 * a new resolution and a lost device.
 *
 * PS3_SAVE_PICTURES=0: none of this. PS3_SAVESHOT_TEST=<file.jpg> (tests): the picture a save would get now, every 5 s, as
 * <file>_00.jpg, <file>_01.jpg ..., with a line in the log for each, and one for each picture looked at. */
#include "ps3emu/pc_saves.h"
#include "ps3emu/ps3_title_view.h"
#include "pc_jpeg.h"

enum { SS_IDLE, SS_RECORDED, SS_DONE, SS_TAKE, SS_BUSY };
enum { SS_W = PC_SAVESHOT_W, SS_H = PC_SAVESHOT_H, SS_STEPS = 4, SS_PROBE = 8 /* x 8 places */, SS_KEEP = 3,
       SS_EVERY_MS = 1500, SS_SETTLE_MS = 700, SS_HOLD_MS = 500, SS_GAP_MS = 350 };
#define SS_BYTES ((VkDeviceSize)SS_W * SS_H * 4u)

typedef struct { unsigned char* rgb; unsigned long long t; u32 mean, n; } ss_pic;     /* n = 0: none in it */
static struct {
    int on;                                     /* 0 also: something it needs could not be made */
    void (*composite)(void*, int);              /* the backend's own set_composite */
    volatile int state;
    /* the drawing thread's */
    vk_buffer buf;                              /* the small picture, then the 64 places of the finished frame */
    vk_image out, step[SS_STEPS];               /* 640x360; the halvings before it */
    u32 n_step, w, h, want_w, want_h, said_w, said_h;   /* made for a w x h picture; the size to make them for; what the settings say */
    VkFence fence;
    int probe_due, probed;
    u32 comp;                                   /* this frame's composite draws into this target */
    unsigned long long t_pic, t_next, t_ran, t_since, t_woke;   /* the picture; the next one; the world's last frame, its first */
    /* the log writer's, and pc_saveshot_get's under the lock */
    ss_pic keep[SS_KEEP];
    u32 n_kept;
    char test[500];
    unsigned long long t_test, t_test_wake; u32 n_test;
    u64 cpu_ns, n_taken;
} s_ss;
#ifdef _WIN32
static SRWLOCK s_ss_lock = SRWLOCK_INIT;
static void vk_ss_lock(void)   { AcquireSRWLockExclusive(&s_ss_lock); }
static void vk_ss_unlock(void) { ReleaseSRWLockExclusive(&s_ss_lock); }
#else
static pthread_mutex_t s_ss_lock = PTHREAD_MUTEX_INITIALIZER;
static void vk_ss_lock(void)   { pthread_mutex_lock(&s_ss_lock); }
static void vk_ss_unlock(void) { pthread_mutex_unlock(&s_ss_lock); }
#endif
extern unsigned long long ps3_ms_now(void);     /* cellGcmSys.c */
int ps3_hud_world_running(void);                /* rsx_draw_engine.c */
int inf2_movie_playing(void);                   /* libs/game/inf2_movie_skip.c */

static int  vk_ss_state(void)        { return __atomic_load_n(&s_ss.state, __ATOMIC_ACQUIRE); }
static void vk_ss_state_set(int st)  { __atomic_store_n(&s_ss.state, st, __ATOMIC_RELEASE); }
static void vk_ss_wake(unsigned long long now) { s_ss.t_woke = now; vk_aio_write(VK_AIO_ERR, "", 0, 1); }

/* ---- made ahead, between frames ---------------------------------------------------------------------------------- */
/* the 16:9 middle of a w x h picture */
static void vk_ss_crop(u32 w, u32 h, u32* cw, u32* ch)
{
    *cw = w; *ch = h;
    if ((u64)w * SS_H > (u64)h * SS_W) *cw = (u32)((u64)h * SS_W / SS_H);
    else *ch = (u32)((u64)w * SS_H / SS_W);
}
/* a buffer the CPU reads fast (cached), else what the backend's other buffers use */
static int vk_ss_buffer(vk_buffer* b, VkDeviceSize size)
{
    const VkBufferCreateInfo bci = { .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, .size = size,
                                     .usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT, .sharingMode = VK_SHARING_MODE_EXCLUSIVE };
    const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    VkMemoryRequirements req;
    u32 type;
    memset(b, 0, sizeof *b);
    if (pvkCreateBuffer(s_vk.device, &bci, NULL, &b->buf) == VK_SUCCESS) {
        pvkGetBufferMemoryRequirements(s_vk.device, b->buf, &req);
        if (!vk_find_memory_type(req.memoryTypeBits, want, &type)) {
            const VkMemoryAllocateInfo mai = { .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, .allocationSize = req.size, .memoryTypeIndex = type };
            if (pvkAllocateMemory(s_vk.device, &mai, NULL, &b->mem) == VK_SUCCESS &&
                pvkBindBufferMemory(s_vk.device, b->buf, b->mem, 0) == VK_SUCCESS &&
                pvkMapMemory(s_vk.device, b->mem, 0, VK_WHOLE_SIZE, 0, &b->ptr) == VK_SUCCESS) {
                b->size = size; b->coherent = 1;
                return 0;
            }
        }
        vk_buffer_free_idle(b);
    }
    if (!vk_create_host_buffer(b, size, VK_BUFFER_USAGE_TRANSFER_DST_BIT)) return 0;
    vk_buffer_free_idle(b);
    return -1;
}
static int vk_ss_image(vk_image* im, u32 w, u32 h)
{
    if (!vk_create_image(im, VK_FORMAT_R8G8B8A8_UNORM, w, h,
                         VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                         VK_IMAGE_ASPECT_COLOR_BIT)) return 0;
    vk_destroy_image(im);
    return -1;
}
/* 0 = ready for w x h */
static int vk_ss_make(u32 w, u32 h)
{
    for (u32 i = 0; i < s_ss.n_step; i++) vk_destroy_image(&s_ss.step[i]);   /* (kept until the frames that use them are done) */
    s_ss.n_step = 0; s_ss.w = s_ss.h = 0;
    if (!s_ss.buf.buf && vk_ss_buffer(&s_ss.buf, SS_BYTES + (VkDeviceSize)SS_PROBE * SS_PROBE * 4u)) return -1;
    if (!s_ss.out.img && vk_ss_image(&s_ss.out, SS_W, SS_H)) return -1;
    u32 cw, ch;
    vk_ss_crop(w, h, &cw, &ch);
    while ((cw > 2u * SS_W || ch > 2u * SS_H) && s_ss.n_step < SS_STEPS) {
        cw = (cw + 1u) / 2u; ch = (ch + 1u) / 2u;
        if (vk_ss_image(&s_ss.step[s_ss.n_step], cw, ch)) return -1;
        s_ss.n_step++;
    }
    s_ss.w = w; s_ss.h = h;
    return 0;
}
/* vk_cb_present, everything of the frame drawn: the images for the size the picture has now (made at the title, and again
 * after a change of the resolution) */
static void vk_ss_composite(VkImage src, u32 w, u32 h);
static void vk_ss_tick(void)
{
    if (!s_ss.on) return;
    if (s_ss.comp) {                                                /* nothing was drawn behind the composite: no HUD in the frame */
        s_ss.comp = 0;
        vk_ss_composite(vk_disp_img()->img, vk_disp_w(), vk_disp_h());
    }
    const u32 w = s_up.on ? s_up.w : vk_res_px_x(s_vk.width), h = s_up.on ? s_up.h : vk_res_px(s_vk.height);
    if (w != s_ss.said_w || h != s_ss.said_h) { s_ss.said_w = s_ss.want_w = w; s_ss.said_h = s_ss.want_h = h; }
    if (s_ss.want_w != s_ss.w || s_ss.want_h != s_ss.h) {
        if (vk_ss_make(s_ss.want_w, s_ss.want_h)) {
            VK_LOG("[saveshot] no memory for the saves' pictures (%ux%u): off\n", s_ss.want_w, s_ss.want_h);
            s_ss.on = 0;
        }
    }
    if (__builtin_expect(s_ss.test[0] != 0, 0)) {                   /* the test's picture is due while nothing is drawn too */
        const unsigned long long now = ps3_ms_now();
        if (now - s_ss.t_test_wake >= 1000u) { s_ss.t_test_wake = now; vk_aio_write(VK_AIO_ERR, "", 0, 1); }
    }
}

/* ---- in the frame ------------------------------------------------------------------------------------------------- */
static void vk_ss_to_host(void)
{
    const VkBufferMemoryBarrier hb = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_HOST_READ_BIT,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .buffer = s_ss.buf.buf, .offset = 0, .size = VK_WHOLE_SIZE };
    pvkCmdPipelineBarrier(s_vk.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, NULL, 1, &hb, 0, NULL);
}
/* `src` (w x h) has the finished 3D picture: small, into the buffer. 1 = recorded. */
static int vk_ss_take(VkImage src, u32 w, u32 h)
{
    if (!src || !s_batch.recording) return 0;
    if (w != s_ss.w || h != s_ss.h) { s_ss.want_w = w; s_ss.want_h = h; return 0; }   /* vk_ss_tick makes them */
    if (vk_begin()) return 0;                                       /* ends the open pass; the HUD's draws start one again */
    vk_gprof_stamp(GP_BGAP, s_ss.w, s_ss.h);
    vk_barrier_all();                                               /* the composite is written */
    VkImageMemoryBarrier ib[SS_STEPS + 1];                          /* ours: what was in them does not matter */
    for (u32 i = 0; i <= s_ss.n_step; i++)
        ib[i] = (VkImageMemoryBarrier){
            .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, .srcAccessMask = 0, .dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT,
            .oldLayout = VK_IMAGE_LAYOUT_UNDEFINED, .newLayout = VK_IMAGE_LAYOUT_GENERAL,
            .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED, .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
            .image = i < s_ss.n_step ? s_ss.step[i].img : s_ss.out.img, .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 } };
    pvkCmdPipelineBarrier(s_vk.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, s_ss.n_step + 1u, ib);
    /* never more than half in one step: a linear blit reads 2 x 2 pixels, further apart it would leave some out (shimmer) */
    u32 cw, ch;
    vk_ss_crop(s_ss.w, s_ss.h, &cw, &ch);
    VkOffset3D a0 = { (int32_t)((s_ss.w - cw) / 2u), (int32_t)((s_ss.h - ch) / 2u), 0 };
    VkOffset3D a1 = { a0.x + (int32_t)cw, a0.y + (int32_t)ch, 1 };
    VkImage from = src;
    const VkMemoryBarrier next = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT };
    for (u32 i = 0; i <= s_ss.n_step; i++) {
        const vk_image* const to = i < s_ss.n_step ? &s_ss.step[i] : &s_ss.out;
        const VkImageBlit b = {
            .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .srcOffsets = { a0, a1 },
            .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .dstOffsets = { { 0, 0, 0 }, { (int32_t)to->w, (int32_t)to->h, 1 } } };
        pvkCmdBlitImage(s_vk.cmd, from, VK_IMAGE_LAYOUT_GENERAL, to->img, VK_IMAGE_LAYOUT_GENERAL, 1, &b, VK_FILTER_LINEAR);
        pvkCmdPipelineBarrier(s_vk.cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &next, 0, NULL, 0, NULL);
        from = to->img;
        a0 = (VkOffset3D){ 0, 0, 0 }; a1 = b.dstOffsets[1];
    }
    const VkBufferImageCopy rg = { .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, .imageExtent = { SS_W, SS_H, 1 } };
    pvkCmdCopyImageToBuffer(s_vk.cmd, s_ss.out.img, VK_IMAGE_LAYOUT_GENERAL, s_ss.buf.buf, 1, &rg);
    vk_ss_to_host();
    vk_barrier_all();                                               /* the draws that follow write what was read here */
    vk_gprof_stamp(GP_BPASS, 4u * 4445u, s_ss.h);                   /* PS3RECOMP_VK_GPU_PROF: "bpass 17780x..." */
    s_ss.fence = s_vk.fence;                                        /* of this frame: also when it goes in parts */
    s_ss.probe_due = 1; s_ss.probed = 0;
    vk_ss_state_set(SS_RECORDED);
    return 1;
}
/* a frame's 3D picture is finished in `src` */
static void vk_ss_composite(VkImage src, u32 w, u32 h)
{
    const unsigned long long now = ps3_ms_now();
    if (ps3_title_view_gameplay(now) != 1 || !ps3_hud_world_running() || inf2_movie_playing()) return;
    if (now - s_ss.t_ran > SS_GAP_MS) s_ss.t_since = now;           /* it stood: a new start */
    s_ss.t_ran = now;
    int st = vk_ss_state();
    if (st == SS_DONE) {
        if (s_ss.t_pic < s_ss.t_since) { vk_ss_state_set(SS_IDLE); st = SS_IDLE; }       /* the world stopped right after it */
        else if (now - s_ss.t_pic >= SS_HOLD_MS) { vk_ss_state_set(SS_TAKE); vk_ss_wake(now); }
    } else if (st == SS_TAKE && now - s_ss.t_woke >= 250u) vk_ss_wake(now);              /* it was busy writing */
    if (st != SS_IDLE || now < s_ss.t_next || now - s_ss.t_since < SS_SETTLE_MS) return;
    const u64 t0 = ps3_ft_now();
    if (!vk_ss_take(src, w, h)) return;
    s_ss.t_pic = now; s_ss.t_next = now + SS_EVERY_MS;
    s_ss.cpu_ns += ps3_ft_now() - t0; s_ss.n_taken++;
}
/* rsx_draw_backend.set_composite in front of the backend's own: `on` = 0 comes with the first draw behind the composite */
static void vk_ss_set_composite(void* user, int on)
{
    s_ss.composite(user, on);                                       /* at 0: the upscaler, the anti-aliasing */
    if (!s_ss.on) return;
    if (on) { s_ss.comp = s_up.pending ? s_up.pending : s_ip.pending; return; }
    u32 t = s_ss.comp;
    s_ss.comp = 0;
    if (s_up.on && s_up.src == t && s_up.hi) t = s_up.hi;           /* the picture at the window's size */
    const vk_eng_obj* const o = t ? vk_eng_get(t, VK_ENG_COLOR) : NULL;
    if (o) vk_ss_composite(o->im.img, o->w, o->h);
}
/* The present, the finished frame in the display image: 64 places of it beside the picture taken in the same frame */
static void vk_ss_present(const vk_image* di, u32 w, u32 h)
{
    if (__builtin_expect(!s_ss.probe_due, 1)) return;
    s_ss.probe_due = 0;
    if (vk_ss_state() != SS_RECORDED || s_ss.fence != s_vk.fence || !di->img || w < SS_W / 2u || h < SS_H / 2u) return;
    u32 cw, ch;
    vk_ss_crop(w, h, &cw, &ch);
    VkBufferImageCopy rg[SS_PROBE * SS_PROBE];
    memset(rg, 0, sizeof rg);
    for (u32 i = 0; i < SS_PROBE * SS_PROBE; i++) {
        rg[i].bufferOffset = SS_BYTES + (VkDeviceSize)i * 4u;
        rg[i].imageSubresource = (VkImageSubresourceLayers){ VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        rg[i].imageOffset = (VkOffset3D){ (int32_t)((w - cw) / 2u + (2u * (i % SS_PROBE) + 1u) * cw / (2u * SS_PROBE)),
                                          (int32_t)((h - ch) / 2u + (2u * (i / SS_PROBE) + 1u) * ch / (2u * SS_PROBE)), 0 };
        rg[i].imageExtent = (VkExtent3D){ 1, 1, 1 };
    }
    const VkMemoryBarrier rd = { .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER, .srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT, .dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT };
    pvkCmdPipelineBarrier(s_vk.cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &rd, 0, NULL, 0, NULL);
    pvkCmdCopyImageToBuffer(s_vk.cmd, di->img, VK_IMAGE_LAYOUT_GENERAL, s_ss.buf.buf, SS_PROBE * SS_PROBE, rg);
    vk_ss_to_host();
    s_ss.probed = di->fmt == VK_FORMAT_B8G8R8A8_UNORM ? 2 : 1;
}
/* after a wait for `fence`: the copy is in the buffer */
static void vk_ss_fence_done(VkFence fence)
{
    if (__builtin_expect(vk_ss_state() != SS_RECORDED, 1) || s_ss.fence != fence) return;
    vk_invalidate(&s_ss.buf);
    s_ss.probe_due = 0;
    vk_ss_state_set(SS_DONE);
}

/* ---- the log writer's thread ---------------------------------------------------------------------------------------- */
static u32 vk_ss_luma(const unsigned char* p) { return (54u * p[0] + 183u * p[1] + 19u * p[2] + 128u) >> 8; }
static int vk_ss_byte_cmp(const void* a, const void* b) { return (int)*(const unsigned char*)a - (int)*(const unsigned char*)b; }
static void vk_ss_look(void)
{
    u32 k = 0;                                                      /* the place that is not one of the last two pictures */
    for (u32 i = 1; i < SS_KEEP; i++) if (s_ss.keep[i].n < s_ss.keep[k].n) k = i;
    ss_pic* const o = &s_ss.keep[k];
    if (!o->rgb && !(o->rgb = (unsigned char*)malloc((size_t)SS_W * SS_H * 3u))) return;
    const unsigned char* s = (const unsigned char*)s_ss.buf.ptr;
    unsigned char row[SS_W * 4], fin[SS_PROBE * SS_PROBE * 4], y[SS_PROBE * SS_PROBE], z[(SS_W / 8) * (SS_H / 8)];
    unsigned char* d = o->rgb;
    u32 nz = 0; u64 sum = 0;
    const u64 t0 = ps3_ft_now();
    for (u32 r = 0; r < SS_H; r++, s += sizeof row) {
        memcpy(row, s, sizeof row);                                 /* (that memory may be slow to read byte by byte) */
        for (u32 x = 0; x < SS_W; x++, d += 3) { d[0] = row[4u * x]; d[1] = row[4u * x + 1u]; d[2] = row[4u * x + 2u]; }
        if (r % 8u == 4u) for (u32 x = 4; x < SS_W; x += 8u) { const u32 l = vk_ss_luma(row + 4u * x); z[nz++] = (unsigned char)l; sum += l; }
    }
    const u32 mean = (u32)(sum / nz);
    qsort(z, nz, 1, vk_ss_byte_cmp);
    const u32 lo = z[nz / 20u], hi = z[nz - 1u - nz / 20u];
    const char* why = hi < 20u ? "nearly black" : hi - lo < 14u ? "one colour" : NULL;
    u32 fmean = 0, pmean = 0;
    if (s_ss.probed) {                                              /* the finished frame against it, at the same places */
        const int bgra = s_ss.probed == 2;
        u32 fs = 0, ps = 0;
        memcpy(fin, (const unsigned char*)s_ss.buf.ptr + SS_BYTES, sizeof fin);
        for (u32 i = 0; i < SS_PROBE * SS_PROBE; i++) {
            const unsigned char c[3] = { fin[4u * i + (bgra ? 2u : 0u)], fin[4u * i + 1u], fin[4u * i + (bgra ? 0u : 2u)] };
            y[i] = (unsigned char)vk_ss_luma(c); fs += y[i];
            ps += vk_ss_luma(o->rgb + 3u * ((size_t)((2u * (i / SS_PROBE) + 1u) * SS_H / (2u * SS_PROBE)) * SS_W + (2u * (i % SS_PROBE) + 1u) * SS_W / (2u * SS_PROBE)));
        }
        fmean = fs / (SS_PROBE * SS_PROBE); pmean = ps / (SS_PROBE * SS_PROBE);
        qsort(y, sizeof y, 1, vk_ss_byte_cmp);
        if (!why && pmean >= 6u && 20u * fmean < 11u * pmean) why = "a fade over it";
        else if (!why && y[sizeof y - 4u] - y[3] < 8) why = "the screen was one colour";
    }
    if (s_ss.test[0])
        vk_aio_printf(VK_AIO_ERR, "[saveshot] looked at: light %u (%u..%u), finished frame %u against %u%s, %llu taken, %.1f us of the drawing thread each, looked in %.1f ms: %s\n",
                      mean, lo, hi, fmean, pmean, s_ss.probed ? "" : " (not read)", (unsigned long long)s_ss.n_taken,
                      s_ss.n_taken ? (double)s_ss.cpu_ns / 1e3 / (double)s_ss.n_taken : 0.0,
                      (double)(ps3_ft_now() - t0) / 1e6, why ? why : "kept");
    if (why) return;
    vk_ss_lock();
    o->t = s_ss.t_pic; o->mean = mean; o->n = ++s_ss.n_kept;
    vk_ss_unlock();
    if (s_ss.n_kept == 1u) vk_aio_printf(VK_AIO_ERR, "[saveshot] the first picture of the world is kept (%ux%u -> %ux%u)\n", s_ss.w, s_ss.h, (u32)SS_W, (u32)SS_H);
}
static void vk_ss_test(void)
{
    const unsigned long long now = ps3_ms_now();
    if (now < s_ss.t_test) return;
    s_ss.t_test = now + 5000u;
    unsigned char* jpg = NULL; unsigned n = 0; char path[540]; int wrote = 0;
    const u64 t0 = ps3_ft_now();
    const int got = pc_saveshot_get(&jpg, &n);
    const double ms = (double)(ps3_ft_now() - t0) / 1e6;
    const char* dot = strrchr(s_ss.test, '.');
    snprintf(path, sizeof path, "%.*s_%02u.jpg", dot ? (int)(dot - s_ss.test) : (int)strlen(s_ss.test), s_ss.test, s_ss.n_test % 100u);
    FILE* f = got ? fopen(path, "wb") : NULL;
    if (f) { wrote = fwrite(jpg, 1, n, f) == n; fclose(f); }
    free(jpg);
    vk_aio_printf(VK_AIO_ERR, "[saveshot] test %02u: %s, %u bytes, made in %.1f ms, picture %u; the world's last frame %lld ms ago, view %d, runs %d, movie %d\n",
                  s_ss.n_test % 100u, !got ? "none yet" : wrote ? path : "NOT WRITTEN", n, ms, s_ss.n_kept, (long long)(now - s_ss.t_ran), ps3_title_view_gameplay(now),
                  ps3_hud_world_running(), inf2_movie_playing());
    if (s_gp.on > 0) {                                              /* PS3RECOMP_VK_GPU_PROF=1: what a picture costs the GPU */
        const u32 lab = GP_BPASS << 28 | 4445u << 14 | ((s_ss.h >> 2) & 0x3FFFu);
        for (u32 k = 0; k < s_gp.nk; k++)
            if (s_gp.klab[k] == lab && s_gp.kcnt[k])
                vk_aio_printf(VK_AIO_ERR, "[saveshot] GPU: %.3f ms a picture (%llu)\n", s_gp.kms[k] / (double)s_gp.kcnt[k], s_gp.kcnt[k]);
    }
    s_ss.n_test++;
}
/* each time the log writer wakes */
static void vk_ss_writer(void)
{
    int st = SS_TAKE;
    if (__atomic_compare_exchange_n(&s_ss.state, &st, SS_BUSY, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
        vk_ss_look();
        vk_ss_state_set(SS_IDLE);
    }
    if (__builtin_expect(s_ss.test[0] != 0, 0)) vk_ss_test();
}

/* ---- the saves ------------------------------------------------------------------------------------------------------ */
int pc_saveshot_get(unsigned char** jpg, unsigned* size)
{
    if (jpg) *jpg = NULL;
    if (size) *size = 0;
    if (!jpg || !size || !__atomic_load_n(&s_ss.n_kept, __ATOMIC_ACQUIRE)) return 0;
    unsigned char* const px = (unsigned char*)malloc((size_t)SS_W * SS_H * 3u);
    if (!px) return 0;
    vk_ss_lock();
    const ss_pic *a = NULL, *b = NULL;                              /* the newest, the one before it */
    for (u32 i = 0; i < SS_KEEP; i++) {
        const ss_pic* const p = &s_ss.keep[i];
        if (!p->n) continue;
        if (!a || p->n > a->n) { b = a; a = p; } else if (!b || p->n > b->n) b = p;
    }
    /* much darker than a moment before: the scene itself was going dark */
    if (a && b && a->t - b->t < 5000u && 5u * a->mean < 3u * b->mean) a = b;
    if (a) memcpy(px, a->rgb, (size_t)SS_W * SS_H * 3u);
    vk_ss_unlock();
    const int ok = a && pc_jpeg_save_mem(px, SS_W, SS_H, 3, 85, jpg, size);
    free(px);
    return ok;
}
/* Another world comes (a save was loaded, a new game begins): its first save must not get a picture of the old one. Any thread. */
void pc_saveshot_forget(void)
{
    vk_ss_lock();
    for (u32 i = 0; i < SS_KEEP; i++) s_ss.keep[i].n = 0;
    vk_ss_unlock();
}

/* The backend's init: what the draw engine calls at the composite. */
static void (*vk_ss_hook(void (*composite)(void*, int)))(void*, int)
{
    const char* e = getenv("PS3_SAVE_PICTURES");
    if (e && *e == '0') { VK_LOG("[saveshot] off (PS3_SAVE_PICTURES=0)\n"); return composite; }
    if (!vk_aio_start()) { VK_LOG("[saveshot] off: they need the log writer (PS3RECOMP_LOG_ASYNC=0)\n"); return composite; }
    const char* t = getenv("PS3_SAVESHOT_TEST");
    if (t && *t && strlen(t) < sizeof s_ss.test) snprintf(s_ss.test, sizeof s_ss.test, "%s", t);
    s_ss.composite = composite; s_ss.on = 1;
    VK_LOG("[saveshot] on: a picture of the world every %.1f s for the saves (PS3_SAVE_PICTURES=0: none)\n", SS_EVERY_MS / 1000.0);
    return vk_ss_set_composite;
}
/* The device goes, idle already. The kept pictures stay: a save made on the way out still gets one. */
static void vk_ss_shutdown(void)
{
    s_ss.on = 0; s_ss.probe_due = 0;
    int st = vk_ss_state();
    for (int ms = 0;;) {                                            /* the log writer may be reading the buffer (~1 ms) */
        if (st == SS_BUSY) {
            if (++ms > 2000) return;                                /* stuck: the process is ending, leave it all */
#ifdef _WIN32
            Sleep(1);
#else
            usleep(1000);
#endif
            st = vk_ss_state();
            continue;
        }
        if (__atomic_compare_exchange_n(&s_ss.state, &st, SS_IDLE, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) break;
    }
    for (u32 i = 0; i < SS_STEPS; i++) if (s_ss.step[i].img || s_ss.step[i].view) vk_destroy_image_real(&s_ss.step[i]);
    if (s_ss.out.img || s_ss.out.view) vk_destroy_image_real(&s_ss.out);
    vk_buffer_free_idle(&s_ss.buf);
    s_ss.n_step = 0; s_ss.w = s_ss.h = s_ss.said_w = s_ss.said_h = 0;
}
