/**
 * The Forgotten Server - a free and open-source MMORPG server emulator
 * Copyright (C) 2019 Mark Samman <mark.samman@gmail.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 */

#ifndef FS_PLAYERBOTTESTPOLICY_H
#define FS_PLAYERBOTTESTPOLICY_H

#include <algorithm>
#include <cstdint>

namespace playerbot {
	// Gameplay fixtures are an integration-test boundary, not playerbot behavior.
	enum class DepotRestartCheckpoint : uint8_t {
		None,
		Approach,
		Locker,
		Chest,
		Deposit,
		Depart,
	};

	enum class DepotMoveFixture : uint8_t {
		Normal,
		Partial,
		Rejected,
	};

	enum class NavigationPreflightFixture : uint8_t {
		None,
		Fare,
		Risk,
	};

	// Synthetic one-tile passages for live multi-bot traffic checks (#364).
	enum class PassageFixture : uint8_t {
		None,
		Jam,    // One bot leaves a dead end while three queue to enter it.
		HeadOn, // Two bots meet in a corridor between two rooms.
	};

	struct PlayerBotTestPolicy {
		bool progressionEnabled;
		bool continuousGoalSelection;
		bool startInHunt;
		bool fixedFixtureRoute;
		bool depotFixture;
		DepotRestartCheckpoint depotRestartCheckpoint;
		DepotMoveFixture depotMoveFixture;
		bool forceFirstHuntCandidateUnreachable;
		bool forceSecondHuntCandidateNodeLimit;
		bool cancelHuntPlanningAtScoreBarrier;
		bool forceRepeatedNavigationStepFailures;
		bool forceCorpseNavigationFailures;
		bool forcePatrolRouteFailures;
		bool suppressSlottedLootSeller;
		bool equipmentPurchasesEnabled;
		bool equipmentPurchaseFixture;
		bool toolReplenishmentFixture;
		bool forceEquipmentPurchaseRejected;
		bool pauseAfterEquipmentStorageRejection;
		bool forceNpcApproachRouteFailures;
		bool adaptiveChallengeFixture;
		bool forceHuntScopeExhaustion;
		bool deferProgressionFixtureInitialization;
		bool spellCalibrationFixture;
		bool magicTrainingFixture;
		bool forceMagicTrainingVerificationFailure;
		bool carlinServiceRouteFixture;
		bool mutablePortalRouteFixture;
		bool depotRiskFallbackFixture;
		bool remoteHuntFixture;
		bool mainlandLoopFixture;
		bool localRouteRecoveryFixture;
		bool doorPassagesFixture;
		NavigationPreflightFixture navigationPreflightFixture;
		bool detailAllHuntCandidates; // Planning assertions inspect rejected candidates.
		bool rangedPositionDisabled; // Control run: ranged weapons fight like melee (#235).
		bool raidTravelFixture;
		bool bridgeRouteFixture; // Real-map Dwarven Bridge route diagnostic.
		PassageFixture passageFixture;
	};

	inline uint32_t playerBotFixtureHuntPlanningDuration(bool mainlandLoopFixture,
	                                                    uint32_t configuredDurationSeconds)
	{
		constexpr uint32_t mainlandPlanningDurationSeconds = 900;
		return mainlandLoopFixture ? std::max(configuredDurationSeconds, mainlandPlanningDurationSeconds) :
		                             configuredDurationSeconds;
	}

	const PlayerBotTestPolicy& playerBotTestPolicyFromEnvironment();

}

#endif
