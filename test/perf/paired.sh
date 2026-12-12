#!/bin/sh
# paired.sh <bench A> <bench B> [rounds]
#
# Two peglib_bench executables run alternately, `rounds` times each (7 by
# default), on an otherwise idle machine: whatever drifts meanwhile (thermal
# state, background load) then hits both alike. Per workload it prints the
# median ns/parse of each, B against A, and the nodes one parse allocates in
# each. The two builds should differ in one thing: the commit, or one flag.
#
# On most machines a difference under about 5% is noise. A difference that
# matters is one that is still there in a second run.
#
#   sh test/perf/paired.sh build-old/test/peglib_bench build-new/test/peglib_bench

if [ $# -lt 2 ] || [ $# -gt 3 ]; then
    echo "usage: $0 <bench A> <bench B> [rounds]" >&2
    exit 2
fi
rounds=${3:-7}

tmp=$(mktemp -d) || exit 1
trap 'rm -rf "$tmp"' EXIT

"$1" --quick > /dev/null 2>&1 && "$2" --quick > /dev/null 2>&1 || {
    echo "a benchmark did not run: check the two paths" >&2
    exit 1
}

i=0
while [ "$i" -lt "$rounds" ]; do
    "$1" 2>&1 | tail -n +3 | tr -d '\r' >> "$tmp/a.txt"
    "$2" 2>&1 | tail -n +3 | tr -d '\r' >> "$tmp/b.txt"
    i=$((i + 1))
done

# Median of the numbers on stdin.
median() {
    sort -n | awk '{ v[NR] = $1 } END { print (NR % 2) ? v[(NR + 1) / 2] : int((v[NR / 2] + v[NR / 2 + 1]) / 2) }'
}
# ns/parse of every run of a workload: the 4th column from the end.
ns_of() {
    awk -v w="$1" 'index($0, w) { print $(NF - 3) }' "$2"
}
# The nodes of a workload's first run: the 2nd column from the end.
nodes_of() {
    awk -v w="$1" 'index($0, w) { print $(NF - 1); exit }' "$2"
}

# A failed parse would lower the number silently: say so instead.
for side in a b; do
    if [ "$(awk '$NF != 1' "$tmp/$side.txt" | wc -l)" -gt 0 ]; then
        if [ "$side" = a ]; then
            echo "a parse failed in A ($1): its numbers mean nothing" >&2
        else
            echo "a parse failed in B ($2): its numbers mean nothing" >&2
        fi
    fi
done

echo "A: $1"
echo "B: $2"
echo "median of $rounds runs each, alternated; ns/parse"
printf '%-22s %13s %13s %8s   %8s %8s\n' workload A B "B/A" "nodes A" "nodes B"
for w in "json wide array" "json deep nest" "arith dense" "expr left-recursive" "lua chunk" \
         "json end failure" "arith reused entry" "LR reused entry" "diag positional text"; do
    a=$(ns_of "$w" "$tmp/a.txt" | median)
    b=$(ns_of "$w" "$tmp/b.txt" | median)
    if [ -z "$a" ] || [ -z "$b" ]; then
        echo "no runs of '$w' in one of the two"
        continue
    fi
    na=$(nodes_of "$w" "$tmp/a.txt")
    nb=$(nodes_of "$w" "$tmp/b.txt")
    awk -v w="$w" -v a="$a" -v b="$b" -v na="$na" -v nb="$nb" 'BEGIN {
        printf "%-22s %13d %13d %7.1f%%   %8s %8s\n", w, a, b, (b - a) * 100 / a, na, nb
    }'
done
