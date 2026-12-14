// steps.h -- runs the port's own scripts (tools/run_steps.ps1, tools/play.ps1) and follows what they report.
// The scripts do the work. This program only starts them, in a normal console window minimized to the taskbar, and
// reads work/setup.log.
#pragma once
#include <string>
#include <vector>

struct Steps
{
    bool running = false, update = false;
    bool ok = false;                  // the last run ended well
    int step = 0, count = 10;         // of the script ("== [8/10] ..."); 0: before its first numbered step
    double part = 0;                  // of the whole work, 0 .. 1
    std::string name, what;           // the step, and what its last "progress:" line was about
    std::string why;                  // "== FAILED: <why>"
    std::string needs, needId;        // "disc-key", or "rap" and the content id: a file the player has to choose
    std::vector<std::string> tail;    // the log's last lines

    // root: the port's folder. false: the script could not be started (why says it)
    bool Install(const std::string& root, const std::string& game, const std::string& key);
    bool Update(const std::string& root);
    bool Poll();                      // reads the log; true when something changed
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

// The game: tools/play.ps1, as "Play inFAMOUS 2.cmd" starts it.
struct Play
{
    bool running = false;
    bool Start(const std::string& root, std::string* why);
    bool GameIsUp() const;            // its window is there
    bool Ended(int* code);            // the script is over (it stays while the game runs)
private:
    [[maybe_unused]] void* process = nullptr;
};
