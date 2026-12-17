/** Engine extraction and cache ownership for hunt-region planning. */
#include "otpch.h"

#include "playerbot/hunt/region_adapter.h"
#include "gameclock.h"
#include "playerbot/hunt/approach.h"
#include "playerbot/hunt/trip_timing.h"
#include "playerbot/combat/physical_damage.h"
#include "playerbot/combat/encounter_forecast.h"
#include "playerbot/nav/danger_sample_key.h"

#include "playerbot/nav/topology.h"
#include "playerbot/nav/nav_snapshot.h"
#include "playerbot/nav/route_changes.h"
#include "playerbot/nav/travel_safety.h"

#include "configmanager.h"
#include "condition.h"
#include "game.h"
#include "groups.h"
#include "monsters.h"
#include "player.h"
#include "playerbot/economy/inventory_policy.h"
#include "playerbot/combat/spell_calibration.h"
#include "playerbot/combat/healing_policy.h"
#include "spawn.h"
#include "spells.h"
#include "tile.h"
#include "weapons.h"

#include <deque>

extern Game g_game;
extern ConfigManager g_config;
extern Monsters g_monsters;
extern Spells* g_spells;

namespace playerbot {

namespace {
	constexpr int32_t heatRadius = 8;
	constexpr int32_t maximumRegionRadius = 24;
	constexpr uint16_t spawnBucketSize = heatRadius * 2 + 1;
	constexpr size_t maximumModeledAttackers = 5;
	constexpr uint32_t topologySectorSize = 32;
	constexpr double challengeHeadroom = 0.05;
	constexpr int32_t atlasPortalLinkRadius = 32;
	constexpr size_t maximumNeighborhoodVariantsPerSite = 32;

	bool heatOverlaps(const Position& left, const Position& right)
	{
		return left.z == right.z && Position::getDistanceX(left, right) <= heatRadius * 2 &&
		       Position::getDistanceY(left, right) <= heatRadius * 2;
	}

	double physicalHit(int32_t minimum, int32_t maximum, int32_t armor, int32_t defense)
	{
		// Numeric inputs make this cache independent of monster reload/pointer
		// lifetime. Bound shared storage instead of adding per-bot caches.
		if (minimum >= 0 && minimum <= 65535 && maximum >= 0 && maximum <= 65535 &&
		    armor >= 0 && armor <= 65535 && defense >= 0 && defense <= 65535) {
			static constexpr uint64_t Empty = std::numeric_limits<uint64_t>::max();
			static constexpr size_t Capacity = 8192; // power of 2; load stays <= 50%
			struct Slot { uint64_t key = Empty; double value = 0; };
			static std::vector<Slot> table(Capacity);
			static size_t used = 0;
			const uint64_t packed = (uint64_t(static_cast<uint16_t>(minimum)) << 48) |
			                        (uint64_t(static_cast<uint16_t>(maximum)) << 32) |
			                        (uint64_t(static_cast<uint16_t>(armor)) << 16) |
			                        uint64_t(static_cast<uint16_t>(defense));
			size_t idx = PlayerBotRouteChanges::mixTile(packed) & (Capacity - 1);
			while (true) {
				if (table[idx].key == packed) return table[idx].value;
				if (table[idx].key == Empty) break;
				idx = (idx + 1) & (Capacity - 1);
			}
			const double value = playerBotExpectedPhysicalHit(minimum, maximum, armor, defense);
			if (used >= Capacity / 2) {
				table.assign(Capacity, Slot{});
				used = 0;
				idx = PlayerBotRouteChanges::mixTile(packed) & (Capacity - 1);
			}
			table[idx] = {packed, value};
			++used;
			return value;
		}
		return playerBotExpectedPhysicalHit(minimum, maximum, armor, defense);
	}

	PlayerBotDamageRates monsterDamageRates(const MonsterType& monsterType, const PlayerBotCombatProfile& profile)
	{
		PlayerBotDamageRates rates;
		bool unmodeledEffects = false;
		const int32_t defense = profile.sustainedDefense >= 0 ? profile.sustainedDefense : profile.defense;
		for (const spellBlock_t& attack : monsterType.info.attackSpells) {
			if (!attack.chance || !attack.speed) continue;
			const int32_t minimum = std::min(std::abs(attack.minCombatValue), std::abs(attack.maxCombatValue));
			const int32_t maximum = std::max(std::abs(attack.minCombatValue), std::abs(attack.maxCombatValue));
			if (attack.blocksArmor || attack.blocksShield) {
				const int32_t armor = attack.blocksArmor ? profile.armor : 0;
				const double unshielded = attack.conditionOnly ? 0 : physicalHit(minimum, maximum, armor, 0);
				const double shielded = attack.conditionOnly ? 0 : attack.blocksShield ?
				    physicalHit(minimum, maximum, armor, defense) : unshielded;
				rates.addPhysicalAttack(unshielded, shielded, attack.chance, attack.speed);
				rates.addCondition(attack.damageCondition);
			} else {
				unmodeledEffects = unmodeledEffects || (minimum == 0 && maximum == 0 && !attack.damageCondition.type);
				rates.addAttack((minimum + maximum) / 2.0, attack.chance, attack.speed,
				    attack.conditionOnly, attack.damageCondition);
			}
		}
		// Keep the legacy fallback for opaque scripts/effects, not for known
		// physical attacks which the engine can block completely.
		if (unmodeledEffects) rates.direct += std::max(0.0, 0.5 - rates.total());
		return rates;
	}

	double expectedMonsterDamagePerSecond(const MonsterType& monsterType, const PlayerBotCombatProfile& profile)
	{
		// A scalar sum cannot share shields across sources. Until encounter
		// timing is known, resource/corridor costs retain the unshielded bound.
		return monsterDamageRates(monsterType, profile).unshieldedTotal();
	}

	double expectedPlayerDamagePerSecond(const PlayerBotCombatProfile& profile, const MonsterType& monsterType)
	{
		const double attacksPerSecond = 1000.0 / std::max<uint32_t>(1, profile.attackIntervalMs);
		if (profile.magicWeapon) {
			const auto combatType = static_cast<CombatType_t>(profile.magicCombatType);
			const bool immune = combatType != COMBAT_NONE && (monsterType.info.damageImmunities & combatType) != 0;
			int32_t elementMod = 0;
			if (combatType != COMBAT_NONE) {
				const auto it = monsterType.info.elementMap.find(combatType);
				if (it != monsterType.info.elementMap.end()) elementMod = it->second;
			}
			return playerBotExpectedMagicHit(profile.magicMinDamage, profile.magicMaxDamage, immune, elementMod) *
			       attacksPerSecond;
		}
		const int32_t maximumDamage = static_cast<int32_t>(Weapons::getMaxWeaponDamage(profile.level,
		    profile.attackSkill, profile.attack, profile.attackFactor) * profile.damageMultiplier);
		const int32_t minimumDamage = profile.blockedByShield ? 0 : static_cast<int32_t>(std::ceil(profile.level * 0.2));
		const double shielded = physicalHit(minimumDamage, maximumDamage, monsterType.info.armor,
		    profile.blockedByShield ? monsterType.info.defense : 0);
		const double unshielded = physicalHit(minimumDamage, maximumDamage, monsterType.info.armor, 0);
		const double hitChance = std::clamp(profile.hitChance, 0, 100) / 100.0;
		const double blockShare = std::min(1.0, 1 / attacksPerSecond);
		return (shielded * blockShare + unshielded * (1 - blockShare)) * hitChance * attacksPerSecond;
	}

	std::optional<Position> nearestApproach(Player& player, const PlayerBotCombatProfile& combat, const Position& spawnPosition,
	                                       const PlayerBotTopologyDistances* topologyDistances = nullptr,
	                                       const std::function<double(const Position&)>* dangerSampler = nullptr)
	{
		return playerBotHuntApproach(spawnPosition, PlayerBotNavigationRiskProfile{}.maximumHealthLossPerSecond,
		    [&](const Position& candidate) -> std::optional<uint32_t> {
			    if (!playerBotStableApproachTile(g_game.map.getTile(candidate), player)) return std::nullopt;
			    const auto topologyDistance = topologyDistances ?
			        PlayerBotTopology::instance().distanceTo(*topologyDistances, candidate) : std::nullopt;
			    if (topologyDistances && !topologyDistance) return std::nullopt;
			    const uint32_t geometricDistance = Position::getDistanceX(player.getPosition(), candidate) +
			        Position::getDistanceY(player.getPosition(), candidate);
			    return topologyDistance ? std::max(geometricDistance, *topologyDistance * topologySectorSize) : geometricDistance;
		    }, [&](const Position& candidate) {
			    return dangerSampler ? (*dangerSampler)(candidate) : PlayerBotHuntRegionAdapter::travelDanger(combat, candidate);
		    });
	}

	double projectedStaminaExperienceMultiplier(const Player& player, double availableHuntSeconds)
	{
		return playerBotHuntStaminaExperienceMultiplier(player.getStaminaMinutes(),
		    g_config.getBoolean(ConfigManager::STAMINA_SYSTEM), player.isPremium(), availableHuntSeconds);
	}

	struct CachedSpawnBlock {
		Position position;
		uint32_t interval = 0;
		std::vector<std::pair<const MonsterType*, uint16_t>> monsters;
		std::vector<size_t> neighbors;
		// Cached subset of `neighbors` with clear sight within heatRadius,
		// keyed by PlayerBotNavSnapshot::projectileRevision().
		uint64_t visibleRoutineProjRev = 0;
		std::vector<uint8_t> neighborRoutineVisible;
		// Cached 3x3 stable approach bitmask for normal (non-pzLocked, non-access)
		// players, keyed by (snapshotEpoch, navContentRevision). Bit 15 marks
		// that any adjacent tile is a house tile (falls back to live check).
		uint64_t stableApproachEpoch = 0;
		uint64_t stableApproachContentRev = std::numeric_limits<uint64_t>::max();
		uint16_t stableApproachMask = 0;
	};

	struct CachedPocket {
		uint8_t floor = 0;
		Position center;
		std::vector<size_t> members;
	};

	struct CachedVariant {
		uint64_t siteId = 0;
		uint64_t variantId = 0;
		Position center;
		std::vector<size_t> pockets;
		std::vector<size_t> members;
		uint32_t floorCount = 0;
	};

	inline uint64_t spawnBucketKey(uint16_t x, uint16_t y, uint8_t z)
	{
		return (uint64_t(z) << 32) | (uint64_t(x) << 16) | y;
	}

	struct HuntAtlas {
		std::vector<CachedSpawnBlock> spawns;
		std::vector<CachedPocket> pockets;
		std::vector<CachedVariant> variants;
		std::unordered_map<uint64_t, std::vector<size_t>> spawnBuckets;
		PlayerBotRouteChanges::TileSet activeSpawnNeighborhoods;
		uint64_t spawnGeneration = 0;
		uint64_t topologyGeneration = 0;
		uint64_t buildTimeUs = 0;
		size_t siteCount = 0;
		bool initialized = false;
		std::map<const MonsterType*, double> coinGold;
		int32_t lootRate = 0;
	};

	HuntAtlas huntAtlas;
	uint64_t huntAtlasRevision = 0;
	std::shared_ptr<const PlayerBotWorkerAtlasSnapshot> cachedWorkerAtlasSnapshot;

	PlayerBotDamageRates spawnDamageRates(const CachedSpawnBlock& spawn, const PlayerBotCombatProfile& combat)
	{
		if (spawn.monsters.empty()) return {};
		if (spawn.monsters.size() == 1) return monsterDamageRates(*spawn.monsters.front().first, combat);
		PlayerBotDamageRates damage;
		double noSelectionProbability = 1;
		for (const auto& [monster, chance] : spawn.monsters) {
			const double selectionProbability = noSelectionProbability * std::min(chance / 100.0, 1.0);
			damage.addAlternative(monsterDamageRates(*monster, combat), selectionProbability);
			noSelectionProbability -= selectionProbability;
		}
		damage.addAlternative(monsterDamageRates(*spawn.monsters.front().first, combat), noSelectionProbability);
		return damage;
	}

	std::vector<std::pair<const MonsterType*, double>> spawnProbabilities(const CachedSpawnBlock& spawn)
	{
		if (spawn.monsters.size() == 1) return {{spawn.monsters.front().first, 1}};
		std::vector<std::pair<const MonsterType*, double>> result;
		double noSelection = 1;
		for (const auto& [monster, chance] : spawn.monsters) {
			const double probability = noSelection * std::min(chance / 100.0, 1.0);
			result.emplace_back(monster, probability);
			noSelection -= probability;
		}
		if (!result.empty()) result.front().second += noSelection;
		return result;
	}

