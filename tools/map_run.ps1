# Map screen run (G2b1): per save the game starts, loads it, opens the map (key M), zooms with the wheel, drags,
# zooms out to the whole map and in again with the + button, with a shot after each, then quits. The map_pos meter's
# lines (our world-to-pixel result against the screen's own) go to summary.txt.
# Canvas points (800x600) are shifted by the backend's UI offset (16:9 +133, 21:9 +300). No save is written.
# Usage: tools\map_run.ps1 [-Saves Church,Island] [-Backend ourswide] [-Out <dir>]
# Output: re\captures\map_run\<time>\ (ab_run files, shots) + summary.txt; exit 1 when a save has no "map_pos: ok",
# the zoom or the drag did not arrive, or the stock draw was used.
param(
  [string[]]$Saves = @('Church', 'Island', 'Sewer'),
  [string]$Backend = 'ourswide',
  [string]$Out = ''
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not $Out) { $Out = Join-Path $root ('re\captures\map_run\' + (Get-Date -Format 'yyyyMMdd_HHmmss')) }
New-Item -ItemType Directory -Force $Out | Out-Null
$dx = @{ ourswide = 133; ourswide21 = 300 }
$d = if ($dx.ContainsKey($Backend)) { $dx[$Backend] } else { 0 }
$x = 400 + $d
$c = @("98:V:${x}:300", "100:U:${x}:300", "102:U:${x}:300", "104:U:${x}:300",
       "160:H:${x}:300", "164:V:$($x - 60):280", "168:V:$($x - 120):260", "172:E:$($x - 120):260")
200..209 | ForEach-Object { $c += "${_}:D:${x}:300" }
$c += 260, 270, 280 | ForEach-Object { "${_}:L:$(608 + $d):578" }
& (Join-Path $PSScriptRoot 'ab_run.ps1') -Saves $Saves -Backends $Backend -Shots '90,150,190,250,330' -Quit 340 `
  -Keys '60:50' -Clicks ($c -join ',') -Meters 'map_pos=1' -Out $Out -TimeoutSec 120 | Out-Null
$summary = Join-Path $Out 'summary.txt'
$bad = 0
$lines = @(foreach ($s in $Saves) {
  "== $s"
  $log = Join-Path $Out ("${Backend}_" + ($s -replace '[ \\/:]', '_') + '.log')
  if (-not (Test-Path $log)) { '  BAD no log'; $bad++; continue }
  $m = @(Select-String -Path $log -Pattern '\] (map|map_pos): |keys lost|MapScreen|art loader' | ForEach-Object { $_.Line })
  $m | ForEach-Object { "  $_" }
  foreach ($want in 'map_pos: ok', 'map: zoom 1\.953', 'map: map released') {
    if (-not ($m -match $want)) { "  BAD missing: $want"; $bad++ }
  }
  if ($m -match 'stock draw|map: off') { '  BAD our draw not used'; $bad++ }
})
$lines += "result: $(if ($bad) { "FAILED ($bad)" } else { 'ok' })"
$lines | Out-File -Encoding ascii $summary
$lines
exit [int]($bad -gt 0)
