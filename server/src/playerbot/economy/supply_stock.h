/** Typed consumable stock: per-kind rules, mandatory floors, and learned hunt demand.
 * Health potions keep their damage-model budget, route reserve, and stock target
 * in the controller; this layer gives every kind the same floor/target/demand
 * contract so later vocations add values rather than structure.
 */
#ifndef FS_PLAYERBOTSUPPLYSTOCK_H
#define FS_PLAYERBOTSUPPLYSTOCK_H

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace playerbot {

enum class PlayerBotSupplyKind : uint8_t {
	HealthPotion,
	ManaPotion,
	Ammunition,
	// Units of the wielded throwing weapon, such as spears, beyond the one in use.
	ThrowingWeapon,
};

// Survival priority: deficits are reported and floors are bought in this order.
inline constexpr std::array<PlayerBotSupplyKind, 4> playerBotSupplyKinds{
	PlayerBotSupplyKind::HealthPotion, PlayerBotSupplyKind::ManaPotion, PlayerBotSupplyKind::Ammunition,
	PlayerBotSupplyKind::ThrowingWeapon,
};

inline const char* playerBotSupplyKindName(PlayerBotSupplyKind kind)
{
	switch (kind) {
		case PlayerBotSupplyKind::ManaPotion: return "mana_potion";
		case PlayerBotSupplyKind::Ammunition: return "ammunition";
		case PlayerBotSupplyKind::ThrowingWeapon: return "throwing_weapon";
		default: return "health_potion";
	}
}

// Mandatory-service reason; the health name predates typed supplies.
inline const char* playerBotSupplyReserveReason(PlayerBotSupplyKind kind)
{
	switch (kind) {
		case PlayerBotSupplyKind::ManaPotion: return "mana_potion_reserve";
		case PlayerBotSupplyKind::Ammunition: return "ammunition_reserve";
		case PlayerBotSupplyKind::ThrowingWeapon: return "throwing_weapon_reserve";
		default: return "healing_reserve";
	}
}

// Hunt-end reason when a kind falls to its return threshold during a hunt.
// Health potions keep their healing-triggered interruption instead.
inline const char* playerBotSupplyExhaustedReason(PlayerBotSupplyKind kind)
{
	switch (kind) {
		case PlayerBotSupplyKind::ManaPotion: return "mana_potion_exhausted";
		case PlayerBotSupplyKind::Ammunition: return "ammunition_exhausted";
		case PlayerBotSupplyKind::ThrowingWeapon: return "throwing_weapon_exhausted";
		default: return "healing_reserve";
	}
}

struct PlayerBotSupplyRule {
	PlayerBotSupplyKind kind = PlayerBotSupplyKind::HealthPotion;
	uint16_t itemId = 0;
	// Below the floor, service is mandatory before the next hunt.
	uint32_t safetyFloor = 0;
	// Stock at or below this is hunt reserve, not routine supply.
	uint32_t returnThreshold = 0;
	uint32_t target = 0;
	// Optional shopping tier after all safety floors, before full targets.
	// Zero leaves the kind's existing purchase priority unchanged.
	uint32_t preferredStock = 0;

	bool active() const { return itemId != 0 && target != 0; }
};

inline constexpr uint16_t playerBotManaPotionItemId = 7620;
// Lower bound of the datapack's mana potion roll (actions/scripts/other/potions.lua).
inline constexpr uint32_t playerBotManaPotionMinimumMana = 75;

// Base rule for kinds without a specialized controller policy. Paladins stock
// mana only with an implemented, learned and currently legal consumer. Carried
// potions remain usable without a shopping target. Weapon-matched kinds have
// no item until the loadout selects one.
inline PlayerBotSupplyRule playerBotSupplyRule(PlayerBotSupplyKind kind, uint16_t vocationId,
                                               bool hasUsableManaConsumer = false)
{
	PlayerBotSupplyRule rule;
	rule.kind = kind;
	if (kind == PlayerBotSupplyKind::ManaPotion) {
		rule.itemId = playerBotManaPotionItemId;
		const bool mage = vocationId == 1 || vocationId == 2 || vocationId == 5 || vocationId == 6;
		const bool paladin = vocationId == 3 || vocationId == 7;
		if (mage || (paladin && hasUsableManaConsumer)) {
			rule.safetyFloor = 2;
			rule.returnThreshold = 1;
			rule.target = 20;
			rule.preferredStock = 10;
		}
	}
	return rule;
}

// Throwing weapons stack: a break takes one unit off the stack in hand, and
// purchases join that stack. Counts therefore include the wielded stack and
// match carried item counts in service, deposit, and demand accounting. Spares
// in containers (looted, or left over when the hand stack is full) are counted
// too and equipped once the hand empties. A spear weighs 20 oz: keep the
// mandatory safety floor at three for low-fund recovery, start the preferred
// shopping target at five at level 8, and scale by one per two levels up to
// seven at level 12+. A hunt ends with one spear left so the last break need
// not leave the bot unarmed.
inline constexpr uint32_t playerBotThrowingWeaponReturnThreshold = 1;
inline constexpr uint32_t playerBotThrowingWeaponSafetyFloor = 3;
inline constexpr uint32_t playerBotThrowingWeaponBaseTarget = 5;

inline PlayerBotSupplyRule playerBotThrowingWeaponRule(uint16_t weaponItemId, uint32_t level)
{
	const uint32_t growth = level > 8 ? std::min<uint32_t>((level - 8) / 2, 2) : 0;
	const uint32_t target = weaponItemId == 0 ? 0 : playerBotThrowingWeaponBaseTarget + growth;
	return {PlayerBotSupplyKind::ThrowingWeapon, weaponItemId, playerBotThrowingWeaponSafetyFloor,
	        playerBotThrowingWeaponReturnThreshold, target, target};
}

struct PlayerBotSupplyStock {
	PlayerBotSupplyRule rule;
	uint32_t count = 0;
};

// Ordered by playerBotSupplyKinds; inactive kinds may be omitted.
using PlayerBotSupplyStocks = std::vector<PlayerBotSupplyStock>;

struct PlayerBotSupplyRequirement {
	PlayerBotSupplyKind kind = PlayerBotSupplyKind::HealthPotion;
	uint16_t itemId = 0; // Health is resolved against the current vocation.
	uint32_t count = 0;
};

using PlayerBotSupplyRequirements = std::vector<PlayerBotSupplyRequirement>;

// Route stock is a mandatory floor, not an optional shopping target. Do not
// transfer evidence to a different weapon or potion type after a loadout change.
inline void playerBotRequireSupplies(PlayerBotSupplyStocks& stocks, const PlayerBotSupplyRequirements& requirements)
{
	for (auto& stock : stocks) {
		for (const auto& requirement : requirements) {
			if (stock.rule.kind != requirement.kind ||
			    (requirement.itemId != 0 && stock.rule.itemId != requirement.itemId)) continue;
			stock.rule.safetyFloor = std::max(stock.rule.safetyFloor, requirement.count);
			stock.rule.target = std::max(stock.rule.target, stock.rule.safetyFloor);
		}
	}
}

struct PlayerBotSupplyDeficit {
	const PlayerBotSupplyStock* first = nullptr;
	uint32_t missing = 0;
};

inline PlayerBotSupplyDeficit playerBotMandatorySupplyDeficit(const PlayerBotSupplyStocks& stocks, bool recovery)
{
	PlayerBotSupplyDeficit deficit;
	if (recovery) return deficit;
	for (const PlayerBotSupplyStock& stock : stocks) {
		if (!stock.rule.active() || stock.count >= stock.rule.safetyFloor) continue;
		if (!deficit.first) deficit.first = &stock;
		deficit.missing += stock.rule.safetyFloor - stock.count;
	}
	return deficit;
}

inline const PlayerBotSupplyStock* playerBotSupplyStock(const PlayerBotSupplyStocks& stocks, PlayerBotSupplyKind kind)
{
	const auto found = std::find_if(stocks.begin(), stocks.end(), [kind](const auto& stock) { return stock.rule.kind == kind; });
	return found == stocks.end() ? nullptr : &*found;
}

// Base exit requirements before candidate demand is added. Keep the legacy
// health-supplier requirement plus active kinds below their mandatory floor.
// Each item may have its own provider; no universal shop is required.
inline std::vector<uint16_t> playerBotSupplyExitShopItems(const PlayerBotSupplyStocks& stocks, uint16_t healthItemId)
{
	std::vector<uint16_t> items{healthItemId};
	for (const PlayerBotSupplyStock& stock : stocks) {
		if (stock.rule.kind != PlayerBotSupplyKind::HealthPotion && stock.rule.active() &&
		    stock.count < stock.rule.safetyFloor) items.push_back(stock.rule.itemId);
	}
	return items;
}

// Unaffordable restocking makes non-health reserve stock available to short recovery
// hunts. Health reserves still protect healing and the validated exit route.
inline uint32_t playerBotSupplyHuntReserve(PlayerBotSupplyKind kind, uint32_t returnThreshold, bool recovery)
{
	return recovery && kind != PlayerBotSupplyKind::HealthPotion ? 0 : returnThreshold;
}

// First exhausted non-health kind under the same reserve policy as planning.
// Health potions return through the healing interruption, not this check.
inline const PlayerBotSupplyStock* playerBotExhaustedSupply(const PlayerBotSupplyStocks& stocks, bool recovery = false)
{
	const auto found = std::find_if(stocks.begin(), stocks.end(), [recovery](const PlayerBotSupplyStock& stock) {
		return stock.rule.kind != PlayerBotSupplyKind::HealthPotion && stock.rule.active() &&
		       stock.count <= playerBotSupplyHuntReserve(stock.rule.kind, stock.rule.returnThreshold, recovery);
	});
	return found == stocks.end() ? nullptr : &*found;
}

// Identifies a deferred restock: any count change re-enables the attempt.
inline uint64_t playerBotSupplyStockKey(const PlayerBotSupplyStocks& stocks)
{
	constexpr uint32_t bits = 64 / playerBotSupplyKinds.size();
	uint64_t key = 0;
	for (const PlayerBotSupplyStock& stock : stocks) {
		key |= static_cast<uint64_t>(std::min<uint32_t>(stock.count, (1U << bits) - 1))
		       << (bits * static_cast<uint8_t>(stock.rule.kind));
	}
	return key;
}

// Non-throwing supplies retain the health calibration correction shape:
// higher demand corrects immediately; cheaper evidence needs a full outing.
inline constexpr double playerBotSupplyDemandDownwardBlend = 0.20;

struct PlayerBotSupplyDemand {
	double unitsPerCombatSecond = 0;
	uint32_t samples = 0;
	// Throwing-weapon breaks are stochastic. Pool valid outings, including
	// interrupted ones, rather than retaining the largest short-sample rate.
	double accumulatedCombatSeconds = 0;
	double accumulatedConsumed = 0;
};

struct PlayerBotSupplyDemandUpdate {
	PlayerBotSupplyKind kind = PlayerBotSupplyKind::ManaPotion;
	uint32_t consumed = 0;
	double debt = 0;
	PlayerBotSupplyDemand demand;
	double observedUnitsPerCombatSecond = 0;
	bool updated = false;
	const char* reason = "insufficient_active_combat";
};

// Debt counts units the outing left unpaid, such as mana below its starting level.
// Pool short combat outings until exposure reaches minimumActiveCombatSeconds so
// a single discrete potion on an immediately aborted outing cannot spike demand.
inline PlayerBotSupplyDemandUpdate playerBotObserveSupplyDemand(const PlayerBotSupplyDemand& prior, uint32_t consumed,
    double activeCombatSeconds, bool fullOuting, double debt = 0, double minimumActiveCombatSeconds = 60.0)
{
	PlayerBotSupplyDemandUpdate update;
	update.consumed = consumed;
	update.debt = std::max(0.0, debt);
	update.demand = prior;
	if (activeCombatSeconds <= 0) return update;
	const double totalSeconds = prior.accumulatedCombatSeconds + activeCombatSeconds;
	const double totalConsumed = prior.accumulatedConsumed + consumed + update.debt;
	update.observedUnitsPerCombatSecond = totalConsumed / totalSeconds;
	if (totalSeconds < minimumActiveCombatSeconds) {
		update.demand.accumulatedCombatSeconds = totalSeconds;
		update.demand.accumulatedConsumed = totalConsumed;
		return update;
	}
	update.demand.accumulatedCombatSeconds = 0;
	update.demand.accumulatedConsumed = 0;
	if (update.observedUnitsPerCombatSecond > prior.unitsPerCombatSecond) {
		update.demand.unitsPerCombatSecond = update.observedUnitsPerCombatSecond;
		++update.demand.samples;
		update.updated = true;
		update.reason = "higher_observed_demand";
		return update;
	}
	if (!fullOuting) {
		update.reason = "partial_outing";
		return update;
	}
	update.demand.unitsPerCombatSecond = prior.samples == 0 ? update.observedUnitsPerCombatSecond :
	    prior.unitsPerCombatSecond * (1 - playerBotSupplyDemandDownwardBlend) +
	    update.observedUnitsPerCombatSecond * playerBotSupplyDemandDownwardBlend;
	++update.demand.samples;
	update.updated = true;
	update.reason = "safe_combat_evidence";
	return update;
}

inline PlayerBotSupplyDemandUpdate playerBotObserveThrowingWeaponDemand(const PlayerBotSupplyDemand& prior,
    uint32_t consumed, double activeCombatSeconds, double minimumActiveCombatSeconds)
{
	PlayerBotSupplyDemandUpdate update;
	update.kind = PlayerBotSupplyKind::ThrowingWeapon;
	update.consumed = consumed;
	update.demand = prior;
	if (activeCombatSeconds <= 0) return update;
	update.observedUnitsPerCombatSecond = consumed / activeCombatSeconds;
	update.demand.accumulatedCombatSeconds += activeCombatSeconds;
	update.demand.accumulatedConsumed += consumed;
	if (update.demand.accumulatedCombatSeconds < minimumActiveCombatSeconds) return update;
	update.demand.unitsPerCombatSecond = update.demand.accumulatedConsumed / update.demand.accumulatedCombatSeconds;
	++update.demand.samples;
	update.updated = true;
	update.reason = "pooled_combat_evidence";
	return update;
}

// Hunt-planning view of one non-health kind. Health potions keep their own
// damage-model budget in PlayerBotSupplyBudget.
struct PlayerBotSupplyKindProfile {
	PlayerBotSupplyKind kind = PlayerBotSupplyKind::ManaPotion;
	uint16_t itemId = 0;
	uint32_t count = 0;
	uint32_t returnThreshold = 0;
	PlayerBotSupplyDemand demand;
	// Engine break chance / attack interval, retained until valid learning exists.
	double staticUnitsPerCombatSecond = 0;
	// Zero means no known purchase quote; never a profitability guarantee.
	uint32_t unitPrice = 0;
};

inline double playerBotSupplyDemandRate(const PlayerBotSupplyKindProfile& profile)
{
	return std::max(0.0, profile.demand.samples != 0 ? profile.demand.unitsPerCombatSecond :
	    std::max(profile.demand.unitsPerCombatSecond, profile.staticUnitsPerCombatSecond));
}

inline double playerBotThrowingBreakDemand(uint32_t breakChance, uint32_t attackIntervalMs)
{
	return attackIntervalMs == 0 ? 0 : std::min<uint32_t>(100, breakChance) * 10.0 / attackIntervalMs;
}

// Mana potions per combat second required to sustain a wand/rod's shot mana
// after passive mana regeneration when food is available.
inline double playerBotWandManaDemand(uint32_t manaPerShot, uint32_t attackIntervalMs, double manaRegenPerSecond = 0)
{
	if (manaPerShot == 0 || attackIntervalMs == 0) return 0;
	const double netManaPerSecond = std::max(0.0, manaPerShot * 1000.0 / attackIntervalMs - std::max(0.0, manaRegenPerSecond));
	return netManaPerSecond / static_cast<double>(playerBotManaPotionMinimumMana);
}

struct PlayerBotSupplyKindBudget {
	PlayerBotSupplyKind kind = PlayerBotSupplyKind::ManaPotion;
	uint32_t count = 0;
	uint32_t routine = 0;
	double expected = 0;
	bool fits = true;
	// Fractional consumption for economics; expected rounds up for carrying.
	double expectedUnits = 0;
};

inline PlayerBotSupplyKindBudget playerBotSupplyKindBudget(const PlayerBotSupplyKindProfile& profile, double combatSeconds,
                                                          bool recovery = false, double resourceCredit = 0)
{
	PlayerBotSupplyKindBudget budget;
	budget.kind = profile.kind;
	budget.count = profile.count;
	const uint32_t reserve = playerBotSupplyHuntReserve(profile.kind, profile.returnThreshold, recovery);
	budget.routine = profile.count > reserve ? profile.count - reserve : 0;
	budget.expectedUnits = std::max(0.0, playerBotSupplyDemandRate(profile)) * std::max(0.0, combatSeconds);
	budget.expected = std::ceil(std::max(0.0, budget.expectedUnits - std::max(0.0, resourceCredit)));
	// Zero predicted consumption cannot make a missing weapon/ammunition usable.
	const bool needsStock = profile.kind == PlayerBotSupplyKind::ThrowingWeapon ||
	                        profile.kind == PlayerBotSupplyKind::Ammunition;
	budget.fits = (!needsStock || profile.count != 0) && (profile.count > reserve || reserve == 0) &&
	              budget.expected <= budget.routine;
	return budget;
}

} // namespace playerbot

#endif
