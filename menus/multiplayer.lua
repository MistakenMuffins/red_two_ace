-- MULTIPLAYER, online co-op's screen: the briefing room (as Custom Missions) with a window to host or join a game, and
-- the OPEN GAMES box with REFRESH on its right. Only in a build that has online co-op (tools\build_netdeps.ps1).
--
-- Pages: main (host, join with a code, options), code (type or pick a friend's code), link (a game is open or joined)
-- and confirm (before a game with a partner is left). A game stays open after this screen is left: the host then
-- starts a mission as usual, and the partner comes along: a joined player with a pilot leaves this screen by itself, on
-- to the host's SELECT MISSION (status.follow, coop.cpp).
--
-- The open games are listed when the screen opens and when REFRESH is chosen, never in between, so no row moves under
-- the highlight. The game's own title screen keeps the original pages (menu.go("multiplayer"), coop_menu.cpp).

local LETTERS = "ABCDEFGHJKMNPQRSTUVWXYZ23456789"  -- (a code has no I, L, O, 0 or 1)
local CODE_LENGTH = 6
local LIST_WAIT = 10  -- seconds without an answer: the service can't be reached

local page = nil      -- "main", "code", "link", "confirm"; nil: not shown
local note = nil      -- a line for the page (a wrong code)
local code = ""       -- the code being typed
local copied = false  -- the code was copied from this page
local rooms = nil     -- the open games shown; nil: none came yet
local waiting = nil   -- REFRESH: { heard = lists that had come, left = seconds }
local unreachable = false
local shown = nil     -- what the window shows, as text (signature)
local since = 0

local show

local function window_id(p) return p == "main" and "multiplayer" or "multiplayer_" .. p end

local function leave()
    ui.close(window_id(page))
    page = nil
    missions.leave()
end

local function go(p)
    page, note, copied = p, nil, false
    show()
end

local function refresh()
    local _, heard = multiplayer.get_rooms()
    waiting = { heard = heard, left = LIST_WAIT }
    unreachable = false
    multiplayer.refresh_rooms()
end

-- "Mission 3", what a host's game says of itself, as that mission's name in the player's language
local function about_text(about)
    local key = "MISSION_" .. (about:match("^Mission (%d+)$") or "")
    local name = lang.get(key)
    return name ~= key and name or string.upper(about)
end

local function status_text(st)
    local spectators = st.spectators and ("\n" .. lang.get("MP_SPECTATORS_ON")) or ""
    if st.linked then
        local ping = st.ping >= 0 and (" (" .. (st.ping + 5) // 10 * 10 .. " MS)") or ""
        return lang.get("MP_PARTNER_HERE", string.upper(st.partner), ping) .. "\n"
            .. lang.get(st.hosting and "MP_START_HOST" or "MP_START_JOINED") .. spectators
    end
    return string.upper(st.text) .. spectators
end

local function open_games(st)
    local status
    if waiting then status = lang.get("MP_LOOKING")
    elseif unreachable then status = lang.get("MP_UNREACHABLE")
    elseif not rooms or #rooms == 0 then status = lang.get("MP_NO_GAMES")
    else status = lang.get("MP_GAMES_FOUND", #rooms) end
    local items = { { text = lang.get("MP_REFRESH"), on_select = function() refresh() show() end } }
    for _, room in ipairs(rooms or {}) do
        items[#items + 1] = {
            text = room.name ~= "" and room.name or room.code,
            cells = {
                string.upper(room.name ~= "" and room.name or room.code),
                room.same_version and about_text(room.about) or lang.get("MP_OTHER_VERSION"),
                { text = room.players .. "/" .. room.max, align = "center" },
            },
            disabled = st.active or not room.same_version or room.players >= room.max,
            on_select = function()
                if multiplayer.join(room.code) then go("link") end
            end,
        }
    end
    return { side = "right", width = 520, title = lang.get("MP_OPEN_GAMES"), status = status, items = items }
end

local function add_letter(letter)
    if #code < CODE_LENGTH then code = code .. letter end
    note = nil
    show()
end

local function join_code()
    if multiplayer.join(code) then return go("link") end
    note = lang.get("MP_CODE_WRONG", CODE_LENGTH)
    show()
end

local pages = {}

function pages.main(st)
    local opt = multiplayer.get_options()
    local function toggle(name)
        return function()
            multiplayer.set_options({ [name] = not opt[name] })
            show()
        end
    end
    local status = lang.get(opt.listed and "MP_LISTED_ON" or "MP_LISTED_OFF") .. "\n"
        .. lang.get(opt.direct and "MP_DIRECT_ON" or "MP_DIRECT_OFF") .. "\n"
        .. lang.get(opt.spectators and "MP_SPECTATORS_ON" or "MP_SPECTATORS_OFF")
    if st.failed then status = string.upper(st.text) .. "\n" .. status end
    return {
        status = status,
        columns = 1,
        width = 420,
        items = {
            { text = lang.get("MP_HOST"), on_select = function() multiplayer.host() go("link") end },
            { text = lang.get("MP_JOIN_CODE"), on_select = function() code = "" go("code") end },
            { text = lang.get("MP_LIST_MY_GAME"), check = opt.listed, on_select = toggle("listed") },
            { text = lang.get("MP_DIRECT"), check = opt.direct, on_select = toggle("direct") },
            { text = lang.get("MP_SPECTATORS"), check = opt.spectators, on_select = toggle("spectators") },
            { text = lang.get("BACK"), cancel = true },
        },
        list = open_games(st),
        on_cancel = leave,
    }
end

function pages.code()
    local items = {}
    for letter in LETTERS:gmatch(".") do
        items[#items + 1] = { text = letter, on_select = function() add_letter(letter) end }
    end
    return {
        status = note or lang.get("MP_CODE_HELP"),
        columns = 6,
        width = 64,
        items = items,
        list = {
            side = "right",
            width = 460,
            title = lang.get("MP_JOIN_CODE"),
            items = {
                { text = lang.get("MP_CODE"), field = code, max = 12, placeholder = lang.get("MP_CODE_TYPE"),
                  on_change = function(s)
                      code = s:upper():gsub("[^A-Z0-9]", ""):sub(1, CODE_LENGTH)
                      note = nil
                      show()
                  end },
                { text = lang.get("MP_ERASE"), on_select = function() code = code:sub(1, -2) note = nil show() end },
                { text = lang.get("MP_JOIN"), on_select = join_code },
                { text = lang.get("BACK"), on_select = function() go("main") end },
            },
        },
        on_cancel = function() go("main") end,
    }
end

function pages.link(st)
    local items = {}
    if st.hosting then
        items[1] = {
            text = st.code ~= "" and lang.get(copied and "MP_CODE_COPIED" or "MP_CODE_COPY", st.code) or lang.get("MP_CODE_WAIT"),
            disabled = st.code == "",
            on_select = function() copied = multiplayer.copy_code() show() end,
        }
    end
    items[#items + 1] = { text = lang.get("BACK"), on_select = leave }
    items[#items + 1] = {
        text = lang.get(st.hosting and "MP_CLOSE_GAME" or "MP_LEAVE_GAME"),
        on_select = function()
            if multiplayer.get_status().linked then return go("confirm") end
            multiplayer.close()
            go("main")
        end,
    }
    return { status = status_text(st), columns = 1, width = 420, items = items, list = open_games(st), on_cancel = leave }
end

function pages.confirm(st)
    return {
        status = lang.get("MP_CONFIRM_LEAVE", string.upper(st.partner)),
        columns = 1,
        width = 420,
        items = {
            { text = lang.get("BACK"), on_select = function() go("link") end },
            { text = lang.get(st.hosting and "MP_CLOSE_GAME" or "MP_LEAVE_GAME"), on_select = function()
                multiplayer.close()
                go("main")
            end },
        },
        on_cancel = function() go("link") end,
    }
end

-- everything the window shows that can change by itself
local function signature(st)
    return table.concat({ page, status_text(st), st.code, tostring(st.active), tostring(st.failed),
        tostring(st.hosting), tostring(waiting ~= nil), tostring(unreachable) }, "|")
end

show = function()
    local st = multiplayer.get_status()
    if st.active and (page == "main" or page == "code") then page = "link" end
    if not st.active and (page == "link" or page == "confirm") then page = "main" end
    shown = signature(st)
    local def = pages[page](st)
    def.title = lang.get("MULTIPLAYER")
    def.title_top = true
    def.anchor = "center"
    def.style = "hologram"
    def.size = 1.3
    def.hint = { select = lang.get("HINT_SELECT"), back = lang.get("HINT_BACK") }
    ui.window(window_id(page), def)
end

events.on("update", function(dt)
    if not page then return end
    if not missions.in_room() then
        page = nil
        return
    end
    if multiplayer.get_status().follow then return leave() end
    if waiting then
        waiting.left = waiting.left - dt
        local list, heard = multiplayer.get_rooms()
        if heard ~= waiting.heard then
            rooms, waiting = list, nil
        elseif waiting.left <= 0 then
            waiting, unreachable = nil, true
        end
    end
    since = since + dt
    if since < 0.25 or ui.typing() then return end
    since = 0
    if signature(multiplayer.get_status()) ~= shown then show() end
end)

menu.extend("main", {
    text = "CO-OP",  -- (the same in every language)
    order = 1000,  -- (under every other row)
    visible = function() return menu.is_multiplayer() end,
    on_select = function()
        local ok, why = missions.open_room(function()
            rooms = nil
            refresh()
            go("main")
        end, "multiplayer")
        if not ok then print("multiplayer: missions.open_room failed: " .. tostring(why)) end
    end,
})
