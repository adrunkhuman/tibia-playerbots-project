#include "otpch.h"

#include <cstdio>
#include <cstdlib>

#include "playerbot/core/fixture_driver.h"
#include "gameclock.h"

#include "playerbot/nav/approach.h"
#include "playerbot/economy/depot_workflow.h"
#include "playerbot/hunt/regions.h"
#include "playerbot/hunt/region_adapter.h"
#include "playerbot/combat/physical_damage.h"
#include "weapons.h"
#include "playerbot/nav/navigation.h"
#include "playerbot/nav/topology.h"

#include "actions.h"
#include "condition.h"
#include "database.h"
#include "depotchest.h"
#include "game.h"
#include "house.h"
#include "item.h"
#include "monster.h"
#include "monsters.h"
#include "player.h"
#include "tile.h"
#include "teleport.h"
#include "playerbot/core/manager.h"
#include "playerbot/combat/combat_runtime.h"
#include "playerbot/economy/inventory_policy.h"
#include "playerbot/economy/loot_policy.h"
#include "playerbot/hunt/runtime.h"
#include "playerbot/economy/service_workflow.h"
#include "playerbot/combat/survival_runtime.h"
#include "scheduler.h"
#include "stats.h"
#include "playerbot/combat/spell_calibration.h"

extern Actions* g_actions;
extern Game g_game;
extern Monsters g_monsters;

