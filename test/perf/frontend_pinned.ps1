# The pinned comparison of two frontend builds, in one run.
#
#   powershell -File test/perf/frontend_pinned.ps1 -Base <dir> -New <dir> -Out <dir>
#
# -Base holds the baseline yueshi_frontend_bench.exe, -New the new
# yueshi_frontend_bench.exe, yueshi_frontend_phases.exe and
# yueshi_frontend_stats.exe; with -Memory, yueshi_frontend_memory.exe and
# yueshi_frontend_rss.exe of both builds as well. Results go to -Out: a
# summary.md and every sample.
#
# Every process runs pinned to one logical processor at high priority. The
# machine has to be otherwise idle for the numbers to mean anything, and it is
# not always: so the run is a sequence of bursts, each started only when two
# calibration runs of the baseline bench (single policy, capture, corpus) agree
# to within -Settle, and each followed by one more calibration. The
# calibrations are in summary.md, next to the numbers they bracket. The script
# keeps the system and the display on for as long as it runs.
#
#   fingerprints     every row of both benches, in tree, capture and
#                    capture + single: a row's semantic and diagnostic
#                    fingerprints must agree (a difference stops the run)
#   A/B, single      baseline against new, --capture --diag-single, AB/BA
#   control, single  the new binary against itself, the same arguments: the noise
#   A/B, full        baseline against new, --capture, AB/BA
#   control, full    the new binary against itself
#   micro loads      the five directed workloads on their own, end to end under
#                    the single policy: A/B, and the control
#   phases           the new yueshi_frontend_phases: both logs of the capture
#                    executor, per-column medians over -PhaseRounds runs
#   stats            the new yueshi_frontend_stats: records and events by kind
#   memory           with -Memory: frontend_memory.ps1 on both sides
#
# -Quick runs one round of one iteration of each, a smoke test of the script;
# -NoWait skips the settling: one calibration before each burst, for a machine
# known to be idle.
#
# -Chain measures several builds in one session: -New against -Base, then each
# directory of the chain against the one before it. Every pair is a complete
# comparison of its own under -Out (1-<name>, 2-<name>, ...), and every pair
# calibrates on -Base's bench, so the calibrations read the same across them.
# The -Out summary.md is the chain's, each step under its own heading:
#
#   powershell -File test/perf/frontend_pinned.ps1 -Base <dir> -New <dir> `
#       -Chain <dir>,<dir>,<dir> -Out <dir>
param(
    [Parameter(Mandatory = $true)][string]$Base,
    [Parameter(Mandatory = $true)][string]$New,
    [Parameter(Mandatory = $true)][string]$Out,
    [string[]]$Chain = @(),
    [string]$Calibrate = "",
    [int]$Rounds = 8,
    [int]$Iterations = 20,
    [int]$PhaseRounds = 7,
    [int]$CorpusIterations = 5,
    [int]$MicroIterations = 20,
    [int]$Processor = 0,
    [double]$Settle = 0.05,
    [int]$SettleChecks = 30,
    [switch]$Memory,
    [switch]$Quick,
    [switch]$NoWait
)

$ErrorActionPreference = "Stop"
$here = Split-Path -Parent $MyInvocation.MyCommand.Path
$inv = [System.Globalization.CultureInfo]::InvariantCulture
if ($Quick) {
    $Rounds = 1
    $Iterations = 1
    $PhaseRounds = 1
    $CorpusIterations = 1
    $MicroIterations = 1
    $SettleChecks = 2
}
$Base = (Resolve-Path $Base).Path
$New = (Resolve-Path $New).Path
# Under `powershell -File` the list arrives as one string with the commas in it.
$Chain = @($Chain | ForEach-Object { $_ -split "," } | ForEach-Object { $_.Trim() } | Where-Object { $_ -ne "" })
if (-not (Test-Path $Out)) { New-Item -ItemType Directory -Path $Out | Out-Null }
$Out = (Resolve-Path $Out).Path

# The system and the display stay on while this measures. On its battery the
# machine enters modern standby three minutes after the last input, with the
# bursts still running; one left standby at 19:47:52 on 2026-12-20, in the
# middle of a run, and the five minutes after that read 12% to 14% slow on
# every stage. The request is this thread's and ends with the process.
$keepAwake = $null
try {
    Add-Type -ErrorAction Stop -Namespace PegPinned -Name ExecutionState -MemberDefinition @'
[System.Runtime.InteropServices.DllImport("kernel32.dll")]
public static extern uint SetThreadExecutionState(uint esFlags);
'@
    $keepAwake = [PegPinned.ExecutionState]
} catch {
    Write-Warning "could not ask the system to stay on: $_"
}
if ($keepAwake) {
    # ES_CONTINUOUS | ES_SYSTEM_REQUIRED | ES_DISPLAY_REQUIRED
    $null = $keepAwake::SetThreadExecutionState([uint32]2147483651)
}

