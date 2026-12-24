# Pinned comparison of generic peglib_bench runs on Windows.
#
# A/B commit comparison (both --mode and --executor args identical on both sides):
#   powershell -File test/perf/generic_pinned.ps1 -Base build-old/test/Release `
#       -New build-new/test/Release -Out build-review/generic-ab
#
# Capture-none vs direct comparison inside peglib_bench_none.exe:
#   powershell -File test/perf/generic_pinned.ps1 -New build-perf-msvc/test/Release `
#       -Kind direct -Policy none -Modes json,ast,memo -Out build-review/direct-ab
#
# Tree vs capture comparison inside -New (interleaved AB/BA processes):
#   powershell -File test/perf/generic_pinned.ps1 -New build-perf-msvc/test/Release `
#       -Kind executors -Modes json,ast,lr,memo -Out build-review/generic-exec
#
# Formal default: 8 AB/BA rounds of 20 timed iterations (--iterations 20) per row,
# core-pinned at High priority, self-control(s) and bracketing calibrations with
# drift remeasure above -Settle (5%). -Quick runs 1 round of 1 iteration with no
# settle loop (numbers are smoke-only, not performance data).
param(
    [string]$Base = "",
    [Parameter(Mandatory = $true)][string]$New,
    [Parameter(Mandatory = $true)][string]$Out,
    [string]$Kind = "",
    [ValidateSet("full", "single", "none", "both")][string]$Policy = "both",
    [string]$Modes = "",
    [int]$Rounds = 8,
    [int]$Iterations = 20,
    [int]$Processor = 0,
    [double]$Settle = 0.05,
    [int]$SettleChecks = 30,
    [switch]$Quick,
    [switch]$NoWait
)

$ErrorActionPreference = "Stop"
$inv = [System.Globalization.CultureInfo]::InvariantCulture
$New = (Resolve-Path $New).Path
if ($Base -ne "") { $Base = (Resolve-Path $Base).Path }
if ($Kind -eq "") {
    if ($Base -ne "") { $Kind = "ab" } else { $Kind = "executors" }
}
if ($Kind -ne "ab" -and $Kind -ne "executors" -and $Kind -ne "direct") { throw "-Kind must be ab, executors or direct" }
if ($Kind -eq "ab" -and $Base -eq "") { throw "-Base is required for Kind=ab" }
if ($Modes -eq "") {
    if ($Kind -eq "ab") { $Modes = "all" } else { $Modes = "json,ast,lr,memo" }
}
if ($Iterations -lt 0) { throw "-Iterations must be >= 0 (0 keeps each row's built-in inner count)" }
if ($Quick) {
    $Rounds = 1
    $Iterations = 1
}
if (-not (Test-Path $Out)) { New-Item -ItemType Directory -Path $Out | Out-Null }
$Out = (Resolve-Path $Out).Path

$keepAwake = $null
try {
    Add-Type -ErrorAction Stop -Namespace PegGenericPinned -Name ExecutionState -MemberDefinition @'
[System.Runtime.InteropServices.DllImport("kernel32.dll")]
public static extern uint SetThreadExecutionState(uint esFlags);
'@
    $keepAwake = [PegGenericPinned.ExecutionState]
} catch {
    Write-Warning "could not ask the system to stay on: $_"
}
if ($keepAwake) {
    $null = $keepAwake::SetThreadExecutionState([uint32]2147483651)
}

$log = Join-Path $Out "run.log"
if (Test-Path $log) { Remove-Item $log }

function Note([string]$text) {
    $line = "{0} {1}" -f (Get-Date -Format HH:mm:ss), $text
    Write-Host $line
    Add-Content -Path $log -Value $line
}

function Format-Ms([double]$value) {
    return $value.ToString("F3", $inv)
}

function Get-Median([double[]]$values) {
    $sorted = @($values | Sort-Object)
    $count = $sorted.Count
    $middle = [int][math]::Floor($count / 2)
    if ($count % 2 -eq 1) { return $sorted[$middle] }
    return ($sorted[$middle - 1] + $sorted[$middle]) / 2
}

