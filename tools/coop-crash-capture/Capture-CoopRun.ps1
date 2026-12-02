param(
    [Parameter(Mandatory)] [int] $HostPid,
    [Parameter(Mandatory)] [int] $Player2Pid,
    [Parameter(Mandatory)] [int] $Player3Pid,
    [Parameter(Mandatory)] [string] $Executable,
    [Parameter(Mandatory)] [string] $Pdb,
    [Parameter(Mandatory)] [string] $ProcDump,
    [Parameter(Mandatory)] [string] $HostLog,
    [Parameter(Mandatory)] [string] $Player2Log,
    [Parameter(Mandatory)] [string] $Player3Log,
    [string] $CaptureRoot = 'C:\Mechcommander Land\CoopCrashCaptures'
)

$ErrorActionPreference = 'Stop'
Set-StrictMode -Version Latest

function Get-RunningClient([string] $Role, [int] $Id, [string] $ExpectedExe) {
    $native = Get-CimInstance Win32_Process -Filter "ProcessId = $Id"
    if ($null -eq $native -or $native.Name -ine 'MCRedux.exe') {
        throw "$Role PID $Id is not a running MCRedux.exe process."
    }
    $actualExe = [IO.Path]::GetFullPath($native.ExecutablePath)
    if ($actualExe -ine $ExpectedExe) {
        throw "$Role is running '$actualExe', expected '$ExpectedExe'. Use the same build on all clients."
    }
    $process = [Diagnostics.Process]::GetProcessById($Id)
    [pscustomobject]@{
        Role = $Role
        PID = $Id
        Executable = $actualExe
        CommandLine = $native.CommandLine
        StartTime = $process.StartTime.ToString('o')
        Handle = $process
    }
}

function Copy-RunLogs([string] $Destination, [System.Collections.IDictionary] $Sources) {
    foreach ($role in $Sources.Keys) {
        $source = $Sources[$role]
        $target = Join-Path $Destination "$role-coop-deployment.log"
        if (Test-Path -LiteralPath $source) {
            Copy-Item -LiteralPath $source -Destination $target -Force
        }
        else {
            "Log not found at capture time: $source" | Set-Content -LiteralPath "$target.missing.txt" -Encoding utf8
        }
    }
}

function Get-ExitRecord($Client) {
    $Client.Handle.Refresh()
    if ($Client.Handle.HasExited) {
        $code = [BitConverter]::ToUInt32([BitConverter]::GetBytes([int32] $Client.Handle.ExitCode), 0)
        return [pscustomobject]@{
            Role = $Client.Role; PID = $Client.PID; State = 'Exited'
            ExitCodeDecimal = $Client.Handle.ExitCode
            ExitCodeHex = ('0x{0:X8}' -f $code)
            ObservedAt = [DateTimeOffset]::Now.ToString('o')
        }
    }
    [pscustomobject]@{
        Role = $Client.Role; PID = $Client.PID; State = 'StillRunning'
        ExitCodeDecimal = $null; ExitCodeHex = $null
        ObservedAt = [DateTimeOffset]::Now.ToString('o')
    }
}

$exePath = [IO.Path]::GetFullPath($Executable)
$pdbPath = [IO.Path]::GetFullPath($Pdb)
$procdumpPath = [IO.Path]::GetFullPath($ProcDump)
foreach ($file in @($exePath, $pdbPath, $procdumpPath)) {
    if (-not (Test-Path -LiteralPath $file -PathType Leaf)) { throw "Required file not found: $file" }
}

$runName = 'mission2-results-' + [DateTimeOffset]::Now.ToString('yyyyMMdd-HHmmss')
$runDir = Join-Path $CaptureRoot $runName
$dumpDir = Join-Path $runDir 'dumps'
$buildDir = Join-Path $runDir 'build'
$logsDir = Join-Path $runDir 'logs'
New-Item -ItemType Directory -Force -Path $dumpDir, $buildDir, $logsDir | Out-Null

$sources = [ordered]@{ Host = $HostLog; Player2 = $Player2Log; Player3 = $Player3Log }
$clients = @(
    (Get-RunningClient 'Host' $HostPid $exePath),
    (Get-RunningClient 'Player2' $Player2Pid $exePath),
    (Get-RunningClient 'Player3' $Player3Pid $exePath)
)

