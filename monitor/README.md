# Farm Monitor

A small Qt 6 desktop app that shows the farm: one card per host (reachable or not, load, memory,
CPU temperature) with its `crun` runs (state, progress, failed tests, elapsed and estimated time
left, commit), a details pane with the status and log tail of a run, and an optional PC section
(worktrees of your repositories and a job table). A tray icon shows the overall state and pops up
a notification when a run finishes, dies or gets a new failed test.

The monitor only reads. It never starts, stops or resumes a run.

## Run it

```
FarmMonitor                     the window and the tray icon
FarmMonitor --once              poll every host and the PC once, print the parsed state, exit
                                (exit code 1 if a non-optional host did not answer)
FarmMonitor --config PATH       another hosts file (default: hosts.json next to the program)
```

Closing or minimizing the window keeps it in the tray; quit from the tray icon's menu. `--once` is
for testing from a console (on Windows, from Git Bash or cmd).

## Build

Qt 6 (Widgets), CMake 3.21+, a C++17 compiler. `build/` and `dist/` are not tracked.

**Windows (Qt online installer, MinGW kit)**, in Git Bash; adjust the Qt version and paths:

```
export PATH="/c/Qt/Tools/mingw1310_64/bin:/c/Qt/Tools/CMake_64/bin:/c/Qt/Tools/Ninja:/c/Qt/6.10.0/mingw_64/bin:$PATH"
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH=C:/Qt/6.10.0/mingw_64
ninja -C build -j2
mkdir -p dist && cp build/FarmMonitor.exe dist/
windeployqt --release --no-translations --no-system-d3d-compiler --no-opengl-sw dist/FarmMonitor.exe
```

`dist/` is then self-contained; start `dist/FarmMonitor.exe`.

