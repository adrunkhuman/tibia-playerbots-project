/** Immutable combat values shared by hunt and equipment decisions. */
#ifndef FS_PLAYERBOTCOMBATPROFILE_H
#define FS_PLAYERBOTCOMBATPROFILE_H

#include <cstdint>

namespace playerbot {

struct PlayerBotCombatProfile {
	uint32_t level = 0;
	int32_t maximumHealth = 0;
	int32_t armor = 0;
	int32_t defense = 0;
	int32_t attack = 0;
	int32_t attackSkill = 0;
	float attackFactor = 1.0f;
	// Percent of attacks that land. Melee always connects; distance attacks
	// roll the fired item's hit chance first.
	int32_t hitChance = 100;
	// Distance attacks bypass the target's shield defense; only armor applies.
	bool blockedByShield = true;
	uint8_t attackRange = 1;
	// Expected fighting state, not the brief idle defense boost between attacks.
	int32_t sustainedDefense = -1;
	uint32_t attackIntervalMs = 2000;
	double damageMultiplier = 1;
	// Fixed-range elemental wand/rod weapon metadata; zero/false for physical weapons.
	bool magicWeapon = false;
	int32_t magicMinDamage = 0;
	int32_t magicMaxDamage = 0;
	uint32_t magicManaCost = 0;
	// CombatType_t bitmask; stored as uint32_t to keep this header standalone.
	uint32_t magicCombatType = 0;
};

} // namespace playerbot

#endif
