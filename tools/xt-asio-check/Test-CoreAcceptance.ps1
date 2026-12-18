# SPDX-License-Identifier: GPL-3.0-only
[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$HostExe,
    [Parameter(Mandatory)][string]$XtDll,
    [Parameter(Mandatory)][string]$AGainPlugin
)

$ErrorActionPreference = 'Stop'
$hostPath = (Resolve-Path -LiteralPath $HostExe).Path
$xtPath = (Resolve-Path -LiteralPath $XtDll).Path
$pluginPath = (Resolve-Path -LiteralPath $AGainPlugin).Path

function Invoke-CoreCase {
    param(
        [string[]]$Arguments,
        [int]$ExpectedExitCode = 0,
        [string]$ExpectedOutput,
        [string]$ForbiddenOutput
    )

    # Проверки системного отказа и критических ошибок драйвера ожидают ненулевой код.
    $ErrorActionPreference = 'Continue'
    $PSNativeCommandUseErrorActionPreference = $false
    $output = & $hostPath @Arguments 2>&1
    $exitCode = $LASTEXITCODE
    $label = $Arguments[0]
    if ($label -eq '--verify-asio-rate') {
        $label = $Arguments -join ' '
    }
    $result = $output -join "`n"
    if ($exitCode -ne $ExpectedExitCode -or ($ExpectedOutput -and $result -notmatch $ExpectedOutput) -or
        ($ForbiddenOutput -and $result -match $ForbiddenOutput)) {
        $output | Out-Host
        throw "$label returned $exitCode (expected $ExpectedExitCode) or did not report the expected result"
    }
    if ($label -eq '--verify-output') {
        # The test driver's vtable lives in the host EXE. Standalone builds can lack a version resource.
        $info = (Get-Item -LiteralPath $hostPath).VersionInfo
        $expectedVersion = if ($info.FileVersion) {
            $info.FileMajorPart, $info.FileMinorPart, $info.FileBuildPart, $info.FilePrivatePart -join '.'
        } else { 'unknown' }
        if ($output -cnotcontains "fixture driver_version=$expectedVersion") { throw 'ASIO file version mismatch' }
        $timings = [regex]::Matches($result, 'hifi timing rate=\d+ packets=2 start_us=(\d+) owner_roundtrip_us=(\d+) max_hold_us=(\d+)')
        if (!$timings.Count -or [long]$timings[0].Groups[1].Value -lt 15000) { throw 'Delayed ASIO start missing' }
        foreach ($row in $timings) {
            if ([long]$row.Groups[1].Value -gt [long]$row.Groups[2].Value) { throw 'Invalid capture timing order' }
        }
        $segments = [regex]::Matches($result, '(?m)^verified_vst3 ').Count
        if ([regex]::Matches($result, '(?m)^bypass_changed ').Count -ne 2 * $segments -or
            [regex]::Matches($result, '(?m)^bypass \d+ 3 1').Count -ne $segments) { throw 'Invalid Bypass totals' }
    }
    "PASS $label (exit $exitCode)"
}

Invoke-CoreCase -Arguments @('--verify-pcm') -ExpectedOutput 'verified_pcm'
Invoke-CoreCase -Arguments @('--verify-drift') -ExpectedOutput 'verified_drift'
Invoke-CoreCase -Arguments @('--verify-vac-core') -ExpectedOutput 'verified_deferred_start backend=vac replaced=1[\s\S]*verified_deferred_start backend=hifi replaced=1[\s\S]*verified_vac_core'
Invoke-CoreCase -Arguments @('--verify-callback-telemetry') `
    -ExpectedOutput 'hifi discontinuity [^\r\n]*delta_frames=0 elapsed_us=100 started=1 prev_elapsed_us=110000[\s\S]*asio callback_stats callbacks=46 gaps=42 overruns=2 [^\r\n]*dropped_events=8 [\s\S]*verified_callback_telemetry' `
    -ForbiddenOutput '(?m)^asio callback_stats callbacks=0 '
Invoke-CoreCase -Arguments @('--verify-host-error') -ExpectedExitCode 1 -ExpectedOutput 'host_error op=load_xt code=0x80070005'
Invoke-CoreCase -Arguments @('--verify-output', $xtPath, $pluginPath) -ExpectedOutput 'verified_vst3[\s\S]*bypass_changed ns=\d+ enabled=1[\s\S]*bypass_changed ns=\d+ enabled=0[\s\S]*bypass \d+ 3 1' -ForbiddenOutput 'bypass_progress'
foreach ($backend in 'vac', 'hifi') {
    foreach ($scenario in 'cached', 'fallback', 'mismatch', 'invalid_parameter') {
        Invoke-CoreCase -Arguments @('--verify-asio-rate', $backend, $scenario) -ExpectedOutput 'verified_asio_rate'
    }
    Invoke-CoreCase -Arguments @('--verify-asio-rate', $backend, 'cached_no_clock') -ExpectedOutput 'engine unsupported_rate 384000 [^\r\n]*[\r\n]+[\s\S]*verified_asio_rate'
    foreach ($scenario in 'clock_lock', 'clock_query_lock', 'clock_read_lock') {
        Invoke-CoreCase -Arguments @('--verify-asio-rate', $backend, $scenario) -ExpectedOutput 'engine asio_no_clock[\s\S]*verified_asio_clock'
    }
    Invoke-CoreCase -Arguments @('--verify-asio-rate', $backend, 'start_failure') -ExpectedExitCode 1 -ExpectedOutput 'error ASIO start'
    Invoke-CoreCase -Arguments @('--verify-asio-rate', $backend, 'fatal') -ExpectedExitCode 1 -ExpectedOutput 'error createBuffers'
}
