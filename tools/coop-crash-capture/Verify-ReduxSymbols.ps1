param(
    [Parameter(Mandatory)] [string] $Executable,
    [Parameter(Mandatory)] [string] $Pdb,
    [string] $Debugger,
    [string] $OutputDirectory = 'C:\Mechcommander Land\CoopCrashCaptures\symbol-check'
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest
$exePath = (Resolve-Path -LiteralPath $Executable).Path
$pdbPath = (Resolve-Path -LiteralPath $Pdb).Path
if (-not $Debugger) {
    $windbgPackage = Get-AppxPackage Microsoft.WinDbg | Select-Object -First 1
    if ($null -eq $windbgPackage) { throw 'Microsoft WinDbg is not installed for the current user.' }
    $Debugger = Join-Path $windbgPackage.InstallLocation 'amd64\cdb.exe'
}
$dbg = (Resolve-Path -LiteralPath $Debugger).Path
New-Item -ItemType Directory -Force -Path $OutputDirectory | Out-Null
$logPath = Join-Path $OutputDirectory 'windbg-redux-symbol-check.txt'
$stdout = Join-Path $OutputDirectory 'windbg-stdout.txt'
$stderr = Join-Path $OutputDirectory 'windbg-stderr.txt'
$pdbDirectory = Split-Path -Parent $pdbPath

function Quote-ProcessArgument([string] $Value) {
    '"' + $Value.Replace('"', '\"') + '"'
}

# -y supplies the symbol directory. Use CDB, the console debugger shipped with WinDbg, for deterministic startup.
$commands = '.reload /f MCRedux.exe; lmvm MCRedux; q'
$arguments = @(
    '-logo', (Quote-ProcessArgument $logPath),
    '-y', (Quote-ProcessArgument $pdbDirectory),
    '-c', (Quote-ProcessArgument $commands),
    (Quote-ProcessArgument $exePath)
) -join ' '
$debuggerProcess = Start-Process -FilePath $dbg -ArgumentList $arguments -PassThru -WindowStyle Hidden `
    -RedirectStandardOutput $stdout -RedirectStandardError $stderr
if (-not $debuggerProcess.WaitForExit(60000)) {
    Stop-Process -Id $debuggerProcess.Id -Force -ErrorAction SilentlyContinue
    throw "WinDbg did not finish the automated symbol check within 60 seconds. See $OutputDirectory"
}

$text = if (Test-Path -LiteralPath $logPath) { Get-Content -LiteralPath $logPath -Raw } else { '' }
$expectedPdbName = [IO.Path]::GetFileName($pdbPath)
$hasPdb = $text.Contains($expectedPdbName)
$hasPrivateSymbols = $text -match 'private pdb symbols'
$hasNoSymbols = $text -match 'No symbols loaded for MCRedux'
$debuggerProcess.Refresh()
$result = [pscustomobject]@{
    Debugger = $dbg
    Executable = $exePath
    ExecutableSHA256 = (Get-FileHash -LiteralPath $exePath -Algorithm SHA256).Hash
    Pdb = $pdbPath
    PdbSHA256 = (Get-FileHash -LiteralPath $pdbPath -Algorithm SHA256).Hash
    DebuggerProcessExited = $debuggerProcess.HasExited
    Log = $logPath
    MatchingPdbMentioned = $hasPdb
    PrivateSymbolsLoaded = $hasPrivateSymbols
    ExplicitNoSymbolsMessage = $hasNoSymbols
    SymbolsVerified = ($hasPdb -and $hasPrivateSymbols -and -not $hasNoSymbols)
}
$result | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $OutputDirectory 'symbol-check.json') -Encoding utf8
$result | Format-List
if (-not $result.SymbolsVerified) { throw "WinDbg did not confirm the Redux PDB. Inspect $logPath" }
