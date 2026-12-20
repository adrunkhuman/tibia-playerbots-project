/** Recovery attempts span selection, physical departure and the service return. */
#ifndef FS_PLAYERBOTRECOVERYPROGRESS_H
#define FS_PLAYERBOTRECOVERYPROGRESS_H

#include <cstdint>
#include <optional>

namespace playerbot {

enum class PlayerBotRecoveryProgressResult { NotPending, Progress, NoProgress, Unreached, Exhausted };

class PlayerBotRecoveryProgressBudget
{
public:
	static constexpr uint32_t maximumAttempts = 3;
	// Outings that never reach their hunt area earn nothing but also prove
	// nothing about income. They have their own, looser bound so a region that
	// keeps failing en route still ends the episode instead of looping.
	static constexpr uint32_t maximumUnreachedAttempts = 5;
	bool active() const { return bestShortfall.has_value(); }
	uint32_t failures() const { return failedAttempts; }
	uint32_t unreachedFailures() const { return unreachedAttempts; }
	int64_t best() const { return bestShortfall.value_or(INT64_MAX); }
	bool exhausted() const { return failedAttempts >= maximumAttempts || unreachedAttempts >= maximumUnreachedAttempts; }
	bool incomeExhausted() const { return failedAttempts >= maximumAttempts; }

	// Re-entering/selecting/re-equipping is not economic progress.
	void enter(int64_t shortfall) { if (!bestShortfall) bestShortfall = shortfall; }
	void selected() { if (active() && !exhausted()) pending = Pending::Selected; }
	void arrived() { if (pending == Pending::Selected) pending = Pending::Arrived; }
	PlayerBotRecoveryProgressResult returned(int64_t shortfall)
	{
		if (exhausted()) return PlayerBotRecoveryProgressResult::Exhausted;
		if (pending == Pending::None) return PlayerBotRecoveryProgressResult::NotPending;
		const bool reached = pending == Pending::Arrived;
		pending = Pending::None;
		// Verified funds count however they were earned, even in transit.
		if (shortfall < *bestShortfall) {
			bestShortfall = shortfall;
			failedAttempts = unreachedAttempts = 0;
			return PlayerBotRecoveryProgressResult::Progress;
		}
		if (!reached) {
			return ++unreachedAttempts >= maximumUnreachedAttempts ?
			    PlayerBotRecoveryProgressResult::Exhausted : PlayerBotRecoveryProgressResult::Unreached;
		}
		unreachedAttempts = 0;
		return ++failedAttempts >= maximumAttempts ?
		    PlayerBotRecoveryProgressResult::Exhausted : PlayerBotRecoveryProgressResult::NoProgress;
	}
	// After an adversity wait the same episode gets fresh attempts. The best
	// shortfall stays: recovering an old high-water mark is still not progress.
	void resume() { failedAttempts = unreachedAttempts = 0; pending = Pending::None; }
	// Only a completed exit from supply recovery retires the episode.
	void clear() { *this = {}; }

private:
	enum class Pending : uint8_t { None, Selected, Arrived };
	std::optional<int64_t> bestShortfall;
	uint32_t failedAttempts = 0;
	uint32_t unreachedAttempts = 0;
	Pending pending = Pending::None;
};

inline int64_t playerBotRecoveryFundingShortfall(uint64_t replacement, uint64_t funds)
{
	// Keep surplus negative: a missing nonconsuming normal weapon may still
	// need funding even when the consumable floors are affordable. Unknown
	// cost has a distinct sentinel and can never masquerade as funding.
	if (replacement == UINT64_MAX) return INT64_MAX;
	const uint64_t magnitude = replacement >= funds ? replacement - funds : funds - replacement;
	const int64_t bounded = static_cast<int64_t>(magnitude < uint64_t(INT64_MAX) ? magnitude : INT64_MAX - 1);
	return replacement >= funds ? bounded : -bounded;
}

} // namespace playerbot

#endif
