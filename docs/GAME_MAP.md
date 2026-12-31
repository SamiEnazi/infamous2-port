# Game map

The part of inFAMOUS 2 that modders and developers can use: where the player, characters, damage, powers,
karma, missions, the world, the camera and the rest live in memory, and which functions do the work.

**Version: EBOOT v1.04 (BCES01143) only.** In other versions and regions the addresses differ.

The same data for programs: [`modkit/map/game_map.json`](../modkit/map/game_map.json). Edit that file, then run
`python modkit/map/make_doc.py` to write this page again.

## How to read it

- The names are ours. Nothing here is copied from the game: no code, no text.
- Numbers in the game's memory are big-endian. `f32` is a float, `s32`/`u32` whole numbers, `u8` a byte, `ptr` the
  address of something else, `vec4` four floats (x, y, z up, one spare), `id` the number of a name or a text.
- A field is an offset from the start of its object: the player's health is at `[0x00A6E9E4] + 0x7F0`.
- Arguments: `r3`, `r4`... are whole numbers or addresses, `f1`, `f2`... floats, `v2` a vector. `->` means "points to".
- **Hook** = the port can already run your code at this function (it is in `cheats/hooks.txt`). To hook another
  one, add its address there and build the game module again.
- Check a pointer for 0 before you use it, and call the game's functions only from the game's own thread.

**Where the objects come from**

| Object | How to get it |
|---|---|
| Cole | `[0x00A6E9E4]`; he is also a Character and an Object |
| GunSkill, JumpSkill | `FindSkill([Cole + 0x378], 406)` and `FindSkill([Cole + 0x378], 408)` |
| Character, NPC | the arguments of events, or r3 in a hook on `SetHealth` and the like |
| Damage | r4 in a hook on `TakeDamage`, or the argument of events 11, 12, 29, 87, 90, 91 |
| Progress | it is at `0x00A64E20` |
| Mission | `[0x00B0328C]`, or the argument of events 52 to 59 |
| Sky, SkySettings | at `0x00B33860`, and `[0x00B33860]` |
| TextBox | `[0x00B30DC0]` for hints, `[0x00B30DC8]` for the goal |
| FreeCamera, AimCamera | r3 in a hook on their frame functions; `+0x108` of both is the Camera |
| Pad | at `0x00A73130` |
| MapDisplay, power grid, brain skill | no fixed way known yet; events 83 to 85 give you a power grid |

**Proof**

- *verified* = we are sure what it is. *likely* = it fits, but a part of it is still a guess.
- *code* = we read the code that uses it. *tables* = the game's own script tables point at this address or offset for
  this purpose. *game* = the port uses it in the running game.

255 entries: 247 verified, 8 likely. Also 110 events, the powers, the character kinds and the main classes.

## Player (Cole)

| Where | Type | Name | What it is | Proof |
|---|---|---|---|---|
| `0x00A6E9E4` | ptr | PlayerPointer | the player's character; 0 while no world is loaded | verified: game, tables |
| Cole `+0x3C0` | ptr | GroundObject | the object he stands on; 0 in the air | verified: tables |
| Cole `+0x480` | ptr | LastGroundObject | the object he stood on before | verified: tables |
| Cole `+0x378` | ptr | Skills | his skill manager: the parts that shoot, jump, climb and so on | verified: code |
| Cole `+0x1F28` | f32 | PoweredState | how much mains power reaches him | verified: tables |
| Cole `+0x1F2C` | u8 | IsPowered | 1 = he is in an area with mains power | verified: tables |
| Cole `+0x1F2D` | u8 | Incapacitated | 1 = the game has taken his actions away | verified: tables |
| Cole `+0x1F2E` | u8 | ReticleAllowed | 1 = he may aim | verified: tables |
| Cole `+0x1F2F` | u8 | JumpAllowed | 1 = he may jump; missions switch these "allowed" bytes, so put back what you change | verified: tables |
| Cole `+0x1F30` | u8 | GapJumpAllowed | 1 = the assisted jump over gaps may start | verified: tables |
| Cole `+0x1F31` | u8 | DropAllowed | 1 = he may let go of what he hangs on | verified: tables |
| Cole `+0x1F32` | u8 | DodgeAllowed | 1 = he may dodge | verified: tables |
| Cole `+0x1F33` | u8 | ClimbAllowed | 1 = he may climb and catch ledges | verified: tables |
| Cole `+0x1F35` | u8 | RadarPulseAllowed | 1 = the radar pulse works | verified: tables |
| Cole `+0x1F36` | u8 | PauseAllowed | 1 = the pause menu may open | verified: tables |
| Cole `+0x1F37` | u8 | PowerMenuAllowed | 1 = the quick power menu may open | verified: tables |
| Cole `+0x1F38` | u8 | MeleeAllowed | 1 = he may hit | verified: tables |
| Cole `+0x1F39` | u8 | ForcedStrafe | 1 = he always walks facing the aim | verified: tables |
| Cole `+0x1F3A` | u8 | ForcedAim | 1 = he always aims | verified: tables |
| Cole `+0x1F68` | f32 | Energy | his electric energy now | verified: game, tables |
| Cole `+0x1F6C` | f32 | BaseMaxEnergy | the most energy before the battery upgrades | verified: code |
| Cole `+0x1F70` | f32 | MaxEnergy | the most energy with the upgrades | verified: game, tables |
| Cole `+0x2578` | s32 | MaxIonicCharges | how many ionic charges he can hold | verified: tables |
| Cole `+0x1F48` | s32 | MeleeCombo | the melee meter, in hits | verified: tables |
| Cole `+0x1F4C` | f32 | MeleeComboTimeout | when the melee meter runs out | verified: tables |
| GunSkill `+0x724` | s32 | PlayerState | his state now; see SetPlayerState | verified: code |
| GunSkill `+0x914` | s32 | AttackNumber | the number of the running attack; the same number = the same shot or swing | verified: code |

