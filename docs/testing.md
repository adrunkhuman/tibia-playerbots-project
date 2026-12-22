# Testing

## Safety first

Run commands from the repository root with PowerShell 7+ (`pwsh`). Windows uses Docker Desktop; Linux uses Docker Engine with Compose v2. Linux client bootstrap also requires a locally built `client/otclient`.

The gameplay suite owns the disposable Compose project `angelion`: it resets the database and removes the stack unless `-KeepStack` is used. Do not run it beside a development session whose state you need. If Docker requires elevation on Linux, run Docker commands and the gameplay driver from an explicitly authorized elevated shell; scripts do not elevate themselves or change socket permissions. Elevated failures can leave root-owned artifacts.

The [log follower](../scripts/playerbot-gameplay/runtime.ps1) bounds each poll and retained log data. A capture-limit failure preserves partial diagnostics rather than collecting indefinitely; verbose hunt records remain in raw evidence and are parsed on demand. These are log limits, not a process-RAM guarantee. On Linux, a systemd scope with `MemoryMax=3G` and `MemorySwapMax=0` can additionally protect the host during log-heavy tests; it limits the test process and its CLI children, not Docker-managed server containers.

For persistence checks, restart or recreate only the server with `--no-deps`. Rerunning `playerbot-setup` can refill equipment slots and invalidate saved-state evidence. A failed Docker-access preflight does not clean the stack. Commands using `$env:` or `Remove-Item` must run inside PowerShell.

## Choose checks by change

| Change | Run | Passing establishes | Does not establish |
| --- | --- | --- | --- |
| Documentation only | Check local links and command targets; run `git diff --check` | References and examples match the worktree | Runtime behavior |
| Pure playerbot policy or telemetry parsing | `sh scripts/run-contracts.sh` (or `-R <regex>` for one C++ suite) and affected `scripts/test-playerbot-*-assertions.ps1` | Deterministic contracts and captured-log assertions | Loaded-world integration |
| Fixtures or scenario isolation | `lua scripts/test-playerbot-fixture-isolation.lua` plus the affected Lua fixture check | Fixture setup is isolated and expected state is seeded | Ordinary autonomous behavior |
| Server, Compose, or cross-stack behavior | Server smoke test below | Fresh provisioning, startup, lifecycle output, and ports | Gameplay or client compatibility |
| Navigation or corpse looting | `pwsh -File scripts/test-playerbot-gameplay.ps1 -Focused -FullNavigation -CorpseLoot` | Integrated movement, recovery, corpse opening, and bounded loot failure paths | Whole-map routing or a progression soak |
| Target approach | `pwsh -File scripts/test-playerbot-gameplay.ps1 -TargetApproach -Focused` | Reachable, unreachable, and attacker-priority fixtures | General creature memory |
| A playerbot subsystem | `pwsh -File scripts/test-playerbot-gameplay.ps1 -Focused <switch>` | Selected controlled scenarios and JSONL assertions | Frequency or reliability in ordinary long-running play |
| One regression | `pwsh -File scripts/test-playerbot-gameplay.ps1 -Scenario <name>` | That catalog scenario only | Neighboring modes |
| Protocol or gameplay-facing client | Smoke test plus manual client checklist below | Tested server/client interaction surface | Compatibility from login alone |

Useful subsystem switches include `-Healing`, `-ValueLoot` (value replacement plus currency, partial-weight, nested-slot, and protected full-slot cargo), `-DeathTelemetry`, `-GoalArbitration`, `-CombatReadiness`, `-HuntRegionPlanning`, `-AdaptiveChallenge`, `-EquipmentPurchases` (including rope/shovel replenishment and nested-inventory duplicate protection), `-MainlandRewards`, `-OracleDeparture`, `-Depot`, `-SellLoot`, `-SpellTraining`, `-SpellUse`, `-SpellCalibration`, `-MagicTraining`, and `-MainlandLoop`. The accepted switches and scenario catalog are authoritative in [`scripts/test-playerbot-gameplay.ps1`](../scripts/test-playerbot-gameplay.ps1).

`-Scenario door_passages` also checks the shared stable-approach admission used by NPC boarding, hunt depot/supply exits, sell-loot source/seller selection, service providers, and depot scans/revalidation. A lower-cost teleport is rejected while an ordinary tile is selected; adding a teleport to the selected tile invalidates it. Floor changes and solid blockers are rejected, occupied ordinary tiles remain eligible, and the movement resolver still permits intentional teleport traversal. The same scenario checks coarse portal danger-sample reuse, unchanged cost/peak results, peak rejection, and tile-dependency invalidation. The same scenario checks first-stage troll, spider, rat, and poison-spider corpse transforms against loaded item definitions: both stages remain walkable and preserve a watched route, while closing a door still invalidates it. The same native fixture checks incoming and outgoing physical forecasts against loaded Troll, Rotworm, and Cyclops definitions for controlled level-8 and level-21 Knight/Paladin profiles, including the loader's block flags and shared shield contention. Gear and skills are held constant; this is not a natural level-21 progression or live-fight survival test. This tests loaded engine tiles and definitions, not every controller workflow independently.

The Knight scenarios `spell_training_low_supplies` and `spell_training_low_supplies_unaffordable` seed two health potions, meeting the mandatory safety floor. First-heal bootstrap releases only the 100-gold cash buffer, so their computed spell reserve is 0. The affordable case must prioritize Light Healing, pay exactly 170 gold (270→100), and retain both potions. The underfunded case starts at 169 gold (`170 price + 0 mandatory reserve - 1`) and must reject learning with `unaffordable_after_reserves` without a purchase. `pwsh -File scripts/test-playerbot-supply-assertions.ps1` checks these telemetry contracts; `lua scripts/test-playerbot-fixture-isolation.lua` checks the native setup and payment/stock verifier without Docker. These checks do not replace a loaded-world scenario run.

