-- hold: circles its spot (where it was when it got the brain, or opts.at), like the editor's default AI
-- opts: at = { x, y, z } (default: where it is), radius (default 200), speed (0: its cruise)
local M = { defaults = { radius = 200 } }

function M.start(ctx)
    local s = ctx.self
    local at = ctx.opts.at
    ctx.mem.centre = at and { x = at.x, y = at.y or s.y, z = at.z } or { x = s.x, y = s.y, z = s.z }
end

function M.think(ctx)
    local c = ctx.mem.centre
    ctx.circle(c.x, c.y, c.z, ctx.opts.radius)
end

return M
