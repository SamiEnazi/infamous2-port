/* rigdump.c -- rigdump.exe <recording>: a rig's joints in the pose system's order: class, reach, parent, skin use */
#include "jrec218.h"
#include "../../engine/libs/game/pose/pose_eval.c"
pp_count g_pp_count; int g_pp_lod = 1, g_pp_share = 0, g_pp_bake = 1;
static const uint8_t* my_read(void* me, uint32_t ea, uint32_t n) { (void)me; return (uint64_t)ea + n < 0x100000000ull && have(ea, n ? n : 1) ? vm + ea : NULL; }
#pragma clang attribute push(__attribute__((target("avx2,fma,sse4.1,bmi,bmi2,popcnt"))), apply_to = function)
int main(int c, char** v)
{
    vm = VirtualAlloc(0, 0x100000000ull, MEM_RESERVE, PAGE_READWRITE);
    wws_njob nj; if (!jr_load(v[1], &nj)) return 1;
    pp_io io = { my_read, NULL, NULL }; int why;
    pp_rig* r = rig_make(&io, nj.buf[1].ea, nj.buf[1].size, &why);
    if (!r) { printf("no rig %d\n", why); return 1; }
    printf("N %u tot %u mirror %u switch %u\n", r->N, r->tot, r->nmirror, r->nswitch);
    /* what the last forward pass that makes a joint hangs it on */
    static int fk[513]; for (int i = 0; i < 513; i++) fk[i] = -2;
    for (uint32_t i = 0; i < r->nstep; i++) if (r->step[i].op == 3) for (uint32_t k = 0; k < r->step[i].n; k++) fk[r->step[i].pair[k].c] = r->step[i].pair[k].p == TOP ? -1 : r->step[i].pair[k].p;
    for (uint32_t j = r->N; j < r->tot; j++) printf("extra %u up %d fk %d over %d\n", j, r->up[j], fk[j], r->over[j]);
    printf("steps:");
    for (uint32_t i = 0; i < r->nstep; i++) {
        const pp_step* s = &r->step[i]; uint16_t from[64];
        printf(" %u", s->op);
        if (s->op >= 5 && s->op <= 7) { int n = step_sources(s, r->tot, from, 64); printf("{%d <-", RH(s->at + 2)); for (int k = 0; k < n; k++) printf(" %u", from[k]); printf("}"); }
        if (s->op == 8) { const uint8_t* p = s->at; const uint32_t n = p[1], nj = n + p[2]; const uint8_t* jl = p + 8 + 8 * (uint32_t)p[3] + 16 * RU(p + 4); printf("{%u+%u ch %u:", n, p[2], p[3]); for (uint32_t k = 0; k < nj; k++) printf(" %u", RU(jl + 2 * k)); printf("}"); }
        if (s->op == 3 || s->op == 4) { printf("("); for (uint32_t k = 0; k < s->n; k++) printf("%u<%d ", s->pair[k].c, s->pair[k].p == TOP ? -1 : s->pair[k].p); printf(")"); }
    }
    printf("\n");
    for (uint32_t j = 0; j < r->N; j++) {
        uint32_t d = 0; for (int a = r->up[j]; a >= 0; a = r->up[a]) d++;
        float t[4], b[4]; _mm_storeu_ps(t, r->rest[j].t); _mm_storeu_ps(b, r->bind[r->slot[j]].r[3]);
        printf("%*s%u up %d over %d%s cls %u reach %.1f slot %u t(%.1f %.1f %.1f) at (%.0f %.0f %.0f) twin %u\n", d * 2, "", j, r->up[j], r->over[j], fk[j] == r->up[j] ? "" : fk[j] == -2 ? " NOFK" : " FKOTHER", r->cls[j], r->reach[j], r->slot[j], t[0], t[1], t[2], b[0], b[1], b[2], r->twin[j]);
    }
    return 0;
}
#pragma clang attribute pop
