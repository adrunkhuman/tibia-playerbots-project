#include "playerbot/nav/sealed_goal.h"

#include <algorithm>
#include <cassert>
#include <iostream>
#include <string>

using namespace playerbot;

namespace {

// '#' wall, 'B' bot, 'G' goal, 'S' source, '.' floor
std::vector<Position> pocketOf(const std::vector<std::string>& rows, size_t maximumTiles = 64)
{
	std::vector<Position> goals;
	Position source;
	for (size_t y = 0; y < rows.size(); ++y) {
		for (size_t x = 0; x < rows[y].size(); ++x) {
			const Position p(100 + x, 100 + y, 7);
			if (rows[y][x] == 'G') goals.push_back(p);
			if (rows[y][x] == 'S') source = p;
		}
	}
	return playerBotSealedGoalPocket(goals, source, maximumTiles, [&](const Position& p) {
		const size_t x = p.x - 100, y = p.y - 100;
		// Off-map is open ground: an unwalled goal must look reachable.
		if (p.x < 100 || p.y < 100 || y >= rows.size() || x >= rows[y].size()) return true;
		// 'S' is occupied by its own walker, so the helper must special-case it.
		return rows[y][x] == '.' || rows[y][x] == 'G';
	});
}

} // namespace

int main()
{
	// A crowd closes the only doorway.
	assert(pocketOf({"#####", "#G..#", "##B##", "..S.."}).size() == 3);
	// One free tile in the crowd keeps the goal open.
	assert(pocketOf({"#####", "#G..#", "##.##", "..S.."}).empty());
	// Diagonal gaps are walkable.
	assert(pocketOf({"####", "#GB#", "#B.#", "##S#"}).empty());
	// The source stands inside the pocket, so nothing separates it from the goal.
	assert(pocketOf({"#####", "#G.S#", "##B##"}).empty());
	// Either goal being open defeats the proof.
	assert(pocketOf({"#####", "#GB.#", "#BB.#", "###.#", "SG..."}).empty());
	assert(pocketOf({"#######", "#GB.BG#", "#BB.BB#", "###S###"}).size() == 2);
	// The flood stays bounded: too large a pocket is inconclusive.
	assert(pocketOf({"#####", "#G..#", "##B##", "..S.."}, 2).empty());
	std::cout << "sealed goal contracts passed\n";
}
