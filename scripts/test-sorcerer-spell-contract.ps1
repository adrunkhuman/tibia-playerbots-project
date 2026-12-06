#Requires -Version 7.0

param()

$ErrorActionPreference = "Stop"

$projectRoot = Split-Path -Parent $PSScriptRoot
$spellFile = Join-Path $projectRoot "server\data\spells\spells.xml"
$weaponFile = Join-Path $projectRoot "server\data\weapons\weapons.xml"
$itemFile = Join-Path $projectRoot "server\data\items\items.xml"
$npcRoot = Join-Path $projectRoot "server\data\npc"
$npcScriptRoot = Join-Path $npcRoot "scripts"
[xml]$registry = Get-Content -LiteralPath $spellFile -Raw

# Words, levels, mana, prices, and premium flags come from CipSoft's spell library captured before the
# December 2010 spell overhaul: https://web.archive.org/web/20100530041734/http://www.tibia.com/library/?subtopic=spells
$freeCities = @("Ankrahmun", "Carlin", "Darashia", "Edron", "Kazordoon", "Liberty Bay", "Port Hope", "Svargrond", "Thais", "Venore", "Yalahar")
$premiumCities = @("Ankrahmun", "Darashia", "Edron", "Liberty Bay", "Port Hope", "Svargrond", "Yalahar")
$both = @("Sorcerer", "Master Sorcerer")

