# farmhand

Turn spare Linux, macOS and Windows machines into a small build-and-test farm that a coding agent (Claude
Code, or any other) can drive from your PC, and that you can watch with a small desktop monitor.

No server, no daemon, no database: a POSIX shell script on each host (`crun`; `crun.exe` on Windows),
a few shell helpers on the PC that talk to it over ssh, and a read-only Qt monitor.

```
 PC (Windows Git Bash, Linux, macOS)                    hosts (Linux, macOS, Windows)
 pc/farm-send  --- git archive of a commit, ssh --->    crun submit  -> build + tests in background
 pc/farm-status / farm-crun / farm-fetch  -- ssh -->    crun list / status / wait / stop / pack
 monitor/FarmMonitor (polls) --------------- ssh -->    crun json
```

## The idea

- **Every run is tied to a commit.** `farm-send` ships the tracked files of a commit (`git
  archive`), and the run records the commit id. A result without a commit cannot be reproduced.
  Commit first (a `wip/` branch is fine), then send. Where an agent must test before it may commit,
  `farm-send -w` ships the working tree and records the commit as `<id>+dirty`, so the result is
  marked as not reproducible from the commit alone.
- **Runs are checkpointed and resumable.** With ctest, a test that has a result in the log is never
  run again: after a crash, a reboot or a power cut, `crun resume` (or the boot hook, by itself)
  runs only the rest. Liveness is `pid + boot id`, so a run that silently vanished shows **DIED**
  instead of RUNNING forever.
- **Foreground before background.** NICE 0 is a foreground run (a verification someone waits for):
  one per host, a second one is REFUSED. NICE > 0 is background work (sweeps, long campaigns): it
  runs niced, is preempted by a foreground start, and resumes by itself when the foreground run ends.
- **The farm is a portability check.** Different distributions, compilers (GCC versions, Clang), C
  libraries (glibc, musl) and CPUs (x86-64, ARM64) build the same commit. Every farm run is also a
  build on every toolchain you own, and catches warnings-as-errors, undefined behaviour and
  `long double` assumptions before your users do.
- **Watch it.** `crun json` is one JSON snapshot per host (load, threads, memory, temperature, runs
  with progress and failures). The monitor shows all hosts in one window with tray notifications,
  and can serve a read-only status page for your phone on the local network (`http_port`).

## Layout

| Path | What |
|---|---|
| `host/crun` | The runner (POSIX sh: busybox ash, dash, bash, macOS sh). `crun` without arguments prints its usage |
| `host/crun.conf.example` | Per-host settings: runs dir, build and test commands, extra CMake flags |
| `host/crun-resume.service`, `host/com.farmhand.crun-resume.plist`, `host/crun.start` | Boot hooks (systemd, launchd, OpenRC) that resume unfinished runs |
| `host/win/` | `crun.exe`, the Windows runner (C++17, Win32): source, CMake build, `crun.conf.example` |
| `host/sweep.sh`, `host/sweep_report.sh` | Resumable seed sweeps (`xargs -P`, one result file per seed) and their summary |
| `pc/farm-send`, `farm-free`, `farm-status`, `farm-crun`, `farm-fetch` | PC helpers (Git Bash on Windows, Linux, macOS); hosts in `pc/farm-hosts.conf` |
| `monitor/` | FarmMonitor, the Qt 6 desktop monitor ([monitor/README.md](monitor/README.md)) |
| `test/selftest.sh` | Local self-test of crun, sweep and the PC helpers (no remote host needed) |
| `test/selftest-win.ps1` | Local self-test of `crun.exe` and of the PC helpers against a Windows host (no ssh server needed) |
| `AGENTS.md`, `CLAUDE.md` | Setup and operating instructions for a coding agent |

![FarmMonitor watching five hosts and the PC](docs/monitor.png)

*FarmMonitor: one card per host (load, memory, temperature, runs with progress and failures), the PC's own resources, worktrees and job table.*

## Quick start

On each host (needs only `sh`, `tar` and your toolchain, e.g. `cmake ninja g++`; no git):

```
mkdir -p ~/farm/bin && cp host/crun ~/farm/bin/ && chmod +x ~/farm/bin/crun
cp host/crun.conf.example ~/farm/bin/crun.conf      # edit if the defaults do not fit
~/farm/bin/crun json                                # one line of JSON: it works
```

Then install a boot hook from `host/` so unfinished runs resume after a reboot.

On the PC, with passwordless ssh to each host:

```
cp pc/farm-hosts.conf.example pc/farm-hosts.conf    # one line per host: name, ssh target, crun path
cd ~/src/myproject
/path/to/farmhand/pc/farm-send host1 first-run      # sends HEAD, builds, runs ctest in the background
/path/to/farmhand/pc/farm-crun host1 wait first-run # returns when DONE or DIED (or after 9 minutes)
/path/to/farmhand/pc/farm-status                    # every run on every host
/path/to/farmhand/pc/farm-free                      # hosts where a foreground run would start now
```

