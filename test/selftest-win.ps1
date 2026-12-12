# selftest-win.ps1: local self-test of the Windows runner (host/win/crun.exe) and of the pc/ helpers
# against a Windows host. No ssh server: fakessh.exe (built with crun.exe) runs the remote command
# like the Windows OpenSSH server does (cmd.exe /c, in a job object that is killed when the session
# ends). Changes no system settings and registers no task (install is checked with --dry-run).
#
#   powershell -ExecutionPolicy Bypass -File test\selftest-win.ps1 [-Build DIR] [-Work DIR] [-ToolDirs "C:\cmake\bin;C:\ninja"]
#
# -Build: the build dir with crun.exe and fakessh.exe (default host\win\build). -ToolDirs: added to
# PATH (cmake, ctest, ninja), for this script and in the test crun.conf. -Work: where the test copies
# crun.exe and keeps its runs, sources and builds (default host\win\testwork, ignored by git; one
# folder, so an antivirus exclusion for host\win covers every executable). Uses at most 2 cores.
# Exit 0 if everything passed.
param([string]$Build = '', [string]$Work = '', [string]$ToolDirs = '')
$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $PSScriptRoot
if (-not $Build) { $Build = Join-Path $Root 'host\win\build' }
if (-not $Work) { $Work = Join-Path $Root 'host\win\testwork' }
if ($ToolDirs) { $env:PATH = "$ToolDirs;$env:PATH" }
$id = [guid]::NewGuid().ToString().Substring(0, 8)
$T = Join-Path $Work "wintest $id"        # a space on purpose
$T2 = Join-Path $Work "wintest-$id"       # crun for the pc helpers (CRUN_PATH has no spaces)
New-Item -ItemType Directory -Force "$T\bin", "$T2\bin", "$T\gen" | Out-Null
Copy-Item (Join-Path $Build 'crun.exe') "$T\bin\crun.exe"
Copy-Item (Join-Path $Build 'crun.exe') "$T2\bin\crun.exe"
$FakeSsh = Join-Path $Build 'fakessh.exe'
$Crun = "$T\bin\crun.exe"
$RunsDir = "$T\runs"
$fails = 0
function ok($m) { Write-Output "ok   $m" }
function bad($m) { Write-Output "FAIL $m"; $script:fails++ }
function check($cond, $m) { if ($cond) { ok $m } else { bad $m } }

$conf = "RUNS=`"$($T -replace '\\','/')/runs`"`nWORK=`"$($T -replace '\\','/')/work`"`nQUEUE_POLL_S=1`n"
if (Get-Command ninja -ErrorAction SilentlyContinue) { $conf += "export CMAKE_GENERATOR=Ninja`n" }
if ($ToolDirs) { $conf += "export PATH=`"$($ToolDirs -replace '\\','/');`$PATH`"`n" }
Set-Content -Encoding ASCII "$T\bin\crun.conf" $conf
Set-Content -Encoding ASCII "$T2\bin\crun.conf" $conf

