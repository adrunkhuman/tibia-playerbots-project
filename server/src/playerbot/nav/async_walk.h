#ifndef FS_PLAYERBOTASYNCWALK_H
#define FS_PLAYERBOTASYNCWALK_H

#include "playerbot/hunt/region_adapter.h"
#include "playerbot/nav/navigation.h"
#include "playerbot/nav/nav_snapshot.h"
#include "playerbot/nav/route_changes.h"
#include "playerbot/nav/topology.h"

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
	PlayerBotRouteChanges::TileSet watchedTiles;
	uint64_t snapshotEpoch = 0;
	uint64_t snapshotRevision = 0;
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

} // namespace playerbot

#endif
