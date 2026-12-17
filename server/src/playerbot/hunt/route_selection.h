#ifndef FS_PLAYERBOTHUNTROUTESELECTION_H
#define FS_PLAYERBOTHUNTROUTESELECTION_H

#include "playerbot/hunt/regions.h"
#include "playerbot/nav/navigation.h"
#include "playerbot/economy/preparation.h"

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace playerbot {

// Pure post-scoring policy. Runtime owns one selector per scored planning pass;
// the controller answers requests with route/discovery results and live economics.
// routeValidated on a candidate means a safe depot exit, not final admissibility.
enum class PlayerBotHuntRouteStage { Outbound, Depot, DiscoverSupply, Supplier, RejectSupply, Final, Done };

struct PlayerBotHuntRouteRequest {
	PlayerBotHuntRouteStage stage = PlayerBotHuntRouteStage::Done;
	uint64_t planningPass = 0;
	uint64_t scoringRevision = 0;
	uint64_t sequence = 0;
	bool walkingOnly = false;
	bool preferSafeWalking = false;
	bool routeAvailable = true;
	Position from;
	Position to;
	uint32_t outboundDangerCost = 0;
	uint32_t returnDangerCost = 0;
	std::vector<uint16_t> requiredSupplyItems;
	uint16_t supplyItemId = 0;
	// Optional destination alternatives, never ordered checkpoints.
	std::vector<Position> destinations;
	std::set<Position> blockedPositions;
	uint32_t recoveryLoadoutId = 0;
	std::optional<PlayerBotCombatProfile> combat;
	uint32_t searchBudgetScale = 1; // Multiplies the total node budget, not the per-connection one.
};

struct PlayerBotHuntSupplyApproaches {
	uint16_t itemId = 0;
	std::vector<Position> approaches;
};

// Immutable facts for exactly one pending request; no world queries in the selector.
struct PlayerBotHuntRouteObservation {
	bool reached = false;
	PlayerBotNavigationRiskProfile riskProfile;
	uint32_t steps = 0;
	uint64_t fare = 0;
	uint32_t dangerCost = 0;
	double peakDanger = 0;
	double travelSeconds = 0;
	uint32_t huntDurationSeconds = 0; // Current outbound turn, not the scored snapshot.
	double staminaMultiplier = 1;
	bool npcTravel = false;
	std::vector<Position> approaches;
	// One provider set per required item; different kinds may use different shops.
	std::vector<PlayerBotHuntSupplyApproaches> supplyApproachGroups;
	uint32_t potionReserve = 0;
	PlayerBotSupplyProfile supplyProfile;
	uint64_t funds = 0;
	uint64_t recoverySpendingReserve = 0;
	double recoveryRouteHealthLoss = 0;
	uint32_t healthPotionUnitPrice = 0;
	bool searchIncomplete = false; // Total allowance exhausted, not proven unreachable.
	bool endpointRiskRejected = false; // Necessary peak-risk proof, not physical disconnection.
};

// Pending is in-flight work. Incomplete is a completed scan with only unknown routes.
enum class PlayerBotHuntRouteOutcome { Pending, Selected, NeedsSupplies, Unavailable, NeedsPreparation, Incomplete };

struct PlayerBotHuntSupplyShortage {
	uint64_t atlasVariantId = 0;
	PlayerBotSupplyRequirements requirements;
};

struct PlayerBotHuntRouteResult {
	PlayerBotHuntRouteOutcome outcome = PlayerBotHuntRouteOutcome::Pending;
	std::optional<PlayerBotHuntSupplyShortage> supplyShortage;
	PlayerBotGoalReadiness readiness;
	uint64_t planningPass = 0;
	uint64_t scoringRevision = 0;
	std::optional<PlayerBotHuntRegion> completedCandidate;
	std::optional<PlayerBotHuntRegion> selectedRouteRegion;
	std::map<std::string, uint32_t> failureCounts;
	// Commit these cooldowns only at the terminal selection result, never on cancellation.
	std::vector<uint64_t> rejectedVariants;
	bool accepted = false; // False for stale/replayed observations.
	bool yield = false; // Defer the next request to the next scheduler turn.
	bool terminal = false;
};

class PlayerBotHuntRouteSelection
{
	public:
		explicit PlayerBotHuntRouteSelection(std::vector<PlayerBotHuntRegion> candidates);
		bool done() const { return finished; }
		PlayerBotHuntRouteRequest next();
		PlayerBotHuntRouteResult observe(const PlayerBotHuntRouteRequest& request,
		                                 const PlayerBotHuntRouteObservation& observation);

	private:
		PlayerBotHuntRouteResult reject(PlayerBotHuntRegion candidate);
		PlayerBotHuntRouteResult finish(PlayerBotHuntRegion candidate);
		void advanceCandidate();
		std::vector<PlayerBotHuntRegion> candidates;
		size_t index = 0;
		std::optional<PlayerBotHuntRegion> current;
		std::vector<Position> depots;
		size_t depotIndex = 0;
		std::vector<Position> suppliers;
		size_t supplierIndex = 0;
		std::vector<PlayerBotHuntSupplyApproaches> supplyApproachGroups;
		size_t supplyGroupIndex = 0;
		Position supplySource;
		std::optional<PlayerBotHuntRegion> best;
		std::optional<PlayerBotHuntSupplyShortage> supplyShortage;
		std::optional<PlayerBotPreparationRequirement> preparationRequirement;
		std::map<std::string, uint32_t> failureCounts;
		std::vector<uint64_t> rejectedVariants;
		PlayerBotHuntRouteStage stage = PlayerBotHuntRouteStage::Outbound;
		bool finished = false;
		bool searchIncomplete = false;
		bool incompletePass = false;
		uint64_t sequence = 0;
		std::optional<PlayerBotHuntRouteRequest> pending;
};

} // namespace playerbot

#endif
