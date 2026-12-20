function Assert-TransitReturnEvents {
    param([string]$Logs)

    if ($Logs -notmatch 'PLAYERBOT_GAMEPLAY_TEST TRANSIT_RETURN_START (\d+) (\d+) (\d+)') {
        throw "Transit return failed: missing crowd fixture."
    }
    $origin = "$($Matches[1]),$($Matches[2]),$($Matches[3])"
    if ($Logs -notmatch 'PLAYERBOT_GAMEPLAY_TEST TRANSIT_RETURN_STATE_PASS') {
        throw "Transit return failed: missing untouched-attacker arrival verification."
    }
    $moved = $false
    $returned = $false
    foreach ($event in @(ConvertFrom-PlayerbotLogs -Logs $Logs)) {
        if ($event.event -eq "target_changed" -and $null -ne $event.target_id) {
            throw "Transit return failed: optional combat selected on an available route."
        }
        if ($event.event -in @("death", "terminal") -or
            ($event.event -eq "lifecycle" -and $event.status -in @("dead", "removed", "recovery_abandoned"))) {
            throw "Transit return failed: bot terminated before arrival."
        }
        if (($event.event -eq "objective_transition" -and $event.to -eq "return_to_depot") -or
            ($event.event -eq "action_result" -and $event.action -eq "return" -and $event.result -eq "started")) {
            if ($event.reason -eq "hunt_region_observed_danger") {
                throw "Transit return failed: expected an ordinary return."
            }
            $returned = $true
        }
        if ($returned -and $null -ne $event.position -and
            "$($event.position.x),$($event.position.y),$($event.position.z)" -ne $origin) { $moved = $true }
        if ($event.event -eq "objective_transition" -and $event.to -eq "deposit_loot") {
            if (-not $returned -or -not $moved) { throw "Transit return failed: no ordinary return movement." }
            return
        }
    }
    throw "Transit return failed: no depot arrival."
}

function Assert-DangerRetreatEvents {
    param([string]$Logs)

    $active = $false
    $completed = 0
    $moved = $false
    $origin = ""
    $attempted = [System.Collections.Generic.HashSet[long]]::new()
    foreach ($event in @(ConvertFrom-PlayerbotLogs -Logs $Logs)) {
        if ($event.event -eq "objective_transition" -and $event.to -eq "return_to_depot" -and
            $event.reason -eq "hunt_region_observed_danger") {
            if (-not $active) {
                $attempted.Clear()
                $origin = "$($event.position.x),$($event.position.y),$($event.position.z)"
                $moved = $false
            }
            $active = $true
        }
        if (-not $active) { continue }
        if ($event.event -in @("death", "terminal") -or
            ($event.event -eq "lifecycle" -and $event.status -in @("dead", "removed", "recovery_abandoned"))) {
            throw "Danger retreat failed: death or terminal event before depot arrival."
        }
        if ($event.event -eq "target_changed" -and $null -ne $event.target_id) {
            if ($event.reason -ne "defensive_path_blocker" -or $event.route_critical -ne $true) {
                throw "Danger retreat failed: optional combat selected."
            }
            if (-not $attempted.Add([long]$event.target_id)) {
                throw "Danger retreat failed: blocker reacquired."
            }
        }
        if ($null -ne $event.position -and
            "$($event.position.x),$($event.position.y),$($event.position.z)" -ne $origin) {
            $moved = $true
        }
        if ($event.event -eq "objective_transition" -and $event.to -eq "deposit_loot") {
            if (-not $moved) { throw "Danger retreat failed: no movement before depot arrival." }
            $completed++
            $active = $false
        }
    }
    if ($active -or $completed -eq 0) {
        throw "Danger retreat failed: no complete danger return."
    }
}

function Assert-NavigationEvents {
    param([string]$Logs)

    $events = @(ConvertFrom-PlayerbotLogs -Logs $Logs)
    $waypoints = @($events | Where-Object {
        $_.event -eq "action_result" -and $_.action -eq "hunt_waypoint" -and $_.result -eq "reached"
    })
    $actual = @($waypoints[0..4] | ForEach-Object { "$($_.position.x),$($_.position.y),$($_.position.z)" })
    $forward = @("32084,32144,5", "32103,32124,8", "32117,32090,9", "32103,32124,8", "32084,32144,5")
    $reverse = @("32117,32090,9", "32103,32124,8", "32084,32144,5", "32103,32124,8", "32117,32090,9")
    if (($actual -join '|') -notin @(($forward -join '|'), ($reverse -join '|'))) {
        throw "Unexpected hunting waypoint sequence: $($actual -join ' -> ')"
    }
    $terminal = @($events | Where-Object { $_.event -eq "terminal" })
    $blockedRecovery = @($events | Where-Object {
        ($_.event -eq "action_result" -and $_.action -eq "navigate" -and
         $_.result -eq "failed" -and $_.reason -eq "step_result_mismatch") -or
        ($_.event -eq "navigation_progress" -and $_.result -in @("sidestep", "yield", "push_blocker", "pull_back"))
    })
    if ($blockedRecovery.Count -lt 1) {
        throw "The full navigation test did not exercise temporary blockage recovery."
    }
    if ($terminal.Count -ne 0) {
        throw "The playerbot emitted a terminal event during full navigation."
    }
}

function Assert-NavigationRecoveryEvents {
	param([string]$Logs)

	$events = @(ConvertFrom-PlayerbotLogs -Logs $Logs)
	$mismatches = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "navigate" -and
		$_.result -eq "failed" -and $_.reason -eq "step_result_mismatch"
	})
	$recovery = @($events | Where-Object {
		$_.event -eq "hunt_region_patrol" -and $_.result -eq "skipped" -and
		$_.reason -eq "repeated_step_failure" -and $_.step_failures -eq 3 -and $_.region_id -eq $null
	})
	$waypoints = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "hunt_waypoint" -and $_.result -eq "reached"
	})
	$terminal = @($events | Where-Object { $_.event -eq "terminal" })
	$firstWaypoint = if ($waypoints.Count -gt 0) {
		"$($waypoints[0].position.x),$($waypoints[0].position.y),$($waypoints[0].position.z)"
	} else { "" }
	if ($mismatches.Count -lt 1 -or $recovery.Count -ne 1 -or $firstWaypoint -ne "32103,32124,8" -or
		$terminal.Count -ne 0) {
		throw "Repeated route execution recovery failed. mismatches=$($mismatches.Count), recovery=$($recovery.Count), firstWaypoint=$firstWaypoint, terminal=$($terminal.Count)."
	}
}

