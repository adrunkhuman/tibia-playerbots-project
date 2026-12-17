#ifndef FS_PLAYERBOTSHORTCUTHEURISTIC_H
#define FS_PLAYERBOTSHORTCUTHEURISTIC_H

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <deque>
#include <limits>
#include <ostream>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "position.h"

namespace playerbot {

struct PlayerBotShortcut {
	Position source;
	Position destination;
	bool operator==(const PlayerBotShortcut& other) const {
		return source == other.source && destination == other.destination;
	}
};

// A down-floor redirect depends on flags/tiles below it. Retain every possible
// XY outcome even when those tiles are absent, so enabling an exit later needs
// no reverse-dependency scan. Tile::getFloorChangeDestination combines at most
// -1, -2, +1 per axis (the alternate early exits are included). Up redirects
// depend only on the source flags and use their exact summed offsets.
inline std::vector<PlayerBotShortcut> playerBotFloorShortcuts(
    Position source, bool down, int32_t xOffset, int32_t yOffset)
{
	std::vector<PlayerBotShortcut> result;
	if (down) {
		result.reserve(25);
		for (int32_t dx = -3; dx <= 1; ++dx) {
			for (int32_t dy = -3; dy <= 1; ++dy) {
				result.push_back({source, Position(uint16_t(source.x + dx), uint16_t(source.y + dy),
				                                  uint8_t(source.z + 1))});
			}
		}
	} else {
		result.push_back({source, Position(uint16_t(source.x + xOffset), uint16_t(source.y + yOffset),
		                                  uint8_t(source.z - 1))});
	}
	return result;
}

// Dispatcher-owned shortcut descriptions and an independent dirty set. Ordinary
// item churn must neither exhaust the route journal nor invalidate potentials.
// The callbacks return value descriptions only; no tile/player pointers survive.
class PlayerBotShortcutIndex {
public:
	static constexpr size_t maximumDirtyTiles = 65536;
	void changed(Position p) {
		if (rescan) return;
		dirty.insert(key(p));
		if (dirty.size() > maximumDirtyTiles) invalidate();
	}
	void invalidate() { rescan = true; dirty.clear(); }
	uint64_t revision() const { return version; }
	const std::vector<PlayerBotShortcut>& shortcuts() const { return flattened; }

	// scanAll calls its visitor once per map tile; describe also accepts an
	// absent coordinate and returns an empty vector for it.
	template<class ScanAll, class Describe>
	void refresh(ScanAll scanAll, Describe describe) {
		if (!rescan && dirty.empty()) return;
		bool different = false;
		if (rescan) {
			decltype(entries) replacement;
			scanAll([&](Position p) {
				auto value = describe(p);
				if (!value.empty()) replacement.emplace(key(p), std::move(value));
			});
			different = replacement != entries;
			entries = std::move(replacement);
			rescan = false;
		} else {
			for (uint64_t tile : dirty) {
				const Position p(uint16_t(tile >> 16), uint16_t(tile), uint8_t(tile >> 32));
				auto value = describe(p);
				auto it = entries.find(tile);
				if (it == entries.end() && value.empty()) continue;
				if (it != entries.end() && it->second == value) continue;
				different = true;
				if (value.empty()) entries.erase(tile);
				else entries[tile] = std::move(value);
			}
		}
		dirty.clear();
		if (!different) return;
		++version;
		flattened.clear();
		for (const auto& entry : entries) {
			flattened.insert(flattened.end(), entry.second.begin(), entry.second.end());
		}
	}

private:
	static uint64_t key(Position p) { return (uint64_t(p.z) << 32) | (uint64_t(p.x) << 16) | p.y; }
	bool rescan = true;
	uint64_t version = 0;
	std::unordered_set<uint64_t> dirty;
	std::unordered_map<uint64_t, std::vector<PlayerBotShortcut>> entries;
	std::vector<PlayerBotShortcut> flattened;
};

// Pure, immutable reverse potential on an obstacle-free, floor-collapsed grid.
// Every grid hop costs 10, NOT cellSize * 10. Projection of a real cardinal
// move takes at most one hop, a diagonal at most one (real cost 30), and a
// direct rope/ladder/shovel use at most two (real cost 20). Floor redirects
// and teleports are separate zero-cost directed edges, including each link
// of a chained floor redirect. Thus every real arc has a no-more-expensive
// relaxed path; reverse distances to any projected goal are lower bounds.
//
// Clamping outside the rectangle is nonexpansive. Opposite boundary cells
// are adjacent to accommodate uint16 coordinate wraparound in getNextPosition.
// These extra wrap edges are deliberately optimistic even on an interior box.
class PlayerBotShortcutHeuristic {
public:
	static constexpr uint32_t maximumCells = 1024 * 1024;