	std::pair<PlayerBotEncounterAttacker, PlayerBotEncounterAttacker> spawnEncounter(
	    const CachedSpawnBlock& spawn, const PlayerBotCombatProfile& combat)
	{
		PlayerBotEncounterAttacker expected, worst;
		expected.damage = spawnDamageRates(spawn, combat);
		bool first = true;
		for (const auto& [monster, probability] : spawnProbabilities(spawn)) {
			if (probability <= 0) continue;
			const double outgoing = expectedPlayerDamagePerSecond(combat, *monster);
			const double seconds = outgoing > 0 ? monster->info.healthMax / outgoing :
			    std::numeric_limits<double>::infinity();
			expected.fightSeconds += probability * seconds;
			worst.fightSeconds = std::max(worst.fightSeconds, seconds);
			const auto damage = monsterDamageRates(*monster, combat);
			expected.isolatedCost += probability * (damage.total() * seconds + damage.conditionTail());
			if (first) worst.damage = damage;
			else worst.damage.boundAlternative(damage);
			first = false;
			double volley = 0;
			for (const auto& attack : monster->info.attackSpells) {
				if (!attack.chance || !attack.speed) continue;
				const int32_t maximum = std::max(std::abs(attack.minCombatValue), std::abs(attack.maxCombatValue));
				const int32_t armor = attack.blocksArmor ? std::max(0, combat.armor) : 0;
				const int32_t minimumArmor = armor > 3 ? armor / 2 : armor > 0 ? 1 : 0;
				if (!attack.conditionOnly) volley += std::max(0, maximum - minimumArmor);
				volley += attack.damageCondition.damagePerSecond() * attack.damageCondition.tickMs / 1000.0;
				if (maximum == 0 && !attack.damageCondition.type)
					worst.audited = expected.audited = false;
			}
			worst.volley = std::max(worst.volley, volley);
			expected.volley += probability * volley;
		}
		return {std::move(expected), std::move(worst)};
	}

	struct VisibleSpawn {
		uint32_t spawnIndex;
		uint8_t distance;
	};

	struct VisibleSpawnsHit {
		const std::vector<VisibleSpawn>* spawns = nullptr;
		uint64_t version = 0;
		uint64_t clearGeneration = 0;
		uint32_t entryIndex = std::numeric_limits<uint32_t>::max();
	};

	// Geometry-only cache of spawns with clear sight to a tile, shared across
	// all bots and combat-profile changes (level-ups, skills, equipment).
	// Split into a compact 16-byte probe table (L2/L3 friendly) plus a dense side
	// vector for entries that actually watched tiles or have visible spawns.
	class VisibleSpawnsCache {
	public:
		static std::vector<VisibleSpawn> computeVisibleSpawns(const Position& position) {
			std::vector<VisibleSpawn> result;
			const int32_t bucketX = position.x / spawnBucketSize;
			const int32_t bucketY = position.y / spawnBucketSize;
			for (int32_t x = bucketX - 1; x <= bucketX + 1; ++x) {
				for (int32_t y = bucketY - 1; y <= bucketY + 1; ++y) {
					if (x < 0 || y < 0) continue;
					const auto bucket = huntAtlas.spawnBuckets.find(
					    spawnBucketKey(static_cast<uint16_t>(x), static_cast<uint16_t>(y), position.z));
					if (bucket == huntAtlas.spawnBuckets.end()) continue;
					for (size_t spawnIndex : bucket->second) {
						const CachedSpawnBlock& spawn = huntAtlas.spawns[spawnIndex];
						const uint32_t distance = std::max(Position::getDistanceX(position, spawn.position),
						                                   Position::getDistanceY(position, spawn.position));
						if (distance > heatRadius) continue;
						if (!g_game.isSightClear(spawn.position, position, true)) continue;
						result.push_back({static_cast<uint32_t>(spawnIndex), static_cast<uint8_t>(distance)});
					}
				}
			}
			return result;
		}

		VisibleSpawnsHit lookupOrCompute(uint64_t atlasRevision, const Position& position) {
			if (revision != atlasRevision) {
				slots.clear();
				entries.clear();
				count = 0;
				revision = atlasRevision;
				++clearGeneration;
			}
			const uint64_t tileKey = (uint64_t(position.z) << 32) | (uint64_t(position.x) << 16) | position.y;
			if (!slots.empty()) {
				const size_t mask = slots.size() - 1;
				size_t idx = PlayerBotRouteChanges::mixTile(tileKey) & mask;
				while (true) {
					Slot& slot = slots[idx];
					if (slot.key == tileKey) {
						if (slot.entryIndex == NoEntry) return {nullptr, 0, clearGeneration, NoEntry};
						Entry& entry = entries[slot.entryIndex];
						if (!entry.hasWatch) return {&entry.spawns, entry.version, clearGeneration, slot.entryIndex};
						if (entry.watch.valid()) {
							if (PlayerBotRouteChanges::hasObserver()) PlayerBotRouteChanges::absorb(entry.watch);
							return {&entry.spawns, entry.version, clearGeneration, slot.entryIndex};
						}
						PlayerBotRouteChanges::Watch fresh;
						std::vector<VisibleSpawn> computed;
						{
							PlayerBotRouteChanges::Scope scope(fresh);
							computed = computeVisibleSpawns(position);
						}
						if (fresh.valid()) {
							fresh.imports.clear();
							entry.spawns = std::move(computed);
							entry.hasWatch = !fresh.tiles.empty();
							entry.watch = std::move(fresh);
							entry.version = ++nextVersion;
							return {&entry.spawns, entry.version, clearGeneration, slot.entryIndex};
						}
						transient = std::move(computed);
						return {&transient, 0, clearGeneration, NoEntry};
					}
					if (slot.key == Empty) break;
					idx = (idx + 1) & mask;
				}
			}

			PlayerBotRouteChanges::Watch fresh;
			std::vector<VisibleSpawn> computed;
			{
				PlayerBotRouteChanges::Scope scope(fresh);
				computed = computeVisibleSpawns(position);
			}
			if (fresh.valid()) {
				fresh.imports.clear();
				return insert(tileKey, std::move(computed), std::move(fresh));
			}
			transient = std::move(computed);
			return {&transient, 0, clearGeneration, NoEntry};
		}

	private:
		static constexpr uint64_t Empty = std::numeric_limits<uint64_t>::max();
		static constexpr uint32_t NoEntry = std::numeric_limits<uint32_t>::max();
		static constexpr size_t MaxEntries = 262144;

		struct Slot {
			uint64_t key = Empty;
			uint32_t entryIndex = NoEntry;
			uint32_t reserved = 0;
		};

		struct Entry {
			uint64_t version = 0;
			bool hasWatch = false;
			std::vector<VisibleSpawn> spawns;
			PlayerBotRouteChanges::Watch watch;
		};

		VisibleSpawnsHit insert(uint64_t tileKey, std::vector<VisibleSpawn> spawns,
		                        PlayerBotRouteChanges::Watch watch) {
			if (count >= MaxEntries) {
				slots.clear();
				entries.clear();
				count = 0;
				++clearGeneration;
			}
			if ((count + 1) * 10 >= slots.size() * 6) {
				rehash(slots.empty() ? 2048 : slots.size() * 2);
			}
			return insertNoGrow(tileKey, std::move(spawns), std::move(watch));
		}

		VisibleSpawnsHit insertNoGrow(uint64_t tileKey, std::vector<VisibleSpawn> spawns,
		                              PlayerBotRouteChanges::Watch watch) {
			const size_t mask = slots.size() - 1;
			size_t idx = PlayerBotRouteChanges::mixTile(tileKey) & mask;
			while (slots[idx].key != Empty && slots[idx].key != tileKey) idx = (idx + 1) & mask;
			if (slots[idx].key == Empty) ++count;
			const bool hasWatch = !watch.tiles.empty();
			if (spawns.empty() && !hasWatch) {
				slots[idx] = Slot{tileKey, NoEntry, 0};
				return {nullptr, 0, clearGeneration, NoEntry};
			}
			const uint64_t ver = ++nextVersion;
			const uint32_t entryIdx = static_cast<uint32_t>(entries.size());
			entries.push_back(Entry{ver, hasWatch, std::move(spawns), std::move(watch)});
			slots[idx] = Slot{tileKey, entryIdx, 0};
			return {&entries[entryIdx].spawns, ver, clearGeneration, entryIdx};
		}

		void rehash(size_t newCapacity) {
			std::vector<Slot> old = std::move(slots);
			slots.resize(newCapacity);
			count = 0;
			for (const Slot& slot : old) {
				if (slot.key != Empty) {
					const size_t mask = slots.size() - 1;
					size_t idx = PlayerBotRouteChanges::mixTile(slot.key) & mask;
					while (slots[idx].key != Empty) idx = (idx + 1) & mask;
					slots[idx] = slot;
					++count;
				}
			}
		}

		uint64_t revision = 0;
		uint64_t nextVersion = 1;
		uint64_t clearGeneration = 1;
		std::vector<Slot> slots;
		std::vector<Entry> entries;
		size_t count = 0;
		std::vector<VisibleSpawn> transient;
	};

	VisibleSpawnsCache& sharedVisibleSpawnsCache()
	{
		static VisibleSpawnsCache cache;
		return cache;
	}

	// Compact per-(atlasRevision, combat) danger cache indexed directly by
	// VisibleSpawnsCache entryIndex (O(1) array load, no second hash probe), plus
	// a flat coarse portal-endpoint cache shared by all bots with this profile.
	class DangerProfileCache {
	public:
		explicit DangerProfileCache(PlayerBotDangerSampleKey profileKey)
		    : profile(profileKey), cacheId(++nextProfileCacheId) {}

		uint64_t id() const { return cacheId; }

		bool matches(uint64_t revision, const PlayerBotDangerSampleKey& key) const {
			return profile.atlasRevision == revision && profile.combatHash == key.combatHash &&
			       profile.combat == key.combat;
		}

		std::shared_ptr<const std::vector<PlayerBotDamageRates>> sharedSpawnDamages(
		    uint64_t atlasRev, const PlayerBotCombatProfile& combat) {
			if (spawnDamages && spawnDamagesRevision == atlasRev &&
			    spawnDamages->size() == huntAtlas.spawns.size()) {
				return spawnDamages;
			}
			auto computed = std::make_shared<std::vector<PlayerBotDamageRates>>();
			computed->reserve(huntAtlas.spawns.size());
			for (const CachedSpawnBlock& spawn : huntAtlas.spawns) {
				computed->push_back(cachedSpawnDamageRates(spawn, combat));
			}
			spawnDamages = computed;
			spawnDamagesRevision = atlasRev;
			return spawnDamages;
		}

		struct CachedMonsterCombat {
			double expectedDamagePerSecond = 0.0;
			double outgoingDamagePerSecond = 0.0;
		};

		const CachedMonsterCombat& cachedMonsterCombat(const MonsterType& monster, const PlayerBotCombatProfile& combat) {
			auto it = monsterCombat.find(&monster);
			if (it != monsterCombat.end()) return it->second;
			CachedMonsterCombat m;
			m.expectedDamagePerSecond = cachedMonsterDamageRates(monster, combat).unshieldedTotal();
			m.outgoingDamagePerSecond = expectedPlayerDamagePerSecond(combat, monster);
			return monsterCombat.emplace(&monster, m).first->second;
		}

		const std::pair<PlayerBotEncounterAttacker, PlayerBotEncounterAttacker>& cachedSpawnEncounter(
		    size_t spawnIndex, uint64_t atlasRev, const PlayerBotCombatProfile& combat) {
			if (spawnEncountersRevision != atlasRev || spawnEncounters.size() != huntAtlas.spawns.size()) {
				spawnEncounters.clear();
				spawnEncounters.resize(huntAtlas.spawns.size());
				spawnEncountersRevision = atlasRev;
			}
			auto& slot = spawnEncounters[spawnIndex];
			if (!slot) {
				slot = spawnEncounter(huntAtlas.spawns[spawnIndex], combat);
			}
			return *slot;
		}

