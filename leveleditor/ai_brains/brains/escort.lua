-- escort: flies beside a leader in formation and keeps its pace; goes after enemies that come near the leader
-- opts: leader ("player" (default) or a handle), side (right of it, default 60; negative: left), up (default 10),
--       back (behind it, default 60), engage (enemies this close to the leader, default 800; 0: never), leash
--       (default 1400), plus attack's fire_range / aim / rate / break_off / extend / climb
local M = { defaults = { leader = "player", side = 60, up = 10, back = 60, engage = 800, leash = 1400,
                         fire_range = 800, aim = 12, rate = 6, break_off = 150, extend = 2.5, climb = 250 } }

-- the leader's nose (unit, flat) from its facing (player: player.position yaw; a handle: world.facing)
local function heading(spec)
    local yaw
    if spec == "player" then
        local p = player.position()
        yaw = p and p.yaw
    elseif type(spec) == "number" then
        yaw = world.facing(spec)
    end
    if not yaw then return nil end
    local a = math.rad(yaw)
    return math.sin(a), math.cos(a)  -- (yaw 0 = +z, 90 = +x)
end

function M.think(ctx)
    local m, o, s = ctx.mem, ctx.opts, ctx.self
    local lx, ly, lz = ctx.where(o.leader)
    if not lx then ctx.straight() ctx.speed(0) return end
    if m.chase then
        local x, y, z = ctx.where(m.chase)
        local far = x and math.sqrt((x - lx) ^ 2 + (y - ly) ^ 2 + (z - lz) ^ 2) > o.leash
        if x and not far and ctx.attack(m.chase) then return end
        m.chase = nil
        ctx.fire(false)
    end
    if o.engage > 0 then
        local e = ctx.enemies(lx, ly, lz, o.engage)[1]
        if e then m.chase = e.spec ctx.attack(e.spec) return end
    end
    -- the leader's speed from how far it went since the last think
    local ls = 0
    if m.lx then ls = math.sqrt((lx - m.lx) ^ 2 + (ly - m.ly) ^ 2 + (lz - m.lz) ^ 2) / ctx.dt end
    m.lx, m.ly, m.lz = lx, ly, lz
    local fx, fz = heading(o.leader)
    if not fx then fx, fz = s.nose_x, s.nose_z end
    local rx, rz = fz, -fx  -- (its right)
    local sx, sy, sz = lx + rx * o.side - fx * o.back, ly + o.up, lz + rz * o.side - fz * o.back
    -- aim at a point well ahead of its slot along the leader's heading, so it lines up beside it
    ctx.steer_to(sx + fx * 300, sy, sz + fz * 300)
    -- pace: the leader's speed, plus a catch-up by how far behind (or ahead of) its slot it is
    local behind = (sx - s.x) * fx + (sz - s.z) * fz
    ctx.speed(math.max(40, math.min(ls + math.max(-60, math.min(behind * 0.8, 200)), 600)))
end

function M.stop(ctx) ctx.fire(false) ctx.speed(0) end

return M
