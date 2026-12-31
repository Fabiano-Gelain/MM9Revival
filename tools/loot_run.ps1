# Identify on the loot screen (G3b): the game loads a save in front of a closed chest, Enter (Use) opens it, key 1
# picks character 1 and right-clicks the first chest row (not skilled: only the voice), key 4 picks character 4 and
# right-clicks it again (identified: name and tan font), then a right click on an identified row (the description).
# Checks the items and loot_identify lines. ab_run.ps1 backs up and restores SaveGames.
# Usage: tools\loot_run.ps1 [-Save Loot] [-Off] [-Out <dir>]   (-Off: LootIdentify=0, the stock screen)
# Output: re\captures\loot_run\<time>\ (ab_run files, shots) + summary.txt; exit 1 = a check failed.
param(
  [string]$Save = 'Loot',
  [switch]$Off,
  [string]$Out = ''
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not $Out) { $Out = Join-Path $root ('re\captures\loot_run\' + (Get-Date -Format 'yyyyMMdd_HHmmss')) }
New-Item -ItemType Directory -Force $Out | Out-Null
# Points are canvas (800x600) + 133 for 16:9; first chest row text at canvas (214..382, 116..148), TREASURE-COORDS.TXT.
$row = '423:132'
$clicks = @("150:R:$row", "230:R:$row", "330:R:$row")
# Keys: 28 Enter (Use), 2 = key 1, 5 = key 4.
$keys = @('60:28', '130:2', '210:5')
$meters = 'items=1,sound=1'
$runArgs = @{ Saves = $Save; Backends = 'ourswide'; Shots = '125,200,280,360'; Quit = 380; Keys = ($keys -join ',');
           Clicks = ($clicks -join ','); Meters = $meters; Out = $Out; TimeoutSec = 90 }
if ($Off) { $runArgs.IniExtra = 'Game.LootIdentify=0' }
& (Join-Path $PSScriptRoot 'ab_run.ps1') @runArgs | Out-Null
$bad = 0
$log = Join-Path $Out ('ourswide_' + ($Save -replace '[ \\/:]', '_') + '.log')
$lines = @(if (-not (Test-Path $log)) { 'BAD no log'; $bad++ } else {
  $m = @(Select-String -Path $log -Pattern '\] (items|loot_identify|sound): |loot' | ForEach-Object { $_.Line })
  $m
  $has = { param($p) @($m | Where-Object { $_ -match $p }).Count -gt 0 }
  $checks = if ($Off) { [ordered]@{
    'off: stock right click (description)' = & $has 'right click on the chest''s list, character \d: description \(stock, off\)'
    'off: no green rows' = -not (& $has 'chest rows in green')
  } } else { [ordered]@{
    'loot_identify on, game functions matched' = & $has 'loot_identify: on, game functions matched'
    'chest opened with a green row' = & $has 'chest rows in green \(not identified\): [1-9]'
    'character 1: not skilled, voice only' = & $has 'chest''s list, character 1: identify: not skilled'
    'character 4: identified' = & $has 'chest''s list, character 4: identify: identified'
    'the row now identified' = & $has 'after, chest \d: .* identified 1,'
    'identified row: the description' = & $has 'chest''s list, character 4: description$'
  } }
  foreach ($c in $checks.GetEnumerator()) { if ($c.Value) { "ok  $($c.Key)" } else { "BAD $($c.Key)"; $bad++ } }
})
$lines += "result: $(if ($bad) { "FAILED ($bad)" } else { 'ok' })"
$lines | Out-File -Encoding utf8 (Join-Path $Out 'summary.txt')
$lines
exit [int]($bad -gt 0)