		double computeDanger(const std::vector<VisibleSpawn>& spawns, const PlayerBotCombatProfile& combat) {
			if (spawns.empty()) return 0.0;
			const auto& allDamages = *sharedSpawnDamages(huntAtlasRevision, combat);
			struct TopAttacker {
				uint32_t spawnIndex = 0;
				double reach = 0.0;
				double total = 0.0;
			};
			std::array<TopAttacker, maximumModeledAttackers> top{};
			size_t topCount = 0;
			for (const VisibleSpawn& entry : spawns) {
				constexpr uint8_t fullExposureRadius = 3;
				const double reach = entry.distance <= fullExposureRadius ? 1.0 :
				    static_cast<double>(heatRadius + 1 - entry.distance) / (heatRadius + 1);
				const PlayerBotDamageRates& base = allDamages[entry.spawnIndex];
				const double baseTotal = base.conditions.empty() ? base.direct : base.unshieldedTotal();
				const double scaledTotal = baseTotal * reach;
				if (scaledTotal <= top.back().total) continue;
				TopAttacker cand{entry.spawnIndex, reach, scaledTotal};
				if (topCount < maximumModeledAttackers) ++topCount;
				for (size_t s = 0; s < maximumModeledAttackers; ++s) {
					if (cand.total <= top[s].total) continue;
					std::swap(top[s], cand);
				}
			}
			if (topCount == 0) return 0.0;
			bool hasConditions = false;
			for (size_t s = 0; s < topCount; ++s) {
				if (!allDamages[top[s].spawnIndex].conditions.empty()) {
					hasConditions = true;
					break;
				}
			}
			const int32_t maxHp = std::max<int32_t>(combat.maximumHealth, 1);
			if (!hasConditions) {
				double direct = 0.0, shieldSavings = 0.0, blockableAps = 0.0, blockableSources = 0.0;
				for (size_t s = 0; s < topCount; ++s) {
					const PlayerBotDamageRates& base = allDamages[top[s].spawnIndex];
					const double r = top[s].reach;
					direct += base.direct * r;
					shieldSavings += base.shieldSavings * r;
					blockableAps += base.blockableAttacksPerSecond * r;
					blockableSources += base.blockableSources * r;
				}
				const double shieldShare = std::min(blockableAps > 1.0 ? 1.0 / blockableAps : 1.0,
				    blockableSources > 2.0 ? 2.0 / blockableSources : 1.0);
				return std::max(0.0, direct - shieldSavings * shieldShare) / maxHp;
			}
			PlayerBotDamageRates combined;
			for (size_t s = 0; s < topCount; ++s) {
				combined.merge(allDamages[top[s].spawnIndex], top[s].reach);
			}
			return combined.total() / maxHp;
		}

		double dangerForVisible(const VisibleSpawnsHit& hit, const PlayerBotCombatProfile& combat) {
			if (!hit.spawns || hit.spawns->empty()) return 0.0;
			if (hit.version != 0 && hit.entryIndex != NoEntry) {
				if (visibleClearGen != hit.clearGeneration) {
					entryDangers.clear();
					visibleClearGen = hit.clearGeneration;
				}
				if (hit.entryIndex < entryDangers.size() && entryDangers[hit.entryIndex].visibleVersion == hit.version) {
					return entryDangers[hit.entryIndex].danger;
				}
			}
			const double danger = computeDanger(*hit.spawns, combat);
			if (hit.version != 0 && hit.entryIndex != NoEntry) {
				if (hit.entryIndex >= entryDangers.size()) {
					entryDangers.resize(hit.entryIndex + 1);
				}
				entryDangers[hit.entryIndex] = {hit.version, danger};
			}
			return danger;
		}

		void ensureCoarseLayout(uint64_t structureRevision, size_t endpointCount) {
			if (coarseStructureRevision == structureRevision && coarseVersions.size() == endpointCount) return;
			coarseStructureRevision = structureRevision;
			coarseVersions.assign(endpointCount, 0);
			coarseDangers.assign(endpointCount, 0.0);
		}

		uint64_t coarseStructureRevision = 0;
		std::vector<uint64_t> coarseVersions;
		std::vector<double> coarseDangers;

		// Cached 3x3 approach-safety bitmasks per spawnIndex (bit 9 = populated,
		// bits 0..8 = safe under default PlayerBotNavigationRiskProfile peak).
		uint64_t approachSafeAtlasRev = 0;
		uint64_t approachSafeEpoch = 0;
		uint64_t approachSafeProjRev = std::numeric_limits<uint64_t>::max();
		std::vector<uint16_t> approachSafeMasks;

		uint16_t cachedApproachSafeMask(size_t spawnIndex, uint16_t stableMask, uint64_t atlasRev,
		                                const PlayerBotNavSnapshot& nav,
		                                const PlayerBotWorkerDangerSnapshot& workerDanger) {
			const uint64_t ep = nav.snapshotEpoch();
			const uint64_t pr = nav.projectileRevision();
			if (approachSafeAtlasRev != atlasRev || approachSafeEpoch != ep ||
			    approachSafeProjRev != pr || approachSafeMasks.size() != huntAtlas.spawns.size()) {
				approachSafeMasks.assign(huntAtlas.spawns.size(), 0);
				approachSafeAtlasRev = atlasRev;
				approachSafeEpoch = ep;
				approachSafeProjRev = pr;
			}
			uint16_t& slot = approachSafeMasks[spawnIndex];
			if ((slot & (1u << 9)) != 0) return slot;
			const Position& spawnPos = huntAtlas.spawns[spawnIndex].position;
			const double defaultMaxPeak = PlayerBotNavigationRiskProfile{}.maximumHealthLossPerSecond;
			uint16_t safeBits = (1u << 9);
			for (int dx = -1; dx <= 1; ++dx) {
				for (int dy = -1; dy <= 1; ++dy) {
					const uint8_t bit = static_cast<uint8_t>((dx + 1) * 3 + (dy + 1));
					if ((stableMask & (1u << bit)) == 0) continue;
					const int nx = int(spawnPos.x) + dx, ny = int(spawnPos.y) + dy;
					if (nx < 0 || nx > UINT16_MAX || ny < 0 || ny > UINT16_MAX) continue;
					const Position cand(static_cast<uint16_t>(nx), static_cast<uint16_t>(ny), spawnPos.z);
					if (playerBotNavigationPeakAccepts(defaultMaxPeak, workerDanger.staticDangerAt(nav, cand, nullptr))) {
						safeBits |= static_cast<uint16_t>(1u << bit);
					}
				}
			}
			slot = safeBits;
			return slot;
		}

	private:
		static constexpr uint32_t NoEntry = std::numeric_limits<uint32_t>::max();

		struct EntryDanger {
			uint64_t visibleVersion = 0;
			double danger = 0.0;
		};

		const PlayerBotDamageRates& cachedMonsterDamageRates(const MonsterType& monster, const PlayerBotCombatProfile& combat) {
			auto it = monsterRates.find(&monster);
			if (it != monsterRates.end()) return it->second;
			return monsterRates.emplace(&monster, monsterDamageRates(monster, combat)).first->second;
		}

		PlayerBotDamageRates cachedSpawnDamageRates(const CachedSpawnBlock& spawn, const PlayerBotCombatProfile& combat) {
			if (spawn.monsters.empty()) return {};
			if (spawn.monsters.size() == 1) return cachedMonsterDamageRates(*spawn.monsters.front().first, combat);
			PlayerBotDamageRates damage;
			double noSelectionProbability = 1;
			for (const auto& [monster, chance] : spawn.monsters) {
				const double selectionProbability = noSelectionProbability * std::min(chance / 100.0, 1.0);
				damage.addAlternative(cachedMonsterDamageRates(*monster, combat), selectionProbability);
				noSelectionProbability -= selectionProbability;
			}
			damage.addAlternative(cachedMonsterDamageRates(*spawn.monsters.front().first, combat), noSelectionProbability);
			return damage;
		}

		PlayerBotDangerSampleKey profile;
		uint64_t cacheId = 0;
		inline static uint64_t nextProfileCacheId = 0;
		std::unordered_map<const MonsterType*, PlayerBotDamageRates> monsterRates;
		std::unordered_map<const MonsterType*, CachedMonsterCombat> monsterCombat;
		uint64_t spawnEncountersRevision = 0;
		std::vector<std::optional<std::pair<PlayerBotEncounterAttacker, PlayerBotEncounterAttacker>>> spawnEncounters;
		uint64_t visibleClearGen = 0;
		std::vector<EntryDanger> entryDangers;
		uint64_t spawnDamagesRevision = 0;
		std::shared_ptr<const std::vector<PlayerBotDamageRates>> spawnDamages;
	};

	std::shared_ptr<DangerProfileCache> sharedDangerProfileCache(uint64_t revision, const PlayerBotDangerSampleKey& baseKey)
	{
		static constexpr size_t MaxProfiles = 64;
		static std::vector<std::shared_ptr<DangerProfileCache>> pool;
		for (size_t i = 0; i < pool.size(); ++i) {
			if (pool[i]->matches(revision, baseKey)) {
				if (i != 0) std::swap(pool[0], pool[i]);
				return pool[0];
			}
		}
		auto created = std::make_shared<DangerProfileCache>(baseKey.withTile(revision, Position()));
		if (pool.size() >= MaxProfiles) pool.pop_back();
		pool.insert(pool.begin(), created);
		return created;
	}

	inline bool tileHasNearbySpawns(const Position& position)
	{
		// Exact 8x8 cell coverage of [spawn.x - heatRadius, spawn.x + heatRadius].
		return huntAtlas.activeSpawnNeighborhoods.count(
		    spawnBucketKey(static_cast<uint16_t>(position.x >> 3), static_cast<uint16_t>(position.y >> 3), position.z));
	}

	// Shared portal-endpoint LOS cache for coarse topology routing. Maintained
	// incrementally against PlayerBotRouteChanges without absorbing unrelated
	// continent-wide portal rays into per-route watches.
	class CoarsePortalSightCache {
	public:
		void sync(uint64_t topoGen, const std::vector<Position>& endpoints) {
			const size_t n = endpoints.size();
			if (topologyGeneration != topoGen || atlasRevision != huntAtlasRevision || nearSpawnMask.size() != n) {
				topologyGeneration = topoGen;
				atlasRevision = huntAtlasRevision;
				nearSpawnMask.resize(n);
				for (size_t i = 0; i < n; ++i) {
					nearSpawnMask[i] = tileHasNearbySpawns(endpoints[i]) ? 1 : 0;
				}
				resetComputed(n);
				PlayerBotRouteChanges::forEachChangeSince(lastEpoch, lastRevision, [](uint64_t) {});
				return;
			}
			const bool incremental = PlayerBotRouteChanges::forEachChangeSince(
			    lastEpoch, lastRevision, [this](uint64_t tileKey) {
				    const auto it = tileToEndpoints.find(tileKey);
				    if (it == tileToEndpoints.end()) return;
				    for (uint32_t id : it->second) {
					    if (id < endpointComputed.size()) {
						    endpointComputed[id] = 0;
						    sightVersions[id] = ++nextSightVersion;
					    }
				    }
				    ++invalidationCounter;
				    tileToEndpoints.erase(it);
			    });
			if (!incremental) {
				resetComputed(n);
			}
		}

		const std::vector<VisibleSpawn>& spawnsFor(uint32_t id, const Position& position, bool& cacheable) {
			if (endpointComputed[id]) {
				cacheable = true;
				return endpointSpawns[id];
			}
			PlayerBotRouteChanges::Watch fresh;
			std::vector<VisibleSpawn> computed;
			{
				PlayerBotRouteChanges::Scope scope(fresh, /*isolate=*/true);
				computed = VisibleSpawnsCache::computeVisibleSpawns(position);
			}
			if (fresh.valid()) {
				fresh.tiles.forEach([this, id](uint64_t tileKey) {
					auto& list = tileToEndpoints[tileKey];
					if (std::find(list.begin(), list.end(), id) == list.end()) {
						list.push_back(id);
					}
				});
				endpointSpawns[id] = std::move(computed);
				endpointComputed[id] = 1;
				cacheable = true;
				return endpointSpawns[id];
			}
			transient = std::move(computed);
			cacheable = false;
			return transient;
		}

		uint64_t structureRevision = 0;
		uint64_t invalidationCounter = 1;
		std::vector<uint8_t> nearSpawnMask;
		std::vector<uint64_t> sightVersions;

	private:
		void resetComputed(size_t n) {
			++structureRevision;
			++invalidationCounter;
			const uint64_t initialVersion = ++nextSightVersion;
			endpointComputed.assign(n, 0);
			endpointSpawns.assign(n, {});
			sightVersions.assign(n, initialVersion);
			tileToEndpoints.clear();
		}

		uint64_t topologyGeneration = 0;
		uint64_t atlasRevision = 0;
		uint64_t lastEpoch = std::numeric_limits<uint64_t>::max();
		uint64_t lastRevision = 0;
		uint64_t nextSightVersion = 1;
		std::vector<uint8_t> endpointComputed;
		std::vector<std::vector<VisibleSpawn>> endpointSpawns;
		std::unordered_map<uint64_t, std::vector<uint32_t>> tileToEndpoints;
		std::vector<VisibleSpawn> transient;
	};

	CoarsePortalSightCache& sharedCoarsePortalSightCache()
	{
		static CoarsePortalSightCache cache;
		return cache;
	}

	class CoarsePortalDangerAdapter final : public PlayerBotCoarseDangerCache {
	public:
		CoarsePortalDangerAdapter(const PlayerBotCombatProfile& combat, const PlayerBotDangerSampleKey& baseKey,
		                          uint64_t initialRevision, std::shared_ptr<DangerProfileCache> initialCache,
		                          std::function<double(const Position&)> dynamic)
		    : combat(combat), baseKey(baseKey), cachedRevision(initialRevision), profileCache(std::move(initialCache))
		{
			dynamicDanger = std::move(dynamic);
		}

		uint64_t cacheIdentity() const override {
			return profileCache ? profileCache->id() : 0;
		}

		uint64_t cacheVersion() const override {
			if (endpointCount == 0 || !profileCache) return 0;
			const CoarsePortalSightCache& sight = sharedCoarsePortalSightCache();
			return (cachedRevision << 24) ^ sight.invalidationCounter;
		}