# Runs a program with a raw argument string (no PowerShell re-quoting), optional stdin bytes.
function Invoke-Raw([string]$Exe, [string]$Arguments, [byte[]]$In = $null, [string]$Dir = '') {
    $psi = New-Object System.Diagnostics.ProcessStartInfo
    $psi.FileName = $Exe; $psi.Arguments = $Arguments; $psi.UseShellExecute = $false
    $psi.RedirectStandardOutput = $true; $psi.RedirectStandardError = $true; $psi.RedirectStandardInput = $true
    if ($Dir) { $psi.WorkingDirectory = $Dir }
    $p = [System.Diagnostics.Process]::Start($psi)
    $ms = New-Object System.IO.MemoryStream
    $errTask = $p.StandardError.ReadToEndAsync()
    $outTask = $p.StandardOutput.BaseStream.CopyToAsync($ms)
    if ($In) { $p.StandardInput.BaseStream.Write($In, 0, $In.Length) }
    $p.StandardInput.Close()
    $outTask.Wait(); $p.WaitForExit()
    $b = $ms.ToArray()
    [pscustomobject]@{ Code = $p.ExitCode; Bytes = $b; Out = [Text.Encoding]::UTF8.GetString($b); Err = $errTask.Result }
}
function crun([string]$a, [hashtable]$envs = @{}) {
    foreach ($k in $envs.Keys) { Set-Item "env:$k" $envs[$k] }
    try { (Invoke-Raw $Crun $a).Out } finally { foreach ($k in $envs.Keys) { Remove-Item "env:$k" } }
}
function state([string]$l) {
    foreach ($line in (crun 'list') -split "`n") {
        $w = $line.Trim() -split '\s+', 2
        if ($w[0] -eq $l) { return $w[1].Trim() }
    }
    ''
}
function waitState([string]$l, [int]$sec = 180) {
    $st = ''
    for ($i = 0; $i -lt $sec; $i++) {
        $st = state $l
        if ($st -like 'DONE*' -or $st -eq 'DIED') { return $st }
        Start-Sleep 1
    }
    "TIMEOUT ($st)"
}
function waitFor([scriptblock]$cond, [int]$sec = 60) {
    for ($i = 0; $i -lt $sec * 4; $i++) { if (& $cond) { return $true }; Start-Sleep -Milliseconds 250 }
    $false
}
function workerPid([string]$l) { [int]((Get-Content "$RunsDir\$l.pid") -split ' ')[0] }
function cmakeSleeps([string]$secs) {
    @(Get-CimInstance Win32_Process -Filter "Name='cmake.exe'" | Where-Object { $_.CommandLine -like "*-E sleep $secs*" })
}
$sleep = { param($n) "ping -n $($n + 1) 127.0.0.1 >nul" }   # cmd.exe has no sleep without a console
$null = cmakeSleeps 0   # the first CIM query of a session is slow: do it before anything is timed

Write-Output "== crun.exe ($T)"
$v = Invoke-Raw $Crun '--version'
check ($v.Out -match '^crun \d+\.\d+\.\d+ \(Windows\)') "--version: $($v.Out.Trim())"

Write-Output '== test commands (cmd, PowerShell, bash)'
$g = "`"$T\gen`" `"$T\gen\b`""
crun "start gen-pass $g 1 0 good" @{ CRUN_BUILD_CMD = 'echo building %LABEL%'; CRUN_TEST_CMD = 'echo args: %CRUN_ARGS%& if not "%CRUN_ARGS%"=="good" exit /b 1' } | Out-Null
$s = waitState gen-pass; check ($s -eq 'DONE PASSED') "test command: $s"
check ((Get-Content -Raw "$RunsDir\gen-pass.build.log") -match 'building gen-pass') 'build command saw %LABEL%'
crun "start gen-fail $g 1 5" @{ CRUN_BUILD_CMD = 'echo ok'; CRUN_TEST_CMD = 'exit /b 3' } | Out-Null
$s = waitState gen-fail; check ($s -eq 'DONE FAILED') "failing test command: $s"
check ((crun 'json') -match '"test command \(exit 3\)"') 'json names the failed test command'
crun "start gen-build $g 1 5" @{ CRUN_BUILD_CMD = 'echo compiling & exit /b 1' } | Out-Null
$s = waitState gen-build; check ($s -eq 'DONE FAILED-BUILD') "build failure: $s"
check ((Get-Content -Raw "$RunsDir\gen-build.status") -match 'compiling') 'build log tail in the status file'
crun "start ps-pass $g 1 5 `"x y`"" @{ CRUN_SHELL = 'powershell'; CRUN_BUILD_CMD = 'Write-Output "ps build $env:LABEL"'; CRUN_TEST_CMD = 'if ($CrunArgs[0] -ne "x y") { exit 4 }' } | Out-Null
$s = waitState ps-pass; check ($s -eq 'DONE PASSED') "PowerShell commands, an argument with a space: $s"
crun "start ps-fail $g 1 5" @{ CRUN_SHELL = 'powershell'; CRUN_BUILD_CMD = 'Write-Output b'; CRUN_TEST_CMD = 'exit 5' } | Out-Null
$s = waitState ps-fail; check ($s -eq 'DONE FAILED' -and (Get-Content -Raw "$RunsDir\ps-fail.log") -match 'exit 5') "PowerShell exit code: $s"
$bash = @("$env:ProgramW6432\Git\bin\bash.exe", "$env:ProgramFiles\Git\bin\bash.exe") | Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1
if ($bash) {
    crun "start sh-pass $g 1 5 good" @{ CRUN_SHELL = 'bash'; CRUN_BUILD_CMD = 'echo "sh build $LABEL"'; CRUN_TEST_CMD = 'test "$1" = good' } | Out-Null
    $s = waitState sh-pass; check ($s -eq 'DONE PASSED') "bash commands with `"`$@`": $s"
} else { Write-Output 'skip bash (no Git for Windows)' }

