#ifndef FS_PLAYERBOTTRAFFICAWARENESS_H
#define FS_PLAYERBOTTRAFFICAWARENESS_H

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <initializer_list>
#include <limits>
#include <optional>
#include <ostream>
#include <set>
#include <vector>

#include "gameclock.h"
#include "position.h"

namespace playerbot {

// Per-bot awareness of other players, limited to what a player sees on screen:
// where they stand, which way they face, and how long they have stood still.
// Each bot decides alone. Two bots reach the same passage decision because
// they evaluate the same visible state with the same rule, not because they
// share memory or a coordinator.
//
// Facing is the visible intent signal. The engine turns a walker toward its
// last step (x wins on diagonals), and a bot blocked by another player turns
// toward the step it wants to take, like a human pressing against the queue.

namespace traffic {
	inline constexpr std::array<int8_t, 8> dx{0, 1, 1, 1, 0, -1, -1, -1}; // N, NE, E, SE, S, SW, W, NW
	inline constexpr std::array<int8_t, 8> dy{-1, -1, 0, 1, 1, 1, 0, -1};
	inline constexpr uint32_t passageTileLimit = 24;
	inline constexpr uint32_t retreatDepthLimit = 12;
	inline constexpr uint32_t holdSearchLimit = 160;

	inline std::optional<Position> offset(const Position& p, size_t i)
	{
		const int x = int(p.x) + dx[i], y = int(p.y) + dy[i];
		if (x < 0 || y < 0 || x > 0xFFFF || y > 0xFFFF) return std::nullopt;
		return Position(static_cast<uint16_t>(x), static_cast<uint16_t>(y), p.z);
	}

