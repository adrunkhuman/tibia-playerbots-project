/**
 * Per-bot potion and food transaction state. Dispatch and telemetry remain
 * controller responsibilities; this session owns only verification and retry transitions.
 */
#ifndef FS_PLAYERBOTRECOVERYSESSION_H
#define FS_PLAYERBOTRECOVERYSESSION_H

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

#include "gameclock.h"

namespace playerbot {

struct PlayerBotPotionAttempt {
	int32_t health = 0;
	int32_t healthMaximum = 0;
	// Count of the potion type in use, not of all potions.
	uint32_t potionCount = 0;
	uint32_t mana = 0;
	uint16_t itemId = 0;
	// Mana potions verify a mana gain instead of a health gain.
	bool restoresMana = false;
	std::string trigger = "health_threshold";
};

enum class PlayerBotPotionVerificationResult : uint8_t {
	Success,
	IneffectiveRecovery,
	UseNotVerified,
};

struct PlayerBotPotionVerification {
	PlayerBotPotionAttempt before;
	PlayerBotPotionAttempt after;
	PlayerBotPotionVerificationResult result;
};

struct PlayerBotFoodAttempt {
	uint16_t itemId = 0;
	uint32_t inventoryCount = 0;
	int32_t foodTicks = 0;
};

enum class PlayerBotFoodVerificationResult : uint8_t {
	Success,
	Full,
	Failed,
	Cooldown,
};

struct PlayerBotFoodVerification {
	PlayerBotFoodAttempt before;
	uint32_t inventoryCount = 0;
	int32_t foodTicks = 0;
	PlayerBotFoodVerificationResult result;
	uint32_t failures = 0;
	GameClock::time_point retryAfter;
};

class PlayerBotRecoverySession
{
	public:
		bool hasPendingPotion() const;
		const PlayerBotPotionAttempt* pendingPotion() const;
		void beginPotion(PlayerBotPotionAttempt attempt);
		std::optional<PlayerBotPotionVerification> verifyPotion(PlayerBotPotionAttempt current,
		                                                        GameClock::time_point now,
		                                                        GameClock::duration retryDelay);
		bool canRetryPotion(GameClock::time_point now) const;

		bool hasPendingFood() const;
		const PlayerBotFoodAttempt* pendingFood() const;
		void beginFood(PlayerBotFoodAttempt attempt);
		std::optional<PlayerBotFoodVerification> verifyFood(uint32_t inventoryCount, int32_t foodTicks, bool canEat,
		                                                    GameClock::time_point now, uint32_t maximumFailures,
		                                                    GameClock::duration retryDelay,
		                                                    GameClock::duration failureCooldown);
		bool canRetryFood(GameClock::time_point now) const;

	private:
		PlayerBotPotionAttempt potionAttempt;
		bool potionPending = false;
		GameClock::time_point potionRetryAfter;
		PlayerBotFoodAttempt foodAttempt;
		bool foodPending = false;
		uint32_t foodFailures = 0;
		GameClock::time_point foodRetryAfter;
};

} // namespace playerbot

#endif
