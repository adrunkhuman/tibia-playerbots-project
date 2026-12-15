/**
 * Per-bot survival policy. The controller supplies authoritative snapshots and
 * executes the returned engine command; this class owns recovery and spell policy.
 */
#ifndef FS_PLAYERBOTSURVIVALRUNTIME_H
#define FS_PLAYERBOTSURVIVALRUNTIME_H

#include "gameclock.h"
#include "playerbot/economy/recovery_session.h"
#include "playerbot/economy/preparation.h"
#include "playerbot/combat/spell_runtime.h"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace playerbot {

struct PlayerBotSurvivalTargetObservation {
	uint32_t id = 0;
	int32_t health = 0;
	std::string targetClass = "self";
	bool valid = false;
	bool adjacent = true;
};

struct PlayerBotSurvivalSpellObservation {
	std::string name;
	bool metadataMatches = false;
	bool learned = false;
	bool targetReachable = false;
	bool magicTrainingEligible = false;
	bool vocationAllowed = false;
	bool requirementsMet = false;
	uint32_t level = 0;
	uint32_t manaCost = 0;
	PlayerBotSpellEnvelope envelope;
	bool targetEffective = true;
	int32_t targetElementMod = 0;
};

struct PlayerBotSurvivalSnapshot {
	int32_t health = 0;
	int32_t healthMaximum = 0;
	uint32_t mana = 0;
	uint32_t manaMaximum = 0;
	uint64_t manaSpent = 0;
	uint32_t level = 0;
	uint32_t magicLevel = 0;
	uint16_t potionItemId = 0;
	uint32_t potionCount = 0;
	uint16_t manaPotionItemId = 0;
	uint32_t manaPotionCount = 0;
	uint32_t foodCount = 0;
	uint32_t foodInventoryCount = 0;
	uint32_t pendingFoodCount = 0;
	uint16_t foodItemId = 0;
	uint16_t foodClientId = 0;
	int32_t foodTicks = 0;
	bool canDoAction = false;
	bool buyingPotions = false;
	uint16_t purchasingItemId = 0;
	bool lootMovePending = false;
	bool progressionActive = false;
	bool progressionDeparture = false;
	bool hunting = false;
	bool combatActive = false;
	bool navigationPending = false;
	bool healingExhausted = false;
	bool combatExhausted = false;
	bool hasteActive = false;
	int32_t hasteTicks = 0;
	bool lightActive = false;
	bool regenerationActive = false;
	bool protectionZone = false;
	bool regenerationForecastActive = false;
	uint64_t regenerationManaGain = 0;
	uint32_t regenerationTickInterval = 0;
	uint32_t regenerationTickRemaining = 0;
	uint32_t routeSteps = 0;
	PlayerBotSurvivalTargetObservation target;
	std::vector<PlayerBotSurvivalSpellObservation> spells;
	// A peaceful action prerequisite, not a higher emergency-combat threshold.
	uint32_t departureHealthTarget = 0;
	bool recoveryOuting = false;
	uint32_t weaponManaCost = 0;
};

enum class PlayerBotSurvivalCommandType : uint8_t {
	None,
	UsePotion,
	UseFood,
	CastSpell,
	InterruptForService,
	Wait,
};

struct PlayerBotSurvivalSpellCommand {
	std::string name;
	std::string words;
	PlayerBotSpellRole role = PlayerBotSpellRole::Healing;
	uint32_t targetId = 0;
	PlayerBotSpellPendingCast pending;
};

struct PlayerBotSurvivalCommand {
	PlayerBotSurvivalCommandType type = PlayerBotSurvivalCommandType::None;
	uint16_t itemId = 0;
	uint16_t itemClientId = 0;
	std::string candidateName;
	std::string need;
	std::optional<PlayerBotPotionVerification> potionVerification;
	std::optional<PlayerBotFoodVerification> foodVerification;
	std::optional<PlayerBotSurvivalSpellCommand> spell;
	std::string reason;
	// Set when a spell was refused for mana; the reserve that applied.
	std::optional<uint32_t> manaReserve;
};

struct PlayerBotSurvivalSpellVerification {
	PlayerBotSpellVerification verification;
	PlayerBotSpellProfile calibration;
	double rankingEstimate = 0;
	std::optional<std::string> evictedProfile;
};

struct PlayerBotMagicTrainingCommand {
	std::string name;
	std::string words;
	uint8_t priority = 0;
	uint64_t cost = 0;
	uint32_t reserve = 0;
	bool refresh = false;
	uint64_t manaBefore = 0;
	uint64_t manaSpentBefore = 0;
	uint32_t magicLevelBefore = 0;
	uint64_t manaGain = 0;
	uint32_t manaTickInterval = 0;
	uint32_t manaTickRemaining = 0;
	uint64_t predictedMana = 0;
	uint64_t wastedMana = 0;
};