		void prepare(uint64_t topologyGeneration, const std::vector<Position>& endpoints) override {
			if (!huntAtlas.initialized || combat.maximumHealth <= 0 ||
			    huntAtlas.spawnGeneration != g_game.map.spawns.getGeneration() ||
			    huntAtlas.topologyGeneration != topologyGeneration) {
				endpointCount = 0;
				nearSpawnMask = nullptr;
				sightVersions = nullptr;
				cachedVersions = nullptr;
				cachedDangers = nullptr;
				return;
			}
			CoarsePortalSightCache& sight = sharedCoarsePortalSightCache();
			sight.sync(topologyGeneration, endpoints);
			if (!profileCache || cachedRevision != huntAtlasRevision) {
				profileCache = sharedDangerProfileCache(huntAtlasRevision, baseKey);
				cachedRevision = huntAtlasRevision;
			}
			profileCache->ensureCoarseLayout(sight.structureRevision, endpoints.size());
			endpointCount = endpoints.size();
			nearSpawnMask = sight.nearSpawnMask.data();
			sightVersions = sight.sightVersions.data();
			cachedVersions = profileCache->coarseVersions.data();
			cachedDangers = profileCache->coarseDangers.data();
		}

		double computeEndpoint(uint32_t endpointId, const Position& position) override {
			if (endpointCount == 0 || endpointId >= endpointCount || !profileCache) {
				return dynamicDanger ? dynamicDanger(position) : 0.0;
			}
			CoarsePortalSightCache& sight = sharedCoarsePortalSightCache();
			bool cacheable = false;
			const auto& spawns = sight.spawnsFor(endpointId, position, cacheable);
			const double staticDanger = spawns.empty() ? 0.0 : profileCache->computeDanger(spawns, combat);
			if (cacheable) {
				profileCache->coarseDangers[endpointId] = staticDanger;
				profileCache->coarseVersions[endpointId] = sight.sightVersions[endpointId];
			}
			return dynamicDanger ? std::max(staticDanger, dynamicDanger(position)) : staticDanger;
		}

	private:
		PlayerBotCombatProfile combat;
		PlayerBotDangerSampleKey baseKey;
		uint64_t cachedRevision = 0;
		std::shared_ptr<DangerProfileCache> profileCache;
	};

	double travelDangerWithCache(const PlayerBotCombatProfile& combat, const PlayerBotDangerSampleKey& baseKey,
	                             uint64_t& cachedRevision, std::shared_ptr<DangerProfileCache>& cache,
	                             const Position& position)
	{
		if (!huntAtlas.initialized || combat.maximumHealth <= 0 ||
		    huntAtlas.spawnGeneration != g_game.map.spawns.getGeneration() ||
		    huntAtlas.topologyGeneration != PlayerBotTopology::instance().generation()) return 0.0;
		if (!tileHasNearbySpawns(position)) return 0.0;
		const VisibleSpawnsHit hit = sharedVisibleSpawnsCache().lookupOrCompute(huntAtlasRevision, position);
		if (!hit.spawns || hit.spawns->empty()) return 0.0;
		if (!cache || cachedRevision != huntAtlasRevision) {
			cache = sharedDangerProfileCache(huntAtlasRevision, baseKey);
			cachedRevision = huntAtlasRevision;
		}
		return cache->dangerForVisible(hit, combat);
	}

	double expectedDamagePerSecondAt(const PlayerBotCombatProfile& combat, const Position& position)
	{
		if (!huntAtlas.initialized || combat.maximumHealth <= 0 ||
		    huntAtlas.spawnGeneration != g_game.map.spawns.getGeneration() ||
		    huntAtlas.topologyGeneration != PlayerBotTopology::instance().generation()) return 0;
		if (!tileHasNearbySpawns(position)) return 0;
		const VisibleSpawnsHit hit = sharedVisibleSpawnsCache().lookupOrCompute(huntAtlasRevision, position);
		if (!hit.spawns || hit.spawns->empty()) return 0;
		const PlayerBotDangerSampleKey baseKey(0, Position(), combat);
		auto cache = sharedDangerProfileCache(huntAtlasRevision, baseKey);
		return cache->dangerForVisible(hit, combat) * std::max<int32_t>(combat.maximumHealth, 1);
	}

	double expectedCoinGold(const std::vector<LootBlock>& loot, double rate, PlayerBotLootCountMemo& memo);

	void buildHuntAtlas(uint64_t& snapshotTimeUs, uint64_t& clusteringTimeUs)
	{
		const auto buildStarted = std::chrono::steady_clock::now();
		huntAtlas = HuntAtlas{};
		huntAtlas.lootRate = g_config.getNumber(ConfigManager::RATE_LOOT);
		PlayerBotLootCountMemo lootCounts;
		const auto snapshotStarted = std::chrono::steady_clock::now();
		for (SpawnBlockSnapshot& snapshot : g_game.map.spawns.getMonsterSpawnSnapshots()) {
			snapshot.monsterTypes.erase(std::remove_if(snapshot.monsterTypes.begin(), snapshot.monsterTypes.end(),
				[](const auto& entry) {
					return !entry.first || !entry.first->info.isHostile || !entry.first->info.isAttackable;
			}), snapshot.monsterTypes.end());
			if (!snapshot.monsterTypes.empty()) {
				for (const auto& entry : snapshot.monsterTypes) {
					if (huntAtlas.coinGold.find(entry.first) == huntAtlas.coinGold.end()) {
						huntAtlas.coinGold.emplace(entry.first,
						    expectedCoinGold(entry.first->info.lootItems, huntAtlas.lootRate, lootCounts));
					}
				}
				huntAtlas.spawns.push_back({snapshot.position, snapshot.interval, std::move(snapshot.monsterTypes)});
			}
		}
		snapshotTimeUs = std::chrono::duration_cast<std::chrono::microseconds>(
			std::chrono::steady_clock::now() - snapshotStarted).count();

		const auto clusteringStarted = std::chrono::steady_clock::now();
		for (size_t index = 0; index < huntAtlas.spawns.size(); ++index) {
			const Position& position = huntAtlas.spawns[index].position;
			const int32_t bx = position.x / spawnBucketSize;
			const int32_t by = position.y / spawnBucketSize;
			huntAtlas.spawnBuckets[spawnBucketKey(static_cast<uint16_t>(bx), static_cast<uint16_t>(by), position.z)].push_back(index);
			const int32_t minCx = std::max<int32_t>(0, static_cast<int32_t>(position.x) - heatRadius) >> 3;
			const int32_t maxCx = (static_cast<int32_t>(position.x) + heatRadius) >> 3;
			const int32_t minCy = std::max<int32_t>(0, static_cast<int32_t>(position.y) - heatRadius) >> 3;
			const int32_t maxCy = (static_cast<int32_t>(position.y) + heatRadius) >> 3;
			for (int32_t cx = minCx; cx <= maxCx; ++cx) {
				for (int32_t cy = minCy; cy <= maxCy; ++cy) {
					huntAtlas.activeSpawnNeighborhoods.insert(
					    spawnBucketKey(static_cast<uint16_t>(cx), static_cast<uint16_t>(cy), position.z));
				}
			}
		}
		for (CachedSpawnBlock& spawn : huntAtlas.spawns) {
			const int32_t bucketX = spawn.position.x / spawnBucketSize;
			const int32_t bucketY = spawn.position.y / spawnBucketSize;
			for (int32_t x = bucketX - 1; x <= bucketX + 1; ++x) {
				for (int32_t y = bucketY - 1; y <= bucketY + 1; ++y) {
					if (x < 0 || y < 0) continue;
					auto nearby = huntAtlas.spawnBuckets.find(spawnBucketKey(static_cast<uint16_t>(x), static_cast<uint16_t>(y), spawn.position.z));
					if (nearby == huntAtlas.spawnBuckets.end()) continue;
					for (size_t candidate : nearby->second) {
						if (heatOverlaps(spawn.position, huntAtlas.spawns[candidate].position)) {
							spawn.neighbors.push_back(candidate);
						}
					}
				}
			}
		}
		std::vector<bool> assigned(huntAtlas.spawns.size(), false);
		std::vector<size_t> pocketForSpawn(huntAtlas.spawns.size(), 0);
		for (size_t seed = 0; seed < huntAtlas.spawns.size(); ++seed) {
			if (assigned[seed]) continue;
			CachedPocket pocket;
			pocket.floor = huntAtlas.spawns[seed].position.z;
			std::deque<size_t> frontier = {seed};
			assigned[seed] = true;
			uint64_t xTotal = 0;
			uint64_t yTotal = 0;
			while (!frontier.empty()) {
				const size_t current = frontier.front();
				frontier.pop_front();
				pocket.members.push_back(current);
				xTotal += huntAtlas.spawns[current].position.x;
				yTotal += huntAtlas.spawns[current].position.y;
				for (size_t candidate : huntAtlas.spawns[current].neighbors) {
					if (!assigned[candidate] &&
					    heatOverlaps(huntAtlas.spawns[current].position, huntAtlas.spawns[candidate].position) &&
					    Position::getDistanceX(huntAtlas.spawns[seed].position, huntAtlas.spawns[candidate].position) <= maximumRegionRadius &&
					    Position::getDistanceY(huntAtlas.spawns[seed].position, huntAtlas.spawns[candidate].position) <= maximumRegionRadius) {
						assigned[candidate] = true;
						frontier.push_back(candidate);
					}
				}
			}
			pocket.center = Position(static_cast<uint16_t>(xTotal / pocket.members.size()),
			                         static_cast<uint16_t>(yTotal / pocket.members.size()), pocket.floor);
			const size_t pocketIndex = huntAtlas.pockets.size();
			for (size_t member : pocket.members) pocketForSpawn[member] = pocketIndex;
			huntAtlas.pockets.push_back(std::move(pocket));
		}

		std::vector<std::set<size_t>> directedPocketEdges(huntAtlas.pockets.size());
		auto nearestPocket = [&pocketForSpawn](const Position& position) -> std::optional<size_t> {
			const int32_t bucketX = position.x / spawnBucketSize;
			const int32_t bucketY = position.y / spawnBucketSize;
			uint32_t bestDistance = std::numeric_limits<uint32_t>::max();
			std::optional<size_t> best;
			for (int32_t x = bucketX - 2; x <= bucketX + 2; ++x) {
				for (int32_t y = bucketY - 2; y <= bucketY + 2; ++y) {
					if (x < 0 || y < 0) continue;
					auto bucket = huntAtlas.spawnBuckets.find(spawnBucketKey(static_cast<uint16_t>(x), static_cast<uint16_t>(y), position.z));
					if (bucket == huntAtlas.spawnBuckets.end()) continue;
					for (size_t spawnIndex : bucket->second) {
						const Position& spawn = huntAtlas.spawns[spawnIndex].position;
						if (Position::getDistanceX(position, spawn) > atlasPortalLinkRadius ||
						    Position::getDistanceY(position, spawn) > atlasPortalLinkRadius) continue;
						if (!PlayerBotTopology::instance().sameWalkNode(position, spawn)) continue;
						const uint32_t distance = Position::getDistanceX(position, spawn) + Position::getDistanceY(position, spawn);
						if (distance < bestDistance) {
							bestDistance = distance;
							best = pocketForSpawn[spawnIndex];
						}
					}
				}
			}
			return best;
		};
		for (const PlayerBotTopologyPortal& portal : PlayerBotTopology::instance().portals()) {
			if (portal.approach.z == portal.destination.z) continue;
			const auto source = nearestPocket(portal.approach);
			const auto destination = nearestPocket(portal.destination);
			if (!source || !destination || *source == *destination) continue;
			directedPocketEdges[*source].insert(*destination);
		}
		std::vector<std::set<size_t>> pocketEdges(huntAtlas.pockets.size());
		for (size_t source = 0; source < directedPocketEdges.size(); ++source) {
			for (size_t destination : directedPocketEdges[source]) {
				if (directedPocketEdges[destination].find(source) == directedPocketEdges[destination].end()) continue;
				pocketEdges[source].insert(destination);
				pocketEdges[destination].insert(source);
			}
		}

		std::vector<bool> pocketAssigned(huntAtlas.pockets.size(), false);
		auto atlasIdentity = [](const std::vector<size_t>& pockets) {
			std::vector<Position> positions;
			for (size_t pocketIndex : pockets) {
				for (size_t member : huntAtlas.pockets[pocketIndex].members) positions.push_back(huntAtlas.spawns[member].position);
			}
			std::sort(positions.begin(), positions.end());
			uint64_t hash = 1469598103934665603ULL;
			for (const Position& position : positions) {
				for (uint64_t value : {static_cast<uint64_t>(position.x), static_cast<uint64_t>(position.y),
				                       static_cast<uint64_t>(position.z)}) {
					hash ^= value;
					hash *= 1099511628211ULL;
				}
			}
			return hash;
		};
		for (size_t seed = 0; seed < huntAtlas.pockets.size(); ++seed) {
			if (pocketAssigned[seed]) continue;
			std::vector<size_t> sitePockets;
			std::deque<size_t> open = {seed};
			pocketAssigned[seed] = true;
			while (!open.empty()) {
				const size_t current = open.front();
				open.pop_front();
				sitePockets.push_back(current);
				for (size_t neighbor : pocketEdges[current]) {
					if (pocketAssigned[neighbor]) continue;
					pocketAssigned[neighbor] = true;
					open.push_back(neighbor);
				}
			}
			++huntAtlas.siteCount;
			const uint64_t siteId = atlasIdentity(sitePockets);

			std::set<std::vector<size_t>> variantKeys;
			auto addVariant = [&](std::vector<size_t> pockets) {
				std::vector<size_t> key = pockets;
				std::sort(key.begin(), key.end());
				key.erase(std::unique(key.begin(), key.end()), key.end());
				if (key.empty() || !variantKeys.insert(key).second) return;
				CachedVariant variant;
				variant.siteId = siteId;
				variant.variantId = atlasIdentity(key);
				variant.pockets = std::move(pockets);
				std::set<uint8_t> floors;
				for (size_t pocketIndex : variant.pockets) {
					floors.insert(huntAtlas.pockets[pocketIndex].floor);
					variant.members.insert(variant.members.end(), huntAtlas.pockets[pocketIndex].members.begin(),
					                       huntAtlas.pockets[pocketIndex].members.end());
				}
				variant.center = huntAtlas.pockets[variant.pockets.front()].center;
				variant.floorCount = static_cast<uint32_t>(floors.size());
				huntAtlas.variants.push_back(std::move(variant));
			};

			for (size_t pocket : sitePockets) addVariant({pocket});
			size_t neighborhoods = 0;
			for (size_t pocket : sitePockets) {
				if (neighborhoods >= maximumNeighborhoodVariantsPerSite) break;
				std::vector<size_t> neighborhood = {pocket};
				neighborhood.insert(neighborhood.end(), pocketEdges[pocket].begin(), pocketEdges[pocket].end());
				if (neighborhood.size() > 1) {
					addVariant(std::move(neighborhood));
					++neighborhoods;
				}
			}
			if (sitePockets.size() > 1) addVariant(sitePockets);
		}
		clusteringTimeUs = std::chrono::duration_cast<std::chrono::microseconds>(
			std::chrono::steady_clock::now() - clusteringStarted).count();
		huntAtlas.spawnGeneration = g_game.map.spawns.getGeneration();
		huntAtlas.topologyGeneration = PlayerBotTopology::instance().generation();
		huntAtlas.buildTimeUs = std::chrono::duration_cast<std::chrono::microseconds>(
			std::chrono::steady_clock::now() - buildStarted).count();
		huntAtlas.initialized = true;
		++huntAtlasRevision;
		cachedWorkerAtlasSnapshot.reset();
	}

