function Add-ComposeCommandLog {
    param(
        [string[]]$Arguments,
        [object[]]$Output,
        [int]$ExitCode
    )

    $commandArguments = @($script:composeArguments) + @($Arguments)
    [void]$script:composeCommandLogBuffer.AppendLine("`$ docker $($commandArguments -join ' ')")
    foreach ($line in $Output) {
        [void]$script:composeCommandLogBuffer.AppendLine("$line")
    }
    [void]$script:composeCommandLogBuffer.AppendLine("[exit $ExitCode]")
}

function Invoke-RawCompose {
    param([Parameter(ValueFromRemainingArguments)][string[]]$Arguments)

    $output = @(& docker @composeArguments @Arguments 2>&1)
    $exitCode = $LASTEXITCODE
    Add-ComposeCommandLog -Arguments $Arguments -Output $output -ExitCode $exitCode
    Write-Verbose "docker compose $($Arguments -join ' ')"
    foreach ($line in $output) {
        Write-Verbose "$line"
    }
    if ($exitCode -ne 0) {
        foreach ($line in $output) {
            Write-Host "$line"
        }
        throw "docker compose failed with exit code ${exitCode}: $($Arguments -join ' ')"
    }
}

function Stop-ServerLogFollower {
    try {
        if ($script:serverLogProcess) {
            try {
                if (-not $script:serverLogLimitExceeded) { Update-ServerLogs }
            } finally {
                if (-not $script:serverLogProcess.HasExited) {
                    $script:serverLogProcess.Kill($true)
                    $script:serverLogProcess.WaitForExit()
                }
                # Drain completed lines after exit, but not indefinitely or beyond budget.
                $drainClock = [System.Diagnostics.Stopwatch]::StartNew()
                while (-not $script:serverLogLimitExceeded -and $drainClock.ElapsedMilliseconds -lt 2000 -and
                    (($script:serverLogOutputTask -and $script:serverLogOutputTask.IsCompleted) -or
                     ($script:serverLogErrorTask -and $script:serverLogErrorTask.IsCompleted))) {
                    Update-ServerLogs
                }
            }
        }
    } finally {
        $script:serverLogProcess = $null
        $script:serverLogOutputTask = $null
        $script:serverLogErrorTask = $null
    }
}

function Reset-ServerLogCollection {
    # Replace rather than Clear: StringBuilder and List retain their peak capacity.
    $script:serverLogBuffer = [System.Text.StringBuilder]::new()
    $script:serverLogLines = [System.Collections.Generic.List[string]]::new()
    $script:serverPlayerbotEvents = [System.Collections.Generic.List[object]]::new()
    $script:serverLogBytes = 0L
    $script:serverLogLimitExceeded = $false
}

function Start-ServerLogFollower {
    Stop-ServerLogFollower

    # Docker's receive timestamps anchor game-time accounting to wall time; see
    # Add-FollowedServerLogLine.
    $arguments = @($composeArguments) + @("logs", "--follow", "--no-log-prefix", "--timestamps")
    if ($script:serverLogSinceUtc) {
        $arguments += @("--since", $script:serverLogSinceUtc.ToString("o"))
    }
    $arguments += "server"
    $startInfo = [System.Diagnostics.ProcessStartInfo]::new()
    $startInfo.FileName = "docker"
    $startInfo.UseShellExecute = $false
    $startInfo.RedirectStandardOutput = $true
    $startInfo.RedirectStandardError = $true
    foreach ($argument in $arguments) {
        [void]$startInfo.ArgumentList.Add($argument)
    }

    $script:serverLogProcess = [System.Diagnostics.Process]::new()
    $script:serverLogProcess.StartInfo = $startInfo
    if (-not $script:serverLogProcess.Start()) {
        throw "Could not start the server log follower."
    }
    $script:serverLogOutputTask = $script:serverLogProcess.StandardOutput.ReadLineAsync()
    $script:serverLogErrorTask = $script:serverLogProcess.StandardError.ReadLineAsync()
}

# Bound both retained UTF-8 log data and each poll. The buffer and line index
# share text with assertions; neither a hot producer nor a long wait may grow forever.
$script:serverLogMaxBytes = 128MB
$script:serverLogPollMaxLines = 256
$script:serverLogPollMaxMilliseconds = 50

