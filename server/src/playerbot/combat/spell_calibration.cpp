/**
 * The Forgotten Server - a free and open-source MMORPG server emulator
 * Copyright (C) 2019 Mark Samman
 */

#include "otpch.h"

#include "playerbot/combat/spell_calibration.h"

#include "player.h"

#include <algorithm>
#include <array>

namespace playerbot {

namespace {
	constexpr uint16_t maximumCalibrationSamples = 64;
	constexpr size_t maximumCalibrationProfiles = 12;
	constexpr int32_t maximumObservedValue = 60000;
	constexpr uint16_t confidenceSamples = 8;

	constexpr PlayerBotHealingFormula strikeFormula{1.4, 2.2, 8, 14};

	constexpr std::array<PlayerBotSpellDescriptor, 13> descriptors = {{
		{"Light Healing", "exura", PlayerBotSpellRole::Healing, false, 0, PlayerBotTrainingEffect::None, false,
		 PlayerBotHealingFormula{1.4, 1.8, 8, 11}},
		{"Intense Healing", "exura gran", PlayerBotSpellRole::Healing, false, 0, PlayerBotTrainingEffect::None, false,
		 PlayerBotHealingFormula{3.2, 5.4, 20, 40}},
		{"Ultimate Healing", "exura vita", PlayerBotSpellRole::Healing, false, 0, PlayerBotTrainingEffect::None, false,
		 PlayerBotHealingFormula{6.8, 12.9, 42, 90}},
		{"Haste", "utani hur", PlayerBotSpellRole::Support, true, 30, PlayerBotTrainingEffect::Haste, false},
		{"Great Light", "utevo gran lux", PlayerBotSpellRole::Support, true, 20, PlayerBotTrainingEffect::Light, true},
		{"Light", "utevo lux", PlayerBotSpellRole::Support, true, 10, PlayerBotTrainingEffect::Light, true},
		{"Berserk", "exori", PlayerBotSpellRole::MeleeOffense},
		{"Whirlwind Throw", "exori hur", PlayerBotSpellRole::RangedOffense},
		{"Energy Strike", "exori vis", PlayerBotSpellRole::RangedOffense, false, 0, PlayerBotTrainingEffect::None, false,
		 std::nullopt, strikeFormula, 1u << 1},
		{"Terra Strike", "exori tera", PlayerBotSpellRole::RangedOffense, false, 0, PlayerBotTrainingEffect::None, false,
		 std::nullopt, strikeFormula, 1u << 2},
		{"Flame Strike", "exori flam", PlayerBotSpellRole::RangedOffense, false, 0, PlayerBotTrainingEffect::None, false,
		 std::nullopt, strikeFormula, 1u << 3},
		{"Ice Strike", "exori frigo", PlayerBotSpellRole::RangedOffense, false, 0, PlayerBotTrainingEffect::None, false,
		 std::nullopt, strikeFormula, 1u << 9},
		{"Death Strike", "exori mort", PlayerBotSpellRole::RangedOffense, false, 0, PlayerBotTrainingEffect::None, false,
		 std::nullopt, strikeFormula, 1u << 11},
	}};

	std::string profileKey(const std::string& spell, const std::string& targetClass)
	{
		return spell + '\n' + targetClass;
	}