# A chain of builds: one comparison per consecutive pair, each a run of this
# script, then their summaries under one heading each.
if ($Chain.Count -ne 0) {
    $builds = @($New) + $Chain
    $powerShell = (Get-Process -Id $PID).Path
    $sections = @()
    for ($i = 0; $i -lt $builds.Count; $i++) {
        $pairBase = $Base
        if ($i -gt 0) { $pairBase = $builds[$i - 1] }
        $pairNew = (Resolve-Path $builds[$i]).Path
        # The step's directory is named after the build: when the build was
        # given as its Release directory, the directory two above it.
        $pairName = Split-Path -Leaf $pairNew
        if ($pairName -eq "Release") { $pairName = Split-Path -Leaf (Split-Path -Parent (Split-Path -Parent $pairNew)) }
        $pairOut = Join-Path $Out ("{0}-{1}" -f ($i + 1), $pairName)
        Write-Host ("[step {0} of {1}] {2} -> {3}" -f ($i + 1), $builds.Count, $pairBase, $pairNew)
        $arguments = @("-NoProfile", "-ExecutionPolicy", "Bypass", "-File", $PSCommandPath,
            "-Base", $pairBase, "-New", $pairNew, "-Out", $pairOut, "-Calibrate", $Base,
            "-Rounds", "$Rounds", "-Iterations", "$Iterations", "-PhaseRounds", "$PhaseRounds",
            "-CorpusIterations", "$CorpusIterations", "-MicroIterations", "$MicroIterations",
            "-Processor", "$Processor", "-Settle", "$Settle", "-SettleChecks", "$SettleChecks")
        if ($Memory) { $arguments += "-Memory" }
        if ($Quick) { $arguments += "-Quick" }
        if ($NoWait) { $arguments += "-NoWait" }
        & $powerShell $arguments
        if ($LASTEXITCODE -ne 0) { throw "the comparison of $pairNew failed with exit code $LASTEXITCODE" }
        $text = Get-Content (Join-Path $pairOut "summary.md") -Raw -Encoding UTF8
        $baseName = Split-Path -Leaf $pairBase
        if ($baseName -eq "Release") { $baseName = Split-Path -Leaf (Split-Path -Parent (Split-Path -Parent $pairBase)) }
        $heading = "## Step {0}: {1} -> {2}" -f ($i + 1), $baseName, $pairName
        # The step's summary goes under the heading: its own headings two levels down.
        $text = $text -replace "(?m)^(#+) ", '##$1 '
        $sections += ($heading + "`n`n" + $text)
    }
    $combined = ("# Pinned frontend comparison, a chain of {0} builds`n`n" -f $builds.Count) +
        ("- every step calibrates on the bench of ``{0}``; its own samples are under its directory." -f $Base) +
        "`n`n"
    $path = Join-Path $Out "summary.md"
    [System.IO.File]::WriteAllText($path, ($combined + ($sections -join "`n")), (New-Object System.Text.UTF8Encoding $false))
    Write-Host ""
    Write-Host "chain done: $path"
    if ($keepAwake) { $null = $keepAwake::SetThreadExecutionState([uint32]2147483648) }
    exit 0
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

# Canonical benchmark stages: legacy "parse"/"full" rows from older baseline
# binaries map onto "parse-ast"/"frontend-ast" so cross-commit A/B keys match.
function ConvertTo-CanonicalStage([string]$stage) {
    if ($stage -eq "parse") { return "parse-ast" }
    if ($stage -eq "full") { return "frontend-ast" }
    return $stage
}

# One process, pinned; its tab-separated rows.
function Invoke-Pinned([string]$exe, [string[]]$benchArguments, [string]$file) {
    if (Test-Path $file) { Remove-Item $file }
    $process = Start-Process -FilePath $exe -ArgumentList ($benchArguments -join " ") -NoNewWindow `
        -PassThru -RedirectStandardOutput $file -RedirectStandardError "$file.err"
    # The handle is kept, or ExitCode reads empty once the process is gone.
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

function Get-Median([double[]]$values) {
    $sorted = @($values | Sort-Object)
    $count = $sorted.Count
    $middle = [int][math]::Floor($count / 2)
    if ($count % 2 -eq 1) { return $sorted[$middle] }
    return ($sorted[$middle - 1] + $sorted[$middle]) / 2
}

# ---------------------------------------------------------------- Setup ----
$baseBench = Join-Path $Base "yueshi_frontend_bench.exe"
$newBench = Join-Path $New "yueshi_frontend_bench.exe"
$phases = Join-Path $New "yueshi_frontend_phases.exe"
$stats = Join-Path $New "yueshi_frontend_stats.exe"
# The bench every calibration runs: the baseline's, or in a chain the first
# baseline's, so that the calibrations of the steps read the same.
$calibrateBench = $baseBench
if ($Calibrate -ne "") {
    $calibrateBench = Join-Path (Resolve-Path $Calibrate).Path "yueshi_frontend_bench.exe"
}
foreach ($exe in @($baseBench, $newBench, $phases, $stats, $calibrateBench)) {
    if (-not (Test-Path $exe)) { throw "missing: $exe" }
}
if ($Memory) {
    foreach ($dir in @($Base, $New)) {
        foreach ($name in @("yueshi_frontend_memory.exe", "yueshi_frontend_rss.exe")) {
            if (-not (Test-Path (Join-Path $dir $name))) { throw "missing with -Memory: $(Join-Path $dir $name)" }
        }
    }
}
$busy = @(Get-Process -Name "yueshi_frontend_*" -ErrorAction SilentlyContinue)
if ($busy.Count -ne 0) { throw "another frontend benchmark is running: $($busy.Id -join ', ')" }

$script:calibrations = @()
$body = New-Object System.Text.StringBuilder
$processorName = (Get-CimInstance Win32_Processor | Select-Object -First 1).Name

function Invoke-Calibration([string]$label) {
    $rows = Invoke-Pinned $calibrateBench @("--capture", "--diag-single", "--iterations", "$Iterations", "--suite", "corpus") (Join-Path $Out "calibration.tsv")
    $times = @{}
    foreach ($row in $rows) { $times[(ConvertTo-CanonicalStage $row.stage)] = [double]$row.ms }
    $when = Get-Date -Format HH:mm:ss
    Note ("calibration, {0}: lex {1}  parse-ast {2}  frontend-ast {3} ms" -f $label, (Format-Ms $times["lex"]), (Format-Ms $times["parse-ast"]), (Format-Ms $times["frontend-ast"]))
    $script:calibrations += [pscustomobject]@{ when = $when; label = $label; lex = $times["lex"]; parse = $times["parse-ast"]; full = $times["frontend-ast"] }
    return $times
}

function Wait-Settled([string]$label) {
    if ($NoWait) {
        $null = Invoke-Calibration "before $label"
        return
    }
    $first = Invoke-Calibration "before $label, first look"
    for ($check = 1; $check -le $SettleChecks; $check++) {
        $second = Invoke-Calibration "before $label, check $check"
        $spread = [math]::Abs($second["frontend-ast"] - $first["frontend-ast"])
        if ($spread -le $Settle * [math]::Max($second["frontend-ast"], $first["frontend-ast"])) { return }
        Note ("not settled (frontend-ast {0} and {1} ms): waiting 30 s" -f (Format-Ms $first["frontend-ast"]), (Format-Ms $second["frontend-ast"]))
        $first = $second
        Start-Sleep -Seconds 30
    }
    throw "the machine did not settle in $SettleChecks checks; the calibrations are in $log"
}

# ---------------------------------------------------------- Fingerprints ----
function Test-Fingerprints {
    Note "fingerprints: every row, tree / capture / capture + single"
    $modes = @(
        @{ name = "tree"; arguments = @("--iterations", "1") },
        @{ name = "capture"; arguments = @("--capture", "--iterations", "1") },
        @{ name = "capture + single"; arguments = @("--capture", "--diag-single", "--iterations", "1") })
    $count = 0
    foreach ($mode in $modes) {
        $reference = @{}
        foreach ($row in (Invoke-Pinned $baseBench (@("--per-file") + $mode.arguments) (Join-Path $Out "fingerprint-base.tsv"))) {
            $reference["{0}/{1}/{2}" -f (ConvertTo-CanonicalStage $row.stage), $row.workload, $row.mode] = $row
        }
        $seen = 0
        foreach ($row in (Invoke-Pinned $newBench (@("--per-file") + $mode.arguments) (Join-Path $Out "fingerprint-new.tsv"))) {
            $key = "{0}/{1}/{2}" -f (ConvertTo-CanonicalStage $row.stage), $row.workload, $row.mode
            if (-not $reference.ContainsKey($key)) { throw "a row only the new bench has: $key" }
            $other = $reference[$key]
            if ($other.semantic_digest -ne $row.semantic_digest) { throw "the semantic fingerprint differs: $key" }
            if ($other.diagnostic_digest -ne $row.diagnostic_digest) { throw "the diagnostic fingerprint differs: $key" }
            if ($row.ok -ne "1") { throw "output check failed: $key" }
            $seen++
        }
        if ($reference.Count -ne $seen) { throw "a row only the baseline bench has ($($mode.name))" }
        $count += $seen
    }
    Note "fingerprints: $count rows agree"
    [void]$body.AppendLine("")
    [void]$body.AppendLine("## Fingerprints")
    [void]$body.AppendLine("")
    [void]$body.AppendLine("The semantic and the diagnostic fingerprint of all $count rows (``--per-file``, in tree,")
    [void]$body.AppendLine("capture and capture + single) agree between the two benches.")
}

# ----------------------------------------------------------------- A/B ------
function Invoke-Paired([string]$a, [string]$b, [string]$tag, [string[]]$benchArguments) {
    $dir = Join-Path $Out "$tag.d"
    if (Test-Path $dir) { Remove-Item $dir -Recurse }
    New-Item -ItemType Directory -Path $dir | Out-Null
    $samples = [ordered]@{}
    for ($round = 0; $round -lt $Rounds; $round++) {
        # AB, then BA: a drift during the burst goes to both sides alike.
        $order = @("A", "B")
        if ($round % 2 -eq 1) { $order = @("B", "A") }
        foreach ($side in $order) {
            $exe = $a
            if ($side -eq "B") { $exe = $b }
            $rows = Invoke-Pinned $exe $benchArguments (Join-Path $dir ("{0}-{1}.tsv" -f $side, $round))
            foreach ($row in $rows) {
                $key = "{0}/{1}" -f (ConvertTo-CanonicalStage $row.stage), $row.workload
                if (-not $samples.Contains($key)) {
                    $samples[$key] = @{ A = @(); B = @(); semantic = $null; diagnostic = $null }
                }
                $entry = $samples[$key]
                if ($row.ok -ne "1") { throw "${tag}: output check failed for $key" }
                if ($entry.semantic -eq $null) {
                    $entry.semantic = $row.semantic_digest
                    $entry.diagnostic = $row.diagnostic_digest
                } elseif ($entry.semantic -ne $row.semantic_digest) {
                    throw "${tag}: the semantic fingerprint changed for $key"
                } elseif ($entry.diagnostic -ne $row.diagnostic_digest) {
                    throw "${tag}: the diagnostic fingerprint changed for $key"
                }
                $entry[$side] += [double]$row.ms
            }
        }
    }
    $results = [ordered]@{}
    foreach ($key in $samples.Keys) {
        $entry = $samples[$key]
        $aSorted = @($entry["A"] | Sort-Object)
        $bSorted = @($entry["B"] | Sort-Object)
        $aMedian = Get-Median ([double[]]$entry["A"])
        $bMedian = Get-Median ([double[]]$entry["B"])
        $results[$key] = [pscustomobject]@{
            base = $aMedian
            new = $bMedian
            change = ($bMedian - $aMedian) / $aMedian
            baseMin = $aSorted[0]
            baseMax = $aSorted[$aSorted.Count - 1]
            newMin = $bSorted[0]
            newMax = $bSorted[$bSorted.Count - 1]
        }
    }
    Note ("{0}: {1} rows, {2} rounds, fingerprints stable" -f $tag, $results.Count, $Rounds)
    # The comma keeps the dictionary from being enumerated on the way out.
    return ,$results
}

function Write-PairedTable([string]$title, $single, $full, $singleControl, $fullControl) {
    [void]$body.AppendLine("")
    [void]$body.AppendLine("## $title")
    [void]$body.AppendLine("")
    [void]$body.AppendLine("Medians of $Rounds AB/BA rounds of $Iterations timed iterations, ``--capture``, every process")
    [void]$body.AppendLine("pinned to logical processor $Processor at high priority. The control columns are the")
    [void]$body.AppendLine("new binary against itself in the same session.")
    [void]$body.AppendLine("")
    [void]$body.AppendLine("| workload | full policy: base -> new ms | change | control | single policy: base -> new ms | change | control |")
    [void]$body.AppendLine("|---|---:|---:|---:|---:|---:|---:|")
    foreach ($key in $full.Keys) {
        $f = $full[$key]
        $fc = $fullControl[$key]
        $s = $single[$key]
        $sc = $singleControl[$key]
        [void]$body.AppendLine(("| {0} | {1} -> {2} | {3:P1} | {4:P1} | {5} -> {6} | {7:P1} | {8:P1} |" -f `
                $key, (Format-Ms $f.base), (Format-Ms $f.new), $f.change, $fc.change,
                (Format-Ms $s.base), (Format-Ms $s.new), $s.change, $sc.change))
    }
    [void]$body.AppendLine("")
    [void]$body.AppendLine("Ranges, the smallest and the largest round (ms):")
    [void]$body.AppendLine("")
    [void]$body.AppendLine("| workload | base, single | new, single | base, full | new, full |")
    [void]$body.AppendLine("|---|---:|---:|---:|---:|")
    foreach ($key in $full.Keys) {
        $f = $full[$key]
        $s = $single[$key]
        [void]$body.AppendLine(("| {0} | {1} .. {2} | {3} .. {4} | {5} .. {6} | {7} .. {8} |" -f `
                $key, (Format-Ms $s.baseMin), (Format-Ms $s.baseMax), (Format-Ms $s.newMin), (Format-Ms $s.newMax),
                (Format-Ms $f.baseMin), (Format-Ms $f.baseMax), (Format-Ms $f.newMin), (Format-Ms $f.newMax)))
    }
}

# -------------------------------------------------------------- Phases ------
# The directed loads, each against the baseline and against itself.
function Write-MicroTable($ab, $control) {
    [void]$body.AppendLine("")
    [void]$body.AppendLine("### Micro workloads")
    [void]$body.AppendLine("")
    [void]$body.AppendLine("Each load on its own, ``--full-only``, the single policy, the same rounds and iterations; the control")
    [void]$body.AppendLine("columns are the new binary against itself.")
    [void]$body.AppendLine("")
    [void]$body.AppendLine("| workload | base -> new ms | change | control |")
    [void]$body.AppendLine("|---|---:|---:|---:|")
    foreach ($load in $ab.Keys) {
        foreach ($key in $ab[$load].Keys) {
            $a = $ab[$load][$key]
            $c = $control[$load][$key]
            # The bench names the row after the suite; the load is the one asked for.
            [void]$body.AppendLine(("| {0} | {1} -> {2} | {3:P1} | {4:P1} |" -f `
                    $load, (Format-Ms $a.base), (Format-Ms $a.new), $a.change, $c.change))
        }
    }
}

