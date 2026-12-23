/*
 * The script host and the Lua sandbox without the game (docs/SCRIPTING.md): the real engine/libs/game/inf2_script.c and
 * inf2_script_lua.c, a made-up Cole, and a made-up mod list whose files are written into a folder (argv[1]).
 * Every bad script must end with "file:line: reason" on its own mod, be off, and leave the good mod running.
 *   python -I tests/script_host/run.py
 */
#include "../../engine/libs/game/inf2_script.h"
#include "../../engine/include/ps3emu/ps3_game_mods.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <direct.h>
#include <windows.h>
static void nap(void) { Sleep(2); }
static double now(void) { LARGE_INTEGER q, f; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&q); return (double)q.QuadPart / (double)f.QuadPart; }
#define mkdir(p, m) _mkdir(p)
#else
#include <sys/stat.h>
#include <unistd.h>
static void nap(void) { usleep(2000); }
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (double)t.tv_sec + 1e-9 * (double)t.tv_nsec; }
#endif

/* ---- a made-up Cole ------------------------------------------------------------------------------- */
static float hp = 300, en = 100, kar = 10, pos[3] = { 1, 2, 3 };
static uint32_t xp = 50, pad, power5;
static int ground = 1;
static char msg[200];
static uint32_t g_player(void) { return 0x1000; }
static void g_health(float* c, float* m) { *c = hp; *m = 400; }
static void g_energy(float* c, float* m) { *c = en; *m = 200; }
static void g_set_health(float v) { const float o = hp; hp = v; inf2_script_on_health(o, hp); }
static void g_set_energy(float v) { en = v; }
static int g_position(float p[3], float* f) { memcpy(p, pos, sizeof pos); *f = 0; return 1; }
static void g_velocity(float v[3]) { v[0] = v[1] = v[2] = 0; }
static int g_grounded(void) { return ground; }
static int g_mission(void) { return 0; }
static const char* g_place(const float p[3], const float* f) { (void)f; memcpy(pos, p, sizeof pos); return NULL; }
static float g_karma(void) { return kar; }
static const char* g_rank(void) { return "Guardian"; }
static void g_add_karma(float d) { kar += d; }
static void g_xp(uint32_t* a, uint32_t* e) { *a = xp; *e = xp; }
static void g_add_xp(int n) { xp += (uint32_t)n; }
static int g_power(int i) { return i == 5 ? (int)power5 : i >= 0 && i < 96 ? 0 : -1; }
static const char* g_set_power(int i, int on) { if (i != 5) return "there is no such power"; power5 = (uint32_t)on; return NULL; }
static uint32_t g_pad(void) { return pad; }
static void g_message(const char* t, double s) { (void)s; if (!strcmp(t, "stall")) for (int i = 0; i < 200; i++) nap(); snprintf(msg, sizeof msg, "%s", t); }
static const inf2_script_game kGame = { g_player, g_health, g_energy, g_set_health, g_set_energy, g_position, g_velocity, g_grounded,
    g_mission, g_place, g_karma, g_rank, g_add_karma, g_xp, g_add_xp, g_power, g_set_power, g_pad, g_message, NULL };

/* ---- a made-up mod list ----------------------------------------------------------------------------- */
static struct { char mod[64], path[600], note[400]; int opt; } M[4];
static int m_n; static volatile unsigned m_gen = 1;
int ps3_game_mods_scripts(int i, const char** mod, const char** path) { if (i < 0 || i >= m_n) return 0; *mod = M[i].mod; *path = M[i].path; return 1; }
unsigned ps3_game_mods_scripts_gen(void) { return m_gen; }
void ps3_game_mods_script_note(const char* mod, const char* t) { for (int i = 0; i < 4; i++) if (!strcmp(M[i].mod, mod)) snprintf(M[i].note, sizeof M[i].note, "%s", t); }
int ps3_game_mods_count(void) { return m_n; }
int ps3_game_mods_get(int i, ps3_game_mod* o) { memset(o, 0, sizeof *o); strcpy(o->folder, M[i].mod); o->n_modules = 1; return 1; }
int ps3_game_mods_option(int i, int k, ps3_game_mod_option* o) { (void)k; memset(o, 0, sizeof *o); strcpy(o->id, "loud"); o->picked = M[i].opt; return 1; }

