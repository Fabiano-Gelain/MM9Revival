# Save list run (G1b1): the game starts, skips the intro, clicks Load Game on the main menu (AutoLoad=@menu: frames
# count from the main menu), turns the mouse wheel down 3 notches and up 1 on the load screen, with shots between,
# then quits; tools/save_list_check.py compares the save_list meter's rows and scroll lines with the .HDR files.
# Load Game hotspot (36,142) 209x100 (main menu init 0x10036eb0, loadgameanim.pcx); canvas points (800x600) shifted
# by the backend's UI offset (16:9 +133, 21:9 +300). No save is written.
# Usage: tools\save_list_run.ps1 [-Backend ourswide] [-Out <dir>]
# Output: re\captures\save_list\<time>\ (ab_run files, shots) + summary.txt; exit 1 when the check fails.
param(
  [string]$Backend = 'ourswide',
  [string]$Out = ''
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not $Out) { $Out = Join-Path $root ('re\captures\save_list\' + (Get-Date -Format 'yyyyMMdd_HHmmss')) }
New-Item -ItemType Directory -Force $Out | Out-Null
$dx = @{ ourswide = 133; ourswide21 = 300 }
$d = if ($dx.ContainsKey($Backend)) { $dx[$Backend] } else { 0 }
$x = 400 + $d
$c = "30:L:$(140 + $d):192,150:D:${x}:300,170:D:${x}:300,190:D:${x}:300,230:U:${x}:300"
& (Join-Path $PSScriptRoot 'ab_run.ps1') -Saves '@menu' -Backends $Backend -Shots '120,210,260' -Quit 280 `
  -Clicks $c -Meters 'save_list=1' -Out $Out -TimeoutSec 120 | Out-Null
$summary = Join-Path $Out 'summary.txt'
$log = Join-Path $Out "${Backend}_@menu.log"
if (-not (Test-Path $log)) {
  'no log' | Set-Content $summary
  Write-Output $summary
  exit 1
}
Select-String -Path $log -Pattern 'save_list: |auto_load: world frame \d+: (left|wheel)|run:' |
  ForEach-Object { $_.Line } | Set-Content $summary
$chk = & py -3 (Join-Path $PSScriptRoot 'save_list_check.py') $log
$code = $LASTEXITCODE
$chk | Add-Content $summary
$chk
Write-Output $summary
exit $code
