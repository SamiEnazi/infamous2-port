// steps.cpp -- see steps.h.
#include "steps.h"
#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

static std::wstring Wide(const std::string& s)
{
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

// PowerShell with one of the port's scripts, in its own console window, minimized to the taskbar. -ExecutionPolicy
// Bypass is for this one start only (as in "Install inFAMOUS 2.cmd"): Windows runs no script file otherwise.
static HANDLE RunScript(const std::string& root, const std::string& script, const std::string& args, std::string* why)
{
    wchar_t sys[MAX_PATH];
    UINT n = GetSystemDirectoryW(sys, MAX_PATH);
    std::wstring exe = std::wstring(sys, n) + L"\\WindowsPowerShell\\v1.0\\powershell.exe";
    std::wstring line = L"\"" + exe + L"\" -NoProfile -ExecutionPolicy Bypass -File \"" + Wide(root + "\\tools\\" + script) + L"\"" + Wide(args);
    std::wstring dir = Wide(root);
    STARTUPINFOW si = {};
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_SHOWMINNOACTIVE;
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, FALSE, CREATE_NEW_CONSOLE, nullptr, dir.c_str(), &si, &pi))
    {
        *why = "Windows PowerShell could not be started (error " + std::to_string(GetLastError()) + ").";
        return nullptr;
    }
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

// the script and all it starts in one group, so that Cancel (or the end of this program) stops all of it
static HANDLE Group(HANDLE p)
{
    HANDLE j = CreateJobObjectW(nullptr, nullptr);
    if (!j) return nullptr;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION info = {};
    info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(j, JobObjectExtendedLimitInformation, &info, sizeof info);
    if (AssignProcessToJobObject(j, p)) return j;
    CloseHandle(j);
    return nullptr;
}

static bool Over(HANDLE p, int* code)
{
    DWORD c = 1;
    if (WaitForSingleObject(p, 0) != WAIT_OBJECT_0) return false;
    GetExitCodeProcess(p, &c);
    *code = (int)c;
    return true;
}
#else
#include <cerrno>
#include <csignal>
#include <cstring>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>

