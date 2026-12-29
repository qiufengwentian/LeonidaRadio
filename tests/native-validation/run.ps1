[CmdletBinding()]
param(
    [string]$ScriptPath = ''
)

$ErrorActionPreference = 'Stop'

$repoRoot = [IO.Path]::GetFullPath((Join-Path $PSScriptRoot '..\..'))
if ($ScriptPath -eq '') {
    $ScriptPath = Join-Path $repoRoot 'scripts\test-native.ps1'
}
$ScriptPath = [IO.Path]::GetFullPath($ScriptPath)
$powershell = 'C:\Windows\System32\WindowsPowerShell\v1.0\powershell.exe'
$versionDll = 'C:\Windows\System32\version.dll'

# Keep the build root short: CMake's 250-character object path budget is tight
# under the long worktree path on Windows.
$runTag = [Guid]::NewGuid().ToString('N').Substring(0, 8)
$tempBase = [IO.Path]::GetTempPath()
if ($tempBase.Length -gt 48) { $tempBase = 'C:\' }
$runRoot = Join-Path $tempBase ('nvcf-' + $runTag)
$sourceDir = Join-Path $runRoot 'source'

New-Item -ItemType Directory -Force -Path $sourceDir | Out-Null
Copy-Item -Path (Join-Path $PSScriptRoot 'fixture\*') -Destination $sourceDir -Recurse -Force

$badDir = Join-Path $sourceDir '.tmp\bad'
$pathBadDir = Join-Path $sourceDir '.tmp\path-bad'
New-Item -ItemType Directory -Force -Path $badDir, $pathBadDir | Out-Null
Copy-Item -LiteralPath $versionDll -Destination (Join-Path $badDir 'ViceHook.dll') -Force
Copy-Item -LiteralPath $versionDll -Destination (Join-Path $pathBadDir 'ViceHook.dll') -Force
[IO.File]::WriteAllText((Join-Path $sourceDir '.tmp\blocked-output'), 'blocked')
[IO.File]::WriteAllText((Join-Path $sourceDir '.tmp\blocked-compiled-output'), 'blocked')
[IO.File]::WriteAllText((Join-Path $sourceDir '.tmp\blocked-command-output'), 'blocked')
$fixtureSdk = Join-Path $sourceDir '.tmp\vicehook-v0.33.0\SDK'
New-Item -ItemType Directory -Force -Path (Join-Path $fixtureSdk 'inc'), (Join-Path $fixtureSdk 'lib') | Out-Null
[IO.File]::WriteAllText((Join-Path $fixtureSdk 'inc\main.h'), '')
[IO.File]::WriteAllText((Join-Path $fixtureSdk 'lib\ViceHook.lib'), '')

$script:Failures = [Collections.Generic.List[string]]::new()

function Check-Condition {
    param([bool]$Condition, [string]$Message)
    if ($Condition) {
        Write-Output "PASS: $Message"
    } else {
        $script:Failures.Add($Message)
        Write-Output "FAIL: $Message"
    }
}

function Invoke-ValidationScript {
    param(
        [string[]]$Arguments,
        [hashtable]$EnvironmentOverrides = @{}
    )
    $previous = @{}
    foreach ($name in $EnvironmentOverrides.Keys) {
        $previous[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
        [Environment]::SetEnvironmentVariable($name, $EnvironmentOverrides[$name], 'Process')
    }
    $lines = [Collections.Generic.List[string]]::new()
    $oldErrorPreference = $ErrorActionPreference
    $ErrorActionPreference = 'Continue'
    try {
        & $powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File $ScriptPath @Arguments 2>&1 |
            ForEach-Object { $lines.Add([string]$_) }
        $exitCode = [int]$LASTEXITCODE
    } finally {
        $ErrorActionPreference = $oldErrorPreference
        foreach ($name in $EnvironmentOverrides.Keys) {
            [Environment]::SetEnvironmentVariable($name, $previous[$name], 'Process')
        }
    }
    return [pscustomobject]@{
        ExitCode = $exitCode
        Output = @($lines)
    }
}

function Get-SingleSummary {
    param([string]$ArtifactRoot)
    if (-not (Test-Path -LiteralPath $ArtifactRoot -PathType Container)) { return $null }
    $runs = @(Get-ChildItem -LiteralPath $ArtifactRoot -Directory -Filter 'validation-*' -ErrorAction SilentlyContinue)
    if ($runs.Count -ne 1) { return $null }
    $summary = Join-Path $runs[0].FullName 'summary.txt'
    if (-not (Test-Path -LiteralPath $summary -PathType Leaf)) { return $null }
    return [pscustomobject]@{
        RunDirectory = $runs[0].FullName
        SummaryPath = $summary
        Text = [IO.File]::ReadAllText($summary, [Text.Encoding]::UTF8)
    }
}

function New-OutputRoot {
    param([string]$Name)
    $path = Join-Path $runRoot $Name
    New-Item -ItemType Directory -Force -Path $path | Out-Null
    return $path
}

Write-Output "run_root=$runRoot"
Write-Output "script=$ScriptPath"

# 1. Public CLI with default OutputRoot/BuildDir and a fresh TEMP.
$defaultTemp = New-OutputRoot 'default-temp'
$defaultResult = Invoke-ValidationScript -Arguments @(
    '-SourceDir', $sourceDir,
    '-CTestRegex', '^pass$'
) -EnvironmentOverrides @{ TEMP = $defaultTemp; TMP = $defaultTemp }
$defaultArtifact = Join-Path $defaultTemp 'leonidaradio-native-validation'
$defaultSummary = Get-SingleSummary -ArtifactRoot $defaultArtifact
Check-Condition ($defaultResult.ExitCode -eq 0 -and $null -ne $defaultSummary -and
    $defaultSummary.Text -match 'configure=OK' -and
    $defaultSummary.Text -match 'ctest_round=1 status=PASS_WITH_EXACT_COUNTS exit=0 wrapper_exit=0 .*P=1 F=0 S=0 NotRun=0 Timeout=0') `
    'default OutputRoot/BuildDir creates directories and completes exact pass'
$buildDir = ''
if ($null -ne $defaultSummary -and $defaultSummary.Text -match '(?m)^build_dir=(.+)$') {
    $buildDir = $Matches[1].Trim()
}
Check-Condition (-not [string]::IsNullOrWhiteSpace($buildDir) -and (Test-Path -LiteralPath $buildDir -PathType Container)) `
    'default build directory was created'

# 2. Incremental reuse of the same cache.
$incrementalOut = New-OutputRoot 'out-incremental'
$incrementalResult = Invoke-ValidationScript -Arguments @(
    '-SourceDir', $sourceDir,
    '-BuildDir', $buildDir,
    '-OutputRoot', $incrementalOut,
    '-CTestRegex', '^pass$'
)
$incrementalSummary = Get-SingleSummary -ArtifactRoot $incrementalOut
Check-Condition ($incrementalResult.ExitCode -eq 0 -and $null -ne $incrementalSummary -and
    $incrementalSummary.Text -match 'configure=REUSED_EXISTING_CACHE' -and
    $incrementalSummary.Text -match 'ctest_round=1 status=PASS_WITH_EXACT_COUNTS') `
    'incremental run reuses existing cache and completes exact pass'

# 3. Repeat=2 on a test that really writes into its CTest ENVIRONMENT output dir.
$repeatOut = New-OutputRoot 'out-repeat'
$repeatResult = Invoke-ValidationScript -Arguments @(
    '-SourceDir', $sourceDir,
    '-BuildDir', $buildDir,
    '-OutputRoot', $repeatOut,
    '-CTestRegex', '^write-output$',
    '-Repeat', '2'
)
$repeatSummary = Get-SingleSummary -ArtifactRoot $repeatOut
$repeatLines = if ($null -ne $repeatSummary) {
    @($repeatSummary.Text -split "`r?`n" | Where-Object { $_ -match '^ctest_round=' })
} else { @() }
Check-Condition ($repeatResult.ExitCode -eq 0 -and $repeatLines.Count -eq 2 -and
    @($repeatLines | Where-Object { $_ -match 'status=PASS_WITH_EXACT_COUNTS.*P=1' }).Count -eq 2) `
    'Repeat=2 write-output reports two exact passing rounds'
Check-Condition ($null -ne $repeatSummary -and
    $repeatSummary.Text -match 'output_residue round=1 .*added=1 .*after=1' -and
    $repeatSummary.Text -match 'output_residue round=2 .*changed=1 .*after=1') `
    'Repeat=2 records real output residue before/after each round'
$writtenLog = Join-Path $sourceDir '.tmp\write-output\rounds.log'
$writtenCount = if (Test-Path -LiteralPath $writtenLog -PathType Leaf) {
    @([IO.File]::ReadAllLines($writtenLog)).Count
} else { 0 }
Check-Condition ($writtenCount -eq 2) 'write-output test actually wrote twice'

# 4. Empty selection remains explicit.
$emptyOut = New-OutputRoot 'out-empty'
$emptyResult = Invoke-ValidationScript -Arguments @(
    '-SourceDir', $sourceDir,
    '-BuildDir', $buildDir,
    '-OutputRoot', $emptyOut,
    '-CTestRegex', '^no-such-test$'
)
$emptySummary = Get-SingleSummary -ArtifactRoot $emptyOut
Check-Condition ($emptyResult.ExitCode -eq 1 -and $null -ne $emptySummary -and
    $emptySummary.Text -match 'ctest_selection=EMPTY') `
    'empty CTest selection fails explicitly'

# 5. Renamed version.dll is rejected both as a command argument and via PATH.
$badDllOut = New-OutputRoot 'out-bad-dll'
$badDllResult = Invoke-ValidationScript -Arguments @(
    '-SourceDir', $sourceDir,
    '-BuildDir', $buildDir,
    '-OutputRoot', $badDllOut,
    '-CTestRegex', '^bad-vicehook$'
)
$badDllSummary = Get-SingleSummary -ArtifactRoot $badDllOut
Check-Condition ($badDllResult.ExitCode -eq 1 -and $null -ne $badDllSummary -and
    $badDllSummary.Text -match 'test_dll=UNVERIFIED' -and
    $badDllSummary.Text -notmatch 'ctest_round=') `
    'renamed version.dll command argument is rejected by export ABI check'

$pathDllOut = New-OutputRoot 'out-path-dll'
$pathDllResult = Invoke-ValidationScript -Arguments @(
    '-SourceDir', $sourceDir,
    '-BuildDir', $buildDir,
    '-OutputRoot', $pathDllOut,
    '-CTestRegex', '^path-vicehook$'
)
$pathDllSummary = Get-SingleSummary -ArtifactRoot $pathDllOut
Check-Condition ($pathDllResult.ExitCode -eq 1 -and $null -ne $pathDllSummary -and
    $pathDllSummary.Text -match 'test_dll=UNVERIFIED' -and
    $pathDllSummary.Text -match 'source=ENVIRONMENT_MODIFICATION' -and
    $pathDllSummary.Text -notmatch 'ctest_round=') `
    'renamed version.dll via ENVIRONMENT_MODIFICATION PATH is rejected'

# 6. CTest ENVIRONMENT and compile-definition output overrides are preflighted.
$envOutputOut = New-OutputRoot 'out-env-output'
$envOutputResult = Invoke-ValidationScript -Arguments @(
    '-SourceDir', $sourceDir,
    '-BuildDir', $buildDir,
    '-OutputRoot', $envOutputOut,
    '-CTestRegex', '^env-output-blocked$'
)
$envOutputSummary = Get-SingleSummary -ArtifactRoot $envOutputOut
Check-Condition ($envOutputResult.ExitCode -eq 1 -and $null -ne $envOutputSummary -and
    $envOutputSummary.Text -match 'writable_output_dir=FAIL' -and
    $envOutputSummary.Text -match 'blocked-output' -and
    $envOutputSummary.Text -notmatch 'ctest_round=') `
    'CTest ENVIRONMENT output override is preflighted'

$compiledOutputOut = New-OutputRoot 'out-compiled-output'
$compiledOutputResult = Invoke-ValidationScript -Arguments @(
    '-SourceDir', $sourceDir,
    '-BuildDir', $buildDir,
    '-OutputRoot', $compiledOutputOut,
    '-CTestRegex', '^compiled-output-blocked$'
)
$compiledOutputSummary = Get-SingleSummary -ArtifactRoot $compiledOutputOut
Check-Condition ($compiledOutputResult.ExitCode -eq 1 -and $null -ne $compiledOutputSummary -and
    $compiledOutputSummary.Text -match 'writable_output_dir=FAIL' -and
    $compiledOutputSummary.Text -match 'blocked-compiled-output' -and
    $compiledOutputSummary.Text -notmatch 'ctest_round=') `
    'compile-definition output override is preflighted'

# 7. CTest command -DTEST_DIRECTORY output arguments are preflighted and executed.
$commandBlockedOut = New-OutputRoot 'out-command-blocked'
$commandBlockedResult = Invoke-ValidationScript -Arguments @(
    '-SourceDir', $sourceDir,
    '-BuildDir', $buildDir,
    '-OutputRoot', $commandBlockedOut,
    '-CTestRegex', '^command-output-blocked$'
)
$commandBlockedSummary = Get-SingleSummary -ArtifactRoot $commandBlockedOut
Check-Condition ($commandBlockedResult.ExitCode -eq 1 -and $null -ne $commandBlockedSummary -and
    $commandBlockedSummary.Text -match 'writable_output_dir=FAIL.*blocked-command-output.*reason=NOT_A_DIRECTORY' -and
    $commandBlockedSummary.Text -match 'ctest_not_run=' -and
    $commandBlockedSummary.Text -notmatch 'ctest_round=') `
    'CTest command -DTEST_DIRECTORY output override is preflighted before CTest runs'

$commandWrittenOut = New-OutputRoot 'out-command-written'
$commandWrittenResult = Invoke-ValidationScript -Arguments @(
    '-SourceDir', $sourceDir,
    '-BuildDir', $buildDir,
    '-OutputRoot', $commandWrittenOut,
    '-CTestRegex', '^command-output-written$'
)
$commandWrittenSummary = Get-SingleSummary -ArtifactRoot $commandWrittenOut
Check-Condition ($commandWrittenResult.ExitCode -eq 0 -and $null -ne $commandWrittenSummary -and
    $commandWrittenSummary.Text -match 'output_dir=.+[\\/]command-output source=COMMAND_ARG:command-output-written:TEST_DIRECTORY' -and
    $commandWrittenSummary.Text -match 'ctest_round=1 status=PASS_WITH_EXACT_COUNTS exit=0 wrapper_exit=0 .*P=1 F=0 S=0 NotRun=0 Timeout=0' -and
    $commandWrittenSummary.Text -match 'output_residue round=1 path=.+[\\/]command-output added=1 .*after=1') `
    'CTest command -DTEST_DIRECTORY output directory is written and tracked as residue'
$commandWrittenLog = Join-Path $sourceDir '.tmp\command-output\rounds.log'
$commandWrittenCount = if (Test-Path -LiteralPath $commandWrittenLog -PathType Leaf) {
    @([IO.File]::ReadAllLines($commandWrittenLog)).Count
} else { 0 }
Check-Condition ($commandWrittenCount -eq 1) 'command -DTEST_DIRECTORY test actually wrote once'

# 8. Dynamic HUD DLL is discovered from the Ninja graph and ABI-verified.
$dynamicOut = New-OutputRoot 'out-dynamic'
$dynamicResult = Invoke-ValidationScript -Arguments @(
    '-SourceDir', $sourceDir,
    '-BuildDir', $buildDir,
    '-OutputRoot', $dynamicOut,
    '-CTestRegex', '^dynamic-hud$'
)
$dynamicSummary = Get-SingleSummary -ArtifactRoot $dynamicOut
Check-Condition ($dynamicResult.ExitCode -eq 0 -and $null -ne $dynamicSummary -and
    $dynamicSummary.Text -match 'test_dll=OK.*leonidaradio_hud_lifecycle_dll\.dll.*abi=HudLifecycle' -and
    $dynamicSummary.Text -match 'ctest_round=1 status=PASS_WITH_EXACT_COUNTS') `
    'dynamic HUD fixture is discovered and its exports are verified'

$dynamicDll = Join-Path $buildDir 'leonidaradio_hud_lifecycle_dll.dll'
if (Test-Path -LiteralPath $dynamicDll -PathType Leaf) {
    Copy-Item -LiteralPath $versionDll -Destination $dynamicDll -Force
    $badDynamicOut = New-OutputRoot 'out-bad-dynamic'
    $badDynamicResult = Invoke-ValidationScript -Arguments @(
        '-SourceDir', $sourceDir,
        '-BuildDir', $buildDir,
        '-OutputRoot', $badDynamicOut,
        '-CTestRegex', '^dynamic-hud$'
    )
    $badDynamicSummary = Get-SingleSummary -ArtifactRoot $badDynamicOut
    Check-Condition ($badDynamicResult.ExitCode -eq 1 -and $null -ne $badDynamicSummary -and
        $badDynamicSummary.Text -match 'test_dll=UNVERIFIED.*leonidaradio_hud_lifecycle_dll\.dll' -and
        $badDynamicSummary.Text -notmatch 'ctest_round=') `
        'corrupted dynamic HUD DLL is rejected by export verification'
} else {
    Check-Condition $false 'dynamic HUD DLL exists after build'
}

# 9. Parser/outcome checks using functions extracted directly from the candidate script.
$tokens = $null
$parseErrors = $null
$ast = [System.Management.Automation.Language.Parser]::ParseFile(
    $ScriptPath, [ref]$tokens, [ref]$parseErrors)
Check-Condition ($parseErrors.Count -eq 0) 'candidate script parses'
$countsFunction = $ast.Find({
    param($node)
    $node -is [System.Management.Automation.Language.FunctionDefinitionAst] -and
        $node.Name -eq 'Get-CTestCounts'
}, $true)
$outcomeFunction = $ast.Find({
    param($node)
    $node -is [System.Management.Automation.Language.FunctionDefinitionAst] -and
        $node.Name -eq 'Get-CTestRoundOutcome'
}, $true)
Check-Condition ($null -ne $countsFunction -and $null -ne $outcomeFunction) `
    'parser and outcome functions are available for AST checks'
if ($null -ne $countsFunction -and $null -ne $outcomeFunction) {
    Invoke-Expression $countsFunction.Extent.Text
    Invoke-Expression $outcomeFunction.Extent.Text

    $mixedText = @'
1/6 Test #1: pass .............................   Passed    0.01 sec
2/6 Test #2: fail .............................***Failed    0.02 sec
3/6 Test #3: skip .............................***Skipped   0.03 sec
4/6 Test #4: disabled .........................***Not Run (Disabled)   0.00 sec
5/6 Test #5: timeout ..........................***Timeout   1.01 sec
6/6 Test #6: LeonidaRadio.Probe.Counting.ExceptionScenario ...***Exception: SegFault  0.91 sec
40% tests passed, 3 tests failed out of 5
'@
    $mixedCounts = Get-CTestCounts -Output $mixedText
    $mixedOutcome = Get-CTestRoundOutcome -CtestExit 8 -SelectedCount 6 -Counts $mixedCounts
    Check-Condition ($mixedCounts.Discovered -eq 5 -and $mixedCounts.Executed -eq 6 -and
        $mixedCounts.Passed -eq 1 -and $mixedCounts.Failed -eq 2 -and
        $mixedCounts.Skipped -eq 1 -and $mixedCounts.NotRun -eq 1 -and
        $mixedCounts.Timeout -eq 1 -and
        $mixedOutcome.Status -eq 'FAIL' -and $mixedOutcome.WrapperExit -eq 2) `
        'parser counts mixed short/long statuses and preserves wrapper failure exit'

    $skipText = @'
1/2 Test #1: pass .............................   Passed    0.01 sec
2/2 Test #2: skip .............................***Skipped   0.02 sec

100% tests passed, 0 tests failed out of 2
'@
    $skipCounts = Get-CTestCounts -Output $skipText
    $skipOutcome = Get-CTestRoundOutcome -CtestExit 0 -SelectedCount 2 -Counts $skipCounts
    Check-Condition ($skipOutcome.Status -eq 'COMPLETED_WITH_SKIPS' -and
        $skipOutcome.WrapperExit -eq 0 -and $skipCounts.Passed -eq 1 -and $skipCounts.Skipped -eq 1) `
        'pass+skip is COMPLETED_WITH_SKIPS rather than all-pass'

    $truncatedText = @'
1/2 Test #1: pass .............................   Passed    0.01 sec

100% tests passed out of 2
'@
    $truncatedCounts = Get-CTestCounts -Output $truncatedText
    $truncatedOutcome = Get-CTestRoundOutcome -CtestExit 0 -SelectedCount 2 -Counts $truncatedCounts
    Check-Condition ($truncatedOutcome.Status -eq 'INCOMPLETE' -and
        $truncatedOutcome.WrapperExit -eq 3 -and
        $truncatedOutcome.TotalMismatch -and
        $truncatedOutcome.Missing -eq 1) `
        'missing result line remains explicitly INCOMPLETE'
}

Write-Output ("failures=" + $script:Failures.Count)
if ($script:Failures.Count -ne 0) {
    exit 1
}
exit 0
