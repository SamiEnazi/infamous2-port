/* inf2_frameclock.h -- the length of a frame as the game gets it (PS3_PC_FRAMECLOCK, default 1). Pure arithmetic, no guest memory:
 * inf2_rthread.c wires it, tests/test_frameclock.c proves it.
 *
 * The game's clock 0x89610 measures from its last call to this one. A picture is shown at an even beat (a cap, a display), the
 * calls come when the frame before was built, so the measured lengths wobble while the pictures do not: the camera and everything
 * that moves goes a longer and a shorter way in equal times. Here the clock follows the calls the way a flywheel does:
 *   - s is the time the game has been given, t the time of the call; s goes on by the usual length `est` and takes an eighth of
 *     what is between it and t each frame, never further from t than 5 ms or three tenths of a frame;
 *   - so no time is lost or made: s stays at t, and the sum of the lengths is the time that went by;
 *   - a frame twice as long or half as long as usual is no wobble: it is given as it was; four of seven like that are the new
 *     usual length;
 *   - after half a second (a load, a stop) it starts anew.
 * The game cuts a frame at 1/15 s and drops the rest, as on the PS3. In a scene, whose voices play in real time, what was cut is
 * given back at a quarter more speed until it is paid (`owed`); in play it is dropped (it was given back at double speed). */
#ifndef INF2_FRAMECLOCK_H
#define INF2_FRAMECLOCK_H

typedef struct {
    double t, s, est, owed, want, d[7];
    int run, at;
} fclk;

#define FCLK_LONG   0.5         /* s: no frame, a stop */
#define FCLK_NEAR   0.005       /* s: the furthest s is from t */
#define FCLK_REPAY  0.25
#define FCLK_OWED   0.25        /* s: more than this is dropped */

/* what the game made of the last want (its clamp; or the clock was read a little later than we did) */
static inline void fclk_used(fclk* f, double used, int scene)
{
    if (!f->run || !(f->want > 0.0) || !(used >= 0.0 && used < 1.0)) return;
    const double more = used - f->want;
    if (more > 0.0) f->s += more;
    else if (scene && more < -0.0002) f->owed -= more;
    if (!scene || f->owed > FCLK_OWED) f->owed = 0.0;
}

/* a call at `now` (s): the length to give the game, or < 0 = the game's own measure (the first call, a stop) */
static inline double fclk_step(fclk* f, double now, int scene)
{
    const double d = now - f->t;
    f->t = now;
    f->at = f->at < 6 ? f->at + 1 : 0;
    if (!f->run || !(d > 0.0 && d < FCLK_LONG)) {
        f->run = now == now;
        f->s = now; f->est = 0.0; f->owed = 0.0; f->want = -1.0;
        return -1.0;
    }
    if (!(f->est > 0.0)) { f->est = d; for (int i = 0; i < 7; i++) f->d[i] = d; }
    f->d[f->at] = d;
    double mid = d;
    for (int i = 0; i < 7; i++) {
        int below = 0, same = 0;
        for (int k = 0; k < 7; k++) { below += f->d[k] < f->d[i]; same += f->d[k] == f->d[i]; }
        if (below <= 3 && below + same > 3) { mid = f->d[i]; break; }
    }
    if (mid > 1.3 * f->est || mid < 0.77 * f->est) f->est = mid;
    const int odd = d > 2.0 * f->est || d < 0.5 * f->est;
    double s;
    if (odd) s = f->s + d;
    else {
        s = f->s + f->est;
        s += (now - s) * 0.125;
    }
    const double lim = 0.3 * f->est < FCLK_NEAR ? 0.3 * f->est : FCLK_NEAR;
    if (s < now - lim) s = now - lim;
    if (s > now + lim) s = now + lim;
    if (s < f->s + 0.25 * d) s = f->s + 0.25 * d;       /* never 0: a length of 0 is the game's pause */
    if (!odd) f->est += (d - f->est) * 0.0625;
    double want = s - f->s;
    f->s = s;
    if (scene && f->owed > 0.0) {
        const double p = f->owed < FCLK_REPAY * want ? f->owed : FCLK_REPAY * want;
        f->owed -= p;
        want += p;
    }
    return f->want = want;
}
#endif