	inline bool adjacent(const Position& a, const Position& b)
	{
		return a.z == b.z && a != b && Position::getDistanceX(a, b) <= 1 && Position::getDistanceY(a, b) <= 1;
	}
}

// A tile where two walkers cannot pass each other: a dead end, or a tile whose
// open neighbours split into separate groups (a corridor cell or a doorway).
// Diagonal steps are legal, so two neighbours that touch, even diagonally,
// belong to the same group. `walkable` reports static terrain only.
template<class Walkable>
bool playerBotPassageNarrow(const Position& p, Walkable&& walkable)
{
	std::array<bool, 8> open{};
	uint32_t count = 0;
	for (size_t i = 0; i < 8; ++i) {
		const auto next = traffic::offset(p, i);
		open[i] = next && walkable(*next);
		count += open[i];
	}
	if (count <= 1) return true;
	std::array<bool, 8> seen{};
	uint32_t groups = 0;
	for (size_t start = 0; start < 8; ++start) {
		if (!open[start] || seen[start]) continue;
		++groups;
		std::array<size_t, 8> stack{};
		size_t size = 0;
		stack[size++] = start;
		seen[start] = true;
		while (size) {
			const size_t cell = stack[--size];
			for (size_t other = 0; other < 8; ++other) {
				if (!open[other] || seen[other] ||
				    std::abs(traffic::dx[cell] - traffic::dx[other]) > 1 ||
				    std::abs(traffic::dy[cell] - traffic::dy[other]) > 1) continue;
				seen[other] = true;
				stack[size++] = other;
			}
		}
	}
	return groups >= 2;
}

// The connected narrow tiles around a conflict, bounded. Empty when neither
// seed is narrow.
template<class Walkable>
std::vector<Position> playerBotPassageTiles(std::initializer_list<Position> seeds, Walkable&& walkable)
{
	std::vector<Position> passage;
	for (const Position& seed : seeds) {
		if (std::find(passage.begin(), passage.end(), seed) == passage.end() && playerBotPassageNarrow(seed, walkable)) {
			passage.push_back(seed);
		}
	}
	for (size_t i = 0; i < passage.size() && passage.size() < traffic::passageTileLimit; ++i) {
		for (size_t d = 0; d < 8 && passage.size() < traffic::passageTileLimit; ++d) {
			const auto next = traffic::offset(passage[i], d);
			if (!next || !walkable(*next) || std::find(passage.begin(), passage.end(), *next) != passage.end()) continue;
			if (playerBotPassageNarrow(*next, walkable)) passage.push_back(*next);
		}
	}
	return passage;
}

// Steps `from` needs to reach a free tile where it no longer blocks anyone,
// walking away from `front`. Tiles held by others may be crossed: they can
// give way in turn. Both sides compute this for each other from the same
// visible state, so they agree on who backs off.
template<class Walkable, class Occupied>
std::optional<uint32_t> playerBotPassageRetreat(const Position& from, const Position& front,
                                                Walkable&& walkable, Occupied&& occupied)
{
	std::vector<Position> visited{from, front};
	std::vector<Position> frontier{from};
	for (uint32_t depth = 1; depth <= traffic::retreatDepthLimit && !frontier.empty(); ++depth) {
		std::vector<Position> next;
		for (const Position& p : frontier) {
			for (size_t d = 0; d < 8; ++d) {
				const auto n = traffic::offset(p, d);
				if (!n || !walkable(*n) || std::find(visited.begin(), visited.end(), *n) != visited.end()) continue;
				visited.push_back(*n);
				if (!occupied(*n) && !playerBotPassageNarrow(*n, walkable)) return depth;
				next.push_back(*n);
			}
		}
		frontier = std::move(next);
	}
	return std::nullopt;
}

// Path (excluding `from`) to the nearest free tile that is outside the passage
// and does not touch it, so the bot that comes through has the doorway and the
// tile in front of it. An empty path means `from` already qualifies. A free
// open tile beside the passage is the fallback when nothing better is near.
template<class Walkable, class Occupied>
std::optional<std::vector<Position>> playerBotPassageHoldPath(const Position& from, const Position& front,
    const std::vector<Position>& passage, Walkable&& walkable, Occupied&& occupied)
{
	auto inPassage = [&](const Position& p) { return std::find(passage.begin(), passage.end(), p) != passage.end(); };
	auto touchesPassage = [&](const Position& p) {
		return std::any_of(passage.begin(), passage.end(), [&](const Position& tile) { return traffic::adjacent(p, tile); });
	};
	auto clear = [&](const Position& p) { return !inPassage(p) && !playerBotPassageNarrow(p, walkable); };
	if (clear(from) && !touchesPassage(from)) return std::vector<Position>{};
	std::vector<Position> nodes{from};
	std::vector<size_t> parents{0};
	std::optional<size_t> fallback;
	auto path = [&](size_t index) {
		std::vector<Position> result;
		for (; index != 0; index = parents[index]) result.push_back(nodes[index]);
		std::reverse(result.begin(), result.end());
		return result;
	};
	for (size_t i = 0; i < nodes.size() && nodes.size() < traffic::holdSearchLimit; ++i) {
		for (size_t d = 0; d < 8; ++d) {
			const auto n = traffic::offset(nodes[i], d);
			if (!n || *n == front || !walkable(*n) || std::find(nodes.begin(), nodes.end(), *n) != nodes.end()) continue;
			nodes.push_back(*n);
			parents.push_back(i);
			if (occupied(*n) || !clear(*n)) continue;
			if (!touchesPassage(*n)) return path(nodes.size() - 1);
			if (!fallback) fallback = nodes.size() - 1;
		}
	}
	if (fallback) return path(*fallback);
	return std::nullopt;
}

inline bool playerBotFacingToward(Direction facing, const Position& from, const Position& to)
{
	switch (facing) {
		case DIRECTION_NORTH: return to.y < from.y;
		case DIRECTION_SOUTH: return to.y > from.y;
		case DIRECTION_EAST: return to.x > from.x;
		case DIRECTION_WEST: return to.x < from.x;
		default: return false;
	}
}

// The facing the engine would give a walker stepping from `from` to `to`.
inline Direction playerBotIntentFacing(const Position& from, const Position& to)
{
	if (to.x > from.x) return DIRECTION_EAST;
	if (to.x < from.x) return DIRECTION_WEST;
	return to.y < from.y ? DIRECTION_NORTH : DIRECTION_SOUTH;
}

enum class PlayerBotPassageRole : uint8_t {
	Queue,   // The other player heads my way or not at me: wait behind it.
	Proceed, // Opposing traffic that backs off more cheaply: wait for it to clear.
	GiveWay, // Opposing traffic, and I back off more cheaply: retreat and hold.
};

inline const char* playerBotPassageRoleName(PlayerBotPassageRole role)
{
	switch (role) {
		case PlayerBotPassageRole::Queue: return "queue";
		case PlayerBotPassageRole::Proceed: return "proceed";
		case PlayerBotPassageRole::GiveWay: return "give_way";
	}
	return "unknown";
}

struct PlayerBotPassageObservation {
	uint32_t selfId = 0;
	uint32_t otherId = 0;
	Position self;
	Position other;
	Direction otherFacing = DIRECTION_NONE;
	std::optional<uint32_t> selfRetreat;  // Away from the other player.
	std::optional<uint32_t> otherRetreat; // Away from me.
};

// The side with the shorter retreat gives way, which lets a bot leave a dead
// end or a full room first. Equal retreats go to the lower creature id. The
// other side evaluates the mirrored observation and reaches the opposite role.
inline PlayerBotPassageRole playerBotPassageRole(const PlayerBotPassageObservation& observation)
{
	if (!playerBotFacingToward(observation.otherFacing, observation.other, observation.self)) {
		return PlayerBotPassageRole::Queue;
	}
	constexpr uint32_t none = std::numeric_limits<uint32_t>::max();
	const uint32_t self = observation.selfRetreat.value_or(none);
	const uint32_t other = observation.otherRetreat.value_or(none);
	if (self != other) return self < other ? PlayerBotPassageRole::GiveWay : PlayerBotPassageRole::Proceed;
	if (self == none) return PlayerBotPassageRole::Proceed; // Neither can back off.
	return observation.selfId < observation.otherId ? PlayerBotPassageRole::Proceed : PlayerBotPassageRole::GiveWay;
}

// Re-deciding an unchanged obstruction gains nothing. Each repeat doubles the
// wait up to the cap; any change in the observation starts over.
class PlayerBotObstructionThrottle
{
	public:
		static constexpr uint32_t initialMs = 250;
		static constexpr uint32_t maximumMs = 2000;

