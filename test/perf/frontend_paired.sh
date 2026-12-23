#!/bin/sh
# frontend_paired.sh <bench A> <bench B> [rounds]
# Alternates complete runs in AB/BA order, compares fingerprints and reports medians.
# FRONTEND_BENCH_ARGS supplies the same whitespace-separated options to both.
# FRONTEND_BENCH_ARGS_A/B append options to one side, such as B's --capture.
# Every row names its executor and diagnostic policy in `mode`. The semantic
# fingerprint must agree whatever the two modes are. The diagnostic fingerprint
# must agree when both sides run the same diagnostic policy; when they do not,
# an error workload must still produce an error on either side.
# FRONTEND_BENCH_REFERENCE=1 compares different output kinds (for example AST
# versus official Lua bytecode): each side's fingerprints must be stable, but
# the two are not compared. When FRONTEND_BENCH_REFERENCE=1 rows pair by
# workload even if stage names differ (e.g. frontend-ast vs official-full).
# Legacy stage names parse/full are canonicalized to parse-ast/frontend-ast so
# an old baseline binary can still be paired with a new one.
# Example: FRONTEND_BENCH_ARGS="--suite micro --per-file" sh test/perf/frontend_paired.sh A B
set -f
reference=${FRONTEND_BENCH_REFERENCE:-0}
bench_args=${FRONTEND_BENCH_ARGS:-}
args_a="$bench_args ${FRONTEND_BENCH_ARGS_A:-}"
args_b="$bench_args ${FRONTEND_BENCH_ARGS_B:-}"

if [ $# -lt 2 ] || [ $# -gt 3 ]; then
    echo "usage: $0 <bench A> <bench B> [rounds]" >&2
    exit 2
fi
bench_a=$1
bench_b=$2
rounds=${3:-7}
case $rounds in
    ''|*[!0-9]*|0) echo "rounds must be a positive integer" >&2; exit 2 ;;
esac

tmp=$(mktemp -d) || exit 1
trap 'rm -rf "$tmp"' EXIT

if ! "$1" $args_a --quick >"$tmp/smoke-a" 2>&1; then
    cat "$tmp/smoke-a" >&2
    exit 1
fi
if ! "$2" $args_b --quick >"$tmp/smoke-b" 2>&1; then
    cat "$tmp/smoke-b" >&2
    exit 1
fi

run_a()
{
    if ! "$bench_a" $args_a >>"$tmp/a" 2>"$tmp/error-a"; then
        cat "$tmp/error-a" >&2
        exit 1
    fi
}

run_b()
{
    if ! "$bench_b" $args_b >>"$tmp/b" 2>"$tmp/error-b"; then
        cat "$tmp/error-b" >&2
        exit 1
    fi
}

i=0
while [ "$i" -lt "$rounds" ]; do
    if [ $((i % 2)) -eq 0 ]; then
        run_a
        run_b
    else
        run_b
        run_a
    fi
    i=$((i + 1))
done