# The per-column medians of -PhaseRounds runs, in the tool's own layout.
function Invoke-Phases([string]$suite, [int]$iterations) {
    $dir = Join-Path $Out "phases-$suite.d"
    if (Test-Path $dir) { Remove-Item $dir -Recurse }
    New-Item -ItemType Directory -Path $dir | Out-Null
    $runs = @()
    for ($run = 0; $run -lt $PhaseRounds; $run++) {
        $file = Join-Path $dir ("run-{0}.tsv" -f $run)
        $null = Invoke-Pinned $phases @("--suite", $suite, "--iterations", "$iterations") $file
        $runs += $file
    }
    $header = $null
    $order = @()
    $values = @{}
    $leading = @{}
    foreach ($file in $runs) {
        $lines = @(Get-Content $file)
        if ($header -eq $null) { $header = $lines[0] -split "`t" }
        foreach ($line in ($lines | Select-Object -Skip 1)) {
            $parts = $line -split "`t"
            if ($parts[$parts.Count - 1] -ne "1") { throw "output check failed in $file" }
            $key = "{0}/{1}" -f $parts[0], $parts[1]
            if (-not $values.ContainsKey($key)) {
                $values[$key] = @{}
                $order += $key
                # suite, workload, files, bytes and iterations: the same in every run.
                $leading[$key] = $parts[0..4] -join "`t"
            }
            for ($column = 5; $column -lt $parts.Count - 1; $column++) {
                if (-not $values[$key].ContainsKey($column)) { $values[$key][$column] = @() }
                $values[$key][$column] += [double]$parts[$column]
            }
        }
    }
    $outFile = Join-Path $Out "phases-$suite.tsv"
    $text = @($header -join "`t")
    foreach ($key in $order) {
        $cells = @($leading[$key] -split "`t")
        for ($column = 5; $column -lt $header.Count; $column++) {
            if ($values[$key].ContainsKey($column)) {
                $cells += (Format-Ms (Get-Median ([double[]]$values[$key][$column])))
            } else {
                $cells += "ok"
            }
        }
        $text += ($cells -join "`t")
    }
    Set-Content -Path $outFile -Value $text -Encoding ASCII
    Note ("phases, {0}: {1} runs, {2} rows" -f $suite, $PhaseRounds, $order.Count)
}