	struct PrebuiltGrid {
		Position boundsMin;
		Position boundsMax;
		uint32_t minX = 0, minY = 0, width = 0, height = 0, cellSize = 1;
		std::vector<uint32_t> incomingOffset;
		std::vector<uint32_t> incomingSources;

		static PrebuiltGrid build(const std::vector<PlayerBotShortcut>& shortcuts,
		                          Position minimum, Position maximum,
		                          uint32_t cellLimit = maximumCells) {
			PrebuiltGrid g;
			auto include = [&](Position p) {
				minimum.x = std::min(minimum.x, p.x);
				minimum.y = std::min(minimum.y, p.y);
				maximum.x = std::max(maximum.x, p.x);
				maximum.y = std::max(maximum.y, p.y);
			};
			for (const auto& shortcut : shortcuts) {
				include(shortcut.source);
				include(shortcut.destination);
			}
			g.boundsMin = minimum;
			g.boundsMax = maximum;
			g.cellSize = 1;
			for (;;) {
				g.minX = minimum.x / g.cellSize;
				g.minY = minimum.y / g.cellSize;
				g.width = maximum.x / g.cellSize - g.minX + 1;
				g.height = maximum.y / g.cellSize - g.minY + 1;
				if (uint64_t(g.width) * g.height <= cellLimit) break;
				g.cellSize *= 2;
			}
			const size_t totalCells = static_cast<size_t>(g.width) * g.height;
			g.incomingOffset.assign(totalCells + 1, 0);
			auto cellOf = [&](Position p) -> uint32_t {
				const uint32_t x = std::clamp(uint32_t(p.x) / g.cellSize, g.minX, g.minX + g.width - 1) - g.minX;
				const uint32_t y = std::clamp(uint32_t(p.y) / g.cellSize, g.minY, g.minY + g.height - 1) - g.minY;
				return y * g.width + x;
			};
			for (const auto& shortcut : shortcuts) {
				const uint32_t from = cellOf(shortcut.source), to = cellOf(shortcut.destination);
				if (from != to) ++g.incomingOffset[to + 1];
			}
			for (size_t i = 0; i < totalCells; ++i) {
				g.incomingOffset[i + 1] += g.incomingOffset[i];
			}
			g.incomingSources.resize(g.incomingOffset[totalCells]);
			std::vector<uint32_t> cursor = g.incomingOffset;
			for (const auto& shortcut : shortcuts) {
				const uint32_t from = cellOf(shortcut.source), to = cellOf(shortcut.destination);
				if (from != to) g.incomingSources[cursor[to]++] = from;
			}
			return g;
		}
	};

	PlayerBotShortcutHeuristic(const std::vector<Position>& goals,
	                           const PrebuiltGrid& grid) {
		if (goals.empty() || grid.width == 0 || grid.height == 0) return;
		minX = grid.minX;
		minY = grid.minY;
		width = grid.width;
		height = grid.height;
		cellSize = grid.cellSize;
		runBfs(goals, grid.incomingOffset, grid.incomingSources);
	}

