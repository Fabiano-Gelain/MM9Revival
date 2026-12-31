# Map flags (G2b3): the game loads a save, opens the map, places a flag with a note (accents, game keys typed as
# letters), one without, drags the map, places and deletes a third, saves, quick loads and opens the map again. Checks
# the map_flags meter: what was placed, that no key action passed while typing, and the same flags after the load.
# ab_run.ps1 backs up and restores SaveGames, Minisaves and the map records.
# Usage: tools\flags_run.ps1 [-Save Island] [-Out <dir>]
# Output: re\captures\flags_run\<time>\ (ab_run files, shots) + summary.txt; exit 1 = a check failed.
param(
  [string]$Save = 'Island',
  [string]$Out = ''
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not $Out) { $Out = Join-Path $root ('re\captures\flags_run\' + (Get-Date -Format 'yyyyMMdd_HHmmss')) }
New-Item -ItemType Directory -Force $Out | Out-Null
# Points are canvas (800x600) + 133 for 16:9. Row of colors: x = 66 + 26 * color, y 578.
$clicks = @(
  '90:L:225:578', '100:L:433:300',                                     # blue, placed at canvas (300,300)
  '165:L:277:578', '175:L:583:250',                                    # green at (450,250)
  '195:V:438:290',                                                     # mouse over the blue one: its note
  '210:H:500:420', '214:V:520:430', '218:V:540:440', '222:E:540:440',  # a drag places nothing
  '235:L:199:578', '245:L:633:400', '262:R:638:390',                   # red at (500,400), deleted
  '270:D:533:300', '274:D:533:300', '310:L:853:565')                   # zoom out, close
# 1000 + code = a letter posted as text; below that real keys: 50 M, 23 I, 67 F9, 28 Enter, 1 Esc, 63 F5.
$keys = @('60:50', '110:1080', '113:1111', '116:1231', '119:1227', '122:1111', '125:1032', '128:50', '134:23',
          '140:67', '155:28', '185:1', '253:28', '335:63', '390:67', '800:50')
& (Join-Path $PSScriptRoot 'ab_run.ps1') -Saves $Save -Backends ourswide -Shots '85,150,205,230,300,830' -Quit 845 `
  -Keys ($keys -join ',') -Clicks ($clicks -join ',') -Meters 'map_pos=1,map_fog=1,map_flags=1' -Out $Out `
  -TimeoutSec 90 | Out-Null
$bad = 0
$log = Join-Path $Out ('ourswide_' + ($Save -replace '[ \\/:]', '_') + '.log')
$lines = @(if (-not (Test-Path $log)) { 'BAD no log'; $bad++ } else {
  $m = @(Select-String -Path $log -Pattern '\] (map|map_pos|map_fog|map_flags): |keys lost' | ForEach-Object { $_.Line })
  $m
  $at = { param($p) @(0..($m.Count - 1) | Where-Object { $m[$_] -match $p }) }
  $open = & $at 'map_flags: \S+ floor .* flags here'
  $flagsOf = { param($i) @($m[($i + 1)..($m.Count - 1)] | Where-Object { $_ -match 'map_flags:   flag' } |
                           ForEach-Object { $_ -replace '^.*map_flags:', '' }) }
  $held = @($m | Where-Object { $_ -match 'key action (\d+) held back' })
  $note = @($m | Where-Object { $_ -match 'note of flag 0 kept \(Enter\)' })
  $checks = [ordered]@{
    '3 flags placed (none by the drag)' = (& $at 'flag \d+ placed').Count -eq 3
    'M, I and F9 held back while typing' = ($held -match 'action 121 ') -and ($held -match 'action 118 ') -and ($held -match 'action 138 ')
    'note kept by Enter, with M and I typed' = $note.Count -eq 1 -and $note[0] -match ' mi"'
    'Esc leaves the second without a note' = (& $at 'note of flag 1 unchanged \(Esc\): ""').Count -eq 1
    'right click deletes the third' = (& $at 'flag 2 deleted, 2 left').Count -eq 1
    'record: 2 flags written and read' = (& $at 'save "quicksave".* 2 flags').Count -eq 1 -and (& $at 'load "quicksave".* 2 flags').Count -eq 1
    'map opened twice, 2 flags after the load' = $open.Count -eq 2 -and $m[$open[-1]] -match ': 2 flags here' -and (& $flagsOf $open[-1]).Count -eq 2
    'our draw used' = -not ($m -match 'stock draw|map: off|map_flags: off|\(off\)')
  }
  foreach ($c in $checks.GetEnumerator()) { if ($c.Value) { "ok  $($c.Key)" } else { "BAD $($c.Key)"; $bad++ } }
})
$lines += "result: $(if ($bad) { "FAILED ($bad)" } else { 'ok' })"
$lines | Out-File -Encoding utf8 (Join-Path $Out 'summary.txt')
$lines
exit [int]($bad -gt 0)
