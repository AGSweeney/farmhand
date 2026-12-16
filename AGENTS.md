# Instructions for coding agents: setting up and operating a farmhand farm

You (a coding agent such as Claude Code, Codex, Aider or similar) set up a build-and-test farm on
the user's spare machines and then use it to build and test their projects. Read README.md first
for the idea. This file is the procedure. Work in small verified steps, and tell the user what you
did and what you found after each phase.

Terms: **PC** = the user's own machine where you run. **Host** = a farm machine (Linux, macOS or Windows).
`FH` = the path of this repository on the PC.

## Ground rules

1. **Ask, don't guess, about machines.** Host names, addresses, user names and what each machine
   may be used for come from the user. Never scan the network for machines.
2. **Commit before you dispatch.** A run tests a commit (`farm-send` sends `git archive` of a
   commit, never uncommitted changes). Commit to a `wip/` branch if the work is not finished.
   Exception: if you may not commit yet (the user or an orchestrator commits), `farm-send -w`
   sends the working tree; the run records `<commit>+dirty`. Report such results that way.
   Report results with the commit id.
3. **Drive the farm through the tools,** `FH/pc/farm-*` (and `crun` on the host). Use a raw ssh
   shell only for setup and for problems the tools cannot handle, and say so.
4. **One foreground run per host.** NICE 0 is for runs the user waits for; everything else
   (sweeps, long campaigns, speculative runs) is background (NICE 10 or more).
5. **Respect the PC's core budget.** Ask the user how many cores you may use on the PC (if they
   do not say, use at most 2 to 4) and keep local builds and tests within it (`-j`). Long tests
   belong on the farm.
6. **Keep the human informed.** Say what runs where and when it should finish; report results as
   they come in (pass/fail, failed tests, commit, host). Optionally keep `pc-status.json` up to
   date for the monitor (see below).

## Part 1: setup

### 1.1 Inventory

Ask the user for: each host's ssh target (user@address or an alias), whether passwordless ssh
already works, which user should own the runs, and whether the machine is dedicated or shared
(shared machines get background work only, or a lower JOBS). Then measure each host (once ssh
works, step 1.2):

```
ssh HOST 'uname -a; nproc 2>/dev/null || sysctl -n hw.ncpu; free -g 2>/dev/null || sysctl -n hw.memsize;
          df -h ~ | tail -1; cc --version | head -1; c++ --version | head -1; cmake --version | head -1;
          ninja --version; ls /etc/os-release && . /etc/os-release && echo "$PRETTY_NAME"'
```

Write a table for the user: host, OS, CPU threads, RAM, free disk, compiler and version, C library
(glibc or musl: `ldd --version 2>&1 | head -1`), CMake. Point out what is missing for the user's
projects (e.g. `sudo apt install build-essential cmake ninja-build git`, musl systems with apk: `apk add build-base
cmake ninja`, macOS `xcode-select --install` then `brew install cmake ninja`, plus `brew install macmon` so `crun json` can report the Apple Silicon CPU temperature without root). Installing packages
needs the user's consent and usually their password: ask them to run it, or to allow you.

The differences between hosts (GCC versions, Clang, musl, ARM64) are a feature: note them.

### 1.2 Passwordless ssh

From the PC (Git Bash on Windows):

```
ls ~/.ssh/id_ed25519.pub || ssh-keygen -t ed25519 -N "" -f ~/.ssh/id_ed25519
ssh-copy-id USER@ADDRESS            # asks for the password once; the user may need to type it
ssh -o BatchMode=yes USER@ADDRESS true && echo OK
```

No `ssh-copy-id` (Windows OpenSSH): `cat ~/.ssh/id_ed25519.pub | ssh USER@ADDRESS 'mkdir -p ~/.ssh &&
cat >> ~/.ssh/authorized_keys && chmod 700 ~/.ssh && chmod 600 ~/.ssh/authorized_keys'`.
Suggest an alias per host in `~/.ssh/config` (Host, HostName, User). Every farm tool uses
`BatchMode=yes`, so a missing key fails fast instead of hanging on a password prompt.

