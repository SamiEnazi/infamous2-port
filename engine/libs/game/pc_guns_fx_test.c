/* pc_guns_fx_test.c -- PS3_PC_GUNS_FX_TEST: a made-up street with made-up shots, to tune the look without the shooting and to make the
 * same pictures again and again (tests/guns, engine/libs/video/tests/test_pc_guns_fx_vk.c). The bullets are the real ones
 * (pc_guns_core.h); only the walls, the floor and the one who is hit are not there in the game's world.
 *
 * The street: x ahead, y left, z up, the corner under the first camera. Floor z = 0, walls y = +-600, the end x = 1800 (far: 4500),
 * somebody at 1150 (far: 3600). Every letter plays for STEP seconds:
 *   z Zap into the wall   e Zap into somebody, then his head, then he goes down   p Pinball   t Tripwire: two, the fence, he walks in
 *   d no energy           a the arm, aiming and still    Capitals: the same, far away
 *   m M16Hz: three plain, then a loaded one that jumps over three people   c ColeRay: the ball, it holds them, it bursts
 *   s Bolt Action's laser through two people into the wall   o the same through the scope */
#include "pc_guns_core.h"
#include "pc_guns_fx.h"

unsigned long long ps3_ms_now(void);
#define STEP 3.0

static const char* s_steps; static int s_on = -1;
int pc_guns_fx_test_on(void)
{
    if (__builtin_expect(s_on < 0, 0)) { const char* e = getenv("PS3_PC_GUNS_FX_TEST"); s_steps = e; s_on = e && *e && *e != '0'; if (s_on) fprintf(stderr, "[guns] made-up shots in front of the camera: %s\n", e); }
    return s_on;
}

static struct {
    int ready; float at[3], x[3], y[3];             /* the street in the world */
    double start, last; int step; uint32_t frame, shots, dry; double shot_at;
    pcg_sim sim; pcg_rules rules; float foe[3], foes[2][3], back; int n_foe; int hits, fired; char kind;
} T;
static int ray(void* u, const float a[3], const float b[3], uint32_t skip, pcg_hit* h)
{
    (void)u;
    float d[3]; pcg_sub(d, b, a);
    float best = 1.0001f;
    const struct { float n[3], w; } wall[4] = { { { 0, 0, 1 }, 0 }, { { 0, -1, 0 }, -600 }, { { 0, 1, 0 }, -600 }, { { -1, 0, 0 }, -T.back } };
    for (int i = 0; i < 4; i++) {
        const float dn = pcg_dot(d, wall[i].n); if (!(dn < -1e-6f)) continue;
        const float t = (wall[i].w - pcg_dot(a, wall[i].n)) / dn;
        if (t > 1.0e-4f && t < best) { best = t; memset(h, 0, sizeof *h); memcpy(h->n, wall[i].n, 12); pcg_mad(h->at, a, d, t); }
    }
    for (uint32_t who = 7; who < 7u + (uint32_t)T.n_foe; who++) {      /* somebody: an upright pipe of 28 cm, 180 high */
        const float* const f = who == 7 ? T.foe : T.foes[who - 8u];
        if (skip == who) continue;
        const float ox = a[0] - f[0], oy = a[1] - f[1], A = d[0] * d[0] + d[1] * d[1], B = ox * d[0] + oy * d[1], C = ox * ox + oy * oy - 28.0f * 28.0f, D = B * B - A * C;
        if (!(A > 1e-6f) || !(D > 0)) continue;
        const float t = (-B - sqrtf(D)) / A, z = a[2] + d[2] * t;
        if (t > 0 && t < best && z > 0 && z < 180) { best = t; memset(h, 0, sizeof *h); pcg_mad(h->at, a, d, t); h->n[0] = (ox + d[0] * t) / 28.0f; h->n[1] = (oy + d[1] * t) / 28.0f; h->object = who; h->enemy = 1; h->head = z > 152; }
    }
    return best <= 1.0f;
}
static int hurt(void* u, uint32_t o, const float f[3], const float at[3], const float n[3], const float d[3], float pts, float push, int w, int b)
{ (void)u; (void)f; (void)at; (void)n; (void)d; (void)pts; (void)push; (void)w; (void)b; if (o < 7) return PC_HIT_WORLD; T.hits++; return PC_HIT_ENEMY | (T.kind == 'e' && T.hits % 3 == 0 ? PC_HIT_DEFEATED : 0); }
static int frame_of(void* u, uint32_t o, float m[12]) { (void)u; (void)o; (void)m; return 0; }

static void out_of(const float p[3], float o[3]) { for (int k = 0; k < 3; k++) o[k] = T.at[k] + T.x[k] * p[0] + T.y[k] * p[1] + (k == 2 ? p[2] : 0); }
static void turned(const float p[3], float o[3]) { for (int k = 0; k < 3; k++) o[k] = T.x[k] * p[0] + T.y[k] * p[1] + (k == 2 ? p[2] : 0); }

