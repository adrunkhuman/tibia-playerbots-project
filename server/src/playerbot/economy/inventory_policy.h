/**
 * The Forgotten Server - a free and open-source MMORPG server emulator
 * Copyright (C) 2019 Mark Samman <mark.samman@gmail.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef FS_PLAYERBOTINVENTORYPOLICY_H
#define FS_PLAYERBOTINVENTORYPOLICY_H

#include <cstdint>
#include <functional>
#include <map>

#include "playerbot/economy/supply_stock.h"

class Player;
class Item;
enum slots_t : uint8_t;

namespace playerbot {
	inline constexpr uint16_t smallHealthPotionItemId = 8704;
	inline constexpr uint16_t healthPotionItemId = 7618;
	inline constexpr uint32_t healthPotionReturnThreshold = 1;
	inline constexpr uint32_t healthPotionSafetyTarget = 2;
	inline constexpr uint32_t paladinPreHealPotionTarget = 8;
	inline constexpr uint32_t healthPotionAmmoTarget = 20;
	inline constexpr uint32_t healthPotionRestockTarget = healthPotionAmmoTarget;
	inline constexpr uint32_t preferredFoodCount = 2;
	inline constexpr int32_t maximumFoodSeconds = 1200;
	inline constexpr uint16_t ropeItemId = 2120;
	inline constexpr uint32_t carriedGoldReserve = 100;

	// Matches server/data/actions/scripts/other/food.lua (units * 12 seconds).
	constexpr int32_t foodDurationSeconds(uint16_t itemId)
	{
		switch (itemId) {
			case 2677: case 2679: case 6569: case 8840: case 8841: case 8844:
				return 1 * 12;
			case 2680: case 2687: case 2688: case 7372: case 7373: case 7374:
			case 7375: case 7376: case 7377: case 12639:
				return 2 * 12;
			case 2690: case 2794: case 11370:
				return 3 * 12;
			case 2670: case 2788: case 5097: case 7909: case 7910:
				return 4 * 12;
			case 2362: case 2673: case 2684: case 2796: case 6574: case 8839:
			case 8843: case 8845: case 9114:
				return 5 * 12;
			case 2674: case 2685: case 2695: case 2792: case 6541: case 6542:
			case 6543: case 6544: case 6545:
				return 6 * 12;
			case 8842: case 9005:
				return 7 * 12;
			case 2676: case 2691: case 5678: case 6125: case 12417:
				return 8 * 12;
			case 2681: case 2686: case 2696: case 2787: case 2791: case 8112:
			case 12418:
				return 9 * 12;
			case 2668: case 2689: case 6278: case 8838: case 11429: case 12416:
				return 10 * 12;
			case 8847:
				return 11 * 12;
			case 2667: case 2793: case 6393:
				return 12 * 12;
			case 2675: case 7159:
				return 13 * 12;
			case 2666: case 6279: case 6394: case 7158: case 11246:
				return 15 * 12;
			case 2669: case 2683:
				return 17 * 12;
			case 2678: case 12638:
				return 18 * 12;
			case 2682: case 6501: case 12415:
				return 20 * 12;
			case 2789:
				return 22 * 12;
			case 2671: case 2790:
				return 30 * 12;
			case 2795:
				return 36 * 12;
			case 12637:
				return 55 * 12;
			case 2672: case 7963:
				return 60 * 12;
			default:
				return 0;
		}
	}

	constexpr bool canEatFood(int32_t foodTicks, uint16_t itemId)
	{
		const int32_t duration = foodDurationSeconds(itemId);
		if (duration <= 0) {
			return false;
		}
		const int32_t currentSeconds = foodTicks > 0 ? foodTicks / 1000 : 0;
		return currentSeconds + duration < maximumFoodSeconds;
	}

	constexpr uint16_t recoveryPotionItemId(uint16_t vocationId)
	{
		return vocationId == 0 ? smallHealthPotionItemId : healthPotionItemId;
	}

	constexpr int32_t recoveryPotionMinimumHealing(uint16_t vocationId)
	{
		return vocationId == 0 ? 60 : 125;
	}

	constexpr int32_t recoveryPotionMaximumHealing(uint16_t vocationId)
	{
		return vocationId == 0 ? 90 : 175;
	}

	uint32_t recoveryPotionRouteReserve(uint16_t vocationId, int32_t maximumHealth,
	                                   uint32_t routeDangerCost, uint32_t healthLossCost = 1000);
	constexpr uint32_t recoveryPotionRestockTargetForReserve(uint32_t returnReserve,
	                                                       uint32_t stockTarget = healthPotionAmmoTarget)
	{
		const uint32_t minimumTarget = returnReserve == UINT32_MAX ? returnReserve : returnReserve + 1;
		return minimumTarget > stockTarget ? minimumTarget : stockTarget;
	}

	struct PlayerBotFoodInventory {
		uint32_t count = 0;
		uint32_t weight = 0;
		uint32_t durationSeconds = 0;
	};

	// Item ownership and disposition rules; it has no scheduling or goal state.
	class PlayerBotInventoryPolicy
	{
		public:
			using SellValues = std::map<uint16_t, uint32_t>;
			using EquipmentUpgradePredicate = std::function<bool(const Player&, const Item&)>;

			PlayerBotInventoryPolicy(const SellValues& sellValues, EquipmentUpgradePredicate equipmentUpgrade,
			                         std::function<bool(uint16_t)> heldEquipment = {});

			uint32_t inventoryItemCount(const Player& player, uint16_t itemId) const;
			uint64_t desiredCarriedGold(const Player& player) const;
			static bool isFoodItem(uint16_t itemId);
			static bool isCurrencyItem(uint16_t itemId);
			static PlayerBotFoodInventory foodInventory(const Player& player);
			// Active kinds other than health potions, whose policy lives in the controller.
			static PlayerBotSupplyStocks additionalSupplyStocks(const Player& player);
			uint32_t effectiveFreeCapacity(const Player& player) const;
			uint32_t currencyInventoryWeight(const Player& player) const;
			uint32_t huntFreeCapacity(const Player& player) const;
			uint32_t itemUnitValue(uint16_t itemId) const;
			uint32_t protectedItemReserve(const Player& player, uint16_t itemId) const;
			bool isProtectedInventoryItem(const Item& item) const;
			bool isProtectedDepositItem(const Player& player, const Item& item) const;
			uint32_t backpackSaleItemCount(const Player& player, uint16_t itemId) const;
			static bool isItemValidForSlot(const Item& item, slots_t slot);
			bool isActionableSlottedItem(const Player& player, const Item& item, slots_t slot,
			                             uint16_t itemId = 0) const;

		private:
			const SellValues& sellValues;
			EquipmentUpgradePredicate equipmentUpgrade;
			std::function<bool(uint16_t)> heldEquipment;
	};
}

#endif
