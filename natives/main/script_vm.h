/* The game's script virtual machine (0x104718) as PC code: script_vm.cpp. */
#pragma once
#include "game_memory.h"

namespace game {

/* 0x104718 (r3 = a script context): runs the script until it stops being "running". false = the rest of this call
 * is the game's own (an opcode handed to it, PS3_PC_SCRIPTVM_GAME): everything done so far is what the game's own
 * version would have done, and it goes on from the context's instruction pointer. */
bool script_vm_dispatch(ppu_context* c);

/* how often each opcode ran (and was handed to the game) since the last report: stderr, the 24 most frequent */
void script_vm_report();

}   /* namespace game */
