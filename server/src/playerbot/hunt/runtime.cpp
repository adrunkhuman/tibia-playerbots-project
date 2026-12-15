#include "definitions.h"
#include "gameclock.h"
#include "playerbot/hunt/runtime.h"
#include "playerbot/progression/equipment_policy.h"
#include "playerbot/hunt/trip_timing.h"

#include <cstring>
#ifndef _WIN32
#include <strings.h>
namespace playerbot {

#endif

PlayerBotHuntRuntime::PlayerBotHuntRuntime(std::vector<Position> fallbackPatrol) :
	fallbackPatrol(std::move(fallbackPatrol))
{}

bool PlayerBotHuntRuntime::beginRouteSelection(uint64_t pass, uint64_t revision,
    const std::vector<PlayerBotHuntRegion>& candidates)
{
	if (!planning || !planning->ready() || pass == 0 || pass != currentPlanningPass ||
	    revision != planning->snapshot().cacheRevision) return false;
	if (routeSelection) return false;
	routeSelection.emplace(candidates);
	return true;
}

std::optional<PlayerBotHuntRouteRequest> PlayerBotHuntRuntime::nextRouteRequest()
{
	if (!planning || !routeSelection || routeSelection->done()) return std::nullopt;
	auto request = routeSelection->next();
	request.planningPass = currentPlanningPass;
	request.scoringRevision = planning->snapshot().cacheRevision;
	return request;
}

PlayerBotHuntRouteResult PlayerBotHuntRuntime::observeRoute(const PlayerBotHuntRouteRequest& request,
    const PlayerBotHuntRouteObservation& observation)
{
	if (!planning || !routeSelection || request.planningPass != currentPlanningPass ||
	    request.scoringRevision != planning->snapshot().cacheRevision) return {};
	PlayerBotHuntRouteResult result = routeSelection->observe(request, observation);
	if (!result.accepted) return {};
	result.planningPass = currentPlanningPass;
	result.scoringRevision = planning->snapshot().cacheRevision;
	return result;
}

PlayerBotHuntPlanningSnapshot PlayerBotHuntRuntime::snapshot(const PlayerBotHuntRuntimePlayerObservation& player, uint64_t revision)
{
	return {player.position, player.level, player.health, player.staminaMinutes, revision, player.topologyGeneration,
	        player.npcGeneration, player.excludedVariants,
	        player.canUseRope, player.canUseShovel, player.premium, player.potions, player.mana, player.funds,
	        playerBotSupplyStockKey(player.supplies)};
}

bool PlayerBotHuntRuntime::planningStartRequired(GameClock::time_point now) const
{
	return !planning && now >= scopeReevaluationAfter;
}

PlayerBotHuntRuntimeOutcome PlayerBotHuntRuntime::advancePlanning(const PlayerBotHuntRuntimePlanningInput& input,
	                                                                GameClock::time_point now,
	                                                                const PlayerBotHuntPlanningObservation& observation)
{
	PlayerBotHuntRuntimeOutcome outcome;
	if (observation.invalidateCacheRevision) {
		invalidatePlanning(outcome, "cache_revision_invalidated");
		outcome.invalidateCache = true;
		return outcome;
	}
	const PlayerBotHuntPlanningSnapshot current = snapshot(input.player, input.cacheRevision);
	if (!planning && now < scopeReevaluationAfter) {
		outcome.command = PlayerBotHuntRuntimeCommand::ScopeReevaluationPending;
		outcome.retryAfter = scopeReevaluationAfter - now;
		return outcome;
	}
	if (planning && planning->invalidated(current)) {
		const char* cancellationReason = planningInvalidationReason(current);
		invalidatePlanning(outcome, cancellationReason,
		                   planning->snapshot().cacheRevision != input.cacheRevision);
	}
	if (planning && observation.cancelAtScoreBarrier && pendingTransportOffers.empty() &&
	    pendingScoreCandidates.empty()) {
		outcome = cancelPlanning();
		outcome.cancellationReason = "fixture_cancelled";
		return outcome;
	}
	if (!planning) {
		if (!input.start) return outcome;
		PlayerBotHuntPlanningProfile profile = planningProfile(input.start->profile);
		routeSelection.reset();
		planning.emplace(PlayerBotHuntPlanningStart{input.start->scan, std::move(profile),
		                                             snapshot(input.player, input.start->scan.revision),
		                                             input.start->topologyDistances, input.start->originReachability,
		                                             input.start->transportOffers, input.start->topologyDistanceTimeUs,
		                                             input.reason, now});
		plannedHuntDurationSeconds = input.huntDurationSeconds;
		currentPlanningPass = ++nextPlanningPass;
		attributeOutcome(outcome);
		outcome.command = PlayerBotHuntRuntimeCommand::PlanningStarted;
		return outcome;
	}

	attributeOutcome(outcome);
	planning->beginTurn();
	if (planning->transportPlanning()) {
		while (const auto work = planning->nextTransportWork(8)) {
			pendingTransportOffers.push_back(work->offerIndex);
			outcome.transportWork.push_back({work->offerIndex, work->offer, std::move(work->arrivals),
			                                 planning->snapshot().playerLevel, planning->snapshot().funds,
			                                 planning->snapshot().premium, planning->snapshot().canUseRope,
			                                 planning->snapshot().canUseShovel});
		}
		if (outcome.transportWork.empty()) {
			outcome.command = planning->completeTransport() == PlayerBotHuntPlanningProgress::ScoringYield ?
			                         PlayerBotHuntRuntimeCommand::PlanningYield : PlayerBotHuntRuntimeCommand::PlanningScored;
		}
		return outcome;
	}
	if (planning->scoring()) {
		std::shared_ptr<const std::set<uint64_t>> sharedExcluded;
		std::shared_ptr<const std::map<uint64_t, PlayerBotHuntRegionPerformance>> sharedPerformance;
		std::vector<std::shared_ptr<const PlayerBotHuntPlanningProfile>> sharedProfiles;
		const auto sharedTopology = planning->topology();
		const uint64_t cacheRevision = planning->snapshot().cacheRevision;
		while (const auto work = planning->nextScoringWork(256)) {
			if (!sharedExcluded) {
				sharedExcluded = std::make_shared<std::set<uint64_t>>(planning->snapshot().excludedVariants);
				sharedPerformance = std::make_shared<std::map<uint64_t, PlayerBotHuntRegionPerformance>>(
				    policy.regionPerformance());
				outcome.scoreWork.reserve(256);
			}
			if (work->loadoutIndex >= sharedProfiles.size()) {
				sharedProfiles.resize(work->loadoutIndex + 1);
			}
			auto& sharedProfile = sharedProfiles[work->loadoutIndex];
			if (!sharedProfile) {
				sharedProfile = std::make_shared<PlayerBotHuntPlanningProfile>(planning->scoreProfile(work->loadoutIndex));
			}
			pendingScoreCandidates.push_back(work->candidateIndex);
			outcome.scoreWork.push_back({work->candidateIndex, sharedProfile, cacheRevision,
				sharedExcluded, sharedPerformance, sharedTopology, plannedHuntDurationSeconds});
		}
		if (outcome.scoreWork.empty()) {
			if (planning->completeScoring() == PlayerBotHuntPlanningProgress::ScoringYield) {
				outcome.command = PlayerBotHuntRuntimeCommand::PlanningYield;
			} else {
				outcome.candidateSnapshot = true;
				outcome.candidates = planning->regions();
				outcome.routeCandidates = planning->routeCandidates();
				outcome.command = PlayerBotHuntRuntimeCommand::PlanningScored;
			}
		}
		return outcome;
	}
	const auto& regions = planning->regions();
	if (!observation.candidatesAvailable) return exhaustScope(now, std::chrono::seconds(1));
	if (playerBotHuntScopeExhausted(regions)) {
		return exhaustScope(now, std::chrono::seconds(30));
	}
	auto selected = std::max_element(regions.begin(), regions.end(), [](const auto& left, const auto& right) {
		return playerBotPreferHuntRegion(right, left);
	});
	outcome.command = PlayerBotHuntRuntimeCommand::RegionSelected;
	outcome.selectedRegion = *selected;
	scopeExhaustions = 0;
	scopeReevaluationAfter = {};
	return outcome;
}

PlayerBotHuntRuntimeOutcome PlayerBotHuntRuntime::completeTransportWork(
	const std::vector<PlayerBotHuntRuntimeTransportObservation>& observations)
{
	PlayerBotHuntRuntimeOutcome outcome;
	attributeOutcome(outcome);
	if (!planning || !planning->transportPlanning() || observations.size() != pendingTransportOffers.size()) return outcome;
	for (size_t index = 0; index < observations.size(); ++index) {
		if (observations[index].offerIndex != pendingTransportOffers[index]) {
			invalidatePlanning(outcome, "transport_observation_changed");
			return outcome;
		}
		planning->transportCompleted(observations[index].offerIndex, observations[index].arrival);
	}
	pendingTransportOffers.clear();
	if (planning->completeTransport() == PlayerBotHuntPlanningProgress::ScoringYield) {
		outcome.command = PlayerBotHuntRuntimeCommand::PlanningYield;
		return outcome;
	}
	// Scoring starts on the next scheduler turn; do not combine the transport
	// barrier with a 256-candidate scoring batch.
	outcome.command = PlayerBotHuntRuntimeCommand::PlanningYield;
	return outcome;
}

PlayerBotHuntRuntimeOutcome PlayerBotHuntRuntime::completeScoreWork(const std::vector<PlayerBotHuntRuntimeScoreObservation>& observations,
	                                                                  uint64_t elapsedUs)
{
	PlayerBotHuntRuntimeOutcome outcome;
	attributeOutcome(outcome);
	if (!planning || !planning->scoring() || observations.size() != pendingScoreCandidates.size()) return outcome;
	for (size_t index = 0; index < observations.size(); ++index) {
		if (!observations[index].valid || observations[index].candidateIndex != pendingScoreCandidates[index]) {
			invalidatePlanning(outcome, "score_observation_changed");
			return outcome;
		}
		PlayerBotHuntRegion region = observations[index].region;
		applyCandidateSuitability(region, observations[index]);
		planning->scoreCompleted(std::move(region));
	}
	pendingScoreCandidates.clear();
	planning->addScoringTime(elapsedUs);
	if (planning->completeScoring() == PlayerBotHuntPlanningProgress::ScoringYield) {
		outcome.command = PlayerBotHuntRuntimeCommand::PlanningYield;
		return outcome;
	}
	outcome.candidateSnapshot = true;
	outcome.candidates = planning->regions();
	outcome.routeCandidates = planning->routeCandidates();
	outcome.command = PlayerBotHuntRuntimeCommand::PlanningScored;
	return outcome;
}

void PlayerBotHuntRuntime::attributeOutcome(PlayerBotHuntRuntimeOutcome& outcome) const
{
	if (!planning) return;
	outcome.planningPass = currentPlanningPass;
	outcome.scoringRevision = planning->snapshot().cacheRevision;
}

PlayerBotHuntRuntimeOutcome PlayerBotHuntRuntime::cancelPlanning()
{
	PlayerBotHuntRuntimeOutcome outcome;
	attributeOutcome(outcome);
	if (outcome.planningPass == 0) return outcome;
	outcome.command = PlayerBotHuntRuntimeCommand::PlanningCancelled;
	outcome.planningCancelled = true;
	outcome.cancellationReason = "planning_cancelled";
	planning.reset();
	routeSelection.reset();
	currentPlanningPass = 0;
	pendingTransportOffers.clear();
	pendingScoreCandidates.clear();
	return outcome;
}

const char* PlayerBotHuntRuntime::planningInvalidationReason(const PlayerBotHuntPlanningSnapshot& current) const
{
	const PlayerBotHuntPlanningSnapshot& previous = planning->snapshot();
	if (current.cacheRevision != previous.cacheRevision) return "cache_revision_changed";
	if (current.topologyGeneration != previous.topologyGeneration) return "topology_changed";
	if (current.npcGeneration != previous.npcGeneration) return "npc_topology_changed";
	if (current.playerPosition != previous.playerPosition) return "position_changed";
	if (current.playerLevel != previous.playerLevel) return "level_changed";
	if (current.currentHealth < previous.currentHealth) return "health_decreased";
	if (current.staminaMinutes != previous.staminaMinutes) return "stamina_changed";
	if (current.potions != previous.potions) return "potions_changed";
	if (current.mana < previous.mana) return "mana_decreased";
	if (current.funds != previous.funds) return "funds_changed";
	if (current.supplyKey != previous.supplyKey) return "supplies_changed";
	if (current.canUseRope != previous.canUseRope || current.canUseShovel != previous.canUseShovel ||
	    current.premium != previous.premium) return "travel_capability_changed";
	return "hunt_cooldowns_changed";
}

void PlayerBotHuntRuntime::invalidatePlanning(PlayerBotHuntRuntimeOutcome& outcome, const char* cancellationReason,
	bool staleRevision)
{
	attributeOutcome(outcome);
	if (outcome.planningPass == 0) return;
	outcome.invalidatedPlanningPass = outcome.planningPass;
	outcome.invalidatedScoringRevision = outcome.scoringRevision;
	outcome.planningCancelled = true;
	outcome.cancellationReason = cancellationReason;
	outcome.staleRevision = staleRevision;
	planning.reset();
	routeSelection.reset();
	currentPlanningPass = 0;
	pendingTransportOffers.clear();
	pendingScoreCandidates.clear();
}

void PlayerBotHuntRuntime::applyCandidateSuitability(PlayerBotHuntRegion& region,
	const PlayerBotHuntRuntimeScoreObservation& observation) const
{
	const double frontier = playerBotSupplyRecoveryChallengeFrontier(policy.challengeFrontier(), supplyRecoveryDegraded);
	region.challengeFrontier = frontier;
	region.challengeBandMinimum = 0;
	region.challengeBandMaximum = frontier + 0.05;
	region.inChallengeBand = region.threatRatio <= region.challengeBandMaximum;
	const bool baseEligible = observation.candidateFactsAvailable && region.sustainedEligible && !region.predictedLethal &&
	                          region.threatRatio <= region.challengeBandMaximum && observation.withinPlanningScope &&
	                          region.transportPlausible;
	region.suitable = baseEligible && region.recoverySustainable();
	region.recoveryHealthPreparable = false;
	if (planning->snapshot().excludedVariants.find(region.atlasVariantId) != planning->snapshot().excludedVariants.end()) {
		region.suitable = false;
		region.rejectionReason = "observed_danger_cooldown";
	} else if (!observation.withinPlanningScope) {
		region.rejectionReason = "travel_distance";
	} else if (!region.transportPlausible) {
		region.rejectionReason = "transport_requirements_unavailable";
	} else if (region.predictedLethal) {
		region.rejectionReason = "predicted_lethal";
	} else if (!region.sustainedEligible) {
		region.rejectionReason = playerBotHuntViabilityRejection(region.viability);
	} else if (!region.recoverySustainable()) {
		region.recoveryHealthPreparable = baseEligible &&
		    region.healthPreparation(region.supplyProfile.reserve).has_value();
		region.rejectionReason = "recovery_hunt_not_sustainable";
	} else if (!region.suitable) {
		region.rejectionReason = "challenge_frontier";
	} else {
		region.rejectionReason.clear();
	}
}

PlayerBotHuntRuntimeOutcome PlayerBotHuntRuntime::exhaustScope(GameClock::time_point now,
	GameClock::duration retryAfter)
{
	PlayerBotHuntRuntimeOutcome outcome;
	attributeOutcome(outcome);
	scopeExhaustions = std::min<uint32_t>(scopeExhaustions + 1, 3);
	outcome.command = PlayerBotHuntRuntimeCommand::ScopeExhausted;
	outcome.scopeExhaustionAttempt = scopeExhaustions;
	// Recovery also needs an admissible outing; repeating identical failed
	// scans cannot create income or restore a missing capability.
	outcome.stopForScopeExhaustion = scopeExhaustions >= 3;
	outcome.retryAfter = retryAfter;
	scopeReevaluationAfter = now + retryAfter;
	planning.reset();
	routeSelection.reset();
	currentPlanningPass = 0;
	pendingTransportOffers.clear();
	pendingScoreCandidates.clear();
	return outcome;
}

void PlayerBotHuntRuntime::activate(PlayerBotHuntRegion region, const PlayerBotHuntRuntimePlayerObservation& player,
	                                 GameClock::time_point now)
{
	auto first = std::find(region.patrolPoints.begin(), region.patrolPoints.end(), region.destination);
	if (first != region.patrolPoints.end()) std::rotate(region.patrolPoints.begin(), first, region.patrolPoints.end());
	activeRegion = std::move(region);
	plannedHuntDurationSeconds = static_cast<uint32_t>(std::clamp(activeRegion->availableHuntSeconds, 0.0,
	    static_cast<double>(UINT32_MAX)));
	supplyBaseline.reset();
	patrolIndex = 0;
	patrolWaypointSkips = 0;
	singleWaypointReached = false;
	huntStarted = now;
	huntDeadline = {};
	huntStartExperience = player.experience;
	coinGoldAcquired = 0;
	huntStartLevel = player.level;
	policy.resetCombatEvidence();
	resetPatrolFailures();
}

void PlayerBotHuntRuntime::beginCycle(GameClock::time_point now, uint32_t durationSeconds)
{
	singleWaypointReached = false;
	plannedHuntDurationSeconds = activeRegion ? static_cast<uint32_t>(std::min<double>(durationSeconds,
	    activeRegion->availableHuntSeconds)) : durationSeconds;
	huntDeadline = now + std::chrono::seconds(activeRegion ?
	    playerBotHuntTransitSeconds(activeRegion->estimatedTravelSeconds) : durationSeconds);
	++cycles;
}

bool PlayerBotHuntRuntime::matchesMonster(const std::string& name) const
{
	return !activeRegion || std::any_of(activeRegion->monsters.begin(), activeRegion->monsters.end(), [&name](const auto& monster) {
		return strcasecmp(monster.name.c_str(), name.c_str()) == 0;
	});
}

bool PlayerBotHuntRuntime::enterHuntArea(const PlayerBotHuntRuntimePlayerObservation& player,
	const PlayerBotSupplyProfile& supplyProfile, GameClock::time_point now)
{
	if (supplyBaseline) return true;
	if (!activeRegion || deadlineReached(now)) return false;
	PlayerBotHuntRegion arrival = *activeRegion;
	arrival.maximumHuntSeconds = arrival.availableHuntSeconds = std::min(arrival.availableHuntSeconds,
	    plannedHuntDurationSeconds ? static_cast<double>(plannedHuntDurationSeconds) : arrival.availableHuntSeconds);
	arrival.currentHealth = player.health;
	arrival.maximumHealth = player.maximumHealth;
	arrival.supplyCapability = player.supplyCapability;
	arrival.supplyProfile = supplyProfile;
	// A broken last weapon can disappear from the live typed list. Retain its
	// requirement with zero stock, never silently authorize an unarmed arrival.
	for (const auto& required : activeRegion->supplyProfile.kinds) {
		auto live = std::find_if(arrival.supplyProfile.kinds.begin(), arrival.supplyProfile.kinds.end(),
		    [&](const auto& kind) { return kind.kind == required.kind && kind.itemId == required.itemId; });
		if (live == arrival.supplyProfile.kinds.end()) {
			auto missing = required;
			missing.count = 0;
			arrival.supplyProfile.kinds.push_back(missing);
		} else {
			live->demand = required.demand;
			live->staticUnitsPerCombatSecond = required.staticUnitsPerCombatSecond;
			live->unitPrice = required.unitPrice;
		}
	}
	const double totalDanger = static_cast<double>(arrival.routeDangerCost) + arrival.returnRouteDangerCost;
	arrival.recoveryRouteHealthLoss = totalDanger > 0 ?
	    arrival.recoveryRouteHealthLoss * arrival.returnRouteDangerCost / totalDanger : 0;
	arrival.estimatedTravelSeconds = 0;
	arrival.outboundCompleted = true;
	arrival.fitSupplyWindow(activeRegion->supplyProfile.reserve);
	arrival.reconcileEncounterSafety(activeRegion->supplyProfile.reserve);
	if (player.health <= 0 || arrival.predictedLethal || !arrival.supplyBudget.fits || !arrival.productiveWindow() ||
	    !arrival.recoverySustainable()) return false;
	// Keep the original outbound forecast for trip telemetry, but use
	// the newly checked productive budget and stock as the learning baseline.
	arrival.estimatedTravelSeconds = activeRegion->estimatedTravelSeconds;
	activeRegion = std::move(arrival);
	const double plannedHuntSeconds = activeRegion->availableHuntSeconds;
	plannedHuntDurationSeconds = static_cast<uint32_t>(plannedHuntSeconds);
	huntDeadline = now + std::chrono::seconds(plannedHuntDurationSeconds);
	huntStarted = now;
	huntStartExperience = player.experience;
	coinGoldAcquired = 0;
	reachedHuntDamageTaken = 0;
	const double exposure = plannedHuntSeconds * std::clamp(activeRegion->combatFraction, 0.0, 1.0);
	const PlayerBotSupplyBudget staticBudget = playerBotSupplyBudget(
	    supplyProfile, activeRegion->expectedDamagePerSecond, activeRegion->combatFraction,
	    plannedHuntSeconds, 0);
	const double staticRate = exposure > 0 ? staticBudget.potionEquivalentDemand / exposure : 0;
	supplyBaseline = PlayerBotHuntSupplyBaseline{
	    player, supplyProfile, now, plannedHuntSeconds, staticRate};
	policy.resetCombatEvidence();
	return true;
}

bool PlayerBotHuntRuntime::insideHuntArea(const Position& position, uint32_t westRange, uint32_t eastRange,
	uint32_t northRange, uint32_t southRange) const
{
	return activeRegion && std::any_of(activeRegion->patrolPoints.begin(), activeRegion->patrolPoints.end(),
		[&position, westRange, eastRange, northRange, southRange](const Position& patrolPoint) {
			const int32_t deltaX = static_cast<int32_t>(patrolPoint.x) - position.x;
			const int32_t deltaY = static_cast<int32_t>(patrolPoint.y) - position.y;
			return position.z == patrolPoint.z && deltaX >= -static_cast<int32_t>(westRange) &&
			       deltaX <= static_cast<int32_t>(eastRange) && deltaY >= -static_cast<int32_t>(northRange) &&
			       deltaY <= static_cast<int32_t>(southRange);
		});
}

PlayerBotHuntPlanningProfile PlayerBotHuntRuntime::planningProfile(PlayerBotHuntPlanningProfile profile) const
{
	profile.challengeFrontier = playerBotSupplyRecoveryChallengeFrontier(policy.challengeFrontier(), supplyRecoveryDegraded);
	profile.supplyRecovery = supplyRecoveryDegraded;
	if (!profile.recoveryLoadoutId) {
		profile.supplyGlobalLearning = policy.supplyGlobalLearning();
		for (PlayerBotSupplyKindProfile& kind : profile.supply.kinds) kind.demand = policy.supplyDemand(kind.kind);
	}
	for (auto& alternative : profile.recoveryAlternatives) alternative = planningProfile(std::move(alternative));
	return profile;
}

PlayerBotEquipmentHuntSummary PlayerBotHuntRuntime::summarizeEquipmentHunts(const std::vector<PlayerBotHuntRegion>& regions,
	bool truncated) const
{
	PlayerBotEquipmentHuntSummary summary;
	summary.lowestThreatRatio = std::numeric_limits<double>::max();
	for (const PlayerBotHuntRegion& region : regions) {
		++summary.evaluatedRegions;
		summary.lowestThreatRatio = std::min(summary.lowestThreatRatio, region.threatRatio);
		if (region.suitable) {
			++summary.suitableRegions;
			summary.bestProjectedExperience = std::max(summary.bestProjectedExperience, region.projectedExperience);
		}
	}
	summary.truncated = truncated;
	if (summary.lowestThreatRatio == std::numeric_limits<double>::max()) summary.lowestThreatRatio = 0;
	return summary;
}

std::optional<PlayerBotHuntRuntimeCooldownCommand> PlayerBotHuntRuntime::dangerObserved(int32_t maximumHealth,
	GameClock::time_point now, GameClock::duration cooldown)
{
	if (!activeRegion || !policy.observeDanger(maximumHealth, now - huntStarted)) return std::nullopt;
	return {{activeRegion->atlasVariantId, cooldown}};
}

std::optional<PlayerBotHuntRuntimeCompletion> PlayerBotHuntRuntime::complete(const PlayerBotHuntRuntimePlayerObservation& player,
	                                                                           GameClock::time_point now,
	                                                                           uint32_t configuredDurationSeconds)
{
	if (!activeRegion) return std::nullopt;
	PlayerBotHuntRuntimeCompletion result;
	result.region = *activeRegion;
	result.durationSeconds = supplyBaseline ? static_cast<uint64_t>(std::max<int64_t>(0,
	    std::chrono::duration_cast<std::chrono::seconds>(now - huntStarted).count())) : 0;
	result.experienceGained = supplyBaseline && player.experience >= huntStartExperience ? player.experience - huntStartExperience : 0;
	result.levelBefore = huntStartLevel;
	result.combat = policy.combatSummary();
	result.coinGoldAcquired = supplyBaseline ? coinGoldAcquired : 0;
	result.reachedHuntDamageTaken = supplyBaseline ? reachedHuntDamageTaken : 0;
	if (supplyBaseline && !activeRegion->recoveryLoadoutId) result.performance = policy.observePerformance(activeRegion->atlasVariantId, activeRegion->atlasRevision,
	    {result.durationSeconds, result.combat.activeSeconds, result.combat.kills, result.experienceGained,
	     activeRegion->projectedExperience, activeRegion->observedCorrection,
	     plannedHuntDurationSeconds ? plannedHuntDurationSeconds : configuredDurationSeconds,
	     result.combat.dangerObserved, result.combat.deathObserved});
	if (supplyBaseline && !activeRegion->recoveryLoadoutId) {
		PlayerBotHuntRegion supplyRegion = *activeRegion;
		supplyRegion.currentHealth = supplyBaseline->player.health;
		supplyRegion.maximumHealth = supplyBaseline->player.maximumHealth;
		supplyRegion.supplyProfile = supplyBaseline->supplyProfile;
		supplyRegion.supplyCapability = supplyBaseline->player.supplyCapability;
		supplyRegion.availableHuntSeconds = supplyBaseline->plannedHuntSeconds;
		supplyRegion.estimatedTravelSeconds = 0;
		supplyRegion.supplyStaticPotionsPerCombatSecond =
		    supplyBaseline->staticPotionsPerCombatSecond;
		const uint64_t supplyDurationSeconds = static_cast<uint64_t>(std::max<int64_t>(0,
		    std::chrono::duration_cast<std::chrono::seconds>(now - supplyBaseline->observedAt).count()));
		result.supplyObservation = policy.observeSupplies(supplyRegion, player.supplyCapability,
		    supplyDurationSeconds, player.health, player.maximumHealth, player.mana, player.potions,
		    player.supplyInterrupted);
		for (const PlayerBotSupplyStock& before : supplyBaseline->player.supplies) {
			const PlayerBotSupplyStock* after = playerBotSupplyStock(player.supplies, before.rule.kind);
			// A weapon-matched kind leaves the stock list once its last unit breaks.
			if (after && after->rule.itemId != before.rule.itemId) continue;
			const uint32_t remaining = after ? after->count : 0;
			// A net stock gain hides any breaks behind newly acquired units;
			// it is not evidence of a zero-break throwing-weapon outing.
			if (before.rule.kind == PlayerBotSupplyKind::ThrowingWeapon && remaining > before.count) continue;
			result.supplyDemand.push_back(policy.observeSupplyDemand(before.rule.kind,
			    before.count > remaining ? before.count - remaining : 0, supplyDurationSeconds, player.supplyInterrupted,
			    before.rule.kind == PlayerBotSupplyKind::ManaPotion ? result.supplyObservation.manaPotionDebt : 0));
		}
	} else {
		result.supplyObservation.calibration = activeRegion->supplyCalibration;
		result.supplyObservation.staticPotionsPerCombatSecond =
		    activeRegion->supplyStaticPotionsPerCombatSecond;
		result.supplyObservation.globalMultiplierBefore = policy.supplyGlobalLearning().multiplier;
		result.supplyObservation.globalMultiplierAfter = policy.supplyGlobalLearning().multiplier;
		result.supplyObservation.globalSamplesBefore = policy.supplyGlobalLearning().samples;
		result.supplyObservation.globalSamplesAfter = policy.supplyGlobalLearning().samples;
		result.supplyObservation.globalReason = "hunt_arrival_not_observed";
		result.supplyObservation.endingHealth = player.health;
		result.supplyObservation.endingMaximumHealth = player.maximumHealth;
		result.supplyObservation.endingMana = player.mana;
		result.supplyObservation.endingMaximumMana = player.supplyCapability.maximumMana;
		result.supplyObservation.reason = activeRegion->recoveryLoadoutId ? "recovery_loadout_static" : "hunt_arrival_not_observed";
		result.performance.evidenceReason = result.supplyObservation.reason;
	}
	result.region.supplyCalibration = result.supplyObservation.calibration;
	if (supplyBaseline && !activeRegion->recoveryLoadoutId) result.challenge = policy.updateChallengeFrontier({result.durationSeconds, player.maximumHealth, player.supplyCapability});
	else result.challenge.frontierBefore = result.challenge.frontierAfter = policy.challengeFrontier();
	activeRegion.reset();
	supplyBaseline.reset();
	policy.resetCombatEvidence();
	return result;
}

std::optional<PlayerBotHuntRuntimeCooldownCommand> PlayerBotHuntRuntime::observeDeath(bool activeCombat,
	GameClock::duration cooldown)
{
	if (activeCombat) policy.observeDeath();
	if (!activeRegion) return std::nullopt;
	return {{activeRegion->atlasVariantId, cooldown}};
}

PlayerBotHuntPatrolOutcome PlayerBotHuntRuntime::patrolTarget() const
{
	PlayerBotHuntPatrolOutcome outcome;
	const auto& points = activeRegion && !activeRegion->patrolPoints.empty() ? activeRegion->patrolPoints : fallbackPatrol;
	if (points.empty()) return outcome;
	outcome.destination = points[patrolIndex % points.size()];
	outcome.waypoint = static_cast<uint32_t>(patrolIndex);
	if (activeRegion) outcome.regionId = activeRegion->id;
	return outcome;
}

PlayerBotHuntPatrolOutcome PlayerBotHuntRuntime::observePatrolNavigation(const PlayerBotNavigationRuntimeOutcome& navigation,
	                                                                      GameClock::time_point now,
	                                                                      uint32_t repeatedStepLimit, uint32_t routeFailureLimit)
{
	PlayerBotHuntPatrolOutcome outcome = patrolTarget();
	if (navigation.destinationReached) {
		resetPatrolFailures();
		const auto& points = activeRegion && !activeRegion->patrolPoints.empty() ? activeRegion->patrolPoints : fallbackPatrol;
		if (points.size() == 1) {
			outcome.command = singleWaypointReached ? PlayerBotHuntPatrolCommand::WaitAtWaypoint :
			                  PlayerBotHuntPatrolCommand::WaypointReached;
			singleWaypointReached = true;
			return outcome;
		}
		if (!points.empty()) patrolIndex = (patrolIndex + 1) % points.size();
		outcome.command = PlayerBotHuntPatrolCommand::WaypointReached;
		outcome.waypoint = static_cast<uint32_t>(patrolIndex);
		return outcome;
	}
	if (navigation.plan.attempted && navigation.plan.result == PlayerBotNavigationResult::NodeLimit &&
	    !navigation.routeUnsafe && !navigation.oscillation && navigation.stepFailureCount < repeatedStepLimit) {
		if (patrolFailureTarget != outcome.destination) resetPatrolFailures();
		patrolFailureTarget = outcome.destination;
		// Missing evidence has its own finite retry budget. It never establishes
		// unreachability, removes a waypoint, or issues a variant cooldown.
		constexpr uint32_t maximumIncompleteAttempts = 3;
		patrolPlanningIncompletes = std::min(patrolPlanningIncompletes + 1, maximumIncompleteAttempts);
		outcome.planningIncompleteAttempts = patrolPlanningIncompletes;
		outcome.reason = "planning_incomplete";
		outcome.retryAfter = std::chrono::milliseconds(1000 * patrolPlanningIncompletes);
		if (patrolPlanningIncompletes == maximumIncompleteAttempts)
			outcome.command = PlayerBotHuntPatrolCommand::PlanningIncomplete;
		return outcome;
	}
	if (navigation.plan.attempted && navigation.routeUnavailable) {
		if (patrolFailureTarget != outcome.destination) resetPatrolFailures();
		patrolFailureTarget = outcome.destination;
		if (patrolRouteFailures++ == 0) patrolFailureStarted = now;
		patrolFailureExpandedNodes += navigation.plan.expandedNodes;
	}
	const bool oscillating = navigation.oscillation.has_value();
	const bool repeatedSteps = navigation.stepFailureCount >= repeatedStepLimit;
	const bool repeatedRoutes = patrolRouteFailures >= routeFailureLimit;
	if (!oscillating && !repeatedSteps && !repeatedRoutes) return outcome;
	outcome.command = PlayerBotHuntPatrolCommand::SkipWaypoint;
	outcome.reason = oscillating ? "position_oscillation" : repeatedSteps ? "repeated_step_failure" : "route_unavailable";
	outcome.stepFailures = navigation.stepFailureCount;
	outcome.routeFailures = patrolRouteFailures;
	outcome.expandedNodes = patrolFailureExpandedNodes;
	outcome.elapsedMs = patrolFailureStarted == GameClock::time_point{} ? 0 : static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(now - patrolFailureStarted).count());
	const size_t circuit = activeRegion ? activeRegion->patrolPoints.size() : 0;
	if (activeRegion && navigation.plan.result == PlayerBotNavigationResult::RiskRejected) {
		// A proved unsafe endpoint invalidates the assessed circuit. Do not treat
		// it as a transient blocker or mutate its original eligibility in place.
		outcome.command = PlayerBotHuntPatrolCommand::RegionExhausted;
		outcome.reason = "endpoint_peak_danger";
		outcome.cooldown = {{activeRegion->atlasVariantId, std::chrono::minutes(10)}};
	} else if (activeRegion && activeRegion->viability.reachableSpawns != 0 && supplyBaseline && circuit > 1 &&
	    patrolWaypointSkips < std::max<size_t>(1, circuit / 4)) {
		// Inside the area, pass over a waypoint without removing it. The circuit
		// keeps its eligibility, and the next lap retries a transient blocker.
		++patrolWaypointSkips;
		patrolIndex = (patrolIndex + 1) % circuit;
	} else if (activeRegion && activeRegion->viability.reachableSpawns != 0) {
		// Eligibility describes the original circuit. Removing even one point
		// invalidates its absence windows; return for service and replan rather
		// than reuse that eligibility for a reduced, potentially blocked patrol.
		outcome.command = PlayerBotHuntPatrolCommand::RegionExhausted;
		outcome.cooldown = {{activeRegion->atlasVariantId, std::chrono::minutes(10)}};
	} else if (activeRegion) {
		activeRegion->patrolPoints.erase(activeRegion->patrolPoints.begin() + patrolIndex);
		if (activeRegion->patrolPoints.empty()) {
			outcome.command = PlayerBotHuntPatrolCommand::RegionExhausted;
			outcome.cooldown = {{activeRegion->atlasVariantId, std::chrono::minutes(10)}};
		} else patrolIndex %= activeRegion->patrolPoints.size();
	} else if (!fallbackPatrol.empty()) patrolIndex = (patrolIndex + 1) % fallbackPatrol.size();
	resetPatrolFailures();
	return outcome;
}

void PlayerBotHuntRuntime::resetPatrolFailures()
{
	patrolRouteFailures = 0;
	patrolPlanningIncompletes = 0;
	patrolFailureExpandedNodes = 0;
	patrolFailureTarget = Position();
	patrolFailureStarted = {};
}

} // namespace playerbot
