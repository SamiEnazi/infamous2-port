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
#endif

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

bool Steps::Install(const std::string& r, const std::string& game, const std::string& key)
{
    root = r; update = false;
    std::string a = " -Do install";
    if (!game.empty()) a += " -Game" + Arg(game);
    if (!key.empty()) a += " -Key" + Arg(key);
    return Start(a);
}

bool Steps::Update(const std::string& r) { root = r; update = true; return Start(" -Do update"); }

bool Steps::Start(const std::string& args)
{
    Stop();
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
    (void)args;
    why = "On Linux use \"Install inFAMOUS 2\" (setup.sh).";
    return false;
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
    const std::string name = script.substr(0, script.rfind('.')) + "-lines.txt";
    file = root + "/work/" + name;
    std::filesystem::remove(std::filesystem::u8path(file), e);   // not the last run's
    if (!std::filesystem::exists(std::filesystem::u8path(root + "/tools/" + script), e)) return false;
#ifdef _WIN32
    std::string line, why;
    for (const std::string& a : args) line += Arg(a);
    line += " -Out" + Arg(root + "\\work\\" + name);
    HANDLE p = RunScript(root, script, line, &why);
    if (!p) return false;
    process = p;
    job = Group(p);
    running = true;
#else
    (void)args;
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
#endif
    std::ifstream f(std::filesystem::u8path(file), std::ios::binary);
    std::string now((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    const bool changed = now.size() != text.size();
    if (changed) text = now;
    if (over)
    {
        const size_t at = text.rfind("== exit ");
        code = at == std::string::npos ? -1 : std::atoi(text.c_str() + at + 8);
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

bool StartLauncher(const std::string& root)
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
    (void)root;
    return false;
#endif
}

void Steps::SkipShaders() { std::ofstream(std::filesystem::u8path(root + "/work/skip-shaders")) << ""; }

// how much of the whole each of the build's steps is, in percent, and the copy that goes on beside them (as tools/setup.ps1)
static const int Weight[] = { 0, 1, 8, 17, 1, 0, 0, 0, 69, 2, 2 };
static const double CopyShare = 0.25, ShaderShare = 0.05;   // (the shaders: the last twentieth)
// where in the long step 8 each of its parts begins, and how much of it that part is, in percent
static const struct { const char* line; int from, size; } Parts[] = { { "[inputs]", 0, 1 }, { "[port]", 1, 1 }, { "[firmware]", 2, 5 },
    { "[ppu]", 7, 13 }, { "[spu]", 20, 2 }, { "[jobs]", 22, 14 }, { "[compile]", 36, 64 } };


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

    int pct = 0, n = 0, from = 0, size = 100;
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
        else if (Begins(l, "== ") && !Begins(l, "== done")) { nm = l.substr(3); pct = 0; wh = ""; }
        else if (Begins(t, "progress: "))
        {
            pct = std::atoi(t.c_str() + 10);
            size_t p = t.find("% ");
            wh = p != std::string::npos ? t.substr(p + 2) : "";
        }
        else if (n == 8 && t[0] == '[')
        {
            for (const auto& p : Parts) if (t == p.line) { from = p.from; size = p.size; pct = 0; wh = ""; }
        }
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
        for (int i = 1; i < n && i < 11; i++) done += Weight[i];
        x = first + (100 - first) * (done + (n < 11 ? Weight[n] * (from + size * pct / 100.0) / 100.0 : 0)) / 100;
    }
    if (copy >= 0) x = (1 - CopyShare) * x + CopyShare * copy;
    x = shaders >= 0 ? 100 - ShaderShare * (100 - shaders) : (1 - ShaderShare) * x;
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
#endif
    Read();
    if (over)
    {
        ok = code == 0;
        running = false;
        Stop();
        if (!ok && why.empty()) why = log.empty() ? "Windows PowerShell did not run the install script (tools\\run_steps.ps1). On a PC of a school or a company its "
                                                      "rules may forbid scripts. Otherwise unpack the zip again into a new folder and press Try again there." : "The script was closed before it was done. Press Try again: it goes on from there.";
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
    (void)root;
    *why = "On Linux start the game with \"Play inFAMOUS 2\".";
#endif
    return running;
}

bool Play::GameIsUp() const
{
#ifdef _WIN32
    return FindWindowW(L"SDL_app", L"inFAMOUS 2") != nullptr;
#else
    return false;
#endif
}

bool Play::Ended(int* code)
{
#ifdef _WIN32
    if (process && Over((HANDLE)process, code)) { CloseHandle((HANDLE)process); process = nullptr; running = false; return true; }
#else
    (void)code;
#endif
    return false;
}
