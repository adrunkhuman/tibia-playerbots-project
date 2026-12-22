/**
 * The Forgotten Server - a free and open-source MMORPG server emulator
 * Copyright (C) 2019 Mark Samman <mark.samman@gmail.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#include "otpch.h"

#include "playerbot/core/controller.h"
#include "gameclock.h"
#include "playerbot/nav/async_walk.h"
#include "playerbot/nav/danger_sample_key.h"
#include "playerbot/core/planning_budget.h"
#include "playerbot/core/planning_pool.h"
#include "playerbot/hunt/region_adapter.h"
#include "playerbot/hunt/travel_policy.h"
#include "playerbot/progression/npc_capabilities.h"
#include "playerbot/nav/topology.h"
#include "playerbot/nav/route_cache.h"
#include "playerbot/nav/transport_search.h"

#include <array>
#include <tuple>

namespace playerbot {

// Playerbot lifecycle, scheduling, navigation execution, and telemetry.

namespace {
	constexpr uint32_t maximumNpcTravelApproachPortals = 4;
	constexpr uint32_t npcLocalApproachDistance = 8;
	constexpr size_t maximumNpcLocalReplans = 8;
	constexpr uint64_t maximumNpcLocalPathNodes = 5000;
	constexpr uint16_t shovelToolItemId = 2554;

	std::string positionJson(const Position& position)
	{
		return "{\"x\":" + std::to_string(position.x) + ",\"y\":" + std::to_string(position.y) +
		       ",\"z\":" + std::to_string(position.z) + '}';
	}

	// Passage geometry reads static terrain: creatures are ignored, solid items,
	// fields, missing tiles, stairs and teleports are not.
	auto trafficWalkable(const Player& player)
	{
		return [&player](const Position& p) {
			const Tile* tile = g_game.map.getTile(p);
			return tile && tile->queryAdd(0, player, 1, FLAG_IGNOREBLOCKCREATURE | FLAG_PATHFINDING) == RETURNVALUE_NOERROR;
		};
	}

	auto trafficOccupied(const Player& player)
	{
		return [&player](const Position& p) {
			const Tile* tile = g_game.map.getTile(p);
			const Creature* creature = tile ? tile->getTopCreature() : nullptr;
			return creature && creature != &player;
		};
	}

	std::string trafficPosition(const Position& p)
	{
		return "{\"x\":" + std::to_string(p.x) + ",\"y\":" + std::to_string(p.y) + ",\"z\":" +
		       std::to_string(static_cast<uint16_t>(p.z)) + '}';
	}

	std::string trafficRetreat(const std::optional<uint32_t>& retreat)
	{
		return retreat ? std::to_string(*retreat) : "null";
	}

	Item* usableClosedDoor(Tile& tile, Player& player)
	{
		const TileItemVector* items = tile.getItemList();
		if (!items) return nullptr;
		const auto door = std::find_if(items->begin(), items->end(), [&player](Item* item) {
			return item && playerBotCanTraverseDoor(player, *item);
		});
		return door == items->end() ? nullptr : *door;
	}

	// A topology hop costs as much as 32 steps, so the router accepts about a
	// third of the bot's health to skip a five-hop detour (the Dwarven Bridge).
	// Above the planned budget, exclude the worst crossing and route again.
	std::optional<PlayerBotTopologyRoute> plannedTopologyRoute(const PlayerBotTopology& topology,
	    const Position& start, const Position& destination, const std::set<Position>& blockedPositions,
	    bool canUseRope, bool canUseShovel, uint32_t playerLevel, const PlayerBotNavigationCostPolicy& costPolicy)
	{
		auto route = topology.route(start, destination, blockedPositions, canUseRope, canUseShovel, playerLevel, &costPolicy);
		const uint32_t budget = playerBotNavigationPlannedRouteDangerCost(costPolicy.risk);
		if (!route || !route->portal || !costPolicy.enabled() || costPolicy.risk.requiresZeroRisk() ||
		    route->dangerCost <= budget) return route;
		std::set<std::pair<uint32_t, uint32_t>> excluded;
		for (int attempt = 0; attempt < 4; ++attempt) {
			const auto itinerary = topology.routeToAny(start, {destination}, blockedPositions, canUseRope, canUseShovel,
			                                           playerLevel, &costPolicy, nullptr, &excluded);
			if (!itinerary || itinerary->portals.empty()) break;
			if (itinerary->dangerCost <= budget) {
				return PlayerBotTopologyRoute{itinerary->portals.front().approach, itinerary->portals.front(),
				                              itinerary->dangerCost, itinerary->maximumHealthLossPerSecond};
			}
			size_t worst = 0;
			uint32_t worstDanger = 0;
			for (size_t arc = 0; arc < itinerary->portals.size(); ++arc) {
				const PlayerBotTopologyPortal& portal = itinerary->portals[arc];
				const uint32_t danger = costPolicy.dangerCost(portal.approach, costPolicy.topologyExposureMs) +
				                        costPolicy.dangerCost(portal.destination, costPolicy.topologyExposureMs);
				if (danger > worstDanger) { worst = arc; worstDanger = danger; }
			}
			if (worstDanger == 0) break;
			excluded.emplace(itinerary->nodes[worst], itinerary->nodes[worst + 1]);
		}
		return route;
	}
}

PlayerBotCombatProfile PlayerBotController::cachedCombatProfile(const Player& player) const
{
	const uint64_t cycle = static_cast<uint64_t>(GameClock::milliseconds());
	std::array<uint16_t, 10> slots{};
	for (size_t i = 0; i < 10; ++i) {
		const Item* item = player.getInventoryItem(static_cast<slots_t>(CONST_SLOT_FIRST + i));
		slots[i] = item ? item->getID() : 0;
	}
	const float attackFactor = player.getAttackFactor();
	const float defenseFactor = player.getDefenseFactor();
	if (cachedCombatCycle == cycle && cachedCombatLevel == player.getLevel() &&
	    cachedCombatMaxHealth == player.getMaxHealth() &&
	    cachedCombatAttackFactor == attackFactor && cachedCombatDefenseFactor == defenseFactor &&
	    cachedCombatSlots == slots) {
		return cachedCombatValue;
	}
	cachedCombatValue = equipmentPolicy.combatProfile(
	    PlayerBotEquipmentAdapter::player(player), PlayerBotEquipmentAdapter::loadout(player));
	cachedCombatCycle = cycle;
	cachedCombatLevel = player.getLevel();
	cachedCombatMaxHealth = player.getMaxHealth();
	cachedCombatAttackFactor = attackFactor;
	cachedCombatDefenseFactor = defenseFactor;
	cachedCombatSlots = slots;
	return cachedCombatValue;
}

PlayerBotNavigationCostPolicy PlayerBotController::navigationCostPolicy(const Player& player, const PlayerBotCombatProfile* overrideCombat) const
{
	const PlayerBotCombatProfile combat = overrideCombat ? *overrideCombat : cachedCombatProfile(player);
	PlayerBotNavigationCostPolicy policy;
	policy.risk = riskProfile;
	policy.topologyExposureMs = static_cast<uint32_t>(std::min<uint64_t>(
	    static_cast<uint64_t>(player.getStepDuration()) * 16, std::numeric_limits<uint32_t>::max()));
	policy.expectedHealthLossPerSecond = PlayerBotHuntRegionAdapter::travelDangerSampler(combat);
	// Private, immutable dynamic evidence never enters the shared static-sample cache.
	const auto dynamic = travelSafety.dangerField(combat);
	policy.transientHealthLossPerSecond = [dynamic](const Position& position) { return dynamic->dangerAt(position); };
	const auto baseline = policy.expectedHealthLossPerSecond;
	policy.staticHealthLossPerSecond = baseline;
	if (!dynamic->empty()) {
		policy.expectedHealthLossPerSecond = [baseline, dynamic](const Position& position) {
			return std::max(baseline(position), dynamic->dangerAt(position));
		};
		policy.coarseDanger = PlayerBotHuntRegionAdapter::coarseDangerCache(combat, policy.transientHealthLossPerSecond);
		if (policy.coarseDanger) {
			policy.coarseDanger->dynamicIdentity = std::hash<std::string>{}(travelSafety.safetyIdentity()) | 1ULL;
		}
	} else {
		policy.coarseDanger = PlayerBotHuntRegionAdapter::coarseDangerCache(combat);
	}
	return policy;
}

bool PlayerBotController::processNpcApproach(Player* player, const Position& currentPosition, Npc* npc,
	const Position& coarseDestination, bool& unavailable)
{
	unavailable = false;
	if (!npc || npc->isRemoved()) {
		unavailable = true;
		return false;
	}

	const Position npcPosition = npc->getPosition();
	if (npcApproach.npcId != npc->getID() || npcApproach.coarseDestination != coarseDestination) {
		npcApproach.npcId = npc->getID();
		npcApproach.coarseDestination = coarseDestination;
		npcApproach.localDestination.reset();
		npcApproach.initialNpcPosition = npcPosition;
		npcApproach.observedNpcPosition = npcPosition;
		npcApproach.replans = 0;
		npcApproach.local = false;
	}
	if (Position::areInRange<3, 3, 0>(currentPosition, npcPosition)) {
		navigationRuntime.reset();
		return true;
	}

	const bool nearLivePosition = currentPosition.z == npcPosition.z &&
		std::max(Position::getDistanceX(currentPosition, npcPosition),
		         Position::getDistanceY(currentPosition, npcPosition)) <= npcLocalApproachDistance + 3;
	const bool withinRecoveryArea = npcApproach.initialNpcPosition &&
		npcApproach.initialNpcPosition->z == npcPosition.z &&
		std::max(Position::getDistanceX(*npcApproach.initialNpcPosition, npcPosition),
		         Position::getDistanceY(*npcApproach.initialNpcPosition, npcPosition)) <= npcLocalApproachDistance;
	if (!npcApproach.local && !nearLivePosition && currentPosition != coarseDestination) {
		PlayerBotNavigationRuntimeOutcome navigation;
		processNavigation(player, currentPosition, coarseDestination, &navigation);
		unavailable = navigation.fixedTargetRouteFailures >= maximumProgressionAttempts;
		return false;
	}
	if (!npcApproach.local) {
		if (!nearLivePosition || !withinRecoveryArea) {
			unavailable = true;
			return false;
		}
		npcApproach.local = true;
		navigationRuntime.reset();
		if (npcApproach.observedNpcPosition && *npcApproach.observedNpcPosition != npcPosition) {
			++npcApproach.replans;
			emit("npc_approach_replanned", currentPosition,
			     "\"npc_id\":" + std::to_string(npc->getID()) + ",\"reason\":\"provider_moved\"");
		}
		npcApproach.observedNpcPosition = npcPosition;
	}

	if (npcApproach.localDestination &&
	    !Position::areInRange<3, 3, 0>(*npcApproach.localDestination, npcPosition)) {
		if (!nearLivePosition || !withinRecoveryArea || npcApproach.replans >= maximumNpcLocalReplans) {
			unavailable = true;
			return false;
		}
		++npcApproach.replans;
		npcApproach.localDestination.reset();
		npcApproach.observedNpcPosition = npcPosition;
		navigationRuntime.reset();
		emit("npc_approach_replanned", currentPosition,
		     "\"npc_id\":" + std::to_string(npc->getID()) + ",\"reason\":\"provider_moved\"");
	}

	if (!npcApproach.localDestination) {
		npcApproach.localDestination = npcPosition;
	}

	PlayerBotNavigationRuntimeOutcome navigation;
	if (processNavigation(player, currentPosition, PlayerBotNavigationGoal::withinRange(npcPosition, 3, 3),
	                      &navigation, maximumNpcLocalPathNodes, true)) {
		if (Position::areInRange<3, 3, 0>(player->getPosition(), npc->getPosition())) return true;
		npcApproach.localDestination.reset();
		return false;
	}
	if (navigation.routeUnavailable) {
		npcApproach.localDestination.reset();
		navigationRuntime.reset();
		unavailable = true;
	}
	return false;
}

PlayerBotController::PlayerBotController(const Player& player, std::string controllerId,
	                            std::map<uint64_t, GameClock::time_point>& sharedHuntRegionCooldowns,
	                            PlayerBotTravelSafetyMemory& safetyMemory) :
	playerId(player.getID()), playerGuid(player.getGUID()), playerName(player.getName()),
	travelSafety(player.getID(), player.getGUID(), safetyMemory), fixtureDriver(playerBotTestPolicyFromEnvironment()),
	telemetry(player.getName(), player.getGUID(), std::move(controllerId)),
	inventoryPolicy(economyCatalog.sellValues(), [this](const Player& candidatePlayer, const Item& item) {
		return recoveryEquipmentProtected(item.getID()) || equipmentPolicy.evaluateUpgrade(PlayerBotEquipmentAdapter::player(candidatePlayer),
		                                      PlayerBotEquipmentAdapter::loadout(candidatePlayer),
		                                      PlayerBotEquipmentAdapter::item(item)).has_value();
	}, [this](uint16_t itemId) { return recoveryEquipmentProtected(itemId); }), huntCoordinator({
		{traversalCombatTimeout, traversalTargetSuppression},
		{maxCorpseSearchAttempts, maximumCorpseNavigationFailures, corpseNavigationSuspendThreshold,
		 std::chrono::milliseconds(corpseNavigationRetryInterval), corpseLootTimeout, preferredFoodCount},
		fixtureDriver.huntPatrol(),
	}, sharedHuntRegionCooldowns)
{}

void PlayerBotController::start(const Position& position, bool recovered, uint32_t recoveryCount)
{
	turnRouter.start();
	lastPosition = position;
	refreshItemValues();
	const bool startInHunt = !recovered && fixtureDriver.startInHunt();
	Player* controlledPlayer = g_game.getPlayerByID(playerId);
	const bool backpackUpgradeResumed = controlledPlayer && resumeBackpackUpgrade(*controlledPlayer, position);
	if (!turnRouter.running()) return;
	const bool departureComplete = controlledPlayer && departurePlanner.hasCompleted(departureSnapshot(*controlledPlayer));
	const bool departureRequired = controlledPlayer && departurePlanner.required(departureSnapshot(*controlledPlayer));
	const bool useGoalSelector = controlledPlayer && !backpackUpgradeResumed && !startInHunt &&
	                             (departureRequired || (!recovered && fixtureDriver.startWithGoalSelection()));
	if (!fixtureDriver.magicTrainingScenario() && !fixtureDriver.deferInitialization() && useGoalSelector &&
	    !selectTopLevelGoal(*controlledPlayer, position, "startup")) {
		return;
	}
	std::ostringstream lifecycle;
	size_t shopProviderCount = 0;
	size_t opaqueShopProviderCount = 0;
	size_t spellTrainerCount = 0;
	size_t travelOfferCount = 0;
	size_t opaqueTravelOfferCount = 0;
	size_t bankerProviderCount = 0;
	size_t capabilityAuditFindings = 0;
	for (const auto& entry : g_game.getNpcs()) {
		Npc* npc = entry.second;
		if (!npc || npc->isRemoved()) continue;
		const bool shop = playerBotNpcHasCapability(*npc, PlayerBotNpcCapability::Shop);
		const bool trainer = playerBotNpcHasCapability(*npc, PlayerBotNpcCapability::SpellTrainer);
		const bool travel = playerBotNpcHasCapability(*npc, PlayerBotNpcCapability::Travel);
		const bool banker = playerBotNpcHasCapability(*npc, PlayerBotNpcCapability::Banker);
		shopProviderCount += shop;
		if (!playerBotNpcDisabled(*npc) && !npc->getShopOffers().empty() && npc->hasOpaqueShopCondition()) {
			++opaqueShopProviderCount;
		}
		spellTrainerCount += trainer;
		if (travel) travelOfferCount += npc->getTravelOffers().size();
		if (travel) opaqueTravelOfferCount += std::count_if(npc->getTravelOffers().begin(), npc->getTravelOffers().end(),
			[](const NpcTravelOffer& offer) { return offer.hasOpaqueCondition; });
		bankerProviderCount += banker;
		const std::string* metadata = playerBotNpcMetadata(*npc);
		const bool emptyShopDeclaration = metadata && *metadata == "shop" && npc->getShopOffers().empty();
		const bool emptyTrainerDeclaration = metadata && *metadata == "spell_trainer" && npc->getSpellOffers().empty();
		const bool hiddenStructuredCapability = playerBotNpcDisabled(*npc) &&
			(!npc->getShopOffers().empty() || !npc->getSpellOffers().empty() || !npc->getTravelOffers().empty() || npc->isBanker());
		if (emptyShopDeclaration || emptyTrainerDeclaration || hiddenStructuredCapability) {
			++capabilityAuditFindings;
			emit("npc_capability_audit", npc->getPosition(),
			     "\"result\":\"warning\",\"reason\":" + jsonString(hiddenStructuredCapability ? "structured_capability_disabled" : "empty_declared_capability") +
			         ",\"npc_id\":" + std::to_string(npc->getID()) + ",\"npc_name\":" + jsonString(npc->getName()) +
			         ",\"metadata\":" + jsonString(metadata ? *metadata : "") + ",\"shop_offers\":" +
			         std::to_string(npc->getShopOffers().size()) + ",\"spell_offers\":" +
			         std::to_string(npc->getSpellOffers().size()) + ",\"travel_offers\":" +
			         std::to_string(npc->getTravelOffers().size()));
		}
	}
	emit("npc_capability_audit", position,
	     "\"result\":" + jsonString(capabilityAuditFindings == 0 ? "ok" : "warning") +
	         ",\"findings\":" + std::to_string(capabilityAuditFindings) + ",\"shop_providers\":" +
	         std::to_string(shopProviderCount) + ",\"spell_trainers\":" + std::to_string(spellTrainerCount) +
	         ",\"travel_offers\":" + std::to_string(travelOfferCount) + ",\"bankers\":" +
	         std::to_string(bankerProviderCount));
	lifecycle << "\"status\":\"online\",\"message\":\"Playerbot online\""
	          << ",\"recovered\":" << (recovered ? "true" : "false")
	          << ",\"recovery_count\":" << recoveryCount
	          << ",\"objective\":" << jsonString(backpackUpgradeResumed ? "buy_equipment" :
	                                                    (fixtureDriver.magicTrainingScenario() || fixtureDriver.deferInitialization()) ? "fixture_pending" :
	                                                    useGoalSelector ? PlayerBotGoalArbiter::goalName(progressionRuntime.activeGoal()) :
	                                                    (startInHunt ? "hunt" : "service"))
	          << ",\"step_speed\":" << (g_game.getPlayerByID(playerId) ? g_game.getPlayerByID(playerId)->getSpeed() : 0)
		          << ",\"spell_calibration_profiles\":" << survivalRuntime.calibrationSize()
		          << ",\"shop_providers\":" << shopProviderCount
		          << ",\"opaque_shop_providers\":" << opaqueShopProviderCount
		          << ",\"spell_trainers\":" << spellTrainerCount
		          << ",\"travel_offers\":" << travelOfferCount
		          << ",\"opaque_travel_offers\":" << opaqueTravelOfferCount
		          << ",\"bankers\":" << bankerProviderCount;
	telemetry.emit("lifecycle", position, lifecycle.str());
	if (controlledPlayer) {
		say(*controlledPlayer, recovered ? "Recovered after death and resumed control." : "Online and starting autonomous operation.");
		emitFixtureEvents(fixtureDriver.runSpellCalibration(*controlledPlayer), position);
		emitFixtureEvents(fixtureDriver.runAdaptiveChallenge(*controlledPlayer), position);
		emitFixtureEvents(fixtureDriver.runDepotRiskFallbackContract(), position);
		std::weak_ptr<PlayerBotController> weakController = weak_from_this();
		fixtureDriver.runMultibotLifecycleProbe(*controlledPlayer, recovered, [weakController] {
			if (auto controller = weakController.lock()) {
				controller->navigate();
				return true;
			}
			return false;
		});
		emitFixtureEvents(fixtureDriver.runDoorPassagesContract(*controlledPlayer), position);
		emitFixtureEvents(fixtureDriver.runShovelPassagesContract(*controlledPlayer), position);
		emitFixtureEvents(fixtureDriver.runBridgeShovelProbe(*controlledPlayer, navigationCostPolicy(*controlledPlayer)), position);
	}
	if (backpackUpgradeResumed) {
		// Durable backpack recovery owns the normal progression command until resolved.
	} else if (fixtureDriver.magicTrainingScenario() || fixtureDriver.deferInitialization()) {
		fixtureDriver.beginDelayedInitialization();
	} else if (useGoalSelector) {
		// The selected goal initialized its own executor state.
	} else if (startInHunt) {
		progressionRuntime.enterHunt();
		startHunt(g_game.getPlayerByID(playerId), position, "focused_fixture");
	} else if (fixtureDriver.depotScenario()) {
		progressionRuntime.enterService();
		huntTravelBudgetPhase = HuntTravelBudgetPhase::ReturnToDepot;
		turnRouter.setCyclePhase(CyclePhase::ReturnToDepot);
	} else {
		beginService(controlledPlayer, position, "startup");
	}
	setStage(ScenarioStage::Traverse, position);
	// Login fixtures run through Lua after controller creation. Let the real-map
	// depot fixture establish its Naji position before its first discovery pass.
	schedule(fixtureDriver.depotScenario() ? 2000 : fixtureDriver.magicTrainingScenario() ? 1000 : navigationInterval);
}

void PlayerBotController::schedule(uint32_t interval)
{
	if (!turnRouter.running()) return;
	if (pendingAsyncWalk && interval < asyncWalkFallbackDelayMs) {
		interval = asyncWalkFallbackDelayMs;
	}
	const auto deadline = GameClock::now() + std::chrono::milliseconds(interval);
	if (scheduledTurnEvent != 0) {
		if (scheduledTurnDeadline <= deadline) return;
		g_scheduler.stopEvent(scheduledTurnEvent);
	}
	const uint64_t generation = ++scheduledTurnGeneration;
	scheduledTurnDeadline = deadline;
	std::weak_ptr<PlayerBotController> weakController = shared_from_this();
	scheduledTurnEvent = g_scheduler.addEvent(createSchedulerTask(interval, ([weakController, generation, interval]() {
		if (std::shared_ptr<PlayerBotController> controller = weakController.lock()) {
			if (controller->scheduledTurnGeneration != generation) return;
			controller->scheduledTurnEvent = 0;
			controller->executingTurnDelayMs = interval;
			controller->executingTurnLateUs = PlayerBotHuntSliceTiming::latenessUs(controller->scheduledTurnDeadline,
			    GameClock::now());
			controller->navigate();
			controller->executingTurnDelayMs.reset();
		}
	})));
}

bool PlayerBotController::hasHouseAccess(const Player& player) const
{
	const auto now = GameClock::now();
	if (now >= houseAccessCheckedAt) {
		cachedHouseAccess = false;
		for (const auto& entry : g_game.map.houses.getHouses()) {
			if (entry.second && entry.second->isInvited(&player)) {
				cachedHouseAccess = true;
				break;
			}
		}
		houseAccessCheckedAt = now + std::chrono::seconds(30);
	}
	return cachedHouseAccess;
}

void PlayerBotController::wakeFromAsyncWork()
{
	// Schedule a 1ms timer rather than invoking navigate() directly inside
	// Dispatcher::taskList, so taskList drains and GameClock/timers never starve.
	if (turnRouter.running()) wakePendingAsyncTurn(1);
}

void PlayerBotController::wakePendingAsyncTurn(uint32_t delayMs)
{
	if (!pendingAsyncWalk) return;
	pendingAsyncWalk = false;
	asyncWalkFallbackDelayMs = 0;
	// Waking early is not a consumed turn, so a patrol search in progress survives it.
	const uint64_t previousGeneration = scheduledTurnGeneration;
	schedule(delayMs);
	if (huntPatrolRouteSearch && huntPatrolRouteSearch->scheduledGeneration == previousGeneration) {
		huntPatrolRouteSearch->scheduledGeneration = scheduledTurnGeneration;
	}
}

const char* PlayerBotController::stageName(ScenarioStage stage)
{
	return PlayerBotTurnRouter::scenarioStageName(stage);
}

void PlayerBotController::say(const Player& player, const std::string& text) const
{
	if (!g_playerBots.announcementsEnabled(playerGuid)) return;
	const auto now = GameClock::now();
	if (text == lastAnnouncement && now - lastAnnouncementAt < std::chrono::seconds(5)) return;
	lastAnnouncement = text;
	lastAnnouncementAt = now;
	g_game.broadcastMessage("[" + playerName + "][" + std::to_string(player.getLevel()) + "] " + text,
	                        MESSAGE_STATUS_CONSOLE_ORANGE);
}

void PlayerBotController::setStage(ScenarioStage stage, const Position& position)
{
	if (turnRouter.scenarioStage() == stage) {
		return;
	}

	const ScenarioStage previousStage = turnRouter.scenarioStage();
	turnRouter.setScenarioStage(stage);
	telemetry.emit("state_transition", position, std::string("\"from\":") + jsonString(stageName(previousStage)) +
	     ",\"to\":" + jsonString(stageName(stage)));
}

std::optional<PlayerBotTraversalTarget> PlayerBotController::clearTraversalTarget(const Position& position, const char* reason)
{
	const auto target = huntCoordinator.clearTraversalTarget();
	if (!target) {
		return std::nullopt;
	}

	telemetry.emit("target_changed", position, "\"previous_target_id\":" + std::to_string(target->id) +
	     ",\"target_id\":null,\"reason\":" + jsonString(reason));
	return target;
}

Item* PlayerBotController::findActionableSlottedItem(const Player& player, uint16_t itemId, slots_t& slot) const
{
	for (int32_t slotIndex = CONST_SLOT_FIRST; slotIndex <= CONST_SLOT_LAST; ++slotIndex) {
		const slots_t candidateSlot = static_cast<slots_t>(slotIndex);
		Item* item = player.getInventoryItem(candidateSlot);
		if (!item || !inventoryPolicy.isActionableSlottedItem(player, *item, candidateSlot, itemId)) {
			continue;
		}
		slot = candidateSlot;
		return item;
	}
	return nullptr;
}

uint32_t PlayerBotController::getSaleItemCount(const Player& player, uint16_t itemId) const
{
	uint32_t count = inventoryPolicy.backpackSaleItemCount(player, itemId);
	slots_t slot = CONST_SLOT_WHEREEVER;
	if (Item* slotted = findActionableSlottedItem(player, itemId, slot)) {
		count += slotted->getItemCount();
	}
	return count;
}

playerbot::PlayerBotTelemetrySummary PlayerBotController::telemetrySummary() const
{
	playerbot::PlayerBotTelemetrySummary summary;
	summary.state = turnRouter.stateName();
	summary.goal = objectiveName();
	summary.phase = cyclePhaseName();
	summary.activity = stageName(turnRouter.scenarioStage());
	if (const auto activeTarget = huntCoordinator.activeTarget()) {
		summary.target = playerbot::PlayerBotTelemetryTarget{activeTarget->id, activeTarget->position};
	}
	if (const Player* player = g_game.getPlayerByID(playerId);
	    player && player->isPlayerBot() && player->getGUID() == playerGuid) {
		summary.playerStateAvailable = true;
		summary.health = player->getHealth();
		summary.maximumHealth = player->getMaxHealth();
		summary.mana = player->getMana();
		summary.maximumMana = player->getMaxMana();
		summary.level = player->getLevel();
		summary.freeCapacity = player->getFreeCapacity();
		summary.carriedGold = player->getMoney();
		summary.bankBalance = player->getBankBalance();
		summary.healthPotions = inventoryPolicy.inventoryItemCount(*player, recoveryPotionItemId(player->getVocationId()));
		summary.supplies = supplyStocks(*player);
		if (player->getWalkDelay() > 0) summary.waitingReason = "walk_delay";
		else if (!player->canDoAction()) summary.waitingReason = "action_delay";
	}
	if (adversityWait.active()) summary.waitingReason = "adversity_wait";
	if (huntCoordinator.planningActive()) summary.planning = "hunt";
	else if (sellLootSearch || sellLootSearchPending) summary.planning = "sell_loot";
	else if (huntTravelWork) summary.planning = "route";
	summary.planningResetsIdle = !summary.planning.empty();
	if (summary.planning.empty() && (turnRouter.cyclePhase() == CyclePhase::ReturnToDepot ||
	                                  turnRouter.cyclePhase() == CyclePhase::DepositLoot) &&
	    depotWorkflow.snapshot().stage == PlayerBotDepotStage::Discover) summary.planning = "depot";
	if (travelSafety.isWithdrawing()) summary.recovery = "travel_withdrawal";
	else if (travelSafety.isDeferred()) summary.waitingReason = "travel_threat";
	if (supplyRecovery.active()) summary.recovery = "supply";
	else if (huntCoordinator.retreatingFromDanger()) summary.recovery = "danger_retreat";
	return summary;
}

void PlayerBotController::emitFixtureEvents(const std::vector<playerbot::PlayerBotFixtureEvent>& events, const Position& position) const
{
	for (const auto& event : events) emit(event.name, position, event.fields);
}

void PlayerBotController::cancelHuntPlanning(const char* reason, const Position& position)
{
	// An in-flight selection is charged by its scope guard after the call ends.
	// Queued requests must not retain a place after planning is abandoned.
	PlayerBotPlanningBudget& budget = playerBotHuntPlanningBudget();
	if (!budget.isActive(playerId)) budget.cancel(playerId, PlayerBotPlanningBudget::Clock::now());
	huntTravelWork.reset();
	huntTransportIncompleteCache.reset();
	huntRouteRetention.clear();
	selectedHuntRoute.reset();
	flushHuntPlanningSlice();
	const PlayerBotHuntRuntimeOutcome outcome = huntCoordinator.cancelPlanning();
	if (telemetry.terminalLogged() || outcome.planningPass == 0) return;
	telemetry.emit("hunt_region_scan", position, "\"phase\":\"cancelled\",\"reason\":" +
	    jsonString(reason) + ",\"planning_pass\":" + std::to_string(outcome.planningPass) +
	    ",\"scoring_revision\":" + std::to_string(outcome.scoringRevision));
}

void PlayerBotController::stop(const char* reason, const Position& position)
{
	if (telemetry.terminalLogged()) {
		return;
	}

	clearTrainerWork();
	retirePreparation(g_game.getPlayerByID(playerId), position, reason);
	emitDepotDiscovery(PlayerBotDepotDiscoveryTelemetry::Result::Cancelled, position, reason);
	cancelHuntPlanning(reason, position);
	const bool wasRunning = turnRouter.running();
	const char* previous = turnRouter.stateName();
	turnRouter.stop();
	if (scheduledTurnEvent != 0) {
		g_scheduler.stopEvent(scheduledTurnEvent);
		scheduledTurnEvent = 0;
		++scheduledTurnGeneration;
	}
	resetNavigation();
	if (wasRunning) {
		telemetry.emit("state_transition", position, std::string("\"from\":") + jsonString(previous) +
		     ",\"to\":" + jsonString(turnRouter.stateName()));
		if (!deathObserved) {
			if (Player* player = g_game.getPlayerByID(playerId)) say(*player, "Stopped: " + std::string(reason) + '.');
		}
	}
	telemetry.emitTerminal(reason, position, telemetrySummary());
}

void PlayerBotController::pause(const Position& position)
{
	if (!turnRouter.running()) return;
	const bool trainerInterrupted = trainerDiscovery.has_value() || trainerArbitration.completed() || trainerGoalSelectionPending ||
	    progressionRuntime.session().active(PlayerBotProgressionProcedure::LearnSpell);
	clearTrainerWork();
	if (trainerInterrupted) {
		progressionRuntime.finish();
		resetNavigation();
		trainerGoalSelectionPending = true; // Resume at arbitration, never a stale paid leg.
	}
	retirePreparation(g_game.getPlayerByID(playerId), position, "paused");
	PlayerBotPlanningBudget& budget = playerBotHuntPlanningBudget();
	if (!budget.isActive(playerId)) budget.cancel(playerId, PlayerBotPlanningBudget::Clock::now());
	const char* previous = turnRouter.stateName();
	turnRouter.pause();
	telemetry.emit("state_transition", position, std::string("\"from\":") + jsonString(previous) +
	     ",\"to\":" + jsonString(turnRouter.stateName()));
}

std::optional<PlayerBotNavigationGoal> PlayerBotController::adversityWaitDestination(Player& player,
    const Position& position) const
{
	// Walking topology only: a stranded bot must not spend its last coins on a
	// boat just to idle. A disconnected depot or temple means resting in place.
	const PlayerBotTopology& topology = PlayerBotTopology::instance();
	const auto distances = topology.cachedDistancesFrom(position,
	    g_game.findItemOfType(&player, ropeItemId, true) != nullptr,
	    g_game.findItemOfType(&player, shovelToolItemId, true) != nullptr, player.getLevel());
	std::optional<uint32_t> bestCost;
	std::vector<Position> best;
	for (const auto& entry : g_game.map.getDepotLockerPositions()) {
		for (const Position& locker : entry.second) {
			uint16_t lockerItemId = 0;
			if (!findDepotLocker(locker, entry.first, lockerItemId)) continue;
			std::vector<Position> approaches;
			for (int32_t x = -1; x <= 1; ++x) for (int32_t y = -1; y <= 1; ++y) {
				const Position approach(locker.x + x, locker.y + y, locker.z);
				if ((x || y) && playerBotStableApproachTile(g_game.map.getTile(approach), player)) approaches.push_back(approach);
			}
			if (approaches.empty()) continue;
			const auto cost = topology.distanceTo(*distances, PlayerBotNavigationGoal::anyOf(approaches));
			if (cost && (!bestCost || *cost < *bestCost)) {
				bestCost = cost;
				best = std::move(approaches);
			}
		}
	}
	if (!best.empty()) return PlayerBotNavigationGoal::anyOf(std::move(best));
	if (const Town* town = player.getTown()) {
		const auto temple = PlayerBotNavigationGoal::withinRange(town->getTemplePosition(), 2, 2);
		if (topology.distanceTo(*distances, temple)) return temple;
	}
	return std::nullopt;
}

void PlayerBotController::beginAdversityWait(const char* reason, const Position& position)
{
	if (telemetry.terminalLogged() || !turnRouter.running()) return;
	const auto now = GameClock::now();
	if (!adversityWait.begin(reason, now)) {
		schedule(navigationInterval); // the running wait keeps its cause; keep its turns alive
		return;
	}
	Player* player = g_game.getPlayerByID(playerId);
	// Release every workflow the failed episode owned. Debt bookkeeping, owned
	// recovery equipment and hunt cooldowns stay: they are evidence, not budget.
	clearTrainerWork();
	retirePreparation(player, position, reason);
	emitDepotDiscovery(PlayerBotDepotDiscoveryTelemetry::Result::Cancelled, position, reason);
	cancelHuntPlanning(reason, position);
	serviceRouteSearch.reset();
	serviceWorkflow.reset(PlayerBotServiceIntent::Resupply, supplyRecovery.active());
	if (player) {
		finishHuntRegion(*player, position, reason);
		huntCoordinator.resetLoot();
		player->closeContainer(corpseContainerId);
	}
	clearTraversalTarget(position, reason);
	huntDepartureHealth.reset();
	setStage(ScenarioStage::Traverse, position);
	setCyclePhase(CyclePhase::Idle, position, "adversity_wait");
	resetNavigation();
	adversityWaitGoal = player ? adversityWaitDestination(*player, position) : std::nullopt;
	emit("adversity_wait", position, "\"phase\":\"started\",\"reason\":" + jsonString(reason) +
	    ",\"destination\":" + (adversityWaitGoal ? positionJson(adversityWaitGoal->representative()) : std::string("null")) +
	    ",\"wait_count\":" + std::to_string(adversityWait.count()) +
	    ",\"rest_ms\":" + std::to_string(std::chrono::duration_cast<std::chrono::milliseconds>(
	        PlayerBotAdversityWait::restDuration).count()));
	if (player) say(*player, "Waiting at the depot after " + std::string(reason) + '.');
	// Callers that used to stop do not schedule; the wait owns the next turn.
	schedule(SCHEDULER_MINTICKS);
}

void PlayerBotController::restAdversityWait(const Position& position, const char* arrival)
{
	if (!adversityWait.rest(GameClock::now())) return;
	adversityWaitGoal.reset();
	resetNavigation();
	emit("adversity_wait", position, "\"phase\":\"arrived\",\"reason\":" + jsonString(adversityWait.reason()) +
	    ",\"arrival\":" + jsonString(arrival) + ",\"wait_count\":" + std::to_string(adversityWait.count()) +
	    ",\"remaining_ms\":" + std::to_string(adversityWait.remainingMs(GameClock::now())));
}

void PlayerBotController::processAdversityWait(Player* player, const Position& currentPosition)
{
	// Survival first: the wait never leaves an attacker unanswered or a hungry bot unfed.
	if (handleFood(player, currentPosition)) {
		schedule(blockedRouteRetryInterval);
		return;
	}
	if (huntCoordinator.hasDefensiveCombat()) {
		processDefensiveCombat(player, currentPosition);
		return;
	}
	if (attackDefensiveThreat(player, currentPosition)) {
		schedule(navigationInterval);
		return;
	}
	const auto now = GameClock::now();
	if (adversityWait.phase() == PlayerBotAdversityWaitPhase::Approach) {
		const bool hasGoal = adversityWaitGoal.has_value();
		const bool expired = adversityWait.approachExpired(now);
		if (const char* immediate = playerBotAdversityWaitApproachArrival(hasGoal, expired, false, false, 0, false, 0, maximumProgressionAttempts)) {
			restAdversityWait(currentPosition, immediate);
		} else {
			PlayerBotNavigationRuntimeOutcome outcome;
			const bool reached = processNavigation(player, currentPosition, *adversityWaitGoal, &outcome);
			if (!telemetry.terminalLogged() && adversityWait.phase() == PlayerBotAdversityWaitPhase::Approach) {
				if (const char* arrival = playerBotAdversityWaitApproachArrival(
				        true, false, reached, outcome.plan.attempted, outcome.plan.fare,
				        outcome.routeUnavailable, outcome.fixedTargetRouteFailures, maximumProgressionAttempts)) {
					restAdversityWait(currentPosition, arrival);
				} else {
					schedule(navigationInterval);
					return;
				}
			}
		}
		if (telemetry.terminalLogged()) return;
	}
	if (!adversityWait.due(now)) {
		schedule(PlayerBotAdversityWait::restTurnIntervalMs);
		return;
	}
	const std::string reason = adversityWait.finish();
	preparationBudget.reset();
	huntSupplyHandoff.reset();
	huntCoordinator.resetScopeExhaustion();
	recoveryProgress.resume();
	serviceRouteRetry.reset();
	supplyRecovery.clearRestockDeferral();
	unfundedReadinessRepairFunds.reset();
	readinessRepairFailures = 0;
	emit("adversity_wait", currentPosition, "\"phase\":\"resumed\",\"reason\":" + jsonString(reason) +
	    ",\"wait_count\":" + std::to_string(adversityWait.count()));
	if (selectTopLevelGoal(*player, currentPosition, "adversity_wait_resumed")) schedule(SCHEDULER_MINTICKS);
}

bool PlayerBotController::findPath(Player* player, const Position& target, std::vector<Direction>& result, const FindPathParams& pathParams)
{
	const auto startedAt = std::chrono::steady_clock::now();
	const bool found = player->getPathTo(target, result, pathParams);
	telemetry.recordPathfinding(std::chrono::duration_cast<std::chrono::microseconds>(
		std::chrono::steady_clock::now() - startedAt), found);
	return found;
}

void PlayerBotController::resetNavigation()
{
	navigationRuntime.reset();
	localBlockerPolicy.reset();
	traffic.endGiveWay();
	travelSafety.resetNavigationExposure();
	navigationPlanningRisk.reset();
	rangedMovement.clear();
	rangedMovement.clearBlockedPositions();
	huntPatrolValidationDestination.reset();
	huntPatrolValidationOrigin.reset();
	huntPatrolOutboundPlan.reset();
	huntPatrolPreflightBlockedPositions.clear();
	huntPatrolValidatedDestination.reset();
}

PlayerBotNavigationRuntimeOutcome PlayerBotController::observeNavigationPlan(Player& player,
    const PlayerBotNavigationGoal& goal, PlayerBotNavigationRoutePlan plan, bool startsNavigation,
    const PlayerBotNavigationCostPolicy* originalPolicy)
{
	auto livePolicy = navigationCostPolicy(player);
	if (originalPolicy) livePolicy.risk = originalPolicy->risk;
	const auto& policy = originalPolicy ? *originalPolicy : livePolicy;
	auto exposure = PlayerBotTravelSafetyCoordinator::routeExposure(player, player.getPosition(), plan, policy);
	const auto combat = cachedCombatProfile(player);
	const auto refreshed = exposure.refreshed(*travelSafety.dangerField(combat));
	const auto rejected = playerBotNavigationTransientRejection(plan, livePolicy,
	    [&player](const PlayerBotNavigationStep& step) { return step.action == PlayerBotNavigationAction::Move ?
	        player.getStepDuration(step.direction) : 1000u; });
	// Replacement is one dispatcher operation: never leave a prior route's
	// exposure or observation epoch attached to newly installed steps.
	travelSafety.beginNavigationExposure(player.getPosition());
	navigationPlanningRisk = policy.risk;
	if (rejected || refreshed.transientRiskRejected) {
		navigationRuntime.deferPlan();
		travelSafety.deferUnsafe(player.getPosition(), rejected ? *rejected : refreshed.maximumHealthLossPerSecond,
		    "installed_route_threat", [this](const char* event, const Position& pos, const std::string& fields) {
			    emit(event, pos, fields);
		    });
		PlayerBotNavigationRuntimeOutcome outcome;
		outcome.routeUnsafe = true;
		return outcome;
	}
	if (plan.metrics.result == PlayerBotNavigationResult::Reached) {
		plan.metrics.dangerCost = std::max(plan.metrics.dangerCost, refreshed.dangerCost);
		plan.metrics.maximumHealthLossPerSecond = std::max(plan.metrics.maximumHealthLossPerSecond, refreshed.maximumHealthLossPerSecond);
		travelSafety.installNavigationExposure(std::move(exposure));
	}
	return navigationRuntime.observePlan({goal, std::move(plan), player.canDoAction(), startsNavigation,
	    GameClock::now()});
}

void PlayerBotController::onDeath(const Player& player, const Creature* killer, const Creature* mostDamageKiller)
{
	if (deathObserved || player.getID() != playerId) {
		return;
	}
	deathObserved = true;
	lastPosition = player.getPosition();
	if (huntCoordinator.huntActive() && turnRouter.cyclePhase() == CyclePhase::Hunt &&
	    turnRouter.scenarioStage() == ScenarioStage::TraversalCombat) {
		const auto now = GameClock::now();
		huntCoordinator.observeHuntDeath(true, now, huntRegionCooldown);
	} else {
		const auto now = GameClock::now();
		huntCoordinator.observeHuntDeath(false, now, huntRegionCooldown);
	}
	finishHuntRegion(player, lastPosition, "death");
	std::ostringstream fields;
	fields << "\"status\":\"dead\",\"level\":" << player.getLevel()
	       << ",\"health\":" << player.getHealth() << ",\"objective\":" << jsonString(objectiveName())
	       << ",\"state\":" << jsonString(turnRouter.stateName())
	       << ",\"target_id\":";
	const auto activeTarget = huntCoordinator.activeTarget();
	fields << (activeTarget ? std::to_string(activeTarget->id) : "null");
	fields << ",\"killer_id\":" << (killer ? std::to_string(killer->getID()) : "null")
	       << ",\"killer_name\":" << (killer ? jsonString(killer->getName()) : "null")
	       << ",\"killer_type\":" << (killer ? jsonString(killer->getPlayer() ? "player" : killer->getMonster() ? "monster" : "other") : "null")
	       << ",\"most_damage_id\":" << (mostDamageKiller ? std::to_string(mostDamageKiller->getID()) : "null")
	       << ",\"most_damage_name\":" << (mostDamageKiller ? jsonString(mostDamageKiller->getName()) : "null");
	telemetry.emit("lifecycle", lastPosition, fields.str());
}

Item* PlayerBotController::findNavigationItem(const PlayerBotNavigationStep& step, uint16_t itemId) const
{
	if (itemId == 0) itemId = step.itemId;
	Tile* tile = g_game.map.getTile(step.target);
	if (!tile) {
		return nullptr;
	}
	if (Item* ground = tile->getGround(); ground && ground->getID() == itemId) {
		return ground;
	}
	if (TileItemVector* items = tile->getItemList()) {
		for (Item* item : *items) {
			if (item->getID() == itemId) {
				return item;
			}
		}
	}
	return nullptr;
}

std::optional<PlayerBotNavigationStep> PlayerBotController::resolveTopologyPortal(
	Player& player, const PlayerBotNavigationStep& portal,
	const std::set<Position>& blockedPositions) const
{
	PlayerBotNavigationStep step = portal;
	if (portal.action == PlayerBotNavigationAction::UseShovel) {
		return PlayerBotNavigator().resolveShovelPassage(
		    player, player.getPosition(), portal, blockedPositions, step) ?
		    std::optional<PlayerBotNavigationStep>(step) : std::nullopt;
	}
	Tile* tile = g_game.map.getTile(portal.target);
	if (!tile) return step;
	if (Item* door = usableClosedDoor(*tile, player)) {
		step.action = PlayerBotNavigationAction::UseDoor;
		step.itemId = door->getID();
		step.expectedItemId = *playerBotPassageOpenItemId(*door);
		return step;
	}
	if (portal.action == PlayerBotNavigationAction::Move ||
	    portal.action == PlayerBotNavigationAction::UseDoor) {
		const Position currentPosition = player.getPosition();
		const Direction direction = getDirectionTo(currentPosition, portal.target);
		PlayerBotNavigationStep move;
		if (getNextPosition(direction, currentPosition) == portal.target &&
		    PlayerBotNavigator().resolveMove(player, currentPosition, direction, blockedPositions, move)) {
			move.topologyPortal = true;
			return move;
		}
	}
	return step;
}

bool PlayerBotController::executeNavigationStep(Player* player, const PlayerBotNavigationStep& step)
{
	const auto stepCombat = cachedCombatProfile(*player);
	if (!travelSafety.isEscapeDispatch() && !travelSafety.stepSafe(*player, step, stepCombat, riskProfile)) {
		travelSafety.deferUnsafe(player->getPosition(), navigationCostPolicy(*player).dangerAt(step.expectedPosition),
		    "step_threat", [this](const char* event, const Position& pos, const std::string& fields) {
			    emit(event, pos, fields);
		    });
		return false;
	}
	telemetry.recordActionAttempt();
	if (step.action == PlayerBotNavigationAction::Move) {
		if (!fixtureDriver.navigationStepCommand().dispatch) {
			return true;
		}
		g_game.playerMove(playerId, step.direction);
		return true;
	}
	if (step.action == PlayerBotNavigationAction::NpcTravel) {
		if (player->isPzLocked()) return false;
		Npc* npc = g_game.getNpcByID(step.npcId);
		const bool offerAvailable = npc && playerBotNpcHasCapability(*npc, PlayerBotNpcCapability::Travel) &&
			std::any_of(npc->getTravelOffers().begin(), npc->getTravelOffers().end(), [&step](const NpcTravelOffer& offer) {
				return offer.destination == step.expectedPosition && offer.dialogue == step.dialogue && !offer.hasOpaqueCondition &&
				       !offer.hasOpaqueAction && offer.price == step.price && offer.level == step.minimumLevel &&
				       offer.premium == step.premium;
			});
		if (!offerAvailable || !playerBotNpcTravelOfferEligible(
		        player->getLevel(), player->isPremium(), player->getMoney() + player->getBankBalance(),
		        step.minimumLevel, step.premium, step.price, false, false) ||
		    npc->getPosition().z != player->getPosition().z ||
		    std::max(Position::getDistanceX(npc->getPosition(), player->getPosition()),
		             Position::getDistanceY(npc->getPosition(), player->getPosition())) > 3) return false;
		if (!huntTravelFareAffordable(*player, step.price, huntTravelBudgetPhase)) {
			telemetry.emit("npc_travel", player->getPosition(),
			     "\"result\":\"refused\",\"reason\":" +
			         jsonString(playerBotHuntTravelFareRejectionReason(huntTravelBudgetPhase)) +
			         ",\"budget_phase\":" + jsonString(playerBotHuntTravelBudgetPhaseName(huntTravelBudgetPhase)) +
			         ",\"npc_id\":" + std::to_string(step.npcId) + ",\"npc_name\":" + jsonString(npc->getName()) +
			         ",\"fare\":" + std::to_string(step.price) + ",\"return_fare_reserve\":" +
			         std::to_string(huntTravelReturnFareReserve(huntTravelBudgetPhase)) +
			         ",\"recovery_funds_reserve\":" +
			         std::to_string(huntTravelRecoveryFundsReserve(*player, huntTravelBudgetPhase)));
			return false;
		}
		const bool trainerTravel = progressionRuntime.session().active(PlayerBotProgressionProcedure::LearnSpell);
		const uint64_t moneyBefore = player->getMoney() + player->getBankBalance();
		npc->receiveSpeech(player, TALKTYPE_PRIVATE_PN, "hi");
		for (const std::string& phrase : step.dialogue) {
			npc->receiveSpeech(player, TALKTYPE_PRIVATE_PN, phrase);
		}
		const bool travelled = player->getPosition() == step.expectedPosition;
		const uint64_t moneyAfter = player->getMoney() + player->getBankBalance();
		if (trainerTravel) {
			const bool receipt = playerBotTrainerTravelReceipt(travelled, moneyBefore, moneyAfter, step.price);
			trainerTravelReceiptFailed = !receipt;
			if (receipt) trainerFareRemaining -= step.price; // Admission checked the complete remaining quote.
			trainerJourneyNeedsRoute = true;
			if (trainerJourney) trainerJourney->evidence.reset();
			emit("trainer_travel_receipt", player->getPosition(),
			    "\"result\":" + jsonString(receipt ? "verified" : "failed") +
			    ",\"fare\":" + std::to_string(step.price) +
			    ",\"remaining_fare\":" + std::to_string(trainerFareRemaining) +
			    ",\"money_before\":" + std::to_string(moneyBefore) +
			    ",\"money_after\":" + std::to_string(moneyAfter));
		}
		if (!travelled) {
			unavailableTravelOffers[{step.npcId, step.expectedPosition}] =
				GameClock::now() + std::chrono::minutes(5);
		}
		telemetry.emit("npc_travel", player->getPosition(),
		     std::string("\"result\":") + jsonString(travelled ? "success" : "failed") +
		         ",\"npc_id\":" + std::to_string(step.npcId) + ",\"npc_name\":" + jsonString(npc->getName()) +
		         ",\"destination\":{\"x\":" + std::to_string(step.expectedPosition.x) +
		         ",\"y\":" + std::to_string(step.expectedPosition.y) + ",\"z\":" +
		         std::to_string(static_cast<uint16_t>(step.expectedPosition.z)) + "}");
		if (travelled) say(*player, "Travelled with " + npc->getName() + " toward the current objective.");
		return travelled;
	}

	Tile* tile = g_game.map.getTile(step.target);
	Item* target = step.action == PlayerBotNavigationAction::UseShovel && tile ?
	    playerBotShovelPassageItem(*tile, step.itemId) : findNavigationItem(step);
	const int32_t stackPosition = target && tile ? tile->getThingIndex(target) : -1;
	if (!target || stackPosition < 0 || stackPosition > UINT8_MAX) {
		return false;
	}

	if (step.action == PlayerBotNavigationAction::UseDoor &&
	    (!playerBotCanTraverseDoor(*player, *target) ||
	     playerBotPassageOpenItemId(*target) != std::optional<uint16_t>(step.expectedItemId))) return false;

	if (step.action == PlayerBotNavigationAction::UseRope ||
	    step.action == PlayerBotNavigationAction::UseShovel) {
		const uint16_t toolId = step.action == PlayerBotNavigationAction::UseRope ? ropeItemId : 2554;
		Item* tool = g_game.findItemOfType(player, toolId, true);
		if (!tool) {
			return false;
		}
		g_game.playerUseItemEx(playerId, Position(0xFFFF, 0, 0), 0, tool->getClientID(), step.target,
		                         static_cast<uint8_t>(stackPosition), target->getClientID());
		return true;
	}

	g_game.playerUseItem(playerId, step.target, static_cast<uint8_t>(stackPosition), 0, target->getClientID());
	return true;
}

uint32_t PlayerBotController::navigationDecisionDelay(const Player& player) const
{
	const uint32_t walkDelay = static_cast<uint32_t>(std::max<int32_t>(0, player.getWalkDelay()));
	return std::max<uint32_t>(SCHEDULER_MINTICKS, std::max(walkDelay, player.getNextActionTime()));
}

void PlayerBotController::onHealthDrain(const Player& player, uint32_t damage)
{
	survivalRuntime.observeHealthDrain(player.getID() == playerId);
	if (player.getID() == playerId) {
		wakePendingAsyncTurn(SCHEDULER_MINTICKS);
		if (huntCoordinator.huntActive()) {
			huntCoordinator.observeHuntDamage(damage, isActiveHuntCombat(player));
		}
	}
}

void PlayerBotController::onLevelRestoration(const Player& player, uint32_t health, uint32_t mana)
{
	if (player.getID() == playerId && huntCoordinator.huntActive() && huntRegionReached &&
	    turnRouter.cyclePhase() == CyclePhase::Hunt) {
		huntCoordinator.observeHuntLevelRestoration(health, mana);
	}
}

void PlayerBotController::onCombatDamage(Creature* attacker, const Creature& target, uint32_t damage)
{
	survivalRuntime.observeCombatDamage(attacker ? attacker->getID() : 0, target.getID(), playerId, damage);
	if (target.getID() == playerId) wakePendingAsyncTurn(SCHEDULER_MINTICKS);
}

PlayerBotNavigationResult PlayerBotController::planLocalSnapshotOrLive(
	Player& player, const Position& start, const PlayerBotNavigationGoal& goal,
	const std::set<Position>& blockedPositions, std::deque<PlayerBotNavigationStep>& steps,
	uint64_t& expandedNodes, uint64_t maximumExpandedNodes, Position* closestPosition,
	const PlayerBotNavigationCostPolicy* costPolicy, PlayerBotNavigationCostSummary* costSummary,
	bool sameFloorOnly) const
{
	PlayerBotNavigationResult res = PlayerBotNavigationResult::NodeLimit;
	bool usedSnapshot = false;
	if (!hasHouseAccess(player)) {
		const auto combat = cachedCombatProfile(player);
		const auto workerDanger = PlayerBotHuntRegionAdapter::workerDangerSnapshot(
		    combat, travelSafety.dangerField(combat));
		const auto navSnap = PlayerBotNavSnapshot::current(g_game.map);
		if (navSnap && workerDanger.enabled) {
			PlayerBotNavActorSnapshot actor;
			actor.level = player.getLevel();
			actor.stepSpeed = static_cast<const Creature&>(player).getStepSpeed();
			actor.cardinalStepMs = player.getStepDuration(DIRECTION_NORTH);
			actor.diagonalStepMs = player.getStepDuration(DIRECTION_NORTHEAST);
			actor.actionMs = static_cast<uint32_t>(std::max<int32_t>(0, g_config.getNumber(ConfigManager::ACTIONS_DELAY_INTERVAL)));
			actor.exActionMs = static_cast<uint32_t>(std::max<int32_t>(0, g_config.getNumber(ConfigManager::EX_ACTIONS_DELAY_INTERVAL)));
			actor.canUseRope = g_game.findItemOfType(&player, playerbot::ropeItemId, true) != nullptr;
			actor.canUseShovel = g_game.findItemOfType(&player, shovelToolItemId, true) != nullptr;
			actor.pzLocked = player.isPzLocked();
			if (const Tile* curTile = player.getTile()) {
				actor.sourceInPvpZone = curTile->hasFlag(TILESTATE_PVPZONE);
				actor.sourceInNoPvpZone = curTile->hasFlag(TILESTATE_NOPVPZONE);
				actor.sourceInProtectionZone = curTile->hasFlag(TILESTATE_PROTECTIONZONE);
			}
			std::vector<uint64_t> blockedKeys;
			if (!blockedPositions.empty()) {
				blockedKeys.reserve(blockedPositions.size());
				for (const Position& p : blockedPositions) {
					blockedKeys.push_back((static_cast<uint64_t>(p.z) << 32) | (static_cast<uint64_t>(p.x) << 16) | p.y);
				}
				if (blockedKeys.size() > 16) std::sort(blockedKeys.begin(), blockedKeys.end());
			}
			const PlayerBotNavigationRiskProfile risk = costPolicy ? costPolicy->risk : riskProfile;
			PlayerBotRouteChanges::TileSet watched;
			const bool observe = PlayerBotRouteChanges::hasObserver();
			const auto graphSnap = PlayerBotTopology::instance().snapshotGraph();
			res = playerBotPlanLocalSnapshot(
			    *navSnap, actor, workerDanger, risk, start, goal, blockedKeys, maximumExpandedNodes,
			    steps, expandedNodes, closestPosition, costSummary, sameFloorOnly,
			    observe ? &watched : nullptr, graphSnap.get());
			if (observe && !watched.empty()) {
				PlayerBotRouteChanges::absorbTiles(watched);
			}
			usedSnapshot = true;
		}
	}
	if (!usedSnapshot) {
		const PlayerBotNavigator navigator;
		res = navigator.planFrom(player, start, goal, blockedPositions, steps, expandedNodes,
		                         maximumExpandedNodes, closestPosition, costPolicy, costSummary, sameFloorOnly);
	}
	return res;
}

PlayerBotNavigationRoutePlan PlayerBotController::planNavigationRoute(Player& player, const Position& destination,
	                                                                    const std::set<Position>& blockedPositions,
	                                                                    uint64_t maximumExpandedNodes,
	                                                                    bool sameFloorOnly) const

{
	return planNavigationRoute(player, PlayerBotNavigationGoal::exact(destination), blockedPositions, maximumExpandedNodes,
	                           sameFloorOnly);
}

PlayerBotNavigationRoutePlan PlayerBotController::planCompleteNavigationRoute(
	Player& player, const Position& destination, const std::set<Position>& blockedPositions,
	uint64_t maximumExpandedNodes) const

{
	return planCompleteNavigationRoute(player, player.getPosition(), destination, blockedPositions, maximumExpandedNodes);
}

PlayerBotNavigationRoutePlan PlayerBotController::planCompleteNavigationRoute(
	Player& player, const Position& start, const Position& destination, const std::set<Position>& blockedPositions,
	uint64_t maximumExpandedNodes) const
{
	PlayerBotNavigationRoutePlan plan;
	plan.metrics.attempted = true;
	plan.metrics.result = PlayerBotNavigationResult::Reached;
	plan.metrics.dangerEvidence = PlayerBotNavigationDangerEvidence::Detailed;
	plan.metrics.waypoint = destination;
	if (start != destination && blockedPositions.count(destination) != 0) {
		plan.metrics.result = PlayerBotNavigationResult::Unreachable;
		return plan;
	}
	const auto startedAt = std::chrono::steady_clock::now();
	const PlayerBotNavigationCostPolicy costPolicy = navigationCostPolicy(player);
	plan.metrics.dangerAware = costPolicy.enabled();
	const PlayerBotNavigator navigator;
	const PlayerBotTopology& topology = PlayerBotTopology::instance();
	const bool canUseRope = g_game.findItemOfType(&player, playerbot::ropeItemId, true) != nullptr;
	const bool canUseShovel = g_game.findItemOfType(&player, shovelToolItemId, true) != nullptr;
	Position segmentStart = start;
	std::set<Position> portalDestinations;
	uint64_t travelMs = 0;
	auto stepDuration = [&player](const PlayerBotNavigationStep& step) -> uint32_t {
		return step.action == PlayerBotNavigationAction::Move ? player.getStepDuration(step.direction) : 1000;
	};
	while (segmentStart != destination) {
		const auto topologyRoute = plannedTopologyRoute(topology, segmentStart, destination, blockedPositions, canUseRope,
		                                                canUseShovel, player.getLevel(), costPolicy);
		if (!topologyRoute) {
			plan.metrics.result = PlayerBotNavigationResult::Unreachable;
			break;
		}
		std::deque<PlayerBotNavigationStep> segment;
		uint64_t segmentNodes = 0;
		PlayerBotNavigationCostSummary segmentCost;
		const PlayerBotNavigationResult result = planLocalSnapshotOrLive(
		    player, segmentStart, PlayerBotNavigationGoal::exact(topologyRoute->waypoint), blockedPositions, segment, segmentNodes,
		    maximumExpandedNodes > plan.metrics.expandedNodes ? maximumExpandedNodes - plan.metrics.expandedNodes : 0,
		    &plan.metrics.closestPosition, &costPolicy, &segmentCost, false);
		plan.metrics.expandedNodes += segmentNodes;
		plan.metrics.transientRiskRejected = segmentCost.transientRiskRejected;
		if (result != PlayerBotNavigationResult::Reached) {
			plan.metrics.result = result;
			plan.metrics.maximumHealthLossPerSecond = std::max(
			    plan.metrics.maximumHealthLossPerSecond, segmentCost.maximumHealthLossPerSecond);
			break;
		}
		plan.metrics.movementCost = static_cast<uint32_t>(std::min<uint64_t>(
		    static_cast<uint64_t>(plan.metrics.movementCost) + segmentCost.movementCost,
		    std::numeric_limits<uint32_t>::max()));
		plan.metrics.dangerCost = static_cast<uint32_t>(std::min<uint64_t>(
		    static_cast<uint64_t>(plan.metrics.dangerCost) + segmentCost.dangerCost,
		    std::numeric_limits<uint32_t>::max()));
		plan.metrics.maximumHealthLossPerSecond = std::max(
		    plan.metrics.maximumHealthLossPerSecond, segmentCost.maximumHealthLossPerSecond);
		for (const PlayerBotNavigationStep& step : segment) travelMs += stepDuration(step);
		plan.steps.insert(plan.steps.end(), segment.begin(), segment.end());
		if (!topologyRoute->portal) {
			segmentStart = topologyRoute->waypoint;
			continue;
		}
		const PlayerBotTopologyPortal& portal = *topologyRoute->portal;
		if (!portalDestinations.insert(portal.destination).second) {
			plan.metrics.result = PlayerBotNavigationResult::Unreachable;
			break;
		}
		PlayerBotNavigationStep step;
		switch (portal.action) {
			case PlayerBotTopologyPortalAction::Move: step.action = PlayerBotNavigationAction::Move; break;
			case PlayerBotTopologyPortalAction::Use: step.action = PlayerBotNavigationAction::Use; break;
			case PlayerBotTopologyPortalAction::UseDoor: step.action = PlayerBotNavigationAction::UseDoor; break;
			case PlayerBotTopologyPortalAction::UseRope: step.action = PlayerBotNavigationAction::UseRope; break;
			case PlayerBotTopologyPortalAction::UseShovel: step.action = PlayerBotNavigationAction::UseShovel; break;
		}
		step.direction = portal.direction;
		step.target = portal.target;
		step.expectedPosition = portal.destination;
		step.itemId = portal.itemId;
		step.expectedItemId = portal.expectedItemId;
		step.topologyPortal = true;
		plan.steps.push_back(step);
		const uint32_t portalExposureMs = stepDuration(step);
		travelMs += portalExposureMs;
		const double portalDanger = costPolicy.dangerAt(portal.destination);
		plan.metrics.dangerCost = static_cast<uint32_t>(std::min<uint64_t>(
		    static_cast<uint64_t>(plan.metrics.dangerCost) +
		        costPolicy.dangerCostForSample(portalDanger, portalExposureMs),
		    std::numeric_limits<uint32_t>::max()));
		plan.metrics.maximumHealthLossPerSecond = std::max(
		    plan.metrics.maximumHealthLossPerSecond, portalDanger);
		segmentStart = portal.destination;
		if (plan.metrics.expandedNodes >= maximumExpandedNodes) {
			plan.metrics.result = PlayerBotNavigationResult::NodeLimit;
			break;
		}
	}
	plan.metrics.steps = plan.steps.size();
	plan.metrics.estimatedTravelSeconds = travelMs / 1000.0;
	plan.metrics.elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
	    std::chrono::steady_clock::now() - startedAt);
	return plan;
}

PlayerBotNavigationRoutePlan PlayerBotController::planNavigationRoute(Player& player, const PlayerBotNavigationGoal& goal,
	                                                                    const std::set<Position>& blockedPositions,
	                                                                    uint64_t maximumExpandedNodes,
	                                                                    bool sameFloorOnly,
	                                                                    const PlayerBotNavigationRiskProfile* risk) const
{
	PlayerBotNavigationRoutePlan routePlan;
	routePlan.metrics.attempted = true;
	const auto startedAt = std::chrono::steady_clock::now();
	const PlayerBotNavigator navigator;
	PlayerBotNavigationCostPolicy costPolicy = navigationCostPolicy(player);
	if (risk) costPolicy.risk = *risk;
	PlayerBotNavigationCostSummary costSummary;
	// A bounded zero-risk local goal uses the complete normal movement graph,
	// with no paid/coarse prefix that could differ from the discovery proof.
	if ((risk && risk->requiresZeroRisk()) || sameFloorOnly || goal.type != PlayerBotNavigationGoalType::Exact) {
		routePlan.metrics.waypoint = goal.representative();
		routePlan.metrics.result = planLocalSnapshotOrLive(player, player.getPosition(), goal, blockedPositions,
		                                                   routePlan.steps, routePlan.metrics.expandedNodes,
		                                                   maximumExpandedNodes, &routePlan.metrics.closestPosition,
		                                                   &costPolicy, &costSummary, sameFloorOnly);
		routePlan.metrics.movementCost = costSummary.movementCost;
		routePlan.metrics.transientRiskRejected = costSummary.transientRiskRejected;
		routePlan.metrics.dangerEvidence = PlayerBotNavigationDangerEvidence::Detailed;
		routePlan.metrics.localDangerCost = costSummary.dangerCost;
		routePlan.metrics.localMaximumHealthLossPerSecond = costSummary.maximumHealthLossPerSecond;
		routePlan.metrics.dangerCost = costSummary.dangerCost;
		routePlan.metrics.maximumHealthLossPerSecond = costSummary.maximumHealthLossPerSecond;
		routePlan.metrics.dangerAware = costPolicy.enabled();
		routePlan.metrics.elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
		    std::chrono::steady_clock::now() - startedAt);
		routePlan.metrics.steps = routePlan.steps.size();
		return routePlan;
	}
	const Position destination = goal.position;
	const bool travelEligible = maximumExpandedNodes == playerBotNavigationMaximumExpandedNodes && !player.isPzLocked();
	const PlayerBotTopology& topology = PlayerBotTopology::instance();
	const bool canUseRope = g_game.findItemOfType(&player, playerbot::ropeItemId, true) != nullptr;
	const bool canUseShovel = g_game.findItemOfType(&player, shovelToolItemId, true) != nullptr;
	const Position currentPosition = player.getPosition();
	const std::optional<PlayerBotTopologyRoute> topologyRoute =
	    plannedTopologyRoute(topology, currentPosition, destination, blockedPositions, canUseRope, canUseShovel,
	                         player.getLevel(), costPolicy);
	const auto coarseDistancesPtr = topology.cachedDistancesFrom(
	    currentPosition, canUseRope, canUseShovel, player.getLevel());
	const std::optional<uint32_t> coarseDistance = topology.distanceTo(*coarseDistancesPtr, destination);
	if (travelEligible && (!topologyRoute || (coarseDistance && *coarseDistance > maximumNpcTravelApproachPortals))) {
		if (auto travelRoute = planNpcTravelRoute(player, destination, blockedPositions, maximumExpandedNodes)) {
			const size_t directSteps = coarseDistance ?
			    std::max<size_t>(playerBotNavigationDistance(currentPosition, destination),
			                     static_cast<size_t>(*coarseDistance) * 32) :
			    std::numeric_limits<size_t>::max();
			const double directTravelSeconds = directSteps == std::numeric_limits<size_t>::max() ?
			    std::numeric_limits<double>::infinity() : directSteps * player.getStepDuration() / 1000.0;
			const double paidCost = travelRoute->metrics.estimatedTravelSeconds +
			                        travelRoute->metrics.fare / 10.0 + travelRoute->metrics.dangerCost / 10.0;
			const double directCost = directTravelSeconds + (topologyRoute ? topologyRoute->dangerCost / 10.0 : 0);
			if (paidCost < directCost) {
				travelRoute->metrics.elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
				    std::chrono::steady_clock::now() - startedAt);
				travelRoute->metrics.attempted = true;
				if (travelRoute->metrics.steps == 0) travelRoute->metrics.steps = travelRoute->steps.size();
				return *travelRoute;
			}
		}
	}
	const Position localDestination = topologyRoute ? topologyRoute->waypoint : destination;
	routePlan.metrics.waypoint = localDestination;
	routePlan.metrics.result = planLocalSnapshotOrLive(
	    player, currentPosition, PlayerBotNavigationGoal::exact(localDestination), blockedPositions,
	    routePlan.steps, routePlan.metrics.expandedNodes, maximumExpandedNodes,
	    &routePlan.metrics.closestPosition, &costPolicy, &costSummary, false);
	routePlan.metrics.movementCost = costSummary.movementCost;
	routePlan.metrics.transientRiskRejected = costSummary.transientRiskRejected;
	routePlan.metrics.localDangerCost = costSummary.dangerCost;
	routePlan.metrics.localMaximumHealthLossPerSecond = costSummary.maximumHealthLossPerSecond;
	// The local search itself is complete when the topology waypoint is the
	// exact goal and there is no crossing. Do not add its coarse cost twice.
	const bool estimatedRemainder = topologyRoute &&
	    (localDestination != destination || topologyRoute->portal.has_value());
	routePlan.metrics.dangerEvidence = estimatedRemainder ? PlayerBotNavigationDangerEvidence::Coarse :
	    PlayerBotNavigationDangerEvidence::Detailed;
	routePlan.metrics.dangerCost = estimatedRemainder ? static_cast<uint32_t>(std::min<uint64_t>(
	    static_cast<uint64_t>(costSummary.dangerCost) + topologyRoute->dangerCost,
	    std::numeric_limits<uint32_t>::max())) : costSummary.dangerCost;
	routePlan.metrics.maximumHealthLossPerSecond = estimatedRemainder ?
	    std::max(costSummary.maximumHealthLossPerSecond, topologyRoute->maximumHealthLossPerSecond) :
	    costSummary.maximumHealthLossPerSecond;
	routePlan.metrics.dangerAware = costPolicy.enabled();
	if (routePlan.metrics.result == PlayerBotNavigationResult::Reached && topologyRoute && topologyRoute->portal) {
		const PlayerBotTopologyPortal& portal = *topologyRoute->portal;
		PlayerBotNavigationStep step;
		switch (portal.action) {
			case PlayerBotTopologyPortalAction::Move: step.action = PlayerBotNavigationAction::Move; break;
			case PlayerBotTopologyPortalAction::Use: step.action = PlayerBotNavigationAction::Use; break;
			case PlayerBotTopologyPortalAction::UseDoor: step.action = PlayerBotNavigationAction::UseDoor; break;
			case PlayerBotTopologyPortalAction::UseRope: step.action = PlayerBotNavigationAction::UseRope; break;
			case PlayerBotTopologyPortalAction::UseShovel: step.action = PlayerBotNavigationAction::UseShovel; break;
		}
		step.direction = portal.direction;
		step.target = portal.target;
		step.expectedPosition = portal.destination;
		step.itemId = portal.itemId;
		step.expectedItemId = portal.expectedItemId;
		step.topologyPortal = true;
		routePlan.steps.push_back(step);
	}
	// A node budget only says this local search was incomplete. It is not evidence
	// that paying for NPC travel is the right recovery for a transient block.
	if (playerBotNavigationMayFallbackToNpcTravel(routePlan.metrics.result) && travelEligible && topologyRoute) {
		if (auto travelRoute = planNpcTravelRoute(player, destination, blockedPositions, maximumExpandedNodes)) {
			travelRoute->metrics.elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
				std::chrono::steady_clock::now() - startedAt);
			travelRoute->metrics.attempted = true;
			travelRoute->metrics.expandedNodes += routePlan.metrics.expandedNodes;
			if (travelRoute->metrics.steps == 0) travelRoute->metrics.steps = travelRoute->steps.size();
			return *travelRoute;
		}
	}
	routePlan.metrics.elapsed = std::chrono::duration_cast<std::chrono::microseconds>(
	    std::chrono::steady_clock::now() - startedAt);
	if (routePlan.metrics.result == PlayerBotNavigationResult::Reached && topologyRoute && topologyRoute->portal && coarseDistance) {
		routePlan.metrics.steps = std::max<size_t>(playerBotNavigationDistance(player.getPosition(), destination),
		                                         static_cast<size_t>(*coarseDistance) * 32);
		routePlan.metrics.estimatedTravelSeconds = routePlan.metrics.steps * player.getStepDuration() / 1000.0;
	} else {
		routePlan.metrics.steps = routePlan.steps.size();
	}
	return routePlan;
}

void PlayerBotController::emitApproachResult(const char* caller, const char* result, const char* reason,
	const Position& position, uint32_t providerId, const std::optional<Position>& tile, const std::string& extra) const
{
	std::string fields = std::string("\"caller\":") + jsonString(caller) + ",\"result\":" + jsonString(result) +
	                     ",\"reason\":" + jsonString(reason) + ",\"npc_id\":" + std::to_string(providerId) + ",\"tile\":";
	fields += tile ? "{\"x\":" + std::to_string(tile->x) + ",\"y\":" + std::to_string(tile->y) + ",\"z\":" +
	                 std::to_string(static_cast<uint16_t>(tile->z)) + '}' : std::string("null");
	emit("approach_result", position, fields + extra);
}

bool PlayerBotController::rerouteValidatedPaidApproach(Player& player, PlayerBotNavigationRoutePlan& route,
	const std::set<Position>& blockedPositions) const
{
	if (route.steps.empty() || route.steps.back().action != PlayerBotNavigationAction::NpcTravel) return false;
	const PlayerBotNavigationStep boarding = route.steps.back();
	PlayerBotNavigationRoutePlan walk = planNavigationRoute(player, PlayerBotNavigationGoal::withinRange(boarding.target, 1, 1),
	                                                        blockedPositions);
	if (walk.metrics.result != PlayerBotNavigationResult::Reached) return false;
	// Only the first leg changes. Its old peak cannot be separated from later
	// legs, so keep the larger peak.
	const uint32_t danger = route.metrics.dangerCost - std::min(route.metrics.dangerCost, route.metrics.localDangerCost) +
	                        walk.metrics.localDangerCost;
	const double peak = std::max(route.metrics.maximumHealthLossPerSecond, walk.metrics.localMaximumHealthLossPerSecond);
	if (!playerBotNavigationRiskAccepts(riskProfile, danger, peak)) return false;
	const size_t oldSteps = route.steps.size() - 1;
	route.metrics.steps = route.metrics.steps - std::min<size_t>(route.metrics.steps, oldSteps) + walk.steps.size();
	route.metrics.dangerCost = danger;
	route.metrics.maximumHealthLossPerSecond = peak;
	route.metrics.localDangerCost = walk.metrics.localDangerCost;
	route.metrics.localMaximumHealthLossPerSecond = walk.metrics.localMaximumHealthLossPerSecond;
	route.steps = std::move(walk.steps);
	route.steps.push_back(boarding);
	return true;
}

std::optional<PlayerBotNavigationRoutePlan> PlayerBotController::planNpcTravelRoute(
	Player& player, const Position& destination, const std::set<Position>& blockedPositions,
	uint64_t maximumExpandedNodes) const

{
	return planNpcTravelRoute(player, player.getPosition(), destination, blockedPositions, maximumExpandedNodes);
}

std::optional<PlayerBotNavigationRoutePlan> PlayerBotController::planNpcTravelRoute(
	Player& player, const Position& source, const Position& destination, const std::set<Position>& blockedPositions,
	uint64_t maximumExpandedNodes, bool estimateOnly, uint64_t transportReserve, bool sellEconomy) const
{
	if (player.isPzLocked()) return std::nullopt;

	struct Edge {
		Npc* npc = nullptr;
		const NpcTravelOffer* offer = nullptr;
	};
	std::vector<Edge> edges;
	std::vector<Position> states{source};
	std::map<Position, size_t> stateIndices{{source, 0}};
	const Position currentPosition = source;
	const uint64_t availableMoney = playerBotHuntTransportFunds(player.getMoney() + player.getBankBalance(), transportReserve);
	for (Npc* npc : playerBotNpcProviders(g_game.getNpcs(), PlayerBotNpcCapability::Travel, currentPosition)) {
		for (const NpcTravelOffer& offer : npc->getTravelOffers()) {
			if (!playerBotNpcTravelOfferEligible(player.getLevel(), player.isPremium(), availableMoney,
			                                     offer.level, offer.premium, offer.price,
			                                     offer.hasOpaqueCondition, offer.hasOpaqueAction) ||
			    offer.destination == currentPosition ||
			    blockedPositions.find(npc->getPosition()) != blockedPositions.end()) continue;
			const auto unavailable = unavailableTravelOffers.find({npc->getID(), offer.destination});
			if (unavailable != unavailableTravelOffers.end() && unavailable->second > GameClock::now()) continue;
			edges.push_back({npc, &offer});
			if (stateIndices.find(offer.destination) == stateIndices.end()) {
				stateIndices[offer.destination] = states.size();
				states.push_back(offer.destination);
			}
		}
	}
	if (edges.empty()) return std::nullopt;

	struct QueueEntry {
		double cost = 0;
		uint64_t fare = 0;
		uint32_t dangerCost = 0;
		double maximumDanger = 0;
		uint32_t routeSteps = 0;
		double travelSeconds = 0;
		size_t state = 0;
		size_t firstEdge = std::numeric_limits<size_t>::max();
	};
	struct SegmentEstimate {
		uint32_t stepCount = 0;
		uint32_t movementCost = 0;
		uint32_t dangerCost = 0;
		double maximumDanger = 0;
		double travelSeconds = 0;
		std::deque<PlayerBotNavigationStep> steps;
		Position destination;
		bool coarse = false;
	};
	auto worse = [](const QueueEntry& left, const QueueEntry& right) { return left.cost > right.cost; };
	std::priority_queue<QueueEntry, std::vector<QueueEntry>, decltype(worse)> queue(worse);
	std::vector<std::vector<std::pair<double, uint64_t>>> labels(states.size());
	labels[0].push_back({0, 0});
	queue.push({0, 0, 0, 0, 0, 0, 0, std::numeric_limits<size_t>::max()});
	const PlayerBotNavigator navigator;
	const PlayerBotNavigationCostPolicy costPolicy = navigationCostPolicy(player);
	const uint64_t graphNodeBudget = estimateOnly ? maximumExpandedNodes : maximumExpandedNodes / 2;
	constexpr uint64_t segmentNodeBudget = 30000;
	uint64_t graphExpandedNodes = 0;
	std::map<std::pair<size_t, uint32_t>, std::optional<SegmentEstimate>> connections;
	auto travelSeconds = [&player](const std::deque<PlayerBotNavigationStep>& steps) {
		double seconds = 0;
		for (const PlayerBotNavigationStep& step : steps) {
			seconds += step.action == PlayerBotNavigationAction::Move ? player.getStepDuration(step.direction) / 1000.0 : 1.0;
		}
		return seconds;
	};
	const bool canUseRope = g_game.findItemOfType(&player, playerbot::ropeItemId, true) != nullptr;
	const bool canUseShovel = g_game.findItemOfType(&player, shovelToolItemId, true) != nullptr;
	std::vector<std::shared_ptr<const PlayerBotTopologyDistances>> coarseDistanceCache;
	auto movementCost = [](const std::deque<PlayerBotNavigationStep>& steps) {
		uint32_t cost = 0;
		for (const PlayerBotNavigationStep& step : steps) {
			cost += step.action == PlayerBotNavigationAction::Move &&
			        (step.direction & DIRECTION_DIAGONAL_MASK) != 0 ? 3 : 1;
		}
		return cost;
	};
	auto walkSegment = [&](size_t stateIndex, size_t edgeIndex) -> std::optional<SegmentEstimate> {
		const Edge& edge = edges[edgeIndex];
		const auto key = std::make_pair(stateIndex, edge.npc->getID());
		if (auto cached = connections.find(key); cached != connections.end()) return cached->second;
		if (coarseDistanceCache.size() <= stateIndex) coarseDistanceCache.resize(stateIndex + 1);
		if (!coarseDistanceCache[stateIndex]) {
			coarseDistanceCache[stateIndex] = PlayerBotTopology::instance().cachedDistancesFrom(
			    states[stateIndex], canUseRope, canUseShovel, player.getLevel());
		}
		for (int32_t xOffset = -1; xOffset <= 1; ++xOffset) {
			for (int32_t yOffset = -1; yOffset <= 1; ++yOffset) {
				if (xOffset == 0 && yOffset == 0) continue;
				const Position approach(edge.npc->getPosition().x + xOffset, edge.npc->getPosition().y + yOffset,
				                        edge.npc->getPosition().z);
				Tile* tile = g_game.map.getTile(approach);
				if (!playerBotStableApproachTile(tile, player)) continue;
				const uint32_t approachDistance = playerBotNavigationDistance(states[stateIndex], approach);
				const std::optional<uint32_t> portalDistance = PlayerBotTopology::instance().distanceTo(
				    *coarseDistanceCache[stateIndex], approach);
				if (portalDistance) {
					const auto topologyRoute = PlayerBotTopology::instance().route(
					    states[stateIndex], approach, blockedPositions,
					    canUseRope, canUseShovel, player.getLevel(), &costPolicy);
					if (!topologyRoute) continue;
					const uint32_t estimatedSteps = std::max(playerBotNavigationDistance(states[stateIndex], approach),
					                                         *portalDistance * 32);
					SegmentEstimate estimate{estimatedSteps, estimatedSteps, topologyRoute->dangerCost,
					                         topologyRoute->maximumHealthLossPerSecond,
					                         estimatedSteps * player.getStepDuration() / 1000.0,
					                         {}, approach, true};
					connections.emplace(key, estimate);
					return estimate;
				}
				if (approachDistance > 512) continue;
				if (PlayerBotTopology::instance().walkNode(states[stateIndex]) &&
				    PlayerBotTopology::instance().walkNode(approach)) {
					continue;
				}
				if (graphExpandedNodes >= graphNodeBudget) return std::nullopt;
				std::deque<PlayerBotNavigationStep> steps;
				uint64_t expandedNodes = 0;
				PlayerBotNavigationCostSummary segmentCost;
				const PlayerBotNavigationResult result = planLocalSnapshotOrLive(
					player, states[stateIndex], PlayerBotNavigationGoal::exact(approach), blockedPositions, steps, expandedNodes,
					std::min(segmentNodeBudget, graphNodeBudget - graphExpandedNodes), nullptr, &costPolicy, &segmentCost);
				graphExpandedNodes += expandedNodes;
				if (result == PlayerBotNavigationResult::Reached) {
					SegmentEstimate estimate{static_cast<uint32_t>(steps.size()), movementCost(steps), segmentCost.dangerCost,
					                         segmentCost.maximumHealthLossPerSecond, travelSeconds(steps), std::move(steps),
					                         approach, false};
					connections.emplace(key, estimate);
					return estimate;
				}
			}
		}
		connections.emplace(key, std::nullopt);
		return std::nullopt;
	};
	size_t selectedEdge = std::numeric_limits<size_t>::max();
	double selectedCost = std::numeric_limits<double>::infinity();
	uint32_t selectedDangerCost = 0;
	double selectedMaximumDanger = 0;
	uint32_t selectedRouteSteps = 0;
	double selectedTravelSeconds = 0;
	uint64_t selectedFare = 0;
	while (!queue.empty()) {
		const QueueEntry current = queue.top();
		queue.pop();
		if (current.cost >= selectedCost) break;
		const auto& currentLabels = labels[current.state];
		if (std::find(currentLabels.begin(), currentLabels.end(), std::pair{current.cost, current.fare}) == currentLabels.end()) continue;
		if (current.state != 0) {
			if (coarseDistanceCache.size() <= current.state) coarseDistanceCache.resize(current.state + 1);
			if (!coarseDistanceCache[current.state]) {
				coarseDistanceCache[current.state] = PlayerBotTopology::instance().cachedDistancesFrom(
				    states[current.state], canUseRope, canUseShovel, player.getLevel());
			}
			const std::optional<uint32_t> destinationPortals = PlayerBotTopology::instance().distanceTo(
			    *coarseDistanceCache[current.state], destination);
			if (destinationPortals) {
				const auto topologyRoute = PlayerBotTopology::instance().route(
				    states[current.state], destination, blockedPositions,
				    canUseRope, canUseShovel, player.getLevel(), &costPolicy);
				if (!topologyRoute) continue;
				const uint32_t finalSteps = std::max(playerBotNavigationDistance(states[current.state], destination),
				                                     *destinationPortals * 32);
				const double totalCost = current.cost + (sellEconomy ?
					playerBotTransportRouteCost(finalSteps * player.getStepDuration() / 1000.0,
						0, topologyRoute->dangerCost, true) : double(finalSteps + topologyRoute->dangerCost / 10));
				if (totalCost < selectedCost) {
					selectedCost = totalCost;
					selectedEdge = current.firstEdge;
					selectedDangerCost = static_cast<uint32_t>(std::min<uint64_t>(
					    static_cast<uint64_t>(current.dangerCost) + topologyRoute->dangerCost,
					    std::numeric_limits<uint32_t>::max()));
					selectedMaximumDanger = std::max(current.maximumDanger, topologyRoute->maximumHealthLossPerSecond);
					selectedRouteSteps = current.routeSteps + finalSteps;
					selectedTravelSeconds = current.travelSeconds + finalSteps * player.getStepDuration() / 1000.0;
					selectedFare = current.fare;
				}
			}
			const uint32_t distToDest = playerBotNavigationDistance(states[current.state], destination);
			const double optimisticFinalCost = current.cost + (sellEconomy ?
				playerBotTransportRouteCost(distToDest * player.getStepDuration() / 1000.0, 0, 0, true) :
				double(distToDest));
			const bool coarselyDisconnected = !destinationPortals &&
			    PlayerBotTopology::instance().walkNode(states[current.state]) &&
			    PlayerBotTopology::instance().walkNode(destination);
			const bool exactSameComponentBound = destinationPortals && *destinationPortals == 0;
			if (!coarselyDisconnected && !exactSameComponentBound &&
			    optimisticFinalCost < selectedCost &&
			    graphExpandedNodes < graphNodeBudget && distToDest <= 512) {
				std::deque<PlayerBotNavigationStep> finalSteps;
				uint64_t expandedNodes = 0;
				PlayerBotNavigationCostSummary finalCost;
				const PlayerBotNavigationResult result = planLocalSnapshotOrLive(
					player, states[current.state], PlayerBotNavigationGoal::exact(destination), blockedPositions, finalSteps, expandedNodes,
					std::min(segmentNodeBudget, graphNodeBudget - graphExpandedNodes), nullptr, &costPolicy, &finalCost);
				graphExpandedNodes += expandedNodes;
				if (result == PlayerBotNavigationResult::Reached) {
					const double totalCost = current.cost + (sellEconomy ?
						playerBotTransportRouteCost(travelSeconds(finalSteps), 0, finalCost.dangerCost, true) :
						double(movementCost(finalSteps) + finalCost.dangerCost / 10));
					if (totalCost < selectedCost) {
						selectedCost = totalCost;
						selectedEdge = current.firstEdge;
						selectedDangerCost = static_cast<uint32_t>(std::min<uint64_t>(
						    static_cast<uint64_t>(current.dangerCost) + finalCost.dangerCost,
						    std::numeric_limits<uint32_t>::max()));
						selectedMaximumDanger = std::max(current.maximumDanger, finalCost.maximumHealthLossPerSecond);
						selectedRouteSteps = current.routeSteps + static_cast<uint32_t>(finalSteps.size());
						selectedTravelSeconds = current.travelSeconds + travelSeconds(finalSteps);
						selectedFare = current.fare;
					}
				}
			}
		}
		std::vector<size_t> edgeIndices(edges.size());
		std::iota(edgeIndices.begin(), edgeIndices.end(), 0);
		std::sort(edgeIndices.begin(), edgeIndices.end(), [&edges, &states, &current](size_t left, size_t right) {
			return playerBotNavigationDistance(states[current.state], edges[left].npc->getPosition()) <
			       playerBotNavigationDistance(states[current.state], edges[right].npc->getPosition());
		});
		for (size_t edgeIndex : edgeIndices) {
			const Edge& edge = edges[edgeIndex];
			const std::optional<SegmentEstimate> approach = walkSegment(current.state, edgeIndex);
			if (!approach) continue;
			const size_t nextState = stateIndices.at(edge.offer->destination);
			const uint64_t nextFare = current.fare + edge.offer->price;
			if (nextFare > availableMoney) continue;
			const double nextCost = current.cost + (sellEconomy ?
				playerBotTransportRouteCost(approach->travelSeconds + 1.0, edge.offer->price, approach->dangerCost, true) :
				double(approach->movementCost + approach->dangerCost / 10 + 50 + edge.offer->price / 10));
			const uint32_t nextDangerCost = static_cast<uint32_t>(std::min<uint64_t>(
			    static_cast<uint64_t>(current.dangerCost) + approach->dangerCost,
			    std::numeric_limits<uint32_t>::max()));
			const double nextMaximumDanger = std::max(current.maximumDanger, approach->maximumDanger);
			const uint32_t nextRouteSteps = current.routeSteps + approach->stepCount + 1;
			const double nextTravelSeconds = current.travelSeconds + approach->travelSeconds + 1.0;
			const size_t firstEdge = current.firstEdge == std::numeric_limits<size_t>::max() ? edgeIndex : current.firstEdge;
			auto& nextLabels = labels[nextState];
			const bool dominated = std::any_of(nextLabels.begin(), nextLabels.end(), [nextCost, nextFare](const auto& label) {
				return label.first <= nextCost && label.second <= nextFare;
			});
			if (dominated) continue;
			nextLabels.erase(std::remove_if(nextLabels.begin(), nextLabels.end(), [nextCost, nextFare](const auto& label) {
				return nextCost <= label.first && nextFare <= label.second;
			}), nextLabels.end());
			nextLabels.push_back({nextCost, nextFare});
			queue.push({nextCost, nextFare, nextDangerCost, nextMaximumDanger, nextRouteSteps,
			            nextTravelSeconds, nextState, firstEdge});
		}
	}
	if (selectedEdge == std::numeric_limits<size_t>::max()) return std::nullopt;

	const Edge& selected = edges[selectedEdge];
	auto firstConnection = connections.find({0, selected.npc->getID()});
	if (firstConnection == connections.end() || !firstConnection->second) return std::nullopt;
	SegmentEstimate firstSegment = *firstConnection->second;
	uint32_t firstLocalDangerCost = firstSegment.coarse ? 0 : firstSegment.dangerCost;
	double firstLocalMaximumDanger = firstSegment.coarse ? 0 : firstSegment.maximumDanger;
	bool firstSegmentComplete = true;
	if (!estimateOnly && firstSegment.coarse && firstSegment.destination != player.getPosition()) {
		if (graphExpandedNodes >= maximumExpandedNodes) return std::nullopt;
		const bool localApproach = playerBotNpcTravelUsesLocalApproach(
		    player.getPosition(), selected.npc->getPosition(), npcLocalApproachDistance + 3);
		const uint64_t remainingNodeBudget = std::min<uint64_t>(
		    maximumExpandedNodes - graphExpandedNodes,
		    localApproach ? maximumNpcLocalPathNodes : playerBotNavigationMaximumExpandedNodes - 1);
		const PlayerBotNavigationGoal approachGoal = localApproach ?
		    PlayerBotNavigationGoal::withinRange(selected.npc->getPosition(), 3, 3) :
		    PlayerBotNavigationGoal::exact(firstSegment.destination);
		PlayerBotNavigationRoutePlan incremental = planNavigationRoute(
		    player, approachGoal, blockedPositions, remainingNodeBudget, localApproach);
		graphExpandedNodes += incremental.metrics.expandedNodes;
		if (incremental.metrics.result != PlayerBotNavigationResult::Reached ||
		    (!localApproach && incremental.steps.empty())) {
			std::ostringstream fields;
			fields << "\"result\":\"failed\",\"npc_id\":" << selected.npc->getID()
			       << ",\"route_result\":" << static_cast<uint32_t>(incremental.metrics.result)
			       << ",\"expanded_nodes\":" << incremental.metrics.expandedNodes
			       << ",\"steps\":" << incremental.steps.size()
			       << ",\"target\":{\"x\":" << firstSegment.destination.x << ",\"y\":"
			       << firstSegment.destination.y << ",\"z\":" << static_cast<uint32_t>(firstSegment.destination.z)
			       << "},\"waypoint\":{\"x\":" << incremental.metrics.waypoint.x << ",\"y\":"
			       << incremental.metrics.waypoint.y << ",\"z\":"
			       << static_cast<uint32_t>(incremental.metrics.waypoint.z) << '}';
			emit("npc_travel_approach", player.getPosition(), fields.str());
			return std::nullopt;
		}
		firstSegmentComplete = playerBotNpcTravelApproachComplete(
		    localApproach, !incremental.steps.empty(),
		    !incremental.steps.empty() && incremental.steps.back().expectedPosition == firstSegment.destination);
		PlayerBotNavigationRoutePlan firstPlan = std::move(incremental);
		firstSegment.stepCount = static_cast<uint32_t>(firstPlan.steps.size());
		firstSegment.movementCost = firstPlan.metrics.movementCost;
		firstSegment.dangerCost = firstPlan.metrics.dangerCost;
		firstSegment.maximumDanger = firstPlan.metrics.maximumHealthLossPerSecond;
		firstSegment.coarse = firstPlan.metrics.dangerEvidence == PlayerBotNavigationDangerEvidence::Coarse;
		firstLocalDangerCost = firstPlan.metrics.localDangerCost;
		firstLocalMaximumDanger = firstPlan.metrics.localMaximumHealthLossPerSecond;
		firstSegment.travelSeconds = firstPlan.metrics.estimatedTravelSeconds;
		firstSegment.steps = std::move(firstPlan.steps);
		if (firstSegmentComplete) {
			selectedDangerCost = selectedDangerCost >= firstConnection->second->dangerCost ?
			    selectedDangerCost - firstConnection->second->dangerCost + firstSegment.dangerCost : selectedDangerCost;
			selectedMaximumDanger = std::max(selectedMaximumDanger, firstSegment.maximumDanger);
			selectedRouteSteps = selectedRouteSteps >= firstConnection->second->stepCount ?
			    selectedRouteSteps - firstConnection->second->stepCount + firstSegment.stepCount : selectedRouteSteps;
			selectedTravelSeconds = std::max(0.0, selectedTravelSeconds - firstConnection->second->travelSeconds +
			                                            firstSegment.travelSeconds);
		}
	}
	PlayerBotNavigationRoutePlan route;
	route.metrics.attempted = true;
	route.metrics.result = PlayerBotNavigationResult::Reached;
	route.metrics.expandedNodes = graphExpandedNodes;
	route.metrics.steps = selectedRouteSteps;
	route.metrics.estimatedTravelSeconds = selectedTravelSeconds;
	route.metrics.movementCost = firstSegment.movementCost;
	route.metrics.dangerCost = selectedDangerCost;
	// NPC selection includes coarse estimates for future legs, even when the
	// immediate approach has been expanded into detailed steps.
	route.metrics.dangerEvidence = PlayerBotNavigationDangerEvidence::Coarse;
	route.metrics.localDangerCost = firstLocalDangerCost;
	route.metrics.localMaximumHealthLossPerSecond = firstLocalMaximumDanger;
	route.metrics.fare = selectedFare;
	route.metrics.firstNpcTravelOffer = PlayerBotNpcTravelOfferIdentity{
	    selected.npc->getID(), selected.offer->destination, selected.offer->price,
	    selected.offer->level, selected.offer->premium, selected.offer->dialogue};
	route.metrics.maximumHealthLossPerSecond = selectedMaximumDanger;
	route.metrics.dangerAware = costPolicy.enabled();
	route.steps = std::move(firstSegment.steps);
	if (estimateOnly || firstSegmentComplete) {
		PlayerBotNavigationStep travel;
		travel.action = PlayerBotNavigationAction::NpcTravel;
		travel.target = selected.npc->getPosition();
		travel.expectedPosition = selected.offer->destination;
		travel.npcId = selected.npc->getID();
		travel.price = selected.offer->price;
		travel.minimumLevel = selected.offer->level;
		travel.premium = selected.offer->premium;
		travel.dialogue = selected.offer->dialogue;
		route.steps.push_back(std::move(travel));
	}
	return route;
}

uint64_t PlayerBotController::huntTravelReturnFareReserve(HuntTravelBudgetPhase phase) const
{
	return playerBotHuntTravelReturnFareReserve(phase, huntExitFareReserve);
}

uint64_t PlayerBotController::huntTravelRecoveryFundsReserve(
	const Player& player, HuntTravelBudgetPhase phase) const
{
	if (phase != HuntTravelBudgetPhase::Supply) return 0;
	return recoverySpendingReserve(player, potionStockTarget(player, huntRecoveryPotionReserve));
}

bool PlayerBotController::huntTravelFareAffordable(
	const Player& player, uint64_t fare, HuntTravelBudgetPhase phase) const
{
	if (progressionRuntime.session().active(PlayerBotProgressionProcedure::LearnSpell)) {
		const auto& training = progressionRuntime.spellTraining().plan();
		const auto* descriptor = playerBotSpellDescriptor(training.spellName.c_str());
		const bool healing = descriptor && descriptor->role == PlayerBotSpellRole::Healing;
		return playerBotTrainerFareAffordable(player.getMoney() + player.getBankBalance(),
		    std::max(training.reserve, spellTrainingReserve(player, healing)), training.price, trainerFareRemaining, fare);
	}
	return playerBotHuntTravelPaymentAffordable(player.getMoney() + player.getBankBalance(),
	                                            huntTravelRecoveryFundsReserve(player, phase),
	                                            fare, huntExitFareReserve, phase);
}

PlayerBotHuntReturnCoverageContext PlayerBotController::huntReturnCoverageContext(
	Player& player, const Position& coveredPosition) const
{
	PlayerBotHuntReturnCoverageContext context{PlayerBotTopology::instance().generation(), g_game.getNpcGeneration(), player.getLevel(),
	        coveredPosition, huntReturnDestination, huntExitFareReserve,
	        g_game.findItemOfType(&player, playerbot::ropeItemId, true) != nullptr,
	        g_game.findItemOfType(&player, shovelToolItemId, true) != nullptr, player.isPremium(), travelSafety.planningIdentity()};
	const auto proof = selectedHuntRoute && selectedHuntRoute->evidence.depot ?
	    selectedHuntRoute->evidence.depot : lastCompletedTravelEvidence;
	if (proof && proof->source == coveredPosition && proof->destination == huntReturnDestination)
		context.travelExposure = proof->travelExposure;
	else context.travelExposure = huntReturnCoverage.travelExposureAt(coveredPosition);
	const auto combat = cachedCombatProfile(player);
	context.travelField = travelSafety.dangerField(combat);
	context.observationIdentity = travelSafety.safetyIdentity();
	return context;
}

double PlayerBotController::minimumPaidTravelCost(
	const Player& player, const Position& source, const std::set<Position>& blockedPositions) const
{
	if (player.isPzLocked()) return std::numeric_limits<double>::infinity();
	const uint64_t availableMoney = playerBotHuntTransportFunds(player.getMoney() + player.getBankBalance(), 0);
	double minPaidCost = std::numeric_limits<double>::infinity();
	for (Npc* npc : playerBotNpcProviders(g_game.getNpcs(), PlayerBotNpcCapability::Travel, source)) {
		if (blockedPositions.find(npc->getPosition()) != blockedPositions.end()) continue;
		for (const NpcTravelOffer& offer : npc->getTravelOffers()) {
			if (!playerBotNpcTravelOfferEligible(player.getLevel(), player.isPremium(), availableMoney,
			                                     offer.level, offer.premium, offer.price,
			                                     offer.hasOpaqueCondition, offer.hasOpaqueAction) ||
			    offer.destination == source) continue;
			const auto unavailable = unavailableTravelOffers.find({npc->getID(), offer.destination});
			if (unavailable != unavailableTravelOffers.end() && unavailable->second > GameClock::now()) continue;
			const double lb = 1.0 + offer.price / 10.0;
			if (lb < minPaidCost) minPaidCost = lb;
		}
	}
	return minPaidCost;
}

PlayerBotNavigationRoutePlan PlayerBotController::planHuntTravelRoute(
	Player& player, const Position& source, const Position& destination,
	const std::set<Position>& blockedPositions, bool estimateOnly, PlayerBotHuntRouteTiming* timing,
	PlayerBotRouteIntent intent) const
{
	const auto walkingStarted = std::chrono::steady_clock::now();
	PlayerBotNavigationRoutePlan walking = planCompleteNavigationRoute(player, source, destination, blockedPositions);
	auto safe = [this](const PlayerBotNavigationRoutePlan& route) {
		return route.metrics.result == PlayerBotNavigationResult::Reached &&
		       playerBotNavigationRiskVerdict(riskProfile, route.metrics) == PlayerBotNavigationRiskVerdict::Accepted;
	};
	auto cost = [](const PlayerBotNavigationRoutePlan& route) {
		return route.metrics.estimatedTravelSeconds + route.metrics.fare / 10.0 + route.metrics.dangerCost / 10.0;
	};
	bool skipPaid = false;
	if (!timing && safe(walking) &&
	    (intent != PlayerBotRouteIntent::ForcedReturn || walking.metrics.dangerCost == 0)) {
		// Any paid itinerary takes at least 1s NPC talk plus the cheapest
		// eligible fare. If walking already beats that lower bound, skip the
		// travel-graph search completely.
		if (cost(walking) <= minimumPaidTravelCost(player, source, blockedPositions)) skipPaid = true;
	}
	const auto npcStarted = std::chrono::steady_clock::now();
	std::optional<PlayerBotNavigationRoutePlan> paid;
	if (!skipPaid) {
		paid = planNpcTravelRoute(player, source, destination, blockedPositions,
		                          playerBotNavigationMaximumExpandedNodes, estimateOnly);
	}
	if (timing) {
		++timing->attempts;
		timing->walkingTime += npcStarted - walkingStarted;
		timing->npcTime += std::chrono::steady_clock::now() - npcStarted;
		timing->walkingExpandedNodes += walking.metrics.expandedNodes;
		timing->walkingReached += walking.metrics.result == PlayerBotNavigationResult::Reached;
		if (paid) {
			++timing->npcReturned;
			timing->npcReturnedExpandedNodes += paid->metrics.expandedNodes;
			timing->npcReached += paid->metrics.result == PlayerBotNavigationResult::Reached;
		}
	}
	if (intent == PlayerBotRouteIntent::ForcedReturn) {
		// Compare only detailed risk. A coarse paid itinerary can be followed
		// one verified leg at a time when no walking route was found.
		if (paid && playerBotPreferForcedPaidRoute(walking.metrics, paid->metrics)) return std::move(*paid);
		return walking;
	}
	// A paid itinerary with estimated future legs cannot prove return safety.
	if (!paid || !safe(*paid)) return walking;
	if (!safe(walking)) return std::move(*paid);
	return cost(*paid) < cost(walking) ? std::move(*paid) : std::move(walking);
}

std::vector<Position> PlayerBotController::huntDepotExitCandidates(Player& player, const Position& source) const
{
	struct Candidate {
		Position approach;
		uint32_t cost = 0;
		bool topologyReachable = false;
	};
	const bool canUseRope = g_game.findItemOfType(&player, playerbot::ropeItemId, true) != nullptr;
	const bool canUseShovel = g_game.findItemOfType(&player, shovelToolItemId, true) != nullptr;
	const auto distancesPtr = PlayerBotTopology::instance().cachedDistancesFrom(
	    source, canUseRope, canUseShovel, player.getLevel());
	const PlayerBotTopologyDistances& distances = *distancesPtr;
	std::vector<Candidate> candidates;
	for (const auto& entry : g_game.map.getDepotLockerPositions()) {
		std::optional<Candidate> bestForDepot;
		for (const Position& locker : entry.second) {
			uint16_t lockerItemId = 0;
			if (!findDepotLocker(locker, entry.first, lockerItemId)) continue;
			for (int32_t xOffset = -1; xOffset <= 1; ++xOffset) {
				for (int32_t yOffset = -1; yOffset <= 1; ++yOffset) {
					if (xOffset == 0 && yOffset == 0) continue;
					const Position approach(locker.x + xOffset, locker.y + yOffset, locker.z);
					Tile* tile = g_game.map.getTile(approach);
					if (!playerBotStableApproachTile(tile, player)) continue;
					const auto topologyCost = PlayerBotTopology::instance().distanceTo(distances, approach);
					Candidate candidate{approach, topologyCost.value_or(static_cast<uint32_t>(
					    playerBotNavigationDistance(source, approach))), topologyCost.has_value()};
					if (!bestForDepot || std::make_tuple(!candidate.topologyReachable, candidate.cost, candidate.approach) <
					                     std::make_tuple(!bestForDepot->topologyReachable, bestForDepot->cost, bestForDepot->approach)) {
						bestForDepot = candidate;
					}
				}
			}
		}
		if (bestForDepot) candidates.push_back(*bestForDepot);
	}
	std::sort(candidates.begin(), candidates.end(), [](const Candidate& left, const Candidate& right) {
		return std::make_tuple(!left.topologyReachable, left.cost, left.approach) <
		       std::make_tuple(!right.topologyReachable, right.cost, right.approach);
	});
	std::vector<Position> approaches;
	approaches.reserve(candidates.size());
	for (const Candidate& candidate : candidates) approaches.push_back(candidate.approach);
	return approaches;
}

std::vector<Position> PlayerBotController::huntSupplyExitCandidates(Player& player, const Position& source,
    uint16_t itemId) const
{
	struct Candidate {
		Position approach;
		uint32_t cost = 0;
		bool topologyReachable = false;
	};
	const bool canUseRope = g_game.findItemOfType(&player, playerbot::ropeItemId, true) != nullptr;
	const bool canUseShovel = g_game.findItemOfType(&player, shovelToolItemId, true) != nullptr;
	const auto distancesPtr = PlayerBotTopology::instance().cachedDistancesFrom(
	    source, canUseRope, canUseShovel, player.getLevel());
	const PlayerBotTopologyDistances& distances = *distancesPtr;
	if (itemId == 0) itemId = playerbot::recoveryPotionItemId(player.getVocationId());
	std::vector<Candidate> candidates;
	for (Npc* npc : playerBotNpcProviders(g_game.getNpcs(), PlayerBotNpcCapability::Shop, source)) {
		const bool sellsSupplies = std::any_of(npc->getShopOffers().begin(), npc->getShopOffers().end(),
		    [itemId](const ShopInfo& offer) { return offer.itemId == itemId && offer.buyPrice != 0; });
		if (!sellsSupplies) continue;
		std::optional<Candidate> best;
		for (int32_t xOffset = -3; xOffset <= 3; ++xOffset) {
			for (int32_t yOffset = -3; yOffset <= 3; ++yOffset) {
				if (xOffset == 0 && yOffset == 0) continue;
				const Position approach(npc->getPosition().x + xOffset, npc->getPosition().y + yOffset,
				                        npc->getPosition().z);
				Tile* tile = g_game.map.getTile(approach);
				if (!playerBotStableApproachTile(tile, player)) continue;
				const auto topologyCost = PlayerBotTopology::instance().distanceTo(distances, approach);
				Candidate candidate{approach, topologyCost.value_or(static_cast<uint32_t>(
				    playerBotNavigationDistance(source, approach))), topologyCost.has_value()};
				if (!best || std::make_tuple(!candidate.topologyReachable, candidate.cost, candidate.approach) <
				             std::make_tuple(!best->topologyReachable, best->cost, best->approach)) best = candidate;
			}
		}
		if (best) candidates.push_back(*best);
	}
	std::sort(candidates.begin(), candidates.end(), [](const Candidate& left, const Candidate& right) {
		return std::make_tuple(!left.topologyReachable, left.cost, left.approach) <
		       std::make_tuple(!right.topologyReachable, right.cost, right.approach);
	});
	std::vector<Position> approaches;
	approaches.reserve(candidates.size());
	for (const Candidate& candidate : candidates) approaches.push_back(candidate.approach);
	return approaches;
}

void PlayerBotController::onHealthGain(Creature* healer, const Creature& target, uint32_t gain)
{
	survivalRuntime.observeHealthGain(healer && healer->getID() == playerId, target.getID() == playerId, gain);
}

bool PlayerBotController::handleFixedTargetRouteExhausted(Player*, const Position& currentPosition,
	const PlayerBotNavigationRuntimeOutcome& outcome, GameClock::time_point, bool allowStop)
{
	if (!outcome.fixedTargetRouteExhausted || !allowStop) return false;
	if (adversityWait.active()) {
		// Callers treat true as handled and do not schedule, as after stop().
		restAdversityWait(currentPosition, "route_unavailable");
		schedule(navigationInterval);
		return true;
	}
	stop("navigation_route_unavailable", currentPosition);
	return true;
}

std::optional<PlayerBotNavigationStep> PlayerBotController::sidestepBlockedMove(Player& player, const Position& currentPosition,
	                                                                            const PlayerBotNavigationStep& blocked)
{
	// Rejoin the validated route at the following plain move; anything else
	// (a destination, portal, or floor change) keeps the normal recovery.
	const PlayerBotNavigationStep* onward = navigationRuntime.followingStep();
	if (blocked.topologyPortal || blocked.target != blocked.expectedPosition || !onward ||
	    onward->action != PlayerBotNavigationAction::Move || onward->topologyPortal ||
	    onward->target != onward->expectedPosition || onward->target.z != currentPosition.z) return std::nullopt;
	const PlayerBotNavigator navigator;
	const PlayerBotNavigationCostPolicy costPolicy = navigationCostPolicy(player);
	const std::set<Position> avoid{blocked.target};
	// Cardinal moves first: diagonal steps take longer.
	static constexpr Direction directions[] = {DIRECTION_NORTH, DIRECTION_EAST, DIRECTION_SOUTH, DIRECTION_WEST,
	                                           DIRECTION_NORTHEAST, DIRECTION_SOUTHEAST, DIRECTION_SOUTHWEST,
	                                           DIRECTION_NORTHWEST};
	for (Direction direction : directions) {
		const Position via = getNextPosition(direction, currentPosition);
		if (via == onward->target || !Position::areInRange<1, 1, 0>(via, onward->target)) continue;
		const Tile* tile = g_game.map.getTile(via);
		if (!tile || tile->getTopCreature() || costPolicy.dangerAt(via) > costPolicy.dangerAt(blocked.target)) continue;
		PlayerBotNavigationStep first;
		first.direction = direction;
		first.target = first.expectedPosition = via;
		PlayerBotNavigationStep second = *onward;
		second.direction = getDirectionTo(via, onward->target);
		if (!navigator.validateStep(player, currentPosition, first, avoid) ||
		    !navigator.validateStep(player, via, second, avoid)) continue;
		navigationRuntime.sidestep(first, second.direction);
		return first;
	}
	return std::nullopt;
}

bool PlayerBotController::hasFreeWalkableNeighbor(Player& player, const Position& currentPosition) const
{
	static constexpr Direction directions[] = {DIRECTION_NORTH, DIRECTION_EAST, DIRECTION_SOUTH, DIRECTION_WEST,
	                                           DIRECTION_NORTHEAST, DIRECTION_SOUTHEAST, DIRECTION_SOUTHWEST,
	                                           DIRECTION_NORTHWEST};
	for (Direction direction : directions) {
		const Position neighbor = getNextPosition(direction, currentPosition);
		Tile* tile = g_game.map.getTile(neighbor);
		if (!tile || tile->getTopCreature()) continue;
		if (tile->queryAdd(0, player, 1, 0) == RETURNVALUE_NOERROR) {
			return true;
		}
	}
	return false;
}

bool PlayerBotController::enclosedByCreatures(Player& player, const Position& currentPosition) const
{
	return playerbot::playerBotPocketSealedByCreatures(currentPosition, [&player](const Position& position) {
		Tile* tile = g_game.map.getTile(position);
		if (!tile) return playerbot::PlayerBotPocketTile::Blocked;
		if (tile->getTopCreature()) {
			return tile->queryAdd(0, player, 1, FLAG_IGNOREBLOCKCREATURE) == RETURNVALUE_NOERROR ?
			    playerbot::PlayerBotPocketTile::Creature : playerbot::PlayerBotPocketTile::Blocked;
		}
		if (playerbot::playerBotTileHasUseExit(*tile, player)) return playerbot::PlayerBotPocketTile::Exit;
		if (tile->queryAdd(0, player, 1, 0) != RETURNVALUE_NOERROR) return playerbot::PlayerBotPocketTile::Blocked;
		return tile->hasFlag(TILESTATE_FLOORCHANGE) || tile->hasFlag(TILESTATE_TELEPORT) ?
		    playerbot::PlayerBotPocketTile::Exit : playerbot::PlayerBotPocketTile::Open;
	});
}

bool PlayerBotController::originBlockedByCreatures(Player& player, const Position& currentPosition,
	                                              const std::set<Position>& blockedPositions) const
{
	static constexpr Direction directions[] = {DIRECTION_NORTH, DIRECTION_EAST, DIRECTION_SOUTH, DIRECTION_WEST,
	                                           DIRECTION_NORTHEAST, DIRECTION_SOUTHEAST, DIRECTION_SOUTHWEST,
	                                           DIRECTION_NORTHWEST};
	bool sawWalkable = false;
	bool sawCreatureOrBlock = false;
	for (Direction direction : directions) {
		const Position neighbor = getNextPosition(direction, currentPosition);
		Tile* tile = g_game.map.getTile(neighbor);
		if (!tile || tile->queryAdd(0, player, 1, FLAG_IGNOREBLOCKCREATURE) != RETURNVALUE_NOERROR) {
			continue;
		}
		sawWalkable = true;
		const Creature* creature = tile->getTopCreature();
		const bool occupied = creature && creature != &player;
		const bool suppressed = blockedPositions.count(neighbor) != 0;
		if (!occupied && !suppressed) {
			return false;
		}
		sawCreatureOrBlock = true;
	}
	return sawWalkable && sawCreatureOrBlock;
}

std::optional<Position> PlayerBotController::selectPushDestination(
	const Player& player, const Creature& blocker, const Position& currentPosition,
	const std::optional<Position>& nextStep) const
{
	if (!blocker.getMonster() || !blocker.isPushable() || blocker.isMovementBlocked()) {
		return std::nullopt;
	}
	const Position& blockerPos = blocker.getPosition();
	if (!Position::areInRange<1, 1, 0>(currentPosition, blockerPos)) {
		return std::nullopt;
	}
	static constexpr Direction directions[] = {DIRECTION_NORTH, DIRECTION_EAST, DIRECTION_SOUTH, DIRECTION_WEST,
	                                           DIRECTION_NORTHEAST, DIRECTION_SOUTHEAST, DIRECTION_SOUTHWEST,
	                                           DIRECTION_NORTHWEST};
	auto freeNeighbors = [&](const Position& origin) {
		uint32_t count = 0;
		for (Direction dir : directions) {
			const Position adj = getNextPosition(dir, origin);
			Tile* tile = g_game.map.getTile(adj);
			if (tile && !tile->getTopCreature() && tile->queryAdd(0, player, 1, 0) == RETURNVALUE_NOERROR) {
				++count;
			}
		}
		return count;
	};
	std::vector<PlayerBotPushCandidate> candidates;
	for (Direction dir : directions) {
		const Position dest = getNextPosition(dir, blockerPos);
		if (dest == currentPosition) continue;
		Tile* toTile = g_game.map.getTile(dest);
		if (!toTile || toTile->hasFlag(TILESTATE_BLOCKPATH | TILESTATE_FLOORCHANGE | TILESTATE_TELEPORT)) continue;
		if ((blocker.getZone() == ZONE_PROTECTION && !toTile->hasFlag(TILESTATE_PROTECTIONZONE)) ||
		    (blocker.getZone() == ZONE_NOPVP && !toTile->hasFlag(TILESTATE_NOPVPZONE))) continue;
		bool occupied = false;
		if (const CreatureVector* creatures = toTile->getCreatures()) {
			for (const Creature* existing : *creatures) {
				if (existing && !existing->isInGhostMode()) {
					occupied = true;
					break;
				}
			}
		}
		if (occupied) continue;
		if (toTile->queryAdd(0, blocker, 1, 0) != RETURNVALUE_NOERROR) continue;
		candidates.push_back({dest, freeNeighbors(dest)});
	}
	return playerBotChoosePushDestination(currentPosition, blockerPos, nextStep, candidates);
}

bool PlayerBotController::handlePassageBlocker(Player& player, const Position& currentPosition,
	const PlayerBotNavigationStep& step, const Player& other, PlayerBotNavigationRuntimeOutcome* navigationOutcome)
{
	const auto walkable = trafficWalkable(player);
	const auto occupied = trafficOccupied(player);
	const Position otherPosition = other.getPosition();
	if (!playerBotPassageNarrow(currentPosition, walkable) && !playerBotPassageNarrow(otherPosition, walkable)) return false;
	const auto now = GameClock::now();
	if (traffic.observePeer(other.getID(), otherPosition, now) >= PlayerBotTrafficAwareness::stationaryLimit) return false;
	const Direction intent = playerBotIntentFacing(currentPosition, step.target);
	if (player.getDirection() != intent) g_game.playerTurn(playerId, intent);
	const PlayerBotPassageObservation observation{
	    playerId, other.getID(), currentPosition, otherPosition, other.getDirection(),
	    playerBotPassageRetreat(currentPosition, otherPosition, walkable, occupied),
	    playerBotPassageRetreat(otherPosition, currentPosition, walkable, occupied)};
	PlayerBotPassageRole role = playerBotPassageRole(observation);
	const char* reason = role == PlayerBotPassageRole::Queue ? "not_opposing" :
	                     role == PlayerBotPassageRole::Proceed ? "other_backs_off" : "shorter_retreat";
	auto fields = [&](const char* decision, const char* why) {
		return std::string("\"decision\":") + jsonString(decision) + ",\"reason\":" + jsonString(why) +
		       ",\"counterpart_id\":" + std::to_string(other.getID()) + ",\"counterpart\":" + jsonString(other.getName()) +
		       ",\"counterpart_position\":" + trafficPosition(otherPosition) +
		       ",\"self_retreat\":" + trafficRetreat(observation.selfRetreat) +
		       ",\"other_retreat\":" + trafficRetreat(observation.otherRetreat);
	};
	if (role == PlayerBotPassageRole::GiveWay) {
		std::vector<Position> passage = playerBotPassageTiles({currentPosition, otherPosition}, walkable);
		const auto hold = playerBotPassageHoldPath(currentPosition, otherPosition, passage, walkable, occupied);
		if (hold && !hold->empty()) {
			emit("traffic", currentPosition, fields("give_way", reason) + ",\"passage_tiles\":" +
			     std::to_string(passage.size()) + ",\"hold\":" + trafficPosition(hold->back()));
			traffic.beginGiveWay({other.getID(), currentPosition, otherPosition, std::move(passage), {}, now, std::nullopt});
			// Backing off and returning are not route oscillation.
			navigationRuntime.resetProgress();
			return processGiveWay(player, currentPosition, navigationOutcome);
		}
		role = PlayerBotPassageRole::Proceed;
		reason = "no_hold_tile";
	}
	const uint32_t delay = traffic.throttle.next(playerBotTrafficSignature({
	    playerBotTrafficKey(currentPosition), other.getID(), playerBotTrafficKey(otherPosition),
	    static_cast<uint64_t>(other.getDirection()), static_cast<uint64_t>(role)}), navigationDecisionDelay(player));
	if (!traffic.throttle.repeated()) {
		emit("traffic", currentPosition, fields(playerBotPassageRoleName(role), reason));
	}
	if (navigationOutcome) {
		*navigationOutcome = {};
		navigationOutcome->localCreatureWait = true;
	}
	schedule(delay);
	return true;
}

bool PlayerBotController::processGiveWay(Player& player, const Position& currentPosition,
	                                     PlayerBotNavigationRuntimeOutcome* navigationOutcome)
{
	auto& maneuver = *traffic.giveWay();
	const auto now = GameClock::now();
	auto wait = [&](uint32_t delay) {
		if (navigationOutcome) {
			*navigationOutcome = {};
			navigationOutcome->localCreatureWait = true;
		}
		schedule(delay);
		return true;
	};
	// Drop trail tiles a rejected step never reached.
	if (currentPosition == maneuver.origin) {
		maneuver.trail.clear();
	} else if (const auto walked = std::find(maneuver.trail.begin(), maneuver.trail.end(), currentPosition);
	           walked != maneuver.trail.end()) {
		maneuver.trail.erase(std::next(walked), maneuver.trail.end());
	} else {
		finishGiveWay(currentPosition, "displaced", false);
		return wait(navigationDecisionDelay(player));
	}
	if (traffic.giveWayExpired(now)) {
		finishGiveWay(currentPosition, "expired", true);
		return wait(navigationDecisionDelay(player));
	}
	if (player.getWalkDelay() > 0 || !player.canDoAction()) return wait(navigationDecisionDelay(player));
	const auto walkable = trafficWalkable(player);
	const auto occupied = trafficOccupied(player);
	const auto path = playerBotPassageHoldPath(currentPosition, maneuver.front, maneuver.passage, walkable, occupied);
	if (!path) {
		finishGiveWay(currentPosition, "no_hold_tile", true);
		return wait(navigationDecisionDelay(player));
	}
	if (path->empty()) {
		if (!maneuver.holdingSince) {
			maneuver.holdingSince = now;
			emit("traffic", currentPosition, "\"decision\":\"hold\",\"counterpart_id\":" +
			     std::to_string(maneuver.counterpartId) + ",\"steps\":" + std::to_string(maneuver.trail.size()));
		}
		// The passage is clear once nobody stands in it, whichever way they went.
		uint64_t occupancy = playerBotTrafficKey(currentPosition);
		bool clear = true;
		for (const Position& tile : maneuver.passage) {
			if (!occupied(tile)) continue;
			clear = false;
			occupancy = playerBotTrafficSignature({occupancy, playerBotTrafficKey(tile)});
		}
		if (clear || traffic.holdExpired(now)) {
			finishGiveWay(currentPosition, clear ? "passage_clear" : "hold_timeout", true);
			return wait(navigationDecisionDelay(player));
		}
		return wait(traffic.throttle.next(occupancy, navigationDecisionDelay(player)));
	}
	maneuver.holdingSince.reset();
	const Position next = path->front();
	if (occupied(next)) {
		// Face the way out so whoever stands there reads it as opposing traffic.
		const Direction intent = playerBotIntentFacing(currentPosition, next);
		if (player.getDirection() != intent) g_game.playerTurn(playerId, intent);
		const Tile* tile = g_game.map.getTile(next);
		const Creature* blocker = tile ? tile->getTopCreature() : nullptr;
		return wait(traffic.throttle.next(playerBotTrafficSignature({playerBotTrafficKey(currentPosition),
		    playerBotTrafficKey(next), blocker ? blocker->getID() : 0,
		    blocker ? static_cast<uint64_t>(blocker->getDirection()) : 0}), navigationDecisionDelay(player)));
	}
	if (maneuver.trail.size() >= PlayerBotTrafficAwareness::trailLimit) {
		finishGiveWay(currentPosition, "trail_limit", false);
		return wait(navigationDecisionDelay(player));
	}
	PlayerBotNavigationStep move;
	move.direction = getDirectionTo(currentPosition, next);
	move.target = move.expectedPosition = next;
	if (!executeNavigationStep(&player, move)) {
		finishGiveWay(currentPosition, "step_rejected", true);
		return wait(navigationDecisionDelay(player));
	}
	maneuver.trail.push_back(next);
	traffic.throttle.reset();
	return wait(navigationDecisionDelay(player));
}

void PlayerBotController::finishGiveWay(const Position& currentPosition, const char* reason, bool returnToRoute)
{
	const auto& maneuver = *traffic.giveWay();
	const auto now = GameClock::now();
	const auto held = maneuver.holdingSince ?
	    std::chrono::duration_cast<std::chrono::milliseconds>(now - *maneuver.holdingSince).count() : 0;
	emit("traffic", currentPosition, "\"decision\":\"release\",\"reason\":" + jsonString(reason) +
	     ",\"counterpart_id\":" + std::to_string(maneuver.counterpartId) + ",\"held_ms\":" + std::to_string(held) +
	     ",\"elapsed_ms\":" + std::to_string(
	         std::chrono::duration_cast<std::chrono::milliseconds>(now - maneuver.startedAt).count()));
	const bool atTrailEnd = maneuver.trail.empty() ? currentPosition == maneuver.origin :
	                        currentPosition == maneuver.trail.back();
	if (returnToRoute && atTrailEnd && navigationRuntime.routeSize() != 0) {
		// Walk back the way we came; the validated route resumes at the origin,
		// so no new route search is needed.
		std::deque<PlayerBotNavigationStep> back;
		Position from = currentPosition;
		for (auto it = maneuver.trail.rbegin(); it != maneuver.trail.rend(); ++it) {
			const Position to = std::next(it) == maneuver.trail.rend() ? maneuver.origin : *std::next(it);
			PlayerBotNavigationStep step;
			step.direction = getDirectionTo(from, to);
			step.target = step.expectedPosition = to;
			back.push_back(step);
			from = to;
		}
		navigationRuntime.prependSteps(back);
	} else if (currentPosition != maneuver.origin) {
		navigationRuntime.deferPlan();
	}
	navigationRuntime.resetProgress();
	traffic.endGiveWay();
}

std::optional<PlayerBotNavigationStep> PlayerBotController::selectPullBackStep(
	Player& player, const Position& currentPosition, const Position& blockedTarget,
	const PlayerBotNavigationRiskProfile* risk) const
{
	static constexpr Direction directions[] = {DIRECTION_NORTH, DIRECTION_EAST, DIRECTION_SOUTH, DIRECTION_WEST,
	                                           DIRECTION_NORTHEAST, DIRECTION_SOUTHEAST, DIRECTION_SOUTHWEST,
	                                           DIRECTION_NORTHWEST};
	const PlayerBotNavigator navigator;
	PlayerBotNavigationCostPolicy costPolicy = navigationCostPolicy(player);
	if (risk) costPolicy.risk = *risk;
	const uint32_t currentDanger = costPolicy.dangerAt(currentPosition);
	const std::set<Position> avoid{blockedTarget};

	auto freeNeighborCount = [&](const Position& origin) {
		uint32_t count = 0;
		for (Direction dir : directions) {
			const Position adj = getNextPosition(dir, origin);
			Tile* tile = g_game.map.getTile(adj);
			if (tile && !tile->getTopCreature() && tile->queryAdd(0, player, 1, 0) == RETURNVALUE_NOERROR) {
				++count;
			}
		}
		return count;
	};

	std::optional<PlayerBotNavigationStep> best;
	uint32_t bestOpenNeighbors = 0;
	uint32_t bestDistanceFromBlocker = 0;
	bool bestCardinal = false;
	for (Direction direction : directions) {
		const Position candidate = getNextPosition(direction, currentPosition);
		if (candidate == blockedTarget) continue;
		Tile* tile = g_game.map.getTile(candidate);
		if (!tile || tile->getTopCreature() || !playerBotStableApproachTile(tile, player)) continue;
		if (costPolicy.dangerAt(candidate) > currentDanger) continue;
		PlayerBotNavigationStep step;
		step.direction = direction;
		step.target = step.expectedPosition = candidate;
		if (!navigator.validateStep(player, currentPosition, step, avoid) ||
		    !travelSafety.stepSafe(player, step, cachedCombatProfile(player), riskProfile)) {
			continue;
		}
		const uint32_t distFromBlocker = playerBotNavigationDistance(candidate, blockedTarget);
		if (distFromBlocker <= 1) continue; // Step away from the choke, not alongside the blocker.
		const uint32_t openNeighbors = freeNeighborCount(candidate);
		const bool cardinal = direction == DIRECTION_NORTH || direction == DIRECTION_EAST ||
		                      direction == DIRECTION_SOUTH || direction == DIRECTION_WEST;
		if (!best ||
		    std::tie(openNeighbors, distFromBlocker, cardinal) >
		        std::tie(bestOpenNeighbors, bestDistanceFromBlocker, bestCardinal)) {
			best = step;
			bestOpenNeighbors = openNeighbors;
			bestDistanceFromBlocker = distFromBlocker;
			bestCardinal = cardinal;
		}
	}
	return best;
}

bool PlayerBotController::processNavigation(Player* player, const Position& currentPosition, const Position& destination,
	                                            PlayerBotNavigationRuntimeOutcome* navigationOutcome,
	                                            uint64_t maximumExpandedNodes, bool sameFloorOnly,
	                                            const PlayerBotNavigationRiskProfile* risk, bool allowRoutePlanning)

{
	return processNavigation(player, currentPosition, PlayerBotNavigationGoal::exact(destination), navigationOutcome,
	                         maximumExpandedNodes, false, sameFloorOnly, risk, allowRoutePlanning);
}

bool PlayerBotController::processNavigation(Player* player, const Position& currentPosition, const PlayerBotNavigationGoal& goal,
	                                            PlayerBotNavigationRuntimeOutcome* navigationOutcome,
	                                            uint64_t maximumExpandedNodes, bool npcApproach, bool sameFloorOnly,
	                                            const PlayerBotNavigationRiskProfile* risk, bool allowRoutePlanning)
{
	const Position destination = goal.representative();
	const auto now = GameClock::now();
	const auto navCombat = cachedCombatProfile(*player);
	if (travelSafety.refreshNavigationExposure(currentPosition, navCombat)) {
		navigationRuntime.deferPlan();
	}
	if (travelSafety.deferredWaitActive(now)) {
		schedule(blockedRouteRetryInterval);
		return false;
	}
	if (allowRoutePlanning) {
		const auto& requestedRisk = risk ? *risk : riskProfile;
		if ((navigationPlanningRisk && *navigationPlanningRisk != requestedRisk) ||
		    (!navigationPlanningRisk && risk && risk->requiresZeroRisk())) resetNavigation();
		navigationPlanningRisk = requestedRisk;
	}
	const PlayerBotNavigationRuntimeTiming timing = {
		now, navigationStepTimeout, navigationBlockSuppression, navigationOscillationSuppression,
	};
	PlayerBotNavigationRuntimeOutcome outcome = navigationRuntime.process({
		currentPosition, goal, player->getWalkDelay() > 0 || !player->canDoAction(), player->canDoAction(), timing,
	});
	huntCoordinator.observeTransitPosition(currentPosition);
	if (outcome.fixedTargetChanged) {
		huntCoordinator.clearTransitMovementFallback();
		localBlockerPolicy.reset();
	} else if (outcome.positionalProgress) {
		localBlockerPolicy.observeProgress(goal.distance(currentPosition));
	}
	if (traffic.giveWay()) {
		// A give-way maneuver owns movement until it releases; the validated
		// route stays queued behind it.
		if (outcome.fixedTargetChanged || outcome.destinationReached) traffic.endGiveWay();
		else if (processGiveWay(*player, currentPosition, navigationOutcome)) return false;
	}
	if (outcome.routeRequest && !allowRoutePlanning) {
		if (navigationOutcome) *navigationOutcome = outcome;
		return false;
	}
	if (outcome.routeRequest) {
		const uint64_t routeNodeBudget = std::min(outcome.routeRequest->maximumExpandedNodes, maximumExpandedNodes);
		const PlayerBotFixtureRoutePlan fixturePlan = fixtureDriver.navigationPlan(routeNodeBudget, npcApproach);
		const PlayerBotFixtureLocalRouteRecovery localRecovery = fixtureDriver.localRouteRecovery();
		const NavigationPreflightFixture preflightFixture = fixtureDriver.navigationPreflightFixture();
		std::set<Position> blockedPositions = outcome.routeRequest->blockedPositions;
		if (localRecovery.enabled) blockedPositions.insert(localRecovery.suppressedPosition);
		PlayerBotNavigationRoutePlan routePlan;
		if (fixturePlan.forceFailure) {
			routePlan.metrics.attempted = true;
			routePlan.metrics.result = PlayerBotNavigationResult::Unreachable;
			routePlan.metrics.expandedNodes = outcome.routeRequest->maximumExpandedNodes;
		} else if (preflightFixture != NavigationPreflightFixture::None) {
			routePlan.metrics.attempted = true;
			routePlan.metrics.result = PlayerBotNavigationResult::Reached;
			routePlan.metrics.steps = 1;
			routePlan.metrics.fare = preflightFixture == NavigationPreflightFixture::Fare ? 1 : 0;
			routePlan.metrics.dangerCost = preflightFixture == NavigationPreflightFixture::Risk ? 1001 : 0;
			routePlan.metrics.maximumHealthLossPerSecond = preflightFixture == NavigationPreflightFixture::Risk ? 1 : 0;
			routePlan.steps.push_back({PlayerBotNavigationAction::Move, DIRECTION_NONE, currentPosition, currentPosition});
		} else {
			const uint64_t effectiveBudget = std::min(fixturePlan.maximumExpandedNodes, routeNodeBudget);
			routePlan = planNavigationRoute(*player, outcome.routeRequest->goal, blockedPositions,
			                                effectiveBudget, sameFloorOnly, risk);
		}
		PlayerBotNavigationCostPolicy transientPolicy = navigationCostPolicy(*player);
		if (risk) transientPolicy.risk = *risk;
		const auto transientRejection = playerBotNavigationTransientRejection(routePlan, transientPolicy,
		    [player](const PlayerBotNavigationStep& step) -> uint32_t {
			    return step.action == PlayerBotNavigationAction::Move ? player->getStepDuration(step.direction) : 1000;
		    });
		if (transientRejection) {
			travelSafety.deferUnsafe(currentPosition, *transientRejection, "route_threat",
			    [this](const char* event, const Position& pos, const std::string& fields) { emit(event, pos, fields); });
			navigationRuntime.deferPlan();
			travelSafety.approachFrontier(*player, goal, navigationCostPolicy(*player),
			    [this](Player* p, const PlayerBotNavigationStep& s) { return executeNavigationStep(p, s); });
			schedule(blockedRouteRetryInterval);
			return false;
		}
		const PlayerBotPendingMovementResult movementResult = outcome.movementResult;
		const std::optional<Position> failedMovementTarget = outcome.failedMovementTarget;
		std::optional<PlayerBotNavigationStep> failedMovementStep = std::move(outcome.failedMovementStep);
		const bool positionalProgress = outcome.positionalProgress;
		outcome = observeNavigationPlan(*player, goal, std::move(routePlan), false, &transientPolicy);
		outcome.movementResult = movementResult;
		outcome.failedMovementTarget = failedMovementTarget;
		outcome.failedMovementStep = std::move(failedMovementStep);
		outcome.positionalProgress = positionalProgress;
	}
	if (outcome.plan.attempted && !outcome.routeUnavailable &&
	    !huntTravelFareAffordable(*player, outcome.plan.fare, huntTravelBudgetPhase)) {
		const PlayerBotNavigationRuntimeOutcome rejection = navigationRuntime.rejectAcceptedPlan();
		outcome.routeUnavailable = true;
		outcome.fixedTargetRouteFailures = rejection.fixedTargetRouteFailures;
		outcome.fixedTargetRouteExhausted = rejection.fixedTargetRouteExhausted;
		outcome.command = rejection.command;
		if (navigationOutcome) *navigationOutcome = outcome;
		telemetry.emit("navigation_progress", currentPosition,
		     "\"result\":\"skipped\",\"reason\":" +
		         jsonString(playerBotHuntTravelFareRejectionReason(huntTravelBudgetPhase)) +
		         ",\"budget_phase\":" + jsonString(playerBotHuntTravelBudgetPhaseName(huntTravelBudgetPhase)) +
		         ",\"destination\":{\"x\":" + std::to_string(destination.x) + ",\"y\":" +
		         std::to_string(destination.y) + ",\"z\":" +
		         std::to_string(static_cast<uint16_t>(destination.z)) + "},\"fare\":" +
		         std::to_string(outcome.plan.fare) + ",\"return_fare_reserve\":" +
		         std::to_string(huntTravelReturnFareReserve(huntTravelBudgetPhase)) +
		         ",\"recovery_funds_reserve\":" +
		         std::to_string(huntTravelRecoveryFundsReserve(*player, huntTravelBudgetPhase)) +
		         ",\"fixed_target_route_failures\":" + std::to_string(outcome.fixedTargetRouteFailures));
		if (handleFixedTargetRouteExhausted(player, currentPosition, outcome, now, true)) return false;
		schedule(blockedRouteRetryInterval);
		return false;
	}
	if (outcome.plan.attempted && !outcome.routeUnavailable) {
		travelSafety.resumeSafe(currentPosition,
		    [this](const char* event, const Position& pos, const std::string& fields) { emit(event, pos, fields); });
	}
	if (risk && outcome.plan.attempted && !outcome.routeUnavailable) {
		if (playerBotNavigationRiskVerdict(*risk, outcome.plan) == PlayerBotNavigationRiskVerdict::Rejected ||
		    (outcome.plan.dangerEvidence == PlayerBotNavigationDangerEvidence::Coarse &&
		     playerBotNavigationLocalRiskVerdict(*risk, outcome.plan) == PlayerBotNavigationRiskVerdict::Rejected)) {
			huntCoordinator.clearTransitMovementFallback();
			outcome.routeUnsafe = true;
			const PlayerBotNavigationRuntimeOutcome rejection = navigationRuntime.rejectAcceptedPlan();
			outcome.routeUnavailable = true;
			outcome.fixedTargetRouteFailures = rejection.fixedTargetRouteFailures;
			outcome.fixedTargetRouteExhausted = rejection.fixedTargetRouteExhausted;
			outcome.command = rejection.command;
			if (navigationOutcome) *navigationOutcome = outcome;
			telemetry.emit("navigation_progress", currentPosition,
			     "\"result\":\"skipped\",\"reason\":\"route_danger_above_tolerance\",\"destination\":{\"x\":" +
			         std::to_string(destination.x) + ",\"y\":" + std::to_string(destination.y) +
			         ",\"z\":" + std::to_string(static_cast<uint16_t>(destination.z)) +
			         "},\"danger_cost\":" + std::to_string(outcome.plan.dangerCost) +
			         ",\"maximum_health_loss_per_second\":" +
			         std::to_string(outcome.plan.maximumHealthLossPerSecond) +
			         ",\"fixed_target_route_failures\":" + std::to_string(outcome.fixedTargetRouteFailures));
			if (handleFixedTargetRouteExhausted(player, currentPosition, outcome, now, true)) return false;
			schedule(navigationDecisionDelay(*player));
			return false;
		}
	}
	if (navigationOutcome) *navigationOutcome = outcome;
	fixtureDriver.observeNavigationPlan(outcome.plan.attempted);
	if (outcome.destinationReached) {
		huntCoordinator.clearTransitMovementFallback();
		// A navigation leg (for example, coarse NPC approach) can finish
		// without completing the transit goal or renewing blocker attempts.
		resetNavigation();
		return true;
	}
	if (outcome.oscillation) {
		const PlayerBotNavigationOscillation& oscillation = *outcome.oscillation;
		std::ostringstream fields;
		fields << "\"result\":\"suppressed\",\"reason\":\"position_oscillation\""
		       << ",\"destination\":{\"x\":" << destination.x << ",\"y\":" << destination.y
		       << ",\"z\":" << static_cast<uint16_t>(destination.z) << '}'
		       << ",\"blocked_target\":{\"x\":" << oscillation.blockedTarget.x
		       << ",\"y\":" << oscillation.blockedTarget.y
		       << ",\"z\":" << static_cast<uint16_t>(oscillation.blockedTarget.z) << '}'
		       << ",\"position_a\":{\"x\":" << currentPosition.x << ",\"y\":" << currentPosition.y
		       << ",\"z\":" << static_cast<uint16_t>(currentPosition.z) << '}'
		       << ",\"position_b\":{\"x\":" << oscillation.previousPosition.x
		       << ",\"y\":" << oscillation.previousPosition.y
		       << ",\"z\":" << static_cast<uint16_t>(oscillation.previousPosition.z) << '}';
		telemetry.emit("navigation_progress", currentPosition, fields.str());
		telemetry.recordStuckEvent();
		schedule(blockedRouteRetryInterval);
		return false;
	}

	if (outcome.movementResult == PlayerBotPendingMovementResult::Waiting) {
		schedule(navigationDecisionDelay(*player));
		return false;
	}
	if (outcome.movementResult == PlayerBotPendingMovementResult::LandingOffset && outcome.failedMovementStep) {
		// Not a failure: the route is replanned from the actual landing. Keep the
		// record so systematic prediction drift stays visible.
		const PlayerBotNavigationStep& step = *outcome.failedMovementStep;
		auto position = [](const Position& p) {
			return "{\"x\":" + std::to_string(p.x) + ",\"y\":" + std::to_string(p.y) +
			       ",\"z\":" + std::to_string(p.z) + '}';
		};
		telemetry.emit("navigation_progress", currentPosition,
		    std::string("\"result\":\"step_mismatch\",\"action\":\"") + playerBotNavigationActionName(step.action) +
		    "\",\"item_id\":" + std::to_string(step.itemId) + ",\"target\":" + position(step.target) +
		    ",\"expected\":" + position(step.expectedPosition) + ",\"actual\":" + position(currentPosition) +
		    ",\"cause\":\"landing_offset\",\"step_failures\":0");
	}
	if (outcome.movementResult == PlayerBotPendingMovementResult::Mismatch) {
		huntCoordinator.observeTransitMovementFailure(currentPosition, outcome.failedMovementTarget);
		telemetry.logActionFailure("navigate", "step_result_mismatch", currentPosition);
		if (const auto& step = outcome.failedMovementStep) {
			// Classify from what the target tile holds now. A blocker that has
			// already moved on reads as "cleared".
			lastStepFailure = {"cleared", {}};
			const Tile* tile = g_game.map.getTile(step->target);
			const Creature* creature = tile ? tile->getTopCreature() : nullptr;
			if (step->action != PlayerBotNavigationAction::Move) {
				lastStepFailure.cause = "landing_mismatch";
			} else if (!tile) {
				lastStepFailure.cause = "tile_missing";
			} else if (creature && creature != player) {
				lastStepFailure = {creature->getMonster() ? "monster" : creature->getPlayer() ? "player" :
				                   creature->getNpc() ? "npc" : "creature", creature->getName()};
				navigationRuntime.suppressPosition(step->target, now + playerbot::creatureBlockSuppression);
			} else if (tile->queryAdd(0, *player, 1, FLAG_IGNOREBLOCKCREATURE) != RETURNVALUE_NOERROR) {
				lastStepFailure.cause = "tile_blocked";
				if (const TileItemVector* items = tile->getItemList()) {
					for (const Item* item : *items) {
						if (!item->hasProperty(CONST_PROP_BLOCKSOLID) && !item->hasProperty(CONST_PROP_BLOCKPATH)) continue;
						lastStepFailure.blocker = std::to_string(item->getID());
						break;
					}
				}
			}
			// The planner's predicted landing disagreed with the server's.
			auto position = [](const Position& p) {
				return "{\"x\":" + std::to_string(p.x) + ",\"y\":" + std::to_string(p.y) +
				       ",\"z\":" + std::to_string(p.z) + '}';
			};
			telemetry.emit("navigation_progress", currentPosition,
			    std::string("\"result\":\"step_mismatch\",\"action\":\"") + playerBotNavigationActionName(step->action) +
			    "\",\"direction\":" + std::to_string(static_cast<uint32_t>(step->direction)) +
			    ",\"item_id\":" + std::to_string(step->itemId) + ",\"target\":" + position(step->target) +
			    ",\"expected\":" + position(step->expectedPosition) + ",\"actual\":" + position(currentPosition) +
			    ",\"cause\":\"" + lastStepFailure.cause + "\",\"blocker\":" +
			    (lastStepFailure.blocker.empty() ? std::string("null") : jsonString(lastStepFailure.blocker)) +
			    ",\"step_failures\":" + std::to_string(outcome.stepFailureCount));
		}
		if (outcome.stepFailureCount >= maximumRepeatedNavigationStepFailures) {
			schedule(blockedRouteRetryInterval);
			return false;
		}
	}
	if (outcome.pendingWorldChange) {
		const bool unchanged = findNavigationItem(*outcome.pendingWorldChange) != nullptr;
		Tile* targetTile = g_game.map.getTile(outcome.pendingWorldChange->target);
		const bool expectedStateReached = outcome.pendingWorldChange->expectedItemId == 0 ||
		                                  findNavigationItem(*outcome.pendingWorldChange,
		                                                     outcome.pendingWorldChange->expectedItemId) != nullptr;
		const bool blockedDoor = outcome.pendingWorldChange->action == PlayerBotNavigationAction::UseDoor &&
		                         (!targetTile || targetTile->queryAdd(0, *player, 1, FLAG_IGNOREBLOCKCREATURE) != RETURNVALUE_NOERROR);
		if (unchanged || !expectedStateReached || blockedDoor) {
			telemetry.logActionFailure("navigate", "transition_state_unchanged", currentPosition);
		}
		navigationRuntime.observeWorldChange(
		    {*outcome.pendingWorldChange, unchanged || !expectedStateReached || blockedDoor,
		     now, navigationBlockSuppression});
	}
	if (outcome.plan.attempted) {
		telemetry.recordPathfinding(outcome.plan.elapsed, !outcome.routeUnavailable);
		if (outcome.routeUnavailable) {
			huntCoordinator.observeTransitMovementFailure(currentPosition);
			telemetry.emit("navigation_progress", currentPosition,
			     "\"result\":\"failed\",\"reason\":\"route_unavailable\",\"cycle_phase\":" +
			         jsonString(cyclePhaseName()) + ",\"destination\":{\"x\":" + std::to_string(destination.x) +
			         ",\"y\":" + std::to_string(destination.y) + ",\"z\":" +
			         std::to_string(static_cast<uint16_t>(destination.z)) + "},\"plan_result\":" +
			         std::to_string(static_cast<uint16_t>(outcome.plan.result)) + ",\"expanded_nodes\":" +
			         std::to_string(outcome.plan.expandedNodes) + ",\"closest_position\":{\"x\":" +
			         std::to_string(outcome.plan.closestPosition.x) + ",\"y\":" +
			         std::to_string(outcome.plan.closestPosition.y) + ",\"z\":" +
			         std::to_string(static_cast<uint16_t>(outcome.plan.closestPosition.z)) + "},\"waypoint\":{\"x\":" +
			         std::to_string(outcome.plan.waypoint.x) + ",\"y\":" + std::to_string(outcome.plan.waypoint.y) +
			         ",\"z\":" + std::to_string(static_cast<uint16_t>(outcome.plan.waypoint.z)) + "}");
			telemetry.logActionFailure("navigate", "route_unavailable", currentPosition);
			if (handleFixedTargetRouteExhausted(player, currentPosition, outcome, now, true)) {
				schedule(blockedRouteRetryInterval);
				return false;
			}
			schedule(blockedRouteRetryInterval);
			return false;
		}
		std::ostringstream fields;
		fields << "\"action\":\"plan\",\"result\":\"success\",\"steps\":" << outcome.plan.steps
		       << ",\"expanded_nodes\":" << outcome.plan.expandedNodes
		       << ",\"danger_aware\":" << (outcome.plan.dangerAware ? "true" : "false")
		       << ",\"movement_cost\":" << outcome.plan.movementCost
		       << ",\"fare\":" << outcome.plan.fare
		       << ",\"danger_cost\":" << outcome.plan.dangerCost
		       << ",\"local_danger_cost\":" << outcome.plan.localDangerCost
		       << ",\"maximum_health_loss_per_second\":" << outcome.plan.maximumHealthLossPerSecond
		       << ",\"same_floor\":" << (sameFloorOnly ? "true" : "false")
		       << ",\"destination\":{\"x\":" << destination.x
		       << ",\"y\":" << destination.y << ",\"z\":" << static_cast<uint16_t>(destination.z) << '}'
		       << ",\"waypoint\":{\"x\":" << outcome.plan.waypoint.x << ",\"y\":" << outcome.plan.waypoint.y
		       << ",\"z\":" << static_cast<uint16_t>(outcome.plan.waypoint.z) << '}'
		       // Tool passages are only routable while the tool is carried.
		       << ",\"rope_available\":" << (g_game.findItemOfType(player, playerbot::ropeItemId, true) ? "true" : "false")
		       << ",\"shovel_available\":" << (g_game.findItemOfType(player, shovelToolItemId, true) ? "true" : "false");
		telemetry.emit("action_result", currentPosition, fields.str());
	}
	if (outcome.command != PlayerBotNavigationRuntimeCommand::Move &&
	    outcome.command != PlayerBotNavigationRuntimeCommand::Use) {
		schedule(navigationDecisionDelay(*player));
		return false;
	}

	if (!outcome.nextStep) {
		schedule(navigationDecisionDelay(*player));
		return false;
	}
	PlayerBotNavigationStep step = *outcome.nextStep;
	std::optional<PlayerBotNavigationStep> resolvedStep = step;
	if (step.topologyPortal || step.action == PlayerBotNavigationAction::UseShovel) {
		resolvedStep = resolveTopologyPortal(*player, step, navigationRuntime.activeBlockedPositions(now));
	}
	if (resolvedStep) {
		PlayerBotNavigationCostPolicy costPolicy = navigationCostPolicy(*player);
		if (risk) costPolicy.risk = *risk;
		const uint32_t exposureMs = resolvedStep->action == PlayerBotNavigationAction::Move ?
		    player->getStepDuration(resolvedStep->direction) : 1000;
		const auto transient = playerBotNavigationTransientRouteRisk(costPolicy, std::array{*resolvedStep},
		    [exposureMs](const PlayerBotNavigationStep&) { return exposureMs; });
		if (transient.transientRiskRejected) {
			travelSafety.deferUnsafe(currentPosition, transient.maximumHealthLossPerSecond, "step_threat",
			    [this](const char* event, const Position& pos, const std::string& fields) { emit(event, pos, fields); });
			navigationRuntime.deferPlan();
			schedule(blockedRouteRetryInterval);
			return false;
		}
		if (risk && playerBotNavigationRiskVerdict(*risk, PlayerBotNavigationDangerEvidence::Detailed,
		        costPolicy.dangerCost(resolvedStep->expectedPosition, exposureMs),
		        costPolicy.dangerAt(resolvedStep->expectedPosition)) == PlayerBotNavigationRiskVerdict::Rejected) {
			huntCoordinator.clearTransitMovementFallback();
			outcome.routeUnsafe = true;
			const auto rejection = navigationRuntime.rejectAcceptedPlan();
			outcome.routeUnavailable = true;
			outcome.fixedTargetRouteFailures = rejection.fixedTargetRouteFailures;
			outcome.fixedTargetRouteExhausted = rejection.fixedTargetRouteExhausted;
			outcome.command = rejection.command;
			if (navigationOutcome) *navigationOutcome = outcome;
			if (handleFixedTargetRouteExhausted(player, currentPosition, outcome, now, true)) return false;
			schedule(navigationDecisionDelay(*player));
			return false;
		}
	}
	if (resolvedStep && resolvedStep->action == PlayerBotNavigationAction::NpcTravel) {
		// Boarding needs the captain within 3 tiles. One that wandered since
		// planning is followed to its live tiles within the shared bound.
		const Npc* captain = g_game.getNpcByID(resolvedStep->npcId);
		if (captain && captain->getPosition().z == currentPosition.z &&
		    !Position::areInRange<3, 3, 0>(captain->getPosition(), currentPosition)) {
			if (progressionRuntime.session().active(PlayerBotProgressionProcedure::LearnSpell)) {
				// Trainer boarding never escapes its quoted, risk-validated sliced
				// route through the generic synchronous captain-follow fallback.
				++trainerJourneyRestarts;
				trainerJourneyNeedsRoute = true;
				trainerRouteSearch.reset();
				resetNavigation();
				schedule(routeSearchContinuationInterval);
				return false;
			}
			if (boardingApproachNpcId != resolvedStep->npcId) {
				boardingApproach.reset();
				boardingApproachNpcId = resolvedStep->npcId;
			}
			const char* reason = "provider_moved";
			if (boardingApproach.providerMoved() == PlayerBotApproachVerdict::Continue) {
				PlayerBotNavigationRoutePlan walk = planNavigationRoute(*player,
				    PlayerBotNavigationGoal::withinRange(captain->getPosition(), 1, 1),
				    navigationRuntime.activeBlockedPositions(now), playerBotNavigationMaximumExpandedNodes, true);
				if (walk.metrics.result == PlayerBotNavigationResult::Reached && !walk.steps.empty()) {
					navigationRuntime.prependSteps(walk.steps);
					emitApproachResult("npc_travel", "retry", reason, currentPosition, resolvedStep->npcId,
					                   walk.steps.back().expectedPosition);
					schedule(navigationDecisionDelay(*player));
					return false;
				}
				reason = "route_unavailable";
			}
			emitApproachResult("npc_travel", "failed", reason, currentPosition, resolvedStep->npcId);
		}
	}
	if (resolvedStep && resolvedStep->action == PlayerBotNavigationAction::Move) {
		// Planning ignores creatures. One tile lookup per move finds a creature on
		// the next tile; only then search for a sidestep around it.
		Tile* nextTile = g_game.map.getTile(resolvedStep->target);
		Creature* blocker = nextTile ? nextTile->getTopCreature() : nullptr;
		if (blocker && blocker != player) {
			if (const auto via = sidestepBlockedMove(*player, currentPosition, *resolvedStep)) {
				telemetry.emit("navigation_progress", currentPosition,
				     "\"result\":\"sidestep\",\"blocked_target\":{\"x\":" + std::to_string(resolvedStep->target.x) +
				         ",\"y\":" + std::to_string(resolvedStep->target.y) + ",\"z\":" +
				         std::to_string(static_cast<uint16_t>(resolvedStep->target.z)) + "},\"via\":{\"x\":" +
				         std::to_string(via->target.x) + ",\"y\":" + std::to_string(via->target.y) + ",\"z\":" +
				         std::to_string(static_cast<uint16_t>(via->target.z)) + "}");
				step = *via;
				resolvedStep = *via;
				blocker = nullptr;
				localBlockerPolicy.observeProgress(goal.distance(currentPosition));
			} else if (resolvedStep->target == resolvedStep->expectedPosition &&
			           resolvedStep->target.z == currentPosition.z &&
			           turnRouter.scenarioStage() != ScenarioStage::LootCorpse) {
				const char* cause = blocker->getMonster() ? "monster" : blocker->getPlayer() ? "player" :
				                    blocker->getNpc() ? "npc" : "creature";
				lastStepFailure = {cause, blocker->getName()};
				if (const Player* other = blocker->getPlayer();
				    other && handlePassageBlocker(*player, currentPosition, *resolvedStep, *other, navigationOutcome)) {
					return false;
				}
				const bool hasFree = hasFreeWalkableNeighbor(*player, currentPosition);
				const bool hostileAttacker = blocker->getMonster() && blocker->getAttackedCreature() == player;
				const PlayerBotSupplyStock* exhausted = hostileAttacker ?
				    playerBotExhaustedSupply(supplyStocks(*player), supplyRecovery.active()) : nullptr;
				const bool throwingWeaponExhausted = exhausted && exhausted->rule.kind == PlayerBotSupplyKind::ThrowingWeapon;
				const bool hostilePushAllowed = hostileAttacker &&
				    (!hasFree || isWandManaExhausted(*player) || throwingWeaponExhausted);
				const PlayerBotNavigationStep* afterBlocker = navigationRuntime.followingStep();
				const std::optional<Position> nextStepPos = afterBlocker ?
				    std::optional<Position>(afterBlocker->expectedPosition) : std::nullopt;
				const std::optional<Position> pushDest = (!hostileAttacker || hostilePushAllowed) ?
				    selectPushDestination(*player, *blocker, currentPosition, nextStepPos) : std::nullopt;
				const bool passiveCannotAttack = !hostileAttacker &&
				    (!blocker->getMonster() || !blocker->isAttackable() ||
				     player->getZone() == ZONE_PROTECTION || blocker->getZone() == ZONE_PROTECTION);
				const auto pullBack = (hasFree && (hostileAttacker || (!pushDest && passiveCannotAttack)) &&
				                       allowRoutePlanning && huntCoordinator.inTransit()) ?
				    selectPullBackStep(*player, currentPosition, resolvedStep->target, risk) : std::nullopt;
				const PlayerBotLocalBlockerAction action = localBlockerPolicy.decide({
				    currentPosition, resolvedStep->target, hostileAttacker, hasFree, pullBack.has_value(),
				    goal.distance(currentPosition), pushDest.has_value(), passiveCannotAttack, hostilePushAllowed,
				});
				if (action == PlayerBotLocalBlockerAction::Yield) {
					telemetry.emit("navigation_progress", currentPosition,
					    "\"result\":\"yield\",\"blocked_target\":{\"x\":" + std::to_string(resolvedStep->target.x) +
					        ",\"y\":" + std::to_string(resolvedStep->target.y) + ",\"z\":" +
					        std::to_string(static_cast<uint16_t>(resolvedStep->target.z)) + "},\"cause\":" +
					        jsonString(cause) + ",\"blocker\":" + jsonString(blocker->getName()) + ",\"waits\":" +
					        std::to_string(localBlockerPolicy.currentYieldCount()));
					outcome.localCreatureWait = true;
					if (navigationOutcome) *navigationOutcome = outcome;
					schedule(navigationDecisionDelay(*player));
					return false;
				}
				if (action == PlayerBotLocalBlockerAction::Push && pushDest) {
					const uint32_t delay = std::max<uint32_t>(
					    MOVE_CREATURE_INTERVAL, player->canDoAction() ? 0 : player->getNextActionTime());
					g_game.playerRequestMoveCreature(playerId, blocker->getID(), *pushDest);
					telemetry.emit("navigation_progress", currentPosition,
					    "\"result\":\"push_blocker\",\"blocked_target\":{\"x\":" + std::to_string(resolvedStep->target.x) +
					        ",\"y\":" + std::to_string(resolvedStep->target.y) + ",\"z\":" +
					        std::to_string(static_cast<uint16_t>(resolvedStep->target.z)) + "},\"push_to\":{\"x\":" +
					        std::to_string(pushDest->x) + ",\"y\":" + std::to_string(pushDest->y) + ",\"z\":" +
					        std::to_string(static_cast<uint16_t>(pushDest->z)) + "},\"blocker\":" +
					        jsonString(blocker->getName()) + ",\"pushes\":" +
					        std::to_string(localBlockerPolicy.currentPushCount()));
					outcome.localCreatureWait = true;
					if (navigationOutcome) *navigationOutcome = outcome;
					schedule(delay + 100);
					return false;
				}
				if (action == PlayerBotLocalBlockerAction::PullBack && pullBack) {
					navigationRuntime.deferPlan();
					if (executeNavigationStep(player, *pullBack)) {
						telemetry.emit("navigation_progress", currentPosition,
						    "\"result\":\"pull_back\",\"blocked_target\":{\"x\":" + std::to_string(resolvedStep->target.x) +
						        ",\"y\":" + std::to_string(resolvedStep->target.y) + ",\"z\":" +
						        std::to_string(static_cast<uint16_t>(resolvedStep->target.z)) + "},\"via\":{\"x\":" +
						        std::to_string(pullBack->target.x) + ",\"y\":" + std::to_string(pullBack->target.y) +
						        ",\"z\":" + std::to_string(static_cast<uint16_t>(pullBack->target.z)) +
						        "},\"blocker\":" + jsonString(blocker->getName()));
						navigationRuntime.observeStep({*pullBack, PlayerBotNavigationStepResult::Dispatched,
						                               GameClock::now(), playerbot::creatureBlockSuppression});
						outcome.localCreatureWait = true;
						if (navigationOutcome) *navigationOutcome = outcome;
						schedule(navigationDecisionDelay(*player));
						return false;
					}
				}
				// Detour (after brief patience) or Breakout (boxed in): record transit
				// blockage without bumping into the creature or leaving a 10 s ghost wall.
				huntCoordinator.observeTransitMovementFailure(currentPosition, resolvedStep->target);
				if (action == PlayerBotLocalBlockerAction::Detour) {
					navigationRuntime.deferPlan();
					navigationRuntime.suppressPosition(resolvedStep->target, now + playerbot::creatureBlockSuppression);
				}
				outcome.localCreatureWait = true;
				if (navigationOutcome) *navigationOutcome = outcome;
				// Boxed in by players: the same crowd gives the same answer, so
				// back off instead of re-deciding every tick. Monster and NPC
				// breakouts keep their cadence; the hunt fallback counts them.
				schedule(action == PlayerBotLocalBlockerAction::Breakout && blocker->getPlayer() ?
				    traffic.throttle.next(playerBotTrafficSignature({playerBotTrafficKey(currentPosition), blocker->getID(),
				        playerBotTrafficKey(blocker->getPosition())}), navigationDecisionDelay(*player)) :
				    navigationDecisionDelay(*player));
				return false;
			}
		}
		if (!blocker || blocker == player) {
			huntCoordinator.observeViableTransitMovement();
			localBlockerPolicy.observeProgress(goal.distance(currentPosition));
		}
	}
	if (resolvedStep && !travelSafety.stepSafe(*player, *resolvedStep, navCombat, riskProfile)) {
		travelSafety.deferUnsafe(currentPosition, navigationCostPolicy(*player).dangerAt(resolvedStep->expectedPosition), "step_threat",
		    [this](const char* event, const Position& pos, const std::string& fields) { emit(event, pos, fields); });
		navigationRuntime.deferPlan();
		schedule(blockedRouteRetryInterval);
		return false;
	}
	if (!resolvedStep || !executeNavigationStep(player, *resolvedStep)) {
		if ((resolvedStep && resolvedStep->action == PlayerBotNavigationAction::Move) ||
		    step.action == PlayerBotNavigationAction::Move) {
			huntCoordinator.observeTransitMovementFailure(currentPosition, step.target);
		}
		navigationRuntime.observeStep({step, PlayerBotNavigationStepResult::Rejected,
		                               GameClock::now(), navigationBlockSuppression});
		telemetry.logActionFailure("navigate", "transition_unavailable", currentPosition);
		schedule(blockedRouteRetryInterval);
		return false;
	}

	step = *resolvedStep;
	if (step.action == PlayerBotNavigationAction::NpcTravel) boardingApproachNpcId = 0;
	navigationRuntime.observeStep({step, PlayerBotNavigationStepResult::Dispatched,
	                               GameClock::now(), navigationBlockSuppression});
	schedule(navigationDecisionDelay(*player));
	return false;
}

void PlayerBotController::navigate()
{
	pendingAsyncWalk = false;
	asyncWalkFallbackDelayMs = 0;
	auto decisionTimer = telemetry.recordDecision();
	if (g_game.getGameState() == GAME_STATE_SHUTDOWN) {
		return;
	}
	if (!turnRouter.running()) return;
	if (deathObserved) {
		stop("controlled_player_dead", lastPosition);
		return;
	}
	Player* player = g_game.getPlayerByID(playerId);
	if (!player) {
		stop("controlled_player_not_found", lastPosition);
		return;
	}
	if (!player->isPlayerBot()) {
		stop("controlled_player_ownership_lost", lastPosition);
		return;
	}
	if (player->isRemoved()) {
		telemetry.emit("lifecycle", lastPosition, "\"status\":\"removed\"");
		stop("controlled_player_removed", lastPosition);
		return;
	}
	if (player->isDead()) {
		// changeHealth queues executeDeath on the dispatcher. That authoritative
		// hook still has the killer and must own death telemetry and recovery.
		return;
	}

	const Position currentPosition = player->getPosition();
	lastPosition = currentPosition;
	const PlayerBotFixtureLocalRouteRecovery localRecovery = fixtureDriver.localRouteRecovery();
	if (localRecovery.enabled) {
		PlayerBotNavigationRuntimeOutcome outcome;
		if (processNavigation(player, currentPosition, localRecovery.destination, &outcome)) {
			emit("local_route_recovery", currentPosition,
			     "\"result\":\"reached\",\"suppressed_position\":{\"x\":" +
			         std::to_string(localRecovery.suppressedPosition.x) + ",\"y\":" +
			         std::to_string(localRecovery.suppressedPosition.y) + ",\"z\":" +
			         std::to_string(static_cast<uint16_t>(localRecovery.suppressedPosition.z)) + "}");
		}
		return;
	}
	const NavigationPreflightFixture preflightFixture = fixtureDriver.navigationPreflightFixture();
	if (preflightFixture != NavigationPreflightFixture::None) {
		huntTravelBudgetPhase = HuntTravelBudgetPhase::Supply;
		processNavigation(player, currentPosition, fixtureDriver.navigationPreflightGoal(), nullptr,
		                  playerBotNavigationMaximumExpandedNodes, false,
		                  preflightFixture == NavigationPreflightFixture::Risk ? &riskProfile : nullptr);
		return;
	}
	if (const PlayerBotFixtureInitialization initialization = fixtureDriver.delayedInitializationStatus(*player);
	    initialization != PlayerBotFixtureInitialization::NotPending) {
		if (initialization == PlayerBotFixtureInitialization::Cancelled) {
			return;
		}
		if (initialization == PlayerBotFixtureInitialization::Waiting) {
			schedule(navigationInterval);
			return;
		}
		emitFixtureEvents(fixtureDriver.runMagicTraining(*player), currentPosition);
		const bool useGoalSelector = !fixtureDriver.startInHunt() &&
		                             (departurePlanner.required(departureSnapshot(*player)) || fixtureDriver.startWithGoalSelection());
		if (useGoalSelector) {
			if (!selectTopLevelGoal(*player, currentPosition, "startup")) {
				return;
			}
		} else if (fixtureDriver.travelSafetyGoal() || fixtureDriver.passageScenario()) {
			progressionRuntime.enterHunt();
		} else if (fixtureDriver.startInHunt()) {
			progressionRuntime.enterHunt();
			startHunt(player, currentPosition, "focused_fixture");
		} else {
			beginService(player, currentPosition, "startup");
		}
		schedule(navigationInterval);
		return;
	}
	travelSafety.observe(*player);
	const auto safetyCombat = cachedCombatProfile(*player);
	PlayerBotTurnObservation safetyTurn;
	safetyTurn.travelSafetyRequired = travelSafety.required(*player, safetyCombat, riskProfile);
	if (turnRouter.route(safetyTurn) == PlayerBotTurnCommand::TravelSafety) {
		PlayerBotTravelSafetyHost host{
			riskProfile,
			navigationStepTimeout,
			blockedRouteRetryInterval,
			[this](const Player& p) {
				return cachedCombatProfile(p);
			},
			[this](const char* event, const Position& pos, const std::string& fields) { emit(event, pos, fields); },
			[this](uint32_t delayMs) { schedule(delayMs); },
			[this](Player* p, const PlayerBotNavigationStep& step) { return executeNavigationStep(p, step); },
			[this](Player& p, const Position& pos) { verifySpellCast(p, pos); },
			[this](Player* p, const Position& pos) {
				cancelHuntPlanning("travel_threat", pos);
				interruptTrainerRouteWork();
				if (huntCoordinator.hasDefensiveCombat()) finishDefensiveCombat(p, pos, "skipped", "travel_threat");
				if (huntCoordinator.traversalTarget()) finishTraversalCombat(p, pos, "travel_threat");
				resetNavigation();
			},
			[this](const Player& p) { return rangedAttackRange(p); },
			[this](Player* p, const Position& pos) {
				handleHealing(p, pos);
				return turnRouter.running() && !telemetry.terminalLogged();
			},
		};
		if (travelSafety.process(player, currentPosition, host)) return;
	}
	if (fixtureDriver.passageScenario()) {
		const auto step = fixtureDriver.passageStep(player->getName(), currentPosition, GameClock::now());
		if (step && (step->arrived || step->started)) {
			emit("passage_fixture", currentPosition, "\"reached\":" + std::to_string(step->reached) + ",\"goals\":" +
			     std::to_string(step->goals) + ",\"decisions\":" + std::to_string(telemetry.decisionCount()));
		}
		if (!step || processNavigation(player, currentPosition, PlayerBotNavigationGoal::exact(step->goal), nullptr,
		                               playerBotNavigationMaximumExpandedNodes, false, true))
			schedule(navigationInterval);
		return;
	}
	if (const auto goal = fixtureDriver.travelSafetyGoal()) {
		// Exact cross-floor goals take the topology itinerary, like hunt transit.
		if (processNavigation(player, currentPosition, PlayerBotNavigationGoal::exact(*goal), nullptr,
		                      playerBotNavigationMaximumExpandedNodes, false, fixtureDriver.travelSafetySameFloorOnly()))
			schedule(navigationInterval);
		return;
	}
	telemetry.maybeEmitSummary(currentPosition, telemetrySummary());
	recordActiveHuntCombat(*player);
	verifySpellCast(*player, currentPosition);
	if (huntCoordinator.huntActive() && turnRouter.cyclePhase() == CyclePhase::Hunt) {
		const auto now = GameClock::now();
		if (huntCoordinator.observeHuntDanger(player->getMaxHealth(), now, huntRegionCooldown)) {
			huntCoordinator.beginDangerRetreat();
			if (huntCoordinator.hasDefensiveCombat()) {
				finishDefensiveCombat(player, currentPosition, "skipped", "hunt_region_observed_danger");
			}
			beginService(player, currentPosition, "hunt_region_observed_danger");
			schedule(navigationInterval);
			return;
		}
	}
	const bool transit = PlayerBotTransitCombat::required(turnRouter.cyclePhase(), turnRouter.scenarioStage(),
	    huntRegionReached, progressionRuntime.session().active() != PlayerBotProgressionProcedure::None);
	const bool transitChanged = huntCoordinator.observeTransit(transit, progressionRuntime.decisionId(), turnRouter.cyclePhase());
	// Reconcile before healing and combat dispatch: a previous hunt target cannot
	// hold a new travel goal hostage, even when recovery consumes consecutive turns.
	if (transit && transitChanged) {
		if (huntCoordinator.hasDefensiveCombat()) {
			finishDefensiveCombat(player, currentPosition, "skipped", "transit_goal_changed");
		}
		if (huntCoordinator.traversalTarget()) {
			finishTraversalCombat(player, currentPosition, "transit_goal_changed");
		}
	}
	const bool accessingReward = progressionRuntime.session().active(PlayerBotProgressionProcedure::PickupReward) &&
	                             (progressionRuntime.reward().stage() == PlayerBotRewardStage::VerifyReward ||
	                              progressionRuntime.reward().stage() == PlayerBotRewardStage::EquipReward ||
	                              progressionRuntime.reward().stage() == PlayerBotRewardStage::VerifyEquipment);
	const bool verifyingDeparture = progressionRuntime.session().active(PlayerBotProgressionProcedure::OracleDeparture) &&
	                                progressionRuntime.departure().stage() == PlayerBotOracleDepartureStage::Verify;
	if (!accessingReward && !verifyingDeparture && handleHealing(player, currentPosition)) {
		schedule(blockedRouteRetryInterval);
		return;
	}
	// Gate inside the turn: schedule() keeps the earliest deadline, so any caller
	// can wake the bot early. A waiting bot only survives and approaches its depot.
	if (adversityWait.active()) {
		processAdversityWait(player, currentPosition);
		return;
	}
	const bool waitingForRecovery = PlayerBotGoalPlanner::shouldContinueRecovery(
	    progressionRuntime.activeGoal(), survivalRuntime.needsHealing(survivalSnapshot(*player)));
	if (!huntCoordinator.retreatingFromDanger() && !accessingReward && !progressionRuntime.session().active(PlayerBotProgressionProcedure::OracleDeparture) &&
	    departurePlanner.required(departureSnapshot(*player)) && !waitingForRecovery) {
		if (selectTopLevelGoal(*player, currentPosition, "level_eight_interrupt")) {
			schedule(SCHEDULER_MINTICKS);
		}
		return;
	}
	if (!accessingReward && !verifyingDeparture && handleFood(player, currentPosition)) {
		schedule(blockedRouteRetryInterval);
		return;
	}
	processTraversal(player, currentPosition);
}

} // namespace playerbot
