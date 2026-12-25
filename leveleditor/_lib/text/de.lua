-- leveleditor\_lib\text: the shared libraries' texts (require "core.x": the LOAD MISSION window, ...).
-- Every mod and tool looks here second, after its own text folder (lang.h). English is en.lua.
-- A key missing in another language shows in English. %1 %2 ... are filled in by the program.
return {
    NOT_LOADED = "NICHT GELADEN: %1",
    NO_DESCRIPTION = "Keine Beschreibung.",
    BY_AUTHOR = "Von %1",
    CONFIRM = "BESTÄTIGEN",
    NO_MISSIONS_SAVED = "NOCH KEINE MISSIONEN GESPEICHERT",
    LOAD_MISSION = "MISSION LADEN",
    HINT_CHOOSE = "WÄHLEN",
    HINT_BACK = "ZURÜCK",
    BACK = "ZURÜCK",
}