| Function | Name | Arguments | Gives back | What it does | Hook | Proof |
|---|---|---|---|---|---|---|
| `0x0030EFF0` | FindSkill | r3 skill manager, r4 class id | r3 = the skill or 0 | a part of a character by class id: 406 = the player's gun skill, 408 = the jump skill | yes | verified: code |
| `0x001578F8` | PlayerUpdate | r3 Cole |  | his update, once a frame: a good place for "every frame" work | yes | verified: game |
| `0x00177BD4` | SetPlayerState | r3 gun skill, r4 state |  | the only way into his states: 7 in the air, 11 and 15 melee, 17 dead, 4 and 21 cover, 28 reset |  | verified: code |
| `0x00158678` | KillPlayer | r3 Cole, r4 cause |  | kills him at once |  | verified: tables |
| `0x00158314` | DropPlayer | r3 Cole |  | makes him let go and fall |  | verified: tables |
| `0x00157424` | SetAmpDrawn | r3 Cole, r4 1/0 |  | takes the melee weapon out or puts it away |  | verified: tables |
| `0x00157064` | IsAmpDrawn | r3 Cole | r3 = 0/1 | is the melee weapon out |  | verified: tables |
| `0x001586CC` | IsInCover | r3 Cole | r3 = 0/1 | is he in cover |  | verified: tables |
| `0x00156D30` | IsAiming | r3 Cole | r3 = 0/1 | is he aiming |  | verified: tables |
| `0x0015452C` | IsFloating | r3 Cole | r3 = 0/1 | is he floating on the thrusters |  | verified: tables |
| `0x00158208` | IsOnClimbObject | r3 Cole | r3 = 0/1 | does he hang on or stand on something he climbed |  | verified: tables |
| `0x00157288` | IsGrinding | r3 Cole | r3 = 0/1 | does he slide along a rail or wire |  | verified: tables |
| `0x00154F64` | SetMeleeCombo | r3 Cole, r4 hits |  | sets the melee meter |  | verified: tables |
| `0x00155030` | AddMeleeCombo | r3 Cole, r4 + or - hits |  | +1 for each melee hit on an NPC, minus the price of a finisher |  | verified: code |
| `0x00154A30` | MaxMeleeCombo | r3 Cole | r3 = hits | how far the melee meter goes |  | verified: tables |
| `0x00154A90` | FinisherReady | r3 Cole | r3 = 0/1 | is the melee finisher paid for |  | verified: tables |
| `0x00154900` | UltraReady | r3 Cole | r3 = 0/1 | is the strongest melee move paid for |  | verified: tables |
| `0x00162B0C` | SetSkinAndReload | r3 player skins, r4 name id |  | changes the player's outfit and reloads him |  | verified: tables |
| `0x00162A44` | CurrentSkin | r3 player skins | r3 = name id | the outfit he wears |  | verified: tables |

## Jumps, falls and flight

| Where | Type | Name | What it is | Proof |
|---|---|---|---|---|
| JumpSkill `+0x1C` | ptr | JumpOwner | the character it belongs to | verified: game |
| JumpSkill `+0x44` | f32 | AirForwardSpeed | the speed he moves forward at in the air | verified: game |
| JumpSkill `+0x60` | vec4 | AirGravity | the gravity of this fall (z is up) | verified: game |
| JumpSkill `+0x94` | f32 | AirSteer | how much the stick steers in the air | verified: code |
| JumpSkill `+0x118` | s32 | JumpState | -1 none, 0 launch, 1 before the fall, 2 fall, 3 assisted jump, 4 catching something, 5 glide | verified: tables |
| JumpSkill `+0x120` | s32 | FallState | -1 none, 0 normal, 1 from dangerously high, 2 floating, 3 attack, 4 meteor drop, 5 pulled by the tether | verified: game, tables |
| JumpSkill `+0x138` | u8 | FloatForced | 1 = he floats without the button | verified: tables |
| JumpSkill `+0x210` | vec4 | AirBaseVelocity | the velocity of what he jumped off | verified: tables |
| JumpSkill `+0x350` | f32 | MeteorDropMinHeight | the height a meteor drop needs | verified: tables |

| Function | Name | Arguments | Gives back | What it does | Hook | Proof |
|---|---|---|---|---|---|---|
| `0x001A6244` | SetJumpState | r3 jump skill, r4 state |  | the only way into a jump state |  | verified: code |
| `0x0019FB90` | SetFallState | r3 jump skill, r4 state |  | the only way into a fall state |  | verified: tables |
| `0x0019BB20` | UpdateGravity | r3 jump skill |  | works out AirGravity each frame; low gravity and flight belong here | yes | verified: game |
| `0x0019B274` | GlideSpeed | r3 jump skill | f1 = speed | the glide's speed forward | yes | verified: game |
| `0x0019B350` | GlideFallLimit | r3 jump skill | v2 = limit | how fast a glide may sink | yes | verified: game |
| `0x0019B1EC` | SetFloatValues | r3 jump skill, two numbers, a curve, a number |  | sets how floating works |  | verified: tables |
| `0x0019B344` | StartGlide | r3 jump skill |  | starts the glide |  | verified: tables |
| `0x0019B2F4` | FloatTimeLeft | r3 jump skill | f1 = time | how much floating is left |  | verified: tables |

## Objects and positions

| Where | Type | Name | What it is | Proof |
|---|---|---|---|---|
| `0x0098090C` | table | ClassTable | 72 bytes for each class: +0 parent, +4 id, +8 the last id below it, +0x44 object size | verified: tables |
| Object `+0x0` | ptr | VirtualTable | tells the class: Cole 0x0093E1E0, an ordinary NPC 0x009412F8, the Beast 0x00936788 | verified: tables |

| Function | Name | Arguments | Gives back | What it does | Hook | Proof |
|---|---|---|---|---|---|---|
| `0x004AAF28` | WorldPosition | r3 object | v2 = position | where it is in the world | yes | verified: game, tables |
| `0x004ABDFC` | SetWorldPosition | r3 object, v2 position |  | moves it; what is in the way is not checked | yes | verified: tables |
| `0x004AE158` | SetWorldRotation | r3 object, r4 -> matrix |  | turns it |  | verified: tables |
| `0x004AB0E8` | Velocity | r3 object | v2 = velocity | how it moves | yes | verified: tables |
| `0x004AE77C` | SetHeading | r3 object, f1 angle |  | turns it about the up axis |  | verified: tables |
| `0x004AE348` | MoveToMatrix | r3 object, r4 -> 4x4 matrix |  | place and rotation in one step: the game's own teleport |  | verified: tables |
| `0x001BF4C4` | RemoveObject | r3 object |  | takes it and its children out of the world |  | verified: tables |
| `0x0010F980` | FindObjects | r3 registry 0x00A94E80, r4 kind of search, r5 class id, r6 key, r7 most, r8 -> list | r3 = count | finds loaded objects by class; the kinds of search are not all known |  | likely: code |

