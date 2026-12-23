/*
 * inf2_script_lua.c -- the script host's language: Lua 5.4 (inf2_script.h; docs/SCRIPTING.md "The sandbox").
 *
 * BUILD: compiled in when Lua's own source (5.4.4 or newer 5.4, unchanged) is in engine/third_party/lua, as its release has
 * it (lua/src/lua.h ...) or flat (lua/lua.h ...). Without it this file is one function that returns NULL and the port
 * says that it cannot run scripts. Lua's .c files are included here, so no build file changes; after adding the source to
 * a tree that was built before, touch this file once (the build system cannot know a missing header).
 *
 * THE SANDBOX, what a script can and cannot do:
 *  - Each script file has its own lua_State: no script sees another's globals or breaks another's tables.
 *  - Opened: the base functions without dofile, loadfile, load, require, collectgarbage and warn; string (without dump),
 *    table, math, utf8, coroutine. loslib.c, liolib.c, loadlib.c, ldblib.c and linit.c are not even compiled. Text only:
 *    compiled Lua is refused twice (the host's first-byte check, mode "t" here).
 *  - Work: INSTR_LOAD / INSTR_EVENT virtual machine steps per call into the script, and CPU_S seconds of processor time as a second net.
 *    The count hook raises the error; once over the limit it raises at every step, so pcall cannot catch it and go on.
 *    A coroutine takes the hook over from the state that makes it (lua_newthread), and the counter is the script's.
 *    Library loops that run no Lua steps count too: pattern matching and table.move / insert / remove / sort / concat
 *    (the macros around lstrlib.c / ltablib.c below), string.rep (its own, limited version).
 *    Lua turns the hook off in three places, each closed here: a finaliser (below), an xpcall handler (l_xpcall) and the
 *    __close functions of a coroutine that died in the hook (inf2_closethread).
 *  - Memory: MEM_MAX bytes per script, and ALLOC_CALL bytes handed out per call (many big strings cost time, not memory).
 *  - setmetatable refuses __gc: Lua runs finalisers with hooks off, the one place a loop could not be stopped.
 *  - A script can only change the game through inf2_script_call, which checks every argument. Numbers are doubles there; no
 *    address, pointer or handle is ever given to a script.
 * A script sees no address of the game; tostring({}) shows Lua's own, as everywhere.
 * An error (the script's or the API's) leaves the event with "file:line: text"; the host switches that script off and
 * closes its state. Nothing of the game is on the C stack between lua_pcall and the error, so Lua's longjmp skips only
 * Lua's and this file's frames.
 */
#include "inf2_script.h"

#if defined(__has_include)
#  if __has_include("../../third_party/lua/src/lua.h")
#    define INF2_LUA 1
#    define L_(f) INF2_STR(../../third_party/lua/src/f)
#  elif __has_include("../../third_party/lua/lua.h")
#    define INF2_LUA 1
#    define L_(f) INF2_STR(../../third_party/lua/f)
#  endif
#endif
#define INF2_STR(x) INF2_STR2(x)
#define INF2_STR2(x) #x

#ifndef INF2_LUA
const inf2_script_lang* inf2_script_lua(void) { return 0; }
#else

#if defined(__clang__)
#pragma clang diagnostic ignored "-Wmacro-redefined"
#pragma clang diagnostic ignored "-Wunused-function"
#pragma clang diagnostic ignored "-Wstring-plus-int"
#endif

/* Lua in one unit, everything static */
#define LUA_CORE
#define LUA_LIB
#define MAKE_LIB
#include L_(lprefix.h)
#include <assert.h>
#include <ctype.h>
#include <errno.h>
#include <float.h>
#include <limits.h>
#include <locale.h>
#include <math.h>
#include <setjmp.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <windows.h>
#endif
#include L_(luaconf.h)
#undef LUAI_FUNC
#undef LUAI_DDEC
#undef LUAI_DDEF
#undef LUA_API
#undef LUALIB_API
#undef LUAMOD_API
#define LUAI_FUNC static
#define LUAI_DDEC(def)
#define LUAI_DDEF static
#define LUA_API static
#define LUALIB_API static
#define LUAMOD_API static

