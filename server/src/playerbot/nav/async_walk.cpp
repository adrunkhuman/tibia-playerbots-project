#include "otpch.h"

#include "playerbot/nav/async_walk.h"
#include "playerbot/hunt/coarse_policy.h"
#include "playerbot/hunt/trip_timing.h"
#include "playerbot/nav/path_search.h"
#include "playerbot/nav/route_corridor.h"
#include "playerbot/nav/shortcut_heuristic.h"
#include "playerbot/nav/travel_safety.h"
#include "tools.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <mutex>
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

	bool blockedContains(const std::vector<uint64_t>& keys, const Position& p) {
		if (keys.empty()) return false;
		const uint64_t k = packPos(p);
		if (keys.size() <= 16) {
			for (uint64_t v : keys) if (v == k) return true;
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

	uint32_t dangerCostFor(const PlayerBotNavigationRiskProfile& risk, double healthLossPerSecond, uint32_t exposureMs) {
		if (risk.healthLossCost <= 0) return 0;
		const double expected = std::max(0.0, healthLossPerSecond) * exposureMs / 1000.0;
		return static_cast<uint32_t>(std::min<double>(UINT32_MAX, std::ceil(expected * risk.healthLossCost)));
	}

	// Local A* search over immutable PlayerBotNavSnapshot (no g_game/Map access).
	PlayerBotNavigationResult runSnapshotAStar(
	    const PlayerBotAsyncWalkRequest& req, PlayerBotPathSearch& search,
	    const PlayerBotShortcutHeuristic* heuristic, const PlayerBotRouteCorridor* corridor,
	    std::unordered_map<uint64_t, double>& dangerMemo,
	    PlayerBotRouteChanges::TileSet& watched,
	    const std::atomic<bool>* cancelled)
	{
		const PlayerBotNavSnapshot& nav = *req.nav;
		const PlayerBotNavActorSnapshot& actor = req.actor;
		const auto& graph = *req.graph;
		const auto& blocked = req.blockedKeys;
		const bool hasBlocked = !blocked.empty();
		const bool hasDynamic = req.danger.dynamicField && !req.danger.dynamicField->empty();

		search.constrain(req.risk);
		auto sampleDanger = [&](const Position& pos) -> double {
			const uint64_t k = packPos(pos);
			auto it = dangerMemo.find(k);
			if (it != dangerMemo.end()) return it->second;
			const double d = req.danger.totalDangerAt(nav, pos, &watched);
			dangerMemo.emplace(k, d);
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
				if (corridor && !corridor->contains(graph.walkNode(to))) return;
				if (hasDynamic &&
				    search.rejectTransientArc(req.danger.transientDangerAt(to), req.risk.maximumHealthLossPerSecond)) {
					return;
				}
				const double peak = sampleDanger(to);
				arcs.push_back({step, movementCost, dangerCostFor(req.risk, peak, exposureMs), peak});
			};

			const PlayerBotNavTile* fromTile = nav.tile(position, &watched);
			if (!fromTile) return arcs;
			for (Direction direction : asyncDirections) {
				const Position target = getNextPosition(direction, position);
				const PlayerBotNavTileExtra* targetExtra = nullptr;
				const PlayerBotNavTile* targetTile = nav.tile(target, &watched, &targetExtra);

				PlayerBotWalkTransition tr;
				const PlayerBotNavTile* entryTile = nullptr;
				const PlayerBotNavTileExtra* entryExtra = nullptr;
				bool walkOk = nav.resolveWalkTransition(position, fromTile, direction, targetTile, targetExtra, tr,
				                                        false, false, false, &entryTile, &entryExtra, &watched);
				if (walkOk && hasBlocked && (blockedContains(blocked, tr.target) || blockedContains(blocked, tr.destination))) {
					walkOk = false;
				}
				if (walkOk && tr.entry.z != position.z) {
					PlayerBotWalkTransition fixedTr;
					if (!nav.resolveWalkTransition(position, fromTile, direction, targetTile, targetExtra, fixedTr,
					                               true, false, false, nullptr, nullptr, &watched) ||
					    fixedTr.entry != tr.entry || fixedTr.destination != tr.destination) {
						walkOk = false;
					}
				}
				if (walkOk && nav.canOccupy(actor, entryTile, entryExtra, tr.ignoreBlockItem)) {
					const Position next = tr.destination;
					if (!search.ordinaryOnly || next == target) {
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
					if ((hasBlocked && (blockedContains(blocked, target) || blockedContains(blocked, expected))) ||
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
					if (!nav.validateStep(actor, position, step, blocked, &watched)) return;
					addCandidate(expected, asyncTransitionCost, 1000, step);
				};

				if (!search.ordinaryOnly && targetExtra) {
					if (actor.canUseRope && targetExtra->ropeItemId != 0) {
						Position expected;
						if (nav.moveUpstairsDestination(target, expected, &watched)) {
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
						if (nav.moveUpstairsDestination(target, expected, &watched)) {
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

	std::shared_ptr<const PlayerBotShortcutHeuristic> sharedWorkerHeuristic(
	    const PlayerBotTopologyGraph& graph, const std::vector<Position>& goals)
	{
		struct Entry {
			uint64_t generation = 0;
			uint64_t shortcutRevision = 0;
			std::vector<Position> goals;
			std::shared_ptr<const PlayerBotShortcutHeuristic> potential;
		};
		static std::mutex cacheMutex;
		static std::vector<Entry> cache;

		std::vector<Position> canonical = goals;
		std::sort(canonical.begin(), canonical.end());
		canonical.erase(std::unique(canonical.begin(), canonical.end()), canonical.end());

		{
			std::lock_guard<std::mutex> lock(cacheMutex);
			for (size_t i = 0; i < cache.size(); ++i) {
				if (cache[i].generation == graph.generation &&
				    cache[i].shortcutRevision == graph.shortcutRevision &&
				    cache[i].goals == canonical) {
					auto hit = cache[i].potential;
					if (i != 0) std::swap(cache[0], cache[i]);
					return hit;
				}
			}
		}

		auto computed = std::make_shared<const PlayerBotShortcutHeuristic>(
		    canonical, graph.shortcuts, graph.minimumPosition, graph.maximumPosition);

		{
			std::lock_guard<std::mutex> lock(cacheMutex);
			constexpr size_t maxEntries = 24;
			for (const auto& entry : cache) {
				if (entry.generation == graph.generation &&
				    entry.shortcutRevision == graph.shortcutRevision &&
				    entry.goals == canonical) {
					return entry.potential;
				}
			}
			if (cache.size() >= maxEntries) cache.pop_back();
			cache.insert(cache.begin(),
			    Entry{graph.generation, graph.shortcutRevision, std::move(canonical), computed});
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

	// Worker-local coarse endpoint danger memo (does not pollute watchedTiles).
	std::vector<double> endpointMemo;
	std::vector<uint8_t> endpointMemoValid;
	if (!graph.portalEndpoints.empty()) {
		endpointMemo.resize(graph.portalEndpoints.size(), 0.0);
		endpointMemoValid.resize(graph.portalEndpoints.size(), 0);
	}
	auto coarseEndpointDanger = [&](uint32_t endpointId, const Position& pos) -> double {
		if (endpointId < endpointMemoValid.size() && endpointMemoValid[endpointId]) {
			return endpointMemo[endpointId];
		}
		const double d = req.danger.totalDangerAt(nav, pos, nullptr);
		if (endpointId < endpointMemoValid.size()) {
			endpointMemo[endpointId] = d;
			endpointMemoValid[endpointId] = 1;
		}
		return d;
	};

	std::unordered_map<uint64_t, double> detailedDangerMemo;
	auto detailedDanger = [&](const Position& pos) -> double {
		const uint64_t k = packPos(pos);
		auto it = detailedDangerMemo.find(k);
		if (it != detailedDangerMemo.end()) return it->second;
		const double d = req.danger.totalDangerAt(nav, pos, &out.watchedTiles);
		detailedDangerMemo.emplace(k, d);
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

	std::optional<PlayerBotTopologyItinerary> itinerary;
	if (coarse == PlayerBotHuntCoarseVerdict::Reachable) {
		++out.topologyQueries;
		itinerary = PlayerBotTopology::routeToAnyGraph(
		    graph, nav, req.source, goals, req.blockedKeys,
		    req.actor.canUseRope, req.actor.canUseShovel, req.actor.level,
		    req.risk, req.topologyExposureMs, coarseEndpointDanger, detailedDanger,
		    &out.topologyExpandedNodes, nullptr, req.actor.canUseShovel ? nullptr : &out.watchedTiles);
	}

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
			    req, local, nullptr, nullptr, detailedDangerMemo, out.watchedTiles, cancelled);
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
			const std::set<std::pair<uint32_t, uint32_t>> excluded{
			    {itinerary->nodes[arc], itinerary->nodes[arc + 1]}};
			++out.topologyQueries;
			auto alternate = PlayerBotTopology::routeToAnyGraph(
			    graph, nav, req.source, goals, req.blockedKeys,
			    req.actor.canUseRope, req.actor.canUseShovel, req.actor.level,
			    req.risk, req.topologyExposureMs, coarseEndpointDanger, detailedDanger,
			    &out.topologyExpandedNodes, &excluded, req.actor.canUseShovel ? nullptr : &out.watchedTiles);
			if (alternate) {
				if (corridor) corridor->addSeeds(alternate->nodes);
				itinerary = std::move(alternate);
				refining = false;
				++out.alternateItineraries;
			}
		}
	}

	// Refinement: corridor A* (radii 0, 1, 3), then unrestricted A*.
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
			    req, local, &heuristic, &*corridor, detailedDangerMemo, out.watchedTiles, cancelled);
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
	PlayerBotPathSearch unrestricted(req.source, PlayerBotNavigationGoal::anyOf(goals), req.allowance - out.expanded);
	unrestricted.unbounded = true;
	unrestricted.maximumPeakDanger = req.risk.maximumHealthLossPerSecond;
	++out.localSearches;
	const PlayerBotNavigationResult finalState = runSnapshotAStar(
	    req, unrestricted, &heuristic, nullptr, detailedDangerMemo, out.watchedTiles, cancelled);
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

} // namespace playerbot
