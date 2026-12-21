local F = PlayerbotGameplayFixture

function F.spearFixtureEvidence(player, mode, phase)
    local left, right = player:getSlotItem(CONST_SLOT_LEFT), player:getSlotItem(CONST_SLOT_RIGHT)
    local hand = left and left:getId() == F.spearItemId and left or right and right:getId() == F.spearItemId and right
    print(string.format('{"component":"playerbot","event":"spear_fixture","source":"lua_setup_verifier",' ..
        '"scenario":"%s","phase":"%s","vocation":%d,"level":%d,"spears":%d,"equipped_spears":%d,' ..
        '"left_item_id":%d,"right_item_id":%d,"carried_gold":%d,"bank_gold":%d,' ..
        '"health":%d,"health_max":%d,"mana":%d,"mana_max":%d,"free_capacity":%d,' ..
        '"health_potions":%d,"mana_potions":%d}',
        mode, phase, player:getVocation():getId(), player:getLevel(), player:getItemCount(F.spearItemId),
        hand and hand:getCount() or 0, left and left:getId() or 0, right and right:getId() or 0,
        player:getMoney(), player:getBankBalance(), player:getHealth(), player:getMaxHealth(),
        player:getMana(), player:getMaxMana(), player:getFreeCapacity(),
        player:getItemCount(F.healthPotionItemId), player:getItemCount(F.manaPotionItemId)))
end

function F.paladinFixtureEvidence(player, mode, phase)
    print(string.format('{"component":"playerbot","event":"paladin_fixture","source":"lua_setup_verifier",' ..
        '"scenario":"%s","phase":"%s","vocation":%d,"level":%d,"health":%d,"health_max":%d,' ..
        '"mana":%d,"health_potions":%d,"mana_potions":%d,"spears":%d,"money":%d,' ..
        '"learned_light":%s,"learned_intense":%s,"learned_ultimate":%s}',
        mode, phase, player:getVocation():getId(), player:getLevel(), player:getHealth(), player:getMaxHealth(),
        player:getMana(), player:getItemCount(F.healthPotionItemId), player:getItemCount(F.manaPotionItemId),
        player:getItemCount(F.spearItemId), player:getMoney() + player:getBankBalance(),
        tostring(player:hasLearnedSpell("Light Healing")), tostring(player:hasLearnedSpell("Intense Healing")),
        tostring(player:hasLearnedSpell("Ultimate Healing"))))
end

