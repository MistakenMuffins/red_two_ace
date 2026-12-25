-- leveleditor\_lib\text: the shared libraries' texts (require "core.x": the LOAD MISSION window, ...).
-- Every mod and tool looks here second, after its own text folder (lang.h). English is en.lua.
-- A key missing in another language shows in English. %1 %2 ... are filled in by the program.
return {
    NOT_LOADED = "NON CHARGÉE : %1",
    NO_DESCRIPTION = "Pas de description.",
    BY_AUTHOR = "Par %1",
    CONFIRM = "CONFIRMER",
    NO_MISSIONS_SAVED = "AUCUNE MISSION SAUVEGARDÉE",
    LOAD_MISSION = "CHARGER UNE MISSION",
    HINT_CHOOSE = "CHOISIR",
    HINT_BACK = "RETOUR",
    BACK = "RETOUR",
}
