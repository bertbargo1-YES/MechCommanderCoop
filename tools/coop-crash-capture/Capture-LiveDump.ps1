param(
    [Parameter(Mandatory)] [int] $PIDToCapture,
    [Parameter(Mandatory)] [string] $RunDirectory,
    [Parameter(Mandatory)] [string] $ProcDump,
    [ValidateSet('Mini', 'Full')] [string] $Mode = 'Mini'
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$target = Get-Process -Id $PIDToCapture -ErrorAction Stop
$kind = if ($Mode -eq 'Full') { '-ma' } else { '-mm' }
$stamp = [DateTimeOffset]::Now.ToString('yyyyMMdd-HHmmss')
$dump = Join-Path $RunDirectory "live-$Mode-pid$PIDToCapture-$stamp.dmp"
& $ProcDump -accepteula $kind $PIDToCapture $dump
if ($LASTEXITCODE -ne 0) { throw "ProcDump exited with code $LASTEXITCODE." }
Write-Host "Captured $Mode dump for PID $PIDToCapture at $dump"
