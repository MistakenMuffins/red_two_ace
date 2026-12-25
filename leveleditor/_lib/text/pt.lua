-- leveleditor\_lib\text: the shared libraries' texts (require "core.x": the LOAD MISSION window, ...).
-- Every mod and tool looks here second, after its own text folder (lang.h). English is en.lua.
-- A key missing in another language shows in English. %1 %2 ... are filled in by the program.
return {
    NOT_LOADED = "NÃO CARREGADA: %1",
    NO_DESCRIPTION = "Sem descrição.",
    BY_AUTHOR = "Por %1",
    CONFIRM = "CONFIRMAR",
    NO_MISSIONS_SAVED = "NENHUMA MISSÃO SALVA AINDA",
    LOAD_MISSION = "CARREGAR MISSÃO",
    HINT_CHOOSE = "ESCOLHER",
    HINT_BACK = "VOLTAR",
    BACK = "VOLTAR",
}