Paladin healing has exact scenarios `paladin_first_heal_budget` (level-8 shopping retains 18 health potions and the first-heal price without a mana consumer, controlled advancement to level 9 and paid learning, then mana restocking), `paladin_spell_training` (paid learning, casting, and restart), `paladin_healing_economy` (spell choice and reserve), `paladin_mana_healing`, `paladin_healing_fallback`, and `paladin_supply_restock`. They seed Bot One as a Paladin, omit the other three bots, and do not establish sustained progression. `-SpellTraining`, `-SpellUse`, and `-Healing` include the relevant Paladin cases alongside Knight checks.

`-Scenario paladin_spear_restock` checks paid restocking and hunt resumption in fresh level-8 and level-16 runs; `paladin_spear_break` checks equipping a backpack spare, ending the hunt at the reserve, and restocking. `equipment_purchase_spear` checks supply recovery from zero spears at startup in both hand orientations with only 39 gold, plus a zero-funds case requiring a validated positive-net fist hunt, arrival and coin loot, or a bounded recovery-planning failure that starts a depot rest (`adversity_wait`) without an unproved outing before it resumes. The zero-funds case keeps ordinary loaded-world monsters so the coin-loot branch is reachable. A readiness bypass alone cannot pass. `paladin_spear_last_break` checks losing the final spear after hunting starts. Funded cases must buy three spears, equip them, and resume hunting without a terminal event. `paladin_spear_recovery_income` starts at 128/185 health with one spear and six gold. It requires a verified departure-healing potion use, a planner-selected stock-fitting recovery hunt, area arrival, combat, and coin looting without a reserve-one interruption. It controls corpse gold, not weapon breakage or sustainable economics. These scenarios use normalized gear and capacity, not the normal seed's capacity budget. `lua scripts/test-playerbot-spear-fixture.lua` checks their setup and verifiers without Docker.

Recovery checks separate policy from engine integration:

| Non-Docker check | Covers |
| --- | --- |
| `sh scripts/run-contracts.sh -R playerbot_contracts` | Legal loadouts, skills, receipts, space and gear protection, sliced scoring, net income, safety and no-progress bounds |
| `sh scripts/run-contracts.sh -R playerbothuntlearning_test` | Short-outing potion-spike regression, pooled local/global exposure, capability/atlas boundaries, and challenge progression with immediate danger backoff |
| `sh scripts/run-contracts.sh -R playerbotsurvival_contracts` | Suppressed routine spending; emergency healing preserved |
| `pwsh -File scripts/test-playerbot-recovery-assertions.ps1` | Valid recovery evidence or bounded rejection in the zero-funds scenario |
| `lua server/tests/playerbot_recovery_fixture_contracts.lua`; `pwsh -File server/tests/playerbot_recovery_fixture_assertions.ps1` | Positive fixture setup, round-trip assertions, negative controls and fail-fast waits |

These checks do not execute engine hand moves. With a rebuilt image, run both positive round trips:

```powershell
pwsh -File scripts/test-playerbot-gameplay.ps1 -Scenario recovery_fists,recovery_melee -SkipBuild
```

The [recovery overlay](../server/compose.playerbot-recovery.yaml) keeps real Thais terrain, depot and shops. It substitutes four renewing 20-HP quarry spawns (`ignoreSpawnBlock`), normalizes skills, gear, capacity and food, sets spear breakage to 100%, and starts with one equipped spear and zero carried/bank gold. Genuine combat deaths yield fixed 2,000-gold corpses; hit/damage rolls and item APIs remain normal.

Both scenarios require matching safe, positive-net planning, verified temporary hands and live departure checks, area arrival, damage/death, normal corpse loot, depot return, gear restoration and paid restocking to three spears. Any terminal event or `adversity_wait` fails immediately; each deadline is 900 seconds. Three-return exhaustion has policy coverage, not a live fixture. Passing proves the controlled pipeline, not natural profitability or unattended recovery.

