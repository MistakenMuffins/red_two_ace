-- patrol: flies round a route again and again
-- opts: points = { {x, y, z}, ... } or path = a spline path's name (path.points), loop (default true: back to the
--       first point; false: there and back), reach (how close counts as there, default 150), speed (0: its cruise).
--       No route: a square 1600 wide round where it is
local M = { defaults = { loop = true, reach = 150 } }

local function route(ctx)
    local o = ctx.opts
    if o.points and #o.points > 0 then return o.points end
    if o.path then
        local p = path.points(o.path)
        if p and #p > 0 then return p end
        log("ai brain patrol: no path called " .. tostring(o.path) .. ": a square round its spot")
    end
    local s, r = ctx.self, 800
    return { { x = s.x + r, y = s.y, z = s.z + r }, { x = s.x - r, y = s.y, z = s.z + r },
             { x = s.x - r, y = s.y, z = s.z - r }, { x = s.x + r, y = s.y, z = s.z - r } }
end

-- the nearest point first, then on along the route
function M.start(ctx)
    local m, s = ctx.mem, ctx.self
    m.route = route(ctx)
    m.i, m.dir = 1, 1
    local best = math.huge
    for k, p in ipairs(m.route) do
        local d = (p.x - s.x) ^ 2 + (p.z - s.z) ^ 2
        if d < best then best, m.i = d, k end
    end
end

function M.think(ctx)
    local m, s = ctx.mem, ctx.self
    local n = #m.route
    local p = m.route[m.i]
    local dx, dy, dz = p.x - s.x, p.y - s.y, p.z - s.z
    if dx * dx + dy * dy + dz * dz < ctx.opts.reach ^ 2 then
        if ctx.opts.loop or n == 1 then
            m.i = m.i % n + 1
        else
            if m.i + m.dir < 1 or m.i + m.dir > n then m.dir = -m.dir end
            m.i = m.i + m.dir
        end
        p = m.route[m.i]
    end
    ctx.steer_to(p.x, p.y, p.z)
end

return M