function Assert-NavigationPreflightRejectionEvents {
	param([string]$Logs, [string]$Reason)

	$events = @(ConvertFrom-PlayerbotLogs -Logs $Logs)
	$rejections = @($events | Where-Object {
		$_.event -eq "navigation_progress" -and $_.result -eq "skipped" -and $_.reason -eq $Reason
	})
	$counts = @($rejections | ForEach-Object { [int]$_.fixed_target_route_failures })
	$expected = @(1..20)
	$terminal = @($events | Where-Object {
		$_.event -eq "terminal" -and $_.reason -eq "navigation_route_unavailable"
	})
	$plans = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "plan" -and $_.result -eq "success"
	})
	$terminalSequence = if ($terminal.Count -eq 1) { [long]$terminal[0].sequence } else { [long]::MaxValue }
	$postTerminal = @($events | Where-Object { [long]$_.sequence -gt $terminalSequence })
	if ($rejections.Count -ne 20 -or ($counts -join ",") -ne ($expected -join ",") -or
		$terminal.Count -ne 1 -or $postTerminal.Count -ne 0 -or $plans.Count -ne 0) {
		throw "Navigation $Reason preflight rejection was not bounded. rejections=$($rejections.Count), counts=$($counts -join ','), terminal=$($terminal.Count), post_terminal=$($postTerminal.Count), executed_plans=$($plans.Count)."
	}
}

function Assert-DoorPassageEvents {
	param([string]$Logs)

	$events = @(ConvertFrom-PlayerbotLogs -Logs $Logs | Where-Object { $_.event -eq "door_passages_contract" })
	if ($events.Count -ne 1) {
		throw "Door passage fixture emitted $($events.Count) contract events."
	}
	$event = $events[0]
	foreach ($field in @("reloaded", "ordinary_descriptor", "window_rejected", "unregistered_aid_fallback",
		"ordinary_aid_denied", "uid_precedence", "level_denied", "house_denied", "static_aid_denied", "navigator_used_door",
		"movable_height_excluded", "fixed_height_door_alternatives", "fixed_height_teleport_alternative",
		"coarse_danger_reuse", "coarse_danger_rejection", "coarse_danger_dependencies")) {
		if ($event.$field -ne $true) {
			throw "Door passage fixture failed $field."
		}
	}
	$stableEvents = @(ConvertFrom-PlayerbotLogs -Logs $Logs | Where-Object { $_.event -eq "stable_approaches_contract" })
	if ($stableEvents.Count -ne 1) {
		throw "Stable approach fixture emitted $($stableEvents.Count) contract events."
	}
	foreach ($field in @("selection", "revalidation", "floor_change_rejected", "occupied_eligible",
		"blocked_rejected", "teleport_traversal")) {
		if ($stableEvents[0].$field -ne $true) {
			throw "Stable approach fixture failed $field."
		}
	}
	$decayEvents = @(ConvertFrom-PlayerbotLogs -Logs $Logs | Where-Object { $_.event -eq "corpse_decay_route_contract" })
	if ($decayEvents.Count -ne 1) {
		throw "Corpse decay route fixture emitted $($decayEvents.Count) contract events."
	}
	foreach ($field in @("troll", "spider", "rat", "poison_spider", "blocker_invalidated")) {
		if ($decayEvents[0].$field -ne $true) {
			throw "Corpse decay route fixture failed $field."
		}
	}
	$conditionEvents = @(ConvertFrom-PlayerbotLogs -Logs $Logs | Where-Object { $_.event -eq "condition_damage_contract" })
	if ($conditionEvents.Count -ne 1) {
		throw "Condition damage fixture emitted $($conditionEvents.Count) contract events."
	}
	$condition = $conditionEvents[0]
	foreach ($field in @("loaded", "same_key_merged", "delayed_no_damage", "cleaned")) {
		if ($condition.$field -ne $true) {
			throw "Condition damage fixture failed $field."
		}
	}
	$expected = @{ type = 1; id = 0; sub_id = 0; total = 30; start = 0; tick_ms = 4000;
		condition_dps = 0.5; strongest_tick = 2; applications = 4; engine_total = 30;
		modeled_condition_keys = 1; modeled_direct_dps = 20; modeled_condition_dps = 0.5 }
	foreach ($field in $expected.Keys) {
		if ($null -eq $condition.$field -or $condition.$field -ne $expected[$field]) {
			throw "Condition damage fixture failed $field."
		}
	}
	$physical = @(ConvertFrom-PlayerbotLogs -Logs $Logs | Where-Object { $_.event -eq 'physical_forecast_contract' })
	if ($physical.Count -ne 1 -or $physical[0].profiles -ne 4 -or $physical[0].checked_fights -ne 12) {
		throw 'Physical forecast fixture did not check level-8/21 Knight and Paladin profiles.'
	}
	foreach ($field in @('loaded_physical_flags', 'incoming_matches', 'outgoing_matches', 'shared_shield_contention')) {
		if ($physical[0].$field -ne $true) { throw "Physical forecast fixture failed $field." }
	}
}

function Assert-SvargrondLocalRouteRecoveryEvents {
	param([string]$Logs)

	$events = @(ConvertFrom-PlayerbotLogs -Logs $Logs)
	$recovered = @($events | Where-Object {
		$_.event -eq "local_route_recovery" -and $_.result -eq "reached" -and
		$_.position.x -eq 32232 -and $_.position.y -eq 31076 -and $_.position.z -eq 6
	})
	$paidFallback = @($events | Where-Object {
		$_.event -eq "navigation_progress" -and $_.reason -eq "fare_breaks_restock_reserve"
	})
	$paidPlans = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "plan" -and $_.result -eq "success" -and
		$_.destination.x -eq 32232 -and $_.destination.y -eq 31076 -and $_.destination.z -eq 6 -and $_.fare -gt 0
	})
	$npcTravel = @($events | Where-Object { $_.event -eq "npc_travel" -and $_.result -eq "success" })
	$terminal = @($events | Where-Object { $_.event -eq "terminal" })
	if ($recovered.Count -ne 1 -or $paidFallback.Count -ne 0 -or $paidPlans.Count -ne 0 -or
		$npcTravel.Count -ne 0 -or $terminal.Count -ne 0) {
		throw "Svargrond local route recovery failed. reached=$($recovered.Count), paidFallback=$($paidFallback.Count), paidPlans=$($paidPlans.Count), npcTravel=$($npcTravel.Count), terminal=$($terminal.Count)."
	}
}

function Assert-CarlinServiceRouteEvents {
	param([string]$Logs)

	$events = @(ConvertFrom-PlayerbotLogs -Logs $Logs)
	$reached = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "hunt_waypoint" -and $_.result -eq "reached" -and
		$_.position.x -eq 32338 -and $_.position.y -eq 31791 -and $_.position.z -eq 7
	})
	$terminal = @($events | Where-Object { $_.event -eq "terminal" })
	if ($reached.Count -ne 1 -or $terminal.Count -ne 0) {
		throw "Carlin service route failed. reached=$($reached.Count), terminal=$($terminal.Count)."
	}
}

