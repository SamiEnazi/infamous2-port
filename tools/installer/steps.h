// steps.h -- runs the port's own scripts (tools/run_steps.ps1, tools/play.ps1) and follows what they report.
// The scripts do the work. This program only starts them, in a normal console window minimized to the taskbar, and
// reads work/setup.log. On Linux every one of them is tools/window.sh, without a window of its own.
#pragma once
#include <string>
#include <vector>

struct Steps
{
    bool running = false, update = false;
    bool packing = false;             // (Linux) it makes the player's AppImage: all of this run, or the end of an update
    bool ok = false;                  // the last run ended well
    int step = 0, count = 10;         // of the script ("== [8/10] ..."); 0: before its first numbered step
    double part = 0;                  // of the whole work, 0 .. 1
    std::string name, what;           // the step, and what its last "progress:" line was about
    int copy = -1;                    // the game's files going into the folder beside the steps, in percent; -1: not yet
    std::string copyWhat;             // "copying your game (5.6 GB of 9.0 GB)"
    int shaders = -1;                 // the last thing: the game's shaders, in percent; -1: not yet, or over
    std::string shaderWhat;           // "1,204 of 9,000"
    std::string time;                 // "about 5 to 12 minutes on this PC (10 cores, a hard disk)": the script's own estimate
    std::string why;                  // "== FAILED: <why>"
    std::string needs, needId;        // "disc-key", or "rap" and the content id: a file the player has to choose
    std::vector<std::string> tail;    // the log's last lines

    // root: the port's folder. false: the script could not be started (why says it)
    bool Install(const std::string& root, const std::string& game, const std::string& key, bool copyGame = false);
    bool Update(const std::string& root, bool appImage = false);
    bool Pack(const std::string& root);                  // (Linux) the finished game as one AppImage
    bool Poll();                      // reads the log; true when something changed
    void SkipShaders();               // the install is complete then, the game makes the rest of them
    void Stop();                      // the script and what it started (Python, the compiler)
    ~Steps() { Stop(); }

private:
    std::string root;
    std::string log;                  // what was read so far
    void* process = nullptr;
    void* job = nullptr;
    bool Start(const std::string& args);
    void Read();
};

// One of the port's small scripts, beside the steps: tools/check_game.ps1, add_hdtex.ps1, report.ps1. It writes its lines
// to a file in work/ (-Out), the last one "== exit <code>". On Linux: script = a command of tools/window.sh.
struct Task
{
    bool running = false;
    int code = -1;                    // of the script, when it is over; -1: it did not get that far
    bool Start(const std::string& root, const std::string& script, const std::vector<std::string>& args);
    bool Poll();                      // true when something changed
    void Stop();
    std::string Value(const std::string& name) const;   // "title: BCES01143" -> "BCES01143", the last one; "" when there is none
    std::string Said() const;         // its last whole sentence: the last line that is none of the marked ones
    bool letFinish = false;           // not stopped when the window closes
    ~Task() { if (!letFinish) Stop(); }
private:
    std::string file, text;
    void* process = nullptr;
    void* job = nullptr;
};

// "inFAMOUS 2.exe" in the port's folder, started anew (an update has put a new one there); on Linux tools/install_gui.sh starts it
bool StartLauncher(const std::string& root, bool lists = false);   // lists: (Linux) that script's own windows

// The game: tools/play.ps1, as "Play inFAMOUS 2.cmd" starts it; on Linux tools/play.sh.
struct Play
{
    bool running = false;
    bool Start(const std::string& root, std::string* why);
    bool GameIsUp() const;            // its window is there
    bool Ended(int* code);            // the script is over (it stays while the game runs)
private:
    void* process = nullptr;
};
