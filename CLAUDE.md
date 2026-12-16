# CLAUDE.md

Instructions for Claude Code in this repository. The full procedure is in [AGENTS.md](AGENTS.md):
read it before setting up or operating the farm. The essentials:

- **Setup** (AGENTS.md part 1): ask the user for the hosts and ssh access; never scan the network.
  Measure each host (threads, RAM, disk, compiler, C library), set up key-based ssh, install
  `host/crun` (+ `crun.conf`, + a boot hook) on each, register the hosts in `pc/farm-hosts.conf`
  and the monitor's `hosts.json`, smoke-run on every host, build the monitor.
- **Commit before you dispatch.** `pc/farm-send HOST LABEL` sends a commit. Only when you may not
  commit yet, `pc/farm-send -w` sends the working tree (recorded as `<commit>+dirty`).
  Report results with the commit id.
- **Use the tools**, not ad-hoc ssh: `pc/farm-send`, `pc/farm-free [-a]`, `pc/farm-status [-j]`, `pc/farm-crun HOST
  status|wait|stop|resume|queue ...`, `pc/farm-fetch`.
- **Rank hosts with `crun bench`** (once per idle host at setup, never while it runs work); choose
  by those scores: 1-core for short checks, all-core / compiles per minute for builds and suites.
- **One foreground run (NICE 0) per host.** Everything not waited for is background (`-n 10`).
  Keep idle hosts busy with background work if the user has any.
- **Waiting:** `pc/farm-crun HOST wait LABEL` returns within 9 minutes; loop on it, or run it in
  the background and do other work meanwhile. DIED means `resume`; DONE STOPPED is never resumed.
- **PC core budget:** ask the user how many cores you may use on their PC (default 2 to 4) and keep
  local builds within it. Long tests go to the farm.
- **Keep the user informed:** what runs where, the expected finish time, results as they come in.
  If the monitor's `pc_status_file` is set, keep it current (write a temp file, then rename).
- **Updating crun on a host with live runs:** copy to `crun.new`, then `mv` over `crun`.
- **Windows hosts** (`crun.exe`): AGENTS.md 1.9. In `farm-hosts.conf` the crun path ends in `.exe`.
- **Before committing changes to this repository:** `sh test/selftest.sh` must print ALL PASSED;
  after changes to `host/win/` or `pc/`, on Windows also `test/selftest-win.ps1`.