function Assert-PassiveBlockerEvents {
	param([string]$Logs)

	if ($Logs -notmatch 'PLAYERBOT_GAMEPLAY_TEST PASSIVE_BLOCKER_START \d+') {
		throw "Passive blocker failed: missing doorway fixture marker."
	}
	$events = @(ConvertFrom-PlayerbotLogs -Logs $Logs)
	$pushes = @($events | Where-Object {
		$_.event -eq "navigation_progress" -and $_.result -eq "push_blocker" -and $_.blocker -eq "Cat" -and
		$_.blocked_target.x -eq 32338 -and $_.blocked_target.y -eq 31798 -and $_.blocked_target.z -eq 7
	})
	$reached = @($events | Where-Object {
		$_.event -eq "objective_transition" -and $_.to -eq "deposit_loot"
	})
	$terminal = @($events | Where-Object {
		$_.event -in @("death", "terminal") -or
		($_.event -eq "lifecycle" -and $_.status -in @("dead", "removed", "recovery_abandoned"))
	})
	if ($pushes.Count -lt 1 -or $reached.Count -ne 1 -or $terminal.Count -ne 0) {
		throw "Passive blocker failed. pushes=$($pushes.Count), reached=$($reached.Count), terminal=$($terminal.Count)."
	}
}

function Get-MonsterBlockerId {
	param([string]$Logs, [string]$Mode)

	if ($Logs -notmatch "PLAYERBOT_GAMEPLAY_TEST MONSTER_BLOCKER_START (\d+) $Mode") {
		throw "Monster blocker failed: missing $Mode fixture marker."
	}
	return [long]$Matches[1]
}

function Assert-MonsterBlockerTerminalFree {
	param($Events)

	$terminal = @($Events | Where-Object {
		$_.event -in @("death", "terminal") -or
		($_.event -eq "lifecycle" -and $_.status -in @("dead", "removed", "recovery_abandoned"))
	})
	if ($terminal.Count -ne 0) { throw "Monster blocker failed: bot terminated." }
}

# #377: the bot fights a stationary neck blocker it would otherwise wait behind.
function Assert-MonsterBlockerEvents {
	param([string]$Logs)

	$blockerId = Get-MonsterBlockerId -Logs $Logs -Mode "monster_blocker"
	$events = @(ConvertFrom-PlayerbotLogs -Logs $Logs)
	Assert-MonsterBlockerTerminalFree $events
	$engaged = @($events | Where-Object {
		$_.event -eq "target_changed" -and $_.target_id -eq $blockerId -and
		$_.reason -eq "defensive_path_blocker" -and $_.route_critical -eq $true
	})
	$defeated = @($events | Where-Object {
		$_.event -eq "target_changed" -and $_.previous_target_id -eq $blockerId -and $_.reason -eq "target_defeated"
	})
	$reached = @($events | Where-Object { $_.event -eq "objective_transition" -and $_.to -eq "deposit_loot" })
	if ($engaged.Count -lt 1 -or $defeated.Count -ne 1 -or $reached.Count -ne 1 -or
		$defeated[0].sequence -gt $reached[0].sequence) {
		throw "Monster blocker failed. engaged=$($engaged.Count), defeated=$($defeated.Count), reached=$($reached.Count)."
	}
}

# #377: a blocker that cannot be fought ends in a bounded depot rest.
function Assert-UnclearableMonsterBlockerEvents {
	param([string]$Logs)

	$blockerId = Get-MonsterBlockerId -Logs $Logs -Mode "monster_blocker_unclearable"
	$events = @(ConvertFrom-PlayerbotLogs -Logs $Logs)
	Assert-MonsterBlockerTerminalFree $events
	if (@($events | Where-Object { $_.event -eq "target_changed" -and $_.target_id -eq $blockerId }).Count -ne 0) {
		throw "Monster blocker failed: targeted an unattackable blocker."
	}
	$rest = @($events | Where-Object { $_.event -eq "adversity_wait" -and $_.phase -eq "started" })
	$exhausted = @($events | Where-Object {
		$_.event -eq "approach_result" -and $_.caller -eq "depot" -and $_.result -eq "failed" -and $_.reason -eq "route_blocked"
	})
	if ($rest.Count -ne 1 -or $rest[0].reason -ne "depot_route_blocked" -or $exhausted.Count -lt 1) {
		throw "Monster blocker failed. rest=$($rest.Count) reason=$($rest[0].reason), exhausted=$($exhausted.Count)."
	}
}

function Assert-MutablePortalRouteEvents {
	param([string]$Logs)

	$events = @(ConvertFrom-PlayerbotLogs -Logs $Logs)
	$contract = @($events | Where-Object {
		$_.event -eq "shovel_passages_contract" -and $_.item_closed_lookup -eq $true -and
		$_.closed_requires_shovel -eq $true -and
		$_.closed_resolves_use -eq $_.shovel_available -and
		$_.item_open_lookup -eq $true -and $_.open_without_shovel -eq $true -and
		$_.closed_walk_represented -eq $true -and $_.closed_walk_executable -eq $true -and
		$_.normal_open_semantic -eq $true -and $_.open_resolves_move -eq $true -and
		$_.blocked_rejected -eq $true -and $_.invalid_rejected -eq $true
	})
	$reached = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "hunt_waypoint" -and $_.result -eq "reached" -and
		$_.position.x -eq 32181 -and $_.position.y -eq 31794 -and $_.position.z -eq 8
	})
	$transitionFailures = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "navigate" -and
		$_.result -eq "failed" -and
		($_.reason -eq "transition_unavailable" -or $_.reason -eq "transition_state_unchanged")
	})
	$routeFailures = @($events | Where-Object {
		$_.event -eq "navigation_progress" -and $_.result -eq "failed" -and $_.reason -eq "route_unavailable"
	})
	$terminal = @($events | Where-Object { $_.event -eq "terminal" })
	if ($contract.Count -ne 1 -or $reached.Count -ne 1 -or $transitionFailures.Count -ne 0 -or
		$routeFailures.Count -ne 0 -or $terminal.Count -ne 0) {
		throw "Mutable portal route failed. contract=$($contract.Count), reached=$($reached.Count), transitionFailures=$($transitionFailures.Count), routeFailures=$($routeFailures.Count), terminal=$($terminal.Count)."
	}
}