function Add-PhaseTable([string]$suite, [string[]]$workloads, [string[]]$shown) {
    $file = Join-Path $Out "phases-$suite.tsv"
    $header = ((Get-Content $file -TotalCount 1) -split "`t")
    [void]$body.AppendLine("")
    [void]$body.AppendLine("### Phases, $suite")
    [void]$body.AppendLine("")
    [void]$body.AppendLine(("``yueshi_frontend_phases --suite $suite``, medians over {0} pinned run{1}, ms. The graph" -f $PhaseRounds, $(if ($PhaseRounds -eq 1) { "" } else { "s" })))
    [void]$body.AppendLine("columns are the linked capture log, the events columns the sparse one, which is what")
    [void]$body.AppendLine("the frontend's capture modes run. A column minus its no-record column is what writing")
    [void]$body.AppendLine("the output costs.")
    [void]$body.AppendLine("The lex_events_fold column is the Token fold from those events: the lexer's actions on their own.")
    [void]$body.AppendLine("")
    [void]$body.AppendLine(("| workload | " + (($shown | ForEach-Object { $_ -replace "_ms$", "" }) -join " | ") + " |"))
    [void]$body.AppendLine(("|---|" + (($shown | ForEach-Object { "---:" }) -join "|") + "|"))
    foreach ($line in (Get-Content $file | Select-Object -Skip 1)) {
        $parts = $line -split "`t"
        if ($workloads -notcontains $parts[1]) { continue }
        $cells = @($parts[1])
        foreach ($name in $shown) {
            $index = [array]::IndexOf($header, $name)
            if ($index -lt 0) { throw "no column $name in $file" }
            $cells += $parts[$index]
        }
        [void]$body.AppendLine(("| " + ($cells -join " | ") + " |"))
    }
}

