# Co-op crash capture

This support helper is separate from the game sources. It stores run artifacts outside the repository under `C:\Mechcommander Land\CoopCrashCaptures`. It does not change game launch arguments or the game protocol.

## One-time tools

- ProcDump is Microsoft Sysinternals' `procdump64.exe`, matching the x64 game build. The local copy is kept outside the repository at `C:\Mechcommander Land\CoopCrashCapture\bin\procdump\procdump64.exe`.
- WinDbg is installed as the current user's Microsoft WinDbg package. The symbol check uses its console debugger (`amd64\cdb.exe`) so it can run commands and exit unattended.
- The capture helper starts with a Mini dump (`-mm`), watches for an unhandled exception (`-e`) and process termination (`-t`), and allows two captures (`-n 2`). It does not install itself as the Windows postmortem debugger.

ProcDump option meanings and dump sizes are documented by [Microsoft Sysinternals](https://learn.microsoft.com/en-us/sysinternals/downloads/procdump): Mini is the default and includes stack-referenced memory; `-ma` is a Full dump. If a Mini dump does not retain data needed to diagnose the exception, repeat the same case with a Full dump.

## Verify tools before the co-op run

Run these from PowerShell in the repository root, substituting the current build's exact paths if they change:

```powershell
$tools = '.\tools\coop-crash-capture'
$exe = '.\src\apps\MCRedux\src\build\bin\x64\Release\mission2-results-transition-2026-11-02\MCRedux.exe'
$pdb = '.\src\apps\MCRedux\src\build\bin\x64\Release\mission2-results-transition-2026-11-02\MCRedux.pdb'
$procdump = 'C:\Mechcommander Land\CoopCrashCapture\bin\procdump\procdump64.exe'
$cl = 'C:\Program Files (x86)\Microsoft Visual Studio\18\BuildTools\VC\Tools\MSVC\14.51.36231\bin\Hostx64\x64\cl.exe'

& "$tools\Test-ProcDumpCapture.ps1" -ProcDump $procdump -Compiler $cl
& "$tools\Verify-ReduxSymbols.ps1" -Executable $exe -Pdb $pdb
```

The canary waits until ProcDump has attached, then raises an unhandled access violation. The check passes only if a dump is created. The separate WinDbg/CDB check starts the exact Redux executable under the debugger, runs `.reload /f` and `lmvm MCRedux` at the initial breakpoint, then exits before normal game startup. Its log and JSON report record whether the matching PDB was loaded. Recheck these paths and both SHA-256 values whenever the executable is rebuilt.

## Launch the isolated Mission 2 test

Three new shortcuts use copied profiles and the same co-op build for all clients. Launch these in order: `crash-capture-retry-host.lnk`, `crash-capture-retry-player2.lnk`, then `crash-capture-retry-player3.lnk`, from `C:\Mechcommander Land\MechCommanderRedux\.appdata\coop-desktop-ui\shortcuts`. They point to `src\apps\MCRedux\src\build\bin\x64\Release\mission2-results-transition-2026-11-02\MCRedux.exe` (SHA-256 `58F868D6DF902587ED3C3D68DB6393E3DF8A1678E89929E815265D9EC6D569E5`) and use disposable profile copies under `.appdata\coop-desktop-ui\mission2-crash-capture-retry-2026-11-02`. SDL3.dll from the x64 Release output is staged beside this executable so it can start; the executable and matching PDB are unchanged. The host starts Mission 2 from the profile save written after Mission 1, so play through Mission 2 normally. These shortcuts are configured to open normally in windowed mode. The earlier `crash-capture-*.lnk` set targeted an older build and is obsolete.

## Arm the Mission 2 transition capture

Use the three **windowed** clients above, which all use the same executable and disposable, isolated profiles. In PowerShell, list processes with their command lines and map the titled Host, Player 2 and Player 3 windows to PIDs:

```powershell
Get-CimInstance Win32_Process -Filter "Name = 'MCRedux.exe'" |
    Select-Object ProcessId, ExecutablePath, CommandLine
```

Once all three are at Mission 2 Results and before anyone clicks Next Mission, run:

```powershell
$tools = '.\tools\coop-crash-capture'
$exe = (Resolve-Path '.\src\apps\MCRedux\src\build\bin\x64\Release\mission2-results-transition-2026-11-02\MCRedux.exe').Path
$pdb = (Resolve-Path '.\src\apps\MCRedux\src\build\bin\x64\Release\mission2-results-transition-2026-11-02\MCRedux.pdb').Path
$procdump = 'C:\Mechcommander Land\CoopCrashCapture\bin\procdump\procdump64.exe'

& "$tools\Capture-CoopRun.ps1" `
  -HostPid <host-pid> -Player2Pid <player-2-pid> -Player3Pid <player-3-pid> `
  -Executable $exe -Pdb $pdb -ProcDump $procdump `
  -HostLog <host-coop-deployment.log> -Player2Log <player-2-coop-deployment.log> `
  -Player3Log <player-3-coop-deployment.log>
```

For these prepared profiles, the log arguments are:

```powershell
$profiles = '.\.appdata\coop-desktop-ui\mission2-crash-capture-retry-2026-11-02'
-HostLog "$profiles\host\coop-deployment.log" `
-Player2Log "$profiles\bob\coop-deployment.log" `
-Player3Log "$profiles\carol\coop-deployment.log"
```

Leave the capture PowerShell window open. It copies the exact EXE/PDB and current logs, records role-to-PID, command lines, executable/PDB hashes, branch and commit, then arms ProcDump on the host PID. If the host exits, it records the exit codes and waits briefly for guest exits. If the host reaches Logistics successfully, focus the capture PowerShell window and press Enter to detach ProcDump and finalize the run. It copies final logs and saves ProcDump output in a unique timestamped folder. The `-e` option captures an unhandled exception; `-t` also captures a process termination if the host exits without an exception dump. A termination dump alone is not proof of a crash, so compare the captured exit code and final flushed checkpoint.

If the host hangs, leave the clients open and take a live dump before closing anything:

```powershell
& '.\tools\coop-crash-capture\Capture-LiveDump.ps1' `
  -PIDToCapture <host-pid> -RunDirectory <run-folder> -ProcDump $procdump -Mode Mini
```

Use `-Mode Full` only if the Mini dump lacks needed memory. If ProcDump cannot attach or the process exits without a useful dump, preserve the run folder and use the same EXE/PDB under WinDbg for the next coordinated attempt. Avoid installing ProcDump as the system-wide postmortem debugger.

## Interactive run protocol

The next three-client run must be coordinated with the user. Arm capture only at Mission 2 Results, then have all players select Next Mission once. Do not close a hung window until a live dump is captured. After the run, correlate the exception/exit code and failing thread with the last completed bridge-writer, tactical-teardown, scenario-unload, campaign-save, and campaign-advance checkpoints. Treat a final log line as the investigation boundary, not as proof of root cause.

The existing co-op diagnostic writer opens and closes its log file for each message, so the transition checkpoints are flushed per line; no extra game-code flush was needed. The Mission 2 guest objective/RP results-screen mismatch is tracked separately from this crash-capture work.

The first three-client startup attempt exposed a wrong executable: the regular top-level `src\build\bin\x64\Release\MCRedux.exe` predates the campaign launch path and can open a PvP session. That run was closed without gameplay. A one-host probe on the staged transition-test executable then loaded `mis0102` and wrote company-ID diagnostics, confirming that this executable recognizes the campaign launch arguments. In the subsequent three-client attempt, the user still observed PvP/Ready Room instead of co-op Logistics. No transition capture was armed and Mission 2 was not played. Resolve the guest startup handoff before asking the user to replay the mission.

## Setup verification (2026-11-02)

ProcDump 12.02 x64 was tested with the disposable x64 `CrashCanary.exe`. ProcDump logged an unhandled `C0000005.ACCESS_VIOLATION` and wrote two Mini dumps (exception and process termination, each 195,230 bytes); the canary exited with `0xC0000005`. Artifacts are outside the repository at `C:\Mechcommander Land\CoopCrashCaptures\canary\20261102-225922`.

The WinDbg package's x64 CDB verified the staged transition-test executable and its adjacent PDB. CDB reported `MCRedux C (private pdb symbols)` (EXE SHA-256 `58F868D6DF902587ED3C3D68DB6393E3DF8A1678E89929E815265D9EC6D569E5`; PDB SHA-256 `A9C2FCCD611462C7BC7E549F447DB1C2733B639B922219CFB30F27E1DEADCDC7`). CDB also loaded private symbols for the older top-level executable (EXE SHA-256 `6E32457EBDF56BED6F20C6BECF70E73BF8CE0536D9F611F1212F6E065D3D2ADD`; PDB SHA-256 `F406809D5166C8A798343415E0BFDCE7D766D4B1792385D57D3BED7A234B3C41`), but that binary lacks the co-op campaign launch path and is not used for this run. The active build's symbol check log is `C:\Mechcommander Land\CoopCrashCaptures\symbol-check\windbg-redux-symbol-check.txt`. CDB exited after the symbol commands; no interactive game window or co-op clients were opened.

## Mission 2 transition run (2026-11-02)

Capture folder: `C:\Mechcommander Land\CoopCrashCaptures\mission2-results-20261102-231532`. The Host and both guests used the staged executable/PDB above. The startup logs show the same four permanent company IDs and pilot assignments on all three peers, and both guests acknowledged the host company-save fingerprint before deployment.

After all three players readied on the Mission 2 results screen, the Host ended MIS0102, unloaded the scenario, applied and saved campaign results, advanced to MIS0103, and sent the 13,344-byte authoritative save in 30 chunks. Both guests received the save and logged that they returned to Logistics for MIS0103. The user confirmed all three windows reached Mission 3 Logistics. The Host remained running; ProcDump was detached cleanly by request, exited 0, and reported that the dump-count trigger was not reached. There is no exception dump, failing thread, or crash stack from this run, so the reported crash was not reproduced here. The earlier incident remains unexplained.

The results screen still differed: the Host showed 16,000 RP earned and completed objectives, while both guests showed 0 RP and incomplete objective indicators. This is the separate guest results/reward synchronization issue; this capture run did not address it. The capture manifest records all three processes as still running at finalization; they were then closed gracefully.
