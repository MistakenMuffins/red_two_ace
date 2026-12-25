-- The Blank Test Level's mission script. mod.lua runs the function this returns when the level starts
-- (events "level_start"), with the level's table (id, name, craft, sky, start, ...).
return function(lv)
    print("blank level: started (" .. (lv.craft or "host craft") .. ")")
    local p = player.position()
    if p then
        print(string.format("blank level: player at x %.1f y %.1f z %.1f, yaw %.1f pitch %.1f", p.x, p.y, p.z, p.yaw, p.pitch))
    end
    -- Try the sky from here, for example (sky.list() names the ones there are):
    -- sky.set("none")
end