function Assert-PatrolRecoveryEvents {
	param([string]$Logs)

	$events = @(ConvertFrom-PlayerbotLogs -Logs $Logs)
	$routeFailures = @($events | Where-Object {
		$_.event -eq "navigation_progress" -and $_.result -eq "failed" -and
		$_.reason -eq "route_unavailable"
	})
	$skipped = @($events | Where-Object {
		$_.event -eq "hunt_region_patrol" -and $_.result -eq "skipped" -and
		$_.reason -eq "route_unavailable" -and $_.route_failures -eq 3 -and
		$_.expanded_nodes -le 300000 -and $_.elapsed_ms -le 3000
	})
	$continued = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "plan" -and $_.result -eq "success"
	})
	$terminal = @($events | Where-Object { $_.event -eq "terminal" })
	$failureDestinations = @($routeFailures | ForEach-Object {
		"$($_.destination.x),$($_.destination.y),$($_.destination.z)"
	} | Sort-Object -Unique)
	$skippedDestination = $skipped.Count -eq 1 ?
		"$($skipped[0].destination.x),$($skipped[0].destination.y),$($skipped[0].destination.z)" : ""
	$continuedDestination = $continued.Count -ge 1 ?
		"$($continued[0].destination.x),$($continued[0].destination.y),$($continued[0].destination.z)" : ""
	if ($routeFailures.Count -ne 3 -or $failureDestinations.Count -ne 1 -or
		$skipped.Count -ne 1 -or $skipped[0].expanded_nodes -ne 300000 -or
		$failureDestinations[0] -ne $skippedDestination -or $continuedDestination -eq $skippedDestination -or
		$continued.Count -lt 1 -or $terminal.Count -ne 0) {
		throw "Patrol route recovery was not bounded. failures=$($routeFailures.Count), skipped=$($skipped.Count), continued=$($continued.Count), terminal=$($terminal.Count)."
	}
}

function Assert-TargetApproachEvents {
	param([string]$Logs)

	$events = @(ConvertFrom-PlayerbotLogs -Logs $Logs)
	$selected = @($events | Where-Object {
		$_.event -eq "target_changed" -and $_.reason -eq "visible_monster"
	})
	$approachPlan = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "plan" -and $_.result -eq "success" -and $_.same_floor
	})
	$defeated = @($events | Where-Object {
		$_.event -eq "target_changed" -and $_.reason -eq "target_defeated"
	})
	$terminal = @($events | Where-Object { $_.event -eq "terminal" })
	$fixture = [regex]::Match($Logs, "PLAYERBOT_GAMEPLAY_TEST TARGET_APPROACH_START (\d+) (\d+)")
	$closestTargetId = $fixture.Success ? [uint64]$fixture.Groups[1].Value : 0
	if ($selected.Count -ne 1 -or $approachPlan.Count -lt 1 -or $defeated.Count -lt 1 -or
		$closestTargetId -eq 0 -or $selected[0].target_id -ne $closestTargetId -or
		$selected[0].target_id -ne $defeated[0].previous_target_id -or $terminal.Count -ne 0) {
		throw "Target approach failed. selected=$($selected.Count), closest=$closestTargetId, plans=$($approachPlan.Count), defeated=$($defeated.Count), terminal=$($terminal.Count)."
	}
}

function Assert-UnreachableTargetApproachEvents {
	param([string]$Logs)

	$events = @(ConvertFrom-PlayerbotLogs -Logs $Logs)
	$skipped = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "target_approach" -and $_.result -eq "skipped" -and
		$_.reason -eq "route_unavailable" -and $_.same_floor
	})
	$patrolPlan = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "plan" -and $_.result -eq "success" -and -not $_.same_floor
	})
	$selected = @($events | Where-Object { $_.event -eq "target_changed" -and $_.reason -eq "visible_monster" })
	$terminal = @($events | Where-Object { $_.event -eq "terminal" })
	if ($skipped.Count -ne 1 -or $patrolPlan.Count -lt 1 -or $selected.Count -ne 0 -or $terminal.Count -ne 0) {
		throw "Unreachable target fallback failed. skipped=$($skipped.Count), patrolPlans=$($patrolPlan.Count), selected=$($selected.Count), terminal=$($terminal.Count)."
	}
}

function Assert-TargetAttackerPriorityEvents {
	param([string]$Logs)

	$events = @(ConvertFrom-PlayerbotLogs -Logs $Logs)
	# The fixture spawns two attackers. The bot reaches the second one after the first
	# defeat, and at speed 0 that event may already be logged when the harness reads the
	# log. Judge only the events up to the first defeat.
	$firstDefeat = [Array]::FindIndex($events, [Predicate[object]]{
		param($e) $e.event -eq "target_changed" -and $e.reason -eq "target_defeated"
	})
	if ($firstDefeat -ge 0) { $events = @($events[0..$firstDefeat]) }
	$initial = @($events | Where-Object {
		$_.event -eq "target_changed" -and $_.target_name -eq "Playerbot Empty Corpse"
	})
	$preempted = @($events | Where-Object {
		$_.event -eq "target_changed" -and $_.reason -eq "active_attacker_preempted"
	})
	$attacker = @($events | Where-Object {
		$_.event -eq "target_changed" -and $_.target_name -eq "Playerbot Defensive Threat"
	})
	$defeated = @($events | Where-Object {
		$_.event -eq "target_changed" -and $_.reason -eq "target_defeated"
	})
	$terminal = @($events | Where-Object { $_.event -eq "terminal" })
	if ($initial.Count -ne 1 -or $preempted.Count -ne 1 -or $attacker.Count -ne 1 -or
		$preempted[0].previous_target_id -ne $initial[0].target_id -or
		$attacker[0].target_id -eq $initial[0].target_id -or $defeated.Count -lt 1 -or
		$defeated[0].previous_target_id -ne $attacker[0].target_id -or $terminal.Count -ne 0) {
		throw "Active attacker priority failed. initial=$($initial.Count), preempted=$($preempted.Count), attacker=$($attacker.Count), defeated=$($defeated.Count), terminal=$($terminal.Count)."
	}
}

