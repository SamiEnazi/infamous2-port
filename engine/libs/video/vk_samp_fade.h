/* vk_samp_fade.h -- the finest level of detail a sampler may read, as the samplers' key has it.
 *
 * The game fades a streamed texture's new level in by its sampler's lower limit, in steps of 1/256: each step is a sampler, times
 * the wraps, the filters and the last levels, and samplers live until the backend ends. A few places more after every death or
 * load, without end. From a quarter of the room on a fade goes in sixteenths, towards the coarser level, so never to one that is
 * not there yet; whole levels stay as they are. */
#ifndef VK_SAMP_FADE_H
#define VK_SAMP_FADE_H
static inline float vk_samp_fade(float min_lod, unsigned made, unsigned room)
{
    if (made < room / 4u || !(min_lod > 0.0f) || min_lod >= 16.0f) return min_lod;
    const float x = min_lod * 16.0f; const int n = (int)x;
    return (float)((float)n < x ? n + 1 : n) * (1.0f / 16.0f);
}
#endif
