/** Service state machine. The controller supplies value observations and dispatches commands. */
#ifndef FS_PLAYERBOTSERVICEWORKFLOW_H
#define FS_PLAYERBOTSERVICEWORKFLOW_H

#include "gameclock.h"
#include "playerbot/nav/approach.h"
#include "playerbot/economy/economy.h"
#include "playerbot/progression/npc_session.h"
#include "playerbot/economy/service_session.h"
#include "playerbot/economy/supply_stock.h"

#include "player.h"

#include <chrono>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace playerbot {

enum class PlayerBotServiceStage : uint8_t { Discover, SellLoot, BuySupplies, Bank, Complete, Failed };
enum class PlayerBotServiceIntent : uint8_t { Resupply, ResupplyWithLocalSale, PreparationPurchase };
enum class PlayerBotServiceCommandType : uint8_t {
	None, ValidateProviderRoute, NavigateProvider, Speak, Sell, Buy, DepositAll, Withdraw, OpenBackpack, MoveSlottedSale, Complete, Fail, Wait,
};
enum class PlayerBotServiceOutcome : uint8_t { Pending, Success, Partial, Retry, Rejected, Unavailable, InsufficientFunds };
enum class PlayerBotServiceRouteResult : uint8_t { NotObserved, Reached, Unreachable };

struct PlayerBotServiceSlottedItem {
	uint16_t itemId = 0;
	slots_t slot = CONST_SLOT_WHEREEVER;
	uint32_t count = 0;
};

struct PlayerBotServiceProviderObservation {
	bool available = false;
	bool inRange = false;
	bool shopOpen = false;
	bool approachesObserved = false;
	struct Approach {
		Position position;
		uint32_t distance = 0;
		bool occupied = false; // Another creature stands on the tile.
	};
	std::vector<Approach> approaches;
};

struct PlayerBotServiceRouteObservation {
	uint32_t providerId = 0;
	Position destination;
	PlayerBotServiceRouteResult result = PlayerBotServiceRouteResult::NotObserved;
	uint32_t steps = 0;
	uint64_t expandedNodes = 0;
	uint32_t dangerCost = 0;
	uint64_t fare = 0;
	double maximumDanger = 0;
	bool requiresNpcTravel = false;
};

struct PlayerBotServiceDiscovery {
	uint32_t npcId = 0;
	std::string npcName;
	std::string capability;
	uint32_t offers = 0;
};

struct PlayerBotServiceCommand {
	PlayerBotServiceCommandType type = PlayerBotServiceCommandType::None;
	PlayerBotServiceOutcome outcome = PlayerBotServiceOutcome::Pending;
	uint32_t providerId = 0;
	uint16_t itemId = 0;
	uint32_t amount = 0;
	slots_t sourceSlot = CONST_SLOT_WHEREEVER;
	const char* speech = nullptr;
	uint8_t subType = 0;
	uint32_t attempt = 0;
	uint32_t cooldownMs = 0;
	Position destination;
	bool providerAvailable = false;
	std::optional<PlayerBotServiceTransaction> transaction;
	std::optional<PlayerBotServiceVerification> verification;
	std::vector<PlayerBotServiceDiscovery> discoveries;
};

struct PlayerBotServiceSupply {
	// Null for a neutral preparation purchase, not a hunt consumable kind.
	std::optional<PlayerBotSupplyKind> kind = PlayerBotSupplyKind::HealthPotion;
	uint16_t itemId = 0;
	uint32_t weight = 0;
	uint32_t returnThreshold = PlayerBotDispositionPolicy::potionReturnThreshold;
	uint32_t restockTarget = PlayerBotDispositionPolicy::potionRestockTarget;
	uint32_t safetyFloor = 0;
	// Optional stock preference, never a departure or recovery floor.
	uint32_t preferredStock = 0;
	// Stack/slot capacity available in current inventory before freeing coin slots.
	uint32_t availableSlotUnits = UINT32_MAX;
};

