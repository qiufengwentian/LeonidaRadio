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
    [string]$Chcp = 'C:\Windows\System32\chcp.com',
    [string]$ViceHookSdk = ''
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
    $process.StartInfo.EnvironmentVariables['TEMP'] = $projectTempRoot
    $process.StartInfo.EnvironmentVariables['TMP'] = $projectTempRoot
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

function Get-ViceHookSdk {
    param([string]$SourceFull, [string]$ExplicitSdk = '')
    $candidates = @()
    if (-not [string]::IsNullOrWhiteSpace($ExplicitSdk)) {
        $candidates = @([IO.Path]::GetFullPath($ExplicitSdk))
    } else {
        foreach ($root in @($SourceFull, (Split-Path -Parent $SourceFull), (Split-Path -Parent (Split-Path -Parent $SourceFull)))) {
            foreach ($version in @('v0.37.0', 'v0.33.0')) {
                $candidates += (Join-Path $root (".tmp/vicehook-$version/SDK"))
            }
        }
    }
    $sdk = $candidates | Where-Object {
        (Test-Path -LiteralPath (Join-Path $_ 'inc/main.h') -PathType Leaf) -and
        (Test-Path -LiteralPath (Join-Path $_ 'lib/ViceHook.lib') -PathType Leaf)
    } | Select-Object -First 1
    if ([string]::IsNullOrWhiteSpace($sdk)) {
        throw "ViceHook SDK not found at: $($candidates -join ', '). Provide an existing developer SDK under the source tree or pass -ViceHookSdk."
    }
    return $sdk
}

