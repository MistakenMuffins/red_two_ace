// Mod settings: values a player changes for one mod in the launcher's MODS page (its "Mod settings"
// window), and the mod reads with config.get (lua_config.cpp). See API\LUA-API.md "Mod settings".
//
// The settings a mod has: a "settings" list in its mod.json, each entry one row of the window:
//   { "key": "targets", "label": "Attack targets", "type": "choice", "default": "any",
//     "choices": [ { "value": "any", "label": "Any enemy" }, { "value": "craft", "label": "Craft and walkers" } ],
//     "help": "What the mouse command may pick." }
//   type  bool    ON / OFF                       default true / false
//         choice  one of "choices" (a list of {value, label}, or of plain strings: the value is the label)
//         number  "min", "max", "step" (all numbers; "unit" a text after the value, "decimals" 0-3)
//         text    a line of text ("max_length", at most 256 characters)
//         heading a heading between rows (only "label")
//   key    letters, digits and "_" (at most 64), unique in the mod; heading has none
//   label  what the window shows (the key when missing); help: the footer text for the row
//   live   false: the mod only reads it when it loads (the row says "applies when the mods reload");
//          default true: config_changed tells the mod at once
// The texts are the mod's English; its text\<code>.lua translates them (label, help, choiceLabel, shown below):
//   SETTING_<key>, SETTING_<key>_HELP, SETTING_<key>_<choice value>, HEADING_<n> (n: 1-based, headings in mod.json order)
// At most kMaxSettings entries. An entry that makes no sense is left out and logged (session log tag
// "mods"), the rest still work; the window lists what was left out and why.
//
// The values: <user folder>\mod_settings\<mod folder>.json  {"version": 1, "values": {key: value}}.
// Only values different from the default are written; a value that no longer fits the entry (a choice
// that is gone, a number outside min/max after an update of the mod) is read as the default. The file is
// written at once on each change (.tmp + rename), read again when it changes on disk (a thread of its own looks
// once a second: reading a setting never waits for the disk after the first time).
//
// Threads: the menu's thread (launcher / F1 menu) and the game's (Lua) both call in; everything is
// behind one mutex. generation() counts every change, so the Lua side can tell mods what changed.
#pragma once
#include <nlohmann/json.hpp>

#include <cstdint>
#include <string>
#include <vector>

namespace rt::modconfig {

constexpr int kMaxSettings = 64;
constexpr size_t kMaxText = 256;

enum class Type { Bool, Choice, Number, Text, Heading };

struct Choice {
    nlohmann::json value;  // a string or a number
    std::string label;
};

struct Setting {
    Type type = Type::Bool;
    std::string key, label, help, unit;
    nlohmann::json def;            // the default (already valid for the entry)
    std::vector<Choice> choices;   // choice
    double min = 0, max = 1, step = 1;  // number
    int decimals = 0;              // number: digits after the point shown
    size_t maxLength = kMaxText;   // text
    bool live = true;
    int heading = 0;               // heading: its number among mod.json's headings (1-based: HEADING_<n>)
};

struct Schema {
    std::vector<Setting> settings;     // headings included, in mod.json's order
    std::vector<std::string> problems; // entries left out, and why
    int count() const;                 // settings that have a value (not headings)
};

// The settings of the mod in `dir` (its mod.json "settings"; read again when mod.json changes).
// `folder`: the mod's folder name (for log lines). Empty when it has none.
Schema schema(const std::string& dir, const std::string& folder);

// A value for the setting: the player's, else the default. Always valid for the entry.
nlohmann::json value(const std::string& folder, const Setting& s);
// Every setting's value (not headings) as {key: value}.
nlohmann::json values(const std::string& folder, const Schema& schema);
// Checks `v` against the entry and stores it (true), or says why not (false, `why`). The value the
// default is drops the saved one. Writes the file.
bool set(const std::string& folder, const Setting& s, const nlohmann::json& v, std::string* why = nullptr);
// Every value of the mod back to its default (the file goes).
void reset(const std::string& folder);
// The player has changed something of this mod's (a saved value is there).
bool changed(const std::string& folder);

// `v` made to fit the entry: the right type, a known choice, within min/max on a step, short enough
// text. False when it cannot be (the wrong type, an unknown choice).
bool fit(const Setting& s, nlohmann::json& v);
// The window's texts in the chosen language (lang::modText with the mod's folder `dir`, UTF-8): the
// mod's text\<code>.lua key, else mod.json's text.
std::string label(const std::string& dir, const Setting& s);  // SETTING_<key> (a heading: HEADING_<n>)
std::string help(const std::string& dir, const Setting& s);   // SETTING_<key>_HELP
std::string choiceLabel(const std::string& dir, const Setting& s, const Choice& c);  // SETTING_<key>_<value>
// A value as the window shows it ("ON", the choice's label, "2500 m", the text), in the chosen language.
std::string shown(const std::string& dir, const Setting& s, const nlohmann::json& v);

// +1 on every change (set / reset / the file changed on disk, noticed by value / values / poll).
uint64_t generation();
// Reads the files of these mods again when they changed on disk (the Lua side, once a second).
void poll(const std::vector<std::string>& folders);
// The file's path (UTF-8).
std::string fileOf(const std::string& folder);

}  // namespace rt::modconfig
