#!/bin/sh
# selftest.sh [SHELL]: syntax check of every script, then a local smoke test of crun, sweep.sh and
# the pc/ helpers in a temporary directory (no remote host: a fake ssh runs the commands locally).
# Needs cmake/ctest for the ctest part (skipped if missing). Uses at most 2 jobs.
# Exit 0 if everything passed.
SH=${1:-sh}
ROOT=$(cd "$(dirname "$0")/.." && pwd)
T=$(mktemp -d 2>/dev/null || echo "${TMPDIR:-/tmp}/farmhand-test.$$")
mkdir -p "$T"
fails=0
ok() { echo "ok   $*"; }
bad() { echo "FAIL $*"; fails=$((fails + 1)); }

echo "== syntax ($T)"
for s in sh dash bash "busybox sh"; do
    command -v ${s%% *} > /dev/null || continue
    for f in "$ROOT"/host/crun "$ROOT"/host/crun.start "$ROOT"/host/*.sh "$ROOT"/pc/farm-* "$ROOT"/test/*.sh; do
        [ -f "$f" ] || continue
        case $f in *.example) continue ;; esac
        $s -n "$f" 2>/dev/null || bad "$s -n $f"
    done
    ok "$s -n on every script"
done

# a private crun install
mkdir -p "$T/bin" "$T/runs"
cp "$ROOT/host/crun" "$T/bin/crun"
printf 'RUNS=%s\nWORK=%s\nQUEUE_POLL_S=1\n' "$T/runs" "$T/work" > "$T/bin/crun.conf"
CRUN="$SH $T/bin/crun"
# waitState LABEL: waits up to 180 s for DONE or DIED, prints the state
waitState() {
    i=0
    while [ $i -lt 180 ]; do
        st=$($CRUN list | awk -v l="$1" '$1 == l { $1 = ""; sub(/^ /, ""); print }')
        case $st in DONE*|DIED) echo "$st"; return ;; esac
        sleep 1; i=$((i + 1))
    done
    echo "TIMEOUT ($st)"
}
jsonOk() {   # validates crun json with python if there is one
    for p in python3 python; do
        if command -v $p > /dev/null && $p -c 'print(1)' > /dev/null 2>&1; then
            $CRUN json | $p -c 'import json,sys; d=json.load(sys.stdin); print(len(d["runs"]), "runs")' && return 0
            return 1
        fi
    done
    $CRUN json | grep -q '^{"schema":2'
}

echo "== crun with a test command"
mkdir -p "$T/gen"
CRUN_BUILD_CMD='echo building $LABEL' CRUN_TEST_CMD='echo args: "$@"; test "$1" = good' $CRUN start gen-pass "$T/gen" "$T/gen/b" 1 0 good > /dev/null
s=$(waitState gen-pass); [ "$s" = "DONE PASSED" ] && ok "test command: $s" || bad "test command: $s"
CRUN_BUILD_CMD=true CRUN_TEST_CMD='exit 3' $CRUN start gen-fail "$T/gen" "$T/gen/b" 1 5 > /dev/null
s=$(waitState gen-fail); [ "$s" = "DONE FAILED" ] && ok "failing test command: $s" || bad "failing test command: $s"
$CRUN json | grep -q '"test command (exit 3)"' && ok "json names the failed test command" || bad "json: no failed test command"
CRUN_BUILD_CMD=false $CRUN start gen-build "$T/gen" "$T/gen/b" 1 5 > /dev/null
s=$(waitState gen-build); [ "$s" = "DONE FAILED-BUILD" ] && ok "build failure: $s" || bad "build failure: $s"

echo "== queue"
CRUN_BUILD_CMD=true CRUN_TEST_CMD='sleep 3' $CRUN start q-first "$T/gen" "$T/gen/b" 1 0 > /dev/null
CRUN_BUILD_CMD=true CRUN_TEST_CMD=true $CRUN queue q-first q-second "$T/gen" "$T/gen/b" 1 0 > /dev/null
s=$($CRUN list | awk '$1 == "q-second" { print $2 }'); [ "$s" = QUEUED ] && ok "queued run shows QUEUED" || bad "queued run shows '$s'"
s=$(waitState q-second); [ "$s" = "DONE PASSED" ] && ok "queued run ran after the first: $s" || bad "queued run: $s"
grep -q '^dequeued after q-first' "$T/runs/q-second.status" && ok "dequeued after q-first" || bad "no dequeue line"

echo "== foreground refusal and preemption"
CRUN_BUILD_CMD=true CRUN_TEST_CMD='sleep 6' $CRUN start bg1 "$T/gen" "$T/gen/b" 1 10 > /dev/null
CRUN_BUILD_CMD=true CRUN_TEST_CMD='sleep 3' $CRUN start fg1 "$T/gen" "$T/gen/b" 1 0 > /dev/null
r=$(CRUN_BUILD_CMD=true CRUN_TEST_CMD=true $CRUN start fg2 "$T/gen" "$T/gen/b" 1 0)
case $r in REFUSED*) ok "second foreground run refused" ;; *) bad "second foreground run: $r" ;; esac
grep -q '^PREEMPTED' "$T/runs/bg1.status" && ok "background run preempted" || bad "background run not preempted"
s=$(waitState bg1); [ "$s" = "DONE PASSED" ] && ok "preempted run resumed and finished: $s" || bad "preempted run: $s"

if command -v cmake > /dev/null && command -v ctest > /dev/null; then
    echo "== crun with ctest (checkpoints)"
    if command -v ninja > /dev/null; then export CMAKE_GENERATOR=Ninja
    elif command -v make > /dev/null; then export CMAKE_GENERATOR="Unix Makefiles"; fi
    P=$T/proj; mkdir -p "$P"
    cat > "$P/CMakeLists.txt" <<'CM'
cmake_minimum_required(VERSION 3.10)
project(smoke NONE)
enable_testing()
add_test(NAME t_first COMMAND ${CMAKE_COMMAND} -E echo first)
add_test(NAME t_slow COMMAND ${CMAKE_COMMAND} -E sleep 8)
add_test(NAME t_fail COMMAND ${CMAKE_COMMAND} -E false)
set_tests_properties(t_slow PROPERTIES DEPENDS t_first)
CM
    $CRUN start ct1 "$P" "$T/proj-build" 1 0 > /dev/null
    s=$(waitState ct1); [ "$s" = "DONE FAILED" ] && ok "ctest run: $s" || bad "ctest run: $s"
    $CRUN json | grep -q '"failed":\["t_fail"\]' && ok "json lists t_fail as failed" || bad "json: t_fail not listed"
    grep -q 'results: 3 of 3, failed 1, no result 0' "$T/runs/ct1.status" && ok "3 results, 1 failed" || bad "result line"

    # crash in the middle (kill the run's process group without a status line), then resume
    $CRUN start ct2 "$P" "$T/proj-build" 1 0 -E t_fail > /dev/null
    i=0; until grep -q 't_first .*Passed' "$T/runs/ct2.log" 2>/dev/null || [ $i -ge 60 ]; do sleep 1; i=$((i + 1)); done
    set -- $(cat "$T/runs/ct2.pid")
    kill -KILL -"$1" 2>/dev/null || kill -KILL "$1"
    sleep 1
    s=$($CRUN list | awk '$1 == "ct2" { print $2 }'); [ "$s" = DIED ] && ok "killed run shows DIED" || bad "killed run shows '$s'"
    $CRUN resume ct2 > /dev/null
    s=$(waitState ct2); [ "$s" = "DONE PASSED" ] && ok "resumed run: $s" || bad "resumed run: $s"
    n=$(grep -c 't_first .*Passed' "$T/runs/ct2.log"); [ "$n" = 1 ] && ok "finished test not rerun on resume" || bad "t_first ran $n times"
    grep -q 'tests 2, with a result 1, to run 1' "$T/runs/ct2.status" && ok "resume ran only the rest" || bad "resume count line"
else
    echo "== ctest part skipped (no cmake/ctest)"
fi

jsonOk > /dev/null && ok "crun json is valid JSON" || bad "crun json is not valid JSON"

echo "== sweep.sh"
$SH "$ROOT/host/sweep.sh" -j 2 -n 5 "$T/sweep" 1..6 'echo seed {seed}; [ {seed} -ne 4 ]' > /dev/null
n=$(ls "$T/sweep"/seed-*.txt | wc -l | tr -d ' '); [ "$n" = 6 ] && ok "6 result files" || bad "$n result files"
$SH "$ROOT/host/sweep.sh" -j 2 "$T/sweep" 1..8 'echo seed {seed}' > /dev/null
grep -q 'seed 4' "$T/sweep/seed-4.txt" && tail -1 "$T/sweep/seed-4.txt" | grep -q 'exit 1' && ok "resume kept seed 4's result" || bad "seed 4 rerun"
r=$($SH "$ROOT/host/sweep_report.sh" "$T/sweep")
echo "$r" | grep -q 'seeds 8, with a result 8, to run 0' && echo "$r" | grep -q '^  4 1$' && ok "sweep_report" || { bad "sweep_report"; echo "$r"; }

echo "== pc helpers (fake ssh: runs the remote command locally)"
cat > "$T/bin/fake-ssh" <<'FS'
#!/bin/sh
while [ $# -gt 1 ]; do case $1 in -o) shift 2 ;; *) shift ;; esac; done
exec sh -c "$1"
FS
chmod +x "$T/bin/fake-ssh"
printf 'local  localhost  %s\n' "$T/bin/crun" > "$T/hosts.conf"
R=$T/repo; mkdir -p "$R"
(
    cd "$R" && git init -q . && git config user.email t@example.invalid && git config user.name t &&
    git config core.autocrlf false &&
    echo 'BUILD_CMD=true' > .crun.conf && echo 'TEST_CMD='\''test -f "$SRC/hello.txt"'\' >> .crun.conf &&
    echo hi > hello.txt &&
    git add . && git commit -qm one
) || bad "test repo"
export FARM_HOSTS="$T/hosts.conf" FARM_SSH="$T/bin/fake-ssh"
(cd "$R" && $SH "$ROOT/pc/farm-send" -j 1 local send1) > /dev/null || bad "farm-send"
s=$(waitState send1); [ "$s" = "DONE PASSED" ] && ok "farm-send run: $s" || bad "farm-send run: $s"
c=$(cd "$R" && git rev-parse HEAD)
grep -q "COMMIT=$c" "$T/runs/send1.meta" && ok "run records the commit" || bad "commit not recorded"
$SH "$ROOT/pc/farm-status" | grep -q 'send1 .*DONE PASSED' && ok "farm-status" || bad "farm-status"
$SH "$ROOT/pc/farm-status" -j | grep -q '"label":"send1"' && ok "farm-status -j" || bad "farm-status -j"
(cd "$T" && $SH "$ROOT/pc/farm-fetch" local send1 > /dev/null) && [ -f "$T/farm-results/local/send1/send1.log" ] &&
    ok "farm-fetch" || bad "farm-fetch"
$SH "$ROOT/pc/farm-crun" local status send1 | grep -q 'state: DONE PASSED' && ok "farm-crun status" || bad "farm-crun status"
touch "$T/marker"; sleep 2
(cd "$R" && echo two > other.txt && git add other.txt && git commit -qm two && $SH "$ROOT/pc/farm-send" -j 1 local send1) > /dev/null || bad "farm-send again"
s=$(waitState send1); [ "$s" = "DONE PASSED" ] && ok "same label sent again: $s" || bad "same label sent again: $s"
[ -f "$T/work/send1/src/other.txt" ] && [ ! "$T/work/send1/src/hello.txt" -nt "$T/marker" ] &&
    ok "unchanged file keeps its old time (incremental build)" || bad "unchanged file got a new time"

# farm-send -w: the working tree (an uncommitted edit and an untracked file) is what runs
(cd "$R" && echo changed > hello.txt && echo new > untracked.txt && $SH "$ROOT/pc/farm-send" -w -j 1 local send2) > /dev/null || bad "farm-send -w"
s=$(waitState send2); [ "$s" = "DONE PASSED" ] && ok "farm-send -w run: $s" || bad "farm-send -w run: $s"
[ "$(cat "$T/work/send2/src/hello.txt" 2>/dev/null)" = changed ] && [ -f "$T/work/send2/src/untracked.txt" ] &&
    ok "farm-send -w sends uncommitted edits and untracked files" || bad "farm-send -w content"
c=$(cd "$R" && git rev-parse HEAD)
grep -q "COMMIT=$c+dirty" "$T/runs/send2.meta" && ok "farm-send -w records the commit as +dirty" || bad "+dirty not recorded"
(cd "$R" && git checkout -q -- hello.txt && rm -f untracked.txt)

# farm-free: free with no live foreground run; not free (exit 1) while one is live
[ "$($SH "$ROOT/pc/farm-free")" = local ] && ok "farm-free lists a free host" || bad "farm-free (idle)"
CRUN_BUILD_CMD=true CRUN_TEST_CMD='sleep 20' $CRUN start free-busy "$T/gen" "$T/gen/fb" 1 0 > /dev/null
out=$($SH "$ROOT/pc/farm-free"); rc=$?
[ -z "$out" ] && [ $rc = 1 ] && ok "farm-free: busy host not listed, exit 1" || bad "farm-free (busy): '$out' rc $rc"
$SH "$ROOT/pc/farm-free" -a | grep -q 'local .*free-busy' && ok "farm-free -a names the live run" || bad "farm-free -a"
$CRUN stop free-busy > /dev/null
printf 'gone  nosuchhost.invalid  /x/crun\n' >> "$T/hosts.conf"
FARM_SSH=ssh $SH "$ROOT/pc/farm-free" -a gone | grep -q 'gone .*unreachable' && ok "farm-free -a: unreachable host" || bad "farm-free unreachable"

echo "== bench"
if command -v "${CC:-cc}" > /dev/null && ! uname | grep -qi 'mingw\|msys\|cygwin'; then
    CRUN_BUILD_CMD=true CRUN_TEST_CMD='sleep 5' $CRUN start bench-busy "$T/gen" "$T/gen/b" 1 10 > /dev/null
    r=$($CRUN bench 2>&1)
    case $r in *REFUSED*) ok "bench refused while a run is live" ;; *) bad "bench while busy: $r" ;; esac
    $CRUN stop bench-busy > /dev/null
    CRUN_BENCH_THREADS=2 $CRUN bench > /dev/null && grep -q '"compiles_per_min":[0-9]' "$T/runs/bench.json" &&
        ok "bench: $(cat "$T/runs/bench.json")" || bad "bench"
    $CRUN json | grep -q '"bench":{"time"' && ok "json carries the bench scores" || bad "json: no bench"
else
    echo "   skipped (no POSIX C compiler)"
fi

echo
if [ $fails -eq 0 ]; then echo "ALL PASSED"; rm -rf "$T"; else echo "$fails FAILED (files kept in $T)"; fi
[ $fails -eq 0 ]