function Assert-CacheSdk {
    param([string]$CachePath, [string]$ExpectedSdk)
    $actual = Get-CacheValue -CachePath $CachePath -Name 'LEONIDARADIO_VICEHOOK_SDK'
    $expectedFull = [IO.Path]::GetFullPath($ExpectedSdk).Replace('\', '/').TrimEnd('/')
    $actualFull = if ([string]::IsNullOrWhiteSpace($actual)) { '' } else { [IO.Path]::GetFullPath($actual).Replace('\', '/').TrimEnd('/') }
    if (-not [string]::Equals($expectedFull, $actualFull, [StringComparison]::OrdinalIgnoreCase)) {
        throw "Existing cache ViceHook SDK mismatch: LEONIDARADIO_VICEHOOK_SDK='$actual', -ViceHookSdk='$ExpectedSdk'. Reconfigure with -ViceHookSdk='$actualFull' or use a fresh BuildDir."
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
        [string]$SummaryPath,
        [bool]$RequireSettingsMapping = $true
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
    if (-not $RequireSettingsMapping) {
        Write-ResultLine -Path $SummaryPath -Value (
            "real_deps_mapping=OK codepage=$SelectedCodePage rules_prefix=$rulesPrefix probed_prefix=$probedPrefix " +
            "rules_prefix_hex=$(Format-PrefixBytes -Bytes $RulesPrefixBytes) objects=$($counts.Total) " +
            "mapped=$($counts.Mapped) zero_deps=$($counts.Zero) settings_core=NOT_IN_GRAPH")
        return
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
    # CTest pads short and long test names with a variable run of dots (>=3),
    # and failure states are glued directly to the dots (e.g. "...***Failed").
    $resultMatches = [regex]::Matches($Output,
        '(?m)^\s*(\d+)/\s*(\d+)\s+Test\s+#\d+:\s+(.+?)\s+\.{3,}\s*(.*)$')
    $passed = 0; $failed = 0; $skipped = 0; $notRun = 0; $timeout = 0; $exception = 0
    foreach ($match in $resultMatches) {
        $statusText = $match.Groups[4].Value.Trim()
        if ($statusText -match '^\*\*\*Exception\b') {
            $exception++
            $failed++
        } elseif ($statusText -match '^\*\*\*Failed\b') {
            $failed++
        } elseif ($statusText -match '^\*\*\*Skipped\b') {
            $skipped++
        } elseif ($statusText -match '^\*\*\*Not Run\b') {
            $notRun++
        } elseif ($statusText -match '^\*\*\*Timeout\b') {
            $timeout++
        } elseif ($statusText -match '^Passed\b') {
            $passed++
        }
    }
    $reportedMatches = [regex]::Matches($Output,
        '(?m)^\s*(\d+)%\s+tests passed(?:,\s*(\d+)\s+tests failed)?\s+out of\s+(\d+)(?:\s*,\s*(\d+)\s+tests not run)?')
    $totalSummary = [regex]::Match($Output, '(?m)^Total Tests:\s*(\d+)')
    $discovered = 0
    if ($reportedMatches.Count -gt 0) {
        $discovered = [int]$reportedMatches[$reportedMatches.Count - 1].Groups[3].Value
    } elseif ($totalSummary.Success) {
        $discovered = [int]$totalSummary.Groups[1].Value
    }
    return [pscustomobject]@{
        Discovered = $discovered
        Executed = $resultMatches.Count
        Passed = $passed
        Failed = $failed
        Skipped = $skipped
        NotRun = $notRun
        Timeout = $timeout
        Exception = $exception
    }
}

function Get-CTestRoundOutcome {
    param(
        [int]$CtestExit,
        [int]$SelectedCount,
        [pscustomobject]$Counts
    )
    $missing = [Math]::Max(0, $SelectedCount - $Counts.Executed)
    $totalMismatch = ($Counts.Discovered -ne $SelectedCount) -or ($Counts.Executed -ne $SelectedCount)
    $status = ''
    $wrapperExit = 0
    if ($CtestExit -ne 0) {
        $status = 'FAIL'
        $wrapperExit = 2
    } elseif ($totalMismatch -or $missing -gt 0 -or
              $Counts.Failed -gt 0 -or $Counts.Timeout -gt 0 -or $Counts.NotRun -gt 0 -or
              ($Counts.Passed + $Counts.Skipped) -ne $Counts.Executed) {
        $status = 'INCOMPLETE'
        $wrapperExit = 3
    } elseif ($Counts.Skipped -gt 0) {
        $status = 'COMPLETED_WITH_SKIPS'
        $wrapperExit = 0
    } else {
        $status = 'PASS_WITH_EXACT_COUNTS'
        $wrapperExit = 0
    }
    return [pscustomobject]@{
        Status = $status
        WrapperExit = $wrapperExit
        TotalMismatch = $totalMismatch
        Missing = $missing
    }
}

function Invoke-CapturedTool {
    param([string]$FilePath, [string[]]$Arguments)
    $lines = @(& $FilePath @Arguments 2>&1 | ForEach-Object { [string]$_ })
    return [pscustomobject]@{
        ExitCode = [int]$LASTEXITCODE
        Lines = $lines
        Text = ($lines -join "`n")
    }
}

function Get-PeExportNames {
    param([string]$Dumpbin, [string]$DllPath)
    $names = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    $result = Invoke-CapturedTool -FilePath $Dumpbin -Arguments @('/nologo', '/exports', $DllPath)
    if ($result.ExitCode -ne 0) {
        return [pscustomobject]@{ ExitCode = $result.ExitCode; Names = $names }
    }
    $inTable = $false
    foreach ($line in $result.Lines) {
        if (-not $inTable) {
            if ($line -match '^\s*ordinal\s+hint\s+RVA\s+name\s*$') { $inTable = $true }
            continue
        }
        if ($line -match '^\s*Summary\s*$') { break }
        $match = [regex]::Match($line, '^\s*\d+\s+[0-9A-Fa-f]+\s+(?:[0-9A-Fa-f]+\s+)?([^\s(]+)')
        if ($match.Success) { [void]$names.Add($match.Groups[1].Value) }
    }
    return [pscustomobject]@{ ExitCode = $result.ExitCode; Names = $names }
}

function Get-PeImports {
    param([string]$Dumpbin, [string]$BinaryPath)
    $byDll = @{}
    $result = Invoke-CapturedTool -FilePath $Dumpbin -Arguments @('/nologo', '/imports', $BinaryPath)
    if ($result.ExitCode -ne 0) {
        return [pscustomobject]@{ ExitCode = $result.ExitCode; ByDll = $byDll }
    }
    $current = $null
    foreach ($line in $result.Lines) {
        $dllMatch = [regex]::Match($line, '(?i)^\s+(\S+\.(?:dll|exe))\s*$')
        if ($dllMatch.Success) {
            $current = [IO.Path]::GetFileName($dllMatch.Groups[1].Value).ToLowerInvariant()
            if (-not $byDll.ContainsKey($current)) {
                $byDll[$current] = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
            }
            continue
        }
        if ($null -eq $current) { continue }
        $symbolMatch = [regex]::Match($line, '^\s+[0-9A-Fa-f]+\s+([A-Za-z_?@$][^\s]*)\s*$')
        if ($symbolMatch.Success) { [void]$byDll[$current].Add($symbolMatch.Groups[1].Value) }
    }
    return [pscustomobject]@{ ExitCode = $result.ExitCode; ByDll = $byDll }
}

function Get-ImportedSymbolsFromDll {
    param(
        [string]$Dumpbin,
        [string]$BinaryPath,
        [string]$DllName,
        [hashtable]$ImportCache
    )
    $key = $BinaryPath.ToLowerInvariant()
    if (-not $ImportCache.ContainsKey($key)) {
        $ImportCache[$key] = Get-PeImports -Dumpbin $Dumpbin -BinaryPath $BinaryPath
    }
    $names = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
    $imports = $ImportCache[$key]
    if ($imports.ExitCode -ne 0) {
        throw "dumpbin /imports failed for '$BinaryPath' with exit $($imports.ExitCode); cannot derive required DLL ABI."
    }
    $dllKey = $DllName.ToLowerInvariant()
    if ($imports.ByDll.ContainsKey($dllKey)) {
        foreach ($name in $imports.ByDll[$dllKey]) { [void]$names.Add($name) }
    }
    return ,$names
}

function Get-NinjaQueryDependencies {
    param([string]$Ninja, [string]$BuildDir, [string]$RelativeTarget)
    $dependencies = [Collections.Generic.List[string]]::new()
    $result = Invoke-CapturedTool -FilePath $Ninja -Arguments @('-C', $BuildDir, '-t', 'query', $RelativeTarget)
    if ($result.ExitCode -ne 0) {
        return [pscustomobject]@{ ExitCode = $result.ExitCode; Dependencies = $dependencies }
    }
    $inInputs = $false
    foreach ($line in $result.Lines) {
        if ($line -match '^\S.*:$') { $inInputs = $true; continue }
        if ($line -match '^\s+outputs:\s*$') { $inInputs = $false; continue }
        if ($line -match '^\s+order-only inputs:\s*$') { $inInputs = $true; continue }
        if (-not $inInputs) { continue }
        foreach ($token in [regex]::Matches($line, '[^\s|]+')) {
            if ($token.Value -match '\.(dll|asi)$') { $dependencies.Add($token.Value) }
        }
    }
    return [pscustomobject]@{ ExitCode = $result.ExitCode; Dependencies = $dependencies }
}

function Get-RelativeBuildPath {
    param([string]$BuildDir, [string]$Path)
    $buildFull = [IO.Path]::GetFullPath($BuildDir).TrimEnd('\', '/') + '\'
    $pathFull = [IO.Path]::GetFullPath($Path)
    if ($pathFull.StartsWith($buildFull, [StringComparison]::OrdinalIgnoreCase)) {
        return $pathFull.Substring($buildFull.Length).Replace('\', '/')
    }
    return $null
}

function Get-CTestPropertyValues {
    param($Test, [string]$Name)
    $values = [Collections.Generic.List[string]]::new()
    foreach ($prop in @($Test.properties)) {
        if ($null -ne $prop -and [string]$prop.name -eq $Name) {
            foreach ($value in @($prop.value)) {
                if ($null -ne $value) { $values.Add([string]$value) }
            }
        }
    }
    return ,$values
}

function Get-CompileDefinitionsFromCommands {
    param([string]$Ninja, [string]$BuildDir, [string]$RelativeTarget)
    $definitions = [Collections.Generic.List[object]]::new()
    $result = Invoke-CapturedTool -FilePath $Ninja -Arguments @('-C', $BuildDir, '-t', 'commands', $RelativeTarget)
    if ($result.ExitCode -ne 0) { return ,$definitions }
    foreach ($line in $result.Lines) {
        foreach ($match in [regex]::Matches($line, '-D([A-Za-z_][A-Za-z0-9_]*)=((?:"[^"]*")|(?:\S+))')) {
            $rawValue = $match.Groups[2].Value
            $escapedQuotes = '\"'
            if ($rawValue.StartsWith($escapedQuotes) -and $rawValue.EndsWith($escapedQuotes)) {
                $value = $rawValue.Substring(2, $rawValue.Length - 4)
            } else {
                $value = $rawValue.Trim('"')
            }
            $definitions.Add([pscustomobject]@{
                Name = $match.Groups[1].Value
                Value = $value
            })
        }
    }
    return ,$definitions
}

function Get-OutputSnapshot {
    param([string]$Path)
    $snapshot = [Collections.Generic.Dictionary[string,string]]::new([StringComparer]::OrdinalIgnoreCase)
    if (-not (Test-Path -LiteralPath $Path -PathType Container)) { return ,$snapshot }
    $rootFull = [IO.Path]::GetFullPath($Path).TrimEnd('\', '/')
    foreach ($item in @(Get-ChildItem -LiteralPath $Path -Recurse -File -Force -ErrorAction SilentlyContinue)) {
        $relative = $item.FullName.Substring($rootFull.Length).TrimStart('\', '/')
        $snapshot[$relative] = "$($item.Length):$($item.LastWriteTimeUtc.Ticks)"
    }
    return ,$snapshot
}

function Compare-OutputSnapshot {
    param($Before, $After)
    $added = 0; $changed = 0; $removed = 0
    foreach ($key in $After.Keys) {
        if (-not $Before.ContainsKey($key)) { $added++ }
        elseif ($Before[$key] -ne $After[$key]) { $changed++ }
    }
    foreach ($key in $Before.Keys) {
        if (-not $After.ContainsKey($key)) { $removed++ }
    }
    return [pscustomobject]@{
        Before = $Before.Count
        After = $After.Count
        Added = $added
        Changed = $changed
        Removed = $removed
    }
}

function Test-SafeOutputPath {
    param([string]$Path)
    if ([string]::IsNullOrWhiteSpace($Path)) { return $false }
    try { $full = [IO.Path]::GetFullPath($Path) } catch { return $false }
    $root = [IO.Path]::GetPathRoot($full)
    if ([string]::IsNullOrEmpty($root)) { return $false }
    $trimmedFull = $full.TrimEnd('\', '/')
    $trimmedRoot = $root.TrimEnd('\', '/')
    if ([string]::Equals($trimmedFull, $trimmedRoot, [StringComparison]::OrdinalIgnoreCase)) { return $false }
    return $true
}

function Get-ProjectRoot {
    param([string]$RepoRoot, [switch]$SourceTree)
    $candidate = [IO.Path]::GetFullPath($RepoRoot)
    while (-not [string]::IsNullOrWhiteSpace($candidate)) {
        $dotGit = Join-Path $candidate '.git'
        if (Test-Path -LiteralPath $dotGit -PathType Container) {
            return $candidate
        }
        if (Test-Path -LiteralPath $dotGit -PathType Leaf) {
            # A linked worktree keeps a .git file that points at the main
            # checkout, so the main checkout stays the single artifact root.
            if ($SourceTree) { return $candidate }
            $gitFile = [IO.File]::ReadAllText($dotGit).Trim()
            if ($gitFile -match '^gitdir:\s*(.+?)[/\\]\.git[/\\]worktrees[/\\]') {
                return [IO.Path]::GetFullPath($Matches[1])
            }
        }
        $parent = Split-Path -Parent $candidate
        if ([string]::IsNullOrWhiteSpace($parent) -or $parent -eq $candidate) { break }
        $candidate = $parent
    }
    return [IO.Path]::GetFullPath($RepoRoot)
}

function Test-PathUnderRoot {
    param([string]$Path, [string]$Root)
    if ([string]::IsNullOrWhiteSpace($Path)) { return $false }
    $full = [IO.Path]::GetFullPath($Path).TrimEnd('\', '/')
    $rootFull = [IO.Path]::GetFullPath($Root).TrimEnd('\', '/')
    if ([string]::Equals($full, $rootFull, [StringComparison]::OrdinalIgnoreCase)) { return $true }
    return $full.StartsWith($rootFull + '\', [StringComparison]::OrdinalIgnoreCase)
}

$projectRoot = Get-ProjectRoot -RepoRoot (Split-Path -Parent $PSScriptRoot)
$projectArtifactRoot = Join-Path $projectRoot '.tmp'
$projectTempRoot = Join-Path $projectArtifactRoot 'tmp'
$originalTemp = $env:TEMP
$originalTmp = $env:TMP
$env:TEMP = $projectTempRoot
$env:TMP = $projectTempRoot

function Test-NoCDrivePath {
    param([string]$Path)
    if ([string]::IsNullOrWhiteSpace($Path)) { return $true }
    try { $full = [IO.Path]::GetFullPath($Path) } catch { return $false }
    $normalized = [regex]::Replace($full, '^(?:\\\\\?\\|\\\\\.\\|//\?/|//\./)', '')
    $withoutDrive = $normalized -replace '^[A-Za-z]:', ''
    return -not $normalized.StartsWith('C:\', [StringComparison]::OrdinalIgnoreCase) -and
        -not $normalized.StartsWith('C:/', [StringComparison]::OrdinalIgnoreCase) -and
        -not $withoutDrive.StartsWith(':', [StringComparison]::Ordinal)
}

$mutex = $null
$acquired = $false
$wrapperExit = 1
try {
    New-Item -ItemType Directory -Force -Path $projectTempRoot | Out-Null
    # Build and test artifacts stay inside the project .tmp directory. An explicit
    # path pointing anywhere else is rejected before a directory or probe is
    # created, so nothing is written to C: or to another project location.
    foreach ($explicitPath in @(
            @{ Name = 'BuildDir'; Value = $BuildDir },
            @{ Name = 'OutputRoot'; Value = $OutputRoot })) {
        if ([string]::IsNullOrWhiteSpace($explicitPath.Value)) { continue }
        $resolvedPath = [IO.Path]::GetFullPath($explicitPath.Value)
        if (-not (Test-NoCDrivePath -Path $resolvedPath) -or
            -not (Test-PathUnderRoot -Path $resolvedPath -Root $projectArtifactRoot)) {
            throw ("{0} must stay under the project artifact root {1} (got {2}). Project build and test artifacts are not written outside the project .tmp directory; use a short path such as {1}\native-validation\build-d." -f $explicitPath.Name, $projectArtifactRoot, $resolvedPath)
        }
    }

    $sourceRoot = if ($SourceDir -eq '') { Split-Path -Parent $PSScriptRoot } else { $SourceDir }
    $sourceFull = [IO.Path]::GetFullPath($sourceRoot)
    if (-not (Test-Path -LiteralPath (Join-Path $sourceFull 'CMakeLists.txt') -PathType Leaf)) {
        throw "SourceDir does not contain CMakeLists.txt: $sourceFull"
    }
    $sourceArtifactRoot = Join-Path (Get-ProjectRoot -RepoRoot $sourceFull -SourceTree) '.tmp'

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
        if ($OutputRoot -eq '') { $artifactRoot = Join-Path $projectArtifactRoot 'native-validation' }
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
    if (Test-Path -LiteralPath $artifactRoot -PathType Leaf) {
        throw "Output root is a file, not a directory: $artifactRoot"
    }
    New-Item -ItemType Directory -Force -Path $artifactRoot | Out-Null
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

    $cachePath = Join-Path $BuildDir 'CMakeCache.txt'
    $needConfigure = -not (Test-Path -LiteralPath $cachePath -PathType Leaf)
    if (-not $needConfigure) {
        Assert-CacheSource -CachePath $cachePath -ExpectedSource $sourceFull
        if (-not [string]::IsNullOrWhiteSpace($ViceHookSdk)) {
            Assert-CacheSdk -CachePath $cachePath -ExpectedSdk $ViceHookSdk
        }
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
        $sdk = Get-ViceHookSdk -SourceFull $sourceFull -ExplicitSdk $ViceHookSdk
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
            throw "CMake reported object paths that cannot be safely placed under this build directory (Windows MAX_PATH). Use a short BuildDir under the project artifact root $projectArtifactRoot (for example $projectArtifactRoot\native-validation\build-d); see $configureLog"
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
    $requireSettingsMapping = Test-Path -LiteralPath (Join-Path $sourceFull 'native/settings/CMakeLists.txt') -PathType Leaf
    Assert-RealDepsMapping -DepsOutput @($depsAfter.Output -split "`r?`n") `
        -RulesPrefixBytes $rulesPrefixAfter -ProbedPrefixBytes $selectedProbeBytes `
        -SelectedCodePage $selectedCodePage -SummaryPath $summaryPath `
        -RequireSettingsMapping $requireSettingsMapping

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
    if (-not (Test-Path -LiteralPath $dumpbin -PathType Leaf)) {
        throw "dumpbin.exe not found next to cl.exe: $dumpbin; DLL ABI verification requires it."
    }
    $exportCache = @{}
    $importCache = @{}
    $queryCache = @{}
    $viceHookCoreAbi = @(
        'scriptRegister', 'scriptUnregister', 'scriptWait', 'unloadHandlerRegister',
        'getHookVersion', 'logLine')
    $hudLifecycleAbi = @(
        'LeonidaHudTestReset', 'LeonidaHudTestStart', 'LeonidaHudTestStopAndRelease',
        'LeonidaHudTestRelease', 'LeonidaHudTestExitCount', 'LeonidaHudTestDropOwner',
        'LeonidaHudTestDrawCount', 'LeonidaHudTestCommitCount',
        'LeonidaHudTestLineLayoutBuilds', 'LeonidaHudTestUseLargerText')
    Write-ResultLine -Path $summaryPath -Value 'dll_verification_stage=POST_BUILD'

    foreach ($test in $tests) {
        $command = @($test.command)
        if ($command.Count -eq 0) { throw "CTest test '$($test.name)' has an empty command." }
        $executable = [string]$command[0]
        if (-not (Test-Path -LiteralPath $executable -PathType Leaf)) {
            Write-ResultLine -Path $summaryPath -Value "ctest_host=MISSING test=$($test.name) path=$executable"
            throw "CTest test '$($test.name)' has missing command '$executable'."
        }

        $artifacts = [ordered]@{}
        $consumers = [Collections.Generic.List[string]]::new()
        $hostExecutables = [Collections.Generic.List[string]]::new()
        $addArtifact = {
            param([string]$Path, [string]$Source)
            if ([string]::IsNullOrWhiteSpace($Path)) { return }
            $full = [IO.Path]::GetFullPath($Path)
            $key = $full.ToLowerInvariant()
            if (-not $artifacts.Contains($key)) {
                $artifacts[$key] = [pscustomobject]@{
                    Path = $full
                    Sources = [Collections.Generic.List[string]]::new()
                }
            }
            if (-not $artifacts[$key].Sources.Contains($Source)) {
                $artifacts[$key].Sources.Add($Source)
            }
        }

        if ($executable -match '\.(exe|asi)$') { $consumers.Add($executable) }
        $executableRelative = Get-RelativeBuildPath -BuildDir $BuildDir -Path $executable
        if ($null -ne $executableRelative -and $executable -match '\.exe$') {
            $hostExecutables.Add($executable)
        }

        for ($argIndex = 1; $argIndex -lt $command.Count; $argIndex++) {
            $arg = [string]$command[$argIndex]
            $artifactPath = $null
            if ($arg -match '^-DVICEHOOK_DLL=(.+)$') {
                & $addArtifact $Matches[1] 'COMMAND_ARG'
                continue
            }
            if ($arg -match '^-D[^=]*=(.+\.(exe|dll|asi))$') {
                $artifactPath = $Matches[1]
            } elseif ($arg -match '^(.+\.(dll|asi|exe))$') {
                $artifactPath = $Matches[1]
            }
            if ($null -ne $artifactPath) {
                & $addArtifact $artifactPath 'COMMAND_ARG'
                if ($artifactPath -match '\.(exe|asi)$') { $consumers.Add($artifactPath) }
                $relative = Get-RelativeBuildPath -BuildDir $BuildDir -Path $artifactPath
                if ($null -ne $relative -and $artifactPath -match '\.exe$') {
                    $hostExecutables.Add($artifactPath)
                }
            }
        }

        $pathModificationCandidates = [Collections.Generic.List[object]]::new()
        foreach ($mod in (Get-CTestPropertyValues -Test $test -Name 'ENVIRONMENT_MODIFICATION')) {
            if ($mod -match '^PATH=(?:path_list_prepend|path_list_append):(.+)$') {
                foreach ($dir in ($Matches[1] -split ';')) {
                    $trimmedDir = $dir.Trim().Trim('"')
                    if ([string]::IsNullOrWhiteSpace($trimmedDir)) { continue }
                    $pathModificationCandidates.Add([pscustomobject]@{
                        Path = (Join-Path $trimmedDir 'ViceHook.dll')
                        Source = 'ENVIRONMENT_MODIFICATION'
                    })
                }
            }
        }

        foreach ($hostExe in @($hostExecutables | Select-Object -Unique)) {
            $relative = Get-RelativeBuildPath -BuildDir $BuildDir -Path $hostExe
            if ($null -eq $relative) { continue }
            $cacheKey = $relative.ToLowerInvariant()
            if (-not $queryCache.ContainsKey($cacheKey)) {
                $queryCache[$cacheKey] = Get-NinjaQueryDependencies -Ninja $Ninja -BuildDir $BuildDir -RelativeTarget $relative
            }
            $query = $queryCache[$cacheKey]
            if ($query.ExitCode -ne 0) {
                Write-ResultLine -Path $summaryPath -Value "ninja_query=FAIL test=$($test.name) target=$relative exit=$($query.ExitCode)"
                throw "ninja -t query failed for selected test host '$relative' with exit $($query.ExitCode)."
            }
            foreach ($dependency in $query.Dependencies) {
                $depPath = if ([IO.Path]::IsPathRooted($dependency)) {
                    $dependency
                } else {
                    Join-Path $BuildDir ($dependency -replace '/', '\')
                }
                & $addArtifact $depPath 'NINJA_QUERY'
            }
        }

        $requiredViceHookImports = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
        foreach ($consumer in @($consumers | Select-Object -Unique)) {
            if (-not (Test-Path -LiteralPath $consumer -PathType Leaf)) { continue }
            $imported = Get-ImportedSymbolsFromDll -Dumpbin $dumpbin -BinaryPath $consumer `
                -DllName 'ViceHook.dll' -ImportCache $importCache
            foreach ($name in $imported) { [void]$requiredViceHookImports.Add($name) }
            if ($imported.Count -gt 0 -and $consumer -match '\.exe$') {
                $sibling = Join-Path (Split-Path -Parent $consumer) 'ViceHook.dll'
                if (Test-Path -LiteralPath $sibling -PathType Leaf) {
                    & $addArtifact $sibling 'SIBLING_IMPORT'
                }
            }
        }
        foreach ($candidate in $pathModificationCandidates) {
            if (Test-Path -LiteralPath $candidate.Path -PathType Leaf) {
                & $addArtifact $candidate.Path $candidate.Source
            }
        }

        $viceHookCandidates = [Collections.Generic.List[object]]::new()
        foreach ($artifact in @($artifacts.Values)) {
            $sourceText = ($artifact.Sources -join ',')
            if (-not (Test-Path -LiteralPath $artifact.Path -PathType Leaf)) {
                Write-ResultLine -Path $summaryPath -Value "test_dll=MISSING test=$($test.name) path=$($artifact.Path) source=$sourceText"
                throw "Selected test '$($test.name)' depends on missing binary '$($artifact.Path)' (source=$sourceText). Restore the same-source build output; do not copy an unverified DLL."
            }
            $baseName = [IO.Path]::GetFileName($artifact.Path)
            $bytes = (Get-Item -LiteralPath $artifact.Path).Length
            if ([string]::Equals($baseName, 'ViceHook.dll', [StringComparison]::OrdinalIgnoreCase)) {
                $viceHookCandidates.Add($artifact)
                $required = [Collections.Generic.HashSet[string]]::new([StringComparer]::Ordinal)
                foreach ($name in $viceHookCoreAbi) { [void]$required.Add($name) }
                foreach ($name in $requiredViceHookImports) { [void]$required.Add($name) }
                $key = $artifact.Path.ToLowerInvariant()
                if (-not $exportCache.ContainsKey($key)) {
                    $exportCache[$key] = Get-PeExportNames -Dumpbin $dumpbin -DllPath $artifact.Path
                }
                $exportInfo = $exportCache[$key]
                $missing = @($required | Where-Object { -not $exportInfo.Names.Contains($_) } | Sort-Object)
                if ($exportInfo.ExitCode -ne 0 -or $missing.Count -gt 0) {
                    Write-ResultLine -Path $summaryPath -Value (
                        "test_dll=UNVERIFIED test=$($test.name) path=$($artifact.Path) source=$sourceText " +
                        "abi=ViceHook dumpbin_exit=$($exportInfo.ExitCode) required=$($required.Count) missing=$($missing -join ',')")
                    throw "ViceHook DLL does not export the required ABI symbols: $($artifact.Path) (missing: $($missing -join ', '))"
                }
                Write-ResultLine -Path $summaryPath -Value (
                    "test_dll=OK test=$($test.name) path=$($artifact.Path) source=$sourceText bytes=$bytes " +
                    "abi=ViceHook required=$($required.Count) exports=$($exportInfo.Names.Count)")
            } elseif ([string]::Equals($baseName, 'leonidaradio_hud_lifecycle_dll.dll', [StringComparison]::OrdinalIgnoreCase)) {
                $key = $artifact.Path.ToLowerInvariant()
                if (-not $exportCache.ContainsKey($key)) {
                    $exportCache[$key] = Get-PeExportNames -Dumpbin $dumpbin -DllPath $artifact.Path
                }
                $exportInfo = $exportCache[$key]
                $missing = @($hudLifecycleAbi | Where-Object { -not $exportInfo.Names.Contains($_) } | Sort-Object)
                if ($exportInfo.ExitCode -ne 0 -or $missing.Count -gt 0) {
                    Write-ResultLine -Path $summaryPath -Value (
                        "test_dll=UNVERIFIED test=$($test.name) path=$($artifact.Path) source=$sourceText " +
                        "abi=HudLifecycle dumpbin_exit=$($exportInfo.ExitCode) required=$($hudLifecycleAbi.Count) missing=$($missing -join ',')")
                    throw "Dynamic HUD DLL does not export the required ABI symbols: $($artifact.Path) (missing: $($missing -join ', '))"
                }
                Write-ResultLine -Path $summaryPath -Value (
                    "test_dll=OK test=$($test.name) path=$($artifact.Path) source=$sourceText bytes=$bytes " +
                    "abi=HudLifecycle required=$($hudLifecycleAbi.Count) exports=$($exportInfo.Names.Count)")
            } else {
                Write-ResultLine -Path $summaryPath -Value "test_dll=OK test=$($test.name) path=$($artifact.Path) source=$sourceText bytes=$bytes"
            }
        }

        foreach ($candidate in $pathModificationCandidates) {
            if (Test-Path -LiteralPath $candidate.Path -PathType Leaf) { continue }
            if ($viceHookCandidates.Count -eq 0 -and $requiredViceHookImports.Count -gt 0) {
                Write-ResultLine -Path $summaryPath -Value "test_dll=MISSING test=$($test.name) path=$($candidate.Path) source=$($candidate.Source)"
                throw "Selected test '$($test.name)' needs ViceHook.dll from $($candidate.Source) but it is missing after build: $($candidate.Path)"
            }
            Write-ResultLine -Path $summaryPath -Value "test_dll=PENDING_GENERATION test=$($test.name) path=$($candidate.Path) source=$($candidate.Source)"
        }
        if ($requiredViceHookImports.Count -gt 0 -and $viceHookCandidates.Count -eq 0) {
            Write-ResultLine -Path $summaryPath -Value "test_dll=MISSING test=$($test.name) reason=NO_VICEHOOK_CANDIDATE imports=$($requiredViceHookImports.Count)"
            throw "Selected test '$($test.name)' imports ViceHook.dll but no built ViceHook candidate was found."
        }
        Write-ResultLine -Path $summaryPath -Value "ctest_host=OK test=$($test.name) command=$executable"
    }

    $testOutputDir = Join-Path $BuildDir 'test-output'
    $outputDirectories = [ordered]@{}
    $addOutputDirectory = {
        param([string]$Path, [string]$Source)
        if ([string]::IsNullOrWhiteSpace($Path)) { return }
        $trimmed = $Path.Trim().Trim('"')
        if ([string]::IsNullOrWhiteSpace($trimmed)) { return }
        if (-not [IO.Path]::IsPathRooted($trimmed)) {
            $trimmed = Join-Path $BuildDir $trimmed
        }
        $full = [IO.Path]::GetFullPath($trimmed)
        $key = $full.ToLowerInvariant()
        if (-not $outputDirectories.Contains($key)) {
            $outputDirectories[$key] = [pscustomobject]@{
                Path = $full
                Sources = [Collections.Generic.List[string]]::new()
            }
        }
        if (-not $outputDirectories[$key].Sources.Contains($Source)) {
            $outputDirectories[$key].Sources.Add($Source)
        }
    }
    & $addOutputDirectory $testOutputDir 'DEFAULT'
    $compileDefCache = @{}
    foreach ($test in $tests) {
        $workingDirectory = $BuildDir
        $workingValues = Get-CTestPropertyValues -Test $test -Name 'WORKING_DIRECTORY'
        if ($workingValues.Count -gt 0 -and -not [string]::IsNullOrWhiteSpace($workingValues[0])) {
            $workingDirectory = [string]$workingValues[0]
        }
        foreach ($envValue in (Get-CTestPropertyValues -Test $test -Name 'ENVIRONMENT')) {
            foreach ($assignment in ($envValue -split ';')) {
                if ($assignment -match '^([^=]+)=(.*)$') {
                    $name = $Matches[1].Trim()
                    $value = $Matches[2].Trim().Trim('"')
                    if ($name -match '(?i)(OUTPUT_DIR|OUTPUT_ROOT|TEMP_ROOT)$' -and -not [string]::IsNullOrWhiteSpace($value)) {
                        $resolved = if ([IO.Path]::IsPathRooted($value)) { $value } else { Join-Path $workingDirectory $value }
                        & $addOutputDirectory $resolved "ENVIRONMENT:$($test.name):$name"
                    }
                }
            }
        }
        foreach ($modValue in (Get-CTestPropertyValues -Test $test -Name 'ENVIRONMENT_MODIFICATION')) {
            if ($modValue -match '^([^=]+)=(?:set|string_append|string_prepend):(.*)$') {
                $name = $Matches[1].Trim()
                $value = $Matches[2].Trim().Trim('"')
                if ($name -match '(?i)(OUTPUT_DIR|OUTPUT_ROOT|TEMP_ROOT)$' -and -not [string]::IsNullOrWhiteSpace($value)) {
                    $resolved = if ([IO.Path]::IsPathRooted($value)) { $value } else { Join-Path $workingDirectory $value }
                    & $addOutputDirectory $resolved "ENVIRONMENT_MODIFICATION:$($test.name):$name"
                }
            }
        }
        # The lifecycle launcher passes its output directory as a command argument
        # ("-DTEST_DIRECTORY=<path>"), so it is an output candidate without ENVIRONMENT.
        foreach ($commandArg in @($test.command | Select-Object -Skip 1)) {
            $argText = [string]$commandArg
            if ($argText -match '^-DTEST_DIRECTORY=(.+)$') {
                $value = $Matches[1].Trim().Trim('"')
                if (-not [string]::IsNullOrWhiteSpace($value)) {
                    $resolved = if ([IO.Path]::IsPathRooted($value)) { $value } else { Join-Path $workingDirectory $value }
                    & $addOutputDirectory $resolved "COMMAND_ARG:$($test.name):TEST_DIRECTORY"
                }
            }
        }
        $hostExes = [Collections.Generic.List[string]]::new()
        $command = @($test.command)
        if ($command.Count -gt 0) {
            $first = [string]$command[0]
            $rel = Get-RelativeBuildPath -BuildDir $BuildDir -Path $first
            if ($null -ne $rel -and $first -match '\.exe$') { $hostExes.Add($first) }
            for ($argIndex = 1; $argIndex -lt $command.Count; $argIndex++) {
                $arg = [string]$command[$argIndex]
                if ($arg -match '^-D[^=]*=(.+\.exe)$') {
                    $candidate = $Matches[1]
                    $rel = Get-RelativeBuildPath -BuildDir $BuildDir -Path $candidate
                    if ($null -ne $rel) { $hostExes.Add($candidate) }
                }
            }
        }
        foreach ($hostExe in @($hostExes | Select-Object -Unique)) {
            $relative = Get-RelativeBuildPath -BuildDir $BuildDir -Path $hostExe
            if ($null -eq $relative) { continue }
            $cacheKey = $relative.ToLowerInvariant()
            if (-not $compileDefCache.ContainsKey($cacheKey)) {
                $compileDefCache[$cacheKey] = Get-CompileDefinitionsFromCommands -Ninja $Ninja -BuildDir $BuildDir -RelativeTarget $relative
            }
            foreach ($definition in $compileDefCache[$cacheKey]) {
                if ($definition.Name -match '(?i)(OUTPUT_DIR|OUTPUT_ROOT|TEMP_ROOT)$' -and -not [string]::IsNullOrWhiteSpace($definition.Value)) {
                    $value = $definition.Value.Trim().Trim('"')
                    $resolved = if ([IO.Path]::IsPathRooted($value)) { $value } else { Join-Path $BuildDir $value }
                    & $addOutputDirectory $resolved "COMPILE_DEFINITION:$($test.name):$($definition.Name)"
                }
            }
        }
    }

    $outputEntries = @($outputDirectories.Values | Sort-Object Path)
    foreach ($entry in $outputEntries) {
        $sourceText = ($entry.Sources -join ',')
        Write-ResultLine -Path $summaryPath -Value "output_dir=$($entry.Path) source=$sourceText"
        if (-not (Test-NoCDrivePath -Path $entry.Path)) {
            Write-ResultLine -Path $summaryPath -Value "writable_output_dir=FAIL path=$($entry.Path) source=$sourceText reason=OUTSIDE_PROJECT_ARTIFACT_ROOT"
            Write-ResultLine -Path $summaryPath -Value "ctest_not_run=OUTPUT_PREFLIGHT_FAILED reason=OUTSIDE_PROJECT_ARTIFACT_ROOT path=$($entry.Path)"
            throw "Output directory is on C: and is not allowed: $($entry.Path) (source=$sourceText)"
        }
        if (-not (Test-SafeOutputPath -Path $entry.Path)) {
            Write-ResultLine -Path $summaryPath -Value "writable_output_dir=FAIL path=$($entry.Path) source=$sourceText reason=UNSAFE_TARGET"
            Write-ResultLine -Path $summaryPath -Value "ctest_not_run=OUTPUT_PREFLIGHT_FAILED reason=UNSAFE_TARGET path=$($entry.Path)"
            throw "Output directory target is not a safe directory path: $($entry.Path) (source=$sourceText)"
        }
        if (-not (Test-PathUnderRoot -Path $entry.Path -Root $projectArtifactRoot) -and
            -not (Test-PathUnderRoot -Path $entry.Path -Root $sourceArtifactRoot)) {
            Write-ResultLine -Path $summaryPath -Value "writable_output_dir=FAIL path=$($entry.Path) source=$sourceText reason=OUTSIDE_PROJECT_ARTIFACT_ROOT"
            Write-ResultLine -Path $summaryPath -Value "ctest_not_run=OUTPUT_PREFLIGHT_FAILED reason=OUTSIDE_PROJECT_ARTIFACT_ROOT path=$($entry.Path)"
            throw "Output directory is outside the project artifact root: $($entry.Path) (source=$sourceText)"
        }
        if (Test-Path -LiteralPath $entry.Path -PathType Leaf) {
            Write-ResultLine -Path $summaryPath -Value "writable_output_dir=FAIL path=$($entry.Path) source=$sourceText reason=NOT_A_DIRECTORY"
            Write-ResultLine -Path $summaryPath -Value "ctest_not_run=OUTPUT_PREFLIGHT_FAILED reason=NOT_A_DIRECTORY path=$($entry.Path)"
            throw "Output directory path exists as a file, not a directory: $($entry.Path) (source=$sourceText)"
        }
        New-Item -ItemType Directory -Force -Path $entry.Path | Out-Null
        if (-not (Test-WritableDirectory -Path $entry.Path)) {
            Write-ResultLine -Path $summaryPath -Value "writable_output_dir=FAIL path=$($entry.Path) source=$sourceText reason=NOT_WRITABLE"
            Write-ResultLine -Path $summaryPath -Value "ctest_not_run=OUTPUT_PREFLIGHT_FAILED reason=NOT_WRITABLE path=$($entry.Path)"
            throw "Output directory is not writable: $($entry.Path) (source=$sourceText)"
        }
        Write-ResultLine -Path $summaryPath -Value "writable_output_dir=OK path=$($entry.Path) source=$sourceText"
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

    $env:LEONIDARADIO_TEST_OUTPUT_DIR = $testOutputDir
    $roundSnapshots = @{}
    $wrapperExit = 0
    for ($round = 1; $round -le $Repeat; $round++) {
        foreach ($entry in $outputEntries) {
            $roundSnapshots[$entry.Path] = Get-OutputSnapshot -Path $entry.Path
        }
        $ctestLog = Join-Path $runDir ("ctest-round$round.log")
        $ctestArgs = @('--test-dir', $BuildDir, '-j', '1', '--output-on-failure')
        if ($CTestRegex -ne '') { $ctestArgs += @('-R', $CTestRegex) }
        $ctestResult = Invoke-Tool -FilePath $CTest -Arguments $ctestArgs -LogPath $ctestLog
        $counts = Get-CTestCounts -Output ([IO.File]::ReadAllText($ctestLog, [Text.Encoding]::UTF8))
        $ctestExit = [int]$ctestResult.ExitCode
        $outcome = Get-CTestRoundOutcome -CtestExit $ctestExit -SelectedCount $tests.Count -Counts $counts
        Write-ResultLine -Path $summaryPath -Value (
            "ctest_round=$round status=$($outcome.Status) exit=$ctestExit wrapper_exit=$($outcome.WrapperExit) " +
            "discovered=$($counts.Discovered) executed=$($counts.Executed) selected=$($tests.Count) " +
            "P=$($counts.Passed) F=$($counts.Failed) S=$($counts.Skipped) " +
            "NotRun=$($counts.NotRun) Timeout=$($counts.Timeout) total_mismatch=$($outcome.TotalMismatch) " +
            "missing=$($outcome.Missing) log=$ctestLog")
        Write-Output (
            "round=$round status=$($outcome.Status) exit=$ctestExit wrapper_exit=$($outcome.WrapperExit) " +
            "discovered=$($counts.Discovered) executed=$($counts.Executed) P=$($counts.Passed) F=$($counts.Failed) " +
            "S=$($counts.Skipped) NotRun=$($counts.NotRun) Timeout=$($counts.Timeout) total_mismatch=$($outcome.TotalMismatch)")
        foreach ($entry in $outputEntries) {
            $before = $roundSnapshots[$entry.Path]
            $after = Get-OutputSnapshot -Path $entry.Path
            $diff = Compare-OutputSnapshot -Before $before -After $after
            Write-ResultLine -Path $summaryPath -Value (
                "output_residue round=$round path=$($entry.Path) added=$($diff.Added) changed=$($diff.Changed) " +
                "removed=$($diff.Removed) before=$($diff.Before) after=$($diff.After)")
        }
        if ($outcome.WrapperExit -ne 0) {
            $wrapperExit = $outcome.WrapperExit
            break
        }
    }
    Write-ResultLine -Path $summaryPath -Value "wrapper_exit=$wrapperExit"
} finally {
    if ($acquired -and $null -ne $mutex) { $mutex.ReleaseMutex() }
    if ($null -ne $mutex) { $mutex.Dispose() }
    $env:TEMP = $originalTemp
    $env:TMP = $originalTmp
}
exit $wrapperExit