Write-Output '== queue'
crun "start q-first $g 1 0" @{ CRUN_BUILD_CMD = 'echo ok'; CRUN_TEST_CMD = (& $sleep 3) } | Out-Null
crun "queue q-first q-second $g 1 0" @{ CRUN_BUILD_CMD = 'echo ok'; CRUN_TEST_CMD = 'echo second' } | Out-Null
$s = state q-second; check ($s -eq 'QUEUED') "queued run shows QUEUED ($s)"
$s = waitState q-second; check ($s -eq 'DONE PASSED') "queued run ran after the first: $s"
check ((Get-Content "$RunsDir\q-second.status") -match '^dequeued after q-first') 'dequeued after q-first'

Write-Output '== foreground refusal, preemption, priorities'
crun "start bg1 $g 1 10" @{ CRUN_BUILD_CMD = 'echo ok'; CRUN_TEST_CMD = (& $sleep 8) } | Out-Null
$idle = waitFor { @(Get-Process ping -ErrorAction SilentlyContinue | Where-Object { $_.PriorityClass -eq 'Idle' }).Count -gt 0 } 20
check $idle 'background run (NICE 10): its processes have idle priority'
crun "start fg1 $g 1 0" @{ CRUN_BUILD_CMD = 'echo ok'; CRUN_TEST_CMD = (& $sleep 4) } | Out-Null
$r = crun "start fg2 $g 1 0" @{ CRUN_BUILD_CMD = 'echo ok'; CRUN_TEST_CMD = 'echo x' }
check ($r -like 'REFUSED*') "second foreground run refused ($($r.Trim()))"
check ((Get-Content "$RunsDir\bg1.status") -match '^PREEMPTED') 'background run preempted'
$gone = waitFor { @(Get-Process ping -ErrorAction SilentlyContinue | Where-Object { $_.PriorityClass -eq 'Idle' }).Count -eq 0 } 10
check $gone 'preempted run: its process tree is gone'
$normal = @(Get-Process ping -ErrorAction SilentlyContinue | Where-Object { $_.PriorityClass -eq 'Normal' }).Count -gt 0
check $normal 'foreground run: normal priority'
$s = waitState bg1; check ($s -eq 'DONE PASSED') "preempted run resumed and finished: $s"
check ((Get-Content "$RunsDir\bg1.status") -match '^resumed') 'resumed line after the foreground run ended'

