# Run one generic PEG memory case per process for allocation tracking and for
# uninstrumented process memory, then join them.
#
#   powershell -File test/perf/generic_memory.ps1 `
#       -AllocationBench build-perf-msvc/test/Release/peglib_bench_memory.exe `
#       -RssBench build-perf-msvc/test/Release/peglib_bench_rss.exe
param(
    [Parameter(Mandatory = $true)][string]$AllocationBench,
    [Parameter(Mandatory = $true)][string]$RssBench,
    [ValidateSet("all", "json", "ast", "lr", "memo")][string]$Suite = "all",
    [string]$Workload = "",
    [switch]$Quick
)

$ErrorActionPreference = "Stop"
$listing = & $AllocationBench --list --suite $Suite
if ($LASTEXITCODE -ne 0) { throw "generic memory workload listing failed: $AllocationBench" }
$rows = $listing | ConvertFrom-Csv -Delimiter "`t"
if ($Workload) { $rows = $rows | Where-Object { $_.workload -eq $Workload } }
if (-not $rows) { throw "no applicable workload: $Workload" }

$columns = @("suite", "workload", "bytes", "allocated_bytes", "allocations",
    "live_peak_bytes", "retained_bytes", "nodes", "memo", "matcher_calls",
    "peak_working_set_bytes", "peak_private_bytes", "ok")
Write-Output ($columns -join "`t")
foreach ($row in $rows) {
    $arguments = @("--suite", $row.suite, "--workload", $row.workload)
    if ($Quick) { $arguments += "--quick" }
    $allocationOutput = & $AllocationBench @arguments
    if ($LASTEXITCODE -ne 0) {
        $allocationOutput | Write-Error
        throw "allocation measurement failed (exit $LASTEXITCODE): $($row.suite)/$($row.workload)"
    }
    $rssOutput = & $RssBench @arguments
    if ($LASTEXITCODE -ne 0) {
        $rssOutput | Write-Error
        throw "RSS measurement failed (exit $LASTEXITCODE): $($row.suite)/$($row.workload)"
    }
    $headerLine = $columns -join "`t"
    $allocationLines = @($allocationOutput | Where-Object { $_ -and ($_ -ne $headerLine) })
    $rssLines = @($rssOutput | Where-Object { $_ -and ($_ -ne $headerLine) })
    $allocation = ($allocationLines -join "`n") | ConvertFrom-Csv -Delimiter "`t" -Header $columns
    $rss = ($rssLines -join "`n") | ConvertFrom-Csv -Delimiter "`t" -Header $columns
    foreach ($field in @("suite", "workload", "bytes", "nodes", "memo", "matcher_calls", "ok")) {
        if ($allocation.$field -ne $rss.$field) {
            throw "memory measurement metadata differs for $($row.workload): $field ($($allocation.$field) vs $($rss.$field))"
        }
    }
    $values = @($allocation.suite, $allocation.workload, $allocation.bytes,
        $allocation.allocated_bytes, $allocation.allocations, $allocation.live_peak_bytes,
        $allocation.retained_bytes, $allocation.nodes, $allocation.memo, $allocation.matcher_calls,
        $rss.peak_working_set_bytes, $rss.peak_private_bytes, $allocation.ok)
    Write-Output ($values -join "`t")
}