// tools/window.sh in a session of its own (so that Cancel stops all it started); what it says goes to the file out.
// The process is kept as its number in the same pointer Windows keeps its handle in.
static void* RunScript(const std::string& root, const std::vector<std::string>& args, const std::string& out, std::string* why)
{
    std::vector<std::string> all = { "bash", root + "/tools/window.sh" };
    all.insert(all.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (std::string& a : all) argv.push_back(a.data());
    argv.push_back(nullptr);
    const pid_t p = fork();
    if (p < 0) { *why = std::string("The script could not be started (") + std::strerror(errno) + ")."; return nullptr; }
    if (p == 0)
    {
        setsid();
        const int in = open("/dev/null", O_RDONLY), f = open(out.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_APPEND, 0644);
        if (in < 0 || f < 0 || dup2(in, 0) < 0 || dup2(f, 1) < 0 || dup2(f, 2) < 0 || chdir(root.c_str())) _exit(127);
        for (int i = 3; i < 1024; i++) close(i);   // (the window's own: the display, the graphics card)
        execvp("bash", argv.data());
        _exit(127);
    }
    return (void*)(intptr_t)p;
}

static bool Over(void* process, int* code)
{
    int s = 0;
    const pid_t p = (pid_t)(intptr_t)process;
    const pid_t r = waitpid(p, &s, WNOHANG);
    if (r == 0 || (r < 0 && errno == EINTR)) return false;
    *code = r == p && WIFEXITED(s) ? WEXITSTATUS(s) : 1;
    return true;
}
#endif

#ifdef _WIN32
// an argument quoted the way Windows splits them again
static std::string Arg(const std::string& s)
{
    std::string o = " \"";
    size_t slashes = 0;
    for (char c : s)
    {
        if (c == '\\') { slashes++; continue; }
        o.append(c == '"' ? slashes * 2 + 1 : slashes, '\\');
        o += c;
        slashes = 0;
    }
    o.append(slashes * 2, '\\');
    return o + "\"";
}

bool Steps::Install(const std::string& r, const std::string& game, const std::string& key, bool)
{
    root = r; update = false;
    std::string a = " -Do install";
    if (!game.empty()) a += " -Game" + Arg(game);
    if (!key.empty()) a += " -Key" + Arg(key);
    return Start(a);
}

bool Steps::Update(const std::string& r, bool) { root = r; update = true; return Start(" -Do update"); }
bool Steps::Pack(const std::string&) { return false; }
#else
// (the words of a command of tools/window.sh, one a line)
bool Steps::Install(const std::string& r, const std::string& game, const std::string& key, bool copyGame)
{
    root = r; update = false;
    // the copy or the link in this folder: setup.sh knows it, and how it is used
    const bool own = game.empty() || game == r + "/game/disc";
    return Start("install\n" + (own ? "-" : game) + "\n" + (key.empty() ? "-" : key) + (own ? "" : copyGame ? "\ncopy" : "\nlink"));
}

bool Steps::Update(const std::string& r, bool appImage) { root = r; update = true; return Start(appImage ? "update\nappimage" : "update\n-"); }
bool Steps::Pack(const std::string& r) { root = r; update = false; const bool on = Start("appimage"); packing = true; return on; }
#endif

bool Steps::Start(const std::string& args)
{
    Stop();
    packing = false;
    ok = false; step = 0; part = 0; copy = shaders = -1;
    name = what = why = needs = needId = log = copyWhat = shaderWhat = time = "";
    tail.clear();
    std::error_code e;
    std::filesystem::remove(std::filesystem::u8path(root + "/work/setup.log"), e);   // not the last run's
#ifdef _WIN32
    HANDLE p = RunScript(root, "run_steps.ps1", args, &why);
    if (!p) return false;
    process = p;
    job = Group(p);
    running = true;
    return true;
#else
    std::filesystem::create_directories(std::filesystem::u8path(root + "/work"), e);
    std::vector<std::string> words;
    std::istringstream in(args);
    for (std::string w; std::getline(in, w);) words.push_back(w);
    process = RunScript(root, words, root + "/work/setup.log", &why);
    running = process != nullptr;
    return running;
#endif
}

static bool Begins(const std::string& s, const char* what) { return s.rfind(what, 0) == 0; }

// ends the script and all it started, when it still runs
static void End(bool running, void** process, void** job)
{
#ifdef _WIN32
    if (running && *job) TerminateJobObject((HANDLE)*job, 1);
    else if (running && *process) TerminateProcess((HANDLE)*process, 1);
    if (*job) CloseHandle((HANDLE)*job);
    if (*process) CloseHandle((HANDLE)*process);
#else
    if (running && *process)
    {
        // asked first: it tidies up what is half done (an AppImage's 15 GB); then all that is left of it
        const pid_t p = (pid_t)(intptr_t)*process;
        int code;
        bool over = false;
        kill(-p, SIGTERM);
        for (int i = 0; i < 100 && !(over && kill(-p, 0)); i++) { over = over || Over(*process, &code); usleep(50000); }
        kill(-p, SIGKILL);
        if (!over) waitpid(p, nullptr, 0);
    }
#endif
    (void)running;
    *process = *job = nullptr;
}

void Steps::Stop() { End(running, &process, &job); running = false; }
void Task::Stop() { End(running, &process, &job); running = false; }

bool Task::Start(const std::string& root, const std::string& script, const std::vector<std::string>& args)
{
    Stop();
    code = -1;
    text.clear();
    std::error_code e;
    std::filesystem::create_directories(std::filesystem::u8path(root + "/work"), e);
    const std::string name = script.substr(0, script.rfind('.')) + "-lines.txt";   // (Linux: the command's name)
    file = root + "/work/" + name;
    std::filesystem::remove(std::filesystem::u8path(file), e);   // not the last run's
#ifdef _WIN32
    if (!std::filesystem::exists(std::filesystem::u8path(root + "/tools/" + script), e)) return false;
    std::string line, why;
    for (const std::string& a : args) line += Arg(a);
    line += " -Out" + Arg(root + "\\work\\" + name);
    HANDLE p = RunScript(root, script, line, &why);
    if (!p) return false;
    process = p;
    job = Group(p);
    running = true;
#else
    std::vector<std::string> words = { script };
    words.insert(words.end(), args.begin(), args.end());
    std::string why;
    process = RunScript(root, words, file, &why);
    running = process != nullptr;
#endif
    return running;
}

bool Task::Poll()
{
    if (!running) return false;
    int c = -1;
    bool over = false;
#ifdef _WIN32
    over = Over((HANDLE)process, &c);   // first: what it wrote at its end is then in the file
#else
    over = Over(process, &c);
#endif
    std::ifstream f(std::filesystem::u8path(file), std::ios::binary);
    std::string now((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    const bool changed = now.size() != text.size();
    if (changed) text = now;
    if (over)
    {
        const size_t at = text.rfind("== exit ");
#ifdef _WIN32
        code = at == std::string::npos ? -1 : std::atoi(text.c_str() + at + 8);
#else
        code = at == std::string::npos ? c : std::atoi(text.c_str() + at + 8);
#endif
        running = false;
        Stop();
    }
    return over || changed;
}

std::string Task::Value(const std::string& name) const
{
    std::string found;
    std::istringstream in(text);
    for (std::string l; std::getline(in, l);)
    {
        while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.pop_back();
        const size_t at = l.find_first_not_of(' ');
        if (at != std::string::npos && l.compare(at, name.size() + 2, name + ": ") == 0) found = l.substr(at + name.size() + 2);
    }
    return found;
}

std::string Task::Said() const
{
    std::string found;
    std::istringstream in(text);
    for (std::string l; std::getline(in, l);)
    {
        while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.pop_back();
        const size_t at = l.find_first_not_of(' ');
        if (at != std::string::npos && l.back() == '.' && !Begins(l.substr(at), "== ")) found = l.substr(at);
    }
    return found;
}

bool StartLauncher(const std::string& root, [[maybe_unused]] bool lists)
{
#ifdef _WIN32
    std::wstring exe = Wide(root + "\\inFAMOUS 2.exe"), line = L"\"" + exe + L"\" --updated", dir = Wide(root);
    STARTUPINFOW si = {};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(exe.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, dir.c_str(), &si, &pi)) return false;
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
#else
    const std::string script = root + "/tools/install_gui.sh";
    const pid_t p = fork();
    if (p == 0) { setsid(); execlp("bash", "bash", script.c_str(), lists ? "--lists" : "--updated", (char*)nullptr); _exit(127); }
    return p > 0;
#endif
}

void Steps::SkipShaders() { std::ofstream(std::filesystem::u8path(root + "/work/skip-shaders")) << ""; }

#ifdef _WIN32
// how much of the whole each of the build's steps is, in percent, and the copy that goes on beside them (as tools/setup.ps1)
static const int Weight[] = { 0, 1, 8, 17, 1, 0, 0, 0, 69, 2, 2 };
static const double CopyShare = 0.25, ShaderShare = 0.05;   // (the shaders: the last twentieth)
// where in the long step 8 each of its parts begins, and how much of it that part is, in percent
static const struct { const char* line; int from, size; } Parts[] = { { "[inputs]", 0, 1 }, { "[port]", 1, 1 }, { "[firmware]", 2, 5 },
    { "[ppu]", 7, 13 }, { "[spu]", 20, 2 }, { "[jobs]", 22, 14 }, { "[compile]", 36, 64 } };
static const int LongStep = 8;
#else
// the same for tools/setup.sh's eight steps (the numbers of tools/inf2.py); it copies the game inside step 3
static const int Weight[] = { 0, 1, 7, 14, 0, 0, 1, 77, 0 };
static const double CopyShare = 0, ShaderShare = 0.05;
static const struct { const char* line; int from, size; } Parts[] = { { "[inputs]", 0, 0 }, { "[port]", 0, 0 }, { "[firmware]", 0, 2 },
    { "[ppu]", 2, 10 }, { "[spu]", 12, 1 }, { "[jobs]", 13, 8 }, { "[compile]", 21, 13 } };
// (compiling counts from 0 three times: the engine, then the game without a number of files, then its files)
static const int GameFrom = 34, GameSize = 25, FilesFrom = 59, FilesSize = 41;
static const int LongStep = 7;
#endif
static const int Steps10 = (int)(sizeof Weight / sizeof *Weight);

void Steps::Read()
{
    // (an ifstream shares the file with the script that is writing it)
    std::ifstream f(std::filesystem::u8path(root + "/work/setup.log"), std::ios::binary);
    if (!f) return;
    f.seekg((std::streamoff)log.size());
    std::stringstream more;
    more << f.rdbuf();
    std::string add = more.str();
    if (add.empty()) return;
    log += add;

    int pct = 0, n = 0, from = 0, size = 100, whole = -1;
    std::string nm, wh;
    tail.clear();
    needs.clear();
    std::istringstream in(log);
    for (std::string l; std::getline(in, l);)
    {
        while (!l.empty() && (l.back() == '\r' || l.back() == ' ')) l.pop_back();
        if (l.empty()) continue;
        size_t at = l.find_first_not_of(' ');
        std::string t = l.substr(at);
        if (Begins(t, "== exit ")) continue;
        tail.push_back(l);
        if (tail.size() > 40) tail.erase(tail.begin());
        if (Begins(l, "== FAILED: ")) why = l.substr(11);
        else if (Begins(l, "== ["))
        {
            size_t slash = l.find('/');
            int a = std::atoi(l.c_str() + 4), b = slash == std::string::npos ? 0 : std::atoi(l.c_str() + slash + 1);
            if (a > 0 && b > 0)
            {
                n = a; count = b; pct = 0; wh = ""; from = 0; size = 100;
                size_t p = l.find(']');
                nm = p + 2 < l.size() ? l.substr(p + 2) : "";
                if (size_t m = nm.rfind("   ("); m != std::string::npos) nm.resize(m);   // "(3 min so far)"
            }
        }
        else if (Begins(l, "== ") && !Begins(l, "== done"))
        {
            nm = l.substr(3); pct = 0; wh = "";
            if (Begins(nm, "Making your AppImage")) { packing = true; shaders = -1; }   // (the end of an update)
        }
        else if (Begins(t, "whole: ")) { whole = std::atoi(t.c_str() + 7); tail.pop_back(); }   // (window.sh: of all it does)
        else if (Begins(t, "progress: preparing the game's shaders, "))                          // (setup.sh: "12 of 345")
        {
            const size_t p = t.find(" of ");
            const int did = std::atoi(t.c_str() + 40), all = p == std::string::npos ? 0 : std::atoi(t.c_str() + p + 4);
            shaders = all > 0 ? (int)(100.0 * did / all) : 0;
            shaderWhat = all > 0 ? t.substr(40) : "";
        }
        else if (Begins(t, "progress: "))
        {
            pct = std::atoi(t.c_str() + 10);
            size_t p = t.find("% ");
#ifndef _WIN32
            if (from == GameFrom && t.find(" files, ") != std::string::npos) { from = FilesFrom; size = FilesSize; }
#endif
            wh = p != std::string::npos ? t.substr(p + 2) : "";
        }
        else if (n == LongStep && t[0] == '[')
        {
            for (const auto& p : Parts) if (t == p.line) { from = p.from; size = p.size; pct = 0; wh = ""; }
        }
#ifndef _WIN32
        else if (n == LongStep && Begins(t, "engine built: ")) { from = GameFrom; size = GameSize; pct = 0; }
#endif
        else if (Begins(t, "copy: "))
        {
            copy = std::atoi(t.c_str() + 6);
            size_t p = t.find("% ");
            copyWhat = p != std::string::npos ? t.substr(p + 2) : "";
        }
        else if (Begins(t, "shaders: "))
        {
            size_t p = t.find("% ");
            bool now = t[9] >= '0' && t[9] <= '9' && p != std::string::npos;
            shaders = now ? std::atoi(t.c_str() + 9) : -1;
            shaderWhat = now ? t.substr(p + 2) : "";
            if (shaderWhat == "0 of 0") shaderWhat = "";   // (not counted yet)
        }
        else if (Begins(t, "waiting: ")) wh = t.substr(9);
        else if (Begins(t, "again: ")) wh = "this step stood still, so it was started again by itself";   // (run_steps.ps1; its whole line is in the log)
        else if (Begins(t, "time: ")) time = t.substr(6);
        else if (Begins(t, "needs: disc-key")) needs = "disc-key";
        else if (Begins(t, "needs: rap")) { needs = "rap"; needId = t.size() > 11 ? t.substr(11) : ""; }
    }
    step = n; name = nm; what = wh;
    const double first = update ? 15 : 0;
    double x = first * pct / 100;
    if (n)
    {
        double done = 0;
        for (int i = 1; i < n && i < Steps10; i++) done += Weight[i];
        x = first + (100 - first) * (done + (n < Steps10 ? Weight[n] * (from + size * pct / 100.0) / 100.0 : 0)) / 100;
    }
    if (copy >= 0) x = (1 - CopyShare) * x + CopyShare * copy;
    x = shaders >= 0 ? 100 - ShaderShare * (100 - shaders) : (1 - ShaderShare) * x;
    if (whole >= 0) x = whole;
    part = std::max(part, std::min(1.0, x / 100));
}

bool Steps::Poll()
{
    if (!running) return false;
    size_t before = log.size();
    int code = 1;
    bool over = false;
#ifdef _WIN32
    over = Over((HANDLE)process, &code);   // first: what it wrote at its end is then in the log
#else
    over = Over(process, &code);
#endif
    Read();
    if (over)
    {
        ok = code == 0;
        running = false;
        Stop();
#ifdef _WIN32
        if (!ok && why.empty()) why = log.empty() ? "Windows PowerShell did not run the install script (tools\\run_steps.ps1). On a PC of a school or a company its "
                                                      "rules may forbid scripts. Otherwise unpack the zip again into a new folder and press Try again there." : "The script was closed before it was done. Press Try again: it goes on from there.";
#else
        if (!ok && why.empty()) why = "The script was closed before it was done. Press Try again: it goes on from there.";
#endif
    }
    return over || log.size() != before;
}

bool Play::Start(const std::string& root, std::string* why)
{
#ifdef _WIN32
    if (process) CloseHandle((HANDLE)process);
    process = RunScript(root, "play.ps1", "", why);
    running = process != nullptr;
#else
    process = RunScript(root, { "play" }, root + "/work/play-window.log", why);
    running = process != nullptr;
#endif
    return running;
}

bool Play::GameIsUp() const
{
#ifdef _WIN32
    return FindWindowW(L"SDL_app", L"inFAMOUS 2") != nullptr;
#else
    // (the name the system keeps of a program is at most 15 letters: this one is just that)
    std::error_code e;
    for (std::filesystem::directory_iterator i("/proc", e), end; !e && i != end; i.increment(e))
    {
        const std::string n = i->path().filename().string();
        if (n.empty() || n[0] < '0' || n[0] > '9') continue;
        std::ifstream f(i->path() / "comm");
        std::string name;
        if (std::getline(f, name) && name == "Infamous2Recomp") return true;
    }
    return false;
#endif
}

bool Play::Ended(int* code)
{
#ifdef _WIN32
    if (process && Over((HANDLE)process, code)) { CloseHandle((HANDLE)process); process = nullptr; running = false; return true; }
#else
    if (process && Over(process, code)) { process = nullptr; running = false; return true; }
#endif
    return false;
}
