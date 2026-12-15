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

#include "playerbot/nav/navigation_runtime.h"

namespace playerbot {

PlayerBotNavigationRuntimeOutcome PlayerBotNavigationRuntime::process(const PlayerBotNavigationRuntimeInput& input)
{
	PlayerBotNavigationRuntimeOutcome outcome;
	const bool sameFixedTarget = fixedTargetGoal && playerBotNavigationSameFixedObjective(*fixedTargetGoal, input.goal);
	outcome.fixedTargetChanged = fixedTargetGoal && !sameFixedTarget;
	outcome.positionalProgress = fixedTargetFailures.observePosition(
	    sameFixedTarget, input.goal.distance(input.currentPosition));
	fixedTargetGoal = input.goal;
	outcome.fixedTargetRouteFailures = fixedTargetFailures.count();
	outcome.fixedTargetRouteExhausted = fixedTargetFailures.exhausted();
	if (input.goal.reached(input.currentPosition)) {
		session.clear();
		outcome.destinationReached = true;
		outcome.command = PlayerBotNavigationRuntimeCommand::None;
		outcome.stepFailureCount = session.stepFailureCount();
		return outcome;
	}

	if (const auto oscillation = session.observeProgress(input.currentPosition, input.goal, input.timing.now,
	                                                     input.timing.oscillationSuppression)) {
		outcome.oscillation = oscillation;
		outcome.command = PlayerBotNavigationRuntimeCommand::Retry;
		outcome.stepFailureCount = session.stepFailureCount();
		return outcome;
	}

	const std::optional<Position> pendingMoveTarget = session.pendingMoveTarget();
	std::optional<PlayerBotNavigationStep> pendingMoveStep = session.pendingMoveStep();
	outcome.movementResult = session.observeMovement(input.currentPosition, input.actionPending, input.timing.now,
	                                                input.timing.stepTimeout, input.timing.blockSuppression);
	if (outcome.movementResult == PlayerBotPendingMovementResult::Mismatch ||
	    outcome.movementResult == PlayerBotPendingMovementResult::LandingOffset) {
		outcome.failedMovementTarget = pendingMoveTarget;
		outcome.failedMovementStep = std::move(pendingMoveStep);
	}
	if (outcome.movementResult == PlayerBotPendingMovementResult::Waiting) {
		outcome.command = PlayerBotNavigationRuntimeCommand::Retry;
		outcome.stepFailureCount = session.stepFailureCount();
		return outcome;
	}

	outcome.pendingWorldChange = session.takeWorldChange();
	if (outcome.pendingWorldChange) {
		outcome.command = PlayerBotNavigationRuntimeCommand::Retry;
		outcome.stepFailureCount = session.stepFailureCount();
		return outcome;
	}
	session.prepareGoal(input.goal);
	if (session.routeEmpty()) {
		outcome.blockedPositions = session.activeBlockedPositions(input.timing.now);
		outcome.routeRequest = {input.goal, outcome.blockedPositions, playerBotNavigationMaximumExpandedNodes};
		outcome.command = PlayerBotNavigationRuntimeCommand::Plan;
		outcome.stepFailureCount = session.stepFailureCount();
		return outcome;
	}

	dispatchNextStep(input.canDoAction, outcome);
	outcome.stepFailureCount = session.stepFailureCount();
	return outcome;
}

PlayerBotNavigationRuntimeOutcome PlayerBotNavigationRuntime::observePlan(PlayerBotNavigationPlanObservation observation)
{
	PlayerBotNavigationRuntimeOutcome outcome;
	outcome.plan = observation.plan.metrics;
	if (observation.plan.metrics.result != PlayerBotNavigationResult::Reached ||
	    (!observation.startsNavigation && observation.plan.steps.empty())) {
		outcome.routeUnavailable = true;
		outcome.routeUnsafe = observation.plan.metrics.result == PlayerBotNavigationResult::RiskRejected;
		session.activeBlockedPositions(observation.now);
		fixedTargetFailures.observePlan(false);
		outcome.fixedTargetRouteFailures = fixedTargetFailures.count();
		outcome.fixedTargetRouteExhausted = fixedTargetFailures.exhausted();
		outcome.command = outcome.fixedTargetRouteExhausted ? PlayerBotNavigationRuntimeCommand::Fail :
			PlayerBotNavigationRuntimeCommand::Retry;
		outcome.stepFailureCount = session.stepFailureCount();
		return outcome;
	}
	fixedTargetFailures.observePlan(true);
	// A planned route replaces existing work only after planning completed.
	// Only process() can clear fixed-goal failures after observing real progress.
	if (observation.startsNavigation) session.adopt(observation.goal, std::move(observation.plan.steps));
	else session.installRoute(observation.goal, std::move(observation.plan.steps));
	outcome.fixedTargetRouteFailures = fixedTargetFailures.count();
	outcome.fixedTargetRouteExhausted = fixedTargetFailures.exhausted();
	dispatchNextStep(observation.canDoAction, outcome);
	outcome.stepFailureCount = session.stepFailureCount();
	return outcome;
}

PlayerBotNavigationRuntimeOutcome PlayerBotNavigationRuntime::rejectAcceptedPlan()
{
	PlayerBotNavigationRuntimeOutcome outcome;
	session.clearRoute();
	fixedTargetFailures.observeRejectedAcceptedPlan();
	outcome.routeUnavailable = true;
	outcome.fixedTargetRouteFailures = fixedTargetFailures.count();
	outcome.fixedTargetRouteExhausted = fixedTargetFailures.exhausted();
	outcome.command = outcome.fixedTargetRouteExhausted ? PlayerBotNavigationRuntimeCommand::Fail :
		PlayerBotNavigationRuntimeCommand::Retry;
	outcome.stepFailureCount = session.stepFailureCount();
	return outcome;
}

PlayerBotNavigationRuntimeOutcome PlayerBotNavigationRuntime::observeStep(const PlayerBotNavigationStepObservation& observation)
{
	PlayerBotNavigationRuntimeOutcome outcome;
	if (observation.result == PlayerBotNavigationStepResult::Rejected) {
		if (observation.step.topologyPortal) {
			session.suppress(observation.step.target, observation.now + observation.suppression);
		}
		session.clearRoute();
	} else if (observation.step.action == PlayerBotNavigationAction::UseDoor || observation.step.action == PlayerBotNavigationAction::UseShovel) {
		session.beginWorldChange(observation.step);
	} else {
		session.beginMovement(observation.step, observation.now);
	}
	outcome.stepFailureCount = session.stepFailureCount();
	return outcome;
}

PlayerBotNavigationRuntimeOutcome PlayerBotNavigationRuntime::observeWorldChange(const PlayerBotNavigationWorldChangeObservation& observation)
{
	if (observation.unresolved) session.suppress(observation.step.target, observation.now + observation.suppression);
	PlayerBotNavigationRuntimeOutcome outcome;
	outcome.stepFailureCount = session.stepFailureCount();
	return outcome;
}

void PlayerBotNavigationRuntime::dispatchNextStep(bool canDoAction, PlayerBotNavigationRuntimeOutcome& outcome) const
{
	if (!canDoAction || session.routeEmpty()) {
		outcome.command = PlayerBotNavigationRuntimeCommand::Retry;
		return;
	}
	outcome.nextStep = session.nextStep();
	outcome.command = outcome.nextStep->action == PlayerBotNavigationAction::Move ?
		PlayerBotNavigationRuntimeCommand::Move : PlayerBotNavigationRuntimeCommand::Use;
}

} // namespace playerbot
