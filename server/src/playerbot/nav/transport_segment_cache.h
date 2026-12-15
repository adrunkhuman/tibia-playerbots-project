#ifndef FS_PLAYERBOTTRANSPORTSEGMENTCACHE_H
#define FS_PLAYERBOTTRANSPORTSEGMENTCACHE_H

#include "playerbot/nav/navigation.h"
#include "playerbot/nav/route_cache.h"
#include "playerbot/nav/transport_search.h"

#include <algorithm>
#include <cstdint>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

namespace playerbot {

inline constexpr uint64_t playerBotTransportSegmentMaxConnectionNodes = 30000;

inline std::string playerBotTransportSegmentContextPrefix(const std::string& profile,
                                                          const std::set<Position>& blockedPositions,
                                                          const PlayerBotNavigationRiskProfile& riskProfile,
                                                          uint32_t playerGuid, uint16_t vocationId,
                                                          uint32_t stepSpeed, uint64_t topologyGeneration,
                                                          uint64_t riskRevision)
{
	std::ostringstream out;
	out << playerBotNavigationCostIdentity(playerBotNavigationBlockedIdentity(profile, blockedPositions), riskProfile)
	    << ':' << playerGuid << ':' << vocationId << ':' << stepSpeed
	    << ':' << topologyGeneration << ':' << riskRevision;
	return out.str();
}

inline std::string playerBotTransportSegmentKey(const std::string& contextPrefix, const Position& from,
                                                std::vector<Position> targets)
{
	std::sort(targets.begin(), targets.end());
	targets.erase(std::unique(targets.begin(), targets.end()), targets.end());
	std::ostringstream out;
	out << contextPrefix << '|' << from.x << ',' << from.y << ',' << unsigned(from.z);
	for (const Position& target : targets) {
		out << '|' << target.x << ',' << target.y << ',' << unsigned(target.z);
	}
	return out.str();
}

inline std::string playerBotTransportSegmentPassKey(const std::string& definitiveKey, uint32_t playerId,
                                                    const Position& playerPosition, uint64_t planningPass,
                                                    uint64_t scoringRevision)
{
	std::ostringstream out;
	out << definitiveKey << '#' << playerId << ':' << playerPosition.x << ',' << playerPosition.y << ','
	    << unsigned(playerPosition.z) << ':' << planningPass << ':' << scoringRevision;
	return out.str();
}

// Definitive transport walking segments (Reached / Unreachable) reused across
// requests and planning passes under live tile-dependency invalidation.
// Unknown (NodeLimit) outcomes are never stored here.
class PlayerBotTransportDefinitiveCache {
public:
	static constexpr size_t DefaultMaxBytes = 128 * 1024 * 1024;
	static constexpr size_t DefaultMaxEntries = 32768;

	explicit PlayerBotTransportDefinitiveCache(size_t maxBytes = DefaultMaxBytes,
	                                           size_t maxEntries = DefaultMaxEntries)
	    : cache(maxBytes, maxEntries) {}

	std::optional<PlayerBotTransportSegment> lookup(const std::string& key, bool needPath)
	{
		const Entry* found = cache.lookup(key);
		if (!found) return std::nullopt;
		if (needPath && found->segment.result == PlayerBotNavigationResult::Reached && !found->hasPath) {
			return std::nullopt;
		}
		PlayerBotTransportSegment segment = found->segment;
		if (!needPath) segment.path.clear();
		return segment;
	}

	bool store(const std::string& key, const PlayerBotTransportSegment& segment, bool hasPath,
	           PlayerBotRouteChanges::Watch watch)
	{
		if (segment.result != PlayerBotNavigationResult::Reached &&
		    segment.result != PlayerBotNavigationResult::Unreachable) {
			return false;
		}
		Entry entry{segment, segment.result == PlayerBotNavigationResult::Reached && hasPath};
		if (!entry.hasPath) entry.segment.path.clear();
		const size_t bytes = key.size() * 2 + sizeof(Entry) +
		                     entry.segment.path.size() * sizeof(PlayerBotNavigationStep) + 128;
		return cache.insert(key, std::move(entry), std::move(watch), bytes);
	}

	void clear() { cache.clear(); }
	size_t size() const { return cache.size(); }

private:
	struct Entry {
		PlayerBotTransportSegment segment;
		bool hasPath = false;
	};

	PlayerBotRouteCache<std::string, Entry> cache;
};

// Pass-scoped cache for inconclusive (NodeLimit) transport walking segments.
// Prevents repeated inter-port node-limit searches across candidates in one
// planning pass without ever leaking negative reachability across passes.
class PlayerBotTransportPassIncompleteCache {
public:
	static constexpr size_t DefaultMaxBytes = 256 * 1024 * 1024;
	static constexpr size_t DefaultMaxEntries = 4096;

	explicit PlayerBotTransportPassIncompleteCache(size_t maxBytes = DefaultMaxBytes,
	                                               size_t maxEntries = DefaultMaxEntries)
	    : cache(maxBytes, maxEntries) {}

	std::optional<PlayerBotTransportSegment> lookup(uint64_t planningPass, uint64_t scoringRevision,
	                                                const std::string& passKey, uint64_t requestedAllowance)
	{
		if (planningPass == 0) return std::nullopt;
		beginPass(planningPass, scoringRevision);
		const Entry* found = cache.lookup(passKey);
		if (!found || found->allowance < requestedAllowance) return std::nullopt;
		return found->segment;
	}

	bool store(uint64_t planningPass, uint64_t scoringRevision, const std::string& passKey,
	           const PlayerBotTransportSegment& segment, uint64_t effectiveAllowance,
	           PlayerBotRouteChanges::Watch watch)
	{
		if (planningPass == 0 || segment.result != PlayerBotNavigationResult::NodeLimit || effectiveAllowance == 0) {
			return false;
		}
		beginPass(planningPass, scoringRevision);
		PlayerBotTransportSegment stored = segment;
		stored.path.clear();
		const size_t bytes = passKey.size() * 2 + sizeof(Entry) + 128;
		return cache.insert(passKey, Entry{std::move(stored), effectiveAllowance}, std::move(watch), bytes);
	}

	void clear()
	{
		cache.clear();
		activePass = 0;
		activeRevision = 0;
	}

	size_t size() const { return cache.size(); }

private:
	struct Entry {
		PlayerBotTransportSegment segment;
		uint64_t allowance = 0;
	};

	void beginPass(uint64_t planningPass, uint64_t scoringRevision)
	{
		if (activePass != planningPass || activeRevision != scoringRevision) {
			cache.clear();
			activePass = planningPass;
			activeRevision = scoringRevision;
		}
	}

	uint64_t activePass = 0;
	uint64_t activeRevision = 0;
	PlayerBotRouteCache<std::string, Entry> cache;
};

} // namespace playerbot

#endif
