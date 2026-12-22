#Requires -Version 7.0
<#
.SYNOPSIS
Runs the disposable four-bot passage traffic fixtures (#364) on Compose project angelion.
.DESCRIPTION
`jam` reproduces the Ebenizer bank jam: one bot leaves a one-tile dead end while
three queue behind each other to enter it. `head_on` meets two bots in a
corridor between two rooms. Both pass only when every bot reaches its goals
with ordinary movement before the deadline, without a terminal event, and
without spinning decisions while blocked.
Refuses an already-running angelion stack and resets the database per case.
The caller must grant Docker access; this script never uses sudo.
#>
[CmdletBinding()]
param(
    [ValidateSet('jam', 'head_on')][string[]]$Case = @('jam', 'head_on'),
    [ValidateRange(30, 900)][int]$TimeoutSeconds = 300,
    [ValidateRange(0, 1000)][int]$SimulationSpeed = 1,
    # Average decisions per game second per moving bot. Blocked bots used to
    # re-decide about 20 times per second; walking alone needs well under 10.
    [ValidateRange(1, 50)][double]$MaximumDecisionRate = 10,
    [switch]$SkipBuild,
    [switch]$KeepStack,
    [string]$ArtifactsPath
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not $ArtifactsPath) { $ArtifactsPath = Join-Path $root 'artifacts/playerbot-traffic' }
$compose = @('compose', '-f', (Join-Path $root 'server/compose.yaml'), '-f', (Join-Path $root 'server/compose.playerbot-traffic.yaml'))
$saved = @{ PLAYERBOT_GAMEPLAY_MODE = $env:PLAYERBOT_GAMEPLAY_MODE; SIMULATION_SPEED = $env:SIMULATION_SPEED }
$bots = @('Bot One', 'Bot Two', 'Bot Three', 'Bot Four')
$owned = $false
$currentCase = 'preflight'
$logs = ''

function Invoke-Compose {
    param([Parameter(ValueFromRemainingArguments)][string[]]$Arguments)
    $output = @(& docker @compose @Arguments 2>&1)
    if ($LASTEXITCODE -ne 0) { throw "docker compose $($Arguments -join ' ') failed: $($output -join [Environment]::NewLine)" }
    return $output
}
function Read-ServerLogs {
    $text = @(Invoke-Compose logs --no-log-prefix server) -join "`n"
    if ($text.Length -gt 16MB) { throw 'Server logs exceeded the 16 MiB test budget.' }
    return $text
}
function Events {
    param([string]$Text)
    foreach ($line in ($Text -split "`n")) {
        if (-not $line.StartsWith('{')) { continue }
        try { $entry = $line | ConvertFrom-Json -ErrorAction Stop } catch { throw "Invalid JSONL event: $line" }
        if ($entry.component -eq 'playerbot') { $entry }
    }
}
function Check {
    param([bool]$Condition, [string]$Message)
    if (-not $Condition) { throw "${currentCase}: $Message" }
}
function Save-Case {
    param([string]$Name)
    New-Item -ItemType Directory -Force -Path $ArtifactsPath | Out-Null
    [System.IO.File]::WriteAllText((Join-Path $ArtifactsPath "$Name.log"), $script:logs)
}

try {
    if (-not (Get-Command docker -ErrorAction SilentlyContinue)) { throw 'Docker is required.' }
    & docker info *> $null
    if ($LASTEXITCODE -ne 0) { throw 'Docker daemon is unavailable or access is denied; grant access in the caller shell.' }
    $existing = @(& docker ps -a --filter 'label=com.docker.compose.project=angelion' --format '{{.ID}}' | Where-Object { $_ })
    if ($existing.Count -gt 0) { throw 'Compose project angelion already has containers. Stop it before running this disposable test.' }
    $env:SIMULATION_SPEED = "$SimulationSpeed"
    $env:PLAYERBOT_GAMEPLAY_MODE = 'passage_jam'
    Invoke-Compose config --quiet | Out-Null
    if ($SkipBuild) {
        & docker image inspect angelion-server:latest *> $null
        if ($LASTEXITCODE -ne 0) { throw '-SkipBuild requires angelion-server:latest.' }
    } else {
        Invoke-Compose build server | Out-Null
    }
    $owned = $true

    foreach ($name in $Case) {
        $currentCase = $name
        $mode = "passage_$name"
        $env:PLAYERBOT_GAMEPLAY_MODE = $mode
        Invoke-Compose down --volumes --remove-orphans | Out-Null
        Invoke-Compose up --detach | Out-Null
        $deadline = [DateTime]::UtcNow.AddSeconds($TimeoutSeconds)
        do {
            Start-Sleep -Milliseconds 1000
            $logs = Read-ServerLogs
            if ($logs.Contains("PLAYERBOT_TRAFFIC FAILED $mode")) { break }
            if ($logs.Contains("PLAYERBOT_TRAFFIC PASS $mode")) {
                # The Lua sampler can log PASS before the last bot's next turn emits its final passage_fixture mark.
                $eventsNow = @(Events $logs)
                $allReported = $true
                foreach ($bot in $bots) {
                    $marks = @($eventsNow | Where-Object { $_.bot -eq $bot -and $_.event -eq 'passage_fixture' } | Sort-Object sequence)
                    if ($marks.Count -lt 1 -or $marks[-1].reached -ne $marks[-1].goals) { $allReported = $false; break }
                }
                if ($allReported) { break }
            }
        } while ([DateTime]::UtcNow -lt $deadline)
        Save-Case $name
        Check (-not $logs.Contains("PLAYERBOT_TRAFFIC FAILED $mode")) ($logs -split "`n" | Where-Object { $_ -like "PLAYERBOT_TRAFFIC FAILED*" } | Select-Object -First 1)
        Check $logs.Contains("PLAYERBOT_TRAFFIC PASS $mode") "no verdict within ${TimeoutSeconds}s"

        $events = @(Events $logs)
        foreach ($bot in $bots) {
            Check (@($events | Where-Object { $_.bot -eq $bot -and $_.event -eq 'lifecycle' -and $_.status -eq 'online' }).Count -eq 1) "$bot did not come online exactly once."
        }
        Check (@($events | Where-Object { $_.event -eq 'terminal' }).Count -eq 0) 'a controller stopped.'
        Check (@($events | Where-Object { $_.bot -and $_.bot -notin $bots -and $_.player_id -ne 0 }).Count -eq 0) 'unexpected roster identity.'
        $rates = @()
        foreach ($bot in $bots) {
            $marks = @($events | Where-Object { $_.bot -eq $bot -and $_.event -eq 'passage_fixture' } | Sort-Object sequence)
            Check ($marks.Count -ge 1 -and $marks[-1].reached -eq $marks[-1].goals) "$bot did not report reaching all goals."
            # ConvertFrom-Json yields DateTime; ::Parse would drop the milliseconds.
            $seconds = ([DateTimeOffset]$marks[-1].ts - [DateTimeOffset]$marks[0].ts).TotalSeconds
            if ($seconds -ge 1) {
                $rate = ($marks[-1].decisions - $marks[0].decisions) / $seconds
                $rates += "$bot=$([Math]::Round($rate, 2))/s over $([Math]::Round($seconds, 1))s"
                Check ($rate -le $MaximumDecisionRate) "$bot made $([Math]::Round($rate, 2)) decisions per game second."
            }
        }
        $traffic = @($events | Where-Object { $_.event -eq 'traffic' })
        $giveWays = @($traffic | Where-Object { $_.decision -eq 'give_way' })
        $releases = @($traffic | Where-Object { $_.decision -eq 'release' })
        Check ($giveWays.Count -ge ($name -eq 'jam' ? 3 : 1)) "expected bots to give way, saw $($giveWays.Count)."
        Check ($releases.Count -ge 1) 'no give-way maneuver released.'
        "PLAYERBOT_TRAFFIC_TEST PASS $name give_way=$($giveWays.Count) traffic_events=$($traffic.Count) $($rates -join ' ')"
    }
}
catch {
    try { if ($owned) { $logs = Read-ServerLogs; Save-Case "failure-$currentCase" } } catch { Write-Warning "Could not capture failure logs: $_" }
    throw
}
finally {
    if ($owned -and -not $KeepStack) {
        try { Invoke-Compose down --volumes --remove-orphans | Out-Null } catch { Write-Warning "Could not clean disposable stack: $_" }
    }
    foreach ($key in $saved.Keys) { [Environment]::SetEnvironmentVariable($key, $saved[$key]) }
}
