[CmdletBinding()]
param(
    [string]$SourceDir = '',
    [string]$BuildDir = '',
    [ValidateSet('Debug', 'Release')][string]$Config = 'Debug',
    [string]$CTestRegex = '',
    [ValidateRange(1, 100)][int]$Repeat = 1,
    [string]$OutputRoot = '',
    [string]$CMake = '',
    [string]$CTest = '',
    [string]$Ninja = '',
    [string]$VCVars = '',
    [string]$Chcp = 'C:\Windows\System32\chcp.com'
)

$ErrorActionPreference = 'Stop'
$MutexName = 'Local\LeonidaRadio.AgentDesktopTests'
$WaitStepMilliseconds = 5000
$MutexWaitMilliseconds = 60000

function Write-ResultLine {
    param([string]$Path, [string]$Value)
    [IO.File]::AppendAllText($Path, $Value + "`n", [Text.UTF8Encoding]::new($false))
}

function Test-WritableDirectory {
    param([string]$Path)
    if (-not (Test-Path -LiteralPath $Path -PathType Container)) { return $false }
    $probe = Join-Path $Path ('.native-validation-write-' + [Guid]::NewGuid().ToString('N'))
    try {
        [IO.File]::WriteAllText($probe, 'ok')
        Remove-Item -LiteralPath $probe -Force
        return $true
    } catch {
        return $false
    }
}

