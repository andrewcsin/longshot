# The map editor's headless check (docs/development.md, HOS_MAP_EDITOR): starts a runtime in the control bridge's test profile with the
# repository save kokiri-start, waits until the game is in play, lets the editor enter by itself (HOS_MAP_EDITOR=2) once the map's data
# has loaded, and writes pictures WITH the editor's overlay (RX_VK_SHOTS with RX_VK_SHOT_MENU; the bridge's own `shot` leaves overlays
# out) in three views: as the game starts, then after the free camera was turned and moved by the sticks, then once more the other way.
# A reader compares the dots in the three pictures: each must stay on its object while the picture moves. In Kokiri Forest, Link's house,
# the two glowing lamp plants (Land_Kokiri_LampPlant_A_03 and _04) and the woven basket (Land_Kokiri_Basket_A_01) are good ones.
# The log lines `vk: map editor: ...` (the data, the matrix, the calibration, and once a second while a number changes the counts of
# markers and the camera's place) say the same without a picture.
#
# This starts the game: a GPU job. Bounded: play within 5 minutes of the start, 10 minutes in all.
#
#   .\scripts\map_editor_check.ps1 -Runtime <a runtime folder built with this branch> -Run <a new folder for the run>
#
# Pictures: <Run>-shots\vk_<present>.png, in the order of the views printed at the end. Nothing here leaves the PC.
param([Parameter(Mandatory)][string]$Runtime, [Parameter(Mandatory)][string]$Run)
$ErrorActionPreference = "Stop"
$shots = "$Run-shots"
$ctl = @("-I", "scripts/longshot_ctl.py")
. "$PSScriptRoot\gpu_idle.ps1"
Wait-GpuIdle   # (no other game, the GPU idle by the system's counters: it throws when the GPU stays in use)
New-Item -ItemType Directory $shots | Out-Null
$t0 = Get-Date

python @ctl launch $Runtime --profile test --repo-save kokiri-start --run $Run --ready bridge --timeout 300 `
    --env HOS_MAP_EDITOR=2 --env RX_VK_SHOT_MENU=1 --env RX_VK_SHOTS=$shots --env RX_VK_SHOT_EVERY=100000 --env "RX_VK_SHOT_GO=$shots\go.txt"

function Stop-Game { python @ctl --run $Run stop --timeout 30 | Out-Null }
try {
    # until the game is in play (press A through the title and the file select), at most 5 minutes after the start
    $state = ""
    while ($state -ne "play") {
        if (((Get-Date) - $t0).TotalSeconds -gt 300) { throw "not in play within 5 minutes" }
        $state = (python @ctl --run $Run --json status | ConvertFrom-Json).state
        if ($state -ne "play") {
            python @ctl --run $Run press A --frames 8 | Out-Null
            python @ctl --run $Run wait present --frames 60 --timeout 20 | Out-Null
        }
    }
    # the map's data loaded and the editor entered by itself (a line of the run's log), then a moment to draw
    $deadline = (Get-Date).AddSeconds(120)
    while (-not (Select-String "$Run\log.txt" -Pattern "map editor: on by itself" -Quiet)) {
        if ((Get-Date) -gt $deadline -or ((Get-Date) - $t0).TotalSeconds -gt 600) { throw "the editor did not enter by itself" }
        Start-Sleep 1
    }
    python @ctl --run $Run wait present --frames 120 | Out-Null

    $views = @()
    function Take-View([string]$name) {
        # the camera settles, then every present for a few frames while go.txt exists
        python @ctl --run $Run wait present --frames 30 | Out-Null
        $from = Get-Date
        New-Item "$shots\go.txt" -ItemType File | Out-Null
        python @ctl --run $Run wait present --frames 4 | Out-Null
        Remove-Item "$shots\go.txt"
        Start-Sleep 2
        $files = Get-ChildItem $shots -Filter vk_*.png | Where-Object LastWriteTime -ge $from | Sort-Object Name
        $script:views += "{0}: {1}" -f $name, (($files | ForEach-Object FullName) -join ", ")
    }
    Take-View "view 1 (as it started)"
    # (in the editor mode the sticks drive the free camera: the right stick turns it (x yaw, y pitch), the left one moves it. A full
    # right stick turns it 1.6 rad/s; the left one moves it 8 m/s at full tilt)
    python @ctl --run $Run stick R 0.25 0 --frames 40    # about 0.27 rad (15 degrees) of yaw: moderate, the objects stay in the picture
    python @ctl --run $Run stick L 0 0.3 --frames 30     # about 0.7 m forward
    Take-View "view 2 (turned one way, moved a little forward)"
    python @ctl --run $Run stick R -0.25 0 --frames 80   # about 0.53 rad back, so 15 degrees the other way of the start
    python @ctl --run $Run stick L 0 -0.3 --frames 30    # and a little back
    Take-View "view 3 (turned the other way, moved back)"
    $views
    "the log lines:"
    Select-String "$Run\log.txt" -Pattern "map editor" | ForEach-Object { $_.Line }
} finally {
    Stop-Game
    Start-Sleep 3
    "game processes left: " + @(Get-Process longshot -ErrorAction SilentlyContinue).Count
}
