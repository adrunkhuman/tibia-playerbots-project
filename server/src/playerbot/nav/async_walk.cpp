#include "otpch.h"

#include "playerbot/nav/async_walk.h"
#include "playerbot/hunt/coarse_policy.h"
#include "playerbot/hunt/trip_timing.h"
#include "playerbot/nav/path_search.h"
#include "playerbot/nav/route_corridor.h"
#include "playerbot/nav/sealed_goal.h"
#include "playerbot/nav/shortcut_heuristic.h"
#include "playerbot/nav/travel_safety.h"
#include "tools.h"


#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>
#include <set>
#include <unordered_map>

namespace playerbot {

namespace {
	constexpr uint32_t asyncCardinalCost = 10;
	constexpr uint32_t asyncDiagonalCost = 30;
	constexpr uint32_t asyncTransitionCost = 20;
	constexpr int32_t asyncSearchMargin = 1024;
	constexpr std::array<Direction, 8> asyncDirections = {
		DIRECTION_NORTH, DIRECTION_EAST, DIRECTION_SOUTH, DIRECTION_WEST,
		DIRECTION_SOUTHWEST, DIRECTION_SOUTHEAST, DIRECTION_NORTHWEST, DIRECTION_NORTHEAST,
	};

	inline uint64_t packPos(const Position& p) {
		return (static_cast<uint64_t>(p.z) << 32) | (static_cast<uint64_t>(p.x) << 16) | p.y;
	}

	inline uint32_t satAdd(uint32_t a, uint32_t b) {
		return static_cast<uint32_t>(std::min<uint64_t>(UINT32_MAX, uint64_t(a) + b));
	}

	inline bool blockedContains(const std::vector<uint64_t>& keys, const Position& p) {
		const size_t n = keys.size();
		if (n == 0) return false;
		const uint64_t k = packPos(p);
		if (n == 1) return keys[0] == k;
		if (n <= 16) {
			for (size_t i = 0; i < n; ++i) {
				if (keys[i] == k) return true;
			}
			return false;
		}
		return std::binary_search(keys.begin(), keys.end(), k);
	}

	bool isInsideBounds(const Position& position, const Position& start, const PlayerBotNavigationGoal& goal) {
		int32_t minX = start.x, maxX = start.x, minY = start.y, maxY = start.y;
		auto include = [&](const Position& p, uint8_t rx = 0, uint8_t ry = 0) {
			minX = std::min(minX, static_cast<int32_t>(p.x) - rx);
			maxX = std::max(maxX, static_cast<int32_t>(p.x) + rx);
			minY = std::min(minY, static_cast<int32_t>(p.y) - ry);
			maxY = std::max(maxY, static_cast<int32_t>(p.y) + ry);
		};
		if (goal.type == PlayerBotNavigationGoalType::AnyOf) {
			for (const Position& c : goal.positions) include(c);
		} else {
			include(goal.position, goal.rangeX, goal.rangeY);
		}
		return position.x >= minX - asyncSearchMargin && position.x <= maxX + asyncSearchMargin &&
		       position.y >= minY - asyncSearchMargin && position.y <= maxY + asyncSearchMargin;
	}

	uint32_t remainingCost(const Position& p, const PlayerBotNavigationGoal& goal) {
		if (goal.type == PlayerBotNavigationGoalType::AnyOf) {
			uint32_t best = UINT32_MAX;
			for (const Position& c : goal.positions) {
				const uint32_t d = (Position::getDistanceX(p, c) + Position::getDistanceY(p, c)) * asyncCardinalCost +
				                   Position::getDistanceZ(p, c) * asyncTransitionCost;
				best = std::min(best, d);
			}
			return best;
		}
		const uint32_t dx = Position::getDistanceX(p, goal.position);
		const uint32_t dy = Position::getDistanceY(p, goal.position);
		const uint32_t dz = Position::getDistanceZ(p, goal.position);
		return (dx > goal.rangeX ? dx - goal.rangeX : 0) * asyncCardinalCost +
		       (dy > goal.rangeY ? dy - goal.rangeY : 0) * asyncCardinalCost +
		       (dz > goal.rangeZ ? dz - goal.rangeZ : 0) * asyncTransitionCost;
	}

	// Proves that temporary blockers alone wall in every goal. Any way into the
	// pocket from another floor or a teleport makes the result inconclusive.
	bool goalsSealedByBlockers(const PlayerBotNavSnapshot& nav, const PlayerBotTopologyGraph& graph,
	                           const Position& source, const std::vector<Position>& goals,
	                           const std::vector<uint64_t>& blocked, PlayerBotRouteChanges::TileSet* watched) {
		constexpr size_t maximumPocketTiles = 256;
		if (blocked.empty() || goals.empty()) return false;
		// Only a sealed verdict depends on these tiles; an open goal must not widen the route's watch.
		PlayerBotRouteChanges::TileSet inspected;
		const auto pocket = playerBotSealedGoalPocket(goals, source, maximumPocketTiles, [&](const Position& p) {
			if (blockedContains(blocked, p)) return false;
			const PlayerBotNavTile* t = nav.tile(p, &inspected);
			// A walker can drop onto a solid stack from above, so a stack is not a wall.
			return t && ((t->flags & NAV_TILE_BLOCK_SOLID) == 0 ||
			             (t->flags & (NAV_TILE_HAS_DOOR | NAV_TILE_HAS_HEIGHT3)) != 0);
		});
		if (pocket.empty()) return false;

		std::vector<uint64_t> pocketKeys;
		pocketKeys.reserve(pocket.size());
		for (const Position& p : pocket) {
			const PlayerBotNavTile* t = nav.tile(p, &inspected);
			// Stacked items let a walker step down onto this tile from above.
			if (!t || (t->flags & (NAV_TILE_FLOOR_CHANGE | NAV_TILE_TELEPORT | NAV_TILE_HAS_HEIGHT3))) return false;
			// Two tiles: an entry can also land on a solid tile beside the pocket.
			for (int dx = -2; dx <= 2; ++dx) {
				for (int dy = -2; dy <= 2; ++dy) {
					const uint16_t x = static_cast<uint16_t>(p.x + dx), y = static_cast<uint16_t>(p.y + dy);
					const PlayerBotNavTileExtra* extra = nullptr;
					if (p.z + 1u < PlayerBotNavSnapshot::MaxLayers) {
						const PlayerBotNavTile* below = nav.tile(Position(x, y, p.z + 1), &inspected, &extra);
						if (below && (below->flags & NAV_TILE_HAS_HEIGHT3)) {
							// Climbing a stack needs open air above it, as in resolveWalkTransition.
							const PlayerBotNavTile* above = nav.tile(Position(x, y, p.z), &inspected);
							if (!above || (above->flags & (NAV_TILE_HAS_GROUND | NAV_TILE_BLOCK_SOLID)) == 0) return false;
						}
						if (below && extra && (extra->ropeItemId || extra->ladderItemId)) return false;
					}
					extra = nullptr;
					if (p.z > 0 && nav.tile(Position(x, y, p.z - 1), &inspected, &extra) && extra &&
					    (extra->downUseItemId || extra->shovelItemId)) return false;
				}
			}
			pocketKeys.push_back(packPos(p));
		}
		std::sort(pocketKeys.begin(), pocketKeys.end());
		const auto inPocket = [&](const Position& p) {
			return std::binary_search(pocketKeys.begin(), pocketKeys.end(), packPos(p));
		};
		// Shortcuts list every possible landing tile of each floor change and teleport;
		// the snapshot, when it has the tile, knows the actual one.
		for (const PlayerBotShortcut& shortcut : graph.shortcuts) {
			if (!inPocket(shortcut.destination)) continue;
			const PlayerBotNavTileExtra* extra = nullptr;
			const PlayerBotNavTile* entry = nav.tile(shortcut.source, &inspected, &extra);
			if (!entry || !extra || extra->hasTeleportDest || !extra->hasFloorChangeDest) return false;
			if (inPocket(extra->floorChangeDest)) return false;
		}
		if (watched) inspected.forEach([&](uint64_t key) { watched->insert(key); });
		return true;
	}

	uint32_t dangerCostFor(const PlayerBotNavigationRiskProfile& risk, double healthLossPerSecond, uint32_t exposureMs) {
		if (risk.healthLossCost <= 0) return 0;
		const double expected = std::max(0.0, healthLossPerSecond) * exposureMs / 1000.0;
		return static_cast<uint32_t>(std::min<double>(UINT32_MAX, std::ceil(expected * risk.healthLossCost)));
	}