function Assert-CorpseEvents {
    param([string]$Logs)

    $events = @(ConvertFrom-PlayerbotLogs -Logs $Logs)
    $nonlootableTarget = @($events | Where-Object {
        $_.event -eq "target_changed" -and $_.target_name -eq "Playerbot Nonlootable Corpse"
    })
    $nonlootableResult = @($events | Where-Object {
        $_.event -eq "action_result" -and $_.action -eq "loot" -and
        $_.result -eq "skipped" -and $_.reason -eq "corpse_not_lootable" -and
        $_.expected_corpse_item_id -eq 2148
    })
    $containerDeathItemTarget = @($events | Where-Object {
        $_.event -eq "target_changed" -and $_.target_name -eq "Playerbot Container Death Item"
    })
    $containerDeathItemResult = @($events | Where-Object {
        $_.event -eq "action_result" -and $_.action -eq "loot" -and
        $_.result -eq "skipped" -and $_.reason -eq "corpse_not_lootable" -and
        $_.expected_corpse_item_id -eq 1987
    })
    $emptyTarget = @($events | Where-Object {
        $_.event -eq "target_changed" -and $_.target_name -eq "Playerbot Empty Corpse"
    })
    $emptyResult = @($events | Where-Object {
        $_.event -eq "action_result" -and $_.action -eq "loot" -and
        $_.result -eq "skipped" -and $_.reason -eq "corpse_empty"
    })
    $lootTarget = @($events | Where-Object {
        $_.event -eq "target_changed" -and $_.target_name -eq "Playerbot Loot Corpse"
    })
    $lootResult = @($events | Where-Object {
        $_.event -eq "action_result" -and $_.action -eq "loot" -and
        $_.result -eq "success" -and $_.item_id -eq 2148
    })
    $falseUnavailable = @($events | Where-Object {
        $_.event -eq "action_result" -and $_.action -eq "loot" -and
        $_.result -eq "failed" -and $_.reason -eq "owned_corpse_unavailable"
    })
    $terminal = @($events | Where-Object { $_.event -eq "terminal" })

    if ($nonlootableTarget.Count -lt 1 -or $nonlootableResult.Count -ne 1) {
        throw "The non-lootable corpse was not skipped exactly once."
    }
    if ($containerDeathItemTarget.Count -lt 1 -or $containerDeathItemResult.Count -ne 1) {
        throw "The container-only death item was not skipped exactly once."
    }
    if ($emptyTarget.Count -lt 1 -or $emptyResult.Count -ne 1) {
        throw "The empty corpse was not opened and classified exactly once."
    }
    if ($lootTarget.Count -lt 1 -or $lootResult.Count -lt 1) {
        throw "The guaranteed-loot corpse did not preserve normal looting."
    }
    if ($falseUnavailable.Count -ne 0) {
        throw "An available test corpse was reported unavailable."
    }
    if ($terminal.Count -ne 0) {
        throw "The playerbot emitted a terminal event during corpse classification."
    }
}

# Logs run to the verifier's next poll, which in an accelerated run covers
# several game seconds after the awaited event. Judge only events up to it.
function Select-PlayerbotEventsThrough {
	param([object[]]$Events, [object[]]$Awaited)

	if ($Awaited.Count -eq 0) { return $Events }
	$lastSequence = $Awaited[0].sequence
	return @($Events | Where-Object { $_.sequence -le $lastSequence })
}

function Assert-InaccessibleCorpseEvents {
	param([string]$Logs)

	$events = @(ConvertFrom-PlayerbotLogs -Logs $Logs)
	$terminalResult = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "loot" -and $_.result -eq "failed" -and
		$_.reason -eq "corpse_inaccessible"
	})
	$events = @(Select-PlayerbotEventsThrough -Events $events -Awaited $terminalResult)
	$passageCombat = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "defensive_combat"
	})
	$controllerTerminal = @($events | Where-Object {
		$_.event -in @("terminal", "death") -or
		($_.event -eq "lifecycle" -and $_.status -in @("dead", "removed", "recovery_abandoned"))
	})
	if ($terminalResult.Count -ne 1 -or $passageCombat.Count -ne 0 -or $controllerTerminal.Count -ne 0) {
		throw "Inaccessible corpse work was not bounded. loot=$($terminalResult.Count), passage_combat=$($passageCombat.Count), terminal=$($controllerTerminal.Count)."
	}
	$loot = $terminalResult[0]
	# The current controller gives one 2-second retry after three failures, then
	# ends this fixture at the six-failure bound before the 20-second deadline.
	if ($loot.target_id -le 0 -or $loot.elapsed_ms -le 0 -or $loot.elapsed_ms -ge 20000 -or
		$loot.navigation_failures -ne 6 -or $loot.navigation_suspensions -ne 1) {
		throw "Inaccessible corpse work was not bounded by the six-failure recovery contract."
	}
}

function Assert-CorpseDetourEvents {
	param([string]$Logs)

	$events = @(ConvertFrom-PlayerbotLogs -Logs $Logs)
	$loot = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "loot" -and $_.result -eq "success" -and $_.item_id -eq 2148
	})
	$events = @(Select-PlayerbotEventsThrough -Events $events -Awaited $loot)
	$corpseRoute = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "plan" -and $_.result -eq "success" -and
		$_.danger_aware -eq $true -and $_.steps -gt 0 -and $null -ne $_.destination
	})
	$defensiveCombat = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "defensive_combat" -and $_.result -eq "started"
	})
	$controllerTerminal = @($events | Where-Object {
		$_.event -in @("terminal", "death") -or
		($_.event -eq "lifecycle" -and $_.status -in @("dead", "removed", "recovery_abandoned"))
	})
	$fixtureDisplaced = $Logs -match 'PLAYERBOT_GAMEPLAY_TEST CORPSE_INACCESSIBLE_DISPLACED'
	if (-not $fixtureDisplaced -or $corpseRoute.Count -lt 1 -or $loot.Count -lt 1 -or
		$defensiveCombat.Count -ne 0 -or $controllerTerminal.Count -ne 0) {
		throw "The displaced corpse was not reached through a safe route. fixture_displaced=$fixtureDisplaced, route=$($corpseRoute.Count), loot=$($loot.Count), defensive=$($defensiveCombat.Count), terminal=$($controllerTerminal.Count)."
	}
}

