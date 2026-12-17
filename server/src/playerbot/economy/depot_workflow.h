/** Depot state machine over a DepotSession. World inspection and dispatch remain external. */
#ifndef FS_PLAYERBOTDEPOTWORKFLOW_H
#define FS_PLAYERBOTDEPOTWORKFLOW_H

#include "gameclock.h"
#include "playerbot/nav/approach.h"
#include "playerbot/economy/depot_session.h"
#include "playerbot/hunt/travel_policy.h"

#include <optional>

namespace playerbot {

enum class PlayerBotDepotCommandType : uint8_t {
	None,
	Scan,
	ValidateRoute,
	Navigate,
	OpenLocker,
	OpenChest,
	SelectDeposit,
	MoveDeposit,
	Depart,
	Fail,
	Wait,
};
enum class PlayerBotDepotOutcome : uint8_t { Pending, Ready, Success, Retry, Moved, Partial, Deferred, Rejected, Unavailable };
enum class PlayerBotDepotRouteResult : uint8_t { NotObserved, Reached, Unsafe, Unreachable, Unknown };
inline bool playerBotDepotRouteSafetyAccepted(bool routeSafe, bool liquidationSource,
                                               PlayerBotRouteIntent intent)
{
	return routeSafe || (intent == PlayerBotRouteIntent::ForcedReturn && !liquidationSource);
}

// On a landmass with a topology-reachable zero-fare depot, a forced return must
// not spend boat fare that strands the bot without return fare or recovery
// reserve. Depot-less islands retain full-funds emergency passage.
inline bool playerBotDepotForcedPaidFallbackAllowed(uint64_t funds, uint64_t fare,
                                                    bool hasLocalDepot, uint64_t recoveryReserve)
{
	if (fare == 0) return true;
	if (!hasLocalDepot) return fare <= funds;
	const uint64_t postFareReserve = std::max<uint64_t>(fare, recoveryReserve);
	return funds >= fare && (funds - fare) >= postFareReserve;
}

enum class PlayerBotDepotCapacityRecoveryTier : uint8_t {
	Unsellable = 0,
	Food = 1,
	BackpackSupply = 2,
	SlottedSupply = 3,
};

struct PlayerBotDepotCapacityRecoveryCandidate {
	PlayerBotDepotCapacityRecoveryTier tier = PlayerBotDepotCapacityRecoveryTier::BackpackSupply;
	uint32_t unitWeight = 0;
	uint32_t stackCount = 0;
	uint32_t carriedCount = 0;
	uint32_t mandatoryFloor = 0;
};

struct PlayerBotDepotCapacityRecoverySelection {
	static constexpr size_t npos = static_cast<size_t>(-1);
	size_t index = npos;
	uint8_t count = 0;
	bool found() const { return index != npos && count != 0; }
};

// When ordinary loot is already deposited and free capacity is still below
// returnCapacityThreshold, shed only enough unsellable cargo, food, or optional
// supply stock above its mandatory floor to recover capacity without breaking readiness.
inline PlayerBotDepotCapacityRecoverySelection playerBotSelectDepotCapacityRecovery(
	uint32_t capacityDeficit, const std::vector<PlayerBotDepotCapacityRecoveryCandidate>& candidates)
{
	PlayerBotDepotCapacityRecoverySelection best;
	if (capacityDeficit == 0) return best;
	uint8_t bestPriority = 255;
	uint32_t bestUnitWeight = 0;
	for (size_t index = 0; index < candidates.size(); ++index) {
		const auto& candidate = candidates[index];
		if (candidate.unitWeight == 0 || candidate.stackCount == 0 || candidate.carriedCount <= candidate.mandatoryFloor) {
			continue;
		}
		const uint32_t surplus = candidate.carriedCount - candidate.mandatoryFloor;
		const uint32_t movable = std::min<uint32_t>(std::min<uint32_t>(candidate.stackCount, surplus), 255u);
		const uint32_t unitsNeeded = (capacityDeficit - 1) / candidate.unitWeight + 1;
		const uint8_t depositCount = static_cast<uint8_t>(std::min<uint32_t>(movable, unitsNeeded));
		if (depositCount == 0) continue;
		const uint8_t priority = static_cast<uint8_t>(candidate.tier);
		if (!best.found() || priority < bestPriority ||
		    (priority == bestPriority && candidate.unitWeight > bestUnitWeight)) {
			best = {index, depositCount};
			bestPriority = priority;
			bestUnitWeight = candidate.unitWeight;
		}
	}
	return best;
}
enum class PlayerBotDepotActionResult : uint8_t {
	None,
	SelectedLockerUnavailable,
	MoveDestinationUnavailable,
	RejectedMoveDiscarded,
};

struct PlayerBotDepotScan {
	bool observed = false;
	// Some candidate is topology-reachable without NPC travel.
	bool hasLocalDepot = false;
	// A bounded static flood exhausted the origin's component; candidates were
	// limited to lockers and travel anchors inside it.
	bool originIsolated = false;
	uint32_t indexedCandidates = 0;
	uint32_t inScopeCandidates = 0;
	uint32_t standableCandidates = 0;
	std::vector<PlayerBotDepotCandidate> candidates;
};

struct PlayerBotDepotDepositSnapshot {
	bool observed = false;
	bool hasDepositableItem = false;
	PlayerBotDepotMove move;
};

struct PlayerBotDepotMoveObservation {
	bool observed = false;
	uint32_t inventoryCount = 0;
	uint32_t destinationCount = 0;
};

struct PlayerBotDepotObservation {
	Position currentPosition;
	GameClock::time_point now;
	PlayerBotDepotScan scan;
	PlayerBotDepotRouteResult routeResult = PlayerBotDepotRouteResult::NotObserved;
	uint32_t routeSteps = 0;
	uint64_t expandedNodes = 0;
	uint32_t dangerCost = 0;
	uint64_t fare = 0;
	double maximumHealthLossPerSecond = 0;
	bool atApproach = false;
	bool lockerOpen = false;
	bool chestOpen = false;
	bool canDoAction = false;
	bool fixtureSynthetic = false;
	bool emergencyReturn = false;
	bool allowUnknownFallback = false;
	PlayerBotDepotActionResult actionResult = PlayerBotDepotActionResult::None;
	PlayerBotDepotDepositSnapshot deposit;
	PlayerBotDepotMoveObservation move;
};

struct PlayerBotDepotSnapshot {
	PlayerBotDepotStage stage = PlayerBotDepotStage::Discover;
	bool hasSelectedDepot = false;
	PlayerBotDepotCandidate selected;
	bool hasRouteCandidate = false;
	PlayerBotDepotCandidate routeCandidate;
	bool validatingRiskFallback = false;
	bool hasRiskFallback = false;
	bool hasLocalDepot = false;
	bool originIsolated = false;
	size_t candidateCount = 0, candidateOffset = 0;
	bool hasPendingMove = false;
	PlayerBotDepotMove pendingMove{};
	uint32_t attempts = 0;
	uint32_t indexedCandidates = 0;
	uint32_t inScopeCandidates = 0;
	uint32_t standableCandidates = 0;
	uint32_t suppressedApproaches = 0;
	uint32_t unsafeRouteCandidates = 0;
	std::optional<GameClock::time_point> retryAt;
};

struct PlayerBotDepotTelemetry {
	uint32_t routeSteps = 0;
	uint64_t expandedNodes = 0;
	uint32_t dangerCost = 0;
	double maximumHealthLossPerSecond = 0;
	bool riskFallback = false;
	std::optional<PlayerBotDepotMoveVerification> moveVerification;
};

struct PlayerBotDepotCommand {
	PlayerBotDepotCommandType type = PlayerBotDepotCommandType::None;
	PlayerBotDepotOutcome outcome = PlayerBotDepotOutcome::Pending;
	PlayerBotDepotSnapshot snapshot;
	PlayerBotDepotTelemetry telemetry;
};

class PlayerBotDepotWorkflow
{
	public:
		void reset();
		PlayerBotDepotSnapshot snapshot() const;
		PlayerBotDepotCommand advance(const PlayerBotDepotObservation& observation, uint32_t routeBudget,
		                              uint32_t maximumDiscoveryAttempts, GameClock::duration suppression);
		// A failure seen while creatures blocked the way proves nothing about the
		// depots. Keeps retrying while they do, then grants one clean discovery
		// before the caller may treat the failure as final.
		bool retryBlockedFailure(bool blockersActive);
		// Shared blocker waits and rejection bound for the selected approach.
		PlayerBotApproach& approach() { return selectedApproach; }