macOS host: Remote Login must be on (System Settings, General, Sharing), and the Mac must not sleep
while runs are live (Energy settings: prevent automatic sleeping; or ask the user to run
`sudo pmset -a sleep 0`). A fixed IP address (DHCP reservation) helps.

### 1.3 Install crun on each host

```
ssh HOST 'mkdir -p ~/farm/bin ~/farm/runs'
scp FH/host/crun HOST:farm/bin/crun.new && ssh HOST 'chmod +x ~/farm/bin/crun.new && mv ~/farm/bin/crun.new ~/farm/bin/crun'
scp FH/host/crun.conf.example HOST:farm/bin/crun.conf      # first install only
ssh HOST '~/farm/bin/crun json'                             # one JSON line
```

**Updating crun on a host with live runs: always write `crun.new` and `mv` it over `crun`** (as
above). A running `sh` reads its script while it runs; overwriting the file in place can corrupt
live runs. `mv` replaces the directory entry atomically and the old file stays intact for the
processes that have it open.

If the ssh login is not the user that should own the runs, install under the owner and use a
wrapper (`su OWNER -s /bin/sh -c`) in the hosts file (1.6). `crun` must always run as the owner of
the runs: its liveness check cannot see other users' processes and would report DIED.

### 1.4 crun.conf

Defaults (no edit needed for a CMake + ctest project): runs in `~/farm/runs`, sources and builds
of `crun submit` in `~/farm/work/LABEL/`, CMake configure and build. Set per host as needed:

- `export CMAKE_GENERATOR=Ninja` if ninja is installed (faster than Makefiles).
- `CMAKE_ARGS=...` for host-specific flags, e.g. a warning that only this compiler raises and that
  is not fixed yet (`-DCMAKE_CXX_FLAGS=-Wno-error=...`). Tell the user: it is a real portability
  finding, to be fixed in the source.
- `BUILD_CMD` / `TEST_CMD` for non-CMake projects. Better: commit a `.crun.conf` with them at the
  top of the project, so every host uses the same commands and they travel with the commit.

### 1.5 Boot hook (resume after a reboot)

Pick by init system; edit the user name and the path of crun in the file first.

- systemd: `FH/host/crun-resume.service` to `/etc/systemd/system/`, then `systemctl daemon-reload
  && systemctl enable crun-resume.service` (root).
- OpenRC: `FH/host/crun.start` to `/etc/local.d/`, `chmod +x`, `rc-update add local default`.
- macOS: `FH/host/com.farmhand.crun-resume.plist` to `~/Library/LaunchAgents/` and `launchctl load`
  it (runs at login; for a headless Mac use automatic login, or install it as a LaunchDaemon with a
  `UserName` key).

These need root; ask the user. Verify after the user's next convenient reboot: a run that was live
before it continues (`crun list` shows RUNNING again, its status file has a new `attempt` line).

### 1.6 Register the hosts on the PC

`FH/pc/farm-hosts.conf` (copy from `farm-hosts.conf.example`; not tracked by git):

```
# NAME   SSH_TARGET           CRUN_PATH          [WRAPPER...]
host1    builder@192.0.2.10   ~/farm/bin/crun
host2    host2                ~/farm/bin/crun    su builder -s /bin/sh -c
```

Check: `FH/pc/farm-status` lists every host (no runs yet).

### 1.7 Smoke run on every host

With a small project of the user's (or any CMake project with tests), committed:

```
cd PROJECT && FH/pc/farm-send -j 2 host1 smoke-host1
FH/pc/farm-crun host1 wait smoke-host1
```

