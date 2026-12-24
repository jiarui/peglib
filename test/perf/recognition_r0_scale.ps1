# R0 compile-scale measurement on MSVC (no MSBuild, vcvars or link time in metric).
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File test/perf/recognition_r0_scale.ps1
#   ... -Samples 3 -OutDir build-recognition-r0-scale
#
# Runs vcvars64.bat once to capture the MSVC environment, then launches cl.exe
# directly (ProcessStartInfo, UseShellExecute=false, hidden console) for
# RECOGNITION_PROBE_MODE = 1 (typed), 2 (fixed value_type) and 3 (all + explicit
# table reuse). Flags match test warning policy (/W4 /WX) without /bigobj.
#
# Metrics per compile:
#   - wall time of the cl.exe process (ms, includes process creation);
#   - peak WorkingSet64 of cl.exe (5 ms polling of live WorkingSet64, taking the
#     max with PeakWorkingSet64 when the latter is readable; MSVC 14.51 compiles
#     a single TU in-process without c1xx.exe children);
#   - emitted .obj byte size. R0 parse/reduce/seal bodies are declared-only, so
#     this measures API signature, type deduction and call-site instantiation
#     scale, not the future R1 recognizer / R2 reducer code bodies, and an
#     executable is intentionally not linked.
[CmdletBinding()]
param(
    [string]$OutDir = '',
    [ValidateRange(1, 20)]
    [int]$Samples = 2
)

$ErrorActionPreference = 'Stop'

$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path $root 'build-recognition-r0-scale'
}
[void][IO.Directory]::CreateDirectory($OutDir)
$OutDir = (Resolve-Path $OutDir).Path

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path -LiteralPath $vswhere)) {
    $cmd = Get-Command vswhere.exe -ErrorAction SilentlyContinue
    if ($cmd) { $vswhere = $cmd.Source }
}
if (-not (Test-Path -LiteralPath $vswhere)) {
    throw 'vswhere.exe not found; Visual Studio 2026/2022 with MSVC x64 tools is required'
}

$vsPath = (& $vswhere -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath |
    Select-Object -First 1)
if ([string]::IsNullOrWhiteSpace($vsPath)) {
    throw 'vswhere found no Visual Studio installation with MSVC x64 tools'
}
$vcvars = Join-Path $vsPath 'VC\Auxiliary\Build\vcvars64.bat'
if (-not (Test-Path -LiteralPath $vcvars)) {
    throw "vcvars64.bat not found: $vcvars"
}

# Capture the developer environment once; every measured process is cl.exe.
$setLine = 'call "' + $vcvars + '" >nul && set'
$envLines = & $env:ComSpec /d /s /c $setLine
if ($LASTEXITCODE -ne 0) {
    throw "vcvars64.bat failed with exit code $LASTEXITCODE"
}
$msvcEnv = @{}
foreach ($rawLine in $envLines) {
    $line = [string]$rawLine
    $idx = $line.IndexOf('=')
    if ($idx -gt 0) {
        $msvcEnv[$line.Substring(0, $idx)] = $line.Substring($idx + 1)
    }
}
$clExe = Join-Path $msvcEnv['VCToolsInstallDir'] 'bin\Hostx64\x64\cl.exe'
if (-not (Test-Path -LiteralPath $clExe)) {
    throw "cl.exe not found after vcvars64: $clExe"
}

$probeSrc = Join-Path $root 'test\perf\recognition_r0_probe.cpp'
$includeDir = Join-Path $root 'include'
$commonFlags = '/nologo /std:c++20 /EHsc /O2 /DNDEBUG /W4 /WX /utf-8'
$probeModes = @(
    @{ mode = 1; name = 'typed' },
    @{ mode = 2; name = 'value_type' },
    @{ mode = 3; name = 'all+reuse' }
)

function Invoke-ClCompile {
    param(
        [int]$Mode,
        [string]$ObjPath
    )
    $clArgs = "$commonFlags /DRECOGNITION_PROBE_MODE=$Mode /I`"$includeDir`" /c `"$probeSrc`" /Fo`"$ObjPath`""

    $psi = [System.Diagnostics.ProcessStartInfo]::new()
    $psi.FileName = $clExe
    $psi.Arguments = $clArgs
    $psi.WorkingDirectory = $OutDir
    $psi.UseShellExecute = $false
    $psi.CreateNoWindow = $true
    $psi.RedirectStandardOutput = $true
    $psi.RedirectStandardError = $true
    foreach ($kv in $msvcEnv.GetEnumerator()) {
        $psi.Environment[$kv.Key] = $kv.Value
    }

    $p = [System.Diagnostics.Process]::new()
    $p.StartInfo = $psi
    $sw = [System.Diagnostics.Stopwatch]::StartNew()
    [void]$p.Start()
    $stdoutTask = $p.StandardOutput.ReadToEndAsync()
    $stderrTask = $p.StandardError.ReadToEndAsync()

    $peakWs = 0L
    while (-not $p.HasExited) {
        $p.Refresh()
        if ($p.HasExited) { break }
        $ws = [long]$p.WorkingSet64
        if ($ws -gt $peakWs) { $peakWs = $ws }
        Start-Sleep -Milliseconds 5
    }
    $p.WaitForExit()
    $sw.Stop()
    try {
        $kernelPeak = [long]$p.PeakWorkingSet64
        if ($kernelPeak -gt $peakWs) { $peakWs = $kernelPeak }
    } catch {}
    $stdout = $stdoutTask.GetAwaiter().GetResult()
    $stderr = $stderrTask.GetAwaiter().GetResult()
    $exitCode = $p.ExitCode
    $p.Dispose()

    if ($exitCode -ne 0) {
        throw "cl failed for mode $Mode (exit $exitCode):`n$stdout`n$stderr"
    }
    if ($peakWs -le 0) {
        throw "Working set peak was zero for cl.exe in mode $Mode"
    }
    $objBytes = (Get-Item -LiteralPath $ObjPath).Length
    [pscustomobject]@{
        mode_ms   = [long][Math]::Round($sw.Elapsed.TotalMilliseconds)
        peak_ws   = $peakWs
        obj_bytes = [long]$objBytes
    }
}