// This is deliberately a value snapshot. It contains no Item, Container, Npc,
// or Player pointers, so workflow decisions remain reproducible in fixtures.
struct PlayerBotServiceObservation {
	Position currentPosition;
	std::vector<PlayerBotEconomyProvider> shops;
	std::vector<PlayerBotEconomyProvider> bankers;
	std::map<uint16_t, uint32_t> inventoryCounts;
	std::map<uint16_t, uint32_t> backpackSaleCounts;
	std::vector<PlayerBotServiceSlottedItem> slottedSaleItems;
	bool actionAvailable = false;
	bool backpackAvailable = false;
	bool backpackOpen = false;
	uint32_t freeCapacity = 0;
	uint32_t freeBagSlots = 0;
	uint32_t supplyCapacityReserve = 0;
	uint64_t money = 0;
	uint64_t bankBalance = 0;
	// Optional top-ups preserve this budget; mandatory supply floors retain priority.
	uint64_t optionalPurchaseReserve = 0;
	uint32_t goldCoinWeight = 0;
	// Active supply kinds in purchase priority order.
	std::vector<PlayerBotServiceSupply> supplies;
	std::map<uint32_t, PlayerBotServiceProviderObservation> providers;
	std::vector<PlayerBotServiceDiscovery> discoveries;
	uint32_t maximumAttempts = 0;
	uint32_t slottedSaleCooldownMs = 0;
	GameClock::time_point now;
	PlayerBotServiceRouteObservation approachRoute;
	// Providers whose approach stayed congested by other players. A soft
	// preference: one is still chosen when no other provider qualifies.
	std::set<uint32_t> congestedProviders;
};

struct PlayerBotServiceSnapshot {
	PlayerBotServiceStage stage = PlayerBotServiceStage::Discover;
	uint32_t npcId = 0;
};

struct PlayerBotServiceLiquidationBatch {
	uint16_t itemId = 0;
	uint32_t count = 0;
	uint32_t price = 0;
	uint8_t subType = 0;
};

struct PlayerBotServiceLiquidationPlan {
	uint32_t providerId = 0;
	std::vector<PlayerBotServiceLiquidationBatch> batches;
	size_t nextBatch = 0;
	uint32_t maximumRouteSteps = 0;
	uint64_t maximumFare = 0;
	bool allowNpcTravel = false;
	// Validated approach tile carried from sell_loot planning, tried first if still in range.
	std::optional<Position> preferredApproach;
};

enum class PlayerBotServiceProviderWait : uint8_t { Wait, Released, Rejected };

class PlayerBotServiceWorkflow
{
	public:
		void reset(PlayerBotServiceIntent intent = PlayerBotServiceIntent::Resupply);
		// Resupply resets take the controller's current policy; neutral cleanup stays default-off.
		void reset(PlayerBotServiceIntent intent, bool survival) {
			reset(intent);
			setSurvivalRestock(survival);
		}
		void setLiquidationPlan(PlayerBotServiceLiquidationPlan plan) { liquidationPlan = plan; }
		void setSurvivalRestock(bool survival) { survivalRestock = survival; }
		const std::optional<PlayerBotServiceLiquidationPlan>& liquidation() const { return liquidationPlan; }
		PlayerBotServiceStage stage() const { return serviceStage; }
		PlayerBotServiceIntent intent() const { return serviceIntent; }
		bool buyingPotions() const {
			return serviceStage == PlayerBotServiceStage::BuySupplies &&
			       serviceIntent != PlayerBotServiceIntent::PreparationPurchase;
		}
		uint16_t pendingPurchaseItemId() const {
			if (!buyingPotions()) return 0;
			const auto* tx = serviceSession.shopTransaction();
			return tx ? tx->itemId : 0;
		}
		const PlayerBotServiceTransaction* pendingPreparationPurchase() const {
			return serviceIntent == PlayerBotServiceIntent::PreparationPurchase ? serviceSession.shopTransaction() : nullptr;
		}
		// Normal trade callbacks are synchronous. Observe any receipt once before
		// retirement; do not issue another purchase or retry after interruption.
		PlayerBotServiceCommand retirePreparationPurchase(const PlayerBotServiceObservation& observation);
		PlayerBotServiceSnapshot snapshot() const { return {serviceStage, npcSession.targetId()}; }
		const std::set<uint32_t>& unavailableProviders() const { return unavailableProviderIds; }
		void setProviderUtilityProfile(PlayerBotProviderUtilityProfile profile) { providerUtilityProfile = profile; }
		bool reportNpcReply(uint32_t playerId, uint32_t replyingPlayerId, uint32_t npcId, uint8_t type);
		std::optional<Position> rejectSelectedApproach();
		// Reject an approach tile whose route stayed incomplete only while another
		// offered tile remains, so incomplete evidence never blacklists the provider.
		bool rejectIncompleteApproach(const Position& tile);
		// At the selected tile while the provider has wandered out of range.
		// Release the tile for a live reselection, waiting first when no other
		// reachable tile is in range; reject it only after repeated releases.
		PlayerBotServiceProviderWait awaitProviderAtApproach(bool alternativeInRange);
		// Shared tile choice and retry bounds for the targeted provider.
		PlayerBotApproach& approach() { return providerApproach; }
		const PlayerBotApproach& approach() const { return providerApproach; }
		PlayerBotServiceCommand advance(const PlayerBotServiceObservation& observation,
		                               const PlayerBotEconomyCatalog& catalog,
		                               const PlayerBotDispositionPolicy& disposition);