Copy-Item -LiteralPath $exePath -Destination (Join-Path $buildDir 'MCRedux.exe')
Copy-Item -LiteralPath $pdbPath -Destination (Join-Path $buildDir 'MCRedux.pdb')
Copy-RunLogs $logsDir $sources

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
$branch = (& git -C $repoRoot branch --show-current 2>$null | Out-String).Trim()
$commit = (& git -C $repoRoot rev-parse HEAD 2>$null | Out-String).Trim()
$manifest = [ordered]@{
    Run = $runName
    CreatedAt = [DateTimeOffset]::Now.ToString('o')
    Trigger = 'ProcDump -mm -e -t -n 2 attached to host PID'
    DumpMode = 'Mini (-mm)'
    ExecutablePath = $exePath
    ExecutableSHA256 = (Get-FileHash -LiteralPath $exePath -Algorithm SHA256).Hash
    PdbPath = $pdbPath
    PdbSHA256 = (Get-FileHash -LiteralPath $pdbPath -Algorithm SHA256).Hash
    ProcDumpPath = $procdumpPath
    ProcDumpVersion = (& $procdumpPath -? 2>&1 | Select-Object -First 1 | Out-String).Trim()
    Repository = $repoRoot
    Branch = $branch
    Commit = $commit
    ClientProcesses = @($clients | ForEach-Object {
        [pscustomobject]@{
            Role = $_.Role; PID = $_.PID; Executable = $_.Executable
            CommandLine = $_.CommandLine; StartTime = $_.StartTime
        }
    })
    SourceLogs = $sources
}
$manifest | ConvertTo-Json -Depth 7 | Set-Content -LiteralPath (Join-Path $runDir 'manifest.json') -Encoding utf8

$procdumpStdout = Join-Path $runDir 'procdump.stdout.txt'
$procdumpStderr = Join-Path $runDir 'procdump.stderr.txt'
$procdumpArgs = @('-accepteula', '-mm', '-e', '-t', '-n', '2', "$HostPid", "`"$dumpDir`"")
$monitor = $null
$failure = $null
try {
    $monitor = Start-Process -FilePath $procdumpPath -ArgumentList $procdumpArgs -PassThru -WindowStyle Hidden `
        -RedirectStandardOutput $procdumpStdout -RedirectStandardError $procdumpStderr
    Start-Sleep -Seconds 2
    if ($monitor.HasExited -and $monitor.ExitCode -ne 0) {
        throw "ProcDump exited early with code $($monitor.ExitCode). See $procdumpStderr"
    }

    Write-Host "Capture armed for Host PID $HostPid. Run folder: $runDir"
    Write-Host 'Leave this PowerShell window open. If all clients reach Logistics, focus this window and press Enter to finish capture.'
    while ($true) {
        $clients[0].Handle.Refresh()
        if ($clients[0].Handle.HasExited) { break }
        try {
            if ([Console]::KeyAvailable) {
                if ([Console]::ReadKey($true).Key -eq [ConsoleKey]::Enter) { break }
            }
        }
        catch {
            # Key polling may be unavailable when PowerShell stdin is redirected; the capture still completes on host exit.
        }
        Start-Sleep -Milliseconds 300
    }

    $clients[0].Handle.Refresh()
    if ($clients[0].Handle.HasExited) {
        Write-Host "Host exited with code $($clients[0].Handle.ExitCode); allowing guests 12 seconds to settle."
        foreach ($guest in $clients | Where-Object { $_.Role -ne 'Host' }) {
            [void] $guest.Handle.WaitForExit(12000)
        }
    }
    else {
        Write-Host 'Capture stopped by request while the clients remained open; ProcDump will detach without closing them.'
    }
    if ($null -ne $monitor -and -not $monitor.HasExited) {
        [void] $monitor.WaitForExit(10000)
    }
}
catch {
    $failure = $_.Exception.Message
    throw
}
finally {
    if ($null -ne $monitor -and -not $monitor.HasExited) {
        try { & $procdumpPath -cancel $HostPid *> $null } catch { }
        [void] $monitor.WaitForExit(5000)
    }
    Copy-RunLogs $logsDir $sources
    $exitRecords = @($clients | ForEach-Object { Get-ExitRecord $_ })
    $exitRecords | ConvertTo-Json -Depth 4 | Set-Content -LiteralPath (Join-Path $runDir 'process-exit-codes.json') -Encoding utf8
    if ($null -ne $monitor) {
        [pscustomobject]@{ ProcDumpPID = $monitor.Id; ExitCode = if ($monitor.HasExited) { $monitor.ExitCode } else { $null } } |
            ConvertTo-Json | Set-Content -LiteralPath (Join-Path $runDir 'procdump-process.json') -Encoding utf8
    }
    if ($null -ne $failure) {
        $failure | Set-Content -LiteralPath (Join-Path $runDir 'capture-error.txt') -Encoding utf8
    }
    Write-Host "Capture artifacts saved to $runDir"
}
