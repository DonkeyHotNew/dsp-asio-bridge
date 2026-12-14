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
        [string]$ExpectedOutput
    )

    # The two fatal-driver cases deliberately return a nonzero exit code.
    $ErrorActionPreference = 'Continue'
    $PSNativeCommandUseErrorActionPreference = $false
    $output = & $hostPath @Arguments 2>&1
    $exitCode = $LASTEXITCODE
    $label = $Arguments[0]
    if ($label -eq '--verify-asio-rate') {
        $label = $Arguments -join ' '
    }
    if ($exitCode -ne $ExpectedExitCode -or ($ExpectedOutput -and ($output -join "`n") -notmatch $ExpectedOutput)) {
        $output | Out-Host
        throw "$label returned $exitCode (expected $ExpectedExitCode) or did not report the expected result"
    }
    "PASS $label (exit $exitCode)"
}

Invoke-CoreCase -Arguments @('--verify-pcm') -ExpectedOutput 'verified_pcm'
Invoke-CoreCase -Arguments @('--verify-drift') -ExpectedOutput 'verified_drift'
Invoke-CoreCase -Arguments @('--verify-vac-core') -ExpectedOutput 'verified_vac_core'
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
