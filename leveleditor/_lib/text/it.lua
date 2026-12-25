-- leveleditor\_lib\text: the shared libraries' texts (require "core.x": the LOAD MISSION window, ...).
-- Every mod and tool looks here second, after its own text folder (lang.h). English is en.lua.
-- A key missing in another language shows in English. %1 %2 ... are filled in by the program.
return {
    NOT_LOADED = "NON CARICATA: %1",
    NO_DESCRIPTION = "Nessuna descrizione.",
    BY_AUTHOR = "Di %1",
    CONFIRM = "CONFERMA",
    NO_MISSIONS_SAVED = "NESSUNA MISSIONE SALVATA",
    LOAD_MISSION = "CARICA MISSIONE",
    HINT_CHOOSE = "SCEGLI",
    HINT_BACK = "INDIETRO",
    BACK = "INDIETRO",
}