## Characters and NPCs

| Where | Type | Name | What it is | Proof |
|---|---|---|---|---|
| Character `+0x7EC` | f32 | MaxHealth | the most health | verified: game, tables |
| Character `+0x7F0` | f32 | Health | health now; change it through SetHealth | verified: game, tables |
| Character `+0x800` | f32 x2 | WoundedLimits | below these it is dead or down | verified: tables |
| Character `+0x12AC` | s32 | Faction | 0x2D4 = civilian, another value = a fighter | verified: tables |
| Character `+0x12B0` | s32 | CharacterKind | who it is; see the table of character kinds | verified: tables |
| Character `+0x12C0` | ptr | Traits | list of {u32 key, s32 value}; key 0x2D0 = hostile to the player, 0x2D4 = hostile to civilians (value -1 or 6 = not) | verified: tables |
| Character `+0x12C4` | s32 | TraitCount | how many traits | verified: code |
| NPC `+0x1FDC` | u32 | DefeatFlags | 0 = still fights; 1 and 2 health under the down / dead line, 4 down, 8 tied, 0x10 frozen, 0x20 dead | verified: tables |
| NPC `+0x1FE0` | s32 | DefeatTime | when it was defeated | verified: code |
| NPC `+0x1F89` | u8 | HurtByPlayer | 1 = the player has hit it | verified: tables |
| NPC `+0x1F8A` | u8 | PlayerHitKills | 1 = any hit by the player kills it | verified: tables |
| NPC `+0x1F90` | s32 | KarmaClassOverride | replaces KarmaClass when set | verified: tables |
| NPC `+0x1F94` | s32 | XpKindOverride | which XP reward it gives | verified: tables |
| NPC `+0x1FB0` | u8 | CanBeLifted | 1 = a lifting attack can hold it in the air | verified: tables |
| NPC `+0x1FF4` | u8 | HoldPosition | 1 = it stays where it is | verified: tables |
| NPC `+0x1FF5` | u8 | ShowOnRadar | 1 = it may show on the radar | verified: tables |
| NPC `+0x1FFC` | f32 | Accuracy | a factor on how well it aims | verified: tables |
| NPC `+0x2070` | f32 x2 | AwarenessRange | how far it notices things | verified: tables |

| Function | Name | Arguments | Gives back | What it does | Hook | Proof |
|---|---|---|---|---|---|---|
| `0x00360770` | SetTrait | r3 character, r4 key, r5 value |  | sets a trait, for example hostility | yes | verified: game, tables |
| `0x0035A388` | CharacterGroup | r3 character kind | r3 = group | the group of a character kind |  | verified: code |
| `0x0035A820` | CurrentEnemy | r3 character | r3 = character | whom it fights |  | verified: tables |
| `0x00367674` | CharacterUpdate | r3 character |  | update of any character, once a frame | yes | verified: code |
| `0x001F4298` | NpcUpdate | r3 NPC |  | update of an NPC, once a frame | yes | verified: code |
| `0x001F4828` | SetDefeatFlag | r3 NPC, r4 flag, r5 damage record or 0 |  | the only writer of DefeatFlags; raises the defeat events |  | verified: code |
| `0x001EFE70` | IsDead | r3 NPC | r3 = 0/1 | dead |  | verified: tables |
| `0x001EFE7C` | IsDown | r3 NPC | r3 = 0/1 | wounded on the ground |  | verified: tables |
| `0x001EFEA4` | IsTied | r3 NPC | r3 = 0/1 | tied to the ground |  | verified: tables |
| `0x001EFEB0` | IsFrozen | r3 NPC | r3 = 0/1 | frozen in ice |  | verified: tables |
| `0x001EFE88` | IsDefeated | r3 NPC | r3 = 0/1 | any of the four | yes | verified: tables |
| `0x001F1618` | KarmaClass | r3 NPC | r3 = class | how the karma rules see this NPC |  | verified: tables |
| `0x00208EB4` | OrderAttack | r3 brain skill, then place object, offset, range, volume, a flag |  | sends an NPC to fight at a place |  | verified: tables |
| `0x0020880C` | OrderGuard | r3 brain skill, then place object, offset, range, volume |  | makes it guard a place |  | verified: tables |
| `0x002067C0` | OrderPatrol | r3 brain skill, r4 path |  | makes it walk a path |  | verified: tables |
| `0x00208930` | CancelOrder | r3 brain skill |  | ends the order |  | verified: tables |

## Damage

| Where | Type | Name | What it is | Proof |
|---|---|---|---|---|
| Damage `+0x20` | vec4 | DamageFrom | where it came from | verified: code |
| Damage `+0x30` | vec4 | DamageAt | where it hit | verified: code |
| Damage `+0x50` | vec4 | DamageVelocity | the push | verified: code |
| Damage `+0x64` | ptr | DamageSource | the object that did it | verified: game, tables |
| Damage `+0x6C` | ptr | DamageTarget | the object that was hit | verified: tables |
| Damage `+0x70` | s32 | DamageJoint | the bone that was hit | verified: tables |
| Damage `+0x78` | u32 | DamageType | type bits; 4 = melee | verified: code |
| Damage `+0x7C` | f32 | DamagePoints | health points it takes, above 0 | verified: game |
| Damage `+0x80` | u32 | DamageFlags | 1 = kills at once, 4 = the player gets the credit | verified: code |
| Damage `+0xA0` | u8 | DamageCancelled | 1 = this hit does nothing; may be set from event 11 | verified: code |