#undef LUAI_MAXSTACK
#define LUAI_MAXSTACK 200000          /* endless recursion ends as "stack overflow", before it ends as "too much memory" */

/* the work a library loop does, counted like the machine's own steps (inf2_lua_work below) */
struct lua_State;
static void inf2_lua_work(struct lua_State* L, int n);
/* "not enough memory" has no line in Lua: note it where it is raised */
static void inf2_lua_nomem(struct lua_State* L);
#include L_(lua.h)
#include L_(ldo.h)
#include L_(lmem.h)
#undef luaM_error
#define luaM_error(L) (inf2_lua_nomem(L), luaD_throw(L, LUA_ERRMEM))

#include L_(lzio.c)
#include L_(lctype.c)
#include L_(lopcodes.c)
#include L_(lmem.c)
#include L_(lundump.c)
#include L_(ldump.c)
#include L_(lstate.c)
#include L_(lgc.c)
#include L_(llex.c)
#include L_(lcode.c)
#include L_(lparser.c)
#include L_(ldebug.c)
#include L_(lfunc.c)
#include L_(lobject.c)
#include L_(ltm.c)
#include L_(lstring.c)
#include L_(ltable.c)
#include L_(ldo.c)
#include L_(lvm.c)
#include L_(lapi.c)
#include L_(lauxlib.c)
#include L_(lbaselib.c)
#include L_(lmathlib.c)
#include L_(lutf8lib.c)
/* the state whose C function runs now: the main one, or the coroutine being resumed (one thread runs scripts) */
static struct lua_State* s_work_L;
static int inf2_resume(lua_State* co, lua_State* from, int narg, int* nres)
{
    s_work_L = co;
    const int r = lua_resume(co, from, narg, nres);          /* protected: it always comes back here */
    s_work_L = from;
    return r;
}
static int inf2_closethread(lua_State* co, lua_State* from)   /* runs the coroutine's __close functions */
{
    co->allowhook = 1;                                       /* an error out of the hook leaves it off in a dead coroutine */
    s_work_L = co;
    const int r = lua_closethread(co, from);
    s_work_L = from;
    return r;
}
#define lua_resume inf2_resume
#define lua_closethread inf2_closethread
#include L_(lcorolib.c)
#undef lua_resume
#undef lua_closethread
#if LUA_VERSION_NUM != 504 || !defined(l_unlikely)
#error "engine/third_party/lua must be Lua 5.4.4 or a newer 5.4"
#endif
/* ltablib.c loops over lua_geti without running a step (table.move({}, 1, 1e9, 2)): count each one */
#define lua_geti(L, i, n) (inf2_lua_work(L, 1), lua_geti(L, i, n))
#include L_(ltablib.c)
#undef lua_geti
/* lstrlib.c: match() tests its recursion depth with l_unlikely at every try of a pattern, where `ms` is not always in
 * scope: the running state is s_work_L */
#undef l_unlikely
#define l_unlikely(x) (inf2_lua_work(s_work_L, 10), luai_unlikely(x))
#include L_(lstrlib.c)
#undef l_unlikely
#define l_unlikely(x) luai_unlikely(x)

/* ---- one script -------------------------------------------------------------------------------------------------- */
enum { INSTR_LOAD = 5000000, INSTR_EVENT = 500000, HOOK_STEP = 1000 };
#ifndef CPU_S
#define CPU_S 0.25
#endif
#define MEM_MAX ((size_t)16 << 20)
#define ALLOC_CALL ((size_t)64 << 20)
#define STR_MAX ((size_t)4 << 20)

typedef struct {
    inf2_script* s;
    lua_State* L;
    size_t mem, call_alloc;
    long left;                         /* steps left in this call */
    int over;                          /* this call went over a limit: every step raises now */
    int running;                       /* inside a call into the script */
    double t0;
    int chunk;                         /* the compiled file */
    int handler[INF2_EV_COUNT];        /* a table of functions, or LUA_NOREF */
    char file[200];
    char why[280], nomem[280];         /* where this call first went over the limit / last ran out of memory */
} Inst;

