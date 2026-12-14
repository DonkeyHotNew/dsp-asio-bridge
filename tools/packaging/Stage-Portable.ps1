# SPDX-License-Identifier: GPL-3.0-only
[CmdletBinding(DefaultParameterSetName = 'Package')]
param(
    [Parameter(Mandatory, ParameterSetName = 'Prepare')][switch]$PrepareInputs,
    [Parameter(Mandatory, ParameterSetName = 'Package')][string]$BuildDirectory,
    [Parameter(Mandatory, ParameterSetName = 'Package')][string]$Destination,
    [Parameter(Mandatory, ParameterSetName = 'Package')][string]$OutputDirectory,
    [Parameter(ParameterSetName = 'Package')][string]$IsccPath
)

$ErrorActionPreference = 'Stop'
Add-Type -AssemblyName System.IO.Compression, System.IO.Compression.FileSystem
$repo = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../..')).Path
$dependencies = Join-Path $repo 'build/dependencies'
$downloadDirectory = Join-Path $dependencies 'downloads'
$sdkDirectory = Join-Path $dependencies 'sdk'
$utf8 = [Text.UTF8Encoding]::new($false)

# URLs pin the source revisions and SHA-256 pins the archives, including GitHub's archive encoding.
$archives = @{
    'vst3-base-3.8.1.zip' = @('https://codeload.github.com/steinbergmedia/vst3_base/zip/fcf9da0bd27a16f7f03773a3a39822f28f5c8477', '29301f89dac70b52da100c2724f1726da207f17f808333ebe23eff1919f0d4e7')
    'vst3-cmake-3.8.1.zip' = @('https://codeload.github.com/steinbergmedia/vst3_cmake/zip/054c9143cbb8d47fc4694e473f2ee3b4d951a8f5', 'e27f037c4e05331aa5b0f9ac8415ceee3e88153351cd82fdc704a138556dca77')
    'vst3-pluginterfaces-3.8.1.zip' = @('https://codeload.github.com/steinbergmedia/vst3_pluginterfaces/zip/4f547e8e102b47de4a8b8aaf343c73b700786372', '6c7ee5e567e9c84f22a5bd037bbd58e3dc922e985e4ab27b583e7dacaef51409')
    'vst3sdk-3.8.1.zip' = @('https://codeload.github.com/steinbergmedia/vst3sdk/zip/3cdf9ca5d1f5b1b21e0a86832aa4abe55607bd96', 'e2fd5208213c9fedba3e6d38e34d9194bc9f4bba04cc15bd47692d4ddad4c850')
    'ASIO-SDK_2.3.4_2025-10-15.zip' = @('https://download.steinberg.net/sdk_downloads/ASIO-SDK_2.3.4_2025-10-15.zip', 'd5ebf0c20dd2c5f43771fd0c1418f4b361bf52434ee670097cfa6b3a335e2eca')
    'libsndfile-1.2.2.tar.gz' = @('https://codeload.github.com/libsndfile/libsndfile/tar.gz/1.2.2', 'ffe12ef8add3eaca876f04087734e6e8e029350082f3251f565fa9da55b52121')
    'ogg-1.3.6.tar.gz' = @('https://codeload.github.com/xiph/ogg/tar.gz/v1.3.6', '95b643da661155d79db9de2fca55daed3a8d491039829def246aacb3d9201c81')
    'opus-1.5.2.tar.gz' = @('https://codeload.github.com/xiph/opus/tar.gz/v1.5.2', '9480e329e989f70d69886ded470c7f8cfe6c0667cc4196d4837ac9e668fb7404')
    'lame-3.100.tar.gz' = @('https://deb.debian.org/debian/pool/main/l/lame/lame_3.100.orig.tar.gz', 'ddfe36cab873794038ae2c1210557ad34857a4b6bdc515785d1da9e175b1da1e')
    'vst3-public-sdk-3.8.1.zip' = @('https://codeload.github.com/steinbergmedia/vst3_public_sdk/zip/586dc5e6c8012c3e4b01c79389375cbe96bdb1da', '374eec252b3879256f673bbd6ae8eb9c2776f9b2c1bc18b110a77e96e5650421')
    'flac-1.5.0.tar.gz' = @('https://codeload.github.com/xiph/flac/tar.gz/1.5.0', 'aea54ed186ad07a34750399cb27fc216a2b62d0ffcd6dc2e3064a3518c3146f8')
    'vorbis-1.3.7.tar.gz' = @('https://codeload.github.com/xiph/vorbis/tar.gz/v1.3.7', '270c76933d0934e42c5ee0a54a36280e2d87af1de3cc3e584806357e237afd13')
    'vcpkg-d87340acc4.zip' = @('https://codeload.github.com/microsoft/vcpkg/zip/d87340acc46bdeda386037b38aca30136e667e47', '25c0ab603464ba82883e9dad1771f42372e3c2e74bc1bf4250074352db5779bb')
    'xt-vst3-pluginterfaces.zip' = @('https://codeload.github.com/steinbergmedia/vst3_pluginterfaces/zip/31d6eeba6daaa3e2a8bfbe3e7a90ca0b7fbfbc1c', '3a869f5a251994085511ffcb1d41dc81e4b4e167f50522f53084aebb85722b2c')
    'xt-tclap-1.2.5.zip' = @('https://codeload.github.com/115dkk/tclap/zip/77561f5fab620e0857a04c240ae981f679449e15', 'd30f8dd61051aeb2593fac0b5bcf39a7f6067c6db85271b32b42f500fcf17c04')
    'EqualizerAPO-XT-2.97.0-source.zip' = @('https://codeload.github.com/115dkk/EqualizerAPO-XT/zip/a0d0832681345e85cabdac6b3949a16dbeb38917', 'd67c1a55418ffcba6c6b0e930df7e4683027cdd14ff978a45277730ff0752627')
    'xt-muparserx-carrier.zip' = @('https://github.com/115dkk/muparserx/releases/download/4.0.13-eapo1/muparserx-msvc-release-x64-avx2.zip', 'baa2b9900e99b5047547653cf277a6406f2401ade305a75936959a5646f2bad8')
    'xt-highway-1.4.0.zip' = @('https://codeload.github.com/google/highway/zip/2607d3b5b0113992fe84d3848859eae13b3b52c1', 'bc61c64c796d5dd4c64a0b885ba00e246248005ad1a3caa1efe0c65625e2507f')
    'EqualizerAPO-XT-x64-sse2-2.97.0-x64-sse2-full.nupkg' = @('https://github.com/115dkk/EqualizerAPO-XT/releases/download/v2.97.0/EqualizerAPO-XT-x64-sse2-2.97.0-x64-sse2-full.nupkg', 'bec12b27b4743bbfb05517426626c47feb7dd674be20a29704f1b27ac69e811c')
    'mpg123-1.33.4.tar.bz2' = @('https://www.mpg123.de/download/mpg123-1.33.4.tar.bz2', '3ae8c9ff80a97bfc0e22e89fbcd74687eca4fc1db315b12607f27f01cb5a47d9')
    'fftw-3.3.11.tar.gz' = @('https://www.fftw.org/fftw-3.3.11.tar.gz', '5630c24cdeb33b131612f7eb4b1a9934234754f9f388ff8617458d0be6f239a1')
}
$asioArchive = 'ASIO-SDK_2.3.4_2025-10-15.zip'
$asioMembers = @('ASIOSDK/LICENSE.txt', 'ASIOSDK/common/LICENSE.txt', 'ASIOSDK/common/asio.h',
                 'ASIOSDK/common/asiosys.h', 'ASIOSDK/common/iasiodrv.h')