	// Open-addressed per-search danger memo to avoid std::unordered_map node allocations.
	class FlatDangerMemo {
	public:
		bool find(uint64_t key, double& out) const {
			if (count_ == 0) return false;
			const size_t mask = entries.size() - 1;
			size_t idx = PlayerBotRouteChanges::mixTile(key) & mask;
			while (true) {
				const Entry& e = entries[idx];
				if (e.key == key) { out = e.value; return true; }
				if (e.key == Empty) return false;
				idx = (idx + 1) & mask;
			}
		}

		void insert(uint64_t key, double value) {
			if ((count_ + 1) * 10 >= entries.size() * 6) {
				rehash(entries.empty() ? 256 : entries.size() * 2);
			}
			const size_t mask = entries.size() - 1;
			size_t idx = PlayerBotRouteChanges::mixTile(key) & mask;
			while (true) {
				Entry& e = entries[idx];
				if (e.key == Empty) {
					e = {key, value};
					++count_;
					return;
				}
				if (e.key == key) { e.value = value; return; }
				idx = (idx + 1) & mask;
			}
		}

	private:
		static constexpr uint64_t Empty = std::numeric_limits<uint64_t>::max();
		struct Entry { uint64_t key = Empty; double value = 0.0; };

		void rehash(size_t nextSize) {
			std::vector<Entry> next(nextSize);
			const size_t mask = nextSize - 1;
			for (const Entry& e : entries) {
				if (e.key == Empty) continue;
				size_t idx = PlayerBotRouteChanges::mixTile(e.key) & mask;
				while (next[idx].key != Empty) idx = (idx + 1) & mask;
				next[idx] = e;
			}
			entries = std::move(next);
		}

		std::vector<Entry> entries;
		size_t count_ = 0;
	};

	// Lock-free shared portal-endpoint static danger table across all workers
	// sharing the same (profileId, topologyGen, snapshotEpoch, projectileRevision).
	struct WorkerEndpointTable {
		static constexpr uint64_t Uncomputed = std::numeric_limits<uint64_t>::max();
		uint64_t profileId = 0;
		uint64_t topologyGen = 0;
		uint64_t snapshotEpoch = 0;
		uint64_t projectileRev = 0;
		std::unique_ptr<std::atomic<uint64_t>[]> bits;
		size_t size = 0;

		WorkerEndpointTable(uint64_t pid, uint64_t tgen, uint64_t ep, uint64_t prev, size_t n)
		    : profileId(pid), topologyGen(tgen), snapshotEpoch(ep), projectileRev(prev),
		      bits(std::make_unique<std::atomic<uint64_t>[]>(n)), size(n) {
			for (size_t i = 0; i < n; ++i) bits[i].store(Uncomputed, std::memory_order_relaxed);
		}
	};

	std::shared_ptr<WorkerEndpointTable> sharedWorkerEndpointTable(
	    uint64_t profileId, uint64_t topologyGen, uint64_t snapshotEpoch, uint64_t projectileRev, size_t count)
	{
		if (profileId == 0 || count == 0) return nullptr;
		static std::mutex mutex;
		static std::vector<std::shared_ptr<WorkerEndpointTable>> tables;
		static constexpr size_t MaxTables = 64;
		std::lock_guard<std::mutex> lock(mutex);
		for (size_t i = 0; i < tables.size(); ++i) {
			const auto& t = tables[i];
			if (t->profileId == profileId && t->topologyGen == topologyGen &&
			    t->snapshotEpoch == snapshotEpoch && t->projectileRev == projectileRev && t->size == count) {
				auto hit = t;
				if (i != 0) std::swap(tables[0], tables[i]);
				return hit;
			}
		}
		auto created = std::make_shared<WorkerEndpointTable>(profileId, topologyGen, snapshotEpoch, projectileRev, count);
		if (tables.size() >= MaxTables) tables.pop_back();
		tables.insert(tables.begin(), created);
		return created;
	}

	// Local A* search over immutable PlayerBotNavSnapshot (no g_game/Map access).
	PlayerBotNavigationResult runSnapshotAStar(
	    const PlayerBotAsyncWalkRequest& req, PlayerBotPathSearch& search,
	    const PlayerBotShortcutHeuristic* heuristic, const PlayerBotRouteCorridor* corridor,
	    FlatDangerMemo& dangerMemo,
	    PlayerBotRouteChanges::TileSet* watched,
	    const std::atomic<bool>* cancelled,
	    bool sameFloorOnly = false,
	    bool* outPrunedPeak = nullptr)
	{
		const PlayerBotNavSnapshot& nav = *req.nav;
		const PlayerBotNavActorSnapshot& actor = req.actor;
		const PlayerBotTopologyGraph* graph = req.graph.get();
		const auto& blocked = req.blockedKeys;
		const bool hasBlocked = !blocked.empty();
		const bool hasDynamic = req.danger.dynamicField && !req.danger.dynamicField->empty();

		search.constrain(req.risk);
		auto sampleDanger = [&](const Position& pos) -> double {
			const uint64_t k = packPos(pos);
			double cached = 0.0;
			if (dangerMemo.find(k, cached)) return cached;
			double d = req.danger.staticDangerAt(nav, pos, watched);
			if (hasDynamic) {
				const double td = req.danger.transientDangerAt(pos);
				if (td > d) d = td;
			}
			dangerMemo.insert(k, d);
			return d;
		};
		if (hasDynamic) {
			const auto peak = playerBotNavigationRejectedEndpointPeak(
			    search.start, search.goal,
			    std::min(search.maximumPeakDanger, req.risk.maximumHealthLossPerSecond),
			    [&](const Position& p) { return req.danger.transientDangerAt(p); });
			if (peak) {
				search.summary.transientRiskRejected = true;
				search.summary.maximumHealthLossPerSecond = *peak;
				return *(search.result = PlayerBotNavigationResult::RiskRejected);
			}
		}
		if (search.rejectUnsafeEndpoints(sampleDanger)) {
			return *search.result;
		}
		if (search.goal.reached(search.start)) {
			return *(search.result = PlayerBotNavigationResult::Reached);
		}

		std::vector<PlayerBotPathSearch::Arc> arcs;
		arcs.reserve(16);
		auto expand = [&](const Position& position) -> const std::vector<PlayerBotPathSearch::Arc>& {
			arcs.clear();
			auto addCandidate = [&](const Position& to, uint32_t movementCost, uint32_t exposureMs,
			                        const PlayerBotNavigationStep& step) {
				if (!search.unbounded && !isInsideBounds(to, search.start, search.goal)) return;
				if (corridor && graph && !corridor->contains(graph->walkNode(to))) return;
				if (hasDynamic) {
					const double td = req.danger.transientDangerAt(to);
					if (td > 0.0) {
						if (search.rejectTransientArc(td, req.risk.maximumHealthLossPerSecond)) {
							return;
						}
					}
				}
				const double peak = sampleDanger(to);
				if (outPrunedPeak && !playerBotNavigationPeakAccepts(search.maximumPeakDanger, peak)) {
					*outPrunedPeak = true;
				}
				arcs.push_back({step, movementCost, dangerCostFor(req.risk, peak, exposureMs), peak});
			};

			const PlayerBotNavTile* fromTile = nav.tile(position, watched);
			if (!fromTile) return arcs;
			for (Direction direction : asyncDirections) {
				const Position target = getNextPosition(direction, position);
				const PlayerBotNavTileExtra* targetExtra = nullptr;
				const PlayerBotNavTile* targetTile = nav.tile(target, watched, &targetExtra);

				PlayerBotWalkTransition tr;
				const PlayerBotNavTile* entryTile = nullptr;
				const PlayerBotNavTileExtra* entryExtra = nullptr;
				bool walkOk = nav.resolveWalkTransition(position, fromTile, direction, targetTile, targetExtra, tr,
				                                        false, false, false, &entryTile, &entryExtra, watched);
				if (hasBlocked && (blockedContains(blocked, tr.target) || blockedContains(blocked, tr.destination))) walkOk = false;
				if (walkOk && tr.entry.z != position.z) {
					PlayerBotWalkTransition fixedTr;
					if (!nav.resolveWalkTransition(position, fromTile, direction, targetTile, targetExtra, fixedTr,
					                               true, false, false, nullptr, nullptr, watched) ||
					    fixedTr.entry != tr.entry || fixedTr.destination != tr.destination) {
						walkOk = false;
					}
				}
				if (walkOk && nav.canOccupy(actor, entryTile, entryExtra, tr.ignoreBlockItem)) {
					const Position next = tr.destination;
					if ((!sameFloorOnly || next.z == search.start.z) && (!search.ordinaryOnly || next == target)) {
						PlayerBotNavigationStep step;
						step.action = PlayerBotNavigationAction::Move;
						step.direction = direction;
						step.target = target;
						step.expectedPosition = next;
						if (!search.ordinaryOnly && next != target && targetExtra &&
						    targetExtra->shovelItemId != 0 && targetExtra->shovelItemId == targetExtra->shovelOpenId) {
							step.action = PlayerBotNavigationAction::UseShovel;
							step.itemId = targetExtra->shovelClosedId;
							step.expectedItemId = targetExtra->shovelOpenId;
							step.topologyPortal = true;
						}
						const bool diagonal = (direction & DIRECTION_DIAGONAL_MASK) != 0;
						addCandidate(next,
						             diagonal ? asyncDiagonalCost : asyncCardinalCost,
						             diagonal ? actor.diagonalStepMs : actor.cardinalStepMs, step);
					}
				}

				if (!targetTile) continue;
				if (search.ordinaryOnly && (targetTile->flags & NAV_TILE_BLOCK_SOLID) == 0) continue;

				auto addDirectUse = [&](uint16_t itemId, PlayerBotNavigationAction action, const Position& expected,
				                        uint16_t expectedItemId = 0) {
					if (hasBlocked && (blockedContains(blocked, target) || blockedContains(blocked, expected))) {
						return;
					}
					if ((sameFloorOnly && expected.z != search.start.z) ||
					    (search.ordinaryOnly && (action != PlayerBotNavigationAction::UseDoor || expected != target ||
					                             target.z != search.start.z))) {
						return;
					}
					PlayerBotNavigationStep step;
					step.action = action;
					step.target = target;
					step.expectedPosition = expected;
					step.itemId = itemId;
					step.expectedItemId = expectedItemId;
					step.topologyPortal = action == PlayerBotNavigationAction::UseShovel;
					if (!nav.validateStep(actor, position, step, blocked, watched)) return;
					addCandidate(expected, asyncTransitionCost, 1000, step);
				};

				if (!search.ordinaryOnly && targetExtra) {
					if (actor.canUseRope && targetExtra->ropeItemId != 0) {
						Position expected;
						if (nav.moveUpstairsDestination(target, expected, watched)) {
							addDirectUse(targetExtra->ropeItemId, PlayerBotNavigationAction::UseRope, expected);
						}
					}
					if (actor.canUseShovel && target.z < PlayerBotNavSnapshot::MaxLayers - 1 &&
					    targetExtra->shovelItemId != 0 && targetExtra->shovelItemId == targetExtra->shovelClosedId) {
						addDirectUse(targetExtra->shovelClosedId, PlayerBotNavigationAction::UseShovel,
						             Position(target.x, target.y, target.z + 1), targetExtra->shovelOpenId);
					}
					if (targetExtra->ladderItemId != 0) {
						Position expected;
						if (nav.moveUpstairsDestination(target, expected, watched)) {
							addDirectUse(targetExtra->ladderItemId, PlayerBotNavigationAction::Use, expected);
						}
					}
					if (targetExtra->downUseItemId != 0 && target.z < PlayerBotNavSnapshot::MaxLayers - 1) {
						addDirectUse(targetExtra->downUseItemId, PlayerBotNavigationAction::Use,
						             Position(target.x, target.y, target.z + 1));
					}
				}

				if ((targetTile->flags & (NAV_TILE_BLOCK_SOLID | NAV_TILE_HAS_DOOR)) ==
				    (NAV_TILE_BLOCK_SOLID | NAV_TILE_HAS_DOOR)) {
					if (!targetExtra || targetExtra->doorMinLevel <= actor.level) {
						addDirectUse(targetTile->doorItemId, PlayerBotNavigationAction::UseDoor,
						             target, targetTile->doorOpenId);
					}
				}
			}
			return arcs;
		};

		// Run in 1024-node chunks so cancellation is checked promptly.
		while (!search.result) {
			if (cancelled && cancelled->load(std::memory_order_acquire)) {
				return PlayerBotNavigationResult::NodeLimit;
			}
			search.advance(1024, expand,
			               [&](const Position& p) { return search.goal.reached(p); },
			               [&](const Position& p) { return remainingCost(p, search.goal); },
			               asyncCardinalCost,
			               [&](const Position& p) {
				               if (search.ordinaryOnly) return playerBotOrdinaryRemainingCost(p, search.goal);
				               if (heuristic) return heuristic->estimate(p);
				               return search.goal.reached(p) ? 0u : asyncCardinalCost;
			               });
		}
		return *search.result;
	}

