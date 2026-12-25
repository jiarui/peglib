# Standalone MSVC compile-scale measurement (no MSBuild, vcvars or link time in metric).
# Not a CMake target and not part of CTest; compiles probe TUs directly with cl.exe /c.
#
#   powershell -NoProfile -ExecutionPolicy Bypass -File test/perf/compile_scale.ps1
#   powershell -NoProfile -ExecutionPolicy Bypass -File test/perf/compile_scale.ps1 -Samples 1 -SkipYueshi
#   ... -Samples 3 -OutDir build-compile-scale
#
# Modes:
#   compile_scale_probe.cpp (COMPILE_SCALE_PROBE_MODE):
#     typed (1), value_type (2), reuse (3), anchored_dag (4), unanchored_dag (5)
#   compile_scale_yueshi_probe.cpp (no macro, includes yueshi/include): yueshi_ast
#     (full LuaParser typed BasicLuaAstActions + fixed value_type BytecodeBackend).
#
# Method: vcvars64.bat exported once, then direct cl.exe child processes per sample
# with /nologo /std:c++20 /EHsc /O2 /DNDEBUG /W4 /WX /utf-8 (NO /bigobj). Wall time
# includes process creation (not vcvars). Peak working set is max of 5 ms polled
# WorkingSet64 and PeakWorkingSet64 read after exit. Note: modes 4/5 (80-rule DAG)
# are heavy (~114 s and ~2.9 GB peak each on historical MSVC measurements); use
# -SkipYueshi to skip only the yueshi probe or edit $probeModes for a subset.
[CmdletBinding()]
param(
    [string]$OutDir = '',
    [ValidateRange(1, 20)]
    [int]$Samples = 3,
    [switch]$SkipYueshi
)

$ErrorActionPreference = 'Stop'

$root = (Resolve-Path (Join-Path $PSScriptRoot '..\..')).Path
if ([string]::IsNullOrEmpty($OutDir)) {
    $OutDir = Join-Path $root 'build-compile-scale'
}
[void][IO.Directory]::CreateDirectory($OutDir)
$OutDir = (Resolve-Path $OutDir).Path

$vswhere = Join-Path ${env:ProgramFiles(x86)} 'Microsoft Visual Studio\Installer\vswhere.exe'
if (-not (Test-Path -LiteralPath $vswhere)) {
    $cmd = Get-Command vswhere.exe -ErrorAction SilentlyContinue
    if ($cmd) { $vswhere = $cmd.Source }
}
if (-not (Test-Path -LiteralPath $vswhere)) {
    throw 'vswhere.exe not found; Visual Studio with MSVC x64 tools is required'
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

$probeDir = Join-Path $root 'test\perf'
$probeSrc = Join-Path $probeDir 'compile_scale_probe.cpp'
$yueshiProbeSrc = Join-Path $probeDir 'compile_scale_yueshi_probe.cpp'
$includeDir = Join-Path $root 'include'
$yueshiIncludeDir = Join-Path $root 'yueshi\include'
$commonFlags = '/nologo /std:c++20 /EHsc /O2 /DNDEBUG /W4 /WX /utf-8'

$probeModes = @(
    @{ tag = 'typed';            macroValue = 1; source = $probeSrc;      macro = 'COMPILE_SCALE_PROBE_MODE'; useYueshiInclude = $false },
    @{ tag = 'value_type';       macroValue = 2; source = $probeSrc;      macro = 'COMPILE_SCALE_PROBE_MODE'; useYueshiInclude = $false },
    @{ tag = 'reuse';            macroValue = 3; source = $probeSrc;      macro = 'COMPILE_SCALE_PROBE_MODE'; useYueshiInclude = $false },
    @{ tag = 'anchored_dag';     macroValue = 4; source = $probeSrc;      macro = 'COMPILE_SCALE_PROBE_MODE'; useYueshiInclude = $false },
    @{ tag = 'unanchored_dag';   macroValue = 5; source = $probeSrc;      macro = 'COMPILE_SCALE_PROBE_MODE'; useYueshiInclude = $false }
)
if (-not $SkipYueshi) {
    $probeModes += @{ tag = 'yueshi_ast'; macroValue = 0; source = $yueshiProbeSrc; macro = ''; useYueshiInclude = $true }
}

function Invoke-ClCompile {
    param(
        [hashtable]$Entry,
        [string]$ObjPath
    )
    $args = $commonFlags
    if ($Entry.macro) {
        $args += " /D$($Entry.macro)=$($Entry.macroValue)"
    }
    $args += " /I`"$includeDir`""
    if ($Entry.useYueshiInclude) {
        $args += " /I`"$yueshiIncludeDir`""
    }
    $args += " /c `"$($Entry.source)`" /Fo`"$ObjPath`""

    $psi = [System.Diagnostics.ProcessStartInfo]::new()
    $psi.FileName = $clExe
    $psi.Arguments = $args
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
        throw "cl failed for $($Entry.tag) (exit $exitCode):`n$stdout`n$stderr"
    }
    if ($peakWs -le 0) {
        throw "Working set peak was zero for cl.exe in $($Entry.tag)"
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
        $objPath = Join-Path $OutDir ("probe_{0}_s{1}.obj" -f $entry.tag, $s)
        Write-Host ("variant {0} sample {1}/{2}" -f $entry.tag, $s, $Samples)
        $r = Invoke-ClCompile -Entry $entry -ObjPath $objPath
        $records.Add([pscustomobject]@{
            variant    = $entry.tag
            macro_mode = $entry.macroValue
            sample     = $s
            compile_ms = $r.mode_ms
            peak_ws_b  = $r.peak_ws
            obj_bytes  = $r.obj_bytes
        })
    }
}

