# Run the game under apitrace and sample its memory once per second.
# Usage: powershell -File tools\capture\session_trace.ps1 -Api d3d7 -Name menu_game
#   -Api d3d7 : DirectDraw/D3D7 calls made by the renderer (IAT injection; GOG ddraw.dll stays in place)
#   -Api d3d9 : D3D9 calls made by the GOG ddraw.dll wrapper
# Output: re\captures\<Name>_<Api>.trace and re\captures\<Name>_<Api>_mem.csv (both ignored by git).
param(
    [ValidateSet('d3d7', 'd3d9')][string]$Api = 'd3d7',
    [string]$Name = 'session',
    [string]$Game = 'C:\Program Files\GOG Galaxy\Games\Might and Magic 9',
    [string]$Apitrace = 'D:\Tools\apitrace\apitrace-14.0-win32\bin\apitrace.exe'
)
$ErrorActionPreference = 'Stop'
$root = Resolve-Path (Join-Path $PSScriptRoot '..\..')
$out = Join-Path $root 're\captures'
New-Item -ItemType Directory -Force $out | Out-Null
$trace = Join-Path $out "${Name}_${Api}.trace"
$mem = Join-Path $out "${Name}_${Api}_mem.csv"
if (Test-Path $trace) { Remove-Item $trace -Confirm:$false }

$p = Start-Process -FilePath $Apitrace -ArgumentList @('trace', '-a', $Api, '-o', "`"$trace`"", "`"$Game\lithtech.exe`"") `
    -WorkingDirectory $Game -PassThru
"time_s,pid,private_mb,virtual_mb,working_set_mb" | Set-Content -Encoding utf8 $mem
$t0 = Get-Date
$seen = $false
$gpid = $null
while (-not $p.HasExited) {
    # Stay on the first lithtech.exe seen: after a crash WER can briefly show another process with that name.
    if ($gpid) { $g = Get-Process -Id $gpid -ErrorAction SilentlyContinue }
    else { $g = Get-Process -Name lithtech -ErrorAction SilentlyContinue | Select-Object -First 1 }
    if ($g) {
        $seen = $true
        $gpid = $g.Id
        $s = ((Get-Date) - $t0).TotalSeconds
        # Invariant culture: a pt-BR locale writes decimal commas and breaks the CSV.
        [string]::Format([Globalization.CultureInfo]::InvariantCulture, "{0:F0},{1},{2:F1},{3:F1},{4:F1}", $s, $g.Id, ($g.PrivateMemorySize64 / 1MB), ($g.VirtualMemorySize64 / 1MB), ($g.WorkingSet64 / 1MB)) |
            Add-Content -Encoding utf8 $mem
    } elseif ($seen) { break }
    Start-Sleep -Seconds 1
}
$p.WaitForExit()
"apitrace exit code: $($p.ExitCode)"
if (Test-Path $trace) { "trace: $trace ($([math]::Round((Get-Item $trace).Length / 1MB, 1)) MB)" } else { "trace: NOT WRITTEN" }
"memory samples: $mem"