/* processor time of this thread: a stall of the PC (the disk, another program) inside a script's call is not the script's */
static double cpu_s(void)
{
#ifdef _WIN32
    FILETIME a, b, k, u;
    if (!GetThreadTimes(GetCurrentThread(), &a, &b, &k, &u)) return 0.0;
    return 1e-7 * ((double)k.dwLowDateTime + (double)u.dwLowDateTime + 4294967296.0 * ((double)k.dwHighDateTime + (double)u.dwHighDateTime));
#else
    struct timespec t;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t);
    return (double)t.tv_sec + 1e-9 * (double)t.tv_nsec;
#endif
}

static Inst* inst_of(lua_State* L) { void* p; memcpy(&p, lua_getextraspace(L), sizeof p); return (Inst*)p; }

static void* host_alloc(void* ud, void* ptr, size_t osize, size_t nsize)
{
    Inst* I = (Inst*)ud;
    if (!ptr) osize = 0;
    if (!nsize) { free(ptr); I->mem -= osize; return NULL; }
    if (nsize > osize) {
        if (I->mem - osize + nsize > MEM_MAX) return NULL;
        if (I->running) { I->call_alloc += nsize - osize; if (I->call_alloc > ALLOC_CALL) return NULL; }
    }
    void* p = realloc(ptr, nsize);
    if (p) I->mem += nsize - osize;
    return p;
}

static void say_where(lua_State* L, Inst* I, char* to, size_t cap, const char* what)   /* the innermost line of the script */
{
    lua_Debug d;
    int line = 0;
    for (int k = 0; !line && lua_getstack(L, k, &d); k++) { lua_getinfo(L, "l", &d); if (d.currentline > 0) line = d.currentline; }
    if (line) snprintf(to, cap, "%s:%d: %s", I->file, line, what); else snprintf(to, cap, "%s: %s", I->file, what);
}
static void inf2_lua_nomem(struct lua_State* L)
{
    Inst* I = inst_of(L);
    if (I && I->running) say_where(L, I, I->nomem, sizeof I->nomem, "the script used too much memory");
}
static void too_long(lua_State* L, Inst* I)
{
    if (!I->over) say_where(L, I, I->why, sizeof I->why, "the script took too long (an endless loop?)");
    I->over = 1;
    lua_sethook(L, lua_gethook(L), LUA_MASKCOUNT, 1);
    lua_pushstring(L, I->why);
    lua_error(L);
}
static void hook(lua_State* L, lua_Debug* ar)
{
    (void)ar;
    Inst* I = inst_of(L);
    if (I->over) too_long(L, I);
    I->left -= HOOK_STEP;
    if (I->left <= 0 || cpu_s() - I->t0 > CPU_S) too_long(L, I);
}
static void inf2_lua_work(struct lua_State* L, int n)
{
    if (!L) return;
    Inst* I = inst_of(L);
    if (!I || !I->running) return;
    I->left -= n;
    if (I->left <= 0) too_long(L, I);
}

/* the error's text with the script's own line; an API error is raised by luaL_error, which adds it */
static int on_error(lua_State* L)
{
    if (lua_type(L, 1) != LUA_TSTRING) {
        luaL_where(L, 2);                 /* 1 = error(), 2 = who called it */
        lua_pushfstring(L, "an error that is no text but a %s", luaL_typename(L, 1));
        lua_concat(L, 2);
    }
    return 1;
}

static int run(Inst* I, int nargs, long steps, char* err, size_t cap)
{
    lua_State* L = I->L;
    const int h = lua_gettop(L) - nargs;
    lua_pushcfunction(L, on_error);
    lua_insert(L, h);
    I->left = steps; I->over = 0; I->call_alloc = 0; I->t0 = cpu_s();
    lua_sethook(L, hook, LUA_MASKCOUNT, HOOK_STEP);
    s_work_L = L;
    I->running = 1;
    const int r = lua_pcall(L, nargs, 0, h);
    I->running = 0;
    s_work_L = NULL;
    lua_sethook(L, NULL, 0, 0);
    if (r != LUA_OK) {
        const char* m = r == LUA_ERRMEM ? I->nomem : lua_tostring(L, -1);
        /* coroutine.wrap puts its own line before the error's: keep the innermost */
        const size_t f = strlen(I->file);
        for (const char* n = m; n; ) {
            n = strncmp(m, I->file, f) ? NULL : strstr(m + f, ": ");
            if (n && !strncmp(n + 2, I->file, f) && n[2 + f] == ':') m = n + 2; else n = NULL;
        }
        snprintf(err, cap, "%s", m ? m : "an error without a text");
    }
    if (I->over) snprintf(err, cap, "%s", I->why);          /* also when the script caught it and came to its end */
    lua_settop(L, h - 1);
    return r == LUA_OK && !I->over;
}

