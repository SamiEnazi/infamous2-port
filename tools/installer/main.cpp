// main.cpp -- "inFAMOUS 2.exe": the port's installer and launcher in one native window (SDL3 + Dear ImGui's draw
// lists), in the "Living comic" look. It sits in the port's folder, next to tools\.
//
// The game is not built yet: choose it, INSTALL!, then PLAY!. It is built: PLAY!, the F2 menu's settings, update.
// The work is done by the port's own scripts (steps.cpp starts them, in a window of their own in the taskbar):
// tools\run_steps.ps1 (setup_build.ps1 or update_port.ps1) and tools\play.ps1. This program itself downloads
// nothing, writes only settings.ini (and the empty file work\skip-shaders for "Skip"), and changes nothing in Windows.
//
// On Linux the script is tools/window.sh, and there is a page more, Tools: the player's AppImage, what this PC lacks, the folders.
//
// Mouse, keyboard (Tab, arrows, Enter, Esc) and gamepad (d-pad or left stick, A, B, shoulders for the tabs).
// In English, in Chinese, or in Arabic from right to left (lang.h): every place below is the English window's, x is counted from the side
// a line is read from.
//   --folder <port>   another folder than the program's own      --game <folder|.iso|.pkg>   picks the game
//   --update          updates at once (F2 > Update in the game: tools\update_check.ps1)
//   --updated         started by the program it replaces, after an update
// Only in a test build (build.cmd pictures): --page install|picked|working|shaders|failed|key|home|update, --scale 1.5,
// --shot <file.bmp> (one frame, then it ends), --do <keys and clicks> (PictureInput) before that frame.

#include "comic.h"
#include "fonts.h"
#include "imgui.h"
#include "lang.h"
#include "plan.h"
#include "render_sdl.h"
#include "settings.h"
#include "steps.h"
#include "../../engine/libs/video/vk_overlay_lang.h"
#define SDL_MAIN_HANDLED
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <vector>

using namespace Comic;
namespace fs = std::filesystem;

static const char* const Title = "inFAMOUS 2 PC port";
static const int BaseW = 1100, BaseH = 640, SideW = 600;
static const float PageX = SideW + 30, PageW = BaseW - SideW - 66;
#ifdef _WIN32
static const bool Linux = false;
static const char* const Intro = "Builds the game from your own copy. Your copy is not changed, and nothing is installed in Windows.";
#else
static const bool Linux = true;
static const char* const Intro = "Builds the game from your own copy. Your copy is not changed.";
#endif
static const char* const Welcome = "Meanwhile, on your PC... New Marais, built from your own game, is ready.";

// the build's ten steps in the player's words; each ends with the script's step of that number
struct Phase { const char* text; int last; };
#ifdef _WIN32
static const Phase Phases[] = { { "Check your game and this PC", 1 }, { "Unpack the port's tools", 2 }, { "Get Sony's update and system files", 3 },
                                { "Unlock the game's files", 7 }, { "Build the game (the long part)", 8 }, { "Finish up", 10 } };
#else
static const Phase Phases[] = { { "Check your game and this PC", 1 }, { "Unpack the port's tools", 2 }, { "Get Sony's update and system files", 3 },
                                { "Unlock the game's files", 6 }, { "Build the game (the long part)", 7 }, { "Finish up", 8 } };
#endif

enum class Page { Broken, Install, Working, Failed, Home, Update, Tools };

static SDL_Window* window;
static SDL_Renderer* renderer;
static SDL_Texture* backdrop;
static std::vector<unsigned char> art;   // the game's own picture (PIC1.PNG), from the player's copy
static int artW, artH;
static float scale = 1, forcedScale, windowW = BaseW;   // windowW: the window, in design pixels
static Uint32 pickEvent;

static std::string root;                 // the port's folder
static Page page = Page::Install;
static Steps steps;
static Play play;
static Uint64 playSince;
static Settings settings;
static size_t tab;
static std::string pick, pickWhat, keyFile, caption = Intro, help;
static std::string pickNeeds, pickProblem, pickNote;   // what tools\check_game.ps1 said: "disc-key" or "rap"; what is wrong; what is good to know
static std::string reportSays;            // under the report's button, once it was pressed
static Task check, hd, report;           // the small scripts beside the steps
static std::string hdZip;                // the HD textures' zip, waiting until the game is built
static bool hdAsked;                     // their page was opened: the zip is to be dropped here
static fs::file_time_type exeTime;       // this program's file, as it was at the start
static bool pickGood, running = true, discord = true, updates = true;
static bool readOnly;                    // the port's folder can't be written
static bool pickingKey;                  // the file window is for the key or license, not for the game
// Linux: what tools/window.sh look and online said
static Task look, online, packages, small;
static std::string missing, missingHow, appImage, appVersion, appState, appNext, appBefore, appBeforeSize, newest;
static bool canInstall, noFuse, goOnWithout, copyGame, appToo = true;
static bool pickingAppImage, pickingAppFolder;   // the file window is for one of these
static Uint64 resetArmed;
static float phase;                      // the bar's stripes
static std::string sessionLang;          // the language chosen where settings.ini can't be written ("": what settings.ini says)

// ---------------------------------------------------------------- the folder and the game (read only)

static bool IsFile(const std::string& p, bool notEmpty = false)
{
    SDL_PathInfo i;
    return SDL_GetPathInfo(p.c_str(), &i) && i.type == SDL_PATHTYPE_FILE && (!notEmpty || i.size > 0);
}
static bool IsDir(const std::string& p) { SDL_PathInfo i; return SDL_GetPathInfo(p.c_str(), &i) && i.type == SDL_PATHTYPE_DIRECTORY; }

static bool HasPort() { return Linux ? IsFile(root + "/tools/setup.sh") && IsFile(root + "/tools/window.sh") : IsFile(root + "/tools/setup_build.ps1") && IsFile(root + "/tools/run_steps.ps1"); }

// a line of a small text file ("" when there is none)
static std::string LineOf(const std::string& file, int line)
{
    std::ifstream f(fs::u8path(file));
    std::string l;
    for (int i = 0; i <= line; i++) if (!std::getline(f, l)) return "";
    while (!l.empty() && (l.back() == '\r' || l.back() == '\n')) l.pop_back();
    return l;
}

