/* pc_fp_act.inc -- first person: what his hands do in the picture (part of pc_fp.c). The clips are our own (pc_fp_clips.inc); here is which one
 * runs, how one goes over into the next, and what comes on top of them: the hands trail a little when he looks round, his steps are the
 * game's own steps, a landing presses them up. What he hangs on he holds with the game's own hands (pc_fp_climb.h: when they go from one hold to the next,
 * and where the eye is then), and what he does with somebody stays the game's own movement: there the hands have to be where the game needs them. */
#include "pc_fp_clips.h"
#include "pc_fp_show.h"
#include "pc_fp_play.h"
#include "pc_guns.h"
enum { S_JUMP_PART = 0x118, S_JUMP_KIND = 0x120, S_JUMP = 408 };      /* part 4: he is about to catch something; kind 2 held up, 4 and 8 the thunder drop */
static struct {
    fpp p; int set;                                      /* the movements themselves (pc_fp_play.h) */
    float dt;                                            /* the game's time since the last picture */
    float shown[2 * FPC_N];
    float rate, mean, wide, d;                           /* his steps: how many of two of them a second, .. */
    soft lag[2]; float yaw, pitch;                       /* behind the view */
    float airy[2];                                       /* how far the air has each hand */
    fps_show show;                                       /* the current he plays with */
    pc_gun_move shot; float muzzle[3], way[3]; uint32_t frame;      /* the gun: its parts as the game has them; where its muzzle is, in the world */
    int amp, state;                                      /* the game's word: 0 no Amp, 1 on his back, 2 in his hand */
    uint32_t since;
    fpl_hand grip[2];                                    /* on what he hangs on */
    int cast, fired, over, flash; float lead_t;          /* his powers, as the game's bus says it; one has just left the hand, for the picture */
} s_act = { .rate = 1.45f };
static void act_there(void) { if (!s_act.set) { fpp_begin(&s_act.p); s_act.set = 1; } }
/* a power's number (modkit/map/game_map.json) -> what his hands do for it */
static int power_kind(uint32_t p) { return (p >= 1u && p <= 8u) || p == 50u || p == 90u ? FPP_BOLT : p >= 11u && p <= 18u ? FPP_BLAST : p >= 21u && p <= 28u ? FPP_THROW : p >= 31u && p <= 37u ? FPP_LAUNCH : p == 40u ? FPP_SHIELD : 0; }
void pc_fp_power(uint32_t event, uint32_t power)
{
    if (event < 80u || event > 82u || !(pc_fp_wanted() || s_b.in > 0.0f)) return;      /* (in third person nobody would take them: they would play when he comes back to his eyes) */
    const int k = power_kind(power);
    if (power == 79u) s_dives = event == 81u;
    if (s_log > 1) fprintf(stderr, "[first-person] power %u: %s (state %d%s)\n", power, event == 81u ? "begins" : event == 80u ? "fired" : "over", s_act.state, s_mode == 2 ? ", aiming" : "");
    if (event == 81u) s_act.cast = k; else if (event == 80u) { s_act.fired = k; s_act.flash = k; s_act.lead_t = 0.0f; } else s_act.over = k;
}
/* where the game has the Amp: 0 nowhere, 1 on his back, 2 in his hand */
int pc_fp_amp(uint32_t cole)
{
    int amp = 0;
    for (uint32_t c = R32(cole + O_CHILD), i = 0; ok(c, 0x240u) && i < 64u; c = R32(c + O_NEXT), i++)
        if (vm_base[c + O_PINNED] && R32(c + O_PARENT) == cole) { const uint32_t pin = R32(c + O_PIN); if (pin == J_CARRIED) return 2; if (pin == J_BACK) amp = 1; }
    return amp;
}
static void act_left(void)                               /* back in third person: nothing of it is kept for the next time */
{
    if (!s_act.set) return;
    s_act.set = 0; s_act.cast = s_act.fired = s_act.over = s_act.flash = 0; s_act.dt = 0.0f;
}
/* on the game's thread, once a frame of play */
static void act_frame(uint32_t cole, uint32_t gun, int state, int fresh, int on, float dt)
{
    if (!s_act.set) { act_there(); s_act.amp = pc_fp_amp(cole); s_act.p.hold = s_act.amp == 2; }
    if (!s_b.body && s_act.dt > 0.0f) { fpp_pass(&s_act.p, s_act.dt); s_act.dt = 0.0f; s_act.amp = pc_fp_amp(cole); }
    s_act.dt = clamp(s_act.dt + dt, 0.0f, 0.1f); s_act.state = s_fp_state = state;
    pc_guns_state g;
    fpp_in in; memset(&in, 0, sizeof in);
    if (pc_guns_on() && pc_guns_read(&g)) {
        in.armed = g.weapon != PC_GUN_AMP && g.out && pc_gun_model_grip(g.weapon) ? g.weapon : 0;
        if (in.armed) {                                  /* the gun against his wrist: its axes are the hand's own (fph_hand), its zero 8.5 cm ahead of the wrist, 4.0 to its right and 0.4 above */
            const pc_gun_grip* const k = pc_gun_model_grip(g.weapon);
            in.rig.kind = k->two ? FPC_LONG : g.weapon == PC_GUN_SHORT_FUSE ? FPC_SHORT : FPC_RAY; in.rig.sights = k->eye[2] > 1.0f ? k->eye[2] : 15.0f;
            if (g.weapon != PC_GUN_SHORT_FUSE) { in.rig.muzzle[0] = 8.46f + k->muzzle[0]; in.rig.muzzle[1] = -3.98f + k->muzzle[1]; in.rig.muzzle[2] = 0.39f + k->muzzle[2]; }
        }
        in.shots = g.shot_count; in.dry = g.dry_count; in.shot_age = clamp(g.shot_age, 0.0f, 1e3f); in.kick = clamp(g.shot_strength, 0.0f, 1.0f); s_act.frame = g.frame;
        const float to[3] = { g.reticle[0] - s_b.eye[0], g.reticle[1] - s_b.eye[1], g.reticle[2] - s_b.eye[2] }, far_ = sqrtf(to[0] * to[0] + to[1] * to[1] + to[2] * to[2]);
        in.far_ = g.aiming && far_ < 20000.0f ? far_ : 1500.0f;
        memset(&s_act.shot, 0, sizeof s_act.shot); pc_gun_idle(g.weapon, g.time, &s_act.shot); pc_gun_shot(g.weapon, g.shot_count, g.shot_age, &s_act.shot);
    }
    /* a blow: he goes into it, or the game writes its start again in the middle of a chain */
    const uint32_t since = R32(gun + 0x728u);
    in.blow = state == 15 && (fresh || since != s_act.since); s_act.since = since;
    float v[3] = { 0, 0, 0 }; if (!read3(cole + C_SPEED, v)) v[0] = v[1] = v[2] = 0.0f;
    const uint32_t how = state == 7 ? R32(gun + G_ON) : 0u;
    const int jumps = ok(how, 0x130u) && wc_class(R32(how)) == S_JUMP;
    in.hover = jumps && R32(how + S_JUMP_KIND) == 2u; in.grabs = jumps && R32(how + S_JUMP_PART) == 4u && !s_lands; in.open = !(s_wall < 0.10f); in.thrown = s_lies;
    in.drop = s_drop.on == 1; in.soon = s_drop.soon; in.hang = s_hang.on; in.toward = isfinite(s_front) ? v[0] * cosf(s_front) + v[1] * sinf(s_front) : 0.0f;
    s_way = state == 7 ? (in.hover ? FPR_HOVER : FPR_AIR) : on == ON_WIRE ? FPR_WIRE : FPR_NONE;      /* (what his speed counts for) */
    in.state = state; in.fresh = fresh; in.wire = on == ON_WIRE; in.aim = s_mode == 2; in.amp = s_act.amp;
    in.dt = clamp(dt, 0.0f, 0.1f); in.speed = s_speed; in.stick = s_stick; in.up = clamp(v[2], -1e5f, 1e5f); in.quiet = s_feel.quiet; in.chance = chance();
    in.cast = s_act.cast; in.fired = s_act.fired; in.over = s_act.over; s_act.cast = s_act.fired = s_act.over = 0;
    s_act.lead_t += in.dt;
    const int was = s_act.p.clip, right = s_act.p.right, left = s_act.p.left;
    fpp_choose(&s_act.p, &in);
    if (s_log > 1 && (was != s_act.p.clip || right != s_act.p.right || left != s_act.p.left || in.blow))
        fprintf(stderr, "[first-person] hands: %s, right %s, left %s (state %d, %.0f cm/s, up %.0f, Amp %d%s)\n", s_act.p.clip < 0 ? "the game's" : kClip[s_act.p.clip].name, s_act.p.right < 0 ? "the game's" : kClip[s_act.p.right].name,
                s_act.p.left == s_act.p.clip || s_act.p.left < 0 ? "" : kClip[s_act.p.left].name, state, (double)s_speed, (double)v[2], s_act.amp, s_act.p.hold ? " held" : "");
}
static void act_land(float fall) { act_there(); fpp_landed(&s_act.p, fall); }      /* he is on the ground again */
/* the two steps he is in: the game's own arms swing against his feet, so the clip follows how far one hand is ahead of the other */
static void steps(uint32_t joints, float dt)
{
    float l[3], r[3];
    const int going = s_act.p.clip == FPC_RUN || s_act.p.clip == FPC_WALK;
    if (!going || !(dt > 0.0f) || !read3(joints + 64u * 47u + 0x30u, l) || !read3(joints + 64u * 78u + 0x30u, r)) { s_act.wide = 0.0f; return; }
    const float d = (r[0] - l[0]) * cosf(s_yaw) + (r[1] - l[1]) * sinf(s_yaw);
    if (!(s_act.wide > 0.0f)) { s_act.mean = 0.0f; s_act.wide = 20.0f; s_act.d = d; }
    s_act.mean += (d - s_act.mean) * (1.0f - expf(-1.5f * dt));
    const float x = d - s_act.mean, w = 6.28318531f * s_act.rate, y = -(d - s_act.d) / (dt * w);
    s_act.d = d;
    s_act.wide += (fmaxf(sqrtf(x * x + y * y), 1.0f) - s_act.wide) * (1.0f - expf(-3.0f * dt));
    const float off = s_act.wide > 6.0f ? turn(atan2f(y, x) - 6.28318531f * s_act.p.phase) / 6.28318531f : 0.0f;
    s_act.rate = clamp(s_act.rate + 6.0f * off * dt, 0.7f, 2.1f);
    s_act.p.phase += (s_act.rate + clamp(5.0f * off, -1.0f, 1.0f)) * dt; s_act.p.phase -= floorf(s_act.p.phase);
}
typedef struct { const float* pal; float shift[3]; } act_pose;
static fph_mat act_joint(void* of, int j)                /* from the pose that is drawn; the upper body's shift on top */
{
    const act_pose* h = of;
    fph_mat o = drawn(h->pal, (uint32_t)j);
    for (int i = 0; i < 3; i++) o.m[4 * i + 3] += h->shift[i];
    if (s_chest.on) o = fph_mul(&s_chest.m, &o);
    for (int i = 0; i < 3; i++) o.m[4 * i + 3] += s_sit[i] + s_away[i];
    return o;
}
static fph_mat act_rest(void* of, int j) { fph_mat o; (void)of; memcpy(o.m, s_rig.rest[j], 48); return o; }
typedef struct { int on; fpa_arm a; fpa_moves m; fph_mat tip; fph_points pts; } act_arm;
/* for the picture: where both hands are now, and his arms brought there in the palette q */
static int act_arms(uint32_t cole, uint32_t joints, const float* pal, const float shift[3], uint32_t bones, float* q, act_arm arm[2])
{
    const float dt = s_act.dt; s_act.dt = 0.0f;
    arm[0].on = arm[1].on = 0;
    static int off = -1; if (off < 0) off = !(int)env("PS3_PC_FP_ARMS", 1, 0, 1);
    steps(joints, dt);
    /* behind the view */
    {
        const float ry = dt > 1e-4f ? clamp(turn(s_yaw - s_act.yaw) / dt, -9.0f, 9.0f) : 0.0f, rp = dt > 1e-4f ? clamp((s_pitch - s_act.pitch) / dt, -9.0f, 9.0f) : 0.0f;
        if (dt > 1e-4f) { s_act.yaw = s_yaw; s_act.pitch = s_pitch; }
        follow(&s_act.lag[0], clamp(-0.022f * ry, -0.085f, 0.085f), 2.4f, dt); follow(&s_act.lag[1], clamp(-0.020f * rp, -0.06f, 0.06f), 2.4f, dt);
    }
    act_there();
    fpp* const m = &s_act.p;
    fpp_step(m, dt, s_act.shown);
    const int ours = m->clip >= 0; s_fp_ours = ours;
    { const float w = clamp(m->w * s_b.w, 0.0f, 1.0f); static float long_; long_ += ((m->gun && m->rig.kind == FPC_LONG ? 1.0f : 0.0f) - long_) * (1.0f - expf(-10.0f * dt)); if (!(long_ >= 0.0f && long_ <= 1.0f)) long_ = 0.0f;
      s_by = 1.0f + (s_close * (1.0f - 0.3f * long_) - 1.0f) * w * w * (3.0f - 2.0f * w); }      /* (a long gun reaches further ahead than his hands do) */
    pc_fp_sparks sp; memset(&sp, 0, sizeof sp); s_sparks = sp;
    if (!fine(s_act.shown, 2 * FPC_N) || !fine(&m->w, 1)) { memset(&s_act.shown, 0, sizeof s_act.shown); s_act.set = 0; pc_fp_sparks_set(&sp); return 0; }
    if (off) { pc_fp_sparks_set(&sp); return 0; }
    act_pose h = { pal, { shift[0], shift[1], shift[2] } };
    int16_t up[320];
    const uint32_t rig = s_rig.rig, all = R16(rig), par = rig + 0x12u + R16(rig + 0x12u);
    if (all > 320u || all < bones || !ok(joints, 64u * (bones + 1u))) return 0;
    for (uint32_t j = 0; j < all; j++) up[j] = (int16_t)R16(par + 2u * j);
    fph_in in; memset(&in, 0, sizeof in);
    in.joint = act_joint; in.rest = act_rest; in.of = &h; in.parent = up; in.joints = (int)bones; memcpy(in.eye, s_b.eye, 12); in.yaw = s_yaw; in.pitch = s_pitch; in.anchored = 1;
    static fph_fist fist, other; static int fists;
    if (m->gun && ours) {                                /* round the gun as its pack says, but as far as the movement lets them go */
        if (fists != m->which) { const pc_gun_grip* g = pc_gun_model_grip(m->which); if (g) { fph_fist_of(g->nfist, g->fist_j, g->fist_q, &fist); other = fist; fph_fist_plain(&other); fists = m->which; } }
        if (fists == m->which) in.fist[0] = (const float (*)[4])fist.q;
        for (int f = 0; f < 5; f++) in.loose[0][f] = f == 1 ? m->hold_.index : m->hold_.loose;
    }
    static float go[2];                                  /* how far each hand goes along with the view up and down: as what it is doing says (with the gun out the left one has a movement of its own) */
    { const float r_ = ours ? kClip[m->clip].follow : 0.5f, to_[2] = { ours && m->left >= 0 ? fpp_clip(m, m->left)->follow : r_, r_ }; for (int i = 0; i < 2; i++) go[i] += (to_[i] - go[i]) * (1.0f - expf(-8.0f * dt)); }
    int any = 0, seen = 0;
    pc_fp_hand_at pts[2]; memset(pts, 0, sizeof pts);
    /* on a ledge, a pipe, a wall: his hands are the game's, for they have hold of it; his arms would pass right before the eye */
    static float climb; climb += ((s_act.state == 13 || s_act.state == 14) && !ours ? 1.0f - climb : -climb) * (1.0f - expf(-13.0f * dt));
    if (climb < 0.002f) climb = 0.0f;
    /* but not on a pole: his hands lie round it, the fingers behind it, and it has to hide what is behind it. There they are drawn where they are */
    static float round_; round_ += ((s_on_class == ON_POLE && (s_act.state == 13 || s_act.state == 14) ? 1.0f : 0.0f) - round_) * (1.0f - expf(-16.0f * dt));
    if (climb == 0.0f) round_ = 0.0f;
    /* Both arms as they are, a little further from the eye and lower: the hands smaller, less of the arms, nothing before the middle of the picture. Not where
     * the hands have hold of something, and not in the thunder drop, which is behind his head and then right before him */
    static float far_ = 1.0f; static int away_ = -1; if (away_ < 0) away_ = (int)env("PS3_PC_FP_AWAY", 12, 0, 30);
    far_ += ((ours && (m->clip == FPC_DROP || m->clip == FPC_SLAM) ? 0.0f : 1.0f) - far_) * (1.0f - expf(-9.0f * dt));
    { const float k = clamp(m->w * s_b.w, 0.0f, 1.0f) * (1.0f - climb) * far_ * (float)away_, cp = cosf(s_pitch), si = sinf(s_pitch), l = cp + 0.5f * si;      /* (as far down as half of it ahead) */
      s_away[0] = k * l * cosf(s_yaw); s_away[1] = k * l * sinf(s_yaw); s_away[2] = k * (si - 0.5f * cp);
      if (!fine(s_away, 3)) s_away[0] = s_away[1] = s_away[2] = 0.0f;
      for (int a = 0; a < 3; a++) in.eye[a] += s_away[a];
      for (uint32_t j = 0; j < bones; j++) if (s_rig.arm[j]) for (int a = 0; a < 3; a++) q[12u * j + 4u * (uint32_t)a + 3u] += s_away[a]; }
    s_arms_over = (climb > 0.25f && round_ < 0.5f) || m->clip == FPC_CLIMB || m->clip == FPC_REACH;      /* (pc_fp_over) */
    /* and as near as his own: the stone is an arm's length away at most, and a front's ornaments are nearer than its wall. Else the hands are inside them */
    if (climb > 0.0f) { const float w = clamp((m->w + climb) * s_b.w, 0.0f, 1.0f); s_by = fminf(s_by, 1.0f + (s_close - 1.0f) * w * w * (3.0f - 2.0f * w)); s_by += (1.0f - s_by) * round_; }
    in.grips = climb > 0.0f;
    for (int i = 0; i < 2; i++) {
        fpl_hand* const g = &s_act.grip[i];
        in.turned[i] = (fpa_rot){ { 1, 0, 0, 0, 1, 0, 0, 0, 1 } };
        static float beside[2], games[2][3];
        if (!in.grips) { g->set = 0; beside[i] = 0.0f; continue; }
        const fph_mat now = drawn(pal, i ? 77u : 46u); const fpa_rot its = fph_turn_of(&now); float at[3] = { now.m[3], now.m[7], now.m[11] };
        const float out[3] = { s_on_class == UNDER_WIRE ? 0.0f : -cosf(s_front), s_on_class == UNDER_WIRE ? 0.0f : -sinf(s_front), s_on_class == UNDER_WIRE ? -1.0f : 0.0f };
        if (!s_hang.on || s_mode == 2) g->set = 0;       /* (free in the air, or it aims: as the game has it) */
        const fpl_hand* const two = &s_act.grip[1 - i]; const float real[3] = { at[0], at[1], at[2] };
        if (s_on_class == ON_LEDGE && s_hang.on && s_mode != 2 && g->set && two->set) fpl_beside(g, i, at, games[i], two->at, s_front, dt, &beside[i]); else beside[i] = 0.0f;
        fpl_step(g, at, &its, out, dt); memcpy(games[i], real, 12);
        if (!fine(g->at, 3) || !fine(g->turn.r, 9)) { g->set = 0; memcpy(g->at, at, 12); g->turn = in.turned[i]; }
        memcpy(in.grip[i], g->at, 12); in.turned[i] = g->turn;
    }
    /* his hands arrive one after the other and the second one came through the first: side by side they keep a hand's width more than they need. The game has them thumb to thumb on a small hold */
    if (in.grips && s_on_class != ON_POLE && s_on_class != UNDER_WIRE) {
        const float side[2] = { sinf(s_front), -cosf(s_front) }, d = (in.grip[1][0] - in.grip[0][0]) * side[0] + (in.grip[1][1] - in.grip[0][1]) * side[1], z = fabsf(in.grip[1][2] - in.grip[0][2]);
        const float wide = 20.0f, by = 0.5f * clamp(wide - d, 0.0f, wide + 3.0f) * clamp((16.0f - z) / 6.0f, 0.0f, 1.0f) * climb;
        if (by > 0.0f && by < 12.0f) for (int a = 0; a < 2; a++) { in.grip[1][a] += by * side[a]; in.grip[0][a] -= by * side[a]; }
    }
    for (int a = 0; a < 3; a++) in.back[a] = shift[a] + s_sit[a] + s_away[a];
    /* the thunder drop: he falls 30 m in a second, and the air shakes what he holds over his head: both hands and the Amp as one */
    float wind[2] = { 0, 0 };
    if (m->clip == FPC_DROP && s_drop.t > 0.25f) { const float t = s_drop.t, w = 0.010f * clamp((t - 0.25f) / 0.6f, 0.0f, 1.0f) * s_move * s_felt; wind[0] = w * (0.65f * sinf(43.0f * t) + 0.35f * sinf(71.0f * t + 1.0f)); wind[1] = w * (0.6f * sinf(51.0f * t + 2.0f) + 0.4f * sinf(83.0f * t)); }
    for (int i = 0; i < 2; i++) {
        const float w = m->w * s_b.w, all_ = fmaxf(w, climb * s_b.w);
        if (!(all_ > 0.001f)) continue;
        in.held = clamp(1.0f - w / all_, 0.0f, 1.0f);
        fph_hand hand; const float* s = s_act.shown + i * FPC_N;
        /* rushing through the air his hands are never still: it pushes them back, and his fingers with them. Each hand on its own; not while they do something */
        fpr_wind air; { const int c = i ? m->right : m->left; const int free_ = ours && !m->hold && !m->gun && (c == FPC_HOVER || c == FPC_FALL || c == FPC_JUMP || c == FPC_GRIND);
          s_act.airy[i] += ((free_ ? 1.0f : 0.0f) - s_act.airy[i]) * (1.0f - expf(-6.0f * dt)); fpr_hand(&s_rush, i, s_act.airy[i] * s_felt, &air); }
        const float a = s_act.lag[0].x + wind[0] + air.turn[0], ca = cosf(a), sa = sinf(a), z[4] = { 0.0f, 0.0f, sinf(0.5f * a), cosf(0.5f * a) };
        const float s0 = s[0] - air.back, s1 = s[1] + (i ? air.out : -air.out);
        hand.at[0] = ca * s0 - sa * s1; hand.at[1] = sa * s0 + ca * s1;
        hand.at[2] = s[2] + s0 * (s_act.lag[1].x + wind[1] + air.turn[1]) - 0.4f * s_feel.down.x * s_move;
        fpp_qmul(z, s + 3, hand.q);
        hand.elbow = s[7]; hand.thumb[0] = s[8]; hand.thumb[1] = s[9]; for (int k = 0; k < 4; k++) hand.finger[k] = clamp(s[10 + k] + air.finger[k], fminf(s[10 + k], 0.0f), 100.0f);
        hand.fan = s[14];
        in.fix[i] = 0.0f;
        if (i && m->gun && ours && m->with > 0.0f && arm[0].on) {      /* the second handle, wherever the gun is by now; and on the bolt */
            float rows[PC_GUN_PARTS][12], at[12], to[12]; const pc_gun_grip* const g = pc_gun_model_grip(m->which);
            if (g && g->two && pc_gun_model_rows(m->which, q + 12u * PC_GUN_HAND, &m->move, rows, at)) {
                const float x = m->with * m->with * (3.0f - 2.0f * m->with);
                float elbow[3]; fph_elbow(at, in.eye, in.yaw, elbow);
                pc_gun_other(g->fore, g->knob, g->pins.hammer, elbow, m->which == PC_GUN_BOLTACTION && m->shots ? m->age : 99.0f, to);
                fph_other(at, g->hand, to, in.fix_at[1], &in.fix_turn[1]);
                if (fine(in.fix_at[1], 3) && fine(in.fix_turn[1].r, 9)) { in.fix[1] = x; in.fist[1] = (const float (*)[4])other.q; for (int f = 0; f < 5; f++) in.loose[1][f] = 1.0f - x; }
            }
        }
        if (ours && !in.fist[i]) fph_round(&in, &hand, i);
        arm[i].on = fph_arm(&in, &hand, i, go[i], all_, s_rig.arm, q, &arm[i].a, &arm[i].m, &arm[i].tip, &arm[i].pts);
        if (!arm[i].on) { static int said; if (s_log && said++ < 5) fprintf(stderr, "[first-person] his %s arm cannot be led there\n", i ? "right" : "left"); continue; }
        any = 1;
        if (w > 0.6f) seen |= 1 << i;
        const float cy = cosf(s_b.yaw), sy = sinf(s_b.yaw), cp = cosf(s_b.pitch), si = sinf(s_b.pitch);
        const float ax[3][3] = { { sy, -cy, 0.0f }, { -si * cy, -si * sy, cp }, { cp * cy, cp * sy, si } };      /* right, up, ahead */
        const float* from = (const float*)&arm[i].pts; float* to = (float*)&pts[i];
        _Static_assert(sizeof(fph_points) == sizeof(pc_fp_hand_at), "the same points");
        for (int k = 0; k < (int)(sizeof(fph_points) / 12); k++) {
            float d[3]; const int way = k == 16;         /* a way, no place */
            for (int c = 0; c < 3; c++) d[c] = from[3 * k + c] - (way ? 0.0f : s_b.eye[c]);
            for (int c = 0; c < 3; c++) to[3 * k + c] = d[0] * ax[c][0] + d[1] * ax[c][1] + d[2] * ax[c][2];
        }
    }
    /* where the gun is by now */
    if (m->gun && ours && arm[0].on) {
        float rows[PC_GUN_PARTS][12], at[12]; const pc_gun_grip* g = pc_gun_model_grip(m->which);
        if (g && pc_gun_model_rows(m->which, q + 12u * PC_GUN_HAND, &m->move, rows, at)) {
            const float up_[3] = { g->muzzle[0], g->muzzle[1], g->muzzle[2] + 10.0f }, back_[3] = { g->muzzle[0] - 10.0f, g->muzzle[1], g->muzzle[2] }; float w[4][3];
            for (int a = 0; a < 3; a++) {
                const float* r = at + 4 * a;
                w[0][a] = r[0] * g->muzzle[0] + r[1] * g->muzzle[1] + r[2] * g->muzzle[2] + r[3]; w[1][a] = r[0] * back_[0] + r[1] * back_[1] + r[2] * back_[2] + r[3];
                w[2][a] = r[0] * up_[0] + r[1] * up_[1] + r[2] * up_[2] + r[3]; w[3][a] = r[0] * g->pins.drum[0] + r[1] * g->pins.drum[1] + r[2] * g->pins.drum[2] + r[3];
                s_act.muzzle[a] = w[0][a]; s_act.way[a] = w[0][a] - w[1][a];
            }
            float e[3][3]; from_eye(w[0], sp.muzzle); from_eye(w[1], e[1]); from_eye(w[2], e[2]); from_eye(w[3], sp.drum);
            for (int a = 0; a < 3; a++) { sp.way[a] = sp.muzzle[a] - e[1][a]; sp.over[a] = e[2][a] - sp.muzzle[a]; }
            if (fpa_unit(s_act.way) > 1e-3f && fpa_unit(sp.way) > 1e-3f && fpa_unit(sp.over) > 1e-3f) { sp.gun = m->which; sp.turned = m->move.drum; }
        }
    }
    /* whatever ends the clip, the current goes out softly */
    const int act = ours && m->act && (m->left == m->act || m->right == m->act) ? m->act : 0, cast = act || (ours && m->left == FPC_CAST);
    const int drains = ours && m->clip == FPC_DRAIN;
    static float drew; drew = drains ? 0.6f : clamp(drew - dt, 0.0f, 0.6f);      /* (what he drew hangs in the air a moment longer than his hands do) */
    s_fp_cast = act ? act : drains || (ours && !cast && drew > 0.0f) ? FPC_DRAIN : cast; g_pc_fx_reach = cast || s_fp_cast == FPC_DRAIN || (ours && (s_act.state == 15 || m->blow_at < 1.2f));      /* (and what a blow throws off right before the eye) */
    if (s_act.flash) {                                   /* a power leaves the hand: it bursts there */
        const int k = s_act.flash; s_act.flash = 0;
        if (cast) for (int i = 0; i < 2; i++) if (seen >> i & 1 && (k == FPP_BLAST || i == (k == FPP_THROW))) { float at[3]; fps_place(&pts[i], 5, at); fps_burst(&s_act.show, PC_FP_OPEN, k == FPP_BOLT ? 0.55f : 1.0f, at, pts[i].way); }
    }
    if (s_drop.burst) {                                  /* the Amp has struck the ground */
        s_drop.burst = 0; const float at[3] = { 1.0f, -7.0f, 74.0f }, up_[3] = { 0.0f, 1.0f, 0.0f };
        if (m->clip == FPC_SLAM) { fps_burst(&s_act.show, PC_FP_CLAP, 1.0f, at, up_); fps_burst(&s_act.show, PC_FP_OPEN, 1.0f, at, up_); }
    }
    fps_step(&s_act.show, !ours ? 0 : act ? &kClip[act] : cast ? &kClip[FPC_CAST] : fpp_clip(m, m->clip), act ? m->act_t : m->t, dt, m->moment && m->mirror, pts, seen, &sp);
    /* the lightning itself starts at the hand in the picture */
    s_lead.on = 0;
    for (int i = 0; i < 2; i++) {
        s_palm[i].on = drains && arm[i].on && (i ? m->right : m->left) == FPC_DRAIN;
        for (int a = 0; a < 3; a++) s_palm[i].at[a] = arm[i].on ? arm[i].pts.palm[a] + 0.3f * arm[i].pts.way[a] - s_b.eye[a] : 0.0f;
        s_palm[i].yaw = s_b.yaw;
        if (!fine(s_palm[i].at, 3)) s_palm[i].on = 0;
        s_hands[i].on = ours && arm[i].on && read3(joints + 64u * (i ? 83u : 52u) + 0x30u, s_hands[i].game);
        for (int a = 0; a < 3; a++) { s_hands[i].ours[a] = arm[i].pts.palm[a]; s_hands[i].way[a] = arm[i].pts.way[a]; }
        if (!fine(s_hands[i].ours, 3) || !fine(s_hands[i].way, 3)) s_hands[i].on = 0;
    }
    s_game_amp.left -= dt;
    if (ours && s_fp_state != 15 && s_act.amp == 2 && (!m->hold || m->right == FPC_AWAY)) s_game_amp.left = 1.2f;      /* (what is left of it dies away after the game has put it away too) */
    if (s_game_amp.left > 0.0f && !(read3(joints + 64u * J_CARRIED + 0x30u, s_game_amp.at[0]) && read3(joints + 64u * J_BACK + 0x30u, s_game_amp.at[1]))) s_game_amp.left = 0.0f;
    { const int i = act == FPC_THROW; float at[3];
      if (cast && act != FPC_BLAST && s_act.lead_t < 0.6f && arm[i].on && read3(joints + 64u * (i ? 83u : 52u) + 0x30u, at)) {
        s_lead.on = 1; for (int a = 0; a < 3; a++) { s_lead.from[a] = at[a]; s_lead.by[a] = arm[i].pts.palm[a] + 3.0f * arm[i].pts.way[a] - at[a]; }
        if (!fine(s_lead.by, 3)) s_lead.on = 0;
      } }
    sp.time = m->time; sp.close = close_by();
    /* the game has him in his electric shell (it is not drawn round one's own eyes): it shows on his hands. And the Amp is never quite still */
    { static uint32_t was; static float full, on; const uint32_t now = g_pc_fp_shell; const int swing = m->hold && ((m->clip >= FPC_SWING1 && m->clip <= FPC_SWING3 && m->t > 0.16f && m->t < 0.62f) || m->clip == FPC_DROP || (m->clip == FPC_SLAM && m->t < 0.70f));
      full += ((now != was ? 1.0f : 0.0f) - full) * (1.0f - expf(-7.0f * dt)); if (dt > 1e-4f) was = now;
      on += ((!m->hold || !arm[1].on ? 0.0f : swing ? 1.0f : 0.30f + 0.45f * full) - on) * (1.0f - expf(-11.0f * dt));
      for (int i = 0; i < 2; i++) if (seen >> i & 1) { const float p = 0.40f * full, v = 0.60f * full; if (sp.power[i] < p) sp.power[i] = p; if (sp.vein[i] < v) sp.vein[i] = v; }
      sp.amp = on; }
    if (sp.gun) {                                        /* its mouth is never quite dead: more when he aims, most right after a shot and when it has been charged */
        static float fork; float to = m->left == FPC_GUN_AIM ? 0.42f : 0.20f; if (m->clip == FPC_GUN_CHARGE && m->t > 2.05f) to = m->t < 3.2f ? 1.0f : 0.6f;
        const float hot = 1.1f * expf(-m->shot_t / 0.35f); if (hot > to) to = hot;
        fork += ((to > 1.0f ? 1.0f : to) - fork) * (1.0f - expf(-(to > fork ? 25.0f : 4.0f) * dt)); sp.fork = fork;
    }
    if (cast && m->cast_t < 0.5f) {                      /* a power goes down his arm too */
        const float v = 1.3f * expf(-m->cast_t / 0.12f), p = 1.0f * expf(-m->cast_t / 0.07f);
        for (int i = 0; i < 2; i++) if (seen >> i & 1 && (act == FPC_BLAST || i == (act == FPC_THROW))) { if (sp.vein[i] < v) sp.vein[i] = v > 1.0f ? 1.0f : v; if (sp.power[i] < p) sp.power[i] = p; }
    }
    /* a shot goes down his arm: under the skin, and over it for a moment */
    if (sp.gun && m->shot_t < 0.4f && (seen & 1)) { const float v = 1.2f * expf(-m->shot_t / 0.10f), p = 0.9f * expf(-m->shot_t / 0.055f); if (sp.vein[0] < v) sp.vein[0] = v > 1.0f ? 1.0f : v; if (sp.power[0] < p) sp.power[0] = p; }
    { const float cy = cosf(s_b.yaw), sy = sinf(s_b.yaw), cp = cosf(s_b.pitch), si = sinf(s_b.pitch); const float ax[3][3] = { { sy, -cy, 0.0f }, { -si * cy, -si * sy, cp }, { cp * cy, cp * sy, si } };
      memcpy(sp.ax, ax, sizeof ax); memcpy(sp.eye, s_b.eye, 12); }
    s_sparks = sp;                                       /* (told to the drawing when the Amp has its place) */
    (void)cole;
    return any;
}