function F.setupPaladinSpellFixture(player, mode)
    local training = mode == "paladin_spell_training"
    local bootstrap = mode == "paladin_first_heal_budget"
    local supply = mode == "paladin_supply_restock"
    local restarting = training and player:getStorageValue(F.spellTrainingStorage) == 1
    -- Isolate rewards in setup, not discovery or policy. Restart must not repair state.
    for _, storage in ipairs({F.mainlandRewardStorage, F.economicRewardStorage, F.nestedRewardStorage, F.pickupRewardStorage}) do
        if restarting then
            assert(player:getStorageValue(storage) == 1, "Paladin fixture isolation did not persist: " .. storage)
        else
            assert(player:setStorageValue(storage, 1), "Paladin fixture could not isolate reward " .. storage)
        end
    end
    if restarting then
        assert(player:getVocation():getId() == 3 and player:getLevel() == 9 and
            player:hasLearnedSpell("Light Healing") and player:getMoney() + player:getBankBalance() == 130,
            "Paladin paid spell did not persist")
        F.suppressNearbyMonsters(player:getId())
        F.paladinFixtureEvidence(player, mode, "restart")
        assert(player:setStorageValue(F.fixtureReadyStorage, 1), "Paladin restart could not signal readiness")
        print("PLAYERBOT_GAMEPLAY_TEST PALADIN_SPELL_TRAINING_RESTART_PASS")
        return
    end
    local town = Town(F.thaisTownId)
    assert(town and player:setTown(town) and player:setVocation(3), "Paladin fixture could not select Thais vocation")
    F.selectHealthPotion(player)
    local level = bootstrap and 8 or training and 9 or mode == "paladin_healing_fallback" and 11 or 20
    local experience = Game.getExperienceForLevel(level) - player:getExperience()
    if experience > 0 then player:addExperience(experience) end
    assert(player:getLevel() == level, "Paladin fixture seeded the wrong level")
    assert(player:setCapacity(100000), "Paladin fixture could not fund capacity")
    -- Match the spear fixtures: clear the Knight hands, then equip spear/shield.
    for _, slot in ipairs({CONST_SLOT_LEFT, CONST_SLOT_RIGHT}) do
        local item = player:getSlotItem(slot)
        if item then assert(item:remove(), "Paladin fixture could not clear a hand") end
    end
    F.removeAll(player, F.spearItemId)
    assert(player:addItem(F.spearItemId, bootstrap and 3 or 7, false, 1, CONST_SLOT_LEFT) and
        player:addItem(F.seedShieldId, 1, false, 1, CONST_SLOT_RIGHT), "Paladin fixture could not equip spear/shield")
    F.removeAllHealthPotions(player)
    F.removeAll(player, F.manaPotionItemId)
    F.removeAll(player, F.meatItemId)
    F.removeAll(player, F.saleItemId)
    local healthStock = bootstrap and 0 or supply and 1 or 20
    local manaStock = bootstrap and 0 or supply and 1 or 20
    if healthStock > 0 then assert(player:addItem(F.healthPotionItemId, healthStock), "Paladin fixture could not seed health stock") end
    if manaStock > 0 then assert(player:addItem(F.manaPotionItemId, manaStock), "Paladin fixture could not seed mana stock") end
    assert(player:addItem(F.meatItemId, 2), "Paladin fixture could not seed food")
    assert(player:removeMoney(player:getMoney()) and player:setBankBalance(0) and
        player:addMoney(bootstrap and 1000 or supply and 3000 or 300), "Paladin fixture could not seed funding")
    for _, spell in ipairs({"Light Healing", "Intense Healing", "Ultimate Healing", "Light", "Great Light", "Find Person"}) do
        player:forgetSpell(spell)
    end
    if not training and not bootstrap then
        local spells = mode == "paladin_healing_fallback" and {"Intense Healing"} or
            mode == "paladin_healing_economy" and {"Light Healing", "Intense Healing", "Ultimate Healing"} or {"Light Healing"}
        for _, spell in ipairs(spells) do assert(player:learnSpell(spell), "Paladin fixture could not learn " .. spell) end
    end
    -- One economical cast crosses the recovery boundary. Deeper wounds can
    -- legitimately use the unchanged health-potion fallback during spell cooldown.
    local woundedHealth = mode == "paladin_healing_fallback" and 100 or 119
    assert(player:setMaxHealth(200) and player:setHealth((training or supply or bootstrap) and 200 or woundedHealth) and
        player:setMaxMana(200) and player:addMana((mode == "paladin_mana_healing" and 5 or 200) - player:getMana()),
        "Paladin fixture could not seed health/mana")
    -- Full food timer, but no regeneration gains that could hide a potion or cast.
    player:removeCondition(CONDITION_REGENERATION)
    local food = Condition(CONDITION_REGENERATION, CONDITIONID_DEFAULT)
    food:setParameter(CONDITION_PARAM_TICKS, 1200000)
    assert(player:addCondition(food), "Paladin fixture could not fill the food timer")
    local destination = F.thaisDepotPosition
    if training or supply or bootstrap then
        local npc = Npc(training and "Elane" or "Xodet")
        assert(npc and not npc:isRemoved(), "Paladin fixture could not find its real provider")
        local position = npc:getPosition()
        destination = Position(position.x - 1, position.y, position.z)
    end
    assert(player:teleportTo(destination), "Paladin fixture could not reach its starting tile")
    F.suppressNearbyMonsters(player:getId())
    F.paladinFixtureEvidence(player, mode, "start")
    addEvent(F.verifyPaladinSpellFixture, 100, player:getId(), mode,
        bootstrap and "bootstrap" or training and "purchase" or "recovery", 1800)
    assert(player:setStorageValue(F.fixtureReadyStorage, 1), "Paladin fixture could not signal readiness")
    print("PLAYERBOT_GAMEPLAY_TEST " .. string.upper(mode) .. "_START")
end

