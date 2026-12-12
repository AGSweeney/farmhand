#!/bin/sh
# sweep_report.sh OUTDIR [FAIL_REGEX]
#   Summary of a sweep.sh run: seeds, results, still to run, exit codes (count per code), and the
#   seeds with a nonzero exit or (with FAIL_REGEX, an extended regex) output that matches it.
OUT=${1:?usage: sweep_report.sh OUTDIR [FAIL_REGEX]}; RE=${2:-}
total=$(wc -l < "$OUT/seeds.txt" 2>/dev/null | tr -d ' ')
done_=0; bad=
for f in "$OUT"/seed-*.txt; do
    [ -f "$f" ] || continue
    done_=$((done_ + 1))
    e=$(tail -1 "$f")
    s=${f##*/seed-}; s=${s%.txt}
    if [ "$e" != "exit 0" ]; then bad="$bad$s ${e#exit }
"
    elif [ -n "$RE" ] && grep -Eq "$RE" "$f"; then bad="$bad$s matched
"
    fi
done
echo "seeds ${total:-?}, with a result $done_, to run $(( ${total:-0} - done_ ))"
for f in "$OUT"/seed-*.txt; do [ -f "$f" ] && tail -1 "$f"; done | sort | uniq -c | sed 's/^ */  /'
if [ -n "$bad" ]; then
    echo "bad $(printf '%s' "$bad" | grep -c .) (seed, exit code or 'matched'):"
    printf '%s' "$bad" | sed 's/^/  /'
else
    echo "bad 0"
fi
tail -2 "$OUT/sweep.log" 2>/dev/null