$vstArchives = [ordered]@{
    'vst3sdk-3.8.1.zip' = 'vst3sdk'
    'vst3-base-3.8.1.zip' = 'vst3sdk/base'
    'vst3-cmake-3.8.1.zip' = 'vst3sdk/cmake'
    'vst3-pluginterfaces-3.8.1.zip' = 'vst3sdk/pluginterfaces'
    'vst3-public-sdk-3.8.1.zip' = 'vst3sdk/public.sdk'
}
$xtPackage = 'EqualizerAPO-XT-x64-sse2-2.97.0-x64-sse2-full.nupkg'
$xtFiles = @('EqualizerAPOAsio.dll', 'EqualizerAPOHost.exe', 'fftw3.dll', 'sndfile.dll', 'libmp3lame.dll',
             'mpg123.dll', 'FLAC.dll', 'ogg.dll', 'opus.dll', 'vorbis.dll', 'vorbisenc.dll')
$sourceArchives = @('EqualizerAPO-XT-2.97.0-source.zip', 'fftw-3.3.11.tar.gz', 'libsndfile-1.2.2.tar.gz',
                    'lame-3.100.tar.gz', 'mpg123-1.33.4.tar.bz2', 'flac-1.5.0.tar.gz', 'ogg-1.3.6.tar.gz',
                    'opus-1.5.2.tar.gz', 'vorbis-1.3.7.tar.gz', 'xt-vst3-pluginterfaces.zip',
                    'xt-highway-1.4.0.zip', 'xt-tclap-1.2.5.zip')
