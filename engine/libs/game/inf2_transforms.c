/* inf2_transforms.c -- where the world tick meets the transform pass (inf2_transforms.h). */
#include "inf2_transforms.h"

static inf2_xf_fn s_begin, s_end;

void inf2_xf_install(inf2_xf_fn begin, inf2_xf_fn end) { s_begin = begin; s_end = end; }

void inf2_xf_begin(inf2_xf_list* l)
{
    if (l->n <= 0) return;
    if (s_begin) { s_begin(l); return; }
    if (l->due)
        for (int32_t k = 0; k < l->n; k++) {
            const int32_t p = l->parents[k];
            if (!l->due[k] && p >= 0 && p < k && l->due[p]) l->due[k] = 1;
            if (!l->due[k]) l->done[k] = 1;
        }
}
void inf2_xf_end(inf2_xf_list* l) { if (s_end && l->n > 0) s_end(l); }