// The game's copy in this folder is there, and whole: tools/game_source.py writes "complete": false when it starts one.
static bool HasGame()
{
    if (IsDir(root + "/game/psn")) return true;   // (an old install)
    if (!IsDir(root + "/game/disc/PS3_GAME")) return false;
    std::ifstream f(fs::u8path(root + "/game/disc/.port-source.json"));
    std::string all((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return all.find("\"complete\": false") == std::string::npos;
}

static bool Built()
{
    std::string b = root + "/work/port/build/";
    if (Linux) return HasGame() && IsFile(b + "Infamous2Recomp", true) && (IsFile(b + "libInfamous2Game.so", true) || IsFile(b + "libInfamous2Game_v2.so", true));
    return HasGame() && IsFile(b + "Infamous2Recomp.exe", true) && (IsFile(b + "Infamous2Game.dll", true) || IsFile(b + "Infamous2Game_v2.dll", true));
}

// the install, the settings and the saves are all written in here
static bool CanWrite()
{
    fs::path t = fs::u8path(root + "/write-test.tmp");
    bool ok;
    { std::ofstream f(t, std::ios::binary); f << "x"; f.flush(); ok = f.good(); }
    std::error_code e;
    fs::remove(t, e);
    return ok;
}

// this program's own file, in the port's folder (an update puts a new one there)
static std::string OwnFile() { return root + (Linux ? "/work/installer/inFAMOUS 2" : "/inFAMOUS 2.exe"); }

static std::string Version()   // "v0.6.4" of port-version.txt's first line
{
    std::ifstream f(fs::u8path(root + "/port-version.txt"));
    std::string l;
    std::getline(f, l);
    size_t v = l.find(" v");
    return v == std::string::npos ? "" : l.substr(v + 1, l.find(' ', v + 1) - v - 1);
}

// one text value of a PARAM.SFO ("TITLE", "TITLE_ID")
static std::string SfoText(const std::string& file, const char* key)
{
    size_t n = 0;
    Uint8* d = (Uint8*)SDL_LoadFile(file.c_str(), &n);
    std::string out;
    auto u16 = [&](size_t o) { return o + 2 <= n ? (size_t)d[o] | (size_t)d[o + 1] << 8 : 0; };
    auto u32 = [&](size_t o) { return u16(o) | u16(o + 2) << 16; };
    if (d && n > 20 && !SDL_memcmp(d, "\0PSF", 4))
    {
        size_t keys = u32(8), data = u32(12), count = u32(16);
        for (size_t i = 0; i < count && 20 + (i + 1) * 16 <= n; i++)
        {
            size_t e = 20 + i * 16, k = keys + u16(e), v = data + u32(e + 12), len = u32(e + 4);
            if (k >= n || v >= n || len > n - v || SDL_strncmp((const char*)d + k, key, n - k)) continue;
            out.assign((const char*)d + v, SDL_strnlen((const char*)d + v, len));
        }
    }
    SDL_free(d);
    return out;
}

// What is it, exactly? The port's own checks, before Install is pressed: which copy, encrypted, is its key there.
static void LookAtPick()
{
    pickNeeds.clear(); pickProblem.clear(); pickNote.clear();
    if (pick.empty() || !HasPort() || readOnly) return;
    if (Linux)
    {
        check.Start(root, "check-game", keyFile.empty() ? std::vector<std::string>{ pick } : std::vector<std::string>{ pick, keyFile });
        return;
    }
    std::vector<std::string> args = { "-Game", pick };
    if (!keyFile.empty()) { args.push_back("-Key"); args.push_back(keyFile); }
    check.Start(root, "check_game.ps1", args);
}

static void LookedAtPick()
{
    const std::string result = check.Value("result"), region = check.Value("region"), id = check.Value("title");
    if (result.empty()) return;   // (the script did not run here: what SetPick saw stays, and Install checks it)
    pickGood = result != "no";
    if (result == "needs") { pickNeeds = check.Value("needs"); pickNeeds = pickNeeds.substr(0, pickNeeds.find(' ')); }
    pickProblem = result == "ok" ? "" : check.Value("problem");
    pickNote = check.Value("note");
    if (result == "ok") pickWhat = "Ready: inFAMOUS 2" + (id.empty() ? "" : ", " + id) + (region.empty() ? "" : " (" + region + ")");
    else if (!pickProblem.empty()) pickWhat = pickProblem;
}

static void SetPick(std::string p)
{
#ifdef _WIN32
    std::replace(p.begin(), p.end(), '/', '\\');
#endif
    while (p.size() > 3 && (p.back() == '/' || p.back() == '\\')) p.pop_back();
    SDL_PathInfo info;
    pick = p; pickGood = false; keyFile.clear();
    if (!SDL_GetPathInfo(p.c_str(), &info)) pickWhat = "This can't be opened.";
    else if (info.type == SDL_PATHTYPE_DIRECTORY)
    {
        std::string sfo = p + "/PS3_GAME/PARAM.SFO";
        if (!IsFile(sfo)) sfo = p + "/PARAM.SFO";
        std::string title = IsFile(sfo) ? SfoText(sfo, "TITLE") : "", id = title.empty() ? "" : SfoText(sfo, "TITLE_ID");
        pickGood = SDL_strcasestr(title.c_str(), "infamous") && title.find('2') != std::string::npos;
        pickWhat = pickGood ? "inFAMOUS 2, " + id : title.empty() ? "No PS3 game here. Choose the folder that holds PS3_GAME." : "This is " + title + ", not inFAMOUS 2.";
    }
    else
    {
        const char* dot = SDL_strrchr(p.c_str(), '.');
        bool iso = dot && !SDL_strcasecmp(dot, ".iso"), pkg = dot && !SDL_strcasecmp(dot, ".pkg");
        pickGood = iso || pkg;
        pickWhat = iso ? "A disc image. It is checked when you press Install." : pkg ? "A PSN package. It is checked when you press Install." : "Choose the game's folder, its .iso or its .pkg file.";
    }
    if (page == Page::Install) caption = Intro;
    LookAtPick();
}

// The game to start with: the copy in this folder, or, when Setup was stopped before that was whole, the one chosen then
// (tools/setup_build.ps1 keeps it in work/setup-source.txt until it is done: the game, the disc key, the license).
static void FindGame()
{
    const std::string was = root + "/work/setup-source.txt", from = LineOf(was, 0);
    SDL_PathInfo i;
    if (HasGame()) SetPick(root + (IsDir(root + "/game/disc") ? "/game/disc" : "/game/psn"));
    else if (!from.empty() && SDL_GetPathInfo(from.c_str(), &i)) SetPick(from);
    if (from.empty() || pick.empty()) return;
    for (int n : { 1, 2 }) if (IsFile(LineOf(was, n))) keyFile = LineOf(was, n);
    if (!keyFile.empty()) LookAtPick();
    caption = "Setup was stopped before it was done. Press Install: it goes on from there.";
}

// the picture the game shows on a PS3's menu, from the copy in this folder
static void LoadArt()
{
    if (!art.empty()) return;
    for (const char* p : { "/game/disc/PS3_GAME/PIC1.PNG", "/game/psn/PIC1.PNG", "/game/psn/PS3_GAME/PIC1.PNG" })
    {
        SDL_Surface* s = IsFile(root + p) ? SDL_LoadPNG((root + p).c_str()) : nullptr;
        SDL_Surface* c = s ? SDL_ConvertSurface(s, SDL_PIXELFORMAT_RGBA32) : nullptr;
        if (c && c->w > 1 && c->h > 1)
        {
            artW = c->w; artH = c->h;
            art.resize((size_t)artW * (size_t)artH * 4);
            for (int y = 0; y < artH; y++) SDL_memcpy(&art[(size_t)y * (size_t)artW * 4], (const Uint8*)c->pixels + (size_t)y * (size_t)c->pitch, (size_t)artW * 4);
            if (backdrop) { SDL_DestroyTexture(backdrop); backdrop = nullptr; }
        }
        SDL_DestroySurface(c);
        SDL_DestroySurface(s);
        if (!art.empty()) return;
    }
}

static void GoHome(const char* say)
{
    page = Page::Home;
    caption = say;
    settings.Load(root);
    LoadArt();
}

// a file or folder of the port in the program the system opens it with
static void Open(const std::string& path)
{
    std::string url = Linux ? "file://" : "file:///";
    for (char ch : path)
    {
        unsigned char c = (unsigned char)ch;
        if (c == '\\') url += '/';
        else if (SDL_isalnum(c) || SDL_strchr("/:._-", c)) url += ch;
        else { char b[4]; SDL_snprintf(b, sizeof b, "%%%02X", c); url += b; }
    }
    SDL_OpenURL(url.c_str());
}

// SDL may call this on another thread: the path goes back to the window as an event
static void SDLCALL OnPicked(void*, const char* const* files, int)
{
    if (!files || !files[0]) return;
    SDL_Event e;
    SDL_zero(e);
    e.type = pickEvent;
    e.user.data1 = SDL_strdup(files[0]);
    SDL_PushEvent(&e);
}

// A question before something is stopped or put away. again: what asked it. On Windows it is a message box, and the answer
// is there at once. On Linux a message box is another program, which may not be there: the question is drawn in this window,
// Ask says no for now, and after a yes `again` is called, and its Ask then says yes.
struct Question { const char *what = nullptr, *yes = nullptr, *no = nullptr, *said = nullptr; bool quit = false; std::function<void()> again; };
static Question question;

static bool Ask(const char* what, const char* yes, const char* no, [[maybe_unused]] std::function<void()> again)
{
#ifndef _WIN32
    if (question.said == what) { question.said = nullptr; return true; }
    question.what = what; question.yes = yes; question.no = no; question.again = std::move(again);
    return false;
#else
    const std::string w = Boxed(what), y = Tr(yes), n = Tr(no);
    SDL_MessageBoxButtonData b[2] = { { SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT | SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 0, n.c_str() }, { 0, 1, y.c_str() } };
    SDL_MessageBoxData d = { SDL_MESSAGEBOX_INFORMATION, window, Title, w.c_str(), 2, b, nullptr };
    int id = 0;
    return SDL_ShowMessageBox(&d, &id) && id == 1;
#endif
}

// ---------------------------------------------------------------- the work

static void ChooseFile(bool key);

// Linux: looks again at what this PC lacks and where the player's AppImage is
static void Look() { if (Linux && HasPort() && !readOnly) look.Start(root, "look", {}); }

static void Looked()
{
    missing = look.Value("missing"); missingHow = look.Value("how"); canInstall = look.Value("button") == "yes";
    appImage = look.Value("appimage"); appVersion = look.Value("version"); appState = look.Value("state"); appNext = look.Value("next");
    appBefore = look.Value("before"); appBeforeSize = look.Value("size"); noFuse = !look.Value("fuse").empty();
}

// (asked by the same setting as the game's own question, once at the start)
static void LookOnline() { if (Linux && Built() && settings.On("PS3_UPDATE_CHECK", true)) online.Start(root, "online", {}); }

static bool NeedsPackages() { return Linux && !missing.empty() && !goOnWithout; }

static void StartInstall()
{
    if (NeedsPackages())
    {
        if (packages.running) return;
        if (!canInstall) { Look(); caption = "Looking again..."; return; }
        packages.letFinish = true;
        if (packages.Start(root, "packages", {})) caption = "Your system asks for your password now, and installs what is missing.";
        return;
    }
    if (!pickNeeds.empty() && keyFile.empty() && page != Page::Failed) { ChooseFile(true); return; }   // (known already: no need to begin and stop)
    if (!pickGood) { caption = pick.empty() ? "First choose your game, on the right." : "This one can't be used. Choose your inFAMOUS 2."; return; }
    settings.Reread();
    if (discord != settings.On("PS3_DISCORD", true)) settings.Set("PS3_DISCORD", discord ? "1" : "0");
    if (updates != settings.On("PS3_UPDATE_CHECK", true)) settings.Set("PS3_UPDATE_CHECK", updates ? "1" : "0");
    page = steps.Install(root, pick, keyFile, copyGame) ? Page::Working : Page::Failed;
}

// a web page, in the player's browser
static void OpenPage(const std::string& address)
{
#ifdef INF2_PICTURES
    std::ofstream(fs::u8path(root + "/work/opened.txt"), std::ios::app) << address << "\n";   // (a test opens nothing)
#else
    SDL_OpenURL(address.c_str());
#endif
}

// the HD texture pack the player downloaded; after the build when that is still going
static void AddHdTextures(const std::string& zip)
{
    if (hd.running) return;
    if (Linux) { caption = "HD textures: unpack that zip into the port's folder yourself, so that the folder hdtex is in it. Then turn them on under Quality."; return; }
    hdZip = zip;
    if (steps.running) return;
    if (!hd.Start(root, "add_hdtex.ps1", { "-Zip", hdZip })) { hdZip.clear(); caption = "The HD textures could not be added: tools\\add_hdtex.ps1 did not start."; }
}

static bool HasHdTextures()
{
    std::error_code e;
    for (fs::directory_iterator i(fs::u8path(root + "/hdtex"), e), end; !e && i != end; i.increment(e)) if (i->path().extension() == ".hd3") return true;
    return false;
}

static void StartUpdate() { newest.clear(); page = steps.Update(root, appToo && !appImage.empty()) ? Page::Working : Page::Failed; }

static void StartPack() { page = steps.Pack(root) ? Page::Working : Page::Failed; }

static bool StopWork();
static void StopAgain() { if (StopWork() && question.quit) running = false; }

static bool StopWork()
{
    if (!steps.running) return true;
    if (steps.packing)
    {
        if (!Ask("Your AppImage is still being made. Stop it?\n\nYour game stays as it is. You can make the AppImage later.", "Stop it", "Keep going", StopAgain)) return false;
        steps.Stop();
        GoHome("Stopped. Your game is ready. Press Play!");
        Look();
        return true;
    }
    const bool last = steps.shaders >= 0;   // (the install is complete, only the shaders are being made)
    if (!Ask(last ? "Your game is ready. Only its shaders are still being prepared. Stop that?\n\nThe game makes the rest at its first title screen."
                  : "It is still working. Stop it?\n\nWhat is done so far is kept; start it again to go on.", "Stop it", "Keep going", StopAgain)) return false;
    steps.Stop();
    if (last && Built()) { GoHome("Your game is ready. Press Play!"); return true; }
    page = steps.update ? Page::Update : Page::Install;
    caption = steps.update ? "Stopped. Press Update to go on." : "Stopped. Press Install to go on.";
    return true;
}

static void StartPlay()
{
    if (play.running) return;
    if (play.GameIsUp()) { caption = "The game is already open."; return; }
    std::string why;
    if (play.Start(root, &why)) { caption = "Here we go! Starting the game..."; playSince = SDL_GetTicks(); }
    else caption = why;
}

// the small scripts; true when something on the screen changed
static bool FollowTasks()
{
    bool changed = false;
    if (look.running && look.Poll()) { changed = true; if (!look.running) Looked(); }
    if (online.running && online.Poll())
    {
        changed = true;
        if (!online.running) newest = online.Value("state") == "available" ? online.Value("latest") : "";
    }
    if (packages.running && packages.Poll() && !packages.running)
    {
        changed = true;
        const std::string why = packages.Value("== FAILED");
        caption = packages.code == 0 ? "Your PC has everything now. Press Install!" : !why.empty() ? why : "Nothing was installed: the password window was closed, or this account may not install programs.";
        if (packages.code == 0) { missing.clear(); if (page == Page::Tools || page == Page::Home) caption = "Your PC has everything now."; }
        Look();
    }
    if (small.running && small.Poll() && !small.running) { changed = true; Look(); }
    if (check.running && check.Poll()) { changed = true; LookedAtPick(); }
    if (hd.running && hd.Poll())
    {
        changed = true;
        if (!hd.running)
        {
            hdZip.clear();
            if (hd.code == 0) { hdAsked = false; settings.Load(root); caption = hd.Said(); if (caption.empty()) caption = "The HD textures are in and turned on."; }
            else { const std::string why = hd.Value("== FAILED"); caption = why.empty() ? "The HD textures could not be added. Drop the zip on this window again." : why; }
        }
    }
    if (!hdZip.empty() && !hd.running && !steps.running) { AddHdTextures(hdZip); changed = true; }
    if (report.running && report.Poll())
    {
        changed = true;
        const std::string link = report.Value("link");
        if (!report.running)
        {
            if (link.empty()) reportSays = Linux ? "The report could not be made. Please add the file work/setup.log yourself." : "The report could not be made. Please add the file work\\setup.log yourself.";
            else if (Linux) { OpenPage(link); Open(root + "/play"); reportSays = "Your browser opens the port's page, and a folder opens with the newest bug-report zip. Look through it, add it to the page, then press Submit there."; }
            else { OpenPage(link); reportSays = "Your browser opens with the report. Read it, press Ctrl+V to add the details, then press Submit there."; }
        }
    }
    return changed;
}

// true when something on the screen changed
static bool FollowWork()
{
    if (play.running)
    {
        int code = 0;
        if (play.GameIsUp() || SDL_GetTicks() - playSince > 120000) { running = false; return false; }   // the game's window is there: done here
        if (play.Ended(&code))
        {
            if (code == 0) running = false;
            caption = Linux ? "The game did not start. Press Play to try again. Its log is work/play-window.log." : "The game did not start. Press Play to try again. Its log is in work\\logs.";
            return true;
        }
    }
    if (!steps.running) return false;
    bool changed = steps.Poll();
    if (steps.running) return changed;
    Look();
    if (steps.ok && steps.update && Built() && exeTime != fs::file_time_type())
    {
        // the update brought a new version of this program: that one goes on
        std::error_code e;
        const fs::file_time_type now = fs::last_write_time(fs::u8path(OwnFile()), e);
        if (!e && now != exeTime && hdZip.empty() && StartLauncher(root)) { running = false; return false; }
    }
    if (steps.ok && Built()) GoHome(steps.packing && !steps.update ? "Your AppImage is ready. Tools shows where it is." : steps.update ? "Up to date. Press Play!" : "Done! Your game is ready. Press Play!");
    else
    {
        page = Page::Failed;
        if (steps.ok && Linux) steps.why = "The game was built, but its files are gone from work/port/build again. Is the drive full, or failing? Press Try again.";
        else if (steps.ok) steps.why = "The game was built, but its files are gone from work\\port\\build again. Most likely your antivirus removed them: "
                                  "a program built on your own PC is new to it. Look in its history for what it took and why. If you decide to allow it, press Try again.";
    }
    return true;
}

// ---------------------------------------------------------------- the controls

struct Control { int id; Rect r; bool burst, row; };
static std::vector<Control> controls;   // this frame's, in Tab order
static int focus, hot, held, clicked;   // ids, 0: none
static int clickDir = 1;                // a setting: -1 goes back (right click, left arrow)
static bool showFocus;                  // the ring: only after a key or a pad button
static ImVec2 pointer(-1, -1);          // the mouse in the window as it is seen, in design pixels

enum { IdBurst = 1, IdFolder, IdFile, IdDiscord, IdUpdates, IdCancel, IdLog, IdKey, IdOther, IdUpdate, IdAgain, IdReset, IdHd, IdLang, IdReport, IdNewest, IdLang2, IdLang3, IdLang4, IdTools, IdPlay, IdPack, IdPackages, IdWithout, IdCopy, IdAppToo, IdOpenGame, IdOpenSaves, IdOpenApp, IdAppIs, IdAppIn, IdTrash, IdMore, IdYes, IdNo, IdTab = 100, IdRow = 200 };

// registers a control; true when it was pressed since the last frame
static bool Add(int id, Rect r, bool burst = false, bool row = false)
{
    controls.push_back({ id, r, burst, row });
    if (clicked != id) return false;
    clicked = 0;
    return true;
}

static int HitTest()
{
    const ImVec2 mouse(Rtl() && pointer.x >= 0 ? windowW - pointer.x : pointer.x, pointer.y);
    for (size_t i = controls.size(); i-- > 0;)
        if (controls[i].burst ? BurstHit(controls[i].r, mouse) : controls[i].r.Has(mouse)) return controls[i].id;
    return 0;
}

static const Control* Find(int id)
{
    for (const Control& c : controls) if (c.id == id) return &c;
    return nullptr;
}

static void Press(int id, int dir) { clicked = id; clickDir = dir; }

static void MoveFocus(int dx, int dy, bool byTab)
{
    if (controls.empty()) return;
    const Control* from = Find(focus);
    if (Rtl() && !byTab) dx = -dx;   // left on the screen is on, to the next one, there
    if (from && from->row && dx && !byTab && showFocus) { Press(focus, dx); return; }   // a setting: the next or the previous value
    showFocus = true;
    if (!from) { focus = controls[0].id; return; }
    if (byTab)
    {
        int n = (int)controls.size(), i = (int)(from - controls.data());
        focus = controls[(size_t)((i + dx + n) % n)].id;
        return;
    }
    // the nearest one that way; what is off to the side counts double, but not what is straight above or below: a setting's
    // row is as wide as the page, and its middle far from a button's
    float best = 1e9f, x = from->r.x + from->r.w / 2, y = from->r.y + from->r.h / 2;
    for (const Control& c : controls)
    {
        float cx = c.r.x + c.r.w / 2 - x, cy = c.r.y + c.r.h / 2 - y;
        float ahead = cx * (float)dx + cy * (float)dy, aside = std::fabs(dx ? cy : cx);
        if (&c == from || ahead < 4) continue;
        float far = ahead + aside * (dy && aside < (from->r.w + c.r.w) / 2 ? 0.1f : 2.0f);
        if (far < best) { best = far; focus = c.id; }
    }
}

static bool Focused(int id) { return focus == id && showFocus; }

static bool Button(int id, Rect r, const char* text)
{
    bool press = Add(id, r), down = held == id && hot == id;
    if (Focused(id)) FocusRing(r);
    float o = down ? 2.0f : 0.0f;
    if (!down) Fill({ r.x + 3, r.y + 3, r.w, r.h }, IM_COL32(17, 17, 17, 110));
    Fill({ r.x + o, r.y + o, r.w, r.h }, Ink);
    TextMiddle(FontHead, 16, { r.x + o, r.y + o, r.w, r.h }, hot == id ? Yellow : Paper, text);
    return press;
}

static void CheckBox(int id, float x, float y, const char* text, bool* on)
{
    if (Add(id, { x, y, 34 + TextSize(FontBody, 15, text).x, 22 })) *on = !*on;
    Rect box = { x, y + 1, 20, 20 };
    if (Focused(id)) FocusRing(box);
    Fill(box, Ink);
    Fill({ box.x + 3, box.y + 3, 14, 14 }, *on ? Yellow : hot == id ? IM_COL32(250, 240, 200, 255) : White);
    if (*on) Tick(box.x + 4, box.y + 4, 12, Ink, 3);
    Text(FontBody, 15, x + 32, y + 2, Ink, text);
}

static bool Link(int id, float x, float y, const char* text, ImU32 color = BlueInk)
{
    ImVec2 z = TextSize(FontBody, 13.5f, text);
    bool press = Add(id, { x - 2, y - 3, z.x + 4, z.y + 6 });
    ImU32 c = hot == id ? (color == White ? Yellow : RedInk) : color;
    Text(FontBody, 13.5f, x, y, c, text);
    if (hot == id) Fill({ x, y + z.y - 1, z.x, 1 }, c);
    if (Focused(id)) FocusRing({ x, y, z.x, z.y });
    return press;
}

// a small link that ends at x; returns where it begins
static bool LinkBefore(int id, float* x, float y, const char* text)
{
    *x -= TextSize(FontBody, 13.5f, text).x;
    return Link(id, *x, y, text, White);
}

// ---------------------------------------------------------------- the language

// (never into a folder that is not the port's: started from another place, only this window changes)
static void SetLanguage(const char* value)
{
    settings.saved = false;
    if (HasPort() && !readOnly) settings.Set("PS3_MENU_LANG", value);
    sessionLang = settings.saved ? "" : value;
    settings.saved = true;
}

// (on Linux the window is in English until the player picks another language in it, whatever the system's is)
static std::string Language()
{
    const std::string l = sessionLang.empty() ? settings.Get("PS3_MENU_LANG") : sessionLang;
    return Linux && (l.empty() || l == "auto") ? "en" : l;
}

// the other languages, each by its own name in its own letters. (Chinese: once Windows's font for it is read; without one there is none.)
static void LanguageLink(float* x)
{
    VkOvNames own(true);
    const int now = vk_ov_lang();
    const float right = *x;
    float below = *x;                                           // the other one stands under the first: the line above has the page's own links
    if (now != VK_OV_AR && LinkBefore(IdLang, x, 22, vk_ov_arabic_name())) SetLanguage("ar");
    if (now == VK_OV_AR && LinkBefore(IdLang, x, 22, "English")) SetLanguage("en");
    const char* zh = vk_ov_chinese_name(false);
    if (now == VK_OV_ZH) { if (LinkBefore(IdLang2, &below, 45, "English")) SetLanguage("en"); }
    else if (zh[0] != 'C' && LinkBefore(IdLang2, &below, 45, zh)) SetLanguage("zh");
    float last = right;                                         // Portuguese under the Chinese one, or in its place where there is none
    const float under = now == VK_OV_ZH || zh[0] != 'C' ? 68.0f : 45.0f;
    if (LinkBefore(IdLang3, &last, under, now == VK_OV_PT ? "English" : vk_ov_portuguese_name())) SetLanguage(now == VK_OV_PT ? "en" : "pt");
    last = right;                                               // and Spanish under that
    if (LinkBefore(IdLang4, &last, under + 23, now == VK_OV_ES ? "English" : vk_ov_spanish_name())) SetLanguage(now == VK_OV_ES ? "en" : "es");
}

// ---------------------------------------------------------------- the left side

// a button on the night sky: with a yellow edge, black on black is not seen
static bool DarkButton(int id, Rect r, const char* s)
{
    Fill({ r.x - 2, r.y - 2, r.w + 4, r.h + 4 }, Yellow);
    return Button(id, r, s);
}

static void LeftSide()
{
    TextOutlined(FontHead, 64, 33, 16, IM_COL32(245, 245, 245, 255), Ink, 3, "inFAMOUS 2");
    std::string tag = Tr("PC PORT");
    if (std::string v = Version(); !v.empty()) tag += " " + Upper(v);
    TiltedTag(40, 112, tag.c_str(), -2);
    float linkEnd = SideW - 29;
    LanguageLink(&linkEnd);

    const float w = 334, bottom = BaseH - 16;
    if (page == Page::Working)
    {
        std::string s = steps.name.empty() ? "Getting ready" : steps.step ? "Step " + std::to_string(steps.step) + " of " + std::to_string(steps.count) : steps.name;
        if (steps.packing) s = Tr("Making your AppImage") + "  (" + std::to_string((int)(steps.part * 100)) + "%)";
        else if (steps.shaders >= 0) s = "Preparing the game's shaders";
        else s += "  (" + std::to_string((int)(steps.part * 100)) + "%)";
        s = Tr(s);
        if (steps.packing) {}
        else if (steps.shaders >= 0) s += steps.shaderWhat.empty() ? "" : Colon() + Tr(steps.shaderWhat);
        else if (!steps.what.empty()) s += Colon() + Shorten(steps.what, FontBody, 15, 420, false);
        float h = CaptionHeight(s, w, true);
        Caption({ 30, bottom - h, w, h }, 0, White, Ink, s, steps.part, phase);
        std::string t = steps.packing ? "Your game is ready. Its AppImage is made now: one file with the whole game in it. It is for your own PCs only." : steps.shaders >= 0 ? "Your game is ready. Its shaders are made now, so you don't wait for them in the game. Skip this, and the game makes them at its first title screen." :
                        steps.update ? "Your saves, settings and mods stay." : steps.time.empty() ? "You can use your PC meanwhile. Your own copy of the game is not changed." :
                        "It takes " + steps.time + ". You can use your PC meanwhile. If you close this, it goes on from there the next time.";
        float th = CaptionHeight(t, w, false);
        Caption({ 30, bottom - h - th - 14, w, th }, -1.5f, Yellow, Ink, t, -1, 0);
        return;
    }
    bool bad = page == Page::Failed || page == Page::Broken;
    std::string s = page == Page::Broken ? readOnly ? "The port can't write in this folder." : "This program needs the rest of the zip." : bad ? "It stopped. The reason is on the right. What is done so far is kept." : caption;
    if (NeedsPackages() && page == Page::Install && !packages.running && caption == Intro)
        s = Tr("Your PC still needs:") + Gap() + missing + ". " + (canInstall ? Tr("Press the button: your own system installs it and asks for your password.") : missingHow);
    const bool fresh = Linux && page == Page::Home && !newest.empty();
    if (fresh && caption == Welcome) s = Tr("A new version is out:") + Gap() + newest + ". " + Tr(appImage.empty() || !appToo ? "Your saves and settings stay." : "Your saves and settings stay, and your AppImage is updated too.");
    if (page == Page::Home || page == Page::Tools)
    {
        const std::string& t = page == Page::Tools ? Tr("Everything of the port is in its own folder, your saves too. To remove it all later, delete that folder.") : help.empty() ? "Point at a setting to see what it does." : help;
        float th = CaptionHeight(t, w, false);
        Caption({ 30, bottom - th, w, th }, 0, White, Ink, t, -1, 0);
        float h = CaptionHeight(s, w, false);
        Caption({ 30, bottom - th - h - 14, w, h }, -1.5f, Yellow, Ink, s, -1, 0);
        const float again = linkEnd - 27 - TextSize(FontBody, 13.5f, "Install again").x, up = again - 27 - TextSize(FontBody, 13.5f, "Update").x;
        if (Link(IdUpdate, up, 22, "Update", White)) { page = Page::Update; caption = "Your saves, settings, controls and mods stay. A copy of your saves is made first."; }
        if (Link(IdAgain, again, 22, "Install again", White))
        {
            page = Page::Install;
            FindGame();
            caption = "Builds the game again from the copy in this folder. Your saves and settings stay.";
        }
        if (Linux)
        {
            if (DarkButton(IdTools, { 33, 152, 190, 38 }, page == Page::Tools ? "BACK" : "TOOLS")) { if (page == Page::Tools) GoHome(Welcome); else { page = Page::Tools; caption = "Your AppImage, your folders, and what this PC needs."; Look(); } }
        }
    }
    else
    {
        float h = CaptionHeight(s, w, false);
        Caption({ 30, bottom - h - 4, w, h }, -1.5f, bad ? RedInk : Yellow, bad ? White : Ink, s, -1, 0);
    }

    Rect r = { 374, 428, 204, 182 };
    bool press = Add(IdBurst, r, true);
    // a new version: the burst gets it, and the game can be played as it is
    if (fresh && DarkButton(IdPlay, { r.x + 20, r.y - 46, r.w - 40, 38 }, "JUST PLAY")) StartPlay();
    const bool prepare = page == Page::Install && NeedsPackages();
    const char* word = prepare ? canInstall ? "PREPARE\nMY PC!" : "LOOK\nAGAIN!" : fresh ? "UPDATE!" : page == Page::Home || page == Page::Tools ? "PLAY!" : page == Page::Update ? "UPDATE!" : page == Page::Broken ? "CLOSE" : bad ? "TRY\nAGAIN!" : "INSTALL!";
    Burst(r, word, hot == IdBurst, (held == IdBurst && hot == IdBurst) || play.running, Focused(IdBurst));
    if (!press) return;
    if (fresh) StartUpdate();
    else if (page == Page::Home || page == Page::Tools) StartPlay();
    else if (page == Page::Broken) running = false;
    else if (page == Page::Update || (bad && steps.update)) StartUpdate();
    else if (bad && steps.packing) StartPack();
    else StartInstall();
}

// ---------------------------------------------------------------- the right side

static void ChooseFile(bool key)
{
    static std::string kind, all;   // (SDL reads them while the file window is open)
    static SDL_DialogFileFilter filters[2];
    kind = Tr(key ? "Disc key or license" : "Disc image or PSN package");
    all = Tr("All files");
    filters[0] = { kind.c_str(), key ? "dkey;ird;rap" : "iso;pkg" };
    filters[1] = { all.c_str(), "*" };
    pickingKey = key; pickingAppImage = pickingAppFolder = false;
    SDL_ShowOpenFileDialog(OnPicked, nullptr, window, filters, 2, nullptr, false);
}

// returns where it ends
static float GamePanel(float y, bool buttons)
{
    const bool wrong = !pick.empty() && (!pickGood || !pickNeeds.empty()) && !check.running;
    const std::string what = check.running ? "Looking at your game..." : pickWhat;
    const float wide = PageW - 36, tall = pick.empty() ? 0 : std::min(AnyHeight(FontBold, 15, what, wide), 130.0f);
    const float path = std::max(60.0f, 40 + tall), note = !wrong && !check.running && !pickNote.empty() ? AnyHeight(FontBody, 13.5f, pickNote, wide) + 4 : 0;
    const float keys = buttons ? std::max(104.0f, path + 28 + note) : 0, h = buttons ? keys + 42 : 84;
    Frame({ PageX, y + 13, PageW, h });
    Tag(PageX + 4, y, "YOUR GAME");
    if (pick.empty())
        Text(FontBody, 15, PageX + 18, y + 38, Ink, "Drop its folder, its .iso or its .pkg file on this window, or choose it:", wide);
    else
    {
        TextAny(FontBold, 15, PageX + 18, y + 36, check.running ? Muted : wrong ? RedInk : GreenInk, what, wide, true);
        TextPath(FontBody, 15, PageX + 18, y + path, Muted, keyFile.empty() || !buttons ? pick : keyFile, wide);
        if (buttons && note > 0) TextAny(FontBody, 13.5f, PageX + 18, y + path + 24, Muted, pickNote, wide, true);
    }
    if (!buttons) return y + 13 + h;
    const bool key = !pickNeeds.empty() && keyFile.empty();
    if (key && Button(IdKey, { PageX + 18, y + keys, 176, 38 }, "CHOOSE THE FILE")) ChooseFile(true);
    if (!key && Button(IdFolder, { PageX + 18, y + keys, 176, 38 }, "CHOOSE A FOLDER")) { pickingKey = pickingAppImage = pickingAppFolder = false; SDL_ShowOpenFolderDialog(OnPicked, nullptr, window, nullptr, false); }
    if (Button(IdFile, { PageX + 206, y + keys, 210, 38 }, "CHOOSE AN .ISO OR .PKG")) ChooseFile(false);
    return y + 13 + h;
}

static void Heading(const char* text) { Text(FontHead, 30, PageX, 34, Ink, text); }

// The pack is a separate download that goes into the folder hdtex; this program downloads nothing itself (GitHub #207): it
// opens the page, and takes the zip when it is dropped on the window.
static void HdRow(float x, float y)
{
    static Uint64 looked;
    static bool have;
    if (!looked || SDL_GetTicks() - looked > 3000 || !hd.running) { have = HasHdTextures(); looked = SDL_GetTicks(); }
    bool on = have && !hd.running && settings.On("PS3_HDTEX", false);
    const std::string pct = hd.Value("progress");
    const std::string text = hd.running ? "HD textures: unpacking" + (pct.empty() ? std::string("...") : " (" + pct.substr(0, pct.find('%')) + "%)") :
                             !hdZip.empty() ? "HD textures: they go in when the game is built" : have ? "HD textures" :
                             hdAsked ? "HD textures: drop the downloaded zip on this window" : "HD textures (opens their download page, about 900 MB)";
    const bool was = on;
    CheckBox(IdHd, x, y, text.c_str(), &on);
    if (on == was || hd.running || !hdZip.empty()) return;
    if (have) settings.Set("PS3_HDTEX", on ? "1" : "0");
    else { hdAsked = true; OpenPage("https://github.com/SamiEnazi/infamous2-port#hd-texture-pack-support"); }
}

static void InstallPage()
{
    Heading("Built from your own game");
    const float under = GamePanel(88, true);
    const bool wrong = (!pick.empty() && !pickGood && !check.running) || under > 300;   // (then nothing of it will happen; or there is no room)
    // what will happen, before it does (looked up again now and then: space is freed, a file is added)
    static Plan plan;
    static Uint64 planned;
    if (!planned || SDL_GetTicks() - planned > 3000) { plan = MakePlan(root, HasGame(), Linux && pick != root + "/game/disc" && (copyGame || IsFile(pick))); planned = SDL_GetTicks(); }
    float y = under + 39;
    const float left = PageX + 104, wide = PageW - 122;
    const struct { const char* name; const std::string& text; ImU32 c; } rows[] = { { "Time", plan.time, Ink }, { "Space", plan.space, plan.full ? RedInk : Ink }, { "Downloads", plan.downloads, Ink } };
    float tall = 24;
    if (!wrong)
    {
    for (auto& r : rows) tall += TextSize(FontBody, 13.5f, r.text, wide).y + 7;
    Frame({ PageX, y, PageW, tall });
    Tag(PageX + 4, y - 13, "WHAT WILL HAPPEN");
    y += 20;
    for (auto& r : rows)
    {
        Text(FontBold, 13.5f, PageX + 18, y, r.c, r.name);
        y += Text(FontBody, 13.5f, left, y, r.c, r.text, wide) + 7;
    }
    y += 30;
    }
    Frame({ PageX, y, PageW, 106 });
    Tag(PageX + 4, y - 13, "OPTIONS");
    CheckBox(IdDiscord, PageX + 18, y + 18, "Show what I'm playing on Discord", &discord);
    CheckBox(IdUpdates, PageX + 18, y + 46, "Check GitHub for updates when I play", &updates);
    if (Linux) CheckBox(IdCopy, PageX + 18, y + 74, "Copy the game into this folder (15 GB more)", &copyGame);
    else HdRow(PageX + 18, y + 74);
    y += 118;
    if (!NeedsPackages()) y += 8 + Text(FontBody, 13.5f, PageX, y, Muted, "To remove it all later: delete this folder and the desktop shortcut.", PageW);
    if (Built() && Link(IdOther, PageX, BaseH - 34, "Back")) GoHome(Welcome);
    if (NeedsPackages() && Link(IdWithout, Built() ? PageX + 90 : PageX, BaseH - 34, "Install without what is missing")) goOnWithout = true;
}

static void WorkingPage()
{
    const bool pack = steps.packing && !steps.update;
    Heading(pack ? "Making your AppImage" : steps.update ? "Updating" : "Building your game");
    float y = 92;
    if (!steps.update && !pack) { GamePanel(y, false); y += 118; }
    const int extra = steps.update ? 1 : 0, n = (int)SDL_arraysize(Phases) + extra;
    const int alone = Linux ? 0 : 1 - extra, packs = Linux && extra && appToo && !appImage.empty() ? 1 : 0;   // (Linux copies the game inside step 3)
    float tall = pack ? 0 : 25.0f * (float)(n + 1 + alone + packs) + 32;
    if (!pack)
    {
    Frame({ PageX, y + 13, PageW, tall });
    Tag(PageX + 4, y, "THE STEPS");
    auto row = [&](int line, bool done, bool now, const std::string& text)
    {
        float ry = y + 36 + 25.0f * (float)line;
        Fill({ PageX + 18, ry, 18, 18 }, Ink);
        Fill({ PageX + 20.5f, ry + 2.5f, 13, 13 }, done ? Yellow : now ? BlueLight : White);
        if (done) Tick(PageX + 21.5f, ry + 2.5f, 11, Ink, 2.8f);
        Text(now ? FontBold : FontBody, 15, PageX + 48, ry, done || now ? Ink : Muted, text);
    };
    // the game's 9 GB: beside the steps, so it is a line of its own (an update has them already)
    if (alone) row(n, steps.copy >= 100, steps.copy >= 0 && steps.copy < 100, steps.copy >= 0 && steps.copy < 100 ?
                    "At the same time: copy your game in (" + std::to_string(steps.copy) + "%)" : "At the same time: copy your game in");
    for (int i = 0; i < n; i++)
    {
        const char* text = i < extra ? "Get the new version, keep a copy of your saves" : Phases[i - extra].text;
        int first = i < extra ? 0 : i == extra ? 1 : Phases[i - extra - 1].last + 1, last = i < extra ? 0 : Phases[i - extra].last;
        if (!extra && i == 0) first = 0;
        bool done = steps.step > last || steps.shaders >= 0 || steps.packing, now = !done && steps.step >= first;
        row(i, done, now, text);
    }
    row(n + alone, steps.packing, steps.shaders >= 0, steps.shaders < 0 ? "Prepare the shaders for your graphics card" :
        "Prepare the shaders for your graphics card (" + std::to_string(steps.shaders) + "%)");
    if (packs) row(n + 1, false, steps.packing, "Update your AppImage");
    y += tall + 30;
    }
    const float em = 12, line = 15, top = y + 34;
    int fit = (int)((BaseH - 46 - top) / line);
    Frame({ PageX, y + 13, PageW, (float)fit * line + 30 });
    Tag(PageX + 4, y, "WHAT THE SCRIPT SAYS");
    size_t have = steps.tail.size(), from = have > (size_t)fit ? have - (size_t)fit : 0;
    for (size_t i = from; i < have; i++)
        TextAny(FontBody, em, PageX + 16, top + line * (float)(i - from), Muted, Shorten(steps.tail[i], FontBody, em, PageW - 34, false), PageW - 34, false);
    if (steps.shaders >= 0) { if (Link(IdCancel, PageX, BaseH - 25, "Skip this step")) steps.SkipShaders(); }
    else if (Link(IdCancel, PageX, BaseH - 25, "Stop")) StopWork();
}

static void FailedPage()
{
    Heading(steps.packing ? "The AppImage was not made" : steps.update ? "The update stopped" : "The install stopped");
    std::string why = steps.why;
    bool key = steps.needs == "disc-key", rap = steps.needs == "rap";
    if (key) why = "This disc image is encrypted, and its key was not found inside it or next to it. Choose the key file: .dkey or .ird. It was made when the disc was copied.";
    else if (rap) why = "The digital (PSN) version is unlocked with your own license for it. Choose your " + (steps.needId.empty() ? std::string(".rap") : steps.needId + ".rap") + " file, the one your PS3 or RPCS3 uses for this game.";
    else if (why.rfind("antivirus: ", 0) == 0) why = why.substr(11);
    if (!why.empty() && why[0] >= 'a' && why[0] <= 'z') why[0] = (char)(why[0] - 32);
    if (!why.empty() && SDL_isalnum((unsigned char)why.back())) why += '.';
    float h = std::min(AnyHeight(FontBody, 15, why, PageW - 36), 330.0f);
    Frame({ PageX, 119, PageW, h + 46 });
    Tag(PageX + 4, 106, "WHAT HAPPENED");
    TextAny(FontBody, 15, PageX + 18, 144, Ink, why, PageW - 36, true);
    float y = 119 + h + 46 + 26;
    // (which step it was: the script's own words say it only for what it did not expect)
    if (!key && !rap && steps.step) y += 12 + Text(FontBody, 13.5f, PageX, y - 12, Muted, Tr("It was at step " + std::to_string(steps.step) + " of " + std::to_string(steps.count) + ":") + Gap() +
                                                   Shorten(steps.name, FontBody, 13.5f, PageW - 130, false) + (Gap().empty() ? "\xE3\x80\x82" : "."), PageW);
    if ((key || rap) && Button(IdKey, { PageX, y, 190, 38 }, "CHOOSE THE FILE")) ChooseFile(true);
    float bx = PageX + (key || rap ? 204.0f : 0.0f);
    if (!key && !rap)
    {
        if (Button(IdReport, { bx, y, 210, 38 }, report.running ? "ONE MOMENT..." : "REPORT THE PROBLEM") && !report.running)
            reportSays = report.Start(root, Linux ? "report" : "report.ps1", {}) ? "" : Linux ? "The report could not be made. Please add the file work/setup.log yourself." : "The report could not be made. Please add the file work\\setup.log yourself.";
        bx += 224;
    }
    if (Button(IdLog, { bx, y, 150, 38 }, "OPEN THE LOG")) Open(root + "/work/setup.log");
    if (steps.packing && !steps.update) { if (Link(IdOther, PageX, y + 62, "Back. Your game still works.")) GoHome(Welcome); }
    else if (!steps.update && Link(IdOther, PageX, y + 62, "Choose another game")) { page = Page::Install; caption = Intro; }
    if (steps.update && Built() && Link(IdOther, PageX, y + 62, "Back. The game you had still works.")) GoHome(Welcome);
    if (!Linux && !steps.update && !key && !rap && Link(IdNewest, PageX, y + 86, "Get the newest version of this installer, then try again")) StartUpdate();
    if (!key && !rap && !reportSays.empty()) Text(FontBody, 13.5f, PageX, y + 116, GreenInk, reportSays, PageW);
    else if (!key && !rap) Text(FontBody, 13.5f, PageX, y + 116, Muted, Linux ? "It makes a zip of the logs without your name and home folder, and opens the port's GitHub page. Nothing is sent before you press Submit there." : "The report opens on the port's GitHub page, filled in, without your name and folders. Nothing is sent before you press Submit there.", PageW);
    else Text(FontBody, 13.5f, PageX, y + 92, Muted, Linux ? "Stuck? Ask on the port's GitHub page and add the file work/setup.log." : "Stuck? Ask on the port's GitHub page and add the file work\\setup.log.", PageW);
}

static void UpdatePage()
{
    Heading("Update");
    Frame({ PageX, 119, PageW, 124 });
    Tag(PageX + 4, 106, "WHAT IT DOES");
    Text(FontBody, 15, PageX + 18, 146, Ink, "Gets the newest version of the port from its GitHub page (about 150 MB), checks it, and builds the game again from the copy in this "
         "folder. This takes a few minutes. If it doesn't work out, the game you have now stays.", PageW - 36);
    if (Linux && !appImage.empty()) CheckBox(IdAppToo, PageX, 262, "Update my AppImage too", &appToo);
    if (Link(IdOther, PageX, Linux ? 300.0f : 270.0f, "Back")) GoHome(Welcome);
}

static void Choose(bool folder)
{
    static std::string kind;
    static SDL_DialogFileFilter filter;
    pickingKey = false; pickingAppImage = !folder; pickingAppFolder = folder;
    kind = "AppImage"; filter = { kind.c_str(), "AppImage" };
    if (folder) SDL_ShowOpenFolderDialog(OnPicked, nullptr, window, appNext.empty() ? nullptr : appNext.c_str(), false);
    else SDL_ShowOpenFileDialog(OnPicked, nullptr, window, &filter, 1, nullptr, false);
}

// (Linux) what belongs to the port on this PC, with its places
static void ToolsPage()
{
    Heading("Tools");
    const float x = PageX + 18, wide = PageW - 36;
    float y = 84;
    Frame({ PageX, y + 13, PageW, 104 });
    Tag(PageX + 4, y, "THE GAME");
    TextPath(FontBody, 15, x, y + 36, Ink, root, wide);
    TextPath(FontBody, 13.5f, x, y + 59, Muted, root + "/game/gamedata", wide);
    if (Link(IdOpenGame, x, y + 86, "Open the folder")) Open(root);
    if (Link(IdOpenSaves, x + 150, y + 86, "Open my saves"))
    {
        const std::string saves = root + "/game/gamedata/dev_hdd0/home/00000001/savedata";
        Open(IsDir(saves) ? saves : root + "/game");
    }

    y = 222;
    const bool have = !appImage.empty(), newer = appState == "newer";
    const std::string line = !have ? Tr("None yet. It is one file with your finished game in it: it starts with a double-click, also on your other PCs.") :
                             Tr(appState == "same" ? "It is of this version." : newer ? "It is newer than the game in this folder. Press Update first." : "It is of an older version than the game here.") + (appVersion.empty() ? "" : "  (" + appVersion + ")");
    const float lh = AnyHeight(FontBody, 15, line, wide), old = appBefore.empty() ? 0.0f : 24.0f, fuse = noFuse ? 24.0f : 0.0f;
    Frame({ PageX, y + 13, PageW, 152 + lh + old + fuse });
    Tag(PageX + 4, y, "YOUR APPIMAGE");
    float at = y + 36;
    Text(FontBody, 15, x, at, Ink, line, wide); at += lh + 5;
    TextPath(FontBody, 13.5f, x, at, Muted, have ? appImage : appNext, wide); at += 27;
    if (Button(IdPack, { x, at, 232, 38 }, !have ? "MAKE AN APPIMAGE" : appState == "older" ? "UPDATE MY APPIMAGE" : "MAKE IT AGAIN") && !steps.running)
    {
        if (!newer) { StartPack(); return; }
        page = Page::Update; caption = "Your saves, settings, controls and mods stay. A copy of your saves is made first."; return;
    }
    if (Link(IdOpenApp, x + 250, at + 11, "Open its folder")) { const std::string f = have ? appImage.substr(0, appImage.rfind('/')) : appNext; if (!f.empty()) Open(f); }
    at += 50;
    if (Link(IdAppIs, x, at, "It is another file")) Choose(false);
    if (Link(IdAppIn, x + 150, at, "Put the next one in another folder")) Choose(true);
    at += 24;
    if (old > 0)
    {
        const std::string t = Tr("Move the one before it to the trash") + " (" + appBeforeSize + ")";
        if (Link(IdTrash, x, at, t.c_str()) && Ask("Did you try the new AppImage, and does it start?\n\nThe one before it goes to your desktop's trash.", "Move it to the trash", "Keep it", [] { question.said = nullptr; small.Start(root, "trash-old", {}); })) small.Start(root, "trash-old", {});
        at += 24;
    }
    if (noFuse) Text(FontBody, 13.5f, x, at, RedInk, "AppImages need FUSE to start: install your system's package fuse3.", wide);

    y += 152 + lh + old + fuse + 32;
    const std::string pc = packages.running ? Tr("Installing what is missing...") : look.running && missing.empty() ? Tr("Looking...") : missing.empty() ? Tr("It has everything the game needs.") : Tr("Your PC still needs:") + Gap() + missing + ".";
    const float ph = AnyHeight(FontBody, 15, pc, wide), ask = missing.empty() || packages.running ? 0.0f : canInstall ? 46.0f : AnyHeight(FontBody, 13.5f, missingHow, wide) + 6;
    Frame({ PageX, y + 13, PageW, 42 + ph + ask });
    Tag(PageX + 4, y, "THIS PC");
    TextAny(FontBody, 15, x, y + 36, missing.empty() ? GreenInk : RedInk, pc, wide, true);
    if (ask > 0 && canInstall) { if (Button(IdPackages, { x, y + 42 + ph, 232, 38 }, "INSTALL WHAT IS MISSING")) packages.letFinish = packages.Start(root, "packages", {}); }
    else if (ask > 0) TextAny(FontBody, 13.5f, x, y + 40 + ph, Muted, missingHow, wide, true);
    if (Link(IdMore, PageX, BaseH - 30, "Add to Steam (opens the other installer)") && StartLauncher(root, true)) running = false;
}

static void BrokenPage()
{
    if (readOnly)
    {
        Heading("Move it to another folder");
        std::string t = Linux ? "The port can't write in this folder:\n" + root + "\n\nClose this window and move the whole folder into your home folder, for example ~/Games/inFAMOUS2. Then start it again from there."
                        : "Windows doesn't let the port write in this folder:\n" + root + "\n\nClose this window and move the whole folder to one of your own, for "
                        "example C:\\Games\\inFAMOUS2. Don't use Program Files. Then start this program again from there.";
        float h = TextSize(FontBody, 15, t, PageW - 36).y;
        Frame({ PageX, 119, PageW, h + 46 });
        Tag(PageX + 4, 106, "WHAT TO DO");
        Text(FontBody, 15, PageX + 18, 146, Ink, t, PageW - 36);
        return;
    }
    Heading("Unpack the whole zip first");
    Frame({ PageX, 119, PageW, 146 });
    Tag(PageX + 4, 106, "WHAT TO DO");
    Text(FontBody, 15, PageX + 18, 146, Ink, Linux ? "The folder \"tools\" is not next to this program. Unpack the whole zip you downloaded into a folder of its own, for example ~/Games/inFAMOUS2, "
         "and start \"Install inFAMOUS 2\" there." : "The folder \"tools\" is not next to this program. Right-click the zip you downloaded, choose \"Extract All\", and start this "
         "program from the new folder.\n\nUse a folder of its own, for example C:\\Games\\inFAMOUS2.", PageW - 36);
}

static void HomePage()
{
    // the tabs, in two rows
    size_t n = settings.pages.size(), per = (n + 1) / 2;
    if (tab >= n) tab = 0;
    for (int line = 0; line < 2; line++)
    {
        size_t a = line ? per : 0, b = line ? n : per;
        float want = 0, x = PageX;
        for (size_t i = a; i < b; i++) want += TextSize(FontHead, 14.5f, Upper(settings.pages[i].name)).x;
        float pad = b > a ? (PageW - want - 6 * (float)(b - a - 1)) / (float)(b - a) : 0;
        for (size_t i = a; i < b; i++)
        {
            std::string name = Upper(settings.pages[i].name);
            Rect r = { x, 24 + 30.0f * (float)line, TextSize(FontHead, 14.5f, name).x + pad, 24 };
            x += r.w + 6;
            int id = IdTab + (int)i;
            if (Add(id, r)) { tab = i; resetArmed = 0; }
            if (i == tab) { Fill({ r.x + 3, r.y + 3, r.w, r.h }, Ink); Fill(r, Yellow); Border(r, Ink, 2.5f); }
            else { Fill(r, hot == id ? IM_COL32(250, 240, 200, 255) : PaperDeep); Border(r, IM_COL32(17, 17, 17, 150), 1.5f); }
            TextMiddle(FontHead, 14.5f, r, i == tab || hot == id ? Ink : IM_COL32(70, 62, 50, 255), name, true);
            if (Focused(id)) FocusRing(r);
        }
    }
    if (!n) return;
    const SettingPage& p = settings.pages[tab];
    float y = 96;
    help.clear();
    for (size_t i = 0; i < p.rows.size(); i++)
    {
        const SettingRow* r = settings.Row(p.rows[i]);
        if (!r)   // a heading
        {
            std::string t = Upper(p.rows[i].substr(1));
            Text(FontHead, 14, PageX, y + 2, RedInk, t);
            float tw = TextSize(FontHead, 14, t).x;
            Fill({ PageX + tw + 10, y + 13, PageW - tw - 10, 2 }, RedInk);
            y += 25;
            continue;
        }
        int id = IdRow + (int)i;
        Rect box = { PageX - 4, y, PageW + 8, 25 };
        bool live = r->kind != SettingRow::InGame, dim = !live || settings.Dim(*r);
        if (Add(id, box, false, true) && live)
        {
            if (r->kind == SettingRow::OpenMods)
            {
                std::error_code e;
                fs::create_directories(fs::u8path(root + "/mods"), e);
                Open(root + "/mods");
            }
            else if (r->kind == SettingRow::OpenUpdate) page = Page::Update;
            else
            {
                settings.Step(*r, clickDir);
                caption = settings.saved ? "Saved. The game uses it when it starts." : "settings.ini can't be written. Is this folder read-only?";
            }
        }
        if (hot == id) Fill(box, PaperDeep);
        if (hot == id || Focused(id)) help = settings.Help(*r);
        Text(FontBody, 14, PageX, y + 4, dim ? IM_COL32(150, 140, 120, 255) : Ink, Upper(r->label));
        std::string v = settings.Value(*r);
        if (r->key == "menulang" && v == "Arabic") v = vk_ov_arabic_name();   // (its own name, in its own letters)
        if (r->key == "menulang" && v == "Chinese (simplified)") v = vk_ov_chinese_name(true);
        if (r->key == "menulang" && v == "Brazilian Portuguese") v = vk_ov_portuguese_name();
        if (r->key == "menulang" && v == "Spanish") v = vk_ov_spanish_name();
        v = Upper(Shorten(v, FontHead, 14.5f, 220, false));
        float vw = TextSize(FontHead, 14.5f, v).x + 18;
        Rect pill = { PageX + PageW - vw, y + 2, vw, 21 };
        if (Rtl()) { pill.y -= 1; pill.h += 2; }   // (room for the dots under its letters)
        Fill(pill, dim ? IM_COL32(150, 140, 120, 255) : Ink);
        TextMiddle(FontHead, 14.5f, pill, dim ? Paper : Yellow, v);
        for (float x = PageX; x < PageX + PageW - vw - 8; x += 8) Fill({ x, y + 24, 4, 1 }, IM_COL32(17, 17, 17, 70));
        if (Focused(id)) FocusRing({ box.x + 4, box.y + 3, box.w - 8, box.h - 6 });
        y += 25;
    }
    Text(FontBody, 13, PageX, BaseH - 30, Muted, "Click: next value.  Right click: back.");
    bool armed = resetArmed && SDL_GetTicks() - resetArmed < 4000;
    if (Button(IdReset, { PageX + PageW - 176, BaseH - 40, 176, 26 }, armed ? "SURE? PRESS AGAIN" : "RESET THIS PAGE"))
    {
        if (armed) { settings.ResetPage(p); resetArmed = 0; caption = "This page is back to its defaults."; }
        else resetArmed = SDL_GetTicks();
    }
}

static void RightSide()
{
    Fill({ SideW, 0, BaseW - SideW, BaseH }, Paper);
    Fill({ SideW, 0, 6, BaseH }, Ink);
    switch (page)
    {
    case Page::Broken: BrokenPage(); break;
    case Page::Install: InstallPage(); break;
    case Page::Working: WorkingPage(); break;
    case Page::Failed: FailedPage(); break;
    case Page::Home: HomePage(); break;
    case Page::Update: UpdatePage(); break;
    case Page::Tools: ToolsPage(); break;
    }
}

// ---------------------------------------------------------------- the window

static void FitWindow()
{
    SDL_DisplayID d = SDL_GetDisplayForWindow(window);
    SDL_Rect area;
    float s = forcedScale > 0 ? forcedScale : SDL_GetDisplayContentScale(d);
    if (s <= 0) s = 1;
    float density = SDL_GetWindowPixelDensity(window);
    if (density <= 0) density = 1;
    // small screens (a handheld at 150%): the whole window still fits
    if (forcedScale <= 0 && SDL_GetDisplayUsableBounds(d, &area))
        s = std::min(s, std::min((float)area.w * density / BaseW, (float)(area.h - 40) * density / BaseH));
    SDL_SetWindowSize(window, (int)std::lround(BaseW * s / density), (int)std::lround(BaseH * s / density));
}

static void MakeBackdrop()
{
    int w = (int)std::lround(SideW * scale), h = (int)std::lround(BaseH * scale);
    std::vector<unsigned char> px((size_t)w * (size_t)h * 4);
    Comic::Backdrop(px.data(), w, h, scale, Rtl(), art.empty() ? nullptr : art.data(), artW, artH);
    if (backdrop) SDL_DestroyTexture(backdrop);
    backdrop = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC, w, h);
    if (backdrop) SDL_UpdateTexture(backdrop, nullptr, px.data(), w * 4);
}

// the question over the page: nothing else can be pressed while it is there
static void AskPanel()
{
    if (!question.what) return;
    if (question.again && !steps.running && page == Page::Working) { question = {}; return; }   // (it is done by itself meanwhile)
    controls.clear();
    Fill({ 0, 0, windowW, BaseH }, IM_COL32(8, 8, 12, 170));
    const float w = 560, th = TextSize(FontBody, 17, question.what, w - 56).y, h = th + 122, x = (windowW - w) / 2, y = (BaseH - h) / 2;
    Frame({ x, y, w, h });
    Text(FontBody, 17, x + 28, y + 28, Ink, question.what, w - 56);
    const bool no = Button(IdNo, { x + 28, y + h - 66, 242, 42 }, question.no), yes = Button(IdYes, { x + w - 270, y + h - 66, 242, 42 }, question.yes);
    if (!Find(focus)) { focus = IdNo; showFocus = true; }
    if (no) question = {};
    else if (yes)
    {
        const Question q = question;
        question.said = q.what; question.what = nullptr;
        q.again();
        question.said = nullptr;
        if (!question.what) question = {};
    }
}

static void Draw(float dt)
{
    int w = 0, h = 0;
    SDL_GetCurrentRenderOutputSize(renderer, &w, &h);
    if (w < 1 || h < 1) return;
    float s = std::min((float)w / BaseW, (float)h / BaseH);
    static bool rtl;
    Lang_Set(Language(), settings.Get("PS3_TEXT_LANG"));   // (it may just have been changed)
    if (s != scale || rtl != Rtl() || !backdrop) { scale = s; rtl = Rtl(); MakeBackdrop(); }
    windowW = (float)w / scale;

    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2((float)w, (float)h);
    io.DeltaTime = std::max(dt, 0.0001f);
    vk_ov_lang_input(0, false);
    ImGui::NewFrame();
    vk_ov_lang_begin();
    Comic::Begin(ImGui::GetBackgroundDrawList(), scale, windowW);
    controls.clear();
    // (the page first: a setting under the mouse says its help in the left side's caption)
    Page was = page;
    RightSide();
    if (page == was) LeftSide();
    AskPanel();
    clicked = 0;
    hot = HitTest();
    if (!Find(focus)) focus = IdBurst;
    ImGui::Render();
    vk_ov_lang_end();        // in Arabic: mirrored now

    SDL_SetRenderDrawColor(renderer, 12, 11, 10, 255);
    SDL_RenderClear(renderer);
    SDL_FRect side = { 0, 0, std::round(SideW * scale), std::round(BaseH * scale) };
    if (Rtl()) side.x = (float)w - side.w;
    if (backdrop) SDL_RenderTexture(renderer, backdrop, nullptr, &side);
    RenderSdl_Draw(ImGui::GetDrawData(), renderer);
}

static void Frame1(float dt)
{
    // again when a click led to another page or the mouse is over something new, so nothing shows a frame late
    for (int i = 0; i < 3; i++)
    {
        Page was = page;
        int washot = hot;
        bool click = clicked != 0;
        Draw(dt);
        if (page == was && hot == washot && !click) break;
        dt = 0.001f;
    }
    SDL_RenderPresent(renderer);
}

static void Back()
{
    if (question.what) { question = {}; return; }
    if (page == Page::Working) StopWork();
    else if ((page == Page::Tools || page == Page::Update || page == Page::Install || page == Page::Failed) && Built()) GoHome(Welcome);
    else if (page == Page::Failed) { page = Page::Install; caption = Intro; }
    else running = false;
}

static void NextTab(int d)
{
    if (page != Page::Home || settings.pages.empty()) return;
    tab = (tab + settings.pages.size() + (size_t)(d + (int)settings.pages.size())) % settings.pages.size();
    resetArmed = 0;
}

// the gamepad's shoulders: to the tab on that side
static void SideTab(int d) { NextTab(Rtl() ? -d : d); }

static void OnEvent(const SDL_Event& e)
{
    static bool stickAway;
    if (e.type == pickEvent)
    {
        std::string p = (const char*)e.user.data1;
        SDL_free(e.user.data1);
        if (pickingAppImage || pickingAppFolder)
        {
            small.Start(root, pickingAppImage ? "appimage-is" : "appimage-in", { p });
            pickingAppImage = pickingAppFolder = false;
            return;
        }
        if (pickingKey && page == Page::Failed) { keyFile = p; StartInstall(); }
        else if (pickingKey && page == Page::Install) { keyFile = p; LookAtPick(); }
        else if (!pickingKey && page == Page::Install) SetPick(p);
        return;
    }
    switch (e.type)
    {
    case SDL_EVENT_QUIT:
        if (hd.running && !Ask("The HD textures are still being unpacked. Stop it?\n\nDrop the zip on this window again to go on.", "Stop it", "Keep going", [] {})) break;
        question.quit = true;
        if (StopWork()) running = false;
        break;
    case SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED:
    case SDL_EVENT_WINDOW_DISPLAY_CHANGED: FitWindow(); break;
    case SDL_EVENT_WINDOW_FOCUS_GAINED: if (page == Page::Home) settings.Reread(); break;
    case SDL_EVENT_RENDER_DEVICE_RESET: RenderSdl_Reset(); MakeBackdrop(); break;
    case SDL_EVENT_WINDOW_MOUSE_LEAVE: pointer = ImVec2(-1, -1); break;
    case SDL_EVENT_MOUSE_MOTION:
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
    {
        float density = SDL_GetWindowPixelDensity(window);
        bool motion = e.type == SDL_EVENT_MOUSE_MOTION;
        pointer = ImVec2((motion ? e.motion.x : e.button.x) * density / scale, (motion ? e.motion.y : e.button.y) * density / scale);
        int over = HitTest();
        if (motion) break;
        bool left = e.button.button == SDL_BUTTON_LEFT, right = e.button.button == SDL_BUTTON_RIGHT;
        const Control* c = Find(over);
        if (!left && !(right && c && c->row)) break;
        showFocus = false;
        if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) held = over;
        else { if (held && held == over) { Press(over, right ? -1 : 1); focus = over; } held = 0; }
        break;
    }
    case SDL_EVENT_DROP_FILE:
    {
        const std::string p = e.drop.data;
        const bool zip = p.size() > 4 && !SDL_strcasecmp(p.c_str() + p.size() - 4, ".zip");
        if (zip && HasPort() && !readOnly && page != Page::Failed) AddHdTextures(p);   // (the script says so when it is another zip)
        else if (page == Page::Install) SetPick(p);
        break;
    }
    case SDL_EVENT_KEY_DOWN:
        switch (e.key.key)
        {
        case SDLK_TAB: MoveFocus(e.key.mod & SDL_KMOD_SHIFT ? -1 : 1, 0, true); break;
        case SDLK_LEFT: MoveFocus(-1, 0, false); break;
        case SDLK_RIGHT: MoveFocus(1, 0, false); break;
        case SDLK_UP: MoveFocus(0, -1, false); break;
        case SDLK_DOWN: MoveFocus(0, 1, false); break;
        case SDLK_PAGEUP: NextTab(-1); break;
        case SDLK_PAGEDOWN: NextTab(1); break;
        case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE: if (!e.key.repeat) Press(focus, 1); break;
        case SDLK_ESCAPE: if (!e.key.repeat) Back(); break;
        default: break;
        }
        break;
    case SDL_EVENT_GAMEPAD_ADDED: SDL_OpenGamepad(e.gdevice.which); break;
    case SDL_EVENT_GAMEPAD_REMOVED: if (SDL_Gamepad* g = SDL_GetGamepadFromID(e.gdevice.which)) SDL_CloseGamepad(g); break;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
        switch (e.gbutton.button)
        {
        case SDL_GAMEPAD_BUTTON_DPAD_LEFT: MoveFocus(-1, 0, false); break;
        case SDL_GAMEPAD_BUTTON_DPAD_RIGHT: MoveFocus(1, 0, false); break;
        case SDL_GAMEPAD_BUTTON_DPAD_UP: MoveFocus(0, -1, false); break;
        case SDL_GAMEPAD_BUTTON_DPAD_DOWN: MoveFocus(0, 1, false); break;
        case SDL_GAMEPAD_BUTTON_LEFT_SHOULDER: SideTab(-1); break;
        case SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER: SideTab(1); break;
        case SDL_GAMEPAD_BUTTON_SOUTH: Press(focus, 1); break;
        case SDL_GAMEPAD_BUTTON_EAST: if (question.what || (page != Page::Home && page != Page::Working)) Back(); break;
        default: break;
        }
        break;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        if (e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTX || e.gaxis.axis == SDL_GAMEPAD_AXIS_LEFTY)
        {
            SDL_Gamepad* g = SDL_GetGamepadFromID(e.gaxis.which);
            int x = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTX), y = SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTY);
            int far = std::max(std::abs(x), std::abs(y));
            if (far < 12000) stickAway = false;
            else if (far > 20000 && !stickAway)
            {
                stickAway = true;
                if (std::abs(x) > std::abs(y)) MoveFocus(x > 0 ? 1 : -1, 0, false); else MoveFocus(0, y > 0 ? 1 : -1, false);
            }
        }
        break;
    default: break;
    }
}