class PlayerBotSurvivalRuntime
{
	public:
		bool needsHealing(const PlayerBotSurvivalSnapshot& snapshot) const;
		bool canPrepareHealth(const PlayerBotSurvivalSnapshot& snapshot) const;
		std::vector<PlayerBotPreparationOption> healthPreparations(const PlayerBotSurvivalSnapshot& snapshot,
		    const PlayerBotPreparationRequirement& requirement, bool validatedRest, bool validatedFoodPurchase) const;
		bool healthPreparationSatisfied(const PlayerBotSurvivalSnapshot& snapshot,
		    const PlayerBotPreparationRequirement& requirement, bool safeRestHere) const;
		// Mana left for the preferred economical learned heal, ignoring current
		// mana and overheal. Zero without an eligible learned healing spell.
		uint32_t healingManaReserve(const PlayerBotSurvivalSnapshot& snapshot) const;
		const PlayerBotSurvivalSpellObservation* preferredHealingSpell(const PlayerBotSurvivalSnapshot& snapshot,
		                                                             bool affordable = false, bool capOverheal = false) const;
		bool healingSpellWorthLearning(const PlayerBotSurvivalSnapshot& snapshot, const char* name,
	                               bool requireCurrentEligibility = true) const;
		bool hasPendingDefensiveWork() const;
		uint16_t pendingFoodItemId() const;
		void beginPotion(const PlayerBotSurvivalSnapshot& snapshot, uint16_t itemId, const std::string& trigger);
		PlayerBotSurvivalCommand decideHealing(const PlayerBotSurvivalSnapshot& snapshot,
		                                      GameClock::time_point now);
		// Peaceful spell-only top-up after a health requirement is met. Never a
		// potion: recovery counts potions as debt, and the requirement already holds.
		// Wait means the spell is temporarily blocked; None means stop topping up.
		PlayerBotSurvivalCommand decideHealingTopUp(const PlayerBotSurvivalSnapshot& snapshot,
		                                           GameClock::time_point now);
		PlayerBotSurvivalCommand decideFood(const PlayerBotSurvivalSnapshot& snapshot,
		                                   GameClock::time_point now);
		PlayerBotSurvivalCommand decideSupportSpell(const PlayerBotSurvivalSnapshot& snapshot,
		                                           GameClock::time_point now);
		PlayerBotSurvivalCommand decideOffensiveSpell(const PlayerBotSurvivalSnapshot& snapshot,
		                                             GameClock::time_point now);
		std::optional<PlayerBotSurvivalSpellVerification> verifySpell(const PlayerBotSpellVerificationInput& input);
		void beginEngineSpellCast();
		void endEngineSpellCast();
		void observeHasteAfterCast(int32_t ticks, int64_t endTime);
		void observeHealthDrain(bool controlledPlayer);
		void observeCombatDamage(uint32_t attackerId, uint32_t targetId, uint32_t playerId, uint32_t damage);
		void observeHealthGain(bool controlledHealer, bool controlledTarget, uint32_t gain);
		bool canRetrySpell(GameClock::time_point now) const;
		std::optional<PlayerBotSpellPendingCast> pendingSpell() const;
		void deferSpellRetry(GameClock::time_point now);
		std::optional<PlayerBotSpellProfile> calibrationProfile(const PlayerBotSpellPendingCast& pending) const;
		double calibrationRanking(const PlayerBotSpellPendingCast& pending) const;
		size_t calibrationSize() const;
		const char* magicTrainingReason(const PlayerBotSurvivalSnapshot& snapshot) const;
		std::optional<PlayerBotMagicTrainingCommand> decideMagicTraining(const PlayerBotSurvivalSnapshot& snapshot) const;

	private:
		PlayerBotPotionAttempt potionObservation(const PlayerBotSurvivalSnapshot& snapshot, uint16_t itemId) const;
		bool needsManaPotion(const PlayerBotSurvivalSnapshot& snapshot) const;
		bool canAssistHealingMana(const PlayerBotSurvivalSnapshot& snapshot,
		                         const PlayerBotSurvivalSpellObservation* healing) const;
		PlayerBotSurvivalCommand manaPotion(PlayerBotSurvivalCommand command, const PlayerBotSurvivalSnapshot& snapshot,
		                                    const char* reason) const;
		PlayerBotSurvivalCommand decideSpell(const PlayerBotSurvivalSnapshot& snapshot, const char* spellName,
		                                    const char* need, GameClock::time_point now);
		PlayerBotRecoverySession recovery;
		PlayerBotSpellRuntime spells;
		PlayerBotSpellCalibration calibration;
};

} // namespace playerbot

#endif