function Add-ServerLogLine {
    param([string]$Line)

    if ($script:serverLogLimitExceeded) {
        throw "Server log capture exceeded $($script:serverLogMaxBytes / 1MB) MiB; partial logs are in failure artifacts."
    }
    $lineBytes = [System.Text.Encoding]::UTF8.GetByteCount($Line) + 1
    if ($script:serverLogBytes + $lineBytes -gt $script:serverLogMaxBytes) {
        $script:serverLogLimitExceeded = $true
        throw "Server log capture exceeded $($script:serverLogMaxBytes / 1MB) MiB; partial logs are in failure artifacts."
    }
    $script:serverLogBytes += $lineBytes
    [void]$script:serverLogBuffer.AppendLine($Line)
    [void]$script:serverLogLines.Add($Line)
    if (-not $Line.StartsWith('{') -or
        $Line -match '"event"\s*:\s*"(hunt_region_candidate|hunt_planning_slice|hunt_planning_budget|hunt_route_connection)"' -or
        ($Line -match '"event"\s*:\s*"hunt_region_scan"' -and $Line -match '"phase"\s*:\s*"(candidate|slice)"')) {
        # Verbose events remain in the raw logs and are parsed by generic waits
        # on demand, but need not be retained as thousands of PSCustomObjects.
        return
    }
    try {
        $event = $Line | ConvertFrom-Json
        if ($event.component -eq "playerbot") {
            [void]$script:serverPlayerbotEvents.Add($event)
        }
    }
    catch {
        # Non-JSON output is retained in the raw diagnostic buffer.
    }
}

# Scenario timeouts are tuned in wall seconds at accelerated speed. A stalled
# bot at -SimulationSpeed 0 burns game time thousands of times faster than an
# active one, so a scenario also fails once the game seconds that pass while the
# driver waits exceed -GameTimeoutFactor times its timeout. Only events Docker
# received after a wait began count: game time that passes while the driver
# asserts or restarts services is not charged.
function Reset-ScenarioGameClock {
    $script:scenarioGameSeconds = 0.0
    $script:waitStartedUtc = $null
    $script:waitGameFirst = $null
    $script:waitGameLatest = $null
    $script:waitGameRun = $null
}

function Close-WaitGameSegment {
    if ($null -ne $script:waitGameFirst) {
        $script:scenarioGameSeconds += ($script:waitGameLatest - $script:waitGameFirst).TotalSeconds
    }
    $script:waitGameFirst = $null
    $script:waitGameLatest = $null
    $script:waitGameRun = $null
}

function Start-ScenarioWait {
    Close-WaitGameSegment
    $script:waitStartedUtc = [DateTime]::UtcNow
}

function Stop-ScenarioWait {
    Close-WaitGameSegment
    $script:waitStartedUtc = $null
}

function Get-ScenarioGameSeconds {
    $open = if ($null -ne $script:waitGameFirst) { ($script:waitGameLatest - $script:waitGameFirst).TotalSeconds } else { 0.0 }
    return $script:scenarioGameSeconds + $open
}

function Get-ScenarioGameBudgetSeconds {
    if (-not $script:GameTimeoutFactor -or $script:GameTimeoutFactor -le 0) { return $null }
    return $script:currentWaitTimeoutSeconds * $script:GameTimeoutFactor
}

function Test-ScenarioWaitExpired {
    if ([DateTime]::UtcNow -ge $script:currentScenarioDeadline) { return $true }
    $budget = Get-ScenarioGameBudgetSeconds
    return $null -ne $budget -and (Get-ScenarioGameSeconds) -ge $budget
}

function Add-FollowedServerLogLine {
    param([string]$Line)

    # "<RFC 3339 nanoseconds>Z <line>"; .NET parses at most 7 fractional digits.
    if ($Line -notmatch '^(\d{4}-\d\d-\d\dT\d\d:\d\d:\d\d(?:\.\d{1,7})?)\d*Z (.*)$') {
        Add-ServerLogLine -Line $Line
        return
    }
    $receivedUtc = [DateTime]::Parse("$($Matches[1])Z", [Globalization.CultureInfo]::InvariantCulture,
        [Globalization.DateTimeStyles]::AdjustToUniversal)
    $Line = $Matches[2]
    if ($null -ne $script:waitStartedUtc -and $receivedUtc -ge $script:waitStartedUtc -and
        $Line -match '"ts":"([^"]+)".*?"server_run_id":"([^"]+)"') {
        $gameTime = [DateTime]::Parse($Matches[1], [Globalization.CultureInfo]::InvariantCulture,
            [Globalization.DateTimeStyles]::AdjustToUniversal)
        if ($Matches[2] -ne $script:waitGameRun) {
            # A restarted server has its own clock; charge only time within each run.
            Close-WaitGameSegment
            $script:waitGameRun = $Matches[2]
            $script:waitGameFirst = $gameTime
            $script:waitGameLatest = $gameTime
        } elseif ($gameTime -gt $script:waitGameLatest) {
            $script:waitGameLatest = $gameTime
        }
    }
    Add-ServerLogLine -Line $Line
}