function F.PlayerbotThaisLockerDepotId()
    local tile = Tile(Position(32352, 32225, 7))
    assert(tile, "real Thais locker tile is unavailable")
    for _, item in ipairs(tile:getItems() or {}) do
        if isDepot(item:getUniqueId()) then
            local depotId = getDepotId(item:getUniqueId())
            assert(depotId, "real Thais locker depot ID is unavailable")
            return depotId
        end
    end
    error("real Thais locker is unavailable")
end

function F.removeAll(player, itemId)
    local count = player:getItemCount(itemId)
    if count > 0 then
        assert(player:removeItem(itemId, count), "fixture could not remove item " .. itemId)
    end
end

function F.clearBackpack(backpack)
    for _, item in ipairs(backpack:getItems() or {}) do
        assert(item:remove(), "cargo fixture could not clear backpack item " .. item:getId())
    end
end

function F.seedProtectedCargo(backpack, freeSlots, nestedBag)
    assert(backpack:addItem(F.potionItemId, 10), "cargo fixture could not add protected potions")
    assert(backpack:addItem(F.shovelItemId, 1), "cargo fixture could not add the protected shovel")
    if nestedBag then assert(backpack:addItem(ITEM_BAG, 1), "cargo fixture could not add the nested bag") end
    while backpack:getSize() < backpack:getCapacity() - freeSlots do
        assert(backpack:addItem(F.ropeItemId, 1), "cargo fixture could not fill protected slots")
    end
end

function F.selectHealthPotion(player)
    F.potionItemId = player:getVocation():getId() == 0 and F.smallHealthPotionItemId or F.healthPotionItemId
end

function F.removeAllHealthPotions(player)
    F.removeAll(player, F.smallHealthPotionItemId)
    F.removeAll(player, F.healthPotionItemId)
end

function F.restoreRookgaardBaseline(player, acceptSeedBaseline)
    local armor = player:getSlotItem(CONST_SLOT_ARMOR)
    local baselineArmor = armor and (armor:getId() == 2463 or acceptSeedBaseline and armor:getId() == F.seedArmorId)
    if player:getLevel() ~= 8 or player:getVocation():getId() ~= 4 or not baselineArmor then
        return
    end

    assert(player:setVocation(0), "fixture could not restore the vocationless baseline")
    local experience = player:getExperience()
    if experience > 0 then
        assert(player:removeExperience(experience), "fixture could not restore level 1")
    end
    local rookgaard = Town(6)
    assert(rookgaard and player:setTown(rookgaard), "fixture could not restore Rookgaard")
    assert(player:teleportTo(rookgaard:getTemplePosition()), "fixture could not reach the Rookgaard temple")
    for _, slot in ipairs({CONST_SLOT_HEAD, CONST_SLOT_ARMOR, CONST_SLOT_RIGHT, CONST_SLOT_LEFT, CONST_SLOT_LEGS, CONST_SLOT_FEET}) do
        local item = player:getSlotItem(slot)
        if item then
            assert(item:remove(), "fixture could not clear equipment slot " .. slot)
        end
    end
    for _, itemId in ipairs({2457, 2463, 2525, 2376, 2647, 2643}) do
        F.removeAll(player, itemId)
    end
    assert(player:addItem(F.starterArmorId, 1, false, 1, CONST_SLOT_ARMOR), "fixture could not restore starter armor")
    assert(player:addItem(F.starterWeaponId, 1, false, 1, CONST_SLOT_LEFT), "fixture could not restore starter weapon")
    assert(player:getSlotItem(CONST_SLOT_ARMOR) and player:getSlotItem(CONST_SLOT_ARMOR):getId() == F.starterArmorId,
        "fixture did not equip starter armor")
    assert(player:getSlotItem(CONST_SLOT_LEFT) and player:getSlotItem(CONST_SLOT_LEFT):getId() == F.starterWeaponId,
        "fixture did not equip starter weapon")
end

