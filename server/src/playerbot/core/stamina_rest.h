#ifndef FS_PLAYERBOTSTAMINAREST_H
#define FS_PLAYERBOTSTAMINAREST_H

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <limits>

namespace playerbot {

inline constexpr uint16_t playerBotStaminaNormalCapMinutes = 2400;
inline constexpr uint16_t playerBotStaminaHappyCapMinutes = 2520;
inline constexpr uint16_t playerBotStaminaDefaultRestThresholdMinutes = 840;
inline constexpr uint16_t playerBotStaminaDefaultRestTargetMinutes = playerBotStaminaNormalCapMinutes;
inline constexpr uint32_t playerBotStaminaRegenDelaySeconds = 600;
inline constexpr uint32_t playerBotStaminaNormalSecondsPerMinute = 180;
inline constexpr uint32_t playerBotStaminaHappySecondsPerMinute = 600;
inline constexpr uint32_t playerBotStaminaRestMarginSeconds = 60;

struct PlayerBotStaminaRestPolicy {
	uint16_t thresholdMinutes = playerBotStaminaDefaultRestThresholdMinutes;
	uint16_t targetMinutes = playerBotStaminaDefaultRestTargetMinutes;
};

inline PlayerBotStaminaRestPolicy playerBotStaminaRestPolicyFromEnv()
{
	PlayerBotStaminaRestPolicy policy;
	auto parseEnv = [](const char* name, uint16_t fallback, uint16_t maximum) -> uint16_t {
		const char* raw = std::getenv(name);
		if (!raw || !*raw) return fallback;
		char* end = nullptr;
		const unsigned long value = std::strtoul(raw, &end, 10);
		if (!end || *end != '\0' || value > maximum) return fallback;
		return static_cast<uint16_t>(value);
	};
	policy.thresholdMinutes = parseEnv("PLAYERBOT_STAMINA_REST_THRESHOLD_MINUTES",
	    playerBotStaminaDefaultRestThresholdMinutes, playerBotStaminaHappyCapMinutes - 1);
	policy.targetMinutes = parseEnv("PLAYERBOT_STAMINA_REST_TARGET_MINUTES",
	    playerBotStaminaDefaultRestTargetMinutes, playerBotStaminaHappyCapMinutes);
	if (policy.thresholdMinutes > 0 && policy.targetMinutes <= policy.thresholdMinutes) {
		policy.targetMinutes = std::min<uint16_t>(playerBotStaminaHappyCapMinutes,
		    static_cast<uint16_t>(policy.thresholdMinutes + 1));
	}
	return policy;
}

inline bool playerBotShouldRestForStamina(bool staminaSystemEnabled, uint16_t staminaMinutes,
                                          const PlayerBotStaminaRestPolicy& policy)
{
	return staminaSystemEnabled && policy.thresholdMinutes > 0 &&
	       policy.targetMinutes > staminaMinutes &&
	       staminaMinutes <= policy.thresholdMinutes;
}

// Mirrors server/data/creaturescripts/scripts/regeneratestamina.lua:
// first 600s offline do not regenerate; <= 2400m regenerates 1m per 180s;
// 2400..2520m regenerates 1m per 600s. Adds a small margin so integer division
// on login always reaches at least targetMinutes.
inline uint32_t playerBotStaminaRestDurationSeconds(uint16_t currentMinutes, uint16_t targetMinutes)
{
	const uint16_t clampedTarget = std::min<uint16_t>(targetMinutes, playerBotStaminaHappyCapMinutes);
	if (currentMinutes >= clampedTarget) return 0;
	const uint32_t normalGain = currentMinutes < playerBotStaminaNormalCapMinutes ?
	    static_cast<uint32_t>(std::min<uint16_t>(clampedTarget, playerBotStaminaNormalCapMinutes) - currentMinutes) : 0;
	const uint32_t happyGain = clampedTarget > playerBotStaminaNormalCapMinutes ?
	    static_cast<uint32_t>(clampedTarget - std::max<uint16_t>(currentMinutes, playerBotStaminaNormalCapMinutes)) : 0;
	return playerBotStaminaRegenDelaySeconds +
	       normalGain * playerBotStaminaNormalSecondsPerMinute +
	       happyGain * playerBotStaminaHappySecondsPerMinute +
	       playerBotStaminaRestMarginSeconds;
}

} // namespace playerbot

#endif