function Update-ServerLogs {
    if ($script:serverLogLimitExceeded) {
        throw "Server log capture exceeded $($script:serverLogMaxBytes / 1MB) MiB; partial logs are in failure artifacts."
    }
    $clock = [System.Diagnostics.Stopwatch]::StartNew()
    $lines = 0
    while ($lines -lt $script:serverLogPollMaxLines -and $clock.ElapsedMilliseconds -lt $script:serverLogPollMaxMilliseconds) {
        $stream = if ($script:serverLogOutputTask -and $script:serverLogOutputTask.IsCompleted) {
            'Output'
        } elseif ($script:serverLogErrorTask -and $script:serverLogErrorTask.IsCompleted) {
            'Error'
        } else {
            break
        }
        $task = if ($stream -eq 'Output') { $script:serverLogOutputTask } else { $script:serverLogErrorTask }
        $line = $task.GetAwaiter().GetResult()
        if ($stream -eq 'Output') {
            $script:serverLogOutputTask = if ($null -eq $line) { $null } else { $script:serverLogProcess.StandardOutput.ReadLineAsync() }
        } else {
            $script:serverLogErrorTask = if ($null -eq $line) { $null } else { $script:serverLogProcess.StandardError.ReadLineAsync() }
        }
        if ($null -ne $line) {
            Add-FollowedServerLogLine -Line $line
            ++$lines
        }
    }
}

