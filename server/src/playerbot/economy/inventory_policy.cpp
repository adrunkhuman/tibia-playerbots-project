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

#include "player.h"
#include "playerbot/progression/equipment_adapter.h"
#include "playerbot/economy/inventory_policy.h"
#include "playerbot/combat/spell_calibration.h"

#include "container.h"
#include "spells.h"


extern Spells* g_spells;

namespace playerbot {

uint32_t recoveryPotionRouteReserve(uint16_t vocationId, int32_t maximumHealth,
	                                            uint32_t routeDangerCost, uint32_t healthLossCost)
{
	if (maximumHealth <= 0 || routeDangerCost == 0 || healthLossCost == 0) return healthPotionReturnThreshold;
	const uint64_t expectedHealthLoss =
		(static_cast<uint64_t>(maximumHealth) * routeDangerCost + healthLossCost - 1) / healthLossCost;
	const uint32_t minimumHealing = static_cast<uint32_t>(std::max(1, recoveryPotionMinimumHealing(vocationId)));
	const uint64_t routePotions = (expectedHealthLoss + minimumHealing - 1) / minimumHealing;
	return static_cast<uint32_t>(std::min<uint64_t>(
		std::numeric_limits<uint32_t>::max(), std::max<uint64_t>(healthPotionReturnThreshold, routePotions)));
}

PlayerBotInventoryPolicy::PlayerBotInventoryPolicy(const PlayerBotInventoryPolicy::SellValues& sellValues,
                                                    EquipmentUpgradePredicate equipmentUpgrade, std::function<bool(uint16_t)> heldEquipment) :
	sellValues(sellValues), equipmentUpgrade(std::move(equipmentUpgrade)), heldEquipment(std::move(heldEquipment))
{
}

uint32_t PlayerBotInventoryPolicy::inventoryItemCount(const Player& player, uint16_t itemId) const
{
	return static_cast<const Cylinder&>(player).getItemTypeCount(itemId);
}

uint64_t PlayerBotInventoryPolicy::desiredCarriedGold(const Player& player) const
{
	return std::min<uint64_t>(carriedGoldReserve, player.getMoney() + player.getBankBalance());
}

bool PlayerBotInventoryPolicy::isFoodItem(uint16_t itemId)
{
	return playerbot::foodDurationSeconds(itemId) > 0;
}

bool PlayerBotInventoryPolicy::isCurrencyItem(uint16_t itemId)
{
	return Item::items[itemId].worth != 0;
}

PlayerBotFoodInventory PlayerBotInventoryPolicy::foodInventory(const Player& player)
{
	uint64_t count = 0;
	uint64_t weight = 0;
	uint64_t durationSeconds = 0;
	std::function<void(const Item&)> inspect = [&](const Item& item) {
		if (isFoodItem(item.getID())) {
			count += item.getItemCount();
			weight += static_cast<uint64_t>(item.getItemCount()) * item.getBaseWeight();
			durationSeconds += static_cast<uint64_t>(item.getItemCount()) * playerbot::foodDurationSeconds(item.getID());
		}
		if (const Container* container = item.getContainer()) {
			for (const Item* child : container->getItemList()) {
				inspect(*child);
			}
		}
	};
	for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
		if (const Item* item = player.getInventoryItem(static_cast<slots_t>(slot))) {
			inspect(*item);
		}
	}
	return {static_cast<uint32_t>(std::min<uint64_t>(count, std::numeric_limits<uint32_t>::max())),
	        static_cast<uint32_t>(std::min<uint64_t>(weight, std::numeric_limits<uint32_t>::max())),
	        static_cast<uint32_t>(std::min<uint64_t>(durationSeconds, std::numeric_limits<uint32_t>::max()))};
}

uint32_t PlayerBotInventoryPolicy::effectiveFreeCapacity(const Player& player) const
{
	return static_cast<uint32_t>(std::min<uint64_t>(
	    static_cast<uint64_t>(player.getFreeCapacity()) + foodInventory(player).weight,
	    std::numeric_limits<uint32_t>::max()));
}

uint32_t PlayerBotInventoryPolicy::currencyInventoryWeight(const Player& player) const
{
	uint64_t weight = 0;
	std::function<void(const Item&)> inspect = [&](const Item& item) {
		if (isCurrencyItem(item.getID())) {
			weight += static_cast<uint64_t>(item.getItemCount()) * item.getBaseWeight();
		}
		if (const Container* container = item.getContainer()) {
			for (const Item* child : container->getItemList()) inspect(*child);
		}
	};
	for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
		if (const Item* item = player.getInventoryItem(static_cast<slots_t>(slot))) inspect(*item);
	}
	return static_cast<uint32_t>(std::min<uint64_t>(weight, std::numeric_limits<uint32_t>::max()));
}

