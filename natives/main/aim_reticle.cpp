/* The scripts' aiming mark at any frame rate: aim_reticle.h says what and why. Main thread only. */
#include <stdio.h>
#include <stdlib.h>

#include "aim_reticle.h"
#include "aim_reticle_math.h"
#include "game_memory.h"
#include "ps3emu/pc_stats.h"

namespace game {
namespace {

const uint32_t kStep = 0x002EB7CC, kPutOnScreen = 0x0046486C, kRetPutOnScreen = 0x002EB9E0, kToc = 0x009DB730;
const Addr kFrameSeconds = 0x00A2C500 + 8;
enum : uint32_t { R_PICTURE = 0x2C, R_PLACE = 0x60 };       /* the mark: its picture on the screen, its place (x, y, z); +0x70 its way in a PS3 frame */

bool s_on;

/* 0x2EB7CC (r3 the mark): speed towards the stick's (and the jolts'), place += speed, held in the bounds, the picture put there */
void step(ppu_context* c, ppu_hook_body body)
{
    const Addr mark = argInt(c, 3);
    const float share = s_on ? reticle::shareOfStep(loadFloat(kFrameSeconds)) : 1.0f;
    if (share >= 1.0f) { runBody(c, body); return; }
    float was[3];
    for (int i = 0; i < 3; i++) was[i] = loadFloat(mark + R_PLACE + 4 * i);
    runBody(c, body);
    for (int i = 0; i < 3; i++) {
        const Addr at = mark + R_PLACE + 4 * i;
        storeFloat(at, reticle::along(was[i], loadFloat(at), share));
    }
    const uint64_t lr = c->lr;
    {
        StackFrame frame(c, 0);
        c->gpr[3] = load32(mark + R_PICTURE);
        returnVec(c, loadVec(mark + R_PLACE));              /* (v2: its argument too) */
        call(c, Method{kPutOnScreen, kToc}, kRetPutOnScreen);
    }
    c->lr = lr;
}

void setLive(int on) { s_on = on != 0; }

}   /* namespace */

void aim_reticle_install()                                  /* (before the game is loaded: no game memory here) */
{
    const char* e = getenv("PS3_PC_RETICLERATE");
    s_on = !(e && e[0] == '0' && !e[1]);
    ppu_hook_set(kStep, step);
    pc_switch_add("PS3_PC_RETICLERATE", "World", "a mission's aiming mark moves by time, not by frames", s_on, setLive);
}

}   /* namespace game */