function Invoke-Pinned([string]$exe, [string[]]$benchArguments, [string]$file) {
    if (Test-Path $file) { Remove-Item $file }
    $process = Start-Process -FilePath $exe -ArgumentList ($benchArguments -join " ") -NoNewWindow `
        -PassThru -RedirectStandardOutput $file -RedirectStandardError "$file.err"
    $null = $process.Handle
    try {
        $process.ProcessorAffinity = [IntPtr](1 -shl $Processor)
        $process.PriorityClass = [System.Diagnostics.ProcessPriorityClass]::High
    } catch {
        Write-Warning "could not pin $(Split-Path -Leaf $exe): $_"
    }
    $process.WaitForExit()
    if ($process.ExitCode -ne 0) {
        if (Test-Path "$file.err") { Get-Content "$file.err" | ForEach-Object { Write-Host $_ } }
        throw "$(Split-Path -Leaf $exe) $($benchArguments -join ' ') failed with exit code $($process.ExitCode)"
    }
    return @(Import-Csv -Path $file -Delimiter "`t")
}

$busy = @(Get-Process -Name "peglib_bench", "peglib_bench_single", "yueshi_frontend_*", "yueshi_official_bench" -ErrorAction SilentlyContinue)
if ($busy.Count -ne 0) { throw "another benchmark process is running: $($busy.Id -join ', ')" }
$processorName = (Get-CimInstance Win32_Processor | Select-Object -First 1).Name

function Get-BenchExe([string]$dir, [string]$policyName) {
    $name = "peglib_bench.exe"
    if ($policyName -eq "single") { $name = "peglib_bench_single.exe" }
    if ($policyName -eq "none") { $name = "peglib_bench_none.exe" }
    $exe = Join-Path $dir $name
    if (-not (Test-Path $exe)) { throw "missing: $exe" }
    return $exe
}

function Get-IterArgs {
    if ($Iterations -eq 0 -or $Quick) {
        if ($Quick) { return @("--iterations", "1") }
        return @()
    }
    return @("--iterations", "$Iterations")
}

$script:calibrations = @()
$calibrateExe = Get-BenchExe $New "full"
$script:calibrateArgs = @("--mode", $Modes) + (Get-IterArgs)
if ($Kind -eq "direct") { $script:calibrateArgs += @("--executor", "capture") }
if ($Policy -eq "single") { $calibrateExe = Get-BenchExe $New "single" }

function Invoke-Calibration([string]$label) {
    $rows = Invoke-Pinned $script:calibrateExe $script:calibrateArgs (Join-Path $Out "calibration.tsv")
    $total = 0.0
    foreach ($row in $rows) {
        if ($row.ok -ne "1") { throw "calibration output check failed: $($row.workload)" }
        $total += [double]$row.ms
    }
    $when = Get-Date -Format HH:mm:ss
    Note ("calibration, {0}: total row ms {1}" -f $label, (Format-Ms $total))
    $script:calibrations += [pscustomobject]@{ when = $when; label = $label; total = $total }
    return $total
}

function Wait-Settled([string]$label) {
    if ($Quick) { return }
    if ($NoWait) {
        $null = Invoke-Calibration "before $label"
        return
    }
    $first = Invoke-Calibration "before $label, first look"
    for ($check = 1; $check -le $SettleChecks; $check++) {
        $second = Invoke-Calibration "before $label, check $check"
        $spread = [math]::Abs($second - $first)
        if ($spread -le $Settle * [math]::Max($second, $first)) { return }
        Note ("not settled ({0} and {1} ms): waiting 30 s" -f (Format-Ms $first), (Format-Ms $second))
        $first = $second
        Start-Sleep -Seconds 30
    }
    throw "the machine did not settle in $SettleChecks checks; see $log"
}

function Get-RowKey($row, [bool]$crossExecutor) {
    if ($crossExecutor) { return $row.pair }
    return ("{0}|{1}" -f $row.pair, $row.mode)
}

