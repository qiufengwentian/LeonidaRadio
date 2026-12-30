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

# Resolve the main project root so a worktree checkout still writes into the
# short project .tmp instead of a deep .worktrees path.
function Get-ProjectRoot {
    param([string]$RepoRoot)
    $candidate = [IO.Path]::GetFullPath($RepoRoot)
    while (-not [string]::IsNullOrWhiteSpace($candidate)) {
        $dotGit = Join-Path $candidate '.git'
        if (Test-Path -LiteralPath $dotGit -PathType Container) {
            return $candidate
        }
        if (Test-Path -LiteralPath $dotGit -PathType Leaf) {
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

# Keep the build root short: CMake's 250-character object path budget is tight
# under the long worktree path on Windows. Every artifact stays under the
# project .tmp directory; nothing is written to C:.
$projectRoot = Get-ProjectRoot -RepoRoot $repoRoot
$projectArtifactRoot = Join-Path $projectRoot '.tmp'
$runTag = [Guid]::NewGuid().ToString('N').Substring(0, 8)
$runRoot = Join-Path $projectArtifactRoot (Join-Path 'nvt' $runTag)
$sourceDir = Join-Path $runRoot 'src'

# The runner keeps its own TEMP/TMP inside the project .tmp as well.
$originalTemp = $env:TEMP
$originalTmp = $env:TMP
$runnerTemp = Join-Path $runRoot 'probe-temp'
$env:TEMP = $runnerTemp
$env:TMP = $runnerTemp

New-Item -ItemType Directory -Force -Path $sourceDir, $runnerTemp | Out-Null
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
$fixtureSdk37 = Join-Path $sourceDir '.tmp\vicehook-v0.37.0\SDK'
New-Item -ItemType Directory -Force -Path (Join-Path $fixtureSdk37 'inc'), (Join-Path $fixtureSdk37 'lib') | Out-Null
[IO.File]::WriteAllText((Join-Path $fixtureSdk37 'inc\main.h'), '')
[IO.File]::WriteAllText((Join-Path $fixtureSdk37 'lib\ViceHook.lib'), '')

function Get-ConfigureSdk {
    param([string]$ArtifactRoot)
    $runs = @(Get-ChildItem -LiteralPath $ArtifactRoot -Directory -Filter 'validation-*' -ErrorAction SilentlyContinue)
    if ($runs.Count -ne 1) { return $null }
    $configureCmd = Join-Path $runs[0].FullName 'configure.cmd'
    if (-not (Test-Path -LiteralPath $configureCmd -PathType Leaf)) { return $null }
    $text = [IO.File]::ReadAllText($configureCmd, [Text.Encoding]::UTF8)
    if ($text -match '-DLEONIDARADIO_VICEHOOK_SDK=([^\s"]+)') {
        return $Matches[1].Replace('\', '/')
    }
    return $null
}

$script:Failures = [Collections.Generic.List[string]]::new()
$script:TotalChecks = 0

function Check-Condition {
    param([bool]$Condition, [string]$Message)
    $script:TotalChecks = $script:TotalChecks + 1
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
    param([string]$ArtifactRoot, [string]$RunDirectory = '')
    if ($RunDirectory -eq '') {
        if (-not (Test-Path -LiteralPath $ArtifactRoot -PathType Container)) { return $null }
        $runs = @(Get-ChildItem -LiteralPath $ArtifactRoot -Directory -Filter 'validation-*' -ErrorAction SilentlyContinue)
        if ($runs.Count -ne 1) { return $null }
        $RunDirectory = $runs[0].FullName
    }
    $summary = Join-Path $RunDirectory 'summary.txt'
    if (-not (Test-Path -LiteralPath $summary -PathType Leaf)) { return $null }
    return [pscustomobject]@{
        RunDirectory = $RunDirectory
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

# 1. Public CLI with default OutputRoot/BuildDir: the default build/output root
#    must live under the project .tmp directory and never on C:.
$defaultTemp = New-OutputRoot 'default-temp'
$defaultArtifactRoot = Join-Path $projectArtifactRoot 'native-validation'
$beforeRuns = @(Get-ChildItem -LiteralPath $defaultArtifactRoot -Directory -Filter 'validation-*' -ErrorAction SilentlyContinue | ForEach-Object { $_.FullName })
$defaultResult = Invoke-ValidationScript -Arguments @(
    '-SourceDir', $sourceDir,
    '-CTestRegex', '^pass$'
) -EnvironmentOverrides @{ TEMP = $defaultTemp; TMP = $defaultTemp }
$afterRuns = @(Get-ChildItem -LiteralPath $defaultArtifactRoot -Directory -Filter 'validation-*' -ErrorAction SilentlyContinue)
$newRuns = @($afterRuns | Where-Object { $beforeRuns -notcontains $_.FullName })
$defaultSummary = if ($newRuns.Count -eq 1) { Get-SingleSummary -RunDirectory $newRuns[0].FullName } else { $null }
Check-Condition ($defaultResult.ExitCode -eq 0 -and $null -ne $defaultSummary -and
    $defaultSummary.Text -match 'configure=OK' -and
    $defaultSummary.Text -match 'ctest_round=1 status=PASS_WITH_EXACT_COUNTS exit=0 wrapper_exit=0 .*P=1 F=0 S=0 NotRun=0 Timeout=0') `
    'default OutputRoot/BuildDir creates directories and completes exact pass'
$defaultOutputRoot = ''
$defaultBuildDir = ''
if ($null -ne $defaultSummary) {
    if ($defaultSummary.Text -match '(?m)^output_root=(.+)$') { $defaultOutputRoot = $Matches[1].Trim() }
    if ($defaultSummary.Text -match '(?m)^build_dir=(.+)$') { $defaultBuildDir = $Matches[1].Trim() }
}
Check-Condition (-not [string]::IsNullOrWhiteSpace($defaultOutputRoot) -and
    $defaultOutputRoot.StartsWith($projectArtifactRoot, [StringComparison]::OrdinalIgnoreCase) -and
    -not $defaultOutputRoot.StartsWith('C:', [StringComparison]::OrdinalIgnoreCase)) `
    'default output root stays under the project artifact root and not on C:'
Check-Condition (-not [string]::IsNullOrWhiteSpace($defaultBuildDir) -and
    $defaultBuildDir.StartsWith($projectArtifactRoot, [StringComparison]::OrdinalIgnoreCase) -and
    -not $defaultBuildDir.StartsWith('C:', [StringComparison]::OrdinalIgnoreCase)) `
    'default build directory stays under the project artifact root and not on C:'
$buildDir = $defaultBuildDir
Check-Condition (-not [string]::IsNullOrWhiteSpace($buildDir) -and (Test-Path -LiteralPath $buildDir -PathType Container)) `
    'default build directory was created'

# 1b. An explicit C: build/output path is rejected before anything is created.
$rejectRoot = 'C:\lr-native-validation-reject-' + $runTag
$rejectBuildDir = Join-Path $rejectRoot 'build'
$rejectResult = Invoke-ValidationScript -Arguments @(
    '-SourceDir', $sourceDir,
    '-BuildDir', $rejectBuildDir,
    '-CTestRegex', '^pass$'
)
$rejectText = (($rejectResult.Output -join '') -replace '\s', '')
Check-Condition ($rejectResult.ExitCode -ne 0 -and
    $rejectText -match [regex]::Escape(($projectArtifactRoot -replace '\s', '')) -and
    $rejectText -match [regex]::Escape(($rejectBuildDir -replace '\s', ''))) `
    'explicit C: BuildDir is rejected and points at the project artifact root'
Check-Condition (-not (Test-Path -LiteralPath $rejectRoot)) `
    'rejected C: BuildDir was not created'

$rejectOutputRoot = Join-Path $rejectRoot 'out'
$rejectOutResult = Invoke-ValidationScript -Arguments @(
    '-SourceDir', $sourceDir,
    '-OutputRoot', $rejectOutputRoot,
    '-CTestRegex', '^pass$'
)
$rejectOutText = (($rejectOutResult.Output -join '') -replace '\s', '')
Check-Condition ($rejectOutResult.ExitCode -ne 0 -and
    $rejectOutText -match [regex]::Escape(($projectArtifactRoot -replace '\s', '')) -and
    $rejectOutText -match [regex]::Escape(($rejectOutputRoot -replace '\s', ''))) `
    'explicit C: OutputRoot is rejected and points at the project artifact root'
Check-Condition (-not (Test-Path -LiteralPath $rejectRoot)) `
    'rejected C: OutputRoot was not created'

# 1b1. Even an early throw restores the caller TEMP/TMP in the same process.
$earlyThrowTemp = New-OutputRoot 'early-throw-temp'
$earlyThrowProbe = Join-Path $runRoot 'early-throw-probe.ps1'
$earlyThrowScript = @'
param([string]$Candidate, [string]$Source, [string]$RejectBuild, [string]$CallerTemp)
$env:TEMP = $CallerTemp
$env:TMP = $CallerTemp
try {
    & $Candidate -SourceDir $Source -BuildDir $RejectBuild -CTestRegex '^pass$' | Out-Null
} catch {
}
"$env:TEMP|$env:TMP"
'@
[IO.File]::WriteAllText($earlyThrowProbe, $earlyThrowScript, [Text.UTF8Encoding]::new($false))
$earlyThrowRestore = & $powershell -NoProfile -NonInteractive -ExecutionPolicy Bypass -File $earlyThrowProbe `
    -Candidate $ScriptPath -Source $sourceDir `
    -RejectBuild ('C:\lr-native-validation-reject-' + $runTag) -CallerTemp $earlyThrowTemp
Check-Condition ($earlyThrowRestore -eq "$earlyThrowTemp|$earlyThrowTemp") `
    'early explicit-path throw restores the caller TEMP and TMP'

# 1b2. Absolute C: denial must precede the source-root union; the C: path
# inputs are pure path checks and AST order, so no C: file is created.
$cSourceTokens = $null
$cSourceErrors = $null
$cSourceAst = [System.Management.Automation.Language.Parser]::ParseFile(
    $ScriptPath, [ref]$cSourceTokens, [ref]$cSourceErrors)
$noCDriveFunction = $cSourceAst.Find({
    param($node)
    $node -is [System.Management.Automation.Language.FunctionDefinitionAst] -and
        $node.Name -eq 'Test-NoCDrivePath'
}, $true)
$unionPreflight = $cSourceAst.Find({
    param($node)
    $node -is [System.Management.Automation.Language.IfStatementAst] -and
        $node.Extent.Text -match 'Test-PathUnderRoot\s+-Path\s+\$entry\.Path\s+-Root\s+\$sourceArtifactRoot'
}, $true)
$noCDriveBeforeUnion = $false
$extendedPrefixChecks = $false
$combinedPrefixPreflight = $false
if ($null -ne $noCDriveFunction -and $null -ne $unionPreflight -and
    $cSourceTokens -ne $null -and $cSourceErrors.Count -eq 0) {
    Invoke-Expression $noCDriveFunction.Extent.Text
    foreach ($helperName in @('Test-SafeOutputPath', 'Test-PathUnderRoot')) {
        $helper = $cSourceAst.Find({
            param($node)
            $node -is [System.Management.Automation.Language.FunctionDefinitionAst] -and
                $node.Name -eq $helperName
        }, $true)
        if ($null -ne $helper) { Invoke-Expression $helper.Extent.Text }
    }
    $denyInSameLoop = $unionPreflight.Parent.Find({
        param($node)
        $node -is [System.Management.Automation.Language.IfStatementAst] -and
            $node.Extent.Text -match 'Test-NoCDrivePath\s+-Path\s+\$entry\.Path'
    }, $true)
    $noCDriveBeforeUnion = $null -ne $denyInSameLoop -and
        $denyInSameLoop.Extent.StartOffset -lt $unionPreflight.Extent.StartOffset -and
        -not (Test-NoCDrivePath -Path 'C:\Windows\System32') -and
        -not (Test-NoCDrivePath -Path 'C:/Windows/System32') -and
        (Test-NoCDrivePath -Path $projectArtifactRoot)
    $extendedPrefixChecks = -not (Test-NoCDrivePath -Path '\\?\C:\Windows\System32') -and
        -not (Test-NoCDrivePath -Path '\\.\C:\Windows\System32') -and
        -not (Test-NoCDrivePath -Path '//?/C:/Windows/System32') -and
        -not (Test-NoCDrivePath -Path '//./C:/Windows/System32') -and
        -not (Test-NoCDrivePath -Path '\\?\c:/Windows/System32') -and
        (Test-NoCDrivePath -Path ('\\?\' + $projectArtifactRoot))
    $extendedCEntry = '\\?\C:\Windows\System32\.tmp\x-out'
    $combinedPrefixPreflight = -not (
        (Test-NoCDrivePath -Path $extendedCEntry) -and
        (Test-SafeOutputPath -Path $extendedCEntry) -and
        (Test-PathUnderRoot -Path $extendedCEntry -Root '\\?\C:\Windows\System32\.tmp'))
}
Check-Condition ($noCDriveBeforeUnion) `
    'absolute C: denial precedes the source-root union in output preflight'
Check-Condition ($extendedPrefixChecks) `
    'extended Windows C: drive prefixes are denied while extended F: project paths remain allowed'
Check-Condition ($combinedPrefixPreflight) `
    'extended C: output cannot pass the combined NoCDrive/SafeOutput/source-root preflight'

# 1c. An explicit project-local F: path is accepted.
$legalOutputRoot = New-OutputRoot 'out-legal'
$legalBuildDir = Join-Path $runRoot 'bld-legal'
$legalResult = Invoke-ValidationScript -Arguments @(
    '-SourceDir', $sourceDir,
    '-BuildDir', $legalBuildDir,
    '-OutputRoot', $legalOutputRoot,
    '-CTestRegex', '^pass$'
)
Check-Condition ($legalResult.ExitCode -eq 0) `
    'explicit project-local F: BuildDir and OutputRoot are accepted'

# 1d. Child processes run with the project TEMP/TMP, not the caller override.
$probeOutputRoot = New-OutputRoot 'out-temp-probe'
$probeBuildDir = Join-Path $runRoot 'bld-temp-probe'
$probeResult = Invoke-ValidationScript -Arguments @(
    '-SourceDir', $sourceDir,
    '-BuildDir', $probeBuildDir,
    '-OutputRoot', $probeOutputRoot,
    '-CTestRegex', '^probe-temp-env$'
)
$probeFile = Join-Path $sourceDir '.tmp\temp-env\temp-env.txt'
$probeText = if (Test-Path -LiteralPath $probeFile -PathType Leaf) {
    [IO.File]::ReadAllText($probeFile, [Text.Encoding]::UTF8)
} else { '' }
$probeTemp = ''
$probeTmp = ''
if ($probeText -match 'TEMP=(.*)') { $probeTemp = $Matches[1].Trim() }
if ($probeText -match 'TMP=(.*)') { $probeTmp = $Matches[1].Trim() }
Check-Condition ($probeResult.ExitCode -eq 0 -and
    -not [string]::IsNullOrWhiteSpace($probeTemp) -and
    $probeTemp.StartsWith($projectArtifactRoot, [StringComparison]::OrdinalIgnoreCase) -and
    -not $probeTemp.StartsWith('C:', [StringComparison]::OrdinalIgnoreCase)) `
    'child processes run with the project TEMP directory'
Check-Condition (-not [string]::IsNullOrWhiteSpace($probeTmp) -and
    $probeTmp.StartsWith($projectArtifactRoot, [StringComparison]::OrdinalIgnoreCase) -and
    -not $probeTmp.StartsWith('C:', [StringComparison]::OrdinalIgnoreCase)) `
    'child processes run with the project TMP directory'
Check-Condition ($probeTemp -ne $runnerTemp -and $probeTmp -ne $runnerTemp) `
    'child TEMP and TMP differ from the caller override'

# 1d2. Early tool invocations (cmake --version) receive the project TEMP/TMP.
$cmakeWrapper = Join-Path $runRoot 'cmake-wrapper.cmd'
[IO.File]::WriteAllText($cmakeWrapper, (
    '@echo off',
    'echo WRAPPER_TEMP=%TEMP% 1>&2',
    'echo WRAPPER_TMP=%TMP% 1>&2',
    '"C:\Program Files\CMake\bin\cmake.exe" %*',
    'exit /b %ERRORLEVEL%'
) -join "`r`n", [Text.UTF8Encoding]::new($false))
$earlyTemp = New-OutputRoot 'early-temp'
$earlyBuildDir = Join-Path $runRoot 'bld-early-temp'
$earlyOut = New-OutputRoot 'out-early-temp'
$earlyResult = Invoke-ValidationScript -Arguments @(
    '-SourceDir', $sourceDir,
    '-BuildDir', $earlyBuildDir,
    '-OutputRoot', $earlyOut,
    '-CMake', $cmakeWrapper,
    '-CTestRegex', '^pass$'
) -EnvironmentOverrides @{ TEMP = $earlyTemp; TMP = $earlyTemp }
$earlySummary = Get-SingleSummary -ArtifactRoot $earlyOut
$earlyVersionLog = if ($null -ne $earlySummary -and $earlySummary.Text -match '(?m)^tools .*cmake=([^\s]+)' ) {
    $Matches[1]
} else { '' }
$earlyEnvText = if ($null -ne $earlyResult) {
    @($earlyResult.Output | Where-Object { $_ -match '^WRAPPER_TEMP=|^WRAPPER_TMP=' }) -join "`n"
} else { '' }
Check-Condition ($earlyResult.ExitCode -eq 0 -and
    $earlyVersionLog -eq $cmakeWrapper -and
    $earlyEnvText -match '(?m)^WRAPPER_TEMP=(.+)\r?\nWRAPPER_TMP=(.+)$' -and
    $Matches[1].StartsWith($projectArtifactRoot, [StringComparison]::OrdinalIgnoreCase) -and
    $Matches[2].StartsWith($projectArtifactRoot, [StringComparison]::OrdinalIgnoreCase) -and
    -not $Matches[1].StartsWith('C:', [StringComparison]::OrdinalIgnoreCase) -and
    -not $Matches[2].StartsWith('C:', [StringComparison]::OrdinalIgnoreCase)) `
    'early cmake --version wrapper receives project TEMP/TMP instead of caller override'
# 1e. The validation run leaves the caller environment untouched.
$tempBefore = $env:TEMP
$tmpBefore = $env:TMP
$restoreOutputRoot = New-OutputRoot 'out-restore'
$restoreBuildDir = Join-Path $runRoot 'bld-restore'
$restoreResult = Invoke-ValidationScript -Arguments @(
    '-SourceDir', $sourceDir,
    '-BuildDir', $restoreBuildDir,
    '-OutputRoot', $restoreOutputRoot,
    '-CTestRegex', '^pass$'
)
Check-Condition ($restoreResult.ExitCode -eq 0 -and
    $env:TEMP -eq $tempBefore -and $env:TMP -eq $tmpBefore) `
    'the validation run restores the caller TEMP and TMP'

# 1f. A CTest output directory on C: is rejected during the output preflight.
$cOutputRoot = 'C:\lr-native-validation-output-blocked'
Check-Condition (-not (Test-Path -LiteralPath $cOutputRoot)) `
    'the C: output target does not exist before the preflight run'
$cOutputOut = New-OutputRoot 'out-c-drive-output'
$cOutputResult = Invoke-ValidationScript -Arguments @(
    '-SourceDir', $sourceDir,
    '-BuildDir', $buildDir,
    '-OutputRoot', $cOutputOut,
    '-CTestRegex', '^c-drive-output-blocked$'
)
$cOutputSummary = Get-SingleSummary -ArtifactRoot $cOutputOut
Check-Condition ($cOutputResult.ExitCode -eq 1 -and $null -ne $cOutputSummary -and
    $cOutputSummary.Text -match 'writable_output_dir=FAIL path=C:\\lr-native-validation-output-blocked.*reason=OUTSIDE_PROJECT_ARTIFACT_ROOT' -and
    $cOutputSummary.Text -match 'ctest_not_run=OUTPUT_PREFLIGHT_FAILED reason=OUTSIDE_PROJECT_ARTIFACT_ROOT path=C:\\lr-native-validation-output-blocked' -and
    $cOutputSummary.Text -notmatch 'ctest_round=') `
    'a C: CTest output directory is rejected before CTest runs'
Check-Condition (-not (Test-Path -LiteralPath $cOutputRoot)) `
    'the rejected C: output directory was not created'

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

# 4a. The public entry resolves the fixed official v0.37.0 SDK first, supports
# an explicit -ViceHookSdk override, and rejects unknown/missing SDK arguments.
$sdkOut = New-OutputRoot 'out-sdk-default'
$sdkBuild = Join-Path $runRoot 'bld-sdk-default'
$sdkDefaultResult = Invoke-ValidationScript -Arguments @(
    '-SourceDir', $sourceDir,
    '-BuildDir', $sdkBuild,
    '-OutputRoot', $sdkOut,
    '-CTestRegex', '^pass$'
)
$sdkDefaultResolved = Get-ConfigureSdk -ArtifactRoot $sdkOut
Check-Condition ($sdkDefaultResult.ExitCode -eq 0 -and
    $sdkDefaultResolved -eq $fixtureSdk37.Replace('\', '/')) `
    'default entry selects vicehook-v0.37.0/SDK over the legacy v0.33.0 candidate'

$sdkExplicitPath = Join-Path $runRoot 'explicit-sdk'
New-Item -ItemType Directory -Force -Path (Join-Path $sdkExplicitPath 'inc'), (Join-Path $sdkExplicitPath 'lib') | Out-Null
[IO.File]::WriteAllText((Join-Path $sdkExplicitPath 'inc\main.h'), '')
[IO.File]::WriteAllText((Join-Path $sdkExplicitPath 'lib\ViceHook.lib'), '')
$sdkExplicitOut = New-OutputRoot 'out-sdk-explicit'
$sdkExplicitResult = Invoke-ValidationScript -Arguments @(
    '-SourceDir', $sourceDir,
    '-BuildDir', (Join-Path $runRoot 'bld-sdk-explicit'),
    '-OutputRoot', $sdkExplicitOut,
    '-ViceHookSdk', $sdkExplicitPath,
    '-CTestRegex', '^pass$'
)
Check-Condition ($sdkExplicitResult.ExitCode -eq 0 -and
    (Get-ConfigureSdk -ArtifactRoot $sdkExplicitOut) -eq $sdkExplicitPath.Replace('\', '/')) `
    'explicit -ViceHookSdk selects the specified SDK path'

$sdkMissingOut = New-OutputRoot 'out-sdk-missing'
$sdkMissingResult = Invoke-ValidationScript -Arguments @(
    '-SourceDir', $sourceDir,
    '-BuildDir', (Join-Path $runRoot 'bld-sdk-missing'),
    '-OutputRoot', $sdkMissingOut,
    '-ViceHookSdk', (Join-Path $runRoot 'missing-sdk'),
    '-CTestRegex', '^pass$'
)
Check-Condition ($sdkMissingResult.ExitCode -ne 0 -and
    (($sdkMissingResult.Output -join "`n") -match '(?i)ViceHook SDK.*(not found|missing)\b')) `
    'missing explicit -ViceHookSdk fails explicitly'

$sdkBadParamOut = New-OutputRoot 'out-sdk-bad-param'
$sdkBadParamResult = Invoke-ValidationScript -Arguments @(
    '-SourceDir', $sourceDir,
    '-BuildDir', (Join-Path $runRoot 'bld-sdk-bad-param'),
    '-OutputRoot', $sdkBadParamOut,
    '-UnknownSdkFlag', $fixtureSdk,
    '-CTestRegex', '^pass$'
)
$sdkBadParamText = ($sdkBadParamResult.Output -join "`n")
$sdkBadParamCompact = ($sdkBadParamText -replace '\s+', '')
Check-Condition ($sdkBadParamResult.ExitCode -ne 0 -and
    $sdkBadParamText -match '(?i)NamedParameterNotFound' -and
    $sdkBadParamCompact -match '(?i)UnknownSdkFlag') `
    'unknown SDK parameter fails explicitly'

$sdkCacheOut = New-OutputRoot 'out-sdk-cache'
$sdkCacheBuild = Join-Path $runRoot 'bld-sdk-cache'
$sdkCacheFirst = Invoke-ValidationScript -Arguments @(
    '-SourceDir', $sourceDir,
    '-BuildDir', $sdkCacheBuild,
    '-OutputRoot', $sdkCacheOut,
    '-ViceHookSdk', $fixtureSdk,
    '-CTestRegex', '^pass$'
)
$sdkCacheSecond = Invoke-ValidationScript -Arguments @(
    '-SourceDir', $sourceDir,
    '-BuildDir', $sdkCacheBuild,
    '-OutputRoot', $sdkCacheOut,
    '-CTestRegex', '^pass$'
)
function Get-SummaryMatching {
    param([string]$ArtifactRoot, [string]$Pattern)
    $runs = @(Get-ChildItem -LiteralPath $ArtifactRoot -Directory -Filter 'validation-*' -ErrorAction SilentlyContinue)
    foreach ($run in $runs) {
        $summary = Join-Path $run.FullName 'summary.txt'
        if ((Test-Path -LiteralPath $summary -PathType Leaf) -and
            ([IO.File]::ReadAllText($summary, [Text.Encoding]::UTF8) -match $Pattern)) {
            return Get-SingleSummary -RunDirectory $run.FullName
        }
    }
    return $null
}

$sdkCacheSummary = Get-SummaryMatching -ArtifactRoot $sdkCacheOut -Pattern 'configure=REUSED_EXISTING_CACHE'
$sdkCacheValue = if (Test-Path -LiteralPath (Join-Path $sdkCacheBuild 'CMakeCache.txt') -PathType Leaf) {
    @(Select-String -LiteralPath (Join-Path $sdkCacheBuild 'CMakeCache.txt') -Pattern '^LEONIDARADIO_VICEHOOK_SDK:')[0].Line -replace '^[^=]*=', ''
} else { '' }
Check-Condition ($sdkCacheFirst.ExitCode -eq 0 -and $sdkCacheSecond.ExitCode -eq 0 -and
    $null -ne $sdkCacheSummary -and
    $sdkCacheSummary.Text -match 'configure=REUSED_EXISTING_CACHE' -and
    $sdkCacheValue -eq $fixtureSdk.Replace('\', '/')) `
    'existing cache keeps its SDK when no explicit -ViceHookSdk is passed'

$sdkCacheConflict = Invoke-ValidationScript -Arguments @(
    '-SourceDir', $sourceDir,
    '-BuildDir', $sdkCacheBuild,
    '-OutputRoot', $sdkCacheOut,
    '-ViceHookSdk', $fixtureSdk37,
    '-CTestRegex', '^pass$'
)
$sdkCacheValueAfter = @(Select-String -LiteralPath (Join-Path $sdkCacheBuild 'CMakeCache.txt') -Pattern '^LEONIDARADIO_VICEHOOK_SDK:')[0].Line -replace '^[^=]*=', ''
Check-Condition ($sdkCacheConflict.ExitCode -ne 0 -and
    (($sdkCacheConflict.Output -join "`n") -match '(?i)LEONIDARADIO_VICEHOOK_SDK|configure|BuildDir') -and
    $sdkCacheValueAfter -eq $fixtureSdk.Replace('\', '/')) `
    'explicit SDK conflicting with an existing cache fails clearly without altering the cache'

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

    $definitionsFunction = $ast.Find({
        param($node)
        $node -is [System.Management.Automation.Language.FunctionDefinitionAst] -and
            $node.Name -eq 'Get-CompileDefinitionsFromCommands'
    }, $true)
    $command = [IO.File]::ReadAllText((Join-Path $PSScriptRoot 'fixture\ninja-command.txt'), [Text.Encoding]::UTF8).TrimEnd("`r", "`n")
    $ninjaStub = Join-Path $runRoot 'ninja-commands-stub.cmd'
    [IO.File]::WriteAllText($ninjaStub, ('@echo off' + "`r`n" + 'echo ' + $command + "`r`n" + 'exit /b 0' + "`r`n"),
        [Text.UTF8Encoding]::new($false))
    if ($null -ne $definitionsFunction) {
        Invoke-Expression $definitionsFunction.Extent.Text
        $capturedToolFunction = $ast.Find({
            param($node)
            $node -is [System.Management.Automation.Language.FunctionDefinitionAst] -and
                $node.Name -eq 'Invoke-CapturedTool'
        }, $true)
        if ($null -ne $capturedToolFunction) { Invoke-Expression $capturedToolFunction.Extent.Text }
        $realDefs = @(Get-CompileDefinitionsFromCommands -Ninja $ninjaStub -BuildDir $buildDir `
            -RelativeTarget 'tests/online_selection_wiring_tests.cpp.obj')
        $outputDefs = @($realDefs | Where-Object { $_.Name -eq 'LEONIDARADIO_ONLINE_SELECTION_OUTPUT_DIR' })
        Check-Condition ($outputDefs.Count -eq 1 -and
            $outputDefs[0].Value -eq 'F:/Porject/LeonidaRadio/.tmp/i16d/.tmp/online-selection-output' -and
            $outputDefs[0].Value -notmatch '\\"') `
            'real build.ninja escaped compile definition is extracted without literal quotes'
    } else {
        Check-Condition $false 'Get-CompileDefinitionsFromCommands is available for AST checks'
    }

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

$failedChecks = $script:Failures.Count
$passedChecks = $script:TotalChecks - $failedChecks
Write-Output ("failures=" + $failedChecks)
Write-Output ("harness_summary total=$($script:TotalChecks) pass=$passedChecks fail=$failedChecks skip=0 notrun=0")
$env:TEMP = $originalTemp
$env:TMP = $originalTmp
if ($script:Failures.Count -ne 0) {
    exit 1
}
exit 0
