**English** | [Русский](README.ru.md)

# DSP ASIO Bridge

[![Latest release](https://img.shields.io/github/v/release/DonkeyHotNew/dsp-asio-bridge?style=flat-square&label=Release&color=2563eb)](https://github.com/DonkeyHotNew/dsp-asio-bridge/releases/latest)
[![Windows 11 x64](https://img.shields.io/badge/Windows-11%20x64-0078D6?style=flat-square)](#run-108)
[![ASIO SDK 2.3.4](https://img.shields.io/badge/ASIO%20SDK-2.3.4-c65a11?style=flat-square)](DEPENDENCIES.md)
[![VST3 x64 plug-ins](https://img.shields.io/badge/Plug--ins-VST3%20x64-7c3aed?style=flat-square)](#plug-ins-and-frequency-response)
[![License: GPL-3.0-only](https://img.shields.io/badge/License-GPL--3.0--only-238636?style=flat-square)](#licenses-and-source)
[![Total release asset downloads](https://img.shields.io/github/downloads/DonkeyHotNew/dsp-asio-bridge/total?style=flat-square&label=Downloads&color=0d9488)](https://github.com/DonkeyHotNew/dsp-asio-bridge/releases)

DSP ASIO Bridge routes audio from a virtual cable to an ASIO output on Windows. It hosts a chain of your own VST3 plug-ins and can display the chain's frequency response. The interface and offline guide are available in English and Russian.

<p align="center">
  <a href="docs/images/en/devices-dark.png">
    <img src="docs/images/en/devices-dark.png" width="764" alt="Devices with an active 48 kHz, 24-bit VAC-to-ASIO stream and the VAC calibration button">
  </a>
</p>

## Run 1.0.8

- **Windows 11 x64.** Build 22000 or later.
- **Microsoft Visual C++ Redistributable v14 (x64).** Required. Choose `vc_redist.x64.exe` on the official [Microsoft download page](https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist), or use the [direct x64 download](https://aka.ms/vc14/vc_redist.x64.exe).
- **Windows App SDK 2.7.0.** The packages include the self-contained runtime. No separate installation is needed.
- **Audio drivers.** Install [Virtual Audio Cable](https://vac.muzychenko.net/en/download.htm) or [VB-Audio Hi-Fi Cable](https://vb-audio.com/Cable/) for input, plus the x64 ASIO driver from your DAC or audio interface manufacturer for output.
- **Optional VST3 plug-ins.** Supply your own x64 `.vst3` plug-ins. The packages ship without a plug-in collection.

> **VB-Audio Hi-Fi Cable only.** Before starting DSP ASIO Bridge, quit the bundled **VB-Audio ASIO Bridge** app or leave it in **Pass Through (ASIO OFF)** mode. [ASIO Direct (ASIO ON)](https://vb-audio.com/Cable/VBCABLE_ReferenceManual.pdf#page=16) bypasses DSP ASIO Bridge and may prevent it from opening the ASIO driver.
>
> If **System Tray (Run at Startup)** is checked in VB-Audio ASIO Bridge, we recommend clearing it to keep the app from starting with Windows.

Both packages are available on [GitHub Releases](https://github.com/DonkeyHotNew/dsp-asio-bridge/releases/tag/v1.0.8).

| Package | How to run it |
| --- | --- |
| Setup EXE | Installs for the current user without administrator rights. The default folder is `%LocalAppData%\Programs\DspAsioBridge`. |
| Portable ZIP | Extract the entire ZIP and run `DspAsioBridge.exe` from its root. Keep the subfolders beside it. |

The installer and the bridge's own binaries have Authenticode status `NotSigned`. Windows may show a [SmartScreen warning](https://learn.microsoft.com/windows/apps/package-and-deploy/smartscreen-reputation) when an unsigned browser download is first opened. Compare the download's SHA-256 with the value on Releases, then use the included `SHA256SUMS` to verify the extracted or installed files.

On first launch, review the Windows App SDK terms. On **Devices**, choose the input, ASIO driver and stereo output pair, then select **Start**. The offline guide is available from **About**.

**Offline operation and privacy.** DSP ASIO Bridge runs completely offline: the application contains no network code, background telemetry, or automatic update checks, and its binaries do not import Windows networking libraries (`WinSock`, `WinHTTP`, `WinINet`). External links (such as the GitHub link in **About**) open in the system browser only on an explicit user click. The `asio-diagnostics.txt` export is generated locally on demand through a strict allowlist containing only numeric metrics and fixed status enums, with no file paths, device or plug-in names, or personal data. *(Third-party VST3 plug-ins and ASIO drivers loaded by the user are outside the bridge's control.)*

## FIFO buffer and clock drift

On **FIFO buffer**, set the capacity and startup threshold for the selected ASIO driver. While audio is running, the tab shows the fill level, underruns, overruns, and the estimated clock drift in ppm for Virtual Audio Cable or VB-Audio Hi-Fi Cable.

For **VB-Audio Hi-Fi Cable**, set **Max Latency** in the cable’s control panel according to the [manufacturer’s recommendations](https://vb-audio.com/Cable/VBCABLE_ReferenceManual.pdf#page=14). This setting is separate from the bridge’s FIFO capacity and the ASIO buffer size.

For Virtual Audio Cable (VAC), stop the stream and select **VAC calibration** on **Devices** to measure drift and verify corrections automatically for the 44.1 and 48 kHz sample rate families. The bridge saves the corrections per ASIO driver and applies the matching setting when a VAC stream starts or changes format.

<p align="center">
  <a href="docs/images/en/fifo-dark.png">
    <img src="docs/images/en/fifo-dark.png" width="764" alt="FIFO buffer during an active stream, with fill level, underrun and overrun counts, and measured drift">
  </a>
</p>

## Plug-ins and frequency response

On **Plugin chain**, add and order your own x64 VST3 plug-ins.

The bridge supports native graphical user interfaces (GUIs) for VST3 plug-ins. If a plug-in provides an editor, select **Open editor** in its row to open the plug-in's own interface in a separate window.

Open **Frequency response** to see their combined effect. The example shows three enabled plug-ins at 48 kHz.

<p align="center">
  <a href="docs/images/en/plugins-dark.png">
    <img src="docs/images/en/plugins-dark.png" width="764" alt="Plugin chain in dark mode with three enabled VST3 plug-ins">
  </a>
</p>

<p align="center">
  <a href="docs/images/en/response-dark.png">
    <img src="docs/images/en/response-dark.png" width="764" alt="Measured frequency response of the same three plug-ins at 48 kHz">
  </a>
</p>

## Build from source

Install Visual Studio 2026 or its Build Tools with MSVC v145 (C++20), MSBuild and NuGet restore support, and Windows 11 SDK `10.0.28000.0`. You also need Git, Windows PowerShell 5.1, Windows `tar.exe`, CMake 4.2 or later, and Inno Setup 6 (`ISCC.exe`).

Open Windows PowerShell, clone the release tag and run the build.

```powershell
git clone --branch v1.0.8 --depth 1 https://github.com/DonkeyHotNew/dsp-asio-bridge.git
Set-Location dsp-asio-bridge

$sdk = .\tools\packaging\Stage-Portable.ps1 -PrepareInputs
cmake --preset windows-x64-ui -DBRIDGE_LOCALE_EN=OFF "-DASIO_SDK_ROOT=$($sdk.AsioSdkRoot)" "-DVST3_SDK_ROOT=$($sdk.Vst3SdkRoot)"
cmake --build --preset windows-x64-ui-release

.\tools\packaging\Stage-Portable.ps1 `
    -BuildDirectory .\build\windows-x64-ui\src\winui `
    -Destination .\build\staging\dsp_asio_bridge `
    -OutputDirectory .\build\release
```

`-PrepareInputs` downloads the pinned Steinberg ASIO SDK 2.3.4, Steinberg VST 3 SDK `v3.8.1_build_84`, EqualizerAPO-XT 2.97.0 and third-party source archives, and verifies each download against its SHA-256. MSBuild restores the pinned NuGet packages during the build.

Use a new staging directory and unused output filenames. Pass `-IsccPath` if the packaging script cannot find `ISCC.exe`. The script writes the ZIP, the setup EXE and the Corresponding Source ZIP to `build/release`.

## Licenses and source

The bridge is licensed under [GPL-3.0-only](LICENSE), with [additional permission](LICENSE-WINDOWS-APP-SDK-EXCEPTION.txt) for Windows App SDK. See [dependencies](DEPENDENCIES.md), the [source inventory](dsp_asio_bridge/SOURCES.md), [third-party notices](dsp_asio_bridge/THIRD-PARTY-NOTICES.txt) and the [changelog](CHANGELOG.md).

The binary packages include a `sources` folder. The complete `DspAsioBridge-1.0.8-corresponding-source.zip` is available on [GitHub Releases](https://github.com/DonkeyHotNew/dsp-asio-bridge/releases/tag/v1.0.8).

## Support

If you find DSP ASIO Bridge useful and want to support its development:

- [Support on Ko-fi](https://ko-fi.com/donkeyhotnew/tip) (International / PayPal / Cards)
- [Support on Boosty](https://boosty.to/donkeyhotnew/donate) (Cards / MIR)

<!-- markdownlint-configure-file { "MD033": { "allowed_elements": ["p", "a", "img"] }, "MD041": false } -->
