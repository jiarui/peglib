# Run one stage/workload per process, then join allocation and process memory.
param(
    [Parameter(Mandatory = $true)][string]$AllocationBench,
    [Parameter(Mandatory = $true)][string]$RssBench,
    [ValidateSet("all", "corpus", "micro")][string]$Suite = "all",
    [string]$Workload = "",
    [switch]$Capture,
    [switch]$DiagSingle
)

$ErrorActionPreference = "Stop"
$listing = & $AllocationBench --list --suite $Suite
if ($LASTEXITCODE -ne 0) { throw "memory workload listing failed: $AllocationBench" }
$rows = $listing | ConvertFrom-Csv -Delimiter "`t"
if ($Workload) { $rows = $rows | Where-Object { $_.workload -eq $Workload } }
if (-not $rows) { throw "no applicable workload: $Workload" }

$columns = @("suite", "stage", "workload", "files", "bytes", "allocated_bytes",
    "allocations", "live_peak_bytes", "retained_bytes", "peak_working_set_bytes",
    "peak_private_bytes", "ok")
Write-Output ($columns -join "`t")
foreach ($row in $rows) {
    $arguments = @("--stage", $row.stage, "--suite", $row.suite)
    if ($Capture) { $arguments += "--capture" }
    if ($DiagSingle) { $arguments += "--diag-single" }
    if ($row.workload -ne $row.suite -or $row.stage -eq "recover") {
        $arguments += @("--workload", $row.workload)
    }
    $allocationOutput = & $AllocationBench @arguments
    if ($LASTEXITCODE -ne 0) {
        $allocationOutput | Write-Error
        throw "allocation measurement failed: $($row.suite)/$($row.stage)/$($row.workload)"
    }
    $rssOutput = & $RssBench @arguments
    if ($LASTEXITCODE -ne 0) {
        $rssOutput | Write-Error
        throw "RSS measurement failed: $($row.suite)/$($row.stage)/$($row.workload)"
    }
    $allocation = $allocationOutput | ConvertFrom-Csv -Delimiter "`t"
    $rss = $rssOutput | ConvertFrom-Csv -Delimiter "`t"
    foreach ($field in @("suite", "stage", "workload", "files", "bytes", "ok")) {
        if ($allocation.$field -ne $rss.$field) {
            throw "memory measurement metadata differs for $($row.workload): $field"
        }
    }
    $values = @($allocation.suite, $allocation.stage, $allocation.workload,
        $allocation.files, $allocation.bytes, $allocation.allocated_bytes,
        $allocation.allocations, $allocation.live_peak_bytes, $allocation.retained_bytes,
        $rss.peak_working_set_bytes, $rss.peak_private_bytes, $allocation.ok)
    Write-Output ($values -join "`t")
}
