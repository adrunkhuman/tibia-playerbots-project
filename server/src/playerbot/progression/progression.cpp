/**
 * The Forgotten Server - a free and open-source MMORPG server emulator
 * Copyright (C) 2019 Mark Samman <mark.samman@gmail.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include "otpch.h"

#include "playerbot/core/controller.h"
#include "playerbot/core/stamina_rest.h"
#include "gameclock.h"
#include "playerbot/combat/spell_calibration.h"

namespace playerbot {

// Goal arbitration and reward discovery, claiming, and equipment.

namespace {
	constexpr uint64_t maximumRewardRouteNodes = 100000;
	constexpr uint64_t maximumRewardRouteAttemptNodes = 50000;
	constexpr size_t maximumSimpleRewardRouteSteps = 1024;

	std::string rewardItemSignature(const Item& item)
	{
		std::ostringstream signature;
		signature << item.getID() << ':' << item.getSubType();
		if (const Container* container = item.getContainer()) {
			signature << '[';
			bool first = true;
			for (const Item* child : container->getItemList()) {
				if (!first) signature << ',';
				first = false;
				signature << rewardItemSignature(*child);
			}
			signature << ']';
		}
		return signature.str();
	}
}

void PlayerBotController::emitCombatReadiness(const Player& player, const Position& position, const char* result,
	                                          const std::string& recovery, const std::string& terminalReason,
	                                          uint32_t minimumFreeCapacity) const
{
	Item* left = player.getInventoryItem(CONST_SLOT_LEFT);
	Item* right = player.getInventoryItem(CONST_SLOT_RIGHT);
	Item* armor = player.getInventoryItem(CONST_SLOT_ARMOR);
	Item* backpack = player.getInventoryItem(CONST_SLOT_BACKPACK);
	const PlayerBotEquipmentPlayerSnapshot playerFacts = PlayerBotEquipmentAdapter::player(player);
	const EquipmentLoadout loadout = PlayerBotEquipmentAdapter::loadout(player);
	const PlayerBotFoodInventory food = inventoryPolicy.foodInventory(player);
	const uint16_t potionItemId = recoveryPotionItemId(player.getVocationId());
	const uint32_t currencyWeight = inventoryPolicy.currencyInventoryWeight(player);
	const uint32_t usableCapacity = inventoryPolicy.huntFreeCapacity(player);
	const bool weaponReady = equipmentPolicy.weaponReady(playerFacts, loadout);
	const bool armorReady = armor && equipmentPolicy.isLegalEquipmentItem(playerFacts, loadout.items[CONST_SLOT_ARMOR]) && armor->getArmor() > 0;
	std::ostringstream fields;
	fields << "\"result\":" << jsonString(result)
	       << ",\"vocation_id\":" << player.getVocationId()
	       << ",\"requirements\":[{\"name\":" << jsonString(PlayerBotEquipmentPolicy::weaponRequirement(playerFacts))
	       << ",\"ready\":" << (weaponReady ? "true" : "false")
	       << ",\"left_item_id\":" << (left ? std::to_string(left->getID()) : "null")
	       << ",\"right_item_id\":" << (right ? std::to_string(right->getID()) : "null") << '}'
	       << ",{\"name\":\"armor_loadout\",\"ready\":" << (armorReady && backpack && backpack->getContainer() ? "true" : "false")
	       << ",\"armor_item_id\":" << (armor ? std::to_string(armor->getID()) : "null")
	       << ",\"armor\":" << (armor ? armor->getArmor() : 0) << '}'
	       << ",{\"name\":\"health_potions\",\"ready\":" <<
	          (inventoryPolicy.inventoryItemCount(player, potionItemId) > huntPotionReturnThreshold ? "true" : "false")
	       << ",\"item_id\":" << potionItemId
	       << ",\"count\":" << inventoryPolicy.inventoryItemCount(player, potionItemId)
	       << ",\"return_threshold\":" << huntPotionReturnThreshold
	       << ",\"restock_target\":" << huntPotionRestockTarget << '}';
	for (const PlayerBotSupplyStock& stock : PlayerBotInventoryPolicy::additionalSupplyStocks(player)) {
		const uint32_t reserve = playerBotSupplyHuntReserve(stock.rule.kind, stock.rule.returnThreshold, supplyRecovery.active());
		fields << ",{\"name\":\"supply\",\"kind\":" << jsonString(playerBotSupplyKindName(stock.rule.kind))
		       << ",\"ready\":" << (stock.count > reserve ? "true" : "false")
		       << ",\"item_id\":" << stock.rule.itemId << ",\"count\":" << stock.count
		       << ",\"return_threshold\":" << stock.rule.returnThreshold
		       << ",\"effective_return_threshold\":" << reserve << ",\"restock_target\":" << stock.rule.target << '}';
	}
	fields << ",{\"name\":\"food\",\"required\":false,\"ready\":true"
	       << ",\"count\":" << food.count << ",\"preferred\":" << preferredFoodCount
	       << ",\"reclaimable_weight\":" << food.weight
	       << ",\"preference_utility\":" <<
	          std::max<int32_t>(0, static_cast<int32_t>(preferredFoodCount -
	              std::min<uint32_t>(preferredFoodCount, food.count))) * foodPreferenceUtility << '}'
	       << ",{\"name\":\"free_capacity\",\"ready\":" << (usableCapacity >= minimumFreeCapacity ? "true" : "false")
	       << ",\"current\":" << player.getFreeCapacity() << ",\"reclaimable_food\":" << food.weight
	       << ",\"reclaimable_currency\":" << currencyWeight
	       << ",\"effective\":" << usableCapacity << ",\"minimum\":" << minimumFreeCapacity << "}]"
	       << ",\"selected_recovery\":" << (recovery.empty() ? "null" : jsonString(recovery))
	       << ",\"terminal_reason\":" << (terminalReason.empty() ? "null" : jsonString(terminalReason));
	emit("combat_readiness", position, fields.str());
}

PlayerBotEquipmentReadinessInput PlayerBotController::equipmentReadinessInput(const Player& player) const
{
	const Item* backpack = player.getInventoryItem(CONST_SLOT_BACKPACK);
	const auto stocks = PlayerBotInventoryPolicy::additionalSupplyStocks(player);
	const auto* throwingWeapon = playerBotSupplyStock(stocks, PlayerBotSupplyKind::ThrowingWeapon);
	return {backpack && backpack->getContainer(),
	        supplyRecovery.active() || huntSuppliesReady(player),
	        inventoryPolicy.huntFreeCapacity(player), returnCapacityThreshold,
	        throwingWeapon && throwingWeapon->rule.active() && throwingWeapon->count == 0};
}

bool PlayerBotController::beginReadinessEquipment(Player* player, const Position& position, const char* reason, bool resumeService)
{
	if (!player) return false;
	Item* item = nullptr;
	EquipmentUpgrade upgrade{};
	const bool available = PlayerBotEquipmentAdapter::findCarriedUpgrade(equipmentPolicy, *player, item, upgrade);
	PlayerBotReadinessEquipmentObservation observation;
	observation.actionAvailable = player->canDoAction();
	observation.upgradeAvailable = available;
	if (available) {
		observation.itemId = item->getID();
		observation.slot = upgrade.slot;
	}
	Container* containerToOpen = available ? dynamic_cast<Container*>(item->getParent()) : nullptr;
	if (containerToOpen && player->getContainerID(containerToOpen) < 0) {
		observation.openContainerRequired = true;
		while (Container* parent = dynamic_cast<Container*>(containerToOpen->getParent())) {
			if (player->getContainerID(parent) >= 0) break;
			containerToOpen = parent;
		}
		Position source;
		uint8_t index = 0;
		g_game.internalGetPosition(static_cast<Item*>(containerToOpen), source, index);
		uint8_t containerId = rewardContainerIdBase;
		while (containerId <= maximumContainerId && player->getContainerByID(containerId)) ++containerId;
		observation.containerAccessAvailable = containerId <= maximumContainerId && source.x == 0xFFFF;
	}
	const PlayerBotReadinessEquipmentCommand command = progressionRuntime.beginReadinessEquipment(
		observation, resumeService, maximumProgressionAttempts);
	if (command.type == PlayerBotReadinessEquipmentCommandType::None) return false;
	if (command.type == PlayerBotReadinessEquipmentCommandType::ServiceFallback) {
		emit("action_result", position, "\"action\":\"open_readiness_container\",\"result\":\"failed\",\"reason\":" + jsonString(command.reason));
		beginService(player, position, "readiness_container_access_failed");
		schedule(navigationInterval);
		return true;
	}
	if (command.type == PlayerBotReadinessEquipmentCommandType::OpenContainer) {
		Position source;
		uint8_t index = 0;
		Item* containerItem = static_cast<Item*>(containerToOpen);
		g_game.internalGetPosition(containerItem, source, index);
		uint8_t containerId = rewardContainerIdBase;
		while (containerId <= maximumContainerId && player->getContainerByID(containerId)) ++containerId;
		telemetry.recordActionAttempt();
		g_game.playerUseItem(playerId, source, index, containerId, containerItem->getClientID());
		emit("action_result", position, "\"action\":\"open_readiness_container\",\"result\":\"requested\",\"item_id\":" +
		     std::to_string(containerItem->getID()) + ",\"container_id\":" + std::to_string(containerId));
		schedule(navigationDecisionDelay(*player));
		return true;
	}
	Position source;
	uint8_t index = 0;
	g_game.internalGetPosition(item, source, index);
	telemetry.recordActionAttempt();
	g_game.playerMoveItem(player, source, item->getClientID(), index, Position(0xFFFF, command.slot, 0), item->getItemCount(), item, nullptr);
	emit("action_result", position, "\"action\":\"equip_readiness\",\"result\":\"requested\",\"item_id\":" +
	     std::to_string(command.itemId) + ",\"slot\":" + std::to_string(command.slot) + ",\"reason\":" + jsonString(reason));
	schedule(navigationDecisionDelay(*player));
	return true;
}

void PlayerBotController::processReadinessEquipment(Player* player, const Position& position)
{
	const PlayerBotReadinessEquipmentSnapshot pending = progressionRuntime.readinessEquipmentSnapshot();
	Item* equipped = pending.slot == CONST_SLOT_WHEREEVER ? nullptr : player->getInventoryItem(pending.slot);
	Item* carriedUpgrade = nullptr;
	EquipmentUpgrade upgrade{};
	const PlayerBotEquipmentPlayerSnapshot playerFacts = PlayerBotEquipmentAdapter::player(*player);
	const EquipmentLoadout loadout = PlayerBotEquipmentAdapter::loadout(*player);
	const PlayerBotEquipmentReadiness readiness = equipmentPolicy.combatReadiness(
		playerFacts, loadout, PlayerBotEquipmentAdapter::findCarriedUpgrade(equipmentPolicy, *player, carriedUpgrade, upgrade), equipmentReadinessInput(*player));
	const PlayerBotReadinessEquipmentCommand command = progressionRuntime.advanceReadinessEquipment(
		{false, false, 0, CONST_SLOT_WHEREEVER, false, true, equipped && equipped->getID() == pending.itemId, readiness.ready}, maximumProgressionAttempts);
	if (command.type == PlayerBotReadinessEquipmentCommandType::ServiceFallback) {
		emit("action_result", position, "\"action\":\"equip_readiness\",\"result\":\"failed\",\"reason\":\"move_not_verified\"");
		emitCombatReadiness(*player, position, "failed", readiness.recovery, readiness.terminalReason);
		if (!readiness.terminalReason.empty()) beginAdversityWait(("combat_readiness_" + readiness.terminalReason).c_str(), position);
		else { beginService(player, position, "readiness_equipment_move_failed"); schedule(navigationInterval); }
		return;
	}
	if (command.type == PlayerBotReadinessEquipmentCommandType::Retry && !(equipped && equipped->getID() == pending.itemId)) {
		if (!beginReadinessEquipment(player, position, "readiness_retry")) schedule(navigationDecisionDelay(*player));
		return;
	}
	emit("action_result", position, "\"action\":\"equip_readiness\",\"result\":\"success\",\"item_id\":" +
	     std::to_string(command.itemId) + ",\"slot\":" + std::to_string(command.slot));
	emitCombatReadiness(*player, position, readiness.ready ? "ready" : "recovery", readiness.recovery, readiness.terminalReason);
	if (command.type == PlayerBotReadinessEquipmentCommandType::ResumeService) { schedule(SCHEDULER_MINTICKS); return; }
	if (command.type == PlayerBotReadinessEquipmentCommandType::StartHunt) {
		if (huntCoordinator.huntActive()) { schedule(SCHEDULER_MINTICKS); return; }
		startHunt(player, position, "readiness_carried_upgrade");
		return;
	}
	ensureCombatReady(player, position, "readiness_upgrade_incomplete");
}

bool PlayerBotController::ensureCombatReady(Player* player, const Position& position, const char* reason, bool requireCapacity)
{
	if (!player || !equipmentPolicy.managesEquipment(PlayerBotEquipmentAdapter::player(*player))) {
		return true;
	}
	Item* carriedUpgrade = nullptr;
	EquipmentUpgrade upgrade{};
	const PlayerBotEquipmentPlayerSnapshot playerFacts = PlayerBotEquipmentAdapter::player(*player);
	const EquipmentLoadout loadout = PlayerBotEquipmentAdapter::loadout(*player);
	if (recoveryEquipment || recoveryWeaponPlanning ||
	    (supplyRecovery.active() && fixtureDriver.huntObservation().selectRegion &&
	     (!equipmentPolicy.weaponReady(playerFacts, loadout) || !equipmentPolicy.armorReady(playerFacts, loadout)) &&
	     !PlayerBotEquipmentAdapter::findCarriedUpgrade(equipmentPolicy, *player, carriedUpgrade, upgrade))) {
		const auto input = equipmentReadinessInput(*player);
		if (input.backpackReady &&
		    (!requireCapacity || input.effectiveFreeCapacity >= input.minimumFreeCapacity)) {
			if (recoveryEquipment && huntCoordinator.huntActive() && !recoveryEquipment->switching &&
			    (loadout.itemIds[CONST_SLOT_LEFT] != recoveryEquipment->target.itemIds[CONST_SLOT_LEFT] ||
			     loadout.itemIds[CONST_SLOT_RIGHT] != recoveryEquipment->target.itemIds[CONST_SLOT_RIGHT] ||
			     !playerBotRecoveryCombatMatches(equipmentPolicy.combatProfile(playerFacts, loadout),
			         equipmentPolicy.combatProfile(playerFacts, recoveryEquipment->target)))) {
				const auto& target = recoveryEquipment->target;
				const auto canReplenish = [&](slots_t hand, slots_t other) {
					const auto& weapon = target.items[hand];
					const bool breakableDistance = weapon.weaponType == PlayerBotEquipmentWeaponType::Distance &&
					                               weapon.breakChance > 0;
					return playerBotRecoveryThrowingWeaponDepleted(
					    loadout.itemIds[hand], target.itemIds[hand], breakableDistance,
					    loadout.itemIds[other], target.itemIds[other],
					    target.itemIds[hand] != 0 && g_game.findItemOfType(player, target.itemIds[hand], true) != nullptr);
				};
				if (canReplenish(CONST_SLOT_LEFT, CONST_SLOT_RIGHT) ||
				    canReplenish(CONST_SLOT_RIGHT, CONST_SLOT_LEFT)) {
					recoveryEquipment->switching = true;
					recoveryEquipment->replenishing = true;
					recoveryEquipment->attempts = 0;
					processRecoveryEquipment(*player, position);
					return false;
				}
				finishHuntAndReturn(player, position, "recovery_loadout_changed");
				schedule(SCHEDULER_MINTICKS);
				return false;
			}
			if (!recoveryEquipment) recoveryWeaponPlanning = true;
			return true;
		}
	}
	PlayerBotEquipmentReadinessInput readinessInput = equipmentReadinessInput(*player);
	if (!requireCapacity) readinessInput.minimumFreeCapacity = 0;
	const PlayerBotEquipmentReadiness readiness = equipmentPolicy.combatReadiness(
		playerFacts, loadout, PlayerBotEquipmentAdapter::findCarriedUpgrade(equipmentPolicy, *player, carriedUpgrade, upgrade), readinessInput);
	if (readiness.ready) {
		unfundedReadinessRepairFunds.reset();
		if (std::strcmp(reason, "readiness_continuous_check") != 0) {
			emitCombatReadiness(*player, position, "ready", {}, {});
		}
		return true;
	}
	emitCombatReadiness(*player, position, "recovery", readiness.recovery, readiness.terminalReason,
		readinessInput.minimumFreeCapacity);
	if (readiness.recovery == "equip_carried") {
		if (!beginReadinessEquipment(player, position, reason)) schedule(navigationDecisionDelay(*player));
		return false;
	}
	if (readiness.recovery == "service") {
		// A completed survival restock may buy nothing. Without a weapon the
		// bot cannot earn hunt income; do not repeat the same unfunded service.
		if (readinessInput.restockableWeaponMissing &&
		    supplyRecovery.restockBlocked(player->getMoney() + player->getBankBalance(),
		        playerBotSupplyStockKey(supplyStocks(*player)))) {
			emitCombatReadiness(*player, position, "failed", readiness.recovery, "throwing_weapon_restock_blocked");
			beginAdversityWait("combat_readiness_throwing_weapon_restock_blocked", position);
			return false;
		}
		const PlayerBotSupplyStock* exhausted = readinessInput.suppliesReady ? nullptr :
		    playerBotExhaustedSupply(supplyStocks(*player), supplyRecovery.active());
		beginService(player, position,
		    exhausted ? playerBotSupplyExhaustedReason(exhausted->rule.kind) : "combat_readiness_service");
		schedule(navigationInterval);
		return false;
	}
	if (readiness.recovery == "acquire_weapon" || readiness.recovery == "acquire_armor") {
		auto repair = readinessRepairFailures < maximumProgressionAttempts ?
		    evaluateEquipmentOffers(*player, position) : std::nullopt;
		if (repair && repair->rule == PlayerBotEquipmentDecisionRule::ReadinessRepair) {
			beginEquipmentPurchase(*player, position, std::move(*repair));
			schedule(SCHEDULER_MINTICKS);
			return false;
		}
		const std::string missing = readiness.recovery == "acquire_weapon" ?
		    std::string("missing_") + PlayerBotEquipmentPolicy::weaponRequirement(playerFacts) : "missing_legal_armor";
		// Death can strip gear and coins. A depot visit may sell stored loot and
		// fund the repair, so try service once per observed fund level before
		// treating the gap as terminal.
		const uint64_t funds = player->getMoney() + player->getBankBalance();
		if (unfundedReadinessRepairFunds != funds) {
			unfundedReadinessRepairFunds = funds;
			emitCombatReadiness(*player, position, "recovery", readiness.recovery, missing + "_unfunded",
			    readinessInput.minimumFreeCapacity);
			beginService(player, position, "readiness_repair_unfunded");
			schedule(navigationInterval);
			return false;
		}
		if ((readiness.recovery == "acquire_weapon" || readiness.recovery == "acquire_armor") &&
		    fixtureDriver.huntObservation().selectRegion && readinessInput.backpackReady) {
			enterSupplyRecovery(position, funds, UINT64_MAX,
			    readiness.recovery == "acquire_weapon" ? "normal_weapon_unfunded" : "normal_armor_unfunded");
			recoveryWeaponPlanning = true;
			return true; // Permission to plan, not to execute without a proved outing.
		}
		emitCombatReadiness(*player, position, "failed", readiness.recovery, missing, readinessInput.minimumFreeCapacity);
		beginAdversityWait(("combat_readiness_" + missing).c_str(), position);
		return false;
	}
	if (readiness.recovery == "acquire_backpack") {
		auto backpack = evaluateEquipmentOffers(*player, position);
		if (backpack && backpack->backpackAcquisition) {
			beginEquipmentPurchase(*player, position, std::move(*backpack));
			schedule(SCHEDULER_MINTICKS);
		} else {
			beginAdversityWait("combat_readiness_backpack_unavailable", position);
		}
		return false;
	}
	beginAdversityWait(("combat_readiness_" + readiness.terminalReason).c_str(), position);
	return false;
}

std::string PlayerBotController::rewardInspectionItemsJson(const RewardInspection& inspection) const
{
	std::ostringstream json;
	json << '[';
	bool firstItem = true;
	for (const RewardItemInspection& item : inspection.items) {
		if (!firstItem) {
			json << ',';
		}
		firstItem = false;
		json << "{\"item_id\":" << item.itemId << ",\"name\":" << jsonString(Item::items[item.itemId].name)
		     << ",\"count\":" << item.count << ",\"depth\":" << item.depth
		     << ",\"root_ordinal\":" << item.rootOrdinal << ",\"path\":[";
		for (size_t index = 0; index < item.path.size(); ++index) {
			if (index != 0) {
				json << ',';
			}
			json << item.path[index];
		}
		json << "],\"classes\":[";
		for (size_t index = 0; index < item.classes.size(); ++index) {
			if (index != 0) {
				json << ',';
			}
			json << jsonString(item.classes[index]);
		}
		json << "],\"worth\":" << item.worth << ",\"sell_value\":" << item.sellValue << '}';
	}
	json << ']';
	return json.str();
}

Container* PlayerBotController::playerBackpack(Player& player) const
{
	Item* backpackItem = player.getInventoryItem(CONST_SLOT_BACKPACK);
	return backpackItem ? backpackItem->getContainer() : nullptr;
}

uint32_t PlayerBotController::matchingRewardRootCount(Player& player, const std::string& signature) const
{
	uint32_t count = 0;
	for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
		Item* item = player.getInventoryItem(static_cast<slots_t>(slot));
		if (item && rewardItemSignature(*item) == signature) {
			++count;
		}
	}
	if (Container* backpack = playerBackpack(player)) {
		count += static_cast<uint32_t>(std::count_if(backpack->getItemList().begin(), backpack->getItemList().end(),
		                                            [&signature](const Item* item) {
			                                            return rewardItemSignature(*item) == signature;
		                                            }));
	}
	return count;
}

Item* PlayerBotController::findMatchingRewardRoot(Player& player, const std::string& signature) const
{
	for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
		Item* item = player.getInventoryItem(static_cast<slots_t>(slot));
		if (item && rewardItemSignature(*item) == signature) {
			return item;
		}
	}
	Container* backpack = playerBackpack(player);
	if (!backpack) {
		return nullptr;
	}
	for (Item* item : backpack->getItemList()) {
		if (rewardItemSignature(*item) == signature) {
			return item;
		}
	}
	return nullptr;
}

Item* PlayerBotController::resolveRewardPath(Item* root, const std::vector<uint16_t>& path, size_t length) const
{
	Item* current = root;
	for (size_t depth = 0; depth < length; ++depth) {
		Container* container = current ? current->getContainer() : nullptr;
		if (!container || path[depth] >= container->size()) {
			return nullptr;
		}
		current = container->getItemByIndex(path[depth]);
	}
	return current;
}

PlayerBotRewardObservation::ItemAccess PlayerBotController::observeRewardItemAccess(Player& player, size_t& containerDepth) const
{
	Container* backpack = playerBackpack(player);
	if (!backpack || !player.getInventoryItem(CONST_SLOT_BACKPACK)) return PlayerBotRewardObservation::ItemAccess::BackpackUnavailable;
	if (player.getContainerByID(backpackContainerId) != backpack) {
		return player.canDoAction() ? PlayerBotRewardObservation::ItemAccess::BackpackClosed :
		                              PlayerBotRewardObservation::ItemAccess::ActionUnavailable;
	}

	const auto& reward = progressionRuntime.reward().plan();
	Item* root = findMatchingRewardRoot(player, reward.rootSignature);
	if (!root) {
		Item* extracted = g_game.findItemOfType(&player, reward.itemId, true);
		return extracted && isRewardClaimed(player, reward.uniqueId) ? PlayerBotRewardObservation::ItemAccess::Ready :
		                                                     PlayerBotRewardObservation::ItemAccess::RootUnavailable;
	}
	if (reward.selectedItemPath.size() > maximumContainerId - rewardContainerIdBase + 1) {
		return PlayerBotRewardObservation::ItemAccess::DepthUnsupported;
	}
	for (size_t depth = 0; depth < reward.selectedItemPath.size(); ++depth) {
		Item* ancestor = resolveRewardPath(root, reward.selectedItemPath, depth);
		Container* container = ancestor ? ancestor->getContainer() : nullptr;
		if (!container) {
			return PlayerBotRewardObservation::ItemAccess::PathInvalid;
		}
		const uint8_t containerId = static_cast<uint8_t>(rewardContainerIdBase + depth);
		if (player.getContainerByID(containerId) == container) {
			continue;
		}
		Position sourcePosition;
		uint8_t sourceIndex = 0;
		g_game.internalGetPosition(ancestor, sourcePosition, sourceIndex);
		if (sourcePosition.x != 0xFFFF) {
			return PlayerBotRewardObservation::ItemAccess::ContainerPositionUnavailable;
		}
		containerDepth = depth;
		return player.canDoAction() ? PlayerBotRewardObservation::ItemAccess::ContainerOpenRequired :
		                              PlayerBotRewardObservation::ItemAccess::ActionUnavailable;
	}
	Item* selectedItem = resolveRewardPath(root, reward.selectedItemPath, reward.selectedItemPath.size());
	return selectedItem && selectedItem->getID() == reward.itemId ? PlayerBotRewardObservation::ItemAccess::Ready :
	                                                               PlayerBotRewardObservation::ItemAccess::ItemPathInvalid;
}

Item* PlayerBotController::rewardItemForAccess(Player& player) const
{
	const auto& reward = progressionRuntime.reward().plan();
	Item* root = findMatchingRewardRoot(player, reward.rootSignature);
	if (!root) {
		Item* extracted = g_game.findItemOfType(&player, reward.itemId, true);
		return extracted && isRewardClaimed(player, reward.uniqueId) ? extracted : nullptr;
	}
	return resolveRewardPath(root, reward.selectedItemPath, reward.selectedItemPath.size());
}

void PlayerBotController::openRewardBackpack(Player& player)
{
	Item* backpack = player.getInventoryItem(CONST_SLOT_BACKPACK);
	if (!backpack) return;
	player.closeContainer(backpackContainerId);
	g_game.playerUseItem(playerId, Position(0xFFFF, CONST_SLOT_BACKPACK, 0), 0, backpackContainerId, backpack->getClientID());
}

void PlayerBotController::openRewardContainer(Player& player, const Position& position, size_t depth)
{
	Item* root = findMatchingRewardRoot(player, progressionRuntime.reward().plan().rootSignature);
	Item* ancestor = root ? resolveRewardPath(root, progressionRuntime.reward().plan().selectedItemPath, depth) : nullptr;
	if (!ancestor) return;
	Position sourcePosition;
	uint8_t sourceIndex = 0;
	g_game.internalGetPosition(ancestor, sourcePosition, sourceIndex);
	if (sourcePosition.x != 0xFFFF) return;
	const uint8_t containerId = static_cast<uint8_t>(rewardContainerIdBase + depth);
	player.closeContainer(containerId);
	g_game.playerUseItem(playerId, sourcePosition, sourceIndex, containerId, ancestor->getClientID());
	emit("action_result", position,
	     "\"action\":\"open_reward_container\",\"result\":\"requested\",\"container_id\":" +
	         std::to_string(containerId) + ",\"depth\":" + std::to_string(depth) +
	         ",\"item_id\":" + std::to_string(ancestor->getID()));
}

bool PlayerBotController::isRewardPosition(const Player& player, const Position& position) const
{
	return position.z < MAP_MAX_LAYERS && player.getTown();
}

bool PlayerBotController::isRewardClaimed(const Player& player, uint16_t uniqueId) const
{
	int32_t storageValue = -1;
	return player.getStorageValue(uniqueId, storageValue) && storageValue != -1;
}

bool PlayerBotController::planSimpleRewardApproach(Player& player, const Position& rewardPosition, Position& approachPosition,
                              std::deque<PlayerBotNavigationStep>& approachSteps, uint64_t& expandedNodes,
	                          uint64_t maximumExpandedNodes, uint32_t& routeSteps, uint32_t& dangerCost,
	                          double& maximumDanger)
{
	const Position currentPosition = player.getPosition();
	expandedNodes = 0;
	routeSteps = 0;
	dangerCost = 0;
	maximumDanger = 0;
	if (Position::areInRange<1, 1, 0>(currentPosition, rewardPosition)) {
		approachPosition = currentPosition;
		approachSteps.clear();
		return true;
	}
	std::vector<Position> candidates;
	candidates.reserve(8);
	for (int32_t xOffset = -1; xOffset <= 1; ++xOffset) {
		for (int32_t yOffset = -1; yOffset <= 1; ++yOffset) {
			if (xOffset == 0 && yOffset == 0) {
				continue;
			}
			const Position candidate(rewardPosition.x + xOffset, rewardPosition.y + yOffset, rewardPosition.z);
			Tile* tile = g_game.map.getTile(candidate);
			if (!tile || (candidate != currentPosition && tile->queryAdd(0, player, 1, 0) != RETURNVALUE_NOERROR)) {
				continue;
			}
			candidates.push_back(candidate);
		}
	}
	std::sort(candidates.begin(), candidates.end(), [&currentPosition](const Position& left, const Position& right) {
		return Position::getDistanceX(currentPosition, left) + Position::getDistanceY(currentPosition, left) <
		       Position::getDistanceX(currentPosition, right) + Position::getDistanceY(currentPosition, right);
	});
	const uint32_t maximumDangerCost = static_cast<uint32_t>(riskProfile.maximumRouteHealthLoss * riskProfile.healthLossCost);
	bool selected = false;
	bool selectedSafe = false;
	uint64_t selectedCost = std::numeric_limits<uint64_t>::max();
	const PlayerBotNavigationCostPolicy costPolicy = navigationCostPolicy(player);
	const PlayerBotNavigator navigator;
	const PlayerBotTopology& topology = PlayerBotTopology::instance();
	// Simple reward routes reject UseDoor/UseRope/UseShovel/NpcTravel and >1024 steps.
	// Pre-filter with cached no-tool coarse reachability before running any Dijkstra.
	const auto simpleDistancesPtr = topology.cachedDistancesFrom(currentPosition, false, false, player.getLevel());
	auto completeRoute = [&](const Position& destination, uint64_t nodeBudget) {
		PlayerBotNavigationRoutePlan plan;
		plan.metrics.attempted = true;
		plan.metrics.result = PlayerBotNavigationResult::Reached;
		plan.metrics.dangerAware = costPolicy.enabled();
		if (currentPosition != destination &&
		    !topology.distanceTo(*simpleDistancesPtr, destination).has_value()) {
			plan.metrics.result = PlayerBotNavigationResult::Unreachable;
			return plan;
		}
		Position segmentStart = currentPosition;
		std::set<Position> portalDestinations;
		while (segmentStart != destination) {
			const auto topologyRoute = topology.route(segmentStart, destination, {}, false, false,
			                                                 player.getLevel(), &costPolicy);
			if (!topologyRoute) { plan.metrics.result = PlayerBotNavigationResult::Unreachable; break; }
			const Position segmentDestination = topologyRoute->waypoint;
			std::deque<PlayerBotNavigationStep> segment;
			uint64_t segmentNodes = 0;
			PlayerBotNavigationCostSummary segmentCost;
			const PlayerBotNavigationResult result = navigator.planFrom(
			    player, segmentStart, segmentDestination, {}, segment, segmentNodes,
			    nodeBudget > plan.metrics.expandedNodes ? nodeBudget - plan.metrics.expandedNodes : 0,
			    &plan.metrics.closestPosition, &costPolicy, &segmentCost);
			plan.metrics.expandedNodes += segmentNodes;
			if (result != PlayerBotNavigationResult::Reached) { plan.metrics.result = result; break; }
			plan.metrics.movementCost = static_cast<uint32_t>(std::min<uint64_t>(
			    static_cast<uint64_t>(plan.metrics.movementCost) + segmentCost.movementCost,
			    std::numeric_limits<uint32_t>::max()));
			plan.metrics.dangerCost = static_cast<uint32_t>(std::min<uint64_t>(
			    static_cast<uint64_t>(plan.metrics.dangerCost) + segmentCost.dangerCost,
			    std::numeric_limits<uint32_t>::max()));
			plan.metrics.maximumHealthLossPerSecond = std::max(
			    plan.metrics.maximumHealthLossPerSecond, segmentCost.maximumHealthLossPerSecond);
			plan.steps.insert(plan.steps.end(), segment.begin(), segment.end());
			if (!topologyRoute->portal) { segmentStart = segmentDestination; continue; }
			const PlayerBotTopologyPortal& portal = *topologyRoute->portal;
			if (!portalDestinations.insert(portal.destination).second) {
				plan.metrics.result = PlayerBotNavigationResult::Unreachable;
				break;
			}
			PlayerBotNavigationStep step;
			switch (portal.action) {
				case PlayerBotTopologyPortalAction::Move: step.action = PlayerBotNavigationAction::Move; break;
				case PlayerBotTopologyPortalAction::Use: step.action = PlayerBotNavigationAction::Use; break;
				case PlayerBotTopologyPortalAction::UseDoor: step.action = PlayerBotNavigationAction::UseDoor; break;
				case PlayerBotTopologyPortalAction::UseRope: step.action = PlayerBotNavigationAction::UseRope; break;
				case PlayerBotTopologyPortalAction::UseShovel: step.action = PlayerBotNavigationAction::UseShovel; break;
			}
			step.direction = portal.direction;
			step.target = portal.target;
			step.expectedPosition = portal.destination;
			step.itemId = portal.itemId;
			step.topologyPortal = true;
			plan.steps.push_back(step);
			const uint32_t portalDanger = costPolicy.dangerCost(portal.destination, 1000);
			plan.metrics.dangerCost = static_cast<uint32_t>(std::min<uint64_t>(
			    static_cast<uint64_t>(plan.metrics.dangerCost) + portalDanger,
			    std::numeric_limits<uint32_t>::max()));
			plan.metrics.maximumHealthLossPerSecond = std::max(
			    plan.metrics.maximumHealthLossPerSecond, costPolicy.dangerAt(portal.destination));
			segmentStart = portal.destination;
			if (plan.metrics.expandedNodes >= nodeBudget) { plan.metrics.result = PlayerBotNavigationResult::NodeLimit; break; }
		}
		plan.metrics.steps = plan.steps.size();
		return plan;
	};
	for (const Position& candidate : candidates) {
			if (expandedNodes >= maximumExpandedNodes) break;
			std::deque<PlayerBotNavigationStep> steps;
			uint64_t candidateExpandedNodes = 0;
			const auto startedAt = std::chrono::steady_clock::now();
			const PlayerBotNavigationRoutePlan routePlan = candidate == currentPosition ? PlayerBotNavigationRoutePlan{} :
				completeRoute(candidate, std::min<uint64_t>(maximumRewardRouteAttemptNodes,
				    maximumExpandedNodes - expandedNodes));
			const PlayerBotNavigationResult planResult = candidate == currentPosition ? PlayerBotNavigationResult::Reached : routePlan.metrics.result;
			if (candidate != currentPosition) {
				steps = routePlan.steps;
				candidateExpandedNodes = routePlan.metrics.expandedNodes;
				expandedNodes += candidateExpandedNodes;
			}
			const bool planned = planResult == PlayerBotNavigationResult::Reached;
			telemetry.recordPathfindingAttempt(std::chrono::duration_cast<std::chrono::microseconds>(
				std::chrono::steady_clock::now() - startedAt));
			if (!planned || (candidate != currentPosition && steps.empty())) {
				continue;
			}
			const bool simple = std::none_of(steps.begin(), steps.end(), [](const PlayerBotNavigationStep& step) {
				return step.action == PlayerBotNavigationAction::UseDoor ||
				       step.action == PlayerBotNavigationAction::UseRope ||
				       step.action == PlayerBotNavigationAction::UseShovel ||
				       step.action == PlayerBotNavigationAction::NpcTravel;
			});
			if (!simple || steps.size() > maximumSimpleRewardRouteSteps) {
				continue;
			}
			const bool safe = routePlan.metrics.dangerCost <= maximumDangerCost &&
			                  routePlan.metrics.maximumHealthLossPerSecond <= riskProfile.maximumHealthLossPerSecond;
			const uint64_t weightedCost = static_cast<uint64_t>(routePlan.metrics.steps) * 10 + routePlan.metrics.dangerCost;
			if (selected && ((!safe && selectedSafe) || (safe == selectedSafe && weightedCost >= selectedCost))) continue;
			selected = true;
			selectedSafe = safe;
			selectedCost = weightedCost;
			approachPosition = candidate;
			approachSteps = std::move(steps);
			dangerCost = routePlan.metrics.dangerCost;
			maximumDanger = routePlan.metrics.maximumHealthLossPerSecond;
			routeSteps = candidate == currentPosition ? 0 : static_cast<uint32_t>(routePlan.metrics.steps);
	}
	return selected;
}

void PlayerBotController::emitRewardCandidate(const PlayerBotRewardPlan& candidate, const Position& position, const char* result,
                         const char* reason)
{
	std::ostringstream fields;
	fields << "\"goal\":\"pickup_reward\",\"candidate_id\":" << candidate.uniqueId
	       << ",\"acquisition_source\":\"map_reward\""
	       << ",\"result\":" << jsonString(result)
	       << ",\"item_id\":" << candidate.itemId
	       << ",\"root_item_id\":" << candidate.rootItemId
	       << ",\"slot\":" << static_cast<int32_t>(candidate.slot)
	       << ",\"metric\":" << jsonString(candidate.metric)
	       << ",\"current_value\":" << candidate.currentValue
	       << ",\"candidate_value\":" << candidate.candidateValue
	       << ",\"benefit\":" << candidate.benefit
	       << ",\"known_utility\":" << candidate.knownUtility
	       << ",\"item_count\":" << candidate.itemCount
	       << ",\"container_count\":" << candidate.containerCount
	       << ",\"unknown_count\":" << candidate.unknownCount
	       << ",\"currency_value\":" << candidate.currencyValue
	       << ",\"sell_value\":" << candidate.sellValue
	       << ",\"equipment_upgrade_count\":" << candidate.equipmentUpgradeCount
	       << ",\"travel_steps\":" << candidate.travelSteps
	       << ",\"travel_danger_cost\":" << candidate.travelDangerCost
	       << ",\"maximum_travel_danger\":" << candidate.maximumTravelDanger
	       << ",\"destination\":{\"x\":" << candidate.itemPosition.x
	       << ",\"y\":" << candidate.itemPosition.y << ",\"z\":"
	       << static_cast<uint16_t>(candidate.itemPosition.z) << '}';
	if (reason) {
		fields << ",\"reason\":" << jsonString(reason);
	}
	// Reward goals are re-evaluated every few seconds; log a candidate only
	// when its outcome changes, as reward inspections do.
	const std::string record = fields.str();
	const size_t fingerprint = std::hash<std::string>{}(record);
	auto [previous, inserted] = rewardCandidateFingerprints.try_emplace(candidate.uniqueId, fingerprint);
	if (!inserted) {
		if (previous->second == fingerprint) return;
		previous->second = fingerprint;
	}
	emit("strategy_candidate", position, record);
}

void PlayerBotController::emitRewardInspection(uint16_t uniqueId, const Position& rewardPosition,
                          const RewardInspection& inspection, const Position& position)
{
	std::ostringstream fields;
	fields << "\"goal\":\"pickup_reward\",\"candidate_id\":" << uniqueId
	       << ",\"acquisition_source\":\"map_reward\""
	       << ",\"result\":\"inspected\",\"recursive\":true"
	       << ",\"known_utility\":" << inspection.knownUtility
	       << ",\"item_count\":" << inspection.itemCount
	       << ",\"container_count\":" << inspection.containerCount
	       << ",\"unknown_count\":" << inspection.unknownCount
	       << ",\"currency_value\":" << inspection.currencyValue
	       << ",\"sell_value\":" << inspection.sellValue
	       << ",\"equipment_upgrade_count\":" << inspection.equipmentUpgradeCount
	       << ",\"equipment_rule\":" << (inspection.bestEquipment ?
	              jsonString(PlayerBotEquipmentPolicy::decisionRuleName(inspection.bestEquipment->rule)) : "null")
	       << ",\"equipment_rejection\":" << (inspection.equipmentRejection.empty() ?
	              "null" : jsonString(inspection.equipmentRejection))
	       << ",\"destination\":{\"x\":" << rewardPosition.x << ",\"y\":" << rewardPosition.y
	       << ",\"z\":" << static_cast<uint16_t>(rewardPosition.z) << '}'
	       << ",\"items\":" << rewardInspectionItemsJson(inspection);
	const std::string fingerprint = fields.str();
	auto previous = rewardInspectionFingerprints.find(uniqueId);
	if (previous != rewardInspectionFingerprints.end() && previous->second == fingerprint) {
		return;
	}
	rewardInspectionFingerprints[uniqueId] = fingerprint;
	emit("reward_inspection", position, fingerprint);
}

bool PlayerBotController::findPickupReward(Player& player, const Position& position, PlayerBotRewardPlan& reward,
                       std::deque<PlayerBotNavigationStep>& rewardSteps)
{
	if (!fixtureDriver.mapRewardsEnabled()) return false;
	const PlayerBotEquipmentPlayerSnapshot playerFacts = PlayerBotEquipmentAdapter::player(player);
	const EquipmentLoadout currentLoadout = PlayerBotEquipmentAdapter::loadout(player);
	const PlayerBotCombatProfile currentProfile = equipmentPolicy.combatProfile(playerFacts, currentLoadout);
	const EquipmentHuntSummary currentHunts = equipmentHuntSummary(player, currentProfile);
	const bool currentReady = equipmentPolicy.loadoutReady(playerFacts, currentLoadout, equipmentReadinessInput(player));
	const uint16_t potionItemId = recoveryPotionItemId(player.getVocationId());
	std::map<std::pair<uint16_t, uint32_t>, EquipmentOfferEvaluation> equipmentEvaluations;
	size_t simulatedItems = 0;
	auto inspect = [&](const std::vector<Item*>& roots, uint32_t additionalWeight) {
		PlayerBotRewardInspectionSnapshot snapshot;
		std::function<void(const Item&, uint16_t, std::vector<uint16_t>&, const std::string&)> inspectItem;
		inspectItem = [&](const Item& item, uint16_t rootOrdinal, std::vector<uint16_t>& path, const std::string& rootSignature) {
			PlayerBotRewardItemObservation observed;
			observed.itemId = item.getID();
			observed.count = item.getItemCount();
			observed.depth = static_cast<uint32_t>(path.size());
			observed.rootOrdinal = rootOrdinal;
			observed.path = path;
			observed.rootSignature = rootSignature;
			observed.worth = item.getWorth();
			observed.container = item.getContainer() != nullptr;
			observed.potion = item.getID() == potionItemId;
			observed.food = playerbot::PlayerBotInventoryPolicy::isFoodItem(item.getID());
			observed.rope = item.getID() == ropeItemId;
			observed.shovel = item.getID() == 2554;
			const ItemType& type = Item::items[item.getID()];
			const bool unsupportedTwoHandedWeapon = (type.slotPosition & SLOTP_TWO_HAND) != 0 && type.weaponType != WEAPON_NONE;
			observed.sellValue = observed.worth == 0 && !unsupportedTwoHandedWeapon ?
			                     economyCatalog.sellValue(item.getID()) * item.getItemCount() : 0;
			const PlayerBotEquipmentItemSnapshot itemFacts = PlayerBotEquipmentAdapter::item(item);
			observed.equipmentCandidate = equipmentPolicy.isCombatEquipment(itemFacts);
			if (observed.equipmentCandidate) {
				const auto cacheKey = std::make_pair(item.getID(), additionalWeight);
				if (const auto cached = equipmentEvaluations.find(cacheKey); cached != equipmentEvaluations.end()) observed.equipment = cached->second;
				else {
					EquipmentOfferEvaluation evaluation = equipmentPolicy.evaluateCandidate(
						playerFacts, itemFacts, currentLoadout, currentProfile, currentHunts, currentReady,
						equipmentReadinessInput(player), additionalWeight, simulatedItems < maximumEquipmentCandidateSimulations,
						[this, &player](const PlayerBotCombatProfile& profile) { return equipmentHuntSummary(player, profile); });
					if (evaluation.simulated) ++simulatedItems;
					equipmentEvaluations.emplace(cacheKey, evaluation);
					observed.equipment = std::move(evaluation);
				}
				if (observed.equipment->rejection.empty()) {
					const uint16_t currentItemId = currentLoadout.itemIds[observed.equipment->slot];
					const ItemType* currentType = currentItemId == 0 ? nullptr : &Item::items[currentItemId];
					const bool armorSlot = observed.equipment->slot == CONST_SLOT_HEAD || observed.equipment->slot == CONST_SLOT_ARMOR ||
					                       observed.equipment->slot == CONST_SLOT_LEGS || observed.equipment->slot == CONST_SLOT_FEET;
					const bool shield = type.weaponType == WEAPON_SHIELD;
					observed.metric = armorSlot ? "armor" : shield ? "defense" : "attack";
					observed.candidateValue = armorSlot ? type.armor : shield ? type.defense : type.attack;
					observed.currentValue = !currentType ? 0 : armorSlot ? currentType->armor : shield ? currentType->defense : currentType->attack;
				}
			}
			snapshot.items.push_back(std::move(observed));
			if (const Container* container = item.getContainer()) {
				uint16_t childOrdinal = 0;
				for (const Item* child : container->getItemList()) {
					path.push_back(childOrdinal++);
					inspectItem(*child, rootOrdinal, path, rootSignature);
					path.pop_back();
				}
			}
		};
		for (uint16_t rootOrdinal = 0; rootOrdinal < roots.size(); ++rootOrdinal) {
			const Item& root = *roots[rootOrdinal];
			const std::string signature = rewardItemSignature(root);
			snapshot.rootItemIds.push_back(root.getID());
			snapshot.rootSignatures.push_back(signature);
			if (root.isStackable()) snapshot.stackableRootCounts[root.getID()] += root.getItemCount();
			else snapshot.nonStackableRootSignatures.push_back(signature);
			std::vector<uint16_t> path;
			inspectItem(root, rootOrdinal, path, signature);
		}
		const PlayerBotRewardInspectionContext context{currentLoadout,
			inventoryPolicy.inventoryItemCount(player, potionItemId), inventoryPolicy.foodInventory(player).count,
			g_game.findItemOfType(&player, ropeItemId, true) != nullptr, g_game.findItemOfType(&player, 2554, true) != nullptr,
			potionItemId, huntPotionRestockTarget, preferredFoodCount, ropeItemId, 2554,
			missingPotionUtility, foodPreferenceUtility};
		return rewardPlanner.inspect(snapshot, context);
	};
	std::vector<PlayerBotRewardCandidateSnapshot> candidates;
	std::vector<Item*> rewardObjects;
	for (const auto& entry : g_game.getUniqueItems()) {
		Item* rewardObject = entry.second;
		if (!rewardObject) continue;
		const bool containerReward = rewardObject->getActionId() == genericQuestChestActionId;
		const bool doubletReward = rewardObject->getActionId() == nonContainerQuestActionId &&
		                           rewardObject->getUniqueId() == doubletQuestUniqueId;
		if ((!containerReward && !doubletReward) || (!rewardObject->isLoadedFromMap() && !doubletReward)) continue;
		Tile* tile = rewardObject->getTile();
		if (tile && isRewardPosition(player, tile->getPosition())) rewardObjects.push_back(rewardObject);
	}
	std::sort(rewardObjects.begin(), rewardObjects.end(), [&position](const Item* left, const Item* right) {
		const uint32_t leftDistance = playerBotNavigationDistance(position, left->getPosition());
		const uint32_t rightDistance = playerBotNavigationDistance(position, right->getPosition());
		return leftDistance != rightDistance ? leftDistance < rightDistance : left->getUniqueId() < right->getUniqueId();
	});
	for (Item* rewardObject : rewardObjects) {
		const bool containerReward = rewardObject->getActionId() == genericQuestChestActionId;
		const bool doubletReward = rewardObject->getActionId() == nonContainerQuestActionId &&
		                           rewardObject->getUniqueId() == doubletQuestUniqueId;
		Tile* tile = rewardObject->getTile();
		Container* contents = rewardObject->getContainer();
		PlayerBotRewardPlan rejected;
		rejected.uniqueId = rewardObject->getUniqueId();
		rejected.rootItemId = rewardObject->getID();
		rejected.itemPosition = tile->getPosition();
		if (containerReward && !contents) {
			emitRewardCandidate(rejected, position, "rejected", "malformed_reward_container");
			continue;
		}
		if (containerReward && contents->empty()) {
			emitRewardCandidate(rejected, position, "rejected", "empty_reward_bundle");
			continue;
		}

		std::unique_ptr<Item> knownReward;
		if (doubletReward) {
			knownReward.reset(Item::CreateItem(doubletItemId));
			if (!knownReward) {
				continue;
			}
		}
		uint32_t totalWeight = 0;
		if (containerReward) {
			for (Item* reward : contents->getItemList()) {
				totalWeight += reward->getWeight();
			}
		} else {
			totalWeight = knownReward->getWeight();
		}
		const bool claimed = isRewardClaimed(player, rewardObject->getUniqueId());
		const uint32_t acquisitionWeight = claimed ? 0 : totalWeight;
		std::vector<Item*> roots;
		if (containerReward) roots.assign(contents->getItemList().begin(), contents->getItemList().end());
		else roots.push_back(knownReward.get());
		RewardInspection inspection = inspect(roots, acquisitionWeight);
		if (inspection.itemCount != 0) {
			emitRewardInspection(rewardObject->getUniqueId(), tile->getPosition(), inspection, position);
		}
		std::optional<PlayerBotRewardPlan> candidate = rewardPlanner.plan(
			rewardObject->getUniqueId(), tile->getPosition(),
			playerBotNavigationDistance(position, tile->getPosition()), inspection);
		if (!candidate) {
			rejected.itemCount = inspection.itemCount;
			rejected.containerCount = inspection.containerCount;
			rejected.unknownCount = inspection.unknownCount;
			rejected.equipmentUpgradeCount = inspection.equipmentUpgradeCount;
			emitRewardCandidate(rejected, position, "rejected",
			                    inspection.equipmentRejection.empty() ? "unsupported_reward_bundle" :
			                                                            inspection.equipmentRejection.c_str());
			continue;
		}
		const bool ownedUpgrade = claimed && inspection.bestUpgrade &&
		                          (candidate->selectedItemPath.empty() ?
		                               g_game.findItemOfType(&player, candidate->itemId, true) != nullptr :
		                               findMatchingRewardRoot(player, candidate->rootSignature) != nullptr);
		Item* backpackItem = player.getInventoryItem(CONST_SLOT_BACKPACK);
		Container* backpack = backpackItem ? backpackItem->getContainer() : nullptr;
		const uint32_t freeBackpackSlots = backpack ? backpack->capacity() -
		                                  std::min<uint32_t>(backpack->capacity(), backpack->size()) : 0;
		candidates.push_back({std::move(*candidate), claimed, ownedUpgrade, totalWeight, backpack != nullptr,
		                      freeBackpackSlots, {}});
	}

	std::map<uint16_t, std::deque<PlayerBotNavigationStep>> plannedRoutes;
	uint64_t rewardRouteNodes = 0;
	const PlayerBotRewardPlannerSnapshot routeSnapshot{player.getFreeCapacity(), pickupRewardBaseUtility,
	                                                    economicPickupBaseUtility, huntGoalUtility,
	                                                    riskProfile.maximumHealthLossPerSecond,
	                                                    static_cast<uint32_t>(riskProfile.maximumRouteHealthLoss * riskProfile.healthLossCost), candidates};
	const std::vector<size_t> routeCandidates = rewardPlanner.routeCandidates(routeSnapshot);
	auto routeWithinTolerance = [&routeSnapshot](const PlayerBotRouteEstimate& route) {
		return route.maximumDanger <= routeSnapshot.maximumTravelDanger &&
		       route.dangerCost <= routeSnapshot.maximumTravelDangerCost;
	};
	auto routeCandidate = [&](size_t candidateIndex) {
		if (rewardRouteNodes >= maximumRewardRouteNodes) return;
		PlayerBotRewardCandidateSnapshot& candidate = candidates[candidateIndex];
		std::deque<PlayerBotNavigationStep> steps;
		if (!planSimpleRewardApproach(player, candidate.plan.itemPosition, candidate.route.approachPosition, steps,
		                               candidate.route.expandedNodes, maximumRewardRouteNodes - rewardRouteNodes,
		                               candidate.route.steps, candidate.route.dangerCost, candidate.route.maximumDanger)) {
			rewardRouteNodes += candidate.route.expandedNodes;
			return;
		}
		rewardRouteNodes += candidate.route.expandedNodes;
		candidate.route.reachable = true;
		plannedRoutes.emplace(candidate.plan.uniqueId, std::move(steps));
	};

	if (!routeCandidates.empty()) {
		const auto nearestIt = std::min_element(routeCandidates.begin(), routeCandidates.end(), [&](size_t left, size_t right) {
			const PlayerBotRewardPlan& leftPlan = candidates[left].plan;
			const PlayerBotRewardPlan& rightPlan = candidates[right].plan;
			if (leftPlan.estimatedDistance != rightPlan.estimatedDistance) {
				return leftPlan.estimatedDistance < rightPlan.estimatedDistance;
			}
			return leftPlan.uniqueId < rightPlan.uniqueId;
		});
		const size_t nearestIndex = *nearestIt;
		routeCandidate(nearestIndex);
		int32_t incumbentUtility = routeSnapshot.huntUtility;
		if (candidates[nearestIndex].route.reachable && routeWithinTolerance(candidates[nearestIndex].route)) {
			PlayerBotRewardPlan routed = candidates[nearestIndex].plan;
			routed.travelSteps = candidates[nearestIndex].route.steps;
			routed.travelDangerCost = candidates[nearestIndex].route.dangerCost;
			incumbentUtility = std::max(incumbentUtility, rewardPlanner.utility(routed, routeSnapshot));
		}

		for (size_t candidateIndex : routeCandidates) {
			if (candidateIndex == nearestIndex) continue;
			if (rewardPlanner.estimatedUtility(candidates[candidateIndex].plan, routeSnapshot) <= incumbentUtility ||
			    rewardRouteNodes >= maximumRewardRouteNodes) {
				break;
			}
			routeCandidate(candidateIndex);
			if (!candidates[candidateIndex].route.reachable || !routeWithinTolerance(candidates[candidateIndex].route)) continue;
			PlayerBotRewardPlan routed = candidates[candidateIndex].plan;
			routed.travelSteps = candidates[candidateIndex].route.steps;
			routed.travelDangerCost = candidates[candidateIndex].route.dangerCost;
			incumbentUtility = std::max(incumbentUtility, rewardPlanner.utility(routed, routeSnapshot));
		}
	}
	const PlayerBotRewardPlannerSnapshot snapshot{player.getFreeCapacity(), pickupRewardBaseUtility,
	                                              economicPickupBaseUtility, huntGoalUtility,
	                                              riskProfile.maximumHealthLossPerSecond,
	                                              static_cast<uint32_t>(riskProfile.maximumRouteHealthLoss * riskProfile.healthLossCost),
	                                              std::move(candidates)};
	const PlayerBotRewardDecision decision = rewardPlanner.select(snapshot);
	for (const auto& outcome : decision.outcomes) {
		emitRewardCandidate(outcome.plan, position, outcome.result, outcome.reason);
	}
	if (!decision.selected) return false;
	reward = *decision.selected;
	if (!reward.resumeEquipment) rewardSteps = std::move(plannedRoutes[reward.uniqueId]);
	return true;
}

uint32_t PlayerBotController::saleableItemCount(const Player& player) const
{
	uint32_t count = 0;
	for (const auto& [itemId, value] : economyCatalog.sellValues()) {
		if (value != 0) {
			count += getSaleItemCount(player, itemId);
		}
	}
	return count;
}

void PlayerBotController::emitGoalCandidate(const Player& player, const GoalCandidate& candidate, uint64_t decisionId, const Position& position, const char* decisionReason,
	                       const PlayerBotRewardPlan* reward, const PlayerBotOracleDeparturePlan* departure,
	                       const EquipmentOfferEvaluation* equipment) const
{
	std::ostringstream fields;
	const bool evaluated = candidate.reason != "deferred_lower_utility";
	fields << "\"decision_id\":" << decisionId << ",\"decision_reason\":" << jsonString(decisionReason)
	       << ",\"goal\":" << jsonString(PlayerBotGoalArbiter::goalName(candidate.goal))
	       << ",\"evaluated\":" << (evaluated ? "true" : "false")
	       << ",\"feasible\":" << (candidate.feasible ? "true" : "false")
	       << ",\"utility\":" << candidate.utility << ",\"reason\":" << jsonString(candidate.reason);
	if (candidate.goal == TopLevelGoal::Hunt) {
		const auto& readiness = huntSupplyHandoff.readiness();
		fields << ",\"readiness\":" << jsonString(readiness.state == PlayerBotReadiness::Pending ? "pending" :
		    readiness.state == PlayerBotReadiness::Executable ? "executable" : "blocked");
		if (readiness.requirement) {
			fields << ",\"requirement\":" << jsonString(readiness.requirement->kind == PlayerBotRequirementKind::Stock ?
			    "stock" : "health_regeneration") << ",\"required_health\":" << readiness.requirement->health
			    << ",\"observe_regeneration\":" << (readiness.requirement->observeRegeneration ? "true" : "false");
		}
	}
	if (candidate.goal == TopLevelGoal::Service) {
		const PlayerBotFoodInventory food = inventoryPolicy.foodInventory(player);
		const uint16_t potionItemId = recoveryPotionItemId(player.getVocationId());
		const uint32_t foodGap = food.count < preferredFoodCount ? preferredFoodCount - food.count : 0;
		fields << ",\"potion_item_id\":" << potionItemId
		       << ",\"potion_count\":" << inventoryPolicy.inventoryItemCount(player, potionItemId)
		       << ",\"potion_return_threshold\":" << healthPotionReturnThreshold
		       << ",\"potion_restock_target\":" << huntPotionRestockTarget
		       << ",\"food_count\":" << food.count << ",\"food_weight\":" << food.weight
		       << ",\"food_preferred\":" << preferredFoodCount << ",\"food_gap\":" << foodGap
		       << ",\"food_utility\":" << foodGap * foodPreferenceUtility
		       << ",\"sellable_count\":" << saleableItemCount(player);
	}
	if (reward) {
		fields << ",\"candidate_id\":" << reward->uniqueId << ",\"item_id\":" << reward->itemId
		       << ",\"benefit\":" << reward->benefit << ",\"travel_steps\":" << reward->travelSteps
		       << ",\"travel_danger_cost\":" << reward->travelDangerCost
		       << ",\"maximum_travel_danger\":" << reward->maximumTravelDanger;
	}
	if (departure) {
		fields << ",\"npc_id\":" << departure->npcId << ",\"town\":\"thais\",\"town_id\":" << oracleTownId
		       << ",\"vocation\":\"knight\",\"vocation_id\":" << oracleVocationId
		       << ",\"travel_steps\":" << departure->travelSteps;
	}
	if (equipment) {
		fields << ",\"npc_id\":" << equipment->npcId << ",\"item_id\":" << equipment->itemId
		       << ",\"price\":" << equipment->price << ",\"rule\":"
	       << jsonString(PlayerBotEquipmentPolicy::decisionRuleName(equipment->rule))
		       << ",\"travel_steps\":" << equipment->travelSteps;
	}
	if (candidate.goal == TopLevelGoal::MagicTraining) {
		const std::optional<ManaRegenerationForecast> forecast = player.getManaRegenerationForecast();
		fields << ",\"mana\":" << player.getMana() << ",\"mana_max\":" << player.getMaxMana();
		if (forecast) {
			fields << ",\"mana_gain\":" << forecast->gain << ",\"mana_tick_interval\":" << forecast->interval
			       << ",\"mana_tick_remaining\":" << forecast->remaining;
		}
	}
	if (candidate.goal == TopLevelGoal::SellLoot && sellLootPlan) {
		const SellLootPlan& plan = *sellLootPlan;
		fields << ",\"npc_id\":" << plan.providerId << ",\"source_depot_id\":" << plan.sourceDepotId
		       << ",\"manifest_batches\":" << plan.batches.size()
		       << ",\"expected_revenue\":" << plan.expectedRevenue << ",\"liquidity_urgency\":" << plan.liquidityUrgency
		       << ",\"fare\":" << plan.fare << ",\"round_trip_risk\":" << plan.roundTripRisk
		       << ",\"round_trip_time_cost\":" << plan.roundTripTime << ",\"foregone_hunt_profit\":" << plan.foregoneHuntProfit
		       << ",\"route_steps\":" << plan.routeSteps << ",\"route_validations\":" << plan.routeValidations;
	}
	emit("goal_candidate", position, fields.str());
}

void PlayerBotController::beginPickupReward(Player& player, const Position& position, PlayerBotRewardPlan reward,
                       std::deque<PlayerBotNavigationStep> rewardSteps)
{
	std::map<uint16_t, uint32_t> displaced;
	for (uint16_t itemId : {reward.replacedItemId, reward.displacedLeftItemId, reward.displacedRightItemId}) {
		if (itemId != 0) displaced[itemId] = inventoryPolicy.inventoryItemCount(player, itemId);
	}
	progressionRuntime.beginReward(std::move(reward), std::move(displaced));
	const auto& selected = progressionRuntime.reward().plan();
	if (!selected.resumeEquipment) {
		PlayerBotNavigationRoutePlan route;
		route.metrics.result = PlayerBotNavigationResult::Reached;
		route.metrics.steps = selected.travelSteps;
		route.metrics.dangerCost = selected.travelDangerCost;
		route.metrics.maximumHealthLossPerSecond = selected.maximumTravelDanger;
		route.steps = std::move(rewardSteps);
		observeNavigationPlan(player, PlayerBotNavigationGoal::exact(selected.approachPosition), std::move(route));
	}
	std::ostringstream fields;
	fields << "\"goal\":\"pickup_reward\",\"acquisition_source\":\"map_reward\",\"candidate_id\":" << selected.uniqueId
	       << ",\"reason\":" << jsonString(selected.resumeEquipment ? "resume_claimed_upgrade" :
	                                                                    "highest_known_utility_reachable_reward")
	       << ",\"item_id\":" << selected.itemId << ",\"root_item_id\":" << selected.rootItemId
	       << ",\"benefit\":" << selected.benefit << ",\"known_utility\":" << selected.knownUtility
	       << ",\"travel_steps\":" << selected.travelSteps
	       << ",\"travel_danger_cost\":" << selected.travelDangerCost
	       << ",\"maximum_travel_danger\":" << selected.maximumTravelDanger;
	emit("strategy_selection", position, fields.str());
	say(player, selected.resumeEquipment ? "Equipping a previously claimed reward." :
	                                         "Going to claim a useful equipment reward.");
}

bool PlayerBotController::selectTopLevelGoal(Player& player, const Position& position, const char* decisionReason)
{
	trainerGoalSelectionPending = false;
	std::string resumedReason;
	const bool continuation = std::strcmp(decisionReason, "trainer_scan_continuation") == 0 ||
	                          std::strcmp(decisionReason, "preparation_budget_retry") == 0;
	if (continuation && !suspendedDecisionReason.empty()) {
		resumedReason.swap(suspendedDecisionReason);
		decisionReason = resumedReason.c_str();
	}
	suspendedDecisionReason.clear();
	if (recoveryEquipment && (std::strcmp(decisionReason, "service_complete") == 0 ||
	    std::strcmp(decisionReason, "depot_deposit_complete") == 0)) {
		if (restoreRecoveryEquipment(player, position)) return true;
		startHunt(&player, position, "recovery_income_continue");
		return true;
	}
	if (preparationOption != PlayerBotPreparationOption::None ||
	    serviceWorkflow.intent() == PlayerBotServiceIntent::PreparationPurchase)
		retirePreparation(&player, position, "arbitration_reentered");
	std::string completedHuntReason;
	completedHuntReason.swap(pendingHuntCompletionReason);
	// Carry the hunt outcome across depot work, but never relabel an explicit interruption.
	if (!completedHuntReason.empty() && (std::strcmp(decisionReason, "service_complete") == 0 ||
	                                   std::strcmp(decisionReason, "depot_deposit_complete") == 0)) {
		decisionReason = completedHuntReason.c_str();
	}
	const uint16_t potionItemId = recoveryPotionItemId(player.getVocationId());
	const uint32_t potionCount = inventoryPolicy.inventoryItemCount(player, potionItemId);
	updateSupplyRecovery(player, position);
	huntPotionRestockTarget = potionStockTarget(player);
	const PlayerBotSupplyStocks stocks = recoveryEquipment && turnRouter.cyclePhase() == CyclePhase::Hunt ?
	    activeHuntStocks(player) : supplyStocks(player);
	const PlayerBotSupplyDeficit supplyDeficit = playerBotMandatorySupplyDeficit(stocks, supplyRecovery.active());
	const bool criticalHealing = survivalRuntime.needsHealing(survivalSnapshot(player)) &&
	                             potionCount <= huntPotionReturnThreshold;
	const auto requiredGoal = PlayerBotGoalPlanner::requiredGoal(
	    departurePlanner.required(departureSnapshot(player)), criticalHealing);
	if (requiredGoal == TopLevelGoal::Service) {
		beginService(&player, position, "healing_supply_missing");
		return true;
	}
	if (requiredGoal == TopLevelGoal::Departure) {
		clearTrainerWork();
		return forceOracleDeparture(player, position, decisionReason);
	}
	const auto now = GameClock::now();
	PlayerBotSpellTrainingPlan spellTraining;
	const bool spellTrainingCoolingDown = progressionRuntime.isCoolingDown(TopLevelGoal::LearnSpell, now);
	const std::string trainerFacts = trainerDecisionFacts(player, position, spellTrainingCoolingDown);
	bool trainerProofValid = trainerDecisionWatch.valid();
	if (selectedTrainerRoute) {
		trainerProofValid = trainerProofValid && selectedTrainerRoute->evidence &&
		    huntTravelEvidenceValid(player, position, selectedTrainerRoute->destinations.front(), *selectedTrainerRoute->evidence);
	}
	const auto trainerDecision = trainerArbitration.advanceTrainer(trainerFacts, trainerProofValid, [&] {
		if (!trainerDiscovery) {
			selectedTrainerRoute.reset();
			trainerDecisionWatch = {};
		}
		PlayerBotSpellTrainingPlan plan;
		const bool found = !recoveryEquipment && !spellTrainingCoolingDown && findSpellTraining(player, position, plan);
		return PlayerBotTrainerArbitration<PlayerBotSpellTrainingPlan>::Result{
		    trainerDiscovery.has_value(), found ? std::optional<PlayerBotSpellTrainingPlan>(std::move(plan)) : std::nullopt};
	});
	if (trainerDecision.pending) {
		suspendedDecisionReason = decisionReason;
		return true; // Only preparation may request the next admission after completion.
	}
	const bool spellTrainingFound = trainerDecision.selected.has_value();
	if (spellTrainingFound) spellTraining = *trainerDecision.selected;
	refreshItemValues();
	PlayerBotOracleDeparturePlan departure;
	std::deque<PlayerBotNavigationStep> departureRoute;
	const bool departureEligible = player.getLevel() >= oracleMinimumLevel && player.getLevel() <= oracleMaximumLevel &&
	                               player.getVocation()->getId() == 0;
	const bool departureFound = departureEligible && findOracleDeparture(player, position, departure, departureRoute);
	PlayerBotRewardPlan reward;
	std::deque<PlayerBotNavigationStep> rewardSteps;
	const bool pickupCoolingDown = progressionRuntime.isCoolingDown(TopLevelGoal::PickupReward, now);
	const bool pickupFound = !recoveryEquipment && !pickupCoolingDown && findPickupReward(player, position, reward, rewardSteps);
	const PlayerBotRewardPlannerSnapshot rewardSnapshot{
		0, pickupRewardBaseUtility, economicPickupBaseUtility, huntGoalUtility,
		riskProfile.maximumHealthLossPerSecond,
		static_cast<uint32_t>(riskProfile.maximumRouteHealthLoss * riskProfile.healthLossCost), {},
	};
	const int32_t pickupUtility = pickupFound ? rewardPlanner.utility(reward, rewardSnapshot) : 0;
	const bool equipmentPurchaseCoolingDown = progressionRuntime.isCoolingDown(TopLevelGoal::BuyEquipment, now);
	const std::optional<EquipmentOfferEvaluation> equipment = (recoveryEquipment || equipmentPurchaseCoolingDown) ? std::nullopt :
	                                                        evaluateEquipmentOffers(player, position);
	const bool equipmentFound = fixtureDriver.observeEquipmentOffer(equipment.has_value()).available;
	const bool magicTrainingCoolingDown = progressionRuntime.isCoolingDown(TopLevelGoal::MagicTraining, now);
	const char* magicTrainingReason = recoveryEquipment ? "recovery_outing" : magicTrainingCoolingDown ? "cooldown" :
	                                  survivalRuntime.magicTrainingReason(survivalSnapshot(player));
	const bool sellLootCoolingDown = progressionRuntime.isCoolingDown(TopLevelGoal::SellLoot, now);
	const uint32_t sellable = saleableItemCount(player);
	const bool lowCapacity = inventoryPolicy.huntFreeCapacity(player) < returnCapacityThreshold;
	PlayerBotGoalPlannerSnapshot snapshot{
		departurePlanner.required(departureSnapshot(player)), departureEligible, departureFound,
		player.getVocation()->getId() != 0, player.getLevel() < oracleMinimumLevel,
		player.getLevel() > oracleMaximumLevel,
		lowCapacity, criticalHealing, supplyDeficit.missing,
		supplyDeficit.first ? playerBotSupplyReserveReason(supplyDeficit.first->rule.kind) : "healing_reserve", sellable,
		!supplyRecovery.active() && player.getMoney() != inventoryPolicy.desiredCarriedGold(player),
		pickupCoolingDown, pickupFound, pickupUtility,
		spellTrainingCoolingDown, spellTrainingFound,
		equipmentPurchaseCoolingDown, fixtureDriver.observeEquipmentOffer(true).available, equipmentFound,
		equipmentFound && equipment->toolAcquisition,
		equipmentFound ? PlayerBotEquipmentPolicy::decisionRuleName(equipment->rule) : "",
		magicTrainingCoolingDown, magicTrainingReason ? magicTrainingReason : "",
		sellLootCoolingDown, sellLootPlan.has_value(), sellLootPlan ? static_cast<int32_t>(std::clamp<int64_t>(
			sellLootPlan->utility, std::numeric_limits<int32_t>::min(), std::numeric_limits<int32_t>::max())) : 0,
		sellLootPlan ? "profitable_liquidation_trip" : "no_profitable_liquidation_trip",
		spellTrainingFound && playerBotSpellDescriptor(spellTraining.spellName.c_str()) &&
		    playerBotSpellDescriptor(spellTraining.spellName.c_str())->role == PlayerBotSpellRole::Healing,
	};
	if (!recoveryEquipment && !recoveryWeaponPlanning) huntSupplyHandoff.refresh(huntSupplyFacts(player));
	snapshot.huntReadiness = huntSupplyHandoff.readiness();
	snapshot.preparations = evaluatePreparation(player, position);
	if (preparationEvaluationPending) { // Deferred work scheduled its budget retry.
		suspendedDecisionReason = decisionReason;
		return true;
	}
	const PlayerBotGoalArbiter::GoalDecision decision = progressionRuntime.selectGoal(snapshot);
	emitGoalCandidate(player, decision.candidate(TopLevelGoal::Departure), decision.id, position, decisionReason, nullptr,
	                  departureFound ? &departure : nullptr);
	emitGoalCandidate(player, decision.candidate(TopLevelGoal::Service), decision.id, position, decisionReason);
	emitGoalCandidate(player, decision.candidate(TopLevelGoal::PickupReward), decision.id, position, decisionReason, pickupFound ? &reward : nullptr);
	emitGoalCandidate(player, decision.candidate(TopLevelGoal::LearnSpell), decision.id, position, decisionReason);
	emitGoalCandidate(player, decision.candidate(TopLevelGoal::BuyEquipment), decision.id, position, decisionReason, nullptr, nullptr,
	                  equipmentFound ? &*equipment : nullptr);
	emitGoalCandidate(player, decision.candidate(TopLevelGoal::MagicTraining), decision.id, position, decisionReason);
	emitGoalCandidate(player, decision.candidate(TopLevelGoal::SellLoot), decision.id, position, decisionReason);
	emitGoalCandidate(player, decision.candidate(TopLevelGoal::Hunt), decision.id, position, decisionReason);
	for (const auto& candidate : decision.candidates) {
		if (candidate.goal == TopLevelGoal::Prepare) emitGoalCandidate(player, candidate, decision.id, position, decisionReason);
	}
	if (fixtureDriver.equipmentStorageObservation().pause) {
		return false;
	}

	if (!decision.selected) {
		emit("goal_selection", position,
		     "\"decision_id\":" + std::to_string(decision.id) + ",\"decision_reason\":" +
		         jsonString(decisionReason) + ",\"result\":\"failed\",\"reason\":\"no_feasible_goal\"");
		beginAdversityWait(recoveryReason("recovery_no_feasible_goal", "no_feasible_goal"), position);
		return false;
	}
	const GoalCandidate& selected = *decision.selected;
	if (selected.goal != TopLevelGoal::LearnSpell) clearTrainerWork();
	std::ostringstream fields;
	fields << "\"decision_id\":" << decision.id << ",\"decision_reason\":" << jsonString(decisionReason)
	       << ",\"from_goal\":" << jsonString(PlayerBotGoalArbiter::goalName(decision.previousGoal))
	       << ",\"to_goal\":" << jsonString(PlayerBotGoalArbiter::goalName(selected.goal))
	       << ",\"utility\":" << selected.utility << ",\"reason\":" << jsonString(selected.reason);
	if (selected.goal == TopLevelGoal::Departure) {
		fields << ",\"npc_id\":" << departure.npcId << ",\"town_id\":" << oracleTownId
		       << ",\"vocation_id\":" << oracleVocationId;
	} else if (selected.goal == TopLevelGoal::PickupReward) {
		fields << ",\"candidate_id\":" << reward.uniqueId << ",\"item_id\":" << reward.itemId;
	} else if (selected.goal == TopLevelGoal::LearnSpell) {
		fields << ",\"npc_id\":" << spellTraining.npcId << ",\"spell\":" << jsonString(spellTraining.spellName)
		       << ",\"price\":" << spellTraining.price;
	} else if (selected.goal == TopLevelGoal::BuyEquipment) {
		fields << ",\"npc_id\":" << equipment->npcId << ",\"item_id\":" << equipment->itemId
		       << ",\"price\":" << equipment->price << ",\"tool_acquisition\":"
		       << (equipment->toolAcquisition ? "true" : "false") << ",\"rule\":"
		       << jsonString(PlayerBotEquipmentPolicy::decisionRuleName(equipment->rule));
	} else if (selected.goal == TopLevelGoal::SellLoot && sellLootPlan) {
		fields << ",\"npc_id\":" << sellLootPlan->providerId << ",\"source_depot_id\":" << sellLootPlan->sourceDepotId
		       << ",\"manifest_batches\":" << sellLootPlan->batches.size();
	}
	emit("goal_selection", position, fields.str());
	if (selected.goal != TopLevelGoal::Prepare) retirePreparation(&player, position, "goal_changed");
	if (selected.goal == TopLevelGoal::Departure) {
		beginOracleDeparture(player, position, std::move(departure), std::move(departureRoute));
	} else if (selected.goal == TopLevelGoal::PickupReward) {
		beginPickupReward(player, position, std::move(reward), std::move(rewardSteps));
	} else if (selected.goal == TopLevelGoal::LearnSpell) {
		beginSpellTraining(player, position, std::move(spellTraining));
	} else if (selected.goal == TopLevelGoal::BuyEquipment) {
		beginEquipmentPurchase(player, position, *equipment);
	} else if (selected.goal == TopLevelGoal::Prepare) {
		finishHuntRegion(player, position, "preparation_selected");
		preparationOption = selected.preparation;
		preparationRequirement = snapshot.huntReadiness.requirement;
		if (preparationRequirement && !preparationRequirement->observeRegeneration &&
		    player.getHealth() < static_cast<int64_t>(preparationRequirement->health)) {
			emit("action_result", position, "\"action\":\"hunt_departure_health\",\"result\":\"started\",\"health\":" +
			    std::to_string(player.getHealth()) + ",\"required_health\":" + std::to_string(preparationRequirement->health));
		}
		preparationDeadline = GameClock::now() + std::chrono::seconds(60);
		cancelHuntPlanning("preparation_selected", position);
		selectedHuntRoute.reset();
		huntRouteRetention.clear();
		resetNavigation();
		setCyclePhase(CyclePhase::Idle, position, "preparation_selected");
		setStage(ScenarioStage::Traverse, position);
		if (preparationOption == PlayerBotPreparationOption::BuyFood) {
			serviceWorkflow.reset(PlayerBotServiceIntent::PreparationPurchase);
			serviceWorkflow.setSurvivalRestock(true);
		}
		schedule(SCHEDULER_MINTICKS);
	} else if (selected.goal == TopLevelGoal::Service) {
		beginService(&player, position, "goal_selected");
	} else if (selected.goal == TopLevelGoal::MagicTraining) {
		schedule(SCHEDULER_MINTICKS);
	} else if (selected.goal == TopLevelGoal::SellLoot) {
		setCyclePhase(CyclePhase::DepositLoot, position, "sell_loot_selected");
	} else {
		sellLootPlan.reset();
		if (fixtureDriver.huntObservation().selectRegion) {
			const auto restPolicy = playerBotStaminaRestPolicyFromEnv();
			if (playerBotShouldRestForStamina(g_config.getBoolean(ConfigManager::STAMINA_SYSTEM),
			        player.getStaminaMinutes(), restPolicy)) {
				const Tile* tile = player.getTile();
				const bool safeLogout = !player.isPzLocked() && !player.hasCondition(CONDITION_INFIGHT) &&
				    ((tile && tile->hasFlag(TILESTATE_PROTECTIONZONE)) ||
				     std::strcmp(decisionReason, "depot_deposit_complete") == 0 ||
				     std::strcmp(decisionReason, "depot_complete") == 0);
				if (safeLogout) {
					const uint32_t restSeconds = playerBotStaminaRestDurationSeconds(
					    player.getStaminaMinutes(), restPolicy.targetMinutes);
					if (g_playerBots.requestStaminaRest(player, restSeconds, restPolicy.targetMinutes)) {
						return false;
					}
				} else {
					beginReturn(&player, position, "stamina_rest");
					return true;
				}
			}
		}
		if (snapshot.huntReadiness.state == PlayerBotReadiness::Blocked) huntSupplyHandoff.replan();
		startHunt(&player, position, "goal_selected");
	}
	return true;
}

const char* PlayerBotController::objectiveName() const
{
	return progressionRuntime.session().active(PlayerBotProgressionProcedure::OracleDeparture) ? "oracle_departure" :
	       progressionRuntime.session().active(PlayerBotProgressionProcedure::PickupReward) ? "pickup_reward" :
	       progressionRuntime.session().active(PlayerBotProgressionProcedure::LearnSpell) ? "learn_spell" :
	       progressionRuntime.session().active(PlayerBotProgressionProcedure::BuyEquipment) ? "buy_equipment" :
	       progressionRuntime.activeGoal() == TopLevelGoal::MagicTraining ? "magic_training" : cyclePhaseName();
}

void PlayerBotController::finishProgressionObjective(Player* player, const Position& position, const char* result, const char* reason,
                                 bool scheduleNext)
{
	if (progressionRuntime.session().active(PlayerBotProgressionProcedure::LearnSpell)) {
		finishSpellTraining(player, position, result, reason);
		return;
	}
	const auto& reward = progressionRuntime.reward().plan();
	std::ostringstream fields;
	fields << "\"goal\":\"pickup_reward\",\"acquisition_source\":\"map_reward\",\"candidate_id\":" << reward.uniqueId
	       << ",\"item_id\":" << reward.itemId << ",\"result\":" << jsonString(result)
	       << ",\"reason\":" << jsonString(reason);
	emit("strategy_objective_result", position, fields.str());
	emit("goal_result", position,
	     "\"decision_id\":" + std::to_string(progressionRuntime.decisionId()) +
	         ",\"goal\":\"pickup_reward\",\"acquisition_source\":\"map_reward\",\"result\":" +
	         jsonString(result) + ",\"reason\":" + jsonString(reason));
	if (player) {
		say(*player, std::string("Equipment reward objective ") + result + ": " + reason + '.');
	}
	progressionRuntime.finish();
	resetNavigation();
	turnRouter.setCyclePhase(CyclePhase::Service);
	progressionRuntime.completeReward(std::strcmp(result, "success") == 0,
	    std::strcmp(result, "success") == 0 ? pickupRewardSuccessCooldown : pickupRewardFailureCooldown);
	if (player && fixtureDriver.progressionGoalLoop(true).selectGoal) {
		const char* decisionReason = std::strcmp(result, "success") == 0 ? "pickup_complete" :
		                             std::strcmp(result, "interrupted") == 0 ? "pickup_interrupted" : "pickup_failed";
		selectTopLevelGoal(*player, position, decisionReason);
	} else {
		progressionRuntime.enterService();
		emit("objective_transition", position,
		     "\"from\":\"pickup_reward\",\"to\":\"service\",\"reason\":" + jsonString(reason));
	}
	if (scheduleNext) {
		schedule(SCHEDULER_MINTICKS);
	}
}

void PlayerBotController::processPickupReward(Player* player, const Position& currentPosition)
{
	const auto& pickupReward = progressionRuntime.reward().plan();
	PlayerBotRewardObservation observation;
	observation.actionAvailable = player->canDoAction();
	if (progressionRuntime.reward().stage() == PlayerBotRewardStage::Travel) {
		observation.navigationReached = processNavigation(player, currentPosition, pickupReward.approachPosition);
		observation.navigationFailed = navigationRuntime.fixedTargetRouteFailureCount() >= maximumProgressionAttempts;
	} else {
		Item* rewardObject = g_game.getUniqueItem(pickupReward.uniqueId);
		Tile* tile = rewardObject ? rewardObject->getTile() : nullptr;
		observation.rewardObjectAvailable = rewardObject && tile && tile->getPosition() == pickupReward.itemPosition &&
		                                    tile->getThingIndex(rewardObject) >= 0 && tile->getThingIndex(rewardObject) <= UINT8_MAX;
		observation.inRange = Position::areInRange<1, 1, 0>(currentPosition, pickupReward.itemPosition);
		observation.claimed = isRewardClaimed(*player, pickupReward.uniqueId);
		observation.currentClaim.itemCount = inventoryPolicy.inventoryItemCount(*player, pickupReward.itemId);
		observation.currentClaim.rootCount = matchingRewardRootCount(*player, pickupReward.rootSignature);
		for (const std::string& signature : pickupReward.nonStackableRootSignatures) {
			observation.currentClaim.roots.emplace(signature, matchingRewardRootCount(*player, signature));
		}
		for (const auto& [itemId, count] : pickupReward.stackableRootCounts) {
			observation.currentClaim.stackables.emplace(itemId, inventoryPolicy.inventoryItemCount(*player, itemId));
		}
		Item* equipped = player->getInventoryItem(pickupReward.slot);
		observation.equipmentVerified = equipped && equipped->getID() == pickupReward.itemId;
		observation.rootRelocationRequired = equipped && equipped->getID() == pickupReward.rootItemId &&
		                                    !pickupReward.selectedItemPath.empty() &&
		                                    resolveRewardPath(equipped, pickupReward.selectedItemPath, pickupReward.selectedItemPath.size());
		Container* backpack = playerBackpack(*player);
		observation.rootRelocationSpaceAvailable = backpack && backpack->size() < backpack->capacity();
		observation.itemAccess = observeRewardItemAccess(*player, observation.containerDepth);
		Item* reward = observation.itemAccess == PlayerBotRewardObservation::ItemAccess::Ready ? rewardItemForAccess(*player) : nullptr;
		if (reward) {
			for (const auto& [slot, itemId] : {std::pair<slots_t, uint16_t>{pickupReward.slot, pickupReward.replacedItemId},
			                                  {CONST_SLOT_LEFT, pickupReward.displacedLeftItemId},
			                                  {CONST_SLOT_RIGHT, pickupReward.displacedRightItemId}}) {
				Item* item = itemId == 0 ? nullptr : player->getInventoryItem(slot);
				if (item && item->getID() == itemId && item != reward) {
					observation.displacedMoveRequired = true;
					break;
				}
			}
		}
		observation.displacedMoveSpaceAvailable = backpack && backpack->size() < backpack->capacity();
		for (uint16_t itemId : {pickupReward.replacedItemId, pickupReward.displacedLeftItemId, pickupReward.displacedRightItemId}) {
			if (itemId != 0) observation.displacedCounts[itemId] = inventoryPolicy.inventoryItemCount(*player, itemId);
		}
	}
	const PlayerBotProgressionOutcome result = progressionRuntime.advanceReward(observation);
	// Report claims verified by this controller; persisted claims resume without replaying prior telemetry.
	if (result.reason && (std::strcmp(result.reason, "reward_claimed") == 0 ||
	                      std::strcmp(result.reason, "reward_bundle_claimed") == 0)) {
		emit("action_result", currentPosition, "\"action\":\"claim_reward\",\"result\":\"success\",\"candidate_id\":" +
		     std::to_string(pickupReward.uniqueId) + ",\"item_id\":" + std::to_string(pickupReward.itemId) +
		     ",\"root_item_id\":" + std::to_string(pickupReward.rootItemId) + ",\"inventory_before\":" +
		     std::to_string(progressionRuntime.reward().claimSnapshot().itemCount) + ",\"inventory_after\":" +
		     std::to_string(observation.currentClaim.itemCount) + ",\"root_count_before\":" +
		     std::to_string(progressionRuntime.reward().claimSnapshot().rootCount) + ",\"root_count_after\":" +
		     std::to_string(observation.currentClaim.rootCount) + ",\"top_level_root_count\":" +
		     std::to_string(pickupReward.rootSignatures.size()) + ",\"all_roots_verified\":true");
	}
	if (result.type == PlayerBotProgressionOutcomeType::Succeeded || result.type == PlayerBotProgressionOutcomeType::Failed) {
		if (result.type == PlayerBotProgressionOutcomeType::Succeeded && result.reason && std::strcmp(result.reason, "reward_equipped") == 0) {
			std::ostringstream fields;
			fields << "\"action\":\"equip\",\"result\":\"success\",\"item_id\":" << pickupReward.itemId
			       << ",\"slot\":" << static_cast<int32_t>(pickupReward.slot) << ",\"displaced_item_id\":" << pickupReward.replacedItemId
			       << ",\"metric\":" << jsonString(pickupReward.metric) << ",\"value_before\":" << pickupReward.currentValue
			       << ",\"value_after\":" << pickupReward.candidateValue;
			emit("action_result", currentPosition, fields.str());
		}
		finishProgressionObjective(player, currentPosition, result.type == PlayerBotProgressionOutcomeType::Succeeded ? "success" : "failed", result.reason);
		return;
	}
	if (result.command.type == PlayerBotProgressionCommandType::Use) {
		Item* rewardObject = g_game.getUniqueItem(pickupReward.uniqueId);
		Tile* tile = rewardObject ? rewardObject->getTile() : nullptr;
		if (rewardObject && tile) {
			telemetry.recordActionAttempt();
			g_game.playerUseItem(playerId, pickupReward.itemPosition, static_cast<uint8_t>(tile->getThingIndex(rewardObject)), 0, rewardObject->getClientID());
		}
	}
	if (result.command.type == PlayerBotProgressionCommandType::Open) {
		if (std::strcmp(result.command.reason, "open_reward_backpack") == 0) openRewardBackpack(*player);
		else openRewardContainer(*player, currentPosition, observation.containerDepth);
	}
	if (result.command.type == PlayerBotProgressionCommandType::Equip) {
		Item* item = nullptr;
		slots_t slot = CONST_SLOT_WHEREEVER;
		if (std::strcmp(result.command.reason, "relocate_reward_root") == 0) {
			item = player->getInventoryItem(pickupReward.slot);
			slot = pickupReward.slot;
		} else if (std::strcmp(result.command.reason, "preserve_displaced_equipment") == 0) {
			Item* reward = rewardItemForAccess(*player);
			for (const auto& [candidateSlot, itemId] : {std::pair<slots_t, uint16_t>{pickupReward.slot, pickupReward.replacedItemId},
			                                            {CONST_SLOT_LEFT, pickupReward.displacedLeftItemId}, {CONST_SLOT_RIGHT, pickupReward.displacedRightItemId}}) {
				Item* candidate = itemId == 0 ? nullptr : player->getInventoryItem(candidateSlot);
				if (candidate && candidate->getID() == itemId && candidate != reward) { item = candidate; slot = candidateSlot; break; }
			}
		} else item = rewardItemForAccess(*player);
		if (item) {
			Position source;
			uint8_t index = 0;
			g_game.internalGetPosition(item, source, index);
			telemetry.recordActionAttempt();
			if (std::strcmp(result.command.reason, "equip_reward") == 0) {
				emit("action_result", currentPosition, "\"action\":\"equip_reward\",\"result\":\"requested\",\"item_id\":" +
				     std::to_string(item->getID()) + ",\"slot\":" + std::to_string(pickupReward.slot) + ",\"source_y\":" +
				     std::to_string(source.y) + ",\"source_z\":" + std::to_string(source.z) + ",\"source_index\":" + std::to_string(index));
				g_game.playerMoveItem(player, source, item->getClientID(), index, Position(0xFFFF, pickupReward.slot, 0), item->getItemCount(), item, nullptr);
			} else {
				Container* backpack = playerBackpack(*player);
				emit("action_result", currentPosition, "\"action\":" + jsonString(result.command.reason) + ",\"result\":\"requested\",\"item_id\":" +
				     std::to_string(item->getID()) + ",\"slot\":" + std::to_string(slot));
				g_game.playerMoveItem(player, source, item->getClientID(), index,
				                      Position(0xFFFF, 0x40 | backpackContainerId, static_cast<uint8_t>(backpack->size())), item->getItemCount(), item,
				                      std::strcmp(result.command.reason, "relocate_reward_root") == 0 ? backpack : nullptr);
			}
		}
	}
	if (result.command.type == PlayerBotProgressionCommandType::Navigate) return;
	const bool actionIssued = result.command.type == PlayerBotProgressionCommandType::Use ||
	                          result.command.type == PlayerBotProgressionCommandType::Open ||
	                          result.command.type == PlayerBotProgressionCommandType::Equip;
	schedule(actionIssued || (result.command.type == PlayerBotProgressionCommandType::None && result.reason &&
	                          std::strcmp(result.reason, "action_unavailable") == 0) ? navigationDecisionDelay(*player) : SCHEDULER_MINTICKS);
}

void PlayerBotController::processProgression(Player* player, const Position& currentPosition)
{
	if (progressionRuntime.session().active(PlayerBotProgressionProcedure::OracleDeparture)) {
		processOracleDeparture(player, currentPosition);
	} else if (progressionRuntime.session().active(PlayerBotProgressionProcedure::PickupReward)) {
		processPickupReward(player, currentPosition);
	} else if (progressionRuntime.session().active(PlayerBotProgressionProcedure::LearnSpell)) {
		processSpellTraining(player, currentPosition);
	} else if (progressionRuntime.session().active(PlayerBotProgressionProcedure::BuyEquipment)) {
		processEquipmentPurchase(player, currentPosition);
	}
}

} // namespace playerbot