# --------------------------------------------------------------- Stats ------
function Invoke-Stats([string]$suite) {
    $file = Join-Path $Out "stats-$suite.tsv"
    $null = Invoke-Pinned $stats @("--stats-only", "--suite", $suite) $file
    Note "stats, $suite"
}

function Add-StatsTable {
    [void]$body.AppendLine("")
    [void]$body.AppendLine("## Records and events by kind")
    [void]$body.AppendLine("")
    [void]$body.AppendLine("``yueshi_frontend_stats --stats-only``, one pass, capture: the linked graph's records and")
    [void]$body.AppendLine("the sparse log's events for the same run. Written and rewound count every event.")
    [void]$body.AppendLine("")
    [void]$body.AppendLine("| | corpus lex | corpus parse | micro lex | micro parse |")
    [void]$body.AppendLine("|---|---:|---:|---:|---:|")
    $rows = @{}
    foreach ($suite in @("corpus", "micro")) {
        $table = @(Import-Csv (Join-Path $Out "stats-$suite.tsv") -Delimiter "`t")
        foreach ($stage in @("lex", "parse-ast")) {
            $match = @($table | Where-Object { (ConvertTo-CanonicalStage $_.stage) -eq $stage })
            if ($match.Count -ne 1) { throw "no $stage row in stats-$suite.tsv" }
            $rows["$suite $stage"] = $match[0]
        }
    }
    $lines = @(
        @{ name = "Tokens"; lex = "tokens"; parse = "tokens" },
        @{ name = "AST nodes"; lex = $null; parse = "ast_nodes" },
        @{ name = "rule evaluations"; lex = "rule_evaluations"; parse = "rule_evaluations" },
        @{ name = "records"; lex = "records"; parse = "records" },
        @{ name = "a rule with a value"; lex = "records_rule"; parse = "records_rule" },
        @{ name = "a value leaf"; lex = "records_leaf"; parse = "records_leaf" },
        @{ name = "an alternation with its winner"; lex = "records_choice"; parse = "records_choice" },
        @{ name = "a repetition or sequence"; lex = "records_container"; parse = "records_container" },
        @{ name = "records per Token"; lex = "records"; parse = "records"; per = "tokens" },
        @{ name = "records per AST node"; lex = $null; parse = "records"; per = "ast_nodes" },
        @{ name = "events"; lex = "events"; parse = "events" },
        @{ name = "a rule with an action"; lex = "events_rule"; parse = "events_rule" },
        @{ name = "a value leaf"; lex = "events_leaf"; parse = "events_leaf" },
        @{ name = "an alternation with its winner"; lex = "events_choice"; parse = "events_choice" },
        @{ name = "a repetition"; lex = "events_repetition"; parse = "events_repetition" },
        @{ name = "events per Token"; lex = "events"; parse = "events"; per = "tokens" },
        @{ name = "events per AST node"; lex = $null; parse = "events"; per = "ast_nodes" },
        @{ name = "events written"; lex = "events_written"; parse = "events_written" },
        @{ name = "events rewound"; lex = "events_rewound"; parse = "events_rewound" },
        @{ name = "record storage allocated"; lex = "storage_allocated_bytes"; parse = "storage_allocated_bytes" },
        @{ name = "event storage allocated"; lex = "events_storage_allocated_bytes"; parse = "events_storage_allocated_bytes" })
    foreach ($line in $lines) {
        $cells = @($line.name)
        foreach ($key in @("corpus lex", "corpus parse", "micro lex", "micro parse")) {
            $row = $rows[$key]
            $field = $line[$key.Split(" ")[1]]
            if ($field -eq $null -or $null -eq $row.$field) {
                $cells += "-"
            } elseif ($line.Contains("per")) {
                $cells += ("{0:N2}" -f ([double]$row.$field / [double]$row.($line["per"])))
            } else {
                $cells += ("{0:N0}" -f [double]$row.$field)
            }
        }
        [void]$body.AppendLine(("| " + ($cells -join " | ") + " |"))
    }
}