uint32_t PlayerBotInventoryPolicy::huntFreeCapacity(const Player& player) const
{
	return static_cast<uint32_t>(std::min<uint64_t>(
	    static_cast<uint64_t>(effectiveFreeCapacity(player)) + currencyInventoryWeight(player),
	    std::numeric_limits<uint32_t>::max()));
}

uint32_t PlayerBotInventoryPolicy::itemUnitValue(uint16_t itemId) const
{
	const ItemType& type = Item::items[itemId];
	if (type.worth != 0) {
		return type.worth;
	}
	auto it = sellValues.find(itemId);
	return it == sellValues.end() ? 0 : it->second;
}

uint32_t PlayerBotInventoryPolicy::protectedItemReserve(const Player& player, uint16_t itemId) const
{
	if (heldEquipment && heldEquipment(itemId)) return UINT32_MAX;
	if (itemId == ropeItemId || itemId == 2554) {
		return 1;
	}
	if (isFoodItem(itemId)) {
		return preferredFoodCount;
	}
	if (itemId == recoveryPotionItemId(player.getVocationId())) {
		return healthPotionAmmoTarget;
	}
	for (const PlayerBotSupplyStock& stock : additionalSupplyStocks(player)) {
		if (stock.rule.itemId == itemId) return stock.rule.target;
	}
	return 0;
}

namespace {
	bool hasUsableManaConsumer(const Player& player)
	{
		const uint16_t vocationId = player.getVocationId();
		if (vocationId == 1 || vocationId == 2 || vocationId == 5 || vocationId == 6) return true;
		if (vocationId != 3 && vocationId != 7) return false;
		for (const PlayerBotSpellDescriptor& descriptor : playerBotSpellDescriptors()) {
			if (!player.hasLearnedInstantSpell(descriptor.name)) continue;
			const InstantSpell* spell = g_spells ? g_spells->getInstantSpellByName(descriptor.name) : nullptr;
			if (!spell || spell->getWords() != descriptor.words || !spell->isLearnable() ||
			    !spell->isEnabled() ||
			    player.getLevel() < spell->getLevel() || player.getMagicLevel() < spell->getMagicLevel() ||
			    player.getSoul() < spell->getSoulCost() || (spell->isPremium() && !player.isPremium()) ||
			    (spell->getNeedWeapon() && !player.getWeapon(true))) continue;
			const VocSpellMap& vocations = spell->getVocMap();
			if ((vocations.empty() || vocations.count(player.getVocationId()) != 0) && spell->getManaCost(&player) != 0) {
				return true;
			}
		}
		return false;
	}

	uint16_t throwingWeaponSupplyItem(const Player& player)
	{
		const PlayerBotEquipmentPolicy policy;
		const PlayerBotEquipmentPlayerSnapshot facts = PlayerBotEquipmentAdapter::player(player);
		if (!policy.managesEquipment(facts)) return 0;
		const PlayerBotEquipmentLoadout loadout = PlayerBotEquipmentAdapter::loadout(player);
		// This runs every hunt turn; scan containers only while unarmed.
		const uint16_t wielded = policy.throwingWeaponSupplyItem(facts, loadout, {});
		if (wielded != 0 || policy.weaponReady(facts, loadout)) return wielded;
		std::vector<PlayerBotEquipmentItemSnapshot> carried;
		for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
			const Item* root = player.getInventoryItem(static_cast<slots_t>(slot));
			const Container* container = root ? root->getContainer() : nullptr;
			if (!container) continue;
			for (ContainerIterator it = container->iterator(); it.hasNext(); it.advance()) {
				carried.push_back(PlayerBotEquipmentAdapter::item(**it));
			}
		}
		// With no usable weapon left, recover the basic spear loadout through
		// supply service. This must also work after restarting with zero stock.
		return policy.throwingWeaponSupplyItem(facts, loadout, carried, PlayerBotEquipmentAdapter::item(2389));
	}
}

PlayerBotSupplyStocks PlayerBotInventoryPolicy::additionalSupplyStocks(const Player& player)
{
	PlayerBotSupplyStocks stocks;
	for (const PlayerBotSupplyKind kind : playerBotSupplyKinds) {
		if (kind == PlayerBotSupplyKind::HealthPotion) continue;
		const PlayerBotSupplyRule rule = kind == PlayerBotSupplyKind::ThrowingWeapon ?
		    playerBotThrowingWeaponRule(throwingWeaponSupplyItem(player), player.getLevel()) :
		    playerBotSupplyRule(kind, player.getVocationId(), hasUsableManaConsumer(player));
		if (rule.active()) stocks.push_back({rule, static_cast<const Cylinder&>(player).getItemTypeCount(rule.itemId)});
	}
	return stocks;
}

