local F = PlayerbotGameplayFixture

-- World.otbm: the depot at (32105,32195,8) is a stall opening north onto
-- the hall. Its eastern neighbors are walls/stalls, not an open westward route.
-- Start in the hall at (32105,32191,8), with four attackers north/west and
-- the verified straight southward route into the stall left empty.
function F.prepareTransitReturn(player)
    F.suppressNearbyMonsters(player:getId())
    local origin = Position(F.depotPosition.x, F.depotPosition.y - 4, F.depotPosition.z)
    local offsets = {{-1, -1}, {0, -1}, {1, -1}, {-1, 0}}
    for y = origin.y, F.depotPosition.y do
        local tile = Tile(Position(origin.x, y, origin.z))
        assert(tile and tile:isWalkable(), "transit fixture requires an open southward depot route")
    end
    for _, offset in ipairs(offsets) do
        local tile = Tile(Position(origin.x + offset[1], origin.y + offset[2], origin.z))
        assert(tile and tile:isWalkable(), "transit fixture requires four adjacent attacker tiles")
    end
    assert(player:teleportTo(origin), "transit fixture could not place Bot One")
    local ids = {}
    for _, offset in ipairs(offsets) do
        local monster = Game.createMonster(F.defensiveMonsterName,
            Position(origin.x + offset[1], origin.y + offset[2], origin.z), true, true)
        assert(monster and monster:selectTarget(player), "transit attacker could not target Bot One")
        ids[#ids + 1] = monster:getId()
    end
    print("PLAYERBOT_GAMEPLAY_TEST TRANSIT_RETURN_START " .. origin.x .. " " .. origin.y .. " " .. origin.z)
    addEvent(F.verifyTransitReturn, 100, player:getId(), ids, 0)
end

function F.verifyTransitReturn(playerId, ids, attempts)
    local player = Player(playerId)
    assert(player and not player:isRemoved(), "transit fixture lost Bot One")
    for _, id in ipairs(ids) do
        local monster = Monster(id)
        assert(monster and monster:getHealth() == monster:getMaxHealth(), "transit optional attacker was attacked")
    end
    local position = player:getPosition()
    if position.x == F.depotPosition.x and position.y == F.depotPosition.y and position.z == F.depotPosition.z then
        print("PLAYERBOT_GAMEPLAY_TEST TRANSIT_RETURN_STATE_PASS")
        return
    end
    assert(attempts < 299, "transit crowd prevented depot arrival within 30 seconds")
    addEvent(F.verifyTransitReturn, 100, playerId, ids, attempts + 1)
end

local function walkableReach(origin, blocked, limit)
    local key = function(p) return p.x .. "," .. p.y end
    local seen, queue = {[key(origin)] = true}, {origin}
    for _, p in ipairs(blocked) do seen[key(p)] = true end
    local index = 1
    while queue[index] and #queue <= limit do
        local from = queue[index]
        index = index + 1
        for dx = -1, 1 do
            for dy = -1, 1 do
                local next = Position(from.x + dx, from.y + dy, from.z)
                if not seen[key(next)] then
                    seen[key(next)] = true
                    local tile = Tile(next)
                    if tile and tile:isWalkable() then queue[#queue + 1] = next end
                end
            end
        end
    end
    return #queue
end

-- #377: Bot One returns to the Carlin depot from a two-tile pocket whose only
-- exit, the passive-blocker doorway, holds a stationary, unpushable monster.
-- World.otbm: the doorway is a closed door (10274) in a north-south wall, and
-- the room west of it continues north. The fixture opens the door and walls
-- the room off north of the bot, which keeps one free tile beside it.
function F.prepareMonsterBlocker(player, mode)
    local town = Town(F.carlinTownId)
    assert(town and player:setTown(town), "monster blocker fixture could not select Carlin")
    local start, neck = F.passiveBlockerStart, F.passiveBlockerDoorway
    local west = Position(start.x - 1, start.y, start.z)
    local door = Tile(neck) and Tile(neck):getItemById(F.pocketClosedDoorItemId)
    if door then assert(door:transform(F.pocketOpenDoorItemId), "monster blocker fixture could not open the doorway") end
    for _, p in ipairs({start, west, neck}) do
        assert(Tile(p) and Tile(p):isWalkable(), "monster blocker fixture requires an open pocket and neck")
    end
    for x = start.x - 2, neck.x do
        for y = start.y - 1, start.y + 1 do
            local p = Position(x, y, start.z)
            local tile = Tile(p)
            local kept = y == start.y and x >= west.x
            if not kept and tile and tile:isWalkable() then
                assert(Game.createItem(F.pocketWallItemId, 1, p), "monster blocker fixture could not wall the pocket")
                assert(not Tile(p):isWalkable(), "monster blocker pocket wall does not block")
            end
        end
    end
    assert(walkableReach(start, {neck}, 8) == 2, "monster blocker pocket is not sealed apart from its neck")
    assert(walkableReach(neck, {start, west}, 64) > 32, "monster blocker neck does not lead out of the pocket")
    assert(player:teleportTo(start), "monster blocker fixture could not reach its start")
    for _, creature in ipairs(Game.getSpectators(start, true, false, 10, 10, 10, 10)) do
        if creature:isMonster() then creature:remove() end
    end
    local unclearable = mode == "monster_blocker_unclearable"
    local blocker = Game.createMonster(unclearable and F.unclearableNeckBlockerName or F.neckBlockerName, neck, true, true)
    assert(blocker and blocker:getPosition() == neck, "monster blocker fixture could not hold the neck")
    if not unclearable then
        assert(blocker:selectTarget(player), "monster blocker could not target Bot One")
    end
    print("PLAYERBOT_GAMEPLAY_TEST MONSTER_BLOCKER_START " .. blocker:getId() .. " " .. mode)
end

function F.removeTargetSelectionCompetitor(monsterId)
	local monster = Monster(monsterId)
	if monster and not monster:isRemoved() then monster:remove() end
end

function F.spawnDefensiveMonsters(playerId)
    local player = Player(playerId)
    assert(player and not player:isRemoved(), "Bot One disappeared before defensive combat test spawn")
    local origin = player:getPosition()
    local spawned = 0
    for _, position in ipairs({
        Position(origin.x + 1, origin.y, origin.z),
        Position(origin.x, origin.y + 1, origin.z),
        Position(origin.x - 1, origin.y, origin.z),
        Position(origin.x, origin.y - 1, origin.z),
        Position(origin.x + 1, origin.y + 1, origin.z),
        Position(origin.x + 1, origin.y - 1, origin.z),
        Position(origin.x - 1, origin.y + 1, origin.z),
        Position(origin.x - 1, origin.y - 1, origin.z),
    }) do
        local tile = Tile(position)
        if tile and tile:isWalkable() then
            local monster = Game.createMonster(F.defensiveMonsterName, position, true, true)
            assert(monster, "defensive blocker could not be created")
            addEvent(F.activateDefensiveMonster, 2000, playerId, monster:getId())
            spawned = spawned + 1
        end
    end
    assert(spawned >= 1, "no adjacent defensive blocker could be created")
    print("PLAYERBOT_GAMEPLAY_TEST DEFENSIVE_BLOCKERS_SPAWNED " .. spawned)
end

function F.spawnTargetPriorityAttacker(playerId, targetId)
    local player = Player(playerId)
    local target = Monster(targetId)
	assert(player and not player:isRemoved(), "Bot One disappeared before target priority test")
	assert(target and not target:isRemoved(), "target priority fixture lost its initial target")
	local origin = player:getPosition()
	assert(target:teleportTo(Position(origin.x + 4, origin.y, origin.z), true),
        "target priority fixture could not move its initial target")
	target:setTarget(nil)
	target:setIdle(true)
	local attackerIds = {}
	for _, position in ipairs({
		Position(origin.x + 1, origin.y, origin.z),
		Position(origin.x, origin.y + 1, origin.z),
		Position(origin.x - 1, origin.y, origin.z),
		Position(origin.x, origin.y - 1, origin.z),
    }) do
        local tile = Tile(position)
        if tile and tile:isWalkable() then
			local attacker = Game.createMonster(F.defensiveMonsterName, position, true, true)
			assert(attacker and attacker:selectTarget(player), "target priority attacker could not target Bot One")
			table.insert(attackerIds, attacker:getId())
			if #attackerIds == 2 then break end
        end
    end
	assert(#attackerIds == 2, "target priority fixture found fewer than two adjacent attacker positions")
	print("PLAYERBOT_GAMEPLAY_TEST TARGET_PRIORITY_ATTACKERS " .. targetId .. " " .. attackerIds[1] .. " " .. attackerIds[2])
end

function F.cleanupDeathMonster()
    local monster = F.deathMonsterId ~= 0 and Monster(F.deathMonsterId) or nil
    if monster and not monster:isRemoved() then
        assert(monster:remove(), "death fixture could not remove its previous killer")
    end
    F.deathMonsterId = 0
end

function F.spawnDeathMonster(playerId)
    local player = Player(playerId)
    assert(player and not player:isRemoved(), "Bot One disappeared before death telemetry test")
    local origin = player:getPosition()
    for _, position in ipairs({
        Position(origin.x + 1, origin.y, origin.z),
        Position(origin.x, origin.y + 1, origin.z),
        Position(origin.x - 1, origin.y, origin.z),
        Position(origin.x, origin.y - 1, origin.z),
    }) do
        local tile = Tile(position)
        if tile and tile:isWalkable() then
            local monster = Game.createMonster(F.deathMonsterName, position, true, true)
            assert(monster, "death test monster could not spawn")
            F.deathMonsterId = monster:getId()
            assert(monster:selectTarget(player), "death test monster could not target Bot One")
            print("PLAYERBOT_GAMEPLAY_TEST DEATH_THREAT_SPAWNED")
            return
        end
    end
    error("no adjacent tile was available for death telemetry test monster")
end

function F.spawnSpellTarget(playerId)
    local player = Player(playerId)
    assert(player and not player:isRemoved(), "Bot One disappeared before spell target spawn")
    local origin = player:getPosition()
    for _, position in ipairs({
        Position(origin.x + 1, origin.y, origin.z),
        Position(origin.x, origin.y + 1, origin.z),
        Position(origin.x - 1, origin.y, origin.z),
        Position(origin.x, origin.y - 1, origin.z),
    }) do
        local tile = Tile(position)
        if tile and tile:isWalkable() then
            local monster = Game.createMonster(F.spellTargetMonsterName, position, true, true)
            assert(monster, "spell-use fixture could not create a target")
            F.spellTargetId = monster:getId()
            print("PLAYERBOT_GAMEPLAY_TEST SPELL_TARGET_SPAWNED " .. F.spellTargetId)
            return
        end
    end
    error("no adjacent tile was available for the spell-use target")
end

function F.triggerSpellRecoveryPreemption(playerId)
    local player = Player(playerId)
    assert(player and not player:isRemoved(), "Bot One disappeared before spell recovery preemption")
    assert(player:addMana(200 - player:getMana()), "spell-use fixture could not restore recovery mana")
    assert(player:setHealth(110), "spell-use fixture could not trigger emergency recovery")
    if F.spellCalibrationFixture then
        addEvent(F.verifyBerserkSingleTarget, 500, playerId, 80)
    end
    print("PLAYERBOT_GAMEPLAY_TEST SPELL_RECOVERY_PREEMPTION_TRIGGERED")
end

function F.placeSpellTarget(player, target, positions)
    if not target or target:isRemoved() then
        return false
    end
    local origin = player:getPosition()
    for _, offset in ipairs(positions) do
        local position = Position(origin.x + offset[1], origin.y + offset[2], origin.z)
        local tile = Tile(position)
        if tile and tile:isWalkable() and target:teleportTo(position, true) then
            return true
        end
    end
    return false
end

function F.keepSpellTargetAdjacent(player, target)
    return F.placeSpellTarget(player, target, {{1, 0}, {0, 1}, {-1, 0}, {0, -1}})
end

function F.waitForSpellAttackTarget(playerId, attempts)
    local player = Player(playerId)
    local target = F.spellTargetId ~= 0 and Monster(F.spellTargetId) or nil
    local attacked = player and player:getTarget() or nil
    assert(player and not player:isRemoved(), "Bot One disappeared before spell target acquisition")
    if target and attacked and attacked:getId() == target:getId() then
        addEvent(F.triggerSpellRecoveryPreemption, 1800, playerId)
        return
    end
    assert(target and not target:isRemoved(), "spell-use fixture target was removed before acquisition")
    assert(F.keepSpellTargetAdjacent(player, target), "spell-use fixture could not keep its target adjacent")
    if attempts > 0 then
        addEvent(F.waitForSpellAttackTarget, 250, playerId, attempts - 1)
        return
    end
    error("spell-use fixture did not establish an attacked target")
end

function F.prepareSpellRecoveryPreemption(playerId)
    local player = Player(playerId)
    assert(player and not player:isRemoved(), "Bot One disappeared before spell target preparation")
    assert(player:addMana(50 - player:getMana()), "spell-use fixture could not reserve too little mana for offense")
    F.spawnSpellTarget(playerId)
    addEvent(F.waitForSpellAttackTarget, 250, playerId, 120)
end

function F.waitForSpellSupport(playerId, attempts)
    local player = Player(playerId)
    assert(player and not player:isRemoved(), "Bot One disappeared before spell support")
    if not player:hasCondition(CONDITION_HASTE) and attempts > 0 then
        addEvent(F.waitForSpellSupport, 250, playerId, attempts - 1)
        return
    end
    assert(player:hasCondition(CONDITION_HASTE), "spell-use fixture did not apply Haste before low-mana combat")
    F.spellSupportObserved = true
    F.prepareSpellRecoveryPreemption(playerId)
end

function F.restoreLightHealing(playerId)
    local player = Player(playerId)
    assert(player and not player:isRemoved(), "Bot One disappeared before Light Healing restoration")
    assert(player:learnSpell("Light Healing"), "spell-use fixture could not restore Light Healing")
end

function F.triggerSpellFallback(playerId)
    local player = Player(playerId)
    assert(player and not player:isRemoved(), "Bot One disappeared before spell fallback")
    assert(player:forgetSpell("Light Healing"), "spell-use fixture could not forget Light Healing")
    assert(player:addItem(F.potionItemId, 1), "spell-use fixture could not preserve the potion reserve")
    assert(player:setHealth(110), "spell-use fixture could not trigger spell fallback")
    print("PLAYERBOT_GAMEPLAY_TEST SPELL_FALLBACK_TRIGGERED")
end

function F.cleanupSpellTargets()
    for _, targetId in ipairs({F.spellTargetId, F.spellSecondaryTargetId}) do
        local target = targetId ~= 0 and Monster(targetId) or nil
        if target and not target:isRemoved() then
            target:remove()
        end
    end
    F.spellTargetId = 0
    F.spellSecondaryTargetId = 0
end

-- The harness releases this DB-only marker after observing service_discovered on
-- the second recovered controller. Read SQL, not the player's cached storage.
-- The wait has no attempt cap: the harness reacts in wall time while unbounded
-- simulation speed burns game time per poll, so a game-time cap expires first.
-- The harness timeout fails a scenario whose marker never arrives.
function F.waitForDeathService(playerId)
    local player = Player(playerId)
    assert(player and not player:isRemoved(), "Bot One disappeared while waiting for recovered service")
    local marker = db.storeQuery("SELECT `value` FROM `player_storage` WHERE `player_id` = " ..
        player:getGuid() .. " AND `key` = " .. F.fixtureReadyStorage)
    local ready = false
    if marker ~= false then
        ready = result.getNumber(marker, "value") == 1
        result.free(marker)
    end
    if ready then
        F.prepareDeath(playerId)
        return
    end
    addEvent(F.waitForDeathService, 250, playerId)
end

function F.prepareDeath(playerId)
    local player = Player(playerId)
    assert(player and not player:isRemoved(), "Bot One disappeared before death recovery setup")
    assert(player:teleportTo(F.depotPosition), "death recovery fixture could not leave the temple protection zone")
    F.removeNearbyMonsters(player)
    F.spawnDeathMonster(playerId)
end

function F.spawnCorpseMonster(playerId, monsterName)
    local player = Player(playerId)
    assert(player and not player:isRemoved(), "Bot One disappeared before corpse test spawn")
    local origin = player:getPosition()
    local candidates = {
        Position(origin.x + 1, origin.y, origin.z),
        Position(origin.x, origin.y + 1, origin.z),
        Position(origin.x - 1, origin.y, origin.z),
        Position(origin.x, origin.y - 1, origin.z),
    }
    for _, position in ipairs(candidates) do
        local tile = Tile(position)
        if tile and tile:isWalkable() then
            local monster = Game.createMonster(monsterName, position, true, true)
            assert(monster, "corpse test monster could not be created: " .. monsterName)
            if monsterName == F.emptyMonsterName or monsterName == F.lootMonsterName or
                monsterName == F.containerDeathItemMonsterName or monsterName == F.cargoCoinStackMonsterName then
                -- These cases test proactive corpse looting, not defensive combat.
                monster:setTarget(nil)
                monster:setIdle(true)
            end
            if monsterName == F.cargoCoinStackMonsterName then
                assert(monster:registerEvent("PlayerbotCargoCorpseDeath"),
                    "partial cargo monster could not register its death event")
            end
            print("PLAYERBOT_GAMEPLAY_TEST SPAWNED " .. monsterName)
            return
        end
    end
    error("no adjacent tile was available for corpse test monster")
end

function F.PlayerbotSpawnInaccessibleCorpseMonster(playerId)
    local player = Player(playerId)
    assert(player and not player:isRemoved(), "Bot One disappeared before inaccessible corpse spawn")
    local origin = player:getPosition()
    for _, position in ipairs({
        Position(origin.x + 1, origin.y, origin.z),
        Position(origin.x, origin.y + 1, origin.z),
        Position(origin.x - 1, origin.y, origin.z),
        Position(origin.x, origin.y - 1, origin.z),
    }) do
        local tile = Tile(position)
        if tile and tile:isWalkable() then
            local monster = Game.createMonster(F.lootMonsterName, position, true, true)
            assert(monster and monster:registerEvent("PlayerbotInaccessibleCorpseDeath"),
                "inaccessible corpse monster could not register its death event")
            print("PLAYERBOT_GAMEPLAY_TEST CORPSE_INACCESSIBLE_START")
            return
        end
    end
    error("no adjacent tile was available for inaccessible corpse test monster")
end

function F.spawnDepartureDefensiveThreat(playerId)
    local player = Player(playerId)
    assert(player and not player:isRemoved(), "Bot One disappeared before departure defensive combat")
    local origin = player:getPosition()
    for _, position in ipairs({
        Position(origin.x + 1, origin.y, origin.z),
        Position(origin.x, origin.y + 1, origin.z),
        Position(origin.x - 1, origin.y, origin.z),
        Position(origin.x, origin.y - 1, origin.z),
    }) do
        local tile = Tile(position)
        if tile and tile:isWalkable() then
            local monster = Game.createMonster(F.defensiveMonsterName, position, true, true)
            assert(monster and monster:selectTarget(player), "departure defensive threat could not target Bot One")
            print("PLAYERBOT_GAMEPLAY_TEST ORACLE_DEPARTURE_DEFENSIVE_THREAT_SPAWNED")
            return
        end
    end
    error("no adjacent tile was available for the departure defensive threat")
end

function F.prepareLevelEightCombat(player)
    local targetExperience = Game.getExperienceForLevel(8) - 1
    assert(player:getExperience() < targetExperience, "level-eight combat fixture expected a low-level player")
    player:addExperience(targetExperience - player:getExperience())
    assert(player:getLevel() == 7, "level-eight combat fixture could not prepare level 7")
    assert(player:teleportTo(F.depotPosition), "level-eight combat fixture could not leave the temple")
    F.removeNearbyMonsters(player)
    F.spawnCorpseMonster(player:getId(), F.levelEightMonsterName)
    addEvent(F.spawnDepartureDefensiveThreat, 2500, player:getId())
    addEvent(F.verifyOracleDeparture, 500, player:getId(), 360)
    print("PLAYERBOT_GAMEPLAY_TEST ORACLE_LEVEL_EIGHT_INTERRUPT_START")
end
