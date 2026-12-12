# farmhand

Turn spare Linux and macOS machines into a small build-and-test farm that a coding agent (Claude
Code, or any other) can drive from your PC, and that you can watch with a small desktop monitor.

No server, no daemon, no database: a POSIX shell script on each host (`crun`), a few shell helpers
on the PC that talk to it over ssh, and a read-only Qt monitor.

```
 PC (Windows Git Bash, Linux, macOS)                    hosts (Linux, macOS)
 pc/farm-send  --- git archive of a commit, ssh --->    crun submit  -> build + tests in background
 pc/farm-status / farm-crun / farm-fetch  -- ssh -->    crun list / status / wait / stop / pack
 monitor/FarmMonitor (polls) --------------- ssh -->    crun json
```

## The idea

- **Every run is tied to a commit.** `farm-send` ships the tracked files of a commit (`git
  archive`), never a dirty tree, and the run records the commit id. A result without a commit
  cannot be reproduced. Commit first (a `wip/` branch is fine), then send.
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
  with progress and failures). The monitor shows all hosts in one window with tray notifications.

## Layout

| Path | What |
|---|---|
| `host/crun` | The runner (POSIX sh: busybox ash, dash, bash, macOS sh). `crun` without arguments prints its usage |
| `host/crun.conf.example` | Per-host settings: runs dir, build and test commands, extra CMake flags |
| `host/crun-resume.service`, `host/com.farmhand.crun-resume.plist`, `host/crun.start` | Boot hooks (systemd, launchd, OpenRC) that resume unfinished runs |
| `host/sweep.sh`, `host/sweep_report.sh` | Resumable seed sweeps (`xargs -P`, one result file per seed) and their summary |
| `pc/farm-send`, `farm-status`, `farm-crun`, `farm-fetch` | PC helpers (Git Bash on Windows, Linux, macOS); hosts in `pc/farm-hosts.conf` |
| `monitor/` | FarmMonitor, the Qt 6 desktop monitor ([monitor/README.md](monitor/README.md)) |
| `test/selftest.sh` | Local self-test of crun, sweep and the PC helpers (no remote host needed) |
| `AGENTS.md`, `CLAUDE.md` | Setup and operating instructions for a coding agent |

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

Queue a run behind another: `crun queue AFTER LABEL SRC BUILD JOBS NICE [args]` shows as QUEUED and
starts when AFTER is done.

To hand the farm to a coding agent, point it at [AGENTS.md](AGENTS.md) (Claude Code reads
[CLAUDE.md](CLAUDE.md) by itself when started in this repository).

## Self-test

```
sh test/selftest.sh          # needs cmake/ctest and ninja or make for the ctest part
```

Runs `sh -n` on every script with each shell it finds, then a local smoke test of crun (test
command, build failure, ctest with a failed test, kill-and-resume checkpoints, queue, foreground
refusal and preemption, JSON), sweep.sh and the PC helpers through a fake ssh.

## License

MIT, see [LICENSE](LICENSE).
