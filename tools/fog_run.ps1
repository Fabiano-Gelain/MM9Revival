# Explored areas on the map screen (G2b2): per save the game starts, loads it, opens the map, walks, opens the map
# again, quicksaves, walks on, quick loads and opens the map a last time. Checks the map_fog meter: the map grows
# with the walk, every point of the path is shown, the record read by the quick load is the one written by the save.
# ab_run.ps1 backs up and restores SaveGames, Minisaves and the map records.
# Usage: tools\fog_run.ps1 [-Saves Island] [-Out <dir>]
# Output: re\captures\fog_run\<time>\ (ab_run files, shots 90/730/1730) + summary.txt; exit 1 = a check failed.
param(
  [string[]]$Saves = @('Island'),
  [string]$Out = ''
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not $Out) { $Out = Join-Path $root ('re\captures\fog_run\' + (Get-Date -Format 'yyyyMMdd_HHmmss')) }
New-Item -ItemType Directory -Force $Out | Out-Null
# DIK 50 = M (map), 200 = up arrow (Forward), 63 = F5 (quicksave), 67 = F9 (quick load); click = the check button.
$ok = '853:565'
& (Join-Path $PSScriptRoot 'ab_run.ps1') -Saves $Saves -Backends ourswide -Shots '90,730,1730' -Quit 1750 `
  -Keys '60:50,150:200:500,700:50,810:63,870:200:350,1280:67,1690:50' -Clicks "110:L:$ok,760:L:$ok" `
  -Meters 'map_pos=1,map_fog=1' -Out $Out -TimeoutSec 120 | Out-Null
$bad = 0
$lines = @(foreach ($s in $Saves) {
  "== $s"
  $log = Join-Path $Out ('ourswide_' + ($s -replace '[ \\/:]', '_') + '.log')
  if (-not (Test-Path $log)) { '  BAD no log'; $bad++; continue }
  $m = @(Select-String -Path $log -Pattern '\] (map|map_pos|map_fog): |keys lost|callback list full' | ForEach-Object { $_.Line })
  $m | ForEach-Object { "  $_" }
  $open = @($m | Where-Object { $_ -match 'map_fog: (ok|DIFFERS) ' })
  $n = @($open | ForEach-Object { if ($_ -match ': (\d+) cells') { [int]$Matches[1] } })
  $put = if ("$($m -match 'map_fog: save "quicksave"')" -match '(\d+) cells') { [int]$Matches[1] } else { -1 }
  $got = if ("$($m -match 'map_fog: load "quicksave"')" -match '(\d+) cells') { [int]$Matches[1] } else { -2 }
  $checks = [ordered]@{
    '3 openings, all ok' = $open.Count -eq 3 -and -not ($open -match 'DIFFERS')
    'the walk adds cells' = $n.Count -eq 3 -and $n[1] -gt $n[0] + 3
    'quick load reads what the quicksave wrote' = $put -eq $got -and $put -gt 0
    'after the load the map is the saved one (+1 cell at most)' = $n.Count -eq 3 -and $n[2] -le $put + 1
  }
  foreach ($c in $checks.GetEnumerator()) { if ($c.Value) { "  ok  $($c.Key)" } else { "  BAD $($c.Key)"; $bad++ } }
})
$lines += "result: $(if ($bad) { "FAILED ($bad)" } else { 'ok' })"
$lines | Out-File -Encoding ascii (Join-Path $Out 'summary.txt')
$lines
exit [int]($bad -gt 0)