-- Match server/schema/insertPlayerbots.sql, not the Rookgaard starter fixtures.
function F.installSeededHuntLoadout(player, mode)
    assert(player:getLevel() == 8 and player:getVocation():getId() == 4,
        "hunt fixture requires the seeded level-8 Knight")
    local money, bank = player:getMoney(), player:getBankBalance()
    local loadout = {
        {CONST_SLOT_HEAD, 2480}, {CONST_SLOT_ARMOR, F.seedArmorId},
        {CONST_SLOT_RIGHT, F.seedShieldId}, {CONST_SLOT_LEFT, F.seedWeaponId},
        {CONST_SLOT_LEGS, 2468}, {CONST_SLOT_FEET, F.seedBootsId},
    }
    for _, entry in ipairs(loadout) do
        local slot, id = entry[1], entry[2]
        local previous = player:getSlotItem(slot)
        if previous then assert(previous:remove(), "hunt fixture could not clear slot " .. slot) end
        assert(player:addItem(id, 1, false, 1, slot), "hunt fixture could not install seeded item " .. id)
        local equipped = player:getSlotItem(slot)
        assert(equipped and equipped:getId() == id, "hunt fixture did not equip seeded item " .. id)
    end
    for _, entry in ipairs({{SKILL_FIST, 10}, {SKILL_CLUB, 10}, {SKILL_SWORD, 20},
        {SKILL_AXE, 10}, {SKILL_DISTANCE, 10}, {SKILL_SHIELD, 20}, {SKILL_FISHING, 10}}) do
        local skill, level = entry[1], entry[2]
        assert(player:addSkillLevel(skill, level - player:getSkillLevel(skill)),
            "hunt fixture could not restore seeded skill " .. skill)
        assert(player:getSkillLevel(skill) == level and player:getSkillTries(skill) == 0,
            "hunt fixture has the wrong seeded skill " .. skill)
    end
    local backpack = player:getSlotItem(CONST_SLOT_BACKPACK)
    assert(backpack and backpack:getId() == 1988 and player:getItemCount(2120) == 1 and player:getItemCount(2554) == 1,
        "hunt fixture lacks the seeded backpack or tools")
    -- Normal first-login gifts can occupy the ammo slot; do not require a
    -- pristine SQL inventory after firstitems.lua has already run.
    assert(not player:getSlotItem(CONST_SLOT_NECKLACE) and not player:getSlotItem(CONST_SLOT_RING),
        "hunt fixture has unseeded combat accessories")
    assert(player:getMagicLevel() == 0 and player:getMaxMana() == 35 and player:getCapacity() == 47000,
        "hunt fixture has the wrong seeded magic or capacity")
    assert(player:getMoney() == money and player:getBankBalance() == bank, "hunt fixture changed funds")
    print("PLAYERBOT_GAMEPLAY_TEST HUNT_MAINLAND_LOADOUT_PASS " .. mode ..
        " head=2480 armor=2464 right=2530 left=2395 legs=2468 feet=2643 sword=20 shielding=20")
end

F.supplyRecoveryRegisteredMonsters = {}

function F.armSupplyRecoveryIncome(player)
    local position = player:getPosition()
    local incomeRecovery = os.getenv("PLAYERBOT_GAMEPLAY_MODE") == "spear_recovery_income"
    local center = F.supplyRecoveryHuntCenter
    if not incomeRecovery and (position.z ~= center.z or math.abs(position.x - center.x) > 30 or
        math.abs(position.y - center.y) > 30) then
        return
    end
    -- The Paladin case follows whichever region normal selection chooses. Only
    -- corpse income is controlled; movement, target choice and damage stay normal.
    local radius = incomeRecovery and 8 or 30
    for _, creature in ipairs(Game.getSpectators(position, not incomeRecovery, false, radius, radius, radius, radius)) do
        if creature:isMonster() and (incomeRecovery or creature:getName():lower() == "spider") and
            not F.supplyRecoveryRegisteredMonsters[creature:getId()] then
            assert(creature:registerEvent("PlayerbotSupplyRecoveryCorpseDeath"),
                "supply recovery fixture could not arm combat income")
            F.supplyRecoveryRegisteredMonsters[creature:getId()] = true
        end
    end
end

function F.removeNearbyMonsters(player)
    for _, creature in ipairs(Game.getSpectators(player:getPosition(), true, false, 10, 10, 10, 10)) do
        if creature:isMonster() then
            creature:remove()
        end
    end
end