function Invoke-GenericPaired([string]$aExe, [string[]]$aArgs, [string]$bExe, [string[]]$bArgs,
                              [string]$tag, [bool]$crossExecutor) {
    $dir = Join-Path $Out "$tag.d"
    if (Test-Path $dir) { Remove-Item $dir -Recurse }
    New-Item -ItemType Directory -Path $dir | Out-Null
    $samples = [ordered]@{}
    for ($round = 0; $round -lt $Rounds; $round++) {
        $order = @("A", "B")
        if ($round % 2 -eq 1) { $order = @("B", "A") }
        foreach ($side in $order) {
            $exe = $aExe; $argList = $aArgs
            if ($side -eq "B") { $exe = $bExe; $argList = $bArgs }
            $rows = Invoke-Pinned $exe $argList (Join-Path $dir ("{0}-{1}.tsv" -f $side, $round))
            foreach ($row in $rows) {
                if ($row.ok -ne "1") { throw "${tag}: output check failed for $($row.workload)" }
                $key = Get-RowKey $row $crossExecutor
                if (-not $samples.Contains($key)) {
                    $samples[$key] = @{
                        A = @(); B = @(); aSem = $null; aDiag = $null; bSem = $null; bDiag = $null
                        label = $(if ($crossExecutor) { $key } else { "{0} [{1}]" -f $row.pair, $row.mode })
                        aNodes = $null; aMemo = $null; aMatch = $null
                        bNodes = $null; bMemo = $null; bMatch = $null
                    }
                }
                $entry = $samples[$key]
                if ($side -eq "A") {
                    if ($null -eq $entry.aSem) {
                        $entry.aSem = $row.semantic_digest; $entry.aDiag = $row.diagnostic_digest
                        $entry.aNodes = $row.nodes; $entry.aMemo = $row.memo; $entry.aMatch = $row.matcher_calls
                    } elseif ($entry.aSem -ne $row.semantic_digest -or $entry.aDiag -ne $row.diagnostic_digest) {
                        throw "${tag}: A digest changed for $key"
                    } elseif ($entry.aNodes -ne $row.nodes -or $entry.aMemo -ne $row.memo -or $entry.aMatch -ne $row.matcher_calls) {
                        throw "${tag}: A nodes/memo/matcher counts changed for $key"
                    }
                    $entry["A"] += [double]$row.ms
                } else {
                    if ($null -eq $entry.bSem) {
                        $entry.bSem = $row.semantic_digest; $entry.bDiag = $row.diagnostic_digest
                        $entry.bNodes = $row.nodes; $entry.bMemo = $row.memo; $entry.bMatch = $row.matcher_calls
                    } elseif ($entry.bSem -ne $row.semantic_digest -or $entry.bDiag -ne $row.diagnostic_digest) {
                        throw "${tag}: B digest changed for $key"
                    } elseif ($entry.bNodes -ne $row.nodes -or $entry.bMemo -ne $row.memo -or $entry.bMatch -ne $row.matcher_calls) {
                        throw "${tag}: B nodes/memo/matcher counts changed for $key"
                    }
                    $entry["B"] += [double]$row.ms
                }
            }
        }
    }
    $results = [ordered]@{}
    foreach ($key in $samples.Keys) {
        $entry = $samples[$key]
        if ($entry.A.Count -ne $Rounds -or $entry.B.Count -ne $Rounds) {
            # In cross-executor mode tree-only legacy pairs are expected to appear once;
            # they are omitted from the paired table, not mixed with mismatched pairs.
            continue
        }
        if (-not $crossExecutor -and ($entry.aSem -ne $entry.bSem -or $entry.aDiag -ne $entry.bDiag)) {
            throw "${tag}: A and B digests differ for $key"
        }
        if ($crossExecutor -and $entry.aSem -ne $entry.bSem) {
            throw "${tag}: tree and capture semantic digests differ for $key"
        }
        $aSorted = @($entry.A | Sort-Object)
        $bSorted = @($entry.B | Sort-Object)
        $aMedian = Get-Median ([double[]]$entry.A)
        $bMedian = Get-Median ([double[]]$entry.B)
        $ratios = @()
        for ($r = 0; $r -lt $Rounds; $r++) { $ratios += $entry.B[$r] / $entry.A[$r] }
        $ratios = @($ratios | Sort-Object)
        $results[$key] = [pscustomobject]@{
            label = $entry.label
            aMs = $aMedian; bMs = $bMedian
            change = ($bMedian - $aMedian) / $aMedian
            ratioBA = $bMedian / $aMedian
            ratioMin = $ratios[0]; ratioMax = $ratios[$ratios.Count - 1]
            aMin = $aSorted[0]; aMax = $aSorted[$aSorted.Count - 1]
            bMin = $bSorted[0]; bMax = $bSorted[$bSorted.Count - 1]
            aNodes = $entry.aNodes; bNodes = $entry.bNodes
            aMemo = $entry.aMemo; bMemo = $entry.bMemo
            aMatch = $entry.aMatch; bMatch = $entry.bMatch
        }
    }
    Note ("{0}: {1} paired rows, {2} rounds, digests and per-side counts stable" -f $tag, $results.Count, $Rounds)
    return ,$results
}