function Assert-DeepHuntReturnEvents {
	param([string]$Logs)

	if ($Logs -notmatch 'PLAYERBOT_GAMEPLAY_TEST DEEP_HUNT_RETURN_START 32400 32229 9') {
		throw "Deep hunt return did not start at the controlled origin."
	}
	$events = @(ConvertFrom-PlayerbotLogs -Logs $Logs)
	$online = @($events | Where-Object { $_.event -eq 'lifecycle' -and $_.status -eq 'online' })
	$hunts = @($events | Where-Object { $_.event -eq 'action_result' -and $_.action -eq 'hunt_cycle' -and $_.result -eq 'started' })
	$returns = @($events | Where-Object { $_.event -eq 'objective_transition' -and $_.from -eq 'hunt' -and $_.to -eq 'return_to_depot' })
	$started = @($events | Where-Object { $_.event -eq 'action_result' -and $_.action -eq 'return' -and $_.result -eq 'started' })
	$depots = @($events | Where-Object {
		$_.event -eq 'action_result' -and $_.action -eq 'depot_discover' -and $_.result -eq 'success' -and
		$_.route_steps -gt 0 -and $_.depot_id -gt 0 -and $_.locker_item_id -in @(2589, 2590, 2591, 2592)
	})
	$arrivals = @($events | Where-Object { $_.event -eq 'objective_transition' -and $_.to -eq 'deposit_loot' })
	$terminals = @($events | Where-Object {
		$_.event -in @('terminal', 'death') -or
		($_.event -eq 'lifecycle' -and $_.status -in @('dead', 'removed', 'recovery_abandoned'))
	})
	if ($online.Count -ne 1 -or $hunts.Count -lt 1 -or $returns.Count -lt 1 -or $started.Count -lt 1 -or
		$depots.Count -lt 1 -or $arrivals.Count -lt 1 -or $terminals.Count -ne 0) {
		throw "Deep hunt return incomplete. online=$($online.Count), hunts=$($hunts.Count), returns=$($returns.Count), started=$($started.Count), depots=$($depots.Count), arrivals=$($arrivals.Count), terminals=$($terminals.Count)."
	}
	$hunt = $hunts[0]
	$return = @($returns | Where-Object { [long]$_.sequence -gt [long]$hunt.sequence }) | Select-Object -First 1
	$departure = @($started | Where-Object { $return -and [long]$_.sequence -gt [long]$return.sequence }) | Select-Object -First 1
	$depot = @($depots | Where-Object { $departure -and [long]$_.sequence -gt [long]$departure.sequence }) | Select-Object -First 1
	$arrival = @($arrivals | Where-Object { $depot -and [long]$_.sequence -gt [long]$depot.sequence }) | Select-Object -First 1
	if (-not $arrival -or [Math]::Abs($return.position.x - 32400) -gt 150 -or
		[Math]::Abs($return.position.y - 32229) -gt 150 -or $return.position.z -lt 8 -or
		[Math]::Abs($arrival.position.x - $depot.approach.x) -gt 2 -or
		[Math]::Abs($arrival.position.y - $depot.approach.y) -gt 2 -or
		$arrival.position.z -ne $depot.approach.z) {
		throw "Deep hunt did not travel from its controlled start through a real return route to depot arrival."
	}
	# Route selection may choose a different validated exit than the example
	# at (33161,31796,8). Check the selected locker approach and live arrival.
	if ([Math]::Abs($depot.approach.x - 32400) -lt 40) {
		throw "Deep hunt return did not select a depot approach outside the controlled pocket."
	}
}

function Assert-DepotRiskRouteEvents {
	param([string]$Logs)

	$events = @(ConvertFrom-PlayerbotLogs -Logs $Logs)
	$contract = @($events | Where-Object {
		$_.event -eq "depot_risk_fallback_contract" -and $_.safe_precedence -eq $true -and
		$_.retained_across_turns -eq $true -and $_.ranked_fallback -eq $true -and
		$_.requested_revalidation -eq $true -and $_.failed_revalidation_rejected -eq $true
	})
	$selectedRoute = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "depot_discover" -and $_.result -eq "success" -and
		$_.unsafe_routes -gt 0 -and $_.route_steps -gt 0 -and $null -ne $_.danger_cost -and
		(($_.risk_fallback -eq $true) -or ($_.risk_fallback -eq $false -and
		  $_.danger_cost -le 500 -and $_.maximum_health_loss_per_second -le 0.08))
	})
	$terminal = @($events | Where-Object { $_.event -eq "terminal" })
	$arrival = [regex]::Match($Logs, 'PLAYERBOT_GAMEPLAY_TEST DEPOT_RISK_FALLBACK_PASS (\d+) (\d+) (\d+)')
	$crossedRamp = $arrival.Success -and [int]$arrival.Groups[3].Value -eq 6 -and
		[Math]::Abs([int]$arrival.Groups[1].Value - 32915) -le 2 -and
		[Math]::Abs([int]$arrival.Groups[2].Value - 32230) -le 2
	$arrivedAtDepot = $arrival.Success -and $selectedRoute.Count -gt 0 -and
		[Math]::Abs([int]$arrival.Groups[1].Value - $selectedRoute[0].approach.x) -le 4 -and
		[Math]::Abs([int]$arrival.Groups[2].Value - $selectedRoute[0].approach.y) -le 9 -and
		[int]$arrival.Groups[3].Value -eq $selectedRoute[0].approach.z
	$arrivedAtFallback = $selectedRoute.Count -gt 0 -and $selectedRoute[0].risk_fallback -eq $true -and
		($crossedRamp -or $arrivedAtDepot)
	if (-not $arrival.Success -or $contract.Count -ne 1 -or
		$selectedRoute.Count -lt 1 -or ($selectedRoute[0].risk_fallback -and -not $arrivedAtFallback) -or
		$terminal.Count -ne 0) {
		throw "The depot risk route did not reject unsafe candidates and escape the cave without death. contract=$($contract.Count), selected_route=$($selectedRoute.Count), terminal=$($terminal.Count)."
	}
}

function Assert-DepotEvents {
	param([string]$Logs, [int]$ExpectedDepositedCount, [int]$ExpectedEquipmentDeposits, [int]$ExpectedToolDeposits = 0)

	$events = @(ConvertFrom-PlayerbotLogs -Logs $Logs)
	$discovery = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "depot_discover" -and
		$_.result -eq "success" -and $_.locker.x -eq 32352 -and $_.locker.y -eq 32225 -and
		$_.locker.z -eq 7 -and $_.approach.x -eq 32352 -and $_.approach.y -eq 32226 -and $_.approach.z -eq 7 -and
		$_.distance -ge 0 -and $_.route_steps -ge 0 -and $_.expanded_nodes -ge 0 -and $_.indexed -ge $_.in_scope -and
		$_.in_scope -ge 1 -and $_.standable -gt 1
	})
	$depotId = if ($discovery.Count -gt 0) { $discovery[0].depot_id } else { -1 }
	$locker = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "depot_open_locker" -and
		$_.result -eq "requested" -and $_.depot_id -eq $depotId -and $_.container_id -eq 14
	})
	$chest = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "depot_open_chest" -and
		$_.result -eq "requested" -and $_.depot_id -eq $depotId -and $_.container_id -eq 13
	})
	$verified = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "deposit" -and
		$_.result -eq "success" -and $_.policy -eq "known_loot" -and $_.depot_id -eq $depotId -and
		$_.container_id -eq 13 -and $_.item_id -eq 2684 -and $_.verified -gt 0 -and
		$_.inventory_after -eq ($_.inventory_before - $_.verified) -and
		$_.depot_after -eq ($_.depot_before + $_.verified)
	})
	$complete = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "deposit" -and
		$_.result -eq "complete" -and $_.depot_id -eq $depotId -and $_.container_id -eq 13
	})
	$equipmentDeposits = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "deposit" -and $_.result -in @("success", "partial") -and
		$_.item_id -in @(2380, 2382) -and $_.verified -eq 1
	})
	$toolDeposits = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "deposit" -and $_.result -eq "success" -and
		$_.item_id -in @(2120, 2554) -and $_.verified -eq 1 -and
		$_.inventory_after -eq ($_.inventory_before - 1) -and $_.inventory_after -ge 1 -and
		$_.depot_after -eq ($_.depot_before + 1)
	})
	$equipmentUpgrades = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "equip_readiness" -and $_.result -eq "success" -and
		$_.item_id -in @(2395, 2461, 2643)
	})
	$deposited = ($verified | Measure-Object -Property verified -Sum).Sum
	$unsafeMoves = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "deposit" -and
		$_.item_id -in @(2050, 2467, 2666, 7618)
	})
	$terminal = @($events | Where-Object { $_.event -eq "terminal" })
	if ($discovery.Count -lt 1 -or $locker.Count -lt 1 -or $chest.Count -lt 1 -or
		$deposited -ne $ExpectedDepositedCount -or $complete.Count -lt 1 -or
		$equipmentDeposits.Count -ne $ExpectedEquipmentDeposits -or $equipmentUpgrades.Count -ne (3 * [Math]::Min($ExpectedEquipmentDeposits, 1)) -or
		$toolDeposits.Count -ne $ExpectedToolDeposits -or $unsafeMoves.Count -ne 0 -or $terminal.Count -ne 0) {
		throw "Real Thais depot evidence was incomplete. discovery=$($discovery.Count), depotId=$depotId, locker=$($locker.Count), chest=$($chest.Count), deposited=$deposited/$ExpectedDepositedCount, equipment_deposits=$($equipmentDeposits.Count)/$ExpectedEquipmentDeposits, equipment_upgrades=$($equipmentUpgrades.Count)/$(3 * [Math]::Min($ExpectedEquipmentDeposits, 1)), tool_deposits=$($toolDeposits.Count)/$ExpectedToolDeposits, complete=$($complete.Count), unsafe=$($unsafeMoves.Count), terminal=$($terminal.Count)."
	}
}

