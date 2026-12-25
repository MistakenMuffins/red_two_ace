-- EXTRAS (2026-12-03): a main menu row that opens a page of extras. Built-in tools and mods add their
-- pages here with extras.add (the Hangar, later the Ship Editor).
--
--   extras.add({ id = "hangar", text = "HANGAR", order = 30, on_select = function() ... end })
--   extras.add({ id = "my_page", text = "MY PAGE", go = "my_screen" })      -- (a menu.screen of the mod's own)
--   menu.extend("extras", { ... })  does the same as extras.add.
--
-- The page looks like Special Features: rows on its 3D backdrop, BACK at the bottom. A screen holds 9 rows
-- counting BACK, so with more than 8 entries a MORE row turns to the next page.
-- A level started from here comes back here when it is left (pause QUIT, level.exit, the award screen): the
-- engine remembers the menu page a level was opened from (nav.cpp), nothing to do here.
--
-- `extras` is made (empty) by lua_menu.cpp in the shared globals, so these functions are seen by every
-- built-in tool and mod; the menus load before them.

local ROWS = 8            -- rows for entries (the 9th is BACK)
local MAIN_ROW = 3        -- EXTRAS on the main menu: START, OPTIONS, then this (menus load before the mods)

local entries = {}        -- id -> entry
local page = 1

local function sorted()
    local list = {}
    for _, e in pairs(entries) do
        local shown = true
        if e.unlock then
            local ok, r = pcall(profile.unlocked, e.unlock)
            shown = ok and r
        end
        if shown and e.visible then
            local ok, r = pcall(e.visible)
            shown = ok and r and true or false
        end
        if shown then list[#list + 1] = e end
    end
    table.sort(list, function(a, b)
        if a.order ~= b.order then return a.order < b.order end
        return a.id < b.id
    end)
    return list
end

local function textOf(e)
    if type(e.text) == "function" then
        local ok, t = pcall(e.text)
        return ok and tostring(t) or "?"
    end
    return e.text
end

-- the rows on the page shown: entries, and MORE when there are more than ROWS
local function pageRows()
    local list = sorted()
    if #list <= ROWS then
        page = 1
        return list, 1
    end
    local per = ROWS - 1
    local pages = math.ceil(#list / per)
    if page > pages then page = 1 end
    local rows = {}
    for i = (page - 1) * per + 1, math.min(page * per, #list) do rows[#rows + 1] = list[i] end
    rows[#rows + 1] = "more"
    return rows, pages
end

local function rowAt(i)
    local rows = pageRows()
    return rows[i]
end

local function pick(i)
    local e = rowAt(i)
    if e == "more" then
        page = page + 1
        menu.refresh()
        return
    end
    if not e then return end
    if e.go then
        local ok, why = pcall(menu.open, e.go)
        if not ok then
            ok, why = pcall(menu.go, e.go)
            if not ok then print("extras: " .. e.id .. ": can't open \"" .. tostring(e.go) .. "\": " .. tostring(why)) end
        end
        return
    end
    local ok, why = pcall(e.on_select)
    if not ok then print("extras: " .. e.id .. ": " .. tostring(why)) end
end

-- ---- extras.* ---------------------------------------------------------------------------------------------
function extras.add(e)
    if type(e) ~= "table" then return false, "extras.add takes a table" end
    local text = e.text
    if text == nil and e.key then text = game.text(e.key) end
    if type(text) ~= "string" and type(text) ~= "function" then return false, "an entry needs text (or key)" end
    if type(e.on_select) ~= "function" and type(e.go) ~= "string" then return false, "an entry needs on_select or go" end
    local id = e.id
    if id == nil then id = type(text) == "string" and text:lower():gsub("[^%w]+", "_") or nil end
    if type(id) ~= "string" or id == "" then return false, "an entry needs an id" end
    if type(text) == "string" then text = text:upper() end
    entries[id] = {
        id = id, text = text, description = e.description, order = tonumber(e.order) or 100,
        on_select = e.on_select, go = e.go, visible = e.visible, unlock = e.unlock,
    }
    return true
end

function extras.remove(id)
    if entries[id] == nil then return false, "no entry \"" .. tostring(id) .. "\"" end
    entries[id] = nil
    return true
end

function extras.list()
    local out = {}
    for i, e in ipairs(sorted()) do
        out[i] = { id = e.id, text = textOf(e), description = e.description, order = e.order }
    end
    return out
end

function extras.open()
    page = 1
    menu.open("extras")
end

-- ---- the page ---------------------------------------------------------------------------------------------
local items = {}
for i = 1, ROWS do
    items[i] = {
        text = function()
            local e = rowAt(i)
            if e == "more" then return lang.get("MORE") end
            return e and textOf(e) or ""
        end,
        visible = function() return rowAt(i) ~= nil end,
        on_select = function() pick(i) end,
    }
end

menu.screen("extras", {
    title = lang.get("EXTRAS"),
    items = items,
    parent = "main",
    parent_row = MAIN_ROW,
    on_back = function() page = 1 end,
    labels = {
        { x = 25, y = 90, align = "left", scale = 0.5,  -- (under the rows: centred, the backdrop's droid hid "OF 2", 2026-12-11)
          text = function()
            local _, pages = pageRows()
            return pages > 1 and lang.get("PAGE_N_OF_M", page, pages) or ""
        end },
    },
})

-- (on the main menu only while it has something to show: no tool or mod added an entry, no EXTRAS)
menu.extend("main", {
    text = lang.get("EXTRAS"),
    visible = function() return #sorted() > 0 end,
    on_select = function() extras.open() end,
})