$script:burstResult = $null
function Invoke-MeasuredBurst([string]$label, [scriptblock]$bodyScript) {
    if ($Quick) {
        $script:burstResult = $null
        & $bodyScript
        return ,$script:burstResult
    }
    for ($attempt = 1; $attempt -le 3; $attempt++) {
        Wait-Settled "$label (attempt $attempt)"
        $before = $script:calibrations[$script:calibrations.Count - 1].total
        $script:burstResult = $null
        & $bodyScript
        $result = $script:burstResult
        $null = Invoke-Calibration "after $label (attempt $attempt)"
        $after = $script:calibrations[$script:calibrations.Count - 1].total
        $drift = [math]::Abs($after - $before) / $before
        if ($drift -le $Settle) { return ,$result }
        Note ("calibration drift {0:P1} exceeds {1:P0}: remeasuring {2}" -f $drift, $Settle, $label)
    }
    throw "calibration drift exceeds $Settle after 3 attempts for $label; see $log"
}

$summary = New-Object System.Text.StringBuilder
$body = New-Object System.Text.StringBuilder
[void]$summary.AppendLine("# Pinned generic PEG benchmark comparison")
[void]$summary.AppendLine("")
if ($Quick) {
    [void]$summary.AppendLine("**QUICK SMOKE RUN**: 1 round of 1 timed iteration (1 warmup), no settle loop.")
    [void]$summary.AppendLine("Numbers verify plumbing and checks only; do not use them for performance conclusions.")
    [void]$summary.AppendLine("")
}
[void]$summary.AppendLine(("- CPU: {0}; processes pinned to logical processor {1} at high priority." -f $processorName, $Processor))
[void]$summary.AppendLine(("- Kind: {0}; policy: {1}; --mode {2}; {3} AB/BA rounds; inner iterations: {4}." -f $Kind, $Policy, $Modes, $Rounds, $(if ($Quick) { "1 (quick)" } elseif ($Iterations -eq 0) { "built-in per-row default" } else { "$Iterations (--iterations)" })))
[void]$summary.AppendLine("- Every row checks ok=1, stable per-side semantic/diagnostic digests across rounds, and stable")
[void]$summary.AppendLine("  nodes/memo/matcher counts. ``ab`` also requires A and B semantic and diagnostic digests equal")
[void]$summary.AppendLine("  (full against full, single against single). ``executors`` requires tree and capture semantic")
[void]$summary.AppendLine("  digests equal (value and consumed position).")

$policies = @($Policy)
if ($Policy -eq "both") { $policies = @("full", "single") }
if ($Kind -eq "direct") { $policies = @("none") }
elseif ($Policy -eq "none") { $policies = @("none") }

