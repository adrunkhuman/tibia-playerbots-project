local F = PlayerbotGameplayFixture

F.login = CreatureEvent("zzPlayerbotGameplayRegression")

function F.login.onLogin(player)
    if player:getName() ~= F.botName then
        return true
    end

	local mode = os.getenv("PLAYERBOT_GAMEPLAY_MODE") or "cycle"
    -- These two cases target pickupRewardStorage, not the other named reward
    -- fixtures. Keep the finite fixture set isolated without filtering map discovery.
    if mode == "progression" or mode == "arbitration" then
        local restarting = mode == "progression" and player:getStorageValue(F.pickupRewardStorage) == 1
        for _, storage in ipairs({F.mainlandRewardStorage, F.economicRewardStorage, F.nestedRewardStorage}) do
            if restarting then
                assert(player:getStorageValue(storage) == 1,
                    "fixture did not persist competing reward isolation: " .. storage)
            else
                assert(player:setStorageValue(storage, 1),
                    "fixture could not suppress competing reward: " .. storage)
            end
        end
    -- The nearby currency reward otherwise consumes the magic-training window
    -- or preempts the intended readiness work. Leave these cases' other rewards alone.
    elseif mode == "readiness_low_wealth" or mode == "magic_training_progression" or
        mode == "magic_training_haste" or mode == "magic_training_great_light" or mode == "magic_training_light" or
        mode == "magic_training_refresh" or mode == "magic_training_failed" or mode == "magic_training_restart" or
        mode == "magic_training_hunt" or mode == "magic_training_post_hunt" or mode == "magic_training_post_hunt_no_overflow" then
        local restarting = mode == "magic_training_restart" and player:getStorageValue(50098) == 1
        if restarting then
            assert(player:getStorageValue(F.economicRewardStorage) == 1,
                "fixture did not persist the claimed nearby currency reward")
        else
            assert(player:setStorageValue(F.economicRewardStorage, 1),
                "fixture could not suppress the nearby currency reward")
        end
    end
	F.selectHealthPotion(player)
    if mode == "recovery_fists" or mode == "recovery_melee" then
        F.setupRecoveryLoadout(player)
        return true
    end
    if mode == "raid_travel" or mode == "raid_recovery" or mode == "raid_trapped" or mode == "raid_unarmed_escape" then
        F.setupRaidTravel(player)
        return true
    end
    if mode == "bridge_route" then
        F.setupBridgeRoute(player)
        return true
    end
    if mode == "broke_druid" then
        F.setupBrokeDruid(player, mode)
        return true
    end
    assert(mode == "transit_return" or mode == "mainland" or mode == "carlin_local_service" or mode == "cycle" or mode == "depot" or mode == "depot_risk_fallback" or mode == "slotted_loot_seller" or mode == "slotted_loot_no_seller" or mode == "sell_loot" or mode == "sell_loot_remote_depot" or mode == "navigation" or mode == "navigation_recovery" or mode == "carlin_service_route" or mode == "passive_blocker" or mode == "monster_blocker" or mode == "monster_blocker_unclearable" or mode == "mutable_portal_route" or mode == "patrol_recovery" or mode == "target_approach" or mode == "target_approach_unreachable" or mode == "target_attacker_priority" or mode == "ranged_position" or mode == "ranged_position_corner" or mode == "ranged_position_control" or mode == "hunt_area_arrival" or mode == "remote_hunt" or mode == "corpse" or mode == "corpse_detour" or mode == "corpse_inaccessible" or mode == "death" or mode == "healing" or mode == "mana_potion" or mode == "spell_use" or
        mode == "healing_resupply" or mode == "value" or mode == "cargo_currency" or mode == "cargo_partial" or
        mode == "cargo_nested" or mode == "cargo_protected" or mode == "progression" or mode == "progression_bundle" or
        mode == "progression_nested" or mode == "progression_resume" or mode == "progression_nested_resume" or
        mode == "progression_space" or mode == "arbitration" or mode == "arbitration_interrupt" or mode == "departure" or
        mode == "departure_interrupt" or mode == "departure_recovery" or mode == "spell_training" or
        mode == "spell_training_shortlist" or mode == "spell_training_low_supplies" or
        mode == "spell_training_low_supplies_unaffordable" or mode == "stamina_bonus" or
        mode == "stamina_boundary" or mode == "stamina_normal" or mode == "hunt_planning" or mode == "supply_recovery" or mode == "spell_calibration" or
        mode == "readiness_ready" or mode == "adaptive_challenge" or mode == "readiness_upgrade" or
        mode == "readiness_upgrade_full_bag" or mode == "readiness_missing_weapon" or mode == "readiness_supplies" or mode == "readiness_no_food" or
        mode == "readiness_low_wealth" or mode == "readiness_food_capacity" or mode == "readiness_retention" or
        mode == "equipment_shadow" or mode == "equipment_shadow_unaffordable" or mode == "equipment_shadow_no_upgrade" or
        mode == "equipment_buy" or mode == "equipment_buy_resume" or mode == "equipment_buy_space" or
        mode == "equipment_buy_provider_moved" or mode == "equipment_buy_unfunded_armor" or
        mode == "equipment_buy_provider_unreachable" or
        mode == "equipment_buy_rejected" or mode == "equipment_buy_spear" or mode == "spear_unfunded" or
        mode == "spear_mirrored" or mode == "equipment_tools" or
        mode == "equipment_tools_nested" or mode == "mainland_reward" or mode == "magic_training_haste" or
        mode == "magic_training_great_light" or mode == "magic_training_light" or mode == "magic_training_refresh" or
        mode == "magic_training_reserve" or mode == "magic_training_failed" or mode == "magic_training_service" or
        mode == "magic_training_progression" or mode == "magic_training_hunt" or mode == "magic_training_pz" or
        mode == "magic_training_exact_full" or mode == "magic_training_restart" or mode == "magic_training_absent" or
        mode == "magic_training_expired" or mode == "magic_training_post_hunt" or mode == "magic_training_post_hunt_no_overflow" or
        mode == "svargrond_local_route_recovery" or mode == "navigation_fare_rejection" or
        mode == "navigation_risk_rejection" or mode == "door_passages" or mode == "spear_restock" or mode == "spear_restock_scaled" or
        mode == "spear_break" or mode == "spear_last_break" or mode == "spear_recovery_income" or mode == "paladin_spell_training" or mode == "paladin_first_heal_budget" or mode == "paladin_healing_economy" or
        mode == "paladin_mana_healing" or mode == "paladin_healing_fallback" or mode == "paladin_supply_restock",
        "unknown PLAYERBOT_GAMEPLAY_MODE: " .. mode)
    if mode == "equipment_shadow" or mode == "equipment_shadow_unaffordable" or mode == "equipment_shadow_no_upgrade" or
        mode == "equipment_buy" or mode == "equipment_buy_resume" or mode == "equipment_buy_space" or
        mode == "equipment_buy_provider_moved" or mode == "equipment_buy_provider_unreachable" or
        mode == "equipment_buy_rejected" or mode == "equipment_tools" or
        mode == "equipment_tools_nested" or mode == "equipment_buy_unfunded_armor" then
        if mode ~= "equipment_buy_provider_moved" then
            local thais = Town(F.thaisTownId)
            assert(thais and player:setTown(thais) and player:teleportTo(thais:getTemplePosition()),
                "equipment fixture could not select Thais")
        end
        assert(player:getLevel() == 8 and player:getVocation():getId() == 4,
            "equipment fixture did not load the level-8 mainland vocation")
        if mode == "equipment_tools" or mode == "equipment_tools_nested" then
            local nested = mode == "equipment_tools_nested"
            F.removeAll(player, F.ropeItemId)
            F.removeAll(player, F.shovelItemId)
            F.removeAll(player, ITEM_GOLD_COIN)
            local backpack = player:getSlotItem(CONST_SLOT_BACKPACK)
            assert(backpack and backpack:getId() == ITEM_BACKPACK and backpack:getSize() + 2 <= backpack:getCapacity(),
                "tool fixture requires two free standard-backpack slots")
            if nested then
                local toolBag = backpack:addItem(ITEM_BAG, 1)
                assert(toolBag and toolBag:addItem(F.ropeItemId, 1), "tool fixture could not place the rope in a nested bag")
            end
            assert(player:setCapacity(100000) and backpack:addItem(ITEM_GOLD_COIN, 100),
                "tool fixture could not fund the normal shop purchases")
            assert(player:setBankBalance(1000), "tool fixture could not preserve the survival budget")
            F.removeAll(player, F.potionItemId)
            assert(player:addItem(F.potionItemId, 10), "tool fixture could not normalize healing supplies")
            F.suppressNearbyMonsters(player:getId())
            addEvent(F.verifyToolReplenishment, 500, player:getId(), 480, nested)
            assert(player:setStorageValue(F.fixtureReadyStorage, 1), "tool fixture could not signal readiness")
            print("PLAYERBOT_GAMEPLAY_TEST EQUIPMENT_TOOLS" .. (nested and "_NESTED" or "") .. "_START")
            return true
        end
        local currentLeft = player:getSlotItem(CONST_SLOT_LEFT)
        local currentRight = player:getSlotItem(CONST_SLOT_RIGHT)
        if mode == "equipment_buy" and ((currentLeft and currentLeft:getId() == F.equipmentPurchaseItemId) or
            (currentRight and currentRight:getId() == F.equipmentPurchaseItemId)) then
            assert(player:getItemCount(F.starterWeaponId) == 1 and player:getMoney() + player:getBankBalance() == 100,
                "equipment purchase restart did not preserve equipment and economy")
            assert(player:setStorageValue(F.fixtureReadyStorage, 2), "equipment restart fixture could not signal completion")
            print("PLAYERBOT_GAMEPLAY_TEST EQUIPMENT_BUY_RESTART_PASS")
            return true
        end
        for _, slot in ipairs({CONST_SLOT_HEAD, CONST_SLOT_ARMOR, CONST_SLOT_RIGHT, CONST_SLOT_LEFT, CONST_SLOT_LEGS, CONST_SLOT_FEET}) do
            local item = player:getSlotItem(slot)
            if item then assert(item:remove(), "equipment fixture could not clear slot " .. slot) end
        end
        for _, itemId in ipairs({2457, 2463, 2525, 2376, 2647, 2643, F.starterArmorId, F.starterWeaponId,
            F.equipmentPurchaseItemId, 2468, F.movedProviderPurchaseItemId, F.spearItemId}) do
            F.removeAll(player, itemId)
        end
        for _, equipment in ipairs({
            {2457, CONST_SLOT_HEAD}, {2463, CONST_SLOT_ARMOR}, {2525, CONST_SLOT_RIGHT},
            {mode == "equipment_buy_provider_moved" and 2468 or 2647, CONST_SLOT_LEGS}, {2643, CONST_SLOT_FEET}
        }) do
            assert(player:addItem(equipment[1], 1, false, 1, equipment[2]),
                "equipment fixture could not restore slot " .. equipment[2])
        end
        local fixtureWeaponId = mode == "equipment_buy_provider_moved" and 2376 or F.starterWeaponId
        assert(player:addItem(fixtureWeaponId, 1, false, 1, CONST_SLOT_LEFT),
            "equipment fixture could not equip the starter weapon")
        F.removeAll(player, F.potionItemId)
        -- Equipment spending must start with the full level-8 recovery stock,
        -- so the protected reserve stays at 100 gold rather than funding a restock.
        assert(player:addItem(F.potionItemId, 20), "equipment fixture could not normalize healing supplies")
        if mode == "equipment_buy_provider_moved" or mode == "equipment_shadow_unaffordable" then
            -- Keep provider movement and affordability independent of upgrade weight.
            assert(player:setCapacity(100000), "equipment fixture could not reserve upgrade capacity")
        end
        if mode == "equipment_buy_provider_moved" then
            for _, spellName in ipairs({"Find Person", "Light"}) do
                if not player:hasLearnedSpell(spellName) then
                    assert(player:learnSpell(spellName), "moving-provider fixture could not suppress spell training")
                end
            end
        end
        if mode == "equipment_buy_space" then
            for _, slot in ipairs({CONST_SLOT_HEAD, CONST_SLOT_ARMOR, CONST_SLOT_RIGHT, CONST_SLOT_LEGS, CONST_SLOT_FEET}) do
                local item = player:getSlotItem(slot)
                if item then assert(item:remove(), "equipment storage fixture could not clear slot " .. slot) end
            end
            assert(player:addItem(F.starterArmorId, 1, false, 1, CONST_SLOT_ARMOR),
                "equipment storage fixture could not equip the starter armor")
        elseif mode == "equipment_shadow_no_upgrade" then
            local left = player:getSlotItem(CONST_SLOT_LEFT)
            local right = player:getSlotItem(CONST_SLOT_RIGHT)
            assert(left and left:remove() and right and right:remove(),
                "equipment shadow fixture could not clear the one-handed loadout")
            -- A level-8-legal two-handed weapon; an unwieldable one would be a readiness gap.
            assert(player:addItem(F.broadswordItemId, 1, false, 1, CONST_SLOT_LEFT),
                "equipment shadow fixture could not equip the broadsword")
        elseif mode == "equipment_buy_unfunded_armor" then
            local armor = player:getSlotItem(CONST_SLOT_ARMOR)
            assert(armor and armor:remove(), "unfunded armor fixture could not strip the armor")
        end
        assert(player:setBankBalance(100), "equipment fixture could not normalize the bank balance")
        if mode == "equipment_shadow" or mode == "equipment_shadow_no_upgrade" then
            local backpack = player:getSlotItem(CONST_SLOT_BACKPACK)
            assert(backpack and backpack:addItem(2152, 20), "equipment shadow fixture could not add surplus money")
        elseif mode == "equipment_shadow_unaffordable" then
            F.removeAll(player, ITEM_GOLD_COIN)
        elseif mode == "equipment_buy_unfunded_armor" then
            -- Bot Four after its deaths: 42 gold total, far below the 100 gold
            -- carried reserve, yet enough for the cheapest legal armor.
            F.removeAll(player, ITEM_GOLD_COIN)
            local backpack = player:getSlotItem(CONST_SLOT_BACKPACK)
            assert(player:setBankBalance(0) and backpack and backpack:addItem(ITEM_GOLD_COIN, 42),
                "unfunded armor fixture could not set 42 gold")
            -- Not ready to hunt, the bot first returns to a depot; start at the Thais one as Bot Four did.
            assert(player:teleportTo(F.thaisDepotPosition), "unfunded armor fixture could not reach the Thais depot")
        elseif mode == "equipment_buy_resume" then
            F.removeAll(player, F.equipmentPurchaseItemId)
            F.removeAll(player, ITEM_GOLD_COIN)
            local backpack = player:getSlotItem(CONST_SLOT_BACKPACK)
            assert(player:getBankBalance() == 100 and backpack and backpack:addItem(F.equipmentPurchaseItemId, 1),
                "equipment resume fixture could not set persisted purchase state")
        else
            F.removeAll(player, F.equipmentPurchaseItemId)
            F.removeAll(player, ITEM_GOLD_COIN)
            local backpack = player:getSlotItem(CONST_SLOT_BACKPACK)
            local surplus = mode == "equipment_buy_provider_moved" and 80 or 5
            assert(player:getBankBalance() == 100 and backpack and backpack:addItem(ITEM_GOLD_COIN, surplus),
                "equipment purchase fixture could not set the bounded surplus")
            if mode == "equipment_buy_space" then
                player:setCapacity(100000)
                while backpack:getSize() < backpack:getCapacity() - 1 do
                    assert(backpack:addItem(ITEM_BAG, 1), "equipment storage fixture could not fill the backpack")
                end
            end
        end
        F.suppressNearbyMonsters(player:getId())
        local left = player:getSlotItem(CONST_SLOT_LEFT)
        local right = player:getSlotItem(CONST_SLOT_RIGHT)
        local armor = player:getSlotItem(CONST_SLOT_ARMOR)
        assert(left and (armor or mode == "equipment_buy_unfunded_armor"), "equipment shadow fixture lost required equipment")
        if mode == "equipment_buy_space" then
            addEvent(F.verifyEquipmentPurchaseSpace, 500, player:getId())
        elseif mode == "equipment_buy_provider_moved" then
            addEvent(F.verifyMovedProviderPurchase, 500, player:getId(), 360)
        elseif mode == "equipment_buy_unfunded_armor" then
            addEvent(F.verifyUnfundedArmorPurchase, 500, player:getId(), 360)
        elseif mode == "equipment_buy" or mode == "equipment_buy_resume" or
            mode == "equipment_buy_rejected" then
            addEvent(F.verifyEquipmentPurchase, 500, player:getId(), mode == "equipment_buy_rejected", mode == "equipment_buy_resume", 360)
        elseif mode ~= "equipment_buy_provider_unreachable" then
            addEvent(F.verifyEquipmentShadow, 250, player:getId(), mode, player:getMoney(), left:getId(),
                right and right:getId() or 0, armor:getId())
        end
        assert(player:setStorageValue(F.fixtureReadyStorage, 1), "equipment fixture could not signal readiness")
        if mode == "equipment_buy_provider_moved" then
            local start = player:getPosition()
            addEvent(F.moveEquipmentProvider, 100, player:getId(), start.x, start.y, start.z, 0)
        end
        print("PLAYERBOT_GAMEPLAY_TEST " .. string.upper(mode) .. "_START")
        return true
    end
    if mode == "paladin_spell_training" or mode == "paladin_first_heal_budget" or mode == "paladin_healing_economy" or
        mode == "paladin_mana_healing" or mode == "paladin_healing_fallback" or mode == "paladin_supply_restock" then
        F.setupPaladinSpellFixture(player, mode)
        return true
    end
    if mode == "spear_restock" or mode == "spear_restock_scaled" or mode == "spear_break" or
        mode == "equipment_buy_spear" or mode == "spear_last_break" or
        mode == "spear_unfunded" or mode == "spear_mirrored" or mode == "spear_recovery_income" then
        -- Preserve the carried-spare and level-scaled controls. Reserve cases
        -- start empty or lose the final spear in a hunt, without a backpack spare.
        local breaking = mode == "spear_break"
        local unfunded = mode == "spear_unfunded"
        local mirrored = mode == "spear_mirrored"
        local startupZero = mode == "equipment_buy_spear" or unfunded or mirrored
        local lastBreaking = mode == "spear_last_break"
        local incomeRecovery = mode == "spear_recovery_income"
        local reserveRecovery = startupZero or lastBreaking or incomeRecovery
        local weaponSlot = mirrored and CONST_SLOT_RIGHT or CONST_SLOT_LEFT
        local shieldSlot = mirrored and CONST_SLOT_LEFT or CONST_SLOT_RIGHT
        local thais = Town(F.thaisTownId)
        assert(player:getLevel() == 8 and player:setVocation(3) and thais and player:setTown(thais) and
            player:teleportTo(F.thaisDepotPosition), "spear fixture could not place the Thais Paladin")
        local level = mode == "spear_restock_scaled" and 16 or 8
        if level > 8 then player:addExperience(Game.getExperienceForLevel(level) - player:getExperience()) end
        assert(player:getLevel() == level, "spear fixture seeded the wrong level")
        if incomeRecovery then
            for _, entry in ipairs({{SKILL_FIST, 10}, {SKILL_CLUB, 10}, {SKILL_SWORD, 10},
                {SKILL_AXE, 10}, {SKILL_DISTANCE, 40}, {SKILL_SHIELD, 20}, {SKILL_FISHING, 10}}) do
                assert(player:addSkillLevel(entry[1], entry[2] - player:getSkillLevel(entry[1])) and
                    player:getSkillLevel(entry[1]) == entry[2] and player:getSkillTries(entry[1]) == 0,
                    "spear recovery fixture could not normalize skill " .. entry[1])
            end
            for _, storage in ipairs({F.mainlandRewardStorage, F.economicRewardStorage,
                F.nestedRewardStorage, F.pickupRewardStorage}) do
                assert(player:setStorageValue(storage, 1), "spear recovery fixture could not isolate reward " .. storage)
            end
        end
        F.selectHealthPotion(player)
        for _, slot in ipairs({CONST_SLOT_HEAD, CONST_SLOT_ARMOR, CONST_SLOT_RIGHT, CONST_SLOT_LEFT, CONST_SLOT_LEGS, CONST_SLOT_FEET}) do
            local item = player:getSlotItem(slot)
            if item then assert(item:remove(), "spear fixture could not clear slot " .. slot) end
        end
        F.removeAll(player, F.spearItemId)
        for _, equipment in ipairs({
            {2457, CONST_SLOT_HEAD}, {2463, CONST_SLOT_ARMOR}, {2525, shieldSlot},
            {F.spearItemId, weaponSlot}, {2647, CONST_SLOT_LEGS}, {2643, CONST_SLOT_FEET}
        }) do
            if not startupZero or equipment[2] ~= weaponSlot then
                assert(player:addItem(equipment[1], lastBreaking and equipment[2] == weaponSlot and 3 or 1,
                    false, 1, equipment[2]), "spear fixture could not equip slot " .. equipment[2])
            end
        end
        local backpack = player:getSlotItem(CONST_SLOT_BACKPACK)
        assert(backpack, "spear fixture requires a backpack")
        if reserveRecovery then
            -- No alternate weapon, sale income, or currency denomination may
            -- disguise the zero-stock/0-or-39-gold recovery boundary.
            F.clearBackpack(backpack)
            local ammo = player:getSlotItem(CONST_SLOT_AMMO)
            if ammo then assert(ammo:remove(), "spear fixture could not clear the ammo slot") end
            assert(backpack:addItem(F.ropeItemId, 1) and backpack:addItem(F.shovelItemId, 1),
                "spear fixture could not restore navigation tools")
            assert(player:setHealth(player:getMaxHealth()) and player:addMana(player:getMaxMana() - player:getMana()),
                "spear fixture could not restore health/mana")
            player:removeCondition(CONDITION_REGENERATION)
            local food = Condition(CONDITION_REGENERATION, CONDITIONID_DEFAULT)
            food:setParameter(CONDITION_PARAM_TICKS, 1200000)
            assert(player:addCondition(food) and backpack:addItem(F.meatItemId, 2),
                "spear fixture could not normalize food")
        end
        if breaking then assert(backpack:addItem(F.spearItemId, 1), "spear fixture could not add the spare") end
        -- Set fixture capacity before adding supplies: addItem can otherwise
        -- succeed by dropping an overweight stack on the ground.
        assert(player:setCapacity(100000), "spear fixture could not normalize capacity")
        F.removeAllHealthPotions(player)
        assert(backpack:addItem(F.potionItemId, 20), "spear fixture could not normalize healing supplies")
        F.removeAll(player, F.manaPotionItemId)
        assert(backpack:addItem(F.manaPotionItemId, 20), "spear fixture could not normalize mana supplies")
        F.removeAll(player, ITEM_GOLD_COIN)
        -- Funded reserve cases must pay ordinary shop prices from only 39 gold.
        if not unfunded then
            assert(backpack:addItem(ITEM_GOLD_COIN, incomeRecovery and 6 or reserveRecovery and 39 or 100),
                "spear fixture could not fund the spare target")
        end
        assert(player:setBankBalance(reserveRecovery and 0 or 200), "spear fixture could not normalize bank funds")
        assert(player:getItemCount(F.healthPotionItemId) == 20 and player:getItemCount(F.manaPotionItemId) == 20,
            "spear fixture supplies must be carried, not dropped")
        assert(player:getItemCount(F.spearItemId) == (startupZero and 0 or lastBreaking and 3 or breaking and 2 or 1),
            "spear fixture seeded the wrong spear count")
        if incomeRecovery then
            assert(player:setHealth(128), "spear recovery fixture could not seed departure health")
        end
        F.spearFixtureEvidence(player, mode, "start")
        -- Income hunts need ordinary loaded-world monsters: an unfunded
        -- positive-net outing must be able to reach its coin-loot proof.
        if not incomeRecovery and not unfunded then F.suppressNearbyMonsters(player:getId()) end
        if incomeRecovery then
            assert(player:getMoney() == 6 and player:getBankBalance() == 0,
                "spear recovery fixture must not afford even one ordinary spear")
            -- Cover planning and the bounded outbound trip before first combat income.
            addEvent(F.verifySpearRecoveryIncome, 250, player:getId(), 4800)
        elseif lastBreaking then
            local start = player:getPosition()
            addEvent(F.breakLastSpear, 250, player:getId(), start.x, start.y, start.z, 240)
        elseif breaking then
            local start = player:getPosition()
            addEvent(F.breakHandSpear, 500, player:getId(), start.x, start.y, start.z, 240)
        elseif unfunded then
            -- An independent delayed inventory sample; PowerShell verifies the
            -- actual terminal event, bounded service, and absence of later turns.
            addEvent(F.verifySpearRestock, 10000, player:getId(), mode, 0)
        else
            addEvent(F.verifySpearRestock, 500, player:getId(), mode, 480)
        end
        if startupZero or incomeRecovery then
            assert(player:setStorageValue(F.fixtureReadyStorage, 1), "spear fixture could not signal readiness")
        end
        print("PLAYERBOT_GAMEPLAY_TEST " .. string.upper(mode) .. "_START")
        return true
    end
    if mode == "carlin_local_service" then
        local carlin = Town(F.carlinTownId)
        assert(carlin and player:setTown(carlin) and player:setVocation(4),
            "Carlin service fixture could not select the mainland Knight")
        F.selectHealthPotion(player)
		assert(player:teleportTo(F.carlinTemplePosition), "Carlin service fixture could not reach the temple")
		local eva
		for _, creature in ipairs(Game.getSpectators(F.evaPosition, true, false, 3, 3, 3, 3)) do
			local npc = Npc(creature)
			if npc and npc:getName() == "Eva" then
				eva = npc
				break
			end
		end
		assert(eva and not eva:isRemoved(), "Carlin banker Eva was not spawned")
		F.removeAll(player, F.smallHealthPotionItemId)
        F.removeAll(player, F.healthPotionItemId)
        assert(player:learnSpell("Light Healing"), "Carlin service fixture could not unlock ammo restock")
        assert(player:addItem(F.healthPotionItemId, 1), "Carlin service fixture could not seed the return threshold")
		assert(player:removeMoney(player:getMoney()) and player:setBankBalance(955),
			"Carlin service fixture could not fund the restock target")
        F.suppressNearbyMonsters(player:getId())
        addEvent(F.verifyCarlinLocalService, 250, player:getId(), 480)
        print("PLAYERBOT_GAMEPLAY_TEST CARLIN_LOCAL_SERVICE_START")
        return true
    end
    if mode == "mainland" then
        local town = player:getTown()
		if not town or town:getId() ~= F.thaisTownId then
			local thais = Town(F.thaisTownId)
			assert(thais and player:setTown(thais) and player:teleportTo(thais:getTemplePosition()),
				"mainland fixture could not select Thais")
			town = player:getTown()
		end
        assert(player:getLevel() == 8 and player:getVocation():getId() == 4 and town and town:getId() == F.thaisTownId,
            "mainland fixture did not load the level-8 Thais Knight")
        assert(player:getSlotItem(CONST_SLOT_ARMOR) and player:getSlotItem(CONST_SLOT_ARMOR):getId() == F.seedArmorId,
            "mainland fixture did not load the seeded armor")
        local backpack = player:getSlotItem(CONST_SLOT_BACKPACK)
        local capacity = player:getCapacity()
        player:setCapacity(100000)
        local lootBag = backpack and backpack:addItem(ITEM_BAG, 1)
        assert(lootBag and lootBag:addItem(2696, 1), "mainland fixture could not seed local-service loot")
        assert(lootBag:addItem(2826, 1), "mainland fixture could not seed remote-buyer loot")
        player:setCapacity(capacity)
        print("PLAYERBOT_GAMEPLAY_TEST MAINLAND_START")
        return true
    end
    if mode == "mainland_reward" then
        local town = player:getTown()
		if not town or town:getId() ~= F.thaisTownId then
			local thais = Town(F.thaisTownId)
			assert(thais and player:setTown(thais) and player:teleportTo(thais:getTemplePosition()),
				"mainland reward fixture could not select Thais")
			town = player:getTown()
		end
        assert(player:getLevel() == 8 and player:getVocation():getId() == 4 and town and town:getId() == F.thaisTownId,
            "mainland reward fixture did not load the level-8 Thais Knight")
        if player:getStorageValue(F.mainlandRewardStorage) == 1 then
            local armor = player:getSlotItem(CONST_SLOT_ARMOR)
            -- After the claim the bot normally deposits the displaced jacket at the depot, so it
            -- may be in the inventory or the depot chest depending on when the restart lands.
            local depotChest = player:getDepotChest(F.PlayerbotThaisLockerDepotId(), false)
            local jackets = player:getItemCount(F.starterArmorId) + (depotChest and depotChest:getItemCountById(F.starterArmorId) or 0)
            assert(armor and armor:getId() == F.mainlandRewardItemId and jackets == 1 and
                player:getItemCount(1987) >= 1, "mainland reward restart did not preserve the complete equipped bundle")
            assert(player:setStorageValue(F.fixtureReadyStorage, 1), "mainland reward restart fixture could not signal readiness")
            print("PLAYERBOT_GAMEPLAY_TEST MAINLAND_REWARD_RESTART_PASS")
            return true
        end
        assert(player:getStorageValue(F.mainlandRewardStorage) == -1,
            "mainland reward fixture expected an unclaimed scale armor reward")
        local armor = player:getSlotItem(CONST_SLOT_ARMOR)
        if armor then assert(armor:remove(), "mainland reward fixture could not clear the armor slot") end
        F.removeAll(player, F.starterArmorId)
        assert(player:addItem(F.starterArmorId, 1, false, 1, CONST_SLOT_ARMOR), "mainland reward fixture could not equip the jacket")
        assert(player:setCapacity(100000), "mainland reward fixture could not increase capacity")
        assert(player:teleportTo(Position(32356, 32130, 9)), "mainland reward fixture could not approach the scale armor reward")
        F.suppressNearbyMonsters(player:getId())
        addEvent(F.verifyMainlandReward, 500, player:getId(), 360)
        assert(player:setStorageValue(F.fixtureReadyStorage, 1), "mainland reward fixture could not signal readiness")
        print("PLAYERBOT_GAMEPLAY_TEST MAINLAND_REWARD_START")
        return true
    end
    if mode == "spell_use" or mode == "spell_calibration" then
        assert(player:setVocation(4), "spell-use fixture could not select Knight")
        F.removeAll(player, F.smallHealthPotionItemId)
        F.removeAll(player, F.healthPotionItemId)
        assert(player:addItem(F.healthPotionItemId, 5), "spell-use fixture could not add health potions")
        F.spellCalibrationFixture = mode == "spell_calibration"
        local requiredLevel = F.spellCalibrationFixture and 35 or 20
        local requiredExperience = Game.getExperienceForLevel(requiredLevel) - player:getExperience()
        if requiredExperience > 0 then player:addExperience(requiredExperience) end
        assert(player:getLevel() == requiredLevel, "spell-use fixture could not select the required level")
        assert(player:teleportTo(F.depotPosition), "spell-use fixture could not reach the depot")
        local spells = F.spellCalibrationFixture and {"Light Healing", "Haste", "Whirlwind Throw", "Berserk"} or
            {"Light Healing", "Haste", "Whirlwind Throw"}
        for _, spellName in ipairs(spells) do
            assert(player:learnSpell(spellName), "spell-use fixture could not prelearn " .. spellName)
        end
        assert(player:setMaxHealth(200), "spell-use fixture could not normalize health")
        assert(player:setHealth(110), "spell-use fixture could not lower health")
        assert(player:setMaxMana(200), "spell-use fixture could not normalize mana")
        assert(player:addMana(player:getMaxMana() - player:getMana()), "spell-use fixture could not restore mana")
        F.suppressNearbyMonsters(player:getId())
        addEvent(F.triggerSpellFallback, 4000, player:getId())
        addEvent(F.restoreLightHealing, 6000, player:getId())
        addEvent(F.waitForSpellSupport, 6000, player:getId(), 120)
        addEvent(F.verifySpellUse, 500, player:getId(), 120)
        print("PLAYERBOT_GAMEPLAY_TEST " .. string.upper(mode) .. "_START")
        return true
    end
    if mode:sub(1, 14) == "magic_training" then
        local restarting = mode == "magic_training_restart" and player:getStorageValue(50098) == 1
        if restarting then
            F.suppressNearbyMonsters(player:getId())
            print("PLAYERBOT_GAMEPLAY_TEST MAGIC_TRAINING_RESTART_START")
            return true
        end
        local thais = Town(F.thaisTownId)
        assert(thais and player:setTown(thais) and player:setVocation(4), "magic training fixture could not select Thais Knight")
        F.selectHealthPotion(player)
        if mode ~= "magic_training_service" and mode ~= "magic_training_progression" then
            -- Exclude incidental healing service; priority fixtures own their reserves.
            -- Restart returns above so it uses persisted inventory instead of reseeding.
            F.removeAll(player, F.potionItemId)
            assert(player:addItem(F.potionItemId, 2), "magic training fixture could not seed the selected potion reserve")
        end
        local requiredExperience = Game.getExperienceForLevel(20) - player:getExperience()
        if requiredExperience > 0 then player:addExperience(requiredExperience) end
        assert(player:getLevel() == 20, "magic training fixture could not select the required level")
        for _, spellName in ipairs({"Haste", "Great Light", "Light"}) do player:forgetSpell(spellName) end
        local spells = (mode == "magic_training_haste" or mode == "magic_training_refresh" or mode == "magic_training_hunt" or
            mode == "magic_training_post_hunt") and {"Haste", "Great Light", "Light"} or
            mode == "magic_training_great_light" and {"Great Light"} or {"Light"}
        for _, spellName in ipairs(spells) do
            assert(player:learnSpell(spellName), "magic training fixture could not learn " .. spellName)
        end
        -- The healing reserve comes from learned healing spells.
        if mode == "magic_training_reserve" then
            assert(player:learnSpell("Light Healing"), "magic training fixture could not learn Light Healing")
        end
        local inProtectionZone = mode == "magic_training_pz"
        -- The temple is next to Light Healing's trainer; a learnable recovery spell would defer magic training.
        if inProtectionZone then assert(player:learnSpell("Light Healing"), "magic training fixture could not learn Light Healing") end
        assert(player:teleportTo(inProtectionZone and thais:getTemplePosition() or Position(32084, 32144, 5)),
            "magic training fixture could not choose its safety context")
        assert(player:setMaxMana(1000) and player:addMana(player:getMaxMana() - player:getMana()), "magic training fixture could not restore mana")
        local backpack = player:getSlotItem(CONST_SLOT_BACKPACK)
        F.removeAll(player, ITEM_GOLD_COIN)
        assert(backpack and backpack:addItem(ITEM_GOLD_COIN, 100), "magic training fixture could not normalize cash reserve")
        player:removeCondition(CONDITION_REGENERATION)
        if mode ~= "magic_training_absent" then
            local regeneration = Condition(CONDITION_REGENERATION, CONDITIONID_DEFAULT)
            regeneration:setParameter(CONDITION_PARAM_MANAGAIN, mode == "magic_training_reserve" and 1000 or 10)
            -- Speed 0 can advance game time past a one-second tick before the first decision, so
            -- exact_full uses a long tick interval and keeps its 990 mana until the guard is observed.
            -- Restart persists this condition after a first cast that may take minutes of game time.
            local longCondition = mode == "magic_training_restart" or mode == "magic_training_exact_full"
            regeneration:setParameter(CONDITION_PARAM_MANATICKS,
                (mode == "magic_training_post_hunt" or mode == "magic_training_post_hunt_no_overflow") and 10000 or
                mode == "magic_training_exact_full" and 600000 or 1000)
            regeneration:setParameter(CONDITION_PARAM_TICKS,
                mode == "magic_training_expired" and 0 or longCondition and 3600000 or 60000)
            assert(player:addCondition(regeneration), "magic training fixture could not add regeneration")
        end
        if mode == "magic_training_reserve" then assert(player:addMana(39 - player:getMana()), "magic training fixture could not lower mana") end
        if mode == "magic_training_exact_full" then assert(player:addMana(990 - player:getMana()), "magic training fixture could not set exact-full forecast") end
        -- The deadline decision follows a depot walk of about 35 seconds; 900 mana stays below
        -- overflow for that walk at 10 mana per 10 seconds. magic_training_exact_full covers 990.
        if mode == "magic_training_post_hunt_no_overflow" then assert(player:addMana(900 - player:getMana()), "magic training post-hunt fixture could not set non-overflow mana") end
        if mode == "magic_training_refresh" then
            local haste = Condition(CONDITION_HASTE)
            haste:setParameter(CONDITION_PARAM_TICKS, 60000)
            assert(player:addCondition(haste), "magic training fixture could not apply Haste")
            local light = Condition(CONDITION_LIGHT)
            light:setParameter(CONDITION_PARAM_LIGHT_LEVEL, 6)
            light:setParameter(CONDITION_PARAM_LIGHT_COLOR, 215)
            light:setParameter(CONDITION_PARAM_TICKS, 60000)
            assert(player:addCondition(light), "magic training fixture could not apply Light condition")
        end
        if mode == "magic_training_service" then
            assert(player:setCapacity(1), "magic training service fixture could not require a depot return")
        elseif mode == "magic_training_progression" then
            player:forgetSpell("Find Person")
            -- A learnable recovery spell defers every other goal; this case tests ordinary priority.
            assert(player:learnSpell("Light Healing"), "magic training progression fixture could not learn Light Healing")
            F.removeAll(player, F.potionItemId)
            F.removeAll(player, F.meatItemId)
            assert(player:addItem(F.potionItemId, 10) and player:addItem(F.meatItemId, 2), "magic training progression fixture could not prepare service reserves")
            assert(player:removeMoney(player:getMoney()) and player:addMoney(100) and player:setBankBalance(1000), "magic training progression fixture could not normalize spell training funds")
            -- Great Light (500) must clear the 550-gold reserve held once Light Healing is known.
            assert(player:getMoney() == 100 and player:getBankBalance() == 1000, "magic training progression fixture has the wrong service and spell-training reserves")
            local trainer = Npc("Gregor")
            assert(trainer, "magic training progression fixture could not find Gregor")
            local trainerPosition = trainer:getPosition()
            assert(player:teleportTo(Position(trainerPosition.x - 1, trainerPosition.y, trainerPosition.z)),
                "magic training progression fixture could not approach Gregor")
        end
        if mode == "magic_training_post_hunt" or mode == "magic_training_post_hunt_no_overflow" then
            if not player:hasLearnedSpell("Find Person") then assert(player:learnSpell("Find Person"), "magic training post-hunt fixture could not remove spell-learning work") end
        end
        if mode == "magic_training_restart" then assert(player:setStorageValue(50098, 1), "magic training restart fixture could not persist its marker") end
        F.suppressNearbyMonsters(player:getId())
        print("PLAYERBOT_GAMEPLAY_TEST " .. string.upper(mode) .. "_START")
        return true
    end
    if mode ~= "hunt_planning" and mode ~= "hunt_area_arrival" and mode ~= "remote_hunt" and mode ~= "supply_recovery" and
        mode ~= "stamina_bonus" and mode ~= "stamina_boundary" and mode ~= "stamina_normal" then
        F.restoreRookgaardBaseline(player, mode ~= "cycle")
    end
	F.selectHealthPotion(player)
    if mode == "readiness_ready" or mode == "readiness_upgrade" or mode == "readiness_upgrade_full_bag" or mode == "readiness_missing_weapon" or mode == "readiness_supplies" or mode == "readiness_no_food" or mode == "readiness_low_wealth" or mode == "readiness_food_capacity" or mode == "readiness_retention" then
        assert(player:setVocation(4), "readiness fixture could not select Knight vocation")
		F.selectHealthPotion(player)
        assert(player:teleportTo(F.depotPosition), "readiness fixture could not reach the depot")
        F.removeAll(player, F.potionItemId)
        assert(player:addItem(F.potionItemId, 10), "readiness fixture could not normalize healing supplies")
        F.suppressNearbyMonsters(player:getId())
        if mode == "readiness_upgrade" or mode == "readiness_upgrade_full_bag" then
            local backpack = player:getSlotItem(CONST_SLOT_BACKPACK)
            assert(backpack and backpack:addItem(F.pickupRewardId, 1), "readiness upgrade fixture could not add carried weapon")
            if mode == "readiness_upgrade_full_bag" then
                -- Bot Three: the engine cannot swap the worn weapon into a full container.
                assert(player:setCapacity(100000), "full-bag fixture could not reserve capacity")
                while backpack:getSize() < backpack:getCapacity() do
                    assert(backpack:addItem(F.ropeItemId, 1), "full-bag fixture could not fill the backpack")
                end
            end
            addEvent(F.verifyReadiness, 500, player:getId(), (mode:gsub("readiness_", "")), 120)
        elseif mode == "readiness_missing_weapon" then
            F.removeAll(player, F.starterWeaponId)
            F.removeAll(player, F.pickupRewardId)
            -- Without funds no weapon offer is affordable, so the missing weapon stays terminal.
            local money = player:getMoney()
            if money > 0 then assert(player:removeMoney(money), "missing-weapon fixture could not clear carried money") end
            assert(player:setBankBalance(0), "missing-weapon fixture could not clear the bank balance")
            print("PLAYERBOT_GAMEPLAY_TEST READINESS_MISSING_WEAPON_START")
		elseif mode == "readiness_supplies" then
			local thais = Town(F.thaisTownId)
			assert(thais and player:setTown(thais) and player:teleportTo(Position(32354, 32226, 7)),
				"readiness supplies fixture could not reach the Thais depot")
            F.removeAll(player, F.potionItemId)
            F.removeAll(player, F.meatItemId)
            assert(player:learnSpell("Light Healing"), "readiness supplies fixture could not unlock ammo restock")
            assert(player:addItem(F.potionItemId, 1), "readiness supplies fixture could not seed the return threshold")
            assert(player:removeMoney(player:getMoney()) and player:addMoney(100) and player:setBankBalance(855),
                "readiness supplies fixture could not fund the restock target")
            addEvent(F.verifyReadiness, 500, player:getId(), "supplies", 240)
        elseif mode == "readiness_no_food" then
            F.removeAll(player, F.meatItemId)
            local money = player:getMoney()
            if money > 0 then assert(player:removeMoney(money), "no-food fixture could not clear carried money") end
            assert(player:addMoney(100), "no-food fixture could not normalize carried money")
        elseif mode == "readiness_low_wealth" then
            local money = player:getMoney()
            if money > 0 then assert(player:removeMoney(money), "low-wealth fixture could not clear carried money") end
            assert(player:setBankBalance(56), "low-wealth fixture could not set the bank balance")
            local backpack = player:getSlotItem(CONST_SLOT_BACKPACK)
            assert(backpack and backpack:addItem(F.pickupRewardId, 1), "low-wealth fixture could not add a carried upgrade")
            F.removeAll(player, F.saleItemId) -- Banking must not depend on liquidation proceeds.
            -- Start below readiness; depositing the displaced 25 oz club restores 35 oz,
            -- above the 30 oz return threshold, without depending on sale cargo.
            local usedCapacity = player:getCapacity() - player:getFreeCapacity()
            assert(player:setCapacity(usedCapacity + 1000), "low-wealth fixture could not set 10 oz free capacity")
            addEvent(F.verifyLowWealth, 500, player:getId(), 240)
        elseif mode == "readiness_food_capacity" then
            F.removeAll(player, F.meatItemId)
            F.removeAll(player, 2696)
            local backpack = player:getSlotItem(CONST_SLOT_BACKPACK)
            for _ = 1, 8 do assert(backpack and backpack:addItem(2696, 1), "food-capacity fixture could not add eight cheeses") end
            local usedCapacity = player:getCapacity() - player:getFreeCapacity()
            assert(player:setCapacity(usedCapacity), "food-capacity fixture could not exhaust physical capacity")
            addEvent(F.verifyReadiness, 500, player:getId(), "food_capacity", 120)
        elseif mode == "readiness_retention" then
            F.removeAll(player, F.meatItemId)
            local backpack = player:getSlotItem(CONST_SLOT_BACKPACK)
            assert(backpack and backpack:addItem(2050, 1), "retention fixture could not add unknown item")
            assert(backpack:addItem(F.saleItemId, 1), "retention fixture could not add sale item")
            addEvent(F.verifyReadiness, 500, player:getId(), "retention", 240)
        else
            F.removeAll(player, F.potionItemId)
            assert(player:addItem(F.potionItemId, 2), "readiness fixture could not seed the hunt-ready potion count")
            addEvent(F.verifyReadiness, 500, player:getId(), "ready", 120)
        end
        print("PLAYERBOT_GAMEPLAY_TEST READINESS_" .. string.upper(mode:gsub("readiness_", "")) .. "_START")
        return true
    end
    if mode == "hunt_planning" or mode == "hunt_area_arrival" or mode == "remote_hunt" or mode == "supply_recovery" or
        mode == "stamina_bonus" or mode == "stamina_boundary" or mode == "stamina_normal" then
        local carlin = Town(F.carlinTownId)
        assert(carlin and player:setTown(carlin) and player:setVocation(4),
            "hunt planning fixture could not select the Carlin Knight")
        F.selectHealthPotion(player)
		F.removeAllHealthPotions(player)
		assert(player:addItem(F.healthPotionItemId, 10),
			"hunt planning fixture could not prepare healing supplies")
        local requiredExperience = Game.getExperienceForLevel(8) - player:getExperience()
        if requiredExperience > 0 then player:addExperience(requiredExperience) end
        assert(player:setMaxHealth(185) and player:setHealth(185),
            "hunt planning fixture could not normalize Knight health")
        assert(player:getLevel() == 8 and player:teleportTo(F.carlinTemplePosition),
            "hunt planning fixture could not prepare the level-8 Carlin Knight")
        F.installSeededHuntLoadout(player, mode)
        if mode == "remote_hunt" then
            local remoteExperience = Game.getExperienceForLevel(15) - player:getExperience()
            if remoteExperience > 0 then player:addExperience(remoteExperience) end
            assert(player:getLevel() == 15, "remote hunt fixture could not prepare the level-15 Knight")
        end
        assert(player:getItemCount(F.healthPotionItemId) == 10 and player:getItemCount(F.smallHealthPotionItemId) == 0,
            "hunt planning fixture has the wrong healing supplies")
        if mode == "supply_recovery" then
            F.removeAllHealthPotions(player)
            if player:getMoney() > 0 then assert(player:removeMoney(player:getMoney())) end
            assert(player:setBankBalance(0))
            assert(player:getMoney() == 0 and player:getBankBalance() == 0 and player:getItemCount(F.potionItemId) == 0,
                "supply recovery fixture must start broke and without potions")
            local function verifyIncome(id, attempts)
                local bot = Player(id)
                assert(bot, "supply recovery bot disappeared")
                F.armSupplyRecoveryIncome(bot)
                if bot:getMoney() + bot:getBankBalance() > 0 then
                    print("PLAYERBOT_GAMEPLAY_TEST SUPPLY_RECOVERY_INCOME_PASS")
                    return
                end
                assert(attempts > 0, "supply recovery did not earn money")
                addEvent(verifyIncome, 1000, id, attempts - 1)
            end
            addEvent(verifyIncome, 1000, player:getId(), 300)
            print("PLAYERBOT_GAMEPLAY_TEST SUPPLY_RECOVERY_START")
            return true
        end
        if mode == "stamina_bonus" or mode == "stamina_boundary" or mode == "stamina_normal" then
            local staminaMinutes = mode == "stamina_bonus" and 2520 or mode == "stamina_boundary" and 2401 or 2400
            assert(player:setStamina(staminaMinutes), "stamina projection fixture could not set stamina")
            F.suppressNearbyMonsters(player:getId())
            print("PLAYERBOT_GAMEPLAY_TEST STAMINA_PROJECTION_START " .. staminaMinutes)
            return true
        end
        -- The standalone hunt fixture double exposes only GAMEPLAY_MODE.
        local variantAvailable, moveCase = false, nil
        if mode == "remote_hunt" then
            variantAvailable, moveCase = pcall(os.getenv, "PLAYERBOT_DEPOT_MOVE_CASE")
        end
        if variantAvailable and moveCase == "deep_hunt_return" then
            local origin = Position(32400, 32229, 9)
            assert(Tile(origin) and Tile(origin):isWalkable(),
                "deep hunt return fixture requires a walkable start")
            assert(player:teleportTo(origin), "deep hunt return fixture could not place Bot One")
            F.suppressNearbyMonsters(player:getId())
            print("PLAYERBOT_GAMEPLAY_TEST DEEP_HUNT_RETURN_START 32400 32229 9")
            return true
        end
        if mode == "hunt_planning" then F.suppressNearbyMonsters(player:getId()) end
        print(mode == "hunt_area_arrival" and "PLAYERBOT_GAMEPLAY_TEST HUNT_AREA_ARRIVAL_START" or
            mode == "remote_hunt" and "PLAYERBOT_GAMEPLAY_TEST REMOTE_HUNT_START" or
            "PLAYERBOT_GAMEPLAY_TEST HUNT_PLANNING_START")
        return true
    end
    if mode == "adaptive_challenge" then
        assert(player:setVocation(4), "adaptive challenge fixture could not select Knight")
		F.selectHealthPotion(player)
		F.removeAllHealthPotions(player)
		assert(player:addItem(F.healthPotionItemId, 10), "adaptive challenge fixture could not prepare healing supplies")
        local backpack = player:getSlotItem(CONST_SLOT_BACKPACK)
        assert(backpack and backpack:addItem(ITEM_GOLD_COIN, 100), "adaptive challenge fixture could not seed carried currency")
        local requiredExperience = Game.getExperienceForLevel(9) - player:getExperience()
        if requiredExperience > 0 then player:addExperience(requiredExperience) end
        assert(player:getLevel() == 9 and player:learnSpell("Light Healing"), "adaptive challenge fixture could not prepare learned Light Healing")
        assert(player:setMaxMana(200) and player:addMana(player:getMaxMana() - player:getMana()), "adaptive challenge fixture could not prepare recovery mana")
        F.suppressNearbyMonsters(player:getId())
        print("PLAYERBOT_GAMEPLAY_TEST ADAPTIVE_CHALLENGE_START")
        return true
    end
    if mode == "depot_risk_fallback" then
        assert(player:setVocation(4), "depot risk fallback fixture could not select Knight")
        local requiredExperience = Game.getExperienceForLevel(15) - player:getExperience()
        if requiredExperience > 0 then player:addExperience(requiredExperience) end
        assert(player:getLevel() == 15 and player:setMaxHealth(150) and player:setHealth(150),
            "depot risk fallback fixture could not normalize the live bot")
        for _, slot in ipairs({CONST_SLOT_ARMOR, CONST_SLOT_RIGHT, CONST_SLOT_LEFT, CONST_SLOT_LEGS}) do
            local item = player:getSlotItem(slot)
            if item then assert(item:remove(), "depot risk fallback fixture could not clear equipment slot " .. slot) end
        end
        -- A weak loadout and 150 health put the direct cave route at about 590 danger cost, above the
        -- 500 cap, so every candidate is rejected and the ranked fallback runs. The potions let the
        -- bot survive that walk; a stronger bot prices the route as safe and no fallback is exercised.
        assert(player:addItem(F.starterArmorId, 1, false, 1, CONST_SLOT_ARMOR) and
            player:addItem(2395, 1, false, 1, CONST_SLOT_LEFT),
            "depot risk fallback fixture could not equip the live loadout")
        F.removeAllHealthPotions(player)
        assert(player:addItem(F.healthPotionItemId, 10),
            "depot risk fallback fixture could not add health potions")
        assert(player:teleportTo(Position(32947, 32171, 8)),
            "depot risk fallback fixture could not reach the swamp troll cave")
        -- The bot must start its depot route, not die pinned by the trolls around the spawn tile.
        for _, creature in ipairs(Game.getSpectators(player:getPosition(), false, false, 4, 4, 4, 4)) do
            if creature:isMonster() then creature:remove() end
        end
        addEvent(F.verifyDepotRiskFallback, 500, player:getId(), 1440)
        print("PLAYERBOT_GAMEPLAY_TEST DEPOT_RISK_FALLBACK_START")
        return true
    end
    if mode == "depot" then
        player:removeCondition(CONDITION_REGENERATION)
        local food = Condition(CONDITION_REGENERATION, CONDITIONID_DEFAULT)
        food:setParameter(CONDITION_PARAM_TICKS, 1200000)
        assert(player:addCondition(food), "depot fixture could not fill the food timer")
        local fixtureState = player:getStorageValue(F.depotFixtureStorage)
        local restartPhase = os.getenv("PLAYERBOT_DEPOT_RESTART_PHASE") or ""
        local verifierPhase = os.getenv("PLAYERBOT_DEPOT_VERIFIER_PHASE") or ""
        local expectedLoot = fixtureState == 0 and 3 or 2
        local expectedPriorGold = (verifierPhase == "approach" or verifierPhase == "locker" or
            verifierPhase == "chest") and 0 or 1
        if fixtureState == -1 then
            for _, slot in ipairs({CONST_SLOT_HEAD, CONST_SLOT_ARMOR, CONST_SLOT_RIGHT, CONST_SLOT_LEFT, CONST_SLOT_LEGS, CONST_SLOT_FEET}) do
                local item = player:getSlotItem(slot)
                if item then assert(item:remove(), "depot fixture could not clear equipment slot " .. slot) end
            end
            assert(player:addItem(F.starterArmorId, 1, false, 1, CONST_SLOT_ARMOR),
                "depot fixture could not equip starter armor")
            assert(player:addItem(F.starterWeaponId, 1, false, 1, CONST_SLOT_LEFT),
                "depot fixture could not equip starter weapon")
            if os.getenv("PLAYERBOT_DEPOT_MOVE_CASE") == "rejected" then
                F.removeAll(player, F.emptyPotionFlaskItemId)
                assert(player:addItem(F.emptyPotionFlaskItemId, 2, false, 1, CONST_SLOT_AMMO),
                    "depot fixture could not seed ammunition-slot cargo")
            end
            local fixtureBackpack = player:getSlotItem(CONST_SLOT_BACKPACK)
            assert(fixtureBackpack and fixtureBackpack:addItem(F.potionItemId, 10), "depot fixture could not add potion reserve")
            local thais = Town(F.thaisTownId)
            assert(thais and player:setTown(thais), "depot fixture could not select Thais")
            assert(player:teleportTo(Position(32345, 32225, 7)), "depot fixture could not reach Naji")
            local chest = player:getDepotChest(F.PlayerbotThaisLockerDepotId(), true)
            assert(chest and chest:addItem(ITEM_GOLD_COIN, 1), "depot fixture could not seed prior depot contents")
            local backpack = player:getSlotItem(CONST_SLOT_BACKPACK)
            local outer = backpack and backpack:addItem(ITEM_BAG, 1)
            local nested = outer and outer:addItem(ITEM_BAG, 1)
            assert(nested and nested:addItem(F.depotLootItemId, 1) and nested:addItem(F.depotLootItemId, 1) and nested:addItem(F.depotLootItemId, 1) and nested:addItem(F.depotLootItemId, 1), "depot fixture could not seed nested loot")
            assert(nested:addItem(2380, 1) and nested:addItem(F.seedWeaponId, 1) and nested:addItem(2461, 1) and nested:addItem(2643, 1), "depot fixture could not seed surplus equipment")
            assert(backpack:addItem(2050, 1), "depot fixture could not seed an unknown retained item")
            assert(backpack:addItem(2120, 1) and backpack:addItem(2120, 1) and
                backpack:addItem(2554, 1) and backpack:addItem(2554, 1),
                "depot fixture could not seed surplus navigation tools")
            assert(player:setStorageValue(F.depotFixtureStorage, restartPhase == "" and 0 or 2), "depot fixture state could not persist")
        elseif fixtureState == 0 then
            local backpack = player:getSlotItem(CONST_SLOT_BACKPACK)
            assert(backpack and backpack:addItem(F.depotLootItemId, 1), "depot fixture could not seed second-cycle loot")
            assert(player:setStorageValue(F.depotFixtureStorage, 2), "depot second-cycle state could not persist")
        end
        if restartPhase == "depart" and os.getenv("PLAYERBOT_DEPOT_MOVE_CASE") ~= "rejected" then
            addEvent(F.verifyDepot, 500, player:getId(), 360, expectedLoot, expectedPriorGold)
        end
        print("PLAYERBOT_GAMEPLAY_TEST DEPOT_START")
        return true
    end
    if mode == "slotted_loot_seller" or mode == "slotted_loot_no_seller" then
        F.setupSlottedLoot(player, mode == "slotted_loot_seller")
        print("PLAYERBOT_GAMEPLAY_TEST " .. string.upper(mode) .. "_START")
        return true
    end
    if mode == "sell_loot" then
        local thais = Town(F.thaisTownId)
        assert(thais and player:setTown(thais) and player:setVocation(4), "sell loot fixture could not select Thais")
        assert(player:teleportTo(Position(32345, 32225, 7)), "sell loot fixture could not reach the Thais depot")
        local chest = player:getDepotChest(F.PlayerbotThaisLockerDepotId(), true)
        assert(chest, "sell loot fixture could not open the Thais depot chest")
        assert(chest:addItem(F.sellLootItemId, 10), "sell loot fixture could not seed the first local sale")
        assert(chest:addItem(7635, 9), "sell loot fixture could not seed the second local sale")
        assert(chest:addItem(2050, 1), "sell loot fixture could not seed an unrelated retained item")
		F.removeAll(player, F.smallHealthPotionItemId)
		F.removeAll(player, F.healthPotionItemId)
		F.removeAll(player, F.meatItemId)
		assert(player:addItem(F.meatItemId, 2), "sell loot fixture could not prepare food")
        assert(player:setStorageValue(50100, player:getMoney() + 1), "sell loot fixture could not require service before selling")
        F.suppressNearbyMonsters(player:getId())
        addEvent(F.verifySellLoot, 500, player:getId(), 480)
        print("PLAYERBOT_GAMEPLAY_TEST SELL_LOOT_START")
        return true
    end
    if mode == "sell_loot_remote_depot" then
        local thais = Town(F.thaisTownId)
        assert(thais and player:setTown(thais) and player:setVocation(4), "remote sell loot fixture could not select Thais")
        assert(player:teleportTo(Position(32345, 32225, 7)), "remote sell loot fixture could not reach the Thais depot")
        assert(player:getDepotChest(F.PlayerbotThaisLockerDepotId(), true), "remote sell loot fixture could not open the empty Thais depot")
        F.removeAll(player, F.smallHealthPotionItemId)
        F.removeAll(player, F.healthPotionItemId)
        F.removeAll(player, F.meatItemId)
        assert(player:addItem(F.meatItemId, 2), "remote sell loot fixture could not prepare food")
        assert(player:setStorageValue(50100, player:getMoney() + 1), "remote sell loot fixture could not require service")
        addEvent(F.fundRemoteSellLoot, 500, player:getId())
        F.suppressNearbyMonsters(player:getId())
        addEvent(F.verifyRemoteSellLoot, 500, player:getId(), 1200)
        print("PLAYERBOT_GAMEPLAY_TEST SELL_LOOT_REMOTE_DEPOT_START")
        return true
    end
    if mode == "death" then
        -- The previous killer remains at the depot, outside the temple cleanup.
        F.cleanupDeathMonster()
        F.deathLoginCount = F.deathLoginCount + 1
        F.removeNearbyMonsters(player)
        local position = player:getPosition()
        assert(position.x == 32097 and position.y == 32219 and position.z == 7, "Bot One did not log in at the Rookgaard temple")
        if F.deathLoginCount <= 2 then
            addEvent(F.prepareDeath, 100, player:getId())
            print("PLAYERBOT_GAMEPLAY_TEST DEATH_START " .. F.deathLoginCount)
        else
            addEvent(F.waitForDeathService, 250, player:getId())
            print("PLAYERBOT_GAMEPLAY_TEST DEATH_RECOVERY_STATE_PASS")
        end
        return true
    end
    if mode == "departure" then
        if player:getVocation():getId() ~= 0 then
            local town = player:getTown()
            assert(player:getVocation():getId() == 4 and town and town:getId() == 2, "Oracle departure restart restored the wrong vocation or town")
            print("PLAYERBOT_GAMEPLAY_TEST ORACLE_DEPARTURE_RESTART_PASS")
            return true
        end
        local requiredExperience = Game.getExperienceForLevel(8) - player:getExperience()
        if requiredExperience > 0 then player:addExperience(requiredExperience) end
        assert(player:getLevel() == 8, "Oracle departure fixture could not advance Bot One to level 8")
        F.suppressNearbyMonsters(player:getId())
        addEvent(F.verifyOracleDeparture, 500, player:getId(), 360)
        print("PLAYERBOT_GAMEPLAY_TEST ORACLE_DEPARTURE_START")
        return true
    end
    if mode == "departure_interrupt" then F.prepareLevelEightCombat(player); return true end
    if mode == "departure_recovery" then
        if player:getStorageValue(F.departureRecoveryStorage) ~= 1 then
            local targetExperience = Game.getExperienceForLevel(9) - 1
            assert(player:getExperience() < targetExperience, "Oracle recovery fixture expected a low-level player")
            player:addExperience(targetExperience - player:getExperience())
            assert(player:getLevel() == 8, "Oracle recovery fixture could not prepare level 8")
            assert(player:setStorageValue(F.departureRecoveryStorage, 1), "Oracle recovery fixture could not persist its restart marker")
            -- At level 8 the bot starts walking to the Oracle at once. Unbounded simulation
            -- speed would finish the departure before the restart lands, so hold it in place.
            player:setMovementBlocked(true)
            print("PLAYERBOT_GAMEPLAY_TEST ORACLE_LEVEL_EIGHT_RECOVERY_PREPARED")
            return true
        end
        assert(player:getVocation():getId() == 0 and player:getLevel() == 8, "Oracle recovery fixture did not restore a vocationless level-8 player")
        assert(player:getExperience() == Game.getExperienceForLevel(9) - 1, "Oracle recovery fixture did not restore the level-9 experience boundary")
        assert(player:setHealth(math.floor(player:getMaxHealth() * 0.5)), "Oracle recovery fixture could not lower Bot One's health")
        F.suppressNearbyMonsters(player:getId())
        addEvent(F.verifyOracleDeparture, 500, player:getId(), 360)
        print("PLAYERBOT_GAMEPLAY_TEST ORACLE_LEVEL_EIGHT_RECOVERY_START")
        return true
    end
    if mode == "arbitration" or mode == "arbitration_interrupt" then
        local position = player:getPosition()
        assert(position.x == 32097 and position.y == 32219 and position.z == 7, "goal arbitration fixture did not start at the Rookgaard temple")
        assert(player:getSlotItem(CONST_SLOT_ARMOR):getId() == F.starterArmorId, "goal arbitration fixture expected starter armor")
        assert(player:getSlotItem(CONST_SLOT_LEFT):getId() == F.starterWeaponId, "goal arbitration fixture expected starter weapon")
        F.suppressNearbyMonsters(player:getId())
        if mode == "arbitration_interrupt" then
            F.removeAll(player, F.potionItemId)
            addEvent(F.triggerArbitrationInterrupt, 500, player:getId())
            print("PLAYERBOT_GAMEPLAY_TEST GOAL_ARBITRATION_INTERRUPT_START")
        else
            -- Keep ordinary cash service below the intended reward's utility.
            -- Missing potions instead make reserve restocking the higher-priority goal.
            F.removeAll(player, F.potionItemId)
            assert(player:addItem(F.potionItemId, 10), "goal arbitration fixture could not prepare its potion reserve")
            print("PLAYERBOT_GAMEPLAY_TEST GOAL_ARBITRATION_START")
        end
        return true
    end
    if mode == "progression_bundle" then
        assert(player:addItem(2152, 5), "economic progression fixture could not seed an existing platinum stack")
        assert(player:teleportTo(Position(32034, 32277, 8)), "economic progression fixture could not approach the reward")
        F.suppressNearbyMonsters(player:getId())
        addEvent(F.verifyEconomicPickupProgression, 500, player:getId(), 360)
        print("PLAYERBOT_GAMEPLAY_TEST PICKUP_PROGRESSION_BUNDLE_START")
        return true
    end
    if mode == "spell_training" or mode == "spell_training_low_supplies" or mode == "spell_training_low_supplies_unaffordable" then
        local lowSupplies = mode ~= "spell_training"
        -- Two health potions meet the mandatory floor. First-heal bootstrap
        -- releases only the cash buffer: 170 price + 0 reserve - 1 = 169.
        local funding = mode == "spell_training_low_supplies_unaffordable" and 169 or lowSupplies and 270 or 300
        if player:getStorageValue(F.spellTrainingStorage) == 1 then
            assert(player:hasLearnedSpell("Light Healing") and not player:hasLearnedSpell("Find Person"),
                "spell training priority did not persist across restart")
            assert(player:setStorageValue(F.fixtureReadyStorage, 1), "spell training restart fixture could not signal readiness")
            print("PLAYERBOT_GAMEPLAY_TEST SPELL_TRAINING_RESTART_PASS")
            return true
        end
        local thais = Town(F.thaisTownId)
        assert(thais and player:setTown(thais), "spell training fixture could not select Thais")
        assert(player:setVocation(4), "spell training fixture could not select Knight")
		F.selectHealthPotion(player)
        local requiredExperience = Game.getExperienceForLevel(9) - player:getExperience()
        if requiredExperience > 0 then player:addExperience(requiredExperience) end
        assert(player:getLevel() == 9, "spell training fixture could not select level 9")
		local trainer = Npc("Gregor")
		assert(trainer, "spell training fixture could not find Gregor")
		local trainerPosition = trainer:getPosition()
		assert(player:teleportTo(Position(trainerPosition.x - 1, trainerPosition.y, trainerPosition.z)),
			"spell training fixture could not approach Gregor")
        for _, spellName in ipairs({"Find Person", "Light", "Light Healing", "Cure Poison", "Great Light"}) do player:forgetSpell(spellName) end
        F.removeAll(player, F.potionItemId)
        F.removeAll(player, F.meatItemId)
        assert(player:addItem(F.potionItemId, lowSupplies and 2 or 10), "spell training fixture could not supply potions")
        assert(player:addItem(F.meatItemId, 2), "spell training fixture could not supply food")
        player:removeCondition(CONDITION_REGENERATION)
        local food = Condition(CONDITION_REGENERATION, CONDITIONID_DEFAULT)
        food:setParameter(CONDITION_PARAM_TICKS, 1200000)
        assert(player:addCondition(food), "spell training fixture could not fill the food timer")
        local totalMoney = player:getMoney() + player:getBankBalance()
        if totalMoney < funding then assert(player:addMoney(funding - totalMoney), "spell training fixture could not fund Bot One") end
        if totalMoney > funding then assert(player:removeTotalMoney(totalMoney - funding), "spell training fixture could not normalize funding") end
        assert(player:getMoney() + player:getBankBalance() == funding, "spell training fixture has the wrong starting money")
        F.suppressNearbyMonsters(player:getId())
        if mode == "spell_training_low_supplies" then
            addEvent(F.verifyLowSupplySpellTraining, 100, player:getId(), 1800)
        elseif not lowSupplies then
            addEvent(F.verifySpellTraining, 500, player:getId(), 360)
        end
        assert(player:setStorageValue(F.fixtureReadyStorage, 1), "spell training fixture could not signal readiness")
        print("PLAYERBOT_GAMEPLAY_TEST SPELL_TRAINING_START")
        return true
    end
    if mode == "spell_training_shortlist" then
        local carlin = Town(F.carlinTownId)
        assert(carlin and player:setTown(carlin) and player:setVocation(4),
            "spell trainer shortlist fixture could not select the Carlin Knight")
        local requiredExperience = Game.getExperienceForLevel(9) - player:getExperience()
        if requiredExperience > 0 then player:addExperience(requiredExperience) end
        assert(player:getLevel() == 9 and player:forgetSpell("Light Healing"),
            "spell trainer shortlist fixture could not prepare its spell")
        F.removeAllHealthPotions(player)
        assert(player:addItem(F.healthPotionItemId, 10),
            "spell trainer shortlist fixture could not supply health potions")
        local totalMoney = player:getMoney() + player:getBankBalance()
        if totalMoney > 0 then assert(player:removeTotalMoney(totalMoney),
            "spell trainer shortlist fixture could not clear funding") end
        assert(player:addMoney(100) and player:getMoney() + player:getBankBalance() == 100,
            "spell trainer shortlist fixture could not set funding")
        assert(Npc("Trisha") and player:teleportTo(Position(32679, 31683, 7)),
            "spell trainer shortlist fixture could not reach the Carlin mage guild")
        assert(player:setStorageValue(F.fixtureReadyStorage, 1),
            "spell trainer shortlist fixture could not signal readiness")
        print("PLAYERBOT_GAMEPLAY_TEST SPELL_TRAINING_SHORTLIST_START")
        return true
    end
    if mode == "progression_nested" then
        assert(player:setStorageValue(50082, 1), "nested progression fixture could not suppress the nearby currency reward")
        local rewardChest = Container(F.nestedRewardStorage)
        local rewardBag = nil
        for _, item in ipairs(rewardChest and rewardChest:getItems() or {}) do
            if item:getId() == F.nestedRewardRootId then rewardBag = item; break end
        end
        assert(rewardBag and rewardBag:addItem(F.meatItemId, 2), "nested progression fixture could not add mutable food siblings")
        assert(player:teleportTo(Position(32034, 32275, 7)), "nested progression fixture could not approach the reward")
        F.suppressNearbyMonsters(player:getId())
        addEvent(F.verifyNestedPickupProgression, 500, player:getId(), 360)
        print("PLAYERBOT_GAMEPLAY_TEST PICKUP_PROGRESSION_NESTED_START")
        return true
    end
    if mode == "progression" or mode == "progression_resume" or mode == "progression_nested_resume" or mode == "progression_space" then
        local position = player:getPosition()
        if mode == "progression_resume" then
            assert(player:getStorageValue(F.pickupRewardStorage) == -1, "resume fixture expected an unclaimed pickup reward")
            assert(player:setStorageValue(F.pickupRewardStorage, 1), "resume fixture could not set claimed storage")
            local backpack = player:getSlotItem(CONST_SLOT_BACKPACK)
            assert(backpack and backpack:addItem(F.pickupRewardId, 1), "resume fixture could not add claimed reward")
        elseif mode == "progression_nested_resume" then
            assert(player:getStorageValue(F.nestedRewardStorage) == -1, "nested resume fixture expected an unclaimed reward")
            assert(player:setStorageValue(F.nestedRewardStorage, 1), "nested resume fixture could not set claimed storage")
            local backpack = player:getSlotItem(CONST_SLOT_BACKPACK)
            local rewardBag = backpack and backpack:addItem(F.nestedRewardRootId, 1)
            assert(rewardBag, "nested resume fixture could not add the reward bag")
            assert(rewardBag:addItem(2175, 1), "nested resume fixture could not add the spellbook")
            assert(rewardBag:addItem(2380, 1), "nested resume fixture could not add the hand axe")
            assert(rewardBag:addItem(F.nestedRewardShieldId, 1), "nested resume fixture could not add the wooden shield")
        elseif mode == "progression_space" then
            local backpack = player:getSlotItem(CONST_SLOT_BACKPACK)
            assert(backpack, "inventory-space fixture expected a backpack")
            while backpack:getSize() < backpack:getCapacity() do assert(backpack:addItem(ITEM_BAG, 1), "inventory-space fixture could not fill the backpack") end
            print("PLAYERBOT_GAMEPLAY_TEST PICKUP_PROGRESSION_SPACE_START")
            return true
        elseif player:getStorageValue(F.pickupRewardStorage) == -1 then
            local backpack = player:getSlotItem(CONST_SLOT_BACKPACK)
            assert(backpack and backpack:addItem(F.potionItemId, 10) and backpack:addItem(ITEM_GOLD_COIN, 100),
                "pickup progression fixture could not add service reserves")
            assert(position.x == 32097 and position.y == 32219 and position.z == 7, "pickup progression fixture did not start at the Rookgaard temple")
            assert(player:getSlotItem(CONST_SLOT_ARMOR):getId() == F.starterArmorId, "pickup progression fixture expected starter armor")
            assert(player:getSlotItem(CONST_SLOT_LEFT):getId() == F.starterWeaponId, "pickup progression fixture expected starter weapon")
            assert(not player:getSlotItem(CONST_SLOT_RIGHT), "pickup progression fixture expected an empty shield slot")
            assert(not player:getSlotItem(CONST_SLOT_FEET), "pickup progression fixture expected an empty feet slot")
        else
            assert(player:getSlotItem(CONST_SLOT_LEFT):getId() == F.pickupRewardId, "pickup progression fixture did not restore persisted equipment")
        end
        F.suppressNearbyMonsters(player:getId())
        local progressionRestart = mode == "progression" and player:getStorageValue(F.pickupRewardStorage) == 1
        if not progressionRestart then
            addEvent(mode == "progression_nested_resume" and F.verifyNestedPickupProgression or F.verifyPickupProgression, 500, player:getId(), 360)
        end
        local startMarker = mode == "progression_resume" and "PLAYERBOT_GAMEPLAY_TEST PICKUP_PROGRESSION_RESUME_START" or
            mode == "progression_nested_resume" and "PLAYERBOT_GAMEPLAY_TEST PICKUP_PROGRESSION_NESTED_RESUME_START" or
            progressionRestart and "PLAYERBOT_GAMEPLAY_TEST PICKUP_PROGRESSION_RESTART_START" or "PLAYERBOT_GAMEPLAY_TEST PICKUP_PROGRESSION_START"
        print(startMarker)
        return true
    end
    if mode == "navigation_fare_rejection" or mode == "navigation_risk_rejection" then
        if mode == "navigation_fare_rejection" then
            assert(player:removeMoney(player:getMoney()) and player:setBankBalance(0),
                "navigation fare-rejection fixture could not remove funds")
        end
        F.suppressNearbyMonsters(player:getId())
        print("PLAYERBOT_GAMEPLAY_TEST " .. string.upper(mode) .. "_START")
        return true
    end
    if mode == "svargrond_local_route_recovery" then
        assert(player:setVocation(4), "Svargrond recovery fixture could not select Knight")
        local requiredExperience = Game.getExperienceForLevel(17) - player:getExperience()
        if requiredExperience > 0 then player:addExperience(requiredExperience) end
        assert(player:getLevel() == 17 and player:teleportTo(Position(32251, 31136, 7)),
            "Svargrond recovery fixture could not reach the incident position")
        F.suppressNearbyMonsters(player:getId())
        print("PLAYERBOT_GAMEPLAY_TEST SVARGROND_LOCAL_ROUTE_RECOVERY_START")
        return true
    end
    assert(player:teleportTo(F.depotPosition), "fake depot position could not be restored")
    if mode == "target_approach" or mode == "target_approach_unreachable" then
        F.suppressNearbyMonsters(player:getId())
        local position = player:getPosition()
        local monster = Game.createMonster(F.emptyMonsterName, Position(position.x + 4, position.y, position.z), true, true)
        assert(monster, "target approach fixture could not create a visible monster")
		if mode == "target_approach_unreachable" then
			local targetPosition = monster:getPosition()
			for x = -1, 1 do
				for y = -1, 1 do
					if x ~= 0 or y ~= 0 then
						local wallPosition = Position(targetPosition.x + x, targetPosition.y + y, targetPosition.z)
						local tile = Tile(wallPosition)
						if tile and tile:isWalkable() then
							assert(Game.createItem(1499, 1, wallPosition), "target approach fixture could not seal target")
						end
					end
				end
			end
		else
			local competitor = Game.createMonster(F.defensiveMonsterName, Position(position.x + 7, position.y, position.z), true, true)
			assert(competitor and competitor:selectTarget(player), "target approach fixture could not create its farther attacker")
			addEvent(F.removeTargetSelectionCompetitor, 1500, competitor:getId())
			print("PLAYERBOT_GAMEPLAY_TEST TARGET_APPROACH_START " .. monster:getId() .. " " .. competitor:getId())
			return true
		end
        print("PLAYERBOT_GAMEPLAY_TEST TARGET_APPROACH_START " .. monster:getId())
        return true
    end
    if mode == "ranged_position" or mode == "ranged_position_corner" or mode == "ranged_position_control" then
        -- A level-8 spear Paladin against one slower melee chaser. The shallow
        -- wall fixture checks blocked retreat, not wall sliding or corner escape.
        -- The control variant uses melee positioning with the same fixture spear.
        assert(player:setVocation(3), "ranged position fixture could not select the Paladin vocation")
        for _, slot in ipairs({CONST_SLOT_LEFT, CONST_SLOT_RIGHT}) do
            local item = player:getSlotItem(slot)
            if item then assert(item:remove(), "ranged position fixture could not clear a hand") end
        end
        F.removeAll(player, F.spearItemId)
        assert(player:addItem(F.spearItemId, 7, false, 1, CONST_SLOT_LEFT) and
            player:addItem(F.seedShieldId, 1, false, 1, CONST_SLOT_RIGHT), "ranged position fixture could not equip spear/shield")
        assert(player:addHealth(player:getMaxHealth() - player:getHealth()) and
            player:addMana(player:getMaxMana() - player:getMana()), "ranged position fixture could not restore health/mana")
        player:removeCondition(CONDITION_MANASHIELD)
        -- Full supplies keep the Paladin from leaving for the depot mid-fight.
        F.removeAllHealthPotions(player)
        F.removeAll(player, F.manaPotionItemId)
        assert(player:addItem(F.healthPotionItemId, 5) and player:addItem(F.manaPotionItemId, 5) and player:setCapacity(100000),
            "ranged position fixture could not normalize supplies")
        print("PLAYERBOT_GAMEPLAY_TEST RANGED_POSITION_SUPPLIES " .. player:getItemCount(F.healthPotionItemId) .. " " .. player:getItemCount(F.manaPotionItemId))
        local arena = F.createRangedArena()
        assert(player:teleportTo(arena), "ranged position fixture could not enter its arena")
        F.suppressNearbyMonsters(player:getId())
        local position = player:getPosition()
        if mode == "ranged_position_corner" then
            for y = -1, 1 do
                local wallPosition = Position(position.x - 1, position.y + y, position.z)
                local tile = Tile(wallPosition)
                if tile and tile:isWalkable() then
                    assert(Game.createItem(1499, 1, wallPosition), "ranged position fixture could not seal the corner")
                end
            end
        end
        local monster = Game.createMonster(F.meleeChaserName, Position(position.x + (mode == "ranged_position_corner" and 3 or 5), position.y, position.z), true, true)
        assert(monster, "ranged position fixture could not create its chaser")
        F.startRangedPositionObservation(player, monster, mode)
        assert(monster:selectTarget(player), "ranged position fixture could not select its chaser target")
        print("PLAYERBOT_GAMEPLAY_TEST RANGED_POSITION_START " .. mode .. " " .. monster:getId())
        return true
    end
    if mode == "transit_return" then F.prepareTransitReturn(player); return true end
    if mode == "monster_blocker" or mode == "monster_blocker_unclearable" then F.prepareMonsterBlocker(player, mode); return true end
    if mode == "navigation" then F.createTemporaryBlockers(); F.suppressNearbyMonsters(player:getId()); print("PLAYERBOT_GAMEPLAY_TEST NAVIGATION_START"); return true end
    if mode == "navigation_recovery" then F.suppressNearbyMonsters(player:getId()); print("PLAYERBOT_GAMEPLAY_TEST NAVIGATION_RECOVERY_START"); return true end
    if mode == "carlin_service_route" then
        assert(player:teleportTo(F.carlinServiceRouteStart), "Carlin service route fixture could not reach its start")
        F.suppressNearbyMonsters(player:getId())
        print("PLAYERBOT_GAMEPLAY_TEST CARLIN_SERVICE_ROUTE_START")
        return true
    end
    if mode == "passive_blocker" then
        local town = Town(F.carlinTownId)
        assert(town and player:setTown(town), "Passive blocker fixture could not select Carlin")
        assert(player:teleportTo(F.passiveBlockerStart), "Passive blocker fixture could not reach its start")
        for _, creature in ipairs(Game.getSpectators(F.passiveBlockerStart, true, false, 10, 10, 10, 10)) do
            if creature:isMonster() then creature:remove() end
        end
        local blocker = Game.createMonster("Cat", F.passiveBlockerDoorway, true, true)
        assert(blocker, "Passive blocker fixture could not create its doorway Cat")
        blocker:changeSpeed(-blocker:getSpeed())
        print("PLAYERBOT_GAMEPLAY_TEST PASSIVE_BLOCKER_START " .. blocker:getId())
        return true
    end
    if mode == "target_attacker_priority" then
        F.suppressNearbyMonsters(player:getId())
        local position = player:getPosition()
		local monster = Game.createMonster(F.emptyMonsterName, Position(position.x + 7, position.y, position.z), true, true)
        assert(monster, "target priority fixture could not create its initial target")
        addEvent(F.spawnTargetPriorityAttacker, 1100, player:getId(), monster:getId())
        print("PLAYERBOT_GAMEPLAY_TEST TARGET_PRIORITY_START " .. monster:getId())
        return true
    end
    if mode == "mutable_portal_route" then
        local variant = os.getenv("PLAYERBOT_MUTABLE_PORTAL_VARIANT") or "closed_with_shovel"
        assert(variant == "closed_with_shovel" or variant == "open_without_shovel",
            "unknown mutable portal variant: " .. variant)
        local passageTile = Tile(F.mutablePortalRouteStart)
        local passage = passageTile and (passageTile:getItemById(F.mutablePortalClosedItemId) or
            passageTile:getItemById(F.mutablePortalOpenItemId))
        assert(passage, "Mutable portal route fixture did not find the mapped shovel passage")
        local expectedItemId = variant == "closed_with_shovel" and
            F.mutablePortalClosedItemId or F.mutablePortalOpenItemId
        if passage:getId() ~= expectedItemId then passage:transform(expectedItemId) end
        assert((passageTile:getItemById(expectedItemId)),
            "Mutable portal route fixture could not set the requested passage state")
        assert(player:teleportTo(Position(F.mutablePortalRouteStart.x, F.mutablePortalRouteStart.y - 1,
            F.mutablePortalRouteStart.z)), "Mutable portal route fixture could not reach its start")
        if variant == "closed_with_shovel" then
            if player:getItemCount(F.shovelItemId) == 0 then
                assert(player:addItem(F.shovelItemId, 1), "Mutable portal route fixture could not add a shovel")
            end
        else
            F.removeAll(player, F.shovelItemId)
            assert(player:getItemCount(F.shovelItemId) == 0,
                "Mutable portal route fixture could not remove the shovel")
        end
        F.suppressNearbyMonsters(player:getId())
        print("PLAYERBOT_GAMEPLAY_TEST MUTABLE_PORTAL_ROUTE_START " .. string.upper(variant))
        return true
    end
    if mode == "patrol_recovery" then F.suppressNearbyMonsters(player:getId()); print("PLAYERBOT_GAMEPLAY_TEST PATROL_RECOVERY_START"); return true end
    if mode == "healing" then
        F.suppressNearbyMonsters(player:getId())
        local potions = player:getItemCount(F.potionItemId)
        if potions > 0 then assert(player:removeItem(F.potionItemId, potions), "healing fixture could not remove starter potions") end
        assert(player:getItemCount(F.potionItemId) == 0, "healing fixture expected no seeded potions")
        assert(player:addItem(F.potionItemId, F.healingPotionCount), "healing fixture could not add recovery potions")
        assert(player:setHealth(math.floor(player:getMaxHealth() * 0.5)), "healing fixture could not lower Bot One's health")
        addEvent(F.verifyHealing, 250, player:getId(), 40)
        print("PLAYERBOT_GAMEPLAY_TEST HEALING_START")
        return true
    end
    if mode == "mana_potion" then
        F.suppressNearbyMonsters(player:getId())
        assert(player:setVocation(4), "mana potion fixture could not select Knight")
        -- Phase 1 hunts with health potions so readiness does not divert to service.
        F.selectHealthPotion(player)
        F.removeAllHealthPotions(player)
        assert(player:addItem(F.potionItemId, F.healingPotionCount), "mana potion fixture could not add health potions")
        local requiredExperience = Game.getExperienceForLevel(20) - player:getExperience()
        if requiredExperience > 0 then player:addExperience(requiredExperience) end
        assert(player:getLevel() == 20, "mana potion fixture could not select the required level")
        assert(player:learnSpell("Light Healing"), "mana potion fixture could not learn Light Healing")
        F.removeAll(player, F.manaPotionItemId)
        assert(player:addItem(F.manaPotionItemId, 2), "mana potion fixture could not add mana potions")
        assert(player:setMaxMana(200), "mana potion fixture could not normalize mana")
        assert(player:addMana(5 - player:getMana()), "mana potion fixture could not lower mana below the healing reserve")
        addEvent(F.verifyManaTopUp, 250, player:getId(), 80)
        print("PLAYERBOT_GAMEPLAY_TEST MANA_POTION_START")
        return true
    end
    if mode == "healing_resupply" then
        F.suppressNearbyMonsters(player:getId())
        local potions = player:getItemCount(F.potionItemId)
        if potions > 0 then assert(player:removeItem(F.potionItemId, potions), "healing resupply fixture could not remove starter potions") end
        F.removeAll(player, F.meatItemId)
        assert(player:getItemCount(F.potionItemId) == 0, "healing resupply fixture expected no seeded potions")
        local backpack = player:getSlotItem(CONST_SLOT_BACKPACK)
        assert(backpack and backpack:addItem(7636, 1), "healing resupply fixture could not add an empty potion flask")
        assert(player:setHealth(math.floor(player:getMaxHealth() * 0.5)), "healing resupply fixture could not lower Bot One's health")
        addEvent(F.verifyHealingResupply, 250, player:getId(), 240)
        print("PLAYERBOT_GAMEPLAY_TEST HEALING_RESUPPLY_START")
        return true
    end
    if mode == "corpse" then
        assert(not ItemType(ITEM_GOLD_COIN):isCorpse() and not ItemType(ITEM_GOLD_COIN):isContainer(), "non-lootable corpse fixture must not be an openable corpse")
        assert(not ItemType(ITEM_BAG):isCorpse() and ItemType(ITEM_BAG):isContainer(), "container death-item fixture must be a non-corpse container")
        F.suppressNearbyMonsters(player:getId())
        addEvent(F.spawnCorpseMonster, 500, player:getId(), F.nonlootableMonsterName)
        addEvent(F.spawnCorpseMonster, 5000, player:getId(), F.emptyMonsterName)
        addEvent(F.spawnCorpseMonster, 12500, player:getId(), F.lootMonsterName)
        -- Spawn before the fixed route descends: this passive, speed-zero
        -- target cannot follow the bot across floors.
        addEvent(F.spawnCorpseMonster, 16000, player:getId(), F.containerDeathItemMonsterName)
        print("PLAYERBOT_GAMEPLAY_TEST CORPSE_START")
        return true
    end
    if mode == "corpse_detour" or mode == "corpse_inaccessible" then
        F.suppressNearbyMonsters(player:getId())
        F.PlayerbotSpawnInaccessibleCorpseMonster(player:getId())
        return true
    end
    if mode == "cargo_currency" or mode == "cargo_partial" or mode == "cargo_nested" or mode == "cargo_protected" then
        local backpack = player:getSlotItem(CONST_SLOT_BACKPACK)
        assert(backpack and backpack:getId() == ITEM_BACKPACK, "cargo fixture requires the seeded backpack")
        F.clearBackpack(backpack)
        F.removeAll(player, ITEM_GOLD_COIN)
        F.removeAll(player, 2389)
        assert(player:setCapacity(100000), "cargo fixture could not provide setup carrying capacity")
        if mode == "cargo_currency" then
            F.seedProtectedCargo(backpack, 1, false)
            assert(backpack:addItem(2389, 1), "currency cargo fixture could not add its 3 gp spear")
            assert(backpack:getSize() == backpack:getCapacity(), "currency cargo fixture did not fill all slots")
        elseif mode == "cargo_partial" then
            F.seedProtectedCargo(backpack, 10, false)
            local usedCapacity = player:getCapacity() - player:getFreeCapacity()
            assert(player:setCapacity(usedCapacity + ItemType(ITEM_GOLD_COIN):getWeight() * 3),
                "partial cargo fixture could not limit free capacity")
        elseif mode == "cargo_nested" then
            F.seedProtectedCargo(backpack, 0, true)
            assert(backpack:getSize() == backpack:getCapacity(), "nested cargo fixture did not fill the root backpack")
        else
            F.seedProtectedCargo(backpack, 1, false)
            assert(backpack:addItem(1949, 1), "protected cargo fixture could not add its unknown scroll")
            assert(backpack:getSize() == backpack:getCapacity(), "protected cargo fixture did not fill all slots")
        end
        F.suppressNearbyMonsters(player:getId())
        F.spawnCorpseMonster(player:getId(), mode == "cargo_partial" and F.cargoCoinStackMonsterName or F.lootMonsterName)
        print("PLAYERBOT_GAMEPLAY_TEST " .. string.upper(mode) .. "_START")
        return true
    end
    if mode == "value" then
        player:removeCondition(CONDITION_REGENERATION)
        local food = Condition(CONDITION_REGENERATION, CONDITIONID_DEFAULT)
        food:setParameter(CONDITION_PARAM_TICKS, 1200000)
        assert(player:addCondition(food), "value replacement fixture could not fill the food timer")
        local backpack = player:getSlotItem(CONST_SLOT_BACKPACK)
        F.removeAll(player, F.meatItemId)
        F.removeAll(player, 2671)
        F.removeAll(player, 2398)
        local cargoBag = backpack and backpack:addItem(ITEM_BAG, 1)
        assert(cargoBag and cargoBag:addItem(2671, 2) and cargoBag:addItem(2398, 1),
            "nested value replacement cargo could not be added")
		local incomingWeight = ItemType(ITEM_PLATINUM_COIN):getWeight()
        local usedCapacity = player:getCapacity() - player:getFreeCapacity()
        assert(incomingWeight > 1, "value replacement fixture has invalid incoming weight")
        player:setCapacity(usedCapacity + incomingWeight - 1)
        F.suppressNearbyMonsters(player:getId())
        F.spawnCorpseMonster(player:getId(), F.valueMonsterName)
        print("PLAYERBOT_GAMEPLAY_TEST VALUE_START")
        return true
    end
    assert(player:getMoney() == 0, "Bot One initial backpack purse was not empty")
    assert(player:getBankBalance() == 1000, "Bot One initial bank balance was not 1000 gp")
    local backpack = player:getSlotItem(CONST_SLOT_BACKPACK)
    local potions = player:getItemCount(F.potionItemId)
    if potions > 0 then assert(player:removeItem(F.potionItemId, potions), "cycle fixture could not remove starter potions") end
    local meat = player:getItemCount(F.meatItemId)
    if meat > 0 then assert(player:removeItem(F.meatItemId, meat), "cycle fixture could not remove starter meat") end
	assert(player:addItem(F.potionItemId, 10), "cycle fixture could not seed completed potion reserves")
	local money = player:getMoney()
	if money > 0 then assert(player:removeMoney(money), "cycle fixture could not clear carried money") end
	assert(player:addMoney(100) and player:setBankBalance(1000), "cycle fixture could not seed completed cash reserves")
    assert(backpack and backpack:getId() == ITEM_BACKPACK, "seeded backpack is missing")
    local lootBag = backpack:addItem(ITEM_BAG, 1)
    assert(lootBag, "test loot bag could not be added")
	assert(lootBag:addItem(F.saleItemId, 1), "depot loot could not be added")
    addEvent(F.spawnDefensiveMonsters, 100, player:getId())
    local depotTile = Tile(F.depotTilePosition)
    assert(depotTile, "fake depot tile is unavailable")
    local initialDepotBagCount = depotTile:getItemCountById(ITEM_BAG)
	local initialDepotSaleItemCount = depotTile:getItemCountById(F.saleItemId)
	addEvent(F.verifyService, 500, player:getId(), initialDepotBagCount, initialDepotSaleItemCount, 500)
    print("PLAYERBOT_GAMEPLAY_TEST START")
    return true
end

F.login:register()