$haveCmake = [bool](Get-Command cmake -ErrorAction SilentlyContinue) -and [bool](Get-Command ctest -ErrorAction SilentlyContinue)
if ($haveCmake) {
    Write-Output '== ctest (checkpoints, kill, stop, boot)'
    $P = "$T\proj"
    New-Item -ItemType Directory -Force $P | Out-Null
    Set-Content -Encoding ASCII "$P\CMakeLists.txt" @'
cmake_minimum_required(VERSION 3.10)
project(smoke NONE)
enable_testing()
add_test(NAME t_first COMMAND ${CMAKE_COMMAND} -E echo first)
add_test(NAME t_slow COMMAND ${CMAKE_COMMAND} -E sleep 20)
add_test(NAME t_fail COMMAND ${CMAKE_COMMAND} -E false)
set_tests_properties(t_slow PROPERTIES DEPENDS t_first)
'@
    $pb = "`"$P`" `"$T\proj build`""
    crun "start ct1 $pb 1 0" | Out-Null
    $s = waitState ct1; check ($s -eq 'DONE FAILED') "ctest run: $s"
    check ((crun 'json') -match '"failed":\["t_fail"\]') 'json lists t_fail as failed'
    check ((Get-Content "$RunsDir\ct1.status") -contains 'results: 3 of 3, failed 1, no result 0') '3 results, 1 failed'

    # kill the worker in the middle (no status line): DIED, the test processes die with it; resume
    crun "start ct2 $pb 1 0 -E t_fail" | Out-Null
    $f = waitFor { (Test-Path "$RunsDir\ct2.log") -and ((Get-Content -Raw "$RunsDir\ct2.log") -match 't_first .*Passed') } 60
    $null = waitFor { @(cmakeSleeps 20).Count -gt 0 } 10
    Stop-Process -Id (workerPid ct2) -Force
    Start-Sleep 1
    check ($f -and (state ct2) -eq 'DIED') "killed run shows DIED ($(state ct2))"
    check (@(cmakeSleeps 20).Count -eq 0) 'killed run: the running test died with it (job object)'
    crun 'resume ct2' | Out-Null
    $s = waitState ct2; check ($s -eq 'DONE PASSED') "resumed run: $s"
    $n = @(Get-Content "$RunsDir\ct2.log" | Where-Object { $_ -match 't_first .*Passed' }).Count
    check ($n -eq 1) "finished test not rerun on resume (t_first ran $n times)"
    check ((Get-Content "$RunsDir\ct2.status") -contains 'tests 2, with a result 1, to run 1') 'resume ran only the rest'

    # stop: the tree dies, DONE STOPPED, never resumed
    crun "start ct3 $pb 1 0 -E t_fail" | Out-Null
    $null = waitFor { @(cmakeSleeps 20).Count -gt 0 } 60
    $r = crun 'stop ct3'
    check ($r -match "stopped 'ct3'" -and (state ct3) -like 'DONE STOPPED*') "stop: $(state ct3)"
    check (@(cmakeSleeps 20).Count -eq 0) 'stop killed the whole process tree'
    $r = crun 'resume ct3'
    check ($r -match 'is finished') "a stopped run is not resumed ($($r.Trim()))"

    # crun boot resumes a DIED run (as after a reboot)
    crun "start ct4 $pb 1 5 -E t_fail" | Out-Null
    $null = waitFor { (Test-Path "$RunsDir\ct4.log") -and ((Get-Content -Raw "$RunsDir\ct4.log") -match 't_first .*Passed') } 60
    Stop-Process -Id (workerPid ct4) -Force
    Start-Sleep 1
    $r = crun 'boot'
    check ($r -match "resumed run 'ct4'") "boot resumes the DIED run"
    $s = waitState ct4; check ($s -eq 'DONE PASSED') "booted run: $s"
} else { Write-Output 'skip ctest part (no cmake/ctest; pass -ToolDirs)' }

