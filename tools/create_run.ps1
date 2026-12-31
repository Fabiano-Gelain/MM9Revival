# Character creation run (F4.3b): for each backend the game starts, skips the intro, clicks New Game on the main
# menu (AutoLoad=@menu: frames count from the main menu), then on the creation screen clicks face 2, types two
# letters in the name, clicks face 3, presses key 4 (select character 4), with shots between; the create meter logs
# every command, the clicks its controls took or refused and the name caret. Clicks are canvas points (800x600)
# shifted by the backend's UI offset (16:9 +133, 21:9 +300).
# Usage: tools\create_run.ps1 [-Backends gog,ourslight,ourswide,ourswide21] [-Out <dir>]
# Output: re\captures\create\<time>\<backend>\ (ab_run files: <backend>_@menu.log, shots) + summary.txt (create: lines
# and tools/create_check.py); exit 1 when the check fails.
param(
  [string[]]$Backends = @('gog', 'ourslight', 'ourswide', 'ourswide21'),
  [string]$Out = ''
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not $Out) { $Out = Join-Path $root ('re\captures\create\' + (Get-Date -Format 'yyyyMMdd_HHmmss')) }
New-Item -ItemType Directory -Force $Out | Out-Null
$dx = @{ ourswide = 133; ourswide21 = 300 }
# frame:L:x:y on the 800x600 canvas. New Game hotspot (36,30) 209x100 (main menu init 0x10036eb5); face i hotspot
# (703, 13 + 100 i) 60x80 (creation init 0x10014946).
$clicks = @(@(30, 140, 80), @(200, 733, 153), @(360, 733, 253))
# Keys: A, B typed into the name (frames 260, 280); 5 = key '4' (select character 4, command 0x400) at 440.
$keys = '260:30,280:48,440:5'
$shots = '120,240,330,420,500'
$summary = Join-Path $Out 'summary.txt'
foreach ($be in $Backends) {
  $d = if ($dx.ContainsKey($be)) { $dx[$be] } else { 0 }
  $c = ($clicks | ForEach-Object { "$($_[0]):L:$($_[1] + $d):$($_[2])" }) -join ','
  & (Join-Path $PSScriptRoot 'ab_run.ps1') -Saves '@menu' -Backends $be -Shots $shots -Quit 520 -Keys $keys `
    -Clicks $c -Out (Join-Path $Out $be) -TimeoutSec 120 | Out-Null
  "== $be (clicks $c)" | Add-Content $summary
  $log = Join-Path $Out "$be\${be}_@menu.log"
  if (Test-Path $log) {
    Select-String -Path $log -Pattern 'create: |create totals|auto_load: (menu|world frame \d+: left|key scan \d+ down)|run:' |
      ForEach-Object { $_.Line } | Add-Content $summary
  } else {
    'no log' | Add-Content $summary
  }
}
$chk = & py -3 (Join-Path $PSScriptRoot 'create_check.py') $Out
$code = $LASTEXITCODE
$chk | Add-Content $summary
$chk
Write-Output $summary
exit $code