**Linux** (Debian/Ubuntu: `sudo apt install qt6-base-dev cmake ninja-build g++`):

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build -j2
./build/FarmMonitor
```

**macOS** (Homebrew: `brew install qt cmake ninja`):

```
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_PREFIX_PATH="$(brew --prefix qt)"
cmake --build build -j2
./build/FarmMonitor
```

## How it gets the data

Every host is polled in parallel at the interval set in the toolbar (15 s to 10 min, saved to
`hosts.json`) and on **Refresh** (F5). Each poll is one ssh call with `-o BatchMode=yes -o
ConnectTimeout=5` and a hard timeout per host (`timeout_s`), after which ssh is killed, so a dead
host never blocks the window. A failed poll keeps the last good data on screen and shows the error.
On Windows the ssh and git calls are started without a console window.

The remote command for a `crun` host is `crun json` (see `host/crun`). It must run as the user that
owns the runs: crun's liveness check (`kill -0`) fails for other users' processes, so live runs
would show as DIED. Use a wrapper such as `su builder -s /bin/sh -c '~/farm/bin/crun json'` if
the ssh login is another user. A host of kind `basic` (no crun, e.g. a Mac you only want to watch)
gets `uname -n; date -u +%s; sysctl -n hw.ncpu hw.memsize vm.loadavg kern.boottime; vm_stat`:
load, uptime and memory only.

## The configuration: `hosts.json`

Written with example entries next to the program on the first start; edit it and restart.

```json
{
    "interval_s": 60,
    "ssh_exe": "",
    "recent_hours": 24,
    "pc_min_clock_ghz": 0,
    "pc_repos": ["C:/src/myproject"],
    "pc_status_file": "C:/src/farm-status/pc-status.json",
    "hosts": [
        { "name": "host1", "ssh": ["builder@192.0.2.10"], "command": "~/farm/bin/crun json", "kind": "crun" },
        { "name": "host2", "ssh": ["host2", "-p", "2222"], "command": "su builder -s /bin/sh -c '~/farm/bin/crun json'" },
        { "name": "winhost", "ssh": ["builder@192.0.2.13"], "command": "C:/farm/bin/crun.exe json" },
        { "name": "spare", "ssh": ["192.0.2.12"], "kind": "basic", "optional": true, "timeout_s": 20 }
    ]
}
```

| Key | Meaning |
|---|---|
| `interval_s` | Poll interval, 15 to 600 s (also set from the toolbar) |
| `ssh_exe` | ssh program; empty = Windows OpenSSH, else Git's ssh, else `ssh` on the PATH |
| `recent_hours` | Finished runs that ended longer ago are hidden unless **All runs** is ticked |
| `pc_min_clock_ghz` | Optional. If above 0, the PC's effective clock shows red below it (for a rule such as "keep the turbo clock above 3.5 GHz while the farm uses this PC") |
| `pc_repos` | Git repositories whose worktrees (branch, HEAD, changed files) the PC section lists; empty = none |
| `pc_status_file` | Optional job table (below); empty = none. The PC section is hidden if both are empty |
| `hosts[].name` | Card title |
| `hosts[].ssh` | ssh arguments before the remote command: an alias from `~/.ssh/config` or `user@address`, plus options |
| `hosts[].command` | Remote command that prints `crun json` (kind `crun`; default `~/farm/bin/crun json`) |
| `hosts[].kind` | `crun` (default) or `basic` |
| `hosts[].os` | Optional: `windows` for a Windows host (`crun.exe`): the log tail and Purge then run `crun.exe tail` / `crun.exe archive` instead of a POSIX shell command. Default: a `command` that names an `.exe` is a Windows host |
| `hosts[].optional` | A failure is grey, not UNREACHABLE, and does not turn the tray icon red |
| `hosts[].timeout_s` | The ssh process is killed after this many seconds (5 to 300, default 30) |

## `pc-status.json`: the job table

A file that you, a script or a coding agent writes to tell the human what is going on (it is
re-read at every poll). A JSON array, or an object with a `jobs` array, of objects with four
free-text fields:

```json
[
  {"job": "fix-123 verify", "state": "running", "detail": "farm run fix-123 on host1", "updated": "2026-01-01T12:00:00Z"},
  {"job": "fuzz sweep", "state": "done", "detail": "5000 seeds, 0 failures", "updated": "2026-01-01T10:30:00Z"}
]
```

A state containing "fail" or "error" is red, "run" or "busy" blue, "pass", "done" or "ok" green.
See `pc-status.example.json`.

## What the window shows

- **Host card**: reachable (green), UNREACHABLE (red) or not answering (grey, optional host); the
  `crun bench` scores in the header line, if the host has been benched; load
  (1-minute load against the thread count, with the 5- and 15-minute averages); memory used
  (total minus available); CPU temperature (amber at 70 C, red at 85 C).
- **Runs**, newest first (the newest 20 on the host): label; state (RUNNING blue, DONE PASSED
  green, DONE FAILED / FAILED-BUILD red, QUEUED and PREEMPTED amber, DONE STOPPED and DIED grey);
  tests with a result against the total; failed tests; elapsed; estimated time left (a rough
  figure: time per finished test times the tests left); commit (or source dir); test args.
- **Details**: click a run. **Show log tail** fetches the status file and the last 200 log lines.
  The **Details** toolbar button (F9) hides or shows the pane; it can also be dragged shut. The choice is kept.
  The log stays hidden until **Show log tail**; the button then reads **Hide log**, and a handle between
  the details and the log shares the height. A click away from the runs clears the selection.
- **Busy outside any run**: `crun json` lists busy processes that belong to no run (`untracked`, for
  example an agent compiling over ssh outside crun); the host card shows them in amber.
- **Purge...**: archives finished runs on every host, either those that finished more than `recent_hours`
  ago or all finished runs. The run files move to `RUNS/archive/` on the host; nothing is deleted and
  running or queued runs are never touched. Move the files back to restore a run.
- **PC resources** (Windows): the PC card shows CPU use (and about how many threads are busy), the
  effective clock as Task Manager computes it, free memory, the ACPI thermal-zone temperature (not the
  core sensor: Windows exposes core temperatures only through a kernel driver) and uptime, every 2 s.
- **Tray icon**: red if a non-optional host does not answer, amber if a running run has failed
  tests, blue while runs are running, green when idle. The first poll after a start only records
  the state, so restarting the monitor does not repeat old notifications.
