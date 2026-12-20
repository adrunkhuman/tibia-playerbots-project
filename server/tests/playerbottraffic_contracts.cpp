// Passage traffic policy (#364) and congestion memory (#363): pure geometry,
// role symmetry, queue propagation, throttling, and a small multi-bot simulation.
#include "playerbot/nav/traffic_awareness.h"

#include <cassert>
#include <deque>
#include <iostream>
#include <map>
#include <set>

using namespace playerbot;
using namespace std::chrono_literals;

namespace {
using Role = PlayerBotPassageRole;

struct Grid {
	std::set<Position> tiles;
	std::map<Position, uint32_t> occupants;

	void rect(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1)
	{
		for (uint16_t x = x0; x <= x1; ++x) for (uint16_t y = y0; y <= y1; ++y) tiles.insert(Position(x, y, 7));
	}
	auto walkable() const { return [this](const Position& p) { return tiles.count(p) != 0; }; }
	auto occupied(uint32_t self) const
	{
		return [this, self](const Position& p) {
			const auto it = occupants.find(p);
			return it != occupants.end() && it->second != self;
		};
	}
};

// The Ebenizer bank shape: an open room, a one-tile corridor, a dead end.
Grid bank()
{
	Grid grid;
	grid.rect(100, 96, 106, 100);
	grid.rect(103, 101, 103, 104);
	return grid;
}

Position at(uint16_t x, uint16_t y) { return Position(x, y, 7); }

void geometry()
{
	Grid grid = bank();
	const auto walkable = grid.walkable();
	for (uint16_t y = 101; y <= 104; ++y) assert(playerBotPassageNarrow(at(103, y), walkable));
	assert(!playerBotPassageNarrow(at(103, 100), walkable)); // Corridor mouth is open room.
	assert(!playerBotPassageNarrow(at(100, 96), walkable));  // Room corner.
	assert(!playerBotPassageNarrow(at(103, 98), walkable));

	// A doorway in a wall is narrow; the room tile behind it is not.
	Grid door;
	door.rect(10, 10, 14, 12);
	door.rect(10, 14, 14, 16);
	door.tiles.insert(at(12, 13));
	assert(playerBotPassageNarrow(at(12, 13), door.walkable()));
	assert(!playerBotPassageNarrow(at(12, 14), door.walkable()));
	assert(!playerBotPassageNarrow(at(12, 12), door.walkable()));

	// Two tiles wide lets walkers pass.
	Grid wide;
	wide.rect(20, 20, 21, 30);
	assert(!playerBotPassageNarrow(at(20, 25), wide.walkable()));

	const auto passage = playerBotPassageTiles({at(103, 102), at(103, 103)}, walkable);
	assert(passage.size() == 4);
	assert(playerBotPassageTiles({at(103, 98), at(103, 99)}, walkable).empty());
}

void bankRoles()
{
	Grid grid = bank();
	// A leaves the dead end; B, C, D queue behind each other to enter.
	const uint32_t a = 4, b = 3, c = 2, d = 1;
	grid.occupants = {{at(103, 104), a}, {at(103, 103), b}, {at(103, 102), c}, {at(103, 101), d}};
	const auto walkable = grid.walkable();
	auto retreat = [&](const Position& from, const Position& front, uint32_t self) {
		return playerBotPassageRetreat(from, front, walkable, grid.occupied(self));
	};
	assert(!retreat(at(103, 104), at(103, 103), a));
	assert(retreat(at(103, 103), at(103, 104), b) == 3u);

	auto role = [&](uint32_t self, const Position& selfAt, uint32_t other, const Position& otherAt, Direction facing) {
		return playerBotPassageRole({self, other, selfAt, otherAt, facing,
		    retreat(selfAt, otherAt, self), retreat(otherAt, selfAt, other)});
	};
	// The leaver proceeds even though its id is the highest; B gives way.
	assert(role(a, at(103, 104), b, at(103, 103), DIRECTION_SOUTH) == Role::Proceed);
	assert(role(b, at(103, 103), a, at(103, 104), DIRECTION_NORTH) == Role::GiveWay);
	// B now faces north to back off. C reads that as opposing and gives way too,
	// because B cannot back off towards the dead end.
	assert(role(c, at(103, 102), b, at(103, 103), DIRECTION_NORTH) == Role::GiveWay);
	assert(role(b, at(103, 103), c, at(103, 102), DIRECTION_SOUTH) == Role::Proceed);
	assert(role(d, at(103, 101), c, at(103, 102), DIRECTION_NORTH) == Role::GiveWay);
	// Before anyone turns, a player facing away reads as a queue, not a conflict.
	assert(role(b, at(103, 103), a, at(103, 104), DIRECTION_SOUTH) == Role::Queue);
	assert(role(c, at(103, 102), b, at(103, 103), DIRECTION_SOUTH) == Role::Queue);

	// D backs out to a tile that does not touch the corridor.
	const auto passage = playerBotPassageTiles({at(103, 101), at(103, 102)}, walkable);
	const auto path = playerBotPassageHoldPath(at(103, 101), at(103, 102), passage, walkable, grid.occupied(d));
	assert(path && !path->empty() && path->front() == at(103, 100));
	for (const Position& tile : passage) assert(!traffic::adjacent(path->back(), tile));
	// From the hold tile there is nothing left to do.
	auto held = playerBotPassageHoldPath(path->back(), at(103, 102), passage, walkable, grid.occupied(d));
	assert(held && held->empty());
	// An occupied hold tile is skipped for the next free one.
	grid.occupants[path->back()] = 9;
	const auto other = playerBotPassageHoldPath(at(103, 101), at(103, 102), passage, walkable, grid.occupied(d));
	assert(other && !other->empty() && other->back() != path->back());
}

void tieBreakIsSymmetric()
{
	// Head-on in the middle of a corridor between two rooms: equal retreats.
	Grid grid;
	grid.rect(0, 0, 4, 4);
	grid.rect(10, 0, 14, 4);
	grid.rect(5, 2, 9, 2);
	const Position left = at(7, 2), right = at(8, 2);
	for (const auto& [low, high] : {std::pair<uint32_t, uint32_t>{5, 6}, {6, 5}}) {
		grid.occupants = {{left, low}, {right, high}};
		const auto walkable = grid.walkable();
		const auto leftRetreat = playerBotPassageRetreat(left, right, walkable, grid.occupied(low));
		const auto rightRetreat = playerBotPassageRetreat(right, left, walkable, grid.occupied(high));
		assert(leftRetreat == 3u && rightRetreat == 2u);
		const Role leftRole = playerBotPassageRole({low, high, left, right, DIRECTION_WEST, leftRetreat, rightRetreat});
		const Role rightRole = playerBotPassageRole({high, low, right, left, DIRECTION_EAST, rightRetreat, leftRetreat});
		// The shorter retreat gives way whatever the ids.
		assert(leftRole == Role::Proceed && rightRole == Role::GiveWay);
	}
	for (const auto& [self, other] : {std::pair<uint32_t, uint32_t>{5, 6}, {6, 5}}) {
		const Role mine = playerBotPassageRole({self, other, left, right, DIRECTION_WEST, 2u, 2u});
		const Role theirs = playerBotPassageRole({other, self, right, left, DIRECTION_EAST, 2u, 2u});
		assert(mine != theirs);
		assert((mine == Role::Proceed) == (self < other));
	}
	// Neither side can back off: both wait rather than both retreating.
	assert(playerBotPassageRole({1, 2, left, right, DIRECTION_WEST, std::nullopt, std::nullopt}) == Role::Proceed);
	assert(playerBotPassageRole({2, 1, right, left, DIRECTION_EAST, std::nullopt, std::nullopt}) == Role::Proceed);
	assert(playerBotIntentFacing(at(5, 5), at(6, 4)) == DIRECTION_EAST);
	assert(playerBotIntentFacing(at(5, 5), at(5, 4)) == DIRECTION_NORTH);
	assert(playerBotFacingToward(DIRECTION_NORTH, at(5, 5), at(4, 4)));
	assert(!playerBotFacingToward(DIRECTION_SOUTH, at(5, 5), at(5, 4)));
}

// A tick-based model of the controller rules: every bot runs the same pure
// functions against the shared grid, in varying turn order.
struct SimBot {
	uint32_t id;
	Position position;
	Direction facing;
	std::deque<Position> goals;
	struct GiveWay { Position front; std::vector<Position> passage; uint32_t held = 0; };
	std::optional<GiveWay> giveWay = std::nullopt;
	uint32_t waits = 0;