# -------------------------------------------------------------- Memory ------
function Invoke-Memory([string]$side, [string]$dir) {
    $file = Join-Path $Out "memory-$side.tsv"
    $lines = & (Join-Path $here "frontend_memory.ps1") -AllocationBench (Join-Path $dir "yueshi_frontend_memory.exe") `
        -RssBench (Join-Path $dir "yueshi_frontend_rss.exe") -Suite corpus -Capture -DiagSingle
    Set-Content -Path $file -Value $lines -Encoding ASCII
    Note "memory, $side"
}

function Add-MemoryTable {
    [void]$body.AppendLine("")
    [void]$body.AppendLine("## Memory")
    [void]$body.AppendLine("")
    [void]$body.AppendLine("Corpus, ``--capture --diag-single``, through ``frontend_memory.ps1``: baseline -> new.")
    [void]$body.AppendLine("")
    [void]$body.AppendLine("| measurement | lex | parse-ast | frontend-ast |")
    [void]$body.AppendLine("|---|---:|---:|---:|")
    $baseRows = @(Import-Csv (Join-Path $Out "memory-base.tsv") -Delimiter "`t")
    $newRows = @(Import-Csv (Join-Path $Out "memory-new.tsv") -Delimiter "`t")
    $fields = @(
        @{ name = "allocated bytes"; field = "allocated_bytes" },
        @{ name = "allocation calls"; field = "allocations" },
        @{ name = "live peak bytes"; field = "live_peak_bytes" },
        @{ name = "retained bytes"; field = "retained_bytes" },
        @{ name = "peak working set bytes"; field = "peak_working_set_bytes" },
        @{ name = "peak private bytes"; field = "peak_private_bytes" })
    foreach ($line in $fields) {
        $cells = @($line.name)
        foreach ($stage in @("lex", "parse-ast", "frontend-ast")) {
            $a = @($baseRows | Where-Object { (ConvertTo-CanonicalStage $_.stage) -eq $stage -and $_.workload -eq "corpus" })
            $b = @($newRows | Where-Object { (ConvertTo-CanonicalStage $_.stage) -eq $stage -and $_.workload -eq "corpus" })
            if ($a.Count -ne 1 -or $b.Count -ne 1) { throw "no $stage corpus row in the memory tables" }
            $x = [double]$a[0].($line.field)
            $y = [double]$b[0].($line.field)
            if ($x -eq 0) { $cells += "-" }
            else { $cells += ("{0:N0} -> {1:N0} ({2:P1})" -f $x, $y, (($y - $x) / $x)) }
        }
        [void]$body.AppendLine(("| " + ($cells -join " | ") + " |"))
    }
}

