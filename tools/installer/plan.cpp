// plan.cpp -- see plan.h.
#include "plan.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <cmath>
#include <filesystem>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace fs = std::filesystem;

// The same numbers as Get-SetupTime of tools/setup_common.ps1 (measured there; tests/setup compares them).
static const double FixedMinutes = 2, TranslateCoreMinutes = 5, CompileCoreMinutes = 28, Fastest = 0.8, Slowest = 1.6;
static const int NeedGb = 16, NeedAgainGb = 6;
static const int UpdateMb = 236, FirmwareMb = 197, ToolsMb = 110;

static int Cores()   // real ones, not threads
{
    int n = 0;
#ifdef _WIN32
    DWORD size = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &size);
    std::vector<unsigned char> b(size);
    if (size && GetLogicalProcessorInformationEx(RelationProcessorCore, (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)b.data(), &size))
        for (DWORD at = 0; at < size; at += ((PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)(b.data() + at))->Size) n++;
#endif
    return n > 0 ? n : std::max(1, SDL_GetNumLogicalCPUCores() / 2);
}

static bool Exists(const std::string& p) { std::error_code e; return fs::exists(fs::u8path(p), e); }

Plan MakePlan(const std::string& root, bool whole)
{
    Plan p;
    const int cores = Cores(), jobs = std::min(cores, std::max(1, SDL_GetSystemRAM() / 2048));
    const double t = FixedMinutes + TranslateCoreMinutes / cores + CompileCoreMinutes / jobs;
    const int from = std::max(3, (int)(t * Fastest)), to = (int)std::ceil(t * Slowest);
    const std::string on = " on this PC (" + std::to_string(cores) + (cores == 1 ? " core)" : " cores)");
    if (whole && Exists(root + "/work/port/.lift")) p.time = "2 to " + std::to_string(to) + " minutes" + on + ": only what changed is made again.";
    else p.time = "About " + std::to_string(from) + " to " + std::to_string(to) + " minutes" + on + ", once; a few more from a hard disk or with a slow internet connection.";

    const int need = whole ? NeedAgainGb : NeedGb;
    std::error_code e;
    const fs::space_info s = fs::space(fs::u8path(root), e);
    const int have = e ? -1 : (int)(s.available >> 30);
    p.full = have >= 0 && have < need;
    p.space = "About " + std::to_string(need) + " GB while it works" + (have < 0 ? "." : ", and " + std::to_string(have) + " GB are free here.");
    if (p.full) p.space += " Free some space first, or move this folder to another drive.";

    int sony = 0;
    bool update = false;
    for (fs::directory_iterator i(fs::u8path(root + "/game/dev_hdd0/game"), e), end; !e && i != end; i.increment(e))
        update = update || Exists((i->path() / "PARAM.SFO").u8string());
    if (!update) sony += UpdateMb;
    if (!Exists(root + "/game/dev_flash/sys/external/liblv2.sprx")) sony += FirmwareMb;
    if (sony) p.downloads = std::to_string(sony) + " MB from Sony (the game's update, the PS3's system files)";
    if (!Exists(root + "/tools/ps3tool.py")) p.downloads += std::string(sony ? ", one" : "One") + " small script from GitHub";
    if (!Exists(root + "/setup-files") && !Exists(root + "/tools-cache/slim/engine")) p.downloads += std::string(p.downloads.empty() ? "The" : ", the") + " port's tools from GitHub (" + std::to_string(ToolsMb) + " MB)";
    p.downloads += p.downloads.empty() ? "Nothing: it is all in this folder." : ".";
    return p;
}
