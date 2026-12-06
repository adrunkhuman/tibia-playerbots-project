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
$freeCities = @("Ab'Dendriel", "Ankrahmun", "Carlin", "Darashia", "Edron", "Liberty Bay", "Port Hope", "Svargrond", "Thais", "Venore", "Yalahar")
$premiumCities = @("Ankrahmun", "Darashia", "Edron", "Liberty Bay", "Port Hope", "Svargrond", "Yalahar")
$both = @("Druid", "Elder Druid")

# Registry names keep the current ' Rune' / 'Cure Poison' convention until #94 reconciles shared public names.
$druidSpells = @(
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
    @{ Name = "Food"; Words = "exevo pan"; Level = 14; Mana = 120; Soul = 1; Price = 300; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Haste"; Words = "utani hur"; Level = 14; Mana = 60; Soul = 0; Price = 600; Premium = 1; Vocations = $both; Cities = $premiumCities }
    @{ Name = "Magic Shield"; Words = "utamo vita"; Level = 14; Mana = 50; Soul = 0; Price = 450; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Poison Field Rune"; Words = "adevo grav pox"; Level = 14; Mana = 200; Soul = 1; Price = 300; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Cure Poison Rune"; Words = "adana pox"; Level = 15; Mana = 200; Soul = 1; Price = 600; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Fire Field Rune"; Words = "adevo grav flam"; Level = 15; Mana = 240; Soul = 1; Price = 500; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Ice Strike"; Words = "exori frigo"; Level = 15; Mana = 20; Soul = 0; Price = 800; Premium = 1; Vocations = $both; Cities = $premiumCities }
    @{ Name = "Intense Healing Rune"; Words = "adura gran"; Level = 15; Mana = 120; Soul = 2; Price = 600; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Light Magic Missile Rune"; Words = "adori min vis"; Level = 15; Mana = 120; Soul = 1; Price = 500; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Convince Creature Rune"; Words = "adeta sio"; Level = 16; Mana = 200; Soul = 3; Price = 800; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Destroy Field Rune"; Words = "adito grav"; Level = 17; Mana = 120; Soul = 2; Price = 700; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Energy Field Rune"; Words = "adevo grav vis"; Level = 18; Mana = 320; Soul = 2; Price = 700; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Heal Friend"; Words = "exura sio"; Level = 18; Mana = 140; Soul = 0; Price = 800; Premium = 1; Vocations = $both; Cities = $premiumCities }
    @{ Name = "Ice Wave"; Words = "exevo frigo hur"; Level = 18; Mana = 25; Soul = 0; Price = 850; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Strong Haste"; Words = "utani gran hur"; Level = 20; Mana = 100; Soul = 0; Price = 1300; Premium = 1; Vocations = $both; Cities = $premiumCities }
    @{ Name = "Ultimate Healing"; Words = "exura vita"; Level = 20; Mana = 160; Soul = 0; Price = 1000; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Disintegrate Rune"; Words = "adito tera"; Level = 21; Mana = 200; Soul = 3; Price = 900; Premium = 1; Vocations = $both; Cities = $premiumCities }
    @{ Name = "Creature Illusion"; Words = "utevo res ina"; Level = 23; Mana = 100; Soul = 0; Price = 1000; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Stalagmite Rune"; Words = "adori tera"; Level = 24; Mana = 350; Soul = 2; Price = 1400; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Ultimate Healing Rune"; Words = "adura vita"; Level = 24; Mana = 400; Soul = 3; Price = 1500; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Heavy Magic Missile Rune"; Words = "adori vis"; Level = 25; Mana = 350; Soul = 2; Price = 1500; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Poison Bomb Rune"; Words = "adevo mas pox"; Level = 25; Mana = 520; Soul = 2; Price = 1000; Premium = 1; Vocations = $both; Cities = $premiumCities }
    @{ Name = "Summon Creature"; Words = "utevo res"; Level = 25; Mana = 0; Soul = 0; Price = 2000; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Ultimate Light"; Words = "utevo vis lux"; Level = 26; Mana = 140; Soul = 0; Price = 1600; Premium = 1; Vocations = $both; Cities = $premiumCities }
    @{ Name = "Animate Dead Rune"; Words = "adana mort"; Level = 27; Mana = 600; Soul = 5; Price = 1200; Premium = 1; Vocations = $both; Cities = $premiumCities }
    @{ Name = "Chameleon Rune"; Words = "adevo ina"; Level = 27; Mana = 600; Soul = 2; Price = 1300; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Fire Bomb Rune"; Words = "adevo mas flam"; Level = 27; Mana = 600; Soul = 4; Price = 1500; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Soulfire Rune"; Words = "adevo res flam"; Level = 27; Mana = 420; Soul = 3; Price = 1800; Premium = 1; Vocations = $both; Cities = $premiumCities }
    @{ Name = "Wild Growth Rune"; Words = "adevo grav vita"; Level = 27; Mana = 600; Soul = 5; Price = 2000; Premium = 1; Vocations = @("Elder Druid"); Cities = @("Eremo's isle") }
    @{ Name = "Icicle Rune"; Words = "adori frigo"; Level = 28; Mana = 460; Soul = 3; Price = 1700; Premium = 1; Vocations = $both; Cities = $premiumCities }
    @{ Name = "Stone Shower Rune"; Words = "adori mas tera"; Level = 28; Mana = 430; Soul = 3; Price = 1100; Premium = 1; Vocations = $both; Cities = $premiumCities }
    @{ Name = "Poison Wall Rune"; Words = "adevo mas grav pox"; Level = 29; Mana = 640; Soul = 3; Price = 1600; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Avalanche Rune"; Words = "adori mas frigo"; Level = 30; Mana = 530; Soul = 3; Price = 1200; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Explosion Rune"; Words = "adevo mas hur"; Level = 31; Mana = 570; Soul = 4; Price = 1800; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Heal Party"; Words = "utura mas sio"; Level = 32; Mana = 0; Soul = 0; Price = 4000; Premium = 1; Vocations = $both; Cities = @("Edron") }
    @{ Name = "Fire Wall Rune"; Words = "adevo mas grav flam"; Level = 33; Mana = 780; Soul = 4; Price = 2000; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Invisibility"; Words = "utana vid"; Level = 35; Mana = 440; Soul = 0; Price = 2000; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Mass Healing"; Words = "exura gran mas res"; Level = 36; Mana = 150; Soul = 0; Price = 2200; Premium = 1; Vocations = $both; Cities = $premiumCities }
    @{ Name = "Terra Wave"; Words = "exevo tera hur"; Level = 38; Mana = 210; Soul = 0; Price = 2500; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Energy Wall Rune"; Words = "adevo mas grav vis"; Level = 41; Mana = 1000; Soul = 5; Price = 2500; Premium = 0; Vocations = $both; Cities = $freeCities }
    @{ Name = "Paralyze Rune"; Words = "adana ani"; Level = 54; Mana = 1400; Soul = 3; Price = 1900; Premium = 1; Vocations = $both; Cities = @("Edron") }
    @{ Name = "Wrath of Nature"; Words = "exevo gran mas tera"; Level = 55; Mana = 770; Soul = 0; Price = 6000; Premium = 1; Vocations = $both; Cities = @("Edron") }
    @{ Name = "Eternal Winter"; Words = "exevo gran mas frigo"; Level = 60; Mana = 1050; Soul = 0; Price = 8000; Premium = 1; Vocations = $both; Cities = @("Edron") }
)

$contractNames = @($druidSpells | ForEach-Object { $_.Name })
$registeredDruidSpells = @($registry.spells.instant | Where-Object {
        @($_.vocation | Where-Object { $_.name -in $both }).Count -gt 0
    } | ForEach-Object { [string]$_.name })
$unexpected = @($registeredDruidSpells | Where-Object { $_ -notin $contractNames })
if ($unexpected.Count -gt 0) {
    throw "Druid vocations can use spells outside the 8.60 contract: $($unexpected -join ', ')."
}

foreach ($expected in $druidSpells) {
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

    $druidVocations = @($spell.vocation | ForEach-Object { [string]$_.name } | Where-Object { $_ -in $both })
    $vocationDifference = @($druidVocations | Where-Object { $_ -notin $expected.Vocations }) +
        @($expected.Vocations | Where-Object { $_ -notin $druidVocations })
    if ($vocationDifference.Count -gt 0) {
        throw "$($expected.Name) has Druid vocations '$($druidVocations -join ', ')', expected '$($expected.Vocations -join ', ')'."
    }

    $scriptPath = Join-Path (Split-Path $spellFile) "scripts\$($spell.script)"
    if (-not (Test-Path -LiteralPath $scriptPath)) {
        throw "$($expected.Name) references missing script '$($spell.script)'."
    }
}

# Trainers that teach Druids on the map, by town (Kazordoon has no Druid guild in 8.60).
$trainerTowns = @{
    Padreia = "Carlin"; Marvik = "Thais"; Smiley = "Venore"
    Maealil = "Ab'Dendriel"; Elathriel = "Ab'Dendriel"; Eroth = "Ab'Dendriel"; Faluae = "Ab'Dendriel"
    Gundralph = "Edron"; Zoltan = "Edron"; Eliza = "Edron"; Shalmar = "Darashia"
    Rahkem = "Ankrahmun"; Charlotta = "Liberty Bay"; Ustan = "Port Hope"; Hjaern = "Svargrond"; Tamara = "Yalahar"
    Eremo = "Eremo's isle"
}
$contract = @{}
foreach ($spell in $druidSpells) {
    $contract[$spell.Name] = $spell
}

$offerPattern = "spellName = '(?<name>(?:\\'|[^'])+)', price = (?<price>\d+), level = (?<level>\d+)(?<premium>, premium = true)?, vocation =\{(?<vocations>[^}]*)\}"
$druidOffersByTown = @{}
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

        if ("2" -notin $vocations) {
            continue
        }
        if (-not $trainerTowns.ContainsKey($npc)) {
            throw "$npc offers $name to Druids but has no recorded town."
        }
        if (-not $contract.ContainsKey($name)) {
            throw "$npc offers $name to Druids outside the 8.60 contract."
        }
        $town = $trainerTowns[$npc]
        if ($town -notin $contract[$name].Cities) {
            throw "$npc offers $name to Druids in $town, which did not teach it in 8.60."
        }
        if (-not $druidOffersByTown.ContainsKey($town)) {
            $druidOffersByTown[$town] = [System.Collections.Generic.HashSet[string]]::new()
        }
        [void]$druidOffersByTown[$town].Add($name)
    }
}

foreach ($town in @($trainerTowns.Values | Sort-Object -Unique)) {
    $missing = @($druidSpells | Where-Object { $town -in $_.Cities -and -not ($druidOffersByTown[$town] -and $druidOffersByTown[$town].Contains($_.Name)) } | ForEach-Object { $_.Name })
    if ($missing.Count -gt 0) {
        throw "No Druid trainer in $town offers: $($missing -join ', ')."
    }
}

# Verify level 7-19 Druid rod stats, range, and magic-shop availability across spawned wand/rod vendors.
[xml]$weapons = Get-Content -LiteralPath $weaponFile -Raw
[xml]$items = Get-Content -LiteralPath $itemFile -Raw
$rods = @(
    @{ Id = "2182"; Level = 7; Mana = 2; Min = 8; Max = 18; Type = "earth"; Range = "3"; Price = 500 }
    @{ Id = "2186"; Level = 13; Mana = 3; Min = 13; Max = 25; Type = "ice"; Range = "3"; Price = 1000 }
    @{ Id = "2185"; Level = 19; Mana = 5; Min = 23; Max = 37; Type = "death"; Range = "3"; Price = 5000 }
)
foreach ($r in $rods) {
    $node = @($weapons.weapons.wand | Where-Object { $_.id -eq $r.Id })
    if ($node.Count -ne 1 -or [int]$node[0].level -ne $r.Level -or [int]$node[0].mana -ne $r.Mana -or
        [int]$node[0].min -ne $r.Min -or [int]$node[0].max -ne $r.Max -or [string]$node[0].type -ne $r.Type) {
        throw "Rod $($r.Id) in weapons.xml does not match the 8.60 contract."
    }
    $itemNode = @($items.items.item | Where-Object { $_.id -eq $r.Id })
    $rangeAttr = @($itemNode[0].attribute | Where-Object { $_.key -eq "range" })
    if ($rangeAttr.Count -ne 1 -or [string]$rangeAttr[0].value -ne $r.Range) {
        throw "Rod $($r.Id) range does not match $($r.Range)."
    }
}

$magicShops = @("Alexander", "Asima", "Chuckles", "Digger", "Fenech", "Frans", "Frederik", "Nelly", "Rabaz", "Rachel", "Romir", "Runtel Blackspark", "Shiriel", "Siflind", "Sigurd", "Tandros", "Topsy", "Xodet")
foreach ($shop in $magicShops) {
    $xmlText = Get-Content -LiteralPath (Join-Path $npcRoot "$shop.xml") -Raw
    foreach ($expectedOffer in @("2190,500", "2191,1000", "2188,5000", "2182,500", "2186,1000", "2185,5000")) {
        if ($xmlText -notmatch ",\s*$([regex]::Escape($expectedOffer))\b") {
            throw "Magic shop $shop is missing level 7-19 wand/rod offer $expectedOffer."
        }
    }
}

$loadedData = Get-ChildItem -LiteralPath (Join-Path $projectRoot "server\data") -Recurse -File |
    Where-Object { $_.Extension -in @(".lua", ".xml") } |
    ForEach-Object { Get-Content -LiteralPath $_.FullName -Raw }
$loadedText = $loadedData -join "`n"
foreach ($unsupported in @("Summon Grovebeast", "adori blank")) {
    if ($loadedText.Contains($unsupported)) {
        throw "Unsupported Druid spell offer or registration remains: $unsupported."
    }
}

"Druid spell contract PASS"