void inf2_script_selftest_init(void) { }

static const char* s_dir;
static int s_pass, s_fail;
static void check(int ok, const char* what, const char* got)
{
    if (ok) s_pass++; else s_fail++;
    printf("%s  %-34s %s\n", ok ? "ok  " : "FAIL", what, got);
}
static void put(int i, const char* mod, const char* text, size_t n)
{
    char p[700];
    snprintf(M[i].mod, sizeof M[i].mod, "%s", mod);
    snprintf(p, sizeof p, "%s/%s", s_dir, mod); mkdir(p, 0777);
    snprintf(p, sizeof p, "%s/%s/scripts", s_dir, mod); mkdir(p, 0777);
    snprintf(M[i].path, sizeof M[i].path, "%s/%s/scripts/main.lua", s_dir, mod);
    FILE* f = fopen(M[i].path, "wb");
    if (!f || fwrite(text, 1, n, f) != n) { printf("cannot write %s\n", M[i].path); exit(2); }
    fclose(f);
    if (i >= m_n) m_n = i + 1;
}
#ifndef SLOWEST
#define SLOWEST 0.6
#endif
static double s_worst;
static void frames(int n) { while (n--) { const double t = now(); if (inf2_script_wanted()) inf2_script_tick(); const double d = now() - t; if (d > s_worst) s_worst = d; nap(); } }
static void reload(void) { m_gen++; s_worst = 0; frames(40); }