| Function | Name | Arguments | Gives back | What it does | Hook | Proof |
|---|---|---|---|---|---|---|
| `0x000D0498` | DeliverDamage | r3 damage record, r4 objects already hit |  | every hit goes through here: attacker, victim, event 11, then the victim's TakeDamage |  | verified: code |
| `0x00364044` | TakeDamage | r3 character, r4 damage record |  | the shared part; NPC 0x001F0CE4 and Cole 0x00157A24 run first | yes | verified: game |
| `0x00363904` | SetHealth | r3 character, f1 new health, r5 damage record or 0 |  | every change of health of every character | yes | verified: game |
| `0x00363E54` | AddHealth | r3 character, f1 + or - health |  | heals or hurts; raises event 87 before a loss |  | verified: game, tables |
| `0x0017D89C` | PlayerHitLanded | r3 gun skill, r4 damage record |  | after each hit the player deals |  | verified: code |
| `0x000CFBAC` | IsFromPlayer | r3 damage record | r3 = 0/1 | did the player cause it, also through a thing he threw |  | verified: tables |
| `0x002914E4` | DamageTypeMatches | r3 type bits, r4 wanted bits | r3 = 0/1 | tests a damage type |  | verified: code |

## Powers and energy

| Function | Name | Arguments | Gives back | What it does | Hook | Proof |
|---|---|---|---|---|---|---|
| `0x0012D18C` | PowerWord | r3 progress, r4 power | r3 = word | the state of a power; every check reads it here | yes | verified: game |
| `0x0012D2FC` | HasPower | r3 progress, r4 power | r3 = 0/1 | may he use this power now |  | verified: code |
| `0x0012D6C8` | KarmaAllowsPower | r3 progress, r4 power | r3 = 0/1 | is this power open at today's karma | yes | verified: game |
| `0x001307C4` | SetPowerWord | r3 progress, r4 power, r5 word |  | gives or takes a power; raises event 78 | yes | verified: game |
| `0x00130A54` | ForcePower | r3 progress, r4 power, r5 1/0 |  | forces a power on or off, as missions do |  | verified: code |
| `0x0012FF58` | EquipPower | r3 progress, r4 slot 0..15, r5 power or -1 |  | puts a power in a slot; raises event 79 |  | verified: code |
| `0x001538E0` | CanPayForPower | r3 Cole, r4 power | r3 = 0/1 | has he the energy and the right to use it |  | verified: code |
| `0x00154D68` | PayForPower | r3 Cole, r4 power |  | takes the price; also called when it is 0 |  | verified: game, tables |
| `0x00155EE0` | PayForHeldPower | r3 Cole, r4 power |  | the price of a power that stays on, over time |  | verified: tables |
| `0x00154DB4` | RefreshMaxEnergy | r3 Cole |  | works out MaxEnergy again after an upgrade |  | verified: tables |
| `0x0009B780` | BatteryBonus | r3 shard progress | f1 = energy | extra energy from the blast shards | yes | verified: game |
| `0x001538C4` | IonicCharges | r3 Cole | r3 = count | ionic charges now |  | verified: tables |
| `0x00154CB4` | SetIonicCharges | r3 Cole, r4 count |  | sets them |  | verified: tables |
| `0x00154CE8` | AddIonicCharges | r3 Cole, r4 + or - count |  | adds or takes charges |  | verified: tables |
| `0x00109484` | NextAttackNumber | r3 counter, r4 attack it belongs to or -1 | r3 = number | a new number for each attack |  | verified: code |

## Karma, XP and saved progress

| Where | Type | Name | What it is | Proof |
|---|---|---|---|---|
| `0x00A64E20` | struct | Progress | the saved progress ("progress" in the arguments) | verified: game |
| Progress `+0x20` | f32 | Karma | + is heroic, - is infamous | verified: game, tables |
| Progress `+0x24` | f32 | LowestKarma | the lowest it ever was | verified: code |
| Progress `+0x28` | f32 | HighestKarma | the highest it ever was | verified: code |
| Progress `+0x30` | s32 | Xp | XP to spend | verified: game, tables |
| Progress `+0x34` | s32 | XpEarned | all XP ever earned | verified: code |
| Progress `+0x38` | s32 | SavedIonicCharges | ionic charges | verified: code |
| Progress `+0x40` | u32 x96 | PowerWords | one word per power: 1 unlocked, 2 its condition is met, 4 bought, 8 forced on, 0x10 forced off, 0x20 new | verified: game |

| Function | Name | Arguments | Gives back | What it does | Hook | Proof |
|---|---|---|---|---|---|---|
| `0x0012FC6C` | AddKarma | r3 progress, f1 + or - karma, r5 reason or -1 |  | every change of karma; raises event 41, then SetKarma | yes | verified: game |
| `0x0012F6E0` | SetKarma | r3 progress, f1 karma, r5 reason |  | writes it and works out the rank; raises events 42 and 43 |  | verified: code |
| `0x0012D4F0` | KarmaRank | r3 progress | r3 = 0..6 | 0 the most infamous, 3 neutral, 6 the most heroic |  | verified: game |
| `0x0012D4F8` | KarmaSide | r3 progress | r3 = side | good or evil |  | verified: code |
| `0x0012D0F4` | RankOfKarma | f1 karma | r3 = 0..6 | the rank a karma value gives | yes | verified: code |
| `0x0012D5A8` | KarmaBoostActive | r3 progress, r4 boost 0..5 | r3 = 0/1 | is this rank bonus on | yes | verified: game |
| `0x001304E4` | SetXp | r3 progress, r4 new XP, r5 reason |  | every change of XP; raises event 108 |  | verified: code |
| `0x0012B274` | MarkUnsaved | r3 progress |  | tells the game there is something to save |  | verified: code |

## Missions and story

| Where | Type | Name | What it is | Proof |
|---|---|---|---|---|
| `0x00B0328C` | ptr | RunningMission | the mission that runs; 0 = free roam | verified: code |
| `0x00B03210` | struct | StoryManager | holds the missions and the story steps | verified: code |
| Mission `+0x70` | s32 | MissionState | 0 off, 1 running, 2 failing, 3 finishing, 4 finished, 5 being left, 6 restart after a fail | verified: code |
| Mission `+0x68` | id | ObjectiveText | the text id of the goal on screen | verified: tables |
| Mission `+0x7C` | id | RespawnCheckpoint | the checkpoint a death goes back to | verified: tables |
| Mission `+0x99` | u8 | AllowsSideEvents | 1 = random street events may happen meanwhile | verified: tables |
| Mission `+0xA0` | s32 | MissionPedestrians | how full the mission wants the streets: a level, not a count | verified: tables |
| Mission `+0x114` | u8 | GivesXp | 1 = it gives XP | verified: tables |