	private:
		void observeProviders(std::vector<PlayerBotEconomyProvider> shops, std::vector<PlayerBotEconomyProvider> bankers);
		const PlayerBotEconomyProvider* provider(uint32_t id, bool shop) const;
		const PlayerBotEconomyProvider* nearestBanker(const Position& position) const;
		const PlayerBotEconomyProvider* offerProvider(uint16_t itemId, bool purchase, const Position& position,
		                                             const PlayerBotEconomyCatalog& catalog) const;
		void targetProvider(uint32_t id);
		PlayerBotServiceCommand rejectCurrentProvider();
		PlayerBotServiceCommand establishNpc(const PlayerBotServiceObservation& observation, bool shop);
		PlayerBotServiceCommand verifyShop(const PlayerBotServiceObservation& observation, bool purchase);
		PlayerBotServiceCommand advanceImpl(const PlayerBotServiceObservation& observation,
		                                    const PlayerBotEconomyCatalog& catalog,
		                                    const PlayerBotDispositionPolicy& disposition);
		PlayerBotServiceCommand advanceBank(const PlayerBotServiceObservation& observation,
		                                  const PlayerBotDispositionPolicy& disposition);
		PlayerBotServiceCommand advanceSlottedSale(const PlayerBotServiceObservation& observation, uint16_t itemId);
		bool hasSlottedItem(const PlayerBotServiceObservation& observation, uint16_t itemId, slots_t slot) const;
		PlayerBotServiceCommand approachProvider(const PlayerBotServiceObservation& observation,
		                                         const PlayerBotServiceProviderObservation& provider);

		PlayerBotNpcSession npcSession;
		PlayerBotServiceSession serviceSession;
		PlayerBotProviderUtilityPolicy providerUtilityPolicy;
		PlayerBotProviderUtilityProfile providerUtilityProfile;
		PlayerBotServiceStage serviceStage = PlayerBotServiceStage::Discover;
		PlayerBotServiceIntent serviceIntent = PlayerBotServiceIntent::Resupply;
		std::vector<PlayerBotEconomyProvider> shopProviders;
		std::vector<PlayerBotEconomyProvider> bankProviders;
		uint16_t pendingSlottedItem = 0;
		slots_t pendingSlottedSlot = CONST_SLOT_WHEREEVER;
		uint32_t pendingSlottedBackpackItems = 0;
		uint32_t slottedMoveAttempts = 0;
		uint32_t shopOpenAttempts = 0;
		std::map<std::pair<uint16_t, slots_t>, GameClock::time_point> unavailableSlottedSales;
		PlayerBotApproach providerApproach;
		std::optional<Position> pendingApproachRoute;
		std::set<uint32_t> unavailableProviderIds;
		std::set<uint32_t> congestedProviderIds;
		std::map<uint32_t, uint32_t> providerRouteCosts;
		std::set<uint32_t> providersRequiringNpcTravel;
		std::optional<PlayerBotServiceLiquidationPlan> liquidationPlan;
		bool survivalRestock = false;
		bool bankingForSpace = false;
};

} // namespace playerbot

#endif
