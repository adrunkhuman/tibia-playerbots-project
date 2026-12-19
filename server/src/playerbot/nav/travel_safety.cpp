#include "otpch.h"

#include "playerbot/nav/travel_safety_coordinator.h"

#include "configmanager.h"
#include "game.h"
#include "gameclock.h"
#include "monster.h"
#include "monsters.h"
#include "player.h"
#include "playerbot/core/manager.h"
#include "playerbot/hunt/region_adapter.h"
#include "playerbot/hunt/trip_timing.h"
#include "playerbot/nav/danger_sample_key.h"
#include "playerbot/nav/raid_hazards.h"
#include "playerbot/nav/topology.h"

extern ConfigManager g_config;
extern Game g_game;
extern Monsters g_monsters;

namespace playerbot {

namespace {
	constexpr auto observationInterval = std::chrono::milliseconds(250);
	constexpr auto logInterval = std::chrono::seconds(5);
	// Bounded escape from an exposure plateau, such as a uniform raid footprint.
	constexpr int escapeRadius = 16;
	constexpr size_t escapeGoals = 64;
	constexpr uint64_t escapeNodeBudget = 4096;
	constexpr auto escapePlanInterval = std::chrono::seconds(2);
	constexpr double withdrawalReleaseFraction = 0.35;

	uint32_t distance(Position a, Position b)
	{
		return a.z == b.z ? std::max(Position::getDistanceX(a, b), Position::getDistanceY(a, b)) : UINT32_MAX;
	}

	bool visible(const Player& player, Position position)
	{
		return position.z == player.getPosition().z && player.canSee(position) &&
		       g_game.isSightClear(player.getPosition(), position, true);
	}