function F.suppressNearbyMonsters(playerId)
    local player = Player(playerId)
    if not player or player:isRemoved() then
        return
    end
    for _, creature in ipairs(Game.getSpectators(player:getPosition(), true, false, 10, 10, 10, 10)) do
        if creature:isMonster() and creature:getName() ~= F.emptyMonsterName and creature:getName() ~= F.lootMonsterName and
            creature:getName() ~= F.nonlootableMonsterName and creature:getName() ~= F.containerDeathItemMonsterName and
            creature:getName() ~= F.valueMonsterName and creature:getName() ~= "Playerbot Food Cap Corpse" and
            creature:getName() ~= F.cargoCoinStackMonsterName and creature:getName() ~= F.spellTargetMonsterName and creature:getName() ~= F.corpseBlockerMonsterName and
            creature:getName() ~= F.defensiveMonsterName and creature:getName() ~= F.meleeChaserName then
            creature:remove()
        end
    end
    addEvent(F.suppressNearbyMonsters, 100, playerId)
end

function F.activateDefensiveMonster(playerId, monsterId)
    local player = Player(playerId)
    local monster = Monster(monsterId)
    assert(player and not player:isRemoved(), "Bot One disappeared before defensive blockers activated")
    assert(monster and monster:selectTarget(player), "defensive blocker could not target Bot One")
end

function F.moveEquipmentProvider(playerId, startX, startY, startZ, attempts)
    local player = Player(playerId)
    assert(player and not player:isRemoved(), "Bot One disappeared before the equipment provider moved")
    local current = player:getPosition()
    if current.x == startX and current.y == startY and current.z == startZ then
        assert(attempts < 200, "Bot One did not start the equipment-provider route")
        addEvent(F.moveEquipmentProvider, 100, playerId, startX, startY, startZ, attempts + 1)
        return
    end

    local provider
    for _, creature in ipairs(Game.getSpectators(current, true, false, 200, 200, 200, 200)) do
        local npc = Npc(creature)
        if npc and npc:getName() == "Cornelia" then
            provider = npc
            break
        end
    end
    assert(provider and not provider:isRemoved(), "equipment provider was unavailable for relocation")
    local origin = provider:getPosition()
    for radius = 7, 10 do
        for x = -radius, radius do
            for y = -radius, radius do
                if math.max(math.abs(x), math.abs(y)) == radius then
                    local destination = Position(origin.x + x, origin.y + y, origin.z)
                    local tile = Tile(destination)
                    if tile and tile:isWalkable() and provider:teleportTo(destination, true) then
                        print("PLAYERBOT_GAMEPLAY_TEST EQUIPMENT_PROVIDER_MOVED " .. provider:getId() .. " " ..
                            origin.x .. ":" .. origin.y .. ":" .. origin.z .. " " ..
                            destination.x .. ":" .. destination.y .. ":" .. destination.z)
                        return
                    end
                end
            end
        end
    end
    error("equipment provider could not be relocated to a walkable tile")
end

function F.removeBlockers(firstId, secondId, thirdId)
    for _, blockerId in ipairs({firstId, secondId, thirdId}) do
        local blocker = Npc(blockerId)
        if blocker then
            blocker:remove()
        end
    end
    print("PLAYERBOT_GAMEPLAY_TEST BLOCKERS_REMOVED")
end

