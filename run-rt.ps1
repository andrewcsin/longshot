# Launch the built game with the ray tracing backport, for a check by eye.
#
#   powershell -ExecutionPolicy Bypass -File run-rt.ps1
#   powershell -ExecutionPolicy Bypass -File run-rt.ps1 -Debug 1     # the rays' picture instead of the game's
#   powershell -ExecutionPolicy Bypass -File run-rt.ps1 -AoDebug 1  # the ambient occlusion alone
#   powershell -ExecutionPolicy Bypass -File run-rt.ps1 -Rt 0       # the RT off (the game's own shading, the A/B)
#
# The game folder is build-windows\game (python -I scripts/dev.py game), the profile is work\profile
# (its settings.ini holds the menu's rows), and the log is work\runs\rt\game.log.
param(
    [int]$Rt = 1,            # 1: the RT on for this run (the menu's Ray tracing row)
    [int]$Debug = 0,         # 1: the rays' picture in place of the scene; 2: the game's, the mismatches marked
    [int]$AoDebug = 0,       # 1: the ambient occlusion alone; 2: the arriving light alone; 3: the ray cache
    [int]$Ao = 0,            # the Ambient occlusion row's strength, in percent
    [int]$Gi = 0,            # the Bounce light row's strength, in percent
    [int]$Sun = 0,           # the Sun shadows row's strength, in percent
    [int]$Lights = 0,        # the Light shadows row's strength, in percent
    [int]$Ambient = 0,       # the Traced ambient row's strength, in percent
    [string]$Profile = "",   # the profile to play (its settings.ini): the checkout's work\profile by default
    [switch]$Sound,
    [switch]$Shots          # a screenshot every 60 presents, into work\runs\rt\shots-<the rows>
)
$ErrorActionPreference = "Stop"
$root = $PSScriptRoot
if (-not $root) { $root = Split-Path -Parent $MyInvocation.MyCommand.Path }
$game = Join-Path $root "build-windows\game"
if (-not (Test-Path (Join-Path $game "longshot.exe"))) {
    "no built game in $game (python -I scripts/dev.py game)"; exit 2
}
if (-not $Profile) { $Profile = Join-Path $root "work\profile" }
$out = Join-Path $root "work\runs\rt"
$user = Join-Path $root "work\user"
New-Item -ItemType Directory -Force $out, $user, (Join-Path $Profile "saves") | Out-Null
if (-not (Test-Path (Join-Path $Profile "profile.json"))) {
    Set-Content -Path (Join-Path $Profile "profile.json") -Value '{"v": 1, "name": "run-rt"}' -Encoding ascii
}

# The rows the RT reads for this run: the ones set here are written to the profile's settings.ini, so the
# game reads them at its start (the Ray tracing row is read as the device is made: a restart to change it).
$settings = Join-Path $Profile "settings.ini"
if (Test-Path $settings) {
    $lines = [System.Collections.Generic.List[string]](Get-Content $settings)
    $set = @{
        "ray_tracing" = $Rt; "ambient_occlusion" = $Ao; "bounce_light" = $Gi
        "sun_shadows" = $Sun; "light_shadows" = $Lights; "traced_ambient" = $Ambient
    }
    foreach ($k in $set.Keys) {
        $found = $false
        for ($i = 0; $i -lt $lines.Count; $i++) {
            if ($lines[$i] -match "^$k=") { $lines[$i] = "$k=$($set[$k])"; $found = $true; break }
        }
        if (-not $found) { $lines.Add("$k=$($set[$k])") }
    }
    Set-Content -Path $settings -Value $lines -Encoding utf8
    "rows set in $settings : ray_tracing=$Rt ambient_occlusion=$Ao bounce_light=$Gi sun_shadows=$Sun light_shadows=$Lights traced_ambient=$Ambient"
}

$env:LONGSHOT_PROFILE = $Profile
Remove-Item Env:HOS_HEADLESS -ErrorAction SilentlyContinue
$env:HOS_WINDOW_NOACTIVATE = "1"
if (-not $Sound) { $env:HOS_AUDIO = "0" }
$env:RX_VK_RT = "$Rt"
if ($Debug) { $env:RX_VK_RT_DEBUG = "$Debug" }
if ($AoDebug) { $env:RX_VK_AO_DEBUG = "$AoDebug" }
$env:LONGSHOT_BUILD_NAME = "ray tracing backport"
if ($Shots) {
    $shotDir = Join-Path $out "shots-$Rt-$Debug-$AoDebug-$Ao-$Gi-$Sun-$Lights-$Ambient"
    New-Item -ItemType Directory -Force $shotDir | Out-Null
    $env:RX_VK_SHOTS = $shotDir
    $env:RX_VK_SHOT_EVERY = "60"
    "shots into $shotDir"
}
"launching (RT=$Rt debug=$Debug ao_debug=$AoDebug); the log is $out\game.log"
$p = Start-Process -FilePath (Join-Path $game "longshot.exe") `
    -ArgumentList @("`"$(Join-Path $game 'data\image.bin')`"", "--user", "`"$user`"") `
    -WorkingDirectory $out -PassThru -NoNewWindow `
    -RedirectStandardOutput (Join-Path $out "stdout.txt") -RedirectStandardError (Join-Path $out "game.log")
"the game's pid is $($p.Id); close it with taskkill /PID $($p.Id)"
