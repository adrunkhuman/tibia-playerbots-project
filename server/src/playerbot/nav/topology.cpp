/** Shared static coarse topology for playerbot route planning. */
#include "otpch.h"

#include "playerbot/nav/topology.h"

#include "playerbot/nav/navigation.h"
#include "playerbot/nav/nav_snapshot.h"
#include "playerbot/nav/route_changes.h"
#include "playerbot/nav/topology_cache.h"

#include <cstring>

#include "housetile.h"
#include "item.h"
#include "map.h"
#include "teleport.h"
#include "tile.h"

#include <array>
#include <queue>
#include <unordered_set>

namespace playerbot {

namespace {
	constexpr uint16_t sectorSize = 32;
	constexpr uint32_t topologyEdgeMovementCost = sectorSize * 10;
	constexpr std::array<Direction, 8> directions = {
		DIRECTION_NORTH, DIRECTION_EAST, DIRECTION_SOUTH, DIRECTION_WEST,
		DIRECTION_SOUTHWEST, DIRECTION_SOUTHEAST, DIRECTION_NORTHWEST, DIRECTION_NORTHEAST,
	};

	Direction reverseDirection(Direction direction)
	{
		switch (direction) {
			case DIRECTION_NORTH: return DIRECTION_SOUTH;
			case DIRECTION_EAST: return DIRECTION_WEST;
			case DIRECTION_SOUTH: return DIRECTION_NORTH;
			case DIRECTION_WEST: return DIRECTION_EAST;
			case DIRECTION_SOUTHWEST: return DIRECTION_NORTHEAST;
			case DIRECTION_SOUTHEAST: return DIRECTION_NORTHWEST;
			case DIRECTION_NORTHWEST: return DIRECTION_SOUTHEAST;
			case DIRECTION_NORTHEAST: return DIRECTION_SOUTHWEST;
			default: return DIRECTION_NONE;
		}
	}
	constexpr std::array<uint16_t, 3> ladderIds = {1386, 3678, 5543};
	constexpr std::array<uint16_t, 1> downUseIds = {430};
	constexpr std::array<uint16_t, 4> ropeSpotIds = {384, 418, 8278, 8592};

	template<typename T, size_t N>
	bool contains(const std::array<T, N>& values, T value)
	{
		return std::find(values.begin(), values.end(), value) != values.end();
	}

	uint64_t positionKey(const Position& position)
	{
		return (static_cast<uint64_t>(position.z) << 32) |
		       (static_cast<uint64_t>(position.x) << 16) | position.y;
	}

	struct TopologyBlockedLookup {
		std::vector<uint64_t> keys;

		explicit TopologyBlockedLookup(const std::set<Position>& positions) {
			if (positions.empty()) return;
			keys.reserve(positions.size());
			for (const Position& p : positions) keys.push_back(positionKey(p));
			if (keys.size() > 16) std::sort(keys.begin(), keys.end());
		}

		bool empty() const { return keys.empty(); }

		bool contains(const Position& p) const {
			if (keys.empty()) return false;
			const uint64_t k = positionKey(p);
			if (keys.size() <= 16) {
				for (uint64_t v : keys) {
					if (v == k) return true;
				}
				return false;
			}
			return std::binary_search(keys.begin(), keys.end(), k);
		}
	};

	uint64_t sectorKey(const Position& position)
	{
		return (static_cast<uint64_t>(position.z) << 32) |
		       (static_cast<uint64_t>(position.x / sectorSize) << 16) | position.y / sectorSize;
	}

	const Item* staticDoor(const Tile& tile)
	{
		const TileItemVector* items = tile.getItemList();
		if (!items) return nullptr;
		const auto door = std::find_if(items->begin(), items->end(), [](const Item* item) {
			return item && playerBotIsTraversableDoor(*item);
		});
		return door == items->end() ? nullptr : *door;
	}

	uint32_t doorMinimumLevel(const Item& door)
	{
		return playerBotPassageMinimumLevel(door).value_or(std::numeric_limits<uint32_t>::max());
	}

	bool isStaticWalkTile(const Tile& tile)
	{
		if (!tile.getGround() || tile.hasFlag(TILESTATE_TELEPORT) || dynamic_cast<const HouseTile*>(&tile)) return false;
		// Height moves can ignore movable blocking items. A known shovel hole
		// can also be walked across while closed, even if its open state blocks.
		return !tile.hasFlag(TILESTATE_IMMOVABLEBLOCKSOLID) || staticDoor(tile) ||
		       playerBotShovelPassageItem(tile);
	}

	std::optional<PlayerBotWalkTransition> alternateWalk(const Map& map, Position from, Direction direction,
	                                                     const PlayerBotWalkTransition& transition)
	{
		if (transition.entry != transition.target) {
			// Blocking the height landing restores the move into the original
			// neighbor, which may itself redirect through a teleport or stair.
			PlayerBotWalkTransition withoutHeight;
			if (playerBotResolveWalkTransition(from, direction, withoutHeight, true, true, true))
				return withoutHeight;
			return std::nullopt;
		}
		if (transition.destination == transition.entry) return std::nullopt;
		const Tile* tile = map.getTile(transition.entry);
		const Item* item = tile ? playerBotShovelPassageItem(*tile) : nullptr;
		const auto passage = item ? playerBotShovelPassage(item->getID()) : std::nullopt;
		if (!passage || item->getID() != passage->openItemId || !isStaticWalkTile(*tile)) return std::nullopt;
		// The currently open hole can later close, allowing a walk across it.
		PlayerBotWalkTransition closed = transition;
		closed.destination = closed.entry;
		return closed;
	}