function Assert-DepotRecoveryEvents {
	param([string]$Logs, [string]$Phase)

	$events = @(ConvertFrom-PlayerbotLogs -Logs $Logs)
	$online = @($events | Where-Object {
		$_.event -eq "lifecycle" -and $_.status -eq "online" -and $_.objective -eq "service"
	})
	$complete = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "deposit" -and
		$_.result -eq "complete" -and $_.depot_id -eq 2
	})
	$verified = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "deposit" -and
		$_.result -in @("success", "partial") -and $_.item_id -eq 2684
	})
	$expectedVerified = if ($Phase -eq "depart") { 0 } else { 2 }
	$verifiedCount = ($verified | Measure-Object -Property verified -Sum).Sum
	if ($null -eq $verifiedCount) { $verifiedCount = 0 }
	$terminal = @($events | Where-Object { $_.event -eq "terminal" })
	if ($online.Count -ne 1 -or $complete.Count -lt 1 -or $verifiedCount -ne $expectedVerified -or
		$terminal.Count -ne 0) {
		throw "Depot $Phase restart recovery failed. online=$($online.Count), complete=$($complete.Count), verified=$verifiedCount, terminal=$($terminal.Count)."
	}
}

function Assert-SlottedLootEvents {
	param([string]$Logs, [switch]$SellerAvailable, [switch]$Restarted)

	$events = @(ConvertFrom-PlayerbotLogs -Logs $Logs)
	$sellMoves = @($events | Where-Object {
		$_.action -eq "item_disposition" -and $_.item_id -eq 2398 -and $_.source_slot -eq 10 -and
		$_.disposition -eq "sell" -and $_.provider_available
	})
	$sales = @($events | Where-Object {
		$_.action -eq "sell" -and $_.result -eq "success" -and $_.item_id -eq 2398 -and
		$_.count -eq 1 -and ($_.carried_after + $_.bank_after) -gt ($_.carried_before + $_.bank_before)
	})
	$localPlans = @($events | Where-Object {
		$_.event -eq "sell_loot_plan" -and $_.result -eq "candidate" -and
		$_.source_depot_id -eq 2 -and $_.manifest_batches -ge 1 -and $_.utility -gt 0
	})
	$deposits = @($events | Where-Object {
		$_.action -eq "deposit" -and $_.result -in @("success", "partial") -and $_.item_id -eq 2398 -and
		$_.verified -eq 1 -and $_.source_slot -eq 10 -and $_.disposition -eq "deposit" -and
		$_.provider_available -eq $false
	})
	$depositRequests = @($events | Where-Object {
		$_.action -eq "deposit" -and $_.result -eq "requested" -and $_.item_id -eq 2398 -and
		$_.source_slot -eq 10 -and $_.disposition -eq "deposit" -and $_.provider_available -eq $false
	})
	$protectedMoves = @($events | Where-Object {
		$_.action -in @("sell", "deposit", "item_disposition") -and $_.item_id -eq 2463
	})
	$reselectedService = @($events | Where-Object {
		$_.event -eq "goal_selection" -and $_.decision_reason -eq "service_complete" -and
		$_.to_goal -eq "service" -and $_.reason -eq "sellable_inventory"
	})
	$terminal = @($events | Where-Object { $_.event -eq "terminal" })
	$expectedSales = if ($SellerAvailable) { 1 } else { 0 }
	if (($Restarted -and ($depositRequests.Count -ne 1 -or $deposits.Count -ne 0)) -or
		(-not $Restarted -and $deposits.Count -ne 1) -or $sales.Count -ne $expectedSales -or $sellMoves.Count -ne 0) {
		throw "Slotted loot did not use the expected local disposition. requests=$($depositRequests.Count), deposits=$($deposits.Count), sales=$($sales.Count)/$expectedSales, sell_moves=$($sellMoves.Count), seller=$SellerAvailable, restarted=$Restarted."
	}
	if ($SellerAvailable -and $localPlans.Count -lt 1) {
		throw "The slotted loot sale lacked a candidate plan from depot 2 with at least one manifest batch and positive utility."
	}
	if ($protectedMoves.Count -ne 0 -or $reselectedService.Count -ne 0 -or $terminal.Count -ne 0) {
		throw "Slotted disposition did not preserve protected state or bounded service. protected=$($protectedMoves.Count), repeated=$($reselectedService.Count), terminal=$($terminal.Count), restarted=$Restarted."
	}
}