static const struct { const char* what; const char* text; const char* want; } kBad[] = {
    { "endless loop", "local x = 0\nwhile true do x = x + 1 end", "scripts/main.lua:2: the script took too long" },
    { "pcall around an endless loop", "while true do\n pcall(function() while true do end end)\nend", "main.lua:" },
    { "xpcall, handler loops too", "while true do xpcall(function() while true do end end, function() while true do end end) end", "Script off" },
    { "a loop in __close of a dead coroutine", "coroutine.wrap(function()\n local x <close> = setmetatable({}, { __close = function() while true do end end })\n while true do end end)()", "took too long" },
    { "the same with coroutine.close", "local co = coroutine.create(function()\n local x <close> = setmetatable({}, { __close = function() while true do end end })\n while true do end end)\ncoroutine.resume(co) coroutine.close(co)", "took too long" },
    { "a loop in __close", "local x <close> = setmetatable({}, { __close = function() while true do end end })\nwhile true do end", "took too long" },
    { "a loop in __tostring of an error", "error(setmetatable({}, { __tostring = function() while true do end end }))", "an error that is no text but a table" },
    { "pcall in pcall in pcall", "local function f() while true do end end\nwhile true do pcall(pcall, pcall, f) end", "took too long" },
    { "endless loop in a coroutine", "local co = coroutine.wrap(function()\n while true do end\nend)\nco()", "main.lua:2: the script took too long" },
    { "pcall + resume, for ever", "while true do local co = coroutine.create(function() pcall(function() while true do end end) end)\n coroutine.resume(co) end", "took too long" },
    { "a coroutine made before, in an event", "local co = coroutine.create(function() coroutine.yield()\n while true do end end)\ncoroutine.resume(co)\ngame.on('tick', function() local ok, e = coroutine.resume(co)\n error(e, 0) end)", "main.lua:2: the script took too long" },
    { "many short coroutines, for ever", "while true do coroutine.wrap(function() for i = 1, 300 do end end)() end", "scripts/main.lua:1: the script " },
    { "endless loop in an event", "game.on('tick', function()\n while true do end\nend)", "main.lua:2: the script took too long" },
    { "memory: a big table", "local t = {}\nfor i = 1, 1e9 do t[i] = {} end", "main.lua:2: the script used too much memory" },
    { "memory: a string doubled", "local s = 'x'\nwhile true do s = s .. s end", "main.lua:2: the script used too much memory" },
    { "memory, caught by pcall for ever", "while true do pcall(function() local s = 'x' while true do s = s .. s end end) end", "Script off" },
    { "huge string.rep", "\nlocal s = string.rep('x', 1e15)", "main.lua:2: string.rep: the result is too long" },
    { "string.rep of nothing, 1e15 times", "assert(string.rep('', 1e15) == '')\nerror('fine')", "main.lua:2: fine" },
    { "slow pattern (find)", "local s = string.rep('a', 60)\nstring.find(s, string.rep('a?', 60) .. string.rep('a', 60) .. 'b')", "main.lua:2: the script took too long" },
    { "slow pattern (.- many times)", "local s = string.rep('a', 4000)\ns:match(string.rep('.-', 10) .. 'b')", "main.lua:2: the script took too long" },
    { "slow pattern in a coroutine", "coroutine.wrap(function()\n string.find(string.rep('a', 60), string.rep('a?', 60) .. string.rep('a', 60) .. 'b') end)()", "main.lua:2: the script took too long" },
    { "slow pattern inside gsub's function", "local n = 0\nstring.gsub('xx', 'x', function() coroutine.wrap(function() string.find('a', 'a') end)()\n string.find(string.rep('a', 60), string.rep('a?', 60) .. string.rep('a', 60) .. 'b') end)", "main.lua:3: the script took too long" },
    { "table.move over nothing", "table.move({}, 1, 2000000000, 2)", "took too long" },
    { "a table that lies about its length", "local t = setmetatable({}, { __len = function() return 2000000000 end })\ntable.insert(t, 1, 5)", "took too long" },
    { "recursion without end, caught for ever", "local function f() return 1 + f() end\nwhile true do pcall(f) end", "took too long" },
    { "deep recursion", "local function f(n) return 1 + f(n + 1) end\nf(1)", "main.lua:1: stack overflow" },
    { "recursion through pcall", "local function f() return pcall(f) end\nf() error('came back')", "main.lua:2: came back" },
    { "recursion through coroutines", "local function f() coroutine.wrap(f)() end\nf()", "main.lua:1: C stack overflow" },
    { "a loop in __gc", "setmetatable({}, { __gc = function() while true do end end })", "__gc is not allowed" },
    { "text for a number", "\n\nplayer.set_health('full')", "main.lua:3: player.set_health: argument 1 must be a number" },
    { "a table for a number", "player.set_health({})", "argument 1 must be a number" },
    { "nothing for a number", "player.add_karma()", "player.add_karma: argument 1 is missing" },
    { "not a number", "player.set_health(0/0)", "argument 1 must be a number" },
    { "infinity", "player.set_position(1, 2, math.huge)", "argument 3 must be a number" },
    { "half a power", "player.has_power(1.5)", "must be a whole number" },
    { "too many arguments", "player.set_health(1, 2, 3)", "too many arguments" },
    { "nine arguments", "player.set_health(1, 2, 3, 4, 5, 6, 7, 8, 9)", "too many arguments" },
    { "unknown button", "pad.held('home')", "no button is called \"home\"" },
    { "unknown event", "game.on('explosion', print)", "main.lua:1: game.on: there is no event \"explosion\"" },
    { "game.on without a function", "game.on('tick', 5)", "main.lua:1: bad argument" },
    { "game.on in an event, for ever", "game.on('tick', function() game.on('died', print) end)", "more than 64 functions" },
    { "io", "\nio.open('x', 'w')", "main.lua:2: attempt to index a nil value (global 'io')" },
    { "os", "os.execute('calc')", "global 'os'" },
    { "require", "require('os')", "global 'require'" },
    { "package", "package.loadlib('x', 'y')", "global 'package'" },
    { "debug", "debug.sethook()", "global 'debug'" },
    { "load", "load('return 1')", "global 'load'" },
    { "loadfile", "loadfile('x')", "global 'loadfile'" },
    { "dofile", "dofile('x')", "global 'dofile'" },
    { "collectgarbage", "collectgarbage('stop')", "global 'collectgarbage'" },
    { "string.dump", "string.dump(function() end)", "field 'dump'" },
    { "a syntax error", "game.on('tick', function()\n  x = = 1\nend)", "scripts/main.lua:2: unexpected symbol near '='" },
    { "an error that is a table", "\nerror({})", "main.lua:2: an error that is no text but a table" },
    { "an error that is nil", "error()", "an error that is no text but a nil" },
    { "a field of nil", "local t\ngame.on('tick', function()\n  t.x = 1\nend)", "main.lua:3: attempt to index a nil value (upvalue 't')" },
};

