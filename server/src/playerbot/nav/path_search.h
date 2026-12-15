#ifndef FS_PLAYERBOTPATHSEARCH_H
#define FS_PLAYERBOTPATHSEARCH_H

#include "playerbot/nav/navigation.h"

#include <algorithm>
#include <limits>
#include <queue>
#include <vector>

namespace playerbot {

// A dispatcher-owned frontier. Callbacks are borrowed for one advance only;
// no Player, Tile, or cost-policy closure survives a yield.
class PlayerBotPathSearch {
public:
	bool rejectTransientArc(double peak, double maximum) {
		if (playerBotNavigationPeakAccepts(maximum, peak)) return false;
		transientRiskRejected = true;
		transientRejectedPeak = std::max(transientRejectedPeak, peak);
		return true;
	}

	bool rejectUnsafeTransientEndpoints(const PlayerBotNavigationCostPolicy& policy) {
		if (result || !policy.transientHealthLossPerSecond) return false;
		const auto peak = playerBotNavigationRejectedEndpointPeak(start, goal,
		    std::min(maximumPeakDanger, policy.risk.maximumHealthLossPerSecond), policy.transientHealthLossPerSecond);
		if (!peak) return false;
		summary.transientRiskRejected = true;
		summary.maximumHealthLossPerSecond = *peak;
		result = PlayerBotNavigationResult::RiskRejected;
		return true;
	}

	struct Arc {
		PlayerBotNavigationStep step;
		uint32_t movement = 0;
		uint32_t danger = 0;
		double peak = 0;
	};
	PlayerBotPathSearch(Position start, PlayerBotNavigationGoal goal, uint64_t allowance, bool ordinaryOnly = false,
	                    bool sourceTree = false)
	    : start(start), goal(std::move(goal)), allowance(allowance), closest(start), ordinaryOnly(ordinaryOnly), sourceTree(sourceTree)
	{
		Slot& root = upsertSlot(key(start));
		root.cost = 0;
		open.push({0, 0, start});
	}

	// Zero-risk preparation excludes unsafe arcs during search, not after a
	// cheaper dangerous path has displaced a longer safe label. Other total
	// risk tolerances retain the existing post-search acceptance policy.
	void constrain(const PlayerBotNavigationRiskProfile& risk) {
		if (risk.requiresZeroRisk()) {
			maximumPeakDanger = 0;
			zeroDangerOnly = true;
		}
	}

	// Call with the same positional peak samples used by incoming arcs, before
	// expanding. This is independent of graph size and preserves unknown limits.
	template<class Sample>
	bool rejectUnsafeEndpoints(Sample sample) {
		if (result) return *result == PlayerBotNavigationResult::RiskRejected;
		const auto peak = playerBotNavigationRejectedEndpointPeak(start, goal, maximumPeakDanger, sample);
		if (!peak) return false;
		summary.maximumHealthLossPerSecond = *peak;
		result = PlayerBotNavigationResult::RiskRejected;
		return true;
	}

	// Only adjacent, same-floor moves and door uses may use a geometric
	// lower bound. In particular, a walk into a redirect is not ordinary.
	static bool ordinaryArc(const Position& from, const PlayerBotNavigationStep& step)
	{
		if (step.target.z != from.z || step.expectedPosition != step.target) return false;
		if (step.action == PlayerBotNavigationAction::Move) {
			const int dx = int(step.target.x) - from.x, dy = int(step.target.y) - from.y;
			switch (step.direction) {
				case DIRECTION_NORTH: return dx == 0 && dy == -1;
				case DIRECTION_EAST: return dx == 1 && dy == 0;
				case DIRECTION_SOUTH: return dx == 0 && dy == 1;
				case DIRECTION_WEST: return dx == -1 && dy == 0;
				case DIRECTION_NORTHEAST: return dx == 1 && dy == -1;
				case DIRECTION_NORTHWEST: return dx == -1 && dy == -1;
				case DIRECTION_SOUTHEAST: return dx == 1 && dy == 1;
				case DIRECTION_SOUTHWEST: return dx == -1 && dy == 1;
				default: return false;
			}
		}
		if (step.action != PlayerBotNavigationAction::UseDoor) return false;
		const auto dx = Position::getDistanceX(from, step.target);
		const auto dy = Position::getDistanceY(from, step.target);
		return dx <= 1 && dy <= 1 && (dx != 0 || dy != 0);
	}