		uint32_t next(uint64_t signature, uint32_t minimumMs)
		{
			repeat = active && signature == last;
			delay = repeat ? std::min(maximumMs, delay * 2) : initialMs;
			active = true;
			last = signature;
			return std::max(delay, minimumMs);
		}
		void reset() { active = repeat = false; }
		// The latest next() saw the same obstruction as the one before it.
		bool repeated() const { return repeat; }

	private:
		uint64_t last = 0;
		uint32_t delay = initialMs;
		bool active = false;
		bool repeat = false;
};

inline uint64_t playerBotTrafficSignature(std::initializer_list<uint64_t> values)
{
	uint64_t hash = 1469598103934665603ull;
	for (uint64_t value : values) hash = (hash ^ value) * 1099511628211ull;
	return hash;
}

inline uint64_t playerBotTrafficKey(const Position& p)
{
	return (uint64_t(p.z) << 32) | (uint64_t(p.x) << 16) | p.y;
}

class PlayerBotTrafficAwareness
{
	public:
		static constexpr size_t peerLimit = 8;
		static constexpr size_t providerLimit = 8;
		static constexpr size_t trailLimit = 16;
		static constexpr std::chrono::seconds holdLimit{12};
		static constexpr std::chrono::seconds giveWayLimit{30};
		// A passage occupant standing still this long is treated as an
		// ordinary obstacle again; it may not be waiting for anyone.
		static constexpr std::chrono::seconds stationaryLimit{30};
		static constexpr uint32_t congestionAvoidFailures = 3;
		static constexpr std::chrono::seconds congestionAvoidance{120};
		static constexpr std::chrono::seconds congestionMemory{300};

		struct GiveWay {
			uint32_t counterpartId = 0;
			Position origin;
			Position front;
			std::vector<Position> passage;
			std::vector<Position> trail; // Tiles walked since origin, in order.
			GameClock::time_point startedAt;
			std::optional<GameClock::time_point> holdingSince;
		};

