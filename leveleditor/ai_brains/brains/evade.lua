-- evade: the target in a chase (the example: it runs along a path and dodges your shots). Flies its route (as
-- patrol), or straight, and dodges.
-- opts: points / path / loop / reach (as patrol; none: straight and level), style ("jink", "roll", "both"; default
--       "both"), when ("aimed": while you aim at it (default), "always"), size, pace (ai.evade), speed
local patrol = require("brains.patrol")
local M = { defaults = { style = "both", when = "aimed", loop = true, reach = 150 } }

function M.start(ctx)
    local o = ctx.opts
    ctx.evade(o.style, { when = o.when, size = o.size, pace = o.pace })
    ctx.mem.route = (o.points or o.path) and true or nil
    if ctx.mem.route then patrol.start(ctx) end
end

function M.think(ctx)
    if ctx.mem.route then patrol.think(ctx) else ctx.straight() end
end

function M.stop(ctx) ctx.evade(false) end

return M