	double expectedCoinGold(const std::vector<LootBlock>& loot, double rate, PlayerBotLootCountMemo& memo)
	{
		double gold = 0;
		for (const LootBlock& block : loot) {
			const ItemType& type = Item::items[block.id];
			if (type.worth != 0) {
				gold += type.worth * memo.expectedCount(block.chance, block.countmax, type.stackable, rate);
			} else if (!block.childLoot.empty()) {
				gold += memo.expectedCount(block.chance, block.countmax, false, rate) * expectedCoinGold(block.childLoot, rate, memo);
			}
		}
		return gold;
	}

	PlayerBotHuntRegion scoreRegion(Player& player, const PlayerBotHuntPlanningProfile& planningProfile,
		size_t candidateIndex, const std::set<uint64_t>& excludedVariants,
		const std::map<uint64_t, PlayerBotHuntRegionPerformance>& performance,
		uint32_t huntDurationSeconds, const PlayerBotTopologyDistances* topologyDistances,
		bool& withinPlanningScope)
	{
		const PlayerBotCombatProfile& profile = planningProfile.combat;
		const uint16_t staminaMinutes = player.getStaminaMinutes();
		const CachedVariant& cached = huntAtlas.variants[candidateIndex];
		const PlayerBotDangerSampleKey baseKey(0, Position(), profile);
		thread_local std::shared_ptr<DangerProfileCache> lastScoreProfileCache;
		thread_local PlayerBotWorkerDangerSnapshot lastScoreWorkerDanger;
		if (!lastScoreProfileCache || !lastScoreProfileCache->matches(huntAtlasRevision, baseKey)) {
			lastScoreProfileCache = sharedDangerProfileCache(huntAtlasRevision, baseKey);
			lastScoreWorkerDanger = PlayerBotHuntRegionAdapter::workerDangerSnapshot(profile);
		}
		auto profileCache = lastScoreProfileCache;
		uint64_t cachedRev = huntAtlasRevision;
		const std::function<double(const Position&)> dangerSampler = [&](const Position& pos) {
			return travelDangerWithCache(profile, baseKey, cachedRev, profileCache, pos);
		};
		// Static topology describes walking/tool portals only. A disconnected
		// variant remains a candidate because the bounded route preflight can
		// reach it through a verified NPC travel offer.
		std::vector<std::pair<size_t, Position>> memberApproaches;
		memberApproaches.reserve(cached.members.size());
		const auto navSnap = PlayerBotNavSnapshot::current(g_game.map);
		const bool fastApproachEligible = navSnap && !player.isPzLocked() &&
		    !(player.getGroup() && player.getGroup()->access);
		auto getWorkerDanger = [&]() -> const PlayerBotWorkerDangerSnapshot& {
			return lastScoreWorkerDanger;
		};
		const Position playerPos = player.getPosition();
		const auto& topology = PlayerBotTopology::instance();
		auto fastNearestApproach = [&](size_t member, const PlayerBotTopologyDistances* dists) -> std::optional<Position> {
			CachedSpawnBlock& sb = huntAtlas.spawns[member];
			if (!fastApproachEligible) {
				return nearestApproach(player, profile, sb.position, dists, &dangerSampler);
			}
			const uint64_t ep = navSnap->snapshotEpoch();
			const uint64_t cRev = navSnap->navContentRevision();
			if (sb.stableApproachEpoch != ep || sb.stableApproachContentRev != cRev) {
				uint16_t mask = 0;
				for (int dx = -1; dx <= 1; ++dx) {
					for (int dy = -1; dy <= 1; ++dy) {
						const int nx = int(sb.position.x) + dx, ny = int(sb.position.y) + dy;
						if (nx < 0 || nx > UINT16_MAX || ny < 0 || ny > UINT16_MAX) continue;
						const Position cand(static_cast<uint16_t>(nx), static_cast<uint16_t>(ny), sb.position.z);
						const PlayerBotNavTile* nt = navSnap->tile(cand);
						if (nt && (nt->flags & NAV_TILE_HOUSE) != 0) {
							mask |= (1u << 15);
						} else if (playerBotStableApproachTile(g_game.map.getTile(cand), player)) {
							mask |= static_cast<uint16_t>(1u << ((dx + 1) * 3 + (dy + 1)));
						}
					}
				}
				sb.stableApproachEpoch = ep;
				sb.stableApproachContentRev = cRev;
				sb.stableApproachMask = mask;
			}
			if ((sb.stableApproachMask & (1u << 15)) != 0) {
				return nearestApproach(player, profile, sb.position, dists, &dangerSampler);
			}
			const uint16_t stableMask = sb.stableApproachMask;
			if ((stableMask & 0x1FFu) == 0) return std::nullopt;
			const auto& wd = getWorkerDanger();
			if (!wd.enabled) {
				return nearestApproach(player, profile, sb.position, dists, &dangerSampler);
			}
			const uint16_t safeMask = profileCache->cachedApproachSafeMask(
			    member, stableMask, huntAtlasRevision, *navSnap, wd);
			const uint16_t usable = static_cast<uint16_t>(stableMask & safeMask & 0x1FFu);
			if (usable == 0) return std::nullopt;
			std::optional<Position> best;
			uint32_t bestScore = UINT32_MAX;
			for (int dx = -1; dx <= 1; ++dx) {
				for (int dy = -1; dy <= 1; ++dy) {
					if (!dx && !dy) continue;
					const uint8_t bit = static_cast<uint8_t>((dx + 1) * 3 + (dy + 1));
					if ((usable & (1u << bit)) == 0) continue;
					const Position cand(static_cast<uint16_t>(sb.position.x + dx),
					                    static_cast<uint16_t>(sb.position.y + dy), sb.position.z);
					std::optional<uint32_t> td;
					if (dists) {
						td = topology.distanceTo(*dists, cand);
						if (!td) continue;
					}
					const uint32_t gd = Position::getDistanceX(playerPos, cand) + Position::getDistanceY(playerPos, cand);
					const uint32_t sc = td ? std::max(gd, *td * topologySectorSize) : gd;
					if (!best || sc < bestScore) { best = cand; bestScore = sc; }
				}
			}
			if (best) return best;
			if ((usable & (1u << 4)) != 0) {
				if (!dists || topology.distanceTo(*dists, sb.position).has_value()) {
					return sb.position;
				}
			}
			return std::nullopt;
		};
		bool locallyReachable = false;
		if (topologyDistances) {
			for (size_t member : cached.members) {
				const auto approach = fastNearestApproach(member, topologyDistances);
				if (approach) {
					locallyReachable = true;
					memberApproaches.emplace_back(member, *approach);
				}
			}
		}
		if (!locallyReachable) {
			for (size_t member : cached.members) {
				const auto approach = fastNearestApproach(member, nullptr);
				if (approach) memberApproaches.emplace_back(member, *approach);
			}
		}
		PlayerBotHuntRegion region;
		region.atlasSiteId = cached.siteId;
		region.atlasVariantId = cached.variantId;
		region.atlasRevision = huntAtlasRevision;
		region.atlasPocketCount = static_cast<uint32_t>(cached.pockets.size());
		region.atlasSpawnCount = static_cast<uint32_t>(cached.members.size());
		region.atlasFloorCount = cached.floorCount;
		region.cashPressure = planningProfile.cashPressure;
		region.supplyRecovery = planningProfile.supplyRecovery;
		region.recoveryLoadoutId = planningProfile.recoveryLoadoutId;
		region.recoveryPreparationCost = planningProfile.recoveryPreparationCost;
		region.combat = planningProfile.combat;
		region.floor = cached.center.z;
		region.center = cached.center;
		std::vector<std::pair<const MonsterType*, PlayerBotHuntMonsterProfile>> profiles;
		profiles.reserve(4);
		std::vector<PlayerBotReplenishmentPoint> replenishment;
		replenishment.reserve(memberApproaches.size());
		double expectedCycleExperience = 0;
		double expectedClearSeconds = 0;
		std::vector<size_t> replenishmentMembers;
		replenishmentMembers.reserve(memberApproaches.size());
		double routineDamagePerSecond = 0;
		for (const auto& [member, approach] : memberApproaches) {
			const CachedSpawnBlock& spawn = huntAtlas.spawns[member];
			if (locallyReachable && planningProfile.originReturnReachability &&
			    !PlayerBotTopology::instance().reachable(*planningProfile.originReturnReachability, approach)) {
				continue;
			}
			region.patrolPoints.push_back(approach);
			PlayerBotReplenishmentPoint point{spawn.position, approach, 0, spawn.interval / 1000.0, true};
			for (const auto& [monsterType, probability] : spawnProbabilities(spawn)) {
				if (probability <= 0) continue;
				const auto& combatMetrics = profileCache->cachedMonsterCombat(*monsterType, profile);
				PlayerBotHuntMonsterProfile* foundProfile = nullptr;
				for (auto& [mt, mp] : profiles) {
					if (mt == monsterType) { foundProfile = &mp; break; }
				}
				if (!foundProfile) {
					profiles.emplace_back(monsterType, PlayerBotHuntMonsterProfile{});
					foundProfile = &profiles.back().second;
					foundProfile->name = monsterType->name;
				}
				PlayerBotHuntMonsterProfile& monsterProfile = *foundProfile;
				monsterProfile.expectedSpawns += probability;
				monsterProfile.experience = monsterType->info.experience;
				monsterProfile.health = monsterType->info.healthMax;
				monsterProfile.expectedDamagePerSecond = combatMetrics.expectedDamagePerSecond;
				const double outgoing = combatMetrics.outgoingDamagePerSecond;
				if (outgoing <= 0) {
					region.monsters.push_back(monsterProfile);
					region.rejectionReason = "no_expected_damage";
					withinPlanningScope = true;
					return region;
				}
				const double fightSeconds = monsterType->info.healthMax / outgoing;
				monsterProfile.predictedFightDamage = monsterProfile.expectedDamagePerSecond * fightSeconds;
				point.fightSeconds += fightSeconds * probability;
				point.ignoresBlocking = point.ignoresBlocking && monsterType->info.isIgnoringSpawnBlock;
				const double gold = staminaMinutes > 840 ? huntAtlas.coinGold.at(monsterType) * probability : 0;
				point.coinGold += gold;
				point.experience += monsterType->info.experience * probability;
				region.experiencePerMinute += monsterType->info.experience * probability *
				                              (60000.0 / std::max<uint32_t>(spawn.interval, 1));
				expectedCycleExperience += monsterType->info.experience * probability;
				expectedClearSeconds += fightSeconds * probability;
			}
			replenishment.push_back(point);
			replenishmentMembers.push_back(member);
		}

		if (profiles.empty() || region.patrolPoints.empty()) return region;
		region.viability = playerBotHuntViability(replenishment, player.getStepDuration() / 1000.0,
		    Map::maxViewportX, Map::maxViewportY);
		const auto recurringShares = playerBotHuntRecurringShares(replenishment.size(), region.viability);
		std::vector<PlayerBotEncounterAttacker> acuteEnvelope;
		std::vector<PlayerBotEncounterAttacker> acute, routineNeighbors;
		const uint64_t projRev = PlayerBotNavSnapshot::current(g_game.map)->projectileRevision();
		for (size_t ri = 0; ri < replenishmentMembers.size(); ++ri) {
			const size_t anchor = replenishmentMembers[ri];
			const double anchorShare = recurringShares[ri];
			CachedSpawnBlock& anchorSpawn = huntAtlas.spawns[anchor];
			if (anchorSpawn.visibleRoutineProjRev != projRev ||
			    anchorSpawn.neighborRoutineVisible.size() != anchorSpawn.neighbors.size()) {
				anchorSpawn.neighborRoutineVisible.resize(anchorSpawn.neighbors.size());
				const auto& from = anchorSpawn.position;
				for (size_t ni = 0; ni < anchorSpawn.neighbors.size(); ++ni) {
					const size_t neighbor = anchorSpawn.neighbors[ni];
					const auto& to = huntAtlas.spawns[neighbor].position;
					anchorSpawn.neighborRoutineVisible[ni] =
					    (neighbor != anchor && Position::getDistanceX(from, to) <= heatRadius &&
					     Position::getDistanceY(from, to) <= heatRadius && g_game.isSightClear(from, to, true)) ? 1 : 0;
				}
				anchorSpawn.visibleRoutineProjRev = projRev;
			}
			acute.clear();
			routineNeighbors.clear();
			acute.reserve(anchorSpawn.neighbors.size());
			routineNeighbors.reserve(anchorSpawn.neighbors.size());
			for (size_t ni = 0; ni < anchorSpawn.neighbors.size(); ++ni) {
				const size_t neighbor = anchorSpawn.neighbors[ni];
				const auto& [expected, worst] = profileCache->cachedSpawnEncounter(neighbor, huntAtlasRevision, profile);
				if (!std::isfinite(worst.fightSeconds)) {
					region.rejectionReason = "no_expected_damage";
					withinPlanningScope = true;
					return region;
				}
				acute.push_back(worst); // One virtual worst alternative per spawn.
				if (anchorSpawn.neighborRoutineVisible[ni]) {
					routineNeighbors.push_back(expected);
				}
			}
			auto strongestFirst = [](const auto& left, const auto& right) {
				return left.damage.unshieldedTotal() > right.damage.unshieldedTotal();
			};
			std::stable_sort(acute.begin(), acute.end(), strongestFirst);
			if (acute.size() > maximumModeledAttackers) acute.resize(maximumModeledAttackers);
			region.modeledMaximumAttackerOverlap = std::max<uint8_t>(
			    region.modeledMaximumAttackerOverlap, static_cast<uint8_t>(acute.size()));
			// A componentwise envelope bounds every potential pack, including
			// a different pack's shorter but larger immediate volley. Retain it
			// for live stock/MP/HP rechecks after route proof and on arrival.
			for (size_t index = 0; index < acute.size(); ++index) {
				if (index == acuteEnvelope.size()) acuteEnvelope.push_back(acute[index]);
				else {
					auto& bound = acuteEnvelope[index];
					bound.damage.boundAlternative(acute[index].damage);
					bound.fightSeconds = std::max(bound.fightSeconds, acute[index].fightSeconds);
					bound.volley = std::max(bound.volley, acute[index].volley);
					bound.audited = bound.audited && acute[index].audited;
				}
			}
			// Routine cost is a local potential-pack mean, not the single worst
			// pack multiplied across the region. Include the anchor exactly once;
			// outside-region neighbors still contribute when visible/in range.
			std::stable_sort(routineNeighbors.begin(), routineNeighbors.end(), strongestFirst);
			if (routineNeighbors.size() >= maximumModeledAttackers) routineNeighbors.resize(maximumModeledAttackers - 1);
			const auto& anchorExpected = profileCache->cachedSpawnEncounter(anchor, huntAtlasRevision, profile).first;
			routineNeighbors.push_back(anchorExpected);
			const size_t members = routineNeighbors.size();
			const auto routine = playerBotEncounterForecast(routineNeighbors);
			routineDamagePerSecond += playerBotRoutineEncounterCost(routine, anchorExpected, members) *
			    anchorShare * (1000.0 / std::max<uint32_t>(anchorSpawn.interval, 1));
		}
		region.encounterForecast = playerBotEncounterForecast(std::move(acuteEnvelope));
		const double worstFightDamage = region.encounterForecast->damage + region.encounterForecast->conditionTail;
		const double worstFightSeconds = region.encounterForecast->seconds;
		std::set<Position> uniquePatrolPoints;
		region.patrolPoints.erase(std::remove_if(region.patrolPoints.begin(), region.patrolPoints.end(),
			[&uniquePatrolPoints](const Position& point) { return !uniquePatrolPoints.insert(point).second; }), region.patrolPoints.end());
		double patrolSeconds = 0;
		if (region.patrolPoints.size() > 1) {
			for (size_t index = 0; index < region.patrolPoints.size(); ++index) {
				const Position& from = region.patrolPoints[index];
				const Position& to = region.patrolPoints[(index + 1) % region.patrolPoints.size()];
				const uint32_t steps = Position::getDistanceX(from, to) + Position::getDistanceY(from, to) +
				                       Position::getDistanceZ(from, to) * 20;
				patrolSeconds += playerBotHuntCoarseTravelSeconds(steps, static_cast<const Creature&>(player).getStepSpeed());
			}
		}
		region.sustainedEligible = region.viability.eligible;
		region.spawnExperiencePerMinute = region.experiencePerMinute;
		const double cycleSeconds = expectedClearSeconds + patrolSeconds;
		region.clearExperiencePerMinute = cycleSeconds > 0 ? expectedCycleExperience * 60.0 / cycleSeconds : 0;
		if (region.clearExperiencePerMinute > 0) {
			region.experiencePerMinute = std::min(region.spawnExperiencePerMinute, region.clearExperiencePerMinute);
		}
		// Costs and income share one recurring-encounter basis: the same duty
		// shares and clear-throughput cap. Charging blocked spawns' fights while
		// paying none of their kills made every short outing a guaranteed loss.
		// The acute envelope above still gates lethality on any pack present.
		const auto yield = playerBotSustainedHuntYield(replenishment, region.viability, cycleSeconds);
		const double throughput = yield.spawnExperiencePerMinute > 0 && yield.clearExperiencePerMinute > 0 ?
		    std::min(1.0, yield.clearExperiencePerMinute / yield.spawnExperiencePerMinute) : 1;
		// Shared-block encounter costs are absolute: fully shielded isolated
		// attacks may still cost health in a pack. No zero-baseline ratio or
		// region-wide worst-crowd multiplier is needed.
		region.expectedDamagePerSecond = routineDamagePerSecond * throughput;
		region.combatFraction = std::min(1.0, playerBotSustainedCombatFraction(replenishment, recurringShares) * throughput);
		region.coinGoldPerMinute = yield.coinGoldPerMinute;
		// Small replenishing spawns can fund recovery without long-hunt throughput.
		if (region.supplyRecovery && region.coinGoldPerMinute > 0 && expectedCycleExperience > 0)
			region.sustainedEligible = true;
		region.spawnExperiencePerMinute = yield.spawnExperiencePerMinute;
		region.clearExperiencePerMinute = yield.clearExperiencePerMinute;
		region.experiencePerMinute = std::min(yield.spawnExperiencePerMinute, yield.clearExperiencePerMinute);
		region.supplyProfile = planningProfile.supply;
		region.healthPotionUnitPrice = planningProfile.healthPotionUnitPrice;
		region.supplyGlobalLearning = planningProfile.supplyGlobalLearning;
		region.supplyCapability = playerBotSupplyCapability(planningProfile);
		if (const auto found = planningProfile.recoveryLoadoutId ? performance.end() : performance.find(region.atlasVariantId);
		    found != performance.end() && found->second.atlasRevision == region.atlasRevision) {
			// Retain incompatible local evidence for an honest rejection reason;
			// reconciliation falls back to the independent global multiplier.
			region.supplyCalibration = found->second.supply;
		}
		region.destination = *std::min_element(region.patrolPoints.begin(), region.patrolPoints.end(),
			[&player](const Position& left, const Position& right) {
				const uint32_t leftDistance = Position::getDistanceX(player.getPosition(), left) +
				                              Position::getDistanceY(player.getPosition(), left);
				const uint32_t rightDistance = Position::getDistanceX(player.getPosition(), right) +
				                               Position::getDistanceY(player.getPosition(), right);
				return leftDistance < rightDistance;
			});
		if (topologyDistances) {
			uint32_t bestDistance = std::numeric_limits<uint32_t>::max();
			for (const Position& patrolPoint : region.patrolPoints) {
				const auto topologyDistance = PlayerBotTopology::instance().distanceTo(*topologyDistances, patrolPoint);
				if (!topologyDistance) continue;
				const uint32_t geometricDistance = Position::getDistanceX(player.getPosition(), patrolPoint) +
				                                   Position::getDistanceY(player.getPosition(), patrolPoint) +
				                                   Position::getDistanceZ(player.getPosition(), patrolPoint) * 20;
				const uint32_t distance = std::max(geometricDistance, *topologyDistance * topologySectorSize);
				if (distance < bestDistance) {
					bestDistance = distance;
					region.destination = patrolPoint;
				}
			}
			region.topologyReachable = bestDistance != std::numeric_limits<uint32_t>::max();
			if (region.topologyReachable) region.topologyTravelSteps = bestDistance;
		}
		uint32_t transportTravelSteps = std::numeric_limits<uint32_t>::max();
		if (!region.topologyReachable) {
			region.transportPlausible = false;
			for (const PlayerBotHuntTransportArrival& arrival : planningProfile.transportArrivals) {
				if (!arrival.topologyReachability) continue;
				for (const Position& patrolPoint : region.patrolPoints) {
					if (!PlayerBotTopology::instance().reachable(*arrival.topologyReachability, patrolPoint)) continue;
					if (arrival.returnReachability &&
					    !PlayerBotTopology::instance().reachable(*arrival.returnReachability, patrolPoint)) continue;
					const uint32_t localSteps = Position::getDistanceX(arrival.position, patrolPoint) +
					                            Position::getDistanceY(arrival.position, patrolPoint) +
					                            Position::getDistanceZ(arrival.position, patrolPoint) * 20;
					const uint32_t totalSteps = arrival.estimatedSteps > UINT32_MAX - localSteps ?
					    UINT32_MAX : arrival.estimatedSteps + localSteps;
					if (totalSteps >= transportTravelSteps) continue;
					transportTravelSteps = totalSteps;
					region.destination = patrolPoint;
					region.transportPlausible = true;
				}
			}
		}
		std::sort(profiles.begin(), profiles.end(), [](const auto& a, const auto& b) {
			return a.second.name < b.second.name;
		});
		region.monsters.reserve(profiles.size());
		for (auto& [mt, monsterProfile] : profiles) {
			(void)mt;
			region.monsters.push_back(std::move(monsterProfile));
		}
		const uint32_t geometricDistance = Position::getDistanceX(player.getPosition(), region.destination) +
		                                   Position::getDistanceY(player.getPosition(), region.destination) +
		                                   Position::getDistanceZ(player.getPosition(), region.destination) * 20;
		region.predictedFightSeconds = worstFightSeconds;
		region.currentHealth = planningProfile.currentHealth;
		region.maximumHealth = profile.maximumHealth;
		region.recovery = playerBotPredictRecovery(planningProfile, worstFightSeconds);
		region.rawThreatRatio = worstFightDamage / std::max<int32_t>(profile.maximumHealth, 1);
		region.threatRatio = std::max(0.0, worstFightDamage - region.recovery.totalMinimumHealing) /
		                     std::max<int32_t>(profile.maximumHealth, 1);
		region.challengeFrontier = planningProfile.challengeFrontier;
		region.challengeBandMinimum = 0;
		region.challengeBandMaximum = planningProfile.challengeFrontier + challengeHeadroom;
		region.inChallengeBand = region.threatRatio <= region.challengeBandMaximum;
		region.reconcileEncounterSafety(planningProfile.supply.reserve);
		withinPlanningScope = true;
		region.suitable = region.sustainedEligible && !region.predictedLethal &&
		    region.threatRatio <= region.challengeBandMaximum;
		if (excludedVariants.find(region.atlasVariantId) != excludedVariants.end()) {
			region.suitable = false;
			region.rejectionReason = "observed_danger_cooldown";
		} else if (region.predictedLethal) {
			region.rejectionReason = "predicted_lethal";
		} else if (!region.sustainedEligible) {
			region.rejectionReason = playerBotHuntViabilityRejection(region.viability);
		} else if (!region.suitable) {
			region.rejectionReason = "challenge_frontier";
		}
		const double experienceStage = g_config.getExperienceStage(player.getLevel());
		region.experiencePerMinute *= experienceStage;
		region.spawnExperiencePerMinute *= experienceStage;
		region.clearExperiencePerMinute *= experienceStage;
		region.staminaMinutes = staminaMinutes;
		const PlayerBotHuntCorrection correction = planningProfile.recoveryLoadoutId ? PlayerBotHuntCorrection{} :
		    playerBotHuntCorrectionForVariant(region.atlasVariantId, region.atlasRevision, performance);
		region.observedExperiencePerMinute = correction.observedExperiencePerMinute;
		region.observedCoinGoldPerMinute = correction.observedCoinGoldPerMinute;
		region.observedCorrection = correction.correction;
		region.calibrationSampleCount = correction.sampleCount;
		region.calibrationSource = correction.source;
		if (!region.topologyReachable && !region.transportPlausible) {
			region.suitable = false;
			region.rejectionReason = "transport_requirements_unavailable";
		}
		const uint32_t estimatedTravelSteps = region.topologyReachable ? region.topologyTravelSteps :
		    region.transportPlausible ? transportTravelSteps : geometricDistance;
		region.estimatedTravelSeconds = playerBotHuntCoarseTravelSeconds(estimatedTravelSteps, static_cast<const Creature&>(player).getStepSpeed());
		region.maximumHuntSeconds = region.availableHuntSeconds = huntDurationSeconds;
		region.staminaExperienceMultiplier = projectedStaminaExperienceMultiplier(player, region.availableHuntSeconds);
		region.projectedExperience = region.experiencePerMinute * region.observedCorrection *
		                             region.staminaExperienceMultiplier * region.availableHuntSeconds / 60.0;
		// Route validation only replaces travel time, so zero travel bounds every
		// validated score. The pruning in playerBotHuntCandidateCanBeatValidated
		// relies on this staying an upper bound.
		region.optimisticProjectedExperience = region.experiencePerMinute * region.observedCorrection *
		    projectedStaminaExperienceMultiplier(player, huntDurationSeconds) * huntDurationSeconds / 60.0;
		region.score = region.projectedExperience;
		// Coarse distance predicts time, not combat encounters. Keep that time
		// in economic scoring, but defer transit supply demand to live routes.
		region.fitSupplyWindow(planningProfile.supply.reserve, true);
		region.freezeEconomicKey();
		region.recoveryHealthPreparable = false;
		if (!region.recoverySustainable()) {
			region.recoveryHealthPreparable = region.suitable &&
			    region.healthPreparation(planningProfile.supply.reserve).has_value();
			region.suitable = false;
			region.rejectionReason = "recovery_hunt_not_sustainable";
		}
		// The multiplier at the first hunted second is the highest any shorter hunt
		// can average, so it bounds the XP rate at every fitting hunt length.
		if (region.suitable) region.optimisticFittingExperience = playerBotHuntOptimisticFittingExperience(region,
		    huntDurationSeconds, region.experiencePerMinute * region.observedCorrection *
		    projectedStaminaExperienceMultiplier(player, 1) / 60.0);
		region.reachable = withinPlanningScope;
		region.travelSteps = estimatedTravelSteps;
		return region;
	}
}

void PlayerBotHuntRegionAdapter::invalidateCache()
{
	huntAtlas = HuntAtlas{};
	++huntAtlasRevision;
}

PlayerBotHuntAtlasSummary PlayerBotHuntRegionAdapter::rebuildAtlas()
{
	uint64_t snapshotTimeUs = 0;
	uint64_t clusteringTimeUs = 0;
	buildHuntAtlas(snapshotTimeUs, clusteringTimeUs);
	return atlasSummary();
}

PlayerBotHuntAtlasSummary PlayerBotHuntRegionAdapter::atlasSummary()
{
	return {huntAtlasRevision, huntAtlas.topologyGeneration, huntAtlas.spawnGeneration, huntAtlas.buildTimeUs,
	        huntAtlas.spawns.size(), huntAtlas.pockets.size(), huntAtlas.siteCount, huntAtlas.variants.size()};
}

uint64_t PlayerBotHuntRegionAdapter::getCacheRevision()
{
	if (huntAtlas.initialized &&
	    (huntAtlas.spawnGeneration != g_game.map.spawns.getGeneration() ||
	     huntAtlas.lootRate != g_config.getNumber(ConfigManager::RATE_LOOT) ||
	     huntAtlas.topologyGeneration != PlayerBotTopology::instance().generation())) invalidateCache();
	return huntAtlasRevision;
}

PlayerBotHuntRegionScan PlayerBotHuntRegionAdapter::beginScan(
	Player& player, const PlayerBotTopologyDistances* topologyDistances)
{
	(void)player;
	(void)topologyDistances;
	PlayerBotHuntRegionScan scan;
	scan.cacheHit = huntAtlas.initialized && huntAtlas.lootRate == g_config.getNumber(ConfigManager::RATE_LOOT) &&
	                huntAtlas.spawnGeneration == g_game.map.spawns.getGeneration() &&
	                huntAtlas.topologyGeneration == PlayerBotTopology::instance().generation();
	if (!scan.cacheHit) buildHuntAtlas(scan.snapshotTimeUs, scan.clusteringTimeUs);
	scan.revision = huntAtlasRevision;
	for (size_t index = 0; index < huntAtlas.variants.size(); ++index) {
		scan.candidateIndices.push_back(index);
	}
	scan.candidateCount = scan.candidateIndices.size();
	return scan;
}

PlayerBotHuntRegionScore PlayerBotHuntRegionAdapter::score(Player& player, const PlayerBotHuntPlanningProfile& profile,
	uint64_t revision, size_t candidateIndex, const std::set<uint64_t>& excludedVariants,
	const std::map<uint64_t, PlayerBotHuntRegionPerformance>& performance, uint32_t huntDurationSeconds,
	const PlayerBotTopologyDistances* topologyDistances)
{
	PlayerBotHuntRegionScore observation;
	if (revision != getCacheRevision() || candidateIndex >= huntAtlas.variants.size()) return observation;
	observation.region = scoreRegion(player, profile, candidateIndex, excludedVariants, performance,
	                               huntDurationSeconds, topologyDistances, observation.withinPlanningScope);
	observation.valid = true;
	observation.candidateFactsAvailable = !observation.region.monsters.empty();
	return observation;
}

PlayerBotHuntPlanningProfile PlayerBotHuntRegionAdapter::planningProfile(const Player& player,
	const PlayerBotCombatProfile& combat, double challengeFrontier)
{
	PlayerBotHuntPlanningProfile profile;
	profile.combat = combat;
	profile.currentHealth = player.getHealth();
	profile.mana = player.getMana();
	profile.magicLevel = player.getMagicLevel();
	profile.potionCount = static_cast<const Cylinder&>(player).getItemTypeCount(
	    playerbot::recoveryPotionItemId(player.getVocationId()));
	profile.potionMinimumHealing = playerbot::recoveryPotionMinimumHealing(player.getVocationId());
	profile.challengeFrontier = challengeFrontier;
	profile.supply.potions = profile.potionCount;
	profile.supply.potionHealing = profile.potionMinimumHealing;
	profile.supply.mana = profile.mana;
	for (const PlayerBotSupplyStock& stock : playerbot::PlayerBotInventoryPolicy::additionalSupplyStocks(player)) {
		profile.supply.kinds.push_back({stock.rule.kind, stock.rule.itemId, stock.count, stock.rule.returnThreshold, {}});
	}
	for (uint8_t slot = CONST_SLOT_FIRST; slot <= CONST_SLOT_LAST; ++slot) {
		if (slot == CONST_SLOT_BACKPACK) continue;
		if (const Item* item = player.getInventoryItem(static_cast<slots_t>(slot))) {
			profile.equipmentItemIds[slot] = item->getID();
		}
	}
	profile.supply.maximumMana = player.getMaxMana();
	auto interval = [](int64_t ticks) {
		// Conditions execute on creature ticks, resetting their counter on gain.
		return ticks > 0 ? std::ceil(static_cast<double>(ticks) / EVENT_CREATURE_THINK_INTERVAL) *
		    EVENT_CREATURE_THINK_INTERVAL / 1000.0 : 0;
	};
	Condition* food = player.getCondition(CONDITION_REGENERATION, CONDITIONID_DEFAULT);
	profile.foodAvailable = food || playerbot::PlayerBotInventoryPolicy::foodInventory(player).count > 0;
	if (food) {
		profile.supply.regenerationSeconds = food->getTicks() == -1 ?
		    std::numeric_limits<double>::max() : std::max(0, food->getTicks()) / 1000.0;
		profile.supply.healthGain = std::max(0, food->getParam(CONDITION_PARAM_HEALTHGAIN));
		profile.supply.healthInterval = interval(food->getParam(CONDITION_PARAM_HEALTHTICKS));
		profile.supply.manaGain = std::max(0, food->getParam(CONDITION_PARAM_MANAGAIN));
		profile.supply.manaInterval = interval(food->getParam(CONDITION_PARAM_MANATICKS));
	} else {
		const Vocation* vocation = player.getVocation();
		profile.supply.healthGain = vocation->getHealthGainAmount();
		profile.supply.healthInterval = interval(static_cast<int64_t>(vocation->getHealthGainTicks()) * 1000);
		profile.supply.manaGain = vocation->getManaGainAmount();
		profile.supply.manaInterval = interval(static_cast<int64_t>(vocation->getManaGainTicks()) * 1000);
	}
	InstantSpell* selected = nullptr;
	PlayerBotSpellEnvelope selectedEnvelope;
	PlayerBotHealingSpellValue selectedValue;
	for (const auto& descriptor : playerBotSpellDescriptors()) {
		if (descriptor.role != PlayerBotSpellRole::Healing) continue;
		InstantSpell* spell = g_spells ? g_spells->getInstantSpellByName(descriptor.name) : nullptr;
		if (!spell || spell->getWords() != descriptor.words || !spell->isLearnable() || !spell->isEnabled() ||
		    !spell->canCast(&player) || player.getLevel() < spell->getLevel() ||
		    player.getMagicLevel() < spell->getMagicLevel() || player.getSoul() < spell->getSoulCost() ||
		    (spell->isPremium() && !player.isPremium()) ||
		    (!spell->getVocMap().empty() && !spell->getVocMap().count(player.getVocationId()))) continue;
		const auto envelope = playerBotSpellEnvelope(player, descriptor);
		const PlayerBotHealingSpellValue value{descriptor.name, spell->getManaCost(&player),
		    (static_cast<double>(envelope.minimum) + envelope.maximum) / 2};
		if (playerBotHealingEfficiency(value) <= 0) continue;
		if (!selected || playerBotPreferHealingSpell(value, selectedValue)) {
			selected = spell;
			selectedEnvelope = envelope;
			selectedValue = value;
		}
	}
	if (!selected) return profile;
	// Legacy profile field names now describe the selected economical heal.
	profile.lightHealingLegal = true;
	profile.lightHealingManaCost = selectedValue.manaCost;
	profile.lightHealingCooldown = std::max(selected->getCooldown(), selected->getGroupCooldown());
	profile.lightHealingMinimum = selectedEnvelope.minimum;
	profile.supply.spellLegal = profile.lightHealingLegal;
	profile.supply.spellMana = profile.lightHealingManaCost;
	profile.supply.spellHealing = std::max(0, profile.lightHealingMinimum);
	profile.supply.spellInterval = std::max<uint32_t>(profile.lightHealingCooldown, 1) / 1000.0;
	return profile;
}

double PlayerBotHuntRegionAdapter::travelDanger(const PlayerBotCombatProfile& combat, const Position& position)
{
	const PlayerBotDangerSampleKey baseKey(0, Position(), combat);
	uint64_t rev = 0;
	std::shared_ptr<DangerProfileCache> cache;
	return travelDangerWithCache(combat, baseKey, rev, cache, position);
}

std::function<double(const Position&)> PlayerBotHuntRegionAdapter::travelDangerSampler(const PlayerBotCombatProfile& combat)
{
	const PlayerBotDangerSampleKey baseKey(0, Position(), combat);
	const uint64_t initialRevision = huntAtlas.initialized ? huntAtlasRevision : 0;
	auto initialCache = initialRevision != 0 ? sharedDangerProfileCache(initialRevision, baseKey) : nullptr;
	return [combat, baseKey, cachedRevision = initialRevision,
	        cache = std::move(initialCache)](const Position& position) mutable {
		return travelDangerWithCache(combat, baseKey, cachedRevision, cache, position);
	};
}

std::shared_ptr<PlayerBotCoarseDangerCache> PlayerBotHuntRegionAdapter::coarseDangerCache(
	const PlayerBotCombatProfile& combat, std::function<double(const Position&)> dynamicDanger)
{
	const PlayerBotDangerSampleKey baseKey(0, Position(), combat);
	const uint64_t initialRevision = huntAtlas.initialized ? huntAtlasRevision : 0;
	auto initialCache = initialRevision != 0 ? sharedDangerProfileCache(initialRevision, baseKey) : nullptr;
	return std::make_shared<CoarsePortalDangerAdapter>(
	    combat, baseKey, initialRevision, std::move(initialCache), std::move(dynamicDanger));
}

PlayerBotWorkerDangerSnapshot PlayerBotHuntRegionAdapter::workerDangerSnapshot(
	const PlayerBotCombatProfile& combat, std::shared_ptr<const PlayerBotTravelDangerField> dynamicField)
{
	PlayerBotWorkerDangerSnapshot snap;
	snap.maximumHealth = std::max<int32_t>(combat.maximumHealth, 1);
	snap.dynamicField = std::move(dynamicField);
	if (!huntAtlas.initialized || combat.maximumHealth <= 0 ||
	    huntAtlas.spawnGeneration != g_game.map.spawns.getGeneration() ||
	    huntAtlas.topologyGeneration != PlayerBotTopology::instance().generation()) {
		snap.enabled = false;
		return snap;
	}
	if (!cachedWorkerAtlasSnapshot || cachedWorkerAtlasSnapshot->revision != huntAtlasRevision) {
		auto built = std::make_shared<PlayerBotWorkerAtlasSnapshot>();
		built->revision = huntAtlasRevision;
		built->spawnGeneration = huntAtlas.spawnGeneration;
		built->topologyGeneration = huntAtlas.topologyGeneration;
		built->spawnPositions.reserve(huntAtlas.spawns.size());
		std::unordered_map<uint64_t, std::vector<uint32_t>> cells;
		cells.reserve(huntAtlas.activeSpawnNeighborhoods.size());
		size_t totalRefs = 0;
		for (size_t idx = 0; idx < huntAtlas.spawns.size(); ++idx) {
			const Position& pos = huntAtlas.spawns[idx].position;
			built->spawnPositions.push_back(pos);
			const int32_t minCx = std::max<int32_t>(0, static_cast<int32_t>(pos.x) - heatRadius) >> 3;
			const int32_t maxCx = (static_cast<int32_t>(pos.x) + heatRadius) >> 3;
			const int32_t minCy = std::max<int32_t>(0, static_cast<int32_t>(pos.y) - heatRadius) >> 3;
			const int32_t maxCy = (static_cast<int32_t>(pos.y) + heatRadius) >> 3;
			for (int32_t cx = minCx; cx <= maxCx; ++cx) {
				for (int32_t cy = minCy; cy <= maxCy; ++cy) {
					cells[spawnBucketKey(static_cast<uint16_t>(cx), static_cast<uint16_t>(cy), pos.z)].push_back(
					    static_cast<uint32_t>(idx));
					++totalRefs;
				}
			}
		}
		built->neighborhoodSpawns.reserve(totalRefs);
		size_t tableSize = 16;
		while (cells.size() * 10 >= tableSize * 6) tableSize *= 2;
		built->cellTable.assign(tableSize, {});
		const size_t mask = tableSize - 1;
		for (const auto& [cellKey, indices] : cells) {
			const uint32_t offset = static_cast<uint32_t>(built->neighborhoodSpawns.size());
			const uint32_t count = static_cast<uint32_t>(indices.size());
			built->neighborhoodSpawns.insert(built->neighborhoodSpawns.end(), indices.begin(), indices.end());
			size_t slot = PlayerBotRouteChanges::mixTile(cellKey) & mask;
			while (built->cellTable[slot].key != std::numeric_limits<uint64_t>::max()) {
				slot = (slot + 1) & mask;
			}
			built->cellTable[slot] = {cellKey, offset, count};
		}
		cachedWorkerAtlasSnapshot = std::move(built);
	}
	const PlayerBotDangerSampleKey baseKey(0, Position(), combat);
	auto cache = sharedDangerProfileCache(huntAtlasRevision, baseKey);
	snap.enabled = true;
	snap.profileId = cache->id();
	snap.atlas = cachedWorkerAtlasSnapshot;
	snap.spawnDamages = cache->sharedSpawnDamages(huntAtlasRevision, combat);
	return snap;
}

double PlayerBotWorkerDangerSnapshot::staticDangerAt(
	const PlayerBotNavSnapshot& nav, const Position& position,
	PlayerBotRouteChanges::TileSet* watched) const
{
	if (!enabled || !atlas || !spawnDamages) return 0.0;
	const auto* cell = atlas->findNeighborhood(
	    spawnBucketKey(static_cast<uint16_t>(position.x >> 3), static_cast<uint16_t>(position.y >> 3), position.z));
	if (!cell) return 0.0;

	struct TopAttacker {
		uint32_t spawnIndex = 0;
		double reach = 0.0;
		double total = 0.0;
	};
	std::array<TopAttacker, maximumModeledAttackers> top{};
	size_t topCount = 0;
	const auto& positions = atlas->spawnPositions;
	const auto& damages = *spawnDamages;
	const uint32_t* spawns = atlas->neighborhoodSpawns.data() + cell->offset;
	const uint32_t count = cell->count;
	for (uint32_t i = 0; i < count; ++i) {
		const uint32_t spawnIndex = spawns[i];
		const Position& spawnPos = positions[spawnIndex];
		const uint32_t distance = std::max(Position::getDistanceX(position, spawnPos),
		                                   Position::getDistanceY(position, spawnPos));
		if (distance > heatRadius) continue;
		const PlayerBotDamageRates& base = damages[spawnIndex];
		const double baseTotal = base.conditions.empty() ? base.direct : base.unshieldedTotal();
		if (baseTotal <= 0.0) continue;
		constexpr uint8_t fullExposureRadius = 3;
		const double reach = distance <= fullExposureRadius ? 1.0 :
		    static_cast<double>(heatRadius + 1 - distance) / (heatRadius + 1);
		const double scaledTotal = baseTotal * reach;
		// Prune before LOS raycast: a spawn that cannot beat the weakest of the
		// top-N unobstructed attackers cannot change the result unless one of
		// those top-N attackers' LOS changes (which is already watched).
		if (scaledTotal <= top.back().total) continue;
		if (!nav.isSightClearSameFloor(spawnPos, position, watched)) continue;
		TopAttacker cand{spawnIndex, reach, scaledTotal};
		if (topCount < maximumModeledAttackers) ++topCount;
		for (size_t s = 0; s < maximumModeledAttackers; ++s) {
			if (cand.total <= top[s].total) continue;
			std::swap(top[s], cand);
		}
	}
	if (topCount == 0) return 0.0;
	bool hasConditions = false;
	for (size_t s = 0; s < topCount; ++s) {
		if (!damages[top[s].spawnIndex].conditions.empty()) {
			hasConditions = true;
			break;
		}
	}
	if (!hasConditions) {
		double direct = 0.0, shieldSavings = 0.0, blockableAps = 0.0, blockableSources = 0.0;
		for (size_t s = 0; s < topCount; ++s) {
			const PlayerBotDamageRates& base = damages[top[s].spawnIndex];
			const double r = top[s].reach;
			direct += base.direct * r;
			shieldSavings += base.shieldSavings * r;
			blockableAps += base.blockableAttacksPerSecond * r;
			blockableSources += base.blockableSources * r;
		}
		const double shieldShare = std::min(blockableAps > 1.0 ? 1.0 / blockableAps : 1.0,
		    blockableSources > 2.0 ? 2.0 / blockableSources : 1.0);
		return std::max(0.0, direct - shieldSavings * shieldShare) / maximumHealth;
	}
	PlayerBotDamageRates combined;
	for (size_t s = 0; s < topCount; ++s) {
		combined.merge(damages[top[s].spawnIndex], top[s].reach);
	}
	return combined.total() / maximumHealth;
}

double PlayerBotWorkerDangerSnapshot::transientDangerAt(const Position& position) const
{
	return (dynamicField && !dynamicField->empty()) ? dynamicField->dangerAt(position) : 0.0;
}

double PlayerBotWorkerDangerSnapshot::totalDangerAt(
	const PlayerBotNavSnapshot& nav, const Position& position,
	PlayerBotRouteChanges::TileSet* watched) const
{
	const double s = staticDangerAt(nav, position, watched);
	if (dynamicField && !dynamicField->empty()) {
		return std::max(s, dynamicField->dangerAt(position));
	}
	return s;
}

PlayerBotDamageRates PlayerBotHuntRegionAdapter::damageRates(const PlayerBotCombatProfile& combat,
    const std::string& monsterName)
{
	const MonsterType* monsterType = g_monsters.getMonsterType(monsterName, false);
	return monsterType ? monsterDamageRates(*monsterType, combat) : PlayerBotDamageRates{};
}

PlayerBotFightEstimate PlayerBotHuntRegionAdapter::fightEstimate(
	const PlayerBotCombatProfile& combat, const std::string& monsterName, int32_t remainingHealth)
{
	const MonsterType* monsterType = g_monsters.getMonsterType(monsterName, false);
	if (!monsterType) return {};
	const double outgoing = expectedPlayerDamagePerSecond(combat, *monsterType);
	return {expectedMonsterDamagePerSecond(*monsterType, combat), outgoing > 0 ?
	    std::max<int32_t>(remainingHealth, 1) / outgoing : std::numeric_limits<double>::infinity()};
}

PlayerBotHuntCorridorDanger PlayerBotHuntRegionAdapter::corridorDanger(const PlayerBotCombatProfile& combat,
	const std::deque<PlayerBotNavigationStep>& steps, const Position& destinationCenter, uint32_t stepDurationMs)
{
	PlayerBotHuntCorridorDanger result;
	if (!huntAtlas.initialized || steps.empty() || combat.maximumHealth <= 0) return result;
	result.available = true;
	double expectedDamage = 0;
	std::set<size_t> corridorSpawns;
	for (const PlayerBotNavigationStep& step : steps) {
		const Position& position = step.expectedPosition;
		if (position.z == destinationCenter.z &&
		    Position::getDistanceX(position, destinationCenter) <= maximumRegionRadius &&
		    Position::getDistanceY(position, destinationCenter) <= maximumRegionRadius) continue;
		++result.sampledPositions;
		std::set<size_t> nearbySpawns;
		const int32_t bucketX = position.x / spawnBucketSize;
		const int32_t bucketY = position.y / spawnBucketSize;
		for (int32_t x = bucketX - 1; x <= bucketX + 1; ++x) {
			for (int32_t y = bucketY - 1; y <= bucketY + 1; ++y) {
				if (x < 0 || y < 0) continue;
				auto bucket = huntAtlas.spawnBuckets.find(spawnBucketKey(static_cast<uint16_t>(x), static_cast<uint16_t>(y), position.z));
				if (bucket == huntAtlas.spawnBuckets.end()) continue;
				for (size_t spawnIndex : bucket->second) {
					const Position& spawnPosition = huntAtlas.spawns[spawnIndex].position;
					if (Position::getDistanceX(position, spawnPosition) <= heatRadius &&
					    Position::getDistanceY(position, spawnPosition) <= heatRadius) nearbySpawns.insert(spawnIndex);
				}
			}
		}
		std::vector<double> attackers;
		for (size_t spawnIndex : nearbySpawns) {
			corridorSpawns.insert(spawnIndex);
			const auto& monsters = huntAtlas.spawns[spawnIndex].monsters;
			if (monsters.empty()) continue;
			double spawnDamagePerSecond = 0;
			if (monsters.size() == 1) {
				spawnDamagePerSecond = expectedMonsterDamagePerSecond(*monsters.front().first, combat);
			} else {
				double noSelectionProbability = 1;
				for (const auto& [monster, chance] : monsters) {
					const double selectionProbability = noSelectionProbability * std::min(chance / 100.0, 1.0);
					spawnDamagePerSecond += selectionProbability * expectedMonsterDamagePerSecond(*monster, combat);
					noSelectionProbability -= selectionProbability;
				}
				// Spawn::spawnMonster falls back to the first entry when every chance roll fails.
				spawnDamagePerSecond += noSelectionProbability * expectedMonsterDamagePerSecond(*monsters.front().first, combat);
			}
			attackers.push_back(spawnDamagePerSecond);
		}
		std::sort(attackers.begin(), attackers.end(), std::greater<double>());
		if (attackers.size() > maximumModeledAttackers) attackers.resize(maximumModeledAttackers);
		expectedDamage += std::accumulate(attackers.begin(), attackers.end(), 0.0) * stepDurationMs / 1000.0;
	}
	result.nearbySpawnBlocks = static_cast<uint32_t>(corridorSpawns.size());
	result.dangerRatio = expectedDamage / combat.maximumHealth;
	return result;
}

} // namespace playerbot