Not CMake? Put the commands in the project (`.crun.conf` at the top of the repository) or in the
host's `crun.conf`:

```
BUILD_CMD='cd "$SRC" && cargo build --release --target-dir "$BUILD"'
TEST_CMD='cd "$SRC" && cargo test --release --target-dir "$BUILD"'
```

With ctest, resume reruns only the tests without a result. Any other `TEST_CMD` is one unit: a
resume runs the whole command again (unless the command itself skips finished work, like
`sweep.sh`).

Rank the hosts: `crun bench` (on an idle host) scores one core, all threads and C compiles per
minute (higher is faster; the same workload on every OS), saved with the runs and shown by
`crun json` and the monitor.

Queue a run behind another: `crun queue AFTER LABEL SRC BUILD JOBS NICE [args]` shows as QUEUED and
starts when AFTER is done.

To hand the farm to a coding agent, point it at [AGENTS.md](AGENTS.md) (Claude Code reads
[CLAUDE.md](CLAUDE.md) by itself when started in this repository).

## Windows hosts

A Windows 10/11 machine can be a host: the Windows OpenSSH server plus `crun.exe`, a native port
of `crun` (same subcommands, output and run files, so the PC helpers, `crun json` and the monitor
work unchanged). Download `crun.exe` from this repository's GitHub releases (check it against
`SHA256SUMS`) or build it (`host/win/CMakeLists.txt`: MinGW or MSVC, one static exe). Setup: [AGENTS.md](AGENTS.md) 1.9.

- `farm-hosts.conf`: give the full path, ending in `.exe`, e.g. `C:/farm/bin/crun.exe`; that marks a
  Windows host and the helpers quote arguments for cmd.exe/PowerShell (arguments with `" % $` or a
  backquote are refused). Monitor `hosts.json`: `"command": "C:/farm/bin/crun.exe json"` (a `.exe`
  command, or `"os": "windows"`, makes log tail and Purge use `crun.exe tail` / `crun.exe archive`).
- Commands run with `cmd.exe /d /s /c` in BUILD and see `%SRC% %BUILD% %JOBS% %LABEL% %CRUN_ARGS%`;
  `SHELL=powershell|pwsh|bash` in `crun.conf` changes that. A project's `.crun.conf` may carry
  `WIN_BUILD_CMD` / `WIN_TEST_CMD`; its plain `BUILD_CMD` / `TEST_CMD` are sh commands and run in
  Git Bash. The default build is CMake (Release, also for Visual Studio generators; ctest `-C Release`).
- Runs survive the end of the ssh session (the server kills its session's job object): the run
  process is started outside it (`CREATE_BREAKAWAY_FROM_JOB`, else through WMI
  `Win32_Process.Create`). Each run keeps its build and test processes in its own job object, so
  `stop`, preemption and a killed run take the whole process tree with them.
- NICE 0 runs at normal priority; NICE 1-9 below normal, 10 and more idle (a job limit, inherited by
  every process of the run).
- `crun.pid` holds `pid boot_id creation_time`: the boot id is Windows' boot counter, and the
  creation time guards against reused process ids.
- `crun json`: Windows has no load average. `load` is CPU utility (`% Processor Utility`, sampled 1 s)
  times the thread count, i.e. busy threads; the 5- and 15-minute values average these samples over
  the json calls. `temp_c` is the hottest ACPI thermal zone, or null.
- Boot resume: `crun install` registers a Task Scheduler task that runs `crun boot` at startup as you,
  whether logged on or not (needs an elevated prompt; `crun install --logon` runs it at your logon
  without admin; `--dry-run` only prints the task).
- Antivirus: an unsigned, new executable that starts detached processes can be flagged by antivirus
  software. The fix is code signing (for whoever distributes the exe) or, with the machine owner's
  approval, an exclusion for the farm folder. Scanning also slows builds noticeably.

## Self-test

```
sh test/selftest.sh          # needs cmake/ctest and ninja or make for the ctest part
```

On Windows, also (builds `crun.exe` first: see `host/win/CMakeLists.txt`; cmake, ctest and ninja on
the PATH or in `-ToolDirs`):

```
powershell -ExecutionPolicy Bypass -File test\selftest-win.ps1 -ToolDirs "C:\path\to\cmake\bin;C:\path\to\ninja"
```

`selftest.sh` runs `sh -n` on every script with each shell it finds, then a local smoke test of crun (test
command, build failure, ctest with a failed test, kill-and-resume checkpoints, queue, foreground
refusal and preemption, JSON), sweep.sh and the PC helpers through a fake ssh.

## License

MIT, see [LICENSE](LICENSE).
