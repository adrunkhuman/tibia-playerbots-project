/** Engine adapter for hunt-region observations and cache access. */
#ifndef FS_PLAYERBOTHUNTREGIONADAPTER_H
#define FS_PLAYERBOTHUNTREGIONADAPTER_H

#include "playerbot/hunt/regions.h"
#include "playerbot/nav/navigation.h"
#include "playerbot/combat/damage_model.h"
#include "playerbot/nav/route_changes.h"

#include <memory>
#include <unordered_map>
#include <vector>

namespace playerbot {

class PlayerBotNavSnapshot;
class PlayerBotTravelDangerField;

struct PlayerBotWorkerAtlasSnapshot {
	struct CellEntry {
		uint64_t key = std::numeric_limits<uint64_t>::max();
		uint32_t offset = 0;
		uint32_t count = 0;
	};

	uint64_t revision = 0;
	uint64_t spawnGeneration = 0;
	uint64_t topologyGeneration = 0;
	std::vector<Position> spawnPositions;
	// Open-addressed 8x8 cell table mapping (x>>3, y>>3, z) -> slice in neighborhoodSpawns.
	std::vector<CellEntry> cellTable;
	std::vector<uint32_t> neighborhoodSpawns;

	const CellEntry* findNeighborhood(uint64_t key) const {
		if (cellTable.empty()) return nullptr;
		const size_t mask = cellTable.size() - 1;
		size_t idx = PlayerBotRouteChanges::mixTile(key) & mask;
		while (true) {
			const CellEntry& entry = cellTable[idx];
			if (entry.key == key) return &entry;
			if (entry.key == std::numeric_limits<uint64_t>::max()) return nullptr;
			idx = (idx + 1) & mask;
		}
	}
};

// Immutable per-profile danger snapshot safe for lock-free off-thread planning.
struct PlayerBotWorkerDangerSnapshot {
	bool enabled = false;
	int32_t maximumHealth = 1;
	uint64_t profileId = 0;
	std::shared_ptr<const PlayerBotWorkerAtlasSnapshot> atlas;
	std::shared_ptr<const std::vector<PlayerBotDamageRates>> spawnDamages;
	std::shared_ptr<const PlayerBotTravelDangerField> dynamicField;

	double staticDangerAt(const PlayerBotNavSnapshot& nav, const Position& position,
	                      PlayerBotRouteChanges::TileSet* watched = nullptr) const;
	double transientDangerAt(const Position& position) const;
	double totalDangerAt(const PlayerBotNavSnapshot& nav, const Position& position,
	                     PlayerBotRouteChanges::TileSet* watched = nullptr) const;
};

struct PlayerBotFightEstimate {
	double incomingDamagePerSecond = 0;
	double fightSeconds = 0;
};

// The cache is shared across bots and is not synchronized; use this adapter
// only from the server's serialized game execution context. Candidate indices
// returned by beginScan() are valid only for that scan's revision. score()
// returns valid=false when the revision changed or the index is no longer
// valid, and the caller must discard and restart that plan. Spawn-generation
// changes invalidate the cache lazily when its revision is queried or a score
// is requested; beginScan() rebuilds a stale cache before returning candidates.
class PlayerBotHuntRegionAdapter
{
	public:
		static void invalidateCache();
		static PlayerBotHuntAtlasSummary rebuildAtlas();
		static PlayerBotHuntAtlasSummary atlasSummary();
		static uint64_t getCacheRevision();
		static PlayerBotHuntRegionScan beginScan(Player& player,
		                                         const PlayerBotTopologyDistances* topologyDistances = nullptr);
		static PlayerBotHuntRegionScore score(Player& player, const PlayerBotHuntPlanningProfile& profile,
		                                      uint64_t revision, size_t candidateIndex,
		                                      const std::set<uint64_t>& excludedVariants,
		                                      const std::map<uint64_t, PlayerBotHuntRegionPerformance>& performance,
		                                      uint32_t huntDurationSeconds,
		                                      const PlayerBotTopologyDistances* topologyDistances = nullptr);
		static PlayerBotHuntPlanningProfile planningProfile(const Player& player, const PlayerBotCombatProfile& combat,
		                                                     double challengeFrontier);
		static double travelDanger(const PlayerBotCombatProfile& combat, const Position& position);
		static std::function<double(const Position&)> travelDangerSampler(const PlayerBotCombatProfile& combat);
		static std::shared_ptr<PlayerBotCoarseDangerCache> coarseDangerCache(
		    const PlayerBotCombatProfile& combat,
		    std::function<double(const Position&)> dynamicDanger = {});
		static PlayerBotWorkerDangerSnapshot workerDangerSnapshot(
		    const PlayerBotCombatProfile& combat,
		    std::shared_ptr<const PlayerBotTravelDangerField> dynamicField = {});
		static PlayerBotDamageRates damageRates(const PlayerBotCombatProfile& combat, const std::string& monsterName);
		static PlayerBotFightEstimate fightEstimate(const PlayerBotCombatProfile& combat,
		                                              const std::string& monsterName,
		                                              int32_t remainingHealth);
		static PlayerBotHuntCorridorDanger corridorDanger(const PlayerBotCombatProfile& combat,
		                                                   const std::deque<PlayerBotNavigationStep>& steps,
		                                                   const Position& destinationCenter, uint32_t stepDurationMs);
};

} // namespace playerbot

#endif
