-- leveleditor\_lib\text: the shared libraries' texts (require "core.x": the LOAD MISSION window, ...).
-- Every mod and tool looks here second, after its own text folder (lang.h). English is en.lua.
-- A key missing in another language shows in English. %1 %2 ... are filled in by the program.
return {
    NOT_LOADED = "NO CARGADA: %1",
    NO_DESCRIPTION = "Sin descripción.",
    BY_AUTHOR = "Por %1",
    CONFIRM = "CONFIRMAR",
    NO_MISSIONS_SAVED = "AÚN NO HAY MISIONES GUARDADAS",
    LOAD_MISSION = "CARGAR MISIÓN",
    HINT_CHOOSE = "ELEGIR",
    HINT_BACK = "ATRÁS",
    BACK = "ATRÁS",
}