Write-Output '== a run outlives the ssh session (fakessh: session job, killed when it ends)'
# the remote command is one ssh argument (quotes escaped for the argv parser), as ssh sends it
function argq([string]$x) { '"' + ($x -replace '"', '\"') + '"' }
$cq = "`"$Crun`""
foreach ($mode in @('breakaway', 'kill')) {
    $env:FAKESSH_JOB = $mode; $env:CRUN_BUILD_CMD = 'echo ok'; $env:CRUN_TEST_CMD = (& $sleep 4)
    $o = Invoke-Raw $FakeSsh ("-o BatchMode=yes localhost " + (argq "$cq start surv-$mode $g 1 5"))
    Remove-Item env:FAKESSH_JOB, env:CRUN_BUILD_CMD, env:CRUN_TEST_CMD
    Start-Sleep 2
    $how = if ($mode -eq 'kill') { 'no breakaway: WMI' } else { 'breakaway' }
    check ($o.Out -match 'started' -and (state "surv-$mode") -eq 'RUNNING') "session ended, run still RUNNING ($how)"
    $s = waitState "surv-$mode"; check ($s -eq 'DONE PASSED') "it finished: $s"
}
# control: a plain child dies with the session, and shows DIED
$env:FAKESSH_JOB = 'kill'; $env:CRUN_LAUNCH = 'plain'; $env:CRUN_BUILD_CMD = 'echo ok'; $env:CRUN_TEST_CMD = (& $sleep 4)
$null = Invoke-Raw $FakeSsh ("localhost " + (argq "$cq start surv-plain $g 1 5"))
Remove-Item env:FAKESSH_JOB, env:CRUN_LAUNCH, env:CRUN_BUILD_CMD, env:CRUN_TEST_CMD
Start-Sleep 1
check ((state surv-plain) -eq 'DIED') "control: without breakaway or WMI the run dies with the session ($(state surv-plain))"
crun 'stop surv-plain' | Out-Null   # else the next foreground run's end resumes it (boot rules)

Write-Output '== submit (git archive on stdin)'
$git = Get-Command git -ErrorAction SilentlyContinue
if ($git) {
    $G = "$T\repo"
    New-Item -ItemType Directory -Force $G | Out-Null
    $gitc = { param($a) $x = Invoke-Raw $git.Source $a $null $G; if ($x.Code) { throw "git $a : $($x.Err)" }; $x }
    & $gitc 'init -q .' | Out-Null
    & $gitc 'config user.email t@example.invalid' | Out-Null
    & $gitc 'config user.name t' | Out-Null
    & $gitc 'config core.autocrlf false' | Out-Null
    Set-Content -Encoding ASCII "$G\.crun.conf" @'
BUILD_CMD=true
TEST_CMD='test -f "$SRC/hello.txt"'
WIN_BUILD_CMD='echo build'
WIN_TEST_CMD='if not exist "%SRC%\hello.txt" exit /b 1'
'@
    Set-Content -Encoding ASCII "$G\hello.txt" 'hi'
    & $gitc 'add .' | Out-Null
    & $gitc 'commit -qm one' | Out-Null
    $c1 = (& $gitc 'rev-parse HEAD').Out.Trim()
    $tar = (& $gitc 'archive --format=tar HEAD').Bytes
    $o = Invoke-Raw $Crun "submit sub1 $c1 1 0" $tar
    check ($o.Out -match "started run 'sub1' \(commit $c1\)") 'submit started'
    $s = waitState sub1; check ($s -eq 'DONE PASSED') "submitted run (.crun.conf WIN_* commands): $s"
    check ((Get-Content "$RunsDir\sub1.meta") -contains "COMMIT=$c1") 'run records the commit'
    $hello = "$T\work\sub1\src\hello.txt"
    $t1 = (Get-Item $hello).LastWriteTimeUtc
    Start-Sleep 2
    Set-Content -Encoding ASCII "$G\other.txt" 'two'
    & $gitc 'add other.txt' | Out-Null
    & $gitc 'commit -qm two' | Out-Null
    $c2 = (& $gitc 'rev-parse HEAD').Out.Trim()
    $tar = (& $gitc 'archive --format=tar HEAD').Bytes
    $null = Invoke-Raw $Crun "submit sub1 $c2 1 0" $tar
    $s = waitState sub1; check ($s -eq 'DONE PASSED') "same label sent again: $s"
    check ((Test-Path "$T\work\sub1\src\other.txt") -and (Get-Item $hello).LastWriteTimeUtc -eq $t1) 'unchanged file keeps its old time (incremental build)'

    Write-Output '== pack, tail, archive'
    $p = Invoke-Raw $Crun 'pack sub1'
    [IO.File]::WriteAllBytes("$T\pack.tar", $p.Bytes)
    $list = (Invoke-Raw "$env:SystemRoot\System32\tar.exe" "-tf `"$T\pack.tar`"").Out
    check ($list -match 'sub1\.status' -and $list -match 'sub1\.log' -and $list -match 'sub1\.meta') 'pack: a tar of the run files'
    $tl = crun 'tail sub1 5'
    check ($tl -match '======== .*/sub1\.status' -and $tl -match 'DONE PASSED') 'tail: status and log'
    $a = crun 'archive gen-build q-first'
    check ($a.Trim() -eq 'archived 2' -and (Test-Path "$RunsDir\archive\gen-build.status") -and -not (Test-Path "$RunsDir\gen-build.status")) "archive: $($a.Trim())"
} else { Write-Output 'skip submit (no git)' }

