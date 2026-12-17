/** Shared static coarse topology for playerbot route planning. */
#ifndef FS_PLAYERBOTTOPOLOGY_H
#define FS_PLAYERBOTTOPOLOGY_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <ostream>
#include <set>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

#include "position.h"
#include "playerbot/nav/route_changes.h"
#include "playerbot/nav/shortcut_heuristic.h"

class Map;
namespace playerbot {

class PlayerBotNavSnapshot;
struct PlayerBotNavigationGoal;
struct PlayerBotNavigationCostPolicy;
struct PlayerBotNavigationRiskProfile;

// A snapshot owns only values. valid()/estimate() synchronize pending map
// notifications; ordinary changes retain validity. After a shortcut change,
// restart the search with a fresh snapshot (including its queued priorities).
class PlayerBotTopologyHeuristic {
	friend class PlayerBotTopology;
public:
	bool valid() const;
	uint32_t estimate(Position position) const;
private:
	std::shared_ptr<const PlayerBotShortcutHeuristic> potential;
	uint64_t generation = 0, shortcutRevision = 0;
};

class PlayerBotTopologyDistances {
	friend class PlayerBotTopology;

	private:
		std::vector<uint32_t> costs;
		uint64_t generation = 0;
};

class PlayerBotTopologyReachability {
	friend class PlayerBotTopology;

	private:
		std::vector<uint8_t> components;
		uint64_t generation = 0;
};

enum class PlayerBotTopologyPortalAction : uint8_t {
	Move,
	Use,
	UseDoor,
	UseRope,
	UseShovel,
};

struct PlayerBotTopologyPortal {
	Position approach;
	Position target;
	Position destination;
	Direction direction = DIRECTION_NONE;
	PlayerBotTopologyPortalAction action = PlayerBotTopologyPortalAction::Move;
	uint16_t itemId = 0;
	uint16_t expectedItemId = 0;
	uint32_t minimumLevel = 0;
	// Ladders and rope spots land on the first free tile in the script's order.
	// Edges to later landings keep connectivity verdicts safe, but a route over
	// one fails live validation every time, so itineraries use only this one.
	bool expectedLanding = true;
};

struct PlayerBotTopologyRoute {
	Position waypoint;
	std::optional<PlayerBotTopologyPortal> portal;
	uint32_t dangerCost = 0;
	double maximumHealthLossPerSecond = 0;
};

struct PlayerBotTopologyItinerary {
	Position destination;
	std::vector<PlayerBotTopologyPortal> portals;
	uint32_t dangerCost = 0;
	double maximumHealthLossPerSecond = 0;
	// Includes the start and destination nodes, even for a zero-crossing route.
	std::vector<uint32_t> nodes;
};

struct PlayerBotTopologyEdge {
	uint32_t destinationNode = 0;
	PlayerBotTopologyPortal portal;
};

struct PlayerBotTopologyEdgeEndpoints {
	uint32_t approach = 0;
	uint32_t destination = 0;
};

// Immutable topology snapshot shared lock-free with planning worker threads.
// Replaced only on topology build/load/invalidate on the dispatcher.
struct PlayerBotTopologyGraph {
	uint64_t generation = 0;
	Position minimumPosition;
	Position maximumPosition;
	std::unordered_map<uint64_t, uint32_t> walkNodes;
	std::vector<std::vector<PlayerBotTopologyEdge>> edges;
	std::vector<Position> portalEndpoints;
	std::vector<std::vector<PlayerBotTopologyEdgeEndpoints>> edgeEndpoints;
	std::vector<PlayerBotShortcut> shortcuts;
	uint64_t shortcutRevision = 0;
	PlayerBotRouteChanges::TileSet portalTiles;