Expect `DONE PASSED` (or the project's known failures). Record per host how long the build and the
tests took: this is the host's speed, the basis for choosing hosts later. If the build fails on
one host only, that is a portability finding: report it with the compiler and the error.

**Benchmark every host once** while it is idle: `FH/pc/farm-crun HOST bench`. It writes three scores
(higher is faster) to `RUNS/bench.json`, shown by `crun json` and the monitor: `single` (one core),
`multi` (all threads at once) and `compiles_per_min` (a fixed C file at -O2 on all threads; usually
what matters most for a build farm). It takes a few seconds per unit of work and loads every core,
so it refuses while a run is live; never bench a host that is running work (`--force` exists for
the user, not for you). Bench again after hardware, BIOS or power-mode changes.

### 1.8 Monitor

Build it (`FH/monitor/README.md`, Build section; on Windows the Qt MinGW kit). Start it once to
create `hosts.json` next to the program, then replace the example hosts with the real ones (same
ssh targets; `command` = the crun path plus ` json`, inside the wrapper if there is one).
Optionally set `pc_repos` (the user's repositories, to list worktrees and uncommitted changes) and
`pc_status_file`. Check with `FarmMonitor --once`: every host OK. Show the user how to open it.

### 1.9 Windows hosts

A Windows 10/11 machine runs `crun.exe` (README, "Windows hosts"). Steps, in order:

1. **OpenSSH Server** (needs admin: the user does it, or approves it). Settings, System, Optional
   features, add "OpenSSH Server"; then in an elevated PowerShell `Start-Service sshd;
   Set-Service sshd -StartupType Automatic`. Keys: `C:\Users\USER\.ssh\authorized_keys` for a normal
   user; for a user in the Administrators group the server reads
   `C:\ProgramData\ssh\administrators_authorized_keys` instead (owned by Administrators/SYSTEM only).
2. **Default shell**: leave cmd.exe (the server's default; the PC helpers are tested with it).
   PowerShell also works for plain arguments: `New-ItemProperty -Path HKLM:\SOFTWARE\OpenSSH -Name
   DefaultShell -Value C:\Windows\System32\WindowsPowerShell\v1.0\powershell.exe` (admin).
3. **crun.exe**: from the GitHub release (verify `SHA256SUMS`) or built from `host/win/`. Put it and
   `host/win/crun.conf.example` (as `crun.conf`) in `C:\farm\bin` (`scp` works: `scp crun.exe
   HOST:C:/farm/bin/`). Check: `ssh HOST C:/farm/bin/crun.exe json`.
4. **crun.conf**: put the toolchain on `PATH` there (`export PATH="C:/.../cmake/bin;...;$PATH"`):
   runs started at boot or through WMI see only the user's and system's PATH, not the ssh session's.
   CMake + Ninja + MinGW: `export CMAKE_GENERATOR=Ninja`. MSVC: a `BUILD_CMD` that calls `vcvars64.bat`
   first (example in the file). `ctest` must be on the PATH for the default (ctest) test mode.
5. **Boot resume**: on the host, in an elevated prompt, `C:\farm\bin\crun.exe install` (a Task
   Scheduler task "farmhand-crun-boot" runs `crun boot` at startup as that user, logged on or not; it
   asks for no password, so network shares are not available to it). Without admin:
   `crun.exe install --logon` (at the user's logon). Show the user `crun.exe install --dry-run` first.
6. **Register**: `farm-hosts.conf` line `winhost  USER@ADDRESS  C:/farm/bin/crun.exe` (a path ending
   in `.exe` = Windows quoting; no WRAPPER); monitor `hosts.json` `"command": "C:/farm/bin/crun.exe
   json"`. Then the smoke run (1.7).

Updating `crun.exe` while runs are live: a running exe cannot be overwritten, but it can be renamed:
`move /y C:\farm\bin\crun.exe C:\farm\bin\crun.old.exe` then move the new one in.

Caveats to tell the user (do not change these settings yourself):
- **Antivirus**: Defender (or another scanner) scans every file a build writes and slows builds a
  lot; an unsigned new exe that starts detached processes may also be flagged. Suggest an exclusion
  for `C:\farm` only with the user's OK; code signing is the fix for whoever distributes the exe.
- **Sleep**: a sleeping PC stops its runs; the user should set "Sleep: never" on AC power for a host.
- **Windows Update** restarts the machine: the boot task resumes unfinished runs (DIED until then).
  Active hours or a paused update window avoid restarts in the middle of long runs.

Finally write a short `FARM.md` (or a section in the user's project notes) for the user and for
future sessions: hosts, speeds, compilers, paths, quirks. Keep personal data out of public repos.

## Part 2: operating the farm

### Dispatch

```
git commit ...                                   # always first
FH/pc/farm-send [-j JOBS] [-n NICE] [-r REF] HOST LABEL [test args]
FH/pc/farm-send -w [-j JOBS] [-n NICE] HOST LABEL [test args]   # working tree, only if you may not commit
```

- `-w` sends tracked files as they are now plus untracked files that `.gitignore` does not exclude
  (deleted files left out); the run's commit is `<HEAD id>+dirty`.

- LABEL: letters, digits, `_ . -`; unique and meaningful (`fix-crash-1-host1`). Reusing a label
  replaces that run's record.
- JOBS defaults to the host's thread count. NICE 0 (default) = foreground; `-n 10` = background.
- Test args go to ctest (`-L long`, `-R '^parser_'`, `-E slow`) or to `TEST_CMD` as `"$@"`.
- `crun submit` keeps a separate source and build dir per label, so the first build of a new label
  is a full build. For many rounds on one host, reuse one label (e.g. `myproj-host1`): unchanged
  files keep their old time stamps, so the build stays incremental. The log of the previous round
  is replaced, so report its result first.

### Choosing hosts and keeping them busy

- Choose hosts by the bench scores and the measured smoke runs, not by guesses: `single` for short,
  latency-bound checks (a few tests, one slow test), `multi` and `compiles_per_min` for builds and
  long parallel suites.
- Send the run the user waits for to the fastest free host (measured in 1.7, not guessed). Send
  the same commit to the other hosts too when a portability check is useful: it costs nothing
  while they are idle.
- Never start a second foreground run on a host; crun refuses (`REFUSED`). Use another host, or
  queue it: `FH/pc/farm-crun HOST queue AFTER LABEL SRC BUILD JOBS 0 [args]` (SRC/BUILD of an
  existing `submit` are `~/farm/work/LABEL/src` and `.../build`).
- Idle hosts are wasted: if the user has background work (sweeps, long suites, fuzzing), keep it
  running at NICE 10+; a foreground run preempts it and it resumes by itself.
- **Do not let filler work steal cores from a critical run.** Background work is niced, but nice
  does not protect a run from hyperthread siblings or memory bandwidth contention. While a
  foreground run's timing matters (benchmarks, tests with timeouts), keep background JOBS to the
  free physical cores, or stop the filler.
- Long tests on a loaded host can hit their own timeouts. Split very long tests into parts that
  fit the timeout with room to spare, and give expensive tests a ctest COST so they start first.

### Status

```
FH/pc/farm-free                  # hosts with no live foreground run (exit 1 if none)
FH/pc/farm-free -a               # every host: its live foreground run, free or unreachable
FH/pc/farm-status                # every run on every host: label and state
FH/pc/farm-status -j host1       # crun json: load, memory, temperature, runs with progress
FH/pc/farm-crun host1 status L   # status file, state, last 25 log lines
FH/pc/farm-crun host1 wait L     # blocks up to 9 minutes; returns early on DONE or DIED
```

Poll with `wait` in a loop (each call ends within 9 minutes, so it fits agent tool timeouts);
between polls do other work rather than sleeping. Run states:

| State | Meaning | Action |
|---|---|---|
| RUNNING | live | wait |
| QUEUED | waits for another run (`crun queue`) | wait |
| PREEMPTED | background run stopped by a foreground start | none: resumes when that run ends |
| DONE PASSED | all tests have a passing result | report |
| DONE FAILED | some tests failed or got no result | read the failures, report |
| DONE FAILED-BUILD | the build failed; its last 40 lines are in the status file | fix, or report as a portability defect if only this host fails |
| DONE STOPPED | stopped on purpose | none |
| DIED | not running and not finished (crash, kill, reboot without the boot hook) | `farm-crun HOST resume L` |

### Reading failures

- `farm-crun HOST status L 200` shows the end of the log; with ctest, failed tests are the
  `***Failed`, `***Timeout` or `***Exception` lines, and `--output-on-failure` puts each failing
  test's output in the log. `farm-status -j HOST` lists the failed test names.
- `farm-fetch HOST L` copies the status, test log and build log to `farm-results/HOST/L/` on the
  PC for a closer look.
- A failure on one host only: compare compilers, C library and CPU before suspecting the change.
  Timeouts on a loaded host are not code failures: check `load` in `crun json`.
- Reproduce a failure deterministically before fixing it: same commit, same test, same seed.

### Stop and resume

- `farm-crun HOST stop L`: kills the run; it is DONE STOPPED and is **not** resumed (not even at
  boot). Start it again with a new `farm-send` (or `crun start` with the same dirs).
- `farm-crun HOST resume L`: continues a DIED or PREEMPTED run. With ctest only the tests without a
  result run again (the build is redone, which is a no-op if nothing changed). With a `TEST_CMD`
  the whole command runs again.
- After a reboot, the boot hook resumes foreground runs first, then background runs.

### Sweeps

`host/sweep.sh` runs a command over many seeds (`{seed}` in the command), N at a time, one result
file per seed, and skips seeds that already have a result, so running it again resumes it.
Copy `sweep.sh` and `sweep_report.sh` to the host next to crun. Start it (on the host, one of the
setup-style ssh uses) as a background crun run, so it gets preemption, DIED detection and boot
resume for free:

```
CRUN_BUILD_CMD=true CRUN_TEST_CMD='~/farm/bin/sweep.sh -j 6 -n 10 ~/farm/sweeps/fuzz1 1..20000 "~/farm/work/fz/build/fuzzer --seed {seed}"' \
  ~/farm/bin/crun start sweep-fuzz1 ~/farm/work/fz/src ~/farm/work/fz/build 6 10
~/farm/bin/sweep_report.sh ~/farm/sweeps/fuzz1 'FAIL|ASSERT'
```

Use deterministic seeds (the seed fully determines the input), so any failure can be rerun alone.

### Keeping the user informed with the monitor

If `pc_status_file` is set, write it as you work: a JSON array of
`{"job", "state", "detail", "updated"}` (free text; `updated` in ISO 8601 UTC), one entry per job
you are tracking. Write it atomically (write a temp file, then rename). States containing "run",
"done"/"pass"/"ok", or "fail"/"error" are colored. Keep it short and current; remove finished
entries after a while.

## Lessons learned

- Different compilers and C libraries catch real bugs: format truncation warnings on an older GCC,
  dangling-reference warnings on a newer one, musl vs glibc differences, `long double` being 64 bits
  on ARM64 and MSVC instead of x87 80 bits. Build every important commit on every host.
- Make tests deterministic (fixed seeds, no wall-clock dependence) so a farm failure reproduces on
  the PC.
- Give the hosts the same test data as the PC (same files, same versions), or tests fail for
  reasons that are not bugs. Commit test data or copy it to every host deliberately.
- Base every time estimate on measured durations from earlier runs, not on guesses.
- A run without a commit id is worthless as evidence. Commit, then dispatch.
- Replace `crun` on a host only via `crun.new` + `mv` while runs are live.
- Hyperthread siblings are not free cores: filler work on them slows a critical run down.
- Split long tests so each fits its timeout on the slowest, busiest host.