/* ---- what a script sees --------------------------------------------------------------------------------------------- */
static int l_api(lua_State* L)                     /* upvalue 1: the function's number */
{
    Inst* I = inst_of(L);
    inf2_val a[INF2_MAX_ARGS], r[INF2_MAX_RESULTS];
    char err[240] = "";
    int na = lua_gettop(L);
    if (na > INF2_MAX_ARGS) return luaL_error(L, "too many arguments");
    for (int k = 0; k < na; k++) {
        a[k].t = 0; a[k].n = 0; a[k].s = NULL;
        switch (lua_type(L, k + 1)) {
        case LUA_TNUMBER:  a[k].t = 'n'; a[k].n = (double)lua_tonumber(L, k + 1); break;
        case LUA_TBOOLEAN: a[k].t = 'b'; a[k].n = lua_toboolean(L, k + 1); break;
        case LUA_TSTRING:  a[k].t = 's'; a[k].s = lua_tostring(L, k + 1); break;
        case LUA_TNIL:     break;
        default:           a[k].t = '?'; break;
        }
    }
    const int n = inf2_script_call(I->s, (int)lua_tointeger(L, lua_upvalueindex(1)), a, na, r, err, sizeof err);
    if (n < 0) return luaL_error(L, "%s", err);
    for (int k = 0; k < n; k++) {
        if (r[k].t == 'n') {
            if (r[k].n == floor(r[k].n) && fabs(r[k].n) < 2147483648.0) lua_pushinteger(L, (lua_Integer)r[k].n); else lua_pushnumber(L, r[k].n);
        }
        else if (r[k].t == 'b') lua_pushboolean(L, r[k].n != 0.0);
        else if (r[k].t == 's') lua_pushstring(L, r[k].s);
        else lua_pushnil(L);
    }
    return n;
}

static int l_on(lua_State* L)                      /* game.on(event, function) */
{
    Inst* I = inst_of(L);
    const char* name = luaL_checkstring(L, 1);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    for (int e = 0; e < INF2_EV_COUNT; e++) {
        if (strcmp(inf2_ev_descs[e].name, name)) continue;
        if (I->handler[e] == LUA_NOREF) { lua_newtable(L); I->handler[e] = luaL_ref(L, LUA_REGISTRYINDEX); }
        lua_rawgeti(L, LUA_REGISTRYINDEX, I->handler[e]);
        const lua_Integer n = (lua_Integer)lua_rawlen(L, -1);
        if (n >= 64) return luaL_error(L, "game.on: more than 64 functions for \"%s\" (call it once, not in an event)", name);
        lua_pushvalue(L, 2);
        lua_rawseti(L, -2, n + 1);
        inf2_script_listen(I->s, e);
        return 0;
    }
    return luaL_error(L, "game.on: there is no event \"%s\"", name);
}

static int l_print(lua_State* L)
{
    luaL_Buffer b;
    const int n = lua_gettop(L);
    luaL_buffinit(L, &b);
    for (int i = 1; i <= n; i++) {
        if (i > 1) luaL_addchar(&b, ' ');
        luaL_tolstring(L, i, NULL);
        luaL_addvalue(&b);
    }
    luaL_pushresult(&b);
    inf2_script_log(inst_of(L)->s, lua_tostring(L, -1));
    return 0;
}

