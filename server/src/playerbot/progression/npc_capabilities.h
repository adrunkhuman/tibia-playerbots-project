/** Playerbot capability discovery from loaded NPC state. */
#ifndef FS_PLAYERBOTNPCCAPABILITIES_H
#define FS_PLAYERBOTNPCCAPABILITIES_H

#include <algorithm>
#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "game.h"
#include "npc.h"

extern Game g_game;

namespace playerbot {

enum class PlayerBotNpcCapability : uint8_t { Shop, SpellTrainer, Travel, Banker };

inline const std::string* playerBotNpcMetadata(const Npc& npc)
{
	return npc.getParameter("playerbot_service");
}

inline bool playerBotNpcDisabled(const Npc& npc)
{
	const std::string* metadata = playerBotNpcMetadata(npc);
	return metadata && *metadata == "disabled";
}

inline bool playerBotNpcHasCapability(const Npc& npc, PlayerBotNpcCapability capability)
{
	if (npc.isRemoved() || playerBotNpcDisabled(npc)) return false;
	switch (capability) {
		case PlayerBotNpcCapability::Shop: return !npc.getShopOffers().empty() && !npc.hasOpaqueShopCondition();
		case PlayerBotNpcCapability::SpellTrainer: return !npc.getSpellOffers().empty();
		case PlayerBotNpcCapability::Travel: return !npc.getTravelOffers().empty();
		case PlayerBotNpcCapability::Banker: return npc.isBanker();
	}
	return false;
}

inline uint32_t playerBotNpcDistance(const Position& from, const Position& to)
{
	return std::max(Position::getDistanceX(from, to), Position::getDistanceY(from, to)) +
	       (from.z == to.z ? 0 : 32 * Position::getDistanceZ(from, to));
}

inline std::vector<Npc*> playerBotNpcProviders(const std::map<uint32_t, Npc*>& npcs,
	PlayerBotNpcCapability capability, const Position& from)
{
	struct ProviderCache {
		const std::map<uint32_t, Npc*>* mapPtr = nullptr;
		uint64_t generation = std::numeric_limits<uint64_t>::max();
		size_t mapSize = 0;
		std::array<std::vector<Npc*>, 4> byCapability;
	};
	static ProviderCache cache;
	const uint64_t gen = g_game.getNpcGeneration();
	if (cache.mapPtr != &npcs || cache.generation != gen || cache.mapSize != npcs.size()) {
		cache.mapPtr = &npcs;
		cache.generation = gen;
		cache.mapSize = npcs.size();
		for (auto& list : cache.byCapability) list.clear();
		for (const auto& entry : npcs) {
			Npc* npc = entry.second;
			if (!npc || npc->isRemoved() || playerBotNpcDisabled(*npc)) continue;
			if (!npc->getShopOffers().empty() && !npc->hasOpaqueShopCondition()) {
				cache.byCapability[static_cast<size_t>(PlayerBotNpcCapability::Shop)].push_back(npc);
			}
			if (!npc->getSpellOffers().empty()) {
				cache.byCapability[static_cast<size_t>(PlayerBotNpcCapability::SpellTrainer)].push_back(npc);
			}
			if (!npc->getTravelOffers().empty()) {
				cache.byCapability[static_cast<size_t>(PlayerBotNpcCapability::Travel)].push_back(npc);
			}
			if (npc->isBanker()) {
				cache.byCapability[static_cast<size_t>(PlayerBotNpcCapability::Banker)].push_back(npc);
			}
		}
	}
	const auto& cached = cache.byCapability[static_cast<size_t>(capability)];
	std::vector<Npc*> providers;
	providers.reserve(cached.size());
	for (Npc* npc : cached) {
		if (npc && !npc->isRemoved()) providers.push_back(npc);
	}
	std::sort(providers.begin(), providers.end(), [&from](const Npc* left, const Npc* right) {
		const uint32_t leftDistance = playerBotNpcDistance(from, left->getPosition());
		const uint32_t rightDistance = playerBotNpcDistance(from, right->getPosition());
		return leftDistance != rightDistance ? leftDistance < rightDistance : left->getID() < right->getID();
	});
	return providers;
}

} // namespace playerbot

#endif