#ifdef INF2_PICTURES
// made-up states for pictures (--page with --shot): nothing runs
static void PicturePage(const std::string& name)
{
    if (name != "install") { pick = "D:\\Games\\PS3\\inFAMOUS 2"; pickWhat = "inFAMOUS 2, BCUS98125"; pickGood = true; }
    if (name == "install" || name == "picked") { page = Page::Install; caption = Intro; }
    if (name == "home") GoHome(Welcome);
    if (name == "broken" || name == "readonly") { page = Page::Broken; readOnly = name == "readonly"; }
    if (name.rfind("tab-", 0) == 0) { GoHome(Welcome); tab = (size_t)SDL_atoi(name.c_str() + 4); }
    if (name.rfind("row-", 0) == 0)   // the settings page with this row, the keyboard's frame on it
    {
        GoHome(Welcome);
        for (size_t t = 0; t < settings.pages.size(); t++)
            for (size_t i = 0; i < settings.pages[t].rows.size(); i++)
                if (settings.pages[t].rows[i] == name.substr(4)) { tab = t; focus = IdRow + (int)i; showFocus = true; }
    }
    if (name == "update") page = Page::Update;
    if (Linux)   // tools/window.sh's answers, made up
    {
        appImage = "/home/player/Games/inFAMOUS2-v0.7.7-x86_64.AppImage"; appVersion = "v0.7.7"; appState = "older"; appNext = "/home/player/Games";
        if (name == "tools") { page = Page::Tools; caption = "Your AppImage, your folders, and what this PC needs."; appBefore = "/home/player/Games/old.AppImage"; appBeforeSize = "14 GB"; }
        if (name == "tools-none") { page = Page::Tools; caption = "Your AppImage, your folders, and what this PC needs."; appImage.clear(); missing = "Vulkan loader, Vulkan driver"; canInstall = true; noFuse = true; }
        if (name == "missing" || name == "missing-hand")
        {
            page = Page::Install; caption = Intro; missing = "Vulkan loader, Vulkan driver"; canInstall = name == "missing";
            missingHow = "This system's own folders are read-only. Install these inside a container (Distrobox) and build there: vulkan-icd-loader vulkan-radeon";
        }
        if (name != "install") pick = "/home/player/PS3/inFAMOUS 2";
        if (name == "question") { GoHome(Welcome); Ask("Your AppImage is still being made. Stop it?\n\nYour game stays as it is. You can make the AppImage later.", "Stop it", "Keep going", [] {}); }
        if (name == "zip") { GoHome(Welcome); AddHdTextures("hdtex.zip"); }
        if (name == "copying") { page = Page::Working; steps.step = 3; steps.count = 8; steps.part = 0.13; steps.name = "getting the game's files"; steps.what = "Downloading the game's update 01.04 from Sony (55 MB of 107 MB)";
                                 steps.tail = { "== [3/8] the game's files", "  progress: 42% downloading the game's update 01.04 from Sony (55 MB of 107 MB)" }; return; }
        if (name == "shaders")
        {
            page = Page::Working; steps.step = 8; steps.count = 8; steps.part = 0.97; steps.shaders = 41; steps.shaderWhat = "3,120 of 7,597"; steps.name = "desktop launcher";
            steps.tail = { "== [8/8] desktop launcher", "  progress: preparing the game's shaders, 3120 of 7597" }; return;
        }
        if (name == "working")
        {
            page = Page::Working; steps.step = 7; steps.count = 8; steps.part = 0.62; steps.name = "translating and compiling the game"; steps.what = "Compiling the game for your PC: 88 of 206 files, 3:05 so far";
            steps.tail = { "== [7/8] translating and compiling the game", "[compile]", "  progress: 43% Compiling the game for your PC: 88 of 206 files, 3:05 so far" }; return;
        }
        if (name == "failed")
        {
            page = Page::Failed; steps.step = 3; steps.count = 8; steps.name = "the game's files";
            steps.why = "not enough free space to copy your game into the port's folder: it needs 15 GB and about 3 GB more (or use it where it is, without a copy: --link-game)"; return;
        }
        if (name == "fresh") { GoHome(Welcome); newest = "v0.7.9"; }
        if (name == "updating" || name == "packing" || name == "update-packing")
        {
            page = Page::Working; steps.update = name != "packing"; steps.packing = name != "updating";
            steps.step = steps.packing ? 8 : 7; steps.count = 8; steps.part = steps.packing ? 0.91 : 0.55; steps.name = "translating and compiling the game";
            steps.what = steps.packing ? "" : "Compiling the game for your PC: 254 of 360 files, 0:15 so far";
            steps.tail = { "== [7/8] translating and compiling the game", "  progress: 70% Compiling the game for your PC: 254 of 360 files, 0:15 so far" };
            if (steps.packing) steps.tail = { "== Making your AppImage..." };
        }
        if (name == "update") caption = "Your saves, settings, controls and mods stay. A copy of your saves is made first.";
    }
    if (Linux && name == "ready") { page = Page::Install; pick = "/home/player/PS3/inFAMOUS 2.iso"; pickWhat = "Ready: inFAMOUS 2, BCES01143 (Europe)"; return; }
    if (Linux && name == "wrong") { page = Page::Install; pick = "/home/player/PS3/inFAMOUS"; pickGood = false; pickWhat = "This is inFAMOUS (BCES00609), the first game. The port needs your copy of inFAMOUS 2."; return; }
    if (Linux && name == "needs") { page = Page::Install; pick = "/home/player/PS3/inFAMOUS 2.iso"; pickNeeds = "disc-key"; pickWhat = "This disc image is encrypted, and its key was not found inside it or next to it. Choose the key file: .dkey or .ird. It was made when the disc was copied."; return; }
    if (name == "ready") { page = Page::Install; pick = "D:\\Games\\PS3\\inFAMOUS 2.iso"; pickWhat = "Ready: inFAMOUS 2, BCES01143 (Europe)"; hdAsked = true; }
    if (name == "needs") { page = Page::Install; pick = "D:\\Games\\PS3\\inFAMOUS 2.iso"; pickNeeds = "disc-key"; pickWhat = "This disc image is encrypted, and its key was not found inside it or next to it. Choose the key file: .dkey or .ird. It was made when the disc was copied."; }
    if (name == "wrong") { page = Page::Install; pick = "D:\\Games\\PS3\\inFAMOUS"; pickGood = false; pickWhat = "This is inFAMOUS (BCES00609), the first game. The port needs your copy of inFAMOUS 2."; }
    if (name == "key") { page = Page::Failed; steps.needs = "disc-key"; }
    if (name == "failed") { page = Page::Failed; steps.step = 3; steps.name = "the game's update and the PS3 firmware files"; steps.why = "the drive with the port's folder is full. Free some space on it (about 16 GB are needed in all), or move the port's folder to another drive. "
                                                                                           "It stopped in step 3 of 10 (the game's update and the PS3 firmware files). Press Try again: what is done so far is kept, and it goes on from there. "
                                                                                           "If it stops here again, restart the PC and try once more, or ask on the port's GitHub page and add the log, work\\setup.log"; }
    if (name == "shaders")
    {
        page = Page::Working;
        steps.step = 10; steps.part = 0.94; steps.copy = 100; steps.shaders = 41; steps.shaderWhat = "3,702 of 9,030, about 3 min left"; steps.name = "cleaning up, then the game's shaders";
        steps.tail = { "  the game: work\\port\\build\\Infamous2Recomp.exe and its game module are there", "  shaders: 41% 3,702 of 9,030, about 3 min left", "  progress: 41% preparing the game's shaders, about 3 min left" };
    }
    if (name == "offline" || name == "again")
    {
        page = Page::Working;
        steps.step = 3; steps.part = 0.12; steps.name = "the game's update and the PS3 firmware files";
        steps.what = name == "offline" ? "no internet connection, trying again (3)" : "this step stood still, so it was started again by itself";
    }
    if (name == "lost")
    {
        page = Page::Failed; steps.step = 3; steps.name = "the game's update and the PS3 firmware files";
        steps.why = "no internet connection for 10 minutes while downloading the new version, after 31 MB of it. Check the connection, then press Try again: what is done so far is kept.";
    }
    if (name == "working")
    {
        page = Page::Working;
        steps.time = "about 5 to 12 minutes on this PC (14 cores, a hard disk)";
        steps.step = 8; steps.part = 0.62; steps.copy = 71; steps.name = "translating the game and compiling it"; steps.what = "Compiling the game for your PC: 1204 of 2980 files, 3:05 so far";
        steps.tail = { "== [7/10] the shortcut's icon", "== [8/10] translating the game and compiling it (the long part)", "  progress: 40% Compiling the game for your PC: 1204 of 2980 files, 3:05 so far" };
    }
}
#endif

