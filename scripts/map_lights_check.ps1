# The map-lights feed's in-game check, headless (docs/development.md, "Feeding the editor's lights to the game"; HOS_MAP_LIGHTS). THREE starts on the repository
# save kokiri-start (Link's house in Kokiri Forest), the camera left where the save puts it, the hour fixed (-Hour, default noon: the input's `!cheat <100 + hour>`):
#
#   a1  the switch off          the A/A floor's first run
#   a2  the switch off          its second
#   b   HOS_MAP_LIGHTS=1        with the maps folder -Maps (the scene files the feed reads: a folder of <scene>.json files, format 2, for this save's scene)
#
# Each start: play within 5 minutes (A pressed until the control bridge says `play`), the hour set, 900 presents, six pictures, the lamp list read back from guest
# memory (HOS_CONTROL_MEM=ro; scripts/map_lights_check.py lamps), the game's log read for the feed's lines and for the files the game opened (HOS_FS_TRACE=1), the game
# stopped. Then scripts/map_lights_check.py compare asserts (-Expect: expect.json beside the sample maps folder says what):
#   * the lamp list has one record more with the feed on, a spot at the lamp plant (within 2 cm) whose colour is dominated by the channel the light was given
#   * regions of the pictures shift (the lamp's red on the curtain, the fixed ambient's blue in the whole picture) by more than the A/A floor allows
#   * the switch-off runs have no line of the feed; the b run has a line for each file served, no fatal line, and the game opened files under the new names
# What each result means for the feed (the study's open questions): the spot's record proves the rig route with a setting under a NEW name and its size table entry; the
# point's record proves the placement file of the scene's own and the scene's settings file naming it; the pictures' shifts prove plain RGB in `Color` (the spot's red) and
# the palette copies, the world parameters and the settings file (the ambient).
# The world route (a light fixed to the world) is in the same run: the scene's settings file the feed serves names the scene's own placement file from the first load, so the
# light is in the list without a map reload; a second sample for a change to a SHIPPED placed light (an override of source placed) needs a scene that has one: not covered here.
#
# Each start is a GPU job: it takes the GPU lock (scripts/gpu_idle.ps1: Enter-GpuLock, held for all three starts) and waits for the GPU to be idle first, so another
# game and this one never run together. The game is stopped at the
# end of each start. The runtime must be built with this branch (scripts/dev_packs.py pack ... --tree <checkout>); nothing here leaves the PC; the pictures and the
# lists hold game-made data and stay under -Run.
#
#   .\scripts\map_lights_check.ps1 -Maps <the scene files' folder> -Expect <expect.json> `
#       -Runtime <a runtime folder built with this branch> -Run <a new folder>
param([Parameter(Mandatory)][string]$Maps, [Parameter(Mandatory)][string]$Runtime, [Parameter(Mandatory)][string]$Run,
      [string]$Expect = "", [int]$Hour = 12, [string]$Save = "", [string]$Slot = "",
      [string]$Head = "", [switch]$OnlyOn, [string]$Away = "HyruleField_Child", [string]$Back = "KokiriForest_Child")
