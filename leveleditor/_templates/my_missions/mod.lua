-- My Missions: custom missions kept in this folder. A missions pack (mod.json "type": "missions"): it lives in
-- mods\my_missions, is always on and is not on the MODS pages; its missions show in the Custom Missions menus. Each
-- mission is a folder levels\<name>\ with its level.json (and its scripts and assets).
--
-- A mission's own script, when it has one: levels\<folder>\scripts\mission.lua, returning a function that runs when
-- the mission starts (as leveleditor\custom_levels\levels\blank). A downloaded missions pack (.r2mod) can use this
-- same mod.lua.

events.on("level_start", function(lv)
    if lv.mod ~= mod.name then return end
    local ok, run = pcall(require, "levels." .. lv.folder .. ".scripts.mission")
    if not ok then return end  -- (no script yet)
    if type(run) == "function" then run(lv) end
end)
