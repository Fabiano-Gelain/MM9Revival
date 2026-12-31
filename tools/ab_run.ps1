# Automatic A/B screenshot runs (F3.3a, D53-D55): for each save and backend the game starts, loads the save
# from the main menu by itself (auto_load), takes shots at the given world frames and quits; then abdiff
# compares the backends. Settings go through an override INI (MM9R_INI_OVERRIDE): mm9revival.ini is not edited.
# SaveGames\ and Minisaves\ are backed up before the first run and restored after every run, so each run starts
# from the same state and the player's saves stay as they were.
# Backends: gog, gog2 (a second GOG run: abdiff --mask gog2 --limit 1.5 leaves animated pixels out, F3.3b),
# ours, oursgs (ours + [Render] TextureSampling=gog), oursoff (ours + WrapperPixelOffset=1),
# oursgo (oursgs + oursoff), ourshi (ours at [Render] Scale=auto: the game shot is the 800x600 CPU view of
# the internal image, which is saved too as *_hi.bmp; every other ours variant runs at Scale=1, F3.4a),
# ourspoint / oursfilt (Scale=auto with the filter options point/point and filtered/filtered, F3.4b, D69; both with
# LightFilter=point), ourslight (ourspoint with LightFilter=filtered: lightmaps bilinear, F3.4c, D70),
# oursmsaa (ourspoint with MSAA=4, F3.5, D73); every other variant runs with MSAA=0;
# ourswide / ourswide21 (ourslight with [Render] Widescreen=auto / 21:9, F4.1); every other variant runs with
# Widescreen=off (4:3, comparable with GOG); the wide variants quit through the engine's console 'quit' (normal
# shutdown: the config save runs, autoexec.cfg must keep ScreenWidth 800);
# oursui_<mode> (ourswide with TextureFilter=filtered and UiFilter=<mode>: point, bilinear, sharp, bicubic,
# lanczos; F4.1c, D83; no abdiff against gog: compare with tools/ui_filter_sheet.py);
# shots of the variants are renamed <variant>_*.
# Usage: tools\ab_run.ps1 [-Saves 'Start','Island 2'] [-Backends gog,gog2,oursoff] [-Shots '180,600'] [-Quit 620]
#        [-Exe <name>] [-Out <dir>] [-GameDir <dir>] [-TimeoutSec 240] [-Pick 'x,y,x,y' (ours: render11 pick lines in the log)]
#        [-Keys 'frame:DIK[:hold],...' (game keys pressed at world frames, held 3 frames or hold; '200:23' = I, inventory)]
#        [-Clicks 'frame:L|R:x:y,...' (mouse clicks at logical screen x,y at world frames, F4.2)]
#        -Saves '@menu': no save is loaded; frames count from the main menu on (menu runs, F4.3b, create_run.ps1).
#        [-Console 'frame:command|frame:command' (engine console lines at world frames, e.g. '2:ModelShadowProj 1', F5.0)]
#        [-Meters 'name=1,name=0' ([Meters] overrides, e.g. 'model_light=1')]
#        [-Census (ours: each shot frame's draws grouped by pass, "render11 census:" lines, F5.0)]
#        [-Grid (ours: world grid debug view on from the start, [Debug] WorldGridOn=1, F5.2)]
#        [-IniExtra 'Section.Key=Value,...' (extra override keys, e.g. 'Timing.MinStep=0.01,Debug.ModelLightEvery=60')]
# autoexec.cfg is backed up and restored after every run too (the engine saves console variables at shutdown).
param(
  [string[]]$Saves = @('Start', 'Island 2'),
  [string[]]$Backends = @('gog', 'ours'),
  [string]$Shots = '180,600',
  [int]$Quit = 0,
  [string]$Out = '',
  [string]$GameDir = 'C:\Program Files\GOG Galaxy\Games\Might and Magic 9',
  [int]$TimeoutSec = 240,
  [string]$Pick = '',
  [string]$Keys = '',
  [string]$Clicks = '',
  [string]$Console = '',
  [string]$Meters = '',
  [switch]$Census,
  [switch]$Grid,
  [string]$Exe = 'lithtech.exe',  # another name = a copy the GOG shim database (EmulateHeap) does not match
  [string]$IniExtra = ''  # not $Ini: PowerShell names are case-insensitive and $ini is the override path
)
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
if (-not (Test-Path (Join-Path $GameDir 'lithtech.exe'))) { throw "not a game folder (no lithtech.exe): $GameDir" }
if (-not (Test-Path (Join-Path $GameDir $Exe))) { throw "no $Exe in $GameDir" }
if (-not (Test-Path (Join-Path $GameDir 'mm9revival'))) { throw "mod not deployed (no mm9revival folder): $GameDir" }
# A game process left with one thread after an exit hang (crashes_guards.md) is not running: it holds no window.
if (Get-Process lithtech -ErrorAction SilentlyContinue | Where-Object { $_.Threads.Count -gt 1 }) { throw 'the game is running; close it first' }
foreach ($s in $Saves | Where-Object { $_ -ne '@menu' }) {  # @menu: no save (menu runs, F4.3b)
  if (-not (Test-Path (Join-Path $GameDir "SaveGames\$s.HDR"))) { throw "save not found: SaveGames\$s.HDR" }
}
if ($Quit -le 0) { $Quit = ([int[]]($Shots -split ',') | Measure-Object -Maximum).Maximum + 2 }
if (-not $Out) { $Out = Join-Path $root ('re\captures\ab\' + (Get-Date -Format 'yyyyMMdd_HHmmss')) }
New-Item -ItemType Directory -Force $Out | Out-Null
$Out = (Resolve-Path $Out).Path  # the game runs in its own folder: the override INI path must be absolute
$shotDir = Join-Path $GameDir 'mm9revival\shots'
$logPath = Join-Path $GameDir 'mm9revival\mm9revival.log'

# One run at a time: a second one would copy and load the saves while the first one puts them back (F5.5ib7a: LowFPS
# failed to load). Held until this process ends, a killed one lets go of it.
$runLock = New-Object System.Threading.Mutex($false, 'mm9r_ab_run')
try { $gotLock = $runLock.WaitOne(0) } catch [System.Threading.AbandonedMutexException] { $gotLock = $true }
if (-not $gotLock) { throw 'another ab_run is still going (it restores the saves at its end); wait for it' }

# Backup of the player's state (restored after every run and at the end).
$backup = Join-Path $Out 'state_backup'
# mm9revival\maps = explored map areas per save (G2b2).
$stateDirs = 'SaveGames', 'Minisaves', 'mm9revival\maps'
$hadMaps = Test-Path (Join-Path $GameDir 'mm9revival\maps')
New-Item -ItemType Directory -Force (Join-Path $backup 'mm9revival') | Out-Null
foreach ($d in $stateDirs) {
  $src = Join-Path $GameDir $d
  $dstb = Join-Path $backup $d
  # Copy-Item into an existing folder nests the copy inside it (a reused -Out dir piled SaveGames\SaveGames\...).
  if (Test-Path $dstb) { Remove-Item -Recurse -Force $dstb }
  if (Test-Path $src) { Copy-Item -Recurse -Force $src $dstb }
}
New-Item -ItemType Directory -Force $backup | Out-Null
Copy-Item -Force (Join-Path $GameDir 'autoexec.cfg') (Join-Path $backup 'autoexec.cfg')
# The last player session's logs (no auto-load save line) are kept next to them before our runs rotate them away.
# Not 'auto_load:' alone: a player ini with SkipIntro=1 logs "auto_load: SkipIntro on" too (F5.5d: session lost).
foreach ($l in @($logPath, (Join-Path $GameDir 'mm9revival\mm9revival.prev.log'))) {
  if ((Test-Path $l) -and -not (Select-String -Path $l -Pattern 'auto_load: save "' -SimpleMatch -Quiet)) {
    $keep = Join-Path $GameDir ("mm9revival\user_{0:yyyyMMdd_HHmmss}.log" -f (Get-Item $l).LastWriteTime)
    if (-not (Test-Path $keep)) { Copy-Item -Force $l $keep; Write-Host "kept player log: $keep" }
  }
}
function Restore-State {
  Copy-Item -Force (Join-Path $backup 'autoexec.cfg') (Join-Path $GameDir 'autoexec.cfg')
  foreach ($d in $stateDirs) {
    $b = Join-Path $backup $d
    $dst = Join-Path $GameDir $d
    if (Test-Path $b) {
      if (Test-Path $dst) { Remove-Item -Recurse -Force $dst }
      Copy-Item -Recurse -Force $b $dst
    }
  }
  # No records before the runs: the folder is this run's own.
  $maps = Join-Path $GameDir 'mm9revival\maps'
  if (-not $hadMaps -and (Test-Path $maps)) { Remove-Item -Recurse -Force $maps }
}

$results = @()
try {
  foreach ($save in $Saves) {
    foreach ($be in $Backends) {
      $ini = Join-Path $Out 'override.ini'
      $engine = if ($be -like 'ours*') { 'ours' } elseif ($be -like 'gog*') { 'gog' } else { $be }
      $sampling = if ($be -eq 'oursgs' -or $be -eq 'oursgo') { 'gog' } elseif ($be -in 'ourspoint', 'oursfilt', 'ourslight', 'oursmsaa') { 'options' } else { 'd3d7' }
      $offset = if ($be -eq 'oursoff' -or $be -eq 'oursgo') { 1 } else { 0 }
      $scale = if ($be -in 'ourshi', 'ourspoint', 'oursfilt', 'ourslight', 'oursmsaa', 'ourswide', 'ourswide21') { 'auto' } else { '1' }
      $wide = if ($be -eq 'ourswide') { 'auto' } elseif ($be -eq 'ourswide21') { '21:9' } else { 'off' }
      $quitVia = 'exit'
      $uiMode = if ($be -like 'oursui_*') { $be.Substring(7) } else { '' }
      if ($uiMode) { $scale = 'auto'; $wide = 'auto' }
      if ($be -in 'ourswide', 'ourswide21' -or $uiMode) { $sampling = 'options'; $quitVia = 'console' }
      $msaa = if ($be -eq 'oursmsaa') { 4 } else { 0 }
      $light = if ($be -in 'ourslight', 'ourswide', 'ourswide21' -or $uiMode) { 'filtered' } else { 'point' }
      $filter = if ($be -eq 'oursfilt' -or $uiMode) { 'filtered' } else { 'point' }
      $uiFilter = if ($uiMode) { $uiMode } else { $filter }
      $lines = @(
        '[Game]', 'SkipIntro=1',
        '[Render]', "Backend=$engine", "TextureSampling=$sampling", "WrapperPixelOffset=$offset", "Scale=$scale",
        "TextureFilter=$filter", "UiFilter=$uiFilter", "LightFilter=$light", "MSAA=$msaa", "Widescreen=$wide",
        '[Debug]', 'TestProfile=0', "AutoLoad=$save", "AutoLoadShots=$Shots", "AutoLoadQuit=$Quit", "AutoLoadQuitVia=$quitVia",
        "AutoLoadTimeoutSec=$TimeoutSec", "AutoLoadPick=$Pick", "AutoLoadKeys=$Keys", "AutoLoadClicks=$Clicks", "AutoLoadConsole=$Console", "AutoLoadCensus=$([int][bool]$Census)", "WorldGridOn=$([int][bool]$Grid)", 'ShotFrames=', 'QuitAfterFrames=0',
        '[Meters]'
      ) + @($Meters -split ',' | Where-Object { $_ })
      # -Ini: each Section.Key=Value goes under its section (one block per section: the INI reader takes the first).
      $list = [System.Collections.ArrayList]@($lines)
      foreach ($kv in @($IniExtra -split ','| Where-Object { $_ })) {
        $dot = $kv.IndexOf('.')
        $sec = '[' + $kv.Substring(0, $dot) + ']'
        $at = $list.IndexOf($sec)
        if ($at -lt 0) { [void]$list.Add($sec); $at = $list.Count - 1 }
        $list.Insert($at + 1, $kv.Substring($dot + 1))
      }
      $list | Set-Content -Encoding ascii $ini
      $tag = ($save -replace '[ \\/:]', '_')
      Get-ChildItem $shotDir -Filter "${engine}_${tag}_w*.bmp" -ErrorAction SilentlyContinue | Remove-Item -Force
      $sunView = Join-Path $shotDir 'sun_view.bmp'  # sun_objects image (F5.3a3, [Debug] SunObjects=1)
      if (Test-Path $sunView) { Remove-Item -Force $sunView }
      $env:MM9R_INI_OVERRIDE = $ini
      $t0 = Get-Date
      if ($Exe -ne 'lithtech.exe') { $env:MM9R_HOST = 'test' }  # our DLL activates in a renamed copy too
      $p = Start-Process -FilePath (Join-Path $GameDir $Exe) -WorkingDirectory $GameDir -PassThru
      $env:MM9R_INI_OVERRIDE = $null
      $env:MM9R_HOST = $null
      $done = $p.WaitForExit(($TimeoutSec + 30) * 1000)
      if (-not $done) { Stop-Process -Id $p.Id -Force; $code = 'killed (timeout)' } else { $code = $p.ExitCode }
      $secs = [int]((Get-Date) - $t0).TotalSeconds
      Start-Sleep -Milliseconds 500
      Restore-State
      # The log is <name>.<pid>.log when mm9revival.log was held by a leftover process (core/log.cpp).
      $pidLog = Join-Path $GameDir ("mm9revival\mm9revival.{0}.log" -f $p.Id)
      if (Test-Path $pidLog) { Move-Item -Force $pidLog (Join-Path $Out "${be}_${tag}.log") }
      elseif (Test-Path $logPath) { Copy-Item -Force $logPath (Join-Path $Out "${be}_${tag}.log") }
      $got = @(Get-ChildItem $shotDir -Filter "${engine}_${tag}_w*.bmp" -ErrorAction SilentlyContinue)
      $got | ForEach-Object { Copy-Item -Force $_.FullName (Join-Path $Out ($be + $_.Name.Substring($engine.Length))) }
      if (Test-Path $sunView) { Copy-Item -Force $sunView (Join-Path $Out "${be}_${tag}_sun_view.bmp") }
      $sw = (Select-String -Path (Join-Path $GameDir 'autoexec.cfg') -Pattern '^"ScreenWidth"' | Select-Object -First 1).Line
      $line = "run: save '$save' backend $be exit $code in $secs s, $($got.Count) shots, autoexec $sw"
      Write-Output $line
      $results += $line
    }
  }
} finally {
  $env:MM9R_INI_OVERRIDE = $null
  Restore-State
}
# The backup (~100 MB) goes once the game folder is seen equal to it: 959 of them filled the disk (F5.6j2c). Different
# or unreadable: it stays.
function Get-StateList($base) {
  foreach ($d in $stateDirs) {
    $p = Join-Path $base $d
    if (Test-Path $p) {
      Get-ChildItem $p -Recurse -File | ForEach-Object { $_.FullName.Substring($base.Length) + '|' + (Get-FileHash $_.FullName -Algorithm MD5).Hash }
    }
  }
}
$want = @(Get-StateList $backup); $have = @(Get-StateList $GameDir)
if ($want.Count -gt 0 -and $want.Count -eq $have.Count -and -not (Compare-Object $want $have)) { Remove-Item -Recurse -Force $backup }
else { Write-Output "state backup kept (game folder differs from it): $backup" }
$results | Set-Content -Encoding utf8 (Join-Path $Out 'runs.txt')
$maskArgs = if ($Backends -contains 'gog2') { @('--mask', 'gog2', '--limit', '1.5') } else { @() }
foreach ($v in $Backends | Where-Object { $_ -like 'ours*' -and $_ -notlike 'oursui_*' }) {
  Write-Output "== gog vs $v"
  $dir = if ($v -eq 'ours') { 'abdiff' } else { "abdiff_$v" }
  & py -3 (Join-Path $root 'tools\abdiff.py') $Out --b $v --out (Join-Path $Out $dir) @maskArgs
}
Write-Output "out: $Out"