Ranged positioning (#235) has `ranged_position_control` (the Paladin fights like a melee class), `ranged_position` (open room: observed displacement, more than half the fight at distance 2–3, and less damage than the control), and `ranged_position_corner` (a shallow wall blocks immediate retreats; must fall back with `retreat_blocked`). Select them with `-Focused -RangedPosition`; exact `-Scenario ranged_position` automatically includes its control. These disposable fixtures use an isolated synthetic arena with a 64-tile retreat runway, normalize spear hits/damage/breakage and chaser damage, count damage through health-change events rather than sampled health loss, and require the chaser's defeat and subsequent coin loot. They do not test wall sliding or natural combat rolls. Non-Docker fixture checks are `lua server/tests/playerbot_ranged_fixture_contracts.lua` and `pwsh -File server/tests/playerbot_ranged_fixture_assertions.ps1`.

Each changed positioning decision or retreat request emits `ranged_position` with `action` (`hold`, `retreat`, `close`, `fight_in_place`), `reason`, `distance`, `range`, raw speeds, current cardinal step durations (`self_step_ms`, `target_step_ms`), and the requested retreat `tile`. `ranged_position_step` records observed `completed` or `failed` movement; a request alone is not displacement evidence.

Raid travel safety (#267, #352) has `raid_travel`, `raid_recovery`, `raid_trapped`, and `raid_unarmed_escape`, selected with `-Focused -RaidTravel` or exact `-Scenario` names. All four use real raid XML to spawn one Lua-defined **Raid Safety Wolf** on an isolated runway. The unique species avoids later XML loading overwriting its fixed 40-HP life drain every two seconds and speed 160. Position samples must prove withdrawal, a five-second live-threat guard, and arrival after controlled removal; safety telemetry alone cannot pass. The guard rejects unsafe forward retries, not distance lost to a closing pursuer while the bot waits for an ordinary step. Recovery injects one combat death, then requires normal recovery and protection against the same surviving threat. `raid_trapped` ends the runway at the start tile: after withdrawing into that dead end, the bot must attack the wolf itself: exactly one `travel_safety` `fight` event for it, then the verifier sees the bot hold the wolf as its target for two seconds before controlled removal and arrival. `raid_unarmed_escape` strips the bot's weapon while keeping its shield, activates a uniform-danger `areaspawn` plateau across the runway, and requires a `travel_safety` `escape` decision (`no_lower_exposure`) exiting the plateau without dying. These controlled scenarios do not establish natural raid survival or sustained progression. Non-Docker checks are `lua server/tests/playerbot_raid_fixture_contracts.lua` and `pwsh -File server/tests/playerbot_raid_fixture_assertions.ps1`.

`bridge_route` (also under `-RaidTravel`) walks a level-9 Paladin with a shovel north across the real Dwarven Bridge area, with native monsters. It passes only if the bot arrives without a position sample on the z6 Dwarf plateau, which requires the shovel detour through the troll cave. `PLAYERBOT_BRIDGE_GOAL=x,y,z` moves the goal for diagnosis.

`-Scenario monster_blocker` (also under `-FullNavigation`) walls Bot One into a two-tile pocket on its Carlin depot route and holds the only exit, the passive-blocker doorway, with a stationary, unpushable, 400-HP monster that the 60-second passage-fight estimate rejects for the fixture's level-1 club fighter. The bot must select it as a `defensive_path_blocker`, defeat it, and reach the depot. `monster_blocker_unclearable` uses an unattackable blocker instead: the depot approach bound must end with `approach_result` `failed`/`route_blocked` and an `adversity_wait` with reason `depot_route_blocked`, without targeting the blocker. Both use controlled geometry and do not establish how often natural spawns trap bots.

`-Scenario deep_hunt_return` seeds a level-15 Knight at `(32400,32229,9)` and pins its hunt to a fixture patrol at that tile, because normal region selection would pick a surface region. It checks the return from the deep tile and arrival at the planner-selected depot locker approach. It does not prove unattended hunt progression.

`-SkipBuild` requires a known-current `angelion-server:latest` image and does not prove it matches the worktree. `-KeepStack` preserves the final stack for debugging. `-TimeoutSeconds` accepts 30–3600 seconds. Most focused scenarios use controlled state or destinations; map-derived planning modes improve integration evidence but still do not prove long-running progression.

## Fast checks without a live stack

The spell contract checks need neither Docker nor elevation:

```powershell
pwsh -File scripts/test-knight-spell-contract.ps1
pwsh -File scripts/test-paladin-spell-contract.ps1
pwsh -File scripts/test-sorcerer-spell-contract.ps1
pwsh -File scripts/test-druid-spell-contract.ps1
```

The Paladin, Sorcerer, and Druid contracts verify vocation spell registries, paid-learning requirements, trainer coverage by town, and level 7–19 wand/rod stats and magic-shop availability. This establishes the 8.60 content contract; it does not establish autonomous Sorcerer or Druid bot play.

Run the assertion scripts relevant to the change:

```powershell
pwsh -File scripts/test-playerbot-navigation-assertions.ps1
pwsh -File scripts/test-playerbot-cycle-assertions.ps1
pwsh -File scripts/test-playerbot-readiness-assertions.ps1
pwsh -File scripts/test-playerbot-recovery-assertions.ps1
pwsh -File scripts/test-playerbot-log-parsing.ps1
pwsh -File scripts/test-playerbot-runtime.ps1
pwsh -File scripts/test-playerbot-scenario-isolation.ps1
pwsh -File scripts/test-playerbot-depot-scenario.ps1
pwsh -File scripts/test-playerbot-death-scenario.ps1
pwsh -File scripts/test-playerbot-magic-training-assertions.ps1
pwsh -File scripts/test-playerbot-supply-assertions.ps1
```

On Linux, the C++ contract checks require CMake and a C++17 compiler (Ninja and `ccache` are used automatically when installed). Suites that exercise runtime modules against server headers also need the server's development headers; `CPPFLAGS` can select a non-system Boost or LuaJIT include path. Lua fixture checks require Lua or LuaJIT. `sh scripts/run-contracts.sh` builds and runs all 37 C++ suites via CTest plus all standalone Lua suites in parallel (set `CONTRACTS_BUILD_DIR` to reuse build artifacts across runs, or pass CTest flags such as `-R <regex>` to run a subset):

```sh
sh scripts/run-contracts.sh
# Run one C++ contract suite via CTest:
sh scripts/run-contracts.sh -R playerbot_contracts
# Or invoke standalone Lua contract suites directly:
lua server/tests/playerbot_door_passages_contracts.lua
lua scripts/test-playerbot-fixture-isolation.lua
lua scripts/test-playerbot-equipment-fixture.lua
lua scripts/test-playerbot-hunt-fixture.lua
lua scripts/test-playerbot-depot-fixture.lua
lua scripts/test-playerbot-death-fixture.lua
lua scripts/test-playerbot-transit-fixture.lua
lua scripts/test-playerbot-supply-fixture.lua
lua scripts/test-playerbot-traffic-fixture.lua
lua scripts/test-playerbot-coin-estimation.lua
luajit scripts/test-maealil-healing-keywords.lua
```

All C++ contract targets are registered in [`server/tests/CMakeLists.txt`](../server/tests/CMakeLists.txt), which fails CMake configuration if any `server/tests/*.cpp` file is left unregistered.

The trainer contracts exercise paid-fare plus spell/supply reserve boundaries, sliced transport continuation, independent trainer/hunt/service work slots, world/provider/fund invalidation, turn priority, and the real paid-learning session after a verified travel receipt. They also link the production trainer-arbitration phase with the shared planning budget: after another controller denies preparation admission, both positive and negative trainer decisions are reused and the next admission advances preparation. A real navigation-runtime/path-search contract blocks the direct post-landing step, resumes a four-step sliced detour with the request's exclusions, and verifies that no second fare is authorized. On Linux, use `CPPFLAGS='-I/tmp/angelion-test-includes -I/usr/include/luajit-2.1'` when those development headers are outside the default include paths. These checks do not run NPC dialogue or the loaded world. Existing `-SpellTraining` scenarios still cover local trainer learning; they do not establish Edron-to-mainland trainer travel.

The Maealil keyword check loads the actual NPC script and keyword handler. It verifies that healing spell names reach their paid offers while the word `heal` still provides free healing and condition removal. Use LuaJIT or Lua 5.4: the existing NPC modules do not load under Lua 5.5.

A zero exit status and each script's explicit pass marker are the pass signal. These checks prove policy, arithmetic, parsing, and fixture contracts; they do not execute an ordinary live world.

The [service-route contracts](../server/tests/playerbotserviceroute_contracts.cpp) exercise production sliced requests and quote checks with the real workflow, navigation runtime and planning budget. They cover walking-only sales/food, NPC-trip rejection, continuations, detours, interruptions, stale evidence and bounded search failure. Use the `CPPFLAGS` above. Graph and movement dispatch are synthetic; `-Focused -SellLoot` checks loaded-world routing, dialogue and sales.

### Depot liquidation timing

Follow one bot's depot visit across `sell_loot_plan` records: route work can span several turns. Pending calls for one candidate are merged until the scan reaches another candidate, finishes, or 5 seconds pass; `slices` counts the merged calls, and times and route counters are sums. `route_validations` stays per call, matching `route_validation_budget`. `snapshot_us` measures synchronous candidate construction; `walking_us` and `npc_us` are nested within `elapsed_us`, so do not add them. A budget denial reports `budget_wait_us` instead, at most once per 5 seconds; `suppressed_denials` counts the denials since the previous record. `sell_loot_approach` and `sell_loot_candidate` show approach retries and rejections; `action_result` with `action: "sell_loot_provider_route"` shows the execution route, quote, and rejection reason. `sell_loot_defer` marks an abandoned trip. The planning budget does not impose a hard latency bound on synchronous work.

### Depot-discovery evidence

`depot_discovery` follows one episode from its first scan through locker-approach arrival, failure, or cancellation. Group by `server_run_id`, `controller_id`, and `episode`. It emits a start, the first fallback and selection, and a closing record immediately. Other progress, including repeated fallback/selection transitions and rescans, shares one five-second throttle. Unchanged discovery counters emit nothing during ordinary travel; navigation and summary records already cover movement. It replaces the per-candidate `depot_discover` rejection and per-turn continuation records; existing successful selection and final action-failure records remain. It retains only the current snapshot and last completed validation, not a candidate history.

Counters and timings are **cumulative within an episode**: take differences, not sums. `unknown_routes` replaces the `route_evidence_incomplete` count; it is not unsafe or unreachable. `accepted_routes` counts workflow acceptance, including forced-return exceptions; `last_route.safety_verdict` remains the risk-evidence verdict. `unexecutable_routes` includes invalid approaches, unaffordable fares, paid forced-return fallbacks that would strand the bot, and incomplete/failed plans. `candidate_offset` is the number of candidates taken from the current scan, including its pending candidate; `candidate_count` excludes suppressed approaches. `scans`, `approach_failures`, and `selections` survive rescans and route selection, even when workflow `attempt` resets. `last_route` identifies the last completed candidate validation and its origin, result, evidence, risk verdict, fare, executability, preferred-exit and risk-fallback state. The top-level candidate can already be the next pending validation.

`scan_us` covers world lookup and candidate ingestion/sorting. `route_active_us` sums elapsed validation/search slices, including remote-liquidation continuations; `route_slices` includes pending calls, while `route_validations` counts completed outcomes. `reported_expanded_nodes` sums completed plans' returned metrics, not every expansion in failed transport alternatives. `budget_retry_us` sums requested retry delays; `budget_wait_us` measures wall time from the first denial until admission, or the current record while still denied. Requested delays can overlap; do not add them to observed waiting. Neither elapsed work nor the five-second log throttle is a hard planning latency bound.

### Hunt-selection timing

Candidate records expose `profitability_hint` (`likely_surplus`, `uncertain`, or `not_applicable`) and `economic_coin_gold_per_minute`. The latter discounts gross hunt income using the cheap productive window and twice coarse outbound time. Both are fixed before route validation; they are preferences, not verified net profit. Ordering and pruning use the same key. Unknown price or demand estimates remain uncertain. The pure hunt contracts cover all-uncertain pruning, frozen keys through route and arrival changes, and unchanged recovery safeguards. Positive linear typed demand bounds optimistic XP by routine stock and combat exposure; this ignores travel encounters and rounds outward. Unknown rates retain the full bound, nonlinear health budgets do not tighten it, and changed stock invalidates the planning pass.

Capture a normal selection and group `hunt_planning_slice` events by `server_run_id`, `controller_id`, and `planning_pass`. Each record covers `slices` consecutive admitted `selectHuntRegion` calls. Quiet calls (`route_pending`, route `yield`, and scoring or transport yields) are merged into one record per 5 seconds of the same pass and phase; every other result, including milestones, failures, stale revisions and final selection, closes the record. `hunt_region_scan` progress records for scoring and transport yields are limited to the first per pass and phase, then one per 5 seconds. Counters and times are sums over the merged calls; `max_elapsed_us` is the longest single call and sets `over_10ms`. Budget-denied calls instead emit `hunt_planning_budget` with the requested retry delay, credit/debt, cumulative consumed time and queue depth, at most once per 5 seconds; `suppressed_denials` counts the denials since the previous record. `invalidated_planning_pass`/`invalidated_scoring_revision` identify a replaced pass.

| Fields | Meaning |
| --- | --- |
| `slices`, `elapsed_us`, `max_elapsed_us`, `over_10ms` | Merged calls; their total and longest synchronous time inside `selectHuntRegion`. The 10 ms marker is observational, not a work cap. |
| `setup_us` | Player observation, scan, topology and runtime work construction. |
| `transport_us` | Transport work and completion. |
| `score_us`, `score_completion_us` | Scoring batch; then applying scores, sorting, shortlist and snapshot copies. |
| `evidence_us` | Fixture callbacks, scan/candidate serialization and output, and fixture shortlist work. Planning-session telemetry borrows the session instead of copying its candidate vectors. |
| `route_checks_us`, `route_bookkeeping_us` | Route checks, discovery and observations; then selector setup/final selection, including final selection output. |
| `outbound_route_us`, `depot_route_us`, `supplier_route_us` | Whole route-planner calls, including both walking and NPC alternatives. |
| `walking_us`, `npc_us` | Time spent attempting each alternative, including unsuccessful alternatives. |
| `depot_discovery_us`, `supplier_discovery_us` | Candidate lookup for the corresponding service. |
| `*_checks`, `route_attempts` | Handled route-request turns, including continuations; newly initialized route searches. `depot_unavailable_checks` counts depot requests with no route available to attempt. |
| `route_request_sequence`, `route_yields` | Pending selector request and search continuations. A request keeps its sequence across turns. |
| `route_local_searches`, `route_local_expanded_nodes`, `route_node_limits` | Detailed walking searches, expanded nodes this slice, and exhausted total allowances. A yield is not a node-limit result. |
| `route_topology_queries`, `route_topology_expanded_nodes`, `route_topology_cache_hits` | Coarse topology work and shared source-connectivity reuse. |
| `route_local_connections`, `route_connection_cache_hits` | Detailed transport connection evaluation and reuse within one route request. The legacy `route_coarse_connections` field is zero: discarded coarse estimates are no longer computed. |
| `route_coarse_rejects` | Connections rejected without tile expansion: every endpoint is in the load-time graph, but no supported path connects them. `hunt_route_connection` reports `unreachable` with `fallback_reason: coarse_unreachable`. Map edits require `/reload scripts` to change this verdict. |
| `route_bound_rejects`, `route_risk_rejects`, `route_unknown_connections` | Safe cost/fare-bound pruning, detailed prefixes whose accumulated/peak danger disqualifies every extension, and connections whose reachability remains unknown. `route_local_bound_stops` is retained but unused by hierarchical connections. |
| `route_ordinary_searches`, `route_hierarchy_fallbacks` | Destination-guided ordinary tile searches and failed preferred itineraries entering refinement. A preferred itinerary whose coarse danger estimate and live prefix both exceed the risk budget skips refinement: `hunt_route_connection` reports `node_limit` with `fallback_reason: unsafe_itinerary`. |
| `route_alternate_itineraries`, `route_corridor_searches`, `route_corridor_widenings` | Alternative coarse itineraries found; connected-piece corridor attempts and attempts beyond the initial width. Restricted failures do not establish unreachability. |
| `route_guided_searches`, `route_heuristic_builds`, `route_heuristic_restarts` | Whole-graph target-directed searches/retargets; shortcut-potential acquisitions and restarts caused by changed shortcut geometry. |
| `route_shared_cache_hits`, `route_shared_cache_misses`, `route_source_tree_hits`, `route_incomplete_cache_hits` | Shared successful-segment reuse, segment misses, reusable fallback source trees, and unresolved targets reused without further expansions. A new target does not refill its source tree's allowance; a larger allowance can extend it. Incomplete evidence remains unknown, not proof of unreachability. |
| `route_transport_spendable_gold` | Funds remaining above the minimum final recovery reserve for the last handled route turn. This is a snapshot, not an additive counter. Free transport remains eligible below the reserve. |
| `route_invalidations`, `route_transport_restarts`, `route_transport_restart_limits`, `route_request_restart_limits` | Invalidated request facts, dependent transport rebuilds, and exhausted provider/request-change retries. |
| `route_invalidation_reason`, `route_invalidation_cause`, `route_invalidation_tile_key`, `route_invalidation_journal_delta`, `route_invalidation_watched_tiles` | Which request dependency changed last and the bounded world-change journal evidence. Cosmetic/count-only item updates with unchanged navigation semantics are ignored. Item adds and removes count only for damaging fields, blockers (movable ones included), and passage items such as ground, doors, teleports, floor changes, ladders, rope spots, and shovel holes; corpses, splashes, and loot never invalidate a route. |
| `walking_expanded_nodes`, `npc_returned_expanded_nodes` | Reported plan metrics. NPC counts exclude failed/null attempts and unreported segment searches. |
| `schedule_delay_ms`, `schedule_late_us` | Requested delay before the last merged callback; the largest elapsed time from a controller due time to callback execution. Both are null outside scheduled callbacks. |

Each scored snapshot emits one `hunt_region_candidate_summary` with `candidate_count`, `detailed_count`, and `rejections` counted by `rejection_reason`. Scans of up to 256 candidates emit a `hunt_region_candidate` record for every candidate (`detail: all`). Larger live-map scans emit records only for unrejected candidates (`detail: unrejected`) plus the eight rejected candidates nearest the bot by map distance (`nearest_rejected_count`), so a scan without a usable local hunt still shows why local candidates failed; route validation still records each validated candidate. The `hunt_region_planning` scenario always records every candidate.

Reward goals re-evaluate map rewards every few seconds; `strategy_candidate` and `reward_inspection` repeat a reward only when its record changes. An unchanged skipped `cast_spell` result repeats at most once per minute, with `suppressed_repeats` counting the skipped copies.

`approach_result` records depot, service, sell-loot, and NPC-travel approach outcomes with `caller`, `result` (`waiting`, `retry`, `released`, `rejected`, or `failed`), a stable `reason` (for example `route_unavailable`, `route_blocked`, `navigation_stalled`, `approach_occupied`, `provider_out_of_range`, `provider_moved`, `route_unsafe`, or `route_incomplete`), `npc_id`, and `tile`. The shared tile rules and bounds, and why they were chosen, are in [`playerbot/nav/approach.h`](../server/src/playerbot/nav/approach.h). A validated paid route boards exactly as validated: the route engine returns its walk to the boarding NPC, including ladders, doors, and floor changes, followed by the travel step. Later legs are planned from each arrival. During patrol preflight, known blockers reroute only that walk to the same boarding NPC, and only while the whole itinerary stays within the risk limits; otherwise the preflight walks around them. An unchanged selected outbound plan reports `result: selected_route_reused` before execution; this does not bypass fare, risk, return coverage, or blocked-approach checks. Incomplete patrol planning reports `hunt_region_patrol` with `reason: planning_incomplete`, `attempt`, and `result: retry` or `deferred`. A deferred attempt returns for service with `hunt_region_planning_incomplete`, not an unreachable cooldown. Contract tests cover fresh proofs after restarted work, paid prerequisite invalidation, and bounded incomplete-to-success recovery; those checks do not reproduce a live 4096-turn cap. A patrol preflight without a usable route reports `reason: route_not_reached` with the search `source`, the `route_result`, the `blocked_positions` it avoided, and the walking alternative's result, danger, and `walking_risk_accepted`. A step that lands somewhere other than planned reports `result: step_mismatch` with its `action`, `direction`, `item_id`, `target`, `expected`, and `actual` position, plus a `cause` read from the target tile afterwards: `monster`, `player`, `npc` (with the creature's name as `blocker`), `tile_blocked` (with the blocking item ID), `landing_mismatch` for a floor change or tool step, or `cleared` when nothing blocks the tile any more. A floor change that lands within one tile of the predicted landing on the expected floor reports `cause: landing_offset` with `step_failures: 0`; it is not a failure, and the route is replanned from the actual tile. Each later leg of a validated patrol trip reports `result: patrol_leg_continued` with its `steps`, `fare`, `blocked_positions`, and `continuations` count. When the ordinary planner cannot continue the trip, `result: replan_requested` records the blocked tiles, `failed_target`, `movement_result`, step failures, and the `continuation` rejection (for example `leg_unreached`, `unvalidated_travel_offer`, `fare_above_validated`, `leg_unsafe`, `return_unvalidated`, or `continuation_limit`); the next preflight keeps paid travel and routes its executable approach around those tiles. The same rejection after an interruption reports `result: patrol_trip_revalidated`. Before the hunt area, repeated step failures or oscillation report `result: transit_blocked` with the last `cause`, `blocker`, and `stalled_ms`, then retry the leg. A `hunt_region_patrol` skip records `in_transit`, `stalled_ms`, `step_failure_cause`, and `blocker`; a transit skip after the stall limit has `reason: transit_stalled`. Each `summary` includes `hunt_aborts`, a cumulative count of hunts ended by patrol failure, keyed by reason and step-failure cause (for example `transit_stalled/monster`). A walk above the risk tolerance stays `node_limit` while paid alternatives remain unexplored.

NPC service route checks emit `service_route_restarted` when they discard search work: `source: route_engine` carries the same invalidation reason, cause and journal fields, and `source: service` names the changed request input (`origin`, `destination`, `provider`, `reserve`, or `economy`).

Sum slice `elapsed_us` and compare it with `hunt_region_scan.decision_latency_us`. The difference is **not** all scheduler lag: it includes requested waits and other work between calls. Scheduler lateness includes posting/queueing and earlier dispatcher tasks, but not pre-selection work in the current callback. Fallback retries request `SCHEDULER_MINTICKS` (50 ms). Unfinished route computation uses a shorter continuation delay because it already yields bounded work; this is not a movement or item-use cooldown. The scheduler does not clamp the delay and starts its timer after processing the posted event.

Route-alternative, route-stage and discovery timings are **nested within** `route_checks_us`; do not add them to the phase totals. Sum continuation slices for complete route costs. `route_attempts` is no longer the number of calls to the resumable adapter: most calls resume an existing request. Transport-label connection caches remain request-local; ordinary segment and danger-sample caches are shared and bounded. Timings measure elapsed time, not CPU time. `elapsed_us` excludes its own slice serialization/output and any subsequent terminal stop, and does not measure the full `navigate` task. Microsecond rounding can slightly reduce summed phase totals. Existing `hunt_region_scan.scoring_time_us` retains its narrower meaning. Focused fixtures do not establish normal live-world timing.

Candidate `topology_reachable` and `topology_travel_steps` describe coarse walking reachability, not NPC transport. A selected hunt may have `false`/zero there if its outbound NPC route is validated; assertions must not require a walking-only winner.

`hunt_route_connection` records one completed walking/NPC connection that failed, used a fallback, or expanded at least 10,000 nodes; ordinary successes appear only in slice counters. Each event contains the requested target count and up to eight targets, source, last reached position (`to`), result, expanded nodes, successful-segment cache hits, incomplete-result reuse, fallback reason and accumulated active time. Use it to distinguish expensive successes from exhausted alternatives. `alternate_itineraries`, `corridor_searches`, `corridor_radius`, `unrestricted_fallback` and `heuristic_restarts` identify the refinement stages used by that connection. It excludes scheduling waits and is nested in slice timings. A connection that expands no tiles, such as a `coarse_unreachable` verdict or a cache hit, is logged once per route request and fallback reason; slice counters such as `route_coarse_rejects` count the rest.

The planning-budget contract runs ten synthetic concurrent requesters under a virtual clock and checks fairness and aggregate debt accounting. It is not a live ten-bot benchmark. For live comparisons, keep the same seeded character and compare candidate identities/eligibility, route outcomes, expanded nodes, active work, end-to-end latency and scheduler lateness. Do not interpret a faster run caused by fewer resolved candidates as an unconditional improvement.

## Server smoke test

For server, infrastructure, or cross-stack changes:

```powershell
docker compose -f server/compose.yaml config --quiet
docker compose -f server/compose.yaml up --build --detach
docker compose -f server/compose.yaml logs --tail 200 playerbot-setup server
```

Confirm MariaDB is healthy, the map loads, the server reports online, and `127.0.0.1:7171` and `127.0.0.1:7172` accept connections. `playerbot-setup` must exit successfully, exactly one valid registration must exist for each of `Bot One` through `Bot Six`, and server JSONL must contain an `online` playerbot lifecycle event for each distinct GUID/controller in the same server run. Activation is staggered, so the server-online banner can precede the later bots' online events. Fresh Paladins are level 8, vocation 3, with distance 40, and fresh mages are level 8 (vocation 1 Sorcerer, vocation 2 Druid); check exact seed values before starting the server, since normal gameplay changes them.

The [`Server CI`](../.github/workflows/server-ci.yml) workflow's `server-smoke` job performs this fresh-stack check for `server/**` and workflow changes. It does not execute gameplay actions.

## Roster provisioning and lifecycle

```powershell
pwsh -File scripts/test-playerbot-provisioning.ps1
pwsh -File scripts/test-playerbot-multibot.ps1
```

The provisioning check uses an isolated, disposable database-only Compose project. It checks all six seeds and loadouts, idempotence, preservation of progressed Paladin stats and inventory, rejection of SQL errors or conflicting identities, and the one-/two-bot fixture rosters.

The multibot check deliberately keeps only the two Knights to cover independent lifecycle, interactions, login protection, and persistence without changing its controlled scenarios. It requires Python 3 and OpenSSL, owns the disposable `angelion` stack, and refuses existing containers. Persistence restarts use `--no-deps` to avoid provisioning changes.

Use `-Case shared_npc` or another listed case for a targeted check, `-SkipBuild` with a current image, and `-KeepStack` to retain the final case. Logs go to `artifacts/playerbot-multibot/` or `-ArtifactsPath`.

## Passage traffic

```powershell
pwsh -File scripts/test-playerbot-traffic.ps1 -SimulationSpeed 0
```

The traffic check seeds Bot One through Bot Four (two Knights, two Paladins) and places them on an isolated synthetic passage built by [`playerbot_traffic.lua`](../server/tests/playerbot_traffic.lua). Case `jam` reproduces the Ebenizer bank jam: one bot leaves a one-tile dead end while three others queue behind each other to enter it. Case `head_on` meets two bots in a five-tile corridor between two rooms. Each case passes only when every bot reaches its goals within the game-time deadline, no controller stops, at least one bot gives way (three in `jam`), and no bot averages more than `-MaximumDecisionRate` decisions per game second. Logs go to `artifacts/playerbot-traffic/` or `-ArtifactsPath`. The [traffic contracts](../server/tests/playerbottraffic_contracts.cpp) cover the passage rule and the same layouts without Docker; `lua scripts/test-playerbot-traffic-fixture.lua` checks the fixture setup, verifier, and its goals against `fixture_driver.cpp`.

### Contract-only vs. live coverage boundaries

Gameplay waits (`Wait-ForLog`, `Wait-ForLatestServerGenerationLog`, `Wait-ForPlayerbotEvent`, `Wait-ForPlayerbotEventCount`) fail fast on any `adversity_wait` `started` event unless the scenario explicitly opts in with `-AllowAdversityWait` (`adaptive_challenge`, `combat_readiness_missing_weapon`, `equipment_purchase_spear`, `monster_blocker_unclearable`), so unexpected rests fail immediately rather than burning the scenario timeout.

The following branches have pure C++ contract coverage and are deliberately not duplicated as separate live fixtures:

- **Service-trip give-way:** shares `PlayerBotTrafficAwareness` inside `processNavigation` with the live `jam` and `head_on` passage fixtures (which run at both `-SimulationSpeed 0` and real-time `-SimulationSpeed 1`).
- **Shop congestion retry and provider preference:** the 1–30 s retry ladder and 120 s alternate-provider preference are covered by `playerbotservicerouteretry_contracts`.
- **Distant depot-rest approach branches:** local depot arrival (`adaptive_challenge`, `combat_readiness_missing_weapon`) and creature-blocked depot rest (`monster_blocker_unclearable`) are covered live; the 10-minute approach timeout, paid-route fallback (`paid_route`), missing-depot fallback (`no_reachable_depot`), and route-unavailable fallback (`route_unavailable`) are covered by `playerbotadversitywait_contracts`.
- **Travel-safety coordinator deferral branch:** raid withdrawal, recovery, trapped combat, and unarmed escape are covered live under `-RaidTravel`; the turn-gate hysteresis, withdrawal streak window, and deferral-branch healing pass (`playerBotAdvanceTravelSafetyTurn` / `playerBotProcessTravelSafetyDeferral`) are covered by `playerbottravelsafety_contracts`.

For the non-destructive network check against an already-running normal stack:

```sh
python scripts/test-playerbot-login.py
```

This checks human login/logout and bot takeover rejection with the local defaults, not graphical-client gameplay. `--self-test` checks the packet codec and local public-key extraction without connecting.

For observations, group telemetry by server run and controller. Summary counters are cumulative: use differences within each controller segment, not a sum of every summary.

## Gameplay suite

Existing gameplay and connectionless overlays require a single-bot database and seed only Bot One. The gameplay driver restores that baseline before each scenario, recreates the server, and asserts against streamed JSONL telemetry:

```powershell
pwsh -File scripts/test-playerbot-gameplay.ps1
```

With no selection arguments, this runs the full suite: the baseline hunt/service cycle and all focused subsystem scenarios. Supplying subsystem switches without `-Focused` still runs the full suite. Use `-Focused` with the smallest switch set matching the change, or `-Scenario <name>` for exact selection; do not combine those selection modes. A passing scenario means its controlled setup reached the required telemetry and state assertions before timeout. It does not mean a normal character will reach that state unaided, repeat it indefinitely, or progress reliably across the real map.

The normal console output shows build/scenario phases, timings, and results. Use `-Verbose` when Compose lifecycle detail is needed. On a scenario failure, the reported artifact directory contains complete Compose command output, retained and streamed server logs, unfiltered playerbot JSONL evidence, container restart/exit/OOM state, Compose status, and failure metadata. Do not pipe the stored JSONL through summary filters: hunt candidate detail and startup events are part of the evidence.

For a normal-stack observation, shorten hunts only when useful, recreate the server, and inspect `goal_*`, `action_result`, `hunt_*`, `navigation_progress`, `summary`, and `terminal` JSONL events. Focused tests prove deterministic transitions; use 20–60 minute hunts to evaluate repeated combat, service, recovery, planner retries, and telemetry volume. For bounded agent diagnostics, start with `docker compose -f server/compose.yaml logs --tail 200 server`; increase the tail only for a specific missing interval, and save the complete JSONL source when it is test evidence. Do not report a fixture or short smoke run as proof of sustained progression.

### Accelerated runs

`SIMULATION_SPEED` (config key `simulationSpeed`) sets game time per wall time: `1` is real time and the default, `N` (`1`–`1000`) runs N times faster, and `0` runs as fast as the dispatcher thread allows. When speed is not `1`, the dispatcher logs the effective game-to-wall rate every 30 wall seconds (`[Info - GameClock] Simulation rate: ...`) so CPU ceilings or wall-clock livelocks are visible. The gameplay driver passes it as `-SimulationSpeed` and defaults to `0`; pass `-SimulationSpeed 1` for real-time or client timing parity. Scenario timeouts are wall seconds tuned for accelerated runs. The driver also fails a scenario once the game time that passes while it waits exceeds `-GameTimeoutFactor` (default `25`) times that timeout, so a stalled bot at speed `0` fails in seconds instead of after the full wall timeout. Each `RESULT` line reports `waited_game_s`; recheck the factor if a passing scenario approaches the limit. For a development stack, set it in the Compose environment:

```sh
SIMULATION_SPEED=0 docker compose -f server/compose.yaml up --detach
```

Everything a player could observe as elapsed time follows the game clock: `OTSYS_TIME()`, scheduler delays, persisted login, skull and house timestamps, Lua `os.time()`/`os.date()`, playerbot cooldowns and timeouts, and the telemetry `ts` field. CPU measurements (`*_us` telemetry, planning slices) stay on wall time. In unbounded mode, game time only advances to the next scheduled event, so a synchronous task takes no game time. Offloaded planning is the exception: while a worker plans, game time may advance by up to 20 ms per additional registered bot, up to 2 s, or 200 ms when transient danger is near. Runs with several bots therefore depend on host speed and are not repeatable step for step.

Limits of accelerated runs:

- Speed is bounded by dispatcher CPU, mostly playerbot planning. Historical single-thread four-bot runs averaged about 3x real time (#281, #282); multi-core walk offloading (`PLAYERBOT_PLANNER_THREADS`) and routing caches increase unbounded throughput substantially. Measure throughput with the [scale benchmark](#scale-benchmarks).
- The playerbot planning budget is unmetered, because it protects client latency in real time. Planning therefore costs no game time, which makes accelerated runs slightly optimistic.
- Unbounded mode rejects game client logins. At speed N, the server sends clients N times the creature speed, a beat divided by N, and accepts N times `maxPacketsPerSecond`, so walking stays in time. The Skills window therefore shows N times the real speed. Effects, missiles, and other client animations still play at normal speed, and player reaction time does not scale. With four bots running, client walking keeps up to about 3x and degrades at 4x, where the dispatcher saturates.
- Time-of-day globalevents, such as the daily server save, do not run when the speed is not `1`.
- A verifier poll returns events up to the poll, which can be many game seconds after the awaited event. Bound assertions by event `sequence` or `ts`, not by poll timing.

### Scale benchmarks

Use `python scripts/bench-playerbot-scale.py` for multi-bot accelerated throughput and RSS measurements. By default it uses Compose project `angelion` with ports 7171/7172, and it deletes that project's stack, volumes included, before it starts. Do not run it alongside a development stack or the gameplay driver. The harness streams logs continuously from startup so Docker log rotation cannot drop early events; pass `--log-out <path>` to save the full playerbot JSONL stream for long runs, and `--self-test` to check the offline log tracker.

To run several benchmarks at once, for example to compare two checkouts, give each run its own `--project` and pass `--no-ports`. The first run of a new project needs `--build`. Add `--cpuset` to give each server its own CPUs, so the runs do not compete for CPU time. Use measurement windows of 10 minutes or more for speed comparisons; short windows vary widely between runs.

### Long-running stack checks

The development server runs continuously, so there is no run boundary to analyze. Each bot's once-per-minute `summary` reports `idle_seconds`: time since the bot last moved, had a combat target, or had a search pending. `planning` names that search (`hunt`, `sell_loot`, or `route`) or is `null`. Planning pauses are expected and do not count as idle. `planning: "depot"` labels depot discovery, which still counts as idle because it can cycle (select a locker, fail, rescan) without end. Events carry `server_run_id`, so restarts stay distinguishable. Docker keeps a rolling log window; recreating the container discards it.

```sh
logs() { docker compose -f server/compose.yaml logs --no-log-prefix --since "${1:-2h}" server | jq -cR 'fromjson? | select(.component == "playerbot")'; }
# Bots idle for 3+ minutes, with their objective and position.
logs 6h | jq -c 'select(.event == "summary" and .idle_seconds >= 180) | {ts, bot, idle_seconds, goal, activity, position}'
# Most frequent navigation failures and step-mismatch causes.
logs 6h | jq -r 'select(.event == "navigation_progress") | [.bot, .result, .reason // .cause // ""] | @tsv' | sort | uniq -c | sort -rn | head
# Approach failures by caller and reason.
logs 6h | jq -r 'select(.event == "approach_result" and .result == "failed") | [.caller, .reason] | @tsv' | sort | uniq -c
# Completed objective cycles.
logs 6h | jq -r 'select(.event == "objective_transition") | [.ts, .bot, .from, .to, .reason] | @tsv'
```

## Client compatibility

Client runtime or cross-stack compatibility work requires `pwsh -File scripts/bootstrap-client.ps1`; server-only checks do not require client assets or a local Linux client build.

For protocol or gameplay-facing client changes, manually test:

- login and character selection;
- movement and tile updates;
- containers, inventory, books, and writable items;
- NPC conversation and trade;
- use-with actions;
- combat and death;
- logout and persistence.

Watch both logs for parser errors, unknown opcodes, restart loops, and runaway memory use. A successful login alone proves nothing beyond login. Use a human-controlled character on `admin` / `admin` for manual checks; do not attempt to take control of any registered bot.