function Reset-ScenarioStack {
    Stop-ServerLogFollower
    Reset-ServerLogCollection
    $script:serverLogSinceUtc = $null
    $script:minimumServerOnlineEvents = 0

    $firstScenario = -not $script:testStackInitialized
    if ($firstScenario) {
        Invoke-RawCompose down --volumes --remove-orphans
        Invoke-RawCompose up --detach --wait --wait-timeout 120 database
        $script:testStackInitialized = $true
    }
    else {
        Invoke-RawCompose rm --stop --force server
    }

    # On the first scenario MariaDB just initialized 01-schema/02-god/03-local-characters;
    # on subsequent scenarios truncate tables in one session instead of DROP/CREATE DDL.
    $resetCommand = if ($firstScenario) {
        @'
set -eu
export MYSQL_PWD="angelion-root"
mariadb --host=localhost --user=root angelion < /test-schema/04-playerbots.sql
'@
    }
    else {
        @'
set -eu
export MYSQL_PWD="angelion-root"
tables="$(mariadb --host=localhost --user=root --batch --skip-column-names -e "SELECT table_name FROM information_schema.tables WHERE table_schema = 'angelion' AND table_type = 'BASE TABLE';")"
{
    printf 'SET FOREIGN_KEY_CHECKS = 0;\n'
    for table in $tables; do
        printf 'TRUNCATE TABLE `%s`;\n' "$table"
    done
    printf "INSERT INTO server_config (config, value) VALUES ('db_version', '29'), ('motd_hash', ''), ('motd_num', '0'), ('players_record', '0');\n"
    printf 'SET FOREIGN_KEY_CHECKS = 1;\n'
    cat /docker-entrypoint-initdb.d/02-god.sql
    printf '\n'
    cat /docker-entrypoint-initdb.d/03-local-characters.sql
    printf '\n'
    cat /test-schema/04-playerbots.sql
    printf '\n'
} | mariadb --host=localhost --user=root angelion
'@
    }
    $botCount = & docker @composeArguments exec -T database sh -c ($resetCommand + "`n" + @'
mariadb --host=localhost --user=angelion --password=angelion --batch --skip-column-names angelion -e "
SELECT COUNT(*) FROM player_bots
JOIN players ON players.id = player_bots.player_id
JOIN accounts ON accounts.id = players.account_id
WHERE players.name = 'Bot One' AND accounts.name = 'bot-one' AND players.deletion = 0;"
'@)
    if ($LASTEXITCODE -ne 0 -or "$botCount".Trim() -ne "1") {
        throw "Could not restore the gameplay test database baseline (botCount=$botCount)."
    }

    if (-not (& docker @composeArguments ps --all --quiet playerbot-setup)) {
        Invoke-RawCompose up --detach playerbot-setup
        $setupContainer = & docker @composeArguments ps --all --quiet playerbot-setup
        $setupExitCode = & docker wait $setupContainer
        if ($LASTEXITCODE -ne 0 -or $setupExitCode -ne "0") {
            throw "Playerbot provisioning validation failed."
        }
    }
}

function Require-NewServerGeneration {
    $script:minimumServerOnlineEvents = @($script:serverPlayerbotEvents | Where-Object {
        $_.event -eq "lifecycle" -and $_.status -eq "online"
    }).Count + 1
    $script:serverLogSinceUtc = [DateTime]::UtcNow
}

function Invoke-Compose {
    param([Parameter(ValueFromRemainingArguments)][string[]]$Arguments)

    if (($Arguments -join ' ') -eq "down --volumes --remove-orphans") {
        Reset-ScenarioStack
        return
    }

    if ($Arguments.Count -ge 2 -and $Arguments[0] -in @("stop", "rm") -and $Arguments -contains "server") {
        Stop-ServerLogFollower
    }
    if (($Arguments -join ' ') -eq "up --detach") {
        $script:serverLogSinceUtc = [DateTime]::UtcNow
        Invoke-RawCompose up --no-deps --detach server
        Start-ServerLogFollower
        return
    }
    if (($Arguments -join ' ') -eq "up --detach server") {
        Require-NewServerGeneration
        Invoke-RawCompose up --no-deps --detach server
        Start-ServerLogFollower
        return
    }
    if ($Arguments.Count -gt 0 -and $Arguments[0] -eq "up" -and $Arguments -contains "server") {
        Require-NewServerGeneration
        Invoke-RawCompose @Arguments
        Start-ServerLogFollower
        return
    }
    Invoke-RawCompose @Arguments
}

function Get-ServerLogs {
    if (-not $script:serverLogProcess) {
        Start-ServerLogFollower
    }
    Update-ServerLogs
    return $script:serverLogBuffer.ToString().TrimEnd("`r", "`n")
}

function Get-OnlineBotCount {
    $query = "SELECT COUNT(*) FROM players_online JOIN players ON players.id = players_online.player_id WHERE players.name = 'Bot One';"
    $output = & docker @composeArguments exec -T database mariadb --host=database --user=angelion --password=angelion --skip-column-names angelion -e $query
    if ($LASTEXITCODE -ne 0) {
        throw "Could not query Bot One's online state."
    }
    return [int]($output | Select-Object -Last 1)
}

function Invoke-DatabaseScalar {
	param([string]$Query)

	$output = & docker @composeArguments exec -T database mariadb --host=database --user=angelion --password=angelion --skip-column-names angelion -e $Query
	if ($LASTEXITCODE -ne 0) {
		throw "Database query failed."
	}
	return [int]($output | Select-Object -Last 1)
}

function Invoke-DatabaseCommand {
	param([string]$Query)

	& docker @composeArguments exec -T database mariadb --host=database --user=angelion --password=angelion angelion -e $Query
	if ($LASTEXITCODE -ne 0) {
		throw "Database command failed."
	}
}

function Throw-WaitTimeout {
	param([string]$Message)

	$status = & docker @composeArguments ps --all 2>&1
	$tail = if ($script:serverLogLines.Count) {
		($script:serverLogLines[[Math]::Max(0, $script:serverLogLines.Count - 80)..($script:serverLogLines.Count - 1)]) -join "`n"
	} else { "Server logs unavailable." }
	$gameBudget = Get-ScenarioGameBudgetSeconds
	$gameLimit = if ($null -eq $gameBudget) { "no game-time limit" } else { "game-time limit $gameBudget s" }
	$budget = "wall timeout $currentWaitTimeoutSeconds s; $gameLimit; game seconds used while waiting $([Math]::Round((Get-ScenarioGameSeconds), 1))"
	throw [System.TimeoutException]::new("$Message`n$budget`nScenario: $currentScenario`n--- compose status ---`n$($status -join "`n")`n--- server log tail ---`n$tail")
}

function Assert-NoUnexpectedAdversityWaitLine {
    param([string]$Line)

    if ($script:allowScenarioAdversityWait) { return }
    if ($Line -match '"component"\s*:\s*"playerbot"' -and
        $Line -match '"event"\s*:\s*"adversity_wait"' -and
        $Line -match '"phase"\s*:\s*"started"') {
        $reason = if ($Line -match '"reason"\s*:\s*"([^"]+)"') { $Matches[1] } else { 'unknown' }
        throw "Unexpected adversity_wait (reason=$reason) in scenario $currentScenario."
    }
}

function Wait-ForLog {
    param([string]$Pattern)

    $nextLine = 0
    Start-ScenarioWait
    try {
    while (-not (Test-ScenarioWaitExpired)) {
        if (-not $script:serverLogProcess) {
            Start-ServerLogFollower
        }
        Update-ServerLogs
        $onlineEvents = @($script:serverPlayerbotEvents | Where-Object {
            $_.event -eq "lifecycle" -and $_.status -eq "online"
        }).Count
        if ($onlineEvents -lt $script:minimumServerOnlineEvents) {
            Start-Sleep -Milliseconds 100
            continue
        }
        while ($nextLine -lt $script:serverLogLines.Count) {
            $line = $script:serverLogLines[$nextLine++]
            if ($line -match $Pattern) {
                return Get-ServerLogs
            }
            Assert-NoUnexpectedAdversityWaitLine -Line $line
        }
        Start-Sleep -Milliseconds 100
    }
	Throw-WaitTimeout "Timed out waiting for server log pattern: $Pattern"
    } finally { Stop-ScenarioWait }
}

function Wait-ForLatestServerGenerationLog {
    param([string]$Pattern)

    Start-ScenarioWait
    try {
    while (-not (Test-ScenarioWaitExpired)) {
        # A restart keeps prior output for combined-generation assertions. The
        # online-event minimum prevents an old pass marker from satisfying this wait.
        $logs = Get-LatestServerGenerationLogs -Logs (Get-ServerLogs)
        if ($logs -match $Pattern) {
            return $logs
        }
        if (-not $script:allowScenarioAdversityWait -and $logs) {
            foreach ($line in ($logs -split "`r?`n")) {
                Assert-NoUnexpectedAdversityWaitLine -Line $line
            }
        }
        Start-Sleep -Milliseconds 100
    }
    Throw-WaitTimeout "Timed out waiting for latest server generation pattern: $Pattern"
    } finally { Stop-ScenarioWait }
}

function Wait-ForPlayerbotEvent {
    param([scriptblock]$Predicate)

    $nextEvent = 0
    Start-ScenarioWait
    try {
    while (-not (Test-ScenarioWaitExpired)) {
        if (-not $script:serverLogProcess) {
            Start-ServerLogFollower
        }
        Update-ServerLogs
        while ($nextEvent -lt $script:serverLogLines.Count) {
            $line = $script:serverLogLines[$nextEvent++]
            if (-not $line.StartsWith('{')) { continue }
            try { $event = $line | ConvertFrom-Json } catch { continue }
            if ($event.component -eq 'playerbot' -and @($event | Where-Object $Predicate).Count -gt 0) {
                return Get-ServerLogs
            }
            Assert-NoUnexpectedAdversityWaitLine -Line $line
        }
        Start-Sleep -Milliseconds 100
    }
	Throw-WaitTimeout "Timed out waiting for a playerbot event."
    } finally { Stop-ScenarioWait }
}

function Wait-ForPlayerbotEventCount {
    param(
        [string]$Action,
        [int]$Count
    )

    $nextEvent = 0
    $matchingEvents = 0
    Start-ScenarioWait
    try {
    while (-not (Test-ScenarioWaitExpired)) {
        if (-not $script:serverLogProcess) {
            Start-ServerLogFollower
        }
        Update-ServerLogs
        while ($nextEvent -lt $script:serverLogLines.Count) {
            $line = $script:serverLogLines[$nextEvent++]
            if (-not $line.StartsWith('{')) { continue }
            try { $event = $line | ConvertFrom-Json } catch { continue }
            if ($event.component -eq 'playerbot' -and $event.event -eq "action_result" -and $event.action -eq $Action -and $event.result -eq "reached") {
                ++$matchingEvents
                if ($matchingEvents -ge $Count) {
                    return Get-ServerLogs
                }
            }
            Assert-NoUnexpectedAdversityWaitLine -Line $line
        }
        Start-Sleep -Milliseconds 100
    }
	Throw-WaitTimeout "Timed out waiting for $Count '$Action' events."
    } finally { Stop-ScenarioWait }
}

function Invoke-TimedStep {
	param(
		[string]$Name,
		[scriptblock]$Body
	)

	$stopwatch = [System.Diagnostics.Stopwatch]::StartNew()
	try {
		& $Body
	}
	finally {
		$stopwatch.Stop()
		$timings[$Name] = $stopwatch.Elapsed
	}
}

function Add-ScenarioResult {
	param(
		[string]$Name,
		[string]$Status,
		[string]$ErrorMessage,
		[string]$ArtifactPath
	)

	$duration = $timings[$Name]
	$durationMilliseconds = if ($duration) { [int64]$duration.TotalMilliseconds } else { 0 }
	$gameSeconds = if ($Status -eq "skipped") { 0 } else { [int64](Get-ScenarioGameSeconds) }
	[void]$script:scenarioResults.Add([pscustomobject][ordered]@{
		Name = $Name
		Status = $Status
		DurationMilliseconds = $durationMilliseconds
		GameSeconds = $gameSeconds
		Error = $ErrorMessage
		ArtifactPath = $ArtifactPath
	})
}

function Write-PlayerbotFailureEvents {
    param([string]$Path, [string]$StreamedLogs, [string]$FetchedLogs, [bool]$Fetched)

    $fetchedIdentities = [System.Collections.Generic.HashSet[string]]::new([System.StringComparer]::Ordinal)
    if ($Fetched) {
        $reader = [System.IO.StringReader]::new($FetchedLogs)
        try {
            while ($null -ne ($line = $reader.ReadLine())) {
                if (-not $line.StartsWith('{')) { continue }
                try { $event = $line | ConvertFrom-Json } catch { continue }
                if ($event.component -eq 'playerbot' -and $event.server_run_id -and $null -ne $event.sequence) {
                    [void]$fetchedIdentities.Add("$($event.server_run_id):$($event.sequence)")
                }
            }
        } finally { $reader.Dispose() }
    }
    $writer = [System.IO.StreamWriter]::new($Path, $false, [System.Text.UTF8Encoding]::new($false))
    try {
        $sources = if ($Fetched) { @($StreamedLogs, $FetchedLogs) } else { @($StreamedLogs) }
        for ($sourceIndex = 0; $sourceIndex -lt $sources.Count; ++$sourceIndex) {
            $reader = [System.IO.StringReader]::new($sources[$sourceIndex])
            try {
                while ($null -ne ($line = $reader.ReadLine())) {
                    if (-not $line.StartsWith('{')) { continue }
                    try { $event = $line | ConvertFrom-Json } catch { continue }
                    if ($event.component -ne 'playerbot') { continue }
                    if ($sourceIndex -eq 0 -and $Fetched -and $event.server_run_id -and $null -ne $event.sequence -and
                        $fetchedIdentities.Contains("$($event.server_run_id):$($event.sequence)")) { continue }
                    $writer.WriteLine($line)
                }
            } finally { $reader.Dispose() }
        }
    } finally { $writer.Dispose() }
}

function Save-ScenarioFailureArtifacts {
	param(
		[string]$Name,
		[string]$Status,
		[System.Exception]$Exception,
		[DateTime]$StartedAt
	)

	$safeName = $Name -replace '[^A-Za-z0-9_.-]', '_'
	$directory = Join-Path (Join-Path $FailureArtifactsPath $scenarioRunId) $safeName
	$collectionErrors = [System.Collections.Generic.List[string]]::new()
	try {
		# .NET file APIs use the process directory, not PowerShell's current location.
		$directory = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($directory)
		[void][System.IO.Directory]::CreateDirectory($directory)
	}
	catch {
		return "Artifact directory unavailable: $($_.Exception.Message)"
	}

	$serverLogs = ""
	$streamedServerLogs = ""
	$serverLogsFetched = $false
	try {
		if (-not $script:serverLogLimitExceeded) { Update-ServerLogs }
		$streamedServerLogs = $script:serverLogBuffer.ToString().TrimEnd("`r", "`n")
		[System.IO.File]::WriteAllText((Join-Path $directory "server-stream.log"), $streamedServerLogs)
	}
	catch {
		[void]$collectionErrors.Add("server-stream.log: $($_.Exception.Message)")
	}
	try {
		# Fetch only a bounded tail. A failed fixture may have emitted unlimited
		# telemetry before the follower started; never materialize that output.
		$fetchedBuffer = [System.Text.StringBuilder]::new()
		$fetchedBytes = 0L
		& docker @composeArguments logs --no-log-prefix --tail 10000 server 2>&1 | ForEach-Object {
			$line = "$_"
			$fetchedBytes += [System.Text.Encoding]::UTF8.GetByteCount($line) + 1
			if ($fetchedBytes -gt $script:serverLogMaxBytes) {
				throw "Fetched server log tail exceeded $($script:serverLogMaxBytes / 1MB) MiB"
			}
			[void]$fetchedBuffer.AppendLine($line)
		}
		if ($LASTEXITCODE -ne 0) {
			throw "docker compose logs exited with code $LASTEXITCODE"
		}
		$serverLogs = $fetchedBuffer.ToString().TrimEnd("`r", "`n")
		$serverLogsFetched = $true
		[System.IO.File]::WriteAllText((Join-Path $directory "server.log"), $serverLogs)
	}
	catch {
		[void]$collectionErrors.Add("server.log: $($_.Exception.Message)")
		$serverLogs = $streamedServerLogs
		try {
			[System.IO.File]::WriteAllText((Join-Path $directory "server.log"), $serverLogs)
		}
		catch {
			[void]$collectionErrors.Add("server.log fallback: $($_.Exception.Message)")
		}
	}

	try {
		$composeStatus = (& docker @composeArguments ps --all 2>&1) -join "`n"
		if ($LASTEXITCODE -ne 0) { throw "docker compose ps exited with code $LASTEXITCODE" }
		[System.IO.File]::WriteAllText((Join-Path $directory "compose-ps.txt"), $composeStatus)
	}
	catch {
		[void]$collectionErrors.Add("compose-ps.txt: $($_.Exception.Message)")
	}

	try {
		$containerId = (& docker @composeArguments ps --all --quiet server 2>&1 | Select-Object -Last 1)
		if ($LASTEXITCODE -ne 0 -or -not $containerId) { throw "server container ID unavailable" }
		$stateFormat = 'Name={{.Name}} RestartCount={{.RestartCount}} Status={{.State.Status}} Running={{.State.Running}} OOMKilled={{.State.OOMKilled}} ExitCode={{.State.ExitCode}} Error={{json .State.Error}} StartedAt={{.State.StartedAt}} FinishedAt={{.State.FinishedAt}}'
		$containerState = (& docker inspect --format $stateFormat $containerId 2>&1) -join "`n"
		if ($LASTEXITCODE -ne 0) { throw "docker inspect exited with code $LASTEXITCODE" }
		[System.IO.File]::WriteAllText((Join-Path $directory "server-container-state.txt"), $containerState)
	}
	catch {
		[void]$collectionErrors.Add("server-container-state.txt: $($_.Exception.Message)")
	}

	try {
		[System.IO.File]::WriteAllText((Join-Path $directory "compose-commands.log"), $script:composeCommandLogBuffer.ToString())
	}
	catch {
		[void]$collectionErrors.Add("compose-commands.log: $($_.Exception.Message)")
	}

	try {
		# Preserve every captured playerbot event without building another event array.
		Write-PlayerbotFailureEvents -Path (Join-Path $directory "playerbot-events.jsonl") -StreamedLogs $streamedServerLogs -FetchedLogs $serverLogs -Fetched $serverLogsFetched
	}
	catch {
		[void]$collectionErrors.Add("playerbot-events.jsonl: $($_.Exception.Message)")
	}

	try {
		[System.IO.File]::WriteAllText((Join-Path $directory "failure.txt"), $Exception.ToString())
	}
	catch {
		[void]$collectionErrors.Add("failure.txt: $($_.Exception.Message)")
	}
	$metadata = [pscustomobject][ordered]@{
		Scenario = $Name
		Status = $Status
		StartedAtUtc = $StartedAt.ToUniversalTime().ToString("o")
		FinishedAtUtc = [DateTime]::UtcNow.ToString("o")
		TimeoutSeconds = $currentWaitTimeoutSeconds
		ExceptionType = $Exception.GetType().FullName
		ExceptionMessage = $Exception.Message
		ContinueOnFailure = [bool]$ContinueOnFailure
		KeepStack = [bool]$KeepStack
		CollectionErrors = @($collectionErrors)
	}
	try {
		[System.IO.File]::WriteAllText((Join-Path $directory "metadata.json"), ($metadata | ConvertTo-Json -Depth 10))
	}
	catch {
		[void]$collectionErrors.Add("metadata.json: $($_.Exception.Message)")
	}
	return $directory
}

function Write-ScenarioSummary {
	$passed = @($script:scenarioResults | Where-Object { $_.Status -eq "pass" }).Count
	$failed = @($script:scenarioResults | Where-Object { $_.Status -eq "fail" }).Count
	$timedOut = @($script:scenarioResults | Where-Object { $_.Status -eq "timeout" }).Count
	$skipped = @($script:scenarioResults | Where-Object { $_.Status -eq "skipped" }).Count
	"PLAYERBOT_GAMEPLAY_TEST SUMMARY pass=$passed fail=$failed timeout=$timedOut skipped=$skipped"
	foreach ($result in $script:scenarioResults) {
		$fields = "name=$($result.Name) status=$($result.Status) duration_ms=$($result.DurationMilliseconds) waited_game_s=$($result.GameSeconds)"
		if ($result.ArtifactPath) {
			$fields += " artifact=$($result.ArtifactPath)"
		}
		"PLAYERBOT_GAMEPLAY_TEST RESULT $fields"
	}
	if ($failed -gt 0 -or $timedOut -gt 0) {
		"PLAYERBOT_GAMEPLAY_TEST FAIL"
	} elseif ($passed -gt 0) {
		"PLAYERBOT_GAMEPLAY_TEST PASS"
	}
}

function Invoke-Scenario {
	param(
		[string]$Name,
		[int]$DefaultTimeoutSeconds,
		[scriptblock]$Body,
		[switch]$AllowAdversityWait
	)

	if ($exactScenarioSelection -and -not $selectedScenarios.Contains($Name)) {
		Add-ScenarioResult -Name $Name -Status "skipped"
		return
	}
	$script:currentScenario = $Name
	$script:allowScenarioAdversityWait = [bool]$AllowAdversityWait
	$script:currentWaitTimeoutSeconds = if ($timeoutOverridden) { $TimeoutSeconds } else { $DefaultTimeoutSeconds }
	$script:currentScenarioDeadline = [DateTime]::UtcNow.AddSeconds($currentWaitTimeoutSeconds)
	Reset-ScenarioGameClock
	$startedAt = [DateTime]::UtcNow
	"PLAYERBOT_GAMEPLAY_TEST PHASE name=$Name status=start timeout_seconds=$currentWaitTimeoutSeconds"
	# Scenario-owned settings only; defaults match the gameplay Compose stack.
	$scenarioDefaults = @{
		PLAYERBOT_GAMEPLAY_MODE = "cycle"
		PLAYERBOT_MUTABLE_PORTAL_VARIANT = "closed_with_shovel"
		PLAYERBOT_HUNT_DURATION_SECONDS = "1500"
		PLAYERBOT_RELOG_DELAY_SECONDS = "5"
		PLAYERBOT_MAX_CONSECUTIVE_DEATHS = "3"
		PLAYERBOT_DEPOT_RESTART_PHASE = ""
		PLAYERBOT_DEPOT_VERIFIER_PHASE = ""
		PLAYERBOT_DEPOT_MOVE_CASE = "normal"
	}
	$incomingEnvironment = @{}
	foreach ($key in $scenarioDefaults.Keys) {
		$incomingEnvironment[$key] = [Environment]::GetEnvironmentVariable($key)
	}
	try {
		foreach ($key in $scenarioDefaults.Keys) {
			[Environment]::SetEnvironmentVariable($key, $scenarioDefaults[$key])
		}
		Invoke-TimedStep -Name $Name -Body $Body
		Add-ScenarioResult -Name $Name -Status "pass"
	}
	catch {
		$status = if ($_.Exception -is [System.TimeoutException]) { "timeout" } else { "fail" }
		$artifactPath = Save-ScenarioFailureArtifacts -Name $Name -Status $status -Exception $_.Exception -StartedAt $startedAt
		Add-ScenarioResult -Name $Name -Status $status -ErrorMessage $_.Exception.Message -ArtifactPath $artifactPath
		if (-not $ContinueOnFailure) {
			throw
		}
	}
	finally {
		$script:allowScenarioAdversityWait = $false
		foreach ($key in $incomingEnvironment.Keys) {
			[Environment]::SetEnvironmentVariable($key, $incomingEnvironment[$key])
		}
	}
}
