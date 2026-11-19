# Whether the GPU is free for an automated run: dot-source this, then call Wait-GpuIdle before each start of a game.
#
#   . "$PSScriptRoot\gpu_idle.ps1"
#   Wait-GpuIdle            # returns when free; throws when it stayed busy (the caller then does offline work and says so)
#
# Free means: no longshot process, and the system's "GPU Engine" utilisation counters of the engines a game's frames compete for
# (3D and compute, every adapter), per process averaged over a few seconds, with the processes of the ignore list (the desktop's own: LONGSHOT_GPU_IDLE_IGNORE,
# default dwm,csrss) left out: no process above 10 percent and the rest summed under 10 percent. The video decode and encode engines are left out: a video playing does not take the 3D engine.
# When it is busy the check names the biggest users, waits a few minutes and looks again, a few times.
$script:GpuEngines = 'engtype_(3D|Compute|High Priority 3D|High Priority Compute)$'

# The processes whose use of the engines does not count: the desktop's own (and, on a PC that is used remotely, what streams it). LONGSHOT_GPU_IDLE_IGNORE, process names
# separated by commas, default dwm,csrss; a PC's own names (a remote desktop's, a fan controller's) go in its dev-env.ps1, never in the repository.
function Get-GpuIgnoreList {
    $v = $env:LONGSHOT_GPU_IDLE_IGNORE
    if ([string]::IsNullOrWhiteSpace($v)) { $v = "dwm,csrss" }
    return @($v -split "," | ForEach-Object { $_.Trim().ToLower() } | Where-Object { $_ })
}

# The rule, on measured use by process name (percent of the engines, averaged over the sample): busy when a process NOT on the ignore list uses more than MaxPercent,
# or the total without the ignored ones does. Returns Busy, Counted (the total that counts), Ignored (the total left out) and the rows, biggest first
function Measure-GpuUse($PerProcess, [string[]]$Ignore = (Get-GpuIgnoreList), [double]$MaxPercent = 10.0) {
    $rows = foreach ($k in $PerProcess.Keys) { [pscustomobject]@{ Process = $k; Percent = [double]$PerProcess[$k]; Ignored = ($Ignore -contains $k.ToLower()) } }
    $rows = @($rows | Sort-Object Percent -Descending)
    $counted = [double](($rows | Where-Object { -not $_.Ignored } | Measure-Object Percent -Sum).Sum)
    $ignored = [double](($rows | Where-Object { $_.Ignored } | Measure-Object Percent -Sum).Sum)
    $biggest = [double](($rows | Where-Object { -not $_.Ignored } | Measure-Object Percent -Maximum).Maximum)
    return [pscustomobject]@{ Busy = ($biggest -gt $MaxPercent -or $counted -gt $MaxPercent); Counted = [math]::Round($counted, 1); Ignored = [math]::Round($ignored, 1); Rows = $rows }
}

function Get-GpuBusyPercent([int]$Seconds = 6) {
    $samples = Get-Counter '\GPU Engine(*)\Utilization Percentage' -SampleInterval 1 -MaxSamples $Seconds -ErrorAction Stop
    $perPid = @{}
    foreach ($s in $samples) {
        foreach ($c in ($s.CounterSamples | Where-Object { $_.InstanceName -match $script:GpuEngines })) {
            $id = [int](($c.InstanceName -split '_')[1])
            $perPid[$id] = [double]$perPid[$id] + $c.CookedValue / $samples.Count
        }
    }
    $perName = @{}
    foreach ($id in $perPid.Keys) {
        $name = (Get-Process -Id $id -ErrorAction SilentlyContinue).ProcessName
        if (-not $name) { $name = "pid$id" }
        $perName[$name] = [double]$perName[$name] + $perPid[$id]
    }
    $v = Measure-GpuUse $perName
    foreach ($r in $v.Rows | Where-Object { $_.Percent -gt 0.5 }) { Write-Host ("  {0}: {1:N1}%{2}" -f $r.Process, $r.Percent, $(if ($r.Ignored) { " (ignored: the desktop's)" } else { "" })) }
    Write-Host ("  counted {0}%, ignored {1}% (ignore list: {2})" -f $v.Counted, $v.Ignored, ((Get-GpuIgnoreList) -join ","))
    return $v.Counted
}

function Wait-GpuIdle([int]$Tries = 4, [int]$WaitSeconds = 180, [double]$MaxPercent = 10.0) {
    for ($i = 1; $i -le $Tries; $i++) {
        $game = Get-Process longshot -ErrorAction SilentlyContinue
        $busy = if ($game) { 100.0 } else { Get-GpuBusyPercent }
        Write-Host ("GPU check {0}/{1}: {2}, busy {3}%" -f $i, $Tries, $(if ($game) { "a longshot process is running" } else { "no longshot process" }), $busy)
        if (-not $game -and $busy -le $MaxPercent) { return }
        if ($i -lt $Tries) { Start-Sleep -Seconds $WaitSeconds }
    }
    throw "the GPU is in use: not started"
}