	bool engageableAttacker(const Player& player, Creature* creature, uint8_t attackRange)
	{
		if (!creature || !creature->getMonster() || creature->isRemoved() || creature->isDead() ||
		    creature->getAttackedCreature() != &player || !player.canSeeCreature(creature)) {
			return false;
		}
		const Position& origin = player.getPosition();
		const Position& targetPos = creature->getPosition();
		if (origin.z != targetPos.z) return false;
		const uint32_t range = std::max<uint8_t>(1, attackRange);
		const uint32_t dist = distance(origin, targetPos);
		if (dist > range) return false;
		return dist <= 1 || g_game.isSightClear(origin, targetPos, false);
	}
}

void PlayerBotTravelSafetyCoordinator::observe(Player& player)
{
	const auto now = GameClock::now();
	const auto raidRevision = PlayerBotRaidHazards::instance().revision();
	const Position origin = player.getPosition();
	if (origin == observedPosition && raidRevision == observedRaidRevision &&
	    now - observedAt < observationInterval) return;
	observedAt = now;
	observedPosition = origin;
	observedRaidRevision = raidRevision;
	memory.expire(now);

	SpectatorVec spectators;
	g_game.map.getSpectators(spectators, origin);
	std::vector<Creature*> hostiles;
	for (Creature* creature : spectators) {
		const Monster* monster = creature->getMonster();
		if (!monster || creature->isRemoved() || !player.canSeeCreature(creature) ||
		    !visible(player, creature->getPosition()) || creature->isDead() || creature->getMaster() || !monster->isHostile()) continue;
		hostiles.push_back(creature);
	}
	// Keep nearest threats if a viewport is unusually crowded. Work/storage do
	// not grow with the world's total creature population.
	std::sort(hostiles.begin(), hostiles.end(), [&](const auto* a, const auto* b) {
		return std::make_pair(distance(origin, a->getPosition()), a->getID()) <
		       std::make_pair(distance(origin, b->getPosition()), b->getID());
	});
	for (const auto& old : memory.threats(now)) {
		if (visible(player, old.position) && std::none_of(hostiles.begin(), hostiles.end(), [&](const auto* creature) {
			return creature->getPosition() == old.position;
		})) memory.observeEmpty(old.position, now);
	}
	for (size_t i = 0; i < std::min(hostiles.size(), PlayerBotTravelSafetyMemory::MaxThreats); ++i) {
		const auto* creature = hostiles[i];
		memory.observeThreat(creature->getID(), creature->getPosition(), creature->getName(), now);
	}

	const auto hazards = PlayerBotRaidHazards::instance().snapshot();
	constexpr int margin = PlayerBotTravelDangerField::RaidFootprintMargin;
	const bool warningNearby = std::any_of(hazards->begin(), hazards->end(), [&](const auto& hazard) {
		return origin.z >= hazard.from.z && origin.z <= hazard.to.z &&
		       int(origin.x) + Map::maxClientViewportX + 1 >= int(hazard.from.x) - margin &&
		       int(origin.x) - Map::maxClientViewportX - 1 <= int(hazard.to.x) + margin &&
		       int(origin.y) + Map::maxClientViewportY + 1 >= int(hazard.from.y) - margin &&
		       int(origin.y) - Map::maxClientViewportY - 1 <= int(hazard.to.y) + margin;
	});
	if (!warningNearby) return;
	// Only an actual visible tile can contradict an innate warning. There is
	// no inspection of hidden occupancy, raid placement success, or removals.
	for (int dx = -Map::maxClientViewportX; dx <= Map::maxClientViewportX; ++dx) {
		for (int dy = -Map::maxClientViewportY; dy <= Map::maxClientViewportY; ++dy) {
			const int x = int(origin.x) + dx, y = int(origin.y) + dy;
			if (x < 0 || x > UINT16_MAX || y < 0 || y > UINT16_MAX) continue;
			const Position position(x, y, origin.z);
			if (!visible(player, position) || !g_game.map.getTile(position)) continue;
			bool covered = false, pending = false;
			for (const auto& hazard : *hazards) {
				if (int(position.x) < int(hazard.from.x) - margin || int(position.x) > int(hazard.to.x) + margin ||
				    int(position.y) < int(hazard.from.y) - margin || int(position.y) > int(hazard.to.y) + margin ||
				    position.z < hazard.from.z || position.z > hazard.to.z) continue;
				covered = true;
				pending = pending || hazard.pending;
			}
			// Clearance outside a warning changes no danger estimate. Do not
			// invalidate route frontiers merely because another tile enters view.
			if (!covered || pending) continue;
			if (std::any_of(hostiles.begin(), hostiles.end(), [&](const auto* creature) {
				return creature->getPosition() == position;
			})) continue;
			memory.observeClear(position, raidRevision, now);
		}
	}
}

std::string PlayerBotTravelSafetyCoordinator::safetyIdentity() const
{
	const auto now = GameClock::now();
	memory.expire(now);
	const uint64_t raid = PlayerBotRaidHazards::instance().revision();
	if (raid == 0 && memory.threats(now).empty()) return {};
	return std::to_string(playerGuid) + ":" + std::to_string(raid) + ":" + std::to_string(memory.revision());
}

std::string PlayerBotTravelSafetyCoordinator::planningIdentity() const
{
	return playerBotTravelPlanningIdentity(playerGuid, PlayerBotRaidHazards::instance().revision());
}

PlayerBotTravelRouteExposure PlayerBotTravelSafetyCoordinator::routeExposure(const Player& player, const Position& source,
    const PlayerBotNavigationRoutePlan& route, const PlayerBotNavigationCostPolicy& policy)
{
	Position current = source;
	PlayerBotTravelRouteExposure exposure;
	exposure.retain(route.steps, policy, [&](const PlayerBotNavigationStep& step) -> uint32_t {
		const Tile* tile = g_game.map.getTile(step.expectedPosition);
		const Item* ground = tile ? tile->getGround() : nullptr;
		const uint32_t movement = playerBotHuntStepMilliseconds(ground ? Item::items[ground->getID()].speed : 150,
		    static_cast<const Creature&>(player).getStepSpeed(), (step.direction & DIRECTION_DIAGONAL_MASK) != 0,
		    current.z != step.expectedPosition.z);
		current = step.expectedPosition;
		if (step.action == PlayerBotNavigationAction::NpcTravel) return 1000;
		if (step.action == PlayerBotNavigationAction::Move) return movement;
		const bool tool = step.action == PlayerBotNavigationAction::UseRope || step.action == PlayerBotNavigationAction::UseShovel;
		return playerBotHuntActionMilliseconds(movement, std::max<int32_t>(0, g_config.getNumber(tool ?
		    ConfigManager::EX_ACTIONS_DELAY_INTERVAL : ConfigManager::ACTIONS_DELAY_INTERVAL)));
	}, route.metrics.dangerCost, route.metrics.maximumHealthLossPerSecond);
	return exposure;
}

std::shared_ptr<const PlayerBotTravelDangerField> PlayerBotTravelSafetyCoordinator::dangerField(
    const PlayerBotCombatProfile& combat) const
{
	const auto identity = safetyIdentity();
	if (identity != fieldIdentity) {
		fields.clear();
		fieldIdentity = identity;
	}
	const auto key = PlayerBotDangerSampleKey(0, {}, combat).combat;
	if (const auto found = fields.find(key); found != fields.end()) return found->second;
	const auto now = GameClock::now();
	const auto threats = memory.threats(now);
	const auto hazards = PlayerBotRaidHazards::instance().snapshot();
	std::map<std::string, double> species;
	auto danger = [&](const std::string& name) {
		if (const auto found = species.find(name); found != species.end()) return found->second;
		const MonsterType* type = g_monsters.getMonsterType(name, false);
		// An unknown scripted species is not evidence of zero damage. Known
		// harmless species, however, must not manufacture a raid danger.
		auto rates = PlayerBotHuntRegionAdapter::damageRates(combat, name);
		// This scalar overlay sums independent species/footprints. Do not grant
		// each one the same finite shield-block budget; use its unshielded bound.
		rates.shieldSavings = 0;
		const double value = !type ? 0.10 : !type->info.isHostile ? 0 :
		    rates.total() / std::max<int32_t>(combat.maximumHealth, 1);
		species.emplace(name, value);
		return value;
	};
	std::vector<PlayerBotTravelDangerField::Rectangle> rectangles;
	for (const auto& hazard : *hazards) {
		std::array<double, PlayerBotTravelDangerField::MaxLocalContributors> strongest{};
		for (const auto& monster : hazard.monsters) {
			for (uint32_t i = 0; i < std::min<uint32_t>(monster.count, strongest.size()); ++i) {
				double contribution = danger(monster.name);
				for (auto& value : strongest) if (contribution > value) std::swap(contribution, value);
			}
		}
		double total = 0;
		for (const double value : strongest) total += value;
		rectangles.push_back({hazard.from, hazard.to, total, PlayerBotTravelDangerField::RaidFootprintMargin});
	}
	std::vector<PlayerBotTravelDangerField::LocalThreat> local;
	for (const auto& threat : threats) local.push_back({threat.position, danger(threat.species)});
	auto field = std::make_shared<const PlayerBotTravelDangerField>(std::move(rectangles), std::move(local),
	    memory.clearPositions(PlayerBotRaidHazards::instance().revision(), now));
	if (fields.size() >= 4) fields.clear();
	fields.emplace(key, field);
	return field;
}

bool PlayerBotTravelSafetyCoordinator::required(const Player& player, const PlayerBotCombatProfile& combat,
    const PlayerBotNavigationRiskProfile& risk) const
{
	if (withdrawing || (deferred && GameClock::now() < retryAt)) return true;
	return !player.getTile()->hasFlag(TILESTATE_PROTECTIONZONE) &&
	       dangerField(combat)->dangerAt(player.getPosition()) > risk.maximumHealthLossPerSecond;
}

bool PlayerBotTravelSafetyCoordinator::stepSafe(const Player& player, const PlayerBotNavigationStep& step,
    const PlayerBotCombatProfile& combat, const PlayerBotNavigationRiskProfile& risk) const
{
	const Tile* tile = g_game.map.getTile(step.expectedPosition);
	if (tile && tile->hasFlag(TILESTATE_PROTECTIONZONE)) return true;
	return dangerField(combat)->dangerAt(step.expectedPosition) <= risk.maximumHealthLossPerSecond;
}

bool PlayerBotTravelSafetyCoordinator::refreshNavigationExposure(const Position& currentPosition,
    const PlayerBotCombatProfile& combat)
{
	const std::string currentSafety = safetyIdentity();
	const std::string currentEpoch = planningIdentity();
	if (navigationExposure && navigationExposurePosition != currentPosition) {
		navigationExposure->passed(currentPosition);
		navigationExposurePosition = currentPosition;
	}
	if (navigationEpoch == currentEpoch && navigationIdentity == currentSafety) return false;
	const bool mustDefer = navigationEpoch != currentEpoch || (navigationExposure &&
	    navigationExposure->refreshed(*dangerField(combat)).transientRiskRejected);
	if (mustDefer) navigationExposure.reset();
	navigationIdentity = currentSafety;
	navigationEpoch = currentEpoch;
	return mustDefer;
}

void PlayerBotTravelSafetyCoordinator::deferUnsafe(const Position& position, double danger, const char* reason,
    const EmitFn& emit)
{
	const auto now = GameClock::now();
	if (!deferred || now - loggedAt >= logInterval) {
		emit("travel_safety", position, "\"action\":\"defer\",\"reason\":" + playerbot::jsonString(reason) +
		    ",\"danger\":" + std::to_string(danger) + ",\"knowledge\":\"raid_and_observation\"" +
		    ",\"raid_revision\":" + std::to_string(PlayerBotRaidHazards::instance().revision()) +
		    ",\"observation_revision\":" + std::to_string(memory.revision()));
		loggedAt = now;
	}
	deferred = true;
	retryAt = now + playerBotTravelRetryBackoff(withdrawStreak);
}

void PlayerBotTravelSafetyCoordinator::resumeSafe(const Position& position, const EmitFn& emit)
{
	if (!deferred && !withdrawing) return;
	const auto now = GameClock::now();
	if (lastWithdrawEndedAt != GameClock::time_point{} &&
	    now - lastWithdrawEndedAt > PlayerBotTravelWithdrawStreakWindow) {
		withdrawStreak = 0;
	}
	emit("travel_safety", position, "\"action\":\"resume\",\"reason\":\"route_revalidated\",\"danger\":0");
	deferred = withdrawing = false;
	escapeRoute.clear();
}

void PlayerBotTravelSafetyCoordinator::approachFrontier(Player& player, const PlayerBotNavigationGoal& goal,
    const PlayerBotNavigationCostPolicy& cost, const DispatchStepFn& dispatch)
{
	// A remote warning can cut the only route even after a raid is cleared.
	// Approach only across currently visible, zero-exposure ordinary ground to
	// gain local evidence. Never interpret a retry timer as proof of clearance.
	if (player.getWalkDelay() > 0 || !player.canDoAction()) return;
	const Position origin = player.getPosition();
	if (cost.dangerAt(origin) != 0) return;
	const PlayerBotNavigator navigator;
	static constexpr Direction directions[] = {DIRECTION_NORTH, DIRECTION_EAST, DIRECTION_SOUTH, DIRECTION_WEST,
	    DIRECTION_NORTHEAST, DIRECTION_SOUTHEAST, DIRECTION_SOUTHWEST, DIRECTION_NORTHWEST};
	for (const auto direction : directions) {
		const Position target = getNextPosition(direction, origin);
		const Tile* tile = g_game.map.getTile(target);
		PlayerBotNavigationStep step;
		if (goal.distance(target) >= goal.distance(origin) || !visible(player, target) || !tile || tile->getTopCreature() ||
		    tile->hasFlag(TILESTATE_FLOORCHANGE | TILESTATE_TELEPORT) || cost.dangerAt(target) != 0 ||
		    !navigator.resolveMove(player, origin, direction, {}, step) || step.expectedPosition != target) continue;
		dispatch(&player, step);
		return;
	}
}

bool PlayerBotTravelSafetyCoordinator::process(Player* player, const Position& position,
    const PlayerBotTravelSafetyHost& host)
{
	const auto now = GameClock::now();
	// Safety turns bypass the ordinary spell-verification tail. Retire casts
	// here too, or the first heal would block every subsequent healing spell.
	host.verifySpellCast(*player, position);
	if (escapeExpected) {
		if (position == *escapeExpected || now - escapeStarted >= host.stepTimeout) {
			host.emit("travel_safety_step", position, "\"result\":" + playerbot::jsonString(position == *escapeExpected ? "completed" : "failed") +
			    ",\"from_x\":" + std::to_string(escapeFrom.x) + ",\"from_y\":" + std::to_string(escapeFrom.y));
			if (position != *escapeExpected) escapeRoute.clear();
			escapeExpected.reset();
		}
	}
	const auto combat = host.combatProfile(*player);
	const auto field = dangerField(combat);
	const double danger = player->getTile()->hasFlag(TILESTATE_PROTECTIONZONE) ? 0 : field->dangerAt(position);
	const bool unsafe = danger > host.riskProfile.maximumHealthLossPerSecond;
	if (!unsafe && (!withdrawing || danger <= host.riskProfile.maximumHealthLossPerSecond * withdrawalReleaseFraction)) {
		if (withdrawing) lastWithdrawEndedAt = now;
		withdrawing = false;
		escapeRoute.clear();
		if (now >= retryAt) return false;
		// The deferral consumes the turn, so the ordinary healing pass never runs.
		if (!host.handleHealingAndAlive(player, position)) return true;
		host.schedule(host.blockedRetryIntervalMs);
		return true;
	}
	if (!withdrawing) {
		// Explicit safety interruption, rather than an incidental navigation
		// reset. The current goal remains; its route must be revalidated later.
		host.onEnterWithdrawal(player, position);
		if (lastWithdrawEndedAt != GameClock::time_point{} &&
		    now - lastWithdrawEndedAt <= PlayerBotTravelWithdrawStreakWindow) {
			++withdrawStreak;
		} else {
			withdrawStreak = 1;
		}
		withdrawing = true;
	}
	const uint8_t attackRange = std::max<uint8_t>(1, host.rangedAttackRange(*player));
	// Drop hunt targets. An active attacker within weapon range keeps hitting
	// whether or not the bot hits back, so a cornered fight remains engaged.
	if (!engageableAttacker(*player, player->getAttackedCreature(), attackRange)) g_game.playerSetAttackedCreature(playerId, 0);
	// Unfollowing also clears the attack target in the engine.
	if (player->getFollowCreature()) g_game.playerFollowCreature(playerId, 0);
	g_game.playerStopAutoWalk(playerId);
	deferUnsafe(position, danger, "observed_threat", host.emit);
	// Defensive actions retain their normal costs and verification, but their
	// Wait result must not starve movement while the monster keeps attacking.
	if (!host.handleHealingAndAlive(player, position)) return true;
	if (player->getWalkDelay() > 0 || escapeExpected) {
		host.schedule(100);
		return true;
	}
	const PlayerBotNavigator navigator;
	static constexpr Direction directions[] = {DIRECTION_NORTH, DIRECTION_EAST, DIRECTION_SOUTH, DIRECTION_WEST,
	    DIRECTION_NORTHEAST, DIRECTION_SOUTHEAST, DIRECTION_SOUTHWEST, DIRECTION_NORTHWEST};
	std::vector<PlayerBotTravelWithdrawalCandidate> candidates;
	std::map<Position, PlayerBotNavigationStep> steps;
	const auto threats = memory.threats(now);
	auto separation = [&](const Position& candidate) {
		uint32_t nearest = UINT32_MAX;
		for (const auto& threat : threats) nearest = std::min(nearest, distance(candidate, threat.position));
		return nearest;
	};
	const uint32_t currentSeparation = separation(position);
	for (const auto direction : directions) {
		const Position target = getNextPosition(direction, position);
		const Tile* tile = g_game.map.getTile(target);
		PlayerBotNavigationStep step;
		if (!tile || tile->getTopCreature() || !visible(*player, target) ||
		    tile->hasFlag(TILESTATE_TELEPORT) ||
		    !navigator.resolveMove(*player, position, direction, {}, step)) continue;
		const bool floorChange = tile->hasFlag(TILESTATE_FLOORCHANGE);
		const Position destination = step.expectedPosition;
		if (!floorChange) {
			if (destination != target) continue;
		} else {
			const Tile* landing = g_game.map.getTile(destination);
			// Permit reversible floor changes (such as bridge ramps or stairs)
			// so bots can step off elevated choke points instead of cornering.
			if (!landing || destination.z == position.z || landing->hasFlag(TILESTATE_TELEPORT) ||
			    !PlayerBotTopology::instance().sameWalkComponent(position, destination)) continue;
		}
		const Tile* destinationTile = floorChange ? g_game.map.getTile(destination) : tile;
		const bool refuge = destinationTile && destinationTile->hasFlag(TILESTATE_PROTECTIONZONE) && !player->isPzLocked();
		// Do not escape a raid by stepping into a worse static spawn hazard.
		const double nextDanger = refuge ? 0 : std::max(field->dangerAt(destination), PlayerBotHuntRegionAdapter::travelDanger(combat, destination));
		if (floorChange && nextDanger > host.riskProfile.maximumHealthLossPerSecond) continue;
		// The full-damage band includes adjacent tiles. Permit one step out
		// of that plateau only if separation from every nearby threat improves.
		const double score = !floorChange && nextDanger == danger && separation(destination) > currentSeparation ? nextDanger - 1e-6 : nextDanger;
		if (steps.emplace(destination, step).second) {
			candidates.push_back({destination, score, refuge});
		}
	}
	if (const auto target = playerBotChooseTravelWithdrawal(danger, candidates)) {
		escapeDispatch = true;
		const bool dispatched = host.executeNavigationStep(player, steps.at(*target));
		escapeDispatch = false;
		escapeRoute.clear();
		if (dispatched) {
			escapeExpected = *target;
			escapeFrom = position;
			escapeStarted = now;
			host.emit("travel_safety", position, "\"action\":\"withdraw\",\"reason\":\"lower_exposure\",\"danger\":" +
			    std::to_string(danger) + ",\"next_danger\":" + std::to_string(field->dangerAt(*target)) +
			    ",\"x\":" + std::to_string(target->x) + ",\"y\":" + std::to_string(target->y));
		}
	} else {
		// No neighbour lowers exposure; every neighbour can tie inside a uniform
		// raid footprint. An armed bot fights back within weapon range. Fists
		// rarely beat a pursuer, so an unarmed bot (for example a Paladin out of
		// spears, #316) first walks a bounded same-floor route, weighted by the
		// same exposure, to the nearest low-danger tile or refuge.
		auto exposureAt = [&](const Position& tile) {
			return std::max(field->dangerAt(tile), PlayerBotHuntRegionAdapter::travelDanger(combat, tile));
		};
		auto escape = [&]() {
			if (escapeRoute.empty() && now >= escapePlanAt) {
				escapePlanAt = now + escapePlanInterval;
				const double releaseDanger = host.riskProfile.maximumHealthLossPerSecond * withdrawalReleaseFraction;
				std::vector<std::pair<uint32_t, Position>> goals;
				for (int dx = -escapeRadius; dx <= escapeRadius; ++dx) {
					for (int dy = -escapeRadius; dy <= escapeRadius; ++dy) {
						const int x = int(position.x) + dx, y = int(position.y) + dy;
						if ((dx == 0 && dy == 0) || x < 0 || x > UINT16_MAX || y < 0 || y > UINT16_MAX) continue;
						const Position tile(x, y, position.z);
						const Tile* mapTile = g_game.map.getTile(tile);
						if (!mapTile || mapTile->hasFlag(TILESTATE_TELEPORT | TILESTATE_FLOORCHANGE)) continue;
						const bool refuge = mapTile->hasFlag(TILESTATE_PROTECTIONZONE) && !player->isPzLocked();
						if (!refuge && exposureAt(tile) > releaseDanger) continue;
						goals.push_back({distance(position, tile), tile});
					}
				}
				const size_t kept = std::min(goals.size(), escapeGoals);
				std::partial_sort(goals.begin(), goals.begin() + kept, goals.end());
				std::vector<Position> targets;
				for (size_t i = 0; i < kept; ++i) targets.push_back(goals[i].second);
				PlayerBotNavigationCostPolicy policy;
				policy.risk = host.riskProfile;
				policy.expectedHealthLossPerSecond = exposureAt;
				std::deque<PlayerBotNavigationStep> route;
				uint64_t expandedNodes = 0;
				if (!targets.empty() && navigator.planFrom(*player, position, PlayerBotNavigationGoal::anyOf(std::move(targets)),
				        {}, route, expandedNodes, escapeNodeBudget, nullptr, &policy, nullptr, true) ==
				        PlayerBotNavigationResult::Reached && !route.empty()) {
					escapeRoute = std::move(route);
					const Position& destination = escapeRoute.back().expectedPosition;
					host.emit("travel_safety", position, "\"action\":\"escape\",\"reason\":\"no_lower_exposure\",\"danger\":" +
					    std::to_string(danger) + ",\"steps\":" + std::to_string(escapeRoute.size()) +
					    ",\"expanded_nodes\":" + std::to_string(expandedNodes) +
					    ",\"x\":" + std::to_string(destination.x) + ",\"y\":" + std::to_string(destination.y));
				}
			}
			if (escapeRoute.empty()) return false;
			const PlayerBotNavigationStep step = escapeRoute.front();
			escapeRoute.pop_front();
			escapeDispatch = true;
			const bool dispatched = host.executeNavigationStep(player, step);
			escapeDispatch = false;
			if (!dispatched) {
				escapeRoute.clear();
				return false;
			}
			escapeExpected = step.expectedPosition;
			escapeFrom = position;
			escapeStarted = now;
			return true;
		};
		const bool escaping = !player->getWeapon() && escape();
		if (!escaping && !engageableAttacker(*player, player->getAttackedCreature(), attackRange)) {
			SpectatorVec spectators;
			g_game.map.getSpectators(spectators, position);
			std::vector<PlayerBotTravelAttackerCandidate> attackerCandidates;
			std::map<uint32_t, Creature*> attackerCreatures;
			for (Creature* creature : spectators) {
				if (!engageableAttacker(*player, creature, attackRange)) continue;
				const uint32_t dist = distance(position, creature->getPosition());
				attackerCandidates.push_back({creature->getID(), dist, creature->getHealth(),
				                              dist <= 1 || g_game.isSightClear(position, creature->getPosition(), false)});
				attackerCreatures.emplace(creature->getID(), creature);
			}
			if (const auto chosenId = playerBotChooseCorneredTravelTarget(attackRange, attackerCandidates)) {
				escapeRoute.clear();
				Creature* chosen = attackerCreatures.at(*chosenId);
				g_game.playerSetFightModes(playerId, FIGHTMODE_ATTACK, false, false);
				g_game.playerSetAttackedCreature(playerId, chosen->getID());
				host.emit("travel_safety", position, "\"action\":\"fight\",\"reason\":\"no_lower_exposure\",\"danger\":" +
				    std::to_string(danger) + ",\"target_id\":" + std::to_string(chosen->getID()) +
				    ",\"target_name\":" + playerbot::jsonString(chosen->getName()));
			}
		}
	}
	// A trapped or faster-than-us pursuer may still kill the player. Never
	// manufacture a teleport, hidden route, or unbounded escape search.
	host.schedule(100);
	return true;
}

} // namespace playerbot