$licenseHashes = @{
    'EqualizerAPO-XT-License-gpl-3.0.txt' = '230184f60bae2feaf244f10a8bac053c8ff33a183bcc365b4d8b876d2b7f4809'
    'EqualizerAPO-XT-License.txt' = '189b1af95d661151e054cea10c91b3d754e4de4d3fecfb074c1fb29476f7167b'
    'EqualizerAPO-XT-ThirdPartyNotices.txt' = 'c7e268c8e13d72a433e907b10efed798a93d0441c6a43c6c9963082d987be797'
    'EqualizerAPO-XT-Xaymar-vst2sdk-BSD-3-Clause.txt' = 'd7e0e8225d97d6c46a5048daef5f471cbda3ce3e8cc44d2da8ef6a833aed4bc5'
    'fftw3-AUTHORS.txt' = '14e1b1c6a7d84613c85a4c457b4167fb4927ce239ec45123e85ba5eefca4e7bb'
    'fftw3-COPYING.txt' = '231f7edcc7352d7734a96eef0b8030f77982678c516876fcb81e25b32d68564c'
    'flac-COPYING.Xiph.txt' = '7866ee98760fc1f0156b4fe6bf530257e02be487ab3fd94e2b63799dd32d6b2c'
    'highway-LICENSE.txt' = 'e340270d4f64384569a91d546acb5b094d69ce47f0c015db77abb74dc6f815af'
    'libsndfile-COPYING.txt' = 'ad01ea5cd2755f6048383c8d54c88459cd6fcb17757c5c8892f8c5ea060f6140'
    'Microsoft.Web.WebView2-LICENSE.txt' = '0af8f1b807512aae39c2ac1aa4d0cae65cabecb6fd554b8439a5162a0d6eca55'
    'Microsoft.Web.WebView2-NOTICE.txt' = '106423785c5b7eba0a8e61d1837f2132e9c828e20ad530f565d981c1df60dd90'
    'Microsoft.Windows.CppWinRT-LICENSE.txt' = 'c2cfccb812fe482101a8f04597dfc5a9991a6b2748266c47ac91b6a5aae15383'
    'Microsoft.WindowsAppSDK-license.txt' = '5b11e6347756e40fe0274bc08c97f89201b94f0d50181a09a00f1f4740840501'
    'Microsoft.WindowsAppSDK-NOTICE.txt' = '572b43d41dea717dae7dc5de69acb20a74df025e8f5a3c0aa6f7bca02615e23c'
    'Microsoft.WindowsAppSDK.WinUI-NOTICE.txt' = 'e25393c0d340a1821827b093fa4dbbfcccd8feb7bf769e7fa773e3955cd5314b'
    'mp3lame-COPYING.txt' = 'bfe4a52dc4645385f356a8e83cc54216a293e3b6f1cb4f79f5fc0277abf937fd'
    'mp3lame-LICENSE.txt' = '7a40cbd8818c57e5285e83c772a459a996d1662c824a879836b97b473c07cae4'
    'mpg123-AUTHORS.txt' = 'fb18c9abae864a20f691e949e4c7871c79f5f0861b3a3dcaf5881c3c02cf5cc2'
    'mpg123-COPYING.txt' = 'c22482728a634a8dfdb4ff72a96d4c1ed64cd8f3e79335c401751ac591609366'
    'muparserx-LICENSE.txt' = '44a6a59de308c49fd4e9cc7b7d460ae42684084273f516b4aacffa7cced6b7de'
    'ogg-COPYING.txt' = 'd2ab5758336489da61c12cc5bb757da5339c4ae9001f9bb0562b4370249af814'
    'opus-COPYING.txt' = '01e1167d54a096d123cf6dfbbeb19587278845c6481d2d66d545669846079551'
    'Steinberg-ASIO-SDK.txt' = '61e56814f24b32216884b2db0b4dcc317111a5ab354d54d19dd9fc13d71b1c7a'
    'tclap-COPYING.txt' = 'cd81a61d47aeb1ed63036ca260baee37719923bbd7ebd988ec4edae128f3b6eb'
    'vorbis-COPYING.txt' = 'ec1815db59fcd302846df949d7424876cb2e2dc5ed1606c5fb0b36787b1cf43a'
    'vst3_pluginterfaces-LICENSE.txt' = 'd6115b263faa1cdf8c7372d70889c833dde1cec95252e7ee93e4f7d599ec96ca'
}