# ---- the GPU lock: checking is not locking ----
# Two idle checks run at the same moment can both pass and both start a game, and several game instances on one GPU can hang or crash a PC. The lock is a file created atomically (FileMode.CreateNew: only one caller can create it) at $env:LONGSHOT_GPU_LOCK (set it in your shell's profile, one file for
# every driver on the PC; without it, longshot-gpu.lock in the temp folder). It holds who took it, when, the taker's process id and, once known, the game's. It is
# stale only when its recorded process (the game's, else the taker's) is gone, or it is older than 30 minutes.
#
#   Enter-GpuLock "my check"            # before Wait-GpuIdle and the start; throws when someone else holds it past the wait
#   try { Wait-GpuIdle; ...start the game...; Set-GpuLockGame (Get-Process longshot).Id; ... } finally { Exit-GpuLock }
function Get-GpuLockPath { if ($env:LONGSHOT_GPU_LOCK) { $env:LONGSHOT_GPU_LOCK } else { Join-Path ([IO.Path]::GetTempPath()) "longshot-gpu.lock" } }

function Read-GpuLock([string]$Path) {
    try { return Get-Content -LiteralPath $Path -Raw -ErrorAction Stop | ConvertFrom-Json } catch { return $null }
}

# $true when the lock at $Path may be taken over: its recorded process is gone, it is older than MaxMinutes, or it cannot be read and is older than a minute
function Test-GpuLockStale([string]$Path, [int]$MaxMinutes = 30) {
    $lock = Read-GpuLock $Path
    if (-not $lock) { return ((Get-Date) - (Get-Item -LiteralPath $Path -ErrorAction SilentlyContinue).LastWriteTime).TotalSeconds -gt 60 }
    if (([DateTimeOffset]::UtcNow.ToUnixTimeSeconds() - [int64]$lock.since_unix) / 60.0 -gt $MaxMinutes) { return $true }   # (seconds since 1970: no date text to misread)
    $recorded = if ($lock.game_pid) { [int]$lock.game_pid } else { [int]$lock.pid }
    return -not (Get-Process -Id $recorded -ErrorAction SilentlyContinue)
}

function Write-GpuLock([string]$Path, $Content) {
    $tmp = "$Path.$PID.tmp"
    Set-Content -LiteralPath $tmp -Value ($Content | ConvertTo-Json -Compress) -Encoding ascii
    Move-Item -LiteralPath $tmp -Destination $Path -Force
}

# Takes the lock for the calling shell. Waits up to WaitSeconds for another holder (stale ones are taken over); throws when it could not.
function Enter-GpuLock([string]$Who = "a longshot check", [int]$WaitSeconds = 900, [string]$Path = (Get-GpuLockPath), [int]$MaxMinutes = 30, [int]$PollSeconds = 15) {
    New-Item -ItemType Directory -Force (Split-Path -Parent ([IO.Path]::GetFullPath($Path))) | Out-Null
    $content = [ordered]@{ who = $Who; since = (Get-Date).ToString("s"); since_unix = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds(); pid = $PID; game_pid = $null }
    $deadline = (Get-Date).AddSeconds($WaitSeconds)
    while ($true) {
        try {
            $stream = [IO.File]::Open($Path, [IO.FileMode]::CreateNew, [IO.FileAccess]::Write, [IO.FileShare]::None)   # (atomic: one caller creates it)
            $bytes = [Text.Encoding]::ASCII.GetBytes(($content | ConvertTo-Json -Compress))
            $stream.Write($bytes, 0, $bytes.Length)
            $stream.Dispose()
            Write-Host "GPU lock taken by $Who ($Path)"
            return
        } catch [IO.IOException] {
            $held = Read-GpuLock $Path
            if ($held -and [int]$held.pid -eq $PID) { Write-GpuLock $Path $content; return }   # (this shell's own: taken again)
            if (Test-GpuLockStale $Path $MaxMinutes) {
                Write-Host ("GPU lock at {0} is stale (held by {1}, since {2}): taken over" -f $Path, $(if ($held) { $held.who } else { "?" }), $(if ($held) { $held.since } else { "?" }))
                Remove-Item -LiteralPath $Path -Force -ErrorAction SilentlyContinue
                continue
            }
            if ((Get-Date) -gt $deadline) { throw ("the GPU lock is held by {0} (since {1}, process {2}): not started" -f $held.who, $held.since, $held.pid) }
            Write-Host ("GPU lock held by {0} since {1}: waiting" -f $held.who, $held.since)
            Start-Sleep -Seconds $PollSeconds
        }
    }
}

# Records the game's process id in this shell's lock, so the lock is stale only when the game is gone
function Set-GpuLockGame([int]$GamePid, [string]$Path = (Get-GpuLockPath)) {
    $lock = Read-GpuLock $Path
    if (-not $lock -or [int]$lock.pid -ne $PID) { return }
    Write-GpuLock $Path ([ordered]@{ who = $lock.who; since = $lock.since; since_unix = $lock.since_unix; pid = $lock.pid; game_pid = $GamePid })
}

# Gives the lock up (only this shell's own). Call it in a finally block, after the game has exited
function Exit-GpuLock([string]$Path = (Get-GpuLockPath)) {
    $lock = Read-GpuLock $Path
    if ($lock -and [int]$lock.pid -eq $PID) { Remove-Item -LiteralPath $Path -Force -ErrorAction SilentlyContinue; Write-Host "GPU lock released" }
}
