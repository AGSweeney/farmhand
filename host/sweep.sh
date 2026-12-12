#!/bin/sh
# sweep.sh [-j JOBS] [-n NICE] OUTDIR SEEDS COMMAND
#   Runs COMMAND (one string, run with sh -c) once per seed, {seed} replaced by the seed, JOBS at a
#   time (default: the number of CPU threads) at nice NICE (default 10, a background job).
#   SEEDS: A..B (a range of integers) or a file with one seed per line (letters, digits, _ . -).
#   One result file per job: OUTDIR/seed-SEED.txt, the job's output with "exit N" as the last line,
#   written to .tmp first. A seed with a result file is never run again: run the same command again
#   to resume after a stop, a crash or a reboot. Progress: OUTDIR/sweep.log; summary: sweep_report.sh.
#   Example: sweep.sh -j 8 out/fuzz 1..5000 './build/fuzz_tool --seed {seed} --iterations 200'
J=; N=10
while [ $# -gt 0 ]; do
    case $1 in -j) J=$2; shift 2 ;; -n) N=$2; shift 2 ;; *) break ;; esac
done
[ $# -eq 3 ] || { sed -n '2,10p' "$0"; exit 2; }
OUT=$1; SEEDS=$2; CMD=$3
[ -n "$J" ] || J=$(getconf _NPROCESSORS_ONLN 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 2)
mkdir -p "$OUT" || exit 2
OUT=$(cd "$OUT" && pwd)
case $SEEDS in
*..*) a=${SEEDS%%..*}; b=${SEEDS##*..}
      awk -v a="$a" -v b="$b" 'BEGIN { for (i = a; i <= b; i++) print i }' > "$OUT/seeds.txt" ;;
*) [ -r "$SEEDS" ] || { echo "no seed file: $SEEDS"; exit 2; }
   grep -E '^[A-Za-z0-9_.-]+$' "$SEEDS" > "$OUT/seeds.txt" ;;
esac
export OUT N CMD
rm -f "$OUT"/*.tmp
echo "start $(date -u +%Y-%m-%dT%H:%M:%SZ) jobs $J nice $N seeds $(wc -l < "$OUT/seeds.txt" | tr -d ' '): $CMD" >> "$OUT/sweep.log"
xargs -n 1 -P "$J" sh -c '
    f="$OUT/seed-$1.txt"; [ -f "$f" ] && exit 0
    c=$(printf "%s" "$CMD" | sed "s/{seed}/$1/g")
    nice -n "$N" sh -c "$c" > "$f.tmp" 2>&1; echo "exit $?" >> "$f.tmp"; mv "$f.tmp" "$f"' sh < "$OUT/seeds.txt"
echo "done $(date -u +%Y-%m-%dT%H:%M:%SZ)" >> "$OUT/sweep.log"
