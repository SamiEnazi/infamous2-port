/* job218_aim_hand.h -- "Cole with pistol" (pose setting gun_hand = 1 with gun = 1, included by job218_aim.h): the gun always
 * in his right hand, moved by the game's own animation; no pose of ours on the arm. Nothing is computed about the hand:
 * per rig (found by the hash of its parent table: Cole's outfits share one rig, Kessler has his own) the pose file holds
 *   - the right hand's finger joints' local turns, taken from a frame of the game's own job where his fist is closed on the
 *     Amp's handle (tools/gun_fist.py reads them from a PS3_AMP_AIM_DUMP of a melee recording),
 *   - the gun's place against the hand joint, fitted on that same fist (tools/gun_fist.py, checked in Blender and the game),
 *   - the two joints the Amp's model hangs on (the back socket, the carried joint), which take the gun's place.
 * Every one of the rig's jobs: at the layer's point (the forward pass after op 15; the rig's later steps then run on the
 * fist) the finger joints get those turns; after the rig program the sockets go to the hand joint (x) the gun's place.
 * Anything not finite: the game's pose, whole. */
#ifndef JOB218_AIM_HAND_H
#define JOB218_AIM_HAND_H

SI int hand_on(void) { return amp_aim_gun() && amp_aim_pose()->gun_hand > 0.5f; }

/* the pose file's entry for this rig (NULL: none; then nothing of ours runs on it) */
static const amp_rig* hand_rig(const anim* a)
{
    if (a->tot < 100 || a->tot > AIM_MAXJ) return NULL;
    const amp_pose* P = amp_aim_pose();
    uint32_t h = 0;
    for (int r = 0; r < AMP_RIGS; r++) {
        const amp_rig* R = &P->rig[r];
        if (!R->hash || R->nf <= 0 || R->hand < 0) continue;
        if (!h) h = aim_hash(a->par, 2 * a->tot);
        if (R->hash == h) return R;
    }
    return NULL;
}
SI v4 hand_q(const float q[4]) { return norm4(V(q[0], q[1], q[2], q[3])); }

/* at the layer's point: the fingers as the game's own fist has them. 1: done */
static int aim_hand_pose(anim* a, const amp_rig* R)
{
    static int said;
    const uint32_t tot = a->tot;
    for (int i = 0; i < R->nf; i++) if (!aim_in(a, R->fj[i])) return 0;
    jnt* keep = (jnt*)room_for(&t_aim, sizeof(jnt) * 2 * (tot + 1));
    if (!keep) return 0;
    uint16_t ord[AIM_MAXJ]; uint8_t mark[AIM_MAXJ];
    const uint32_t n = aim_order(a, ord);
    if (n != tot || !aim_finite(a->lp, tot) || !aim_finite(a->mp, tot)) return 0;
    memcpy(keep, a->lp, sizeof(jnt) * (tot + 1)); memcpy(keep + tot + 1, a->mp, sizeof(jnt) * (tot + 1));
    if (!(said & 1)) { said |= 1; fprintf(stderr, "[amp-aim] Cole with pistol: rig %08X, %d finger joints from the game's own fist, the gun on joint %d\n", R->hash, R->nf, R->hand); }
    for (int i = 0; i < R->nf; i++) LP(a, R->fj[i])->q = hand_q(R->fq[i]);
    /* the model places: from each finger joint whose parent is not one of them, everything below it */
    for (int i = 0; i < R->nf; i++) {
        const int32_t p = parent(a, R->fj[i]);
        int inner = 0;
        for (int k = 0; k < R->nf; k++) inner |= R->fj[k] == p;
        if (inner) continue;
        to_model(a, R->fj[i]);
        aim_below(a, R->fj[i], ord, n, mark);
    }
    if (!aim_finite(a->lp, tot) || !aim_finite(a->mp, tot)) {
        memcpy(a->lp, keep, sizeof(jnt) * (tot + 1)); memcpy(a->mp, keep + tot + 1, sizeof(jnt) * (tot + 1));
        if (!(said & 2)) { said |= 2; fprintf(stderr, "[amp-aim] the fist came out with a value not finite: the game's pose kept\n"); }
        return 0;
    }
    return 1;
}

/* after the rig program: the Amp's model (the gun) on the hand joint, at the gun's place. done: the layer's point ran (else
 * the fingers are set here) */
static void aim_hand_place(anim* a, const amp_rig* R, int done)
{
    if (!done && !aim_hand_pose(a, R)) return;
    if (!aim_in(a, R->hand) || !aim_in(a, R->sheath) || !aim_in(a, R->carried)) return;
    if (!aim_finite(a->mp, a->tot)) return;                    /* a pose not finite stays the game's */
    const jnt* H = MP(a, R->hand);
    const v4 gq = hand_q(R->gq), gt = V(R->gt[0], R->gt[1], R->gt[2], 0);
    const v4 q = norm4(qmul(H->q, gq)), t = add4(H->t, qrot(H->q, gt));
    if (aim_bad4(q) || bad3(t)) return;
    const int32_t js[2] = { R->sheath, R->carried };
    for (int k = 0; k < 2; k++) { jnt* M = MP(a, js[k]); M->q = q; M->t = withw(t, M->t); }
    uint16_t ord[AIM_MAXJ]; uint8_t mark[AIM_MAXJ];
    const uint32_t n = aim_order(a, ord);
    if (n == a->tot) for (int k = 0; k < 2; k++) aim_below(a, js[k], ord, n, mark);
}

/* PS3_AMP_AIM_DUMP=<file>: every big rig's pose (and the Amp's) after its program, as the job hands it on: for
 * tools/gun_fist.py (the game's own fist) and the previews (the same joints the game draws). A record: "J2D1", the rig's
 * hash, tot, N, the job's time (u32 each), the root matrix (16 floats), then tot locals and tot model places (q, t, s:
 * 12 floats each). Little-endian */
static void aim_dump(const anim* a)
{
    if (a->tot > AIM_MAXJ || (a->tot < 100 && !aim_is_amp(a))) return;
    const size_t nb = 20 + 64 + 2 * 48 * (size_t)a->tot;
    uint8_t* b = room_for(&t_aim, nb);
    if (!b) return;
    const uint32_t hd[5] = { 0x3144324Au, aim_hash(a->par, 2 * a->tot), a->tot, a->N, (uint32_t)a->now };
    memcpy(b, hd, 20);
    for (int i = 0; i < 4; i++) _mm_storeu_ps((float*)(b + 20 + 16 * i), a->root.r[i]);
    memcpy(b + 84, a->lp, 48 * (size_t)a->tot);
    memcpy(b + 84 + 48 * (size_t)a->tot, a->mp, 48 * (size_t)a->tot);
    amp_aim_dump_write(b, nb);
}
#endif