	bool ambiguous(PlayerBotSpellEvidence evidence)
	{
		return evidence != PlayerBotSpellEvidence::Accepted && evidence != PlayerBotSpellEvidence::CastNotVerified &&
		       evidence != PlayerBotSpellEvidence::Ineffective;
	}
}

const PlayerBotSpellDescriptor* playerBotSpellDescriptor(const char* name)
{
	if (!name || !name[0]) return nullptr;
	switch (name[0]) {
		case 'L':
			if (std::strcmp(name, descriptors[0].name) == 0) return &descriptors[0]; // Light Healing
			if (std::strcmp(name, descriptors[5].name) == 0) return &descriptors[5]; // Light
			return nullptr;
		case 'I':
			if (std::strcmp(name, descriptors[1].name) == 0) return &descriptors[1]; // Intense Healing
			if (std::strcmp(name, descriptors[11].name) == 0) return &descriptors[11]; // Ice Strike
			return nullptr;
		case 'U': return std::strcmp(name, descriptors[2].name) == 0 ? &descriptors[2] : nullptr; // Ultimate Healing
		case 'H': return std::strcmp(name, descriptors[3].name) == 0 ? &descriptors[3] : nullptr; // Haste
		case 'G': return std::strcmp(name, descriptors[4].name) == 0 ? &descriptors[4] : nullptr; // Great Light
		case 'B': return std::strcmp(name, descriptors[6].name) == 0 ? &descriptors[6] : nullptr; // Berserk
		case 'W': return std::strcmp(name, descriptors[7].name) == 0 ? &descriptors[7] : nullptr; // Whirlwind Throw
		case 'E': return std::strcmp(name, descriptors[8].name) == 0 ? &descriptors[8] : nullptr; // Energy Strike
		case 'T': return std::strcmp(name, descriptors[9].name) == 0 ? &descriptors[9] : nullptr; // Terra Strike
		case 'F': return std::strcmp(name, descriptors[10].name) == 0 ? &descriptors[10] : nullptr; // Flame Strike
		case 'D': return std::strcmp(name, descriptors[12].name) == 0 ? &descriptors[12] : nullptr; // Death Strike
		default: return nullptr;
	}
}

const std::array<PlayerBotSpellDescriptor, 13>& playerBotSpellDescriptors()
{
	return descriptors;
}

std::optional<uint8_t> playerBotSpellLearningPriority(const char* name)
{
	const PlayerBotSpellDescriptor* descriptor = playerBotSpellDescriptor(name);
	if (!descriptor) return std::nullopt;
	switch (descriptor->role) {
		case PlayerBotSpellRole::Healing: return 0;
		case PlayerBotSpellRole::MeleeOffense:
		case PlayerBotSpellRole::RangedOffense: return 1;
		case PlayerBotSpellRole::Support: return 2;
	}
	return std::nullopt;
}

const char* playerBotSpellRoleName(PlayerBotSpellRole role)
{
	switch (role) {
		case PlayerBotSpellRole::Healing: return "healing";
		case PlayerBotSpellRole::Support: return "support";
		case PlayerBotSpellRole::MeleeOffense: return "melee_offense";
		case PlayerBotSpellRole::RangedOffense: return "ranged_offense";
	}
	return "unsupported";
}

PlayerBotSpellEnvelope playerBotHealingEnvelope(uint32_t level, uint32_t magicLevel, const PlayerBotHealingFormula& formula)
{
	return {static_cast<int32_t>(std::floor(level / 5.0 + magicLevel * formula.minimumMagicFactor + formula.minimumBase)),
	        static_cast<int32_t>(std::floor(level / 5.0 + magicLevel * formula.maximumMagicFactor + formula.maximumBase)), 0};
}

PlayerBotSpellEnvelope playerBotSpellEnvelope(const Player& player, const PlayerBotSpellDescriptor& descriptor)
{
	// These mirror the audited Lua callbacks. The engine does not expose callback bounds.
	const double level = player.getLevel();
	if (descriptor.role == PlayerBotSpellRole::Healing) {
		if (!descriptor.healingFormula) return {};
		return playerBotHealingEnvelope(player.getLevel(), player.getMagicLevel(), *descriptor.healingFormula);
	}
	if (descriptor.role == PlayerBotSpellRole::Support) {
		return {33000, 33000, 33000};
	}
	if (descriptor.magicOffenseFormula) {
		return playerBotHealingEnvelope(player.getLevel(), player.getMagicLevel(), *descriptor.magicOffenseFormula);
	}
	const Item* weapon = player.getWeapon(true);
	const double skill = weapon ? player.getWeaponSkill(weapon) : player.getSkillLevel(SKILL_FIST);
	const double attack = weapon ? weapon->getAttack() : 7;
	if (descriptor.role == PlayerBotSpellRole::MeleeOffense) {
		return {static_cast<int32_t>(std::floor(level / 5 + skill * attack * 0.03 + 7)),
		        static_cast<int32_t>(std::floor(level / 5 + skill * attack * 0.05 + 11)), 0};
	}
	return {static_cast<int32_t>(std::floor(level / 5 + skill * attack * 0.01 + 1)),
	        static_cast<int32_t>(std::floor(level / 5 + skill * attack * 0.03 + 6)), 0};
}

PlayerBotSpellEvidence playerBotClassifySpellObservation(PlayerBotSpellRole role, const PlayerBotSpellObservation& observation,
	                                                       int32_t missingHealth, const PlayerBotSpellEnvelope& envelope)
{
	if (!observation.manaSpent) return PlayerBotSpellEvidence::CastNotVerified;
	if (role == PlayerBotSpellRole::Healing) {
		if (observation.concurrentDamage) return PlayerBotSpellEvidence::ConcurrentDamage;
		if (observation.otherRecovery) return PlayerBotSpellEvidence::OtherRecovery;
		if (missingHealth < envelope.maximum) return PlayerBotSpellEvidence::CensoredOverheal;
		return observation.value > 0 ? PlayerBotSpellEvidence::Accepted : PlayerBotSpellEvidence::Ineffective;
	}
	if (role == PlayerBotSpellRole::Support) {
		return observation.value > 0 ? PlayerBotSpellEvidence::Accepted : PlayerBotSpellEvidence::PreexistingOrReplacedCondition;
	}
	if (observation.multiTarget) return PlayerBotSpellEvidence::MultiTarget;
	if (!observation.targetStable) return PlayerBotSpellEvidence::TargetLost;
	if (observation.otherAttacker) return PlayerBotSpellEvidence::OtherAttacker;
	if (observation.meleeOrOtherBotDamage) return PlayerBotSpellEvidence::MeleeOrOtherBotDamage;
	return observation.value > 0 ? PlayerBotSpellEvidence::Accepted : PlayerBotSpellEvidence::Ineffective;
}

const char* playerBotSpellEvidenceName(PlayerBotSpellEvidence evidence)
{
	switch (evidence) {
		case PlayerBotSpellEvidence::Accepted: return "accepted";
		case PlayerBotSpellEvidence::CensoredOverheal: return "censored_overheal";
		case PlayerBotSpellEvidence::ConcurrentDamage: return "concurrent_damage";
		case PlayerBotSpellEvidence::OtherRecovery: return "other_recovery";
		case PlayerBotSpellEvidence::TargetLost: return "target_lost";
		case PlayerBotSpellEvidence::TargetClassChanged: return "target_class_changed";
		case PlayerBotSpellEvidence::OtherAttacker: return "other_attacker";
		case PlayerBotSpellEvidence::MeleeOrOtherBotDamage: return "melee_or_other_bot_damage";
		case PlayerBotSpellEvidence::MultiTarget: return "multi_target";
		case PlayerBotSpellEvidence::CastNotVerified: return "cast_not_verified";
		case PlayerBotSpellEvidence::Ineffective: return "ineffective";
		case PlayerBotSpellEvidence::PreexistingOrReplacedCondition: return "preexisting_or_replaced_condition";
	}
	return "unknown";
}

const PlayerBotSpellProfile& PlayerBotSpellCalibration::observe(const std::string& spell, const std::string& targetClass,
	                                                              const PlayerBotSpellEnvelope& envelope,
	                                                              PlayerBotSpellEvidence evidence, int32_t value)
{
	const std::string key = profileKey(spell, targetClass);
	auto it = profiles.find(key);
	if (it == profiles.end()) {
		if (profiles.size() >= maximumCalibrationProfiles) {
			auto evicted = std::min_element(profiles.begin(), profiles.end(), [](const auto& left, const auto& right) {
				return left.second.lastObserved == right.second.lastObserved ? left.first < right.first :
				       left.second.lastObserved < right.second.lastObserved;
			});
			evictedProfile = evicted->first;
			profiles.erase(evicted);
		}
		it = profiles.emplace(key, PlayerBotSpellProfile{}).first;
	}
	PlayerBotSpellProfile& profile = it->second;
	// Samples are absolute effect values, so level, skill, or equipment growth
	// invalidates them before either ranking or the sample cap can reuse them.
	if (!profile.matchesEnvelope(envelope)) {
		profile = {};
		profile.envelope = envelope;
	}
	if (observationSequence == std::numeric_limits<uint32_t>::max()) {
		for (auto& entry : profiles) entry.second.lastObserved = 0;
		observationSequence = 0;
	}
	profile.lastObserved = ++observationSequence;
	if (evidence == PlayerBotSpellEvidence::Accepted) {
		if (profile.accepted >= maximumCalibrationSamples) return profile;
		++profile.accepted;
		const int32_t bounded = std::clamp(value, 0, maximumObservedValue);
		if (profile.accepted == 1) profile.minimum = profile.maximum = bounded;
		else {
			profile.minimum = std::min(profile.minimum, bounded);
			profile.maximum = std::max(profile.maximum, bounded);
		}
		profile.conservative = profile.minimum;
		profile.total = std::min<double>(maximumCalibrationSamples * maximumObservedValue, profile.total + bounded);
		const double sampleMean = profile.total / profile.accepted;
		profile.confidence = std::min(1.0, static_cast<double>(profile.accepted) / confidenceSamples);
		const double baseline = (envelope.minimum + envelope.maximum) / 2.0;
		profile.ranking = baseline + (sampleMean - baseline) * profile.confidence;
	} else if (ambiguous(evidence)) {
		if (profile.ambiguous < maximumCalibrationSamples) ++profile.ambiguous;
	} else if (profile.rejected < maximumCalibrationSamples) {
		++profile.rejected;
	}
	return profile;
}

const PlayerBotSpellProfile* PlayerBotSpellCalibration::find(const std::string& spell, const std::string& targetClass,
	                                                          const PlayerBotSpellEnvelope& envelope) const
{
	auto it = profiles.find(profileKey(spell, targetClass));
	return it == profiles.end() || !it->second.matchesEnvelope(envelope) ? nullptr : &it->second;
}

double PlayerBotSpellCalibration::ranking(const std::string& spell, const std::string& targetClass,
	                                        const PlayerBotSpellEnvelope& envelope) const
{
	const PlayerBotSpellProfile* profile = find(spell, targetClass, envelope);
	return profile && profile->confidence > 0 ? profile->ranking : (envelope.minimum + envelope.maximum) / 2.0;
}

size_t PlayerBotSpellCalibration::size() const
{
	return profiles.size();
}

void PlayerBotSpellCalibration::clear()
{
	profiles.clear();
	observationSequence = 0;
	evictedProfile.reset();
}

std::optional<std::string> PlayerBotSpellCalibration::takeEvictedProfile()
{
	std::optional<std::string> result = std::move(evictedProfile);
	evictedProfile.reset();
	return result;
}

} // namespace playerbot