		void reset()
		{
			peers.clear();
			providers.clear();
			endGiveWay();
		}

		// Returns how long the player has stood on its current tile.
		GameClock::duration observePeer(uint32_t id, const Position& position, GameClock::time_point now)
		{
			auto peer = std::find_if(peers.begin(), peers.end(), [id](const Peer& p) { return p.id == id; });
			if (peer == peers.end()) {
				if (peers.size() == peerLimit) {
					peers.erase(std::min_element(peers.begin(), peers.end(),
					    [](const Peer& a, const Peer& b) { return a.seen < b.seen; }));
				}
				peers.push_back({id, position, now, now});
				return GameClock::duration::zero();
			}
			if (peer->position != position) {
				peer->position = position;
				peer->since = now;
			}
			peer->seen = now;
			return now - peer->since;
		}

		void beginGiveWay(GiveWay maneuver) { giveWayState = std::move(maneuver); throttle.reset(); }
		void endGiveWay() { giveWayState.reset(); throttle.reset(); }
		std::optional<GiveWay>& giveWay() { return giveWayState; }
		const std::optional<GiveWay>& giveWay() const { return giveWayState; }
		bool giveWayExpired(GameClock::time_point now) const
		{
			return giveWayState && now - giveWayState->startedAt >= giveWayLimit;
		}
		bool holdExpired(GameClock::time_point now) const
		{
			return giveWayState && giveWayState->holdingSince && now - *giveWayState->holdingSince >= holdLimit;
		}

		// A route to the provider failed while other players stood on the way.
		// Returns the consecutive count since the provider was last reached.
		uint32_t recordCongestion(uint32_t providerId, GameClock::time_point now)
		{
			providers.erase(std::remove_if(providers.begin(), providers.end(), [now](const ProviderCongestion& entry) {
				return now - entry.lastSeen >= congestionMemory && now >= entry.avoidUntil;
			}), providers.end());
			auto entry = std::find_if(providers.begin(), providers.end(),
			    [providerId](const ProviderCongestion& e) { return e.providerId == providerId; });
			if (entry == providers.end()) {
				if (providers.size() == providerLimit) {
					providers.erase(std::min_element(providers.begin(), providers.end(),
					    [](const ProviderCongestion& a, const ProviderCongestion& b) { return a.lastSeen < b.lastSeen; }));
				}
				providers.push_back({providerId, 0, now, now});
				entry = std::prev(providers.end());
			}
			entry->lastSeen = now;
			if (++entry->failures % congestionAvoidFailures == 0) entry->avoidUntil = now + congestionAvoidance;
			return entry->failures;
		}
		void clearCongestion(uint32_t providerId)
		{
			providers.erase(std::remove_if(providers.begin(), providers.end(), [providerId](const ProviderCongestion& e) {
				return e.providerId == providerId;
			}), providers.end());
		}
		bool avoids(uint32_t providerId, GameClock::time_point now) const
		{
			return std::any_of(providers.begin(), providers.end(), [&](const ProviderCongestion& e) {
				return e.providerId == providerId && now < e.avoidUntil;
			});
		}
		// A soft preference: callers still use an avoided provider when it is the only one.
		std::set<uint32_t> avoidedProviders(GameClock::time_point now) const
		{
			std::set<uint32_t> avoided;
			for (const ProviderCongestion& entry : providers) {
				if (now < entry.avoidUntil) avoided.insert(entry.providerId);
			}
			return avoided;
		}

		PlayerBotObstructionThrottle throttle;

	private:
		struct Peer {
			uint32_t id;
			Position position;
			GameClock::time_point since;
			GameClock::time_point seen;
		};
		struct ProviderCongestion {
			uint32_t providerId;
			uint32_t failures;
			GameClock::time_point lastSeen;
			GameClock::time_point avoidUntil;
		};
		std::vector<Peer> peers;
		std::vector<ProviderCongestion> providers;
		std::optional<GiveWay> giveWayState;
};

} // namespace playerbot

#endif
