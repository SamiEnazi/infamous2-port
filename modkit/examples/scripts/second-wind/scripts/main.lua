-- Second wind: an enemy you defeat gives a little health and energy back,
-- and once a minute a deadly beating is stopped at 20% of your health.
--
-- The mod's options (modular.json) are read with game.option: they are rows on
-- the mod's page in F2 > Mods, and a change there works at once.

local HEAL_PART   = 0.08    -- of your most health, for each enemy
local ENERGY_PART = 0.10
local SAVE_AT     = 0.20    -- second wind below this part of your health
local SAVE_EVERY  = 60      -- seconds

local last_save = -SAVE_EVERY

game.on("defeated", function(e)
  if not e.by_player or e.civilian then return end
  local hp, hp_max = player.health()
  local en, en_max = player.energy()
  player.set_health(hp + hp_max * HEAL_PART)
  player.set_energy(en + en_max * ENERGY_PART)
end)

game.on("damaged", function(e)
  if game.option("second_wind") == false then return end
  local _, hp_max = player.health()
  -- e.health is what the hit left; at 0 it is too late, Cole is down
  if e.health > 0 and e.health < hp_max * SAVE_AT and game.time() - last_save >= SAVE_EVERY then
    last_save = game.time()
    player.set_health(hp_max * 0.6)
    game.message("Second wind!")
  end
end)

game.on("spawned", function(e)
  if e.respawn then last_save = -SAVE_EVERY end   -- a new life: ready again
end)
