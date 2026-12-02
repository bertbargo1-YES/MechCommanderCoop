<#
.SYNOPSIS
  Assembles the shareable co-op package: MCRedux-COOP.exe (the build's MCRedux.exe, renamed), SDL3.dll, the host and
  join launchers, the log collector, the guide, the licence notices and a VERSION.txt, in a folder and a zip. No game data is included.

.PARAMETER BinDir
  The Release build folder holding MCRedux.exe and SDL3.dll (src\build\bin\x64\Release, or an isolated build's).

.PARAMETER OutRoot
  Where the package folder and zip are made.

.EXAMPLE
  powershell -ExecutionPolicy Bypass -File scripts\make-coop-package.ps1 -BinDir .appdata\idle-enemy-fix-build\bin\MCRedux\x64\Release -OutRoot ..
#>
param(
    [Parameter(Mandatory = $true)][string]$BinDir,
    [string]$OutRoot = (Join-Path $PSScriptRoot '..\..')
)

$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path (Join-Path $PSScriptRoot '..')).Path
$bin = (Resolve-Path $BinDir).Path
$exe = Join-Path $bin 'MCRedux.exe'
$dll = Join-Path $bin 'SDL3.dll'
foreach ($f in $exe, $dll) { if (-not (Test-Path $f)) { throw "Missing $f" } }

$version = (Get-Item $exe).VersionInfo.FileVersion
$name = "MechCommanderCoop-$version"
$out = Join-Path (Resolve-Path $OutRoot).Path $name
if (Test-Path $out) { throw "$out already exists; remove it or choose another OutRoot (shared packages are not overwritten)." }
New-Item -ItemType Directory $out | Out-Null

# The game goes out as MCRedux-COOP.exe, so it cannot be mistaken for (or overwrite) a normal MCRedux.exe.
Copy-Item $exe (Join-Path $out 'MCRedux-COOP.exe')
Copy-Item $dll $out
$docs = Join-Path $repo 'src\docs\coop'

# Text files go out with Windows line endings: cmd.exe mishandles labels (goto, call) in a batch file with Unix ones.
function Copy-WithCrLf([string]$from, [string]$to)
{
    $text = [IO.File]::ReadAllText($from) -replace "`r`n", "`n" -replace "`n", "`r`n"
    [IO.File]::WriteAllText($to, $text, (New-Object Text.UTF8Encoding($false)))
}

foreach ($file in 'Host-Coop-Game.bat', 'Join-Coop-Game.bat', 'Collect-Logs.bat', 'README-COOP.txt')
{
    Copy-WithCrLf (Join-Path $docs $file) (Join-Path $out $file)
}
Copy-WithCrLf (Join-Path $repo 'src\lib\SDL-release-3.4.12\LICENSE.txt') (Join-Path $out 'LICENSE-SDL3.txt')

$commit = 'unknown'
try { $commit = (& git -C $repo rev-parse HEAD).Trim() } catch { }
$dirty = ''
try { if ((& git -C $repo status --porcelain --untracked-files=no)) { $dirty = ' (the working tree had uncommitted changes)' } } catch { }

@"
MechCommander Redux co-op campaign
Version:   $version
Commit:    $commit$dirty
Built:     $(Get-Date -Format 'yyyy-MM-dd HH:mm')
Protocol:  every player must run this exact build.
MCRedux-COOP.exe SHA-256: $((Get-FileHash $exe).Hash)
SDL3.dll         SHA-256: $((Get-FileHash $dll).Hash)
"@ | Set-Content (Join-Path $out 'VERSION.txt') -Encoding ascii

$zip = "$out.zip"
if (Test-Path $zip) { throw "$zip already exists" }
Compress-Archive -Path (Join-Path $out '*') -DestinationPath $zip
Write-Host "Package: $out"
Write-Host "Zip:     $zip"
Get-ChildItem $out | Select-Object Name, Length | Format-Table -AutoSize