	SimBot(uint32_t id, Position position, Direction facing, std::deque<Position> goals) :
		id(id), position(position), facing(facing), goals(std::move(goals)) {}
};

std::optional<Position> firstStep(const Grid& grid, const Position& from, const Position& goal)
{
	std::map<Position, Position> parent{{from, from}};
	std::deque<Position> queue{from};
	while (!queue.empty()) {
		const Position p = queue.front();
		queue.pop_front();
		if (p == goal) {
			Position step = p;
			while (parent[step] != from) step = parent[step];
			return step;
		}
		for (size_t d = 0; d < 8; ++d) {
			const auto n = traffic::offset(p, d);
			if (n && grid.tiles.count(*n) && !parent.count(*n)) {
				parent[*n] = p;
				queue.push_back(*n);
			}
		}
	}
	return std::nullopt;
}

struct SimResult {
	bool finished = false;
	uint32_t ticks = 0;
	uint32_t giveWays = 0;
};

SimResult simulate(std::vector<SimBot> bots, Grid grid, uint32_t ticks, bool reverseOrder, bool giveWayEnabled = true)
{
	SimResult result;
	auto move = [&](SimBot& bot, const Position& next) {
		grid.occupants.erase(bot.position);
		bot.facing = playerBotIntentFacing(bot.position, next);
		bot.position = next;
		grid.occupants[next] = bot.id;
	};
	for (const SimBot& bot : bots) grid.occupants[bot.position] = bot.id;
	for (uint32_t tick = 0; tick < ticks; ++tick) {
		bool done = true;
		for (size_t i = 0; i < bots.size(); ++i) {
			SimBot& bot = bots[((tick % 2 && reverseOrder) ? bots.size() - 1 - i : i)];
			const auto walkable = grid.walkable();
			const auto occupied = grid.occupied(bot.id);
			if (!bot.goals.empty() && bot.position == bot.goals.front() && !bot.giveWay) bot.goals.pop_front();
			if (bot.goals.empty()) continue;
			done = false;
			if (bot.giveWay) {
				const auto path = playerBotPassageHoldPath(bot.position, bot.giveWay->front, bot.giveWay->passage, walkable, occupied);
				if (!path) { bot.giveWay.reset(); continue; }
				if (path->empty()) {
					const bool clear = std::none_of(bot.giveWay->passage.begin(), bot.giveWay->passage.end(), occupied);
					if (clear || ++bot.giveWay->held > 40) bot.giveWay.reset();
					continue;
				}
				if (occupied(path->front())) {
					bot.facing = playerBotIntentFacing(bot.position, path->front());
					++bot.waits;
					continue;
				}
				move(bot, path->front());
				continue;
			}
			const auto next = firstStep(grid, bot.position, bot.goals.front());
			assert(next);
			if (!occupied(*next)) {
				move(bot, *next);
				continue;
			}
			++bot.waits;
			bot.facing = playerBotIntentFacing(bot.position, *next);
			if (!playerBotPassageNarrow(bot.position, walkable) && !playerBotPassageNarrow(*next, walkable)) continue;
			const SimBot& other = *std::find_if(bots.begin(), bots.end(), [&](const SimBot& b) { return b.position == *next; });
			const Role role = playerBotPassageRole({bot.id, other.id, bot.position, other.position, other.facing,
			    playerBotPassageRetreat(bot.position, other.position, walkable, occupied),
			    playerBotPassageRetreat(other.position, bot.position, walkable, grid.occupied(other.id))});
			if (role != Role::GiveWay || !giveWayEnabled) continue;
			auto passage = playerBotPassageTiles({bot.position, other.position}, walkable);
			const auto hold = playerBotPassageHoldPath(bot.position, other.position, passage, walkable, occupied);
			if (hold && !hold->empty()) {
				bot.giveWay = SimBot::GiveWay{other.position, std::move(passage)};
				++result.giveWays;
			}
		}
		result.ticks = tick;
		if (done) {
			result.finished = true;
			return result;
		}
	}
	return result;
}

void bankJamClears()
{
	// The 36-minute Ebenizer jam: one bot leaving, three entering behind it.
	// Every enterer must visit the dead end and then come back out.
	const Position deadEnd = at(103, 104);
	for (const bool reverse : {false, true}) {
		for (const bool leaverHasLowestId : {false, true}) {
			std::vector<SimBot> bots{
			    {leaverHasLowestId ? 1u : 4u, deadEnd, DIRECTION_SOUTH, {at(100, 96)}},
			    {leaverHasLowestId ? 4u : 3u, at(103, 103), DIRECTION_SOUTH, {deadEnd, at(106, 96)}},
			    {leaverHasLowestId ? 3u : 2u, at(103, 102), DIRECTION_SOUTH, {deadEnd, at(100, 98)}},
			    {leaverHasLowestId ? 2u : 1u, at(103, 101), DIRECTION_SOUTH, {deadEnd, at(106, 98)}},
			};
			const SimResult result = simulate(bots, bank(), 600, reverse);
			assert(result.finished && result.giveWays >= 3);
			// Without giving way the same start never clears.
			assert(!simulate(bots, bank(), 600, reverse, false).finished);
		}
	}
	// Two bots head-on in a corridor between rooms swap sides.
	Grid corridor;
	corridor.rect(0, 0, 4, 4);
	corridor.rect(10, 0, 14, 4);
	corridor.rect(5, 2, 9, 2);
	for (const bool reverse : {false, true}) {
		std::vector<SimBot> bots{
		    {1, at(6, 2), DIRECTION_EAST, {at(13, 2)}},
		    {2, at(7, 2), DIRECTION_WEST, {at(1, 2)}},
		};
		const SimResult result = simulate(bots, corridor, 200, reverse);
		assert(result.finished && result.giveWays == 1);
	}
}

void throttle()
{
	PlayerBotObstructionThrottle throttle;
	assert(throttle.next(1, 50) == 250 && !throttle.repeated());
	assert(throttle.next(1, 50) == 500 && throttle.repeated());
	assert(throttle.next(1, 50) == 1000);
	assert(throttle.next(1, 50) == 2000);
	assert(throttle.next(1, 50) == 2000);
	assert(throttle.next(2, 50) == 250 && !throttle.repeated());
	assert(throttle.next(2, 600) == 600); // Never faster than the walk allows.
	throttle.reset();
	assert(throttle.next(2, 50) == 250 && !throttle.repeated());
	// Twenty decisions per second becomes at most one per two seconds.
	uint32_t elapsed = 0, decisions = 0;
	PlayerBotObstructionThrottle unchanged;
	while (elapsed < 60000) { elapsed += unchanged.next(7, 50); ++decisions; }
	assert(decisions < 40);
}

void peersAndCongestion()
{
	PlayerBotTrafficAwareness traffic;
	const auto epoch = GameClock::time_point{} + 1000s;
	assert(traffic.observePeer(7, at(1, 1), epoch) == GameClock::duration::zero());
	assert(traffic.observePeer(7, at(1, 1), epoch + 5s) == 5s);
	assert(traffic.observePeer(7, at(1, 2), epoch + 6s) == GameClock::duration::zero());
	for (uint32_t id = 100; id < 100 + PlayerBotTrafficAwareness::peerLimit; ++id) traffic.observePeer(id, at(2, 2), epoch + 7s);
	// The oldest sighting was evicted; memory stays bounded.
	assert(traffic.observePeer(7, at(1, 2), epoch + 8s) == GameClock::duration::zero());

	constexpr uint32_t shop = 11;
	assert(traffic.recordCongestion(shop, epoch) == 1 && !traffic.avoids(shop, epoch));
	assert(traffic.recordCongestion(shop, epoch + 1s) == 2 && !traffic.avoids(shop, epoch + 1s));
	assert(traffic.recordCongestion(shop, epoch + 3s) == 3 && traffic.avoids(shop, epoch + 3s));
	assert(traffic.avoidedProviders(epoch + 10s) == std::set<uint32_t>{shop});
	assert(!traffic.avoids(shop, epoch + 3s + PlayerBotTrafficAwareness::congestionAvoidance));
	traffic.clearCongestion(shop);
	assert(traffic.avoidedProviders(epoch + 10s).empty());
	for (uint32_t id = 0; id < 3 * PlayerBotTrafficAwareness::providerLimit; ++id) {
		for (int i = 0; i < 3; ++i) traffic.recordCongestion(id, epoch + std::chrono::seconds(id));
	}
	assert(traffic.avoidedProviders(epoch + 100s).size() <= PlayerBotTrafficAwareness::providerLimit);

	PlayerBotTrafficAwareness::GiveWay maneuver;
	maneuver.startedAt = epoch;
	traffic.beginGiveWay(maneuver);
	assert(!traffic.giveWayExpired(epoch + 29s) && traffic.giveWayExpired(epoch + 30s));
	traffic.giveWay()->holdingSince = epoch + 5s;
	assert(!traffic.holdExpired(epoch + 16s) && traffic.holdExpired(epoch + 17s));
	traffic.endGiveWay();
	assert(!traffic.giveWay());
}
}

int main()
{
	geometry();
	bankRoles();
	tieBreakIsSymmetric();
	bankJamClears();
	throttle();
	peersAndCongestion();
	std::cout << "traffic contracts passed\n";
}