Write-Output '== json'
try {
    $j = (crun 'json') | ConvertFrom-Json
    check ($j.schema -eq 2 -and $j.host -and $j.cpu_threads -gt 0 -and $j.mem_total_kb -gt 0 -and $j.load.Count -eq 3) "crun json is valid JSON ($($j.runs.Count) runs, load $($j.load -join ' '), temp $($j.temp_c))"
    $keys = 'label state mode commit after src jobs nice args start attempt tests_total elapsed_s tests_done passed failed_count failed last_test eta_s' -split ' '
    $missing = @($keys | Where-Object { -not ($j.runs[0].PSObject.Properties.Name -contains $_) })
    check ($missing.Count -eq 0) "run objects have every key of host/crun's json $missing"
} catch { bad "crun json is not valid JSON: $_" }

Write-Output '== bench (2 threads)'
crun "start bench-busy $g 1 10" @{ CRUN_BUILD_CMD = 'echo ok'; CRUN_TEST_CMD = (& $sleep 6) } | Out-Null
$b = crun 'bench'
check ($b -match 'REFUSED') 'bench refused while a run is live'
crun 'stop bench-busy' | Out-Null
$b = crun 'bench' @{ CRUN_BENCH_THREADS = '2' }
try {
    $bj = Get-Content -Raw "$RunsDir\bench.json" | ConvertFrom-Json
    check ($bj.threads -eq 2 -and $bj.single -gt 0 -and $bj.multi -gt 0 -and $bj.single_s -gt 0) "bench: 1-core $($bj.single), all-core $($bj.multi), $($bj.compiles_per_min) compiles/min ($($bj.cc))"
    $jb = ((crun 'json') | ConvertFrom-Json).bench
    check ($jb.single -eq $bj.single) 'json carries the bench scores'
} catch { bad "bench.json: $_ $b" }

Write-Output '== install (dry run only)'
$d = crun 'install --dry-run'
try {
    $x = [xml]($d.Substring(0, $d.IndexOf('</Task>') + 7))
    check ($x.Task.Triggers.BootTrigger -and $x.Task.Principals.Principal.LogonType -eq 'S4U' -and $x.Task.Actions.Exec.Command -eq $Crun -and $x.Task.Actions.Exec.Arguments -eq 'boot') 'install: boot task XML (S4U, crun boot)'
} catch { bad "install: task XML does not parse: $_" }
check ($d -match 'schtasks\.exe"? /Create /TN farmhand-crun-boot /XML') 'install: the schtasks command'
$d = crun 'install --dry-run --logon'
check ($d -match '<LogonTrigger>' -and $d -match 'InteractiveToken') 'install --logon: logon trigger'
check ((crun 'uninstall --dry-run') -match '/Delete /TN farmhand-crun-boot /F') 'uninstall: the schtasks command'

