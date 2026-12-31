# Records how the game's frames reach the screen with PresentMon (ETW: needs administrator, D50).
# Usage: tools\presentmon.ps1 [-Seconds 0]    start BEFORE the game; a UAC prompt asks for administrator.
# PresentMon waits for lithtech.exe, records it and stops when the game exits (or after -Seconds).
# Output: <game>\mm9revival\presentmon.csv; summary: py -3 tools\presentmon.py <that csv>
param(
  [string]$GameDir = 'C:\Program Files\GOG Galaxy\Games\Might and Magic 9',
  [string]$PresentMon = 'D:\Tools\PresentMon\PresentMon.exe',
  [int]$Seconds = 0
)
$ErrorActionPreference = 'Stop'
if (-not (Test-Path $PresentMon)) { throw "PresentMon not found: $PresentMon" }
$out = Join-Path $GameDir 'mm9revival\presentmon.csv'
if (Test-Path $out) { Move-Item -Force $out (Join-Path $GameDir 'mm9revival\presentmon.prev.csv') }
$pmArgs = @('--process_name', 'lithtech.exe', '--output_file', "`"$out`"", '--v1_metrics', '--terminate_on_proc_exit',
            '--stop_existing_session', '--no_track_input')
if ($Seconds -gt 0) { $pmArgs += @('--timed', "$Seconds", '--terminate_after_timed') }
Start-Process -FilePath $PresentMon -ArgumentList $pmArgs -Verb RunAs -WindowStyle Minimized
Write-Host "PresentMon started (minimized window); it writes $out and stops when the game exits."
