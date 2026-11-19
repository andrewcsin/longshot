# The map editor's lights check, headless (docs/development.md, HOS_MAP_EDITOR, RX_VK_EDITOR_COMMANDS). One start a phase, on the repository save
# kokiri-start (Link's house in Kokiri Forest), the camera left where the save puts it:
#
#   -Phase tabs    one picture of each tab of the panel; one with the panel hidden; the hover over the bed and over a pot (the faint box and the name);
#                  a click that selects a lamp plant through its box; the same click again (click-through). With -Phase boxes: the boxes of the objects
#                  near, under each candidate of the rotation order, in three views (the first round's check).
#   -Phase inview  (round 3, start 1) lists the nearest objects in the picture with their pixels (the in-view verb), pictures with the camera tilted both
#                  ways (to find sky). -Phase picks (start 2): each -Clicks "label=verb args" (click-actor NAME dx dy, or click X,Y) is sent and its pick table
#                  line read; then a sky click after the -SkyStick turn; the Scene tab with a fixed ambient (top and bottom); hover over the bed; the bed selected.
#   -Phase edit    adds a light on the lamp plant over the doorway, drags it with the move handle along one axis, sets its colour and intensity and
#                  its range; pictures with the panel hidden (the marker on the plant, its range, the handle) and with the Lights tab; saves.
#   -Phase reload  the same view after a restart, nothing edited: the log's load line and the same marker in the same place.
#   -Phase rects   (the first round's check) a save folder of the repro-saves (-Save, -Slot): the baked rectangles under each candidate.
#
# The driver writes actions into the run's commands file (RX_VK_EDITOR_COMMANDS: vk_editor_commands.h) and waits for the log's `script:
# <n>:report` line each batch ends with. The maps folder is the run's own (-Maps): nothing is written under %LOCALAPPDATA%.
# Each start is a GPU job, after gpu_idle.ps1's
# test. Bounded: play within 5 minutes of the start, 10 minutes in all; the game is stopped at the end. Nothing here leaves the PC.
#
#   .\scripts\map_editor_lights_check.ps1 -Phase tabs -Runtime <a runtime folder built with this branch> -Run <a new folder>
param([Parameter(Mandatory)][ValidateSet("tabs", "boxes", "rects", "edit", "reload", "depthv1", "depthv2", "inview", "picks")][string]$Phase, [Parameter(Mandatory)][string]$Runtime,
      [Parameter(Mandatory)][string]$Run, [string]$Maps = "", [string]$Save = "", [string]$RepoSave = "kokiri-start", [string]$Slot = "",
      [string]$Actor = "Land_Kokiri_LampPlant_A_03", [string[]]$Clicks = @(), [string]$SkyStick = "R 0 0.3", [string[]]$SkyClicks = @("250,170", "640,40"), [switch]$Validation)
