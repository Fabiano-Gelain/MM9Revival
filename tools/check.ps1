# Pre-test check: build + automatic tests + static checks in one command. Run before every play test;
# -Deploy then copies the build into the game (tools\deploy.ps1). After the session: py -3 tools/triage.py
# Usage: tools\check.ps1 [-Deploy]
param([switch]$Deploy)
# Native tools write warnings to stderr; Windows PowerShell would turn them into terminating errors.
$ErrorActionPreference = 'Continue'
$root = Split-Path $PSScriptRoot -Parent
$cmake = 'C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe'
$failed = @()

Push-Location $root
try {
  '== build'
  if (-not (Test-Path build\CMakeCache.txt)) { & $cmake --preset x86 | Out-Null }
  $out = & $cmake --build --preset x86-release 2>&1
  $problems = $out | Select-String -Pattern ': (error|warning) ' | Where-Object { $_ -notmatch '_deps\\minhook' }
  if ($LASTEXITCODE -ne 0 -or $problems) { $problems | Select-Object -First 10 | ForEach-Object { "  $_" }; $failed += 'build' }
  else { '  ok' }

  '== tests'
  $out = & py -3 tests\run_tests.py 2>&1
  # Only the runner's own FAIL lines (2-space indent): tools print deeper FAIL lines for their bad-input cases.
  if ($LASTEXITCODE -ne 0) { $out | Where-Object { $_ -match '^  FAIL |^result' } | ForEach-Object { "  $_" }; $failed += 'tests' }
  else { '  ok (' + (($out | Where-Object { $_ -match '^\s+ok ' }).Count) + ' checks)' }

  '== static'
  # Generic code never names the game (terms from docs/PROJECT.md "Game terms").
  $termsLine = (Select-String -Path docs\PROJECT.md -Pattern '^Game terms:').Line
  $terms = ($termsLine -replace '^Game terms:\s*', '') -split ',\s*' | Where-Object { $_ } | ForEach-Object { $_.Trim() }
  $terms += 'mm9r'
  $generic = @(Get-ChildItem src\core, src\ddraw11 -Recurse -Include *.cpp, *.h) + @(Get-Item tools\dmp.py)
  foreach ($t in $terms) {
    $hits = $generic | Select-String -Pattern ([regex]::Escape($t)) -SimpleMatch:$false
    foreach ($h in $hits) { "  game term '$t' in generic code: $($h.Path):$($h.LineNumber)"; $failed += 'static' }
  }
  # MinHook only through core/hook.cpp (byte checks, one MH_Initialize).
  $raw = Get-ChildItem src -Recurse -Include *.cpp, *.h | Select-String -Pattern 'MH_Initialize|MH_CreateHook|MH_EnableHook' |
         Where-Object { $_.Path -notmatch 'core\\hook\.cpp$' }
  foreach ($h in $raw) { "  raw MinHook call: $($h.Path):$($h.LineNumber)"; $failed += 'static' }
  # Every source file is built (a missing one links stale code or fails late).
  $cm = Get-Content CMakeLists.txt -Raw
  Get-ChildItem src -Recurse -Filter *.cpp | ForEach-Object {
    $rel = ($_.FullName.Substring($root.Length + 1)) -replace '\\', '/'
    if ($cm -notmatch [regex]::Escape($rel)) { "  not in CMakeLists.txt: $rel"; $failed += 'static' }
  }
  if ($failed -notcontains 'static') { '  ok' }

  if ($Deploy -and -not $failed) {
    '== deploy'
    $out = & powershell -NoProfile -ExecutionPolicy Bypass -File tools\deploy.ps1 2>&1
    $out | ForEach-Object { "  $_" }
    if ($LASTEXITCODE -ne 0 -or -not ($out -match 'deploy: done')) { $failed += 'deploy' }
    else {
      # The package test just made the full list (F6d); the game's first run then compiles none.
      $game = 'C:\Program Files\GOG Galaxy\Games\Might and Magic 9'  # deploy.ps1 default
      & py -3 tools\shader_cache.py prime build\bin\Release\shaders.bin (Join-Path $game 'mm9revival\shaders.bin') |
        ForEach-Object { "  $_" }
    }
  }
} finally {
  Pop-Location
}
if ($failed) { "result: FAILED ($(($failed | Select-Object -Unique) -join ', '))"; exit 1 }
'result: ok'