| Function | Name | Arguments | Gives back | What it does | Hook | Proof |
|---|---|---|---|---|---|---|
| `0x001D80F4` | SetMissionState | r3 mission, r4 state |  | the only writer of MissionState |  | verified: code |
| `0x001D9810` | StartMission | r3 mission |  | starts it |  | verified: code |
| `0x001D9204` | FinishMission | r3 mission |  | ends it as done |  | verified: code |
| `0x001D9070` | FailMission | r3 mission, r4 reason text id |  | fails it |  | verified: tables |
| `0x001D916C` | FailMissionLater | r3 mission, r4 reason text id, f1 seconds |  | fails it after a wait |  | verified: tables |
| `0x001D928C` | AbandonMission | r3 mission |  | leaves it |  | verified: tables |
| `0x001D6C28` | CompleteCheckpoint | r3 mission, r4 checkpoint id, r5 flag |  | marks a checkpoint as reached |  | verified: tables |
| `0x001D70B8` | CurrentCheckpoint | r3 mission | r3 = id | the checkpoint reached last |  | verified: tables |
| `0x001D5680` | ShowObjective | r3 mission, f1 seconds |  | shows the goal again |  | verified: tables |
| `0x001D5634` | HideObjective | r3 mission |  | takes the goal off the screen |  | verified: tables |
| `0x0037A08C` | ResetWorld | r3 world, r4 mode |  | puts the world back before a respawn or a warp; raises event 88 |  | verified: code |
| `0x00393E00` | StoryRecompute | r3 story manager |  | works out again what the story opens; runs at story steps and loads |  | verified: code |

## World, crowds, traffic and sky

| Where | Type | Name | What it is | Proof |
|---|---|---|---|---|
| `0x00B33860` | struct | Sky | +0 = the current sky settings | verified: tables |
| Sky `+0xC` | f32 | TimeOfDay | the time; it moves with missions and sky settings, not with a clock (that the unit is hours is likely only) | verified: tables |
| SkySettings `+0x60` | f32 | AmbientBrightness | light in the shade | verified: tables |
| SkySettings `+0x64` | f32 | AmbientBrightnessCharacters | the same for characters | verified: tables |
| SkySettings `+0x1B4` | f32 | SkyBrightness | brightness of the sky | verified: tables |
| SkySettings `+0x1E4` | f32 | CloudSpeed | how fast clouds move | verified: tables |
| SkySettings `+0x1F0` | f32 x2 | FogDistance | where fog starts and ends | verified: tables |
| SkySettings `+0x250` | f32 | DepthBlurMax | the most blur of far things | verified: tables |
| SkySettings `+0x2B0` | f32 | GlowThreshold | how bright a highlight must be to glow | verified: tables |
| SkySettings `+0x2B4` | f32 | GlowStrength | how strong the glow is | verified: tables |
| SkySettings `+0x2CC` | f32 | SunFlare | brightness of the sun's flare | verified: tables |

| Function | Name | Arguments | Gives back | What it does | Hook | Proof |
|---|---|---|---|---|---|---|
| `0x0032E030` | WorldTick | r3 world, r4 1 = full |  | one step of everything in the world | yes | verified: game |
| `0x000B1388` | StreamingStep | r3 stream manager |  | loads and drops parts of the city, once a frame, with a time limit | yes | verified: game |
| `0x000A8FB4` | CrowdDirector | r3 director |  | decides how many people there may be; +0xE0 the cap, +0xE4 the cap in the dark | yes | verified: game |
| `0x002E3D98` | PedestrianSpawner | r3 manager |  | puts walkers in the streets, once a frame | yes | verified: game |
| `0x002E46E8` | PedestrianBudget | r3 manager |  | how fast the crowd may grow | yes | verified: game |
| `0x003BA7F8` | TrafficUpdate | r3 traffic manager |  | moving cars, once a frame; +0x70 seven records (+0 wanted, +4 there), +0x140 radius | yes | verified: game |
| `0x002E6484` | ParkedCars | r3 spawner |  | parked cars, once a frame; +0xA0 the cap, +0x124 how many there are | yes | verified: game |
| `0x0049A0C8` | SetTimeOfDay | r3 sky, f1 time |  | sets it, the lights follow |  | verified: tables |
| `0x002B1E90` | GridCharge | r3 power grid | f1 = 0..1 | how full a district's battery is |  | verified: tables |
| `0x002B47B8` | SetGridCharge | r3 power grid, f1 charge |  | fills or empties it |  | verified: tables |
| `0x002B46DC` | ResetGrid | r3 power grid |  | starts it again |  | verified: tables |

## Camera

| Where | Type | Name | What it is | Proof |
|---|---|---|---|---|
| Camera `+0x29C` | f32 | FieldOfView | up-and-down angle in radians: about 0.9 free, 0.5 aiming | verified: game |
| Camera `+0x2A4` | f32 | AspectRatio | width / height | verified: game |
| Camera `+0x2B0` | f32 | DetailFactor | stretches the detail distances | verified: game |
| Camera `+0x2CC` | f32 | FieldOfViewTarget | what it moves towards | verified: game |
| Camera `+0x2D0` | f32 | FieldOfViewRate | how fast | verified: game |
| FreeCamera `+0x1C0` | f32 | FreeYaw | turn left and right in radians, where it wants to go | verified: game |
| FreeCamera `+0x1C4` | f32 | FreePitch | up and down, kept within about 1.41 | verified: game |
| FreeCamera `+0x180` | f32 x3 | FreeView | yaw, pitch and distance the picture has now | verified: game |
| AimCamera `+0x254` | f32 | AimYaw | turn while aiming | verified: game |
| AimCamera `+0x258` | f32 | AimPitch | up and down while aiming; the sign is the other way round | verified: game |

