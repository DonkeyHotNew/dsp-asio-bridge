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
    "PASS $label (exit $exitCode)"
}

Invoke-CoreCase -Arguments @('--verify-pcm') -ExpectedOutput 'verified_pcm'
Invoke-CoreCase -Arguments @('--verify-drift') -ExpectedOutput 'verified_drift'
Invoke-CoreCase -Arguments @('--verify-vac-core') -ExpectedOutput 'verified_vac_core'
Invoke-CoreCase -Arguments @('--verify-callback-telemetry') `
    -ExpectedOutput 'asio callback_stats callbacks=46 gaps=42 overruns=2 [^\r\n]*dropped_events=8 [\s\S]*verified_callback_telemetry' `
    -ForbiddenOutput '(?m)^asio callback_stats callbacks=0 '
Invoke-CoreCase -Arguments @('--verify-host-error') -ExpectedExitCode 1 -ExpectedOutput 'host_error op=load_xt code=0x80070005'
Invoke-CoreCase -Arguments @('--verify-output', $xtPath, $pluginPath) -ExpectedOutput 'verified_vst3'
foreach ($backend in 'vac', 'hifi') {
    foreach ($scenario in 'cached', 'fallback', 'mismatch', 'invalid_parameter') {
        Invoke-CoreCase -Arguments @('--verify-asio-rate', $backend, $scenario) -ExpectedOutput 'verified_asio_rate'
    }
    Invoke-CoreCase -Arguments @('--verify-asio-rate', $backend, 'cached_no_clock') -ExpectedOutput 'engine unsupported_rate 384000 [^\r\n]*[\r\n]+[\s\S]*verified_asio_rate'
    foreach ($scenario in 'clock_lock', 'clock_query_lock', 'clock_read_lock') {
        Invoke-CoreCase -Arguments @('--verify-asio-rate', $backend, $scenario) -ExpectedOutput 'engine asio_no_clock[\s\S]*verified_asio_clock'
    }
    Invoke-CoreCase -Arguments @('--verify-asio-rate', $backend, 'fatal') -ExpectedExitCode 1 -ExpectedOutput 'error createBuffers'
}