function Assert-MainlandLoopEvents {
	param([string]$Logs, [int]$MinimumCycles = 3, [int]$MinimumDeposits = 2)

	$events = @(ConvertFrom-PlayerbotLogs -Logs $Logs)
	$hunts = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "hunt_cycle" -and $_.result -eq "started"
	})
	$deposits = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "deposit" -and $_.result -eq "complete"
	})
	$realDepot = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "depot_discover" -and $_.result -eq "success" -and
		$_.depot_id -eq 2 -and $_.locker_item_id -in @(2589, 2590, 2591, 2592) -and
		[Math]::Abs($_.locker.x - $_.approach.x) -le 1 -and
		[Math]::Abs($_.locker.y - $_.approach.y) -le 1 -and $_.locker.z -eq $_.approach.z
	})
	$trainingRoomDepot = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "depot_discover" -and $_.result -eq "success" -and
		$_.locker.x -eq 32276 -and $_.locker.y -eq 32218 -and $_.locker.z -eq 11
	})
	$selection = @($events | Where-Object {
		$_.event -eq "hunt_region_selection" -and $_.result -eq "selected" -and
		$_.atlas_site_id -gt 0 -and $_.atlas_variant_id -gt 0 -and $_.atlas_spawns -gt 0
	})
	$remoteBuyerDeposit = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "deposit" -and $_.result -in @("success", "partial") -and
		$_.item_id -eq 2826
	})
	$remoteBuyerSale = @($events | Where-Object {
		$_.event -eq "action_result" -and $_.action -eq "sell" -and $_.result -eq "success" -and $_.item_id -eq 2826
	})
	$rookService = @($events | Where-Object {
		$_.event -eq "npc_reply" -and $_.npc_name -in @("Billy", "Willie", "Lily", "Paulie")
	})
	$terminal = @($events | Where-Object { $_.event -eq "terminal" })
	if ($hunts.Count -lt $MinimumCycles -or $deposits.Count -lt $MinimumDeposits -or $realDepot.Count -lt 1 -or
		$trainingRoomDepot.Count -ne 0 -or
		$selection.Count -lt 1 -or $remoteBuyerDeposit.Count -lt 1 -or
		$remoteBuyerSale.Count -ne 0 -or $rookService.Count -ne 0 -or $terminal.Count -ne 0) {
		throw "Mainland loop failed. hunts=$($hunts.Count), deposits=$($deposits.Count), realDepot=$($realDepot.Count), trainingRoomDepot=$($trainingRoomDepot.Count), localSelections=$($selection.Count), remoteBuyerDeposits=$($remoteBuyerDeposit.Count), rookService=$($rookService.Count), terminal=$($terminal.Count)."
	}
}

function Assert-RangedPositionEvents {
	param([string]$Logs, [ValidateSet("control", "open", "corner")][string]$Case)

	$events = @(ConvertFrom-PlayerbotLogs -Logs $Logs)
	$results = [regex]::Matches($Logs, '(?m)^PLAYERBOT_GAMEPLAY_TEST RANGED_POSITION_RESULT (?<mode>\S+) damage=(?<damage>\d+) defeated=(?<defeated>\w+) seconds=(?<seconds>[\d.]+) target=(?<target>\d+) dealt=(?<dealt>\d+) hits=(?<hits>\d+) fight_ms=(?<fight>\d+) ranged_ms=(?<ranged>\d+) steps=(?<steps>\d+) displacement=(?<displacement>\d+) loot_before=(?<loot>\d+)\r?$')
	if ($results.Count -ne 1) { throw "Ranged position ($Case) needs one complete observation; found $($results.Count)." }
	$result = $results[0]
	$expectedMode = @{ control = "ranged_position_control"; open = "ranged_position"; corner = "ranged_position_corner" }[$Case]
	$targetId = [long]$result.Groups['target'].Value
	$positions = @($events | Where-Object { $_.event -eq "ranged_position" -and $_.target_id -eq $targetId })
	$retreats = @($positions | Where-Object { $_.action -eq "retreat" })
	$fightInPlace = @($positions | Where-Object { $_.action -eq "fight_in_place" })
	$terminal = @($events | Where-Object {
		$_.event -in @("terminal", "death") -or
		($_.event -eq "lifecycle" -and $_.status -in @("dead", "removed", "recovery_abandoned"))
	})
	$defeated = @($events | Where-Object { $_.event -eq "target_changed" -and $_.reason -eq "target_defeated" -and $_.previous_target_id -eq $targetId })
	$fightMs = [long]$result.Groups['fight'].Value
	$rangedMs = [long]$result.Groups['ranged'].Value
	if ($result.Groups['mode'].Value -ne $expectedMode -or $targetId -eq 0 -or
		$result.Groups['defeated'].Value -ne "true" -or $defeated.Count -ne 1 -or $terminal.Count -ne 0 -or
		$fightMs -le 0 -or $fightMs -gt 90000 -or $rangedMs -gt $fightMs -or
		[int]$result.Groups['dealt'].Value -ne 150 -or [int]$result.Groups['hits'].Value -ne 15) {
		throw "Ranged position ($Case) did not complete normalized chaser combat. result=$($result.Value), defeats=$($defeated.Count), terminal=$($terminal.Count)."
	}
	$lootBefore = [long]$result.Groups['loot'].Value
	$loot = @($events | Where-Object { $_.event -eq "action_result" -and $_.action -eq "loot" -and $_.result -eq "success" -and $_.item_id -eq 2148 })
	if ($loot.Count -ne 1 -or $loot[0].sequence -le $defeated[0].sequence -or $loot[0].count -ne 1 -or
		$loot[0].coin_gold_acquired -ne 1 -or $loot[0].inventory_count -ne ($lootBefore + 1)) {
		throw "Ranged position ($Case) did not book the chaser's one gold coin after defeat. loot=$($loot.Count), before=$lootBefore."
	}
	$damage = [int]$result.Groups['damage'].Value
	Write-Host "PLAYERBOT_GAMEPLAY_TEST RANGED_POSITION_DAMAGE case=$Case damage=$damage seconds=$($result.Groups['seconds'].Value) retreats=$($retreats.Count) ranged_ms=$rangedMs fight_ms=$fightMs"
	switch ($Case) {
		"control" {
			if ($positions.Count -ne 0 -or $damage -le 0) { throw "Ranged position control must take chaser damage without positioning decisions." }
			$script:rangedPositionControlDamage = $damage
		}
		"open" {
			if ($retreats.Count -lt 1 -or [int]$result.Groups['steps'].Value -lt 1 -or
				[int]$result.Groups['displacement'].Value -lt 1) {
				throw "Ranged position open room needs executed displacement, not just retreat decisions. result=$($result.Value)."
			}
			if ($rangedMs * 2 -le $fightMs) {
				throw "Ranged position open room spent no majority at non-adjacent in-range distance: $rangedMs/$fightMs ms."
			}
			if ($null -eq $script:rangedPositionControlDamage) { throw "Ranged position open room needs the control result; run both in one invocation." }
			if ($damage -ge $script:rangedPositionControlDamage) {
				throw "Ranged position took $damage damage; the control took $($script:rangedPositionControlDamage)."
			}
		}
		"corner" {
			if ($retreats.Count -ne 0 -or @($fightInPlace | Where-Object { $_.reason -eq "retreat_blocked" }).Count -lt 1) {
				throw "Ranged position shallow wall did not fall back in place. retreats=$($retreats.Count), fightInPlace=$($fightInPlace.Count)."
			}
		}
	}
}