foreach ($pol in $policies) {
    $script:calibrateExe = Get-BenchExe $New $pol
    $iterArgs = Get-IterArgs
    $script:calibrateArgs = @("--mode", $Modes) + $iterArgs
    if ($Kind -eq "direct") { $script:calibrateArgs += @("--executor", "capture") }

    [void]$body.AppendLine("")
    [void]$body.AppendLine("## Policy: $pol")
    [void]$body.AppendLine("")

    if ($Kind -eq "ab") {
        $exeA = Get-BenchExe $Base $pol
        $exeB = Get-BenchExe $New $pol
        $argsCommon = @("--mode", $Modes) + $iterArgs
        # Preflight on 1 timed iteration (outside timing): same key set, same digests.
        $preA = @(Invoke-Pinned $exeA (@("--mode", $Modes, "--iterations", "1")) (Join-Path $Out "preflight-$pol-A.tsv"))
        $preB = @(Invoke-Pinned $exeB (@("--mode", $Modes, "--iterations", "1")) (Join-Path $Out "preflight-$pol-B.tsv"))
        $mapB = @{}
        foreach ($r in $preB) { $mapB[("{0}|{1}" -f $r.pair, $r.mode)] = $r }
        $seenKeys = @{}
        foreach ($r in $preA) {
            $k = "{0}|{1}" -f $r.pair, $r.mode
            $seenKeys[$k] = $true
            if (-not $mapB.ContainsKey($k)) { throw "row only in A: $k" }
            $o = $mapB[$k]
            if ($o.semantic_digest -ne $r.semantic_digest -or $o.diagnostic_digest -ne $r.diagnostic_digest) {
                throw "preflight digest mismatch for ${k}: A ($($r.semantic_digest)/$($r.diagnostic_digest)) vs B ($($o.semantic_digest)/$($o.diagnostic_digest))"
            }
        }
        if ($mapB.Count -ne $seenKeys.Count) { throw "B has rows that A lacks in preflight" }
        Note ("preflight $pol A/B: {0} rows, semantic and diagnostic digests match" -f $preA.Count)

        [void]$body.AppendLine(("- Baseline A: ``{0}``; new B: ``{1}``." -f $exeA, $exeB))
        [void]$body.AppendLine(("- Preflight: {0} rows matched on pair+mode with equal semantic and diagnostic digests." -f $preA.Count))
        [void]$body.AppendLine("")
        [void]$body.AppendLine("Ratio/change is B/A (`change` = (B - A) / A). The control is B against B.")
        [void]$body.AppendLine("")

        $ab = Invoke-MeasuredBurst "A/B $pol" {
            $script:burstResult = Invoke-GenericPaired $exeA $argsCommon $exeB $argsCommon "ab-$pol" $false
        }
        $ctrl = Invoke-MeasuredBurst "self control $pol" {
            $script:burstResult = Invoke-GenericPaired $exeB $argsCommon $exeB $argsCommon "control-$pol" $false
        }
        if ($ab.Count -ne $ctrl.Count) { throw "control row count differs from A/B for $pol" }

        [void]$body.AppendLine("| workload [mode] | A ms (range) | B ms (range) | B/A change | round B/A range | self control | nodes A -> B | memo A -> B |")
        [void]$body.AppendLine("|---|---|---|---|---|---|---|---|")
        foreach ($key in $ab.Keys) {
            $r = $ab[$key]
            $c = $ctrl[$key]
            [void]$body.AppendLine(("| {0} | {1} ({2}..{3}) | {4} ({5}..{6}) | {7:P1} | {8:F2}x..{9:F2}x | {10:P1} | {11} -> {12} | {13} -> {14} |" -f `
                $r.label, (Format-Ms $r.aMs), (Format-Ms $r.aMin), (Format-Ms $r.aMax), `
                (Format-Ms $r.bMs), (Format-Ms $r.bMin), (Format-Ms $r.bMax), $r.change, `
                $r.ratioMin, $r.ratioMax, $c.change, $r.aNodes, $r.bNodes, $r.aMemo, $r.bMemo))
        }
    } elseif ($Kind -eq "executors") {
        $exeN = Get-BenchExe $New $pol
        $aArgs = @("--mode", $Modes) + $iterArgs + @("--executor", "tree")
        $bArgs = @("--mode", $Modes) + $iterArgs + @("--executor", "capture")

        # Preflight: tree vs capture semantic digests on the same input.
        $preA = @(Invoke-Pinned $exeN (@("--mode", $Modes, "--iterations", "1", "--executor", "tree")) (Join-Path $Out "preflight-exec-$pol-tree.tsv"))
        $preB = @(Invoke-Pinned $exeN (@("--mode", $Modes, "--iterations", "1", "--executor", "capture")) (Join-Path $Out "preflight-exec-$pol-capture.tsv"))
        $mapB = @{}
        foreach ($r in $preB) { $mapB[$r.pair] = $r }
        $pairedCount = 0
        foreach ($r in $preA) {
            if ($mapB.ContainsKey($r.pair)) {
                $o = $mapB[$r.pair]
                if ($o.semantic_digest -ne $r.semantic_digest) {
                    throw "preflight tree/capture semantic digest differs for $($r.pair)"
                }
                ++$pairedCount
            }
        }
        if ($pairedCount -eq 0) { throw "no shared tree/capture pairs in preflight for $pol" }
        Note ("preflight executors ${pol}: {0} tree/capture pairs match semantically" -f $pairedCount)

        [void]$body.AppendLine(("- Binary: ``{0}``; A = ``--executor tree``, B = ``--executor capture`` (same runs interleaved AB/BA)." -f $exeN))
        [void]$body.AppendLine(("- Preflight: {0} tree/capture pairs share semantic_digest (tree-only legacy rows omitted)." -f $pairedCount))
        [void]$body.AppendLine("- `capture/tree` is median(B ms) / median(A ms): below 1 means capture is faster.")
        [void]$body.AppendLine("- Controls are tree vs tree and capture vs capture in the same session.")
        [void]$body.AppendLine("")

        $cross = Invoke-MeasuredBurst "tree vs capture $pol" {
            $script:burstResult = Invoke-GenericPaired $exeN $aArgs $exeN $bArgs "exec-$pol" $true
        }
        $ctrlT = Invoke-MeasuredBurst "tree self control $pol" {
            $script:burstResult = Invoke-GenericPaired $exeN $aArgs $exeN $aArgs "ctrl-tree-$pol" $true
        }
        $ctrlC = Invoke-MeasuredBurst "capture self control $pol" {
            $script:burstResult = Invoke-GenericPaired $exeN $bArgs $exeN $bArgs "ctrl-capture-$pol" $true
        }

        [void]$body.AppendLine("| pair | tree ms (range) | capture ms (range) | capture/tree time | round B/A range | tree self ctrl | capture self ctrl | tree nodes | tree memo | matcher calls tree -> capture |")
        [void]$body.AppendLine("|---|---|---|---|---|---|---|---|---|---|")
        foreach ($key in $cross.Keys) {
            $r = $cross[$key]
            $ct = $ctrlT[$key]
            $cc = $ctrlC[$key]
            $ctChange = "-"
            $ccChange = "-"
            if ($null -ne $ct) { $ctChange = $ct.change.ToString("P1", $inv) }
            if ($null -ne $cc) { $ccChange = $cc.change.ToString("P1", $inv) }
            [void]$body.AppendLine(("| {0} | {1} ({2}..{3}) | {4} ({5}..{6}) | {7:F3}x | {8:F3}x..{9:F3}x | {10} | {11} | {12} | {13} | {14} -> {15} |" -f `
                $key, (Format-Ms $r.aMs), (Format-Ms $r.aMin), (Format-Ms $r.aMax), `
                (Format-Ms $r.bMs), (Format-Ms $r.bMin), (Format-Ms $r.bMax), $r.ratioBA, `
                $r.ratioMin, $r.ratioMax, $ctChange, $ccChange, $r.aNodes, $r.aMemo, $r.aMatch, $r.bMatch))
        }
    } elseif ($Kind -eq "direct") {
        $exeN = Get-BenchExe $New "none"
        $aArgs = @("--mode", $Modes) + $iterArgs + @("--executor", "capture")
        $bArgs = @("--mode", $Modes) + $iterArgs + @("--executor", "direct")

        $preA = @(Invoke-Pinned $exeN (@("--mode", $Modes, "--iterations", "1", "--executor", "capture")) (Join-Path $Out "preflight-direct-$pol-capture.tsv"))
        $preB = @(Invoke-Pinned $exeN (@("--mode", $Modes, "--iterations", "1", "--executor", "direct")) (Join-Path $Out "preflight-direct-$pol-direct.tsv"))
        $mapB = @{}
        foreach ($r in $preB) { $mapB[$r.pair] = $r }
        $pairedCount = 0
        foreach ($r in $preA) {
            if ($mapB.ContainsKey($r.pair)) {
                $o = $mapB[$r.pair]
                if ($o.semantic_digest -ne $r.semantic_digest) {
                    throw "preflight capture-none/direct-none semantic digest differs for $($r.pair)"
                }
                ++$pairedCount
            }
        }
        if ($pairedCount -eq 0) { throw "no shared capture-none/direct-none pairs in preflight" }
        Note ("preflight direct ${pol}: {0} capture-none/direct-none pairs match semantically" -f $pairedCount)

        [void]$body.AppendLine(("- Binary: ``{0}``; A = capture diag_none, B = direct. Same-binary interleaved AB/BA." -f $exeN))
        [void]$body.AppendLine(("- Preflight: {0} pairs share semantic_digest. `direct/capture` below 1 means direct is faster." -f $pairedCount))
        [void]$body.AppendLine("- Controls are capture vs capture and direct vs direct in the same session.")
        [void]$body.AppendLine("")
        [void]$body.AppendLine("| pair | capture-none ms (range) | direct-none ms (range) | direct/capture time | round B/A range | capture self ctrl | direct self ctrl | matcher calls capture -> direct |")
        [void]$body.AppendLine("|---|---|---|---|---|---|---|---|")

        $cross = Invoke-MeasuredBurst "capture-none vs direct-none $pol" {
            $script:burstResult = Invoke-GenericPaired $exeN $aArgs $exeN $bArgs "direct-$pol" $true
        }
        $ctrlA = Invoke-MeasuredBurst "capture-none self control $pol" {
            $script:burstResult = Invoke-GenericPaired $exeN $aArgs $exeN $aArgs "ctrl-capture-none-$pol" $true
        }
        $ctrlB = Invoke-MeasuredBurst "direct-none self control $pol" {
            $script:burstResult = Invoke-GenericPaired $exeN $bArgs $exeN $bArgs "ctrl-direct-none-$pol" $true
        }
        foreach ($key in $cross.Keys) {
            $r = $cross[$key]
            $ca = $ctrlA[$key]
            $cb = $ctrlB[$key]
            $caChange = $(if ($null -ne $ca) { $ca.change.ToString("P1", $inv) } else { "-" })
            $cbChange = $(if ($null -ne $cb) { $cb.change.ToString("P1", $inv) } else { "-" })
            [void]$body.AppendLine(("| {0} | {1} ({2}..{3}) | {4} ({5}..{6}) | {7:F3}x | {8:F3}x..{9:F3}x | {10} | {11} | {12} -> {13} |" -f `
                $key, (Format-Ms $r.aMs), (Format-Ms $r.aMin), (Format-Ms $r.aMax), `
                (Format-Ms $r.bMs), (Format-Ms $r.bMin), (Format-Ms $r.bMax), $r.ratioBA, `
                $r.ratioMin, $r.ratioMax, $caChange, $cbChange, $r.aMatch, $r.bMatch))
        }
    }
}

if ($script:calibrations.Count -gt 0) {
    [void]$body.AppendLine("")
    [void]$body.AppendLine("## Calibrations")
    [void]$body.AppendLine("")
    [void]$body.AppendLine("| when | label | sum of row ms |")
    [void]$body.AppendLine("|---|---|---:|")
    foreach ($item in $script:calibrations) {
        [void]$body.AppendLine(("| {0} | {1} | {2} |" -f $item.when, $item.label, (Format-Ms $item.total)))
    }
}

$path = Join-Path $Out "summary.md"
[System.IO.File]::WriteAllText($path, ($summary.ToString() + $body.ToString()), (New-Object System.Text.UTF8Encoding $false))
Note "done: $path"
if ($keepAwake) { $null = $keepAwake::SetThreadExecutionState([uint32]2147483648) }
Write-Host ""
Write-Host ($summary.ToString() + $body.ToString())