	// nullopt means pending, not NodeLimit. The total allowance is independent
	// of slice size. Count queue pops too, so stale labels cannot monopolize a turn.
	template<class Expand, class Reached, class Distance>
	std::optional<PlayerBotNavigationResult> advance(uint64_t slice, Expand expand, Reached reached, Distance distance,
	                                                 uint32_t minimumStepCost = 0)
	{
		return advance(slice, expand, reached, distance, minimumStepCost,
		               [&](const Position& p) { return sourceTree ? 0u : (reached(p) ? 0u : minimumStepCost); });
	}

	// A goal search needs an admissible heuristic; a reusable source tree needs
	// a consistent one so every settled label remains final after retargeting.
	template<class Expand, class Reached, class Distance, class Heuristic>
	std::optional<PlayerBotNavigationResult> advance(uint64_t slice, Expand expand, Reached reached, Distance distance,
	                                                 uint32_t /*minimumStepCost*/, Heuristic heuristic)
	{
		if (result) return result;
		if (sourceTree && targetSettled()) return result = PlayerBotNavigationResult::Reached;
		while (slice-- && !open.empty() && expanded < allowance) {
			const auto current = open.top();
			open.pop();
			Slot* currentSlot = findSlot(key(current.position));
			if (!currentSlot || currentSlot->cost != current.cost) continue;
			++expanded;
			if (sourceTree) {
				currentSlot->settled = true;
			} else {
				if (distance(current.position) < distance(closest)) closest = current.position;
				if (reached(current.position)) {
					reconstruct(current.position, steps, summary);
					return result = PlayerBotNavigationResult::Reached;
				}
			}
			for (const auto& arc : expand(current.position)) {
				if ((ordinaryOnly && !ordinaryArc(current.position, arc.step)) ||
				    (zeroDangerOnly && arc.danger != 0) || !playerBotNavigationPeakAccepts(maximumPeakDanger, arc.peak)) continue;
				const Position to = arc.step.expectedPosition;
				const uint32_t cost = add(current.cost, add(arc.movement, arc.danger));
				const uint64_t toKey = key(to);
				Slot& slot = upsertSlot(toKey);
				if (slot.cost <= cost) continue;
				slot.cost = cost;
				slot.from = current.position;
				slot.movement = arc.movement;
				slot.danger = arc.danger;
				slot.peak = arc.peak;
				slot.step = CompactStep::from(arc.step);
				const uint32_t remaining = sourceTree && goal.positions.empty() ? 0u : heuristic(to);
				open.push({add(cost, remaining), cost, to});
			}
			// Expand the goal's outgoing arcs before stopping: a later target
			// must be able to continue through this node without re-expanding it.
			if (sourceTree && targetSettled()) return result = PlayerBotNavigationResult::Reached;
		}
		if (open.empty()) {
			result = transientRiskRejected ? PlayerBotNavigationResult::RiskRejected : PlayerBotNavigationResult::Unreachable;
			if (transientRiskRejected) {
				summary.transientRiskRejected = true;
				summary.maximumHealthLossPerSecond = transientRejectedPeak;
			}
		} else if (expanded >= allowance) result = PlayerBotNavigationResult::NodeLimit;
		return result;
	}

	// Change only queue priorities, not accumulated path evidence. A consistent
	// potential makes settled costs final even when the target changes. Check
	// the frontier bound before accepting a previously settled any-of target.
	template<class Heuristic>
	void retarget(PlayerBotNavigationGoal nextGoal, Heuristic heuristic) {
		goal = std::move(nextGoal);
		auto& nodes = open.entries();
		nodes.erase(std::remove_if(nodes.begin(), nodes.end(), [&](const Node& node) {
			const Slot* slot = findSlot(key(node.position));
			return !slot || slot->cost != node.cost;
		}), nodes.end());
		for (auto& node : nodes) node.estimate = add(node.cost, heuristic(node.position));
		open.rebuild();
		result.reset();
		summary = {};
	}