function Assert-BridgeHash([string]$Path, [string]$Expected) {
    $actual = (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash
    if ($actual -ne $Expected) { throw "SHA-256 mismatch for $Path; expected $Expected, got $actual." }
}

function Get-BridgeArchive([string]$Name) {
    $url, $expected = $archives[$Name]
    $path = Join-Path $downloadDirectory $Name
    if (!(Test-Path -LiteralPath $path -PathType Leaf)) {
        [void][IO.Directory]::CreateDirectory($downloadDirectory)
        $pending = "$path.$([Guid]::NewGuid().ToString('N')).part"
        try {
            Write-Host "Downloading $Name"
            # Windows PowerShell 5.1 can default to older TLS settings.
            [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
            Invoke-WebRequest -UseBasicParsing -Uri $url -OutFile $pending -TimeoutSec 180
            Assert-BridgeHash -Path $pending -Expected $expected
            [IO.File]::Move($pending, $path)
        } finally {
            [IO.File]::Delete($pending)
        }
    }
    Assert-BridgeHash -Path $path -Expected $expected
    return $path
}

function Copy-BridgeZipFiles([string]$Archive, [string]$To, [scriptblock]$Map) {
    $sourceZip = [IO.Compression.ZipFile]::OpenRead($Archive)
    try {
        foreach ($entry in $sourceZip.Entries) {
            if (!$entry.Name) { continue }
            $relative = & $Map $entry.FullName
            if (!$relative) { continue }
            $path = [IO.Path]::GetFullPath((Join-Path $To $relative))
            if (!$path.StartsWith("$To\", [StringComparison]::OrdinalIgnoreCase)) {
                throw "Unexpected path in $Archive."
            }
            if (Test-Path -LiteralPath $path -PathType Leaf) {
                $stream = $entry.Open()
                try {
                    Assert-BridgeHash -Path $path -Expected (Get-FileHash -InputStream $stream).Hash
                } finally {
                    $stream.Dispose()
                }
            } else {
                [void][IO.Directory]::CreateDirectory((Split-Path -Parent $path))
                [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, $path)
            }
        }
    } finally {
        $sourceZip.Dispose()
    }
}

function Initialize-BridgeSdks {
    Copy-BridgeZipFiles -Archive (Get-BridgeArchive $asioArchive) -To $sdkDirectory -Map {
        param($entryName)
        if ($entryName -cin $asioMembers) { $entryName }
    }
    foreach ($member in $asioMembers) {
        if (!(Test-Path -LiteralPath (Join-Path $sdkDirectory $member) -PathType Leaf)) {
            throw "Pinned ASIO SDK is missing $member."
        }
    }
    foreach ($archiveName in $vstArchives.Keys) {
        $component = $vstArchives[$archiveName]
        Copy-BridgeZipFiles -Archive (Get-BridgeArchive $archiveName) -To $sdkDirectory -Map {
            param($entryName)
            $relative = ($entryName -split '/', 2)[1]
            if ($relative -ceq '.gitmodules') { return }
            if ($relative) { "$component/$relative" }
        }
    }
}

function Assert-BridgeVersionInfo([string]$Path, [string]$Version) {
    $info = [Diagnostics.FileVersionInfo]::GetVersionInfo($Path)
    $fixedFile = '{0}.{1}.{2}.{3}' -f $info.FileMajorPart, $info.FileMinorPart, $info.FileBuildPart, $info.FilePrivatePart
    $fixedProduct = '{0}.{1}.{2}.{3}' -f $info.ProductMajorPart, $info.ProductMinorPart, $info.ProductBuildPart, $info.ProductPrivatePart
    if (([string]$info.FileVersion).Trim() -cne $Version -or
        ([string]$info.ProductVersion).Trim() -cne $Version -or
        $fixedFile -cne "$Version.0" -or $fixedProduct -cne "$Version.0" -or
        ([string]$info.CompanyName).Trim() -cne 'Yevgeniy Dundukov' -or
        [string]::IsNullOrWhiteSpace($info.LegalCopyright) -or
        [string]::IsNullOrWhiteSpace($info.FileDescription) -or
        ([string]$info.ProductName).Trim() -cne 'DSP ASIO Bridge') {
        throw "Unexpected VERSIONINFO in $Path. Expected version $Version and project publisher."
    }
    if ((Get-AuthenticodeSignature -LiteralPath $Path).Status -ne 'NotSigned') {
        throw "Expected NotSigned for $Path."
    }
    Write-Host "Verified VERSIONINFO $Version / $fixedFile and NotSigned: $([IO.Path]::GetFileName($Path))"
}

function Assert-BridgeBlob([string]$SourcePath, [string]$File) {
    $object = & git -C $repo rev-parse --verify "${revision}:$SourcePath"
    if ($LASTEXITCODE -ne 0) { throw "Could not identify $SourcePath in the source revision." }
    $actual = & git -C $repo hash-object --no-filters -- $File
    if ($LASTEXITCODE -ne 0 -or $actual -cne $object) { throw "$File differs from $SourcePath in the build revision." }
}

function New-BridgeZip([string]$Archive, [string]$Directory, [string[]]$Members) {
    & tar.exe -a -cf $Archive -C $Directory -- @Members
    if ($LASTEXITCODE -ne 0) { throw "Could not create $Archive." }
}

if ($PrepareInputs) {
    foreach ($name in ($archives.Keys | Sort-Object)) {
        [void](Get-BridgeArchive $name)
    }
    Initialize-BridgeSdks
    [pscustomobject]@{
        AsioSdkRoot = Join-Path $sdkDirectory 'ASIOSDK'
        Vst3SdkRoot = Join-Path $sdkDirectory 'vst3sdk'
    }
    return
}

$build = (Resolve-Path -LiteralPath $BuildDirectory).Path
$cache = Join-Path $build '../../CMakeCache.txt'
if (!(Select-String -LiteralPath $cache -Pattern '^BRIDGE_LOCALE_EN:BOOL=(OFF|FALSE|0)$' -Quiet)) {
    throw 'The portable release must use automatic language selection.'
}
$roots = @{ ASIO_SDK_ROOT = 'ASIOSDK'; VST3_SDK_ROOT = 'vst3sdk' }
foreach ($variable in $roots.Keys) {
    $configured = Select-String -LiteralPath $cache -Pattern "^(${variable}):PATH=(.+)$"
    $expected = Join-Path $sdkDirectory $roots[$variable]
    if (!$configured -or [IO.Path]::GetFullPath($configured.Matches[0].Groups[2].Value) -ne $expected) {
        throw "Configure the release with $variable from -PrepareInputs."
    }
}
$revision = & git -C $repo rev-parse HEAD
if ($LASTEXITCODE -ne 0) { throw 'Could not identify the source revision.' }
$changes = & git -C $repo status --porcelain
if ($LASTEXITCODE -ne 0 -or $changes) { throw 'Stage a build from a clean, committed source tree.' }
$buildInfo = Join-Path $build 'obj/Release/Generated Files/BridgeBuildInfo.h'
$expectedRevision = '#define BRIDGE_BUILD_REVISION L"{0}"' -f $revision.Substring(0, 7)
if (!(Test-Path -LiteralPath $buildInfo) -or
    !(Select-String -LiteralPath $buildInfo -SimpleMatch $expectedRevision -Quiet)) {
    throw "Release build revision must match $revision."
}
$versionLine = Select-String -LiteralPath $buildInfo -Pattern '^#define BRIDGE_APP_VERSION L"(\d+\.\d+\.\d+)"$'
if (!$versionLine) { throw 'Missing release build version.' }
$version = $versionLine.Matches[0].Groups[1].Value
$stage = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Destination)
$output = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDirectory)
if ((Test-Path -LiteralPath $stage) -or $output -eq $stage -or
    $output.StartsWith("$stage\", [StringComparison]::OrdinalIgnoreCase)) {
    throw 'Choose a fresh staging directory with output outside it.'
}
$package = "DspAsioBridge-$version-win-x64"
$zipName = "$package.zip"
$setupName = "$package-setup.exe"
$sourceName = "DspAsioBridge-$version-corresponding-source.zip"
$assetNames = @($zipName, $setupName, $sourceName)
foreach ($name in $assetNames) {
    if (Test-Path -LiteralPath (Join-Path $output $name)) { throw "Output already exists: $name." }
}
$iscc = if ($IsccPath) {
    (Get-Item -LiteralPath $IsccPath).FullName
} else {
    $command = Get-Command ISCC.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($command) {
        $command.Source
    } else {
        @((Join-Path $env:LOCALAPPDATA 'Programs/Inno Setup 6/ISCC.exe'),
          (Join-Path ${env:ProgramFiles(x86)} 'Inno Setup 6/ISCC.exe'),
          (Join-Path $env:ProgramFiles 'Inno Setup 6/ISCC.exe')) |
            Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
    }
}
if (!$iscc -or !(Test-Path -LiteralPath $iscc -PathType Leaf)) { throw 'Install Inno Setup 6 or pass -IsccPath.' }

Initialize-BridgeSdks
$verifiedSources = @{}
foreach ($name in $sourceArchives) { $verifiedSources[$name] = Get-BridgeArchive $name }
$xt = Get-BridgeArchive $xtPackage
$muparser = Get-BridgeArchive 'xt-muparserx-carrier.zip'
$vcpkg = Get-BridgeArchive 'vcpkg-d87340acc4.zip'
$licenseSource = Join-Path $repo 'dsp_asio_bridge/licenses'
foreach ($name in $licenseHashes.Keys) {
    Assert-BridgeHash -Path (Join-Path $licenseSource $name) -Expected $licenseHashes[$name]
}
$vstLicense = Join-Path $repo 'src/vst3-editor/LICENSE-Steinberg-VST3-MIT.txt'
Assert-BridgeHash -Path $vstLicense -Expected 'e86d79e19e4a33ebc442d2e0d083887dfc75a2a8de9fe17eeddedb84810ad74e'

$ui = Join-Path $build 'Release'
$app = Join-Path $stage 'app'
$docs = Join-Path $stage 'docs'
$licenses = Join-Path $stage 'licenses'
$sources = Join-Path $stage 'sources'
foreach ($directory in $app, $docs, $licenses, $sources, $output) {
    [void][IO.Directory]::CreateDirectory($directory)
}
$work = Join-Path $output ('.packaging-' + [Guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory($work)
try {
    # Keep the self-contained WinUI payload and both UI locales.
    $unusedRuntime = '^(DirectML|onnxruntime|NPUDetect|PerceptiveStreaming|SessionHandleIPCProxyStub)\.dll$|' +
        '^workloads(?:\.[^.]+)?\.json$|^Microsoft\.(Asg\.SemanticIndex\.|Graphics\.(Imaging\.|ImagingInternal\.|Internal\.Imaging\.)|' +
        'Windows\.(AI\.|ImageCreationInternal\.|Internal\.(AI\.|ImageCreation\.|SemanticSearch\.|Vision\.)|' +
        'Private\.Workloads\.|PrivateCommon\.|Search\.|SemanticSearch(?:Internal)?\.|Vision(?:Internal)?\.|Widgets\.|Workloads\.))'
    foreach ($entry in Get-ChildItem -LiteralPath $ui) {
        if ($entry.PSIsContainer) {
            if ($entry.Name -in 'en-US', 'ru-RU', 'Microsoft.UI.Xaml') {
                # Give the ZIP a canonical locale path even if the WinUI runtime supplies 'en-us'.
                $name = if ($entry.Name -eq 'en-US') { 'en-US' } else { $entry.Name }
                Copy-Item -LiteralPath $entry.FullName -Destination (Join-Path $app $name) -Recurse
            }
        } elseif ($entry.Extension -match '^\.(dll|exe|xbf|pri|winmd|manifest)$' -and
                  $entry.Name -notmatch $unusedRuntime) {
            Copy-Item -LiteralPath $entry.FullName -Destination $app
        }
    }
    Copy-Item -LiteralPath (Join-Path $build 'launcher/Release/DspAsioBridge.exe') -Destination $stage
    Copy-Item -LiteralPath (Join-Path $ui 'dsp_vst3_proxy.vst3') -Destination $app
    foreach ($entry in Get-ChildItem -LiteralPath (Join-Path $repo 'src/winui/docs') -File) {
        $generated = Join-Path $ui "docs/$($entry.Name)"
        $staged = Join-Path $docs $entry.Name
        $sourcePath = "src/winui/docs/$($entry.Name)"
        Assert-BridgeBlob -SourcePath $sourcePath -File $entry.FullName
        Assert-BridgeBlob -SourcePath $sourcePath -File $generated
        if ($entry.Name -in 'guide.html', 'guide.en.html' -and [IO.File]::ReadAllBytes($generated) -contains 13) {
            throw "Carriage return in $generated."
        }
        Copy-Item -LiteralPath $generated -Destination $staged
        Assert-BridgeBlob -SourcePath $sourcePath -File $staged
    }
    foreach ($locale in 'en-US', 'ru-RU') {
        $file = "Strings/$locale/Resources.resw"
        Assert-BridgeBlob -SourcePath "src/winui/$file" -File (Join-Path $ui $file)
        Copy-Item -LiteralPath (Join-Path $ui $file) -Destination (Join-Path $app "$locale/Resources.resw")
        Assert-BridgeBlob -SourcePath "src/winui/$file" -File (Join-Path $app "$locale/Resources.resw")
    }

    Copy-BridgeZipFiles -Archive $xt -To $app -Map {
        param($entryName)
        if ($entryName.StartsWith('lib/app/', [StringComparison]::Ordinal)) {
            $name = $entryName.Substring(8)
            if ($name -cin $xtFiles) { $name }
        }
    }
    foreach ($name in $xtFiles) {
        if (!(Test-Path -LiteralPath (Join-Path $app $name) -PathType Leaf)) { throw "Missing XT x64 file $name." }
    }

    foreach ($name in $licenseHashes.Keys) {
        Copy-Item -LiteralPath (Join-Path $licenseSource $name) -Destination $licenses
    }
    Copy-Item -LiteralPath (Join-Path $repo 'LICENSE') -Destination (Join-Path $licenses 'DSP-ASIO-Bridge-GPL-3.0.txt')
    Copy-Item -LiteralPath (Join-Path $repo 'LICENSE-WINDOWS-APP-SDK-EXCEPTION.txt') -Destination $licenses
    Copy-Item -LiteralPath $vstLicense -Destination $licenses
    foreach ($name in 'README.md', 'SOURCES.md', 'THIRD-PARTY-NOTICES.txt') {
        Copy-Item -LiteralPath (Join-Path $repo "dsp_asio_bridge/$name") -Destination $stage
    }

    $bridgeSource = Join-Path $sources 'DSP-ASIO-Bridge-source.zip'
    & git -C $repo archive --format=zip --output=$bridgeSource --prefix=dsp_asio_bridge/ $revision
    if ($LASTEXITCODE -ne 0) { throw 'Could not archive the build revision.' }
    foreach ($name in $sourceArchives) { Copy-Item -LiteralPath $verifiedSources[$name] -Destination $sources }
    New-BridgeZip -Archive (Join-Path $sources 'ASIO-SDK-2.3.4-headers.zip') -Directory $sdkDirectory -Members $asioMembers
    New-BridgeZip -Archive (Join-Path $sources 'VST3-SDK-v3.8.1_build_84-source.zip') -Directory $sdkDirectory -Members 'vst3sdk'

    $muSource = Join-Path $work 'muparserx'
    Copy-BridgeZipFiles -Archive $muparser -To $muSource -Map {
        param($entryName)
        if ($entryName.StartsWith('parser/', [StringComparison]::Ordinal)) { $entryName }
    }
    Copy-Item -LiteralPath (Join-Path $licenses 'muparserx-LICENSE.txt') -Destination (Join-Path $muSource 'LICENSE')
    New-BridgeZip -Archive (Join-Path $sources 'xt-muparserx-source.zip') -Directory $muSource -Members @('LICENSE', 'parser')

    $ports = Join-Path $work 'vcpkg'
    Copy-BridgeZipFiles -Archive $vcpkg -To $ports -Map {
        param($entryName)
        $relative = ($entryName -split '/', 2)[1]
        if ($relative -match '^((LICENSE|NOTICE)\.txt$|ports/(fftw3|libsndfile|mp3lame|mpg123|libflac|libogg|opus|libvorbis)/)') {
            $relative
        }
    }
    New-BridgeZip -Archive (Join-Path $sources 'vcpkg-ports-d87340acc4.zip') -Directory $ports -Members @('LICENSE.txt', 'NOTICE.txt', 'ports')

    $projectFiles = @('DspAsioBridge.exe', 'app/DspAsioBridge.exe', 'app/dsp_asio_host.exe',
                      'app/dsp_vst3_editor.exe', 'app/dsp_vst3_proxy.vst3')
    foreach ($file in $projectFiles) { Assert-BridgeVersionInfo -Path (Join-Path $stage $file) -Version $version }
    foreach ($file in 'Microsoft.ui.xaml.dll', 'Microsoft.WindowsAppRuntime.dll', 'DspAsioBridge.pri',
                      'en-US/Microsoft.ui.xaml.dll.mui', 'ru-RU/Microsoft.ui.xaml.dll.mui') {
        if (!(Test-Path -LiteralPath (Join-Path $app $file) -PathType Leaf)) { throw "Missing app/$file." }
    }
    $inventory = Get-ChildItem -LiteralPath $stage -Recurse -File | Sort-Object FullName | ForEach-Object {
        $path = $_.FullName.Substring($stage.Length + 1).Replace('\', '/')
        $hash = (Get-FileHash -LiteralPath $_.FullName -Algorithm SHA256).Hash.ToLowerInvariant()
        "$hash  $path"
    }
    [IO.File]::WriteAllText((Join-Path $stage 'SHA256SUMS'), ($inventory -join [char]10) + [char]10, $utf8)

    $zip = Join-Path $work $zipName
    New-BridgeZip -Archive $zip -Directory $stage -Members (Get-ChildItem -LiteralPath $stage -Name | Sort-Object)
    $portableZip = [IO.Compression.ZipFile]::OpenRead($zip)
    try {
        foreach ($path in 'docs/guide.html', 'docs/guide.en.html', 'app/en-US/Resources.resw', 'app/ru-RU/Resources.resw') {
            $entry = $portableZip.Entries | Where-Object FullName -ceq $path | Select-Object -First 1
            if (!$entry) { throw "ZIP is missing $path." }
            $stream = $entry.Open()
            try {
                Assert-BridgeHash -Path (Join-Path $stage $path) -Expected (Get-FileHash -InputStream $stream).Hash
            } finally {
                $stream.Dispose()
            }
        }
    } finally {
        $portableZip.Dispose()
    }

    & $iscc "/DMyAppVersion=$version" "/DStageDirectory=$stage" "/O$work" (Join-Path $PSScriptRoot 'DspAsioBridge.iss')
    $setup = Join-Path $work $setupName
    if ($LASTEXITCODE -ne 0 -or !(Test-Path -LiteralPath $setup -PathType Leaf)) {
        throw 'Could not compile the per-user installer.'
    }
    Assert-BridgeVersionInfo -Path $setup -Version $version
    New-BridgeZip -Archive (Join-Path $work $sourceName) -Directory $stage -Members @(
        'SOURCES.md', 'THIRD-PARTY-NOTICES.txt', 'licenses', 'sources')

    foreach ($name in $assetNames) { [IO.File]::Move((Join-Path $work $name), (Join-Path $output $name)) }
    Get-FileHash -Algorithm SHA256 -LiteralPath ($assetNames | ForEach-Object { Join-Path $output $_ })
} finally {
    # The work directory was created here under a random name, so no existing outputs are removed.
    [IO.Directory]::Delete($work, $true)
}