#ifdef INF2_PICTURES
// --do: what a player does, one after the other, with commas between: hover:x:y, click:x:y, rclick:x:y (design pixels of the
// window as it is seen), a key (left, right, up, down, tab, enter, pageup, pagedown), a gamepad's button (pad-left, pad-a ...)
// stop: the question before the work is stopped, a window of the system's; drop=<file>: a file dropped on the window;
// or wait: until the small scripts have ended
static void PictureInput(const std::string& all)
{
    static const struct { const char* name; SDL_Keycode key; } keys[] = { { "left", SDLK_LEFT }, { "right", SDLK_RIGHT }, { "up", SDLK_UP }, { "down", SDLK_DOWN },
        { "tab", SDLK_TAB }, { "enter", SDLK_RETURN }, { "pageup", SDLK_PAGEUP }, { "pagedown", SDLK_PAGEDOWN } };
    static const struct { const char* name; int button; } pad[] = { { "pad-left", SDL_GAMEPAD_BUTTON_DPAD_LEFT }, { "pad-right", SDL_GAMEPAD_BUTTON_DPAD_RIGHT },
        { "pad-up", SDL_GAMEPAD_BUTTON_DPAD_UP }, { "pad-down", SDL_GAMEPAD_BUTTON_DPAD_DOWN }, { "pad-a", SDL_GAMEPAD_BUTTON_SOUTH },
        { "pad-l1", SDL_GAMEPAD_BUTTON_LEFT_SHOULDER }, { "pad-r1", SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER } };
    const float density = SDL_GetWindowPixelDensity(window);
    for (size_t at = 0; at < all.size();)
    {
        size_t end = std::min(all.find(',', at), all.size());
        const std::string one = all.substr(at, end - at);
        at = end + 1;
        float x = 0, y = 0;
        SDL_Event e;
        SDL_zero(e);
        for (const auto& k : keys) if (one == k.name) { e.type = SDL_EVENT_KEY_DOWN; e.key.key = k.key; OnEvent(e); }
        if (one.rfind("drop=", 0) == 0) { e.type = SDL_EVENT_DROP_FILE; e.drop.data = one.c_str() + 5; OnEvent(e); }
        if (one == "wait") for (Uint64 t = SDL_GetTicks(); (check.running || hd.running || report.running || !hdZip.empty()) && SDL_GetTicks() - t < 60000; SDL_Delay(50)) FollowTasks();
        if (one == "stop") { steps.running = true; StopWork(); steps.running = false; }
        for (const auto& k : pad) if (one == k.name) { e.type = SDL_EVENT_GAMEPAD_BUTTON_DOWN; e.gbutton.button = (Uint8)k.button; OnEvent(e); }
        if (size_t c = one.find(':'); c != std::string::npos && SDL_sscanf(one.c_str() + c, ":%f:%f", &x, &y) == 2)
        {
            e.type = SDL_EVENT_MOUSE_MOTION; e.motion.x = x * scale / density; e.motion.y = y * scale / density;
            OnEvent(e);
            Draw(0.016f);
            for (Uint32 t : { SDL_EVENT_MOUSE_BUTTON_DOWN, SDL_EVENT_MOUSE_BUTTON_UP })
            {
                if (one[0] == 'h') break;
                SDL_zero(e);
                e.type = t; e.button.button = one[0] == 'r' ? SDL_BUTTON_RIGHT : SDL_BUTTON_LEFT; e.button.x = x * scale / density; e.button.y = y * scale / density;
                OnEvent(e);
            }
        }
        for (int i = 0; i < 3; i++) Draw(0.016f);
    }
}
#endif

