# The map editor's select-tag-save-load check, headless (docs/development.md, HOS_MAP_EDITOR, RX_VK_EDITOR_SCRIPT). Two starts:
#
#   -Phase 1: starts a runtime in the control bridge's test profile with the repository save kokiri-start, waits until the game is in
#             play, lets the editor enter by itself (HOS_MAP_EDITOR=2), clicks the marker of Land_Kokiri_LampPlant_A_03 at its place in
#             the first picture (885,141: its dot over the doorway's right lamp plant), reports the selection (the log lines say the
#             actor, the hash, the list, the position and the depth read at its pixel under each depth convention), tags it "light" with a
#             label, saves, reports again, and takes pictures with the overlay (RX_VK_SHOTS with RX_VK_SHOT_MENU).
#   -Phase 2: starts again with the same maps folder, and without any tagging: the log must say the file was loaded and the tag is
#             there (`report` lines), and the picture must show its marker.
#
# The maps folder is the run's own (-Maps, default editor-maps-check in the temp folder): nothing is written under %LOCALAPPDATA%.
# Each start is a GPU job and waits for the GPU to be idle first (gpu_idle.ps1). Bounded: play within 5
# minutes of the start, 10 minutes in all. Nothing here leaves the PC.
#
#   .\scripts\map_editor_tags_check.ps1 -Phase 1 -Runtime <a runtime folder built with this branch> -Run <a new folder>
#   .\scripts\map_editor_tags_check.ps1 -Phase 2 -Runtime <a runtime folder built with this branch> -Run <a new folder>
param([Parameter(Mandatory)][ValidateSet(1, 2)][int]$Phase, [Parameter(Mandatory)][string]$Runtime, [Parameter(Mandatory)][string]$Run,
      [string]$Maps = (Join-Path ([IO.Path]::GetTempPath()) "editor-maps-check"), [string]$ClickAt = "885,141",
      [string]$Actor = "Land_Kokiri_LampPlant_A_03")
$ErrorActionPreference = "Stop"
$shots = "$Run-shots"
$ctl = @("-I", "scripts/longshot_ctl.py")
. "$PSScriptRoot\gpu_idle.ps1"
Wait-GpuIdle
New-Item -ItemType Directory $shots | Out-Null
$t0 = Get-Date

# (times are presents since the editor mode was entered: the markers need a few frames of the scene's camera first)
$script = if ($Phase -eq 1) {
    "120:click $ClickAt;150:report;180:tag light the lamp plant over the doorway;210:report;240:save;270:report"
} else {
    "120:report;700:report"   # (the second report comes after the pictures: a headless run draws only the presents that write a shot, and it says how many tagged markers the last drawn frame had)
}
$last = if ($Phase -eq 1) { "270:report" } else { "120:report" }

python @ctl launch $Runtime --profile test --repo-save kokiri-start --run $Run --ready bridge --timeout 300 `
    --env HOS_MAP_EDITOR=2 --env RX_VK_SHOT_MENU=1 --env RX_VK_SHOTS=$shots --env RX_VK_SHOT_EVERY=100000 --env "RX_VK_SHOT_GO=$shots\go.txt" `
    --env "LONGSHOT_MAPS_DIR=$Maps" --env "RX_VK_EDITOR_SCRIPT=$script"

try {
    $state = ""
    while ($state -ne "play") {
        if (((Get-Date) - $t0).TotalSeconds -gt 300) { throw "not in play within 5 minutes" }
        $state = (python @ctl --run $Run --json status | ConvertFrom-Json).state
        if ($state -ne "play") {
            python @ctl --run $Run press A --frames 8 | Out-Null
            python @ctl --run $Run wait present --frames 60 --timeout 20 | Out-Null
        }
    }
    # the script's last action done (a line of the run's log), then a moment, then the pictures
    $deadline = (Get-Date).AddSeconds(180)
    while (-not (Select-String "$Run\log.txt" -Pattern ("script: " + [regex]::Escape($last)) -Quiet)) {
        if ((Get-Date) -gt $deadline -or ((Get-Date) - $t0).TotalSeconds -gt 600) { throw "the script did not finish" }
        Start-Sleep -Seconds 1
    }
    python @ctl --run $Run wait present --frames 60 | Out-Null
    $from = Get-Date
    New-Item "$shots\go.txt" -ItemType File | Out-Null
    python @ctl --run $Run wait present --frames 4 | Out-Null
    Remove-Item "$shots\go.txt"
    Start-Sleep -Seconds 2
    "pictures: " + ((Get-ChildItem $shots -Filter vk_*.png | Where-Object LastWriteTime -ge $from | Sort-Object Name | ForEach-Object FullName) -join ", ")
    if ($Phase -eq 2) {   # (the report after the pictures: the tagged markers of the frames just drawn)
        while (-not (Select-String "$Run\log.txt" -Pattern "script: 700:report" -Quiet)) {
            if (((Get-Date) - $t0).TotalSeconds -gt 600) { throw "the second report did not come" }
            Start-Sleep -Seconds 1
        }
    }
    "the log lines:"
    Select-String "$Run\log.txt" -Pattern "map editor" | ForEach-Object { $_.Line }
    "the maps folder:"
    Get-ChildItem $Maps -ErrorAction SilentlyContinue | ForEach-Object { "{0}  {1} bytes  {2}" -f $_.FullName, $_.Length, $_.LastWriteTime }
} finally {
    python @ctl --run $Run stop --timeout 30 | Out-Null
    Start-Sleep -Seconds 3
    "game processes left: " + @(Get-Process longshot -ErrorAction SilentlyContinue).Count
}