	std::optional<uint32_t> walkNode(const Position& position) const {
		const uint64_t key = (static_cast<uint64_t>(position.z) << 32) |
		                     (static_cast<uint64_t>(position.x) << 16) | position.y;
		const auto it = walkNodes.find(key);
		return it == walkNodes.end() ? std::nullopt : std::optional<uint32_t>(it->second);
	}
};
struct PlayerBotTopologyComponentEdge {
	uint32_t destination = 0;
	PlayerBotTopologyPortal portal;
};

struct PlayerBotTopologyComponentArc {
	uint32_t source = 0;
	uint32_t destination = 0;
	bool unconditional = false;
};

inline std::vector<uint32_t> playerBotTopologyBidirectionalComponents(
    uint32_t nodeCount, const std::vector<PlayerBotTopologyComponentArc>& arcs)
{
	std::vector<uint32_t> parents(nodeCount);
	for (uint32_t node = 0; node < nodeCount; ++node) parents[node] = node;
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
	auto join = [&parents, &findRoot](uint32_t left, uint32_t right) {
		left = findRoot(left);
		right = findRoot(right);
		if (left != right) parents[right] = left;
	};
	std::set<std::pair<uint32_t, uint32_t>> unconditional;
	for (const PlayerBotTopologyComponentArc& arc : arcs) {
		if (arc.unconditional && arc.source < nodeCount && arc.destination < nodeCount) {
			unconditional.emplace(arc.source, arc.destination);
		}
	}
	for (const auto& [source, destination] : unconditional) {
		if (unconditional.find({destination, source}) != unconditional.end()) join(source, destination);
	}
	for (uint32_t node = 0; node < nodeCount; ++node) parents[node] = findRoot(node);
	return parents;
}

class PlayerBotTopology
{
	public:
		static PlayerBotTopology& instance();
		~PlayerBotTopology();

		void build(const Map& map);
		// Loads a fingerprint-matched binary cache if available; otherwise builds
		// from `map` and atomically writes the cache. Returns true on cache hit.
		bool buildOrLoad(const Map& map, const std::string& cachePath, uint64_t contentFingerprint);
		bool loadCache(const Map& map, const std::string& cachePath, uint64_t contentFingerprint);
		bool saveCache(const std::string& cachePath, uint64_t contentFingerprint) const;
		static uint64_t contentFingerprint(const std::vector<std::string>& filePaths);
		void invalidate();
		PlayerBotTopologyHeuristic heuristicTo(const std::vector<Position>& exactGoals) const;
		// Lower bound on movement cost FROM start, with extra directed shortcuts
		// such as NPC travel. The relaxed grid is symmetric, so reversing every
		// shortcut turns the reverse potential into a forward one.
		PlayerBotTopologyHeuristic heuristicFrom(const Position& start,
		                                         const std::vector<PlayerBotShortcut>& extraShortcuts) const;
		std::optional<uint32_t> walkNode(const Position& position) const;
		// Directed adjacency for graph-hop corridor expansion. References and
		// node IDs remain valid only until the next topology build/invalidation.
		const std::vector<PlayerBotTopologyEdge>& outgoing(uint32_t node) const;
		std::optional<uint32_t> walkComponent(const Position& position) const;
		bool sameWalkComponent(const Position& left, const Position& right) const;
		bool sameWalkNode(const Position& left, const Position& right) const;
		std::optional<PlayerBotTopologyRoute> route(const Position& start, const Position& destination,
		                                                const std::set<Position>& blockedPositions,
		                                                bool canUseRope = true, bool canUseShovel = true,
		                                                uint32_t playerLevel = std::numeric_limits<uint32_t>::max(),
		                                                const PlayerBotNavigationCostPolicy* costPolicy = nullptr,
		                                                uint64_t* expandedNodes = nullptr) const;
		// Retain the full sequence of crossings; an empty sequence means the
		// selected destination is in the starting walk piece.
		std::optional<PlayerBotTopologyItinerary> routeToAny(
		    const Position& start, const std::vector<Position>& destinations,
		    const std::set<Position>& blockedPositions, bool canUseRope = true, bool canUseShovel = true,
		    uint32_t playerLevel = std::numeric_limits<uint32_t>::max(),
		    const PlayerBotNavigationCostPolicy* costPolicy = nullptr, uint64_t* expandedNodes = nullptr,
		    const std::set<std::pair<uint32_t, uint32_t>>* excludedArcs = nullptr) const;
		PlayerBotTopologyDistances distancesFrom(const Position& start, bool canUseRope = true,
		                                               bool canUseShovel = true,
		                                               uint32_t playerLevel = std::numeric_limits<uint32_t>::max(),
		                                               uint64_t* expandedNodes = nullptr) const;
		std::shared_ptr<const PlayerBotTopologyDistances> cachedDistancesFrom(
		    const Position& start, bool canUseRope = true, bool canUseShovel = true,
		    uint32_t playerLevel = std::numeric_limits<uint32_t>::max(),
		    uint64_t* expandedNodes = nullptr) const;
		std::optional<uint32_t> distanceTo(const PlayerBotTopologyDistances& distances,
		                                   const Position& destination) const;
		std::optional<uint32_t> distanceTo(const PlayerBotTopologyDistances& distances,
		                                   const PlayerBotNavigationGoal& goal) const;
		std::shared_ptr<const PlayerBotTopologyReachability> reachabilityFrom(
		    const Position& start, bool canUseRope = true, bool canUseShovel = true,
		    uint32_t playerLevel = std::numeric_limits<uint32_t>::max()) const;
		std::shared_ptr<const PlayerBotTopologyReachability> reverseReachabilityTo(
		    const Position& target, bool canUseRope = true, bool canUseShovel = true,
		    uint32_t playerLevel = std::numeric_limits<uint32_t>::max()) const;
		bool reachable(const PlayerBotTopologyReachability& reachability, const Position& destination) const;
		const std::vector<PlayerBotTopologyPortal>& portals() const { return topologyPortals; }
		size_t tileCount() const { return graph_ ? graph_->walkNodes.size() : 0; }
		uint32_t componentCount() const { return components; }
		uint32_t nodeCount() const { return graph_ ? static_cast<uint32_t>(graph_->edges.size()) : 0; }
		uint64_t generation() const { return topologyGeneration; }