	// Queries do not consume the frontier. Only settled goals have final
	// costs; a merely discovered goal may still get cheaper later.
	// A source goal is valid even before the first advance (or with allowance 0).
	bool extract(const std::vector<Position>& goals, std::deque<PlayerBotNavigationStep>& outSteps,
	             PlayerBotNavigationCostSummary& outSummary, Position* reachedPosition = nullptr) const
	{
		outSteps.clear();
		outSummary = {};
		if (!sourceTree) return false;
		Position best;
		uint32_t bestCost = UINT32_MAX;
		bool found = false;
		for (const Position& candidate : goals) {
			const Slot* slot = findSlot(key(candidate));
			if (!slot || (candidate != start && !slot->settled)) continue;
			if (!found || slot->cost < bestCost) {
				best = candidate;
				bestCost = slot->cost;
				found = true;
			}
		}
		if (!found) return false;
		reconstruct(best, outSteps, outSummary);
		if (reachedPosition) *reachedPosition = best;
		return true;
	}

	bool settled(const Position& position) const {
		const Slot* slot = findSlot(key(position));
		return slot && (position == start || slot->settled);
	}

	// Conservative node/bucket estimate for sizing a shared request-local cache.
	size_t memoryBytes() const
	{
		return sizeof(*this) +
		    table.capacity() * sizeof(Slot) +
		    open.capacityBytes() * 2 + goal.positions.capacity() * sizeof(Position) +
		    steps.size() * sizeof(PlayerBotNavigationStep) * 2;
	}

	uint32_t frontierLowerCost(uint32_t minimumStepCost = 0) const {
		if (open.empty()) return UINT32_MAX;
		return open.top().estimate > minimumStepCost ? open.top().estimate - minimumStepCost : 0;
	}

	Position start;
	PlayerBotNavigationGoal goal;
	uint64_t allowance;
	uint64_t expanded = 0;
	Position closest;
	std::deque<PlayerBotNavigationStep> steps;
	PlayerBotNavigationCostSummary summary;
	std::optional<PlayerBotNavigationResult> result;
	bool ordinaryOnly = false;
	// Set before the first advance. An empty any-of goal floods all reachable
	// nodes; a nonempty goal stops once its cheapest settled target is proven.
	bool sourceTree = false;
	// Hunt searches use the whole live graph, including shortcuts that leave
	// the legacy rectangular bounds. Generic movement keeps those bounds.
	bool unbounded = false;
	// Hunt-only necessary safety condition; generic navigation is unrestricted.
	double maximumPeakDanger = std::numeric_limits<double>::infinity();
	bool zeroDangerOnly = false;

private:
	static constexpr uint64_t EmptyKey = std::numeric_limits<uint64_t>::max();
	static constexpr uint32_t UnsetCost = std::numeric_limits<uint32_t>::max();

	bool transientRiskRejected = false;
	double transientRejectedPeak = 0;
	struct Node {
		uint32_t estimate;
		uint32_t cost;
		Position position;
		bool operator>(const Node& other) const {
			return estimate != other.estimate ? estimate > other.estimate : cost < other.cost;
		}
	};
	// Trivially copyable step representation for local A* (which never emits
	// NpcTravel dialogue steps), avoiding std::vector<std::string> per tile.
	struct CompactStep {
		Position target;
		Position expectedPosition;
		uint16_t itemId = 0;
		uint16_t expectedItemId = 0;
		Direction direction = DIRECTION_NONE;
		PlayerBotNavigationAction action = PlayerBotNavigationAction::Move;
		bool topologyPortal = false;