static const char kGood[] =
    "ticks, seen, calls = 0, {}, 0\n"
    "game.on('spawned', function(e) seen[#seen + 1] = 'spawned ' .. tostring(e.respawn) end)\n"
    "game.on('tick', function(dt) assert(dt >= 0 and dt <= 0.1) ticks = ticks + 1\n"
    "  if pad.held('cross') then print(ticks > 1, table.concat(seen, '|'), game.option('loud'), game.option('none')) end end)\n"
    "for _, n in ipairs { 'died', 'damaged', 'healed', 'hit', 'defeated', 'landed', 'karma_changed', 'xp_changed', 'power_changed', 'energy_spent' } do\n"
    "  game.on(n, function(e) local k = {} for a, b in pairs(e) do k[#k + 1] = a .. '=' .. tostring(b) end table.sort(k)\n"
    "    seen[#seen + 1] = n .. ' ' .. table.concat(k, ' ') end) end\n";

static const char kApi[] =
    "local h, m = player.health() assert(h == 300 and m == 400)\n"
    "assert(player.set_health(1e9) == true and player.health() == 400)\n"
    "assert(player.set_health(-5) == true and player.health() == 1) player.set_health(300)\n"
    "assert(select('#', player.position()) == 4)\n"
    "local ok, why = player.set_position(1e9, 0, 0) assert(ok == false and why == 'outside the map')\n"
    "assert(player.set_position(4, 5, 6)) local x, y, z = player.position() assert(x == 4 and y == 5 and z == 6)\n"
    "assert(player.add_karma(5) == 15 and player.add_karma(1e7) == 3200 and select(2, player.karma()) == 'Guardian')\n"
    "assert(player.add_xp(7) == 57 and player.xp() == 57)\n"
    "assert(player.set_power(5, true) and player.has_power(5) and not player.has_power(6)) player.set_power(5, false)\n"
    "ok, why = player.set_power(6, true) assert(not ok and why == 'there is no such power')\n"
    "assert(game.in_mission() == false and player.on_ground() == true and game.option('loud') == false and game.option('none') == nil)\n"
    "assert(game.message('hello', nil) == true and game.message('again') == false)\n"
    "local n = 0 for i = 1, 40 do if not player.set_health(300) then n = n + 1 end end assert(n > 0)\n"
    "assert(api_version == nil and game.api_version == 1 and math.type(player.add_xp(0)) == 'integer')\n"
    "assert(('x1y2'):gsub('%d', '') == 'xy' and string.rep('ab', 3, ',') == 'ab,ab,ab' and utf8.len('\\u{633}') == 1)\n"
    "local co = coroutine.wrap(function() for i = 1, 3 do coroutine.yield(i) end end) assert(co() + co() + co() == 6)\n"
    "local ok2, e = pcall(player.set_health, 'x') assert(not ok2 and e:find('must be a number'))\n"
    "local r = { xpcall(function(a, b) coroutine.yield() end, print) } assert(r[1] == false)\n"
    "local a1, b1, c1 = xpcall(function(a, b) return a + b, 7 end, print, 1, 2) assert(a1 and b1 == 3 and c1 == 7)\n"
    "a1, b1 = xpcall(function() error('oh', 0) end, function(m) return m .. '!' end) assert(a1 == false and b1 == 'oh!')\n"
    "local cw = coroutine.wrap(function() return select(2, xpcall(function() return 1 + coroutine.yield(5) end, print)) end) assert(cw() == 5 and cw(2) == 3)\n"
    "print('api fine')\n";