namespace playerbot {

namespace {
	constexpr uint32_t maximumRepeatedNavigationStepFailures = 3;
	constexpr uint32_t maximumCorpseNavigationFailures = 6;
	constexpr uint32_t maximumPatrolRouteFailures = 3;
	constexpr uint32_t depotRestartCheckpointStorage = 50096;
	constexpr uint32_t gameplayFixtureReadyStorage = 50099;
	constexpr Position fixtureDepotPosition(32105, 32195, 8);
	constexpr Position fixtureDepotTilePosition(32105, 32196, 8);
	constexpr Position carlinServiceApproach(32338, 31791, 7);
	constexpr Position mutablePortalDestination(32181, 31794, 8);
	constexpr Position svargrondRecoveryDestination(32232, 31076, 6);
	constexpr Position svargrondRecoverySuppressedPosition(32250, 31136, 7);
	// Must match server/tests/playerbot_traffic.lua.
	constexpr Position passageDeadEnd(60403, 60304, 7);
	constexpr auto passageDwell = std::chrono::seconds(2);
	std::vector<Position> passageGoals(PassageFixture fixture, const std::string& bot)
	{
		if (fixture == PassageFixture::Jam) {
			if (bot == "Bot One") return {Position(60400, 60296, 7)};
			if (bot == "Bot Two") return {passageDeadEnd, Position(60406, 60296, 7)};
			if (bot == "Bot Three") return {passageDeadEnd, Position(60400, 60298, 7)};
			if (bot == "Bot Four") return {passageDeadEnd, Position(60406, 60298, 7)};
		} else if (fixture == PassageFixture::HeadOn) {
			if (bot == "Bot One") return {Position(60413, 60312, 7)};
			if (bot == "Bot Two") return {Position(60401, 60312, 7)};
			if (bot == "Bot Three") return {Position(60400, 60310, 7)};
			if (bot == "Bot Four") return {Position(60414, 60314, 7)};
		}
		return {};
	}
	// deep_hunt_return pins its hunt here; keep it equal to the origin in login.inc and the scenario.
	constexpr Position deepHuntReturnPatrol(32400, 32229, 9);
	bool deepHuntReturnFixture()
	{
		const char* mode = std::getenv("PLAYERBOT_GAMEPLAY_MODE");
		const char* moveCase = std::getenv("PLAYERBOT_DEPOT_MOVE_CASE");
		return mode && moveCase && std::strcmp(mode, "remote_hunt") == 0 && std::strcmp(moveCase, "deep_hunt_return") == 0;
	}
	constexpr std::array<Position, 4> fixtureHuntPatrol = {{
		Position(32084, 32144, 5),
		Position(32103, 32124, 8),
		Position(32117, 32090, 9),
		Position(32103, 32124, 8),
	}};
}

namespace {
	// Only these live fixtures need routing that is not represented by the older
	// CLI aliases. This changes initialization/routing, never survival or offers.
	playerbot::PlayerBotTestPolicy paladinFixturePolicy(playerbot::PlayerBotTestPolicy policy)
	{
		const char* mode = std::getenv("PLAYERBOT_GAMEPLAY_MODE");
		if (!mode) return policy;
		const bool training = std::strcmp(mode, "paladin_spell_training") == 0 ||
	                      std::strcmp(mode, "paladin_first_heal_budget") == 0;
		const bool supply = std::strcmp(mode, "paladin_supply_restock") == 0 ||
		                    std::strcmp(mode, "spear_recovery_income") == 0;
		const bool healing = std::strcmp(mode, "paladin_healing_economy") == 0 ||
		                     std::strcmp(mode, "paladin_mana_healing") == 0 ||
		                     std::strcmp(mode, "paladin_healing_fallback") == 0;
		if (!training && !supply && !healing) return policy;
		policy.progressionEnabled = training || supply;
		policy.continuousGoalSelection = training || supply;
		policy.startInHunt = healing;
		policy.fixedFixtureRoute = healing;
		policy.deferProgressionFixtureInitialization = true;
		return policy;
	}
}

PlayerBotFixtureDriver::PlayerBotFixtureDriver(const PlayerBotTestPolicy& policy) : policy(paladinFixturePolicy(policy))
{
	if (policy.forceRepeatedNavigationStepFailures) forcedNavigationStepFailuresRemaining = maximumRepeatedNavigationStepFailures;
	if (policy.forceCorpseNavigationFailures) forcedNavigationStepFailuresRemaining = maximumCorpseNavigationFailures;
	if (policy.forcePatrolRouteFailures) forcedNavigationPlanFailuresRemaining = maximumPatrolRouteFailures;
}

playerbot::PlayerBotFixtureStorageObservation PlayerBotFixtureDriver::goalLoop(bool engineSelectGoal) const
{
	return {false, engineSelectGoal && policy.progressionEnabled};
}

playerbot::PlayerBotFixtureStorageObservation PlayerBotFixtureDriver::progressionGoalLoop(bool engineSelectGoal) const
{
	return {false, engineSelectGoal && policy.continuousGoalSelection};
}

playerbot::PlayerBotFixtureHuntObservation PlayerBotFixtureDriver::huntObservation() const
{
	// The deep return fixture pins the hunt but keeps the planner-selected depot.
	return {!policy.fixedFixtureRoute && !deepHuntReturnFixture()};
}

std::vector<Position> PlayerBotFixtureDriver::huntPatrol() const
{
	const char* mode = std::getenv("PLAYERBOT_GAMEPLAY_MODE");
	if (mode && (std::strcmp(mode, "paladin_healing_economy") == 0 ||
	             std::strcmp(mode, "paladin_mana_healing") == 0 ||
	             std::strcmp(mode, "paladin_healing_fallback") == 0)) {
		// Stay on the seeded safe tile while normal hunt turns exercise recovery.
		return {Position(32354, 32226, 7)};
	}
	if (deepHuntReturnFixture()) return {deepHuntReturnPatrol};
	if (policy.carlinServiceRouteFixture) return {carlinServiceApproach};
	if (policy.mutablePortalRouteFixture) return {mutablePortalDestination};
	return {fixtureHuntPatrol.begin(), fixtureHuntPatrol.end()};
}

playerbot::PlayerBotFixtureLocalRouteRecovery PlayerBotFixtureDriver::localRouteRecovery() const
{
	return {policy.localRouteRecoveryFixture, svargrondRecoveryDestination, svargrondRecoverySuppressedPosition};
}

std::optional<Position> PlayerBotFixtureDriver::travelSafetyGoal() const
{
	// Keep the same destination across recovery; only ordinary safety/navigation
	// may decide when to approach it. The matching runway is fixture Lua data.
	if (policy.raidTravelFixture) return Position(60208, 60200, 7);
	if (policy.bridgeRouteFixture) {
		// Diagnostic probes may move the goal along the same leg; Lua reads the same variable.
		int x = 32631, y = 31956, z = 7;
		if (const char* goal = std::getenv("PLAYERBOT_BRIDGE_GOAL")) std::sscanf(goal, "%d,%d,%d", &x, &y, &z);
		return Position(static_cast<uint16_t>(x), static_cast<uint16_t>(y), static_cast<uint8_t>(z));
	}
	return std::nullopt;
}

std::optional<playerbot::PlayerBotFixturePassageStep> PlayerBotFixtureDriver::passageStep(const std::string& botName,
	const Position& current, GameClock::time_point now)
{
	const std::vector<Position> goals = passageGoals(policy.passageFixture, botName);
	if (goals.empty()) return std::nullopt;
	const uint32_t count = static_cast<uint32_t>(goals.size());
	PlayerBotFixturePassageStep step{goals[std::min(passageReached, count - 1)], passageReached, count, false, !passageStarted};
	passageStarted = true;
	if (passageReached == count || current != goals[passageReached]) return step;
	if (!passageArrivedAt) {
		passageArrivedAt = now;
		step.reached = passageReached + 1;
		step.arrived = true;
	}
	if (passageReached + 1 == count || now - *passageArrivedAt >= passageDwell) {
		++passageReached;
		passageArrivedAt.reset();
		step.goal = goals[std::min(passageReached, count - 1)];
	}
	return step;
}

Position PlayerBotFixtureDriver::navigationPreflightGoal() const
{
	return fixtureHuntPatrol.front();
}

playerbot::PlayerBotFixtureProviderObservation PlayerBotFixtureDriver::observeProvider(
	bool engineAvailable, uint16_t itemId, bool buying, uint32_t engineInventoryCount) const
{
	const bool suppressed = !buying && policy.suppressSlottedLootSeller && itemId == 2398;
	return {!suppressed && engineAvailable, suppressed ? 0 : engineInventoryCount};
}

playerbot::PlayerBotFixtureProviderObservation PlayerBotFixtureDriver::observeEquipmentOffer(bool engineAvailable) const
{
	return {engineAvailable && policy.equipmentPurchasesEnabled, 0};
}

playerbot::PlayerBotFixtureStorageObservation PlayerBotFixtureDriver::equipmentStorageObservation() const
{
	return {policy.pauseAfterEquipmentStorageRejection, false};
}

playerbot::PlayerBotFixtureRoutePlan PlayerBotFixtureDriver::navigationPlan(uint64_t engineMaximumExpandedNodes,
	                                                                                      bool npcApproach) const
{
	return {(npcApproach && policy.forceNpcApproachRouteFailures) || forcedNavigationPlanFailuresRemaining != 0,
	        engineMaximumExpandedNodes};
}

playerbot::PlayerBotFixtureEngineCommand PlayerBotFixtureDriver::navigationStepCommand()
{
	if (forcedNavigationStepFailuresRemaining == 0) return {};
	--forcedNavigationStepFailuresRemaining;
	return {false, 0};
}

void PlayerBotFixtureDriver::observeNavigationPlan(bool attempted)
{
	if (attempted && forcedNavigationPlanFailuresRemaining != 0) --forcedNavigationPlanFailuresRemaining;
}
playerbot::PlayerBotFixtureStorageObservation PlayerBotFixtureDriver::navigationRecovery(bool routeUnavailable) const
{
	return {routeUnavailable && policy.forceRepeatedNavigationStepFailures && forcedNavigationStepFailuresRemaining != 0, false};
}
void PlayerBotFixtureDriver::resetHuntPlanningRouteFailures() { forcedUnreachable = false; forcedNodeLimit = false; }

playerbot::PlayerBotFixtureRoutePlan PlayerBotFixtureDriver::huntRoutePlan(uint64_t engineMaximumExpandedNodes)
{
	if (policy.forceFirstHuntCandidateUnreachable && !forcedUnreachable) {
		forcedUnreachable = true;
		return {true, engineMaximumExpandedNodes};
	}
	if (policy.forceSecondHuntCandidateNodeLimit && !forcedNodeLimit && forcedUnreachable) {
		forcedNodeLimit = true;
		return {false, 0};
	}
	return {false, engineMaximumExpandedNodes};
}

PlayerBotHuntPlanningObservation PlayerBotFixtureDriver::huntPlanningObservation() const
{
	PlayerBotHuntPlanningObservation observation;
	observation.candidatesAvailable = !policy.forceHuntScopeExhaustion;
	if (!policy.cancelHuntPlanningAtScoreBarrier) return observation;
	observation.cancelAtScoreBarrier = !planningCancelled;
	observation.invalidateCacheRevision = planningCancelled && huntPlanningStarts >= 2 && !planningRevisionInvalidated;
	return observation;
}

void PlayerBotFixtureDriver::observeHuntPlanning(const PlayerBotHuntRuntimeOutcome& outcome)
{
	if (outcome.command == PlayerBotHuntRuntimeCommand::PlanningStarted) ++huntPlanningStarts;
	if (outcome.command == PlayerBotHuntRuntimeCommand::PlanningCancelled) planningCancelled = true;
	if (outcome.staleRevision) planningRevisionInvalidated = true;
}

void PlayerBotFixtureDriver::beginDelayedInitialization()
{
	delayedInitializationPending = policy.magicTrainingFixture || policy.deferProgressionFixtureInitialization;
}
playerbot::PlayerBotFixtureInitialization PlayerBotFixtureDriver::delayedInitializationStatus(Player& player)
{
	if (!delayedInitializationPending) return PlayerBotFixtureInitialization::NotPending;
	if (policy.deferProgressionFixtureInitialization) {
		int32_t ready = -1;
		player.getStorageValue(gameplayFixtureReadyStorage, ready);
		if (ready == 2) { delayedInitializationPending = false; return PlayerBotFixtureInitialization::Cancelled; }
		if (ready != 1) return PlayerBotFixtureInitialization::Waiting;
	}
	delayedInitializationPending = false;
	return PlayerBotFixtureInitialization::Ready;
}
playerbot::PlayerBotFixtureStorageObservation PlayerBotFixtureDriver::depotRestartObservation(Player& player,
	DepotRestartCheckpoint checkpoint)
{
	if (policy.depotRestartCheckpoint != checkpoint) return {};
	int32_t consumed = -1;
	if (player.getStorageValue(depotRestartCheckpointStorage, consumed) && consumed == 1) return {};
	player.addStorageValue(depotRestartCheckpointStorage, 1);
	return {true, false};
}

playerbot::PlayerBotFixtureDepotEndpoint PlayerBotFixtureDriver::depotEndpoint() const
{
	return {policy.fixedFixtureRoute, fixtureDepotPosition, fixtureDepotPosition, fixtureDepotTilePosition, 0, 0};
}
playerbot::PlayerBotFixtureEngineCommand PlayerBotFixtureDriver::depotMoveCommand(uint8_t requestedCount) const
{
	return {true, static_cast<uint8_t>(policy.depotMoveFixture == DepotMoveFixture::Partial && requestedCount > 1 ? requestedCount - 1 : requestedCount)};
}

void PlayerBotFixtureDriver::prepareDepotMoveDestination(DepotChest& chest) const
{
	if (policy.depotMoveFixture == DepotMoveFixture::Rejected) chest.setMaxDepotItems(chest.getItemHoldingCount());
}

playerbot::PlayerBotFixtureEngineCommand PlayerBotFixtureDriver::equipmentPurchaseCommand() const
{
	return {!policy.forceEquipmentPurchaseRejected, 1};
}

playerbot::PlayerBotFixtureStorageObservation PlayerBotFixtureDriver::equipmentPurchaseCompletion(Player& player) const
{
	if (policy.toolReplenishmentFixture) {
		const Cylinder& inventory = player;
		if (inventory.getItemTypeCount(ropeItemId) != 1 || inventory.getItemTypeCount(2554) != 1) return {};
		player.addStorageValue(gameplayFixtureReadyStorage, -1);
		return {true, false};
	}
	if (!policy.equipmentPurchaseFixture) return {};
	player.addStorageValue(gameplayFixtureReadyStorage, -1);
	return {true, false};
}
uint64_t PlayerBotFixtureDriver::observedMagicTrainingMana(uint64_t engineObservation) const
{
	return policy.forceMagicTrainingVerificationFailure ? engineObservation + 1 : engineObservation;
}

std::vector<playerbot::PlayerBotFixtureEvent> PlayerBotFixtureDriver::runAdaptiveChallenge(Player& player)
{
	if (!policy.adaptiveChallengeFixture || adaptiveChallengeRun) return {};
	adaptiveChallengeRun = true;
	std::vector<PlayerBotFixtureEvent> events;
	PlayerBotHuntPolicy adaptivePolicy;
	auto evidence = [&](double seconds, uint32_t kills, uint32_t recoveries, bool death = false) {
		adaptivePolicy.resetCombatEvidence();
		adaptivePolicy.observeCombat({seconds != 0, seconds, player.getMaxHealth(), player.getMaxHealth(),
		                              player.getMana(), player.getMaxMana(), 1});
		for (uint32_t i = 0; i < kills; ++i) adaptivePolicy.observeKill();
		for (uint32_t i = 0; i < recoveries; ++i) adaptivePolicy.observeRecovery(true);
		if (death) adaptivePolicy.observeDeath();
		const auto update = adaptivePolicy.updateChallengeFrontier({300, player.getMaxHealth()});
		std::ostringstream fields;
		fields << std::fixed << std::setprecision(3) << "\"result\":" << jsonString(playerBotHuntChallengeResultName(update.result))
		       << ",\"reason\":\"adaptive_challenge_fixture\",\"frontier_before\":" << update.frontierBefore
		       << ",\"frontier_after\":" << update.frontierAfter << ",\"hold_qualifying_hunts\":" << static_cast<uint16_t>(update.qualifyingHuntsToHold)
		       << ",\"active_combat_seconds\":" << update.combat.activeSeconds << ",\"active_combat_uptime\":" << update.activeCombatUptime
		       << ",\"kills\":" << update.combat.kills << ",\"minimum_active_combat_seconds\":" << update.minimumActiveCombatSeconds
		       << ",\"minimum_kills\":" << update.minimumKills << ",\"minimum_health\":" << (update.combat.minimumHealth == std::numeric_limits<int32_t>::max() ? 0 : update.combat.minimumHealth)
		       << ",\"p10_health_percent\":" << static_cast<uint16_t>(update.combat.p10HealthPercent)
		       << ",\"minimum_mana\":" << (update.combat.minimumMana == std::numeric_limits<uint32_t>::max() ? 0 : update.combat.minimumMana)
		       << ",\"p10_mana_percent\":" << static_cast<uint16_t>(update.combat.p10ManaPercent)
		       << ",\"verified_recoveries\":" << update.verifiedRecoveries
		       << ",\"potion_recoveries_per_active_minute\":" << update.potionRecoveriesPerActiveMinute
		       << ",\"retreat\":false,\"danger\":" << (update.combat.dangerObserved ? "true" : "false")
		       << ",\"death\":" << (update.combat.deathObserved ? "true" : "false");
		events.push_back({"hunt_challenge_frontier", fields.str()});
	};
	adaptivePolicy.resetCombatEvidence();
	adaptivePolicy.observeCombat({false, 30, player.getMaxHealth(), player.getMaxHealth(),
	                              player.getMana(), player.getMaxMana(), 1});
	const double idle = adaptivePolicy.combatSummary().activeSeconds;
	adaptivePolicy.observeCombat({true, 30, player.getMaxHealth(), player.getMaxHealth(),
	                              player.getMana(), player.getMaxMana(), 1});
	const double active = adaptivePolicy.combatSummary().activeSeconds;
	evidence(0, 0, 0); evidence(60, 0, 0); evidence(60, 3, 0); evidence(60, 3, 0); evidence(60, 3, 3);
	evidence(60, 3, 0); evidence(60, 3, 0); evidence(60, 3, 1); evidence(0, 0, 0, true);
	const Item* weapon = player.getWeapon(true);
	const PlayerBotCombatProfile profile{player.getLevel(), player.getMaxHealth(), player.getArmor(), player.getDefense(), weapon ? weapon->getAttack() : 7, weapon ? player.getWeaponSkill(weapon) : player.getSkillLevel(SKILL_FIST), player.getAttackFactor()};
	PlayerBotHuntRegion current, equipped;
	PlayerBotHuntRegionPlanner planner;
	const PlayerBotHuntRegionScan scan = planner.beginScan(player);
	const uint32_t duration = 300;
	if (!scan.candidateIndices.empty()) {
		const auto before = playerBotHuntPlanningProfile(player, profile, adaptivePolicy.challengeFrontier());
		PlayerBotCombatProfile upgraded = profile;
		upgraded.armor += 20;
		const auto after = playerBotHuntPlanningProfile(player, upgraded, adaptivePolicy.challengeFrontier());
		current = planner.score(player, before, scan.revision, scan.candidateIndices.front(), {},
		                       adaptivePolicy.regionPerformance(), duration).region;
		equipped = planner.score(player, after, scan.revision, scan.candidateIndices.front(), {},
		                        adaptivePolicy.regionPerformance(), duration).region;
	}
	const PlayerBotRecoveryPrediction recovery = playerBotPredictRecovery(playerBotHuntPlanningProfile(player, profile, adaptivePolicy.challengeFrontier()), 30);
	const uint32_t knightRouteReserve = recoveryPotionRouteReserve(4, 1000, 500);
	const uint32_t rookRouteReserve = recoveryPotionRouteReserve(0, 1000, 500);
	const uint32_t highHealthRouteReserve = recoveryPotionRouteReserve(4, 3000, 500);
	const uint32_t highHealthRestockTarget = recoveryPotionRestockTargetForReserve(highHealthRouteReserve);
	PlayerBotLootInventorySnapshot cargo;
	cargo.freeCapacity = 900;
	cargo.containers.push_back({&cargo, 1988, 2854, 1, 20, 0});
	cargo.cargo.push_back({&cargo, 1, 1, 1, 0, 10000, 900, true, 0, &cargo, false, true, 1});
	PlayerBotLootItemSnapshot incoming;
	incoming.count = 1;
	incoming.unitWeight = 1000;
	incoming.unitValue = 100;
	const bool netValueLossRejected = !PlayerBotLootPolicy(0).replacementFor(incoming, cargo).viable;
	incoming.currency = true;
	const bool currencyPriorityOverride = PlayerBotLootPolicy(0).replacementFor(incoming, cargo).viable;
	const PlayerBotInventoryPolicy::SellValues noSellValues;
	const PlayerBotInventoryPolicy fixtureInventory(noSellValues, [](const Player&, const Item&) { return false; });
	const uint32_t currencyWeight = fixtureInventory.currencyInventoryWeight(player);
	const uint32_t effectiveCapacity = fixtureInventory.effectiveFreeCapacity(player);
	const bool currencyExcludedFromHuntCapacity = currencyWeight != 0 &&
		fixtureInventory.huntFreeCapacity(player) == static_cast<uint64_t>(effectiveCapacity) + currencyWeight;
	PlayerBotServiceWorkflow service;
	PlayerBotServiceObservation serviceObservation;
	serviceObservation.currentPosition = Position(1, 1, 7);
	serviceObservation.shops.push_back({1, serviceObservation.currentPosition, {{7618, 10, 0, 0}}});
	serviceObservation.providers.emplace(1, PlayerBotServiceProviderObservation{true, true, true, true});
	serviceObservation.inventoryCounts.emplace(7618, 0);
	serviceObservation.freeCapacity = 100000;
	serviceObservation.money = 2000;
	serviceObservation.supplies.push_back({PlayerBotSupplyKind::HealthPotion, 7618, 100, 1, 150});
	serviceObservation.maximumAttempts = 3;
	const PlayerBotServiceCommand largeRestock = service.advance(
		serviceObservation, PlayerBotEconomyCatalog{}, PlayerBotDispositionPolicy{});
	const bool largeRestockBatched = largeRestock.type == PlayerBotServiceCommandType::Buy && largeRestock.amount == 100;
	PlayerBotSurvivalSnapshot carriedFood;
	carriedFood.foodCount = preferredFoodCount;
	carriedFood.foodInventoryCount = preferredFoodCount;
	carriedFood.foodItemId = 2666;
	carriedFood.foodClientId = 2666;
	carriedFood.canDoAction = true;
	PlayerBotSurvivalRuntime foodRuntime;
	const bool preferredFoodConsumed = foodRuntime.decideFood(carriedFood, GameClock::now()).type ==
	                                   PlayerBotSurvivalCommandType::UseFood;
	PlayerBotSurvivalSnapshot noFood;
	noFood.canDoAction = true;
	PlayerBotSurvivalRuntime noFoodRuntime;
	const bool missingFoodIgnored = noFoodRuntime.decideFood(noFood, GameClock::now()).type ==
	                                PlayerBotSurvivalCommandType::None;
	PlayerBotLootInventorySnapshot foodInventory;
	foodInventory.heldFood = preferredFoodCount - 1;
	PlayerBotLootItemSnapshot corpseFood;
	corpseFood.itemId = 2666;
	corpseFood.clientId = 2666;
	corpseFood.count = 1;
	corpseFood.availableCount = 1;
	corpseFood.unitWeight = 200;
	corpseFood.food = true;
	const PlayerBotLootSelection foodSelection = PlayerBotLootPolicy(preferredFoodCount).select({corpseFood}, foodInventory, {});
	const bool foodReplenishedAfterEating = foodSelection.result == PlayerBotLootSelectionResult::Selected && foodSelection.item.count == 1;
	PlayerBotHuntRegion lowerScore; lowerScore.score = 10; lowerScore.suitable = lowerScore.reachable = true;
	PlayerBotHuntRegion higherScore; higherScore.score = 1000; higherScore.suitable = higherScore.reachable = true;
	PlayerBotCombatRuntime targeting({});
	std::vector<PlayerBotTraversalCandidate> targets = {
		{{1, Position(1, 0, 7), "passive"}, {}, false},
		{{2, Position(4, 0, 7), "attacker"}, {}, true},
	};
	const auto preferredTarget = targeting.selectTraversalAttack(std::move(targets), Position(0, 0, 7), GameClock::now());
	std::vector<PlayerBotHuntRegion> exhausted(1); exhausted.front().suitable = true;
	std::ostringstream fields;
	fields << std::fixed << std::setprecision(2) << "\"recovery_total\":" << recovery.totalMinimumHealing << ",\"recovery_spell_legal\":" << (recovery.lightHealingLegal ? "true" : "false") << ",\"recovery_spell_casts\":" << recovery.spellCasts << ",\"equipment_pressure_before\":" << current.threatRatio << ",\"equipment_pressure_after\":" << equipped.threatRatio << ",\"idle_observed_seconds\":" << idle << ",\"active_observed_seconds\":" << active << ",\"higher_score_preferred\":" << (playerBotPreferHuntRegion(higherScore, lowerScore) ? "true" : "false") << ",\"closest_target_preferred\":" << (preferredTarget && preferredTarget->target.id == 1 ? "true" : "false") << ",\"wounded_lethal\":" << (playerBotPredictedLethal(40, 40) ? "true" : "false") << ",\"zero_health_lethal\":" << (playerBotPredictedLethal(0, 0) ? "true" : "false") << ",\"helper_scope_exhausted\":" << (playerBotHuntScopeExhausted(exhausted) ? "true" : "false") << ",\"knight_route_reserve\":" << knightRouteReserve << ",\"rook_route_reserve\":" << rookRouteReserve << ",\"high_health_route_reserve\":" << highHealthRouteReserve << ",\"high_health_restock_target\":" << highHealthRestockTarget << ",\"net_value_loss_rejected\":" << (netValueLossRejected ? "true" : "false") << ",\"currency_priority_override\":" << (currencyPriorityOverride ? "true" : "false") << ",\"currency_hunt_capacity_excluded\":" << (currencyExcludedFromHuntCapacity ? "true" : "false") << ",\"large_restock_batched\":" << (largeRestockBatched ? "true" : "false") << ",\"preferred_food_consumed\":" << (preferredFoodConsumed ? "true" : "false") << ",\"missing_food_ignored\":" << (missingFoodIgnored ? "true" : "false") << ",\"food_replenished_after_eating\":" << (foodReplenishedAfterEating ? "true" : "false");
	events.push_back({"adaptive_challenge_fixture", fields.str()});
	// Exercise the real bounded scoring session and runtime selection with
	// deterministic candidate facts, not an authored live hunt list.
	for (const auto& [potions, duration] : {std::pair<uint32_t, uint32_t>{2, 900}, {10, 900}, {2, 1500}}) {
		PlayerBotHuntRuntime runtime(std::vector<Position>{});
		PlayerBotHuntRuntimePlanningInput input;
		input.player.health = input.player.maximumHealth = 200;
		input.player.potions = potions;
		input.huntDurationSeconds = duration;
		input.start.emplace();
		input.start->scan.candidateCount = 2;
		input.start->scan.candidateIndices = {0, 1};
		input.start->profile.currentHealth = 200;
		const auto now = GameClock::now();
		runtime.advancePlanning(input, now);
		const auto work = runtime.advancePlanning(input, now);
		std::vector<PlayerBotHuntRuntimeScoreObservation> scores;
		for (const auto& candidate : work.scoreWork) {
			PlayerBotHuntRegion region;
			region.atlasVariantId = candidate.candidateIndex + 1;
			region.suitable = region.reachable = true;
			region.experiencePerMinute = candidate.candidateIndex == 0 ? 10 : 100;
			region.expectedDamagePerSecond = candidate.candidateIndex == 0 ? 0.1 : 1;
			region.combatFraction = 0.5;
			region.supplyProfile.potions = potions;
			region.supplyProfile.potionHealing = 125;
			region.reconcileTravel(duration, 0, 1);
			scores.push_back({candidate.candidateIndex, true, true, true, std::move(region)});
		}
		runtime.completeScoreWork(scores, 0);
		const auto selected = runtime.advancePlanning(input, now);
		std::ostringstream supply;
		supply << "\"source\":\"synthetic_runtime_candidates\",\"potions\":" << potions
		       << ",\"duration_seconds\":" << duration
		       << ",\"easy_expected_potions\":" << (scores.size() == 2 ? scores[0].region.supplyBudget.expectedPotions : -1)
		       << ",\"costly_expected_potions\":" << (scores.size() == 2 ? scores[1].region.supplyBudget.expectedPotions : -1)
		       << ",\"easy_budget_fits\":" << (scores.size() == 2 && scores[0].region.supplyBudget.fits ? "true" : "false")
		       << ",\"costly_budget_fits\":" << (scores.size() == 2 && scores[1].region.supplyBudget.fits ? "true" : "false")
		       << ",\"selection_rule\":" << jsonString(selected.selectedRegion ? playerBotHuntSelectionRule(*selected.selectedRegion) : "none")
		       << ",\"scored_candidates\":" << scores.size()
		       << ",\"selected_variant\":" << (selected.selectedRegion ? selected.selectedRegion->atlasVariantId : 0)
		       << ",\"budget_fits\":" << (selected.selectedRegion && selected.selectedRegion->supplyBudget.fits ? "true" : "false")
		       << ",\"expected_potions\":" << (selected.selectedRegion ? selected.selectedRegion->supplyBudget.expectedPotions : -1);
		events.push_back({"supply_budget_fixture", supply.str()});
	}
	return events;
}

void PlayerBotFixtureDriver::runMultibotLifecycleProbe(Player& player, bool recovered,
                                                                   std::function<bool()> queuedTurn)
{
	// Only the mounted two-bot fixture enables dispatcher-side manager intervention.
	const char* mode = std::getenv("PLAYERBOT_MULTIBOT_CASE");
	if (!mode || player.getName() != "Bot One") return;
	const bool queuedDeath = std::strcmp(mode, "queued_death") == 0;
	const bool pvpRemoval = std::strcmp(mode, "pvp_remove") == 0;
	if ((queuedDeath || pvpRemoval) && !recovered) {
		const uint32_t guid = player.getGUID();
		std::cout << "PLAYERBOT_MULTIBOT " << (pvpRemoval ? "PVP_REMOVE" : "QUEUED_DEATH") << "_ARMED" << std::endl;
		g_scheduler.addEvent(createSchedulerTask(3500, ([guid, pvpRemoval, turn = std::move(queuedTurn)] {
			Player* victim = g_game.getPlayerByGUID(guid);
			Player* attacker = g_game.getPlayerByName("Bot Two");
			if (!victim || !victim->isPlayerBot() || !attacker || !attacker->isPlayerBot() || victim->isDead()) {
				std::cout << "PLAYERBOT_MULTIBOT DEATH_PROBE_FAILED" << std::endl;
				return;
			}
			Tile* tile = victim->getTile();
			const Position position = victim->getPosition();
			const bool protectedZone = tile->hasFlag(TILESTATE_PROTECTIONZONE);
			const bool noPvpZone = tile->hasFlag(TILESTATE_NOPVPZONE);
			const bool originalPvpZone = tile->hasFlag(TILESTATE_PVPZONE);
			if (pvpRemoval) {
				tile->resetFlag(TILESTATE_PROTECTIONZONE);
				tile->resetFlag(TILESTATE_NOPVPZONE);
				tile->setFlag(TILESTATE_PVPZONE);
			}
			// A dispatcher task already waiting before executeDeath reproduces the
			// fatal-health/engine-death gap without changing production scheduling.
			g_dispatcher.addTask(createTask(([guid, turn] {
				Player* pending = g_game.getPlayerByGUID(guid);
				std::cout << "PLAYERBOT_MULTIBOT "
				          << (pending && pending->isDead() && turn() ? "DEAD_TURN_PASS" : "DEAD_TURN_FAIL") << std::endl;
			})));
			victim->drainHealth(attacker, victim->getHealth());
			if (!pvpRemoval) return;
			// executeDeath was enqueued by drainHealth; this cleanup runs after it.
			g_dispatcher.addTask(createTask(([guid, position, protectedZone, noPvpZone, originalPvpZone] {
				if (Tile* original = g_game.map.getTile(position)) {
					if (!originalPvpZone) original->resetFlag(TILESTATE_PVPZONE);
					if (protectedZone) original->setFlag(TILESTATE_PROTECTIONZONE);
					if (noPvpZone) original->setFlag(TILESTATE_NOPVPZONE);
				}
				Player* restored = g_game.getPlayerByGUID(guid);
				if (!restored || restored->isRemoved() || restored->isDead()) {
					std::cout << "PLAYERBOT_MULTIBOT PVP_RESTORED_FAIL" << std::endl;
					return;
				}
				std::cout << "PLAYERBOT_MULTIBOT PVP_RESTORED_PASS" << std::endl;
				g_scheduler.addEvent(createSchedulerTask(1000, ([guid] {
					Player* bot = g_game.getPlayerByGUID(guid);
					const bool removed = bot && g_game.removeCreature(bot);
					std::cout << "PLAYERBOT_MULTIBOT " << (removed ? "PVP_REMOVE_PASS" : "PVP_REMOVE_FAIL") << std::endl;
				})));
			})));
		})));
		return;
	}
	const bool pending = std::strcmp(mode, "cancel_pending") == 0;
	const bool recovering = std::strcmp(mode, "cancel_recovery") == 0;
	if (!pending && !recovering && std::strcmp(mode, "remove_manager") != 0) return;

	uint32_t guid = player.getGUID();
	if (pending) {
		DBResult_ptr result = Database::getInstance().storeQuery(
			"SELECT `players`.`id` FROM `player_bots` JOIN `players` ON `players`.`id` = `player_bots`.`player_id` "
			"WHERE `players`.`name` = 'Bot Two' AND `players`.`deletion` = 0 LIMIT 1");
		if (!result) {
			std::cout << "PLAYERBOT_MULTIBOT CANCEL_PENDING_LOOKUP_FAILED" << std::endl;
			return;
		}
		guid = result->getNumber<uint32_t>("id");
	}
	const char* label = pending ? "CANCEL_PENDING" : recovering ? "CANCEL_RECOVERY" : "REMOVE_MANAGER";
	std::cout << "PLAYERBOT_MULTIBOT " << label << "_ARMED " << guid << std::endl;
	auto removeFixture = [guid, label] {
		const bool removed = g_playerBots.remove(guid);
		const bool absent = !g_playerBots.remove(guid);
		std::cout << "PLAYERBOT_MULTIBOT " << label
		          << (removed && absent ? "_PASS " : "_FAIL ") << guid << std::endl;
	};
	g_scheduler.addEvent(createSchedulerTask(pending ? 100 : recovering ? 5000 : 3500, std::move(removeFixture)));
}

std::vector<playerbot::PlayerBotFixtureEvent> PlayerBotFixtureDriver::runDoorPassagesContract(Player& player)
{
	if (!policy.doorPassagesFixture || !g_actions) return {};

	// Combat's condition list is private. Reconstruct the loader's delayed
	// condition from its retained metadata, then exercise the real clone/add/
	// merge/remove APIs synchronously. Never replace pre-existing player state.
	const auto conditionContract = [&player]() {
		const MonsterType* type = g_monsters.getMonsterType("Poison Spider");
		const spellBlock_t* attack = type && type->info.attackSpells.size() == 1 ? &type->info.attackSpells.front() : nullptr;
		const PlayerBotDamageCondition metadata = attack ? attack->damageCondition : PlayerBotDamageCondition{};
		const bool loaded = attack && attack->isMelee && !attack->conditionOnly &&
		    metadata.type == CONDITION_POISON && metadata.id == CONDITIONID_COMBAT && metadata.subId == 0 &&
		    metadata.maximumTotal == 30 && metadata.start == 0 && metadata.tickMs == 4000;
		PlayerBotDamageRates crowd;
		if (attack) {
			PlayerBotDamageRates single;
			single.addAttack((std::abs(attack->minCombatValue) + std::abs(attack->maxCombatValue)) / 2.0,
			    attack->chance, attack->speed, attack->conditionOnly, metadata);
			for (unsigned i = 0; i < 4; ++i) crowd.merge(single);
		}

		uint32_t applications = 0;
		int32_t engineTotal = 0;
		int32_t strongestTick = 0;
		bool merged = false, delayedNoDamage = false, cleaned = false;
		if (loaded && !player.getCondition(CONDITION_POISON, CONDITIONID_COMBAT, 0)) {
			ConditionDamage semantic(CONDITIONID_COMBAT, CONDITION_POISON, false, metadata.subId, false);
			semantic.setParam(CONDITION_PARAM_MINVALUE, metadata.maximumTotal);
			semantic.setParam(CONDITION_PARAM_MAXVALUE, metadata.maximumTotal);
			semantic.setParam(CONDITION_PARAM_STARTVALUE, metadata.start);
			semantic.setParam(CONDITION_PARAM_TICKINTERVAL, metadata.tickMs);
			semantic.setParam(CONDITION_PARAM_DELAYED, 1);
			const int32_t healthBefore = player.getHealth();
			Condition* first = nullptr;
			merged = true;
			for (unsigned i = 0; i < 4; ++i) {
				const bool applied = player.addCondition(semantic.clone()); // addCondition owns the clone, even on failure.
				Condition* current = player.getCondition(CONDITION_POISON, CONDITIONID_COMBAT, 0);
				applications += applied;
				if (!i) first = current;
				merged = merged && applied && current && current == first;
				if (current) {
					auto* damage = static_cast<ConditionDamage*>(current);
					engineTotal = damage->getTotalDamage();
					strongestTick = damage->getParam(CONDITION_PARAM_STARTVALUE);
					merged = merged && engineTotal == 30 && damage->getParam(CONDITION_PARAM_DELAYED) == 1 &&
					    damage->getParam(CONDITION_PARAM_TICKINTERVAL) == 4000;
				}
			}
			delayedNoDamage = applications == 4 && player.getHealth() == healthBefore;
			// No dispatcher yield or condition tick occurs before cleanup. Remove
			// up to all four injected copies, even if merging regresses.
			for (unsigned i = 0; i < 4; ++i) {
				Condition* current = player.getCondition(CONDITION_POISON, CONDITIONID_COMBAT, 0);
				if (!current) break;
				player.removeCondition(current, true);
			}
			cleaned = !player.getCondition(CONDITION_POISON, CONDITIONID_COMBAT, 0) && player.getHealth() == healthBefore;
		}
		std::ostringstream fields;
		fields << std::boolalpha << "\"loaded\":" << loaded << ",\"type\":" << metadata.type
		       << ",\"id\":" << metadata.id << ",\"sub_id\":" << metadata.subId
		       << ",\"total\":" << metadata.maximumTotal << ",\"start\":" << metadata.start << ",\"tick_ms\":" << metadata.tickMs
		       << ",\"condition_dps\":" << metadata.damagePerSecond() << ",\"strongest_tick\":" << strongestTick
		       << ",\"applications\":" << applications << ",\"same_key_merged\":" << merged << ",\"engine_total\":" << engineTotal
		       << ",\"delayed_no_damage\":" << delayedNoDamage << ",\"cleaned\":" << cleaned
		       << ",\"modeled_condition_keys\":" << crowd.conditions.size() << ",\"modeled_direct_dps\":" << crowd.direct
		       << ",\"modeled_condition_dps\":" << crowd.total() - crowd.direct;
		return fields.str();
	}();

	const auto physicalContract = [] {
		bool flags = true, incoming = true, outgoing = true, contention = true;
		uint32_t checked = 0;
		for (bool ranged : {false, true}) for (uint32_t level : {8U, 21U}) {
			PlayerBotCombatProfile profile{level, 185 + static_cast<int32_t>(level - 8) * (ranged ? 10 : 15),
			    13, 21, ranged ? 25 : 15, ranged ? 40 : 20, 1.0f};
			profile.sustainedDefense = 10;
			profile.blockedByShield = !ranged;
			profile.hitChance = ranged ? 76 : 100;
			for (const char* name : {"Troll", "Rotworm", "Cyclops"}) {
				const MonsterType* type = g_monsters.getMonsterType(name);
				if (!type || type->info.attackSpells.size() != 1) { flags = false; continue; }
				const auto& attack = type->info.attackSpells.front();
				flags = flags && attack.isMelee && attack.blocksArmor && attack.blocksShield;
				const auto rates = PlayerBotHuntRegionAdapter::damageRates(profile, name);
				const auto fight = PlayerBotHuntRegionAdapter::fightEstimate(profile, name, type->info.healthMax);
				const double rate = attack.chance / 100.0 * 1000.0 / attack.speed;
				const int32_t maximum = std::abs(attack.maxCombatValue);
				incoming = incoming && std::abs(rates.total() - rate *
				    playerBotExpectedPhysicalHit(0, maximum, 13, 10)) < 1e-9;
				const int32_t maximumHit = Weapons::getMaxWeaponDamage(level, profile.attackSkill, profile.attack, 1);
				const double playerDps = playerBotExpectedPhysicalHit(ranged ? static_cast<int32_t>(std::ceil(level * 0.2)) : 0,
				    maximumHit, type->info.armor, ranged ? 0 : type->info.defense) * profile.hitChance / 100.0 / 2;
				outgoing = outgoing && playerDps > 0 && std::abs(fight.fightSeconds - type->info.healthMax / playerDps) < 1e-8;
				PlayerBotDamageRates crowd;
				for (int i = 0; i < 5; ++i) crowd.merge(rates);
				contention = contention && crowd.total() >= rates.total() * 5 - 1e-9;
				++checked;
			}
		}
		std::ostringstream fields;
		fields << std::boolalpha << "\"profiles\":4,\"checked_fights\":" << checked
		       << ",\"loaded_physical_flags\":" << flags << ",\"incoming_matches\":" << incoming
		       << ",\"outgoing_matches\":" << outgoing << ",\"shared_shield_contention\":" << contention;
		return fields.str();
	}();

	constexpr Position origin(65000, 65000, 7);
	constexpr uint16_t ordinaryDoorId = 1210;
	constexpr uint16_t levelDoorId = 1227;
	constexpr uint16_t windowId = 6440;
	constexpr uint16_t fixtureActionId = 65000;
	constexpr uint16_t fixtureUniqueId = 65001;
	constexpr uint16_t unregisteredActionId = 65002;
	std::vector<Position> fixtureTiles;
	auto cleanup = [&fixtureTiles]() {
		for (const Position& position : fixtureTiles) g_game.map.removeTile(position);
		PlayerBotTopology::instance().build(g_game.map);
		PlayerBotHuntRegionPlanner::rebuildAtlas();
	};
	auto boolField = [](bool value) { return value ? "true" : "false"; };

	uint16_t groundId = 0;
	for (size_t itemIndex = 1; itemIndex < Item::items.size(); ++itemIndex) {
		const uint16_t itemId = static_cast<uint16_t>(itemIndex);
		const ItemType& type = Item::items[itemId];
		if (type.isGroundTile() && !type.blockSolid) {
			groundId = itemId;
			break;
		}
	}
	bool mapReady = groundId != 0;
	for (uint16_t x = 0; mapReady && x < 5; ++x) {
		for (uint16_t y = 0; y < 3; ++y) {
			const Position position(origin.x + x, origin.y + y, origin.z);
			if (g_game.map.getTile(position)) {
				mapReady = false;
				break;
			}
			auto* tile = new DynamicTile(position.x, position.y, position.z);
			tile->internalAddThing(Item::CreateItem(groundId));
			g_game.map.setTile(position, tile);
			fixtureTiles.push_back(position);
		}
	}

	const Position upperLanding(origin.x + 1, origin.y + 1, origin.z - 1);
	if (mapReady && !g_game.map.getTile(upperLanding)) {
		auto* tile = new DynamicTile(upperLanding.x, upperLanding.y, upperLanding.z);
		tile->internalAddThing(Item::CreateItem(groundId));
		g_game.map.setTile(upperLanding, tile);
		fixtureTiles.push_back(upperLanding);
	} else {
		mapReady = false;
	}

	const Position fixedSource(origin.x + 6, origin.y + 1, origin.z);
	const Position fixedNeighbor(origin.x + 7, origin.y + 1, origin.z);
	const Position fixedUpper(origin.x + 7, origin.y + 1, origin.z - 1);
	uint16_t fixedHeightId = 0;
	for (size_t index = 1; index < Item::items.size(); ++index) {
		const ItemType& type = Item::items[index];
		if (type.hasHeight && !type.moveable && !type.blockSolid && !type.isGroundTile()) {
			fixedHeightId = static_cast<uint16_t>(index);
			break;
		}
	}
	Item* upperDoor = nullptr;
	for (const Position& position : {fixedSource, fixedNeighbor, fixedUpper}) {
		if (!mapReady || !fixedHeightId || g_game.map.getTile(position)) { mapReady = false; break; }
		auto* tile = new DynamicTile(position.x, position.y, position.z);
		tile->internalAddThing(Item::CreateItem(groundId));
		g_game.map.setTile(position, tile);
		fixtureTiles.push_back(position);
	}
	if (mapReady) {
		for (int count = 0; count < 3; ++count)
			g_game.map.getTile(fixedSource)->internalAddThing(Item::CreateItem(fixedHeightId));
		upperDoor = Item::CreateItem(ordinaryDoorId);
		if (upperDoor) g_game.map.getTile(fixedUpper)->internalAddThing(upperDoor);
		else mapReady = false;
	}

	const Position teleportSource(origin.x + 9, origin.y + 1, origin.z);
	const Position teleportEntry(origin.x + 10, origin.y + 1, origin.z);
	const Position teleportUpper(origin.x + 10, origin.y + 1, origin.z - 1);
	const Position teleportExit(origin.x + 12, origin.y + 1, origin.z);
	for (const Position& position : {teleportSource, teleportEntry, teleportUpper, teleportExit}) {
		if (!mapReady || g_game.map.getTile(position)) { mapReady = false; break; }
		auto* tile = new DynamicTile(position.x, position.y, position.z);
		tile->internalAddThing(Item::CreateItem(groundId));
		g_game.map.setTile(position, tile);
		fixtureTiles.push_back(position);
	}
	uint16_t teleportId = 0;
	for (size_t index = 1; index < Item::items.size(); ++index) {
		if (Item::items[index].isTeleport()) { teleportId = static_cast<uint16_t>(index); break; }
	}
	if (mapReady && teleportId) {
		for (int count = 0; count < 3; ++count)
			g_game.map.getTile(teleportSource)->internalAddThing(Item::CreateItem(fixedHeightId));
		Item* teleport = Item::CreateItem(teleportId);
		if (Teleport* portal = teleport ? teleport->getTeleport() : nullptr) {
			portal->setDestPos(teleportExit);
			g_game.map.getTile(teleportEntry)->internalAddThing(portal);
		} else {
			mapReady = false;
			if (teleport) g_game.ReleaseItem(teleport);
		}
	} else {
		mapReady = false;
	}

	Item* window = nullptr;
	Item* ordinaryDoor = nullptr;
	Item* actionDoor = nullptr;
	if (mapReady) {
		window = Item::CreateItem(windowId);
		ordinaryDoor = Item::CreateItem(ordinaryDoorId);
		actionDoor = Item::CreateItem(ordinaryDoorId);
		mapReady = window && ordinaryDoor && actionDoor;
		if (mapReady) {
			g_game.map.getTile(Position(origin.x + 2, origin.y, origin.z))->internalAddThing(window);
			g_game.map.getTile(Position(origin.x + 2, origin.y + 1, origin.z))->internalAddThing(ordinaryDoor);
			actionDoor->setActionId(unregisteredActionId);
			g_game.map.getTile(Position(origin.x + 2, origin.y + 2, origin.z))->internalAddThing(actionDoor);
		}
	}

	const bool reloaded = mapReady && g_game.reload(RELOAD_TYPE_GLOBAL);
	const bool ordinaryDescriptor = reloaded && g_actions->getPassageDescriptor(ordinaryDoor).has_value();
	const bool windowRejected = reloaded && !g_actions->getPassageDescriptor(window).has_value();
	const bool unregisteredFallback = reloaded && g_actions->getPassageDescriptor(actionDoor).has_value();
	const bool ordinaryActionDenied = unregisteredFallback && !playerBotCanTraverseDoor(player, *actionDoor);

	std::unique_ptr<Item> actionOverride(Item::CreateItem(ordinaryDoorId));
	std::unique_ptr<Item> uniqueOverride(Item::CreateItem(ordinaryDoorId));
	bool actionPrecedence = false;
	if (reloaded && actionOverride && uniqueOverride) {
		actionOverride->setActionId(fixtureActionId);
		uniqueOverride->setActionId(fixtureActionId);
		uniqueOverride->setUniqueId(fixtureUniqueId);
		actionPrecedence = g_actions->getPassageDescriptor(actionOverride.get()).has_value() &&
		                   !g_actions->getPassageDescriptor(uniqueOverride.get()).has_value();
	}

	std::unique_ptr<Item> levelDoor(Item::CreateItem(levelDoorId));
	if (levelDoor) levelDoor->setActionId(static_cast<uint16_t>(1000 + player.getLevel() + 1));
	const bool levelDenied = levelDoor && g_actions->getPassageDescriptor(levelDoor.get()).has_value() &&
	                         !playerBotCanTraverseDoor(player, *levelDoor);
	bool houseDenied = false;
	g_game.map.forEachTile([&](const Tile& tile) {
		if (houseDenied) return;
		const TileItemVector* items = tile.getItemList();
		if (!items) return;
		for (const Item* item : *items) {
			const Door* door = item ? item->getDoor() : nullptr;
			if (door && const_cast<Door*>(door)->getHouse() && g_actions->getPassageDescriptor(item).has_value() &&
			    !playerBotCanTraverseDoor(player, *item)) {
				houseDenied = true;
				return;
			}
		}
	});

	bool staticActionDenied = false;
	bool navigatorUsedDoor = false;
	bool movableHeightExcluded = false;
	bool fixedHeightDoorAlternatives = false;
	bool fixedHeightTeleportAlternative = false;
	bool coarseDangerReuse = false;
	bool coarseDangerRejection = false;
	bool coarseDangerDependencies = false;
	bool stableApproachSelection = false;
	bool stableApproachRevalidation = false;
	bool stableApproachFloorChange = false;
	bool stableApproachOccupancy = false;
	bool stableApproachBlocked = false;
	if (reloaded) {
		Tile* ordinary = g_game.map.getTile(teleportExit);
		Tile* redirect = g_game.map.getTile(teleportEntry);
		// Both admit the player, but only the ordinary tile can be an exact
		// conversation/depot goal. Give the teleport the better cost to catch
		// accidental admission before any caller-specific ranking.
		PlayerBotApproach approach;
		std::vector<PlayerBotApproachTile> stableTiles;
		for (const auto& candidate : std::vector<PlayerBotApproachTile>{{teleportEntry, 0}, {teleportExit, 100}, {teleportSource, 200}}) {
			if (playerBotStableApproachTile(g_game.map.getTile(candidate.position), player)) stableTiles.push_back(candidate);
		}
		approach.offer(std::move(stableTiles));
		stableApproachSelection = redirect && ordinary &&
		    redirect->queryAdd(0, player, 1, FLAG_IGNOREBLOCKCREATURE) == RETURNVALUE_NOERROR &&
		    !playerBotStableApproachTile(redirect, player) && approach.next() == teleportExit &&
		    !playerBotStableApproachTile(nullptr, player);

		// A route candidate can change after the scan, even at the same
		// coordinate. Revalidation must reject it, then allow it after removal.
		approach.select(teleportExit);
		Item* changed = Item::CreateItem(teleportId);
		if (ordinary && changed && changed->getTeleport()) {
			changed->getTeleport()->setDestPos(teleportSource);
			ordinary->internalAddThing(changed);
			const Position selected = *approach.selected();
			if (!playerBotStableApproachTile(g_game.map.getTile(selected), player)) {
				approach.reject(selected, "route_unavailable");
				stableApproachRevalidation = !approach.selected() && approach.next() == teleportSource;
			}
			ordinary->removeThing(changed, 1);
			g_game.ReleaseItem(changed);
			stableApproachRevalidation = stableApproachRevalidation && playerBotStableApproachTile(ordinary, player);
		} else if (changed) {
			g_game.ReleaseItem(changed);
		}
		if (ordinary) {
			ordinary->setFlag(TILESTATE_FLOORCHANGE_DOWN);
			stableApproachFloorChange =
			    ordinary->queryAdd(0, player, 1, FLAG_IGNOREBLOCKCREATURE) == RETURNVALUE_NOERROR &&
			    !playerBotStableApproachTile(ordinary, player);
			ordinary->resetFlag(TILESTATE_FLOORCHANGE_DOWN);
			ordinary->setFlag(TILESTATE_BLOCKSOLID);
			stableApproachBlocked = !playerBotStableApproachTile(ordinary, player);
			ordinary->resetFlag(TILESTATE_BLOCKSOLID);
			std::unique_ptr<Monster> blocker(Monster::createMonster("Rat"));
			if (blocker) {
				ordinary->internalAddThing(blocker.get());
				stableApproachOccupancy = ordinary->queryAdd(0, player, 1, 0) != RETURNVALUE_NOERROR &&
				    playerBotStableApproachTile(ordinary, player);
				ordinary->removeThing(blocker.get(), 0);
			}
		}
		staticActionDenied = std::none_of(PlayerBotTopology::instance().portals().begin(),
		                                  PlayerBotTopology::instance().portals().end(), [&](const PlayerBotTopologyPortal& portal) {
			                                  return portal.itemId == ordinaryDoorId && portal.target == Position(origin.x + 2, origin.y + 2, origin.z);
			                                  });
		std::deque<PlayerBotNavigationStep> steps;
		uint64_t expandedNodes = 0;
		const PlayerBotNavigator navigator;
		const PlayerBotNavigationResult result = navigator.planFrom(
		    player, Position(origin.x, origin.y + 1, origin.z), Position(origin.x + 4, origin.y + 1, origin.z), {}, steps,
		    expandedNodes, playerBotNavigationMaximumExpandedNodes);
		navigatorUsedDoor = result == PlayerBotNavigationResult::Reached &&
		                   std::any_of(steps.begin(), steps.end(), [&](const PlayerBotNavigationStep& step) {
			                   return step.action == PlayerBotNavigationAction::UseDoor && step.itemId == ordinaryDoorId && step.expectedItemId == ordinaryDoorId + 1;
			                   }) &&
		                   std::none_of(steps.begin(), steps.end(), [&](const PlayerBotNavigationStep& step) {
			                   return step.itemId == windowId;
			                   });
		PlayerBotTopology& topology = PlayerBotTopology::instance();
		PlayerBotNavigationStep fixedStep;
		fixedHeightDoorAlternatives = upperDoor &&
		    topology.route(fixedSource, fixedNeighbor, {}, false, false, player.getLevel()).has_value() &&
		    topology.route(fixedSource, fixedUpper, {}, false, false, player.getLevel()).has_value() &&
		    PlayerBotNavigator().resolveMove(player, fixedSource, DIRECTION_EAST, {}, fixedStep) &&
		    fixedStep.expectedPosition == fixedNeighbor;
		// The isolated upper tile has one incoming crossing. It is sampled once
		// by that edge, plus the existing final-cost and final-peak queries.
		PlayerBotNavigationCostPolicy dangerPolicy;
		unsigned upperSamples = 0;
		double upperDanger = 0.02;
		double approachDanger = 0.01;
		dangerPolicy.expectedHealthLossPerSecond = [&](const Position& position) {
			PlayerBotRouteChanges::read(position);
			if (position == fixedUpper) { ++upperSamples; return upperDanger; }
			return approachDanger;
		};
		PlayerBotRouteChanges::Watch dangerWatch;
		{
			PlayerBotRouteChanges::Scope scope(dangerWatch);
			const auto itinerary = topology.routeToAny(fixedSource, {fixedUpper}, {}, false, false,
			    player.getLevel(), &dangerPolicy);
			coarseDangerReuse = itinerary && itinerary->portals.size() == 1 && upperSamples == 2 &&
			    itinerary->dangerCost == 500 && itinerary->maximumHealthLossPerSecond == 0.02;
		}
		coarseDangerDependencies = dangerWatch.valid();
		PlayerBotRouteChanges::changed(fixedUpper);
		coarseDangerDependencies = coarseDangerDependencies &&
		    dangerWatch.check() == PlayerBotRouteChanges::Reason::ChangedTile;
		upperDanger = 0.09;
		upperSamples = 0;
		coarseDangerRejection = !topology.routeToAny(fixedSource, {fixedUpper}, {}, false, false,
		    player.getLevel(), &dangerPolicy) && upperSamples == 1;
		approachDanger = 0.09;
		upperSamples = 0;
		coarseDangerRejection = coarseDangerRejection &&
		    !topology.routeToAny(fixedSource, {fixedUpper}, {}, false, false, player.getLevel(), &dangerPolicy) &&
		    upperSamples == 0; // Preserve the peak gate's short-circuit reads.
		upperDoor = upperDoor ? g_game.transformItem(upperDoor, ordinaryDoorId + 1) : nullptr;
		fixedHeightDoorAlternatives = fixedHeightDoorAlternatives && upperDoor &&
		    PlayerBotNavigator().resolveMove(player, fixedSource, DIRECTION_EAST, {}, fixedStep) &&
		    fixedStep.expectedPosition == fixedUpper;
		Tile* upperTeleportTile = g_game.map.getTile(teleportUpper);
		if (upperTeleportTile) {
			fixedHeightTeleportAlternative = topology.route(teleportSource, teleportExit, {}, false, false,
			    player.getLevel()).has_value();
			upperTeleportTile->setFlag(TILESTATE_IMMOVABLEBLOCKSOLID);
			PlayerBotNavigationStep teleportStep;
			fixedHeightTeleportAlternative = fixedHeightTeleportAlternative &&
			    PlayerBotNavigator().resolveMove(player, teleportSource, DIRECTION_EAST, {}, teleportStep) &&
			    teleportStep.expectedPosition == teleportExit;
			upperTeleportTile->resetFlag(TILESTATE_IMMOVABLEBLOCKSOLID);
		}
		Tile* heightTile = g_game.map.getTile(Position(origin.x, origin.y + 1, origin.z));
		uint16_t heightItemId = 0;
		for (size_t index = 1; index < Item::items.size(); ++index) {
			const ItemType& type = Item::items[index];
			if (type.hasHeight && type.moveable && !type.isGroundTile()) {
				heightItemId = static_cast<uint16_t>(index);
				break;
			}
		}
		if (heightTile && heightItemId) {
			for (int count = 0; count < 3; ++count) heightTile->addThing(Item::CreateItem(heightItemId));
			PlayerBotWalkTransition live, supported;
			PlayerBotNavigationStep step;
			const Position source = heightTile->getPosition();
			movableHeightExcluded = heightTile->hasHeight(3) &&
			    playerBotResolveWalkTransition(source, DIRECTION_EAST, live) && live.entry.z == upperLanding.z &&
			    playerBotResolveWalkTransition(source, DIRECTION_EAST, supported, true) &&
			    supported.entry.z == source.z &&
			    !PlayerBotNavigator().resolveMove(player, source, DIRECTION_EAST, {}, step);
		}
	}

	// Exercise the loaded item definitions and Tile notifications, not just the
	// signature policy. Keep every mutation on the disposable synthetic tiles.
	Tile* decayTile = reloaded ? g_game.map.getTile(teleportExit) : nullptr;
	auto corpseDecayPreservesRoute = [&](uint16_t freshId, uint16_t decayedId) {
		const ItemType& freshType = Item::items[freshId];
		const ItemType& decayedType = Item::items[decayedId];
		auto walkableType = [](const ItemType& type) {
			return !type.blockSolid && !type.blockPathFind && !type.hasHeight;
		};
		const bool typesMatch = freshType.id == freshId && decayedType.id == decayedId &&
		    freshType.decayTo == decayedId && freshType.isContainer() && decayedType.isContainer() &&
		    walkableType(freshType) && walkableType(decayedType) &&
		    freshType.moveable != decayedType.moveable && freshType.pickupable != decayedType.pickupable;
		if (!decayTile) return false;
		Item* corpse = Item::CreateItem(freshId);
		if (!corpse) return false;
		decayTile->internalAddThing(corpse);
		PlayerBotRouteChanges::Watch watch;
		bool freshWalkable = false;
		{
			PlayerBotRouteChanges::Scope scope(watch);
			Tile* observed = g_game.map.getTile(decayTile->getPosition());
			freshWalkable = observed == decayTile && corpse->getID() == freshId &&
			    observed->queryAdd(0, player, 1, FLAG_IGNOREBLOCKCREATURE) == RETURNVALUE_NOERROR;
		}
		const bool recorded = watch.tiles.size() == 1 && watch.valid();
		corpse = g_game.transformItem(corpse, decayedId);
		const bool preserved = typesMatch && freshWalkable && recorded && corpse &&
		    corpse->getID() == decayedId && corpse->getParent() == decayTile &&
		    decayTile->queryAdd(0, player, 1, FLAG_IGNOREBLOCKCREATURE) == RETURNVALUE_NOERROR && watch.valid();
		if (corpse && corpse->getParent() == decayTile) {
			decayTile->removeThing(corpse, corpse->getItemCount());
			g_game.ReleaseItem(corpse);
		}
		return preserved;
	};
	const bool trollDecay = corpseDecayPreservesRoute(5960, 3067);
	const bool spiderDecay = corpseDecayPreservesRoute(5961, 2807);
	const bool ratDecay = corpseDecayPreservesRoute(5964, 3073);
	const bool poisonSpiderDecay = corpseDecayPreservesRoute(5974, 2848);
	bool blockerInvalidated = false;
	if (decayTile) {
		Item* blocker = Item::CreateItem(ordinaryDoorId + 1);
		if (blocker) {
			decayTile->internalAddThing(blocker);
			PlayerBotRouteChanges::Watch watch;
			{
				PlayerBotRouteChanges::Scope scope(watch);
				g_game.map.getTile(decayTile->getPosition());
			}
			const bool walkable = watch.tiles.size() == 1 && watch.valid() &&
			    !Item::items[blocker->getID()].blockSolid &&
			    decayTile->queryAdd(0, player, 1, FLAG_IGNOREBLOCKCREATURE) == RETURNVALUE_NOERROR;
			blocker = g_game.transformItem(blocker, ordinaryDoorId);
			blockerInvalidated = walkable && blocker && blocker->getID() == ordinaryDoorId &&
			    blocker->getParent() == decayTile && Item::items[blocker->getID()].blockSolid &&
			    decayTile->queryAdd(0, player, 1, FLAG_IGNOREBLOCKCREATURE) != RETURNVALUE_NOERROR &&
			    watch.check() == PlayerBotRouteChanges::Reason::ChangedTile;
		}
	}
	cleanup();

	std::ostringstream fields;
	fields << "\"reloaded\":" << boolField(reloaded)
	       << ",\"ordinary_descriptor\":" << boolField(ordinaryDescriptor)
	       << ",\"window_rejected\":" << boolField(windowRejected)
	       << ",\"unregistered_aid_fallback\":" << boolField(unregisteredFallback)
	       << ",\"ordinary_aid_denied\":" << boolField(ordinaryActionDenied)
	       << ",\"uid_precedence\":" << boolField(actionPrecedence)
	       << ",\"level_denied\":" << boolField(levelDenied)
	       << ",\"house_denied\":" << boolField(houseDenied)
	       << ",\"static_aid_denied\":" << boolField(staticActionDenied)
	       << ",\"navigator_used_door\":" << boolField(navigatorUsedDoor)
	       << ",\"movable_height_excluded\":" << boolField(movableHeightExcluded)
	       << ",\"fixed_height_door_alternatives\":" << boolField(fixedHeightDoorAlternatives)
	       << ",\"fixed_height_teleport_alternative\":" << boolField(fixedHeightTeleportAlternative)
	       << ",\"coarse_danger_reuse\":" << boolField(coarseDangerReuse)
	       << ",\"coarse_danger_rejection\":" << boolField(coarseDangerRejection)
	       << ",\"coarse_danger_dependencies\":" << boolField(coarseDangerDependencies);
	std::ostringstream stableFields;
	stableFields << "\"selection\":" << boolField(stableApproachSelection)
	             << ",\"revalidation\":" << boolField(stableApproachRevalidation)
	             << ",\"floor_change_rejected\":" << boolField(stableApproachFloorChange)
	             << ",\"occupied_eligible\":" << boolField(stableApproachOccupancy)
	             << ",\"blocked_rejected\":" << boolField(stableApproachBlocked)
	             << ",\"teleport_traversal\":" << boolField(fixedHeightTeleportAlternative);
	std::ostringstream decayFields;
	decayFields << "\"troll\":" << boolField(trollDecay)
	            << ",\"spider\":" << boolField(spiderDecay)
	            << ",\"rat\":" << boolField(ratDecay)
	            << ",\"poison_spider\":" << boolField(poisonSpiderDecay)
	            << ",\"blocker_invalidated\":" << boolField(blockerInvalidated);
	return {{"door_passages_contract", fields.str()}, {"stable_approaches_contract", stableFields.str()},
	        {"corpse_decay_route_contract", decayFields.str()}, {"condition_damage_contract", conditionContract},
	    {"physical_forecast_contract", physicalContract}};
}

std::vector<playerbot::PlayerBotFixtureEvent> PlayerBotFixtureDriver::runBridgeShovelProbe(Player& player,
    const PlayerBotNavigationCostPolicy& costPolicy)
{
	if (!policy.bridgeRouteFixture) return {};
	// Real-map shovel passage on the Dwarven Bridge detour: the loose stone
	// pile is the tile's ground and the landing ground is a rope spot.
	constexpr Position approach(32680, 31943, 7);
	constexpr Position pile(32680, 31944, 7);
	constexpr Position landing(32680, 31944, 8);
	auto boolField = [](bool value) { return value ? "true" : "false"; };
	auto groundId = [](const Tile* tile) { return tile && tile->getGround() ? tile->getGround()->getID() : 0; };
	Tile* pileTile = g_game.map.getTile(pile);
	Tile* landingTile = g_game.map.getTile(landing);
	const Item* passageItem = pileTile ? playerBotShovelPassageItem(*pileTile) : nullptr;
	PlayerBotNavigationStep semantic;
	semantic.action = PlayerBotNavigationAction::UseShovel;
	semantic.direction = DIRECTION_SOUTH;
	semantic.target = pile;
	semantic.expectedPosition = landing;
	semantic.itemId = 468;
	semantic.expectedItemId = 469;
	semantic.topologyPortal = true;
	const PlayerBotNavigator navigator;
	PlayerBotNavigationStep resolved;
	const bool resolves = navigator.resolveShovelPassage(player, approach, semantic, {}, resolved);
	const bool validates = navigator.validateStep(player, approach, semantic, {});
	const bool landingOccupiable = landingTile &&
	    landingTile->queryAdd(0, player, 1, FLAG_IGNOREBLOCKCREATURE) == RETURNVALUE_NOERROR;
	std::deque<PlayerBotNavigationStep> steps;
	uint64_t expanded = 0;
	Position closest;
	const auto plain = navigator.planFrom(player, approach, landing, {}, steps, expanded, 20000, &closest);
	const bool plannedShovel = std::any_of(steps.begin(), steps.end(),
	    [](const auto& step) { return step.action == PlayerBotNavigationAction::UseShovel; });
	std::deque<PlayerBotNavigationStep> costSteps;
	uint64_t costExpanded = 0;
	Position costClosest;
	PlayerBotNavigationCostSummary costSummary;
	const auto costed = navigator.planFrom(player, approach, landing, {}, costSteps, costExpanded, 20000, &costClosest,
	    &costPolicy, &costSummary);
	auto danger = [&](const std::function<double(const Position&)>& sample, const Position& p) {
		return sample ? sample(p) : -1.0;
	};
	const auto& topology = PlayerBotTopology::instance();
	std::ostringstream fields;
	fields << "\"pile_ground\":" << groundId(pileTile) << ",\"passage_item\":" << (passageItem ? passageItem->getID() : 0)
	       << ",\"landing_ground\":" << groundId(landingTile)
	       << ",\"shovel_available\":" << boolField(g_game.findItemOfType(&player, 2554, true) != nullptr)
	       << ",\"resolves\":" << boolField(resolves) << ",\"resolved_action\":" << static_cast<int>(resolved.action)
	       << ",\"validates\":" << boolField(validates) << ",\"landing_occupiable\":" << boolField(landingOccupiable)
	       << ",\"plain_result\":" << static_cast<int>(plain) << ",\"plain_steps\":" << steps.size()
	       << ",\"plain_expanded\":" << expanded << ",\"planned_shovel\":" << boolField(plannedShovel)
	       << ",\"closest\":{\"x\":" << closest.x << ",\"y\":" << closest.y << ",\"z\":" << static_cast<int>(closest.z) << "}"
	       << ",\"topology_with_shovel\":" << boolField(topology.route(approach, landing, {}, false, true, player.getLevel()).has_value())
	       << ",\"costed_result\":" << static_cast<int>(costed) << ",\"costed_steps\":" << costSteps.size()
	       << ",\"risk_peak_limit\":" << costPolicy.risk.maximumHealthLossPerSecond
	       << ",\"danger_approach\":" << costPolicy.dangerAt(approach) << ",\"danger_pile\":" << costPolicy.dangerAt(pile)
	       << ",\"danger_landing\":" << costPolicy.dangerAt(landing)
	       << ",\"transient_landing\":" << danger(costPolicy.transientHealthLossPerSecond, landing)
	       << ",\"static_landing\":" << danger(costPolicy.staticHealthLossPerSecond, landing)
	       << ",\"topology_without_shovel\":" << boolField(topology.route(approach, landing, {}, false, false, player.getLevel()).has_value());
	return {{"bridge_shovel_probe", fields.str()}};
}

std::vector<playerbot::PlayerBotFixtureEvent> PlayerBotFixtureDriver::runShovelPassagesContract(Player& player)
{
	if (!policy.mutablePortalRouteFixture) return {};

	constexpr Position approach(64990, 64990, 7);
	constexpr Position target(64991, 64990, 7);
	constexpr Position beyond(64992, 64990, 7);
	constexpr Position destination(64991, 64990, 8);
	constexpr uint16_t closedItemId = 7932;
	constexpr uint16_t openItemId = 7933;
	std::vector<Position> fixtureTiles;
	auto cleanup = [&fixtureTiles]() {
		for (const Position& position : fixtureTiles) g_game.map.removeTile(position);
		PlayerBotTopology::instance().build(g_game.map);
		PlayerBotHuntRegionPlanner::rebuildAtlas();
	};
	auto boolField = [](bool value) { return value ? "true" : "false"; };

	uint16_t groundId = 0;
	for (size_t itemIndex = 1; itemIndex < Item::items.size(); ++itemIndex) {
		const uint16_t itemId = static_cast<uint16_t>(itemIndex);
		const ItemType& type = Item::items[itemId];
		if (type.isGroundTile() && !type.blockSolid) {
			groundId = itemId;
			break;
		}
	}
	bool mapReady = groundId != 0;
	for (const Position& position : {approach, target, beyond, destination}) {
		if (!mapReady || g_game.map.getTile(position)) {
			mapReady = false;
			break;
		}
		auto* tile = new DynamicTile(position.x, position.y, position.z);
		tile->internalAddThing(Item::CreateItem(groundId));
		g_game.map.setTile(position, tile);
		fixtureTiles.push_back(position);
	}
	Item* passage = mapReady ? Item::CreateItem(openItemId) : nullptr;
	if (passage) g_game.map.getTile(target)->internalAddThing(passage);
	mapReady = mapReady && passage;

	const bool shovelAvailable = g_game.findItemOfType(&player, 2554, true) != nullptr;
	bool itemClosedLookup = false;
	bool closedRequiresShovel = false;
	bool closedResolvesUse = false;
	bool itemOpenLookup = false;
	bool openWithoutShovel = false;
	bool closedWalkRepresented = false;
	bool closedWalkExecutable = false;
	bool normalOpenSemantic = false;
	bool openResolvesMove = false;
	bool blockedRejected = false;
	bool invalidRejected = false;
	if (mapReady) {
		PlayerBotTopology& topology = PlayerBotTopology::instance();
		topology.build(g_game.map);
		Tile* passageTile = g_game.map.getTile(target);
		itemOpenLookup = passageTile && passageTile->getGround() != passage &&
		                 playerBotShovelPassageItem(*passageTile, closedItemId) == passage;
		const auto openRoute = topology.route(approach, destination, {}, false, false, player.getLevel());
		openWithoutShovel = openRoute && openRoute->portal &&
		                    openRoute->portal->action == PlayerBotTopologyPortalAction::UseShovel;
		closedWalkRepresented = topology.route(approach, beyond, {}, false, false, player.getLevel()).has_value();
		std::deque<PlayerBotNavigationStep> steps;
		uint64_t expandedNodes = 0;
		normalOpenSemantic = PlayerBotNavigator().planFrom(
		    player, approach, destination, {}, steps, expandedNodes,
		    playerBotNavigationMaximumExpandedNodes) == PlayerBotNavigationResult::Reached &&
		    std::any_of(steps.begin(), steps.end(), [=](const PlayerBotNavigationStep& step) {
			    return step.action == PlayerBotNavigationAction::UseShovel && step.itemId == closedItemId &&
			           step.expectedItemId == openItemId;
		    });

		// Keep the topology built from the open item while the live item closes.
		passage = g_game.transformItem(passage, closedItemId);
		std::deque<PlayerBotNavigationStep> closedSteps;
		uint64_t closedExpanded = 0;
		closedWalkExecutable = PlayerBotNavigator().planFrom(player, approach, beyond, {}, closedSteps,
		    closedExpanded, playerBotNavigationMaximumExpandedNodes) == PlayerBotNavigationResult::Reached;
		passageTile = g_game.map.getTile(target);
		itemClosedLookup = passage && passageTile && passageTile->getGround() != passage &&
		                   playerBotShovelPassageItem(*passageTile, closedItemId) == passage;
		const auto closedRoute = topology.route(approach, destination, {}, false, true, player.getLevel());
		closedRequiresShovel = closedRoute && closedRoute->portal &&
		                        closedRoute->portal->action == PlayerBotTopologyPortalAction::UseShovel &&
		                        !topology.route(approach, destination, {}, false, false, player.getLevel());
		if (closedRoute && closedRoute->portal) {
			PlayerBotNavigationStep semantic;
			semantic.action = PlayerBotNavigationAction::UseShovel;
			semantic.target = closedRoute->portal->target;
			semantic.expectedPosition = closedRoute->portal->destination;
			semantic.itemId = closedRoute->portal->itemId;
			semantic.expectedItemId = closedRoute->portal->expectedItemId;
			semantic.topologyPortal = true;
			PlayerBotNavigationStep resolved;
			closedResolvesUse = PlayerBotNavigator().resolveShovelPassage(
			    player, approach, semantic, {}, resolved) &&
			    resolved.action == PlayerBotNavigationAction::UseShovel && resolved.itemId == closedItemId &&
			    resolved.expectedItemId == openItemId;

			// Exercise the reverse case with topology actually built while closed.
			topology.build(g_game.map);
			passage = g_game.transformItem(passage, openItemId);
			openResolvesMove = passage &&
			    topology.route(approach, destination, {}, false, false, player.getLevel()).has_value() &&
			    PlayerBotNavigator().resolveShovelPassage(
			    player, approach, semantic, {}, resolved) &&
			    resolved.action == PlayerBotNavigationAction::Move && resolved.expectedPosition == destination;
		}
		blockedRejected = !topology.route(approach, destination, {target}, false, true, player.getLevel());
		passage = g_game.transformItem(passage, 7934);
		invalidRejected = passage && !topology.route(approach, destination, {}, false, true, player.getLevel());
	}
	cleanup();

	std::ostringstream fields;
	fields << "\"item_closed_lookup\":" << boolField(itemClosedLookup)
	       << ",\"closed_requires_shovel\":" << boolField(closedRequiresShovel)
	       << ",\"shovel_available\":" << boolField(shovelAvailable)
	       << ",\"closed_resolves_use\":" << boolField(closedResolvesUse)
	       << ",\"item_open_lookup\":" << boolField(itemOpenLookup)
	       << ",\"open_without_shovel\":" << boolField(openWithoutShovel)
	       << ",\"closed_walk_represented\":" << boolField(closedWalkRepresented)
	       << ",\"closed_walk_executable\":" << boolField(closedWalkExecutable)
	       << ",\"normal_open_semantic\":" << boolField(normalOpenSemantic)
	       << ",\"open_resolves_move\":" << boolField(openResolvesMove)
	       << ",\"blocked_rejected\":" << boolField(blockedRejected)
	       << ",\"invalid_rejected\":" << boolField(invalidRejected);
	return {{"shovel_passages_contract", fields.str()}};
}

std::vector<playerbot::PlayerBotFixtureEvent> PlayerBotFixtureDriver::runDepotRiskFallbackContract() const
{
	if (!policy.depotRiskFallbackFixture) return {};
	const auto now = GameClock::now();
	constexpr auto suppression = std::chrono::seconds(2);
	auto candidate = [](uint16_t depotId, uint16_t coordinate, uint32_t distance) {
		return PlayerBotDepotCandidate{depotId, 2589, Position(coordinate, coordinate, 7),
		                               Position(coordinate + 1, coordinate, 7), distance};
	};
	auto scan = [&](PlayerBotDepotWorkflow& workflow, std::vector<PlayerBotDepotCandidate> candidates,
	                uint32_t maximumAttempts = 4) {
		PlayerBotDepotObservation observation;
		observation.currentPosition = Position(1, 1, 7);
		observation.now = now;
		observation.scan.observed = true;
		observation.scan.indexedCandidates = observation.scan.inScopeCandidates =
			observation.scan.standableCandidates = static_cast<uint32_t>(candidates.size());
		observation.scan.candidates = std::move(candidates);
		return workflow.advance(observation, 2, maximumAttempts, suppression);
	};
	auto observe = [&](PlayerBotDepotWorkflow& workflow, PlayerBotDepotRouteResult result, uint32_t danger,
	                   double peak, uint32_t steps, uint32_t maximumAttempts = 4) {
		PlayerBotDepotObservation observation;
		observation.currentPosition = Position(1, 1, 7);
		observation.now = now;
		observation.routeResult = result;
		observation.dangerCost = danger;
		observation.maximumHealthLossPerSecond = peak;
		observation.routeSteps = steps;
		return workflow.advance(observation, 2, maximumAttempts, suppression);
	};

	PlayerBotDepotWorkflow precedence;
	PlayerBotDepotCommand command = scan(precedence, {candidate(1, 10, 1), candidate(2, 20, 2)});
	command = observe(precedence, PlayerBotDepotRouteResult::Unsafe, 600, 0.09, 20);
	command = observe(precedence, PlayerBotDepotRouteResult::Reached, 100, 0.01, 30);
	const bool safePrecedence = command.type == PlayerBotDepotCommandType::Navigate &&
	                            command.snapshot.selected.depotId == 2 && !command.telemetry.riskFallback;

	PlayerBotDepotWorkflow ranking;
	command = scan(ranking, {candidate(1, 10, 1), candidate(2, 20, 2), candidate(3, 30, 3), candidate(4, 40, 4)});
	command = observe(ranking, PlayerBotDepotRouteResult::Unsafe, 700, 0.05, 10);
	command = observe(ranking, PlayerBotDepotRouteResult::Unsafe, 600, 0.08, 10);
	command = observe(ranking, PlayerBotDepotRouteResult::Unsafe, 600, 0.07, 20);
	command = observe(ranking, PlayerBotDepotRouteResult::Unsafe, 600, 0.07, 15);
	const bool retainedAcrossTurns = command.type == PlayerBotDepotCommandType::ValidateRoute &&
	                                 command.snapshot.validatingRiskFallback &&
	                                 command.snapshot.routeCandidate.depotId == 4 &&
	                                 command.snapshot.unsafeRouteCandidates == 4;
	command = observe(ranking, PlayerBotDepotRouteResult::Reached, 600, 0.07, 15);
	const bool rankedFallback = command.type == PlayerBotDepotCommandType::Navigate &&
	                            command.snapshot.selected.depotId == 4 && command.telemetry.riskFallback;

	PlayerBotDepotWorkflow failedRevalidation;
	command = scan(failedRevalidation, {candidate(1, 10, 1)}, 1);
	command = observe(failedRevalidation, PlayerBotDepotRouteResult::Unsafe, 600, 0.09, 10, 1);
	const bool requestedRevalidation = command.type == PlayerBotDepotCommandType::ValidateRoute &&
	                                   command.snapshot.validatingRiskFallback;
	command = observe(failedRevalidation, PlayerBotDepotRouteResult::Unreachable, 0, 0, 0, 1);
	const bool failedRevalidationRejected = command.type == PlayerBotDepotCommandType::Fail;

	std::ostringstream fields;
	fields << "\"safe_precedence\":" << (safePrecedence ? "true" : "false")
	       << ",\"retained_across_turns\":" << (retainedAcrossTurns ? "true" : "false")
	       << ",\"ranked_fallback\":" << (rankedFallback ? "true" : "false")
	       << ",\"requested_revalidation\":" << (requestedRevalidation ? "true" : "false")
	       << ",\"failed_revalidation_rejected\":" << (failedRevalidationRejected ? "true" : "false");
	return {{"depot_risk_fallback_contract", fields.str()}};
}

std::vector<playerbot::PlayerBotFixtureEvent> PlayerBotFixtureDriver::runSpellCalibration(Player& player)
{
	if (!policy.spellCalibrationFixture) return {};
	std::vector<PlayerBotFixtureEvent> events;
	PlayerBotSpellCalibration calibration;
	auto observe = [&](const char* spell, const char* target, const PlayerBotSpellEnvelope& envelope, PlayerBotSpellEvidence evidence, int32_t value, const char* phase) {
		const auto& profile = calibration.observe(spell, target, envelope, evidence, value);
		const bool math = std::strcmp(phase, "low_confidence") == 0 || std::strcmp(phase, "gradual_ranking") == 0 || std::strcmp(phase, "bounded_range") == 0;
		std::ostringstream fields;
		fields << "\"source\":" << jsonString(math ? "profile_math" : "classifier_helper") << ",\"phase\":" << jsonString(phase) << ",\"spell\":" << jsonString(spell) << ",\"target_class\":" << jsonString(target) << ",\"evidence\":" << jsonString(playerBotSpellEvidenceName(evidence)) << ",\"engine_bounds\":{\"minimum\":" << envelope.minimum << ",\"maximum\":" << envelope.maximum << ",\"duration_ms\":" << envelope.durationMs << "},\"calibration\":{\"accepted\":" << profile.accepted << ",\"rejected\":" << profile.rejected << ",\"ambiguous\":" << profile.ambiguous << ",\"minimum\":" << profile.minimum << ",\"maximum\":" << profile.maximum << ",\"conservative\":" << profile.conservative << ",\"ranking\":" << profile.ranking << ",\"confidence\":" << profile.confidence << '}';
		if (std::strcmp(phase, "low_confidence") == 0) fields << ",\"policy_unchanged\":true";
		events.push_back({"spell_calibration", fields.str()});
	};
	const auto* healing = playerBotSpellDescriptor("Light Healing"); const auto* ranged = playerBotSpellDescriptor("Whirlwind Throw"); const auto* melee = playerBotSpellDescriptor("Berserk"); const auto* support = playerBotSpellDescriptor("Haste");
	if (!healing || !ranged || !melee || !support) return events;
	const auto healEnvelope = playerBotSpellEnvelope(player, *healing); const auto rangeEnvelope = playerBotSpellEnvelope(player, *ranged); const auto meleeEnvelope = playerBotSpellEnvelope(player, *melee); const auto supportEnvelope = playerBotSpellEnvelope(player, *support);
	PlayerBotSpellObservation heal{true, false, false, true, false, false, false, std::max(1, healEnvelope.minimum)};
	observe(healing->name, "self", healEnvelope, playerBotClassifySpellObservation(healing->role, heal, healEnvelope.maximum + 1, healEnvelope), heal.value, "isolated_healing"); observe(healing->name, "self", healEnvelope, playerBotClassifySpellObservation(healing->role, heal, healEnvelope.maximum, healEnvelope), heal.value, "healing_equality_exact"); observe(healing->name, "self", healEnvelope, PlayerBotSpellEvidence::CensoredOverheal, 0, "overheal_censored"); observe(healing->name, "self", healEnvelope, PlayerBotSpellEvidence::ConcurrentDamage, 0, "concurrent_damage"); observe(healing->name, "self", healEnvelope, PlayerBotSpellEvidence::CastNotVerified, 0, "rejected_cast");
	PlayerBotSpellObservation damage{true, false, false, true, false, false, false, std::max(1, rangeEnvelope.minimum)};
	observe(ranged->name, "monster:fixture", rangeEnvelope, playerBotClassifySpellObservation(ranged->role, damage, 0, rangeEnvelope), damage.value, "single_target_damage"); observe(ranged->name, "monster:fixture", rangeEnvelope, PlayerBotSpellEvidence::MeleeOrOtherBotDamage, 0, "melee_ambiguous"); observe(ranged->name, "monster:fixture", rangeEnvelope, PlayerBotSpellEvidence::OtherAttacker, 0, "other_attacker_ambiguous"); observe(ranged->name, "monster:fixture", rangeEnvelope, PlayerBotSpellEvidence::TargetLost, 0, "target_loss_ambiguous"); observe(melee->name, "monster:fixture", meleeEnvelope, PlayerBotSpellEvidence::MultiTarget, 0, "multi_target_ambiguous"); observe(support->name, "self", supportEnvelope, PlayerBotSpellEvidence::Accepted, supportEnvelope.durationMs, "support_duration"); observe(support->name, "self", supportEnvelope, PlayerBotSpellEvidence::PreexistingOrReplacedCondition, 0, "support_preexisting_or_replaced");
	for (uint16_t sample = 0; sample < 9; ++sample) observe(ranged->name, "monster:fixture", rangeEnvelope, PlayerBotSpellEvidence::Accepted, sample == 8 ? 70000 : rangeEnvelope.maximum + sample, sample == 0 ? "low_confidence" : sample == 8 ? "bounded_range" : "gradual_ranking");
	for (uint8_t profile = 0; profile <= 12; ++profile) { calibration.observe(ranged->name, "monster:eviction-" + std::to_string(profile), rangeEnvelope, PlayerBotSpellEvidence::Accepted, rangeEnvelope.minimum); if (auto evicted = calibration.takeEvictedProfile()) events.push_back({"spell_calibration_eviction", "\"source\":\"profile_math\",\"evicted_profile\":" + jsonString(*evicted) + ",\"profile_count\":" + std::to_string(calibration.size())}); }
	const size_t before = calibration.size(); calibration.clear(); events.push_back({"spell_calibration", "\"source\":\"profile_math\",\"phase\":\"fixture_profile_clear\",\"profiles_before\":" + std::to_string(before) + ",\"profiles_after\":" + std::to_string(calibration.size()) + ",\"persistent\":false"});
	return events;
}

std::vector<playerbot::PlayerBotFixtureEvent> PlayerBotFixtureDriver::runMagicTraining(Player& player)
{
	if (!policy.magicTrainingFixture) return {};
	std::vector<PlayerBotFixtureEvent> events;
	const auto defaultForecast = player.getManaRegenerationForecast();
	std::ostringstream initial; initial << "\"source\":\"authoritative_forecast\",\"case\":\"active_default\",\"active\":" << (defaultForecast ? "true" : "false"); if (defaultForecast) initial << ",\"gain\":" << defaultForecast->gain << ",\"interval\":" << defaultForecast->interval << ",\"remaining\":" << defaultForecast->remaining; events.push_back({"magic_training_fixture", initial.str()});
	ConditionRegeneration active(CONDITIONID_DEFAULT, CONDITION_REGENERATION, 10000); active.setParam(CONDITION_PARAM_MANAGAIN, 10); active.setParam(CONDITION_PARAM_MANATICKS, 1000); active.executeCondition(&player, 250);
	if (const auto forecast = active.getManaForecast(player, EVENT_CREATURE_THINK_INTERVAL)) { std::ostringstream fields; fields << "\"source\":\"authoritative_forecast\",\"case\":\"active\",\"gain\":" << forecast->gain << ",\"interval\":" << forecast->interval << ",\"remaining\":" << forecast->remaining << ",\"exact_full_predicted\":" << 990 + forecast->gain << ",\"exact_full_overflow\":false,\"overflow_predicted\":" << 995 + forecast->gain << ",\"overflow_wasted\":" << 995 + forecast->gain - 1000; events.push_back({"magic_training_fixture", fields.str()}); }
	ConditionRegeneration finite(CONDITIONID_DEFAULT, CONDITION_REGENERATION, 500); finite.setParam(CONDITION_PARAM_MANAGAIN, 10); finite.setParam(CONDITION_PARAM_MANATICKS, 1000); finite.executeCondition(&player, 250); events.push_back({"magic_training_fixture", std::string("\"source\":\"authoritative_forecast\",\"case\":\"finite_final_tick\",\"active\":") + (finite.getManaForecast(player, EVENT_CREATURE_THINK_INTERVAL) ? "true" : "false")}); finite.setParam(CONDITION_PARAM_MANATICKS, 3000); events.push_back({"magic_training_fixture", std::string("\"source\":\"authoritative_forecast\",\"case\":\"finite_expires_before_tick\",\"active\":") + (finite.getManaForecast(player, EVENT_CREATURE_THINK_INTERVAL) ? "true" : "false")});
	ConditionRegeneration nonDefault(CONDITIONID_COMBAT, CONDITION_REGENERATION, 10000); nonDefault.setParam(CONDITION_PARAM_MANAGAIN, 4); nonDefault.setParam(CONDITION_PARAM_MANATICKS, 1000); nonDefault.executeCondition(&player, 500); const auto nonDefaultForecast = nonDefault.getManaForecast(player, EVENT_CREATURE_THINK_INTERVAL); events.push_back({"magic_training_fixture", "\"source\":\"authoritative_forecast\",\"case\":\"non_default\",\"active\":" + std::string(nonDefaultForecast ? "true" : "false") + ",\"gain\":" + std::to_string(nonDefaultForecast ? nonDefaultForecast->gain : 0) + ",\"remaining\":" + std::to_string(nonDefaultForecast ? nonDefaultForecast->remaining : 0)});
	if (player.getZone() != ZONE_PROTECTION) {
		auto addForecastCondition = [&player](ConditionId_t id, uint32_t gain, uint32_t interval) {
			auto* condition = new ConditionRegeneration(id, CONDITION_REGENERATION, 10000);
			condition->setParam(CONDITION_PARAM_MANAGAIN, gain);
			condition->setParam(CONDITION_PARAM_MANATICKS, interval);
			condition->executeCondition(&player, 500);
			player.addCondition(condition);
		};
		addForecastCondition(CONDITIONID_COMBAT, 3, 1000);
		addForecastCondition(CONDITIONID_HEAD, 7, 2000);
		const auto aggregated = player.getManaRegenerationForecast();
		events.push_back({"magic_training_fixture", "\"source\":\"authoritative_forecast\",\"case\":\"earliest_same_engine_cycle\",\"active\":" + std::string(aggregated ? "true" : "false") + ",\"gain\":" + std::to_string(aggregated ? aggregated->gain : 0) + ",\"remaining\":" + std::to_string(aggregated ? aggregated->remaining : 0)});
		player.removeCondition(CONDITION_REGENERATION, CONDITIONID_COMBAT);
		player.removeCondition(CONDITION_REGENERATION, CONDITIONID_HEAD);
	}
	ConditionRegeneration expired(CONDITIONID_DEFAULT, CONDITION_REGENERATION, 0); expired.setParam(CONDITION_PARAM_MANAGAIN, 10); expired.setParam(CONDITION_PARAM_MANATICKS, 1000); events.push_back({"magic_training_fixture", std::string("\"source\":\"authoritative_forecast\",\"case\":\"expired\",\"active\":") + (expired.getManaForecast(player, EVENT_CREATURE_THINK_INTERVAL) ? "true" : "false")});
	if (player.getZone() == ZONE_PROTECTION) events.push_back({"magic_training_fixture", std::string("\"source\":\"authoritative_forecast\",\"case\":\"protection_zone\",\"active\":") + (active.getManaForecast(player, EVENT_CREATURE_THINK_INTERVAL) ? "true" : "false")});
	return events;
}

} // namespace playerbot