# Registry names keep the current ' Rune' / 'Cure Poison' convention until #94 reconciles shared public names.
$sorcererSpells = @(
    @{ Name = "Find Person"; Words = "exiva"; Level = 8; Mana = 20; Soul = 0; Price = 80; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Light"; Words = "utevo lux"; Level = 8; Mana = 20; Soul = 0; Price = 100; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Light Healing"; Words = "exura"; Level = 9; Mana = 20; Soul = 0; Price = 170; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Magic Rope"; Words = "exani tera"; Level = 9; Mana = 20; Soul = 0; Price = 200; Premium = 1; Vocations = $both; Cities = $premiumCities }
    @{ Name = "Cure Poison"; Words = "exana pox"; Level = 10; Mana = 30; Soul = 0; Price = 150; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Intense Healing"; Words = "exura gran"; Level = 11; Mana = 70; Soul = 0; Price = 350; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Energy Strike"; Words = "exori vis"; Level = 12; Mana = 20; Soul = 0; Price = 800; Premium = 1; Vocations = $both; Cities = $premiumCities }
    @{ Name = "Levitate"; Words = "exani hur"; Level = 12; Mana = 50; Soul = 0; Price = 500; Premium = 1; Vocations = $both; Cities = $premiumCities }
    @{ Name = "Great Light"; Words = "utevo gran lux"; Level = 13; Mana = 60; Soul = 0; Price = 500; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Terra Strike"; Words = "exori tera"; Level = 13; Mana = 20; Soul = 0; Price = 800; Premium = 1; Vocations = $both; Cities = $premiumCities }
    @{ Name = "Flame Strike"; Words = "exori flam"; Level = 14; Mana = 20; Soul = 0; Price = 800; Premium = 1; Vocations = $both; Cities = $premiumCities }
    @{ Name = "Haste"; Words = "utani hur"; Level = 14; Mana = 60; Soul = 0; Price = 600; Premium = 1; Vocations = $both; Cities = $premiumCities }
    @{ Name = "Magic Shield"; Words = "utamo vita"; Level = 14; Mana = 50; Soul = 0; Price = 450; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Poison Field Rune"; Words = "adevo grav pox"; Level = 14; Mana = 200; Soul = 1; Price = 300; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Fire Field Rune"; Words = "adevo grav flam"; Level = 15; Mana = 240; Soul = 1; Price = 500; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Ice Strike"; Words = "exori frigo"; Level = 15; Mana = 20; Soul = 0; Price = 800; Premium = 1; Vocations = $both; Cities = $premiumCities }
    @{ Name = "Light Magic Missile Rune"; Words = "adori min vis"; Level = 15; Mana = 120; Soul = 1; Price = 500; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Death Strike"; Words = "exori mort"; Level = 16; Mana = 20; Soul = 0; Price = 800; Premium = 1; Vocations = $both; Cities = $premiumCities }
    @{ Name = "Destroy Field Rune"; Words = "adito grav"; Level = 17; Mana = 120; Soul = 2; Price = 700; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Energy Field Rune"; Words = "adevo grav vis"; Level = 18; Mana = 320; Soul = 2; Price = 700; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Fire Wave"; Words = "exevo flam hur"; Level = 18; Mana = 25; Soul = 0; Price = 850; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Strong Haste"; Words = "utani gran hur"; Level = 20; Mana = 100; Soul = 0; Price = 1300; Premium = 1; Vocations = $both; Cities = $premiumCities }
    @{ Name = "Ultimate Healing"; Words = "exura vita"; Level = 20; Mana = 160; Soul = 0; Price = 1000; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Disintegrate Rune"; Words = "adito tera"; Level = 21; Mana = 200; Soul = 3; Price = 900; Premium = 1; Vocations = $both; Cities = $premiumCities }
    @{ Name = "Creature Illusion"; Words = "utevo res ina"; Level = 23; Mana = 100; Soul = 0; Price = 1000; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Energy Beam"; Words = "exevo vis lux"; Level = 23; Mana = 40; Soul = 0; Price = 1000; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Stalagmite Rune"; Words = "adori tera"; Level = 24; Mana = 350; Soul = 2; Price = 1400; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Heavy Magic Missile Rune"; Words = "adori vis"; Level = 25; Mana = 350; Soul = 2; Price = 1500; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Summon Creature"; Words = "utevo res"; Level = 25; Mana = 0; Soul = 0; Price = 2000; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Cancel Invisibility"; Words = "exana ina"; Level = 26; Mana = 200; Soul = 0; Price = 1600; Premium = 1; Vocations = $both; Cities = $premiumCities }
    @{ Name = "Ultimate Light"; Words = "utevo vis lux"; Level = 26; Mana = 140; Soul = 0; Price = 1600; Premium = 1; Vocations = $both; Cities = $premiumCities }
    @{ Name = "Animate Dead Rune"; Words = "adana mort"; Level = 27; Mana = 600; Soul = 5; Price = 1200; Premium = 1; Vocations = $both; Cities = $premiumCities }
    @{ Name = "Fire Bomb Rune"; Words = "adevo mas flam"; Level = 27; Mana = 600; Soul = 4; Price = 1500; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Fireball Rune"; Words = "adori flam"; Level = 27; Mana = 460; Soul = 3; Price = 1600; Premium = 1; Vocations = $both; Cities = $premiumCities }
    @{ Name = "Soulfire Rune"; Words = "adevo res flam"; Level = 27; Mana = 420; Soul = 3; Price = 1800; Premium = 1; Vocations = $both; Cities = $premiumCities }
    @{ Name = "Thunderstorm Rune"; Words = "adori mas vis"; Level = 28; Mana = 430; Soul = 3; Price = 1100; Premium = 1; Vocations = $both; Cities = $premiumCities }
    @{ Name = "Great Energy Beam"; Words = "exevo gran vis lux"; Level = 29; Mana = 110; Soul = 0; Price = 1800; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Poison Wall Rune"; Words = "adevo mas grav pox"; Level = 29; Mana = 640; Soul = 3; Price = 1600; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Great Fireball Rune"; Words = "adori mas flam"; Level = 30; Mana = 530; Soul = 3; Price = 1200; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Explosion Rune"; Words = "adevo mas hur"; Level = 31; Mana = 570; Soul = 4; Price = 1800; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Enchant Party"; Words = "utori mas sio"; Level = 32; Mana = 0; Soul = 0; Price = 4000; Premium = 1; Vocations = $both; Cities = @("Edron") }
    @{ Name = "Magic Wall Rune"; Words = "adevo grav tera"; Level = 32; Mana = 750; Soul = 5; Price = 2100; Premium = 1; Vocations = $both; Cities = $premiumCities }
    @{ Name = "Fire Wall Rune"; Words = "adevo mas grav flam"; Level = 33; Mana = 780; Soul = 4; Price = 2000; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Invisibility"; Words = "utana vid"; Level = 35; Mana = 440; Soul = 0; Price = 2000; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Energy Bomb Rune"; Words = "adevo mas vis"; Level = 37; Mana = 880; Soul = 5; Price = 2300; Premium = 1; Vocations = $both; Cities = $premiumCities }
    @{ Name = "Energy Wave"; Words = "exevo vis hur"; Level = 38; Mana = 170; Soul = 0; Price = 2500; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Enchant Staff"; Words = "exeta vis"; Level = 41; Mana = 80; Soul = 0; Price = 2000; Premium = 1; Vocations = @("Master Sorcerer"); Cities = @("Eremo's isle") }
    @{ Name = "Energy Wall Rune"; Words = "adevo mas grav vis"; Level = 41; Mana = 1000; Soul = 5; Price = 2500; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Sudden Death Rune"; Words = "adori gran mort"; Level = 45; Mana = 985; Soul = 5; Price = 3000; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Rage of the Skies"; Words = "exevo gran mas vis"; Level = 55; Mana = 650; Soul = 0; Price = 6000; Premium = 1; Vocations = $both; Cities = @("Edron") }
    @{ Name = "Hell's Core"; Words = "exevo gran mas flam"; Level = 60; Mana = 1200; Soul = 0; Price = 8000; Premium = 1; Vocations = $both; Cities = @("Edron") }
)

$contractNames = @($sorcererSpells | ForEach-Object { $_.Name })
$registeredSorcererSpells = @($registry.spells.instant | Where-Object {
        @($_.vocation | Where-Object { $_.name -in $both }).Count -gt 0
    } | ForEach-Object { [string]$_.name })
$unexpected = @($registeredSorcererSpells | Where-Object { $_ -notin $contractNames })
if ($unexpected.Count -gt 0) {
    throw "Sorcerer vocations can use spells outside the 8.60 contract: $($unexpected -join ', ')."
}

foreach ($expected in $sorcererSpells) {
    $spell = @($registry.spells.instant | Where-Object { $_.name -eq $expected.Name })
    if ($spell.Count -ne 1) {
        throw "Expected one registered '$($expected.Name)' spell, found $($spell.Count)."
    }

    $spell = $spell[0]
    foreach ($attribute in @("Words", "Level", "Mana")) {
        $xmlName = $attribute.ToLowerInvariant()
        $actual = if ($spell.$xmlName) { [string]$spell.$xmlName } else { "0" }
        if ($actual -ne [string]$expected.$attribute) {
            throw "$($expected.Name) has $xmlName='$actual', expected '$($expected.$attribute)'."
        }
    }

    $soul = if ($spell.soul) { [int]$spell.soul } else { 0 }
    $premium = if ($spell.premium) { [int]$spell.premium } else { 0 }
    if ($soul -ne $expected.Soul -or $premium -ne $expected.Premium -or [int]$spell.needlearn -ne 1) {
        throw "$($expected.Name) has soul=$soul premium=$premium needlearn=$($spell.needlearn); expected soul=$($expected.Soul) premium=$($expected.Premium) needlearn=1."
    }

    $sorcererVocations = @($spell.vocation | ForEach-Object { [string]$_.name } | Where-Object { $_ -in $both })
    $vocationDifference = @($sorcererVocations | Where-Object { $_ -notin $expected.Vocations }) +
        @($expected.Vocations | Where-Object { $_ -notin $sorcererVocations })
    if ($vocationDifference.Count -gt 0) {
        throw "$($expected.Name) has Sorcerer vocations '$($sorcererVocations -join ', ')', expected '$($expected.Vocations -join ', ')'."
    }

    $scriptPath = Join-Path (Split-Path $spellFile) "scripts\$($spell.script)"
    if (-not (Test-Path -LiteralPath $scriptPath)) {
        throw "$($expected.Name) references missing script '$($spell.script)'."
    }
}

# Trainers that teach Sorcerers on the map, by town (Ab'Dendriel has no Sorcerer guild in 8.60).
$trainerTowns = @{
    Lea = "Carlin"; Muriel = "Thais"; Chatterbone = "Venore"; Etzel = "Kazordoon"
    Gundralph = "Edron"; Zoltan = "Edron"; Eliza = "Edron"; Shalmar = "Darashia"
    Tothdral = "Ankrahmun"; Malunga = "Liberty Bay"; Myra = "Port Hope"; Romir = "Svargrond"; Tamoril = "Yalahar"
    Eremo = "Eremo's isle"
}
$contract = @{}
foreach ($spell in $sorcererSpells) {
    $contract[$spell.Name] = $spell
}

$offerPattern = "spellName = '(?<name>(?:\\'|[^'])+)', price = (?<price>\d+), level = (?<level>\d+)(?<premium>, premium = true)?, vocation =\{(?<vocations>[^}]*)\}"
$sorcererOffersByTown = @{}
foreach ($file in Get-ChildItem -LiteralPath $npcScriptRoot -Filter "*.lua" -File) {
    $npc = $file.BaseName
    foreach ($match in [regex]::Matches((Get-Content -LiteralPath $file.FullName -Raw), $offerPattern)) {
        $name = $match.Groups["name"].Value.Replace("\'", "'")
        $vocations = @($match.Groups["vocations"].Value -split "," | ForEach-Object { $_.Trim() })

        if ($contract.ContainsKey($name)) {
            $expected = $contract[$name]
            $premium = if ($match.Groups["premium"].Success) { 1 } else { 0 }
            if ([int]$match.Groups["price"].Value -ne $expected.Price -or [int]$match.Groups["level"].Value -ne $expected.Level -or $premium -ne $expected.Premium) {
                throw "$npc offers $name for $($match.Groups["price"].Value) gp at level $($match.Groups["level"].Value) with premium=$premium; expected $($expected.Price) gp, level $($expected.Level), premium=$($expected.Premium)."
            }
        }

        if ("1" -notin $vocations) {
            continue
        }
        if (-not $trainerTowns.ContainsKey($npc)) {
            throw "$npc offers $name to Sorcerers but has no recorded town."
        }
        if (-not $contract.ContainsKey($name)) {
            throw "$npc offers $name to Sorcerers outside the 8.60 contract."
        }
        $town = $trainerTowns[$npc]
        if ($town -notin $contract[$name].Cities) {
            throw "$npc offers $name to Sorcerers in $town, which did not teach it in 8.60."
        }
        if (-not $sorcererOffersByTown.ContainsKey($town)) {
            $sorcererOffersByTown[$town] = [System.Collections.Generic.HashSet[string]]::new()
        }
        [void]$sorcererOffersByTown[$town].Add($name)
    }
}

foreach ($town in @($trainerTowns.Values | Sort-Object -Unique)) {
    $missing = @($sorcererSpells | Where-Object { $town -in $_.Cities -and -not ($sorcererOffersByTown[$town] -and $sorcererOffersByTown[$town].Contains($_.Name)) } | ForEach-Object { $_.Name })
    if ($missing.Count -gt 0) {
        throw "No Sorcerer trainer in $town offers: $($missing -join ', ')."
    }
}

# Verify level 7-19 Sorcerer wand stats and range.
[xml]$weapons = Get-Content -LiteralPath $weaponFile -Raw
[xml]$items = Get-Content -LiteralPath $itemFile -Raw
$wands = @(
    @{ Id = "2190"; Level = 7; Mana = 2; Min = 8; Max = 18; Type = "energy"; Range = "3"; Price = 500 }
    @{ Id = "2191"; Level = 13; Mana = 3; Min = 13; Max = 25; Type = "fire"; Range = "3"; Price = 1000 }
    @{ Id = "2188"; Level = 19; Mana = 5; Min = 23; Max = 37; Type = "death"; Range = "3"; Price = 5000 }
)
foreach ($w in $wands) {
    $node = @($weapons.weapons.wand | Where-Object { $_.id -eq $w.Id })
    if ($node.Count -ne 1 -or [int]$node[0].level -ne $w.Level -or [int]$node[0].mana -ne $w.Mana -or
        [int]$node[0].min -ne $w.Min -or [int]$node[0].max -ne $w.Max -or [string]$node[0].type -ne $w.Type) {
        throw "Wand $($w.Id) in weapons.xml does not match the 8.60 contract."
    }
    $itemNode = @($items.items.item | Where-Object { $_.id -eq $w.Id })
    $rangeAttr = @($itemNode[0].attribute | Where-Object { $_.key -eq "range" })
    if ($rangeAttr.Count -ne 1 -or [string]$rangeAttr[0].value -ne $w.Range) {
        throw "Wand $($w.Id) range does not match $($w.Range)."
    }
}

$loadedData = Get-ChildItem -LiteralPath (Join-Path $projectRoot "server\data") -Recurse -File |
    Where-Object { $_.Extension -in @(".lua", ".xml") } |
    ForEach-Object { Get-Content -LiteralPath $_.FullName -Raw }
$loadedText = $loadedData -join "`n"
foreach ($unsupported in @("Summon Thundergiant", "adori blank")) {
    if ($loadedText.Contains($unsupported)) {
        throw "Unsupported Sorcerer spell offer or registration remains: $unsupported."
    }
}

"Sorcerer spell contract PASS"