	struct WorkerHeuristicKey {
		uint64_t generation = 0;
		uint64_t shortcutRevision = 0;
		uint32_t cellSize = 0;
		std::vector<uint32_t> cells;
		std::vector<Position> exactGoals; // Only used if any goal lies outside graph bounds.
		bool operator==(const WorkerHeuristicKey& o) const {
			return generation == o.generation && shortcutRevision == o.shortcutRevision &&
			       cellSize == o.cellSize && cells == o.cells && exactGoals == o.exactGoals;
		}
	};

	struct WorkerHeuristicKeyHash {
		size_t operator()(const WorkerHeuristicKey& k) const {
			uint64_t h = (k.generation * 0x9e3779b97f4a7c15ULL) ^ (k.shortcutRevision * 0xbf58476d1ce4e5b9ULL) ^
			             (uint64_t(k.cellSize) * 0x517cc1b727220a95ULL);
			for (uint32_t c : k.cells) {
				h ^= PlayerBotRouteChanges::mixTile(uint64_t(c) + 0x94d049bb133111ebULL);
			}
			for (const Position& p : k.exactGoals) {
				h ^= PlayerBotRouteChanges::mixTile(packPos(p) + 0x94d049bb133111ebULL);
			}
			return PlayerBotRouteChanges::mixTile(h);
		}
	};