$clVersionInfo = (Get-Item -LiteralPath $clExe).VersionInfo
$compilerText = "cl FileVersion $($clVersionInfo.FileVersion), ProductVersion $($clVersionInfo.ProductVersion), toolset $($msvcEnv['VCToolsInstallDir'])"
$vsVersion = $vsPath

$records = New-Object System.Collections.Generic.List[object]
foreach ($entry in $probeModes) {
    for ($s = 1; $s -le $Samples; ++$s) {
        $objPath = Join-Path $OutDir ("probe_m{0}_s{1}.obj" -f $entry.mode, $s)
        Write-Host ("mode {0} ({1}) sample {2}/{3}" -f $entry.mode, $entry.name, $s, $Samples)
        $r = Invoke-ClCompile -Mode $entry.mode -ObjPath $objPath
        $records.Add([pscustomobject]@{
            mode       = $entry.mode
            variant    = $entry.name
            sample     = $s
            compile_ms = $r.mode_ms
            peak_ws_b  = $r.peak_ws
            obj_bytes  = $r.obj_bytes
        })
    }
}

$summary = foreach ($entry in $probeModes) {
    $group = @($records | Where-Object { $_.mode -eq $entry.mode })
    $ms = @($group.compile_ms | Sort-Object)
    $ws = @($group.peak_ws_b | Sort-Object)
    $obj = $group[0].obj_bytes
    [pscustomobject]@{
        mode          = $entry.mode
        variant       = $entry.name
        min_ms        = $ms[0]
        max_ms        = $ms[-1]
        min_peak_ws_b = $ws[0]
        max_peak_ws_b = $ws[-1]
        obj_bytes     = $obj
    }
}

$newHeaders = @(
    'recognition_entry.h',
    'recognition_memo.h',
    'recognition_scope.h',
    'recognition_table.h',
    'semantic_actions.h',
    'semantic_reduce_typed.h',
    'parse.h'
)
$headerLines = [ordered]@{}
foreach ($h in $newHeaders) {
    $headerLines[$h] = @(Get-Content -LiteralPath (Join-Path $includeDir "peglib\$h")).Count
}

$report = [ordered]@{
    date_utc     = [DateTime]::UtcNow.ToString('o')
    compiler     = $compilerText
    visual_studio = $vsVersion
    flags        = $commonFlags
    bigobj       = $false
    samples      = $Samples
    headers      = $headerLines
    summary      = @($summary)
    samples_raw  = $records
}

$jsonPath = Join-Path $OutDir 'recognition_r0_scale.json'
$csvPath = Join-Path $OutDir 'recognition_r0_scale.csv'
$report | ConvertTo-Json -Depth 6 | Set-Content -LiteralPath $jsonPath -Encoding utf8
$records | Export-Csv -LiteralPath $csvPath -NoTypeInformation -Encoding utf8

$lines = New-Object System.Collections.Generic.List[string]
$lines.Add("compiler: $compilerText")
$lines.Add("flags: $commonFlags (without /bigobj); samples per mode: $Samples")
$lines.Add('mode  variant      min_ms  max_ms  peak_WS_MB_range   obj_bytes')
foreach ($s in $summary) {
    $minMb = [Math]::Round($s.min_peak_ws_b / 1MB, 1)
    $maxMb = [Math]::Round($s.max_peak_ws_b / 1MB, 1)
    $range = "$minMb-$maxMb"
    $lines.Add(('{0,4}  {1,-11} {2,6}  {3,6}  {4,15}  {5,9}' -f $s.mode, $s.variant, $s.min_ms, $s.max_ms, $range, $s.obj_bytes))
}
$lines.Add('header line counts:')
foreach ($k in $headerLines.Keys) {
    $lines.Add("  $k : $($headerLines[$k])")
}
$summaryPath = Join-Path $OutDir 'summary.txt'
$lines | Set-Content -LiteralPath $summaryPath -Encoding utf8
$lines | ForEach-Object { Write-Host $_ }
Write-Host "artifacts: $jsonPath"
