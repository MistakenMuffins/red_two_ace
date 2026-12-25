-- flee: runs from a threat as fast as it can, jinking while it is aimed at; slows to its cruise when far enough
-- opts: from ("player", a handle, a point; default: the nearest enemy), speed (running speed, default 220),
--       safe (far enough, default 3000), evade (style while aimed at, default "jink"; false: none), height (over the
--       ground, at least, default 150)
local M = { defaults = { speed = 220, safe = 3000, evade = "jink", height = 150 } }

function M.start(ctx)
    if ctx.opts.evade then ctx.evade(ctx.opts.evade, { when = "aimed" }) end
end

function M.think(ctx)
    local o, s = ctx.opts, ctx.self
    local from = o.from
    if not from then
        local e = ctx.enemies(s.x, s.y, s.z, o.safe * 2)[1]
        from = e and e.spec
    end
    local x, y, z = ctx.where(from)
    if not x then ctx.straight() return end
    local dx, dz = s.x - x, s.z - z
    local d = math.sqrt(dx * dx + dz * dz)
    if d < 1 then dx, dz, d = s.nose_x, s.nose_z, 1 end
    local safe = d > o.safe
    ctx.speed(safe and 0 or o.speed)
    local gy = s.ground and (s.ground + o.height) or s.y
    ctx.steer_to(s.x + dx / d * 800, math.max(s.y, gy), s.z + dz / d * 800)
end

function M.stop(ctx) ctx.evade(false) ctx.speed(0) end

return M