static int l_setmetatable(lua_State* L)            /* upvalue 1: Lua's own */
{
    if (lua_type(L, 2) == LUA_TTABLE) {
        lua_pushstring(L, "__gc");
        lua_rawget(L, 2);
        if (!lua_isnil(L, -1)) return luaL_error(L, "setmetatable: __gc is not allowed");
        lua_pop(L, 1);
    }
    const int n = lua_gettop(L);
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, n, 1);
    return 1;
}

/* xpcall with the handler run after the failed call is gone, not inside it: an error raised by the count hook would run a
 * handler with the hook off, and one that loops could not be stopped. (Nothing is lost: there is no debug.traceback.) */
static int xp_finish(lua_State* L, int status, lua_KContext k)
{
    if (status == LUA_OK || status == LUA_YIELD) return lua_gettop(L) - (int)k;
    lua_pushboolean(L, 0);
    lua_pushvalue(L, 2);
    lua_pushvalue(L, -3);
    lua_call(L, 1, 1);
    return 2;
}
static int l_xpcall(lua_State* L)
{
    const int n = lua_gettop(L);
    luaL_checktype(L, 2, LUA_TFUNCTION);
    lua_pushboolean(L, 1);
    lua_pushvalue(L, 1);
    lua_rotate(L, 3, 2);                       /* f, handler, true, f, arguments */
    return xp_finish(L, lua_pcallk(L, n - 2, LUA_MULTRET, 0, 2, xp_finish), 2);
}

static int l_rep(lua_State* L)
{
    size_t l, sl = 0;
    const char* s = luaL_checklstring(L, 1, &l);
    const lua_Integer n = luaL_checkinteger(L, 2);
    const char* sep = luaL_optlstring(L, 3, "", &sl);
    if (n <= 0 || l + sl == 0) { lua_pushliteral(L, ""); return 1; }
    if ((lua_Unsigned)n > STR_MAX / (l + sl)) return luaL_error(L, "string.rep: the result is too long");
    luaL_Buffer b;
    luaL_buffinit(L, &b);
    for (lua_Integer i = 0; i < n; i++) { if (i && sl) luaL_addlstring(&b, sep, sl); luaL_addlstring(&b, s, l); }
    luaL_pushresult(&b);
    return 1;
}

static int l_open(lua_State* L)                    /* protected: the script's world */
{
    static const luaL_Reg libs[] = { { "_G", luaopen_base }, { "string", luaopen_string }, { "table", luaopen_table },
                                     { "math", luaopen_math }, { "utf8", luaopen_utf8 },
                                     { "coroutine", luaopen_coroutine } };
    for (size_t i = 0; i < sizeof libs / sizeof libs[0]; i++) { luaL_requiref(L, libs[i].name, libs[i].func, 1); lua_pop(L, 1); }
    static const char* const gone[] = { "dofile", "loadfile", "load", "collectgarbage", "warn", "require" };
    for (size_t i = 0; i < sizeof gone / sizeof gone[0]; i++) { lua_pushnil(L); lua_setglobal(L, gone[i]); }
    lua_getglobal(L, "setmetatable"); lua_pushcclosure(L, l_setmetatable, 1); lua_setglobal(L, "setmetatable");
    lua_pushcfunction(L, l_xpcall); lua_setglobal(L, "xpcall");
    lua_pushcfunction(L, l_print); lua_setglobal(L, "print");
    lua_getglobal(L, "string");
    lua_pushnil(L); lua_setfield(L, -2, "dump");
    lua_pushcfunction(L, l_rep); lua_setfield(L, -2, "rep");
    lua_pop(L, 1);
    lua_pushnil(L); lua_setfield(L, LUA_REGISTRYINDEX, LUA_LOADED_TABLE);   /* nothing reads it without require */

    for (int i = 0; i < inf2_script_fn_count(); i++) {
        const inf2_fn_desc* f = inf2_script_fn(i);
        if (lua_getglobal(L, f->table) != LUA_TTABLE) { lua_pop(L, 1); lua_newtable(L); lua_pushvalue(L, -1); lua_setglobal(L, f->table); }
        lua_pushinteger(L, i);
        lua_pushcclosure(L, l_api, 1);
        lua_setfield(L, -2, f->name);
        lua_pop(L, 1);
    }
    lua_getglobal(L, "game");
    lua_pushcfunction(L, l_on); lua_setfield(L, -2, "on");
    lua_pushinteger(L, INF2_SCRIPT_API); lua_setfield(L, -2, "api_version");
    lua_pop(L, 1);
    return 0;
}