		// Dispatcher-only: returns an immutable topology snapshot (with current
		// shortcuts synced) safe to pass to background planning worker threads.
		std::shared_ptr<const PlayerBotTopologyGraph> snapshotGraph() const;

		// Thread-safe coarse queries operating purely on immutable snapshots.
		static PlayerBotTopologyDistances distancesFromGraph(
		    const PlayerBotTopologyGraph& graph, const PlayerBotNavSnapshot& nav,
		    const Position& start, bool canUseRope, bool canUseShovel, uint32_t playerLevel,
		    uint64_t* expandedNodes = nullptr, PlayerBotRouteChanges::TileSet* watched = nullptr);
		static std::optional<uint32_t> distanceToGraph(
		    const PlayerBotTopologyGraph& graph, const PlayerBotTopologyDistances& distances,
		    const Position& destination);
		static std::optional<PlayerBotTopologyItinerary> routeToAnyGraph(
		    const PlayerBotTopologyGraph& graph, const PlayerBotNavSnapshot& nav,
		    const Position& start, const std::vector<Position>& destinations,
		    const std::vector<uint64_t>& blockedKeys, bool canUseRope, bool canUseShovel,
		    uint32_t playerLevel, const PlayerBotNavigationRiskProfile& risk,
		    uint32_t topologyExposureMs,
		    const std::function<double(uint32_t, const Position&)>& endpointDanger,
		    const std::function<double(const Position&)>& destinationDanger,
		    uint64_t* expandedNodes = nullptr,
		    const std::set<std::pair<uint32_t, uint32_t>>* excludedArcs = nullptr,
		    PlayerBotRouteChanges::TileSet* watched = nullptr);

