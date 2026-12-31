# Screenshots for the site: starts the game once with the settings of one round; the player loads the saves and presses
# Num8 (NumLock on) in each. When the game closes, the shots go to re\captures\site\<round>\<save>_<n>.bmp (lossless).
# Usage: tools\site_shots.ps1 -Round mod|original|plain|raw [-Saves 'Site1,Site2'] [-Shots 180,300] [-DryRun]
# -Saves: no player; each save is loaded, shot at those world frames and closed by tools\ab_run.ps1 (which puts the
# player's saves and autoexec.cfg back; -Keys frame:scancode or -Clicks frame:L:x:y opens a screen first; save '@menu' = main menu; -Extra Section.Key=Value adds keys, as there), images in re\captures\site\<round>\auto.
#   mod       the settings the package ships, with MSAA 8x and the water reflection at full size
#   original  the game's own renderer (GOG wrapper, 800x600), our lighting, map, loot and save list changes off
#   plain     our renderer, same view and size as mod, every shadow, light and water effect off
#   raw       mod with point textures, point menus and no MSAA
# Settings go through an override INI (MM9R_INI_OVERRIDE); mm9revival.ini is not edited. Saves are left as the player
# leaves them (the views are saved during the mod round); autoexec.cfg is restored.
param(
  [Parameter(Mandatory = $true)][ValidateSet('mod', 'original', 'plain', 'raw')][string]$Round,
  [string]$GameDir = 'C:\Program Files\GOG Galaxy\Games\Might and Magic 9',
  [string]$Out = '',
  [string]$Saves = '',
  [string]$Shots = '180,300',
  [string]$Keys = '',
  [string]$Clicks = '',
  [string]$Extra = '',
  [switch]$DryRun
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not $Out) { $Out = Join-Path $root 're\captures\site' }
$dir = Join-Path $Out $Round
New-Item -ItemType Directory -Force $dir | Out-Null
$dir = (Resolve-Path $dir).Path

$set = @{ 'Debug.TestProfile' = '0'; 'Debug.TestKeys' = '0'; 'Debug.ShotKey' = 'Num8'; 'Game.SkipIntro' = '1'
          'Render.MSAA' = '8'; 'Render.WaterMirrorScale' = '100' }
$off = @{ 'Render.FixedSun' = '0'; 'Render.WaterBright' = '100' }
foreach ($k in 'Shadows', 'PropShadows', 'FarShadows', 'LampShadows', 'ModelShade', 'CharLight', 'LampPixel', 'LampMode',
               'DarkModels', 'PartyLight', 'WaterMirror', 'WaterWaves', 'WaterRain', 'WaterClear', 'WaterOpaque',
               'WaterShore') { $off["Render.$k"] = '0' }
switch ($Round) {
  'plain' { $set += $off }
  'original' { $set += $off; $set['Render.Backend'] = 'gog'; $set['Debug.SaveList'] = '0'; foreach ($k in 'LootIdentify', 'MapFog', 'MapZoom') { $set["Game.$k"] = '0' } }
  'raw' { $set['Render.MSAA'] = '0'; $set['Render.TextureFilter'] = 'point'; $set['Render.UiFilter'] = 'point' }
}
# The shipped settings with this round's values in place; a key they lack goes right under its section.
$left = @{} + $set
$sec = ''
$lines = foreach ($line in [IO.File]::ReadAllLines((Join-Path $root 'config\mm9revival.ini'))) {
  if ($line -match '^\[(\w+)\]') { $sec = $Matches[1] }
  elseif ($line -match '^(\w+)=' -and $set.ContainsKey("$sec.$($Matches[1])")) {
    $k = "$sec.$($Matches[1])"; $line = "$($Matches[1])=$($set[$k])"; $left.Remove($k)
  }
  $line
}
$ini = Join-Path $dir 'override.ini'
$text = foreach ($line in $lines) {
  $line
  if ($line -match '^\[(\w+)\]') {
    foreach ($k in @($left.Keys | Where-Object { $_.StartsWith($Matches[1] + '.') })) { "$($k.Split('.')[1])=$($left[$k])" }
  }
}
[IO.File]::WriteAllLines($ini, [string[]]$text)
if ($Saves) {
  # Every shipped key goes along, so the player's own ini does not show in the images. ab_run splits on commas: a value
  # with one is left out (PartyLightColor, whose built-in default is the shipped value).
  $sec = ''
  $all = foreach ($line in $text) {
    if ($line -match '^\[(\w+)\]') { $sec = $Matches[1] }
    elseif ($line -match '^(\w+)=([^,]+)$' -and ($sec -in 'Render', 'Game', 'Fixes', 'Timing' -or $Matches[1] -in 'TestKeys', 'SaveList')) { "$sec.$line" }
  }
  $be = if ($Round -eq 'original') { 'gog' } else { 'ourswide' }
  if ($DryRun) { "ab_run: backend $be, saves $Saves, $(@($all).Count) keys"; $all; $Extra; return }
  & (Join-Path $PSScriptRoot 'ab_run.ps1') -Saves ($Saves -split ',') -Backends $be -Shots $Shots -Out (Join-Path $dir 'auto') -GameDir $GameDir -Keys $Keys -Clicks $Clicks -IniExtra ((@($all) + @($Extra | Where-Object { $_ })) -join ',')
  return
}
if ($DryRun) { "settings: $ini"; return }

if (-not (Test-Path (Join-Path $GameDir 'mm9revival'))) { throw "mod not deployed: $GameDir" }
if (Get-Process lithtech -ErrorAction SilentlyContinue | Where-Object { $_.Threads.Count -gt 1 }) { throw 'the game is running; close it first' }
$cfg = Join-Path $GameDir 'autoexec.cfg'
$cfgCopy = Join-Path $dir 'autoexec.cfg'
Copy-Item -Force $cfg $cfgCopy
$env:MM9R_INI_OVERRIDE = $ini
try {
  $p = Start-Process -FilePath (Join-Path $GameDir 'lithtech.exe') -WorkingDirectory $GameDir -PassThru
  $env:MM9R_INI_OVERRIDE = $null
  $p.WaitForExit()
} finally {
  $env:MM9R_INI_OVERRIDE = $null
  Copy-Item -Force $cfgCopy $cfg
}
Start-Sleep -Milliseconds 500

# The log names the save loaded before each shot. Our renderer also writes the full-size image as <name>_hi.bmp.
$log = Join-Path $GameDir ("mm9revival\mm9revival.{0}.log" -f $p.Id)  # used when a leftover process held the usual one
if (-not (Test-Path $log)) { $log = Join-Path $GameDir 'mm9revival\mm9revival.log' }
Copy-Item -Force $log (Join-Path $dir ('session_{0:yyyyMMdd_HHmmss}.log' -f (Get-Date)))
$save = 'menu'
$count = 0
foreach ($line in [IO.File]::ReadAllLines($log)) {
  if ($line -match 'load: LoadSavedGame\("([^"]+)"') { $save = $Matches[1] }
  elseif ($line -match 'shot: frame \d+ \(key\) -> (.+?\.bmp);') {
    $src = $Matches[1]
    $hi = $src -replace '\.bmp$', '_hi.bmp'
    if (Test-Path $hi) { $src = $hi }
    if (-not (Test-Path $src)) { "missing: $src"; continue }
    $n = 1
    do { $dst = Join-Path $dir ('{0}_{1}.bmp' -f $save, $n); $n++ } while (Test-Path $dst)
    Copy-Item $src $dst
    $count++
    "shot: $dst"
  }
}
"round ${Round}: $count shots"