int main(int argc, char** argv)
{
    if (argc < 2) return 2;
    s_dir = argv[1];
    setvbuf(stdout, NULL, _IONBF, 0);
    freopen(argc > 2 ? argv[2] : "log.txt", "w", stderr);      /* the host's own log */
    inf2_script_set_game(&kGame);
    char b[700];

    put(0, "Good mod", kGood, strlen(kGood));
    reload();
    check(inf2_script_running("Good mod") == 1 && !M[0].note[0], "the good mod runs", M[0].note);

    /* the API's values; then its events */
    put(1, "Api", kApi, strlen(kApi));
    reload();
    check(inf2_script_running("Api") == 1 && !strcmp(msg, "hello"), "the API's functions", M[1].note);
    frames(300);
    hp = 250; inf2_script_on_health(300, 250); frames(2);
    { const inf2_event e = { INF2_EV_HIT, { 24.75, 100, 1, 0 } }; inf2_script_post(&e); }
    ground = 0; frames(20); pos[2] = -500; frames(2); ground = 1; frames(2);
    en = 40; frames(2); power5 = 1; frames(2); xp += 3; frames(2);
    hp = 0; inf2_script_on_died(); frames(2); hp = 400; frames(2);
    M[0].opt = 1; reload(); frames(2);                                  /* an option picked: the same script goes on */
    pad = INF2_PAD_CROSS; frames(1); pad = 0;
    fflush(stderr);
    FILE* f = fopen(argc > 2 ? argv[2] : "log.txt", "rb");
    static char log[200000]; log[fread(log, 1, sizeof log - 1, f)] = 0; fclose(f);
    static const char* const want[] = { "Api: api fine", "Good mod: true spawned false|", "damaged amount=50 health=250", "hit amount=24.75 civilian=false health=100 melee=true",
        "landed air_time=", "height=506", "energy_spent amount=60 energy=40", "power_changed owned=true power=5", "xp_changed new=60 old=57", "|died |spawned true", " true nil" };
    for (size_t i = 0; i < sizeof want / sizeof want[0]; i++) check(strstr(log, want[i]) != NULL, "event / value in the log:", want[i]);

    /* the PC stalls for 0.4 s or more inside a script's call: not the script's fault */
    static const char kStall[] = "game.on('tick', function() if not X then X = 1 game.message('stall') for i = 1, 50000 do end end end)";
    put(1, "Stall", kStall, strlen(kStall)); reload();
    check(inf2_script_running("Stall") == 1 && !M[1].note[0] && s_worst > 0.3, "a stall of the PC in a script", M[1].note);

    /* the benchmark: nothing runs, what happens meanwhile is forgotten, the first tick after it has no time in it */
    static const char kHeld[] = "local n, hits = 0, 0 game.on('hit', function() hits = hits + 1 end)\n"
        "game.on('tick', function(dt) n = n + 1 if n > 100 and dt > 0.02 then game.message('dt ' .. dt) end player.set_energy(100 * hits + math.min(n, 99)) end)";
    put(1, "Held", kHeld, strlen(kHeld)); reload(); frames(100);
    msg[0] = 0;
    { const inf2_event e = { INF2_EV_HIT, { 1, 1, 0, 0 } };
      for (int k = 0; k < 40; k++) { inf2_script_post(&e); (void)inf2_script_wanted(); inf2_script_hold(); nap(); }
      const float was_en = en; frames(1);
      check(was_en == 99 && en == 99 && !msg[0], "held for the benchmark", msg);
      inf2_script_post(&e); frames(2);
      check(en == 199 && !M[1].note[0], "and it goes on after it", M[1].note); }
    en = 100;

    /* inside every limit, and still most of each frame */
    static const char kHog[] = "local s = ('ab'):rep(2000000)\ngame.on('tick', function() for i = 1, 6 do s:upper() end end)";
    put(1, "Hog", kHog, strlen(kHog)); reload();
    for (int k = 0; k < 40 && !M[1].note[0]; k++) frames(10);
    check(strstr(M[1].note, "ms of every frame") && !inf2_script_running("Hog") && inf2_script_running("Good mod") == 1, "a script that is always slow", M[1].note);

    /* the two example mods of the kit */
    if (argc > 3) {
        snprintf(M[1].path, sizeof M[1].path, "%s/second-wind/scripts/main.lua", argv[3]);
        strcpy(M[1].mod, "second-wind"); reload();
        inf2_event e = { INF2_EV_DEFEATED, { 1, 1, 7 } };
        hp = 200; en = 100; frames(100);
        inf2_script_post(&e); frames(3);
        check(hp == 200 && en == 100, "second-wind: nothing for a civilian", M[1].note);
        e.v[1] = 0; inf2_script_post(&e); frames(3);
        check(hp == 232 && en == 120, "second-wind: health and energy for an enemy", M[1].note);
        hp = 50; inf2_script_on_health(232, 50); frames(100);
        check(hp == 240 && !strcmp(msg, "Second wind!"), "second-wind: saved at 50 of 400", msg);
        hp = 50; inf2_script_on_health(240, 50); frames(100);
        check(hp == 50 && !M[1].note[0], "second-wind: not twice in a minute", M[1].note);
        snprintf(M[1].path, sizeof M[1].path, "%s/big-landings/scripts/main.lua", argv[3]);
        strcpy(M[1].mod, "big-landings"); reload();
        const uint32_t was = xp;
        pos[2] = 3000; ground = 0; for (const double t0 = now(); now() - t0 < 2.6; ) frames(1);
        pos[2] = 0; frames(5); ground = 1; frames(5);
        check(xp > was && strstr(msg, "in the air") && !M[1].note[0], "big-landings: XP for a long fall", msg);
        hp = 400; en = 200;
    }

    /* every bad script, beside the good one */
    for (size_t i = 0; i < sizeof kBad / sizeof kBad[0]; i++) {
        M[1].note[0] = 0;
        put(1, "Bad mod", kBad[i].text, strlen(kBad[i].text));
        reload();
        for (int k = 0; k < 10 && !M[1].note[0]; k++) frames(10);
        snprintf(b, sizeof b, "%s  [longest frame %.0f ms]", M[1].note, 1000 * s_worst);
        check(strstr(M[1].note, kBad[i].want) && !inf2_script_running("Bad mod") && inf2_script_running("Good mod") == 1 && !M[0].note[0] && s_worst < SLOWEST, kBad[i].what, b);
    }
    /* files */
    put(1, "Bad mod", "\x1BLuaT", 5); reload();
    check(strstr(M[1].note, "main.lua: not a text file") != NULL, "compiled Lua", M[1].note);
    put(1, "Bad mod", "x = 1\0y", 7); reload();
    check(strstr(M[1].note, "not a text file") != NULL, "a zero byte", M[1].note);
    char* big = (char*)malloc(1100000); memset(big, ' ', 1100000);
    put(1, "Bad mod", big, 1100000); reload();
    check(strstr(M[1].note, "larger than 1 MB") != NULL, "a file over 1 MB", M[1].note);
    put(1, "Bad mod", "\xEF\xBB\xBFx = 1", 8); reload();
    check(inf2_script_running("Bad mod") == 1 && !M[1].note[0], "mended and saved again: it runs", M[1].note);
    strcpy(M[1].path, "nowhere/main.lua"); reload();
    check(strstr(M[1].note, "cannot be opened") != NULL, "a missing file", M[1].note);
    m_n = 1; reload();
    check(inf2_script_running("Bad mod") == 0 && inf2_script_running("Good mod") == 1, "a mod turned off", M[1].note);
    m_n = 0; reload(); frames(3);
    check(g_inf2_script_mask == 0 && !inf2_script_wanted(), "no mod on: nothing listens", "");
    printf("%d ok, %d failed\n", s_pass, s_fail);
    return s_fail != 0;
}