function Invoke-Tool {
    param(
        [string]$FilePath,
        [string[]]$Arguments,
        [string]$LogPath,
        [int]$WaitTimeoutMilliseconds = 0,
        [switch]$DecodeOutput,
        [int]$DecodeCodePage = 0,
        [switch]$NormalizeLib
    )
    $process = [Diagnostics.Process]::new()
    $process.StartInfo = [Diagnostics.ProcessStartInfo]::new()
    $process.StartInfo.FileName = $FilePath
    $process.StartInfo.Arguments = ($Arguments | ForEach-Object {
        if ($_ -match '[\s"]') { '"' + $_.Replace('"', '""') + '"' } else { $_ }
    }) -join ' '
    $process.StartInfo.UseShellExecute = $false
    $process.StartInfo.CreateNoWindow = $true
    $process.StartInfo.RedirectStandardOutput = $true
    $process.StartInfo.RedirectStandardError = $true
    if ($env:LEONIDARADIO_NATIVE_VALIDATION_LIB) {
        $process.StartInfo.EnvironmentVariables['LIB'] = $env:LEONIDARADIO_NATIVE_VALIDATION_LIB
    }
    if ($env:LEONIDARADIO_NATIVE_VALIDATION_LIBPATH) {
        $process.StartInfo.EnvironmentVariables['LIBPATH'] = $env:LEONIDARADIO_NATIVE_VALIDATION_LIBPATH
    }
    if ($env:LEONIDARADIO_NATIVE_VALIDATION_PATH) {
        $process.StartInfo.EnvironmentVariables['PATH'] = $env:LEONIDARADIO_NATIVE_VALIDATION_PATH
    }
    if ($env:LEONIDARADIO_NATIVE_VALIDATION_INCLUDE) {
        $process.StartInfo.EnvironmentVariables['INCLUDE'] = $env:LEONIDARADIO_NATIVE_VALIDATION_INCLUDE
    }
    if ($NormalizeLib -or ($Arguments.Count -ge 2 -and [string]$Arguments[0] -eq '--build')) {
        $libEntries = @($env:LEONIDARADIO_NATIVE_VALIDATION_LIB -split ';')
        $normalized = @($libEntries | ForEach-Object {
            $trimmed = $_.TrimEnd('\')
            $match = [regex]::Match($trimmed, '^(.+)\\Windows Kits\\10\\lib\\(\d[\d.]*)\\um\\x64$')
            if ($match.Success) {
                (Join-Path $match.Groups[1].Value ("Lib/" + $match.Groups[2].Value + "/um/x64")).Replace('\', '/')
            } else {
                $_
            }
        })
        $process.StartInfo.EnvironmentVariables['LIB'] = ($normalized -join ';')
    }
    $stdoutStream = [IO.MemoryStream]::new()
    $stderrStream = [IO.MemoryStream]::new()
    $errorPreference = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    [void]$process.Start()
    $stdoutTask = $process.StandardOutput.BaseStream.CopyToAsync($stdoutStream)
    $stderrTask = $process.StandardError.BaseStream.CopyToAsync($stderrStream)
    $timedOut = $false
    try {
        if ($WaitTimeoutMilliseconds -gt 0) {
            if (-not $process.WaitForExit($WaitTimeoutMilliseconds)) {
                $timedOut = $true
                $process.Kill()
                [void]$process.WaitForExit(5000)
                throw "Command exceeded ${WaitTimeoutMilliseconds}ms wait limit and was terminated: $FilePath"
            }
        } else {
            while (-not $process.WaitForExit($WaitStepMilliseconds)) {
            }
        }
        if (-not $stdoutTask.Wait(5000) -or -not $stderrTask.Wait(5000)) {
            throw "Failed to drain stdout/stderr within 5000ms: $FilePath"
        }
        [void]$process.WaitForExit()
        if ($DecodeOutput -or $DecodeCodePage -gt 0) {
            $codePage = if ($DecodeCodePage -gt 0) { $DecodeCodePage } else { 936 }
            $decoder = [Text.Encoding]::GetEncoding($codePage, [Text.EncoderReplacementFallback]::new('?'), [Text.DecoderReplacementFallback]::new('?'))
            $output = $decoder.GetString($stdoutStream.ToArray()) + $decoder.GetString($stderrStream.ToArray())
        } else {
            $output = [Text.Encoding]::UTF8.GetString($stdoutStream.ToArray()) +
                [Text.Encoding]::UTF8.GetString($stderrStream.ToArray())
        }
        [IO.File]::WriteAllText($LogPath, $output, [Text.UTF8Encoding]::new($false))
        return [pscustomobject]@{ ExitCode = [int]$process.ExitCode; Output = $output }
    } catch {
        if (-not $timedOut -and $process.HasExited) {
            [IO.File]::WriteAllText($LogPath,
                [Text.Encoding]::UTF8.GetString($stdoutStream.ToArray()) +
                [Text.Encoding]::UTF8.GetString($stderrStream.ToArray()),
                [Text.UTF8Encoding]::new($false))
        }
        throw
    } finally {
        $ErrorActionPreference = $errorPreference
        $stdoutStream.Dispose()
        $stderrStream.Dispose()
        $process.Dispose()
    }
}

function Get-CacheValue {
    param([string]$CachePath, [string]$Name)
    $line = Select-String -LiteralPath $CachePath -Pattern ('^' + [regex]::Escape($Name) + ':') |
        Select-Object -First 1
    if ($null -eq $line) { return $null }
    return ($line.Line -replace '^[^=]*=', '').Trim()
}

function Test-ByteArrayEqual {
    param([byte[]]$Left, [byte[]]$Right)
    if ($null -eq $Left -or $null -eq $Right -or $Left.Length -ne $Right.Length) { return $false }
    for ($index = 0; $index -lt $Left.Length; $index++) {
        if ($Left[$index] -ne $Right[$index]) { return $false }
    }
    return $true
}

function Convert-PrefixBytesToText {
    param([byte[]]$Bytes, [int]$CodePage = 0)
    if ($null -eq $Bytes) { return '<missing>' }
    if ($CodePage -gt 0) {
        return [Text.Encoding]::GetEncoding($CodePage).GetString($Bytes)
    }
    try {
        return [Text.UTF8Encoding]::new($false, $true).GetString($Bytes)
    } catch {
        return [Text.Encoding]::GetEncoding(936).GetString($Bytes)
    }
}

function Format-PrefixBytes {
    param([byte[]]$Bytes)
    if ($null -eq $Bytes) { return '<missing>' }
    return (($Bytes | ForEach-Object { '{0:X2}' -f $_ }) -join ' ')
}

function Get-RulesDepsPrefixBytes {
    param([string]$Directory)
    $rulesPath = Join-Path $Directory 'CMakeFiles/rules.ninja'
    if (-not (Test-Path -LiteralPath $rulesPath -PathType Leaf)) { return $null }
    $bytes = [IO.File]::ReadAllBytes($rulesPath)
    $text = [Text.Encoding]::ASCII.GetString($bytes)
    $markerIndex = $text.IndexOf("msvc_deps_prefix")
    if ($markerIndex -lt 0) { return $null }
    $lineStart = $markerIndex
    while ($lineStart -gt 0 -and $bytes[$lineStart - 1] -ne 10) { $lineStart-- }
    if (-not $text.Substring($lineStart, $markerIndex - $lineStart).Trim().Equals('')) { return $null }
    $lineEnd = $markerIndex
    while ($lineEnd -lt $bytes.Length -and $bytes[$lineEnd] -ne 13 -and $bytes[$lineEnd] -ne 10) { $lineEnd++ }
    $equalsIndex = [Array]::IndexOf($bytes, [byte]61, $markerIndex, $lineEnd - $markerIndex)
    if ($equalsIndex -lt 0) { return $null }
    $prefixStart = $equalsIndex + 1
    while ($prefixStart -lt $lineEnd -and $bytes[$prefixStart] -eq 32) { $prefixStart++ }
    $prefixEnd = $lineEnd
    while ($prefixEnd -gt $prefixStart -and $bytes[$prefixEnd - 1] -eq 32) { $prefixEnd-- }
    if ($prefixEnd -le $prefixStart) { return ,[byte[]]@() }
    return ,[byte[]]$bytes[$prefixStart..($prefixEnd - 1)]
}

function Get-RawShowIncludesPrefixBytes {
    param([string]$RawLogPath, [string]$HeaderPath, [int]$CodePage)
    if (-not (Test-Path -LiteralPath $RawLogPath -PathType Leaf)) { return $null }
    $bytes = [IO.File]::ReadAllBytes($RawLogPath)
    $token = [Text.Encoding]::GetEncoding($CodePage).GetBytes($HeaderPath)
    $tokenIndex = -1
    for ($byteIndex = 0; $byteIndex -le $bytes.Length - $token.Length; $byteIndex++) {
        $matched = $true
        for ($offset = 0; $offset -lt $token.Length; $offset++) {
            if ($bytes[$byteIndex + $offset] -ne $token[$offset]) { $matched = $false; break }
        }
        if ($matched) { $tokenIndex = $byteIndex; break }
    }
    if ($tokenIndex -lt 0) { return $null }
    $lineStart = $tokenIndex
    while ($lineStart -gt 0 -and $bytes[$lineStart - 1] -ne 10) { $lineStart-- }
    $prefixEnd = $tokenIndex
    while ($prefixEnd -gt $lineStart -and $bytes[$prefixEnd - 1] -eq 32) { $prefixEnd-- }
    if ($prefixEnd -le $lineStart) { return ,[byte[]]@() }
    return ,[byte[]]$bytes[$lineStart..($prefixEnd - 1)]
}

function Get-RulesCompatibility {
    param([byte[]]$RulesPrefixBytes, [byte[]]$Probe936Bytes, [byte[]]$Probe65001Bytes)
    $matches936 = Test-ByteArrayEqual -Left $RulesPrefixBytes -Right $Probe936Bytes
    $matches65001 = Test-ByteArrayEqual -Left $RulesPrefixBytes -Right $Probe65001Bytes
    $codePage = if ($matches936 -and -not $matches65001) { 936 } elseif ($matches65001) { 65001 } else { 0 }
    $probedBytes = if ($codePage -eq 936) { $Probe936Bytes } elseif ($codePage -eq 65001) { $Probe65001Bytes } else { $null }
    return [pscustomobject]@{
        CodePage = $codePage
        ProbeBytes = $probedBytes
        Matches936 = $matches936
        Matches65001 = $matches65001
    }
}

function Assert-CacheFlags {
    param([string]$CachePath, [string]$ExpectedConfig, [string]$ExpectedNinja)
    $checks = @(
        @{ Name = 'CMAKE_BUILD_TYPE'; Expected = $ExpectedConfig },
        @{ Name = 'CMAKE_MAKE_PROGRAM'; Expected = $ExpectedNinja },
        @{ Name = 'CMAKE_MSVC_DEBUG_INFORMATION_FORMAT'; Expected = 'Embedded' },
        @{ Name = 'CMAKE_MSVC_RUNTIME_LIBRARY'; Expected = 'MultiThreaded$<$<CONFIG:Debug>:Debug>' }
    )
    foreach ($check in $checks) {
        $actual = Get-CacheValue -CachePath $CachePath -Name $check.Name
        if ($actual -ne $check.Expected) {
            throw "$($check.Name) expected '$($check.Expected)', actual '$actual'"
        }
    }
}

function Assert-CacheSource {
    param([string]$CachePath, [string]$ExpectedSource)
    $actual = Get-CacheValue -CachePath $CachePath -Name 'CMAKE_HOME_DIRECTORY'
    if ([string]::IsNullOrWhiteSpace($actual)) {
        throw "Existing cache has no CMAKE_HOME_DIRECTORY: $CachePath"
    }
    $expectedFull = [IO.Path]::GetFullPath($ExpectedSource).TrimEnd('\', '/')
    $actualFull = [IO.Path]::GetFullPath($actual).TrimEnd('\', '/')
    if (-not [string]::Equals($expectedFull, $actualFull, [StringComparison]::OrdinalIgnoreCase)) {
        throw "Existing cache source mismatch: CMAKE_HOME_DIRECTORY='$actualFull', SourceDir='$expectedFull'. Use a fresh BuildDir for this source."
    }
}

function Get-DepsRecordCounts {
    param([string[]]$DepsOutput)
    $total = 0
    $zero = 0
    foreach ($line in $DepsOutput) {
        $match = [regex]::Match($line, '\.obj: #deps (\d+)\b')
        if ($match.Success) {
            $total++
            if ([int]$match.Groups[1].Value -eq 0) { $zero++ }
        }
    }
    return [pscustomobject]@{ Total = $total; Zero = $zero; Mapped = $total - $zero }
}

function Assert-OldBadDependencyCache {
    param(
        [string]$Directory,
        [string[]]$DepsOutput,
        [byte[]]$RulesPrefixBytes,
        [byte[]]$Probe936Bytes,
        [byte[]]$Probe65001Bytes,
        [pscustomobject]$Compatibility,
        [string]$SummaryPath
    )
    $counts = Get-DepsRecordCounts -DepsOutput $DepsOutput
    if ($counts.Total -eq 0) { return 'FRESH_NO_OBJECTS' }
    $badPrefix = ($Compatibility.CodePage -eq 0)
    $allZero = ($counts.Zero -eq $counts.Total)
    if ($badPrefix -or $allZero) {
        $hint = 'One-time recovery: stop processes using this build directory, archive evidence, remove CMakeFiles/<CMakeVersion>/CMakeCCompiler.cmake and CMakeCXXCompiler.cmake, reconfigure with chcp 65001 before compiler detection, verify rules.ninja msvc_deps_prefix matches the compiler probe, then clean and fully rebuild once.'
        $reason = if ($badPrefix) { 'BAD_PREFIX' } else { 'ALL_ZERO_DEPS' }
        Write-ResultLine -Path $SummaryPath -Value (
            "old_dependency_preflight=$reason rules_prefix=$(Convert-PrefixBytesToText -Bytes $RulesPrefixBytes) " +
            "rules_prefix_hex=$(Format-PrefixBytes -Bytes $RulesPrefixBytes) " +
            "probe936_hex=$(Format-PrefixBytes -Bytes $Probe936Bytes) " +
            "probe65001_hex=$(Format-PrefixBytes -Bytes $Probe65001Bytes) " +
            "objects=$($counts.Total) zero_deps=$($counts.Zero) recovery=$hint")
        throw "Old bad MSVC/Ninja dependency cache in $Directory ($reason, zero_deps=$($counts.Zero)/$($counts.Total)). $hint"
    }
    return "OLD_CACHE_OK codepage=$($Compatibility.CodePage)"
}

function Assert-RealDepsMapping {
    param(
        [string[]]$DepsOutput,
        [byte[]]$RulesPrefixBytes,
        [byte[]]$ProbedPrefixBytes,
        [int]$SelectedCodePage,
        [string]$SummaryPath
    )
    if (-not (Test-ByteArrayEqual -Left $RulesPrefixBytes -Right $ProbedPrefixBytes)) {
        throw "rules.ninja msvc_deps_prefix bytes do not match MSVC /showIncludes output bytes for code page $SelectedCodePage; Ninja header tracking is broken."
    }
    $rulesPrefix = Convert-PrefixBytesToText -Bytes $RulesPrefixBytes -CodePage $SelectedCodePage
    $probedPrefix = Convert-PrefixBytesToText -Bytes $ProbedPrefixBytes -CodePage $SelectedCodePage
    $counts = Get-DepsRecordCounts -DepsOutput $DepsOutput
    if ($counts.Total -eq 0 -or $counts.Zero -eq $counts.Total) {
        throw "ninja -t deps has no usable MSVC header dependency mapping (objects=$($counts.Total), zero_deps=$($counts.Zero))."
    }
    $settingsCoreIndex = -1
    $settingsCoreDeps = 0
    for ($index = 0; $index -lt $DepsOutput.Count; $index++) {
        $match = [regex]::Match($DepsOutput[$index], '^native/settings/CMakeFiles/leonidaradio_settings\.dir/src/settings_core\.cpp\.obj: #deps (\d+)\b')
        if ($match.Success) {
            $settingsCoreIndex = $index
            $settingsCoreDeps = [int]$match.Groups[1].Value
            break
        }
    }
    if ($settingsCoreIndex -lt 0 -or $settingsCoreDeps -lt 1) {
        throw 'Missing settings_core.cpp.obj with non-zero #deps after build.'
    }
    $settingsHeaders = 0
    $serviceHeader = $false
    for ($index = $settingsCoreIndex + 1; $index -lt $DepsOutput.Count; $index++) {
        $line = $DepsOutput[$index]
        if ($line -notmatch '^\s+\S+\.(h|hpp|hxx)\s*$') { break }
        if ($line -match 'native/settings/include/') { $settingsHeaders++ }
        if ($line -match 'resource_service_port\.hpp\s*$') { $serviceHeader = $true }
    }
    if ($settingsHeaders -lt 1 -or -not $serviceHeader) {
        throw "settings_core.cpp.obj has $settingsHeaders settings headers and resource_service_port.hpp=$serviceHeader; header mapping is incomplete."
    }
    Write-ResultLine -Path $SummaryPath -Value (
        "real_deps_mapping=OK codepage=$SelectedCodePage rules_prefix=$rulesPrefix probed_prefix=$probedPrefix " +
        "rules_prefix_hex=$(Format-PrefixBytes -Bytes $RulesPrefixBytes) objects=$($counts.Total) " +
        "mapped=$($counts.Mapped) zero_deps=$($counts.Zero) settings_core_deps=$settingsCoreDeps " +
        "settings_core_headers=$settingsHeaders resource_service_port.hpp=verified")
}

function Get-CTestSelection {
    param([string[]]$Arguments, [string]$LogPath)
    $result = Invoke-Tool -FilePath $CTest -Arguments $Arguments -LogPath $LogPath
    if ($result.ExitCode -ne 0) {
        throw "ctest --show-only=json-v1 failed with exit $($result.ExitCode); see $LogPath"
    }
    $json = [IO.File]::ReadAllText($LogPath, [Text.Encoding]::UTF8) | ConvertFrom-Json
    $array = [System.Collections.ArrayList]::new()
    foreach ($test in @($json.tests)) { [void]$array.Add($test) }
    return ,$array
}

function Get-CTestCounts {
    param([string]$Output)
    $resultMatches = [regex]::Matches($Output,
        '(?m)^\s*(\d+)/\s*(\d+)\s+Test\s+#\d+:\s+(\S+)\s+\.\.\.\s+(Passed|\*\*\*Failed|Skipped|\*\*\*Timeout|Not Run|Timeout)\b')
    $passed = 0; $failed = 0; $skipped = 0; $notRun = 0; $timeout = 0
    foreach ($match in $resultMatches) {
        switch ($match.Groups[4].Value) {
            'Passed' { $passed++ }
            '***Failed' { $failed++ }
            'Skipped' { $skipped++ }
            'Not Run' { $notRun++ }
            { $_ -in @('***Timeout', 'Timeout') } { $timeout++ }
        }
    }
    $reported = [regex]::Match($Output, '(?m)^(\d+)% tests passed[,.]?\s+(\d+) tests failed out of\s+(\d+)(?:\s*,\s*(\d+) tests not run)?')
    $shortSummary = [regex]::Match($Output, '(?m)^(\d+)% tests passed out of\s+(\d+)')
    $totalSummary = [regex]::Match($Output, '(?m)^Total Tests:\s*(\d+)')
    $discovered = 0
    $notRunReported = 0
    if ($reported.Success) {
        $discovered = [int]$reported.Groups[3].Value
        if ($reported.Groups[4].Success) { $notRunReported = [int]$reported.Groups[4].Value }
    } elseif ($shortSummary.Success) {
        $discovered = [int]$shortSummary.Groups[2].Value
    } elseif ($totalSummary.Success) {
        $discovered = [int]$totalSummary.Groups[1].Value
    }
    return [pscustomobject]@{
        Discovered = $discovered
        Executed = $resultMatches.Count
        Passed = $passed
        Failed = $failed
        Skipped = $skipped
        NotRun = [Math]::Max($notRun, $notRunReported)
        Timeout = $timeout
    }
}

$sourceRoot = if ($SourceDir -eq '') { Split-Path -Parent $PSScriptRoot } else { $SourceDir }
$sourceFull = [IO.Path]::GetFullPath($sourceRoot)
if (-not (Test-Path -LiteralPath (Join-Path $sourceFull 'CMakeLists.txt') -PathType Leaf)) {
    throw "SourceDir does not contain CMakeLists.txt: $sourceFull"
}

$vswhere = 'C:/Program Files (x86)/Microsoft Visual Studio/Installer/vswhere.exe'
if ($CMake -eq '') {
    $default = 'C:/Program Files/CMake/bin/cmake.exe'
    $CMake = if (Test-Path -LiteralPath $default -PathType Leaf) { $default } else { (Get-Command cmake.exe -ErrorAction Stop).Source }
}
if ($CTest -eq '') {
    $sibling = Join-Path (Split-Path -Parent $CMake) 'ctest.exe'
    $CTest = if (Test-Path -LiteralPath $sibling -PathType Leaf) { $sibling } else { (Get-Command ctest.exe -ErrorAction Stop).Source }
}
if ($Ninja -eq '') {
    $default = 'C:/Strawberry/c/bin/ninja.exe'
    $Ninja = if (Test-Path -LiteralPath $default -PathType Leaf) { $default } else { (Get-Command ninja.exe -ErrorAction Stop).Source }
}
if ($VCVars -eq '') {
    if (-not (Test-Path -LiteralPath $vswhere -PathType Leaf)) {
        throw 'vswhere.exe not found; pass -VCVars to an existing x64 VS developer environment.'
    }
    $vsInstall = @(& $vswhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath)[0]
    if ([string]::IsNullOrWhiteSpace($vsInstall)) {
        throw 'No Visual Studio installation with x64 VC tools found; pass -VCVars explicitly.'
    }
    $VCVars = Join-Path $vsInstall 'VC/Auxiliary/Build/vcvars64.bat'
}
foreach ($required in @($CMake, $CTest, $Ninja, $VCVars, $Chcp)) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) {
        throw "Required tool not found: $required"
    }
}
$cmakeVersionLine = @(& $CMake --version)[0]
if ($cmakeVersionLine -notmatch '^cmake version (\d+)\.(\d+)') { throw 'Unable to read CMake version.' }
$cmakeVersion = [version]($Matches[1] + '.' + $Matches[2])
if ($cmakeVersion -lt [version]'3.24') { throw "CMake $cmakeVersion is older than the project minimum 3.24." }

if ($BuildDir -eq '') {
    if ($OutputRoot -eq '') { $artifactRoot = Join-Path $env:TEMP 'leonidaradio-native-validation' }
    else { $artifactRoot = Join-Path ([IO.Path]::GetFullPath($OutputRoot)) 'leonidaradio-native-validation' }
    $sha = [Security.Cryptography.SHA256]::Create()
    try {
        $digest = [BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($sourceFull))).Replace('-', '').Substring(0, 12).ToLowerInvariant()
    } finally { $sha.Dispose() }
    $BuildDir = Join-Path $artifactRoot ("$Config-$digest")
} else {
    $BuildDir = [IO.Path]::GetFullPath($BuildDir)
}
if ($OutputRoot -eq '') { $artifactRoot = Split-Path -Parent $BuildDir }
else { $artifactRoot = [IO.Path]::GetFullPath($OutputRoot) }
if (-not (Test-WritableDirectory -Path $artifactRoot)) { throw "Output root is missing or not writable: $artifactRoot" }
New-Item -ItemType Directory -Force -Path $BuildDir | Out-Null
if (-not (Test-WritableDirectory -Path $BuildDir)) { throw "Build directory is not writable: $BuildDir" }

$stamp = (Get-Date).ToUniversalTime().ToString('yyyyMMddTHHmmssZ')
$runDir = Join-Path $artifactRoot ("validation-$stamp-" + [Guid]::NewGuid().ToString('N').Substring(0, 6))
New-Item -ItemType Directory -Force -Path $runDir | Out-Null
$summaryPath = Join-Path $runDir 'summary.txt'
Write-ResultLine -Path $summaryPath -Value "source_dir=$sourceFull"
Write-ResultLine -Path $summaryPath -Value "build_dir=$BuildDir"
Write-ResultLine -Path $summaryPath -Value "output_root=$artifactRoot"
Write-ResultLine -Path $summaryPath -Value "config=$Config"
Write-ResultLine -Path $summaryPath -Value "ctest_regex=$(if ($CTestRegex -eq '') { '<all>' } else { $CTestRegex })"
Write-ResultLine -Path $summaryPath -Value "repeat=$Repeat"
Write-ResultLine -Path $summaryPath -Value "summary=$summaryPath"
Write-ResultLine -Path $summaryPath -Value "tools cmake=$CMake ctest=$CTest ninja=$Ninja vcvars=$VCVars chcp=$Chcp"

$mutex = $null
$acquired = $false
try {
    $cachePath = Join-Path $BuildDir 'CMakeCache.txt'
    $needConfigure = -not (Test-Path -LiteralPath $cachePath -PathType Leaf)
    if (-not $needConfigure) {
        Assert-CacheSource -CachePath $cachePath -ExpectedSource $sourceFull
    }
    $probeDir = Join-Path $runDir 'compiler-probe'
    New-Item -ItemType Directory -Force -Path $probeDir | Out-Null
    $env:VSCMD_ARG_TGT_ARCH = 'x64'

    $probeCl = if ($needConfigure) {
        $whereCmd = Join-Path $probeDir 'where-cl.cmd'
        [IO.File]::WriteAllText($whereCmd, (
            '@echo off', 'setlocal', 'set "VSCMD_ARG_TGT_ARCH=x64"',
            "call `"$VCVars`" >nul", 'if errorlevel 1 exit /b 1',
            'where cl.exe', 'exit /b %ERRORLEVEL%'
        ) -join "`r`n", [Text.UTF8Encoding]::new($false))
        $whereLog = Join-Path $runDir 'where-cl.log'
        $whichCl = Invoke-Tool -FilePath $whereCmd -Arguments @() -LogPath $whereLog -WaitTimeoutMilliseconds $MutexWaitMilliseconds -DecodeOutput
        if ($whichCl.ExitCode -ne 0) { throw "cl.exe not found in VS x64 developer environment: $VCVars" }
        $clLine = @($whichCl.Output -split "`r?`n" | Where-Object { $_ -match 'cl\.exe' } | Select-Object -First 1)[0]
        if ([string]::IsNullOrWhiteSpace($clLine)) { throw 'No cl.exe path returned by where.' }
        $clLine.Trim().Replace('\', '/')
    } else {
        $compilerSetting = Get-CacheValue -CachePath $cachePath -Name 'CMAKE_CXX_COMPILER'
        if ([string]::IsNullOrWhiteSpace($compilerSetting) -or -not (Test-Path -LiteralPath $compilerSetting -PathType Leaf)) {
            throw "CMAKE_CXX_COMPILER in existing cache is missing or unusable: $compilerSetting"
        }
        $compilerSetting.Replace('\', '/')
    }

    $probeHeader = Join-Path $probeDir 'compiler-probe.hpp'
    $probeSource = Join-Path $probeDir 'compiler-probe.cpp'
    [IO.File]::WriteAllText($probeHeader, "#pragma once`n", [Text.UTF8Encoding]::new($false))
    [IO.File]::WriteAllText($probeSource, "#include `"compiler-probe.hpp`"`nint compiler_probe() { return 0; }`n", [Text.UTF8Encoding]::new($false))
    $probeCmd = Join-Path $probeDir 'compiler-probe.cmd'
    $probeObj936 = Join-Path $probeDir 'compiler-probe-936.obj'
    $probeObj65001 = Join-Path $probeDir 'compiler-probe-65001.obj'
    $probeRaw936 = Join-Path $runDir 'compiler-probe-936.log'
    $probeRaw65001 = Join-Path $runDir 'compiler-probe-65001.log'
    [IO.File]::WriteAllText($probeCmd, (
        '@echo off', 'setlocal', 'set "VSCMD_ARG_TGT_ARCH=x64"',
        "call `"$VCVars`" >nul", 'if errorlevel 1 exit /b 1',
        "`"$Chcp`" 936 >nul",
        'if errorlevel 1 exit /b 12',
        "`"$probeCl`" /nologo /c /showIncludes /Fo`"$probeObj936`" `"$probeSource`" > `"$probeRaw936`" 2>&1",
        'if errorlevel 1 exit /b 11',
        "`"$Chcp`" 65001 >nul",
        'if errorlevel 1 exit /b 13',
        "`"$probeCl`" /nologo /c /showIncludes /Fo`"$probeObj65001`" `"$probeSource`" > `"$probeRaw65001`" 2>&1",
        'exit /b %ERRORLEVEL%'
    ) -join "`r`n", [Text.UTF8Encoding]::new($false))
    $probeDriverLog = Join-Path $runDir 'compiler-probe-driver.log'
    $probe = Invoke-Tool -FilePath $probeCmd -Arguments @() -LogPath $probeDriverLog -WaitTimeoutMilliseconds $MutexWaitMilliseconds
    if ($probe.ExitCode -ne 0) {
        throw "MSVC /showIncludes probe failed with exit $($probe.ExitCode); see $probeRaw936 and $probeRaw65001"
    }
    $probePrefix936 = Get-RawShowIncludesPrefixBytes -RawLogPath $probeRaw936 -HeaderPath $probeHeader -CodePage 936
    $probePrefix65001 = Get-RawShowIncludesPrefixBytes -RawLogPath $probeRaw65001 -HeaderPath $probeHeader -CodePage 65001
    if ($null -eq $probePrefix936 -or $probePrefix936.Length -eq 0 -or $null -eq $probePrefix65001 -or $probePrefix65001.Length -eq 0) {
        throw "MSVC /showIncludes probe did not locate '$probeHeader' in raw output; see $probeRaw936 and $probeRaw65001"
    }
    Write-ResultLine -Path $summaryPath -Value (
        "compiler_probe=OK cl=$probeCl " +
        "cp936_prefix=$(Convert-PrefixBytesToText -Bytes $probePrefix936 -CodePage 936) cp936_hex=$(Format-PrefixBytes -Bytes $probePrefix936) " +
        "cp65001_prefix=$(Convert-PrefixBytesToText -Bytes $probePrefix65001 -CodePage 65001) cp65001_hex=$(Format-PrefixBytes -Bytes $probePrefix65001) " +
        "log936=$probeRaw936 log65001=$probeRaw65001")

    $envCmd = Join-Path $probeDir 'vcvars-env.cmd'
    [IO.File]::WriteAllText($envCmd, (
        '@echo off', 'setlocal', 'set "VSCMD_ARG_TGT_ARCH=x64"',
        "call `"$VCVars`" >nul", 'if errorlevel 1 exit /b 1',
        'echo LIB=%LIB%', 'echo LIBPATH=%LIBPATH%',
        'echo PATH=%PATH%', 'echo INCLUDE=%INCLUDE%'
    ) -join "`r`n", [Text.UTF8Encoding]::new($false))
    $envLog = Join-Path $runDir 'vcvars-env.log'
    $envResult = Invoke-Tool -FilePath $envCmd -Arguments @() -LogPath $envLog -WaitTimeoutMilliseconds $MutexWaitMilliseconds -DecodeOutput
    if ($envResult.ExitCode -ne 0) { throw "Failed to read VS x64 developer environment LIB/LIBPATH; see $envLog" }
    $envValues = @{}
    foreach ($line in @([IO.File]::ReadAllText($envLog, [Text.Encoding]::UTF8) -split "`r?`n")) {
        $match = [regex]::Match($line, '^(LIB|LIBPATH|PATH|INCLUDE)=(.*)$')
        if ($match.Success -and -not $envValues.ContainsKey($match.Groups[1].Value)) {
            $envValues[$match.Groups[1].Value] = $match.Groups[2].Value
        }
    }
    if (-not $envValues.ContainsKey('LIB') -or -not $envValues.ContainsKey('LIBPATH')) {
        throw "VS x64 developer environment did not expose LIB/LIBPATH; see $envLog"
    }
    $env:LEONIDARADIO_NATIVE_VALIDATION_LIB = $envValues['LIB']
    $env:LEONIDARADIO_NATIVE_VALIDATION_LIBPATH = $envValues['LIBPATH']
    if ($envValues.ContainsKey('PATH')) { $env:LEONIDARADIO_NATIVE_VALIDATION_PATH = $envValues['PATH'] }
    if ($envValues.ContainsKey('INCLUDE')) { $env:LEONIDARADIO_NATIVE_VALIDATION_INCLUDE = $envValues['INCLUDE'] }
    Write-ResultLine -Path $summaryPath -Value "developer_env=OK lib_from_vcvars=True log=$envLog"

    $selectedCodePage = 0
    $selectedProbeBytes = $null
    $rulesPrefixBytes = $null
    $depsLog = Join-Path $runDir 'prebuild-deps.txt'
    $depsBefore = Invoke-Tool -FilePath $Ninja -Arguments @('-C', $BuildDir, '-t', 'deps') -LogPath $depsLog -WaitTimeoutMilliseconds $MutexWaitMilliseconds
    if ($depsBefore.ExitCode -ne 0) {
        Write-ResultLine -Path $summaryPath -Value 'old_dependency_preflight=NO_BUILD_GRAPH'
    } else {
        $rulesPrefixBytes = Get-RulesDepsPrefixBytes -Directory $BuildDir
        $compatibility = Get-RulesCompatibility -RulesPrefixBytes $rulesPrefixBytes `
            -Probe936Bytes $probePrefix936 -Probe65001Bytes $probePrefix65001
        $preflight = Assert-OldBadDependencyCache -Directory $BuildDir `
            -DepsOutput @($depsBefore.Output -split "`r?`n") -RulesPrefixBytes $rulesPrefixBytes `
            -Probe936Bytes $probePrefix936 -Probe65001Bytes $probePrefix65001 `
            -Compatibility $compatibility -SummaryPath $summaryPath
        Write-ResultLine -Path $summaryPath -Value "old_dependency_preflight=$preflight"
        $selectedCodePage = $compatibility.CodePage
        $selectedProbeBytes = $compatibility.ProbeBytes
    }

    if ($needConfigure) {
        $configureLog = Join-Path $runDir 'configure.log'
        $configureCmd = Join-Path $runDir 'configure.cmd'
        $debugFlags = '/Z7 /Ob0 /Od /RTC1'
        $releaseFlags = '/Z7 /O2 /Ob2 /DNDEBUG'
        $sdkCandidates = @(
            (Join-Path $sourceFull '.tmp/vicehook-v0.33.0/SDK'),
            (Join-Path (Split-Path -Parent $sourceFull) '.tmp/vicehook-v0.33.0/SDK'),
            (Join-Path (Split-Path -Parent (Split-Path -Parent $sourceFull)) '.tmp/vicehook-v0.33.0/SDK')
        )
        $sdk = $sdkCandidates | Where-Object {
            (Test-Path -LiteralPath (Join-Path $_ 'inc/main.h') -PathType Leaf) -and
            (Test-Path -LiteralPath (Join-Path $_ 'lib/ViceHook.lib') -PathType Leaf)
        } | Select-Object -First 1
        if ([string]::IsNullOrWhiteSpace($sdk)) {
            throw "ViceHook SDK not found at: $($sdkCandidates -join ', '). Provide an existing developer SDK under the source tree."
        }
        $configureArgs = @(
            '-S', $sourceFull, '-B', $BuildDir, '-G', 'Ninja',
            "-DCMAKE_MAKE_PROGRAM=$Ninja", "-DCMAKE_BUILD_TYPE=$Config",
            '-DCMAKE_POLICY_DEFAULT_CMP0141=NEW', '-DCMAKE_MSVC_DEBUG_INFORMATION_FORMAT=Embedded',
            "-DCMAKE_C_FLAGS_DEBUG=$debugFlags", "-DCMAKE_CXX_FLAGS_DEBUG=$debugFlags",
            "-DCMAKE_C_FLAGS_RELEASE=$releaseFlags", "-DCMAKE_CXX_FLAGS_RELEASE=$releaseFlags",
            '-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreaded$<$<CONFIG:Debug>:Debug>',
            "-DLEONIDARADIO_VICEHOOK_SDK=$($sdk.Replace('\', '/'))", '-DBUILD_TESTING=ON'
        )
        $cmdQuotedArgs = ($configureArgs | ForEach-Object {
            if ($_ -match '[\s&<>|^]') { '"' + $_.Replace('"', '""') + '"' } else { $_ }
        }) -join ' '
        [IO.File]::WriteAllText($configureCmd, (
            '@echo off', 'setlocal',
            "call `"$VCVars`" >nul", 'if errorlevel 1 exit /b 1',
            "`"$Chcp`" 65001 >nul",
            'if errorlevel 1 exit /b 12',
            "`"$CMake`" $cmdQuotedArgs",
            'exit /b %ERRORLEVEL%'
        ) -join "`r`n", [Text.UTF8Encoding]::new($false))
        $configure = Invoke-Tool -FilePath $configureCmd -Arguments @() -LogPath $configureLog
        if ($configure.ExitCode -ne 0) {
            Write-ResultLine -Path $summaryPath -Value "configure=FAIL exit=$($configure.ExitCode) log=$configureLog"
            throw "CMake configure failed with exit $($configure.ExitCode); see $configureLog"
        }
        Write-ResultLine -Path $summaryPath -Value "configure=OK log=$configureLog"
        $configureText = [IO.File]::ReadAllText($configureLog, [Text.Encoding]::UTF8)
        if ($configureText -match 'cannot be safely placed under this directory') {
            Write-ResultLine -Path $summaryPath -Value "build_path_budget=FAIL max_object_path=250 log=$configureLog"
            throw "CMake reported object paths that cannot be safely placed under this build directory (Windows MAX_PATH). Use a short BuildDir such as C:\lrfix-probe\build-d; see $configureLog"
        }
        $rulesPrefixBytes = Get-RulesDepsPrefixBytes -Directory $BuildDir
        if (-not (Test-ByteArrayEqual -Left $rulesPrefixBytes -Right $probePrefix65001)) {
            Write-ResultLine -Path $summaryPath -Value (
                "fresh_rules_prefix=BYTE_MISMATCH rules_prefix_hex=$(Format-PrefixBytes -Bytes $rulesPrefixBytes) " +
                "probe65001_hex=$(Format-PrefixBytes -Bytes $probePrefix65001)")
            throw 'Fresh CMake rules.ninja msvc_deps_prefix bytes do not match the CP65001 MSVC /showIncludes probe.'
        }
        $selectedCodePage = 65001
        $selectedProbeBytes = $probePrefix65001
    } else {
        Write-ResultLine -Path $summaryPath -Value 'configure=REUSED_EXISTING_CACHE'
        if ($selectedCodePage -eq 0) {
            $rulesPrefixBytes = Get-RulesDepsPrefixBytes -Directory $BuildDir
            $compatibility = Get-RulesCompatibility -RulesPrefixBytes $rulesPrefixBytes `
                -Probe936Bytes $probePrefix936 -Probe65001Bytes $probePrefix65001
            if ($compatibility.CodePage -eq 0) {
                Write-ResultLine -Path $summaryPath -Value (
                    "old_dependency_preflight=BAD_PREFIX rules_prefix_hex=$(Format-PrefixBytes -Bytes $rulesPrefixBytes) " +
                    "probe936_hex=$(Format-PrefixBytes -Bytes $probePrefix936) probe65001_hex=$(Format-PrefixBytes -Bytes $probePrefix65001)")
                throw "Existing cache rules.ninja prefix bytes match neither CP936 nor CP65001 MSVC output; use a fresh BuildDir or follow the one-time recovery steps."
            }
            $selectedCodePage = $compatibility.CodePage
            $selectedProbeBytes = $compatibility.ProbeBytes
        }
    }
    Assert-CacheFlags -CachePath $cachePath -ExpectedConfig $Config -ExpectedNinja $Ninja
    Write-ResultLine -Path $summaryPath -Value (
        "prefix_contract=OK codepage=$selectedCodePage " +
        "probed_prefix=$(Convert-PrefixBytesToText -Bytes $selectedProbeBytes -CodePage $selectedCodePage) " +
        "probe_hex=$(Format-PrefixBytes -Bytes $selectedProbeBytes)")

    $buildLog = Join-Path $runDir 'build.log'
    $buildCmd = Join-Path $runDir 'build.cmd'
    $buildArgs = @('--build', $BuildDir, '--config', $Config)
    $buildQuotedArgs = ($buildArgs | ForEach-Object {
        if ($_ -match '[\s&<>|^]') { '"' + $_.Replace('"', '""') + '"' } else { $_ }
    }) -join ' '
    [IO.File]::WriteAllText($buildCmd, (
        '@echo off', 'setlocal',
        "`"$Chcp`" $selectedCodePage >nul",
        'if errorlevel 1 exit /b 12',
        "`"$CMake`" $buildQuotedArgs",
        'exit /b %ERRORLEVEL%'
    ) -join "`r`n", [Text.UTF8Encoding]::new($false))
    $build = Invoke-Tool -FilePath $buildCmd -Arguments @() -LogPath $buildLog `
        -DecodeCodePage $selectedCodePage -NormalizeLib
    if ($build.ExitCode -ne 0) {
        Write-ResultLine -Path $summaryPath -Value "build=FAIL exit=$($build.ExitCode) log=$buildLog"
        throw "Build failed with exit $($build.ExitCode); see $buildLog"
    }
    $selectedPrefixText = Convert-PrefixBytesToText -Bytes $selectedProbeBytes -CodePage $selectedCodePage
    if ($build.Output -match ('(?m)^' + [regex]::Escape($selectedPrefixText))) {
        Write-ResultLine -Path $summaryPath -Value 'build=FAIL_LEAKED_MSVC_INCLUDE_PREFIX'
        throw 'Build output leaked msvc_deps_prefix lines; Ninja header tracking is broken.'
    }
    Write-ResultLine -Path $summaryPath -Value "build=OK log=$buildLog"

    $postDepsLog = Join-Path $runDir 'postbuild-deps.txt'
    $depsAfter = Invoke-Tool -FilePath $Ninja -Arguments @('-C', $BuildDir, '-t', 'deps') -LogPath $postDepsLog `
        -DecodeCodePage $selectedCodePage
    if ($depsAfter.ExitCode -ne 0) { throw "ninja -t deps failed after build with exit $($depsAfter.ExitCode); see $postDepsLog" }
    $rulesPrefixAfter = Get-RulesDepsPrefixBytes -Directory $BuildDir
    Assert-RealDepsMapping -DepsOutput @($depsAfter.Output -split "`r?`n") `
        -RulesPrefixBytes $rulesPrefixAfter -ProbedPrefixBytes $selectedProbeBytes `
        -SelectedCodePage $selectedCodePage -SummaryPath $summaryPath

    $selectionArgs = @('--test-dir', $BuildDir, '--show-only=json-v1')
    if ($CTestRegex -ne '') { $selectionArgs += @('-R', $CTestRegex) }
    $selectionLog = Join-Path $runDir 'ctest-selection.json'
    $tests = Get-CTestSelection -Arguments $selectionArgs -LogPath $selectionLog
    if ($tests.Count -eq 0) {
        Write-ResultLine -Path $summaryPath -Value 'ctest_selection=EMPTY'
        throw "CTest selected zero tests for regex '$CTestRegex'; see $selectionLog"
    }
    Write-ResultLine -Path $summaryPath -Value "ctest_selection=OK count=$($tests.Count) log=$selectionLog"

    $dumpbin = Join-Path (Split-Path -Parent $probeCl) 'dumpbin.exe'
    foreach ($test in $tests) {
        $command = @($test.command)
        if ($command.Count -eq 0) { throw "CTest test '$($test.name)' has an empty command." }
        $executable = [string]$command[0]
        if (-not (Test-Path -LiteralPath $executable -PathType Leaf)) {
            Write-ResultLine -Path $summaryPath -Value "ctest_host=MISSING test=$($test.name) path=$executable"
            throw "CTest test '$($test.name)' has missing command '$executable'."
        }
        $testDlls = @()
        for ($argIndex = 1; $argIndex -lt $command.Count; $argIndex++) {
            $arg = [string]$command[$argIndex]
            $match = [regex]::Match($arg, '^-D[^=]*=(.+\.(exe|dll))$')
            if ($match.Success) { $testDlls += $match.Groups[1].Value }
            elseif ($arg -match '^-D[^=]*=(.+\.asi)$') { $testDlls += $Matches[1] }
            elseif ($arg -match '^(.+\.(dll|asi))$') { $testDlls += $Matches[1] }
        }
        foreach ($dll in $testDlls) {
            if (-not (Test-Path -LiteralPath $dll -PathType Leaf)) {
                Write-ResultLine -Path $summaryPath -Value "test_dll=MISSING test=$($test.name) path=$dll"
                throw "Selected test '$($test.name)' depends on missing binary '$dll'. Restore the same-source build output; do not copy an unverified DLL."
            }
            if ($dll -match '(^|[\\/])ViceHook\.dll$' -and (Test-Path -LiteralPath $dumpbin -PathType Leaf)) {
                $exports = & $dumpbin /exports $dll 2>&1
                if ($LASTEXITCODE -ne 0 -or -not ($exports -match 'ViceHook')) {
                    Write-ResultLine -Path $summaryPath -Value "test_dll=UNVERIFIED test=$($test.name) path=$dll"
                    throw "ViceHook DLL does not export expected symbols: $dll"
                }
            }
            Write-ResultLine -Path $summaryPath -Value "test_dll=OK test=$($test.name) path=$dll bytes=$((Get-Item -LiteralPath $dll).Length)"
        }
        Write-ResultLine -Path $summaryPath -Value "ctest_host=OK test=$($test.name) command=$executable"
    }

    try {
        $mutex = [Threading.Mutex]::new($false, $MutexName)
        $acquired = $mutex.WaitOne($MutexWaitMilliseconds)
    } catch [Threading.AbandonedMutexException] {
        $acquired = $true
    }
    if (-not $acquired) {
        Write-ResultLine -Path $summaryPath -Value 'desktop_mutex=TIMEOUT_60S'
        throw "Timed out waiting ${MutexWaitMilliseconds}ms for desktop mutex '$MutexName'."
    }
    Write-ResultLine -Path $summaryPath -Value "desktop_mutex=ACQUIRED name=$MutexName wait_ms=$MutexWaitMilliseconds"

    $testOutputDir = Join-Path $BuildDir 'test-output'
    New-Item -ItemType Directory -Force -Path $testOutputDir | Out-Null
    if (-not (Test-WritableDirectory -Path $testOutputDir)) {
        throw "CTest output directory is not writable: $testOutputDir"
    }
    Write-ResultLine -Path $summaryPath -Value "writable_output_dir=OK path=$testOutputDir"
    $env:LEONIDARADIO_TEST_OUTPUT_DIR = $testOutputDir

    for ($round = 1; $round -le $Repeat; $round++) {
        $ctestLog = Join-Path $runDir ("ctest-round$round.log")
        $ctestArgs = @('--test-dir', $BuildDir, '-j', '1', '--output-on-failure')
        if ($CTestRegex -ne '') { $ctestArgs += @('-R', $CTestRegex) }
        $ctestResult = Invoke-Tool -FilePath $CTest -Arguments $ctestArgs -LogPath $ctestLog
        $counts = Get-CTestCounts -Output ([IO.File]::ReadAllText($ctestLog, [Text.Encoding]::UTF8))
        $ctestExit = [int]$ctestResult.ExitCode
        $totalMismatch = ($counts.Discovered -ne $tests.Count -or $counts.Executed -ne $tests.Count)
        $status = if ($ctestExit -eq 0 -and -not $totalMismatch -and
                      $counts.Passed + $counts.Skipped -eq $counts.Executed -and
                      $counts.Failed -eq 0 -and $counts.NotRun -eq 0 -and $counts.Timeout -eq 0) {
            'PASS_WITH_EXACT_COUNTS'
        } elseif ($ctestExit -eq 0) { 'SUSPECT_EXIT0' }
        else { 'FAIL' }
        Write-ResultLine -Path $summaryPath -Value (
            "ctest_round=$round status=$status exit=$ctestExit " +
            "discovered=$($counts.Discovered) executed=$($counts.Executed) selected=$($tests.Count) " +
            "P=$($counts.Passed) F=$($counts.Failed) S=$($counts.Skipped) " +
            "NotRun=$($counts.NotRun) Timeout=$($counts.Timeout) total_mismatch=$totalMismatch log=$ctestLog")
        Write-Output "round=$round status=$status exit=$ctestExit discovered=$($counts.Discovered) executed=$($counts.Executed) P=$($counts.Passed) F=$($counts.Failed) S=$($counts.Skipped) NotRun=$($counts.NotRun) Timeout=$($counts.Timeout) total_mismatch=$totalMismatch"
        if ($status -ne 'PASS_WITH_EXACT_COUNTS') {
            throw "CTest round $round did not pass with exact discovered/executed counts; see $ctestLog and $summaryPath"
        }
    }
} finally {
    if ($acquired -and $null -ne $mutex) { $mutex.ReleaseMutex() }
    if ($null -ne $mutex) { $mutex.Dispose() }
}