	bool canTraversePortal(const Map* map, const PlayerBotTopologyPortal& portal,
	                       bool canUseRope, bool canUseShovel)
	{
		if (portal.action == PlayerBotTopologyPortalAction::UseRope) return canUseRope;
		if (portal.action != PlayerBotTopologyPortalAction::UseShovel) return true;
		const Tile* tile = map ? map->getTile(portal.target) : nullptr;
		const Item* passage = tile ? playerBotShovelPassageItem(*tile, portal.itemId) : nullptr;
		return passage && playerBotResolveShovelPassageAction(
		    portal.itemId, passage->getID(), canUseShovel).has_value();
	}
}

PlayerBotTopology& PlayerBotTopology::instance()
{
	static PlayerBotTopology topology;
	return topology;
}

PlayerBotTopology::~PlayerBotTopology()
{
	// Static teardown can destroy this singleton before Actions, whose destructor
	// still publishes route invalidations.
	PlayerBotRouteChanges::setGeometryObserver(nullptr);
}

void PlayerBotTopology::invalidate()
{
	++topologyGeneration;
	shortcutIndex.invalidate();
	liveMap = nullptr;
	graph_ = std::make_shared<PlayerBotTopologyGraph>();
	graph_->generation = topologyGeneration;
	nodeComponents.clear();
	componentEdges.clear();
	reverseComponentEdges.clear();
	shovelTiles_.clear();
	shovelLiveItemId_.clear();
	shovelEpoch_ = std::numeric_limits<uint64_t>::max();
	shovelRevision_ = 0;
	++shovelVersion_;
	routeCache_.clear();
	reachabilityCache.clear();
	reverseReachabilityCache.clear();
	distancesCache.clear();
	heuristicToCache.clear();
	topologyPortals.clear();
	components = 0;
}

void PlayerBotTopology::syncShovelCache() const
{
	if (!liveMap || shovelTiles_.empty()) return;
	if (shovelEpoch_ == PlayerBotRouteChanges::currentEpoch() &&
	    shovelRevision_ == PlayerBotRouteChanges::currentRevision()) {
		return;
	}
	bool changed = false;
	const bool incremental = PlayerBotRouteChanges::forEachChangeSince(
	    shovelEpoch_, shovelRevision_, [this, &changed](uint64_t tileKey) {
		    if (!shovelTiles_.count(tileKey)) return;
		    changed = true;
		    const Position pos(static_cast<uint16_t>(tileKey >> 16), static_cast<uint16_t>(tileKey),
		                       static_cast<uint8_t>(tileKey >> 32));
		    PlayerBotRouteChanges::IgnoreReads ignore;
		    const Tile* t = liveMap->getTile(pos);
		    const Item* passage = t ? playerBotShovelPassageItem(*t) : nullptr;
		    shovelLiveItemId_[tileKey] = passage ? passage->getID() : 0;
	    });
	if (!incremental) {
		changed = true;
		PlayerBotRouteChanges::IgnoreReads ignore;
		shovelTiles_.forEach([this](uint64_t tileKey) {
			const Position pos(static_cast<uint16_t>(tileKey >> 16), static_cast<uint16_t>(tileKey),
			                   static_cast<uint8_t>(tileKey >> 32));
			const Tile* t = liveMap->getTile(pos);
			const Item* passage = t ? playerBotShovelPassageItem(*t) : nullptr;
			shovelLiveItemId_[tileKey] = passage ? passage->getID() : 0;
		});
	}
	if (changed) {
		++shovelVersion_;
		routeCache_.clear();
	}
}

void PlayerBotTopology::buildPortalEndpointIndex()
{
	auto& edges = graph_->edges;
	auto& portalEndpoints = graph_->portalEndpoints;
	auto& edgeEndpoints = graph_->edgeEndpoints;
	auto& portalTiles = graph_->portalTiles;
	portalEndpoints.clear();
	portalTiles.clear();
	shovelTiles_.clear();
	shovelLiveItemId_.clear();
	edgeEndpoints.assign(edges.size(), {});
	std::unordered_map<uint64_t, uint32_t> endpointIds;
	endpointIds.reserve(topologyPortals.size() * 2);
	auto idFor = [&portalEndpoints, &endpointIds](const Position& position) -> uint32_t {
		const uint64_t key = positionKey(position);
		const auto [it, inserted] = endpointIds.emplace(key, static_cast<uint32_t>(portalEndpoints.size()));
		if (inserted) portalEndpoints.push_back(position);
		return it->second;
	};
	for (size_t node = 0; node < edges.size(); ++node) {
		const auto& outgoing = edges[node];
		auto& ids = edgeEndpoints[node];
		ids.reserve(outgoing.size());
		for (const Edge& edge : outgoing) {
			ids.push_back({idFor(edge.portal.approach), idFor(edge.portal.destination)});
			portalTiles.insert(positionKey(edge.portal.approach));
			portalTiles.insert(positionKey(edge.portal.target));
			portalTiles.insert(positionKey(edge.portal.destination));
			if (edge.portal.action == PlayerBotTopologyPortalAction::UseShovel) {
				shovelTiles_.insert(positionKey(edge.portal.target));
			}
		}
	}
	shovelEpoch_ = std::numeric_limits<uint64_t>::max();
	shovelRevision_ = 0;
	syncShovelCache();
}

void PlayerBotTopology::build(const Map& map)
{
	invalidate();
	liveMap = &map;
	PlayerBotRouteChanges::setGeometryObserver([](Position position, bool all) {
		auto& index = PlayerBotTopology::instance().shortcutIndex;
		if (all) index.invalidate();
		else index.changed(position);
	});
	auto& minimumPosition = graph_->minimumPosition;
	auto& maximumPosition = graph_->maximumPosition;
	auto& walkNodes = graph_->walkNodes;
	auto& edges = graph_->edges;
	graph_->generation = topologyGeneration;
	minimumPosition = Position(UINT16_MAX, UINT16_MAX, 0);
	maximumPosition = Position(0, 0, 0);
	size_t walkableTiles = 0;
	map.forEachTile([&minimumPosition, &maximumPosition, &walkableTiles](const Tile& tile) {
		const Position& p = tile.getPosition();
		minimumPosition.x = std::min(minimumPosition.x, p.x);
		minimumPosition.y = std::min(minimumPosition.y, p.y);
		maximumPosition.x = std::max(maximumPosition.x, p.x);
		maximumPosition.y = std::max(maximumPosition.y, p.y);
		if (isStaticWalkTile(tile)) ++walkableTiles;
	});
	std::unordered_set<uint64_t> redirectedDestinations;
	map.forEachTile([&map, &redirectedDestinations](const Tile& tile) {
		if (!isStaticWalkTile(tile)) return;
		for (Direction direction : directions) {
			PlayerBotWalkTransition transition;
			if (!playerBotResolveWalkTransition(tile.getPosition(), direction, transition, true, true)) continue;
			if (transition.destination != transition.entry && map.getTile(transition.destination))
				redirectedDestinations.insert(positionKey(transition.destination));
			const auto alternate = alternateWalk(map, tile.getPosition(), direction, transition);
			if (alternate && alternate->destination != alternate->entry && map.getTile(alternate->destination))
				redirectedDestinations.insert(positionKey(alternate->destination));
		}
	});
	walkNodes.reserve(walkableTiles + redirectedDestinations.size());
	std::vector<uint32_t> parents;
	std::vector<uint8_t> ranks;
	parents.reserve(walkableTiles + redirectedDestinations.size());
	ranks.reserve(walkableTiles + redirectedDestinations.size());
	map.forEachTile([&walkNodes, &redirectedDestinations, &parents, &ranks](const Tile& tile) {
		if (!isStaticWalkTile(tile) &&
		    redirectedDestinations.find(positionKey(tile.getPosition())) == redirectedDestinations.end()) return;
		const uint32_t index = static_cast<uint32_t>(parents.size());
		walkNodes.emplace(positionKey(tile.getPosition()), index);
		parents.push_back(index);
		ranks.push_back(0);
	});

	auto findRoot = [&parents](uint32_t node) {
		uint32_t root = node;
		while (parents[root] != root) root = parents[root];
		while (parents[node] != node) {
			const uint32_t parent = parents[node];
			parents[node] = root;
			node = parent;
		}
		return root;
	};
	auto join = [&parents, &ranks, &findRoot](uint32_t left, uint32_t right) {
		left = findRoot(left);
		right = findRoot(right);
		if (left == right) return;
		if (ranks[left] < ranks[right]) std::swap(left, right);
		parents[right] = left;
		if (ranks[left] == ranks[right]) ++ranks[left];
	};
	map.forEachTile([&walkNodes, &map, &join](const Tile& tile) {
		if (!isStaticWalkTile(tile)) return;
		if (staticDoor(tile)) return;
		const Position& position = tile.getPosition();
		const auto current = walkNodes.find(positionKey(position));
		if (current == walkNodes.end()) return;
		for (int32_t xOffset = -1; xOffset <= 1; ++xOffset) {
			for (int32_t yOffset = -1; yOffset <= 0; ++yOffset) {
				if ((xOffset == 0 && yOffset == 0) || (yOffset == 0 && xOffset >= 0)) continue;
				const int32_t x = static_cast<int32_t>(position.x) + xOffset;
				const int32_t y = static_cast<int32_t>(position.y) + yOffset;
				if (x < 0 || y < 0 || x > std::numeric_limits<uint16_t>::max() ||
				    y > std::numeric_limits<uint16_t>::max()) continue;
				const Position neighbor(static_cast<uint16_t>(x), static_cast<uint16_t>(y), position.z);
				if (sectorKey(position) != sectorKey(neighbor)) continue;
				const Tile* neighborTile = map.getTile(neighbor);
				if (!neighborTile || !isStaticWalkTile(*neighborTile) || staticDoor(*neighborTile)) continue;
				const auto entry = walkNodes.find(positionKey(neighbor));
				if (entry == walkNodes.end()) continue;
				const Direction direction = getDirectionTo(position, neighbor);
				PlayerBotWalkTransition forward, reverse;
				if (!playerBotResolveWalkTransition(position, direction, forward, true, true) ||
				    !playerBotResolveWalkTransition(neighbor, reverseDirection(direction), reverse, true, true)) continue;
				const auto forwardAlternate = alternateWalk(map, position, direction, forward);
				const auto reverseAlternate = alternateWalk(map, neighbor, reverseDirection(direction), reverse);
				if ((forward.destination == neighbor || (forwardAlternate && forwardAlternate->destination == neighbor)) &&
				    (reverse.destination == position || (reverseAlternate && reverseAlternate->destination == position)))
					join(current->second, entry->second);
			}
		}
	});

	std::unordered_map<uint32_t, uint32_t> nodeIds;
	nodeIds.reserve(walkNodes.size() / 16);
	uint32_t nodeCount = 0;
	for (auto& [key, node] : walkNodes) {
		(void)key;
		const uint32_t root = findRoot(node);
		auto [entry, inserted] = nodeIds.emplace(root, nodeCount);
		if (inserted) ++nodeCount;
		node = entry->second;
	}
	edges.resize(nodeCount);

	auto addEdge = [this, &edges](uint32_t from, uint32_t to, const PlayerBotTopologyPortal& portal) {
		auto& outgoing = edges[from];
		if (std::none_of(outgoing.begin(), outgoing.end(), [to, &portal](const Edge& edge) {
			return edge.destinationNode == to && edge.portal.target == portal.target &&
			       edge.portal.destination == portal.destination && edge.portal.action == portal.action &&
			       edge.portal.itemId == portal.itemId && edge.portal.expectedItemId == portal.expectedItemId;
		})) {
			outgoing.push_back({to, portal});
			topologyPortals.push_back(portal);
		}
	};
	map.forEachTile([&walkNodes, &map, &addEdge](const Tile& tile) {
		const Position& position = tile.getPosition();
		const auto current = walkNodes.find(positionKey(position));
		if (current == walkNodes.end()) return;
		const uint32_t from = current->second;
		for (Direction direction : directions) {
			PlayerBotWalkTransition transition;
			if (!playerBotResolveWalkTransition(position, direction, transition, true, true)) continue;
			if (const auto alternate = alternateWalk(map, position, direction, transition)) {
				const Tile* alternateTile = map.getTile(alternate->destination);
				if (alternateTile && (alternate->destination != alternate->entry || isStaticWalkTile(*alternateTile))) {
					const auto alternativeNode = walkNodes.find(positionKey(alternate->destination));
					if (alternativeNode != walkNodes.end() && alternativeNode->second != from)
						addEdge(from, alternativeNode->second,
						    {position, alternate->target, alternate->destination, direction});
				}
			}
			const Tile* destinationTile = map.getTile(transition.destination);
			if (transition.destination == transition.entry &&
			    (!destinationTile || !isStaticWalkTile(*destinationTile))) continue;
			const auto entry = walkNodes.find(positionKey(transition.destination));
			if (entry == walkNodes.end() || entry->second == from) continue;
			const Tile* targetTile = map.getTile(transition.entry);
			const Item* targetDoor = targetTile ? staticDoor(*targetTile) : nullptr;
			const Item* targetPassage = targetTile ? playerBotShovelPassageItem(*targetTile) : nullptr;
			const auto shovelPassage = targetPassage ? playerBotShovelPassage(targetPassage->getID()) : std::nullopt;
			PlayerBotTopologyPortal portal{position, transition.target, transition.destination, direction};
			if (targetDoor) {
				portal.action = PlayerBotTopologyPortalAction::UseDoor;
				portal.itemId = targetDoor->getID();
				portal.expectedItemId = *playerBotPassageOpenItemId(*targetDoor);
				portal.minimumLevel = doorMinimumLevel(*targetDoor);
			} else if (shovelPassage && targetPassage->getID() == shovelPassage->openItemId &&
			           transition.destination != transition.entry) {
				// Keep the passage identity stable when an open hole later decays closed.
				portal.action = PlayerBotTopologyPortalAction::UseShovel;
				portal.itemId = shovelPassage->closedItemId;
				portal.expectedItemId = shovelPassage->openItemId;
			}
			addEdge(from, entry->second, portal);
		}
	});
	std::vector<PlayerBotTopologyComponentArc> walkArcs;
	for (uint32_t source = 0; source < edges.size(); ++source) {
		for (const Edge& edge : edges[source]) {
			walkArcs.push_back({source, edge.destinationNode, edge.portal.minimumLevel == 0});
		}
	}
	const std::vector<uint32_t> nodeRoots =
	    playerBotTopologyBidirectionalComponents(nodeCount, walkArcs);
	auto upperDestinations = [&walkNodes](const Position& target) -> std::vector<Position> {
		std::vector<Position> result;
		if (target.z == 0) return result;
		const Position upper(target.x, target.y, target.z - 1);
		constexpr std::array<Direction, 8> preference = {
			DIRECTION_SOUTH, DIRECTION_NORTH, DIRECTION_EAST, DIRECTION_WEST,
			DIRECTION_SOUTHWEST, DIRECTION_SOUTHEAST, DIRECTION_NORTHWEST, DIRECTION_NORTHEAST,
		};
		for (Direction direction : preference) {
			const Position candidate = getNextPosition(direction, upper);
			if (walkNodes.find(positionKey(candidate)) != walkNodes.end()) result.push_back(candidate);
		}
		return result;
	};
	map.forEachTile([&walkNodes, &addEdge, &upperDestinations](const Tile& tile) {
		const Position& target = tile.getPosition();
		struct Transition {
			uint16_t itemId;
			uint16_t expectedItemId;
			PlayerBotTopologyPortalAction action;
		};
		std::vector<Transition> transitions;
		Item* ground = tile.getGround();
		if (ground && contains(ropeSpotIds, ground->getID())) {
			transitions.push_back({ground->getID(), 0, PlayerBotTopologyPortalAction::UseRope});
		}
		const Item* passageItem = playerBotShovelPassageItem(tile);
		const auto shovelPassage = passageItem ? playerBotShovelPassage(passageItem->getID()) : std::nullopt;
		if (shovelPassage && passageItem->getID() == shovelPassage->closedItemId) {
			transitions.push_back({shovelPassage->closedItemId, shovelPassage->openItemId,
			                       PlayerBotTopologyPortalAction::UseShovel});
		}
		if (const TileItemVector* items = tile.getItemList()) {
			for (const Item* item : *items) {
				if (contains(ladderIds, item->getID()) || contains(downUseIds, item->getID())) {
					transitions.push_back({item->getID(), 0, PlayerBotTopologyPortalAction::Use});
				}
			}
		}
		for (const Transition& transition : transitions) {
			std::vector<Position> destinations;
			if (transition.action == PlayerBotTopologyPortalAction::UseShovel ||
			    contains(downUseIds, transition.itemId)) {
				if (target.z < MAP_MAX_LAYERS - 1) destinations.emplace_back(target.x, target.y, target.z + 1);
			} else {
				// The live action picks the first occupiable landing, not merely the
				// first mapped tile. Include every possible landing for safe negatives.
				destinations = upperDestinations(target);
			}
			for (const Position& destination : destinations) {
				const auto destinationNode = walkNodes.find(positionKey(destination));
				if (destinationNode == walkNodes.end()) continue;
				for (Direction direction : directions) {
					const Position approach = getNextPosition(direction, target);
					const auto sourceNode = walkNodes.find(positionKey(approach));
					if (sourceNode == walkNodes.end()) continue;
					PlayerBotTopologyPortal portal{approach, target, destination, DIRECTION_NONE,
					                                  transition.action, transition.itemId,
					                                  transition.expectedItemId};
					portal.expectedLanding = destination == destinations.front();
					addEdge(sourceNode->second, destinationNode->second, portal);
				}
			}
		}
	});

	nodeComponents.resize(nodeCount);
	std::unordered_map<uint32_t, uint32_t> componentIds;
	componentIds.reserve(nodeCount);
	for (uint32_t node = 0; node < nodeCount; ++node) {
		const uint32_t root = nodeRoots[node];
		auto [entry, inserted] = componentIds.emplace(root, components);
		if (inserted) ++components;
		nodeComponents[node] = entry->second;
	}
	componentEdges.resize(components);
	for (uint32_t sourceNode = 0; sourceNode < edges.size(); ++sourceNode) {
		const uint32_t sourceComponent = nodeComponents[sourceNode];
		for (const Edge& edge : edges[sourceNode]) {
			const uint32_t destinationComponent = nodeComponents[edge.destinationNode];
			if (sourceComponent == destinationComponent) continue;
			componentEdges[sourceComponent].push_back({destinationComponent, edge.portal});
		}
	}
	buildReverseComponentEdges();
	buildPortalEndpointIndex();
	synchronizeShortcuts();
}

void PlayerBotTopology::buildReverseComponentEdges()
{
	reverseComponentEdges.assign(components, {});
	for (uint32_t source = 0; source < components && source < componentEdges.size(); ++source) {
		for (const ComponentEdge& edge : componentEdges[source]) {
			if (edge.destination < components) {
				reverseComponentEdges[edge.destination].push_back({source, edge.portal});
			}
		}
	}
}

void PlayerBotTopology::synchronizeShortcuts() const
{
	if (!liveMap) return;
	// This global relaxation is revision-checked separately. Its refresh must
	// not add unrelated map tiles to an enclosing detailed-search dependency watch.
	PlayerBotRouteChanges::IgnoreReads ignoreReads;
	shortcutIndex.refresh([&](auto visit) {
		liveMap->forEachTile([&](const Tile& tile) { visit(tile.getPosition()); });
	}, [&](Position p) {
		std::vector<PlayerBotShortcut> result;
		const Tile* tile = liveMap->getTile(p);
		if (!tile) return result;
		if (tile->hasFlag(TILESTATE_FLOORCHANGE)) {
			const int32_t dx = int32_t(tile->hasFlag(TILESTATE_FLOORCHANGE_EAST)) -
			    int32_t(tile->hasFlag(TILESTATE_FLOORCHANGE_WEST)) +
			    2 * int32_t(tile->hasFlag(TILESTATE_FLOORCHANGE_EAST_ALT));
			const int32_t dy = int32_t(tile->hasFlag(TILESTATE_FLOORCHANGE_SOUTH)) -
			    int32_t(tile->hasFlag(TILESTATE_FLOORCHANGE_NORTH)) +
			    2 * int32_t(tile->hasFlag(TILESTATE_FLOORCHANGE_SOUTH_ALT));
			result = playerBotFloorShortcuts(p, tile->hasFlag(TILESTATE_FLOORCHANGE_DOWN), dx, dy);
		}
		if (const Teleport* teleport = tile->getTeleportItem()) {
			result.push_back({p, teleport->getDestPos()});
		}
		return result;
	});
}

PlayerBotTopologyHeuristic PlayerBotTopology::heuristicTo(const std::vector<Position>& exactGoals) const
{
	synchronizeShortcuts();
	PlayerBotTopologyHeuristic result;
	result.generation = topologyGeneration;
	if (!liveMap) return result; // A stable zero potential still permits live fallback.
	result.shortcutRevision = shortcutIndex.revision();
	std::vector<Position> canonical = exactGoals;
	std::sort(canonical.begin(), canonical.end());
	canonical.erase(std::unique(canonical.begin(), canonical.end()), canonical.end());
	for (size_t i = 0; i < heuristicToCache.size(); ++i) {
		auto& entry = heuristicToCache[i];
		if (entry.generation == topologyGeneration && entry.shortcutRevision == result.shortcutRevision &&
		    entry.goals == canonical) {
			result.potential = entry.potential;
			if (i != 0) std::swap(heuristicToCache[0], heuristicToCache[i]);
			return result;
		}
	}
	result.potential = std::make_shared<const PlayerBotShortcutHeuristic>(
	    canonical, shortcutIndex.shortcuts(), graph_->minimumPosition, graph_->maximumPosition);
	constexpr size_t maximumHeuristicCacheEntries = 16;
	if (heuristicToCache.size() >= maximumHeuristicCacheEntries) {
		heuristicToCache.pop_back();
	}
	heuristicToCache.insert(heuristicToCache.begin(),
	    HeuristicCacheEntry{topologyGeneration, result.shortcutRevision, std::move(canonical), result.potential});
	return result;
}

PlayerBotTopologyHeuristic PlayerBotTopology::heuristicFrom(const Position& start,
	                                                          const std::vector<PlayerBotShortcut>& extraShortcuts) const
{
	synchronizeShortcuts();
	PlayerBotTopologyHeuristic result;
	result.generation = topologyGeneration;
	if (!liveMap) return result;
	result.shortcutRevision = shortcutIndex.revision();
	std::vector<PlayerBotShortcut> reversed;
	reversed.reserve(shortcutIndex.shortcuts().size() + extraShortcuts.size());
	for (const auto& shortcut : shortcutIndex.shortcuts()) reversed.push_back({shortcut.destination, shortcut.source});
	for (const auto& shortcut : extraShortcuts) reversed.push_back({shortcut.destination, shortcut.source});
	result.potential = std::make_shared<const PlayerBotShortcutHeuristic>(
	    std::vector<Position>{start}, reversed, graph_->minimumPosition, graph_->maximumPosition);
	return result;
}

std::shared_ptr<const PlayerBotTopologyGraph> PlayerBotTopology::snapshotGraph() const
{
	synchronizeShortcuts();
	const uint64_t rev = shortcutIndex.revision();
	if (graph_->shortcutRevision != rev) {
		// Copy-on-write only if a worker holds a previous snapshot.
		if (graph_.use_count() > 1) {
			auto copy = std::make_shared<PlayerBotTopologyGraph>(*graph_);
			copy->shortcuts = shortcutIndex.shortcuts();
			copy->shortcutRevision = rev;
			const_cast<PlayerBotTopology*>(this)->graph_ = std::move(copy);
		} else {
			graph_->shortcuts = shortcutIndex.shortcuts();
			graph_->shortcutRevision = rev;
		}
	}
	return graph_;
}

bool PlayerBotTopologyHeuristic::valid() const
{
	const auto& topology = PlayerBotTopology::instance();
	topology.synchronizeShortcuts();
	if (generation != topology.topologyGeneration) return false;
	if (!potential) return !topology.liveMap;
	return topology.liveMap && shortcutRevision == topology.shortcutIndex.revision();
}

uint32_t PlayerBotTopologyHeuristic::estimate(Position position) const
{
	return potential && valid() ? potential->estimate(position) : 0;
}

std::optional<uint32_t> PlayerBotTopology::walkNode(const Position& position) const
{
	const auto& walkNodes = graph_->walkNodes;
	const auto node = walkNodes.find(positionKey(position));
	if (node == walkNodes.end()) return std::nullopt;
	return node->second;
}

const std::vector<PlayerBotTopologyEdge>& PlayerBotTopology::outgoing(uint32_t node) const
{
	static const std::vector<PlayerBotTopologyEdge> empty;
	const auto& edges = graph_->edges;
	return node < edges.size() ? edges[node] : empty;
}

std::optional<uint32_t> PlayerBotTopology::walkComponent(const Position& position) const
{
	const auto& walkNodes = graph_->walkNodes;
	const auto node = walkNodes.find(positionKey(position));
	if (node == walkNodes.end()) return std::nullopt;
	return nodeComponents[node->second];
}

bool PlayerBotTopology::sameWalkComponent(const Position& left, const Position& right) const
{
	const std::optional<uint32_t> leftComponent = walkComponent(left);
	const std::optional<uint32_t> rightComponent = walkComponent(right);
	return leftComponent && rightComponent && *leftComponent == *rightComponent;
}

bool PlayerBotTopology::sameWalkNode(const Position& left, const Position& right) const
{
	const auto& walkNodes = graph_->walkNodes;
	const auto leftNode = walkNodes.find(positionKey(left));
	const auto rightNode = walkNodes.find(positionKey(right));
	return leftNode != walkNodes.end() && rightNode != walkNodes.end() && leftNode->second == rightNode->second;
}

PlayerBotTopologyDistances PlayerBotTopology::distancesFrom(const Position& start, bool canUseRope,
	                                                         bool canUseShovel, uint32_t playerLevel,
	                                                         uint64_t* expandedNodes) const
{
	const auto& walkNodes = graph_->walkNodes;
	const auto& edges = graph_->edges;
	PlayerBotTopologyDistances result;
	result.generation = topologyGeneration;
	result.costs.assign(edges.size(), std::numeric_limits<uint32_t>::max());
	const auto startEntry = walkNodes.find(positionKey(start));
	if (startEntry == walkNodes.end()) return result;
	std::queue<uint32_t> open;
	result.costs[startEntry->second] = 0;
	open.push(startEntry->second);
	while (!open.empty()) {
		const uint32_t current = open.front();
		open.pop();
		if (expandedNodes) ++*expandedNodes;
		for (const Edge& edge : edges[current]) {
			if (!canTraversePortal(liveMap, edge.portal, canUseRope, canUseShovel) ||
			    edge.portal.minimumLevel > playerLevel) continue;
			if (result.costs[edge.destinationNode] != std::numeric_limits<uint32_t>::max()) continue;
			result.costs[edge.destinationNode] = result.costs[current] + 1;
			open.push(edge.destinationNode);
		}
	}
	return result;
}

std::shared_ptr<const PlayerBotTopologyDistances> PlayerBotTopology::cachedDistancesFrom(
	const Position& start, bool canUseRope, bool canUseShovel, uint32_t playerLevel, uint64_t* expandedNodes) const
{
	if (canUseShovel) {
		const auto& walkNodes = graph_->walkNodes;
		const auto startNode = walkNodes.find(positionKey(start));
		if (startNode != walkNodes.end()) {
			const auto key = std::make_tuple(startNode->second, canUseRope, canUseShovel, playerLevel);
			if (auto found = distancesCache.find(key); found != distancesCache.end()) {
				return found->second;
			}
			constexpr size_t maximumDistancesCacheEntries = 256;
			if (distancesCache.size() >= maximumDistancesCacheEntries) {
				distancesCache.erase(distancesCache.begin());
			}
			auto computed = std::make_shared<PlayerBotTopologyDistances>(
			    distancesFrom(start, canUseRope, canUseShovel, playerLevel, expandedNodes));
			distancesCache.emplace(key, computed);
			return computed;
		}
	}
	return std::make_shared<PlayerBotTopologyDistances>(
	    distancesFrom(start, canUseRope, canUseShovel, playerLevel, expandedNodes));
}

std::optional<uint32_t> PlayerBotTopology::distanceTo(const PlayerBotTopologyDistances& distances,
	                                                    const Position& destination) const
{
	if (distances.generation != topologyGeneration) return std::nullopt;
	const auto& walkNodes = graph_->walkNodes;
	const auto destinationEntry = walkNodes.find(positionKey(destination));
	if (destinationEntry == walkNodes.end() || destinationEntry->second >= distances.costs.size()) return std::nullopt;
	const uint32_t cost = distances.costs[destinationEntry->second];
	return cost == std::numeric_limits<uint32_t>::max() ? std::nullopt : std::optional<uint32_t>(cost);
}

std::optional<uint32_t> PlayerBotTopology::distanceTo(const PlayerBotTopologyDistances& distances,
	                                                    const PlayerBotNavigationGoal& goal) const
{
	if (distances.generation != topologyGeneration) return std::nullopt;
	std::optional<uint32_t> best;
	auto include = [this, &distances, &best](const Position& position) {
		const std::optional<uint32_t> cost = distanceTo(distances, position);
		if (cost && (!best || *cost < *best)) best = cost;
	};
	if (goal.type == PlayerBotNavigationGoalType::Exact) {
		include(goal.position);
	} else if (goal.type == PlayerBotNavigationGoalType::AnyOf) {
		for (const Position& position : goal.positions) include(position);
	} else {
		for (int32_t zOffset = -goal.rangeZ; zOffset <= goal.rangeZ; ++zOffset) {
			const int32_t z = static_cast<int32_t>(goal.position.z) + zOffset;
			if (z < 0 || z >= MAP_MAX_LAYERS) continue;
			for (int32_t xOffset = -goal.rangeX; xOffset <= goal.rangeX; ++xOffset) {
				const int32_t x = static_cast<int32_t>(goal.position.x) + xOffset;
				if (x < 0 || x > std::numeric_limits<uint16_t>::max()) continue;
				for (int32_t yOffset = -goal.rangeY; yOffset <= goal.rangeY; ++yOffset) {
					const int32_t y = static_cast<int32_t>(goal.position.y) + yOffset;
					if (y < 0 || y > std::numeric_limits<uint16_t>::max()) continue;
					include(Position(static_cast<uint16_t>(x), static_cast<uint16_t>(y), static_cast<uint8_t>(z)));
				}
			}
		}
	}
	return best;
}

std::shared_ptr<const PlayerBotTopologyReachability> PlayerBotTopology::reachabilityFrom(
	const Position& start, bool canUseRope, bool canUseShovel, uint32_t playerLevel) const
{
	const auto& walkNodes = graph_->walkNodes;
	const auto startNode = walkNodes.find(positionKey(start));
	if (startNode == walkNodes.end()) return {};
	const uint32_t startComponent = nodeComponents[startNode->second];
	const auto key = std::make_tuple(startComponent, canUseRope, canUseShovel, playerLevel);
	// Without a shovel, reachability depends on whether each known passage is
	// open right now, so an open/decay cycle cannot reuse a cached answer.
	if (canUseShovel) {
		if (auto found = reachabilityCache.find(key); found != reachabilityCache.end()) {
			if (auto cached = found->second.lock()) return cached;
			reachabilityCache.erase(found);
		}
	}
	constexpr size_t maximumReachabilityCacheEntries = 512;
	if (reachabilityCache.size() >= maximumReachabilityCacheEntries) {
		for (auto it = reachabilityCache.begin(); it != reachabilityCache.end();) {
			if (it->second.expired()) it = reachabilityCache.erase(it);
			else ++it;
		}
		if (reachabilityCache.size() >= maximumReachabilityCacheEntries) reachabilityCache.erase(reachabilityCache.begin());
	}
	auto result = std::make_shared<PlayerBotTopologyReachability>();
	result->generation = topologyGeneration;
	result->components.assign(components, 0);
	std::queue<uint32_t> open;
	result->components[startComponent] = 1;
	open.push(startComponent);
	while (!open.empty()) {
		const uint32_t current = open.front();
		open.pop();
		for (const ComponentEdge& edge : componentEdges[current]) {
			if (!canTraversePortal(liveMap, edge.portal, canUseRope, canUseShovel) ||
			    edge.portal.minimumLevel > playerLevel || result->components[edge.destination]) continue;
			result->components[edge.destination] = 1;
			open.push(edge.destination);
		}
	}
	if (canUseShovel) reachabilityCache.emplace(key, result);
	return result;
}

std::shared_ptr<const PlayerBotTopologyReachability> PlayerBotTopology::reverseReachabilityTo(
	const Position& target, bool canUseRope, bool canUseShovel, uint32_t playerLevel) const
{
	const auto& walkNodes = graph_->walkNodes;
	const auto targetNode = walkNodes.find(positionKey(target));
	if (targetNode == walkNodes.end()) return {};
	const uint32_t targetComponent = nodeComponents[targetNode->second];
	const auto key = std::make_tuple(targetComponent, canUseRope, canUseShovel, playerLevel);
	if (canUseShovel) {
		if (auto found = reverseReachabilityCache.find(key); found != reverseReachabilityCache.end()) {
			if (auto cached = found->second.lock()) return cached;
			reverseReachabilityCache.erase(found);
		}
	}
	constexpr size_t maximumReachabilityCacheEntries = 512;
	if (reverseReachabilityCache.size() >= maximumReachabilityCacheEntries) {
		for (auto it = reverseReachabilityCache.begin(); it != reverseReachabilityCache.end();) {
			if (it->second.expired()) it = reverseReachabilityCache.erase(it);
			else ++it;
		}
		if (reverseReachabilityCache.size() >= maximumReachabilityCacheEntries) {
			reverseReachabilityCache.erase(reverseReachabilityCache.begin());
		}
	}
	auto result = std::make_shared<PlayerBotTopologyReachability>();
	result->generation = topologyGeneration;
	result->components.assign(components, 0);
	std::queue<uint32_t> open;
	result->components[targetComponent] = 1;
	open.push(targetComponent);
	while (!open.empty()) {
		const uint32_t current = open.front();
		open.pop();
		for (const ComponentEdge& edge : reverseComponentEdges[current]) {
			if (!canTraversePortal(liveMap, edge.portal, canUseRope, canUseShovel) ||
			    edge.portal.minimumLevel > playerLevel || result->components[edge.destination]) continue;
			result->components[edge.destination] = 1;
			open.push(edge.destination);
		}
	}
	if (canUseShovel) reverseReachabilityCache.emplace(key, result);
	return result;
}

bool PlayerBotTopology::reachable(
	const PlayerBotTopologyReachability& reachability, const Position& destination) const
{
	if (reachability.generation != topologyGeneration) return false;
	const auto& walkNodes = graph_->walkNodes;
	const auto node = walkNodes.find(positionKey(destination));
	return node != walkNodes.end() && nodeComponents[node->second] < reachability.components.size() &&
	       reachability.components[nodeComponents[node->second]] != 0;
}

std::optional<PlayerBotTopologyRoute> PlayerBotTopology::route(
	const Position& start, const Position& destination, const std::set<Position>& blockedPositions,
	bool canUseRope, bool canUseShovel, uint32_t playerLevel,
	const PlayerBotNavigationCostPolicy* costPolicy, uint64_t* expandedNodes) const
{
	const auto& walkNodes = graph_->walkNodes;
	const auto& edges = graph_->edges;
	const auto& portalEndpoints = graph_->portalEndpoints;
	const auto& edgeEndpoints = graph_->edgeEndpoints;
	const auto& portalTiles = graph_->portalTiles;
	const auto startEntry = walkNodes.find(positionKey(start));
	const auto destinationEntry = walkNodes.find(positionKey(destination));
	if (startEntry == walkNodes.end() || destinationEntry == walkNodes.end()) return std::nullopt;
	const uint32_t startNode = startEntry->second;
	const uint32_t destinationNode = destinationEntry->second;
	if (startNode == destinationNode) {
		const double danger = costPolicy ? costPolicy->dangerAt(destination) : 0;
		return PlayerBotTopologyRoute{destination, std::nullopt, 0, danger};
	}

	syncShovelCache();
	PlayerBotCoarseDangerCache* coarseDanger = costPolicy ? costPolicy->coarseDanger.get() : nullptr;
	if (coarseDanger) coarseDanger->prepare(topologyGeneration, portalEndpoints);

	// Ordinary floor blockers (e.g. crowded NPC approach tiles) do not intersect
	// any topology portal; skip blocked checking and reuse the static route cache.
	std::vector<uint64_t> activeBlocked;
	if (!blockedPositions.empty()) {
		for (const Position& p : blockedPositions) {
			const uint64_t k = positionKey(p);
			if (portalTiles.count(k)) activeBlocked.push_back(k);
		}
		if (activeBlocked.size() > 16) std::sort(activeBlocked.begin(), activeBlocked.end());
	}
	const bool hasBlocked = !activeBlocked.empty();
	auto blockedContains = [&activeBlocked](const Position& p) -> bool {
		if (activeBlocked.empty()) return false;
		const uint64_t k = positionKey(p);
		if (activeBlocked.size() <= 16) {
			for (uint64_t v : activeBlocked) if (v == k) return true;
			return false;
		}
		return std::binary_search(activeBlocked.begin(), activeBlocked.end(), k);
	};

	const bool cacheEligible = !hasBlocked && expandedNodes == nullptr &&
	    (!costPolicy || (coarseDanger && coarseDanger->cacheIdentity() != 0 &&
	                     (!coarseDanger->dynamicDanger || coarseDanger->dynamicIdentity != 0)));
	RouteCacheKey cacheKey{};
	if (cacheEligible) {
		if (routeCacheShovelVersion_ != shovelVersion_) {
			routeCache_.clear();
			routeCacheShovelVersion_ = shovelVersion_;
		}
		cacheKey.startNode = startNode;
		cacheKey.destNode = destinationNode;
		cacheKey.playerLevel = playerLevel;
		cacheKey.canUseRope = canUseRope;
		cacheKey.canUseShovel = canUseShovel;
		if (costPolicy && coarseDanger) {
			cacheKey.dangerIdentity = coarseDanger->cacheIdentity();
			cacheKey.dangerVersion = coarseDanger->cacheVersion();
			cacheKey.dynamicIdentity = coarseDanger->dynamicIdentity;
			cacheKey.topologyExposureMs = costPolicy->topologyExposureMs;
			std::memcpy(&cacheKey.riskCostBits, &costPolicy->risk.healthLossCost, sizeof(uint64_t));
		}
		if (auto found = routeCache_.find(cacheKey); found != routeCache_.end()) {
			const CachedRouteValue& cached = found->second;
			if (!cached.found) return std::nullopt;
			const double destinationDanger = costPolicy ? costPolicy->dangerAt(destination) : 0;
			return PlayerBotTopologyRoute{cached.firstPortal.approach, cached.firstPortal,
			    static_cast<uint32_t>(std::min<uint64_t>(static_cast<uint64_t>(cached.pathDangerCost) +
			        (costPolicy ? costPolicy->dangerCostForSample(destinationDanger, 1000) : 0),
			        std::numeric_limits<uint32_t>::max())),
			    std::max(cached.pathMaxDanger, destinationDanger)};
		}
	}

	auto canTraverseCached = [this, canUseRope, canUseShovel](const PlayerBotTopologyPortal& portal) -> bool {
		if (portal.action == PlayerBotTopologyPortalAction::UseRope) return canUseRope;
		if (portal.action != PlayerBotTopologyPortalAction::UseShovel) return true;
		if (!liveMap) return false;
		const auto it = shovelLiveItemId_.find(positionKey(portal.target));
		if (it == shovelLiveItemId_.end() || it->second == 0) return false;
		return playerBotResolveShovelPassageAction(portal.itemId, it->second, canUseShovel).has_value();
	};

	struct QueueEntry {
		uint64_t cost;
		uint32_t node;
		bool operator>(const QueueEntry& other) const { return cost > other.cost; }
	};
	struct RouteScratch {
		uint32_t stamp = 0;
		std::vector<uint32_t> seen;
		std::vector<uint64_t> costs;
		std::vector<uint32_t> dangerCosts;
		std::vector<double> maximumDangers;
		std::vector<PlayerBotTopologyPortal> firstPortals;
		std::vector<uint8_t> hasFirstPortal;
		std::vector<QueueEntry> heap;
	};
	thread_local RouteScratch scratch;
	const size_t n = edges.size();
	if (scratch.seen.size() < n) {
		scratch.seen.assign(n, 0);
		scratch.costs.resize(n);
		scratch.dangerCosts.resize(n);
		scratch.maximumDangers.resize(n);
		scratch.firstPortals.resize(n);
		scratch.hasFirstPortal.resize(n);
		scratch.stamp = 0;
	}
	if (++scratch.stamp == 0) {
		std::fill(scratch.seen.begin(), scratch.seen.end(), 0);
		scratch.stamp = 1;
	}
	const uint32_t stamp = scratch.stamp;
	scratch.heap.clear();
	auto& costs = scratch.costs;
	auto& dangerCosts = scratch.dangerCosts;
	auto& maximumDangers = scratch.maximumDangers;
	auto& firstPortals = scratch.firstPortals;
	auto& hasFirstPortal = scratch.hasFirstPortal;
	auto& seen = scratch.seen;
	auto& heap = scratch.heap;
	auto cmp = std::greater<QueueEntry>{};
	seen[startNode] = stamp;
	costs[startNode] = 0;
	dangerCosts[startNode] = 0;
	maximumDangers[startNode] = 0;
	hasFirstPortal[startNode] = 0;
	heap.push_back({0, startNode});
	while (!heap.empty()) {
		std::pop_heap(heap.begin(), heap.end(), cmp);
		const QueueEntry currentEntry = heap.back();
		heap.pop_back();
		if (currentEntry.cost != costs[currentEntry.node]) continue;
		if (expandedNodes) ++*expandedNodes;
		const uint32_t current = currentEntry.node;
		if (current == destinationNode) break;
		const auto& outgoing = edges[current];
		const auto& endpointIds = edgeEndpoints[current];
		for (size_t edgeIndex = 0; edgeIndex < outgoing.size(); ++edgeIndex) {
			const Edge& edge = outgoing[edgeIndex];
			// The local navigator must first reach this approach before executing the portal.
			// Returning a blocked approach creates an impossible local subgoal.
			if (hasBlocked &&
			    (blockedContains(edge.portal.approach) ||
			     blockedContains(edge.portal.target) ||
			     blockedContains(edge.portal.destination))) continue;
			if (!edge.portal.expectedLanding || !canTraverseCached(edge.portal) ||
			    edge.portal.minimumLevel > playerLevel) continue;
			const double approachDanger = coarseDanger ?
			    coarseDanger->dangerAtEndpoint(endpointIds[edgeIndex].approach, edge.portal.approach) :
			    (costPolicy ? costPolicy->dangerAt(edge.portal.approach) : 0);
			const double destinationDanger = coarseDanger ?
			    coarseDanger->dangerAtEndpoint(endpointIds[edgeIndex].destination, edge.portal.destination) :
			    (costPolicy ? costPolicy->dangerAt(edge.portal.destination) : 0);
			const uint64_t edgeDanger = costPolicy ?
			    static_cast<uint64_t>(costPolicy->dangerCostForSample(approachDanger, costPolicy->topologyExposureMs)) +
			        costPolicy->dangerCostForSample(destinationDanger, costPolicy->topologyExposureMs) : 0;
			const uint32_t dangerCost = static_cast<uint32_t>(std::min<uint64_t>(
			    edgeDanger, std::numeric_limits<uint32_t>::max()));
			const uint64_t newCost = currentEntry.cost + topologyEdgeMovementCost + dangerCost;
			const uint32_t dest = edge.destinationNode;
			if (seen[dest] == stamp && newCost >= costs[dest]) continue;
			seen[dest] = stamp;
			costs[dest] = newCost;
			dangerCosts[dest] = static_cast<uint32_t>(std::min<uint64_t>(
			    static_cast<uint64_t>(dangerCosts[current]) + dangerCost, std::numeric_limits<uint32_t>::max()));
			maximumDangers[dest] = std::max(maximumDangers[current],
			    std::max(approachDanger, destinationDanger));
			if (current == startNode) {
				firstPortals[dest] = edge.portal;
				hasFirstPortal[dest] = 1;
			} else {
				firstPortals[dest] = firstPortals[current];
				hasFirstPortal[dest] = hasFirstPortal[current];
			}
			heap.push_back({newCost, dest});
			std::push_heap(heap.begin(), heap.end(), cmp);
		}
	}
	if (seen[destinationNode] != stamp || !hasFirstPortal[destinationNode]) {
		if (cacheEligible) {
			if (routeCache_.size() >= 16384) routeCache_.clear();
			routeCache_.emplace(cacheKey, CachedRouteValue{false, {}, 0, 0});
		}
		return std::nullopt;
	}
	const PlayerBotTopologyPortal& portal = firstPortals[destinationNode];
	if (cacheEligible) {
		if (routeCache_.size() >= 16384) routeCache_.clear();
		routeCache_.emplace(cacheKey, CachedRouteValue{true, portal, dangerCosts[destinationNode], maximumDangers[destinationNode]});
	}
	const double destinationDanger = costPolicy ? costPolicy->dangerAt(destination) : 0;
	return PlayerBotTopologyRoute{portal.approach, portal,
	    static_cast<uint32_t>(std::min<uint64_t>(static_cast<uint64_t>(dangerCosts[destinationNode]) +
	        (costPolicy ? costPolicy->dangerCostForSample(destinationDanger, 1000) : 0), std::numeric_limits<uint32_t>::max())),
	    std::max(maximumDangers[destinationNode], destinationDanger)};
}

std::optional<PlayerBotTopologyItinerary> PlayerBotTopology::routeToAny(
	const Position& start, const std::vector<Position>& destinations, const std::set<Position>& blockedPositions,
	bool canUseRope, bool canUseShovel, uint32_t playerLevel,
	const PlayerBotNavigationCostPolicy* costPolicy, uint64_t* expandedNodes,
	const std::set<std::pair<uint32_t, uint32_t>>* excludedArcs) const
{
	const auto& walkNodes = graph_->walkNodes;
	const auto& edges = graph_->edges;
	const auto& portalEndpoints = graph_->portalEndpoints;
	const auto& edgeEndpoints = graph_->edgeEndpoints;
	const auto& portalTiles = graph_->portalTiles;
	const auto startEntry = walkNodes.find(positionKey(start));
	if (startEntry == walkNodes.end()) return std::nullopt;
	std::map<uint32_t, Position> goals;
	for (const Position& destination : destinations) {
		if (const auto entry = walkNodes.find(positionKey(destination)); entry != walkNodes.end()) {
			goals.emplace(entry->second, destination);
		}
	}
	if (goals.empty()) return std::nullopt;
	const uint32_t startNode = startEntry->second;
	if (auto same = goals.find(startNode); same != goals.end()) {
		const double danger = costPolicy ? costPolicy->dangerAt(same->second) : 0;
		return PlayerBotTopologyItinerary{same->second, {}, 0, danger, {startNode}};
	}
	using QueueEntry = std::pair<uint64_t, uint32_t>;
	struct Parent { uint32_t node; PlayerBotTopologyPortal portal; };
	struct RouteToAnyScratch {
		uint32_t stamp = 0;
		std::vector<uint32_t> seen;
		std::vector<uint64_t> costs;
		std::vector<uint32_t> dangerCosts;
		std::vector<double> maximumDangers;
		std::vector<Parent> parents;
		std::vector<QueueEntry> heap;
	};
	thread_local RouteToAnyScratch scratch;
	const size_t n = edges.size();
	if (scratch.seen.size() < n) {
		scratch.seen.assign(n, 0);
		scratch.costs.resize(n);
		scratch.dangerCosts.resize(n);
		scratch.maximumDangers.resize(n);
		scratch.parents.resize(n);
		scratch.stamp = 0;
	}
	if (++scratch.stamp == 0) {
		std::fill(scratch.seen.begin(), scratch.seen.end(), 0);
		scratch.stamp = 1;
	}
	const uint32_t stamp = scratch.stamp;
	scratch.heap.clear();
	auto& seen = scratch.seen;
	auto& costs = scratch.costs;
	auto& dangerCosts = scratch.dangerCosts;
	auto& maximumDangers = scratch.maximumDangers;
	auto& parents = scratch.parents;
	auto& heap = scratch.heap;
	auto cmp = std::greater<QueueEntry>{};
	seen[startNode] = stamp;
	costs[startNode] = 0;
	dangerCosts[startNode] = 0;
	maximumDangers[startNode] = 0;
	heap.emplace_back(0, startNode);
	std::vector<uint64_t> activeBlocked;
	if (!blockedPositions.empty()) {
		for (const Position& p : blockedPositions) {
			const uint64_t k = positionKey(p);
			if (portalTiles.count(k)) activeBlocked.push_back(k);
		}
		if (activeBlocked.size() > 16) std::sort(activeBlocked.begin(), activeBlocked.end());
	}
	const bool hasBlocked = !activeBlocked.empty();
	auto blockedContains = [&activeBlocked](const Position& p) -> bool {
		if (activeBlocked.empty()) return false;
		const uint64_t k = positionKey(p);
		if (activeBlocked.size() <= 16) {
			for (uint64_t v : activeBlocked) if (v == k) return true;
			return false;
		}
		return std::binary_search(activeBlocked.begin(), activeBlocked.end(), k);
	};
	const bool hasExcluded = excludedArcs && !excludedArcs->empty();
	PlayerBotCoarseDangerCache* coarseDanger = costPolicy ? costPolicy->coarseDanger.get() : nullptr;
	if (coarseDanger) coarseDanger->prepare(topologyGeneration, portalEndpoints);
	syncShovelCache();
	auto canTraverseCached = [this, canUseRope, canUseShovel](const PlayerBotTopologyPortal& portal) -> bool {
		if (portal.action == PlayerBotTopologyPortalAction::UseRope) return canUseRope;
		if (portal.action != PlayerBotTopologyPortalAction::UseShovel) return true;
		if (!liveMap) return false;
		if (PlayerBotRouteChanges::hasObserver() && !canUseShovel) {
			PlayerBotRouteChanges::read(portal.target);
		}
		const auto it = shovelLiveItemId_.find(positionKey(portal.target));
		if (it == shovelLiveItemId_.end() || it->second == 0) return false;
		return playerBotResolveShovelPassageAction(portal.itemId, it->second, canUseShovel).has_value();
	};
	while (!heap.empty()) {
		std::pop_heap(heap.begin(), heap.end(), cmp);
		const auto [cost, current] = heap.back();
		heap.pop_back();
		if (cost != costs[current]) continue;
		if (expandedNodes) ++*expandedNodes;
		if (auto goal = goals.find(current); goal != goals.end()) {
			std::vector<PlayerBotTopologyPortal> portals;
			std::vector<uint32_t> nodes{current};
			for (uint32_t node = current; node != startNode; node = parents[node].node) {
				portals.push_back(parents[node].portal);
				nodes.push_back(parents[node].node);
			}
			std::reverse(portals.begin(), portals.end());
			std::reverse(nodes.begin(), nodes.end());
			const Position destination = goal->second;
			const double destinationDanger = costPolicy ? costPolicy->dangerAt(destination) : 0;
			const uint64_t finalDanger = uint64_t(dangerCosts[current]) +
			    (costPolicy ? costPolicy->dangerCostForSample(destinationDanger, 1000) : 0);
			return PlayerBotTopologyItinerary{destination, std::move(portals),
			    static_cast<uint32_t>(std::min<uint64_t>(finalDanger, UINT32_MAX)),
			    std::max(maximumDangers[current], destinationDanger), std::move(nodes)};
		}
		const auto& outgoing = edges[current];
		const auto& endpointIds = edgeEndpoints[current];
		for (size_t edgeIndex = 0; edgeIndex < outgoing.size(); ++edgeIndex) {
			const Edge& edge = outgoing[edgeIndex];
			if (hasExcluded && excludedArcs->count({current, edge.destinationNode})) continue;
			const auto& portal = edge.portal;
			if ((hasBlocked && (blockedContains(portal.approach) || blockedContains(portal.target) ||
			                    blockedContains(portal.destination))) ||
			    !portal.expectedLanding || !canTraverseCached(portal) ||
			    portal.minimumLevel > playerLevel) continue;
			// These endpoints must actually be visited. Their peak danger is a
			// necessary safety test, unlike estimated exposure over a whole sector.
			const double approachDanger = coarseDanger ?
			    coarseDanger->dangerAtEndpoint(endpointIds[edgeIndex].approach, portal.approach) :
			    (costPolicy ? costPolicy->dangerAt(portal.approach) : 0);
			if (costPolicy && approachDanger > costPolicy->risk.maximumHealthLossPerSecond) continue;
			const double destinationDanger = coarseDanger ?
			    coarseDanger->dangerAtEndpoint(endpointIds[edgeIndex].destination, portal.destination) :
			    (costPolicy ? costPolicy->dangerAt(portal.destination) : 0);
			if (costPolicy && destinationDanger > costPolicy->risk.maximumHealthLossPerSecond) continue;
			const uint64_t edgeDanger = costPolicy ?
			    uint64_t(costPolicy->dangerCostForSample(approachDanger, costPolicy->topologyExposureMs)) +
			        costPolicy->dangerCostForSample(destinationDanger, costPolicy->topologyExposureMs) : 0;
			const uint32_t danger = static_cast<uint32_t>(std::min<uint64_t>(edgeDanger, UINT32_MAX));
			const uint64_t next = cost + topologyEdgeMovementCost + danger;
			const uint32_t dest = edge.destinationNode;
			if (seen[dest] == stamp && next >= costs[dest]) continue;
			seen[dest] = stamp;
			costs[dest] = next;
			dangerCosts[dest] = static_cast<uint32_t>(std::min<uint64_t>(
			    uint64_t(dangerCosts[current]) + danger, UINT32_MAX));
			maximumDangers[dest] = std::max(maximumDangers[current],
			    std::max(approachDanger, destinationDanger));
			parents[dest] = Parent{current, portal};
			heap.emplace_back(next, dest);
			std::push_heap(heap.begin(), heap.end(), cmp);
		}
	}
	return std::nullopt;
}

PlayerBotTopologyDistances PlayerBotTopology::distancesFromGraph(
	const PlayerBotTopologyGraph& graph, const PlayerBotNavSnapshot& nav,
	const Position& start, bool canUseRope, bool canUseShovel, uint32_t playerLevel,
	uint64_t* expandedNodes, PlayerBotRouteChanges::TileSet* watched)
{
	PlayerBotTopologyDistances result;
	result.generation = graph.generation;
	result.costs.assign(graph.edges.size(), std::numeric_limits<uint32_t>::max());
	const auto startEntry = graph.walkNodes.find(positionKey(start));
	if (startEntry == graph.walkNodes.end()) return result;
	std::queue<uint32_t> open;
	result.costs[startEntry->second] = 0;
	open.push(startEntry->second);
	while (!open.empty()) {
		const uint32_t current = open.front();
		open.pop();
		if (expandedNodes) ++*expandedNodes;
		for (const Edge& edge : graph.edges[current]) {
			const auto& portal = edge.portal;
			if (portal.action == PlayerBotTopologyPortalAction::UseRope && !canUseRope) continue;
			if (portal.action == PlayerBotTopologyPortalAction::UseShovel &&
			    !nav.canTraverseShovelPortal(portal.target, portal.itemId, canUseShovel, watched)) continue;
			if (portal.minimumLevel > playerLevel) continue;
			if (result.costs[edge.destinationNode] != std::numeric_limits<uint32_t>::max()) continue;
			result.costs[edge.destinationNode] = result.costs[current] + 1;
			open.push(edge.destinationNode);
		}
	}
	return result;
}

std::optional<uint32_t> PlayerBotTopology::distanceToGraph(
	const PlayerBotTopologyGraph& graph, const PlayerBotTopologyDistances& distances,
	const Position& destination)
{
	if (distances.generation != graph.generation) return std::nullopt;
	const auto entry = graph.walkNodes.find(positionKey(destination));
	if (entry == graph.walkNodes.end() || entry->second >= distances.costs.size()) return std::nullopt;
	const uint32_t cost = distances.costs[entry->second];
	return cost == std::numeric_limits<uint32_t>::max() ? std::nullopt : std::optional<uint32_t>(cost);
}

std::optional<PlayerBotTopologyItinerary> PlayerBotTopology::routeToAnyGraph(
	const PlayerBotTopologyGraph& graph, const PlayerBotNavSnapshot& nav,
	const Position& start, const std::vector<Position>& destinations,
	const std::vector<uint64_t>& blockedKeys, bool canUseRope, bool canUseShovel,
	uint32_t playerLevel, const PlayerBotNavigationRiskProfile& risk,
	uint32_t topologyExposureMs,
	const std::function<double(uint32_t, const Position&)>& endpointDanger,
	const std::function<double(const Position&)>& destinationDangerFn,
	uint64_t* expandedNodes,
	const std::set<std::pair<uint32_t, uint32_t>>* excludedArcs,
	PlayerBotRouteChanges::TileSet* watched)
{
	const auto startEntry = graph.walkNodes.find(positionKey(start));
	if (startEntry == graph.walkNodes.end()) return std::nullopt;
	std::map<uint32_t, Position> goals;
	for (const Position& destination : destinations) {
		if (const auto entry = graph.walkNodes.find(positionKey(destination)); entry != graph.walkNodes.end()) {
			goals.emplace(entry->second, destination);
		}
	}
	if (goals.empty()) return std::nullopt;
	const uint32_t startNode = startEntry->second;
	auto dangerCostFor = [&](double healthLossPerSecond, uint32_t exposureMs) -> uint32_t {
		if (risk.healthLossCost <= 0) return 0;
		const double expected = std::max(0.0, healthLossPerSecond) * exposureMs / 1000.0;
		return static_cast<uint32_t>(std::min<double>(std::numeric_limits<uint32_t>::max(),
		                                              std::ceil(expected * risk.healthLossCost)));
	};
	if (auto same = goals.find(startNode); same != goals.end()) {
		const double danger = destinationDangerFn ? destinationDangerFn(same->second) : 0.0;
		return PlayerBotTopologyItinerary{same->second, {}, 0, danger, {startNode}};
	}
	using QueueEntry = std::pair<uint64_t, uint32_t>;
	struct Parent { uint32_t node; PlayerBotTopologyPortal portal; };
	struct GraphScratch {
		uint32_t stamp = 0;
		std::vector<uint32_t> seen;
		std::vector<uint64_t> costs;
		std::vector<uint32_t> dangerCosts;
		std::vector<double> maximumDangers;
		std::vector<Parent> parents;
		std::vector<QueueEntry> heap;
	};
	thread_local GraphScratch scratch;
	const size_t n = graph.edges.size();
	if (scratch.seen.size() < n) {
		scratch.seen.assign(n, 0);
		scratch.costs.resize(n);
		scratch.dangerCosts.resize(n);
		scratch.maximumDangers.resize(n);
		scratch.parents.resize(n);
		scratch.stamp = 0;
	}
	if (++scratch.stamp == 0) {
		std::fill(scratch.seen.begin(), scratch.seen.end(), 0);
		scratch.stamp = 1;
	}
	const uint32_t stamp = scratch.stamp;
	scratch.heap.clear();
	auto& seen = scratch.seen;
	auto& costs = scratch.costs;
	auto& dangerCosts = scratch.dangerCosts;
	auto& maximumDangers = scratch.maximumDangers;
	auto& parents = scratch.parents;
	auto& heap = scratch.heap;
	auto cmp = std::greater<QueueEntry>{};
	seen[startNode] = stamp;
	costs[startNode] = 0;
	dangerCosts[startNode] = 0;
	maximumDangers[startNode] = 0;
	heap.emplace_back(0, startNode);

	std::vector<uint64_t> activeBlocked;
	for (uint64_t k : blockedKeys) {
		if (graph.portalTiles.count(k)) activeBlocked.push_back(k);
	}
	if (activeBlocked.size() > 16) std::sort(activeBlocked.begin(), activeBlocked.end());
	const bool hasBlocked = !activeBlocked.empty();
	auto blockedContains = [&activeBlocked](const Position& p) -> bool {
		if (activeBlocked.empty()) return false;
		const uint64_t k = positionKey(p);
		if (activeBlocked.size() <= 16) {
			for (uint64_t v : activeBlocked) if (v == k) return true;
			return false;
		}
		return std::binary_search(activeBlocked.begin(), activeBlocked.end(), k);
	};
	const bool hasExcluded = excludedArcs && !excludedArcs->empty();

	while (!heap.empty()) {
		std::pop_heap(heap.begin(), heap.end(), cmp);
		const auto [cost, current] = heap.back();
		heap.pop_back();
		if (cost != costs[current]) continue;
		if (expandedNodes) ++*expandedNodes;
		if (auto goal = goals.find(current); goal != goals.end()) {
			std::vector<PlayerBotTopologyPortal> portals;
			std::vector<uint32_t> nodes{current};
			for (uint32_t node = current; node != startNode; node = parents[node].node) {
				portals.push_back(parents[node].portal);
				nodes.push_back(parents[node].node);
			}
			std::reverse(portals.begin(), portals.end());
			std::reverse(nodes.begin(), nodes.end());
			const Position destination = goal->second;
			const double destDanger = destinationDangerFn ? destinationDangerFn(destination) : 0.0;
			const uint64_t finalDanger = uint64_t(dangerCosts[current]) + dangerCostFor(destDanger, 1000);
			return PlayerBotTopologyItinerary{destination, std::move(portals),
			    static_cast<uint32_t>(std::min<uint64_t>(finalDanger, UINT32_MAX)),
			    std::max(maximumDangers[current], destDanger), std::move(nodes)};
		}
		const auto& outgoing = graph.edges[current];
		const auto& endpointIds = graph.edgeEndpoints[current];
		for (size_t edgeIndex = 0; edgeIndex < outgoing.size(); ++edgeIndex) {
			const Edge& edge = outgoing[edgeIndex];
			if (hasExcluded && excludedArcs->count({current, edge.destinationNode})) continue;
			const auto& portal = edge.portal;
			if ((hasBlocked && (blockedContains(portal.approach) || blockedContains(portal.target) ||
			                    blockedContains(portal.destination))) ||
			    !portal.expectedLanding || portal.minimumLevel > playerLevel) continue;
			if (portal.action == PlayerBotTopologyPortalAction::UseRope && !canUseRope) continue;
			if (portal.action == PlayerBotTopologyPortalAction::UseShovel &&
			    !nav.canTraverseShovelPortal(portal.target, portal.itemId, canUseShovel,
			                                 canUseShovel ? nullptr : watched)) continue;
			const double approachDanger = endpointDanger ?
			    endpointDanger(endpointIds[edgeIndex].approach, portal.approach) : 0.0;
			if (approachDanger > risk.maximumHealthLossPerSecond) continue;
			const double destinationDanger = endpointDanger ?
			    endpointDanger(endpointIds[edgeIndex].destination, portal.destination) : 0.0;
			if (destinationDanger > risk.maximumHealthLossPerSecond) continue;
			const uint64_t edgeDanger =
			    uint64_t(dangerCostFor(approachDanger, topologyExposureMs)) +
			    dangerCostFor(destinationDanger, topologyExposureMs);
			const uint32_t danger = static_cast<uint32_t>(std::min<uint64_t>(edgeDanger, UINT32_MAX));
			const uint64_t next = cost + topologyEdgeMovementCost + danger;
			const uint32_t dest = edge.destinationNode;
			if (seen[dest] == stamp && next >= costs[dest]) continue;
			seen[dest] = stamp;
			costs[dest] = next;
			dangerCosts[dest] = static_cast<uint32_t>(std::min<uint64_t>(
			    uint64_t(dangerCosts[current]) + danger, UINT32_MAX));
			maximumDangers[dest] = std::max(maximumDangers[current],
			    std::max(approachDanger, destinationDanger));
			parents[dest] = Parent{current, portal};
			heap.emplace_back(next, dest);
			std::push_heap(heap.begin(), heap.end(), cmp);
		}
	}
	return std::nullopt;
}

uint64_t PlayerBotTopology::contentFingerprint(const std::vector<std::string>& filePaths)
{
	return playerbot::topologycache::fileFingerprint(filePaths);
}

bool PlayerBotTopology::saveCache(const std::string& cachePath, uint64_t fingerprint) const
{
	return playerbot::topologycache::save(
	    cachePath, fingerprint,
	    {graph_->minimumPosition, graph_->maximumPosition, components, graph_->walkNodes, nodeComponents,
	     graph_->edges, componentEdges, topologyPortals});
}

bool PlayerBotTopology::loadCache(const Map& map, const std::string& cachePath, uint64_t fingerprint)
{
	playerbot::topologycache::Snapshot snapshot;
	if (!playerbot::topologycache::load(cachePath, fingerprint, snapshot)) {
		return false;
	}

	invalidate();
	liveMap = &map;
	PlayerBotRouteChanges::setGeometryObserver([](Position position, bool all) {
		auto& index = PlayerBotTopology::instance().shortcutIndex;
		if (all) index.invalidate();
		else index.changed(position);
	});
	graph_->generation = topologyGeneration;
	graph_->minimumPosition = snapshot.minimumPosition;
	graph_->maximumPosition = snapshot.maximumPosition;
	components = snapshot.components;
	graph_->walkNodes = std::move(snapshot.walkNodes);
	nodeComponents = std::move(snapshot.nodeComponents);
	graph_->edges = std::move(snapshot.edges);
	componentEdges = std::move(snapshot.componentEdges);
	topologyPortals = std::move(snapshot.topologyPortals);
	buildReverseComponentEdges();
	buildPortalEndpointIndex();
	synchronizeShortcuts();
	return true;
}

bool PlayerBotTopology::buildOrLoad(const Map& map, const std::string& cachePath, uint64_t fingerprint)
{
	if (loadCache(map, cachePath, fingerprint)) {
		return true;
	}
	build(map);
	saveCache(cachePath, fingerprint);
	return false;
}

} // namespace playerbot
