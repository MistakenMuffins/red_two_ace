-- defend: circles what it guards and goes after enemies that come near it; back to the circle when they are gone or
-- the chase strays past the leash
-- opts: anchor ("player", a handle, { x, y, z }; default: where it is), radius (circle, default 300), height (over the
--       anchor, default 80), engage (enemies this close to the anchor, default 1000), leash (gives up a chase this far
--       from the anchor, default 1800), plus attack's fire_range / aim / rate / break_off / extend / climb, speed
local M = { defaults = { radius = 300, height = 80, engage = 1000, leash = 1800,
                         fire_range = 800, aim = 12, rate = 6, break_off = 150, extend = 2.5, climb = 250 } }

function M.start(ctx)
    local s = ctx.self
    if not ctx.opts.anchor then ctx.mem.anchor = { x = s.x, y = s.y - ctx.opts.height, z = s.z } end
end

function M.think(ctx)
    local m, o = ctx.mem, ctx.opts
    local ax, ay, az = ctx.where(m.anchor or o.anchor)
    if not ax then  -- (what it guarded is gone: it holds where it is)
        local s = ctx.self
        m.anchor = { x = s.x, y = s.y - o.height, z = s.z }
        log("ai brain defend: its anchor is gone, it holds where it is")
        ax, ay, az = m.anchor.x, m.anchor.y, m.anchor.z
    end
    if m.chase then
        local x, y, z = ctx.where(m.chase)
        local far = x and math.sqrt((x - ax) ^ 2 + (y - ay) ^ 2 + (z - az) ^ 2) > o.leash
        if x and not far and ctx.attack(m.chase) then return end
        m.chase = nil
        ctx.fire(false)
    end
    local e = ctx.enemies(ax, ay, az, o.engage)[1]
    if e then
        m.chase = e.spec
        ctx.attack(e.spec)
        return
    end
    ctx.circle(ax, ay + o.height, az, o.radius)
end

function M.stop(ctx) ctx.fire(false) end

return M