awk -F '\t' -v afile="$tmp/a" -v bfile="$tmp/b" -v rounds="$rounds" -v a="$1" -v b="$2" -v reference="$reference" '
function median(side, key,    n, i, j, value) {
    n = samples[side, key]
    for (i = 1; i <= n; ++i) {
        value = elapsed[side, key, i]
        j = i - 1
        while (j > 0 && sorted[j] > value) {
            sorted[j + 1] = sorted[j]
            --j
        }
        sorted[j + 1] = value
    }
    return (n % 2) ? sorted[(n + 1) / 2] : (sorted[n / 2] + sorted[n / 2 + 1]) / 2
}
function canon_stage(s) {
    if (s == "parse") return "parse-ast"
    if (s == "full") return "frontend-ast"
    return s
}
$1 == "suite" { next }
NF != 15 {
    print FILENAME ": expected 15 tab-separated fields, got " NF > "/dev/stderr"
    bad = 1
    next
}
{
    side = (FILENAME == afile) ? "A" : "B"
    stage = canon_stage($2)
    key = (reference ? "" : stage) SUBSEP $3
    if (!(key in seen)) {
        seen[key] = 1
        order[++keys] = key
    }
    sample = ++samples[side, key]
    elapsed[side, key, sample] = $7 + 0
    if (sample == 1) {
        stages[side, key] = stage
        semantic[side, key] = $12
        diagnostic[side, key] = $13
        mode[side, key] = $14
        if (!((side, $14) in seen_mode)) {
            seen_mode[side, $14] = 1
            mode_list[side] = mode_list[side] (mode_list[side] == "" ? "" : ", ") $14
        }
        nodes[side, key] = $10
        memo[side, key] = $11
        metadata[side, key] = $4 FS $5 FS $6 FS (reference ? "" : $9)
    } else {
        if (semantic[side, key] != $12) {
            print side ": semantic fingerprint changed between rounds for " stage "/" $3 > "/dev/stderr"
            bad = 1
        }
        if (diagnostic[side, key] != $13) {
            print side ": diagnostic fingerprint changed between rounds for " stage "/" $3 > "/dev/stderr"
            bad = 1
        }
        if (mode[side, key] != $14) {
            print side ": mode changed between rounds for " stage "/" $3 > "/dev/stderr"
            bad = 1
        }
        if (nodes[side, key] != $10 || memo[side, key] != $11) {
            print side ": node/memo count changed between rounds for " stage "/" $3 > "/dev/stderr"
            bad = 1
        }
        if (metadata[side, key] != ($4 FS $5 FS $6 FS (reference ? "" : $9))) {
            print side ": input metadata changed between rounds for " stage "/" $3 > "/dev/stderr"
            bad = 1
        }
    }
    if ($15 != 1) {
        print side ": output check failed for " stage "/" $3 > "/dev/stderr"
        bad = 1
    }
}
END {
    if (bad) exit 1
    for (i = 1; i <= keys; ++i) {
        key = order[i]
        if (samples["A", key] != rounds || samples["B", key] != rounds) {
            print "missing or duplicate workload: " key > "/dev/stderr"
            bad = 1
            continue
        }
        if (metadata["A", key] != metadata["B", key]) {
            print "A/B input metadata mismatch: " key > "/dev/stderr"
            bad = 1
        }
        if (!reference && semantic["A", key] != semantic["B", key]) {
            print "A/B semantic fingerprint mismatch: " key > "/dev/stderr"
            bad = 1
        }
        split(mode["A", key], modes_a, "/")
        split(mode["B", key], modes_b, "/")
        has_a = (diagnostic["A", key] != "-")
        has_b = (diagnostic["B", key] != "-")
        if (has_a != has_b) {
            print "A/B diagnostic presence mismatch: " key > "/dev/stderr"
            bad = 1
        } else if (!reference && has_a && modes_a[2] == modes_b[2] &&
                   diagnostic["A", key] != diagnostic["B", key]) {
            print "A/B diagnostic fingerprint mismatch: " key > "/dev/stderr"
            bad = 1
        }
    }
    if (bad) exit 1
    print "A: " a
    print "B: " b
    print "modes A: " mode_list["A"] "; B: " mode_list["B"]
    print "median of " rounds " AB/BA-balanced runs; ms per file or summed per-file means for a suite"
    printf "%-24s %-18s %12s %12s %9s %12s %12s %12s %12s\n", \
        "stage", "workload", "A_ms", "B_ms", "change", "nodes_A", "nodes_B", "memo_A", "memo_B"
    for (i = 1; i <= keys; ++i) {
        key = order[i]
        split(key, parts, SUBSEP)
        ma = median("A", key)
        mb = median("B", key)
        st = stages["A", key]
        if (reference && stages["B", key] != st) st = st " / " stages["B", key]
        printf "%-24s %-18s %12.3f %12.3f %+8.1f%% %12s %12s %12s %12s\n", \
            st, parts[2], ma, mb, (mb - ma) * 100 / ma, \
            nodes["A", key], nodes["B", key], memo["A", key], memo["B", key]
    }
    if (reference) {
        print "Input metadata agrees and each engine output fingerprint is stable in all " keys " workloads; output kinds differ."
    } else {
        print "Semantic fingerprints and input metadata agree in all " keys " workloads; diagnostic fingerprints agree wherever both sides run one diagnostic policy."
    }
}
' "$tmp/a" "$tmp/b"