| Function | Name | Arguments | Gives back | What it does | Hook | Proof |
|---|---|---|---|---|---|---|
| `0x00480750` | CameraUpdate | r3 camera |  | the last step of the camera each frame | yes | verified: game |
| `0x0047D820` | SetFieldOfView | r3 camera, f1 radians |  | sets FieldOfView and what follows from it | yes | verified: game |
| `0x0047D8D8` | SetFieldOfViewNow | r3 camera, f1 radians |  | at once, without a move | yes | verified: game |
| `0x0047D018` | SetFieldOfViewTarget | r3 camera, f1 radians, f2 rate |  | starts a move | yes | verified: game |
| `0x00082964` | FreeCameraFrame | r3 free camera |  | the camera behind the player, once a frame | yes | verified: game |
| `0x00098A00` | AimCameraFrame | r3 aim camera |  | the camera while aiming, once a frame | yes | verified: game |
| `0x00093B34` | CutsceneCameraFrame | r3 its mode |  | the camera of cutscenes | yes | likely: game |
| `0x0008D7C8` | AimAssist | the camera and the stick |  | turns the stick into a turn rate; the aim help is in here | yes | verified: game |
| `0x00092398` | ScriptCameraCut | r3 script camera, then a place |  | a mission's camera jumps to a place |  | likely: tables |
| `0x0008D2DC` | ScriptCameraMove | r3 script camera, then a place and seconds |  | a mission's camera moves to a place |  | likely: tables |
| `0x0008D6A8` | ScriptCameraFieldOfView | r3 script camera, then angle and seconds |  | the same for the angle |  | likely: tables |

## HUD and messages

| Where | Type | Name | What it is | Proof |
|---|---|---|---|---|
| `0x00B30DC0` | ptr | HintBox | the box for hints; 0 while there is none | verified: code |
| `0x00B30DC8` | ptr | ObjectiveBox | the box for the goal | verified: code |
| TextBox `+0x304` | f32 | TextTimeLeft | seconds until it goes | verified: code |
| MapDisplay `+0x320` | vec4 | MapCenter | the middle of the map; write it with 0x0049EA80 | verified: tables |
| MapDisplay `+0x330` | f32 | MapRadius | how much of the city it shows; write it with 0x004A0AAC | verified: tables |
| MapDisplay `+0x334` | f32 | MapHeading | its turn; write it with 0x0049DBA0 | verified: tables |

| Function | Name | Arguments | Gives back | What it does | Hook | Proof |
|---|---|---|---|---|---|---|
| `0x0046937C` | ShowTextById | r3 box, r4 text id, f1 seconds (-1 = until hidden), r6 -1 |  | shows a text of the game |  | verified: tables |
| `0x00469110` | ShowText | r3 box, r4 -> {-1, string}, r5 -> {-1, 0x00B76288}, f1 seconds, r7 0 |  | shows your own text; a string = u16 count (0 = never freed), then the letters and a 0. Not tried in a running game yet |  | likely: code |
| `0x0046945C` | ShowTextWithButtons | r3 box, then text id, seconds, text id of the buttons |  | a hint with a button line |  | verified: tables |
| `0x00468E88` | HideText | r3 box |  | takes it off the screen |  | verified: tables |

## Input

| Where | Type | Name | What it is | Proof |
|---|---|---|---|---|
| `0x00A73130` | struct | Pads | controller 0; 0x690 bytes for each | verified: game |
| Pad `+0x4` | f32 x3 | LeftStick | x, y and length, after the dead zone | verified: game |
| Pad `+0x10` | f32 x3 | RightStick | x, y and length, after the dead zone | verified: game |
| Pad `+0x1C` | u32 | ButtonsDown | bits of the buttons held now: 0x20 Cross, 0x80 Circle | verified: code |

| Function | Name | Arguments | Gives back | What it does | Hook | Proof |
|---|---|---|---|---|---|---|
| `0x001991D8` | ReadPads | r3 pads |  | reads the controllers, once a frame |  | verified: game |
| `0x0019609C` | CameraStick | r3 pad, r4 1 = right, r5 -> x, r6 -> y |  | the stick as the cameras see it, with the invert settings | yes | verified: game |
| `0x00196C88` | IsButtonDown | r3 script's pad, r4 button bits | r3 = 0/1 | held now |  | verified: tables |

## Sound and music

| Function | Name | Arguments | Gives back | What it does | Hook | Proof |
|---|---|---|---|---|---|---|
| `0x00579D94` | SoundEventTick | r3 sound event manager |  | the sound engine's step: starts and ends sounds | yes | verified: game |
| `0x005BC554` | LoadMixBuses | the sound engine's own |  | loads the volume groups (music, voices, effects) | yes | verified: game |
| `0x005BD2DC` | DestroyMixBus | the sound engine's own |  | drops one of them | yes | verified: game |
| `0x001EE310` | StopEmitter | r3 sound emitter |  | stops a sound and lets go of it |  | likely: tables |
| `0x001EC640` | AddEmitterValue | r3 sound emitter, f1 value |  | adds to a value of a sound that plays; which one is not known |  | likely: code |

## Rendering

| Function | Name | Arguments | Gives back | What it does | Hook | Proof |
|---|---|---|---|---|---|---|
| `0x002E7BEC` | SceneWalk | r3 world |  | finds what is in view, once a frame | yes | verified: game |
| `0x0047D664` | SubmitView | r3 view |  | sends the draws of one view | yes | verified: game |
| `0x002BB874` | SubmitDraws | r3 renderer, r4 pass, r5 count, r6 -> shader variants, r7 shader reference, r8 instance, r9 -> bounds |  | queues the draws of one mesh: the place to swap a shader | yes | verified: game |
| `0x0034BD2C` | DrawEntityMesh | r3 instance, r4 mesh record, r5 context |  | draws one mesh of an object | yes | verified: game |
| `0x002FDAC4` | BindMaterial | r3 binding, r4 pass or -1 |  | sets textures and shader values of a material | yes | verified: game |
| `0x002F902C` | SetMaterialTexture | r3 material, r4 slot, r5 texture |  | puts a texture in a slot of a material | yes | verified: game |
| `0x0054B080` | SetTextureUnit | r3 context, r4 unit, r5 -> texture description |  | the last step before the GPU | yes | verified: game |
| `0x0054AF30` | SetPixelShader | r3 context, r4 description |  | sets the pixel shader | yes | verified: game |
| `0x001BA6C4` | FrameLights | r3 light manager |  | picks the lights of this frame; the original stops at 48 | yes | verified: game |
| `0x002F4A8C` | ShadowCamera | r3 view |  | sets up a light's shadow view | yes | verified: game |
| `0x000DD450` | EndFrame | r4 1 |  | ends the frame and shows it | yes | verified: game |

