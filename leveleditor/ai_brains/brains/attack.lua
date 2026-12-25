-- attack: strafing runs at a target: flies at it shooting, breaks off when close (or low), extends and climbs, turns
-- back for the next run. Picks the nearest enemy when it has none (or it is gone); with no enemy anywhere, circles.
-- opts: target ("player", a handle, { x, y, z }, { target = ai.target id }; default: the nearest enemy),
--       range (how far it looks for enemies, default 3000), fire_range (default 800), aim (degrees off the nose it
--       still shoots at, default 12), rate (shots a second, default 6), break_off (default 150), extend (seconds
--       flying away after a run, default 2.5), climb (height over the ground it climbs to when extending, default 250),
--       game_fire (default true: its own AI shoots too; false: only the runs' shots), evade (style while you aim at
--       it, default nil), speed (0: its cruise)
local M = { defaults = { range = 3000, fire_range = 800, aim = 12, rate = 6, break_off = 150, extend = 2.5, climb = 250,
                         game_fire = true } }

-- one think of runs at spec (used by defend and escort too): true, or false when the target is gone
function M.run(ctx, spec)
    local o, s = ctx.opts, ctx.self
    local a = ctx.mem.atk
    if not a or a.spec ~= spec then
        a = { spec = spec, phase = "run", t = 0 }
        ctx.mem.atk = a
    end
    local x, y, z = ctx.where(spec)
    if not x then
        ctx.fire(false)
        ctx.mem.atk = nil
        return false
    end
    -- lead it a little: where it will be when the shots get there (its speed from the last think)
    local vx, vy, vz = 0, 0, 0
    if a.px then vx, vy, vz = (x - a.px) / ctx.dt, (y - a.py) / ctx.dt, (z - a.pz) / ctx.dt end
    a.px, a.py, a.pz = x, y, z
    local dx, dy, dz = x - s.x, y - s.y, z - s.z
    local d = math.sqrt(dx * dx + dy * dy + dz * dz)
    local lead = math.min(d / 1000, 1.5)
    local ax, ay, az = x + vx * lead, y + vy * lead, z + vz * lead
    a.t = a.t + ctx.dt
    local low = s.ground and (s.y - s.ground < (o.min_alt or 60))
    if a.phase == "run" then
        local ex, ey, ez = ax - s.x, ay - s.y, az - s.z
        local el = math.sqrt(ex * ex + ey * ey + ez * ez)
        local facing = el > 1 and (s.nose_x * ex + s.nose_y * ey + s.nose_z * ez) / el or 0
        ctx.steer_to(ax, ay, az, true)
        ctx.fire(d < o.fire_range and facing > math.cos(math.rad(o.aim)), o.rate)
        if d < o.break_off or low then
            a.phase, a.t = "extend", 0
            ctx.fire(false)
        end
    else  -- extend: on past it and up, then round for the next run
        local fl = math.sqrt(s.nose_x * s.nose_x + s.nose_z * s.nose_z)
        local fx, fz = fl > 0.01 and s.nose_x / fl or 0, fl > 0.01 and s.nose_z / fl or 1
        local g = s.ground or (y - o.climb)
        ctx.steer_to(s.x + fx * 600, math.max(y, g) + o.climb, s.z + fz * 600)
        if a.t >= o.extend then a.phase, a.t = "run", 0 end
    end
    return true
end

function M.start(ctx)
    ctx.game_fire(ctx.opts.game_fire ~= false)
    if ctx.opts.evade then ctx.evade(ctx.opts.evade, { when = "aimed" }) end
end

function M.think(ctx)
    local m, o, s = ctx.mem, ctx.opts, ctx.self
    if not m.target then
        if o.target and ctx.where(o.target) then
            m.target = o.target
        elseif not o.target then
            local e = ctx.enemies(s.x, s.y, s.z, o.range)[1]
            m.target = e and e.spec
        end
    end
    if m.target and M.run(ctx, m.target) then return end
    m.target = nil
    if o.target and not ctx.where(o.target) then o.target = nil end  -- (its target is gone: the nearest enemy next)
    m.idle = m.idle or { x = s.x, y = s.y, z = s.z }
    ctx.circle(m.idle.x, m.idle.y, m.idle.z, 400)
end

function M.stop(ctx)
    ctx.fire(false)
    ctx.game_fire(true)
end

return M
