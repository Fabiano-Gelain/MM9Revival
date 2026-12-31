# Widescreen menu sweep (F4.1b): for each game screen opened by a key from the world, one A/B run (tools\ab_run.ps1)
# with the 4:3 backend and the wide ones, then tools/ui_shift.py per wide backend (dx 133 at 16:9, 300 at 21:9).
# Usage: tools\menu_sweep.ps1 [-Save 'Start'] [-Menus 'I','B'] [-Wide ourswide,ourswide21] [-At 200] [-Shots '180,500']
# Output: re\captures\sweep\<time>\<menu>\ (ab_run files) + summary.txt; exit 1 when any ui_shift found a bad draw.
param(
  [string]$Save = 'Start',
  [string[]]$Menus = @(),
  [string[]]$Wide = @('ourswide', 'ourswide21'),
  [int]$At = 200,
  [string]$Shots = '180,500'
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
# Game bindings (autoexec.cfg rangebind, DIK scan codes; input_window.md).
$keys = [ordered]@{
  I = 23; B = 48; M = 50; N = 49; J = 36; Q = 16; R = 19; Z = 44; F = 33; H = 35; Esc = 1; Tab = 15
}
$names = @{
  I = 'Inventory'; B = 'SpellBook'; M = 'Map'; N = 'Notes'; J = 'Journal'; Q = 'Quest'; R = 'Rest'; Z = 'QuickRef'
  F = 'PartyFormation'; H = 'CombatHistory'; Esc = 'PauseGame'; Tab = 'ToggleCharacter'
}
$dx = @{ ourswide = 133; ourswide21 = 300 }
if ($Menus.Count -eq 0) { $Menus = @($keys.Keys) }
$out = Join-Path $root ('re\captures\sweep\' + (Get-Date -Format 'yyyyMMdd_HHmmss'))
New-Item -ItemType Directory -Force $out | Out-Null
$summary = Join-Path $out 'summary.txt'
$bad = 0
foreach ($m in $Menus) {
  if (-not $keys.Contains($m)) { throw "unknown menu key: $m (known: $($keys.Keys -join ', '))" }
  $dir = Join-Path $out $m
  & (Join-Path $PSScriptRoot 'ab_run.ps1') -Saves $Save -Backends (@('ourslight') + $Wide) -Shots $Shots `
    -Keys "${At}:$($keys[$m])" -Out $dir | Out-Null
  foreach ($w in $Wide) {
    $stock = Join-Path $dir "ourslight_$Save.log"
    $wl = Join-Path $dir "${w}_$Save.log"
    $res = & py -3 (Join-Path $PSScriptRoot 'ui_shift.py') $stock $wl --dx $dx[$w] --by-rect 2>&1
    if ($LASTEXITCODE -ne 0) { $bad++ }
    "== $m ($($names[$m])) $w" | Add-Content $summary
    $res | Add-Content $summary
  }
}
Get-Content $summary
"sweep: $out ($bad wide runs with bad draws)"
if ($bad) { exit 1 }