## The event bus

| Where | Type | Name | What it is | Proof |
|---|---|---|---|---|
| `0x00A92C90` | struct | EventBus | the one event bus of the game | verified: code |

| Function | Name | Arguments | Gives back | What it does | Hook | Proof |
|---|---|---|---|---|---|---|
| `0x0030A038` | RaiseEvent | r3 bus, r4 event 0..109, r5 -> arguments |  | nearly everything that happens in the game passes here; hook it and filter on r4 first | yes | verified: code |
| `0x0030A9E4` | RaiseEventEmpty | r3 bus, r4 event |  | the same without arguments |  | verified: code |
| `0x0004CC00` | RaiseObjectEvent | r3 object, r4 event id, r5 flag, r6 count, r7 -> types, r8 -> arguments |  | an event on one object only, for its own script |  | verified: code |

Hook `RaiseEvent`. The arguments at r5: `+0` points to the entries, `+4` is how many there are. An entry is 8 bytes,
`u32 kind` and `u32 value`. Kinds: 0 object, 1 object held weakly, 2 string, 3 float, 4 whole number, 5 name id,
6 yes/no (a byte at +4). Addresses in them are good only during the call, so copy what you need.

The numbers, how many arguments there are and their types are *verified* (the game's own event table and the code
that raises them). Seen in the running game: 11, 12, 14, 29, 30, 35, 41, 42, 65, 66, 70, 78, 80, 81, 82, 87, 88, 90, 91 and
107, all on the game's main thread. A death (deep water) was 90, 29, 70, 66 and 30 in one frame, 88 about 2.6 s later, then a
new Cole object: read its address again. A jump is 70 with the new jump state 0. The attack number of 80 to 82 is a counter:
the same number is the same shot or swing. No mission was played while watching, so 52 to 59, 9 and 10 are read from code only.

`RaiseEvent` has users already: the port's world clock and the scripts of mods. A hook slot holds one function, so keep the one
you find there (`ppu_hook_get`) and call it from yours.

| Event | When | Arguments |
|---|---|---|
| 0 | someone in the street says something | speaker and speech details |
| 1 | a shot leaves | shot, weapon |
| 2 | an attacker picks another target | attacker, target |
| 3 | a blast shard was collected |  |
| 4 | the battery was upgraded with shards |  |
| 5 | a sticky bomb sticks to something | bomb, object |
| 6 | a shot bounces off | shot, power, attack number |
| 7 | a breakable thing broke | object |
| 8 | the camera cuts | camera |
| 9 | a checkpoint was reached | mission, checkpoint id |
| 10 | a pickup was collected | object, kind of pickup |
| 11 | a hit is being delivered, to anything | object hit, damage record |
| 12 | an NPC is defeated: down, dead, frozen or tied; again when he got up and is defeated again | NPC, damage record or 0 |
| 13 | a thing was torn down | object |
| 14 | an NPC died | NPC |
| 15 | a gun turret was put out of action | turret |
| 16 | a lightning rod was put out of action | rod |
| 17 | the player drains an NPC | NPC |
| 18 | the player drains a thing | object |
| 19 | the game shuts down |  |
| 20 | the game has started |  |
| 21 | a character starts to fall | character, object |
| 22 | a character was lifted into the air by an attack | character |
| 23 | not used in the finished game |  |
| 24 | frame rate report | five numbers |
| 25 | a homing shot changes its target | shot, target |
| 26 | a short camera scene starts | id |
| 27 | a short camera scene is stopped | id |
| 28 | a character was healed | character, health |
| 29 | the player took damage | damage record |
| 30 | the player died |  |
| 31 | the player enters cover | cover |
| 32 | the player enters an area with power |  |
| 33 | the player leaves cover | cover |
| 34 | the player leaves an area with power |  |
| 35 | the player starts a melee attack | animation id, attack number |
| 36 | a piece of the city map is asked for | piece |
| 37 | a character landed after a high fall | character, power, attack number, height |
| 38 | an NPC was tied down | NPC |
| 39 | an NPC was frozen | NPC |
| 40 | a karma choice was made | three values |
| 41 | a karma change is asked for | karma now, change, reason id |
| 42 | karma changed | new, old, reason id |
| 43 | the karma rank changed | new rank, old rank, 1 = a rank never reached before |
| 44 | an NPC follows a leader | character |
| 45 | following a leader is done | character |
| 46 | an NPC stops following a leader | character |
| 47 | the player collected energy |  |
| 48 | a menu opens | id |
| 49 | a menu closes | id |
| 50 | a move in a menu | three ids |
| 51 | a choice in a menu | three ids |
| 52 | a mission was left | mission |
| 53 | after a mission was finished | mission |
| 54 | a mission is finished | mission |
| 55 | a mission is about to finish | mission |
| 56 | after a mission failed | mission |
| 57 | a mission is failing | mission |
| 58 | a mission started | mission |
| 59 | a mission starts again after a fail | mission |
| 60 | a movie started | movie |
| 61 | a movie finished | movie |
| 62 | a part of the game data was loaded | part |
| 63 | a part of the game data goes away | part |
| 64 | a character was let off | character |
| 65 | the player left the ground: a jump, or a fall (no object, kind 0x40000) | object he left, kind of surface |
| 66 | the player's jump ended: on the ground, a ledge or a rail |  |
| 67 | the player holds another climbable thing | object, kind, a number |
| 68 | the player leaves a climbable thing | object, kind |
| 69 | the player reaches a climbable thing | object, kind |
| 70 | the player's jump state changed | new jump state, new fall state, old jump state, old fall state |
| 71 | a pedestrian was given up | character |
| 72 | a pedestrian is near | character |
| 73 | a pedestrian is far | character |
| 74 | the radar pulse was used |  |
| 75 | the player did something after a pause |  |
| 76 | a point of interest | place |
| 77 | a short camera scene finished | scene |
| 78 | a power was gained, lost or changed | power, new word, old word |
| 79 | a power was put in or taken out of a slot | power, 1/0 |
| 80 | a power was fired | power, attack number |
| 81 | a power button went down | power, attack number |
| 82 | a power button went up | power, attack number |
| 83 | a district's battery is empty | power grid |
| 84 | a district's battery blew up | power grid |
| 85 | a district's battery is full | power grid |
| 86 | an explosive went off too early | NPC, damage record |
| 87 | a character is about to lose health | character, damage record |
| 88 | the world is about to be put back, before a respawn or a warp |  |
| 89 | a hostage was saved |  |
| 90 | a character's health passed the dead line | character, damage record |
| 91 | a character's health passed the down line | character, damage record |
| 92 | a stunt was done | stunt id, two numbers |
| 93 | a subtitle appears |  |
| 94 | a subtitle goes |  |
| 95 | something was switched on | object |
| 96 | a trophy was won | trophy |
| 97 | something was switched off | object |
| 98 | the mission editor changes its mode | new, old |
| 99 | a player-made mission was played | result |
| 100 | a player-made mission was rated |  |
| 101 | a player-made mission was saved |  |
| 102 | the player walks to a thing to use it | object, user |
| 103 | the player uses a thing | object, user |
| 104 | using a thing is done | object, user |
| 105 | the player was placed at a checkpoint (did not come after two deaths outside missions) |  |
| 106 | the player was placed at a warp point |  |
| 107 | an NPC is down, not dead | NPC |
| 108 | XP changed | new, old, reason id |
| 109 | the controller mode changed | mode |