	std::shared_ptr<const PlayerBotShortcutHeuristic> sharedWorkerHeuristic(
	    const PlayerBotTopologyGraph& graph, const std::vector<Position>& goals,
	    bool findExistingOnly = false)
	{
		struct Entry {
			std::shared_ptr<const PlayerBotShortcutHeuristic> potential;
			uint64_t lastUse = 0;
		};
		// Single L2-resident 65,536-cell tier (256 KB, ~0.3ms to build) with
		// prebuilt CSR avoids 1M-cell DRAM thrashing and keeps workers fast.
		static constexpr uint32_t WorkerCellLimit = 65536;
		static constexpr size_t MaxEntries = 512;
		static std::mutex mutex;
		static uint64_t cachedGen = 0;
		static uint64_t cachedShortcutRev = 0;
		static std::shared_ptr<const PlayerBotShortcutHeuristic::PrebuiltGrid> cachedGrid;
		static uint64_t accessTick = 0;
		static std::unordered_map<WorkerHeuristicKey, Entry, WorkerHeuristicKeyHash> cache;

		WorkerHeuristicKey key;
		key.generation = graph.generation;
		key.shortcutRevision = graph.shortcutRevision;
		std::shared_ptr<const PlayerBotShortcutHeuristic::PrebuiltGrid> grid;
		bool allInside = false;

		{
			std::lock_guard<std::mutex> lock(mutex);
			if (cachedGen != graph.generation || cachedShortcutRev != graph.shortcutRevision || !cachedGrid) {
				cache.clear();
				cachedGen = graph.generation;
				cachedShortcutRev = graph.shortcutRevision;
				cachedGrid = std::make_shared<const PlayerBotShortcutHeuristic::PrebuiltGrid>(
				    PlayerBotShortcutHeuristic::PrebuiltGrid::build(
				        graph.shortcuts, graph.minimumPosition, graph.maximumPosition, WorkerCellLimit));
			}
			grid = cachedGrid;
			allInside = !goals.empty();
			for (const Position& p : goals) {
				if (p.x < grid->boundsMin.x || p.x > grid->boundsMax.x ||
				    p.y < grid->boundsMin.y || p.y > grid->boundsMax.y) {
					allInside = false;
					break;
				}
			}
			if (allInside) {
				key.cellSize = grid->cellSize;
				key.cells.reserve(goals.size());
				for (const Position& p : goals) {
					const uint32_t cx = uint32_t(p.x) / grid->cellSize - grid->minX;
					const uint32_t cy = uint32_t(p.y) / grid->cellSize - grid->minY;
					key.cells.push_back(cy * grid->width + cx);
				}
				if (key.cells.size() > 1) {
					std::sort(key.cells.begin(), key.cells.end());
					key.cells.erase(std::unique(key.cells.begin(), key.cells.end()), key.cells.end());
				}
			} else {
				key.exactGoals = goals;
				if (key.exactGoals.size() > 1) {
					std::sort(key.exactGoals.begin(), key.exactGoals.end());
					key.exactGoals.erase(std::unique(key.exactGoals.begin(), key.exactGoals.end()), key.exactGoals.end());
				}
			}
			if (auto it = cache.find(key); it != cache.end()) {
				it->second.lastUse = ++accessTick;
				return it->second.potential;
			}
		}
		if (findExistingOnly) return nullptr;

		auto computed = allInside ?
		    std::make_shared<const PlayerBotShortcutHeuristic>(goals, *grid) :
		    std::make_shared<const PlayerBotShortcutHeuristic>(
		        goals, graph.shortcuts, graph.minimumPosition, graph.maximumPosition, WorkerCellLimit);

		{
			std::lock_guard<std::mutex> lock(mutex);
			if (cachedGen == graph.generation && cachedShortcutRev == graph.shortcutRevision) {
				if (auto it = cache.find(key); it != cache.end()) {
					it->second.lastUse = ++accessTick;
					return it->second.potential;
				}
				if (cache.size() >= MaxEntries) {
					std::vector<std::pair<uint64_t, WorkerHeuristicKey>> ages;
					ages.reserve(cache.size());
					for (const auto& [k, v] : cache) ages.emplace_back(v.lastUse, k);
					const size_t evictCount = cache.size() / 4;
					std::nth_element(ages.begin(), ages.begin() + evictCount, ages.end(),
					                 [](const auto& a, const auto& b) { return a.first < b.first; });
					for (size_t i = 0; i < evictCount; ++i) cache.erase(ages[i].second);
				}
				cache.emplace(std::move(key), Entry{computed, ++accessTick});
			}
		}
		return computed;
	}

}

PlayerBotAsyncWalkResult playerBotRunAsyncWalkSearch(const PlayerBotAsyncWalkRequest& req,
                                                     const std::atomic<bool>* cancelled)
{
	PlayerBotAsyncWalkResult out;
	out.current = req.source;
	if (!req.nav || !req.graph) {
		out.result = PlayerBotNavigationResult::NodeLimit;
		out.fallbackReason = "missing_snapshot";
		return out;
	}
	const PlayerBotNavSnapshot& nav = *req.nav;
	const PlayerBotTopologyGraph& graph = *req.graph;
	out.snapshotEpoch = nav.snapshotEpoch();
	out.snapshotRevision = nav.snapshotRevision();
	out.navContentRevision = nav.navContentRevision();

	std::vector<Position> goals = req.goals;
	if (!goals.empty() && !req.blockedKeys.empty()) {
		const bool allBlocked = std::all_of(goals.begin(), goals.end(), [&](const Position& goal) {
			return goal != req.source && blockedContains(req.blockedKeys, goal);
		});
		if (allBlocked) {
			out.fallbackReason = "blocked_goal";
			out.result = PlayerBotNavigationResult::Unreachable;
			return out;
		}
		goals.erase(std::remove_if(goals.begin(), goals.end(), [&](const Position& goal) {
			return goal != req.source && blockedContains(req.blockedKeys, goal);
		}), goals.end());
		if (goalsSealedByBlockers(nav, graph, req.source, goals, req.blockedKeys, &out.watchedTiles)) {
			// Same verdict the exhausted search gave: blockers move, so this is not proof
			// of unreachability and must not trigger NPC travel or rejection.
			out.fallbackReason = "sealed_goal";
			out.sealedByBlockers = true;
			out.result = PlayerBotNavigationResult::NodeLimit;
			return out;
		}
	}

	std::shared_ptr<const PlayerBotTopologyDistances> distances = req.cachedDistances;
	if (!distances) {
		++out.topologyQueries;
		distances = std::make_shared<PlayerBotTopologyDistances>(PlayerBotTopology::distancesFromGraph(
		    graph, nav, req.source, req.actor.canUseRope, req.actor.canUseShovel, req.actor.level,
		    &out.topologyExpandedNodes, req.actor.canUseShovel ? nullptr : &out.watchedTiles));
	}

	const auto coarse = playerBotHuntCoarseVerdict(req.source, goals,
	    [&](Position p) { return graph.walkNode(p).has_value(); },
	    [&](Position p) { return PlayerBotTopology::distanceToGraph(graph, *distances, p).has_value(); });
	if (coarse == PlayerBotHuntCoarseVerdict::Disconnected) {
		out.fallbackReason = "coarse_unreachable";
		++out.coarseRejects;
		out.result = PlayerBotNavigationResult::Unreachable;
		return out;
	}

	// Shared lock-free portal-endpoint static danger cache across all workers/bots.
	const size_t endpointCount = graph.portalEndpoints.size();
	const auto sharedEndpoints = sharedWorkerEndpointTable(
	    req.danger.profileId, graph.generation, nav.snapshotEpoch(), nav.projectileRevision(), endpointCount);
	const bool hasDynamicOverlay = req.danger.dynamicField && !req.danger.dynamicField->empty();
	auto staticEndpointDanger = [&](uint32_t endpointId, const Position& pos) -> double {
		double s = 0.0;
		if (sharedEndpoints && endpointId < endpointCount) {
			uint64_t raw = sharedEndpoints->bits[endpointId].load(std::memory_order_relaxed);
			if (raw == WorkerEndpointTable::Uncomputed) {
				s = req.danger.staticDangerAt(nav, pos, nullptr);
				std::memcpy(&raw, &s, sizeof(uint64_t));
				if (raw == WorkerEndpointTable::Uncomputed) raw = 0;
				sharedEndpoints->bits[endpointId].store(raw, std::memory_order_relaxed);
			} else {
				std::memcpy(&s, &raw, sizeof(double));
			}
		} else {
			s = req.danger.staticDangerAt(nav, pos, nullptr);
		}
		return s;
	};
	auto coarseEndpointDanger = [&](uint32_t endpointId, const Position& pos) -> double {
		const double s = staticEndpointDanger(endpointId, pos);
		if (!hasDynamicOverlay) return s;
		const double td = req.danger.transientDangerAt(pos);
		return std::max(s, td);
	};

	out.watchedTiles.reserve(512);
	FlatDangerMemo detailedDangerMemo;
	auto detailedDanger = [&](const Position& pos) -> double {
		const uint64_t k = packPos(pos);
		double cached = 0.0;
		if (detailedDangerMemo.find(k, cached)) return cached;
		double d = req.danger.staticDangerAt(nav, pos, &out.watchedTiles);
		if (hasDynamicOverlay) {
			const double td = req.danger.transientDangerAt(pos);
			if (td > d) d = td;
		}
		detailedDangerMemo.insert(k, d);
		return d;
	};

	auto appendSteps = [&](const std::deque<PlayerBotNavigationStep>& additions) {
		for (const auto& step : additions) {
			const bool move = step.action == PlayerBotNavigationAction::Move;
			const PlayerBotNavTile* t = nav.tile(step.expectedPosition, &out.watchedTiles);
			const uint32_t groundSpeed = t ? t->groundSpeed : 150u;
			const uint32_t movementMs = playerBotHuntStepMilliseconds(
			    groundSpeed, req.actor.stepSpeed,
			    (step.direction & DIRECTION_DIAGONAL_MASK) != 0, out.current.z != step.expectedPosition.z);
			const bool tool = step.action == PlayerBotNavigationAction::UseRope ||
			                  step.action == PlayerBotNavigationAction::UseShovel;
			const uint32_t actionMs = tool ? req.actor.exActionMs : req.actor.actionMs;
			const uint32_t exposure = move ? movementMs : playerBotHuntActionMilliseconds(movementMs, actionMs);
			out.seconds += exposure / 1000.0;
			const double stepDanger = detailedDanger(step.expectedPosition);
			out.summary.movementCost = satAdd(out.summary.movementCost,
			    move ? ((step.direction & DIRECTION_DIAGONAL_MASK) ? asyncDiagonalCost : asyncCardinalCost) : asyncTransitionCost);
			out.summary.dangerCost = satAdd(out.summary.dangerCost, dangerCostFor(req.risk, stepDanger, exposure));
			out.summary.maximumHealthLossPerSecond = std::max(out.summary.maximumHealthLossPerSecond, stepDanger);
			out.steps.push_back(step);
			out.current = step.expectedPosition;
		}
	};

	auto routeItinerary = [&](const std::set<std::pair<uint32_t, uint32_t>>* excludedArcs) {
		++out.topologyQueries;
		return PlayerBotTopology::routeToAnyGraph(
		    graph, nav, req.source, goals, req.blockedKeys,
		    req.actor.canUseRope, req.actor.canUseShovel, req.actor.level,
		    req.risk, req.topologyExposureMs, coarseEndpointDanger, detailedDanger,
		    &out.topologyExpandedNodes, excludedArcs, req.actor.canUseShovel ? nullptr : &out.watchedTiles);
	};

	std::optional<PlayerBotTopologyItinerary> itinerary;
	if (coarse == PlayerBotHuntCoarseVerdict::Reachable) itinerary = routeItinerary(nullptr);

	bool refining = false;
	bool alternativeTried = false;
	size_t activePortal = 0;
	std::optional<PlayerBotRouteCorridor> corridor;
	auto enterRefinement = [&](const char* reason) {
		out.fallbackReason = reason;
		refining = true;
		++out.hierarchyFallbacks;
		if (!corridor && itinerary) corridor.emplace(static_cast<uint32_t>(graph.edges.size()), itinerary->nodes);
		out.current = req.source;
		out.steps.clear();
		out.summary = {};
		out.seconds = 0;
	};
	if (!itinerary) enterRefinement("coarse_unavailable");

	// Try coarse itinerary (and at most one alternate itinerary excluding failed arc).
	while (!refining) {
		if (cancelled && cancelled->load(std::memory_order_acquire)) {
			out.result = PlayerBotNavigationResult::NodeLimit;
			return out;
		}
		bool itineraryFailed = false;
		for (size_t portalIndex = 0; portalIndex <= itinerary->portals.size(); ++portalIndex) {
			const bool crossing = portalIndex < itinerary->portals.size();
			activePortal = portalIndex;
			const std::vector<Position> segmentGoals = crossing ?
			    std::vector<Position>{itinerary->portals[portalIndex].approach} : goals;

			if (out.expanded >= req.allowance) {
				out.result = PlayerBotNavigationResult::NodeLimit;
				return out;
			}
			const uint64_t remaining = req.allowance - out.expanded;
			const uint64_t localAllowance = std::min<uint64_t>(15000, std::max<uint64_t>(1, remaining / 4));
			PlayerBotPathSearch local(out.current, PlayerBotNavigationGoal::anyOf(segmentGoals), localAllowance, true);
			local.maximumPeakDanger = req.risk.maximumHealthLossPerSecond;
			++out.localSearches;
			++out.ordinarySearches;
			const PlayerBotNavigationResult segState = runSnapshotAStar(
			    req, local, nullptr, nullptr, detailedDangerMemo, &out.watchedTiles, cancelled, false, nullptr);
			out.expanded += local.expanded;
			out.localExpandedNodes += local.expanded;
			if (segState != PlayerBotNavigationResult::Reached) {
				if (segState == PlayerBotNavigationResult::NodeLimit) ++out.nodeLimits;
				enterRefinement(segState == PlayerBotNavigationResult::NodeLimit ?
				                "segment_node_limit" : "segment_unreachable");
				itineraryFailed = true;
				break;
			}
			appendSteps(local.steps);

			if (crossing) {
				const auto& portal = itinerary->portals[portalIndex];
				PlayerBotNavigationStep step;
				switch (portal.action) {
					case PlayerBotTopologyPortalAction::Move: step.action = PlayerBotNavigationAction::Move; break;
					case PlayerBotTopologyPortalAction::Use: step.action = PlayerBotNavigationAction::Use; break;
					case PlayerBotTopologyPortalAction::UseDoor: step.action = PlayerBotNavigationAction::UseDoor; break;
					case PlayerBotTopologyPortalAction::UseRope: step.action = PlayerBotNavigationAction::UseRope; break;
					case PlayerBotTopologyPortalAction::UseShovel: step.action = PlayerBotNavigationAction::UseShovel; break;
				}
				step.target = portal.target;
				step.expectedPosition = portal.destination;
				step.direction = portal.direction;
				step.itemId = portal.itemId;
				step.expectedItemId = portal.expectedItemId;
				step.topologyPortal = true;
				if (!nav.validateStep(req.actor, out.current, step, req.blockedKeys, &out.watchedTiles)) {
					enterRefinement("crossing_changed");
					itineraryFailed = true;
					break;
				}
				appendSteps({step});
			}

			const bool reached = std::find(goals.begin(), goals.end(), out.current) != goals.end();
			if (!playerBotNavigationRiskAccepts(req.risk, out.summary.dangerCost, out.summary.maximumHealthLossPerSecond)) {
				if (!playerBotNavigationRiskAccepts(req.risk, itinerary->dangerCost, itinerary->maximumHealthLossPerSecond)) {
					out.fallbackReason = "unsafe_itinerary";
					out.result = PlayerBotNavigationResult::NodeLimit;
					return out;
				}
				enterRefinement("unsafe_prefix");
				itineraryFailed = true;
				break;
			}
			if (reached) {
				out.result = PlayerBotNavigationResult::Reached;
				return out;
			}
		}
		if (!itineraryFailed) break;

		if (!alternativeTried && itinerary && !itinerary->portals.empty()) {
			alternativeTried = true;
			const size_t arc = std::min(activePortal, itinerary->portals.size() - 1);
			const uint32_t exclFrom = itinerary->nodes[arc];
			const uint32_t exclTo = itinerary->nodes[arc + 1];
			const std::set<std::pair<uint32_t, uint32_t>> excluded{{exclFrom, exclTo}};
			auto alternate = routeItinerary(&excluded);
			if (alternate) {
				if (corridor) corridor->addSeeds(alternate->nodes);
				itinerary = std::move(alternate);
				refining = false;
				++out.alternateItineraries;
			}
		}
	}

	if (out.expanded >= req.allowance) {
		out.result = PlayerBotNavigationResult::NodeLimit;
		return out;
	}

	const auto heuristicPtr = sharedWorkerHeuristic(graph, goals);
	const PlayerBotShortcutHeuristic& heuristic = *heuristicPtr;
	if (corridor) {
		constexpr std::array<uint32_t, 3> radii{0, 1, 3};
		for (size_t stage = 0; stage < radii.size(); ++stage) {
			if (out.expanded >= req.allowance) {
				out.result = PlayerBotNavigationResult::NodeLimit;
				return out;
			}
			out.corridorRadius = radii[stage];
			corridor->widen(out.corridorRadius, [&](uint32_t node) -> const auto& { return graph.edges[node]; });
			const uint64_t remaining = req.allowance - out.expanded;
			const uint64_t limit = std::min<uint64_t>(8000, std::max<uint64_t>(1, remaining / 8));
			PlayerBotPathSearch local(req.source, PlayerBotNavigationGoal::anyOf(goals), limit);
			local.unbounded = true;
			local.maximumPeakDanger = req.risk.maximumHealthLossPerSecond;
			++out.corridorSearches;
			++out.localSearches;
			const PlayerBotNavigationResult st = runSnapshotAStar(
			    req, local, &heuristic, &*corridor, detailedDangerMemo, &out.watchedTiles, cancelled, false, nullptr);
			out.expanded += local.expanded;
			out.localExpandedNodes += local.expanded;
			if (st == PlayerBotNavigationResult::Reached &&
			    playerBotNavigationRiskAccepts(req.risk, local.summary.dangerCost, local.summary.maximumHealthLossPerSecond)) {
				appendSteps(local.steps);
				out.result = PlayerBotNavigationResult::Reached;
				return out;
			}
		}
	}

	if (out.expanded >= req.allowance) {
		out.result = PlayerBotNavigationResult::NodeLimit;
		return out;
	}
	out.unrestricted = true;
	const uint64_t remainingAllowance = req.allowance - out.expanded;
	PlayerBotPathSearch unrestricted(req.source, PlayerBotNavigationGoal::anyOf(goals), remainingAllowance);
	unrestricted.unbounded = true;
	unrestricted.maximumPeakDanger = req.risk.maximumHealthLossPerSecond;
	++out.localSearches;
	const PlayerBotNavigationResult finalState = runSnapshotAStar(
	    req, unrestricted, &heuristic, nullptr, detailedDangerMemo, &out.watchedTiles, cancelled, false, nullptr);
	out.expanded += unrestricted.expanded;
	out.localExpandedNodes += unrestricted.expanded;
	if (finalState == PlayerBotNavigationResult::Reached) {
		appendSteps(unrestricted.steps);
		out.result = PlayerBotNavigationResult::Reached;
	} else {
		out.summary = unrestricted.summary;
		if (finalState == PlayerBotNavigationResult::NodeLimit) ++out.nodeLimits;
		out.result = finalState;
	}
	return out;
}

PlayerBotAsyncTravelResult playerBotRunAsyncTravelSearch(const PlayerBotAsyncTravelRequest& req,
                                                         const std::atomic<bool>* cancelled)
{
	PlayerBotAsyncTravelResult out;
	out.walking.metrics.attempted = true;
	out.walking.metrics.result = PlayerBotNavigationResult::NodeLimit;
	out.walking.metrics.waypoint = req.destination;
	if (!req.nav || !req.graph) {
		return out;
	}
	const PlayerBotNavSnapshot& nav = *req.nav;
	const PlayerBotTopologyGraph& graph = *req.graph;
	out.snapshotEpoch = nav.snapshotEpoch();
	out.snapshotRevision = nav.snapshotRevision();
	out.navContentRevision = nav.navContentRevision();

	const bool hasDynamic = req.danger.dynamicField && !req.danger.dynamicField->empty();

	std::set<std::string> trivialConnections;
	auto recordConnectionLog = [&](const char* kind, const Position& from, const Position& to,
	                               const std::vector<Position>& targets, const PlayerBotAsyncWalkResult& wRes,
	                               uint64_t elapsedUs) {
		if (!req.collectConnectionLogs) return;
		if (wRes.expanded == 0 && !trivialConnections.emplace(wRes.fallbackReason).second) return;
		constexpr uint64_t expensiveConnectionNodes = 10000;
		if (wRes.result == PlayerBotNavigationResult::Reached &&
		    std::strcmp(wRes.fallbackReason, "none") == 0 &&
		    !wRes.unrestricted && wRes.expanded < expensiveConnectionNodes) {
			return;
		}
		PlayerBotAsyncTravelConnectionLog log;
		log.kind = kind;
		log.from = from;
		log.to = to;
		log.result = wRes.result;
		log.expanded = wRes.expanded;
		log.unrestricted = wRes.unrestricted;
		log.alternateItineraries = wRes.alternateItineraries;
		log.corridorSearches = wRes.corridorSearches;
		log.corridorRadius = wRes.corridorRadius;
		log.elapsedUs = elapsedUs;
		log.fallbackReason = wRes.fallbackReason;
		log.requestedTargets.assign(targets.begin(), targets.begin() + std::min<size_t>(targets.size(), 8));
		out.loggedConnections.push_back(std::move(log));
	};

	auto absorbTiming = [&](const PlayerBotAsyncWalkResult& wRes) {
		out.timing.topologyQueries += wRes.topologyQueries;
		out.timing.topologyExpandedNodes += wRes.topologyExpandedNodes;
		out.timing.localSearches += wRes.localSearches;
		out.timing.ordinarySearches += wRes.ordinarySearches;
		out.timing.localExpandedNodes += wRes.localExpandedNodes;
		out.timing.hierarchyFallbacks += wRes.hierarchyFallbacks;
		out.timing.coarseRejects += wRes.coarseRejects;
		out.timing.nodeLimits += wRes.nodeLimits;
		out.timing.alternateItineraries += wRes.alternateItineraries;
		out.timing.corridorSearches += wRes.corridorSearches;
		if (!wRes.watchedTiles.empty()) {
			wRes.watchedTiles.forEach([&out](uint64_t tk) { out.watched.insert(tk); });
		}
	};

	auto runOneWalk = [&](const Position& from, const std::vector<Position>& goals, uint64_t allowance,
	                      const char* kind) -> PlayerBotAsyncWalkResult {
		const auto t0 = std::chrono::steady_clock::now();
		PlayerBotAsyncWalkResult wRes;
		wRes.current = from;
		wRes.snapshotEpoch = nav.snapshotEpoch();
		wRes.snapshotRevision = nav.snapshotRevision();

		std::vector<Position> filtered = goals;
		if (!filtered.empty() && !req.blockedKeys.empty()) {
			const bool allBlocked = std::all_of(filtered.begin(), filtered.end(), [&](const Position& g) {
				return g != from && blockedContains(req.blockedKeys, g);
			});
			if (allBlocked) {
				wRes.fallbackReason = "blocked_goal";
				wRes.result = PlayerBotNavigationResult::Unreachable;
				recordConnectionLog(kind, from, from, goals, wRes, 0);
				return wRes;
			}
			filtered.erase(std::remove_if(filtered.begin(), filtered.end(), [&](const Position& g) {
				return g != from && blockedContains(req.blockedKeys, g);
			}), filtered.end());
		}

		// Fast coarse disconnected check.
		std::shared_ptr<const PlayerBotTopologyDistances> cachedDistances;
		if (playerBotCheckCoarseDisconnected(graph, nav, from, filtered, req.actor,
		                                     cachedDistances, &out.watched)) {
			wRes.result = PlayerBotNavigationResult::Unreachable;
			wRes.fallbackReason = "coarse_unreachable";
			++out.timing.coarseRejects;
			recordConnectionLog(kind, from, from, filtered, wRes, 0);
			return wRes;
		}

		// Full worker walk search.
		PlayerBotAsyncWalkRequest wReq;
		wReq.source = from;
		wReq.goals = filtered;
		wReq.blockedKeys = req.blockedKeys;
		wReq.allowance = allowance;
		wReq.topologyExposureMs = req.topologyExposureMs;
		wReq.risk = req.risk;
		wReq.actor = req.actor;
		wReq.nav = req.nav;
		wReq.graph = req.graph;
		wReq.cachedDistances = std::move(cachedDistances);
		wReq.danger = req.danger;
		wReq.riskRevision = req.riskRevision;

		wRes = playerBotRunAsyncWalkSearch(wReq, cancelled);
		absorbTiming(wRes);
		const uint64_t elapsedUs = std::chrono::duration_cast<std::chrono::microseconds>(
		    std::chrono::steady_clock::now() - t0).count();
		recordConnectionLog(kind, from, wRes.current, filtered, wRes, elapsedUs);
		return wRes;
	};

	// Phase 1: Walking leg from source to destinations.
	const auto walkStarted = std::chrono::steady_clock::now();
	PlayerBotAsyncWalkResult walkRes = runOneWalk(req.source, req.destinations, req.allowance, "walking");
	out.timing.walkingExpandedNodes += walkRes.expanded;
	out.timing.walkingTime += std::chrono::steady_clock::now() - walkStarted;
	out.walking.metrics.result = walkRes.result;
	out.walking.metrics.sealedByBlockers = walkRes.sealedByBlockers;
	out.walking.metrics.expandedNodes = walkRes.expanded;
	out.walking.metrics.movementCost = walkRes.summary.movementCost;
	out.walking.metrics.transientRiskRejected = walkRes.summary.transientRiskRejected;
	out.walking.metrics.dangerCost = walkRes.summary.dangerCost;
	out.walking.metrics.maximumHealthLossPerSecond = walkRes.summary.maximumHealthLossPerSecond;
	out.walking.metrics.estimatedTravelSeconds = walkRes.seconds;
	out.walking.steps = std::move(walkRes.steps);
	out.walking.metrics.steps = out.walking.steps.size();
	if (walkRes.result == PlayerBotNavigationResult::Reached) {
		out.walking.metrics.waypoint = out.walking.steps.empty() ? req.source : out.walking.steps.back().expectedPosition;
		++out.timing.walkingReached;
	}

	if (cancelled && cancelled->load(std::memory_order_acquire)) return out;

	const bool allDestinationsBlocked = !req.destinations.empty() && !req.blockedKeys.empty() &&
	    std::all_of(req.destinations.begin(), req.destinations.end(), [&](const Position& g) {
		    return g != req.source && blockedContains(req.blockedKeys, g);
	    }) &&
	    std::none_of(req.offers.begin(), req.offers.end(), [&](const PlayerBotAsyncTravelOffer& offer) {
		    return std::find(req.destinations.begin(), req.destinations.end(), offer.destination) != req.destinations.end();
	    });
	if (allDestinationsBlocked) {
		return out;
	}

	const bool walkingSafe = out.walking.metrics.result == PlayerBotNavigationResult::Reached &&
	    playerBotNavigationRiskAccepts(req.risk, out.walking.metrics.dangerCost,
	                                   out.walking.metrics.maximumHealthLossPerSecond);
	if (req.preferSafeWalking && walkingSafe && !out.walking.steps.empty()) {
		return out;
	}
	if (req.walkingOnly || req.offers.empty()) return out;

	// Phase 2: Complete NPC transport graph search in-thread.
	const auto npcStarted = std::chrono::steady_clock::now();
	std::vector<Position> states;
	states.reserve(req.offers.size() + 1);
	states.push_back(req.source);
	std::unordered_map<uint64_t, size_t> stateIndices;
	stateIndices.reserve(req.offers.size() + 1);
	stateIndices.emplace(packPos(req.source), 0);
	std::unordered_map<uint32_t, size_t> connIndices;
	connIndices.reserve(req.offers.size());
	std::vector<size_t> connOfferIdx;
	std::vector<Position> providerPositions;
	std::vector<PlayerBotTransportSearch::Offer> graphOffers;
	graphOffers.reserve(req.offers.size());

	const auto rank = [&](const Position& p) {
		return double(std::max(Position::getDistanceX(p, req.destination), Position::getDistanceY(p, req.destination)));
	};
	for (size_t i = 0; i < req.offers.size(); ++i) {
		const auto& o = req.offers[i];
		auto [toIt, toIns] = stateIndices.emplace(packPos(o.destination), states.size());
		if (toIns) states.push_back(o.destination);
		auto [cIt, cIns] = connIndices.emplace(o.npcId, connOfferIdx.size());
		if (cIns) {
			connOfferIdx.push_back(i);
			providerPositions.push_back(o.npcPosition);
		}
		graphOffers.push_back({cIt->second, toIt->second, o.fare, rank(o.destination)});
	}
	std::optional<PlayerBotTransportSearch::Label> incumbent;
	if (walkingSafe) {
		incumbent.emplace();
		incumbent->cost = playerBotTransportRouteCost(
		    out.walking.metrics.estimatedTravelSeconds, out.walking.metrics.fare,
		    out.walking.metrics.dangerCost, req.sellEconomy);
		incumbent->seconds = out.walking.metrics.estimatedTravelSeconds;
		incumbent->danger = out.walking.metrics.dangerCost;
		incumbent->peak = out.walking.metrics.maximumHealthLossPerSecond;
	}
	std::vector<double> stateRanks;
	stateRanks.reserve(states.size());
	for (const Position& st : states) stateRanks.push_back(rank(st));

	PlayerBotTransportSearch transport(
	    states.size(), std::move(graphOffers), req.money, incumbent,
	    std::move(stateRanks), states, std::move(providerPositions), req.sellEconomy, req.risk);

	FlatDangerMemo endpointDangerMemo;
	auto dangerAtPos = [&](const Position& p) -> double {
		const uint64_t k = packPos(p);
		double cached = 0.0;
		if (endpointDangerMemo.find(k, cached)) return cached;
		double d = req.danger.staticDangerAt(nav, p, &out.watched);
		if (hasDynamic) {
			const double td = req.danger.transientDangerAt(p);
			if (td > d) d = td;
		}
		endpointDangerMemo.insert(k, d);
		return d;
	};

	auto query = [&](size_t state, size_t connection, bool /*detailed*/) -> std::optional<PlayerBotTransportSegment> {
		const bool final = (connection == SIZE_MAX);
		const Position from = states[state];
		const bool needPath = (state == 0 && !final);
		std::vector<Position> targets = final ? req.destinations : req.offers[connOfferIdx[connection]].approachTiles;
		if (targets.empty()) return PlayerBotTransportSegment{};

		const auto peak = playerBotNavigationRejectedEndpointPeak(
		    from, PlayerBotNavigationGoal::anyOf(targets), req.risk.maximumHealthLossPerSecond, dangerAtPos);
		if (peak) {
			++out.timing.riskRejects;
			const char* kind = final ? "transport_destination" : "npc_approach";
			if (req.collectConnectionLogs &&
			    trivialConnections.emplace(std::string("endpoint_peak_danger:") + kind).second) {
				PlayerBotAsyncTravelConnectionLog log;
				log.kind = kind;
				log.from = from;
				log.result = PlayerBotNavigationResult::RiskRejected;
				log.fallbackReason = "endpoint_peak_danger";
				log.endpointPeakRejected = true;
				log.endpointMinimumPeak = *peak;
				log.requestedTargets.assign(targets.begin(), targets.begin() + std::min<size_t>(targets.size(), 8));
				out.loggedConnections.push_back(std::move(log));
			}
			return PlayerBotTransportSegment{PlayerBotNavigationResult::RiskRejected, 0, 0, 0, *peak};
		}

		targets.erase(std::remove_if(targets.begin(), targets.end(), [&](const Position& t) {
			return t != from && !playerBotNavigationPeakAccepts(req.risk.maximumHealthLossPerSecond, dangerAtPos(t));
		}), targets.end());
		if (targets.empty()) {
			return PlayerBotTransportSegment{PlayerBotNavigationResult::RiskRejected};
		}

		// Exact admissible lower-bound pruning against incumbent / paid incumbents:
		// PlayerBotShortcutHeuristic accounts for every map portal/teleport/stair,
		// so its movement lower bound * min cost-per-unit can never exceed any
		// real walk cost. Rejects far-away mainland captains in ~30ns.
		const double maxSegCost = transport.activeMaxSegmentCost();
		if (std::isfinite(maxSegCost)) {
			if (maxSegCost <= 0.0) {
				PlayerBotTransportSegment rej;
				rej.result = PlayerBotNavigationResult::NodeLimit;
				rej.boundRejected = true;
				return rej;
			}
			const auto segHeuristic = sharedWorkerHeuristic(
			    graph, targets, /*findExistingOnly=*/ final);
			if (segHeuristic) {
				const uint32_t minUnits = segHeuristic->estimate(from);
				// Price it on the fastest ordinary ground, not the tile the bot stands on.
				constexpr uint32_t fastestGroundSpeed = 70;
				const double minCost = playerBotLocalRouteCostLowerBound(
				    minUnits, playerBotHuntStepMilliseconds(fastestGroundSpeed, req.actor.stepSpeed, false, false),
				    playerBotHuntStepMilliseconds(fastestGroundSpeed, req.actor.stepSpeed, true, false), req.sellEconomy);
				if (minCost >= maxSegCost) {
					PlayerBotTransportSegment rej;
					rej.result = PlayerBotNavigationResult::NodeLimit;
					rej.boundRejected = true;
					return rej;
				}
			}
		}

		if (out.npcNodes >= req.allowance) {
			return PlayerBotTransportSegment{PlayerBotNavigationResult::NodeLimit};
		}
		const uint64_t connAllowance = std::min<uint64_t>(req.maxConnectionNodes, req.allowance - out.npcNodes);
		PlayerBotAsyncWalkResult segRes = runOneWalk(
		    from, targets, connAllowance, final ? "transport_destination" : "npc_approach");
		out.npcNodes += segRes.expanded;
		PlayerBotTransportSegment seg{segRes.result, segRes.seconds, static_cast<uint32_t>(segRes.steps.size()),
		                              segRes.summary.dangerCost, segRes.summary.maximumHealthLossPerSecond};
		if (needPath && segRes.result == PlayerBotNavigationResult::Reached) {
			seg.path = std::move(segRes.steps);
		}
		return seg;
	};

	while (!transport.advance(query)) {
		if (cancelled && cancelled->load(std::memory_order_acquire)) {
			out.transportIncomplete = true;
			return out;
		}
	}

	const auto& c = transport.counters;
	out.timing.connectionCacheHits += c.cacheHits;
	out.timing.boundRejects += c.boundRejects;
	out.timing.riskRejects += c.riskRejects;
	out.timing.coarseConnections += c.coarseQueries;
	out.timing.localConnections += c.localQueries;
	out.timing.unknownConnections += c.unknown;
	out.timing.graphLabels += c.labels;
	out.timing.npcTime += std::chrono::steady_clock::now() - npcStarted;
	out.transportIncomplete = transport.incomplete;
	if (const auto& paid = transport.bestPaid) {
		++out.timing.npcReturned;
		++out.timing.npcReached;
		out.timing.npcReturnedExpandedNodes += out.npcNodes;
		out.hasPaid = true;
		out.paidFirstOfferIndex = paid->firstOffer;
		out.paidSeconds = paid->seconds;
		out.paidSteps = paid->steps;
		out.paidFare = paid->fare;
		out.paidDanger = paid->danger;
		out.paidPeak = paid->peak;
		if (const PlayerBotTransportSegment* firstLeg = transport.firstLeg(*paid)) {
			out.paidFirstLegSteps = firstLeg->path;
			out.paidFirstLegDanger = firstLeg->danger;
			out.paidFirstLegPeak = firstLeg->peak;
		}
	}
	return out;
}

bool playerBotCheckCoarseDisconnected(
    const PlayerBotTopologyGraph& graph,
    const PlayerBotNavSnapshot& nav,
    const Position& source,
    const std::vector<Position>& goals,
    const PlayerBotNavActorSnapshot& actor,
    std::shared_ptr<const PlayerBotTopologyDistances>& outDistances,
    PlayerBotRouteChanges::TileSet* outWatched)
{
	if (!graph.walkNode(source)) return false;
	auto distances = std::make_shared<const PlayerBotTopologyDistances>(PlayerBotTopology::distancesFromGraph(
	    graph, nav, source, actor.canUseRope, actor.canUseShovel, actor.level, nullptr,
	    actor.canUseShovel ? nullptr : outWatched));
	outDistances = distances;
	const auto coarse = playerBotHuntCoarseVerdict(source, goals,
	    [&](Position p) { return graph.walkNode(p).has_value(); },
	    [&](Position p) { return PlayerBotTopology::distanceToGraph(graph, *distances, p).has_value(); });
	return coarse == PlayerBotHuntCoarseVerdict::Disconnected;
}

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
    Position* closestPosition,
    PlayerBotNavigationCostSummary* costSummary,
    bool sameFloorOnly,
    PlayerBotRouteChanges::TileSet* watched,
    const PlayerBotTopologyGraph* graph)
{
	steps.clear();
	expandedNodes = 0;
	if (closestPosition) *closestPosition = start;
	if (costSummary) *costSummary = {};

	if (goal.reached(start)) {
		return PlayerBotNavigationResult::Reached;
	}
	if (goal.type == PlayerBotNavigationGoalType::Exact && !blockedKeys.empty() &&
	    blockedContains(blockedKeys, goal.position)) {
		return PlayerBotNavigationResult::Unreachable;
	}

	// Wrap non-owning nav pointer in a no-op shared_ptr for runSnapshotAStar.
	PlayerBotAsyncWalkRequest req;
	req.source = start;
	req.allowance = maximumExpandedNodes;
	req.risk = risk;
	req.actor = actor;
	req.nav = std::shared_ptr<const PlayerBotNavSnapshot>(&nav, [](const PlayerBotNavSnapshot*) {});
	req.danger = danger;
	req.blockedKeys = blockedKeys;

	const bool zeroRisk = risk.requiresZeroRisk();
	const bool capped = !sameFloorOnly && danger.enabled && !zeroRisk;
	const double capPeak = capped ? playerBotNavigationPlannedPeakLimit(risk) :
	                                (zeroRisk ? 0.0 : std::numeric_limits<double>::infinity());
	const bool hasBlocked = !blockedKeys.empty();

	if (hasBlocked && graph && goal.type != PlayerBotNavigationGoalType::WithinRange) {
		std::vector<Position> targets = goal.type == PlayerBotNavigationGoalType::Exact ?
		    std::vector<Position>{goal.position} : goal.positions;
		targets.erase(std::remove_if(targets.begin(), targets.end(), [&](const Position& p) {
			return blockedContains(blockedKeys, p);
		}), targets.end());
		if (goalsSealedByBlockers(nav, *graph, start, targets, blockedKeys, watched)) {
			return PlayerBotNavigationResult::NodeLimit; // See "sealed_goal" above.
		}
	}

	auto finishLocal = [&](PlayerBotNavigationResult finalRes, const Position& closest,
	                       const PlayerBotNavigationCostSummary& summary) -> PlayerBotNavigationResult {
		if (closestPosition) *closestPosition = closest;
		if (costSummary) *costSummary = summary;
		return finalRes;
	};

	auto goalHasSameFloorTarget = [&]() -> bool {
		if (goal.type == PlayerBotNavigationGoalType::Exact) return goal.position.z == start.z;
		if (goal.type == PlayerBotNavigationGoalType::WithinRange) {
			return Position::getDistanceZ(start, goal.position) <= goal.rangeZ;
		}
		for (const Position& p : goal.positions) {
			if (p.z == start.z) return true;
		}
		return false;
	};

	FlatDangerMemo dangerMemo;
	// Fast path: when a target is on the same floor, try Manhattan-guided
	// ordinary+door A* first (expands 10-50x fewer nodes than unguided search).
	if (maximumExpandedNodes > 0 && (sameFloorOnly || goalHasSameFloorTarget())) {
		const uint64_t fastAllowance = sameFloorOnly ? maximumExpandedNodes :
		                               std::min<uint64_t>(maximumExpandedNodes, 15000);
		PlayerBotPathSearch fastSearch(start, goal, fastAllowance, true);
		if (capped) fastSearch.maximumPeakDanger = capPeak;
		const PlayerBotNavigationResult fastResult = runSnapshotAStar(
		    req, fastSearch, nullptr, nullptr, dangerMemo, watched, nullptr, sameFloorOnly);
		expandedNodes += fastSearch.expanded;
		if (fastResult == PlayerBotNavigationResult::Reached &&
		    (sameFloorOnly || !capped ||
		     playerBotNavigationRiskAccepts(risk, fastSearch.summary.dangerCost,
		                                    fastSearch.summary.maximumHealthLossPerSecond))) {
			steps = std::move(fastSearch.steps);
			return finishLocal(fastResult, fastSearch.closest, fastSearch.summary);
		}
		// A rejection under the planning cap is not final: the weighted search below
		// may still accept the goal at the full risk limit.
		if (fastResult == PlayerBotNavigationResult::RiskRejected && !capped) {
			return finishLocal(fastResult, fastSearch.closest, fastSearch.summary);
		}
		if (expandedNodes >= maximumExpandedNodes) {
			// This pass ignores stairs and ladders, so running out here proves nothing.
			return finishLocal(sameFloorOnly ? fastResult : PlayerBotNavigationResult::NodeLimit,
			                   fastSearch.closest, fastSearch.summary);
		}
	}

	const uint64_t remaining = maximumExpandedNodes > expandedNodes ? maximumExpandedNodes - expandedNodes : 0;
	if (remaining == 0) {
		return PlayerBotNavigationResult::NodeLimit;
	}

	// Reuse a shortcut heuristic a worker already built; building one is too slow
	// for the dispatcher.
	std::shared_ptr<const PlayerBotShortcutHeuristic> multiFloorHeuristic;
	if (!sameFloorOnly && graph &&
	    (goal.type == PlayerBotNavigationGoalType::Exact || goal.type == PlayerBotNavigationGoalType::AnyOf)) {
		std::vector<Position> targets = goal.type == PlayerBotNavigationGoalType::Exact ?
		    std::vector<Position>{goal.position} : goal.positions;
		if (!targets.empty()) {
			multiFloorHeuristic = sharedWorkerHeuristic(*graph, targets, /*findExistingOnly=*/ true);
		}
	}

	auto runFull = [&](bool useCap, uint64_t budget, bool* outPrunedPeak = nullptr) -> PlayerBotPathSearch {
		PlayerBotPathSearch search(start, goal, budget);
		if (useCap) search.maximumPeakDanger = capPeak;
		runSnapshotAStar(req, search, multiFloorHeuristic.get(), nullptr, dangerMemo, watched, nullptr,
		                 sameFloorOnly, outPrunedPeak);
		return search;
	};

	if (capped) {
		bool prunedPeak = false;
		PlayerBotPathSearch capSearch = runFull(true, remaining, &prunedPeak);
		expandedNodes += capSearch.expanded;
		if (capSearch.result && *capSearch.result == PlayerBotNavigationResult::Reached) {
			steps = std::move(capSearch.steps);
			return finishLocal(PlayerBotNavigationResult::Reached, capSearch.closest, capSearch.summary);
		}
		// If capSearch never pruned any tile for exceeding capPeak, an uncapped
		// search over the exact same graph cannot succeed where capSearch failed.
		if (!prunedPeak && capSearch.result &&
		    (*capSearch.result == PlayerBotNavigationResult::Unreachable ||
		     *capSearch.result == PlayerBotNavigationResult::NodeLimit)) {
			return finishLocal(*capSearch.result, capSearch.closest, capSearch.summary);
		}
		// Match PlayerBotNavigator::planFrom: if peak-capped search fails, fall back
		// to uncapped weighted search with full allowance to preserve reachability.
		PlayerBotPathSearch weighted = runFull(false, maximumExpandedNodes);
		expandedNodes += weighted.expanded;
		const PlayerBotNavigationResult wRes = weighted.result ? *weighted.result : PlayerBotNavigationResult::NodeLimit;
		if (wRes == PlayerBotNavigationResult::Reached) {
			steps = std::move(weighted.steps);
		}
		return finishLocal(wRes, weighted.closest, weighted.summary);
	}

	PlayerBotPathSearch search = runFull(false, remaining);
	expandedNodes += search.expanded;
	const PlayerBotNavigationResult fRes = search.result ? *search.result : PlayerBotNavigationResult::NodeLimit;
	if (fRes == PlayerBotNavigationResult::Reached) {
		steps = std::move(search.steps);
	}
	return finishLocal(fRes, search.closest, search.summary);
}

} // namespace playerbot
