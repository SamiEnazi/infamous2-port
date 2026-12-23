-- Big landings: counts your air time, says when you beat your own record, and
-- gives XP for a long flight. Hold L3 and press Up to see the numbers.

local best, total, jumps = 0, 0, 0
local was_down = false

game.on("jumped", function()
  jumps = jumps + 1
end)

game.on("landed", function(e)
  total = total + e.air_time
  if e.air_time > best and e.air_time > 2 then
    best = e.air_time
    -- one XP for every second in the air, at most 30 for one flight
    local xp = math.min(30, math.floor(e.air_time))
    player.add_xp(xp)
    game.message(string.format("New record: %.1f s in the air, %d m down (+%d XP)", best, e.height // 100, xp), 3)
  end
end)

game.on("tick", function(dt)
  local down = pad.held("l3") and pad.held("up")
  if down and not was_down then
    game.message(string.format("%d jumps, %.0f s in the air, best %.1f s", jumps, total, best))
  end
  was_down = down
end)
