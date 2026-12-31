# Automatic game-speed runs (F3.6a, D76): for each timing variant the game starts, loads one save from the main
# menu by itself (auto_load), plays N world frames with no input and quits; then the pace / anim / frametime
# totals of each run are printed side by side. Settings go through an override INI (MM9R_INI_OVERRIDE);
# SaveGames\ and Minisaves\ are backed up and restored like tools\ab_run.ps1.
# Variants: stock60 (MinStep 0.01, precise 60, no carry), high (MinStep 0.001, MaxFps auto = display rate, no
# carry), highcarry (high + AnimCarry), highqpc (highcarry + Clock=qpc), stockfast (MinStep 0.01, limiter off: the stock speed-up above 100 fps).
# -Keys '300:67' presses game keys (DirectInput scan code) at world frames (F3.6b: 67 = F9 quick load);
# -ReturnSec N: Alt+Tab back N s after the game window is minimized (e.g. -Keys '300:56,300:15' = Alt+Tab).
# -Backend revival|gog picks the renderer. The summary also lists keys, loads, faults and the exit line.
# Usage: tools\pace_run.ps1 [-Save 'Start'] [-Variants stock60,high,highcarry] [-Frames 3600] [-Keys '300:67']
#        [-Backend revival|gog] [-Out <dir>]
param(
  [string]$Save = 'Start',
  [string[]]$Variants = @('stock60', 'high', 'highcarry'),
  [int]$Frames = 3600,
  [string]$Out = '',
  [string]$GameDir = 'C:\Program Files\GOG Galaxy\Games\Might and Magic 9',
  [int]$TimeoutSec = 240,
  [string]$Keys = '',
  [string]$Backend = '',
  [int]$ReturnSec = 0
)
$ErrorActionPreference = 'Stop'
$Variants = @($Variants | ForEach-Object { $_ -split "," } | Where-Object { $_ })  # -File passes "a,b" as one string
$root = Split-Path -Parent $PSScriptRoot
if (-not (Test-Path (Join-Path $GameDir 'lithtech.exe'))) { throw "not a game folder (no lithtech.exe): $GameDir" }
if (-not (Test-Path (Join-Path $GameDir 'mm9revival'))) { throw "mod not deployed (no mm9revival folder): $GameDir" }
if (Get-Process lithtech -ErrorAction SilentlyContinue | Where-Object { $_.Threads.Count -gt 1 }) { throw 'the game is running; close it first' }
if (-not (Test-Path (Join-Path $GameDir "SaveGames\$Save.HDR"))) { throw "save not found: SaveGames\$Save.HDR" }
if (-not $Out) { $Out = Join-Path $root ('re\captures\pace\' + (Get-Date -Format 'yyyyMMdd_HHmmss')) }
New-Item -ItemType Directory -Force $Out | Out-Null
$logPath = Join-Path $GameDir 'mm9revival\mm9revival.log'

$backup = Join-Path $Out 'state_backup'
foreach ($d in 'SaveGames', 'Minisaves') {
  $src = Join-Path $GameDir $d
  if (Test-Path $src) { Copy-Item -Recurse -Force $src (Join-Path $backup $d) }
}
function Restore-State {
  foreach ($d in 'SaveGames', 'Minisaves') {
    $b = Join-Path $backup $d
    $dst = Join-Path $GameDir $d
    if (Test-Path $b) {
      if (Test-Path $dst) { Remove-Item -Recurse -Force $dst }
      Copy-Item -Recurse -Force $b $dst
    }
  }
}

$timing = @{
  'stock60'   = @('Limiter=precise', 'MaxFps=60', 'MinStep=0.01', 'AnimCarry=0', 'Clock=stock')
  'high'      = @('Limiter=precise', 'MaxFps=auto', 'MinStep=0.001', 'AnimCarry=0', 'Clock=stock')
  'highcarry' = @('Limiter=precise', 'MaxFps=auto', 'MinStep=0.001', 'AnimCarry=1', 'Clock=stock')
  'highqpc'   = @('Limiter=precise', 'MaxFps=auto', 'MinStep=0.001', 'AnimCarry=1', 'Clock=qpc')
  'stockfast' = @('Limiter=off', 'MaxFps=0', 'MinStep=0.01', 'AnimCarry=0', 'Clock=stock')
}
$results = @()
try {
  foreach ($v in $Variants) {
    if (-not $timing.ContainsKey($v)) { throw "unknown variant: $v" }
    $ini = Join-Path $Out 'override.ini'
    $render = @()
    if ($Backend) { $render = @('[Render]', "Backend=$Backend") }
    @('[Game]', 'SkipIntro=1', '[Timing]') + $timing[$v] + $render + @(
      '[Debug]', 'TestProfile=0', "AutoLoad=$Save", "AutoLoadShots=$Frames", "AutoLoadQuit=$($Frames + 2)",
      "AutoLoadTimeoutSec=$TimeoutSec", 'AutoLoadPick=', "AutoLoadKeys=$Keys", "AutoLoadReturnSec=$ReturnSec", 'ShotFrames=', 'QuitAfterFrames=0'
    ) | Set-Content -Encoding ascii $ini
    $env:MM9R_INI_OVERRIDE = $ini
    $t0 = Get-Date
    $p = Start-Process -FilePath (Join-Path $GameDir 'lithtech.exe') -WorkingDirectory $GameDir -PassThru
    $env:MM9R_INI_OVERRIDE = $null
    $done = $p.WaitForExit(($TimeoutSec + 30) * 1000)
    if (-not $done) { Stop-Process -Id $p.Id -Force; $code = 'killed (timeout)' } else { $code = $p.ExitCode }
    $secs = [int]((Get-Date) - $t0).TotalSeconds
    Start-Sleep -Milliseconds 500
    Restore-State
    $tag = ($Save -replace '[ \\/:]', '_')
    $copy = Join-Path $Out "${v}_${tag}.log"
    if (Test-Path $logPath) { Copy-Item -Force $logPath $copy }
    $results += "== $v (exit $code in $secs s)"
    if (Test-Path $copy) {
      $results += @(Select-String -Path $copy -Pattern '\] (pace totals|anim totals|frametime totals|timing:|limiter: \[|auto_load: (key|game window|Alt\+Tab)|window_map: application|auto_load: .*exits|load: (server|LoadSaved|LoadGame)|fault:|fatal:|render: \[Render\])' |
        ForEach-Object { '  ' + ($_.Line -replace '^\[\s*\d+\]\s*', '') })
    }
  }
} finally {
  $env:MM9R_INI_OVERRIDE = $null
  Restore-State
}
$results | Set-Content -Encoding utf8 (Join-Path $Out 'summary.txt')
$results | Write-Output
Write-Output "out: $Out"