void pc_guns_fx_test_play(const pc_gfx_view* w, double now, const char* steps, pc_guns_fx_play* o)
{
    if (!steps) steps = s_steps ? s_steps : "zeptdaZEPT";
    if (now < 0) now = (double)ps3_ms_now() * 0.001;
    if (!T.ready || now < T.last) {
        memset(&T, 0, sizeof T);
        T.ready = 1; T.start = T.last = now; T.step = -1;
        pcg_defaults(&T.rules);
        for (int k = 0; k < 3; k++) T.x[k] = w->ahead[k];
        T.x[2] = 0; const float x[3] = { 1, 0, 0 }; pcg_unit(T.x, x);
        T.y[0] = -T.x[1]; T.y[1] = T.x[0];
        memcpy(T.at, w->eye, 12); T.at[2] -= 175.0f;
    }
    const double t = now - T.start;
    const int at = (int)(t / STEP); const double in = t - (double)at * STEP;
    const char c = steps[at % (int)strlen(steps)];
    const int far_ = c >= 'A' && c <= 'Z';
    static const float muzzle0[3] = { 330, 3, 139 }, cole[3] = { 262, 38, 0 };
    if (at != T.step) {                             /* a new step: nothing is left of the last one */
        T.step = at; T.kind = (char)(c | 32); T.hits = T.fired = 0;
        T.back = far_ ? 4500.0f : 1800.0f; T.shot_at = -10;
        pcg_sim_reset(&T.sim); T.sim.now = T.start + (double)at * STEP;
    }
    const int crowd = strchr("mcso", T.kind) != 0; T.n_foe = crowd ? 3 : 1;
    T.foe[0] = far_ ? 3600.0f : 1150.0f; T.foe[1] = T.kind == 'e' ? (float)-70 : -260.0f; T.foe[2] = 0;
    if (T.kind == 't') T.foe[1] = -330.0f + 170.0f * (float)in;       /* he walks through the fence */
    if (T.kind == 'z') T.foe[1] = 420.0f;
    const float f0 = far_ ? 3000.0f : 1000.0f;
    if (T.kind == 's' || T.kind == 'o') { T.foe[0] = f0; T.foe[1] = -60; T.foes[0][0] = f0 + 380; T.foes[0][1] = -76; T.foes[1][0] = f0 + 250; T.foes[1][1] = 260; }
    if (T.kind == 'm') { T.foe[0] = f0; T.foe[1] = -120; T.foes[0][0] = f0 + 330; T.foes[0][1] = 330; T.foes[1][0] = f0 + 560; T.foes[1][1] = -330; }
    if (T.kind == 'c') {                /* the ball drags them (here by hand) */
        const float k = 0.75f * pcg_clamp((float)(in - 1.05) / 0.9f, 0, 1), to[2] = { f0, -40 }, from[3][2] = { { f0 + 90, -390 }, { f0 + 420, 260 }, { f0 - 130, 330 } };
        for (int i = 0; i < 3; i++) { float* const f = i ? T.foes[i - 1] : T.foe; for (int c_ = 0; c_ < 2; c_++) f[c_] = from[i][c_] + (to[c_] - from[i][c_]) * k; }
    }
    const pcg_world W = { .ray = ray, .hurt = hurt, .frame = frame_of };
    const pcg_foe foe[3] = { { 7, { T.foe[0], T.foe[1], 90 } }, { 8, { T.foes[0][0], T.foes[0][1], 90 } }, { 9, { T.foes[1][0], T.foes[1][1], 90 } } };
    pcg_begin(&T.sim, now, foe, T.n_foe);
    const int gun = T.kind == 'm' ? PC_GUN_M16HZ : T.kind == 'c' ? PC_GUN_COLERAY : T.kind == 's' || T.kind == 'o' ? PC_GUN_BOLTACTION : PC_GUN_SHORT_FUSE;
    float load = 0;
    float look[3] = { T.back, -90, 190 };
    static const float hold[] = { 0.40f, 0.62f, 0.84f, 1.06f, 1.28f, 1.50f };
    int due = 0, bullet = PC_BULLET_ZAP;
    if (T.kind == 'z') { due = T.fired < 6 && in >= hold[T.fired]; look[1] = -150.0f + 55.0f * (float)T.fired; look[2] = 120.0f + 25.0f * (float)T.fired; }
    else if (T.kind == 'e') { due = T.fired < 3 && in >= 0.4 + 0.7 * T.fired; look[0] = T.foe[0]; look[1] = T.foe[1]; look[2] = T.fired == 1 ? 168.0f : 118.0f; }
    else if (T.kind == 'p') { bullet = PC_BULLET_PINBALL; due = T.fired < 2 && in >= 0.4 + 1.1 * T.fired; look[0] = far_ ? 3000.0f : 1300.0f; look[1] = T.fired ? -600.0f : 600.0f; look[2] = 150; }
    else if (T.kind == 't') { bullet = PC_BULLET_TRIPWIRE; due = T.fired < 2 && in >= 0.3 + 0.55 * T.fired; look[0] = T.foe[0]; look[1] = T.fired ? -600.0f : 600.0f; look[2] = T.fired ? 95.0f : 70.0f; }
    else if (T.kind == 'm') { due = T.fired < 4 && in >= (T.fired < 3 ? 0.3 + T.fired / 14.0 : 1.4); look[0] = T.foe[0]; look[1] = T.foe[1]; look[2] = 118; if (in > 0.55 && in < 1.4) load = pcg_clamp((float)(in - 0.55) / 0.8f, 0, 1); }
    else if (T.kind == 'c') { due = T.fired < 1 && in >= 0.4; look[0] = f0; look[1] = -40; look[2] = 60; }
    else if (T.kind == 's' || T.kind == 'o') { due = T.fired < 2 && in >= 0.4 + 1.4 * T.fired; look[0] = T.foe[0]; look[1] = T.fired ? 30.0f : -60.0f; look[2] = T.fired ? 150 : 118; }
    if (due) {
        pcg_aim aim; memset(&aim, 0, sizeof aim);
        memcpy(aim.muzzle, muzzle0, 12); aim.ahead[0] = 1;
        const float eye[3] = { 0, 0, 175 }; float to[3], d[3]; pcg_sub(d, look, eye); pcg_mad(to, eye, d, 1.3f);
        aim.hits = ray(0, eye, to, 0, &aim.under); memcpy(aim.aim, aim.hits ? aim.under.at : to, 12);
        const double when = T.start + (double)at * STEP + (T.kind == 'z' ? hold[T.fired] : T.kind == 'e' ? 0.4 + 0.7 * T.fired : T.kind == 'p' ? 0.4 + 1.1 * T.fired : T.kind == 'm' ? (T.fired < 3 ? 0.3 + T.fired / 14.0 : 1.4) :
                                                            T.kind == 'c' ? 0.4 : T.kind == 's' || T.kind == 'o' ? 0.4 + 1.4 * T.fired : 0.3 + 0.55 * T.fired);
        if (T.kind == 'm' && T.fired == 3) pcg_fire_loaded(&T.sim, &W, &T.rules, gun, &aim, 1.0f, when);
        else pcg_fire(&T.sim, &W, &T.rules, gun, bullet, &aim, when);
        T.shot_at = when; T.shots++; T.fired++;
    }
    if (T.kind == 'd' && T.fired < 3 && in >= 0.4 + 0.6 * T.fired) { T.dry++; T.fired++; }
    pcg_step(&T.sim, &W, &T.rules);

    memset(o, 0, sizeof *o);
    pc_guns_state* s = &o->st;
    s->frame = ++T.frame; s->dt = (float)(now - T.last); s->time = now; T.last = now;
    s->weapon = gun; s->out = 1; s->out_time = 5; s->aiming = 1; s->aim_time = 5; s->energy = 1; s->charge = load; s->scoped = T.kind == 'o'; s->zoom = s->scoped ? 4.0f : 1.0f;
    s->bullet = T.kind == 'p' ? PC_BULLET_PINBALL : T.kind == 't' ? PC_BULLET_TRIPWIRE : PC_BULLET_ZAP;
    s->shot_count = T.shots; s->shot_age = T.shot_at > 0 ? (float)(now - T.shot_at) : 1.0e9f; s->shot_strength = 1; s->dry_count = T.dry;
    s->refire = pcg_clamp(s->shot_age * T.rules.w[gun].rate, 0, 1);
    float r[3] = { T.back, look[1], look[2] }; out_of(r, s->reticle);
    for (int k = 0; k < 3; k++) s->reticle[k] = w->eye[k] + w->ahead[k] * 1500.0f;          /* the tick belongs in the middle */
    out_of(cole, s->cole); s->cole_yaw = atan2f(T.x[1], T.x[0]) * 57.29578f;
    memcpy(s->cam_eye, w->eye, 12); memcpy(s->cam_right, w->right, 12); memcpy(s->cam_up, w->up, 12); memcpy(s->cam_ahead, w->ahead, 12); memcpy(s->cam_tan, w->tan, 8);
    const float ahead[3] = { 1, -0.02f, 0 };
    out_of(muzzle0, o->muzzle); turned(ahead, o->dir); out_of(T.foe, o->foe); o->more = T.n_foe > 1; out_of(T.foes[0], o->foes[0]); out_of(T.foes[1], o->foes[1]); memcpy(o->cole, s->cole, 12); o->back = T.back; o->step = c;
    o->n = T.sim.n_shot;
    for (int i = 0; i < o->n; i++) { pc_shot* e = &o->shot[i]; *e = T.sim.shot[i]; float v[3]; memcpy(v, e->a, 12); out_of(v, e->a); memcpy(v, e->b, 12); out_of(v, e->b); memcpy(v, e->dir, 12); turned(v, e->dir); }
}