	PlayerBotShortcutHeuristic(const std::vector<Position>& goals,
	                          const std::vector<PlayerBotShortcut>& shortcuts,
	                          Position minimum, Position maximum,
	                          uint32_t cellLimit = maximumCells) {
		if (goals.empty()) return;
		auto include = [&](Position p) {
			minimum.x = std::min(minimum.x, p.x);
			minimum.y = std::min(minimum.y, p.y);
			maximum.x = std::max(maximum.x, p.x);
			maximum.y = std::max(maximum.y, p.y);
		};
		for (Position goal : goals) include(goal);
		for (const auto& shortcut : shortcuts) {
			include(shortcut.source);
			include(shortcut.destination);
		}
		for (;;) {
			minX = minimum.x / cellSize;
			minY = minimum.y / cellSize;
			width = maximum.x / cellSize - minX + 1;
			height = maximum.y / cellSize - minY + 1;
			if (uint64_t(width) * height <= cellLimit) break;
			cellSize *= 2;
		}
		const size_t totalCells = static_cast<size_t>(width) * height;
		std::vector<uint32_t> incomingOffset(totalCells + 1, 0);
		for (const auto& shortcut : shortcuts) {
			const uint32_t from = node(shortcut.source), to = node(shortcut.destination);
			if (from != to) ++incomingOffset[to + 1];
		}
		for (size_t i = 0; i < totalCells; ++i) {
			incomingOffset[i + 1] += incomingOffset[i];
		}
		std::vector<uint32_t> incomingSources(incomingOffset[totalCells]);
		std::vector<uint32_t> incomingCursor = incomingOffset;
		for (const auto& shortcut : shortcuts) {
			const uint32_t from = node(shortcut.source), to = node(shortcut.destination);
			if (from != to) incomingSources[incomingCursor[to]++] = from;
		}
		runBfs(goals, incomingOffset, incomingSources);
	}

	uint32_t estimate(Position position) const {
		return costs.empty() ? 0 : costs[node(position)] * 10;
	}
	size_t cellCount() const { return costs.size(); }
	uint32_t resolution() const { return cellSize; }

private:
	void runBfs(const std::vector<Position>& goals,
	            const std::vector<uint32_t>& incomingOffset,
	            const std::vector<uint32_t>& incomingSources) {
		const size_t totalCells = static_cast<size_t>(width) * height;
		costs.assign(totalCells, UINT32_MAX);
		// Layered 0-1 BFS: weight-0 shortcut relaxations stay in curLayer at
		// distance d; weight-1 grid moves go into nextLayer at distance d+1.
		std::vector<uint32_t> curLayer;
		std::vector<uint32_t> nextLayer;
		curLayer.reserve(1024);
		nextLayer.reserve(1024);
		for (Position goal : goals) {
			const uint32_t index = node(goal);
			if (costs[index] == 0) continue;
			costs[index] = 0;
			curLayer.push_back(index);
		}
		uint32_t dist = 0;
		while (!curLayer.empty()) {
			const uint32_t nextDist = dist + 1;
			while (!curLayer.empty()) {
				const uint32_t current = curLayer.back();
				curLayer.pop_back();
				if (costs[current] != dist) continue;
				for (uint32_t edge = incomingOffset[current], end = incomingOffset[current + 1]; edge < end; ++edge) {
					const uint32_t src = incomingSources[edge];
					if (dist < costs[src]) {
						costs[src] = dist;
						curLayer.push_back(src);
					}
				}
				const uint32_t x = current % width, y = current / width;
				const uint32_t xs[] = {x == 0 ? width - 1 : x - 1, x, x + 1 == width ? 0 : x + 1};
				const uint32_t ys[] = {y == 0 ? height - 1 : y - 1, y, y + 1 == height ? 0 : y + 1};
				for (uint32_t ny : ys) {
					const uint32_t row = ny * width;
					for (uint32_t nx : xs) {
						const uint32_t next = row + nx;
						if (nextDist < costs[next]) {
							costs[next] = nextDist;
							nextLayer.push_back(next);
						}
					}
				}
			}
			curLayer.swap(nextLayer);
			++dist;
		}
	}

	uint32_t node(Position p) const {
		const uint32_t x = std::clamp(uint32_t(p.x) / cellSize, minX, minX + width - 1) - minX;
		const uint32_t y = std::clamp(uint32_t(p.y) / cellSize, minY, minY + height - 1) - minY;
		return y * width + x;
	}
	uint32_t minX = 0, minY = 0, width = 0, height = 0, cellSize = 1;
	std::vector<uint32_t> costs;
};

} // namespace playerbot

#endif