bool PlayerBotInventoryPolicy::isProtectedInventoryItem(const Item& item) const
{
	const ItemType& type = Item::items[item.getID()];
	return (heldEquipment && heldEquipment(item.getID())) || type.isContainer() || item.getID() == ropeItemId || item.getID() == 2554 ||
	       ((type.slotPosition & SLOTP_TWO_HAND) != 0 && type.weaponType != WEAPON_NONE) ||
	       isFoodItem(item.getID()) || item.getID() == smallHealthPotionItemId || item.getID() == healthPotionItemId ||
	       item.getID() == playerBotManaPotionItemId || item.getWorth() != 0 ||
	       sellValues.find(item.getID()) == sellValues.end();
}

bool PlayerBotInventoryPolicy::isProtectedDepositItem(const Player& player, const Item& item) const
{
	if (item.getID() == smallHealthPotionItemId || item.getID() == healthPotionItemId) {
		return false;
	}
	const ItemType& type = Item::items[item.getID()];
	return (type.isContainer() && type.corpseType == RACE_NONE) ||
	       ((type.slotPosition & SLOTP_TWO_HAND) != 0 && type.weaponType != WEAPON_NONE) ||
	       equipmentUpgrade(player, item) || item.getWorth() != 0 || sellValues.find(item.getID()) == sellValues.end();
}

uint32_t PlayerBotInventoryPolicy::backpackSaleItemCount(const Player& player, uint16_t itemId) const
{
	if (isFoodItem(itemId)) {
		return 0;
	}
	const ItemType& type = Item::items[itemId];
	if ((type.isContainer() && type.corpseType == RACE_NONE) || type.isFluidContainer() || type.isSplash()) {
		return 0;
	}
	if ((type.slotPosition & SLOTP_TWO_HAND) != 0 && type.weaponType != WEAPON_NONE) {
		return 0;
	}
	Item* backpackItem = player.getInventoryItem(CONST_SLOT_BACKPACK);
	Container* backpack = backpackItem ? backpackItem->getContainer() : nullptr;
	if (!backpack) {
		return 0;
	}
	uint32_t count = 0;
	for (Item* item : backpack->getItemList()) {
		if (item->getID() == itemId) {
			if (equipmentUpgrade(player, *item)) {
				return 0;
			}
			const Container* container = item->getContainer();
			if (container && !container->empty()) {
				return 0;
			}
			count += item->getItemCount();
		}
	}
	uint32_t removableCount = 0;
	for (int32_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
		Item* inventoryItem = player.getInventoryItem(static_cast<slots_t>(slot));
		Container* container = inventoryItem ? inventoryItem->getContainer() : nullptr;
		if (!container) {
			continue;
		}
		for (ContainerIterator it = container->iterator(); it.hasNext(); it.advance()) {
			Item* nestedItem = *it;
			if (nestedItem->getID() == itemId) {
				if (equipmentUpgrade(player, *nestedItem)) {
					return 0;
				}
				removableCount += nestedItem->getItemCount();
			}
		}
	}
	if (removableCount != count) {
		return 0;
	}
	const uint32_t reserve = protectedItemReserve(player, itemId);
	return count > reserve ? count - reserve : 0;
}

bool PlayerBotInventoryPolicy::isItemValidForSlot(const Item& item, slots_t slot)
{
	uint32_t slotPosition = 0;
	switch (slot) {
		case CONST_SLOT_HEAD: slotPosition = SLOTP_HEAD; break;
		case CONST_SLOT_NECKLACE: slotPosition = SLOTP_NECKLACE; break;
		case CONST_SLOT_BACKPACK: slotPosition = SLOTP_BACKPACK; break;
		case CONST_SLOT_ARMOR: slotPosition = SLOTP_ARMOR; break;
		case CONST_SLOT_RIGHT:
		case CONST_SLOT_LEFT: {
			// TFS defaults every ItemType::slotPosition to SLOTP_HAND, so non-weapon
			// items (such as empty potion flasks) in a hand slot must be actionable.
			const WeaponType_t weaponType = item.getWeaponType();
			if (weaponType == WEAPON_NONE || weaponType == WEAPON_AMMO) {
				return false;
			}
			slotPosition = slot == CONST_SLOT_RIGHT ? SLOTP_RIGHT : SLOTP_LEFT;
			break;
		}
		case CONST_SLOT_LEGS: slotPosition = SLOTP_LEGS; break;
		case CONST_SLOT_FEET: slotPosition = SLOTP_FEET; break;
		case CONST_SLOT_RING: slotPosition = SLOTP_RING; break;
		case CONST_SLOT_AMMO: slotPosition = SLOTP_AMMO; break;
		default: return false;
	}
	return (item.getSlotPosition() & slotPosition) != 0;
}

bool PlayerBotInventoryPolicy::isActionableSlottedItem(const Player& player, const Item& item, slots_t slot,
	                                                     uint16_t itemId) const
{
	return slot != CONST_SLOT_BACKPACK && (itemId == 0 || item.getID() == itemId) &&
	       !isItemValidForSlot(item, slot) && !isProtectedInventoryItem(item) &&
	       !isProtectedDepositItem(player, item);
}

} // namespace playerbot