static int l_dispatch(lua_State* L)                /* (event, table) with one light userdata: the event */
{
    const inf2_event* e = (const inf2_event*)lua_touserdata(L, 1);
    Inst* I = inst_of(L);
    const inf2_ev_desc* d = &inf2_ev_descs[e->type];
    lua_rawgeti(L, LUA_REGISTRYINDEX, I->handler[e->type]);           /* 2: the functions */
    const lua_Integer n = (lua_Integer)lua_rawlen(L, 2);
    for (lua_Integer i = 1; i <= n; i++) {
        lua_rawgeti(L, 2, i);
        if (e->type == INF2_EV_TICK) lua_pushnumber(L, e->v[0]);      /* tick(dt): a number, no table every frame */
        else {
            lua_createtable(L, 0, INF2_EV_FIELDS);
            for (int f = 0; f < INF2_EV_FIELDS && d->f[f].name; f++) {
                if (d->f[f].kind == 'b') lua_pushboolean(L, e->v[f] != 0.0);
                else if (e->v[f] == floor(e->v[f]) && fabs(e->v[f]) < 2147483648.0) lua_pushinteger(L, (lua_Integer)e->v[f]);
                else lua_pushnumber(L, e->v[f]);
                lua_setfield(L, -2, d->f[f].name);
            }
        }
        lua_call(L, 1, 0);
    }
    return 0;
}

static void lang_close(void* p)
{
    Inst* I = (Inst*)p;
    if (I->L) lua_close(I->L);
    free(I);
}

/* On the loader's thread; the main thread takes the state over through the loader's release / acquire. */
static void* lang_compile(inf2_script* s, const char* file, const char* text, size_t n, char* err, size_t cap)
{
    Inst* I = (Inst*)calloc(1, sizeof *I);
    if (!I) { snprintf(err, cap, "not enough memory"); return NULL; }
    I->s = s;
    snprintf(I->file, sizeof I->file, "%s", file);
    for (int e = 0; e < INF2_EV_COUNT; e++) I->handler[e] = LUA_NOREF;
    lua_State* L = I->L = lua_newstate(host_alloc, I);
    if (!L) { free(I); snprintf(err, cap, "not enough memory"); return NULL; }
    void* p = I;
    memcpy(lua_getextraspace(L), &p, sizeof p);
    char name[220];
    snprintf(name, sizeof name, "@%s", file);
    lua_pushcfunction(L, l_open);
    if (lua_pcall(L, 0, 0, 0) != LUA_OK || luaL_loadbufferx(L, text, n, name, "t") != LUA_OK) {
        const char* m = lua_tostring(L, -1);
        snprintf(err, cap, "%s", m ? m : "it could not be read");
        lang_close(I);
        return NULL;
    }
    I->chunk = luaL_ref(L, LUA_REGISTRYINDEX);
    return I;
}

static int lang_start(void* p, char* err, size_t cap)
{
    Inst* I = (Inst*)p;
    lua_rawgeti(I->L, LUA_REGISTRYINDEX, I->chunk);
    luaL_unref(I->L, LUA_REGISTRYINDEX, I->chunk);
    return run(I, 0, INSTR_LOAD, err, cap);
}

static int lang_event(void* p, const inf2_event* e, char* err, size_t cap)
{
    Inst* I = (Inst*)p;
    if (I->handler[e->type] == LUA_NOREF) return 1;
    lua_pushcfunction(I->L, l_dispatch);
    lua_pushlightuserdata(I->L, (void*)e);
    return run(I, 1, INSTR_EVENT, err, cap);
}

const inf2_script_lang* inf2_script_lua(void)
{
    static const inf2_script_lang k = { "Lua 5.4", lang_compile, lang_start, lang_event, lang_close };
    return &k;
}
#endif
