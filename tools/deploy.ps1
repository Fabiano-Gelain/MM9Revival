# Copies our build into the game folder, or restores the folder to its original state.
# Usage: tools\deploy.ps1 [-GameDir <dir>] [-Config Release]        deploy (backs up any original once)
#        tools\deploy.ps1 -Restore [-Purge]                          originals back; -Purge also deletes mm9revival\
# The backup manifest (mm9revival\backup\manifest.txt) records, per file, whether an original existed when
# we first deployed; later deploys never overwrite it, so restore always returns the true original.
param(
  [string]$GameDir = 'C:\Program Files\GOG Galaxy\Games\Might and Magic 9',
  [string]$Config = 'Release',
  [switch]$Restore,
  [switch]$Purge
)
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$ours = Join-Path $GameDir 'mm9revival'
$backup = Join-Path $ours 'backup'
$manifest = Join-Path $backup 'manifest.txt'
# Game root: the hook DLL and the launcher (D486).
$rootFiles = @('dinput.dll', 'MM9Revival.exe')
# Our own files inside mm9revival\ (no originals): replaced on every deploy, removed by -Restore.
# dinput.dll: the launcher installs the root one from it, so both must be the same build.
$ownFiles = @('crashdump.exe', 'dinput.dll', 'Uninstall.exe')

if (-not (Test-Path (Join-Path $GameDir 'lithtech.exe'))) { throw "not a game folder (no lithtech.exe): $GameDir" }
# A running game holds dinput.dll: the copy would fail or, worse, the old build would be tested.
$running = Get-Process -Name lithtech -ErrorAction SilentlyContinue |
  Where-Object { $_.Path -and $_.Path.StartsWith($GameDir, [StringComparison]::OrdinalIgnoreCase) -and $_.Threads.Count -gt 1 }
if ($running) { throw "the game is running (pid $($running.Id -join ', ')): close it first" }

function Read-Manifest {
  $m = @{}
  if (Test-Path $manifest) {
    foreach ($line in Get-Content $manifest) { $k, $v = $line -split '=', 2; if ($k) { $m[$k] = $v } }
  }
  return $m
}

if ($Restore) {
  $m = Read-Manifest
  foreach ($f in $rootFiles) {
    $dst = Join-Path $GameDir $f
    if ($m[$f] -eq 'original') { Copy-Item (Join-Path $backup $f) $dst -Force; "restored original $f" }
    elseif ($m[$f] -eq 'none') { if (Test-Path $dst) { Remove-Item $dst -Force }; "removed $f (no original)" }
    else { "left $f alone (not in the manifest: never deployed by us)" }
  }
  foreach ($f in $ownFiles) { $p = Join-Path $ours $f; if (Test-Path $p) { Remove-Item $p -Force; "removed mm9revival\$f" } }
  if (Test-Path $backup) { Remove-Item $backup -Recurse -Force }
  if ($Purge -and (Test-Path $ours)) { Remove-Item $ours -Recurse -Force; 'removed mm9revival\ (settings, logs, dumps)' }
  'restore: done'
  return
}

New-Item -ItemType Directory -Force $backup | Out-Null
$m = Read-Manifest
$new = @()
foreach ($f in $rootFiles) {
  if ($m.ContainsKey($f)) { continue }
  $dst = Join-Path $GameDir $f
  if (Test-Path $dst) { Copy-Item $dst (Join-Path $backup $f) -Force; $new += "$f=original"; "backed up original $f" }
  else { $new += "$f=none" }
}
if ($new) { Add-Content -Path $manifest -Value $new -Encoding ascii }

$bin = Join-Path $root "build\bin\$Config"
foreach ($f in $rootFiles) {
  $src = Join-Path $bin $f
  $dst = Join-Path $GameDir $f
  Copy-Item $src $dst -Force
  $a = (Get-FileHash $src -Algorithm SHA1).Hash
  $b = (Get-FileHash $dst -Algorithm SHA1).Hash
  if ($a -ne $b) { throw "deploy of $f did not take (hash differs)" }
  $bytes = [IO.File]::ReadAllBytes($dst)
  $pe = [BitConverter]::ToInt32($bytes, 0x3c)
  $stamp = [BitConverter]::ToUInt32($bytes, $pe + 8)
  "deployed $f stamp {0:x8} written {1}" -f $stamp, (Get-Item $dst).LastWriteTime.ToString('yyyy-MM-dd HH:mm:ss', [Globalization.CultureInfo]::InvariantCulture)
}
foreach ($f in $ownFiles) {
  Copy-Item (Join-Path $bin $f) (Join-Path $ours $f) -Force
  if ((Get-FileHash (Join-Path $bin $f) -Algorithm SHA1).Hash -ne (Get-FileHash (Join-Path $ours $f) -Algorithm SHA1).Hash) {
    throw "deploy of mm9revival\$f did not take (hash differs)"
  }
  "deployed mm9revival\$f"
}
$ini = Join-Path $ours 'mm9revival.ini'
if (-not (Test-Path $ini)) { Copy-Item (Join-Path $root 'config\mm9revival.ini') $ini; 'deployed mm9revival.ini (default)' }
'deploy: done'
