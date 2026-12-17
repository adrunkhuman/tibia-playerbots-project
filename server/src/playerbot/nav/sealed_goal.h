#ifndef FS_PLAYERBOTSEALEDGOAL_H
#define FS_PLAYERBOTSEALEDGOAL_H

#include <cstddef>
#include <cstdint>
#include <functional>
#include <ostream>
#include <unordered_set>
#include <vector>

#include "position.h"

namespace playerbot {

// Temporary blockers, such as a crowd around a shopkeeper, can wall in a goal
// that is otherwise reachable. A search from the source only learns this after
// flooding everything on its own side, so flood backwards from the goals first.
//
// Returns the closed same-floor pocket around `goals`, or an empty vector when
// the pocket contains `source` or exceeds `maximumTiles`. `passable` must accept
// every tile a walker could stand on or open, so errors only enlarge the pocket.
// The caller must still rule out entries from other floors and teleports.
template<typename PassableFn>
std::vector<Position> playerBotSealedGoalPocket(const std::vector<Position>& goals, const Position& source,
                                                size_t maximumTiles, PassableFn&& passable)
{
	struct Hash {
		size_t operator()(const Position& p) const {
			return (size_t(p.z) << 32) ^ (size_t(p.x) << 16) ^ p.y;
		}
	};
	std::vector<Position> pocket;
	std::unordered_set<Position, Hash> seen;
	for (const Position& goal : goals) {
		if (seen.insert(goal).second) pocket.push_back(goal);
	}
	for (size_t i = 0; i < pocket.size(); ++i) {
		const Position current = pocket[i];
		if (current == source || pocket.size() > maximumTiles) return {};
		for (int dx = -1; dx <= 1; ++dx) {
			for (int dy = -1; dy <= 1; ++dy) {
				const int x = int(current.x) + dx, y = int(current.y) + dy;
				if ((!dx && !dy) || x < 0 || y < 0 || x > 0xFFFF || y > 0xFFFF) continue;
				const Position next(static_cast<uint16_t>(x), static_cast<uint16_t>(y), current.z);
				// The source may itself be listed as occupied by its own walker.
				if ((next == source || passable(next)) && seen.insert(next).second) pocket.push_back(next);
			}
		}
	}
	return pocket;
}

} // namespace playerbot

#endif
