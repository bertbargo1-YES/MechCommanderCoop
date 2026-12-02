param(
    [Parameter(Mandatory)] [string] $ProcDump,
    [Parameter(Mandatory)] [string] $Compiler,
    [string] $CaptureRoot = 'C:\Mechcommander Land\CoopCrashCaptures\canary'
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$runDir = Join-Path $CaptureRoot ([DateTimeOffset]::Now.ToString('yyyyMMdd-HHmmss'))
$dumpDir = Join-Path $runDir 'dumps'
New-Item -ItemType Directory -Force -Path $dumpDir | Out-Null
$source = Join-Path $PSScriptRoot 'CrashCanary.cpp'
$exe = Join-Path $runDir 'CrashCanary.exe'
$searchDir = Split-Path -Parent $Compiler
$developerBatch = $null
while ($searchDir -and -not $developerBatch) {
    $candidate = Join-Path $searchDir 'Auxiliary\Build\vcvars64.bat'
    if (Test-Path -LiteralPath $candidate) { $developerBatch = $candidate; break }
    $parent = Split-Path -Parent $searchDir
    if ($parent -eq $searchDir) { break }
    $searchDir = $parent
}
if (-not $developerBatch) { throw "Could not locate vcvars64.bat above compiler path '$Compiler'." }
$compileCommand = 'call "' + $developerBatch + '" >nul && "' + $Compiler + '" /nologo /Zi /Od /Fe:"' + $exe + '" "' + $source + '" /link /DEBUG'
$compile = cmd.exe /d /s /c $compileCommand 2>&1
$compile | Set-Content -LiteralPath (Join-Path $runDir 'compile.txt') -Encoding utf8
if ($LASTEXITCODE -ne 0) { throw "Canary compilation failed; see $(Join-Path $runDir 'compile.txt')" }

$target = Start-Process -FilePath $exe -PassThru -WindowStyle Hidden
$target.Refresh()
$pidToCapture = $target.Id
$out = Join-Path $runDir 'procdump.stdout.txt'
$err = Join-Path $runDir 'procdump.stderr.txt'
$args = @('-accepteula', '-mm', '-e', '-t', '-n', '2', "$pidToCapture", "`"$dumpDir`"")
$monitor = Start-Process -FilePath $ProcDump -ArgumentList $args -PassThru -WindowStyle Hidden `
    -RedirectStandardOutput $out -RedirectStandardError $err
try {
    [void] $target.WaitForExit(30000)
    if (-not $target.HasExited) { throw 'Canary did not raise the expected unhandled exception within 30 seconds.' }
    [void] $monitor.WaitForExit(15000)
    $dumps = @(Get-ChildItem $dumpDir -Filter '*.dmp' -File)
    $targetCode = [BitConverter]::ToUInt32([BitConverter]::GetBytes([int32] $target.ExitCode), 0)
    $result = [pscustomobject]@{
        ProcessId = $pidToCapture
        CanaryExitCode = $target.ExitCode
        CanaryExitCodeHex = ('0x{0:X8}' -f $targetCode)
        ProcDumpExitCode = if ($monitor.HasExited) { $monitor.ExitCode } else { $null }
        DumpCount = $dumps.Count
        Dumps = @($dumps | ForEach-Object { [pscustomobject]@{ Path = $_.FullName; Bytes = $_.Length } })
        CapturedAt = [DateTimeOffset]::Now.ToString('o')
    }
    $result | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath (Join-Path $runDir 'canary-result.json') -Encoding utf8
    if ($dumps.Count -lt 1) { throw "ProcDump did not capture a dump; see $out and $err" }
    $result | Format-List
}
finally {
    if (-not $target.HasExited) { Stop-Process -Id $target.Id -Force -ErrorAction SilentlyContinue }
    if (-not $monitor.HasExited) { & $ProcDump -cancel $pidToCapture *> $null }
}