$bashExe = if ($bash) { $bash } else { $null }
if ($bashExe -and $git) {
    Write-Output '== pc helpers against a Windows host (fakessh, cmd.exe as the ssh shell)'
    $sh = "$T\pc-test.sh"
    Set-Content -Encoding ASCII $sh @'
ROOT=$1; CRUNP=$2; FAKESSH=$3; T=$4; REPO=$5; RUNS=$6
fails=0
ok() { echo "ok   $*"; }
bad() { echo "FAIL $*"; fails=$((fails + 1)); }
printf 'local  localhost  %s\n' "$CRUNP" > "$T/hosts.conf"
export FARM_HOSTS="$T/hosts.conf" FARM_SSH="$FAKESSH"
(cd "$REPO" && sh "$ROOT/pc/farm-send" -j 1 local send1) > /dev/null || bad "farm-send"
r=$(sh "$ROOT/pc/farm-crun" local wait send1)
echo "$r" | grep -q 'state: DONE PASSED' && ok "farm-send + farm-crun wait: DONE PASSED (POSIX .crun.conf commands run in bash)" || { bad "farm-crun wait"; echo "$r"; }
sh "$ROOT/pc/farm-status" | grep -q 'send1 .*DONE PASSED' && ok "farm-status" || bad "farm-status"
sh "$ROOT/pc/farm-status" -j | grep -q '"label":"send1"' && ok "farm-status -j" || bad "farm-status -j"
(cd "$T" && sh "$ROOT/pc/farm-fetch" local send1 > /dev/null) && [ -f "$T/farm-results/local/send1/send1.log" ] && ok "farm-fetch" || bad "farm-fetch"
(cd "$REPO" && sh "$ROOT/pc/farm-send" -j 1 local send2 '^a|b&c<d>(e)' 'x y' "it's") > /dev/null || bad "farm-send with special arguments"
sh "$ROOT/pc/farm-crun" local wait send2 > /dev/null
printf '%s\n' '^a|b&c<d>(e)' 'x y' "it's" | cmp -s - "$RUNS/send2.args" && ok "arguments with | & < > ( ) ^ ' and spaces arrive unchanged" || { bad "arguments changed"; cat "$RUNS/send2.args"; }
r=$(sh "$ROOT/pc/farm-crun" local status 'a b' 2>&1)
echo "$r" | grep -q 'LABEL: letters' && ok "an argument with a space stays one argument" || { bad "space argument: $r"; }
r=$(sh "$ROOT/pc/farm-crun" local status '50%' 2>&1)
echo "$r" | grep -q 'not allowed for a Windows host' && ok "farm-crun refuses % for a Windows host" || bad "% not refused: $r"
FAKESSH_SHELL=powershell sh "$ROOT/pc/farm-crun" local status send1 | grep -q 'state: DONE PASSED' && ok "PowerShell as the ssh shell: farm-crun status" || bad "PowerShell ssh shell"
exit $fails
'@
    $crunp = "$T2\bin\crun.exe" -replace '\\', '/'
    $o = Invoke-Raw $bashExe "`"$sh`" `"$($Root -replace '\\','/')`" `"$crunp`" `"$($FakeSsh -replace '\\','/')`" `"$($T -replace '\\','/')`" `"$($G -replace '\\','/')`" `"$($RunsDir -replace '\\','/')`""
    $o.Out.TrimEnd() -split "`n" | ForEach-Object { Write-Output $_.TrimEnd() }
    $script:fails += [int]$o.Code
} else { Write-Output 'skip pc helpers (needs Git for Windows: bash and git)' }

# leave nothing running
foreach ($l in (crun 'list') -split "`n") { $w = $l.Trim() -split '\s+'; if ($w.Count -ge 2 -and ($w[1] -eq 'RUNNING' -or $w[1] -eq 'QUEUED')) { crun "stop $($w[0])" | Out-Null } }
Write-Output ''
if ($fails -eq 0) {
    Write-Output 'ALL PASSED'
    Remove-Item -Recurse -Force $T, $T2 -ErrorAction SilentlyContinue
} else { Write-Output "$fails FAILED (files kept in $T)" }
exit $fails