	private:
		void clearDiscovery();
		void recordCandidate(PlayerBotDepotCandidate candidate);
		void recordFallbackCandidate(const PlayerBotDepotObservation& observation);
		void sortCandidates(const Position& origin);
		bool hasCandidates() const { return !discoveryCandidates.empty(); }
		bool hasNextCandidate() const;
		std::optional<PlayerBotDepotCandidate> takeNextCandidate();
		std::optional<GameClock::time_point> earliestRejectedApproachExpiry() const;
		PlayerBotDepotCommand command(PlayerBotDepotCommandType type, PlayerBotDepotOutcome outcome,
		                              PlayerBotDepotTelemetry telemetry = {}) const;

		PlayerBotDepotSession session;
		PlayerBotApproach selectedApproach;
		std::vector<PlayerBotDepotCandidate> discoveryCandidates;
		std::optional<PlayerBotDepotCandidate> routeCandidate;
		struct UnsafeCandidate {
			PlayerBotDepotCandidate candidate;
			bool riskUnknown = false;
			uint64_t fare = 0;
			uint32_t dangerCost = 0;
			double maximumHealthLossPerSecond = 0;
			uint32_t routeSteps = 0;
		};
		std::optional<UnsafeCandidate> riskFallback;
		bool validatingRiskFallback = false;
		bool failedWhileBlocked = false;
		bool scanHasLocalDepot = false;
		bool scanOriginIsolated = false;
		size_t nextCandidateOffset = 0;
		uint32_t indexedCandidates = 0;
		uint32_t inScopeCandidates = 0;
		uint32_t standableCandidates = 0;
		uint32_t suppressedApproaches = 0;
		uint32_t unsafeRouteCandidates = 0;
};

} // namespace playerbot

#endif