$ErrorActionPreference = "Stop"
$shots = "$Run-shots"
if (-not $Maps) { $Maps = "$Run-maps" }
$ctl = @("-I", "scripts/longshot_ctl.py")
. "$PSScriptRoot\gpu_idle.ps1"
Enter-GpuLock "map_editor_lights_check.ps1 -Phase $Phase"   # (the lock first: the idle check below is only a look, and two looks can both pass)
try {
Wait-GpuIdle
New-Item -ItemType Directory $shots | Out-Null
$t0 = Get-Date
# (-Validation: the Khronos validation layer for this run, the shell sets VK_ADD_LAYER_PATH, the three
# VK_KHRONOS_VALIDATION_* settings and RX_VK_VALIDATION=1 before the call. longshot_ctl.py starts the game with --env for each switch it is given, so each of those
# variables is passed on with --env as well as inherited. The layer is slow: play within 10 minutes of the start, 15 in all)
$envPass = @()
$playLimit = 300
$totalLimit = 600
if ($Validation) {
    Enable-LongshotValidation -LogFile "$Run-validation.txt"
    foreach ($n in "VK_ADD_LAYER_PATH", "RX_VK_VALIDATION") { if (Get-Item "Env:$n" -ErrorAction SilentlyContinue) { $envPass += @("--env", "$n=$((Get-Item "Env:$n").Value)") } }
    Get-ChildItem Env: | Where-Object Name -like "VK_KHRONOS_VALIDATION_*" | ForEach-Object { $envPass += @("--env", "$($_.Name)=$($_.Value)") }
    $playLimit = 600
    $totalLimit = 900
}
$commands = "$Run-commands.txt"
$sources = "placed", "object", "baked-point", "baked-spot", "baked-rect", "user"

function Check-Time { if (((Get-Date) - $t0).TotalSeconds -gt $totalLimit) { throw "more than $totalLimit seconds in all" } }
function Count-Reports { @(Select-String "$Run\log.txt" -Pattern "script: \d+:report" -ErrorAction SilentlyContinue).Count }

# The actions run at once; the last of them is a report, whose line says they are done
$script:sent = 0
function Send([string]$actions) {
    Check-Time
    $tmp = "$commands.tmp"
    Set-Content -Path $tmp -Value "$actions; report" -Encoding ascii
    Move-Item $tmp $commands -Force
    $script:sent++
    $deadline = (Get-Date).AddSeconds(60)
    while ((Count-Reports) -lt $script:sent) {
        if ((Get-Date) -gt $deadline) { throw "the actions did not run within a minute: $actions" }
        Start-Sleep -Milliseconds 300
    }
}

$views = @()
function Take-View([string]$name) {
    Check-Time
    python @ctl --run $Run wait present --frames 30 | Out-Null
    $from = Get-Date
    New-Item "$shots\go.txt" -ItemType File | Out-Null
    python @ctl --run $Run wait present --frames 4 | Out-Null
    Remove-Item "$shots\go.txt"
    Start-Sleep -Seconds 2
    $files = Get-ChildItem $shots -Filter vk_*.png | Where-Object LastWriteTime -ge $from | Sort-Object Name
    $script:views += "{0}: {1}" -f $name, (($files | ForEach-Object FullName) -join ", ")
}
function Only([string[]]$on) { ($sources | ForEach-Object { "markers $_ " + $(if ($on -contains $_) { "on" } else { "off" }) }) -join "; " }

$launch = if ($Save) { @("--save", $Save) + $(if ($Slot) { @("--slot", $Slot) } else { @() }) } else { @("--repo-save", $RepoSave) }
$depthEnv = @()
if ($Phase -eq "depthv2") { $depthEnv = @("--env", "RX_VK_EDITOR_DEPTH=1", "--env", "HOS_FPS_MAX=1000") }
elseif ($Phase -eq "depthv1") { $depthEnv = @("--env", "HOS_FPS_MAX=1000") }
python @ctl launch $Runtime --profile test @launch --run $Run --ready bridge --timeout 300 `
    --env HOS_MAP_EDITOR=2 --env RX_VK_SHOT_MENU=1 --env RX_VK_SHOTS=$shots --env RX_VK_SHOT_EVERY=100000 --env "RX_VK_SHOT_GO=$shots\go.txt" `
    --env "LONGSHOT_MAPS_DIR=$Maps" --env "RX_VK_EDITOR_COMMANDS=$commands" @envPass @depthEnv
$game = Get-Process longshot -ErrorAction SilentlyContinue | Select-Object -First 1
if ($game) { Set-GpuLockGame $game.Id }   # (the lock then goes stale only when the game is gone)

try {
    $state = ""
    while ($state -ne "play") {
        if (((Get-Date) - $t0).TotalSeconds -gt $playLimit) { throw "not in play within $playLimit seconds" }
        $state = (python @ctl --run $Run --json status | ConvertFrom-Json).state
        if ($state -ne "play") {
            python @ctl --run $Run press A --frames 8 | Out-Null
            python @ctl --run $Run wait present --frames 60 --timeout 20 | Out-Null
        }
    }
    $deadline = (Get-Date).AddSeconds(120)
    while (-not (Select-String "$Run\log.txt" -Pattern "map editor: on by itself" -Quiet)) {
        if ((Get-Date) -gt $deadline) { throw "the editor did not enter by itself" }
        Check-Time
        Start-Sleep 1
    }
    python @ctl --run $Run wait present --frames 120 | Out-Null

    function Turn-One { python @ctl --run $Run stick R 0.25 0 --frames 40 | Out-Null; python @ctl --run $Run stick L 0 0.3 --frames 30 | Out-Null }
    function Turn-Two { python @ctl --run $Run stick R -0.25 0 --frames 80 | Out-Null; python @ctl --run $Run stick L 0 -0.3 --frames 30 | Out-Null }
    function Turn-Back { python @ctl --run $Run stick R 0.25 0 --frames 40 | Out-Null; python @ctl --run $Run stick L 0 0 --frames 5 | Out-Null }
    $orders = "XYZ", "XZY", "YXZ", "YZX", "ZXY", "ZYX"

    if ($Phase -eq "tabs") {
        Send "calibrate boxes on; select-name $Actor"
        foreach ($t in "map", "selection", "lights", "scene", "calibration") { Send "tab $t"; Take-View "the $t tab, the panel open" }
        Send "windows off"; Take-View "the panel hidden: the boxes of the objects near (not the long ones), the selected plant's box"
        Send "calibrate boxes off; clear; hover-actor Obj_Kokiri_Bed_A_01"; Take-View "hover over the bed"
        Send "hover-actor Land_Kokiri_Basket_A_01"; Take-View "hover over the basket"
        Send "hover off; clear; click-actor $Actor 24 0"; Take-View "after a click on the lamp plant beside its dot (through its box): the first hit"
        Send "click-actor $Actor 24 0"; Take-View "the same click again: the next hit behind"
        Send "click-actor $Actor 24 0"; Take-View "the same click once more"
        Send "windows on"; Take-View "the panel open on the Selection tab"
    } elseif ($Phase -eq "boxes") {
        Send ("windows off; calibrate boxes on; select-name $Actor; " + (Only @()))
        foreach ($pose in "view 1 (as it started)", "view 2 (turned one way, moved forward)", "view 3 (turned the other way, moved back)") {
            if ($pose -like "view 2*") { Turn-One } elseif ($pose -like "view 3*") { Turn-Two }
            foreach ($o in $orders) { Send "calibrate rotation-order $o"; Take-View "$pose, boxes, order $o" }
        }
    } elseif ($Phase -eq "rects") {
        Send ("windows off; calibrate boxes off; " + (Only @("baked-rect")))
        foreach ($e in "half", "whole") { foreach ($n in "plus", "minus") { Send "calibrate rect-extent $e; calibrate rect-normal $n"; Take-View "baked rectangles, extents $e, normal $n" } }
    } elseif ($Phase -eq "depthv1" -or $Phase -eq "depthv2") {
        # (the same actions both times; with the depth switch off the picks say so and the points are approximate)
        $idle = Measure-Command { python @ctl --run $Run wait present --frames 600 | Out-Null }
        "idle: 600 presents in $([math]::Round($idle.TotalSeconds, 2)) s (the editor on, no click pending)"
        Send "windows off; select-name $Actor; hover-actor Obj_Kokiri_Bed_A_01; tab selection"
        Take-View "the depth run: the plant selected"
        # on the lamp plant (inside its box, beside the dot), three times, at different offsets
        Send "depth-actor $Actor 0 0"
        Send "depth-actor $Actor 12 6"
        Send "depth-actor $Actor -10 14"
        # the ground, Link, the four edges of the picture, what may be sky
        Send "depth 640,650; depth 900,600"
        Send "depth 650,430"
        Send "depth 0.5,0.5; depth 1279.5,0.5"
        Send "depth 0.5,719.5; depth 1279.5,719.5"
        Send "depth 250,25"
        Send "depth 640,360; depth 700,360"
        # two in the same frame, three times, with a click between
        Send "depth 300,300; depth 900,500; depth 1000,200"
        Send "click-actor $Actor 24 0"
        Send "depth 200,500; depth 1100,550"
        Send "depth 320,180; depth 960,540; depth 640,100; depth 100,600"
        # during a camera turn: the stick turns the view while the picks come
        $turn = Start-Process -FilePath python -ArgumentList (@("-I", "scripts/longshot_ctl.py", "--run", $Run, "stick", "R", "0.3", "0", "--frames", "150")) -NoNewWindow -PassThru
        foreach ($k in 1..6) { Send ("depth " + (200 + 150 * $k) + ",360; depth " + (1100 - 150 * $k) + ",500") }
        $turn.WaitForExit(60000) | Out-Null
        Send "add-light-at-pick object; set intensity 5"
        Take-View "after add-light-at-pick object"
        Send "move-light-to-pick"
        Send "move-light-to-next-click; click-actor $Actor 24 0"
        Send "depth 640,360"
        python @ctl --run $Run wait present --frames 300 | Out-Null
        $idle2 = Measure-Command { python @ctl --run $Run wait present --frames 600 | Out-Null }
        "idle again: 600 presents in $([math]::Round($idle2.TotalSeconds, 2)) s"
    } elseif ($Phase -eq "inview") {
        Send "windows off; calibrate boxes off; clear"
        Take-View "the start view, the panel hidden"
        Send "in-view"
        python @ctl --run $Run stick R 0 0.3 --frames 40 | Out-Null
        Take-View "the stick R 0 0.3 for 40 frames"
        python @ctl --run $Run stick R 0 -0.6 --frames 80 | Out-Null
        Take-View "then R 0 -0.6 for 80 frames"
        python @ctl --run $Run stick R 0 0 --frames 5 | Out-Null
    } elseif ($Phase -eq "picks") {
        Send "windows off; calibrate boxes off; clear; tab selection"
        foreach ($c in $Clicks) {
            $label, $verb = $c -split "=", 2
            Send "clear; $verb"
            python @ctl --run $Run wait present --frames 40 | Out-Null
            "click $label : $verb"
        }
        $sk = $SkyStick -split " "
        python @ctl --run $Run stick $sk[0] $sk[1] $sk[2] --frames 40 | Out-Null
        python @ctl --run $Run stick $sk[0] 0 0 --frames 5 | Out-Null
        foreach ($sc in $SkyClicks) {
            Send "clear; click $sc"
            python @ctl --run $Run wait present --frames 40 | Out-Null
            "sky click $sc"
        }
        Take-View "after the sky clicks"
        Send "clear; ambient fixed 0.2 0.3 0.6 0.5 0.35 0.2 1.5; windows on; tab scene"
        Take-View "the Scene tab with a fixed ambient: top, bottom, intensity, the game's hemisphere"
        Send "windows off; hover-actor Obj_Kokiri_Bed_A_01"
        Take-View "hover over the bed: the outline of the shape box under it"
        Send "hover off; click-actor Obj_Kokiri_Bed_A_01"
        python @ctl --run $Run wait present --frames 40 | Out-Null
        Take-View "the bed selected: the outline of its shape boxes"
        Send "windows on; tab selection"; Take-View "the Selection tab"
    } elseif ($Phase -eq "edit") {
        Send "windows off; select-name $Actor"
        Send "add-light; set color 1 0.25 0.1; set intensity 12; set range 3; set label test lamp"
        Take-View "the new light selected: its marker on the plant, its range, the handle (panel hidden)"
        Send "drag x 0.4"
        Take-View "after a drag of 0.4 m along x (world axes)"
        Send "drag z 0.3 frame"
        Take-View "after a drag of 0.3 m along z (the frame's axes)"
        Send "windows on"; Take-View "the Lights tab with the light's fields"
        Send "windows off; save"
    } else {
        Send "windows off; select-light user 0"
        Take-View "after the reload, the panel hidden: the same marker"
        Send "windows on"; Take-View "after the reload, the Lights tab"
    }
    "views:"
    $views
    "the log lines:"
    Select-String "$Run\log.txt" -Pattern "map editor" | ForEach-Object { $_.Line }
    "the maps folder:"
    Get-ChildItem $Maps -ErrorAction SilentlyContinue | ForEach-Object { "{0}  {1} bytes  {2}" -f $_.FullName, $_.Length, $_.LastWriteTime }
} finally {
    python @ctl --run $Run stop --timeout 30 | Out-Null
    Start-Sleep -Seconds 3
    "game processes left: " + @(Get-Process longshot -ErrorAction SilentlyContinue).Count
}
} finally {
    Exit-GpuLock   # (the game has exited: the inner finally stopped it)
}
