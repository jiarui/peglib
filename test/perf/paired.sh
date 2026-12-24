#!/bin/sh
# paired.sh <bench A> <bench B> [rounds] [bench args...]
#
# Two peglib_bench executables run alternately (AB, BA, AB, ...), `rounds` times
# each (8 by default), on an otherwise idle machine. bench args (e.g. --mode
# legacy or --mode json --iterations 20) are passed to every timed run.
#
# Output is read from the bench's TSV by column name; workload rows are taken
# from A's actual output rather than a hard-coded list. Per workload (unique
# `workload` column) it prints median ms of A and B, B/A change %, and nodes.
# `paired.sh` also preflights `--quick` on both binaries and fails if any timed
# row reports ok != 1 or any workload of A is missing from B.
#
# For core-pinned Windows formal runs with self-control and drift calibration,
# use generic_pinned.ps1 next to this file.
#
#   sh test/perf/paired.sh build-old/test/peglib_bench build-new/test/peglib_bench 8 -- --mode legacy

if [ $# -lt 2 ] || [ $# -gt 64 ]; then
    echo "usage: $0 <bench A> <bench B> [rounds] [bench args...]" >&2
    exit 2
fi

a_exe=$1
b_exe=$2
shift 2
rounds=8
case "${1:-}" in
    ''|--*) ;;
    *[!0-9]*) echo "rounds must be a positive integer: $1" >&2; exit 2 ;;
    *) rounds=$1; shift ;;
esac
if [ "${1:-}" = "--" ]; then
    shift
fi

tmp=$(mktemp -d) || exit 1
trap 'rm -rf "$tmp"' EXIT

"$a_exe" --quick "$@" > "$tmp/quick-a.tsv" 2>"$tmp/quick-a.err" &&
    "$b_exe" --quick "$@" > "$tmp/quick-b.tsv" 2>"$tmp/quick-b.err" || {
        echo "a benchmark failed --quick preflight: check the two paths and arguments" >&2
        cat "$tmp/quick-a.err" "$tmp/quick-b.err" >&2
        exit 1
    }

i=0
while [ "$i" -lt "$rounds" ]; do
    if [ $((i % 2)) -eq 0 ]; then
        first=$a_exe; second=$b_exe; fside=a; sside=b
    else
        first=$b_exe; second=$a_exe; fside=b; sside=a
    fi
    "$first" "$@" 2>"$tmp/run-$fside.err" | awk -F '\t' 'NR > 1' >> "$tmp/$fside.txt" || {
        echo "bench run failed ($first)" >&2
        cat "$tmp/run-$fside.err" >&2
        exit 1
    }
    "$second" "$@" 2>"$tmp/run-$sside.err" | awk -F '\t' 'NR > 1' >> "$tmp/$sside.txt" || {
        echo "bench run failed ($second)" >&2
        cat "$tmp/run-$sside.err" >&2
        exit 1
    }
    i=$((i + 1))
done

for side in a b; do
    if [ "$(awk -F '\t' 'NF < 14 || $14 != 1' "$tmp/$side.txt" | wc -l)" -gt 0 ]; then
        echo "a parse failed or row malformed in $side: its numbers mean nothing" >&2
        exit 1
    fi
done

# Verify B has exactly the same set of workload names as A.
missing=$(awk -F '\t' '
    NR == FNR { if (!seen[$2]++) na++ ; next }
    { have[$2] = 1; if (!nb[$2]++) nb_cnt++ }
    END {
        for (w in seen) if (!(w in have)) { print w; bad = 1 }
        if (na != nb_cnt) bad = 1
    }' "$tmp/a.txt" "$tmp/b.txt")
if [ -n "$missing" ]; then
    echo "workload rows differ between A and B:" >&2
    echo "$missing" >&2
    exit 1
fi

echo "A: $a_exe"
echo "B: $b_exe"
echo "median of $rounds alternated (AB/BA) runs each, ms"
printf '%-28s %12s %12s %9s   %10s %10s\n' workload A B "B/A" "nodes A" "nodes B"
awk -F '\t' '!seen[$2]++ { print $2 }' "$tmp/a.txt" |
while IFS= read -r w; do
    a=$(awk -F '\t' -v w="$w" '$2 == w { print $6 }' "$tmp/a.txt" | sort -n |
        awk '{ v[NR] = $1 } END { printf "%.6f", (NR % 2) ? v[(NR + 1) / 2] : (v[NR / 2] + v[NR / 2 + 1]) / 2 }')
    b=$(awk -F '\t' -v w="$w" '$2 == w { print $6 }' "$tmp/b.txt" | sort -n |
        awk '{ v[NR] = $1 } END { printf "%.6f", (NR % 2) ? v[(NR + 1) / 2] : (v[NR / 2] + v[NR / 2 + 1]) / 2 }')
    na=$(awk -F '\t' -v w="$w" '$2 == w { print $8; exit }' "$tmp/a.txt")
    nb=$(awk -F '\t' -v w="$w" '$2 == w { print $8; exit }' "$tmp/b.txt")
    awk -v w="$w" -v a="$a" -v b="$b" -v na="$na" -v nb="$nb" 'BEGIN {
        printf "%-28s %12.3f %12.3f %8.1f%%   %10s %10s\n", w, a, b, (b - a) * 100 / a, na, nb
    }'
done