		static CompactStep from(const PlayerBotNavigationStep& s) {
			return {s.target, s.expectedPosition, s.itemId, s.expectedItemId, s.direction, s.action, s.topologyPortal};
		}
		PlayerBotNavigationStep toStep() const {
			PlayerBotNavigationStep s;
			s.action = action;
			s.direction = direction;
			s.target = target;
			s.expectedPosition = expectedPosition;
			s.itemId = itemId;
			s.expectedItemId = expectedItemId;
			s.topologyPortal = topologyPortal;
			return s;
		}
	};
	struct Slot {
		uint64_t tileKey = EmptyKey;
		uint32_t cost = UnsetCost;
		uint32_t movement = 0;
		uint32_t danger = 0;
		double peak = 0;
		Position from;
		CompactStep step;
		bool settled = false;
	};
	struct Frontier : std::priority_queue<Node, std::vector<Node>, std::greater<Node>> {
		size_t capacityBytes() const { return this->c.capacity() * sizeof(Node); }
		std::vector<Node>& entries() { return this->c; }
		void rebuild() { std::make_heap(this->c.begin(), this->c.end(), this->comp); }
	};
	static size_t mixKey(uint64_t k) {
		k ^= k >> 30;
		k *= 0xbf58476d1ce4e5b9ULL;
		k ^= k >> 27;
		return static_cast<size_t>(k);
	}
	Slot* findSlot(uint64_t k) {
		if (table.empty()) return nullptr;
		const size_t mask = table.size() - 1;
		size_t idx = mixKey(k) & mask;
		while (true) {
			Slot& slot = table[idx];
			if (slot.tileKey == k) return &slot;
			if (slot.tileKey == EmptyKey) return nullptr;
			idx = (idx + 1) & mask;
		}
	}
	const Slot* findSlot(uint64_t k) const {
		if (table.empty()) return nullptr;
		const size_t mask = table.size() - 1;
		size_t idx = mixKey(k) & mask;
		while (true) {
			const Slot& slot = table[idx];
			if (slot.tileKey == k) return &slot;
			if (slot.tileKey == EmptyKey) return nullptr;
			idx = (idx + 1) & mask;
		}
	}
	Slot& upsertSlot(uint64_t k) {
		if ((tableCount + 1) * 10 >= table.size() * 6) {
			rehashTable(table.empty() ? 64 : table.size() * 2);
		}
		const size_t mask = table.size() - 1;
		size_t idx = mixKey(k) & mask;
		while (true) {
			Slot& slot = table[idx];
			if (slot.tileKey == k) return slot;
			if (slot.tileKey == EmptyKey) {
				slot.tileKey = k;
				slot.cost = UnsetCost;
				slot.settled = false;
				++tableCount;
				return slot;
			}
			idx = (idx + 1) & mask;
		}
	}
	void rehashTable(size_t newCapacity) {
		std::vector<Slot> old = std::move(table);
		table.assign(newCapacity, Slot{});
		const size_t mask = newCapacity - 1;
		for (const Slot& entry : old) {
			if (entry.tileKey == EmptyKey) continue;
			size_t idx = mixKey(entry.tileKey) & mask;
			while (table[idx].tileKey != EmptyKey) idx = (idx + 1) & mask;
			table[idx] = entry;
		}
	}
	bool targetSettled() const {
		if (goal.type != PlayerBotNavigationGoalType::AnyOf || goal.positions.empty()) return false;
		for (Position candidate : goal.positions) {
			const Slot* slot = findSlot(key(candidate));
			if (slot && (candidate == start || slot->settled) &&
			    (open.empty() || slot->cost <= open.top().estimate)) return true;
		}
		return false;
	}
	void reconstruct(Position goalPosition, std::deque<PlayerBotNavigationStep>& outSteps,
	                 PlayerBotNavigationCostSummary& outSummary) const
	{
		Position cursor = goalPosition;
		while (cursor != start) {
			const Slot* slot = findSlot(key(cursor));
			outSteps.push_front(slot->step.toStep());
			outSummary.movementCost = add(outSummary.movementCost, slot->movement);
			outSummary.dangerCost = add(outSummary.dangerCost, slot->danger);
			outSummary.maximumHealthLossPerSecond = std::max(outSummary.maximumHealthLossPerSecond, slot->peak);
			cursor = slot->from;
		}
	}
	static uint64_t key(Position p) { return (uint64_t(p.z) << 32) | (uint64_t(p.x) << 16) | p.y; }
	static uint32_t add(uint32_t a, uint32_t b) { return a > UINT32_MAX - b ? UINT32_MAX : a + b; }
	Frontier open;
	std::vector<Slot> table;
	size_t tableCount = 0;
};

} // namespace playerbot

#endif
