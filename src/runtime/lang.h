// One language for the whole game (2026-12-11: "all text menus need to adhere to multi-language support").
//
// settings.ini language=<code> (F1 GAME > Language, the in-game OPTIONS > LANGUAGE row, lang.set from Lua).
// Texts live in text\<code>.lua files, a Lua table of key = "text" (data only, never run):
//   return {
//       EXTRAS = "EXTRAS",
//       ["PAGE_N_OF_M"] = "PAGE %1 OF %2",     -- %1 %2 ...: filled in by the lookup's extra arguments
//   }
//   - each mod's own folder: mods\<mod>\text\<code>.lua (also leveleditor\<tool>\text); Lua: lang.get
//   - the shared Lua libraries (require "core.x"): leveleditor\_lib\text\<code>.lua, every mod's second place
//   - the game's own screens and the engine's texts: menus\text\<code>.lua next to red_two.exe
//     (it may also give the game's own text keys, FrntEnd_..., which the disc has only in English)
// English (en.lua) is the base: no player-visible text is written in the exe or in a mod's Lua. A key missing in
// the chosen language falls back to English, then to the key itself (and the log names it once).
// A mod's mod.json texts (name, description, settings) are its English; text\<code>.lua translates them by
// MOD_NAME, MOD_DESCRIPTION, SETTING_<key>, SETTING_<key>_HELP, SETTING_<key>_<choice value>, HEADING_<n>.
// Changing the language reloads Lua (as Ctrl+R) so every screen and mod is built again in it.
#pragma once
#include <filesystem>
#include <string>
#include <vector>

#include <sol/forward.hpp>

namespace rt::lang {

struct Language {
    const char* code;  // "en", "es", ...
    const char* name;  // in its own language: "ENGLISH", "ESPAÑOL", ...
};
const std::vector<Language>& languages();

// the chosen language's code (settings.ini language, "en" when unknown)
std::string code();
// chooses a language: saved to settings.ini, the text caches dropped and Lua reloaded; false if unknown
bool set(const std::string& code);

// `key` in <dir>\text\<code>.lua (else en.lua); "" when neither has it
std::string find(const std::filesystem::path& dir, const std::string& key);
// the whole lookup: find, else in the shared libraries' leveleditor\_lib\text, else the key (logged once);
// %1 %2 ... replaced by args
std::string lookup(const std::filesystem::path& dir, const std::string& key, const std::vector<std::string>& args = {});
// the engine's own texts (menus\text): text("HINT_SELECT"), text("BACK_TO", {name})
std::string text(const std::string& key, const std::vector<std::string>& args = {});
// the menus\text key `key`, else `base` (a name made by the program, such as a mod screen's own title)
std::string textOr(const std::string& key, const std::string& base);
// a mod's mod.json text `base` in the chosen language: `key` in the mod's <dir>\text (MOD_NAME, SETTING_<key>, ...),
// else `base` as mod.json has it
std::string modText(const std::string& dir, const std::string& key, const std::string& base);
// the game's own text key `key` (FrntEnd_...) given in menus\text for this language (not English): "" if not
std::string gameKey(const std::string& key);

// UTF-8 to what the game's menu font can show: accented Latin letters lose their accent (É -> E, ß -> SS,
// ñ -> n), anything else outside ASCII becomes '?'
std::string fold(const std::string& utf8);

// the global lang table (lang.code, lang.set, lang.list, lang.get: the engine's texts, for code with no folder)
void bind(sol::state& lua);
// a mod's own lang table (lang.get from its folder's text\<code>.lua, the rest as the global one)
sol::table forFolder(sol::state& lua, const std::filesystem::path& dir);

}  // namespace rt::lang