function F.createTemporaryBlockers()
    local blockerPositions = {
        Position(32105, 32194, 8),
        Position(32104, 32195, 8),
        Position(32104, 32194, 8),
    }
    local blockerNames = {"Cipfried", "Seymour", "Tom"}
    local blockerIds = {}
    for index, position in ipairs(blockerPositions) do
        local blocker = Game.createNpc(blockerNames[index], position, true, true)
        assert(blocker, "temporary navigation blocker could not be created")
        blockerIds[#blockerIds + 1] = blocker:getId()
    end
    addEvent(F.removeBlockers, 3000, blockerIds[1], blockerIds[2], blockerIds[3])
end

function F.setupSlottedLoot(player, sellerAvailable)
    local town = Town(F.thaisTownId)
    assert(town and player:setTown(town), "slotted loot fixture could not select Thais")
    assert(player:teleportTo(Position(32345, 32225, 7)), "slotted loot fixture could not reach Naji")
    local left = player:getSlotItem(CONST_SLOT_LEFT)
    local right = player:getSlotItem(CONST_SLOT_RIGHT)
    if left then assert(left:remove(), "slotted loot fixture could not clear the left hand") end
    if right then assert(right:remove(), "slotted loot fixture could not clear the right hand") end
    local weapon = Game.createItem(F.slottedLootItemId, 1)
    assert(weapon and player:addItemEx(weapon, true, CONST_SLOT_LEFT) == RETURNVALUE_NOERROR,
        "slotted loot fixture could not equip its protected weapon")
    local ammo = player:getSlotItem(CONST_SLOT_AMMO)
    local chest = player:getDepotChest(F.PlayerbotThaisLockerDepotId(), true)
    local persistedDeposit = not ammo and chest and chest:getItemCountById(F.slottedLootItemId) == 1
    assert((ammo and ammo:getId() == F.slottedLootItemId) or persistedDeposit,
        "slotted loot fixture did not load mace 2398 in the ammunition slot")
    F.suppressNearbyMonsters(player:getId())
    addEvent(F.verifySlottedLoot, 500, player:getId(), sellerAvailable, 480)
end

-- Issue #376: a level-13 Thais Druid with its rod but no gold, bank balance or
-- potions must earn its way back from a normally selected hunt.
F.snakebiteRodItemId = 2182

function F.setupBrokeDruid(player, mode)
    local thais = Town(F.thaisTownId)
    assert(thais and player:setTown(thais) and player:setVocation(2), "broke Druid fixture could not select a Thais Druid")
    F.selectHealthPotion(player)
    local experience = Game.getExperienceForLevel(13) - player:getExperience()
    if experience > 0 then player:addExperience(experience) end
    assert(player:getLevel() == 13, "broke Druid fixture seeded the wrong level")
    for _, slot in ipairs({CONST_SLOT_LEFT, CONST_SLOT_RIGHT}) do
        local item = player:getSlotItem(slot)
        if item then assert(item:remove(), "broke Druid fixture could not clear a hand") end
    end
    F.removeAll(player, F.snakebiteRodItemId)
    assert(player:addItem(F.seedShieldId, 1, false, 1, CONST_SLOT_RIGHT), "broke Druid fixture could not equip the shield")
    assert(player:addItem(F.snakebiteRodItemId, 1, false, 1, CONST_SLOT_LEFT), "broke Druid fixture could not equip the rod")
    F.removeAllHealthPotions(player)
    F.removeAll(player, F.manaPotionItemId)
    if player:getMoney() > 0 then assert(player:removeMoney(player:getMoney())) end
    assert(player:setBankBalance(0))
    assert(player:setMaxHealth(210) and player:setHealth(210) and player:setMaxMana(185) and
        player:addMana(185 - player:getMana()), "broke Druid fixture could not seed health/mana")
    assert(player:teleportTo(F.thaisDepotPosition), "broke Druid fixture could not reach the Thais depot")
    local left = player:getSlotItem(CONST_SLOT_LEFT)
    assert(player:getMoney() == 0 and player:getBankBalance() == 0 and player:getItemCount(F.healthPotionItemId) == 0 and
        player:getItemCount(F.manaPotionItemId) == 0 and left and left:getId() == F.snakebiteRodItemId,
        "broke Druid fixture must start broke, without potions and with its rod")
    print(string.format('{"component":"playerbot","event":"broke_druid_fixture","source":"lua_setup_verifier",' ..
        '"scenario":"%s","vocation":%d,"level":%d,"left_item_id":%d,"carried_gold":%d,"bank_gold":%d,' ..
        '"health":%d,"mana":%d,"health_potions":%d,"mana_potions":%d}',
        mode, player:getVocation():getId(), player:getLevel(), left:getId(), player:getMoney(),
        player:getBankBalance(), player:getHealth(), player:getMana(), player:getItemCount(F.healthPotionItemId),
        player:getItemCount(F.manaPotionItemId)))
    local function verifyIncome(id, attempts)
        local bot = Player(id)
        assert(bot, "broke Druid disappeared")
        if bot:getMoney() + bot:getBankBalance() > 0 then
            print("PLAYERBOT_GAMEPLAY_TEST " .. mode:upper() .. "_INCOME_PASS")
            io.flush()
            return
        end
        assert(attempts > 0, "broke Druid did not earn money")
        addEvent(verifyIncome, 1000, id, attempts - 1)
    end
    addEvent(verifyIncome, 1000, player:getId(), 3600)
    print("PLAYERBOT_GAMEPLAY_TEST " .. mode:upper() .. "_START")
    io.flush()
end
