/* Reading ahead for functions the game still runs itself.
 *
 * Much of their time is waiting for memory: lists whose members lie all over it, one miss after the other. What
 * such a function will need is asked for before it starts, all at once. Nothing is changed and the game's function
 * does the work as before, so nothing can come out different (every function here returns false). */
#include "game_functions.h"
#include "trail.h"

namespace game {

/* 0x4661EC, called for one entity after the other in nearly the same order every frame: the one two calls later */
bool entity_draw_children_ahead(ppu_context* c)
{
    static Trail<2, 11> trail;
    if (!mainThread(c)) return false;
    if (const Addr soon = trail.visit(argInt(c, 3))) { prefetch(soon); prefetch(soon + 0x110); prefetch(soon + 0x128); }
    return false;
}

/* The clips a character plays, the list at its +0x61C: {the player, the clip, next, ..., +0x18 the place in it}. What the
 * game reads of one lies behind two more pointers, so the trail keeps those of the last frame with the node. */
struct ClipTrail {
    struct Row { Addr node, player, state, clip, data; } rows[1024];
    Trail<5, 10> nodes;

    void walk(Addr n)
    {
        for (int room = 64; n && room--; n = load32(n + 8)) {
            if (const Addr soon = nodes.visit(n)) {
                prefetch(soon); prefetch(soon + 0x38);
                const Row& r = rows[(soon >> 4) * 2654435761u >> 22];
                if (r.node == soon) { prefetch(r.player); prefetch(r.player + 0xA8); prefetch(r.state); prefetch(r.clip + 0x14); prefetch(r.data); prefetch(r.data + 0x70); }
            }
            Row& r = rows[(n >> 4) * 2654435761u >> 22];
            r.node = n;
            r.player = load32(n);
            r.clip = load32(n + 4);
            r.state = r.player ? load32(r.player + 0xA8) : 0;
            r.data = r.clip ? load32(r.clip + 0x14) : 0;
        }
    }
};
void clips_ahead(const ppu_context* c, Addr character)
{
    static ClipTrail trail;
    if (mainThread(c)) trail.walk(load32(character + 0x61C));
}
bool pose_commands_ahead(ppu_context* c)                                                                 /* 0x30158 */
{
    static ClipTrail trail;
    if (mainThread(c)) trail.walk(load32(argInt(c, 3) + 0x61C));
    return false;
}

/* 0x389E28 (character): its list of possible moves, at +0xF4: next +0x18, +0x40 the priority */
bool character_moves_ahead(ppu_context* c)
{
    static Trail<8, 11> trail;
    if (!mainThread(c)) return false;
    int room = 256;
    for (Addr n = load32(argInt(c, 3) + 0xF4); n && room--; n = load32(n + 0x18)) {
        prefetch(n + 0x40);
        if (const Addr soon = trail.visit(n)) { prefetch(soon); prefetch(soon + 0x40); }
    }
    return false;
}

/* 0x100F04 (name) -> the script object with this name, 0 = none. This one is the PC code for it. */
void script_find_object(ppu_context* c)
{
    static const Addr kScriptObjects = 0x00A43254;
    static Trail<6, 11> trail;
    const uint32_t name = argInt(c, 3);
    Addr n = load32(kScriptObjects);
    const bool ahead = mainThread(c);
    while (n && load32(n + 0x78) != name) {
        if (const Addr soon = ahead ? trail.visit(n) : 0) { prefetch(soon + 0x78); prefetch(soon + 0x88); }
        n = load32(n + 0x88);
    }
    returnAddr(c, n);
}

}   /* namespace game */