# ----------------------------------------------------------------- Run ------
$single = @("--capture", "--diag-single", "--iterations", "$Iterations")
$full = @("--capture", "--iterations", "$Iterations")

Test-Fingerprints

Wait-Settled "A/B, single"
$abSingle = Invoke-Paired $baseBench $newBench "ab-single" $single
$null = Invoke-Calibration "after A/B, single"

Wait-Settled "control, single"
$controlSingle = Invoke-Paired $newBench $newBench "control-single" $single
$null = Invoke-Calibration "after control, single"

Wait-Settled "A/B, full"
$abFull = Invoke-Paired $baseBench $newBench "ab-full" $full
$null = Invoke-Calibration "after A/B, full"

Wait-Settled "control, full"
$controlFull = Invoke-Paired $newBench $newBench "control-full" $full
$null = Invoke-Calibration "after control, full"

# The directed loads on their own, end to end, single policy.
$microLoads = @("lex-scan", "expr-dense", "stat-dispatch", "list-dense", "numeral-dense")
$microAb = [ordered]@{}
$microControl = [ordered]@{}
foreach ($load in $microLoads) {
    Wait-Settled "micro $load"
    $loadArguments = @("--capture", "--diag-single", "--full-only", "--suite", "micro", "--workload", $load,
        "--iterations", "$MicroIterations")
    $microAb[$load] = Invoke-Paired $baseBench $newBench "ab-single-$load" $loadArguments
    $microControl[$load] = Invoke-Paired $newBench $newBench "control-single-$load" $loadArguments
    $null = Invoke-Calibration "after micro $load"
}

