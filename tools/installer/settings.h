// settings.h -- the launcher's settings: the F2 menu's own table (tools/setup_exe/settings_table.json, carried inside)
// on the port's settings.ini. The same rules as the game's menu and as Setup.exe's launcher (LauncherSettings.cs).
#pragma once
#include <map>
#include <string>
#include <utility>
#include <vector>

typedef std::vector<std::pair<std::string, std::string>> Writes;   // settings.ini key, value

struct SettingRow
{
    enum Kind { Choice, Toggle, Slider, Reset, OpenMods, OpenUpdate, InGame, Heading } kind = InGame;
    std::string key, label, hint;
    std::vector<std::string> ini;
    std::vector<std::pair<std::string, Writes>> choices;
    Writes on, off, writes;
    std::map<std::string, std::string> defaults;
    double min = 0, max = 100, step = 1, scale = 1;
    bool whole = true, preset = false;
};

struct SettingPage { std::string name; std::vector<std::string> rows; };   // keys of rows; "#Advanced" is a heading

struct Settings
{
    std::vector<SettingPage> pages;

    bool Load(const std::string& root);          // the table, the disc's languages, settings.ini
    void Reread();                               // settings.ini again (the game may have changed it)
    const SettingRow* Row(const std::string& key) const;

    std::string Value(const SettingRow& r) const;   // what the row shows
    std::string Help(const SettingRow& r) const;
    bool Dim(const SettingRow& r) const;            // not used now (another setting is off)
    void Step(const SettingRow& r, int dir);        // the next (+1) or previous (-1) value, saved at once
    void ResetPage(const SettingPage& p);

    std::string Get(const std::string& key) const;  // a line of settings.ini; "" when there is none
    bool On(const std::string& key, bool def) const;
    void Set(const std::string& key, const std::string& value);
    bool saved = true;                              // false: settings.ini could not be written

private:
    std::string root;
    std::map<std::string, SettingRow> rows;
    std::vector<std::string> order;
    std::vector<std::string> lines;                 // settings.ini as it is
    std::string presetIni = "PS3_QUALITY_PRESET", presetCustom = "custom";
    std::vector<std::string> levels;
    std::map<std::string, std::map<std::string, Writes>> presetRows;   // row, level -> its lines ("label" too)

    bool Has(const std::string& key) const;
    std::string Current(const SettingRow& r, const std::string& key) const;
    bool Matches(const SettingRow& r, const Writes& w) const;
    bool PresetMatches(const std::string& level) const;
    int Level() const;
    int Index(const SettingRow& r) const;
    void Put(const std::string& key, const std::string& value);
    void Put(const Writes& w);
    void Save();
    void FillDynamic(SettingRow& r);
};