	private:
		friend class PlayerBotTopologyHeuristic;
		using Edge = PlayerBotTopologyEdge;
		using EdgeEndpoints = PlayerBotTopologyEdgeEndpoints;
		struct HeuristicCacheEntry {
			uint64_t generation = 0;
			uint64_t shortcutRevision = 0;
			std::vector<Position> goals;
			std::shared_ptr<const PlayerBotShortcutHeuristic> potential;
		};
		struct RouteCacheKey {
			uint32_t startNode = 0;
			uint32_t destNode = 0;
			uint32_t playerLevel = 0;
			bool canUseRope = false;
			bool canUseShovel = false;
			uint64_t dangerIdentity = 0;
			uint64_t dangerVersion = 0;
			uint64_t dynamicIdentity = 0;
			uint32_t topologyExposureMs = 0;
			uint64_t riskCostBits = 0;
			bool operator==(const RouteCacheKey& o) const {
				return startNode == o.startNode && destNode == o.destNode && playerLevel == o.playerLevel &&
				       canUseRope == o.canUseRope && canUseShovel == o.canUseShovel &&
				       dangerIdentity == o.dangerIdentity && dangerVersion == o.dangerVersion &&
				       dynamicIdentity == o.dynamicIdentity &&
				       topologyExposureMs == o.topologyExposureMs && riskCostBits == o.riskCostBits;
			}
		};
		struct RouteCacheKeyHash {
			size_t operator()(const RouteCacheKey& k) const {
				uint64_t h = (uint64_t(k.startNode) << 32) | k.destNode;
				h ^= uint64_t(k.playerLevel) * 0x9e3779b97f4a7c15ULL;
				h ^= k.dangerIdentity * 0xbf58476d1ce4e5b9ULL;
				h ^= k.dangerVersion * 0x94d049bb133111ebULL;
				h ^= k.dynamicIdentity * 0x2545f4914f6cdd1dULL;
				h ^= k.riskCostBits ^ (uint64_t(k.topologyExposureMs) << 2) ^ (k.canUseRope ? 1ULL : 0ULL) ^ (k.canUseShovel ? 2ULL : 0ULL);
				return PlayerBotRouteChanges::mixTile(h);
			}
		};
		struct CachedRouteValue {
			bool found = false;
			PlayerBotTopologyPortal firstPortal;
			uint32_t pathDangerCost = 0;
			double pathMaxDanger = 0;
		};
		void synchronizeShortcuts() const;
		void syncShovelCache() const;
		void buildPortalEndpointIndex();
		void buildReverseComponentEdges();
		mutable PlayerBotShortcutIndex shortcutIndex;
		using ComponentEdge = PlayerBotTopologyComponentEdge;

		const Map* liveMap = nullptr;
		std::shared_ptr<PlayerBotTopologyGraph> graph_ = std::make_shared<PlayerBotTopologyGraph>();
		std::vector<uint32_t> nodeComponents;
		std::vector<std::vector<ComponentEdge>> componentEdges;
		std::vector<std::vector<ComponentEdge>> reverseComponentEdges;
		mutable PlayerBotRouteChanges::TileSet shovelTiles_;
		mutable std::unordered_map<uint64_t, uint16_t> shovelLiveItemId_;
		mutable uint64_t shovelEpoch_ = std::numeric_limits<uint64_t>::max();
		mutable uint64_t shovelRevision_ = 0;
		mutable uint64_t shovelVersion_ = 1;
		mutable std::unordered_map<RouteCacheKey, CachedRouteValue, RouteCacheKeyHash> routeCache_;
		mutable uint64_t routeCacheShovelVersion_ = 0;
		mutable std::map<std::tuple<uint32_t, bool, bool, uint32_t>,
		                 std::weak_ptr<const PlayerBotTopologyReachability>> reachabilityCache;
		mutable std::map<std::tuple<uint32_t, bool, bool, uint32_t>,
		                 std::weak_ptr<const PlayerBotTopologyReachability>> reverseReachabilityCache;
		mutable std::map<std::tuple<uint32_t, bool, bool, uint32_t>,
		                 std::shared_ptr<const PlayerBotTopologyDistances>> distancesCache;
		mutable std::vector<HeuristicCacheEntry> heuristicToCache;
		std::vector<PlayerBotTopologyPortal> topologyPortals;
		uint32_t components = 0;
		uint64_t topologyGeneration = 0;
};

} // namespace playerbot

#endif
