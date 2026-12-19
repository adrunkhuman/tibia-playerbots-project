#ifndef FS_PLAYERBOTASYNCWALK_H
#define FS_PLAYERBOTASYNCWALK_H

#include "playerbot/hunt/region_adapter.h"
#include "playerbot/hunt/timing.h"
#include "playerbot/nav/navigation.h"
#include "playerbot/nav/navigation_runtime.h"
#include "playerbot/nav/nav_snapshot.h"
#include "playerbot/nav/route_changes.h"
#include "playerbot/nav/topology.h"
#include "playerbot/nav/transport_search.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <set>
#include <vector>

namespace playerbot {

struct PlayerBotAsyncWalkRequest {
	Position source;
	std::vector<Position> goals;
	std::vector<uint64_t> blockedKeys;
	uint64_t allowance = 0;
	uint32_t topologyExposureMs = 16000;
	PlayerBotNavigationRiskProfile risk;
	PlayerBotNavActorSnapshot actor;
	std::shared_ptr<const PlayerBotNavSnapshot> nav;
	std::shared_ptr<const PlayerBotTopologyGraph> graph;
	std::shared_ptr<const PlayerBotTopologyDistances> cachedDistances;
	PlayerBotWorkerDangerSnapshot danger;
	uint64_t riskRevision = 0;
};

struct PlayerBotAsyncWalkResult {
	PlayerBotNavigationResult result = PlayerBotNavigationResult::NodeLimit;
	std::deque<PlayerBotNavigationStep> steps;
	Position current;
	PlayerBotNavigationCostSummary summary;
	double seconds = 0;
	uint64_t expanded = 0;
	uint64_t topologyQueries = 0;
	uint64_t topologyExpandedNodes = 0;
	uint64_t localSearches = 0;
	uint64_t ordinarySearches = 0;
	uint64_t localExpandedNodes = 0;
	uint64_t hierarchyFallbacks = 0;
	uint64_t coarseRejects = 0;
	uint64_t nodeLimits = 0;
	uint32_t alternateItineraries = 0;
	uint32_t corridorSearches = 0;
	uint32_t corridorRadius = 0;
	bool unrestricted = false;
	const char* fallbackReason = "none";
	bool sealedByBlockers = false;
	PlayerBotRouteChanges::TileSet watchedTiles;
	uint64_t snapshotEpoch = 0;
	uint64_t snapshotRevision = 0;
	uint64_t navContentRevision = 0;
};

struct PlayerBotAsyncWalkJob {
	std::atomic<bool> completed{false};
	std::atomic<bool> cancelled{false};
	PlayerBotAsyncWalkResult result;
};

// Pure read-only off-thread walk solver. Safe to run concurrently on any
// PlayerBotPlanningPool worker thread; never accesses live TFS world state.
PlayerBotAsyncWalkResult playerBotRunAsyncWalkSearch(const PlayerBotAsyncWalkRequest& request,
                                                     const std::atomic<bool>* cancelled = nullptr);

// Thread-safe coarse connectivity check. Returns true when every goal is provably disconnected from
// `source` in the static topology graph; populates `outDistances`.
bool playerBotCheckCoarseDisconnected(
    const PlayerBotTopologyGraph& graph,
    const PlayerBotNavSnapshot& nav,
    const Position& source,
    const std::vector<Position>& goals,
    const PlayerBotNavActorSnapshot& actor,
    std::shared_ptr<const PlayerBotTopologyDistances>& outDistances,
    PlayerBotRouteChanges::TileSet* outWatched = nullptr);

struct PlayerBotAsyncTravelOffer {
	uint32_t npcId = 0;
	Position npcPosition;
	Position destination;
	uint64_t fare = 0;
	uint32_t minimumLevel = 0;
	bool premium = false;
	std::vector<std::string> dialogue;
	// Pre-filtered stable adjacent approach tiles around npcPosition.
	std::vector<Position> approachTiles;
};

struct PlayerBotAsyncTravelConnectionLog {
	const char* kind = "walking";
	Position from;
	Position to;
	PlayerBotNavigationResult result = PlayerBotNavigationResult::NodeLimit;
	uint64_t expanded = 0;
	bool unrestricted = false;
	uint32_t alternateItineraries = 0;
	uint32_t corridorSearches = 0;
	uint32_t corridorRadius = 0;
	uint64_t elapsedUs = 0;
	const char* fallbackReason = "none";
	std::vector<Position> requestedTargets;
	bool endpointPeakRejected = false;
	double endpointMinimumPeak = 0.0;
};

struct PlayerBotAsyncTravelRequest {
	Position source;
	Position destination;
	std::vector<Position> destinations;
	std::vector<uint64_t> blockedKeys;
	uint64_t allowance = 0;
	uint64_t maxConnectionNodes = 0;
	uint32_t topologyExposureMs = 16000;
	PlayerBotNavigationRiskProfile risk;
	PlayerBotNavActorSnapshot actor;
	std::shared_ptr<const PlayerBotNavSnapshot> nav;
	std::shared_ptr<const PlayerBotTopologyGraph> graph;
	PlayerBotWorkerDangerSnapshot danger;
	uint64_t riskRevision = 0;
	uint64_t money = 0;
	bool sellEconomy = false;
	bool walkingOnly = false;
	bool preferSafeWalking = false;
	bool collectConnectionLogs = true;
	std::vector<PlayerBotAsyncTravelOffer> offers;
};

struct PlayerBotAsyncTravelResult {
	PlayerBotNavigationRoutePlan walking;
	bool hasPaid = false;
	size_t paidFirstOfferIndex = 0;
	double paidSeconds = 0.0;
	uint32_t paidSteps = 0;
	uint64_t paidFare = 0;
	uint32_t paidDanger = 0;
	double paidPeak = 0.0;
	uint32_t paidFirstLegDanger = 0;
	double paidFirstLegPeak = 0.0;
	std::deque<PlayerBotNavigationStep> paidFirstLegSteps;
	bool transportIncomplete = false;
	uint64_t npcNodes = 0;
	PlayerBotHuntRouteTiming timing;
	PlayerBotRouteChanges::TileSet watched;
	uint64_t snapshotEpoch = 0;
	uint64_t snapshotRevision = 0;
	uint64_t navContentRevision = 0;
	std::vector<PlayerBotAsyncTravelConnectionLog> loggedConnections;
};

struct PlayerBotAsyncTravelJob {
	std::atomic<bool> completed{false};
	std::atomic<bool> cancelled{false};
	PlayerBotAsyncTravelResult result;
};

// Runs the complete walking + NPC transport graph search off-thread in a single
// worker job, eliminating per-connection dispatcher wakeups.
PlayerBotAsyncTravelResult playerBotRunAsyncTravelSearch(const PlayerBotAsyncTravelRequest& request,
                                                         const std::atomic<bool>* cancelled = nullptr);

// Synchronous local A* against an already-synced PlayerBotNavSnapshot (no live
// Map::getTile / Tile::queryAdd overhead). Used by planNavigationRoute when the
// actor has no house access.
PlayerBotNavigationResult playerBotPlanLocalSnapshot(
    const PlayerBotNavSnapshot& nav,
    const PlayerBotNavActorSnapshot& actor,
    const PlayerBotWorkerDangerSnapshot& danger,
    const PlayerBotNavigationRiskProfile& risk,
    const Position& start,
    const PlayerBotNavigationGoal& goal,
    const std::vector<uint64_t>& blockedKeys,
    uint64_t maximumExpandedNodes,
    std::deque<PlayerBotNavigationStep>& steps,
    uint64_t& expandedNodes,
    Position* closestPosition = nullptr,
    PlayerBotNavigationCostSummary* costSummary = nullptr,
    bool sameFloorOnly = false,
    PlayerBotRouteChanges::TileSet* watched = nullptr,
    const PlayerBotTopologyGraph* graph = nullptr);

} // namespace playerbot

#endif
