#ifndef FS_PLAYERBOTDANGERSAMPLEKEY_H
#define FS_PLAYERBOTDANGERSAMPLEKEY_H

#include "playerbot/combat/combat_profile.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <functional>
#include <iosfwd>

#include "position.h"

namespace playerbot {

// Include the entire combat profile: two bots may share a sample only when
// their modeled damage and health inputs are identical. Float bits, rather
// than float equality, preserve the exact attack factor (including signed 0).
struct PlayerBotDangerSampleKey {
	uint64_t atlasRevision;
	Position position;
	std::array<uint32_t, 19> combat;
	size_t combatHash;

	PlayerBotDangerSampleKey(uint64_t revision, Position tile, const PlayerBotCombatProfile& profile)
	    : atlasRevision(revision), position(tile), combat{profile.level, static_cast<uint32_t>(profile.maximumHealth),
	      static_cast<uint32_t>(profile.armor), static_cast<uint32_t>(profile.defense),
	      static_cast<uint32_t>(profile.attack), static_cast<uint32_t>(profile.attackSkill), factorBits(profile.attackFactor),
	      static_cast<uint32_t>(profile.hitChance), profile.blockedByShield, profile.attackRange,
	      static_cast<uint32_t>(profile.sustainedDefense), profile.attackIntervalMs,
	      static_cast<uint32_t>(multiplierBits(profile.damageMultiplier)),
	      static_cast<uint32_t>(multiplierBits(profile.damageMultiplier) >> 32),
	      static_cast<uint32_t>(profile.magicWeapon), static_cast<uint32_t>(profile.magicMinDamage),
	      static_cast<uint32_t>(profile.magicMaxDamage), profile.magicManaCost, profile.magicCombatType},
	      combatHash(hashCombat(combat)) {}

	PlayerBotDangerSampleKey withTile(uint64_t revision, Position tile) const {
		PlayerBotDangerSampleKey copy = *this;
		copy.atlasRevision = revision;
		copy.position = tile;
		return copy;
	}

	bool operator==(const PlayerBotDangerSampleKey& other) const {
		return atlasRevision == other.atlasRevision && position == other.position &&
		       combatHash == other.combatHash && combat == other.combat;
	}

private:
	static size_t hashCombat(const std::array<uint32_t, 19>& fields) {
		size_t hash = 0;
		for (uint32_t field : fields) {
			hash ^= std::hash<uint32_t>{}(field) + size_t{0x9e3779b9} + (hash << 6) + (hash >> 2);
		}
		return hash;
	}
	static uint64_t multiplierBits(double value) {
		static_assert(sizeof(double) == sizeof(uint64_t));
		uint64_t bits;
		std::memcpy(&bits, &value, sizeof(bits));
		return bits;
	}
	static uint32_t factorBits(float factor) {
		static_assert(sizeof(float) == sizeof(uint32_t));
		uint32_t bits;
		std::memcpy(&bits, &factor, sizeof(bits));
		return bits;
	}
};

struct PlayerBotDangerSampleKeyHash {
	size_t operator()(const PlayerBotDangerSampleKey& key) const {
		uint64_t mixed = (uint64_t(key.position.z) << 32) | (uint64_t(key.position.x) << 16) | key.position.y;
		mixed ^= key.atlasRevision * 0x9e3779b97f4a7c15ULL;
		mixed ^= mixed >> 30;
		mixed *= 0xbf58476d1ce4e5b9ULL;
		mixed ^= mixed >> 27;
		return key.combatHash ^ static_cast<size_t>(mixed);
	}
};

} // namespace playerbot

#endif