$summary = foreach ($entry in $probeModes) {
    $group = @($records | Where-Object { $_.variant -eq $entry.tag })
    $ms = @($group.compile_ms | Sort-Object)
    $ws = @($group.peak_ws_b | Sort-Object)
    $obj = $group[0].obj_bytes
    [pscustomobject]@{
        variant       = $entry.tag
        macro_mode    = $entry.macroValue
        min_ms        = $ms[0]
        max_ms        = $ms[-1]
        min_peak_ws_b = $ws[0]
        max_peak_ws_b = $ws[-1]
        obj_bytes     = $obj
    }
}

# Count all current library headers dynamically (umbrella + include/peglib/*.h).
$headerLines = [ordered]@{}
$headerLines['peglib.h'] = @(Get-Content -LiteralPath (Join-Path $includeDir 'peglib.h')).Count
$headers = @(Get-ChildItem -LiteralPath (Join-Path $includeDir 'peglib') -Filter '*.h' | Sort-Object Name)
foreach ($h in $headers) {
    $headerLines["peglib/$($h.Name)"] = @(Get-Content -LiteralPath $h.FullName).Count
}

$report = [ordered]@{
    date_utc      = [DateTime]::UtcNow.ToString('o')
    compiler      = $compilerText
    visual_studio = $vsVersion
    flags         = $commonFlags
    bigobj        = $false
    samples       = $Samples
    headers       = $headerLines
    summary       = @($summary)
    samples_raw   = $records
}

$utf8NoBom = New-Object System.Text.UTF8Encoding($false)
$jsonPath = Join-Path $OutDir 'compile_scale.json'
$csvPath = Join-Path $OutDir 'compile_scale.csv'
[IO.File]::WriteAllText($jsonPath, ($report | ConvertTo-Json -Depth 6), $utf8NoBom)
[IO.File]::WriteAllText($csvPath, (($records | ConvertTo-Csv -NoTypeInformation) -join "`r`n") + "`r`n", $utf8NoBom)

$lines = New-Object System.Collections.Generic.List[string]
$lines.Add("compiler: $compilerText")
$lines.Add("flags: $commonFlags (without /bigobj); samples per variant: $Samples")
$lines.Add('variant        min_ms  max_ms  peak_WS_MB_range   obj_bytes')
foreach ($s in $summary) {
    $minMb = [Math]::Round($s.min_peak_ws_b / 1MB, 1)
    $maxMb = [Math]::Round($s.max_peak_ws_b / 1MB, 1)
    $range = "$minMb-$maxMb"
    $lines.Add(('{0,-14} {1,6}  {2,6}  {3,15}  {4,9}' -f $s.variant, $s.min_ms, $s.max_ms, $range, $s.obj_bytes))
}
$lines.Add('header line counts:')
foreach ($k in $headerLines.Keys) {
    $lines.Add("  $k : $($headerLines[$k])")
}
$summaryPath = Join-Path $OutDir 'compile_scale_summary.txt'
[IO.File]::WriteAllLines($summaryPath, $lines, $utf8NoBom)
$lines | ForEach-Object { Write-Host $_ }
Write-Host "artifacts: $jsonPath, $csvPath, $summaryPath"