Wait-Settled "phases"
Invoke-Phases "corpus" $CorpusIterations
Invoke-Phases "micro" $MicroIterations
$null = Invoke-Calibration "after phases"

Invoke-Stats "corpus"
Invoke-Stats "micro"
if ($Memory) {
    Wait-Settled "memory"
    Invoke-Memory "base" $Base
    Invoke-Memory "new" $New
    $null = Invoke-Calibration "after memory"
}

# ------------------------------------------------------------- Summary ------
$keys = @($abFull.Keys)
foreach ($set in @(@($abSingle, "A/B, single"), @($controlSingle, "control, single"), @($controlFull, "control, full"))) {
    $table = $set[0]
    if ($table.Count -ne $keys.Count) { throw "the paired set '$($set[1])' covers $($table.Count) rows, A/B, full covers $($keys.Count)" }
    foreach ($key in $keys) {
        if (-not $table.Contains($key)) { throw "row $key is missing from the paired set '$($set[1])'" }
    }
}

$summary = New-Object System.Text.StringBuilder
[void]$summary.AppendLine("# Pinned frontend comparison")
[void]$summary.AppendLine("")
[void]$summary.AppendLine(("- {0}; baseline bench ``{1}``, new bench, phases and stats ``{2}``." -f $processorName, $Base, $New))
if ($Calibrate -ne "") {
    [void]$summary.AppendLine(("- every calibration ran the bench of ``{0}``." -f $Calibrate))
}
[void]$summary.AppendLine(("- {0} AB/BA rounds of {1} iterations; phases {2} runs (corpus {3}, micro {4} iterations per run)." -f `
    $Rounds, $Iterations, $PhaseRounds, $CorpusIterations, $MicroIterations))
[void]$summary.AppendLine("")
[void]$summary.AppendLine("## Calibrations")
[void]$summary.AppendLine("")
[void]$summary.AppendLine("The baseline bench, single policy, capture, corpus (ms), one run at a time. A burst starts")
[void]$summary.AppendLine(("only when two of these agree to within {0:P0}, and each is followed by one more. Read the" -f $Settle))
[void]$summary.AppendLine("tables with them: when they move, the machine was not idle.")
[void]$summary.AppendLine("")
[void]$summary.AppendLine("| when | before / after | lex | parse-ast | frontend-ast |")
[void]$summary.AppendLine("|---|---|---:|---:|---:|")
foreach ($item in $script:calibrations) {
    [void]$summary.AppendLine(("| {0} | {1} | {2} | {3} | {4} |" -f $item.when, $item.label,
            (Format-Ms $item.lex), (Format-Ms $item.parse), (Format-Ms $item.full)))
}

Write-PairedTable "End to end" $abSingle $abFull $controlSingle $controlFull
Write-MicroTable $microAb $microControl
$corpusShown = @("lex_norecord_single_ms", "lex_capture_single_ms", "lex_events_norecord_single_ms", "lex_events_norecord_none_ms", "lex_events_single_ms",
    "lex_events_fold_ms", "lex_capture_ms", "lex_events_ms", "parse_norecord_single_ms", "parse_capture_single_ms",
    "parse_events_norecord_single_ms", "parse_events_norecord_none_ms", "parse_events_single_ms", "parse_capture_ms", "parse_events_ms",
    "ast_fold_ms", "ast_event_fold_ms", "parse_capture_destroy_ms", "parse_events_destroy_ms")
Add-PhaseTable "corpus" @("corpus") $corpusShown
$microShown = @("lex_capture_single_ms", "lex_events_single_ms", "lex_events_fold_ms",
    "parse_capture_single_ms", "parse_events_single_ms", "ast_fold_ms", "ast_event_fold_ms")
Add-PhaseTable "micro" @("micro", "lex-scan", "expr-dense", "stat-dispatch") $microShown
Add-StatsTable
if ($Memory) { Add-MemoryTable }

$path = Join-Path $Out "summary.md"
[System.IO.File]::WriteAllText($path, ($summary.ToString() + $body.ToString()), (New-Object System.Text.UTF8Encoding $false))
Note "done: $path"
if ($keepAwake) { $null = $keepAwake::SetThreadExecutionState([uint32]2147483648) }
Write-Host ""
Write-Host ($summary.ToString() + $body.ToString())