$ErrorActionPreference = "Stop"
$Scene = $Back
if (-not $Expect) { $Expect = Join-Path (Split-Path $Maps -Parent) "expect.json" }
if (-not (Test-Path "$Maps\*.json")) { throw "no scene files in $Maps" }
if (-not (Test-Path $Expect)) { throw "no expect.json at $Expect" }
$ctl = @("-I", "scripts/longshot_ctl.py")
$helper = "scripts/map_lights_check.py"
$headSha = if ($Head) { $Head } else { (git rev-parse --short=8 HEAD).Trim() }   # (-Head: the commit the runtime's pack was built at, when the checkout has moved on since)
. "$PSScriptRoot\gpu_idle.ps1"
Enter-GpuLock "map_lights_check.ps1"   # (the lock first: the idle check below is only a look, and two looks can both pass)
try {
$t00 = Get-Date

function Go-To([string]$run, [string]$map) {   # (the Debug tab's teleport, as the bridge has it, then the map loaded and some frames)
    python @ctl --run $run teleport $map --timeout 30 --arrive 120 | Out-Null
    python @ctl --run $run wait present --frames 300 --timeout 90 | Out-Null
}

function Run-One([string]$Name, [bool]$FeedOn) {
    $run = "$Run-$Name"
    $mapsDir = $Maps
    if ($FeedOn) {   # (the run's own copy of the maps folder: check b edits it while the game runs; PowerShell names are not case sensitive: $maps would be $Maps)
        $mapsDir = "$Run-maps"
        Copy-Item $Maps $mapsDir -Recurse
    }
    $shots = "$run-shots"
    $live = "$run-live.txt"
    New-Item -ItemType Directory $shots | Out-Null
    New-Item -ItemType File $live | Out-Null
    Wait-GpuIdle
    $t0 = Get-Date
    $launch = if ($Save) { @("--save", $Save) + $(if ($Slot) { @("--slot", $Slot) } else { @() }) } else { @("--repo-save", "kokiri-start") }
    $envs = @("--env", "HOS_FS_TRACE=1", "--env", "HOS_CONTROL_MEM=ro", "--env", "HOS_INPUT_LIVE=$live", "--env", "RX_VK_SHOTS=$shots", "--env", "RX_VK_SHOT_EVERY=100000",
              "--env", "LONGSHOT_MAPS_DIR=$mapsDir")
    if ($FeedOn) { $envs += @("--env", "HOS_MAP_LIGHTS=1") }
    python @ctl launch $Runtime --profile test @launch --run $run --ready bridge --timeout 300 @envs
    $game = Get-Process longshot -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($game) { Set-GpuLockGame $game.Id }   # (the lock then goes stale only when the game is gone)
    try {
        $state = ""
        while ($state -ne "play") {
            if (((Get-Date) - $t0).TotalSeconds -gt 300) { throw "not in play within 300 seconds" }
            $state = (python @ctl --run $run --json status | ConvertFrom-Json).state
            if ($state -ne "play") {
                python @ctl --run $run press A --frames 8 | Out-Null
                python @ctl --run $run wait present --frames 60 --timeout 20 | Out-Null
            }
        }
        # (the harness proved before any result is read: the log names the build of this checkout's head)
        python $helper build --run $run --head $headSha
        if ($LASTEXITCODE -ne 0) { throw "the game runs another build than this checkout's head ($headSha): the runtime does not match its pack" }
        python @ctl --run $run wait present --frames 120 --timeout 60 | Out-Null
        Add-Content -Path $live -Value ("!cheat " + (100 + $Hour)) -Encoding ascii
        python @ctl --run $run wait present --frames 900 --timeout 120 | Out-Null
        foreach ($i in 0..5) {
            python @ctl --run $run shot "$shots\a_$i.png" --timeout 30 | Out-Null
            python @ctl --run $run wait present --frames 40 --timeout 30 | Out-Null
        }
        python $helper lamps --run $run --out "$shots\lamps.json"
        if ($FeedOn) {
            # check b: away and back (the scene's files are opened again at the load), the lamp list at the arrival point; then the scene's file edited while the game
            # runs (a light added 1.5 m over that point), away and back again, the lamp list again
            Go-To $run $Away
            Go-To $run $Back
            $arrival = (python $helper pos --run $run).Trim() -split " "
            if ($arrival.Count -ne 3) { throw "no position of Link after the return: the bridge's status has none" }
            ConvertTo-Json @([double]$arrival[0], [double]$arrival[1], [double]$arrival[2]) -Compress | Set-Content "$shots\arrival.json" -Encoding ascii
            python $helper lamps --run $run --out "$shots\lamps_back1.json"
            python $helper add-light --maps $mapsDir --scene $Scene --at ([double]$arrival[0]) ([double]$arrival[1] + 1.5) ([double]$arrival[2])
            Go-To $run $Away
            Go-To $run $Back
            python $helper lamps --run $run --out "$shots\lamps_back2.json"
        }
        python $helper log --run $run --out "$shots\log.json" $(if ($FeedOn) { "--on" } else { "--off" })
        if (((Get-Date) - $t0).TotalSeconds -gt 600) { throw "more than 600 seconds for one start" }
    } finally {
        python @ctl --run $run stop --timeout 30 | Out-Null
        Start-Sleep -Seconds 3
        "game processes left: " + @(Get-Process longshot -ErrorAction SilentlyContinue).Count
    }
}

if (-not $OnlyOn) {   # (-OnlyOn: the two runs with the switch off exist already under the same -Run prefix)
    Run-One "a1" $false
    Run-One "a2" $false
}
Run-One "b" $true
"the feed's lines in the b run:"
Select-String "$Run-b\log.txt" -Pattern "map lights:" | ForEach-Object { $_.Line }
python $helper compare --expect $Expect --a1 a1 --a2 a2 --b b --runs $Run
$code = $LASTEXITCODE
"total: {0:N0} seconds; exit {1}" -f ((Get-Date) - $t00).TotalSeconds, $code
exit $code
} finally {
    Exit-GpuLock   # (the games have exited: each start's finally stopped it)
}