## Power numbers

For `PowerWord`, `SetPowerWord` and events 78 to 82. Numbers that are missing are empty slots. Verified: tables; the short descriptions are ours.

| Number | What |
|---|---|
| 1 | bolt: fires bursts |
| 2 | bolt: fires fast while held |
| 3 | bolt: big and slow |
| 4 | bolt: the extra one |
| 5 | bolt: the arrow kind |
| 6 | bolt: wide |
| 7 | bolt: the one of the opening |
| 8 | bolt: the basic one |
| 11 | blast: the basic one |
| 12 | blast: long range |
| 13 | blast: lifts people into the air |
| 14 | blast: pulls |
| 15 | blast: the punch |
| 16 | blast: ice |
| 17 | blast: throws the player up |
| 18 | blast: smoke |
| 21 | grenade: a cloud |
| 22 | grenade: splits in two |
| 23 | grenade: homes in |
| 24 | grenade: thrown like a spear |
| 25 | grenade: the basic one |
| 26 | grenade: ice |
| 27 | grenade: leaves burning ground |
| 28 | grenade: a trap |
| 31 | rocket: the basic one |
| 32 | rocket: steered |
| 33 | rocket: can be sent to another target |
| 34 | rocket: sticks |
| 35 | rocket: flies wildly |
| 36 | rocket: the tether kind |
| 37 | rocket: ice |
| 40 | shield |
| 41 | throw things with magnetism |
| 42 | pull himself to a place (tether) |
| 43 | ice jump |
| 44 | ice spout |
| 45 | fire dash |
| 46 | call a swamp creature |
| 47 | drain a group |
| 50 | precision bolt |
| 53 | lightning storm |
| 54 | lightning storm of the opening |
| 56 | ionic tornado |
| 59 | fly |
| 62 | melee |
| 63 | melee finisher |
| 64 | the strongest melee move |
| 65 | fast melee combos |
| 66 | drain by melee |
| 67 | less damage, step 1 |
| 68 | less damage, step 2 |
| 69 | less damage, step 3 |
| 70 | slide on rails and wires |
| 71 | slide up walls |
| 72 | slide up poles |
| 73 | float on the thrusters |
| 74 | thrusters: faster |
| 75 | thrusters: higher |
| 76 | thrusters: farther |
| 77 | super jump |
| 78 | drain while sliding |
| 79 | meteor drop |
| 80 | drain things |
| 81 | faster drain, step 1 |
| 82 | faster drain, step 2 |
| 83 | heal people |
| 84 | tie people down |
| 85 | drain people |
| 86 | dodge |
| 87 | ionic powers |
| 88 | spy camera |
| 89 | see the plague |
| 90 | better precision bolt |
| 91 | second ionic charge |
| 92 | third ionic charge |
| 93 | feel blast shards |

## Character kinds

Character `+0x12B0`. Verified: tables.

| Number | What |
|---|---|
| 0 | Cole |
| 1 | Zeke |
| 2 | John |
| 3 | Kessler |
| 4 | Kuo |
| 5 | Nix |
| 7 | Bertrand |
| 8 | Wolfe |
| 9 | Laroche |
| 10 | Sara |
| 11-15 | the Militia |
| 16-19 | swamp creatures |
| 20-23 | ice soldiers |
| 24 and up | police and civilians |

## Classes

The number at +4 of an object's class record. A class also covers the classes below it: its record (`ClassTable` + 72 x number) says at +8 where they end. Verified: tables.

| Number | What |
|---|---|
| 8 | any character (8 to 12 are characters) |
| 9 | NPC |
| 10 | the Beast |
| 11 | Cole, the player |
| 52 | a shot |
| 61 | a breakable thing |
| 62 | a moving platform |
| 64, 65 | breakable ice, an ice tower |
| 66 | a breakable plant |
| 67 | a gun turret |
| 68 | a vehicle |
| 69 | a helicopter |
| 70, 71 | a piece of a broken thing |
| 72 | a fence |
| 76 | a door |
| 127 | a blast's wave |
| 148 | a trigger area |
| 190 | a camera area |
| 314 | the mission manager |
| 316 | a mission |
| 327 | a train |
| 373 | a skill (a part of a character) |
| 406 | the player's gun skill |
| 408 | the jump skill |
| 420 | the NPC's brain skill |
| 539 | a damage record |