static int Trouble(const char* what)
{
    std::string s = Boxed(what) + "\n\n" + SDL_GetError();
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, Title, s.c_str(), window);
    return 1;
}

static int Main(int argc, char** argv)
{
    std::string game;
#ifdef INF2_PICTURES
    std::string shot, picture, todo;
#endif
    bool update = false, updated = false;
    if (const char* b = SDL_GetBasePath()) root = b;
    for (int i = 1; i < argc; i++)
    {
        std::string a = argv[i], v = i + 1 < argc ? argv[i + 1] : "";
        if (a == "--update") { update = true; continue; }
        if (a == "--updated") { updated = true; continue; }
        if (a == "--folder") root = v;
        else if (a == "--game") game = v;
#ifdef INF2_PICTURES
        else if (a == "--page") picture = v;
        else if (a == "--scale") forcedScale = (float)SDL_atof(v.c_str());
        else if (a == "--shot") shot = v;
        else if (a == "--do") todo = v;
#endif
        i++;
    }
    if (Linux && !HasPort() && IsFile(root + "/../../tools/window.sh")) { std::error_code e; root = fs::canonical(fs::u8path(root + "/../.."), e).u8string(); }   // (it is in work/installer)
    while (root.size() > 3 && (root.back() == '/' || root.back() == '\\')) root.pop_back();

    // (only when this program is the port folder's own: an update may put a newer one in its place)
    if (const char* b = SDL_GetBasePath())
    {
        std::error_code e;
        if (fs::equivalent(Linux ? fs::u8path(b + std::string("../..")) : fs::u8path(b), fs::u8path(root), e) && !e) { exeTime = fs::last_write_time(fs::u8path(OwnFile()), e); if (e) exeTime = {}; }
    }

    settings.Load(root);
    Lang_Load();
    Lang_Words(Language(), settings.Get("PS3_TEXT_LANG"));
    vk_ov_lang_ahead(vk_ov_lang());   // (Chinese: Windows's font is read beside the rest of the start)

    SDL_SetAppMetadata(Title, "1.0", "io.github.samienazi.infamous2port");
    SDL_SetHint(SDL_HINT_WINDOWS_INTRESOURCE_ICON, "1");
    SDL_SetHint(SDL_HINT_WINDOWS_INTRESOURCE_ICON_SMALL, "1");
    SDL_SetHint(SDL_HINT_RENDER_VSYNC, "1");
    // the click that brings the window to the front counts. (Without this SDL drops it, and it can take the double-click
    // that started this program for it: the first click here would do nothing.)
    SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
    if (!SDL_Init(SDL_INIT_VIDEO)) return Trouble("The window can't be opened.");
    SDL_InitSubSystem(SDL_INIT_GAMEPAD);   // no gamepad support is no trouble
    pickEvent = SDL_RegisterEvents(1);
    window = SDL_CreateWindow(Title, BaseW, BaseH, SDL_WINDOW_HIDDEN | SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (!window) return Trouble("The window can't be opened.");
    FitWindow();
    SDL_SyncWindow(window);
    SDL_SetWindowPosition(window, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);
    renderer = SDL_CreateRenderer(window, nullptr);
    if (!renderer) renderer = SDL_CreateRenderer(window, SDL_SOFTWARE_RENDERER);
    if (!renderer) return Trouble("The window can't be drawn.");

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().IniFilename = nullptr;   // no files
    ImGui::GetIO().LogFilename = nullptr;
    RenderSdl_Init();
    if (!Fonts_Load()) return Trouble("A font is missing from this program.");
    Lang_Set(Language(), settings.Get("PS3_TEXT_LANG"));
    vk_ov_lang_wait(3000);            // (the first picture is in Chinese already)

    discord = settings.On("PS3_DISCORD", true);
    updates = settings.On("PS3_UPDATE_CHECK", true);
    LoadArt();
    if (!game.empty()) SetPick(game);
    else FindGame();
#ifdef INF2_PICTURES
    if (!picture.empty()) { if (Linux) { check.Stop(); if (picture == "install") pick.clear(); } PicturePage(picture); }
    else
#endif
    if (!HasPort()) page = Page::Broken;
    else if (!CanWrite()) { page = Page::Broken; readOnly = true; }
    else if (update) StartUpdate();
    else if (Built()) GoHome(updated ? "Up to date. Press Play!" : Welcome);
#ifdef INF2_PICTURES
    if (picture.empty())
#endif
    { Look(); LookOnline(); }

    int result = 0;
#ifdef INF2_PICTURES
    if (!shot.empty())
    {
        Draw(0.016f);   // (the first frame bakes the glyphs)
        vk_ov_lang_wait(3000);   // (a language's own name in its own letters: the font is read by now)
        Draw(0.016f);
        PictureInput(todo);
        SDL_Surface* s = SDL_RenderReadPixels(renderer, nullptr);
        result = s && SDL_SaveBMP(s, shot.c_str()) ? 0 : 1;
        SDL_DestroySurface(s);
        running = false;
    }
    else
#endif
    { Frame1(0.016f); SDL_ShowWindow(window); }

    Uint64 last = SDL_GetTicks();
    while (running)
    {
        // still pages wait for an event; only the progress bar moves by itself
        SDL_Event e;
        if (SDL_WaitEventTimeout(&e, page == Page::Working ? 33 : check.running || look.running ? 60 : play.running || online.running || packages.running || small.running || hd.running || report.running ? 250 : 1000))
            do OnEvent(e); while (SDL_PollEvent(&e));
        Uint64 now = SDL_GetTicks();
        float dt = std::min(0.1f, (float)(now - last) / 1000.0f);
        last = now;
        FollowTasks();
        FollowWork();
        if (page == Page::Working) phase += dt * 24;
        if (running) Frame1(dt);
    }
    steps.Stop();
    check.Stop(); hd.Stop(); report.Stop();
    look.Stop(); online.Stop(); small.Stop();   // (not packages: a system's package manager is never cut off)
    RenderSdl_Shutdown();
    ImGui::DestroyContext();
    if (backdrop) SDL_DestroyTexture(backdrop);
    SDL_DestroyRenderer(renderer);
    SDL_DestroyWindow(window);
    SDL_Quit();
    return result;
}

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#undef CreateWindow
// Started from inside the zip, only this one file is there: say so in plain words (SDL3.dll is loaded at its first use)
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int)
{
    wchar_t p[32768];
    DWORD n = GetModuleFileNameW(nullptr, p, 32768);
    std::wstring dll(p, n);
    dll.resize(dll.find_last_of(L"\\/") + 1);
    const fs::path folder(dll);
    dll += L"SDL3.dll";
    if (GetFileAttributesW(dll.c_str()) == INVALID_FILE_ATTRIBUTES)
    {
        settings.Load(folder.u8string());   // (nothing of SDL is in these)
        Lang_Load();
        Lang_Words(settings.Get("PS3_MENU_LANG"), settings.Get("PS3_TEXT_LANG"));
        const std::string s = Boxed("Unpack the whole zip first: right-click it and choose \"Extract All\". Then start \"inFAMOUS 2\" from the new folder.\n\n"
                                    "(SDL3.dll is not next to this program.)");
        MessageBoxW(nullptr, fs::u8path(s).wstring().c_str(), L"inFAMOUS 2 PC port", MB_OK | MB_ICONINFORMATION | (Rtl() ? MB_RIGHT | MB_RTLREADING : 0));
        return 1;
    }
    SDL_SetMainReady();
    return SDL_RunApp(0, nullptr, Main, nullptr);
}
#else
int main(int argc, char** argv) { return Main(argc, argv); }
#endif
