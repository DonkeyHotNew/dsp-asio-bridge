# DSP ASIO Bridge 1.0.0 for Windows 11 x64

The app uses Russian on Russian Windows and English on other systems. [User guide](docs/guide.en.html) · [Verify the package](docs/signature.en.html)

## Requirements

- Windows 11 x64, build 22000 or later.
- Microsoft Visual C++ Redistributable v14 (x64). Install `vc_redist.x64.exe` from the official [Microsoft download page](https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist) or use the [direct x64 download](https://aka.ms/vc14/vc_redist.x64.exe).
- Install [Virtual Audio Cable](https://vac.muzychenko.net/en/download.htm) or [VB-Audio Hi-Fi Cable](https://vb-audio.com/Cable/) for input and the x64 ASIO driver from your DAC or audio interface manufacturer for output.
- Supply your own optional x64 `.vst3` plug-ins.

Windows App SDK 2.7.0 is included as a self-contained runtime. No separate installation is needed.

## Install and run

Run setup for a per-user installation without administrator rights. Its default folder is `%LocalAppData%\Programs\DspAsioBridge`. To run the portable edition, extract the entire ZIP to a folder of your choice.

1. Run `DspAsioBridge.exe` from the package root with `app`, `docs`, `licenses` and `sources` beside it.
2. At first launch, read the [Microsoft Windows App SDK terms](licenses/Microsoft.WindowsAppSDK-license.txt). Accepting opens the main window and saves your decision. Declining or closing the dialog ends that launch.
3. On **Devices**, select your input, x64 ASIO driver and stereo output pair, then select **Start**. Add optional plug-ins on the **Plugin chain** tab.

Open the settings folder from **About**. The app stores settings and logs in `%LOCALAPPDATA%\dsp_asio_bridge`.

## Checksums and source

The installer and the bridge's own binaries have Authenticode status `NotSigned`. Windows may show a [SmartScreen warning](https://learn.microsoft.com/windows/apps/package-and-deploy/smartscreen-reputation) on first opening an unsigned download. Compare the download's SHA-256 with the value on [GitHub Releases](https://github.com/DonkeyHotNew/dsp-asio-bridge/releases), then verify individual files with the included `SHA256SUMS`.

The [source inventory](SOURCES.md) and [third-party notices](THIRD-PARTY-NOTICES.txt) describe the contents. The complete Corresponding Source archive is also available on [GitHub Releases](https://github.com/DonkeyHotNew/dsp-asio-bridge/releases).
